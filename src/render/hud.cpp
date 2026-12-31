#include "render/hud.hpp"
#include "render/vector_icons.hpp"
#include "simulation/combat.hpp"
#include "simulation/pathfinding.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ch {

namespace {

const uint32_t kSwatchPalette[8] = {
    0x3B82F6, 0xEF4444, 0x10B981, 0xF59E0B,
    0x8B5CF6, 0xEC4899, 0x06B6D4, 0x84CC16
};

std::string fmt_rate(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), tr("%+.1f/s", "%+.1f/с"), v);
    return buf;
}

std::string fmt_int(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(std::round(v)));
    return buf;
}

std::string fmt_clock(float sec) {
    int s = std::max(0, static_cast<int>(sec));
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", s / 60, s % 60);
    return buf;
}

std::string format_region_badge(const SupplyZone& z, bool short_lbl) {
    char buf[48];
    uint16_t idx = std::max<uint16_t>(1, z.local_index);
    if (!z.is_isolated) {
        return short_lbl ? tr("Main", "Осн.") : tr("MAIN REGION", "ОСН. РЕГИОН");
    }
    if (short_lbl) {
        std::snprintf(buf, sizeof(buf), tr("R%u", "Р%u"), idx);
    } else if (idx == 1) {
        return tr("REGION 1", "РЕГИОН 1");
    } else {
        std::snprintf(buf, sizeof(buf), tr("REGION %u · ISOL.", "РЕГИОН %u · ИЗОЛ."), idx);
    }
    return buf;
}

int raw_processing_pct(float raw_rate, float fac_cap) {
    if (raw_rate <= 0.05f) return (fac_cap > 0.05f) ? 100 : 0;
    return static_cast<int>(std::round(clamp_val(fac_cap / raw_rate, 0.0f, 1.0f) * 100.0f));
}

Color4 raw_status_color(float raw_rate, float fac_cap) {
    if (raw_rate <= 0.05f) return Color4::from_hex(0x78716C);
    if (fac_cap + 0.05f < raw_rate * 0.65f) return Color4::from_hex(0x713F12);
    if (fac_cap + 0.05f < raw_rate) return Color4::from_hex(0xB45309);
    if (fac_cap > raw_rate * 1.25f) return Color4::from_hex(0xA16207);
    return Color4::from_hex(0x854D0E);
}

std::vector<std::string> wrap_text_lines(FontRenderer& font, const std::string& text,
                                         int size, bool bold, float max_w) {
    std::vector<std::string> lines;
    if (text.empty()) return lines;
    if (font.measure_text(text, size, bold).x <= max_w) {
        lines.push_back(text);
        return lines;
    }
    std::string cur;
    size_t pos = 0;
    while (pos < text.size()) {
        while (pos < text.size() && text[pos] == ' ') ++pos;
        if (pos >= text.size()) break;
        size_t end = text.find(' ', pos);
        if (end == std::string::npos) end = text.size();
        std::string word = text.substr(pos, end - pos);
        pos = end;
        std::string cand = cur.empty() ? word : (cur + " " + word);
        if (!cur.empty() && font.measure_text(cand, size, bold).x > max_w) {
            lines.push_back(cur);
            cur = word;
        } else {
            cur = std::move(cand);
        }
    }
    if (!cur.empty()) lines.push_back(std::move(cur));
    return lines;
}

std::pair<std::string, uint16_t> parse_ip_port(const std::string& text) {
    auto pos = text.rfind(':');
    if (pos == std::string::npos) return {text, net::kDefaultTcpPort};
    std::string ip = text.substr(0, pos);
    int p = std::atoi(text.substr(pos + 1).c_str());
    if (p <= 0 || p > 65535) p = net::kDefaultTcpPort;
    return {ip, static_cast<uint16_t>(p)};
}

std::string building_tex_key(const GameState& state, BuildingType bt) {
    switch (bt) {
        case BuildingType::Mine: return "mine";
        case BuildingType::Factory: return "factory";
        case BuildingType::Reactor: return "reactor";
        case BuildingType::MilitaryFactory: return "military_factory";
        case BuildingType::Barracks: return "barracks";
        case BuildingType::Wall: return "wall";
        case BuildingType::Airport: return "airport";
        case BuildingType::Seaport: return "seaport";
        case BuildingType::MissileSilo: return "missile_silo";
        case BuildingType::AntiAir: return "anti_air";
        case BuildingType::StorageDepot: return "storage_depot";
        case BuildingType::SeaMine: return "sea_mine";
        default: break;
    }
    if (is_custom_building(bt)) {
        int idx = custom_building_index(bt);
        if (idx >= 0 && idx < mods::kMaxCustomBuildings) {
            return state.custom_buildings[static_cast<size_t>(idx)].id;
        }
    }
    return {};
}

void draw_building_icon_ext(UiGlassRenderer& ui, const GameState& state, const HudState& hud,
                            BuildingType bt, const Rect& r, const Color4& color, float alpha = 1.0f) {
    if (hud.textures && hud.tex_pack && !hud.tex_pack->buildings.empty() && bt != BuildingType::None) {
        std::string key = building_tex_key(state, bt);
        if (!key.empty()) {
            auto it = hud.tex_pack->buildings.find(key);
            if (it != hud.tex_pack->buildings.end()) {
                if (const auto* tex = hud.textures->get(it->second); tex && tex->id != 0) {
                    ui.draw_textured_rect(r, tex->id, 4.0f, alpha);
                    return;
                }
            }
        }
    }
    draw_building_icon(ui, bt, r, color, alpha);
}

} // namespace

bool HudRenderer::render(const GameState& state, HudState& hud,
                         WorldGenConfig& world_cfg,
                         UiGlassRenderer& ui, FontRenderer& font,
                         float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                         const net::LanHost& lan_host, const net::LanClient& lan_client,
                         float zoom_val, HudAction& out_action) {
    blocked_rects_.clear();
    hud.mod_panel_log_rects.clear();
    hud.has_tooltip = false;
    lmb_held_ = lmb_held;

    if (hud.mode == AppMode::Lobby) {
        if (!hud.hud_vis || hud.hud_vis->lobby) {
            draw_lobby(state, hud, world_cfg, ui, font, view_w, view_h, mouse, clicked, lmb_held, lan_host, lan_client, out_action);
        }
        draw_mod_canvas(hud, ui, font, view_w, view_h);
        draw_mod_panels(state, hud, ui, font, view_w, view_h, mouse, clicked, lmb_held, out_action);
        if (hud.show_save_modal) {
            draw_save_load_modal(state, hud, ui, font, view_w, view_h, mouse, clicked, false,
                                 lan_host.is_running(), lan_host.allow_midgame_join(), out_action);
        }
        if (hud.show_session_settings) {
            draw_session_settings_modal(state, hud, ui, font, view_w, view_h, mouse, clicked, lmb_held,
                                        hud.lobby_tab != LobbyTab::JoinLan,
                                        lan_host.is_running(), lan_host.allow_midgame_join(), out_action);
        }
    } else {
        if (!hud.hud_vis || hud.hud_vis->top_bar) {
            draw_top_bar(state, hud, ui, font, view_w, mouse, clicked, out_action);
        }
        draw_disconnected_banner(state, hud, ui, font, view_w, mouse, clicked, lan_host, out_action);
        if (!hud.hud_vis || hud.hud_vis->proposals || hud.hud_vis->war_alerts) {
            draw_incoming_proposals(state, hud, ui, font, view_w, mouse, clicked, out_action);
        }
        if (!hud.hud_vis || hud.hud_vis->bottom_dock) {
            draw_bottom_dock(state, hud, ui, font, view_w, view_h, mouse, clicked, zoom_val, out_action);
        }

        if (hud.show_stats) {
            draw_stats_modal(state, hud, ui, font, view_w, view_h, mouse, clicked, out_action);
        }
        if (hud.show_diplomacy) {
            draw_diplomacy_modal(state, hud, ui, font, view_w, view_h, mouse, clicked, out_action);
        }
        if (hud.show_save_modal) {
            draw_save_load_modal(state, hud, ui, font, view_w, view_h, mouse, clicked, true,
                                 lan_host.is_running(), lan_host.allow_midgame_join(), out_action);
        }
        if (hud.show_comp_menu) {
            draw_comp_modal(state, hud, ui, font, view_w, view_h, mouse, clicked, out_action);
        }
        if (!state.extra_planets.empty() && (!hud.hud_vis || hud.hud_vis->planet_switcher)) {
            draw_planet_switcher(state, hud, ui, font, view_w, mouse, clicked, out_action);
        }
        if (hud.expanded_div_menu_tile != kInvalidTile) {
            draw_expanded_div_menu(state, hud, ui, font, view_w, view_h, mouse, clicked, out_action);
        }
        draw_mod_canvas(hud, ui, font, view_w, view_h);
        draw_mod_panels(state, hud, ui, font, view_w, view_h, mouse, clicked, lmb_held, out_action);

        // Targeting banner (or interactive Territory Selection toolbar)
        if (is_territory_targeting(hud.targeting)) {
            Rect tb{std::max(16.0f, view_w * 0.5f - 325.0f), 62.0f, std::min(650.0f, view_w - 32.0f), 66.0f};
            blocked_rects_.push_back(tb);
            Color4 accent = (hud.targeting == TargetingMode::SelectTerritoryOffer)
                          ? Color4::from_hex(0x059669)
                          : (hud.targeting == TargetingMode::SelectTerritoryRequest
                                 ? Color4::from_hex(0x0284C7)
                                 : Color4::from_hex(0xDC2626));
            ui.draw_glass_panel(tb, 14.0f, {0.97f, 0.99f, 1.0f, 0.92f}, accent.with_alpha(0.72f), 0.18f);

            const Nation* tn = state.find_nation(hud.territory_target_nation);
            const char* mode_lbl = (hud.targeting == TargetingMode::SelectTerritoryOffer)
                                 ? tr("Offer Territory", "Передача территорий")
                                 : (hud.targeting == TargetingMode::SelectTerritoryRequest
                                        ? tr("Request Territory", "Запрос территорий")
                                        : tr("Territory Ultimatum", "Террит. ультиматум"));
            std::string title = std::string(mode_lbl) + "  ->  " + (tn ? tn->name : std::string("?")) +
                                "  (" + std::to_string(hud.territory_selected_tiles.size()) + tr(" hexes)", " гекс.)");
            if (tn) ui.draw_circle({tb.x + 16.0f, tb.y + 18.0f}, 6.0f, tn->color, {1, 1, 1, 0.9f});
            font.draw_text(title, tb.x + 28.0f, tb.y + 9.0f, 12, Color4::from_hex(0x0F172A), true);
            font.draw_text(tr("LMB click/drag: select area  |  RMB click/drag: deselect  |  ESC: cancel",
                              "ЛКМ клик/рамка: выбрать  |  ПКМ клик/рамка: снять  |  ESC: отмена"),
                           tb.x + 14.0f, tb.y + 42.0f, 9, Color4::from_hex(0x475569));

            float bx = tb.x + tb.w - 10.0f;
            if (ui.draw_button(font, {bx - 68.0f, tb.y + 8.0f, 68.0f, 26.0f}, tr("Cancel", "Отмена"),
                               mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) {
                out_action.cancel_targeting = true;
            }
            bx -= 74.0f;
            char send_lbl[40];
            std::snprintf(send_lbl, sizeof(send_lbl), tr("Send (%zu)", "Отпр. (%zu)"), hud.territory_selected_tiles.size());
            bool can_send = !hud.territory_selected_tiles.empty();
            if (ui.draw_button(font, {bx - 88.0f, tb.y + 8.0f, 88.0f, 26.0f}, send_lbl,
                               mouse, clicked, can_send, can_send, accent, 10)) {
                out_action.confirm_territory_proposal = true;
            }
            bx -= 94.0f;
            if (ui.draw_button(font, {bx - 56.0f, tb.y + 8.0f, 56.0f, 26.0f}, tr("Clear", "Сброс"),
                               mouse, clicked, false, can_send, Color4::from_hex(0x475569), 9)) {
                out_action.clear_territory_selection = true;
            }
            bx -= 62.0f;
            if (ui.draw_button(font, {bx - 82.0f, tb.y + 8.0f, 82.0f, 26.0f},
                               hud.territory_remove_mode ? tr("Mode: -", "Режим: -") : tr("Mode: +", "Режим: +"),
                               mouse, clicked, hud.territory_remove_mode, true,
                               hud.territory_remove_mode ? Color4::from_hex(0xEF4444) : Color4::from_hex(0x059669), 9)) {
                hud.territory_remove_mode = !hud.territory_remove_mode;
            }
        } else if (hud.targeting != TargetingMode::None) {
            Rect banner{view_w * 0.5f - 230, 68, 460, 38};
            blocked_rects_.push_back(banner);
            ui.draw_glass_panel(banner, 14.0f, {1.0f, 0.94f, 0.88f, 0.86f}, {0.98f, 0.55f, 0.25f, 0.9f}, 0.14f);
            const char* msg = tr("Select target hex (LMB apply, RMB/Esc cancel)",
                                 "Выберите целевой гекс (ЛКМ - применить, ПКМ/Esc - отмена)");
            if (hud.targeting == TargetingMode::LaunchNuke)
                msg = tr("NUCLEAR STRIKE: LMB target | RMB/Esc cancel", "ЯДЕРНЫЙ УДАР: ЛКМ по цели | ПКМ/Esc отмена");
            else if (hud.targeting == TargetingMode::AirStrike)
                msg = tr("AIR STRIKE: LMB target | RMB/Esc cancel", "АВИАУДАР: ЛКМ по цели | ПКМ/Esc отмена");
            else if (hud.targeting == TargetingMode::AirTransport)
                msg = tr("AIRLIFT: LMB land hex | RMB/Esc cancel", "АВИАДЕСАНТ: ЛКМ по суше | ПКМ/Esc отмена");
            else if (hud.targeting == TargetingMode::AirSupplyDrop)
                msg = tr("AIRDROP: LMB land (35M/40E) or Airport (95M/110E)", "АВИАСБРОС: ЛКМ суша (35М/40Э) или АП (95М/110Э)");
            else if (hud.targeting == TargetingMode::NavalSupplyDrop)
                msg = tr("NAVAL DROP (55M/60E): LMB friendly coast", "МОРСКОЙ СБРОС (55М/60Э): ЛКМ по берегу");
            else if (hud.targeting == TargetingMode::NavalTransport)
                msg = tr("AMPHIBIOUS LANDING: LMB coastal hex", "МОРСКОЙ ДЕСАНТ: ЛКМ по побережью");
            else if (hud.targeting == TargetingMode::NavalMove)
                msg = tr("FLEET: RMB water/coast | Esc cancel", "ФЛОТ: ПКМ по воде/побережью | Esc отмена");
            font.draw_text_centered(msg, banner.x + banner.w * 0.5f, banner.y + 19, 11, Color4::from_hex(0x9A3412), true);
        } else if (hud.recruit_mode != RecruitMode::None && !hud.is_spectator) {
            bool is_heavy = (hud.recruit_mode == RecruitMode::Heavy);
            Color4 accent = is_heavy ? Color4::from_hex(0xD97706) : Color4::from_hex(0x0284C7);
            int ready_hexes = 0;
            int field_hexes = 0;
            for (const auto& t : state.tiles) {
                if (t.biome == Biome::Water || t.owner != hud.player_nation) continue;
                if (count_recruit_buildings_in_range(state, t.id, hud.player_nation, is_heavy) > 0) {
                    ++field_hexes;
                    if (check_recruit_on_tile(state, t.id, hud.player_nation, is_heavy) == RecruitBlockReason::Ok) {
                        ++ready_hexes;
                    }
                }
            }
            int act_cnt = 0, cap_cnt = 0, que_cnt = 0;
            count_recruit_slots_status(state, hud.player_nation, is_heavy, act_cnt, cap_cnt, que_cnt);
            Rect tb{std::max(16.0f, view_w * 0.5f - 330.0f), 62.0f, std::min(660.0f, view_w - 32.0f), 62.0f};
            blocked_rects_.push_back(tb);
            ui.draw_glass_panel(tb, 14.0f, {0.97f, 0.99f, 1.0f, 0.92f}, accent.with_alpha(0.75f), 0.16f);
            float lbtn_w = 108.0f;
            char lbl_l[48], lbl_h[48];
            std::snprintf(lbl_l, sizeof(lbl_l), tr("Light (%.0fM)", "Лёгкие (%.0fМ)"), state.effective_metal_cost(kLightDivMetalCost));
            std::snprintf(lbl_h, sizeof(lbl_h), tr("Heavy (%.0fM)", "Тяжёлые (%.0fМ)"), state.effective_metal_cost(kHeavyDivMetalCost));
            if (ui.draw_button(font, {tb.x + 12.0f, tb.y + 8.0f, lbtn_w, 24.0f}, lbl_l, mouse, clicked,
                               !is_heavy, true, Color4::from_hex(0x0284C7), 10)) {
                out_action.set_recruit_mode = 2;
            }
            if (ui.draw_button(font, {tb.x + 126.0f, tb.y + 8.0f, lbtn_w, 24.0f}, lbl_h, mouse, clicked,
                               is_heavy, true, Color4::from_hex(0xD97706), 10)) {
                out_action.set_recruit_mode = 3;
            }
            char cbuf[96];
            std::snprintf(cbuf, sizeof(cbuf), tr("Ready: %d/%d  |  Active: %d/%d  |  Queue: %d",
                                                 "Доступно: %d/%d  •  Обуч.: %d/%d  •  Оч.: %d"),
                          ready_hexes, field_hexes, act_cnt, cap_cnt, que_cnt);
            font.draw_text(cbuf, tb.x + 246.0f, tb.y + 13.0f, 10, Color4::from_hex(0x0F172A), true);
            if (ui.draw_button(font, {tb.x + tb.w - 86.0f, tb.y + 8.0f, 74.0f, 24.0f}, tr("Exit [R]", "Выход [R]"),
                               mouse, clicked, false, true, Color4::from_hex(0x64748B), 9)) {
                out_action.set_recruit_mode = 1;
            }
            font.draw_text(tr("LMB glowing hex: recruit (-16 manpower). Parallel limit = Barracks/Mil.Fac count; extra wait in FIFO queue.",
                              "ЛКМ по светлому гексу: нанять (-16 сил). Параллельность = числу КЗ/ВЗ; остальные ждут в очереди."),
                           tb.x + 12.0f, tb.y + 39.0f, 9, Color4::from_hex(0x475569));

            if (!hits_ui(mouse) && hud.hovered_tile_last >= 0 &&
                hud.hovered_tile_last < static_cast<TileId>(state.tiles.size())) {
                const auto& ht = state.tiles[static_cast<size_t>(hud.hovered_tile_last)];
                if (ht.biome != Biome::Water && ht.owner == hud.player_nation) {
                    int bcnt = 0;
                    RecruitBlockReason br = check_recruit_on_tile(state, ht.id, hud.player_nation, is_heavy, &bcnt);
                    int tile_act = 0, tile_que = 0;
                    for (const auto& o : state.recruit_orders) {
                        if (o.owner == hud.player_nation && o.tile == ht.id && o.is_heavy == is_heavy) {
                            if (o.active) ++tile_act;
                            else ++tile_que;
                        }
                    }
                    hud.has_tooltip = true;
                    hud.tooltip_anchor = {mouse.x - 6.0f, mouse.y - 6.0f, 12.0f, 12.0f};
                    char tt[64];
                    std::snprintf(tt, sizeof(tt), tr("Hex #%d — Recruit %s", "Гекс #%d — Набор (%s)"),
                                  ht.id, is_heavy ? tr("Heavy", "Тяж.") : tr("Light", "Лёгк."));
                    hud.tooltip_title = tt;
                    char tc[112];
                    float spd = recruit_speed_mult(bcnt);
                    std::snprintf(tc, sizeof(tc), tr("Pool: %.0f/%.0f | Buildings: %d (%d slots, x%.2f)",
                                                     "Пул сил: %.0f/%.0f • Зданий: %d (%d слот., x%.2f)"),
                                  std::floor(ht.recruit_pool), kTileRecruitPoolMax, bcnt, bcnt, spd);
                    hud.tooltip_cost = tc;
                    float cost = state.effective_metal_cost(is_heavy ? kHeavyDivMetalCost : kLightDivMetalCost);
                    char td[128];
                    if (tile_act > 0 || tile_que > 0) {
                        std::snprintf(td, sizeof(td), tr("Cost: %.0fM + 16 manpower | Active: %d, Queued: %d",
                                                         "Цена: %.0fМ + 16 сил • Идёт: %d, В очереди: %d"),
                                      cost, tile_act, tile_que);
                    } else {
                        std::snprintf(td, sizeof(td), tr("Cost: %.0fM + 16 manpower (shared light/heavy pool)",
                                                         "Цена: %.0fМ + 16 сил (общий пул лёгк./тяж.)"), cost);
                    }
                    hud.tooltip_desc = td;
                    switch (br) {
                        case RecruitBlockReason::Ok: hud.tooltip_reason.clear(); break;
                        case RecruitBlockReason::NoBuildingInRange:
                            hud.tooltip_reason = is_heavy ? tr("No Mil. Factory within radius 2", "Нет Воен. завода в радиусе 2")
                                                          : tr("No Barracks within radius 2", "Нет Казармы в радиусе 2");
                            break;
                        case RecruitBlockReason::LowManpower:
                            hud.tooltip_reason = tr("Hex manpower depleted (<16) — regenerating", "Пул сил исчерпан (<16) — восполняется");
                            break;
                        case RecruitBlockReason::Stabilizing:
                            hud.tooltip_reason = tr("Hex is stabilizing", "Гекс на КД стабилизации");
                            break;
                        case RecruitBlockReason::LowMetal:
                            hud.tooltip_reason = tr("Not enough Metal in this region", "Недостаточно Металла в регионе");
                            break;
                        case RecruitBlockReason::QueueFull:
                            hud.tooltip_reason = tr("Hex recruitment queue is full", "Очередь набора переполнена");
                            break;
                        case RecruitBlockReason::Disabled:
                            hud.tooltip_reason = tr("Disabled by session rules", "Отключено настройками сессии");
                            break;
                        default:
                            hud.tooltip_reason = tr("Cannot recruit here", "Недоступно");
                            break;
                    }
                }
            }
        }

        if (state.game_over) {
            Rect go{view_w * 0.5f - 180, view_h * 0.5f - 70, 360, 140};
            blocked_rects_.push_back(go);
            ui.draw_glass_panel(go, 20.0f, {0.98f, 0.99f, 1.0f, 0.88f}, {1, 1, 1, 0.95f}, 0.22f);
            std::string wname = tr("Victory", "Победа");
            if (const auto* wn = state.find_nation(state.winner_id))
                wname = std::string(tr("Winner: ", "Победитель: ")) + wn->name;
            font.draw_text_centered(tr("GAME OVER", "ИГРА ОКОНЧЕНА"), go.x + 180, go.y + 38, 20, Color4::from_hex(0x0F172A), true);
            font.draw_text_centered(wname, go.x + 180, go.y + 70, 15, Color4::from_hex(0x1E293B), false);
            if (ui.draw_button(font, {go.x + 90, go.y + 92, 180, 32}, tr("Main Menu", "В меню"), mouse, clicked, true)) {
                out_action.return_to_lobby = true;
            }
        }
    }

    // Toast notification
    if (hud.toast_timer > 0.0f && !hud.status_toast.empty()) {
        Vec2 sz = font.measure_text(hud.status_toast, 12, true);
        float ty = (hud.mode == AppMode::Lobby) ? (view_h - 86.0f) : (view_h - 188.0f);
        Rect tr{view_w * 0.5f - sz.x * 0.5f - 18, ty, sz.x + 36, 28};
        ui.draw_glass_panel(tr, 14.0f, {0.97f, 0.99f, 1.0f, 0.85f}, {1, 1, 1, 0.92f}, 0.10f);
        font.draw_text_centered(hud.status_toast, tr.x + tr.w * 0.5f, tr.y + 14, 12, Color4::from_hex(0x0F172A), true);
    }

    if (hud.has_tooltip) {
        draw_tooltip(hud, ui, font, view_w, view_h);
    }

    for (const auto& r : blocked_rects_) {
        if (r.contains(mouse)) return true;
    }
    return false;
}

void HudRenderer::draw_lobby(const GameState& state, HudState& hud, WorldGenConfig& world_cfg,
                             UiGlassRenderer& ui, FontRenderer& font,
                             float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                             const net::LanHost& lan_host, const net::LanClient& lan_client,
                             HudAction& act) {
    if (hud.textures && hud.tex_pack && !hud.tex_pack->menu_bg.empty()) {
        if (const auto* bg_tex = hud.textures->get(hud.tex_pack->menu_bg); bg_tex && bg_tex->id != 0) {
            ui.draw_textured_rect({0.0f, 0.0f, view_w, view_h}, bg_tex->id, 0.0f, 0.72f);
        }
    }

    // ---- LEFT PANEL: Session, Nations, Customization (flush to window edge) ----
    Color4 panel_bg = hud.has_ui_panel_tint
                    ? Color4{hud.ui_panel_tint.r, hud.ui_panel_tint.g, hud.ui_panel_tint.b, clamp_val(hud.hud_opacity * 0.85f, 0.5f, 0.96f)}
                    : Color4{0.96f, 0.985f, 1.0f, clamp_val(hud.hud_opacity * 0.82f, 0.5f, 0.95f)};
    Color4 ui_acc = hud.has_ui_accent ? hud.ui_accent : Color4::from_hex(0x2563EB);
    Color4 title_col = (hud.theme && hud.theme->has_text_primary) ? hud.theme->text_primary : Color4::from_hex(0x0F172A);
    Rect panel{0.0f, 0.0f, 360.0f, view_h};
    blocked_rects_.push_back(panel);
    ui.draw_glass_panel(panel, 0.0f, panel_bg, {1.0f, 1.0f, 1.0f, 0.92f}, 0.0f);

    float x = panel.x + 18.0f;
    float w = panel.w - 36.0f;
    float y = panel.y + 14.0f;

    float title_x = x;
    if (hud.textures && hud.tex_pack && !hud.tex_pack->menu_logo.empty()) {
        if (const auto* logo_tex = hud.textures->get(hud.tex_pack->menu_logo); logo_tex && logo_tex->id != 0) {
            ui.draw_textured_rect({x, y - 1.0f, 26.0f, 26.0f}, logo_tex->id, 6.0f, 1.0f);
            title_x = x + 32.0f;
        }
    }
    const std::string& menu_title = (hud.theme && !hud.theme->menu_title.empty()) ? hud.theme->menu_title : std::string("CollapseHex");
    font.draw_text(menu_title, title_x, y, 22, title_col, true);
    if (ui.draw_button(font, {x + w - 92, y + 2, 92, 22}, tr("Settings", "Настройки"),
                       mouse, clicked, false, true, Color4::from_hex(0x475569), 10)) {
        act.open_settings = true;
    }
    y += 28;
    if (!hud.mod_menu_banner.empty()) {
        ui.draw_solid_rect({x, y, w, 19}, 6.0f, ui_acc.with_alpha(0.14f), ui_acc.with_alpha(0.45f));
        font.draw_text(hud.mod_menu_banner.substr(0, 52), x + 8, y + 3, 9, ui_acc.darken(0.75f), true);
        y += 23;
    } else {
        const std::string menu_sub = (hud.theme && !hud.theme->menu_subtitle.empty())
                                   ? hud.theme->menu_subtitle
                                   : std::string(tr("Geodesic Planetary RTS", "Планетарная RTS"));
        font.draw_text(menu_sub, x, y, 10, Color4::from_hex(0x475569));
        y += 17;
    }

    // 2x2 Mode tabs (including dedicated World & Scenario Editor button)
    float tw = (w - 6.0f) * 0.5f;
    if (ui.draw_button(font, {x, y, tw, 25}, tr("Singleplayer", "Одиночная"), mouse, clicked, hud.lobby_tab == LobbyTab::Singleplayer, true, ui_acc, 10)) {
        act.switch_lobby_tab = true;
        act.new_lobby_tab = LobbyTab::Singleplayer;
    }
    if (ui.draw_button(font, {x + tw + 6, y, tw, 25}, tr("Host LAN", "Хост LAN"), mouse, clicked, hud.lobby_tab == LobbyTab::HostLan, true, ui_acc, 10)) {
        act.switch_lobby_tab = true;
        act.new_lobby_tab = LobbyTab::HostLan;
    }
    y += 29;
    if (ui.draw_button(font, {x, y, tw, 25}, tr("Join LAN", "Вход LAN"), mouse, clicked, hud.lobby_tab == LobbyTab::JoinLan, true, ui_acc, 10)) {
        act.switch_lobby_tab = true;
        act.new_lobby_tab = LobbyTab::JoinLan;
    }
    Rect ed_btn{x + tw + 6, y, tw, 25};
    if (ui.draw_button(font, ed_btn, tr("   World Editor", "   Редактор миров"), mouse, clicked, false, true, Color4::from_hex(0x1E242B), 10)) {
        act.open_editor = true;
    }
    draw_editor_icon(ui, EditorIcon::Brush, {ed_btn.x + 10, ed_btn.y + 5.5f, 14, 14}, kIconMonoDark);
    y += 31;

    if (hud.lobby_tab != LobbyTab::JoinLan) {
        font.draw_text(tr("AI Difficulty", "Сложность ИИ"), x, y, 10, Color4::from_hex(0x334155), true);
        y += 14;
        float dw = (w - 12.0f) / 4.0f;
        for (int i = 0; i < 4; ++i) {
            const auto& dd = kDifficultyDefs[i];
            Rect dr{x + i * (dw + 4.0f), y, dw, 23};
            Color4 dc = (i == 0) ? Color4::from_hex(0x10B981)
                      : (i == 1 ? Color4::from_hex(0x0EA5E9)
                      : (i == 2 ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0xEF4444)));
            if (ui.draw_button(font, dr, difficulty_name(dd.id), mouse, clicked, state.difficulty == dd.id, true, dc, 9)) {
                act.change_difficulty = true;
                act.new_difficulty = dd.id;
            }
            if (dr.contains(mouse)) {
                hud.has_tooltip = true;
                hud.tooltip_anchor = dr;
                hud.tooltip_title = std::string(tr("Difficulty: ", "Сложность: ")) + difficulty_name(dd.id);
                hud.tooltip_desc = difficulty_hint(dd.id);
            }
        }
        y += 26;
        font.draw_text(difficulty_hint(state.difficulty), x, y, 9, Color4::from_hex(0x64748B));
        y += 15;

        if (ui.draw_button(font, {x, y, tw, 24}, tr("Load .collex", "Загрузить .collex"), mouse, clicked, false, true, Color4::from_hex(0x475569), 10)) {
            act.toggle_save_modal = true;
            act.refresh_saves = true;
        }
        bool custom_rules = !state.rules.is_default();
        if (ui.draw_button(font, {x + tw + 6, y, tw, 24},
                           custom_rules ? tr("Session Rules *", "Настройки *") : tr("Session Rules", "Настройки сессии"),
                           mouse, clicked, hud.show_session_settings || custom_rules, true,
                           custom_rules ? ui_acc : Color4::from_hex(0x1E242B), 10)) {
            act.toggle_session_settings = true;
        }
        y += 28;
        if (hud.lobby_tab == LobbyTab::Singleplayer) {
            if (ui.draw_button(font, {x, y, w, 23},
                               hud.is_spectator ? tr("Spectator Mode: ON", "Режим наблюдателя: ВКЛ") : tr("Enter as Spectator", "Войти как наблюдатель"),
                               mouse, clicked, hud.is_spectator, true, Color4::from_hex(0xF59E0B), 10)) {
                act.toggle_spectator = true;
            }
            y += 26;
        } else {
            // HostLan room name + Create / Close Room + Custom TCP Port & Password
            Rect rn_box{x, y, w - 108, 24};
            TextInputSpec rn_spec;
            rn_spec.max_bytes = 40;
            rn_spec.placeholder = tr("Room name", "Имя комнаты");
            if (ui.draw_text_input(font, rn_box, hud.room_name_text, hud.editing_room_name,
                                   mouse, clicked, lmb_held_, rn_spec, ui_acc, 10, 7.0f)) {
                hud.editing_room_name = true;
                hud.editing_name = false; hud.editing_ip = false; hud.editing_seed = false;
                hud.editing_save_name = false; hud.editing_host_port = false; hud.editing_host_password = false;
                hud.editing_join_password = false; hud.editing_saves_dir = false;
            } else if (clicked) {
                hud.editing_room_name = false;
            }
            if (lan_host.is_running()) {
                if (ui.draw_button(font, {x + w - 102, y, 102, 24}, tr("Close Room", "Закрыть комн."),
                                   mouse, clicked, false, true, Color4::from_hex(0xDC2626), 9)) {
                    act.close_room = true;
                }
            } else {
                if (ui.draw_button(font, {x + w - 102, y, 102, 24}, tr("Create Room", "Создать комн."),
                                   mouse, clicked, true, true, Color4::from_hex(0x059669), 9)) {
                    act.create_room = true;
                    int hp = std::atoi(hud.host_port_text.c_str());
                    act.host_lan_port = (hp >= 1024 && hp <= 65535) ? static_cast<uint16_t>(hp) : net::kDefaultTcpPort;
                    act.host_lan_password = hud.host_password_text;
                }
            }
            y += 27;

            // Custom Port & Optional Password row
            Rect port_box{x, y, 82.0f, 23.0f};
            Rect pw_box{x + 88.0f, y, w - 88.0f, 23.0f};
            TextInputSpec port_spec;
            port_spec.max_bytes = 5;
            port_spec.digits_only = true;
            port_spec.prefix = ":";
            port_spec.placeholder = "27450";
            TextInputSpec pw_spec;
            pw_spec.max_bytes = 32;
            pw_spec.password = true;
            pw_spec.placeholder = tr("Password (optional)", "Пароль (необяз.)");
            bool hp_hit = ui.draw_text_input(font, port_box, hud.host_port_text, hud.editing_host_port,
                                             mouse, clicked, lmb_held_, port_spec, ui_acc, 10, 6.0f);
            bool hpw_hit = ui.draw_text_input(font, pw_box, hud.host_password_text, hud.editing_host_password,
                                              mouse, clicked, lmb_held_, pw_spec, ui_acc, 9, 6.0f);
            if (hp_hit) {
                hud.editing_host_port = true;
                hud.editing_host_password = false; hud.editing_room_name = false; hud.editing_name = false;
            } else if (hpw_hit) {
                hud.editing_host_password = true;
                hud.editing_host_port = false; hud.editing_room_name = false; hud.editing_name = false;
            } else if (clicked) {
                hud.editing_host_port = false;
                hud.editing_host_password = false;
            }
            y += 27;

            if (!lan_host.is_running() && !lan_host.last_error().empty()) {
                Rect er{x, y, w, 24};
                ui.draw_solid_rect(er, 7.0f, Color4::from_hex(0xFEE2E2, 0.96f), Color4::from_hex(0xDC2626, 0.85f));
                font.draw_text(lan_host.last_error(), er.x + 8, er.y + 5, 9, Color4::from_hex(0x991B1B), true);
                y += 27;
            }
        }
    } else {
        font.draw_text(tr("Host Address (IP:port)", "Адрес хоста (IP:порт)"), x, y, 10, Color4::from_hex(0x334155), true);
        y += 15;
        Rect ip_box{x, y, w - 82, 26};
        TextInputSpec ip_spec;
        ip_spec.max_bytes = 64;
        ip_spec.placeholder = "127.0.0.1:27450";
        if (ui.draw_text_input(font, ip_box, hud.join_ip_text, hud.editing_ip,
                               mouse, clicked, lmb_held_, ip_spec, ui_acc, 10, 8.0f)) {
            hud.editing_ip = true;
            hud.editing_name = false; hud.editing_seed = false; hud.editing_room_name = false;
            hud.editing_host_port = false; hud.editing_host_password = false;
            hud.editing_join_password = false; hud.editing_save_name = false; hud.editing_saves_dir = false;
        } else if (clicked) {
            hud.editing_ip = false;
        }
        const bool cli_active = lan_client.is_connected() || lan_client.is_connecting();
        const char* join_lbl = lan_client.is_connected() ? tr("Leave", "Выйти")
                             : (lan_client.is_connecting() ? tr("Cancel", "Отмена") : tr("Join", "Войти"));
        Color4 join_col = lan_client.is_connecting() ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0x10B981);
        if (ui.draw_button(font, {x + w - 76, y, 76, 26}, join_lbl,
                           mouse, clicked, !cli_active, true, join_col, 10)) {
            if (cli_active) act.disconnect_lan = true;
            else {
                auto [ip, port] = parse_ip_port(hud.join_ip_text);
                act.join_lan = true; act.join_ip = ip; act.join_port = port;
                act.join_password = hud.join_password_text;
            }
        }
        y += 29;
        // Join password input
        Rect jpw_box{x, y, w, 23};
        TextInputSpec jpw_spec;
        jpw_spec.max_bytes = 32;
        jpw_spec.password = true;
        jpw_spec.placeholder = tr("Room password (if locked)", "Пароль комнаты (если закрыта)");
        if (ui.draw_text_input(font, jpw_box, hud.join_password_text, hud.editing_join_password,
                               mouse, clicked, lmb_held_, jpw_spec, ui_acc, 9, 6.0f)) {
            hud.editing_join_password = true;
            hud.editing_ip = false; hud.editing_name = false; hud.editing_room_name = false;
            hud.editing_host_port = false; hud.editing_host_password = false;
        } else if (clicked) {
            hud.editing_join_password = false;
        }
        y += 26;

        // Connection status badge
        std::string st_txt = tr("Status: disconnected", "Статус: не подключён");
        Color4 st_bg = Color4::from_hex(0xF1F5F9, 0.90f);
        Color4 st_fg = Color4::from_hex(0x475569);
        if (lan_client.conn_status() == net::ConnStatus::Connected) {
            st_txt = tr("Status: connected to room", "Статус: подключён к комнате");
            if (lan_client.rtt_ms() >= 0) st_txt += " (" + std::to_string(lan_client.rtt_ms()) + " ms)";
            st_bg = Color4::from_hex(0xECFDF5, 0.95f);
            st_fg = Color4::from_hex(0x065F46);
        } else if (lan_client.conn_status() == net::ConnStatus::Connecting) {
            char cb[64];
            std::snprintf(cb, sizeof(cb), tr("Connecting (%.1fs / 8s)...", "Подключение (%.1fс / 8с)..."), lan_client.connect_elapsed());
            st_txt = cb;
            st_bg = Color4::from_hex(0xFEF3C7, 0.95f);
            st_fg = Color4::from_hex(0x92400E);
        } else if (lan_client.conn_status() == net::ConnStatus::Error || !lan_client.last_error().empty()) {
            st_txt = tr("Status: connection error", "Статус: ошибка соединения");
            st_bg = Color4::from_hex(0xFEE2E2, 0.95f);
            st_fg = Color4::from_hex(0x991B1B);
        }
        ui.draw_solid_rect({x, y, w, 20}, 6.0f, st_bg, st_fg.with_alpha(0.35f));
        font.draw_text(st_txt, x + 8, y + 3, 9, st_fg, true);
        y += 23;

        if (!lan_client.last_error().empty()) {
            Rect err_box{x, y, w, 32};
            ui.draw_solid_rect(err_box, 8.0f, Color4::from_hex(0xFEE2E2, 0.96f), Color4::from_hex(0xDC2626, 0.90f));
            font.draw_text(tr("Error:", "Ошибка:"), err_box.x + 8, err_box.y + 3, 9, Color4::from_hex(0x991B1B), true);
            font.draw_text(lan_client.last_error(), err_box.x + 8, err_box.y + 15, 9, Color4::from_hex(0x7F1D1D));
            y += 35;
        }

        font.draw_text(tr("Discovered Games (UDP 27451):", "Найденные игры (UDP 27451):"), x, y, 9, Color4::from_hex(0x475569), true);
        y += 13;
        if (lan_client.discovered_hosts().empty()) {
            font.draw_text(tr("Scanning LAN...", "Поиск серверов..."), x, y, 9, Color4::from_hex(0x64748B));
            y += 15;
        } else {
            for (size_t i = 0; i < std::min<size_t>(2, lan_client.discovered_hosts().size()); ++i) {
                const auto& h = lan_client.discovered_hosts()[i];
                const char* gtag = h.game_started ? (h.allow_midgame_join ? tr(" [Live]", " [В игре]") : tr(" [Closed]", " [Закрыто]")) : tr(" [Lobby]", " [Лобби]");
                const char* ltag = h.password_protected ? tr(" [Locked]", " [Пароль]") : "";
                char buf[140];
                std::snprintf(buf, sizeof(buf), "%s (%s:%d) %d/%d%s%s",
                              h.host_name.c_str(), h.ip.c_str(), h.port, h.player_count, h.max_players, gtag, ltag);
                if (ui.draw_button(font, {x, y, w, 21}, buf, mouse, clicked, false, true, Color4::from_hex(0x0EA5E9), 9)) {
                    char ipb[64];
                    std::snprintf(ipb, sizeof(ipb), "%s:%d", h.ip.c_str(), h.port);
                    hud.join_ip_text = ipb;
                    act.join_lan = true; act.join_ip = h.ip; act.join_port = h.port;
                    act.join_password = hud.join_password_text;
                }
                y += 24;
            }
        }
    }

    // Scrollable Nation selection list (supports up to 36 nations!)
    float list_bottom = panel.y + panel.h - 156.0f;
    float row_h = 26.0f;
    int vis_rows = std::max(3, static_cast<int>((list_bottom - y - 22.0f) / row_h));
    int max_scroll = std::max(0, static_cast<int>(state.nations.size()) - vis_rows);
    hud.nation_list_scroll = clamp_val(hud.nation_list_scroll, 0, max_scroll);

    char nhdr[96];
    std::snprintf(nhdr, sizeof(nhdr), tr("Nations (%zu) - click or globe", "Страны (%zu) — клик или глобус"), state.nations.size());
    font.draw_text(nhdr, x, y, 11, Color4::from_hex(0x334155), true);
    if (max_scroll > 0) {
        if (ui.draw_button(font, {x + w - 48, y - 3, 22, 18}, "^", mouse, clicked, false, hud.nation_list_scroll > 0, Color4::from_hex(0x64748B), 10)) {
            hud.nation_list_scroll = std::max(0, hud.nation_list_scroll - 3);
        }
        if (ui.draw_button(font, {x + w - 23, y - 3, 22, 18}, "v", mouse, clicked, false, hud.nation_list_scroll < max_scroll, Color4::from_hex(0x64748B), 10)) {
            hud.nation_list_scroll = std::min(max_scroll, hud.nation_list_scroll + 3);
        }
    }
    y += 18;

    for (int ri = 0; ri < vis_rows; ++ri) {
        size_t idx = static_cast<size_t>(hud.nation_list_scroll + ri);
        if (idx >= state.nations.size()) break;
        const auto& n = state.nations[idx];
        bool is_sel = (!hud.is_spectator && n.id == hud.player_nation);
        bool other_human = (n.is_human() && n.id != hud.player_nation);
        bool locked_ai = !n.playable;
        bool dead_nat = !n.alive;
        bool selectable = !other_human && !locked_ai && !dead_nat;
        Rect row{x, y, w, 23};
        if (ui.draw_button(font, row, n.name, mouse, clicked, is_sel, selectable, n.color, 10)) {
            act.select_nation = true;
            act.selected_nation_id = n.id;
        }
        ui.draw_circle({row.x + 13, row.y + 11.5f}, 5.0f, n.color, {1, 1, 1, 0.9f});
        if (dead_nat) {
            font.draw_text_right(tr("[Eliminated]", "[Выбыла]"), row.x + row.w - 8, row.y + 5, 9, Color4::from_hex(0xDC2626), true);
        } else if (other_human) {
            font.draw_text_right(tr("[Player]", "[Игрок]"), row.x + row.w - 8, row.y + 5, 9, Color4::from_hex(0xB45309), true);
        } else if (locked_ai) {
            font.draw_text_right(tr("[AI Only]", "[Только ИИ]"), row.x + row.w - 8, row.y + 5, 9, Color4::from_hex(0x64748B), true);
        } else if (is_sel) {
            font.draw_text_right(tr("[You]", "[Вы]"), row.x + row.w - 8, row.y + 5, 9, {1, 1, 1, 0.95f}, true);
        }
        y += row_h;
    }

    // Customizer near bottom (hidden in spectator mode)
    float cy = panel.y + panel.h - 150.0f;
    if (hud.is_spectator) {
        ui.draw_solid_rect({x, cy + 4.0f, w, 78.0f}, 10.0f, Color4::from_hex(0xFEF3C7, 0.86f), Color4::from_hex(0xF59E0B, 0.72f));
        font.draw_text(tr("Spectator Mode", "Режим наблюдателя"), x + 12, cy + 16, 12, Color4::from_hex(0x92400E), true);
        font.draw_text(tr("You do not control a nation — all", "Вы не числитесь в стране — все"), x + 12, cy + 38, 10, Color4::from_hex(0x78350F));
        font.draw_text(tr("factions are run by AI or players.", "державы управляются ИИ или игроками."), x + 12, cy + 54, 10, Color4::from_hex(0x78350F));
        cy += 93.0f;
    } else {
        font.draw_text(tr("Nation Name", "Название страны"), x, cy, 11, Color4::from_hex(0x334155), true);
        cy += 16;
        Rect name_box{x, cy, w, 27};
        TextInputSpec nm_spec;
        nm_spec.max_bytes = 36;
        nm_spec.placeholder = tr("Nation name", "Название страны");
        if (ui.draw_text_input(font, name_box, hud.custom_name, hud.editing_name,
                               mouse, clicked, lmb_held_, nm_spec, Color4::from_hex(0x2563EB), 11, 8.0f)) {
            hud.editing_name = true;
            hud.editing_save_name = false;
            hud.editing_ip = false; hud.editing_seed = false; hud.editing_room_name = false;
            hud.editing_host_port = false; hud.editing_host_password = false;
            hud.editing_join_password = false; hud.editing_saves_dir = false;
        } else if (clicked) {
            hud.editing_name = false;
        }
        cy += 32;

        font.draw_text(tr("Faction Color", "Цвет фракции"), x, cy, 11, Color4::from_hex(0x334155), true);
        cy += 17;
        for (int i = 0; i < 8; ++i) {
            Color4 sw = Color4::from_hex(kSwatchPalette[i]);
            Vec2 sc{x + 15 + i * 38.0f, cy + 11};
            bool sel = (std::abs(hud.custom_color.r - sw.r) < 0.03f &&
                        std::abs(hud.custom_color.g - sw.g) < 0.03f &&
                        std::abs(hud.custom_color.b - sw.b) < 0.03f);
            ui.draw_circle(sc, sel ? 11.0f : 8.5f, sw, sel ? Color4::from_hex(0x0F172A) : Color4{1, 1, 1, 0.9f});
            Rect hit{sc.x - 13, sc.y - 13, 26, 26};
            if (clicked && hit.contains(mouse)) {
                hud.custom_color = sw;
                act.has_command = true;
                act.cmd.type = CommandType::CustomizeNation;
                act.cmd.nation_id = hud.player_nation;
                act.cmd.text = hud.custom_name;
                act.cmd.color = hud.custom_color;
            }
        }
        cy += 29;
    }

    if (hud.lobby_tab == LobbyTab::HostLan) {
        char stbuf[96];
        if (lan_host.is_running()) {
            std::snprintf(stbuf, sizeof(stbuf), tr("Room open :%d  |  Clients: %d", "Комната открыта :%d  |  Клиентов: %d"), lan_host.port(), lan_host.connected_clients());
            font.draw_text(stbuf, x, cy - 2, 10, Color4::from_hex(0x047857), true);
        } else {
            font.draw_text(tr("Room not created — click Create Room", "Комната не создана — нажмите «Создать комн.»"), x, cy - 2, 9, Color4::from_hex(0x64748B));
        }
    }

    if (hud.lobby_tab != LobbyTab::JoinLan) {
        const char* start_lbl = hud.is_spectator ? tr("Spectate", "Наблюдать") : tr("Start Game", "Начать игру");
        bool can_start = (hud.lobby_tab == LobbyTab::Singleplayer) || lan_host.is_running();
        if (ui.draw_button(font, {x, panel.y + panel.h - 44, w, 32}, start_lbl,
                           mouse, clicked, can_start, can_start, Color4::from_hex(0x2563EB), 13)) {
            act.start_game = true;
        }
    } else if (lan_client.is_connected()) {
        float hw = (w - 6.0f) * 0.5f;
        bool cr = lan_client.is_ready();
        if (ui.draw_button(font, {x, panel.y + panel.h - 44, hw, 32},
                           cr ? tr("Unready", "Отменить готовн.") : tr("I am Ready", "Я готов"),
                           mouse, clicked, true, !lan_client.is_spectator(),
                           cr ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0x10B981), 10)) {
            act.toggle_ready = true;
        }
        if (ui.draw_button(font, {x + hw + 6, panel.y + panel.h - 44, hw, 32},
                           lan_client.is_spectator() ? tr("Spectator [ON]", "Набл. [ВКЛ]") : tr("Spectator", "Наблюдатель"),
                           mouse, clicked, lan_client.is_spectator(), true,
                           Color4::from_hex(0xF59E0B), 10)) {
            act.toggle_spectator = true;
        }
    } else {
        font.draw_text_centered(tr("Connect to a host room", "Подключитесь к комнате хоста"),
                                x + w * 0.5f, panel.y + panel.h - 28, 11, Color4::from_hex(0x334155), true);
    }

    // ---- RIGHT PANEL: LAN Room Panel + Map Source Toggle (flush to window edge) ----
    (void)lmb_held;
    const bool is_lan_mode = (hud.lobby_tab == LobbyTab::HostLan || hud.lobby_tab == LobbyTab::JoinLan);
    {
        Rect wp{view_w - 344.0f, 0.0f, 344.0f, view_h};
        blocked_rects_.push_back(wp);
        ui.draw_glass_panel(wp, 0.0f, {0.96f, 0.985f, 1.0f, 0.74f}, {1.0f, 1.0f, 1.0f, 0.92f}, 0.0f);

        float wx = wp.x + 16.0f;
        float ww = wp.w - 32.0f;
        float wy = wp.y + 14.0f;

        if (is_lan_mode) {
            float mtw = (ww - 6.0f) * 0.5f;
            if (ui.draw_button(font, {wx, wy, mtw, 26}, tr("Room", "Комната"), mouse, clicked,
                               hud.lobby_right_tab == 0, true, Color4::from_hex(0x2563EB), 11)) {
                hud.lobby_right_tab = 0;
            }
            if (ui.draw_button(font, {wx + mtw + 6, wy, mtw, 26}, tr("Map", "Карта"), mouse, clicked,
                               hud.lobby_right_tab == 1, true, Color4::from_hex(0x0284C7), 11)) {
                hud.lobby_right_tab = 1;
            }
            wy += 34;
        }

        if (is_lan_mode && hud.lobby_right_tab == 0) {
            std::string rname = (hud.lobby_tab == LobbyTab::HostLan)
                              ? (lan_host.is_running() ? lan_host.room_name() : hud.room_name_text)
                              : (lan_client.is_connected() ? lan_client.lobby_state().room_name : std::string(tr("Not connected", "Нет подключения")));
            std::string hstat = (hud.lobby_tab == LobbyTab::HostLan)
                              ? (lan_host.is_running() ? lan_host.host_status() : std::string(tr("Room not created", "Комната не создана")))
                              : (lan_client.is_connected() ? lan_client.lobby_state().host_status : std::string(tr("Waiting for connection", "Ожидание подключения")));

            font.draw_text(rname, wx, wy, 15, Color4::from_hex(0x0F172A), true);
            wy += 24;

            ui.draw_solid_rect({wx, wy, ww, 26}, 8.0f, Color4::from_hex(0xE0F2FE, 0.90f), Color4::from_hex(0x0284C7, 0.45f));
            font.draw_text(std::string(tr("Host: ", "Хост: ")) + hstat, wx + 10, wy + 6, 10, Color4::from_hex(0x0369A1), true);
            wy += 31;

            if (hud.lobby_tab == LobbyTab::HostLan) {
                std::string ip_line = "IP (LAN): " + net::detect_preferred_lan_ip() + ":" +
                                      std::to_string(lan_host.is_running() ? lan_host.port() : net::kDefaultTcpPort);
                ui.draw_solid_rect({wx, wy, ww, 22}, 6.0f, Color4::from_hex(0xF1F5F9, 0.92f), Color4::from_hex(0xCBD5E1, 0.75f));
                font.draw_text(ip_line, wx + 8, wy + 4, 9, Color4::from_hex(0x334155), true);
                wy += 26;

                bool mg = lan_host.allow_midgame_join();
                if (ui.draw_button(font, {wx, wy, ww, 24},
                                   mg ? tr("Mid-game join: ALLOWED", "Вход во время матча: РАЗРЕШЁН") : tr("Mid-game join: BLOCKED", "Вход во время матча: ЗАПРЕЩЁН"),
                                   mouse, clicked, mg, true,
                                   mg ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 9)) {
                    act.toggle_midgame_join = true;
                }
                wy += 29;
            } else if (lan_client.is_connected()) {
                bool mg = lan_client.lobby_state().allow_midgame_join;
                ui.draw_solid_rect({wx, wy, ww, 22}, 6.0f,
                                   mg ? Color4::from_hex(0xECFDF5, 0.9f) : Color4::from_hex(0xF1F5F9, 0.9f),
                                   mg ? Color4::from_hex(0x10B981, 0.45f) : Color4::from_hex(0xCBD5E1, 0.7f));
                font.draw_text(mg ? tr("Mid-game join: allowed", "Вход во время матча: разрешён") : tr("Mid-game join: blocked", "Вход во время матча: запрещён"),
                               wx + 8, wy + 4, 9, mg ? Color4::from_hex(0x065F46) : Color4::from_hex(0x475569), true);
                wy += 26;
                if (ui.draw_button(font, {wx, wy, ww, 23}, tr("Session Rules (view)", "Правила сессии (просмотр)"),
                                   mouse, clicked, hud.show_session_settings, true, Color4::from_hex(0x475569), 9)) {
                    act.toggle_session_settings = true;
                }
                wy += 28;
            }

            std::vector<net::LobbyParticipant> plist;
            if (hud.lobby_tab == LobbyTab::HostLan && lan_host.is_running()) {
                plist = lan_host.build_participants();
            } else if (hud.lobby_tab == LobbyTab::JoinLan && lan_client.is_connected()) {
                plist = lan_client.lobby_state().participants;
            }

            int rdy_cnt = 0, play_cnt = 0;
            for (const auto& pp : plist) {
                if (!pp.is_spectator) { ++play_cnt; if (pp.is_ready) ++rdy_cnt; }
            }
            char phdr[128];
            std::snprintf(phdr, sizeof(phdr), tr("Participants (%zu)  |  Ready: %d/%d", "Участники (%zu)  •  Готовы: %d/%d"), plist.size(), rdy_cnt, play_cnt);
            font.draw_text(phdr, wx, wy, 10, Color4::from_hex(0x334155), true);
            wy += 17;

            if (plist.empty()) {
                ui.draw_solid_rect({wx, wy, ww, 58}, 11.0f, {1, 1, 1, 0.72f}, Color4::from_hex(0xCBD5E1, 0.7f));
                font.draw_text_centered(hud.lobby_tab == LobbyTab::HostLan
                                            ? tr("Click Create Room on the left", "Нажмите «Создать комн.» слева")
                                            : tr("Connect to IP:port on the left", "Подключитесь к IP:порт слева"),
                                        wx + ww * 0.5f, wy + 29, 10, Color4::from_hex(0x64748B));
            } else {
                for (const auto& p : plist) {
                    if (wy + 52 > wp.y + wp.h - 46.0f) break;
                    float row_h = (hud.lobby_tab == LobbyTab::HostLan && !p.is_host) ? 54.0f : 34.0f;
                    Rect pr{wx, wy, ww, row_h};
                    Color4 rbg = p.is_spectator ? Color4::from_hex(0xFEF3C7, 0.78f)
                               : (p.is_ready ? Color4::from_hex(0xECFDF5, 0.90f) : Color4{1, 1, 1, 0.80f});
                    Color4 rbd = p.is_spectator ? Color4::from_hex(0xF59E0B, 0.60f)
                               : (p.is_ready ? Color4::from_hex(0x10B981, 0.65f) : Color4::from_hex(0xCBD5E1, 0.72f));
                    ui.draw_solid_rect(pr, 10.0f, rbg, rbd);

                    Color4 ncol = Color4::from_hex(0x94A3B8);
                    std::string nlbl = p.is_spectator ? std::string(tr("Spectator", "Наблюдатель")) : std::string("—");
                    if (!p.is_spectator) {
                        if (const auto* nn = state.find_nation(p.nation_id)) {
                            ncol = nn->color;
                            nlbl = nn->name;
                        }
                    }
                    ui.draw_circle({pr.x + 12, pr.y + 15}, 5.5f, p.is_spectator ? Color4::from_hex(0xF59E0B) : ncol, {1, 1, 1, 0.9f});
                    std::string title = p.name + (p.is_host ? tr(" [Host]", " [Хост]") : "");
                    font.draw_text(title, pr.x + 23, pr.y + 4, 10, Color4::from_hex(0x0F172A), true);
                    font.draw_text(nlbl, pr.x + 23, pr.y + 18, 9, Color4::from_hex(0x475569));

                    if (p.is_syncing_map) {
                        float ang = static_cast<float>(SDL_GetTicks()) * 0.006f;
                        ui.draw_arc_aa({pr.x + pr.w - 60.0f, pr.y + 14.0f}, 5.5f, 1.8f, 0.0f, kTwoPi, Color4::from_hex(0xCBD5E1, 0.8f));
                        ui.draw_arc_aa({pr.x + pr.w - 60.0f, pr.y + 14.0f}, 5.5f, 1.8f, ang, ang + kPi * 1.2f, Color4::from_hex(0x0284C7));
                        font.draw_text_right(tr("Sync...", "Загр..."), pr.x + pr.w - 8, pr.y + 8, 9, Color4::from_hex(0x0284C7), true);
                    } else {
                        const char* badge = p.is_spectator ? tr("[SPEC]", "[НАБЛ.]") : (p.is_ready ? tr("[READY]", "[ГОТОВ]") : tr("[WAIT]", "[ОЖИДАНИЕ]"));
                        Color4 bc = p.is_spectator ? Color4::from_hex(0xB45309)
                                  : (p.is_ready ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B));
                        font.draw_text_right(badge, pr.x + pr.w - 8, pr.y + 8, 9, bc, true);
                    }

                    if (hud.lobby_tab == LobbyTab::HostLan && !p.is_host) {
                        float bw3 = (pr.w - 20.0f) / 3.0f;
                        if (ui.draw_button(font, {pr.x + 6, pr.y + 32, bw3, 18},
                                           p.is_spectator ? tr("Play", "В игру") : tr("Spec", "Набл."),
                                           mouse, clicked, p.is_spectator, true, Color4::from_hex(0xF59E0B), 8)) {
                            act.toggle_peer_spectator = true;
                            act.target_peer_id = p.peer_id;
                        }
                        if (ui.draw_button(font, {pr.x + 10 + bw3, pr.y + 32, bw3, 18},
                                           tr("Nation", "Страна"), mouse, clicked, false, true, Color4::from_hex(0x0284C7), 8)) {
                            act.cycle_peer_nation = true;
                            act.target_peer_id = p.peer_id;
                        }
                        if (ui.draw_button(font, {pr.x + 14 + bw3 * 2, pr.y + 32, bw3, 18},
                                           tr("Kick", "Кик"), mouse, clicked, false, true, Color4::from_hex(0xDC2626), 8)) {
                            act.kick_peer = true;
                            act.target_peer_id = p.peer_id;
                        }
                    }
                    wy += row_h + 6.0f;
                }
            }

            if (hud.lobby_tab == LobbyTab::HostLan && lan_host.is_running()) {
                float hw = (ww - 6.0f) * 0.5f;
                bool hr = lan_host.host_ready();
                if (ui.draw_button(font, {wx, wp.y + wp.h - 40, hw, 28},
                                   hr ? tr("Unready", "Отменить готовн.") : tr("I am Ready", "Я готов"),
                                   mouse, clicked, true, !lan_host.host_spectator(),
                                   hr ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0x10B981), 10)) {
                    act.toggle_ready = true;
                }
                if (ui.draw_button(font, {wx + hw + 6, wp.y + wp.h - 40, hw, 28},
                                   lan_host.host_spectator() ? tr("Spectator [ON]", "Набл. [ВКЛ]") : tr("Spectator", "Наблюдатель"),
                                   mouse, clicked, lan_host.host_spectator(), true,
                                   Color4::from_hex(0xF59E0B), 10)) {
                    act.toggle_spectator = true;
                }
            }
        } else if (hud.lobby_tab == LobbyTab::JoinLan) {
            font.draw_text(tr("Room Map (Host)", "Карта комнаты (хост)"), wx, wy, 15, Color4::from_hex(0x0F172A), true);
            wy += 26;
            if (lan_client.is_connected()) {
                const auto& ls = lan_client.lobby_state();
                const auto& hw = ls.world_cfg;
                ui.draw_solid_rect({wx, wy, ww, 118}, 12.0f, {1, 1, 1, 0.78f}, Color4::from_hex(0xCBD5E1, 0.72f));
                if (ls.is_custom_scenario) {
                    font.draw_text(std::string(tr("Scenario: ", "Сценарий: ")) + (ls.scenario_name.empty() ? state.scenario_meta.name : ls.scenario_name),
                                   wx + 12, wy + 12, 11, Color4::from_hex(0x047857), true);
                } else {
                    font.draw_text(tr("Random Planet", "Случайная планета"), wx + 12, wy + 12, 11, Color4::from_hex(0x0369A1), true);
                }
                char l1[96], l2[96], l3[96];
                std::snprintf(l1, sizeof(l1), tr("Size: n=%d (%zu hexes)", "Размер: n=%d (%zu гекс.)"), state.freq_n, state.tiles.size());
                std::snprintf(l2, sizeof(l2), tr("Nations: %zu  |  Water: %d%%  |  Hills: %d%%", "Стран: %zu  •  Вода: %d%%  •  Горы: %d%%"),
                              state.nations.size(),
                              static_cast<int>(std::round(hw.water_fraction * 100.0f)),
                              static_cast<int>(std::round(hw.highland_fraction * 100.0f)));
                std::snprintf(l3, sizeof(l3), tr("AI: %s  |  Economy: %s", "Сложность ИИ: %s  •  Экономика: %s"),
                              get_difficulty_def(ls.difficulty).name,
                              get_economy_richness_def(hw.economy_richness).name);
                font.draw_text(l1, wx + 12, wy + 38, 10, Color4::from_hex(0x334155));
                font.draw_text(l2, wx + 12, wy + 58, 10, Color4::from_hex(0x334155));
                font.draw_text(l3, wx + 12, wy + 78, 10, Color4::from_hex(0x334155));
            } else {
                font.draw_text(tr("Connect to a host to view the map.", "Подключитесь к хосту, чтобы увидеть карту."), wx, wy + 10, 10, Color4::from_hex(0x64748B));
            }
        } else {
            font.draw_text(tr("Map & Scenarios", "Карта и сценарии"), wx, wy, 17, Color4::from_hex(0x0F172A), true);
            wy += 26;

        float mtw = (ww - 10.0f) / 3.0f;
        if (ui.draw_button(font, {wx, wy, mtw, 26}, tr("Random", "Случайная"), mouse, clicked,
                           hud.map_source == MapSource::RandomGen, true, Color4::from_hex(0x0284C7), 10)) {
            if (hud.map_source != MapSource::RandomGen) {
                hud.map_source = MapSource::RandomGen;
                act.set_map_source = true;
                act.new_map_source = MapSource::RandomGen;
            }
        }
        if (ui.draw_button(font, {wx + mtw + 5, wy, mtw, 26}, tr("Scenario", "Сценарий"), mouse, clicked,
                           hud.map_source == MapSource::CustomScenario, true, Color4::from_hex(0x1E242B), 10)) {
            if (hud.map_source != MapSource::CustomScenario) {
                hud.map_source = MapSource::CustomScenario;
                act.set_map_source = true;
                act.new_map_source = MapSource::CustomScenario;
                act.refresh_scenarios = true;
            }
        }
        if (ui.draw_button(font, {wx + (mtw + 5) * 2, wy, mtw, 26}, tr("Saved Match", "Матч .collex"), mouse, clicked,
                           hud.map_source == MapSource::SavedMatch, true, Color4::from_hex(0x059669), 9)) {
            hud.map_source = MapSource::SavedMatch;
            act.refresh_saves = true;
        }
        wy += 34;

        if (hud.map_source == MapSource::SavedMatch) {
            if (ui.draw_button(font, {wx, wy, ww, 24}, tr("Refresh Saves (.collex)", "Обновить сохранения (.collex)"),
                               mouse, clicked, false, true, Color4::from_hex(0x475569), 10)) {
                act.refresh_saves = true;
            }
            wy += 30;
            if (hud.save_list.empty()) {
                ui.draw_solid_rect({wx, wy, ww, 74}, 12.0f, {1, 1, 1, 0.72f}, Color4::from_hex(0xCBD5E1, 0.7f));
                font.draw_text_centered(tr("No .collex saves found", "Сохранения .collex не найдены"),
                                        wx + ww * 0.5f, wy + 26, 11, Color4::from_hex(0x475569), true);
                font.draw_text_centered(tr("Save a match or change saves dir", "Сохраните матч или смените папку"),
                                        wx + ww * 0.5f, wy + 48, 9, Color4::from_hex(0x64748B));
                wy += 84;
            } else {
                float card_h = 62.0f;
                float list_bottom = wp.y + wp.h - 110.0f;
                int vis = std::max(2, static_cast<int>((list_bottom - wy) / (card_h + 6.0f)));
                int max_sc = std::max(0, static_cast<int>(hud.save_list.size()) - vis);
                hud.save_lobby_scroll = clamp_val(hud.save_lobby_scroll, 0, max_sc);
                if (max_sc > 0) {
                    if (ui.draw_button(font, {wx + ww - 48, wy - 2, 22, 17}, "^", mouse, clicked, false, hud.save_lobby_scroll > 0, Color4::from_hex(0x64748B), 9)) {
                        hud.save_lobby_scroll = std::max(0, hud.save_lobby_scroll - 1);
                    }
                    if (ui.draw_button(font, {wx + ww - 23, wy - 2, 22, 17}, "v", mouse, clicked, false, hud.save_lobby_scroll < max_sc, Color4::from_hex(0x64748B), 9)) {
                        hud.save_lobby_scroll = std::min(max_sc, hud.save_lobby_scroll + 1);
                    }
                    wy += 18;
                }
                for (int i = 0; i < vis; ++i) {
                    size_t idx = static_cast<size_t>(hud.save_lobby_scroll + i);
                    if (idx >= hud.save_list.size()) break;
                    const auto& sv = hud.save_list[idx];
                    bool sel = (sv.path == hud.selected_save_path);
                    Rect cr{wx, wy, ww, card_h};
                    bool hov = cr.contains(mouse);
                    ui.draw_solid_rect(cr, 11.0f,
                                       sel ? Color4{0.91f, 0.99f, 0.95f, 0.95f} : (hov ? Color4{1, 1, 1, 0.90f} : Color4{1, 1, 1, 0.70f}),
                                       sel ? Color4::from_hex(0x059669, 0.92f) : Color4::from_hex(0xCBD5E1, 0.72f));
                    ui.draw_circle({cr.x + 15, cr.y + 18}, 6.0f, sv.nation_color, {1, 1, 1, 0.9f});
                    font.draw_text(sv.save_name, cr.x + 27, cr.y + 7, 11, Color4::from_hex(0x0F172A), true);
                    char m1[96], m2[96];
                    std::snprintf(m1, sizeof(m1), "%s  |  %s  |  n=%d",
                                  sv.nation_name.c_str(), fmt_clock(sv.sim_time).c_str(), sv.freq_n);
                    std::snprintf(m2, sizeof(m2), "%s  |  %s: %s",
                                  sv.timestamp.c_str(), tr("AI", "ИИ"), difficulty_name(sv.difficulty));
                    font.draw_text(m1, cr.x + 10, cr.y + 26, 9, Color4::from_hex(0x334155));
                    font.draw_text(m2, cr.x + 10, cr.y + 42, 8, Color4::from_hex(0x64748B));
                    if (clicked && hov) {
                        act.do_load_save_as_map = true;
                        act.load_save_as_map_path = sv.path;
                    }
                    wy += card_h + 6.0f;
                }
            }
            int alive_n = 0;
            for (const auto& n : state.nations) if (n.alive) ++alive_n;
            float sy = wp.y + wp.h - 94.0f;
            ui.draw_solid_rect({wx, sy, ww, 58}, 10.0f, {1, 1, 1, 0.76f}, Color4::from_hex(0xCBD5E1, 0.7f));
            char s1[96], s2[96];
            std::snprintf(s1, sizeof(s1), tr("Loaded: %zu hexes | %d/%zu alive", "Карта: %zu гекс. | Живых: %d/%zu"),
                          state.tiles.size(), alive_n, state.nations.size());
            std::snprintf(s2, sizeof(s2), tr("Clock: %s | AI: %s", "Время: %s | ИИ: %s"),
                          fmt_clock(state.sim_time).c_str(), difficulty_name(state.difficulty));
            font.draw_text(s1, wx + 10, sy + 10, 9, Color4::from_hex(0x065F46), true);
            font.draw_text(s2, wx + 10, sy + 29, 9, Color4::from_hex(0x475569));
        } else if (hud.map_source == MapSource::CustomScenario) {
            if (ui.draw_button(font, {wx, wy, mtw, 24}, tr("Refresh", "Обновить"), mouse, clicked, false, true, Color4::from_hex(0x475569), 10)) {
                act.refresh_scenarios = true;
            }
            if (ui.draw_button(font, {wx + mtw + 6, wy, mtw, 24}, tr("Edit", "Редактировать"), mouse, clicked, false,
                               !hud.selected_scenario_path.empty(), Color4::from_hex(0x1E242B), 10)) {
                act.open_scenario_in_editor = true;
                act.scenario_path = hud.selected_scenario_path;
            }
            wy += 31;

            if (hud.scenario_list.empty()) {
                ui.draw_solid_rect({wx, wy, ww, 76}, 12.0f, {1, 1, 1, 0.72f}, Color4::from_hex(0xCBD5E1, 0.7f));
                font.draw_text_centered(tr("No scenarios found in scenarios/", "Сценарии в scenarios/ не найдены"), wx + ww * 0.5f, wy + 26, 11, Color4::from_hex(0x475569), true);
                font.draw_text_centered(tr("Create a map in World Editor", "Создайте карту в «Редакторе миров»"), wx + ww * 0.5f, wy + 48, 10, Color4::from_hex(0x64748B));
                wy += 86;
            } else {
                float card_h = 68.0f;
                float list_bottom = wp.y + wp.h - 110.0f;
                int vis = std::max(2, static_cast<int>((list_bottom - wy) / (card_h + 6.0f)));
                int max_sc = std::max(0, static_cast<int>(hud.scenario_list.size()) - vis);
                hud.scenario_scroll = clamp_val(hud.scenario_scroll, 0, max_sc);

                if (max_sc > 0) {
                    if (ui.draw_button(font, {wx + ww - 48, wy - 2, 22, 17}, "^", mouse, clicked, false, hud.scenario_scroll > 0, Color4::from_hex(0x64748B), 9)) {
                        hud.scenario_scroll = std::max(0, hud.scenario_scroll - 1);
                    }
                    if (ui.draw_button(font, {wx + ww - 23, wy - 2, 22, 17}, "v", mouse, clicked, false, hud.scenario_scroll < max_sc, Color4::from_hex(0x64748B), 9)) {
                        hud.scenario_scroll = std::min(max_sc, hud.scenario_scroll + 1);
                    }
                    wy += 18;
                }

                for (int i = 0; i < vis; ++i) {
                    size_t idx = static_cast<size_t>(hud.scenario_scroll + i);
                    if (idx >= hud.scenario_list.size()) break;
                    const auto& sc = hud.scenario_list[idx];
                    bool sel = (sc.path == hud.selected_scenario_path);
                    Rect cr{wx, wy, ww, card_h};
                    bool hov = cr.contains(mouse);
                    ui.draw_solid_rect(cr, 11.0f,
                                       sel ? Color4{0.93f, 0.96f, 1.0f, 0.94f} : (hov ? Color4{1, 1, 1, 0.88f} : Color4{1, 1, 1, 0.68f}),
                                       sel ? Color4::from_hex(0x2563EB, 0.92f) : Color4::from_hex(0xCBD5E1, 0.72f));
                    font.draw_text(sc.name, cr.x + 10, cr.y + 7, 11, Color4::from_hex(0x0F172A), true);
                    char meta[128];
                    std::snprintf(meta, sizeof(meta), tr("%d hexes | %d nations | %s", "%d гекс. • %d стран • %s"), sc.tile_count, sc.nation_count, sc.author.c_str());
                    font.draw_text(meta, cr.x + 10, cr.y + 25, 9, Color4::from_hex(0x475569));
                    std::string desc = sc.description.empty() ? std::string(tr("No description", "Без описания")) : sc.description;
                    const float max_desc_w = cr.w - 20.0f;
                    if (font.measure_text(desc, 9).x > max_desc_w) {
                        while (!desc.empty() && font.measure_text(desc + "...", 9).x > max_desc_w) {
                            while (!desc.empty() && (static_cast<unsigned char>(desc.back()) & 0xC0) == 0x80) {
                                desc.pop_back();
                            }
                            if (!desc.empty()) desc.pop_back();
                        }
                        desc += "...";
                    }
                    font.draw_text(desc, cr.x + 10, cr.y + 42, 9, Color4::from_hex(0x64748B));
                    if (clicked && hov) {
                        hud.selected_scenario_path = sc.path;
                        act.select_scenario = true;
                        act.scenario_path = sc.path;
                    }
                    wy += card_h + 6.0f;
                }
            }

            // Active rules summary card
            float sy = wp.y + wp.h - 102.0f;
            ui.draw_solid_rect({wx, sy, ww, 48}, 10.0f, {1, 1, 1, 0.74f}, Color4::from_hex(0xCBD5E1, 0.7f));
            char r1[96], r2[96];
            std::snprintf(r1, sizeof(r1), tr("Output: %.0f%% | Cost: %.0f%% | Capture: %.0f%%", "Добыча: %.0f%% • Цены: %.0f%% • Захват: %.0f%%"),
                          state.rules.economy_output_mult * 100.0f,
                          state.rules.economy_cost_mult * 100.0f,
                          state.rules.capture_speed_mult * 100.0f);
            std::snprintf(r2, sizeof(r2), tr("AI: %.0f%% | Nuke Launch: %s | Nations: %zu", "ИИ: %.0f%% | Пуск ЯО: %s | Стран: %zu"),
                          state.rules.ai_speed_mult * 100.0f,
                          state.rules.nuke_launch_allowed() ? tr("ON", "ВКЛ") : tr("OFF", "ВЫКЛ"),
                          state.nations.size());
            font.draw_text(r1, wx + 10, sy + 9, 9, Color4::from_hex(0x1E293B), true);
            font.draw_text(r2, wx + 10, sy + 26, 9, Color4::from_hex(0x475569));

            if (ui.draw_button(font, {wx, wp.y + wp.h - 44, ww, 30}, tr("Open World Editor", "Открыть Редактор миров"),
                               mouse, clicked, false, true, Color4::from_hex(0x1E242B), 11)) {
                act.open_editor = true;
            }
        } else {
            // Read-only planet summary + quick reroll + link to full World Generator inside Editor
            int total_hex = static_cast<int>(state.tiles.size());
            const auto& cur_ec = get_economy_richness_def(state.economy_richness);
            ui.draw_solid_rect({wx, wy, ww, 134}, 12.0f, {1, 1, 1, 0.78f}, Color4::from_hex(0xCBD5E1, 0.72f));
            char l1[96], l2[96], l3[96], l4[96], l5[96];
            std::snprintf(l1, sizeof(l1), tr("Planet size:  n=%d (%d hexes)", "Размер планеты:  n=%d (%d гекс.)"), state.freq_n, total_hex);
            std::snprintf(l2, sizeof(l2), tr("Nations:  %zu", "Количество стран:  %zu"), state.nations.size());
            std::snprintf(l3, sizeof(l3), tr("Water: %d%%   |   Highlands: %d%%", "Вода: %d%%   •   Горы: %d%%"),
                          static_cast<int>(std::round(state.water_fraction * 100.0f)),
                          static_cast<int>(std::round(state.highland_fraction * 100.0f)));
            std::snprintf(l4, sizeof(l4), tr("Neutral land:  %d%%", "Нейтральные земли:  %d%%"),
                          static_cast<int>(std::round(state.neutral_fraction * 100.0f)));
            std::snprintf(l5, sizeof(l5), tr("Economy: %s   |   Seed: %s", "Экономика: %s   •   Seed: %s"),
                          economy_richness_name(cur_ec.id), state.seed_text.empty() ? std::to_string(state.seed).c_str() : state.seed_text.c_str());

            font.draw_text(tr("Current Planet", "Текущая планета"), wx + 12, wy + 10, 11, Color4::from_hex(0x0F172A), true);
            font.draw_text(l1, wx + 12, wy + 33, 10, Color4::from_hex(0x334155));
            font.draw_text(l2, wx + 12, wy + 52, 10, Color4::from_hex(0x334155));
            font.draw_text(l3, wx + 12, wy + 71, 10, Color4::from_hex(0x334155));
            font.draw_text(l4, wx + 12, wy + 90, 10, Color4::from_hex(0x334155));
            font.draw_text(l5, wx + 12, wy + 109, 10, Color4::from_hex(0x0369A1), true);
            wy += 148;

            if (ui.draw_button(font, {wx, wy, ww, 30}, tr("New Random Map", "Новая случайная карта"),
                               mouse, clicked, false, true, Color4::from_hex(0x0284C7), 11)) {
                act.reroll_random_world = true;
            }
            wy += 40;

            Rect gen_btn{wx, wy, ww, 34};
            if (ui.draw_button(font, gen_btn, tr("    Configure in World Editor", "    Настроить в Редакторе миров"),
                               mouse, clicked, true, true, Color4::from_hex(0x1E242B), 11)) {
                act.open_editor_generator = true;
            }
            draw_editor_icon(ui, EditorIcon::Brush, {gen_btn.x + 12, gen_btn.y + 9, 16, 16}, kIconMonoLight);
            wy += 46;

            if (!hud.mod_planets.empty()) {
                font.draw_text(tr("Mod Planet Presets:", "Пресеты планет (моды):"), wx + 2, wy, 10, Color4::from_hex(0x0F172A), true);
                wy += 16;
                for (size_t pi = 0; pi < hud.mod_planets.size() && pi < 4; ++pi) {
                    const auto& pr = hud.mod_planets[pi];
                    Rect pb{wx, wy, ww, 26};
                    if (ui.draw_button(font, pb, pr.name, mouse, clicked, false, true, Color4::from_hex(0x0D9488), 10)) {
                        act.apply_mod_planet = true;
                        act.mod_planet_index = static_cast<int>(pi);
                    }
                    if (pb.contains(mouse) && !pr.description.empty()) {
                        hud.has_tooltip = true; hud.tooltip_anchor = pb;
                        hud.tooltip_title = pr.name; hud.tooltip_desc = pr.description;
                    }
                    wy += 30;
                }
                wy += 6;
            }

            ui.draw_solid_rect({wx, wy, ww, 66}, 10.0f, {0.94f, 0.97f, 1.0f, 0.65f}, Color4::from_hex(0xCBD5E1, 0.55f));
            font.draw_text(tr("Planet size, water, highlands,", "Настройка размера, воды, гор,"), wx + 12, wy + 11, 10, Color4::from_hex(0x475569));
            font.draw_text(tr("nations, economy and seed live in", "стран, экономики и seed перенесена"), wx + 12, wy + 27, 10, Color4::from_hex(0x475569));
            font.draw_text(tr("World Editor -> Generator.", "в «Редактор миров -> Генератор»."), wx + 12, wy + 43, 10, Color4::from_hex(0x1E293B), true);
            (void)world_cfg;
        }
        }
    }

    float mid_w = std::max(260.0f, (view_w - 344.0f) - 360.0f);
    float hint_w = std::min(460.0f, mid_w - 24.0f);
    Rect hint{360.0f + (mid_w - hint_w) * 0.5f, view_h - 36.0f, hint_w, 24.0f};
    ui.draw_glass_panel(hint, 12.0f, {0.96f, 0.98f, 1.0f, 0.62f}, {1, 1, 1, 0.88f}, 0.12f);
    font.draw_text_centered(tr("MMB/WASD: camera | Wheel: 3D/2D | LMB: select | RMB: order",
                               "СКМ/WASD: камера | Колёсико: 3D/2D | ЛКМ: выбор | ПКМ: приказ"),
                            hint.x + hint.w * 0.5f, hint.y + 12, 10, Color4::from_hex(0x334155));
}

void HudRenderer::draw_top_bar(const GameState& state, HudState& hud,
                               UiGlassRenderer& ui, FontRenderer& font,
                               float view_w, Vec2 mouse, bool clicked, HudAction& act) {
    const Nation* me = hud.is_spectator ? nullptr : state.find_nation(hud.player_nation);

    float bar_w = std::min(view_w - 24.0f, 1140.0f);
    Rect bar{(view_w - bar_w) * 0.5f, 10.0f, bar_w, 44.0f};
    blocked_rects_.push_back(bar);
    ui.draw_glass_panel(bar, 15.0f, {0.965f, 0.985f, 1.0f, 0.68f}, {1.0f, 1.0f, 1.0f, 0.94f}, 0.16f);

    float x = bar.x + 14.0f;
    float cy = bar.y + 22.0f;

    if (!me) {
        // Spectator Top Bar
        ui.draw_solid_rect({x, cy - 12, 180, 24}, 12.0f, Color4::from_hex(0x1E242B, 0.92f), Color4::from_hex(0xF59E0B, 0.85f));
        font.draw_text_centered(tr("SPECTATOR MODE", "РЕЖИМ НАБЛЮДАТЕЛЯ"), x + 90, cy, 10, Color4::from_hex(0xFEF3C7), true);
        x += 192;

        int alive_n = 0;
        for (const auto& n : state.nations) if (n.alive) ++alive_n;
        char sb[192];
        std::snprintf(sb, sizeof(sb), tr("Alive: %d/%zu  |  Div: %zu  |  Air: %zu  |  Fleet: %zu",
                                         "Живых стран: %d/%zu  •  Див: %zu  •  Авиа: %zu  •  Флот: %zu"),
                      alive_n, state.nations.size(), state.divisions.size(), state.air_units.size(), state.naval_units.size());
        font.draw_text(sb, x, cy - 7, 11, Color4::from_hex(0x1E293B), true);
    } else {
        float name_w = font.measure_text(me->name, 13, true).x;
        Rect nbadge{x - 4.0f, cy - 14.0f, name_w + 34.0f, 28.0f};
        bool nhov = nbadge.contains(mouse);
        if (nhov) {
            ui.draw_solid_rect(nbadge, 12.0f, {1, 1, 1, 0.72f}, Color4::from_hex(0xCBD5E1, 0.75f));
            hud.has_tooltip = true;
            hud.tooltip_anchor = nbadge;
            hud.tooltip_title = me->name;
            hud.tooltip_desc = "Клик: Статистика, переименование и смена цвета страны.";
        }
        if (clicked && nhov) act.toggle_stats = true;

        ui.draw_circle({x + 9, cy}, 8.5f, me->color, {1, 1, 1, 0.95f});
        x += 24;
        font.draw_text(me->name, x, cy - 8, 13, Color4::from_hex(0x0F172A), true);
        x += name_w + 14;

        if (!me->alive) {
            Rect db{x, cy - 12, 166, 24};
            ui.draw_solid_rect(db, 11.0f, Color4::from_hex(0xFEE2E2, 0.96f), Color4::from_hex(0xDC2626, 0.90f));
            font.draw_text_centered(tr("NATION ELIMINATED", "СТРАНА УНИЧТОЖЕНА"), db.x + db.w * 0.5f, cy, 9, Color4::from_hex(0x991B1B), true);
            x += 174;
        }

        // Explicit Global Totals label + Metal pill
        float olw = font.measure_text(tr("Global:", "Общие:"), 10, true).x + 6;
        font.draw_text(tr("Global:", "Общие:"), x, cy - 6, 10, Color4::from_hex(0x475569), true);
        x += olw;

        // Global Raw Resource & Factory processing pill (placed LEFT of Metal in warm yellow)
        int raw_pct = raw_processing_pct(me->total_raw_rate, me->total_factory_cap);
        Color4 rcol = raw_status_color(me->total_raw_rate, me->total_factory_cap);
        bool raw_waste = (me->total_raw_rate > 0.1f && me->total_factory_cap + 0.05f < me->total_raw_rate);
        char rbuf[48];
        std::snprintf(rbuf, sizeof(rbuf), tr("Raw %.1f/%.1f (%d%%)", "Сырьё %.1f/%.1f (%d%%)"),
                      me->total_raw_rate, me->total_factory_cap, raw_pct);
        float raw_w = std::max(128.0f, font.measure_text(rbuf, 10, true).x + 14.0f);
        if (x + raw_w < bar.x + bar.w - 360.0f) {
            Rect rpill{x, cy - 11, raw_w, 22};
            ui.draw_solid_rect(rpill, 11.0f,
                               raw_waste ? Color4::from_hex(0xFEF08A, 0.94f) : Color4::from_hex(0xFEF9C3, 0.92f),
                               raw_waste ? Color4::from_hex(0xD97706, 0.82f) : Color4::from_hex(0xEAB308, 0.78f));
            font.draw_text_centered(rbuf, x + raw_w * 0.5f, cy, 10, rcol, true);
            if (rpill.contains(mouse)) {
                hud.has_tooltip = true; hud.tooltip_anchor = rpill;
                hud.tooltip_title = tr("Raw Ore & Factory Processing", "Сырьё и переработка фабриками");
                char cb[96];
                std::snprintf(cb, sizeof(cb), tr("Mines: %.1f/s | Factories: %.1f/s | Used: %d%%",
                                                 "Шахты: %.1f/с | Фабрики: %.1f/с | Перераб.: %d%%"),
                              me->total_raw_rate, me->total_factory_cap, raw_pct);
                hud.tooltip_cost = cb;
                hud.tooltip_desc = raw_waste
                                 ? tr("Some raw ore is wasted! Build Factories to convert more into Metal.",
                                      "Часть сырья простаивает! Постройте Фабрики для переработки в Металл.")
                                 : (me->total_factory_cap > me->total_raw_rate * 1.15f
                                    ? tr("Spare factory capacity available. Build Mines (best on Highlands).",
                                         "Есть свободная мощность фабрик. Постройте Шахты (выгоднее на горах).")
                                    : tr("Extraction and factory processing are well balanced.",
                                         "Добыча и переработка сбалансированы."));
                hud.tooltip_reason.clear();
            }
            x += raw_w + 6;
        }

        std::string m_str = std::string(tr("M ", "М ")) + fmt_int(me->total_metal) + " (" + fmt_rate(me->total_metal_rate) + ")";
        float mw = std::max(116.0f, font.measure_text(m_str, 11, true).x + 16.0f);
        Rect mpill{x, cy - 12, mw, 24};
        ui.draw_solid_rect(mpill, 12.0f, {0.92f, 0.95f, 0.98f, 0.88f}, {0.75f, 0.81f, 0.89f, 0.72f});
        font.draw_text_centered(m_str, x + mw * 0.5f, cy, 11, Color4::from_hex(0x1E293B), true);
        if (mpill.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = mpill;
            hud.tooltip_title = tr("Global Metal (sum of all regions)", "Общий Металл (сумма всех регионов)");
            hud.tooltip_desc = tr("Construction and training spend ONLY the local region's pool!", "Строительство и найм тратят ресурсы ТОЛЬКО локального региона!");
        }
        x += mw + 6;

        // Energy pill with live efficiency warning when any zone is starved
        float min_eff = 1.0f;
        for (const auto& z : state.zones) {
            if (z.nation_id == hud.player_nation && z.energy_efficiency < min_eff) min_eff = z.energy_efficiency;
        }
        float e_net = me->total_energy_prod - me->total_energy_upkeep;
        bool e_warn = (min_eff < 0.99f) || (e_net < 0.0f && me->total_energy < 35.0f);
        std::string e_str = std::string(tr("E ", "Э ")) + fmt_int(me->total_energy) + " (" + fmt_rate(e_net) + ")";
        if (min_eff < 0.99f) {
            char eb[24];
            std::snprintf(eb, sizeof(eb), " [%d%%]", static_cast<int>(std::round(min_eff * 100.0f)));
            e_str += eb;
        }
        float ew = std::max(min_eff < 0.99f ? 148.0f : 118.0f, font.measure_text(e_str, 11, true).x + 16.0f);
        Rect epill{x, cy - 12, ew, 24};
        ui.draw_solid_rect(epill, 12.0f,
                           e_warn ? Color4::from_hex(0xFEE2E2, 0.94f) : Color4{0.93f, 0.97f, 0.94f, 0.90f},
                           e_warn ? Color4::from_hex(0xEF4444, 0.78f) : Color4::from_hex(0x10B981, 0.52f));
        font.draw_text_centered(e_str, x + ew * 0.5f, cy, 11,
                                e_warn ? Color4::from_hex(0xB91C1C) : Color4::from_hex(0x065F46), true);
        if (epill.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = epill;
            hud.tooltip_title = tr("Global Energy (sum of all regions)", "Общая Энергия (сумма всех регионов)");
            hud.tooltip_desc = tr("A deficit in a region reduces its building and army efficiency.", "При дефиците в одном регионе снижается эффективность построек и армии.");
        }
        x += ew + 6;

        // Clickable Regions pill -> opens Stats tab 0 (regions breakdown)
        char zbuf[40];
        std::snprintf(zbuf, sizeof(zbuf), tr("Regions: %d", "Регионов: %d"), me->zone_count);
        float zw = std::max(84.0f, font.measure_text(zbuf, 10, true).x + 16.0f);
        Rect zpill{x, cy - 11, zw, 22};
        bool zhov = zpill.contains(mouse);
        ui.draw_solid_rect(zpill, 11.0f,
                           me->zone_count > 1 ? Color4::from_hex(0xFEF3C7, zhov ? 1.0f : 0.94f) : Color4{1, 1, 1, zhov ? 0.92f : 0.72f},
                           me->zone_count > 1 ? Color4::from_hex(0xF59E0B, 0.75f) : Color4{0.80f, 0.85f, 0.91f, 0.6f});
        font.draw_text_centered(zbuf, x + zw * 0.5f, cy, 10,
                                me->zone_count > 1 ? Color4::from_hex(0x92400E) : Color4::from_hex(0x334155), true);
        if (zhov) {
            hud.has_tooltip = true; hud.tooltip_anchor = zpill;
            hud.tooltip_title = "Раздельные регионы снабжения";
            hud.tooltip_desc = "Каждый изолированный регион имеет свой пул ресурсов. Клик — подробный список.";
        }
        if (clicked && zhov) {
            hud.stats_tab = 0;
            act.toggle_stats = true;
        }
        x += zw + 6;

        // Compact custom mod resource pills (up to 4)
        int shown_cr = 0;
        for (const auto& cr : state.custom_resource_defs) {
            if (!cr.show_in_hud || shown_cr >= 4) continue;
            float val = state.get_nation_resource(me->id, cr.id);
            char cbuf[48];
            std::snprintf(cbuf, sizeof(cbuf), "%s %.0f", cr.short_code.c_str(), val);
            float cw = std::max(54.0f, font.measure_text(cbuf, 10, true).x + 14.0f);
            if (x + cw > bar.x + bar.w - 220.0f) break;
            Rect cpill{x, cy - 11, cw, 22};
            ui.draw_solid_rect(cpill, 11.0f, cr.color.with_alpha(0.18f), cr.color.with_alpha(0.70f));
            font.draw_text_centered(cbuf, x + cw * 0.5f, cy, 10, Color4::from_hex(0x0F172A), true);
            x += cw + 5;
            ++shown_cr;
        }

        // Forces summary pill
        int air_cnt = 0, ship_cnt = 0;
        for (const auto& a : state.air_units) if (a.owner == hud.player_nation && a.state != AirState::Destroyed) ++air_cnt;
        for (const auto& s : state.naval_units) if (s.owner == hud.player_nation && s.hp > 0.0f) ++ship_cnt;
        char fbuf[64];
        std::snprintf(fbuf, sizeof(fbuf), tr("Div:%d A:%d F:%d", "Див:%d А:%d Ф:%d"), me->division_count, air_cnt, ship_cnt);
        float fw = font.measure_text(fbuf, 10, true).x + 14;
        if (x + fw < bar.x + bar.w - 275.0f) {
            ui.draw_solid_rect({x, cy - 11, fw, 22}, 11.0f, {1, 1, 1, 0.72f}, Color4{0.80f, 0.85f, 0.91f, 0.55f});
            font.draw_text_centered(fbuf, x + fw * 0.5f, cy, 10, Color4::from_hex(0x1E293B), true);
        }
    }

    // Right: clock (or MM:SS / limit) + RTT ping + speed/pause pill + difficulty
    float rx = bar.x + bar.w - 14.0f;
    std::string clk = fmt_clock(state.sim_time);
    if (state.rules.match_time_limit_sec > 1.0f) clk += " / " + fmt_clock(state.rules.match_time_limit_sec);
    font.draw_text_right(clk, rx, cy - 7, 11, Color4::from_hex(0x0F172A), true);
    rx -= font.measure_text(clk, 11, true).x + 9.0f;

    std::string sp_tag = hud.paused ? tr("PAUSED", "ПАУЗА") : (std::to_string(hud.sim_speed) + "x");
    float spw = font.measure_text(sp_tag, 10, true).x + 14;
    ui.draw_solid_rect({rx - spw, cy - 10, spw, 20}, 10.0f,
                       hud.paused ? Color4::from_hex(0xFEF3C7, 0.95f) : Color4::from_hex(0xE0F2FE, 0.95f),
                       hud.paused ? Color4::from_hex(0xF59E0B, 0.75f) : Color4::from_hex(0x0284C7, 0.55f));
    font.draw_text_centered(sp_tag, rx - spw * 0.5f, cy, 10,
                            hud.paused ? Color4::from_hex(0x92400E) : Color4::from_hex(0x0369A1), true);
    rx -= spw + 7.0f;

    if (hud.lan_rtt_ms >= 0) {
        std::string rtt_s = std::to_string(hud.lan_rtt_ms) + tr(" ms", " мс");
        float rw = font.measure_text(rtt_s, 9, true).x + 12;
        Color4 rbg = hud.lan_rtt_ms < 60 ? Color4::from_hex(0xECFDF5, 0.94f)
                   : (hud.lan_rtt_ms < 150 ? Color4::from_hex(0xFEF3C7, 0.94f) : Color4::from_hex(0xFEE2E2, 0.94f));
        Color4 rfg = hud.lan_rtt_ms < 60 ? Color4::from_hex(0x065F46)
                   : (hud.lan_rtt_ms < 150 ? Color4::from_hex(0x92400E) : Color4::from_hex(0x991B1B));
        ui.draw_solid_rect({rx - rw, cy - 10, rw, 20}, 10.0f, rbg, rfg.with_alpha(0.45f));
        font.draw_text_centered(rtt_s, rx - rw * 0.5f, cy, 9, rfg, true);
        rx -= rw + 7.0f;
    }

    std::string dtag = std::string(tr("AI: ", "ИИ: ")) + difficulty_name(state.difficulty);
    float dw = font.measure_text(dtag, 10, true).x + 14;
    ui.draw_solid_rect({rx - dw, cy - 10, dw, 20}, 10.0f, {1, 1, 1, 0.72f}, Color4{0.80f, 0.85f, 0.91f, 0.55f});
    font.draw_text_centered(dtag, rx - dw * 0.5f, cy, 10, Color4::from_hex(0x475569), true);
}

void HudRenderer::draw_disconnected_banner(const GameState& state, HudState& hud,
                                           UiGlassRenderer& ui, FontRenderer& font,
                                           float view_w, Vec2 mouse, bool clicked,
                                           const net::LanHost& lan_host, HudAction& act) {
    if (!lan_host.is_running()) return;
    float y = 58.0f;
    for (const auto& n : state.nations) {
        if (!n.disconnected_human) continue;
        Rect bar{16.0f, y, 360.0f, 34.0f};
        blocked_rects_.push_back(bar);
        ui.draw_glass_panel(bar, 12.0f, {1.0f, 0.96f, 0.88f, 0.86f}, Color4::from_hex(0xF59E0B, 0.85f), 0.12f);
        std::string msg = "Игрок (" + n.name + ") отключился";
        font.draw_text(msg, bar.x + 12, bar.y + 9, 10, Color4::from_hex(0x92400E), true);
        if (ui.draw_button(font, {bar.x + bar.w - 112, bar.y + 6, 104, 22}, "Передать ИИ",
                           mouse, clicked, false, true, Color4::from_hex(0xF59E0B), 10)) {
            act.hand_disconnected_to_ai = true;
            act.hand_ai_nation_id = n.id;
        }
        y += 40.0f;
    }
}

void HudRenderer::draw_incoming_proposals(const GameState& state, HudState& hud,
                                          UiGlassRenderer& ui, FontRenderer& font,
                                          float view_w, Vec2 mouse, bool clicked, HudAction& act) {
    hud.preview_proposal_tiles.clear();
    if (hud.is_spectator || hud.player_nation == kNeutralNation) return;
    float y = 62.0f;
    int shown = 0;

    // War declaration alerts (against player OR against player's ally with Join War action)
    if (!hud.hud_vis || hud.hud_vis->war_alerts)
    for (auto it = state.diplomacy.war_alerts.rbegin(); it != state.diplomacy.war_alerts.rend(); ++it) {
        if (shown >= 3) break;
        const auto& wa = *it;
        if (hud.dismissed_war_alerts.count(wa.id) > 0) continue;
        bool against_me = (wa.defender == hud.player_nation);
        bool against_ally = (!against_me && wa.aggressor != hud.player_nation &&
                             state.diplomacy.are_allied(hud.player_nation, wa.defender) &&
                             !state.diplomacy.are_at_war(hud.player_nation, wa.aggressor));
        if (!against_me && !against_ally) continue;
        ++shown;

        const Nation* agg = state.find_nation(wa.aggressor);
        const Nation* def = state.find_nation(wa.defender);
        std::string agg_name = agg ? agg->name : ("#" + std::to_string(wa.aggressor));
        std::string def_name = def ? def->name : ("#" + std::to_string(wa.defender));
        Color4 agg_col = agg ? agg->color : Color4::from_hex(0xDC2626);

        Rect card{view_w - 332.0f, y, 318.0f, 88.0f};
        blocked_rects_.push_back(card);
        ui.draw_glass_panel(card, 14.0f, {1.0f, 0.94f, 0.94f, 0.92f}, Color4::from_hex(0xDC2626, 0.82f), 0.16f);

        // Distinctive red war emblem with vector crossed swords
        ui.draw_circle({card.x + 22.0f, card.y + 24.0f}, 14.0f, Color4::from_hex(0xDC2626), {1.0f, 1.0f, 1.0f, 0.95f});
        draw_war_alert_icon(ui, {card.x + 12.0f, card.y + 14.0f, 20.0f, 20.0f}, kIconMonoLight);

        ui.draw_circle({card.x + 48.0f, card.y + 16.0f}, 5.0f, agg_col, {1.0f, 1.0f, 1.0f, 0.9f});
        font.draw_text(against_me ? tr("WAR DECLARED!", "ОБЪЯВЛЕНА ВОЙНА!")
                                  : tr("ALLY UNDER ATTACK!", "АТАКА НА СОЮЗНИКА!"),
                       card.x + 58.0f, card.y + 8.0f, 10, Color4::from_hex(0x991B1B), true);
        std::string body = against_me
                         ? (agg_name + tr(" declared war on you!", " объявила вам войну!"))
                         : (agg_name + tr(" vs ally ", " против союзника ") + def_name);
        font.draw_text(body, card.x + 44.0f, card.y + 24.0f, 10, Color4::from_hex(0x0F172A), true);

        ui.draw_progress_bar({card.x + 12.0f, card.y + 44.0f, card.w - 24.0f, 4.0f},
                             clamp_val(wa.time_remaining / std::max(1.0f, wa.total_time), 0.0f, 1.0f),
                             Color4::from_hex(0xDC2626));

        if (against_ally) {
            if (ui.draw_button(font, {card.x + 12.0f, card.y + 55.0f, 162.0f, 24.0f},
                               tr("Join War (Support)", "Вступить в войну"), mouse, clicked, true, true,
                               Color4::from_hex(0xDC2626), 10)) {
                act.has_command = true;
                act.cmd.type = CommandType::DeclareWar;
                act.cmd.target_nation = wa.aggressor;
                act.cmd.third_nation = wa.defender;
                hud.dismissed_war_alerts.insert(wa.id);
            }
            if (ui.draw_button(font, {card.x + 182.0f, card.y + 55.0f, 124.0f, 24.0f},
                               tr("Dismiss", "Скрыть"), mouse, clicked, false, true,
                               Color4::from_hex(0x64748B), 10)) {
                hud.dismissed_war_alerts.insert(wa.id);
            }
        } else {
            if (ui.draw_button(font, {card.x + 12.0f, card.y + 55.0f, 142.0f, 24.0f},
                               tr("Diplomacy", "Дипломатия"), mouse, clicked, false, true,
                               Color4::from_hex(0x2563EB), 10)) {
                act.open_diplo_nation = true;
                act.open_diplo_nation_id = wa.aggressor;
                hud.dismissed_war_alerts.insert(wa.id);
            }
            if (ui.draw_button(font, {card.x + 162.0f, card.y + 55.0f, 144.0f, 24.0f},
                               tr("OK", "Понятно"), mouse, clicked, true, true,
                               Color4::from_hex(0x475569), 10)) {
                hud.dismissed_war_alerts.insert(wa.id);
            }
        }
        y += 96.0f;
    }

    if (!hud.hud_vis || hud.hud_vis->proposals)
    for (const auto& pr : state.diplomacy.proposals) {
        if (pr.to != hud.player_nation) continue;
        if (shown >= 3) break;
        ++shown;

        Rect card{view_w - 318.0f, y, 304.0f, 76.0f};
        blocked_rects_.push_back(card);
        bool is_ult = is_ultimatum_proposal(pr.type);
        bool is_terr = is_territory_proposal(pr.type) && !pr.tiles.empty();
        if (is_terr && card.contains(mouse)) {
            hud.preview_proposal_tiles = pr.tiles;
        }
        ui.draw_glass_panel(card, 14.0f,
                            is_ult ? Color4{1.0f, 0.94f, 0.92f, 0.84f} : Color4{0.96f, 0.985f, 1.0f, 0.82f},
                            is_ult ? Color4::from_hex(0xEF4444, 0.78f) : Color4{1, 1, 1, 0.92f}, 0.14f);

        Color4 fc = Color4::from_hex(0x3B82F6);
        if (const auto* fn = state.find_nation(pr.from)) fc = fn->color;
        ui.draw_circle({card.x + 16, card.y + 18}, 6.0f, fc, {1, 1, 1, 0.9f});
        font.draw_text(pr.summary, card.x + 28, card.y + 10, 10, Color4::from_hex(0x0F172A), true);

        ui.draw_progress_bar({card.x + 12, card.y + 33, card.w - 24, 4},
                             clamp_val(pr.expires_in / 45.0f, 0.0f, 1.0f),
                             is_ult ? Color4::from_hex(0xEF4444) : Color4::from_hex(0x2563EB));

        float btn_w = is_terr ? 104.0f : 134.0f;
        if (ui.draw_button(font, {card.x + 12, card.y + 44, btn_w, 24}, tr("Accept", "Принять"), mouse, clicked, true, true, Color4::from_hex(0x10B981), 10)) {
            act.has_command = true;
            act.cmd.type = CommandType::RespondProposal;
            act.cmd.proposal_id = pr.id;
            act.cmd.accept = true;
        }
        if (ui.draw_button(font, {card.x + 18 + btn_w, card.y + 44, btn_w, 24},
                           is_ult ? tr("Reject (War)", "Отклонить (война)") : tr("Reject", "Отклонить"),
                           mouse, clicked, false, true, Color4::from_hex(0xEF4444), 9)) {
            act.has_command = true;
            act.cmd.type = CommandType::RespondProposal;
            act.cmd.proposal_id = pr.id;
            act.cmd.accept = false;
        }
        if (is_terr) {
            if (ui.draw_button(font, {card.x + 24 + btn_w * 2, card.y + 44, 60.0f, 24},
                               tr("Map", "Карта"), mouse, clicked, false, true, Color4::from_hex(0x0284C7), 9)) {
                act.focus_tiles = true;
                act.focus_tile_list = pr.tiles;
            }
        }
        y += 84.0f;
    }

    // Active resource delivery obligations (ultimatums / peace indemnities) involving player
    for (const auto& ob : state.diplomacy.obligations) {
        if (ob.from != hud.player_nation && ob.to != hud.player_nation) continue;
        if (shown >= 4) break;
        ++shown;
        bool i_owe = (ob.from == hud.player_nation);
        TransferChannel ch = find_resource_transfer_channel(state, ob.from, ob.to);
        Rect card{view_w - 318.0f, y, 304.0f, 64.0f};
        blocked_rects_.push_back(card);
        ui.draw_glass_panel(card, 12.0f,
                            i_owe ? Color4{1.0f, 0.95f, 0.89f, 0.90f} : Color4{0.93f, 0.98f, 0.96f, 0.88f},
                            i_owe ? Color4::from_hex(0xD97706, 0.85f) : Color4::from_hex(0x10B981, 0.72f), 0.14f);
        font.draw_text(ob.label, card.x + 12.0f, card.y + 8.0f, 10, Color4::from_hex(0x0F172A), true);
        char tm[24];
        std::snprintf(tm, sizeof(tm), "%s", fmt_clock(ob.time_remaining).c_str());
        font.draw_text_right(tm, card.x + card.w - 10.0f, card.y + 8.0f, 10,
                             i_owe ? Color4::from_hex(0xB91C1C) : Color4::from_hex(0x065F46), true);
        ui.draw_progress_bar({card.x + 12.0f, card.y + 27.0f, card.w - 24.0f, 4.0f},
                             clamp_val(ob.time_remaining / std::max(1.0f, ob.total_time), 0.0f, 1.0f),
                             i_owe ? Color4::from_hex(0xEA580C) : Color4::from_hex(0x10B981));
        std::string hint;
        if (ch == TransferChannel::None) {
            hint = i_owe
                 ? tr("Build Cargo Plane/Ship or connect border!", "Нужен груз. самолёт/корабль или граница!")
                 : tr("Awaiting debtor delivery channel", "Ожидание канала доставки должника");
        } else {
            hint = std::string(tr("Channel: ", "Канал: ")) + transfer_channel_name(ch) +
                   tr(" (need Metal/Energy)", " (нужны ресурсы)");
        }
        font.draw_text(hint, card.x + 12.0f, card.y + 38.0f, 9,
                       ch == TransferChannel::None ? Color4::from_hex(0x9A3412) : Color4::from_hex(0x334155), true);
        y += 72.0f;
    }
}

void HudRenderer::draw_bottom_dock(const GameState& state, HudState& hud,
                                   UiGlassRenderer& ui, FontRenderer& font,
                                   float view_w, float view_h, Vec2 mouse, bool clicked,
                                   float zoom_val, HudAction& act) {
    // Full-width flush rectangular Liquid Glass bottom dock (top bar remains rounded)
    const float dock_h = 142.0f;
    Rect dock{0.0f, view_h - dock_h, view_w, dock_h};
    blocked_rects_.push_back(dock);
    ui.draw_glass_panel(dock, 0.0f, {0.965f, 0.985f, 1.0f, 0.78f}, {1.0f, 1.0f, 1.0f, 0.95f}, 0.0f);

    const float pad = 12.0f;
    const float left_w = std::floor((dock.w - pad * 4.0f) * 0.36f);
    const float center_w = std::floor((dock.w - pad * 4.0f) * 0.42f);
    const float right_w = dock.w - pad * 4.0f - left_w - center_w;

    const float lx = dock.x + pad;
    const float cx = lx + left_w + pad;
    const float rx = cx + center_w + pad;
    const float iy = dock.y + 10.0f;
    const float ih = dock.h - 20.0f;

    // Subtle vertical dividers
    ui.draw_solid_rect({cx - pad * 0.5f, iy + 6, 1.2f, ih - 12}, 0.6f, {0.15f, 0.23f, 0.35f, 0.14f});
    ui.draw_solid_rect({rx - pad * 0.5f, iy + 6, 1.2f, ih - 12}, 0.6f, {0.15f, 0.23f, 0.35f, 0.14f});

    // ===================== LEFT SECTION: Divisions OR Selected Fleet OR Hex + 3 Slots =====================
    if (hud.is_spectator) {
        const TileState* htile = (hud.selected_tile >= 0 && hud.selected_tile < static_cast<TileId>(state.tiles.size()))
                               ? &state.tiles[hud.selected_tile] : nullptr;
        font.draw_text(tr("Spectator Mode", "Режим наблюдателя"), lx + 4, iy + 4, 13, Color4::from_hex(0x0F172A), true);
        if (htile) {
            std::string own = tr("Neutral", "Нейтральный");
            if (const auto* nat = state.find_nation(htile->owner)) own = nat->name;
            char hb[128];
            std::snprintf(hb, sizeof(hb), tr("Hex #%d | %s | %s", "Гекс #%d • %s • %s"), htile->id, biome_name(htile->biome), own.c_str());
            font.draw_text(hb, lx + 4, iy + 28, 11, Color4::from_hex(0x334155));
            int bcnt = 0;
            for (const auto& sl : htile->slots) if (sl.type != BuildingType::None) ++bcnt;
            char bb[64];
            std::snprintf(bb, sizeof(bb), tr("Buildings: %d/3 | Capture: %.0f%%", "Построек: %d/3 • Захват: %.0f%%"), bcnt, htile->capture_progress * 100.0f);
            font.draw_text(bb, lx + 4, iy + 50, 10, Color4::from_hex(0x475569));
        } else {
            font.draw_text(tr("LMB on hex to inspect | MMB/WASD: camera", "Клик ЛКМ по гексу для осмотра • СКМ/WASD: камера"), lx + 4, iy + 32, 10, Color4::from_hex(0x475569));
        }
        font.draw_text_centered(tr("Spectator Mode — nation control disabled", "Режим наблюдателя — управление страной отключено"),
                                cx + center_w * 0.5f, iy + ih * 0.5f, 11, Color4::from_hex(0x64748B), true);
        float bh = 32.0f;
        if (ui.draw_button(font, {rx, iy + 2, right_w, bh}, tr("Diplomacy [F2]", "Дипломатия [F2]"), mouse, clicked, hud.show_diplomacy, true, Color4::from_hex(0x2563EB), 11)) {
            act.toggle_diplomacy = true;
        }
        float hw = (right_w - 6.0f) * 0.5f;
        if (ui.draw_button(font, {rx, iy + 40, hw, bh}, tr("Stats [F1]", "Стат. [F1]"), mouse, clicked, hud.show_stats, true, Color4::from_hex(0x0EA5E9), 10)) {
            act.toggle_stats = true;
        }
        if (ui.draw_button(font, {rx + hw + 6, iy + 40, hw, bh}, tr("Menu [F3]", "Меню [F3]"), mouse, clicked, hud.show_save_modal, true, Color4::from_hex(0x475569), 10)) {
            act.toggle_save_modal = true;
            act.refresh_saves = true;
        }
        float stepper_w = std::min(116.0f, right_w * 0.48f);
        float side_w = (right_w - stepper_w - 10.0f) * 0.5f;
        Rect p_btn{rx, iy + 78, side_w, 30};
        if (ui.draw_button(font, p_btn, hud.paused ? tr("Play", "Старт") : tr("Pause", "Пауза"), mouse, clicked, hud.paused, true, Color4::from_hex(0xF59E0B), 10)) {
            act.toggle_pause = true;
        }
        if (p_btn.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = p_btn;
            hud.tooltip_title = tr("Pause / Resume [Space / P]", "Пауза / Старт [Space / P]");
            hud.tooltip_cost.clear();
            hud.tooltip_desc = tr("Freeze or resume simulation.", "Приостановить или продолжить симуляцию.");
            hud.tooltip_reason.clear();
        }
        float sx = rx + side_w + 5.0f;
        float arrow_w = 26.0f;
        float mid_sp_w = std::max(36.0f, stepper_w - arrow_w * 2.0f - 4.0f);
        Rect sd_btn{sx, iy + 78, arrow_w, 30};
        bool can_down = hud.sim_speed > kSimSpeedSteps.front();
        if (ui.draw_button(font, sd_btn, "-", mouse, clicked, false, can_down, Color4::from_hex(0x0EA5E9), 12)) {
            act.speed_down = true;
        }
        if (sd_btn.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = sd_btn;
            hud.tooltip_title = tr("Decrease Speed [- / []", "Уменьшить скорость [- / []");
            hud.tooltip_cost = tr("Steps: 1x / 2x / 4x / 8x / 16x", "Шаги: 1x / 2x / 4x / 8x / 16x");
            hud.tooltip_desc = tr("Stops at 1x (no wraparound).", "Останавливается на 1x (без круга).");
            hud.tooltip_reason.clear();
        }
        char spdbuf[16];
        std::snprintf(spdbuf, sizeof(spdbuf), "%dx", hud.sim_speed);
        Rect sp_btn{sx + arrow_w + 2.0f, iy + 78, mid_sp_w, 30};
        if (ui.draw_button(font, sp_btn, spdbuf, mouse, clicked, hud.sim_speed > 1, true, Color4::from_hex(0x0EA5E9), 11)) {
            if (hud.sim_speed > 1) act.set_speed = 1;
            else act.speed_up = true;
        }
        if (sp_btn.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = sp_btn;
            hud.tooltip_title = tr("Simulation Speed", "Скорость времени");
            hud.tooltip_cost = tr("Modes: 1x / 2x / 4x / 8x / 16x (keys 1-5)", "Режимы: 1x / 2x / 4x / 8x / 16x (кл. 1-5)");
            hud.tooltip_desc = tr("Use - / + ([ / ]) to step; click here to reset to 1x.", "Клавиши - / + ([ / ]) — шаг; клик — сброс на 1x.");
            hud.tooltip_reason.clear();
        }
        Rect su_btn{sx + arrow_w + 2.0f + mid_sp_w + 2.0f, iy + 78, arrow_w, 30};
        bool can_up = hud.sim_speed < kSimSpeedSteps.back();
        if (ui.draw_button(font, su_btn, "+", mouse, clicked, false, can_up, Color4::from_hex(0x0EA5E9), 12)) {
            act.speed_up = true;
        }
        if (su_btn.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = su_btn;
            hud.tooltip_title = tr("Increase Speed [+ / ]]", "Увеличить скорость [+ / ]]");
            hud.tooltip_cost = tr("Steps: 1x / 2x / 4x / 8x / 16x", "Шаги: 1x / 2x / 4x / 8x / 16x");
            hud.tooltip_desc = tr("Stops at 16x (no wraparound).", "Останавливается на 16x (без круга).");
            hud.tooltip_reason.clear();
        }
        Rect v_btn{sx + stepper_w + 5.0f, iy + 78, side_w, 30};
        if (ui.draw_button(font, v_btn, zoom_val > 0.5f ? tr("3D [V]", "3D [V]") : tr("2D [V]", "2D [V]"), mouse, clicked, false, true, Color4::from_hex(0x2563EB), 10)) {
            act.toggle_3d2d = true;
        }
        if (v_btn.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = v_btn;
            hud.tooltip_title = tr("Toggle 3D / 2D View [V]", "Переключить вид 3D / 2D [V]");
            hud.tooltip_cost.clear();
            hud.tooltip_desc = tr("Switch between globe and flat tactical map.", "Переключение между глобусом и плоской картой.");
            hud.tooltip_reason.clear();
        }
        return;
    }

    int tot_l = 0, tot_h = 0;
    int valid_divs = 0;
    const Division* first_div = nullptr;
    for (DivisionId did : hud.selected_divisions) {
        if (const auto* d = state.find_division(did)) {
            if (d->is_empty()) continue;
            if (!first_div) first_div = d;
            tot_l += d->displayed_light();
            tot_h += d->displayed_heavy();
            ++valid_divs;
        }
    }

    std::vector<const NavalUnit*> sel_ships;
    for (NavalUnitId sid : hud.selected_ships) {
        const NavalUnit* sh = state.find_naval(sid);
        if (sh && sh->hp > 0.0f && sh->owner == hud.player_nation) sel_ships.push_back(sh);
    }

    const TileState* sel_tile = nullptr;
    const SupplyZone* local_z = nullptr;
    bool sel_is_coastal_water = false;
    if (hud.selected_tile >= 0 && hud.selected_tile < static_cast<TileId>(state.tiles.size())) {
        sel_tile = &state.tiles[hud.selected_tile];
        if (sel_tile->biome != Biome::Water) {
            local_z = state.find_zone(sel_tile->zone_id);
        } else {
            bool has_my_slot = false;
            for (const auto& sl : sel_tile->slots) {
                if (sl.type != BuildingType::None && sl.slot_owner == hud.player_nation) {
                    has_my_slot = true;
                    break;
                }
            }
            if (has_my_slot || state.is_water_adjacent_to_nation(sel_tile->id, hud.player_nation)) {
                sel_is_coastal_water = true;
                local_z = state.find_adjacent_owned_zone(sel_tile->id, hud.player_nation);
            }
        }
    }

    bool showing_divs = (valid_divs > 0 && !hud.inspect_tile_override);
    bool showing_ships = (!sel_ships.empty() && !hud.inspect_tile_override && !showing_divs);

    // Determine active own region strip (shown whenever player selects own hex, coastal mine water hex, or own division!)
    const SupplyZone* region_z = nullptr;
    if (sel_tile && local_z && (sel_tile->owner == hud.player_nation || sel_is_coastal_water)) {
        region_z = local_z;
    } else if (showing_divs && first_div && first_div->tile >= 0 && first_div->tile < static_cast<TileId>(state.tiles.size())) {
        const TileState& dt = state.tiles[first_div->tile];
        if (dt.owner == hud.player_nation) region_z = state.find_zone(dt.zone_id);
    }
    const bool show_region_bar = (region_z != nullptr);
    if (show_region_bar) {
        Rect rb{0.0f, dock.y - 36.0f, left_w + center_w + pad * 2.5f, 36.0f};
        blocked_rects_.push_back(rb);
        bool e_low = (region_z->energy_efficiency < 0.99f);
        Color4 rbg = e_low ? Color4::from_hex(0xFEF2F2, 0.94f)
                   : (region_z->is_isolated ? Color4::from_hex(0xFFFBEB, 0.94f)
                                            : Color4{0.96f, 0.99f, 1.0f, 0.92f});
        Color4 rbd = e_low ? Color4::from_hex(0xEF4444, 0.85f)
                   : (region_z->is_isolated ? Color4::from_hex(0xF59E0B, 0.82f)
                                            : Color4::from_hex(0x0EA5E9, 0.50f));
        ui.draw_glass_panel(rb, 0.0f, rbg, rbd, 0.0f);

        std::string badge = format_region_badge(*region_z, false);
        float bw = font.measure_text(badge, 10, true).x + 16.0f;
        Color4 bc = e_low ? Color4::from_hex(0xDC2626)
                  : (region_z->is_isolated ? Color4::from_hex(0xD97706) : Color4::from_hex(0x0284C7));
        ui.draw_solid_rect({rb.x + 10.0f, rb.y + 7.0f, bw, 22.0f}, 6.0f, bc, bc);
        font.draw_text_centered(badge, rb.x + 10.0f + bw * 0.5f, rb.y + 18.0f, 10, {1, 1, 1, 1}, true);

        float rx_i = rb.x + 18.0f + bw;
        char tc[96];
        std::snprintf(tc, sizeof(tc), tr("Hexes: %zu%s", "Гексов: %zu%s"), region_z->tiles.size(),
                      region_z->is_isolated ? tr("  |  Isolated pool!", "  •  Отдельный пул!") : tr("  |  Shared pool", "  •  Единый пул"));
        float tc_w = font.measure_text(tc, 10, true).x;

        // Local Raw indicator placed LEFT of Metal in a warm yellowish pill
        int r_pct = raw_processing_pct(region_z->raw_extracted_rate, region_z->factory_cap_rate);
        bool r_waste = (region_z->raw_extracted_rate > 0.1f && region_z->factory_cap_rate + 0.05f < region_z->raw_extracted_rate);
        char rawb[64];
        std::snprintf(rawb, sizeof(rawb), tr("Raw: %.1f/%.1f (%d%%)", "Сырьё: %.1f/%.1f (%d%%)"),
                      region_z->raw_extracted_rate, region_z->factory_cap_rate, r_pct);
        float raw_rw = std::max(132.0f, font.measure_text(rawb, 10, true).x + 12.0f);
        if (rx_i + raw_rw + 12.0f < rb.x + rb.w - tc_w - 12.0f) {
            Rect rr{rx_i, rb.y + 7.0f, raw_rw, 22.0f};
            ui.draw_solid_rect(rr, 7.0f,
                               r_waste ? Color4::from_hex(0xFEF08A, 0.94f) : Color4::from_hex(0xFEF9C3, 0.92f),
                               r_waste ? Color4::from_hex(0xD97706, 0.82f) : Color4::from_hex(0xEAB308, 0.78f));
            font.draw_text_centered(rawb, rr.x + rr.w * 0.5f, rr.y + 11.0f, 10,
                                    raw_status_color(region_z->raw_extracted_rate, region_z->factory_cap_rate), true);
            rx_i += raw_rw + 12.0f;
        }

        char mb[96];
        if (std::abs(region_z->inbound_metal_rate) > 0.05f) {
            std::snprintf(mb, sizeof(mb), tr("M: %.0f/%.0f (%+.1f/s, log %+.1f)", "М: %.0f/%.0f (%+.1f/с, лог %+.1f)"),
                          region_z->metal, region_z->metal_cap, region_z->metal_net_rate, region_z->inbound_metal_rate);
        } else {
            std::snprintf(mb, sizeof(mb), tr("M: %.0f/%.0f (%+.1f/s)", "М: %.0f/%.0f (%+.1f/с)"),
                          region_z->metal, region_z->metal_cap, region_z->metal_net_rate);
        }
        font.draw_text(mb, rx_i, rb.y + 10.0f, 11, Color4::from_hex(0x0F172A), true);
        rx_i += std::max(158.0f, font.measure_text(mb, 11, true).x + 14.0f);

        float r_enet = region_z->energy_prod_rate - region_z->energy_upkeep_rate;
        char eb[96];
        if (e_low) {
            std::snprintf(eb, sizeof(eb), tr("E: %.0f/%.0f (%+.1f/s) [%d%%]", "Э: %.0f/%.0f (%+.1f/с) [%d%%]"),
                          region_z->energy, region_z->energy_cap, r_enet,
                          static_cast<int>(std::round(region_z->energy_efficiency * 100.0f)));
        } else {
            std::snprintf(eb, sizeof(eb), tr("E: %.0f/%.0f (%+.1f/s)", "Э: %.0f/%.0f (%+.1f/с)"),
                          region_z->energy, region_z->energy_cap, r_enet);
        }
        font.draw_text(eb, rx_i, rb.y + 10.0f, 11,
                       e_low ? Color4::from_hex(0xB91C1C) : Color4::from_hex(0x065F46), true);

        font.draw_text_right(tc, rb.x + rb.w - 12.0f, rb.y + 11.0f, 10,
                             region_z->is_isolated ? Color4::from_hex(0x92400E) : Color4::from_hex(0x475569), true);

        if (rb.contains(mouse)) {
            hud.has_tooltip = true; hud.tooltip_anchor = rb;
            hud.tooltip_title = std::string(tr("Local Resources: ", "Раздельные ресурсы: ")) + format_region_badge(*region_z, false);
            char cb[112];
            std::snprintf(cb, sizeof(cb), tr("Raw: %.1f/s  |  Factories: %.1f/s  |  Processed: %d%%",
                                             "Сырьё: %.1f/с  •  Фабрики: %.1f/с  •  Перераб.: %d%%"),
                          region_z->raw_extracted_rate, region_z->factory_cap_rate, r_pct);
            hud.tooltip_cost = cb;
            hud.tooltip_desc = tr("Building and upkeep spend ONLY this region's pool (top bar shows total).",
                                  "Строительство и содержание тратят ресурсы ТОЛЬКО этого региона (сверху — сумма всех).");
            hud.tooltip_reason.clear();
        }
    }

    if (showing_divs) {
        float eff_s = tot_l + 2.0f * tot_h;
        float max_hex_eff = eff_s;
        for (DivisionId did : hud.selected_divisions) {
            if (const auto* d = state.find_division(did)) {
                if (!d->embarked && !d->is_empty() && d->tile >= 0) {
                    max_hex_eff = std::max(max_hex_eff, tile_stack_size(state, d->tile, d->owner));
                }
            }
        }
        float stack_val = std::max(eff_s, max_hex_eff);
        float pm = state.rules.doomstack_penalty_mult;
        bool penalized = (stack_val > kSoftStackCap && pm > 0.001f);

        char hdr[96];
        std::snprintf(hdr, sizeof(hdr), tr("Selected divisions: %d", "Выбрано дивизий: %d"), valid_divs);
        font.draw_text(hdr, lx + 4, iy + 2, 13, Color4::from_hex(0x0F172A), true);

        // Quick toggle to inspect the hex buildings under the division without losing selection!
        if (first_div && first_div->tile >= 0) {
            char hb[48];
            std::snprintf(hb, sizeof(hb), tr("Hex #%d (Buildings)", "Гекс #%d (Постройки)"), first_div->tile);
            Rect hbtn{lx + left_w - 154, iy, 150, 22};
            if (ui.draw_button(font, hbtn, hb, mouse, clicked, false, true, Color4::from_hex(0x475569), 9)) {
                hud.selected_tile = first_div->tile;
                hud.inspect_tile_override = true;
            }
        }

        char stats[144];
        if (max_hex_eff > eff_s + 0.5f) {
            std::snprintf(stats, sizeof(stats),
                          tr("Light: %d  |  Heavy: %d  |  Sel: %.0f  |  Hex: %.0f/60",
                             "Лёгкие: %d  •  Тяжёлые: %d  •  Выбр: %.0f  •  Гекс: %.0f/60"),
                          tot_l, tot_h, eff_s, max_hex_eff);
        } else {
            std::snprintf(stats, sizeof(stats),
                          tr("Light: %d  |  Heavy: %d  |  Size: %.0f/60",
                             "Лёгкие: %d  •  Тяжёлые: %d  •  Размер: %.0f/60"),
                          tot_l, tot_h, eff_s);
        }
        font.draw_text(stats, lx + 4, iy + 24, 10, Color4::from_hex(0x334155));

        Rect sbar{lx + 4, iy + 45, left_w - 14, 6};
        ui.draw_progress_bar(sbar, clamp_val(stack_val / kSoftStackCap, 0.0f, 1.0f),
                             penalized ? Color4::from_hex(0xDC2626) : Color4::from_hex(0x10B981));
        Rect pen_hit{lx + 2, iy + 41, left_w - 10, 30};
        if (penalized) {
            int atk_pct = static_cast<int>(std::round(stack_attack_efficiency_mult(stack_val, pm) * 100.0f));
            int dmg_add = static_cast<int>(std::round((stack_defense_vulnerability(stack_val, pm) - 1.0f) * 100.0f));
            int cap_pct = static_cast<int>(std::round(stack_capture_speed_mult(stack_val, pm) * 100.0f));
            int spd_pct = static_cast<int>(std::round(stack_move_speed_mult(stack_val, pm) * 100.0f));
            char pbuf[128];
            std::snprintf(pbuf, sizeof(pbuf),
                          tr("OVERSTACK: Atk %d%% | Dmg +%d%% | Cap %d%% | Spd %d%%",
                             "ПЕРЕГРУЗ: Атк %d%% • Потери +%d%% • Захв %d%% • Скор %d%%"),
                          atk_pct, dmg_add, cap_pct, spd_pct);
            font.draw_text(pbuf, lx + 4, iy + 55, 9, Color4::from_hex(0xDC2626), true);
            if (pen_hit.contains(mouse)) {
                hud.has_tooltip = true; hud.tooltip_anchor = sbar;
                hud.tooltip_title = tr("Hex Overstack Debuff (>60, capped)", "Дебаф скопления на гексе (>60, с потолком)");
                char cb[128];
                std::snprintf(cb, sizeof(cb), tr("Hex size: %.0f / 60 | No extra Energy upkeep", "Размер на гексе: %.0f / 60 • Без доп. Энергии"),
                              stack_val);
                hud.tooltip_cost = cb;
                char dbuf[192];
                std::snprintf(dbuf, sizeof(dbuf),
                              tr("Attack %d%%, incoming damage +%d%%, capture speed %d%%, move speed %d%% (capped). Energy upkeep is unaffected.",
                                 "Атака %d%%, получаемые потери +%d%%, захват %d%%, скорость %d%% (с потолком). Расход Энергии не увеличивается."),
                              atk_pct, dmg_add, cap_pct, spd_pct);
                hud.tooltip_desc = dbuf;
                hud.tooltip_reason.clear();
            }
        } else {
            font.draw_text(tr("RMB: move | Shift+RMB: queue | Alt+RMB: front | Ctrl+RMB: merge",
                              "ПКМ: ход • Shift+ПКМ: очередь • Alt+ПКМ: фронт • Ctrl+ПКМ: слить"),
                           lx + 4, iy + 55, 9, Color4::from_hex(0x64748B));
        }

        // STRICT: Air transport only available if division stands ON the exact Airport hex!
        const AirUnit* ready_tp = nullptr;
        if (first_div && first_div->tile >= 0) {
            for (const auto& a : state.air_units) {
                if (a.owner == hud.player_nation && a.type == AirUnitType::TransportPlane &&
                    a.state == AirState::Idle && a.embarked_div_id == 0 && a.home_tile == first_div->tile) {
                    const auto* az = state.find_zone(state.tiles[a.home_tile].zone_id);
                    if (az && az->energy >= kAirSortieEnergy) { ready_tp = &a; break; }
                }
            }
        }
        const NavalUnit* adj_ts = nullptr;
        if (first_div && first_div->tile >= 0 && state.tiles[first_div->tile].is_coastal) {
            for (const auto& sh : state.naval_units) {
                if (sh.owner == hud.player_nation && sh.hp > 0.0f &&
                    sh.type == NavalUnitType::TransportShip && sh.embarked_div_id == 0 &&
                    sh.current_tile >= 0 && find_edge_index(state.tiles[sh.current_tile], first_div->tile) >= 0) {
                    adj_ts = &sh; break;
                }
            }
        }

        float bx = lx + 4, by = iy + 78.0f;
        if (ui.draw_button(font, {bx, by, 88, 30}, tr("Comp [TAB]", "Состав [TAB]"), mouse, clicked, hud.show_comp_menu, true, Color4::from_hex(0x2563EB), 9)) {
            act.toggle_comp_menu = true;
        }
        bx += 93;
        if (valid_divs >= 2) {
            if (ui.draw_button(font, {bx, by, 62, 30}, tr("Merge", "Стянуть"), mouse, clicked, false, true, Color4::from_hex(0x0EA5E9), 9)) {
                act.quick_merge_selected = true;
            }
            bx += 67;
        }
        {
            bool d_armed = (hud.disband_confirm_armed && hud.disband_confirm_timer > 0.0f);
            Rect dbtn{bx, by, 80, 30};
            if (ui.draw_button(font, dbtn,
                               d_armed ? tr("Confirm?", "Точно?") : tr("Disband", "Распустить"),
                               mouse, clicked, d_armed, true, Color4::from_hex(0xDC2626), 9)) {
                if (d_armed) {
                    act.has_command = true;
                    act.cmd.type = CommandType::DisbandDivisions;
                    act.cmd.div_ids = hud.selected_divisions;
                    hud.disband_confirm_armed = false;
                    hud.disband_confirm_timer = 0.0f;
                } else {
                    hud.disband_confirm_armed = true;
                    hud.disband_confirm_single_id = 0;
                    hud.disband_confirm_timer = 3.5f;
                }
            }
            if (dbtn.contains(mouse)) {
                hud.has_tooltip = true; hud.tooltip_anchor = dbtn;
                hud.tooltip_title = tr("Disband Divisions [Delete]", "Распустить дивизии [Delete]");
                hud.tooltip_cost.clear();
                hud.tooltip_desc = tr("Permanently deletes selected divisions and frees Energy upkeep.",
                                      "Полностью удаляет выбранные дивизии и освобождает содержание Энергии.");
                hud.tooltip_reason.clear();
            }
            bx += 85;
        }
        if (ready_tp && first_div && bx + 92 <= lx + left_w) {
            Rect adb{bx, by, 96, 30};
            if (ui.draw_button(font, adb, "   Авиадесант", mouse, clicked, false, true, Color4::from_hex(0x1E242B), 9)) {
                act.enter_targeting = true;
                act.targeting_mode = TargetingMode::AirTransport;
                act.target_air_id = ready_tp->id;
                act.target_div_id = first_div->id;
            }
            draw_air_unit_icon(ui, AirUnitType::TransportPlane, {adb.x + 4, adb.y + 7, 15, 15}, kIconMonoDark);
            if (adb.contains(mouse)) {
                hud.has_tooltip = true; hud.tooltip_anchor = adb;
                hud.tooltip_title = "Воздушный десант";
                hud.tooltip_cost = "Вылет: 24Э";
                hud.tooltip_desc = "Дивизия на Аэропорте готова к погрузке. ЛКМ по целевой суше.";
            }
            bx += 101;
        }
        if (adj_ts && first_div && bx + 96 <= lx + left_w) {
            Rect sdb{bx, by, 102, 30};
            if (ui.draw_button(font, sdb, "   На корабль", mouse, clicked, true, true, Color4::from_hex(0x0284C7), 9)) {
                act.has_command = true;
                act.cmd.type = CommandType::EmbarkNaval;
                act.cmd.naval_id = adj_ts->id;
                act.cmd.div_ids = {first_div->id};
            }
            draw_naval_unit_icon(ui, NavalUnitType::TransportShip, {sdb.x + 4, sdb.y + 7, 15, 15}, kIconMonoLight);
            if (sdb.contains(mouse)) {
                hud.has_tooltip = true; hud.tooltip_anchor = sdb;
                hud.tooltip_title = "Погрузить на корабль";
                hud.tooltip_desc = "Немедленная посадка дивизии на соседний пустой десантный корабль.";
            }
        }
    } else if (showing_ships && sel_ships.size() == 1) {
        const NavalUnit* sel_ship = sel_ships.front();
        draw_naval_unit_icon(ui, sel_ship->type, {lx + 4, iy + 2, 32, 26}, kIconMonoDark);
        font.draw_text(naval_unit_name(sel_ship->type), lx + 42, iy + 4, 13, Color4::from_hex(0x0F172A), true);
        if (sel_ship->current_tile >= 0) {
            char wb[40];
            std::snprintf(wb, sizeof(wb), tr("Water #%d (Hex)", "Вода #%d (Гекс)"), sel_ship->current_tile);
            if (ui.draw_button(font, {lx + left_w - 208, iy + 2, 118, 22}, wb, mouse, clicked, false, true, Color4::from_hex(0x475569), 9)) {
                hud.selected_tile = sel_ship->current_tile;
                hud.inspect_tile_override = true;
            }
        }
        bool s_armed = (hud.disband_confirm_armed && hud.disband_confirm_timer > 0.0f);
        Rect sdbtn{lx + left_w - 86, iy + 2, 82, 22};
        if (ui.draw_button(font, sdbtn,
                           s_armed ? tr("Confirm?", "Точно?") : tr("Disband", "Распустить"),
                           mouse, clicked, s_armed, true, Color4::from_hex(0xDC2626), 9)) {
            if (s_armed) {
                act.has_command = true;
                act.cmd.type = CommandType::DisbandNaval;
                act.cmd.div_ids = {sel_ship->id};
                hud.disband_confirm_armed = false;
                hud.disband_confirm_timer = 0.0f;
            } else {
                hud.disband_confirm_armed = true;
                hud.disband_confirm_single_id = 0;
                hud.disband_confirm_timer = 3.5f;
            }
        }
        char hpb[48];
        std::snprintf(hpb, sizeof(hpb), "HP %.0f/%.0f", sel_ship->hp, sel_ship->max_hp);
        font.draw_text_right(hpb, lx + left_w - 94, iy + 6, 10, Color4::from_hex(0x475569), true);
        ui.draw_progress_bar({lx + 4, iy + 32, left_w - 10, 6}, sel_ship->hp / std::max(1.0f, sel_ship->max_hp), Color4::from_hex(0x0284C7));

        std::string st_line;
        if (sel_ship->supply_drop_tile >= 0) st_line = "Следует на сброс (55М/60Э) к берегу";
        else if (sel_ship->logistics_active && sel_ship->logistics_returning) {
            st_line = "Возврат в МП #" + std::to_string(sel_ship->home_tile) + " за грузом (без КД)";
        } else if (sel_ship->logistics_active) {
            char lb[96];
            std::snprintf(lb, sizeof(lb), "Морской рейс: %.0fМ/%.0fЭ -> МП #%d",
                          sel_ship->cargo_metal, sel_ship->cargo_energy, sel_ship->logistics_dest_port);
            st_line = lb;
        }
        else if (!sel_ship->path.empty()) st_line = "На курсе (" + std::to_string(sel_ship->path.size()) + " гекс. по воде)";
        else if (sel_ship->embarked_div_id != 0) {
            int pcnt = 0;
            if (const auto* ed = state.find_division(sel_ship->embarked_div_id)) pcnt = ed->displayed_total();
            st_line = "Десант на борту (" + std::to_string(pcnt) + ") — выберите берег высадки";
        }
        else st_line = "Ожидание у побережья (Shift+ЛКМ — выбрать флот)";
        font.draw_text(st_line, lx + 4, iy + 45, 10, Color4::from_hex(0x334155), true);

        if (sel_ship->type == NavalUnitType::TransportShip) {
            if (sel_ship->embarked_div_id != 0) {
                if (ui.draw_button(font, {lx + 4, iy + 74, 210, 32}, "Высадить на берег (ЛКМ)", mouse, clicked, true, true, Color4::from_hex(0xF59E0B), 11)) {
                    act.enter_targeting = true;
                    act.targeting_mode = TargetingMode::NavalTransport;
                    act.target_naval_id = sel_ship->id;
                    act.target_div_id = sel_ship->embarked_div_id;
                }
            } else {
                const Division* adj_div = nullptr;
                for (const auto& d : state.divisions) {
                    if (!d.embarked && d.owner == hud.player_nation && !d.is_empty() &&
                        d.tile >= 0 && find_edge_index(state.tiles[sel_ship->current_tile], d.tile) >= 0) {
                        adj_div = &d; break;
                    }
                }
                Rect ebtn{lx + 4, iy + 74, 152, 32};
                if (ui.draw_button(font, ebtn, "Погрузить дивизию", mouse, clicked, adj_div != nullptr, adj_div != nullptr, Color4::from_hex(0x059669), 10)) {
                    act.has_command = true;
                    act.cmd.type = CommandType::EmbarkNaval;
                    act.cmd.naval_id = sel_ship->id;
                    act.cmd.div_ids = {adj_div->id};
                }
                Rect lbtn{lx + 162, iy + 74, 166, 32};
                if (ui.draw_button(font, lbtn, "Погрузить и высадить", mouse, clicked, adj_div != nullptr, adj_div != nullptr, Color4::from_hex(0x0284C7), 10)) {
                    act.enter_targeting = true;
                    act.targeting_mode = TargetingMode::NavalTransport;
                    act.target_naval_id = sel_ship->id;
                    act.target_div_id = adj_div->id;
                }
                if ((ebtn.contains(mouse) || lbtn.contains(mouse)) && !adj_div) {
                    hud.has_tooltip = true; hud.tooltip_anchor = ebtn;
                    hud.tooltip_title = "Нет дивизии у борта";
                    hud.tooltip_desc = "Подведите дружественную дивизию к соседнему прибрежному гексу.";
                }
            }
        } else if (sel_ship->type == NavalUnitType::CargoShip) {
            const SupplyZone* ship_z = (sel_ship->home_tile >= 0 && sel_ship->home_tile < static_cast<TileId>(state.tiles.size()))
                                     ? state.find_zone(state.tiles[sel_ship->home_tile].zone_id) : nullptr;
            bool on_cd = (sel_ship->supply_drop_cooldown > 0.05f);
            bool has_res = (ship_z && ship_z->energy >= kNavalDropEnergyCost &&
                            (ship_z->metal + std::max(0.0f, ship_z->energy - kNavalDropEnergyCost)) >= 10.0f);
            bool can_drop = (!on_cd && has_res && sel_ship->supply_drop_tile < 0);
            char dlbl[48];
            if (on_cd) std::snprintf(dlbl, sizeof(dlbl), "Сброс КД %dс", static_cast<int>(std::ceil(sel_ship->supply_drop_cooldown)));
            else std::snprintf(dlbl, sizeof(dlbl), "Сброс на берег (55М/60Э)");
            Rect dbtn{lx + 4, iy + 74, 214, 32};
            if (ui.draw_button(font, dbtn, dlbl, mouse, clicked, can_drop, can_drop, Color4::from_hex(0x059669), 10)) {
                act.enter_targeting = true;
                act.targeting_mode = TargetingMode::NavalSupplyDrop;
                act.target_naval_id = sel_ship->id;
            }
            if (dbtn.contains(mouse)) {
                hud.has_tooltip = true; hud.tooltip_anchor = dbtn;
                hud.tooltip_title = "Морской сброс припасов";
                hud.tooltip_cost = "Вылет: 14Э • Груз: до 55М / 60Э • КД: 12с";
                hud.tooltip_desc = "Доставляет ресурсы на любой свой или союзный прибрежный гекс.";
                if (!can_drop) {
                    hud.tooltip_reason = on_cd ? ("Перезарядка: " + std::to_string(static_cast<int>(std::ceil(sel_ship->supply_drop_cooldown))) + "с")
                                       : (sel_ship->supply_drop_tile >= 0 ? "Уже выполняет рейс сброса" : "Недостаточно Энергии/Металла");
                }
            }
            font.draw_text("Сам возит груз между МП (без КД).", lx + 224, iy + 83, 9, Color4::from_hex(0x64748B));
        } else {
            font.draw_text("ПКМ по воде или берегу — проложить курс • Авто-огонь по врагам.", lx + 4, iy + 78, 10, Color4::from_hex(0x64748B));
        }
    } else if (showing_ships) {
        int wc = 0, cc = 0, tc = 0;
        float hp_sum = 0.0f, hp_max = 0.0f;
        const NavalUnit* loaded_ts = nullptr;
        const NavalUnit* empty_ts = nullptr;
        const NavalUnit* ready_cargo_ship = nullptr;
        const Division* empty_adj_div = nullptr;
        for (const NavalUnit* sh : sel_ships) {
            if (sh->type == NavalUnitType::Warship) ++wc;
            else if (sh->type == NavalUnitType::CargoShip) {
                ++cc;
                if (!ready_cargo_ship && sh->supply_drop_cooldown <= 0.05f && sh->supply_drop_tile < 0) {
                    ready_cargo_ship = sh;
                }
            }
            else {
                ++tc;
                if (sh->embarked_div_id != 0 && !loaded_ts) loaded_ts = sh;
                if (sh->embarked_div_id == 0 && !empty_ts) {
                    for (const auto& d : state.divisions) {
                        if (!d.embarked && d.owner == hud.player_nation && !d.is_empty() &&
                            d.tile >= 0 && find_edge_index(state.tiles[sh->current_tile], d.tile) >= 0) {
                            empty_ts = sh; empty_adj_div = &d; break;
                        }
                    }
                }
            }
            hp_sum += sh->hp;
            hp_max += sh->max_hp;
        }
        char hdr[96];
        std::snprintf(hdr, sizeof(hdr), "Выбрано кораблей: %zu", sel_ships.size());
        font.draw_text(hdr, lx + 4, iy + 2, 13, Color4::from_hex(0x0F172A), true);
        if (sel_ships.front()->current_tile >= 0) {
            char wb[40];
            std::snprintf(wb, sizeof(wb), tr("Water #%d (Hex)", "Вода #%d (Гекс)"), sel_ships.front()->current_tile);
            if (ui.draw_button(font, {lx + left_w - 208, iy, 118, 22}, wb, mouse, clicked, false, true, Color4::from_hex(0x475569), 9)) {
                hud.selected_tile = sel_ships.front()->current_tile;
                hud.inspect_tile_override = true;
            }
        }
        bool m_armed = (hud.disband_confirm_armed && hud.disband_confirm_timer > 0.0f);
        Rect mdbtn{lx + left_w - 86, iy, 82, 22};
        if (ui.draw_button(font, mdbtn,
                           m_armed ? tr("Confirm?", "Точно?") : tr("Disband", "Распустить"),
                           mouse, clicked, m_armed, true, Color4::from_hex(0xDC2626), 9)) {
            if (m_armed) {
                act.has_command = true;
                act.cmd.type = CommandType::DisbandNaval;
                act.cmd.div_ids = hud.selected_ships;
                hud.disband_confirm_armed = false;
                hud.disband_confirm_timer = 0.0f;
            } else {
                hud.disband_confirm_armed = true;
                hud.disband_confirm_single_id = 0;
                hud.disband_confirm_timer = 3.5f;
            }
        }
        char brk[128];
        std::snprintf(brk, sizeof(brk), "Боев.: %d  •  Груз.: %d  •  Десант.: %d  •  HP %.0f/%.0f", wc, cc, tc, hp_sum, hp_max);
        font.draw_text(brk, lx + 4, iy + 24, 10, Color4::from_hex(0x334155));
        ui.draw_progress_bar({lx + 4, iy + 43, left_w - 14, 6}, hp_sum / std::max(1.0f, hp_max), Color4::from_hex(0x0284C7));
        font.draw_text("ПКМ по воде или берегу — общий курс • Shift+ЛКМ / 2×ЛКМ — выбор", lx + 4, iy + 54, 9, Color4::from_hex(0x64748B));
        float fx = lx + 4;
        if (loaded_ts) {
            if (ui.draw_button(font, {fx, iy + 76, 152, 30}, "Высадить десант", mouse, clicked, true, true, Color4::from_hex(0xF59E0B), 10)) {
                act.enter_targeting = true;
                act.targeting_mode = TargetingMode::NavalTransport;
                act.target_naval_id = loaded_ts->id;
                act.target_div_id = loaded_ts->embarked_div_id;
            }
            fx += 158;
        }
        if (empty_ts && empty_adj_div) {
            if (ui.draw_button(font, {fx, iy + 76, 152, 30}, "Погрузить дивизию", mouse, clicked, true, true, Color4::from_hex(0x059669), 10)) {
                act.has_command = true;
                act.cmd.type = CommandType::EmbarkNaval;
                act.cmd.naval_id = empty_ts->id;
                act.cmd.div_ids = {empty_adj_div->id};
            }
            fx += 158;
        }
        if (ready_cargo_ship && fx + 150 <= lx + left_w) {
            if (ui.draw_button(font, {fx, iy + 76, 166, 30}, "Сброс на берег (55М/60Э)", mouse, clicked, true, true, Color4::from_hex(0x059669), 9)) {
                act.enter_targeting = true;
                act.targeting_mode = TargetingMode::NavalSupplyDrop;
                act.target_naval_id = ready_cargo_ship->id;
            }
        }
    } else if (sel_tile) {
        int tile_my_divs = 0;
        int tile_all_divs = 0;
        int tile_my_ships = 0;
        float tile_my_eff = 0.0f;
        for (const auto& d : state.divisions) {
            if (!d.embarked && d.tile == sel_tile->id && !d.is_empty()) {
                ++tile_all_divs;
                if (d.owner == hud.player_nation) {
                    ++tile_my_divs;
                    tile_my_eff += d.effective_size();
                }
            }
        }
        if (sel_tile->biome == Biome::Water) {
            for (const auto& sh : state.naval_units) {
                if (sh.hp > 0.0f && sh.owner == hud.player_nation && sh.current_tile == sel_tile->id) {
                    ++tile_my_ships;
                }
            }
        }
        float right_edge = lx + left_w - 2.0f;
        if (tile_my_ships > 0) {
            char fpb[36];
            std::snprintf(fpb, sizeof(fpb), tr("Fleet (%d)", "Флот (%d)"), tile_my_ships);
            Rect fb{right_edge - 82.0f, iy - 2.0f, 82.0f, 20.0f};
            if (ui.draw_button(font, fb, fpb, mouse, clicked, false, true, Color4::from_hex(0x0284C7), 9)) {
                act.select_tile_ships = true;
            }
            right_edge -= 88.0f;
        }
        if (tile_all_divs > 0) {
            Rect lb{right_edge - 50.0f, iy - 2.0f, 50.0f, 20.0f};
            char lbuf[24];
            std::snprintf(lbuf, sizeof(lbuf), "%s %d", tr("List", "Сп."), tile_all_divs);
            if (ui.draw_button(font, lb, lbuf, mouse, clicked,
                               hud.expanded_div_menu_tile == sel_tile->id, true,
                               tile_my_eff > kSoftStackCap ? Color4::from_hex(0xD97706) : Color4::from_hex(0x475569), 9)) {
                hud.expanded_div_menu_tile = (hud.expanded_div_menu_tile == sel_tile->id) ? kInvalidTile : sel_tile->id;
                hud.expanded_div_menu_scroll = 0;
            }
            right_edge -= 54.0f;
        }
        if (tile_my_divs > 0) {
            float pm = state.rules.doomstack_penalty_mult;
            bool over = (tile_my_eff > kSoftStackCap && pm > 0.001f);
            char dpb[36];
            std::snprintf(dpb, sizeof(dpb), over ? tr("Divs (%d)!", "Дивизии (%d)!") : tr("Divs (%d)", "Дивизии (%d)"), tile_my_divs);
            Rect db{right_edge - 88.0f, iy - 2.0f, 88.0f, 20.0f};
            if (ui.draw_button(font, db, dpb, mouse, clicked, false, true,
                               over ? Color4::from_hex(0xDC2626) : Color4::from_hex(0x2563EB), 9)) {
                act.select_tile_divisions = true;
            }
            if (over && db.contains(mouse)) {
                int atk_pct = static_cast<int>(std::round(stack_attack_efficiency_mult(tile_my_eff, pm) * 100.0f));
                int dmg_add = static_cast<int>(std::round((stack_defense_vulnerability(tile_my_eff, pm) - 1.0f) * 100.0f));
                int cap_pct = static_cast<int>(std::round(stack_capture_speed_mult(tile_my_eff, pm) * 100.0f));
                int spd_pct = static_cast<int>(std::round(stack_move_speed_mult(tile_my_eff, pm) * 100.0f));
                hud.has_tooltip = true; hud.tooltip_anchor = db;
                hud.tooltip_title = tr("Hex Overstack Debuff (>60, capped)", "Дебаф скопления на гексе (>60, с потолком)");
                char cb[96];
                std::snprintf(cb, sizeof(cb), tr("Hex force size: %.0f / 60", "Сила на гексе: %.0f / 60"), tile_my_eff);
                hud.tooltip_cost = cb;
                char dbuf[160];
                std::snprintf(dbuf, sizeof(dbuf), tr("Atk %d%% | Dmg +%d%% | Cap %d%% | Spd %d%% (no E pen.)",
                                                     "Атк %d%% • Потери +%d%% • Захв %d%% • Скор %d%% (без Э)"),
                              atk_pct, dmg_add, cap_pct, spd_pct);
                hud.tooltip_desc = dbuf;
                hud.tooltip_reason.clear();
            }
            right_edge -= 94.0f;
        }

        std::string right_lbl;
        Color4 right_col = Color4::from_hex(0x475569);
        if (sel_tile->stabilization_timer > 0.1f) {
            char sb[64];
            std::snprintf(sb, sizeof(sb), tr("CD: %.1fs", "КД: %.1fс"), sel_tile->stabilization_timer);
            right_lbl = sb;
            right_col = Color4::from_hex(0xB45309);
        } else if (local_z && (sel_tile->owner == hud.player_nation || sel_is_coastal_water)) {
            std::string rl = format_region_badge(*local_z, true);
            char zb[64];
            std::snprintf(zb, sizeof(zb), tr("%s: %.0fM %.0fE", "%s: %.0fМ %.0fЭ"), rl.c_str(), local_z->metal, local_z->energy);
            right_lbl = zb;
            right_col = local_z->is_isolated ? Color4::from_hex(0xB45309) : Color4::from_hex(0x475569);
        }
        float right_w_used = right_lbl.empty() ? 0.0f : (font.measure_text(right_lbl, 10, true).x + 8.0f);
        if (!right_lbl.empty()) {
            font.draw_text_right(right_lbl, right_edge, iy + 1, 10, right_col, true);
        }

        std::string hdr_str;
        {
            std::string dep_str;
            if (!sel_is_coastal_water && sel_tile->deposit != DepositRichness::Normal) {
                dep_str = std::string(" | ") + deposit_richness_short(sel_tile->deposit);
            }
            std::string own_part;
            if (sel_tile->biome != Biome::Water && sel_tile->owner != hud.player_nation) {
                const auto* nat = state.find_nation(sel_tile->owner);
                own_part = std::string(" | ") + (nat ? nat->name : std::string(tr("Neut.", "Нейтр.")));
            }
            char hbuf[160];
            if (sel_is_coastal_water) {
                std::snprintf(hbuf, sizeof(hbuf), tr("#%d | Water (coast)", "#%d | Вода (у берега)"), sel_tile->id);
            } else if (sel_tile->biome == Biome::Water) {
                std::snprintf(hbuf, sizeof(hbuf), tr("#%d | Ocean", "#%d | Океан"), sel_tile->id);
            } else {
                std::snprintf(hbuf, sizeof(hbuf), "#%d | %s%s%s%s",
                              sel_tile->id, biome_name(sel_tile->biome),
                              sel_tile->is_coastal ? tr(" (coast)", " (берег)") : "",
                              dep_str.c_str(), own_part.c_str());
            }
            hdr_str = hbuf;
            float max_hw = std::max(80.0f, (right_edge - right_w_used) - (lx + 2.0f));
            if (font.measure_text(hdr_str, 11, true).x > max_hw) {
                while (!hdr_str.empty() && font.measure_text(hdr_str + "...", 11, true).x > max_hw) {
                    while (!hdr_str.empty() && (static_cast<unsigned char>(hdr_str.back()) & 0xC0) == 0x80) hdr_str.pop_back();
                    if (!hdr_str.empty()) hdr_str.pop_back();
                }
                hdr_str += "...";
            }
        }
        font.draw_text(hdr_str, lx + 2, iy + 1, 11, Color4::from_hex(0x0F172A), true);

        // 3 Building Slot Cards with Vector Icons
        hud.selected_slot = clamp_val(hud.selected_slot, 0, kMaxBuildingSlots - 1);
        float gap = 8.0f;
        float sw = (left_w - gap * 2.0f) / 3.0f;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& sl = sel_tile->slots[s];
            Rect sr{lx + s * (sw + gap), iy + 22.0f, sw, ih - 22.0f};
            bool is_sel = (s == hud.selected_slot);
            ui.draw_solid_rect(sr, 11.0f,
                               is_sel ? Color4{1.0f, 1.0f, 1.0f, 0.90f} : Color4{0.94f, 0.97f, 1.0f, 0.56f},
                               is_sel ? Color4::from_hex(0x2563EB, 0.88f) : Color4{1.0f, 1.0f, 1.0f, 0.85f});
            if (clicked && sr.contains(mouse)) hud.selected_slot = s;

            draw_building_icon_ext(ui, state, hud, sl.type, {sr.x + 6, sr.y + 8, 28, 28}, kIconMonoDark, sl.type == BuildingType::None ? 0.34f : 1.0f);

            font.draw_text(state.get_slot_short_code(sl), sr.x + 38, sr.y + 8, 11, Color4::from_hex(0x0F172A), true);
            font.draw_text(std::string(tr("Slot ", "Сл. ")) + std::to_string(s + 1), sr.x + 38, sr.y + 23, 9, Color4::from_hex(0x64748B));
            if (sel_tile->owner == hud.player_nation && sl.operational && sl.auto_produce &&
                (sl.type == BuildingType::Barracks || sl.type == BuildingType::MilitaryFactory ||
                 sl.type == BuildingType::MissileSilo || sl.type == BuildingType::Airport ||
                 sl.type == BuildingType::Seaport)) {
                Rect apb{sr.x + sr.w - 40.0f, sr.y + 22.0f, 34.0f, 13.0f};
                ui.draw_solid_rect(apb, 4.0f, Color4::from_hex(0x059669, 0.90f), Color4{1, 1, 1, 0.8f});
                font.draw_text_centered("AUTO", apb.x + apb.w * 0.5f, apb.y + 6.5f, 7, {1, 1, 1, 1}, true);
            }

            if (sl.type != BuildingType::None && !sl.operational) {
                ui.draw_progress_bar({sr.x + 8, sr.y + 48, sr.w - 16, 6}, sl.build_progress, Color4::from_hex(0xF59E0B));
                font.draw_text(tr("Building...", "Стройка..."), sr.x + 8, sr.y + 60, 9, Color4::from_hex(0xB45309));
            } else if (sel_tile->owner == hud.player_nation && sl.operational &&
                       (sl.type == BuildingType::Barracks || sl.type == BuildingType::MilitaryFactory)) {
                bool is_bar = (sl.type == BuildingType::Barracks);
                bool is_heavy = !is_bar;
                int bcnt = 0;
                RecruitBlockReason br = check_recruit_on_tile(state, sel_tile->id, hud.player_nation, is_heavy, &bcnt);
                bool can_rec = (br == RecruitBlockReason::Ok);
                float dcost = state.effective_metal_cost(is_bar ? kLightDivMetalCost : kHeavyDivMetalCost);
                char blbl[32];
                std::snprintf(blbl, sizeof(blbl), is_bar ? tr("+16L %.0fM", "+16Л %.0fМ") : tr("+10H %.0fM", "+10Т %.0fМ"), dcost);
                Rect rbtn{sr.x + 6, sr.y + 42, sr.w - 12, 20};
                if (ui.draw_button(font, rbtn, blbl, mouse, clicked, can_rec, can_rec,
                                   is_heavy ? Color4::from_hex(0xD97706) : Color4::from_hex(0x2563EB), 8)) {
                    act.has_command = true;
                    act.cmd.type = CommandType::RecruitDivision;
                    act.cmd.tile = sel_tile->id;
                    act.cmd.sub_type = is_heavy ? 1 : 0;
                }
                if (rbtn.contains(mouse)) {
                    hud.has_tooltip = true; hud.tooltip_anchor = rbtn;
                    hud.tooltip_title = is_heavy ? tr("Recruit Heavy Here", "Нанять тяжёлых здесь") : tr("Recruit Light Here", "Нанять лёгких здесь");
                    char cb[96];
                    std::snprintf(cb, sizeof(cb), tr("Pool: %.0f/%.0f | Speed: x%.2f (%d)", "Пул: %.0f/%.0f • Скор.: x%.2f (%d)"),
                                  std::floor(sel_tile->recruit_pool), kTileRecruitPoolMax, recruit_speed_mult(bcnt), bcnt);
                    hud.tooltip_cost = cb;
                    hud.tooltip_desc = tr("Drains 16 manpower from this hex's shared pool. Use [R] for radius-2 field!",
                                          "Тратит 16 сил из общего пула гекса. Жмите [R] для поля радиуса 2!");
                    hud.tooltip_reason = can_rec ? "" : (br == RecruitBlockReason::LowManpower ? tr("Need 16 manpower", "Нужно 16 сил") : tr("Low Metal or busy", "Мало Металла или занято"));
                }
                if (ui.draw_button(font, {sr.x + 6, sr.y + 64, sr.w - 12, 18}, tr("Field [R]", "Поле [R]"),
                                   mouse, clicked,
                                   hud.recruit_mode == (is_heavy ? RecruitMode::Heavy : RecruitMode::Light),
                                   true, Color4::from_hex(0x0EA5E9), 8)) {
                    act.set_recruit_mode = is_heavy ? 3 : 2;
                }
                int tile_act = 0, tile_que = 0;
                for (const auto& o : state.recruit_orders) {
                    if (o.owner == hud.player_nation && o.tile == sel_tile->id && o.is_heavy == is_heavy) {
                        if (o.active) ++tile_act;
                        else ++tile_que;
                    }
                }
                char qb[48];
                if (tile_act > 0 || tile_que > 0) {
                    std::snprintf(qb, sizeof(qb), tr("P %.0f/%.0f | A:%d Q:%d", "П %.0f/%.0f • И:%d О:%d"),
                                  std::floor(sel_tile->recruit_pool), kTileRecruitPoolMax, tile_act, tile_que);
                } else {
                    std::snprintf(qb, sizeof(qb), tr("Pool %.0f/%.0f", "Пул %.0f/%.0f"),
                                  std::floor(sel_tile->recruit_pool), kTileRecruitPoolMax);
                }
                font.draw_text(qb, sr.x + 6, sr.y + 83, 8, Color4::from_hex(0x475569));
            } else if (sel_tile->owner == hud.player_nation && sl.operational && sl.type == BuildingType::MissileSilo) {
                float wcost = state.effective_metal_cost(kWarheadMetalCost);
                char wb[48];
                if (sl.nuke_cooldown > 0.1f) {
                    std::snprintf(wb, sizeof(wb), tr("N:%d CD:%ds", "ЯО:%d КД:%dс"), sl.warhead_count, static_cast<int>(std::ceil(sl.nuke_cooldown)));
                } else {
                    std::snprintf(wb, sizeof(wb), tr("Nukes: %d", "ЯО: %d"), sl.warhead_count);
                }
                font.draw_text(wb, sr.x + 8, sr.y + 40, 9, Color4::from_hex(0xB91C1C), true);
                if (sl.queue_count > 0) {
                    float wprog = clamp_val(sl.prod_timer / kWarheadBuildTime, 0.0f, 1.0f);
                    ui.draw_progress_bar({sr.x + 8, sr.y + 54, sr.w - 16, 5}, wprog, Color4::from_hex(0xDC2626));
                    char pb[32];
                    std::snprintf(pb, sizeof(pb), tr("Build %.0f%%", "Сборка %.0f%%"), wprog * 100.0f);
                    font.draw_text(pb, sr.x + 8, sr.y + 62, 9, Color4::from_hex(0x991B1B), true);
                } else if (!state.rules.nuke_launch_allowed()) {
                    font.draw_text(tr("Launch disabled", "Запуск отключён"), sr.x + 8, sr.y + 62, 9, Color4::from_hex(0x64748B), true);
                } else if (sl.warhead_count > 0) {
                    bool ready = (sl.nuke_cooldown <= 0.0f && local_z && local_z->energy >= kNukeLaunchEnergy);
                    char lb[32];
                    std::snprintf(lb, sizeof(lb), tr("FIRE (%.0fE)", "ПУСК (%.0fЭ)"), kNukeLaunchEnergy);
                    if (ui.draw_button(font, {sr.x + 6, sr.y + 60, sr.w - 12, 23}, lb, mouse, clicked, true,
                                       ready, Color4::from_hex(0xDC2626), 9)) {
                        act.enter_targeting = true;
                        act.targeting_mode = TargetingMode::LaunchNuke;
                        act.target_src_tile = sel_tile->id;
                        act.target_src_slot = s;
                    }
                } else {
                    char lb[32];
                    std::snprintf(lb, sizeof(lb), tr("+Nuke %.0fM", "+Заряд %.0fМ"), wcost);
                    if (ui.draw_button(font, {sr.x + 6, sr.y + 60, sr.w - 12, 23}, lb, mouse, clicked, false,
                                       local_z && local_z->metal >= wcost, Color4::from_hex(0xF59E0B), 9)) {
                        act.has_command = true;
                        act.cmd.type = CommandType::BuildWarhead;
                        act.cmd.tile = sel_tile->id;
                        act.cmd.slot = s;
                    }
                }
            } else if (sel_tile->owner == hud.player_nation && sl.operational && sl.type == BuildingType::Airport) {
                int f_cnt = 0, c_cnt = 0, t_cnt = 0;
                for (const auto& a : state.air_units) {
                    if (a.state == AirState::Destroyed || a.home_tile != sel_tile->id || a.home_slot != s) continue;
                    if (a.type == AirUnitType::FighterBomber) ++f_cnt;
                    else if (a.type == AirUnitType::CargoPlane) ++c_cnt;
                    else ++t_cnt;
                }
                char ab[64];
                std::snprintf(ab, sizeof(ab), tr("AP %d/5 (F%d C%d T%d)", "АП %d/5 (И%d Г%d Д%d)"), f_cnt + c_cnt + t_cnt, f_cnt, c_cnt, t_cnt);
                font.draw_text(ab, sr.x + 7, sr.y + 40, 8, Color4::from_hex(0x334155), true);
                float bw3 = (sr.w - 16.0f) / 3.0f;
                for (int i = 0; i < 3; ++i) {
                    auto at = static_cast<AirUnitType>(i);
                    float acost = state.effective_metal_cost(kAirMetalCost[i]);
                    bool can_b = state.count_air_at_slot(sel_tile->id, s) < 5 && local_z && local_z->metal >= acost;
                    Rect abtn{sr.x + 5.0f + i * (bw3 + 3.0f), sr.y + 58.0f, bw3, 27.0f};
                    bool ahov = abtn.contains(mouse);
                    ui.draw_solid_rect(abtn, 7.0f,
                                       can_b ? (ahov ? Color4{1, 1, 1, 0.96f} : Color4{0.96f, 0.98f, 1.0f, 0.80f})
                                             : Color4{0.90f, 0.92f, 0.95f, 0.44f},
                                       can_b && ahov ? kIconMonoDark.with_alpha(0.75f) : Color4{0.78f, 0.83f, 0.89f, 0.60f});
                    draw_air_unit_icon(ui, at, {abtn.x + 3.0f, abtn.y + 3.0f, abtn.w - 6.0f, abtn.h - 6.0f},
                                       kIconMonoDark, can_b ? 1.0f : 0.32f);
                    if (ahov) {
                        hud.has_tooltip = true;
                        hud.tooltip_anchor = abtn;
                        hud.tooltip_title = std::string("+ ") + air_unit_name(at);
                        char cb[80];
                        std::snprintf(cb, sizeof(cb), tr("Metal: %.0f  |  Upkeep: %.1fE/s", "Металл: %.0f  •  Содерж.: %.1fЭ/с"), acost, kAirEnergyUpkeep[i]);
                        hud.tooltip_cost = cb;
                        hud.tooltip_desc = (i == 0) ? tr("Launch via Airbase bar above", "Запуск через панель «Авиабаза» над слотом")
                                         : (i == 1 ? tr("Auto-logistics for enclaves", "Авто-логистика анклавов")
                                                   : tr("Airlift divisions via Airbase bar", "Переброска дивизий через «Авиабаза»"));
                        hud.tooltip_reason = can_b ? "" : tr("No slot or Metal", "Нет места или Металла");
                    }
                    if (clicked && ahov && can_b) {
                        act.has_command = true;
                        act.cmd.type = CommandType::BuildAirUnit;
                        act.cmd.tile = sel_tile->id;
                        act.cmd.slot = s;
                        act.cmd.sub_type = static_cast<uint8_t>(i);
                    }
                }
            } else if (sel_tile->owner == hud.player_nation && sl.operational && sl.type == BuildingType::Seaport) {
                char ab[24];
                std::snprintf(ab, sizeof(ab), tr("Dock %d/5", "Док %d/5"), state.count_naval_at_slot(sel_tile->id, s));
                font.draw_text(ab, sr.x + 8, sr.y + 40, 9, Color4::from_hex(0x475569));
                float bw3 = (sr.w - 16.0f) / 3.0f;
                for (int i = 0; i < 3; ++i) {
                    auto nt = static_cast<NavalUnitType>(i);
                    float ncost = state.effective_metal_cost(kNavalMetalCost[i]);
                    bool can_b = state.count_naval_at_slot(sel_tile->id, s) < 5 && local_z && local_z->metal >= ncost;
                    Rect nbtn{sr.x + 5.0f + i * (bw3 + 3.0f), sr.y + 56.0f, bw3, 27.0f};
                    bool nhov = nbtn.contains(mouse);
                    ui.draw_solid_rect(nbtn, 7.0f,
                                       can_b ? (nhov ? Color4{1, 1, 1, 0.96f} : Color4{0.96f, 0.98f, 1.0f, 0.78f})
                                             : Color4{0.90f, 0.92f, 0.95f, 0.44f},
                                       can_b && nhov ? kIconMonoDark.with_alpha(0.75f) : Color4{0.78f, 0.83f, 0.89f, 0.55f});
                    draw_naval_unit_icon(ui, nt, {nbtn.x + 3.0f, nbtn.y + 3.0f, nbtn.w - 6.0f, nbtn.h - 6.0f},
                                         kIconMonoDark, can_b ? 1.0f : 0.32f);
                    if (nhov) {
                        hud.has_tooltip = true;
                        hud.tooltip_anchor = nbtn;
                        hud.tooltip_title = naval_unit_name(nt);
                        char cb[80];
                        std::snprintf(cb, sizeof(cb), tr("Metal: %.0f  |  Upkeep: %.1fE/s", "Металл: %.0f  •  Содерж.: %.1fЭ/с"), ncost, kNavalEnergyUpkeep[i]);
                        hud.tooltip_cost = cb;
                        hud.tooltip_desc = (i == 0) ? tr("Warship (water only)", "Боевой корабль (вода)")
                                         : (i == 1 ? tr("Naval logistics", "Морская логистика")
                                                   : tr("Naval transport", "Морской десант"));
                        hud.tooltip_reason = can_b ? "" : tr("No slot or Metal", "Нет места или Металла");
                    }
                    if (clicked && nhov && can_b) {
                        act.has_command = true;
                        act.cmd.type = CommandType::BuildNavalUnit;
                        act.cmd.tile = sel_tile->id;
                        act.cmd.slot = s;
                        act.cmd.sub_type = static_cast<uint8_t>(i);
                    }
                }
            }

            // Minimal vector demolish trash button + inline 2-click confirmation
            bool can_demolish_slot = (sl.type != BuildingType::None) &&
                                     ((sel_tile->biome != Biome::Water && sel_tile->owner == hud.player_nation) ||
                                      (sel_tile->biome == Biome::Water && sl.slot_owner == hud.player_nation));
            if (can_demolish_slot &&
                (is_sel || sr.contains(mouse) || (hud.demolish_confirm_tile == sel_tile->id && hud.demolish_confirm_slot == s))) {
                bool armed = (hud.demolish_confirm_tile == sel_tile->id && hud.demolish_confirm_slot == s && hud.demolish_confirm_timer > 0.0f);
                if (armed) {
                    Rect cbtn{sr.x + sr.w - 58, sr.y + 4, 54, 18};
                    if (ui.draw_button(font, cbtn, tr("Remove?", "Снести?"), mouse, clicked, true, true, Color4::from_hex(0xDC2626), 9)) {
                        act.has_command = true;
                        act.cmd.type = CommandType::DemolishStructure;
                        act.cmd.tile = sel_tile->id;
                        act.cmd.slot = s;
                        hud.demolish_confirm_slot = -1;
                        hud.demolish_confirm_tile = kInvalidTile;
                        hud.demolish_confirm_timer = 0.0f;
                    }
                    if (cbtn.contains(mouse)) {
                        hud.has_tooltip = true;
                        hud.tooltip_anchor = cbtn;
                        hud.tooltip_title = std::string(tr("Demolish: ", "Снести: ")) + state.get_slot_display_name(sl);
                        char rb[64];
                        std::snprintf(rb, sizeof(rb), tr("Refund: +%.0f Metal (40%%)", "Возврат: +%.0f Металла (40%%)"), state.effective_metal_cost(state.get_building_metal_cost(sl.type)) * 0.4f);
                        hud.tooltip_cost = rb;
                        hud.tooltip_desc = tr("Click again or press Delete to confirm.", "Нажмите ещё раз или Delete для подтверждения.");
                    }
                } else {
                    Rect tbtn{sr.x + sr.w - 22, sr.y + 4, 18, 18};
                    bool thov = tbtn.contains(mouse);
                    ui.draw_solid_rect(tbtn, 5.0f,
                                       thov ? Color4::from_hex(0xFEE2E2, 0.96f) : Color4{1, 1, 1, 0.72f},
                                       thov ? Color4::from_hex(0xEF4444, 0.75f) : Color4{0.8f, 0.84f, 0.9f, 0.5f});
                    draw_trash_icon(ui, {tbtn.x + 2, tbtn.y + 2, 14, 14}, kIconMonoDark, thov ? 1.0f : 0.65f);
                    if (thov) {
                        hud.has_tooltip = true;
                        hud.tooltip_anchor = tbtn;
                        hud.tooltip_title = tr("Demolish Building [Delete]", "Снести постройку [Delete]");
                        char rb[64];
                        std::snprintf(rb, sizeof(rb), tr("Refund: +%.0f Metal (40%%)", "Возврат: +%.0f Металла (40%%)"), state.effective_metal_cost(state.get_building_metal_cost(sl.type)) * 0.4f);
                        hud.tooltip_cost = rb;
                        hud.tooltip_desc = tr("Click or Delete to arm confirmation.", "Клик или Delete — запрос подтверждения.");
                    }
                    if (clicked && thov) {
                        hud.demolish_confirm_tile = sel_tile->id;
                        hud.demolish_confirm_slot = s;
                        hud.demolish_confirm_timer = 3.5f;
                    }
                }
            }
        }

        // Floating contextual bars docked flush above bottom-left dock for active producer slots
        if (sel_tile->owner == hud.player_nation) {
            const auto& active_sl = sel_tile->slots[hud.selected_slot];
            auto send_autoprod = [&](bool enabled, uint8_t ut, uint8_t lim, float res) {
                act.has_command = true;
                act.cmd.type = CommandType::ConfigureAutoProd;
                act.cmd.tile = sel_tile->id;
                act.cmd.slot = hud.selected_slot;
                act.cmd.accept = enabled;
                act.cmd.sub_type = ut;
                act.cmd.anchor_div_id = lim;
                act.cmd.metal_amount = res;
            };
            if (active_sl.operational && active_sl.type == BuildingType::Airport) {
                float bar_h = 74.0f;
                float ctx_y = dock.y - (show_region_bar ? 36.0f + bar_h : bar_h);
                Rect ab{0.0f, ctx_y, left_w + pad * 1.5f, bar_h};
                blocked_rects_.push_back(ab);
                ui.draw_glass_panel(ab, 0.0f, {0.965f, 0.985f, 1.0f, 0.90f}, {1.0f, 1.0f, 1.0f, 0.95f}, 0.0f);

                int ready_f = 0, ready_t = 0, ready_c = 0;
                const AirUnit* pick_f = nullptr;
                const AirUnit* pick_t = nullptr;
                const AirUnit* pick_c = nullptr;
                float min_cd = 999.0f;
                float min_cargo_cd = 999.0f;
                for (const auto& a : state.air_units) {
                    if (a.state == AirState::Destroyed || a.home_tile != sel_tile->id || a.home_slot != hud.selected_slot) continue;
                    if (a.type == AirUnitType::FighterBomber) {
                        if (a.state == AirState::Idle && a.cooldown <= 0.0f) { ++ready_f; if (!pick_f) pick_f = &a; }
                        else if (a.state == AirState::Idle && a.cooldown < min_cd) min_cd = a.cooldown;
                    } else if (a.type == AirUnitType::TransportPlane) {
                        if (a.state == AirState::Idle && a.embarked_div_id == 0) { ++ready_t; if (!pick_t) pick_t = &a; }
                    } else {
                        if ((a.state == AirState::Idle || a.state == AirState::LogisticsActive) && a.cooldown <= 0.0f) {
                            ++ready_c; if (!pick_c) pick_c = &a;
                        } else if (a.cooldown > 0.0f && a.cooldown < min_cargo_cd) {
                            min_cargo_cd = a.cooldown;
                        }
                    }
                }
                // STRICT: airlift boards ONLY a friendly division standing on this EXACT Airport hex!
                const Division* lift_div = nullptr;
                for (const auto& d : state.divisions) {
                    if (d.owner == hud.player_nation && !d.embarked && !d.is_empty() && d.tile == sel_tile->id) {
                        lift_div = &d; break;
                    }
                }

                draw_building_icon(ui, BuildingType::Airport, {ab.x + 8, ab.y + 11, 20, 20}, kIconMonoDark);
                font.draw_text(tr("Airbase", "Авиабаза"), ab.x + 31, ab.y + 14, 10, Color4::from_hex(0x0F172A), true);

                bool has_e = (local_z && local_z->energy >= kAirSortieEnergy);
                bool can_strike = (pick_f != nullptr && has_e);
                char slbl[32];
                std::snprintf(slbl, sizeof(slbl), tr("   Strike (%d)", "   Удар (%d)"), ready_f);
                Rect sbtn{ab.x + 92, ab.y + 7, 104, 30};
                if (ui.draw_button(font, sbtn, slbl, mouse, clicked, can_strike, can_strike, Color4::from_hex(0xDC2626), 10)) {
                    act.enter_targeting = true;
                    act.targeting_mode = TargetingMode::AirStrike;
                    act.target_air_id = pick_f->id;
                    act.target_src_tile = sel_tile->id;
                    act.target_src_slot = hud.selected_slot;
                }
                draw_air_unit_icon(ui, AirUnitType::FighterBomber, {sbtn.x + 5, sbtn.y + 7, 15, 15},
                                   can_strike ? kIconMonoLight : kIconMonoDark, can_strike ? 1.0f : 0.35f);
                if (sbtn.contains(mouse)) {
                    hud.has_tooltip = true; hud.tooltip_anchor = sbtn;
                    hud.tooltip_title = tr("Launch Air Strike", "Запустить авиаудар");
                    hud.tooltip_cost = tr("Sortie: 24E | LMB on enemy", "Вылет: 24Э • ЛКМ по врагу");
                    hud.tooltip_desc = tr("Fighter-bomber strikes enemy divisions and returns to base.", "Штурмовик наносит удар по вражеским дивизиям и возвращается на базу.");
                    if (!can_strike) {
                        hud.tooltip_reason = !has_e ? tr("Need 24 Energy", "Нужно 24 Энергии")
                                           : (min_cd < 900.0f ? (std::string(tr("Cooldown: ", "Перезарядка: ")) + std::to_string(static_cast<int>(std::ceil(min_cd))) + tr("s", "с"))
                                                              : tr("Build a Fighter in this slot", "Постройте истребитель в слоте"));
                    }
                }

                bool can_drop = (pick_t != nullptr && lift_div != nullptr && has_e);
                char tlbl[32];
                std::snprintf(tlbl, sizeof(tlbl), tr("   Airlift (%d)", "   Десант (%d)"), ready_t);
                Rect tbtn{ab.x + 200, ab.y + 7, 108, 30};
                if (ui.draw_button(font, tbtn, tlbl, mouse, clicked, can_drop, can_drop, Color4::from_hex(0x2563EB), 10)) {
                    act.enter_targeting = true;
                    act.targeting_mode = TargetingMode::AirTransport;
                    act.target_air_id = pick_t->id;
                    act.target_div_id = lift_div->id;
                }
                draw_air_unit_icon(ui, AirUnitType::TransportPlane, {tbtn.x + 5, tbtn.y + 7, 15, 15},
                                   can_drop ? kIconMonoLight : kIconMonoDark, can_drop ? 1.0f : 0.35f);
                if (tbtn.contains(mouse)) {
                    hud.has_tooltip = true; hud.tooltip_anchor = tbtn;
                    hud.tooltip_title = tr("Airborne Drop", "Воздушный десант");
                    hud.tooltip_cost = tr("Sortie: 24E | LMB on land", "Вылет: 24Э • ЛКМ по суше");
                    hud.tooltip_desc = tr("Carries a division standing on this exact Airport hex.", "Перебрасывает дивизию, стоящую прямо на этом гексе Аэропорта.");
                    if (!can_drop) {
                        hud.tooltip_reason = !has_e ? tr("Need 24 Energy", "Нужно 24 Энергии")
                                           : (!pick_t ? tr("Build a Transport Plane", "Постройте десантный самолёт")
                                                      : tr("Move a division onto this Airport hex", "Подведите дивизию на гекс Аэропорта"));
                    }
                }

                bool has_drop_res = (local_z && local_z->energy >= kAirdropEnergyCost &&
                                     (local_z->metal + std::max(0.0f, local_z->energy - kAirdropEnergyCost)) >= 10.0f);
                bool can_supply_drop = (pick_c != nullptr && has_drop_res);
                char clbl[36];
                if (!pick_c && min_cargo_cd < 900.0f) {
                    std::snprintf(clbl, sizeof(clbl), tr("   CD %ds", "   КД %dс"), static_cast<int>(std::ceil(min_cargo_cd)));
                } else {
                    std::snprintf(clbl, sizeof(clbl), tr("   Drop (%d)", "   Сброс (%d)"), ready_c);
                }
                Rect cbtn{ab.x + 312, ab.y + 7, std::max(96.0f, ab.w - 320.0f), 30};
                if (ui.draw_button(font, cbtn, clbl, mouse, clicked, can_supply_drop, can_supply_drop, Color4::from_hex(0x059669), 10)) {
                    act.enter_targeting = true;
                    act.targeting_mode = TargetingMode::AirSupplyDrop;
                    act.target_air_id = pick_c->id;
                    act.target_src_tile = sel_tile->id;
                    act.target_src_slot = hud.selected_slot;
                }
                draw_air_unit_icon(ui, AirUnitType::CargoPlane, {cbtn.x + 5, cbtn.y + 7, 15, 15},
                                   can_supply_drop ? kIconMonoLight : kIconMonoDark, can_supply_drop ? 1.0f : 0.35f);
                if (cbtn.contains(mouse)) {
                    hud.has_tooltip = true; hud.tooltip_anchor = cbtn;
                    hud.tooltip_title = tr("Cargo Delivery / Airdrop", "Доставка / авиасброс ресурсов");
                    hud.tooltip_cost = tr("Sortie: 18E | Reload CD: 14s", "Вылет: 18Э • КД погрузки: 14с");
                    hud.tooltip_desc = tr("Off-airport: up to 35M/40E. To another Airport: up to 95M/110E.", "Вне АП: до 35М/40Э. В другой АП региона: до 95М/110Э.");
                    if (!can_supply_drop) {
                        hud.tooltip_reason = !pick_c
                                           ? (min_cargo_cd < 900.0f
                                                  ? (std::string(tr("Reloading: ", "Перезарядка: ")) + std::to_string(static_cast<int>(std::ceil(min_cargo_cd))) + tr("s", "с"))
                                                  : tr("Need a ready Cargo Plane", "Нужен готовый грузовой самолёт"))
                                           : tr("Not enough Energy/Metal", "Недостаточно Энергии/Металла");
                    }
                }

                // Row 2: Airport Auto-Production Controls
                float ry2 = ab.y + 42.0f;
                if (ui.draw_button(font, {ab.x + 8.0f, ry2, 82.0f, 24.0f},
                                   active_sl.auto_produce ? tr("Auto: ON", "Авто: ВКЛ") : tr("Auto: OFF", "Авто: ВЫКЛ"),
                                   mouse, clicked, active_sl.auto_produce, true,
                                   active_sl.auto_produce ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 9)) {
                    send_autoprod(!active_sl.auto_produce, active_sl.auto_unit_type, active_sl.auto_limit, active_sl.auto_metal_reserve);
                }
                float ux = ab.x + 96.0f;
                for (uint8_t i = 0; i < 3; ++i) {
                    Rect ub{ux + i * 28.0f, ry2, 25.0f, 24.0f};
                    bool sel_u = (active_sl.auto_unit_type == i);
                    ui.draw_solid_rect(ub, 6.0f, sel_u ? Color4::from_hex(0x1E293B, 0.92f) : Color4{1, 1, 1, 0.80f},
                                       sel_u ? Color4::from_hex(0x0EA5E9) : Color4::from_hex(0xCBD5E1));
                    draw_air_unit_icon(ui, static_cast<AirUnitType>(i), {ub.x + 4, ub.y + 4, 17, 16},
                                       sel_u ? kIconMonoLight : kIconMonoDark);
                    if (clicked && ub.contains(mouse)) {
                        send_autoprod(active_sl.auto_produce, i, active_sl.auto_limit, active_sl.auto_metal_reserve);
                    }
                }
                uint8_t cur_cap = (active_sl.auto_limit == 0 || active_sl.auto_limit > 5) ? 5 : active_sl.auto_limit;
                char capb[28];
                std::snprintf(capb, sizeof(capb), tr("Cap: %u/5", "Лим: %u/5"), cur_cap);
                if (ui.draw_button(font, {ab.x + 184.0f, ry2, 68.0f, 24.0f}, capb, mouse, clicked, false, true, Color4::from_hex(0x0284C7), 9)) {
                    uint8_t ncap = static_cast<uint8_t>((cur_cap % 5) + 1);
                    send_autoprod(active_sl.auto_produce, active_sl.auto_unit_type, ncap, active_sl.auto_metal_reserve);
                }
                char resb[36];
                std::snprintf(resb, sizeof(resb), tr("Keep: %.0fM", "Рез: %.0fМ"), active_sl.auto_metal_reserve);
                if (ui.draw_button(font, {ab.x + 258.0f, ry2, std::max(84.0f, ab.w - 266.0f), 24.0f}, resb, mouse, clicked, false, true, Color4::from_hex(0x475569), 9)) {
                    float nr = (active_sl.auto_metal_reserve < 50.0f) ? 100.0f : (active_sl.auto_metal_reserve < 200.0f ? 250.0f : 0.0f);
                    send_autoprod(active_sl.auto_produce, active_sl.auto_unit_type, active_sl.auto_limit, nr);
                }
            } else if (active_sl.operational && active_sl.type == BuildingType::Seaport) {
                std::vector<const NavalUnit*> dock_ships;
                for (const auto& sh : state.naval_units) {
                    if (sh.hp > 0.0f && sh.owner == hud.player_nation &&
                        sh.home_tile == sel_tile->id && sh.home_slot == hud.selected_slot) {
                        dock_ships.push_back(&sh);
                    }
                }
                float bar_h = dock_ships.empty() ? 38.0f : 74.0f;
                float ctx_y = dock.y - (show_region_bar ? 36.0f + bar_h : bar_h);
                Rect sb{0.0f, ctx_y, left_w + pad * 1.5f, bar_h};
                blocked_rects_.push_back(sb);
                ui.draw_glass_panel(sb, 0.0f, {0.965f, 0.985f, 1.0f, 0.90f}, {1.0f, 1.0f, 1.0f, 0.95f}, 0.0f);
                float ry2 = sb.y + 7.0f;
                if (!dock_ships.empty()) {
                    draw_building_icon(ui, BuildingType::Seaport, {sb.x + 10, sb.y + 11, 22, 22}, kIconMonoDark);
                    font.draw_text(tr("Fleet:", "Флот:"), sb.x + 36, sb.y + 14, 11, Color4::from_hex(0x0F172A), true);
                    float sx = sb.x + 78.0f;
                    for (size_t i = 0; i < std::min<size_t>(5, dock_ships.size()); ++i) {
                        const NavalUnit* sh = dock_ships[i];
                        Rect cb{sx, sb.y + 7, 56, 30};
                        if (cb.x + cb.w > sb.x + sb.w - 8.0f) break;
                        bool chov = cb.contains(mouse);
                        ui.draw_solid_rect(cb, 8.0f, chov ? Color4{1, 1, 1, 0.98f} : Color4{0.94f, 0.97f, 1.0f, 0.82f},
                                           chov ? Color4::from_hex(0x0284C7) : Color4::from_hex(0xCBD5E1, 0.7f));
                        draw_naval_unit_icon(ui, sh->type, {cb.x + 5, cb.y + 6, 22, 18}, kIconMonoDark);
                        char idb[16];
                        std::snprintf(idb, sizeof(idb), "#%u", sh->id);
                        font.draw_text(idb, cb.x + 29, cb.y + 9, 9, Color4::from_hex(0x1E293B), true);
                        if (chov) {
                            hud.has_tooltip = true; hud.tooltip_anchor = cb;
                            hud.tooltip_title = naval_unit_name(sh->type);
                            hud.tooltip_desc = tr("Click to select ship and order RMB on water.", "Клик — выбрать корабль и задать курс ПКМ по воде.");
                        }
                        if (clicked && chov) {
                            act.select_ship = true;
                            act.select_ship_id = sh->id;
                        }
                        sx += 62.0f;
                    }
                    ry2 = sb.y + 42.0f;
                }
                if (ui.draw_button(font, {sb.x + 8.0f, ry2, 82.0f, 24.0f},
                                   active_sl.auto_produce ? tr("Auto: ON", "Авто: ВКЛ") : tr("Auto: OFF", "Авто: ВЫКЛ"),
                                   mouse, clicked, active_sl.auto_produce, true,
                                   active_sl.auto_produce ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 9)) {
                    send_autoprod(!active_sl.auto_produce, active_sl.auto_unit_type, active_sl.auto_limit, active_sl.auto_metal_reserve);
                }
                float ux = sb.x + 96.0f;
                for (uint8_t i = 0; i < 3; ++i) {
                    Rect ub{ux + i * 28.0f, ry2, 25.0f, 24.0f};
                    bool sel_u = (active_sl.auto_unit_type == i);
                    ui.draw_solid_rect(ub, 6.0f, sel_u ? Color4::from_hex(0x1E293B, 0.92f) : Color4{1, 1, 1, 0.80f},
                                       sel_u ? Color4::from_hex(0x0EA5E9) : Color4::from_hex(0xCBD5E1));
                    draw_naval_unit_icon(ui, static_cast<NavalUnitType>(i), {ub.x + 3, ub.y + 4, 19, 16},
                                         sel_u ? kIconMonoLight : kIconMonoDark);
                    if (clicked && ub.contains(mouse)) {
                        send_autoprod(active_sl.auto_produce, i, active_sl.auto_limit, active_sl.auto_metal_reserve);
                    }
                }
                uint8_t cur_cap = (active_sl.auto_limit == 0 || active_sl.auto_limit > 5) ? 5 : active_sl.auto_limit;
                char capb[28];
                std::snprintf(capb, sizeof(capb), tr("Cap: %u/5", "Лим: %u/5"), cur_cap);
                if (ui.draw_button(font, {sb.x + 184.0f, ry2, 68.0f, 24.0f}, capb, mouse, clicked, false, true, Color4::from_hex(0x0284C7), 9)) {
                    uint8_t ncap = static_cast<uint8_t>((cur_cap % 5) + 1);
                    send_autoprod(active_sl.auto_produce, active_sl.auto_unit_type, ncap, active_sl.auto_metal_reserve);
                }
                char resb[36];
                std::snprintf(resb, sizeof(resb), tr("Keep: %.0fM", "Рез: %.0fМ"), active_sl.auto_metal_reserve);
                if (ui.draw_button(font, {sb.x + 258.0f, ry2, std::max(84.0f, sb.w - 266.0f), 24.0f}, resb, mouse, clicked, false, true, Color4::from_hex(0x475569), 9)) {
                    float nr = (active_sl.auto_metal_reserve < 50.0f) ? 100.0f : (active_sl.auto_metal_reserve < 200.0f ? 250.0f : 0.0f);
                    send_autoprod(active_sl.auto_produce, active_sl.auto_unit_type, active_sl.auto_limit, nr);
                }
            } else if (active_sl.operational &&
                       (active_sl.type == BuildingType::Barracks ||
                        active_sl.type == BuildingType::MilitaryFactory ||
                        active_sl.type == BuildingType::MissileSilo)) {
                bool is_silo = (active_sl.type == BuildingType::MissileSilo);
                float bar_h = 36.0f;
                float ctx_y = dock.y - (show_region_bar ? 36.0f + bar_h : bar_h);
                Rect ap{0.0f, ctx_y, left_w + pad * 1.5f, bar_h};
                blocked_rects_.push_back(ap);
                ui.draw_glass_panel(ap, 0.0f, {0.965f, 0.985f, 1.0f, 0.90f}, {1.0f, 1.0f, 1.0f, 0.95f}, 0.0f);
                draw_building_icon(ui, active_sl.type, {ap.x + 8, ap.y + 9, 18, 18}, kIconMonoDark);
                if (ui.draw_button(font, {ap.x + 32.0f, ap.y + 6.0f, 118.0f, 24.0f},
                                   active_sl.auto_produce ? tr("Auto-Prod: ON", "Автопроизв.: ВКЛ")
                                                          : tr("Auto-Prod: OFF", "Автопроизв.: ВЫКЛ"),
                                   mouse, clicked, active_sl.auto_produce, true,
                                   active_sl.auto_produce ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 9)) {
                    send_autoprod(!active_sl.auto_produce, active_sl.auto_unit_type, active_sl.auto_limit, active_sl.auto_metal_reserve);
                }
                char capb[36];
                if (active_sl.auto_limit == 0) std::snprintf(capb, sizeof(capb), "%s", tr("Limit: ∞", "Лимит: ∞"));
                else std::snprintf(capb, sizeof(capb), tr("Limit: %u", "Лимит: %u"), active_sl.auto_limit);
                if (ui.draw_button(font, {ap.x + 156.0f, ap.y + 6.0f, 92.0f, 24.0f}, capb, mouse, clicked, false, true, Color4::from_hex(0x0284C7), 9)) {
                    uint8_t next_lim = 0;
                    if (is_silo) {
                        next_lim = (active_sl.auto_limit == 0) ? 1 : (active_sl.auto_limit == 1 ? 2 : (active_sl.auto_limit == 2 ? 3 : (active_sl.auto_limit == 3 ? 5 : 0)));
                    } else {
                        next_lim = (active_sl.auto_limit == 0) ? 2 : (active_sl.auto_limit == 2 ? 5 : (active_sl.auto_limit == 5 ? 10 : 0));
                    }
                    send_autoprod(active_sl.auto_produce, active_sl.auto_unit_type, next_lim, active_sl.auto_metal_reserve);
                }
                char resb[40];
                std::snprintf(resb, sizeof(resb), tr("Reserve: %.0fM", "Резерв: %.0fМ"), active_sl.auto_metal_reserve);
                if (ui.draw_button(font, {ap.x + 254.0f, ap.y + 6.0f, std::max(98.0f, ap.w - 262.0f), 24.0f}, resb, mouse, clicked, false, true, Color4::from_hex(0x475569), 9)) {
                    float nr = (active_sl.auto_metal_reserve < 50.0f) ? 100.0f
                             : (active_sl.auto_metal_reserve < 200.0f ? 250.0f
                             : (active_sl.auto_metal_reserve < 400.0f ? 500.0f : 0.0f));
                    send_autoprod(active_sl.auto_produce, active_sl.auto_unit_type, active_sl.auto_limit, nr);
                }
            }
        }
    } else {
        font.draw_text(tr("No hex or unit selected", "Гекс или юнит не выбран"), lx + 4, iy + 6, 13, Color4::from_hex(0x0F172A), true);
        auto draw_key = [&](float kx, float ky, const char* k, const char* desc) {
            float kw = font.measure_text(k, 9, true).x + 12.0f;
            ui.draw_solid_rect({kx, ky, kw, 19}, 5.0f, Color4{1, 1, 1, 0.82f}, Color4::from_hex(0xCBD5E1, 0.78f));
            font.draw_text_centered(k, kx + kw * 0.5f, ky + 9.5f, 9, Color4::from_hex(0x1E293B), true);
            font.draw_text(desc, kx + kw + 6.0f, ky + 3.5f, 10, Color4::from_hex(0x475569));
        };
        float col2 = lx + left_w * 0.52f;
        draw_key(lx + 4, iy + 32, tr("LMB", "ЛКМ"), tr("select / box", "выбор / рамка"));
        draw_key(col2, iy + 32, tr("RMB", "ПКМ"), tr("order / course", "приказ / курс"));
        draw_key(lx + 4, iy + 58, tr("Shift+RMB", "Shift+ПКМ"), tr("waypoints", "маршрут"));
        draw_key(col2, iy + 58, tr("Alt+RMB", "Alt+ПКМ"), tr("frontline", "линия фронта"));
        draw_key(lx + 4, iy + 84, "- / +", tr("speed (1-5)", "скорость (1-5)"));
        draw_key(col2, iy + 84, "F1 / F2 / F5", tr("stats / diplo / save", "стат. / дипл. / сохр."));
    }

    // ===================== CENTER SECTION: Vanilla + Custom Mod Building Icons =====================
    if (region_z != nullptr) {
        std::string rlbl = format_region_badge(*region_z, false);
        char chdr[96];
        std::snprintf(chdr, sizeof(chdr), tr("Build | %s (%.0fM)", "Строительство | %s (%.0fМ)"),
                      rlbl.c_str(), region_z->metal);
        font.draw_text(chdr, cx + 2, iy, 11, Color4::from_hex(0x0F172A), true);
    } else {
        font.draw_text(tr("Build (auto-select slot)", "Строительство (автовыбор слота)"), cx + 2, iy, 11, Color4::from_hex(0x334155), true);
    }

    bool owned_by_me = (sel_tile && sel_tile->biome != Biome::Water && sel_tile->owner == hud.player_nation);
    bool water_mine_tile = (sel_tile && state.is_water_adjacent_to_nation(sel_tile->id, hud.player_nation));
    const SupplyZone* water_adj_z = water_mine_tile ? state.find_adjacent_owned_zone(sel_tile->id, hud.player_nation) : nullptr;
    int auto_target_slot = -1;
    if (owned_by_me || water_mine_tile) {
        if (sel_tile->slots[hud.selected_slot].type == BuildingType::None) {
            auto_target_slot = hud.selected_slot;
        } else {
            for (int s = 0; s < kMaxBuildingSlots; ++s) {
                if (sel_tile->slots[s].type == BuildingType::None) { auto_target_slot = s; break; }
            }
        }
    }
    bool all_slots_full = ((owned_by_me || water_mine_tile) && auto_target_slot < 0);

    std::vector<BuildingType> build_list;
    build_list.reserve(18);
    for (int i = 1; i < kBuildingTypeCount; ++i) build_list.push_back(static_cast<BuildingType>(i));
    for (int ci = 0; ci < 6; ++ci) {
        if (state.custom_buildings[static_cast<size_t>(ci)].active) {
            build_list.push_back(static_cast<BuildingType>(static_cast<int>(BuildingType::Custom1) + ci));
        }
    }
    int cols = std::max(6, static_cast<int>((build_list.size() + 1) / 2));
    float g_gap = 6.0f;
    float icon_w = (center_w - g_gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    float icon_h = (ih - 20.0f - g_gap) / 2.0f;

    for (size_t idx = 0; idx < build_list.size(); ++idx) {
        BuildingType bt = build_list[idx];
        float base_cost = state.get_building_metal_cost(bt);
        float eff_cost = state.effective_metal_cost(base_cost);
        bool req_coast = state.get_building_requires_coastal(bt);
        bool water_only = state.get_building_water_only(bt);
        std::string bname = state.get_building_display_name(bt);
        std::string bdesc = state.get_building_desc(bt);
        float btime = state.get_building_build_time(bt);
        float beup = state.get_building_energy_upkeep(bt);

        int col = static_cast<int>(idx) % cols;
        int row = static_cast<int>(idx) / cols;
        Rect br{cx + col * (icon_w + g_gap), iy + 18.0f + row * (icon_h + g_gap), icon_w, icon_h};

        std::string reason;
        bool avail = true;
        const SupplyZone* pay_z = water_only ? water_adj_z : local_z;
        if (water_only) {
            if (!water_mine_tile) { avail = false; reason = tr("Select water hex next to your coast", "Выберите воду рядом со своим берегом"); }
            else if (all_slots_full) { avail = false; reason = tr("No free slots", "Нет свободных слотов"); }
            else if (!state.is_building_available(bt)) { avail = false; reason = tr("Disabled by session rules", "Отключено настройками сессии"); }
            else if (!pay_z || pay_z->metal < eff_cost) { avail = false; reason = tr("Not enough Metal in adjacent region", "Недостаточно Металла в смежном регионе"); }
        } else {
            if (!owned_by_me) { avail = false; reason = tr("Select your own land hex", "Выберите свой сухопутный гекс"); }
            else if (sel_tile->stabilization_timer > 0.0f) { avail = false; reason = tr("Hex is stabilizing", "Гекс на КД стабилизации"); }
            else if (all_slots_full) { avail = false; reason = tr("No free slots", "Нет свободных слотов"); }
            else if (!state.is_building_available(bt)) { avail = false; reason = tr("Disabled by session rules", "Отключено настройками сессии"); }
            else if (req_coast && !sel_tile->is_coastal) { avail = false; reason = tr("Requires coastal hex", "Нужно побережье"); }
            else if (!pay_z || pay_z->metal < eff_cost) {
                avail = false;
                if (pay_z) {
                    const Nation* me_nat = state.find_nation(hud.player_nation);
                    std::string rlbl = format_region_badge(*pay_z, false);
                    char rb[128];
                    std::snprintf(rb, sizeof(rb), tr("%s low M (%.0f/%.0f; global %.0f)",
                                                     "%s: мало М (%.0f/%.0f; общих %.0f)"),
                                  rlbl.c_str(), pay_z->metal, eff_cost, me_nat ? me_nat->total_metal : 0.0f);
                    reason = rb;
                } else {
                    reason = tr("Not enough Metal", "Недостаточно Металла");
                }
            }
        }

        bool hover = br.contains(mouse);
        Color4 bg = avail ? (hover ? Color4{1, 1, 1, 0.94f} : Color4{0.96f, 0.98f, 1.0f, 0.72f})
                          : Color4{0.90f, 0.92f, 0.95f, 0.42f};
        Color4 bd = avail ? (hover ? kIconMonoDark.with_alpha(0.65f) : Color4{1, 1, 1, 0.88f})
                          : Color4{0.78f, 0.83f, 0.89f, 0.45f};
        ui.draw_solid_rect(br, 10.0f, bg, bd);

        float icon_sz = std::min(br.h - 14.0f, 28.0f);
        Rect ibox{br.x + (br.w - icon_sz) * 0.5f, br.y + 3.0f, icon_sz, icon_sz};
        draw_building_icon_ext(ui, state, hud, bt, ibox, kIconMonoDark, avail ? 1.0f : 0.30f);

        char costb[24];
        std::snprintf(costb, sizeof(costb), tr("%.0fM", "%.0fМ"), eff_cost);
        font.draw_text_centered(costb, br.x + br.w * 0.5f, br.y + br.h - 7.0f, 9,
                                avail ? Color4::from_hex(0x1E242B) : Color4::from_hex(0x64748B), true);

        if (hover) {
            hud.has_tooltip = true;
            hud.tooltip_anchor = br;
            hud.tooltip_title = bname;
            char cb[96];
            std::snprintf(cb, sizeof(cb), tr("Metal: %.0f | Upkeep: %.1fE/s | %.1fs",
                                             "Металл: %.0f | Содерж.: %.1fЭ/с | %.1fс"),
                          eff_cost, beup, btime);
            hud.tooltip_cost = cb;
            hud.tooltip_desc = bdesc;
            hud.tooltip_reason = avail ? "" : reason;
        }
        if (clicked && hover) {
            if (avail && auto_target_slot >= 0) {
                hud.selected_slot = auto_target_slot;
                act.has_command = true;
                act.cmd.type = CommandType::BuildStructure;
                act.cmd.tile = sel_tile->id;
                act.cmd.slot = auto_target_slot;
                act.cmd.sub_type = static_cast<uint8_t>(bt);
            } else if (all_slots_full) {
                act.show_no_slot_toast = true;
            }
        }
    }

    // ===================== RIGHT SECTION: Diplomacy, Stats, Save/Menu, Speed/3D =====================
    int incoming_cnt = 0;
    if (!hud.hud_vis || hud.hud_vis->proposals)
    for (const auto& pr : state.diplomacy.proposals) {
        if (pr.to == hud.player_nation) ++incoming_cnt;
    }

    float hw = (right_w - 6.0f) * 0.5f;
    float bh = 32.0f;
    char dlabel[48];
    if (incoming_cnt > 0) std::snprintf(dlabel, sizeof(dlabel), tr("Diplo [F2] (%d)", "Дипл. [F2] (%d)"), incoming_cnt);
    else std::snprintf(dlabel, sizeof(dlabel), "%s", tr("Diplo [F2]", "Дипл. [F2]"));
    if (ui.draw_button(font, {rx, iy + 2, hw, bh}, dlabel, mouse, clicked,
                       hud.show_diplomacy || incoming_cnt > 0, true,
                       incoming_cnt > 0 ? Color4::from_hex(0xF59E0B) : Color4::from_hex(0x2563EB), 10)) {
        act.toggle_diplomacy = true;
    }
    if (ui.draw_button(font, {rx + hw + 6, iy + 2, hw, bh}, tr("Recruit [R]", "Набор [R]"), mouse, clicked,
                       hud.recruit_mode != RecruitMode::None, true, Color4::from_hex(0x0284C7), 10)) {
        act.toggle_recruit_mode = true;
    }

    if (ui.draw_button(font, {rx, iy + 40, hw, bh}, tr("Stats [F1]", "Стат. [F1]"), mouse, clicked, hud.show_stats, true, Color4::from_hex(0x0EA5E9), 10)) {
        act.toggle_stats = true;
    }
    if (ui.draw_button(font, {rx + hw + 6, iy + 40, hw, bh}, tr("Menu [F3]", "Меню [F3]"), mouse, clicked, hud.show_save_modal, true, Color4::from_hex(0x475569), 10)) {
        act.toggle_save_modal = true;
        act.refresh_saves = true;
    }

    float stepper_w = std::min(116.0f, right_w * 0.48f);
    float side_w = (right_w - stepper_w - 10.0f) * 0.5f;
    Rect p_btn{rx, iy + 78, side_w, 30};
    if (ui.draw_button(font, p_btn, hud.paused ? tr("Play", "Старт") : tr("Pause", "Пауза"), mouse, clicked, hud.paused, true, Color4::from_hex(0xF59E0B), 10)) {
        act.toggle_pause = true;
    }
    if (p_btn.contains(mouse)) {
        hud.has_tooltip = true; hud.tooltip_anchor = p_btn;
        hud.tooltip_title = tr("Pause / Resume [Space / P]", "Пауза / Старт [Space / P]");
        hud.tooltip_cost.clear();
        hud.tooltip_desc = tr("Freeze or resume simulation.", "Приостановить или продолжить симуляцию.");
        hud.tooltip_reason.clear();
    }
    float sx = rx + side_w + 5.0f;
    float arrow_w = 26.0f;
    float mid_sp_w = std::max(36.0f, stepper_w - arrow_w * 2.0f - 4.0f);
    Rect sd_btn{sx, iy + 78, arrow_w, 30};
    bool can_down = hud.sim_speed > kSimSpeedSteps.front();
    if (ui.draw_button(font, sd_btn, "-", mouse, clicked, false, can_down, Color4::from_hex(0x0EA5E9), 12)) {
        act.speed_down = true;
    }
    if (sd_btn.contains(mouse)) {
        hud.has_tooltip = true; hud.tooltip_anchor = sd_btn;
        hud.tooltip_title = tr("Decrease Speed [- / []", "Уменьшить скорость [- / []");
        hud.tooltip_cost = tr("Steps: 1x / 2x / 4x / 8x / 16x", "Шаги: 1x / 2x / 4x / 8x / 16x");
        hud.tooltip_desc = tr("Stops at 1x (no wraparound).", "Останавливается на 1x (без круга).");
        hud.tooltip_reason.clear();
    }
    char spdbuf[16];
    std::snprintf(spdbuf, sizeof(spdbuf), "%dx", hud.sim_speed);
    Rect sp_btn{sx + arrow_w + 2.0f, iy + 78, mid_sp_w, 30};
    if (ui.draw_button(font, sp_btn, spdbuf, mouse, clicked, hud.sim_speed > 1, true, Color4::from_hex(0x0EA5E9), 11)) {
        if (hud.sim_speed > 1) act.set_speed = 1;
        else act.speed_up = true;
    }
    if (sp_btn.contains(mouse)) {
        hud.has_tooltip = true; hud.tooltip_anchor = sp_btn;
        hud.tooltip_title = tr("Simulation Speed", "Скорость времени");
        hud.tooltip_cost = tr("Modes: 1x / 2x / 4x / 8x / 16x (keys 1-5)", "Режимы: 1x / 2x / 4x / 8x / 16x (кл. 1-5)");
        hud.tooltip_desc = tr("Use - / + ([ / ]) to step; click here to reset to 1x.", "Клавиши - / + ([ / ]) — шаг; клик — сброс на 1x.");
        hud.tooltip_reason.clear();
    }
    Rect su_btn{sx + arrow_w + 2.0f + mid_sp_w + 2.0f, iy + 78, arrow_w, 30};
    bool can_up = hud.sim_speed < kSimSpeedSteps.back();
    if (ui.draw_button(font, su_btn, "+", mouse, clicked, false, can_up, Color4::from_hex(0x0EA5E9), 12)) {
        act.speed_up = true;
    }
    if (su_btn.contains(mouse)) {
        hud.has_tooltip = true; hud.tooltip_anchor = su_btn;
        hud.tooltip_title = tr("Increase Speed [+ / ]]", "Увеличить скорость [+ / ]]");
        hud.tooltip_cost = tr("Steps: 1x / 2x / 4x / 8x / 16x", "Шаги: 1x / 2x / 4x / 8x / 16x");
        hud.tooltip_desc = tr("Stops at 16x (no wraparound).", "Останавливается на 16x (без круга).");
        hud.tooltip_reason.clear();
    }
    Rect v_btn{sx + stepper_w + 5.0f, iy + 78, side_w, 30};
    if (ui.draw_button(font, v_btn, zoom_val > 0.5f ? tr("3D [V]", "3D [V]") : tr("2D [V]", "2D [V]"), mouse, clicked, false, true, Color4::from_hex(0x2563EB), 10)) {
        act.toggle_3d2d = true;
    }
    if (v_btn.contains(mouse)) {
        hud.has_tooltip = true; hud.tooltip_anchor = v_btn;
        hud.tooltip_title = tr("Toggle 3D / 2D View [V]", "Переключить вид 3D / 2D [V]");
        hud.tooltip_cost.clear();
        hud.tooltip_desc = tr("Switch between globe and flat tactical map.", "Переключение между глобусом и плоской картой.");
        hud.tooltip_reason.clear();
    }
}

void HudRenderer::draw_diplomacy_modal(const GameState& state, HudState& hud,
                                       UiGlassRenderer& ui, FontRenderer& font,
                                       float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act) {
    Rect mr{std::min(view_w * 0.5f - 370.0f, view_w - 332.0f - 740.0f), 60, 740, std::min(474.0f, view_h - 244.0f)};
    if (mr.x < 16.0f) mr.x = 16.0f;
    blocked_rects_.push_back(mr);
    ui.draw_glass_panel(mr, 20.0f, {0.97f, 0.99f, 1.0f, 0.88f}, {1, 1, 1, 0.96f}, 0.22f);

    float x = mr.x + 20, y = mr.y + 14;
    font.draw_text(hud.is_spectator ? tr("World Diplomacy (Spectator View)", "Мировая дипломатия (обзор наблюдателя)")
                                    : tr("Diplomacy & Treaties [F2]", "Дипломатия и договоры [F2]"),
                   x, y, 16, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {mr.x + mr.w - 44, y - 2, 26, 26}, "X", mouse, clicked, false, true, Color4::from_hex(0x64748B), 13)) {
        act.toggle_diplomacy = true;
    }
    y += 32;

    if (hud.is_spectator || hud.player_nation == kNeutralNation) {
        float w = mr.w - 40.0f;
        font.draw_text("Активные войны, союзы и пакты между державами (только чтение):", x, y, 11, Color4::from_hex(0x334155), true);
        y += 22;
        int pairs_shown = 0;
        for (size_t i = 0; i < state.nations.size(); ++i) {
            for (size_t j = i + 1; j < state.nations.size(); ++j) {
                const auto& a = state.nations[i];
                const auto& b = state.nations[j];
                if (!a.alive && !b.alive) continue;
                DiploStatus st = state.diplomacy.status(a.id, b.id);
                float nap = state.diplomacy.nap_remaining(a.id, b.id);
                if (st == DiploStatus::Neutral && nap <= 0.1f) continue;
                if (y + 34 > mr.y + mr.h - 14) break;
                ui.draw_solid_rect({x, y, w, 30}, 8.0f, {1, 1, 1, 0.80f}, Color4::from_hex(0xCBD5E1, 0.65f));
                ui.draw_circle({x + 14, y + 15}, 5.5f, a.color, {1, 1, 1, 0.9f});
                float rel = state.diplomacy.relation(a.id, b.id);
                char line[160];
                std::snprintf(line, sizeof(line), "%s  <->  %s   •   Отн: %+.0f", a.name.c_str(), b.name.c_str(), rel);
                font.draw_text(line, x + 26, y + 8, 10, Color4::from_hex(0x0F172A), true);
                Color4 sc = (st == DiploStatus::War) ? Color4::from_hex(0xDC2626)
                          : (st == DiploStatus::Ally ? Color4::from_hex(0x059669) : Color4::from_hex(0x2563EB));
                std::string stxt = diplo_status_name(st);
                if (nap > 0.1f) stxt += " (пакт " + std::to_string(static_cast<int>(nap)) + "с)";
                font.draw_text_right(stxt, x + w - 12, y + 8, 10, sc, true);
                y += 34;
                ++pairs_shown;
            }
        }
        if (pairs_shown == 0) {
            ui.draw_solid_rect({x, y, w, 46}, 10.0f, {1, 1, 1, 0.72f}, Color4::from_hex(0xCBD5E1, 0.65f));
            font.draw_text_centered("Пока все державы сохраняют нейтралитет.", x + w * 0.5f, y + 23, 11, Color4::from_hex(0x64748B));
            y += 56;
        }
        if (!state.diplomacy.recent_events.empty() && y + 40 < mr.y + mr.h - 14) {
            y += 6;
            font.draw_text("Последние дипломатические события:", x, y, 10, Color4::from_hex(0x475569), true);
            y += 16;
            int start = std::max(0, static_cast<int>(state.diplomacy.recent_events.size()) - 5);
            for (int i = start; i < static_cast<int>(state.diplomacy.recent_events.size()); ++i) {
                if (y + 15 > mr.y + mr.h - 10) break;
                font.draw_text("• " + state.diplomacy.recent_events[i], x + 4, y, 10, Color4::from_hex(0x334155));
                y += 16;
            }
        }
        return;
    }

    // Ensure valid selected target nation
    if (hud.diplo_selected_nation == hud.player_nation || !state.find_nation(hud.diplo_selected_nation)) {
        for (const auto& n : state.nations) {
            if (n.id != hud.player_nation && n.alive) { hud.diplo_selected_nation = n.id; break; }
        }
    }

    // Left column: nation list with status & relation meter
    float list_w = 270.0f;
    float ly = y;
    for (const auto& n : state.nations) {
        if (n.id == hud.player_nation) continue;
        if (ly + 48 > mr.y + mr.h - 14) break;

        DiploStatus st = state.diplomacy.status(hud.player_nation, n.id);
        float rel = state.diplomacy.relation(hud.player_nation, n.id);
        bool sel = (hud.diplo_selected_nation == n.id);
        Rect row{x, ly, list_w, 42};
        ui.draw_solid_rect(row, 10.0f,
                           sel ? Color4{1, 1, 1, 0.95f} : Color4{0.93f, 0.96f, 0.99f, 0.65f},
                           sel ? Color4::from_hex(0x2563EB, 0.9f) : Color4{1, 1, 1, 0.85f});
        if (clicked && row.contains(mouse)) hud.diplo_selected_nation = n.id;

        ui.draw_circle({row.x + 15, row.y + 16}, 6.5f, n.color, {1, 1, 1, 0.9f});
        font.draw_text(n.name, row.x + 28, row.y + 6, 12, n.alive ? Color4::from_hex(0x0F172A) : Color4::from_hex(0x94A3B8), true);

        if (!n.alive) {
            font.draw_text_right(tr("Eliminated", "Страны более нет"), row.x + row.w - 10, row.y + 7, 9, Color4::from_hex(0xDC2626), true);
            font.draw_text(tr("Out of game", "Выбыла из игры"), row.x + 28, row.y + 23, 9, Color4::from_hex(0x94A3B8));
        } else {
            Color4 scol = (st == DiploStatus::Ally) ? Color4::from_hex(0x059669)
                        : (st == DiploStatus::War ? Color4::from_hex(0xDC2626) : Color4::from_hex(0x475569));
            font.draw_text_right(diplo_status_name(st), row.x + row.w - 10, row.y + 7, 10, scol, true);

            char rb[48];
            std::snprintf(rb, sizeof(rb), tr("Rel: %+.0f | %d hexes", "Отн: %+.0f  •  %d гекс."), rel, n.tile_count);
            font.draw_text(rb, row.x + 28, row.y + 23, 10, Color4::from_hex(0x475569));
            ui.draw_progress_bar({row.x + 158, row.y + 27, 100, 5}, (rel + 100.0f) / 200.0f,
                                 rel >= 0.0f ? Color4::from_hex(0x10B981) : Color4::from_hex(0xEF4444));
        }
        ly += 48;
    }

    // Right column: diplomatic negotiation actions
    const Nation* tgt = state.find_nation(hud.diplo_selected_nation);
    if (!tgt) return;

    float rx = x + list_w + 18.0f;
    float rw = mr.w - 40.0f - list_w - 18.0f;
    if (!tgt->alive) {
        ui.draw_solid_rect({rx, y, rw, 94}, 12.0f, Color4::from_hex(0xFEE2E2, 0.92f), Color4::from_hex(0xDC2626, 0.80f));
        ui.draw_circle({rx + 18, y + 24}, 9.0f, tgt->color, {1, 1, 1, 0.9f});
        font.draw_text(tgt->name, rx + 34, y + 14, 15, Color4::from_hex(0x7F1D1D), true);
        font.draw_text("Страны более нет", rx + 14, y + 44, 13, Color4::from_hex(0x991B1B), true);
        font.draw_text("Дипломатические действия недоступны.", rx + 14, y + 66, 10, Color4::from_hex(0x7F1D1D));
        return;
    }
    DiploStatus st = state.diplomacy.status(hud.player_nation, tgt->id);
    float rel = state.diplomacy.relation(hud.player_nation, tgt->id);
    float nap = state.diplomacy.nap_remaining(hud.player_nation, tgt->id);
    float prop_cd = state.diplomacy.proposal_cooldown_remaining(hud.player_nation, tgt->id);
    bool i_have_access = state.diplomacy.has_access(hud.player_nation, tgt->id);
    bool they_have_access = state.diplomacy.has_access(tgt->id, hud.player_nation);
    const Nation* me_nat = state.find_nation(hud.player_nation);
    float my_infamy = me_nat ? me_nat->infamy : 0.0f;

    Rect hdr_card{rx, y, rw, 66};
    ui.draw_solid_rect(hdr_card, 12.0f, {1, 1, 1, 0.78f}, Color4::from_hex(0xCBD5E1, 0.7f));
    ui.draw_circle({rx + 18, y + 20}, 9.0f, tgt->color, {1, 1, 1, 0.9f});
    font.draw_text(tgt->name, rx + 34, y + 10, 15, Color4::from_hex(0x0F172A), true);
    if (my_infamy >= 1.0f || tgt->infamy >= 1.0f) {
        char infb[48];
        std::snprintf(infb, sizeof(infb), tr("Threat: %.0f (You: %.0f)", "Угроза: %.0f (Вы: %.0f)"), tgt->infamy, my_infamy);
        font.draw_text_right(infb, rx + rw - 12, y + 12, 9, Color4::from_hex(0xB91C1C), true);
    }
    char info[160];
    std::snprintf(info, sizeof(info), tr("Status: %s  |  Rel: %+.0f/100  |  NAP: %.0fs", "Статус: %s   •   Отношения: %+.0f/100   •   Пакт: %.0fс"),
                  diplo_status_name(st), rel, nap);
    font.draw_text(info, rx + 14, y + 32, 10, Color4::from_hex(0x334155));
    char acc[128];
    std::snprintf(acc, sizeof(acc), tr("Access: us -> them [%s]  |  them -> us [%s]", "Проход войск: мы -> они [%s]  •  они -> мы [%s]"),
                  i_have_access ? tr("YES", "ДА") : tr("NO", "НЕТ"), they_have_access ? tr("YES", "ДА") : tr("NO", "НЕТ"));
    font.draw_text(acc, rx + 14, y + 48, 9, Color4::from_hex(0x475569));
    if (hdr_card.contains(mouse)) {
        RelationBreakdown bd = state.diplomacy.compute_breakdown(state, hud.player_nation, tgt->id);
        hud.has_tooltip = true;
        hud.tooltip_anchor = hdr_card;
        hud.tooltip_title = std::string(tr("Relation Breakdown (", "Факторы отношений (")) + tgt->name + ")";
        char cb[128];
        std::snprintf(cb, sizeof(cb), tr("Target: %+.0f | Treaties: %+.0f | Shared War: %+.0f | Trust: %+.0f", "Цель: %+.0f  |  Догов.: %+.0f  Общ.враги: %+.0f  Доверие: %+.0f"),
                      bd.target_total, bd.treaties, bd.shared_enemies, bd.trust);
        hud.tooltip_cost = cb;
        char db[160];
        std::snprintf(db, sizeof(db), tr("Border: %+.0f | Threat/Nuke: %+.0f | Tribute: %+.0f | Grievance: %+.0f", "Граница: %+.0f  Угроза/ЯО: %+.0f  Дань: %+.0f  Обиды: %+.0f"),
                      bd.border_friction, bd.threat_infamy, bd.tribute, bd.grievance);
        hud.tooltip_desc = db;
        hud.tooltip_reason = (prop_cd > 0.1f) ? (std::string(tr("Negotiation cooldown: ", "Пауза переговоров: ")) + std::to_string(static_cast<int>(std::ceil(prop_cd))) + tr("s", "с")) : "";
    }

    float ay = y + 74.0f;
    float bw2 = (rw - 10.0f) * 0.5f;

    auto send_prop = [&](ProposalType pt, float metal = 0.0f, float dur = kNapDuration, NationId third = 0) {
        act.has_command = true;
        act.cmd.type = CommandType::SendProposal;
        act.cmd.target_nation = tgt->id;
        act.cmd.third_nation = third;
        act.cmd.sub_type = static_cast<uint8_t>(pt);
        act.cmd.metal_amount = metal;
        act.cmd.duration = dur;
    };

    // War / Peace row
    if (st != DiploStatus::War) {
        bool can_war = state.diplomacy.can_declare_war(hud.player_nation, tgt->id);
        std::string wlabel = can_war ? std::string(tr("Declare War", "Объявить войну")) : (std::string(tr("War (NAP ", "Война (пакт ")) + std::to_string(static_cast<int>(nap)) + tr("s)", "с)"));
        if (ui.draw_button(font, {rx, ay, bw2, 27}, wlabel, mouse, clicked, true, can_war, Color4::from_hex(0xDC2626), 10)) {
            act.has_command = true;
            act.cmd.type = CommandType::DeclareWar;
            act.cmd.target_nation = tgt->id;
        }
        if (st == DiploStatus::Ally) {
            if (ui.draw_button(font, {rx + bw2 + 10, ay, bw2, 27}, tr("Break Alliance", "Расторгнуть союз"), mouse, clicked, false, true, Color4::from_hex(0xF59E0B), 10)) {
                act.has_command = true;
                act.cmd.type = CommandType::BreakTreaty;
                act.cmd.target_nation = tgt->id;
                act.cmd.sub_type = 0;
            }
        } else {
            bool can_ally = (prop_cd <= 0.1f);
            Rect abtn{rx + bw2 + 10, ay, bw2, 27};
            if (ui.draw_button(font, abtn, tr("Propose Alliance", "Предложить союз"), mouse, clicked, false, can_ally, Color4::from_hex(0x059669), 10)) {
                send_prop(ProposalType::Alliance);
            }
            if (!can_ally && abtn.contains(mouse)) {
                hud.has_tooltip = true; hud.tooltip_anchor = abtn;
                hud.tooltip_title = tr("Negotiation Cooldown", "Перезарядка переговоров");
                hud.tooltip_reason = std::string(tr("Wait ", "Подождите ")) + std::to_string(static_cast<int>(std::ceil(prop_cd))) + tr("s", "с");
            }
        }
    } else {
        if (ui.draw_button(font, {rx, ay, bw2, 27}, tr("Peace Treaty", "Мирный договор"), mouse, clicked, false, true, Color4::from_hex(0x10B981), 10)) {
            send_prop(ProposalType::PeaceTreaty, 0.0f);
        }
        if (ui.draw_button(font, {rx + bw2 + 10, ay, bw2, 27}, tr("Peace + Tribute (60M)", "Мир + дань (60М)"), mouse, clicked, false, true, Color4::from_hex(0x059669), 10)) {
            send_prop(ProposalType::PeaceTreaty, 60.0f);
        }
    }
    ay += 33;

    // Access & NAP
    bool can_acc1 = (st != DiploStatus::War && !i_have_access && prop_cd <= 0.1f);
    if (ui.draw_button(font, {rx, ay, bw2, 26}, tr("Request Access", "Запросить проход"), mouse, clicked, false, can_acc1, Color4::from_hex(0x0EA5E9), 10)) {
        send_prop(ProposalType::MilitaryAccessOneWay);
    }
    bool can_acc2 = (st != DiploStatus::War && !(i_have_access && they_have_access) && prop_cd <= 0.1f);
    if (ui.draw_button(font, {rx + bw2 + 10, ay, bw2, 26}, tr("Mutual Access", "Взаимный проход"), mouse, clicked, false, can_acc2, Color4::from_hex(0x0284C7), 10)) {
        send_prop(ProposalType::MilitaryAccessMutual);
    }
    ay += 31;

    std::string nap_reason;
    bool can_nap = state.diplomacy.can_propose_nap(hud.player_nation, tgt->id, &nap_reason) && (prop_cd <= 0.1f);
    std::string nap_lbl = tr("NAP (480s)", "Пакт о ненап. (480с)");
    if (nap > kNapRenewalWindow) nap_lbl = std::string(tr("NAP (", "Пакт (")) + std::to_string(static_cast<int>(std::ceil(nap))) + tr("s)", "с)");
    else if (nap > 0.1f) nap_lbl = tr("Renew NAP (480s)", "Продлить пакт (480с)");
    Rect nap_btn{rx, ay, bw2, 26};
    if (ui.draw_button(font, nap_btn, nap_lbl, mouse, clicked, false, can_nap, Color4::from_hex(0x2563EB), 10)) {
        send_prop(ProposalType::NonAggressionPact, 0.0f, kNapDuration);
    }
    if (nap_btn.contains(mouse)) {
        hud.has_tooltip = true; hud.tooltip_anchor = nap_btn;
        hud.tooltip_title = tr("Non-Aggression Pact (480s)", "Пакт о ненападении (480с)");
        hud.tooltip_desc = tr("Renewal only when <= 90s remain. Renewals do not farm opinion.", "Продление возможно только при остатке <= 90с. Повторное продление не фармит отношения.");
        if (!can_nap) {
            hud.tooltip_reason = !nap_reason.empty()
                               ? nap_reason
                               : (std::string(tr("Cooldown: ", "Пауза переговоров: ")) + std::to_string(static_cast<int>(std::ceil(prop_cd))) + tr("s", "с"));
        }
    }
    // Call to arms if allied and player is at war with a 3rd nation
    NationId enemy_third = 0;
    for (const auto& n : state.nations) {
        if (n.alive && n.id != hud.player_nation && n.id != tgt->id &&
            state.diplomacy.are_at_war(hud.player_nation, n.id) &&
            !state.diplomacy.are_at_war(tgt->id, n.id)) {
            enemy_third = n.id; break;
        }
    }
    if (ui.draw_button(font, {rx + bw2 + 10, ay, bw2, 26}, tr("Call to Arms", "Призвать к войне"), mouse, clicked, false, st == DiploStatus::Ally && enemy_third != 0, Color4::from_hex(0xEA580C), 10)) {
        send_prop(ProposalType::CallToArms, 0.0f, 0.0f, enemy_third);
    }
    ay += 33;

    // Tribute & Ultimatums with explicit Delivery Channel indicator
    TransferChannel tx_ch = find_resource_transfer_channel(state, hud.player_nation, tgt->id);
    bool has_tx_ch = (tx_ch != TransferChannel::None);
    char txhdr[128];
    if (has_tx_ch) {
        std::snprintf(txhdr, sizeof(txhdr), tr("Delivery channel: %s", "Канал доставки: %s"), transfer_channel_name(tx_ch));
    } else {
        std::snprintf(txhdr, sizeof(txhdr), "%s", tr("No channel! Connect border or build Cargo Plane/Ship", "Нет канала! Нужна граница или груз. самолёт/корабль"));
    }
    font.draw_text(txhdr, rx, ay, 9, has_tx_ch ? Color4::from_hex(0x065F46) : Color4::from_hex(0xB45309), true);
    ay += 15;
    Rect tb1{rx, ay, bw2, 26};
    if (ui.draw_button(font, tb1, tr("Tribute: +40 Metal", "Дань: +40 Металла"), mouse, clicked, false, has_tx_ch, Color4::from_hex(0x334155), 10)) {
        act.has_command = true;
        act.cmd.type = CommandType::SendTribute;
        act.cmd.target_nation = tgt->id;
        act.cmd.metal_amount = 40.0f;
    }
    Rect tb2{rx + bw2 + 10, ay, bw2, 26};
    if (ui.draw_button(font, tb2, tr("Tribute: +40 Energy", "Дань: +40 Энергии"), mouse, clicked, false, has_tx_ch, Color4::from_hex(0x0F766E), 10)) {
        act.has_command = true;
        act.cmd.type = CommandType::SendTribute;
        act.cmd.target_nation = tgt->id;
        act.cmd.energy_amount = 40.0f;
    }
    if (!has_tx_ch && (tb1.contains(mouse) || tb2.contains(mouse))) {
        hud.has_tooltip = true;
        hud.tooltip_anchor = tb1.contains(mouse) ? tb1 : tb2;
        hud.tooltip_title = tr("Resource Transfer Blocked", "Передача ресурсов недоступна");
        hud.tooltip_cost.clear();
        hud.tooltip_desc = tr("Requires a connected land border (or transit access), a Cargo Plane, or a reachable Cargo Ship.",
                              "Нужна общая сухопутная граница (или право прохода), грузовой самолёт или достижимый грузовой корабль.");
        hud.tooltip_reason = tr("No delivery channel", "Нет канала доставки");
    }
    ay += 32;
    if (ui.draw_button(font, {rx, ay, bw2, 26}, tr("Ultimatum: 50M", "Ультиматум: 50М"), mouse, clicked, false, st != DiploStatus::War, Color4::from_hex(0xB91C1C), 10)) {
        send_prop(ProposalType::UltimatumTribute, 50.0f);
    }
    if (ui.draw_button(font, {rx + bw2 + 10, ay, bw2, 26}, tr("Ultimatum: Access", "Ультиматум: проход"), mouse, clicked, false, st != DiploStatus::War, Color4::from_hex(0x991B1B), 10)) {
        send_prop(ProposalType::UltimatumAccess);
    }
    ay += 33;

    // Territory Transfers, Requests & Ultimatums
    font.draw_text(tr("Territory (select hexes on map):", "Территории (выбор гексов на карте):"), rx, ay, 10, Color4::from_hex(0x475569), true);
    ay += 16;
    float bw3 = (rw - 12.0f) / 3.0f;
    bool terr_ok = (st != DiploStatus::War) && !state.rules.is_mechanic_disabled(MechanicFlag::DisableDiplomacy);
    if (ui.draw_button(font, {rx, ay, bw3, 27}, tr("Offer Land", "Передать гексы"), mouse, clicked, false, terr_ok, Color4::from_hex(0x059669), 10)) {
        hud.show_diplomacy = false;
        hud.territory_target_nation = tgt->id;
        hud.territory_selected_tiles.clear();
        hud.territory_remove_mode = false;
        act.enter_targeting = true;
        act.targeting_mode = TargetingMode::SelectTerritoryOffer;
    }
    if (ui.draw_button(font, {rx + bw3 + 6, ay, bw3, 27}, tr("Request Land", "Просить гексы"), mouse, clicked, false, terr_ok, Color4::from_hex(0x0284C7), 10)) {
        hud.show_diplomacy = false;
        hud.territory_target_nation = tgt->id;
        hud.territory_selected_tiles.clear();
        hud.territory_remove_mode = false;
        act.enter_targeting = true;
        act.targeting_mode = TargetingMode::SelectTerritoryRequest;
    }
    if (ui.draw_button(font, {rx + (bw3 + 6) * 2, ay, bw3, 27}, tr("Demand Land!", "Ультим. земли!"), mouse, clicked, false, terr_ok, Color4::from_hex(0xDC2626), 10)) {
        hud.show_diplomacy = false;
        hud.territory_target_nation = tgt->id;
        hud.territory_selected_tiles.clear();
        hud.territory_remove_mode = false;
        act.enter_targeting = true;
        act.targeting_mode = TargetingMode::SelectTerritoryUltimatum;
    }
    ay += 34;

    // Allied Division Resource Support
    if (st == DiploStatus::Ally) {
        bool i_sup = state.diplomacy.supplies_ally(hud.player_nation, tgt->id);
        bool they_sup = state.diplomacy.supplies_ally(tgt->id, hud.player_nation);
        if (ui.draw_button(font, {rx, ay, rw * 0.62f, 26},
                           i_sup ? tr("Supply Ally Troops: ON", "Снабжать войска союзн.: ВКЛ")
                                 : tr("Supply Ally Troops: OFF", "Снабжать войска союзн.: ВЫКЛ"),
                           mouse, clicked, i_sup, true,
                           i_sup ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 9)) {
            act.has_command = true;
            act.cmd.type = CommandType::SetAllySupply;
            act.cmd.target_nation = tgt->id;
            act.cmd.accept = !i_sup;
        }
        Rect sbadge{rx + rw * 0.62f + 6.0f, ay, rw * 0.38f - 6.0f, 26.0f};
        ui.draw_solid_rect(sbadge, 7.0f,
                           they_sup ? Color4::from_hex(0xECFDF5, 0.94f) : Color4::from_hex(0xF1F5F9, 0.90f),
                           they_sup ? Color4::from_hex(0x10B981, 0.60f) : Color4::from_hex(0xCBD5E1, 0.70f));
        font.draw_text_centered(they_sup ? tr("Ally supplies us", "Союзник снабжает") : tr("No ally supply", "Нет снабжения"),
                                sbadge.x + sbadge.w * 0.5f, sbadge.y + 13.0f, 9,
                                they_sup ? Color4::from_hex(0x065F46) : Color4::from_hex(0x64748B), true);
        ay += 32;
    }

    // Recent diplomatic log
    if (!state.diplomacy.recent_events.empty()) {
        font.draw_text(tr("Recent events:", "Последние события:"), rx, ay, 10, Color4::from_hex(0x64748B), true);
        ay += 15;
        int start = std::max(0, static_cast<int>(state.diplomacy.recent_events.size()) - 3);
        for (int i = start; i < static_cast<int>(state.diplomacy.recent_events.size()); ++i) {
            if (ay + 14 > mr.y + mr.h - 10) break;
            font.draw_text("• " + state.diplomacy.recent_events[i], rx, ay, 10, Color4::from_hex(0x334155));
            ay += 15;
        }
    }
}

void HudRenderer::draw_save_load_modal(const GameState& state, HudState& hud,
                                       UiGlassRenderer& ui, FontRenderer& font,
                                       float view_w, float view_h, Vec2 mouse, bool clicked,
                                       bool can_save, bool is_lan_host, bool allow_midgame_join, HudAction& act) {
    Rect mr{view_w * 0.5f - 300, 74, 600, std::min(510.0f, view_h - 210.0f)};
    blocked_rects_.push_back(mr);
    ui.draw_glass_panel(mr, 20.0f, {0.97f, 0.99f, 1.0f, 0.90f}, {1, 1, 1, 0.96f}, 0.22f);

    float x = mr.x + 20, y = mr.y + 16, w = mr.w - 40;
    font.draw_text(can_save ? tr("Save & Menu (.collex)", "Сохранение и меню (.collex)")
                            : tr("Load Session (.collex)", "Загрузка сохранения (.collex)"),
                   x, y, 16, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {mr.x + mr.w - 44, y - 2, 26, 26}, "X", mouse, clicked, false, true, Color4::from_hex(0x64748B), 13)) {
        act.toggle_save_modal = true;
    }
    y += 34;

    // Inline configurable saves directory
    font.draw_text(tr("Saves Directory:", "Папка сохранений:"), x, y, 10, Color4::from_hex(0x334155), true);
    y += 15;
    Rect dbox{x, y, w - 102, 25};
    TextInputSpec sd_spec;
    sd_spec.max_bytes = 200;
    if (ui.draw_text_input(font, dbox, hud.saves_dir_buf, hud.editing_saves_dir,
                           mouse, clicked, lmb_held_, sd_spec, Color4::from_hex(0x2563EB), 10, 7.0f)) {
        hud.editing_saves_dir = true;
        hud.editing_save_name = false; hud.editing_name = false; hud.editing_ip = false;
    } else if (clicked) {
        hud.editing_saves_dir = false;
    }
    if (ui.draw_button(font, {x + w - 94, y, 94, 25}, tr("Apply Dir", "Применить"), mouse, clicked, false, true, Color4::from_hex(0x2563EB), 10)) {
        act.apply_saves_dir = true;
        act.new_saves_dir = hud.saves_dir_buf;
        hud.editing_saves_dir = false;
    }
    y += 32;

    if (can_save) {
        font.draw_text(tr("Save Filename:", "Имя файла сохранения:"), x, y, 10, Color4::from_hex(0x334155), true);
        y += 15;
        Rect sbox{x, y, w - 150, 28};
        TextInputSpec sn_spec;
        sn_spec.max_bytes = 32;
        sn_spec.suffix = ".collex";
        if (ui.draw_text_input(font, sbox, hud.save_name_text, hud.editing_save_name,
                               mouse, clicked, lmb_held_, sn_spec, Color4::from_hex(0x2563EB), 11, 8.0f)) {
            hud.editing_save_name = true;
            hud.editing_saves_dir = false; hud.editing_name = false; hud.editing_ip = false;
        } else if (clicked) {
            hud.editing_save_name = false;
        }
        if (ui.draw_button(font, {x + w - 140, y, 140, 28}, tr("Save", "Сохранить"), mouse, clicked, true, true, Color4::from_hex(0x10B981), 11)) {
            act.do_save_game = true;
            act.save_filename = hud.save_name_text;
        }
        y += 36;
    }

    font.draw_text(tr("Available Saves (.collex):", "Доступные сохранения (.collex):"), x, y, 11, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {mr.x + mr.w - 110, y - 3, 90, 22}, tr("Refresh", "Обновить"), mouse, clicked, false, true, Color4::from_hex(0x0EA5E9), 10)) {
        act.refresh_saves = true;
    }
    y += 24;

    if (hud.save_list.empty()) {
        font.draw_text(tr("No .collex files found in this folder.", "Файлов .collex в этой папке пока нет."), x + 4, y + 8, 11, Color4::from_hex(0x64748B));
    } else {
        for (const auto& sv : hud.save_list) {
            if (y + 46 > mr.y + mr.h - (can_save ? 52.0f : 16.0f)) break;
            ui.draw_solid_rect({x, y, w, 40}, 10.0f, {1, 1, 1, 0.78f}, Color4::from_hex(0xCBD5E1, 0.7f));
            ui.draw_circle({x + 16, y + 20}, 7.0f, sv.nation_color, {1, 1, 1, 0.9f});
            font.draw_text(sv.save_name + "  -  " + sv.nation_name, x + 30, y + 5, 11, Color4::from_hex(0x0F172A), true);
            char meta[128];
            std::snprintf(meta, sizeof(meta), "%s  |  %s  |  %s: %s",
                          sv.timestamp.c_str(), fmt_clock(sv.sim_time).c_str(),
                          tr("AI", "ИИ"), difficulty_name(sv.difficulty));
            font.draw_text(meta, x + 30, y + 22, 9, Color4::from_hex(0x475569));
            if (!can_save) {
                if (ui.draw_button(font, {x + w - 180, y + 7, 84, 26}, tr("As Map", "Как карту"), mouse, clicked, false, true, Color4::from_hex(0x059669), 10)) {
                    act.do_load_save_as_map = true;
                    act.load_save_as_map_path = sv.path;
                }
                if (ui.draw_button(font, {x + w - 90, y + 7, 80, 26}, tr("Resume", "Играть"), mouse, clicked, false, true, Color4::from_hex(0x2563EB), 10)) {
                    act.do_load_game = true;
                    act.load_filepath = sv.path;
                }
            } else {
                if (ui.draw_button(font, {x + w - 96, y + 7, 86, 26}, tr("Load", "Загрузить"), mouse, clicked, false, true, Color4::from_hex(0x2563EB), 10)) {
                    act.do_load_game = true;
                    act.load_filepath = sv.path;
                }
            }
            y += 45;
        }
    }

    if (can_save) {
        if (ui.draw_button(font, {x, mr.y + mr.h - 42, 136, 28}, tr("Main Menu", "В главное меню"), mouse, clicked, false, true, Color4::from_hex(0xEF4444), 10)) {
            act.return_to_lobby = true;
        }
        if (ui.draw_button(font, {x + 144, mr.y + mr.h - 42, 118, 28}, tr("Settings", "Настройки"), mouse, clicked, false, true, Color4::from_hex(0x475569), 10)) {
            act.open_settings = true;
        }
        if (is_lan_host) {
            if (ui.draw_button(font, {x + 270, mr.y + mr.h - 42, w - 270, 28},
                               allow_midgame_join ? tr("Mid-game Join: ON", "Вход в матч: ВКЛ") : tr("Mid-game Join: OFF", "Вход в матч: ВЫКЛ"),
                               mouse, clicked, allow_midgame_join, true,
                               allow_midgame_join ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 10)) {
                act.toggle_midgame_join = true;
            }
        }
    }
}

void HudRenderer::draw_session_settings_modal(const GameState& state, HudState& hud,
                                              UiGlassRenderer& ui, FontRenderer& font,
                                              float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                                              bool can_edit, bool is_lan_host, bool allow_midgame_join, HudAction& act) {
    float mw = std::min(780.0f, view_w - 32.0f);
    float mh = std::min(560.0f, view_h - 32.0f);
    Rect mr{view_w * 0.5f - mw * 0.5f, view_h * 0.5f - mh * 0.5f, mw, mh};
    blocked_rects_.push_back(mr);
    ui.draw_glass_panel(mr, 20.0f, {0.975f, 0.99f, 1.0f, 0.93f}, {1, 1, 1, 0.96f}, 0.24f);

    float x = mr.x + 20.0f;
    float y = mr.y + 14.0f;
    float w = mr.w - 40.0f;
    font.draw_text(can_edit ? tr("Session Settings & World Rules", "Настройки сессии и правила мира")
                            : tr("Session Rules (Read Only)", "Правила сессии (только чтение)"),
                   x, y, 16, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {mr.x + mr.w - 44, y - 2, 26, 26}, "X", mouse, clicked, false, true, Color4::from_hex(0x64748B), 13)) {
        act.toggle_session_settings = true;
    }
    y += 32.0f;

    // 3 clean tabs: Balance & Timers | Buildings | Units & Mechanics
    float tab_w = (w - 12.0f) / 3.0f;
    const char* tlabels[3] = {
        tr("Balance & Timers", "Баланс и таймеры"),
        tr("Buildings", "Постройки"),
        tr("Units & Mechanics", "Юниты и механики")
    };
    for (int ti = 0; ti < 3; ++ti) {
        if (ui.draw_button(font, {x + ti * (tab_w + 6.0f), y, tab_w, 28.0f}, tlabels[ti],
                           mouse, clicked, hud.session_settings_tab == ti, true, Color4::from_hex(0x2563EB), 11)) {
            hud.session_settings_tab = ti;
        }
    }
    y += 40.0f;

    ScenarioRules draft = state.rules;
    bool changed = false;

    if (hud.session_settings_tab == 0) {
        float col_w = (w - 28.0f) * 0.5f;
        float lx = x, rx = x + col_w + 28.0f;
        float ly = y, ry = y;
        auto rule_slider = [&](float sx, float& sy, const char* label, float& val, float min_v, float max_v, const char* fmt, Color4 acc) {
            char vb[32];
            std::snprintf(vb, sizeof(vb), fmt, val);
            font.draw_text(label, sx, sy + 1, 11, Color4::from_hex(0x1E293B), true);
            font.draw_text_right(vb, sx + col_w, sy + 1, 11, Color4::from_hex(0x0369A1), true);
            float prev = val;
            if (can_edit) {
                ui.draw_slider({sx, sy + 19.0f, col_w, 14.0f}, val, min_v, max_v, mouse, lmb_held, clicked, acc);
                if (std::abs(val - prev) > 0.0005f) changed = true;
            } else {
                float frac = clamp_val((val - min_v) / std::max(0.001f, max_v - min_v), 0.0f, 1.0f);
                ui.draw_progress_bar({sx, sy + 21.0f, col_w, 8.0f}, frac, acc);
            }
            sy += 44.0f;
        };

        rule_slider(lx, ly, tr("Economy Output", "Добыча экономики"), draft.economy_output_mult, 0.25f, 2.5f, "%.2fx", Color4::from_hex(0x10B981));
        rule_slider(lx, ly, tr("Build Cost Multiplier", "Множитель цен"), draft.economy_cost_mult, 0.25f, 2.5f, "%.2fx", Color4::from_hex(0xF59E0B));
        rule_slider(lx, ly, tr("Capture Speed", "Скорость захвата"), draft.capture_speed_mult, 0.25f, 2.5f, "%.2fx", Color4::from_hex(0x0EA5E9));
        rule_slider(lx, ly, tr("Wall Defense & Slow", "Защита и замедл. стен"), draft.wall_defense_mult, 0.25f, 2.5f, "%.2fx", Color4::from_hex(0x64748B));
        rule_slider(lx, ly, tr("Stabilization Cooldown", "КД стабилизации"), draft.stabilization_cd_mult, 0.0f, 3.0f, "%.2fx", Color4::from_hex(0xD97706));
        rule_slider(lx, ly, tr("Doomstack Penalty", "Штраф думстака"), draft.doomstack_penalty_mult, 0.0f, 2.5f, "%.2fx", Color4::from_hex(0xEF4444));

        rule_slider(rx, ry, tr("Energy Deficit Penalty", "Штраф дефицита Энергии"), draft.energy_deficit_penalty_mult, 0.0f, 2.0f, "%.2fx", Color4::from_hex(0xDC2626));
        rule_slider(rx, ry, tr("Air / Missile Flight Time", "Длит. полёта авиа / ЯО"), draft.air_flight_duration_mult, 0.25f, 3.0f, "%.2fx", Color4::from_hex(0x2563EB));
        rule_slider(rx, ry, tr("Air / Missile Cooldown", "Перезарядка авиа / ЯО"), draft.air_cooldown_mult, 0.25f, 3.0f, "%.2fx", Color4::from_hex(0x0284C7));
        rule_slider(rx, ry, tr("AI Pace", "Скорость ИИ"), draft.ai_speed_mult, 0.25f, 2.5f, "%.2fx", Color4::from_hex(0x4F46E5));
        rule_slider(rx, ry, tr("NAP Duration", "Длительность пакта (NAP)"), draft.nap_duration_sec, 60.0f, 900.0f, tr("%.0fs", "%.0fс"), Color4::from_hex(0x0D9488));

        if (is_lan_host || hud.lobby_tab == LobbyTab::HostLan) {
            if (ui.draw_button(font, {rx, ry + 6.0f, col_w, 28.0f},
                               allow_midgame_join ? tr("Mid-game Join: ALLOWED", "Вход во время матча: РАЗРЕШЁН")
                                                  : tr("Mid-game Join: BLOCKED", "Вход во время матча: ЗАПРЕЩЁН"),
                               mouse, clicked, allow_midgame_join, can_edit,
                               allow_midgame_join ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 10)) {
                act.toggle_midgame_join = true;
            }
        }

        float sy = std::max(ly, ry) + 14.0f;
        font.draw_text(tr("Match Time Limit (score victory):", "Лимит времени матча (победа по очкам):"), x, sy, 11, Color4::from_hex(0x334155), true);
        sy += 20.0f;
        static const float kTimeOpts[6] = {0.0f, 900.0f, 1800.0f, 2700.0f, 3600.0f, 5400.0f};
        const char* kTimeLbls[6] = {tr("None", "Нет"), "15m", "30m", "45m", "60m", "90m"};
        float chip_w = (w - 25.0f) / 6.0f;
        for (int i = 0; i < 6; ++i) {
            bool act_t = (std::abs(draft.match_time_limit_sec - kTimeOpts[i]) < 5.0f);
            if (ui.draw_button(font, {x + i * (chip_w + 5.0f), sy, chip_w, 28.0f}, kTimeLbls[i],
                               mouse, clicked, act_t, can_edit, Color4::from_hex(0x2563EB), 10)) {
                draft.match_time_limit_sec = kTimeOpts[i];
                changed = true;
            }
        }
    } else if (hud.session_settings_tab == 1) {
        font.draw_text(tr("Toggle individual buildings (click to enable/disable construction):",
                          "Включение и отключение построек (клик по карточке):"), x, y, 11, Color4::from_hex(0x334155), true);
        y += 24.0f;
        float bw3 = (w - 20.0f) / 3.0f;
        float bh_card = 56.0f;
        for (int i = 1; i < kBuildingTypeCount; ++i) {
            auto bt = static_cast<BuildingType>(i);
            bool dis = draft.is_building_disabled(bt);
            int col = (i - 1) % 3;
            int row = (i - 1) / 3;
            Rect br{x + col * (bw3 + 10.0f), y + row * (bh_card + 8.0f), bw3, bh_card};
            bool hov = can_edit && br.contains(mouse);
            ui.draw_solid_rect(br, 10.0f,
                               dis ? Color4::from_hex(0xFEE2E2, hov ? 0.96f : 0.80f)
                                   : Color4::from_hex(0xECFDF5, hov ? 0.96f : 0.82f),
                               dis ? Color4::from_hex(0xEF4444, 0.72f)
                                   : Color4::from_hex(0x10B981, 0.65f));
            draw_building_icon(ui, bt, {br.x + 10.0f, br.y + 13.0f, 30.0f, 30.0f}, kIconMonoDark, dis ? 0.35f : 1.0f);
            font.draw_text(building_name_tr(bt), br.x + 48.0f, br.y + 11.0f, 11,
                           dis ? Color4::from_hex(0x991B1B) : Color4::from_hex(0x0F172A), true);
            font.draw_text(dis ? tr("DISABLED", "ОТКЛЮЧЕНО") : tr("ENABLED", "ВКЛЮЧЕНО"), br.x + 48.0f, br.y + 31.0f, 9,
                           dis ? Color4::from_hex(0xDC2626) : Color4::from_hex(0x059669), true);
            if (clicked && hov) {
                draft.set_building_disabled(bt, !dis);
                changed = true;
            }
        }
        y += 4.0f * (bh_card + 8.0f) + 12.0f;
        if (can_edit) {
            if (ui.draw_button(font, {x, y, 200.0f, 28.0f}, tr("Enable All Buildings", "Включить все постройки"),
                               mouse, clicked, false, true, Color4::from_hex(0x059669), 10)) {
                draft.disabled_buildings_mask = 0;
                changed = true;
            }
        }
    } else {
        font.draw_text(tr("Toggle units and gameplay mechanics (independent from buildings):",
                          "Отключение юнитов и игровых механик (независимо от построек):"), x, y, 11, Color4::from_hex(0x334155), true);
        y += 24.0f;
        struct MechItem { MechanicFlag flag; const char* en; const char* ru; };
        static const MechItem kMechs[12] = {
            {MechanicFlag::DisableLightDivisions,  "Light Divisions",   "Лёгкие дивизии"},
            {MechanicFlag::DisableHeavyDivisions,  "Heavy Divisions",   "Тяжёлые дивизии"},
            {MechanicFlag::DisableFighters,        "Fighters",          "Истребители"},
            {MechanicFlag::DisableCargoPlanes,     "Cargo Planes",      "Грузовые самолёты"},
            {MechanicFlag::DisableTransportPlanes, "Transport Planes",  "Десантные самолёты"},
            {MechanicFlag::DisableWarships,        "Warships",          "Боевые корабли"},
            {MechanicFlag::DisableCargoShips,      "Cargo Ships",       "Сухогрузы"},
            {MechanicFlag::DisableTransportShips,  "Transport Ships",   "Десантные корабли"},
            {MechanicFlag::DisableNukeLaunch,      "Nuclear Launch",    "Запуск ЯО"},
            {MechanicFlag::DisableSupplyDrops,     "Supply Drops",      "Сбросы припасов"},
            {MechanicFlag::DisableDiplomacy,       "Diplomacy Actions", "Дипломатия"},
            {MechanicFlag::DisableEncirclement,    "Encirclement",      "Котлы / окружение"},
        };
        float cw3 = (w - 20.0f) / 3.0f;
        float ch_card = 66.0f;
        for (int i = 0; i < 12; ++i) {
            bool dis = draft.is_mechanic_disabled(kMechs[i].flag);
            int col = i % 3;
            int row = i / 3;
            Rect mr_c{x + col * (cw3 + 10.0f), y + row * (ch_card + 10.0f), cw3, ch_card};
            bool hov = can_edit && mr_c.contains(mouse);
            ui.draw_solid_rect(mr_c, 10.0f,
                               dis ? Color4::from_hex(0xFEE2E2, hov ? 0.96f : 0.80f)
                                   : Color4::from_hex(0xECFDF5, hov ? 0.96f : 0.82f),
                               dis ? Color4::from_hex(0xEF4444, 0.72f)
                                   : Color4::from_hex(0x10B981, 0.65f));
            font.draw_text(tr(kMechs[i].en, kMechs[i].ru), mr_c.x + 12.0f, mr_c.y + 14.0f, 11,
                           dis ? Color4::from_hex(0x991B1B) : Color4::from_hex(0x0F172A), true);
            font.draw_text(dis ? tr("DISABLED", "ОТКЛЮЧЕНО") : tr("ENABLED", "ВКЛЮЧЕНО"), mr_c.x + 12.0f, mr_c.y + 38.0f, 9,
                           dis ? Color4::from_hex(0xDC2626) : Color4::from_hex(0x059669), true);
            if (clicked && hov) {
                draft.set_mechanic_disabled(kMechs[i].flag, !dis);
                changed = true;
            }
        }
        y += 4.0f * (ch_card + 10.0f) + 8.0f;
        if (can_edit) {
            if (ui.draw_button(font, {x, y, 220.0f, 28.0f}, tr("Enable All Mechanics", "Включить все механики"),
                               mouse, clicked, false, true, Color4::from_hex(0x059669), 10)) {
                draft.disabled_mechanics_mask = 0;
                changed = true;
            }
        }
    }

    if (!can_edit) {
        font.draw_text(tr("Rules are controlled by the room host.", "Правила задаёт хост комнаты."), x, mr.y + mr.h - 66.0f, 10, Color4::from_hex(0x64748B), true);
    }

    if (changed) {
        act.rules_changed = true;
        act.new_rules = draft;
    }

    // Footer buttons
    float fy = mr.y + mr.h - 42.0f;
    bool is_def = draft.is_default();
    if (ui.draw_button(font, {x, fy, 200.0f, 28.0f}, tr("Reset to Defaults", "Сбросить по умолч."),
                       mouse, clicked, false, can_edit && !is_def, Color4::from_hex(0xF59E0B), 11)) {
        act.reset_rules_defaults = true;
    }
    if (ui.draw_button(font, {mr.x + mr.w - 160.0f, fy, 140.0f, 28.0f}, tr("Done", "Готово"),
                       mouse, clicked, true, true, Color4::from_hex(0x2563EB), 12)) {
        act.toggle_session_settings = true;
    }
}

void HudRenderer::draw_stats_modal(const GameState& state, HudState& hud,
                                   UiGlassRenderer& ui, FontRenderer& font,
                                   float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act) {
    const Nation* me = (hud.is_spectator || hud.player_nation == kNeutralNation) ? nullptr : state.find_nation(hud.player_nation);
    if (!me && hud.stats_tab == 0) hud.stats_tab = 1;

    float mh = std::min(510.0f, view_h - 190.0f);
    Rect mr{view_w * 0.5f - 370.0f, 64.0f, 740.0f, mh};
    blocked_rects_.push_back(mr);
    ui.draw_glass_panel(mr, 20.0f, {0.97f, 0.99f, 1.0f, 0.88f}, {1, 1, 1, 0.96f}, 0.22f);

    float x = mr.x + 20, y = mr.y + 14, w = mr.w - 40;
    std::string title = me ? ("Статистика: " + me->name) : "Статистика, графики и история мира";
    font.draw_text(title, x, y, 16, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {mr.x + mr.w - 44, y - 2, 26, 26}, "×", mouse, clicked, false, true, Color4::from_hex(0x64748B), 14)) {
        act.toggle_stats = true;
    }
    y += 32;

    // Tabs: My Nation (0) | Charts (1) | All Nations (2) | History (3)
    if (me) {
        float tw = (w - 18.0f) / 4.0f;
        if (ui.draw_button(font, {x, y, tw, 26}, "Моя страна", mouse, clicked, hud.stats_tab == 0, true, Color4::from_hex(0x2563EB), 11)) hud.stats_tab = 0;
        if (ui.draw_button(font, {x + tw + 6, y, tw, 26}, "Графики", mouse, clicked, hud.stats_tab == 1, true, Color4::from_hex(0x059669), 11)) hud.stats_tab = 1;
        if (ui.draw_button(font, {x + (tw + 6) * 2, y, tw, 26}, "Все страны", mouse, clicked, hud.stats_tab == 2, true, Color4::from_hex(0x0EA5E9), 11)) hud.stats_tab = 2;
        if (ui.draw_button(font, {x + (tw + 6) * 3, y, tw, 26}, "История", mouse, clicked, hud.stats_tab == 3, true, Color4::from_hex(0x475569), 11)) hud.stats_tab = 3;
    } else {
        float tw = (w - 12.0f) / 3.0f;
        if (ui.draw_button(font, {x, y, tw, 26}, "Графики", mouse, clicked, hud.stats_tab == 1, true, Color4::from_hex(0x059669), 11)) hud.stats_tab = 1;
        if (ui.draw_button(font, {x + tw + 6, y, tw, 26}, "Все страны", mouse, clicked, hud.stats_tab == 2, true, Color4::from_hex(0x0EA5E9), 11)) hud.stats_tab = 2;
        if (ui.draw_button(font, {x + (tw + 6) * 2, y, tw, 26}, "История", mouse, clicked, hud.stats_tab == 3, true, Color4::from_hex(0x475569), 11)) hud.stats_tab = 3;
    }
    y += 34;

    if (me && hud.stats_tab == 0) {
        if (!me->alive) {
            Rect dead_b{x, y, w, 40};
            ui.draw_solid_rect(dead_b, 10.0f, Color4::from_hex(0xFEE2E2, 0.96f), Color4::from_hex(0xDC2626, 0.90f));
            font.draw_text("Страны более нет", dead_b.x + 14, dead_b.y + 11, 13, Color4::from_hex(0x991B1B), true);
            if (ui.draw_button(font, {dead_b.x + dead_b.w - 194, dead_b.y + 7, 184, 26}, "Перейти в наблюдатели",
                               mouse, clicked, true, true, Color4::from_hex(0xF59E0B), 10)) {
                act.become_spectator_ingame = true;
            }
            y += 48;
        }

        // Mid-game Rename & Recolor Card
        ui.draw_solid_rect({x, y, w, 82}, 12.0f, {1, 1, 1, 0.80f}, Color4::from_hex(0xCBD5E1, 0.72f));
        font.draw_text("Изменение названия и цвета страны:", x + 12, y + 7, 11, Color4::from_hex(0x334155), true);
        Rect nb{x + 12, y + 26, w - 128, 26};
        TextInputSpec nm_spec;
        nm_spec.max_bytes = 36;
        if (ui.draw_text_input(font, nb, hud.custom_name, hud.editing_name,
                               mouse, clicked, lmb_held_, nm_spec, Color4::from_hex(0x2563EB), 11, 7.0f)) {
            hud.editing_name = true;
            hud.editing_ip = false; hud.editing_save_name = false; hud.editing_seed = false; hud.editing_room_name = false;
        } else if (clicked) {
            hud.editing_name = false;
        }
        if (ui.draw_button(font, {x + w - 108, y + 26, 96, 26}, "Применить", mouse, clicked, true, true, Color4::from_hex(0x059669), 10)) {
            hud.editing_name = false;
            act.has_command = true;
            act.cmd.type = CommandType::CustomizeNation;
            act.cmd.nation_id = hud.player_nation;
            act.cmd.text = hud.custom_name;
            act.cmd.color = hud.custom_color;
        }
        for (int i = 0; i < 8; ++i) {
            Color4 sw = Color4::from_hex(kSwatchPalette[i]);
            Vec2 sc{x + 26 + i * 36.0f, y + 66};
            bool sel = (std::abs(hud.custom_color.r - sw.r) < 0.03f &&
                        std::abs(hud.custom_color.g - sw.g) < 0.03f &&
                        std::abs(hud.custom_color.b - sw.b) < 0.03f);
            ui.draw_circle(sc, sel ? 10.0f : 7.5f, sw, sel ? Color4::from_hex(0x0F172A) : Color4{1, 1, 1, 0.9f});
            Rect hit{sc.x - 12, sc.y - 12, 24, 24};
            if (clicked && hit.contains(mouse)) {
                hud.custom_color = sw;
                act.has_command = true;
                act.cmd.type = CommandType::CustomizeNation;
                act.cmd.nation_id = hud.player_nation;
                act.cmd.text = hud.custom_name;
                act.cmd.color = hud.custom_color;
            }
        }
        y += 92;

        // Economy summary
        ui.draw_solid_rect({x, y, w, 74}, 12.0f, {1, 1, 1, 0.78f}, Color4::from_hex(0xCBD5E1, 0.7f));
        char b1[128], b2[128], b3[128];
        std::snprintf(b1, sizeof(b1), "Сырьё (скрытое): добыча %.1f/с   |   Мощность фабрик: %.1f/с",
                      me->total_raw_rate, me->total_factory_cap);
        std::snprintf(b2, sizeof(b2), "Итоговый прирост Металла: +%.1f/с   (запас: %.0f)",
                      me->total_metal_rate, me->total_metal);
        std::snprintf(b3, sizeof(b3), "Энергия: +%.1f/с  -  %.1f/с  =  %+.1f/с   (запас: %.0f)",
                      me->total_energy_prod, me->total_energy_upkeep,
                      me->total_energy_prod - me->total_energy_upkeep, me->total_energy);
        font.draw_text(b1, x + 14, y + 9, 11, Color4::from_hex(0x1E293B), true);
        font.draw_text(b2, x + 14, y + 30, 11, Color4::from_hex(0x0F172A), false);
        font.draw_text(b3, x + 14, y + 50, 11, Color4::from_hex(0x065F46), false);
        y += 84;

        font.draw_text("Связные зоны снабжения (анклавы):", x, y, 12, Color4::from_hex(0x0F172A), true);
        y += 20;
        for (const auto& z : state.zones) {
            if (z.nation_id != hud.player_nation) continue;
            if (y + 34 > mr.y + mr.h - 14) break;
            ui.draw_solid_rect({x, y, w, 30}, 9.0f,
                               z.is_isolated ? Color4::from_hex(0xFEF3C7, 0.85f) : Color4{1, 1, 1, 0.72f});
            std::string rlbl = format_region_badge(z, false);
            int r_pct = raw_processing_pct(z.raw_extracted_rate, z.factory_cap_rate);
            char zb[192];
            std::snprintf(zb, sizeof(zb), tr("%s (%d hex)  M:%.0f (%+.1f)  E:%.0f (%+.1f)  Raw:%.1f/%.1f (%d%%)  Log:%+.1f/%+.1f",
                                             "%s (%d г.)  М:%.0f (%+.1f)  Э:%.0f (%+.1f)  Сырьё:%.1f/%.1f (%d%%)  Лог:%+.1f/%+.1f"),
                          rlbl.c_str(), static_cast<int>(z.tiles.size()), z.metal, z.metal_net_rate,
                          z.energy, z.energy_prod_rate - z.energy_upkeep_rate,
                          z.raw_extracted_rate, z.factory_cap_rate, r_pct,
                          z.inbound_metal_rate, z.inbound_energy_rate);
            font.draw_text(zb, x + 10, y + 8, 9, Color4::from_hex(0x1E293B));
            y += 34;
        }
    } else if (hud.stats_tab == 1) {
        // ---- CHARTS TAB ----
        static const char* kMetricNames[4] = {"Территория", "Армия", "Металл/с", "Энергия"};
        float mw = (w - 18.0f) / 4.0f;
        for (int m = 0; m < 4; ++m) {
            if (ui.draw_button(font, {x + m * (mw + 6.0f), y, mw, 24}, kMetricNames[m],
                               mouse, clicked, hud.stats_chart_metric == m, true, Color4::from_hex(0x059669), 10)) {
                hud.stats_chart_metric = m;
            }
        }
        y += 32;

        float legend_h = 54.0f;
        Rect chart{x, y, w, std::max(160.0f, (mr.y + mr.h - 14.0f) - y - legend_h - 8.0f)};
        ui.draw_solid_rect(chart, 10.0f, {1.0f, 1.0f, 1.0f, 0.88f}, Color4::from_hex(0xCBD5E1, 0.80f));

        float px0 = chart.x + 48.0f;
        float px1 = chart.x + chart.w - 18.0f;
        float py0 = chart.y + 18.0f;
        float py1 = chart.y + chart.h - 26.0f;
        float pw = std::max(40.0f, px1 - px0);
        float ph = std::max(40.0f, py1 - py0);

        auto pick_val = [&](const NationMetricPoint& mp) -> float {
            if (hud.stats_chart_metric == 0) return static_cast<float>(mp.tile_count);
            if (hud.stats_chart_metric == 1) return mp.army_power;
            if (hud.stats_chart_metric == 2) return mp.metal_rate;
            return mp.energy_net;
        };

        float min_v = 0.0f, max_v = 10.0f;
        bool has_neg = false;
        for (const auto& smp : state.stats_history) {
            for (const auto& mp : smp.nations) {
                float v = pick_val(mp);
                if (v < min_v) { min_v = v; has_neg = true; }
                if (v > max_v) max_v = v;
            }
        }
        if (!has_neg) min_v = 0.0f;
        if (max_v - min_v < 1.0f) max_v = min_v + 1.0f;
        max_v += (max_v - min_v) * 0.08f;
        if (has_neg) min_v -= (max_v - min_v) * 0.06f;

        // Gridlines & Y labels
        for (int g = 0; g <= 4; ++g) {
            float frac = static_cast<float>(g) / 4.0f;
            float gy = py1 - frac * ph;
            ui.draw_capsule_aa({px0, gy}, {px1, gy}, 1.0f, Color4::from_hex(0xCBD5E1, 0.55f));
            float gv = min_v + frac * (max_v - min_v);
            char yl[24];
            if (hud.stats_chart_metric == 2 || hud.stats_chart_metric == 3) std::snprintf(yl, sizeof(yl), "%.1f", gv);
            else std::snprintf(yl, sizeof(yl), "%.0f", gv);
            font.draw_text_right(yl, px0 - 6.0f, gy - 5.0f, 9, Color4::from_hex(0x64748B));
        }

        if (state.stats_history.size() < 2) {
            font.draw_text_centered("Накапливаются данные графиков (шаг 5с)...",
                                    px0 + pw * 0.5f, py0 + ph * 0.5f, 11, Color4::from_hex(0x64748B));
        } else {
            float t0 = state.stats_history.front().sim_time;
            float t1 = state.stats_history.back().sim_time;
            float dt_span = std::max(1.0f, t1 - t0);
            font.draw_text(fmt_clock(t0), px0, py1 + 7.0f, 9, Color4::from_hex(0x64748B));
            font.draw_text_centered(fmt_clock(0.5f * (t0 + t1)), px0 + pw * 0.5f, py1 + 12.0f, 9, Color4::from_hex(0x64748B));
            font.draw_text_right(fmt_clock(t1), px1, py1 + 7.0f, 9, Color4::from_hex(0x64748B));

            for (const auto& nat : state.nations) {
                bool have_prev = false;
                Vec2 prev{0, 0};
                for (const auto& smp : state.stats_history) {
                    const NationMetricPoint* found = nullptr;
                    for (const auto& mp : smp.nations) {
                        if (mp.nation_id == nat.id) { found = &mp; break; }
                    }
                    if (!found) continue;
                    float tx = clamp_val((smp.sim_time - t0) / dt_span, 0.0f, 1.0f);
                    float vy = clamp_val((pick_val(*found) - min_v) / (max_v - min_v), 0.0f, 1.0f);
                    Vec2 pt{px0 + tx * pw, py1 - vy * ph};
                    if (have_prev) {
                        ui.draw_capsule_aa(prev, pt, nat.id == hud.player_nation ? 3.2f : 2.2f,
                                           nat.color.with_alpha(nat.alive ? 0.94f : 0.45f));
                    }
                    prev = pt;
                    have_prev = true;
                }
                if (have_prev) {
                    ui.draw_circle(prev, 3.8f, nat.color, {1, 1, 1, 0.95f});
                }
            }
        }

        // Compact legend under chart
        float ly = chart.y + chart.h + 8.0f;
        ui.draw_solid_rect({x, ly, w, legend_h}, 10.0f, {1, 1, 1, 0.74f}, Color4::from_hex(0xCBD5E1, 0.65f));
        int cols = 4;
        float cw = (w - 20.0f) / static_cast<float>(cols);
        size_t max_leg = std::min<size_t>(12, state.nations.size());
        for (size_t i = 0; i < max_leg; ++i) {
            const auto& n = state.nations[i];
            int c = static_cast<int>(i) % cols;
            int r = static_cast<int>(i) / cols;
            float lx = x + 12.0f + c * cw;
            float ey = ly + 7.0f + r * 15.0f;
            if (ey + 11.0f > ly + legend_h) break;
            ui.draw_circle({lx + 4.0f, ey + 5.0f}, 4.5f, n.color, {1, 1, 1, 0.9f});
            font.draw_text(n.name + (n.alive ? "" : " (X)"), lx + 13.0f, ey, 9,
                           n.alive ? Color4::from_hex(0x1E293B) : Color4::from_hex(0x991B1B), n.id == hud.player_nation);
        }
    } else if (hud.stats_tab == 2) {
        // Scrollable "All Nations" tab showing explicit eliminated label when defeated
        float row_h = 34.0f;
        int vis = std::max(4, static_cast<int>((mr.y + mr.h - y - 16.0f) / (row_h + 4.0f)));
        int max_sc = std::max(0, static_cast<int>(state.nations.size()) - vis);
        hud.stats_scroll = clamp_val(hud.stats_scroll, 0, max_sc);

        if (max_sc > 0) {
            if (ui.draw_button(font, {x + w - 48, y - 2, 22, 18}, "^", mouse, clicked, false, hud.stats_scroll > 0, Color4::from_hex(0x64748B), 9)) {
                hud.stats_scroll = std::max(0, hud.stats_scroll - 2);
            }
            if (ui.draw_button(font, {x + w - 23, y - 2, 22, 18}, "v", mouse, clicked, false, hud.stats_scroll < max_sc, Color4::from_hex(0x64748B), 9)) {
                hud.stats_scroll = std::min(max_sc, hud.stats_scroll + 2);
            }
            y += 20;
        }
        for (int i = 0; i < vis; ++i) {
            size_t idx = static_cast<size_t>(hud.stats_scroll + i);
            if (idx >= state.nations.size()) break;
            const auto& n = state.nations[idx];
            Rect row{x, y, w, row_h};
            ui.draw_solid_rect(row, 9.0f,
                               !n.alive ? Color4::from_hex(0xFEF2F2, 0.85f)
                                        : (n.id == hud.player_nation ? Color4{0.93f, 0.96f, 1.0f, 0.92f} : Color4{1, 1, 1, 0.76f}),
                               !n.alive ? Color4::from_hex(0xFCA5A5, 0.70f) : Color4::from_hex(0xCBD5E1, 0.55f));
            ui.draw_circle({row.x + 15, row.y + 17}, 6.0f, n.color, {1, 1, 1, 0.9f});
            font.draw_text(n.name, row.x + 28, row.y + 9, 11, n.alive ? Color4::from_hex(0x0F172A) : Color4::from_hex(0x991B1B), true);
            if (!n.alive) {
                font.draw_text_right("Страны более нет", row.x + row.w - 12, row.y + 10, 10, Color4::from_hex(0xDC2626), true);
            } else {
                char sb[128];
                std::snprintf(sb, sizeof(sb), "Гекс:%d  Див:%d  М:%+.1f/с  Э:%+.1f/с  [%s]",
                              n.tile_count, n.division_count, n.total_metal_rate,
                              n.total_energy_prod - n.total_energy_upkeep,
                              n.is_human() ? "Игрок" : "ИИ");
                font.draw_text_right(sb, row.x + row.w - 12, row.y + 10, 10, Color4::from_hex(0x334155));
            }
            y += row_h + 4.0f;
        }
    } else {
        // ---- ACTION HISTORY TAB ----
        static const char* kFilterNames[4] = {"Все", "Война", "Дипломатия", "Экономика"};
        float fw = (w - 60.0f) / 4.0f;
        for (int f = 0; f < 4; ++f) {
            if (ui.draw_button(font, {x + f * (fw + 6.0f), y, fw, 24}, kFilterNames[f],
                               mouse, clicked, hud.history_filter == f, true, Color4::from_hex(0x334155), 10)) {
                hud.history_filter = f;
                hud.history_scroll = 0;
            }
        }

        std::vector<const HistoryEvent*> filtered;
        for (auto it = state.action_history.rbegin(); it != state.action_history.rend(); ++it) {
            if (hud.history_filter == 0) filtered.push_back(&(*it));
            else if (hud.history_filter == 1 && (it->category == HistoryCategory::War || it->category == HistoryCategory::Military)) filtered.push_back(&(*it));
            else if (hud.history_filter == 2 && it->category == HistoryCategory::Diplomacy) filtered.push_back(&(*it));
            else if (hud.history_filter == 3 && it->category == HistoryCategory::Economy) filtered.push_back(&(*it));
        }

        float row_h = 28.0f;
        float list_y = y + 32.0f;
        int vis = std::max(4, static_cast<int>((mr.y + mr.h - list_y - 14.0f) / (row_h + 4.0f)));
        int max_sc = std::max(0, static_cast<int>(filtered.size()) - vis);
        hud.history_scroll = clamp_val(hud.history_scroll, 0, max_sc);

        if (ui.draw_button(font, {x + w - 42, y + 2, 19, 20}, "^", mouse, clicked, false, hud.history_scroll > 0, Color4::from_hex(0x64748B), 9)) {
            hud.history_scroll = std::max(0, hud.history_scroll - 3);
        }
        if (ui.draw_button(font, {x + w - 20, y + 2, 19, 20}, "v", mouse, clicked, false, hud.history_scroll < max_sc, Color4::from_hex(0x64748B), 9)) {
            hud.history_scroll = std::min(max_sc, hud.history_scroll + 3);
        }

        if (filtered.empty()) {
            ui.draw_solid_rect({x, list_y, w, 46}, 10.0f, {1, 1, 1, 0.72f}, Color4::from_hex(0xCBD5E1, 0.65f));
            font.draw_text_centered("Событий в выбранной категории пока нет.", x + w * 0.5f, list_y + 23, 11, Color4::from_hex(0x64748B));
        } else {
            float ry = list_y;
            for (int i = 0; i < vis; ++i) {
                size_t idx = static_cast<size_t>(hud.history_scroll + i);
                if (idx >= filtered.size()) break;
                const HistoryEvent& ev = *filtered[idx];
                Color4 cat_col = Color4::from_hex(0x475569);
                const char* cat_lbl = "Соб.";
                if (ev.category == HistoryCategory::War) { cat_col = Color4::from_hex(0xDC2626); cat_lbl = "Война"; }
                else if (ev.category == HistoryCategory::Military) { cat_col = Color4::from_hex(0xEA580C); cat_lbl = "Фронт"; }
                else if (ev.category == HistoryCategory::Diplomacy) { cat_col = Color4::from_hex(0x2563EB); cat_lbl = "Дипл."; }
                else { cat_col = Color4::from_hex(0x059669); cat_lbl = "Экон."; }

                ui.draw_solid_rect({x, ry, w, row_h}, 8.0f, {1, 1, 1, 0.80f}, Color4::from_hex(0xCBD5E1, 0.60f));
                ui.draw_solid_rect({x + 6, ry + 5, 44, 18}, 5.0f, Color4::from_hex(0xF1F5F9), Color4::from_hex(0xCBD5E1, 0.6f));
                font.draw_text_centered(fmt_clock(ev.sim_time), x + 28, ry + 14, 9, Color4::from_hex(0x334155), true);

                ui.draw_solid_rect({x + 56, ry + 5, 48, 18}, 5.0f, cat_col.with_alpha(0.14f), cat_col.with_alpha(0.55f));
                font.draw_text_centered(cat_lbl, x + 80, ry + 14, 8, cat_col, true);

                Color4 ndot = Color4::from_hex(0x94A3B8);
                if (const auto* nat = state.find_nation(ev.nation_id)) ndot = nat->color;
                ui.draw_circle({x + 116, ry + 14}, 4.5f, ndot, {1, 1, 1, 0.9f});

                std::string txt = ev.text;
                float max_tw = w - 134.0f;
                if (font.measure_text(txt, 10).x > max_tw) {
                    while (!txt.empty() && font.measure_text(txt + "...", 10).x > max_tw) {
                        while (!txt.empty() && (static_cast<unsigned char>(txt.back()) & 0xC0) == 0x80) txt.pop_back();
                        if (!txt.empty()) txt.pop_back();
                    }
                    txt += "...";
                }
                font.draw_text(txt, x + 127, ry + 7, 10, Color4::from_hex(0x0F172A));
                ry += row_h + 4.0f;
            }
        }
    }
}

void HudRenderer::draw_comp_modal(const GameState& state, HudState& hud,
                                  UiGlassRenderer& ui, FontRenderer& font,
                                  float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act) {
    Rect mr{view_w * 0.5f - 230, view_h * 0.5f - 175, 460, 310};
    blocked_rects_.push_back(mr);
    ui.draw_glass_panel(mr, 20.0f, {0.97f, 0.99f, 1.0f, 0.84f}, {1, 1, 1, 0.95f}, 0.22f);

    float x = mr.x + 20, y = mr.y + 18;
    font.draw_text(tr("Division Composition [TAB]", "Управление составом дивизий [TAB]"), x, y, 15, Color4::from_hex(0x0F172A), true);
    if (ui.draw_button(font, {mr.x + mr.w - 44, y - 2, 26, 24}, "X", mouse, clicked, false, true, Color4::from_hex(0x64748B), 12)) {
        act.toggle_comp_menu = true;
    }
    y += 34;

    float bw = (mr.w - 52) / 3.0f;
    if (ui.draw_button(font, {x, y, bw, 28}, tr("Merge All", "Объединить все"), mouse, clicked, false, hud.selected_divisions.size() >= 2, Color4::from_hex(0x2563EB), 11)) {
        act.quick_merge_selected = true;
    }
    if (ui.draw_button(font, {x + bw + 6, y, bw, 28}, tr("Split L / H", "Разделить L / H"), mouse, clicked, false, !hud.selected_divisions.empty(), Color4::from_hex(0x0EA5E9), 11)) {
        act.has_command = true;
        act.cmd.type = CommandType::SplitByType;
        act.cmd.div_ids = hud.selected_divisions;
    }
    if (ui.draw_button(font, {x + (bw + 6) * 2, y, bw, 28}, tr("Equalize", "Уравнять"), mouse, clicked, false, hud.selected_divisions.size() >= 2, Color4::from_hex(0x10B981), 11)) {
        act.has_command = true;
        act.cmd.type = CommandType::EqualizeDivisions;
        act.cmd.div_ids = hud.selected_divisions;
    }
    y += 40;

    for (DivisionId did : hud.selected_divisions) {
        const auto* d = state.find_division(did);
        if (!d || d->is_empty() || y + 36 > mr.y + mr.h - 14) continue;
        ui.draw_solid_rect({x, y, mr.w - 40, 32}, 8.0f, {1, 1, 1, 0.78f});
        int dl = d->displayed_light();
        int dh = d->displayed_heavy();
        char db[96];
        std::snprintf(db, sizeof(db), tr("Div #%u (hex %d)  L:%d  H:%d  [eff. %d]",
                                         "Див #%u (гекс %d)  Л:%d  Т:%d  [эфф. %d]"),
                      d->id, d->tile, dl, dh, dl + 2 * dh);
        font.draw_text(db, x + 10, y + 8, 11, Color4::from_hex(0x1E293B));
        if (ui.draw_button(font, {mr.x + mr.w - 134, y + 4, 44, 24}, "/ 2", mouse, clicked, false, d->displayed_total() >= 4, Color4::from_hex(0xF59E0B), 11)) {
            act.has_command = true;
            act.cmd.type = CommandType::SplitDivision;
            act.cmd.div_ids = {d->id};
            act.cmd.split_light = static_cast<float>(dl / 2);
            act.cmd.split_heavy = static_cast<float>(dh / 2);
        }
        bool row_armed = (hud.disband_confirm_single_id == d->id && hud.disband_confirm_timer > 0.0f);
        if (ui.draw_button(font, {mr.x + mr.w - 84, y + 4, 64, 24},
                           row_armed ? tr("Sure?", "Точно?") : tr("Del", "Удал."),
                           mouse, clicked, row_armed, true, Color4::from_hex(0xDC2626), 10)) {
            if (row_armed) {
                act.has_command = true;
                act.cmd.type = CommandType::DisbandDivisions;
                act.cmd.div_ids = {d->id};
                hud.disband_confirm_single_id = 0;
                hud.disband_confirm_timer = 0.0f;
            } else {
                hud.disband_confirm_single_id = d->id;
                hud.disband_confirm_armed = false;
                hud.disband_confirm_timer = 3.5f;
            }
        }
        y += 38;
    }
}

void HudRenderer::draw_expanded_div_menu(const GameState& state, HudState& hud,
                                         UiGlassRenderer& ui, FontRenderer& font,
                                         float view_w, float view_h, Vec2 mouse, bool clicked, HudAction& act) {
    TileId tid = hud.expanded_div_menu_tile;
    if (tid < 0 || tid >= static_cast<TileId>(state.tiles.size())) {
        hud.expanded_div_menu_tile = kInvalidTile;
        return;
    }

    std::vector<const Division*> divs;
    int my_cnt = 0;
    float my_eff = 0.0f;
    for (const auto& d : state.divisions) {
        if (!d.embarked && d.tile == tid && !d.is_empty()) {
            divs.push_back(&d);
            if (d.owner == hud.player_nation) {
                ++my_cnt;
                my_eff += d.effective_size();
            }
        }
    }
    if (divs.empty()) {
        hud.expanded_div_menu_tile = kInvalidTile;
        return;
    }
    std::sort(divs.begin(), divs.end(), [&](const Division* a, const Division* b) {
        bool af = (a->owner == hud.player_nation);
        bool bf = (b->owner == hud.player_nation);
        if (af != bf) return af;
        return a->id < b->id;
    });

    const int max_rows = 6;
    const int total = static_cast<int>(divs.size());
    const int max_scroll = std::max(0, total - max_rows);
    hud.expanded_div_menu_scroll = clamp_val(hud.expanded_div_menu_scroll, 0, max_scroll);
    int vis_rows = std::min(max_rows, total);

    float mw = 232.0f;
    float mh = 58.0f + vis_rows * 24.0f + (max_scroll > 0 ? 24.0f : 0.0f);
    float mx = clamp_val(hud.expanded_div_menu_anchor_px.x + 24.0f, 10.0f, view_w - mw - 10.0f);
    float my = clamp_val(hud.expanded_div_menu_anchor_px.y - mh * 0.5f, 58.0f, view_h - mh - 180.0f);
    Rect panel{mx, my, mw, mh};
    blocked_rects_.push_back(panel);
    ui.draw_glass_panel(panel, 11.0f, {0.97f, 0.985f, 1.0f, 0.94f}, {1.0f, 1.0f, 1.0f, 0.96f}, 0.22f);

    char hdr[64];
    std::snprintf(hdr, sizeof(hdr), tr("Hex #%d · %d divs", "Гекс #%d · %d див."), tid, total);
    font.draw_text(hdr, panel.x + 10.0f, panel.y + 7.0f, 11, Color4::from_hex(0x0F172A), true);
    if (my_eff > kSoftStackCap) {
        char ov[24];
        std::snprintf(ov, sizeof(ov), tr("STK %.0f!", "СТК %.0f!"), my_eff);
        font.draw_text_right(ov, panel.x + panel.w - 30.0f, panel.y + 8.0f, 8, Color4::from_hex(0xD97706), true);
    }
    if (ui.draw_button(font, {panel.x + panel.w - 26.0f, panel.y + 5.0f, 19.0f, 19.0f}, "×",
                       mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) {
        hud.expanded_div_menu_tile = kInvalidTile;
        return;
    }

    // Compact select-all & merge-all buttons for friendly divisions on this hex
    float bw2 = (panel.w - 24.0f) * 0.5f;
    char sab[32];
    std::snprintf(sab, sizeof(sab), tr("All (%d)", "Все (%d)"), my_cnt);
    if (ui.draw_button(font, {panel.x + 10.0f, panel.y + 27.0f, bw2, 20.0f}, sab,
                       mouse, clicked, false, my_cnt > 0, Color4::from_hex(0x2563EB), 9)) {
        hud.selected_tile = tid;
        act.select_tile_divisions = true;
    }
    if (ui.draw_button(font, {panel.x + 14.0f + bw2, panel.y + 27.0f, bw2, 20.0f},
                       tr("Merge", "Слить"), mouse, clicked, false, my_cnt >= 2, Color4::from_hex(0x059669), 9)) {
        act.merge_tile_divisions = true;
        act.merge_tile_id = tid;
    }

    float ry = panel.y + 52.0f;
    for (int i = hud.expanded_div_menu_scroll; i < total && i < hud.expanded_div_menu_scroll + max_rows; ++i) {
        const Division* d = divs[static_cast<size_t>(i)];
        bool friendly = (d->owner == hud.player_nation);
        bool is_sel = (std::find(hud.selected_divisions.begin(), hud.selected_divisions.end(), d->id) != hud.selected_divisions.end());
        Rect row{panel.x + 8.0f, ry, panel.w - 16.0f, 21.0f};
        bool hov = row.contains(mouse);
        ui.draw_solid_rect(row, 6.0f,
                           is_sel ? Color4::from_hex(0xFEF3C7, 0.96f)
                                  : (hov ? Color4{1.0f, 1.0f, 1.0f, 0.96f} : Color4{0.94f, 0.97f, 1.0f, 0.72f}),
                           is_sel ? Color4::from_hex(0xF59E0B, 0.90f) : Color4{0.82f, 0.87f, 0.92f, 0.65f});
        Color4 ncol = Color4::from_hex(0x475569);
        if (const auto* n = state.find_nation(d->owner)) ncol = n->color;
        ui.draw_circle({row.x + 10.0f, row.y + 10.5f}, 4.0f, ncol, {1, 1, 1, 0.9f});

        char lbuf[48];
        std::snprintf(lbuf, sizeof(lbuf), "#%u  %dL/%dH", d->id, d->displayed_light(), d->displayed_heavy());
        font.draw_text(lbuf, row.x + 20.0f, row.y + 4.5f, 10, Color4::from_hex(0x0F172A), true);

        const char* st_txt = d->in_combat ? tr("FIGHT", "БОЙ")
                           : (d->is_encircled ? tr("CUT", "КОТ.")
                           : (!d->path.empty() ? tr("MOVE", "МАРШ") : ""));
        if (st_txt[0] != '\0') {
            font.draw_text_right(st_txt, row.x + row.w - 7.0f, row.y + 5.5f, 8,
                                 d->in_combat ? Color4::from_hex(0xDC2626) : Color4::from_hex(0x0284C7), true);
        }

        if (clicked && hov && friendly) {
            act.select_single_division = true;
            act.select_single_div_id = d->id;
            act.select_div_additive = (SDL_GetModState() & KMOD_SHIFT) != 0;
        }
        ry += 24.0f;
    }

    if (max_scroll > 0) {
        if (ui.draw_button(font, {panel.x + 10.0f, ry + 1.0f, 48.0f, 19.0f}, tr("Up", "Выше"),
                           mouse, clicked, false, hud.expanded_div_menu_scroll > 0, Color4::from_hex(0x64748B), 9)) {
            hud.expanded_div_menu_scroll = std::max(0, hud.expanded_div_menu_scroll - 1);
        }
        if (ui.draw_button(font, {panel.x + 62.0f, ry + 1.0f, 48.0f, 19.0f}, tr("Down", "Ниже"),
                           mouse, clicked, false, hud.expanded_div_menu_scroll < max_scroll, Color4::from_hex(0x64748B), 9)) {
            hud.expanded_div_menu_scroll = std::min(max_scroll, hud.expanded_div_menu_scroll + 1);
        }
        char pg[48];
        std::snprintf(pg, sizeof(pg), "%d-%d / %d", hud.expanded_div_menu_scroll + 1,
                      std::min(total, hud.expanded_div_menu_scroll + max_rows), total);
        font.draw_text_right(pg, panel.x + panel.w - 10.0f, ry + 5.0f, 8, Color4::from_hex(0x475569));
    }
}

void HudRenderer::draw_planet_switcher(const GameState& state, HudState& /*hud*/,
                                       UiGlassRenderer& ui, FontRenderer& font,
                                       float view_w, Vec2 mouse, bool clicked, HudAction& act) {
    int pcount = 1 + static_cast<int>(state.extra_planets.size());
    float pill_w = 112.0f;
    float bar_w = std::min(view_w - 40.0f, pcount * (pill_w + 6.0f) + (state.transits.empty() ? 16.0f : 94.0f));
    Rect bar{view_w * 0.5f - bar_w * 0.5f, 54.0f, bar_w, 30.0f};
    blocked_rects_.push_back(bar);
    ui.draw_glass_panel(bar, 15.0f, {0.96f, 0.985f, 1.0f, 0.88f}, {1.0f, 1.0f, 1.0f, 0.94f}, 0.14f);

    float px = bar.x + 8.0f;
    if (ui.draw_button(font, {px, bar.y + 4.0f, pill_w, 22.0f}, state.active_planet_name,
                       mouse, clicked, true, true, Color4::from_hex(0x2563EB), 10)) {
        // Already active planet
    }
    px += pill_w + 6.0f;
    for (const auto& pl : state.extra_planets) {
        if (ui.draw_button(font, {px, bar.y + 4.0f, pill_w, 22.0f}, pl.name,
                           mouse, clicked, false, true, Color4::from_hex(0x475569), 10)) {
            act.switch_planet = true;
            act.switch_planet_id = pl.id;
        }
        px += pill_w + 6.0f;
    }
    if (!state.transits.empty()) {
        char tb[32];
        std::snprintf(tb, sizeof(tb), tr("Transit: %zu", "Перелёт: %zu"), state.transits.size());
        font.draw_text(tb, px + 4.0f, bar.y + 8.0f, 10, Color4::from_hex(0xD97706), true);
    }
}

void HudRenderer::draw_mod_panels(const GameState& /*state*/, HudState& hud,
                                  UiGlassRenderer& ui, FontRenderer& font,
                                  float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held, HudAction& act) {
    if (!hud.mod_panels) return;
    for (auto& panel : *hud.mod_panels) {
        if (!panel.visible) continue;
        Rect r{panel.rect.x, panel.rect.y, panel.rect.w, panel.rect.h};
        r.x = clamp_val(r.x, 8.0f, std::max(8.0f, view_w - r.w - 8.0f));
        r.y = clamp_val(r.y, 48.0f, std::max(48.0f, view_h - r.h - 140.0f));
        blocked_rects_.push_back(r);
        ui.draw_glass_panel(r, 14.0f, {0.97f, 0.985f, 1.0f, 0.93f}, {1.0f, 1.0f, 1.0f, 0.95f}, 0.22f);

        font.draw_text(panel.title, r.x + 14.0f, r.y + 10.0f, 13,
                       (hud.theme && hud.theme->has_text_primary) ? hud.theme->text_primary : Color4::from_hex(0x0F172A), true);
        if (ui.draw_button(font, {r.x + r.w - 32.0f, r.y + 7.0f, 24.0f, 22.0f}, "X",
                           mouse, clicked, false, true, Color4::from_hex(0x64748B), 10)) {
            panel.visible = false;
            if (hud.focused_mod_panel_id == panel.id) {
                hud.focused_mod_panel_id.clear();
                hud.focused_mod_widget_id.clear();
            }
            continue;
        }

        // Render widgets top-down
        float wx = r.x + 12.0f;
        float wy = r.y + 38.0f;
        float max_w = r.w - 24.0f;
        float cur_x = wx;
        float row_h = 0.0f;

        for (size_t i = 0; i < panel.widgets.size(); ++i) {
            auto& w = panel.widgets[i];
            if (w.kind == mods::ModWidgetKind::Label) {
                if (row_h > 0.0f) { wy += row_h + 6.0f; cur_x = wx; row_h = 0.0f; }
                font.draw_text(w.text, wx, wy, 11, w.color, true);
                wy += 18.0f;
            } else if (w.kind == mods::ModWidgetKind::Button) {
                if (!w.same_row && row_h > 0.0f) { wy += row_h + 6.0f; cur_x = wx; row_h = 0.0f; }
                float bw = clamp_val(font.measure_text(w.text, 11, true).x + 24.0f, 76.0f, max_w);
                if (cur_x + bw > wx + max_w) { wy += row_h + 6.0f; cur_x = wx; row_h = 0.0f; }
                if (ui.draw_button(font, {cur_x, wy, bw, 25.0f}, w.text,
                                   mouse, clicked, false, true, w.color, 10)) {
                    act.mod_ui_button = true;
                    act.mod_panel_id = panel.id;
                    act.mod_widget_id = w.id;
                }
                cur_x += bw + 6.0f;
                row_h = std::max(row_h, 25.0f);
            } else if (w.kind == mods::ModWidgetKind::Input) {
                if (row_h > 0.0f) { wy += row_h + 6.0f; cur_x = wx; row_h = 0.0f; }
                bool is_focused = (hud.focused_mod_panel_id == panel.id && hud.focused_mod_widget_id == w.id);
                TextInputSpec spec;
                spec.max_bytes = 180;
                spec.placeholder = w.placeholder;
                Rect ir{wx, wy, max_w - 62.0f, 26.0f};
                if (ui.draw_text_input(font, ir, w.value, is_focused, mouse, clicked, lmb_held, spec,
                                       Color4::from_hex(0x2563EB, 0.95f), 11, 6.0f)) {
                    hud.focused_mod_panel_id = panel.id;
                    hud.focused_mod_widget_id = w.id;
                }
                if (ui.draw_button(font, {wx + max_w - 56.0f, wy, 56.0f, 26.0f}, tr("Run", "Пуск"),
                                   mouse, clicked, true, true, Color4::from_hex(0x2563EB), 10)) {
                    act.mod_ui_submit = true;
                    act.mod_panel_id = panel.id;
                    act.mod_widget_id = w.id;
                    act.mod_input_value = w.value;
                    w.value.clear();
                }
                wy += 32.0f;
            } else if (w.kind == mods::ModWidgetKind::Slider) {
                if (row_h > 0.0f) { wy += row_h + 6.0f; cur_x = wx; row_h = 0.0f; }
                char sbuf[96];
                std::snprintf(sbuf, sizeof(sbuf), "%s: %.2f", w.text.c_str(), w.num_val);
                font.draw_text(sbuf, wx, wy, 10, Color4::from_hex(0x1E293B), true);
                wy += 15.0f;
                float prev_v = w.num_val;
                ui.draw_slider({wx, wy, max_w, 18.0f}, w.num_val, w.min_val, w.max_val,
                               mouse, lmb_held, clicked, Color4::from_hex(0x2563EB));
                if (std::abs(w.num_val - prev_v) > 1e-4f) {
                    act.mod_ui_slider = true;
                    act.mod_panel_id = panel.id;
                    act.mod_widget_id = w.id;
                    act.mod_slider_val = w.num_val;
                }
                wy += 22.0f;
            } else if (w.kind == mods::ModWidgetKind::Checkbox) {
                if (row_h > 0.0f) { wy += row_h + 6.0f; cur_x = wx; row_h = 0.0f; }
                std::string lbl = std::string(w.bool_val ? "[x] " : "[ ] ") + w.text;
                if (ui.draw_button(font, {wx, wy, max_w, 24.0f}, lbl, mouse, clicked, w.bool_val, true,
                                   w.bool_val ? Color4::from_hex(0x059669) : Color4::from_hex(0x64748B), 10)) {
                    w.bool_val = !w.bool_val;
                    act.mod_ui_checkbox = true;
                    act.mod_panel_id = panel.id;
                    act.mod_widget_id = w.id;
                    act.mod_checkbox_val = w.bool_val;
                }
                wy += 28.0f;
            } else if (w.kind == mods::ModWidgetKind::Image) {
                if (row_h > 0.0f) { wy += row_h + 6.0f; cur_x = wx; row_h = 0.0f; }
                const auto* tex = (hud.textures && !w.texture_id.empty()) ? hud.textures->get(w.texture_id) : nullptr;
                float draw_w = (w.img_w > 0.0f) ? std::min(w.img_w, max_w) : max_w;
                float draw_h = (w.img_h > 0.0f) ? w.img_h : 96.0f;
                if (tex && tex->id != 0 && tex->w > 0 && tex->h > 0 && w.img_h <= 0.0f) {
                    draw_h = clamp_val(draw_w * (static_cast<float>(tex->h) / static_cast<float>(tex->w)), 24.0f, 220.0f);
                }
                Rect img_r{wx, wy, draw_w, draw_h};
                if (tex && tex->id != 0) {
                    ui.draw_textured_rect(img_r, tex->id, 6.0f, 1.0f);
                } else {
                    ui.draw_solid_rect(img_r, 6.0f, Color4{0.88f, 0.91f, 0.95f, 0.72f});
                }
                wy += draw_h + 6.0f;
            }
        }
        if (row_h > 0.0f) wy += row_h + 8.0f;

        // Scrollable console / status log viewport filling the rest of the panel
        float log_h = (r.y + r.h - 10.0f) - wy;
        if (log_h >= 36.0f) {
            Rect lb{wx, wy, max_w, log_h};
            hud.mod_panel_log_rects.push_back({panel.id, lb});
            ui.draw_solid_rect(lb, 8.0f, Color4{0.93f, 0.96f, 0.99f, 0.80f}, Color4{0.12f, 0.16f, 0.22f, 0.14f});
            int max_lines = std::max(1, static_cast<int>((log_h - 10.0f) / 15.0f));
            int total = static_cast<int>(panel.log_lines.size());
            int max_scroll = std::max(0, total - max_lines);
            panel.log_scroll = std::clamp(panel.log_scroll, 0, max_scroll);
            int start = std::max(0, total - max_lines - panel.log_scroll);
            int end = std::min(total, start + max_lines);
            float ly = lb.y + 6.0f;
            for (int li = start; li < end; ++li) {
                font.draw_text(panel.log_lines[static_cast<size_t>(li)].first, lb.x + 8.0f, ly, 10,
                               panel.log_lines[static_cast<size_t>(li)].second);
                ly += 15.0f;
            }
            if (max_scroll > 0) {
                float track_h = lb.h - 12.0f;
                float thumb_h = std::max(16.0f, track_h * (static_cast<float>(max_lines) / static_cast<float>(total)));
                float frac = 1.0f - static_cast<float>(panel.log_scroll) / static_cast<float>(max_scroll);
                float thumb_y = lb.y + 6.0f + (track_h - thumb_h) * frac;
                ui.draw_solid_rect({lb.x + lb.w - 7.0f, lb.y + 6.0f, 3.0f, track_h}, 1.5f, Color4{0.12f, 0.16f, 0.22f, 0.12f});
                ui.draw_solid_rect({lb.x + lb.w - 7.0f, thumb_y, 3.0f, thumb_h}, 1.5f, Color4{0.15f, 0.39f, 0.92f, 0.65f});
            }
        }
    }
}

void HudRenderer::draw_mod_canvas(HudState& hud, UiGlassRenderer& ui, FontRenderer& font,
                                  float /*view_w*/, float /*view_h*/) {
    if (!hud.mod_canvas || hud.mod_canvas->empty()) return;
    for (const auto& c : *hud.mod_canvas) {
        switch (c.kind) {
            case mods::ModCanvasCmdKind::Rect:
                ui.draw_solid_rect({c.x, c.y, c.w, c.h}, c.radius, c.color, c.border);
                break;
            case mods::ModCanvasCmdKind::GlassPanel:
                ui.draw_glass_panel({c.x, c.y, c.w, c.h}, c.radius, c.color, c.border, 0.16f);
                break;
            case mods::ModCanvasCmdKind::Circle:
                ui.draw_circle({c.x, c.y}, c.radius, c.color, c.border);
                break;
            case mods::ModCanvasCmdKind::Line:
                ui.draw_capsule_aa({c.x, c.y}, {c.x2, c.y2}, c.stroke * 0.5f, c.color);
                break;
            case mods::ModCanvasCmdKind::Triangle:
                ui.draw_triangle_aa({c.x, c.y}, {c.x2, c.y2}, {c.x3, c.y3}, c.color);
                break;
            case mods::ModCanvasCmdKind::Arc:
                ui.draw_arc_aa({c.x, c.y}, c.radius, c.stroke, c.a0, c.a1, c.color);
                break;
            case mods::ModCanvasCmdKind::Text:
                if (c.centered) font.draw_text_centered(c.text, c.x, c.y, c.font_size, c.color, c.bold);
                else font.draw_text(c.text, c.x, c.y, c.font_size, c.color, c.bold);
                break;
            case mods::ModCanvasCmdKind::Image:
                if (hud.textures) {
                    if (const auto* tex = hud.textures->get(c.texture_id); tex && tex->id != 0) {
                        ui.draw_textured_rect({c.x, c.y, c.w, c.h}, tex->id, c.radius, c.color.a, c.color);
                    }
                }
                break;
            case mods::ModCanvasCmdKind::ProgressBar:
                ui.draw_progress_bar({c.x, c.y, c.w, c.h}, c.frac, c.color, c.border);
                break;
            case mods::ModCanvasCmdKind::BlockRect:
                blocked_rects_.push_back({c.x, c.y, c.w, c.h});
                break;
        }
    }
}

void HudRenderer::draw_tooltip(const HudState& hud, UiGlassRenderer& ui, FontRenderer& font,
                               float view_w, float view_h) {
    std::string unavail_prefix = tr("Unavailable: ", "Недоступно: ");
    const float max_inner_cap = 412.0f;
    float max_line = font.measure_text(hud.tooltip_title, 12, true).x;
    if (!hud.tooltip_cost.empty()) max_line = std::max(max_line, font.measure_text(hud.tooltip_cost, 10, true).x);
    if (!hud.tooltip_desc.empty()) max_line = std::max(max_line, font.measure_text(hud.tooltip_desc, 10, false).x);
    if (!hud.tooltip_reason.empty()) max_line = std::max(max_line, font.measure_text(unavail_prefix + hud.tooltip_reason, 10, true).x);
    float inner_w = clamp_val(max_line, 214.0f, max_inner_cap);
    float max_w = inner_w + 26.0f;

    auto title_lines = wrap_text_lines(font, hud.tooltip_title, 12, true, inner_w);
    auto cost_lines = wrap_text_lines(font, hud.tooltip_cost, 10, true, inner_w);
    auto desc_lines = wrap_text_lines(font, hud.tooltip_desc, 10, false, inner_w);
    auto reason_lines = hud.tooltip_reason.empty()
        ? std::vector<std::string>{}
        : wrap_text_lines(font, unavail_prefix + hud.tooltip_reason, 10, true, inner_w);

    float h = 16.0f + title_lines.size() * 16.0f + cost_lines.size() * 14.0f +
              desc_lines.size() * 14.0f + reason_lines.size() * 14.0f +
              ((!cost_lines.empty() ? 3.0f : 0.0f) + (!desc_lines.empty() ? 3.0f : 0.0f) + (!reason_lines.empty() ? 3.0f : 0.0f));

    float tx = clamp_val(hud.tooltip_anchor.x + hud.tooltip_anchor.w * 0.5f - max_w * 0.5f, 12.0f, view_w - max_w - 12.0f);
    float ty = hud.tooltip_anchor.y - h - 10.0f;
    if (ty < 12.0f) ty = hud.tooltip_anchor.y + hud.tooltip_anchor.h + 8.0f;

    Rect tr_r{tx, ty, max_w, h};
    ui.draw_glass_panel(tr_r, 12.0f, {0.985f, 0.992f, 1.0f, 0.94f}, {1, 1, 1, 0.98f}, 0.16f);

    float cy = tr_r.y + 8.0f;
    for (const auto& ln : title_lines) {
        font.draw_text(ln, tr_r.x + 12.0f, cy, 12, Color4::from_hex(0x0F172A), true);
        cy += 16.0f;
    }
    if (!cost_lines.empty()) {
        cy += 2.0f;
        for (const auto& ln : cost_lines) {
            font.draw_text(ln, tr_r.x + 12.0f, cy, 10, Color4::from_hex(0x0369A1), true);
            cy += 14.0f;
        }
    }
    if (!desc_lines.empty()) {
        cy += 3.0f;
        for (const auto& ln : desc_lines) {
            font.draw_text(ln, tr_r.x + 12.0f, cy, 10, Color4::from_hex(0x334155));
            cy += 14.0f;
        }
    }
    if (!reason_lines.empty()) {
        cy += 3.0f;
        for (const auto& ln : reason_lines) {
            font.draw_text(ln, tr_r.x + 12.0f, cy, 10, Color4::from_hex(0xDC2626), true);
            cy += 14.0f;
        }
    }
}

} // namespace ch
