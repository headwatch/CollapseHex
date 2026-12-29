#include "render/camera.hpp"

#include <cmath>
#include <limits>

namespace ch {

Mat4 Camera::view_proj(float aspect) const {
    float d = distance();
    Mat4 proj = Mat4::perspective(fov_y_rad(), std::max(0.2f, aspect), 0.05f, 30.0f);
    Mat4 view = Mat4::look_at({0.0f, 0.0f, d}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    return proj * view;
}

Vec3 Camera::morph_point_local(const Vec3& sphere_pos, float alt) const {
    Vec3 sp = sphere_pos.normalized();
    Vec3 loc{sp.dot(right_), sp.dot(up_), sp.dot(forward_)};
    float mt = morph_t();

    Vec3 p3 = loc * (1.0f + alt * 0.032f);
    float rxy = std::sqrt(loc.x * loc.x + loc.y * loc.y);
    float theta = std::atan2(rxy, loc.z);
    float dx = rxy > 1e-6f ? loc.x / rxy : 1.0f;
    float dy = rxy > 1e-6f ? loc.y / rxy : 0.0f;
    Vec3 p2{dx * theta, dy * theta, alt * 0.008f};

    return lerp(p3, p2, mt);
}

bool Camera::project_to_screen(const Vec3& sphere_pos, float alt, float view_w, float view_h,
                               Vec2& out_px, float* out_front) const {
    Vec3 sp = sphere_pos.normalized();
    float z_loc = sp.dot(forward_);
    if (out_front) *out_front = z_loc;
    float mt = morph_t();
    float cull_thresh = lerp(0.06f, -0.32f, mt);
    if (z_loc < cull_thresh) return false;

    Vec3 local = morph_point_local(sp, alt);
    Mat4 vp = view_proj(view_w / std::max(1.0f, view_h));
    Vec4 clip = vp.mul_vec4({local.x, local.y, local.z, 1.0f});
    if (clip.w <= 1e-5f) return false;
    Vec3 ndc{clip.x / clip.w, clip.y / clip.w, clip.z / clip.w};
    if (ndc.x < -1.15f || ndc.x > 1.15f || ndc.y < -1.15f || ndc.y > 1.15f) return false;
    out_px.x = (ndc.x * 0.5f + 0.5f) * view_w;
    out_px.y = (0.5f - ndc.y * 0.5f) * view_h;
    return true;
}

TileId Camera::pick_tile(Vec2 mouse_px, float view_w, float view_h, const GameState& state,
                         Vec3* out_sphere_pt) const {
    if (state.tiles.empty() || view_w < 1.0f || view_h < 1.0f) return kInvalidTile;

    float ndc_x = (mouse_px.x / view_w) * 2.0f - 1.0f;
    float ndc_y = 1.0f - (mouse_px.y / view_h) * 2.0f;

    Mat4 inv_vp = view_proj(view_w / view_h).inverted();
    Vec4 near_w = inv_vp.mul_vec4({ndc_x, ndc_y, -1.0f, 1.0f});
    Vec4 far_w = inv_vp.mul_vec4({ndc_x, ndc_y, 1.0f, 1.0f});
    Vec3 ro{near_w.x / near_w.w, near_w.y / near_w.w, near_w.z / near_w.w};
    Vec3 fp{far_w.x / far_w.w, far_w.y / far_w.w, far_w.z / far_w.w};
    Vec3 rd = (fp - ro).normalized();

    float mt = morph_t();
    float cull_thresh = lerp(-0.12f, -0.35f, mt);

    TileId best_tile = kInvalidTile;
    float best_t = std::numeric_limits<float>::infinity();

    for (const auto& tile : state.tiles) {
        if (tile.center.dot(forward_) < cull_thresh) continue;
        float alt = (tile.biome == Biome::Highlands) ? 0.48f : (tile.biome == Biome::Plains ? 0.14f : 0.0f);
        Vec3 c = morph_point_local(tile.center, alt);

        // Fast ray-bounding-sphere reject
        Vec3 oc = c - ro;
        float proj = oc.dot(rd);
        if (proj < 0.0f) continue;
        float d2 = oc.len_sq() - proj * proj;
        float max_r = state.avg_tile_radius * 1.45f;
        if (d2 > max_r * max_r) continue;

        const size_t deg = tile.corners.size();
        for (size_t i = 0; i < deg; ++i) {
            Vec3 v1 = morph_point_local(tile.corners[i], alt);
            Vec3 v2 = morph_point_local(tile.corners[(i + 1) % deg], alt);
            float t_hit = 0.0f;
            if (ray_triangle_intersect(ro, rd, c, v1, v2, t_hit)) {
                if (t_hit < best_t) {
                    best_t = t_hit;
                    best_tile = tile.id;
                }
            }
        }
    }
    if (best_tile != kInvalidTile && out_sphere_pt) {
        Vec3 hp = ro + rd * best_t;
        Vec3 loc3 = hp.normalized();
        float rxy = std::sqrt(hp.x * hp.x + hp.y * hp.y);
        float th = clamp_val(rxy, 0.0f, kPi - 0.001f);
        float sr = std::sin(th);
        Vec3 loc2 = (rxy > 1e-6f) ? Vec3{(hp.x / rxy) * sr, (hp.y / rxy) * sr, std::cos(th)} : Vec3{0.0f, 0.0f, 1.0f};
        Vec3 loc = lerp(loc3, loc2, mt).normalized();
        *out_sphere_pt = (right_ * loc.x + up_ * loc.y + forward_ * loc.z).normalized();
    }
    return best_tile;
}

} // namespace ch
