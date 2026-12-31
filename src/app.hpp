#pragma once

#include "ai/ai_controller.hpp"
#include "audio/audio_mixer.hpp"
#include "core/settings.hpp"
#include "editor/world_editor.hpp"
#include "mods/mod_manager.hpp"
#include "net/lan_net.hpp"
#include "render/camera.hpp"
#include "render/editor_ui.hpp"
#include "render/font.hpp"
#include "render/hud.hpp"
#include "render/settings_ui.hpp"
#include "render/ui_glass.hpp"
#include "render/world_renderer.hpp"
#include "simulation/simulation.hpp"

#include <SDL2/SDL.h>
#include <string>
#include <vector>

namespace ch {

class App {
public:
    App() = default;
    ~App();

    bool init(int width = 1280, int height = 720, bool hidden = false);
    void run();
    bool run_screenshot_test(const std::string& output_dir);
    void shutdown();

private:
    SDL_Window* window_ = nullptr;
    SDL_GLContext gl_ctx_ = nullptr;
    int win_w_ = 1280;
    int win_h_ = 720;
    int fb_w_ = 1280;
    int fb_h_ = 720;

    WorldGenConfig world_cfg_;
    AppSettings settings_;
    bool hidden_mode_ = false;
    audio::AudioMixer audio_;
    mods::ModManager mod_mgr_;
    SettingsUiRenderer settings_ui_;
    SettingsUiState settings_ui_state_;
    std::vector<Rect> modal_blocked_rects_;
    std::vector<mods::ModDescriptor> preview_mod_warning_;
    bool drop_install_pending_ = false;
    mods::ModDescriptor drop_install_desc_;
    std::string drop_install_path_;

    Simulation sim_;
    AiController ai_;
    net::LanHost lan_host_;
    net::LanClient lan_client_;
    bool is_lan_client_ = false;

    Camera cam_;
    WorldRenderer world_renderer_;
    UiGlassRenderer ui_renderer_;
    FontRenderer font_;
    HudRenderer hud_renderer_;
    HudState hud_;
    WorldEditor editor_;
    EditorUiRenderer editor_ui_;
    EditorUiState editor_ui_state_;
    GameState editor_draft_backup_;
    bool launched_from_editor_ = false;
    bool enter_editor_from_lan_ = false;
    bool editor_painting_ = false;
    TileId editor_last_painted_tile_ = kInvalidTile;

    bool running_ = true;
    float time_s_ = 0.0f;
    float last_dt_ = 0.016f;
    double real_time_s_ = 0.0;
    uint32_t last_sound_seq_ = 0;
    bool suppress_next_textinput_ = false;
    AppMode last_hook_mode_ = AppMode::Lobby;
    std::unordered_map<std::string, float> synced_loop_gains_;
    TextureStore textures_;
    bool lan_was_connecting_ = false;

    // Input state (Hearts of Iron controls)
    Vec2 mouse_px_{640, 360};
    bool lmb_clicked_ = false;
    bool lmb_held_ = false;
    bool lmb_down_on_map_ = false;
    bool box_dragging_ = false;
    Vec2 lmb_press_px_{0, 0};
    bool rmb_down_on_map_ = false;
    bool rmb_box_dragging_ = false;
    Vec2 rmb_press_px_{0, 0};
    bool mmb_down_ = false;
    Vec2 last_drag_px_{0, 0};
    TextEditSession text_edit_;

    bool frontline_dragging_ = false;
    std::vector<TileId> frontline_tiles_;
    bool waypoint_dragging_ = false;
    std::vector<TileId> waypoint_drag_tiles_;

    float last_lmb_click_time_ = -10.0f;
    DivisionId last_lmb_click_div_ = 0;
    float last_lmb_click_ship_time_ = -10.0f;
    NavalUnitId last_lmb_click_ship_ = 0;

    // Targeting context
    TileId target_src_tile_ = kInvalidTile;
    int target_src_slot_ = 0;
    AirUnitId target_air_id_ = 0;
    NavalUnitId target_naval_id_ = 0;
    DivisionId target_div_id_ = 0;

    void reload_mods();
    void sync_mod_audio_and_net();
    bool try_dispatch_mod_hotkey(SDL_Scancode sc);
    void apply_display_settings();
    void sync_paths_to_ui();
    bool resolve_active_text_field(std::string*& out_str, TextInputSpec& out_spec);
    bool is_tile_eligible_for_territory_mode(TileId tid) const;
    void apply_territory_box_select(Vec2 p0, Vec2 p1, bool remove);
    void focus_on_tiles(const std::vector<TileId>& tiles);
    void handle_settings_action(const SettingsUiAction& sact);
    bool hits_any_modal(Vec2 px) const;
    void regenerate_world(const WorldGenConfig& cfg);
    void set_host_nation(NationId nid);
    bool dispatch_command(const GameCommand& cmd);
    void clear_transient_overlays();
    void handle_events();
    DivisionId pick_friendly_division_px(Vec2 mouse_px, TileId picked_tile) const;
    NavalUnitId pick_friendly_ship_px(Vec2 mouse_px, TileId picked_tile) const;
    bool pick_airport_pill_px(Vec2 mouse_px, TileId& out_tile, int& out_slot) const;
    void select_all_on_screen_same_type(DivisionId ref_div_id);
    void select_all_ships_on_screen_same_type(NavalUnitId ref_ship_id);
    void finish_box_selection(bool additive);
    void trigger_demolish_key();
    void handle_map_click_lmb(TileId tile, Vec2 mouse_px, bool shift, bool double_click);
    void handle_map_click_rmb(TileId tile, Vec2 mouse_px, bool shift, bool ctrl, bool alt);
    void handle_hud_action(const HudAction& act);
    void handle_editor_action(const EditorUiAction& act);
    void apply_editor_map_click(TileId tile, const Vec3& hit_pt, bool is_rmb, bool is_drag);
    void enter_editor_mode(bool keep_current_world, EditorTab initial_tab = EditorTab::Generator);
    void load_scenario_into_lobby(const std::string& path);
    void load_save_into_lobby(const std::string& path);
    void sync_world_cfg_from_state();
    void update(float dt);
    void render_frame();
    void show_toast(const std::string& msg, float dur = 2.6f);
    void sync_custom_nation_fields();
    void focus_on_nation(NationId nid);
    bool save_framebuffer_ppm(const std::string& path);
};

} // namespace ch
