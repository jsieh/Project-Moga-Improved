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
// params: x steps (<= 40), y ray length scale (relative to depth), z frame, w floor threshold.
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

  vec2 ts = 1.0 / vec2(textureSize(depthTex, 0));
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
  vec3 origin = P + N * (P.z * 0.004);
  float j = fract(52.9829189 * fract(dot(gl_FragCoord.xy + vec2(params.z * 37.0, params.z * 17.0), vec2(0.06711056, 0.00583715))));

  vec3 hitColor = vec3(0.0);
  float hit = 0.0;
  for (int i = 0; i < 40; i++) {
    if (float(i) >= steps) break;
    float t = (float(i) + j + 1.0) / steps;
    t = t * t;
    vec3 Q = origin + R * (rayLen * t);
    if (Q.z <= 0.01) break;
    vec2 uv = project(Q);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) break;
    float sceneZ = view_z(stored_depth(uv));
    float diff = Q.z - sceneZ;
    float thick = Q.z * 0.035 + rayLen * 0.02;
    if (diff > 0.0 && diff < thick) {
      float edge = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
      hit = smoothstep(0.0, 0.12, edge) * (1.0 - t);
      hitColor = texture(tex0, uv).rgb;
      break;
    }
  }
  if (hit <= 0.0) return;

  float fres = pow(1.0 - clamp(dot(N, -V), 0.0, 1.0), 3.0);
  float w = hit * floorW * (0.15 + 0.85 * fres);
  frag_color = vec4(hitColor * w, w);
}
)";

// Full-resolution composite of the scene with both effects.
// params: x SSSR strength (0 = off), y SSGR strength (0 = off), zw SSSR texel size.
inline constexpr std::string_view Compose = R"(
uniform sampler2D tex0;
uniform sampler2D sssrTex;
uniform sampler2D raysTex;
uniform vec4 params;
in vec2 v_uv;
layout(location = 0) out vec4 frag_color;
void main() {
  vec3 c = texture(tex0, v_uv).rgb;
  if (params.x > 0.0) {
    vec2 t = params.zw;
    vec4 r = texture(sssrTex, v_uv) * 0.4 +
             0.15 * (texture(sssrTex, v_uv + vec2(t.x, 0.0)) + texture(sssrTex, v_uv - vec2(t.x, 0.0)) +
                     texture(sssrTex, v_uv + vec2(0.0, t.y)) + texture(sssrTex, v_uv - vec2(0.0, t.y)));
    if (r.a > 0.001)
      c = mix(c, r.rgb / r.a, clamp(r.a * params.x, 0.0, 1.0));
  }
  if (params.y > 0.0)
    c += texture(raysTex, v_uv).rgb * params.y;
  frag_color = vec4(c, 1.0);
}
)";
} // namespace aurora::gfx::post_fx::shaders
