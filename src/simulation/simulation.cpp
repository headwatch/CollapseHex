#include "simulation/simulation.hpp"
#include "mods/mod_manager.hpp"
#include "simulation/combat.hpp"
#include "simulation/logistics.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace ch {

namespace {

bool enqueue_tile_recruit(GameState& state, TileId tid, NationId issuer, bool is_heavy) {
    if (check_recruit_on_tile(state, tid, issuer, is_heavy) != RecruitBlockReason::Ok) return false;
    int nation_orders = 0;
    for (const auto& o : state.recruit_orders) {
        if (o.owner == issuer) ++nation_orders;
    }
    if (nation_orders >= 256) return false;
    TileState& tile = state.tiles[static_cast<size_t>(tid)];
    auto* z = state.find_zone(tile.zone_id);
    if (!z) return false;
    float cost = state.effective_metal_cost(is_heavy ? kHeavyDivMetalCost : kLightDivMetalCost);
    if (z->metal < cost) return false;
    z->metal -= cost;
    tile.recruit_pool = std::max(0.0f, tile.recruit_pool - kTileRecruitBatchDrain);
    RecruitOrder ord;
    ord.id = state.next_recruit_order_id++;
    ord.owner = issuer;
    ord.tile = tid;
    ord.is_heavy = is_heavy;
    ord.progress_timer = 0.0f;
    ord.active = false;
    state.recruit_orders.push_back(ord);
    assign_active_recruit_orders(state);
    return true;
}

TileId pick_best_recruit_tile_in_range(const GameState& state, TileId origin_tile, NationId owner, bool is_heavy,
                                       bool allow_busy_queue = false) {
    if (origin_tile < 0 || origin_tile >= static_cast<TileId>(state.tiles.size())) return kInvalidTile;
    const TileState& origin = state.tiles[static_cast<size_t>(origin_tile)];
    struct Node { TileId id; int dist; };
    Node queue[64];
    int head = 0, tail = 0;
    TileId visited[64];
    int vis_count = 0;
    queue[tail++] = {origin_tile, 0};
    visited[vis_count++] = origin_tile;

    TileId best = kInvalidTile;
    float best_score = -1e9f;
    while (head < tail) {
        Node cur = queue[head++];
        const TileState& ct = state.tiles[static_cast<size_t>(cur.id)];
        if (ct.biome != Biome::Water && ct.owner == owner && ct.zone_id == origin.zone_id) {
            int qtot = static_cast<int>(ct.recruit_queue_light) + static_cast<int>(ct.recruit_queue_heavy);
            if ((allow_busy_queue || qtot == 0) &&
                check_recruit_on_tile(state, ct.id, owner, is_heavy) == RecruitBlockReason::Ok) {
                float score = ct.recruit_pool * 2.0f - static_cast<float>(qtot) * 20.0f -
                              static_cast<float>(cur.dist) * 0.5f;
                if (score > best_score) {
                    best_score = score;
                    best = ct.id;
                }
            }
        }
        if (cur.dist >= kRecruitFieldRadius) continue;
        for (TileId nb : ct.neighbors) {
            if (nb < 0 || nb >= static_cast<TileId>(state.tiles.size())) continue;
            bool seen = false;
            for (int i = 0; i < vis_count; ++i) {
                if (visited[i] == nb) { seen = true; break; }
            }
            if (seen || vis_count >= 64 || tail >= 64) continue;
            visited[vis_count++] = nb;
            queue[tail++] = {nb, cur.dist + 1};
        }
    }
    return best;
}

} // namespace

void Simulation::init_from_world(const GeneratedWorld& world, NationId human_nation_id) {
    state_ = GameState{};
    state_.freq_n = world.mesh.freq_n;
    state_.avg_tile_radius = world.mesh.avg_tile_radius;
    state_.rng.reseed(world.mesh.freq_n * 1337ULL + world.nations.size() * 97ULL + 42ULL);

    const int n_tiles = static_cast<int>(world.mesh.tiles.size());
    state_.tiles.resize(n_tiles);
    for (int i = 0; i < n_tiles; ++i) {
        TileState ts;
        ts.id = world.mesh.tiles[i].id;
        ts.center = world.mesh.tiles[i].center;
        ts.corners = world.mesh.tiles[i].corners;
        ts.neighbors = world.mesh.tiles[i].neighbors;
        ts.is_pentagon = world.mesh.tiles[i].is_pentagon;
        ts.biome = world.biomes[i];
        ts.elevation = world.elevations[i];
        ts.deposit = (static_cast<size_t>(i) < world.deposits.size()) ? world.deposits[i] : DepositRichness::Normal;
        ts.is_coastal = world.is_coastal[i];
        state_.tiles[i] = std::move(ts);
    }

    for (const auto& ni : world.nations) {
        Nation nat;
        nat.id = ni.id;
        nat.name = ni.name;
        nat.color = ni.color;
        nat.controller = (ni.id == human_nation_id) ? ControllerType::Human : ControllerType::AI;
        nat.controller_peer_id = (ni.id == human_nation_id) ? kPeerHost : kPeerAi;
        nat.disconnected_human = false;
        nat.alive = true;
        nat.capital_tile = ni.capital_tile;
        state_.nations.push_back(nat);

        TileId mine_tile = ni.capital_tile;
        TileId fac_tile = ni.capital_tile;
        TileId rea_tile = ni.capital_tile;
        TileId bar_tile = ni.capital_tile;

        for (TileId tid : ni.tiles) {
            state_.tiles[tid].owner = ni.id;
            if (state_.tiles[tid].biome == Biome::Highlands) mine_tile = tid;
        }
        if (ni.tiles.size() >= 2) fac_tile = ni.tiles[1];
        if (ni.tiles.size() >= 3) rea_tile = ni.tiles[2];
        if (ni.tiles.size() >= 4) bar_tile = ni.tiles[3];

        auto place_op = [&](TileId tid, BuildingType bt) {
            auto& slots = state_.tiles[tid].slots;
            for (auto& s : slots) {
                if (s.type == BuildingType::None) {
                    s.type = bt;
                    s.build_progress = 1.0f;
                    s.operational = true;
                    return;
                }
            }
        };
        place_op(mine_tile, BuildingType::Mine);
        place_op(fac_tile, BuildingType::Factory);
        place_op(rea_tile, BuildingType::Reactor);
        place_op(bar_tile, BuildingType::Barracks);

        // Two starting light divisions (18 light units each)
        Division d1;
        d1.id = state_.next_div_id++;
        d1.owner = ni.id;
        d1.tile = ni.capital_tile;
        d1.light_count = 18.0f;
        state_.divisions.push_back(d1);

        Division d2;
        d2.id = state_.next_div_id++;
        d2.owner = ni.id;
        d2.tile = ni.tiles.size() >= 2 ? ni.tiles[1] : ni.capital_tile;
        d2.light_count = 18.0f;
        state_.divisions.push_back(d2);
    }

    recompute_supply_zones(state_);
    state_.diplomacy.init_for_nations(state_.nations);
    const auto& rdef = get_economy_richness_def(state_.economy_richness);
    for (auto& z : state_.zones) {
        z.metal = std::round(95.0f * rdef.start_res_mult);
        z.energy = clamp_val(std::round(110.0f * rdef.start_res_mult), 0.0f, z.energy_cap);
    }
    if (mod_mgr_) {
        mod_mgr_->apply_to_game_state(state_);
    }
    for (const auto& cr : state_.custom_resource_defs) {
        for (const auto& n : state_.nations) {
            state_.set_nation_resource(n.id, cr.id, cr.start_amount);
        }
    }
    tick_economy(0.0f);
    aggregate_nation_stats();
    state_.stats_history.clear();
    state_.action_history.clear();
    state_.record_stats_sample();
    state_.next_stats_sample_time = 5.0f;
}

void Simulation::new_game(const WorldGenConfig& cfg, NationId human_nation_id) {
    GeneratedWorld world = generate_world(cfg);
    init_from_world(world, human_nation_id);
    state_.seed = cfg.seed;
    state_.seed_text = cfg.seed_text.empty() ? std::to_string(cfg.seed) : cfg.seed_text;
    state_.water_fraction = clamp_val(cfg.water_fraction, 0.0f, 1.0f);
    state_.highland_fraction = clamp_val(cfg.highland_fraction, 0.0f, 1.0f);
    state_.neutral_fraction = clamp_val(cfg.neutral_fraction, 0.0f, 1.0f);
    state_.continent_scale = clamp_val(cfg.continent_scale, 0.4f, 2.4f);
    state_.polar_ocean_bias = clamp_val(cfg.polar_ocean_bias, 0.0f, 0.50f);
    state_.deposit_richness_bias = clamp_val(cfg.deposit_richness_bias, 0.0f, 2.0f);
    state_.economy_richness = cfg.economy_richness;
    const auto& rdef = get_economy_richness_def(state_.economy_richness);
    for (auto& z : state_.zones) {
        z.metal = std::round(95.0f * rdef.start_res_mult);
        z.energy = clamp_val(std::round(110.0f * rdef.start_res_mult), 0.0f, z.energy_cap);
    }
    if (mod_mgr_ && mod_mgr_->hook_on_generate_world(state_, cfg)) {
        const size_t n_tiles = state_.tiles.size();
        for (size_t i = 0; i < n_tiles; ++i) {
            auto& t = state_.tiles[i];
            t.is_coastal = false;
            if (t.biome == Biome::Water) continue;
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && static_cast<size_t>(nb) < n_tiles && state_.tiles[static_cast<size_t>(nb)].biome == Biome::Water) {
                    t.is_coastal = true;
                    break;
                }
            }
        }
        recompute_supply_zones(state_);
        state_.diplomacy.init_for_nations(state_.nations);
        for (const auto& cr : state_.custom_resource_defs) {
            for (const auto& n : state_.nations) {
                if (state_.nation_custom_resources[n.id].find(cr.id) == state_.nation_custom_resources[n.id].end()) {
                    state_.set_nation_resource(n.id, cr.id, cr.start_amount);
                }
            }
        }
        state_.planet_mesh_dirty = true;
    }
    tick_economy(0.0f);
    aggregate_nation_stats();
    state_.stats_history.clear();
    state_.action_history.clear();
    state_.record_stats_sample();
    state_.next_stats_sample_time = 5.0f;
}

bool Simulation::apply_command(const GameCommand& cmd, NationId issuer) {
    if (mod_mgr_) {
        auto hr = mod_mgr_->hook_on_command(state_, cmd, issuer);
        if (hr == mods::CommandHookResult::Vetoed) return false;
        if (hr == mods::CommandHookResult::Handled) return true;
    }
    auto unique_div_ids = [](const std::vector<DivisionId>& src) {
        std::vector<DivisionId> out;
        out.reserve(src.size());
        std::unordered_set<DivisionId> seen;
        for (DivisionId id : src) {
            if (seen.insert(id).second) out.push_back(id);
        }
        return out;
    };

    switch (cmd.type) {
        case CommandType::CustomizeNation: {
            if (issuer == kNeutralNation) return false;
            if (cmd.nation_id != 0 && cmd.nation_id != issuer) return false;
            if (!std::isfinite(cmd.color.r) || !std::isfinite(cmd.color.g) || !std::isfinite(cmd.color.b)) {
                return false;
            }
            if (auto* nat = state_.find_nation(issuer)) {
                std::string old_name = nat->name;
                if (!cmd.text.empty()) {
                    nat->name = cmd.text.substr(0, 48);
                }
                nat->color.r = clamp_val(cmd.color.r, 0.0f, 1.0f);
                nat->color.g = clamp_val(cmd.color.g, 0.0f, 1.0f);
                nat->color.b = clamp_val(cmd.color.b, 0.0f, 1.0f);
                nat->color.a = 1.0f;
                if (state_.sim_time > 0.1f && old_name != nat->name) {
                    state_.push_history(HistoryCategory::Diplomacy, issuer,
                                        "Переименование: " + old_name + " -> " + nat->name);
                }
                return true;
            }
            return false;
        }

        case CommandType::MoveDivisions: {
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (state_.tiles[cmd.target_tile].biome == Biome::Water) return false;
            bool any = false;
            for (DivisionId did : unique_div_ids(cmd.div_ids)) {
                auto* d = state_.find_division(did);
                if (!d || d->owner != issuer || d->embarked) continue;
                d->merge_target_id = 0;
                d->waypoints.clear();
                d->waiting_capture = false;
                if (d->tile == cmd.target_tile) {
                    d->path.clear();
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                    any = true;
                    continue;
                }
                auto p = find_land_path(state_, d->tile, cmd.target_tile, issuer);
                if (!p.empty()) {
                    d->path = std::move(p);
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                    any = true;
                }
            }
            return any;
        }

        case CommandType::DistributeFrontline: {
            if (cmd.path_tiles.empty() || cmd.div_ids.empty()) return false;
            // Filter valid land tiles
            std::vector<TileId> line;
            for (TileId t : cmd.path_tiles) {
                if (t >= 0 && t < static_cast<TileId>(state_.tiles.size()) &&
                    state_.tiles[t].biome != Biome::Water) {
                    if (line.empty() || line.back() != t) line.push_back(t);
                }
            }
            if (line.empty()) return false;

            std::vector<Division*> divs;
            for (DivisionId did : unique_div_ids(cmd.div_ids)) {
                if (auto* d = state_.find_division(did)) {
                    if (d->owner == issuer && !d->embarked) divs.push_back(d);
                }
            }
            if (divs.empty()) return false;

            // Compute evenly spaced target hexes along the frontline trajectory
            std::vector<TileId> targets(divs.size(), line[0]);
            for (size_t i = 0; i < divs.size(); ++i) {
                if (divs.size() == 1 || line.size() == 1) {
                    targets[i] = line[i % line.size()];
                } else {
                    float t = static_cast<float>(i) / static_cast<float>(divs.size() - 1);
                    size_t idx = static_cast<size_t>(std::lround(t * (line.size() - 1)));
                    targets[i] = line[std::min(idx, line.size() - 1)];
                }
            }

            // Greedy assignment minimizing total geodesic crossing distance
            std::vector<uint8_t> used(divs.size(), 0);
            for (size_t ti = 0; ti < targets.size(); ++ti) {
                TileId dst = targets[ti];
                size_t best_di = 0;
                float best_d = 1e9f;
                for (size_t di = 0; di < divs.size(); ++di) {
                    if (used[di]) continue;
                    float dist = geodesic_dist(state_.tiles[divs[di]->tile].center, state_.tiles[dst].center);
                    if (dist < best_d) {
                        best_d = dist;
                        best_di = di;
                    }
                }
                used[best_di] = 1;
                Division* d = divs[best_di];
                d->merge_target_id = 0;
                d->waypoints.clear();
                d->waiting_capture = false;
                if (d->tile == dst) {
                    d->path.clear();
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                } else {
                    d->path = find_land_path(state_, d->tile, dst, issuer);
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                }
            }
            return true;
        }

        case CommandType::RallyMergeDivisions: {
            auto* anchor = state_.find_division(cmd.anchor_div_id);
            if (!anchor || anchor->owner != issuer || anchor->embarked) return false;
            bool any = false;
            for (DivisionId did : unique_div_ids(cmd.div_ids)) {
                if (did == anchor->id) continue;
                auto* d = state_.find_division(did);
                if (!d || d->owner != issuer || d->embarked) continue;
                d->merge_target_id = anchor->id;
                d->waypoints.clear();
                d->waiting_capture = false;
                if (d->tile == anchor->tile) {
                    anchor->light_count += d->light_count;
                    anchor->heavy_count += d->heavy_count;
                    d->light_count = 0.0f;
                    d->heavy_count = 0.0f;
                } else {
                    d->path = find_land_path(state_, d->tile, anchor->tile, issuer);
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                }
                any = true;
            }
            state_.sanitize_divisions();
            return any;
        }

        case CommandType::SplitDivision: {
            if (cmd.div_ids.empty()) return false;
            auto* src = state_.find_division(cmd.div_ids[0]);
            if (!src || src->owner != issuer || src->embarked) return false;
            if (!std::isfinite(cmd.split_light) || !std::isfinite(cmd.split_heavy) ||
                cmd.split_light < 0.0f || cmd.split_heavy < 0.0f) {
                return false;
            }
            float sl = clamp_val(std::round(cmd.split_light), 0.0f, src->light_count);
            float sh = clamp_val(std::round(cmd.split_heavy), 0.0f, src->heavy_count);
            if ((sl < Division::kMinAliveUnits && sh < Division::kMinAliveUnits) ||
                ((src->light_count - sl) < Division::kMinAliveUnits &&
                 (src->heavy_count - sh) < Division::kMinAliveUnits)) {
                return false;
            }

            src->light_count -= sl;
            src->heavy_count -= sh;
            Division nd;
            nd.id = state_.next_div_id++;
            nd.owner = issuer;
            nd.tile = src->tile;
            nd.light_count = sl;
            nd.heavy_count = sh;
            state_.divisions.push_back(nd);
            state_.sanitize_divisions();
            return true;
        }

        case CommandType::SplitByType: {
            bool any = false;
            std::vector<Division> spawned;
            for (DivisionId did : unique_div_ids(cmd.div_ids)) {
                auto* d = state_.find_division(did);
                if (!d || d->owner != issuer || d->embarked) continue;
                if (d->displayed_light() >= 1 && d->displayed_heavy() >= 1) {
                    Division heavy_div;
                    heavy_div.id = state_.next_div_id++;
                    heavy_div.owner = issuer;
                    heavy_div.tile = d->tile;
                    heavy_div.light_count = 0.0f;
                    heavy_div.heavy_count = d->heavy_count;
                    d->heavy_count = 0.0f;
                    spawned.push_back(heavy_div);
                    any = true;
                }
            }
            for (auto& nd : spawned) state_.divisions.push_back(nd);
            state_.sanitize_divisions();
            return any;
        }

        case CommandType::EqualizeDivisions: {
            std::vector<Division*> divs;
            float sum_l = 0.0f, sum_h = 0.0f;
            for (DivisionId did : unique_div_ids(cmd.div_ids)) {
                auto* d = state_.find_division(did);
                if (!d || d->owner != issuer || d->embarked || d->is_empty()) continue;
                divs.push_back(d);
                sum_l += d->light_count;
                sum_h += d->heavy_count;
            }
            if (divs.size() < 2) return false;
            int tot_l = static_cast<int>(std::lround(sum_l));
            int tot_h = static_cast<int>(std::lround(sum_h));
            if (tot_l + tot_h <= 0) return false;
            int n = static_cast<int>(divs.size());
            int base_l = tot_l / n, rem_l = tot_l % n;
            int base_h = tot_h / n, rem_h = tot_h % n;
            for (int i = 0; i < n; ++i) {
                divs[i]->light_count = static_cast<float>(base_l + (i < rem_l ? 1 : 0));
                divs[i]->heavy_count = static_cast<float>(base_h + (i < rem_h ? 1 : 0));
            }
            state_.sanitize_divisions();
            return true;
        }

        case CommandType::BuildStructure: {
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            TileState& tile = state_.tiles[cmd.tile];
            auto bt = static_cast<BuildingType>(cmd.sub_type);
            if (!state_.is_building_available(bt)) return false;

            const DynamicBuildingDef* dyn_def = (bt == BuildingType::DynamicMod && !cmd.text.empty())
                                                ? state_.find_dynamic_building(cmd.text)
                                                : nullptr;
            if (bt == BuildingType::DynamicMod && !dyn_def) return false;

            const bool water_only = dyn_def ? dyn_def->water_only : state_.get_building_water_only(bt);
            const bool req_coastal = dyn_def ? dyn_def->requires_coastal : state_.get_building_requires_coastal(bt);
            const float base_cost = dyn_def ? dyn_def->metal_cost : state_.get_building_metal_cost(bt);
            float eff_cost = state_.effective_metal_cost(base_cost);

            if (dyn_def) {
                for (const auto& [rid, rcost] : dyn_def->resource_costs) {
                    if (state_.get_nation_resource(issuer, rid) + 1e-4f < rcost) return false;
                }
            }
            auto deduct_dyn_res = [&]() {
                if (!dyn_def) return;
                for (const auto& [rid, rcost] : dyn_def->resource_costs) {
                    state_.add_nation_resource(issuer, rid, -rcost);
                }
            };

            if (water_only) {
                if (!state_.is_water_adjacent_to_nation(cmd.tile, issuer)) return false;
                int chosen_slot = (cmd.slot >= 0 && cmd.slot < kMaxBuildingSlots &&
                                   tile.slots[cmd.slot].type == BuildingType::None) ? cmd.slot : -1;
                if (chosen_slot < 0) {
                    for (int s = 0; s < kMaxBuildingSlots; ++s) {
                        if (tile.slots[s].type == BuildingType::None) {
                            chosen_slot = s;
                            break;
                        }
                    }
                }
                if (chosen_slot < 0) return false;
                SupplyZone* z = state_.find_adjacent_owned_zone(cmd.tile, issuer);
                if (!z || z->metal < eff_cost) return false;

                z->metal -= eff_cost;
                deduct_dyn_res();
                auto& slot = tile.slots[chosen_slot];
                slot = BuildingSlot{};
                slot.type = bt;
                if (dyn_def) slot.custom_id = dyn_def->id;
                slot.slot_owner = issuer;
                slot.build_progress = 0.0f;
                slot.operational = false;
                state_.push_sound_cue("build_start");
                return true;
            }

            if (tile.biome == Biome::Water || tile.owner != issuer) return false;
            // Strict stabilization cooldown prevents building right after capture!
            if (tile.stabilization_timer > 0.0f) return false;
            if (req_coastal && !tile.is_coastal) return false;

            // Auto-select requested slot if free, otherwise pick first free slot (0..2)
            int chosen_slot = (cmd.slot >= 0 && cmd.slot < kMaxBuildingSlots &&
                               tile.slots[cmd.slot].type == BuildingType::None) ? cmd.slot : -1;
            if (chosen_slot < 0) {
                for (int s = 0; s < kMaxBuildingSlots; ++s) {
                    if (tile.slots[s].type == BuildingType::None) {
                        chosen_slot = s;
                        break;
                    }
                }
            }
            if (chosen_slot < 0) return false;

            SupplyZone* z = state_.find_zone(tile.zone_id);
            if (!z || z->metal < eff_cost) return false;

            z->metal -= eff_cost;
            deduct_dyn_res();
            auto& slot = tile.slots[chosen_slot];
            slot = BuildingSlot{};
            slot.type = bt;
            if (dyn_def) slot.custom_id = dyn_def->id;
            slot.slot_owner = issuer;
            slot.build_progress = 0.0f;
            slot.operational = false;
            state_.push_sound_cue("build_start");
            return true;
        }

        case CommandType::DemolishStructure: {
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.slot < 0 || cmd.slot >= kMaxBuildingSlots) return false;
            TileState& tile = state_.tiles[cmd.tile];
            auto& slot = tile.slots[cmd.slot];
            if (slot.type == BuildingType::None) return false;

            if (tile.biome == Biome::Water) {
                if (!state_.get_building_water_only(slot.type) || slot.slot_owner != issuer) return false;
                if (auto* z = state_.find_adjacent_owned_zone(cmd.tile, issuer)) {
                    z->metal += state_.effective_metal_cost(state_.get_building_metal_cost(slot.type)) * 0.4f;
                }
                slot = BuildingSlot{};
                return true;
            }

            if (tile.owner != issuer) return false;

            const BuildingType old_type = slot.type;
            const ZoneId z_id = tile.zone_id;
            if (auto* z = state_.find_zone(z_id)) {
                z->metal += state_.effective_metal_cost(state_.get_building_metal_cost(old_type)) * 0.4f;
            }
            slot = BuildingSlot{}; // cancels production queue / warheads immediately

            // Rebase Airport units to nearest free hangar in same zone (or disband safely with warning)
            if (old_type == BuildingType::Airport) {
                int disbanded = 0;
                for (auto& a : state_.air_units) {
                    if (a.state == AirState::Destroyed || a.home_tile != cmd.tile || a.home_slot != cmd.slot) continue;
                    TileId best_t = kInvalidTile;
                    int best_s = -1;
                    float best_d = 1e9f;
                    for (const auto& t2 : state_.tiles) {
                        if (t2.owner != issuer || t2.zone_id != z_id) continue;
                        for (int s2 = 0; s2 < kMaxBuildingSlots; ++s2) {
                            if (t2.slots[s2].type == BuildingType::Airport && t2.slots[s2].operational &&
                                state_.count_air_at_slot(t2.id, s2) < kHangarCapacity) {
                                float d = geodesic_dist(tile.center, t2.center);
                                if (d < best_d) { best_d = d; best_t = t2.id; best_s = s2; }
                            }
                        }
                    }
                    if (best_t != kInvalidTile) {
                        a.home_tile = best_t;
                        a.home_slot = best_s;
                        if (a.state == AirState::Idle) a.pos_sphere = state_.tiles[best_t].center;
                    } else {
                        if (a.embarked_div_id != 0) {
                            if (auto* dv = state_.find_division(a.embarked_div_id)) {
                                dv->embarked = false;
                                dv->tile = cmd.tile;
                            }
                            a.embarked_div_id = 0;
                        }
                        a.state = AirState::Destroyed;
                        ++disbanded;
                    }
                }
                state_.air_units.erase(
                    std::remove_if(state_.air_units.begin(), state_.air_units.end(),
                                   [](const AirUnit& a) { return a.state == AirState::Destroyed; }),
                    state_.air_units.end());
                if (disbanded > 0) {
                    state_.diplomacy.push_event("Авиация распущена: нет свободных ангаров");
                }
            } else if (old_type == BuildingType::Seaport) {
                int disbanded = 0;
                for (auto& sh : state_.naval_units) {
                    if (sh.hp <= 0.0f || sh.home_tile != cmd.tile || sh.home_slot != cmd.slot) continue;
                    TileId best_t = kInvalidTile;
                    int best_s = -1;
                    float best_d = 1e9f;
                    for (const auto& t2 : state_.tiles) {
                        if (t2.owner != issuer || t2.zone_id != z_id || !t2.is_coastal) continue;
                        for (int s2 = 0; s2 < kMaxBuildingSlots; ++s2) {
                            if (t2.slots[s2].type == BuildingType::Seaport && t2.slots[s2].operational &&
                                state_.count_naval_at_slot(t2.id, s2) < kDockCapacity) {
                                float d = geodesic_dist(tile.center, t2.center);
                                if (d < best_d) { best_d = d; best_t = t2.id; best_s = s2; }
                            }
                        }
                    }
                    if (best_t != kInvalidTile) {
                        sh.home_tile = best_t;
                        sh.home_slot = best_s;
                        sh.logistics_active = false;
                    } else {
                        if (sh.embarked_div_id != 0) {
                            if (auto* dv = state_.find_division(sh.embarked_div_id)) {
                                dv->embarked = false;
                                dv->tile = cmd.tile;
                            }
                            sh.embarked_div_id = 0;
                        }
                        sh.hp = 0.0f;
                        ++disbanded;
                    }
                }
                state_.naval_units.erase(
                    std::remove_if(state_.naval_units.begin(), state_.naval_units.end(),
                                   [](const NavalUnit& s) { return s.hp <= 0.0f; }),
                    state_.naval_units.end());
                if (disbanded > 0) {
                    state_.diplomacy.push_event("Флот распущен: нет свободных доков");
                }
            }

            recompute_supply_zones(state_);
            tick_economy(0.0f);
            update_logistics(state_, 0.0f);
            aggregate_nation_stats();
            return true;
        }

        case CommandType::QueueWaypoints: {
            if (cmd.div_ids.empty()) return false;
            std::vector<TileId> clean;
            for (TileId t : cmd.path_tiles) {
                if (t < 0 || t >= static_cast<TileId>(state_.tiles.size())) continue;
                const TileState& ts = state_.tiles[t];
                if (ts.biome == Biome::Water || !state_.diplomacy.can_enter_territory(issuer, ts.owner)) continue;
                if (clean.empty() || clean.back() != t) clean.push_back(t);
            }
            if (clean.empty() && cmd.accept) return false;

            bool any = false;
            for (DivisionId did : unique_div_ids(cmd.div_ids)) {
                auto* d = state_.find_division(did);
                if (!d || d->owner != issuer || d->embarked) continue;
                d->merge_target_id = 0;
                if (!cmd.accept) {
                    d->waypoints.clear();
                    d->path.clear();
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                    d->waiting_capture = false;
                    any = true;
                    continue;
                }
                // Preserve current active destination as first waypoint if transitioning from plain Move
                if (d->waypoints.empty() && !d->path.empty()) {
                    d->waypoints.push_back(d->path.back());
                }
                for (TileId wt : clean) {
                    if (d->waypoints.size() >= 32) break;
                    if (!d->waypoints.empty() && d->waypoints.back() == wt) continue;
                    if (d->waypoints.empty() && d->tile == wt) continue;
                    d->waypoints.push_back(wt);
                }
                any = true;
            }
            return any;
        }

        case CommandType::ProduceDivision: {
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.slot < 0 || cmd.slot >= kMaxBuildingSlots) return false;
            TileState& tile = state_.tiles[cmd.tile];
            if (tile.owner != issuer) return false;
            auto& slot = tile.slots[cmd.slot];
            if (!slot.operational) return false;
            bool is_heavy = false;
            if (slot.type == BuildingType::Barracks) is_heavy = false;
            else if (slot.type == BuildingType::MilitaryFactory) is_heavy = true;
            else return false;
            return enqueue_tile_recruit(state_, cmd.tile, issuer, is_heavy);
        }

        case CommandType::RecruitDivision: {
            if (cmd.sub_type > 1) return false;
            return enqueue_tile_recruit(state_, cmd.tile, issuer, cmd.sub_type == 1);
        }

        case CommandType::BuildAirUnit: {
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.slot < 0 || cmd.slot >= kMaxBuildingSlots) return false;
            TileState& tile = state_.tiles[cmd.tile];
            if (tile.owner != issuer) return false;
            auto& slot = tile.slots[cmd.slot];
            if (slot.type != BuildingType::Airport || !slot.operational) return false;
            if (state_.count_air_at_slot(cmd.tile, cmd.slot) >= kHangarCapacity) return false;
            if (cmd.sub_type > 2) return false;
            if (state_.rules.is_air_type_disabled(static_cast<AirUnitType>(cmd.sub_type))) return false;
            auto* z = state_.find_zone(tile.zone_id);
            float cost = state_.effective_metal_cost(kAirMetalCost[cmd.sub_type]);
            if (!z || z->metal < cost) return false;
            z->metal -= cost;

            AirUnit au;
            au.id = state_.next_air_id++;
            au.owner = issuer;
            au.type = static_cast<AirUnitType>(cmd.sub_type);
            au.home_tile = cmd.tile;
            au.home_slot = cmd.slot;
            au.state = AirState::Idle;
            au.pos_sphere = tile.center;
            state_.air_units.push_back(au);
            return true;
        }

        case CommandType::BuildNavalUnit: {
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.slot < 0 || cmd.slot >= kMaxBuildingSlots) return false;
            TileState& tile = state_.tiles[cmd.tile];
            if (tile.owner != issuer) return false;
            auto& slot = tile.slots[cmd.slot];
            if (slot.type != BuildingType::Seaport || !slot.operational) return false;
            if (state_.count_naval_at_slot(cmd.tile, cmd.slot) >= kDockCapacity) return false;
            if (cmd.sub_type > 2) return false;
            if (state_.rules.is_naval_type_disabled(static_cast<NavalUnitType>(cmd.sub_type))) return false;
            auto* z = state_.find_zone(tile.zone_id);
            float cost = state_.effective_metal_cost(kNavalMetalCost[cmd.sub_type]);
            if (!z || z->metal < cost) return false;

            // Ships MUST strictly spawn on an adjacent Water tile — never on land!
            TileId spawn_tile = find_adjacent_water_tile(state_, cmd.tile);
            if (spawn_tile == kInvalidTile || state_.tiles[spawn_tile].biome != Biome::Water) return false;
            z->metal -= cost;

            NavalUnit nu;
            nu.id = state_.next_naval_id++;
            nu.owner = issuer;
            nu.type = static_cast<NavalUnitType>(cmd.sub_type);
            nu.home_tile = cmd.tile;
            nu.home_slot = cmd.slot;
            nu.current_tile = spawn_tile;
            nu.max_hp = (nu.type == NavalUnitType::Warship) ? 140.0f : 75.0f;
            nu.hp = nu.max_hp;
            state_.naval_units.push_back(nu);
            return true;
        }

        case CommandType::OrderAirStrike: {
            auto* au = state_.find_air(cmd.air_id);
            if (!au || au->owner != issuer || au->type != AirUnitType::FighterBomber) return false;
            if (au->state != AirState::Idle || au->cooldown > 0.0f) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            NationId target_owner = state_.tiles[cmd.target_tile].owner;
            if (target_owner != kNeutralNation && !state_.diplomacy.are_at_war(issuer, target_owner)) {
                // Allow strike only if an active war enemy division is sitting on that tile
                bool enemy_present = false;
                for (const auto& d : state_.divisions) {
                    if (!d.embarked && d.tile == cmd.target_tile && state_.diplomacy.are_at_war(issuer, d.owner)) {
                        enemy_present = true;
                        break;
                    }
                }
                if (!enemy_present) return false;
            }
            auto* z = state_.find_zone(state_.tiles[au->home_tile].zone_id);
            if (!z || z->energy < kAirSortieEnergy) return false;
            z->energy -= kAirSortieEnergy;

            au->state = AirState::FlyingToTarget;
            au->target_tile = cmd.target_tile;
            au->flight_t = 0.0f;
            au->route_tiles = find_air_route(state_, au->home_tile, cmd.target_tile);
            au->last_aa_check_idx = 0;
            return true;
        }

        case CommandType::OrderAirTransport: {
            auto* au = state_.find_air(cmd.air_id);
            if (!au || au->owner != issuer || au->type != AirUnitType::TransportPlane) return false;
            if (au->state != AirState::Idle || au->embarked_div_id != 0) return false;
            if (au->home_tile < 0 || state_.tiles[au->home_tile].owner != issuer ||
                !state_.tiles[au->home_tile].has_operational(BuildingType::Airport)) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (state_.tiles[cmd.target_tile].biome == Biome::Water) return false;
            if (!state_.diplomacy.can_enter_territory(issuer, state_.tiles[cmd.target_tile].owner)) return false;
            if (cmd.div_ids.empty()) return false;
            auto* div = state_.find_division(cmd.div_ids[0]);
            if (!div || div->owner != issuer || div->embarked) return false;
            // Division MUST be standing strictly on the exact Airport hex to board!
            if (div->tile != au->home_tile) return false;
            auto* z = state_.find_zone(state_.tiles[au->home_tile].zone_id);
            if (!z || z->energy < kAirSortieEnergy) return false;
            z->energy -= kAirSortieEnergy;

            div->embarked = true;
            div->path.clear();
            div->waypoints.clear();
            div->next_tile = kInvalidTile;
            div->move_progress = 0.0f;
            au->embarked_div_id = div->id;
            au->state = AirState::FlyingToTarget;
            au->target_tile = cmd.target_tile;
            au->flight_t = 0.0f;
            au->route_tiles = find_air_route(state_, au->home_tile, cmd.target_tile);
            au->last_aa_check_idx = 0;
            return true;
        }

        case CommandType::OrderAirSupplyDrop: {
            if (state_.rules.is_mechanic_disabled(MechanicFlag::DisableSupplyDrops)) return false;
            auto* au = state_.find_air(cmd.air_id);
            if (!au || au->owner != issuer || au->type != AirUnitType::CargoPlane) return false;
            if ((au->state != AirState::Idle && au->state != AirState::LogisticsActive) || au->cooldown > 0.0f) {
                return false;
            }
            if (au->home_tile < 0 || state_.tiles[au->home_tile].owner != issuer ||
                !state_.tiles[au->home_tile].has_operational(BuildingType::Airport)) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.target_tile == au->home_tile) return false;
            const TileState& dst = state_.tiles[cmd.target_tile];
            if (dst.biome == Biome::Water) return false;
            if (dst.owner != issuer && !state_.diplomacy.are_allied(issuer, dst.owner)) return false;

            const bool dst_has_ap = dst.has_operational(BuildingType::Airport);
            if (dst_has_ap && dst.zone_id == state_.tiles[au->home_tile].zone_id) return false;

            auto* z = state_.find_zone(state_.tiles[au->home_tile].zone_id);
            if (!z || z->energy < kAirdropEnergyCost) return false;

            if (!std::isfinite(cmd.metal_amount) || !std::isfinite(cmd.energy_amount) ||
                cmd.metal_amount < 0.0f || cmd.energy_amount < 0.0f) {
                return false;
            }
            const float max_m = dst_has_ap ? kAirAirportCargoMetalPayload : kAirdropMetalPayload;
            const float max_e = dst_has_ap ? kAirAirportCargoEnergyPayload : kAirdropEnergyPayload;
            float want_m = (cmd.metal_amount > 0.0f) ? std::min(cmd.metal_amount, max_m) : max_m;
            float want_e = (cmd.energy_amount > 0.0f) ? std::min(cmd.energy_amount, max_e) : max_e;
            float send_m = std::min(want_m, z->metal);
            float send_e = std::min(want_e, std::max(0.0f, z->energy - kAirdropEnergyCost));
            if (send_m + send_e < 10.0f) return false;

            z->metal -= send_m;
            z->energy -= (kAirdropEnergyCost + send_e);

            au->cargo_metal = send_m;
            au->cargo_energy = send_e;
            au->dest_airport_tile = kInvalidTile;
            au->state = AirState::FlyingToTarget;
            au->target_tile = cmd.target_tile;
            au->flight_t = 0.0f;
            au->route_tiles = find_air_route(state_, au->home_tile, cmd.target_tile);
            au->last_aa_check_idx = 0;
            if (const auto* nat = state_.find_nation(issuer)) {
                char hb[128];
                std::snprintf(hb, sizeof(hb), "%s: авиасброс %.0fМ/%.0fЭ -> #%d",
                              nat->name.c_str(), send_m, send_e, cmd.target_tile);
                state_.push_history(HistoryCategory::Economy, issuer, hb);
            }
            return true;
        }

        case CommandType::OrderNavalSupplyDrop: {
            if (state_.rules.is_mechanic_disabled(MechanicFlag::DisableSupplyDrops)) return false;
            auto* ship = state_.find_naval(cmd.naval_id);
            if (!ship || ship->owner != issuer || ship->type != NavalUnitType::CargoShip || ship->hp <= 0.0f) {
                return false;
            }
            if (ship->supply_drop_cooldown > 0.0f || ship->supply_drop_tile != kInvalidTile) {
                return false;
            }
            if (!ship->logistics_active && (ship->cargo_metal + ship->cargo_energy) > 0.1f) {
                return false;
            }
            if (ship->current_tile < 0 || ship->current_tile >= static_cast<TileId>(state_.tiles.size()) ||
                state_.tiles[ship->current_tile].biome != Biome::Water) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            const TileState& dst = state_.tiles[cmd.target_tile];
            if (dst.biome == Biome::Water || !dst.is_coastal) return false;
            if (dst.owner != issuer && !state_.diplomacy.are_allied(issuer, dst.owner)) return false;

            // Source SupplyZone: adjacent friendly land tile, else ship's home_tile
            SupplyZone* src_z = nullptr;
            for (TileId nb : state_.tiles[ship->current_tile].neighbors) {
                if (nb >= 0 && nb < static_cast<TileId>(state_.tiles.size()) &&
                    state_.tiles[nb].biome != Biome::Water && state_.tiles[nb].owner == issuer) {
                    src_z = state_.find_zone(state_.tiles[nb].zone_id);
                    if (src_z) break;
                }
            }
            if (!src_z && ship->home_tile >= 0 && ship->home_tile < static_cast<TileId>(state_.tiles.size()) &&
                state_.tiles[ship->home_tile].owner == issuer) {
                src_z = state_.find_zone(state_.tiles[ship->home_tile].zone_id);
            }
            if (!src_z || src_z->energy < kNavalDropEnergyCost) return false;

            bool already_adj = false;
            auto p = find_naval_path_to_coast(state_, ship->current_tile, cmd.target_tile, already_adj);
            if (!already_adj && p.empty()) return false;

            // Diverting from an auto sea-route refunds its in-transit cargo back home first
            if (ship->logistics_active) {
                if (ship->cargo_metal + ship->cargo_energy > 0.01f) {
                    SupplyZone* rz = (ship->home_tile >= 0 && ship->home_tile < static_cast<TileId>(state_.tiles.size()) &&
                                      state_.tiles[ship->home_tile].owner == issuer)
                                   ? state_.find_zone(state_.tiles[ship->home_tile].zone_id)
                                   : src_z;
                    if (rz) {
                        rz->metal += ship->cargo_metal;
                        rz->energy = std::min(rz->energy_cap, rz->energy + ship->cargo_energy);
                    }
                    ship->cargo_metal = 0.0f;
                    ship->cargo_energy = 0.0f;
                }
                ship->logistics_active = false;
                ship->logistics_returning = false;
                ship->logistics_dest_port = kInvalidTile;
                ship->path.clear();
            }

            if (!std::isfinite(cmd.metal_amount) || !std::isfinite(cmd.energy_amount) ||
                cmd.metal_amount < 0.0f || cmd.energy_amount < 0.0f) {
                return false;
            }
            float want_m = (cmd.metal_amount > 0.0f) ? std::min(cmd.metal_amount, kNavalDropMetalPayload) : kNavalDropMetalPayload;
            float want_e = (cmd.energy_amount > 0.0f) ? std::min(cmd.energy_amount, kNavalDropEnergyPayload) : kNavalDropEnergyPayload;
            float send_m = std::min(want_m, src_z->metal);
            float send_e = std::min(want_e, std::max(0.0f, src_z->energy - kNavalDropEnergyCost));
            if (send_m + send_e < 10.0f) return false;

            src_z->metal -= send_m;
            src_z->energy -= (kNavalDropEnergyCost + send_e);

            if (already_adj) {
                if (auto* dz = state_.find_zone(dst.zone_id)) {
                    dz->metal += send_m;
                    dz->energy = std::min(dz->energy_cap, dz->energy + send_e);
                }
                ship->supply_drop_cooldown = kNavalDropCooldown * clamp_val(state_.rules.air_cooldown_mult, 0.25f, 3.0f);
                ship->supply_drop_tile = kInvalidTile;
                ship->logistics_active = false;
                ship->logistics_returning = false;
                ship->logistics_dest_port = kInvalidTile;
                state_.push_vfx(VfxType::SupplyDrop, dst.center, dst.center, Color4::from_hex(0x10B981), 1.2f);
                if (const auto* nat = state_.find_nation(issuer)) {
                    char hb[128];
                    std::snprintf(hb, sizeof(hb), "%s: морской сброс %.0fМ/%.0fЭ -> #%d",
                                  nat->name.c_str(), send_m, send_e, cmd.target_tile);
                    state_.push_history(HistoryCategory::Economy, issuer, hb);
                }
                return true;
            }
            ship->cargo_metal = send_m;
            ship->cargo_energy = send_e;
            ship->supply_drop_tile = cmd.target_tile;
            ship->logistics_active = false;
            ship->logistics_returning = false;
            ship->logistics_dest_port = kInvalidTile;
            ship->path = std::move(p);
            ship->next_tile = kInvalidTile;
            ship->move_progress = 0.0f;
            return true;
        }

        case CommandType::EmbarkNaval: {
            auto* ship = state_.find_naval(cmd.naval_id);
            if (!ship || ship->owner != issuer || ship->type != NavalUnitType::TransportShip || ship->hp <= 0.0f) {
                return false;
            }
            if (ship->embarked_div_id != 0) return false;
            if (ship->current_tile < 0 || ship->current_tile >= static_cast<TileId>(state_.tiles.size()) ||
                state_.tiles[ship->current_tile].biome != Biome::Water) return false;
            if (cmd.div_ids.empty()) return false;
            auto* div = state_.find_division(cmd.div_ids[0]);
            if (!div || div->owner != issuer || div->embarked) return false;
            if (div->tile < 0 || state_.tiles[div->tile].biome == Biome::Water) return false;
            if (find_edge_index(state_.tiles[ship->current_tile], div->tile) < 0) return false;

            div->embarked = true;
            div->path.clear();
            div->waypoints.clear();
            div->next_tile = kInvalidTile;
            div->move_progress = 0.0f;
            ship->embarked_div_id = div->id;
            ship->disembark_target_tile = kInvalidTile;
            return true;
        }

        case CommandType::DisembarkNaval: {
            auto* ship = state_.find_naval(cmd.naval_id);
            if (!ship || ship->owner != issuer || ship->type != NavalUnitType::TransportShip || ship->hp <= 0.0f) {
                return false;
            }
            if (ship->embarked_div_id == 0) return false;
            if (ship->current_tile < 0 || ship->current_tile >= static_cast<TileId>(state_.tiles.size()) ||
                state_.tiles[ship->current_tile].biome != Biome::Water) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (state_.tiles[cmd.target_tile].biome == Biome::Water || !state_.tiles[cmd.target_tile].is_coastal) {
                return false;
            }
            if (!state_.diplomacy.can_enter_territory(issuer, state_.tiles[cmd.target_tile].owner)) return false;

            bool already_adj = false;
            auto p = find_naval_path_to_coast(state_, ship->current_tile, cmd.target_tile, already_adj);
            if (!already_adj && p.empty()) return false;

            if (already_adj) {
                if (auto* d = state_.find_division(ship->embarked_div_id)) {
                    d->embarked = false;
                    d->tile = cmd.target_tile;
                    d->path.clear();
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                }
                ship->embarked_div_id = 0;
                ship->disembark_target_tile = kInvalidTile;
                ship->path.clear();
                ship->next_tile = kInvalidTile;
                ship->move_progress = 0.0f;
                return true;
            }
            ship->path = std::move(p);
            ship->disembark_target_tile = cmd.target_tile;
            ship->next_tile = kInvalidTile;
            ship->move_progress = 0.0f;
            return true;
        }

        case CommandType::OrderNavalMove: {
            auto* ship = state_.find_naval(cmd.naval_id);
            if (!ship || ship->owner != issuer || ship->hp <= 0.0f) return false;
            if (ship->current_tile < 0 || ship->current_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (state_.tiles[ship->current_tile].biome != Biome::Water) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;

            auto cancel_supply_drop = [&]() {
                if (ship->supply_drop_tile != kInvalidTile || ship->logistics_active) {
                    if ((ship->cargo_metal + ship->cargo_energy) > 0.0f &&
                        ship->home_tile >= 0 && ship->home_tile < static_cast<TileId>(state_.tiles.size()) &&
                        state_.tiles[ship->home_tile].owner == issuer) {
                        if (auto* hz = state_.find_zone(state_.tiles[ship->home_tile].zone_id)) {
                            hz->metal += ship->cargo_metal;
                            hz->energy = std::min(hz->energy_cap, hz->energy + ship->cargo_energy);
                        }
                    }
                    ship->supply_drop_tile = kInvalidTile;
                    ship->logistics_active = false;
                    ship->logistics_returning = false;
                    ship->logistics_dest_port = kInvalidTile;
                    ship->cargo_metal = 0.0f;
                    ship->cargo_energy = 0.0f;
                }
            };

            if (state_.tiles[cmd.target_tile].biome != Biome::Water) {
                if (!state_.tiles[cmd.target_tile].is_coastal) return false;
                bool already_adj = false;
                auto p = find_naval_path_to_coast(state_, ship->current_tile, cmd.target_tile, already_adj);
                if (already_adj) {
                    cancel_supply_drop();
                    ship->disembark_target_tile = kInvalidTile;
                    ship->path.clear();
                    ship->next_tile = kInvalidTile;
                    ship->move_progress = 0.0f;
                    return true;
                }
                if (p.empty()) return false;
                cancel_supply_drop();
                ship->disembark_target_tile = kInvalidTile;
                ship->path = std::move(p);
                ship->next_tile = kInvalidTile;
                ship->move_progress = 0.0f;
                return true;
            }
            auto p = find_naval_path(state_, ship->current_tile, cmd.target_tile);
            if (p.empty()) return false;
            cancel_supply_drop();
            ship->disembark_target_tile = kInvalidTile;
            ship->path = std::move(p);
            ship->next_tile = kInvalidTile;
            ship->move_progress = 0.0f;
            return true;
        }

        case CommandType::OrderNavalTransport: {
            auto* ship = state_.find_naval(cmd.naval_id);
            if (!ship || ship->owner != issuer || ship->type != NavalUnitType::TransportShip || ship->hp <= 0.0f) {
                return false;
            }
            if (ship->current_tile < 0 || ship->current_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (state_.tiles[ship->current_tile].biome != Biome::Water) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (state_.tiles[cmd.target_tile].biome == Biome::Water || !state_.tiles[cmd.target_tile].is_coastal) {
                return false;
            }
            if (!state_.diplomacy.can_enter_territory(issuer, state_.tiles[cmd.target_tile].owner)) return false;

            // Validate embarking division is strictly adjacent on land beside ship's Water tile
            Division* embark_div = nullptr;
            if (ship->embarked_div_id == 0) {
                if (cmd.div_ids.empty()) return false;
                embark_div = state_.find_division(cmd.div_ids[0]);
                if (!embark_div || embark_div->owner != issuer || embark_div->embarked) return false;
                if (embark_div->tile < 0 || state_.tiles[embark_div->tile].biome == Biome::Water) return false;
                if (find_edge_index(state_.tiles[ship->current_tile], embark_div->tile) < 0) return false;
            }

            // Compute strictly water-only path BEFORE mutating embarked state
            bool already_adj = false;
            auto p = find_naval_path_to_coast(state_, ship->current_tile, cmd.target_tile, already_adj);
            if (!already_adj && p.empty()) return false;

            if (embark_div) {
                embark_div->embarked = true;
                embark_div->path.clear();
                embark_div->waypoints.clear();
                embark_div->next_tile = kInvalidTile;
                embark_div->move_progress = 0.0f;
                ship->embarked_div_id = embark_div->id;
            }

            if (already_adj) {
                // Disembark immediately onto adjacent target coast; ship stays strictly on Water tile
                if (auto* d = state_.find_division(ship->embarked_div_id)) {
                    d->embarked = false;
                    d->tile = cmd.target_tile;
                    d->path.clear();
                    d->next_tile = kInvalidTile;
                    d->move_progress = 0.0f;
                }
                ship->embarked_div_id = 0;
                ship->disembark_target_tile = kInvalidTile;
                ship->path.clear();
                ship->next_tile = kInvalidTile;
                ship->move_progress = 0.0f;
                return true;
            }

            ship->path = std::move(p);
            ship->disembark_target_tile = cmd.target_tile;
            ship->next_tile = kInvalidTile;
            ship->move_progress = 0.0f;
            return true;
        }

        case CommandType::BuildWarhead: {
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.slot < 0 || cmd.slot >= kMaxBuildingSlots) return false;
            TileState& tile = state_.tiles[cmd.tile];
            if (tile.owner != issuer) return false;
            auto& slot = tile.slots[cmd.slot];
            if (slot.type != BuildingType::MissileSilo || !slot.operational) return false;
            auto* z = state_.find_zone(tile.zone_id);
            float wcost = state_.effective_metal_cost(kWarheadMetalCost);
            if (!z || z->metal < wcost) return false;
            z->metal -= wcost;
            slot.queue_count += 1;
            return true;
        }

        case CommandType::LaunchNuke: {
            if (!state_.rules.nuke_launch_allowed()) return false;
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.target_tile < 0 || cmd.target_tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.slot < 0 || cmd.slot >= kMaxBuildingSlots) return false;
            TileState& tile = state_.tiles[cmd.tile];
            if (tile.owner != issuer) return false;
            if (!can_launch_nuke_at(state_, issuer, cmd.target_tile)) {
                return false;
            }
            auto& slot = tile.slots[cmd.slot];
            if (slot.type != BuildingType::MissileSilo || !slot.operational ||
                slot.warhead_count <= 0 || slot.nuke_cooldown > 0.0f) return false;
            auto* z = state_.find_zone(tile.zone_id);
            if (!z || z->energy < kNukeLaunchEnergy) return false;

            z->energy -= kNukeLaunchEnergy;
            slot.warhead_count -= 1;
            slot.nuke_cooldown = kNukeLaunchCooldown * clamp_val(state_.rules.air_cooldown_mult, 0.25f, 3.0f);

            NuclearMissile m;
            m.id = state_.next_missile_id++;
            m.owner = issuer;
            m.launch_tile = cmd.tile;
            m.target_tile = cmd.target_tile;
            m.path_tiles = find_air_route(state_, cmd.tile, cmd.target_tile);
            m.progress = 0.0f;
            float dist = geodesic_dist(tile.center, state_.tiles[cmd.target_tile].center);
            m.speed = compute_air_flight_rate(dist, kMissileAngularSpeed, state_.rules.air_flight_duration_mult);
            state_.missiles.push_back(m);
            state_.push_sound_cue("nuke_launch");
            if (const auto* nat = state_.find_nation(issuer)) {
                state_.push_history(HistoryCategory::War, issuer,
                                    nat->name + tr(" launched a nuke at hex #", " запустила ЯО по гексу #") +
                                    std::to_string(cmd.target_tile));
            }
            return true;
        }

        case CommandType::DeclareWar: {
            if (state_.rules.is_mechanic_disabled(MechanicFlag::DisableDiplomacy)) return false;
            const bool joining_ally_war =
                (cmd.third_nation != kNeutralNation && cmd.third_nation != issuer &&
                 cmd.third_nation != cmd.target_nation &&
                 state_.diplomacy.are_allied(issuer, cmd.third_nation) &&
                 state_.diplomacy.are_at_war(cmd.target_nation, cmd.third_nation));
            if (joining_ally_war) {
                if (auto* dp = state_.diplomacy.get_pair(issuer, cmd.target_nation)) {
                    dp->nap_timer = 0.0f;
                }
            }
            const ZoneId prev_zone_gen = state_.next_zone_id;
            bool ok = state_.diplomacy.declare_war(state_, issuer, cmd.target_nation);
            if (ok) {
                if (joining_ally_war) {
                    if (auto* att = state_.find_nation(issuer)) {
                        att->infamy = std::max(0.0f, att->infamy - 6.0f);
                    }
                    state_.diplomacy.adjust_relation(issuer, cmd.third_nation, 15.0f);
                    if (auto* ap = state_.diplomacy.get_pair(issuer, cmd.third_nation)) {
                        ap->trust = clamp_val(ap->trust + 8.0f, 0.0f, 35.0f);
                    }
                    const Nation* inat = state_.find_nation(issuer);
                    const Nation* dnat = state_.find_nation(cmd.third_nation);
                    const Nation* tnat = state_.find_nation(cmd.target_nation);
                    if (inat && dnat && tnat) {
                        std::string msg = inat->name + tr(" joined the war to support ally ", " вступила в войну за союзника ") +
                                          dnat->name + tr(" against ", " против ") + tnat->name;
                        state_.diplomacy.push_event(msg);
                        state_.push_history(HistoryCategory::War, issuer, msg);
                    }
                }
                if (state_.next_zone_id != prev_zone_gen) {
                    tick_economy(0.0f);
                    aggregate_nation_stats();
                }
                state_.push_sound_cue("war_declared");
                if (mod_mgr_) mod_mgr_->hook_on_war_declared(state_, issuer, cmd.target_nation);
            }
            return ok;
        }

        case CommandType::BreakTreaty: {
            if (state_.rules.is_mechanic_disabled(MechanicFlag::DisableDiplomacy)) return false;
            if (cmd.target_nation == kNeutralNation || cmd.target_nation == issuer) return false;
            if (cmd.sub_type == 0) {
                const ZoneId prev_zone_gen = state_.next_zone_id;
                bool ok = state_.diplomacy.set_alliance(state_, issuer, cmd.target_nation, false);
                if (ok && state_.next_zone_id != prev_zone_gen) {
                    tick_economy(0.0f);
                    aggregate_nation_stats();
                }
                return ok;
            } else {
                auto* dp = state_.diplomacy.get_pair(issuer, cmd.target_nation);
                if (!dp) return false;
                if (issuer == dp->a) dp->access_b_to_a = false;
                else dp->access_a_to_b = false;
                state_.diplomacy.adjust_relation(issuer, cmd.target_nation, -8.0f);
                return true;
            }
        }

        case CommandType::SendTribute: {
            if (state_.rules.is_mechanic_disabled(MechanicFlag::DisableDiplomacy)) return false;
            if (cmd.target_nation == kNeutralNation || cmd.target_nation == issuer) return false;
            if (!std::isfinite(cmd.metal_amount) || !std::isfinite(cmd.energy_amount) ||
                cmd.metal_amount < 0.0f || cmd.energy_amount < 0.0f) {
                return false;
            }
            const Nation* tgt = state_.find_nation(cmd.target_nation);
            if (!tgt || !tgt->alive) return false;
            TransferChannel ch = find_resource_transfer_channel(state_, issuer, cmd.target_nation);
            if (ch == TransferChannel::None) return false;
            float m_send = 0.0f, e_send = 0.0f;
            if (!execute_diplomatic_transfer(state_, issuer, cmd.target_nation,
                                             cmd.metal_amount, cmd.energy_amount,
                                             &ch, &m_send, &e_send)) {
                return false;
            }
            if (m_send < 1.0f && e_send < 1.0f) return false;
            float rel_boost = clamp_val(m_send * 0.28f + e_send * 0.22f, 4.0f, 30.0f);
            state_.diplomacy.add_tribute_opinion(issuer, cmd.target_nation, rel_boost);
            if (const auto* fn = state_.find_nation(issuer)) {
                if (const auto* tn = state_.find_nation(cmd.target_nation)) {
                    char tb[160];
                    std::snprintf(tb, sizeof(tb), tr("Tribute %s -> %s (%.0fM %.0fE, %s)", "Дань %s -> %s (%.0fМ %.0fЭ, %s)"),
                                  fn->name.c_str(), tn->name.c_str(), m_send, e_send, transfer_channel_name(ch));
                    state_.diplomacy.push_event(tb);
                }
            }
            return true;
        }

        case CommandType::SendProposal: {
            if (state_.rules.is_mechanic_disabled(MechanicFlag::DisableDiplomacy)) return false;
            if (cmd.target_nation == kNeutralNation || cmd.target_nation == issuer) return false;
            const Nation* tgt = state_.find_nation(cmd.target_nation);
            if (!tgt || !tgt->alive) return false;
            if (cmd.sub_type < static_cast<uint8_t>(ProposalType::MilitaryAccessOneWay) ||
                cmd.sub_type > static_cast<uint8_t>(ProposalType::UltimatumTerritory)) {
                return false;
            }
            if (!std::isfinite(cmd.metal_amount) || !std::isfinite(cmd.energy_amount) ||
                !std::isfinite(cmd.duration) ||
                cmd.metal_amount < 0.0f || cmd.energy_amount < 0.0f || cmd.duration < 0.0f) {
                return false;
            }
            auto pt = static_cast<ProposalType>(cmd.sub_type);
            if (pt == ProposalType::PeaceTreaty && !state_.diplomacy.are_at_war(issuer, cmd.target_nation)) return false;
            if (pt == ProposalType::Alliance && state_.diplomacy.are_at_war(issuer, cmd.target_nation)) return false;
            if (pt == ProposalType::CallToArms &&
                (!state_.diplomacy.are_allied(issuer, cmd.target_nation) ||
                 cmd.third_nation == kNeutralNation || cmd.third_nation == issuer ||
                 cmd.third_nation == cmd.target_nation ||
                 !state_.diplomacy.are_at_war(issuer, cmd.third_nation))) {
                return false;
            }
            if (is_ultimatum_proposal(pt) &&
                (state_.diplomacy.are_at_war(issuer, cmd.target_nation) ||
                 !state_.diplomacy.can_declare_war(issuer, cmd.target_nation))) {
                return false;
            }
            if (pt == ProposalType::NonAggressionPact && !state_.diplomacy.can_propose_nap(issuer, cmd.target_nation)) return false;
            if (pt == ProposalType::MilitaryAccessOneWay && state_.diplomacy.has_access(issuer, cmd.target_nation)) return false;
            if (pt == ProposalType::MilitaryAccessMutual &&
                state_.diplomacy.has_access(issuer, cmd.target_nation) &&
                state_.diplomacy.has_access(cmd.target_nation, issuer)) return false;
            if ((pt == ProposalType::NonAggressionPact || pt == ProposalType::Alliance ||
                 pt == ProposalType::MilitaryAccessOneWay || pt == ProposalType::MilitaryAccessMutual) &&
                state_.diplomacy.proposal_cooldown_remaining(issuer, cmd.target_nation) > 0.1f) {
                return false;
            }
            if (is_territory_proposal(pt)) {
                if (state_.diplomacy.are_at_war(issuer, cmd.target_nation)) return false;
                if (cmd.path_tiles.empty() || cmd.path_tiles.size() > 128) return false;
                NationId expected_owner = (pt == ProposalType::TerritoryOffer) ? issuer : cmd.target_nation;
                for (TileId tid : cmd.path_tiles) {
                    if (tid < 0 || tid >= static_cast<TileId>(state_.tiles.size())) return false;
                    const TileState& ts = state_.tiles[tid];
                    if (ts.biome == Biome::Water || ts.owner != expected_owner) return false;
                }
            }

            DiploProposal p;
            p.from = issuer;
            p.to = cmd.target_nation;
            p.type = pt;
            p.third_nation = cmd.third_nation;
            if (pt == ProposalType::PeaceTreaty) {
                const SupplyZone* src_z = state_.richest_zone(issuer);
                float max_m = src_z ? std::max(0.0f, src_z->metal) : 0.0f;
                float max_e = src_z ? std::max(0.0f, src_z->energy) : 0.0f;
                p.metal = clamp_val(cmd.metal_amount, 0.0f, max_m);
                p.energy = clamp_val(cmd.energy_amount, 0.0f, max_e);
            } else {
                p.metal = clamp_val(cmd.metal_amount, 0.0f, 10000.0f);
                p.energy = clamp_val(cmd.energy_amount, 0.0f, 10000.0f);
            }
            float def_nap = clamp_val(state_.rules.nap_duration_sec, 60.0f, 900.0f);
            float max_nap = std::max(900.0f, def_nap);
            p.duration = (cmd.duration > 1.0f) ? clamp_val(cmd.duration, 60.0f, max_nap) : def_nap;
            p.expires_in = 45.0f;
            if (is_territory_proposal(pt)) {
                p.tiles = cmd.path_tiles;
            }

            if (tgt->is_ai_active()) {
                AiEvalResult res = state_.diplomacy.evaluate_ai_proposal(state_, p);
                std::string label = (res == AiEvalResult::Accept) ? tr("accepted: ", "приняла: ")
                                  : (res == AiEvalResult::CounterOffer ? tr("counter-offered: ", "выдвинула встречное предложение по: ")
                                                                       : tr("declined: ", "отклонила: "));
                state_.diplomacy.push_event(tgt->name + " " + label + proposal_type_name(pt));
            } else {
                state_.diplomacy.add_proposal(state_, p);
            }
            return true;
        }

        case CommandType::SetAllySupply: {
            if (state_.rules.is_mechanic_disabled(MechanicFlag::DisableDiplomacy)) return false;
            if (cmd.target_nation == kNeutralNation || cmd.target_nation == issuer) return false;
            if (!state_.diplomacy.are_allied(issuer, cmd.target_nation)) return false;
            state_.diplomacy.set_supply_ally(issuer, cmd.target_nation, cmd.accept);
            if (const auto* fn = state_.find_nation(issuer)) {
                if (const auto* tn = state_.find_nation(cmd.target_nation)) {
                    state_.diplomacy.push_event(
                        fn->name +
                        (cmd.accept ? tr(" now supplies allied troops of ", " снабжает союзные войска ")
                                    : tr(" stopped supplying allied troops of ", " прекратила снабжение войск ")) +
                        tn->name);
                }
            }
            return true;
        }

        case CommandType::RespondProposal: {
            auto& plist = state_.diplomacy.proposals;
            for (size_t i = 0; i < plist.size(); ++i) {
                if (plist[i].id == cmd.proposal_id && plist[i].to == issuer) {
                    DiploProposal p = plist[i];
                    plist.erase(plist.begin() + static_cast<ptrdiff_t>(i));
                    if (cmd.accept) {
                        const ZoneId prev_zone_gen = state_.next_zone_id;
                        bool ok = state_.diplomacy.apply_accepted_proposal(state_, p);
                        if (ok && state_.next_zone_id != prev_zone_gen) {
                            tick_economy(0.0f);
                            aggregate_nation_stats();
                        }
                        return ok;
                    } else {
                        if (is_ultimatum_proposal(p.type)) {
                            const ZoneId prev_zone_gen = state_.next_zone_id;
                            state_.diplomacy.declare_war(state_, p.from, p.to);
                            if (state_.next_zone_id != prev_zone_gen) {
                                tick_economy(0.0f);
                                aggregate_nation_stats();
                            }
                        } else if (p.type == ProposalType::TerritoryOffer) {
                            state_.diplomacy.adjust_relation(p.from, p.to, -2.0f);
                            if (const auto* tn = state_.find_nation(p.to)) {
                                state_.diplomacy.push_event(tn->name + tr(" declined offered territory", " отказалась от предложенных территорий"));
                            }
                        } else {
                            state_.diplomacy.adjust_relation(p.from, p.to, -5.0f);
                        }
                        return true;
                    }
                }
            }
            return false;
        }
        case CommandType::ConfigureAutoProd: {
            if (cmd.tile < 0 || cmd.tile >= static_cast<TileId>(state_.tiles.size())) return false;
            if (cmd.slot < 0 || cmd.slot >= kMaxBuildingSlots) return false;
            if (!std::isfinite(cmd.metal_amount) || cmd.metal_amount < 0.0f) return false;
            TileState& tile = state_.tiles[static_cast<size_t>(cmd.tile)];
            if (tile.biome == Biome::Water || tile.owner != issuer) return false;
            auto& sl = tile.slots[cmd.slot];
            if (!sl.operational) return false;
            if (sl.type != BuildingType::Barracks && sl.type != BuildingType::MilitaryFactory &&
                sl.type != BuildingType::MissileSilo && sl.type != BuildingType::Airport &&
                sl.type != BuildingType::Seaport) {
                return false;
            }
            sl.auto_produce = cmd.accept;
            sl.auto_unit_type = std::min<uint8_t>(cmd.sub_type, 2);
            sl.auto_limit = static_cast<uint8_t>(std::min<uint32_t>(cmd.anchor_div_id, 50u));
            sl.auto_metal_reserve = clamp_val(cmd.metal_amount, 0.0f, 10000.0f);
            return true;
        }
        case CommandType::DisbandDivisions: {
            if (cmd.div_ids.empty()) return false;
            std::unordered_set<DivisionId> disbanded;
            for (DivisionId did : unique_div_ids(cmd.div_ids)) {
                auto* d = state_.find_division(did);
                if (!d || d->owner != issuer || d->embarked || d->is_empty()) continue;
                d->light_count = 0.0f;
                d->heavy_count = 0.0f;
                d->path.clear();
                d->waypoints.clear();
                d->next_tile = kInvalidTile;
                d->merge_target_id = 0;
                disbanded.insert(did);
            }
            if (disbanded.empty()) return false;
            for (auto& d : state_.divisions) {
                if (d.merge_target_id != 0 && disbanded.count(d.merge_target_id) > 0) {
                    d.merge_target_id = 0;
                }
            }
            // No Metal refund prevents cross-zone Metal teleportation exploits.
            state_.sanitize_divisions();
            tick_economy(0.0f);
            aggregate_nation_stats();
            return true;
        }
        case CommandType::DisbandNaval: {
            std::vector<NavalUnitId> ids = unique_div_ids(cmd.div_ids);
            if (cmd.naval_id != 0 && std::find(ids.begin(), ids.end(), cmd.naval_id) == ids.end()) {
                ids.push_back(cmd.naval_id);
            }
            if (ids.empty()) return false;
            bool any = false;
            const TileId n_tiles = static_cast<TileId>(state_.tiles.size());
            for (NavalUnitId sid : ids) {
                auto* s = state_.find_naval(sid);
                if (!s || s->owner != issuer || s->hp <= 0.0f) continue;
                if (s->embarked_div_id != 0) {
                    if (auto* ed = state_.find_division(s->embarked_div_id)) {
                        if (s->home_tile >= 0 && s->home_tile < n_tiles &&
                            state_.tiles[static_cast<size_t>(s->home_tile)].owner == issuer) {
                            ed->embarked = false;
                            ed->tile = s->home_tile;
                            ed->path.clear();
                            ed->waypoints.clear();
                            ed->next_tile = kInvalidTile;
                            ed->move_progress = 0.0f;
                        } else {
                            ed->light_count = 0.0f;
                            ed->heavy_count = 0.0f;
                            ed->embarked = false;
                        }
                    }
                    s->embarked_div_id = 0;
                }
                if (s->cargo_metal + s->cargo_energy > 0.01f &&
                    s->home_tile >= 0 && s->home_tile < n_tiles &&
                    s->current_tile >= 0 && s->current_tile < n_tiles &&
                    state_.tiles[static_cast<size_t>(s->home_tile)].owner == issuer &&
                    find_edge_index(state_.tiles[static_cast<size_t>(s->current_tile)], s->home_tile) >= 0) {
                    if (auto* hz = state_.find_zone(state_.tiles[static_cast<size_t>(s->home_tile)].zone_id)) {
                        hz->metal += s->cargo_metal;
                        hz->energy = std::min(hz->energy_cap, hz->energy + s->cargo_energy);
                    }
                }
                s->cargo_metal = 0.0f;
                s->cargo_energy = 0.0f;
                s->hp = 0.0f;
                any = true;
            }
            if (!any) return false;
            state_.naval_units.erase(
                std::remove_if(state_.naval_units.begin(), state_.naval_units.end(),
                               [](const NavalUnit& s) { return s.hp <= 0.0f; }),
                state_.naval_units.end());
            state_.sanitize_divisions();
            tick_economy(0.0f);
            update_logistics(state_, 0.0f);
            aggregate_nation_stats();
            return true;
        }
    }
    return false;
}

void Simulation::tick_construction_and_production(float dt) {
    for (auto& tile : state_.tiles) {
        if (tile.biome == Biome::Water) {
            for (int slot_idx = 0; slot_idx < kMaxBuildingSlots; ++slot_idx) {
                auto& s = tile.slots[slot_idx];
                if (s.type == BuildingType::None || s.operational) continue;
                float eff = 1.0f;
                if (const auto* z = state_.find_adjacent_owned_zone(tile.id, s.slot_owner)) {
                    eff = z->energy_efficiency;
                }
                float btime = state_.get_building_build_time(s.type);
                s.build_progress += (dt * eff) / std::max(0.5f, btime);
                if (s.build_progress >= 1.0f) {
                    s.build_progress = 1.0f;
                    s.operational = true;
                    state_.push_sound_cue("build_complete");
                    if (const auto* nat = state_.find_nation(s.slot_owner)) {
                        state_.push_history(HistoryCategory::Military, s.slot_owner,
                                            nat->name + tr(" deployed ", " разместила ") +
                                            state_.get_building_display_name(s.type) +
                                            " (#" + std::to_string(tile.id) + ")");
                    }
                    if (mod_mgr_) {
                        mod_mgr_->hook_on_building_complete(state_, tile.id, slot_idx, static_cast<int>(s.type));
                    }
                }
            }
            continue;
        }
        if (tile.owner == kNeutralNation) continue;
        float eff = 1.0f;
        if (const auto* z = state_.find_zone(tile.zone_id)) {
            eff = z->energy_efficiency;
        }

        // Regenerate shared per-hex manpower pool equally for both light and heavy recruitment
        if ((state_.disabled_sim_systems & SimSys_Recruitment) == 0) {
            float regen_mult = (tile.stabilization_timer > 0.0f) ? 0.25f : 1.0f;
            tile.recruit_pool = std::min(kTileRecruitPoolMax, tile.recruit_pool + kTileRecruitRegenPerSec * regen_mult * dt);
        }

        for (int slot_idx = 0; slot_idx < kMaxBuildingSlots; ++slot_idx) {
            auto& s = tile.slots[slot_idx];
            if (s.nuke_cooldown > 0.0f) s.nuke_cooldown = std::max(0.0f, s.nuke_cooldown - dt);
            if (s.type == BuildingType::None) continue;
            if (!s.operational) {
                float btime = is_dynamic_building(s.type)
                            ? (state_.find_dynamic_building(s.custom_id) ? state_.find_dynamic_building(s.custom_id)->build_time : 6.0f)
                            : state_.get_building_build_time(s.type);
                s.build_progress += (dt * eff) / std::max(0.5f, btime);
                if (s.build_progress >= 1.0f) {
                    s.build_progress = 1.0f;
                    s.operational = true;
                    state_.push_sound_cue("build_complete");
                    if (s.type == BuildingType::Reactor) {
                        if (auto* z = state_.find_zone(tile.zone_id)) {
                            z->energy_cap += kReactorEnergyCapBonus;
                        }
                    } else if (s.type == BuildingType::StorageDepot) {
                        if (auto* z = state_.find_zone(tile.zone_id)) {
                            z->metal_cap += kDepotMetalCapBonus;
                            z->energy_cap += kDepotEnergyCapBonus;
                        }
                    } else if (s.type == BuildingType::Airport || s.type == BuildingType::Seaport) {
                        if (auto* z = state_.find_zone(tile.zone_id)) {
                            if (s.type == BuildingType::Airport) z->has_airport = true;
                            if (s.type == BuildingType::Seaport) z->has_seaport = true;
                        }
                    }
                    if (s.type == BuildingType::Airport || s.type == BuildingType::Seaport ||
                        s.type == BuildingType::MissileSilo || s.type == BuildingType::MilitaryFactory ||
                        s.type == BuildingType::Reactor || is_custom_building(s.type) || is_dynamic_building(s.type)) {
                        if (const auto* nat = state_.find_nation(tile.owner)) {
                            state_.push_history(HistoryCategory::Economy, tile.owner,
                                                nat->name + tr(" built ", " построила ") +
                                                state_.get_slot_display_name(s) +
                                                " (#" + std::to_string(tile.id) + ")");
                        }
                    }
                    if (mod_mgr_) {
                        mod_mgr_->hook_on_building_complete(state_, tile.id, slot_idx, static_cast<int>(s.type));
                    }
                }
                continue;
            }

            if (s.auto_produce && s.queue_count == 0) {
                if (auto* z = state_.find_zone(tile.zone_id)) {
                    auto count_my_divs_here = [&]() {
                        int c = 0;
                        for (const auto& dv : state_.divisions) {
                            if (!dv.embarked && !dv.is_empty() && dv.owner == tile.owner && dv.tile == tile.id) ++c;
                        }
                        return c;
                    };
                    if (s.type == BuildingType::Barracks &&
                        !state_.rules.is_mechanic_disabled(MechanicFlag::DisableLightDivisions)) {
                        float cost = state_.effective_metal_cost(kLightDivMetalCost);
                        if (z->metal - cost >= s.auto_metal_reserve) {
                            int q_here = static_cast<int>(tile.recruit_queue_light) + static_cast<int>(tile.recruit_queue_heavy);
                            if (s.auto_limit > 0) {
                                if (count_my_divs_here() < s.auto_limit && q_here == 0 &&
                                    has_free_recruit_slot_for_tile(state_, tile.id, tile.owner, false)) {
                                    enqueue_tile_recruit(state_, tile.id, tile.owner, false);
                                }
                            } else {
                                TileId pick = (q_here == 0 &&
                                               check_recruit_on_tile(state_, tile.id, tile.owner, false) == RecruitBlockReason::Ok)
                                            ? tile.id
                                            : pick_best_recruit_tile_in_range(state_, tile.id, tile.owner, false);
                                if (pick != kInvalidTile &&
                                    has_free_recruit_slot_for_tile(state_, pick, tile.owner, false)) {
                                    enqueue_tile_recruit(state_, pick, tile.owner, false);
                                }
                            }
                        }
                    } else if (s.type == BuildingType::MilitaryFactory &&
                               !state_.rules.is_mechanic_disabled(MechanicFlag::DisableHeavyDivisions)) {
                        float cost = state_.effective_metal_cost(kHeavyDivMetalCost);
                        if (z->metal - cost >= s.auto_metal_reserve) {
                            int q_here = static_cast<int>(tile.recruit_queue_light) + static_cast<int>(tile.recruit_queue_heavy);
                            if (s.auto_limit > 0) {
                                if (count_my_divs_here() < s.auto_limit && q_here == 0 &&
                                    has_free_recruit_slot_for_tile(state_, tile.id, tile.owner, true)) {
                                    enqueue_tile_recruit(state_, tile.id, tile.owner, true);
                                }
                            } else {
                                TileId pick = (q_here == 0 &&
                                               check_recruit_on_tile(state_, tile.id, tile.owner, true) == RecruitBlockReason::Ok)
                                            ? tile.id
                                            : pick_best_recruit_tile_in_range(state_, tile.id, tile.owner, true);
                                if (pick != kInvalidTile &&
                                    has_free_recruit_slot_for_tile(state_, pick, tile.owner, true)) {
                                    enqueue_tile_recruit(state_, pick, tile.owner, true);
                                }
                            }
                        }
                    } else if (s.type == BuildingType::MissileSilo) {
                        float wcost = state_.effective_metal_cost(kWarheadMetalCost);
                        if ((s.auto_limit == 0 || s.warhead_count < s.auto_limit) &&
                            z->metal - wcost >= s.auto_metal_reserve) {
                            z->metal -= wcost;
                            s.queue_count += 1;
                        }
                    } else if (s.type == BuildingType::Airport) {
                        auto at = static_cast<AirUnitType>(std::min<uint8_t>(s.auto_unit_type, 2));
                        int cap = (s.auto_limit > 0) ? std::min<int>(kHangarCapacity, s.auto_limit) : kHangarCapacity;
                        float acost = state_.effective_metal_cost(kAirMetalCost[static_cast<int>(at)]);
                        if (!state_.rules.is_air_type_disabled(at) &&
                            state_.count_air_at_slot(tile.id, slot_idx) < cap &&
                            z->metal - acost >= s.auto_metal_reserve) {
                            s.prod_timer += dt * eff;
                            if (s.prod_timer >= 3.5f) {
                                s.prod_timer -= 3.5f;
                                z->metal -= acost;
                                AirUnit au;
                                au.id = state_.next_air_id++;
                                au.owner = tile.owner;
                                au.type = at;
                                au.home_tile = tile.id;
                                au.home_slot = slot_idx;
                                au.state = AirState::Idle;
                                au.pos_sphere = tile.center;
                                state_.air_units.push_back(au);
                            }
                        } else {
                            s.prod_timer = 0.0f;
                        }
                    } else if (s.type == BuildingType::Seaport) {
                        auto nt = static_cast<NavalUnitType>(std::min<uint8_t>(s.auto_unit_type, 2));
                        int cap = (s.auto_limit > 0) ? std::min<int>(kDockCapacity, s.auto_limit) : kDockCapacity;
                        float ncost = state_.effective_metal_cost(kNavalMetalCost[static_cast<int>(nt)]);
                        TileId wt = find_adjacent_water_tile(state_, tile.id);
                        if (!state_.rules.is_naval_type_disabled(nt) &&
                            wt != kInvalidTile &&
                            state_.count_naval_at_slot(tile.id, slot_idx) < cap &&
                            z->metal - ncost >= s.auto_metal_reserve) {
                            s.prod_timer += dt * eff;
                            if (s.prod_timer >= 4.0f) {
                                s.prod_timer -= 4.0f;
                                z->metal -= ncost;
                                NavalUnit nu;
                                nu.id = state_.next_naval_id++;
                                nu.owner = tile.owner;
                                nu.type = nt;
                                nu.home_tile = tile.id;
                                nu.home_slot = slot_idx;
                                nu.current_tile = wt;
                                nu.max_hp = (nt == NavalUnitType::Warship) ? 140.0f : 75.0f;
                                nu.hp = nu.max_hp;
                                state_.naval_units.push_back(nu);
                            }
                        } else {
                            s.prod_timer = 0.0f;
                        }
                    }
                }
            }

            if (s.queue_count <= 0) continue;
            if (s.type == BuildingType::Barracks) {
                s.prod_timer += dt * eff;
                if (s.prod_timer >= kLightDivBuildTime) {
                    s.prod_timer -= kLightDivBuildTime;
                    s.queue_count -= 1;
                    Division d;
                    d.id = state_.next_div_id++;
                    d.owner = tile.owner;
                    d.tile = tile.id;
                    d.light_count = kLightDivBatch;
                    state_.divisions.push_back(d);
                }
            } else if (s.type == BuildingType::MilitaryFactory) {
                s.prod_timer += dt * eff;
                if (s.prod_timer >= kHeavyDivBuildTime) {
                    s.prod_timer -= kHeavyDivBuildTime;
                    s.queue_count -= 1;
                    Division d;
                    d.id = state_.next_div_id++;
                    d.owner = tile.owner;
                    d.tile = tile.id;
                    d.heavy_count = kHeavyDivBatch;
                    state_.divisions.push_back(d);
                }
            } else if (s.type == BuildingType::MissileSilo) {
                // Warhead assembly requires stable Energy flow; stalls severely during deficit
                float nuke_rate = (eff >= 0.65f) ? eff : (eff * 0.25f);
                s.prod_timer += dt * nuke_rate;
                if (s.prod_timer >= kWarheadBuildTime) {
                    s.prod_timer -= kWarheadBuildTime;
                    s.queue_count -= 1;
                    s.warhead_count += 1;
                }
            }
        }
    }

    // Advance building-limited concurrent FIFO recruitment orders.
    if ((state_.disabled_sim_systems & SimSys_Recruitment) != 0) return;
    assign_active_recruit_orders(state_);
    bool any_completed = false;
    const TileId nt = static_cast<TileId>(state_.tiles.size());
    for (size_t i = 0; i < state_.recruit_orders.size();) {
        auto& o = state_.recruit_orders[i];
        if (!o.active || o.tile < 0 || o.tile >= nt) {
            ++i;
            continue;
        }
        const TileState& ts = state_.tiles[static_cast<size_t>(o.tile)];
        float eff = 1.0f;
        if (const auto* z = state_.find_zone(ts.zone_id)) eff = z->energy_efficiency;
        int b_cnt = count_recruit_buildings_in_range(state_, o.tile, o.owner, o.is_heavy);
        if (b_cnt <= 0) {
            state_.recruit_orders.erase(state_.recruit_orders.begin() + static_cast<ptrdiff_t>(i));
            any_completed = true;
            continue;
        }
        float build_time = o.is_heavy ? kHeavyDivBuildTime : kLightDivBuildTime;
        o.progress_timer += dt * eff * recruit_speed_mult(b_cnt);
        if (o.progress_timer >= build_time) {
            Division d;
            d.id = state_.next_div_id++;
            d.owner = o.owner;
            d.tile = o.tile;
            if (o.is_heavy) d.heavy_count = kHeavyDivBatch;
            else d.light_count = kLightDivBatch;
            state_.divisions.push_back(d);
            state_.recruit_orders.erase(state_.recruit_orders.begin() + static_cast<ptrdiff_t>(i));
            any_completed = true;
            continue;
        }
        ++i;
    }
    if (any_completed) assign_active_recruit_orders(state_);
    else sync_tile_recruit_mirrors(state_);
}

void Simulation::tick_economy(float dt) {
    const float out_mult = get_economy_richness_def(state_.economy_richness).output_mult *
                           clamp_val(state_.rules.economy_output_mult, 0.25f, 4.0f);
    // Aggregate friendly effective size per (tile, owner) so split stacks pay identical doomstack upkeep.
    std::unordered_map<uint64_t, float> hex_stack;
    for (const auto& d : state_.divisions) {
        if (d.embarked || d.tile < 0 || d.is_empty()) continue;
        uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                       static_cast<uint64_t>(d.owner);
        hex_stack[key] += d.effective_size();
    }

    // Assign division Energy upkeep continuously so stepping onto neutral/enemy hexes never drops upkeep to 0.
    std::unordered_map<ZoneId, float> zone_div_upkeep;
    const TileId econ_tile_cnt = static_cast<TileId>(state_.tiles.size());
    for (const auto& d : state_.divisions) {
        if (d.embarked || d.tile < 0 || d.tile >= econ_tile_cnt || d.is_empty()) continue;
        uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                       static_cast<uint64_t>(d.owner);
        float hex_eff = hex_stack.count(key) ? hex_stack[key] : d.effective_size();
        float u_mult = stack_upkeep_energy_mult(hex_eff, state_.rules.doomstack_penalty_mult);
        float upkeep = (d.light_count * kLightEnergyUpkeep + d.heavy_count * kHeavyEnergyUpkeep) * u_mult;

        ZoneId pay_zid = 0;
        const TileState& dtile = state_.tiles[static_cast<size_t>(d.tile)];
        if (dtile.zone_id != 0 &&
            (dtile.owner == d.owner ||
             (dtile.owner != kNeutralNation && state_.diplomacy.supplies_ally(dtile.owner, d.owner)))) {
            pay_zid = dtile.zone_id;
        } else {
            float best_d2 = 1e30f;
            for (const auto& oz : state_.zones) {
                if (oz.nation_id != d.owner || oz.tiles.empty()) continue;
                TileId ref_t = oz.tiles.front();
                if (ref_t < 0 || ref_t >= econ_tile_cnt) continue;
                float d2 = (dtile.center - state_.tiles[static_cast<size_t>(ref_t)].center).len_sq();
                if (d2 < best_d2) {
                    best_d2 = d2;
                    pay_zid = oz.id;
                }
            }
        }
        if (pay_zid != 0) zone_div_upkeep[pay_zid] += upkeep;
    }

    for (auto& z : state_.zones) {
        float raw_rate = 0.0f;
        float fac_cap = 0.0f;
        float e_prod = kBaseTileEnergy * 1.5f; // tiny baseline so countries can recover
        float e_upkeep = 0.0f;
        float e_cap = kBaseEnergyCap;
        float m_cap = kBaseMetalCap;

        z.has_airport = false;
        z.has_seaport = false;

        for (TileId tid : z.tiles) {
            const TileState& t = state_.tiles[tid];
            for (const auto& s : t.slots) {
                if (s.type == BuildingType::None || !s.operational) continue;
                e_upkeep += state_.get_slot_energy_upkeep(s);
                if (is_dynamic_building(s.type)) {
                    if (const auto* db = state_.find_dynamic_building(s.custom_id)) {
                        raw_rate += db->raw_output * out_mult * deposit_richness_mult(t.deposit);
                        fac_cap += db->factory_cap * out_mult;
                        e_prod += db->energy_prod;
                        e_cap += db->energy_prod * 9.0f;
                        if (dt > 0.0f && t.owner != kNeutralNation) {
                            for (const auto& [rid, rrate] : db->resource_rates) {
                                state_.add_nation_resource(t.owner, rid, rrate * dt);
                            }
                        }
                    }
                    continue;
                }
                if (is_custom_building(s.type)) {
                    int ci = custom_building_index(s.type);
                    if (ci >= 0 && ci < 6 && state_.custom_buildings[static_cast<size_t>(ci)].active) {
                        const auto& cb = state_.custom_buildings[static_cast<size_t>(ci)];
                        raw_rate += cb.raw_output * out_mult * deposit_richness_mult(t.deposit);
                        fac_cap += cb.factory_cap * out_mult;
                        e_prod += cb.energy_prod;
                        e_cap += cb.energy_prod * 9.0f;
                    }
                    continue;
                }
                int vi = static_cast<int>(s.type);
                bool has_ov = (vi >= 0 && vi < kBuildingTypeCount &&
                               state_.vanilla_building_overrides[static_cast<size_t>(vi)].active);
                if (has_ov) {
                    const auto& ov = state_.vanilla_building_overrides[static_cast<size_t>(vi)];
                    if (ov.raw_output > 0.0f) raw_rate += ov.raw_output * out_mult * deposit_richness_mult(t.deposit);
                    if (ov.factory_cap > 0.0f) fac_cap += ov.factory_cap * out_mult;
                    if (ov.energy_prod > 0.0f) {
                        e_prod += ov.energy_prod;
                        e_cap += ov.energy_prod * 9.0f;
                    }
                }
                switch (s.type) {
                    case BuildingType::Mine:
                        m_cap += kMineMetalCapBonus;
                        if (!(has_ov && state_.vanilla_building_overrides[static_cast<size_t>(vi)].raw_output > 0.0f)) {
                            raw_rate += ((t.biome == Biome::Highlands) ? kMineRawHighlands : kMineRawPlains) *
                                        out_mult * deposit_richness_mult(t.deposit);
                        }
                        break;
                    case BuildingType::Factory:
                        m_cap += kFactoryMetalCapBonus;
                        e_cap += kFactoryEnergyCapBonus;
                        if (!(has_ov && state_.vanilla_building_overrides[static_cast<size_t>(vi)].factory_cap > 0.0f)) {
                            fac_cap += kFactoryConvertRate * out_mult;
                        }
                        break;
                    case BuildingType::Reactor:
                        if (!(has_ov && state_.vanilla_building_overrides[static_cast<size_t>(vi)].energy_prod > 0.0f)) {
                            e_prod += kReactorEnergyProd;
                            e_cap += kReactorEnergyCapBonus;
                        }
                        break;
                    case BuildingType::StorageDepot:
                        m_cap += kDepotMetalCapBonus;
                        e_cap += kDepotEnergyCapBonus;
                        break;
                    case BuildingType::MissileSilo:
                        if (s.queue_count > 0) e_upkeep += kWarheadAssemblyEnergyRate;
                        break;
                    case BuildingType::Airport:
                        z.has_airport = true;
                        break;
                    case BuildingType::Seaport:
                        z.has_seaport = true;
                        break;
                    default:
                        break;
                }
            }
        }

        // Army, air, and naval upkeep paid by local Supply Zone (including allied divisions when resource support is enabled)
        if (auto it = zone_div_upkeep.find(z.id); it != zone_div_upkeep.end()) {
            e_upkeep += it->second;
        }
        for (const auto& a : state_.air_units) {
            if (a.owner != z.nation_id || a.state == AirState::Destroyed || a.home_tile < 0) continue;
            if (state_.tiles[a.home_tile].zone_id == z.id) {
                e_upkeep += kAirEnergyUpkeep[static_cast<int>(a.type)];
            }
        }
        for (const auto& s : state_.naval_units) {
            if (s.owner != z.nation_id || s.hp <= 0.0f || s.home_tile < 0) continue;
            if (state_.tiles[s.home_tile].zone_id == z.id) {
                e_upkeep += kNavalEnergyUpkeep[static_cast<int>(s.type)];
            }
        }

        z.metal_cap = m_cap;
        z.energy_cap = e_cap;
        z.raw_extracted_rate = raw_rate;
        z.factory_cap_rate = fac_cap;
        z.energy_prod_rate = e_prod;
        z.energy_upkeep_rate = e_upkeep;

        // Energy update & efficiency penalty with hysteresis to avoid 1-tick flickering near 0
        float net_e = e_prod - e_upkeep;
        z.energy = clamp_val(z.energy + net_e * dt, 0.0f, e_cap);
        if (net_e >= 0.0f) {
            z.energy_efficiency = 1.0f;
        } else {
            float raw_eff = clamp_val(e_prod / std::max(0.5f, e_upkeep), 0.15f, 1.0f);
            float em = clamp_val(state_.rules.energy_deficit_penalty_mult, 0.0f, 2.0f);
            float def_eff = clamp_val(1.0f - (1.0f - raw_eff) * em, 0.10f, 1.0f);
            bool was_deficit = (z.energy_efficiency < 0.999f);
            if (!was_deficit && z.energy > 0.5f) {
                z.energy_efficiency = 1.0f;
            } else if (was_deficit && z.energy >= 4.0f) {
                z.energy_efficiency = 1.0f;
            } else {
                z.energy_efficiency = def_eff;
            }
        }

        // Hidden Raw Resource is converted by Factories into visible Metal up to metal_cap
        // (never truncates existing reserves already above cap).
        float metal_rate = std::min(raw_rate, fac_cap) * z.energy_efficiency;
        z.metal_net_rate = metal_rate;
        if (z.metal < m_cap) {
            z.metal = std::min(m_cap, z.metal + metal_rate * dt);
        }
    }
    if (dt > 0.0f && !state_.custom_resource_defs.empty()) {
        for (const auto& n : state_.nations) {
            if (!n.alive) continue;
            for (const auto& cr : state_.custom_resource_defs) {
                if (std::abs(cr.base_rate) > 1e-6f) {
                    state_.add_nation_resource(n.id, cr.id, cr.base_rate * dt);
                }
            }
        }
    }
}

void Simulation::tick_divisions(float dt) {
    // Aggregate friendly effective size per (tile, owner) so split stacks pay identical movement penalty.
    std::unordered_map<uint64_t, float> hex_stack;
    for (const auto& d : state_.divisions) {
        if (d.embarked || d.tile < 0 || d.is_empty()) continue;
        uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                       static_cast<uint64_t>(d.owner);
        hex_stack[key] += d.effective_size();
    }

    // Update rally-merge targets dynamically
    for (auto& d : state_.divisions) {
        if (d.embarked || d.merge_target_id == 0) continue;
        auto* anchor = state_.find_division(d.merge_target_id);
        if (!anchor || anchor->owner != d.owner || anchor->embarked) {
            d.merge_target_id = 0;
            continue;
        }
        if (d.tile == anchor->tile) {
            anchor->light_count += d.light_count;
            anchor->heavy_count += d.heavy_count;
            d.light_count = 0.0f;
            d.heavy_count = 0.0f;
            d.path.clear();
            d.next_tile = kInvalidTile;
            d.merge_target_id = 0;
            continue;
        }
        if (d.path.empty() || d.path.back() != anchor->tile) {
            d.path = find_land_path(state_, d.tile, anchor->tile, d.owner);
        }
    }

    auto tile_needs_capture = [&](const Division& d, TileId tid) -> bool {
        if (tid < 0 || tid >= static_cast<TileId>(state_.tiles.size())) return false;
        NationId ow = state_.tiles[tid].owner;
        if (ow == d.owner) return false;
        return ow == kNeutralNation || state_.diplomacy.are_at_war(d.owner, ow);
    };

    for (auto& d : state_.divisions) {
        d.waiting_capture = false;
        if (d.embarked || d.is_empty()) continue;

        if (d.in_combat) continue; // paused while fighting on tile

        // Sequential planned waypoint offensive state machine:
        // Hold on any neutral or war-enemy tile until 100% PRIMARY capture completes,
        // then immediately advance without waiting for stabilization_timer cooldown!
        if (!d.waypoints.empty()) {
            if (tile_needs_capture(d, d.tile)) {
                d.waiting_capture = true;
                d.next_tile = kInvalidTile;
                d.move_progress = 0.0f;
                continue;
            }
            while (!d.waypoints.empty() && d.waypoints.front() == d.tile) {
                d.waypoints.erase(d.waypoints.begin());
            }
            if (d.path.empty() && !d.waypoints.empty()) {
                d.path = find_land_path(state_, d.tile, d.waypoints.front(), d.owner);
                if (d.path.empty()) {
                    d.waypoints.clear();
                    continue;
                }
            }
        }

        if (d.path.empty()) {
            d.next_tile = kInvalidTile;
            d.move_progress = 0.0f;
            continue;
        }

        if (d.next_tile == kInvalidTile) {
            TileId next = d.path.front();
            if (next < 0 || next >= static_cast<TileId>(state_.tiles.size()) ||
                state_.tiles[next].biome == Biome::Water ||
                find_edge_index(state_.tiles[d.tile], next) < 0 ||
                !state_.diplomacy.can_enter_territory(d.owner, state_.tiles[next].owner)) {
                d.path.clear();
                d.waypoints.clear();
                continue;
            }
            d.next_tile = next;
            d.move_progress = 0.0f;
        }

        // Compute movement speed including terrain and Wall (slows ALL divisions entering or exiting!)
        float speed = kBaseMoveSpeed;
        if (state_.tiles[d.next_tile].biome == Biome::Highlands) speed *= 0.80f;
        if (crosses_wall(state_, d.tile, d.next_tile)) speed *= kWallSpeedMult;

        // Movement energy cost and speed slowdown with hex-level anti-doomstack penalty
        uint64_t hkey = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                        static_cast<uint64_t>(d.owner);
        float eff_s = hex_stack.count(hkey) ? hex_stack[hkey] : d.effective_size();
        speed *= stack_move_speed_mult(eff_s, state_.rules.doomstack_penalty_mult);
        float e_mult = stack_move_energy_mult(eff_s, state_.rules.doomstack_penalty_mult);
        float base_e_rate = (d.light_count * kLightMoveEnergy + d.heavy_count * kHeavyMoveEnergy) * e_mult;
        float e_cost = base_e_rate * dt;

        // Deduct from local Supply Zone (own zone or allied host with resource support enabled)
        SupplyZone* z = state_.find_division_supply_zone(d);
        if (z) {
            speed *= (0.30f + 0.70f * z->energy_efficiency);
            if (z->energy >= e_cost) {
                z->energy -= e_cost;
            } else {
                z->energy = 0.0f;
                speed *= 0.30f; // energy-starved crawl
            }
        } else {
            // Moving across neutral/enemy land without direct zone tile uses modest slowdown
            speed *= 0.90f;
        }

        d.move_progress += speed * dt;
        if (d.move_progress >= 1.0f) {
            d.tile = d.next_tile;
            d.next_tile = kInvalidTile;
            d.move_progress = 0.0f;
            if (!d.path.empty()) d.path.erase(d.path.begin());

            // On arriving at a waypoint, pop only if tile is already owned/non-hostile;
            // otherwise keep it queued so next tick waits for 100% primary capture!
            if (!d.waypoints.empty() && d.tile == d.waypoints.front()) {
                if (!tile_needs_capture(d, d.tile)) {
                    d.waypoints.erase(d.waypoints.begin());
                } else {
                    d.path.clear();
                    d.waiting_capture = true;
                }
            }
        }
    }

    // Complete any arrivals for rally-merge
    for (auto& d : state_.divisions) {
        if (d.embarked || d.merge_target_id == 0 || d.is_empty()) continue;
        auto* anchor = state_.find_division(d.merge_target_id);
        if (anchor && anchor->owner == d.owner && !anchor->embarked && d.tile == anchor->tile) {
            anchor->light_count += d.light_count;
            anchor->heavy_count += d.heavy_count;
            d.light_count = 0.0f;
            d.heavy_count = 0.0f;
        }
    }

    state_.sanitize_divisions();
}

void Simulation::tick_air_and_missiles(float dt) {
    // Aircraft updates
    for (auto& a : state_.air_units) {
        if (a.state == AirState::Destroyed) continue;
        if (a.cooldown > 0.0f) a.cooldown = std::max(0.0f, a.cooldown - dt);

        // Guard invalid or captured home_tile
        if (a.home_tile < 0 || a.home_tile >= static_cast<TileId>(state_.tiles.size()) ||
            state_.tiles[a.home_tile].owner != a.owner ||
            !state_.tiles[a.home_tile].has_operational(BuildingType::Airport)) {
            TileId new_t = kInvalidTile;
            int new_s = -1;
            float best_d = 1e9f;
            Vec3 ref = (a.home_tile >= 0 && a.home_tile < static_cast<TileId>(state_.tiles.size()))
                ? state_.tiles[a.home_tile].center : a.pos_sphere;
            for (const auto& t2 : state_.tiles) {
                if (t2.owner != a.owner) continue;
                for (int s2 = 0; s2 < kMaxBuildingSlots; ++s2) {
                    if (t2.slots[s2].type == BuildingType::Airport && t2.slots[s2].operational &&
                        state_.count_air_at_slot(t2.id, s2) < kHangarCapacity) {
                        float d = geodesic_dist(ref, t2.center);
                        if (d < best_d) { best_d = d; new_t = t2.id; new_s = s2; }
                    }
                }
            }
            if (new_t != kInvalidTile) {
                a.home_tile = new_t;
                a.home_slot = new_s;
                a.dest_airport_tile = kInvalidTile;
                if (a.state == AirState::LogisticsActive || a.state == AirState::Idle) {
                    a.state = AirState::Idle;
                    a.flight_t = 0.0f;
                    a.route_tiles.clear();
                    a.pos_sphere = state_.tiles[new_t].center;
                }
            } else {
                if (a.embarked_div_id != 0) {
                    if (auto* d = state_.find_division(a.embarked_div_id)) {
                        d->light_count = 0.0f;
                        d->heavy_count = 0.0f;
                        d->embarked = false;
                    }
                    a.embarked_div_id = 0;
                }
                a.state = AirState::Destroyed;
                continue;
            }
        }

        if (a.state == AirState::Idle) {
            if (a.home_tile >= 0) a.pos_sphere = state_.tiles[a.home_tile].center;
            continue;
        }
        if (a.state == AirState::LogisticsActive) {
            continue; // managed by update_logistics
        }

        TileId from_t = (a.state == AirState::FlyingToTarget) ? a.home_tile : a.target_tile;
        TileId to_t = (a.state == AirState::FlyingToTarget) ? a.target_tile : a.home_tile;
        if (from_t < 0 || from_t >= static_cast<TileId>(state_.tiles.size()) ||
            to_t < 0 || to_t >= static_cast<TileId>(state_.tiles.size())) {
            a.state = AirState::Idle;
            a.flight_t = 0.0f;
            continue;
        }
        float arc = geodesic_dist(state_.tiles[from_t].center, state_.tiles[to_t].center);
        float ang_spd = (a.type == AirUnitType::FighterBomber) ? kFighterAngularSpeed
                      : (a.type == AirUnitType::TransportPlane ? kTransportAngularSpeed : kCargoAirAngularSpeed);
        a.flight_t += compute_air_flight_rate(arc, ang_spd, state_.rules.air_flight_duration_mult) * dt;
        a.pos_sphere = slerp_unit(state_.tiles[from_t].center, state_.tiles[to_t].center,
                                  clamp_val(a.flight_t, 0.0f, 1.0f));

        // AA check along route tiles during outbound flight
        if (a.state == AirState::FlyingToTarget && !a.route_tiles.empty()) {
            int cur_idx = std::min(static_cast<int>(a.route_tiles.size()) - 1,
                                   static_cast<int>(a.flight_t * a.route_tiles.size()));
            while (a.last_aa_check_idx < cur_idx) {
                ++a.last_aa_check_idx;
                TileId over = a.route_tiles[a.last_aa_check_idx];
                if (check_aa_interception(state_, a.owner, over, false, a.pos_sphere)) {
                    a.state = AirState::Destroyed;
                    // Destroy embarked troops if transport shot down
                    if (a.embarked_div_id != 0) {
                        if (auto* d = state_.find_division(a.embarked_div_id)) {
                            d->light_count = 0.0f;
                            d->heavy_count = 0.0f;
                            d->embarked = false;
                        }
                        a.embarked_div_id = 0;
                    }
                    break;
                }
            }
            if (a.state == AirState::Destroyed) continue;
        }

        if (a.flight_t >= 1.0f) {
            if (a.state == AirState::FlyingToTarget) {
                if (a.type == AirUnitType::FighterBomber) {
                    // Air strike damages enemy divisions & slightly scratches operational buildings
                    TileState& tt = state_.tiles[a.target_tile];
                    state_.push_vfx(VfxType::AirStrike, tt.center, tt.center, Color4::from_hex(0xEF4444), 0.7f);
                    for (auto& d : state_.divisions) {
                        if (!d.embarked && d.tile == a.target_tile && state_.diplomacy.are_at_war(a.owner, d.owner)) {
                            d.light_count = std::max(0.0f, d.light_count * 0.78f - 2.0f);
                            d.heavy_count = std::max(0.0f, d.heavy_count * 0.86f - 0.8f);
                        }
                    }
                    a.state = AirState::Returning;
                    a.flight_t = 0.0f;
                } else if (a.type == AirUnitType::TransportPlane) {
                    // Disembark carried division on target land tile
                    if (a.embarked_div_id != 0) {
                        if (auto* d = state_.find_division(a.embarked_div_id)) {
                            d->embarked = false;
                            d->tile = a.target_tile;
                            d->path.clear();
                            d->next_tile = kInvalidTile;
                        }
                        a.embarked_div_id = 0;
                    }
                    a.state = AirState::Returning;
                    a.flight_t = 0.0f;
                } else if (a.type == AirUnitType::CargoPlane) {
                    // Deliver manual airdrop payload to friendly/allied land hex
                    const TileState& tt = state_.tiles[a.target_tile];
                    if (tt.owner == a.owner || state_.diplomacy.are_allied(a.owner, tt.owner)) {
                        if (auto* dz = state_.find_zone(tt.zone_id)) {
                            dz->metal += a.cargo_metal;
                            dz->energy = std::min(dz->energy_cap, dz->energy + a.cargo_energy);
                        }
                        state_.push_vfx(VfxType::SupplyDrop, tt.center, tt.center, Color4::from_hex(0x10B981), 1.2f);
                    }
                    a.cargo_metal = 0.0f;
                    a.cargo_energy = 0.0f;
                    a.state = AirState::Returning;
                    a.flight_t = 0.0f;
                }
            } else {
                a.state = AirState::Idle;
                a.flight_t = 0.0f;
                a.cooldown = ((a.type == AirUnitType::CargoPlane) ? kAirdropCooldown : 3.0f) *
                             clamp_val(state_.rules.air_cooldown_mult, 0.25f, 3.0f);
                a.route_tiles.clear();
                a.pos_sphere = state_.tiles[a.home_tile].center;
            }
        }
    }

    state_.air_units.erase(
        std::remove_if(state_.air_units.begin(), state_.air_units.end(),
                       [](const AirUnit& a) { return a.state == AirState::Destroyed; }),
        state_.air_units.end());

    // Nuclear missiles update
    bool nuke_hit = false;
    for (auto& m : state_.missiles) {
        if (m.intercepted) continue;
        m.progress += m.speed * dt;
        Vec3 cur_pos = slerp_unit(state_.tiles[m.launch_tile].center,
                                  state_.tiles[m.target_tile].center,
                                  clamp_val(m.progress, 0.0f, 1.0f));

        if (!m.path_tiles.empty()) {
            int cur_idx = std::min(static_cast<int>(m.path_tiles.size()) - 1,
                                   static_cast<int>(m.progress * m.path_tiles.size()));
            while (m.last_aa_check_idx < cur_idx) {
                ++m.last_aa_check_idx;
                TileId over = m.path_tiles[m.last_aa_check_idx];
                if (check_aa_interception(state_, m.owner, over, true, cur_pos)) {
                    m.intercepted = true;
                    break;
                }
            }
            if (m.intercepted) continue;
        }

        if (m.progress >= 1.0f) {
            detonate_nuke(state_, m.owner, m.target_tile);
            if (mod_mgr_) mod_mgr_->hook_on_nuke_detonate(state_, m.target_tile, m.owner);
            m.intercepted = true; // mark for removal
            nuke_hit = true;
        }
    }
    state_.missiles.erase(
        std::remove_if(state_.missiles.begin(), state_.missiles.end(),
                       [](const NuclearMissile& m) { return m.intercepted; }),
        state_.missiles.end());

    if (nuke_hit) {
        recompute_supply_zones(state_);
    }
    state_.sanitize_divisions();
}

void Simulation::tick_naval(float dt) {
    const TileId n_tiles = static_cast<TileId>(state_.tiles.size());
    for (auto& s : state_.naval_units) {
        if (s.hp <= 0.0f) continue;
        if (s.attack_cd > 0.0f) s.attack_cd = std::max(0.0f, s.attack_cd - dt);
        if (s.supply_drop_cooldown > 0.0f) s.supply_drop_cooldown = std::max(0.0f, s.supply_drop_cooldown - dt);

        // STRICT INVARIANT SAFEGUARD: no tick may ever leave a ship on a land tile!
        if (s.current_tile < 0 || s.current_tile >= n_tiles ||
            state_.tiles[s.current_tile].biome != Biome::Water) {
            TileId wt = find_adjacent_water_tile(state_, s.current_tile);
            if (wt == kInvalidTile) wt = find_adjacent_water_tile(state_, s.home_tile);
            if (wt == kInvalidTile) {
                for (const auto& t : state_.tiles) {
                    if (t.biome == Biome::Water) { wt = t.id; break; }
                }
            }
            s.current_tile = wt;
            s.next_tile = kInvalidTile;
            s.path.clear();
            s.move_progress = 0.0f;
        }

        if (!s.path.empty()) {
            if (s.next_tile == kInvalidTile) {
                TileId cand = s.path.front();
                if (cand < 0 || cand >= n_tiles || state_.tiles[cand].biome != Biome::Water) {
                    s.path.clear();
                    s.next_tile = kInvalidTile;
                    s.move_progress = 0.0f;
                } else {
                    s.next_tile = cand;
                    s.move_progress = 0.0f;
                }
            }
            if (s.next_tile != kInvalidTile) {
                float ship_speed = (s.type == NavalUnitType::CargoShip && s.logistics_active) ? 1.05f : 0.85f;
                s.move_progress += ship_speed * dt;
                if (s.move_progress >= 1.0f) {
                    s.current_tile = s.next_tile;
                    s.next_tile = kInvalidTile;
                    s.move_progress = 0.0f;
                    s.path.erase(s.path.begin());

                    // Sea mine detonation check on water hex entry (+30% per operational hostile mine; 1 mine consumed)
                    {
                        TileState& wt = state_.tiles[s.current_tile];
                        int hostile_mines = 0;
                        int det_slot = -1;
                        NationId mine_owner = kNeutralNation;
                        for (int ms = 0; ms < kMaxBuildingSlots; ++ms) {
                            const auto& sl = wt.slots[ms];
                            if (sl.type == BuildingType::SeaMine && sl.operational &&
                                sl.slot_owner != kNeutralNation &&
                                state_.diplomacy.are_at_war(sl.slot_owner, s.owner)) {
                                if (det_slot < 0) {
                                    det_slot = ms;
                                    mine_owner = sl.slot_owner;
                                }
                                ++hostile_mines;
                            }
                        }
                        if (hostile_mines > 0 && det_slot >= 0) {
                            float chance = clamp_val(hostile_mines * kSeaMineTriggerChance, 0.0f, 0.95f);
                            if (state_.rng.next_float() < chance) {
                                wt.slots[det_slot] = BuildingSlot{};
                                s.hp = 0.0f;
                                if (s.embarked_div_id != 0) {
                                    if (auto* dv = state_.find_division(s.embarked_div_id)) {
                                        dv->light_count = 0.0f;
                                        dv->heavy_count = 0.0f;
                                        dv->embarked = false;
                                    }
                                    s.embarked_div_id = 0;
                                }
                                state_.push_vfx(VfxType::MineExplosion, wt.center, wt.center,
                                                Color4::from_hex(0xF97316), 1.3f);
                                state_.push_sound_cue("mine_explode");
                                const Nation* mn = state_.find_nation(mine_owner);
                                const Nation* vn = state_.find_nation(s.owner);
                                std::string mname = mn ? mn->name : ("#" + std::to_string(mine_owner));
                                std::string vname = vn ? vn->name : ("#" + std::to_string(s.owner));
                                state_.push_history(HistoryCategory::Military, mine_owner,
                                                    mname + tr(" sea mine sank ", ": морская мина потопила корабль ") +
                                                    vname + " (#" + std::to_string(s.current_tile) + ")");
                                continue;
                            }
                        }
                    }

                    // Check amphibious disembark onto adjacent coastal land tile (ship stays on Water!)
                    if (s.path.empty() && s.type == NavalUnitType::TransportShip &&
                        s.embarked_div_id != 0 && s.disembark_target_tile != kInvalidTile) {
                        if (s.disembark_target_tile >= 0 && s.disembark_target_tile < n_tiles &&
                            state_.tiles[s.disembark_target_tile].biome != Biome::Water &&
                            find_edge_index(state_.tiles[s.current_tile], s.disembark_target_tile) >= 0) {
                            if (auto* d = state_.find_division(s.embarked_div_id)) {
                                d->embarked = false;
                                d->tile = s.disembark_target_tile;
                                d->path.clear();
                                d->next_tile = kInvalidTile;
                                d->move_progress = 0.0f;
                            }
                            s.embarked_div_id = 0;
                            s.disembark_target_tile = kInvalidTile;
                        }
                    }
                    // Check CargoShip coastal supply drop delivery
                    if (s.path.empty() && s.type == NavalUnitType::CargoShip &&
                        s.supply_drop_tile != kInvalidTile &&
                        s.supply_drop_tile >= 0 && s.supply_drop_tile < n_tiles &&
                        find_edge_index(state_.tiles[s.current_tile], s.supply_drop_tile) >= 0) {
                        const TileState& dtile = state_.tiles[s.supply_drop_tile];
                        if (dtile.owner == s.owner || state_.diplomacy.are_allied(s.owner, dtile.owner)) {
                            if (auto* dz = state_.find_zone(dtile.zone_id)) {
                                dz->metal += s.cargo_metal;
                                dz->energy = std::min(dz->energy_cap, dz->energy + s.cargo_energy);
                            }
                            state_.push_vfx(VfxType::SupplyDrop, dtile.center, dtile.center, Color4::from_hex(0x10B981), 1.2f);
                            if (const auto* nat = state_.find_nation(s.owner)) {
                                char hb[128];
                                std::snprintf(hb, sizeof(hb), "%s: морской сброс %.0fМ/%.0fЭ -> #%d",
                                              nat->name.c_str(), s.cargo_metal, s.cargo_energy, s.supply_drop_tile);
                                state_.push_history(HistoryCategory::Economy, s.owner, hb);
                            }
                        }
                        s.cargo_metal = 0.0f;
                        s.cargo_energy = 0.0f;
                        s.supply_drop_tile = kInvalidTile;
                        s.supply_drop_cooldown = kNavalDropCooldown * clamp_val(state_.rules.air_cooldown_mult, 0.25f, 3.0f);
                    }
                }
            }
        } else if (s.type == NavalUnitType::CargoShip &&
                   s.supply_drop_tile != kInvalidTile &&
                   s.supply_drop_tile >= 0 && s.supply_drop_tile < n_tiles &&
                   find_edge_index(state_.tiles[s.current_tile], s.supply_drop_tile) >= 0) {
            const TileState& dtile = state_.tiles[s.supply_drop_tile];
            if (dtile.owner == s.owner || state_.diplomacy.are_allied(s.owner, dtile.owner)) {
                if (auto* dz = state_.find_zone(dtile.zone_id)) {
                    dz->metal += s.cargo_metal;
                    dz->energy = std::min(dz->energy_cap, dz->energy + s.cargo_energy);
                }
                state_.push_vfx(VfxType::SupplyDrop, dtile.center, dtile.center, Color4::from_hex(0x10B981), 1.2f);
            }
            s.cargo_metal = 0.0f;
            s.cargo_energy = 0.0f;
            s.supply_drop_tile = kInvalidTile;
            s.supply_drop_cooldown = kNavalDropCooldown * clamp_val(state_.rules.air_cooldown_mult, 0.25f, 3.0f);
        } else if (s.type == NavalUnitType::TransportShip &&
                   s.embarked_div_id != 0 && s.disembark_target_tile != kInvalidTile &&
                   s.disembark_target_tile >= 0 && s.disembark_target_tile < n_tiles &&
                   find_edge_index(state_.tiles[s.current_tile], s.disembark_target_tile) >= 0) {
            if (auto* d = state_.find_division(s.embarked_div_id)) {
                d->embarked = false;
                d->tile = s.disembark_target_tile;
                d->path.clear();
                d->next_tile = kInvalidTile;
                d->move_progress = 0.0f;
            }
            s.embarked_div_id = 0;
            s.disembark_target_tile = kInvalidTile;
        }

        // Warship auto-combat vs nearby enemy ships & coastal bombardment
        if (s.type == NavalUnitType::Warship && s.attack_cd <= 0.0f) {
            bool fired = false;
            for (auto& enemy : state_.naval_units) {
                if (enemy.owner == s.owner || enemy.hp <= 0.0f) continue;
                if (!state_.diplomacy.are_at_war(s.owner, enemy.owner)) continue;
                if (hex_graph_distance(state_, s.current_tile, enemy.current_tile, 2) <= 2) {
                    enemy.hp -= 24.0f;
                    s.attack_cd = 2.0f;
                    state_.push_vfx(VfxType::NavalShell,
                                    state_.tiles[s.current_tile].center,
                                    state_.tiles[enemy.current_tile].center,
                                    Color4::from_hex(0x38BDF8), 0.4f);
                    fired = true;
                    break;
                }
            }
            if (!fired) {
                for (TileId nb : state_.tiles[s.current_tile].neighbors) {
                    if (nb < 0 || state_.tiles[nb].biome == Biome::Water) continue;
                    for (auto& d : state_.divisions) {
                        if (!d.embarked && d.tile == nb && state_.diplomacy.are_at_war(s.owner, d.owner) && !d.is_empty()) {
                            d.light_count = std::max(0.0f, d.light_count - 2.2f);
                            d.heavy_count = std::max(0.0f, d.heavy_count - 0.6f);
                            s.attack_cd = 2.5f;
                            state_.push_vfx(VfxType::NavalShell,
                                            state_.tiles[s.current_tile].center,
                                            state_.tiles[nb].center,
                                            Color4::from_hex(0xF59E0B), 0.45f);
                            fired = true;
                            break;
                        }
                    }
                    if (fired) break;
                }
            }
        }
    }

    state_.naval_units.erase(
        std::remove_if(state_.naval_units.begin(), state_.naval_units.end(),
                       [](const NavalUnit& s) { return s.hp <= 0.0f; }),
        state_.naval_units.end());
    state_.sanitize_divisions();
}

void Simulation::tick_planets_and_custom_units(float dt) {
    // Advance interplanetary transits
    std::vector<InterplanetaryTransit> arrived;
    for (auto& tr : state_.transits) {
        tr.elapsed += dt;
        if (tr.elapsed >= tr.duration) {
            arrived.push_back(tr);
        }
    }
    if (!arrived.empty()) {
        state_.transits.erase(
            std::remove_if(state_.transits.begin(), state_.transits.end(),
                           [](const InterplanetaryTransit& t) { return t.elapsed >= t.duration; }),
            state_.transits.end());
        for (const auto& tr : arrived) {
            auto deliver_to = [&](std::vector<TileState>& p_tiles,
                                  std::vector<SupplyZone>& p_zones,
                                  std::vector<Division>& p_divs,
                                  bool is_active_planet) {
                if (p_tiles.empty()) return;
                TileId land = kInvalidTile;
                if (tr.target_tile >= 0 && tr.target_tile < static_cast<TileId>(p_tiles.size()) &&
                    p_tiles[static_cast<size_t>(tr.target_tile)].biome != Biome::Water) {
                    land = tr.target_tile;
                }
                if (land == kInvalidTile) {
                    for (const auto& t : p_tiles) {
                        if (t.biome != Biome::Water && t.owner == tr.owner) { land = t.id; break; }
                    }
                }
                bool claimed = false;
                if (land == kInvalidTile) {
                    for (auto& t : p_tiles) {
                        if (t.biome != Biome::Water && t.owner == kNeutralNation) {
                            t.owner = tr.owner;
                            land = t.id;
                            claimed = true;
                            break;
                        }
                    }
                }
                if (land == kInvalidTile) {
                    for (const auto& t : p_tiles) {
                        if (t.biome != Biome::Water) { land = t.id; break; }
                    }
                }
                if (land == kInvalidTile) return;
                if (claimed && is_active_planet) {
                    recompute_supply_zones(state_);
                }
                if (tr.light_count >= Division::kMinAliveUnits || tr.heavy_count >= Division::kMinAliveUnits) {
                    Division d;
                    d.id = state_.next_div_id++;
                    d.owner = tr.owner;
                    d.tile = land;
                    d.light_count = tr.light_count;
                    d.heavy_count = tr.heavy_count;
                    p_divs.push_back(d);
                }
                if (tr.cargo_metal > 0.0f || tr.cargo_energy > 0.0f) {
                    SupplyZone* dst_z = nullptr;
                    for (auto& z : p_zones) {
                        if (z.nation_id == tr.owner &&
                            (!dst_z || z.id == p_tiles[static_cast<size_t>(land)].zone_id)) {
                            dst_z = &z;
                        }
                    }
                    if (!dst_z && claimed) {
                        SupplyZone nz;
                        nz.id = state_.next_zone_id++;
                        nz.nation_id = tr.owner;
                        nz.tiles.push_back(land);
                        p_tiles[static_cast<size_t>(land)].zone_id = nz.id;
                        p_zones.push_back(nz);
                        dst_z = &p_zones.back();
                    }
                    if (dst_z) {
                        dst_z->metal += tr.cargo_metal;
                        dst_z->energy = clamp_val(dst_z->energy + tr.cargo_energy, 0.0f, dst_z->energy_cap);
                    }
                }
                if (!tr.unit_type_id.empty()) {
                    const auto* udef = state_.find_unit_type(tr.unit_type_id);
                    CustomUnit cu;
                    cu.id = state_.next_custom_unit_id++;
                    cu.type_id = tr.unit_type_id;
                    cu.owner = tr.owner;
                    cu.planet_id = tr.to_planet;
                    cu.tile = land;
                    cu.pos_sphere = p_tiles[static_cast<size_t>(land)].center;
                    cu.max_hp = udef ? udef->max_hp : 100.0f;
                    cu.hp = cu.max_hp;
                    state_.custom_units.push_back(std::move(cu));
                }
            };

            if (tr.to_planet == state_.active_planet_id) {
                deliver_to(state_.tiles, state_.zones, state_.divisions, true);
            } else {
                for (auto& pl : state_.extra_planets) {
                    if (pl.id == tr.to_planet) {
                        deliver_to(pl.tiles, pl.zones, pl.divisions, false);
                        break;
                    }
                }
            }
            if (mod_mgr_) {
                mod_mgr_->hook_on_planet_arrival(state_, tr);
            }
        }
    }

    // Advance custom units on the active planet
    const TileId n_tiles = static_cast<TileId>(state_.tiles.size());
    for (auto& u : state_.custom_units) {
        if (u.hp <= 0.0f || u.planet_id != state_.active_planet_id) continue;
        if (u.attack_cd > 0.0f) u.attack_cd = std::max(0.0f, u.attack_cd - dt);
        const ModUnitTypeDef* def = state_.find_unit_type(u.type_id);
        float spd = def ? def->speed : 0.45f;
        float atk = def ? def->attack : 0.0f;
        float rng = def ? def->attack_range : 0.35f;

        if (u.target_tile >= 0 && u.target_tile < n_tiles && u.target_tile != u.tile) {
            if (u.tile < 0 || u.tile >= n_tiles) u.tile = u.target_tile;
            const Vec3& p0 = state_.tiles[static_cast<size_t>(u.tile)].center;
            const Vec3& p1 = state_.tiles[static_cast<size_t>(u.target_tile)].center;
            float dist = std::max(0.05f, geodesic_dist(p0, p1));
            u.move_t += (spd / dist) * dt;
            if (u.move_t >= 1.0f) {
                u.tile = u.target_tile;
                u.target_tile = kInvalidTile;
                u.move_t = 0.0f;
                u.pos_sphere = p1;
            } else {
                u.pos_sphere = slerp_unit(p0, p1, clamp_val(u.move_t, 0.0f, 1.0f));
            }
        } else if (u.tile >= 0 && u.tile < n_tiles) {
            u.pos_sphere = state_.tiles[static_cast<size_t>(u.tile)].center;
        }

        if (atk > 0.01f && u.attack_cd <= 0.0f) {
            bool fired = false;
            for (auto& enemy : state_.custom_units) {
                if (enemy.id == u.id || enemy.hp <= 0.0f || enemy.planet_id != u.planet_id) continue;
                if (!state_.diplomacy.are_at_war(u.owner, enemy.owner)) continue;
                if (geodesic_dist(u.pos_sphere, enemy.pos_sphere) <= rng) {
                    enemy.hp -= atk;
                    u.attack_cd = 1.6f;
                    state_.push_vfx(VfxType::AATracer, u.pos_sphere, enemy.pos_sphere,
                                    def ? def->color : Color4::from_hex(0x38BDF8), 0.35f);
                    fired = true;
                    break;
                }
            }
            if (!fired) {
                for (auto& d : state_.divisions) {
                    if (d.embarked || d.is_empty() || d.tile < 0 || d.tile >= n_tiles) continue;
                    if (!state_.diplomacy.are_at_war(u.owner, d.owner)) continue;
                    const Vec3& dp = state_.tiles[static_cast<size_t>(d.tile)].center;
                    if (geodesic_dist(u.pos_sphere, dp) <= rng) {
                        d.light_count = std::max(0.0f, d.light_count - atk * 0.12f);
                        d.heavy_count = std::max(0.0f, d.heavy_count - atk * 0.05f);
                        u.attack_cd = 1.6f;
                        state_.push_vfx(VfxType::AATracer, u.pos_sphere, dp,
                                        def ? def->color : Color4::from_hex(0x38BDF8), 0.35f);
                        break;
                    }
                }
            }
        }
    }
    state_.custom_units.erase(
        std::remove_if(state_.custom_units.begin(), state_.custom_units.end(),
                       [](const CustomUnit& u) { return u.hp <= 0.0f; }),
        state_.custom_units.end());
}

void Simulation::tick_vfx(float dt) {
    for (auto& v : state_.vfx_events) v.age += dt;
    state_.vfx_events.erase(
        std::remove_if(state_.vfx_events.begin(), state_.vfx_events.end(),
                       [](const VfxEvent& v) { return v.age >= v.duration; }),
        state_.vfx_events.end());
    for (auto& cv : state_.custom_vfx) cv.age += dt;
    state_.custom_vfx.erase(
        std::remove_if(state_.custom_vfx.begin(), state_.custom_vfx.end(),
                       [](const CustomVfxInstance& cv) { return cv.age >= cv.duration; }),
        state_.custom_vfx.end());
}

void Simulation::aggregate_nation_stats() {
    for (auto& n : state_.nations) {
        n.total_raw_rate = 0.0f;
        n.total_factory_cap = 0.0f;
        n.total_metal_rate = 0.0f;
        n.total_metal = 0.0f;
        n.total_energy = 0.0f;
        n.total_energy_prod = 0.0f;
        n.total_energy_upkeep = 0.0f;
        n.tile_count = 0;
        n.zone_count = 0;
        n.division_count = 0;
        n.total_light = 0.0f;
        n.total_heavy = 0.0f;
    }

    for (const auto& z : state_.zones) {
        if (auto* n = state_.find_nation(z.nation_id)) {
            n->total_raw_rate += z.raw_extracted_rate;
            n->total_factory_cap += z.factory_cap_rate;
            n->total_metal_rate += z.metal_net_rate;
            n->total_metal += z.metal;
            n->total_energy += z.energy;
            n->total_energy_prod += z.energy_prod_rate;
            n->total_energy_upkeep += z.energy_upkeep_rate;
            n->tile_count += static_cast<int>(z.tiles.size());
            n->zone_count += 1;
        }
    }
    for (const auto& d : state_.divisions) {
        if (d.is_empty()) continue;
        if (auto* n = state_.find_nation(d.owner)) {
            n->division_count += 1;
            n->total_light += d.light_count;
            n->total_heavy += d.heavy_count;
        }
    }

    int alive_count = 0;
    NationId last_alive = kNeutralNation;
    for (auto& n : state_.nations) {
        bool was_alive = n.alive;
        n.alive = (n.tile_count > 0 || n.division_count > 0);
        if (was_alive && !n.alive && state_.sim_time > 0.05f) {
            state_.push_history(HistoryCategory::War, n.id, "Страна " + n.name + " уничтожена!");
        }
        if (n.alive) {
            ++alive_count;
            last_alive = n.id;
        }
    }
    if ((state_.disabled_sim_systems & SimSys_Victory) == 0) {
        if (state_.nations.size() >= 2 && alive_count == 1) {
            state_.game_over = true;
            state_.winner_id = last_alive;
        } else if (!state_.game_over && state_.rules.match_time_limit_sec > 1.0f &&
                   state_.sim_time >= state_.rules.match_time_limit_sec) {
            NationId best_id = kNeutralNation;
            float best_score = -1.0f;
            for (const auto& n : state_.nations) {
                if (!n.alive) continue;
                float score = n.tile_count * 10.0f + n.total_light + 2.5f * n.total_heavy + 0.05f * n.total_metal;
                if (score > best_score) {
                    best_score = score;
                    best_id = n.id;
                }
            }
            state_.game_over = true;
            state_.winner_id = best_id;
            if (const auto* wn = state_.find_nation(best_id)) {
                state_.push_history(HistoryCategory::Diplomacy, best_id,
                                    "Лимит времени матча: победила " + wn->name + " по очкам!");
            }
        }
    }
}

void Simulation::step(float dt) {
    dt = clamp_val(dt, 0.0f, 0.1f);
    if (dt <= 0.0f) return;

    const uint32_t dis = state_.disabled_sim_systems;
    state_.sim_time += dt;
    state_.tick_count += 1;
    if ((dis & SimSys_Diplomacy) == 0) {
        state_.diplomacy.tick(state_, dt);
    }
    if ((dis & SimSys_Production) == 0) {
        tick_construction_and_production(dt);
    }
    if ((dis & SimSys_Economy) == 0) {
        tick_economy(dt);
    }
    const ZoneId zone_gen_after_econ = state_.next_zone_id;
    if ((dis & SimSys_Logistics) == 0) {
        update_logistics(state_, dt);
    }
    if ((dis & SimSys_Divisions) == 0) {
        tick_divisions(dt);
    }
    if ((dis & SimSys_Combat) == 0) {
        std::vector<NationId> prev_owners;
        if (mod_mgr_) {
            prev_owners.reserve(state_.tiles.size());
            for (const auto& t : state_.tiles) prev_owners.push_back(t.owner);
        }
        bool flipped = update_combat_and_capture(state_, dt);
        if (flipped) {
            if (mod_mgr_) {
                for (size_t i = 0; i < state_.tiles.size(); ++i) {
                    if (state_.tiles[i].owner != prev_owners[i]) {
                        mod_mgr_->hook_on_tile_captured(state_, static_cast<TileId>(i),
                                                        state_.tiles[i].owner, prev_owners[i]);
                    }
                }
            }
            recompute_supply_zones(state_);
        }
    }
    if ((dis & SimSys_AirMissiles) == 0) {
        tick_air_and_missiles(dt);
    }
    if ((dis & SimSys_Naval) == 0) {
        tick_naval(dt);
    }
    tick_planets_and_custom_units(dt);
    tick_vfx(dt);
    state_.sanitize_divisions();
    if ((dis & SimSys_Economy) == 0 && state_.next_zone_id != zone_gen_after_econ) {
        tick_economy(0.0f);
    }
    aggregate_nation_stats();
    if (mod_mgr_) {
        if (!state_.pending_nuke_events.empty()) {
            auto nukes = std::move(state_.pending_nuke_events);
            state_.pending_nuke_events.clear();
            for (const auto& ne : nukes) {
                mod_mgr_->hook_on_nuke_detonate(state_, ne.target, ne.attacker);
            }
        }
        mod_mgr_->hook_on_sim_tick(state_, dt);
        mod_mgr_->hook_on_tick(state_, dt);
    }
    if (state_.sim_time >= state_.next_stats_sample_time) {
        state_.record_stats_sample();
        state_.next_stats_sample_time = state_.sim_time + 5.0f;
    }
}

void Simulation::advance_client_visuals(float dt, float client_sim_rate) {
    dt = clamp_val(dt, 0.0f, 0.1f);
    if (dt <= 0.0f) return;
    tick_vfx(dt);
    for (auto& t : state_.tiles) {
        if (t.scorch_timer > 0.0f) {
            t.scorch_timer = std::max(0.0f, t.scorch_timer - dt);
        }
    }
    if (client_sim_rate <= 0.0f || state_.host_paused || state_.game_over) return;
    float sim_dt = std::min(dt * client_sim_rate, 0.25f);
    const TileId n_tiles = static_cast<TileId>(state_.tiles.size());
    std::unordered_map<uint64_t, float> hex_stack;
    for (const auto& d : state_.divisions) {
        if (d.embarked || d.tile < 0 || d.is_empty()) continue;
        uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                       static_cast<uint64_t>(d.owner);
        hex_stack[key] += d.effective_size();
    }
    for (auto& d : state_.divisions) {
        if (d.embarked || d.in_combat || d.next_tile < 0 || d.next_tile >= n_tiles || d.tile < 0 || d.tile >= n_tiles) continue;
        float spd = kBaseMoveSpeed;
        if (state_.tiles[d.next_tile].biome == Biome::Highlands) spd *= 0.80f;
        if (crosses_wall(state_, d.tile, d.next_tile)) spd *= kWallSpeedMult;
        uint64_t hkey = (static_cast<uint64_t>(static_cast<uint32_t>(d.tile)) << 16) |
                        static_cast<uint64_t>(d.owner);
        float eff_s = hex_stack.count(hkey) ? hex_stack[hkey] : d.effective_size();
        spd *= stack_move_speed_mult(eff_s, state_.rules.doomstack_penalty_mult);
        d.move_progress = std::min(0.98f, d.move_progress + spd * sim_dt);
    }
    for (auto& s : state_.naval_units) {
        if (s.hp <= 0.0f || s.next_tile < 0 || s.next_tile >= n_tiles) continue;
        float ship_spd = (s.type == NavalUnitType::CargoShip && s.logistics_active) ? 1.05f : 0.85f;
        s.move_progress = std::min(0.98f, s.move_progress + ship_spd * sim_dt);
    }
    for (auto& a : state_.air_units) {
        if (a.state != AirState::FlyingToTarget && a.state != AirState::Returning && a.state != AirState::LogisticsActive) continue;
        TileId ft = a.home_tile;
        TileId tt = (a.state == AirState::LogisticsActive) ? a.dest_airport_tile : a.target_tile;
        if (ft < 0 || ft >= n_tiles || tt < 0 || tt >= n_tiles) continue;
        float arc = geodesic_dist(state_.tiles[ft].center, state_.tiles[tt].center);
        float ang = (a.type == AirUnitType::FighterBomber) ? kFighterAngularSpeed
                  : (a.type == AirUnitType::TransportPlane ? kTransportAngularSpeed : kCargoAirAngularSpeed);
        float rate = compute_air_flight_rate(arc, ang, state_.rules.air_flight_duration_mult);
        if (a.state == AirState::LogisticsActive) {
            a.flight_t = std::min(a.flight_t < 1.0f ? 0.98f : 1.98f, a.flight_t + rate * sim_dt);
            if (a.flight_t < 1.0f) {
                a.pos_sphere = slerp_unit(state_.tiles[ft].center, state_.tiles[tt].center, clamp_val(a.flight_t, 0.0f, 1.0f));
            } else {
                a.pos_sphere = slerp_unit(state_.tiles[tt].center, state_.tiles[ft].center, clamp_val(a.flight_t - 1.0f, 0.0f, 1.0f));
            }
        } else {
            a.flight_t = std::min(0.98f, a.flight_t + rate * sim_dt);
            TileId p0 = (a.state == AirState::FlyingToTarget) ? ft : tt;
            TileId p1 = (a.state == AirState::FlyingToTarget) ? tt : ft;
            a.pos_sphere = slerp_unit(state_.tiles[p0].center, state_.tiles[p1].center, clamp_val(a.flight_t, 0.0f, 1.0f));
        }
    }
    for (auto& m : state_.missiles) {
        if (m.intercepted || m.launch_tile < 0 || m.launch_tile >= n_tiles || m.target_tile < 0 || m.target_tile >= n_tiles) continue;
        float arc = geodesic_dist(state_.tiles[m.launch_tile].center, state_.tiles[m.target_tile].center);
        float rate = compute_air_flight_rate(arc, kMissileAngularSpeed, state_.rules.air_flight_duration_mult);
        m.progress = std::min(0.98f, m.progress + rate * sim_dt);
    }
}

void Simulation::refresh_stats_only() {
    tick_economy(0.0f);
    aggregate_nation_stats();
}

void Simulation::load_scenario_for_play(const GameState& scenario_state, NationId human_nation_id) {
    state_ = scenario_state;
    state_.sim_time = 0.0f;
    state_.tick_count = 0;
    state_.game_over = false;
    state_.winner_id = kNeutralNation;
    state_.missiles.clear();
    state_.vfx_events.clear();

    for (auto& n : state_.nations) {
        n.controller = (n.id == human_nation_id) ? ControllerType::Human : ControllerType::AI;
        n.controller_peer_id = (n.id == human_nation_id) ? kPeerHost : kPeerAi;
        n.disconnected_human = false;
    }

    // Recompute coastal flags, validate seaports & keep all ships strictly on water
    for (auto& t : state_.tiles) {
        t.capturing_nation = kNeutralNation;
        t.capture_progress = 0.0f;
        t.capture_contributions.clear();
        t.stabilization_timer = 0.0f;
        t.scorch_timer = 0.0f;
        t.is_coastal = false;
        if (t.biome == Biome::Water) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && nb < static_cast<TileId>(state_.tiles.size()) &&
                state_.tiles[nb].biome == Biome::Water) {
                t.is_coastal = true;
                break;
            }
        }
    }

    recompute_supply_zones(state_);

    // Distribute each nation's configured start_metal & start_energy across its zones proportionally
    for (const auto& n : state_.nations) {
        size_t total_t = 0;
        for (const auto& z : state_.zones) {
            if (z.nation_id == n.id) total_t += z.tiles.size();
        }
        if (total_t == 0) continue;
        for (auto& z : state_.zones) {
            if (z.nation_id != n.id) continue;
            float frac = static_cast<float>(z.tiles.size()) / static_cast<float>(total_t);
            z.metal = std::max(0.0f, std::round(n.start_metal * frac));
            z.energy = clamp_val(std::round(n.start_energy * frac), 0.0f, z.energy_cap);
        }
    }

    tick_economy(0.0f);
    aggregate_nation_stats();
    state_.stats_history.clear();
    state_.action_history.clear();
    state_.record_stats_sample();
    state_.next_stats_sample_time = 5.0f;
}

} // namespace ch
