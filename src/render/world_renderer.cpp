#include "render/world_renderer.hpp"
#include "render/shaders.hpp"
#include "render/vector_icons.hpp"
#include "simulation/combat.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ch {

WorldRenderer::~WorldRenderer() {
    shutdown();
}

bool WorldRenderer::init() {
    if (!sky_prog_.build(shaders::kSkyVert, shaders::kSkyFrag, "Sky")) return false;
    if (!tile_prog_.build(shaders::kWorldTileVert, shaders::kWorldTileFrag, "WorldTile")) return false;
    if (!bldg_prog_.build(shaders::kBuildingVert, shaders::kBuildingFrag, "Buildings")) return false;
    if (!overlay_prog_.build(shaders::kOverlayVert, shaders::kOverlayFrag, "Overlay")) return false;
    if (!blur_prog_.build(shaders::kBlurVert, shaders::kBlurFrag, "Blur")) return false;

    glGenVertexArrays(1, &empty_vao_);

    glGenVertexArrays(1, &tile_vao_);
    glGenBuffers(1, &tile_static_vbo_);
    glGenBuffers(1, &tile_dyn_vbo_);
    glGenBuffers(1, &biome_ebo_);

    glGenVertexArrays(1, &nation_tex_vao_);
    glGenBuffers(1, &nation_tex_static_vbo_);
    glGenBuffers(1, &nation_tex_dyn_vbo_);

    glGenVertexArrays(1, &bldg_vao_);
    glGenBuffers(1, &bldg_vbo_);
    glBindVertexArray(bldg_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, bldg_vbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BldgVert), reinterpret_cast<void*>(offsetof(BldgVert, sx)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(BldgVert), reinterpret_cast<void*>(offsetof(BldgVert, cx)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(BldgVert), reinterpret_cast<void*>(offsetof(BldgVert, alt)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(BldgVert), reinterpret_cast<void*>(offsetof(BldgVert, nx)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(BldgVert), reinterpret_cast<void*>(offsetof(BldgVert, r)));
    glBindVertexArray(0);

    glGenVertexArrays(1, &line_vao_);
    glGenBuffers(1, &line_vbo_);
    glBindVertexArray(line_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, line_vbo_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(LineVert), reinterpret_cast<void*>(offsetof(LineVert, sx)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, sizeof(LineVert), reinterpret_cast<void*>(offsetof(LineVert, alt)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(LineVert), reinterpret_cast<void*>(offsetof(LineVert, r)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(LineVert), reinterpret_cast<void*>(offsetof(LineVert, dash_u)));
    glBindVertexArray(0);

    return true;
}

void WorldRenderer::clear_mod_shaders() {
    mod_post_shaders_.clear();
}

void WorldRenderer::sync_mod_shaders(const std::vector<mods::ModShaderEntry>& shaders,
                                     std::vector<std::string>& out_errors) {
    mod_post_shaders_.clear();
    for (const auto& se : shaders) {
        if (se.id.empty() || se.wrapped_frag_src.empty()) continue;
        gl::ShaderProgram prog;
        if (!prog.build(shaders::kSkyVert, se.wrapped_frag_src.c_str(), se.id.c_str())) {
            out_errors.push_back("Shader '" + se.id + "' GLSL compile error");
            continue;
        }
        mod_post_shaders_.emplace(se.id, std::move(prog));
    }
}

void WorldRenderer::shutdown() {
    mod_post_shaders_.clear();
    scene_fbo_.destroy();
    blur_a_.destroy();
    blur_b_.destroy();
    if (line_vbo_) { glDeleteBuffers(1, &line_vbo_); line_vbo_ = 0; }
    if (line_vao_) { glDeleteVertexArrays(1, &line_vao_); line_vao_ = 0; }
    if (bldg_vbo_) { glDeleteBuffers(1, &bldg_vbo_); bldg_vbo_ = 0; }
    if (bldg_vao_) { glDeleteVertexArrays(1, &bldg_vao_); bldg_vao_ = 0; }
    if (nation_tex_dyn_vbo_) { glDeleteBuffers(1, &nation_tex_dyn_vbo_); nation_tex_dyn_vbo_ = 0; }
    if (nation_tex_static_vbo_) { glDeleteBuffers(1, &nation_tex_static_vbo_); nation_tex_static_vbo_ = 0; }
    if (nation_tex_vao_) { glDeleteVertexArrays(1, &nation_tex_vao_); nation_tex_vao_ = 0; }
    if (biome_ebo_) { glDeleteBuffers(1, &biome_ebo_); biome_ebo_ = 0; }
    if (tile_dyn_vbo_) { glDeleteBuffers(1, &tile_dyn_vbo_); tile_dyn_vbo_ = 0; }
    if (tile_static_vbo_) { glDeleteBuffers(1, &tile_static_vbo_); tile_static_vbo_ = 0; }
    if (tile_vao_) { glDeleteVertexArrays(1, &tile_vao_); tile_vao_ = 0; }
    if (empty_vao_) { glDeleteVertexArrays(1, &empty_vao_); empty_vao_ = 0; }
}

void WorldRenderer::rebuild_static_mesh(const GameState& state) {
    std::vector<StaticVert> sverts;
    std::array<std::vector<uint32_t>, 3> biome_idx;
    tile_vert_offsets_.resize(state.tiles.size());
    tile_vert_counts_.resize(state.tiles.size());

    auto tile_alt = [](Biome b) -> float {
        return (b == Biome::Highlands) ? 0.48f : (b == Biome::Plains ? 0.14f : 0.0f);
    };

    for (size_t ti = 0; ti < state.tiles.size(); ++ti) {
        const TileState& t = state.tiles[ti];
        tile_vert_offsets_[ti] = static_cast<int>(sverts.size());

        float alt = tile_alt(t.biome);
        Vec3 ref = std::abs(t.center.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
        Vec3 tx = ref.cross(t.center).normalized();
        Vec3 ty = t.center.cross(tx).normalized();
        float inv_r = 1.0f / std::max(0.02f, state.avg_tile_radius);
        int bi = (t.biome == Biome::Water) ? 0 : (t.biome == Biome::Plains ? 1 : 2);

        const size_t deg = t.corners.size();
        for (size_t i = 0; i < deg; ++i) {
            const Vec3& p1 = t.corners[i];
            const Vec3& p2 = t.corners[(i + 1) % deg];
            Vec3 d1 = p1 - t.center;
            Vec3 d2 = p2 - t.center;
            float u1 = d1.dot(tx) * inv_r;
            float v1 = d1.dot(ty) * inv_r;
            float u2 = d2.dot(tx) * inv_r;
            float v2 = d2.dot(ty) * inv_r;

            uint32_t base_v = static_cast<uint32_t>(sverts.size());
            sverts.push_back({t.center.x, t.center.y, t.center.z, t.center.x, t.center.y, t.center.z, alt, 0.0f, 0.0f, 0.0f, 0.5f, 0.5f});
            sverts.push_back({p1.x, p1.y, p1.z, t.center.x, t.center.y, t.center.z, alt, 1.0f, u1, v1, u1 * 0.5f + 0.5f, 0.5f - v1 * 0.5f});
            sverts.push_back({p2.x, p2.y, p2.z, t.center.x, t.center.y, t.center.z, alt, 1.0f, u2, v2, u2 * 0.5f + 0.5f, 0.5f - v2 * 0.5f});
            biome_idx[bi].push_back(base_v);
            biome_idx[bi].push_back(base_v + 1);
            biome_idx[bi].push_back(base_v + 2);
        }

        // Solid vertical cliff skirts under raised hexes to eliminate oblique gaps between elevation tiers.
        if (alt > 0.001f) {
            const float bot_alt = -0.02f;
            for (size_t i = 0; i < deg; ++i) {
                const Vec3& p1 = t.corners[i];
                const Vec3& p2 = t.corners[(i + 1) % deg];
                Vec3 edge_mid = (p1 + p2).normalized();
                TileId best_nb = kInvalidTile;
                float best_dot = -2.0f;
                for (TileId nb : t.neighbors) {
                    if (nb < 0 || nb >= static_cast<TileId>(state.tiles.size())) continue;
                    float dd = edge_mid.dot(state.tiles[nb].center);
                    if (dd > best_dot) {
                        best_dot = dd;
                        best_nb = nb;
                    }
                }
                float nb_alt = (best_nb >= 0) ? tile_alt(state.tiles[best_nb].biome) : 0.0f;
                if (nb_alt < alt - 0.001f) {
                    sverts.push_back({p1.x, p1.y, p1.z, t.center.x, t.center.y, t.center.z, alt,     -1.0f, 0.0f, 0.0f, 0.5f, 0.5f});
                    sverts.push_back({p1.x, p1.y, p1.z, t.center.x, t.center.y, t.center.z, bot_alt, -2.0f, 0.0f, 0.0f, 0.5f, 0.5f});
                    sverts.push_back({p2.x, p2.y, p2.z, t.center.x, t.center.y, t.center.z, bot_alt, -2.0f, 0.0f, 0.0f, 0.5f, 0.5f});

                    sverts.push_back({p1.x, p1.y, p1.z, t.center.x, t.center.y, t.center.z, alt,     -1.0f, 0.0f, 0.0f, 0.5f, 0.5f});
                    sverts.push_back({p2.x, p2.y, p2.z, t.center.x, t.center.y, t.center.z, bot_alt, -2.0f, 0.0f, 0.0f, 0.5f, 0.5f});
                    sverts.push_back({p2.x, p2.y, p2.z, t.center.x, t.center.y, t.center.z, alt,     -1.0f, 0.0f, 0.0f, 0.5f, 0.5f});
                }
            }
        }
        tile_vert_counts_[ti] = static_cast<int>(sverts.size()) - tile_vert_offsets_[ti];
    }

    tile_vert_count_ = static_cast<int>(sverts.size());
    built_tile_count_ = state.tiles.size();
    nation_tex_mesh_hash_ = 0;

    std::vector<uint32_t> all_bidx;
    all_bidx.reserve(biome_idx[0].size() + biome_idx[1].size() + biome_idx[2].size());
    for (int bi = 0; bi < 3; ++bi) {
        biome_ebo_offsets_[bi] = static_cast<int>(all_bidx.size());
        biome_ebo_counts_[bi] = static_cast<int>(biome_idx[bi].size());
        all_bidx.insert(all_bidx.end(), biome_idx[bi].begin(), biome_idx[bi].end());
    }

    glBindVertexArray(tile_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, tile_static_vbo_);
    glBufferData(GL_ARRAY_BUFFER, sverts.size() * sizeof(StaticVert), sverts.data(), GL_STATIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, sx)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, cx)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, alt)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, edge_dist)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, u)));
    glEnableVertexAttribArray(8);
    glVertexAttribPointer(8, 2, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, tu)));

    glBindBuffer(GL_ARRAY_BUFFER, tile_dyn_vbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<size_t>(tile_vert_count_) * sizeof(DynVert), nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(DynVert), reinterpret_cast<void*>(offsetof(DynVert, br)));
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, sizeof(DynVert), reinterpret_cast<void*>(offsetof(DynVert, cr)));
    glEnableVertexAttribArray(7);
    glVertexAttribPointer(7, 4, GL_FLOAT, GL_FALSE, sizeof(DynVert), reinterpret_cast<void*>(offsetof(DynVert, cap_prog)));

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, biome_ebo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, all_bidx.size() * sizeof(uint32_t), all_bidx.data(), GL_STATIC_DRAW);
    glBindVertexArray(0);
}

void WorldRenderer::update_tile_attributes(const GameState& state, const WorldRenderInput& input) {
    std::unordered_set<TileId> preview_set(input.frontline_preview.begin(), input.frontline_preview.end());
    std::unordered_set<TileId> brush_set(input.editor_brush_preview.begin(), input.editor_brush_preview.end());
    std::unordered_set<TileId> terr_set(input.territory_highlight_tiles.begin(), input.territory_highlight_tiles.end());
    std::unordered_set<TileId> nuke_set(input.nuke_preview_tiles.begin(), input.nuke_preview_tiles.end());
    std::vector<DynVert> dverts(tile_vert_count_);

    for (size_t ti = 0; ti < state.tiles.size(); ++ti) {
        const TileState& t = state.tiles[ti];
        Color4 base;
        if (t.biome == Biome::Water) {
            float depth = clamp_val(t.elevation * 1.4f, 0.0f, 1.0f);
            base = Color4::from_hex(0x6FB1E0).mix(Color4::from_hex(0x96C9EE), depth);
        } else if (t.owner == kNeutralNation) {
            base = (t.biome == Biome::Highlands) ? Color4::from_hex(0xC6CDD4) : Color4::from_hex(0xDCE6D5);
        } else {
            Color4 n_col = Color4::from_hex(0x94A3B8);
            if (const auto* nat = state.find_nation(t.owner)) n_col = nat->color;
            // Clean bright minimalist .io tint mixed subtly with terrain shade
            if (t.biome == Biome::Highlands) {
                base = n_col.darken(0.84f).lighten(0.18f);
            } else {
                base = n_col.lighten(0.32f);
            }
        }
        // Subtle secondary-planet surface tint (identity {1,1,1,1} on Homeworld)
        const Color4& ptint = state.active_planet_surface_tint;
        if (std::abs(ptint.r - 1.0f) > 0.01f || std::abs(ptint.g - 1.0f) > 0.01f || std::abs(ptint.b - 1.0f) > 0.01f) {
            if (t.biome == Biome::Water) {
                base = base.mix(ptint, 0.30f);
            } else {
                base = {base.r * ptint.r, base.g * ptint.g, base.b * ptint.b, base.a};
            }
        }

        Color4 cap_col = Color4::from_hex(0x1E293B);
        if (t.capturing_nation != kNeutralNation) {
            if (const auto* cn = state.find_nation(t.capturing_nation)) cap_col = cn->color;
        }

        bool is_terr_hi = terr_set.count(t.id) > 0;
        if (is_terr_hi) {
            base = base.mix(input.territory_highlight_color, 0.44f);
        }
        bool is_nuke_hi = nuke_set.count(t.id) > 0;
        if (is_nuke_hi) {
            base = base.mix(input.nuke_preview_color, 0.48f);
        }
        auto mo_it = state.mod_tile_overlays.find(t.id);
        if (mo_it != state.mod_tile_overlays.end() && mo_it->second.tint.a > 0.005f) {
            base = base.mix(mo_it->second.tint, clamp_val(mo_it->second.tint.a, 0.0f, 1.0f));
        }

        float hi = 0.0f;
        if (input.recruit_overlay_mode != 0 && !input.in_lobby && !input.in_editor) {
            bool is_heavy = (input.recruit_overlay_mode == 2);
            int bcnt = (t.biome != Biome::Water && t.owner == input.player_nation)
                     ? count_recruit_buildings_in_range(state, t.id, input.player_nation, is_heavy)
                     : 0;
            if (bcnt > 0) {
                float pfrac = clamp_val(t.recruit_pool / kTileRecruitPoolMax, 0.0f, 1.0f);
                if (t.recruit_pool >= kTileRecruitBatchDrain - 0.001f && t.stabilization_timer <= 0.0f) {
                    Color4 glow = is_heavy ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0x38BDF8);
                    base = base.mix(glow, 0.30f + 0.36f * pfrac);
                    hi = 0.65f + 0.95f * pfrac;
                } else {
                    // Drained or stabilizing hex loses illumination in recruitment mode
                    base = base.darken(0.55f);
                    hi = 0.0f;
                }
            } else {
                base = base.darken(0.76f);
            }
        }
        if (is_nuke_hi) hi = 1.65f;
        else if (is_terr_hi) hi = 1.85f;
        else if (t.id == input.selected_tile) hi = 2.0f;
        else if (input.in_editor && t.id == input.hovered_tile) hi = 1.8f;
        else if (input.in_editor && brush_set.count(t.id)) hi = 1.0f;
        else if (preview_set.count(t.id)) hi = 1.0f;
        else if (t.id == input.hovered_tile) hi = std::max(hi, input.is_targeting ? 1.8f : 0.45f);

        float stab_max = std::max(0.1f, kStabilizationDuration * clamp_val(state.rules.stabilization_cd_mult, 0.0f, 3.0f));
        float stab_frac = input.in_lobby ? 0.0f : clamp_val(t.stabilization_timer / stab_max, 0.0f, 1.0f);
        float scorch = input.in_lobby ? 0.0f : clamp_val(t.scorch_timer / kScorchDuration, 0.0f, 1.0f);
        float cap_p = input.in_lobby ? 0.0f : t.capture_progress;

        DynVert dv{
            base.r, base.g, base.b, base.a,
            cap_col.r, cap_col.g, cap_col.b, cap_col.a,
            cap_p, stab_frac, scorch, hi
        };

        int off = tile_vert_offsets_[ti];
        int cnt = tile_vert_counts_[ti];
        for (int k = 0; k < cnt; ++k) dverts[off + k] = dv;
    }

    glBindBuffer(GL_ARRAY_BUFFER, tile_dyn_vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, dverts.size() * sizeof(DynVert), dverts.data());
    last_tile_dverts_ = std::move(dverts);
}

void WorldRenderer::rebuild_nation_tex_mesh(const GameState& state, const TextureStore* textures) {
    nation_tex_batches_.clear();
    nation_tex_refs_.clear();
    nation_tex_vert_count_ = 0;
    if (!textures) return;

    auto tile_alt = [](Biome b) -> float {
        return (b == Biome::Highlands) ? 0.48f : (b == Biome::Plains ? 0.14f : 0.0f);
    };

    // Group owned tiles per (nation, zone_id) in per_zone mode, or per nation in whole_nation mode.
    struct TexGroup {
        std::string tex_id;
        std::vector<TileId> tiles;
    };
    std::vector<TexGroup> groups;
    for (const auto& n : state.nations) {
        if (n.texture_id.empty() || !textures->has(n.texture_id)) continue;
        if (n.texture_mode == 1) {
            TexGroup g;
            g.tex_id = n.texture_id;
            for (const auto& t : state.tiles) {
                if (t.biome != Biome::Water && t.owner == n.id) g.tiles.push_back(t.id);
            }
            if (!g.tiles.empty()) groups.push_back(std::move(g));
        } else {
            std::unordered_map<ZoneId, std::vector<TileId>> by_zone;
            for (const auto& t : state.tiles) {
                if (t.biome != Biome::Water && t.owner == n.id) by_zone[t.zone_id].push_back(t.id);
            }
            for (auto& [_, ztiles] : by_zone) {
                if (!ztiles.empty()) groups.push_back({n.texture_id, std::move(ztiles)});
            }
        }
    }
    if (groups.empty()) return;

    std::vector<StaticVert> sverts;
    for (const auto& g : groups) {
        Vec3 c_sum{0, 0, 0};
        for (TileId tid : g.tiles) c_sum = c_sum + state.tiles[static_cast<size_t>(tid)].center;
        Vec3 c = (c_sum.len_sq() > 1e-6f) ? c_sum.normalized()
                                          : state.tiles[static_cast<size_t>(g.tiles.front())].center;
        Vec3 ref = (std::abs(c.y) < 0.9f) ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
        Vec3 east = ref.cross(c).normalized();
        Vec3 north = c.cross(east).normalized();

        auto project_ae = [&](const Vec3& p) -> Vec2 {
            Vec3 pn = p.normalized();
            float z = clamp_val(pn.dot(c), -1.0f, 1.0f);
            float x = pn.dot(east);
            float y = pn.dot(north);
            float rxy = std::sqrt(x * x + y * y);
            float theta = std::atan2(rxy, z);
            if (rxy <= 1e-6f) return {0.0f, 0.0f};
            return {x / rxy * theta, y / rxy * theta};
        };

        float min_x = 1e9f, max_x = -1e9f, min_y = 1e9f, max_y = -1e9f;
        for (TileId tid : g.tiles) {
            const auto& t = state.tiles[static_cast<size_t>(tid)];
            for (const Vec3& corner : t.corners) {
                Vec2 p2 = project_ae(corner);
                min_x = std::min(min_x, p2.x);
                max_x = std::max(max_x, p2.x);
                min_y = std::min(min_y, p2.y);
                max_y = std::max(max_y, p2.y);
            }
        }
        float inv_sx = 1.0f / std::max(1e-4f, max_x - min_x);
        float inv_sy = 1.0f / std::max(1e-4f, max_y - min_y);

        int batch_start = static_cast<int>(sverts.size());
        for (TileId tid : g.tiles) {
            const auto& t = state.tiles[static_cast<size_t>(tid)];
            float alt = tile_alt(t.biome);
            Vec3 tref = std::abs(t.center.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
            Vec3 tx = tref.cross(t.center).normalized();
            Vec3 ty = t.center.cross(tx).normalized();
            float inv_r = 1.0f / std::max(0.02f, state.avg_tile_radius);

            Vec2 pc = project_ae(t.center);
            float uc = (pc.x - min_x) * inv_sx;
            float vc = 1.0f - (pc.y - min_y) * inv_sy;
            const size_t deg = t.corners.size();
            for (size_t i = 0; i < deg; ++i) {
                const Vec3& p1 = t.corners[i];
                const Vec3& p2 = t.corners[(i + 1) % deg];
                Vec3 d1 = p1 - t.center;
                Vec3 d2 = p2 - t.center;
                Vec2 q1 = project_ae(p1);
                Vec2 q2 = project_ae(p2);
                sverts.push_back({t.center.x, t.center.y, t.center.z, t.center.x, t.center.y, t.center.z,
                                  alt, 0.0f, 0.0f, 0.0f, uc, vc});
                sverts.push_back({p1.x, p1.y, p1.z, t.center.x, t.center.y, t.center.z,
                                  alt, 1.0f, d1.dot(tx) * inv_r, d1.dot(ty) * inv_r,
                                  (q1.x - min_x) * inv_sx, 1.0f - (q1.y - min_y) * inv_sy});
                sverts.push_back({p2.x, p2.y, p2.z, t.center.x, t.center.y, t.center.z,
                                  alt, 1.0f, d2.dot(tx) * inv_r, d2.dot(ty) * inv_r,
                                  (q2.x - min_x) * inv_sx, 1.0f - (q2.y - min_y) * inv_sy});
            }
            nation_tex_refs_.push_back({tid, static_cast<int>(deg * 3)});
        }
        int batch_cnt = static_cast<int>(sverts.size()) - batch_start;
        if (batch_cnt > 0) nation_tex_batches_.push_back({g.tex_id, batch_start, batch_cnt});
    }

    nation_tex_vert_count_ = static_cast<int>(sverts.size());
    if (nation_tex_vert_count_ == 0) return;

    glBindVertexArray(nation_tex_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, nation_tex_static_vbo_);
    glBufferData(GL_ARRAY_BUFFER, sverts.size() * sizeof(StaticVert), sverts.data(), GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, sx)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, cx)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, alt)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, edge_dist)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, u)));
    glEnableVertexAttribArray(8);
    glVertexAttribPointer(8, 2, GL_FLOAT, GL_FALSE, sizeof(StaticVert), reinterpret_cast<void*>(offsetof(StaticVert, tu)));

    glBindBuffer(GL_ARRAY_BUFFER, nation_tex_dyn_vbo_);
    glBufferData(GL_ARRAY_BUFFER, static_cast<size_t>(nation_tex_vert_count_) * sizeof(DynVert), nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(DynVert), reinterpret_cast<void*>(offsetof(DynVert, br)));
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, sizeof(DynVert), reinterpret_cast<void*>(offsetof(DynVert, cr)));
    glEnableVertexAttribArray(7);
    glVertexAttribPointer(7, 4, GL_FLOAT, GL_FALSE, sizeof(DynVert), reinterpret_cast<void*>(offsetof(DynVert, cap_prog)));
    glBindVertexArray(0);
}

void WorldRenderer::draw_nation_tex_overlays(const GameState& state, const TextureStore* textures) {
    if (!textures) return;
    bool any_nation_tex = false;
    for (const auto& n : state.nations) {
        if (!n.texture_id.empty() && textures->has(n.texture_id)) { any_nation_tex = true; break; }
    }
    if (!any_nation_tex) {
        nation_tex_batches_.clear();
        nation_tex_vert_count_ = 0;
        return;
    }

    uint64_t h = 1469598103934665603ULL;
    for (const auto& t : state.tiles) {
        h ^= static_cast<uint64_t>(t.owner); h *= 1099511628211ULL;
        h ^= static_cast<uint64_t>(t.zone_id); h *= 1099511628211ULL;
        h ^= static_cast<uint64_t>(static_cast<uint8_t>(t.biome)); h *= 1099511628211ULL;
    }
    for (const auto& n : state.nations) {
        h ^= static_cast<uint64_t>(n.texture_mode); h *= 1099511628211ULL;
        for (char ch : n.texture_id) { h ^= static_cast<uint8_t>(ch); h *= 1099511628211ULL; }
    }
    if (h != nation_tex_mesh_hash_ || state.nation_tex_revision != nation_tex_built_rev_) {
        nation_tex_mesh_hash_ = h;
        nation_tex_built_rev_ = state.nation_tex_revision;
        rebuild_nation_tex_mesh(state, textures);
    }
    if (nation_tex_batches_.empty() || nation_tex_vert_count_ <= 0) return;

    std::vector<DynVert> ndverts(static_cast<size_t>(nation_tex_vert_count_));
    int out_idx = 0;
    for (const auto& ref : nation_tex_refs_) {
        DynVert dv{};
        if (ref.tile_id >= 0 && ref.tile_id < static_cast<TileId>(tile_vert_offsets_.size())) {
            int src_off = tile_vert_offsets_[static_cast<size_t>(ref.tile_id)];
            if (src_off >= 0 && src_off < static_cast<int>(last_tile_dverts_.size())) {
                dv = last_tile_dverts_[static_cast<size_t>(src_off)];
            }
        }
        for (int k = 0; k < ref.vert_count; ++k) ndverts[static_cast<size_t>(out_idx++)] = dv;
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LEQUAL);

    tile_prog_.set_i("u_use_tex", 1);
    tile_prog_.set_i("u_overlay_only", 1);
    tile_prog_.set_f("u_tex_alpha", 0.92f);
    tile_prog_.set_i("u_tex", 0);

    glBindVertexArray(nation_tex_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, nation_tex_dyn_vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, ndverts.size() * sizeof(DynVert), ndverts.data());
    glActiveTexture(GL_TEXTURE0);
    for (const auto& b : nation_tex_batches_) {
        const auto* tex = textures->get(b.tex_id);
        if (!tex || tex->id == 0) continue;
        glBindTexture(GL_TEXTURE_2D, tex->id);
        glDrawArrays(GL_TRIANGLES, b.offset, b.count);
    }
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}

void WorldRenderer::draw_building_miniatures(const GameState& state, const Camera& cam, const Mat4& vp) {
    const float zoom = cam.zoom();
    if (zoom < 0.18f) return; // Clean minimalist globe at far zoom
    const float lod_alpha = clamp_val((zoom - 0.18f) / 0.16f, 0.0f, 1.0f);
    const bool high_detail = (zoom >= 0.34f);

    std::vector<BldgVert> verts;
    verts.reserve(4096);

    const Color4 col_wall   = Color4::from_hex(0xF1F5F9);
    const Color4 col_light  = Color4::from_hex(0xFFFFFF);
    const Color4 col_slate  = Color4::from_hex(0x94A3B8);
    const Color4 col_dark   = Color4::from_hex(0x334155);
    const Color4 col_roof   = Color4::from_hex(0x64748B);
    const Color4 col_stone  = Color4::from_hex(0xCBD5E1);

    auto push_tri = [&](const Vec3& tc, const Vec3& p0, float a0, const Vec3& p1, float a1,
                        const Vec3& p2, float a2, const Vec3& nrm, const Color4& c) {
        Vec3 nn = nrm.normalized();
        verts.push_back({p0.x, p0.y, p0.z, tc.x, tc.y, tc.z, a0, nn.x, nn.y, nn.z, c.r, c.g, c.b, c.a});
        verts.push_back({p1.x, p1.y, p1.z, tc.x, tc.y, tc.z, a1, nn.x, nn.y, nn.z, c.r, c.g, c.b, c.a});
        verts.push_back({p2.x, p2.y, p2.z, tc.x, tc.y, tc.z, a2, nn.x, nn.y, nn.z, c.r, c.g, c.b, c.a});
    };

    auto push_quad = [&](const Vec3& tc, const Vec3& p0, float a0, const Vec3& p1, float a1,
                         const Vec3& p2, float a2, const Vec3& p3, float a3, const Vec3& nrm, const Color4& c) {
        push_tri(tc, p0, a0, p1, a1, p2, a2, nrm, c);
        push_tri(tc, p0, a0, p2, a2, p3, a3, nrm, c);
    };

    auto add_box = [&](const Vec3& tc, const Vec3& org, const Vec3& bx, const Vec3& by,
                       float u0, float v0, float u1, float v1, float z0, float z1,
                       const Color4& side_c, const Color4& top_c) {
        Vec3 c00 = (org + bx * u0 + by * v0).normalized();
        Vec3 c10 = (org + bx * u1 + by * v0).normalized();
        Vec3 c11 = (org + bx * u1 + by * v1).normalized();
        Vec3 c01 = (org + bx * u0 + by * v1).normalized();
        // Roof
        push_quad(tc, c00, z1, c10, z1, c11, z1, c01, z1, tc, top_c);
        // 4 sides
        push_quad(tc, c00, z0, c10, z0, c10, z1, c00, z1, by * -1.0f, side_c);
        push_quad(tc, c10, z0, c11, z0, c11, z1, c10, z1, bx, side_c.darken(0.92f));
        push_quad(tc, c11, z0, c01, z0, c01, z1, c11, z1, by, side_c.darken(0.86f));
        push_quad(tc, c01, z0, c00, z0, c00, z1, c01, z1, bx * -1.0f, side_c.darken(0.96f));
    };

    auto add_prism = [&](const Vec3& tc, const Vec3& org, const Vec3& bx, const Vec3& by,
                         float rad, int segs, float z0, float z1,
                         const Color4& side_c, const Color4& top_c) {
        for (int i = 0; i < segs; ++i) {
            float t0 = kTwoPi * (static_cast<float>(i) / segs);
            float t1 = kTwoPi * (static_cast<float>(i + 1) / segs);
            Vec3 d0 = bx * std::cos(t0) + by * std::sin(t0);
            Vec3 d1 = bx * std::cos(t1) + by * std::sin(t1);
            Vec3 p0 = (org + d0 * rad).normalized();
            Vec3 p1 = (org + d1 * rad).normalized();
            push_tri(tc, org, z1, p0, z1, p1, z1, tc, top_c);
            push_quad(tc, p0, z0, p1, z0, p1, z1, p0, z1, (d0 + d1), side_c);
        }
    };

    auto add_cone = [&](const Vec3& tc, const Vec3& org, const Vec3& bx, const Vec3& by,
                        float rad, int segs, float z0, float z1, const Color4& c) {
        for (int i = 0; i < segs; ++i) {
            float t0 = kTwoPi * (static_cast<float>(i) / segs);
            float t1 = kTwoPi * (static_cast<float>(i + 1) / segs);
            Vec3 d0 = bx * std::cos(t0) + by * std::sin(t0);
            Vec3 d1 = bx * std::cos(t1) + by * std::sin(t1);
            Vec3 p0 = (org + d0 * rad).normalized();
            Vec3 p1 = (org + d1 * rad).normalized();
            Vec3 nrm = (d0 + d1 + tc * 0.8f);
            push_tri(tc, p0, z0, p1, z0, org, z1, nrm, c);
        }
    };

    constexpr float kDeg2Rad = kPi / 180.0f;
    const float slot_angles[3] = {210.0f * kDeg2Rad, 330.0f * kDeg2Rad, 90.0f * kDeg2Rad};
    const float slot_dist = state.avg_tile_radius * 0.43f;
    const float unit_s = state.avg_tile_radius * 0.21f;

    for (const auto& t : state.tiles) {
        bool has_any = false;
        for (const auto& s : t.slots) if (s.type != BuildingType::None) { has_any = true; break; }
        if (!has_any) continue;
        if (t.biome != Biome::Water && t.owner == kNeutralNation) continue;

        float base_alt = (t.biome == Biome::Highlands) ? 0.50f : (t.biome == Biome::Water ? 0.04f : 0.16f);
        Vec3 ref = std::abs(t.center.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
        Vec3 tx = ref.cross(t.center).normalized();
        Vec3 ty = t.center.cross(tx).normalized();

        bool wall_drawn = false;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& sl = t.slots[s];
            if (sl.type == BuildingType::None) continue;
            float prog = sl.operational ? 1.0f : (0.30f + 0.70f * sl.build_progress);
            float h_sc = prog;
            Color4 w_col = sl.operational ? col_wall : Color4::from_hex(0xE2E8F0, 0.88f);
            Color4 r_col = sl.operational ? col_roof : col_stone;

            if (sl.type == BuildingType::Wall) {
                if (wall_drawn) continue;
                wall_drawn = true;
                size_t deg = t.corners.size();
                float z1 = base_alt + 0.42f * h_sc;
                for (size_t i = 0; i < deg; ++i) {
                    Vec3 a_in = lerp(t.center, t.corners[i], 0.80f).normalized();
                    Vec3 a_out = lerp(t.center, t.corners[i], 0.89f).normalized();
                    Vec3 b_in = lerp(t.center, t.corners[(i + 1) % deg], 0.80f).normalized();
                    Vec3 b_out = lerp(t.center, t.corners[(i + 1) % deg], 0.89f).normalized();
                    Vec3 out_n = ((a_out + b_out) * 0.5f - t.center);
                    push_quad(t.center, a_in, z1, b_in, z1, b_out, z1, a_out, z1, t.center, col_stone);
                    push_quad(t.center, a_out, base_alt, b_out, base_alt, b_out, z1, a_out, z1, out_n, col_slate);
                    push_quad(t.center, b_in, base_alt, a_in, base_alt, a_in, z1, b_in, z1, out_n * -1.0f, col_wall);
                    if (high_detail) {
                        add_box(t.center, lerp(t.center, t.corners[i], 0.845f).normalized(), tx, ty,
                                -unit_s * 0.24f, -unit_s * 0.24f, unit_s * 0.24f, unit_s * 0.24f,
                                base_alt, z1 + 0.18f * h_sc, col_slate, col_dark);
                    }
                }
                continue;
            }

            Vec3 slot_dir = tx * std::cos(slot_angles[s]) + ty * std::sin(slot_angles[s]);
            Vec3 org = (t.center + slot_dir * slot_dist).normalized();
            Vec3 bx = tx;
            Vec3 by = ty;

            // Orient Seaport pier strictly toward the adjacent Water tile!
            if (sl.type == BuildingType::Seaport) {
                for (TileId nb : t.neighbors) {
                    if (nb >= 0 && state.tiles[nb].biome == Biome::Water) {
                        Vec3 to_sea = state.tiles[nb].center - t.center;
                        to_sea = (to_sea - t.center * to_sea.dot(t.center)).normalized();
                        bx = to_sea;
                        by = t.center.cross(bx).normalized();
                        org = (t.center + bx * (state.avg_tile_radius * 0.50f)).normalized();
                        break;
                    }
                }
            }

            if (!high_detail) {
                float hh = (sl.type == BuildingType::MissileSilo) ? 0.95f : (sl.type == BuildingType::Reactor ? 0.80f : 0.55f);
                add_box(t.center, org, bx, by, -unit_s * 0.72f, -unit_s * 0.58f,
                        unit_s * 0.72f, unit_s * 0.58f, base_alt, base_alt + hh * h_sc, w_col, r_col);
                continue;
            }

            switch (sl.type) {
                case BuildingType::Mine:
                    // Faceted ore mound + headframe tower
                    add_cone(t.center, (org - bx * unit_s * 0.28f).normalized(), bx, by,
                             unit_s * 0.65f, 6, base_alt, base_alt + 0.72f * h_sc, col_slate);
                    add_box(t.center, org, bx, by, unit_s * 0.05f, -unit_s * 0.28f,
                            unit_s * 0.60f, unit_s * 0.28f, base_alt, base_alt + 0.95f * h_sc, col_dark, r_col);
                    break;

                case BuildingType::Factory:
                    // Industrial hall + chimney stack
                    add_box(t.center, org, bx, by, -unit_s * 0.82f, -unit_s * 0.48f,
                            unit_s * 0.42f, unit_s * 0.48f, base_alt, base_alt + 0.55f * h_sc, w_col, r_col);
                    add_box(t.center, org, bx, by, -unit_s * 0.76f, -unit_s * 0.38f,
                            -unit_s * 0.16f, unit_s * 0.38f, base_alt + 0.55f * h_sc, base_alt + 0.75f * h_sc, col_stone, col_dark);
                    add_prism(t.center, (org + bx * unit_s * 0.66f).normalized(), bx, by,
                              unit_s * 0.20f, 6, base_alt, base_alt + 1.25f * h_sc, col_slate, col_dark);
                    break;

                case BuildingType::Reactor:
                    // Cooling tower + spherical containment dome
                    add_prism(t.center, (org - bx * unit_s * 0.36f).normalized(), bx, by,
                              unit_s * 0.46f, 8, base_alt, base_alt + 0.92f * h_sc, col_light, col_dark);
                    add_cone(t.center, (org + bx * unit_s * 0.42f).normalized(), bx, by,
                             unit_s * 0.48f, 8, base_alt, base_alt + 0.88f * h_sc, col_wall);
                    break;

                case BuildingType::MilitaryFactory:
                    // Twin-bay armored vehicle depot
                    add_box(t.center, org, bx, by, -unit_s * 0.86f, -unit_s * 0.52f,
                            unit_s * 0.86f, unit_s * 0.52f, base_alt, base_alt + 0.58f * h_sc, col_stone, col_dark);
                    add_box(t.center, org, bx, by, -unit_s * 0.38f, -unit_s * 0.38f,
                            unit_s * 0.38f, unit_s * 0.38f, base_alt + 0.58f * h_sc, base_alt + 0.88f * h_sc, col_slate, col_dark);
                    break;

                case BuildingType::Barracks:
                    // Pair of neat minimalist garrison blocks
                    add_box(t.center, org, bx, by, -unit_s * 0.78f, -unit_s * 0.55f,
                            unit_s * 0.78f, -unit_s * 0.08f, base_alt, base_alt + 0.46f * h_sc, w_col, col_slate);
                    add_box(t.center, org, bx, by, -unit_s * 0.78f, unit_s * 0.12f,
                            unit_s * 0.78f, unit_s * 0.58f, base_alt, base_alt + 0.46f * h_sc, w_col, col_roof);
                    break;

                case BuildingType::Airport:
                    // Dark runway strip + side hangar
                    add_box(t.center, org, bx, by, -unit_s * 1.15f, -unit_s * 0.24f,
                            unit_s * 1.15f, unit_s * 0.24f, base_alt, base_alt + 0.10f * h_sc, col_dark, col_dark);
                    add_box(t.center, org, bx, by, -unit_s * 0.50f, unit_s * 0.30f,
                            unit_s * 0.42f, unit_s * 0.82f, base_alt, base_alt + 0.44f * h_sc, col_light, col_slate);
                    break;

                case BuildingType::Seaport:
                    // Coastal quay + pier jutting toward water + crane block
                    add_box(t.center, org, bx, by, -unit_s * 0.62f, -unit_s * 0.70f,
                            unit_s * 0.18f, unit_s * 0.70f, base_alt, base_alt + 0.36f * h_sc, col_stone, col_light);
                    add_box(t.center, org, bx, by, unit_s * 0.18f, -unit_s * 0.26f,
                            unit_s * 1.48f, unit_s * 0.26f, base_alt * 0.65f, base_alt + 0.16f * h_sc, col_slate, col_dark);
                    add_box(t.center, org, bx, by, -unit_s * 0.30f, -unit_s * 0.18f,
                            unit_s * 0.04f, unit_s * 0.18f, base_alt + 0.36f * h_sc, base_alt + 0.86f * h_sc, col_dark, col_dark);
                    break;

                case BuildingType::MissileSilo:
                    // Concrete blast pad + dark silo hatch (+ upright rocket when armed!)
                    add_prism(t.center, org, bx, by, unit_s * 0.78f, 8, base_alt, base_alt + 0.24f * h_sc, col_stone, col_wall);
                    add_prism(t.center, org, bx, by, unit_s * 0.44f, 8, base_alt + 0.24f * h_sc, base_alt + 0.34f * h_sc, col_dark, col_dark);
                    if (sl.warhead_count > 0 && sl.operational) {
                        add_prism(t.center, org, bx, by, unit_s * 0.20f, 6, base_alt + 0.34f * h_sc, base_alt + 1.38f, col_light, col_light);
                        add_cone(t.center, org, bx, by, unit_s * 0.20f, 6, base_alt + 1.38f, base_alt + 1.78f, col_dark);
                    }
                    break;

                case BuildingType::AntiAir:
                    // Octagonal radar bunker + elevated dish
                    add_prism(t.center, org, bx, by, unit_s * 0.58f, 8, base_alt, base_alt + 0.38f * h_sc, col_stone, col_wall);
                    add_box(t.center, org, bx, by, -unit_s * 0.14f, -unit_s * 0.14f,
                            unit_s * 0.14f, unit_s * 0.14f, base_alt + 0.38f * h_sc, base_alt + 0.86f * h_sc, col_dark, col_dark);
                    add_box(t.center, org, bx, by, -unit_s * 0.46f, -unit_s * 0.10f,
                            unit_s * 0.46f, unit_s * 0.10f, base_alt + 0.82f * h_sc, base_alt + 1.16f * h_sc, col_light, col_slate);
                    break;

                case BuildingType::StorageDepot:
                    // Twin storage silos + reinforced warehouse bay
                    add_box(t.center, org, bx, by, -unit_s * 0.84f, -unit_s * 0.52f,
                            unit_s * 0.10f, unit_s * 0.52f, base_alt, base_alt + 0.62f * h_sc, w_col, col_slate);
                    add_prism(t.center, (org + bx * unit_s * 0.46f + by * unit_s * 0.28f).normalized(), bx, by,
                              unit_s * 0.34f, 8, base_alt, base_alt + 0.90f * h_sc, col_light, col_dark);
                    add_prism(t.center, (org + bx * unit_s * 0.46f - by * unit_s * 0.28f).normalized(), bx, by,
                              unit_s * 0.34f, 8, base_alt, base_alt + 0.78f * h_sc, col_light, col_dark);
                    break;

                case BuildingType::SeaMine:
                    // Floating contact mine with dark body & top cap
                    add_prism(t.center, org, bx, by, unit_s * 0.36f, 8, base_alt, base_alt + 0.40f * h_sc, col_dark, col_slate);
                    add_cone(t.center, org, bx, by, unit_s * 0.24f, 6, base_alt + 0.40f * h_sc, base_alt + 0.66f * h_sc, col_dark);
                    break;

                default:
                    if (is_custom_building(sl.type) || is_dynamic_building(sl.type)) {
                        Color4 mc{0.35f, 0.48f, 0.62f, 1.0f};
                        std::string mshape = "block";
                        bool valid = false;
                        if (is_dynamic_building(sl.type)) {
                            if (const auto* db = state.find_dynamic_building(sl.custom_id)) {
                                mc = db->miniature_color;
                                mshape = db->miniature_shape;
                                valid = true;
                            }
                        } else {
                            int ci = custom_building_index(sl.type);
                            if (ci >= 0 && ci < 6 && state.custom_buildings[static_cast<size_t>(ci)].active) {
                                const auto& cb = state.custom_buildings[static_cast<size_t>(ci)];
                                mc = cb.miniature_color;
                                mshape = cb.miniature_shape;
                                valid = true;
                            }
                        }
                        if (valid) {
                            if (mshape == "tower") {
                                add_box(t.center, org, bx, by, -unit_s * 0.42f, -unit_s * 0.42f,
                                        unit_s * 0.42f, unit_s * 0.42f, base_alt, base_alt + 1.25f * h_sc, mc, col_light);
                            } else if (mshape == "dome") {
                                add_prism(t.center, org, bx, by, unit_s * 0.60f, 8, base_alt, base_alt + 0.42f * h_sc, col_stone, mc);
                                add_cone(t.center, org, bx, by, unit_s * 0.54f, 8, base_alt + 0.42f * h_sc, base_alt + 0.96f * h_sc, mc);
                            } else if (mshape == "spire") {
                                add_cone(t.center, org, bx, by, unit_s * 0.45f, 6, base_alt, base_alt + 1.55f * h_sc, mc);
                            } else {
                                add_box(t.center, org, bx, by, -unit_s * 0.65f, -unit_s * 0.55f,
                                        unit_s * 0.65f, unit_s * 0.55f, base_alt, base_alt + 0.68f * h_sc, mc, col_light);
                            }
                        }
                    }
                    break;
            }
        }
    }

    if (verts.empty()) return;

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_TRUE);

    bldg_prog_.use();
    bldg_prog_.set_mat4("u_view_proj", vp.m);
    bldg_prog_.set_v3("u_right", cam.right().x, cam.right().y, cam.right().z);
    bldg_prog_.set_v3("u_up", cam.up().x, cam.up().y, cam.up().z);
    bldg_prog_.set_v3("u_forward", cam.forward().x, cam.forward().y, cam.forward().z);
    bldg_prog_.set_f("u_morph_t", cam.morph_t());
    bldg_prog_.set_f("u_lod_alpha", lod_alpha);

    glBindVertexArray(bldg_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, bldg_vbo_);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(BldgVert), verts.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size()));
    glBindVertexArray(0);
}

void WorldRenderer::draw_overlay_lines(const std::vector<LineVert>& verts, GLenum mode, float line_width,
                                       const Camera& cam, const Mat4& vp, float time_s, float dash_mode) {
    if (verts.empty()) return;
    overlay_prog_.use();
    overlay_prog_.set_mat4("u_view_proj", vp.m);
    overlay_prog_.set_v3("u_right", cam.right().x, cam.right().y, cam.right().z);
    overlay_prog_.set_v3("u_up", cam.up().x, cam.up().y, cam.up().z);
    overlay_prog_.set_v3("u_forward", cam.forward().x, cam.forward().y, cam.forward().z);
    overlay_prog_.set_f("u_morph_t", cam.morph_t());
    overlay_prog_.set_f("u_time", time_s);
    overlay_prog_.set_f("u_dash_mode", dash_mode);

    glLineWidth(line_width);
    glBindVertexArray(line_vao_);
    glBindBuffer(GL_ARRAY_BUFFER, line_vbo_);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(LineVert), verts.data(), GL_STREAM_DRAW);
    glDrawArrays(mode, 0, static_cast<GLsizei>(verts.size()));
    glBindVertexArray(0);
}

void WorldRenderer::draw_borders(const GameState& state, const Camera& cam, const Mat4& vp, float time_s) {
    std::vector<LineVert> borders;
    borders.reserve(2048);

    // Crisp country borders and coastlines
    for (const auto& t : state.tiles) {
        if (t.biome == Biome::Water) continue;
        float alt = (t.biome == Biome::Highlands) ? 0.56f : 0.22f;
        size_t deg = t.corners.size();
        // Clean border outlines on exterior edges
        for (size_t i = 0; i < deg; ++i) {
            TileId nb = t.neighbors[i];
            if (nb < 0 || nb >= static_cast<TileId>(state.tiles.size())) continue;
            const TileState& nt = state.tiles[nb];
            if (t.owner != nt.owner && t.owner != kNeutralNation) {
                Color4 c = Color4::from_hex(0x0F172A, 0.92f);
                if (const auto* nat = state.find_nation(t.owner)) c = nat->color.darken(0.55f);
                const Vec3& a = t.corners[i];
                const Vec3& b = t.corners[(i + 1) % deg];
                borders.push_back({a.x, a.y, a.z, alt, c.r, c.g, c.b, 0.92f, 0.0f});
                borders.push_back({b.x, b.y, b.z, alt, c.r, c.g, c.b, 0.92f, 1.0f});
            } else if (nt.biome == Biome::Water && t.owner == kNeutralNation) {
                const Vec3& a = t.corners[i];
                const Vec3& b = t.corners[(i + 1) % deg];
                borders.push_back({a.x, a.y, a.z, 0.20f, 0.34f, 0.55f, 0.72f, 0.70f, 0.0f});
                borders.push_back({b.x, b.y, b.z, 0.20f, 0.34f, 0.55f, 0.72f, 0.70f, 1.0f});
            }
        }
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);

    draw_overlay_lines(borders, GL_LINES, 2.6f, cam, vp, time_s, 0.0f);
    glDepthMask(GL_TRUE);
}

void WorldRenderer::draw_paths_and_arcs(const GameState& state, const Camera& cam, const Mat4& vp, float time_s,
                                        const WorldRenderInput& input) {
    std::vector<LineVert> dotted_paths;
    std::vector<LineVert> planned_paths;
    std::vector<LineVert> arrowheads;
    std::vector<LineVert> logistics_arcs;
    std::vector<LineVert> flight_arcs;

    std::unordered_set<DivisionId> sel_set(input.selected_divisions.begin(), input.selected_divisions.end());
    std::unordered_set<NavalUnitId> sel_ship_set(input.selected_ships.begin(), input.selected_ships.end());

    // AoE2-style dotted A* active path + distinct cyan planned waypoint segments
    for (const auto& d : state.divisions) {
        if (d.embarked || d.is_empty()) continue;
        if (d.path.empty() && d.waypoints.empty()) continue;
        bool is_sel = sel_set.count(d.id) > 0;
        if (!is_sel && !input.is_spectator && d.owner != input.player_nation) continue;

        Color4 col = is_sel ? Color4::from_hex(0x0F172A, 0.95f)
                   : (input.is_spectator ? Color4::from_hex(0x1E293B, 0.48f) : Color4::from_hex(0x1E293B, 0.45f));
        if (input.is_spectator && !is_sel) {
            if (const auto* nat = state.find_nation(d.owner)) col = nat->color.darken(0.55f).with_alpha(0.48f);
        }
        if (d.merge_target_id != 0) col = Color4::from_hex(0x0284C7, 0.90f);

        Vec3 prev = state.tiles[d.tile].center;
        if (d.next_tile >= 0) {
            prev = slerp_unit(prev, state.tiles[d.next_tile].center, d.move_progress);
        }
        float u_acc = 0.0f;
        for (size_t i = 0; i < d.path.size(); ++i) {
            Vec3 cur = state.tiles[d.path[i]].center;
            Vec3 mid = slerp_unit(prev, cur, 0.5f);
            float seg_len = std::max(0.08f, geodesic_dist(prev, cur) * 8.0f);
            dotted_paths.push_back({prev.x, prev.y, prev.z, 0.72f, col.r, col.g, col.b, col.a, u_acc});
            dotted_paths.push_back({mid.x, mid.y, mid.z, 0.72f, col.r, col.g, col.b, col.a, u_acc + seg_len * 0.5f});
            dotted_paths.push_back({mid.x, mid.y, mid.z, 0.72f, col.r, col.g, col.b, col.a, u_acc + seg_len * 0.5f});
            dotted_paths.push_back({cur.x, cur.y, cur.z, 0.72f, col.r, col.g, col.b, col.a, u_acc + seg_len});
            u_acc += seg_len;

            if (i + 1 == d.path.size()) {
                Vec3 dir = (cur - prev);
                dir = (dir - cur * dir.dot(cur)).normalized();
                Vec3 side = cur.cross(dir).normalized();
                float sz = state.avg_tile_radius * 0.36f;
                Vec3 wing1 = (cur - dir * sz + side * sz * 0.7f).normalized();
                Vec3 wing2 = (cur - dir * sz - side * sz * 0.7f).normalized();
                arrowheads.push_back({wing1.x, wing1.y, wing1.z, 0.75f, col.r, col.g, col.b, col.a, 0.0f});
                arrowheads.push_back({cur.x, cur.y, cur.z, 0.75f, col.r, col.g, col.b, col.a, 0.0f});
                arrowheads.push_back({wing2.x, wing2.y, wing2.z, 0.75f, col.r, col.g, col.b, col.a, 0.0f});
                arrowheads.push_back({cur.x, cur.y, cur.z, 0.75f, col.r, col.g, col.b, col.a, 0.0f});
            }
            prev = cur;
        }

        // Subsequent planned waypoint chain (distinct bright cyan dashes)
        if (!d.waypoints.empty()) {
            Color4 wp_col = is_sel ? Color4::from_hex(0x0284C7, 0.92f) : Color4::from_hex(0x38BDF8, 0.55f);
            Vec3 w_prev = d.path.empty() ? state.tiles[d.tile].center : state.tiles[d.path.back()].center;
            float wu = 0.0f;
            for (size_t wi = 0; wi < d.waypoints.size(); ++wi) {
                TileId wt = d.waypoints[wi];
                if (wt < 0 || wt >= static_cast<TileId>(state.tiles.size())) continue;
                Vec3 w_cur = state.tiles[wt].center;
                if ((w_cur - w_prev).len_sq() < 1e-6f) continue;
                Vec3 mid = slerp_unit(w_prev, w_cur, 0.5f);
                float slen = std::max(0.10f, geodesic_dist(w_prev, w_cur) * 8.0f);
                planned_paths.push_back({w_prev.x, w_prev.y, w_prev.z, 0.78f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, wu});
                planned_paths.push_back({mid.x, mid.y, mid.z, 0.78f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, wu + slen * 0.5f});
                planned_paths.push_back({mid.x, mid.y, mid.z, 0.78f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, wu + slen * 0.5f});
                planned_paths.push_back({w_cur.x, w_cur.y, w_cur.z, 0.78f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, wu + slen});
                wu += slen;

                if (wi + 1 == d.waypoints.size()) {
                    Vec3 dir = (w_cur - w_prev);
                    dir = (dir - w_cur * dir.dot(w_cur)).normalized();
                    Vec3 side = w_cur.cross(dir).normalized();
                    float sz = state.avg_tile_radius * 0.34f;
                    Vec3 wing1 = (w_cur - dir * sz + side * sz * 0.65f).normalized();
                    Vec3 wing2 = (w_cur - dir * sz - side * sz * 0.65f).normalized();
                    arrowheads.push_back({wing1.x, wing1.y, wing1.z, 0.80f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, 0.0f});
                    arrowheads.push_back({w_cur.x, w_cur.y, w_cur.z, 0.80f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, 0.0f});
                    arrowheads.push_back({wing2.x, wing2.y, wing2.z, 0.80f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, 0.0f});
                    arrowheads.push_back({w_cur.x, w_cur.y, w_cur.z, 0.80f, wp_col.r, wp_col.g, wp_col.b, wp_col.a, 0.0f});
                }
                w_prev = w_cur;
            }
        }
    }

    // Live Shift+RMB waypoint drag preview
    if (input.is_waypoint_dragging && input.waypoint_preview.size() >= 2) {
        Color4 wc = Color4::from_hex(0x0284C7, 0.95f);
        float wu = 0.0f;
        for (size_t i = 0; i + 1 < input.waypoint_preview.size(); ++i) {
            Vec3 a = state.tiles[input.waypoint_preview[i]].center;
            Vec3 b = state.tiles[input.waypoint_preview[i + 1]].center;
            planned_paths.push_back({a.x, a.y, a.z, 0.88f, wc.r, wc.g, wc.b, wc.a, wu});
            planned_paths.push_back({b.x, b.y, b.z, 0.88f, wc.r, wc.g, wc.b, wc.a, wu + 1.0f});
            wu += 1.0f;
        }
    }

    // Frontline drag preview ribbon (Alt+RMB)
    if (input.is_frontline_dragging && input.frontline_preview.size() >= 2) {
        Color4 pc = Color4::from_hex(0xF59E0B, 0.95f);
        float u_acc = 0.0f;
        for (size_t i = 0; i + 1 < input.frontline_preview.size(); ++i) {
            Vec3 a = state.tiles[input.frontline_preview[i]].center;
            Vec3 b = state.tiles[input.frontline_preview[i + 1]].center;
            arrowheads.push_back({a.x, a.y, a.z, 0.85f, pc.r, pc.g, pc.b, pc.a, u_acc});
            arrowheads.push_back({b.x, b.y, b.z, 0.85f, pc.r, pc.g, pc.b, pc.a, u_acc + 1.0f});
            u_acc += 1.0f;
        }
    }

    // Naval route trajectories (dashed cyan) & amphibious landing arrow (amber)
    for (const auto& s : state.naval_units) {
        if (s.hp <= 0.0f || s.current_tile < 0 || s.current_tile >= static_cast<TileId>(state.tiles.size())) continue;
        if (s.path.empty() && s.disembark_target_tile == kInvalidTile) continue;
        bool is_sel = (sel_ship_set.count(s.id) > 0);
        if (s.logistics_active && !is_sel) continue;
        if (!is_sel && !input.is_spectator && s.owner != input.player_nation) continue;

        Color4 col = is_sel ? Color4::from_hex(0x0284C7, 0.96f)
                   : (input.is_spectator ? Color4::from_hex(0x0EA5E9, 0.48f) : Color4::from_hex(0x0EA5E9, 0.52f));
        Vec3 prev = compute_ship_sphere_pos(state, s);
        float u_acc = 0.0f;
        for (size_t i = 0; i < s.path.size(); ++i) {
            TileId wt = s.path[i];
            if (wt < 0 || wt >= static_cast<TileId>(state.tiles.size())) continue;
            Vec3 cur = state.tiles[wt].center;
            Vec3 mid = slerp_unit(prev, cur, 0.5f);
            float seg_len = std::max(0.08f, geodesic_dist(prev, cur) * 8.0f);
            dotted_paths.push_back({prev.x, prev.y, prev.z, 0.44f, col.r, col.g, col.b, col.a, u_acc});
            dotted_paths.push_back({mid.x, mid.y, mid.z, 0.44f, col.r, col.g, col.b, col.a, u_acc + seg_len * 0.5f});
            dotted_paths.push_back({mid.x, mid.y, mid.z, 0.44f, col.r, col.g, col.b, col.a, u_acc + seg_len * 0.5f});
            dotted_paths.push_back({cur.x, cur.y, cur.z, 0.44f, col.r, col.g, col.b, col.a, u_acc + seg_len});
            u_acc += seg_len;

            if (i + 1 == s.path.size() && s.disembark_target_tile == kInvalidTile) {
                Vec3 dir = (cur - prev);
                dir = (dir - cur * dir.dot(cur)).normalized();
                Vec3 side = cur.cross(dir).normalized();
                float sz = state.avg_tile_radius * 0.34f;
                Vec3 wing1 = (cur - dir * sz + side * sz * 0.65f).normalized();
                Vec3 wing2 = (cur - dir * sz - side * sz * 0.65f).normalized();
                arrowheads.push_back({wing1.x, wing1.y, wing1.z, 0.48f, col.r, col.g, col.b, col.a, 0.0f});
                arrowheads.push_back({cur.x, cur.y, cur.z, 0.48f, col.r, col.g, col.b, col.a, 0.0f});
                arrowheads.push_back({wing2.x, wing2.y, wing2.z, 0.48f, col.r, col.g, col.b, col.a, 0.0f});
                arrowheads.push_back({cur.x, cur.y, cur.z, 0.48f, col.r, col.g, col.b, col.a, 0.0f});
            }
            prev = cur;
        }

        if (s.type == NavalUnitType::TransportShip &&
            s.disembark_target_tile >= 0 && s.disembark_target_tile < static_cast<TileId>(state.tiles.size())) {
            Color4 lc = Color4::from_hex(0xF59E0B, 0.96f);
            Vec3 cur = state.tiles[s.disembark_target_tile].center;
            Vec3 mid = slerp_unit(prev, cur, 0.5f);
            float seg_len = std::max(0.08f, geodesic_dist(prev, cur) * 8.0f);
            planned_paths.push_back({prev.x, prev.y, prev.z, 0.52f, lc.r, lc.g, lc.b, lc.a, 0.0f});
            planned_paths.push_back({mid.x, mid.y, mid.z, 0.52f, lc.r, lc.g, lc.b, lc.a, seg_len * 0.5f});
            planned_paths.push_back({mid.x, mid.y, mid.z, 0.52f, lc.r, lc.g, lc.b, lc.a, seg_len * 0.5f});
            planned_paths.push_back({cur.x, cur.y, cur.z, 0.52f, lc.r, lc.g, lc.b, lc.a, seg_len});

            Vec3 dir = (cur - prev);
            dir = (dir - cur * dir.dot(cur)).normalized();
            Vec3 side = cur.cross(dir).normalized();
            float sz = state.avg_tile_radius * 0.36f;
            Vec3 wing1 = (cur - dir * sz + side * sz * 0.65f).normalized();
            Vec3 wing2 = (cur - dir * sz - side * sz * 0.65f).normalized();
            arrowheads.push_back({wing1.x, wing1.y, wing1.z, 0.56f, lc.r, lc.g, lc.b, lc.a, 0.0f});
            arrowheads.push_back({cur.x, cur.y, cur.z, 0.56f, lc.r, lc.g, lc.b, lc.a, 0.0f});
            arrowheads.push_back({wing2.x, wing2.y, wing2.z, 0.56f, lc.r, lc.g, lc.b, lc.a, 0.0f});
            arrowheads.push_back({cur.x, cur.y, cur.z, 0.56f, lc.r, lc.g, lc.b, lc.a, 0.0f});
        }
        if (s.type == NavalUnitType::CargoShip &&
            s.supply_drop_tile >= 0 && s.supply_drop_tile < static_cast<TileId>(state.tiles.size())) {
            Color4 ec = Color4::from_hex(0x10B981, 0.96f);
            Vec3 cur = state.tiles[s.supply_drop_tile].center;
            Vec3 mid = slerp_unit(prev, cur, 0.5f);
            float seg_len = std::max(0.08f, geodesic_dist(prev, cur) * 8.0f);
            planned_paths.push_back({prev.x, prev.y, prev.z, 0.54f, ec.r, ec.g, ec.b, ec.a, 0.0f});
            planned_paths.push_back({mid.x, mid.y, mid.z, 0.54f, ec.r, ec.g, ec.b, ec.a, seg_len * 0.5f});
            planned_paths.push_back({mid.x, mid.y, mid.z, 0.54f, ec.r, ec.g, ec.b, ec.a, seg_len * 0.5f});
            planned_paths.push_back({cur.x, cur.y, cur.z, 0.54f, ec.r, ec.g, ec.b, ec.a, seg_len});

            Vec3 dir = (cur - prev);
            dir = (dir - cur * dir.dot(cur)).normalized();
            Vec3 side = cur.cross(dir).normalized();
            float sz = state.avg_tile_radius * 0.34f;
            Vec3 wing1 = (cur - dir * sz + side * sz * 0.65f).normalized();
            Vec3 wing2 = (cur - dir * sz - side * sz * 0.65f).normalized();
            arrowheads.push_back({wing1.x, wing1.y, wing1.z, 0.58f, ec.r, ec.g, ec.b, ec.a, 0.0f});
            arrowheads.push_back({cur.x, cur.y, cur.z, 0.58f, ec.r, ec.g, ec.b, ec.a, 0.0f});
            arrowheads.push_back({wing2.x, wing2.y, wing2.z, 0.58f, ec.r, ec.g, ec.b, ec.a, 0.0f});
            arrowheads.push_back({cur.x, cur.y, cur.z, 0.58f, ec.r, ec.g, ec.b, ec.a, 0.0f});
        }
    }

    // Active aviation sortie & airlift arcs
    for (const auto& a : state.air_units) {
        if (a.state != AirState::FlyingToTarget && a.state != AirState::Returning) continue;
        if (a.home_tile < 0 || a.home_tile >= static_cast<TileId>(state.tiles.size()) ||
            a.target_tile < 0 || a.target_tile >= static_cast<TileId>(state.tiles.size())) continue;
        TileId from_t = (a.state == AirState::FlyingToTarget) ? a.home_tile : a.target_tile;
        TileId to_t = (a.state == AirState::FlyingToTarget) ? a.target_tile : a.home_tile;
        const Vec3& p_from = state.tiles[from_t].center;
        const Vec3& p_to = state.tiles[to_t].center;
        Color4 ac = (a.state == AirState::Returning)
                  ? Color4::from_hex(0x64748B, 0.50f)
                  : (a.type == AirUnitType::FighterBomber ? Color4::from_hex(0xEF4444, 0.86f)
                  : (a.type == AirUnitType::CargoPlane ? Color4::from_hex(0x10B981, 0.92f)
                                                       : Color4::from_hex(0x2563EB, 0.86f)));
        const int segs = 14;
        for (int i = 0; i < segs; ++i) {
            float t0 = static_cast<float>(i) / segs;
            float t1 = static_cast<float>(i + 1) / segs;
            Vec3 p0 = slerp_unit(p_from, p_to, t0);
            Vec3 p1 = slerp_unit(p_from, p_to, t1);
            float h0 = 0.7f + 2.3f * std::sin(t0 * kPi);
            float h1 = 0.7f + 2.3f * std::sin(t1 * kPi);
            logistics_arcs.push_back({p0.x, p0.y, p0.z, h0, ac.r, ac.g, ac.b, ac.a, t0 * 6.0f});
            logistics_arcs.push_back({p1.x, p1.y, p1.z, h1, ac.r, ac.g, ac.b, ac.a, t1 * 6.0f});
        }
    }

    // Air/Sea logistics bridge arcs (sea lanes follow strictly Water hex-by-hex routes!)
    for (const auto& br : state.logistics_bridges) {
        if (br.from_tile < 0 || br.to_tile < 0 ||
            br.from_tile >= static_cast<TileId>(state.tiles.size()) ||
            br.to_tile >= static_cast<TileId>(state.tiles.size())) continue;
        Color4 c = br.is_sea ? Color4::from_hex(0x0284C7, 0.88f) : Color4::from_hex(0x10B981, 0.88f);
        if (br.is_sea && !br.route_tiles.empty()) {
            Vec3 prev = state.tiles[br.from_tile].center;
            float u = 0.0f;
            for (TileId wt : br.route_tiles) {
                if (wt < 0 || wt >= static_cast<TileId>(state.tiles.size())) continue;
                Vec3 cur = state.tiles[wt].center;
                float seg = std::max(0.15f, geodesic_dist(prev, cur) * 8.0f);
                logistics_arcs.push_back({prev.x, prev.y, prev.z, 0.36f, c.r, c.g, c.b, c.a, u});
                logistics_arcs.push_back({cur.x, cur.y, cur.z, 0.36f, c.r, c.g, c.b, c.a, u + seg});
                u += seg;
                prev = cur;
            }
            Vec3 dst = state.tiles[br.to_tile].center;
            logistics_arcs.push_back({prev.x, prev.y, prev.z, 0.36f, c.r, c.g, c.b, c.a, u});
            logistics_arcs.push_back({dst.x, dst.y, dst.z, 0.36f, c.r, c.g, c.b, c.a, u + 0.6f});
        } else {
            const Vec3& a = state.tiles[br.from_tile].center;
            const Vec3& b = state.tiles[br.to_tile].center;
            const int segs = 16;
            for (int i = 0; i < segs; ++i) {
                float t0 = static_cast<float>(i) / segs;
                float t1 = static_cast<float>(i + 1) / segs;
                Vec3 p0 = slerp_unit(a, b, t0);
                Vec3 p1 = slerp_unit(a, b, t1);
                float h0 = 0.8f + (br.is_sea ? 0.5f : 3.2f) * std::sin(t0 * kPi);
                float h1 = 0.8f + (br.is_sea ? 0.5f : 3.2f) * std::sin(t1 * kPi);
                logistics_arcs.push_back({p0.x, p0.y, p0.z, h0, c.r, c.g, c.b, c.a, t0 * 6.0f});
                logistics_arcs.push_back({p1.x, p1.y, p1.z, h1, c.r, c.g, c.b, c.a, t1 * 6.0f});
            }
        }
    }

    // Missile flight arcs & AA tracers
    for (const auto& m : state.missiles) {
        if (m.launch_tile < 0 || m.launch_tile >= static_cast<TileId>(state.tiles.size()) ||
            m.target_tile < 0 || m.target_tile >= static_cast<TileId>(state.tiles.size())) continue;
        const Vec3& a = state.tiles[m.launch_tile].center;
        const Vec3& b = state.tiles[m.target_tile].center;
        Color4 c = Color4::from_hex(0xEF4444, 0.92f);
        const int segs = 20;
        for (int i = 0; i < segs; ++i) {
            float t0 = static_cast<float>(i) / segs;
            float t1 = static_cast<float>(i + 1) / segs;
            if (t0 > m.progress) break;
            t1 = std::min(t1, m.progress);
            Vec3 p0 = slerp_unit(a, b, t0);
            Vec3 p1 = slerp_unit(a, b, t1);
            float h0 = 0.9f + 7.5f * std::sin(t0 * kPi);
            float h1 = 0.9f + 7.5f * std::sin(t1 * kPi);
            flight_arcs.push_back({p0.x, p0.y, p0.z, h0, c.r, c.g, c.b, c.a, 0.0f});
            flight_arcs.push_back({p1.x, p1.y, p1.z, h1, c.r, c.g, c.b, c.a, 0.0f});
        }
    }

    for (const auto& ev : state.vfx_events) {
        if (ev.type == VfxType::AATracer || ev.type == VfxType::NavalShell) {
            float alpha = 1.0f - ev.age / std::max(0.01f, ev.duration);
            flight_arcs.push_back({ev.from_pos.x, ev.from_pos.y, ev.from_pos.z, 0.9f,
                                   ev.color.r, ev.color.g, ev.color.b, alpha, 0.0f});
            flight_arcs.push_back({ev.to_pos.x, ev.to_pos.y, ev.to_pos.z, 2.2f,
                                   ev.color.r, ev.color.g, ev.color.b, alpha, 0.0f});
        }
    }
    for (const auto& cv : state.custom_vfx) {
        if (!cv.beam) continue;
        float alpha = clamp_val(1.0f - cv.age / std::max(0.01f, cv.duration), 0.0f, 1.0f);
        flight_arcs.push_back({cv.from_pos.x, cv.from_pos.y, cv.from_pos.z, 1.0f,
                               cv.color.r, cv.color.g, cv.color.b, alpha, 0.0f});
        flight_arcs.push_back({cv.to_pos.x, cv.to_pos.y, cv.to_pos.z, 1.0f,
                               cv.color.r, cv.color.g, cv.color.b, alpha, 0.0f});
    }
    for (const auto& ml : state.mod_map_lines) {
        if (ml.from < 0 || ml.from >= static_cast<TileId>(state.tiles.size()) ||
            ml.to < 0 || ml.to >= static_cast<TileId>(state.tiles.size())) continue;
        const Vec3& a = state.tiles[static_cast<size_t>(ml.from)].center;
        const Vec3& b = state.tiles[static_cast<size_t>(ml.to)].center;
        auto& dst = ml.dashed ? dotted_paths : flight_arcs;
        const int segs = 12;
        for (int i = 0; i < segs; ++i) {
            float t0 = static_cast<float>(i) / segs;
            float t1 = static_cast<float>(i + 1) / segs;
            Vec3 p0 = slerp_unit(a, b, t0);
            Vec3 p1 = slerp_unit(a, b, t1);
            float h0 = 0.6f + ml.height * std::sin(t0 * kPi);
            float h1 = 0.6f + ml.height * std::sin(t1 * kPi);
            dst.push_back({p0.x, p0.y, p0.z, h0, ml.color.r, ml.color.g, ml.color.b, ml.color.a, t0 * 6.0f});
            dst.push_back({p1.x, p1.y, p1.z, h1, ml.color.r, ml.color.g, ml.color.b, ml.color.a, t1 * 6.0f});
        }
    }

    glDisable(GL_DEPTH_TEST);
    draw_overlay_lines(planned_paths, GL_LINES, 2.5f, cam, vp, time_s, 1.0f);
    draw_overlay_lines(dotted_paths, GL_LINES, 3.0f, cam, vp, time_s, 1.0f);
    draw_overlay_lines(arrowheads, GL_LINES, 2.8f, cam, vp, time_s, 0.0f);
    draw_overlay_lines(logistics_arcs, GL_LINES, 2.5f, cam, vp, time_s, 2.0f);
    draw_overlay_lines(flight_arcs, GL_LINES, 3.0f, cam, vp, time_s, 0.0f);
}

void WorldRenderer::draw_mod_world_draws(const GameState& state, const Camera& cam, const Mat4& vp, float time_s,
                                         const mods::ModManager& mod_mgr) {
    const auto& cmds = mod_mgr.world_draw_cmds();
    if (cmds.empty()) return;

    std::vector<BldgVert> mverts;
    std::vector<LineVert> lverts;
    std::vector<LineVert> dverts;
    const size_t nt = state.tiles.size();

    for (const auto& cmd : cmds) {
        if (cmd.kind == mods::ModWorldDrawKind::Mesh) {
            if (cmd.tile < 0 || static_cast<size_t>(cmd.tile) >= nt) continue;
            const auto* mesh = mod_mgr.find_mesh(cmd.asset_id);
            if (!mesh || mesh->tris.empty()) continue;
            const TileState& t = state.tiles[static_cast<size_t>(cmd.tile)];
            Vec3 ref = (std::abs(t.center.y) < 0.9f) ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
            Vec3 bx = ref.cross(t.center).normalized();
            Vec3 by = t.center.cross(bx).normalized();
            float cy = std::cos(cmd.yaw_rad);
            float sy = std::sin(cmd.yaw_rad);
            Vec3 rx = bx * cy + by * sy;
            Vec3 ry = by * cy - bx * sy;
            float horiz_sc = state.avg_tile_radius * 0.52f * cmd.scale;
            float alt_sc = 1.6f * cmd.scale;
            auto xform_pt = [&](const Vec3& p, float& out_alt) -> Vec3 {
                out_alt = cmd.alt + p.y * alt_sc;
                return (t.center + rx * (p.x * horiz_sc) + ry * (p.z * horiz_sc)).normalized();
            };
            auto xform_n = [&](const Vec3& n) -> Vec3 {
                Vec3 w = rx * n.x + ry * n.z + t.center * n.y;
                return (w.len_sq() > 1e-10f) ? w.normalized() : t.center;
            };
            for (const auto& tri : mesh->tris) {
                float a0, a1, a2;
                Vec3 p0 = xform_pt(tri.p0, a0);
                Vec3 p1 = xform_pt(tri.p1, a1);
                Vec3 p2 = xform_pt(tri.p2, a2);
                Vec3 n0 = xform_n(tri.n0);
                Vec3 n1 = xform_n(tri.n1);
                Vec3 n2 = xform_n(tri.n2);
                mverts.push_back({p0.x, p0.y, p0.z, t.center.x, t.center.y, t.center.z, a0, n0.x, n0.y, n0.z, cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a});
                mverts.push_back({p1.x, p1.y, p1.z, t.center.x, t.center.y, t.center.z, a1, n1.x, n1.y, n1.z, cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a});
                mverts.push_back({p2.x, p2.y, p2.z, t.center.x, t.center.y, t.center.z, a2, n2.x, n2.y, n2.z, cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a});
            }
        } else if (cmd.kind == mods::ModWorldDrawKind::WorldLine) {
            if (cmd.tile < 0 || static_cast<size_t>(cmd.tile) >= nt ||
                cmd.tile2 < 0 || static_cast<size_t>(cmd.tile2) >= nt) continue;
            const Vec3& a = state.tiles[static_cast<size_t>(cmd.tile)].center;
            const Vec3& b = state.tiles[static_cast<size_t>(cmd.tile2)].center;
            auto& dst = cmd.dashed ? dverts : lverts;
            const int segs = 14;
            for (int i = 0; i < segs; ++i) {
                float u0 = static_cast<float>(i) / segs;
                float u1 = static_cast<float>(i + 1) / segs;
                Vec3 p0 = slerp_unit(a, b, u0);
                Vec3 p1 = slerp_unit(a, b, u1);
                float h0 = 0.35f + cmd.alt * std::sin(u0 * kPi);
                float h1 = 0.35f + cmd.alt * std::sin(u1 * kPi);
                dst.push_back({p0.x, p0.y, p0.z, h0, cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a, u0 * 10.0f});
                dst.push_back({p1.x, p1.y, p1.z, h1, cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a, u1 * 10.0f});
            }
        }
    }

    if (!mverts.empty()) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glDepthMask(GL_TRUE);
        bldg_prog_.use();
        bldg_prog_.set_mat4("u_view_proj", vp.m);
        bldg_prog_.set_v3("u_right", cam.right().x, cam.right().y, cam.right().z);
        bldg_prog_.set_v3("u_up", cam.up().x, cam.up().y, cam.up().z);
        bldg_prog_.set_v3("u_forward", cam.forward().x, cam.forward().y, cam.forward().z);
        bldg_prog_.set_f("u_morph_t", cam.morph_t());
        bldg_prog_.set_f("u_lod_alpha", 1.0f);
        glBindVertexArray(bldg_vao_);
        glBindBuffer(GL_ARRAY_BUFFER, bldg_vbo_);
        glBufferData(GL_ARRAY_BUFFER, mverts.size() * sizeof(BldgVert), mverts.data(), GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(mverts.size()));
        glBindVertexArray(0);
    }
    if (!lverts.empty()) draw_overlay_lines(lverts, GL_LINES, 2.5f, cam, vp, time_s, 0.0f);
    if (!dverts.empty()) draw_overlay_lines(dverts, GL_LINES, 2.5f, cam, vp, time_s, 2.0f);
}

void WorldRenderer::blit_scene_to_screen(int fb_w, int fb_h, float time_s, const WorldRenderInput& input) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fb_w, fb_h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    if (input.allow_mod_shaders && input.mod_mgr && !input.mod_mgr->active_post_shader().shader_id.empty()) {
        const auto& req = input.mod_mgr->active_post_shader();
        auto it = mod_post_shaders_.find(req.shader_id);
        if (it != mod_post_shaders_.end()) {
            it->second.use();
            it->second.set_i("u_scene", 0);
            it->second.set_f("u_time", time_s);
            it->second.set_v2("u_resolution", static_cast<float>(fb_w), static_cast<float>(fb_h));
            it->second.set_v4("u_params", req.params[0], req.params[1], req.params[2], req.params[3]);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, scene_fbo_.color_tex);
            glBindVertexArray(empty_vao_);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindVertexArray(0);
            return;
        }
    }

    blur_prog_.use();
    blur_prog_.set_i("u_tex", 0);
    blur_prog_.set_v2("u_dir", 0.0f, 0.0f); // identity copy
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scene_fbo_.color_tex);
    glBindVertexArray(empty_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
}

void WorldRenderer::render_world_and_blur(const GameState& state, const Camera& cam,
                                          int fb_w, int fb_h, float time_s,
                                          const WorldRenderInput& input) {
    if (state.tiles.empty()) return;
    if (built_tile_count_ != state.tiles.size()) {
        rebuild_static_mesh(state);
    }

    scene_fbo_.ensure(fb_w, fb_h, true);
    int bw = std::max(1, fb_w / 2);
    int bh = std::max(1, fb_h / 2);
    blur_a_.ensure(bw, bh, false);
    blur_b_.ensure(bw, bh, false);

    update_tile_attributes(state, input);

    float aspect = static_cast<float>(fb_w) / static_cast<float>(std::max(1, fb_h));
    Mat4 vp = cam.view_proj(aspect);

    // 1. Render world into scene_fbo_
    glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo_.fbo);
    glViewport(0, 0, fb_w, fb_h);
    glClearColor(0.86f, 0.91f, 0.96f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    // Sky + globe atmospheric halo
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    sky_prog_.use();
    sky_prog_.set_f("u_aspect", aspect);
    sky_prog_.set_f("u_morph_t", cam.morph_t());
    sky_prog_.set_f("u_globe_ndc_r", cam.globe_ndc_radius());
    Color4 sky_top{0.925f, 0.955f, 0.985f, 1.0f};
    Color4 sky_bot{0.825f, 0.880f, 0.942f, 1.0f};
    Color4 halo_col{0.56f, 0.77f, 0.98f, 1.0f};
    if (input.theme && input.theme->has_sky) {
        sky_top = input.theme->sky_top;
        sky_bot = input.theme->sky_bottom;
        halo_col = input.theme->halo_col;
    }
    if (input.mod_mgr && input.mod_mgr->has_sky_override()) {
        sky_top = input.mod_mgr->sky_override_top();
        sky_bot = input.mod_mgr->sky_override_bot();
        halo_col = input.mod_mgr->sky_override_halo();
    }
    sky_prog_.set_v3("u_sky_top", sky_top.r, sky_top.g, sky_top.b);
    sky_prog_.set_v3("u_sky_bot", sky_bot.r, sky_bot.g, sky_bot.b);
    sky_prog_.set_v3("u_halo_col", halo_col.r, halo_col.g, halo_col.b);
    glBindVertexArray(empty_vao_);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Hex globe / morphed flat 2D map
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    tile_prog_.use();
    tile_prog_.set_mat4("u_view_proj", vp.m);
    tile_prog_.set_v3("u_right", cam.right().x, cam.right().y, cam.right().z);
    tile_prog_.set_v3("u_up", cam.up().x, cam.up().y, cam.up().z);
    tile_prog_.set_v3("u_forward", cam.forward().x, cam.forward().y, cam.forward().z);
    tile_prog_.set_f("u_morph_t", cam.morph_t());
    tile_prog_.set_f("u_time", time_s);
    tile_prog_.set_i("u_use_tex", 0);
    tile_prog_.set_i("u_overlay_only", 0);
    tile_prog_.set_f("u_tex_alpha", 1.0f);
    tile_prog_.set_i("u_tex", 0);

    glBindVertexArray(tile_vao_);
    glDrawArrays(GL_TRIANGLES, 0, tile_vert_count_);

    // Optional mod biome texture pack pass (blends over base biome/nation color)
    if (input.textures && input.tex_pack && !input.tex_pack->biomes.empty()) {
        static constexpr const char* kBiomeKeys[3] = {"water", "plains", "highlands"};
        tile_prog_.set_i("u_use_tex", 1);
        tile_prog_.set_i("u_overlay_only", 0);
        tile_prog_.set_f("u_tex_alpha", 0.55f);
        glActiveTexture(GL_TEXTURE0);
        for (int bi = 0; bi < 3; ++bi) {
            if (biome_ebo_counts_[bi] <= 0) continue;
            auto it = input.tex_pack->biomes.find(kBiomeKeys[bi]);
            if (it == input.tex_pack->biomes.end()) continue;
            const auto* tex = input.textures->get(it->second);
            if (!tex || tex->id == 0) continue;
            glBindTexture(GL_TEXTURE_2D, tex->id);
            const void* off_ptr = reinterpret_cast<const void*>(
                static_cast<uintptr_t>(biome_ebo_offsets_[bi]) * sizeof(uint32_t));
            glDrawElements(GL_TRIANGLES, biome_ebo_counts_[bi], GL_UNSIGNED_INT, off_ptr);
        }
    }
    glBindVertexArray(0);

    // Optional mod nation texture overlay pass (keeps borders/hatching/miniatures on top)
    draw_nation_tex_overlays(state, input.textures);

    // Borders, miniature buildings on built hexes, paths, logistics arcs, tracers
    draw_borders(state, cam, vp, time_s);
    if (input.show_miniatures) {
        draw_building_miniatures(state, cam, vp);
    }
    if (input.mod_mgr) {
        draw_mod_world_draws(state, cam, vp, time_s, *input.mod_mgr);
    }
    if (!input.in_lobby) {
        draw_paths_and_arcs(state, cam, vp, time_s, input);
    }

    // 2. Two-pass separable blur into half-res blur_b_ for true Liquid Glass backdrop
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    blur_prog_.use();
    blur_prog_.set_i("u_tex", 0);
    glBindVertexArray(empty_vao_);

    // Pass 1H
    glBindFramebuffer(GL_FRAMEBUFFER, blur_a_.fbo);
    glViewport(0, 0, bw, bh);
    glBindTexture(GL_TEXTURE_2D, scene_fbo_.color_tex);
    blur_prog_.set_v2("u_dir", 2.0f / bw, 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Pass 1V
    glBindFramebuffer(GL_FRAMEBUFFER, blur_b_.fbo);
    glBindTexture(GL_TEXTURE_2D, blur_a_.color_tex);
    blur_prog_.set_v2("u_dir", 0.0f, 2.0f / bh);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Pass 2H
    glBindFramebuffer(GL_FRAMEBUFFER, blur_a_.fbo);
    glBindTexture(GL_TEXTURE_2D, blur_b_.color_tex);
    blur_prog_.set_v2("u_dir", 3.0f / bw, 0.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // Pass 2V
    glBindFramebuffer(GL_FRAMEBUFFER, blur_b_.fbo);
    glBindTexture(GL_TEXTURE_2D, blur_a_.color_tex);
    blur_prog_.set_v2("u_dir", 0.0f, 3.0f / bh);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBindVertexArray(0);

    // 3. Blit sharp scene_fbo_ to screen (with optional validated mod post shader)
    blit_scene_to_screen(fb_w, fb_h, time_s, input);
}

void WorldRenderer::render_world_markers(const GameState& state, const Camera& cam,
                                         UiGlassRenderer& ui, FontRenderer& font,
                                         float view_w, float view_h,
                                         const WorldRenderInput& input) {
    last_div_hits_.clear();
    last_ship_hits_.clear();
    last_cluster_hits_.clear();
    if (input.mod_mgr && input.textures) {
        for (const auto& cmd : input.mod_mgr->world_draw_cmds()) {
            if (cmd.kind != mods::ModWorldDrawKind::Billboard) continue;
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state.tiles.size())) continue;
            const auto* tex = input.textures->get(cmd.asset_id);
            if (!tex || tex->id == 0) continue;
            Vec2 px;
            if (!cam.project_to_screen(state.tiles[static_cast<size_t>(cmd.tile)].center, cmd.alt, view_w, view_h, px)) continue;
            float sz = cmd.size_px;
            ui.draw_textured_rect({px.x - sz * 0.5f, px.y - sz * 0.5f, sz, sz}, tex->id, 0.0f, cmd.color.a, cmd.color);
        }
    }
    if (input.mod_mgr && !input.mod_mgr->hud_visibility().markers) {
        return;
    }
    if (input.in_lobby) {
        // Only show subtle nation name pins in lobby
        for (const auto& n : state.nations) {
            if (n.capital_tile < 0) continue;
            Vec2 px;
            if (!cam.project_to_screen(state.tiles[n.capital_tile].center, 0.6f, view_w, view_h, px)) continue;
            Vec2 sz = font.measure_text(n.name, 12, true);
            Rect r{px.x - sz.x * 0.5f - 10, px.y - 12, sz.x + 20, 24};
            ui.draw_solid_rect(r, 12.0f, {1.0f, 1.0f, 1.0f, 0.86f}, n.color.with_alpha(0.9f));
            font.draw_text_centered(n.name, px.x, px.y, 12, Color4::from_hex(0x0F172A), true);
        }
        return;
    }

    const float zoom = cam.zoom();
    std::unordered_set<DivisionId> sel_set(input.selected_divisions.begin(), input.selected_divisions.end());
    std::unordered_set<NavalUnitId> sel_ship_set(input.selected_ships.begin(), input.selected_ships.end());

    // 1. Minimal armed warhead indicator dot on MissileSilos & aircraft count pill on Airports
    if (zoom > 0.36f) {
        for (const auto& t : state.tiles) {
            if (t.biome == Biome::Water || t.owner == kNeutralNation) continue;
            bool has_nuke = false;
            bool has_airport = false;
            for (const auto& s : t.slots) {
                if (s.type == BuildingType::MissileSilo && s.operational && s.warhead_count > 0) has_nuke = true;
                if (s.type == BuildingType::Airport && s.operational) has_airport = true;
            }
            if (!has_nuke && (!has_airport || zoom <= 0.50f || input.in_editor || t.owner != input.player_nation)) continue;
            float alt = (t.biome == Biome::Highlands) ? 0.65f : 0.35f;
            Vec2 px;
            if (!cam.project_to_screen(t.center, alt, view_w, view_h, px)) continue;
            if (has_nuke) {
                ui.draw_circle({px.x + 14.0f, px.y + 12.0f}, 5.5f, Color4::from_hex(0xDC2626), {1.0f, 1.0f, 1.0f, 0.95f});
            }
            if (has_airport && zoom > 0.50f && !input.in_editor && t.owner == input.player_nation) {
                int air_cnt = 0;
                for (const auto& a : state.air_units) {
                    if (a.state != AirState::Destroyed && a.home_tile == t.id) ++air_cnt;
                }
                if (air_cnt > 0) {
                    Rect ap{px.x - 28.0f, px.y + 9.0f, 30.0f, 15.0f};
                    ui.draw_solid_rect(ap, 6.0f, Color4::from_hex(0x1E242B, 0.84f), {1.0f, 1.0f, 1.0f, 0.78f});
                    draw_air_unit_icon(ui, AirUnitType::FighterBomber, {ap.x + 2.0f, ap.y + 1.5f, 12.0f, 12.0f}, kIconMonoLight);
                    char ab[12];
                    std::snprintf(ab, sizeof(ab), "%d", air_cnt);
                    font.draw_text_centered(ab, ap.x + 21.0f, ap.y + 7.5f, 9, kIconMonoLight, true);
                }
            }
        }
    }

    // 1b. In Editor mode show deposit multipliers & capital name tags
    if (input.in_editor) {
        if (zoom > 0.34f) {
            for (const auto& t : state.tiles) {
                if (t.biome == Biome::Water || t.deposit == DepositRichness::Normal) continue;
                float alt = (t.biome == Biome::Highlands) ? 0.55f : 0.25f;
                Vec2 px;
                if (!cam.project_to_screen(t.center, alt, view_w, view_h, px)) continue;
                const char* tag = deposit_richness_short(t.deposit);
                ui.draw_solid_rect({px.x - 16.0f, px.y + 22.0f, 32.0f, 14.0f}, 5.0f,
                                   Color4{0.12f, 0.14f, 0.17f, 0.80f}, {1.0f, 1.0f, 1.0f, 0.72f});
                font.draw_text_centered(tag, px.x, px.y + 29.0f, 9, {1.0f, 1.0f, 1.0f, 0.96f}, true);
            }
        }
        if (zoom < 0.45f) {
            for (const auto& n : state.nations) {
                if (n.capital_tile < 0 || n.capital_tile >= static_cast<TileId>(state.tiles.size())) continue;
                Vec2 px;
                if (!cam.project_to_screen(state.tiles[n.capital_tile].center, 0.6f, view_w, view_h, px)) continue;
                Vec2 sz = font.measure_text(n.name, 11, true);
                Rect r{px.x - sz.x * 0.5f - 8.0f, px.y + 8.0f, sz.x + 16.0f, 20.0f};
                ui.draw_solid_rect(r, 10.0f, {1.0f, 1.0f, 1.0f, 0.86f}, n.color.with_alpha(0.9f));
                font.draw_text_centered(n.name, px.x, px.y + 18.0f, 11, Color4::from_hex(0x0F172A), true);
            }
        }
    }

    // 1c. Per-hex recruitment field manpower pills, stacked active progress bars & waiting queue badges
    struct TileRecVisual {
        std::vector<const RecruitOrder*> active;
        int queued_count = 0;
        int first_queue_pos = 0;
    };
    std::unordered_map<TileId, TileRecVisual> rec_vis;
    if (!input.in_editor) {
        int q_seq = 0;
        for (const auto& o : state.recruit_orders) {
            if (o.owner != input.player_nation || o.tile < 0) continue;
            auto& rv = rec_vis[o.tile];
            if (o.active) {
                rv.active.push_back(&o);
            } else {
                ++q_seq;
                if (rv.first_queue_pos == 0) rv.first_queue_pos = q_seq;
                ++rv.queued_count;
            }
        }
    }
    auto draw_tile_rec_progress = [&](TileId tid, float px, float base_y) {
        auto it = rec_vis.find(tid);
        if (it == rec_vis.end()) return;
        const auto& rv = it->second;
        size_t bars = std::min<size_t>(3, rv.active.size());
        float cur_y = base_y;
        for (size_t i = 0; i < bars; ++i) {
            const auto* o = rv.active[i];
            float bt = o->is_heavy ? kHeavyDivBuildTime : kLightDivBuildTime;
            Color4 bc = o->is_heavy ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0x38BDF8);
            ui.draw_progress_bar({px - 16.0f, cur_y, 32.0f, 3.8f}, clamp_val(o->progress_timer / bt, 0.0f, 1.0f), bc);
            cur_y += 5.0f;
        }
        if (rv.queued_count > 0) {
            char qb[36];
            if (input.recruit_overlay_mode != 0 && rv.first_queue_pos > 0) {
                if (rv.queued_count == 1) std::snprintf(qb, sizeof(qb), "#%d", rv.first_queue_pos);
                else std::snprintf(qb, sizeof(qb), "#%d (+%d)", rv.first_queue_pos, rv.queued_count - 1);
            } else {
                std::snprintf(qb, sizeof(qb), tr("Q:%d", "Оч:%d"), rv.queued_count);
            }
            float qw = std::max(24.0f, font.measure_text(qb, 8, true).x + 8.0f);
            Rect qr{px - qw * 0.5f, cur_y + 1.0f, qw, 12.0f};
            ui.draw_solid_rect(qr, 5.0f, Color4::from_hex(0x334155, 0.84f), Color4{1.0f, 1.0f, 1.0f, 0.72f});
            font.draw_text_centered(qb, px, cur_y + 7.0f, 8, Color4::from_hex(0xE2E8F0), true);
        }
    };
    if (!input.in_editor && input.recruit_overlay_mode != 0 && zoom > 0.34f) {
        bool is_heavy = (input.recruit_overlay_mode == 2);
        for (const auto& t : state.tiles) {
            if (t.biome == Biome::Water || t.owner != input.player_nation) continue;
            int bcnt = count_recruit_buildings_in_range(state, t.id, input.player_nation, is_heavy);
            if (bcnt <= 0) continue;
            float alt = (t.biome == Biome::Highlands) ? 0.65f : 0.35f;
            Vec2 px;
            if (!cam.project_to_screen(t.center, alt, view_w, view_h, px)) continue;
            bool ready = (t.recruit_pool >= kTileRecruitBatchDrain - 0.001f && t.stabilization_timer <= 0.0f);
            char rbuf[32];
            if (bcnt > 1 && zoom > 0.56f) {
                std::snprintf(rbuf, sizeof(rbuf), "%.0f x%.2f", std::floor(t.recruit_pool), recruit_speed_mult(bcnt));
            } else if (!ready) {
                std::snprintf(rbuf, sizeof(rbuf), "%.0f/16", std::floor(t.recruit_pool));
            } else {
                std::snprintf(rbuf, sizeof(rbuf), "%.0f", std::floor(t.recruit_pool));
            }
            float rw = std::max(26.0f, font.measure_text(rbuf, 9, true).x + 10.0f);
            Rect rp{px.x - rw * 0.5f, px.y - 7.5f, rw, 15.0f};
            Color4 bg = ready ? (is_heavy ? Color4::from_hex(0x78350F, 0.88f) : Color4::from_hex(0x0369A1, 0.88f))
                              : Color4::from_hex(0x1E293B, 0.72f);
            Color4 bd = ready ? Color4{1.0f, 1.0f, 1.0f, 0.92f} : Color4::from_hex(0x64748B, 0.75f);
            ui.draw_solid_rect(rp, 6.0f, bg, bd);
            font.draw_text_centered(rbuf, px.x, px.y, 9, ready ? Color4{1, 1, 1, 1} : Color4::from_hex(0xCBD5E1), true);
            draw_tile_rec_progress(t.id, px.x, px.y + 10.0f);
        }
    } else if (!input.in_editor && zoom > 0.44f) {
        for (const auto& [tid, rv] : rec_vis) {
            if (tid < 0 || tid >= static_cast<TileId>(state.tiles.size())) continue;
            const auto& t = state.tiles[static_cast<size_t>(tid)];
            if (t.biome == Biome::Water || t.owner != input.player_nation) continue;
            float alt = (t.biome == Biome::Highlands) ? 0.65f : 0.35f;
            Vec2 px;
            if (!cam.project_to_screen(t.center, alt, view_w, view_h, px)) continue;
            draw_tile_rec_progress(tid, px.x, px.y + 12.0f);
        }
    }

    // 2. Capture progress bars + percentages & stabilization countdown pills
    for (const auto& t : state.tiles) {
        if (t.capture_progress <= 0.02f && t.stabilization_timer <= 0.1f) continue;
        Vec2 px;
        if (!cam.project_to_screen(t.center, 0.65f, view_w, view_h, px)) continue;
        if (t.capture_progress > 0.02f && (zoom > 0.28f || t.id == input.hovered_tile)) {
            Color4 cc = Color4::from_hex(0x1E293B);
            if (const auto* nat = state.find_nation(t.capturing_nation)) cc = nat->color;
            ui.draw_progress_bar({px.x - 20, px.y - 26, 40, 6}, t.capture_progress, cc, {1, 1, 1, 0.80f});
            if (zoom > 0.45f || t.id == input.hovered_tile) {
                char pbuf[16];
                std::snprintf(pbuf, sizeof(pbuf), "%d%%", static_cast<int>(std::round(t.capture_progress * 100.0f)));
                ui.draw_solid_rect({px.x - 16, px.y - 42, 32, 14}, 5.0f, {0.10f, 0.15f, 0.23f, 0.78f});
                font.draw_text_centered(pbuf, px.x, px.y - 35, 9, {1, 1, 1, 0.96f}, true);
            }
        } else if (t.stabilization_timer > 0.1f && zoom > 0.50f) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "КД %dс", static_cast<int>(std::ceil(t.stabilization_timer)));
            ui.draw_solid_rect({px.x - 18, px.y - 26, 36, 14}, 5.0f, {0.12f, 0.16f, 0.24f, 0.75f});
            font.draw_text_centered(buf, px.x, px.y - 19, 9, {1, 1, 1, 0.95f}, true);
        }
    }

    // 2b. Planned waypoint node rings with step indices for selected divisions
    for (const auto& d : state.divisions) {
        if (d.embarked || sel_set.count(d.id) == 0 || d.waypoints.empty()) continue;
        for (size_t wi = 0; wi < d.waypoints.size(); ++wi) {
            TileId wt = d.waypoints[wi];
            if (wt < 0 || wt >= static_cast<TileId>(state.tiles.size())) continue;
            Vec2 px;
            if (!cam.project_to_screen(state.tiles[wt].center, 0.78f, view_w, view_h, px)) continue;
            Color4 nc = (wi == 0 && d.waiting_capture) ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0x0284C7);
            ui.draw_circle(px, 8.5f, nc, {1.0f, 1.0f, 1.0f, 0.95f});
            char num[24];
            std::snprintf(num, sizeof(num), "%zu", wi + 1);
            font.draw_text_centered(num, px.x, px.y, 9, {1, 1, 1, 1}, true);
        }
    }

    // 3. Divisions grouped by (tile, moving_next_tile) so marching stacks glide smoothly together
    auto div_world_pos_alt = [&](const Division& d) -> std::pair<Vec3, float> {
        const auto& t0 = state.tiles[static_cast<size_t>(d.tile)];
        float a0 = (t0.biome == Biome::Highlands) ? 0.62f : 0.35f;
        if (d.next_tile >= 0 && d.next_tile < static_cast<TileId>(state.tiles.size())) {
            const auto& t1 = state.tiles[static_cast<size_t>(d.next_tile)];
            float a1 = (t1.biome == Biome::Highlands) ? 0.62f : 0.35f;
            float mp = clamp_val(d.move_progress, 0.0f, 1.0f);
            return {slerp_unit(t0.center, t1.center, mp), a0 + (a1 - a0) * mp};
        }
        return {t0.center, a0};
    };

    std::unordered_map<uint64_t, float> hex_eff_by_owner;
    std::unordered_map<uint64_t, std::vector<const Division*>> divs_by_group;
    for (const auto& d : state.divisions) {
        int dl = d.displayed_light();
        int dh = d.displayed_heavy();
        if (d.embarked || (dl + dh) <= 0 || d.tile < 0 ||
            d.tile >= static_cast<TileId>(state.tiles.size())) continue;
        bool moving = (d.next_tile >= 0 && d.next_tile < static_cast<TileId>(state.tiles.size()) &&
                       d.move_progress >= 0.005f);
        uint32_t next_part = moving ? static_cast<uint32_t>(d.next_tile) : 0xFFFFFFFFu;
        uint64_t gkey = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 32) |
                        static_cast<uint64_t>(next_part);
        divs_by_group[gkey].push_back(&d);
        uint64_t hkey = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                        static_cast<uint64_t>(d.owner);
        hex_eff_by_owner[hkey] += d.effective_size();
    }

    for (auto& [gkey, dlist] : divs_by_group) {
        (void)gkey;
        TileId tid = dlist.front()->tile;
        std::sort(dlist.begin(), dlist.end(), [&](const Division* a, const Division* b) {
            bool af = (a->owner == input.player_nation);
            bool bf = (b->owner == input.player_nation);
            if (af != bf) return af;
            return a->id < b->id;
        });

        const bool clustered = (dlist.size() > 3);
        const size_t show_indiv = clustered ? 3 : dlist.size();

        for (size_t i = 0; i < show_indiv; ++i) {
            const Division& d = *dlist[i];
            int dl = d.displayed_light();
            int dh = d.displayed_heavy();
            auto [pos, alt] = div_world_pos_alt(d);
            Vec2 px;
            if (!cam.project_to_screen(pos, alt, view_w, view_h, px)) continue;
            px.y -= static_cast<float>(i) * 18.5f + 4.0f;

            Color4 n_col = Color4::from_hex(0x475569);
            if (const auto* nat = state.find_nation(d.owner)) n_col = nat->color;

            bool is_sel = sel_set.count(d.id) > 0;
            uint64_t hkey = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                            static_cast<uint64_t>(d.owner);
            bool overstack = (hex_eff_by_owner[hkey] > kSoftStackCap);

            char label[32];
            if (dl > 0 && dh > 0) std::snprintf(label, sizeof(label), "%dL/%dH", dl, dh);
            else if (dh > 0) std::snprintf(label, sizeof(label), "H%d", dh);
            else std::snprintf(label, sizeof(label), "%d", dl);

            float w = std::max(30.0f, font.measure_text(label, 10, true).x + 12.0f);
            Rect pill{px.x - w * 0.5f, px.y - 8.5f, w, 17.0f};
            Color4 border = is_sel ? Color4::from_hex(0xFACC15, 1.0f)
                          : (d.in_combat ? Color4::from_hex(0xEF4444, 1.0f)
                          : (overstack ? Color4::from_hex(0xF97316, 1.0f) : Color4{1, 1, 1, 0.90f}));
            ui.draw_solid_rect(pill, 8.5f, n_col.darken(is_sel ? 0.88f : 0.78f), border);
            font.draw_text_centered(label, px.x, px.y, 10, {1, 1, 1, 1}, true);

            if (d.is_encircled) {
                ui.draw_circle({pill.x + pill.w - 1.5f, pill.y + 1.5f}, 3.8f, Color4::from_hex(0xEF4444), {1, 1, 1, 1});
            }
            last_div_hits_.push_back({d.id, d.tile, pill, d.owner == input.player_nation});
        }

        if (clustered) {
            int sum_l = 0, sum_h = 0;
            bool any_hidden_sel = false;
            bool any_combat = false;
            bool any_over = false;
            Vec3 avg_pos{0, 0, 0};
            float avg_alt = 0.0f;
            int cnt_avg = 0;
            Color4 nat_dot = Color4::from_hex(0x38BDF8);
            std::vector<DivisionId> friendly_ids;
            std::vector<DivisionId> hidden_friendly_ids;
            for (size_t i = 0; i < dlist.size(); ++i) {
                const Division& d = *dlist[i];
                sum_l += d.displayed_light();
                sum_h += d.displayed_heavy();
                if (d.owner == input.player_nation) {
                    friendly_ids.push_back(d.id);
                    if (i >= 3) hidden_friendly_ids.push_back(d.id);
                }
                if (i >= 3) {
                    if (sel_set.count(d.id) > 0) any_hidden_sel = true;
                    auto [dp, da] = div_world_pos_alt(d);
                    avg_pos = avg_pos + dp;
                    avg_alt += da;
                    ++cnt_avg;
                }
                if (d.in_combat) any_combat = true;
                uint64_t hkey = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                                static_cast<uint64_t>(d.owner);
                if (hex_eff_by_owner[hkey] > kSoftStackCap) any_over = true;
            }
            if (const auto* nat = state.find_nation(dlist.front()->owner)) {
                nat_dot = nat->color;
            }
            if (cnt_avg > 0 && avg_pos.len() > 1e-4f) {
                avg_pos = avg_pos.normalized();
                avg_alt /= static_cast<float>(cnt_avg);
            } else {
                auto [dp, da] = div_world_pos_alt(*dlist.front());
                avg_pos = dp;
                avg_alt = da;
            }
            Vec2 px;
            if (cam.project_to_screen(avg_pos, avg_alt, view_w, view_h, px)) {
                px.y -= 3.0f * 18.5f + 4.0f;
                char clbl[48];
                if (sum_l > 0 && sum_h > 0) {
                    std::snprintf(clbl, sizeof(clbl), "%zu× %dL/%dH", dlist.size(), sum_l, sum_h);
                } else if (sum_h > 0) {
                    std::snprintf(clbl, sizeof(clbl), "%zu× %dH", dlist.size(), sum_h);
                } else {
                    std::snprintf(clbl, sizeof(clbl), "%zu× %dL", dlist.size(), sum_l);
                }
                float tw = font.measure_text(clbl, 9, true).x;
                float w = std::max(58.0f, tw + 28.0f);
                Rect cpill{px.x - w * 0.5f, px.y - 8.5f, w, 17.0f};
                Color4 bd = any_hidden_sel ? Color4::from_hex(0xFACC15, 1.0f)
                          : (any_combat ? Color4::from_hex(0xEF4444, 1.0f)
                          : (any_over ? Color4::from_hex(0xF97316, 1.0f) : Color4{1, 1, 1, 0.92f}));
                ui.draw_solid_rect(cpill, 8.5f, Color4::from_hex(0x1E293B, 0.88f), bd);
                ui.draw_circle({cpill.x + 8.0f, cpill.y + 8.5f}, 3.2f, nat_dot, {1, 1, 1, 0.85f});
                font.draw_text(clbl, cpill.x + 14.0f, cpill.y + 3.5f, 9, {1, 1, 1, 0.98f}, true);
                // Minimal 2-stroke vector chevron pointing down on the right side
                float chx = cpill.x + cpill.w - 9.0f;
                float chy = cpill.y + 8.5f;
                ui.draw_capsule_aa({chx - 2.6f, chy - 1.4f}, {chx, chy + 1.5f}, 1.3f, {1, 1, 1, 0.90f});
                ui.draw_capsule_aa({chx, chy + 1.5f}, {chx + 2.6f, chy - 1.4f}, 1.3f, {1, 1, 1, 0.90f});
                ClusterBadgeHit cbh;
                cbh.tile = tid;
                cbh.rect = cpill;
                cbh.total_divs = static_cast<int>(dlist.size());
                cbh.hidden_divs = static_cast<int>(dlist.size() - 3);
                cbh.friendly_div_ids = std::move(friendly_ids);
                cbh.hidden_friendly_ids = std::move(hidden_friendly_ids);
                last_cluster_hits_.push_back(std::move(cbh));
            }
        }
    }

    // 4. Naval units (strictly on Water, spread in formation, crisp monochrome white vector icons!)
    for (const auto& s : state.naval_units) {
        if (s.hp <= 0.0f || s.current_tile < 0) continue;
        Vec3 pos = compute_ship_sphere_pos(state, s);
        Vec2 px;
        if (!cam.project_to_screen(pos, 0.25f, view_w, view_h, px)) continue;
        Color4 n_col = Color4::from_hex(0x0284C7);
        if (const auto* nat = state.find_nation(s.owner)) n_col = nat->color;
        bool sel = (sel_ship_set.count(s.id) > 0);
        float bw = zoom > 0.50f ? 28.0f : 22.0f;
        float bh = zoom > 0.50f ? 22.0f : 18.0f;
        Rect sr{px.x - bw * 0.5f, px.y - bh * 0.5f, bw, bh};
        ui.draw_solid_rect(sr, 7.0f, n_col.darken(sel ? 0.80f : 0.68f),
                           sel ? Color4::from_hex(0xFACC15) : Color4{1, 1, 1, 0.92f});
        last_ship_hits_.push_back({s.id, s.current_tile, sr, s.owner == input.player_nation});
        draw_naval_unit_icon(ui, s.type, {sr.x + 3.0f, sr.y + 2.0f, sr.w - 6.0f, sr.h - 4.0f}, kIconMonoLight);
        if (s.type == NavalUnitType::TransportShip && s.embarked_div_id != 0) {
            ui.draw_circle({sr.x + sr.w - 2.0f, sr.y + 2.0f}, 6.0f, Color4::from_hex(0xF59E0B), {1.0f, 1.0f, 1.0f, 0.95f});
            int cnt = 1;
            if (const auto* ed = state.find_division(s.embarked_div_id)) {
                cnt = std::max(1, ed->displayed_total());
            }
            char cb[12];
            std::snprintf(cb, sizeof(cb), "%d", std::min(99, cnt));
            font.draw_text_centered(cb, sr.x + sr.w - 2.0f, sr.y + 2.0f, 7, {1.0f, 1.0f, 1.0f, 1.0f}, true);
        }
        if (s.type == NavalUnitType::CargoShip && (s.cargo_metal + s.cargo_energy) > 0.5f) {
            ui.draw_circle({sr.x + sr.w - 2.0f, sr.y + 2.0f}, 4.8f, Color4::from_hex(0x10B981), {1.0f, 1.0f, 1.0f, 0.95f});
        }
        if (sel && s.disembark_target_tile >= 0 && s.disembark_target_tile < static_cast<TileId>(state.tiles.size())) {
            Vec2 lpx;
            if (cam.project_to_screen(state.tiles[s.disembark_target_tile].center, 0.5f, view_w, view_h, lpx)) {
                ui.draw_arc_aa(lpx, 11.0f, 2.5f, 0.0f, kTwoPi, Color4::from_hex(0xF59E0B, 0.95f));
            }
        }
        if (sel && s.supply_drop_tile >= 0 && s.supply_drop_tile < static_cast<TileId>(state.tiles.size())) {
            Vec2 lpx;
            if (cam.project_to_screen(state.tiles[s.supply_drop_tile].center, 0.5f, view_w, view_h, lpx)) {
                ui.draw_arc_aa(lpx, 11.0f, 2.5f, 0.0f, kTwoPi, Color4::from_hex(0x10B981, 0.95f));
            }
        }
    }

    // 5. Flying aircraft (crisp monochrome white vector icons!)
    for (const auto& a : state.air_units) {
        if (a.state == AirState::Destroyed || a.state == AirState::Idle) continue;
        Vec2 px;
        if (!cam.project_to_screen(a.pos_sphere, 3.0f, view_w, view_h, px)) continue;
        Color4 n_col = Color4::from_hex(0x334155);
        if (const auto* nat = state.find_nation(a.owner)) n_col = nat->color.darken(0.75f);
        float r = zoom > 0.50f ? 11.0f : 9.0f;
        ui.draw_circle(px, r, n_col, {1, 1, 1, 0.95f});
        draw_air_unit_icon(ui, a.type, {px.x - r * 0.72f, px.y - r * 0.72f, r * 1.44f, r * 1.44f}, kIconMonoLight);
    }

    // 6. Active nuclear missiles (monochrome white rocket silhouette)
    for (const auto& m : state.missiles) {
        if (m.launch_tile < 0 || m.launch_tile >= static_cast<TileId>(state.tiles.size()) ||
            m.target_tile < 0 || m.target_tile >= static_cast<TileId>(state.tiles.size())) continue;
        Vec3 p = slerp_unit(state.tiles[m.launch_tile].center, state.tiles[m.target_tile].center, m.progress);
        float h = 0.9f + 7.5f * std::sin(m.progress * kPi);
        Vec2 px;
        if (!cam.project_to_screen(p, h, view_w, view_h, px)) continue;
        ui.draw_circle(px, 10.0f, Color4::from_hex(0xDC2626), Color4::from_hex(0xFEF08A));
        draw_building_icon(ui, BuildingType::MissileSilo, {px.x - 7.0f, px.y - 7.0f, 14.0f, 14.0f}, kIconMonoLight);
    }

    // 7. Shockwaves & VFX flashes
    for (const auto& ev : state.vfx_events) {
        float t = clamp_val(ev.age / std::max(0.01f, ev.duration), 0.0f, 1.0f);
        if (ev.type == VfxType::NukeExplosion) {
            Vec2 px;
            if (cam.project_to_screen(ev.to_pos, 0.8f, view_w, view_h, px)) {
                ui.draw_circle(px, 14.0f + t * 88.0f, Color4::from_hex(0xFB923C, (1.0f - t) * 0.55f),
                               Color4::from_hex(0xFEF08A, (1.0f - t) * 0.95f));
                ui.draw_circle(px, 8.0f + t * 32.0f, Color4::from_hex(0xFFFFFF, (1.0f - t) * 0.85f));
            }
        } else if (ev.type == VfxType::AirStrike || ev.type == VfxType::InterceptFlash) {
            Vec2 px;
            if (cam.project_to_screen(ev.to_pos, ev.type == VfxType::InterceptFlash ? 2.4f : 0.7f, view_w, view_h, px)) {
                ui.draw_circle(px, 6.0f + t * 24.0f, ev.color.with_alpha((1.0f - t) * 0.7f));
            }
        } else if (ev.type == VfxType::SupplyDrop) {
            Vec2 px;
            if (cam.project_to_screen(ev.to_pos, 0.75f, view_w, view_h, px)) {
                ui.draw_arc_aa(px, 8.0f + t * 34.0f, 3.0f, 0.0f, kTwoPi,
                               Color4::from_hex(0x10B981, (1.0f - t) * 0.92f));
                ui.draw_circle(px, 5.0f + t * 12.0f,
                               Color4::from_hex(0x34D399, (1.0f - t) * 0.45f));
            }
        } else if (ev.type == VfxType::MineExplosion) {
            Vec2 px;
            if (cam.project_to_screen(ev.to_pos, 0.45f, view_w, view_h, px)) {
                ui.draw_arc_aa(px, 10.0f + t * 44.0f, 3.5f, 0.0f, kTwoPi,
                               Color4::from_hex(0xE0F2FE, (1.0f - t) * 0.95f));
                ui.draw_circle(px, 8.0f + t * 24.0f,
                               Color4::from_hex(0xF97316, (1.0f - t) * 0.65f),
                               Color4::from_hex(0xFEF08A, (1.0f - t) * 0.90f));
            }
        }
    }

    // 7b. Mod-defined custom & orbital units on the active planet
    for (const auto& u : state.custom_units) {
        if (u.hp <= 0.0f || u.planet_id != state.active_planet_id) continue;
        const auto* def = state.find_unit_type(u.type_id);
        float alt = def ? def->altitude : 5.5f;
        Vec2 px;
        if (!cam.project_to_screen(u.pos_sphere, alt, view_w, view_h, px)) continue;
        Color4 col = def ? def->color : Color4::from_hex(0x0EA5E9);
        if (const auto* nat = state.find_nation(u.owner)) col = nat->color.mix(col, 0.35f);
        float r = (zoom > 0.45f) ? 13.0f : 10.0f;
        ui.draw_circle(px, r, col.darken(0.72f), {1.0f, 1.0f, 1.0f, 0.95f});
        draw_custom_unit_icon(ui, def ? def->shape : "ship",
                              {px.x - r * 0.72f, px.y - r * 0.72f, r * 1.44f, r * 1.44f}, kIconMonoLight);
        float hp_frac = clamp_val(u.hp / std::max(1.0f, u.max_hp), 0.0f, 1.0f);
        if (hp_frac < 0.99f) {
            ui.draw_progress_bar({px.x - 12.0f, px.y + r + 2.0f, 24.0f, 4.0f}, hp_frac,
                                 Color4::from_hex(0x22C55E), {0.1f, 0.1f, 0.1f, 0.7f});
        }
    }
    for (const auto& cv : state.custom_vfx) {
        if (!cv.ring) continue;
        float t = clamp_val(cv.age / std::max(0.01f, cv.duration), 0.0f, 1.0f);
        Vec2 px;
        if (cam.project_to_screen(cv.to_pos, 0.8f, view_w, view_h, px)) {
            float rad = 10.0f + t * (cv.radius * 700.0f);
            ui.draw_arc_aa(px, rad, 3.0f, 0.0f, kTwoPi, cv.color.with_alpha((1.0f - t) * 0.92f));
            ui.draw_circle(px, rad * 0.35f, cv.color.with_alpha((1.0f - t) * 0.35f));
        }
    }

    // 7c. Mod tile overlay labels
    for (const auto& [tid, ov] : state.mod_tile_overlays) {
        if (ov.label.empty() || tid < 0 || tid >= static_cast<TileId>(state.tiles.size())) continue;
        const auto& t = state.tiles[static_cast<size_t>(tid)];
        float alt = (t.biome == Biome::Highlands) ? 0.65f : 0.35f;
        Vec2 px;
        if (!cam.project_to_screen(t.center, alt, view_w, view_h, px)) continue;
        Vec2 sz = font.measure_text(ov.label, 9, true);
        Rect lr{px.x - sz.x * 0.5f - 6.0f, px.y + 10.0f, sz.x + 12.0f, 15.0f};
        ui.draw_solid_rect(lr, 6.0f, Color4{0.10f, 0.14f, 0.20f, 0.80f}, {1, 1, 1, 0.72f});
        font.draw_text_centered(ov.label, px.x, lr.y + 7.5f, 9, {1, 1, 1, 0.96f}, true);
    }

    // 8. LMB drag marquee selection box
    if (input.is_box_selecting) {
        float x0 = std::min(input.box_start_px.x, input.box_end_px.x);
        float y0 = std::min(input.box_start_px.y, input.box_end_px.y);
        float bw = std::abs(input.box_end_px.x - input.box_start_px.x);
        float bh = std::abs(input.box_end_px.y - input.box_start_px.y);
        if (bw > 2.0f && bh > 2.0f) {
            ui.draw_solid_rect({x0, y0, bw, bh}, 4.0f,
                               input.box_select_color.with_alpha(0.18f),
                               input.box_select_color.with_alpha(0.92f));
        }
    }
}

} // namespace ch
