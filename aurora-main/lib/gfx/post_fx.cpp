#include "post_fx.hpp"
#include "post_fx_shaders.hpp"

#include "../gl/device.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aurora::gfx {
namespace {
std::atomic<int> s_ssgrLevel{0};
std::atomic<int> s_sssrLevel{0};
std::atomic<int> s_ssdlLevel{0};
std::atomic<int> s_ssbloomLevel{0};
std::atomic<float> s_fovY{50.0f};
std::atomic<float> s_near{10.0f};
std::atomic<float> s_far{20000.0f};
} // namespace

void set_ssgr_level(int level) { s_ssgrLevel.store(std::clamp(level, 0, 3)); }
int get_ssgr_level() { return s_ssgrLevel.load(); }
void set_sssr_level(int level) { s_sssrLevel.store(std::clamp(level, 0, 3)); }
int get_sssr_level() { return s_sssrLevel.load(); }
void set_ssdl_level(int level) { s_ssdlLevel.store(std::clamp(level, 0, 3)); }
int get_ssdl_level() { return s_ssdlLevel.load(); }
void set_ssbloom_level(int level) { s_ssbloomLevel.store(std::clamp(level, 0, 3)); }
int get_ssbloom_level() { return s_ssbloomLevel.load(); }

void set_post_fx_projection(float fovYDegrees, float nearZ, float farZ) {
  if (!(fovYDegrees > 1.0f && fovYDegrees < 170.0f) || !(nearZ > 0.0f) || !(farZ > nearZ))
    return;

  s_fovY.store(fovYDegrees);
  s_near.store(nearZ);
  s_far.store(farZ);
}

#ifdef AURORA_GXM
// The Vita renderer has no runtime-compiled programs; the effects are GLES only.
gl::TexturePtr apply_post_fx(const gl::TexturePtr& color) { return color; }
#else
namespace {
namespace shaders = post_fx::shaders;

struct SsgrLevel {
  float threshold, intensity, density, decay, weight, taps;
};

struct SssrLevel {
  float steps, rayScale, strength;
};

// Index = level (0 is unused: the effect is off).
constexpr SsgrLevel kSsgr[4] = {
    {0, 0, 0, 0, 0, 0},
    {0.80f, 0.45f, 0.85f, 0.95f, 1.0f, 24.0f},
    {0.72f, 0.70f, 0.92f, 0.96f, 1.0f, 32.0f},
    {0.65f, 1.00f, 0.97f, 0.97f, 1.0f, 48.0f},
};

constexpr SssrLevel kSssr[4] = {
    {0, 0, 0},
    {20.0f, 1.2f, 0.70f},
    {32.0f, 1.8f, 1.10f},
    {64.0f, 2.8f, 1.80f},
};

struct SsdlLevel {
  float samples, radius, strength;
};
constexpr SsdlLevel kSsdl[4] = {
    {0, 0, 0},
    {12.0f, 0.10f, 0.8f},
    {20.0f, 0.14f, 1.3f},
    {32.0f, 0.18f, 2.0f},
};

struct BloomLevel {
  float threshold, spread, strength;
};
constexpr BloomLevel kBloom[4] = {
    {0, 0, 0},
    {0.80f, 1.0f, 0.5f},
    {0.70f, 1.5f, 0.9f},
    {0.60f, 2.0f, 1.4f},
};

// Reversed-Z depth at or below this counts as sky / far plane.
constexpr float kSkyEps = 2.0e-5f;

// How upward a surface normal must point to receive reflections.
constexpr float kFloorThreshold = 0.6f;

struct State {
  gl::ProgramPtr skyMask, lightReduce, rays, sssrTrace, compose, ssdl, bright, blur;
  gl::TexturePtr sssrTarget, maskTarget, lightTarget, raysTarget, outTarget, ssdlTarget, bloomA, bloomB;
  uint32_t frame = 0;
  bool programsReady = false;
};

// Intentionally never destroyed: the objects must not release GPU resources
// from a static destructor after the renderer is gone.
State& state() {
  static State* s = new State();
  return *s;
}

gl::ProgramPtr make_program(const char* label, std::string_view fragment, std::vector<std::pair<std::string, int>> samplers) {
  return std::make_shared<gl::Program>(gl::ProgramDesc{
      .label = label,
      .vertex = gl::vertex_source(shaders::Vertex),
      .fragment = gl::fragment_source(fragment),
      .samplers = std::move(samplers),
  });
}

void ensure_programs(State& s) {
  if (s.programsReady)
    return;

  s.skyMask = make_program("Post FX sky mask", shaders::SkyMask, {{"tex0", 0}, {"depthTex", 1}});
  s.lightReduce = make_program("Post FX light reduce", shaders::LightReduce, {{"tex0", 0}});
  s.rays = make_program("Post FX god rays", shaders::Rays, {{"tex0", 0}, {"lightTex", 1}});
  s.sssrTrace = make_program("Post FX SSSR trace", shaders::SssrTrace, {{"tex0", 0}, {"depthTex", 1}});
  s.compose = make_program("Post FX compose", shaders::Compose, {{"tex0", 0}, {"sssrTex", 1}, {"raysTex", 2}, {"lightTex", 3}, {"bloomTex", 4}});
  s.ssdl = make_program("Post FX SSDL", shaders::Ssdl, {{"tex0", 0}, {"depthTex", 1}});
  s.bright = make_program("Post FX bloom bright", shaders::BloomBright, {{"tex0", 0}});
  s.blur = make_program("Post FX bloom blur", shaders::Blur, {{"tex0", 0}});
  s.programsReady = true;
}

gl::TexturePtr ensure_target(gl::TexturePtr& slot, uint32_t w, uint32_t h, const char* label) {
  w = std::max(w, 1u);
  h = std::max(h, 1u);

  if (!slot || slot->width != w || slot->height != h)
    slot = gl::create_render_target(w, h, gl::Format::RGBA8, 1, label);

  return slot;
}

void begin_pass(const gl::TexturePtr& target) {
  gl::bind_framebuffer(target->gl(), 0);
  gl::set_viewport(0, 0, int32_t(target->width), int32_t(target->height), 0.0f, 1.0f);
  gl::set_scissor_enabled(false);
  gl::apply_raster_state({});
}

void bind_linear(uint32_t unit, const gl::TexturePtr& texture) {
  gl::bind_texture(unit, texture->gl(), gl::sampler(gl::LinearClamp));
}

void bind_nearest(uint32_t unit, const gl::TexturePtr& texture) {
  gl::bind_texture(unit, texture->gl(), gl::sampler(gl::NearestClamp));
}

struct Restore {
  gl::OffscreenState state = gl::save_offscreen_state();
  ~Restore() { gl::restore_offscreen_state(state); }
};
} // namespace

gl::TexturePtr apply_post_fx(const gl::TexturePtr& color) {
  const int ssgr = s_ssgrLevel.load(std::memory_order_relaxed);
  const int sssr = s_sssrLevel.load(std::memory_order_relaxed);

  const int ssdl = s_ssdlLevel.load(std::memory_order_relaxed);
  const int bloom = s_ssbloomLevel.load(std::memory_order_relaxed);

  if ((ssgr == 0 && sssr == 0 && ssdl == 0 && bloom == 0) || !color)
    return color;

  // Both effects need the scene depth. Only the plain EFB has a matching depth
  // target; skip anything else (overrides, interpolated frames) consistently.
  const auto& depthTarget = gpu::g_depthBuffer;

  if (color != gpu::g_frameBuffer.texture || !depthTarget.texture || depthTarget.texture->width != color->width ||
      depthTarget.texture->height != color->height)
    return color;

  State& s = state();
  ensure_programs(s);
  const gl::TexturePtr depth = depthTarget.texture;
  const uint32_t w = color->width, h = color->height;
  const float frame = float(++s.frame & 1023u);
  Restore restore;
  gl::TexturePtr sssrTex, raysTex;

  if (sssr > 0) {
    const SssrLevel& cfg = kSssr[sssr];
    const GLuint program = s.sssrTrace->get();

    if (!program)
      return color;

    sssrTex = ensure_target(s.sssrTarget, w / 2, h / 2, "Post FX SSSR trace");
    begin_pass(sssrTex);
    gl::use_program(program);
    const float tanHalfFov = std::tan(s_fovY.load() * 0.5f * 3.14159265f / 180.0f);
    gl::uniform4(program, "proj", tanHalfFov, float(w) / float(h), s_near.load(), s_far.load());
    gl::uniform4(program, "params", cfg.steps, cfg.rayScale, frame, kFloorThreshold);
    bind_linear(0, color);
    bind_nearest(1, depth);
    gl::draw_fullscreen(program);
  }

  if (ssgr > 0) {
    const SsgrLevel& cfg = kSsgr[ssgr];
    const GLuint maskProgram = s.skyMask->get();
    const GLuint reduceProgram = s.lightReduce->get();
    const GLuint raysProgram = s.rays->get();

    if (!maskProgram || !reduceProgram || !raysProgram)
      return color;

    const auto mask = ensure_target(s.maskTarget, w / 4, h / 4, "Post FX SSGR mask");
    begin_pass(mask);
    gl::use_program(maskProgram);
    gl::uniform4(maskProgram, "params", cfg.threshold, kSkyEps, 0.0f, 0.0f);
    bind_linear(0, color);
    bind_nearest(1, depth);
    gl::draw_fullscreen(maskProgram);

    const auto light = ensure_target(s.lightTarget, 2, 1, "Post FX SSGR light");
    begin_pass(light);
    gl::use_program(reduceProgram);
    bind_linear(0, mask);
    gl::draw_fullscreen(reduceProgram);

    raysTex = ensure_target(s.raysTarget, w / 4, h / 4, "Post FX SSGR rays");
    begin_pass(raysTex);
    gl::use_program(raysProgram);
    gl::uniform4(raysProgram, "params", cfg.density, cfg.decay, cfg.weight, cfg.taps);
    bind_linear(0, mask);
    bind_nearest(1, light);
    gl::draw_fullscreen(raysProgram);
  }

  gl::TexturePtr ssdlTex, bloomTex;

  if (ssdl > 0) {
    const SsdlLevel& cfg = kSsdl[ssdl];
    const GLuint program = s.ssdl->get();

    if (!program)
      return color;

    ssdlTex = ensure_target(s.ssdlTarget, w / 2, h / 2, "Post FX SSDL");
    begin_pass(ssdlTex);
    gl::use_program(program);
    const float tanHalfFov = std::tan(s_fovY.load() * 0.5f * 3.14159265f / 180.0f);
    gl::uniform4(program, "proj", tanHalfFov, float(w) / float(h), s_near.load(), s_far.load());
    gl::uniform4(program, "params", cfg.samples, cfg.radius, 0.0f, 0.0f);
    bind_linear(0, color);
    bind_nearest(1, depth);
    gl::draw_fullscreen(program);
  }

  if (bloom > 0) {
    const BloomLevel& cfg = kBloom[bloom];
    const GLuint brightProgram = s.bright->get();
    const GLuint blurProgram = s.blur->get();

    if (!brightProgram || !blurProgram)
      return color;

    const auto a = ensure_target(s.bloomA, w / 4, h / 4, "Post FX bloom A");
    const auto b = ensure_target(s.bloomB, w / 4, h / 4, "Post FX bloom B");
    begin_pass(a);
    gl::use_program(brightProgram);
    gl::uniform4(brightProgram, "params", cfg.threshold, 0.0f, 0.0f, 0.0f);
    bind_linear(0, color);
    gl::draw_fullscreen(brightProgram);

    // Two rounds, the second one wider, for a soft halo.
    for (int round = 1; round <= 2; ++round) {
      const float step = cfg.spread * float(round);
      begin_pass(b);
      gl::use_program(blurProgram);
      gl::uniform4(blurProgram, "params", step / float(a->width), 0.0f, 0.0f, 0.0f);
      bind_linear(0, a);
      gl::draw_fullscreen(blurProgram);
      begin_pass(a);
      gl::use_program(blurProgram);
      gl::uniform4(blurProgram, "params", 0.0f, step / float(a->height), 0.0f, 0.0f);
      bind_linear(0, b);
      gl::draw_fullscreen(blurProgram);
    }
    bloomTex = a;
  }

  const GLuint composeProgram = s.compose->get();

  if (!composeProgram)
    return color;

  const auto out = ensure_target(s.outTarget, w, h, "Post FX output");
  begin_pass(out);
  gl::use_program(composeProgram);
  const float sssrStrength = sssr > 0 ? kSssr[sssr].strength : 0.0f;
  const float ssgrStrength = ssgr > 0 ? kSsgr[ssgr].intensity : 0.0f;
  const float texelX = sssrTex ? 1.0f / float(sssrTex->width) : 0.0f;
  const float texelY = sssrTex ? 1.0f / float(sssrTex->height) : 0.0f;
  gl::uniform4(composeProgram, "params", sssrStrength, ssgrStrength, texelX, texelY);
  gl::uniform4(composeProgram, "params2", ssdl > 0 ? kSsdl[ssdl].strength : 0.0f,
               bloom > 0 ? kBloom[bloom].strength : 0.0f, 0.0f, 0.0f);
  bind_linear(0, color);
  bind_linear(1, sssrTex ? sssrTex : color);
  bind_linear(2, raysTex ? raysTex : color);
  bind_linear(3, ssdlTex ? ssdlTex : color);
  bind_linear(4, bloomTex ? bloomTex : color);
  gl::draw_fullscreen(composeProgram);
  return out;
}
#endif
} // namespace aurora::gfx

// C API for the runtime menu, next to aurora_set_bloom_level.
extern "C" {
void aurora_set_ssgr_level(int level) { aurora::gfx::set_ssgr_level(level); }
int aurora_get_ssgr_level(void) { return aurora::gfx::get_ssgr_level(); }
void aurora_set_sssr_level(int level) { aurora::gfx::set_sssr_level(level); }
int aurora_get_sssr_level(void) { return aurora::gfx::get_sssr_level(); }
void aurora_set_ssdl_level(int level) { aurora::gfx::set_ssdl_level(level); }
int aurora_get_ssdl_level(void) { return aurora::gfx::get_ssdl_level(); }
void aurora_set_ssbloom_level(int level) { aurora::gfx::set_ssbloom_level(level); }
int aurora_get_ssbloom_level(void) { return aurora::gfx::get_ssbloom_level(); }
void aurora_set_post_fx_projection(float fovYDegrees, float nearZ, float farZ) {
  aurora::gfx::set_post_fx_projection(fovYDegrees, nearZ, farZ);
}
}
