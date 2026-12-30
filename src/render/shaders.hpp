#pragma once

namespace ch::shaders {

// Fullscreen bright minimalist sky background + subtle 3D globe Fresnel halo
inline constexpr const char* kSkyVert = R"GLSL(
#version 330 core
out vec2 v_uv;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    v_uv = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.9999, 1.0);
}
)GLSL";

inline constexpr const char* kSkyFrag = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform float u_aspect;
uniform float u_morph_t;
uniform float u_globe_ndc_r;
uniform vec3 u_sky_top;
uniform vec3 u_sky_bot;
uniform vec3 u_halo_col;
out vec4 frag_color;
void main() {
    vec3 bg = mix(u_sky_bot, u_sky_top, clamp(v_uv.y * 0.92 + 0.08, 0.0, 1.0));

    // Subtle soft atmospheric halo around the 3D globe (fades cleanly in 2D mode)
    vec2 p = (v_uv - 0.5) * vec2(u_aspect, 1.0);
    float d = length(p);
    float r = u_globe_ndc_r * 0.5;
    float halo = exp(-max(0.0, d - r * 0.96) * 7.5) * 0.55;
    bg = mix(bg, u_halo_col, halo * (1.0 - u_morph_t) * smoothstep(r * 0.7, r * 1.02, d));

    frag_color = vec4(bg, 1.0);
}
)GLSL";

// Shared 3D <-> 2D morph math inside vertex shaders:
// Converts unit-sphere point `s` into camera-focus frame (u_right, u_up, u_forward)
// and interpolates smoothly between 3D sphere and flat azimuthal equidistant plane!
inline constexpr const char* kWorldTileVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_sphere_pos;
layout(location = 1) in vec3 a_tile_center;
layout(location = 2) in float a_altitude;
layout(location = 3) in float a_edge_dist; // 0 at center, 1 at hex edge
layout(location = 4) in vec2 a_local_uv;   // tile-local 2D coord for hatching

// Dynamic per-vertex attributes (packed per tile)
layout(location = 5) in vec4 a_base_color;
layout(location = 6) in vec4 a_capture_color;
layout(location = 7) in vec4 a_state_params; // x=cap_prog, y=stab_frac, z=scorch, w=highlight
layout(location = 8) in vec2 a_tex_uv;

uniform mat4 u_view_proj;
uniform vec3 u_right;
uniform vec3 u_up;
uniform vec3 u_forward;
uniform float u_morph_t;

out vec4 v_base_color;
out vec4 v_capture_color;
out vec4 v_state_params;
out float v_edge_dist;
out vec2 v_local_uv;
out vec2 v_tex_uv;
out vec3 v_normal_cam;
out float v_cull;

vec3 sphere_to_cam_local(vec3 p) {
    return vec3(dot(p, u_right), dot(p, u_up), dot(p, u_forward));
}

vec3 morph_point(vec3 sp, float alt) {
    vec3 loc = sphere_to_cam_local(normalize(sp));
    // 3D sphere position in camera-local frame
    float r3 = 1.0 + alt * 0.032;
    vec3 p3 = loc * r3;

    // 2D azimuthal equidistant projection centered at focus (z = 0)
    float rxy = length(loc.xy);
    float theta = atan(rxy, loc.z); // 0 at center, pi at antipode
    vec2 dir2 = rxy > 1e-6 ? (loc.xy / rxy) : vec2(1.0, 0.0);
    vec3 p2 = vec3(dir2 * theta, alt * 0.008);

    return mix(p3, p2, u_morph_t);
}

void main() {
    vec3 center_loc = sphere_to_cam_local(normalize(a_tile_center));
    // Cull far antipode tiles in 2D mode to eliminate wrap-around fold
    float cull_thresh = mix(-1.2, -0.35, u_morph_t);
    v_cull = center_loc.z - cull_thresh;

    vec3 pos = morph_point(a_sphere_pos, a_altitude);
    gl_Position = u_view_proj * vec4(pos, 1.0);

    vec3 n3 = normalize(sphere_to_cam_local(normalize(a_tile_center)));
    v_normal_cam = normalize(mix(n3, vec3(0.0, 0.0, 1.0), u_morph_t));

    v_base_color = a_base_color;
    v_capture_color = a_capture_color;
    v_state_params = a_state_params;
    v_edge_dist = a_edge_dist;
    v_local_uv = a_local_uv;
    v_tex_uv = a_tex_uv;
}
)GLSL";

inline constexpr const char* kWorldTileFrag = R"GLSL(
#version 330 core
in vec4 v_base_color;
in vec4 v_capture_color;
in vec4 v_state_params; // x=cap_prog, y=stab_frac, z=scorch, w=highlight
in float v_edge_dist;
in vec2 v_local_uv;
in vec2 v_tex_uv;
in vec3 v_normal_cam;
in float v_cull;

uniform float u_time;
uniform float u_morph_t;
uniform int u_use_tex;
uniform int u_overlay_only;
uniform float u_tex_alpha;
uniform sampler2D u_tex;

out vec4 frag_color;

void main() {
    if (v_cull < 0.0) discard;

    vec3 col = v_base_color.rgb;
    float out_alpha = 1.0;
    if (u_use_tex != 0 && v_edge_dist >= -0.5) {
        vec4 tx = texture(u_tex, v_tex_uv);
        if (u_overlay_only != 0) {
            out_alpha = clamp(tx.a * u_tex_alpha, 0.0, 1.0);
            if (out_alpha < 0.01) discard;
            col = tx.rgb;
        } else {
            col = mix(col, tx.rgb, clamp(tx.a * u_tex_alpha, 0.0, 1.0));
        }
    }

    // Soft minimalist directional shading (stronger on 3D globe, crisp flat in 2D)
    vec3 light_dir = normalize(vec3(0.45, 0.55, 0.78));
    float ndl = clamp(dot(normalize(v_normal_cam), light_dir), 0.0, 1.0);
    float shade = mix(0.84 + 0.20 * ndl, 0.96 + 0.05 * ndl, u_morph_t);
    col *= shade;

    // Clean subtle Fresnel atmospheric tint near limb of 3D globe
    float rim = pow(1.0 - max(0.0, v_normal_cam.z), 3.0);
    col = mix(col, vec3(0.72, 0.85, 0.98), rim * 0.28 * (1.0 - u_morph_t));

    // Nuclear scorch tint
    float scorch = v_state_params.z;
    if (scorch > 0.01) {
        vec3 ash = vec3(0.24, 0.21, 0.20);
        col = mix(col, ash, clamp(scorch * 0.65, 0.0, 0.68));
    }

    // Solid side skirt base below raised hex edges (no hatching or bevel ring)
    if (v_edge_dist < -0.5) {
        if (u_overlay_only != 0) discard;
        float depth_t = clamp(-v_edge_dist - 1.0, 0.0, 1.0);
        vec3 skirt_col = col * mix(0.82, 0.64, depth_t);
        frag_color = vec4(skirt_col, 1.0);
        return;
    }

    // Progressive diagonal dashed hatching during active territory capture
    float cap_prog = v_state_params.x;
    if (cap_prog > 0.01) {
        float fill_coord = clamp((v_local_uv.x + v_local_uv.y) * 0.35 + 0.5, 0.0, 1.0);
        float filled = 1.0 - smoothstep(cap_prog - 0.04, cap_prog + 0.04, fill_coord);
        float stripe = fract((v_local_uv.x + v_local_uv.y) * 5.2 - u_time * 0.50);
        float dash = step(0.38, fract((v_local_uv.x - v_local_uv.y) * 4.5));
        float stripe_mask = step(stripe, 0.50) * (0.68 + 0.32 * dash);
        float subtle_pending = step(stripe, 0.28) * 0.20;
        float strength = mix(subtle_pending, stripe_mask * 0.72, filled);
        col = mix(col, v_capture_color.rgb, strength);
    }

    // Stabilization cooldown hatching (post-capture build lockout)
    float stab_frac = v_state_params.y;
    if (stab_frac > 0.01) {
        float s1 = fract((v_local_uv.x - v_local_uv.y) * 6.0);
        float d1 = step(0.42, fract((v_local_uv.x + v_local_uv.y) * 4.0));
        float smask = step(s1, 0.34) * d1;
        col = mix(col, vec3(0.18, 0.22, 0.28), smask * 0.42);
    }

    // Crisp minimalist hex grid bevel
    float edge_line = smoothstep(0.915, 0.985, v_edge_dist);
    col = mix(col, col * 0.80, edge_line * 0.55);

    // Selection / hover highlight ring
    float hi = v_state_params.w;
    if (hi > 0.01) {
        float ring = smoothstep(0.76, 0.90, v_edge_dist);
        vec3 hi_col = hi > 1.5 ? vec3(0.10, 0.62, 0.98) : (hi > 0.7 ? vec3(1.0, 0.88, 0.25) : vec3(1.0, 1.0, 1.0));
        col = mix(col, hi_col, ring * 0.82 + 0.10);
    }

    frag_color = vec4(col, out_alpha);
}
)GLSL";

// Miniature 3D/2.5D architectural buildings morphed identically with the globe/2D map
inline constexpr const char* kBuildingVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_sphere_pos;
layout(location = 1) in vec3 a_tile_center;
layout(location = 2) in float a_altitude;
layout(location = 3) in vec3 a_normal;
layout(location = 4) in vec4 a_color;

uniform mat4 u_view_proj;
uniform vec3 u_right;
uniform vec3 u_up;
uniform vec3 u_forward;
uniform float u_morph_t;

out vec4 v_color;
out vec3 v_normal_cam;
out float v_cull;

vec3 to_local(vec3 p) {
    return vec3(dot(p, u_right), dot(p, u_up), dot(p, u_forward));
}

void main() {
    vec3 cl = to_local(normalize(a_tile_center));
    float cull_thresh = mix(-0.08, -0.35, u_morph_t);
    v_cull = cl.z - cull_thresh;

    vec3 loc = to_local(normalize(a_sphere_pos));
    vec3 p3 = loc * (1.0 + a_altitude * 0.032);
    float rxy = length(loc.xy);
    float theta = atan(rxy, loc.z);
    vec2 dir2 = rxy > 1e-6 ? (loc.xy / rxy) : vec2(1.0, 0.0);
    vec3 p2 = vec3(dir2 * theta, a_altitude * 0.014);

    vec3 pos = mix(p3, p2, u_morph_t);
    gl_Position = u_view_proj * vec4(pos, 1.0);
    v_normal_cam = normalize(to_local(a_normal));
    v_color = a_color;
}
)GLSL";

inline constexpr const char* kBuildingFrag = R"GLSL(
#version 330 core
in vec4 v_color;
in vec3 v_normal_cam;
in float v_cull;

uniform float u_lod_alpha;
out vec4 frag_color;

void main() {
    if (v_cull < 0.0) discard;
    vec3 light_dir = normalize(vec3(0.45, 0.55, 0.78));
    float ndl = clamp(dot(normalize(v_normal_cam), light_dir), 0.0, 1.0);
    float shade = 0.72 + 0.34 * ndl;
    float a = v_color.a * u_lod_alpha;
    if (a < 0.01) discard;
    frag_color = vec4(v_color.rgb * shade, a);
}
)GLSL";

// Overlay line/ribbon shader for country borders, dotted A* paths, logistics arcs, tracers
inline constexpr const char* kOverlayVert = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_sphere_pos;
layout(location = 1) in float a_altitude;
layout(location = 2) in vec4 a_color;
layout(location = 3) in float a_dash_u;

uniform mat4 u_view_proj;
uniform vec3 u_right;
uniform vec3 u_up;
uniform vec3 u_forward;
uniform float u_morph_t;

out vec4 v_color;
out float v_dash_u;
out float v_cull;

void main() {
    vec3 sp = normalize(a_sphere_pos);
    vec3 loc = vec3(dot(sp, u_right), dot(sp, u_up), dot(sp, u_forward));
    float cull_thresh = mix(-0.08, -0.35, u_morph_t);
    v_cull = loc.z - cull_thresh;

    vec3 p3 = loc * (1.0 + a_altitude * 0.036);
    float rxy = length(loc.xy);
    float theta = atan(rxy, loc.z);
    vec2 dir2 = rxy > 1e-6 ? (loc.xy / rxy) : vec2(1.0, 0.0);
    vec3 p2 = vec3(dir2 * theta, a_altitude * 0.022);
    vec3 pos = mix(p3, p2, u_morph_t);

    gl_Position = u_view_proj * vec4(pos, 1.0);
    v_color = a_color;
    v_dash_u = a_dash_u;
}
)GLSL";

inline constexpr const char* kOverlayFrag = R"GLSL(
#version 330 core
in vec4 v_color;
in float v_dash_u;
in float v_cull;
uniform float u_dash_mode; // 0=solid, 1=dotted/dashed path, 2=animated logistics
uniform float u_time;
out vec4 frag_color;
void main() {
    if (v_cull < 0.0) discard;
    float alpha = v_color.a;
    if (u_dash_mode > 0.5 && u_dash_mode < 1.5) {
        if (fract(v_dash_u * 2.2 - u_time * 1.4) > 0.52) discard;
    } else if (u_dash_mode >= 1.5) {
        if (fract(v_dash_u * 1.8 - u_time * 1.1) > 0.45) discard;
    }
    frag_color = vec4(v_color.rgb, alpha);
}
)GLSL";

// Separable Gaussian/Kawase blur pass for genuine frosted backdrop blur
inline constexpr const char* kBlurVert = R"GLSL(
#version 330 core
out vec2 v_uv;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    v_uv = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)GLSL";

inline constexpr const char* kBlurFrag = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec2 u_dir; // (1/w, 0) or (0, 1/h) scaled by radius
out vec4 frag_color;
void main() {
    vec3 sum = texture(u_tex, v_uv).rgb * 0.227027;
    sum += texture(u_tex, v_uv + u_dir * 1.384615).rgb * 0.316216;
    sum += texture(u_tex, v_uv - u_dir * 1.384615).rgb * 0.316216;
    sum += texture(u_tex, v_uv + u_dir * 3.230769).rgb * 0.070270;
    sum += texture(u_tex, v_uv - u_dir * 3.230769).rgb * 0.070270;
    frag_color = vec4(sum, 1.0);
}
)GLSL";

// Liquid Glass / Glassmorphism SDF UI Shader
// Samples blurred scene texture with subtle edge refraction, light milky tint,
// top-edge specular sheen, thin bright rim highlight, and soft drop shadow!
inline constexpr const char* kGlassVert = R"GLSL(
#version 330 core
layout(location = 0) in vec2 a_pos;
uniform vec2 u_viewport;
out vec2 v_screen_pos;
void main() {
    v_screen_pos = a_pos;
    vec2 ndc = (a_pos / u_viewport) * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
}
)GLSL";

inline constexpr const char* kGlassFrag = R"GLSL(
#version 330 core
in vec2 v_screen_pos;
uniform vec2 u_viewport;
uniform sampler2D u_blur_tex;
uniform vec4 u_rect;        // x, y, w, h in screen px (top-left origin)
uniform float u_radius;
uniform vec4 u_tint;        // rgba tint
uniform vec4 u_border_col;  // rgba rim highlight
uniform float u_is_glass;   // 1.0 = frosted glass panel, 0.0 = solid rounded SDF shape
uniform float u_shadow;     // shadow opacity

out vec4 frag_color;

float rounded_box_sdf(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

void main() {
    vec2 half_sz = u_rect.zw * 0.5;
    vec2 center = u_rect.xy + half_sz;
    vec2 p = v_screen_pos - center;
    float d = rounded_box_sdf(p, half_sz, min(u_radius, min(half_sz.x, half_sz.y)));

    if (u_is_glass < 0.5) {
        // Crisp rounded flat badge / icon / swatch
        float cov = 1.0 - smoothstep(-0.75, 0.85, d);
        float border_band = smoothstep(-2.0, -0.6, d) * cov;
        vec3 col = mix(u_tint.rgb, u_border_col.rgb, border_band * u_border_col.a);
        float a = u_tint.a * cov;
        if (a < 0.004) discard;
        frag_color = vec4(col, a);
        return;
    }

    // Soft outer drop shadow
    float shadow_alpha = 0.0;
    if (d > 0.0) {
        float sd = rounded_box_sdf(p - vec2(0.0, 4.0), half_sz, min(u_radius, min(half_sz.x, half_sz.y)));
        shadow_alpha = exp(-max(0.0, sd) * 0.14) * u_shadow;
        if (shadow_alpha < 0.005) discard;
        frag_color = vec4(0.09, 0.16, 0.27, shadow_alpha);
        return;
    }

    float cov = 1.0 - smoothstep(-1.0, 0.4, d);
    vec2 uv = vec2(v_screen_pos.x / u_viewport.x, 1.0 - v_screen_pos.y / u_viewport.y);

    // Subtle liquid refraction offset near rounded rim
    vec2 grad = normalize(p + vec2(1e-4));
    float rim_factor = smoothstep(-18.0, 0.0, d);
    vec2 refr_uv = clamp(uv - grad * rim_factor * 0.0032, vec2(0.002), vec2(0.998));
    vec3 backdrop = texture(u_blur_tex, refr_uv).rgb;

    // Bright milky frosted glass composite
    vec3 glass = mix(backdrop, u_tint.rgb, u_tint.a);

    // Top-left liquid glass specular sheen
    float top_sheen = pow(clamp(1.0 - (v_screen_pos.y - u_rect.y) / max(1.0, u_rect.w * 0.65), 0.0, 1.0), 2.2);
    glass += vec3(1.0) * top_sheen * 0.17;

    // Subtle bottom inner tint for depth
    float bot_inner = smoothstep(-10.0, 0.0, d) * clamp((v_screen_pos.y - center.y) / max(1.0, half_sz.y), 0.0, 1.0);
    glass = mix(glass, vec3(0.76, 0.84, 0.94), bot_inner * 0.18);

    // Crisp luminous 1.4px inner border rim
    float rim = smoothstep(-2.1, -0.5, d);
    glass = mix(glass, u_border_col.rgb, rim * u_border_col.a);

    frag_color = vec4(glass, cov);
}
)GLSL";

// Screen-space textured quad shader (UTF-8 text)
inline constexpr const char* kTextVert = R"GLSL(
#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
uniform vec2 u_viewport;
out vec2 v_uv;
void main() {
    v_uv = a_uv;
    vec2 ndc = (a_pos / u_viewport) * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
}
)GLSL";

inline constexpr const char* kTextFrag = R"GLSL(
#version 330 core
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec4 u_color;
out vec4 frag_color;
void main() {
    vec4 t = texture(u_tex, v_uv);
    float a = t.a * u_color.a;
    if (a < 0.01) discard;
    frag_color = vec4(t.rgb * u_color.rgb, a);
}
)GLSL";

// Antialiased 2D SDF vector icon primitive shader (capsules, triangles, circular arcs/rings)
inline constexpr const char* kVectorVert = R"GLSL(
#version 330 core
layout(location = 0) in vec2 a_pos;
uniform vec2 u_viewport;
out vec2 v_screen_pos;
void main() {
    v_screen_pos = a_pos;
    vec2 ndc = (a_pos / u_viewport) * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
}
)GLSL";

inline constexpr const char* kVectorFrag = R"GLSL(
#version 330 core
in vec2 v_screen_pos;
uniform int u_shape_type; // 0=capsule, 1=triangle, 2=arc/ring
uniform vec2 u_p0;
uniform vec2 u_p1;
uniform vec2 u_p2;
uniform float u_r;
uniform float u_stroke;
uniform vec2 u_angles;    // a0, a1 in radians for arc
uniform vec4 u_color;
out vec4 frag_color;

float sd_segment(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    float denom = max(dot(ba, ba), 1e-6);
    float h = clamp(dot(pa, ba) / denom, 0.0, 1.0);
    return length(pa - ba * h);
}

float sd_triangle(vec2 p, vec2 p0, vec2 p1, vec2 p2) {
    vec2 e0 = p1 - p0, e1 = p2 - p1, e2 = p0 - p2;
    vec2 v0 = p - p0, v1 = p - p1, v2 = p - p2;
    vec2 pq0 = v0 - e0 * clamp(dot(v0, e0) / max(dot(e0, e0), 1e-6), 0.0, 1.0);
    vec2 pq1 = v1 - e1 * clamp(dot(v1, e1) / max(dot(e1, e1), 1e-6), 0.0, 1.0);
    vec2 pq2 = v2 - e2 * clamp(dot(v2, e2) / max(dot(e2, e2), 1e-6), 0.0, 1.0);
    float s = sign(e0.x * e2.y - e0.y * e2.x);
    vec2 d = min(min(vec2(dot(pq0, pq0), s * (v0.x * e0.y - v0.y * e0.x)),
                     vec2(dot(pq1, pq1), s * (v1.x * e1.y - v1.y * e1.x))),
                     vec2(dot(pq2, pq2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

void main() {
    float d = 100.0;
    if (u_shape_type == 0) {
        d = sd_segment(v_screen_pos, u_p0, u_p1) - u_r;
    } else if (u_shape_type == 1) {
        d = sd_triangle(v_screen_pos, u_p0, u_p1, u_p2);
    } else {
        vec2 dp = v_screen_pos - u_p0;
        float dist = length(dp);
        float ring_d = abs(dist - u_r) - u_stroke * 0.5;
        float span = u_angles.y - u_angles.x;
        if (span >= 6.20) {
            d = ring_d;
        } else {
            float ang = atan(dp.y, dp.x);
            float mid = (u_angles.x + u_angles.y) * 0.5;
            float half_s = span * 0.5;
            float diff = abs(mod(ang - mid + 3.14159265 * 3.0, 6.28318530) - 3.14159265);
            if (diff <= half_s) {
                d = ring_d;
            } else {
                vec2 e0 = u_p0 + vec2(cos(u_angles.x), sin(u_angles.x)) * u_r;
                vec2 e1 = u_p0 + vec2(cos(u_angles.y), sin(u_angles.y)) * u_r;
                d = min(length(v_screen_pos - e0), length(v_screen_pos - e1)) - u_stroke * 0.5;
            }
        }
    }
    float cov = 1.0 - smoothstep(-0.65, 0.75, d);
    float a = u_color.a * cov;
    if (a < 0.005) discard;
    frag_color = vec4(u_color.rgb, a);
}
)GLSL";

inline constexpr const char* kTexQuadVert = R"GLSL(
#version 330 core
layout(location = 0) in vec2 a_pos;
uniform vec2 u_viewport;
uniform vec4 u_rect;
out vec2 v_screen_pos;
out vec2 v_uv;
void main() {
    v_screen_pos = a_pos;
    v_uv = (a_pos - u_rect.xy) / max(u_rect.zw, vec2(1.0));
    vec2 ndc = (a_pos / u_viewport) * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
}
)GLSL";

inline constexpr const char* kTexQuadFrag = R"GLSL(
#version 330 core
in vec2 v_screen_pos;
in vec2 v_uv;
uniform vec4 u_rect;
uniform float u_radius;
uniform float u_alpha;
uniform vec4 u_tint;
uniform sampler2D u_tex;
out vec4 frag_color;

float sd_round_box(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    vec2 half_sz = u_rect.zw * 0.5;
    vec2 center = u_rect.xy + half_sz;
    float r = clamp(u_radius, 0.0, min(half_sz.x, half_sz.y));
    float d = sd_round_box(v_screen_pos - center, half_sz, r);
    float mask = 1.0 - smoothstep(-0.75, 0.75, d);
    if (mask < 0.01) discard;
    vec4 tx = texture(u_tex, clamp(v_uv, vec2(0.0), vec2(1.0)));
    float a = tx.a * u_tint.a * u_alpha * mask;
    if (a < 0.005) discard;
    frag_color = vec4(tx.rgb * u_tint.rgb, a);
}
)GLSL";

} // namespace ch::shaders
