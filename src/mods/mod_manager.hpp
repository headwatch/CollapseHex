#pragma once

#include "core/math.hpp"
#include "core/types.hpp"
#include "mods/json_lite.hpp"
#include "mods/mod_mesh.hpp"
#include "mods/mod_shader_validator.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct lua_State;

namespace ch {
struct GameCommand;
struct GameState;
struct InterplanetaryTransit;
struct ModUnitTypeDef;
struct WorldGenConfig;
}

namespace ch::mods {

constexpr int kMaxCustomBuildings = 6;
constexpr int kMaxDynamicBuildings = 64;
constexpr size_t kMaxModFiles = 256;
constexpr size_t kMaxModSingleFileBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxModTotalBytes = 64u * 1024u * 1024u;
constexpr size_t kLuaMemoryCapBytes = 24u * 1024u * 1024u;
constexpr int kLuaMaxInstructionsPerHook = 1000000;
constexpr size_t kMaxCanvasCmdsPerFrame = 2048;
constexpr size_t kMaxWorldDrawCmdsPerFrame = 1024;

enum class ModKind : uint8_t {
    Addon = 0,
    TotalConversion = 1
};

enum class CommandHookResult : uint8_t {
    PassThrough = 0,
    Vetoed = 1,
    Handled = 2
};

enum ModCaps : uint32_t {
    ModCap_None            = 0u,
    ModCap_Buildings       = 1u << 0,
    ModCap_Effects         = 1u << 1,
    ModCap_Audio           = 1u << 2,
    ModCap_UI              = 1u << 3,
    ModCap_Planets         = 1u << 4,
    ModCap_Network         = 1u << 5,
    ModCap_LuaScript       = 1u << 6,
    ModCap_Units           = 1u << 7,
    ModCap_Console         = 1u << 8,
    ModCap_Textures        = 1u << 9,
    ModCap_TotalConversion = 1u << 10,
    ModCap_SimOverride     = 1u << 11,
    ModCap_CustomHUD       = 1u << 12,
    ModCap_WorldGen        = 1u << 13,
    ModCap_Meshes          = 1u << 14,
    ModCap_Shaders         = 1u << 15,
};

inline std::string mod_caps_badges(uint32_t caps) {
    std::string out;
    auto add = [&](uint32_t bit, const char* tag) {
        if ((caps & bit) != 0) {
            if (!out.empty()) out.push_back(' ');
            out += tag;
        }
    };
    add(ModCap_TotalConversion, "[TotalConv]");
    add(ModCap_SimOverride,     "[SimOverride]");
    add(ModCap_WorldGen,        "[WorldGen]");
    add(ModCap_CustomHUD,       "[CustomHUD]");
    add(ModCap_Shaders,         "[Shaders]");
    add(ModCap_Meshes,          "[3D]");
    add(ModCap_Buildings,       "[Buildings]");
    add(ModCap_Units,           "[Units]");
    add(ModCap_Textures,        "[Textures]");
    add(ModCap_Effects,         "[Effects]");
    add(ModCap_Audio,           "[Audio]");
    add(ModCap_UI,              "[UI]");
    add(ModCap_Planets,         "[Planets]");
    add(ModCap_Network,         "[Net]");
    add(ModCap_Console,         "[Console]");
    add(ModCap_LuaScript,       "[Lua]");
    if (out.empty()) out = "[Data]";
    return out;
}

struct ModDependency {
    std::string id;
    std::string min_version;
};

struct ModDescriptor {
    std::string id;
    std::string name;
    std::string version = "1.0.0";
    std::string author = "Unknown";
    std::string description;
    std::string sha256;
    uint32_t total_bytes = 0;
    uint32_t caps = ModCap_None;
    ModKind kind = ModKind::Addon;
    std::string dir_path;
    std::vector<ModDependency> dependencies;
};

struct ModBuildingEntry {
    std::string id;             // e.g. "mine" (vanilla override) or custom ID
    std::string override_name;  // optional vanilla type name
    std::string name;
    std::string short_code = "MD";
    std::string desc;
    float metal_cost = 90.0f;
    float build_time = 6.0f;
    float energy_upkeep = 2.0f;
    float energy_prod = 0.0f;
    float raw_output = 0.0f;
    float factory_cap = 0.0f;
    float wall_defense = 0.0f;
    bool requires_coastal = false;
    bool water_only = false;
    Color4 miniature_color{0.35f, 0.48f, 0.62f, 1.0f};
    std::string miniature_shape = "block"; // "block", "tower", "dome", "spire"
    std::string icon_texture;
    std::unordered_map<std::string, float> resource_costs;
    std::unordered_map<std::string, float> resource_rates;
    std::string mod_id;
};

struct ModResourceEntry {
    std::string id;
    std::string name;
    std::string short_code = "RS";
    Color4 color{0.95f, 0.65f, 0.12f, 1.0f};
    float start_amount = 0.0f;
    float max_cap = 0.0f;
    float base_rate = 0.0f;
    bool show_in_hud = true;
};

struct ModMeshEntry {
    std::string id;
    std::string rel_path;
    std::string abs_path;
};

struct ModShaderEntry {
    std::string id;
    std::string rel_path;
    std::string abs_path;
    std::string wrapped_frag_src;
};

struct ModHudVisibility {
    bool top_bar = true;
    bool bottom_dock = true;
    bool lobby = true;
    bool proposals = true;
    bool war_alerts = true;
    bool markers = true;
    bool planet_switcher = true;
};

struct ModCameraState {
    float lon = 0.0f;
    float lat = 0.0f;
    float zoom = 0.14f;
    float target_zoom = 0.14f;
    float morph_t = 0.0f;
    bool disable_vanilla_controls = false;
    bool dirty_pose = false;
    bool dirty_zoom = false;
    bool zoom_immediate = false;
};

enum class ModCanvasCmdKind : uint8_t {
    Rect = 0,
    GlassPanel = 1,
    Circle = 2,
    Line = 3,
    Triangle = 4,
    Arc = 5,
    Text = 6,
    Image = 7,
    ProgressBar = 8,
    BlockRect = 9
};

struct ModCanvasCmd {
    ModCanvasCmdKind kind = ModCanvasCmdKind::Rect;
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    float x2 = 0.0f, y2 = 0.0f, x3 = 0.0f, y3 = 0.0f;
    float radius = 0.0f;
    float stroke = 2.0f;
    float a0 = 0.0f, a1 = 6.2831853f;
    float frac = 0.0f;
    int font_size = 13;
    bool bold = false;
    bool centered = false;
    Color4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Color4 border{1.0f, 1.0f, 1.0f, 0.0f};
    std::string text;
    std::string texture_id;
};

enum class ModWorldDrawKind : uint8_t {
    Mesh = 0,
    Billboard = 1,
    WorldLine = 2
};

struct ModWorldDrawCmd {
    ModWorldDrawKind kind = ModWorldDrawKind::Mesh;
    std::string asset_id; // mesh_id or texture_id
    TileId tile = kInvalidTile;
    TileId tile2 = kInvalidTile;
    float alt = 0.36f;
    float scale = 1.0f;
    float yaw_rad = 0.0f;
    float size_px = 32.0f;
    bool dashed = false;
    Color4 color{1.0f, 1.0f, 1.0f, 1.0f};
};

struct ModPostShaderReq {
    std::string shader_id;
    float params[4]{0.0f, 0.0f, 0.0f, 0.0f};
};

struct ModInputState {
    float mouse_x = 0.0f;
    float mouse_y = 0.0f;
    float view_w = 1280.0f;
    float view_h = 720.0f;
    bool lmb = false;
    bool rmb = false;
    bool mmb = false;
    TileId hovered_tile = kInvalidTile;
    std::unordered_set<std::string> down_keys;
};

struct ModUnitEntry {
    std::string id;
    std::string name;
    std::string short_code = "CU";
    std::string domain = "space"; // "land", "sea", "air", "space"
    float metal_cost = 120.0f;
    float energy_cost = 60.0f;
    float max_hp = 120.0f;
    float speed = 0.45f;
    float attack = 16.0f;
    float attack_range = 0.35f;
    float altitude = 5.5f;
    bool can_travel_planets = false;
    Color4 color{0.15f, 0.39f, 0.92f, 1.0f};
    std::string shape = "ship";
    std::string mod_id;
};

struct ModVfxDef {
    std::string id;
    Color4 color{0.95f, 0.55f, 0.20f, 1.0f};
    float radius = 0.08f;
    float duration = 1.2f;
    bool ring = true;
    bool beam = false;
};

struct ModSoundEntry {
    std::string cue;
    std::string rel_path;
    std::string abs_path;
};

struct ModTextureEntry {
    std::string id;
    std::string rel_path;
    std::string abs_path;
    bool repeat = false;
};

struct ModTexturePack {
    std::unordered_map<std::string, std::string> biomes;    // "water"/"plains"/"highlands" -> texture id
    std::unordered_map<std::string, std::string> buildings; // "mine"/"factory"/etc. -> texture id
    std::string menu_bg;
    std::string menu_logo;
};

struct ModUiTheme {
    bool dark_mode = false;
    bool has_accent = false;
    Color4 accent{0.15f, 0.39f, 0.92f, 1.0f};
    bool has_panel_tint = false;
    Color4 panel_tint{0.96f, 0.98f, 1.0f, 0.88f};
    bool has_panel_border = false;
    Color4 panel_border{1.0f, 1.0f, 1.0f, 0.85f};
    bool has_text_primary = false;
    Color4 text_primary{0.06f, 0.09f, 0.16f, 1.0f};
    bool has_sky = false;
    Color4 sky_top{0.925f, 0.955f, 0.985f, 1.0f};
    Color4 sky_bottom{0.825f, 0.880f, 0.942f, 1.0f};
    Color4 halo_col{0.56f, 0.77f, 0.98f, 1.0f};
    std::string font_regular_abs;
    std::string font_bold_abs;
    std::string menu_title;
    std::string menu_subtitle;
    std::string menu_banner;
    std::string window_title_suffix;
};

struct ModPlanetPreset {
    std::string id;
    std::string name;
    std::string description;
    int freq_n = 8;
    int num_nations = 6;
    float water_fraction = 0.46f;
    float highland_fraction = 0.18f;
    float neutral_fraction = 0.45f;
    EconomyRichness economy_richness = EconomyRichness::Normal;
    uint64_t seed = 20261225ULL;
    bool use_fixed_seed = false;
};

struct ModNetDefaults {
    bool has_default_port = false;
    uint16_t default_port = 27450;
    bool has_allow_midgame_join = false;
    bool allow_midgame_join = true;
    bool has_snapshot_hz = false;
    float snapshot_hz = 10.0f; // clamped [2..20]
};

struct LoadedMod {
    ModDescriptor desc;
    std::string entry_script;
    std::string host_script;
    std::string client_script;
    uint32_t disable_systems_mask = 0;
    std::vector<std::string> hide_vanilla_ui;
    std::vector<ModBuildingEntry> buildings;
    std::vector<ModResourceEntry> resources;
    std::vector<ModUnitEntry> unit_types;
    std::vector<ModVfxDef> effects;
    std::vector<ModSoundEntry> sounds;
    std::vector<ModTextureEntry> textures;
    std::vector<ModMeshEntry> meshes;
    std::vector<ModShaderEntry> shaders;
    ModTexturePack texture_pack;
    std::unordered_map<std::string, std::string> locale_en;
    std::unordered_map<std::string, std::string> locale_ru;
    ModUiTheme ui;
    std::vector<ModPlanetPreset> planets;
    ModNetDefaults net;
    std::vector<std::string> warnings;
};

struct LuaAllocState {
    size_t used_bytes = 0;
    size_t limit_bytes = kLuaMemoryCapBytes;
};

struct ModBundleFile {
    std::string rel_path;
    std::vector<uint8_t> bytes;
};

struct ModBundle {
    ModDescriptor desc;
    std::vector<ModBundleFile> files;
};

struct ModToast {
    std::string text;
    std::string mod_id;
};

enum class ModWidgetKind : uint8_t {
    Label = 0,
    Button = 1,
    Input = 2,
    RowBreak = 3,
    Image = 4,
    Slider = 5,
    Checkbox = 6
};

struct ModUiWidget {
    ModWidgetKind kind = ModWidgetKind::Label;
    std::string id;
    std::string text;
    std::string placeholder;
    std::string value;
    std::string callback;
    std::string texture_id;
    float img_w = 0.0f;
    float img_h = 0.0f;
    float num_val = 0.0f;
    float min_val = 0.0f;
    float max_val = 1.0f;
    bool bool_val = false;
    Color4 color{0.06f, 0.09f, 0.16f, 1.0f};
    bool same_row = false;
};

struct ModUiRect {
    float x = 20.0f;
    float y = 80.0f;
    float w = 420.0f;
    float h = 280.0f;
};

struct ModUiPanel {
    std::string id;
    std::string mod_id;
    std::string title;
    ModUiRect rect{};
    bool visible = false;
    std::string hotkey;
    bool auto_focus_input = false;
    bool close_on_hotkey_while_focused = false;
    int history_cursor = -1;
    std::string history_draft;
    std::vector<ModUiWidget> widgets;
    std::vector<std::pair<std::string, Color4>> log_lines;
    int log_scroll = 0;
};

struct ModNetOutbound {
    bool to_host = false;
    bool broadcast = false;
    uint32_t target_peer = 0;
    std::string mod_id;
    std::string tag;
    std::string payload;
};

struct ModKeyBinding {
    std::string mod_id;
    std::string key_name;
    std::string callback;
};

struct ModConsoleCmd {
    std::string mod_id;
    std::string name;
    std::string help;
    std::string callback;
};

bool is_safe_mod_id(const std::string& id);
bool is_safe_rel_path(const std::string& rel);
bool is_allowed_extension(const std::string& rel);
std::string normalize_mod_key(const std::string& raw);
bool validate_image_file_safe(const std::string& path, int* out_w = nullptr, int* out_h = nullptr,
                              std::string* out_err = nullptr);

// Scans a mod folder, enforces file/size/extension/symlink rules, parses mod.json,
// and computes a deterministic SHA-256 over sorted (rel_path + '\0' + bytes).
bool inspect_mod_directory(const std::string& dir_path, ModDescriptor& out_desc,
                           LoadedMod* out_loaded = nullptr, std::string* out_err = nullptr);

// Packs a validated local mod into an in-memory bundle for LAN transfer.
bool pack_mod_bundle(const ModDescriptor& desc, ModBundle& out_bundle, std::string* out_err = nullptr);

// Strictly validates SHA-256 digest, relative paths, extensions, and size caps
// BEFORE atomically installing files into mods_root/<id>/.
bool unpack_and_install_mod_bundle(const std::string& mods_root,
                                   const ModBundle& bundle,
                                   const std::string& expected_sha256,
                                   std::string* out_err = nullptr);

class ModManager {
public:
    ModManager() = default;
    ~ModManager();

    ModManager(const ModManager&) = delete;
    ModManager& operator=(const ModManager&) = delete;

    // Discovers all valid mods under mods_dir and loads those listed in enabled_ids.
    void scan_and_load(const std::string& mods_dir,
                       const std::vector<std::string>& enabled_ids,
                       GameState* optional_state = nullptr);

    // Unloads all Lua VMs and resets merged mod assets.
    void unload_all();

    const std::string& mods_dir() const { return mods_dir_; }
    const std::vector<ModDescriptor>& available_mods() const { return available_; }
    const std::vector<LoadedMod>& loaded_mods() const { return loaded_; }
    std::vector<ModDescriptor> active_descriptors() const;
    const std::vector<std::string>& errors() const { return errors_; }

    std::vector<ModPlanetPreset> all_planet_presets() const;
    const ModUiTheme& merged_ui_theme() const { return merged_ui_; }
    const ModNetDefaults& merged_net_defaults() const { return merged_net_; }
    const std::vector<ModSoundEntry>& all_sounds() const { return all_sounds_; }
    const std::vector<ModTextureEntry>& all_textures() const { return all_textures_; }
    const std::vector<ModMeshEntry>& all_meshes() const { return all_meshes_; }
    const std::vector<ModShaderEntry>& all_shaders() const { return all_shaders_; }
    const std::unordered_map<std::string, ModMeshData>& loaded_meshes() const { return loaded_meshes_; }
    const ModMeshData* find_mesh(const std::string& id) const {
        auto it = loaded_meshes_.find(id);
        return (it != loaded_meshes_.end()) ? &it->second : nullptr;
    }
    const std::vector<ModResourceEntry>& all_resources() const { return all_resources_; }
    const std::vector<ModBuildingEntry>& all_dynamic_buildings() const { return all_dynamic_buildings_; }
    uint32_t merged_disabled_systems() const { return merged_disabled_systems_; }
    const ModHudVisibility& hud_visibility() const { return hud_visibility_; }
    ModHudVisibility& hud_visibility_mut() { return hud_visibility_; }
    const ModCameraState& camera_state() const { return camera_state_; }
    ModCameraState& camera_state_mut() { return camera_state_; }
    const ModInputState& input_state() const { return input_state_; }
    ModInputState& input_state_mut() { return input_state_; }
    const std::vector<ModCanvasCmd>& canvas_cmds() const { return canvas_cmds_; }
    std::vector<ModCanvasCmd>& canvas_cmds_mut() { return canvas_cmds_; }
    const std::vector<ModWorldDrawCmd>& world_draw_cmds() const { return world_draw_cmds_; }
    std::vector<ModWorldDrawCmd>& world_draw_cmds_mut() { return world_draw_cmds_; }
    const ModPostShaderReq& active_post_shader() const { return active_post_shader_; }
    ModPostShaderReq& active_post_shader_mut() { return active_post_shader_; }
    void set_shaders_allowed(bool allow) { shaders_allowed_ = allow; }
    bool shaders_allowed() const { return shaders_allowed_; }
    bool has_sky_override() const { return has_sky_override_; }
    Color4 sky_override_top() const { return sky_override_top_; }
    Color4 sky_override_bot() const { return sky_override_bot_; }
    Color4 sky_override_halo() const { return sky_override_halo_; }
    void set_sky_override(const Color4& top, const Color4& bot, const Color4& halo) {
        has_sky_override_ = true;
        sky_override_top_ = top;
        sky_override_bot_ = bot;
        sky_override_halo_ = halo;
    }
    void push_error(const std::string& e) { errors_.push_back(e); }

    void set_project_tile_cb(std::function<bool(TileId, float, Vec2&)> cb) { project_tile_cb_ = std::move(cb); }
    void set_pick_tile_cb(std::function<TileId(float, float)> cb) { pick_tile_cb_ = std::move(cb); }
    void set_measure_text_cb(std::function<Vec2(const std::string&, int, bool)> cb) { measure_text_cb_ = std::move(cb); }
    bool query_project_tile(TileId tid, float alt, Vec2& out_px) const {
        return project_tile_cb_ ? project_tile_cb_(tid, alt, out_px) : false;
    }
    TileId query_pick_tile(float sx, float sy) const {
        return pick_tile_cb_ ? pick_tile_cb_(sx, sy) : kInvalidTile;
    }
    Vec2 query_measure_text(const std::string& text, int size, bool bold) const {
        return measure_text_cb_ ? measure_text_cb_(text, size, bold) : Vec2{static_cast<float>(text.size() * size) * 0.55f, static_cast<float>(size)};
    }

    void set_peer_nations(const std::unordered_map<uint32_t, NationId>& m) { peer_nations_ = m; }
    NationId lookup_peer_nation(uint32_t peer_id) const {
        auto it = peer_nations_.find(peer_id);
        return (it != peer_nations_.end()) ? it->second : kNeutralNation;
    }
    const ModTexturePack& merged_texture_pack() const { return merged_texture_pack_; }
    const std::unordered_map<std::string, std::string>& merged_locale_en() const { return merged_locale_en_; }
    const std::unordered_map<std::string, std::string>& merged_locale_ru() const { return merged_locale_ru_; }
    const std::vector<ModVfxDef>& all_effects() const { return all_effects_; }

    // Custom building defs mapped to BuildingType::Custom1..Custom6 (indices 0..5).
    const std::array<ModBuildingEntry, kMaxCustomBuildings>& custom_buildings() const { return custom_buildings_; }
    int active_custom_building_count() const { return custom_building_count_; }

    // Vanilla building overrides populated into GameState / UI helpers.
    const std::vector<ModBuildingEntry>& vanilla_overrides() const { return vanilla_overrides_; }

    // Applies loaded custom buildings, custom units, vanilla overrides, and VFX defs onto a GameState.
    void apply_to_game_state(GameState& st) const;

    // Returns pending toast notifications pushed by Lua scripts and clears the queue.
    std::vector<ModToast> drain_toasts();

    // Runtime UI context for Lua callbacks (selected tile & local player nation).
    void set_ui_context(NationId player_nation, TileId selected_tile) {
        ctx_player_nation_ = player_nation;
        ctx_selected_tile_ = selected_tile;
    }
    NationId ctx_player_nation() const { return ctx_player_nation_; }
    TileId ctx_selected_tile() const { return ctx_selected_tile_; }

    void set_net_context(bool is_host, bool is_client, uint32_t local_peer_id) {
        ctx_is_host_ = is_host;
        ctx_is_client_ = is_client;
        ctx_local_peer_id_ = local_peer_id;
    }
    bool ctx_is_host() const { return ctx_is_host_; }
    bool ctx_is_client() const { return ctx_is_client_; }
    uint32_t ctx_local_peer_id() const { return ctx_local_peer_id_; }
    void set_real_time(double t) { ctx_real_time_ = t; }
    double ctx_real_time() const { return ctx_real_time_; }
    void queue_net_outbound(ModNetOutbound msg);
    std::vector<ModNetOutbound> drain_net_outbound();

    // Mod UI panels, key bindings & console commands.
    std::vector<ModUiPanel>& panels_mut() { return panels_; }
    const std::vector<ModUiPanel>& panels() const { return panels_; }
    std::vector<ModKeyBinding>& key_bindings_mut() { return key_bindings_; }
    std::vector<ModConsoleCmd>& console_cmds_mut() { return console_cmds_; }
    std::vector<std::string>& console_history_mut() { return console_history_; }
    const std::vector<std::string>& console_history() const { return console_history_; }
    ModUiPanel* find_panel(const std::string& id);
    void register_console_cap(const std::string& mod_id);

    bool dispatch_key(GameState& st, const std::string& key_name);
    bool dispatch_ui_button(GameState& st, const std::string& panel_id, const std::string& widget_id);
    bool dispatch_ui_submit(GameState& st, const std::string& panel_id, const std::string& widget_id, const std::string& value);
    bool dispatch_ui_slider(GameState& st, const std::string& panel_id, const std::string& widget_id, float value);
    bool dispatch_ui_checkbox(GameState& st, const std::string& panel_id, const std::string& widget_id, bool checked);
    bool exec_console_line(GameState& st, const std::string& line);

    // Sandboxed Lua 5.4 lifecycle hooks.
    void hook_on_load(GameState& st);
    void hook_on_match_start(GameState& st);
    void hook_on_tick(GameState& st, float dt);
    void hook_on_sim_tick(GameState& st, float dt);
    void hook_on_ai_tick(GameState& st, float dt);
    CommandHookResult hook_on_command(GameState& st, const GameCommand& cmd, NationId issuer);
    bool hook_on_generate_world(GameState& st, const WorldGenConfig& cfg);
    void hook_on_ui_tick(GameState& st, float real_dt);
    void hook_on_draw_ui(GameState& st, float view_w, float view_h);
    void hook_on_draw_world(GameState& st, float dt);
    bool hook_on_mouse_down(GameState& st, float x, float y, int button, TileId tile);
    bool hook_on_mouse_up(GameState& st, float x, float y, int button, TileId tile);
    bool hook_on_mouse_move(GameState& st, float x, float y, TileId tile);
    bool hook_on_mouse_wheel(GameState& st, float dy);
    bool hook_on_key_down(GameState& st, const std::string& key_name);
    bool hook_on_key_up(GameState& st, const std::string& key_name);
    void hook_on_mode_change(GameState& st, const std::string& mode);
    void hook_on_net_message(GameState& st, uint32_t sender_peer_id, bool sender_is_host,
                             const std::string& mod_id, const std::string& tag, const std::string& payload);
    void hook_on_building_complete(GameState& st, TileId tile, int slot, int building_type);
    void hook_on_tile_captured(GameState& st, TileId tile, NationId new_owner, NationId old_owner);
    void hook_on_nuke_detonate(GameState& st, TileId target, NationId attacker);
    void hook_on_war_declared(GameState& st, NationId a, NationId b);
    void hook_on_planet_arrival(GameState& st, const InterplanetaryTransit& tr);

    size_t lua_vm_count() const { return vms_.size(); }
    std::string& menu_banner_mut() { return merged_ui_.menu_banner; }
    std::vector<ModToast>& toasts_mut() { return toasts_; }

    enum class LuaVmRole : uint8_t {
        Shared = 0,
        HostOnly = 1,
        ClientOnly = 2
    };

private:
    enum HookBit : uint32_t {
        Hook_OnSimTick       = 1u << 0,
        Hook_OnAiTick        = 1u << 1,
        Hook_OnCommand       = 1u << 2,
        Hook_OnGenerateWorld = 1u << 3,
        Hook_OnDrawUi        = 1u << 4,
        Hook_OnDrawWorld     = 1u << 5,
        Hook_OnMouseDown     = 1u << 6,
        Hook_OnMouseUp       = 1u << 7,
        Hook_OnMouseMove     = 1u << 8,
        Hook_OnMouseWheel    = 1u << 9,
        Hook_OnKeyDown       = 1u << 10,
        Hook_OnKeyUp         = 1u << 11,
    };

    struct LuaVm {
        std::string mod_id;
        LuaVmRole role = LuaVmRole::Shared;
        uint32_t defined_hooks_mask = 0;
        lua_State* L = nullptr;
        LuaAllocState alloc;
        GameState* active_state = nullptr;
        ModManager* mgr = nullptr;
    };

    bool vm_matches_role(const LuaVm* vm, bool sim_side, bool ui_side) const;
    bool init_lua_vm(const LoadedMod& mod, const std::string& rel_script, LuaVmRole role, GameState* opt_state);
    void call_hook(const char* hook_name, GameState& st, int nargs,
                   const std::function<void(lua_State*)>& push_args = nullptr,
                   bool sim_side = false, bool ui_side = false);
    bool call_hook_bool(const char* hook_name, uint32_t bit, GameState& st, int nargs,
                        const std::function<void(lua_State*)>& push_args,
                        bool sim_side, bool ui_side);
    bool call_mod_func(const std::string& mod_id, const std::string& func_name, GameState& st,
                       int nargs, const std::function<void(lua_State*)>& push_args = nullptr,
                       bool prefer_ui = false);

    std::string mods_dir_;
    std::vector<ModDescriptor> available_;
    std::vector<LoadedMod> loaded_;
    std::vector<std::string> errors_;
    std::vector<ModToast> toasts_;
    std::vector<LuaVm*> vms_;

    std::array<ModBuildingEntry, kMaxCustomBuildings> custom_buildings_{};
    int custom_building_count_ = 0;
    std::vector<ModBuildingEntry> all_dynamic_buildings_;
    std::vector<ModResourceEntry> all_resources_;
    std::vector<ModBuildingEntry> vanilla_overrides_;
    std::vector<ModUnitEntry> all_unit_types_;
    std::vector<ModVfxDef> all_effects_;
    std::vector<ModSoundEntry> all_sounds_;
    std::vector<ModTextureEntry> all_textures_;
    std::vector<ModMeshEntry> all_meshes_;
    std::unordered_map<std::string, ModMeshData> loaded_meshes_;
    std::vector<ModShaderEntry> all_shaders_;
    ModTexturePack merged_texture_pack_;
    std::unordered_map<std::string, std::string> merged_locale_en_;
    std::unordered_map<std::string, std::string> merged_locale_ru_;
    std::vector<ModPlanetPreset> all_planets_;
    std::vector<ModUiPanel> panels_;
    std::vector<ModKeyBinding> key_bindings_;
    std::vector<ModConsoleCmd> console_cmds_;
    std::vector<std::string> console_history_;
    std::vector<ModNetOutbound> net_outbound_;
    std::unordered_map<uint32_t, NationId> peer_nations_;
    uint32_t merged_disabled_systems_ = 0;
    ModHudVisibility hud_visibility_{};
    ModCameraState camera_state_{};
    ModInputState input_state_{};
    std::vector<ModCanvasCmd> canvas_cmds_;
    std::vector<ModWorldDrawCmd> world_draw_cmds_;
    ModPostShaderReq active_post_shader_{};
    bool shaders_allowed_ = true;
    bool has_sky_override_ = false;
    Color4 sky_override_top_{0.925f, 0.955f, 0.985f, 1.0f};
    Color4 sky_override_bot_{0.825f, 0.880f, 0.942f, 1.0f};
    Color4 sky_override_halo_{0.56f, 0.77f, 0.98f, 1.0f};
    std::function<bool(TileId, float, Vec2&)> project_tile_cb_;
    std::function<TileId(float, float)> pick_tile_cb_;
    std::function<Vec2(const std::string&, int, bool)> measure_text_cb_;
    NationId ctx_player_nation_ = 1;
    TileId ctx_selected_tile_ = kInvalidTile;
    bool ctx_is_host_ = false;
    bool ctx_is_client_ = false;
    uint32_t ctx_local_peer_id_ = 1;
    double ctx_real_time_ = 0.0;
    ModUiTheme merged_ui_;
    ModNetDefaults merged_net_;
    float tick_accum_ = 0.0f;
    float ai_tick_accum_ = 0.0f;
};

} // namespace ch::mods
