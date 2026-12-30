#include "render/editor_ui.hpp"
#include "render/vector_icons.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace ch {

namespace {

const uint32_t kEditorPalette[8] = {
    0x3B82F6, 0xEF4444, 0x10B981, 0xF59E0B,
    0x8B5CF6, 0xEC4899, 0x06B6D4, 0x84CC16
};

std::string color_to_hex(const Color4& c) {
    int r = clamp_val(static_cast<int>(std::lround(c.r * 255.0f)), 0, 255);
    int g = clamp_val(static_cast<int>(std::lround(c.g * 255.0f)), 0, 255);
    int b = clamp_val(static_cast<int>(std::lround(c.b * 255.0f)), 0, 255);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return buf;
}

bool parse_hex_color(const std::string& text, Color4& out) {
    std::string s = text;
    if (!s.empty() && s.front() == '#') s.erase(s.begin());
    if (s.size() != 6) return false;
    for (unsigned char ch_u : s) {
        if (!std::isxdigit(ch_u)) return false;
    }
    unsigned long v = std::strtoul(s.c_str(), nullptr, 16);
    out = Color4::from_hex(static_cast<uint32_t>(v), 1.0f);
    return true;
}

} // namespace

bool EditorUiRenderer::render(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                              UiGlassRenderer& ui, FontRenderer& font,
                              float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                              TileId hovered_tile, float zoom_val, EditorUiAction& out_act) {
    blocked_rects_.clear();
    has_tooltip_ = false;
    ScenarioValidation val = editor.validate_scenario(state);

    draw_top_bar(state, editor, ui_state, ui, font, view_w, mouse, clicked, zoom_val, out_act);
    draw_left_panel(state, editor, ui_state, ui, font, view_h, mouse, clicked, lmb_held, out_act);
    draw_bottom_bar(state, editor, ui, font, view_w, view_h, mouse, clicked, hovered_tile, val);

    if (ui_state.show_save_load) {
        draw_save_load_modal(state, editor, ui_state, ui, font, view_w, view_h, mouse, clicked, val, out_act);
    }

    if (has_tooltip_) {
        float tw = 240.0f;
        float th = tooltip_desc_.empty() ? 32.0f : 48.0f;
        float tx = clamp_val(tooltip_anchor_.x + tooltip_anchor_.w * 0.5f - tw * 0.5f, 12.0f, view_w - tw - 12.0f);
        float ty = tooltip_anchor_.y - th - 8.0f;
        if (ty < 12.0f) ty = tooltip_anchor_.y + tooltip_anchor_.h + 8.0f;
        Rect tr{tx, ty, tw, th};
        ui.draw_glass_panel(tr, 10.0f, {0.985f, 0.992f, 1.0f, 0.92f}, {1, 1, 1, 0.96f}, 0.14f);
        font.draw_text(tooltip_title_, tr.x + 10, tr.y + 8, 11, Color4::from_hex(0x0F172A), true);
        if (!tooltip_desc_.empty()) {
            font.draw_text(tooltip_desc_, tr.x + 10, tr.y + 25, 10, Color4::from_hex(0x475569));
        }
    }

    return hits_ui(mouse);
}

void EditorUiRenderer::draw_top_bar(const GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                                    UiGlassRenderer& ui, FontRenderer& font,
                                    float view_w, Vec2 mouse, bool clicked, float zoom_val, EditorUiAction& act) {
    Rect bar{12.0f, 10.0f, view_w - 24.0f, 44.0f};
    blocked_rects_.push_back(bar);
    ui.draw_glass_panel(bar, 15.0f, {0.965f, 0.985f, 1.0f, 0.72f}, {1, 1, 1, 0.94f}, 0.16f);

    float x = bar.x + 10.0f;
    float y = bar.y + 7.0f;
    const char* tab_names[6] = {
        tr("Generator", "Генератор"),
        tr("Terrain", "Ландшафт"),
        tr("Nations", "Страны"),
        tr("Buildings", "Застройка"),
        tr("Units", "Армия"),
        tr("Diplomacy", "Дипломатия")
    };
    const float tab_widths[6] = {92.0f, 84.0f, 76.0f, 84.0f, 68.0f, 96.0f};
    for (int i = 0; i < 6; ++i) {
        auto et = static_cast<EditorTab>(i);
        float tw = tab_widths[i];
        if (ui.draw_button(font, {x, y, tw, 30}, tab_names[i], mouse, clicked,
                           editor.tab == et, true, Color4::from_hex(0x1E242B), 10)) {
            editor.tab = et;
            if (et == EditorTab::Generator && ui_state.gen_seed_text.empty()) {
                ui_state.gen_seed_text = ui_state.rand_cfg.seed_text.empty()
                                       ? std::to_string(ui_state.rand_cfg.seed)
                                       : ui_state.rand_cfg.seed_text;
            }
            if (et == EditorTab::Nations) {
                if (const auto* n = state.find_nation(editor.selected_nation)) {
                    ui_state.nat_hex_text = color_to_hex(n->color);
                }
            }
        }
        x += tw + 4.0f;
    }

    // Undo / Redo monochrome icon buttons
    x += 8.0f;
    Rect ub{x, y, 52.0f, 30.0f};
    bool u_en = editor.can_undo();
    bool u_hov = u_en && ub.contains(mouse);
    ui.draw_solid_rect(ub, 9.0f, u_en ? (u_hov ? Color4{1, 1, 1, 0.95f} : Color4{0.96f, 0.98f, 1.0f, 0.72f})
                                      : Color4{0.90f, 0.92f, 0.95f, 0.42f},
                       {1, 1, 1, u_en ? 0.90f : 0.45f});
    draw_editor_icon(ui, EditorIcon::Undo, {ub.x + 6, ub.y + 6, 18, 18}, kIconMonoDark, u_en ? 1.0f : 0.30f);
    font.draw_text(std::to_string(editor.undo_count()), ub.x + 28, ub.y + 8, 10,
                   u_en ? kIconMonoDark : Color4::from_hex(0x64748B), true);
    if (ub.contains(mouse)) {
        has_tooltip_ = true; tooltip_anchor_ = ub;
        tooltip_title_ = tr("Undo [Ctrl+Z]", "Отменить [Ctrl+Z]");
        tooltip_desc_ = std::string(tr("Undo steps: ", "Шагов в истории: ")) + std::to_string(editor.undo_count());
    }
    if (clicked && u_hov) act.undo = true;
    x += 57.0f;

    Rect rb{x, y, 52.0f, 30.0f};
    bool r_en = editor.can_redo();
    bool r_hov = r_en && rb.contains(mouse);
    ui.draw_solid_rect(rb, 9.0f, r_en ? (r_hov ? Color4{1, 1, 1, 0.95f} : Color4{0.96f, 0.98f, 1.0f, 0.72f})
                                      : Color4{0.90f, 0.92f, 0.95f, 0.42f},
                       {1, 1, 1, r_en ? 0.90f : 0.45f});
    draw_editor_icon(ui, EditorIcon::Redo, {rb.x + 6, rb.y + 6, 18, 18}, kIconMonoDark, r_en ? 1.0f : 0.30f);
    font.draw_text(std::to_string(editor.redo_count()), rb.x + 28, rb.y + 8, 10,
                   r_en ? kIconMonoDark : Color4::from_hex(0x64748B), true);
    if (rb.contains(mouse)) {
        has_tooltip_ = true; tooltip_anchor_ = rb;
        tooltip_title_ = tr("Redo [Ctrl+Y]", "Повторить [Ctrl+Y]");
        tooltip_desc_ = std::string(tr("Redo steps: ", "Шагов вперёд: ")) + std::to_string(editor.redo_count());
    }
    if (clicked && r_hov) act.redo = true;

    // Right actions: 3D/2D, Save/Open, Test/Play, Exit
    float rx = bar.x + bar.w - 10.0f;
    if (ui.draw_button(font, {rx - 74, y, 74, 30}, tr("Menu", "В меню"), mouse, clicked, false, true, Color4::from_hex(0x64748B), 11)) {
        act.return_to_lobby = true;
    }
    rx -= 80.0f;

    Rect pb{rx - 134, y, 134, 30};
    if (ui.draw_button(font, pb, tr("   Test / Play", "   Тест / Играть"), mouse, clicked, true, true, Color4::from_hex(0x10B981), 11)) {
        act.test_play = true;
    }
    draw_editor_icon(ui, EditorIcon::Play, {pb.x + 10, pb.y + 7, 16, 16}, kIconMonoLight);
    rx -= 140.0f;

    Rect sb{rx - 150, y, 150, 30};
    if (ui.draw_button(font, sb, tr("   Save / File", "   Сохранить / Файл"), mouse, clicked, ui_state.show_save_load, true, Color4::from_hex(0x2563EB), 11)) {
        ui_state.show_save_load = !ui_state.show_save_load;
        if (ui_state.show_save_load) act.refresh_files = true;
    }
    draw_editor_icon(ui, EditorIcon::Save, {sb.x + 8, sb.y + 7, 16, 16},
                     ui_state.show_save_load ? kIconMonoLight : kIconMonoDark);
    rx -= 156.0f;

    if (ui.draw_button(font, {rx - 72, y, 72, 30}, zoom_val > 0.5f ? tr("View 3D", "Вид 3D") : tr("View 2D", "Вид 2D"),
                       mouse, clicked, false, true, Color4::from_hex(0x0EA5E9), 10)) {
        act.toggle_3d2d = true;
    }
}

void EditorUiRenderer::draw_left_panel(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                                       UiGlassRenderer& ui, FontRenderer& font,
                                       float view_h, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act) {
    Rect panel{0.0f, 60.0f, 318.0f, std::max(300.0f, view_h - 60.0f - 52.0f)};
    blocked_rects_.push_back(panel);
    ui.draw_glass_panel(panel, 0.0f, {0.965f, 0.985f, 1.0f, 0.78f}, {1, 1, 1, 0.90f}, 0.0f);

    float x = panel.x + 14.0f;
    float w = panel.w - 28.0f;
    float y = panel.y + 14.0f;
    float bottom_y = panel.y + panel.h - 12.0f;

    switch (editor.tab) {
        case EditorTab::Generator:
            draw_tab_generator(state, editor, ui_state, ui, font, x, y, w, mouse, clicked, lmb_held, act);
            break;
        case EditorTab::Terrain:
            draw_tab_terrain(state, editor, ui_state, ui, font, x, y, w, mouse, clicked, lmb_held, act);
            break;
        case EditorTab::Nations:
            draw_tab_nations(state, editor, ui_state, ui, font, x, y, w, bottom_y, mouse, clicked, act);
            break;
        case EditorTab::Buildings:
            draw_tab_buildings(state, editor, ui, font, x, y, w, mouse, clicked, act);
            break;
        case EditorTab::Units:
            draw_tab_units(state, editor, ui, font, x, y, w, mouse, clicked, act);
            break;
        case EditorTab::Diplomacy:
            draw_tab_diplomacy(state, editor, ui_state, ui, font, x, y, w, bottom_y, mouse, clicked, lmb_held, act);
            break;
    }
}

void EditorUiRenderer::draw_tab_generator(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                                          UiGlassRenderer& ui, FontRenderer& font,
                                          float x, float y, float w, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act) {
    auto& cfg = ui_state.rand_cfg;
    if (ui_state.gen_seed_text.empty()) {
        ui_state.gen_seed_text = cfg.seed_text.empty() ? std::to_string(cfg.seed) : cfg.seed_text;
    }

    float bw2 = (w - 6.0f) * 0.5f;

    // 1. Planet Size
    font.draw_text(tr("Planet Size", "Размер планеты"), x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    const int sz_vals[5] = {6, 8, 10, 12, 17};
    const char* sz_labels[5] = {"362", "642", "1002", "1442", "2892"};
    float sbw = (w - 16.0f) / 5.0f;
    for (int i = 0; i < 5; ++i) {
        if (ui.draw_button(font, {x + i * (sbw + 4.0f), y, sbw, 22}, sz_labels[i],
                           mouse, clicked, cfg.freq_n == sz_vals[i], true, Color4::from_hex(0x0EA5E9), 9)) {
            cfg.freq_n = sz_vals[i];
            editor.template_freq_n = sz_vals[i];
            int mx = max_nations_for_world(cfg.freq_n, cfg.water_fraction);
            cfg.num_nations = clamp_val(cfg.num_nations, 0, mx);
        }
    }
    y += 28;

    // 2. Number of Nations (0 .. max_nat; 0 allowed on pure-ocean or sandbox worlds)
    int max_nat = max_nations_for_world(cfg.freq_n, cfg.water_fraction);
    cfg.num_nations = clamp_val(cfg.num_nations, 0, max_nat);
    char nb_lbl[80];
    std::snprintf(nb_lbl, sizeof(nb_lbl), tr("Nations: %d (max %d)", "Количество стран: %d (макс. %d)"), cfg.num_nations, max_nat);
    font.draw_text(nb_lbl, x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    if (ui.draw_button(font, {x, y, 24, 18}, "-", mouse, clicked, false, cfg.num_nations > 0, Color4::from_hex(0x2563EB), 10)) {
        cfg.num_nations = std::max(0, cfg.num_nations - 1);
    }
    float nf_val = static_cast<float>(cfg.num_nations);
    float nf_max = static_cast<float>(std::max(1, max_nat));
    if (max_nat > 0) {
        if (ui.draw_slider({x + 31, y, w - 62, 18}, nf_val, 0.0f, nf_max, mouse, lmb_held, clicked, Color4::from_hex(0x2563EB))) {
            cfg.num_nations = clamp_val(static_cast<int>(std::lround(nf_val)), 0, max_nat);
        }
    } else {
        ui.draw_solid_rect({x + 31, y + 6, w - 62, 6}, 3.0f, Color4::from_hex(0xCBD5E1, 0.6f));
    }
    if (ui.draw_button(font, {x + w - 24, y, 24, 18}, "+", mouse, clicked, false, cfg.num_nations < max_nat, Color4::from_hex(0x2563EB), 10)) {
        cfg.num_nations = std::min(max_nat, cfg.num_nations + 1);
    }
    y += 23;

    // 3. Water / Ocean fraction (0% .. 100%)
    char wf_lbl[80];
    std::snprintf(wf_lbl, sizeof(wf_lbl), tr("Water / Oceans: %d%%", "Доля воды / океанов: %d%%"), static_cast<int>(std::lround(cfg.water_fraction * 100.0f)));
    font.draw_text(wf_lbl, x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    if (ui.draw_button(font, {x, y, 24, 18}, "-", mouse, clicked, false, cfg.water_fraction > 0.001f, Color4::from_hex(0x0284C7), 10)) {
        cfg.water_fraction = clamp_val(cfg.water_fraction - 0.05f, 0.0f, 1.0f);
        if (cfg.water_fraction < 0.025f) cfg.water_fraction = 0.0f;
    }
    ui.draw_slider({x + 31, y, w - 62, 18}, cfg.water_fraction, 0.0f, 1.0f, mouse, lmb_held, clicked, Color4::from_hex(0x0284C7));
    if (ui.draw_button(font, {x + w - 24, y, 24, 18}, "+", mouse, clicked, false, cfg.water_fraction < 0.999f, Color4::from_hex(0x0284C7), 10)) {
        cfg.water_fraction = clamp_val(cfg.water_fraction + 0.05f, 0.0f, 1.0f);
        if (cfg.water_fraction > 0.975f) cfg.water_fraction = 1.0f;
    }
    y += 23;

    // 4. Relief / Highlands fraction (0% .. 100% of land)
    char hf_lbl[80];
    std::snprintf(hf_lbl, sizeof(hf_lbl), tr("Highlands / Relief: %d%%", "Рельеф / горы (шахты): %d%%"), static_cast<int>(std::lround(cfg.highland_fraction * 100.0f)));
    font.draw_text(hf_lbl, x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    if (ui.draw_button(font, {x, y, 24, 18}, "-", mouse, clicked, false, cfg.highland_fraction > 0.001f, Color4::from_hex(0x475569), 10)) {
        cfg.highland_fraction = clamp_val(cfg.highland_fraction - 0.05f, 0.0f, 1.0f);
        if (cfg.highland_fraction < 0.025f) cfg.highland_fraction = 0.0f;
    }
    ui.draw_slider({x + 31, y, w - 62, 18}, cfg.highland_fraction, 0.0f, 1.0f, mouse, lmb_held, clicked, Color4::from_hex(0x475569));
    if (ui.draw_button(font, {x + w - 24, y, 24, 18}, "+", mouse, clicked, false, cfg.highland_fraction < 0.999f, Color4::from_hex(0x475569), 10)) {
        cfg.highland_fraction = clamp_val(cfg.highland_fraction + 0.05f, 0.0f, 1.0f);
        if (cfg.highland_fraction > 0.975f) cfg.highland_fraction = 1.0f;
    }
    y += 23;

    // 5. Neutral land fraction (0% .. 100%)
    char nf_lbl[80];
    std::snprintf(nf_lbl, sizeof(nf_lbl), tr("Neutral Land: %d%%", "Нейтральные земли: %d%%"), static_cast<int>(std::lround(cfg.neutral_fraction * 100.0f)));
    font.draw_text(nf_lbl, x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    if (ui.draw_button(font, {x, y, 24, 18}, "-", mouse, clicked, false, cfg.neutral_fraction > 0.001f, Color4::from_hex(0x10B981), 10)) {
        cfg.neutral_fraction = clamp_val(cfg.neutral_fraction - 0.05f, 0.0f, 1.0f);
        if (cfg.neutral_fraction < 0.025f) cfg.neutral_fraction = 0.0f;
    }
    ui.draw_slider({x + 31, y, w - 62, 18}, cfg.neutral_fraction, 0.0f, 1.0f, mouse, lmb_held, clicked, Color4::from_hex(0x10B981));
    if (ui.draw_button(font, {x + w - 24, y, 24, 18}, "+", mouse, clicked, false, cfg.neutral_fraction < 0.999f, Color4::from_hex(0x10B981), 10)) {
        cfg.neutral_fraction = clamp_val(cfg.neutral_fraction + 0.05f, 0.0f, 1.0f);
        if (cfg.neutral_fraction > 0.975f) cfg.neutral_fraction = 1.0f;
    }
    y += 24;

    // 6. Compact 2-column row: Continent Scale | Polar Ocean Bias
    float hw = (w - 8.0f) * 0.5f;
    char cs_lbl[48], pb_lbl[48];
    std::snprintf(cs_lbl, sizeof(cs_lbl), tr("Continents: %.1fx", "Материки: %.1fx"), cfg.continent_scale);
    std::snprintf(pb_lbl, sizeof(pb_lbl), tr("Polar Sea: %d%%", "Полюс. моря: %d%%"), static_cast<int>(std::lround(cfg.polar_ocean_bias * 100.0f)));
    font.draw_text(cs_lbl, x, y, 9, Color4::from_hex(0x334155), true);
    font.draw_text(pb_lbl, x + hw + 8.0f, y, 9, Color4::from_hex(0x334155), true);
    y += 13;
    ui.draw_slider({x, y, hw, 16}, cfg.continent_scale, 0.4f, 2.4f, mouse, lmb_held, clicked, Color4::from_hex(0x0D9488));
    ui.draw_slider({x + hw + 8.0f, y, hw, 16}, cfg.polar_ocean_bias, 0.0f, 0.50f, mouse, lmb_held, clicked, Color4::from_hex(0x0284C7));
    y += 22;

    // 7. Deposit Richness Bias (full-width row)
    char dp_lbl[64];
    std::snprintf(dp_lbl, sizeof(dp_lbl), tr("Deposit Richness: %d%%", "Богатство залежей: %d%%"), static_cast<int>(std::lround(cfg.deposit_richness_bias * 100.0f)));
    font.draw_text(dp_lbl, x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    if (ui.draw_button(font, {x, y, 24, 18}, "-", mouse, clicked, false, cfg.deposit_richness_bias > 0.01f, Color4::from_hex(0xF59E0B), 10)) {
        cfg.deposit_richness_bias = clamp_val(cfg.deposit_richness_bias - 0.10f, 0.0f, 2.0f);
    }
    ui.draw_slider({x + 31, y, w - 62, 18}, cfg.deposit_richness_bias, 0.0f, 2.0f, mouse, lmb_held, clicked, Color4::from_hex(0xF59E0B));
    if (ui.draw_button(font, {x + w - 24, y, 24, 18}, "+", mouse, clicked, false, cfg.deposit_richness_bias < 1.99f, Color4::from_hex(0xF59E0B), 10)) {
        cfg.deposit_richness_bias = clamp_val(cfg.deposit_richness_bias + 0.10f, 0.0f, 2.0f);
    }
    y += 24;

    // 8. Resource Richness (Economy) — localized via economy_richness_name()
    font.draw_text(tr("Resource Richness (Economy)", "Богатство ресурсов (экономика)"), x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    float rbw = (w - 8.0f) / 3.0f;
    for (int i = 0; i < 3; ++i) {
        const auto& rd = kEconomyRichnessDefs[i];
        Color4 rc = (i == 0) ? Color4::from_hex(0xDC2626) : (i == 1 ? Color4::from_hex(0x0EA5E9) : Color4::from_hex(0x10B981));
        if (ui.draw_button(font, {x + i * (rbw + 4.0f), y, rbw, 22}, economy_richness_name(rd.id),
                           mouse, clicked, cfg.economy_richness == rd.id, true, rc, 9)) {
            cfg.economy_richness = rd.id;
        }
    }
    const auto& cur_ec = get_economy_richness_def(cfg.economy_richness);
    y += 25;
    char ebuf[112];
    std::snprintf(ebuf, sizeof(ebuf), tr("Output: %.0f%% | Cost: %.0f%% | Start: %.0f%%",
                                         "Добыча: %.0f%% • Цены: %.0f%% • Старт: %.0f%%"),
                  cur_ec.output_mult * 100.0f, cur_ec.cost_mult * 100.0f, cur_ec.start_res_mult * 100.0f);
    font.draw_text(ebuf, x, y, 9, Color4::from_hex(0x64748B));
    y += 15;

    // 9. Seed text input + Random button
    font.draw_text(tr("Generation Seed (number or word)", "Seed генерации (число или слово)"), x, y, 10, Color4::from_hex(0x334155), true);
    y += 14;
    Rect seed_box{x, y, w - 84.0f, 23.0f};
    TextInputSpec seed_spec;
    seed_spec.max_bytes = 28;
    if (ui.draw_text_input(font, seed_box, ui_state.gen_seed_text, ui_state.editing_gen_seed,
                           mouse, clicked, lmb_held, seed_spec, Color4::from_hex(0x2563EB), 10, 7.0f)) {
        ui_state.clear_text_focus();
        ui_state.editing_gen_seed = true;
    }
    if (ui.draw_button(font, {x + w - 78.0f, y, 78.0f, 23.0f}, tr("Random", "Случайный"), mouse, clicked, false, true, Color4::from_hex(0x475569), 9)) {
        uint64_t next_s = cfg.seed * 6364136223846793005ULL + 1442695040888963407ULL;
        next_s = (next_s >> 16) % 99999999ULL + 1000ULL;
        cfg.seed = next_s;
        cfg.seed_text = std::to_string(next_s);
        ui_state.gen_seed_text = cfg.seed_text;
    }
    y += 29;

    // 10. Live preview card
    int est_total = 10 * cfg.freq_n * cfg.freq_n + 2;
    int est_water = clamp_val(static_cast<int>(std::lround(est_total * cfg.water_fraction)), 0, est_total);
    int est_land = est_total - est_water;
    int est_hl = clamp_val(static_cast<int>(std::lround(est_land * cfg.highland_fraction)), 0, est_land);
    ui.draw_solid_rect({x, y, w, 36}, 9.0f, {1, 1, 1, 0.76f}, Color4::from_hex(0xCBD5E1, 0.72f));
    char p1[112], p2[112];
    std::snprintf(p1, sizeof(p1), tr("Hexes: %d | Land: %d | Hills: %d", "Гексов: %d • Суша: %d • Горы: %d"), est_total, est_land, est_hl);
    std::snprintf(p2, sizeof(p2), tr("Current: %zu nat. | n=%d | Nuke: %.0fM", "Сейчас: %zu стран • n=%d • ЯО: %.0fМ"),
                  state.nations.size(), state.freq_n,
                  scaled_metal_cost(kWarheadMetalCost, cfg.economy_richness));
    font.draw_text(p1, x + 10, y + 4, 9, Color4::from_hex(0x1E293B), true);
    font.draw_text(p2, x + 10, y + 19, 9, Color4::from_hex(0x475569));
    y += 42;

    // 11. Default starter kit toggle
    Rect kbtn{x, y, w, 23};
    if (ui.draw_button(font, kbtn,
                       cfg.grant_default_kit ? tr("Default Starter Kit: ON", "Набор по умолч.: ВКЛ")
                                             : tr("Default Starter Kit: OFF", "Набор по умолч.: ВЫКЛ"),
                       mouse, clicked, cfg.grant_default_kit, true, Color4::from_hex(0x059669), 10)) {
        cfg.grant_default_kit = !cfg.grant_default_kit;
    }
    if (kbtn.contains(mouse)) {
        has_tooltip_ = true; tooltip_anchor_ = kbtn;
        tooltip_title_ = tr("Default Starter Kit", "Стартовый набор по умолчанию");
        tooltip_desc_ = tr("Mine, Factory, Reactor, Barracks and 2 light divisions.",
                           "Шахта, Фабрика, Реактор, Казарма и 2 лёгкие дивизии.");
    }
    y += 28;

    // 12. Generate Planet + Reset defaults
    if (ui.draw_button(font, {x, y, w - 74.0f, 27}, tr("Generate Planet", "Создать планету"), mouse, clicked, true, true, Color4::from_hex(0x0284C7), 11)) {
        cfg.freq_n = editor.template_freq_n;
        cfg.seed_text = ui_state.gen_seed_text;
        cfg.seed = parse_or_hash_seed(cfg.seed_text);
        act.init_random = true;
    }
    if (ui.draw_button(font, {x + w - 68.0f, y, 68.0f, 27}, tr("Reset", "Сброс"), mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) {
        WorldGenConfig def;
        def.freq_n = cfg.freq_n;
        def.seed = cfg.seed;
        def.seed_text = cfg.seed_text;
        cfg = def;
    }
    y += 33;

    // 13. Quick blank templates
    ui.draw_solid_rect({x, y, w, 1.2f}, 0.6f, {0.15f, 0.23f, 0.35f, 0.14f});
    y += 7;
    if (ui.draw_button(font, {x, y, bw2, 23}, tr("Blank Ocean", "Чистый океан"), mouse, clicked, false, true, Color4::from_hex(0x0284C7), 10)) {
        act.init_blank_ocean = true;
        act.template_freq_n = editor.template_freq_n;
    }
    if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 23}, tr("Blank Plains", "Чистая равнина"), mouse, clicked, false, true, Color4::from_hex(0x10B981), 10)) {
        act.init_blank_plains = true;
        act.template_freq_n = editor.template_freq_n;
    }
}

void EditorUiRenderer::draw_tab_terrain(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                                        UiGlassRenderer& ui, FontRenderer& font,
                                        float x, float y, float w, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act) {
    (void)state; (void)ui_state; (void)lmb_held;
    float bw2 = (w - 6.0f) * 0.5f;

    font.draw_text(tr("Biome (LMB on map)", "Биом (ЛКМ по карте)"), x, y, 12, Color4::from_hex(0x0F172A), true);
    y += 22;
    float bw3 = (w - 8.0f) / 3.0f;
    if (ui.draw_button(font, {x, y, bw3, 28}, tr("Water", "Океан"), mouse, clicked,
                       editor.terrain_tool == TerrainTool::Water, true, Color4::from_hex(0x0284C7), 11)) {
        editor.terrain_tool = TerrainTool::Water;
    }
    if (ui.draw_button(font, {x + bw3 + 4, y, bw3, 28}, tr("Plains", "Равнина"), mouse, clicked,
                       editor.terrain_tool == TerrainTool::Plains, true, Color4::from_hex(0x10B981), 11)) {
        editor.terrain_tool = TerrainTool::Plains;
    }
    if (ui.draw_button(font, {x + (bw3 + 4) * 2, y, bw3, 28}, tr("Hills", "Горы"), mouse, clicked,
                       editor.terrain_tool == TerrainTool::Highlands, true, Color4::from_hex(0x475569), 11)) {
        editor.terrain_tool = TerrainTool::Highlands;
    }
    y += 40;

    font.draw_text(tr("Deposit richness", "Богатство залежей сырья"), x, y, 12, Color4::from_hex(0x0F172A), true);
    y += 22;
    if (ui.draw_button(font, {x, y, w, 26}, tr("Deposit brush", "Кисть залежей"), mouse, clicked,
                       editor.terrain_tool == TerrainTool::Deposit, true, Color4::from_hex(0x1E242B), 11)) {
        editor.terrain_tool = TerrainTool::Deposit;
    }
    y += 32;
    for (int i = 0; i < 4; ++i) {
        auto dr = static_cast<DepositRichness>(i);
        int col = i % 2, row = i / 2;
        char lbl[64];
        std::snprintf(lbl, sizeof(lbl), "%s (%s)", deposit_richness_name(dr), deposit_richness_short(dr));
        if (ui.draw_button(font, {x + col * (bw2 + 6), y + row * 29, bw2, 25}, lbl, mouse, clicked,
                           editor.deposit_brush == dr, true, Color4::from_hex(0x1E242B), 9)) {
            editor.deposit_brush = dr;
            editor.terrain_tool = TerrainTool::Deposit;
        }
    }
    y += 74;

    ui.draw_solid_rect({x, y, w, 1.2f}, 0.6f, {0.15f, 0.23f, 0.35f, 0.14f});
    y += 12;
    font.draw_text(tr("Quick blank template:", "Быстрый чистый шаблон:"), x, y, 11, Color4::from_hex(0x334155), true);
    y += 19;
    if (ui.draw_button(font, {x, y, bw2, 26}, tr("Blank Ocean", "Чистый океан"), mouse, clicked, false, true, Color4::from_hex(0x0284C7), 10)) {
        act.init_blank_ocean = true;
        act.template_freq_n = editor.template_freq_n;
    }
    if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 26}, tr("Blank Plains", "Чистая равнина"), mouse, clicked, false, true, Color4::from_hex(0x10B981), 10)) {
        act.init_blank_plains = true;
        act.template_freq_n = editor.template_freq_n;
    }
    y += 38;
    if (ui.draw_button(font, {x, y, w, 28}, tr("<- Open World Generator", "<- Открыть Генератор мира"), mouse, clicked, false, true, Color4::from_hex(0x0284C7), 10)) {
        editor.tab = EditorTab::Generator;
    }
    y += 42;
    font.draw_text(tr("LMB: paint | RMB: erase | Alt+LMB: eyedropper", "ЛКМ: рисовать • ПКМ: стереть • Alt+ЛКМ: пипетка"), x, y, 9, Color4::from_hex(0x64748B));
    font.draw_text(tr("Land->water removes buildings/divs; water->land removes ships.",
                      "Суша->вода удаляет здания/дивизии, вода->суша — корабли."), x, y + 14, 9, Color4::from_hex(0x64748B));
}

void EditorUiRenderer::draw_tab_nations(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                                        UiGlassRenderer& ui, FontRenderer& font,
                                        float x, float y, float w, float bottom_y, Vec2 mouse, bool clicked, EditorUiAction& act) {
    float bw2 = (w - 6.0f) * 0.5f;
    if (ui.draw_button(font, {x, y, bw2, 26}, tr("Paint border", "Красить границу"), mouse, clicked,
                       editor.border_tool == BorderTool::PaintNation, true, Color4::from_hex(0x1E242B), 10)) {
        editor.border_tool = BorderTool::PaintNation;
    }
    if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 26}, tr("Erase (neutral)", "Ластик (нейтр.)"), mouse, clicked,
                       editor.border_tool == BorderTool::EraseNeutral, true, Color4::from_hex(0x64748B), 10)) {
        editor.border_tool = BorderTool::EraseNeutral;
    }
    y += 32;

    if (ui.draw_button(font, {x, y, bw2, 24}, tr("+ New Nation", "+ Новая страна"), mouse, clicked, false, true, Color4::from_hex(0x10B981), 10)) {
        act.add_nation = true;
    }
    if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 24}, tr("Delete Nation", "Удалить страну"), mouse, clicked, false,
                       state.find_nation(editor.selected_nation) != nullptr, Color4::from_hex(0xDC2626), 10)) {
        act.remove_nation = true;
        act.target_nation = editor.selected_nation;
    }
    y += 30;

    // Scrollable nation list
    int vis = 5;
    int max_sc = std::max(0, static_cast<int>(state.nations.size()) - vis);
    ui_state.nation_scroll = clamp_val(ui_state.nation_scroll, 0, max_sc);
    font.draw_text(std::string(tr("Nations (", "Страны (")) + std::to_string(state.nations.size()) + "):", x, y, 10, Color4::from_hex(0x334155), true);
    if (max_sc > 0) {
        if (ui.draw_button(font, {x + w - 46, y - 3, 21, 17}, "^", mouse, clicked, false, ui_state.nation_scroll > 0, Color4::from_hex(0x64748B), 9)) {
            ui_state.nation_scroll = std::max(0, ui_state.nation_scroll - 2);
        }
        if (ui.draw_button(font, {x + w - 22, y - 3, 21, 17}, "v", mouse, clicked, false, ui_state.nation_scroll < max_sc, Color4::from_hex(0x64748B), 9)) {
            ui_state.nation_scroll = std::min(max_sc, ui_state.nation_scroll + 2);
        }
    }
    y += 17;

    for (int i = 0; i < vis; ++i) {
        size_t idx = static_cast<size_t>(ui_state.nation_scroll + i);
        if (idx >= state.nations.size()) break;
        const auto& n = state.nations[idx];
        bool sel = (n.id == editor.selected_nation);
        char lbl[96];
        std::snprintf(lbl, sizeof(lbl), "%s (%d)", n.name.c_str(), n.tile_count);
        Rect row{x, y, w, 22};
        if (ui.draw_button(font, row, lbl, mouse, clicked, sel, true, n.color, 10)) {
            editor.selected_nation = n.id;
            editor.border_tool = BorderTool::PaintNation;
            ui_state.nat_hex_text = color_to_hex(n.color);
        }
        ui.draw_circle({row.x + 12, row.y + 11}, 4.5f, n.color, {1, 1, 1, 0.9f});
        y += 24;
    }
    y += 8;

    Nation* nat = state.find_nation(editor.selected_nation);
    if (nat) {
        ui.draw_solid_rect({x, y, w, 1.2f}, 0.6f, {0.15f, 0.23f, 0.35f, 0.14f});
        y += 8;

        font.draw_text(tr("Name:", "Название:"), x, y, 10, Color4::from_hex(0x334155), true);
        y += 14;
        Rect nbox{x, y, w, 25};
        TextInputSpec n_spec;
        n_spec.max_bytes = 36;
        if (ui.draw_text_input(font, nbox, nat->name, ui_state.editing_nat_name,
                               mouse, clicked, false, n_spec, Color4::from_hex(0x2563EB), 11, 7.0f)) {
            ui_state.clear_text_focus();
            ui_state.editing_nat_name = true;
        }
        y += 30;

        // Swatches + HEX color
        for (int i = 0; i < 8; ++i) {
            Color4 sw = Color4::from_hex(kEditorPalette[i]);
            Vec2 sc{x + 12 + i * 24.0f, y + 11};
            ui.draw_circle(sc, 8.5f, sw, Color4{1, 1, 1, 0.9f});
            if (clicked && Rect{sc.x - 10, sc.y - 10, 20, 20}.contains(mouse)) {
                nat->color = sw;
                ui_state.nat_hex_text = color_to_hex(sw);
            }
        }
        Rect hbox{x + w - 82, y, 82, 22};
        TextInputSpec h_spec;
        h_spec.max_bytes = 7;
        h_spec.placeholder = "#3B82F6";
        if (ui.draw_text_input(font, hbox, ui_state.nat_hex_text, ui_state.editing_nat_hex,
                               mouse, clicked, false, h_spec, Color4::from_hex(0x2563EB), 10, 6.0f)) {
            ui_state.clear_text_focus();
            ui_state.editing_nat_hex = true;
        }
        Color4 parsed;
        if (parse_hex_color(ui_state.nat_hex_text, parsed)) {
            nat->color = parsed;
        }
        y += 28;

        // Starting Metal & Energy
        char mb[48];
        std::snprintf(mb, sizeof(mb), tr("Start Metal: %.0f", "Старт. Металл: %.0f"), nat->start_metal);
        font.draw_text(mb, x, y + 4, 10, Color4::from_hex(0x334155), true);
        if (ui.draw_button(font, {x + w - 98, y, 46, 21}, "-25", mouse, clicked, false, true, Color4::from_hex(0x64748B), 9)) {
            nat->start_metal = std::max(0.0f, nat->start_metal - 25.0f);
        }
        if (ui.draw_button(font, {x + w - 48, y, 48, 21}, "+25", mouse, clicked, false, true, Color4::from_hex(0x10B981), 9)) {
            nat->start_metal += 25.0f;
        }
        y += 25;

        char eb[48];
        std::snprintf(eb, sizeof(eb), tr("Start Energy: %.0f", "Старт. Энергия: %.0f"), nat->start_energy);
        font.draw_text(eb, x, y + 4, 10, Color4::from_hex(0x334155), true);
        if (ui.draw_button(font, {x + w - 98, y, 46, 21}, "-25", mouse, clicked, false, true, Color4::from_hex(0x64748B), 9)) {
            nat->start_energy = std::max(0.0f, nat->start_energy - 25.0f);
        }
        if (ui.draw_button(font, {x + w - 48, y, 48, 21}, "+25", mouse, clicked, false, true, Color4::from_hex(0x10B981), 9)) {
            nat->start_energy += 25.0f;
        }
        y += 27;

        if (ui.draw_button(font, {x, y, w, 24},
                           nat->playable ? tr("Player selectable: YES", "Выбор игроком: РАЗРЕШЁН")
                                         : tr("Player selectable: AI ONLY", "Выбор игроком: ТОЛЬКО ИИ"),
                           mouse, clicked, nat->playable, true,
                           nat->playable ? Color4::from_hex(0x10B981) : Color4::from_hex(0x64748B), 10)) {
            nat->playable = !nat->playable;
        }
        y += 30;

        font.draw_text(tr("AI Personality:", "Характер ИИ:"), x, y, 10, Color4::from_hex(0x334155), true);
        y += 15;
        for (int i = 0; i < 4; ++i) {
            auto p = static_cast<AiPersonality>(i);
            int col = i % 2, row = i / 2;
            if (ui.draw_button(font, {x + col * (bw2 + 6), y + row * 24, bw2, 21},
                               ai_personality_name(p), mouse, clicked,
                               nat->ai_personality == p, true, Color4::from_hex(0x1E242B), 9)) {
                nat->ai_personality = p;
            }
        }
    }

    // Starter kit & clear buttons pinned neatly near bottom of left panel
    float ky = bottom_y - 55.0f;
    Rect kn_btn{x, ky, bw2, 23};
    if (ui.draw_button(font, kn_btn, tr("Kit (nation)", "Набор (стране)"), mouse, clicked, false,
                       state.find_nation(editor.selected_nation) != nullptr, Color4::from_hex(0x059669), 9)) {
        act.grant_default_kit_nation = true;
        act.target_nation = editor.selected_nation;
    }
    Rect ka_btn{x + bw2 + 6, ky, bw2, 23};
    if (ui.draw_button(font, ka_btn, tr("Kit (all)", "Набор (всем)"), mouse, clicked, false,
                       !state.nations.empty(), Color4::from_hex(0x047857), 9)) {
        act.grant_default_kit_all = true;
    }
    if (kn_btn.contains(mouse) || ka_btn.contains(mouse)) {
        has_tooltip_ = true; tooltip_anchor_ = kn_btn.contains(mouse) ? kn_btn : ka_btn;
        tooltip_title_ = tr("Default Starter Kit", "Набор по умолчанию");
        tooltip_desc_ = tr("Mine, Factory, Reactor, Barracks and 2 divisions.",
                           "Шахта, Фабрика, Реактор, Казарма и 2 дивизии.");
    }
    float cy = bottom_y - 26.0f;
    if (ui.draw_button(font, {x, cy, bw2, 25}, tr("Clear Nation", "Очистить страну"), mouse, clicked, false,
                       state.find_nation(editor.selected_nation) != nullptr, Color4::from_hex(0xF59E0B), 10)) {
        act.clear_nation_territory = true;
        act.target_nation = editor.selected_nation;
    }
    if (ui.draw_button(font, {x + bw2 + 6, cy, bw2, 25}, tr("Reset Borders", "Сброс границ"), mouse, clicked, false, true, Color4::from_hex(0xDC2626), 10)) {
        act.clear_all_borders = true;
    }
}

void EditorUiRenderer::draw_tab_buildings(GameState& state, WorldEditor& editor,
                                          UiGlassRenderer& ui, FontRenderer& font,
                                          float x, float y, float w, Vec2 mouse, bool clicked, EditorUiAction& act) {
    TileState* t = (editor.selected_tile >= 0 && editor.selected_tile < static_cast<TileId>(state.tiles.size()))
                 ? &state.tiles[editor.selected_tile] : nullptr;
    if (!t) {
        font.draw_text(tr("Select a hex (LMB)", "Выберите гекс (ЛКМ)"), x, y, 12, Color4::from_hex(0x0F172A), true);
        font.draw_text(tr("Buildings place free and instantly.", "Здания ставятся бесплатно и мгновенно."), x, y + 20, 10, Color4::from_hex(0x64748B));
        y += 48;
    } else {
        std::string ow = tr("Neutral", "Нейтральная");
        if (const auto* n = state.find_nation(t->owner)) ow = n->name;
        char hdr[128];
        std::snprintf(hdr, sizeof(hdr), tr("Hex #%d • %s%s", "Гекс #%d • %s%s"), t->id, biome_name(t->biome),
                      t->is_coastal ? tr(" (coast)", " (берег)") : "");
        font.draw_text(hdr, x, y, 12, Color4::from_hex(0x0F172A), true);
        font.draw_text(std::string(tr("Owner: ", "Владелец: ")) + ow, x, y + 17, 10,
                       t->owner == kNeutralNation && t->biome != Biome::Water ? Color4::from_hex(0xB45309) : Color4::from_hex(0x475569), true);
        y += 38;

        // 3 slots with monochrome icon + trash remove
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& sl = t->slots[s];
            bool sel = (s == editor.selected_slot);
            Rect sr{x, y, w, 46.0f};
            ui.draw_solid_rect(sr, 10.0f, sel ? Color4{1, 1, 1, 0.94f} : Color4{0.94f, 0.97f, 1.0f, 0.62f},
                               sel ? kIconMonoDark.with_alpha(0.85f) : Color4{1, 1, 1, 0.85f});
            if (clicked && sr.contains(mouse)) editor.selected_slot = s;

            draw_building_icon(ui, sl.type, {sr.x + 8, sr.y + 9, 28, 28}, kIconMonoDark, sl.type == BuildingType::None ? 0.30f : 1.0f);
            font.draw_text(std::string(tr("Slot ", "Сл. ")) + std::to_string(s + 1) + ": " + state.get_building_display_name(sl.type), sr.x + 42, sr.y + 8, 11, Color4::from_hex(0x0F172A), true);

            if (sl.type == BuildingType::MissileSilo) {
                char wb[40];
                std::snprintf(wb, sizeof(wb), tr("Warheads: %d", "Зарядов: %d"), sl.warhead_count);
                font.draw_text(wb, sr.x + 42, sr.y + 26, 9, Color4::from_hex(0xB91C1C), true);
                if (ui.draw_button(font, {sr.x + sr.w - 86, sr.y + 22, 22, 18}, "-", mouse, clicked, sl.warhead_count > 0, sl.warhead_count > 0, Color4::from_hex(0x475569), 10)) {
                    act.target_slot = s; act.warhead_delta = -1;
                }
                if (ui.draw_button(font, {sr.x + sr.w - 60, sr.y + 22, 22, 18}, "+", mouse, clicked, sl.warhead_count < 10, sl.warhead_count < 10, Color4::from_hex(0xDC2626), 10)) {
                    act.target_slot = s; act.warhead_delta = +1;
                }
            } else {
                font.draw_text(sl.type == BuildingType::None ? tr("Empty slot", "Пустой слот") : tr("Ready (instant)", "Готово (мгновенно)"),
                               sr.x + 42, sr.y + 26, 9, Color4::from_hex(0x64748B));
            }
            if (sl.type != BuildingType::None) {
                Rect tb{sr.x + sr.w - 28, sr.y + 12, 20, 20};
                bool thov = tb.contains(mouse);
                ui.draw_solid_rect(tb, 6.0f, thov ? Color4::from_hex(0xFEE2E2) : Color4{1, 1, 1, 0.72f});
                draw_trash_icon(ui, {tb.x + 3, tb.y + 3, 14, 14}, kIconMonoDark, thov ? 1.0f : 0.65f);
                if (clicked && thov) {
                    act.remove_building = true;
                    act.target_slot = s;
                }
            }
            y += 52.0f;
        }
        y += 8.0f;
    }

    font.draw_text(tr("Place building (click icon):", "Поставить постройку (клик по иконке):"), x, y, 11, Color4::from_hex(0x334155), true);
    y += 18;
    float gap = 5.0f;
    float iw = (w - gap * 5.0f) / 6.0f;
    float ih = 48.0f;
    bool adj_nation_water = false;
    if (t && t->biome == Biome::Water) {
        for (TileId nb : t->neighbors) {
            if (nb >= 0 && nb < static_cast<TileId>(state.tiles.size()) &&
                state.tiles[nb].biome != Biome::Water && state.tiles[nb].owner != kNeutralNation) {
                adj_nation_water = true;
                break;
            }
        }
    }
    for (int i = 1; i < kBuildingTypeCount; ++i) {
        const auto& def = kBuildingDefs[i];
        int col = (i - 1) % 6, row = (i - 1) / 6;
        Rect br{x + col * (iw + gap), y + row * (ih + gap), iw, ih};
        bool avail = false;
        if (t) {
            if (def.water_only) avail = (t->biome == Biome::Water && adj_nation_water);
            else avail = (t->biome != Biome::Water && t->owner != kNeutralNation && (!def.requires_coastal || t->is_coastal));
        }
        bool sel = (editor.selected_building == def.type);
        bool hov = br.contains(mouse);
        ui.draw_solid_rect(br, 9.0f, sel ? Color4{1, 1, 1, 0.96f} : (avail ? Color4{0.96f, 0.98f, 1.0f, 0.72f} : Color4{0.90f, 0.92f, 0.95f, 0.40f}),
                           sel ? kIconMonoDark : Color4{1, 1, 1, avail ? 0.88f : 0.40f});
        draw_building_icon(ui, def.type, {br.x + (br.w - 24) * 0.5f, br.y + 4, 24, 24},
                           kIconMonoDark, avail ? 1.0f : 0.30f);
        font.draw_text_centered(state.get_building_short_code(def.type), br.x + br.w * 0.5f, br.y + br.h - 9, 8, Color4::from_hex(0x334155), true);
        if (hov) {
            has_tooltip_ = true; tooltip_anchor_ = br;
            tooltip_title_ = state.get_building_display_name(def.type);
            tooltip_desc_ = avail ? tr("Click to place in slot", "Клик — поставить в слот")
                                  : (def.water_only ? tr("Water hex adjacent to owned coast", "Вода рядом с землёй страны")
                                                    : (def.requires_coastal ? tr("Requires coastal hex", "Нужно побережье")
                                                                            : tr("Requires nation hex", "Нужен гекс страны")));
        }
        if (clicked && hov) {
            editor.selected_building = def.type;
            if (avail) {
                act.place_building = true;
                act.building_type = def.type;
                act.target_slot = editor.selected_slot;
            }
        }
    }
    y += 120.0f;
    font.draw_text(tr("RMB on map hex removes from active slot.", "ПКМ по гексу на карте — удалить из активного слота."), x, y, 9, Color4::from_hex(0x64748B));
}

void EditorUiRenderer::draw_tab_units(GameState& state, WorldEditor& editor,
                                      UiGlassRenderer& ui, FontRenderer& font,
                                      float x, float y, float w, Vec2 mouse, bool clicked, EditorUiAction& act) {
    // Active country picker
    font.draw_text(tr("Nation for unit placement:", "Страна для размещения юнитов:"), x, y, 11, Color4::from_hex(0x334155), true);
    y += 17;
    const Nation* nat = state.find_nation(editor.selected_nation);
    std::string nname = nat ? nat->name : tr("No nations", "Нет стран");
    if (ui.draw_button(font, {x, y, 28, 25}, "<", mouse, clicked, false, state.nations.size() > 1, Color4::from_hex(0x64748B), 11)) {
        for (size_t i = 0; i < state.nations.size(); ++i) {
            if (state.nations[i].id == editor.selected_nation) {
                editor.selected_nation = state.nations[(i + state.nations.size() - 1) % state.nations.size()].id;
                break;
            }
        }
    }
    ui.draw_solid_rect({x + 32, y, w - 64, 25}, 8.0f, {1, 1, 1, 0.85f}, nat ? nat->color : Color4::from_hex(0xCBD5E1));
    font.draw_text_centered(nname, x + w * 0.5f, y + 12.5f, 11, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {x + w - 28, y, 28, 25}, ">", mouse, clicked, false, state.nations.size() > 1, Color4::from_hex(0x64748B), 11)) {
        for (size_t i = 0; i < state.nations.size(); ++i) {
            if (state.nations[i].id == editor.selected_nation) {
                editor.selected_nation = state.nations[(i + 1) % state.nations.size()].id;
                break;
            }
        }
    }
    y += 34;

    float bw2 = (w - 6.0f) * 0.5f;
    if (ui.draw_button(font, {x, y, bw2, 26}, tr("Division (land)", "Дивизия (суша)"), mouse, clicked, editor.unit_tool == UnitTool::Division, true, Color4::from_hex(0x1E242B), 10)) {
        editor.unit_tool = UnitTool::Division;
    }
    if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 26}, tr("Fleet (water)", "Флот (вода)"), mouse, clicked, editor.unit_tool == UnitTool::Ship, true, Color4::from_hex(0x1E242B), 10)) {
        editor.unit_tool = UnitTool::Ship;
    }
    y += 30;
    if (ui.draw_button(font, {x, y, bw2, 26}, tr("Aircraft (AP)", "Авиация (АП)"), mouse, clicked, editor.unit_tool == UnitTool::Aircraft, true, Color4::from_hex(0x1E242B), 10)) {
        editor.unit_tool = UnitTool::Aircraft;
    }
    if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 26}, tr("Erase Unit", "Удалить юнит"), mouse, clicked, editor.unit_tool == UnitTool::Erase, true, Color4::from_hex(0xDC2626), 10)) {
        editor.unit_tool = UnitTool::Erase;
    }
    y += 38;

    if (editor.unit_tool == UnitTool::Division) {
        char lb[48], hb[48];
        std::snprintf(lb, sizeof(lb), tr("Light: %.0f", "Лёгкие: %.0f"), editor.div_light);
        std::snprintf(hb, sizeof(hb), tr("Heavy: %.0f", "Тяжёлые: %.0f"), editor.div_heavy);
        font.draw_text(lb, x, y + 4, 11, Color4::from_hex(0x0F172A), true);
        if (ui.draw_button(font, {x + w - 92, y, 42, 22}, "-6", mouse, clicked, false, editor.div_light >= 6, Color4::from_hex(0x64748B), 10)) editor.div_light = std::max(0.0f, editor.div_light - 6.0f);
        if (ui.draw_button(font, {x + w - 44, y, 44, 22}, "+6", mouse, clicked, false, true, Color4::from_hex(0x10B981), 10)) editor.div_light = std::min(120.0f, editor.div_light + 6.0f);
        y += 28;
        font.draw_text(hb, x, y + 4, 11, Color4::from_hex(0x0F172A), true);
        if (ui.draw_button(font, {x + w - 92, y, 42, 22}, "-5", mouse, clicked, false, editor.div_heavy >= 5, Color4::from_hex(0x64748B), 10)) editor.div_heavy = std::max(0.0f, editor.div_heavy - 5.0f);
        if (ui.draw_button(font, {x + w - 44, y, 44, 22}, "+5", mouse, clicked, false, true, Color4::from_hex(0x10B981), 10)) editor.div_heavy = std::min(80.0f, editor.div_heavy + 5.0f);
        y += 38;
        font.draw_text(tr("Click LMB on any land hex.", "Клик ЛКМ по любому сухопутному гексу."), x, y, 10, Color4::from_hex(0x64748B));
    } else if (editor.unit_tool == UnitTool::Ship) {
        font.draw_text(tr("Ship type (water only):", "Тип корабля (строго вода):"), x, y, 11, Color4::from_hex(0x0F172A), true);
        y += 20;
        float bw3 = (w - 8.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            auto st = static_cast<NavalUnitType>(i);
            Rect r{x + i * (bw3 + 4), y, bw3, 52};
            bool sel = (editor.ship_type == st);
            ui.draw_solid_rect(r, 9.0f, sel ? Color4{1, 1, 1, 0.96f} : Color4{0.96f, 0.98f, 1.0f, 0.68f},
                               sel ? kIconMonoDark : Color4{1, 1, 1, 0.85f});
            draw_naval_unit_icon(ui, st, {r.x + (r.w - 30) * 0.5f, r.y + 4, 30, 26}, kIconMonoDark, 1.0f);
            font.draw_text_centered(naval_unit_name(st), r.x + r.w * 0.5f, r.y + 40, 9, kIconMonoDark, sel);
            if (clicked && r.contains(mouse)) editor.ship_type = st;
        }
        y += 66;
        font.draw_text(tr("LMB on water hex. Links to nearest seaport.", "ЛКМ по водному гексу. Автопривязка к ближайшему порту."), x, y, 9, Color4::from_hex(0x64748B));
    } else if (editor.unit_tool == UnitTool::Aircraft) {
        font.draw_text(tr("Aircraft type (Airport slot):", "Тип самолёта (в слот Аэропорта):"), x, y, 11, Color4::from_hex(0x0F172A), true);
        y += 20;
        float bw3 = (w - 8.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            auto at = static_cast<AirUnitType>(i);
            Rect r{x + i * (bw3 + 4), y, bw3, 52};
            bool sel = (editor.air_type == at);
            ui.draw_solid_rect(r, 9.0f, sel ? Color4{1, 1, 1, 0.96f} : Color4{0.96f, 0.98f, 1.0f, 0.68f},
                               sel ? kIconMonoDark : Color4{1, 1, 1, 0.85f});
            draw_air_unit_icon(ui, at, {r.x + (r.w - 28) * 0.5f, r.y + 4, 28, 26}, kIconMonoDark, 1.0f);
            font.draw_text_centered(air_unit_name(at), r.x + r.w * 0.5f, r.y + 40, 9, kIconMonoDark, sel);
            if (clicked && r.contains(mouse)) editor.air_type = at;
        }
        y += 66;
        font.draw_text(tr("LMB on nation hex with an Airport.", "ЛКМ по гексу страны с построенным Аэропортом."), x, y, 9, Color4::from_hex(0x64748B));
    } else {
        font.draw_text(tr("LMB or RMB on hex removes divisions,", "ЛКМ или ПКМ по гексу удаляет дивизию,"), x, y, 10, Color4::from_hex(0x475569));
        font.draw_text(tr("ships or airport aircraft on that hex.", "корабль или самолёты аэропорта на этом гексе."), x, y + 16, 10, Color4::from_hex(0x475569));
    }
    (void)act;
}

void EditorUiRenderer::draw_tab_diplomacy(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                                          UiGlassRenderer& ui, FontRenderer& font,
                                          float x, float y, float w, float bottom_y, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act) {
    (void)act;
    float bw2 = (w - 6.0f) * 0.5f;
    if (ui.draw_button(font, {x, y, bw2, 26}, tr("Matrix", "Матрица"), mouse, clicked, ui_state.diplo_subtab == 0, true, Color4::from_hex(0x1E242B), 11)) {
        ui_state.diplo_subtab = 0;
    }
    if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 26}, tr("World Rules", "Правила мира"), mouse, clicked, ui_state.diplo_subtab == 1, true, Color4::from_hex(0x1E242B), 11)) {
        ui_state.diplo_subtab = 1;
    }
    y += 36;

    if (ui_state.diplo_subtab == 0) {
        if (state.nations.size() < 2) {
            font.draw_text(tr("Add at least 2 nations in the Nations tab.", "Добавьте минимум 2 страны во вкладке «Страны»."), x, y, 10, Color4::from_hex(0x64748B));
            return;
        }
        auto cycle_nat = [&](NationId& cur, int dir) {
            for (size_t i = 0; i < state.nations.size(); ++i) {
                if (state.nations[i].id == cur) {
                    cur = state.nations[(i + state.nations.size() + dir) % state.nations.size()].id;
                    return;
                }
            }
            cur = state.nations.front().id;
        };
        if (!state.find_nation(editor.diplo_a)) editor.diplo_a = state.nations[0].id;
        if (!state.find_nation(editor.diplo_b) || editor.diplo_b == editor.diplo_a) {
            editor.diplo_b = (state.nations[0].id != editor.diplo_a) ? state.nations[0].id : state.nations[1].id;
        }

        const Nation* na = state.find_nation(editor.diplo_a);
        const Nation* nb = state.find_nation(editor.diplo_b);
        if (ui.draw_button(font, {x, y, 24, 24}, "<", mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) cycle_nat(editor.diplo_a, -1);
        ui.draw_solid_rect({x + 28, y, w - 56, 24}, 7.0f, {1, 1, 1, 0.85f}, na->color);
        font.draw_text_centered("A: " + na->name, x + w * 0.5f, y + 12, 10, Color4::from_hex(0x0F172A), true);
        if (ui.draw_button(font, {x + w - 24, y, 24, 24}, ">", mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) cycle_nat(editor.diplo_a, +1);
        y += 28;
        if (ui.draw_button(font, {x, y, 24, 24}, "<", mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) cycle_nat(editor.diplo_b, -1);
        ui.draw_solid_rect({x + 28, y, w - 56, 24}, 7.0f, {1, 1, 1, 0.85f}, nb->color);
        font.draw_text_centered("B: " + nb->name, x + w * 0.5f, y + 12, 10, Color4::from_hex(0x0F172A), true);
        if (ui.draw_button(font, {x + w - 24, y, 24, 24}, ">", mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) cycle_nat(editor.diplo_b, +1);
        y += 34;

        if (editor.diplo_a != editor.diplo_b) {
            DiploStatus st = state.diplomacy.status(editor.diplo_a, editor.diplo_b);
            float bw3 = (w - 8.0f) / 3.0f;
            if (ui.draw_button(font, {x, y, bw3, 26}, tr("Ally", "Союз"), mouse, clicked, st == DiploStatus::Ally, true, Color4::from_hex(0x10B981), 10)) {
                editor.set_diplomacy_status(state, editor.diplo_a, editor.diplo_b, DiploStatus::Ally);
            }
            if (ui.draw_button(font, {x + bw3 + 4, y, bw3, 26}, tr("Neutral", "Нейтр."), mouse, clicked, st == DiploStatus::Neutral, true, Color4::from_hex(0x64748B), 10)) {
                editor.set_diplomacy_status(state, editor.diplo_a, editor.diplo_b, DiploStatus::Neutral);
            }
            if (ui.draw_button(font, {x + (bw3 + 4) * 2, y, bw3, 26}, tr("War", "Война"), mouse, clicked, st == DiploStatus::War, true, Color4::from_hex(0xDC2626), 10)) {
                editor.set_diplomacy_status(state, editor.diplo_a, editor.diplo_b, DiploStatus::War);
            }
            y += 33;

            bool ab = state.diplomacy.has_access(editor.diplo_a, editor.diplo_b);
            bool ba = state.diplomacy.has_access(editor.diplo_b, editor.diplo_a);
            if (ui.draw_button(font, {x, y, bw2, 24}, ab ? tr("Access A->B: YES", "Проход A->B: ДА") : tr("Access A->B: NO", "Проход A->B: НЕТ"), mouse, clicked, ab, true, Color4::from_hex(0x0EA5E9), 9)) {
                editor.set_diplomacy_access(state, editor.diplo_a, editor.diplo_b, !ab, ba);
            }
            if (ui.draw_button(font, {x + bw2 + 6, y, bw2, 24}, ba ? tr("Access B->A: YES", "Проход B->A: ДА") : tr("Access B->A: NO", "Проход B->A: НЕТ"), mouse, clicked, ba, true, Color4::from_hex(0x0EA5E9), 9)) {
                editor.set_diplomacy_access(state, editor.diplo_a, editor.diplo_b, ab, !ba);
            }
            y += 31;

            float nap = state.diplomacy.nap_remaining(editor.diplo_a, editor.diplo_b);
            char nb_t[48];
            std::snprintf(nb_t, sizeof(nb_t), tr("Non-aggression pact: %.0fs", "Пакт о ненап.: %.0fс"), nap);
            font.draw_text(nb_t, x, y, 10, Color4::from_hex(0x334155), true);
            y += 16;
            const float nap_opts[4] = {0.0f, 120.0f, 240.0f, 480.0f};
            const char* nap_lbl[4] = {tr("None", "Нет"), tr("120s", "120с"), tr("240s", "240с"), tr("480s", "480с")};
            float nw = (w - 12.0f) / 4.0f;
            for (int i = 0; i < 4; ++i) {
                if (ui.draw_button(font, {x + i * (nw + 4), y, nw, 22}, nap_lbl[i], mouse, clicked,
                                   std::abs(nap - nap_opts[i]) < 1.0f, true, Color4::from_hex(0x2563EB), 9)) {
                    editor.set_diplomacy_nap(state, editor.diplo_a, editor.diplo_b, nap_opts[i]);
                }
            }
            y += 30;

            float rel = state.diplomacy.relation(editor.diplo_a, editor.diplo_b);
            char rb_t[48];
            std::snprintf(rb_t, sizeof(rb_t), tr("Reputation: %+.0f", "Репутация: %+.0f"), rel);
            font.draw_text(rb_t, x, y, 10, Color4::from_hex(0x334155), true);
            y += 17;
            if (ui.draw_slider({x, y, w, 18}, rel, -100.0f, 100.0f, mouse, lmb_held, clicked,
                               rel >= 0.0f ? Color4::from_hex(0x10B981) : Color4::from_hex(0xEF4444))) {
                editor.set_diplomacy_relation(state, editor.diplo_a, editor.diplo_b, std::round(rel));
            }
            y += 28;
        }

        // Compact list of active treaties/wars
        ui.draw_solid_rect({x, y, w, 1.2f}, 0.6f, {0.15f, 0.23f, 0.35f, 0.14f});
        y += 8;
        font.draw_text(tr("Active treaties/wars:", "Активные договоры/войны:"), x, y, 10, Color4::from_hex(0x334155), true);
        y += 16;
        for (const auto& p : state.diplomacy.pairs) {
            if (p.status == DiploStatus::Neutral && !p.access_a_to_b && !p.access_b_to_a && p.nap_timer <= 0.1f) continue;
            if (y + 16 > bottom_y) break;
            const Nation* pa = state.find_nation(p.a);
            const Nation* pb = state.find_nation(p.b);
            if (!pa || !pb) continue;
            char line[128];
            std::snprintf(line, sizeof(line), "%s <-> %s: %s (%.0f)", pa->name.c_str(), pb->name.c_str(),
                          diplo_status_name(p.status), p.relation);
            font.draw_text(line, x, y, 9, Color4::from_hex(0x1E293B));
            y += 15;
        }
    } else {
        // Scenario metadata + global rules
        auto text_field = [&](const char* label, std::string& val, bool& focus_flag, size_t max_b) {
            font.draw_text(label, x, y, 10, Color4::from_hex(0x334155), true);
            y += 14;
            Rect r{x, y, w, 24};
            TextInputSpec tspec;
            tspec.max_bytes = max_b;
            if (ui.draw_text_input(font, r, val, focus_flag, mouse, clicked, lmb_held, tspec,
                                   Color4::from_hex(0x2563EB), 10, 7.0f)) {
                ui_state.clear_text_focus();
                focus_flag = true;
            }
            y += 29;
        };

        text_field(tr("Scenario Name:", "Название сценария:"), state.scenario_meta.name, ui_state.editing_scen_name, 48);
        text_field(tr("Author:", "Автор:"), state.scenario_meta.author, ui_state.editing_scen_author, 32);
        text_field(tr("Description:", "Краткое описание:"), state.scenario_meta.description, ui_state.editing_scen_desc, 96);
        y += 6;

        auto rule_slider = [&](const char* lbl, float& val, float mn, float mx, const Color4& ac) {
            char b[64];
            std::snprintf(b, sizeof(b), "%s: %.2fx", lbl, val);
            font.draw_text(b, x, y, 10, Color4::from_hex(0x334155), true);
            y += 16;
            ui.draw_slider({x, y, w, 18}, val, mn, mx, mouse, lmb_held, clicked, ac);
            y += 25;
        };

        rule_slider(tr("Economy Output", "Добыча экономики"), state.rules.economy_output_mult, 0.5f, 2.0f, Color4::from_hex(0x10B981));
        rule_slider(tr("Cost Multiplier", "Множитель цен"), state.rules.economy_cost_mult, 0.5f, 2.0f, Color4::from_hex(0xF59E0B));
        rule_slider(tr("Capture Speed", "Скорость захвата"), state.rules.capture_speed_mult, 0.4f, 2.5f, Color4::from_hex(0x0EA5E9));
        rule_slider(tr("AI Speed", "Скорость ИИ"), state.rules.ai_speed_mult, 0.4f, 2.0f, Color4::from_hex(0x2563EB));
        font.draw_text(tr("Note: Nuke silos and launch are configured in Session Settings.",
                          "Примечание: ракетные комплексы и запуск ЯО настраиваются в Настройках сессии."),
                       x, y + 6.0f, 9, Color4::from_hex(0x64748B));
    }
}

void EditorUiRenderer::draw_bottom_bar(const GameState& state, WorldEditor& editor,
                                       UiGlassRenderer& ui, FontRenderer& font,
                                       float view_w, float view_h, Vec2 mouse, bool clicked,
                                       TileId hovered_tile, const ScenarioValidation& val) {
    Rect bar{0.0f, view_h - 54.0f, view_w, 54.0f};
    blocked_rects_.push_back(bar);
    ui.draw_glass_panel(bar, 0.0f, {0.965f, 0.985f, 1.0f, 0.80f}, {1, 1, 1, 0.92f}, 0.0f);

    float x = bar.x + 10.0f;
    float y = bar.y + 11.0f;

    // Brush modes with monochrome icons
    const EditorIcon icons[3] = {EditorIcon::Brush, EditorIcon::Bucket, EditorIcon::Eyedropper};
    const char* tips[3] = {
        tr("Brush", "Кисть"),
        tr("Fill (connected region)", "Заливка (связная область)"),
        tr("Eyedropper (also Alt+LMB)", "Пипетка (также Alt+ЛКМ)")
    };
    for (int i = 0; i < 3; ++i) {
        auto bm = static_cast<EditorBrushMode>(i);
        Rect r{x, y, 32.0f, 32.0f};
        bool sel = (editor.brush_mode == bm);
        ui.draw_solid_rect(r, 8.0f, sel ? kIconMonoDark : Color4{0.96f, 0.98f, 1.0f, 0.72f},
                           sel ? kIconMonoDark : Color4{1, 1, 1, 0.90f});
        draw_editor_icon(ui, icons[i], {r.x + 6, r.y + 6, 20, 20}, sel ? kIconMonoLight : kIconMonoDark);
        if (r.contains(mouse)) {
            has_tooltip_ = true; tooltip_anchor_ = r;
            tooltip_title_ = tips[i]; tooltip_desc_ = "";
        }
        if (clicked && r.contains(mouse)) editor.brush_mode = bm;
        x += 36.0f;
    }

    x += 4.0f;
    const char* rlabels[4] = {"1", "R1", "R2", "R3"};
    for (int r = 0; r < 4; ++r) {
        if (ui.draw_button(font, {x, y, 30.0f, 32.0f}, rlabels[r], mouse, clicked,
                           editor.brush_mode == EditorBrushMode::Paint && editor.brush_radius == r,
                           true, kIconMonoDark, 9)) {
            editor.brush_mode = EditorBrushMode::Paint;
            editor.brush_radius = r;
        }
        x += 33.0f;
    }

    // Quick-palette usable from any editor tab (no need to switch tabs or use Eyedropper)
    x += 8.0f;
    ui.draw_solid_rect({x, y + 3.0f, 1.5f, 26.0f}, 0.5f, Color4{0.12f, 0.16f, 0.22f, 0.18f});
    x += 8.0f;

    auto quick_btn = [&](const char* lbl, float bw, bool active, const Color4& accent, const char* tip, auto on_click) {
        Rect qb{x, y, bw, 32.0f};
        if (ui.draw_button(font, qb, lbl, mouse, clicked, active, true, accent, 9)) {
            on_click();
        }
        if (qb.contains(mouse)) {
            has_tooltip_ = true; tooltip_anchor_ = qb;
            tooltip_title_ = tip; tooltip_desc_ = tr("Quick-palette brush (works from any tab)", "Быстрая палитра (из любой вкладки)");
        }
        x += bw + 4.0f;
    };

    quick_btn(tr("Water", "Вода"), 48.0f,
              editor.tab == EditorTab::Terrain && editor.terrain_tool == TerrainTool::Water,
              Color4::from_hex(0x0284C7), tr("Paint Water / Ocean", "Рисовать океан"), [&]() {
                  editor.tab = EditorTab::Terrain;
                  editor.terrain_tool = TerrainTool::Water;
                  if (editor.brush_mode == EditorBrushMode::Eyedropper) editor.brush_mode = EditorBrushMode::Paint;
              });
    quick_btn(tr("Plains", "Равнина"), 54.0f,
              editor.tab == EditorTab::Terrain && editor.terrain_tool == TerrainTool::Plains,
              Color4::from_hex(0x16A34A), tr("Paint Plains", "Рисовать равнины"), [&]() {
                  editor.tab = EditorTab::Terrain;
                  editor.terrain_tool = TerrainTool::Plains;
                  if (editor.brush_mode == EditorBrushMode::Eyedropper) editor.brush_mode = EditorBrushMode::Paint;
              });
    quick_btn(tr("Hills", "Горы"), 46.0f,
              editor.tab == EditorTab::Terrain && editor.terrain_tool == TerrainTool::Highlands,
              Color4::from_hex(0x78716C), tr("Paint Highlands / Mountains", "Рисовать горы"), [&]() {
                  editor.tab = EditorTab::Terrain;
                  editor.terrain_tool = TerrainTool::Highlands;
                  if (editor.brush_mode == EditorBrushMode::Eyedropper) editor.brush_mode = EditorBrushMode::Paint;
              });
    quick_btn(tr("Neutral", "Нейтр."), 52.0f,
              editor.tab == EditorTab::Nations && editor.border_tool == BorderTool::EraseNeutral,
              Color4::from_hex(0x64748B), tr("Erase Borders -> Neutral", "Стереть границы -> Нейтр."), [&]() {
                  editor.tab = EditorTab::Nations;
                  editor.border_tool = BorderTool::EraseNeutral;
                  if (editor.brush_mode == EditorBrushMode::Eyedropper) editor.brush_mode = EditorBrushMode::Paint;
              });

    const Nation* active_nat = state.find_nation(editor.selected_nation);
    Color4 n_col = active_nat ? active_nat->color : Color4::from_hex(0x2563EB);
    std::string n_lbl = active_nat ? active_nat->name : std::string(tr("Nation", "Страна"));
    const float nb_w = 128.0f;
    const float max_nlbl_w = nb_w - 28.0f;
    if (font.measure_text(n_lbl, 9, true).x > max_nlbl_w) {
        while (!n_lbl.empty() && font.measure_text(n_lbl + "...", 9, true).x > max_nlbl_w) {
            while (!n_lbl.empty() && (static_cast<unsigned char>(n_lbl.back()) & 0xC0) == 0x80) {
                n_lbl.pop_back();
            }
            if (!n_lbl.empty()) n_lbl.pop_back();
        }
        n_lbl += "...";
    }
    Rect nb{x, y, nb_w, 32.0f};
    if (ui.draw_button(font, nb, "   " + n_lbl, mouse, clicked,
                       editor.tab == EditorTab::Nations && editor.border_tool == BorderTool::PaintNation,
                       active_nat != nullptr, n_col, 9)) {
        editor.tab = EditorTab::Nations;
        editor.border_tool = BorderTool::PaintNation;
        if (editor.brush_mode == EditorBrushMode::Eyedropper) editor.brush_mode = EditorBrushMode::Paint;
    }
    ui.draw_circle({nb.x + 11.0f, nb.y + 16.0f}, 5.0f, n_col, {1, 1, 1, 0.9f});
    if (nb.contains(mouse)) {
        has_tooltip_ = true; tooltip_anchor_ = nb;
        tooltip_title_ = active_nat ? active_nat->name : tr("No nation selected", "Страна не выбрана");
        tooltip_desc_ = tr("Paint selected nation borders", "Рисовать границы выбранной страны");
    }
    x += nb_w + 6.0f;

    // Right: Soft validation indicator
    Rect vr{bar.x + bar.w - 154.0f, y + 2.0f, 144.0f, 28.0f};
    if (!val.has_warnings) {
        ui.draw_solid_rect(vr, 10.0f, Color4::from_hex(0xDCFCE7, 0.90f), Color4::from_hex(0x10B981, 0.6f));
        font.draw_text_centered(tr("Scenario Ready", "Сценарий готов"), vr.x + vr.w * 0.5f, vr.y + 14.0f, 10, Color4::from_hex(0x065F46), true);
    } else {
        char wb[48];
        std::snprintf(wb, sizeof(wb), tr("Warnings: %zu", "Предупр.: %zu"), val.warnings.size());
        ui.draw_solid_rect(vr, 10.0f, Color4::from_hex(0xFEF3C7, 0.92f), Color4::from_hex(0xF59E0B, 0.8f));
        font.draw_text_centered(wb, vr.x + vr.w * 0.5f, vr.y + 14.0f, 10, Color4::from_hex(0x92400E), true);
        if (vr.contains(mouse)) {
            has_tooltip_ = true; tooltip_anchor_ = vr;
            tooltip_title_ = tr("Draft Check", "Проверка сценария");
            tooltip_desc_ = val.warnings.front();
        }
    }

    // Center: Hovered hex info if space remains
    float info_l = x + 6.0f;
    float info_r = vr.x - 10.0f;
    if (info_r - info_l > 160.0f) {
        float mid_x = (info_l + info_r) * 0.5f;
        if (hovered_tile >= 0 && hovered_tile < static_cast<TileId>(state.tiles.size())) {
            const auto& t = state.tiles[hovered_tile];
            std::string ow = tr("Neutral", "Нейтральная");
            if (const auto* n = state.find_nation(t.owner)) ow = n->name;
            int bc = 0;
            for (const auto& s : t.slots) if (s.type != BuildingType::None) ++bc;
            char hb[160];
            std::snprintf(hb, sizeof(hb), "#%d | %s%s | %s | %s | %d/3",
                          t.id, biome_name(t.biome), t.is_coastal ? tr(" (coast)", " (берег)") : "",
                          deposit_richness_name(t.deposit), ow.c_str(), bc);
            font.draw_text_centered(hb, mid_x, bar.y + 27.0f, 10, Color4::from_hex(0x1E293B), true);
        } else {
            font.draw_text_centered(tr("MMB/WASD: camera | Wheel: 3D/2D", "СКМ/WASD: камера | Колёсико: 3D/2D"),
                                    mid_x, bar.y + 27.0f, 9, Color4::from_hex(0x64748B));
        }
    }
}

void EditorUiRenderer::draw_save_load_modal(const GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                                            UiGlassRenderer& ui, FontRenderer& font,
                                            float view_w, float view_h, Vec2 mouse, bool clicked,
                                            const ScenarioValidation& val, EditorUiAction& act) {
    (void)state; (void)editor;
    Rect mr{view_w * 0.5f - 310.0f, 72.0f, 620.0f, std::min(536.0f, view_h - 150.0f)};
    blocked_rects_.push_back(mr);
    ui.draw_glass_panel(mr, 20.0f, {0.97f, 0.99f, 1.0f, 0.90f}, {1, 1, 1, 0.96f}, 0.22f);

    float x = mr.x + 20.0f, y = mr.y + 16.0f, w = mr.w - 40.0f;
    font.draw_text(tr("Scenarios (.collexmap) & Import", "Сценарии (.collexmap) и импорт"), x, y, 16, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {mr.x + mr.w - 44, y - 2, 26, 26}, "X", mouse, clicked, false, true, Color4::from_hex(0x64748B), 12)) {
        ui_state.show_save_load = false;
        ui_state.clear_text_focus();
    }
    y += 32;

    if (val.has_warnings) {
        ui.draw_solid_rect({x, y, w, 24}, 8.0f, Color4::from_hex(0xFEF3C7, 0.92f), Color4::from_hex(0xF59E0B, 0.7f));
        font.draw_text(std::string(tr("Note (draft save allowed): ", "Внимание (сохранение разрешено): ")) + val.warnings.front(), x + 10, y + 5, 10, Color4::from_hex(0x92400E));
        y += 30;
    }

    // Editable scenarios directory
    font.draw_text(tr("Scenarios Directory:", "Папка сценариев:"), x, y, 10, Color4::from_hex(0x334155), true);
    y += 15;
    Rect dbox{x, y, w - 102, 25};
    TextInputSpec sd_spec;
    sd_spec.max_bytes = 200;
    if (ui.draw_text_input(font, dbox, ui_state.scen_dir_buf, ui_state.editing_scen_dir,
                           mouse, clicked, false, sd_spec, Color4::from_hex(0x2563EB), 10, 7.0f)) {
        ui_state.clear_text_focus();
        ui_state.editing_scen_dir = true;
    }
    if (ui.draw_button(font, {x + w - 94, y, 94, 25}, tr("Apply Dir", "Применить"), mouse, clicked, false, true, Color4::from_hex(0x2563EB), 10)) {
        act.apply_scenarios_dir = true;
        act.new_scenarios_dir = ui_state.scen_dir_buf;
        ui_state.editing_scen_dir = false;
    }
    y += 32;

    // Save current world as .collexmap
    font.draw_text(tr("Filename (.collexmap):", "Имя файла (.collexmap):"), x, y, 11, Color4::from_hex(0x334155), true);
    y += 17;
    Rect fbox{x, y, w - 166, 28};
    TextInputSpec sf_spec;
    sf_spec.max_bytes = 32;
    sf_spec.suffix = ".collexmap";
    if (ui.draw_text_input(font, fbox, ui_state.scen_file_text, ui_state.editing_scen_file,
                           mouse, clicked, false, sf_spec, Color4::from_hex(0x2563EB), 11, 8.0f)) {
        ui_state.clear_text_focus();
        ui_state.editing_scen_file = true;
    }
    if (ui.draw_button(font, {x + w - 156, y, 156, 28}, tr("Save Scenario", "Сохранить сценарий"), mouse, clicked, true, true, Color4::from_hex(0x10B981), 11)) {
        act.save_scenario = true;
        act.save_filename = ui_state.scen_file_text;
    }
    y += 38;

    float bw2 = (w - 8.0f) * 0.5f;
    if (ui.draw_button(font, {x, y, bw2, 26}, tr("Scenarios (.collexmap)", "Сценарии (.collexmap)"), mouse, clicked, !ui_state.load_import_saves_tab, true, Color4::from_hex(0x2563EB), 10)) {
        ui_state.load_import_saves_tab = false;
        act.refresh_files = true;
    }
    if (ui.draw_button(font, {x + bw2 + 8, y, bw2, 26}, tr("Import from Save (.collex)", "Импорт из партии (.collex)"), mouse, clicked, ui_state.load_import_saves_tab, true, Color4::from_hex(0x0EA5E9), 10)) {
        ui_state.load_import_saves_tab = true;
        act.refresh_files = true;
    }
    y += 34;

    if (!ui_state.load_import_saves_tab) {
        if (ui_state.scenario_files.empty()) {
            font.draw_text(tr("No .collexmap files found in scenarios directory.", "Сохранённых сценариев в папке пока нет."), x + 4, y + 8, 11, Color4::from_hex(0x64748B));
        } else {
            for (const auto& sc : ui_state.scenario_files) {
                if (y + 46 > mr.y + mr.h - 14) break;
                ui.draw_solid_rect({x, y, w, 42}, 10.0f, {1, 1, 1, 0.78f}, Color4::from_hex(0xCBD5E1, 0.7f));
                font.draw_text(sc.name + "  •  " + sc.author, x + 12, y + 6, 11, Color4::from_hex(0x0F172A), true);
                char m[128];
                std::snprintf(m, sizeof(m), tr("%d hexes | %d nations | %s", "%d гекс. • %d стран • %s"), sc.tile_count, sc.nation_count, sc.timestamp.c_str());
                font.draw_text(m, x + 12, y + 23, 9, Color4::from_hex(0x475569));
                if (ui.draw_button(font, {x + w - 96, y + 8, 86, 26}, tr("Open", "Открыть"), mouse, clicked, false, true, Color4::from_hex(0x2563EB), 10)) {
                    act.load_scenario = true;
                    act.load_path = sc.path;
                }
                y += 46;
            }
        }
    } else {
        if (ui_state.save_files.empty()) {
            font.draw_text(tr("No .collex files found in saves directory.", "Файлов .collex в папке пока нет."), x + 4, y + 8, 11, Color4::from_hex(0x64748B));
        } else {
            for (const auto& sv : ui_state.save_files) {
                if (y + 46 > mr.y + mr.h - 14) break;
                ui.draw_solid_rect({x, y, w, 42}, 10.0f, {1, 1, 1, 0.78f}, Color4::from_hex(0xCBD5E1, 0.7f));
                font.draw_text(sv.save_name + "  —  " + sv.nation_name, x + 12, y + 6, 11, Color4::from_hex(0x0F172A), true);
                char m[128];
                std::snprintf(m, sizeof(m), "n=%d • %s", sv.freq_n, sv.timestamp.c_str());
                font.draw_text(m, x + 12, y + 23, 9, Color4::from_hex(0x475569));
                if (ui.draw_button(font, {x + w - 106, y + 8, 96, 26}, tr("Import", "Импорт"), mouse, clicked, false, true, Color4::from_hex(0x0EA5E9), 10)) {
                    act.import_save = true;
                    act.import_path = sv.path;
                }
                y += 46;
            }
        }
    }
}

} // namespace ch
