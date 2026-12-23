#pragma once

#include "../gl/gl.hpp"

namespace aurora::gfx {
// 0 = off, 1 = low, 2 = medium, 3 = high. Both default to off. Any thread.
void set_ssgr_level(int level);
int get_ssgr_level();
void set_sssr_level(int level);
int get_sssr_level();
// Applies the effects to the frame buffer in place, between the 3D scene and the HUD.
void apply_post_fx_scene();
void set_ssdl_level(int level);
int get_ssdl_level();
void set_ssbloom_level(int level);
int get_ssbloom_level();

// Camera guess used to rebuild view space for SSSR. Defaults: 50 deg, 10, 20000.
void set_post_fx_projection(float fovYDegrees, float nearZ, float farZ);

// Render thread only. Runs the enabled effects on `color` (the EFB color
// target) and returns the texture to present. Returns `color` unchanged when
// both effects are off or the depth buffer does not match `color`.
gl::TexturePtr apply_post_fx(const gl::TexturePtr& color);
} // namespace aurora::gfx
