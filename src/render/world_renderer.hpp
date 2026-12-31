#pragma once

#include "mods/mod_manager.hpp"
#include "render/camera.hpp"
#include "render/font.hpp"
#include "render/gl_utils.hpp"
#include "render/texture_store.hpp"
#include "render/ui_glass.hpp"
#include "simulation/game_state.hpp"
#include <array>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ch {

struct WorldRenderInput {
    TileId hovered_tile = kInvalidTile;
    TileId selected_tile = kInvalidTile;
    NationId player_nation = 1;
    std::vector<DivisionId> selected_divisions;
    std::vector<NavalUnitId> selected_ships;
    bool is_spectator = false;
    std::vector<TileId> frontline_preview;
    bool is_frontline_dragging = false;
    std::vector<TileId> waypoint_preview;
    bool is_waypoint_dragging = false;
    bool is_box_selecting = false;
    Vec2 box_start_px{0, 0};
    Vec2 box_end_px{0, 0};
    bool is_targeting = false;
    Color4 targeting_color{0.94f, 0.27f, 0.27f, 1.0f};
    std::vector<TileId> territory_highlight_tiles;
    Color4 territory_highlight_color{0.06f, 0.72f, 0.50f, 1.0f};
    Color4 box_select_color{0.05f, 0.65f, 0.91f, 1.0f};
    bool in_lobby = false;
    bool in_editor = false;
    bool show_miniatures = true;
    uint8_t recruit_overlay_mode = 0; // 0 = off, 1 = light, 2 = heavy
    std::vector<TileId> nuke_preview_tiles;
    Color4 nuke_preview_color{0.98f, 0.45f, 0.09f, 1.0f};
    std::vector<TileId> editor_brush_preview;
    const TextureStore* textures = nullptr;
    const mods::ModUiTheme* theme = nullptr;
    const mods::ModTexturePack* tex_pack = nullptr;
    const mods::ModManager* mod_mgr = nullptr;
    bool allow_mod_shaders = true;
};

struct DivBadgeHit {
    DivisionId div_id = 0;
    TileId tile = kInvalidTile;
    Rect rect;
    bool friendly = false;
};

struct ShipBadgeHit {
    NavalUnitId ship_id = 0;
    TileId tile = kInvalidTile;
    Rect rect;
    bool friendly = false;
};

struct ClusterBadgeHit {
    TileId tile = kInvalidTile;
    Rect rect;
    int total_divs = 0;
    int hidden_divs = 0;
    std::vector<DivisionId> friendly_div_ids;    // all friendly divisions in this group (visible + collapsed)
    std::vector<DivisionId> hidden_friendly_ids; // friendly divisions collapsed into the pill (index >= 3)
};

class WorldRenderer {
public:
    WorldRenderer() = default;
    ~WorldRenderer();

    bool init();
    void shutdown();

    void sync_mod_shaders(const std::vector<mods::ModShaderEntry>& shaders, std::vector<std::string>& out_errors);
    void clear_mod_shaders();

    void rebuild_static_mesh(const GameState& state);

    // Renders sky + 3D/2D Goldberg world + borders + paths into scene_fbo,
    // blurs scene_fbo into blur_b_ for Liquid Glass HUD, then blits scene_fbo to default framebuffer.
    void render_world_and_blur(const GameState& state, const Camera& cam,
                               int fb_w, int fb_h, float time_s,
                               const WorldRenderInput& input);

    // Renders crisp screen-space vector badges for divisions, buildings, planes, ships, missiles, VFX.
    void render_world_markers(const GameState& state, const Camera& cam,
                              UiGlassRenderer& ui, FontRenderer& font,
                              float view_w, float view_h,
                              const WorldRenderInput& input);

    GLuint blurred_scene_tex() const { return blur_b_.color_tex; }
    const std::vector<DivBadgeHit>& last_div_hits() const { return last_div_hits_; }
    const std::vector<ShipBadgeHit>& last_ship_hits() const { return last_ship_hits_; }
    const std::vector<ClusterBadgeHit>& last_cluster_hits() const { return last_cluster_hits_; }

private:
    std::vector<DivBadgeHit> last_div_hits_;
    std::vector<ShipBadgeHit> last_ship_hits_;
    std::vector<ClusterBadgeHit> last_cluster_hits_;
    struct StaticVert {
        float sx, sy, sz;
        float cx, cy, cz;
        float alt;
        float edge_dist;
        float u, v;
        float tu, tv;
    };
    struct DynVert {
        float br, bg, bb, ba;
        float cr, cg, cb, ca;
        float cap_prog, stab_frac, scorch, highlight;
    };
    struct NationBatch {
        std::string tex_id;
        int offset = 0;
        int count = 0;
    };
    struct NationVertTileRef {
        TileId tile_id = kInvalidTile;
        int vert_count = 0;
    };
    struct LineVert {
        float sx, sy, sz;
        float alt;
        float r, g, b, a;
        float dash_u;
    };
    struct BldgVert {
        float sx, sy, sz;
        float cx, cy, cz;
        float alt;
        float nx, ny, nz;
        float r, g, b, a;
    };

    gl::ShaderProgram sky_prog_;
    gl::ShaderProgram tile_prog_;
    gl::ShaderProgram bldg_prog_;
    gl::ShaderProgram overlay_prog_;
    gl::ShaderProgram blur_prog_;

    GLuint empty_vao_ = 0;
    GLuint tile_vao_ = 0;
    GLuint tile_static_vbo_ = 0;
    GLuint tile_dyn_vbo_ = 0;
    GLuint biome_ebo_ = 0;
    std::array<int, 3> biome_ebo_offsets_{0, 0, 0};
    std::array<int, 3> biome_ebo_counts_{0, 0, 0};
    int tile_vert_count_ = 0;
    std::vector<int> tile_vert_offsets_;
    std::vector<int> tile_vert_counts_;
    size_t built_tile_count_ = 0;

    GLuint nation_tex_vao_ = 0;
    GLuint nation_tex_static_vbo_ = 0;
    GLuint nation_tex_dyn_vbo_ = 0;
    int nation_tex_vert_count_ = 0;
    uint64_t nation_tex_mesh_hash_ = 0;
    uint32_t nation_tex_built_rev_ = 0;
    std::vector<NationBatch> nation_tex_batches_;
    std::vector<NationVertTileRef> nation_tex_refs_;
    std::vector<DynVert> last_tile_dverts_;

    GLuint bldg_vao_ = 0;
    GLuint bldg_vbo_ = 0;

    GLuint line_vao_ = 0;
    GLuint line_vbo_ = 0;

    gl::Framebuffer scene_fbo_;
    gl::Framebuffer blur_a_;
    gl::Framebuffer blur_b_;
    std::unordered_map<std::string, gl::ShaderProgram> mod_post_shaders_;

    void update_tile_attributes(const GameState& state, const WorldRenderInput& input);
    void rebuild_nation_tex_mesh(const GameState& state, const TextureStore* textures);
    void draw_nation_tex_overlays(const GameState& state, const TextureStore* textures);
    void draw_building_miniatures(const GameState& state, const Camera& cam, const Mat4& vp);
    void draw_mod_world_draws(const GameState& state, const Camera& cam, const Mat4& vp, float time_s,
                              const mods::ModManager& mod_mgr);
    void draw_overlay_lines(const std::vector<LineVert>& verts, GLenum mode, float line_width,
                            const Camera& cam, const Mat4& vp, float time_s, float dash_mode);
    void draw_borders(const GameState& state, const Camera& cam, const Mat4& vp, float time_s);
    void draw_paths_and_arcs(const GameState& state, const Camera& cam, const Mat4& vp, float time_s,
                             const WorldRenderInput& input);
    void blit_scene_to_screen(int fb_w, int fb_h, float time_s, const WorldRenderInput& input);
};

} // namespace ch
