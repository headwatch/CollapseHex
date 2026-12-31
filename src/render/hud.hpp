#pragma once

#include "core/math.hpp"
#include "core/types.hpp"
#include "net/lan_net.hpp"
#include "render/font.hpp"
#include "render/texture_store.hpp"
#include "render/ui_glass.hpp"
#include "simulation/commands.hpp"
#include "simulation/game_state.hpp"
#include "simulation/save_load.hpp"
#include <string>
#include <unordered_set>
#include <vector>

namespace ch {

enum class TargetingMode : uint8_t {
    None = 0,
    LaunchNuke = 1,
    AirStrike = 2,
    AirTransport = 3,
    NavalMove = 4,
    NavalTransport = 5,
    AirSupplyDrop = 6,
    NavalSupplyDrop = 7,
    SelectTerritoryOffer = 8,
    SelectTerritoryRequest = 9,
    SelectTerritoryUltimatum = 10
};

inline bool is_territory_targeting(TargetingMode m) {
    return m == TargetingMode::SelectTerritoryOffer ||
           m == TargetingMode::SelectTerritoryRequest ||
           m == TargetingMode::SelectTerritoryUltimatum;
}

enum class RecruitMode : uint8_t {
    None = 0,
    Light = 1,
    Heavy = 2
};

enum class AppMode : uint8_t {
    Lobby = 0,
    Playing = 1,
    Editor = 2
};

enum class MapSource : uint8_t {
    RandomGen = 0,
    CustomScenario = 1,
    SavedMatch = 2
};

enum class LobbyTab : uint8_t {
    Singleplayer = 0,
    HostLan = 1,
    JoinLan = 2
};

struct HudAction {
    bool has_command = false;
    GameCommand cmd;

    bool start_game = false;
    bool apply_world_cfg = false;
    WorldGenConfig new_world_cfg;
    bool change_difficulty = false;
    AiDifficulty new_difficulty = AiDifficulty::Medium;
    bool hand_disconnected_to_ai = false;
    NationId hand_ai_nation_id = 0;

    bool open_editor = false;
    bool open_editor_generator = false;
    bool open_scenario_in_editor = false;
    bool reroll_random_world = false;
    bool switch_lobby_tab = false;
    LobbyTab new_lobby_tab = LobbyTab::Singleplayer;
    bool select_ship = false;
    NavalUnitId select_ship_id = 0;
    bool refresh_scenarios = false;
    bool set_map_source = false;
    MapSource new_map_source = MapSource::RandomGen;
    bool select_scenario = false;
    std::string scenario_path;

    bool host_lan = false;
    bool create_room = false;
    uint16_t host_lan_port = net::kDefaultTcpPort;
    std::string host_lan_password;
    bool close_room = false;
    bool join_lan = false;
    std::string join_ip;
    uint16_t join_port = net::kDefaultTcpPort;
    std::string join_password;
    bool open_settings = false;
    bool apply_saves_dir = false;
    std::string new_saves_dir;
    bool apply_mod_planet = false;
    int mod_planet_index = -1;
    bool disconnect_lan = false;
    bool toggle_ready = false;
    bool toggle_spectator = false;
    bool become_spectator_ingame = false;
    bool kick_peer = false;
    bool toggle_peer_spectator = false;
    bool cycle_peer_nation = false;
    uint32_t target_peer_id = 0;
    bool select_tile_divisions = false;
    bool select_tile_ships = false;
    bool toggle_recruit_mode = false;
    uint8_t set_recruit_mode = 0; // 0 = unchanged, 1 = off, 2 = light, 3 = heavy
    bool open_diplo_nation = false;
    NationId open_diplo_nation_id = 0;
    bool select_single_division = false;
    DivisionId select_single_div_id = 0;
    bool select_div_additive = false;
    bool merge_tile_divisions = false;
    TileId merge_tile_id = kInvalidTile;
    bool switch_planet = false;
    std::string switch_planet_id;
    bool mod_ui_button = false;
    std::string mod_panel_id;
    std::string mod_widget_id;
    bool mod_ui_submit = false;
    std::string mod_input_value;
    bool mod_ui_slider = false;
    float mod_slider_val = 0.0f;
    bool mod_ui_checkbox = false;
    bool mod_checkbox_val = false;

    bool toggle_stats = false;
    bool toggle_diplomacy = false;
    bool toggle_save_modal = false;
    bool toggle_session_settings = false;
    bool rules_changed = false;
    ScenarioRules new_rules;
    bool reset_rules_defaults = false;
    bool toggle_midgame_join = false;
    bool refresh_saves = false;
    bool do_save_game = false;
    std::string save_filename;
    bool do_load_game = false;
    std::string load_filepath;
    bool do_load_save_as_map = false;
    std::string load_save_as_map_path;
    bool confirm_territory_proposal = false;
    bool clear_territory_selection = false;
    bool focus_tiles = false;
    std::vector<TileId> focus_tile_list;

    bool toggle_comp_menu = false;
    bool toggle_3d2d = false;
    bool toggle_pause = false;
    bool speed_down = false;
    bool speed_up = false;
    int set_speed = 0; // 0 = unchanged, else 1/2/4/8/16
    bool return_to_lobby = false;
    bool quick_merge_selected = false;

    bool select_nation = false;
    NationId selected_nation_id = 1;

    bool enter_targeting = false;
    TargetingMode targeting_mode = TargetingMode::None;
    TileId target_src_tile = kInvalidTile;
    int target_src_slot = 0;
    AirUnitId target_air_id = 0;
    NavalUnitId target_naval_id = 0;
    DivisionId target_div_id = 0;
    bool cancel_targeting = false;
    bool show_no_slot_toast = false;
};

struct HudState {
    AppMode mode = AppMode::Lobby;
    LobbyTab lobby_tab = LobbyTab::Singleplayer;
    NationId player_nation = 1;
    std::string custom_name = "Northern Union";
    Color4 custom_color = Color4::from_hex(0x3B82F6);
    bool editing_name = false;
    bool editing_ip = false;
    bool editing_save_name = false;
    bool editing_saves_dir = false;
    bool editing_seed = false;
    bool editing_room_name = false;
    bool editing_host_port = false;
    bool editing_host_password = false;
    bool editing_join_password = false;
    std::string join_ip_text = "127.0.0.1:27450";
    std::string join_password_text;
    std::string host_port_text = "27450";
    std::string host_password_text;
    std::string room_name_text = "CollapseHex Room";
    std::string save_name_text = "save_1";
    std::string saves_dir_buf = "saves";
    std::string seed_input_text = "20261225";
    int nation_list_scroll = 0;
    int lobby_right_tab = 0; // 0 = Room, 1 = Map (LAN)
    bool is_spectator = false;
    bool lobby_ready = false;

    bool show_stats = false;
    int stats_tab = 0;          // 0 = My Nation, 1 = Charts, 2 = All Nations, 3 = History
    int stats_chart_metric = 0; // 0 = Territory, 1 = Army, 2 = Metal/s, 3 = Energy
    int stats_scroll = 0;
    int history_filter = 0;     // 0 = All, 1 = War, 2 = Diplomacy, 3 = Economy
    int history_scroll = 0;
    bool show_diplomacy = false;
    bool show_save_modal = false;
    bool show_session_settings = false;
    int session_settings_tab = 0; // 0 = Balance & Timers, 1 = Buildings, 2 = Units & Mechanics
    bool show_comp_menu = false;
    int lan_rtt_ms = -1;
    float hud_opacity = 0.90f;
    bool has_ui_accent = false;
    Color4 ui_accent{0.15f, 0.39f, 0.92f, 1.0f};
    bool has_ui_panel_tint = false;
    Color4 ui_panel_tint{0.96f, 0.98f, 1.0f, 0.88f};
    std::string mod_menu_banner;
    std::vector<mods::ModPlanetPreset> mod_planets;
    const TextureStore* textures = nullptr;
    const mods::ModUiTheme* theme = nullptr;
    const mods::ModTexturePack* tex_pack = nullptr;
    const mods::ModHudVisibility* hud_vis = nullptr;
    const std::vector<mods::ModCanvasCmd>* mod_canvas = nullptr;
    std::vector<std::pair<std::string, Rect>> mod_panel_log_rects;
    NationId diplo_selected_nation = 2;
    std::vector<SaveFileMeta> save_list;
    std::string selected_save_path;
    int save_lobby_scroll = 0;
    MapSource map_source = MapSource::RandomGen;
    std::vector<ScenarioFileMeta> scenario_list;
    std::string selected_scenario_path;
    int scenario_scroll = 0;

    bool paused = false;
    int sim_speed = 1;

    TileId selected_tile = kInvalidTile;
    int selected_slot = 0;
    bool inspect_tile_override = false;
    std::vector<DivisionId> selected_divisions;
    std::vector<NavalUnitId> selected_ships;
    TileId expanded_div_menu_tile = kInvalidTile;
    int expanded_div_menu_scroll = 0;
    Vec2 expanded_div_menu_anchor_px{640.0f, 360.0f};
    std::string focused_mod_panel_id;
    std::string focused_mod_widget_id;
    std::vector<mods::ModUiPanel>* mod_panels = nullptr;

    TargetingMode targeting = TargetingMode::None;
    RecruitMode recruit_mode = RecruitMode::None;
    TileId hovered_tile_last = kInvalidTile;
    std::unordered_set<uint32_t> dismissed_war_alerts;
    NationId territory_target_nation = 0;
    std::vector<TileId> territory_selected_tiles;
    bool territory_remove_mode = false;
    std::vector<TileId> preview_proposal_tiles;
    std::string status_toast;
    float toast_timer = 0.0f;

    // Inline 2-click demolish confirmation popover state (no heavy modal)
    TileId demolish_confirm_tile = kInvalidTile;
    int demolish_confirm_slot = -1;
    float demolish_confirm_timer = 0.0f;

    // Inline 2-click disband confirmation state for divisions and ships
    bool disband_confirm_armed = false;
    float disband_confirm_timer = 0.0f;
    DivisionId disband_confirm_single_id = 0;

    // Optional hover tooltip rendered last above all panels
    bool has_tooltip = false;
    Rect tooltip_anchor;
    std::string tooltip_title;
    std::string tooltip_cost;
    std::string tooltip_desc;
    std::string tooltip_reason;

    bool is_any_text_editing() const {
        return editing_name || editing_ip || editing_save_name || editing_saves_dir ||
               editing_seed || editing_room_name || editing_host_port ||
               editing_host_password || editing_join_password ||
               !focused_mod_panel_id.empty();
    }
};

class HudRenderer {
public:
    bool render(const GameState& state, HudState& hud,
                WorldGenConfig& world_cfg,
                UiGlassRenderer& ui, FontRenderer& font,
                float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                const net::LanHost& lan_host, const net::LanClient& lan_client,
                float zoom_val, HudAction& out_action);

    bool hits_ui(Vec2 mouse) const {
        for (const auto& r : blocked_rects_) {
            if (r.contains(mouse)) return true;
        }
        return false;
    }

private:
    std::vector<Rect> blocked_rects_;
    bool lmb_held_ = false;

    void draw_lobby(const GameState& state, HudState& hud, WorldGenConfig& world_cfg,
                    UiGlassRenderer& ui, FontRenderer& font,
                    float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                    const net::LanHost& lan_host, const net::LanClient& lan_client,
                    HudAction& act);

    void draw_top_bar(const GameState& state, HudState& hud,
                      UiGlassRenderer& ui, FontRenderer& font,
                      float view_w, Vec2 mouse, bool clicked, HudAction& act);

    void draw_disconnected_banner(const GameState& state, HudState& hud,
                                  UiGlassRenderer& ui, FontRenderer& font,
                                  float view_w, Vec2 mouse, bool clicked,
                                  const net::LanHost& lan_host, HudAction& act);

    void draw_bottom_dock(const GameState& state, HudState& hud,
                          UiGlassRenderer& ui, FontRenderer& font,
                          float view_w, float view_h, Vec2 mouse, bool clicked,
                          float zoom_val, HudAction& act);

    void draw_incoming_proposals(const GameState& state, HudState& hud,
                                 UiGlassRenderer& ui, FontRenderer& font,
                                 float view_w, Vec2 mouse, bool clicked, HudAction& act);

    void draw_stats_modal(const GameState& state, HudState& hud,
                          UiGlassRenderer& ui, FontRenderer& font,
                          float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act);

    void draw_diplomacy_modal(const GameState& state, HudState& hud,
                              UiGlassRenderer& ui, FontRenderer& font,
                              float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act);

    void draw_save_load_modal(const GameState& state, HudState& hud,
                              UiGlassRenderer& ui, FontRenderer& font,
                              float view_w, float view_h, Vec2 mouse, bool clicked,
                              bool can_save, bool is_lan_host, bool allow_midgame_join, HudAction& act);

    void draw_session_settings_modal(const GameState& state, HudState& hud,
                                     UiGlassRenderer& ui, FontRenderer& font,
                                     float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                                     bool can_edit, bool is_lan_host, bool allow_midgame_join, HudAction& act);

    void draw_comp_modal(const GameState& state, HudState& hud,
                         UiGlassRenderer& ui, FontRenderer& font,
                         float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act);

    void draw_tooltip(const HudState& hud, UiGlassRenderer& ui, FontRenderer& font,
                      float view_w, float view_h);

    void draw_expanded_div_menu(const GameState& state, HudState& hud,
                                UiGlassRenderer& ui, FontRenderer& font,
                                float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act);

    void draw_planet_switcher(const GameState& state, HudState& hud,
                              UiGlassRenderer& ui, FontRenderer& font,
                              float view_w, Vec2 mouse, bool clicked, HudAction& act);

    void draw_mod_panels(const GameState& state, HudState& hud,
                         UiGlassRenderer& ui, FontRenderer& font,
                         float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held, HudAction& act);

    void draw_mod_canvas(HudState& hud, UiGlassRenderer& ui, FontRenderer& font,
                         float view_w, float view_h);
};

} // namespace ch
