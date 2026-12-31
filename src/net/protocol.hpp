#pragma once

#include "core/serialize.hpp"
#include "simulation/combat.hpp"
#include "simulation/commands.hpp"
#include "simulation/game_state.hpp"
#include "simulation/save_load.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace ch::net {

using ByteWriter = ch::ByteWriter;
using ByteReader = ch::ByteReader;

constexpr uint16_t kDefaultTcpPort = 27450;
constexpr uint16_t kDiscoveryUdpPort = 27451;
constexpr uint32_t kProtocolMagic = 0x43484558U; // "CHEX"

enum class MsgType : uint8_t {
    C2S_Hello = 1,
    C2S_SelectNation = 2,
    C2S_Command = 3,
    C2S_SetReady = 4,
    C2S_SetSpectator = 5,
    C2S_Ping = 6,
    C2S_RequestFullState = 7,
    C2S_RequestModBundle = 8,
    C2S_ModsReady = 9,
    S2C_LobbyState = 10,
    S2C_StartGame = 11,
    S2C_StateSnapshot = 12,
    S2C_FullWorldReload = 13,
    S2C_LobbyWorldData = 14,
    S2C_Kicked = 15,
    S2C_Pong = 16,
    S2C_ModManifestList = 17,
    S2C_ModChunk = 18,
    C2S_ModNetMsg = 19,
    S2C_ModNetMsg = 20,
    C2S_RequestLobbyWorld = 21,
    C2S_WorldSynced = 22,
    S2C_ModStateDelta = 23
};

struct LobbyParticipant {
    uint32_t peer_id = 0;
    std::string name;
    NationId nation_id = 0;
    bool is_host = false;
    bool is_ready = false;
    bool is_spectator = false;
    bool is_syncing_map = false;
};

struct LobbyNationInfo {
    NationId id = 0;
    std::string name;
    Color4 color;
    bool taken_by_player = false;
    uint32_t controller_peer_id = kPeerAi;
    bool disconnected_human = false;
    bool playable = true;
};

struct LobbyState {
    WorldGenConfig world_cfg;
    ScenarioRules rules;
    bool allow_midgame_join = true;
    AiDifficulty difficulty = AiDifficulty::Medium;
    bool game_started = false;
    bool is_custom_scenario = false;
    std::string scenario_name;
    std::string room_name = "Комната CollapseHex";
    std::string host_status = "Настраивает игру";
    NationId assigned_nation = 1;
    uint32_t assigned_peer_id = 0;
    uint64_t world_hash = 0;
    uint32_t world_revision = 0;
    std::vector<LobbyNationInfo> nations;
    std::vector<LobbyParticipant> participants;
};

inline void write_command(ByteWriter& w, const GameCommand& c) {
    w.u8(static_cast<uint8_t>(c.type));
    w.i32(c.tile);
    w.i32(c.target_tile);
    w.i32(c.slot);
    w.u8(c.sub_type);
    w.u32(c.anchor_div_id);
    w.u32(c.air_id);
    w.u32(c.naval_id);
    w.u16(c.nation_id);
    w.f32(c.split_light);
    w.f32(c.split_heavy);
    w.u16(static_cast<uint16_t>(c.div_ids.size()));
    for (DivisionId d : c.div_ids) w.u32(d);
    w.u16(static_cast<uint16_t>(c.path_tiles.size()));
    for (TileId t : c.path_tiles) w.i32(t);
    w.str(c.text);
    w.color4(c.color);

    // Diplomacy fields
    w.u16(c.target_nation);
    w.u16(c.third_nation);
    w.u32(c.proposal_id);
    w.f32(c.metal_amount);
    w.f32(c.energy_amount);
    w.f32(c.duration);
    w.u8(c.accept ? 1 : 0);
}

inline bool read_command(ByteReader& r, GameCommand& c) {
    uint8_t raw_type = r.u8();
    if (!r.ok() || raw_type < 1 || raw_type > 33) return false;
    c.type = static_cast<CommandType>(raw_type);
    c.tile = r.i32();
    c.target_tile = r.i32();
    c.slot = r.i32();
    c.sub_type = r.u8();
    c.anchor_div_id = r.u32();
    c.air_id = r.u32();
    c.naval_id = r.u32();
    c.nation_id = r.u16();
    c.split_light = r.f32();
    c.split_heavy = r.f32();
    uint16_t dc = r.u16();
    if (!r.ok() || dc > 512) return false;
    c.div_ids.resize(dc);
    for (uint16_t i = 0; i < dc; ++i) c.div_ids[i] = r.u32();
    uint16_t pc = r.u16();
    if (!r.ok() || pc > 256) return false;
    c.path_tiles.resize(pc);
    for (uint16_t i = 0; i < pc; ++i) c.path_tiles[i] = r.i32();
    c.text = r.str();
    if (c.text.size() > 128) c.text.resize(128);
    c.color = r.color4();

    c.target_nation = r.u16();
    c.third_nation = r.u16();
    c.proposal_id = r.u32();
    c.metal_amount = r.f32();
    c.energy_amount = r.f32();
    c.duration = r.f32();
    c.accept = (r.u8() != 0);
    if (!r.ok()) return false;
    if (!std::isfinite(c.split_light) || !std::isfinite(c.split_heavy) ||
        !std::isfinite(c.metal_amount) || !std::isfinite(c.energy_amount) ||
        !std::isfinite(c.duration) ||
        !std::isfinite(c.color.r) || !std::isfinite(c.color.g) ||
        !std::isfinite(c.color.b) || !std::isfinite(c.color.a)) {
        return false;
    }
    c.color.r = clamp_val(c.color.r, 0.0f, 1.0f);
    c.color.g = clamp_val(c.color.g, 0.0f, 1.0f);
    c.color.b = clamp_val(c.color.b, 0.0f, 1.0f);
    c.color.a = 1.0f;
    return true;
}

inline void write_lobby(ByteWriter& w, const LobbyState& ls) {
    w.u64(ls.world_cfg.seed);
    w.str(ls.world_cfg.seed_text);
    w.i32(ls.world_cfg.freq_n);
    w.i32(ls.world_cfg.num_nations);
    w.f32(ls.world_cfg.water_fraction);
    w.f32(ls.world_cfg.highland_fraction);
    w.f32(ls.world_cfg.neutral_fraction);
    w.f32(ls.world_cfg.continent_scale);
    w.f32(ls.world_cfg.polar_ocean_bias);
    w.f32(ls.world_cfg.deposit_richness_bias);
    w.u8(static_cast<uint8_t>(ls.world_cfg.economy_richness));
    w.f32(ls.rules.economy_output_mult);
    w.f32(ls.rules.economy_cost_mult);
    w.f32(ls.rules.capture_speed_mult);
    w.f32(ls.rules.ai_speed_mult);
    w.u8(ls.rules.nukes_enabled ? 1 : 0);
    w.u16(ls.rules.disabled_buildings_mask);
    w.u32(ls.rules.disabled_mechanics_mask);
    w.f32(ls.rules.doomstack_penalty_mult);
    w.f32(ls.rules.energy_deficit_penalty_mult);
    w.f32(ls.rules.air_flight_duration_mult);
    w.f32(ls.rules.air_cooldown_mult);
    w.f32(ls.rules.stabilization_cd_mult);
    w.f32(ls.rules.wall_defense_mult);
    w.f32(ls.rules.nap_duration_sec);
    w.f32(ls.rules.match_time_limit_sec);
    w.u8(ls.allow_midgame_join ? 1 : 0);
    w.u8(static_cast<uint8_t>(ls.difficulty));
    w.u8(ls.game_started ? 1 : 0);
    w.u8(ls.is_custom_scenario ? 1 : 0);
    w.str(ls.scenario_name);
    w.str(ls.room_name);
    w.str(ls.host_status);
    w.u16(ls.assigned_nation);
    w.u32(ls.assigned_peer_id);
    w.u16(static_cast<uint16_t>(ls.nations.size()));
    for (const auto& n : ls.nations) {
        w.u16(n.id);
        w.str(n.name);
        w.color4(n.color);
        w.u8(n.taken_by_player ? 1 : 0);
        w.u32(n.controller_peer_id);
        w.u8(n.disconnected_human ? 1 : 0);
        w.u8(n.playable ? 1 : 0);
    }
    w.u16(static_cast<uint16_t>(ls.participants.size()));
    for (const auto& p : ls.participants) {
        w.u32(p.peer_id);
        w.str(p.name);
        w.u16(p.nation_id);
        w.u8((p.is_host ? 1 : 0) | (p.is_ready ? 2 : 0) | (p.is_spectator ? 4 : 0) | (p.is_syncing_map ? 8 : 0));
    }
    w.u64(ls.world_hash);
    w.u32(ls.world_revision);
}

inline bool read_lobby(ByteReader& r, LobbyState& ls) {
    ls.world_cfg.seed = r.u64();
    ls.world_cfg.seed_text = r.str();
    ls.world_cfg.freq_n = r.i32();
    ls.world_cfg.num_nations = r.i32();
    ls.world_cfg.water_fraction = clamp_val(r.f32(), 0.0f, 1.0f);
    ls.world_cfg.highland_fraction = clamp_val(r.f32(), 0.0f, 1.0f);
    ls.world_cfg.neutral_fraction = clamp_val(r.f32(), 0.0f, 1.0f);
    ls.world_cfg.continent_scale = clamp_val(r.f32(), 0.4f, 2.4f);
    ls.world_cfg.polar_ocean_bias = clamp_val(r.f32(), 0.0f, 0.50f);
    ls.world_cfg.deposit_richness_bias = clamp_val(r.f32(), 0.0f, 2.0f);
    uint8_t eru = r.u8();
    ls.world_cfg.economy_richness = (eru <= 2) ? static_cast<EconomyRichness>(eru) : EconomyRichness::Normal;
    ls.rules.economy_output_mult = clamp_val(r.f32(), 0.25f, 4.0f);
    ls.rules.economy_cost_mult = clamp_val(r.f32(), 0.25f, 4.0f);
    ls.rules.capture_speed_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    ls.rules.ai_speed_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    ls.rules.nukes_enabled = (r.u8() != 0);
    ls.rules.disabled_buildings_mask = r.u16();
    ls.rules.disabled_mechanics_mask = r.u32();
    ls.rules.doomstack_penalty_mult = clamp_val(r.f32(), 0.0f, 2.5f);
    ls.rules.energy_deficit_penalty_mult = clamp_val(r.f32(), 0.0f, 2.0f);
    ls.rules.air_flight_duration_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    ls.rules.air_cooldown_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    ls.rules.stabilization_cd_mult = clamp_val(r.f32(), 0.0f, 3.0f);
    ls.rules.wall_defense_mult = clamp_val(r.f32(), 0.25f, 2.5f);
    ls.rules.nap_duration_sec = clamp_val(r.f32(), 60.0f, 900.0f);
    ls.rules.match_time_limit_sec = clamp_val(r.f32(), 0.0f, 7200.0f);
    ls.allow_midgame_join = (r.u8() != 0);
    uint8_t du = r.u8();
    ls.difficulty = (du <= 3) ? static_cast<AiDifficulty>(du) : AiDifficulty::Medium;
    ls.game_started = (r.u8() != 0);
    ls.is_custom_scenario = (r.u8() != 0);
    ls.scenario_name = r.str();
    ls.room_name = r.str();
    ls.host_status = r.str();
    ls.assigned_nation = r.u16();
    ls.assigned_peer_id = r.u32();
    uint16_t nc = r.u16();
    ls.nations.resize(nc);
    for (uint16_t i = 0; i < nc; ++i) {
        ls.nations[i].id = r.u16();
        ls.nations[i].name = r.str();
        ls.nations[i].color = r.color4();
        ls.nations[i].taken_by_player = (r.u8() != 0);
        ls.nations[i].controller_peer_id = r.u32();
        ls.nations[i].disconnected_human = (r.u8() != 0);
        ls.nations[i].playable = (r.u8() != 0);
    }
    uint16_t pc = r.u16();
    ls.participants.resize(pc);
    for (uint16_t i = 0; i < pc; ++i) {
        ls.participants[i].peer_id = r.u32();
        ls.participants[i].name = r.str();
        ls.participants[i].nation_id = r.u16();
        uint8_t pf = r.u8();
        ls.participants[i].is_host = (pf & 1) != 0;
        ls.participants[i].is_ready = (pf & 2) != 0;
        ls.participants[i].is_spectator = (pf & 4) != 0;
        ls.participants[i].is_syncing_map = (pf & 8) != 0;
    }
    if (r.remaining() >= 12) {
        ls.world_hash = r.u64();
        ls.world_revision = r.u32();
    } else {
        ls.world_hash = 0;
        ls.world_revision = 0;
    }
    return r.ok();
}

inline void write_snapshot(ByteWriter& w, const GameState& st) {
    w.f32(st.sim_time);
    w.u64(st.tick_count);
    w.u8(static_cast<uint8_t>(st.difficulty));
    w.u8(static_cast<uint8_t>(st.economy_richness));
    w.f32(st.rules.economy_output_mult);
    w.f32(st.rules.economy_cost_mult);
    w.f32(st.rules.capture_speed_mult);
    w.f32(st.rules.ai_speed_mult);
    w.u8(st.rules.nukes_enabled ? 1 : 0);
    w.u16(st.rules.disabled_buildings_mask);
    w.u32(st.rules.disabled_mechanics_mask);
    w.f32(st.rules.doomstack_penalty_mult);
    w.f32(st.rules.energy_deficit_penalty_mult);
    w.f32(st.rules.air_flight_duration_mult);
    w.f32(st.rules.air_cooldown_mult);
    w.f32(st.rules.stabilization_cd_mult);
    w.f32(st.rules.wall_defense_mult);
    w.f32(st.rules.nap_duration_sec);
    w.f32(st.rules.match_time_limit_sec);
    w.u8(st.host_sim_speed);
    w.u8(st.host_paused ? 1 : 0);
    w.u8(st.game_over ? 1 : 0);
    w.u16(st.winner_id);

    // Compact sparse dynamic tile data (5x-8x smaller over virtual LAN!)
    w.u32(static_cast<uint32_t>(st.tiles.size()));
    for (const auto& t : st.tiles) {
        uint8_t slot_mask = 0;
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (t.slots[s].type != BuildingType::None) slot_mask |= static_cast<uint8_t>(1u << s);
        }
        uint8_t tflags = 0;
        if (t.owner != kNeutralNation || t.zone_id != 0) tflags |= 1;
        if (t.capturing_nation != kNeutralNation || t.capture_progress > 0.0f) tflags |= 2;
        if (t.stabilization_timer > 0.0f || t.scorch_timer > 0.0f) tflags |= 4;
        if (slot_mask != 0) tflags |= 8;
        w.u8(tflags);
        if (tflags & 1) {
            w.u16(t.owner);
            w.u32(t.zone_id);
        }
        if (tflags & 2) {
            w.u16(t.capturing_nation);
            w.f32(t.capture_progress);
        }
        if (tflags & 4) {
            w.f32(t.stabilization_timer);
            w.f32(t.scorch_timer);
        }
        if (tflags & 8) {
            w.u8(slot_mask);
            for (int s = 0; s < kMaxBuildingSlots; ++s) {
                if ((slot_mask & (1u << s)) == 0) continue;
                const auto& sl = t.slots[s];
                w.u8(static_cast<uint8_t>(sl.type));
                w.f32(sl.build_progress);
                w.u8(sl.operational ? 1 : 0);
                w.f32(sl.prod_timer);
                w.u16(static_cast<uint16_t>(sl.queue_count));
                w.u16(static_cast<uint16_t>(sl.warhead_count));
                w.f32(sl.nuke_cooldown);
                w.u16(sl.slot_owner);
            }
        }
    }

    // Nations
    w.u16(static_cast<uint16_t>(st.nations.size()));
    for (const auto& n : st.nations) {
        w.u16(n.id);
        w.str(n.name);
        w.color4(n.color);
        w.u8(static_cast<uint8_t>(n.controller));
        w.u32(n.controller_peer_id);
        w.u8(n.disconnected_human ? 1 : 0);
        w.u8(n.alive ? 1 : 0);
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
        w.f32(n.infamy);
    }

    // Zones
    w.u32(static_cast<uint32_t>(st.zones.size()));
    for (const auto& z : st.zones) {
        w.u32(z.id);
        w.u16(z.local_index);
        w.u16(z.nation_id);
        w.f32(z.metal);
        w.f32(z.metal_cap);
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
        uint16_t pl = static_cast<uint16_t>(std::min<size_t>(d.path.size(), 64));
        w.u16(pl);
        for (uint16_t i = 0; i < pl; ++i) w.i32(d.path[i]);
        uint16_t wl = static_cast<uint16_t>(std::min<size_t>(d.waypoints.size(), 32));
        w.u16(wl);
        for (uint16_t i = 0; i < wl; ++i) w.i32(d.waypoints[i]);
    }

    // Air units
    w.u32(static_cast<uint32_t>(st.air_units.size()));
    for (const auto& a : st.air_units) {
        w.u32(a.id);
        w.u16(a.owner);
        w.u8(static_cast<uint8_t>(a.type));
        w.i32(a.home_tile);
        w.u8(static_cast<uint8_t>(a.home_slot));
        w.u8(static_cast<uint8_t>(a.state));
        w.i32(a.target_tile);
        w.i32(a.dest_airport_tile);
        w.vec3(a.pos_sphere);
        w.f32(a.flight_t);
        w.f32(a.cooldown);
        w.u32(a.embarked_div_id);
        w.f32(a.cargo_metal);
        w.f32(a.cargo_energy);
    }

    // Naval units
    w.u32(static_cast<uint32_t>(st.naval_units.size()));
    for (const auto& s : st.naval_units) {
        w.u32(s.id);
        w.u16(s.owner);
        w.u8(static_cast<uint8_t>(s.type));
        w.i32(s.home_tile);
        w.u8(static_cast<uint8_t>(s.home_slot));
        w.i32(s.current_tile);
        w.i32(s.next_tile);
        w.f32(s.move_progress);
        w.f32(s.hp);
        w.f32(s.max_hp);
        w.u8((s.logistics_active ? 1 : 0) | (s.logistics_returning ? 2 : 0));
        w.i32(s.logistics_dest_port);
        w.u32(s.embarked_div_id);
        w.i32(s.disembark_target_tile);
        w.f32(s.cargo_metal);
        w.f32(s.cargo_energy);
        w.i32(s.supply_drop_tile);
        w.f32(s.supply_drop_cooldown);
        uint16_t spl = static_cast<uint16_t>(std::min<size_t>(s.path.size(), 32));
        w.u16(spl);
        for (uint16_t i = 0; i < spl; ++i) w.i32(s.path[i]);
    }

    // Missiles
    w.u32(static_cast<uint32_t>(st.missiles.size()));
    for (const auto& m : st.missiles) {
        w.u32(m.id);
        w.u16(m.owner);
        w.i32(m.launch_tile);
        w.i32(m.target_tile);
        w.f32(m.progress);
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
        w.u16(static_cast<uint16_t>(b.vehicle_count));
        uint16_t rlen = static_cast<uint16_t>(std::min<size_t>(b.route_tiles.size(), 128));
        w.u16(rlen);
        for (uint16_t i = 0; i < rlen; ++i) w.i32(b.route_tiles[i]);
    }

    // Diplomacy state synced every snapshot
    st.diplomacy.write_to(w);
    for (const auto& pr : st.diplomacy.proposals) {
        uint16_t tcnt = static_cast<uint16_t>(std::min<size_t>(pr.tiles.size(), 128));
        w.u16(tcnt);
        for (uint16_t i = 0; i < tcnt; ++i) w.i32(pr.tiles[i]);
    }
    for (const auto& dp : st.diplomacy.pairs) {
        w.f32(dp.trust);
        w.f32(dp.grievance);
        w.f32(dp.tribute_opinion);
        w.f32(dp.nap_cooldown);
        w.f32(dp.proposal_cooldown);
        w.f32(dp.border_friction);
    }

    // Recent diplomatic / network events (last 8)
    uint8_t ev_cnt = static_cast<uint8_t>(std::min<size_t>(st.diplomacy.recent_events.size(), 8));
    w.u8(ev_cnt);
    size_t ev_start = st.diplomacy.recent_events.size() - ev_cnt;
    for (size_t i = ev_start; i < st.diplomacy.recent_events.size(); ++i) {
        w.str(st.diplomacy.recent_events[i]);
    }

    // Active VFX events (up to 32 newest)
    uint8_t vfx_cnt = static_cast<uint8_t>(std::min<size_t>(st.vfx_events.size(), 32));
    w.u8(vfx_cnt);
    size_t vfx_start = st.vfx_events.size() - vfx_cnt;
    for (size_t i = vfx_start; i < st.vfx_events.size(); ++i) {
        const auto& v = st.vfx_events[i];
        w.u32(v.id);
        w.u8(static_cast<uint8_t>(v.type));
        w.vec3(v.from_pos);
        w.vec3(v.to_pos);
        w.color4(v.color);
        w.f32(v.age);
        w.f32(v.duration);
    }

    // Compact stats history (last up to 36 samples) & action history (last up to 40 events)
    uint8_t sh_cnt = static_cast<uint8_t>(std::min<size_t>(st.stats_history.size(), 36));
    w.u8(sh_cnt);
    size_t sh_start = st.stats_history.size() - sh_cnt;
    for (size_t i = sh_start; i < st.stats_history.size(); ++i) {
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
        }
    }
    uint8_t ah_cnt = static_cast<uint8_t>(std::min<size_t>(st.action_history.size(), 40));
    w.u8(ah_cnt);
    size_t ah_start = st.action_history.size() - ah_cnt;
    for (size_t i = ah_start; i < st.action_history.size(); ++i) {
        const auto& ev = st.action_history[i];
        w.f32(ev.sim_time);
        w.u8(static_cast<uint8_t>(ev.category));
        w.u16(ev.nation_id);
        w.str(ev.text);
    }

    // Active planet & compact custom unit / transit snapshot
    w.str(st.active_planet_id);
    uint8_t cu_cnt = static_cast<uint8_t>(std::min<size_t>(st.custom_units.size(), 128));
    w.u8(cu_cnt);
    for (uint8_t i = 0; i < cu_cnt; ++i) {
        const auto& u = st.custom_units[i];
        w.u32(u.id);
        w.str(u.type_id);
        w.u16(u.owner);
        w.str(u.planet_id);
        w.i32(u.tile);
        w.i32(u.target_tile);
        w.vec3(u.pos_sphere);
        w.f32(u.hp);
        w.f32(u.max_hp);
    }
    w.u8(static_cast<uint8_t>(std::min<size_t>(st.transits.size(), 64)));

    // Schema v13+ snapshot tail: sparse auto-production settings & active resource obligations
    std::vector<std::pair<TileId, int>> ap_slots;
    for (const auto& t : st.tiles) {
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            const auto& sl = t.slots[s];
            if (sl.auto_produce || sl.auto_unit_type != 0 || sl.auto_limit != 0 || sl.auto_metal_reserve > 0.0f) {
                ap_slots.emplace_back(t.id, s);
            }
        }
    }
    uint16_t ap_cnt = static_cast<uint16_t>(std::min<size_t>(ap_slots.size(), 2000));
    w.u16(ap_cnt);
    for (uint16_t i = 0; i < ap_cnt; ++i) {
        TileId tid = ap_slots[i].first;
        int s = ap_slots[i].second;
        const auto& sl = st.tiles[static_cast<size_t>(tid)].slots[s];
        w.i32(tid);
        w.u8(static_cast<uint8_t>(s));
        w.u8((sl.auto_produce ? 1 : 0));
        w.u8(sl.auto_unit_type);
        w.u8(sl.auto_limit);
        w.f32(sl.auto_metal_reserve);
    }
    w.u32(st.diplomacy.next_obligation_id);
    uint8_t ob_cnt = static_cast<uint8_t>(std::min<size_t>(st.diplomacy.obligations.size(), 64));
    w.u8(ob_cnt);
    for (uint8_t i = 0; i < ob_cnt; ++i) {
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

    // Modding v3 sync tail: nation textures, audio loops/events, and shared mod storage
    uint16_t ntex_cnt = 0;
    for (const auto& n : st.nations) {
        if (!n.texture_id.empty() || n.texture_mode != 0) ++ntex_cnt;
    }
    ntex_cnt = static_cast<uint16_t>(std::min<uint16_t>(ntex_cnt, 128));
    w.u16(ntex_cnt);
    uint16_t ntex_written = 0;
    for (const auto& n : st.nations) {
        if (ntex_written >= ntex_cnt) break;
        if (n.texture_id.empty() && n.texture_mode == 0) continue;
        w.u16(n.id);
        w.str(n.texture_id.substr(0, 64));
        w.u8(n.texture_mode == 1 ? 1 : 0);
        ++ntex_written;
    }
    uint8_t ls_cnt = static_cast<uint8_t>(std::min<size_t>(st.active_loop_sounds.size(), 16));
    w.u8(ls_cnt);
    for (uint8_t i = 0; i < ls_cnt; ++i) {
        w.str(st.active_loop_sounds[i].cue.substr(0, 64));
        w.f32(clamp_val(st.active_loop_sounds[i].gain, 0.0f, 2.0f));
    }
    uint8_t se_cnt = static_cast<uint8_t>(std::min<size_t>(st.recent_sound_events.size(), 16));
    w.u8(se_cnt);
    size_t se_start = st.recent_sound_events.size() - se_cnt;
    for (size_t i = se_start; i < st.recent_sound_events.size(); ++i) {
        const auto& se = st.recent_sound_events[i];
        w.u32(se.seq);
        w.str(se.cue.substr(0, 64));
        w.f32(clamp_val(se.gain, 0.0f, 2.0f));
    }
    w.u32(st.shared_storage_rev);
    uint16_t kv_cnt = static_cast<uint16_t>(std::min<size_t>(st.shared_mod_storage.size(), 64));
    w.u16(kv_cnt);
    uint16_t kv_written = 0;
    for (const auto& [k, v] : st.shared_mod_storage) {
        if (kv_written >= kv_cnt) break;
        w.str(k.substr(0, 64));
        w.str(v.substr(0, 512));
        ++kv_written;
    }

    // Schema v15 snapshot tail: sparse per-tile recruitment pool/queues & war alerts
    std::vector<TileId> rec_tiles;
    for (const auto& t : st.tiles) {
        if (t.recruit_pool < kTileRecruitPoolMax - 0.01f ||
            t.recruit_queue_light > 0 || t.recruit_queue_heavy > 0 || t.recruit_active_type != 0) {
            rec_tiles.push_back(t.id);
        }
    }
    uint32_t rec_cnt = static_cast<uint32_t>(std::min<size_t>(rec_tiles.size(), 4000));
    w.u32(rec_cnt);
    for (uint32_t i = 0; i < rec_cnt; ++i) {
        const auto& t = st.tiles[static_cast<size_t>(rec_tiles[i])];
        w.i32(t.id);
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

    // Schema v16 snapshot tail: concurrent FIFO recruit orders
    w.u32(st.next_recruit_order_id);
    uint16_t ro_cnt = static_cast<uint16_t>(std::min<size_t>(st.recruit_orders.size(), 256));
    w.u16(ro_cnt);
    for (uint16_t i = 0; i < ro_cnt; ++i) {
        const auto& o = st.recruit_orders[i];
        w.u32(o.id);
        w.u16(o.owner);
        w.i32(o.tile);
        w.u8((o.is_heavy ? 1 : 0) | (o.active ? 2 : 0));
        w.f32(o.progress_timer);
    }

    // Schema v17 snapshot tail: disabled systems, custom resources, dynamic building slot IDs
    w.u32(st.disabled_sim_systems);
    uint8_t cr_cnt = static_cast<uint8_t>(std::min<size_t>(st.custom_resource_defs.size(), 32));
    w.u8(cr_cnt);
    for (uint8_t i = 0; i < cr_cnt; ++i) {
        const auto& cr = st.custom_resource_defs[i];
        w.str(cr.id);
        w.str(cr.name);
        w.str(cr.short_code);
        w.color4(cr.color);
        w.f32(cr.max_cap);
        w.u8(cr.show_in_hud ? 1 : 0);
    }
    uint16_t ncr_n = static_cast<uint16_t>(std::min<size_t>(st.nation_custom_resources.size(), 128));
    w.u16(ncr_n);
    uint16_t ncr_w = 0;
    for (const auto& [nid, rmap] : st.nation_custom_resources) {
        if (ncr_w++ >= ncr_n) break;
        w.u16(nid);
        uint8_t rn = static_cast<uint8_t>(std::min<size_t>(rmap.size(), 32));
        w.u8(rn);
        uint8_t rw = 0;
        for (const auto& [rid, val] : rmap) {
            if (rw++ >= rn) break;
            w.str(rid);
            w.f32(val);
        }
    }
    std::vector<std::tuple<TileId, uint8_t, std::string>> dslots;
    for (const auto& t : st.tiles) {
        for (int s = 0; s < kMaxBuildingSlots; ++s) {
            if (is_dynamic_building(t.slots[s].type) && !t.slots[s].custom_id.empty()) {
                dslots.emplace_back(t.id, static_cast<uint8_t>(s), t.slots[s].custom_id);
            }
        }
    }
    uint16_t ds_cnt = static_cast<uint16_t>(std::min<size_t>(dslots.size(), 2000));
    w.u16(ds_cnt);
    for (uint16_t i = 0; i < ds_cnt; ++i) {
        w.i32(std::get<0>(dslots[i]));
        w.u8(std::get<1>(dslots[i]));
        w.str(std::get<2>(dslots[i]));
    }
}

inline bool read_snapshot(ByteReader& r, GameState& st) {
    st.sim_time = r.f32();
    st.tick_count = r.u64();
    uint8_t du = r.u8();
    st.difficulty = (du <= 3) ? static_cast<AiDifficulty>(du) : AiDifficulty::Medium;
    uint8_t eru = r.u8();
    st.economy_richness = (eru <= 2) ? static_cast<EconomyRichness>(eru) : EconomyRichness::Normal;
    st.rules.economy_output_mult = clamp_val(r.f32(), 0.25f, 4.0f);
    st.rules.economy_cost_mult = clamp_val(r.f32(), 0.25f, 4.0f);
    st.rules.capture_speed_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    st.rules.ai_speed_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    st.rules.nukes_enabled = (r.u8() != 0);
    st.rules.disabled_buildings_mask = r.u16();
    st.rules.disabled_mechanics_mask = r.u32();
    st.rules.doomstack_penalty_mult = clamp_val(r.f32(), 0.0f, 2.5f);
    st.rules.energy_deficit_penalty_mult = clamp_val(r.f32(), 0.0f, 2.0f);
    st.rules.air_flight_duration_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    st.rules.air_cooldown_mult = clamp_val(r.f32(), 0.25f, 3.0f);
    st.rules.stabilization_cd_mult = clamp_val(r.f32(), 0.0f, 3.0f);
    st.rules.wall_defense_mult = clamp_val(r.f32(), 0.25f, 2.5f);
    st.rules.nap_duration_sec = clamp_val(r.f32(), 60.0f, 900.0f);
    st.rules.match_time_limit_sec = clamp_val(r.f32(), 0.0f, 7200.0f);
    uint8_t hspd = r.u8();
    st.host_sim_speed = (hspd == 1 || hspd == 2 || hspd == 4 || hspd == 8 || hspd == 16) ? hspd : 1;
    st.host_paused = (r.u8() != 0);
    st.game_over = (r.u8() != 0);
    st.winner_id = r.u16();

    uint32_t tc = r.u32();
    if (!r.ok() || tc != st.tiles.size()) return false;
    for (uint32_t i = 0; i < tc; ++i) {
        auto& t = st.tiles[i];
        uint8_t tflags = r.u8();
        if (tflags & 1) {
            t.owner = r.u16();
            t.zone_id = r.u32();
        } else {
            t.owner = kNeutralNation;
            t.zone_id = 0;
        }
        if (tflags & 2) {
            t.capturing_nation = r.u16();
            t.capture_progress = r.f32();
        } else {
            t.capturing_nation = kNeutralNation;
            t.capture_progress = 0.0f;
        }
        if (tflags & 4) {
            t.stabilization_timer = r.f32();
            t.scorch_timer = r.f32();
        } else {
            t.stabilization_timer = 0.0f;
            t.scorch_timer = 0.0f;
        }
        for (int s = 0; s < kMaxBuildingSlots; ++s) t.slots[s] = BuildingSlot{};
        if (tflags & 8) {
            uint8_t slot_mask = r.u8();
            for (int s = 0; s < kMaxBuildingSlots; ++s) {
                if ((slot_mask & (1u << s)) == 0) continue;
                auto& sl = t.slots[s];
                uint8_t raw_bt = r.u8();
                if (raw_bt >= kMaxBuildingTypes) return false;
                sl.type = static_cast<BuildingType>(raw_bt);
                sl.build_progress = r.f32();
                sl.operational = (r.u8() != 0);
                sl.prod_timer = r.f32();
                sl.queue_count = r.u16();
                sl.warhead_count = r.u16();
                sl.nuke_cooldown = r.f32();
                sl.slot_owner = r.u16();
            }
        }
    }

    uint16_t nc = r.u16();
    if (!r.ok() || nc > 128) return false;
    st.nations.resize(nc);
    for (uint16_t i = 0; i < nc; ++i) {
        auto& n = st.nations[i];
        n.id = r.u16();
        n.name = r.str();
        n.color = r.color4();
        uint8_t cu = r.u8();
        n.controller = (cu == 1) ? ControllerType::Human : ControllerType::AI;
        n.controller_peer_id = r.u32();
        n.disconnected_human = (r.u8() != 0);
        n.alive = (r.u8() != 0);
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
        n.infamy = clamp_val(r.f32(), 0.0f, 100.0f);
    }

    uint32_t zc = r.u32();
    if (!r.ok() || zc > 2000) return false;
    st.zones.resize(zc);
    for (uint32_t i = 0; i < zc; ++i) {
        auto& z = st.zones[i];
        z.id = r.u32();
        z.local_index = std::max<uint16_t>(1, r.u16());
        z.nation_id = r.u16();
        z.tiles.clear();
        z.metal = r.f32();
        z.metal_cap = std::max(kBaseMetalCap, r.f32());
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
        uint8_t flags = r.u8();
        z.is_isolated = (flags & 1) != 0;
        z.has_airport = (flags & 2) != 0;
        z.has_seaport = (flags & 4) != 0;
    }
    for (const auto& t : st.tiles) {
        if (t.zone_id != 0) {
            if (auto* z = st.find_zone(t.zone_id)) z->tiles.push_back(t.id);
        }
    }

    uint32_t dc = r.u32();
    if (!r.ok() || dc > 5000) return false;
    st.divisions.resize(dc);
    for (uint32_t i = 0; i < dc; ++i) {
        auto& d = st.divisions[i];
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
        for (uint16_t j = 0; j < pl; ++j) d.path[j] = r.i32();
        uint16_t wl = r.u16();
        d.waypoints.resize(wl);
        for (uint16_t j = 0; j < wl; ++j) d.waypoints[j] = r.i32();
    }

    uint32_t ac = r.u32();
    if (!r.ok() || ac > 2000) return false;
    st.air_units.resize(ac);
    for (uint32_t i = 0; i < ac; ++i) {
        auto& a = st.air_units[i];
        a.id = r.u32();
        a.owner = r.u16();
        a.type = static_cast<AirUnitType>(r.u8());
        a.home_tile = r.i32();
        a.home_slot = r.u8();
        a.state = static_cast<AirState>(r.u8());
        a.target_tile = r.i32();
        a.dest_airport_tile = r.i32();
        a.pos_sphere = r.vec3();
        a.flight_t = r.f32();
        a.cooldown = r.f32();
        a.embarked_div_id = r.u32();
        a.cargo_metal = std::max(0.0f, r.f32());
        a.cargo_energy = std::max(0.0f, r.f32());
    }

    uint32_t sc = r.u32();
    if (!r.ok() || sc > 2000) return false;
    st.naval_units.resize(sc);
    for (uint32_t i = 0; i < sc; ++i) {
        auto& s = st.naval_units[i];
        s.id = r.u32();
        s.owner = r.u16();
        s.type = static_cast<NavalUnitType>(r.u8());
        s.home_tile = r.i32();
        s.home_slot = r.u8();
        s.current_tile = r.i32();
        s.next_tile = r.i32();
        s.move_progress = r.f32();
        s.hp = r.f32();
        s.max_hp = r.f32();
        uint8_t sflags = r.u8();
        s.logistics_active = (sflags & 1) != 0;
        s.logistics_returning = (sflags & 2) != 0;
        s.logistics_dest_port = r.i32();
        s.embarked_div_id = r.u32();
        s.disembark_target_tile = r.i32();
        s.cargo_metal = std::max(0.0f, r.f32());
        s.cargo_energy = std::max(0.0f, r.f32());
        s.supply_drop_tile = r.i32();
        s.supply_drop_cooldown = std::max(0.0f, r.f32());
        uint16_t spl = r.u16();
        s.path.resize(spl);
        for (uint16_t j = 0; j < spl; ++j) s.path[j] = r.i32();
    }

    uint32_t mc = r.u32();
    if (!r.ok() || mc > 500) return false;
    st.missiles.resize(mc);
    for (uint32_t i = 0; i < mc; ++i) {
        auto& m = st.missiles[i];
        m.id = r.u32();
        m.owner = r.u16();
        m.launch_tile = r.i32();
        m.target_tile = r.i32();
        m.progress = r.f32();
    }

    uint32_t bc = r.u32();
    if (!r.ok() || bc > 2000) return false;
    st.logistics_bridges.resize(bc);
    for (uint32_t i = 0; i < bc; ++i) {
        auto& b = st.logistics_bridges[i];
        b.owner = r.u16();
        b.from_zone = r.u32();
        b.to_zone = r.u32();
        b.from_tile = r.i32();
        b.to_tile = r.i32();
        b.is_sea = (r.u8() != 0);
        b.metal_rate = r.f32();
        b.energy_rate = r.f32();
        b.vehicle_count = r.u16();
        uint16_t rlen = r.u16();
        b.route_tiles.resize(rlen);
        for (uint16_t j = 0; j < rlen; ++j) b.route_tiles[j] = r.i32();
    }

    if (!st.diplomacy.read_from(r)) return false;
    for (auto& pr : st.diplomacy.proposals) {
        uint16_t tcnt = r.u16();
        if (tcnt > 128) return false;
        pr.tiles.resize(tcnt);
        for (uint16_t i = 0; i < tcnt; ++i) pr.tiles[i] = r.i32();
    }
    for (auto& dp : st.diplomacy.pairs) {
        dp.trust = clamp_val(r.f32(), 0.0f, 35.0f);
        dp.grievance = clamp_val(r.f32(), -100.0f, 0.0f);
        dp.tribute_opinion = clamp_val(r.f32(), 0.0f, kMaxTributeOpinion);
        dp.nap_cooldown = std::max(0.0f, r.f32());
        dp.proposal_cooldown = std::max(0.0f, r.f32());
        dp.border_friction = clamp_val(r.f32(), -30.0f, 0.0f);
    }

    uint8_t ev_cnt = r.u8();
    st.diplomacy.recent_events.clear();
    for (uint8_t i = 0; i < ev_cnt; ++i) {
        st.diplomacy.recent_events.push_back(r.str());
    }

    uint8_t vfx_cnt = r.u8();
    std::vector<VfxEvent> next_vfx;
    next_vfx.reserve(vfx_cnt);
    for (uint8_t i = 0; i < vfx_cnt; ++i) {
        VfxEvent v;
        v.id = r.u32();
        v.type = static_cast<VfxType>(r.u8());
        v.from_pos = r.vec3();
        v.to_pos = r.vec3();
        v.color = r.color4();
        v.age = r.f32();
        v.duration = r.f32();
        for (const auto& cur : st.vfx_events) {
            if (cur.id == v.id) {
                v.age = std::max(v.age, cur.age);
                break;
            }
        }
        if (v.age < v.duration) next_vfx.push_back(v);
    }
    st.vfx_events = std::move(next_vfx);

    uint8_t sh_cnt = r.u8();
    st.stats_history.resize(sh_cnt);
    for (uint8_t i = 0; i < sh_cnt; ++i) {
        auto& s = st.stats_history[i];
        s.sim_time = r.f32();
        uint16_t np = r.u16();
        s.nations.resize(np);
        for (uint16_t k = 0; k < np; ++k) {
            auto& pt = s.nations[k];
            pt.nation_id = r.u16();
            pt.tile_count = r.i32();
            pt.army_power = r.f32();
            pt.metal_rate = r.f32();
            pt.energy_net = r.f32();
        }
    }
    uint8_t ah_cnt = r.u8();
    st.action_history.resize(ah_cnt);
    for (uint8_t i = 0; i < ah_cnt; ++i) {
        auto& ev = st.action_history[i];
        ev.sim_time = r.f32();
        uint8_t cat = r.u8();
        ev.category = (cat <= 3) ? static_cast<HistoryCategory>(cat) : HistoryCategory::Diplomacy;
        ev.nation_id = r.u16();
        ev.text = r.str();
    }

    if (r.remaining() > 0) {
        std::string ap = r.str();
        if (!ap.empty()) st.active_planet_id = ap;
        uint8_t cu_cnt = r.u8();
        if (r.ok() && cu_cnt <= 128) {
            st.custom_units.resize(cu_cnt);
            for (uint8_t i = 0; i < cu_cnt; ++i) {
                auto& u = st.custom_units[i];
                u.id = r.u32();
                u.type_id = r.str();
                u.owner = r.u16();
                u.planet_id = r.str();
                u.tile = r.i32();
                u.target_tile = r.i32();
                u.pos_sphere = r.vec3();
                u.hp = r.f32();
                u.max_hp = r.f32();
            }
            (void)r.u8();
        }
    }
    if (r.remaining() > 0) {
        uint16_t ap_cnt = r.u16();
        if (!r.ok() || ap_cnt > 2000) return false;
        for (uint16_t i = 0; i < ap_cnt; ++i) {
            TileId tid = r.i32();
            uint8_t s = r.u8();
            uint8_t flags = r.u8();
            uint8_t ut = r.u8();
            uint8_t lim = r.u8();
            float res = std::max(0.0f, r.f32());
            if (!r.ok()) return false;
            if (tid >= 0 && tid < static_cast<TileId>(st.tiles.size()) && s < kMaxBuildingSlots) {
                auto& sl = st.tiles[static_cast<size_t>(tid)].slots[s];
                sl.auto_produce = (flags & 1) != 0;
                sl.auto_unit_type = std::min<uint8_t>(ut, 2);
                sl.auto_limit = std::min<uint8_t>(lim, 50);
                sl.auto_metal_reserve = clamp_val(res, 0.0f, 10000.0f);
            }
        }
        st.diplomacy.next_obligation_id = r.u32();
        uint8_t ob_cnt = r.u8();
        if (!r.ok() || ob_cnt > 64) return false;
        st.diplomacy.obligations.resize(ob_cnt);
        for (uint8_t i = 0; i < ob_cnt; ++i) {
            auto& ob = st.diplomacy.obligations[i];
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
    }
    if (r.remaining() > 0) {
        uint16_t ntex_cnt = r.u16();
        if (!r.ok() || ntex_cnt > 128) return false;
        std::unordered_map<NationId, std::pair<std::string, uint8_t>> ntex_map;
        ntex_map.reserve(ntex_cnt);
        for (uint16_t i = 0; i < ntex_cnt; ++i) {
            NationId nid = r.u16();
            std::string tid = r.str();
            uint8_t mode = (r.u8() == 1) ? 1 : 0;
            if (!r.ok()) return false;
            ntex_map[nid] = {tid.substr(0, 64), mode};
        }
        bool tex_changed = false;
        for (auto& n : st.nations) {
            auto it = ntex_map.find(n.id);
            const std::string want_tid = (it != ntex_map.end()) ? it->second.first : std::string{};
            const uint8_t want_mode = (it != ntex_map.end()) ? it->second.second : 0;
            if (n.texture_id != want_tid || n.texture_mode != want_mode) {
                n.texture_id = want_tid;
                n.texture_mode = want_mode;
                tex_changed = true;
            }
        }
        if (tex_changed) ++st.nation_tex_revision;

        uint8_t ls_cnt = r.u8();
        if (!r.ok() || ls_cnt > 16) return false;
        st.active_loop_sounds.clear();
        for (uint8_t i = 0; i < ls_cnt; ++i) {
            std::string cue = r.str();
            float gain = clamp_val(r.f32(), 0.0f, 2.0f);
            if (!r.ok()) return false;
            if (!cue.empty()) st.active_loop_sounds.push_back({cue.substr(0, 64), gain});
        }

        uint8_t se_cnt = r.u8();
        if (!r.ok() || se_cnt > 16) return false;
        st.recent_sound_events.clear();
        for (uint8_t i = 0; i < se_cnt; ++i) {
            uint32_t seq = r.u32();
            std::string cue = r.str();
            float gain = clamp_val(r.f32(), 0.0f, 2.0f);
            if (!r.ok()) return false;
            if (!cue.empty()) st.recent_sound_events.push_back({seq, cue.substr(0, 64), gain});
        }

        uint32_t rev = r.u32();
        uint16_t kv_cnt = r.u16();
        if (!r.ok() || kv_cnt > 64) return false;
        st.shared_mod_storage.clear();
        for (uint16_t i = 0; i < kv_cnt; ++i) {
            std::string k = r.str();
            std::string v = r.str();
            if (!r.ok()) return false;
            if (!k.empty()) st.shared_mod_storage[k.substr(0, 64)] = v.substr(0, 512);
        }
        st.shared_storage_rev = rev;
    }
    if (r.remaining() > 0) {
        for (auto& t : st.tiles) {
            t.recruit_pool = kTileRecruitPoolMax;
            t.recruit_queue_light = 0;
            t.recruit_queue_heavy = 0;
            t.recruit_active_type = 0;
            t.recruit_timer = 0.0f;
        }
        uint32_t rec_cnt = r.u32();
        if (!r.ok() || rec_cnt > 4000) return false;
        for (uint32_t i = 0; i < rec_cnt; ++i) {
            TileId tid = r.i32();
            float pool = clamp_val(r.f32(), 0.0f, kTileRecruitPoolMax);
            uint8_t ql = r.u8();
            uint8_t qh = r.u8();
            uint8_t at = r.u8();
            float rtm = std::max(0.0f, r.f32());
            if (!r.ok()) return false;
            if (tid >= 0 && tid < static_cast<TileId>(st.tiles.size())) {
                auto& t = st.tiles[static_cast<size_t>(tid)];
                t.recruit_pool = pool;
                t.recruit_queue_light = std::min<uint8_t>(ql, 16);
                t.recruit_queue_heavy = std::min<uint8_t>(qh, 16);
                t.recruit_active_type = (at <= 2) ? at : 0;
                t.recruit_timer = rtm;
            }
        }
        st.diplomacy.next_war_alert_id = std::max<uint32_t>(1, r.u32());
        uint8_t wa_cnt = r.u8();
        if (!r.ok() || wa_cnt > 32) return false;
        st.diplomacy.war_alerts.resize(wa_cnt);
        for (uint8_t i = 0; i < wa_cnt; ++i) {
            auto& wa = st.diplomacy.war_alerts[i];
            wa.id = r.u32();
            wa.aggressor = r.u16();
            wa.defender = r.u16();
            wa.time_remaining = std::max(0.0f, r.f32());
            wa.total_time = std::max(1.0f, r.f32());
        }
    }
    if (r.remaining() > 0) {
        st.next_recruit_order_id = std::max<uint32_t>(1, r.u32());
        uint16_t ro_cnt = r.u16();
        if (!r.ok() || ro_cnt > 256) return false;
        st.recruit_orders.resize(ro_cnt);
        for (uint16_t i = 0; i < ro_cnt; ++i) {
            auto& o = st.recruit_orders[i];
            o.id = r.u32();
            o.owner = r.u16();
            o.tile = r.i32();
            uint8_t fl = r.u8();
            o.is_heavy = (fl & 1) != 0;
            o.active = (fl & 2) != 0;
            o.progress_timer = std::max(0.0f, r.f32());
            if (!r.ok()) return false;
        }
        sync_tile_recruit_mirrors(st);
    }
    if (r.remaining() > 0) {
        st.disabled_sim_systems = r.u32();
        uint8_t cr_cnt = r.u8();
        if (!r.ok() || cr_cnt > 32) return false;
        st.custom_resource_defs.clear();
        for (uint8_t i = 0; i < cr_cnt; ++i) {
            CustomResourceDef cr;
            cr.id = r.str().substr(0, 48);
            cr.name = r.str().substr(0, 40);
            cr.short_code = r.str().substr(0, 6);
            cr.color = r.color4();
            cr.max_cap = std::max(0.0f, r.f32());
            cr.show_in_hud = (r.u8() != 0);
            if (!r.ok()) return false;
            if (!cr.id.empty()) st.custom_resource_defs.push_back(std::move(cr));
        }
        uint16_t ncr_n = r.u16();
        if (!r.ok() || ncr_n > 128) return false;
        st.nation_custom_resources.clear();
        for (uint16_t i = 0; i < ncr_n; ++i) {
            NationId nid = r.u16();
            uint8_t rn = r.u8();
            if (!r.ok() || rn > 32) return false;
            for (uint8_t j = 0; j < rn; ++j) {
                std::string rid = r.str().substr(0, 48);
                float val = r.f32();
                if (!r.ok()) return false;
                if (!rid.empty() && std::isfinite(val)) {
                    st.nation_custom_resources[nid][rid] = std::max(0.0f, val);
                }
            }
        }
        uint16_t ds_cnt = r.u16();
        if (!r.ok() || ds_cnt > 2000) return false;
        for (uint16_t i = 0; i < ds_cnt; ++i) {
            TileId tid = r.i32();
            uint8_t s = r.u8();
            std::string cid = r.str().substr(0, 48);
            if (!r.ok()) return false;
            if (tid >= 0 && tid < static_cast<TileId>(st.tiles.size()) && s < kMaxBuildingSlots) {
                st.tiles[static_cast<size_t>(tid)].slots[s].custom_id = std::move(cid);
            }
        }
    }
    st.sanitize_divisions();
    return r.ok();
}

inline void write_mod_state_delta(ByteWriter& w, const GameState& st,
                                  NationId for_nation, bool is_spectator,
                                  uint32_t since_rep_rev, uint32_t since_data_rev,
                                  bool full_sync) {
    w.u8(full_sync ? 1 : 0);
    w.u32(st.replicated_state_rev);

    // Filter replicated keys strictly by private visibility (anti-maphack).
    std::vector<std::pair<std::string, const ReplicatedModEntry*>> updates;
    for (const auto& [k, ent] : st.replicated_mod_state) {
        bool visible = (ent.visibility_nation == 0) ||
                       (!is_spectator && ent.visibility_nation == for_nation);
        if (!visible) continue;
        if (full_sync || ent.rev > since_rep_rev) {
            updates.emplace_back(k, &ent);
        }
    }
    uint16_t up_cnt = static_cast<uint16_t>(std::min<size_t>(updates.size(), 1024));
    w.u16(up_cnt);
    for (uint16_t i = 0; i < up_cnt; ++i) {
        w.str(updates[i].first);
        w.str(updates[i].second->value);
        w.u32(updates[i].second->rev);
        w.u16(updates[i].second->visibility_nation);
    }

    std::vector<std::string> tombstones;
    if (!full_sync) {
        for (const auto& dk : st.replicated_deleted_keys) {
            if (dk.rev > since_rep_rev) tombstones.push_back(dk.key);
        }
    }
    uint16_t del_cnt = static_cast<uint16_t>(std::min<size_t>(tombstones.size(), 512));
    w.u16(del_cnt);
    for (uint16_t i = 0; i < del_cnt; ++i) {
        w.str(tombstones[i]);
    }

    bool send_tn = full_sync || (st.tile_nation_data_rev > since_data_rev);
    w.u8(send_tn ? 1 : 0);
    w.u32(st.tile_nation_data_rev);
    if (send_tn) {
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
    }
}

inline bool apply_mod_state_delta(ByteReader& r, GameState& st) {
    bool full_clear = (r.u8() != 0);
    uint32_t rep_rev = r.u32();
    uint16_t up_cnt = r.u16();
    if (!r.ok() || up_cnt > 1024) return false;
    if (full_clear) st.replicated_mod_state.clear();
    for (uint16_t i = 0; i < up_cnt; ++i) {
        std::string k = r.str().substr(0, 96);
        std::string v = r.str().substr(0, 2048);
        uint32_t rev = r.u32();
        NationId vis = r.u16();
        if (!r.ok()) return false;
        if (!k.empty()) {
            st.replicated_mod_state[k] = ReplicatedModEntry{std::move(v), rev, vis};
        }
    }
    uint16_t del_cnt = r.u16();
    if (!r.ok() || del_cnt > 512) return false;
    for (uint16_t i = 0; i < del_cnt; ++i) {
        std::string dk = r.str();
        if (!r.ok()) return false;
        st.replicated_mod_state.erase(dk);
    }
    st.replicated_state_rev = rep_rev;

    bool has_tn = (r.u8() != 0);
    uint32_t tn_rev = r.u32();
    if (!r.ok()) return false;
    if (has_tn) {
        uint32_t td_cnt = r.u32();
        if (!r.ok() || td_cnt > 4096) return false;
        st.tile_mod_data.clear();
        for (uint32_t i = 0; i < td_cnt; ++i) {
            TileId tid = r.i32();
            uint16_t kvn = r.u16();
            if (!r.ok() || kvn > 32) return false;
            for (uint16_t j = 0; j < kvn; ++j) {
                std::string k = r.str().substr(0, 64);
                std::string v = r.str().substr(0, 512);
                if (!r.ok()) return false;
                if (tid >= 0 && tid < static_cast<TileId>(st.tiles.size()) && !k.empty()) {
                    st.tile_mod_data[tid][k] = std::move(v);
                }
            }
        }
        uint16_t nd_cnt = r.u16();
        if (!r.ok() || nd_cnt > 128) return false;
        st.nation_mod_data.clear();
        for (uint16_t i = 0; i < nd_cnt; ++i) {
            NationId nid = r.u16();
            uint16_t kvn = r.u16();
            if (!r.ok() || kvn > 64) return false;
            for (uint16_t j = 0; j < kvn; ++j) {
                std::string k = r.str().substr(0, 64);
                std::string v = r.str().substr(0, 512);
                if (!r.ok()) return false;
                if (!k.empty()) st.nation_mod_data[nid][k] = std::move(v);
            }
        }
        st.tile_nation_data_rev = tn_rev;
    }
    return r.ok();
}

} // namespace ch::net
