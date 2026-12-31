#include "simulation/combat.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace ch {

float stack_attack_efficiency_mult(float total_hex_size, float pen_mult) {
    float pm = clamp_val(pen_mult, 0.0f, 2.5f);
    if (total_hex_size <= kSoftStackCap || pm <= 0.001f) return 1.0f;
    float over = (total_hex_size - kSoftStackCap) / kSoftStackCap;
    float max_drop = clamp_val(0.68f * pm, 0.0f, 0.80f);
    float s = over / (over + 1.4f);
    return clamp_val(1.0f - max_drop * s, 0.20f, 1.0f);
}

float stack_attack_efficiency(float total_hex_size, float pen_mult) {
    if (total_hex_size <= 0.0f) return 0.0f;
    return total_hex_size * stack_attack_efficiency_mult(total_hex_size, pen_mult);
}

float stack_defense_vulnerability(float total_hex_size, float pen_mult) {
    float pm = clamp_val(pen_mult, 0.0f, 2.5f);
    if (total_hex_size <= kSoftStackCap || pm <= 0.001f) return 1.0f;
    float over = (total_hex_size - kSoftStackCap) / kSoftStackCap;
    float max_add = clamp_val(1.00f * pm, 0.0f, 1.60f);
    float s = over / (over + 1.5f);
    return 1.0f + max_add * s;
}

float stack_move_energy_mult(float /*div_size*/, float /*pen_mult*/) {
    return 1.0f;
}

float stack_move_speed_mult(float total_hex_size, float pen_mult) {
    float pm = clamp_val(pen_mult, 0.0f, 2.5f);
    if (total_hex_size <= kSoftStackCap || pm <= 0.001f) return 1.0f;
    float over = (total_hex_size - kSoftStackCap) / kSoftStackCap;
    float max_slow = clamp_val(0.50f * pm, 0.0f, 0.60f);
    float s = over / (over + 1.6f);
    return clamp_val(1.0f - max_slow * s, 0.40f, 1.0f);
}

float stack_capture_speed_mult(float total_hex_size, float pen_mult) {
    float pm = clamp_val(pen_mult, 0.0f, 2.5f);
    if (total_hex_size <= kSoftStackCap || pm <= 0.001f) return 1.0f;
    float over = (total_hex_size - kSoftStackCap) / kSoftStackCap;
    float max_slow = clamp_val(0.55f * pm, 0.0f, 0.65f);
    float s = over / (over + 1.8f);
    return clamp_val(1.0f - max_slow * s, 0.35f, 1.0f);
}

float stack_upkeep_energy_mult(float /*total_hex_size*/, float /*pen_mult*/) {
    return 1.0f;
}

int count_recruit_buildings_in_range(const GameState& state, TileId tile, NationId owner, bool heavy) {
    if (owner == kNeutralNation || tile < 0 || tile >= static_cast<TileId>(state.tiles.size())) return 0;
    const TileState& origin = state.tiles[static_cast<size_t>(tile)];
    if (origin.biome == Biome::Water || origin.owner != owner) return 0;

    const BuildingType want = heavy ? BuildingType::MilitaryFactory : BuildingType::Barracks;
    const ZoneId want_zone = origin.zone_id;
    int total_count = 0;

    struct Node { TileId id; int dist; };
    Node queue[64];
    int head = 0, tail = 0;
    TileId visited[64];
    int vis_count = 0;

    queue[tail++] = {tile, 0};
    visited[vis_count++] = tile;

    while (head < tail) {
        Node cur = queue[head++];
        const TileState& ct = state.tiles[static_cast<size_t>(cur.id)];
        if (ct.biome != Biome::Water && ct.owner == owner && ct.zone_id == want_zone) {
            total_count += ct.count_operational(want);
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
    return total_count;
}

float recruit_speed_mult(int covering_buildings) {
    if (covering_buildings <= 0) return 0.0f;
    if (covering_buildings == 1) return 1.0f;
    float extra = static_cast<float>(covering_buildings - 1);
    return 1.0f + 0.35f * (extra / (extra + 2.0f));
}

RecruitBlockReason check_recruit_on_tile(const GameState& state, TileId tile, NationId owner, bool heavy,
                                         int* out_buildings) {
    if (out_buildings) *out_buildings = 0;
    if (owner == kNeutralNation || tile < 0 || tile >= static_cast<TileId>(state.tiles.size())) {
        return RecruitBlockReason::InvalidTile;
    }
    const TileState& ts = state.tiles[static_cast<size_t>(tile)];
    if (ts.biome == Biome::Water || ts.owner != owner) return RecruitBlockReason::InvalidTile;
    if (ts.stabilization_timer > 0.01f) return RecruitBlockReason::Stabilizing;
    if (heavy && state.rules.is_mechanic_disabled(MechanicFlag::DisableHeavyDivisions)) {
        return RecruitBlockReason::Disabled;
    }
    if (!heavy && state.rules.is_mechanic_disabled(MechanicFlag::DisableLightDivisions)) {
        return RecruitBlockReason::Disabled;
    }
    int bcnt = count_recruit_buildings_in_range(state, tile, owner, heavy);
    if (out_buildings) *out_buildings = bcnt;
    if (bcnt <= 0) return RecruitBlockReason::NoBuildingInRange;
    if (ts.recruit_pool < kTileRecruitBatchDrain - 0.001f) return RecruitBlockReason::LowManpower;
    if (static_cast<int>(ts.recruit_queue_light) + static_cast<int>(ts.recruit_queue_heavy) >= 8) {
        return RecruitBlockReason::QueueFull;
    }
    const SupplyZone* z = state.find_zone(ts.zone_id);
    float cost = state.effective_metal_cost(heavy ? kHeavyDivMetalCost : kLightDivMetalCost);
    if (!z || z->metal < cost) return RecruitBlockReason::LowMetal;
    return RecruitBlockReason::Ok;
}

namespace {

struct RecruitBldgSlot {
    TileId tile = kInvalidTile;
    ZoneId zone_id = 0;
};

void collect_covering_bldg_indices(const GameState& state, TileId tile, NationId owner,
                                   const std::unordered_map<TileId, std::vector<int>>& tile_to_bldgs,
                                   std::vector<int>& out_indices) {
    out_indices.clear();
    if (tile < 0 || tile >= static_cast<TileId>(state.tiles.size())) return;
    const TileState& origin = state.tiles[static_cast<size_t>(tile)];
    if (origin.biome == Biome::Water || origin.owner != owner) return;
    const ZoneId want_zone = origin.zone_id;

    struct Node { TileId id; int dist; };
    Node queue[64];
    int head = 0, tail = 0;
    TileId visited[64];
    int vis_count = 0;
    queue[tail++] = {tile, 0};
    visited[vis_count++] = tile;

    while (head < tail) {
        Node cur = queue[head++];
        const TileState& ct = state.tiles[static_cast<size_t>(cur.id)];
        if (ct.biome != Biome::Water && ct.owner == owner && ct.zone_id == want_zone) {
            auto it = tile_to_bldgs.find(ct.id);
            if (it != tile_to_bldgs.end()) {
                for (int bi : it->second) out_indices.push_back(bi);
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
}

bool kuhn_match(int u, const std::vector<std::vector<int>>& adj,
                std::vector<int>& match_b, std::vector<uint8_t>& seen_b) {
    for (int b : adj[static_cast<size_t>(u)]) {
        if (seen_b[static_cast<size_t>(b)]) continue;
        seen_b[static_cast<size_t>(b)] = 1;
        if (match_b[static_cast<size_t>(b)] < 0 ||
            kuhn_match(match_b[static_cast<size_t>(b)], adj, match_b, seen_b)) {
            match_b[static_cast<size_t>(b)] = u;
            return true;
        }
    }
    return false;
}

void build_owner_type_bldgs(const GameState& state, NationId owner, bool is_heavy,
                            std::vector<RecruitBldgSlot>& out_bldgs,
                            std::unordered_map<TileId, std::vector<int>>& out_tile_map) {
    out_bldgs.clear();
    out_tile_map.clear();
    const BuildingType want = is_heavy ? BuildingType::MilitaryFactory : BuildingType::Barracks;
    for (const auto& t : state.tiles) {
        if (t.biome == Biome::Water || t.owner != owner) continue;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].type == want && t.slots[s].operational) {
                int idx = static_cast<int>(out_bldgs.size());
                out_bldgs.push_back({t.id, t.zone_id});
                out_tile_map[t.id].push_back(idx);
            }
        }
    }
}

} // namespace

void sync_tile_recruit_mirrors(GameState& state) {
    for (auto& t : state.tiles) {
        t.recruit_queue_light = 0;
        t.recruit_queue_heavy = 0;
        t.recruit_active_type = 0;
        t.recruit_timer = 0.0f;
    }
    const TileId nt = static_cast<TileId>(state.tiles.size());
    for (const auto& o : state.recruit_orders) {
        if (o.tile < 0 || o.tile >= nt) continue;
        TileState& t = state.tiles[static_cast<size_t>(o.tile)];
        if (o.is_heavy) {
            if (t.recruit_queue_heavy < 255) ++t.recruit_queue_heavy;
        } else {
            if (t.recruit_queue_light < 255) ++t.recruit_queue_light;
        }
        if (o.active && t.recruit_active_type == 0) {
            t.recruit_active_type = o.is_heavy ? 2 : 1;
            t.recruit_timer = o.progress_timer;
        }
    }
}

void assign_active_recruit_orders(GameState& state) {
    const TileId nt = static_cast<TileId>(state.tiles.size());
    // Prune orders whose spawn hex was lost or lost all covering operational buildings.
    state.recruit_orders.erase(
        std::remove_if(state.recruit_orders.begin(), state.recruit_orders.end(),
                       [&](const RecruitOrder& o) {
                           if (o.owner == kNeutralNation || o.tile < 0 || o.tile >= nt) return true;
                           const TileState& ts = state.tiles[static_cast<size_t>(o.tile)];
                           if (ts.biome == Biome::Water || ts.owner != o.owner) return true;
                           return count_recruit_buildings_in_range(state, o.tile, o.owner, o.is_heavy) <= 0;
                       }),
        state.recruit_orders.end());

    for (auto& o : state.recruit_orders) o.active = false;

    std::unordered_map<uint32_t, std::vector<size_t>> groups;
    for (size_t i = 0; i < state.recruit_orders.size(); ++i) {
        const auto& o = state.recruit_orders[i];
        uint32_t key = (static_cast<uint32_t>(o.owner) << 1) | (o.is_heavy ? 1u : 0u);
        groups[key].push_back(i);
    }

    std::vector<RecruitBldgSlot> bldgs;
    std::unordered_map<TileId, std::vector<int>> tile_map;
    for (auto& [key, idxs] : groups) {
        NationId owner = static_cast<NationId>(key >> 1);
        bool is_heavy = (key & 1u) != 0;
        build_owner_type_bldgs(state, owner, is_heavy, bldgs, tile_map);
        if (bldgs.empty()) continue;

        // Already-started orders keep priority over waiting orders; strict FIFO within each tier.
        std::sort(idxs.begin(), idxs.end(), [&](size_t a, size_t b) {
            const auto& oa = state.recruit_orders[a];
            const auto& ob = state.recruit_orders[b];
            bool a_started = (oa.progress_timer > 1e-4f);
            bool b_started = (ob.progress_timer > 1e-4f);
            if (a_started != b_started) return a_started;
            return oa.id < ob.id;
        });

        std::vector<std::vector<int>> adj(idxs.size());
        for (size_t u = 0; u < idxs.size(); ++u) {
            collect_covering_bldg_indices(state, state.recruit_orders[idxs[u]].tile, owner, tile_map, adj[u]);
        }

        std::vector<int> match_b(bldgs.size(), -1);
        for (size_t u = 0; u < idxs.size(); ++u) {
            std::vector<uint8_t> seen_b(bldgs.size(), 0);
            if (kuhn_match(static_cast<int>(u), adj, match_b, seen_b)) {
                state.recruit_orders[idxs[u]].active = true;
            }
        }
    }

    sync_tile_recruit_mirrors(state);
}

void count_recruit_slots_status(const GameState& state, NationId owner, bool is_heavy,
                                int& out_active, int& out_capacity, int& out_queued) {
    out_active = 0;
    out_capacity = 0;
    out_queued = 0;
    if (owner == kNeutralNation) return;
    const BuildingType want = is_heavy ? BuildingType::MilitaryFactory : BuildingType::Barracks;
    for (const auto& t : state.tiles) {
        if (t.biome != Biome::Water && t.owner == owner) {
            out_capacity += t.count_operational(want);
        }
    }
    for (const auto& o : state.recruit_orders) {
        if (o.owner != owner || o.is_heavy != is_heavy) continue;
        if (o.active) ++out_active;
        else ++out_queued;
    }
}

bool has_free_recruit_slot_for_tile(const GameState& state, TileId tile, NationId owner, bool is_heavy) {
    if (owner == kNeutralNation || tile < 0 || tile >= static_cast<TileId>(state.tiles.size())) return false;
    std::vector<RecruitBldgSlot> bldgs;
    std::unordered_map<TileId, std::vector<int>> tile_map;
    build_owner_type_bldgs(state, owner, is_heavy, bldgs, tile_map);
    if (bldgs.empty()) return false;

    std::vector<TileId> active_tiles;
    for (const auto& o : state.recruit_orders) {
        if (o.owner == owner && o.is_heavy == is_heavy && o.active) {
            active_tiles.push_back(o.tile);
        }
    }
    std::vector<std::vector<int>> adj(active_tiles.size() + 1);
    for (size_t u = 0; u < active_tiles.size(); ++u) {
        collect_covering_bldg_indices(state, active_tiles[u], owner, tile_map, adj[u]);
    }
    collect_covering_bldg_indices(state, tile, owner, tile_map, adj.back());
    if (adj.back().empty()) return false;

    std::vector<int> match_b(bldgs.size(), -1);
    for (size_t u = 0; u < active_tiles.size(); ++u) {
        std::vector<uint8_t> seen_b(bldgs.size(), 0);
        kuhn_match(static_cast<int>(u), adj, match_b, seen_b);
    }
    std::vector<uint8_t> seen_b(bldgs.size(), 0);
    return kuhn_match(static_cast<int>(active_tiles.size()), adj, match_b, seen_b);
}

bool can_launch_nuke_at(const GameState& state, NationId attacker, TileId target_tile,
                        NationId* out_protected_nation) {
    if (out_protected_nation) *out_protected_nation = kNeutralNation;
    if (attacker == kNeutralNation || target_tile < 0 ||
        target_tile >= static_cast<TileId>(state.tiles.size())) {
        return false;
    }

    auto check_water_slots_safe = [&](const TileState& t) -> bool {
        if (t.biome != Biome::Water) return true;
        for (const auto& sl : t.slots) {
            if (sl.type != BuildingType::None && sl.slot_owner != kNeutralNation &&
                sl.slot_owner != attacker && !state.diplomacy.are_at_war(attacker, sl.slot_owner)) {
                if (out_protected_nation) *out_protected_nation = sl.slot_owner;
                return false;
            }
        }
        return true;
    };

    const TileState& center = state.tiles[static_cast<size_t>(target_tile)];
    // Center tile cannot be attacker's own tile or any non-war nation's tile.
    if (center.owner != kNeutralNation && !state.diplomacy.are_at_war(attacker, center.owner)) {
        if (out_protected_nation) *out_protected_nation = center.owner;
        return false;
    }
    if (!check_water_slots_safe(center)) return false;

    // Blast-radius neighbors allow attacker's own frontline hexes but block any non-war third nation / ally.
    for (TileId nb : center.neighbors) {
        if (nb < 0 || nb >= static_cast<TileId>(state.tiles.size())) continue;
        const TileState& nt = state.tiles[static_cast<size_t>(nb)];
        if (nt.owner != kNeutralNation && nt.owner != attacker &&
            !state.diplomacy.are_at_war(attacker, nt.owner)) {
            if (out_protected_nation) *out_protected_nation = nt.owner;
            return false;
        }
        if (!check_water_slots_safe(nt)) return false;
    }
    return true;
}

float tile_stack_size(const GameState& state, TileId tile, NationId owner) {
    float sum = 0.0f;
    for (const auto& d : state.divisions) {
        if (!d.embarked && d.owner == owner && d.tile == tile && d.total_count() > 0.01f) {
            sum += d.effective_size();
        }
    }
    return sum;
}

bool is_tile_encircled(const GameState& state, TileId tile, NationId owner) {
    if (tile < 0 || tile >= static_cast<TileId>(state.tiles.size())) return false;
    for (TileId nb : state.tiles[tile].neighbors) {
        if (nb >= 0 && state.tiles[nb].owner == owner) return false;
    }
    return true;
}

float nuke_center_survival_prob(float total_units) {
    if (total_units <= 0.0f) return 0.0f;
    return clamp_val(1.0f - std::exp(-total_units / 60.0f), 0.0f, 0.99f);
}

float nuke_center_remnant_fraction(float total_units) {
    if (total_units <= 0.0f) return 0.0f;
    return clamp_val(0.08f * (1.0f - std::exp(-total_units / 120.0f)) + 0.015f, 0.015f, 0.12f);
}

float nuke_neighbor_survival_fraction(float total_units) {
    if (total_units <= 0.0f) return 0.0f;
    // Larger groupings keep a slightly larger surviving percentage than tiny stacks
    return clamp_val(0.32f + 0.24f * (1.0f - std::exp(-total_units / 80.0f)), 0.32f, 0.56f);
}

bool check_aa_interception(GameState& state, NationId attacker, TileId over_tile, bool is_nuke, const Vec3& target_pos) {
    if (over_tile < 0 || over_tile >= static_cast<TileId>(state.tiles.size())) return false;
    const float chance = is_nuke ? kAANukeInterceptChance : kAAAirInterceptChance;

    for (auto& t : state.tiles) {
        if (t.owner == kNeutralNation || t.owner == attacker) continue;
        // AA only fires at nations we are actively at WAR with (never allies or neutrals)
        if (!state.diplomacy.are_at_war(t.owner, attacker)) continue;
        bool has_ready_aa = false;
        BuildingSlot* aa_slot = nullptr;
        for (auto& s : t.slots) {
            if (s.type == BuildingType::AntiAir && s.operational && s.aa_cooldown <= 0.0f) {
                has_ready_aa = true;
                aa_slot = &s;
                break;
            }
        }
        if (!has_ready_aa) continue;
        int dist = hex_graph_distance(state, t.id, over_tile, kAARadius);
        if (dist > kAARadius) continue;

        aa_slot->aa_cooldown = kAACooldown;
        state.push_vfx(VfxType::AATracer, t.center, target_pos, Color4::from_hex(0x0EA5E9), 0.45f);

        if (state.rng.next_float() < chance) {
            state.push_vfx(VfxType::InterceptFlash, target_pos, target_pos, Color4::from_hex(0xF59E0B), 0.7f);
            return true;
        }
    }
    return false;
}

void detonate_nuke(GameState& state, NationId attacker, TileId target_tile) {
    if (target_tile < 0 || target_tile >= static_cast<TileId>(state.tiles.size())) return;
    TileState& center = state.tiles[target_tile];

    // Heavy diplomatic reputation penalty across all nations for using nuclear weapons!
    state.diplomacy.on_nuke_used(state, attacker, center.owner);

    // Critical damage + nuke explosion audio cue
    state.push_sound_cue("nuke_explode");
    state.pending_nuke_events.push_back({target_tile, attacker});
    state.push_vfx(VfxType::NukeExplosion, center.center, center.center, Color4::from_hex(0xF97316), 2.4f);
    {
        std::string aname = state.find_nation(attacker) ? state.find_nation(attacker)->name : ("#" + std::to_string(attacker));
        state.push_history(HistoryCategory::War, attacker,
                           aname + " нанесла ядерный удар по гексу #" + std::to_string(target_tile));
    }

    // Central hex: 100% destruction of all buildings + scorch + stabilization lockout
    for (auto& s : center.slots) {
        s = BuildingSlot{};
    }
    center.scorch_timer = kScorchDuration;
    if (center.biome != Biome::Water) {
        center.stabilization_timer = std::max(center.stabilization_timer,
                                              kStabilizationDuration * clamp_val(state.rules.stabilization_cd_mult, 0.0f, 3.0f));
    }

    // Critical damage to divisions on central hex with survivability curve
    float center_units = 0.0f;
    for (const auto& d : state.divisions) {
        if (!d.embarked && d.tile == target_tile && !d.is_empty()) {
            center_units += d.total_count();
        }
    }
    if (center_units > 0.0f) {
        float surv_prob = nuke_center_survival_prob(center_units);
        bool any_survives = (state.rng.next_float() < surv_prob);
        float keep_frac = any_survives ? nuke_center_remnant_fraction(center_units) : 0.0f;
        for (auto& d : state.divisions) {
            if (!d.embarked && d.tile == target_tile) {
                d.light_count *= keep_frac;
                d.heavy_count *= keep_frac;
            }
        }
    }

    // Neighbor hexes (distance 1): probabilistic building destruction + percentage division losses
    for (TileId nb : center.neighbors) {
        if (nb < 0 || nb >= static_cast<TileId>(state.tiles.size())) continue;
        TileState& nt = state.tiles[nb];
        nt.scorch_timer = std::max(nt.scorch_timer, kScorchDuration * 0.45f);

        for (auto& s : nt.slots) {
            if (s.type != BuildingType::None && state.rng.next_float() < 0.45f) {
                s = BuildingSlot{};
            }
        }

        float nb_units = 0.0f;
        for (const auto& d : state.divisions) {
            if (!d.embarked && d.tile == nb && !d.is_empty()) {
                nb_units += d.total_count();
            }
        }
        if (nb_units > 0.0f) {
            float keep = nuke_neighbor_survival_fraction(nb_units);
            for (auto& d : state.divisions) {
                if (!d.embarked && d.tile == nb) {
                    d.light_count *= keep;
                    d.heavy_count *= keep;
                }
            }
        }
    }

    // Clean up destroyed or sub-unit divisions
    state.sanitize_divisions();

    // Nuclear blast damage to naval units (epicenter sinks fleet, neighbor hexes deal -55% max_hp)
    for (auto& sh : state.naval_units) {
        if (sh.hp <= 0.0f) continue;
        bool hit_center = (sh.current_tile == target_tile);
        bool hit_nb = false;
        if (!hit_center) {
            for (TileId nb : center.neighbors) {
                if (sh.current_tile == nb) { hit_nb = true; break; }
            }
        }
        if (hit_center) {
            sh.hp = 0.0f;
        } else if (hit_nb) {
            sh.hp = std::max(0.0f, sh.hp - sh.max_hp * 0.55f);
        }
        if (sh.hp <= 0.0f && sh.embarked_div_id != 0) {
            if (auto* dv = state.find_division(sh.embarked_div_id)) {
                dv->light_count = 0.0f;
                dv->heavy_count = 0.0f;
                dv->embarked = false;
            }
            sh.embarked_div_id = 0;
        }
    }
    state.naval_units.erase(
        std::remove_if(state.naval_units.begin(), state.naval_units.end(),
                       [](const NavalUnit& s) { return s.hp <= 0.0f; }),
        state.naval_units.end());
    state.sanitize_divisions();
}

bool update_combat_and_capture(GameState& state, float dt) {
    bool ownership_changed = false;

    // Group active divisions by tile
    std::unordered_map<TileId, std::vector<size_t>> tile_divs;
    for (size_t i = 0; i < state.divisions.size(); ++i) {
        auto& d = state.divisions[i];
        d.in_combat = false;
        d.is_encircled = false;
        if (!d.embarked && !d.is_empty() && d.tile >= 0) {
            if (!state.rules.is_mechanic_disabled(MechanicFlag::DisableEncirclement)) {
                d.is_encircled = is_tile_encircled(state, d.tile, d.owner);
            }
            tile_divs[d.tile].push_back(i);
        }
    }

    // Decay stabilization and scorch timers
    for (auto& t : state.tiles) {
        if (t.stabilization_timer > 0.0f) {
            t.stabilization_timer = std::max(0.0f, t.stabilization_timer - dt);
        }
        if (t.scorch_timer > 0.0f) {
            t.scorch_timer = std::max(0.0f, t.scorch_timer - dt);
        }
        for (auto& s : t.slots) {
            if (s.aa_cooldown > 0.0f) s.aa_cooldown = std::max(0.0f, s.aa_cooldown - dt);
        }
    }

    // Resolve land combat on contested tiles (2+ nations present)
    std::vector<float> div_damage(state.divisions.size(), 0.0f);

    for (const auto& [tid, indices] : tile_divs) {
        std::unordered_map<NationId, std::vector<size_t>> by_nation;
        for (size_t idx : indices) {
            by_nation[state.divisions[idx].owner].push_back(idx);
        }
        if (by_nation.size() < 2) continue;

        // Only resolve combat if at least two nations on this tile are actually at WAR
        bool any_hostile = false;
        for (auto it1 = by_nation.begin(); it1 != by_nation.end() && !any_hostile; ++it1) {
            for (auto it2 = std::next(it1); it2 != by_nation.end(); ++it2) {
                if (state.diplomacy.are_at_war(it1->first, it2->first)) {
                    any_hostile = true;
                    break;
                }
            }
        }
        if (!any_hostile) continue;

        const TileState& tile = state.tiles[tid];

        struct NationForce {
            NationId owner;
            float eff_size;
            float raw_attack;
            float eff_attack;
            float vuln_mult;
            float terrain_def_mult;
            std::vector<size_t> divs;
        };
        std::vector<NationForce> forces;
        forces.reserve(by_nation.size());

        for (const auto& [nat, dlist] : by_nation) {
            bool has_war_enemy = false;
            for (const auto& [other_nat, _] : by_nation) {
                if (state.diplomacy.are_at_war(nat, other_nat)) { has_war_enemy = true; break; }
            }
            float total_light = 0.0f;
            float total_heavy = 0.0f;
            for (size_t idx : dlist) {
                if (has_war_enemy) state.divisions[idx].in_combat = true;
                total_light += state.divisions[idx].light_count;
                total_heavy += state.divisions[idx].heavy_count;
            }
            float eff_s = total_light + 2.0f * total_heavy;
            float avg_power_per_eff = eff_s > 0.0f
                ? (total_light * 1.0f + total_heavy * 2.4f) / eff_s
                : 1.0f;

            // Flanking bonus: friendly neighbor tiles
            int friendly_nbs = 0;
            for (TileId nb : tile.neighbors) {
                if (nb >= 0 && state.tiles[nb].owner == nat) ++friendly_nbs;
            }
            float flank_bonus = 1.0f + 0.14f * std::min(3, std::max(0, friendly_nbs - 1));

            // Supply efficiency from local zone (own tile or allied host with resource support enabled)
            float supply_eff = 1.0f;
            bool supplied_by_host = (tile.owner != kNeutralNation &&
                                     state.diplomacy.supplies_ally(tile.owner, nat));
            if (nat == tile.owner || supplied_by_host) {
                if (const auto* z = state.find_zone(tile.zone_id)) supply_eff = z->energy_efficiency;
            } else {
                // Attacking from an adjacent own or allied supplying zone if present
                for (TileId nb : tile.neighbors) {
                    if (nb < 0) continue;
                    NationId nbo = state.tiles[nb].owner;
                    if (nbo == nat || (nbo != kNeutralNation && state.diplomacy.supplies_ally(nbo, nat))) {
                        if (const auto* z = state.find_zone(state.tiles[nb].zone_id)) {
                            supply_eff = z->energy_efficiency;
                            break;
                        }
                    }
                }
            }

            float pen_m = clamp_val(state.rules.doomstack_penalty_mult, 0.0f, 2.5f);
            float raw_atk = stack_attack_efficiency(eff_s, pen_m) * avg_power_per_eff * flank_bonus * (0.40f + 0.60f * supply_eff);
            float vuln = stack_defense_vulnerability(eff_s, pen_m) * (1.0f + 0.40f * (1.0f - supply_eff));
            if (friendly_nbs == 0 && !supplied_by_host) vuln *= 1.25f; // encircled penalty unless supplied by ally host!

            float def_mult = 1.0f;
            if (tile.owner == nat) {
                if (tile.biome == Biome::Highlands) def_mult *= 0.85f;
                if (tile.has_operational(BuildingType::Wall)) {
                    float wm = clamp_val(state.rules.wall_defense_mult, 0.25f, 2.5f);
                    def_mult *= clamp_val(1.0f - 0.28f * wm, 0.30f, 0.95f);
                }
            }

            forces.push_back({nat, eff_s, raw_atk, raw_atk, vuln, def_mult, dlist});
        }

        // Apply damage ONLY from nations we are at WAR with
        for (size_t i = 0; i < forces.size(); ++i) {
            float incoming = 0.0f;
            for (size_t j = 0; j < forces.size(); ++j) {
                if (i == j) continue;
                if (!state.diplomacy.are_at_war(forces[i].owner, forces[j].owner)) continue;
                incoming += forces[j].eff_attack;
            }
            if (incoming <= 0.0f) continue;
            // Base lethality scaled per second
            float total_dmg = incoming * 0.14f * forces[i].vuln_mult * forces[i].terrain_def_mult * dt;
            for (size_t idx : forces[i].divs) {
                float share = state.divisions[idx].effective_size() / std::max(0.01f, forces[i].eff_size);
                div_damage[idx] += total_dmg * share;
            }
        }
    }

    // Apply casualties (light absorbs slightly more per damage than armored heavy)
    for (size_t i = 0; i < state.divisions.size(); ++i) {
        if (div_damage[i] <= 0.0f) continue;
        auto& d = state.divisions[i];
        float eff = std::max(0.01f, d.effective_size());
        float l_share = d.light_count / eff;
        float h_share = (2.0f * d.heavy_count) / eff;
        d.light_count = std::max(0.0f, d.light_count - div_damage[i] * l_share);
        d.heavy_count = std::max(0.0f, d.heavy_count - div_damage[i] * h_share * 0.42f);
    }

    // Remove wiped or sub-unit divisions
    state.sanitize_divisions();

    // Rebuild uncontested tile occupancy for capture progress
    tile_divs.clear();
    for (size_t i = 0; i < state.divisions.size(); ++i) {
        const auto& d = state.divisions[i];
        if (!d.embarked && !d.is_empty() && d.tile >= 0) {
            tile_divs[d.tile].push_back(i);
        }
    }

    for (auto& tile : state.tiles) {
        if (tile.biome == Biome::Water) continue;
        auto decay_capture = [&](float rate) {
            if (tile.capture_progress <= 0.0f) {
                tile.capture_contributions.clear();
                tile.capturing_nation = kNeutralNation;
                return;
            }
            float old_p = tile.capture_progress;
            float new_p = std::max(0.0f, old_p - dt * rate);
            if (new_p <= 1e-5f) {
                tile.capture_progress = 0.0f;
                tile.capture_contributions.clear();
                tile.capturing_nation = kNeutralNation;
            } else {
                float scale = new_p / old_p;
                for (auto& cc : tile.capture_contributions) cc.amount *= scale;
                tile.capture_progress = new_p;
            }
        };

        auto it = tile_divs.find(tile.id);
        if (it == tile_divs.end()) {
            decay_capture(0.12f);
            continue;
        }

        // Gather all distinct non-hostile capturing nations present on tile
        struct CapturerInfo {
            NationId nation = kNeutralNation;
            float eff_size = 0.0f;
            float light_count = 0.0f;
            float cap_power = 0.0f;
        };
        std::vector<CapturerInfo> capturers;
        bool contested = false;
        float total_eff = 0.0f;
        float total_light = 0.0f;

        for (size_t idx : it->second) {
            const auto& d = state.divisions[idx];
            if (d.owner == tile.owner) {
                for (size_t jdx : it->second) {
                    if (state.diplomacy.are_at_war(d.owner, state.divisions[jdx].owner)) {
                        contested = true;
                        break;
                    }
                }
                if (contested) break;
                continue;
            }
            if (tile.owner != kNeutralNation && !state.diplomacy.are_at_war(d.owner, tile.owner)) {
                // Allied or Military-Access transit troops never capture this hex.
                continue;
            }
            CapturerInfo* ci = nullptr;
            for (auto& existing : capturers) {
                if (existing.nation == d.owner) { ci = &existing; break; }
            }
            if (!ci) {
                for (const auto& existing : capturers) {
                    if (state.diplomacy.are_at_war(existing.nation, d.owner)) {
                        contested = true;
                        break;
                    }
                }
                if (contested) break;
                capturers.push_back({d.owner, 0.0f, 0.0f, 0.0f});
                ci = &capturers.back();
            }
            ci->eff_size += d.effective_size();
            ci->light_count += d.light_count;
            total_eff += d.effective_size();
            total_light += d.light_count;
        }
        if (contested) continue;
        if (capturers.empty()) {
            decay_capture(0.35f);
            continue;
        }

        if (tile.capture_progress <= 0.0f && !tile.capture_contributions.empty()) {
            tile.capture_contributions.clear();
        }

        // Prune dead or ineligible legacy contributors (keep nations at war with present capturers for push-back)
        auto is_eligible_owner = [&](NationId nid) -> bool {
            if (nid == kNeutralNation || nid == tile.owner) return false;
            const Nation* n = state.find_nation(nid);
            if (!n || !n->alive) return false;
            return tile.owner == kNeutralNation || state.diplomacy.are_at_war(nid, tile.owner);
        };
        tile.capture_contributions.erase(
            std::remove_if(tile.capture_contributions.begin(), tile.capture_contributions.end(),
                           [&](const CaptureContribution& cc) {
                               if (cc.amount <= 1e-5f) return true;
                               if (is_eligible_owner(cc.nation)) return false;
                               for (const auto& cap : capturers) {
                                   if (state.diplomacy.are_at_war(cc.nation, cap.nation)) return false;
                               }
                               return true;
                           }),
            tile.capture_contributions.end());

        // Capture progress scales with Wall/mod defense, division type/size, and anti-doomstack diminishing returns
        int walls = tile.count_operational(BuildingType::Wall);
        float custom_wall = 0.0f;
        for (const auto& sl : tile.slots) {
            if (!sl.operational) continue;
            if (is_custom_building(sl.type)) {
                int ci = custom_building_index(sl.type);
                if (ci >= 0 && ci < 6 && state.custom_buildings[static_cast<size_t>(ci)].active) {
                    custom_wall += state.custom_buildings[static_cast<size_t>(ci)].wall_defense;
                }
            } else if (is_dynamic_building(sl.type)) {
                if (const auto* db = state.find_dynamic_building(sl.custom_id)) {
                    custom_wall += db->wall_defense;
                }
            }
        }
        float wm = clamp_val(state.rules.wall_defense_mult, 0.25f, 2.5f);
        float wall_mult = 1.0f + (walls * kWallCaptureBonus + custom_wall) * wm;
        float light_ratio = total_eff > 0.01f ? clamp_val(total_light / total_eff, 0.0f, 1.0f) : 0.5f;
        float base_cap_speed = clamp_val(0.60f + (std::min(total_eff, kSoftStackCap) / 65.0f) * (0.85f + 0.25f * light_ratio), 0.60f, 1.75f);
        float speed_factor = base_cap_speed * stack_capture_speed_mult(total_eff, state.rules.doomstack_penalty_mult);
        float duration = (tile.owner == kNeutralNation ? kBaseCaptureDuration * 0.70f : kBaseCaptureDuration) * wall_mult;
        float delta_prog = (dt * speed_factor * clamp_val(state.rules.capture_speed_mult, 0.25f, 3.0f)) / std::max(0.5f, duration);

        // Individual share weights by effective power
        float cap_power_sum = 0.0f;
        for (auto& cap : capturers) {
            float lr = cap.eff_size > 0.01f ? clamp_val(cap.light_count / cap.eff_size, 0.0f, 1.0f) : 0.5f;
            cap.cap_power = std::max(0.01f, stack_attack_efficiency(cap.eff_size, state.rules.doomstack_penalty_mult) * (0.85f + 0.25f * lr));
            cap_power_sum += cap.cap_power;
        }

        // First push back any prior progress owned by nations at War with any current capturer
        float hostile_sum = 0.0f;
        for (const auto& cc : tile.capture_contributions) {
            bool hostile = false;
            for (const auto& cap : capturers) {
                if (state.diplomacy.are_at_war(cc.nation, cap.nation)) { hostile = true; break; }
            }
            if (hostile) hostile_sum += cc.amount;
        }
        float remaining_delta = delta_prog;
        if (hostile_sum > 1e-5f) {
            float reduce = std::min(hostile_sum, remaining_delta);
            float scale = (hostile_sum - reduce) / hostile_sum;
            for (auto& cc : tile.capture_contributions) {
                bool hostile = false;
                for (const auto& cap : capturers) {
                    if (state.diplomacy.are_at_war(cc.nation, cap.nation)) { hostile = true; break; }
                }
                if (hostile) cc.amount *= scale;
            }
            tile.capture_contributions.erase(
                std::remove_if(tile.capture_contributions.begin(), tile.capture_contributions.end(),
                               [](const CaptureContribution& cc) { return cc.amount <= 1e-5f; }),
                tile.capture_contributions.end());
            remaining_delta -= reduce;
        }

        // Allocate remaining delta strictly proportional to each present capturer's power
        if (remaining_delta > 0.0f && cap_power_sum > 0.0f) {
            for (const auto& cap : capturers) {
                float add = remaining_delta * (cap.cap_power / cap_power_sum);
                bool found = false;
                for (auto& cc : tile.capture_contributions) {
                    if (cc.nation == cap.nation) { cc.amount += add; found = true; break; }
                }
                if (!found) tile.capture_contributions.push_back({cap.nation, add});
            }
        }

        // Sum progress and select leader (highest contribution; tie-break by current power, then lower NationId)
        float total_prog = 0.0f;
        auto current_power_of = [&](NationId nid) -> float {
            for (const auto& cap : capturers) if (cap.nation == nid) return cap.cap_power;
            return 0.0f;
        };
        NationId occ = kNeutralNation;
        float best_amt = -1.0f;
        float best_pow = -1.0f;
        for (const auto& cc : tile.capture_contributions) {
            total_prog += cc.amount;
            if (!is_eligible_owner(cc.nation)) continue;
            float cp = current_power_of(cc.nation);
            if (cc.amount > best_amt + 1e-5f ||
                (std::abs(cc.amount - best_amt) <= 1e-5f &&
                 (cp > best_pow + 1e-5f || (std::abs(cp - best_pow) <= 1e-5f && (occ == kNeutralNation || cc.nation < occ))))) {
                best_amt = cc.amount;
                best_pow = cp;
                occ = cc.nation;
            }
        }
        if (occ == kNeutralNation) occ = capturers.front().nation;
        tile.capturing_nation = occ;
        tile.capture_progress = clamp_val(total_prog, 0.0f, 1.0f);

        if (tile.capture_progress >= 1.0f) {
            NationId old_owner = tile.owner;
            tile.owner = occ;
            tile.capturing_nation = kNeutralNation;
            tile.capture_progress = 0.0f;
            tile.capture_contributions.clear();
            tile.stabilization_timer = kStabilizationDuration * clamp_val(state.rules.stabilization_cd_mult, 0.0f, 3.0f); // mandatory stabilization cooldown!
            // Cancel enemy production queues & auto-prod settings on captured buildings
            for (auto& s : tile.slots) {
                s.queue_count = 0;
                s.prod_timer = 0.0f;
                s.auto_produce = false;
            }
            tile.recruit_queue_light = 0;
            tile.recruit_queue_heavy = 0;
            tile.recruit_active_type = 0;
            tile.recruit_timer = 0.0f;
            tile.recruit_pool = std::min(tile.recruit_pool, kTileRecruitPoolMax * 0.5f);
            state.recruit_orders.erase(
                std::remove_if(state.recruit_orders.begin(), state.recruit_orders.end(),
                               [&](const RecruitOrder& o) { return o.tile == tile.id; }),
                state.recruit_orders.end());
            assign_active_recruit_orders(state);

            // Immediately sever enemy logistics bridges and rebase/destroy units tied to the captured hex
            if (old_owner != kNeutralNation && old_owner != occ) {
                auto find_fallback_slot = [&](BuildingType bt, TileId& out_t, int& out_s) -> bool {
                    out_t = kInvalidTile;
                    out_s = -1;
                    float best_d = 1e9f;
                    for (const auto& t2 : state.tiles) {
                        if (t2.owner != old_owner || t2.id == tile.id) continue;
                        if (bt == BuildingType::Seaport && !t2.is_coastal) continue;
                        for (int s2 = 0; s2 < kMaxBuildingSlots; ++s2) {
                            if (t2.slots[s2].type == bt && t2.slots[s2].operational) {
                                int used = (bt == BuildingType::Airport)
                                    ? state.count_air_at_slot(t2.id, s2)
                                    : state.count_naval_at_slot(t2.id, s2);
                                int cap = (bt == BuildingType::Airport) ? kHangarCapacity : kDockCapacity;
                                if (used < cap) {
                                    float d = geodesic_dist(tile.center, t2.center);
                                    if (d < best_d) { best_d = d; out_t = t2.id; out_s = s2; }
                                }
                            }
                        }
                    }
                    return out_t != kInvalidTile;
                };

                for (auto& air : state.air_units) {
                    if (air.state == AirState::Destroyed || air.owner != old_owner) continue;
                    if (air.dest_airport_tile == tile.id) {
                        air.dest_airport_tile = kInvalidTile;
                        air.route_tiles.clear();
                        if (air.state == AirState::LogisticsActive) {
                            air.state = AirState::Idle;
                            air.flight_t = 0.0f;
                        }
                    }
                    if (air.home_tile == tile.id) {
                        TileId new_t = kInvalidTile;
                        int new_s = -1;
                        if (find_fallback_slot(BuildingType::Airport, new_t, new_s)) {
                            air.home_tile = new_t;
                            air.home_slot = new_s;
                            air.dest_airport_tile = kInvalidTile;
                            air.route_tiles.clear();
                            if (air.state == AirState::LogisticsActive || air.state == AirState::Idle) {
                                air.state = AirState::Idle;
                                air.flight_t = 0.0f;
                                air.pos_sphere = state.tiles[new_t].center;
                            }
                        } else {
                            if (air.embarked_div_id != 0) {
                                if (auto* dv = state.find_division(air.embarked_div_id)) {
                                    dv->light_count = 0.0f;
                                    dv->heavy_count = 0.0f;
                                    dv->embarked = false;
                                }
                                air.embarked_div_id = 0;
                            }
                            air.state = AirState::Destroyed;
                        }
                    }
                }
                state.air_units.erase(
                    std::remove_if(state.air_units.begin(), state.air_units.end(),
                                   [](const AirUnit& a) { return a.state == AirState::Destroyed; }),
                    state.air_units.end());
                state.sanitize_divisions();

                for (auto& sh : state.naval_units) {
                    if (sh.hp <= 0.0f || sh.owner != old_owner) continue;
                    if (sh.logistics_dest_port == tile.id) {
                        sh.logistics_active = false;
                        sh.logistics_returning = false;
                        sh.logistics_dest_port = kInvalidTile;
                    }
                    if (sh.home_tile == tile.id) {
                        sh.logistics_active = false;
                        sh.logistics_returning = false;
                        sh.home_slot = -1;
                        sh.logistics_dest_port = kInvalidTile;
                        TileId new_t = kInvalidTile;
                        int new_s = -1;
                        if (find_fallback_slot(BuildingType::Seaport, new_t, new_s)) {
                            sh.home_tile = new_t;
                            sh.home_slot = new_s;
                        } else {
                            sh.home_tile = kInvalidTile;
                        }
                    }
                }
                state.logistics_bridges.erase(
                    std::remove_if(state.logistics_bridges.begin(), state.logistics_bridges.end(),
                                   [&](const LogisticsBridge& br) {
                                       return br.from_tile == tile.id || br.to_tile == tile.id;
                                   }),
                    state.logistics_bridges.end());
            }

            ownership_changed = true;
            state.push_sound_cue("capture");
            if (const auto* nat = state.find_nation(occ)) {
                state.push_vfx(VfxType::CaptureComplete, tile.center, tile.center, nat->color, 0.8f);
                if (old_owner != kNeutralNation) {
                    if (auto* occ_n = state.find_nation(occ)) {
                        occ_n->infamy = clamp_val(occ_n->infamy + 1.5f, 0.0f, 100.0f);
                    }
                    if (auto* dp = state.diplomacy.get_pair(occ, old_owner)) {
                        dp->grievance = clamp_val(dp->grievance - 2.5f, -100.0f, 0.0f);
                    }
                    const Nation* old_n = state.find_nation(old_owner);
                    state.push_history(HistoryCategory::Military, occ,
                                       nat->name + " захватила гекс #" + std::to_string(tile.id) +
                                       (old_n ? (" у " + old_n->name) : ""));
                }
            }
        }
    }

    return ownership_changed;
}

} // namespace ch
