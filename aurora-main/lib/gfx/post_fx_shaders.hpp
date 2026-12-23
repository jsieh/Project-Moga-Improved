#pragma once
// Screen-space post effects: SSGR (screen space god rays) and SSSR (stochastic
// screen space reflections). Standard library only, like the other shader
// headers, so shader tooling can include it without the GX headers.
//
// Conventions (see lib/gfx/shader_source.cpp): texture rows are top-down and
// v_uv = (0,0) is the top-left corner. The EFB depth is reversed-Z
// (gx/reversed_z.hpp): stored depth 1.0 = near plane, 0.0 = far plane/sky.
#include <string_view>

namespace aurora::gfx::post_fx::shaders {
inline constexpr std::string_view Vertex = R"(
out vec2 v_uv;
const vec2 positions[3] = vec2[3](vec2(-1.0, 1.0), vec2(-1.0, -3.0), vec2(3.0, 1.0));
const vec2 uvs[3] = vec2[3](vec2(0.0, 0.0), vec2(0.0, 2.0), vec2(2.0, 0.0));
void main() { gl_Position = aur_position(vec4(positions[gl_VertexID], 0.0, 1.0)); v_uv = uvs[gl_VertexID]; }
)";

// Bright pass for the god rays. Mostly sky pixels (depth at the far plane)
// contribute; bright geometry contributes a little.
// params: x brightness threshold, y sky depth epsilon.
inline constexpr std::string_view SkyMask = R"(
uniform sampler2D tex0;
uniform sampler2D depthTex;
uniform vec4 params;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
void main() {
  vec3 c = texture(tex0, v_uv).rgb;
  float l = dot(c, vec3(0.299, 0.587, 0.114));
  float bright = smoothstep(params.x, params.x + 0.2, l);
  ivec2 size = textureSize(depthTex, 0);
  float d = texelFetch(depthTex, clamp(ivec2(v_uv * vec2(size)), ivec2(0), size - ivec2(1)), 0).r;
  float sky = 1.0 - smoothstep(params.y, params.y * 40.0, d);
  float m = bright * mix(0.15, 1.0, sky);
  frag_color = vec4(c * m, m);
}
)";

// Finds the light position as the brightness-weighted centroid of the mask,
// entirely on the GPU. Renders into a 2x1 target:
//   texel 0 = position packed in 16 bits per axis (r+g/255 = x, b+a/255 = y)
//   texel 1 = confidence in r
inline constexpr std::string_view LightReduce = R"(
uniform sampler2D tex0;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
void main() {
  vec2 sum = vec2(0.0);
  float wsum = 0.0;
  float cover = 0.0;
  for (int y = 0; y < 18; y++) {
    for (int x = 0; x < 32; x++) {
      vec2 uv = (vec2(float(x), float(y)) + 0.5) / vec2(32.0, 18.0);
      vec4 m = texture(tex0, uv);
      float w = dot(m.rgb, vec3(0.299, 0.587, 0.114));
      w *= w;
      sum += uv * w;
      wsum += w;
      cover += m.a;
    }
  }
  vec2 light = wsum > 0.0001 ? sum / wsum : vec2(0.5, 0.25);
  float conf = clamp(wsum / 8.0, 0.0, 1.0);
  conf *= 1.0 - smoothstep(0.35, 0.8, cover / 576.0);
  vec2 scaled = clamp(light, 0.0, 1.0) * 255.0;
  vec2 hi = floor(scaled);
  vec2 lo = scaled - hi;
  vec4 packedPos = vec4(hi.x / 255.0, lo.x, hi.y / 255.0, lo.y);
  frag_color = gl_FragCoord.x >= 1.0 ? vec4(conf, 0.0, 0.0, 1.0) : packedPos;
}
)";

// Radial blur of the mask toward the light position.
// params: x density, y decay, z weight, w taps (<= 64).
inline constexpr std::string_view Rays = R"(
uniform sampler2D tex0;
uniform sampler2D lightTex;
uniform vec4 params;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
void main() {
  vec4 a = texelFetch(lightTex, ivec2(0, 0), 0);
  vec4 b = texelFetch(lightTex, ivec2(1, 0), 0);
  vec2 light = vec2(a.r + a.g / 255.0, a.b + a.a / 255.0);
  float conf = b.r;
  int taps = int(params.w);
  vec2 delta = (v_uv - light) * (params.x / params.w);
  vec2 uv = v_uv;
  float illum = 1.0;
  vec3 acc = vec3(0.0);
  for (int i = 0; i < 64; i++) {
    if (i >= taps) break;
    uv -= delta;
    acc += texture(tex0, uv).rgb * illum;
    illum *= params.y;
  }
  float dist = length(v_uv - light);
  float falloff = 1.0 - smoothstep(0.5, 1.4, dist);
  frag_color = vec4(acc * (params.z / params.w) * conf * (0.4 + 0.6 * falloff), 1.0);
}
)";

// Screen-space reflection trace at half resolution. Rebuilds view-space
// positions from the depth buffer, estimates normals from depth derivatives,
// reflects upward-facing surfaces and marches the ray against the depth buffer
// with a per-pixel jitter (stochastic; the compose pass blurs the noise).
// Output: rgb = reflected color * weight, a = weight.
// proj:   x tan(fovY / 2), y aspect, z near, w far.
// params: x steps (<= 64), y ray length scale (relative to depth), z frame, w floor threshold.
inline constexpr std::string_view SssrTrace = R"(
uniform sampler2D tex0;
uniform sampler2D depthTex;
uniform vec4 proj;
uniform vec4 params;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

float stored_depth(vec2 uv) {
  ivec2 size = textureSize(depthTex, 0);
  return texelFetch(depthTex, clamp(ivec2(uv * vec2(size)), ivec2(0), size - ivec2(1)), 0).r;
}
float view_z(float d) { return proj.z * proj.w / (proj.z + d * (proj.w - proj.z)); }
vec3 view_pos(vec2 uv, float z) {
  return vec3((uv.x * 2.0 - 1.0) * proj.x * proj.y * z, (1.0 - uv.y * 2.0) * proj.x * z, z);
}
vec2 project(vec3 p) {
  float inv = 1.0 / max(p.z, 0.0001);
  return vec2(p.x * inv / (proj.x * proj.y) * 0.5 + 0.5, 0.5 - p.y * inv / proj.x * 0.5);
}
vec3 pos_at(vec2 uv) { return view_pos(uv, view_z(stored_depth(uv))); }

void main() {
  frag_color = vec4(0.0);
  float d0 = stored_depth(v_uv);
  if (d0 <= 0.000002) return;

  // Two texels apart: less depth quantization noise in the normals.
  vec2 ts = 2.0 / vec2(textureSize(depthTex, 0));
  vec3 P = view_pos(v_uv, view_z(d0));
  vec3 pr = pos_at(v_uv + vec2(ts.x, 0.0));
  vec3 pl = pos_at(v_uv - vec2(ts.x, 0.0));
  vec3 pd = pos_at(v_uv + vec2(0.0, ts.y));
  vec3 pu = pos_at(v_uv - vec2(0.0, ts.y));
  vec3 dx = abs(pr.z - P.z) < abs(P.z - pl.z) ? pr - P : P - pl;
  vec3 dy = abs(pd.z - P.z) < abs(P.z - pu.z) ? pd - P : P - pu;
  vec3 cr = cross(dx, dy);
  float cl = length(cr);
  if (cl < 0.000000001) return;
  vec3 N = cr / cl;
  if (dot(N, P) > 0.0) N = -N;

  float floorW = smoothstep(params.w, params.w + 0.25, N.y);
  if (floorW <= 0.0) return;

  vec3 V = normalize(P);
  vec3 R = reflect(V, N);
  if (R.z < 0.05) return;

  float steps = params.x;
  float rayLen = P.z * params.y;
  vec3 origin = P + N * (P.z * 0.006);
  // Jitter is static per pixel: without temporal filtering a moving one flickers.
  float j = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));

  vec3 hitColor = vec3(0.0);
  float hit = 0.0;
  float prevT = 0.0;
  float prevZ = origin.z;
  for (int i = 0; i < 64; i++) {
    if (float(i) >= steps) break;
    float t = (float(i) + 0.5 + 0.5 * j) / steps;
    t = t * t;
    vec3 Q = origin + R * (rayLen * t);
    if (Q.z <= 0.01) break;
    vec2 uv = project(Q);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) break;
    float diff = Q.z - view_z(stored_depth(uv));
    // The thickness covers the whole step, so thin gaps between steps are not missed.
    if (diff > 0.0 && diff < Q.z * 0.03 + abs(Q.z - prevZ)) {
      float lo = prevT;
      float hi = t;
      for (int k = 0; k < 6; k++) {
        float mid = 0.5 * (lo + hi);
        vec3 M = origin + R * (rayLen * mid);
        if (M.z > view_z(stored_depth(project(M)))) hi = mid;
        else lo = mid;
      }
      vec2 hitUv = project(origin + R * (rayLen * hi));
      float edge = min(min(hitUv.x, 1.0 - hitUv.x), min(hitUv.y, 1.0 - hitUv.y));
      hit = smoothstep(0.0, 0.12, edge) * (1.0 - smoothstep(0.7, 1.0, hi));
      hitColor = texture(tex0, hitUv).rgb;
      break;
    }
    prevT = t;
    prevZ = Q.z;
  }
  if (hit <= 0.0) return;

  float fres = pow(1.0 - clamp(dot(N, -V), 0.0, 1.0), 3.0);
  float w = hit * floorW * (0.45 + 0.55 * fres);
  frag_color = vec4(hitColor * w, w);
}
)";

// Screen-space dynamic lighting at half resolution: bright pixels nearby act as
// small lights for the surfaces facing them.
// proj as in SssrTrace. params: x samples (<= 32), y radius (fraction of height).
inline constexpr std::string_view Ssdl = R"(
uniform sampler2D tex0;
uniform sampler2D depthTex;
uniform vec4 proj;
uniform vec4 params;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

float stored_depth(vec2 uv) {
  ivec2 size = textureSize(depthTex, 0);
  return texelFetch(depthTex, clamp(ivec2(uv * vec2(size)), ivec2(0), size - ivec2(1)), 0).r;
}
float view_z(float d) { return proj.z * proj.w / (proj.z + d * (proj.w - proj.z)); }
vec3 pos_at(vec2 uv) {
  float z = view_z(stored_depth(uv));
  return vec3((uv.x * 2.0 - 1.0) * proj.x * proj.y * z, (1.0 - uv.y * 2.0) * proj.x * z, z);
}

void main() {
  frag_color = vec4(0.0, 0.0, 0.0, 1.0);
  if (stored_depth(v_uv) <= 0.000002) return;
  vec2 ts = 2.0 / vec2(textureSize(depthTex, 0));
  vec3 P = pos_at(v_uv);
  vec3 pr = pos_at(v_uv + vec2(ts.x, 0.0));
  vec3 pl = pos_at(v_uv - vec2(ts.x, 0.0));
  vec3 pd = pos_at(v_uv + vec2(0.0, ts.y));
  vec3 pu = pos_at(v_uv - vec2(0.0, ts.y));
  vec3 dx = abs(pr.z - P.z) < abs(P.z - pl.z) ? pr - P : P - pl;
  vec3 dy = abs(pd.z - P.z) < abs(P.z - pu.z) ? pd - P : P - pu;
  vec3 cr = cross(dx, dy);
  float cl = length(cr);
  if (cl < 0.000000001) return;
  vec3 N = cr / cl;
  if (dot(N, P) > 0.0) N = -N;

  float spin = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
  vec3 acc = vec3(0.0);
  for (int i = 0; i < 32; i++) {
    if (float(i) >= params.x) break;
    float r = sqrt((float(i) + 0.5) / params.x) * params.y;
    float a = spin + float(i) * 2.3999632;
    vec2 uv = v_uv + vec2(cos(a) / proj.y, sin(a)) * r;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) continue;
    if (stored_depth(uv) <= 0.000002) continue;
    vec3 c = texture(tex0, uv).rgb;
    float lum = dot(c, vec3(0.299, 0.587, 0.114));
    vec3 L = pos_at(uv) - P;
    float len = length(L);
    float ndl = max(dot(N, L / max(len, 0.0001)) + 0.15, 0.0);
    float reach = len / (P.z * 0.2);
    acc += c * smoothstep(0.45, 0.9, lum) * ndl / (1.0 + reach * reach);
  }
  frag_color = vec4(min(acc * (4.0 / params.x), vec3(1.0)), 1.0);
}
)";

// Bloom bright pass, four taps down to quarter resolution. params: x threshold.
inline constexpr std::string_view BloomBright = R"(
uniform sampler2D tex0;
uniform vec4 params;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
void main() {
  vec2 t = 1.0 / vec2(textureSize(tex0, 0));
  vec3 c = 0.25 * (texture(tex0, v_uv + vec2(-t.x, -t.y)).rgb + texture(tex0, v_uv + vec2(t.x, -t.y)).rgb +
                   texture(tex0, v_uv + vec2(-t.x, t.y)).rgb + texture(tex0, v_uv + vec2(t.x, t.y)).rgb);
  float l = max(c.r, max(c.g, c.b));
  frag_color = vec4(c * smoothstep(params.x, params.x + 0.25, l), 1.0);
}
)";

// One direction of a 9-tap Gaussian. params: xy step in UV.
inline constexpr std::string_view Blur = R"(
uniform sampler2D tex0;
uniform vec4 params;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
void main() {
  vec3 c = texture(tex0, v_uv).rgb * 0.227027;
  c += (texture(tex0, v_uv + params.xy * 1.3846).rgb + texture(tex0, v_uv - params.xy * 1.3846).rgb) * 0.316216;
  c += (texture(tex0, v_uv + params.xy * 3.2308).rgb + texture(tex0, v_uv - params.xy * 3.2308).rgb) * 0.070270;
  frag_color = vec4(c, 1.0);
}
)";

// Full-resolution composite of the scene with all effects. Strength 0 = off.
// params: x SSSR, y SSGR, zw SSSR texel size. params2: x SSDL, y bloom.
inline constexpr std::string_view Compose = R"(
uniform sampler2D tex0;
uniform sampler2D sssrTex;
uniform sampler2D raysTex;
uniform sampler2D lightTex;
uniform sampler2D bloomTex;
uniform vec4 params;
uniform vec4 params2;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
void main() {
  vec3 c = texture(tex0, v_uv).rgb;
  if (params2.x > 0.0) {
    vec2 t = 3.0 / vec2(textureSize(lightTex, 0));
    vec3 l = texture(lightTex, v_uv).rgb * 0.2;
    l += 0.2 * (texture(lightTex, v_uv + vec2(t.x, t.y)).rgb + texture(lightTex, v_uv + vec2(-t.x, t.y)).rgb +
                texture(lightTex, v_uv + vec2(t.x, -t.y)).rgb + texture(lightTex, v_uv - t).rgb);
    c += l * (c + 0.15) * params2.x;
  }
  if (params.x > 0.0) {
    vec4 r = vec4(0.0);
    for (int y = -2; y <= 2; y++)
      for (int x = -2; x <= 2; x++) {
        float w = (3.0 - abs(float(x))) * (3.0 - abs(float(y))) / 81.0;
        r += texture(sssrTex, v_uv + vec2(float(x), float(y)) * params.zw) * w;
      }
    if (r.a > 0.001)
      c = mix(c, r.rgb / r.a, clamp(r.a * params.x, 0.0, 0.9));
  }
  if (params.y > 0.0)
    c += texture(raysTex, v_uv).rgb * params.y;
  if (params2.y > 0.0)
    c += texture(bloomTex, v_uv).rgb * params2.y * (1.0 - clamp(c, 0.0, 1.0));
  frag_color = vec4(c, 1.0);
}
)";
// Display upscale to 720p, only used when MH3/shaders/Upscale.glsl exists.
inline constexpr std::string_view Upscale = R"(
uniform sampler2D tex0;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

// Upscale ke 720p: bilinear + penajaman adaptif, hanya 5 sampel per piksel.
const float TAJAM = 0.18;  // 0 = halus, maksimum sekitar 0.22

void main() {
  vec2 t = 1.0 / vec2(textureSize(tex0, 0));
  vec3 c = texture(tex0, v_uv).rgb;
  vec3 n = texture(tex0, v_uv - vec2(0.0, t.y)).rgb;
  vec3 s = texture(tex0, v_uv + vec2(0.0, t.y)).rgb;
  vec3 w = texture(tex0, v_uv - vec2(t.x, 0.0)).rgb;
  vec3 e = texture(tex0, v_uv + vec2(t.x, 0.0)).rgb;
  vec3 lo = min(c, min(min(n, s), min(w, e)));
  vec3 hi = max(c, max(max(n, s), max(w, e)));
  vec3 amp = sqrt(clamp(min(lo, 1.0 - hi) / max(hi, vec3(0.0001)), 0.0, 1.0));
  vec3 k = -amp * TAJAM;
  vec3 out_c = (c + (n + s + w + e) * k) / (1.0 + 4.0 * k);
  frag_color = vec4(clamp(out_c, lo, hi), 1.0);
}
)";

} // namespace aurora::gfx::post_fx::shaders
