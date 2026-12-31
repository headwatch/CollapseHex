#include "render/settings_ui.hpp"
#include "core/i18n.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace ch {

namespace {

bool draw_settings_input(UiGlassRenderer& ui, FontRenderer& font, const Rect& r,
                         std::string& text, bool focused, Vec2 mouse, bool clicked, bool lmb_held,
                         const TextInputSpec& spec, bool& out_clicked) {
    out_clicked = ui.draw_text_input(font, r, text, focused, mouse, clicked, lmb_held, spec,
                                     Color4::from_hex(0x2563EB, 0.95f), 12, 6.0f);
    return out_clicked;
}

} // namespace

bool SettingsUiRenderer::draw_settings_modal(AppSettings& settings, SettingsUiState& st,
                                             const mods::ModManager& mod_mgr,
                                             UiGlassRenderer& ui, FontRenderer& font,
                                             float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                                             std::vector<Rect>& blocked_rects, SettingsUiAction& act) {
    if (!st.open) return false;
    bool consumed = false;

    ui.draw_solid_rect({0, 0, view_w, view_h}, 0.0f, {0.06f, 0.10f, 0.16f, 0.36f});
    float mw = std::min(760.0f, view_w - 40.0f);
    float mh = std::min(560.0f, view_h - 40.0f);
    Rect modal{(view_w - mw) * 0.5f, (view_h - mh) * 0.5f, mw, mh};
    blocked_rects.push_back(modal);
    if (clicked && modal.contains(mouse)) consumed = true;

    ui.draw_glass_panel(modal, 16.0f, {0.97f, 0.985f, 1.0f, 0.94f}, {1.0f, 1.0f, 1.0f, 0.92f}, 0.28f);
    font.draw_text(tr("Game Settings", "Настройки игры"), modal.x + 22.0f, modal.y + 18.0f, 19, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {modal.x + modal.w - 44.0f, modal.y + 14.0f, 30.0f, 28.0f}, "X", mouse, clicked, false, true, Color4::from_hex(0x64748B), 13)) {
        st.clear_focus();
        act.close = true;
        return true;
    }

    // Tabs
    const char* tab_labels[4] = {
        tr("General & Graphics", "Общие и графика"),
        tr("Audio", "Звук"),
        tr("Paths", "Пути"),
        tr("Mods", "Моды")
    };
    float tx = modal.x + 22.0f;
    float ty = modal.y + 54.0f;
    float tw = (modal.w - 44.0f - 18.0f) * 0.25f;
    for (int i = 0; i < 4; ++i) {
        if (ui.draw_button(font, {tx + i * (tw + 6.0f), ty, tw, 30.0f}, tab_labels[i], mouse, clicked, st.tab == i, true, Color4::from_hex(0x2563EB), 12)) {
            st.tab = i;
            st.clear_focus();
            consumed = true;
        }
    }

    float cx = modal.x + 24.0f;
    float cy = ty + 46.0f;
    float cw = modal.w - 48.0f;
    Color4 ink = Color4::from_hex(0x1E293B);
    Color4 sub = Color4::from_hex(0x64748B);

    if (st.tab == 0) {
        font.draw_text(tr("Language", "Язык интерфейса"), cx, cy + 4.0f, 13, ink, true);
        if (ui.draw_button(font, {cx + 210.0f, cy, 130.0f, 28.0f}, "English", mouse, clicked, settings.language == Language::En, true, Color4::from_hex(0x2563EB), 12)) {
            if (settings.language != Language::En) {
                settings.language = Language::En;
                set_language(Language::En);
                act.language_changed = true;
            }
            consumed = true;
        }
        if (ui.draw_button(font, {cx + 348.0f, cy, 130.0f, 28.0f}, "Русский", mouse, clicked, settings.language == Language::Ru, true, Color4::from_hex(0x2563EB), 12)) {
            if (settings.language != Language::Ru) {
                settings.language = Language::Ru;
                set_language(Language::Ru);
                act.language_changed = true;
            }
            consumed = true;
        }
        cy += 42.0f;

        auto toggle_row = [&](const char* label, bool& val) {
            font.draw_text(label, cx, cy + 5.0f, 13, ink);
            if (ui.draw_button(font, {cx + 210.0f, cy, 120.0f, 26.0f},
                               val ? tr("ON", "ВКЛ") : tr("OFF", "ВЫКЛ"),
                               mouse, clicked, val, true, val ? Color4::from_hex(0x10B981) : Color4::from_hex(0x64748B), 12)) {
                val = !val;
                consumed = true;
            }
            cy += 36.0f;
        };
        toggle_row(tr("Borderless Fullscreen", "Полноэкранный режим"), settings.borderless_fullscreen);
        toggle_row(tr("Vertical Sync (VSync)", "Вертикальная синхр."), settings.vsync);
        toggle_row(tr("3D Building Miniatures", "Миниатюры построек"), settings.show_miniatures);

        auto slider_row = [&](const char* label, float& val, float lo, float hi, const char* fmt) {
            char vbuf[32];
            std::snprintf(vbuf, sizeof(vbuf), fmt, val);
            font.draw_text(label, cx, cy + 3.0f, 13, ink);
            ui.draw_slider({cx + 210.0f, cy + 4.0f, 260.0f, 18.0f}, val, lo, hi, mouse, lmb_held, clicked, Color4::from_hex(0x2563EB));
            font.draw_text(vbuf, cx + 485.0f, cy + 3.0f, 12, sub);
            cy += 36.0f;
        };
        slider_row(tr("HUD Glass Opacity", "Плотность панелей HUD"), settings.hud_opacity, 0.65f, 1.0f, "%.2f");
        slider_row(tr("Camera Pan Speed", "Скорость камеры (WASD)"), settings.camera_pan_speed, 0.3f, 3.0f, "%.2fx");
        slider_row(tr("Camera Zoom Speed", "Скорость зума"), settings.camera_zoom_speed, 0.3f, 3.0f, "%.2fx");

        font.draw_text(tr("Default LAN TCP Port", "LAN TCP порт по умол."), cx, cy + 5.0f, 13, ink);
        bool pclk = false;
        TextInputSpec port_spec;
        port_spec.max_bytes = 5;
        port_spec.digits_only = true;
        port_spec.placeholder = "27450";
        draw_settings_input(ui, font, {cx + 210.0f, cy, 130.0f, 28.0f}, st.lan_port_buf, st.editing_field == 4, mouse, clicked, lmb_held, port_spec, pclk);
        if (pclk) { st.editing_field = 4; consumed = true; }
        font.draw_text(tr("(1024 - 65535; UDP discovery stays +1)", "(1024 - 65535; UDP автопоиск на +1)"), cx + 350.0f, cy + 7.0f, 11, sub);
    } else if (st.tab == 1) {
        ui.draw_solid_rect({cx, cy, cw, 54.0f}, 8.0f, Color4::from_hex(0xEFF6FF, 0.9f), Color4::from_hex(0x93C5FD, 0.8f));
        font.draw_text(tr("Mod-Driven Native Audio Mixer", "Аудиомикшер SDL2 для модов"), cx + 14.0f, cy + 10.0f, 13, Color4::from_hex(0x1E3A8A), true);
        font.draw_text(tr("Built-in audio stays silent by default (no procedural SFX). Install mods with .wav cues to enable sounds.",
                          "Встроенный звук по умолчанию выключен (без синтез. SFX). Подключите моды с .wav файлами для озвучки."),
                       cx + 14.0f, cy + 30.0f, 11, Color4::from_hex(0x1E40AF));
        cy += 72.0f;

        font.draw_text(tr("Mute All Audio", "Выключить весь звук"), cx, cy + 5.0f, 13, ink);
        if (ui.draw_button(font, {cx + 210.0f, cy, 120.0f, 28.0f},
                           settings.muted ? tr("MUTED", "БЕЗ ЗВУКА") : tr("ACTIVE", "АКТИВЕН"),
                           mouse, clicked, !settings.muted, true, settings.muted ? Color4::from_hex(0xDC2626) : Color4::from_hex(0x10B981), 12)) {
            settings.muted = !settings.muted;
            consumed = true;
        }
        cy += 48.0f;

        char mb[32], sb[32];
        std::snprintf(mb, sizeof(mb), "%d%%", static_cast<int>(settings.master_volume * 100.0f + 0.5f));
        std::snprintf(sb, sizeof(sb), "%d%%", static_cast<int>(settings.sfx_volume * 100.0f + 0.5f));
        font.draw_text(tr("Master Volume", "Общая громкость"), cx, cy + 3.0f, 13, ink);
        ui.draw_slider({cx + 210.0f, cy + 4.0f, 280.0f, 18.0f}, settings.master_volume, 0.0f, 1.0f, mouse, lmb_held, clicked, Color4::from_hex(0x2563EB));
        font.draw_text(mb, cx + 505.0f, cy + 3.0f, 12, sub);
        cy += 42.0f;

        font.draw_text(tr("SFX / Mod Cues Volume", "Громкость эффектов/модов"), cx, cy + 3.0f, 13, ink);
        ui.draw_slider({cx + 210.0f, cy + 4.0f, 280.0f, 18.0f}, settings.sfx_volume, 0.0f, 1.0f, mouse, lmb_held, clicked, Color4::from_hex(0x2563EB));
        font.draw_text(sb, cx + 505.0f, cy + 3.0f, 12, sub);
        cy += 48.0f;

        char loaded_buf[128];
        std::snprintf(loaded_buf, sizeof(loaded_buf), tr("Loaded mod audio cues: %zu", "Загружено звуковых меток из модов: %zu"), mod_mgr.all_sounds().size());
        font.draw_text(loaded_buf, cx, cy, 12, sub);
    } else if (st.tab == 2) {
        font.draw_text(tr("Configure where CollapseHex stores saves, custom scenarios, and mods:",
                          "Укажите каталоги для сохранений, пользовательских карт и модов:"),
                       cx, cy, 12, sub);
        cy += 28.0f;

        auto path_row = [&](const char* label, std::string& val, int fid) {
            font.draw_text(label, cx, cy, 12, ink, true);
            bool clk = false;
            TextInputSpec pspec;
            pspec.max_bytes = 200;
            draw_settings_input(ui, font, {cx, cy + 18.0f, cw, 30.0f}, val, st.editing_field == fid, mouse, clicked, lmb_held, pspec, clk);
            if (clk) { st.editing_field = fid; consumed = true; }
            cy += 64.0f;
        };
        path_row(tr("Saves Directory (.collex)", "Папка сохранений (.collex)"), st.saves_dir_buf, 1);
        path_row(tr("Scenarios Directory (.collexmap)", "Папка карт/сценариев (.collexmap)"), st.scenarios_dir_buf, 2);
        path_row(tr("Mods Directory (mod.json + Lua/WAV)", "Папка модов (mod.json + Lua/WAV)"), st.mods_dir_buf, 3);

        std::string root_hint = std::string(tr("Portable data root: ", "Базовый каталог данных: ")) + resolve_default_data_root();
        font.draw_text(root_hint, cx, cy, 11, sub);
        cy += 26.0f;
        if (ui.draw_button(font, {cx, cy, 190.0f, 30.0f}, tr("Reset Paths to Default", "Сбросить пути по умол."), mouse, clicked, false, true, Color4::from_hex(0x64748B), 12)) {
            act.reset_paths = true;
            consumed = true;
        }
    } else {
        const auto& avail = mod_mgr.available_mods();
        const auto& errs = mod_mgr.errors();

        char hdr[128];
        std::snprintf(hdr, sizeof(hdr), tr("Found: %zu | Loaded: %zu | Lua 5.4 (24 MB / 1M ops)",
                                           "Найдено: %zu | Активно: %zu | Lua 5.4 (24 МБ / 1M ops)"),
                      avail.size(), mod_mgr.loaded_mods().size());
        font.draw_text(hdr, cx, cy + 4.0f, 11, sub);
        if (ui.draw_button(font, {cx + cw - 128.0f, cy - 2.0f, 128.0f, 24.0f},
                           tr("Hot Reload", "Обновить"),
                           mouse, clicked, false, true, Color4::from_hex(0x2563EB), 11)) {
            act.reload_mods = true;
            consumed = true;
        }
        cy += 28.0f;

        // One-click install bar + open mods folder button
        bool iclk = false;
        TextInputSpec ispec;
        ispec.max_bytes = 240;
        ispec.placeholder = tr("Path to .zip / .collexmod / mod folder (or drag & drop)",
                               "Путь к .zip / .collexmod / папке мода (или перетащите файл)");
        draw_settings_input(ui, font, {cx, cy, cw - 124.0f, 26.0f}, st.install_mod_path_buf, st.editing_field == 5, mouse, clicked, lmb_held, ispec, iclk);
        if (iclk) { st.editing_field = 5; consumed = true; }
        if (ui.draw_button(font, {cx + cw - 118.0f, cy, 118.0f, 26.0f},
                           tr("Install", "Установить"), mouse, clicked, false,
                           !st.install_mod_path_buf.empty(), Color4::from_hex(0x059669), 11)) {
            act.install_mod = true;
            act.install_mod_path = st.install_mod_path_buf;
            consumed = true;
        }
        cy += 31.0f;

        if (ui.draw_button(font, {cx, cy, 180.0f, 24.0f}, tr("Open Mods Folder", "Открыть папку модов"),
                           mouse, clicked, false, true, Color4::from_hex(0x475569), 10)) {
            act.open_mods_folder = true;
            consumed = true;
        }
        if (ui.draw_button(font, {cx + 188.0f, cy, 240.0f, 24.0f},
                           settings.allow_mod_shaders
                               ? tr("Mod Shaders (GLSL): ON", "Шейдеры модов (GLSL): ВКЛ")
                               : tr("Mod Shaders (GLSL): OFF", "Шейдеры модов (GLSL): ВЫКЛ"),
                           mouse, clicked, settings.allow_mod_shaders, true,
                           settings.allow_mod_shaders ? Color4::from_hex(0x0284C7) : Color4::from_hex(0x64748B), 10)) {
            settings.allow_mod_shaders = !settings.allow_mod_shaders;
            consumed = true;
        }
        cy += 30.0f;

        if (avail.empty()) {
            ui.draw_solid_rect({cx, cy, cw, 92.0f}, 8.0f, Color4{0.93f, 0.96f, 0.99f, 0.85f}, Color4{0.12f, 0.16f, 0.22f, 0.12f});
            font.draw_text(tr("No mods installed yet", "Моды ещё не установлены"), cx + 16.0f, cy + 16.0f, 14, ink, true);
            font.draw_text(settings.mods_dir, cx + 16.0f, cy + 39.0f, 11, sub);
            font.draw_text(tr("Drag & drop a .zip/.collexmod archive or mod folder onto this window to install.",
                              "Перетащите .zip/.collexmod архив или папку мода в окно игры для установки."),
                           cx + 16.0f, cy + 60.0f, 11, sub);
            cy += 104.0f;
        } else {
            int max_show = 3;
            int max_scroll = std::max(0, static_cast<int>(avail.size()) - max_show);
            st.mods_scroll = std::clamp(st.mods_scroll, 0, max_scroll);
            for (int i = st.mods_scroll; i < static_cast<int>(avail.size()) && i < st.mods_scroll + max_show; ++i) {
                const auto& m = avail[static_cast<size_t>(i)];
                bool en = settings.is_mod_enabled(m.id);
                Rect card{cx, cy, cw, 66.0f};
                ui.draw_solid_rect(card, 8.0f, en ? Color4::from_hex(0xEFF6FF, 0.95f) : Color4{0.95f, 0.96f, 0.98f, 0.82f},
                                   en ? Color4::from_hex(0x3B82F6, 0.7f) : Color4{0.12f, 0.16f, 0.22f, 0.14f});
                font.draw_text(m.name + " v" + m.version, card.x + 12.0f, card.y + 7.0f, 13, ink, true);
                std::string meta = "by " + m.author + " | " + mods::mod_caps_badges(m.caps) +
                                   " | " + std::to_string(std::max<uint32_t>(1, m.total_bytes / 1024)) + " KB";
                font.draw_text(meta, card.x + 12.0f, card.y + 26.0f, 10, sub);
                std::string sha_short = "SHA256: " + m.sha256.substr(0, 14) + "...";
                font.draw_text(sha_short, card.x + 12.0f, card.y + 44.0f, 10, Color4::from_hex(0x94A3B8));
                if (!m.dependencies.empty()) {
                    float chip_x = card.x + 160.0f;
                    for (const auto& dep : m.dependencies) {
                        bool found = false;
                        bool dep_on = settings.is_mod_enabled(dep.id);
                        for (const auto& am : avail) {
                            if (am.id == dep.id) { found = true; break; }
                        }
                        Color4 chip_bg = (found && dep_on) ? Color4::from_hex(0xDCFCE7, 0.95f)
                                       : (found ? Color4::from_hex(0xFEF3C7, 0.95f) : Color4::from_hex(0xFEE2E2, 0.95f));
                        Color4 chip_fg = (found && dep_on) ? Color4::from_hex(0x166534)
                                       : (found ? Color4::from_hex(0x92400E) : Color4::from_hex(0x991B1B));
                        std::string dlbl = "dep:" + dep.id.substr(0, 14);
                        float dw = font.measure_text(dlbl, 9, true).x + 10.0f;
                        if (chip_x + dw > card.x + card.w - 204.0f) break;
                        ui.draw_solid_rect({chip_x, card.y + 42.0f, dw, 16.0f}, 5.0f, chip_bg, chip_fg.with_alpha(0.35f));
                        font.draw_text_centered(dlbl, chip_x + dw * 0.5f, card.y + 50.0f, 9, chip_fg, true);
                        chip_x += dw + 4.0f;
                    }
                }

                bool armed = (st.uninstall_confirm_id == m.id && st.uninstall_confirm_timer > 0.0f);
                if (ui.draw_button(font, {card.x + card.w - 196.0f, card.y + 18.0f, 82.0f, 28.0f},
                                   armed ? tr("Confirm?", "Точно?") : tr("Remove", "Удалить"),
                                   mouse, clicked, armed, true, Color4::from_hex(0xDC2626), 11)) {
                    if (armed) {
                        act.uninstall_mod = true;
                        act.uninstall_mod_id = m.id;
                        st.uninstall_confirm_id.clear();
                        st.uninstall_confirm_timer = 0.0f;
                    } else {
                        st.uninstall_confirm_id = m.id;
                        st.uninstall_confirm_timer = 3.5f;
                    }
                    consumed = true;
                }

                if (ui.draw_button(font, {card.x + card.w - 106.0f, card.y + 18.0f, 94.0f, 28.0f},
                                   en ? tr("Enabled", "Включён") : tr("Enable", "Включить"),
                                   mouse, clicked, en, true, en ? Color4::from_hex(0x10B981) : Color4::from_hex(0x64748B), 11)) {
                    act.toggle_mod = true;
                    act.toggle_mod_id = m.id;
                    act.mod_new_enabled = !en;
                    consumed = true;
                }
                cy += 72.0f;
            }
            if (max_scroll > 0) {
                if (ui.draw_button(font, {cx, cy, 70.0f, 22.0f}, tr("Prev", "Назад"), mouse, clicked, false, st.mods_scroll > 0, Color4::from_hex(0x64748B), 11)) {
                    st.mods_scroll = std::max(0, st.mods_scroll - 1);
                    consumed = true;
                }
                if (ui.draw_button(font, {cx + 76.0f, cy, 70.0f, 22.0f}, tr("Next", "Далее"), mouse, clicked, false, st.mods_scroll < max_scroll, Color4::from_hex(0x64748B), 11)) {
                    st.mods_scroll = std::min(max_scroll, st.mods_scroll + 1);
                    consumed = true;
                }
                cy += 28.0f;
            }
        }

        if (!errs.empty()) {
            float err_y = modal.y + modal.h - 94.0f;
            ui.draw_solid_rect({cx, err_y, cw, 38.0f}, 6.0f, Color4::from_hex(0xFEF2F2, 0.95f), Color4::from_hex(0xFCA5A5));
            font.draw_text(tr("Last mod error: ", "Ошибка мода: ") + errs.back().substr(0, 82), cx + 10.0f, err_y + 12.0f, 11, Color4::from_hex(0x991B1B));
        }
    }

    // Bottom buttons
    float by = modal.y + modal.h - 46.0f;
    if (ui.draw_button(font, {modal.x + modal.w - 300.0f, by, 130.0f, 32.0f}, tr("Close", "Закрыть"), mouse, clicked, false, true, Color4::from_hex(0x64748B), 13)) {
        st.clear_focus();
        act.close = true;
        consumed = true;
    }
    if (ui.draw_button(font, {modal.x + modal.w - 160.0f, by, 138.0f, 32.0f}, tr("Save & Apply", "Применить"), mouse, clicked, true, true, Color4::from_hex(0x2563EB), 13)) {
        settings.saves_dir = st.saves_dir_buf;
        settings.scenarios_dir = st.scenarios_dir_buf;
        settings.mods_dir = st.mods_dir_buf;
        int port = std::atoi(st.lan_port_buf.c_str());
        if (port >= 1024 && port <= 65535) settings.default_lan_port = static_cast<uint16_t>(port);
        st.lan_port_buf = std::to_string(settings.default_lan_port);
        st.clear_focus();
        act.save_and_apply = true;
        consumed = true;
    }
    return consumed;
}

bool SettingsUiRenderer::draw_mod_warning_modal(const std::vector<mods::ModDescriptor>& pending_mods,
                                                bool downloading, float progress,
                                                UiGlassRenderer& ui, FontRenderer& font,
                                                float view_w, float view_h, Vec2 mouse, bool clicked,
                                                std::vector<Rect>& blocked_rects, SettingsUiAction& act) {
    if (pending_mods.empty()) return false;
    bool consumed = false;

    ui.draw_solid_rect({0, 0, view_w, view_h}, 0.0f, {0.06f, 0.09f, 0.14f, 0.48f});
    float mw = std::min(680.0f, view_w - 40.0f);
    float mh = std::min(480.0f, view_h - 40.0f);
    Rect modal{(view_w - mw) * 0.5f, (view_h - mh) * 0.5f, mw, mh};
    blocked_rects.push_back(modal);
    if (clicked && modal.contains(mouse)) consumed = true;

    ui.draw_glass_panel(modal, 16.0f, {0.99f, 0.985f, 0.97f, 0.96f}, Color4::from_hex(0xD97706, 0.85f), 0.32f);
    ui.draw_solid_rect({modal.x + 14.0f, modal.y + 14.0f, modal.w - 28.0f, 62.0f}, 10.0f,
                       Color4::from_hex(0xFFFBEB, 0.98f), Color4::from_hex(0xF59E0B, 0.9f));
    font.draw_text(tr("SECURITY WARNING: Host Requires Mods", "ПРЕДУПРЕЖДЕНИЕ: Хост требует моды"),
                        modal.x + 28.0f, modal.y + 24.0f, 16, Color4::from_hex(0x92400E), true);
    font.draw_text(tr("Mods are NOT auto-installed. Only download from hosts you trust. Lua runs sandboxed (24 MB / no io/os).",
                      "Моды НЕ ставятся автоматически. Скачивайте только от доверенных хостов. Lua работает в песочнице (24 МБ)."),
                   modal.x + 28.0f, modal.y + 48.0f, 11, Color4::from_hex(0xB45309));
    bool any_tc = false, any_shd = false;
    for (const auto& pm : pending_mods) {
        if ((pm.caps & mods::ModCap_TotalConversion) != 0 || pm.kind == mods::ModKind::TotalConversion) any_tc = true;
        if ((pm.caps & mods::ModCap_Shaders) != 0) any_shd = true;
    }
    if (any_tc || any_shd) {
        std::string extra = any_tc && any_shd
            ? tr("Includes Total Conversion & validated GLSL post-shaders (no loops, toggleable in Settings).",
                 "Содержит полную конверсию и проверенные GLSL-шейдеры (без циклов, отключаются в Настройках).")
            : (any_tc
                ? tr("Includes Total Conversion (replaces gameplay systems / HUD).",
                     "Содержит полную конверсию (подмена систем / интерфейса).")
                : tr("Includes validated GLSL post-shaders (no loops, toggleable in Settings).",
                     "Содержит проверенные GLSL-шейдеры (без циклов, отключаются в Настройках)."));
        font.draw_text(extra, modal.x + 28.0f, modal.y + 62.0f, 9, Color4::from_hex(0x991B1B), true);
    }

    float y = modal.y + 90.0f;
    int max_show = 4;
    for (size_t i = 0; i < pending_mods.size() && static_cast<int>(i) < max_show; ++i) {
        const auto& m = pending_mods[i];
        Rect card{modal.x + 20.0f, y, modal.w - 40.0f, 64.0f};
        ui.draw_solid_rect(card, 8.0f, Color4{1.0f, 1.0f, 1.0f, 0.88f}, Color4{0.12f, 0.16f, 0.22f, 0.16f});
        font.draw_text(m.name + " (" + m.id + ") v" + m.version, card.x + 12.0f, card.y + 8.0f, 13, Color4::from_hex(0x0F172A), true);
        std::string info = "Author: " + m.author + " | " + mods::mod_caps_badges(m.caps) +
                           " | " + std::to_string(std::max<uint32_t>(1, m.total_bytes / 1024)) + " KB";
        font.draw_text(info, card.x + 12.0f, card.y + 27.0f, 11, Color4::from_hex(0x475569));
        font.draw_text("SHA-256: " + m.sha256.substr(0, 32) + "...", card.x + 12.0f, card.y + 44.0f, 10, Color4::from_hex(0x64748B));
        y += 72.0f;
    }

    if (pending_mods.size() > static_cast<size_t>(max_show)) {
        char more[64];
        std::snprintf(more, sizeof(more), tr("...and %zu more mod(s)", "...и ещё %zu мод(ов)"), pending_mods.size() - max_show);
        font.draw_text(more, modal.x + 24.0f, y, 12, Color4::from_hex(0x64748B));
    }

    if (downloading) {
        Rect bar{modal.x + 22.0f, modal.y + modal.h - 92.0f, modal.w - 44.0f, 18.0f};
        ui.draw_progress_bar(bar, progress, Color4::from_hex(0x2563EB));
        char pbuf[64];
        std::snprintf(pbuf, sizeof(pbuf), tr("Downloading & verifying SHA-256... %d%%", "Скачивание и проверка SHA-256... %d%%"),
                      static_cast<int>(progress * 100.0f + 0.5f));
        font.draw_text(pbuf, bar.x, bar.y + 22.0f, 12, Color4::from_hex(0x1E40AF));
    }

    float by = modal.y + modal.h - 46.0f;
    if (ui.draw_button(font, {modal.x + 22.0f, by, 210.0f, 32.0f},
                       tr("Cancel & Disconnect", "Отмена и выход"),
                       mouse, clicked, false, true, Color4::from_hex(0xDC2626), 13)) {
        act.cancel_host_mods = true;
        consumed = true;
    }
    if (ui.draw_button(font, {modal.x + modal.w - 236.0f, by, 214.0f, 32.0f},
                       downloading ? tr("Downloading...", "Загрузка...") : tr("Download & Install", "Скачать и установить"),
                       mouse, clicked, !downloading, !downloading, Color4::from_hex(0xD97706), 13)) {
        act.approve_host_mods = true;
        consumed = true;
    }
    return consumed;
}

bool SettingsUiRenderer::draw_drop_install_modal(const mods::ModDescriptor& pending_desc,
                                                 const std::string& source_path,
                                                 UiGlassRenderer& ui, FontRenderer& font,
                                                 float view_w, float view_h, Vec2 mouse, bool clicked,
                                                 std::vector<Rect>& blocked_rects, SettingsUiAction& act) {
    bool consumed = false;
    ui.draw_solid_rect({0, 0, view_w, view_h}, 0.0f, {0.06f, 0.09f, 0.14f, 0.44f});
    float mw = std::min(580.0f, view_w - 40.0f);
    float mh = 260.0f;
    Rect modal{(view_w - mw) * 0.5f, (view_h - mh) * 0.5f, mw, mh};
    blocked_rects.push_back(modal);
    if (clicked && modal.contains(mouse)) consumed = true;

    ui.draw_glass_panel(modal, 16.0f, {0.98f, 0.99f, 1.0f, 0.96f}, Color4::from_hex(0x2563EB, 0.78f), 0.30f);
    font.draw_text(tr("Install Mod Package", "Установка пакета мода"), modal.x + 22.0f, modal.y + 18.0f, 17, Color4::from_hex(0x0F172A), true);
    font.draw_text(pending_desc.name + " (" + pending_desc.id + ") v" + pending_desc.version,
                   modal.x + 22.0f, modal.y + 54.0f, 14, Color4::from_hex(0x1E293B), true);
    font.draw_text("by " + pending_desc.author + " | " + mods::mod_caps_badges(pending_desc.caps) +
                   " | " + std::to_string(std::max<uint32_t>(1, pending_desc.total_bytes / 1024)) + " KB",
                   modal.x + 22.0f, modal.y + 78.0f, 11, Color4::from_hex(0x475569));
    font.draw_text(source_path, modal.x + 22.0f, modal.y + 104.0f, 10, Color4::from_hex(0x64748B));
    font.draw_text(tr("Lua scripts run sandboxed (24 MB RAM / no io, os, debug).",
                      "Скрипты Lua работают в песочнице (24 МБ / без io, os, debug)."),
                   modal.x + 22.0f, modal.y + 132.0f, 11, Color4::from_hex(0xB45309));
    if (!pending_desc.description.empty()) {
        font.draw_text(pending_desc.description, modal.x + 22.0f, modal.y + 158.0f, 11, Color4::from_hex(0x334155));
    }

    float by = modal.y + modal.h - 48.0f;
    if (ui.draw_button(font, {modal.x + 22.0f, by, 140.0f, 32.0f}, tr("Cancel", "Отмена"),
                       mouse, clicked, false, true, Color4::from_hex(0x64748B), 13)) {
        act.cancel_drop_install = true;
        consumed = true;
    }
    if (ui.draw_button(font, {modal.x + modal.w - 216.0f, by, 194.0f, 32.0f},
                       tr("Install & Enable", "Установить и включить"),
                       mouse, clicked, true, true, Color4::from_hex(0x059669), 13)) {
        act.confirm_drop_install = true;
        consumed = true;
    }
    return consumed;
}

} // namespace ch
