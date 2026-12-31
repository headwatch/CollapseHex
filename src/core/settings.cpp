#include "core/settings.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ch {

namespace fs = std::filesystem;

namespace {

std::string trim_copy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool is_dir_writable(const fs::path& dir) {
    std::error_code ec;
    if (dir.empty()) return false;
    if (!fs::exists(dir, ec)) {
        fs::create_directories(dir, ec);
        if (ec) return false;
    }
    if (!fs::is_directory(dir, ec)) return false;
    fs::path probe = dir / ".ch_write_test";
    {
        std::ofstream f(probe, std::ios::out | std::ios::trunc);
        if (!f.is_open()) return false;
        f << "ok";
    }
    fs::remove(probe, ec);
    return true;
}

fs::path get_executable_dir() {
    std::error_code ec;
#ifdef _WIN32
    char buf[MAX_PATH * 4]{};
    DWORD n = GetModuleFileNameA(nullptr, buf, static_cast<DWORD>(sizeof(buf) - 1));
    if (n > 0 && n < sizeof(buf)) {
        return fs::path(std::string(buf, n)).parent_path();
    }
#else
    fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (!ec && !exe.empty()) {
        return exe.parent_path();
    }
#endif
    return fs::current_path(ec);
}

bool parse_bool(const std::string& v, bool fallback) {
    std::string l;
    l.reserve(v.size());
    for (unsigned char c : v) l.push_back(static_cast<char>(std::tolower(c)));
    if (l == "1" || l == "true" || l == "yes" || l == "on") return true;
    if (l == "0" || l == "false" || l == "no" || l == "off") return false;
    return fallback;
}

std::string join_path(const std::string& root, const char* leaf) {
    fs::path p = fs::path(root) / leaf;
    return p.generic_string();
}

} // namespace

bool AppSettings::is_mod_enabled(const std::string& id) const {
    return std::find(enabled_mods.begin(), enabled_mods.end(), id) != enabled_mods.end();
}

void AppSettings::set_mod_enabled(const std::string& id, bool enabled) {
    auto it = std::find(enabled_mods.begin(), enabled_mods.end(), id);
    if (enabled) {
        if (it == enabled_mods.end()) enabled_mods.push_back(id);
    } else {
        if (it != enabled_mods.end()) enabled_mods.erase(it);
    }
}

std::string resolve_default_data_root() {
    if (const char* env_dir = std::getenv("COLLAPSEHEX_DATA_DIR"); env_dir && env_dir[0] != '\0') {
        fs::path p(env_dir);
        if (is_dir_writable(p)) return p.generic_string();
    }

    // Prefer portable directory beside the executable or AppImage if writable.
    if (const char* appimage = std::getenv("APPIMAGE"); appimage && appimage[0] != '\0') {
        fs::path img_dir = fs::path(appimage).parent_path();
        if (is_dir_writable(img_dir)) return img_dir.generic_string();
    } else {
        fs::path exe_dir = get_executable_dir();
        if (!exe_dir.empty() && is_dir_writable(exe_dir)) {
            return exe_dir.generic_string();
        }
    }

#ifdef _WIN32
    if (const char* appdata = std::getenv("APPDATA"); appdata && appdata[0] != '\0') {
        fs::path p = fs::path(appdata) / "CollapseHex";
        std::error_code ec;
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#else
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && xdg[0] != '\0') {
        fs::path p = fs::path(xdg) / "CollapseHex";
        std::error_code ec;
        fs::create_directories(p, ec);
        return p.generic_string();
    }
    if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
        fs::path p = fs::path(home) / ".local" / "share" / "CollapseHex";
        std::error_code ec;
        fs::create_directories(p, ec);
        return p.generic_string();
    }
#endif
    std::error_code ec;
    return fs::current_path(ec).generic_string();
}

std::string get_settings_path() {
    fs::path p = fs::path(resolve_default_data_root()) / "settings.cfg";
    return p.generic_string();
}

void apply_default_dirs(AppSettings& s) {
    std::string root = resolve_default_data_root();
    if (s.saves_dir.empty()) s.saves_dir = join_path(root, "saves");
    if (s.scenarios_dir.empty()) s.scenarios_dir = join_path(root, "scenarios");
    if (s.mods_dir.empty()) s.mods_dir = join_path(root, "mods");
}

bool ensure_user_dirs(const AppSettings& s) {
    bool ok = true;
    auto mk = [&](const std::string& p) {
        if (p.empty()) return;
        std::error_code ec;
        fs::create_directories(fs::path(p), ec);
        if (ec) ok = false;
    };
    mk(s.saves_dir);
    mk(s.scenarios_dir);
    mk(s.mods_dir);
    return ok;
}

bool load_settings(AppSettings& out, const std::string& path) {
    out = AppSettings{};
    apply_default_dirs(out);

    std::string target = path.empty() ? get_settings_path() : path;
    std::ifstream f(target);
    if (!f.is_open()) {
        set_language(out.language);
        return false;
    }

    std::string line;
    while (std::getline(f, line)) {
        std::string t = trim_copy(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim_copy(t.substr(0, eq));
        std::string val = trim_copy(t.substr(eq + 1));

        try {
            if (key == "language") out.language = parse_language_code(val);
            else if (key == "master_volume") out.master_volume = std::clamp(std::stof(val), 0.0f, 1.0f);
            else if (key == "sfx_volume") out.sfx_volume = std::clamp(std::stof(val), 0.0f, 1.0f);
            else if (key == "muted") out.muted = parse_bool(val, out.muted);
            else if (key == "borderless_fullscreen") out.borderless_fullscreen = parse_bool(val, out.borderless_fullscreen);
            else if (key == "vsync") out.vsync = parse_bool(val, out.vsync);
            else if (key == "hud_opacity") out.hud_opacity = std::clamp(std::stof(val), 0.65f, 1.0f);
            else if (key == "show_miniatures") out.show_miniatures = parse_bool(val, out.show_miniatures);
            else if (key == "allow_mod_shaders") out.allow_mod_shaders = parse_bool(val, out.allow_mod_shaders);
            else if (key == "camera_pan_speed") out.camera_pan_speed = std::clamp(std::stof(val), 0.3f, 3.0f);
            else if (key == "camera_zoom_speed") out.camera_zoom_speed = std::clamp(std::stof(val), 0.3f, 3.0f);
            else if (key == "default_lan_port") {
                int p = std::stoi(val);
                if (p >= 1024 && p <= 65535) out.default_lan_port = static_cast<uint16_t>(p);
            }
            else if (key == "saves_dir" && !val.empty()) out.saves_dir = val;
            else if (key == "scenarios_dir" && !val.empty()) out.scenarios_dir = val;
            else if (key == "mods_dir" && !val.empty()) out.mods_dir = val;
            else if (key == "enabled_mods") {
                out.enabled_mods.clear();
                std::stringstream ss(val);
                std::string tok;
                while (std::getline(ss, tok, ',')) {
                    std::string id = trim_copy(tok);
                    if (!id.empty() && !out.is_mod_enabled(id)) out.enabled_mods.push_back(id);
                }
            }
        } catch (...) {
            // Skip malformed scalar values and preserve safe defaults.
        }
    }

    apply_default_dirs(out);
    set_language(out.language);
    return true;
}

bool save_settings(const AppSettings& s, const std::string& path) {
    std::string target = path.empty() ? get_settings_path() : path;
    std::error_code ec;
    fs::path parent = fs::path(target).parent_path();
    if (!parent.empty()) fs::create_directories(parent, ec);

    std::ofstream f(target, std::ios::out | std::ios::trunc);
    if (!f.is_open()) return false;

    f << "# CollapseHex configuration\n";
    f << "language=" << language_code(s.language) << "\n";
    f << "master_volume=" << std::clamp(s.master_volume, 0.0f, 1.0f) << "\n";
    f << "sfx_volume=" << std::clamp(s.sfx_volume, 0.0f, 1.0f) << "\n";
    f << "muted=" << (s.muted ? 1 : 0) << "\n";
    f << "borderless_fullscreen=" << (s.borderless_fullscreen ? 1 : 0) << "\n";
    f << "vsync=" << (s.vsync ? 1 : 0) << "\n";
    f << "hud_opacity=" << std::clamp(s.hud_opacity, 0.65f, 1.0f) << "\n";
    f << "show_miniatures=" << (s.show_miniatures ? 1 : 0) << "\n";
    f << "allow_mod_shaders=" << (s.allow_mod_shaders ? 1 : 0) << "\n";
    f << "camera_pan_speed=" << std::clamp(s.camera_pan_speed, 0.3f, 3.0f) << "\n";
    f << "camera_zoom_speed=" << std::clamp(s.camera_zoom_speed, 0.3f, 3.0f) << "\n";
    f << "default_lan_port=" << s.default_lan_port << "\n";
    f << "saves_dir=" << s.saves_dir << "\n";
    f << "scenarios_dir=" << s.scenarios_dir << "\n";
    f << "mods_dir=" << s.mods_dir << "\n";
    f << "enabled_mods=";
    for (size_t i = 0; i < s.enabled_mods.size(); ++i) {
        if (i > 0) f << ",";
        f << s.enabled_mods[i];
    }
    f << "\n";
    return f.good();
}

} // namespace ch
