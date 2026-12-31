#pragma once

#include "core/math.hpp"
#include "simulation/game_state.hpp"

namespace ch {

class Camera {
public:
    Camera() { rebuild_basis(); }

    static constexpr float kMaxLat = 85.0f * kPi / 180.0f;

    // -0.65 = deep orbital 3D globe, 0.0 = standard 3D globe, 1.0 = close flat 2D tactical map
    float zoom() const { return zoom_; }
    float target_zoom() const { return target_zoom_; }
    float morph_t() const { return smoothstep(0.32f, 0.72f, std::max(0.0f, zoom_)); }
    float distance() const {
        if (zoom_ < 0.0f) return lerp(3.35f, 7.60f, -zoom_ / 0.65f);
        return lerp(3.35f, 1.05f, zoom_);
    }
    float fov_y_rad() const { return 42.0f * kPi / 180.0f; }

    float lon() const { return lon_; }
    float lat() const { return lat_; }

    void set_zoom_immediate(float z) {
        zoom_ = target_zoom_ = clamp_val(z, -0.65f, 1.0f);
    }
    void add_zoom_delta(float dz) {
        target_zoom_ = clamp_val(target_zoom_ + dz, -0.65f, 1.0f);
    }

    void update(float dt) {
        zoom_ = lerp(zoom_, target_zoom_, clamp_val(dt * 9.0f, 0.0f, 1.0f));
    }

    void focus_on(const Vec3& unit_dir) {
        Vec3 d = unit_dir.normalized();
        lat_ = clamp_val(std::asin(clamp_val(d.y, -1.0f, 1.0f)), -kMaxLat, kMaxLat);
        lon_ = wrap_pi(std::atan2(d.x, d.z));
        rebuild_basis();
    }

    void set_lon_lat(float lon, float lat) {
        lon_ = wrap_pi(lon);
        lat_ = clamp_val(lat, -kMaxLat, kMaxLat);
        rebuild_basis();
    }

    // Keyboard / screen-space pan:
    //   right_delta > 0 moves view RIGHT (D / Right Arrow)
    //   up_delta    > 0 moves view UP    (W / Up Arrow)
    void move_view(float right_delta, float up_delta) {
        float scale = (zoom_ < 0.0f) ? lerp(1.9f, 2.8f, -zoom_ / 0.65f) : lerp(1.9f, 0.55f, zoom_);
        float inv_cos = 1.0f / std::max(0.25f, std::cos(lat_));
        lon_ = wrap_pi(lon_ + right_delta * scale * inv_cos);
        lat_ = clamp_val(lat_ + up_delta * scale, -kMaxLat, kMaxLat);
        rebuild_basis();
    }

    // Mouse drag in normalized SDL screen space (+dx = right, +dy = down):
    // Pulls the map surface directly beneath the cursor with zero inversion at any angle.
    void drag_screen(float dx_norm, float dy_norm) {
        move_view(-dx_norm, +dy_norm);
    }

    void auto_orbit(float d_angle) {
        lon_ = wrap_pi(lon_ + d_angle);
        rebuild_basis();
    }

    const Vec3& right() const { return right_; }
    const Vec3& up() const { return up_; }
    const Vec3& forward() const { return forward_; }

    Mat4 view_proj(float aspect) const;

    // CPU-side mirror of vertex shader morph_point()
    Vec3 morph_point_local(const Vec3& sphere_pos, float alt = 0.0f) const;

    // Projects a sphere point to screen pixels (top-left origin). Returns false if behind camera/culled.
    bool project_to_screen(const Vec3& sphere_pos, float alt, float view_w, float view_h,
                           Vec2& out_px, float* out_front = nullptr) const;

    // Pixel-exact tile picking at any morph_t in [0, 1]
    TileId pick_tile(Vec2 mouse_px, float view_w, float view_h, const GameState& state,
                     Vec3* out_sphere_pt = nullptr) const;

    // Globe apparent radius in NDC height (for atmospheric halo)
    float globe_ndc_radius() const {
        float d = distance();
        float sin_a = clamp_val(1.0f / std::max(1.05f, d), 0.0f, 0.99f);
        float tan_a = sin_a / std::sqrt(std::max(1e-4f, 1.0f - sin_a * sin_a));
        return tan_a / std::tan(fov_y_rad() * 0.5f);
    }

private:
    static float wrap_pi(float a) {
        while (a > kPi) a -= kTwoPi;
        while (a < -kPi) a += kTwoPi;
        return a;
    }

    void rebuild_basis() {
        float cl = std::cos(lat_);
        float sl = std::sin(lat_);
        float cn = std::cos(lon_);
        float sn = std::sin(lon_);
        forward_ = {cl * sn, sl, cl * cn};          // unit vector from origin toward screen center
        right_   = {cn, 0.0f, -sn};                 // +X screen right (up.y strictly >= cos(85 deg) > 0)
        up_      = {-sl * sn, cl, -sl * cn};        // +Y screen up (right × up = forward)
    }

    float lon_ = 0.0f;
    float lat_ = 0.0f;
    Vec3 right_{1, 0, 0};
    Vec3 up_{0, 1, 0};
    Vec3 forward_{0, 0, 1};
    float zoom_ = 0.14f;
    float target_zoom_ = 0.14f;
};

} // namespace ch
