#include "app.hpp"
#include "mods/mod_archive.hpp"
#include "simulation/combat.hpp"
#include "simulation/logistics.hpp"
#include "simulation/pathfinding.hpp"

#include "render/gl_loader.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ch {

App::~App() {
    shutdown();
}

bool App::init(int width, int height, bool hidden) {
    hidden_mode_ = hidden;
    load_settings(settings_);
    ensure_user_dirs(settings_);
    set_language(settings_.language);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "[SDL] Init failed: %s\n", SDL_GetError());
        return false;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);

    Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (hidden) flags |= SDL_WINDOW_HIDDEN;

    window_ = SDL_CreateWindow("CollapseHex", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               width, height, flags);
    if (!window_) {
        std::fprintf(stderr, "[SDL] CreateWindow failed: %s\n", SDL_GetError());
        return false;
    }

    gl_ctx_ = SDL_GL_CreateContext(window_);
    if (!gl_ctx_) {
        std::fprintf(stderr, "[SDL] GL Context failed: %s\n", SDL_GetError());
        return false;
    }
    SDL_GL_MakeCurrent(window_, gl_ctx_);
    if (!gl::init_loader()) {
        std::fprintf(stderr, "[GL] OpenGL 3.3 Core loader failed\n");
        return false;
    }
    apply_display_settings();

    SDL_GetWindowSize(window_, &win_w_, &win_h_);
    SDL_GL_GetDrawableSize(window_, &fb_w_, &fb_h_);

    if (!world_renderer_.init() || !ui_renderer_.init() || !font_.init()) {
        std::fprintf(stderr, "[App] Renderer initialization failed\n");
        return false;
    }

    if (!hidden) {
        audio_.init();
    }
    audio_.set_volumes(settings_.master_volume, settings_.sfx_volume, settings_.muted);
    sim_.set_mod_manager(&mod_mgr_);
    mod_mgr_.set_project_tile_cb([this](TileId tid, float alt, Vec2& out_px) -> bool {
        if (tid < 0 || tid >= static_cast<TileId>(sim_.state().tiles.size())) return false;
        return cam_.project_to_screen(sim_.state().tiles[static_cast<size_t>(tid)].center, alt,
                                      static_cast<float>(win_w_), static_cast<float>(win_h_), out_px);
    });
    mod_mgr_.set_pick_tile_cb([this](float sx, float sy) -> TileId {
        return cam_.pick_tile({sx, sy}, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
    });
    mod_mgr_.set_measure_text_cb([this](const std::string& text, int sz, bool bold) -> Vec2 {
        return font_.measure_text(text, sz, bold);
    });

    SDL_StartTextInput();
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    ensure_user_dirs(settings_);
    hud_.mod_panels = &mod_mgr_.panels_mut();
    lan_client_.set_mods_install_dir(settings_.mods_dir);
    lan_client_.start_discovery();
    reload_mods();
    sync_paths_to_ui();
    regenerate_world(world_cfg_);
    hud_.scenario_list = list_scenarios(settings_.scenarios_dir);
    hud_.save_list = list_collex_saves(settings_.saves_dir);
    hud_.host_port_text = std::to_string(settings_.default_lan_port);
    cam_.set_zoom_immediate(0.14f);
    return true;
}

void App::apply_display_settings() {
    if (!window_) return;
    SDL_GL_SetSwapInterval(hidden_mode_ ? 0 : (settings_.vsync ? 1 : 0));
    if (!hidden_mode_) {
        SDL_SetWindowFullscreen(window_, settings_.borderless_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    }
    hud_.hud_opacity = settings_.hud_opacity;
}

void App::sync_paths_to_ui() {
    hud_.saves_dir_buf = settings_.saves_dir;
    editor_ui_state_.scen_dir_buf = settings_.scenarios_dir;
    lan_client_.set_mods_install_dir(settings_.mods_dir);
    settings_ui_state_.sync_from_settings(settings_);
}

namespace {

std::string scancode_to_mod_key(SDL_Scancode sc) {
    if (sc == SDL_SCANCODE_GRAVE) return "grave";
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
        return "f" + std::to_string(static_cast<int>(sc - SDL_SCANCODE_F1) + 1);
    }
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        return std::string(1, static_cast<char>('a' + (sc - SDL_SCANCODE_A)));
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) {
        return std::string(1, static_cast<char>('1' + (sc - SDL_SCANCODE_1)));
    }
    if (sc == SDL_SCANCODE_0) return "0";
    return {};
}

const char* app_mode_name(AppMode m) {
    switch (m) {
        case AppMode::Lobby: return "lobby";
        case AppMode::Playing: return "playing";
        case AppMode::Editor: return "editor";
    }
    return "lobby";
}

} // namespace

void App::reload_mods() {
    mod_mgr_.scan_and_load(settings_.mods_dir, settings_.enabled_mods, &sim_.state());
    audio_.stop_all();
    audio_.clear_clips();
    synced_loop_gains_.clear();
    for (const auto& snd : mod_mgr_.all_sounds()) {
        std::string err;
        audio_.load_audio(snd.cue, snd.abs_path, &err);
    }
    const auto& tex_pack = mod_mgr_.merged_texture_pack();
    std::unordered_set<std::string> repeat_ids;
    for (const auto& [_, tid] : tex_pack.biomes) repeat_ids.insert(tid);
    textures_.clear();
    for (const auto& tex : mod_mgr_.all_textures()) {
        std::string err;
        textures_.load_from_file(tex.id, tex.abs_path, repeat_ids.count(tex.id) > 0, &err);
    }
    const auto& theme = mod_mgr_.merged_ui_theme();
    hud_.textures = &textures_;
    hud_.theme = &theme;
    hud_.tex_pack = &tex_pack;
    hud_.has_ui_accent = theme.has_accent;
    hud_.ui_accent = theme.accent;
    hud_.has_ui_panel_tint = theme.has_panel_tint;
    hud_.ui_panel_tint = theme.panel_tint;
    hud_.mod_menu_banner = theme.menu_banner;
    hud_.mod_planets = mod_mgr_.all_planet_presets();
    font_.set_mod_fonts(theme.font_regular_abs, theme.font_bold_abs);
    ui_renderer_.set_theme_override(&theme);
    if (window_) {
        std::string title = "CollapseHex";
        if (!theme.window_title_suffix.empty()) title += " " + theme.window_title_suffix;
        SDL_SetWindowTitle(window_, title.c_str());
    }
    const auto& nd = mod_mgr_.merged_net_defaults();
    if (nd.has_snapshot_hz && lan_host_.is_running()) {
        lan_host_.set_snapshot_hz(nd.snapshot_hz);
    }
    mod_mgr_.set_shaders_allowed(settings_.allow_mod_shaders);
    std::vector<std::string> sh_errs;
    world_renderer_.sync_mod_shaders(mod_mgr_.all_shaders(), sh_errs);
    for (const auto& se : sh_errs) mod_mgr_.push_error(se);
}

void App::sync_mod_audio_and_net() {
    // Reconcile active looping audio cues owned by GameState
    std::unordered_map<std::string, float> want_loops;
    for (const auto& ls : sim_.state().active_loop_sounds) {
        if (!ls.cue.empty()) want_loops[ls.cue] = ls.gain;
    }
    for (auto it = synced_loop_gains_.begin(); it != synced_loop_gains_.end(); ) {
        if (want_loops.find(it->first) == want_loops.end()) {
            audio_.stop(it->first);
            it = synced_loop_gains_.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [cue, gain] : want_loops) {
        auto it = synced_loop_gains_.find(cue);
        if (it == synced_loop_gains_.end() || !audio_.is_playing(cue)) {
            audio_.play(cue, gain, true);
        }
        synced_loop_gains_[cue] = gain;
    }

    // Play newly observed one-shot sound events (synced across LAN via monotonic seq)
    const auto& evs = sim_.state().recent_sound_events;
    if (!evs.empty()) {
        uint32_t max_seq = evs.back().seq;
        if (last_sound_seq_ > max_seq + 100u) last_sound_seq_ = 0;
        for (const auto& ev : evs) {
            if (ev.seq > last_sound_seq_) {
                audio_.play(ev.cue, ev.gain, false);
                last_sound_seq_ = ev.seq;
            }
        }
    }
    if (!sim_.state().pending_sound_cues.empty()) {
        for (const auto& cue : sim_.state().pending_sound_cues) audio_.play(cue);
        sim_.state().pending_sound_cues.clear();
    }

    // Route outbound Lua mod messages & deliver inbound ones
    auto outbound = mod_mgr_.drain_net_outbound();
    for (const auto& msg : outbound) {
        if (lan_host_.is_running()) {
            if (msg.broadcast) lan_host_.send_mod_msg_broadcast(msg.mod_id, msg.tag, msg.payload);
            else if (msg.target_peer != 0) lan_host_.send_mod_msg_to(msg.target_peer, msg.mod_id, msg.tag, msg.payload);
        } else if (is_lan_client_ && msg.to_host) {
            lan_client_.send_mod_msg_to_host(msg.mod_id, msg.tag, msg.payload);
        }
    }
    if (lan_host_.is_running()) {
        for (const auto& in : lan_host_.drain_incoming_mod_msgs()) {
            mod_mgr_.hook_on_net_message(sim_.state(), in.sender_peer_id, in.sender_is_host,
                                         in.mod_id, in.tag, in.payload);
        }
    } else if (is_lan_client_) {
        for (const auto& in : lan_client_.drain_incoming_mod_msgs()) {
            mod_mgr_.hook_on_net_message(sim_.state(), in.sender_peer_id, in.sender_is_host,
                                         in.mod_id, in.tag, in.payload);
        }
    }
}

bool App::try_dispatch_mod_hotkey(SDL_Scancode sc) {
    std::string kn = scancode_to_mod_key(sc);
    if (kn.empty() || kn == "f1" || kn == "f2" || kn == "f3" || kn == "f4" || kn == "f5" || kn == "f10") {
        return false;
    }
    std::unordered_map<std::string, bool> was_visible;
    for (const auto& p : mod_mgr_.panels()) was_visible[p.id] = p.visible;

    mod_mgr_.set_ui_context(hud_.player_nation, hud_.selected_tile);
    if (!mod_mgr_.dispatch_key(sim_.state(), kn)) return false;

    for (auto& p : mod_mgr_.panels_mut()) {
        bool prev = was_visible[p.id];
        if (!prev && p.visible && p.auto_focus_input) {
            for (auto& w : p.widgets) {
                if (w.kind == mods::ModWidgetKind::Input) {
                    hud_.focused_mod_panel_id = p.id;
                    hud_.focused_mod_widget_id = w.id;
                    text_edit_.focus(&w.value, w.value, false);
                    break;
                }
            }
        } else if (prev && !p.visible && hud_.focused_mod_panel_id == p.id) {
            hud_.focused_mod_panel_id.clear();
            hud_.focused_mod_widget_id.clear();
            text_edit_.blur();
        }
    }
    if (sc == SDL_SCANCODE_GRAVE) suppress_next_textinput_ = true;
    return true;
}

bool App::hits_any_modal(Vec2 px) const {
    for (const auto& r : modal_blocked_rects_) {
        if (r.contains(px)) return true;
    }
    return false;
}

void App::handle_settings_action(const SettingsUiAction& sact) {
    if (sact.close) {
        settings_ui_state_.open = false;
        settings_ui_state_.clear_focus();
    }
    if (sact.reset_paths) {
        settings_.saves_dir.clear();
        settings_.scenarios_dir.clear();
        settings_.mods_dir.clear();
        apply_default_dirs(settings_);
        ensure_user_dirs(settings_);
        sync_paths_to_ui();
        show_toast(tr("Paths reset to default", "Пути сброшены по умол."));
    }
    if (sact.toggle_mod) {
        int auto_enabled = 0;
        std::string missing_dep;
        if (sact.mod_new_enabled) {
            const auto& avail = mod_mgr_.available_mods();
            std::vector<std::string> queue{sact.toggle_mod_id};
            std::unordered_set<std::string> seen;
            while (!queue.empty()) {
                std::string cur = queue.back();
                queue.pop_back();
                if (!seen.insert(cur).second) continue;
                for (const auto& m : avail) {
                    if (m.id != cur) continue;
                    for (const auto& dep : m.dependencies) {
                        bool exists = false;
                        for (const auto& am : avail) {
                            if (am.id == dep.id) { exists = true; break; }
                        }
                        if (!exists) {
                            if (missing_dep.empty()) missing_dep = dep.id;
                            continue;
                        }
                        if (!settings_.is_mod_enabled(dep.id)) {
                            settings_.set_mod_enabled(dep.id, true);
                            ++auto_enabled;
                        }
                        queue.push_back(dep.id);
                    }
                    break;
                }
            }
        }
        settings_.set_mod_enabled(sact.toggle_mod_id, sact.mod_new_enabled);
        save_settings(settings_);
        reload_mods();
        if (!missing_dep.empty()) {
            show_toast(std::string(tr("Missing dependency: ", "Не хватает зависимости: ")) + missing_dep);
        } else if (auto_enabled > 0) {
            show_toast(std::string(tr("Mod enabled (+deps: ", "Мод включён (+завис.: ")) + std::to_string(auto_enabled) + ")");
        } else {
            show_toast(sact.mod_new_enabled
                           ? tr("Mod enabled & reloaded", "Мод включён и загружен")
                           : tr("Mod disabled", "Мод отключён"));
        }
    }
    if (sact.reload_mods) {
        reload_mods();
        show_toast(tr("Mods rescanned", "Моды пересканированы"));
    }
    if (sact.language_changed) {
        save_settings(settings_);
        show_toast(tr("Language: English", "Язык: Русский"));
    }
    if (sact.save_and_apply) {
        ensure_user_dirs(settings_);
        apply_display_settings();
        audio_.set_volumes(settings_.master_volume, settings_.sfx_volume, settings_.muted);
        hud_.host_port_text = std::to_string(settings_.default_lan_port);
        sync_paths_to_ui();
        save_settings(settings_);
        hud_.save_list = list_collex_saves(settings_.saves_dir);
        hud_.scenario_list = list_scenarios(settings_.scenarios_dir);
        editor_ui_state_.scenario_files = hud_.scenario_list;
        editor_ui_state_.save_files = hud_.save_list;
        reload_mods();
        settings_ui_state_.open = false;
        show_toast(tr("Settings saved", "Настройки сохранены"));
    }
    if (sact.approve_host_mods) {
        if (!preview_mod_warning_.empty()) {
            preview_mod_warning_.clear();
        } else {
            lan_client_.request_mod_downloads();
        }
    }
    if (sact.cancel_host_mods) {
        if (!preview_mod_warning_.empty()) {
            preview_mod_warning_.clear();
        } else {
            lan_client_.disconnect();
            is_lan_client_ = false;
            show_toast(tr("Disconnected (host mods declined)", "Отключено (моды хоста отклонены)"));
        }
    }
    if (sact.install_mod && !sact.install_mod_path.empty()) {
        mods::ModDescriptor desc;
        std::string err;
        if (mods::install_mod_from_path(sact.install_mod_path, settings_.mods_dir, desc, &err)) {
            settings_.set_mod_enabled(desc.id, true);
            save_settings(settings_);
            settings_ui_state_.install_mod_path_buf.clear();
            reload_mods();
            show_toast(std::string(tr("Installed & enabled: ", "Установлен и включён: ")) + desc.name);
        } else {
            show_toast(std::string(tr("Mod install failed: ", "Ошибка установки: ")) + err);
        }
    }
    if (sact.open_mods_folder) {
        if (!mods::open_folder_in_file_manager(settings_.mods_dir)) {
            show_toast(std::string(tr("Mods folder: ", "Папка модов: ")) + settings_.mods_dir);
        }
    }
    if (sact.uninstall_mod && !sact.uninstall_mod_id.empty()) {
        std::string err;
        settings_.set_mod_enabled(sact.uninstall_mod_id, false);
        if (mods::uninstall_mod(settings_.mods_dir, sact.uninstall_mod_id, &err)) {
            save_settings(settings_);
            reload_mods();
            show_toast(tr("Mod removed", "Мод удалён"));
        } else {
            show_toast(err);
        }
    }
    if (sact.confirm_drop_install && drop_install_pending_) {
        mods::ModDescriptor desc;
        std::string err;
        if (mods::install_mod_from_path(drop_install_path_, settings_.mods_dir, desc, &err)) {
            settings_.set_mod_enabled(desc.id, true);
            save_settings(settings_);
            reload_mods();
            show_toast(std::string(tr("Installed & enabled: ", "Установлен и включён: ")) + desc.name);
        } else {
            show_toast(std::string(tr("Mod install failed: ", "Ошибка установки: ")) + err);
        }
        drop_install_pending_ = false;
        drop_install_path_.clear();
    }
    if (sact.cancel_drop_install) {
        drop_install_pending_ = false;
        drop_install_path_.clear();
    }
}

void App::shutdown() {
    mod_mgr_.unload_all();
    audio_.shutdown();
    lan_host_.stop();
    lan_client_.disconnect();
    lan_client_.stop_discovery();
    if (window_ && gl_ctx_) {
        SDL_GL_MakeCurrent(window_, gl_ctx_);
        font_.shutdown();
        textures_.shutdown();
        ui_renderer_.shutdown();
        world_renderer_.shutdown();
        SDL_GL_DeleteContext(gl_ctx_);
        gl_ctx_ = nullptr;
    }
    if (window_) { SDL_DestroyWindow(window_); window_ = nullptr; }
    TTF_Quit();
    SDL_Quit();
}

void App::sync_world_cfg_from_state() {
    world_cfg_.seed = sim_.state().seed;
    world_cfg_.seed_text = sim_.state().seed_text;
    world_cfg_.freq_n = sim_.state().freq_n;
    world_cfg_.water_fraction = sim_.state().water_fraction;
    world_cfg_.highland_fraction = sim_.state().highland_fraction;
    world_cfg_.neutral_fraction = sim_.state().neutral_fraction;
    world_cfg_.continent_scale = sim_.state().continent_scale;
    world_cfg_.polar_ocean_bias = sim_.state().polar_ocean_bias;
    world_cfg_.deposit_richness_bias = sim_.state().deposit_richness_bias;
    world_cfg_.economy_richness = sim_.state().economy_richness;
    world_cfg_.num_nations = static_cast<int>(sim_.state().nations.size());
    hud_.seed_input_text = world_cfg_.seed_text;
}

static std::string editor_color_to_hex(const Color4& c) {
    int r = clamp_val(static_cast<int>(std::lround(c.r * 255.0f)), 0, 255);
    int g = clamp_val(static_cast<int>(std::lround(c.g * 255.0f)), 0, 255);
    int b = clamp_val(static_cast<int>(std::lround(c.b * 255.0f)), 0, 255);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return buf;
}

static std::string sanitize_stem(std::string s, const char* fallback) {
    if (s.empty()) s = fallback;
    for (char& c : s) {
        if (c == '/' || c == '\\' || c == ':' || c == ' ' || c == '*') c = '_';
    }
    return s;
}

void App::enter_editor_mode(bool keep_current_world, EditorTab initial_tab) {
    if (lan_host_.is_running()) {
        // Keep LAN room alive while host visits Editor so clients see live host status!
        enter_editor_from_lan_ = true;
        lan_host_.set_host_status(tr("In World Editor", "В Редакторе миров"));
        lan_host_.broadcast_lobby(sim_, false, world_cfg_);
    } else {
        enter_editor_from_lan_ = false;
    }
    if (lan_client_.is_connected()) {
        lan_client_.disconnect();
        is_lan_client_ = false;
    }
    if (!keep_current_world) {
        editor_.init_blank_plains(sim_.state(), world_cfg_.freq_n);
    }
    sim_.state().scenario_meta.is_scenario = true;
    if (sim_.state().scenario_meta.name.empty()) {
        sim_.state().scenario_meta.name = tr("New Scenario", "Новый сценарий");
    }
    if (sim_.state().scenario_meta.author.empty()) {
        sim_.state().scenario_meta.author = tr("Player", "Игрок");
    }
    editor_.clear_history();
    editor_.tab = initial_tab;
    editor_.template_freq_n = sim_.state().freq_n;
    if (!sim_.state().find_nation(editor_.selected_nation) && !sim_.state().nations.empty()) {
        editor_.selected_nation = sim_.state().nations.front().id;
    }
    if (const auto* n = sim_.state().find_nation(editor_.selected_nation)) {
        editor_ui_state_.nat_hex_text = editor_color_to_hex(n->color);
    }
    editor_ui_state_.rand_cfg = world_cfg_;
    editor_ui_state_.gen_seed_text = world_cfg_.seed_text.empty() ? std::to_string(world_cfg_.seed) : world_cfg_.seed_text;
    editor_ui_state_.scenario_files = list_scenarios(settings_.scenarios_dir);
    editor_ui_state_.save_files = list_collex_saves(settings_.saves_dir);
    editor_ui_state_.scen_dir_buf = settings_.scenarios_dir;
    editor_ui_state_.show_save_load = false;
    editor_ui_state_.clear_text_focus();
    editor_painting_ = false;
    editor_last_painted_tile_ = kInvalidTile;

    clear_transient_overlays();
    hud_.mode = AppMode::Editor;
    hud_.show_stats = false;
    hud_.show_diplomacy = false;
    hud_.show_save_modal = false;
    hud_.show_comp_menu = false;
    hud_.editing_name = false;
    hud_.editing_ip = false;
    hud_.editing_save_name = false;
    hud_.editing_seed = false;
    world_renderer_.rebuild_static_mesh(sim_.state());
}

void App::load_scenario_into_lobby(const std::string& path) {
    GameState loaded;
    std::string err;
    if (!load_scenario_file(path, loaded, &err)) {
        show_toast("Ошибка загрузки сценария: " + err);
        return;
    }
    sim_.state() = std::move(loaded);
    ai_.reset();
    editor_.refresh_topology(sim_.state());
    sim_.refresh_stats_only();
    sync_world_cfg_from_state();

    hud_.map_source = MapSource::CustomScenario;
    hud_.selected_scenario_path = path;
    hud_.nation_list_scroll = 0;
    NationId pick = 0;
    for (const auto& n : sim_.state().nations) {
        if (n.playable) { pick = n.id; break; }
    }
    if (pick == 0 && !sim_.state().nations.empty()) pick = sim_.state().nations.front().id;
    hud_.player_nation = pick;

    lan_host_.set_custom_scenario(true, sim_.state().scenario_meta.name);
    lan_host_.set_host_nation(hud_.player_nation);
    lan_host_.reassign_clients_after_regen(sim_);
    lan_host_.sync_nation_controllers(sim_);
    if (lan_host_.is_running()) {
        lan_host_.broadcast_lobby(sim_, false, world_cfg_);
        lan_host_.broadcast_lobby_world(sim_);
    }

    world_renderer_.rebuild_static_mesh(sim_.state());
    hud_.selected_tile = kInvalidTile;
    hud_.selected_divisions.clear();
    hud_.selected_ships.clear();
    hud_.inspect_tile_override = false;
    sync_custom_nation_fields();
    focus_on_nation(hud_.player_nation);
    show_toast("Сценарий загружен: " + sim_.state().scenario_meta.name);
}

void App::load_save_into_lobby(const std::string& path) {
    GameState loaded;
    NationId loaded_nation = 1;
    std::string err;
    if (!load_collex_file(path, loaded, loaded_nation, &err)) {
        show_toast(std::string(tr("Failed to load save: ", "Ошибка загрузки сохранения: ")) + err);
        return;
    }
    sim_.state() = std::move(loaded);
    ai_.reset();
    sim_.refresh_stats_only();
    // Reset saved match controllers so Lobby seats can be freshly picked by Host & LAN clients
    for (auto& n : sim_.state().nations) {
        n.controller = ControllerType::AI;
        n.controller_peer_id = kPeerAi;
        n.disconnected_human = false;
        n.alive = (n.tile_count > 0);
    }
    sync_world_cfg_from_state();

    hud_.map_source = MapSource::SavedMatch;
    hud_.selected_save_path = path;
    hud_.show_save_modal = false;
    hud_.nation_list_scroll = 0;

    NationId pick = 0;
    if (const Nation* ln = sim_.state().find_nation(loaded_nation)) {
        if (ln->alive && ln->playable) pick = ln->id;
    }
    if (pick == 0) {
        for (const auto& n : sim_.state().nations) {
            if (n.alive && n.playable) { pick = n.id; break; }
        }
    }
    if (pick == 0) {
        for (const auto& n : sim_.state().nations) {
            if (n.alive) { pick = n.id; break; }
        }
    }
    hud_.player_nation = pick;

    std::string stem = std::filesystem::path(path).stem().string();
    lan_host_.set_custom_scenario(true, std::string(tr("Saved Match: ", "Матч: ")) + stem);
    lan_host_.set_host_nation(hud_.player_nation);
    lan_host_.reassign_clients_after_regen(sim_);
    lan_host_.sync_nation_controllers(sim_);
    if (lan_host_.is_running()) {
        lan_host_.broadcast_lobby(sim_, false, world_cfg_);
        lan_host_.broadcast_lobby_world(sim_);
    }

    world_renderer_.rebuild_static_mesh(sim_.state());
    clear_transient_overlays();
    sync_custom_nation_fields();
    if (!hud_.is_spectator && hud_.player_nation != 0) focus_on_nation(hud_.player_nation);
    hud_.mode = AppMode::Lobby;
    show_toast(std::string(tr("Loaded match as map: ", "Матч загружен как карта: ")) + stem);
}

bool App::resolve_active_text_field(std::string*& out_str, TextInputSpec& out_spec) {
    out_str = nullptr;
    out_spec = TextInputSpec{};
    if (settings_ui_state_.open) {
        if (settings_ui_state_.editing_field == 1) {
            out_str = &settings_ui_state_.saves_dir_buf;
            out_spec.max_bytes = 200;
            return true;
        }
        if (settings_ui_state_.editing_field == 2) {
            out_str = &settings_ui_state_.scenarios_dir_buf;
            out_spec.max_bytes = 200;
            return true;
        }
        if (settings_ui_state_.editing_field == 3) {
            out_str = &settings_ui_state_.mods_dir_buf;
            out_spec.max_bytes = 200;
            return true;
        }
        if (settings_ui_state_.editing_field == 4) {
            out_str = &settings_ui_state_.lan_port_buf;
            out_spec.max_bytes = 5;
            out_spec.digits_only = true;
            return true;
        }
        if (settings_ui_state_.editing_field == 5) {
            out_str = &settings_ui_state_.install_mod_path_buf;
            out_spec.max_bytes = 240;
            return true;
        }
        return false;
    }
    if (hud_.mode == AppMode::Editor) {
        if (editor_ui_state_.editing_scen_name) {
            out_str = &sim_.state().scenario_meta.name; out_spec.max_bytes = 48; return true;
        }
        if (editor_ui_state_.editing_scen_author) {
            out_str = &sim_.state().scenario_meta.author; out_spec.max_bytes = 32; return true;
        }
        if (editor_ui_state_.editing_scen_desc) {
            out_str = &sim_.state().scenario_meta.description; out_spec.max_bytes = 96; return true;
        }
        if (editor_ui_state_.editing_scen_file) {
            out_str = &editor_ui_state_.scen_file_text; out_spec.max_bytes = 32; return true;
        }
        if (editor_ui_state_.editing_scen_dir) {
            out_str = &editor_ui_state_.scen_dir_buf; out_spec.max_bytes = 200; return true;
        }
        if (editor_ui_state_.editing_nat_name) {
            if (auto* n = sim_.state().find_nation(editor_.selected_nation)) {
                out_str = &n->name; out_spec.max_bytes = 36; return true;
            }
            return false;
        }
        if (editor_ui_state_.editing_nat_hex) {
            out_str = &editor_ui_state_.nat_hex_text; out_spec.max_bytes = 7; return true;
        }
        if (editor_ui_state_.editing_gen_seed) {
            out_str = &editor_ui_state_.gen_seed_text; out_spec.max_bytes = 28; return true;
        }
        return false;
    }
    if (hud_.editing_name) { out_str = &hud_.custom_name; out_spec.max_bytes = 36; return true; }
    if (hud_.editing_ip) { out_str = &hud_.join_ip_text; out_spec.max_bytes = 64; return true; }
    if (hud_.editing_save_name) { out_str = &hud_.save_name_text; out_spec.max_bytes = 32; return true; }
    if (hud_.editing_saves_dir) { out_str = &hud_.saves_dir_buf; out_spec.max_bytes = 200; return true; }
    if (hud_.editing_seed) { out_str = &hud_.seed_input_text; out_spec.max_bytes = 28; return true; }
    if (hud_.editing_room_name) { out_str = &hud_.room_name_text; out_spec.max_bytes = 40; return true; }
    if (hud_.editing_host_port) { out_str = &hud_.host_port_text; out_spec.max_bytes = 5; out_spec.digits_only = true; return true; }
    if (hud_.editing_host_password) { out_str = &hud_.host_password_text; out_spec.max_bytes = 32; out_spec.password = true; return true; }
    if (hud_.editing_join_password) { out_str = &hud_.join_password_text; out_spec.max_bytes = 32; out_spec.password = true; return true; }
    if (!hud_.focused_mod_panel_id.empty()) {
        if (auto* p = mod_mgr_.find_panel(hud_.focused_mod_panel_id)) {
            for (auto& w : p->widgets) {
                if (w.kind == mods::ModWidgetKind::Input && w.id == hud_.focused_mod_widget_id) {
                    out_str = &w.value;
                    out_spec.max_bytes = 180;
                    return true;
                }
            }
        }
    }
    return false;
}

bool App::is_tile_eligible_for_territory_mode(TileId tid) const {
    if (tid < 0 || tid >= static_cast<TileId>(sim_.state().tiles.size())) return false;
    const TileState& ts = sim_.state().tiles[tid];
    if (ts.biome == Biome::Water) return false;
    if (hud_.targeting == TargetingMode::SelectTerritoryOffer) {
        return ts.owner == hud_.player_nation;
    }
    if (hud_.targeting == TargetingMode::SelectTerritoryRequest ||
        hud_.targeting == TargetingMode::SelectTerritoryUltimatum) {
        return ts.owner == hud_.territory_target_nation;
    }
    return false;
}

void App::apply_territory_box_select(Vec2 p0, Vec2 p1, bool remove) {
    float x0 = std::min(p0.x, p1.x), x1 = std::max(p0.x, p1.x);
    float y0 = std::min(p0.y, p1.y), y1 = std::max(p0.y, p1.y);
    float vw = static_cast<float>(win_w_), vh = static_cast<float>(win_h_);
    for (const auto& t : sim_.state().tiles) {
        if (!is_tile_eligible_for_territory_mode(t.id)) continue;
        float alt = (t.biome == Biome::Highlands) ? 0.52f : 0.20f;
        Vec2 sp;
        if (!cam_.project_to_screen(t.center, alt, vw, vh, sp)) continue;
        if (sp.x >= x0 && sp.x <= x1 && sp.y >= y0 && sp.y <= y1) {
            auto it = std::find(hud_.territory_selected_tiles.begin(), hud_.territory_selected_tiles.end(), t.id);
            if (remove) {
                if (it != hud_.territory_selected_tiles.end()) hud_.territory_selected_tiles.erase(it);
            } else {
                if (it == hud_.territory_selected_tiles.end() && hud_.territory_selected_tiles.size() < 128) {
                    hud_.territory_selected_tiles.push_back(t.id);
                }
            }
        }
    }
}

void App::focus_on_tiles(const std::vector<TileId>& tiles) {
    Vec3 sum{0, 0, 0};
    int cnt = 0;
    for (TileId tid : tiles) {
        if (tid >= 0 && tid < static_cast<TileId>(sim_.state().tiles.size())) {
            sum = sum + sim_.state().tiles[tid].center;
            ++cnt;
        }
    }
    if (cnt > 0 && sum.len_sq() > 1e-6f) {
        cam_.focus_on(sum.normalized());
    }
}

void App::apply_editor_map_click(TileId tile, const Vec3& hit_pt, bool is_rmb, bool is_drag) {
    if (tile < 0 || tile >= static_cast<TileId>(sim_.state().tiles.size())) return;
    auto& st = sim_.state();
    editor_.selected_tile = tile;

    if (is_rmb) {
        if (editor_.tab == EditorTab::Terrain) {
            auto prev = editor_.terrain_tool;
            editor_.terrain_tool = TerrainTool::Water;
            if (!is_drag) editor_.begin_stroke(st);
            editor_.apply_terrain_paint(st, tile, hit_pt);
            editor_.terrain_tool = prev;
        } else if (editor_.tab == EditorTab::Nations) {
            if (!is_drag) editor_.begin_stroke(st);
            auto prev = editor_.border_tool;
            editor_.border_tool = BorderTool::EraseNeutral;
            editor_.apply_border_paint(st, tile);
            editor_.border_tool = prev;
        } else if (editor_.tab == EditorTab::Buildings) {
            if (!is_drag) {
                if (editor_.remove_building(st, tile, editor_.selected_slot)) {
                    show_toast("Постройка удалена");
                }
            }
        } else if (editor_.tab == EditorTab::Units) {
            if (!is_drag) {
                if (editor_.erase_units_on_tile(st, tile)) {
                    show_toast("Юниты на гексе удалены");
                }
            }
        } else if (editor_.tab == EditorTab::Diplomacy && !is_drag) {
            NationId ow = st.tiles[tile].owner;
            if (ow != kNeutralNation && ow != editor_.diplo_a) editor_.diplo_b = ow;
        }
        return;
    }

    // LMB
    if (!is_drag && editor_.brush_mode == EditorBrushMode::Eyedropper) {
        if (editor_.apply_eyedropper(st, tile)) {
            if (const auto* n = st.find_nation(editor_.selected_nation)) {
                editor_ui_state_.nat_hex_text = editor_color_to_hex(n->color);
            }
            show_toast("Пипетка скопировала свойства гекса");
        }
        return;
    }

    if (editor_.tab == EditorTab::Terrain) {
        if (!is_drag) editor_.begin_stroke(st);
        editor_.apply_terrain_paint(st, tile, hit_pt);
    } else if (editor_.tab == EditorTab::Nations) {
        if (!is_drag) editor_.begin_stroke(st);
        editor_.apply_border_paint(st, tile);
    } else if (editor_.tab == EditorTab::Buildings) {
        // Click selects hex cleanly for editing its 3 slots in the side panel
        editor_.selected_tile = tile;
    } else if (editor_.tab == EditorTab::Units && !is_drag) {
        if (editor_.unit_tool == UnitTool::Division) {
            if (!editor_.place_division(st, tile, editor_.selected_nation, editor_.div_light, editor_.div_heavy)) {
                show_toast("Выберите сухопутный гекс и страну");
            }
        } else if (editor_.unit_tool == UnitTool::Ship) {
            if (!editor_.place_ship(st, tile, editor_.selected_nation, editor_.ship_type)) {
                show_toast("Корабль можно ставить только на водный гекс");
            }
        } else if (editor_.unit_tool == UnitTool::Aircraft) {
            if (!editor_.place_aircraft(st, tile, editor_.selected_nation, editor_.air_type)) {
                show_toast("Нужен гекс страны с Аэропортом (<5 самолётов)");
            }
        } else if (editor_.unit_tool == UnitTool::Erase) {
            editor_.erase_units_on_tile(st, tile);
        }
    } else if (editor_.tab == EditorTab::Diplomacy && !is_drag) {
        NationId ow = st.tiles[tile].owner;
        if (ow != kNeutralNation) {
            if (editor_.diplo_a == 0 || ow == editor_.diplo_b) editor_.diplo_a = ow;
            else editor_.diplo_b = ow;
        }
    }
}

void App::handle_editor_action(const EditorUiAction& act) {
    auto& st = sim_.state();
    if (act.toast) show_toast(act.toast_msg);
    if (act.toggle_3d2d) {
        cam_.set_zoom_immediate(cam_.zoom() > 0.5f ? 0.14f : 0.88f);
    }
    if (act.undo) {
        if (editor_.undo(st)) {
            sync_world_cfg_from_state();
            if (const auto* n = st.find_nation(editor_.selected_nation)) {
                editor_ui_state_.nat_hex_text = editor_color_to_hex(n->color);
            }
            show_toast("Отмена действия");
        }
    }
    if (act.redo) {
        if (editor_.redo(st)) {
            sync_world_cfg_from_state();
            if (const auto* n = st.find_nation(editor_.selected_nation)) {
                editor_ui_state_.nat_hex_text = editor_color_to_hex(n->color);
            }
            show_toast("Повтор действия");
        }
    }
    if (act.apply_scenarios_dir && !act.new_scenarios_dir.empty()) {
        settings_.scenarios_dir = act.new_scenarios_dir;
        ensure_user_dirs(settings_);
        save_settings(settings_);
        sync_paths_to_ui();
        editor_ui_state_.scenario_files = list_scenarios(settings_.scenarios_dir);
        hud_.scenario_list = editor_ui_state_.scenario_files;
        show_toast(tr("Scenarios path updated", "Путь сценариев обновлён"));
    }
    if (act.refresh_files) {
        editor_ui_state_.scenario_files = list_scenarios(settings_.scenarios_dir);
        editor_ui_state_.save_files = list_collex_saves(settings_.saves_dir);
    }
    if (act.init_blank_ocean) {
        editor_.init_blank_ocean(st, act.template_freq_n);
        sync_world_cfg_from_state();
        show_toast("Создан чистый океан");
    }
    if (act.init_blank_plains) {
        editor_.init_blank_plains(st, act.template_freq_n);
        sync_world_cfg_from_state();
        show_toast("Создана чистая равнина");
    }
    if (act.init_random) {
        editor_ui_state_.rand_cfg.freq_n = editor_.template_freq_n;
        editor_ui_state_.rand_cfg.seed_text = editor_ui_state_.gen_seed_text.empty()
                                            ? std::to_string(editor_ui_state_.rand_cfg.seed)
                                            : editor_ui_state_.gen_seed_text;
        editor_ui_state_.rand_cfg.seed = parse_or_hash_seed(editor_ui_state_.rand_cfg.seed_text);
        editor_.init_from_random(st, editor_ui_state_.rand_cfg);
        world_cfg_ = editor_ui_state_.rand_cfg;
        sync_world_cfg_from_state();
        if (const auto* n = st.find_nation(editor_.selected_nation)) {
            editor_ui_state_.nat_hex_text = editor_color_to_hex(n->color);
        }
        show_toast("Создана новая планета");
    }
    if (act.add_nation) {
        static const uint32_t kNewColors[8] = {
            0x3B82F6, 0xEF4444, 0x10B981, 0xF59E0B,
            0x8B5CF6, 0xEC4899, 0x06B6D4, 0x84CC16
        };
        size_t idx = st.nations.size();
        Color4 c = Color4::from_hex(kNewColors[idx % 8]);
        NationId nid = editor_.add_nation(st, "Страна " + std::to_string(idx + 1), c);
        editor_ui_state_.nat_hex_text = editor_color_to_hex(c);
        show_toast("Добавлена страна #" + std::to_string(nid));
    }
    if (act.remove_nation) {
        if (editor_.remove_nation(st, act.target_nation)) {
            if (const auto* n = st.find_nation(editor_.selected_nation)) {
                editor_ui_state_.nat_hex_text = editor_color_to_hex(n->color);
            }
            show_toast("Страна удалена");
        }
    }
    if (act.clear_nation_territory) {
        editor_.clear_nation_territory(st, act.target_nation);
        show_toast("Территории страны очищены");
    }
    if (act.clear_all_borders) {
        editor_.clear_all_borders(st);
        show_toast("Все границы сброшены");
    }
    if (act.grant_default_kit_nation) {
        editor_.begin_stroke(st);
        if (editor_.apply_default_starter_kit(st, editor_.selected_nation)) {
            show_toast("Выдан набор по умолчанию (здания + 2x18 див.)");
        } else {
            show_toast("У выбранной страны нет сухопутных гексов или набор уже выдан");
        }
    }
    if (act.grant_default_kit_all) {
        editor_.begin_stroke(st);
        if (editor_.apply_default_starter_kit(st, 0)) {
            show_toast("Набор по умолчанию выдан странам с территорией");
        } else {
            show_toast("Нет стран с территорией для выдачи набора");
        }
    }
    if (act.place_building) {
        if (editor_.place_building(st, editor_.selected_tile, act.target_slot, act.building_type)) {
            show_toast(std::string("Размещено: ") + get_building_def(act.building_type).name);
        } else {
            show_toast("Нельзя разместить здесь (нужен свой гекс / берег для Морпорта)");
        }
    }
    if (act.remove_building) {
        editor_.remove_building(st, editor_.selected_tile, act.target_slot);
    }
    if (act.warhead_delta != 0) {
        editor_.adjust_silo_warheads(st, editor_.selected_tile, act.target_slot, act.warhead_delta);
    }
    if (act.save_scenario) {
        std::string stem = sanitize_stem(act.save_filename, "custom_world");
        std::string path = (std::filesystem::path(settings_.scenarios_dir) / (stem + ".collexmap")).generic_string();
        auto val = editor_.validate_scenario(st);
        std::string err;
        if (save_scenario_file(path, st, &err)) {
            editor_ui_state_.scenario_files = list_scenarios(settings_.scenarios_dir);
            hud_.scenario_list = editor_ui_state_.scenario_files;
            hud_.selected_scenario_path = path;
            if (val.has_warnings) {
                show_toast("Черновик сохранён (" + path + "): " + val.warnings.front(), 3.6f);
            } else {
                show_toast("Сценарий сохранён: " + path, 3.0f);
            }
        } else {
            show_toast("Ошибка сохранения: " + err);
        }
    }
    if (act.load_scenario) {
        GameState loaded;
        std::string err;
        if (load_scenario_file(act.load_path, loaded, &err)) {
            st = std::move(loaded);
            editor_.refresh_topology(st);
            editor_.clear_history();
            sync_world_cfg_from_state();
            if (!st.nations.empty()) {
                editor_.selected_nation = st.nations.front().id;
                editor_ui_state_.nat_hex_text = editor_color_to_hex(st.nations.front().color);
            }
            editor_ui_state_.show_save_load = false;
            hud_.selected_scenario_path = act.load_path;
            world_renderer_.rebuild_static_mesh(st);
            show_toast("Открыт сценарий: " + st.scenario_meta.name);
        } else {
            show_toast("Ошибка открытия: " + err);
        }
    }
    if (act.import_save) {
        GameState loaded;
        NationId ln = 1;
        std::string err;
        if (load_collex_file(act.import_path, loaded, ln, &err)) {
            std::string stem = std::filesystem::path(act.import_path).stem().string();
            editor_.convert_save_to_scenario(loaded, "Карта из " + stem);
            st = std::move(loaded);
            editor_.refresh_topology(st);
            editor_.clear_history();
            sync_world_cfg_from_state();
            if (!st.nations.empty()) {
                editor_.selected_nation = st.nations.front().id;
                editor_ui_state_.nat_hex_text = editor_color_to_hex(st.nations.front().color);
            }
            editor_ui_state_.show_save_load = false;
            world_renderer_.rebuild_static_mesh(st);
            show_toast("Сохранение импортировано в сценарий");
        } else {
            show_toast("Ошибка импорта: " + err);
        }
    }
    if (act.test_play) {
        if (st.nations.empty()) {
            show_toast("Добавьте хотя бы 1 страну во вкладке «Страны»", 3.2f);
            return;
        }
        auto val = editor_.validate_scenario(st);
        editor_draft_backup_ = st;
        launched_from_editor_ = true;

        NationId p_nat = 0;
        for (const auto& n : st.nations) {
            if (n.playable) { p_nat = n.id; break; }
        }
        if (p_nat == 0) p_nat = st.nations.front().id;

        editor_.prepare_for_play(st, p_nat);
        sim_.refresh_stats_only();
        ai_.reset();
        sync_world_cfg_from_state();
        world_renderer_.rebuild_static_mesh(st);

        hud_.player_nation = p_nat;
        hud_.mode = AppMode::Playing;
        hud_.paused = false;
        last_sound_seq_ = 0;
        mod_mgr_.hook_on_match_start(sim_.state());
        hud_.selected_tile = kInvalidTile;
        hud_.selected_divisions.clear();
        hud_.selected_ships.clear();
        hud_.inspect_tile_override = false;
        hud_.targeting = TargetingMode::None;
        sync_custom_nation_fields();
        focus_on_nation(p_nat);
        cam_.set_zoom_immediate(0.68f);

        if (val.has_warnings) {
            show_toast("Тест запущен (предупр.: " + val.warnings.front() + ")", 3.8f);
        } else {
            show_toast("Тест сценария запущен (выход вернёт черновик)");
        }
    }
    if (act.return_to_lobby) {
        launched_from_editor_ = false;
        clear_transient_overlays();
        st.vfx_events.clear();
        st.missiles.clear();
        hud_.mode = AppMode::Lobby;
        hud_.paused = false;
        hud_.scenario_list = list_scenarios(settings_.scenarios_dir);
        hud_.save_list = list_collex_saves(settings_.saves_dir);
        editor_ui_state_.clear_text_focus();
        sync_world_cfg_from_state();
        if (!st.nations.empty()) {
            if (!st.find_nation(hud_.player_nation)) hud_.player_nation = st.nations.front().id;
            sync_custom_nation_fields();
            focus_on_nation(hud_.player_nation);
        }
        cam_.set_zoom_immediate(0.14f);
        world_renderer_.rebuild_static_mesh(st);
        if (enter_editor_from_lan_ && lan_host_.is_running()) {
            enter_editor_from_lan_ = false;
            hud_.lobby_tab = LobbyTab::HostLan;
            hud_.lobby_right_tab = 0;
            hud_.map_source = MapSource::CustomScenario;
            lan_host_.set_custom_scenario(true, st.scenario_meta.name);
            lan_host_.set_host_status(tr("In Lobby", "В лобби"));
            lan_host_.reassign_clients_after_regen(sim_);
            lan_host_.sync_nation_controllers(sim_);
            lan_host_.broadcast_lobby(sim_, false, world_cfg_);
            lan_host_.broadcast_lobby_world(sim_);
        }
    }
}

void App::regenerate_world(const WorldGenConfig& cfg) {
    world_cfg_ = cfg;
    if (world_cfg_.seed_text.empty()) world_cfg_.seed_text = std::to_string(world_cfg_.seed);
    int mx_nat = max_nations_for_world(world_cfg_.freq_n, world_cfg_.water_fraction);
    world_cfg_.num_nations = (mx_nat == 0) ? 0 : clamp_val(world_cfg_.num_nations, 0, mx_nat);
    NationId start_nat = hud_.is_spectator ? kNeutralNation : hud_.player_nation;
    ScenarioRules keep_rules = (hud_.mode == AppMode::Lobby) ? sim_.state().rules : ScenarioRules{};
    sim_.new_game(world_cfg_, start_nat);
    if (hud_.mode == AppMode::Lobby) sim_.state().rules = keep_rules;
    if (hud_.is_spectator) {
        hud_.player_nation = kNeutralNation;
        lan_host_.set_host_spectator(true);
        lan_host_.set_host_nation(kNeutralNation);
    } else {
        if (!sim_.state().find_nation(hud_.player_nation) && !sim_.state().nations.empty()) {
            hud_.player_nation = sim_.state().nations.front().id;
        }
        lan_host_.set_host_spectator(false);
        lan_host_.set_host_nation(hud_.player_nation);
    }
    world_cfg_.num_nations = static_cast<int>(sim_.state().nations.size());
    hud_.seed_input_text = world_cfg_.seed_text;
    hud_.nation_list_scroll = 0;

    lan_host_.reassign_clients_after_regen(sim_);
    lan_host_.sync_nation_controllers(sim_);
    if (lan_host_.is_running()) {
        lan_host_.broadcast_lobby(sim_, hud_.mode == AppMode::Playing, world_cfg_);
        if (hud_.mode != AppMode::Playing) {
            lan_host_.broadcast_lobby_world(sim_);
        }
    }

    world_renderer_.rebuild_static_mesh(sim_.state());
    hud_.selected_tile = kInvalidTile;
    hud_.selected_divisions.clear();
    hud_.selected_ships.clear();
    hud_.inspect_tile_override = false;
    hud_.targeting = TargetingMode::None;
    sync_custom_nation_fields();
    if (!hud_.is_spectator) focus_on_nation(hud_.player_nation);
}

void App::set_host_nation(NationId nid) {
    if (!sim_.state().find_nation(nid)) return;
    if (lan_host_.is_nation_taken_by_client(nid)) {
        show_toast("Страна занята игроком LAN");
        return;
    }
    hud_.player_nation = nid;
    lan_host_.set_host_nation(nid);
    lan_host_.sync_nation_controllers(sim_);
    sync_custom_nation_fields();
    focus_on_nation(hud_.player_nation);
    if (lan_host_.is_running()) {
        lan_host_.broadcast_lobby(sim_, hud_.mode == AppMode::Playing, world_cfg_);
    }
}

void App::sync_custom_nation_fields() {
    if (const auto* n = sim_.state().find_nation(hud_.player_nation)) {
        hud_.custom_name = n->name;
        hud_.custom_color = n->color;
    }
}

void App::focus_on_nation(NationId nid) {
    if (const auto* n = sim_.state().find_nation(nid)) {
        if (n->capital_tile >= 0 && n->capital_tile < static_cast<TileId>(sim_.state().tiles.size())) {
            cam_.focus_on(sim_.state().tiles[n->capital_tile].center);
        }
    }
}

void App::show_toast(const std::string& msg, float dur) {
    hud_.status_toast = msg;
    hud_.toast_timer = dur;
}

void App::clear_transient_overlays() {
    frontline_dragging_ = false;
    frontline_tiles_.clear();
    waypoint_dragging_ = false;
    waypoint_drag_tiles_.clear();
    box_dragging_ = false;
    lmb_down_on_map_ = false;
    rmb_down_on_map_ = false;
    rmb_box_dragging_ = false;
    hud_.targeting = TargetingMode::None;
    hud_.recruit_mode = RecruitMode::None;
    hud_.dismissed_war_alerts.clear();
    hud_.territory_selected_tiles.clear();
    hud_.preview_proposal_tiles.clear();
    hud_.selected_divisions.clear();
    hud_.selected_ships.clear();
    hud_.selected_tile = kInvalidTile;
    hud_.inspect_tile_override = false;
    hud_.show_comp_menu = false;
}

bool App::dispatch_command(const GameCommand& cmd) {
    if (hud_.is_spectator || hud_.player_nation == kNeutralNation) return false;
    if (is_lan_client_ && lan_client_.is_connected()) {
        lan_client_.send_command(cmd);
        return true;
    }
    bool ok = sim_.apply_command(cmd, hud_.player_nation);
    if (ok && cmd.type == CommandType::CustomizeNation &&
        hud_.mode == AppMode::Lobby && lan_host_.is_running()) {
        lan_host_.broadcast_lobby(sim_, false, world_cfg_);
    }
    return ok;
}

NavalUnitId App::pick_friendly_ship_px(Vec2 mouse_px, TileId /*picked_tile*/) const {
    // STRICT hit-test against exact rendered ship badges so clicking empty water selects the water hex!
    NavalUnitId best_id = 0;
    float best_d2 = 1e9f;
    for (const auto& sh : world_renderer_.last_ship_hits()) {
        if (!sh.friendly) continue;
        Rect hit{sh.rect.x - 2.0f, sh.rect.y - 2.0f, sh.rect.w + 4.0f, sh.rect.h + 4.0f};
        if (hit.contains(mouse_px)) {
            Vec2 c{sh.rect.x + sh.rect.w * 0.5f, sh.rect.y + sh.rect.h * 0.5f};
            float d2 = (mouse_px - c).len_sq();
            if (d2 < best_d2) { best_d2 = d2; best_id = sh.ship_id; }
        }
    }
    return best_id;
}

bool App::pick_airport_pill_px(Vec2 mouse_px, TileId& out_tile, int& out_slot) const {
    if (cam_.zoom() <= 0.50f || hud_.is_spectator) return false;
    float vw = static_cast<float>(win_w_);
    float vh = static_cast<float>(win_h_);
    for (const auto& t : sim_.state().tiles) {
        if (t.biome == Biome::Water || t.owner != hud_.player_nation) continue;
        int ap_slot = -1;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].type == BuildingType::Airport && t.slots[s].operational) { ap_slot = s; break; }
        }
        if (ap_slot < 0) continue;
        int air_cnt = 0;
        for (const auto& a : sim_.state().air_units) {
            if (a.state != AirState::Destroyed && a.home_tile == t.id) ++air_cnt;
        }
        if (air_cnt <= 0) continue;
        float alt = (t.biome == Biome::Highlands) ? 0.65f : 0.35f;
        Vec2 px;
        if (!cam_.project_to_screen(t.center, alt, vw, vh, px)) continue;
        Rect ap{px.x - 30.0f, px.y + 7.0f, 34.0f, 19.0f};
        if (ap.contains(mouse_px)) {
            out_tile = t.id;
            out_slot = ap_slot;
            return true;
        }
    }
    return false;
}

DivisionId App::pick_friendly_division_px(Vec2 mouse_px, TileId /*picked_tile*/) const {
    // STRICT hit-test against exact rendered division pills (and cluster pills for Ctrl+RMB rally-merge)
    DivisionId best_id = 0;
    float best_d2 = 1e9f;
    for (const auto& dh : world_renderer_.last_div_hits()) {
        if (!dh.friendly) continue;
        Rect hit{dh.rect.x - 2.0f, dh.rect.y - 2.0f, dh.rect.w + 4.0f, dh.rect.h + 4.0f};
        if (hit.contains(mouse_px)) {
            Vec2 c{dh.rect.x + dh.rect.w * 0.5f, dh.rect.y + dh.rect.h * 0.5f};
            float d2 = (mouse_px - c).len_sq();
            if (d2 < best_d2) { best_d2 = d2; best_id = dh.div_id; }
        }
    }
    if (best_id != 0) return best_id;
    for (const auto& ch : world_renderer_.last_cluster_hits()) {
        if (!ch.friendly_div_ids.empty() && ch.rect.contains(mouse_px)) {
            return ch.friendly_div_ids.front();
        }
    }
    return 0;
}

void App::select_all_ships_on_screen_same_type(NavalUnitId ref_ship_id) {
    const NavalUnit* ref = sim_.state().find_naval(ref_ship_id);
    if (!ref) return;
    float vw = static_cast<float>(win_w_);
    float vh = static_cast<float>(win_h_);
    hud_.selected_ships.clear();
    for (const auto& s : sim_.state().naval_units) {
        if (s.owner != hud_.player_nation || s.hp <= 0.0f || s.type != ref->type || s.current_tile < 0) continue;
        Vec2 px;
        if (!cam_.project_to_screen(compute_ship_sphere_pos(sim_.state(), s), 0.25f, vw, vh, px)) continue;
        if (px.x >= 0.0f && px.x <= vw && px.y >= 0.0f && px.y <= vh) {
            hud_.selected_ships.push_back(s.id);
        }
    }
    if (!hud_.selected_ships.empty()) {
        show_toast(std::string("Выбран флот: ") + naval_unit_name(ref->type) + " (" + std::to_string(hud_.selected_ships.size()) + ")");
    }
}

void App::select_all_on_screen_same_type(DivisionId ref_div_id) {
    const Division* ref = sim_.state().find_division(ref_div_id);
    if (!ref) return;
    auto classify = [](const Division& d) -> int {
        bool has_l = d.displayed_light() > 0;
        bool has_h = d.displayed_heavy() > 0;
        if (has_l && has_h) return 2; // mixed
        if (has_h) return 1;          // heavy
        return 0;                     // light
    };
    int target_kind = classify(*ref);
    float vw = static_cast<float>(win_w_);
    float vh = static_cast<float>(win_h_);

    hud_.selected_divisions.clear();
    for (const auto& d : sim_.state().divisions) {
        if (d.embarked || d.owner != hud_.player_nation || d.is_empty() || d.tile < 0) continue;
        if (classify(d) != target_kind) continue;
        Vec3 pos = sim_.state().tiles[d.tile].center;
        if (d.next_tile >= 0) pos = slerp_unit(pos, sim_.state().tiles[d.next_tile].center, d.move_progress);
        Vec2 px;
        if (!cam_.project_to_screen(pos, 0.35f, vw, vh, px)) continue;
        if (px.x >= 0.0f && px.x <= vw && px.y >= 0.0f && px.y <= vh) {
            hud_.selected_divisions.push_back(d.id);
        }
    }
    if (!hud_.selected_divisions.empty()) {
        const char* tname = (target_kind == 1) ? "тяжёлые" : (target_kind == 2 ? "смешанные" : "лёгкие");
        show_toast(std::string("Выбраны все ") + tname + " дивизии на экране (" + std::to_string(hud_.selected_divisions.size()) + ")");
    }
}

void App::finish_box_selection(bool additive) {
    float x0 = std::min(lmb_press_px_.x, mouse_px_.x);
    float y0 = std::min(lmb_press_px_.y, mouse_px_.y);
    float x1 = std::max(lmb_press_px_.x, mouse_px_.x);
    float y1 = std::max(lmb_press_px_.y, mouse_px_.y);
    Rect box{x0, y0, std::max(1.0f, x1 - x0), std::max(1.0f, y1 - y0)};

    auto rects_overlap = [](const Rect& a, const Rect& b) {
        return !(a.x + a.w < b.x || b.x + b.w < a.x || a.y + a.h < b.y || b.y + b.h < a.y);
    };
    auto add_unique = [&](DivisionId id) -> bool {
        if (std::find(hud_.selected_divisions.begin(), hud_.selected_divisions.end(), id) == hud_.selected_divisions.end()) {
            hud_.selected_divisions.push_back(id);
            return true;
        }
        return false;
    };

    if (!additive) hud_.selected_divisions.clear();
    int added = 0;
    // Match exact rendered individual badges and cluster pills so collapsed divisions are ALWAYS included!
    for (const auto& dh : world_renderer_.last_div_hits()) {
        if (dh.friendly && rects_overlap(box, dh.rect)) {
            if (add_unique(dh.div_id)) ++added;
        }
    }
    for (const auto& ch : world_renderer_.last_cluster_hits()) {
        if (rects_overlap(box, ch.rect)) {
            for (DivisionId id : ch.friendly_div_ids) {
                if (add_unique(id)) ++added;
            }
        }
    }
    if (added > 0) {
        hud_.selected_ships.clear();
        hud_.inspect_tile_override = false;
        if (const auto* d = sim_.state().find_division(hud_.selected_divisions.front())) {
            hud_.selected_tile = d->tile;
        }
    } else {
        // Fallback: select friendly ships strictly matching rendered ship badge rects inside marquee box
        if (!additive) hud_.selected_ships.clear();
        int s_added = 0;
        for (const auto& sh : world_renderer_.last_ship_hits()) {
            if (sh.friendly && rects_overlap(box, sh.rect)) {
                if (std::find(hud_.selected_ships.begin(), hud_.selected_ships.end(), sh.ship_id) == hud_.selected_ships.end()) {
                    hud_.selected_ships.push_back(sh.ship_id);
                    ++s_added;
                }
            }
        }
        if (s_added > 0) {
            hud_.selected_divisions.clear();
            hud_.inspect_tile_override = false;
        }
    }
}

void App::trigger_demolish_key() {
    if (hud_.is_spectator || hud_.mode != AppMode::Playing || hud_.is_any_text_editing()) return;

    if (!hud_.selected_divisions.empty() && !hud_.inspect_tile_override) {
        if (hud_.disband_confirm_armed && hud_.disband_confirm_timer > 0.0f) {
            GameCommand cmd;
            cmd.type = CommandType::DisbandDivisions;
            cmd.div_ids = hud_.selected_divisions;
            dispatch_command(cmd);
            hud_.selected_divisions.clear();
            hud_.disband_confirm_armed = false;
            hud_.disband_confirm_single_id = 0;
            hud_.disband_confirm_timer = 0.0f;
            show_toast(tr("Divisions disbanded", "Дивизии распущены"));
        } else {
            hud_.disband_confirm_armed = true;
            hud_.disband_confirm_single_id = 0;
            hud_.disband_confirm_timer = 3.5f;
            show_toast(tr("Press Delete again to disband divisions", "Нажмите Delete ещё раз для роспуска дивизий"));
        }
        return;
    }

    if (!hud_.selected_ships.empty() && !hud_.inspect_tile_override) {
        if (hud_.disband_confirm_armed && hud_.disband_confirm_timer > 0.0f) {
            GameCommand cmd;
            cmd.type = CommandType::DisbandNaval;
            cmd.div_ids = hud_.selected_ships;
            dispatch_command(cmd);
            hud_.selected_ships.clear();
            hud_.disband_confirm_armed = false;
            hud_.disband_confirm_single_id = 0;
            hud_.disband_confirm_timer = 0.0f;
            show_toast(tr("Ships disbanded", "Корабли распущены"));
        } else {
            hud_.disband_confirm_armed = true;
            hud_.disband_confirm_single_id = 0;
            hud_.disband_confirm_timer = 3.5f;
            show_toast(tr("Press Delete again to disband ships", "Нажмите Delete ещё раз для роспуска кораблей"));
        }
        return;
    }

    if (hud_.selected_tile < 0 || hud_.selected_tile >= static_cast<TileId>(sim_.state().tiles.size())) return;
    const auto& tile = sim_.state().tiles[hud_.selected_tile];
    int slot = hud_.selected_slot;
    if (slot < 0 || slot >= kMaxBuildingSlots || tile.slots[slot].type == BuildingType::None) return;
    bool owned_slot = (tile.biome != Biome::Water && tile.owner == hud_.player_nation) ||
                      (tile.biome == Biome::Water && tile.slots[slot].slot_owner == hud_.player_nation);
    if (!owned_slot) return;

    if (hud_.demolish_confirm_tile == tile.id && hud_.demolish_confirm_slot == slot && hud_.demolish_confirm_timer > 0.0f) {
        GameCommand cmd;
        cmd.type = CommandType::DemolishStructure;
        cmd.tile = tile.id;
        cmd.slot = slot;
        dispatch_command(cmd);
        hud_.demolish_confirm_tile = kInvalidTile;
        hud_.demolish_confirm_slot = -1;
        hud_.demolish_confirm_timer = 0.0f;
        show_toast("Постройка снесена (+40% Металла)");
    } else {
        hud_.demolish_confirm_tile = tile.id;
        hud_.demolish_confirm_slot = slot;
        hud_.demolish_confirm_timer = 3.5f;
        show_toast("Нажмите Delete ещё раз для сноса постройки");
    }
}

// HoI Scheme: LMB selects divisions, box-selects, double-clicks same type, selects hex, or fires targeting mode
void App::handle_map_click_lmb(TileId tile, Vec2 mouse_px, bool shift, bool double_click) {
    if (hud_.mode == AppMode::Lobby) {
        if (tile >= 0 && tile < static_cast<TileId>(sim_.state().tiles.size())) {
            NationId owner = sim_.state().tiles[tile].owner;
            if (owner != kNeutralNation) {
                const Nation* cn = sim_.state().find_nation(owner);
                if (cn && !cn->playable) {
                    show_toast(tr("This nation is AI-only", "Эта страна доступна только ИИ"));
                    return;
                }
                if (cn && !cn->alive) {
                    show_toast(tr("This nation has been eliminated", "Эта страна уже выбыла"));
                    return;
                }
                if (is_lan_client_ && lan_client_.is_connected()) {
                    hud_.player_nation = owner;
                    sync_custom_nation_fields();
                    lan_client_.send_select_nation(owner, hud_.custom_name, hud_.custom_color);
                } else {
                    set_host_nation(owner);
                }
            }
        }
        return;
    }

    if (hud_.is_spectator) {
        hud_.selected_divisions.clear();
        hud_.selected_ships.clear();
        hud_.selected_tile = (tile >= 0) ? tile : kInvalidTile;
        return;
    }

    // Active targeting mode takes priority
    if (is_territory_targeting(hud_.targeting)) {
        if (tile < 0) return;
        if (!is_tile_eligible_for_territory_mode(tile)) {
            show_toast(hud_.targeting == TargetingMode::SelectTerritoryOffer
                           ? tr("Select your own land hexes", "Выберите свои сухопутные гексы")
                           : tr("Select target nation's land hexes", "Выберите гексы целевой страны"));
            return;
        }
        auto it = std::find(hud_.territory_selected_tiles.begin(), hud_.territory_selected_tiles.end(), tile);
        if (hud_.territory_remove_mode || shift) {
            if (it != hud_.territory_selected_tiles.end()) hud_.territory_selected_tiles.erase(it);
        } else if (it != hud_.territory_selected_tiles.end()) {
            hud_.territory_selected_tiles.erase(it);
        } else if (hud_.territory_selected_tiles.size() < 128) {
            hud_.territory_selected_tiles.push_back(tile);
        }
        return;
    }
    if (hud_.targeting != TargetingMode::None) {
        if (tile < 0) return;
        GameCommand cmd;
        if (hud_.targeting == TargetingMode::LaunchNuke) {
            NationId protected_nat = kNeutralNation;
            if (!can_launch_nuke_at(sim_.state(), hud_.player_nation, tile, &protected_nat)) {
                if (const auto* pn = sim_.state().find_nation(protected_nat)) {
                    show_toast(std::string(tr("Blocked: blast radius hits non-war nation ",
                                              "Заблокировано: радиус взрыва задевает ")) + pn->name);
                } else {
                    show_toast(tr("Target invalid (requires war, warhead & Energy)",
                                  "Цель недоступна (нужна война, заряд и Энергия)"));
                }
                hud_.targeting = TargetingMode::None;
                return;
            }
            cmd.type = CommandType::LaunchNuke;
            cmd.tile = target_src_tile_;
            cmd.slot = target_src_slot_;
            cmd.target_tile = tile;
            if (dispatch_command(cmd)) show_toast(tr("Nuclear missile launched!", "Ядерная ракета запущена!"));
            else show_toast(tr("Target invalid (requires war, warhead & Energy)", "Цель недоступна (нужна война, заряд и Энергия)"));
        } else if (hud_.targeting == TargetingMode::AirStrike) {
            cmd.type = CommandType::OrderAirStrike;
            cmd.air_id = target_air_id_;
            cmd.target_tile = tile;
            if (dispatch_command(cmd)) show_toast("Авиаудар запущен!");
            else show_toast("Авиаудар возможен только по врагу (война) при 24Э");
        } else if (hud_.targeting == TargetingMode::AirTransport) {
            cmd.type = CommandType::OrderAirTransport;
            cmd.air_id = target_air_id_;
            cmd.div_ids = {target_div_id_};
            cmd.target_tile = tile;
            if (dispatch_command(cmd)) show_toast("Авиадесант вылетает!");
            else show_toast("Нужна дивизия на гексе Аэропорта, суша и 24Э");
        } else if (hud_.targeting == TargetingMode::AirSupplyDrop) {
            cmd.type = CommandType::OrderAirSupplyDrop;
            cmd.air_id = target_air_id_;
            cmd.target_tile = tile;
            if (dispatch_command(cmd)) show_toast("Грузовой самолёт вылетел на доставку!");
            else show_toast("Нужен свой/союзный гекс (35М/40Э или 95М/110Э в др. АП) и 18Э");
        } else if (hud_.targeting == TargetingMode::NavalSupplyDrop) {
            cmd.type = CommandType::OrderNavalSupplyDrop;
            cmd.naval_id = target_naval_id_;
            cmd.target_tile = tile;
            if (dispatch_command(cmd)) show_toast("Сухогруз направлен на береговой сброс (55М/60Э)!");
            else show_toast("Нужен свой/союзный берег, водный путь, КД=0 и 14Э");
        } else if (hud_.targeting == TargetingMode::NavalTransport) {
            cmd.type = CommandType::OrderNavalTransport;
            cmd.naval_id = target_naval_id_;
            cmd.div_ids = {target_div_id_};
            cmd.target_tile = tile;
            if (dispatch_command(cmd)) show_toast("Морской десант направлен на берег");
            else show_toast("Нужен доступный прибрежный гекс и морской путь");
        } else if (hud_.targeting == TargetingMode::NavalMove) {
            cmd.type = CommandType::OrderNavalMove;
            cmd.naval_id = target_naval_id_;
            cmd.target_tile = tile;
            if (!dispatch_command(cmd)) show_toast("Нет водного пути к цели");
        }
        hud_.targeting = TargetingMode::None;
        return;
    }

    // Active Recruitment Mode: LMB recruits a batch on the clicked glowing hex without exiting mode
    if (hud_.recruit_mode != RecruitMode::None) {
        if (tile < 0) return;
        bool is_heavy = (hud_.recruit_mode == RecruitMode::Heavy);
        RecruitBlockReason br = check_recruit_on_tile(sim_.state(), tile, hud_.player_nation, is_heavy);
        if (br == RecruitBlockReason::Ok) {
            GameCommand cmd;
            cmd.type = CommandType::RecruitDivision;
            cmd.tile = tile;
            cmd.sub_type = is_heavy ? 1 : 0;
            if (dispatch_command(cmd)) {
                show_toast(is_heavy ? tr("Recruiting heavy division (-16 manpower)", "Набор тяжёлой дивизии (-16 сил)")
                                    : tr("Recruiting light division (-16 manpower)", "Набор лёгкой дивизии (-16 сил)"));
            }
        } else if (br == RecruitBlockReason::NoBuildingInRange) {
            show_toast(is_heavy ? tr("No operational Mil. Factory within radius 2", "Нет Воен. завода в радиусе 2")
                                : tr("No operational Barracks within radius 2", "Нет Казармы в радиусе 2"));
        } else if (br == RecruitBlockReason::LowManpower) {
            show_toast(tr("Hex manpower depleted (<16)", "На гексе недостаточно сил (<16)"));
        } else if (br == RecruitBlockReason::LowMetal) {
            show_toast(tr("Not enough Metal in this region", "Недостаточно Металла в регионе"));
        } else if (br == RecruitBlockReason::Stabilizing) {
            show_toast(tr("Hex is stabilizing", "Гекс на КД стабилизации"));
        } else if (br == RecruitBlockReason::QueueFull) {
            show_toast(tr("Hex recruitment queue is full", "Очередь набора на гексе заполнена"));
        } else if (br == RecruitBlockReason::Disabled) {
            show_toast(tr("Disabled by session rules", "Отключено настройками сессии"));
        } else {
            show_toast(tr("Select your own land hex", "Выберите свой сухопутный гекс"));
        }
        return;
    }

    // Friendly Airport map pill opens that exact Airport tile & slot!
    TileId ap_tile = kInvalidTile;
    int ap_slot = 0;
    if (pick_airport_pill_px(mouse_px, ap_tile, ap_slot)) {
        hud_.selected_divisions.clear();
        hud_.selected_ships.clear();
        hud_.selected_tile = ap_tile;
        hud_.selected_slot = ap_slot;
        hud_.inspect_tile_override = true;
        return;
    }

    // Check collapsed >3 division cluster pills first (Double/Shift selects ALL in cluster; LMB toggles list)
    for (const auto& ch : world_renderer_.last_cluster_hits()) {
        if (ch.rect.contains(mouse_px)) {
            if (double_click && !ch.friendly_div_ids.empty()) {
                hud_.selected_divisions = ch.friendly_div_ids;
                hud_.selected_ships.clear();
                hud_.inspect_tile_override = false;
                hud_.selected_tile = ch.tile;
                return;
            }
            if (shift && !ch.friendly_div_ids.empty()) {
                bool any_missing = false;
                for (DivisionId id : ch.friendly_div_ids) {
                    if (std::find(hud_.selected_divisions.begin(), hud_.selected_divisions.end(), id) == hud_.selected_divisions.end()) {
                        hud_.selected_divisions.push_back(id);
                        any_missing = true;
                    }
                }
                if (!any_missing) {
                    for (DivisionId id : ch.friendly_div_ids) {
                        hud_.selected_divisions.erase(
                            std::remove(hud_.selected_divisions.begin(), hud_.selected_divisions.end(), id),
                            hud_.selected_divisions.end());
                    }
                }
                hud_.selected_ships.clear();
                hud_.inspect_tile_override = false;
                hud_.selected_tile = ch.tile;
                return;
            }
            if (hud_.expanded_div_menu_tile == ch.tile) {
                hud_.expanded_div_menu_tile = kInvalidTile;
            } else {
                hud_.expanded_div_menu_tile = ch.tile;
                hud_.expanded_div_menu_scroll = 0;
                hud_.expanded_div_menu_anchor_px = {ch.rect.x + ch.rect.w * 0.5f, ch.rect.y + ch.rect.h * 0.5f};
                hud_.selected_tile = ch.tile;
            }
            return;
        }
    }

    // Check rendered friendly division pills strictly (does NOT swallow clicks on the rest of the hex!)
    DivisionId clicked_div = 0;
    for (const auto& dh : world_renderer_.last_div_hits()) {
        if (dh.friendly && dh.rect.contains(mouse_px)) {
            clicked_div = dh.div_id;
            break;
        }
    }
    if (clicked_div == 0) clicked_div = pick_friendly_division_px(mouse_px, tile);
    if (clicked_div != 0) {
        hud_.selected_ships.clear();
        hud_.inspect_tile_override = false;
        if (double_click) {
            select_all_on_screen_same_type(clicked_div);
            return;
        }
        if (shift) {
            auto it = std::find(hud_.selected_divisions.begin(), hud_.selected_divisions.end(), clicked_div);
            if (it != hud_.selected_divisions.end()) hud_.selected_divisions.erase(it);
            else hud_.selected_divisions.push_back(clicked_div);
        } else {
            hud_.selected_divisions = {clicked_div};
        }
        if (const auto* d = sim_.state().find_division(clicked_div)) {
            hud_.selected_tile = d->tile;
        }
        return;
    }

    // Check friendly ship using spread formation pixel positions (HoI Shift+LMB / Double-LMB)
    NavalUnitId clicked_ship = pick_friendly_ship_px(mouse_px, tile);
    if (clicked_ship != 0) {
        bool ship_dbl = (clicked_ship == last_lmb_click_ship_ && (time_s_ - last_lmb_click_ship_time_) < 0.35f);
        last_lmb_click_ship_ = clicked_ship;
        last_lmb_click_ship_time_ = time_s_;
        hud_.selected_divisions.clear();
        hud_.inspect_tile_override = false;
        if (ship_dbl) {
            select_all_ships_on_screen_same_type(clicked_ship);
            return;
        }
        if (shift) {
            auto it = std::find(hud_.selected_ships.begin(), hud_.selected_ships.end(), clicked_ship);
            if (it != hud_.selected_ships.end()) hud_.selected_ships.erase(it);
            else hud_.selected_ships.push_back(clicked_ship);
        } else {
            hud_.selected_ships = {clicked_ship};
            show_toast("Корабль выбран: ПКМ по воде или побережью");
        }
        return;
    }

    // Click on empty land hex (or space next to division pill) -> select hex for building/inspection
    if (!shift) {
        hud_.selected_divisions.clear();
        hud_.selected_ships.clear();
        hud_.show_comp_menu = false;
    }
    hud_.inspect_tile_override = false;
    if (tile >= 0) {
        const auto& ts = sim_.state().tiles[tile];
        bool has_my_water_slot = false;
        if (ts.biome == Biome::Water) {
            for (const auto& sl : ts.slots) {
                if (sl.type != BuildingType::None && sl.slot_owner == hud_.player_nation) {
                    has_my_water_slot = true;
                    break;
                }
            }
        }
        bool selectable_water = (ts.biome == Biome::Water) &&
                                (has_my_water_slot || sim_.state().is_water_adjacent_to_nation(tile, hud_.player_nation));
        hud_.selected_tile = tile;
        hud_.selected_slot = 0;
        if (ts.owner == hud_.player_nation || selectable_water) {
            for (int s = 0; s < kMaxBuildingSlots; ++s) {
                if (ts.slots[s].type == BuildingType::None) { hud_.selected_slot = s; break; }
            }
        }
    } else {
        hud_.selected_tile = kInvalidTile;
    }
}

// HoI Scheme: RMB issues orders (Move/Attack, Shift+RMB queue waypoints, Ctrl+RMB quick-merge, Alt+RMB frontline)
void App::handle_map_click_rmb(TileId tile, Vec2 mouse_px, bool shift, bool ctrl, bool alt) {
    if (hud_.mode == AppMode::Lobby || hud_.is_spectator) return;
    if (is_territory_targeting(hud_.targeting)) {
        if (tile >= 0) {
            auto it = std::find(hud_.territory_selected_tiles.begin(), hud_.territory_selected_tiles.end(), tile);
            if (it != hud_.territory_selected_tiles.end()) {
                hud_.territory_selected_tiles.erase(it);
                return;
            }
        }
        return;
    }
    if (hud_.targeting != TargetingMode::None) {
        hud_.targeting = TargetingMode::None;
        return;
    }
    if (hud_.recruit_mode != RecruitMode::None) {
        hud_.recruit_mode = RecruitMode::None;
        return;
    }

    // Ctrl + RMB on friendly division -> quick rally & merge selected divisions into target
    if (ctrl) {
        DivisionId target_div = pick_friendly_division_px(mouse_px, tile);
        if (target_div != 0) {
            if (hud_.selected_divisions.empty()) {
                hud_.selected_divisions = {target_div};
                show_toast("Выберите дивизии (ЛКМ) и нажмите Ctrl+ПКМ по цели слияния");
            } else {
                GameCommand cmd;
                cmd.type = CommandType::RallyMergeDivisions;
                cmd.anchor_div_id = target_div;
                cmd.div_ids = hud_.selected_divisions;
                dispatch_command(cmd);
                show_toast("Дивизии стягиваются для объединения");
            }
        }
        return;
    }

    if (tile < 0 || tile >= static_cast<TileId>(sim_.state().tiles.size())) return;

    // Division + RMB onto adjacent empty TransportShip -> Embark directly!
    if (!hud_.selected_divisions.empty()) {
        NavalUnitId rmb_ship = pick_friendly_ship_px(mouse_px, tile);
        if (rmb_ship != 0) {
            const NavalUnit* sh = sim_.state().find_naval(rmb_ship);
            const Division* dv = sim_.state().find_division(hud_.selected_divisions.front());
            if (sh && dv && sh->type == NavalUnitType::TransportShip && sh->embarked_div_id == 0 &&
                sh->current_tile >= 0 && find_edge_index(sim_.state().tiles[sh->current_tile], dv->tile) >= 0) {
                GameCommand cmd;
                cmd.type = CommandType::EmbarkNaval;
                cmd.naval_id = sh->id;
                cmd.div_ids = {dv->id};
                if (dispatch_command(cmd)) {
                    show_toast("Дивизия погружена на корабль");
                    return;
                }
            }
        }
    }

    // Multi-ship fleet order on RMB (moves warships/cargo/empty transports; unloads loaded transports at coast!)
    if (!hud_.selected_ships.empty() && hud_.selected_divisions.empty()) {
        bool target_is_coast = (sim_.state().tiles[tile].biome != Biome::Water && sim_.state().tiles[tile].is_coastal);
        int sent = 0;
        for (NavalUnitId sid : hud_.selected_ships) {
            const NavalUnit* sh = sim_.state().find_naval(sid);
            if (!sh || sh->hp <= 0.0f) continue;
            GameCommand cmd;
            if (target_is_coast && sh->type == NavalUnitType::TransportShip && sh->embarked_div_id != 0) {
                cmd.type = CommandType::DisembarkNaval;
                cmd.naval_id = sid;
                cmd.target_tile = tile;
            } else {
                cmd.type = CommandType::OrderNavalMove;
                cmd.naval_id = sid;
                cmd.target_tile = tile;
            }
            if (dispatch_command(cmd)) ++sent;
        }
        if (sent > 0 && target_is_coast) {
            show_toast("Флот следует к побережью");
        }
        return;
    }

    if (hud_.selected_divisions.empty() || sim_.state().tiles[tile].biome == Biome::Water) return;

    NationId tow = sim_.state().tiles[tile].owner;
    if (!sim_.state().diplomacy.can_enter_territory(hud_.player_nation, tow)) {
        show_toast("Нет права прохода! Откройте дипломатию [F2]");
        return;
    }

    if (shift) {
        GameCommand cmd;
        cmd.type = CommandType::QueueWaypoints;
        cmd.div_ids = hud_.selected_divisions;
        cmd.path_tiles = {tile};
        cmd.accept = true;
        dispatch_command(cmd);
        show_toast("Точка добавлена в плановый маршрут захвата");
    } else if (!alt) {
        GameCommand cmd;
        cmd.type = CommandType::MoveDivisions;
        cmd.div_ids = hud_.selected_divisions;
        cmd.target_tile = tile;
        dispatch_command(cmd);
    }
}

void App::handle_hud_action(const HudAction& act) {
    if (act.has_command) {
        dispatch_command(act.cmd);
        if (act.cmd.type == CommandType::DisbandDivisions) {
            show_toast(tr("Divisions disbanded", "Дивизии распущены"));
        } else if (act.cmd.type == CommandType::DisbandNaval) {
            show_toast(tr("Ships disbanded", "Корабли распущены"));
        }
    }
    if (act.select_nation) {
        if (hud_.is_spectator && hud_.lobby_tab == LobbyTab::Singleplayer) {
            hud_.is_spectator = false;
        }
        if (is_lan_client_ && lan_client_.is_connected()) {
            hud_.player_nation = act.selected_nation_id;
            hud_.is_spectator = false;
            sync_custom_nation_fields();
            focus_on_nation(hud_.player_nation);
            lan_client_.send_select_nation(hud_.player_nation, hud_.custom_name, hud_.custom_color);
        } else {
            if (lan_host_.is_running() && lan_host_.host_spectator()) {
                lan_host_.set_host_spectator(false);
                hud_.is_spectator = false;
            }
            set_host_nation(act.selected_nation_id);
        }
    }
    if (act.apply_world_cfg) {
        lan_host_.set_custom_scenario(false, "");
        hud_.map_source = MapSource::RandomGen;
        regenerate_world(act.new_world_cfg);
        show_toast("Создана новая планета");
    }
    if (act.switch_lobby_tab) {
        hud_.lobby_tab = act.new_lobby_tab;
        if (hud_.lobby_tab == LobbyTab::Singleplayer) {
            if (lan_host_.is_running()) lan_host_.stop();
            if (lan_client_.is_connected()) lan_client_.disconnect();
            is_lan_client_ = false;
            lan_host_.sync_nation_controllers(sim_);
        } else if (hud_.lobby_tab == LobbyTab::HostLan) {
            if (lan_client_.is_connected()) lan_client_.disconnect();
            is_lan_client_ = false;
            hud_.lobby_right_tab = 0; // Show explicit Room panel + Create Room button
        } else if (hud_.lobby_tab == LobbyTab::JoinLan) {
            if (lan_host_.is_running()) lan_host_.stop();
            hud_.lobby_right_tab = 0;
        }
    }
    if (act.open_settings) {
        settings_ui_state_.sync_from_settings(settings_);
        settings_ui_state_.open = true;
        settings_ui_state_.clear_focus();
    }
    if (act.apply_saves_dir && !act.new_saves_dir.empty()) {
        settings_.saves_dir = act.new_saves_dir;
        ensure_user_dirs(settings_);
        save_settings(settings_);
        sync_paths_to_ui();
        hud_.save_list = list_collex_saves(settings_.saves_dir);
        show_toast(tr("Saves path updated", "Путь сохранений обновлён"));
    }
    if (act.apply_mod_planet && act.mod_planet_index >= 0 &&
        static_cast<size_t>(act.mod_planet_index) < hud_.mod_planets.size()) {
        const auto& pr = hud_.mod_planets[static_cast<size_t>(act.mod_planet_index)];
        world_cfg_.freq_n = pr.freq_n;
        world_cfg_.num_nations = pr.num_nations;
        world_cfg_.water_fraction = pr.water_fraction;
        world_cfg_.highland_fraction = pr.highland_fraction;
        world_cfg_.neutral_fraction = pr.neutral_fraction;
        world_cfg_.economy_richness = pr.economy_richness;
        if (pr.use_fixed_seed) {
            world_cfg_.seed = pr.seed;
            world_cfg_.seed_text = std::to_string(pr.seed);
        } else {
            world_cfg_.seed = (world_cfg_.seed * 6364136223846793005ULL + 1442695040888963407ULL) & 0x7FFFFFFFULL;
            world_cfg_.seed_text = std::to_string(world_cfg_.seed);
        }
        regenerate_world(world_cfg_);
        show_toast(std::string(tr("Loaded preset: ", "Пресет планеты: ")) + pr.name);
    }
    if (act.create_room) {
        uint16_t port = (act.host_lan_port >= 1024) ? act.host_lan_port : settings_.default_lan_port;
        lan_host_.set_password(act.host_lan_password);
        lan_host_.set_required_mods(mod_mgr_.active_descriptors());
        const auto& nd = mod_mgr_.merged_net_defaults();
        if (nd.has_snapshot_hz) lan_host_.set_snapshot_hz(nd.snapshot_hz);
        if (nd.has_allow_midgame_join) lan_host_.set_allow_midgame_join(nd.allow_midgame_join);
        if (lan_host_.start(port, hud_.room_name_text, net::kDiscoveryUdpPort)) {
            lan_host_.set_host_nation(hud_.player_nation);
            lan_host_.set_host_spectator(hud_.is_spectator);
            lan_host_.set_host_status(tr("In Lobby", "В лобби"));
            lan_host_.sync_nation_controllers(sim_);
            lan_host_.broadcast_lobby(sim_, false, world_cfg_);
            hud_.lobby_right_tab = 0;
            show_toast(std::string(tr("Room created on port ", "Комната создана на порту ")) + std::to_string(port) +
                       (lan_host_.is_password_protected() ? tr(" [Locked]", " [Пароль]") : ""));
        } else {
            show_toast(lan_host_.last_error().empty() ? tr("Failed creating room", "Ошибка создания комнаты") : lan_host_.last_error());
        }
    }
    if (act.close_room) {
        lan_host_.stop();
        lan_host_.sync_nation_controllers(sim_);
        show_toast("Комната закрыта");
    }
    if (act.toggle_ready) {
        if (is_lan_client_ && lan_client_.is_connected()) {
            lan_client_.send_set_ready(!lan_client_.is_ready());
        } else if (lan_host_.is_running()) {
            lan_host_.set_host_ready(!lan_host_.host_ready());
            hud_.lobby_ready = lan_host_.host_ready();
            lan_host_.broadcast_lobby(sim_, false, world_cfg_);
        }
    }
    if (act.toggle_spectator) {
        if (is_lan_client_ && lan_client_.is_connected()) {
            lan_client_.send_set_spectator(!lan_client_.is_spectator());
        } else if (lan_host_.is_running()) {
            bool ns = !lan_host_.host_spectator();
            lan_host_.set_host_spectator(ns);
            hud_.is_spectator = ns;
            if (ns) {
                hud_.player_nation = kNeutralNation;
                lan_host_.set_host_nation(kNeutralNation);
            } else if (!sim_.state().nations.empty()) {
                NationId pick = sim_.state().nations.front().id;
                for (const auto& n : sim_.state().nations) {
                    if (n.playable && !lan_host_.is_nation_taken_by_client(n.id)) { pick = n.id; break; }
                }
                hud_.player_nation = pick;
                lan_host_.set_host_nation(pick);
                sync_custom_nation_fields();
            }
            lan_host_.sync_nation_controllers(sim_);
            lan_host_.broadcast_lobby(sim_, false, world_cfg_);
        } else {
            hud_.is_spectator = !hud_.is_spectator;
            if (hud_.is_spectator) {
                hud_.player_nation = kNeutralNation;
            } else if (!sim_.state().nations.empty()) {
                NationId pick = sim_.state().nations.front().id;
                for (const auto& n : sim_.state().nations) {
                    if (n.playable) { pick = n.id; break; }
                }
                hud_.player_nation = pick;
                sync_custom_nation_fields();
            }
            lan_host_.set_host_spectator(hud_.is_spectator);
            lan_host_.set_host_nation(hud_.player_nation);
            lan_host_.sync_nation_controllers(sim_);
        }
    }
    if (act.become_spectator_ingame) {
        NationId old_nat = hud_.player_nation;
        hud_.is_spectator = true;
        hud_.player_nation = kNeutralNation;
        hud_.stats_tab = 1;
        hud_.selected_divisions.clear();
        hud_.selected_ships.clear();
        hud_.targeting = TargetingMode::None;
        hud_.show_stats = false;
        if (auto* on = sim_.state().find_nation(old_nat)) {
            on->controller = ControllerType::AI;
            on->controller_peer_id = kPeerAi;
            on->disconnected_human = false;
        }
        auto& props = sim_.state().diplomacy.proposals;
        props.erase(std::remove_if(props.begin(), props.end(),
                                   [&](const DiploProposal& p) { return p.to == old_nat; }),
                    props.end());
        lan_host_.set_host_spectator(true);
        lan_host_.set_host_nation(kNeutralNation);
        if (is_lan_client_ && lan_client_.is_connected()) {
            lan_client_.send_set_spectator(true);
        } else {
            lan_host_.sync_nation_controllers(sim_);
            if (lan_host_.is_running()) {
                lan_host_.broadcast_lobby(sim_, true, world_cfg_);
            }
        }
        show_toast("Вы перешли в режим наблюдателя");
    }
    if (act.kick_peer && lan_host_.is_running()) {
        if (lan_host_.kick_client(act.target_peer_id, sim_, hud_.mode == AppMode::Playing, world_cfg_)) {
            show_toast("Участник исключён из комнаты");
        }
    }
    if (act.toggle_peer_spectator && lan_host_.is_running()) {
        bool cur_spec = false;
        for (const auto& p : lan_host_.build_participants()) {
            if (p.peer_id == act.target_peer_id) { cur_spec = p.is_spectator; break; }
        }
        lan_host_.set_client_spectator(act.target_peer_id, !cur_spec, sim_, hud_.mode == AppMode::Playing, world_cfg_);
    }
    if (act.cycle_peer_nation && lan_host_.is_running()) {
        lan_host_.cycle_client_nation(act.target_peer_id, sim_, hud_.mode == AppMode::Playing, world_cfg_);
    }
    if (act.select_tile_divisions && hud_.selected_tile >= 0) {
        hud_.selected_divisions.clear();
        for (const auto& d : sim_.state().divisions) {
            if (!d.embarked && d.owner == hud_.player_nation && d.tile == hud_.selected_tile && !d.is_empty()) {
                hud_.selected_divisions.push_back(d.id);
            }
        }
        hud_.selected_ships.clear();
        hud_.inspect_tile_override = false;
    }
    if (act.select_tile_ships && hud_.selected_tile >= 0) {
        hud_.selected_ships.clear();
        for (const auto& s : sim_.state().naval_units) {
            if (s.owner == hud_.player_nation && s.hp > 0.0f && s.current_tile == hud_.selected_tile) {
                hud_.selected_ships.push_back(s.id);
            }
        }
        hud_.selected_divisions.clear();
        hud_.inspect_tile_override = false;
    }
    if (act.toggle_recruit_mode && !hud_.is_spectator) {
        hud_.recruit_mode = (hud_.recruit_mode == RecruitMode::None) ? RecruitMode::Light : RecruitMode::None;
        if (hud_.recruit_mode != RecruitMode::None) {
            hud_.targeting = TargetingMode::None;
        }
    }
    if (act.set_recruit_mode != 0 && !hud_.is_spectator) {
        if (act.set_recruit_mode == 1) hud_.recruit_mode = RecruitMode::None;
        else if (act.set_recruit_mode == 2) { hud_.recruit_mode = RecruitMode::Light; hud_.targeting = TargetingMode::None; }
        else if (act.set_recruit_mode == 3) { hud_.recruit_mode = RecruitMode::Heavy; hud_.targeting = TargetingMode::None; }
    }
    if (act.open_diplo_nation) {
        hud_.show_diplomacy = true;
        hud_.show_stats = false;
        hud_.show_save_modal = false;
        hud_.show_session_settings = false;
        if (act.open_diplo_nation_id != 0) hud_.diplo_selected_nation = act.open_diplo_nation_id;
    }
    if (act.select_single_division && act.select_single_div_id != 0) {
        if (act.select_div_additive) {
            auto it = std::find(hud_.selected_divisions.begin(), hud_.selected_divisions.end(), act.select_single_div_id);
            if (it != hud_.selected_divisions.end()) hud_.selected_divisions.erase(it);
            else hud_.selected_divisions.push_back(act.select_single_div_id);
        } else {
            hud_.selected_divisions = {act.select_single_div_id};
        }
        hud_.selected_ships.clear();
        hud_.inspect_tile_override = false;
    }
    if (act.merge_tile_divisions && act.merge_tile_id >= 0) {
        std::vector<DivisionId> ids;
        for (const auto& d : sim_.state().divisions) {
            if (!d.embarked && d.owner == hud_.player_nation && d.tile == act.merge_tile_id && !d.is_empty()) {
                ids.push_back(d.id);
            }
        }
        if (ids.size() >= 2) {
            GameCommand cmd;
            cmd.type = CommandType::RallyMergeDivisions;
            cmd.anchor_div_id = ids.front();
            cmd.div_ids = ids;
            dispatch_command(cmd);
            hud_.selected_divisions = {ids.front()};
            show_toast(tr("Merging divisions on hex...", "Объединение дивизий на гексе..."));
        }
    }
    if (act.switch_planet && !act.switch_planet_id.empty()) {
        if (sim_.state().switch_active_planet(act.switch_planet_id)) {
            world_renderer_.rebuild_static_mesh(sim_.state());
            sim_.state().planet_mesh_dirty = false;
            hud_.selected_tile = kInvalidTile;
            hud_.selected_divisions.clear();
            hud_.selected_ships.clear();
            hud_.expanded_div_menu_tile = kInvalidTile;
            show_toast(std::string(tr("Planet: ", "Планета: ")) + sim_.state().active_planet_name);
        }
    }
    if (act.mod_ui_button) {
        mod_mgr_.set_ui_context(hud_.player_nation, hud_.selected_tile);
        mod_mgr_.dispatch_ui_button(sim_.state(), act.mod_panel_id, act.mod_widget_id);
    }
    if (act.mod_ui_submit) {
        if (auto* p = mod_mgr_.find_panel(act.mod_panel_id)) {
            p->history_cursor = -1;
            p->history_draft.clear();
            p->log_scroll = 0;
        }
        mod_mgr_.set_ui_context(hud_.player_nation, hud_.selected_tile);
        mod_mgr_.dispatch_ui_submit(sim_.state(), act.mod_panel_id, act.mod_widget_id, act.mod_input_value);
    }
    if (act.mod_ui_slider) {
        mod_mgr_.set_ui_context(hud_.player_nation, hud_.selected_tile);
        mod_mgr_.dispatch_ui_slider(sim_.state(), act.mod_panel_id, act.mod_widget_id, act.mod_slider_val);
    }
    if (act.mod_ui_checkbox) {
        mod_mgr_.set_ui_context(hud_.player_nation, hud_.selected_tile);
        mod_mgr_.dispatch_ui_checkbox(sim_.state(), act.mod_panel_id, act.mod_widget_id, act.mod_checkbox_val);
    }
    if (act.open_editor) {
        enter_editor_mode(true, EditorTab::Generator);
    }
    if (act.open_editor_generator) {
        enter_editor_mode(true, EditorTab::Generator);
    }
    if (act.reroll_random_world) {
        uint64_t next_s = world_cfg_.seed * 6364136223846793005ULL + 1442695040888963407ULL;
        next_s = (next_s >> 16) % 99999999ULL + 1000ULL;
        world_cfg_.seed = next_s;
        world_cfg_.seed_text = std::to_string(next_s);
        hud_.map_source = MapSource::RandomGen;
        lan_host_.set_custom_scenario(false, "");
        regenerate_world(world_cfg_);
        show_toast("Сгенерирована новая планета");
    }
    if (act.select_ship) {
        hud_.selected_ships = {act.select_ship_id};
        hud_.selected_divisions.clear();
        hud_.inspect_tile_override = false;
    }
    if (act.open_scenario_in_editor) {
        if (!act.scenario_path.empty()) {
            GameState loaded;
            std::string err;
            if (load_scenario_file(act.scenario_path, loaded, &err)) {
                sim_.state() = std::move(loaded);
                sync_world_cfg_from_state();
                editor_ui_state_.scen_file_text = std::filesystem::path(act.scenario_path).stem().string();
                enter_editor_mode(true);
            } else {
                show_toast("Ошибка открытия сценария: " + err);
            }
        } else {
            enter_editor_mode(true);
        }
    }
    if (act.refresh_scenarios) {
        hud_.scenario_list = list_scenarios(settings_.scenarios_dir);
        if (hud_.selected_scenario_path.empty() && !hud_.scenario_list.empty()) {
            hud_.selected_scenario_path = hud_.scenario_list.front().path;
        }
    }
    if (act.set_map_source) {
        hud_.map_source = act.new_map_source;
        if (hud_.map_source == MapSource::RandomGen) {
            lan_host_.set_custom_scenario(false, "");
            regenerate_world(world_cfg_);
        } else {
            hud_.scenario_list = list_scenarios(settings_.scenarios_dir);
            if (!hud_.selected_scenario_path.empty()) {
                load_scenario_into_lobby(hud_.selected_scenario_path);
            } else if (!hud_.scenario_list.empty()) {
                load_scenario_into_lobby(hud_.scenario_list.front().path);
            }
        }
    }
    if (act.select_scenario) {
        load_scenario_into_lobby(act.scenario_path);
    }
    if (act.change_difficulty) {
        sim_.state().difficulty = act.new_difficulty;
        if (lan_host_.is_running()) {
            lan_host_.broadcast_lobby(sim_, hud_.mode == AppMode::Playing, world_cfg_);
        }
    }
    if (act.hand_disconnected_to_ai) {
        if (lan_host_.hand_disconnected_nation_to_ai(sim_, act.hand_ai_nation_id)) {
            show_toast("Страна передана ИИ");
        }
    }
    if (act.host_lan) {
        if (lan_host_.start(settings_.default_lan_port, hud_.custom_name)) {
            lan_host_.set_required_mods(mod_mgr_.active_descriptors());
            lan_host_.set_host_nation(hud_.player_nation);
            lan_host_.sync_nation_controllers(sim_);
            is_lan_client_ = false;
            show_toast(std::string(tr("LAN host listening on port ", "LAN-хост запущен на порту ")) +
                       std::to_string(settings_.default_lan_port));
        } else {
            show_toast(tr("Failed starting LAN host", "Ошибка запуска LAN-хоста"));
        }
    }
    if (act.join_lan) {
        std::vector<std::pair<std::string, std::string>> local_digests;
        for (const auto& m : mod_mgr_.available_mods()) {
            local_digests.emplace_back(m.id, m.sha256);
        }
        lan_client_.set_mods_install_dir(settings_.mods_dir);
        if (lan_client_.connect_to(act.join_ip, act.join_port, hud_.custom_name, act.join_password, local_digests)) {
            is_lan_client_ = true;
            lan_was_connecting_ = lan_client_.is_connecting();
            show_toast(lan_client_.is_connected()
                           ? (std::string(tr("Connected to ", "Подключено к ")) + act.join_ip)
                           : (std::string(tr("Connecting to ", "Подключение к ")) + act.join_ip + "..."));
        } else {
            lan_was_connecting_ = false;
            show_toast(lan_client_.last_error());
        }
    }
    if (act.disconnect_lan) {
        lan_client_.disconnect();
        is_lan_client_ = false;
        lan_was_connecting_ = false;
        hud_.lan_rtt_ms = -1;
    }
    if (act.start_game) {
        if (hud_.map_source == MapSource::CustomScenario) {
            editor_.prepare_for_play(sim_.state(), hud_.is_spectator ? 0 : hud_.player_nation);
            sim_.refresh_stats_only();
            ai_.reset();
        }
        if (hud_.is_spectator) {
            hud_.player_nation = kNeutralNation;
            hud_.stats_tab = 1;
            lan_host_.set_host_spectator(true);
            lan_host_.set_host_nation(kNeutralNation);
            if (!lan_host_.is_running()) {
                for (auto& n : sim_.state().nations) {
                    n.controller = ControllerType::AI;
                    n.controller_peer_id = kPeerAi;
                    n.disconnected_human = false;
                }
            }
            sim_.state().diplomacy.proposals.clear();
        } else {
            // Apply custom nation name & color WITHOUT clobbering LAN clients' Human controllers!
            GameCommand cc;
            cc.type = CommandType::CustomizeNation;
            cc.nation_id = hud_.player_nation;
            cc.text = hud_.custom_name;
            cc.color = hud_.custom_color;
            sim_.apply_command(cc, hud_.player_nation);
            lan_host_.set_host_nation(hud_.player_nation);
            lan_host_.set_host_spectator(false);
        }
        lan_host_.sync_nation_controllers(sim_);

        hud_.mode = AppMode::Playing;
        hud_.paused = false;
        last_sound_seq_ = 0;
        mod_mgr_.hook_on_match_start(sim_.state());
        hud_.editing_name = false;
        hud_.editing_ip = false;
        hud_.editing_seed = false;
        hud_.editing_room_name = false;
        if (!hud_.is_spectator) focus_on_nation(hud_.player_nation);
        cam_.add_zoom_delta(0.45f);
        if (lan_host_.is_running()) {
            lan_host_.broadcast_start(sim_, world_cfg_);
        }
    }
    if (act.toggle_stats) { hud_.show_stats = !hud_.show_stats; if (hud_.show_stats) { hud_.show_diplomacy = false; hud_.show_save_modal = false; hud_.show_session_settings = false; } }
    if (act.toggle_diplomacy) { hud_.show_diplomacy = !hud_.show_diplomacy; if (hud_.show_diplomacy) { hud_.show_stats = false; hud_.show_save_modal = false; hud_.show_session_settings = false; } }
    if (act.toggle_save_modal) { hud_.show_save_modal = !hud_.show_save_modal; if (hud_.show_save_modal) { hud_.show_stats = false; hud_.show_diplomacy = false; hud_.show_session_settings = false; } else { hud_.editing_save_name = false; } }
    if (act.toggle_session_settings) { hud_.show_session_settings = !hud_.show_session_settings; if (hud_.show_session_settings) { hud_.show_save_modal = false; } }
    if (act.rules_changed) {
        sim_.state().rules = act.new_rules;
        if (lan_host_.is_running()) {
            lan_host_.broadcast_lobby(sim_, hud_.mode == AppMode::Playing, world_cfg_);
        }
    }
    if (act.reset_rules_defaults) {
        sim_.state().rules.reset_defaults();
        if (lan_host_.is_running()) {
            lan_host_.broadcast_lobby(sim_, hud_.mode == AppMode::Playing, world_cfg_);
        }
        show_toast("Настройки сессии сброшены по умолчанию");
    }
    if (act.toggle_midgame_join) {
        lan_host_.set_allow_midgame_join(!lan_host_.allow_midgame_join());
        if (lan_host_.is_running()) {
            lan_host_.broadcast_lobby(sim_, hud_.mode == AppMode::Playing, world_cfg_);
        }
        show_toast(lan_host_.allow_midgame_join() ? "Вход во время матча разрешён" : "Вход во время матча запрещён");
    }
    if (act.refresh_saves) {
        hud_.save_list = list_collex_saves(settings_.saves_dir);
    }
    if (act.do_save_game) {
        std::string fname = act.save_filename.empty() ? "save_1" : act.save_filename;
        for (char& ch_c : fname) {
            if (ch_c == '/' || ch_c == '\\' || ch_c == ':' || ch_c == ' ') ch_c = '_';
        }
        std::string path = (std::filesystem::path(settings_.saves_dir) / (fname + ".collex")).generic_string();
        std::string err;
        if (save_collex_file(path, sim_.state(), hud_.player_nation, fname, &err)) {
            hud_.save_list = list_collex_saves(settings_.saves_dir);
            show_toast(std::string(tr("Saved: ", "Сохранено: ")) + path);
        } else {
            show_toast(std::string(tr("Save error: ", "Ошибка сохранения: ")) + err);
        }
    }
    if (act.do_load_game) {
        GameState loaded;
        NationId loaded_nation = 1;
        std::string err;
        if (load_collex_file(act.load_filepath, loaded, loaded_nation, &err)) {
            sim_.state() = std::move(loaded);
            ai_.reset();
            world_cfg_.seed = sim_.state().seed;
            world_cfg_.seed_text = sim_.state().seed_text;
            world_cfg_.freq_n = sim_.state().freq_n;
            world_cfg_.water_fraction = sim_.state().water_fraction;
            world_cfg_.highland_fraction = sim_.state().highland_fraction;
            world_cfg_.neutral_fraction = sim_.state().neutral_fraction;
            world_cfg_.continent_scale = sim_.state().continent_scale;
            world_cfg_.polar_ocean_bias = sim_.state().polar_ocean_bias;
            world_cfg_.deposit_richness_bias = sim_.state().deposit_richness_bias;
            world_cfg_.economy_richness = sim_.state().economy_richness;
            world_cfg_.num_nations = static_cast<int>(sim_.state().nations.size());
            hud_.seed_input_text = world_cfg_.seed_text;
            world_renderer_.rebuild_static_mesh(sim_.state());
            hud_.player_nation = loaded_nation;
            hud_.mode = AppMode::Playing;
            last_sound_seq_ = 0;
            mod_mgr_.hook_on_match_start(sim_.state());
            hud_.show_save_modal = false;
            hud_.show_stats = false;
            hud_.show_diplomacy = false;
            hud_.editing_save_name = false;
            hud_.selected_divisions.clear();
            hud_.selected_tile = kInvalidTile;
            sync_custom_nation_fields();
            focus_on_nation(hud_.player_nation);
            if (lan_host_.is_running()) {
                lan_host_.set_custom_scenario(false, "");
                lan_host_.set_host_nation(hud_.player_nation);
                lan_host_.reassign_clients_after_regen(sim_);
                lan_host_.sync_nation_controllers(sim_);
                lan_host_.broadcast_full_reload(sim_);
            }
            show_toast("Загружено сохранение .collex");
        } else {
            show_toast("Ошибка загрузки: " + err);
        }
    }
    if (act.do_load_save_as_map) {
        load_save_into_lobby(act.load_save_as_map_path);
    }
    if (act.clear_territory_selection) {
        hud_.territory_selected_tiles.clear();
    }
    if (act.focus_tiles && !act.focus_tile_list.empty()) {
        focus_on_tiles(act.focus_tile_list);
    }
    if (act.confirm_territory_proposal) {
        if (is_territory_targeting(hud_.targeting) && !hud_.territory_selected_tiles.empty()) {
            GameCommand cmd;
            cmd.type = CommandType::SendProposal;
            cmd.target_nation = hud_.territory_target_nation;
            ProposalType pt = ProposalType::TerritoryOffer;
            if (hud_.targeting == TargetingMode::SelectTerritoryRequest) pt = ProposalType::TerritoryRequest;
            else if (hud_.targeting == TargetingMode::SelectTerritoryUltimatum) pt = ProposalType::UltimatumTerritory;
            cmd.sub_type = static_cast<uint8_t>(pt);
            cmd.path_tiles = hud_.territory_selected_tiles;
            if (dispatch_command(cmd)) {
                show_toast(tr("Territorial proposal sent", "Территориальное предложение отправлено"));
            } else {
                show_toast(tr("Proposal rejected (invalid hexes or war)", "Не удалось отправить предложение"));
            }
        }
        hud_.targeting = TargetingMode::None;
        hud_.territory_selected_tiles.clear();
        hud_.territory_remove_mode = false;
    }
    if (act.toggle_comp_menu) hud_.show_comp_menu = !hud_.show_comp_menu;
    if (act.toggle_3d2d) {
        cam_.set_zoom_immediate(cam_.zoom() > 0.5f ? 0.14f : 0.88f);
    }
    if (act.toggle_pause) hud_.paused = !hud_.paused;
    if (act.speed_down) {
        int ns = step_sim_speed(hud_.sim_speed, -1);
        if (ns != hud_.sim_speed) {
            hud_.sim_speed = ns;
            show_toast(std::string(tr("Speed: ", "Скорость: ")) + std::to_string(ns) + "x");
        }
    }
    if (act.speed_up) {
        int ns = step_sim_speed(hud_.sim_speed, +1);
        if (ns != hud_.sim_speed) {
            hud_.sim_speed = ns;
            show_toast(std::string(tr("Speed: ", "Скорость: ")) + std::to_string(ns) + "x");
        }
    }
    if (act.set_speed > 0) {
        int ns = normalize_sim_speed(act.set_speed);
        if (ns != hud_.sim_speed) {
            hud_.sim_speed = ns;
            show_toast(std::string(tr("Speed: ", "Скорость: ")) + std::to_string(ns) + "x");
        }
    }
    if (act.return_to_lobby) {
        hud_.show_stats = false;
        hud_.show_diplomacy = false;
        hud_.show_save_modal = false;
        clear_transient_overlays();
        sim_.state().vfx_events.clear();
        sim_.state().missiles.clear();
        if (launched_from_editor_) {
            sim_.state() = std::move(editor_draft_backup_);
            launched_from_editor_ = false;
            sync_world_cfg_from_state();
            world_renderer_.rebuild_static_mesh(sim_.state());
            hud_.mode = AppMode::Editor;
            show_toast("Возврат к черновику редактора");
        } else {
            if (is_lan_client_) {
                lan_client_.disconnect();
                is_lan_client_ = false;
            }
            hud_.mode = AppMode::Lobby;
            hud_.paused = false;
            hud_.scenario_list = list_scenarios(settings_.scenarios_dir);
            hud_.save_list = list_collex_saves(settings_.saves_dir);
            if (hud_.map_source == MapSource::CustomScenario && !hud_.selected_scenario_path.empty()) {
                load_scenario_into_lobby(hud_.selected_scenario_path);
            } else {
                regenerate_world(world_cfg_);
            }
            cam_.set_zoom_immediate(0.14f);
        }
    }
    if (act.quick_merge_selected && hud_.selected_divisions.size() >= 2) {
        GameCommand cmd;
        cmd.type = CommandType::RallyMergeDivisions;
        cmd.anchor_div_id = hud_.selected_divisions.front();
        cmd.div_ids = hud_.selected_divisions;
        dispatch_command(cmd);
        show_toast("Объединение дивизий...");
    }
    if (act.enter_targeting) {
        hud_.targeting = act.targeting_mode;
        target_src_tile_ = act.target_src_tile;
        target_src_slot_ = act.target_src_slot;
        target_air_id_ = act.target_air_id;
        target_naval_id_ = act.target_naval_id;
        target_div_id_ = act.target_div_id;
    }
    if (act.cancel_targeting) {
        hud_.targeting = TargetingMode::None;
        hud_.territory_selected_tiles.clear();
        hud_.territory_remove_mode = false;
    }
    if (act.show_no_slot_toast) show_toast("Нет свободных слотов (3/3)");
}

void App::handle_events() {
    lmb_clicked_ = false;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            running_ = false;
            return;
        }
        if (ev.type == SDL_DROPFILE && ev.drop.file) {
            std::string dropped(ev.drop.file);
            SDL_free(ev.drop.file);
            mods::ModDescriptor desc;
            std::string err;
            if (mods::inspect_mod_source(dropped, desc, &err)) {
                drop_install_pending_ = true;
                drop_install_desc_ = desc;
                drop_install_path_ = dropped;
            } else {
                show_toast(std::string(tr("Mod drop rejected: ", "Файл мода отклонён: ")) + err);
            }
            continue;
        }
        if (ev.type == SDL_WINDOWEVENT &&
            (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED || ev.window.event == SDL_WINDOWEVENT_RESIZED)) {
            SDL_GetWindowSize(window_, &win_w_, &win_h_);
            SDL_GL_GetDrawableSize(window_, &fb_w_, &fb_h_);
        }
        if (ev.type == SDL_TEXTINPUT) {
            if (suppress_next_textinput_) {
                suppress_next_textinput_ = false;
                continue;
            }
            std::string* tf = nullptr;
            TextInputSpec tspec;
            if (resolve_active_text_field(tf, tspec) && tf) {
                if (text_edit_.active_id != tf) text_edit_.focus(tf, *tf, false);
                if (text_edit_.insert_utf8(*tf, ev.text.text, tspec)) {
                    if (hud_.editing_name && hud_.mode == AppMode::Lobby && !is_lan_client_) {
                        if (auto* n = sim_.state().find_nation(hud_.player_nation)) n->name = hud_.custom_name;
                    }
                }
            }
        }
        if (ev.type == SDL_KEYDOWN) {
            SDL_Keycode sym = ev.key.keysym.sym;
            SDL_Scancode sc = ev.key.keysym.scancode;
            SDL_Keymod kmod = SDL_GetModState();
            bool kctrl = (kmod & KMOD_CTRL) != 0;
            bool kshift = (kmod & KMOD_SHIFT) != 0;
            bool kalt = (kmod & KMOD_ALT) != 0;

            if (!kctrl && !kalt && !settings_ui_state_.open &&
                !lan_client_.has_pending_mod_prompt() && preview_mod_warning_.empty() &&
                !hud_.focused_mod_panel_id.empty()) {
                if (auto* p = mod_mgr_.find_panel(hud_.focused_mod_panel_id);
                    p && p->close_on_hotkey_while_focused && !p->hotkey.empty() &&
                    mods::normalize_mod_key(p->hotkey) == scancode_to_mod_key(sc)) {
                    p->visible = false;
                    hud_.focused_mod_panel_id.clear();
                    hud_.focused_mod_widget_id.clear();
                    text_edit_.blur();
                    if (sc == SDL_SCANCODE_GRAVE) suppress_next_textinput_ = true;
                    continue;
                }
            }

            std::string* tf = nullptr;
            TextInputSpec tspec;
            if (resolve_active_text_field(tf, tspec) && tf) {
                if (text_edit_.active_id != tf) text_edit_.focus(tf, *tf, false);
                auto get_clip = []() -> std::string {
                    char* raw = SDL_GetClipboardText();
                    if (!raw) return {};
                    std::string s(raw);
                    SDL_free(raw);
                    return s;
                };
                auto set_clip = [](const std::string& s) {
                    SDL_SetClipboardText(s.c_str());
                };
                bool mutated = false;
                bool handled = true;
                if (kctrl && sc == SDL_SCANCODE_A) {
                    text_edit_.handle_key(*tf, TextEditKey::SelectAll, false, true, tspec, get_clip, set_clip);
                } else if ((kctrl && sc == SDL_SCANCODE_C) || (kctrl && sym == SDLK_INSERT)) {
                    text_edit_.handle_key(*tf, TextEditKey::Copy, false, true, tspec, get_clip, set_clip);
                } else if ((kctrl && sc == SDL_SCANCODE_X) || (kshift && sym == SDLK_DELETE)) {
                    mutated = text_edit_.handle_key(*tf, TextEditKey::Cut, false, true, tspec, get_clip, set_clip);
                } else if ((kctrl && sc == SDL_SCANCODE_V) || (kshift && sym == SDLK_INSERT)) {
                    mutated = text_edit_.handle_key(*tf, TextEditKey::Paste, false, true, tspec, get_clip, set_clip);
                } else if (sym == SDLK_LEFT) {
                    text_edit_.handle_key(*tf, TextEditKey::Left, kshift, kctrl, tspec, get_clip, set_clip);
                } else if (sym == SDLK_RIGHT) {
                    text_edit_.handle_key(*tf, TextEditKey::Right, kshift, kctrl, tspec, get_clip, set_clip);
                } else if (sym == SDLK_HOME) {
                    text_edit_.handle_key(*tf, TextEditKey::Home, kshift, kctrl, tspec, get_clip, set_clip);
                } else if (sym == SDLK_END) {
                    text_edit_.handle_key(*tf, TextEditKey::End, kshift, kctrl, tspec, get_clip, set_clip);
                } else if (sym == SDLK_BACKSPACE) {
                    mutated = text_edit_.handle_key(*tf, TextEditKey::Backspace, kshift, kctrl, tspec, get_clip, set_clip);
                } else if (sym == SDLK_DELETE) {
                    mutated = text_edit_.handle_key(*tf, TextEditKey::Delete, kshift, kctrl, tspec, get_clip, set_clip);
                } else if ((sym == SDLK_UP || sym == SDLK_DOWN) && !hud_.focused_mod_panel_id.empty()) {
                    auto* p = mod_mgr_.find_panel(hud_.focused_mod_panel_id);
                    const auto& hist = mod_mgr_.console_history();
                    if (p && !hist.empty()) {
                        if (sym == SDLK_UP) {
                            if (p->history_cursor < 0) {
                                p->history_draft = *tf;
                                p->history_cursor = static_cast<int>(hist.size()) - 1;
                            } else if (p->history_cursor > 0) {
                                --p->history_cursor;
                            }
                            *tf = hist[static_cast<size_t>(p->history_cursor)];
                        } else {
                            if (p->history_cursor >= 0) {
                                ++p->history_cursor;
                                if (p->history_cursor >= static_cast<int>(hist.size())) {
                                    p->history_cursor = -1;
                                    *tf = p->history_draft;
                                } else {
                                    *tf = hist[static_cast<size_t>(p->history_cursor)];
                                }
                            }
                        }
                        text_edit_.focus(tf, *tf, false);
                    }
                } else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER || sym == SDLK_ESCAPE) {
                    handled = false;
                }
                if (mutated && hud_.editing_name && hud_.mode == AppMode::Lobby && !is_lan_client_) {
                    if (auto* n = sim_.state().find_nation(hud_.player_nation)) n->name = hud_.custom_name;
                }
                if (handled) continue;
            }

            bool text_busy = hud_.is_any_text_editing() || editor_ui_state_.any_text_editing() || settings_ui_state_.any_text_editing();
            bool mod_blocking = lan_client_.has_pending_mod_prompt() || !preview_mod_warning_.empty();

            if (!text_busy && !mod_blocking && sym == SDLK_F10) {
                settings_ui_state_.open = !settings_ui_state_.open;
                if (settings_ui_state_.open) settings_ui_state_.sync_from_settings(settings_);
                continue;
            }

            if (settings_ui_state_.open) {
                if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
                    settings_ui_state_.clear_focus();
                    text_edit_.blur();
                } else if (sym == SDLK_ESCAPE) {
                    if (settings_ui_state_.any_text_editing()) { settings_ui_state_.clear_focus(); text_edit_.blur(); }
                    else settings_ui_state_.open = false;
                }
            } else if (hud_.mode == AppMode::Editor) {
                if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER) && editor_ui_state_.editing_gen_seed) {
                    editor_ui_state_.editing_gen_seed = false;
                    text_edit_.blur();
                    editor_ui_state_.rand_cfg.freq_n = editor_.template_freq_n;
                    editor_ui_state_.rand_cfg.seed_text = editor_ui_state_.gen_seed_text;
                    editor_ui_state_.rand_cfg.seed = parse_or_hash_seed(editor_ui_state_.gen_seed_text);
                    editor_.init_from_random(sim_.state(), editor_ui_state_.rand_cfg);
                    world_cfg_ = editor_ui_state_.rand_cfg;
                    sync_world_cfg_from_state();
                    show_toast(tr("Generated new planet", "Создана новая планета"));
                } else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
                    editor_ui_state_.clear_text_focus();
                    text_edit_.blur();
                } else if (sym == SDLK_ESCAPE) {
                    if (editor_ui_state_.show_save_load) {
                        editor_ui_state_.show_save_load = false;
                        editor_ui_state_.clear_text_focus();
                        text_edit_.blur();
                    } else if (editor_ui_state_.any_text_editing()) {
                        editor_ui_state_.clear_text_focus();
                        text_edit_.blur();
                    }
                } else if (kctrl && sc == SDL_SCANCODE_Z && !kshift && !editor_ui_state_.any_text_editing()) {
                    if (editor_.undo(sim_.state())) {
                        sync_world_cfg_from_state();
                        show_toast(tr("Undo [Ctrl+Z]", "Отмена [Ctrl+Z]"));
                    }
                } else if (kctrl && (sc == SDL_SCANCODE_Y || (sc == SDL_SCANCODE_Z && kshift)) && !editor_ui_state_.any_text_editing()) {
                    if (editor_.redo(sim_.state())) {
                        sync_world_cfg_from_state();
                        show_toast(tr("Redo [Ctrl+Y]", "Повтор [Ctrl+Y]"));
                    }
                } else if (kctrl && sc == SDL_SCANCODE_S && !editor_ui_state_.any_text_editing()) {
                    editor_ui_state_.show_save_load = !editor_ui_state_.show_save_load;
                    if (editor_ui_state_.show_save_load) {
                        editor_ui_state_.scenario_files = list_scenarios(settings_.scenarios_dir);
                        editor_ui_state_.save_files = list_collex_saves(settings_.saves_dir);
                    }
                } else if (!kctrl && !kalt && !editor_ui_state_.any_text_editing()) {
                    if (sc == SDL_SCANCODE_V) {
                        cam_.set_zoom_immediate(cam_.zoom() > 0.5f ? 0.14f : 0.88f);
                    } else if (sc == SDL_SCANCODE_LEFTBRACKET) {
                        editor_.brush_radius = std::max(0, editor_.brush_radius - 1);
                    } else if (sc == SDL_SCANCODE_RIGHTBRACKET) {
                        editor_.brush_radius = std::min(3, editor_.brush_radius + 1);
                    } else if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_6) {
                        editor_.tab = static_cast<EditorTab>(sc - SDL_SCANCODE_1);
                    } else if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_6) {
                        editor_.tab = static_cast<EditorTab>(sc - SDL_SCANCODE_KP_1);
                    }
                }
            } else if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER) &&
                       (hud_.editing_host_port || hud_.editing_host_password || hud_.editing_join_password ||
                        hud_.editing_saves_dir || hud_.editing_save_name || hud_.editing_ip)) {
                hud_.editing_host_port = false;
                hud_.editing_host_password = false;
                hud_.editing_join_password = false;
                hud_.editing_saves_dir = false;
                hud_.editing_save_name = false;
                hud_.editing_ip = false;
                text_edit_.blur();
            } else if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER) && hud_.editing_room_name) {
                hud_.editing_room_name = false;
                text_edit_.blur();
                if (lan_host_.is_running()) {
                    lan_host_.set_room_name(hud_.room_name_text);
                    lan_host_.broadcast_lobby(sim_, hud_.mode == AppMode::Playing, world_cfg_);
                }
            } else if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER) && hud_.editing_seed) {
                hud_.editing_seed = false;
                text_edit_.blur();
                world_cfg_.seed_text = hud_.seed_input_text;
                world_cfg_.seed = parse_or_hash_seed(world_cfg_.seed_text);
                regenerate_world(world_cfg_);
                show_toast(tr("Generated new planet", "Создана новая планета"));
            } else if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER) && hud_.editing_name) {
                hud_.editing_name = false;
                text_edit_.blur();
                GameCommand cc;
                cc.type = CommandType::CustomizeNation;
                cc.nation_id = hud_.player_nation;
                cc.text = hud_.custom_name;
                cc.color = hud_.custom_color;
                dispatch_command(cc);
            } else if (sym == SDLK_ESCAPE && hud_.is_any_text_editing()) {
                hud_.editing_name = false; hud_.editing_ip = false; hud_.editing_save_name = false;
                hud_.editing_saves_dir = false; hud_.editing_seed = false; hud_.editing_room_name = false;
                hud_.editing_host_port = false; hud_.editing_host_password = false; hud_.editing_join_password = false;
                hud_.focused_mod_panel_id.clear(); hud_.focused_mod_widget_id.clear();
                text_edit_.blur();
            } else if ((sym == SDLK_RETURN || sym == SDLK_KP_ENTER) && !hud_.focused_mod_panel_id.empty()) {
                std::string submit_val;
                if (auto* p = mod_mgr_.find_panel(hud_.focused_mod_panel_id)) {
                    p->history_cursor = -1;
                    p->history_draft.clear();
                    p->log_scroll = 0;
                    for (auto& w : p->widgets) {
                        if (w.kind == mods::ModWidgetKind::Input && w.id == hud_.focused_mod_widget_id) {
                            submit_val = w.value;
                            w.value.clear();
                            break;
                        }
                    }
                }
                mod_mgr_.set_ui_context(hud_.player_nation, hud_.selected_tile);
                mod_mgr_.dispatch_ui_submit(sim_.state(), hud_.focused_mod_panel_id,
                                            hud_.focused_mod_widget_id, submit_val);
            } else if (hud_.mode != AppMode::Editor && !hud_.is_any_text_editing() && !kctrl && !kalt &&
                       try_dispatch_mod_hotkey(sc)) {
                // Handled by layout-independent scancode mod hotkey or panel toggle.
            } else if (!text_busy && !mod_blocking && !settings_ui_state_.open &&
                       sym != SDLK_F10 && hud_.mode != AppMode::Editor &&
                       mod_mgr_.hook_on_key_down(sim_.state(), scancode_to_mod_key(sc))) {
                continue;
            } else if (sym == SDLK_F1 && hud_.mode == AppMode::Playing && !hud_.is_any_text_editing()) {
                hud_.show_stats = !hud_.show_stats;
                if (hud_.show_stats) { hud_.show_diplomacy = false; hud_.show_save_modal = false; hud_.show_session_settings = false; }
            } else if (sym == SDLK_F2 && hud_.mode == AppMode::Playing && !hud_.is_any_text_editing()) {
                hud_.show_diplomacy = !hud_.show_diplomacy;
                if (hud_.show_diplomacy) { hud_.show_stats = false; hud_.show_save_modal = false; hud_.show_session_settings = false; }
            } else if (sym == SDLK_F3 && hud_.mode == AppMode::Playing && !hud_.is_any_text_editing()) {
                hud_.show_save_modal = !hud_.show_save_modal;
                if (hud_.show_save_modal) {
                    hud_.save_list = list_collex_saves(settings_.saves_dir);
                    hud_.show_stats = false; hud_.show_diplomacy = false; hud_.show_session_settings = false;
                }
            } else if (sym == SDLK_F4 && hud_.mode == AppMode::Playing && !hud_.is_any_text_editing()) {
                hud_.show_session_settings = !hud_.show_session_settings;
                if (hud_.show_session_settings) { hud_.show_stats = false; hud_.show_diplomacy = false; hud_.show_save_modal = false; }
            } else if (sym == SDLK_F5 && hud_.mode == AppMode::Playing && !hud_.is_any_text_editing()) {
                if (!is_lan_client_) {
                    std::string qpath = settings_.saves_dir + "/quicksave.collex";
                    std::string err;
                    if (save_collex_file(qpath, sim_.state(), hud_.player_nation, "quicksave", &err)) {
                        hud_.save_list = list_collex_saves(settings_.saves_dir);
                        show_toast(tr("Quick saved: quicksave.collex", "Быстрое сохранение: quicksave.collex"));
                    } else {
                        show_toast(std::string(tr("Quick save failed: ", "Ошибка сохранения: ")) + err);
                    }
                } else {
                    show_toast(tr("Only the host can save in LAN games", "В LAN сохранять может только хост"));
                }
            } else if (sym == SDLK_DELETE) {
                trigger_demolish_key();
            } else if (sym == SDLK_TAB && hud_.mode == AppMode::Playing && !hud_.selected_divisions.empty()) {
                hud_.show_comp_menu = !hud_.show_comp_menu;
            } else if (sym == SDLK_ESCAPE) {
                if (drop_install_pending_) {
                    drop_install_pending_ = false;
                    drop_install_path_.clear();
                } else if (hud_.targeting != TargetingMode::None) {
                    hud_.targeting = TargetingMode::None;
                    hud_.territory_selected_tiles.clear();
                    hud_.territory_remove_mode = false;
                }
                else if (hud_.recruit_mode != RecruitMode::None) {
                    hud_.recruit_mode = RecruitMode::None;
                }
                else if (hud_.disband_confirm_armed || hud_.disband_confirm_single_id != 0) {
                    hud_.disband_confirm_armed = false;
                    hud_.disband_confirm_single_id = 0;
                    hud_.disband_confirm_timer = 0.0f;
                }
                else if (hud_.demolish_confirm_slot >= 0) {
                    hud_.demolish_confirm_slot = -1;
                    hud_.demolish_confirm_tile = kInvalidTile;
                    hud_.demolish_confirm_timer = 0.0f;
                }
                else if (hud_.expanded_div_menu_tile != kInvalidTile) hud_.expanded_div_menu_tile = kInvalidTile;
                else if (hud_.show_comp_menu) hud_.show_comp_menu = false;
                else if (hud_.show_session_settings) hud_.show_session_settings = false;
                else if (hud_.show_diplomacy) hud_.show_diplomacy = false;
                else if (hud_.show_save_modal) { hud_.show_save_modal = false; hud_.editing_save_name = false; }
                else if (hud_.show_stats) hud_.show_stats = false;
                else if (!hud_.selected_divisions.empty() || !hud_.selected_ships.empty()) {
                    hud_.selected_divisions.clear();
                    hud_.selected_ships.clear();
                    hud_.inspect_tile_override = false;
                } else if (hud_.mode == AppMode::Playing) {
                    hud_.show_save_modal = true;
                    hud_.save_list = list_collex_saves(settings_.saves_dir);
                }
            } else if (hud_.mode == AppMode::Playing && !hud_.is_any_text_editing() && !kctrl && !kalt) {
                if (sym == SDLK_SPACE || sc == SDL_SCANCODE_P) {
                    hud_.paused = !hud_.paused;
                    show_toast(hud_.paused ? tr("Paused", "Пауза") : tr("Resumed", "Продолжено"));
                } else if (sym == SDLK_PLUS || sym == SDLK_EQUALS || sym == SDLK_KP_PLUS || sc == SDL_SCANCODE_RIGHTBRACKET) {
                    int ns = step_sim_speed(hud_.sim_speed, +1);
                    if (ns != hud_.sim_speed) {
                        hud_.sim_speed = ns;
                        show_toast(std::string(tr("Speed: ", "Скорость: ")) + std::to_string(ns) + "x");
                    }
                } else if (sym == SDLK_MINUS || sym == SDLK_KP_MINUS || sc == SDL_SCANCODE_LEFTBRACKET) {
                    int ns = step_sim_speed(hud_.sim_speed, -1);
                    if (ns != hud_.sim_speed) {
                        hud_.sim_speed = ns;
                        show_toast(std::string(tr("Speed: ", "Скорость: ")) + std::to_string(ns) + "x");
                    }
                } else if (!kshift && sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_5) {
                    int ns = sim_speed_for_slot(static_cast<int>(sc - SDL_SCANCODE_1) + 1);
                    hud_.sim_speed = ns;
                    show_toast(std::string(tr("Speed: ", "Скорость: ")) + std::to_string(ns) + "x");
                } else if (!kshift && sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_5) {
                    int ns = sim_speed_for_slot(static_cast<int>(sc - SDL_SCANCODE_KP_1) + 1);
                    hud_.sim_speed = ns;
                    show_toast(std::string(tr("Speed: ", "Скорость: ")) + std::to_string(ns) + "x");
                } else if (sc == SDL_SCANCODE_I) {
                    hud_.show_stats = !hud_.show_stats;
                    if (hud_.show_stats) { hud_.show_diplomacy = false; hud_.show_save_modal = false; hud_.show_session_settings = false; }
                } else if (sc == SDL_SCANCODE_R && !hud_.is_spectator) {
                    hud_.recruit_mode = (hud_.recruit_mode == RecruitMode::None) ? RecruitMode::Light : RecruitMode::None;
                    if (hud_.recruit_mode != RecruitMode::None) hud_.targeting = TargetingMode::None;
                } else if (sc == SDL_SCANCODE_Q && hud_.recruit_mode != RecruitMode::None) {
                    hud_.recruit_mode = (hud_.recruit_mode == RecruitMode::Light) ? RecruitMode::Heavy : RecruitMode::Light;
                } else if (sc == SDL_SCANCODE_V) {
                    cam_.set_zoom_immediate(cam_.zoom() > 0.5f ? 0.14f : 0.88f);
                } else if (sc == SDL_SCANCODE_H || sym == SDLK_HOME) {
                    focus_on_nation(hud_.player_nation);
                } else if (sc == SDL_SCANCODE_B) {
                    if (!hud_.selected_divisions.empty()) {
                        if (const auto* d = sim_.state().find_division(hud_.selected_divisions.front())) {
                            hud_.selected_tile = d->tile;
                        }
                    }
                    hud_.inspect_tile_override = !hud_.inspect_tile_override;
                } else if (sc == SDL_SCANCODE_G && hud_.selected_divisions.size() >= 2) {
                    GameCommand cmd;
                    cmd.type = CommandType::RallyMergeDivisions;
                    cmd.anchor_div_id = hud_.selected_divisions.front();
                    cmd.div_ids = hud_.selected_divisions;
                    dispatch_command(cmd);
                    show_toast(tr("Merging divisions...", "Объединение дивизий..."));
                }
            }
        }
        if (ev.type == SDL_KEYUP) {
            std::string kn = scancode_to_mod_key(ev.key.keysym.scancode);
            if (!kn.empty()) mod_mgr_.hook_on_key_up(sim_.state(), kn);
        }
        if (ev.type == SDL_MOUSEMOTION) {
            mouse_px_ = {static_cast<float>(ev.motion.x), static_cast<float>(ev.motion.y)};
            mod_mgr_.input_state_mut().mouse_x = mouse_px_.x;
            mod_mgr_.input_state_mut().mouse_y = mouse_px_.y;
            if (!settings_ui_state_.open && !lan_client_.has_pending_mod_prompt() && preview_mod_warning_.empty() &&
                !drop_install_pending_ && hud_.mode != AppMode::Editor) {
                TileId mh = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                mod_mgr_.input_state_mut().hovered_tile = mh;
                mod_mgr_.hook_on_mouse_move(sim_.state(), mouse_px_.x, mouse_px_.y, mh);
            }
            if (mmb_down_ && !mod_mgr_.camera_state().disable_vanilla_controls) {
                float dx = (mouse_px_.x - last_drag_px_.x) / std::max(1, win_w_);
                float dy = (mouse_px_.y - last_drag_px_.y) / std::max(1, win_h_);
                cam_.drag_screen(dx, dy);
                last_drag_px_ = mouse_px_;
            } else if (hud_.mode == AppMode::Editor && editor_painting_ && !editor_ui_.hits_ui(mouse_px_)) {
                Vec3 hit_pt;
                TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state(), &hit_pt);
                if (ht >= 0 && ht != editor_last_painted_tile_) {
                    editor_last_painted_tile_ = ht;
                    apply_editor_map_click(ht, hit_pt, false, true);
                }
            } else if (lmb_down_on_map_ && hud_.mode == AppMode::Playing &&
                       (hud_.targeting == TargetingMode::None || is_territory_targeting(hud_.targeting))) {
                if (!box_dragging_ && (mouse_px_ - lmb_press_px_).len_sq() > 36.0f) {
                    box_dragging_ = true;
                }
            } else if (rmb_down_on_map_ && hud_.mode == AppMode::Playing && is_territory_targeting(hud_.targeting)) {
                if (!rmb_box_dragging_ && (mouse_px_ - rmb_press_px_).len_sq() > 36.0f) {
                    rmb_box_dragging_ = true;
                }
            } else if (frontline_dragging_) {
                TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                if (ht >= 0 && sim_.state().tiles[ht].biome != Biome::Water) {
                    if (frontline_tiles_.empty() || frontline_tiles_.back() != ht) {
                        frontline_tiles_.push_back(ht);
                    }
                }
            } else if (waypoint_dragging_) {
                TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                if (ht >= 0 && sim_.state().tiles[ht].biome != Biome::Water) {
                    if (waypoint_drag_tiles_.empty() || waypoint_drag_tiles_.back() != ht) {
                        waypoint_drag_tiles_.push_back(ht);
                    }
                }
            }
        }
        if (ev.type == SDL_MOUSEWHEEL) {
            if (!settings_ui_state_.open && !lan_client_.has_pending_mod_prompt() && preview_mod_warning_.empty() && !drop_install_pending_) {
                if (hud_.mode != AppMode::Editor && mod_mgr_.hook_on_mouse_wheel(sim_.state(), static_cast<float>(ev.wheel.y))) {
                    continue;
                }
                bool scrolled_mod_log = false;
                for (const auto& [pid, lrect] : hud_.mod_panel_log_rects) {
                    if (lrect.contains(mouse_px_)) {
                        if (auto* p = mod_mgr_.find_panel(pid)) {
                            p->log_scroll = std::max(0, p->log_scroll + ev.wheel.y);
                            scrolled_mod_log = true;
                        }
                        break;
                    }
                }
                if (!scrolled_mod_log && !mod_mgr_.camera_state().disable_vanilla_controls) {
                    cam_.add_zoom_delta(ev.wheel.y * 0.085f * settings_.camera_zoom_speed);
                }
            }
        }
        if (ev.type == SDL_MOUSEBUTTONDOWN) {
            mouse_px_ = {static_cast<float>(ev.button.x), static_cast<float>(ev.button.y)};
            SDL_Keymod mod = SDL_GetModState();
            bool shift = (mod & KMOD_SHIFT) != 0;
            bool ctrl = (mod & KMOD_CTRL) != 0;
            bool alt = (mod & KMOD_ALT) != 0;

            if (ev.button.button == SDL_BUTTON_LEFT &&
                (settings_ui_state_.open || lan_client_.has_pending_mod_prompt() || !preview_mod_warning_.empty())) {
                lmb_clicked_ = true;
                lmb_held_ = true;
                continue;
            }
            if (settings_ui_state_.open || lan_client_.has_pending_mod_prompt() || !preview_mod_warning_.empty()) {
                continue;
            }
            if (!drop_install_pending_ && hud_.mode != AppMode::Editor) {
                if (ev.button.button == SDL_BUTTON_LEFT) mod_mgr_.input_state_mut().lmb = true;
                else if (ev.button.button == SDL_BUTTON_RIGHT) mod_mgr_.input_state_mut().rmb = true;
                else if (ev.button.button == SDL_BUTTON_MIDDLE) mod_mgr_.input_state_mut().mmb = true;
                if (!hud_renderer_.hits_ui(mouse_px_)) {
                    TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                    int mbtn = (ev.button.button == SDL_BUTTON_LEFT) ? 1 : (ev.button.button == SDL_BUTTON_RIGHT ? 2 : 3);
                    if (mod_mgr_.hook_on_mouse_down(sim_.state(), mouse_px_.x, mouse_px_.y, mbtn, ht)) {
                        continue;
                    }
                }
            }

            if (ev.button.button == SDL_BUTTON_MIDDLE) {
                mmb_down_ = true;
                last_drag_px_ = mouse_px_;
            } else if (hud_.mode == AppMode::Editor) {
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    lmb_clicked_ = true;
                    lmb_held_ = true;
                    if (!editor_ui_.hits_ui(mouse_px_)) {
                        editor_ui_state_.clear_text_focus();
                        Vec3 hit_pt;
                        TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state(), &hit_pt);
                        if (alt && ht >= 0) {
                            if (editor_.apply_eyedropper(sim_.state(), ht)) {
                                if (const auto* n = sim_.state().find_nation(editor_.selected_nation)) {
                                    editor_ui_state_.nat_hex_text = editor_color_to_hex(n->color);
                                }
                                show_toast("Пипетка [Alt+ЛКМ]");
                            }
                        } else if (ht >= 0) {
                            apply_editor_map_click(ht, hit_pt, false, false);
                            editor_painting_ = (editor_.brush_mode == EditorBrushMode::Paint &&
                                                (editor_.tab == EditorTab::Terrain || editor_.tab == EditorTab::Nations));
                            editor_last_painted_tile_ = ht;
                        }
                    }
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    if (!editor_ui_.hits_ui(mouse_px_)) {
                        Vec3 hit_pt;
                        TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state(), &hit_pt);
                        if (ht >= 0) apply_editor_map_click(ht, hit_pt, true, false);
                    }
                }
            } else if (ev.button.button == SDL_BUTTON_LEFT) {
                lmb_clicked_ = true;
                lmb_held_ = true;
                if (!hud_renderer_.hits_ui(mouse_px_)) {
                    lmb_down_on_map_ = true;
                    box_dragging_ = false;
                    lmb_press_px_ = mouse_px_;
                }
            } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                if (hud_renderer_.hits_ui(mouse_px_)) continue;
                TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                if (hud_.mode == AppMode::Playing && is_territory_targeting(hud_.targeting)) {
                    rmb_down_on_map_ = true;
                    rmb_box_dragging_ = false;
                    rmb_press_px_ = mouse_px_;
                } else if (alt && hud_.mode == AppMode::Playing && !hud_.selected_divisions.empty()) {
                    frontline_dragging_ = true;
                    frontline_tiles_.clear();
                    if (ht >= 0 && sim_.state().tiles[ht].biome != Biome::Water) frontline_tiles_.push_back(ht);
                } else if (shift && !ctrl && hud_.mode == AppMode::Playing && !hud_.selected_divisions.empty() &&
                           hud_.targeting == TargetingMode::None) {
                    waypoint_dragging_ = true;
                    waypoint_drag_tiles_.clear();
                    if (ht >= 0 && sim_.state().tiles[ht].biome != Biome::Water) waypoint_drag_tiles_.push_back(ht);
                } else {
                    handle_map_click_rmb(ht, mouse_px_, shift, ctrl, alt);
                }
            }
        }
        if (ev.type == SDL_MOUSEBUTTONUP) {
            SDL_Keymod mod = SDL_GetModState();
            bool shift = (mod & KMOD_SHIFT) != 0;
            mouse_px_ = {static_cast<float>(ev.button.x), static_cast<float>(ev.button.y)};

            if (ev.button.button == SDL_BUTTON_MIDDLE) mmb_down_ = false;
            if (ev.button.button == SDL_BUTTON_LEFT) mod_mgr_.input_state_mut().lmb = false;
            else if (ev.button.button == SDL_BUTTON_RIGHT) mod_mgr_.input_state_mut().rmb = false;
            else if (ev.button.button == SDL_BUTTON_MIDDLE) mod_mgr_.input_state_mut().mmb = false;
            if (!settings_ui_state_.open && !lan_client_.has_pending_mod_prompt() && preview_mod_warning_.empty() &&
                !drop_install_pending_ && hud_.mode != AppMode::Editor) {
                TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                int mbtn = (ev.button.button == SDL_BUTTON_LEFT) ? 1 : (ev.button.button == SDL_BUTTON_RIGHT ? 2 : 3);
                mod_mgr_.hook_on_mouse_up(sim_.state(), mouse_px_.x, mouse_px_.y, mbtn, ht);
            }
            if (ev.button.button == SDL_BUTTON_LEFT) {
                lmb_held_ = false;
                if (editor_painting_) {
                    editor_painting_ = false;
                    editor_last_painted_tile_ = kInvalidTile;
                }
                if (box_dragging_) {
                    if (is_territory_targeting(hud_.targeting)) {
                        apply_territory_box_select(lmb_press_px_, mouse_px_, hud_.territory_remove_mode || shift);
                    } else {
                        finish_box_selection(shift);
                    }
                    box_dragging_ = false;
                    lmb_down_on_map_ = false;
                } else if (lmb_down_on_map_) {
                    lmb_down_on_map_ = false;
                    if (!hud_renderer_.hits_ui(mouse_px_)) {
                        TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                        DivisionId pd = (hud_.mode == AppMode::Playing) ? pick_friendly_division_px(mouse_px_, ht) : 0;
                        bool is_dbl = (pd != 0 && pd == last_lmb_click_div_ && (time_s_ - last_lmb_click_time_) < 0.35f);
                        last_lmb_click_div_ = pd;
                        last_lmb_click_time_ = time_s_;
                        handle_map_click_lmb(ht, mouse_px_, shift, is_dbl);
                    }
                }
            }
            if (ev.button.button == SDL_BUTTON_RIGHT) {
                if (rmb_box_dragging_) {
                    rmb_box_dragging_ = false;
                    rmb_down_on_map_ = false;
                    if (is_territory_targeting(hud_.targeting)) {
                        apply_territory_box_select(rmb_press_px_, mouse_px_, true);
                    }
                } else if (rmb_down_on_map_) {
                    rmb_down_on_map_ = false;
                    if (!hud_renderer_.hits_ui(mouse_px_)) {
                        TileId ht = cam_.pick_tile(mouse_px_, static_cast<float>(win_w_), static_cast<float>(win_h_), sim_.state());
                        handle_map_click_rmb(ht, mouse_px_, shift, (mod & KMOD_CTRL) != 0, (mod & KMOD_ALT) != 0);
                    }
                } else if (frontline_dragging_) {
                    frontline_dragging_ = false;
                    if (!frontline_tiles_.empty()) {
                        GameCommand cmd;
                        cmd.type = CommandType::DistributeFrontline;
                        cmd.div_ids = hud_.selected_divisions;
                        cmd.path_tiles = frontline_tiles_;
                        dispatch_command(cmd);
                        show_toast("Дивизии распределены по линии фронта");
                    }
                    frontline_tiles_.clear();
                } else if (waypoint_dragging_) {
                    waypoint_dragging_ = false;
                    if (!waypoint_drag_tiles_.empty()) {
                        GameCommand cmd;
                        cmd.type = CommandType::QueueWaypoints;
                        cmd.div_ids = hud_.selected_divisions;
                        cmd.path_tiles = waypoint_drag_tiles_;
                        cmd.accept = true;
                        dispatch_command(cmd);
                        show_toast(waypoint_drag_tiles_.size() > 1
                                       ? "Плановый маршрут захвата задан"
                                       : "Точка добавлена в очередь маршрута");
                    }
                    waypoint_drag_tiles_.clear();
                }
            }
        }
    }
}

void App::update(float dt) {
    last_dt_ = dt;
    time_s_ += dt;
    text_edit_.blink_t += dt;
    if (hud_.toast_timer > 0.0f) hud_.toast_timer = std::max(0.0f, hud_.toast_timer - dt);
    if (hud_.demolish_confirm_timer > 0.0f) {
        hud_.demolish_confirm_timer = std::max(0.0f, hud_.demolish_confirm_timer - dt);
        if (hud_.demolish_confirm_timer <= 0.0f) {
            hud_.demolish_confirm_slot = -1;
            hud_.demolish_confirm_tile = kInvalidTile;
        }
    }
    if (hud_.disband_confirm_timer > 0.0f) {
        hud_.disband_confirm_timer = std::max(0.0f, hud_.disband_confirm_timer - dt);
        if (hud_.disband_confirm_timer <= 0.0f) {
            hud_.disband_confirm_armed = false;
            hud_.disband_confirm_single_id = 0;
        }
    }

    // WASD / Arrow camera pan in pure screen space (right = +D, up = +W)
    bool any_text_focus = settings_ui_state_.open
                        ? settings_ui_state_.any_text_editing()
                        : ((hud_.mode == AppMode::Editor)
                               ? editor_ui_state_.any_text_editing()
                               : (hud_.editing_name || hud_.editing_ip || hud_.editing_save_name ||
                                  hud_.editing_saves_dir || hud_.editing_seed || hud_.editing_room_name ||
                                  hud_.editing_host_port || hud_.editing_host_password || hud_.editing_join_password));
    if (!any_text_focus && !mod_mgr_.camera_state().disable_vanilla_controls) {
        const Uint8* keys = SDL_GetKeyboardState(nullptr);
        float rx = 0.0f, ry = 0.0f;
        if (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT]) rx += 1.0f;
        if (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT]) rx -= 1.0f;
        if (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP]) ry += 1.0f;
        if (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN]) ry -= 1.0f;
        if (rx != 0.0f || ry != 0.0f) {
            float pan_spd = 0.58f * settings_.camera_pan_speed;
            cam_.move_view(rx * dt * pan_spd, ry * dt * pan_spd);
        }
    }

    // Real-time mod lifecycle ticks (run on pause and on LAN clients)
    real_time_s_ += dt;
    mod_mgr_.set_real_time(real_time_s_);
    mod_mgr_.set_shaders_allowed(settings_.allow_mod_shaders);
    mod_mgr_.set_net_context(!is_lan_client_, is_lan_client_,
                             is_lan_client_ ? lan_client_.assigned_peer_id()
                                            : (lan_host_.is_running() ? kPeerHost : 0));
    if (lan_host_.is_running()) {
        mod_mgr_.set_peer_nations(lan_host_.collect_peer_nations());
    } else if (!is_lan_client_) {
        std::unordered_map<uint32_t, NationId> sp;
        if (!hud_.is_spectator && hud_.player_nation != kNeutralNation) sp[kPeerHost] = hud_.player_nation;
        mod_mgr_.set_peer_nations(sp);
    }
    if (hud_.mode != last_hook_mode_) {
        last_hook_mode_ = hud_.mode;
        mod_mgr_.hook_on_mode_change(sim_.state(), app_mode_name(hud_.mode));
    }
    mod_mgr_.hook_on_ui_tick(sim_.state(), dt);
    sync_mod_audio_and_net();
    auto mod_toasts = mod_mgr_.drain_toasts();
    if (!mod_toasts.empty()) {
        show_toast(mod_toasts.back().text);
    }

    if (hud_.mode == AppMode::Editor && editor_.consume_mesh_dirty()) {
        world_renderer_.rebuild_static_mesh(sim_.state());
    }
    if (sim_.state().planet_mesh_dirty) {
        sim_.state().planet_mesh_dirty = false;
        world_renderer_.rebuild_static_mesh(sim_.state());
        hud_.selected_tile = kInvalidTile;
        hud_.selected_divisions.clear();
        hud_.selected_ships.clear();
        hud_.expanded_div_menu_tile = kInvalidTile;
    }
    if (settings_ui_state_.uninstall_confirm_timer > 0.0f) {
        settings_ui_state_.uninstall_confirm_timer = std::max(0.0f, settings_ui_state_.uninstall_confirm_timer - dt);
        if (settings_ui_state_.uninstall_confirm_timer <= 0.0f) settings_ui_state_.uninstall_confirm_id.clear();
    }
    mod_mgr_.set_ui_context(hud_.player_nation, hud_.selected_tile);
    auto& mcam = mod_mgr_.camera_state_mut();
    if (mcam.dirty_pose) {
        cam_.set_lon_lat(mcam.lon, mcam.lat);
        mcam.dirty_pose = false;
    }
    if (mcam.dirty_zoom) {
        if (mcam.zoom_immediate) cam_.set_zoom_immediate(mcam.target_zoom);
        else cam_.add_zoom_delta(mcam.target_zoom - cam_.target_zoom());
        mcam.dirty_zoom = false;
    }
    cam_.update(dt);
    mcam.lon = cam_.lon();
    mcam.lat = cam_.lat();
    mcam.zoom = cam_.zoom();
    mcam.target_zoom = cam_.target_zoom();
    mcam.morph_t = cam_.morph_t();

    if (!is_lan_client_) {
        if (sim_.state().mod_pause_req_dirty) {
            hud_.paused = sim_.state().mod_pause_req;
            sim_.state().mod_pause_req_dirty = false;
        }
        if (sim_.state().mod_speed_req > 0) {
            hud_.sim_speed = normalize_sim_speed(sim_.state().mod_speed_req);
            sim_.state().mod_speed_req = 0;
        }
    }

    // Prune dead selected divisions & sunk ships
    hud_.selected_divisions.erase(
        std::remove_if(hud_.selected_divisions.begin(), hud_.selected_divisions.end(),
                       [&](DivisionId id) {
                           const auto* d = sim_.state().find_division(id);
                           return !d || d->embarked || d->is_empty();
                       }),
        hud_.selected_divisions.end());
    hud_.selected_ships.erase(
        std::remove_if(hud_.selected_ships.begin(), hud_.selected_ships.end(),
                       [&](NavalUnitId id) {
                           const auto* s = sim_.state().find_naval(id);
                           return !s || s->hp <= 0.0f || s->owner != hud_.player_nation;
                       }),
        hud_.selected_ships.end());

    // Network & authoritative simulation tick
    if (is_lan_client_) {
        bool snap = false, lobby_upd = false, full_reload = false;
        bool started = lan_client_.tick(dt, sim_, snap, lobby_upd, full_reload);
        if (lan_client_.consume_mods_installed_flag()) {
            for (const auto& m : lan_client_.pending_host_mods()) {
                settings_.set_mod_enabled(m.id, true);
            }
            save_settings(settings_);
            reload_mods();
            show_toast(tr("Host mods verified & loaded", "Моды хоста проверены и загружены"));
        }
        if (lan_was_connecting_ && lan_client_.is_connected()) {
            lan_was_connecting_ = false;
            show_toast("Подключено к комнате!");
        }
        if (hud_.mode == AppMode::Playing) {
            float cli_rate = hud_.paused ? 0.0f : (kBaseSimRate * static_cast<float>(hud_.sim_speed));
            sim_.advance_client_visuals(dt, cli_rate);
        }
        if (!lan_client_.is_connected() && !lan_client_.is_connecting()) {
            std::string disc_err = lan_client_.last_error();
            is_lan_client_ = false;
            lan_was_connecting_ = false;
            hud_.lan_rtt_ms = -1;
            clear_transient_overlays();
            sim_.state().vfx_events.clear();
            sim_.state().missiles.clear();
            if (hud_.mode == AppMode::Playing) {
                hud_.mode = AppMode::Lobby;
                hud_.paused = false;
                regenerate_world(world_cfg_);
                cam_.set_zoom_immediate(0.14f);
            }
            show_toast(disc_err.empty() ? "Соединение с хостом потеряно" : disc_err);
            return;
        }
        hud_.lan_rtt_ms = lan_client_.is_connected() ? lan_client_.rtt_ms() : -1;
        hud_.is_spectator = lan_client_.is_spectator();
        hud_.lobby_ready = lan_client_.is_ready();
        if (snap) {
            hud_.sim_speed = sim_.state().host_sim_speed;
            hud_.paused = sim_.state().host_paused;
        }
        if (full_reload) {
            clear_transient_overlays();
            sync_world_cfg_from_state();
            world_renderer_.rebuild_static_mesh(sim_.state());
            hud_.player_nation = lan_client_.assigned_nation();
            bool stay_in_lobby = (hud_.mode == AppMode::Lobby &&
                                  (lan_client_.last_reload_was_lobby() || !lan_client_.lobby_state().game_started));
            if (!stay_in_lobby) {
                hud_.mode = AppMode::Playing;
            }
            sync_custom_nation_fields();
            if (!hud_.is_spectator) focus_on_nation(hud_.player_nation);
            if (stay_in_lobby) {
                show_toast(std::string(tr("Host loaded map: ", "Загружена карта хоста: ")) +
                           (sim_.state().scenario_meta.is_scenario ? sim_.state().scenario_meta.name : sim_.state().seed_text));
            } else {
                show_toast("Мир синхронизирован с хостом");
            }
        }
        if (lobby_upd && hud_.mode == AppMode::Lobby) {
            const auto& ls = lan_client_.lobby_state();
            const auto& hw = ls.world_cfg;
            bool world_changed = (hw.seed != world_cfg_.seed ||
                                  hw.freq_n != world_cfg_.freq_n ||
                                  hw.num_nations != world_cfg_.num_nations ||
                                  sim_.state().scenario_meta.is_scenario != ls.is_custom_scenario ||
                                  std::abs(hw.water_fraction - world_cfg_.water_fraction) > 0.005f ||
                                  std::abs(hw.highland_fraction - world_cfg_.highland_fraction) > 0.005f ||
                                  std::abs(hw.neutral_fraction - world_cfg_.neutral_fraction) > 0.005f ||
                                  std::abs(hw.continent_scale - world_cfg_.continent_scale) > 0.005f ||
                                  std::abs(hw.polar_ocean_bias - world_cfg_.polar_ocean_bias) > 0.005f ||
                                  std::abs(hw.deposit_richness_bias - world_cfg_.deposit_richness_bias) > 0.005f ||
                                  hw.economy_richness != world_cfg_.economy_richness);
            if (!ls.is_custom_scenario && ls.world_hash == 0 && world_changed) {
                world_cfg_ = hw;
                hud_.seed_input_text = world_cfg_.seed_text;
                sim_.new_game(world_cfg_, ls.assigned_nation);
                world_renderer_.rebuild_static_mesh(sim_.state());
            }
            sim_.state().rules = ls.rules;
            sim_.state().difficulty = ls.difficulty;
            hud_.player_nation = ls.assigned_nation;
            for (const auto& ln : ls.nations) {
                if (auto* n = sim_.state().find_nation(ln.id)) {
                    n->name = ln.name;
                    n->color = ln.color;
                    n->playable = ln.playable;
                    n->controller = ln.taken_by_player ? ControllerType::Human : ControllerType::AI;
                    n->controller_peer_id = ln.controller_peer_id;
                    n->disconnected_human = ln.disconnected_human;
                }
            }
            if (!hud_.editing_name) sync_custom_nation_fields();
        }
        if (started) {
            clear_transient_overlays();
            hud_.mode = AppMode::Playing;
            last_sound_seq_ = 0;
            mod_mgr_.hook_on_match_start(sim_.state());
            if (!hud_.is_spectator) focus_on_nation(hud_.player_nation);
            if (cam_.zoom() < 0.45f) cam_.add_zoom_delta(0.45f);
        }
    } else {
        hud_.lan_rtt_ms = -1;
        if (hud_.mode == AppMode::Playing && !hud_.paused && !sim_.state().game_over) {
            float sim_dt = std::min(dt * kBaseSimRate * static_cast<float>(hud_.sim_speed), 0.40f);
            int steps = clamp_val(static_cast<int>(std::ceil(sim_dt / 0.025f)), 1, 16);
            float sub_dt = sim_dt / static_cast<float>(steps);
            for (int i = 0; i < steps; ++i) {
                ai_.update(sim_, sub_dt);
                sim_.step(sub_dt);
            }
        }
        sim_.state().host_sim_speed = static_cast<uint8_t>(hud_.sim_speed);
        sim_.state().host_paused = hud_.paused;
        if (lan_host_.is_running()) {
            lan_host_.tick(dt, sim_, hud_.mode == AppMode::Playing, world_cfg_);
        }
    }
}

void App::render_frame() {
    SDL_GL_GetDrawableSize(window_, &fb_w_, &fb_h_);
    float vw = static_cast<float>(win_w_);
    float vh = static_cast<float>(win_h_);

    TileId hovered = cam_.pick_tile(mouse_px_, vw, vh, sim_.state());

    WorldRenderInput wri;
    wri.hovered_tile = hovered;
    wri.selected_tile = (hud_.mode == AppMode::Editor) ? editor_.selected_tile : hud_.selected_tile;
    wri.player_nation = hud_.player_nation;
    wri.selected_divisions = hud_.selected_divisions;
    wri.selected_ships = hud_.selected_ships;
    wri.is_spectator = hud_.is_spectator;
    wri.frontline_preview = frontline_tiles_;
    wri.is_frontline_dragging = frontline_dragging_;
    wri.waypoint_preview = waypoint_drag_tiles_;
    wri.is_waypoint_dragging = waypoint_dragging_;
    wri.is_box_selecting = box_dragging_ || rmb_box_dragging_;
    wri.box_start_px = rmb_box_dragging_ ? rmb_press_px_ : lmb_press_px_;
    wri.box_end_px = mouse_px_;
    if (rmb_box_dragging_ || (box_dragging_ && is_territory_targeting(hud_.targeting) && hud_.territory_remove_mode)) {
        wri.box_select_color = Color4::from_hex(0xEF4444);
    } else if (box_dragging_ && is_territory_targeting(hud_.targeting)) {
        wri.box_select_color = (hud_.targeting == TargetingMode::SelectTerritoryOffer)
                             ? Color4::from_hex(0x059669)
                             : (hud_.targeting == TargetingMode::SelectTerritoryRequest
                                    ? Color4::from_hex(0x0284C7)
                                    : Color4::from_hex(0xDC2626));
    } else {
        wri.box_select_color = Color4::from_hex(0x0EA5E9);
    }
    wri.is_targeting = (hud_.targeting != TargetingMode::None);
    if (is_territory_targeting(hud_.targeting)) {
        wri.territory_highlight_tiles = hud_.territory_selected_tiles;
        wri.territory_highlight_color = (hud_.targeting == TargetingMode::SelectTerritoryOffer)
                                      ? Color4::from_hex(0x10B981)
                                      : (hud_.targeting == TargetingMode::SelectTerritoryRequest
                                             ? Color4::from_hex(0x0EA5E9)
                                             : Color4::from_hex(0xEF4444));
    } else if (!hud_.preview_proposal_tiles.empty()) {
        wri.territory_highlight_tiles = hud_.preview_proposal_tiles;
        wri.territory_highlight_color = Color4::from_hex(0xF59E0B);
    }
    wri.in_lobby = (hud_.mode == AppMode::Lobby);
    wri.in_editor = (hud_.mode == AppMode::Editor);
    wri.show_miniatures = settings_.show_miniatures;
    wri.recruit_overlay_mode = (hud_.mode == AppMode::Playing && !hud_.is_spectator)
                             ? static_cast<uint8_t>(hud_.recruit_mode) : 0;
    hud_.hovered_tile_last = hovered;
    if (hud_.mode == AppMode::Playing && hud_.targeting == TargetingMode::LaunchNuke &&
        hovered >= 0 && hovered < static_cast<TileId>(sim_.state().tiles.size())) {
        wri.nuke_preview_tiles.push_back(hovered);
        for (TileId nb : sim_.state().tiles[static_cast<size_t>(hovered)].neighbors) {
            if (nb >= 0) wri.nuke_preview_tiles.push_back(nb);
        }
        bool ok_nuke = can_launch_nuke_at(sim_.state(), hud_.player_nation, hovered);
        wri.nuke_preview_color = ok_nuke ? Color4::from_hex(0xF97316) : Color4::from_hex(0xDC2626);
    }
    wri.textures = &textures_;
    wri.theme = &mod_mgr_.merged_ui_theme();
    wri.tex_pack = &mod_mgr_.merged_texture_pack();
    wri.mod_mgr = &mod_mgr_;
    wri.allow_mod_shaders = settings_.allow_mod_shaders;
    mod_mgr_.hook_on_draw_world(sim_.state(), last_dt_);
    if (wri.in_editor && hovered >= 0 && !editor_ui_.hits_ui(mouse_px_) && !hits_any_modal(mouse_px_)) {
        wri.editor_brush_preview = editor_.collect_brush_tiles(sim_.state(), hovered);
    }

    world_renderer_.render_world_and_blur(sim_.state(), cam_, fb_w_, fb_h_, time_s_, wri);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, fb_w_, fb_h_);
    bool shift_now = (SDL_GetModState() & KMOD_SHIFT) != 0;
    ui_renderer_.begin_frame(vw, vh, world_renderer_.blurred_scene_tex(), fb_w_, fb_h_, &text_edit_, time_s_, shift_now);
    font_.begin_frame(vw, vh);

    world_renderer_.render_world_markers(sim_.state(), cam_, ui_renderer_, font_, vw, vh, wri);

    modal_blocked_rects_.clear();
    const bool syncing_lan_map = is_lan_client_ && lan_client_.is_connected() && lan_client_.is_syncing_map();
    const bool modal_blocks = settings_ui_state_.open || lan_client_.has_pending_mod_prompt() ||
                              !preview_mod_warning_.empty() || drop_install_pending_ || syncing_lan_map;
    const bool bg_clicked = modal_blocks ? false : lmb_clicked_;
    const bool bg_held = modal_blocks ? false : lmb_held_;

    if (hud_.mode == AppMode::Editor) {
        EditorUiAction eact;
        editor_ui_.render(sim_.state(), editor_, editor_ui_state_, ui_renderer_, font_, vw, vh,
                          mouse_px_, bg_clicked, bg_held, hovered, cam_.zoom(), eact);
        if (hud_.toast_timer > 0.0f && !hud_.status_toast.empty()) {
            Vec2 sz = font_.measure_text(hud_.status_toast, 12, true);
            Rect tr{vw * 0.5f - sz.x * 0.5f - 18.0f, vh - 102.0f, sz.x + 36.0f, 28.0f};
            ui_renderer_.draw_glass_panel(tr, 14.0f, {0.97f, 0.99f, 1.0f, 0.88f}, {1, 1, 1, 0.94f}, 0.12f);
            font_.draw_text_centered(hud_.status_toast, tr.x + tr.w * 0.5f, tr.y + 14.0f, 12, Color4::from_hex(0x0F172A), true);
        }
        handle_editor_action(eact);
    } else {
        if (hud_.expanded_div_menu_tile != kInvalidTile &&
            hud_.expanded_div_menu_tile >= 0 &&
            hud_.expanded_div_menu_tile < static_cast<TileId>(sim_.state().tiles.size())) {
            const auto& st = sim_.state();
            // Follow selected divisions seamlessly when they complete a step onto a new hex
            bool any_here = false;
            for (const auto& d : st.divisions) {
                if (!d.embarked && !d.is_empty() && d.tile == hud_.expanded_div_menu_tile) {
                    any_here = true;
                    break;
                }
            }
            if (!any_here && !hud_.selected_divisions.empty()) {
                TileId common_t = kInvalidTile;
                bool single_t = true;
                for (DivisionId did : hud_.selected_divisions) {
                    const auto* d = st.find_division(did);
                    if (!d || d->embarked || d->is_empty()) continue;
                    if (common_t == kInvalidTile) common_t = d->tile;
                    else if (common_t != d->tile) { single_t = false; break; }
                }
                if (single_t && common_t >= 0 && common_t < static_cast<TileId>(st.tiles.size())) {
                    hud_.expanded_div_menu_tile = common_t;
                }
            }
            Vec3 avg_pos{0, 0, 0};
            float avg_alt = 0.0f;
            int cnt_sel = 0, cnt_all = 0;
            Vec3 sel_pos{0, 0, 0};
            float sel_alt = 0.0f;
            for (const auto& d : st.divisions) {
                if (d.embarked || d.is_empty() || d.tile != hud_.expanded_div_menu_tile) continue;
                const auto& t0 = st.tiles[static_cast<size_t>(d.tile)];
                float a0 = (t0.biome == Biome::Highlands) ? 0.62f : 0.35f;
                Vec3 dp = t0.center;
                float da = a0;
                if (d.next_tile >= 0 && d.next_tile < static_cast<TileId>(st.tiles.size())) {
                    const auto& t1 = st.tiles[static_cast<size_t>(d.next_tile)];
                    float a1 = (t1.biome == Biome::Highlands) ? 0.62f : 0.35f;
                    float mp = clamp_val(d.move_progress, 0.0f, 1.0f);
                    dp = slerp_unit(t0.center, t1.center, mp);
                    da = a0 + (a1 - a0) * mp;
                }
                avg_pos = avg_pos + dp;
                avg_alt += da;
                ++cnt_all;
                if (std::find(hud_.selected_divisions.begin(), hud_.selected_divisions.end(), d.id) != hud_.selected_divisions.end()) {
                    sel_pos = sel_pos + dp;
                    sel_alt += da;
                    ++cnt_sel;
                }
            }
            Vec3 use_pos = st.tiles[static_cast<size_t>(hud_.expanded_div_menu_tile)].center;
            float use_alt = (st.tiles[static_cast<size_t>(hud_.expanded_div_menu_tile)].biome == Biome::Highlands) ? 0.62f : 0.35f;
            if (cnt_sel > 0 && sel_pos.len() > 1e-4f) {
                use_pos = sel_pos.normalized();
                use_alt = sel_alt / static_cast<float>(cnt_sel);
            } else if (cnt_all > 0 && avg_pos.len() > 1e-4f) {
                use_pos = avg_pos.normalized();
                use_alt = avg_alt / static_cast<float>(cnt_all);
            }
            Vec2 sp{};
            if (cam_.project_to_screen(use_pos, use_alt, vw, vh, sp)) {
                hud_.expanded_div_menu_anchor_px = sp;
            }
        }
        HudAction act;
        hud_.hud_vis = &mod_mgr_.hud_visibility();
        hud_.mod_canvas = &mod_mgr_.canvas_cmds();
        mod_mgr_.hook_on_draw_ui(sim_.state(), vw, vh);
        hud_renderer_.render(sim_.state(), hud_, world_cfg_, ui_renderer_, font_, vw, vh,
                             mouse_px_, bg_clicked, bg_held, lan_host_, lan_client_,
                             cam_.zoom(), act);
        handle_hud_action(act);
    }

    SettingsUiAction sact;
    if (settings_ui_state_.open) {
        settings_ui_.draw_settings_modal(settings_, settings_ui_state_, mod_mgr_,
                                         ui_renderer_, font_, vw, vh, mouse_px_,
                                         lmb_clicked_, lmb_held_, modal_blocked_rects_, sact);
    }
    const auto& warn_mods = !preview_mod_warning_.empty() ? preview_mod_warning_ : lan_client_.pending_host_mods();
    if (!warn_mods.empty() && (!preview_mod_warning_.empty() || lan_client_.has_pending_mod_prompt())) {
        settings_ui_.draw_mod_warning_modal(warn_mods,
                                            lan_client_.is_downloading_mods(),
                                            lan_client_.mod_download_progress(),
                                            ui_renderer_, font_, vw, vh, mouse_px_,
                                            lmb_clicked_, modal_blocked_rects_, sact);
    }
    if (drop_install_pending_) {
        settings_ui_.draw_drop_install_modal(drop_install_desc_, drop_install_path_,
                                             ui_renderer_, font_, vw, vh, mouse_px_,
                                             lmb_clicked_, modal_blocked_rects_, sact);
    }
    if (syncing_lan_map) {
        Rect card{vw * 0.5f - 180.0f, vh * 0.5f - 68.0f, 360.0f, 136.0f};
        modal_blocked_rects_.push_back(card);
        ui_renderer_.draw_solid_rect({0.0f, 0.0f, vw, vh}, 0.0f, {0.06f, 0.09f, 0.14f, 0.34f});
        ui_renderer_.draw_glass_panel(card, 18.0f, {0.97f, 0.99f, 1.0f, 0.94f}, {1.0f, 1.0f, 1.0f, 0.96f}, 0.22f);
        Vec2 sc{card.x + card.w * 0.5f, card.y + 44.0f};
        float ang = time_s_ * 4.6f;
        ui_renderer_.draw_arc_aa(sc, 20.0f, 3.8f, 0.0f, kTwoPi, Color4::from_hex(0xCBD5E1, 0.85f));
        ui_renderer_.draw_arc_aa(sc, 20.0f, 3.8f, ang, ang + kPi * 1.30f, Color4::from_hex(0x0284C7));
        font_.draw_text_centered(tr("Syncing map with host...", "Загрузка и проверка карты..."),
                                 sc.x, card.y + 84.0f, 13, Color4::from_hex(0x0F172A), true);
        float pct = lan_client_.map_sync_progress();
        char pbuf[48];
        if (pct > 0.01f) {
            std::snprintf(pbuf, sizeof(pbuf), "%d%%", static_cast<int>(std::round(pct * 100.0f)));
            font_.draw_text_centered(pbuf, sc.x, card.y + 106.0f, 11, Color4::from_hex(0x0284C7), true);
        } else {
            font_.draw_text_centered(tr("Verifying world hash...", "Проверка целостности мира..."),
                                     sc.x, card.y + 106.0f, 10, Color4::from_hex(0x64748B), false);
        }
    }
    handle_settings_action(sact);

    SDL_GL_SwapWindow(window_);
}

void App::run() {
    auto last = std::chrono::steady_clock::now();
    while (running_) {
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        dt = clamp_val(dt, 0.001f, 0.05f);

        handle_events();
        if (!running_) break;
        update(dt);
        render_frame();
    }
}

bool App::save_framebuffer_ppm(const std::string& path) {
    glFinish();
    std::vector<uint8_t> pixels(static_cast<size_t>(fb_w_) * fb_h_ * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, fb_w_, fb_h_, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        std::fprintf(stderr, "[GL] Error during screenshot readback: 0x%x\n", err);
    }

    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "P6\n" << fb_w_ << " " << fb_h_ << "\n255\n";
    // Flip vertically from GL bottom-left origin to top-left
    for (int y = fb_h_ - 1; y >= 0; --y) {
        out.write(reinterpret_cast<const char*>(pixels.data() + static_cast<size_t>(y) * fb_w_ * 3), fb_w_ * 3);
    }
    return true;
}

bool App::run_screenshot_test(const std::string& output_dir) {
    std::filesystem::create_directories(output_dir);
    set_language(Language::En);
    settings_.language = Language::En;

    world_cfg_.freq_n = 8;
    world_cfg_.num_nations = 4;
    world_cfg_.water_fraction = 0.50f;
    world_cfg_.grant_default_kit = true;
    regenerate_world(world_cfg_);

    // Shot 1: English Lobby + Game Settings modal on Mods tab
    hud_.mode = AppMode::Lobby;
    hud_.lobby_tab = LobbyTab::Singleplayer;
    hud_.is_spectator = false;
    hud_.show_session_settings = false;
    settings_ui_state_.open = true;
    settings_ui_state_.tab = 3;
    settings_ui_state_.sync_from_settings(settings_);
    preview_mod_warning_.clear();
    cam_.set_zoom_immediate(-0.45f);
    focus_on_nation(hud_.player_nation);
    mouse_px_ = {640.0f, 360.0f};
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/01_en_lobby_and_settings_mods.ppm")) return false;

    // Shot 2: Session Settings modal on Units & Mechanics tab (12 toggles, no redundant nuke buttons)
    settings_ui_state_.open = false;
    hud_.show_session_settings = true;
    hud_.session_settings_tab = 2;
    sim_.state().rules.set_mechanic_disabled(MechanicFlag::DisableNukeLaunch, true);
    sim_.state().rules.set_mechanic_disabled(MechanicFlag::DisableCargoPlanes, true);
    sim_.state().rules.set_building_disabled(BuildingType::MissileSilo, false);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/02_session_settings_units_mechanics.ppm")) return false;

    // Shot 3: World Editor showing bottom quick-palette (Water/Plains/Hills/Neutral/Nation)
    hud_.show_session_settings = false;
    sim_.state().rules.reset_defaults();
    enter_editor_mode(true, EditorTab::Generator);
    editor_.tab = EditorTab::Buildings;
    cam_.set_zoom_immediate(0.42f);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/03_editor_bottom_quick_palette.ppm")) return false;

    // Shot 4: Host LAN lobby with custom TCP port & room password
    hud_.mode = AppMode::Lobby;
    hud_.lobby_tab = LobbyTab::HostLan;
    hud_.lobby_right_tab = 0;
    hud_.room_name_text = "CollapseHex LAN Room";
    hud_.host_port_text = "28450";
    hud_.host_password_text = "secret";
    lan_host_.set_password(hud_.host_password_text);
    lan_host_.start(28450, hud_.room_name_text, 0);
    lan_host_.set_host_nation(hud_.player_nation);
    lan_host_.set_host_ready(false);
    lan_host_.set_allow_midgame_join(true);
    cam_.set_zoom_immediate(-0.45f);
    render_frame();
    render_frame();
    bool ok4 = save_framebuffer_ppm(output_dir + "/04_lan_host_port_password.ppm");
    lan_host_.stop();
    if (!ok4) return false;

    // Shot 5: Host Mod Download Security Warning modal (no auto-install)
    preview_mod_warning_.clear();
    mods::ModDescriptor sample_mod;
    sample_mod.id = "solar_expansion";
    sample_mod.name = "Solar Expansion Pack";
    sample_mod.version = "1.2.0";
    sample_mod.author = "Community";
    sample_mod.description = "Adds Solar Relay building, custom VFX beam, and orbital preset.";
    sample_mod.total_bytes = 42 * 1024;
    sample_mod.caps = mods::ModCap_Buildings | mods::ModCap_Effects | mods::ModCap_Planets | mods::ModCap_LuaScript;
    sample_mod.sha256 = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";
    preview_mod_warning_.push_back(sample_mod);
    render_frame();
    render_frame();
    bool ok5 = save_framebuffer_ppm(output_dir + "/05_mod_download_warning_modal.ppm");
    preview_mod_warning_.clear();
    if (!ok5) return false;

    // Shot 6: English Playing HUD with Global/Region resource labels, 16x speed & custom mod building
    hud_.mode = AppMode::Playing;
    hud_.lobby_tab = LobbyTab::Singleplayer;
    hud_.is_spectator = false;
    hud_.paused = false;
    hud_.sim_speed = 16;
    hud_.show_stats = false;
    hud_.show_diplomacy = false;
    auto& st = sim_.state();
    st.custom_buildings[0].active = true;
    st.custom_buildings[0].id = "solar_relay";
    st.custom_buildings[0].name = "Solar Relay";
    st.custom_buildings[0].short_code = "SR";
    st.custom_buildings[0].desc = "Mod energy beacon (+12E/s)";
    st.custom_buildings[0].metal_cost = 80.0f;
    st.custom_buildings[0].build_time = 5.0f;
    st.custom_buildings[0].energy_upkeep = 0.0f;
    st.custom_buildings[0].energy_prod = 12.0f;
    st.custom_buildings[0].miniature_color = Color4::from_hex(0x0D9488);
    st.custom_buildings[0].miniature_shape = "spire";

    TileId cap = st.nations.empty() ? 0 : st.nations.front().capital_tile;
    if (cap >= 0 && cap < static_cast<TileId>(st.tiles.size())) {
        BuildingSlot cs;
        cs.type = BuildingType::Custom1;
        cs.build_progress = 1.0f;
        cs.operational = true;
        st.tiles[cap].slots[2] = cs;
        hud_.selected_tile = cap;
        hud_.inspect_tile_override = true;
        hud_.selected_divisions.clear();
        hud_.selected_ships.clear();
        cam_.focus_on(st.tiles[cap].center);
    }
    sim_.refresh_stats_only();
    cam_.set_zoom_immediate(0.68f);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/06_en_playing_hud_global_region_16x.ppm")) return false;

    // Shot 7: Join LAN lobby with highlighted IP:port selection & caret
    hud_.mode = AppMode::Lobby;
    hud_.lobby_tab = LobbyTab::JoinLan;
    hud_.lobby_right_tab = 0;
    hud_.join_ip_text = "10.99.0.12:27450";
    hud_.editing_ip = true;
    text_edit_.focus(&hud_.join_ip_text, hud_.join_ip_text, true);
    cam_.set_zoom_immediate(-0.45f);
    render_frame();
    render_frame();
    bool ok7 = save_framebuffer_ppm(output_dir + "/07_join_lan_ip_text_select.ppm");
    hud_.editing_ip = false;
    text_edit_.blur();
    if (!ok7) return false;

    // Shot 8: Lobby Saved Match (.collex as pre-start map) tab
    hud_.lobby_tab = LobbyTab::Singleplayer;
    hud_.map_source = MapSource::SavedMatch;
    hud_.save_list.clear();
    SaveFileMeta sm;
    sm.save_name = "campaign_turn_42";
    sm.nation_name = "Northern Union";
    sm.nation_color = Color4::from_hex(0x3B82F6);
    sm.timestamp = "2026-12-29 17:45:00";
    sm.freq_n = 8;
    sm.sim_time = 742.0f;
    sm.difficulty = AiDifficulty::Hard;
    sm.path = "saves/campaign_turn_42.collex";
    hud_.save_list.push_back(sm);
    hud_.selected_save_path = sm.path;
    render_frame();
    render_frame();
    bool ok8 = save_framebuffer_ppm(output_dir + "/08_lobby_saved_match_tab.ppm");
    hud_.save_list.clear();
    if (!ok8) return false;

    // Shot 9: Diplomacy modal showing Territory buttons + Allied Resource Support toggle
    hud_.mode = AppMode::Playing;
    hud_.lobby_tab = LobbyTab::Singleplayer;
    hud_.show_diplomacy = true;
    if (st.nations.size() >= 2) {
        NationId n1 = st.nations[0].id;
        NationId n2 = st.nations[1].id;
        hud_.player_nation = n1;
        hud_.diplo_selected_nation = n2;
        st.diplomacy.set_alliance(st, n1, n2, true);
        st.diplomacy.set_supply_ally(st.nations[0].id, st.nations[1].id, true);
        st.diplomacy.set_supply_ally(st.nations[1].id, st.nations[0].id, true);
    }
    cam_.set_zoom_immediate(0.62f);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/09_diplomacy_territory_and_ally_supply.ppm")) return false;

    // Shot 10: Interactive Territory Selection toolbar + highlighted hexes on map
    hud_.show_diplomacy = false;
    hud_.targeting = TargetingMode::SelectTerritoryOffer;
    hud_.territory_target_nation = (st.nations.size() >= 2) ? st.nations[1].id : 2;
    hud_.territory_selected_tiles.clear();
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == hud_.player_nation && hud_.territory_selected_tiles.size() < 4) {
            hud_.territory_selected_tiles.push_back(t.id);
        }
    }
    focus_on_tiles(hud_.territory_selected_tiles);
    cam_.set_zoom_immediate(0.62f);
    render_frame();
    render_frame();
    bool ok10 = save_framebuffer_ppm(output_dir + "/10_territory_selection_mode.ppm");
    hud_.targeting = TargetingMode::None;
    hud_.recruit_mode = RecruitMode::None;
    hud_.dismissed_war_alerts.clear();
    hud_.territory_selected_tiles.clear();
    if (!ok10) return false;

    // Shot 11: Oblique 3D globe coastline angle verifying solid elevation skirts (zero gaps)
    hud_.show_stats = false;
    hud_.show_diplomacy = false;
    hud_.show_save_modal = false;
    hud_.show_session_settings = false;
    hud_.sim_speed = 16;
    hud_.paused = false;
    TileId coast_hl = -1;
    TileId coast_nb = -1;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Highlands) {
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && st.tiles[nb].biome == Biome::Water) {
                    coast_hl = t.id;
                    coast_nb = nb;
                    break;
                }
            }
            if (coast_hl >= 0) break;
        }
    }
    if (coast_hl >= 0) {
        Vec3 dir = (st.tiles[coast_hl].center - st.tiles[coast_nb].center).normalized();
        Vec3 oblique_focus = (st.tiles[coast_hl].center - dir * 0.42f).normalized();
        cam_.focus_on(oblique_focus);
    }
    cam_.set_zoom_immediate(0.30f); // Peak 3D sphere angle right before 2D morph
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/11_oblique_elevation_skirts_3d.ppm")) return false;

    // Shot 12: Zoomed 2D flat map view verifying clean seamless elevation bases
    if (coast_hl >= 0) {
        cam_.focus_on(st.tiles[coast_hl].center);
    }
    cam_.set_zoom_immediate(0.82f);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/12_oblique_elevation_skirts_2d.ppm")) return false;

    // Shot 13: World Editor 1st tab Generator in Russian (0-100% water, expanded sliders, RU richness buttons)
    set_language(Language::Ru);
    settings_.language = Language::Ru;
    enter_editor_mode(true, EditorTab::Generator);
    editor_.tab = EditorTab::Generator;
    editor_ui_state_.rand_cfg.water_fraction = 0.0f;
    editor_ui_state_.rand_cfg.continent_scale = 1.6f;
    editor_ui_state_.rand_cfg.deposit_richness_bias = 1.6f;
    cam_.set_zoom_immediate(0.22f);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/13_editor_generator_tab_ru.ppm")) return false;

    // Shot 14: Playing HUD in EN showing [-] [16x] [+] speed stepper & hotkey labels
    set_language(Language::En);
    settings_.language = Language::En;
    hud_.mode = AppMode::Playing;
    hud_.sim_speed = 16;
    hud_.paused = false;
    hud_.inspect_tile_override = true;
    cam_.set_zoom_immediate(0.65f);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/14_playing_hud_speed_stepper_hotkeys.ppm")) return false;

    // Shot 15: Recruitment Mode illumination (full, drained/unlit & actively training hexes)
    hud_.recruit_mode = RecruitMode::Light;
    hud_.show_stats = false;
    hud_.show_diplomacy = false;
    hud_.show_save_modal = false;
    hud_.show_session_settings = false;
    hud_.inspect_tile_override = false;
    hud_.selected_divisions.clear();
    hud_.selected_ships.clear();
    if (!st.nations.empty()) {
        NationId p1 = st.nations.front().id;
        hud_.player_nation = p1;
        TileId rec_base = st.nations.front().capital_tile;
        if (rec_base >= 0 && rec_base < static_cast<TileId>(st.tiles.size())) {
            st.tiles[static_cast<size_t>(rec_base)].owner = p1;
            BuildingSlot bs;
            bs.type = BuildingType::Barracks;
            bs.build_progress = 1.0f;
            bs.operational = true;
            bs.slot_owner = p1;
            st.tiles[static_cast<size_t>(rec_base)].slots[0] = bs;
            BuildingSlot ms;
            ms.type = BuildingType::MilitaryFactory;
            ms.build_progress = 1.0f;
            ms.operational = true;
            ms.slot_owner = p1;
            st.tiles[static_cast<size_t>(rec_base)].slots[1] = ms;
            recompute_supply_zones(st);
            st.recruit_orders.clear();
            st.tiles[static_cast<size_t>(rec_base)].recruit_pool = kTileRecruitPoolMax;
            st.recruit_orders.push_back({st.next_recruit_order_id++, p1, rec_base, false, 3.5f, false});
            int nb_i = 0;
            for (TileId nb : st.tiles[static_cast<size_t>(rec_base)].neighbors) {
                if (nb >= 0 && st.tiles[static_cast<size_t>(nb)].biome != Biome::Water &&
                    st.tiles[static_cast<size_t>(nb)].owner == p1) {
                    if (nb_i == 0) st.tiles[static_cast<size_t>(nb)].recruit_pool = 0.0f; // drained -> loses illumination
                    else if (nb_i == 1) {
                        st.tiles[static_cast<size_t>(nb)].recruit_pool = 16.0f;
                        st.recruit_orders.push_back({st.next_recruit_order_id++, p1, nb, false, 0.0f, false}); // waits in FIFO queue!
                    } else if (nb_i == 2) {
                        st.tiles[static_cast<size_t>(nb)].recruit_pool = 16.0f;
                        st.recruit_orders.push_back({st.next_recruit_order_id++, p1, nb, false, 0.0f, false}); // waits in FIFO queue!
                    }
                    ++nb_i;
                }
            }
            assign_active_recruit_orders(st);
            hud_.selected_tile = rec_base;
            cam_.focus_on(st.tiles[static_cast<size_t>(rec_base)].center);
        }
    }
    cam_.set_zoom_immediate(0.68f);
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/15_recruitment_mode_field_illumination.ppm")) return false;

    // Shot 16: Top-right War Declaration alert cards (direct war + ally under attack with Join War)
    hud_.recruit_mode = RecruitMode::None;
    hud_.dismissed_war_alerts.clear();
    if (st.nations.size() >= 3) {
        NationId n1 = st.nations[0].id;
        NationId n2 = st.nations[1].id;
        NationId n3 = st.nations[2].id;
        hud_.player_nation = n1;
        st.diplomacy.set_alliance(st, n1, n2, true);
        st.diplomacy.war_alerts.clear();
        st.diplomacy.declare_war(st, n3, n2);
        st.diplomacy.war_alerts.push_back({st.diplomacy.next_war_alert_id++, n3, n1, 38.0f, 45.0f});
    }
    render_frame();
    render_frame();
    if (!save_framebuffer_ppm(output_dir + "/16_war_declaration_alerts_top_right.ppm")) return false;

    std::printf("Screenshots saved to %s\n", output_dir.c_str());
    return true;
}

} // namespace ch
