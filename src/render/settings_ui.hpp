#pragma once

#include "core/settings.hpp"
#include "mods/mod_manager.hpp"
#include "render/font.hpp"
#include "render/ui_glass.hpp"

#include <string>
#include <vector>

namespace ch {

struct SettingsUiState {
    bool open = false;
    int tab = 0; // 0 = General, 1 = Audio, 2 = Paths, 3 = Mods
    int mods_scroll = 0;
    int editing_field = 0; // 0=none, 1=saves_dir, 2=scenarios_dir, 3=mods_dir, 4=lan_port, 5=install_mod_path
    std::string saves_dir_buf;
    std::string scenarios_dir_buf;
    std::string mods_dir_buf;
    std::string lan_port_buf = "27450";
    std::string install_mod_path_buf;
    std::string uninstall_confirm_id;
    float uninstall_confirm_timer = 0.0f;

    void sync_from_settings(const AppSettings& s) {
        saves_dir_buf = s.saves_dir;
        scenarios_dir_buf = s.scenarios_dir;
        mods_dir_buf = s.mods_dir;
        lan_port_buf = std::to_string(s.default_lan_port);
    }

    bool any_text_editing() const { return editing_field != 0; }
    void clear_focus() { editing_field = 0; }
};

struct SettingsUiAction {
    bool save_and_apply = false;
    bool reload_mods = false;
    bool reset_paths = false;
    bool close = false;
    bool toggle_mod = false;
    std::string toggle_mod_id;
    bool mod_new_enabled = false;
    bool language_changed = false;
    bool approve_host_mods = false;
    bool cancel_host_mods = false;
    bool install_mod = false;
    std::string install_mod_path;
    bool open_mods_folder = false;
    bool create_console_mod = false;
    bool create_space_mod = false;
    bool uninstall_mod = false;
    std::string uninstall_mod_id;
    bool confirm_drop_install = false;
    bool cancel_drop_install = false;
};

class SettingsUiRenderer {
public:
    bool draw_settings_modal(AppSettings& settings, SettingsUiState& ui_state,
                             const mods::ModManager& mod_mgr,
                             UiGlassRenderer& ui, FontRenderer& font,
                             float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                             std::vector<Rect>& blocked_rects, SettingsUiAction& act);

    bool draw_mod_warning_modal(const std::vector<mods::ModDescriptor>& pending_mods,
                                bool downloading, float progress,
                                UiGlassRenderer& ui, FontRenderer& font,
                                float view_w, float view_h, Vec2 mouse, bool clicked,
                                std::vector<Rect>& blocked_rects, SettingsUiAction& act);

    bool draw_drop_install_modal(const mods::ModDescriptor& pending_desc,
                                 const std::string& source_path,
                                 UiGlassRenderer& ui, FontRenderer& font,
                                 float view_w, float view_h, Vec2 mouse, bool clicked,
                                 std::vector<Rect>& blocked_rects, SettingsUiAction& act);
};

} // namespace ch
