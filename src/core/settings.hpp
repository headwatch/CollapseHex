#pragma once

#include "core/i18n.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ch {

struct AppSettings {
    Language language = Language::En;

    float master_volume = 0.80f;
    float sfx_volume = 0.80f;
    bool muted = false;

    bool borderless_fullscreen = false;
    bool vsync = true;
    float hud_opacity = 0.90f;
    bool show_miniatures = true;
    bool allow_mod_shaders = true;
    float camera_pan_speed = 1.0f;
    float camera_zoom_speed = 1.0f;

    uint16_t default_lan_port = 27450;

    std::string saves_dir;
    std::string scenarios_dir;
    std::string mods_dir;

    std::vector<std::string> enabled_mods;

    bool is_mod_enabled(const std::string& id) const;
    void set_mod_enabled(const std::string& id, bool enabled);
};

std::string resolve_default_data_root();
std::string get_settings_path();
void apply_default_dirs(AppSettings& s);
bool ensure_user_dirs(const AppSettings& s);
bool load_settings(AppSettings& out, const std::string& path = "");
bool save_settings(const AppSettings& s, const std::string& path = "");

} // namespace ch
