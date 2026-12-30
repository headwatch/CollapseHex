#include "editor/world_editor.hpp"
#include "map_gen/goldberg.hpp"
#include "simulation/logistics.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_set>

namespace ch {

namespace {

bool is_valid_tile(const GameState& st, TileId t) {
    return t >= 0 && t < static_cast<TileId>(st.tiles.size());
}

void update_coastal_flags(GameState& st) {
    const TileId n = static_cast<TileId>(st.tiles.size());
    for (TileId i = 0; i < n; ++i) {
        auto& t = st.tiles[i];
        t.is_coastal = false;
        if (t.biome == Biome::Water) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && nb < n && st.tiles[nb].biome == Biome::Water) {
                t.is_coastal = true;
                break;
            }
        }
    }
}

void init_blank_world_common(GameState& st, int freq_n, Biome fill_biome) {
    int fn = clamp_val(freq_n, 6, 17);
    std::string prev_name = st.scenario_meta.name;
    std::string prev_author = st.scenario_meta.author;
    std::string prev_desc = st.scenario_meta.description;
    ScenarioRules prev_rules = st.rules;

    GoldbergMesh mesh = generate_goldberg(fn);
    st = GameState{};
    st.freq_n = fn;
    st.seed = 20261225ULL;
    st.seed_text = "custom";
    st.avg_tile_radius = mesh.avg_tile_radius;
    st.water_fraction = (fill_biome == Biome::Water) ? 1.0f : 0.0f;
    st.highland_fraction = 0.0f;
    st.neutral_fraction = 1.0f;
    st.scenario_meta.name = prev_name.empty() ? "Новый сценарий" : prev_name;
    st.scenario_meta.author = prev_author.empty() ? "Игрок" : prev_author;
    st.scenario_meta.description = prev_desc;
    st.scenario_meta.is_scenario = true;
    st.rules = prev_rules;

    st.tiles.resize(mesh.tiles.size());
    for (size_t i = 0; i < mesh.tiles.size(); ++i) {
        TileState ts;
        ts.id = mesh.tiles[i].id;
        ts.center = mesh.tiles[i].center;
        ts.corners = mesh.tiles[i].corners;
        ts.neighbors = mesh.tiles[i].neighbors;
        ts.is_pentagon = mesh.tiles[i].is_pentagon;
        ts.biome = fill_biome;
        ts.elevation = (fill_biome == Biome::Water) ? 0.15f : 0.55f;
        st.tiles[i] = std::move(ts);
    }
}

} // namespace

void WorldEditor::clear_history() {
    undo_stack_.clear();
    redo_stack_.clear();
}

void WorldEditor::push_snapshot(std::vector<GameState>& stack, const GameState& st) {
    stack.push_back(st);
    if (stack.size() > kMaxHistory) {
        stack.erase(stack.begin());
    }
}

void WorldEditor::begin_stroke(const GameState& st) {
    push_snapshot(undo_stack_, st);
    redo_stack_.clear();
}

bool WorldEditor::undo(GameState& st) {
    if (undo_stack_.empty()) return false;
    push_snapshot(redo_stack_, st);
    st = std::move(undo_stack_.back());
    undo_stack_.pop_back();
    ensure_valid_selection(st);
    refresh_nation_counts(st);
    mesh_dirty_ = true;
    return true;
}

bool WorldEditor::redo(GameState& st) {
    if (redo_stack_.empty()) return false;
    push_snapshot(undo_stack_, st);
    st = std::move(redo_stack_.back());
    redo_stack_.pop_back();
    ensure_valid_selection(st);
    refresh_nation_counts(st);
    mesh_dirty_ = true;
    return true;
}

void WorldEditor::init_blank_ocean(GameState& st, int freq_n) {
    begin_stroke(st);
    init_blank_world_common(st, freq_n, Biome::Water);
    template_freq_n = st.freq_n;
    selected_tile = kInvalidTile;
    selected_nation = 1;
    mesh_dirty_ = true;
}

void WorldEditor::init_blank_plains(GameState& st, int freq_n) {
    begin_stroke(st);
    init_blank_world_common(st, freq_n, Biome::Plains);
    template_freq_n = st.freq_n;
    selected_tile = kInvalidTile;
    selected_nation = 1;
    mesh_dirty_ = true;
}

void WorldEditor::init_from_random(GameState& st, const WorldGenConfig& cfg) {
    begin_stroke(st);
    std::string prev_name = st.scenario_meta.name;
    std::string prev_author = st.scenario_meta.author;
    std::string prev_desc = st.scenario_meta.description;
    ScenarioRules prev_rules = st.rules;

    GeneratedWorld world = generate_world(cfg);
    st = GameState{};
    st.seed = cfg.seed;
    st.seed_text = cfg.seed_text.empty() ? std::to_string(cfg.seed) : cfg.seed_text;
    st.freq_n = clamp_val(cfg.freq_n, 6, 17);
    st.water_fraction = clamp_val(cfg.water_fraction, 0.0f, 1.0f);
    st.highland_fraction = clamp_val(cfg.highland_fraction, 0.0f, 1.0f);
    st.neutral_fraction = clamp_val(cfg.neutral_fraction, 0.0f, 1.0f);
    st.continent_scale = clamp_val(cfg.continent_scale, 0.4f, 2.4f);
    st.polar_ocean_bias = clamp_val(cfg.polar_ocean_bias, 0.0f, 0.50f);
    st.deposit_richness_bias = clamp_val(cfg.deposit_richness_bias, 0.0f, 2.0f);
    st.economy_richness = cfg.economy_richness;
    st.avg_tile_radius = world.mesh.avg_tile_radius;
    st.scenario_meta.name = prev_name.empty() ? tr("New Scenario", "Новый сценарий") : prev_name;
    st.scenario_meta.author = prev_author.empty() ? tr("Player", "Игрок") : prev_author;
    st.scenario_meta.description = prev_desc;
    st.scenario_meta.is_scenario = true;
    st.rules = prev_rules;

    st.tiles.resize(world.mesh.tiles.size());
    for (size_t i = 0; i < world.mesh.tiles.size(); ++i) {
        TileState ts;
        ts.id = world.mesh.tiles[i].id;
        ts.center = world.mesh.tiles[i].center;
        ts.corners = world.mesh.tiles[i].corners;
        ts.neighbors = world.mesh.tiles[i].neighbors;
        ts.is_pentagon = world.mesh.tiles[i].is_pentagon;
        ts.biome = world.biomes[i];
        ts.elevation = world.elevations[i];
        ts.deposit = (i < world.deposits.size()) ? world.deposits[i] : DepositRichness::Normal;
        ts.is_coastal = world.is_coastal[i];
        st.tiles[i] = std::move(ts);
    }

    const auto& rdef = get_economy_richness_def(st.economy_richness);
    for (const auto& ni : world.nations) {
        Nation nat;
        nat.id = ni.id;
        nat.name = ni.name;
        nat.color = ni.color;
        nat.controller = ControllerType::AI;
        nat.controller_peer_id = kPeerAi;
        nat.playable = true;
        nat.alive = true;
        nat.capital_tile = ni.capital_tile;
        nat.start_metal = std::round(95.0f * rdef.start_res_mult);
        nat.start_energy = std::round(110.0f * rdef.start_res_mult);
        st.nations.push_back(nat);

        for (TileId tid : ni.tiles) st.tiles[tid].owner = ni.id;
    }

    st.diplomacy.init_for_nations(st.nations);
    if (cfg.grant_default_kit) {
        apply_default_starter_kit(st, 0);
    } else {
        refresh_topology(st);
    }
    ensure_valid_selection(st);
    template_freq_n = st.freq_n;
    mesh_dirty_ = true;
}

bool WorldEditor::apply_default_starter_kit(GameState& st, NationId only_nation) {
    bool any_applied = false;
    const auto& rdef = get_economy_richness_def(st.economy_richness);
    for (auto& nat : st.nations) {
        if (only_nation != 0 && nat.id != only_nation) continue;
        std::vector<TileId> n_tiles;
        if (nat.capital_tile >= 0 && nat.capital_tile < static_cast<TileId>(st.tiles.size()) &&
            st.tiles[nat.capital_tile].biome != Biome::Water &&
            st.tiles[nat.capital_tile].owner == nat.id) {
            n_tiles.push_back(nat.capital_tile);
        }
        for (const auto& t : st.tiles) {
            if (t.owner == nat.id && t.biome != Biome::Water && t.id != nat.capital_tile) {
                n_tiles.push_back(t.id);
            }
        }
        if (n_tiles.empty()) continue;

        bool has_any_bldg = false;
        for (TileId tid : n_tiles) {
            for (const auto& sl : st.tiles[tid].slots) {
                if (sl.type != BuildingType::None) { has_any_bldg = true; break; }
            }
            if (has_any_bldg) break;
        }
        if (!has_any_bldg) {
            TileId mine_t = n_tiles[0];
            for (TileId tid : n_tiles) {
                if (st.tiles[tid].biome == Biome::Highlands) { mine_t = tid; break; }
            }
            TileId fac_t = (n_tiles.size() >= 2) ? n_tiles[1] : n_tiles[0];
            TileId rea_t = (n_tiles.size() >= 3) ? n_tiles[2] : n_tiles[0];
            TileId bar_t = (n_tiles.size() >= 4) ? n_tiles[3] : n_tiles[0];
            auto place_op = [&](TileId tid, BuildingType bt) {
                for (auto& s : st.tiles[tid].slots) {
                    if (s.type == BuildingType::None) {
                        s = BuildingSlot{};
                        s.type = bt;
                        s.build_progress = 1.0f;
                        s.operational = true;
                        return;
                    }
                }
            };
            place_op(mine_t, BuildingType::Mine);
            place_op(fac_t, BuildingType::Factory);
            place_op(rea_t, BuildingType::Reactor);
            place_op(bar_t, BuildingType::Barracks);
            any_applied = true;
        }

        bool has_any_div = false;
        for (const auto& d : st.divisions) {
            if (d.owner == nat.id && d.total_count() >= 0.5f) { has_any_div = true; break; }
        }
        if (!has_any_div) {
            Division d1;
            d1.id = st.next_div_id++;
            d1.owner = nat.id;
            d1.tile = n_tiles[0];
            d1.light_count = 18.0f;
            st.divisions.push_back(d1);

            Division d2;
            d2.id = st.next_div_id++;
            d2.owner = nat.id;
            d2.tile = (n_tiles.size() >= 2) ? n_tiles[1] : n_tiles[0];
            d2.light_count = 18.0f;
            st.divisions.push_back(d2);
            any_applied = true;
        }

        if (nat.start_metal <= 0.0f && nat.start_energy <= 0.0f) {
            nat.start_metal = std::round(95.0f * rdef.start_res_mult);
            nat.start_energy = std::round(110.0f * rdef.start_res_mult);
        }
    }
    refresh_topology(st);
    return any_applied;
}

void WorldEditor::convert_save_to_scenario(GameState& st, const std::string& scenario_name) {
    clear_history();
    st.scenario_meta.is_scenario = true;
    if (!scenario_name.empty()) st.scenario_meta.name = scenario_name;
    st.sim_time = 0.0f;
    st.tick_count = 0;
    st.game_over = false;
    st.winner_id = kNeutralNation;
    st.missiles.clear();
    st.vfx_events.clear();
    for (auto& n : st.nations) {
        float zm = 0.0f, ze = 0.0f;
        for (const auto& z : st.zones) {
            if (z.nation_id == n.id) { zm += z.metal; ze += z.energy; }
        }
        if (zm > 0.0f) n.start_metal = std::round(zm);
        if (ze > 0.0f) n.start_energy = std::round(ze);
        n.controller = ControllerType::AI;
        n.controller_peer_id = kPeerAi;
        n.disconnected_human = false;
    }
    for (auto& t : st.tiles) {
        t.capturing_nation = kNeutralNation;
        t.capture_progress = 0.0f;
        t.stabilization_timer = 0.0f;
        t.scorch_timer = 0.0f;
        for (auto& s : t.slots) {
            s.queue_count = 0;
            s.prod_timer = 0.0f;
            s.aa_cooldown = 0.0f;
            s.nuke_cooldown = 0.0f;
        }
    }
    for (auto& d : st.divisions) {
        d.path.clear();
        d.waypoints.clear();
        d.next_tile = kInvalidTile;
        d.move_progress = 0.0f;
        d.merge_target_id = 0;
        d.waiting_capture = false;
        d.in_combat = false;
    }
    refresh_topology(st);
    ensure_valid_selection(st);
    template_freq_n = st.freq_n;
    mesh_dirty_ = true;
}

std::vector<TileId> WorldEditor::collect_brush_tiles(const GameState& st, TileId center) const {
    if (!is_valid_tile(st, center)) return {};
    if (brush_mode == EditorBrushMode::Eyedropper) return {center};

    if (brush_mode == EditorBrushMode::Fill) {
        std::vector<TileId> out;
        std::vector<uint8_t> seen(st.tiles.size(), 0);
        std::queue<TileId> q;
        q.push(center);
        seen[center] = 1;

        const Biome target_biome = st.tiles[center].biome;
        const NationId target_owner = st.tiles[center].owner;
        const bool by_owner = (tab == EditorTab::Nations);

        while (!q.empty()) {
            TileId cur = q.front();
            q.pop();
            out.push_back(cur);
            for (TileId nb : st.tiles[cur].neighbors) {
                if (!is_valid_tile(st, nb) || seen[nb]) continue;
                if (by_owner) {
                    if (st.tiles[nb].biome == Biome::Water) continue;
                    if (st.tiles[nb].owner != target_owner) continue;
                } else {
                    if (st.tiles[nb].biome != target_biome) continue;
                }
                seen[nb] = 1;
                q.push(nb);
            }
        }
        return out;
    }

    // BFS radius ring (0 = single tile, 1..3 = disk)
    const int rad = clamp_val(brush_radius, 0, 3);
    if (rad == 0) return {center};

    std::vector<TileId> out;
    std::vector<int> dist(st.tiles.size(), -1);
    std::queue<TileId> q;
    q.push(center);
    dist[center] = 0;
    while (!q.empty()) {
        TileId cur = q.front();
        q.pop();
        out.push_back(cur);
        if (dist[cur] >= rad) continue;
        for (TileId nb : st.tiles[cur].neighbors) {
            if (is_valid_tile(st, nb) && dist[nb] < 0) {
                dist[nb] = dist[cur] + 1;
                q.push(nb);
            }
        }
    }
    return out;
}

bool WorldEditor::apply_eyedropper(const GameState& st, TileId tile) {
    if (!is_valid_tile(st, tile)) return false;
    const auto& t = st.tiles[tile];
    if (tab == EditorTab::Terrain) {
        if (terrain_tool == TerrainTool::Deposit && t.biome != Biome::Water) {
            deposit_brush = t.deposit;
        } else {
            terrain_tool = (t.biome == Biome::Water) ? TerrainTool::Water
                         : (t.biome == Biome::Plains ? TerrainTool::Plains : TerrainTool::Highlands);
        }
        return true;
    }
    if (t.owner != kNeutralNation) {
        selected_nation = t.owner;
        border_tool = BorderTool::PaintNation;
        return true;
    }
    return false;
}

void WorldEditor::clear_tile_to_water(GameState& st, TileId tid) {
    TileState& t = st.tiles[tid];
    t.biome = Biome::Water;
    t.elevation = 0.15f;
    t.owner = kNeutralNation;
    t.zone_id = 0;
    t.deposit = DepositRichness::Normal;
    t.capturing_nation = kNeutralNation;
    t.capture_progress = 0.0f;
    t.stabilization_timer = 0.0f;
    for (auto& s : t.slots) s = BuildingSlot{};

    // Remove land divisions, air units & naval units homed on this submerged tile
    st.divisions.erase(
        std::remove_if(st.divisions.begin(), st.divisions.end(),
                       [tid](const Division& d) { return d.tile == tid; }),
        st.divisions.end());
    st.air_units.erase(
        std::remove_if(st.air_units.begin(), st.air_units.end(),
                       [tid](const AirUnit& a) { return a.home_tile == tid; }),
        st.air_units.end());
    for (auto& sh : st.naval_units) {
        if (sh.home_tile == tid) { sh.home_tile = kInvalidTile; sh.home_slot = 0; }
    }
}

bool WorldEditor::apply_terrain_paint(GameState& st, TileId center, const Vec3& hit_sphere_pt) {
    (void)hit_sphere_pt;
    if (!is_valid_tile(st, center)) return false;
    if (brush_mode == EditorBrushMode::Eyedropper) return apply_eyedropper(st, center);

    auto tiles = collect_brush_tiles(st, center);
    if (tiles.empty()) return false;

    if (terrain_tool == TerrainTool::Deposit) {
        bool changed = false;
        for (TileId tid : tiles) {
            if (st.tiles[tid].biome == Biome::Water) continue;
            if (st.tiles[tid].deposit != deposit_brush) {
                st.tiles[tid].deposit = deposit_brush;
                changed = true;
            }
        }
        return changed;
    }

    Biome target = (terrain_tool == TerrainTool::Water) ? Biome::Water
                 : (terrain_tool == TerrainTool::Plains ? Biome::Plains : Biome::Highlands);
    bool any_changed = false;
    for (TileId tid : tiles) {
        TileState& t = st.tiles[tid];
        if (t.biome == target) continue;
        any_changed = true;
        if (target == Biome::Water) {
            clear_tile_to_water(st, tid);
        } else {
            if (t.biome == Biome::Water) {
                // Water -> Land: remove ships standing on this tile!
                st.naval_units.erase(
                    std::remove_if(st.naval_units.begin(), st.naval_units.end(),
                                   [tid](const NavalUnit& sh) { return sh.current_tile == tid; }),
                    st.naval_units.end());
            }
            t.biome = target;
            t.elevation = (target == Biome::Highlands) ? 0.85f : 0.55f;
        }
    }
    if (any_changed) {
        refresh_topology(st);
        mesh_dirty_ = true;
    }
    return any_changed;
}

NationId WorldEditor::add_nation(GameState& st, const std::string& name, const Color4& color) {
    begin_stroke(st);
    NationId max_id = 0;
    for (const auto& n : st.nations) if (n.id > max_id) max_id = n.id;
    NationId nid = static_cast<NationId>(max_id + 1);

    Nation nat;
    nat.id = nid;
    nat.name = name.empty() ? ("Держава #" + std::to_string(nid)) : name.substr(0, 48);
    nat.color = color;
    nat.color.a = 1.0f;
    nat.controller = ControllerType::AI;
    nat.controller_peer_id = kPeerAi;
    nat.playable = true;
    nat.alive = true;
    nat.start_metal = 95.0f;
    nat.start_energy = 110.0f;

    for (const auto& other : st.nations) {
        st.diplomacy.get_pair(nid, other.id);
    }
    st.nations.push_back(nat);
    selected_nation = nid;
    if (st.nations.size() >= 2 && (diplo_a == diplo_b || !st.find_nation(diplo_a))) {
        diplo_a = st.nations[0].id;
        diplo_b = st.nations[1].id;
    }
    return nid;
}

bool WorldEditor::remove_nation(GameState& st, NationId nid) {
    auto it = std::find_if(st.nations.begin(), st.nations.end(),
                           [nid](const Nation& n) { return n.id == nid; });
    if (it == st.nations.end()) return false;
    begin_stroke(st);

    for (auto& t : st.tiles) {
        if (t.owner == nid) {
            t.owner = kNeutralNation;
            t.zone_id = 0;
            for (auto& s : t.slots) s = BuildingSlot{};
        }
    }
    st.divisions.erase(
        std::remove_if(st.divisions.begin(), st.divisions.end(),
                       [nid](const Division& d) { return d.owner == nid; }),
        st.divisions.end());
    st.air_units.erase(
        std::remove_if(st.air_units.begin(), st.air_units.end(),
                       [nid](const AirUnit& a) { return a.owner == nid; }),
        st.air_units.end());
    st.naval_units.erase(
        std::remove_if(st.naval_units.begin(), st.naval_units.end(),
                       [nid](const NavalUnit& sh) { return sh.owner == nid; }),
        st.naval_units.end());
    st.diplomacy.pairs.erase(
        std::remove_if(st.diplomacy.pairs.begin(), st.diplomacy.pairs.end(),
                       [nid](const DiploPair& p) { return p.a == nid || p.b == nid; }),
        st.diplomacy.pairs.end());
    st.diplomacy.proposals.erase(
        std::remove_if(st.diplomacy.proposals.begin(), st.diplomacy.proposals.end(),
                       [nid](const DiploProposal& p) { return p.from == nid || p.to == nid; }),
        st.diplomacy.proposals.end());

    st.nations.erase(it);
    refresh_topology(st);
    ensure_valid_selection(st);
    return true;
}

bool WorldEditor::apply_border_paint(GameState& st, TileId center) {
    if (!is_valid_tile(st, center)) return false;
    if (brush_mode == EditorBrushMode::Eyedropper) return apply_eyedropper(st, center);

    NationId target = (border_tool == BorderTool::EraseNeutral) ? kNeutralNation : selected_nation;
    if (target != kNeutralNation && !st.find_nation(target)) return false;

    auto tiles = collect_brush_tiles(st, center);
    bool changed = false;
    for (TileId tid : tiles) {
        TileState& t = st.tiles[tid];
        if (t.biome == Biome::Water || t.owner == target) continue;
        t.owner = target;
        if (target == kNeutralNation) {
            t.zone_id = 0;
            for (auto& s : t.slots) s = BuildingSlot{};
            st.air_units.erase(
                std::remove_if(st.air_units.begin(), st.air_units.end(),
                               [tid](const AirUnit& a) { return a.home_tile == tid; }),
                st.air_units.end());
        }
        changed = true;
    }
    if (changed) refresh_topology(st);
    return changed;
}

void WorldEditor::clear_nation_territory(GameState& st, NationId nid) {
    begin_stroke(st);
    for (auto& t : st.tiles) {
        if (t.owner == nid) {
            t.owner = kNeutralNation;
            t.zone_id = 0;
            for (auto& s : t.slots) s = BuildingSlot{};
        }
    }
    st.air_units.erase(
        std::remove_if(st.air_units.begin(), st.air_units.end(),
                       [nid](const AirUnit& a) { return a.owner == nid; }),
        st.air_units.end());
    refresh_topology(st);
}

void WorldEditor::clear_all_borders(GameState& st) {
    begin_stroke(st);
    for (auto& t : st.tiles) {
        t.owner = kNeutralNation;
        t.zone_id = 0;
        for (auto& s : t.slots) s = BuildingSlot{};
    }
    st.air_units.clear();
    refresh_topology(st);
}

bool WorldEditor::place_building(GameState& st, TileId tile, int slot_pref, BuildingType bt) {
    if (!is_valid_tile(st, tile)) return false;
    TileState& t = st.tiles[tile];
    if (bt == BuildingType::None || static_cast<int>(bt) >= kBuildingTypeCount) return false;
    const auto& def = get_building_def(bt);

    if (def.water_only) {
        if (t.biome != Biome::Water) return false;
        NationId mine_owner = kNeutralNation;
        if (selected_nation != kNeutralNation && st.is_water_adjacent_to_nation(tile, selected_nation)) {
            mine_owner = selected_nation;
        } else {
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && nb < static_cast<TileId>(st.tiles.size()) &&
                    st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner != kNeutralNation) {
                    mine_owner = st.tiles[nb].owner;
                    break;
                }
            }
        }
        if (mine_owner == kNeutralNation) return false;
        int chosen = (slot_pref >= 0 && slot_pref < kMaxBuildingSlots &&
                      t.slots[slot_pref].type == BuildingType::None) ? slot_pref : -1;
        if (chosen < 0) {
            for (int s = 0; s < kMaxBuildingSlots; ++s) {
                if (t.slots[s].type == BuildingType::None) { chosen = s; break; }
            }
        }
        if (chosen < 0 && slot_pref >= 0 && slot_pref < kMaxBuildingSlots) chosen = slot_pref;
        if (chosen < 0) return false;
        begin_stroke(st);
        auto& sl = t.slots[chosen];
        sl = BuildingSlot{};
        sl.type = bt;
        sl.slot_owner = mine_owner;
        sl.build_progress = 1.0f;
        sl.operational = true;
        selected_tile = tile;
        selected_slot = chosen;
        return true;
    }

    if (t.biome == Biome::Water || t.owner == kNeutralNation) return false;
    if (def.requires_coastal && !t.is_coastal) return false;

    int chosen = (slot_pref >= 0 && slot_pref < kMaxBuildingSlots &&
                  t.slots[slot_pref].type == BuildingType::None) ? slot_pref : -1;
    if (chosen < 0) {
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].type == BuildingType::None) { chosen = s; break; }
        }
    }
    if (chosen < 0 && slot_pref >= 0 && slot_pref < kMaxBuildingSlots) chosen = slot_pref;
    if (chosen < 0) return false;

    begin_stroke(st);
    auto& sl = t.slots[chosen];
    if (sl.type == BuildingType::Airport && bt != BuildingType::Airport) {
        st.air_units.erase(
            std::remove_if(st.air_units.begin(), st.air_units.end(),
                           [tile, chosen](const AirUnit& a) { return a.home_tile == tile && a.home_slot == chosen; }),
            st.air_units.end());
    }
    if (sl.type == BuildingType::Seaport && bt != BuildingType::Seaport) {
        st.naval_units.erase(
            std::remove_if(st.naval_units.begin(), st.naval_units.end(),
                           [tile, chosen](const NavalUnit& sh) { return sh.home_tile == tile && sh.home_slot == chosen; }),
            st.naval_units.end());
    }
    sl = BuildingSlot{};
    sl.type = bt;
    sl.build_progress = 1.0f;
    sl.operational = true;
    selected_tile = tile;
    selected_slot = chosen;
    recompute_supply_zones(st);
    return true;
}

bool WorldEditor::remove_building(GameState& st, TileId tile, int slot) {
    if (!is_valid_tile(st, tile) || slot < 0 || slot >= kMaxBuildingSlots) return false;
    auto& sl = st.tiles[tile].slots[slot];
    if (sl.type == BuildingType::None) return false;

    begin_stroke(st);
    if (sl.type == BuildingType::Airport) {
        st.air_units.erase(
            std::remove_if(st.air_units.begin(), st.air_units.end(),
                           [tile, slot](const AirUnit& a) { return a.home_tile == tile && a.home_slot == slot; }),
            st.air_units.end());
    } else if (sl.type == BuildingType::Seaport) {
        for (auto& sh : st.naval_units) {
            if (sh.home_tile == tile && sh.home_slot == slot) {
                sh.home_tile = kInvalidTile;
                sh.home_slot = 0;
            }
        }
    }
    sl = BuildingSlot{};
    recompute_supply_zones(st);
    return true;
}

bool WorldEditor::adjust_silo_warheads(GameState& st, TileId tile, int slot, int delta) {
    if (!is_valid_tile(st, tile) || slot < 0 || slot >= kMaxBuildingSlots) return false;
    auto& sl = st.tiles[tile].slots[slot];
    if (sl.type != BuildingType::MissileSilo) return false;
    int nv = clamp_val(sl.warhead_count + delta, 0, 10);
    if (nv == sl.warhead_count) return false;
    begin_stroke(st);
    sl.warhead_count = nv;
    return true;
}

bool WorldEditor::place_division(GameState& st, TileId tile, NationId owner, float light, float heavy) {
    if (!is_valid_tile(st, tile) || !st.find_nation(owner)) return false;
    if (st.tiles[tile].biome == Biome::Water) return false;
    float cl = (light >= Division::kMinAliveUnits) ? std::max(0.0f, light) : 0.0f;
    float ch = (heavy >= Division::kMinAliveUnits) ? std::max(0.0f, heavy) : 0.0f;
    if (cl <= 0.0f && ch <= 0.0f) return false;

    begin_stroke(st);
    Division d;
    d.id = st.next_div_id++;
    d.owner = owner;
    d.tile = tile;
    d.light_count = cl;
    d.heavy_count = ch;
    st.divisions.push_back(d);
    refresh_nation_counts(st);
    return true;
}

bool WorldEditor::place_ship(GameState& st, TileId tile, NationId owner, NavalUnitType type) {
    if (!is_valid_tile(st, tile) || !st.find_nation(owner)) return false;
    if (st.tiles[tile].biome != Biome::Water) return false; // STRICT water-only!

    // Auto-link to nearest Seaport of owner with capacity if available
    TileId best_port = kInvalidTile;
    int best_slot = 0;
    float best_d = 1e9f;
    for (const auto& t : st.tiles) {
        if (t.owner != owner || !t.is_coastal) continue;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].type == BuildingType::Seaport && t.slots[s].operational &&
                st.count_naval_at_slot(t.id, s) < kDockCapacity) {
                float d = geodesic_dist(t.center, st.tiles[tile].center);
                if (d < best_d) { best_d = d; best_port = t.id; best_slot = s; }
            }
        }
    }

    begin_stroke(st);
    NavalUnit nu;
    nu.id = st.next_naval_id++;
    nu.owner = owner;
    nu.type = type;
    nu.home_tile = best_port;
    nu.home_slot = best_slot;
    nu.current_tile = tile;
    nu.max_hp = (type == NavalUnitType::Warship) ? 140.0f : 75.0f;
    nu.hp = nu.max_hp;
    st.naval_units.push_back(nu);
    return true;
}

bool WorldEditor::place_aircraft(GameState& st, TileId tile, NationId owner, AirUnitType type) {
    if (!is_valid_tile(st, tile) || !st.find_nation(owner)) return false;
    const auto& t = st.tiles[tile];
    if (t.owner != owner || t.biome == Biome::Water) return false;
    int free_ap = -1;
    for (int s = 0; s < kMaxBuildingSlots; ++s) {
        if (t.slots[s].type == BuildingType::Airport && t.slots[s].operational &&
            st.count_air_at_slot(tile, s) < kHangarCapacity) {
            free_ap = s;
            break;
        }
    }
    if (free_ap < 0) return false;

    begin_stroke(st);
    AirUnit au;
    au.id = st.next_air_id++;
    au.owner = owner;
    au.type = type;
    au.home_tile = tile;
    au.home_slot = free_ap;
    au.state = AirState::Idle;
    au.pos_sphere = t.center;
    st.air_units.push_back(au);
    return true;
}

bool WorldEditor::erase_units_on_tile(GameState& st, TileId tile) {
    if (!is_valid_tile(st, tile)) return false;
    size_t d0 = st.divisions.size();
    size_t s0 = st.naval_units.size();
    size_t a0 = st.air_units.size();

    GameState backup = st;
    if (st.tiles[tile].biome == Biome::Water) {
        st.naval_units.erase(
            std::remove_if(st.naval_units.begin(), st.naval_units.end(),
                           [tile](const NavalUnit& sh) { return sh.current_tile == tile; }),
            st.naval_units.end());
    } else {
        st.divisions.erase(
            std::remove_if(st.divisions.begin(), st.divisions.end(),
                           [tile](const Division& d) { return d.tile == tile; }),
            st.divisions.end());
        if (st.divisions.size() == d0) {
            st.air_units.erase(
                std::remove_if(st.air_units.begin(), st.air_units.end(),
                               [tile](const AirUnit& a) { return a.home_tile == tile; }),
                st.air_units.end());
        }
    }
    bool changed = (st.divisions.size() != d0 || st.naval_units.size() != s0 || st.air_units.size() != a0);
    if (changed) {
        push_snapshot(undo_stack_, backup);
        redo_stack_.clear();
        refresh_nation_counts(st);
    }
    return changed;
}

void WorldEditor::set_diplomacy_status(GameState& st, NationId a, NationId b, DiploStatus status) {
    if (a == b || !st.find_nation(a) || !st.find_nation(b)) return;
    begin_stroke(st);
    if (auto* p = st.diplomacy.get_pair(a, b)) {
        p->status = status;
        if (status == DiploStatus::Ally) {
            p->access_a_to_b = true;
            p->access_b_to_a = true;
        } else if (status == DiploStatus::War) {
            p->access_a_to_b = false;
            p->access_b_to_a = false;
            p->nap_timer = 0.0f;
        }
    }
    recompute_supply_zones(st);
}

void WorldEditor::set_diplomacy_access(GameState& st, NationId a, NationId b, bool a_to_b, bool b_to_a) {
    if (a == b || !st.find_nation(a) || !st.find_nation(b)) return;
    begin_stroke(st);
    st.diplomacy.set_access(a, b, a_to_b, b_to_a);
}

void WorldEditor::set_diplomacy_nap(GameState& st, NationId a, NationId b, float duration_sec) {
    if (a == b || !st.find_nation(a) || !st.find_nation(b)) return;
    begin_stroke(st);
    if (auto* p = st.diplomacy.get_pair(a, b)) {
        p->nap_timer = std::max(0.0f, duration_sec);
    }
}

void WorldEditor::set_diplomacy_relation(GameState& st, NationId a, NationId b, float relation) {
    if (a == b || !st.find_nation(a) || !st.find_nation(b)) return;
    if (auto* p = st.diplomacy.get_pair(a, b)) {
        p->relation = clamp_val(relation, -100.0f, 100.0f);
    }
}

void WorldEditor::refresh_nation_counts(GameState& st) const {
    for (auto& n : st.nations) {
        n.tile_count = 0;
        n.division_count = 0;
        n.total_light = 0.0f;
        n.total_heavy = 0.0f;
        bool cap_ok = (n.capital_tile >= 0 && n.capital_tile < static_cast<TileId>(st.tiles.size()) &&
                       st.tiles[n.capital_tile].owner == n.id);
        if (!cap_ok) n.capital_tile = kInvalidTile;
    }
    for (const auto& t : st.tiles) {
        if (t.owner == kNeutralNation) continue;
        if (auto* n = st.find_nation(t.owner)) {
            n->tile_count += 1;
            if (n->capital_tile == kInvalidTile) n->capital_tile = t.id;
        }
    }
    for (const auto& d : st.divisions) {
        if (auto* n = st.find_nation(d.owner)) {
            n->division_count += 1;
            n->total_light += d.light_count;
            n->total_heavy += d.heavy_count;
        }
    }
}

void WorldEditor::refresh_topology(GameState& st) {
    update_coastal_flags(st);

    // Validate Seaports: remove any Seaport no longer bordering Water + its ships
    for (auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.is_coastal) continue;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].type == BuildingType::Seaport) {
                TileId tid = t.id;
                st.naval_units.erase(
                    std::remove_if(st.naval_units.begin(), st.naval_units.end(),
                                   [tid, s](const NavalUnit& sh) { return sh.home_tile == tid && sh.home_slot == s; }),
                    st.naval_units.end());
                t.slots[s] = BuildingSlot{};
            }
        }
    }

    // Keep ships strictly on Water tiles
    st.naval_units.erase(
        std::remove_if(st.naval_units.begin(), st.naval_units.end(),
                       [&st](const NavalUnit& sh) {
                           return !is_valid_tile(st, sh.current_tile) ||
                                  st.tiles[sh.current_tile].biome != Biome::Water;
                       }),
        st.naval_units.end());

    st.sanitize_divisions();
    recompute_supply_zones(st);
    refresh_nation_counts(st);
}

void WorldEditor::ensure_valid_selection(const GameState& st) {
    if (!st.find_nation(selected_nation)) {
        selected_nation = st.nations.empty() ? 0 : st.nations.front().id;
    }
    if (!st.find_nation(diplo_a)) diplo_a = st.nations.empty() ? 0 : st.nations.front().id;
    if (!st.find_nation(diplo_b) || diplo_b == diplo_a) {
        diplo_b = 0;
        for (const auto& n : st.nations) {
            if (n.id != diplo_a) { diplo_b = n.id; break; }
        }
    }
    if (!is_valid_tile(st, selected_tile)) selected_tile = kInvalidTile;
}

ScenarioValidation WorldEditor::validate_scenario(const GameState& st) const {
    ScenarioValidation v;
    if (st.nations.size() < 2) {
        v.warnings.push_back("На карте меньше 2 стран");
    }
    int playable_cnt = 0;
    for (const auto& n : st.nations) {
        if (n.playable) ++playable_cnt;
        int tc = 0;
        for (const auto& t : st.tiles) if (t.owner == n.id) ++tc;
        if (tc == 0) {
            v.warnings.push_back("У страны \"" + n.name + "\" 0 гексов");
        }
    }
    if (!st.nations.empty() && playable_cnt == 0) {
        v.warnings.push_back("Нет ни одной страны, доступной игроку");
    }
    v.has_warnings = !v.warnings.empty();
    return v;
}

void WorldEditor::prepare_for_play(GameState& st, NationId human_nation) const {
    st.sim_time = 0.0f;
    st.tick_count = 0;
    st.game_over = false;
    st.winner_id = kNeutralNation;
    st.missiles.clear();
    st.vfx_events.clear();

    for (auto& t : st.tiles) {
        t.capturing_nation = kNeutralNation;
        t.capture_progress = 0.0f;
        t.stabilization_timer = 0.0f;
        t.scorch_timer = 0.0f;
    }
    for (auto& d : st.divisions) {
        d.path.clear();
        d.waypoints.clear();
        d.next_tile = kInvalidTile;
        d.move_progress = 0.0f;
        d.in_combat = false;
        d.waiting_capture = false;
    }
    for (auto& n : st.nations) {
        n.controller = (n.id == human_nation) ? ControllerType::Human : ControllerType::AI;
        n.controller_peer_id = (n.id == human_nation) ? kPeerHost : kPeerAi;
        n.disconnected_human = false;
        n.alive = true;
    }

    // Recalculate coastal flags, supply zones & distribute starting resources
    const_cast<WorldEditor*>(this)->refresh_topology(st);
    for (const auto& n : st.nations) {
        size_t total_t = 0;
        for (const auto& z : st.zones) if (z.nation_id == n.id) total_t += z.tiles.size();
        if (total_t == 0) continue;
        for (auto& z : st.zones) {
            if (z.nation_id != n.id) continue;
            float frac = static_cast<float>(z.tiles.size()) / static_cast<float>(total_t);
            z.metal = std::max(0.0f, std::round(n.start_metal * frac));
            z.energy = clamp_val(std::round(n.start_energy * frac), 0.0f, z.energy_cap);
        }
    }
    st.stats_history.clear();
    st.action_history.clear();
    st.record_stats_sample();
    st.next_stats_sample_time = 5.0f;
}

} // namespace ch
