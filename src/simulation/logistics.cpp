#include "simulation/logistics.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_map>

namespace ch {

void recompute_supply_zones(GameState& state) {
    const int n_tiles = static_cast<int>(state.tiles.size());
    std::vector<SupplyZone> old_zones = std::move(state.zones);
    state.zones.clear();

    // Map tile -> old zone index
    std::vector<int> old_tile_zone(n_tiles, -1);
    for (size_t zi = 0; zi < old_zones.size(); ++zi) {
        for (TileId t : old_zones[zi].tiles) {
            if (t >= 0 && t < n_tiles) old_tile_zone[t] = static_cast<int>(zi);
        }
    }

    std::vector<uint8_t> visited(n_tiles, 0);
    std::vector<int> nation_zone_counts(state.nations.size() + 16, 0);

    // Track how many new zones each old zone split into (for proportional resource split)
    std::vector<int> old_zone_total_tiles(old_zones.size(), 0);
    for (size_t zi = 0; zi < old_zones.size(); ++zi) {
        old_zone_total_tiles[zi] = std::max(1, static_cast<int>(old_zones[zi].tiles.size()));
    }

    // Track tile ownership for each new zone so we can map resources cleanly
    struct NewZoneInfo {
        SupplyZone zone;
        std::unordered_map<int, int> overlap_old; // old_zi -> shared tile count
    };
    std::vector<NewZoneInfo> new_infos;

    // Count how many tiles of each old zone survived under the SAME nation
    std::vector<int> old_zone_survived_tiles(old_zones.size(), 0);

    for (TileId t = 0; t < n_tiles; ++t) {
        NationId owner = state.tiles[t].owner;
        if (owner == kNeutralNation || visited[t]) {
            if (owner == kNeutralNation) state.tiles[t].zone_id = 0;
            continue;
        }

        NewZoneInfo nzi;
        nzi.zone.id = state.next_zone_id++;
        nzi.zone.nation_id = owner;

        std::queue<TileId> q;
        q.push(t);
        visited[t] = 1;
        // Separate transit-visited set so we can traverse allied tiles to connect own regions
        // without claiming allied tiles or leaking across neutral/military-access borders!
        std::vector<uint8_t> transit_visited;
        bool checked_allies = false;
        for (const auto& dp : state.diplomacy.pairs) {
            if (dp.status == DiploStatus::Ally && (dp.a == owner || dp.b == owner)) {
                checked_allies = true;
                break;
            }
        }
        if (checked_allies) transit_visited.assign(n_tiles, 0);
        if (checked_allies) transit_visited[t] = 1;

        while (!q.empty()) {
            TileId cur = q.front();
            q.pop();
            if (state.tiles[cur].owner == owner) {
                state.tiles[cur].zone_id = nzi.zone.id;
                nzi.zone.tiles.push_back(cur);

                int ozi = old_tile_zone[cur];
                if (ozi >= 0 && old_zones[ozi].nation_id == owner) {
                    nzi.overlap_old[ozi] += 1;
                    old_zone_survived_tiles[ozi] += 1;
                }

                if (state.tiles[cur].has_operational(BuildingType::Airport)) nzi.zone.has_airport = true;
                if (state.tiles[cur].has_operational(BuildingType::Seaport)) nzi.zone.has_seaport = true;
            }

            for (TileId nb : state.tiles[cur].neighbors) {
                if (nb < 0 || nb >= n_tiles) continue;
                NationId n_owner = state.tiles[nb].owner;
                if (n_owner == owner && !visited[nb]) {
                    visited[nb] = 1;
                    if (checked_allies) transit_visited[nb] = 1;
                    q.push(nb);
                } else if (checked_allies && n_owner != kNeutralNation && !transit_visited[nb] &&
                           state.diplomacy.are_allied(owner, n_owner)) {
                    transit_visited[nb] = 1;
                    q.push(nb);
                }
            }
        }

        if (owner >= nation_zone_counts.size()) nation_zone_counts.resize(owner + 1, 0);
        nation_zone_counts[owner]++;
        new_infos.push_back(std::move(nzi));
    }

    // Distribute old zone resources proportionally to surviving connected components (merging sums pools)
    // and assign stable per-nation local_index values (capital/mainland = 1, overlapping enclaves keep IDs).
    std::vector<std::vector<size_t>> new_by_nation(state.nations.size() + 16);
    for (size_t i = 0; i < new_infos.size(); ++i) {
        auto& nzi = new_infos[i];
        if (nzi.zone.nation_id < nation_zone_counts.size()) {
            nzi.zone.is_isolated = (nation_zone_counts[nzi.zone.nation_id] > 1);
        }
        if (nzi.zone.nation_id >= new_by_nation.size()) {
            new_by_nation.resize(nzi.zone.nation_id + 1);
        }
        new_by_nation[nzi.zone.nation_id].push_back(i);
    }

    for (size_t nid = 0; nid < new_by_nation.size(); ++nid) {
        auto& idxs = new_by_nation[nid];
        if (idxs.empty()) continue;
        if (idxs.size() == 1) {
            new_infos[idxs[0]].zone.local_index = 1;
            continue;
        }
        const Nation* nat = state.find_nation(static_cast<NationId>(nid));
        TileId cap_t = (nat && nat->alive) ? nat->capital_tile : kInvalidTile;
        std::vector<uint16_t> used_idx;
        std::vector<uint8_t> assigned(idxs.size(), 0);

        // 1. Capital zone always keeps local_index = 1.
        for (size_t k = 0; k < idxs.size(); ++k) {
            const auto& ztiles = new_infos[idxs[k]].zone.tiles;
            if (cap_t != kInvalidTile &&
                std::find(ztiles.begin(), ztiles.end(), cap_t) != ztiles.end()) {
                new_infos[idxs[k]].zone.local_index = 1;
                assigned[k] = 1;
                used_idx.push_back(1);
                break;
            }
        }

        // 2. Sort remaining enclaves by best overlap with an old zone of the same nation.
        std::vector<std::tuple<int, size_t, uint16_t>> cand;
        for (size_t k = 0; k < idxs.size(); ++k) {
            if (assigned[k]) continue;
            int best_ov = 0;
            uint16_t best_old_idx = 0;
            for (const auto& [ozi, shared] : new_infos[idxs[k]].overlap_old) {
                uint16_t oi = old_zones[static_cast<size_t>(ozi)].local_index;
                if (shared > best_ov && oi >= 1) {
                    best_ov = shared;
                    best_old_idx = oi;
                }
            }
            if (best_ov > 0 && best_old_idx >= 1) {
                cand.emplace_back(best_ov, k, best_old_idx);
            }
        }
        std::sort(cand.begin(), cand.end(), [](const auto& a, const auto& b) {
            return std::get<0>(a) > std::get<0>(b);
        });
        for (const auto& [ov, k, oi] : cand) {
            (void)ov;
            if (assigned[k]) continue;
            if (std::find(used_idx.begin(), used_idx.end(), oi) == used_idx.end()) {
                new_infos[idxs[k]].zone.local_index = oi;
                assigned[k] = 1;
                used_idx.push_back(oi);
            }
        }

        // 3. Assign smallest unused positive integer to any newly created enclave.
        for (size_t k = 0; k < idxs.size(); ++k) {
            if (assigned[k]) continue;
            uint16_t next_id = 1;
            while (std::find(used_idx.begin(), used_idx.end(), next_id) != used_idx.end()) {
                ++next_id;
            }
            new_infos[idxs[k]].zone.local_index = next_id;
            assigned[k] = 1;
            used_idx.push_back(next_id);
        }
    }

    for (auto& nzi : new_infos) {
        float metal = 0.0f;
        float energy = 0.0f;
        float raw_rate = 0.0f;
        float fac_cap = 0.0f;
        float metal_rate = 0.0f;
        float e_prod = 0.0f;
        float e_upkeep = 0.0f;
        float in_m = 0.0f;
        float in_e = 0.0f;
        float eff_weighted = 0.0f;
        int eff_weight = 0;
        for (const auto& [ozi, shared] : nzi.overlap_old) {
            int denom = std::max(1, old_zone_survived_tiles[ozi]);
            float frac = static_cast<float>(shared) / static_cast<float>(denom);
            const auto& oz = old_zones[ozi];
            metal += oz.metal * frac;
            energy += oz.energy * frac;
            raw_rate += oz.raw_extracted_rate * frac;
            fac_cap += oz.factory_cap_rate * frac;
            metal_rate += oz.metal_net_rate * frac;
            e_prod += oz.energy_prod_rate * frac;
            e_upkeep += oz.energy_upkeep_rate * frac;
            in_m += oz.inbound_metal_rate * frac;
            in_e += oz.inbound_energy_rate * frac;
            eff_weighted += oz.energy_efficiency * static_cast<float>(shared);
            eff_weight += shared;
        }
        // Compute energy and metal caps from buildings in this zone
        float e_cap = kBaseEnergyCap;
        float m_cap = kBaseMetalCap;
        for (TileId tid : nzi.zone.tiles) {
            const auto& tz = state.tiles[tid];
            e_cap += tz.count_operational(BuildingType::Reactor) * kReactorEnergyCapBonus;
            e_cap += tz.count_operational(BuildingType::Factory) * kFactoryEnergyCapBonus;
            e_cap += tz.count_operational(BuildingType::StorageDepot) * kDepotEnergyCapBonus;
            m_cap += tz.count_operational(BuildingType::Mine) * kMineMetalCapBonus;
            m_cap += tz.count_operational(BuildingType::Factory) * kFactoryMetalCapBonus;
            m_cap += tz.count_operational(BuildingType::StorageDepot) * kDepotMetalCapBonus;
        }
        nzi.zone.metal_cap = m_cap;
        nzi.zone.energy_cap = e_cap;
        nzi.zone.metal = metal;
        nzi.zone.energy = clamp_val(energy, 0.0f, e_cap);
        // Preserve previous rates across zone recomputes to avoid 1-tick flashes to 0.
        nzi.zone.raw_extracted_rate = raw_rate;
        nzi.zone.factory_cap_rate = fac_cap;
        nzi.zone.metal_net_rate = metal_rate;
        nzi.zone.energy_prod_rate = e_prod;
        nzi.zone.energy_upkeep_rate = e_upkeep;
        nzi.zone.inbound_metal_rate = in_m;
        nzi.zone.inbound_energy_rate = in_e;
        nzi.zone.energy_efficiency = (eff_weight > 0) ? clamp_val(eff_weighted / static_cast<float>(eff_weight), 0.10f, 1.0f) : 1.0f;

        state.zones.push_back(std::move(nzi.zone));
    }

    // Free cargo vehicles whose logistics endpoints are now merged into the same zone or lost
    for (auto& air : state.air_units) {
        if (air.type != AirUnitType::CargoPlane || air.state != AirState::LogisticsActive) continue;
        if (air.home_tile < 0 || air.dest_airport_tile < 0) {
            air.state = AirState::Idle;
            air.dest_airport_tile = kInvalidTile;
            continue;
        }
        const TileState& ht = state.tiles[air.home_tile];
        const TileState& dt = state.tiles[air.dest_airport_tile];
        if (ht.owner != air.owner || dt.owner != air.owner ||
            ht.zone_id == dt.zone_id ||
            !ht.has_operational(BuildingType::Airport) ||
            !dt.has_operational(BuildingType::Airport)) {
            if (air.cargo_metal + air.cargo_energy > 0.01f) {
                if (ht.owner == air.owner) {
                    if (auto* hz = state.find_zone(ht.zone_id)) {
                        hz->metal += air.cargo_metal;
                        hz->energy = std::min(hz->energy_cap, hz->energy + air.cargo_energy);
                    }
                }
                air.cargo_metal = 0.0f;
                air.cargo_energy = 0.0f;
            }
            air.state = AirState::Idle;
            air.dest_airport_tile = kInvalidTile;
            air.flight_t = 0.0f;
            air.route_tiles.clear();
        }
    }

    for (auto& ship : state.naval_units) {
        if (ship.type != NavalUnitType::CargoShip || !ship.logistics_active) continue;
        if (ship.home_tile < 0 || ship.logistics_dest_port < 0 ||
            ship.home_tile >= static_cast<TileId>(state.tiles.size()) ||
            ship.logistics_dest_port >= static_cast<TileId>(state.tiles.size())) {
            if (ship.cargo_metal + ship.cargo_energy > 0.01f) {
                if (auto* fz = state.richest_zone(ship.owner)) {
                    fz->metal += ship.cargo_metal;
                    fz->energy = std::min(fz->energy_cap, fz->energy + ship.cargo_energy);
                }
                ship.cargo_metal = 0.0f;
                ship.cargo_energy = 0.0f;
            }
            ship.logistics_active = false;
            ship.logistics_returning = false;
            ship.logistics_dest_port = kInvalidTile;
            ship.path.clear();
            ship.next_tile = kInvalidTile;
            ship.move_progress = 0.0f;
            continue;
        }
        const TileState& ht = state.tiles[ship.home_tile];
        const TileState& dt = state.tiles[ship.logistics_dest_port];
        if (ht.owner != ship.owner || dt.owner != ship.owner ||
            ht.zone_id == dt.zone_id ||
            !ht.has_operational(BuildingType::Seaport) ||
            !dt.has_operational(BuildingType::Seaport)) {
            if (ship.cargo_metal + ship.cargo_energy > 0.01f) {
                if (ht.owner == ship.owner) {
                    if (auto* hz = state.find_zone(ht.zone_id)) {
                        hz->metal += ship.cargo_metal;
                        hz->energy = std::min(hz->energy_cap, hz->energy + ship.cargo_energy);
                    }
                } else if (auto* fz = state.richest_zone(ship.owner)) {
                    fz->metal += ship.cargo_metal;
                    fz->energy = std::min(fz->energy_cap, fz->energy + ship.cargo_energy);
                }
                ship.cargo_metal = 0.0f;
                ship.cargo_energy = 0.0f;
            }
            ship.logistics_active = false;
            ship.logistics_returning = false;
            ship.logistics_dest_port = kInvalidTile;
            ship.path.clear();
            ship.next_tile = kInvalidTile;
            ship.move_progress = 0.0f;
        }
    }
}

namespace {

TileId find_zone_building_tile(const GameState& state, const SupplyZone& z, BuildingType bt) {
    for (TileId t : z.tiles) {
        if (state.tiles[t].has_operational(bt)) return t;
    }
    return kInvalidTile;
}

float zone_need_score(const SupplyZone& z) {
    float metal_need = std::max(0.0f, 120.0f - z.metal) * 0.6f + std::max(0.0f, -z.metal_net_rate) * 14.0f;
    float energy_need = std::max(0.0f, 120.0f - z.energy) * 0.7f +
                        std::max(0.0f, z.energy_upkeep_rate - z.energy_prod_rate) * 18.0f;
    return metal_need + energy_need;
}

} // namespace

void update_logistics(GameState& state, float dt) {
    state.logistics_bridges.clear();
    for (auto& z : state.zones) {
        z.inbound_metal_rate = 0.0f;
        z.inbound_energy_rate = 0.0f;
    }

    // Group zones by nation
    std::unordered_map<NationId, std::vector<size_t>> nation_zones;
    for (size_t i = 0; i < state.zones.size(); ++i) {
        nation_zones[state.zones[i].nation_id].push_back(i);
    }

    // Reset cargo plane/ship assignments that became invalid or if nation is unified
    for (auto& air : state.air_units) {
        if (air.type != AirUnitType::CargoPlane || air.state == AirState::Destroyed) continue;
        if (air.state == AirState::FlyingToTarget || air.state == AirState::Returning) continue;
        if (nation_zones[air.owner].size() <= 1) {
            if (air.cargo_metal + air.cargo_energy > 0.01f && air.home_tile >= 0) {
                if (state.tiles[air.home_tile].owner == air.owner) {
                    if (auto* hz = state.find_zone(state.tiles[air.home_tile].zone_id)) {
                        hz->metal += air.cargo_metal;
                        hz->energy = std::min(hz->energy_cap, hz->energy + air.cargo_energy);
                    }
                }
                air.cargo_metal = 0.0f;
                air.cargo_energy = 0.0f;
            }
            air.state = AirState::Idle;
            air.dest_airport_tile = kInvalidTile;
            air.flight_t = 0.0f;
            air.route_tiles.clear();
            continue;
        }
        if (air.state == AirState::LogisticsActive) {
            if (air.home_tile < 0 || air.dest_airport_tile < 0 ||
                state.tiles[air.home_tile].owner != air.owner ||
                state.tiles[air.dest_airport_tile].owner != air.owner ||
                !state.tiles[air.home_tile].has_operational(BuildingType::Airport) ||
                !state.tiles[air.dest_airport_tile].has_operational(BuildingType::Airport) ||
                state.tiles[air.home_tile].zone_id == state.tiles[air.dest_airport_tile].zone_id) {
                if (air.cargo_metal + air.cargo_energy > 0.01f && air.home_tile >= 0 &&
                    state.tiles[air.home_tile].owner == air.owner) {
                    if (auto* hz = state.find_zone(state.tiles[air.home_tile].zone_id)) {
                        hz->metal += air.cargo_metal;
                        hz->energy = std::min(hz->energy_cap, hz->energy + air.cargo_energy);
                    }
                }
                air.cargo_metal = 0.0f;
                air.cargo_energy = 0.0f;
                air.state = AirState::Idle;
                air.dest_airport_tile = kInvalidTile;
                air.flight_t = 0.0f;
                air.route_tiles.clear();
            }
        }
    }
    // Real CargoShip logistics state is preserved across ticks and validated/cancelled per-ship below.

    struct BridgeKey {
        NationId owner;
        ZoneId from;
        ZoneId to;
        bool is_sea;
        bool operator==(const BridgeKey& o) const {
            return owner == o.owner && from == o.from && to == o.to && is_sea == o.is_sea;
        }
    };
    struct BridgeKeyHash {
        size_t operator()(const BridgeKey& k) const noexcept {
            return (static_cast<size_t>(k.owner) << 40) ^
                   (static_cast<size_t>(k.from) << 20) ^
                   static_cast<size_t>(k.to) ^
                   (k.is_sea ? 0x9e3779b9ULL : 0ULL);
        }
    };
    std::unordered_map<BridgeKey, LogisticsBridge, BridgeKeyHash> bridge_map;

    auto find_best_recipient = [&](NationId owner, ZoneId src_zone_id, TileId src_tile, bool is_sea) -> std::pair<SupplyZone*, TileId> {
        auto it = nation_zones.find(owner);
        if (it == nation_zones.end()) return {nullptr, kInvalidTile};

        SupplyZone* best_z = nullptr;
        TileId best_tile = kInvalidTile;
        float best_score = -1.0f;

        for (size_t zi : it->second) {
            SupplyZone& z = state.zones[zi];
            if (z.nation_id != owner || z.id == src_zone_id) continue;
            TileId dst_tile = find_zone_building_tile(state, z, is_sea ? BuildingType::Seaport : BuildingType::Airport);
            if (dst_tile == kInvalidTile || state.tiles[dst_tile].owner != owner) continue;

            if (is_sea) {
                if (!has_sea_route(state, src_tile, dst_tile)) continue;
            } else {
                int dist = hex_graph_distance(state, src_tile, dst_tile, kMaxAirBridgeDist);
                if (dist > kMaxAirBridgeDist) continue;
            }

            float need = zone_need_score(z);
            // Always allow balancing if destination is poorer than source
            if (best_z == nullptr || need > best_score) {
                best_score = need;
                best_z = &z;
                best_tile = dst_tile;
            }
        }
        return {best_z, best_tile};
    };

    // Air cargo deliveries between disconnected Airports (expanded payload + loading cooldown)
    for (auto& air : state.air_units) {
        if (air.type != AirUnitType::CargoPlane || air.state == AirState::Destroyed) continue;
        // Skip CargoPlanes executing a manual airdrop sortie
        if (air.state == AirState::FlyingToTarget || air.state == AirState::Returning) continue;
        if (nation_zones[air.owner].size() <= 1) continue;
        if (air.home_tile < 0 || state.tiles[air.home_tile].owner != air.owner ||
            !state.tiles[air.home_tile].has_operational(BuildingType::Airport)) {
            air.cargo_metal = 0.0f;
            air.cargo_energy = 0.0f;
            air.state = AirState::Idle;
            air.dest_airport_tile = kInvalidTile;
            air.flight_t = 0.0f;
            air.route_tiles.clear();
            continue;
        }
        SupplyZone* src_z = state.find_zone(state.tiles[air.home_tile].zone_id);
        if (!src_z || src_z->nation_id != air.owner) continue;

        if (air.state == AirState::LogisticsActive) {
            if (air.dest_airport_tile < 0 || state.tiles[air.dest_airport_tile].owner != air.owner ||
                !state.tiles[air.dest_airport_tile].has_operational(BuildingType::Airport)) {
                src_z->metal += air.cargo_metal;
                src_z->energy = std::min(src_z->energy_cap, src_z->energy + air.cargo_energy);
                air.cargo_metal = 0.0f;
                air.cargo_energy = 0.0f;
                air.state = AirState::Idle;
                air.dest_airport_tile = kInvalidTile;
                air.flight_t = 0.0f;
                air.route_tiles.clear();
                continue;
            }
            SupplyZone* dst_z = state.find_zone(state.tiles[air.dest_airport_tile].zone_id);
            if (!dst_z || dst_z->nation_id != air.owner || dst_z->id == src_z->id) {
                src_z->metal += air.cargo_metal;
                src_z->energy = std::min(src_z->energy_cap, src_z->energy + air.cargo_energy);
                air.cargo_metal = 0.0f;
                air.cargo_energy = 0.0f;
                air.state = AirState::Idle;
                air.dest_airport_tile = kInvalidTile;
                air.flight_t = 0.0f;
                air.route_tiles.clear();
                continue;
            }

            float arc = geodesic_dist(state.tiles[air.home_tile].center, state.tiles[air.dest_airport_tile].center);
            float leg_rate = compute_air_flight_rate(arc, kCargoAirAngularSpeed, state.rules.air_flight_duration_mult);
            float cd_eff = kAirdropCooldown * clamp_val(state.rules.air_cooldown_mult, 0.25f, 3.0f);
            float cycle_t = std::max(1.0f, (2.0f / std::max(0.05f, leg_rate)) + cd_eff);
            air.flight_t += leg_rate * dt;
            if (air.flight_t < 1.0f) {
                air.pos_sphere = slerp_unit(state.tiles[air.home_tile].center,
                                            state.tiles[air.dest_airport_tile].center,
                                            clamp_val(air.flight_t, 0.0f, 1.0f));
            } else {
                if (air.cargo_metal + air.cargo_energy > 0.01f) {
                    float m_lim = std::max(dst_z->metal, dst_z->metal_cap);
                    dst_z->metal = std::min(m_lim, dst_z->metal + air.cargo_metal);
                    float room = std::max(0.0f, dst_z->energy_cap - dst_z->energy);
                    float actual_e = std::min(air.cargo_energy, room);
                    dst_z->energy += actual_e;
                    state.push_vfx(VfxType::SupplyDrop,
                                   state.tiles[air.dest_airport_tile].center,
                                   state.tiles[air.dest_airport_tile].center,
                                   Color4::from_hex(0x10B981), 0.9f);
                    air.cargo_metal = 0.0f;
                    air.cargo_energy = 0.0f;
                }
                if (air.flight_t < 2.0f) {
                    air.pos_sphere = slerp_unit(state.tiles[air.dest_airport_tile].center,
                                                state.tiles[air.home_tile].center,
                                                clamp_val(air.flight_t - 1.0f, 0.0f, 1.0f));
                } else {
                    air.state = AirState::Idle;
                    air.flight_t = 0.0f;
                    air.dest_airport_tile = kInvalidTile;
                    air.target_tile = kInvalidTile;
                    air.route_tiles.clear();
                    air.pos_sphere = state.tiles[air.home_tile].center;
                    air.cooldown = cd_eff; // same loading cooldown as off-airport drop
                    continue;
                }
            }

            BridgeKey key{air.owner, src_z->id, dst_z->id, false};
            auto& br = bridge_map[key];
            br.owner = air.owner;
            br.from_zone = src_z->id;
            br.to_zone = dst_z->id;
            br.from_tile = air.home_tile;
            br.to_tile = air.dest_airport_tile;
            br.is_sea = false;
            br.metal_rate += kAirAirportCargoMetalPayload / cycle_t;
            br.energy_rate += kAirAirportCargoEnergyPayload / cycle_t;
            br.vehicle_count += 1;
            continue;
        }

        // Idle CargoPlane ready to load expanded payload for another region's Airport
        if (air.state != AirState::Idle || air.cooldown > 0.0f) continue;
        auto [dst_z, dst_tile] = find_best_recipient(air.owner, src_z->id, air.home_tile, false);
        if (!dst_z || dst_tile == kInvalidTile || dst_z->nation_id != air.owner ||
            state.tiles[dst_tile].owner != air.owner) {
            continue;
        }
        float send_m = 0.0f;
        if (dst_z->metal < src_z->metal || dst_z->metal_net_rate < 0.0f) {
            send_m = std::min(kAirAirportCargoMetalPayload * src_z->energy_efficiency,
                              std::max(0.0f, src_z->metal - 8.0f));
        }
        float send_e = 0.0f;
        if (dst_z->energy < src_z->energy || dst_z->energy_prod_rate < dst_z->energy_upkeep_rate) {
            send_e = std::min(kAirAirportCargoEnergyPayload,
                              std::max(0.0f, src_z->energy - 10.0f));
        }
        if (send_m + send_e < 5.0f) continue;

        src_z->metal -= send_m;
        src_z->energy -= send_e;
        air.cargo_metal = send_m;
        air.cargo_energy = send_e;
        air.state = AirState::LogisticsActive;
        air.dest_airport_tile = dst_tile;
        air.target_tile = dst_tile;
        air.flight_t = 0.0f;
        air.route_tiles = find_air_route(state, air.home_tile, dst_tile);
        air.pos_sphere = state.tiles[air.home_tile].center;

        float arc = geodesic_dist(state.tiles[air.home_tile].center, state.tiles[dst_tile].center);
        float leg_rate = compute_air_flight_rate(arc, kCargoAirAngularSpeed, state.rules.air_flight_duration_mult);
        float cd_eff = kAirdropCooldown * clamp_val(state.rules.air_cooldown_mult, 0.25f, 3.0f);
        float cycle_t = std::max(1.0f, (2.0f / std::max(0.05f, leg_rate)) + cd_eff);
        BridgeKey key{air.owner, src_z->id, dst_z->id, false};
        auto& br = bridge_map[key];
        br.owner = air.owner;
        br.from_zone = src_z->id;
        br.to_zone = dst_z->id;
        br.from_tile = air.home_tile;
        br.to_tile = dst_tile;
        br.is_sea = false;
        br.metal_rate += kAirAirportCargoMetalPayload / cycle_t;
        br.energy_rate += kAirAirportCargoEnergyPayload / cycle_t;
        br.vehicle_count += 1;
    }

    // Real full-size CargoShip physical sea-route logistics (strictly over Water hexes, ZERO cooldown!)
    auto refund_ship_cargo = [&](NavalUnit& sh) {
        if (sh.cargo_metal + sh.cargo_energy <= 0.01f) return;
        SupplyZone* refund_z = nullptr;
        if (sh.home_tile >= 0 && sh.home_tile < static_cast<TileId>(state.tiles.size()) &&
            state.tiles[sh.home_tile].owner == sh.owner) {
            refund_z = state.find_zone(state.tiles[sh.home_tile].zone_id);
        }
        if (!refund_z) refund_z = state.richest_zone(sh.owner);
        if (refund_z) {
            refund_z->metal += sh.cargo_metal;
            refund_z->energy = std::min(refund_z->energy_cap, refund_z->energy + sh.cargo_energy);
        }
        sh.cargo_metal = 0.0f;
        sh.cargo_energy = 0.0f;
    };

    auto cancel_ship_route = [&](NavalUnit& sh) {
        refund_ship_cargo(sh);
        sh.logistics_active = false;
        sh.logistics_returning = false;
        sh.logistics_dest_port = kInvalidTile;
        sh.path.clear();
        sh.next_tile = kInvalidTile;
        sh.move_progress = 0.0f;
    };

    auto build_port_water_route = [&](TileId from_port, TileId to_port) -> std::vector<TileId> {
        std::vector<TileId> route;
        TileId w_start = find_adjacent_water_tile(state, from_port, to_port);
        if (w_start == kInvalidTile || state.tiles[w_start].biome != Biome::Water) return route;
        bool already_adj = false;
        std::vector<TileId> wpath = find_naval_path_to_coast(state, w_start, to_port, already_adj);
        if (!already_adj && wpath.empty()) return route;
        route.push_back(w_start);
        for (TileId wt : wpath) {
            if (wt >= 0 && wt < static_cast<TileId>(state.tiles.size()) &&
                state.tiles[wt].biome == Biome::Water) {
                route.push_back(wt);
            }
        }
        return route;
    };

    for (auto& ship : state.naval_units) {
        if (ship.type != NavalUnitType::CargoShip || ship.hp <= 0.0f) continue;
        // Skip ships performing a manual coastal supply drop
        if (ship.supply_drop_tile != kInvalidTile) continue;

        if (nation_zones[ship.owner].size() <= 1) {
            if (ship.logistics_active) cancel_ship_route(ship);
            continue;
        }
        if (ship.home_tile < 0 || ship.home_tile >= static_cast<TileId>(state.tiles.size()) ||
            state.tiles[ship.home_tile].owner != ship.owner ||
            !state.tiles[ship.home_tile].has_operational(BuildingType::Seaport)) {
            if (ship.logistics_active) cancel_ship_route(ship);
            continue;
        }
        if (ship.current_tile < 0 || ship.current_tile >= static_cast<TileId>(state.tiles.size()) ||
            state.tiles[ship.current_tile].biome != Biome::Water) {
            continue;
        }

        SupplyZone* src_z = state.find_zone(state.tiles[ship.home_tile].zone_id);
        if (!src_z || src_z->nation_id != ship.owner) {
            if (ship.logistics_active) cancel_ship_route(ship);
            continue;
        }

        if (ship.logistics_active) {
            if (ship.logistics_dest_port < 0 || ship.logistics_dest_port >= static_cast<TileId>(state.tiles.size()) ||
                state.tiles[ship.logistics_dest_port].owner != ship.owner ||
                !state.tiles[ship.logistics_dest_port].has_operational(BuildingType::Seaport)) {
                cancel_ship_route(ship);
                continue;
            }
            SupplyZone* dst_z = state.find_zone(state.tiles[ship.logistics_dest_port].zone_id);
            if (!dst_z || dst_z->nation_id != ship.owner || dst_z->id == src_z->id) {
                cancel_ship_route(ship);
                continue;
            }

            if (!ship.logistics_returning) {
                // Outbound leg carrying real cargo to destination Seaport
                bool adj_dst = (find_edge_index(state.tiles[ship.current_tile], ship.logistics_dest_port) >= 0);
                if (ship.path.empty() && adj_dst) {
                    if (ship.cargo_metal + ship.cargo_energy > 0.01f) {
                        float m_lim = std::max(dst_z->metal, dst_z->metal_cap);
                        dst_z->metal = std::min(m_lim, dst_z->metal + ship.cargo_metal);
                        float room = std::max(0.0f, dst_z->energy_cap - dst_z->energy);
                        dst_z->energy += std::min(ship.cargo_energy, room);
                        state.push_vfx(VfxType::SupplyDrop,
                                       state.tiles[ship.logistics_dest_port].center,
                                       state.tiles[ship.logistics_dest_port].center,
                                       Color4::from_hex(0x10B981), 1.0f);
                        ship.cargo_metal = 0.0f;
                        ship.cargo_energy = 0.0f;
                    }
                    // Immediately begin return trip to home port (NO cooldown!)
                    bool adj_home = (find_edge_index(state.tiles[ship.current_tile], ship.home_tile) >= 0);
                    if (adj_home) {
                        ship.logistics_returning = false;
                        ship.logistics_active = false;
                        ship.logistics_dest_port = kInvalidTile;
                    } else {
                        std::vector<TileId> back = find_naval_path_to_coast(state, ship.current_tile, ship.home_tile, adj_home);
                        if (adj_home || !back.empty()) {
                            ship.logistics_returning = true;
                            ship.path = std::move(back);
                            ship.next_tile = kInvalidTile;
                            ship.move_progress = 0.0f;
                        } else {
                            cancel_ship_route(ship);
                            continue;
                        }
                    }
                } else if (ship.path.empty()) {
                    bool already_adj = false;
                    std::vector<TileId> wpath = find_naval_path_to_coast(state, ship.current_tile, ship.logistics_dest_port, already_adj);
                    if (!already_adj && wpath.empty()) {
                        cancel_ship_route(ship);
                        continue;
                    }
                    ship.path = std::move(wpath);
                    ship.next_tile = kInvalidTile;
                    ship.move_progress = 0.0f;
                }
            } else {
                // Returning leg back to home Seaport
                bool adj_home = (find_edge_index(state.tiles[ship.current_tile], ship.home_tile) >= 0);
                if (ship.path.empty() && adj_home) {
                    ship.logistics_returning = false;
                    ship.logistics_active = false;
                    ship.logistics_dest_port = kInvalidTile;
                    // Fall straight through to immediately load next shipment (ZERO cooldown!)
                } else if (ship.path.empty()) {
                    bool already_adj = false;
                    std::vector<TileId> back = find_naval_path_to_coast(state, ship.current_tile, ship.home_tile, already_adj);
                    if (!already_adj && back.empty()) {
                        cancel_ship_route(ship);
                        continue;
                    }
                    ship.path = std::move(back);
                    ship.next_tile = kInvalidTile;
                    ship.move_progress = 0.0f;
                }
            }
        }

        // Idle CargoShip ready to pick up a full load immediately (ZERO cooldown!)
        if (!ship.logistics_active && ship.path.empty() && ship.supply_drop_tile == kInvalidTile) {
            auto [dst_z, dst_port] = find_best_recipient(ship.owner, src_z->id, ship.home_tile, true);
            if (dst_z && dst_port != kInvalidTile && dst_z->nation_id == ship.owner &&
                state.tiles[dst_port].owner == ship.owner &&
                (src_z->metal > dst_z->metal || dst_z->metal_net_rate < 0.0f ||
                 src_z->energy > dst_z->energy || dst_z->energy_prod_rate < dst_z->energy_upkeep_rate)) {
                bool adj_home = (find_edge_index(state.tiles[ship.current_tile], ship.home_tile) >= 0);
                if (!adj_home) {
                    bool back_adj = false;
                    std::vector<TileId> back = find_naval_path_to_coast(state, ship.current_tile, ship.home_tile, back_adj);
                    if (!back.empty()) {
                        ship.logistics_active = true;
                        ship.logistics_returning = true;
                        ship.logistics_dest_port = dst_port;
                        ship.path = std::move(back);
                        ship.next_tile = kInvalidTile;
                        ship.move_progress = 0.0f;
                    }
                } else {
                    float send_m = 0.0f;
                    if (dst_z->metal < src_z->metal || dst_z->metal_net_rate < 0.0f) {
                        send_m = std::min(kSeaShipCargoMetal, std::max(0.0f, src_z->metal - 8.0f));
                    }
                    float send_e = 0.0f;
                    if (dst_z->energy < src_z->energy || dst_z->energy_prod_rate < dst_z->energy_upkeep_rate) {
                        float room = std::max(0.0f, dst_z->energy_cap - dst_z->energy);
                        send_e = std::min({kSeaShipCargoEnergy, std::max(0.0f, src_z->energy - 10.0f), room});
                    }
                    if (send_m + send_e >= 5.0f) {
                        bool already_adj = false;
                        std::vector<TileId> wpath = find_naval_path_to_coast(state, ship.current_tile, dst_port, already_adj);
                        if (already_adj) {
                            src_z->metal -= send_m;
                            src_z->energy -= send_e;
                            float m_lim = std::max(dst_z->metal, dst_z->metal_cap);
                            dst_z->metal = std::min(m_lim, dst_z->metal + send_m);
                            dst_z->energy = std::min(dst_z->energy_cap, dst_z->energy + send_e);
                            state.push_vfx(VfxType::SupplyDrop,
                                           state.tiles[dst_port].center,
                                           state.tiles[dst_port].center,
                                           Color4::from_hex(0x10B981), 0.9f);
                            ship.logistics_active = true;
                            ship.logistics_returning = false;
                            ship.logistics_dest_port = dst_port;
                        } else if (!wpath.empty()) {
                            src_z->metal -= send_m;
                            src_z->energy -= send_e;
                            ship.cargo_metal = send_m;
                            ship.cargo_energy = send_e;
                            ship.logistics_active = true;
                            ship.logistics_returning = false;
                            ship.logistics_dest_port = dst_port;
                            ship.path = std::move(wpath);
                            ship.next_tile = kInvalidTile;
                            ship.move_progress = 0.0f;
                        }
                    }
                }
            }
        }

        // Record LogisticsBridge for HUD statistics & dashed water-hex route visualization
        if (ship.logistics_active && ship.logistics_dest_port >= 0 &&
            ship.logistics_dest_port < static_cast<TileId>(state.tiles.size())) {
            SupplyZone* dst_z = state.find_zone(state.tiles[ship.logistics_dest_port].zone_id);
            if (dst_z && dst_z->id != src_z->id) {
                std::vector<TileId> water_route = build_port_water_route(ship.home_tile, ship.logistics_dest_port);
                if (!water_route.empty()) {
                    float est_roundtrip = std::max(4.0f, static_cast<float>(water_route.size()) * 2.0f / 1.05f);
                    float m_rate = kSeaShipCargoMetal / est_roundtrip;
                    float e_rate = kSeaShipCargoEnergy / est_roundtrip;
                    src_z->inbound_metal_rate -= m_rate;
                    dst_z->inbound_metal_rate += m_rate;
                    src_z->inbound_energy_rate -= e_rate;
                    dst_z->inbound_energy_rate += e_rate;

                    BridgeKey key{ship.owner, src_z->id, dst_z->id, true};
                    auto& br = bridge_map[key];
                    br.owner = ship.owner;
                    br.from_zone = src_z->id;
                    br.to_zone = dst_z->id;
                    br.from_tile = ship.home_tile;
                    br.to_tile = ship.logistics_dest_port;
                    br.is_sea = true;
                    br.metal_rate += m_rate;
                    br.energy_rate += e_rate;
                    br.vehicle_count += 1;
                    br.route_tiles = std::move(water_route);
                }
            }
        }
    }

    state.logistics_bridges.reserve(bridge_map.size());
    for (auto& [_, br] : bridge_map) {
        state.logistics_bridges.push_back(br);
    }
}

} // namespace ch
