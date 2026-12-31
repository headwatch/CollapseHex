#include "ai/ai_controller.hpp"
#include "mods/mod_manager.hpp"
#include "simulation/combat.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace ch {

void AiController::reset() {
    timers_.clear();
    pending_sea_drops_.clear();
    pending_air_drops_.clear();
    action_counter_ = 0;
}

bool AiController::is_div_reserved(DivisionId did) const {
    for (const auto& op : pending_sea_drops_) if (op.div_id == did) return true;
    for (const auto& op : pending_air_drops_) if (op.div_id == did) return true;
    return false;
}

bool AiController::has_overseas_theater(const GameState& st, NationId nid, const SupplyZone& z) const {
    if (z.tiles.empty()) return false;
    TileId ref = z.tiles.front();
    // 1. Multiple disconnected own zones
    int zcnt = 0;
    for (const auto& oz : st.zones) if (oz.nation_id == nid) ++zcnt;
    if (zcnt >= 2) return true;
    // 2. Active war enemy with coastal/land tiles not reachable by land from this zone
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water || t.owner == nid) continue;
        if (t.owner != kNeutralNation && st.diplomacy.are_at_war(nid, t.owner)) {
            if (find_land_path(st, ref, t.id, nid).empty()) return true;
        }
    }
    // 3. Unclaimed island land tile reachable by sea or air when local expansion slows
    int neutral_adj = 0;
    for (TileId tid : z.tiles) {
        for (TileId nb : st.tiles[tid].neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner == kNeutralNation) {
                ++neutral_adj;
            }
        }
    }
    if (neutral_adj <= 2) {
        for (const auto& t : st.tiles) {
            if (t.biome != Biome::Water && t.owner == kNeutralNation && find_land_path(st, ref, t.id, nid).empty()) {
                return true;
            }
        }
    }
    return false;
}

void AiController::update(Simulation& sim, float dt) {
    if (auto* mm = sim.mod_manager()) {
        mm->hook_on_ai_tick(sim.state(), dt);
    }
    if ((sim.state().disabled_sim_systems & SimSys_AI) != 0) {
        return;
    }
    const DifficultyDef& diff = get_difficulty_def(sim.state().difficulty);

    // Decay pending transport operation TTLs
    for (auto& op : pending_sea_drops_) op.ttl -= dt;
    pending_sea_drops_.erase(
        std::remove_if(pending_sea_drops_.begin(), pending_sea_drops_.end(),
                       [](const PendingSeaDrop& op) { return op.ttl <= 0.0f; }),
        pending_sea_drops_.end());
    for (auto& op : pending_air_drops_) op.ttl -= dt;
    pending_air_drops_.erase(
        std::remove_if(pending_air_drops_.begin(), pending_air_drops_.end(),
                       [](const PendingAirDrop& op) { return op.ttl <= 0.0f; }),
        pending_air_drops_.end());

    // CRITICAL: Strictly skip ALL human-controlled and disconnected-human nations!
    std::vector<NationId> ai_nations;
    for (const auto& n : sim.state().nations) {
        if (n.is_ai_active() && n.alive) ai_nations.push_back(n.id);
    }

    for (NationId nid : ai_nations) {
        auto it = timers_.find(nid);
        if (it == timers_.end()) {
            // Stagger phase offsets so AI nations don't all spike on the exact same tick
            float phase = static_cast<float>(nid) * 0.37f;
            NationTimers nt;
            nt.econ = std::fmod(phase, diff.econ_interval);
            nt.prod = std::fmod(phase * 1.3f, diff.prod_interval);
            nt.army = std::fmod(phase * 0.7f, diff.army_interval);
            nt.spec = std::fmod(phase * 1.9f, diff.spec_interval);
            nt.diplo = std::fmod(phase * 2.1f, diff.diplo_interval);
            nt.transport = std::fmod(phase * 1.7f, diff.transport_interval);
            it = timers_.emplace(nid, nt).first;
        }

        auto& tm = it->second;
        float ai_dt = dt * clamp_val(sim.state().rules.ai_speed_mult, 0.25f, 3.0f);
        tm.econ += ai_dt;
        tm.prod += ai_dt;
        tm.army += ai_dt;
        tm.spec += ai_dt;
        tm.diplo += ai_dt;
        tm.transport += ai_dt;

        std::vector<SupplyZone> my_zones;
        if (tm.econ >= diff.econ_interval || tm.prod >= diff.prod_interval) {
            for (const auto& z : sim.state().zones) {
                if (z.nation_id == nid) my_zones.push_back(z);
            }
        }

        if (tm.econ >= diff.econ_interval) {
            tm.econ = 0.0f;
            for (const auto& z : my_zones) {
                evaluate_zone_economy(sim, nid, z, static_cast<int>(my_zones.size()), diff);
            }
        }
        if (tm.prod >= diff.prod_interval) {
            tm.prod = 0.0f;
            for (const auto& z : my_zones) {
                evaluate_military_production(sim, nid, z, diff);
            }
        }
        if (tm.army >= diff.army_interval) {
            tm.army = 0.0f;
            evaluate_armies(sim, nid, diff);
        }
        if (tm.transport >= diff.transport_interval) {
            tm.transport = 0.0f;
            evaluate_transports(sim, nid, diff);
        }
        if (tm.spec >= diff.spec_interval) {
            tm.spec = 0.0f;
            evaluate_air_naval_nukes(sim, nid, diff);
        }
        if (tm.diplo >= diff.diplo_interval) {
            tm.diplo = 0.0f;
            evaluate_diplomacy(sim, nid, diff);
        }
    }
}

namespace {

bool find_free_slot(const GameState& st, const SupplyZone& z,
                    bool prefer_highland, bool require_coastal,
                    bool prefer_frontline, TileId& out_tile, int& out_slot) {
    int best_score = -1000;
    TileId best_t = kInvalidTile;
    int best_s = -1;

    for (TileId tid : z.tiles) {
        const auto& t = st.tiles[tid];
        if (t.biome == Biome::Water || t.stabilization_timer > 0.0f) continue;
        if (require_coastal && !t.is_coastal) continue;
        int free_s = -1;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].type == BuildingType::None) { free_s = s; break; }
        }
        if (free_s < 0) continue;

        int score = 0;
        if (prefer_highland && t.biome == Biome::Highlands) score += 20;
        if (prefer_highland && t.biome == Biome::Plains) score += 2;
        bool is_front = false;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner != z.nation_id) {
                is_front = true;
                break;
            }
        }
        if (prefer_frontline && is_front) score += 15;
        if (!prefer_frontline && !is_front) score += 6;
        if (t.slots[0].type == BuildingType::None) score += 2;

        if (score > best_score) {
            best_score = score;
            best_t = tid;
            best_s = free_s;
        }
    }

    if (best_t == kInvalidTile) return false;
    out_tile = best_t;
    out_slot = best_s;
    return true;
}

int count_zone_building(const GameState& st, const SupplyZone& z, BuildingType bt) {
    int c = 0;
    for (TileId tid : z.tiles) {
        for (const auto& s : st.tiles[tid].slots) {
            if (s.type == bt) ++c;
        }
    }
    return c;
}

float nation_strength(const GameState& st, NationId nid) {
    const Nation* n = st.find_nation(nid);
    if (!n) return 1.0f;
    return std::max(1.0f, n->tile_count * 4.0f + n->total_light + n->total_heavy * 2.5f);
}

} // namespace

void AiController::evaluate_zone_economy(Simulation& sim, NationId nid, const SupplyZone& z, int nation_zones, const DifficultyDef& diff) {
    const auto& st = sim.state();
    float net_e = z.energy_prod_rate - z.energy_upkeep_rate;
    int mines = count_zone_building(st, z, BuildingType::Mine);
    int factories = count_zone_building(st, z, BuildingType::Factory);
    int reactors = count_zone_building(st, z, BuildingType::Reactor);
    int barracks = count_zone_building(st, z, BuildingType::Barracks);
    int mil_facs = count_zone_building(st, z, BuildingType::MilitaryFactory);
    int walls = count_zone_building(st, z, BuildingType::Wall);
    int airports = count_zone_building(st, z, BuildingType::Airport);
    int seaports = count_zone_building(st, z, BuildingType::Seaport);
    int aa_count = count_zone_building(st, z, BuildingType::AntiAir);
    int silos = count_zone_building(st, z, BuildingType::MissileSilo);
    int depots = count_zone_building(st, z, BuildingType::StorageDepot);

    bool is_easy = (diff.id == AiDifficulty::Easy);
    bool needs_transport = has_overseas_theater(st, nid, z);
    bool needs_ob_channel = false;
    for (const auto& ob : st.diplomacy.obligations) {
        if (ob.from == nid && find_resource_transfer_channel(st, nid, ob.to) == TransferChannel::None) {
            needs_ob_channel = true;
            break;
        }
    }
    AiPersonality pers = AiPersonality::Balanced;
    if (const auto* me = st.find_nation(nid)) pers = me->ai_personality;
    int max_mines = (pers == AiPersonality::Economist) ? 6 : 4;
    int max_facs  = (pers == AiPersonality::Economist) ? 6 : 4;
    int max_walls = (pers == AiPersonality::Defensive) ? 2 : 1;
    int max_aa    = (pers == AiPersonality::Defensive) ? 2 : 1;

    auto cost_of = [&](BuildingType bt) -> float {
        return st.effective_metal_cost(get_building_def(bt).metal_cost);
    };

    auto try_build = [&](BuildingType bt, bool highland, bool coastal, bool front) -> bool {
        if (st.rules.is_building_disabled(bt)) return false;
        if (z.metal < cost_of(bt)) return false;
        TileId t = kInvalidTile;
        int s = -1;
        if (!find_free_slot(st, z, highland, coastal, front, t, s)) return false;
        GameCommand cmd;
        cmd.type = CommandType::BuildStructure;
        cmd.tile = t;
        cmd.slot = s;
        cmd.sub_type = static_cast<uint8_t>(bt);
        if (sim.apply_command(cmd, nid)) {
            ++action_counter_;
            return true;
        }
        return false;
    };

    // 0. Urgent obligation delivery channel: build Airport if we owe resources with no channel
    if (needs_ob_channel && airports == 0 && try_build(BuildingType::Airport, false, false, false)) return;

    // 1. Maintain Energy surplus
    if ((net_e < 5.5f || z.energy < 45.0f) && reactors < static_cast<int>(z.tiles.size())) {
        if (try_build(BuildingType::Reactor, false, false, false)) return;
    }

    // 2. Chain Mine -> Factory (Easy occasionally builds suboptimally on plains)
    if (mines == 0 || (z.raw_extracted_rate <= z.factory_cap_rate + 1.0f && mines < max_mines)) {
        if (try_build(BuildingType::Mine, !is_easy, false, false)) return;
    }
    if (factories == 0 || (z.raw_extracted_rate > z.factory_cap_rate + 1.5f && factories < max_facs)) {
        if (try_build(BuildingType::Factory, false, false, false)) return;
    }

    // 2b. Expand storage capacity when approaching regional Metal or Energy cap
    int max_depots = (pers == AiPersonality::Economist) ? 3 : 2;
    if (depots < max_depots && (z.metal >= z.metal_cap * 0.82f || z.energy >= z.energy_cap * 0.88f)) {
        if (try_build(BuildingType::StorageDepot, false, false, false)) return;
    }

    // 3. Logistics & overseas transport infrastructure (Seaport / Airport)
    if (nation_zones >= 2 || needs_transport) {
        if (seaports == 0 && try_build(BuildingType::Seaport, false, true, false)) return;
        if (airports == 0 && net_e > 4.0f && try_build(BuildingType::Airport, false, false, false)) return;
    }

    // 4. Core military buildings
    if ((barracks == 0 || (pers == AiPersonality::Aggressive && barracks < 2 && z.metal > cost_of(BuildingType::Barracks) + 20.0f)) &&
        try_build(BuildingType::Barracks, false, false, true)) return;
    if (mil_facs == 0 && z.metal > cost_of(BuildingType::MilitaryFactory) + 15.0f && !is_easy &&
        try_build(BuildingType::MilitaryFactory, false, false, false)) return;

    // 5. Defense & strategic assets (MissileSilo is now a late-game prestige investment!)
    if (!is_easy && net_e > 7.5f) {
        if (walls < max_walls && z.tiles.size() >= 6 && z.metal > cost_of(BuildingType::Wall) + 25.0f &&
            try_build(BuildingType::Wall, false, false, true)) return;
        if (aa_count < max_aa && st.sim_time > 45.0f && z.metal > cost_of(BuildingType::AntiAir) + 20.0f &&
            try_build(BuildingType::AntiAir, false, false, false)) return;
        // Deploy defensive Sea Mines adjacent to owned coastal hexes during active wars
        if (!st.rules.is_building_disabled(BuildingType::SeaMine) &&
            z.metal > cost_of(BuildingType::SeaMine) + 40.0f) {
            bool at_war = false;
            for (const auto& on : st.nations) {
                if (on.id != nid && on.alive && st.diplomacy.are_at_war(nid, on.id)) { at_war = true; break; }
            }
            if (at_war) {
                int adj_mines = 0;
                TileId mine_water = kInvalidTile;
                for (TileId tid : z.tiles) {
                    if (!st.tiles[tid].is_coastal) continue;
                    for (TileId nb : st.tiles[tid].neighbors) {
                        if (nb < 0 || nb >= static_cast<TileId>(st.tiles.size()) ||
                            st.tiles[nb].biome != Biome::Water) continue;
                        bool has_free = false;
                        for (const auto& sl : st.tiles[nb].slots) {
                            if (sl.type == BuildingType::SeaMine && sl.slot_owner == nid) ++adj_mines;
                            if (sl.type == BuildingType::None) has_free = true;
                        }
                        if (has_free && mine_water == kInvalidTile) mine_water = nb;
                    }
                }
                if (adj_mines < 3 && mine_water != kInvalidTile) {
                    GameCommand cmd;
                    cmd.type = CommandType::BuildStructure;
                    cmd.tile = mine_water;
                    cmd.slot = 0;
                    cmd.sub_type = static_cast<uint8_t>(BuildingType::SeaMine);
                    if (sim.apply_command(cmd, nid)) { ++action_counter_; return; }
                }
            }
        }
        if (airports < 1 && st.sim_time > 50.0f && z.metal > cost_of(BuildingType::Airport) &&
            try_build(BuildingType::Airport, false, false, false)) return;
        if (seaports < 1 && st.sim_time > 55.0f && z.metal > cost_of(BuildingType::Seaport) &&
            try_build(BuildingType::Seaport, false, true, false)) return;
        if (!st.rules.is_building_disabled(BuildingType::MissileSilo) && st.rules.nuke_launch_allowed() &&
            silos < 1 && st.sim_time > 140.0f && net_e >= 14.0f &&
            z.metal >= cost_of(BuildingType::MissileSilo) + 40.0f && diff.nuke_willingness > 0.35f &&
            try_build(BuildingType::MissileSilo, false, false, false)) return;
    }
}

void AiController::evaluate_military_production(Simulation& sim, NationId nid, const SupplyZone& z, const DifficultyDef& diff) {
    const auto& st = sim.state();
    if (z.energy_prod_rate - z.energy_upkeep_rate < 1.5f && z.energy < 60.0f) return;

    bool needs_transport = has_overseas_theater(st, nid, z);
    int total_divs_in_zone = 0;
    for (const auto& d : st.divisions) {
        if (d.owner == nid && !d.embarked && d.tile >= 0 && st.tiles[d.tile].zone_id == z.id) {
            ++total_divs_in_zone;
        }
    }
    int base_cap = (diff.id == AiDifficulty::Easy) ? 4 : (diff.id == AiDifficulty::Medium ? 8 : 12);
    int max_desired = std::clamp(static_cast<int>(z.tiles.size()) / 2 + 2, 3, base_cap);

    float light_cost = st.effective_metal_cost(kLightDivMetalCost);
    float heavy_cost = st.effective_metal_cost(kHeavyDivMetalCost);
    float wh_cost = st.effective_metal_cost(kWarheadMetalCost);

    for (TileId tid : z.tiles) {
        const auto& t = st.tiles[tid];
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& slot = t.slots[s];
            if (!slot.operational) continue;

            if (slot.type == BuildingType::Barracks &&
                !st.rules.is_mechanic_disabled(MechanicFlag::DisableLightDivisions) &&
                total_divs_in_zone < max_desired && z.metal >= light_cost + 10.0f) {
                TileId best_rt = kInvalidTile;
                float best_pool = -1.0f;
                struct Node { TileId id; int dist; };
                Node q[64]; int qh = 0, qt = 0; TileId vis[64]; int vc = 0;
                q[qt++] = {tid, 0}; vis[vc++] = tid;
                while (qh < qt) {
                    Node cur = q[qh++];
                    const TileState& ct = st.tiles[static_cast<size_t>(cur.id)];
                    if (ct.biome != Biome::Water && ct.owner == nid && ct.zone_id == z.id &&
                        ct.recruit_queue_light == 0 && ct.recruit_queue_heavy == 0 &&
                        check_recruit_on_tile(st, ct.id, nid, false) == RecruitBlockReason::Ok &&
                        ct.recruit_pool > best_pool) {
                        best_pool = ct.recruit_pool;
                        best_rt = ct.id;
                    }
                    if (cur.dist >= kRecruitFieldRadius) continue;
                    for (TileId nb : ct.neighbors) {
                        if (nb < 0 || nb >= static_cast<TileId>(st.tiles.size())) continue;
                        bool seen = false;
                        for (int k = 0; k < vc; ++k) if (vis[k] == nb) { seen = true; break; }
                        if (!seen && vc < 64 && qt < 64) { vis[vc++] = nb; q[qt++] = {nb, cur.dist + 1}; }
                    }
                }
                if (best_rt != kInvalidTile && has_free_recruit_slot_for_tile(st, best_rt, nid, false)) {
                    GameCommand cmd;
                    cmd.type = CommandType::RecruitDivision;
                    cmd.tile = best_rt;
                    cmd.sub_type = 0;
                    if (sim.apply_command(cmd, nid)) { ++action_counter_; ++total_divs_in_zone; }
                }
            } else if (slot.type == BuildingType::MilitaryFactory &&
                       !st.rules.is_mechanic_disabled(MechanicFlag::DisableHeavyDivisions) &&
                       z.metal >= heavy_cost + 20.0f) {
                TileId best_rt = kInvalidTile;
                float best_pool = -1.0f;
                struct Node { TileId id; int dist; };
                Node q[64]; int qh = 0, qt = 0; TileId vis[64]; int vc = 0;
                q[qt++] = {tid, 0}; vis[vc++] = tid;
                while (qh < qt) {
                    Node cur = q[qh++];
                    const TileState& ct = st.tiles[static_cast<size_t>(cur.id)];
                    if (ct.biome != Biome::Water && ct.owner == nid && ct.zone_id == z.id &&
                        ct.recruit_queue_light == 0 && ct.recruit_queue_heavy == 0 &&
                        check_recruit_on_tile(st, ct.id, nid, true) == RecruitBlockReason::Ok &&
                        ct.recruit_pool > best_pool) {
                        best_pool = ct.recruit_pool;
                        best_rt = ct.id;
                    }
                    if (cur.dist >= kRecruitFieldRadius) continue;
                    for (TileId nb : ct.neighbors) {
                        if (nb < 0 || nb >= static_cast<TileId>(st.tiles.size())) continue;
                        bool seen = false;
                        for (int k = 0; k < vc; ++k) if (vis[k] == nb) { seen = true; break; }
                        if (!seen && vc < 64 && qt < 64) { vis[vc++] = nb; q[qt++] = {nb, cur.dist + 1}; }
                    }
                }
                if (best_rt != kInvalidTile && has_free_recruit_slot_for_tile(st, best_rt, nid, true)) {
                    GameCommand cmd;
                    cmd.type = CommandType::RecruitDivision;
                    cmd.tile = best_rt;
                    cmd.sub_type = 1;
                    if (sim.apply_command(cmd, nid)) ++action_counter_;
                }
            } else if (slot.type == BuildingType::Airport && st.count_air_at_slot(tid, s) < kHangarCapacity) {
                int cargo = 0, fighters = 0, trans = 0;
                for (const auto& a : st.air_units) {
                    if (a.home_tile == tid && a.home_slot == s && a.state != AirState::Destroyed) {
                        if (a.type == AirUnitType::CargoPlane) ++cargo;
                        else if (a.type == AirUnitType::FighterBomber) ++fighters;
                        else ++trans;
                    }
                }
                AirUnitType pick = AirUnitType::FighterBomber;
                bool ob_air = false;
                for (const auto& ob : st.diplomacy.obligations) {
                    if (ob.from == nid && find_resource_transfer_channel(st, nid, ob.to) == TransferChannel::None) {
                        ob_air = true; break;
                    }
                }
                if ((z.is_isolated || ob_air) && cargo < (ob_air ? 1 : 2) && !st.rules.is_air_type_disabled(AirUnitType::CargoPlane)) pick = AirUnitType::CargoPlane;
                else if (((needs_transport && trans == 0) || (fighters >= 2 && trans == 0 && diff.id != AiDifficulty::Easy)) &&
                         !st.rules.is_air_type_disabled(AirUnitType::TransportPlane)) {
                    pick = AirUnitType::TransportPlane;
                }
                if (!st.rules.is_air_type_disabled(pick)) {
                    float acost = st.effective_metal_cost(kAirMetalCost[static_cast<int>(pick)]);
                    if (z.metal >= acost + 10.0f) {
                        GameCommand cmd;
                        cmd.type = CommandType::BuildAirUnit;
                        cmd.tile = tid;
                        cmd.slot = s;
                        cmd.sub_type = static_cast<uint8_t>(pick);
                        if (sim.apply_command(cmd, nid)) ++action_counter_;
                    }
                }
            } else if (slot.type == BuildingType::Seaport && st.count_naval_at_slot(tid, s) < kDockCapacity) {
                int cargo = 0, warships = 0, trans = 0;
                for (const auto& sh : st.naval_units) {
                    if (sh.home_tile == tid && sh.home_slot == s && sh.hp > 0.0f) {
                        if (sh.type == NavalUnitType::CargoShip) ++cargo;
                        else if (sh.type == NavalUnitType::Warship) ++warships;
                        else ++trans;
                    }
                }
                NavalUnitType pick = NavalUnitType::Warship;
                bool ob_sea = false;
                for (const auto& ob : st.diplomacy.obligations) {
                    if (ob.from == nid && find_resource_transfer_channel(st, nid, ob.to) == TransferChannel::None) {
                        ob_sea = true; break;
                    }
                }
                if ((z.is_isolated || ob_sea) && cargo < (ob_sea ? 1 : 2) && !st.rules.is_naval_type_disabled(NavalUnitType::CargoShip)) pick = NavalUnitType::CargoShip;
                else if (((needs_transport && trans == 0) || (warships >= 1 && trans == 0)) &&
                         !st.rules.is_naval_type_disabled(NavalUnitType::TransportShip)) pick = NavalUnitType::TransportShip;
                if (!st.rules.is_naval_type_disabled(pick)) {
                    float ncost = st.effective_metal_cost(kNavalMetalCost[static_cast<int>(pick)]);
                    if (z.metal >= ncost + 10.0f) {
                        GameCommand cmd;
                        cmd.type = CommandType::BuildNavalUnit;
                        cmd.tile = tid;
                        cmd.slot = s;
                        cmd.sub_type = static_cast<uint8_t>(pick);
                        if (sim.apply_command(cmd, nid)) ++action_counter_;
                    }
                }
            } else if (st.rules.nuke_launch_allowed() && slot.type == BuildingType::MissileSilo && slot.warhead_count == 0 &&
                       slot.queue_count == 0 && z.metal >= wh_cost + 30.0f &&
                       z.energy_prod_rate - z.energy_upkeep_rate >= kWarheadAssemblyEnergyRate + 2.0f) {
                GameCommand cmd;
                cmd.type = CommandType::BuildWarhead;
                cmd.tile = tid;
                cmd.slot = s;
                if (sim.apply_command(cmd, nid)) ++action_counter_;
            }
        }
    }
}

void AiController::evaluate_armies(Simulation& sim, NationId nid, const DifficultyDef& diff) {
    const auto& st = sim.state();

    // 1. Split oversized divisions to avoid anti-doomstack penalties
    float split_thresh = (st.rules.doomstack_penalty_mult < 0.05f)
                       ? 1e6f
                       : ((diff.id == AiDifficulty::Easy) ? (kSoftStackCap * 1.25f) : (kSoftStackCap * 0.92f));
    std::vector<DivisionId> to_split;
    for (const auto& d : st.divisions) {
        if (d.owner == nid && !d.embarked && d.effective_size() > split_thresh) {
            to_split.push_back(d.id);
        }
    }
    for (DivisionId did : to_split) {
        if (const auto* d = st.find_division(did)) {
            GameCommand cmd;
            cmd.type = CommandType::SplitDivision;
            cmd.div_ids = {did};
            cmd.split_light = std::floor(d->light_count * 0.5f);
            cmd.split_heavy = std::floor(d->heavy_count * 0.5f);
            if (sim.apply_command(cmd, nid)) ++action_counter_;
        }
    }

    // 2. Collect idle divisions and candidate border targets (neutral + active WAR enemies ONLY)
    std::vector<const Division*> idle_divs;
    for (const auto& d : st.divisions) {
        if (d.owner == nid && !d.embarked && !d.in_combat && !d.waiting_capture &&
            d.path.empty() && d.waypoints.empty() && !is_div_reserved(d.id)) {
            // Do not pull divisions off a neutral or war-enemy tile before primary capture finishes!
            NationId cur_ow = (d.tile >= 0) ? st.tiles[d.tile].owner : nid;
            bool capturing_here = (cur_ow != nid) && (cur_ow == kNeutralNation || st.diplomacy.are_at_war(nid, cur_ow));
            if (capturing_here) continue;
            idle_divs.push_back(&d);
        }
    }
    if (idle_divs.empty()) return;

    std::unordered_set<TileId> claimed_targets;
    for (const auto& d : st.divisions) {
        if (d.owner == nid && !d.path.empty()) claimed_targets.insert(d.path.back());
    }

    std::vector<TileId> neutral_targets;
    std::vector<TileId> enemy_targets;
    std::unordered_set<TileId> seen;

    for (const auto& t : st.tiles) {
        if (t.owner != nid) continue;
        for (TileId nb : t.neighbors) {
            if (nb < 0 || st.tiles[nb].biome == Biome::Water || st.tiles[nb].owner == nid) continue;
            if (!seen.insert(nb).second) continue;
            if (claimed_targets.count(nb)) continue;
            NationId n_owner = st.tiles[nb].owner;
            if (n_owner == kNeutralNation) {
                neutral_targets.push_back(nb);
            } else if (st.diplomacy.are_at_war(nid, n_owner)) {
                enemy_targets.push_back(nb);
            }
        }
    }

    for (const Division* d : idle_divs) {
        TileId best_target = kInvalidTile;
        float best_score = -1e9f;

        auto consider = [&](const std::vector<TileId>& list, float base_bonus) {
            for (TileId tgt : list) {
                if (claimed_targets.count(tgt)) continue;
                float dist = geodesic_dist(st.tiles[d->tile].center, st.tiles[tgt].center);
                if (dist > 0.85f) continue;

                float enemy_eff = 0.0f;
                for (const auto& ed : st.divisions) {
                    if (!ed.embarked && ed.tile == tgt && st.diplomacy.are_at_war(nid, ed.owner)) {
                        enemy_eff += ed.effective_size();
                    }
                }
                if (enemy_eff > d->effective_size() * 1.45f) continue;

                float score = base_bonus - dist * 5.0f - enemy_eff * 0.08f;
                if (st.tiles[tgt].biome == Biome::Highlands) score += 1.2f;
                if (score > best_score) {
                    best_score = score;
                    best_target = tgt;
                }
            }
        };

        consider(neutral_targets, 10.0f);
        consider(enemy_targets, 8.5f);

        if (best_target != kInvalidTile) {
            GameCommand cmd;
            cmd.type = CommandType::MoveDivisions;
            cmd.div_ids = {d->id};
            cmd.target_tile = best_target;
            if (sim.apply_command(cmd, nid)) {
                claimed_targets.insert(best_target);
                ++action_counter_;
            }
        }
    }
}

void AiController::evaluate_transports(Simulation& sim, NationId nid, const DifficultyDef& diff) {
    auto& st = sim.state();

    auto count_route_aa_exposure = [&](const std::vector<TileId>& route) -> int {
        int hits = 0;
        for (TileId over : route) {
            bool exposed = false;
            for (const auto& t : st.tiles) {
                if (t.owner == kNeutralNation || t.owner == nid) continue;
                if (!st.diplomacy.are_at_war(nid, t.owner)) continue;
                if (!t.has_operational(BuildingType::AntiAir)) continue;
                if (hex_graph_distance(st, t.id, over, kAARadius) <= kAARadius) {
                    exposed = true;
                    break;
                }
            }
            if (exposed) ++hits;
        }
        return hits;
    };

    // 1. Advance existing pending sea amphibious ops for this nation
    for (size_t i = 0; i < pending_sea_drops_.size();) {
        auto& op = pending_sea_drops_[i];
        if (op.nation_id != nid) { ++i; continue; }
        const NavalUnit* sh = st.find_naval(op.ship_id);
        const Division* dv = st.find_division(op.div_id);
        if (!sh || sh->hp <= 0.0f || sh->embarked_div_id != 0 || !dv || dv->embarked || dv->total_count() < 0.5f) {
            pending_sea_drops_.erase(pending_sea_drops_.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        if (sh->current_tile >= 0 && dv->tile >= 0 &&
            find_edge_index(st.tiles[sh->current_tile], dv->tile) >= 0) {
            GameCommand cmd;
            cmd.type = CommandType::OrderNavalTransport;
            cmd.naval_id = sh->id;
            cmd.div_ids = {dv->id};
            cmd.target_tile = op.drop_coast;
            if (sim.apply_command(cmd, nid)) {
                ++action_counter_;
                // Optional Warship escort on Medium/Hard/Insane
                if (diff.id != AiDifficulty::Easy) {
                    for (const auto& esc : st.naval_units) {
                        if (esc.owner == nid && esc.type == NavalUnitType::Warship &&
                            esc.hp > 0.0f && esc.path.empty()) {
                            GameCommand ec;
                            ec.type = CommandType::OrderNavalMove;
                            ec.naval_id = esc.id;
                            ec.target_tile = op.drop_coast;
                            if (sim.apply_command(ec, nid)) { ++action_counter_; break; }
                        }
                    }
                }
            }
            pending_sea_drops_.erase(pending_sea_drops_.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        if (dv->path.empty() && !dv->in_combat) {
            GameCommand mv;
            mv.type = CommandType::MoveDivisions;
            mv.div_ids = {dv->id};
            mv.target_tile = op.pickup_coast;
            if (sim.apply_command(mv, nid)) ++action_counter_;
        }
        ++i;
    }

    // 2. Advance existing pending airlift / airborne ops for this nation
    for (size_t i = 0; i < pending_air_drops_.size();) {
        auto& op = pending_air_drops_[i];
        if (op.nation_id != nid) { ++i; continue; }
        const AirUnit* au = st.find_air(op.plane_id);
        const Division* dv = st.find_division(op.div_id);
        if (!au || au->state != AirState::Idle || au->embarked_div_id != 0 ||
            !dv || dv->embarked || dv->total_count() < 0.5f) {
            pending_air_drops_.erase(pending_air_drops_.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        if (dv->tile == op.airport_tile) {
            GameCommand cmd;
            cmd.type = CommandType::OrderAirTransport;
            cmd.air_id = au->id;
            cmd.div_ids = {dv->id};
            cmd.target_tile = op.drop_tile;
            if (sim.apply_command(cmd, nid)) ++action_counter_;
            pending_air_drops_.erase(pending_air_drops_.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        if (dv->path.empty() && !dv->in_combat) {
            GameCommand mv;
            mv.type = CommandType::MoveDivisions;
            mv.div_ids = {dv->id};
            mv.target_tile = op.airport_tile;
            if (sim.apply_command(mv, nid)) ++action_counter_;
        }
        ++i;
    }

    AiPersonality pers = AiPersonality::Balanced;
    if (const auto* me = st.find_nation(nid)) pers = me->ai_personality;
    float tw = clamp_val(diff.transport_willingness +
                         (pers == AiPersonality::Aggressive ? 0.20f :
                          (pers == AiPersonality::Defensive ? -0.20f : 0.0f)),
                         0.05f, 1.0f);
    if (st.rng.next_float() > tw) return;

    // 3. Initiate new Sea Amphibious Operation for idle empty TransportShips
    for (const auto& sh : st.naval_units) {
        if (sh.owner != nid || sh.type != NavalUnitType::TransportShip || sh.hp <= 0.0f ||
            sh.embarked_div_id != 0 || !sh.path.empty()) {
            continue;
        }
        if (sh.current_tile < 0 || st.tiles[sh.current_tile].biome != Biome::Water) continue;
        bool already_pending = false;
        for (const auto& op : pending_sea_drops_) if (op.ship_id == sh.id) already_pending = true;
        if (already_pending) continue;

        // Find a friendly coastal pickup tile adjacent to the ship's Water tile
        TileId pickup = kInvalidTile;
        for (TileId nb : st.tiles[sh.current_tile].neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner == nid) {
                pickup = nb;
                break;
            }
        }
        if (pickup == kInvalidTile) {
            // Sail empty transport back beside a friendly coastal tile in a zone with spare army
            if (sh.home_tile >= 0 && st.tiles[sh.home_tile].owner == nid && st.tiles[sh.home_tile].is_coastal) {
                GameCommand ret;
                ret.type = CommandType::OrderNavalMove;
                ret.naval_id = sh.id;
                ret.target_tile = sh.home_tile;
                if (sim.apply_command(ret, nid)) ++action_counter_;
            }
            continue;
        }

        ZoneId pickup_zone = st.tiles[pickup].zone_id;
        std::vector<const Division*> zone_divs;
        for (const auto& d : st.divisions) {
            if (d.owner == nid && !d.embarked && !d.in_combat && !is_div_reserved(d.id) &&
                d.tile >= 0 && st.tiles[d.tile].zone_id == pickup_zone && d.total_count() >= 4.0f) {
                zone_divs.push_back(&d);
            }
        }
        if (zone_divs.empty()) continue;

        // Prefer a division already standing on pickup coast; keep >= 1 garrison if actively bordering enemy
        bool zone_at_front = false;
        for (const auto& t : st.tiles) {
            if (t.zone_id != pickup_zone) continue;
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && st.tiles[nb].owner != kNeutralNation && st.diplomacy.are_at_war(nid, st.tiles[nb].owner)) {
                    zone_at_front = true; break;
                }
            }
            if (zone_at_front) break;
        }
        if (zone_at_front && zone_divs.size() < 2) continue;

        const Division* chosen_div = zone_divs.front();
        for (const Division* d : zone_divs) {
            if (d->tile == pickup) { chosen_div = d; break; }
            if (find_edge_index(st.tiles[sh.current_tile], d->tile) >= 0) { chosen_div = d; break; }
        }

        // Choose best overseas coastal target NOT reachable by land from pickup
        TileId best_drop = kInvalidTile;
        float best_score = -1e9f;
        for (const auto& t : st.tiles) {
            if (t.biome == Biome::Water || !t.is_coastal || t.id == pickup) continue;
            if (!st.diplomacy.can_enter_territory(nid, t.owner)) continue;
            bool is_war_enemy = (t.owner != kNeutralNation && st.diplomacy.are_at_war(nid, t.owner));
            bool is_neutral = (t.owner == kNeutralNation);
            bool is_other_enclave = (t.owner == nid && t.zone_id != pickup_zone);
            if (!is_war_enemy && !is_neutral && !is_other_enclave) continue;
            if (!find_land_path(st, pickup, t.id, nid).empty()) continue; // strictly overseas!

            bool already_adj = false;
            auto path = find_naval_path_to_coast(st, sh.current_tile, t.id, already_adj);
            if (!already_adj && path.empty()) continue;

            float score = is_war_enemy ? 30.0f : (is_other_enclave ? 22.0f : 15.0f);
            score -= static_cast<float>(path.size()) * 0.6f;
            if (t.biome == Biome::Highlands) score += 2.0f;
            if (score > best_score) {
                best_score = score;
                best_drop = t.id;
            }
        }
        if (best_drop == kInvalidTile) continue;

        if (find_edge_index(st.tiles[sh.current_tile], chosen_div->tile) >= 0) {
            GameCommand cmd;
            cmd.type = CommandType::OrderNavalTransport;
            cmd.naval_id = sh.id;
            cmd.div_ids = {chosen_div->id};
            cmd.target_tile = best_drop;
            if (sim.apply_command(cmd, nid)) {
                ++action_counter_;
                if (diff.id != AiDifficulty::Easy) {
                    for (const auto& esc : st.naval_units) {
                        if (esc.owner == nid && esc.type == NavalUnitType::Warship &&
                            esc.hp > 0.0f && esc.path.empty()) {
                            GameCommand ec;
                            ec.type = CommandType::OrderNavalMove;
                            ec.naval_id = esc.id;
                            ec.target_tile = best_drop;
                            if (sim.apply_command(ec, nid)) { ++action_counter_; break; }
                        }
                    }
                }
            }
        } else {
            PendingSeaDrop op{nid, sh.id, chosen_div->id, pickup, best_drop, 90.0f};
            pending_sea_drops_.push_back(op);
            GameCommand mv;
            mv.type = CommandType::MoveDivisions;
            mv.div_ids = {chosen_div->id};
            mv.target_tile = pickup;
            if (sim.apply_command(mv, nid)) ++action_counter_;
        }
        break; // at most 1 sea op initiated per transport tick
    }

    // 4. Initiate new Airborne / Airlift Operation for idle empty TransportPlanes
    for (const auto& a : st.air_units) {
        if (a.owner != nid || a.type != AirUnitType::TransportPlane ||
            a.state != AirState::Idle || a.embarked_div_id != 0 || a.cooldown > 0.0f) {
            continue;
        }
        if (a.home_tile < 0 || st.tiles[a.home_tile].owner != nid) continue;
        bool already_pending = false;
        for (const auto& op : pending_air_drops_) if (op.plane_id == a.id) already_pending = true;
        if (already_pending) continue;

        const auto* z = st.find_zone(st.tiles[a.home_tile].zone_id);
        if (!z || z->energy < kAirSortieEnergy + 20.0f) continue;

        // Pick a spare division in the airport's zone (preferring light/strike division)
        const Division* chosen_div = nullptr;
        for (const auto& d : st.divisions) {
            if (d.owner != nid || d.embarked || d.in_combat || is_div_reserved(d.id) ||
                d.tile < 0 || st.tiles[d.tile].zone_id != z->id || d.total_count() < 4.0f) continue;
            if (!chosen_div || d.tile == a.home_tile ||
                (d.light_count >= d.heavy_count && chosen_div->tile != a.home_tile)) {
                chosen_div = &d;
            }
        }
        if (!chosen_div) continue;

        TileId best_drop = kInvalidTile;
        float best_score = -1e9f;
        for (const auto& t : st.tiles) {
            if (t.biome == Biome::Water || t.id == a.home_tile) continue;
            if (!st.diplomacy.can_enter_territory(nid, t.owner)) continue;
            bool is_war_enemy = (t.owner != kNeutralNation && st.diplomacy.are_at_war(nid, t.owner));
            bool is_enclave_ap = (t.owner == nid && t.zone_id != z->id);
            bool is_neutral_far = (t.owner == kNeutralNation && find_land_path(st, a.home_tile, t.id, nid).empty());
            if (!is_war_enemy && !is_enclave_ap && !is_neutral_far) continue;

            float dist = geodesic_dist(st.tiles[a.home_tile].center, t.center);
            if (dist > 1.75f) continue;

            auto route = find_air_route(st, a.home_tile, t.id);
            int aa_exp = count_route_aa_exposure(route);
            if (aa_exp >= 2 && diff.id != AiDifficulty::Easy) continue; // avoid dense enemy AA

            float score = is_enclave_ap ? (t.has_operational(BuildingType::Airport) ? 34.0f : 26.0f)
                        : (is_war_enemy ? 28.0f : 16.0f);
            score -= dist * 6.0f + static_cast<float>(aa_exp) * 14.0f;
            if (score > best_score) {
                best_score = score;
                best_drop = t.id;
            }
        }
        if (best_drop == kInvalidTile) continue;

        if (chosen_div->tile == a.home_tile) {
            GameCommand cmd;
            cmd.type = CommandType::OrderAirTransport;
            cmd.air_id = a.id;
            cmd.div_ids = {chosen_div->id};
            cmd.target_tile = best_drop;
            if (sim.apply_command(cmd, nid)) ++action_counter_;
        } else {
            PendingAirDrop op{nid, a.id, chosen_div->id, a.home_tile, best_drop, 60.0f};
            pending_air_drops_.push_back(op);
            GameCommand mv;
            mv.type = CommandType::MoveDivisions;
            mv.div_ids = {chosen_div->id};
            mv.target_tile = a.home_tile;
            if (sim.apply_command(mv, nid)) ++action_counter_;
        }
        break;
    }
}

void AiController::evaluate_air_naval_nukes(Simulation& sim, NationId nid, const DifficultyDef& diff) {
    const auto& st = sim.state();

    // Launch fighter-bombers ONLY against active WAR enemies
    for (const auto& a : st.air_units) {
        if (a.owner != nid || a.type != AirUnitType::FighterBomber || a.state != AirState::Idle || a.cooldown > 0.0f) {
            continue;
        }
        const auto* z = st.find_zone(st.tiles[a.home_tile].zone_id);
        if (!z || z->energy < kAirSortieEnergy + 20.0f) continue;

        TileId best_t = kInvalidTile;
        float best_val = 0.0f;
        for (const auto& d : st.divisions) {
            if (d.embarked || !st.diplomacy.are_at_war(nid, d.owner)) continue;
            float dist = geodesic_dist(st.tiles[a.home_tile].center, st.tiles[d.tile].center);
            if (dist > 1.2f) continue;
            float val = d.effective_size() - dist * 8.0f;
            if (val > best_val) {
                best_val = val;
                best_t = d.tile;
            }
        }
        if (best_t != kInvalidTile) {
            GameCommand cmd;
            cmd.type = CommandType::OrderAirStrike;
            cmd.air_id = a.id;
            cmd.target_tile = best_t;
            if (sim.apply_command(cmd, nid)) ++action_counter_;
        }
    }

    // Launch nuclear missiles ONLY if launch is enabled in scenario rules & against WAR enemies
    if (!st.rules.nuke_launch_allowed() || diff.nuke_willingness < 0.25f) return;
    for (const auto& t : st.tiles) {
        if (t.owner != nid) continue;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& slot = t.slots[s];
            if (slot.type != BuildingType::MissileSilo || !slot.operational ||
                slot.warhead_count <= 0 || slot.nuke_cooldown > 0.0f) continue;
            const auto* z = st.find_zone(t.zone_id);
            if (!z || z->energy < kNukeLaunchEnergy + 20.0f) continue;

            TileId best_t = kInvalidTile;
            int best_score = 0;
            for (const auto& et : st.tiles) {
                if (et.owner == kNeutralNation || !st.diplomacy.are_at_war(nid, et.owner)) continue;
                if (!can_launch_nuke_at(st, nid, et.id)) continue;
                int score = 0;
                for (const auto& es : et.slots) {
                    if (es.type != BuildingType::None) score += 10;
                }
                for (const auto& ed : st.divisions) {
                    if (!ed.embarked && ed.tile == et.id && st.diplomacy.are_at_war(nid, ed.owner)) {
                        score += static_cast<int>(ed.effective_size());
                    }
                }
                if (score > best_score) {
                    best_score = score;
                    best_t = et.id;
                }
            }
            if (best_t != kInvalidTile && best_score >= 30) {
                GameCommand cmd;
                cmd.type = CommandType::LaunchNuke;
                cmd.tile = t.id;
                cmd.slot = s;
                cmd.target_tile = best_t;
                if (sim.apply_command(cmd, nid)) ++action_counter_;
            }
        }
    }
}

void AiController::evaluate_diplomacy(Simulation& sim, NationId nid, const DifficultyDef& diff) {
    auto& st = sim.state();
    const Nation* me = st.find_nation(nid);
    if (!me || !me->alive) return;

    float my_pow = nation_strength(st, nid);
    int alive_cnt = 0;
    int total_tiles = 0;
    NationId leader_id = 0;
    int leader_tiles = 0;
    int neutral_border_tiles = 0;
    std::unordered_set<NationId> border_neighbors;

    for (const auto& n : st.nations) {
        if (!n.alive) continue;
        ++alive_cnt;
        total_tiles += n.tile_count;
        if (n.tile_count > leader_tiles) {
            leader_tiles = n.tile_count;
            leader_id = n.id;
        }
    }
    float avg_tiles = alive_cnt > 0 ? static_cast<float>(total_tiles) / alive_cnt : 1.0f;

    for (const auto& t : st.tiles) {
        if (t.owner != nid) continue;
        for (TileId nb : t.neighbors) {
            if (nb < 0 || st.tiles[nb].biome == Biome::Water) continue;
            NationId o = st.tiles[nb].owner;
            if (o == kNeutralNation) ++neutral_border_tiles;
            else if (o != nid) border_neighbors.insert(o);
        }
    }

    // 1. Seek peace if badly losing an active war
    for (const auto& other : st.nations) {
        if (!other.alive || other.id == nid) continue;
        if (st.diplomacy.are_at_war(nid, other.id)) {
            float opow = nation_strength(st, other.id);
            if (me->tile_count <= 4 || my_pow < opow * 0.45f) {
                GameCommand cmd;
                cmd.type = CommandType::SendProposal;
                cmd.target_nation = other.id;
                cmd.sub_type = static_cast<uint8_t>(ProposalType::PeaceTreaty);
                cmd.metal_amount = (me->total_metal > 60.0f) ? 35.0f : 0.0f;
                if (sim.apply_command(cmd, nid)) { ++action_counter_; return; }
            }
        }
    }

    // 1b. Toggle allied division resource support conservatively based on energy surplus/deficit
    float min_eff = 1.0f;
    for (const auto& z : st.zones) {
        if (z.nation_id == nid && z.energy_efficiency < min_eff) min_eff = z.energy_efficiency;
    }
    bool energy_surplus = (me->total_energy_prod >= me->total_energy_upkeep * 1.05f && min_eff >= 0.99f);
    for (const auto& other : st.nations) {
        if (!other.alive || other.id == nid) continue;
        if (st.diplomacy.status(nid, other.id) != DiploStatus::Ally) continue;
        bool cur_sup = st.diplomacy.supplies_ally(nid, other.id);
        float rel = st.diplomacy.relation(nid, other.id);
        if (!cur_sup && energy_surplus && rel >= 25.0f) {
            GameCommand cmd;
            cmd.type = CommandType::SetAllySupply;
            cmd.target_nation = other.id;
            cmd.accept = true;
            if (sim.apply_command(cmd, nid)) ++action_counter_;
        } else if (cur_sup && min_eff < 0.85f) {
            GameCommand cmd;
            cmd.type = CommandType::SetAllySupply;
            cmd.target_nation = other.id;
            cmd.accept = false;
            if (sim.apply_command(cmd, nid)) ++action_counter_;
        }
    }

    // 2. Propose alliance against runaway leader (especially on Medium/Hard/Insane)
    if (leader_id != 0 && leader_id != nid && leader_tiles > avg_tiles * 1.65f &&
        diff.id != AiDifficulty::Easy && st.sim_time > 30.0f) {
        for (const auto& other : st.nations) {
            if (!other.alive || other.id == nid || other.id == leader_id) continue;
            if (st.diplomacy.status(nid, other.id) == DiploStatus::Neutral &&
                st.diplomacy.relation(nid, other.id) >= -10.0f) {
                GameCommand cmd;
                cmd.type = CommandType::SendProposal;
                cmd.target_nation = other.id;
                cmd.sub_type = static_cast<uint8_t>(ProposalType::Alliance);
                if (sim.apply_command(cmd, nid)) { ++action_counter_; return; }
            }
        }
    }

    // 3. When neutral expansion slows down, consider diplomatic pacts, ultimatums, or wars
    float eff_agg = diff.aggression;
    if (me->ai_personality == AiPersonality::Aggressive) eff_agg += 0.25f;
    else if (me->ai_personality == AiPersonality::Defensive) eff_agg -= 0.25f;
    else if (me->ai_personality == AiPersonality::Economist) eff_agg -= 0.15f;
    eff_agg = clamp_val(eff_agg, 0.05f, 1.0f);

    if (neutral_border_tiles <= 2 && !border_neighbors.empty() && st.sim_time > 25.0f) {
        for (NationId nb_id : border_neighbors) {
            const Nation* other = st.find_nation(nb_id);
            if (!other || !other->alive) continue;
            if (st.diplomacy.status(nid, nb_id) != DiploStatus::Neutral) continue;
            float rel = st.diplomacy.relation(nid, nb_id);
            float opow = nation_strength(st, nb_id);
            float nap_thresh = (me->ai_personality == AiPersonality::Defensive) ? 0.0f : 18.0f;

            if (rel >= nap_thresh && st.diplomacy.can_propose_nap(nid, nb_id) &&
                st.diplomacy.proposal_cooldown_remaining(nid, nb_id) <= 0.1f) {
                GameCommand cmd;
                cmd.type = CommandType::SendProposal;
                cmd.target_nation = nb_id;
                cmd.sub_type = static_cast<uint8_t>(ProposalType::NonAggressionPact);
                cmd.duration = clamp_val(st.rules.nap_duration_sec, 60.0f, 900.0f);
                if (sim.apply_command(cmd, nid)) { ++action_counter_; return; }
            } else if (st.diplomacy.can_declare_war(nid, nb_id) &&
                       my_pow > opow * (1.25f - 0.3f * eff_agg) &&
                       rel < 15.0f) {
                if (diff.id != AiDifficulty::Easy && st.rng.next_float() < 0.35f) {
                    GameCommand ult;
                    ult.type = CommandType::SendProposal;
                    ult.target_nation = nb_id;
                    ult.sub_type = static_cast<uint8_t>(ProposalType::UltimatumTribute);
                    ult.metal_amount = 45.0f;
                    if (sim.apply_command(ult, nid)) { ++action_counter_; return; }
                } else {
                    GameCommand war;
                    war.type = CommandType::DeclareWar;
                    war.target_nation = nb_id;
                    if (sim.apply_command(war, nid)) { ++action_counter_; return; }
                }
            }
        }
    }
}

} // namespace ch
