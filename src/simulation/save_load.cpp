#include "simulation/save_load.hpp"
#include "simulation/combat.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace ch {

namespace {

constexpr char kCollexMagic[6] = {'C', 'O', 'L', 'L', 'E', 'X'};
constexpr char kScenarioMagic[6] = {'C', 'H', 'M', 'A', 'P', '1'};

void write_scen_meta(ByteWriter& w, const ScenarioFileMeta& m) {
    w.str(m.name);
    w.str(m.author);
    w.str(m.description);
    w.str(m.timestamp);
    w.i32(m.freq_n);
    w.i32(m.tile_count);
    w.i32(m.nation_count);
}

bool read_scen_meta(ByteReader& r, ScenarioFileMeta& m) {
    m.name = r.str();
    m.author = r.str();
    m.description = r.str();
    m.timestamp = r.str();
    m.freq_n = r.i32();
    m.tile_count = r.i32();
    m.nation_count = r.i32();
    return r.ok();
}

std::filesystem::path to_fs_path(const std::string& utf8) {
#ifdef _WIN32
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
#else
    return std::filesystem::path(utf8);
#endif
}

std::string from_fs_path(const std::filesystem::path& p) {
#ifdef _WIN32
    auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
    return p.string();
#endif
}

std::string current_timestamp_str() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &tt);
#else
    localtime_r(&tt, &tm_buf);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return buf;
}

void write_meta(ByteWriter& w, const SaveFileMeta& m) {
    w.str(m.save_name);
    w.str(m.timestamp);
    w.str(m.nation_name);
    w.color4(m.nation_color);
    w.u16(m.player_nation);
    w.u8(static_cast<uint8_t>(m.difficulty));
    w.i32(m.freq_n);
    w.f32(m.sim_time);
}

bool read_meta(ByteReader& r, SaveFileMeta& m) {
    m.save_name = r.str();
    m.timestamp = r.str();
    m.nation_name = r.str();
    m.nation_color = r.color4();
    m.player_nation = r.u16();
    m.difficulty = static_cast<AiDifficulty>(r.u8());
    m.freq_n = r.i32();
    m.sim_time = r.f32();
    return r.ok();
}

} // namespace

void write_full_state(ByteWriter& w, const GameState& st) {
    w.u64(st.seed);
    w.i32(st.freq_n);
    w.f32(st.sim_time);
    w.u64(st.tick_count);
    w.u8(static_cast<uint8_t>(st.difficulty));
    w.f32(st.avg_tile_radius);
    w.u8(st.game_over ? 1 : 0);
    w.u16(st.winner_id);

    w.u32(st.next_zone_id);
    w.u32(st.next_div_id);
    w.u32(st.next_air_id);
    w.u32(st.next_naval_id);
    w.u32(st.next_missile_id);
    w.u32(st.next_vfx_id);

    uint64_t rng_s[4]{};
    st.rng.get_state(rng_s);
    for (int i = 0; i < 4; ++i) w.u64(rng_s[i]);

    // Tiles (full geometry + dynamic state + 3 slots)
    w.u32(static_cast<uint32_t>(st.tiles.size()));
    for (const auto& t : st.tiles) {
        w.i32(t.id);
        w.vec3(t.center);
        w.u8(static_cast<uint8_t>(t.corners.size()));
        for (const auto& c : t.corners) w.vec3(c);
        w.u8(static_cast<uint8_t>(t.neighbors.size()));
        for (TileId nb : t.neighbors) w.i32(nb);
        w.u8((t.is_pentagon ? 1 : 0) | (t.is_coastal ? 2 : 0));
        w.u8(static_cast<uint8_t>(t.biome));
        w.f32(t.elevation);
        w.u8(0); // Legacy river_mask slot preserved for binary format compatibility.

        w.u16(t.owner);
        w.u32(t.zone_id);
        w.u16(t.capturing_nation);
        w.f32(t.capture_progress);
        w.f32(t.stabilization_timer);
        w.f32(t.scorch_timer);
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& sl = t.slots[s];
            w.u8(static_cast<uint8_t>(sl.type));
            w.f32(sl.build_progress);
            w.u8(sl.operational ? 1 : 0);
            w.f32(sl.prod_timer);
            w.i32(sl.queue_count);
            w.i32(sl.warhead_count);
            w.f32(sl.aa_cooldown);
        }
    }

    // Legacy river segments slot kept empty for binary format compatibility.
    w.u32(0);

    // Nations
    w.u16(static_cast<uint16_t>(st.nations.size()));
    for (const auto& n : st.nations) {
        w.u16(n.id);
        w.str(n.name);
        w.color4(n.color);
        w.u8((n.is_human() ? 1 : 0) | (n.alive ? 2 : 0));
        w.i32(n.capital_tile);
        w.f32(n.total_raw_rate);
        w.f32(n.total_factory_cap);
        w.f32(n.total_metal_rate);
        w.f32(n.total_metal);
        w.f32(n.total_energy);
        w.f32(n.total_energy_prod);
        w.f32(n.total_energy_upkeep);
        w.i32(n.tile_count);
        w.i32(n.zone_count);
        w.i32(n.division_count);
        w.f32(n.total_light);
        w.f32(n.total_heavy);
    }

    // Supply zones
    w.u32(static_cast<uint32_t>(st.zones.size()));
    for (const auto& z : st.zones) {
        w.u32(z.id);
        w.u16(z.nation_id);
        w.u32(static_cast<uint32_t>(z.tiles.size()));
        for (TileId tid : z.tiles) w.i32(tid);
        w.f32(z.metal);
        w.f32(z.energy);
        w.f32(z.energy_cap);
        w.f32(z.raw_extracted_rate);
        w.f32(z.factory_cap_rate);
        w.f32(z.metal_net_rate);
        w.f32(z.energy_prod_rate);
        w.f32(z.energy_upkeep_rate);
        w.f32(z.energy_efficiency);
        w.f32(z.inbound_metal_rate);
        w.f32(z.inbound_energy_rate);
        w.u8((z.is_isolated ? 1 : 0) | (z.has_airport ? 2 : 0) | (z.has_seaport ? 4 : 0));
    }

    // Divisions
    w.u32(static_cast<uint32_t>(st.divisions.size()));
    for (const auto& d : st.divisions) {
        w.u32(d.id);
        w.u16(d.owner);
        w.i32(d.tile);
        w.f32(d.light_count);
        w.f32(d.heavy_count);
        w.i32(d.next_tile);
        w.f32(d.move_progress);
        w.u32(d.merge_target_id);
        w.u8((d.in_combat ? 1 : 0) | (d.is_encircled ? 2 : 0) | (d.embarked ? 4 : 0) | (d.waiting_capture ? 8 : 0));
        w.u16(static_cast<uint16_t>(d.path.size()));
        for (TileId pt : d.path) w.i32(pt);
        w.u16(static_cast<uint16_t>(d.waypoints.size()));
        for (TileId wt : d.waypoints) w.i32(wt);
    }

    // Air units
    w.u32(static_cast<uint32_t>(st.air_units.size()));
    for (const auto& a : st.air_units) {
        w.u32(a.id);
        w.u16(a.owner);
        w.u8(static_cast<uint8_t>(a.type));
        w.i32(a.home_tile);
        w.i32(a.home_slot);
        w.u8(static_cast<uint8_t>(a.state));
        w.i32(a.target_tile);
        w.i32(a.dest_airport_tile);
        w.vec3(a.pos_sphere);
        w.f32(a.flight_t);
        w.f32(a.cooldown);
        w.u32(a.embarked_div_id);
        w.i32(a.last_aa_check_idx);
        w.u16(static_cast<uint16_t>(a.route_tiles.size()));
        for (TileId rt : a.route_tiles) w.i32(rt);
    }

    // Naval units
    w.u32(static_cast<uint32_t>(st.naval_units.size()));
    for (const auto& s : st.naval_units) {
        w.u32(s.id);
        w.u16(s.owner);
        w.u8(static_cast<uint8_t>(s.type));
        w.i32(s.home_tile);
        w.i32(s.home_slot);
        w.i32(s.current_tile);
        w.i32(s.next_tile);
        w.f32(s.move_progress);
        w.f32(s.hp);
        w.f32(s.max_hp);
        w.f32(s.attack_cd);
        w.u8(s.logistics_active ? 1 : 0);
        w.i32(s.logistics_dest_port);
        w.u32(s.embarked_div_id);
        w.i32(s.disembark_target_tile);
        w.u16(static_cast<uint16_t>(s.path.size()));
        for (TileId pt : s.path) w.i32(pt);
    }

    // Nuclear missiles
    w.u32(static_cast<uint32_t>(st.missiles.size()));
    for (const auto& m : st.missiles) {
        w.u32(m.id);
        w.u16(m.owner);
        w.i32(m.launch_tile);
        w.i32(m.target_tile);
        w.f32(m.progress);
        w.f32(m.speed);
        w.u8(m.intercepted ? 1 : 0);
        w.i32(m.last_aa_check_idx);
        w.u16(static_cast<uint16_t>(m.path_tiles.size()));
        for (TileId pt : m.path_tiles) w.i32(pt);
    }

    // Logistics bridges
    w.u32(static_cast<uint32_t>(st.logistics_bridges.size()));
    for (const auto& b : st.logistics_bridges) {
        w.u16(b.owner);
        w.u32(b.from_zone);
        w.u32(b.to_zone);
        w.i32(b.from_tile);
        w.i32(b.to_tile);
        w.u8(b.is_sea ? 1 : 0);
        w.f32(b.metal_rate);
        w.f32(b.energy_rate);
        w.i32(b.vehicle_count);
    }

    // Full diplomacy state
    st.diplomacy.write_to(w);

    // Schema v3 additions: World Constructor parameters, silo cooldowns, explicit controller ownership
    w.f32(st.water_fraction);
    w.f32(st.highland_fraction);
    w.f32(st.neutral_fraction);
    w.u8(static_cast<uint8_t>(st.economy_richness));
    w.str(st.seed_text);
    for (const auto& t : st.tiles) {
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            w.f32(t.slots[s].nuke_cooldown);
        }
    }
    for (const auto& n : st.nations) {
        w.u8(static_cast<uint8_t>(n.controller));
        w.u32(n.controller_peer_id);
        w.u8(n.disconnected_human ? 1 : 0);
    }

    // Schema v4 additions: Scenario metadata, global rules, tile deposits, nation presets
    w.str(st.scenario_meta.name);
    w.str(st.scenario_meta.author);
    w.str(st.scenario_meta.description);
    w.u8(st.scenario_meta.is_scenario ? 1 : 0);
    w.f32(st.rules.economy_output_mult);
    w.f32(st.rules.economy_cost_mult);
    w.f32(st.rules.capture_speed_mult);
    w.f32(st.rules.ai_speed_mult);
    w.u8(st.rules.nukes_enabled ? 1 : 0);
    for (const auto& t : st.tiles) {
        w.u8(static_cast<uint8_t>(t.deposit));
    }
    for (const auto& n : st.nations) {
        w.u8(n.playable ? 1 : 0);
        w.u8(static_cast<uint8_t>(n.ai_personality));
        w.f32(n.start_metal);
        w.f32(n.start_energy);
    }

    // Schema v5 additions: CargoPlane manual airdrop payload
    for (const auto& a : st.air_units) {
        w.f32(a.cargo_metal);
        w.f32(a.cargo_energy);
    }

    // Schema v6 additions: Naval supply drop, sea route hexes, stats history & action history
    for (const auto& sh : st.naval_units) {
        w.f32(sh.cargo_metal);
        w.f32(sh.cargo_energy);
        w.i32(sh.supply_drop_tile);
        w.f32(sh.supply_drop_cooldown);
    }
    for (const auto& b : st.logistics_bridges) {
        uint16_t rlen = static_cast<uint16_t>(std::min<size_t>(b.route_tiles.size(), 256));
        w.u16(rlen);
        for (uint16_t i = 0; i < rlen; ++i) w.i32(b.route_tiles[i]);
    }
    w.f32(st.next_stats_sample_time);
    uint16_t sh_cnt = static_cast<uint16_t>(std::min<size_t>(st.stats_history.size(), 240));
    w.u16(sh_cnt);
    for (uint16_t i = 0; i < sh_cnt; ++i) {
        const auto& s = st.stats_history[i];
        w.f32(s.sim_time);
        uint16_t np = static_cast<uint16_t>(std::min<size_t>(s.nations.size(), 64));
        w.u16(np);
        for (uint16_t k = 0; k < np; ++k) {
            const auto& pt = s.nations[k];
            w.u16(pt.nation_id);
            w.i32(pt.tile_count);
            w.f32(pt.army_power);
            w.f32(pt.metal_rate);
            w.f32(pt.energy_net);
            w.f32(pt.total_metal);
        }
    }
    uint16_t ah_cnt = static_cast<uint16_t>(std::min<size_t>(st.action_history.size(), 200));
    w.u16(ah_cnt);
    for (uint16_t i = 0; i < ah_cnt; ++i) {
        const auto& ev = st.action_history[i];
        w.f32(ev.sim_time);
        w.u8(static_cast<uint8_t>(ev.category));
        w.u16(ev.nation_id);
        w.str(ev.text);
    }

    // Schema v7 additions: reputation/infamy model, NAP anti-spam cooldowns, freighter return leg
    for (const auto& n : st.nations) {
        w.f32(n.infamy);
    }
    for (const auto& dp : st.diplomacy.pairs) {
        w.f32(dp.trust);
        w.f32(dp.grievance);
        w.f32(dp.tribute_opinion);
        w.f32(dp.nap_cooldown);
        w.f32(dp.proposal_cooldown);
    }
    for (const auto& sh : st.naval_units) {
        w.u8(sh.logistics_returning ? 1 : 0);
    }

    // Schema v8 additions: extended session settings rules
    w.u16(st.rules.disabled_buildings_mask);
    w.f32(st.rules.doomstack_penalty_mult);
    w.f32(st.rules.energy_deficit_penalty_mult);
    w.f32(st.rules.air_flight_duration_mult);
    w.f32(st.rules.air_cooldown_mult);
    w.f32(st.rules.stabilization_cd_mult);
    w.f32(st.rules.wall_defense_mult);
    w.f32(st.rules.nap_duration_sec);
    w.f32(st.rules.match_time_limit_sec);

    // Schema v9 additions: disabled mechanics mask + custom mod building IDs
    w.u32(st.rules.disabled_mechanics_mask);
    for (int i = 0; i < 6; ++i) {
        w.str(st.custom_buildings[static_cast<size_t>(i)].active
                  ? st.custom_buildings[static_cast<size_t>(i)].id
                  : std::string{});
    }

    // Schema v10 additions: territorial proposal tiles + sparse capture contributions
    for (const auto& pr : st.diplomacy.proposals) {
        uint16_t tcnt = static_cast<uint16_t>(std::min<size_t>(pr.tiles.size(), 128));
        w.u16(tcnt);
        for (uint16_t i = 0; i < tcnt; ++i) w.i32(pr.tiles[i]);
    }
    std::vector<TileId> contrib_tiles;
    for (const auto& t : st.tiles) {
        if (!t.capture_contributions.empty()) contrib_tiles.push_back(t.id);
    }
    w.u32(static_cast<uint32_t>(contrib_tiles.size()));
    for (TileId tid : contrib_tiles) {
        const auto& cc = st.tiles[tid].capture_contributions;
        w.i32(tid);
        uint8_t cnt = static_cast<uint8_t>(std::min<size_t>(cc.size(), 64));
        w.u8(cnt);
        for (uint8_t k = 0; k < cnt; ++k) {
            w.u16(cc[k].nation);
            w.f32(cc[k].amount);
        }
    }

    // Schema v11 additions: expanded world generator parameters
    w.f32(st.continent_scale);
    w.f32(st.polar_ocean_bias);
    w.f32(0.0f); // Legacy river_density slot preserved for v11 compatibility.
    w.f32(st.deposit_richness_bias);

    // Schema v12 additions: metal caps, water slot owners, multi-planet state, mod storage, custom units & transits
    for (const auto& z : st.zones) {
        w.f32(z.metal_cap);
    }
    struct SlotOwnerEntry { TileId tile; uint8_t slot; NationId owner; };
    std::vector<SlotOwnerEntry> slot_owners;
    for (const auto& t : st.tiles) {
        for (uint8_t s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].slot_owner != kNeutralNation) {
                slot_owners.push_back({t.id, s, t.slots[s].slot_owner});
            }
        }
    }
    w.u32(static_cast<uint32_t>(slot_owners.size()));
    for (const auto& so : slot_owners) {
        w.i32(so.tile);
        w.u8(so.slot);
        w.u16(so.owner);
    }
    w.str(st.active_planet_id);
    w.str(st.active_planet_name);
    w.color4(st.active_planet_surface_tint);
    w.color4(st.active_planet_atmo_tint);
    w.u32(st.next_custom_unit_id);
    w.u32(st.next_transit_id);

    uint16_t ms_cnt = static_cast<uint16_t>(std::min<size_t>(st.mod_storage.size(), 512));
    w.u16(ms_cnt);
    uint16_t ms_written = 0;
    for (const auto& kv : st.mod_storage) {
        if (ms_written >= ms_cnt) break;
        w.str(kv.first);
        w.str(kv.second);
        ++ms_written;
    }

    uint16_t cu_cnt = static_cast<uint16_t>(std::min<size_t>(st.custom_units.size(), 256));
    w.u16(cu_cnt);
    for (uint16_t i = 0; i < cu_cnt; ++i) {
        const auto& u = st.custom_units[i];
        w.u32(u.id);
        w.str(u.type_id);
        w.u16(u.owner);
        w.str(u.planet_id);
        w.i32(u.tile);
        w.i32(u.target_tile);
        w.vec3(u.pos_sphere);
        w.f32(u.move_t);
        w.f32(u.hp);
        w.f32(u.max_hp);
        w.f32(u.attack_cd);
        w.f32(u.cargo_metal);
        w.f32(u.cargo_energy);
        w.f32(u.cargo_light);
        w.f32(u.cargo_heavy);
        w.str(u.custom_tag);
    }

    uint16_t tr_cnt = static_cast<uint16_t>(std::min<size_t>(st.transits.size(), 128));
    w.u16(tr_cnt);
    for (uint16_t i = 0; i < tr_cnt; ++i) {
        const auto& tr = st.transits[i];
        w.u32(tr.id);
        w.str(tr.from_planet);
        w.str(tr.to_planet);
        w.u16(tr.owner);
        w.str(tr.unit_type_id);
        w.str(tr.label);
        w.f32(tr.light_count);
        w.f32(tr.heavy_count);
        w.f32(tr.cargo_metal);
        w.f32(tr.cargo_energy);
        w.i32(tr.target_tile);
        w.f32(tr.elapsed);
        w.f32(tr.duration);
    }

    uint8_t ep_cnt = static_cast<uint8_t>(std::min<size_t>(st.extra_planets.size(), 8));
    w.u8(ep_cnt);
    for (uint8_t pi = 0; pi < ep_cnt; ++pi) {
        const auto& pl = st.extra_planets[pi];
        w.str(pl.id);
        w.str(pl.name);
        w.str(pl.description);
        w.color4(pl.atmosphere_tint);
        w.color4(pl.surface_tint);
        w.i32(pl.freq_n);
        w.f32(pl.avg_tile_radius);
        w.u32(static_cast<uint32_t>(pl.tiles.size()));
        for (const auto& t : pl.tiles) {
            w.i32(t.id);
            w.vec3(t.center);
            w.u8(static_cast<uint8_t>(t.corners.size()));
            for (const auto& c : t.corners) w.vec3(c);
            w.u8(static_cast<uint8_t>(t.neighbors.size()));
            for (TileId nb : t.neighbors) w.i32(nb);
            w.u8((t.is_pentagon ? 1 : 0) | (t.is_coastal ? 2 : 0));
            w.u8(static_cast<uint8_t>(t.biome));
            w.u8(static_cast<uint8_t>(t.deposit));
            w.f32(t.elevation);
            w.u16(t.owner);
            w.u32(t.zone_id);
            for (int s = 0; s < kMaxBuildingSlots; ++s) {
                const auto& sl = t.slots[s];
                w.u8(static_cast<uint8_t>(sl.type));
                w.u16(sl.slot_owner);
                w.f32(sl.build_progress);
                w.u8(sl.operational ? 1 : 0);
            }
        }
        w.u32(static_cast<uint32_t>(pl.zones.size()));
        for (const auto& z : pl.zones) {
            w.u32(z.id);
            w.u16(z.nation_id);
            w.f32(z.metal);
            w.f32(z.metal_cap);
            w.f32(z.energy);
            w.f32(z.energy_cap);
        }
        w.u32(static_cast<uint32_t>(pl.divisions.size()));
        for (const auto& d : pl.divisions) {
            w.u32(d.id);
            w.u16(d.owner);
            w.i32(d.tile);
            w.f32(d.light_count);
            w.f32(d.heavy_count);
        }
    }

    // Schema v13+: stable per-nation zone local_index, sparse auto-prod slot settings & obligations
    w.u32(static_cast<uint32_t>(st.zones.size()));
    for (const auto& z : st.zones) {
        w.u32(z.id);
        w.u16(z.local_index);
    }
    std::vector<std::pair<TileId, int>> ap_slots;
    for (const auto& t : st.tiles) {
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& sl = t.slots[s];
            if (sl.auto_produce || sl.auto_unit_type != 0 || sl.auto_limit != 0 || sl.auto_metal_reserve > 0.0f) {
                ap_slots.emplace_back(t.id, s);
            }
        }
    }
    w.u32(static_cast<uint32_t>(ap_slots.size()));
    for (const auto& [tid, s] : ap_slots) {
        const auto& sl = st.tiles[static_cast<size_t>(tid)].slots[s];
        w.i32(tid);
        w.u8(static_cast<uint8_t>(s));
        w.u8(sl.auto_produce ? 1 : 0);
        w.u8(sl.auto_unit_type);
        w.u8(sl.auto_limit);
        w.f32(sl.auto_metal_reserve);
    }
    w.u32(st.diplomacy.next_obligation_id);
    uint32_t ob_cnt = static_cast<uint32_t>(std::min<size_t>(st.diplomacy.obligations.size(), 128));
    w.u32(ob_cnt);
    for (uint32_t i = 0; i < ob_cnt; ++i) {
        const auto& ob = st.diplomacy.obligations[i];
        w.u32(ob.id);
        w.u16(ob.from);
        w.u16(ob.to);
        w.f32(ob.metal);
        w.f32(ob.energy);
        w.f32(ob.time_remaining);
        w.f32(ob.total_time);
        w.u8(ob.from_ultimatum ? 1 : 0);
        w.str(ob.label);
    }

    // Schema v14+: nation textures, active looping audio cues, and shared mod storage
    uint16_t tex_cnt = 0;
    for (const auto& n : st.nations) {
        if (!n.texture_id.empty() || n.texture_mode != 0) ++tex_cnt;
    }
    w.u16(tex_cnt);
    for (const auto& n : st.nations) {
        if (n.texture_id.empty() && n.texture_mode == 0) continue;
        w.u16(n.id);
        w.str(n.texture_id.substr(0, 64));
        w.u8(n.texture_mode == 1 ? 1 : 0);
    }
    uint8_t ls_cnt = static_cast<uint8_t>(std::min<size_t>(st.active_loop_sounds.size(), 16));
    w.u8(ls_cnt);
    for (uint8_t i = 0; i < ls_cnt; ++i) {
        w.str(st.active_loop_sounds[i].cue.substr(0, 64));
        w.f32(clamp_val(st.active_loop_sounds[i].gain, 0.0f, 2.0f));
    }
    uint16_t kv_cnt = static_cast<uint16_t>(std::min<size_t>(st.shared_mod_storage.size(), 64));
    w.u16(kv_cnt);
    uint16_t kv_written = 0;
    for (const auto& [k, v] : st.shared_mod_storage) {
        if (kv_written >= kv_cnt) break;
        w.str(k.substr(0, 64));
        w.str(v.substr(0, 512));
        ++kv_written;
    }

    // Schema v15+: sparse per-tile recruitment pool/queues & war declaration alerts
    std::vector<TileId> rec_tiles;
    for (const auto& t : st.tiles) {
        if (t.recruit_pool < kTileRecruitPoolMax - 0.01f ||
            t.recruit_queue_light > 0 || t.recruit_queue_heavy > 0 || t.recruit_active_type != 0) {
            rec_tiles.push_back(t.id);
        }
    }
    w.u32(static_cast<uint32_t>(rec_tiles.size()));
    for (TileId tid : rec_tiles) {
        const auto& t = st.tiles[static_cast<size_t>(tid)];
        w.i32(tid);
        w.f32(t.recruit_pool);
        w.u8(t.recruit_queue_light);
        w.u8(t.recruit_queue_heavy);
        w.u8(t.recruit_active_type);
        w.f32(t.recruit_timer);
    }
    w.u32(st.diplomacy.next_war_alert_id);
    uint8_t wa_cnt = static_cast<uint8_t>(std::min<size_t>(st.diplomacy.war_alerts.size(), 32));
    w.u8(wa_cnt);
    for (uint8_t i = 0; i < wa_cnt; ++i) {
        const auto& wa = st.diplomacy.war_alerts[i];
        w.u32(wa.id);
        w.u16(wa.aggressor);
        w.u16(wa.defender);
        w.f32(wa.time_remaining);
        w.f32(wa.total_time);
    }

    // Schema v16+: ordered concurrent FIFO recruitment queue
    w.u32(st.next_recruit_order_id);
    uint16_t ro_cnt = static_cast<uint16_t>(std::min<size_t>(st.recruit_orders.size(), 512));
    w.u16(ro_cnt);
    for (uint16_t i = 0; i < ro_cnt; ++i) {
        const auto& o = st.recruit_orders[i];
        w.u32(o.id);
        w.u16(o.owner);
        w.i32(o.tile);
        w.u8((o.is_heavy ? 1 : 0) | (o.active ? 2 : 0));
        w.f32(o.progress_timer);
    }

    // Schema v17+: Modding Engine v3 (disabled systems, custom resources, dynamic buildings, mod data, replicated state)
    w.u32(st.disabled_sim_systems);
    uint8_t cr_cnt = static_cast<uint8_t>(std::min<size_t>(st.custom_resource_defs.size(), 32));
    w.u8(cr_cnt);
    for (uint8_t i = 0; i < cr_cnt; ++i) {
        const auto& r = st.custom_resource_defs[i];
        w.str(r.id);
        w.str(r.name);
        w.str(r.short_code);
        w.color4(r.color);
        w.f32(r.start_amount);
        w.f32(r.max_cap);
        w.f32(r.base_rate);
        w.u8(r.show_in_hud ? 1 : 0);
    }
    uint16_t ncr_n = static_cast<uint16_t>(std::min<size_t>(st.nation_custom_resources.size(), 128));
    w.u16(ncr_n);
    uint16_t ncr_written = 0;
    for (const auto& [nid, rmap] : st.nation_custom_resources) {
        if (ncr_written++ >= ncr_n) break;
        w.u16(nid);
        uint8_t r_cnt = static_cast<uint8_t>(std::min<size_t>(rmap.size(), 32));
        w.u8(r_cnt);
        uint8_t rw = 0;
        for (const auto& [rid, val] : rmap) {
            if (rw++ >= r_cnt) break;
            w.str(rid);
            w.f32(val);
        }
    }
    uint8_t db_cnt = static_cast<uint8_t>(std::min<size_t>(st.dynamic_buildings.size(), 64));
    w.u8(db_cnt);
    for (uint8_t i = 0; i < db_cnt; ++i) {
        const auto& b = st.dynamic_buildings[i];
        w.str(b.id);
        w.str(b.name);
        w.str(b.short_code);
        w.str(b.desc);
        w.f32(b.metal_cost);
        w.f32(b.build_time);
        w.f32(b.energy_upkeep);
        w.f32(b.energy_prod);
        w.f32(b.raw_output);
        w.f32(b.factory_cap);
        w.f32(b.wall_defense);
        w.u8((b.requires_coastal ? 1 : 0) | (b.water_only ? 2 : 0));
        w.color4(b.miniature_color);
        w.str(b.miniature_shape);
        w.str(b.icon_texture);
        uint8_t rc_n = static_cast<uint8_t>(std::min<size_t>(b.resource_costs.size(), 16));
        w.u8(rc_n);
        uint8_t rc_w = 0;
        for (const auto& [rid, amt] : b.resource_costs) {
            if (rc_w++ >= rc_n) break;
            w.str(rid);
            w.f32(amt);
        }
        uint8_t rr_n = static_cast<uint8_t>(std::min<size_t>(b.resource_rates.size(), 16));
        w.u8(rr_n);
        uint8_t rr_w = 0;
        for (const auto& [rid, amt] : b.resource_rates) {
            if (rr_w++ >= rr_n) break;
            w.str(rid);
            w.f32(amt);
        }
    }
    std::vector<std::tuple<TileId, uint8_t, std::string>> dyn_slots;
    for (const auto& t : st.tiles) {
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (is_dynamic_building(t.slots[s].type) && !t.slots[s].custom_id.empty()) {
                dyn_slots.emplace_back(t.id, static_cast<uint8_t>(s), t.slots[s].custom_id);
            }
        }
    }
    uint32_t ds_cnt = static_cast<uint32_t>(std::min<size_t>(dyn_slots.size(), 10000));
    w.u32(ds_cnt);
    for (uint32_t i = 0; i < ds_cnt; ++i) {
        w.i32(std::get<0>(dyn_slots[i]));
        w.u8(std::get<1>(dyn_slots[i]));
        w.str(std::get<2>(dyn_slots[i]));
    }
    uint32_t td_cnt = static_cast<uint32_t>(std::min<size_t>(st.tile_mod_data.size(), 4096));
    w.u32(td_cnt);
    uint32_t td_w = 0;
    for (const auto& [tid, kv] : st.tile_mod_data) {
        if (td_w++ >= td_cnt) break;
        w.i32(tid);
        uint16_t kvn = static_cast<uint16_t>(std::min<size_t>(kv.size(), 32));
        w.u16(kvn);
        uint16_t kvw = 0;
        for (const auto& [k, v] : kv) {
            if (kvw++ >= kvn) break;
            w.str(k);
            w.str(v);
        }
    }
    uint16_t nd_cnt = static_cast<uint16_t>(std::min<size_t>(st.nation_mod_data.size(), 128));
    w.u16(nd_cnt);
    uint16_t nd_w = 0;
    for (const auto& [nid, kv] : st.nation_mod_data) {
        if (nd_w++ >= nd_cnt) break;
        w.u16(nid);
        uint16_t kvn = static_cast<uint16_t>(std::min<size_t>(kv.size(), 64));
        w.u16(kvn);
        uint16_t kvw = 0;
        for (const auto& [k, v] : kv) {
            if (kvw++ >= kvn) break;
            w.str(k);
            w.str(v);
        }
    }
    w.u32(st.replicated_state_rev);
    uint16_t rep_cnt = static_cast<uint16_t>(std::min<size_t>(st.replicated_mod_state.size(), 1024));
    w.u16(rep_cnt);
    uint16_t rep_w = 0;
    for (const auto& [k, ent] : st.replicated_mod_state) {
        if (rep_w++ >= rep_cnt) break;
        w.str(k);
        w.str(ent.value);
        w.u32(ent.rev);
        w.u16(ent.visibility_nation);
    }
}

uint64_t compute_world_sync_hash(const GameState& st) {
    uint64_t h = 14695981039346656037ULL;
    auto mix_u64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >> (i * 8)) & 0xFFULL;
            h *= 1099511628211ULL;
        }
    };
    auto mix_str = [&](const std::string& s) {
        mix_u64(static_cast<uint64_t>(s.size()));
        for (unsigned char c : s) {
            h ^= static_cast<uint64_t>(c);
            h *= 1099511628211ULL;
        }
    };
    mix_u64(static_cast<uint64_t>(st.freq_n));
    mix_u64(st.seed);
    mix_u64(static_cast<uint64_t>(st.tiles.size()));
    mix_u64(st.scenario_meta.is_scenario ? 1ULL : 0ULL);
    mix_str(st.scenario_meta.name);
    for (const auto& t : st.tiles) {
        mix_u64(static_cast<uint64_t>(static_cast<uint32_t>(t.id)));
        mix_u64(static_cast<uint64_t>(t.biome));
        mix_u64(static_cast<uint64_t>(t.deposit));
        mix_u64(t.is_coastal ? 1ULL : 0ULL);
        mix_u64(static_cast<uint64_t>(t.owner));
        mix_u64(static_cast<uint64_t>(static_cast<int32_t>(t.elevation * 1000.0f)));
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& sl = t.slots[s];
            mix_u64(static_cast<uint64_t>(sl.type));
            mix_u64(sl.operational ? 1ULL : 0ULL);
            mix_u64(static_cast<uint64_t>(sl.warhead_count));
            mix_u64(static_cast<uint64_t>(sl.slot_owner));
        }
    }
    mix_u64(static_cast<uint64_t>(st.nations.size()));
    for (const auto& n : st.nations) {
        mix_u64(static_cast<uint64_t>(n.id));
        mix_u64(n.playable ? 1ULL : 0ULL);
        mix_u64(n.alive ? 1ULL : 0ULL);
        mix_u64(static_cast<uint64_t>(static_cast<uint32_t>(n.capital_tile)));
        mix_u64(static_cast<uint64_t>(static_cast<int32_t>(n.start_metal * 10.0f)));
        mix_u64(static_cast<uint64_t>(static_cast<int32_t>(n.start_energy * 10.0f)));
        mix_u64(static_cast<uint64_t>(n.ai_personality));
    }
    mix_u64(static_cast<uint64_t>(st.divisions.size()));
    for (const auto& d : st.divisions) {
        mix_u64(static_cast<uint64_t>(d.owner));
        mix_u64(static_cast<uint64_t>(static_cast<uint32_t>(d.tile)));
        mix_u64(static_cast<uint64_t>(static_cast<int32_t>(d.light_count * 10.0f)));
        mix_u64(static_cast<uint64_t>(static_cast<int32_t>(d.heavy_count * 10.0f)));
    }
    mix_u64(static_cast<uint64_t>(st.air_units.size()));
    for (const auto& a : st.air_units) {
        mix_u64(static_cast<uint64_t>(a.owner));
        mix_u64(static_cast<uint64_t>(a.type));
        mix_u64(static_cast<uint64_t>(static_cast<uint32_t>(a.home_tile)));
    }
    mix_u64(static_cast<uint64_t>(st.naval_units.size()));
    for (const auto& s : st.naval_units) {
        mix_u64(static_cast<uint64_t>(s.owner));
        mix_u64(static_cast<uint64_t>(s.type));
        mix_u64(static_cast<uint64_t>(static_cast<uint32_t>(s.current_tile)));
    }
    mix_u64(static_cast<uint64_t>(st.diplomacy.pairs.size()));
    for (const auto& p : st.diplomacy.pairs) {
        mix_u64(static_cast<uint64_t>(p.a));
        mix_u64(static_cast<uint64_t>(p.b));
        mix_u64(static_cast<uint64_t>(p.status));
        mix_u64(static_cast<uint64_t>(static_cast<int32_t>(p.nap_timer)));
    }
    mix_u64(static_cast<uint64_t>(st.disabled_sim_systems));
    mix_u64(static_cast<uint64_t>(st.custom_resource_defs.size()));
    return h;
}

bool read_full_state(ByteReader& r, GameState& st, uint32_t schema_version) {
    GameState tmp;
    tmp.seed = r.u64();
    tmp.freq_n = r.i32();
    tmp.sim_time = r.f32();
    tmp.tick_count = r.u64();
    uint8_t diff_u = r.u8();
    if (diff_u > 3) return false;
    tmp.difficulty = static_cast<AiDifficulty>(diff_u);
    tmp.avg_tile_radius = r.f32();
    tmp.game_over = (r.u8() != 0);
    tmp.winner_id = r.u16();

    tmp.next_zone_id = r.u32();
    tmp.next_div_id = r.u32();
    tmp.next_air_id = r.u32();
    tmp.next_naval_id = r.u32();
    tmp.next_missile_id = r.u32();
    tmp.next_vfx_id = r.u32();

    uint64_t rng_s[4]{};
    for (int i = 0; i < 4; ++i) rng_s[i] = r.u64();
    tmp.rng.set_state(rng_s);

    uint32_t tc = r.u32();
    if (!r.ok() || tc == 0 || tc > 10000) return false;
    tmp.tiles.resize(tc);
    for (uint32_t i = 0; i < tc; ++i) {
        auto& t = tmp.tiles[i];
        t.id = r.i32();
        t.center = r.vec3();
        uint8_t cc = r.u8();
        if (cc < 3 || cc > 10) return false;
        t.corners.resize(cc);
        for (uint8_t k = 0; k < cc; ++k) t.corners[k] = r.vec3();
        uint8_t nc = r.u8();
        if (nc < 3 || nc > 10) return false;
        t.neighbors.resize(nc);
        for (uint8_t k = 0; k < nc; ++k) t.neighbors[k] = r.i32();
        uint8_t fl = r.u8();
        t.is_pentagon = (fl & 1) != 0;
        t.is_coastal = (fl & 2) != 0;
        t.biome = static_cast<Biome>(r.u8());
        t.elevation = r.f32();
        (void)r.u8(); // Discard legacy river_mask byte.

        t.owner = r.u16();
        t.zone_id = r.u32();
        t.capturing_nation = r.u16();
        t.capture_progress = r.f32();
        t.stabilization_timer = r.f32();
        t.scorch_timer = r.f32();
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            auto& sl = t.slots[s];
            uint8_t raw_bt = r.u8();
            if (schema_version < 12 && raw_bt >= 11 && raw_bt <= 16) {
                raw_bt = static_cast<uint8_t>(raw_bt + 2); // Map legacy Custom1..6 past StorageDepot/SeaMine.
            }
            if (raw_bt >= kMaxBuildingTypes) return false;
            sl.type = static_cast<BuildingType>(raw_bt);
            sl.build_progress = r.f32();
            sl.operational = (r.u8() != 0);
            sl.prod_timer = r.f32();
            sl.queue_count = r.i32();
            sl.warhead_count = r.i32();
            sl.aa_cooldown = r.f32();
        }
    }

    uint32_t rc = r.u32();
    if (!r.ok() || rc > 20000) return false;
    for (uint32_t i = 0; i < rc; ++i) {
        (void)r.vec3();
        (void)r.vec3();
        (void)r.f32();
    }

    uint16_t nat_c = r.u16();
    if (!r.ok() || nat_c > 64) return false;
    tmp.nations.resize(nat_c);
    for (uint16_t i = 0; i < nat_c; ++i) {
        auto& n = tmp.nations[i];
        n.id = r.u16();
        n.name = r.str();
        n.color = r.color4();
        uint8_t nf = r.u8();
        n.controller = (nf & 1) != 0 ? ControllerType::Human : ControllerType::AI;
        n.controller_peer_id = (nf & 1) != 0 ? kPeerHost : kPeerAi;
        n.disconnected_human = false;
        n.alive = (nf & 2) != 0;
        n.capital_tile = r.i32();
        n.total_raw_rate = r.f32();
        n.total_factory_cap = r.f32();
        n.total_metal_rate = r.f32();
        n.total_metal = r.f32();
        n.total_energy = r.f32();
        n.total_energy_prod = r.f32();
        n.total_energy_upkeep = r.f32();
        n.tile_count = r.i32();
        n.zone_count = r.i32();
        n.division_count = r.i32();
        n.total_light = r.f32();
        n.total_heavy = r.f32();
    }

    uint32_t zc = r.u32();
    if (!r.ok() || zc > 5000) return false;
    tmp.zones.resize(zc);
    for (uint32_t i = 0; i < zc; ++i) {
        auto& z = tmp.zones[i];
        z.id = r.u32();
        z.nation_id = r.u16();
        uint32_t ztc = r.u32();
        if (!r.ok() || ztc > 10000) return false;
        z.tiles.resize(ztc);
        for (uint32_t k = 0; k < ztc; ++k) z.tiles[k] = r.i32();
        z.metal = r.f32();
        z.energy = r.f32();
        z.energy_cap = r.f32();
        z.raw_extracted_rate = r.f32();
        z.factory_cap_rate = r.f32();
        z.metal_net_rate = r.f32();
        z.energy_prod_rate = r.f32();
        z.energy_upkeep_rate = r.f32();
        z.energy_efficiency = r.f32();
        z.inbound_metal_rate = r.f32();
        z.inbound_energy_rate = r.f32();
        uint8_t fl = r.u8();
        z.is_isolated = (fl & 1) != 0;
        z.has_airport = (fl & 2) != 0;
        z.has_seaport = (fl & 4) != 0;
    }

    uint32_t dc = r.u32();
    if (!r.ok() || dc > 5000) return false;
    tmp.divisions.resize(dc);
    for (uint32_t i = 0; i < dc; ++i) {
        auto& d = tmp.divisions[i];
        d.id = r.u32();
        d.owner = r.u16();
        d.tile = r.i32();
        d.light_count = r.f32();
        d.heavy_count = r.f32();
        d.next_tile = r.i32();
        d.move_progress = r.f32();
        d.merge_target_id = r.u32();
        uint8_t f = r.u8();
        d.in_combat = (f & 1) != 0;
        d.is_encircled = (f & 2) != 0;
        d.embarked = (f & 4) != 0;
        d.waiting_capture = (f & 8) != 0;
        uint16_t pl = r.u16();
        d.path.resize(pl);
        for (uint16_t k = 0; k < pl; ++k) d.path[k] = r.i32();
        if (schema_version >= 2) {
            uint16_t wl = r.u16();
            d.waypoints.resize(wl);
            for (uint16_t k = 0; k < wl; ++k) d.waypoints[k] = r.i32();
        }
    }

    uint32_t ac = r.u32();
    if (!r.ok() || ac > 2000) return false;
    tmp.air_units.resize(ac);
    for (uint32_t i = 0; i < ac; ++i) {
        auto& a = tmp.air_units[i];
        a.id = r.u32();
        a.owner = r.u16();
        a.type = static_cast<AirUnitType>(r.u8());
        a.home_tile = r.i32();
        a.home_slot = r.i32();
        a.state = static_cast<AirState>(r.u8());
        a.target_tile = r.i32();
        a.dest_airport_tile = r.i32();
        a.pos_sphere = r.vec3();
        a.flight_t = r.f32();
        a.cooldown = r.f32();
        a.embarked_div_id = r.u32();
        a.last_aa_check_idx = r.i32();
        uint16_t rl = r.u16();
        a.route_tiles.resize(rl);
        for (uint16_t k = 0; k < rl; ++k) a.route_tiles[k] = r.i32();
    }

    uint32_t sc = r.u32();
    if (!r.ok() || sc > 2000) return false;
    tmp.naval_units.resize(sc);
    for (uint32_t i = 0; i < sc; ++i) {
        auto& s = tmp.naval_units[i];
        s.id = r.u32();
        s.owner = r.u16();
        s.type = static_cast<NavalUnitType>(r.u8());
        s.home_tile = r.i32();
        s.home_slot = r.i32();
        s.current_tile = r.i32();
        s.next_tile = r.i32();
        s.move_progress = r.f32();
        s.hp = r.f32();
        s.max_hp = r.f32();
        s.attack_cd = r.f32();
        s.logistics_active = (r.u8() != 0);
        s.logistics_dest_port = r.i32();
        s.embarked_div_id = r.u32();
        s.disembark_target_tile = r.i32();
        uint16_t pl = r.u16();
        s.path.resize(pl);
        for (uint16_t k = 0; k < pl; ++k) s.path[k] = r.i32();
    }

    uint32_t mc = r.u32();
    if (!r.ok() || mc > 500) return false;
    tmp.missiles.resize(mc);
    for (uint32_t i = 0; i < mc; ++i) {
        auto& m = tmp.missiles[i];
        m.id = r.u32();
        m.owner = r.u16();
        m.launch_tile = r.i32();
        m.target_tile = r.i32();
        m.progress = r.f32();
        m.speed = r.f32();
        m.intercepted = (r.u8() != 0);
        m.last_aa_check_idx = r.i32();
        uint16_t pl = r.u16();
        m.path_tiles.resize(pl);
        for (uint16_t k = 0; k < pl; ++k) m.path_tiles[k] = r.i32();
    }

    uint32_t bc = r.u32();
    if (!r.ok() || bc > 2000) return false;
    tmp.logistics_bridges.resize(bc);
    for (uint32_t i = 0; i < bc; ++i) {
        auto& b = tmp.logistics_bridges[i];
        b.owner = r.u16();
        b.from_zone = r.u32();
        b.to_zone = r.u32();
        b.from_tile = r.i32();
        b.to_tile = r.i32();
        b.is_sea = (r.u8() != 0);
        b.metal_rate = r.f32();
        b.energy_rate = r.f32();
        b.vehicle_count = r.i32();
    }

    if (!tmp.diplomacy.read_from(r) || !r.ok()) return false;

    if (schema_version >= 3) {
        tmp.water_fraction = clamp_val(r.f32(), 0.0f, 1.0f);
        tmp.highland_fraction = clamp_val(r.f32(), 0.0f, 1.0f);
        tmp.neutral_fraction = clamp_val(r.f32(), 0.0f, 1.0f);
        uint8_t er = r.u8();
        tmp.economy_richness = (er <= 2) ? static_cast<EconomyRichness>(er) : EconomyRichness::Normal;
        tmp.seed_text = r.str();
        for (auto& t : tmp.tiles) {
            for (int s = 0; s < kMaxBuildingSlots; ++s) {
                t.slots[s].nuke_cooldown = std::max(0.0f, r.f32());
            }
        }
        for (auto& n : tmp.nations) {
            uint8_t cu = r.u8();
            n.controller = (cu == 1) ? ControllerType::Human : ControllerType::AI;
            n.controller_peer_id = r.u32();
            n.disconnected_human = (r.u8() != 0);
        }
        if (!r.ok()) return false;
    }

    if (schema_version >= 4) {
        tmp.scenario_meta.name = r.str();
        tmp.scenario_meta.author = r.str();
        tmp.scenario_meta.description = r.str();
        tmp.scenario_meta.is_scenario = (r.u8() != 0);
        tmp.rules.economy_output_mult = clamp_val(r.f32(), 0.25f, 4.0f);
        tmp.rules.economy_cost_mult = clamp_val(r.f32(), 0.25f, 4.0f);
        tmp.rules.capture_speed_mult = clamp_val(r.f32(), 0.25f, 3.0f);
        tmp.rules.ai_speed_mult = clamp_val(r.f32(), 0.25f, 3.0f);
        tmp.rules.nukes_enabled = (r.u8() != 0);
        for (auto& t : tmp.tiles) {
            uint8_t du = r.u8();
            t.deposit = (du <= 3) ? static_cast<DepositRichness>(du) : DepositRichness::Normal;
        }
        for (auto& n : tmp.nations) {
            n.playable = (r.u8() != 0);
            uint8_t pu = r.u8();
            n.ai_personality = (pu <= 3) ? static_cast<AiPersonality>(pu) : AiPersonality::Balanced;
            n.start_metal = std::max(0.0f, r.f32());
            n.start_energy = std::max(0.0f, r.f32());
        }
        if (!r.ok()) return false;
    }

    if (schema_version >= 5) {
        for (auto& a : tmp.air_units) {
            a.cargo_metal = std::max(0.0f, r.f32());
            a.cargo_energy = std::max(0.0f, r.f32());
        }
        if (!r.ok()) return false;
    }

    if (schema_version >= 6) {
        for (auto& sh : tmp.naval_units) {
            sh.cargo_metal = std::max(0.0f, r.f32());
            sh.cargo_energy = std::max(0.0f, r.f32());
            sh.supply_drop_tile = r.i32();
            sh.supply_drop_cooldown = std::max(0.0f, r.f32());
        }
        for (auto& b : tmp.logistics_bridges) {
            uint16_t rlen = r.u16();
            if (!r.ok() || rlen > 512) return false;
            b.route_tiles.resize(rlen);
            for (uint16_t i = 0; i < rlen; ++i) b.route_tiles[i] = r.i32();
        }
        tmp.next_stats_sample_time = std::max(0.0f, r.f32());
        uint16_t sh_cnt = r.u16();
        if (!r.ok() || sh_cnt > 500) return false;
        tmp.stats_history.resize(sh_cnt);
        for (uint16_t i = 0; i < sh_cnt; ++i) {
            auto& s = tmp.stats_history[i];
            s.sim_time = r.f32();
            uint16_t np = r.u16();
            if (!r.ok() || np > 128) return false;
            s.nations.resize(np);
            for (uint16_t k = 0; k < np; ++k) {
                auto& pt = s.nations[k];
                pt.nation_id = r.u16();
                pt.tile_count = r.i32();
                pt.army_power = r.f32();
                pt.metal_rate = r.f32();
                pt.energy_net = r.f32();
                pt.total_metal = r.f32();
            }
        }
        uint16_t ah_cnt = r.u16();
        if (!r.ok() || ah_cnt > 500) return false;
        tmp.action_history.resize(ah_cnt);
        for (uint16_t i = 0; i < ah_cnt; ++i) {
            auto& ev = tmp.action_history[i];
            ev.sim_time = r.f32();
            uint8_t cat = r.u8();
            ev.category = (cat <= 3) ? static_cast<HistoryCategory>(cat) : HistoryCategory::Diplomacy;
            ev.nation_id = r.u16();
            ev.text = r.str();
        }
        if (!r.ok()) return false;
    }

    if (schema_version >= 7) {
        for (auto& n : tmp.nations) {
            n.infamy = clamp_val(r.f32(), 0.0f, 100.0f);
        }
        for (auto& dp : tmp.diplomacy.pairs) {
            dp.trust = clamp_val(r.f32(), 0.0f, 35.0f);
            dp.grievance = clamp_val(r.f32(), -100.0f, 0.0f);
            dp.tribute_opinion = clamp_val(r.f32(), 0.0f, kMaxTributeOpinion);
            dp.nap_cooldown = std::max(0.0f, r.f32());
            dp.proposal_cooldown = std::max(0.0f, r.f32());
        }
        for (auto& sh : tmp.naval_units) {
            sh.logistics_returning = (r.u8() != 0);
        }
        if (!r.ok()) return false;
    }

    if (schema_version >= 8) {
        tmp.rules.disabled_buildings_mask = r.u16();
        tmp.rules.doomstack_penalty_mult = clamp_val(r.f32(), 0.0f, 2.5f);
        tmp.rules.energy_deficit_penalty_mult = clamp_val(r.f32(), 0.0f, 2.0f);
        tmp.rules.air_flight_duration_mult = clamp_val(r.f32(), 0.25f, 3.0f);
        tmp.rules.air_cooldown_mult = clamp_val(r.f32(), 0.25f, 3.0f);
        tmp.rules.stabilization_cd_mult = clamp_val(r.f32(), 0.0f, 3.0f);
        tmp.rules.wall_defense_mult = clamp_val(r.f32(), 0.25f, 2.5f);
        tmp.rules.nap_duration_sec = clamp_val(r.f32(), 60.0f, 900.0f);
        tmp.rules.match_time_limit_sec = clamp_val(r.f32(), 0.0f, 7200.0f);
        if (!r.ok()) return false;
    }

    if (schema_version >= 9) {
        tmp.rules.disabled_mechanics_mask = r.u32();
        for (int i = 0; i < 6; ++i) {
            std::string cid = r.str();
            if (!cid.empty()) {
                tmp.custom_buildings[static_cast<size_t>(i)].id = std::move(cid);
            }
        }
        if (!r.ok()) return false;
    } else if (schema_version >= 4 && !tmp.rules.nukes_enabled) {
        // Legacy v4-v8 saves treated nukes_enabled=false as both silo and launch disabled.
        tmp.rules.set_building_disabled(BuildingType::MissileSilo, true);
        tmp.rules.set_mechanic_disabled(MechanicFlag::DisableNukeLaunch, true);
    }

    if (schema_version >= 10) {
        for (auto& pr : tmp.diplomacy.proposals) {
            uint16_t tcnt = r.u16();
            if (tcnt > 128) return false;
            pr.tiles.resize(tcnt);
            for (uint16_t i = 0; i < tcnt; ++i) pr.tiles[i] = r.i32();
        }
        uint32_t cc_tiles = r.u32();
        if (!r.ok() || cc_tiles > tc) return false;
        for (uint32_t i = 0; i < cc_tiles; ++i) {
            TileId tid = r.i32();
            uint8_t cnt = r.u8();
            if (!r.ok() || cnt > 64) return false;
            std::vector<CaptureContribution> list;
            list.reserve(cnt);
            for (uint8_t k = 0; k < cnt; ++k) {
                NationId nid = r.u16();
                float amt = r.f32();
                if (amt > 0.0f) list.push_back({nid, amt});
            }
            if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size())) {
                tmp.tiles[tid].capture_contributions = std::move(list);
            }
        }
        if (!r.ok()) return false;
    } else {
        // Seed contribution list cleanly from legacy v1-v9 saves
        for (auto& t : tmp.tiles) {
            if (t.capture_progress > 0.0f && t.capturing_nation != kNeutralNation) {
                t.capture_contributions = {{t.capturing_nation, t.capture_progress}};
            }
        }
    }

    if (schema_version >= 11) {
        tmp.continent_scale = clamp_val(r.f32(), 0.4f, 2.4f);
        tmp.polar_ocean_bias = clamp_val(r.f32(), 0.0f, 0.50f);
        (void)r.f32(); // Discard legacy river_density float.
        tmp.deposit_richness_bias = clamp_val(r.f32(), 0.0f, 2.0f);
        if (!r.ok()) return false;
    }

    if (schema_version >= 12) {
        for (auto& z : tmp.zones) {
            z.metal_cap = std::max(kBaseMetalCap, r.f32());
        }
        uint32_t so_cnt = r.u32();
        if (!r.ok() || so_cnt > 30000) return false;
        for (uint32_t i = 0; i < so_cnt; ++i) {
            TileId tid = r.i32();
            uint8_t s = r.u8();
            NationId ow = r.u16();
            if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size()) && s < kMaxBuildingSlots) {
                tmp.tiles[static_cast<size_t>(tid)].slots[s].slot_owner = ow;
            }
        }
        tmp.active_planet_id = r.str();
        if (tmp.active_planet_id.empty()) tmp.active_planet_id = "home";
        tmp.active_planet_name = r.str();
        if (tmp.active_planet_name.empty()) tmp.active_planet_name = "Homeworld";
        tmp.active_planet_surface_tint = r.color4();
        tmp.active_planet_atmo_tint = r.color4();
        tmp.next_custom_unit_id = std::max<uint32_t>(1, r.u32());
        tmp.next_transit_id = std::max<uint32_t>(1, r.u32());

        uint16_t ms_cnt = r.u16();
        if (!r.ok() || ms_cnt > 512) return false;
        tmp.mod_storage.clear();
        for (uint16_t i = 0; i < ms_cnt; ++i) {
            std::string k = r.str();
            std::string v = r.str();
            if (!r.ok()) return false;
            tmp.mod_storage[k] = v;
        }

        uint16_t cu_cnt = r.u16();
        if (!r.ok() || cu_cnt > 256) return false;
        tmp.custom_units.resize(cu_cnt);
        for (uint16_t i = 0; i < cu_cnt; ++i) {
            auto& u = tmp.custom_units[i];
            u.id = r.u32();
            u.type_id = r.str();
            u.owner = r.u16();
            u.planet_id = r.str();
            u.tile = r.i32();
            u.target_tile = r.i32();
            u.pos_sphere = r.vec3();
            u.move_t = r.f32();
            u.hp = r.f32();
            u.max_hp = r.f32();
            u.attack_cd = r.f32();
            u.cargo_metal = r.f32();
            u.cargo_energy = r.f32();
            u.cargo_light = r.f32();
            u.cargo_heavy = r.f32();
            u.custom_tag = r.str();
        }

        uint16_t tr_cnt = r.u16();
        if (!r.ok() || tr_cnt > 128) return false;
        tmp.transits.resize(tr_cnt);
        for (uint16_t i = 0; i < tr_cnt; ++i) {
            auto& tr = tmp.transits[i];
            tr.id = r.u32();
            tr.from_planet = r.str();
            tr.to_planet = r.str();
            tr.owner = r.u16();
            tr.unit_type_id = r.str();
            tr.label = r.str();
            tr.light_count = r.f32();
            tr.heavy_count = r.f32();
            tr.cargo_metal = r.f32();
            tr.cargo_energy = r.f32();
            tr.target_tile = r.i32();
            tr.elapsed = r.f32();
            tr.duration = std::max(0.1f, r.f32());
        }

        uint8_t ep_cnt = r.u8();
        if (!r.ok() || ep_cnt > 8) return false;
        tmp.extra_planets.resize(ep_cnt);
        for (uint8_t pi = 0; pi < ep_cnt; ++pi) {
            auto& pl = tmp.extra_planets[pi];
            pl.id = r.str();
            pl.name = r.str();
            pl.description = r.str();
            pl.atmosphere_tint = r.color4();
            pl.surface_tint = r.color4();
            pl.freq_n = r.i32();
            pl.avg_tile_radius = r.f32();
            uint32_t ptc = r.u32();
            if (!r.ok() || ptc > 10000) return false;
            pl.tiles.resize(ptc);
            for (uint32_t ti = 0; ti < ptc; ++ti) {
                auto& t = pl.tiles[ti];
                t.id = r.i32();
                t.center = r.vec3();
                uint8_t cc = r.u8();
                if (cc < 3 || cc > 10) return false;
                t.corners.resize(cc);
                for (uint8_t k = 0; k < cc; ++k) t.corners[k] = r.vec3();
                uint8_t nc = r.u8();
                if (nc < 3 || nc > 10) return false;
                t.neighbors.resize(nc);
                for (uint8_t k = 0; k < nc; ++k) t.neighbors[k] = r.i32();
                uint8_t fl = r.u8();
                t.is_pentagon = (fl & 1) != 0;
                t.is_coastal = (fl & 2) != 0;
                t.biome = static_cast<Biome>(r.u8());
                t.deposit = static_cast<DepositRichness>(std::min<uint8_t>(r.u8(), 3));
                t.elevation = r.f32();
                t.owner = r.u16();
                t.zone_id = r.u32();
                for (int s = 0; s < kMaxBuildingSlots; ++s) {
                    auto& sl = t.slots[s];
                    sl.type = static_cast<BuildingType>(r.u8());
                    sl.slot_owner = r.u16();
                    sl.build_progress = r.f32();
                    sl.operational = (r.u8() != 0);
                }
            }
            uint32_t pzc = r.u32();
            if (!r.ok() || pzc > 2000) return false;
            pl.zones.resize(pzc);
            for (uint32_t zi = 0; zi < pzc; ++zi) {
                auto& z = pl.zones[zi];
                z.id = r.u32();
                z.nation_id = r.u16();
                z.metal = r.f32();
                z.metal_cap = std::max(kBaseMetalCap, r.f32());
                z.energy = r.f32();
                z.energy_cap = std::max(kBaseEnergyCap, r.f32());
            }
            for (const auto& t : pl.tiles) {
                if (t.zone_id != 0) {
                    for (auto& z : pl.zones) {
                        if (z.id == t.zone_id) { z.tiles.push_back(t.id); break; }
                    }
                }
            }
            uint32_t pdc = r.u32();
            if (!r.ok() || pdc > 5000) return false;
            pl.divisions.resize(pdc);
            for (uint32_t di = 0; di < pdc; ++di) {
                auto& d = pl.divisions[di];
                d.id = r.u32();
                d.owner = r.u16();
                d.tile = r.i32();
                d.light_count = r.f32();
                d.heavy_count = r.f32();
            }
        }
        if (!r.ok()) return false;
    } else {
        for (auto& z : tmp.zones) {
            float m_cap = kBaseMetalCap;
            for (TileId tid : z.tiles) {
                const auto& tz = tmp.tiles[static_cast<size_t>(tid)];
                m_cap += tz.count_operational(BuildingType::Mine) * kMineMetalCapBonus;
                m_cap += tz.count_operational(BuildingType::Factory) * kFactoryMetalCapBonus;
                m_cap += tz.count_operational(BuildingType::StorageDepot) * kDepotMetalCapBonus;
            }
            z.metal_cap = m_cap;
        }
    }

    // Water-only naval invariant safeguard when loading older v1/v2 saves
    if (schema_version >= 13 && r.remaining() > 0) {
        uint32_t zi_cnt = r.u32();
        if (!r.ok() || zi_cnt > 5000) return false;
        for (uint32_t i = 0; i < zi_cnt; ++i) {
            ZoneId zid = r.u32();
            uint16_t lidx = std::max<uint16_t>(1, r.u16());
            if (auto* z = tmp.find_zone(zid)) z->local_index = lidx;
        }
        uint32_t ap_cnt = r.u32();
        if (!r.ok() || ap_cnt > 10000) return false;
        for (uint32_t i = 0; i < ap_cnt; ++i) {
            TileId tid = r.i32();
            uint8_t s = r.u8();
            uint8_t flags = r.u8();
            uint8_t ut = r.u8();
            uint8_t lim = r.u8();
            float res = std::max(0.0f, r.f32());
            if (!r.ok()) return false;
            if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size()) && s < kMaxBuildingSlots) {
                auto& sl = tmp.tiles[static_cast<size_t>(tid)].slots[s];
                sl.auto_produce = (flags & 1) != 0;
                sl.auto_unit_type = std::min<uint8_t>(ut, 2);
                sl.auto_limit = std::min<uint8_t>(lim, 50);
                sl.auto_metal_reserve = clamp_val(res, 0.0f, 10000.0f);
            }
        }
        tmp.diplomacy.next_obligation_id = r.u32();
        uint32_t ob_cnt = r.u32();
        if (!r.ok() || ob_cnt > 128) return false;
        tmp.diplomacy.obligations.resize(ob_cnt);
        for (uint32_t i = 0; i < ob_cnt; ++i) {
            auto& ob = tmp.diplomacy.obligations[i];
            ob.id = r.u32();
            ob.from = r.u16();
            ob.to = r.u16();
            ob.metal = std::max(0.0f, r.f32());
            ob.energy = std::max(0.0f, r.f32());
            ob.time_remaining = std::max(0.0f, r.f32());
            ob.total_time = std::max(1.0f, r.f32());
            ob.from_ultimatum = (r.u8() != 0);
            ob.label = r.str();
        }
    } else {
        // Assign stable default local_index for legacy saves (< v13): capital = 1, rest 2..N
        std::unordered_map<NationId, uint16_t> next_idx;
        for (auto& z : tmp.zones) {
            const Nation* nat = tmp.find_nation(z.nation_id);
            bool has_cap = nat && nat->capital_tile >= 0 &&
                           std::find(z.tiles.begin(), z.tiles.end(), nat->capital_tile) != z.tiles.end();
            if (has_cap) {
                z.local_index = 1;
            } else {
                uint16_t& cur = next_idx[z.nation_id];
                if (cur < 1) cur = 1;
                z.local_index = ++cur;
            }
        }
        for (const auto& n : tmp.nations) {
            int cnt = 0;
            SupplyZone* only = nullptr;
            for (auto& z : tmp.zones) {
                if (z.nation_id == n.id) { ++cnt; only = &z; }
            }
            if (cnt == 1 && only) only->local_index = 1;
        }
    }

    if (schema_version >= 14 && r.remaining() > 0) {
        uint16_t tex_cnt = r.u16();
        if (!r.ok() || tex_cnt > 256) return false;
        for (uint16_t i = 0; i < tex_cnt; ++i) {
            NationId nid = r.u16();
            std::string tid = r.str();
            uint8_t mode = r.u8();
            if (!r.ok()) return false;
            if (auto* n = tmp.find_nation(nid)) {
                n->texture_id = tid.substr(0, 64);
                n->texture_mode = (mode == 1) ? 1 : 0;
            }
        }
        if (tex_cnt > 0) ++tmp.nation_tex_revision;

        uint8_t ls_cnt = r.u8();
        if (!r.ok() || ls_cnt > 16) return false;
        tmp.active_loop_sounds.clear();
        for (uint8_t i = 0; i < ls_cnt; ++i) {
            std::string cue = r.str();
            float gain = clamp_val(r.f32(), 0.0f, 2.0f);
            if (!r.ok()) return false;
            if (!cue.empty()) tmp.active_loop_sounds.push_back({cue.substr(0, 64), gain});
        }

        uint16_t kv_cnt = r.u16();
        if (!r.ok() || kv_cnt > 64) return false;
        tmp.shared_mod_storage.clear();
        for (uint16_t i = 0; i < kv_cnt; ++i) {
            std::string k = r.str();
            std::string v = r.str();
            if (!r.ok()) return false;
            if (!k.empty()) tmp.shared_mod_storage[k.substr(0, 64)] = v.substr(0, 512);
        }
        if (kv_cnt > 0) ++tmp.shared_storage_rev;
    }

    if (schema_version >= 15 && r.remaining() > 0) {
        uint32_t rec_cnt = r.u32();
        if (!r.ok() || rec_cnt > tc) return false;
        for (uint32_t i = 0; i < rec_cnt; ++i) {
            TileId tid = r.i32();
            float pool = clamp_val(r.f32(), 0.0f, kTileRecruitPoolMax);
            uint8_t ql = r.u8();
            uint8_t qh = r.u8();
            uint8_t at = r.u8();
            float rtm = std::max(0.0f, r.f32());
            if (!r.ok()) return false;
            if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size())) {
                auto& t = tmp.tiles[static_cast<size_t>(tid)];
                t.recruit_pool = pool;
                t.recruit_queue_light = std::min<uint8_t>(ql, 16);
                t.recruit_queue_heavy = std::min<uint8_t>(qh, 16);
                t.recruit_active_type = (at <= 2) ? at : 0;
                t.recruit_timer = rtm;
            }
        }
        tmp.diplomacy.next_war_alert_id = std::max<uint32_t>(1, r.u32());
        uint8_t wa_cnt = r.u8();
        if (!r.ok() || wa_cnt > 32) return false;
        tmp.diplomacy.war_alerts.resize(wa_cnt);
        for (uint8_t i = 0; i < wa_cnt; ++i) {
            auto& wa = tmp.diplomacy.war_alerts[i];
            wa.id = r.u32();
            wa.aggressor = r.u16();
            wa.defender = r.u16();
            wa.time_remaining = std::max(0.0f, r.f32());
            wa.total_time = std::max(1.0f, r.f32());
        }
    }

    if (schema_version >= 16 && r.remaining() > 0) {
        tmp.next_recruit_order_id = std::max<uint32_t>(1, r.u32());
        uint16_t ro_cnt = r.u16();
        if (!r.ok() || ro_cnt > 512) return false;
        tmp.recruit_orders.resize(ro_cnt);
        for (uint16_t i = 0; i < ro_cnt; ++i) {
            auto& o = tmp.recruit_orders[i];
            o.id = r.u32();
            o.owner = r.u16();
            o.tile = r.i32();
            uint8_t fl = r.u8();
            o.is_heavy = (fl & 1) != 0;
            o.active = (fl & 2) != 0;
            o.progress_timer = std::max(0.0f, r.f32());
            if (!r.ok()) return false;
        }
        assign_active_recruit_orders(tmp);
    }

    if (schema_version >= 17 && r.remaining() > 0) {
        tmp.disabled_sim_systems = r.u32();
        uint8_t cr_cnt = r.u8();
        if (!r.ok() || cr_cnt > 32) return false;
        tmp.custom_resource_defs.clear();
        tmp.custom_resource_defs.reserve(cr_cnt);
        for (uint8_t i = 0; i < cr_cnt; ++i) {
            CustomResourceDef cr;
            cr.id = r.str().substr(0, 48);
            cr.name = r.str().substr(0, 40);
            cr.short_code = r.str().substr(0, 6);
            cr.color = r.color4();
            cr.start_amount = std::max(0.0f, r.f32());
            cr.max_cap = std::max(0.0f, r.f32());
            cr.base_rate = r.f32();
            cr.show_in_hud = (r.u8() != 0);
            if (!r.ok()) return false;
            if (!cr.id.empty()) tmp.custom_resource_defs.push_back(std::move(cr));
        }
        uint16_t ncr_n = r.u16();
        if (!r.ok() || ncr_n > 128) return false;
        tmp.nation_custom_resources.clear();
        for (uint16_t i = 0; i < ncr_n; ++i) {
            NationId nid = r.u16();
            uint8_t r_cnt = r.u8();
            if (!r.ok() || r_cnt > 32) return false;
            for (uint8_t j = 0; j < r_cnt; ++j) {
                std::string rid = r.str().substr(0, 48);
                float val = r.f32();
                if (!r.ok()) return false;
                if (!rid.empty() && std::isfinite(val)) {
                    tmp.nation_custom_resources[nid][rid] = std::max(0.0f, val);
                }
            }
        }
        uint8_t db_cnt = r.u8();
        if (!r.ok() || db_cnt > 64) return false;
        tmp.dynamic_buildings.clear();
        tmp.dynamic_buildings.reserve(db_cnt);
        for (uint8_t i = 0; i < db_cnt; ++i) {
            DynamicBuildingDef b;
            b.active = true;
            b.id = r.str().substr(0, 48);
            b.name = r.str().substr(0, 40);
            b.short_code = r.str().substr(0, 6);
            b.desc = r.str().substr(0, 140);
            b.metal_cost = std::max(0.0f, r.f32());
            b.build_time = std::max(0.1f, r.f32());
            b.energy_upkeep = std::max(0.0f, r.f32());
            b.energy_prod = std::max(0.0f, r.f32());
            b.raw_output = std::max(0.0f, r.f32());
            b.factory_cap = std::max(0.0f, r.f32());
            b.wall_defense = std::max(0.0f, r.f32());
            uint8_t fl = r.u8();
            b.requires_coastal = (fl & 1) != 0;
            b.water_only = (fl & 2) != 0;
            b.miniature_color = r.color4();
            b.miniature_shape = r.str().substr(0, 24);
            b.icon_texture = r.str().substr(0, 48);
            uint8_t rc_n = r.u8();
            if (!r.ok() || rc_n > 16) return false;
            for (uint8_t j = 0; j < rc_n; ++j) {
                std::string rid = r.str().substr(0, 48);
                float amt = std::max(0.0f, r.f32());
                if (!r.ok()) return false;
                if (!rid.empty()) b.resource_costs[rid] = amt;
            }
            uint8_t rr_n = r.u8();
            if (!r.ok() || rr_n > 16) return false;
            for (uint8_t j = 0; j < rr_n; ++j) {
                std::string rid = r.str().substr(0, 48);
                float amt = r.f32();
                if (!r.ok()) return false;
                if (!rid.empty() && std::isfinite(amt)) b.resource_rates[rid] = amt;
            }
            if (!b.id.empty()) tmp.dynamic_buildings.push_back(std::move(b));
        }
        uint32_t ds_cnt = r.u32();
        if (!r.ok() || ds_cnt > 10000) return false;
        for (uint32_t i = 0; i < ds_cnt; ++i) {
            TileId tid = r.i32();
            uint8_t s = r.u8();
            std::string cid = r.str().substr(0, 48);
            if (!r.ok()) return false;
            if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size()) && s < kMaxBuildingSlots) {
                tmp.tiles[static_cast<size_t>(tid)].slots[s].custom_id = std::move(cid);
            }
        }
        uint32_t td_cnt = r.u32();
        if (!r.ok() || td_cnt > 4096) return false;
        tmp.tile_mod_data.clear();
        for (uint32_t i = 0; i < td_cnt; ++i) {
            TileId tid = r.i32();
            uint16_t kvn = r.u16();
            if (!r.ok() || kvn > 32) return false;
            for (uint16_t j = 0; j < kvn; ++j) {
                std::string k = r.str().substr(0, 64);
                std::string v = r.str().substr(0, 512);
                if (!r.ok()) return false;
                if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size()) && !k.empty()) {
                    tmp.tile_mod_data[tid][k] = std::move(v);
                }
            }
        }
        uint16_t nd_cnt = r.u16();
        if (!r.ok() || nd_cnt > 128) return false;
        tmp.nation_mod_data.clear();
        for (uint16_t i = 0; i < nd_cnt; ++i) {
            NationId nid = r.u16();
            uint16_t kvn = r.u16();
            if (!r.ok() || kvn > 64) return false;
            for (uint16_t j = 0; j < kvn; ++j) {
                std::string k = r.str().substr(0, 64);
                std::string v = r.str().substr(0, 512);
                if (!r.ok()) return false;
                if (!k.empty()) tmp.nation_mod_data[nid][k] = std::move(v);
            }
        }
        tmp.replicated_state_rev = r.u32();
        uint16_t rep_cnt = r.u16();
        if (!r.ok() || rep_cnt > 1024) return false;
        tmp.replicated_mod_state.clear();
        for (uint16_t i = 0; i < rep_cnt; ++i) {
            std::string k = r.str().substr(0, 96);
            std::string v = r.str().substr(0, 2048);
            uint32_t rev = r.u32();
            NationId vis = r.u16();
            if (!r.ok()) return false;
            if (!k.empty()) tmp.replicated_mod_state[k] = ReplicatedModEntry{std::move(v), rev, vis};
        }
        if (td_cnt > 0 || nd_cnt > 0) tmp.tile_nation_data_rev = 1;
    } else if (schema_version == 15) {
        // Migrate legacy v15 per-tile queues into ordered FIFO recruit_orders.
        tmp.recruit_orders.clear();
        tmp.next_recruit_order_id = 1;
        for (const auto& t : tmp.tiles) {
            if (t.biome == Biome::Water || t.owner == kNeutralNation) continue;
            for (int k = 0; k < static_cast<int>(t.recruit_queue_light); ++k) {
                float tm = (k == 0 && t.recruit_active_type == 1) ? t.recruit_timer : 0.0f;
                tmp.recruit_orders.push_back({tmp.next_recruit_order_id++, t.owner, t.id, false, tm, false});
            }
            for (int k = 0; k < static_cast<int>(t.recruit_queue_heavy); ++k) {
                float tm = (k == 0 && t.recruit_active_type == 2) ? t.recruit_timer : 0.0f;
                tmp.recruit_orders.push_back({tmp.next_recruit_order_id++, t.owner, t.id, true, tm, false});
            }
        }
        assign_active_recruit_orders(tmp);
    }

    if (schema_version >= 17 && r.remaining() > 0) {
        tmp.disabled_sim_systems = r.u32();
        uint8_t cr_cnt = r.u8();
        if (!r.ok() || cr_cnt > 32) return false;
        tmp.custom_resource_defs.clear();
        tmp.custom_resource_defs.reserve(cr_cnt);
        for (uint8_t i = 0; i < cr_cnt; ++i) {
            CustomResourceDef cr;
            cr.id = r.str().substr(0, 48);
            cr.name = r.str().substr(0, 40);
            cr.short_code = r.str().substr(0, 6);
            cr.color = r.color4();
            cr.start_amount = std::max(0.0f, r.f32());
            cr.max_cap = std::max(0.0f, r.f32());
            cr.base_rate = r.f32();
            cr.show_in_hud = (r.u8() != 0);
            if (!r.ok()) return false;
            if (!cr.id.empty()) tmp.custom_resource_defs.push_back(std::move(cr));
        }
        uint16_t ncr_n = r.u16();
        if (!r.ok() || ncr_n > 128) return false;
        tmp.nation_custom_resources.clear();
        for (uint16_t i = 0; i < ncr_n; ++i) {
            NationId nid = r.u16();
            uint8_t r_cnt = r.u8();
            if (!r.ok() || r_cnt > 32) return false;
            for (uint8_t j = 0; j < r_cnt; ++j) {
                std::string rid = r.str().substr(0, 48);
                float val = r.f32();
                if (!r.ok()) return false;
                if (!rid.empty() && std::isfinite(val)) {
                    tmp.nation_custom_resources[nid][rid] = std::max(0.0f, val);
                }
            }
        }
        uint8_t db_cnt = r.u8();
        if (!r.ok() || db_cnt > 64) return false;
        tmp.dynamic_buildings.clear();
        tmp.dynamic_buildings.reserve(db_cnt);
        for (uint8_t i = 0; i < db_cnt; ++i) {
            DynamicBuildingDef b;
            b.active = true;
            b.id = r.str().substr(0, 48);
            b.name = r.str().substr(0, 40);
            b.short_code = r.str().substr(0, 6);
            b.desc = r.str().substr(0, 140);
            b.metal_cost = std::max(0.0f, r.f32());
            b.build_time = std::max(0.1f, r.f32());
            b.energy_upkeep = std::max(0.0f, r.f32());
            b.energy_prod = std::max(0.0f, r.f32());
            b.raw_output = std::max(0.0f, r.f32());
            b.factory_cap = std::max(0.0f, r.f32());
            b.wall_defense = std::max(0.0f, r.f32());
            uint8_t fl = r.u8();
            b.requires_coastal = (fl & 1) != 0;
            b.water_only = (fl & 2) != 0;
            b.miniature_color = r.color4();
            b.miniature_shape = r.str().substr(0, 24);
            b.icon_texture = r.str().substr(0, 48);
            uint8_t rc_n = r.u8();
            if (!r.ok() || rc_n > 16) return false;
            for (uint8_t j = 0; j < rc_n; ++j) {
                std::string rid = r.str().substr(0, 48);
                float amt = std::max(0.0f, r.f32());
                if (!r.ok()) return false;
                if (!rid.empty()) b.resource_costs[rid] = amt;
            }
            uint8_t rr_n = r.u8();
            if (!r.ok() || rr_n > 16) return false;
            for (uint8_t j = 0; j < rr_n; ++j) {
                std::string rid = r.str().substr(0, 48);
                float amt = r.f32();
                if (!r.ok()) return false;
                if (!rid.empty() && std::isfinite(amt)) b.resource_rates[rid] = amt;
            }
            if (!b.id.empty()) tmp.dynamic_buildings.push_back(std::move(b));
        }
        uint32_t ds_cnt = r.u32();
        if (!r.ok() || ds_cnt > 10000) return false;
        for (uint32_t i = 0; i < ds_cnt; ++i) {
            TileId tid = r.i32();
            uint8_t s = r.u8();
            std::string cid = r.str().substr(0, 48);
            if (!r.ok()) return false;
            if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size()) && s < kMaxBuildingSlots) {
                tmp.tiles[static_cast<size_t>(tid)].slots[s].custom_id = std::move(cid);
            }
        }
        uint32_t td_cnt = r.u32();
        if (!r.ok() || td_cnt > 4096) return false;
        tmp.tile_mod_data.clear();
        for (uint32_t i = 0; i < td_cnt; ++i) {
            TileId tid = r.i32();
            uint16_t kvn = r.u16();
            if (!r.ok() || kvn > 32) return false;
            for (uint16_t j = 0; j < kvn; ++j) {
                std::string k = r.str().substr(0, 64);
                std::string v = r.str().substr(0, 512);
                if (!r.ok()) return false;
                if (tid >= 0 && tid < static_cast<TileId>(tmp.tiles.size()) && !k.empty()) {
                    tmp.tile_mod_data[tid][k] = std::move(v);
                }
            }
        }
        uint16_t nd_cnt = r.u16();
        if (!r.ok() || nd_cnt > 128) return false;
        tmp.nation_mod_data.clear();
        for (uint16_t i = 0; i < nd_cnt; ++i) {
            NationId nid = r.u16();
            uint16_t kvn = r.u16();
            if (!r.ok() || kvn > 64) return false;
            for (uint16_t j = 0; j < kvn; ++j) {
                std::string k = r.str().substr(0, 64);
                std::string v = r.str().substr(0, 512);
                if (!r.ok()) return false;
                if (!k.empty()) tmp.nation_mod_data[nid][k] = std::move(v);
            }
        }
        tmp.replicated_state_rev = r.u32();
        uint16_t rep_cnt = r.u16();
        if (!r.ok() || rep_cnt > 1024) return false;
        tmp.replicated_mod_state.clear();
        for (uint16_t i = 0; i < rep_cnt; ++i) {
            std::string k = r.str().substr(0, 96);
            std::string v = r.str().substr(0, 2048);
            uint32_t rev = r.u32();
            NationId vis = r.u16();
            if (!r.ok()) return false;
            if (!k.empty()) tmp.replicated_mod_state[k] = ReplicatedModEntry{std::move(v), rev, vis};
        }
        if (td_cnt > 0 || nd_cnt > 0) tmp.tile_nation_data_rev = 1;
    }

    for (auto& sh : tmp.naval_units) {
        if (sh.current_tile < 0 || sh.current_tile >= static_cast<TileId>(tmp.tiles.size()) ||
            tmp.tiles[sh.current_tile].biome != Biome::Water) {
            TileId wt = find_adjacent_water_tile(tmp, sh.current_tile);
            if (wt == kInvalidTile) wt = find_adjacent_water_tile(tmp, sh.home_tile);
            if (wt == kInvalidTile) {
                for (const auto& t : tmp.tiles) {
                    if (t.biome == Biome::Water) { wt = t.id; break; }
                }
            }
            sh.current_tile = wt;
            sh.next_tile = kInvalidTile;
            sh.path.clear();
            sh.move_progress = 0.0f;
        }
    }

    tmp.sanitize_divisions();
    st = std::move(tmp);
    return true;
}

bool save_collex_file(const std::string& path, const GameState& state,
                      NationId player_nation, const std::string& save_name,
                      std::string* out_err) {
    try {
        std::filesystem::path p = to_fs_path(path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());

        SaveFileMeta meta;
        meta.save_name = save_name.empty() ? from_fs_path(p.stem()) : save_name;
        meta.timestamp = current_timestamp_str();
        meta.player_nation = player_nation;
        meta.difficulty = state.difficulty;
        meta.freq_n = state.freq_n;
        meta.sim_time = state.sim_time;
        if (const auto* nat = state.find_nation(player_nation)) {
            meta.nation_name = nat->name;
            meta.nation_color = nat->color;
        } else {
            meta.nation_name = "Неизвестно";
            meta.nation_color = Color4::from_hex(0x64748B);
        }

        ByteWriter payload;
        write_meta(payload, meta);
        write_full_state(payload, state);

        uint32_t checksum = crc32(payload.data().data(), payload.data().size());

        ByteWriter file_buf;
        file_buf.bytes(reinterpret_cast<const uint8_t*>(kCollexMagic), sizeof(kCollexMagic));
        file_buf.u32(kCollexSchemaVersion);
        file_buf.u32(checksum);
        file_buf.bytes(payload.data().data(), payload.data().size());

        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (out_err) *out_err = "Не удалось открыть файл для записи";
            return false;
        }
        out.write(reinterpret_cast<const char*>(file_buf.data().data()),
                  static_cast<std::streamsize>(file_buf.data().size()));
        if (!out.good()) {
            if (out_err) *out_err = "Ошибка записи файла .collex";
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        if (out_err) *out_err = e.what();
        return false;
    }
}

bool load_collex_file(const std::string& path, GameState& out_state,
                      NationId& out_player_nation, std::string* out_err) {
    std::ifstream in(to_fs_path(path), std::ios::binary | std::ios::ate);
    if (!in) {
        if (out_err) *out_err = "Файл сохранения не найден";
        return false;
    }
    std::streamsize sz = in.tellg();
    if (sz < 18) {
        if (out_err) *out_err = "Повреждённый файл .collex (слишком мал)";
        return false;
    }
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(raw.data()), sz)) {
        if (out_err) *out_err = "Ошибка чтения файла .collex";
        return false;
    }

    if (std::memcmp(raw.data(), kCollexMagic, sizeof(kCollexMagic)) != 0) {
        if (out_err) *out_err = "Неверный формат файла (ожидается .collex)";
        return false;
    }

    ByteReader hdr(raw.data() + sizeof(kCollexMagic), raw.size() - sizeof(kCollexMagic));
    uint32_t ver = hdr.u32();
    if (ver < 1 || ver > kCollexSchemaVersion) {
        if (out_err) *out_err = "Неподдерживаемая версия сохранения";
        return false;
    }
    uint32_t expected_crc = hdr.u32();
    const uint8_t* payload_ptr = raw.data() + sizeof(kCollexMagic) + hdr.pos();
    size_t payload_len = hdr.remaining();
    uint32_t actual_crc = crc32(payload_ptr, payload_len);
    if (expected_crc != actual_crc) {
        if (out_err) *out_err = "Ошибка контрольной суммы (файл повреждён)";
        return false;
    }

    ByteReader r(payload_ptr, payload_len);
    SaveFileMeta meta;
    if (!read_meta(r, meta)) {
        if (out_err) *out_err = "Не удалось прочитать заголовок .collex";
        return false;
    }
    if (!read_full_state(r, out_state, ver)) {
        if (out_err) *out_err = "Не удалось восстановить состояние игры";
        return false;
    }
    out_player_nation = meta.player_nation;
    return true;
}

std::vector<SaveFileMeta> list_collex_saves(const std::string& dir) {
    std::vector<SaveFileMeta> result;
    namespace fs = std::filesystem;
    fs::path dpath = to_fs_path(dir);
    if (!fs::exists(dpath) || !fs::is_directory(dpath)) return result;

    for (const auto& entry : fs::directory_iterator(dpath)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".collex") continue;

        std::ifstream in(entry.path(), std::ios::binary);
        if (!in) continue;
        std::vector<uint8_t> head(512);
        in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
        auto got = static_cast<size_t>(in.gcount());
        if (got < 24 || std::memcmp(head.data(), kCollexMagic, sizeof(kCollexMagic)) != 0) continue;

        ByteReader r(head.data() + sizeof(kCollexMagic), got - sizeof(kCollexMagic));
        uint32_t ver = r.u32();
        if (ver < 1 || ver > kCollexSchemaVersion) continue;
        (void)r.u32(); // skip crc for fast directory scan

        SaveFileMeta m;
        if (read_meta(r, m)) {
            m.path = from_fs_path(entry.path());
            m.filename = from_fs_path(entry.path().filename());
            m.valid = true;
            result.push_back(std::move(m));
        }
    }

    std::sort(result.begin(), result.end(), [](const SaveFileMeta& a, const SaveFileMeta& b) {
        return a.timestamp > b.timestamp;
    });
    return result;
}

bool save_scenario_file(const std::string& path, const GameState& state, std::string* out_err) {
    try {
        std::filesystem::path p = to_fs_path(path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());

        GameState copy = state;
        copy.scenario_meta.is_scenario = true;

        ScenarioFileMeta meta;
        meta.name = copy.scenario_meta.name.empty() ? from_fs_path(p.stem()) : copy.scenario_meta.name;
        meta.author = copy.scenario_meta.author;
        meta.description = copy.scenario_meta.description;
        meta.timestamp = current_timestamp_str();
        meta.freq_n = copy.freq_n;
        meta.tile_count = static_cast<int>(copy.tiles.size());
        meta.nation_count = static_cast<int>(copy.nations.size());

        ByteWriter payload;
        write_scen_meta(payload, meta);
        write_full_state(payload, copy);

        uint32_t checksum = crc32(payload.data().data(), payload.data().size());

        ByteWriter file_buf;
        file_buf.bytes(reinterpret_cast<const uint8_t*>(kScenarioMagic), sizeof(kScenarioMagic));
        file_buf.u32(kCollexSchemaVersion);
        file_buf.u32(checksum);
        file_buf.bytes(payload.data().data(), payload.data().size());

        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (out_err) *out_err = "Не удалось открыть файл сценария для записи";
            return false;
        }
        out.write(reinterpret_cast<const char*>(file_buf.data().data()),
                  static_cast<std::streamsize>(file_buf.data().size()));
        if (!out.good()) {
            if (out_err) *out_err = "Ошибка записи файла .collexmap";
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        if (out_err) *out_err = e.what();
        return false;
    }
}

bool load_scenario_file(const std::string& path, GameState& out_state, std::string* out_err) {
    std::ifstream in(to_fs_path(path), std::ios::binary | std::ios::ate);
    if (!in) {
        if (out_err) *out_err = "Файл сценария не найден";
        return false;
    }
    std::streamsize sz = in.tellg();
    if (sz < 20) {
        if (out_err) *out_err = "Повреждённый файл .collexmap (слишком мал)";
        return false;
    }
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> raw(static_cast<size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(raw.data()), sz)) {
        if (out_err) *out_err = "Ошибка чтения файла .collexmap";
        return false;
    }
    if (std::memcmp(raw.data(), kScenarioMagic, sizeof(kScenarioMagic)) != 0) {
        if (out_err) *out_err = "Неверный формат файла (ожидается .collexmap)";
        return false;
    }

    ByteReader hdr(raw.data() + sizeof(kScenarioMagic), raw.size() - sizeof(kScenarioMagic));
    uint32_t ver = hdr.u32();
    if (ver < 1 || ver > kCollexSchemaVersion) {
        if (out_err) *out_err = "Неподдерживаемая версия сценария";
        return false;
    }
    uint32_t expected_crc = hdr.u32();
    const uint8_t* payload_ptr = raw.data() + sizeof(kScenarioMagic) + hdr.pos();
    size_t payload_len = hdr.remaining();
    if (crc32(payload_ptr, payload_len) != expected_crc) {
        if (out_err) *out_err = "Ошибка контрольной суммы (файл повреждён)";
        return false;
    }

    ByteReader r(payload_ptr, payload_len);
    ScenarioFileMeta meta;
    if (!read_scen_meta(r, meta)) {
        if (out_err) *out_err = "Не удалось прочитать заголовок .collexmap";
        return false;
    }
    if (!read_full_state(r, out_state, ver)) {
        if (out_err) *out_err = "Не удалось восстановить данные сценария";
        return false;
    }
    out_state.scenario_meta.is_scenario = true;
    if (out_state.scenario_meta.name.empty()) out_state.scenario_meta.name = meta.name;
    return true;
}

std::vector<ScenarioFileMeta> list_scenarios(const std::string& dir) {
    std::vector<ScenarioFileMeta> result;
    namespace fs = std::filesystem;
    fs::path dpath = to_fs_path(dir);
    if (!fs::exists(dpath) || !fs::is_directory(dpath)) return result;

    for (const auto& entry : fs::directory_iterator(dpath)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".collexmap") continue;

        std::ifstream in(entry.path(), std::ios::binary);
        if (!in) continue;
        std::vector<uint8_t> head(2048);
        in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
        auto got = static_cast<size_t>(in.gcount());
        if (got < 24 || std::memcmp(head.data(), kScenarioMagic, sizeof(kScenarioMagic)) != 0) continue;

        ByteReader r(head.data() + sizeof(kScenarioMagic), got - sizeof(kScenarioMagic));
        uint32_t ver = r.u32();
        if (ver < 1 || ver > kCollexSchemaVersion) continue;
        (void)r.u32(); // skip CRC for quick directory listing

        ScenarioFileMeta m;
        if (read_scen_meta(r, m)) {
            m.path = from_fs_path(entry.path());
            m.filename = from_fs_path(entry.path().filename());
            m.valid = true;
            result.push_back(std::move(m));
        }
    }

    std::sort(result.begin(), result.end(), [](const ScenarioFileMeta& a, const ScenarioFileMeta& b) {
        return a.timestamp > b.timestamp;
    });
    return result;
}

} // namespace ch
