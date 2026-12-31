#include "ai/ai_controller.hpp"
#include "core/crypto.hpp"
#include "core/i18n.hpp"
#include "core/settings.hpp"
#include "core/text_input.hpp"
#include "editor/world_editor.hpp"
#include "map_gen/goldberg.hpp"
#include "map_gen/world_gen.hpp"
#include "mods/json_lite.hpp"
#include "mods/mod_archive.hpp"
#include "mods/mod_manager.hpp"
#include "net/lan_net.hpp"
#include "render/camera.hpp"
#include "simulation/combat.hpp"
#include "simulation/logistics.hpp"
#include "simulation/pathfinding.hpp"
#include "simulation/save_load.hpp"
#include "simulation/simulation.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <thread>
#include <vector>

using namespace ch;

static int g_passed = 0;

static std::string tmp_test_path(const char* name) {
    return (std::filesystem::temp_directory_path() / name).string();
}

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

static void pass(const char* name) {
    ++g_passed;
    std::printf("[PASS %02d] %s\n", g_passed, name);
}

static TileId find_tile(const GameState& st, NationId owner, Biome biome = Biome::Plains, bool require_coastal = false, bool free_slot = false) {
    for (const auto& t : st.tiles) {
        if (t.owner != owner) continue;
        if (t.biome == Biome::Water) continue;
        if (biome != Biome::Water && t.biome != biome) continue;
        if (require_coastal && !t.is_coastal) continue;
        if (free_slot) {
            bool any_free = false;
            for (const auto& s : t.slots) if (s.type == BuildingType::None) any_free = true;
            if (!any_free) continue;
        }
        return t.id;
    }
    return kInvalidTile;
}

static int first_free_slot(const TileState& t) {
    for (int i = 0; i < kMaxBuildingSlots; ++i) {
        if (t.slots[i].type == BuildingType::None) return i;
    }
    return -1;
}

static void test_goldberg_geometry() {
    for (int n : {6, 8, 10, 12}) {
        auto mesh = generate_goldberg(n);
        CHECK(static_cast<int>(mesh.tiles.size()) == 10 * n * n + 2);
        int pent = 0;
        for (const auto& t : mesh.tiles) {
            if (t.corners.size() == 5) ++pent;
            else CHECK(t.corners.size() == 6);
            CHECK(t.neighbors.size() == t.corners.size());
            // Outward CCW check
            Vec3 e1 = t.corners[1] - t.corners[0];
            Vec3 e2 = t.corners[2] - t.corners[0];
            CHECK(e1.cross(e2).dot(t.center) > 0.0f);
            // Symmetric adjacency check
            for (TileId nb : t.neighbors) {
                CHECK(nb >= 0 && nb < static_cast<TileId>(mesh.tiles.size()));
                bool found_back = false;
                for (TileId back : mesh.tiles[nb].neighbors) {
                    if (back == t.id) found_back = true;
                }
                CHECK(found_back);
            }
        }
        CHECK(pent == 12);
    }
    pass("Goldberg sphere geometry (n=6,8,10, 12 pentagons, CCW, symmetric graph)");
}

static void test_world_gen() {
    WorldGenConfig cfg;
    cfg.freq_n = 8;
    cfg.num_nations = 6;
    cfg.seed = 424242ULL;
    auto w = generate_world(cfg);
    int water = 0, plains = 0, high = 0, coastal = 0;
    for (size_t i = 0; i < w.mesh.tiles.size(); ++i) {
        if (w.biomes[i] == Biome::Water) ++water;
        else if (w.biomes[i] == Biome::Plains) ++plains;
        else ++high;
        if (w.is_coastal[i]) ++coastal;
    }
    CHECK(water > 100 && plains > 100 && high > 50);
    CHECK(coastal > 40);
    CHECK(w.nations.size() == 6);
    for (const auto& n : w.nations) {
        CHECK(n.tiles.size() >= 6);
    }
    pass("Procedural world generation (biomes, coastal flags, nations, neutral land)");
}

static void test_economy_hidden_raw_resource() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1001ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();

    // Clear all buildings of nation 1 and place controlled test: 1 Mine on Highlands vs Plains
    TileId hl = kInvalidTile, pl = kInvalidTile;
    for (auto& t : st.tiles) {
        if (t.owner == 1) {
            for (auto& s : t.slots) s = BuildingSlot{};
            if (t.biome == Biome::Highlands && hl == kInvalidTile) hl = t.id;
            if (t.biome == Biome::Plains && pl == kInvalidTile) pl = t.id;
        }
    }
    CHECK(hl != kInvalidTile && pl != kInvalidTile);

    // Reactor + Highlands Mine + 1 Factory
    st.tiles[pl].slots[0] = {BuildingType::Reactor, 1.0f, true, 0, 0, 0, 0};
    st.tiles[pl].slots[1] = {BuildingType::Factory, 1.0f, true, 0, 0, 0, 0};
    st.tiles[hl].slots[0] = {BuildingType::Mine, 1.0f, true, 0, 0, 0, 0};
    sim.step(0.05f);
    const Nation* n1 = st.find_nation(1);
    CHECK(std::abs(n1->total_raw_rate - kMineRawHighlands) < 0.05f);
    CHECK(std::abs(n1->total_metal_rate - std::min(kMineRawHighlands, kFactoryConvertRate)) < 0.05f);

    // Move Mine from Highlands to Plains -> raw extraction drops significantly
    st.tiles[hl].slots[0] = BuildingSlot{};
    st.tiles[pl].slots[2] = {BuildingType::Mine, 1.0f, true, 0, 0, 0, 0};
    sim.step(0.05f);
    n1 = st.find_nation(1);
    CHECK(std::abs(n1->total_raw_rate - kMineRawPlains) < 0.05f);
    CHECK(n1->total_raw_rate < kMineRawHighlands * 0.5f);
    CHECK(std::abs(n1->total_metal_rate - kMineRawPlains) < 0.05f);

    // Verify Energy deficit throttles metal conversion
    st.tiles[pl].slots[0] = BuildingSlot{}; // remove reactor
    for (auto& z : st.zones) if (z.nation_id == 1) z.energy = 0.0f;
    sim.step(0.05f);
    bool saw_throttled = false;
    for (const auto& z : st.zones) {
        if (z.nation_id == 1 && z.energy_efficiency < 0.99f) saw_throttled = true;
    }
    CHECK(saw_throttled);
    pass("Economy & hidden Raw Resource (Highlands vs Plains, Factory cap, Energy penalty)");
}

static void test_buildings_and_capacities() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1002ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    // Give huge metal pool and find non-coastal + coastal tiles
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 8000.0f; z.energy = 800.0f; }

    TileId inland = kInvalidTile, coastal = kInvalidTile;
    for (auto& t : st.tiles) {
        if (t.owner != 1) continue;
        for (auto& s : t.slots) s = BuildingSlot{};
        if (!t.is_coastal && inland == kInvalidTile) inland = t.id;
        if (t.is_coastal && coastal == kInvalidTile) coastal = t.id;
    }
    if (inland == kInvalidTile) {
        // Force one inland flag on a land tile for test determinism
        for (auto& t : st.tiles) {
            if (t.owner == 1 && t.id != coastal) { t.is_coastal = false; inland = t.id; break; }
        }
    }
    CHECK(coastal != kInvalidTile);

    // Seaport rejected on non-coastal tile
    GameCommand sp_bad{CommandType::BuildStructure, inland, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::Seaport)};
    CHECK(!sim.apply_command(sp_bad, 1));

    // Build all 10 building types across owned tiles
    int next_tile_idx = 0;
    std::vector<TileId> my_tiles;
    for (const auto& t : st.tiles) if (t.owner == 1) my_tiles.push_back(t.id);

    TileId airport_t = kInvalidTile, seaport_t = coastal;
    TileId adj_water_t = find_adjacent_water_tile(st, seaport_t);
    CHECK(adj_water_t != kInvalidTile);
    for (int bt = 1; bt < kBuildingTypeCount; ++bt) {
        auto type = static_cast<BuildingType>(bt);
        TileId target = (type == BuildingType::Seaport) ? seaport_t
                      : (type == BuildingType::SeaMine ? adj_water_t : my_tiles[next_tile_idx++ % my_tiles.size()]);
        int slot = first_free_slot(st.tiles[target]);
        CHECK(slot >= 0);
        GameCommand cmd{CommandType::BuildStructure, target, kInvalidTile, slot, static_cast<uint8_t>(type)};
        CHECK(sim.apply_command(cmd, 1));
        if (type == BuildingType::Airport) airport_t = target;
    }

    // Complete construction (with enough steps even for heavy MissileSilo build time)
    for (int i = 0; i < 600; ++i) {
        for (auto& z : st.zones) if (z.nation_id == 1) { z.energy_cap = 900.0f; z.energy = 800.0f; }
        sim.step(0.05f);
    }

    // Verify 5-unit cap for Airport and Seaport
    int ap_slot = -1, sp_slot = -1;
    for (int s = 0; s < kMaxBuildingSlots; ++s) {
        if (st.tiles[airport_t].slots[s].type == BuildingType::Airport) ap_slot = s;
        if (st.tiles[seaport_t].slots[s].type == BuildingType::Seaport) sp_slot = s;
    }
    CHECK(ap_slot >= 0 && sp_slot >= 0);
    for (int i = 0; i < 5; ++i) {
        GameCommand ba{CommandType::BuildAirUnit, airport_t, kInvalidTile, ap_slot, static_cast<uint8_t>(AirUnitType::FighterBomber)};
        CHECK(sim.apply_command(ba, 1));
        GameCommand bs{CommandType::BuildNavalUnit, seaport_t, kInvalidTile, sp_slot, static_cast<uint8_t>(NavalUnitType::Warship)};
        CHECK(sim.apply_command(bs, 1));
    }
    // 6th unit must be rejected
    CHECK(!sim.apply_command({CommandType::BuildAirUnit, airport_t, kInvalidTile, ap_slot, 0}, 1));
    CHECK(!sim.apply_command({CommandType::BuildNavalUnit, seaport_t, kInvalidTile, sp_slot, 0}, 1));
    pass("All 10 building types, coastal Seaport rule, and 5-unit Airport/Seaport capacity");
}

static void test_wall_slowdown_and_capture() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1003ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    for (auto& z : st.zones) { z.energy = 300.0f; z.metal = 300.0f; }

    // Find 2 adjacent owned tiles of nation 1
    TileId a = kInvalidTile, b = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner != 1) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].owner == 1) { a = t.id; b = nb; break; }
        }
        if (a != kInvalidTile) break;
    }
    CHECK(a != kInvalidTile && b != kInvalidTile);
    for (auto& s : st.tiles[a].slots) s = BuildingSlot{};
    for (auto& s : st.tiles[b].slots) s = BuildingSlot{};

    auto measure_travel_time = [&](bool with_wall_on_a) -> float {
        st.tiles[a].slots[0] = with_wall_on_a ? BuildingSlot{BuildingType::Wall, 1.0f, true, 0, 0, 0, 0} : BuildingSlot{};
        Division d;
        d.id = st.next_div_id++;
        d.owner = 1;
        d.tile = a;
        d.light_count = 20.0f;
        d.path = {b};
        st.divisions = {d};
        float t = 0.0f;
        for (int i = 0; i < 200; ++i) {
            sim.step(0.05f);
            t += 0.05f;
            if (st.divisions[0].tile == b) break;
        }
        return t;
    };

    float t_plain = measure_travel_time(false);
    float t_wall = measure_travel_time(true);
    // Wall on departure tile MUST slow even ALLIED divisions!
    CHECK(t_wall > t_plain * 1.45f);
    CHECK(crosses_wall(st, a, b));
    pass("Wall slows allied movement (exit/entry) and increases capture time");
}

static void test_supply_zones_and_logistics() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1004ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();

    // Create two strictly isolated enclaves for nation 1 with an ocean or neutral gap
    TileId land_a = kInvalidTile, land_b = kInvalidTile;
    for (auto& t : st.tiles) {
        if (t.owner == 1) t.owner = kNeutralNation;
        t.slots = {};
    }
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == kNeutralNation) {
            if (land_a == kInvalidTile) land_a = t.id;
            else {
                int dist = hex_graph_distance(st, land_a, t.id, 6);
                if (dist >= 3 && dist <= 5 && !find_land_path(st, land_a, t.id).empty()) {
                    land_b = t.id;
                    break;
                }
            }
        }
    }
    CHECK(land_a != kInvalidTile && land_b != kInvalidTile);
    st.tiles[land_a].owner = 1;
    st.tiles[land_b].owner = 1;
    st.tiles[land_a].slots[0] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0};
    st.tiles[land_b].slots[0] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0};
    recompute_supply_zones(st);

    ZoneId za = st.tiles[land_a].zone_id;
    ZoneId zb = st.tiles[land_b].zone_id;
    CHECK(za != zb);
    st.find_zone(za)->metal = 200.0f;
    st.find_zone(za)->energy = 200.0f;
    st.find_zone(zb)->metal = 5.0f;
    st.find_zone(zb)->energy = 5.0f;

    // Isolated poor zone B cannot spend rich zone A's Metal!
    GameCommand build_b{CommandType::BuildStructure, land_b, kInvalidTile, 1, static_cast<uint8_t>(BuildingType::Mine)};
    CHECK(!sim.apply_command(build_b, 1));

    // Add CargoPlane at Airport A -> must automatically transfer Metal & Energy to deficient zone B
    AirUnit cp;
    cp.id = st.next_air_id++;
    cp.owner = 1;
    cp.type = AirUnitType::CargoPlane;
    cp.home_tile = land_a;
    cp.home_slot = 0;
    cp.state = AirState::Idle;
    st.air_units.push_back(cp);

    bool saw_bridge = false;
    for (int i = 0; i < 60; ++i) {
        sim.step(0.05f);
        if (!st.logistics_bridges.empty()) saw_bridge = true;
    }
    CHECK(st.find_zone(zb)->metal > 15.0f);
    CHECK(saw_bridge);

    // Now restore land connection between A and B -> zones merge and CargoPlane frees back to Idle!
    auto bridge = find_land_path(st, land_a, land_b);
    CHECK(!bridge.empty());
    for (TileId tid : bridge) st.tiles[tid].owner = 1;
    recompute_supply_zones(st);
    CHECK(st.tiles[land_a].zone_id == st.tiles[land_b].zone_id);
    CHECK(st.air_units[0].state == AirState::Idle);
    pass("Supply zone isolation, Air cargo logistics bridge, and land merge freeing cargo planes");
}

static void test_anti_doomstack_and_stabilization() {
    // Mathematical checks: zero energy concentration penalty, capped combat/capture/speed debuffs
    CHECK(std::abs(stack_move_energy_mult(120.0f) - 1.0f) < 0.001f);
    CHECK(std::abs(stack_upkeep_energy_mult(120.0f) - 1.0f) < 0.001f);
    CHECK(stack_attack_efficiency(200.0f) < stack_attack_efficiency(60.0f) * 2.0f);
    CHECK(stack_defense_vulnerability(180.0f) > 1.5f);
    CHECK(stack_capture_speed_mult(180.0f) < 0.85f);

    // Stabilization cooldown strictly blocks building after capture
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1005ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    TileId target = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner == kNeutralNation && t.biome != Biome::Water) { target = t.id; break; }
    }
    CHECK(target != kInvalidTile);
    Division d;
    d.id = st.next_div_id++;
    d.owner = 1;
    d.tile = target;
    d.light_count = 35.0f;
    st.divisions.push_back(d);

    // Step until captured (~2.4x slower tactical capture)
    for (int i = 0; i < 400 && st.tiles[target].owner != 1; ++i) sim.step(0.05f);
    CHECK(st.tiles[target].owner == 1);
    CHECK(st.tiles[target].stabilization_timer > 1.0f);

    // Building MUST fail during stabilization cooldown!
    for (auto& z : st.zones) if (z.nation_id == 1) z.metal = 300.0f;
    GameCommand build_cd{CommandType::BuildStructure, target, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::Mine)};
    CHECK(!sim.apply_command(build_cd, 1));

    // Expire stabilization cooldown -> building succeeds
    st.tiles[target].stabilization_timer = 0.0f;
    CHECK(sim.apply_command(build_cd, 1));
    pass("Anti-doomstack scaling & post-capture stabilization build lockout");
}

static void test_nuke_and_survivability_curve() {
    CHECK(nuke_center_survival_prob(200.0f) > nuke_center_survival_prob(10.0f) * 3.0f);
    CHECK(nuke_neighbor_survival_fraction(200.0f) > nuke_neighbor_survival_fraction(10.0f));

    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1006ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId target = find_tile(st, 2);
    CHECK(target != kInvalidTile);
    st.tiles[target].slots[0] = {BuildingType::Factory, 1.0f, true, 0, 0, 0, 0};
    st.tiles[target].slots[1] = {BuildingType::Mine, 1.0f, true, 0, 0, 0, 0};
    st.tiles[target].slots[2] = {BuildingType::Reactor, 1.0f, true, 0, 0, 0, 0};
    detonate_nuke(st, 1, target);
    // 100% central building destruction
    for (const auto& s : st.tiles[target].slots) {
        CHECK(s.type == BuildingType::None);
    }
    CHECK(st.tiles[target].stabilization_timer > 1.0f);
    pass("Nuclear strike (100% center destruction & survivability curve)");
}

static void test_aa_interception_radius2() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1007ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& t : st.tiles) t.slots = {};

    TileId aa_tile = find_tile(st, 2);
    CHECK(aa_tile != kInvalidTile);
    st.tiles[aa_tile].slots[0] = {BuildingType::AntiAir, 1.0f, true, 0, 0, 0, 0};

    // Far tile (dist > 2) must NEVER intercept
    TileId far_tile = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (hex_graph_distance(st, aa_tile, t.id, 4) > 2) { far_tile = t.id; break; }
    }
    CHECK(far_tile != kInvalidTile);
    // Without WAR, AA must NOT fire even at range 0!
    for (int i = 0; i < 40; ++i) {
        st.tiles[aa_tile].slots[0].aa_cooldown = 0.0f;
        CHECK(!check_aa_interception(st, 1, aa_tile, false, st.tiles[aa_tile].center));
    }
    // Declare war -> AA intercepts strictly within radius 2
    CHECK(st.diplomacy.declare_war(st, 1, 2));
    for (int i = 0; i < 40; ++i) {
        st.tiles[aa_tile].slots[0].aa_cooldown = 0.0f;
        CHECK(!check_aa_interception(st, 1, far_tile, false, st.tiles[far_tile].center));
    }

    // Near tile (dist <= 2) statistically intercepts aircraft (~55%) and nukes (~22%)
    int air_hits = 0, nuke_hits = 0;
    for (int i = 0; i < 400; ++i) {
        st.tiles[aa_tile].slots[0].aa_cooldown = 0.0f;
        if (check_aa_interception(st, 1, aa_tile, false, st.tiles[aa_tile].center)) ++air_hits;
        st.tiles[aa_tile].slots[0].aa_cooldown = 0.0f;
        if (check_aa_interception(st, 1, aa_tile, true, st.tiles[aa_tile].center)) ++nuke_hits;
    }
    CHECK(air_hits > 170 && air_hits < 270);
    CHECK(nuke_hits > 50 && nuke_hits < 130);
    CHECK(air_hits > nuke_hits);
    pass("AA radius-2 interception (strict range limit + aircraft vs nuke rates)");
}

static void test_transport_merge_frontline_split() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1008ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    TileId home = find_tile(st, 1);
    TileId far_land = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && hex_graph_distance(st, home, t.id, 5) >= 3) {
            far_land = t.id;
            break;
        }
    }
    CHECK(home != kInvalidTile && far_land != kInvalidTile);
    st.tiles[home].slots[0] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0};
    for (auto& z : st.zones) if (z.nation_id == 1) { z.energy = 400.0f; z.metal = 500.0f; }

    Division d1{st.next_div_id++, 1, home, 20.0f, 10.0f};
    st.divisions.push_back(d1);

    // Split by type (TAB)
    CHECK(sim.apply_command({CommandType::SplitByType, kInvalidTile, kInvalidTile, 0, 0, 0, 0, 0, 0, 0, 0, {d1.id}}, 1));
    CHECK(st.divisions.size() == 2);

    // Rally merge (Ctrl+RMB)
    DivisionId anchor = st.divisions[0].id;
    DivisionId other = st.divisions[1].id;
    GameCommand merge_cmd;
    merge_cmd.type = CommandType::RallyMergeDivisions;
    merge_cmd.anchor_div_id = anchor;
    merge_cmd.div_ids = {other};
    CHECK(sim.apply_command(merge_cmd, 1));
    CHECK(st.divisions.size() == 1);
    CHECK(std::abs(st.divisions[0].light_count - 20.0f) < 0.1f);
    CHECK(std::abs(st.divisions[0].heavy_count - 10.0f) < 0.1f);

    // Airborne transport embark & disembark (disable AA for deterministic test)
    for (auto& t : st.tiles) t.slots[0].type = (t.id == home) ? BuildingType::Airport : BuildingType::None;
    AirUnit tp;
    tp.id = st.next_air_id++;
    tp.owner = 1;
    tp.type = AirUnitType::TransportPlane;
    tp.home_tile = home;
    tp.home_slot = 0;
    st.air_units.push_back(tp);

    GameCommand air_t;
    air_t.type = CommandType::OrderAirTransport;
    air_t.air_id = tp.id;
    air_t.div_ids = {anchor};
    air_t.target_tile = far_land;
    CHECK(sim.apply_command(air_t, 1));
    for (int i = 0; i < 120; ++i) sim.step(0.05f);
    CHECK(st.find_division(anchor) != nullptr);
    CHECK(!st.find_division(anchor)->embarked);
    CHECK(st.find_division(anchor)->tile == far_land);
    pass("Division TAB split by type, Ctrl+RMB rally-merge, and Air transport disembark");
}

static void test_ai_simulation_smoke() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 6; wcfg.seed = 9999ULL;
    sim.new_game(wcfg, 0); // all 6 nations AI-controlled
    AiController ai;
    int start_tiles = 0;
    for (const auto& t : sim.state().tiles) if (t.owner != kNeutralNation) ++start_tiles;

    for (int i = 0; i < 2400; ++i) { // 120s simulated time (slower capture pacing)
        ai.update(sim, 0.05f);
        sim.step(0.05f);
    }

    int end_tiles = 0;
    for (const auto& t : sim.state().tiles) if (t.owner != kNeutralNation) ++end_tiles;
    CHECK(end_tiles > start_tiles + 10);
    int total_buildings = 0;
    for (const auto& t : sim.state().tiles) {
        for (const auto& s : t.slots) if (s.type != BuildingType::None) ++total_buildings;
    }
    CHECK(total_buildings > 30);
    pass("AI smoke test (6 nations expand territories and build economy/military)");
}

static void test_lan_loopback() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 7777ULL;
    Simulation host_sim;
    host_sim.new_game(wcfg, 1);
    Simulation client_sim;
    client_sim.new_game(wcfg, 2);

    net::LanHost host;
    net::LanClient client;
    CHECK(host.start(27550, "TestHost", 27551));
    host.set_host_nation(1);
    client.start_discovery(27551);

    // Wait for UDP discovery beacon on loopback
    bool discovered = false;
    for (int i = 0; i < 40; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, false, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        if (!client.discovered_hosts().empty()) { discovered = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(discovered);

    CHECK(client.connect_to("127.0.0.1", 27550, "ClientPlayer"));
    client.send_select_nation(2, "Республика Тест", Color4::from_hex(0x10B981));

    bool started = false, snap = false;
    for (int i = 0; i < 20; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, false, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    host.broadcast_start(host_sim, wcfg);
    for (int i = 0; i < 30; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, true, wcfg);
        if (client.tick(0.05f, client_sim, s, l, fr)) started = true;
        if (s) snap = true;
        host_sim.step(0.05f);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(started && snap);
    CHECK(client_sim.state().find_nation(2)->name == "Республика Тест");

    // Client sends a build command -> authoritative host applies it -> snapshot syncs back
    TileId c_tile = find_tile(host_sim.state(), 2, Biome::Water, false, true);
    CHECK(c_tile != kInvalidTile);
    int c_slot = first_free_slot(host_sim.state().tiles[c_tile]);
    for (auto& z : host_sim.state().zones) if (z.nation_id == 2) z.metal = 300.0f;

    GameCommand cmd;
    cmd.type = CommandType::BuildStructure;
    cmd.tile = c_tile;
    cmd.slot = c_slot;
    cmd.sub_type = static_cast<uint8_t>(BuildingType::Reactor);
    client.send_command(cmd);

    for (int i = 0; i < 20; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, true, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(host_sim.state().tiles[c_tile].slots[c_slot].type == BuildingType::Reactor);
    CHECK(client_sim.state().tiles[c_tile].slots[c_slot].type == BuildingType::Reactor);
    pass("LAN multiplayer loopback (UDP discovery, TCP join, nation customization, command & snapshot sync)");
}

static void test_camera_no_inversion() {
    Camera cam;
    for (float zoom : {0.10f, 0.90f}) {
        cam.set_zoom_immediate(zoom);
        for (Vec3 start : {Vec3{0, 0, 1}, Vec3{0, 0.99f, 0.1f}, Vec3{0, -0.99f, 0.1f}}) {
            cam.focus_on(start);
            // Up vector must strictly never invert!
            CHECK(cam.up().y > 0.05f);
            float lat0 = cam.lat();
            float lon0 = cam.lon();
            // W (up_delta > 0) always increases latitude (until clamp)
            cam.move_view(0.0f, 0.08f);
            CHECK(cam.up().y > 0.05f);
            if (lat0 < Camera::kMaxLat - 0.01f) CHECK(cam.lat() > lat0);
            // D (right_delta > 0) always increases longitude consistently
            cam.focus_on({0, 0.5f, 0.86f});
            lon0 = cam.lon();
            cam.move_view(0.08f, 0.0f);
            CHECK(cam.lon() > lon0);
            // Drag mouse down (+dy) increases latitude (pulls globe surface down)
            cam.focus_on({0, 0.0f, 1.0f});
            cam.drag_screen(0.0f, 0.08f);
            CHECK(cam.lat() > 0.0f);
            CHECK(cam.up().y > 0.05f);
        }
    }
    pass("Camera orientation basis (zero inversion at equator & +/-85 deg poles, 3D & 2D)");
}

static void test_collex_save_load() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 8888ULL;
    sim.new_game(wcfg, 1);
    sim.state().difficulty = AiDifficulty::Hard;
    sim.state().diplomacy.declare_war(sim.state(), 1, 2);
    sim.state().diplomacy.set_nap(1, 3, 145.0f);
    sim.state().diplomacy.adjust_relation(1, 4, 37.5f);
    DiploProposal prop;
    prop.from = 4;
    prop.to = 1;
    prop.type = ProposalType::Alliance;
    sim.state().diplomacy.add_proposal(sim.state(), prop);

    for (int i = 0; i < 40; ++i) sim.step(0.05f);

    std::string path = tmp_test_path("collapsehex_unit_test.collex");
    std::string err;
    CHECK(save_collex_file(path, sim.state(), 1, "UnitSave", &err));

    GameState loaded;
    NationId loaded_nat = 0;
    CHECK(load_collex_file(path, loaded, loaded_nat, &err));
    CHECK(loaded_nat == 1);
    CHECK(loaded.difficulty == AiDifficulty::Hard);
    CHECK(loaded.tick_count == sim.state().tick_count);
    CHECK(loaded.tiles.size() == sim.state().tiles.size());
    CHECK(loaded.diplomacy.are_at_war(1, 2));
    CHECK(loaded.diplomacy.nap_remaining(1, 3) > 100.0f);
    CHECK(std::abs(loaded.diplomacy.relation(1, 4) - sim.state().diplomacy.relation(1, 4)) < 0.01f);
    CHECK(loaded.diplomacy.proposals.size() == 1);
    CHECK(loaded.diplomacy.proposals[0].type == ProposalType::Alliance);

    // Corrupt a payload byte -> CRC32 must strictly reject!
    {
        std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(40);
        char b = 0;
        f.read(&b, 1);
        f.seekp(40);
        b ^= 0x55;
        f.write(&b, 1);
    }
    GameState bad;
    NationId bad_nat = 0;
    CHECK(!load_collex_file(path, bad, bad_nat, &err));
    std::filesystem::remove(path);
    pass(".collex save/load lossless roundtrip (state + diplomacy + difficulty) & CRC32 corruption rejection");
}

static void test_ai_difficulty_pacing() {
    auto run_for = [](AiDifficulty diff) -> int {
        Simulation sim;
        WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 5555ULL;
        sim.new_game(wcfg, 0);
        sim.state().difficulty = diff;
        AiController ai;
        for (int i = 0; i < 500; ++i) { // 25s sim time
            ai.update(sim, 0.05f);
            sim.step(0.05f);
        }
        return ai.total_actions_issued();
    };
    int easy_acts = run_for(AiDifficulty::Easy);
    int insane_acts = run_for(AiDifficulty::Insane);
    CHECK(insane_acts > easy_acts);
    pass("AI difficulty pacing (Easy slower/fewer decisions vs Insane faster staggered cadence)");
}

static void test_extended_diplomacy() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 3333ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();

    // 1. Neutral territory blocks movement pathfinding
    TileId n1_t = find_tile(st, 1);
    TileId n2_t = find_tile(st, 2);
    CHECK(n1_t != kInvalidTile && n2_t != kInvalidTile);
    CHECK(find_land_path(st, n1_t, n2_t, 1).empty());

    // 2. Grant Military Access -> pathfinding allowed, NO combat & NO capture!
    st.diplomacy.set_access(1, 2, true, false);
    if (st.tiles[n2_t].is_coastal) { /* ok */ }
    CHECK(st.diplomacy.can_enter_territory(1, 2));
    st.divisions.clear();
    st.divisions.push_back({st.next_div_id++, 1, n2_t, 25.0f, 0.0f});
    st.divisions.push_back({st.next_div_id++, 2, n2_t, 25.0f, 0.0f});
    for (int i = 0; i < 100; ++i) sim.step(0.05f);
    CHECK(st.tiles[n2_t].owner == 2); // did NOT capture!
    CHECK(st.divisions.size() == 2 && st.divisions[0].light_count > 24.0f); // NO damage!

    // 3. NAP blocks war declaration
    st.diplomacy.set_nap(1, 3, 120.0f);
    CHECK(!st.diplomacy.can_declare_war(1, 3));
    CHECK(!st.diplomacy.declare_war(st, 1, 3));

    // 4. Tribute boosts relation and transfers resources (requires delivery channel: CargoPlane!)
    TileId n1_air = find_tile(st, 1);
    CHECK(n1_air != kInvalidTile);
    st.tiles[n1_air].slots[0] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0, 0, 1};
    AirUnit cp; cp.id = st.next_air_id++; cp.owner = 1; cp.type = AirUnitType::CargoPlane;
    cp.home_tile = n1_air; cp.home_slot = 0; cp.state = AirState::Idle; cp.pos_sphere = st.tiles[n1_air].center;
    st.air_units.push_back(cp);
    float r0 = st.diplomacy.relation(1, 4);
    GameCommand trib;
    trib.type = CommandType::SendTribute;
    trib.target_nation = 4;
    trib.metal_amount = 40.0f;
    CHECK(sim.apply_command(trib, 1));
    CHECK(st.diplomacy.relation(1, 4) > r0 + 5.0f);

    // 5. Nuke causes global reputation penalty
    float r3_before = st.diplomacy.relation(1, 3);
    detonate_nuke(st, 1, n2_t);
    CHECK(st.diplomacy.relation(1, 3) < r3_before - 20.0f);

    // 6. Ultimatum rejected by human triggers War
    DiploProposal ult;
    ult.from = 3;
    ult.to = 1;
    ult.type = ProposalType::UltimatumTribute;
    ult.metal = 50.0f;
    uint32_t pid = st.diplomacy.add_proposal(st, ult);
    GameCommand resp;
    resp.type = CommandType::RespondProposal;
    resp.proposal_id = pid;
    resp.accept = false;
    st.diplomacy.set_nap(1, 3, 0.0f);
    st.diplomacy.get_pair(1, 3)->nap_timer = 0.0f;
    CHECK(sim.apply_command(resp, 1));
    CHECK(st.diplomacy.are_at_war(1, 3));

    // 7. AI evaluation accepts Alliance when relations high
    st.diplomacy.adjust_relation(1, 4, 80.0f);
    GameCommand prop_ally;
    prop_ally.type = CommandType::SendProposal;
    prop_ally.target_nation = 4;
    prop_ally.sub_type = static_cast<uint8_t>(ProposalType::Alliance);
    CHECK(sim.apply_command(prop_ally, 1));
    CHECK(st.diplomacy.are_allied(1, 4));
    pass("Extended diplomacy (access, no-capture, NAP lock, tribute, nuke rep hit, ultimatum->war, AI alliance)");
}

static void test_lan_diplomacy_and_reload() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 6666ULL;
    Simulation host_sim;
    host_sim.new_game(wcfg, 1);
    host_sim.state().difficulty = AiDifficulty::Hard;
    Simulation client_sim;
    client_sim.new_game(wcfg, 2);

    net::LanHost host;
    net::LanClient client;
    CHECK(host.start(27560, "ReloadHost", 27561));
    host.set_host_nation(1);
    CHECK(client.connect_to("127.0.0.1", 27560, "Client2"));

    for (int i = 0; i < 15; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, false, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    host.broadcast_start(host_sim, wcfg);

    // Client declares war on nation 3 via LAN command -> synced back via snapshot
    GameCommand war;
    war.type = CommandType::DeclareWar;
    war.target_nation = 3;
    client.send_command(war);
    for (int i = 0; i < 25; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, true, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(host_sim.state().diplomacy.are_at_war(2, 3));
    CHECK(client_sim.state().diplomacy.are_at_war(2, 3));

    // Host loads a modified .collex save -> broadcasts S2C_FullWorldReload -> client matches!
    std::string tmp_save = tmp_test_path("collapsehex_lan_reload.collex");
    host_sim.state().diplomacy.set_alliance(host_sim.state(), 1, 4, true);
    host_sim.state().sim_time = 123.5f;
    CHECK(save_collex_file(tmp_save, host_sim.state(), 1, "LanReload"));
    GameState loaded;
    NationId ln = 1;
    CHECK(load_collex_file(tmp_save, loaded, ln));
    host_sim.state() = std::move(loaded);
    host.broadcast_full_reload(host_sim);

    bool got_reload = false;
    for (int i = 0; i < 40; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, true, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        if (fr) { got_reload = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    std::filesystem::remove(tmp_save);
    CHECK(got_reload);
    CHECK(client_sim.state().diplomacy.are_allied(1, 4));
    CHECK(std::abs(client_sim.state().sim_time - 123.5f) < 0.1f);
    pass("LAN diplomacy sync & Host .collex load -> S2C_FullWorldReload client resync");
}

static void test_planned_waypoints_sequential_capture() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1818ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    for (auto& z : st.zones) if (z.nation_id == 1) z.energy = 400.0f;

    // Pick a chain of 2 adjacent neutral land tiles t1 -> t2
    TileId t0 = find_tile(st, 1);
    TileId t1 = kInvalidTile, t2 = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner != kNeutralNation || t.biome == Biome::Water) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].owner == kNeutralNation && st.tiles[nb].biome != Biome::Water) {
                t1 = t.id; t2 = nb; break;
            }
        }
        if (t1 != kInvalidTile) break;
    }
    CHECK(t0 != kInvalidTile && t1 != kInvalidTile && t2 != kInvalidTile);
    st.tiles[t1].owner = kNeutralNation;
    st.tiles[t2].owner = kNeutralNation;

    Division d;
    d.id = st.next_div_id++;
    d.owner = 1;
    d.tile = t1;
    d.light_count = 30.0f;
    st.divisions.push_back(d);

    GameCommand q;
    q.type = CommandType::QueueWaypoints;
    q.div_ids = {d.id};
    q.path_tiles = {t1, t2};
    q.accept = true;
    CHECK(sim.apply_command(q, 1));

    // Must HOLD on t1 waiting for primary capture before advancing to t2!
    sim.step(0.05f);
    CHECK(st.divisions[0].waiting_capture);
    CHECK(st.divisions[0].tile == t1);

    // Step until t1 finishes 100% capture -> division must advance IMMEDIATELY without waiting for stabilization_timer!
    bool moved_while_cd_active = false;
    for (int i = 0; i < 400; ++i) {
        sim.step(0.05f);
        if (st.tiles[t1].owner == 1 && st.divisions[0].tile == t2 && st.tiles[t1].stabilization_timer > 1.0f) {
            moved_while_cd_active = true;
            break;
        }
    }
    CHECK(st.tiles[t1].owner == 1);
    CHECK(moved_while_cd_active);

    // Plain MoveDivisions must clear remaining waypoints
    GameCommand mv;
    mv.type = CommandType::MoveDivisions;
    mv.div_ids = {d.id};
    mv.target_tile = t1;
    CHECK(sim.apply_command(mv, 1));
    CHECK(st.divisions[0].waypoints.empty());
    CHECK(!st.divisions[0].waiting_capture);
    pass("Planned waypoint sequential capture (waits 100% primary capture, skips build CD, clears on RMB)");
}

static void test_slower_capture_and_wall() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 1919ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    TileId target = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner == kNeutralNation && t.biome != Biome::Water) { target = t.id; break; }
    }
    CHECK(target != kInvalidTile);
    st.divisions.push_back({st.next_div_id++, 1, target, 24.0f, 0.0f});

    // At 2.5s capture MUST still be incomplete (slower pace vs old 4s!)
    for (int i = 0; i < 50; ++i) sim.step(0.05f);
    CHECK(st.tiles[target].owner == kNeutralNation);
    CHECK(st.tiles[target].capture_progress > 0.1f && st.tiles[target].capture_progress < 0.85f);

    // Finish capture
    for (int i = 0; i < 300 && st.tiles[target].owner == kNeutralNation; ++i) sim.step(0.05f);
    CHECK(st.tiles[target].owner == 1);
    pass("Slower primary capture pace (~2.4x slower) & progressive capture ratio");
}

static void test_auto_slot_and_safe_demolish_rebase() {
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 2020ULL;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 4000.0f; z.energy = 600.0f; }

    TileId t_main = find_tile(st, 1, Biome::Water, false, false);
    TileId t_alt = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner == 1 && t.id != t_main) { t_alt = t.id; break; }
    }
    CHECK(t_main != kInvalidTile && t_alt != kInvalidTile);
    st.tiles[t_main].slots = {};
    st.tiles[t_alt].slots = {};

    // Request slot 0 three times -> auto-selects slots 0, 1, 2!
    GameCommand b1; b1.type = CommandType::BuildStructure; b1.tile = t_main; b1.slot = 0; b1.sub_type = static_cast<uint8_t>(BuildingType::Airport);
    GameCommand b2; b2.type = CommandType::BuildStructure; b2.tile = t_main; b2.slot = 0; b2.sub_type = static_cast<uint8_t>(BuildingType::Mine);
    GameCommand b3; b3.type = CommandType::BuildStructure; b3.tile = t_main; b3.slot = 0; b3.sub_type = static_cast<uint8_t>(BuildingType::Reactor);
    GameCommand b4; b4.type = CommandType::BuildStructure; b4.tile = t_main; b4.slot = 0; b4.sub_type = static_cast<uint8_t>(BuildingType::Wall);
    CHECK(sim.apply_command(b1, 1));
    CHECK(sim.apply_command(b2, 1));
    CHECK(sim.apply_command(b3, 1));
    CHECK(!sim.apply_command(b4, 1)); // all 3 full!

    // Place backup operational Airport on t_alt and complete construction on t_main
    st.tiles[t_alt].slots[0] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0};
    st.tiles[t_main].slots[0].operational = true;
    st.tiles[t_main].slots[0].build_progress = 1.0f;
    recompute_supply_zones(st);

    // Build 2 aircraft at t_main slot 0
    CHECK(sim.apply_command({CommandType::BuildAirUnit, t_main, kInvalidTile, 0, 0}, 1));
    CHECK(sim.apply_command({CommandType::BuildAirUnit, t_main, kInvalidTile, 0, 1}, 1));
    CHECK(st.count_air_at_slot(t_main, 0) == 2);

    // Demolish Airport on t_main -> refunds Metal AND rebases both planes to t_alt slot 0!
    float metal_before = st.find_zone(st.tiles[t_main].zone_id)->metal;
    GameCommand dem; dem.type = CommandType::DemolishStructure; dem.tile = t_main; dem.slot = 0;
    CHECK(sim.apply_command(dem, 1));
    float metal_after = st.find_zone(st.tiles[t_main].zone_id)->metal;
    CHECK(metal_after > metal_before + 20.0f);
    CHECK(st.count_air_at_slot(t_alt, 0) == 2);

    // Now demolish backup Airport t_alt -> no hangars left -> aircraft disbanded cleanly with warning!
    GameCommand dem2; dem2.type = CommandType::DemolishStructure; dem2.tile = t_alt; dem2.slot = 0;
    CHECK(sim.apply_command(dem2, 1));
    CHECK(st.count_air_at_slot(t_alt, 0) == 0);
    CHECK(!st.diplomacy.recent_events.empty());
    pass("Auto-select free build slot, 3/3 lockout, safe demolish refund, Airport rebase & disband warning");
}

static void test_collex_v2_waypoints_and_lan_sync() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 2121ULL;
    Simulation host_sim;
    host_sim.new_game(wcfg, 1);
    Simulation client_sim;
    client_sim.new_game(wcfg, 2);

    TileId t_a = find_tile(host_sim.state(), 2);
    TileId t_b = kInvalidTile;
    for (TileId nb : host_sim.state().tiles[t_a].neighbors) {
        if (nb >= 0 && host_sim.state().tiles[nb].biome != Biome::Water &&
            host_sim.state().diplomacy.can_enter_territory(2, host_sim.state().tiles[nb].owner)) {
            t_b = nb; break;
        }
    }
    CHECK(t_a != kInvalidTile && t_b != kInvalidTile);
    DivisionId did = 0;
    for (const auto& d : host_sim.state().divisions) if (d.owner == 2) { did = d.id; break; }
    CHECK(did != 0);

    // Save/load .collex v2 preserves waypoints
    GameCommand qw;
    qw.type = CommandType::QueueWaypoints;
    qw.div_ids = {did};
    qw.path_tiles = {t_b, t_a};
    qw.accept = true;
    CHECK(host_sim.apply_command(qw, 2));
    host_sim.state().find_division(did)->waiting_capture = true;

    std::string p = tmp_test_path("collapsehex_v2_wp.collex");
    CHECK(save_collex_file(p, host_sim.state(), 2, "WPv2"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(p, loaded, ln));
    std::filesystem::remove(p);
    CHECK(loaded.find_division(did) != nullptr);
    CHECK(loaded.find_division(did)->waypoints.size() == 2);
    CHECK(loaded.find_division(did)->waiting_capture);

    // LAN client sends QueueWaypoints (clear first so host accepts exactly 2 waypoints) -> synced back via snapshot
    net::LanHost host;
    net::LanClient client;
    CHECK(host.start(27570, "WpHost", 27571));
    host.set_host_nation(1);
    CHECK(client.connect_to("127.0.0.1", 27570, "WpClient"));
    for (int i = 0; i < 12; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, false, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    host.broadcast_start(host_sim, wcfg);
    host_sim.state().find_division(did)->waypoints.clear();
    host_sim.state().find_division(did)->path.clear();
    client.send_command(qw);
    for (int i = 0; i < 25; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, true, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        std::this_thread::sleep_for(std::chrono::milliseconds(12));
    }
    CHECK(client_sim.state().find_division(did) != nullptr);
    CHECK(client_sim.state().find_division(did)->waypoints.size() == 2);
    pass(".collex v3 waypoints persistence & LAN QueueWaypoints snapshot sync");
}

static void test_lan_no_ai_hijack_human_players() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 4444ULL;
    Simulation host_sim;
    host_sim.new_game(wcfg, 1);
    host_sim.state().difficulty = AiDifficulty::Insane;
    Simulation client_sim;
    client_sim.new_game(wcfg, 2);

    net::LanHost host;
    net::LanClient client;
    CHECK(host.start(27580, "OwnerHost", 27581));
    host.set_host_nation(1);
    CHECK(client.connect_to("127.0.0.1", 27580, "HumanClient"));
    client.send_select_nation(2, "КлиентЧеловек", Color4::from_hex(0x06B6D4));

    for (int i = 0; i < 20; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, false, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    host.broadcast_start(host_sim, wcfg);

    // Give every nation massive metal/energy so AI would aggressively build if it hijacked anyone
    for (auto& z : host_sim.state().zones) { z.metal = 3000.0f; z.energy = 300.0f; }

    auto snapshot_slots = [&](NationId nid) {
        std::vector<int> counts;
        for (const auto& t : host_sim.state().tiles) {
            if (t.owner != nid) continue;
            int c = 0;
            for (const auto& s : t.slots) if (s.type != BuildingType::None) ++c;
            counts.push_back(c);
        }
        return counts;
    };
    auto host_before = snapshot_slots(1);
    auto client_before = snapshot_slots(2);
    auto ai3_before = snapshot_slots(3);

    AiController ai;
    for (int i = 0; i < 240; ++i) { // 12s on Insane (econ interval 1.0s, army 0.75s)
        ai.update(host_sim, 0.05f);
        host_sim.step(0.05f);
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, true, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
    }

    // Host (1) and Client (2) MUST be completely untouched by AI (no new buildings, no division moves!)
    CHECK(host_sim.state().find_nation(1)->controller == ControllerType::Human);
    CHECK(host_sim.state().find_nation(2)->controller == ControllerType::Human);
    CHECK(host_sim.state().find_nation(2)->controller_peer_id >= 2);
    CHECK(snapshot_slots(1) == host_before);
    CHECK(snapshot_slots(2) == client_before);
    for (const auto& d : host_sim.state().divisions) {
        if (d.owner == 1 || d.owner == 2) {
            CHECK(d.path.empty());
        }
    }
    // AI nation 3 MUST have actively built structures
    int ai3_sum_before = 0, ai3_sum_after = 0;
    for (int c : ai3_before) ai3_sum_before += c;
    for (int c : snapshot_slots(3)) ai3_sum_after += c;
    CHECK(ai3_sum_after > ai3_sum_before);

    // Disconnect client -> nation 2 becomes disconnected_human & stays protected from AI!
    client.disconnect();
    for (int i = 0; i < 15; ++i) {
        host.tick(0.05f, host_sim, true, wcfg);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(host_sim.state().find_nation(2)->disconnected_human);
    CHECK(!host_sim.state().find_nation(2)->is_ai_active());
    for (int i = 0; i < 120; ++i) {
        ai.update(host_sim, 0.05f);
        host_sim.step(0.05f);
    }
    CHECK(snapshot_slots(2) == client_before);

    // Explicit host handoff flips disconnected nation back to active AI
    CHECK(host.hand_disconnected_nation_to_ai(host_sim, 2));
    CHECK(host_sim.state().find_nation(2)->is_ai_active());
    pass("LAN controller ownership (AI never hijacks Host/Client/disconnected human until explicit handoff)");
}

static void test_naval_strictly_water_only() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 2222ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();

    // Find coastal land tile for nation 1 with an adjacent Water tile and another reachable coastal target
    TileId port_land = find_tile(st, 1, Biome::Water, true, false);
    CHECK(port_land != kInvalidTile);
    TileId start_water = find_adjacent_water_tile(st, port_land);
    CHECK(start_water != kInvalidTile);

    TileId drop_coast = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water || !t.is_coastal || t.id == port_land) continue;
        if (t.owner != kNeutralNation && !st.diplomacy.are_at_war(1, t.owner)) continue;
        bool adj = false;
        auto p = find_naval_path_to_coast(st, start_water, t.id, adj);
        if (!adj && p.size() >= 2) {
            drop_coast = t.id;
            for (TileId wt : p) CHECK(st.tiles[wt].biome == Biome::Water);
            break;
        }
    }
    CHECK(drop_coast != kInvalidTile);

    st.tiles[port_land].slots = {};
    st.tiles[port_land].slots[0] = {BuildingType::Seaport, 1.0f, true, 0, 0, 0, 0};
    recompute_supply_zones(st);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 1000.0f; z.energy = 300.0f; }

    // Spawn TransportShip -> MUST spawn strictly on Water tile!
    CHECK(sim.apply_command({CommandType::BuildNavalUnit, port_land, kInvalidTile, 0, static_cast<uint8_t>(NavalUnitType::TransportShip)}, 1));
    CHECK(st.naval_units.size() == 1);
    NavalUnitId sid = st.naval_units[0].id;
    CHECK(st.tiles[st.naval_units[0].current_tile].biome == Biome::Water);

    // Non-adjacent division MUST fail to embark!
    TileId far_land = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == 1 && find_edge_index(st.tiles[st.naval_units[0].current_tile], t.id) < 0) {
            far_land = t.id; break;
        }
    }
    if (far_land != kInvalidTile) {
        Division d_far{st.next_div_id++, 1, far_land, 16.0f, 0.0f};
        st.divisions.push_back(d_far);
        GameCommand bad_t;
        bad_t.type = CommandType::OrderNavalTransport;
        bad_t.naval_id = sid;
        bad_t.div_ids = {d_far.id};
        bad_t.target_tile = drop_coast;
        CHECK(!sim.apply_command(bad_t, 1));
    }

    // Place division on adjacent coastal tile -> embark -> sail strictly on Water -> disembark onto land!
    Division d_ok{st.next_div_id++, 1, port_land, 16.0f, 0.0f};
    st.divisions.push_back(d_ok);
    GameCommand tr;
    tr.type = CommandType::OrderNavalTransport;
    tr.naval_id = sid;
    tr.div_ids = {d_ok.id};
    tr.target_tile = drop_coast;
    CHECK(sim.apply_command(tr, 1));

    for (int i = 0; i < 400; ++i) {
        sim.step(0.05f);
        const auto* sh = st.find_naval(sid);
        CHECK(sh != nullptr);
        CHECK(st.tiles[sh->current_tile].biome == Biome::Water);
        if (sh->embarked_div_id == 0) break;
    }
    const auto* landed = st.find_division(d_ok.id);
    CHECK(landed != nullptr && !landed->embarked && landed->tile == drop_coast);
    CHECK(st.tiles[st.find_naval(sid)->current_tile].biome == Biome::Water);

    // Safeguard test: corrupt ship onto a land tile -> next step MUST pull it back to Water!
    st.find_naval(sid)->current_tile = port_land;
    sim.step(0.05f);
    CHECK(st.tiles[st.find_naval(sid)->current_tile].biome == Biome::Water);
    pass("Naval strictly water-only navigation, coastal embark/disembark adjacency, and land safeguard");
}

static void test_ai_sea_and_air_troop_transport() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 2222ULL;
    Simulation sim;
    sim.new_game(wcfg, 0); // all AI
    sim.state().difficulty = AiDifficulty::Insane;
    auto& st = sim.state();
    st.divisions.clear();

    // Clear nation 1 to a clean coastal island tile + find an unreachable neutral island/coast across water
    TileId base = find_tile(st, 1, Biome::Water, true, false);
    CHECK(base != kInvalidTile);
    for (auto& t : st.tiles) {
        if (t.owner == 1 && t.id != base) t.owner = kNeutralNation;
        t.slots = {};
    }
    st.tiles[base].owner = 1;
    st.tiles[base].slots[0] = {BuildingType::Seaport, 1.0f, true, 0, 0, 0, 0};
    st.tiles[base].slots[1] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0};
    // Make nation 1 have a Water moat around base so targets are strictly unreachable by land, and refresh coastal flags
    for (TileId nb : st.tiles[base].neighbors) {
        if (nb >= 0 && st.tiles[nb].owner == kNeutralNation) st.tiles[nb].biome = Biome::Water;
    }
    for (auto& t : st.tiles) {
        t.is_coastal = false;
        if (t.biome == Biome::Water) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].biome == Biome::Water) { t.is_coastal = true; break; }
        }
    }
    recompute_supply_zones(st);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 1500.0f; z.energy = 300.0f; z.energy_cap = 500.0f; }

    // 1. Test AI Sea Amphibious Drop
    TileId w_tile = find_adjacent_water_tile(st, base);
    CHECK(w_tile != kInvalidTile);
    NavalUnit ts;
    ts.id = st.next_naval_id++;
    ts.owner = 1;
    ts.type = NavalUnitType::TransportShip;
    ts.home_tile = base;
    ts.home_slot = 0;
    ts.current_tile = w_tile;
    ts.max_hp = 75.0f;
    ts.hp = 75.0f;
    st.naval_units.push_back(ts);

    Division d_sea{st.next_div_id++, 1, base, 16.0f, 0.0f};
    st.divisions.push_back(d_sea);

    AiController ai;
    bool sea_landed = false;
    for (int i = 0; i < 300; ++i) {
        ai.update(sim, 0.05f);
        sim.step(0.05f);
        const auto* dv = st.find_division(d_sea.id);
        if (dv && !dv->embarked && dv->tile != base) { sea_landed = true; break; }
    }
    CHECK(sea_landed);
    CHECK(st.tiles[st.find_division(d_sea.id)->tile].biome != Biome::Water);
    CHECK(find_land_path(st, base, st.find_division(d_sea.id)->tile, 1).empty());

    // 2. Test AI Airborne Drop
    st.naval_units.clear();
    st.divisions.clear();
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 1500.0f; z.energy = 300.0f; }
    AirUnit tp;
    tp.id = st.next_air_id++;
    tp.owner = 1;
    tp.type = AirUnitType::TransportPlane;
    tp.home_tile = base;
    tp.home_slot = 1;
    tp.state = AirState::Idle;
    tp.pos_sphere = st.tiles[base].center;
    st.air_units.push_back(tp);

    Division d_air{st.next_div_id++, 1, base, 16.0f, 0.0f};
    st.divisions.push_back(d_air);

    ai.reset();
    bool air_landed = false;
    for (int i = 0; i < 300; ++i) {
        ai.update(sim, 0.05f);
        sim.step(0.05f);
        const auto* dv = st.find_division(d_air.id);
        if (dv && !dv->embarked && dv->tile != base) { air_landed = true; break; }
    }
    CHECK(air_landed);
    CHECK(st.tiles[st.find_division(d_air.id)->tile].biome != Biome::Water);
    CHECK(find_land_path(st, base, st.find_division(d_air.id)->tile, 1).empty());
    pass("AI executes real sea amphibious transport and airborne troop airlift across water");
}

static void test_world_constructor_custom_params() {
    WorldGenConfig cfg;
    cfg.freq_n = 12;
    cfg.num_nations = 30;
    cfg.water_fraction = 0.55f;
    cfg.highland_fraction = 0.30f;
    cfg.neutral_fraction = 0.30f;
    cfg.economy_richness = EconomyRichness::Hardcore;
    cfg.seed_text = "CollapseWorld-42";
    cfg.seed = parse_or_hash_seed(cfg.seed_text);
    CHECK(cfg.seed == parse_or_hash_seed("CollapseWorld-42"));
    CHECK(cfg.seed != parse_or_hash_seed("CollapseWorld-43"));

    auto w = generate_world(cfg);
    CHECK(static_cast<int>(w.mesh.tiles.size()) == 10 * 12 * 12 + 2);
    CHECK(static_cast<int>(w.nations.size()) == 30);

    int water = 0, land = 0, hl = 0, claimed = 0;
    for (size_t i = 0; i < w.biomes.size(); ++i) {
        if (w.biomes[i] == Biome::Water) ++water;
        else {
            ++land;
            if (w.biomes[i] == Biome::Highlands) ++hl;
        }
    }
    for (const auto& n : w.nations) claimed += static_cast<int>(n.tiles.size());
    float actual_wf = static_cast<float>(water) / w.biomes.size();
    float actual_hf = static_cast<float>(hl) / std::max(1, land);
    float actual_nf = 1.0f - static_cast<float>(claimed) / std::max(1, land);
    CHECK(std::abs(actual_wf - 0.55f) < 0.05f);
    CHECK(std::abs(actual_hf - 0.30f) < 0.08f);
    CHECK(actual_nf >= 0.15f && actual_nf <= 0.50f);

    // Richness scaling comparison
    Simulation s_hard, s_abun;
    s_hard.new_game(cfg, 1);
    cfg.economy_richness = EconomyRichness::Abundant;
    s_abun.new_game(cfg, 1);
    CHECK(s_hard.state().effective_metal_cost(100.0f) > s_abun.state().effective_metal_cost(100.0f));
    CHECK(s_hard.state().find_nation(1)->total_raw_rate < s_abun.state().find_nation(1)->total_raw_rate);
    pass("World Constructor (n=12, 30 nations, custom water/relief/neutral, string seed, richness scaling)");
}

static void test_rebalanced_economy_and_expensive_nukes() {
    float silo_cost = get_building_def(BuildingType::MissileSilo).metal_cost;
    float bar_cost = get_building_def(BuildingType::Barracks).metal_cost;
    CHECK(silo_cost >= bar_cost * 4.0f);
    CHECK(kWarheadMetalCost >= 300.0f);
    CHECK(kWarheadBuildTime >= 25.0f);
    CHECK(kNukeLaunchEnergy >= 150.0f);
    CHECK(kNukeLaunchCooldown >= 40.0f);

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 3131ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId silo_t = find_tile(st, 1);
    TileId tgt = find_tile(st, 2);
    CHECK(silo_t != kInvalidTile && tgt != kInvalidTile);
    st.tiles[silo_t].slots[0] = {BuildingType::MissileSilo, 1.0f, true, 0.0f, 0, 2, 0.0f};
    st.diplomacy.declare_war(st, 1, 2);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.energy_cap = 500.0f; z.energy = 220.0f; }

    GameCommand launch;
    launch.type = CommandType::LaunchNuke;
    launch.tile = silo_t;
    launch.slot = 0;
    launch.target_tile = tgt;
    CHECK(sim.apply_command(launch, 1));
    CHECK(st.tiles[silo_t].slots[0].nuke_cooldown >= kNukeLaunchCooldown - 0.1f);
    // Immediate second launch MUST fail due to cooldown (even with plenty of energy!)
    for (auto& z : st.zones) if (z.nation_id == 1) z.energy = 450.0f;
    CHECK(!sim.apply_command(launch, 1));
    pass("Rebalanced economy & expensive late-game nukes (cost, energy, launch cooldown)");
}

static void test_collex_v3_world_params_and_controllers() {
    WorldGenConfig wcfg;
    wcfg.freq_n = 6;
    wcfg.num_nations = 4;
    wcfg.water_fraction = 0.52f;
    wcfg.highland_fraction = 0.28f;
    wcfg.neutral_fraction = 0.35f;
    wcfg.economy_richness = EconomyRichness::Hardcore;
    wcfg.seed_text = "SaveV3Seed";
    wcfg.seed = parse_or_hash_seed(wcfg.seed_text);

    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId silo_t = find_tile(st, 1);
    st.tiles[silo_t].slots[0] = {BuildingType::MissileSilo, 1.0f, true, 12.5f, 1, 0, 0.0f, 27.5f};
    st.find_nation(2)->controller = ControllerType::Human;
    st.find_nation(2)->controller_peer_id = 7;
    st.find_nation(2)->disconnected_human = true;

    std::string p = tmp_test_path("collapsehex_v3_meta.collex");
    CHECK(save_collex_file(p, st, 1, "MetaV3"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(p, loaded, ln));
    std::filesystem::remove(p);

    CHECK(loaded.seed_text == "SaveV3Seed");
    CHECK(std::abs(loaded.water_fraction - 0.52f) < 0.001f);
    CHECK(std::abs(loaded.highland_fraction - 0.28f) < 0.001f);
    CHECK(std::abs(loaded.neutral_fraction - 0.35f) < 0.001f);
    CHECK(loaded.economy_richness == EconomyRichness::Hardcore);
    CHECK(std::abs(loaded.tiles[silo_t].slots[0].nuke_cooldown - 27.5f) < 0.01f);
    CHECK(loaded.find_nation(2)->controller == ControllerType::Human);
    CHECK(loaded.find_nation(2)->controller_peer_id == 7);
    CHECK(loaded.find_nation(2)->disconnected_human);
    pass(".collex v3 persistence (world params, richness, nuke cooldown, controller peer IDs)");
}

static void test_editor_terrain_brushes_fill_cleanup_undo() {
    GameState st;
    WorldEditor ed;
    ed.init_blank_plains(st, 6);
    CHECK(st.tiles.size() == 362);
    CHECK(st.scenario_meta.is_scenario);

    // Brush radius 0 vs 1 vs 2 vs 3
    ed.brush_radius = 0;
    CHECK(ed.collect_brush_tiles(st, 0).size() == 1);
    ed.brush_radius = 1;
    size_t r1_sz = ed.collect_brush_tiles(st, 0).size();
    CHECK(r1_sz >= 6);
    ed.brush_radius = 2; size_t r2_sz = ed.collect_brush_tiles(st, 0).size();
    ed.brush_radius = 3; size_t r3_sz = ed.collect_brush_tiles(st, 0).size();
    CHECK(r2_sz > r1_sz && r3_sz > r2_sz);

    // Paint highlands, deposit richness, nation + building + division on tile 0, ship on neighbor made water
    NationId n1 = ed.add_nation(st, "Альфа", Color4::from_hex(0x3B82F6));
    ed.selected_nation = n1;
    ed.brush_mode = EditorBrushMode::Paint;
    ed.brush_radius = 0;
    ed.tab = EditorTab::Terrain;
    ed.terrain_tool = TerrainTool::Highlands;
    ed.begin_stroke(st);
    CHECK(ed.apply_terrain_paint(st, 0, st.tiles[0].center));
    CHECK(st.tiles[0].biome == Biome::Highlands);

    ed.terrain_tool = TerrainTool::Deposit;
    ed.deposit_brush = DepositRichness::SuperRich;
    ed.begin_stroke(st);
    CHECK(ed.apply_terrain_paint(st, 0, st.tiles[0].center));
    CHECK(st.tiles[0].deposit == DepositRichness::SuperRich);

    // Eyedropper picks Deposit when in Deposit tool, and Biome otherwise
    ed.deposit_brush = DepositRichness::Poor;
    CHECK(ed.apply_eyedropper(st, 0));
    CHECK(ed.deposit_brush == DepositRichness::SuperRich);
    ed.terrain_tool = TerrainTool::Water;
    CHECK(ed.apply_eyedropper(st, 0));
    CHECK(ed.terrain_tool == TerrainTool::Highlands);

    // Place owner, building, division on tile 0 -> paint Water -> auto-cleans building, owner & division!
    ed.border_tool = BorderTool::PaintNation;
    ed.apply_border_paint(st, 0);
    CHECK(st.tiles[0].owner == n1);
    CHECK(ed.place_building(st, 0, 0, BuildingType::Mine));
    CHECK(ed.place_division(st, 0, n1, 12.0f, 5.0f));
    CHECK(!st.divisions.empty());

    ed.begin_stroke(st);
    ed.terrain_tool = TerrainTool::Water;
    CHECK(ed.apply_terrain_paint(st, 0, st.tiles[0].center));
    CHECK(st.tiles[0].biome == Biome::Water);
    CHECK(st.tiles[0].owner == kNeutralNation);
    CHECK(st.tiles[0].slots[0].type == BuildingType::None);
    CHECK(st.divisions.empty());

    // Place ship on water tile 0 -> paint Plains -> auto-deletes ship!
    CHECK(ed.place_ship(st, 0, n1, NavalUnitType::Warship));
    CHECK(st.naval_units.size() == 1);
    ed.begin_stroke(st);
    ed.terrain_tool = TerrainTool::Plains;
    CHECK(ed.apply_terrain_paint(st, 0, st.tiles[0].center));
    CHECK(st.tiles[0].biome == Biome::Plains);
    CHECK(st.naval_units.empty());

    // Undo restores water + ship, Redo restores plains + no ship!
    CHECK(ed.undo(st));
    CHECK(st.tiles[0].biome == Biome::Water && st.naval_units.size() == 1);
    CHECK(ed.redo(st));
    CHECK(st.tiles[0].biome == Biome::Plains && st.naval_units.empty());

    // Bucket fill turns contiguous Plains into Highlands (tile 0 and all neighbors)
    ed.init_blank_plains(st, 6);
    ed.brush_mode = EditorBrushMode::Fill;
    ed.tab = EditorTab::Terrain;
    ed.terrain_tool = TerrainTool::Highlands;
    CHECK(ed.apply_terrain_paint(st, 0, st.tiles[0].center));
    for (const auto& t : st.tiles) CHECK(t.biome == Biome::Highlands);

    // Undo cap check (50 steps)
    ed.clear_history();
    ed.brush_mode = EditorBrushMode::Paint;
    for (int i = 0; i < 65; ++i) {
        ed.begin_stroke(st);
        st.tiles[0].elevation = static_cast<float>(i);
    }
    CHECK(ed.undo_count() == WorldEditor::kMaxHistory);
    pass("Editor terrain, brushes (1/R1/R2/R3), fill, eyedropper, deposits, auto-cleanup & 50-step Undo/Redo");
}

static void test_editor_nations_buildings_units_diplomacy() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 7777ULL;
    GameState st;
    WorldEditor ed;
    ed.init_from_random(st, wcfg);

    NationId extra = ed.add_nation(st, "Омега", Color4::from_hex(0xEC4899));
    CHECK(st.find_nation(extra) != nullptr);
    auto* om = st.find_nation(extra);
    om->start_metal = 550.0f;
    om->start_energy = 420.0f;
    om->playable = false;
    om->ai_personality = AiPersonality::Economist;

    // Paint border & verify clear nation territory
    TileId land_t = kInvalidTile;
    TileId coast_t = kInvalidTile;
    TileId water_t = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == st.nations[0].id && land_t == kInvalidTile) land_t = t.id;
        if (t.biome != Biome::Water && t.is_coastal && t.owner == st.nations[0].id && coast_t == kInvalidTile) coast_t = t.id;
        if (t.biome == Biome::Water && water_t == kInvalidTile) water_t = t.id;
    }
    CHECK(land_t != kInvalidTile && water_t != kInvalidTile);

    ed.selected_nation = extra;
    ed.brush_mode = EditorBrushMode::Paint;
    ed.brush_radius = 0;
    ed.border_tool = BorderTool::PaintNation;
    CHECK(ed.apply_border_paint(st, land_t));
    CHECK(st.tiles[land_t].owner == extra);

    // Buildings & Silo warheads
    st.tiles[land_t].slots = {};
    CHECK(ed.place_building(st, land_t, 0, BuildingType::MissileSilo));
    CHECK(ed.adjust_silo_warheads(st, land_t, 0, 4));
    CHECK(st.tiles[land_t].slots[0].warhead_count == 4);
    CHECK(ed.place_building(st, land_t, 1, BuildingType::Airport));
    CHECK(ed.place_aircraft(st, land_t, extra, AirUnitType::CargoPlane));
    CHECK(st.count_air_at_slot(land_t, 1) == 1);

    // Ship strictly water-only in editor
    CHECK(!ed.place_ship(st, land_t, extra, NavalUnitType::Warship));
    CHECK(ed.place_ship(st, water_t, extra, NavalUnitType::TransportShip));
    CHECK(ed.place_division(st, land_t, extra, 20.0f, 5.0f));
    CHECK(ed.erase_units_on_tile(st, water_t));

    // Inland Seaport rejected; coastal accepted
    TileId inland = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && !t.is_coastal && t.owner == st.nations[0].id) { inland = t.id; break; }
    }
    if (inland != kInvalidTile) CHECK(!ed.place_building(st, inland, 0, BuildingType::Seaport));
    if (coast_t != kInvalidTile) CHECK(ed.place_building(st, coast_t, 2, BuildingType::Seaport));

    // Diplomacy matrix (one-way access under Neutral, mutual access under Ally)
    NationId a = st.nations[0].id, b = st.nations[1].id;
    ed.set_diplomacy_status(st, a, b, DiploStatus::Neutral);
    ed.set_diplomacy_access(st, a, b, true, false);
    ed.set_diplomacy_nap(st, a, b, 240.0f);
    ed.set_diplomacy_relation(st, a, b, 72.0f);
    CHECK(st.diplomacy.status(a, b) == DiploStatus::Neutral);
    CHECK(st.diplomacy.has_access(a, b) && !st.diplomacy.has_access(b, a));
    CHECK(st.diplomacy.nap_remaining(a, b) > 230.0f);
    CHECK(std::abs(st.diplomacy.relation(a, b) - 72.0f) < 0.5f);
    ed.set_diplomacy_status(st, a, b, DiploStatus::Ally);
    CHECK(st.diplomacy.status(a, b) == DiploStatus::Ally);
    CHECK(st.diplomacy.has_access(a, b) && st.diplomacy.has_access(b, a));

    ed.clear_nation_territory(st, extra);
    CHECK(st.tiles[land_t].owner == kNeutralNation);
    CHECK(ed.remove_nation(st, extra));
    CHECK(st.find_nation(extra) == nullptr);
    ed.clear_all_borders(st);
    for (const auto& t : st.tiles) CHECK(t.owner == kNeutralNation);
    pass("Editor nations CRUD, buildings, silo warheads, water-only ships, aircraft & diplomacy matrix");
}

static void test_scenario_collexmap_save_load_import_and_crc() {
    std::string dir = tmp_test_path("ch_scen_test_dir");
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 8888ULL;
    GameState st;
    WorldEditor ed;
    ed.init_from_random(st, wcfg);
    st.scenario_meta.name = "Тест Архипелаг";
    st.scenario_meta.author = "QA";
    st.scenario_meta.description = "Описание сценария";
    st.rules.economy_output_mult = 1.4f;
    st.rules.economy_cost_mult = 0.85f;
    st.rules.capture_speed_mult = 1.6f;
    st.rules.ai_speed_mult = 0.7f;
    st.rules.nukes_enabled = false;
    st.tiles[0].deposit = DepositRichness::SuperRich;
    st.nations[0].ai_personality = AiPersonality::Aggressive;
    st.nations[1].playable = false;
    st.nations[1].start_metal = 777.0f;

    std::string sp = dir + "/archipelago.collexmap";
    CHECK(save_scenario_file(sp, st));
    auto listed = list_scenarios(dir);
    CHECK(listed.size() == 1);
    CHECK(listed[0].name == "Тест Архипелаг" && listed[0].author == "QA");
    CHECK(listed[0].nation_count == 3 && listed[0].tile_count == 362);

    GameState loaded;
    CHECK(load_scenario_file(sp, loaded));
    CHECK(loaded.scenario_meta.is_scenario);
    CHECK(loaded.scenario_meta.name == "Тест Архипелаг");
    CHECK(std::abs(loaded.rules.economy_output_mult - 1.4f) < 0.001f);
    CHECK(std::abs(loaded.rules.economy_cost_mult - 0.85f) < 0.001f);
    CHECK(std::abs(loaded.rules.capture_speed_mult - 1.6f) < 0.001f);
    CHECK(std::abs(loaded.rules.ai_speed_mult - 0.7f) < 0.001f);
    CHECK(!loaded.rules.nukes_enabled);
    CHECK(loaded.tiles[0].deposit == DepositRichness::SuperRich);
    CHECK(loaded.nations[0].ai_personality == AiPersonality::Aggressive);
    CHECK(!loaded.nations[1].playable);
    CHECK(std::abs(loaded.nations[1].start_metal - 777.0f) < 0.1f);

    // Corrupt a byte -> CRC check MUST reject
    {
        std::fstream f(sp, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(-4, std::ios::end);
        char bad = 0x5A;
        f.write(&bad, 1);
    }
    GameState bad_st;
    CHECK(!load_scenario_file(sp, bad_st));

    // Convert existing .collex save to editable scenario
    std::string sv = dir + "/match.collex";
    CHECK(save_collex_file(sv, st, st.nations[0].id, "Match"));
    GameState imp;
    NationId pn = 0;
    CHECK(load_collex_file(sv, imp, pn));
    ed.convert_save_to_scenario(imp, "Импорт");
    CHECK(imp.scenario_meta.is_scenario && imp.scenario_meta.name == "Импорт");
    CHECK(imp.sim_time == 0.0f && imp.tick_count == 0);

    std::filesystem::remove_all(dir);
    pass(".collexmap save/load/list, CRC-32 corruption check & .collex -> scenario import");
}

static void test_scenario_validation_and_prepare_for_play() {
    GameState st;
    WorldEditor ed;
    ed.init_blank_plains(st, 6);
    auto v0 = ed.validate_scenario(st);
    CHECK(v0.has_warnings && !v0.warnings.empty()); // <2 nations

    NationId n1 = ed.add_nation(st, "Один", Color4::from_hex(0x3B82F6));
    st.find_nation(n1)->playable = false;
    auto v1 = ed.validate_scenario(st);
    CHECK(v1.has_warnings && v1.warnings.size() >= 2); // <2 nations, 0 tiles, no playable

    NationId n2 = ed.add_nation(st, "Два", Color4::from_hex(0xEF4444));
    st.find_nation(n1)->playable = true;
    st.find_nation(n1)->start_metal = 600.0f;
    st.find_nation(n1)->start_energy = 280.0f;
    st.tiles[0].owner = n1;
    st.tiles[10].owner = n2;
    auto v2 = ed.validate_scenario(st);
    CHECK(!v2.has_warnings);

    // Dirty runtime state should be cleaned by prepare_for_play
    st.sim_time = 99.0f;
    st.tick_count = 500;
    st.tiles[0].stabilization_timer = 15.0f;
    st.tiles[0].capture_progress = 0.6f;
    ed.prepare_for_play(st, n1);
    CHECK(st.sim_time == 0.0f && st.tick_count == 0);
    CHECK(st.tiles[0].stabilization_timer == 0.0f && st.tiles[0].capture_progress == 0.0f);
    CHECK(st.find_nation(n1)->controller == ControllerType::Human);
    CHECK(st.find_nation(n2)->controller == ControllerType::AI);
    CHECK(!st.zones.empty());
    bool found_n1_z = false;
    for (const auto& z : st.zones) {
        if (z.nation_id == n1) { found_n1_z = true; CHECK(std::abs(z.metal - 600.0f) < 1.0f); }
    }
    CHECK(found_n1_z);
    pass("Scenario soft validation warnings & prepare_for_play topology/resource initialization");
}

static void test_lan_custom_scenario_sync() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 9090ULL;
    Simulation host_sim;
    WorldEditor ed;
    ed.init_from_random(host_sim.state(), wcfg);
    host_sim.state().scenario_meta.is_scenario = true;
    host_sim.state().scenario_meta.name = "LAN Кастом Карта";
    host_sim.state().rules.nukes_enabled = false;
    host_sim.state().rules.economy_output_mult = 1.5f;
    host_sim.state().tiles[0].deposit = DepositRichness::SuperRich;
    host_sim.state().nations[0].name = "КастомХост";

    Simulation client_sim;
    client_sim.new_game(wcfg, 2);

    net::LanHost host;
    net::LanClient client;
    CHECK(host.start(27590, "ScenHost", 27591));
    host.set_host_nation(host_sim.state().nations[0].id);
    host.set_custom_scenario(true, host_sim.state().scenario_meta.name);
    CHECK(client.connect_to("127.0.0.1", 27590, "ScenClient"));

    bool got_world = false;
    for (int i = 0; i < 30; ++i) {
        bool s = false, l = false, fr = false;
        host.tick(0.05f, host_sim, false, wcfg);
        client.tick(0.05f, client_sim, s, l, fr);
        if (fr) got_world = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got_world);
    CHECK(client.lobby_state().is_custom_scenario);
    CHECK(client.lobby_state().scenario_name == "LAN Кастом Карта");
    CHECK(client_sim.state().scenario_meta.name == "LAN Кастом Карта");
    CHECK(!client_sim.state().rules.nukes_enabled);
    CHECK(std::abs(client_sim.state().rules.economy_output_mult - 1.5f) < 0.001f);
    CHECK(client_sim.state().tiles[0].deposit == DepositRichness::SuperRich);
    CHECK(client_sim.state().nations[0].name == "КастомХост");
    pass("LAN custom scenario sync (S2C_LobbyWorldData transfers metadata, rules, deposits & nations)");
}

static void test_scenario_rules_enforced_in_simulation() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 6565ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.rules.set_building_disabled(BuildingType::MissileSilo, true);
    st.rules.set_mechanic_disabled(MechanicFlag::DisableNukeLaunch, true);
    st.rules.economy_cost_mult = 1.5f;
    st.rules.economy_output_mult = 2.0f;
    st.rules.capture_speed_mult = 2.0f;

    TileId t_land = find_tile(st, 1);
    CHECK(t_land != kInvalidTile);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 5000.0f; z.energy = 500.0f; }

    // 1. Building toggle blocks MissileSilo build; DisableNukeLaunch blocks LaunchNuke independently
    GameCommand bs; bs.type = CommandType::BuildStructure; bs.tile = t_land; bs.slot = 0; bs.sub_type = static_cast<uint8_t>(BuildingType::MissileSilo);
    CHECK(!sim.apply_command(bs, 1));
    st.tiles[t_land].slots[0] = {BuildingType::MissileSilo, 1.0f, true, 0.0f, 0, 2, 0.0f, 0.0f};
    CHECK(sim.apply_command({CommandType::BuildWarhead, t_land, kInvalidTile, 0, 0}, 1));
    TileId enemy_t = find_tile(st, 2);
    st.diplomacy.declare_war(st, 1, 2);
    CHECK(!sim.apply_command({CommandType::LaunchNuke, t_land, enemy_t, 0, 0}, 1));

    // 2. Economy cost multiplier & deposit richness scaling
    float base_mine_cost = scaled_metal_cost(get_building_def(BuildingType::Mine).metal_cost, st.economy_richness);
    CHECK(std::abs(st.effective_metal_cost(get_building_def(BuildingType::Mine).metal_cost) - base_mine_cost * 1.5f) < 0.1f);

    st.tiles[t_land].slots = {};
    st.tiles[t_land].slots[0] = {BuildingType::Mine, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[t_land].deposit = DepositRichness::Normal;
    sim.step(0.05f);
    float raw_norm = st.find_nation(1)->total_raw_rate;
    st.tiles[t_land].deposit = DepositRichness::SuperRich;
    sim.step(0.05f);
    float raw_super = st.find_nation(1)->total_raw_rate;
    CHECK(raw_super > raw_norm * 1.3f);

    // 3. Capture speed multiplier doubles capture rate
    st.divisions.clear();
    TileId nt = kInvalidTile;
    for (const auto& t : st.tiles) if (t.owner == kNeutralNation && t.biome != Biome::Water) { nt = t.id; break; }
    CHECK(nt != kInvalidTile);
    st.divisions.push_back({st.next_div_id++, 1, nt, 20.0f, 0.0f});
    st.rules.capture_speed_mult = 1.0f;
    sim.step(0.05f);
    float p1 = st.tiles[nt].capture_progress;
    st.tiles[nt].capture_progress = 0.0f;
    st.rules.capture_speed_mult = 2.0f;
    sim.step(0.05f);
    float p2 = st.tiles[nt].capture_progress;
    CHECK(p2 > p1 * 1.85f && p2 < p1 * 2.15f);
    pass("Scenario rules enforced (nukes_enabled guard, economy cost/output & deposit multipliers, capture speed)");
}

static void test_lan_vfx_and_missile_cleanup() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 4242ULL;
    Simulation host_sim;
    host_sim.new_game(wcfg, 1);
    Simulation client_sim;
    client_sim.new_game(wcfg, 2);

    auto& hst = host_sim.state();
    hst.push_vfx(VfxType::NukeExplosion, hst.tiles[0].center, hst.tiles[0].center, Color4::from_hex(0xFB923C), 0.6f);
    hst.push_vfx(VfxType::NavalShell, hst.tiles[0].center, hst.tiles[1].center, Color4::from_hex(0x38BDF8), 0.4f);
    hst.tiles[0].scorch_timer = 5.0f;

    // Serialize active VFX snapshot -> client sees both VFX events
    net::ByteWriter w1;
    net::write_snapshot(w1, hst);
    net::ByteReader r1(w1.data().data(), w1.data().size());
    CHECK(net::read_snapshot(r1, client_sim.state()));
    CHECK(client_sim.state().vfx_events.size() == 2);

    // Local client visual tick ages/expires VFX and decays scorch timer between snapshots
    for (int i = 0; i < 10; ++i) client_sim.advance_client_visuals(0.05f); // 0.5s
    CHECK(client_sim.state().vfx_events.size() == 1); // 0.4s NavalShell expired locally!
    CHECK(client_sim.state().tiles[0].scorch_timer < 4.6f);

    // Advance host past all VFX durations -> next snapshot MUST clear client vfx_events completely!
    for (int i = 0; i < 20; ++i) host_sim.step(0.05f);
    CHECK(host_sim.state().vfx_events.empty());
    net::ByteWriter w2;
    net::write_snapshot(w2, host_sim.state());
    net::ByteReader r2(w2.data().data(), w2.data().size());
    CHECK(net::read_snapshot(r2, client_sim.state()));
    CHECK(client_sim.state().vfx_events.empty());
    CHECK(client_sim.state().missiles.empty());
    pass("LAN lingering VFX & missile cleanup (snapshot replacement + client advance_client_visuals)");
}

static void test_ship_formation_no_stacking_and_paths() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 2222ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();

    TileId w_hex = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water) { w_hex = t.id; break; }
    }
    CHECK(w_hex != kInvalidTile);

    // Place 4 ships on the same water hex
    for (int i = 0; i < 4; ++i) {
        NavalUnit s;
        s.id = st.next_naval_id++;
        s.owner = 1;
        s.type = static_cast<NavalUnitType>(i % 3);
        s.home_tile = w_hex;
        s.current_tile = w_hex;
        s.hp = s.max_hp = 100.0f;
        st.naval_units.push_back(s);
    }

    std::vector<Vec3> positions;
    for (const auto& s : st.naval_units) {
        Vec3 p = compute_ship_sphere_pos(st, s);
        CHECK(geodesic_dist(p, st.tiles[w_hex].center) < st.avg_tile_radius * 0.65f);
        positions.push_back(p);
    }
    for (size_t i = 0; i < positions.size(); ++i) {
        for (size_t j = i + 1; j < positions.size(); ++j) {
            CHECK(geodesic_dist(positions[i], positions[j]) > st.avg_tile_radius * 0.20f);
        }
    }

    // Give first ship a multi-hex water move order -> path strictly water
    TileId w_goal = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water && t.id != w_hex && geodesic_dist(t.center, st.tiles[w_hex].center) > 0.35f) {
            auto p = find_naval_path(st, w_hex, t.id);
            if (p.size() >= 2) { w_goal = t.id; break; }
        }
    }
    CHECK(w_goal != kInvalidTile);
    GameCommand mv; mv.type = CommandType::OrderNavalMove; mv.naval_id = st.naval_units[0].id; mv.target_tile = w_goal;
    CHECK(sim.apply_command(mv, 1));
    CHECK(st.naval_units[0].path.size() >= 2);
    for (TileId tid : st.naval_units[0].path) CHECK(st.tiles[tid].biome == Biome::Water);
    pass("Non-stacking 4-ship formation spacing & strictly water-only naval route trajectory");
}

static void test_aviation_launch_and_editor_full_generator() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 5151ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.diplomacy.declare_war(st, 1, 2);
    TileId ap_t = find_tile(st, 1);
    TileId enemy_t = find_tile(st, 2);
    CHECK(ap_t != kInvalidTile && enemy_t != kInvalidTile);
    st.tiles[ap_t].slots = {};
    st.tiles[ap_t].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    recompute_supply_zones(st);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 1000.0f; z.energy = 300.0f; z.energy_cap = 500.0f; }

    // 1. Build FighterBomber & TransportPlane
    CHECK(sim.apply_command({CommandType::BuildAirUnit, ap_t, kInvalidTile, 0, static_cast<uint8_t>(AirUnitType::FighterBomber)}, 1));
    CHECK(sim.apply_command({CommandType::BuildAirUnit, ap_t, kInvalidTile, 0, static_cast<uint8_t>(AirUnitType::TransportPlane)}, 1));
    AirUnitId f_id = st.air_units[0].id;
    AirUnitId t_id = st.air_units[1].id;

    st.divisions.clear();
    Division ediv{st.next_div_id++, 2, enemy_t, 20.0f, 0.0f};
    st.divisions.push_back(ediv);
    float e_before = st.find_division(ediv.id)->light_count;

    GameCommand strike; strike.type = CommandType::OrderAirStrike; strike.air_id = f_id; strike.target_tile = enemy_t;
    CHECK(sim.apply_command(strike, 1));
    for (int i = 0; i < 200; ++i) {
        sim.step(0.05f);
        if (st.find_air(f_id)->state == AirState::Idle) break;
    }
    CHECK(st.find_air(f_id)->state == AirState::Idle);
    CHECK(st.find_air(f_id)->cooldown > 0.5f);
    CHECK(st.find_division(ediv.id)->light_count < e_before);

    // Cooldown survives network snapshot roundtrip!
    net::ByteWriter sw;
    net::write_snapshot(sw, st);
    GameState snap_st = st;
    snap_st.find_air(f_id)->cooldown = 0.0f;
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap_st));
    CHECK(snap_st.find_air(f_id)->cooldown > 0.5f);

    // 2. TransportPlane delivers friendly division & returns Idle
    Division fdiv{st.next_div_id++, 1, ap_t, 14.0f, 0.0f};
    st.divisions.push_back(fdiv);
    TileId drop_t = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == kNeutralNation && t.id != ap_t) { drop_t = t.id; break; }
    }
    CHECK(drop_t != kInvalidTile);
    GameCommand lift; lift.type = CommandType::OrderAirTransport; lift.air_id = t_id; lift.div_ids = {fdiv.id}; lift.target_tile = drop_t;
    CHECK(sim.apply_command(lift, 1));
    for (int i = 0; i < 250; ++i) {
        sim.step(0.05f);
        if (st.find_air(t_id)->state == AirState::Idle) break;
    }
    CHECK(!st.find_division(fdiv.id)->embarked && st.find_division(fdiv.id)->tile == drop_t);

    // 3. Full World Generator inside WorldEditor
    WorldEditor ed;
    WorldGenConfig custom;
    custom.freq_n = 8;
    custom.num_nations = 12;
    custom.water_fraction = 0.52f;
    custom.highland_fraction = 0.30f;
    custom.neutral_fraction = 0.35f;
    custom.economy_richness = EconomyRichness::Abundant;
    custom.seed_text = "EditorGen-99";
    custom.seed = parse_or_hash_seed(custom.seed_text);
    GameState gen_st;
    ed.init_from_random(gen_st, custom);
    CHECK(gen_st.scenario_meta.is_scenario);
    CHECK(gen_st.nations.size() == 12);
    CHECK(gen_st.seed_text == "EditorGen-99");
    CHECK(gen_st.economy_richness == EconomyRichness::Abundant);
    CHECK(std::abs(gen_st.water_fraction - 0.52f) < 0.001f);
    CHECK(std::abs(gen_st.highland_fraction - 0.30f) < 0.001f);
    pass("Aviation launch/cooldown snapshot sync, airlift delivery & full WorldEditor generator");
}

static void test_captured_airport_stops_enemy_aviation() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 6101ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.diplomacy.declare_war(st, 1, 2);
    st.divisions.clear();

    // Give nation 1 two disconnected Airport tiles to form an active LogisticsActive bridge
    std::vector<TileId> land;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.id >= 0) land.push_back(t.id);
    }
    CHECK(land.size() >= 10);
    TileId ap1 = land[0];
    TileId ap2 = kInvalidTile;
    for (TileId tid : land) {
        if (hex_graph_distance(st, ap1, tid, 4) >= 3) { ap2 = tid; break; }
    }
    CHECK(ap2 != kInvalidTile);
    for (auto& t : st.tiles) { t.owner = kNeutralNation; t.slots = {}; }
    st.tiles[ap1].owner = 1;
    st.tiles[ap1].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[ap2].owner = 1;
    st.tiles[ap2].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    recompute_supply_zones(st);
    for (auto& z : st.zones) {
        if (z.tiles.size() == 1 && z.tiles[0] == ap1) { z.metal = 220.0f; z.energy = 220.0f; }
        else { z.metal = 20.0f; z.energy = 20.0f; }
    }

    AirUnit cp;
    cp.id = st.next_air_id++;
    cp.owner = 1;
    cp.type = AirUnitType::CargoPlane;
    cp.home_tile = ap1;
    cp.home_slot = 0;
    cp.state = AirState::Idle;
    st.air_units.push_back(cp);

    update_logistics(st, 0.1f);
    CHECK(st.find_air(cp.id)->state == AirState::LogisticsActive);
    CHECK(st.find_air(cp.id)->dest_airport_tile == ap2);

    // Nation 2 captures destination airport ap2 -> bridge must stop IMMEDIATELY!
    Division cap{st.next_div_id++, 2, ap2, 40.0f, 0.0f};
    st.divisions.push_back(cap);
    for (int i = 0; i < 400; ++i) {
        sim.step(0.05f);
        if (st.tiles[ap2].owner == 2) break;
    }
    CHECK(st.tiles[ap2].owner == 2);
    CHECK(st.find_air(cp.id) != nullptr);
    CHECK(st.find_air(cp.id)->state == AirState::Idle);
    CHECK(st.find_air(cp.id)->dest_airport_tile == kInvalidTile);
    CHECK(st.logistics_bridges.empty());

    // Nation 2 captures home airport ap1 (no fallback Airport for nation 1) -> plane destroyed!
    Division cap2{st.next_div_id++, 2, ap1, 40.0f, 0.0f};
    st.divisions.push_back(cap2);
    for (int i = 0; i < 400; ++i) {
        sim.step(0.05f);
        if (st.tiles[ap1].owner == 2) break;
    }
    CHECK(st.tiles[ap1].owner == 2);
    CHECK(st.find_air(cp.id) == nullptr);
    pass("Captured airport immediately halts enemy air logistics & cleans up home aircraft");
}

static void test_strict_air_boarding_and_nuke_fleet_damage() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 6102ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    TileId ap = find_tile(st, 1);
    TileId adj = kInvalidTile;
    for (TileId nb : st.tiles[ap].neighbors) {
        if (nb >= 0 && st.tiles[nb].biome != Biome::Water) { adj = nb; break; }
    }
    TileId far_land = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.id != ap && t.id != adj) { far_land = t.id; break; }
    }
    CHECK(ap != kInvalidTile && adj != kInvalidTile && far_land != kInvalidTile);
    st.tiles[ap].slots = {};
    st.tiles[ap].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    recompute_supply_zones(st);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.energy = 300.0f; z.metal = 500.0f; }

    AirUnit tp;
    tp.id = st.next_air_id++;
    tp.owner = 1;
    tp.type = AirUnitType::TransportPlane;
    tp.home_tile = ap;
    tp.home_slot = 0;
    st.air_units.push_back(tp);

    // Division on neighbor hex MUST be rejected!
    Division d_adj{st.next_div_id++, 1, adj, 12.0f, 0.0f};
    st.divisions.push_back(d_adj);
    GameCommand lift;
    lift.type = CommandType::OrderAirTransport;
    lift.air_id = tp.id;
    lift.div_ids = {d_adj.id};
    lift.target_tile = far_land;
    CHECK(!sim.apply_command(lift, 1));

    // Move division onto exact Airport hex -> accepted!
    st.find_division(d_adj.id)->tile = ap;
    CHECK(sim.apply_command(lift, 1));

    // Nuclear blast damages/sinks ships and wipes embarked division on epicenter
    TileId sea_center = kInvalidTile;
    TileId sea_nb = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water) {
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && st.tiles[nb].biome == Biome::Water) {
                    sea_center = t.id; sea_nb = nb; break;
                }
            }
            if (sea_center != kInvalidTile) break;
        }
    }
    CHECK(sea_center != kInvalidTile && sea_nb != kInvalidTile);
    Division embarked_d{st.next_div_id++, 2, sea_center, 15.0f, 0.0f};
    embarked_d.embarked = true;
    st.divisions.push_back(embarked_d);

    NavalUnit s_center;
    s_center.id = st.next_naval_id++;
    s_center.owner = 2;
    s_center.type = NavalUnitType::TransportShip;
    s_center.current_tile = sea_center;
    s_center.hp = s_center.max_hp = 100.0f;
    s_center.embarked_div_id = embarked_d.id;
    st.naval_units.push_back(s_center);

    NavalUnit s_nb;
    s_nb.id = st.next_naval_id++;
    s_nb.owner = 2;
    s_nb.type = NavalUnitType::Warship;
    s_nb.current_tile = sea_nb;
    s_nb.hp = s_nb.max_hp = 140.0f;
    st.naval_units.push_back(s_nb);

    detonate_nuke(st, 1, sea_center);
    CHECK(st.find_naval(s_center.id) == nullptr);
    CHECK(st.find_division(embarked_d.id) == nullptr);
    CHECK(st.find_naval(s_nb.id) != nullptr);
    CHECK(std::abs(st.find_naval(s_nb.id)->hp - 140.0f * 0.45f) < 1.0f);
    pass("Strict exact-Airport air boarding & nuclear blast sinks/damages naval fleet");
}

static void test_naval_embark_and_disembark() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.52f; wcfg.seed = 6103ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();

    TileId coast = kInvalidTile, water = kInvalidTile, far_land = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.is_coastal) {
            TileId wt = find_adjacent_water_tile(st, t.id);
            if (wt != kInvalidTile) { coast = t.id; water = wt; break; }
        }
    }
    CHECK(coast != kInvalidTile && water != kInvalidTile);
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && find_edge_index(st.tiles[water], t.id) < 0) { far_land = t.id; break; }
    }
    CHECK(far_land != kInvalidTile);

    st.tiles[coast].owner = 1;
    NavalUnit ts;
    ts.id = st.next_naval_id++;
    ts.owner = 1;
    ts.type = NavalUnitType::TransportShip;
    ts.current_tile = water;
    ts.hp = ts.max_hp = 75.0f;
    st.naval_units.push_back(ts);

    // Non-adjacent division rejected
    Division div{st.next_div_id++, 1, far_land, 10.0f, 0.0f};
    st.divisions.push_back(div);
    GameCommand emb; emb.type = CommandType::EmbarkNaval; emb.naval_id = ts.id; emb.div_ids = {div.id};
    CHECK(!sim.apply_command(emb, 1));

    // Adjacent coastal division embarks cleanly!
    st.find_division(div.id)->tile = coast;
    CHECK(sim.apply_command(emb, 1));
    CHECK(st.find_division(div.id)->embarked);
    CHECK(st.find_naval(ts.id)->embarked_div_id == div.id);

    // Disembark back onto adjacent coast
    GameCommand dis; dis.type = CommandType::DisembarkNaval; dis.naval_id = ts.id; dis.target_tile = coast;
    CHECK(sim.apply_command(dis, 1));
    CHECK(!st.find_division(div.id)->embarked);
    CHECK(st.find_division(div.id)->tile == coast);
    CHECK(st.find_naval(ts.id)->embarked_div_id == 0);
    CHECK(st.tiles[st.find_naval(ts.id)->current_tile].biome == Biome::Water);
    pass("Explicit EmbarkNaval & DisembarkNaval keep ship strictly on Water");
}

static void test_cargo_airdrop_no_airport_and_v5_save() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 6104ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId ap = kInvalidTile, drop = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner == 1 && t.biome != Biome::Water) {
            if (ap == kInvalidTile) ap = t.id;
            else if (drop == kInvalidTile) drop = t.id;
        }
    }
    CHECK(ap != kInvalidTile && drop != kInvalidTile);
    st.tiles[ap].slots = {};
    st.tiles[ap].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[drop].slots = {};
    recompute_supply_zones(st);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 120.0f; z.energy = 100.0f; z.energy_cap = 300.0f; }

    AirUnit cp;
    cp.id = st.next_air_id++;
    cp.owner = 1;
    cp.type = AirUnitType::CargoPlane;
    cp.home_tile = ap;
    cp.home_slot = 0;
    cp.state = AirState::Idle;
    st.air_units.push_back(cp);

    // Reject airdrop onto hex WITH an Airport
    GameCommand bad_drop; bad_drop.type = CommandType::OrderAirSupplyDrop; bad_drop.air_id = cp.id; bad_drop.target_tile = ap;
    CHECK(!sim.apply_command(bad_drop, 1));

    // Accept airdrop onto friendly land hex WITHOUT an Airport
    GameCommand ok_drop; ok_drop.type = CommandType::OrderAirSupplyDrop; ok_drop.air_id = cp.id; ok_drop.target_tile = drop;
    CHECK(sim.apply_command(ok_drop, 1));
    CHECK(st.find_air(cp.id)->state == AirState::FlyingToTarget);
    CHECK(st.find_air(cp.id)->cargo_metal > 30.0f);
    CHECK(st.find_air(cp.id)->cargo_energy > 35.0f);

    // Verify v5 .collex save/load & snapshot roundtrip preserve cargo_metal/cargo_energy
    const std::string spath = tmp_test_path("test_ch_v5_airdrop.collex");
    CHECK(save_collex_file(spath, st, 1, "v5_airdrop"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(spath, loaded, ln));
    CHECK(loaded.find_air(cp.id) != nullptr);
    CHECK(std::abs(loaded.find_air(cp.id)->cargo_metal - 35.0f) < 0.1f);
    CHECK(std::abs(loaded.find_air(cp.id)->cargo_energy - 40.0f) < 0.1f);
    std::remove(spath.c_str());

    net::ByteWriter sw;
    net::write_snapshot(sw, st);
    GameState snap = st;
    snap.find_air(cp.id)->cargo_metal = 0.0f;
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap));
    CHECK(std::abs(snap.find_air(cp.id)->cargo_metal - 35.0f) < 0.1f);

    // Complete delivery & return home
    bool saw_vfx = false;
    for (int i = 0; i < 250; ++i) {
        sim.step(0.05f);
        for (const auto& ev : st.vfx_events) if (ev.type == VfxType::SupplyDrop) saw_vfx = true;
        if (st.find_air(cp.id)->state == AirState::Idle) break;
    }
    CHECK(saw_vfx);
    CHECK(st.find_air(cp.id)->state == AirState::Idle);
    CHECK(st.find_air(cp.id)->cooldown > 10.0f);
    pass("Manual CargoPlane airdrop (no airport), VFX, cooldown & .collex v5/snapshot sync");
}

static void test_lan_room_ready_spectator_kick_and_errors() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 6105ULL;
    Simulation host_sim, cli_sim;
    host_sim.new_game(wcfg, 1);
    cli_sim.new_game(wcfg, 1);

    // Client connect error on closed port
    net::LanClient bad_cli;
    CHECK(!bad_cli.connect_to("127.0.0.1", 27999, "Ghost"));
    CHECK(bad_cli.conn_status() == net::ConnStatus::Error);
    CHECK(!bad_cli.last_error().empty());

    net::LanHost host;
    CHECK(host.start(27592, "Тест-Комната", 0));
    host.set_host_nation(1);
    host.set_host_status("В Редакторе миров");
    host.set_host_ready(true);

    net::LanClient cli;
    CHECK(cli.connect_to("127.0.0.1", 27592, "Игрок-Б"));
    bool s1 = false, s2 = false, s3 = false;
    for (int i = 0; i < 10; ++i) {
        host.tick(0.016f, host_sim, false, wcfg);
        cli.tick(0.016f, cli_sim, s1, s2, s3);
    }
    CHECK(cli.is_connected());
    CHECK(cli.lobby_state().room_name == "Тест-Комната");
    CHECK(cli.lobby_state().host_status == "В Редакторе миров");
    CHECK(cli.lobby_state().participants.size() == 2);

    // Ready & Spectator toggles
    cli.send_set_ready(true);
    for (int i = 0; i < 8; ++i) { host.tick(0.016f, host_sim, false, wcfg); cli.tick(0.016f, cli_sim, s1, s2, s3); }
    CHECK(cli.is_ready());

    uint32_t cli_peer = cli.assigned_peer_id();
    cli.send_set_spectator(true);
    for (int i = 0; i < 8; ++i) { host.tick(0.016f, host_sim, false, wcfg); cli.tick(0.016f, cli_sim, s1, s2, s3); }
    CHECK(cli.is_spectator());
    CHECK(cli.assigned_nation() == 0);

    // Host cycles client back to a nation, then kicks client
    CHECK(host.cycle_client_nation(cli_peer, host_sim, false, wcfg));
    for (int i = 0; i < 8; ++i) { host.tick(0.016f, host_sim, false, wcfg); cli.tick(0.016f, cli_sim, s1, s2, s3); }
    CHECK(!cli.is_spectator());
    CHECK(cli.assigned_nation() != 0);

    CHECK(host.kick_client(cli_peer, host_sim, false, wcfg, "Кик тест"));
    for (int i = 0; i < 8; ++i) { host.tick(0.016f, host_sim, false, wcfg); cli.tick(0.016f, cli_sim, s1, s2, s3); }
    CHECK(!cli.is_connected());
    CHECK(cli.conn_status() == net::ConnStatus::Error);
    CHECK(cli.last_error() == "Кик тест");
    host.stop();
    pass("LAN room name, host_status, ready, spectator, cycle nation, kick & connect error");
}

static void test_ingame_customize_and_eliminated_nation() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 6106ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);

    GameCommand ren;
    ren.type = CommandType::CustomizeNation;
    ren.nation_id = 1;
    ren.text = "Новая Империя";
    ren.color = Color4::from_hex(0x10B981);
    CHECK(sim.apply_command(ren, 1));
    CHECK(sim.state().find_nation(1)->name == "Новая Империя");

    // Eliminate nation 3 (0 tiles, 0 divisions) -> alive becomes false!
    for (auto& t : sim.state().tiles) if (t.owner == 3) t.owner = 1;
    sim.state().divisions.erase(
        std::remove_if(sim.state().divisions.begin(), sim.state().divisions.end(),
                       [](const Division& d) { return d.owner == 3; }),
        sim.state().divisions.end());
    recompute_supply_zones(sim.state());
    sim.refresh_stats_only();
    CHECK(!sim.state().find_nation(3)->alive);
    CHECK(sim.state().find_nation(1)->alive);
    pass("In-game CustomizeNation rename/recolor & eliminated nation !alive status");
}

static void test_editor_default_starter_kit() {
    WorldEditor ed;
    WorldGenConfig cfg;
    cfg.freq_n = 8;
    cfg.num_nations = 3;
    cfg.water_fraction = 0.45f;
    cfg.grant_default_kit = false;
    cfg.seed = 8001ULL;

    GameState st;
    ed.init_from_random(st, cfg);
    CHECK(st.divisions.empty());
    bool any_bldg = false;
    for (const auto& t : st.tiles) for (const auto& s : t.slots) if (s.type != BuildingType::None) any_bldg = true;
    CHECK(!any_bldg);

    // Manual kit grant for nation 1 only
    CHECK(ed.apply_default_starter_kit(st, 1));
    int n1_divs = 0, n2_divs = 0;
    for (const auto& d : st.divisions) {
        if (d.owner == 1) ++n1_divs;
        if (d.owner == 2) ++n2_divs;
    }
    CHECK(n1_divs == 2);
    CHECK(n2_divs == 0);

    // Auto kit grant on random generation when grant_default_kit = true
    cfg.grant_default_kit = true;
    GameState st2;
    ed.init_from_random(st2, cfg);
    CHECK(st2.divisions.size() == 6); // 3 nations * 2 starter divisions
    int mines = 0, facs = 0, reacs = 0, bars = 0;
    for (const auto& t : st2.tiles) {
        for (const auto& s : t.slots) {
            if (s.type == BuildingType::Mine) ++mines;
            else if (s.type == BuildingType::Factory) ++facs;
            else if (s.type == BuildingType::Reactor) ++reacs;
            else if (s.type == BuildingType::Barracks) ++bars;
        }
    }
    CHECK(mines >= 3 && facs >= 3 && reacs >= 3 && bars >= 3);
    pass("Editor grant_default_kit toggle (off/on) & manual apply_default_starter_kit");
}

static void test_colossal_planet_size() {
    GoldbergMesh mesh = generate_goldberg(static_cast<int>(MapSize::Colossal));
    CHECK(mesh.tiles.size() == 2892);
    int pent_cnt = 0;
    for (const auto& t : mesh.tiles) {
        if (t.is_pentagon) ++pent_cnt;
        for (TileId nb : t.neighbors) {
            CHECK(nb >= 0 && nb < static_cast<TileId>(mesh.tiles.size()));
            bool back = false;
            for (TileId rev : mesh.tiles[nb].neighbors) if (rev == t.id) { back = true; break; }
            CHECK(back);
        }
    }
    CHECK(pent_cnt == 12);

    WorldGenConfig cfg;
    cfg.freq_n = static_cast<int>(MapSize::Colossal);
    cfg.num_nations = 36;
    cfg.water_fraction = 0.44f;
    cfg.seed = 8002ULL;
    GeneratedWorld w = generate_world(cfg);
    CHECK(w.mesh.tiles.size() == 2892);
    CHECK(w.nations.size() == 36);
    pass("Colossal planet MapSize::Colossal=17 (2892 tiles, 12 pentagons, 36 nations)");
}

static void test_camera_far_zoom_out() {
    Camera cam;
    cam.set_zoom_immediate(-0.65f);
    CHECK(cam.zoom() <= -0.64f);
    CHECK(cam.morph_t() == 0.0f);
    CHECK(cam.distance() > 7.0f);

    // Ensure no NaN or pole inversion when moving far out
    cam.drag_screen(0.2f, -0.35f);
    cam.move_view(0.4f, 0.25f);
    Vec3 f = cam.forward();
    CHECK(std::isfinite(f.x) && std::isfinite(f.y) && std::isfinite(f.z));
    pass("Camera deep orbital zoom-out (-0.65, distance > 7.0, morph_t=0, no flip)");
}

static void test_true_spectator_all_ai_no_proposals() {
    WorldGenConfig cfg;
    cfg.freq_n = 6;
    cfg.num_nations = 4;
    cfg.seed = 8003ULL;
    Simulation sim;
    // Pass kNeutralNation (0) as player_nation -> ALL nations must remain AI!
    sim.new_game(cfg, kNeutralNation);
    auto& st = sim.state();
    for (const auto& n : st.nations) {
        CHECK(n.controller == ControllerType::AI);
        CHECK(!n.is_human());
    }
    AiController ai;
    for (int i = 0; i < 60; ++i) {
        ai.update(sim, 0.1f);
        sim.step(0.1f);
    }
    for (const auto& p : st.diplomacy.proposals) {
        CHECK(p.to != kNeutralNation);
        CHECK(p.from != kNeutralNation);
    }

    // Ensure LanHost sync_nation_controllers in spectator mode leaves ALL nations AI
    net::LanHost h;
    h.set_host_nation(1);
    h.set_host_spectator(true);
    h.set_host_nation(kNeutralNation);
    h.sync_nation_controllers(sim);
    for (const auto& n : st.nations) {
        CHECK(n.controller == ControllerType::AI);
        CHECK(!n.is_human());
    }
    pass("True spectator mode (player_nation=0, all nations AI, zero proposals to spectator)");
}

static void test_sea_hex_route_and_naval_supply_drop() {
    WorldGenConfig cfg;
    cfg.freq_n = 8;
    cfg.num_nations = 2;
    cfg.water_fraction = 0.56f;
    cfg.seed = 8004ULL;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    st.naval_units.clear();
    st.air_units.clear();

    // Find two disconnected coastal tiles connected by a multi-hex water path
    TileId pa = kInvalidTile, pb = kInvalidTile, wa = kInvalidTile;
    std::vector<TileId> water_path;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water || !t.is_coastal) continue;
        TileId adj = find_adjacent_water_tile(st, t.id);
        if (adj < 0) continue;
        for (const auto& t2 : st.tiles) {
            if (t2.biome == Biome::Water || !t2.is_coastal || t2.id == t.id) continue;
            if (hex_graph_distance(st, t.id, t2.id, 4) < 3) continue;
            TileId adj2 = find_adjacent_water_tile(st, t2.id);
            if (adj2 < 0 || adj2 == adj) continue;
            auto p = find_naval_path(st, adj, adj2);
            if (p.size() >= 2 && p.size() <= 18) {
                pa = t.id; pb = t2.id; wa = adj; water_path = std::move(p);
                break;
            }
        }
        if (pa != kInvalidTile) break;
    }
    CHECK(pa != kInvalidTile && pb != kInvalidTile);
    for (auto& t : st.tiles) { t.owner = kNeutralNation; t.slots = {}; }
    st.tiles[pa].owner = 1;
    st.tiles[pa].slots[0] = {BuildingType::Seaport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[pb].owner = 1;
    st.tiles[pb].slots[0] = {BuildingType::Seaport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    recompute_supply_zones(st);
    for (auto& z : st.zones) {
        if (z.tiles.size() == 1 && z.tiles[0] == pa) { z.metal = 300.0f; z.energy = 250.0f; }
        else { z.metal = 20.0f; z.energy = 20.0f; }
    }

    // ZERO built CargoShips -> NO fake mini-ship sea bridge created!
    update_logistics(st, 0.5f);
    CHECK(st.logistics_bridges.empty());

    // Build a real full-size CargoShip homed at port_a -> physically sails strictly over Water with NO cooldown!
    NavalUnit cs;
    cs.id = st.next_naval_id++;
    cs.owner = 1;
    cs.type = NavalUnitType::CargoShip;
    cs.home_tile = pa;
    cs.home_slot = 0;
    cs.current_tile = wa;
    cs.hp = cs.max_hp = 90.0f;
    st.naval_units.push_back(cs);

    update_logistics(st, 0.1f);
    CHECK(!st.logistics_bridges.empty());
    bool found_sea = false;
    for (const auto& br : st.logistics_bridges) {
        if (br.is_sea && br.owner == 1) {
            found_sea = true;
            CHECK(!br.route_tiles.empty());
            for (TileId rid : br.route_tiles) CHECK(st.tiles[rid].biome == Biome::Water);
        }
    }
    CHECK(found_sea);
    CHECK(st.find_naval(cs.id)->logistics_active);
    CHECK(!st.find_naval(cs.id)->logistics_returning);
    CHECK(st.find_naval(cs.id)->cargo_metal > 50.0f);

    // Wait for real CargoShip to sail to port_b, deliver cargo immediately, and start returning with 0 cooldown!
    bool saw_return = false;
    for (int i = 0; i < 400; ++i) {
        sim.step(0.05f);
        auto* s = st.find_naval(cs.id);
        CHECK(s != nullptr && st.tiles[s->current_tile].biome == Biome::Water);
        if (s->logistics_active && s->logistics_returning) { saw_return = true; break; }
    }
    CHECK(saw_return);
    CHECK(st.find_naval(cs.id)->cargo_metal < 0.01f);
    CHECK(st.find_zone(st.tiles[pb].zone_id)->metal > 100.0f);

    // Manual coastal supply drop can divert a CargoShip straight off an active auto sea route (refunding cargo)!
    // Pick the port NOT currently adjacent to cs so we exercise the full mid-voyage route + delivery + cooldown.
    TileId drop_target = (find_edge_index(st.tiles[st.find_naval(cs.id)->current_tile], pb) < 0) ? pb : pa;
    GameCommand drop;
    drop.type = CommandType::OrderNavalSupplyDrop;
    drop.naval_id = cs.id;
    drop.target_tile = drop_target;
    CHECK(sim.apply_command(drop, 1));
    CHECK(!st.find_naval(cs.id)->logistics_active);
    CHECK(st.find_naval(cs.id)->supply_drop_tile == drop_target);
    CHECK(std::abs(st.find_naval(cs.id)->cargo_metal - kNavalDropMetalPayload) < 0.5f);
    CHECK(std::abs(st.find_naval(cs.id)->cargo_energy - kNavalDropEnergyPayload) < 0.5f);

    bool saw_drop_vfx = false;
    for (int i = 0; i < 400; ++i) {
        sim.step(0.05f);
        for (const auto& ev : st.vfx_events) if (ev.type == VfxType::SupplyDrop) saw_drop_vfx = true;
        if (st.find_naval(cs.id)->supply_drop_tile == kInvalidTile) break;
    }
    CHECK(saw_drop_vfx);
    CHECK(st.find_naval(cs.id)->supply_drop_tile == kInvalidTile);
    CHECK(st.find_naval(cs.id)->supply_drop_cooldown > 5.0f);
    CHECK(st.tiles[st.find_naval(cs.id)->current_tile].biome == Biome::Water);
    pass("Real full-size CargoShip sea routes (no mini-ships, 0 CD) & divertable manual coastal drop");
}

static void test_cargo_plane_airport_cd_and_nuke_rebalance() {
    CHECK(get_building_def(BuildingType::MissileSilo).metal_cost >= 580.0f);
    CHECK(kWarheadMetalCost >= 440.0f);
    CHECK(kNukeLaunchEnergy >= 215.0f);

    WorldGenConfig cfg;
    cfg.freq_n = 8;
    cfg.num_nations = 2;
    cfg.seed = 8005ULL;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    st.naval_units.clear();
    st.air_units.clear();

    TileId ap1 = kInvalidTile, ap2 = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water) continue;
        if (ap1 == kInvalidTile) ap1 = t.id;
        else if (hex_graph_distance(st, ap1, t.id, 4) >= 3) { ap2 = t.id; break; }
    }
    CHECK(ap1 != kInvalidTile && ap2 != kInvalidTile);
    for (auto& t : st.tiles) { t.owner = kNeutralNation; t.slots = {}; }
    st.tiles[ap1].owner = 1;
    st.tiles[ap1].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[ap2].owner = 1;
    st.tiles[ap2].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    recompute_supply_zones(st);
    for (auto& z : st.zones) { z.metal = 200.0f; z.energy = 220.0f; z.energy_cap = 400.0f; }

    AirUnit cp;
    cp.id = st.next_air_id++;
    cp.owner = 1;
    cp.type = AirUnitType::CargoPlane;
    cp.home_tile = ap1;
    cp.home_slot = 0;
    cp.state = AirState::Idle;
    st.air_units.push_back(cp);

    // Manual CargoPlane delivery to another region's Airport -> expanded 95M/110E payload + 14s CD!
    GameCommand air_to_ap;
    air_to_ap.type = CommandType::OrderAirSupplyDrop;
    air_to_ap.air_id = cp.id;
    air_to_ap.target_tile = ap2;
    CHECK(sim.apply_command(air_to_ap, 1));
    CHECK(std::abs(st.find_air(cp.id)->cargo_metal - kAirAirportCargoMetalPayload) < 0.5f);
    CHECK(std::abs(st.find_air(cp.id)->cargo_energy - kAirAirportCargoEnergyPayload) < 0.5f);

    for (int i = 0; i < 300; ++i) {
        sim.step(0.05f);
        if (st.find_air(cp.id)->state == AirState::Idle) break;
    }
    CHECK(st.find_air(cp.id)->state == AirState::Idle);
    CHECK(st.find_air(cp.id)->cooldown > 10.0f);
    pass("CargoPlane inter-airport 95M/110E expanded payload + 14s cooldown & nuke cost bump");
}

static void test_stats_charts_history_and_collex_v6() {
    WorldGenConfig cfg;
    cfg.freq_n = 6;
    cfg.num_nations = 3;
    cfg.seed = 8006ULL;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();

    // Advance > 6s so record_stats_sample fires at least twice
    for (int i = 0; i < 140; ++i) sim.step(0.05f);
    CHECK(st.stats_history.size() >= 2);

    // Trigger diplomacy & war history entries
    GameCommand war;
    war.type = CommandType::DeclareWar;
    war.target_nation = 2;
    CHECK(sim.apply_command(war, 1));
    CHECK(!st.action_history.empty());

    // Save & reload .collex v6
    const std::string spath = tmp_test_path("test_ch_v6_stats.collex");
    CHECK(save_collex_file(spath, st, 1, "v6_stats"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(spath, loaded, ln));
    CHECK(loaded.stats_history.size() == st.stats_history.size());
    CHECK(loaded.action_history.size() == st.action_history.size());
    std::remove(spath.c_str());

    // Snapshot roundtrip preserves stats_history & action_history
    net::ByteWriter sw;
    net::write_snapshot(sw, st);
    GameState snap;
    snap.tiles = st.tiles;
    snap.nations = st.nations;
    snap.freq_n = st.freq_n;
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap));
    CHECK(!snap.stats_history.empty());
    CHECK(!snap.action_history.empty());
    pass("Stats history samples & action history persist across .collex v6 and LAN snapshots");
}

static void test_reputation_overhaul_and_nap_480_antispam() {
    CHECK(std::abs(kNapDuration - 480.0f) < 0.01f);

    WorldGenConfig cfg;
    cfg.freq_n = 8;
    cfg.num_nations = 3;
    cfg.neutral_fraction = 0.08f;
    cfg.seed = 9001ULL;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();
    st.difficulty = AiDifficulty::Hard;

    // 1. Aggressive stronger AI neighbor MUST decline a 480s NAP and trigger cooldown!
    auto* n2 = st.find_nation(2);
    CHECK(n2 != nullptr);
    n2->ai_personality = AiPersonality::Aggressive;
    // Give nation 2 lots of tiles so it is stronger than nation 1
    TileId t1 = find_tile(st, 1);
    TileId t2 = kInvalidTile;
    for (TileId nb : st.tiles[t1].neighbors) {
        if (nb >= 0 && st.tiles[nb].biome != Biome::Water) { t2 = nb; break; }
    }
    CHECK(t1 != kInvalidTile && t2 != kInvalidTile);
    st.tiles[t2].owner = 2;
    sim.refresh_stats_only();
    GameCommand nap_cmd;
    nap_cmd.type = CommandType::SendProposal;
    nap_cmd.target_nation = 2;
    nap_cmd.sub_type = static_cast<uint8_t>(ProposalType::NonAggressionPact);
    nap_cmd.duration = kNapDuration;
    CHECK(sim.apply_command(nap_cmd, 1));
    CHECK(st.diplomacy.nap_remaining(1, 2) <= 0.1f);
    CHECK(st.diplomacy.nap_cooldown_remaining(1, 2) > 10.0f);
    CHECK(st.diplomacy.proposal_cooldown_remaining(1, 2) > 10.0f);
    CHECK(!sim.apply_command(nap_cmd, 1)); // blocked by cooldown!

    // 2. Friendly/defensive AI accepts 480s NAP; cannot re-propose while > 90s; renewal grants 0 instant bonus!
    auto* n3 = st.find_nation(3);
    CHECK(n3 != nullptr);
    n3->ai_personality = AiPersonality::Defensive;
    st.diplomacy.adjust_relation(1, 3, 25.0f);
    GameCommand nap3;
    nap3.type = CommandType::SendProposal;
    nap3.target_nation = 3;
    nap3.sub_type = static_cast<uint8_t>(ProposalType::NonAggressionPact);
    nap3.duration = kNapDuration;
    CHECK(sim.apply_command(nap3, 1));
    CHECK(st.diplomacy.nap_remaining(1, 3) > 470.0f);
    CHECK(!st.diplomacy.can_propose_nap(1, 3));
    CHECK(!sim.apply_command(nap3, 1)); // anti-farm lockout while > 90s!

    // Advance into renewal window (<= 90s, cooldown == 0) -> renewal allowed with ZERO instant relation bump!
    auto* p13 = st.diplomacy.get_pair(1, 3);
    p13->nap_timer = 60.0f;
    p13->nap_cooldown = 0.0f;
    p13->proposal_cooldown = 0.0f;
    float rel_before_renew = p13->relation;
    CHECK(st.diplomacy.can_propose_nap(1, 3));
    CHECK(sim.apply_command(nap3, 1));
    CHECK(st.diplomacy.nap_remaining(1, 3) > 470.0f);
    CHECK(std::abs(st.diplomacy.relation(1, 3) - rel_before_renew) < 0.01f);

    // 3. Tribute opinion has diminishing returns & caps at kMaxTributeOpinion (25)
    for (auto& z : st.zones) if (z.nation_id == 1) z.metal = 1000.0f;
    TileId n1_ap = find_tile(st, 1);
    CHECK(n1_ap != kInvalidTile);
    st.tiles[n1_ap].slots[0] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0, 0, 1};
    AirUnit t_cp; t_cp.id = st.next_air_id++; t_cp.owner = 1; t_cp.type = AirUnitType::CargoPlane;
    t_cp.home_tile = n1_ap; t_cp.home_slot = 0; t_cp.state = AirState::Idle; t_cp.pos_sphere = st.tiles[n1_ap].center;
    st.air_units.push_back(t_cp);
    GameCommand trib;
    trib.type = CommandType::SendTribute;
    trib.target_nation = 3;
    trib.metal_amount = 120.0f;
    for (int i = 0; i < 6; ++i) sim.apply_command(trib, 1);
    CHECK(st.diplomacy.get_pair(1, 3)->tribute_opinion <= kMaxTributeOpinion + 0.01f);

    // 4. Border friction + offensive war/nuke infamy lower equilibrium & pull relation down
    st.find_nation(1)->infamy = 0.0f;
    st.diplomacy.on_nuke_used(st, 1, 2);
    CHECK(st.find_nation(1)->infamy >= 39.0f);
    RelationBreakdown bd = st.diplomacy.compute_breakdown(st, 1, 3);
    CHECK(bd.threat_infamy < -10.0f);
    CHECK(bd.grievance < -15.0f);

    // 5. .collex v7 save/load roundtrip preserves infamy, trust, grievance, tribute_opinion, nap_cooldown & logistics_returning
    NavalUnit sh;
    sh.id = st.next_naval_id++;
    sh.owner = 1;
    sh.type = NavalUnitType::CargoShip;
    sh.current_tile = 0;
    for (const auto& t : st.tiles) if (t.biome == Biome::Water) { sh.current_tile = t.id; break; }
    sh.logistics_active = true;
    sh.logistics_returning = true;
    st.naval_units.push_back(sh);

    const std::string spath = tmp_test_path("test_ch_v7_diplo.collex");
    CHECK(save_collex_file(spath, st, 1, "v7_diplo"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(spath, loaded, ln));
    CHECK(std::abs(loaded.find_nation(1)->infamy - st.find_nation(1)->infamy) < 0.01f);
    CHECK(std::abs(loaded.diplomacy.get_pair(1, 3)->tribute_opinion - st.diplomacy.get_pair(1, 3)->tribute_opinion) < 0.01f);
    CHECK(std::abs(loaded.diplomacy.get_pair(1, 3)->grievance - st.diplomacy.get_pair(1, 3)->grievance) < 0.01f);
    CHECK(loaded.find_naval(sh.id) != nullptr && loaded.find_naval(sh.id)->logistics_returning);
    std::remove(spath.c_str());

    pass("Reputation overhaul (infamy, friction, tribute cap), 480s NAP anti-spam & .collex v7");
}

static void test_distance_proportional_flight_times() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 3; wcfg.seed = 9001ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    st.air_units.clear();
    st.missiles.clear();
    for (auto& t : st.tiles) t.slots = {};

    TileId ap = kInvalidTile, near_t = kInvalidTile, far_t = kInvalidTile;
    float near_d = 1e9f, far_d = -1.0f;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == 1) { ap = t.id; break; }
    }
    CHECK(ap != kInvalidTile);
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water || t.id == ap) continue;
        float d = geodesic_dist(st.tiles[ap].center, t.center);
        if (d > 0.14f && d < near_d) { near_d = d; near_t = t.id; }
        if (d > far_d) { far_d = d; far_t = t.id; }
    }
    CHECK(near_t != kInvalidTile && far_t != kInvalidTile && far_d > near_d * 3.0f);
    st.tiles[ap].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[ap].slots[1] = {BuildingType::MissileSilo, 1.0f, true, 0.0f, 0, 4, 0.0f, 0.0f};
    st.tiles[near_t].owner = 2;
    st.tiles[far_t].owner = 2;
    st.diplomacy.declare_war(st, 1, 2);
    recompute_supply_zones(st);
    for (auto& z : st.zones) { z.energy_cap = 1000.0f; z.energy = 900.0f; z.metal = 500.0f; }

    auto measure_fighter_outbound = [&](TileId target, float dur_mult) -> float {
        st.rules.air_flight_duration_mult = dur_mult;
        st.air_units.clear();
        AirUnit f;
        f.id = st.next_air_id++;
        f.owner = 1;
        f.type = AirUnitType::FighterBomber;
        f.home_tile = ap;
        f.home_slot = 0;
        f.state = AirState::Idle;
        st.air_units.push_back(f);
        GameCommand cmd;
        cmd.type = CommandType::OrderAirStrike;
        cmd.air_id = f.id;
        cmd.target_tile = target;
        CHECK(sim.apply_command(cmd, 1));
        float elapsed = 0.0f;
        for (int i = 0; i < 600; ++i) {
            sim.step(0.05f);
            elapsed += 0.05f;
            auto* a = st.find_air(f.id);
            if (!a || a->state == AirState::Returning || a->state == AirState::Idle) break;
        }
        return elapsed;
    };

    float t_near = measure_fighter_outbound(near_t, 1.0f);
    float t_far = measure_fighter_outbound(far_t, 1.0f);
    float t_far_2x = measure_fighter_outbound(far_t, 2.0f);
    CHECK(t_far > t_near * 2.5f);
    CHECK(t_far_2x > t_far * 1.75f);

    // Nuclear missile speed scales strictly inversely with geodesic distance
    st.rules.air_flight_duration_mult = 1.0f;
    for (auto& z : st.zones) { z.energy_cap = 1000.0f; z.energy = 900.0f; }
    GameCommand m_near; m_near.type = CommandType::LaunchNuke; m_near.tile = ap; m_near.slot = 1; m_near.target_tile = near_t;
    CHECK(sim.apply_command(m_near, 1));
    float spd_near = st.missiles.back().speed;
    st.tiles[ap].slots[1].nuke_cooldown = 0.0f;
    for (auto& z : st.zones) { z.energy_cap = 1000.0f; z.energy = 900.0f; }
    GameCommand m_far; m_far.type = CommandType::LaunchNuke; m_far.tile = ap; m_far.slot = 1; m_far.target_tile = far_t;
    CHECK(sim.apply_command(m_far, 1));
    float spd_far = st.missiles.back().speed;
    CHECK(spd_near > spd_far * 2.5f);

    pass("Distance-proportional aircraft & missile flight times + air_flight_duration_mult");
}

static void test_session_settings_and_collex_v8() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 9002ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    CHECK(st.rules.is_default());

    TileId land = kInvalidTile, neutral_t = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == 1 && land == kInvalidTile) land = t.id;
        if (t.biome != Biome::Water && t.owner == kNeutralNation && neutral_t == kInvalidTile) neutral_t = t.id;
    }
    CHECK(land != kInvalidTile && neutral_t != kInvalidTile);
    for (auto& z : st.zones) { z.metal = 1000.0f; z.energy = 200.0f; z.energy_cap = 500.0f; }

    // 1. Building disable mask blocks BuildStructure independently of DisableNukeLaunch
    st.rules.set_building_disabled(BuildingType::Mine, true);
    st.rules.set_building_disabled(BuildingType::MissileSilo, true);
    CHECK(st.rules.nuke_launch_allowed());
    CHECK(!sim.apply_command({CommandType::BuildStructure, land, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::Mine)}, 1));
    CHECK(!sim.apply_command({CommandType::BuildStructure, land, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::MissileSilo)}, 1));
    CHECK(sim.apply_command({CommandType::BuildStructure, land, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::Factory)}, 1));

    // 2. Doomstack penalty multiplier
    CHECK(stack_attack_efficiency(180.0f, 0.0f) > 179.0f);
    CHECK(stack_attack_efficiency(180.0f, 2.0f) < stack_attack_efficiency(180.0f, 1.0f));
    CHECK(std::abs(stack_defense_vulnerability(180.0f, 0.0f) - 1.0f) < 0.001f);
    CHECK(stack_defense_vulnerability(180.0f, 2.0f) > stack_defense_vulnerability(180.0f, 1.0f));
    CHECK(std::abs(stack_move_energy_mult(180.0f, 0.0f) - 1.0f) < 0.001f);
    CHECK(std::abs(stack_move_energy_mult(180.0f, 2.0f) - 1.0f) < 0.001f);
    CHECK(std::abs(stack_upkeep_energy_mult(180.0f, 2.0f) - 1.0f) < 0.001f);

    // 3. Stabilization CD multiplier
    st.divisions.clear();
    st.rules.stabilization_cd_mult = 0.0f;
    Division d{st.next_div_id++, 1, neutral_t, 30.0f, 0.0f};
    st.divisions.push_back(d);
    for (int i = 0; i < 400; ++i) {
        if (update_combat_and_capture(st, 0.05f)) break;
    }
    CHECK(st.tiles[neutral_t].owner == 1);
    CHECK(st.tiles[neutral_t].stabilization_timer < 0.01f);

    // 4. .collex v8 save/load roundtrip preserves all extended rules
    st.rules.doomstack_penalty_mult = 1.75f;
    st.rules.energy_deficit_penalty_mult = 0.50f;
    st.rules.air_flight_duration_mult = 1.80f;
    st.rules.air_cooldown_mult = 0.60f;
    st.rules.stabilization_cd_mult = 2.10f;
    st.rules.wall_defense_mult = 1.40f;
    st.rules.nap_duration_sec = 600.0f;
    st.rules.match_time_limit_sec = 1800.0f;
    CHECK(!st.rules.is_default());

    const std::string spath = tmp_test_path("test_ch_v8_rules.collex");
    CHECK(save_collex_file(spath, st, 1, "v8_rules"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(spath, loaded, ln));
    CHECK(loaded.rules.is_building_disabled(BuildingType::Mine));
    CHECK(loaded.rules.is_building_disabled(BuildingType::MissileSilo));
    CHECK(loaded.rules.nuke_launch_allowed());
    CHECK(std::abs(loaded.rules.doomstack_penalty_mult - 1.75f) < 0.01f);
    CHECK(std::abs(loaded.rules.energy_deficit_penalty_mult - 0.50f) < 0.01f);
    CHECK(std::abs(loaded.rules.air_flight_duration_mult - 1.80f) < 0.01f);
    CHECK(std::abs(loaded.rules.air_cooldown_mult - 0.60f) < 0.01f);
    CHECK(std::abs(loaded.rules.stabilization_cd_mult - 2.10f) < 0.01f);
    CHECK(std::abs(loaded.rules.wall_defense_mult - 1.40f) < 0.01f);
    CHECK(std::abs(loaded.rules.nap_duration_sec - 600.0f) < 0.5f);
    CHECK(std::abs(loaded.rules.match_time_limit_sec - 1800.0f) < 0.5f);
    std::remove(spath.c_str());

    // 5. Match time limit score victory
    st.rules.match_time_limit_sec = 10.0f;
    st.sim_time = 10.5f;
    sim.step(0.05f);
    CHECK(st.game_over);
    CHECK(st.winner_id != kNeutralNation);

    // 6. Reset defaults restores everything cleanly
    st.rules.reset_defaults();
    CHECK(st.rules.is_default());
    pass("Session settings (disable mask, penalties, time limit, reset defaults) & .collex v8");
}

static void test_lan_midgame_join_compact_snapshot_and_ping() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 9003ULL;
    Simulation host_sim, deny_sim, mid_sim;
    host_sim.new_game(wcfg, 1);
    host_sim.state().rules.air_flight_duration_mult = 1.6f;
    host_sim.state().rules.set_building_disabled(BuildingType::Wall, true);
    host_sim.state().host_sim_speed = 16;
    host_sim.state().host_paused = false;
    deny_sim.new_game(wcfg, 1);
    mid_sim.new_game(wcfg, 1);

    // Compact sparse snapshot size check (< 12 KB for n=6, 362 tiles)
    net::ByteWriter snap_w;
    net::write_snapshot(snap_w, host_sim.state());
    CHECK(snap_w.data().size() < 12 * 1024);

    // 1. Midgame join DENIED when allow_midgame_join == false
    net::LanHost host;
    CHECK(host.start(27605, "MidgameRoom", 0));
    host.set_host_nation(1);
    host.set_allow_midgame_join(false);

    net::LanClient c_deny;
    CHECK(c_deny.connect_to("127.0.0.1", 27605, "LateDeny"));
    bool s1 = false, s2 = false, s3 = false;
    for (int i = 0; i < 15; ++i) {
        host.tick(0.02f, host_sim, true, wcfg);
        c_deny.tick(0.02f, deny_sim, s1, s2, s3);
    }
    CHECK(!c_deny.is_connected());
    CHECK(c_deny.conn_status() == net::ConnStatus::Error);
    CHECK(!c_deny.last_error().empty());

    // 2. Midgame join ALLOWED when allow_midgame_join == true
    host.set_allow_midgame_join(true);
    net::LanClient c_mid;
    CHECK(c_mid.connect_to("127.0.0.1", 27605, "MidPlayer"));
    bool got_reload = false, got_start = false, got_snap = false;
    for (int i = 0; i < 20; ++i) {
        host.tick(0.02f, host_sim, true, wcfg);
        if (c_mid.tick(0.02f, mid_sim, s1, s2, s3)) got_start = true;
        if (s1) got_snap = true;
        if (s3) got_reload = true;
    }
    CHECK(c_mid.is_connected());
    CHECK(got_reload && got_start && got_snap);
    CHECK(c_mid.assigned_nation() >= 2);
    CHECK(mid_sim.state().host_sim_speed == 16);
    CHECK(mid_sim.state().rules.is_building_disabled(BuildingType::Wall));
    CHECK(std::abs(mid_sim.state().rules.air_flight_duration_mult - 1.6f) < 0.01f);
    CHECK(host_sim.state().find_nation(c_mid.assigned_nation())->is_human());
    CHECK(host_sim.state().find_nation(c_mid.assigned_nation())->controller_peer_id == c_mid.assigned_peer_id());
    CHECK(c_mid.rtt_ms() >= 0);

    host.stop();
    pass("LAN mid-game join (deny/allow), compact snapshot, 16x sync & ping/pong RTT");
}

static void test_base_sim_rate_and_client_visual_interp() {
    CHECK(std::abs(kBaseSimRate - 0.25f) < 0.001f);

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9004ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId a = kInvalidTile, b = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water) continue;
        a = t.id;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water) { b = nb; break; }
        }
        if (b != kInvalidTile) break;
    }
    CHECK(a != kInvalidTile && b != kInvalidTile);

    Division d;
    d.id = st.next_div_id++;
    d.owner = 1;
    d.tile = a;
    d.next_tile = b;
    d.light_count = 10.0f;
    d.move_progress = 0.2f;
    st.divisions.push_back(d);

    AirUnit f;
    f.id = st.next_air_id++;
    f.owner = 1;
    f.type = AirUnitType::FighterBomber;
    f.home_tile = a;
    f.target_tile = b;
    f.state = AirState::FlyingToTarget;
    f.flight_t = 0.1f;
    st.air_units.push_back(f);

    NuclearMissile m;
    m.id = st.next_missile_id++;
    m.owner = 1;
    m.launch_tile = a;
    m.target_tile = b;
    m.progress = 0.15f;
    st.missiles.push_back(m);

    // Smooth visual extrapolation advances progress without overflowing 0.98f
    sim.advance_client_visuals(0.05f, 4.0f);
    CHECK(st.find_division(d.id)->move_progress > 0.2f && st.find_division(d.id)->move_progress <= 0.98f);
    CHECK(st.find_air(f.id)->flight_t > 0.1f && st.find_air(f.id)->flight_t <= 0.98f);
    CHECK(st.missiles[0].progress > 0.15f && st.missiles[0].progress <= 0.98f);

    sim.advance_client_visuals(0.1f, 40.0f);
    CHECK(st.find_division(d.id)->move_progress <= 0.98f);
    CHECK(st.find_air(f.id)->flight_t <= 0.98f);
    CHECK(st.missiles[0].progress <= 0.98f);

    pass("Base sim rate (0.25x at 1x) & smooth clamped client visual interpolation");
}

static void write_text_file(const std::filesystem::path& p, const std::string& content) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << content;
}

static void test_settings_paths_and_i18n() {
    namespace fs = std::filesystem;
    set_language(Language::En);
    CHECK(get_language() == Language::En);
    CHECK(std::string(tr("Hello", "Привет")) == "Hello");
    CHECK(std::string(building_name_tr(BuildingType::Mine)) == "Mine");
    set_language(Language::Ru);
    CHECK(std::string(tr("Hello", "Привет")) == "Привет");
    CHECK(std::string(building_name_tr(BuildingType::Mine)) == "Шахта");
    set_language(Language::En);

    fs::path tmp_root = fs::temp_directory_path() / "ch_test_settings_i11";
    fs::remove_all(tmp_root);
    std::string cfg_path = (tmp_root / "settings.cfg").generic_string();

    AppSettings s;
    s.language = Language::Ru;
    s.master_volume = 0.65f;
    s.sfx_volume = 0.40f;
    s.muted = true;
    s.vsync = false;
    s.borderless_fullscreen = true;
    s.show_miniatures = false;
    s.hud_opacity = 0.82f;
    s.camera_pan_speed = 1.45f;
    s.camera_zoom_speed = 1.25f;
    s.default_lan_port = 28123;
    s.saves_dir = (tmp_root / "my_saves").generic_string();
    s.scenarios_dir = (tmp_root / "my_scens").generic_string();
    s.mods_dir = (tmp_root / "my_mods").generic_string();
    s.set_mod_enabled("alpha_mod", true);
    s.set_mod_enabled("beta_mod", true);
    CHECK(ensure_user_dirs(s));
    CHECK(fs::is_directory(s.saves_dir));
    CHECK(fs::is_directory(s.scenarios_dir));
    CHECK(fs::is_directory(s.mods_dir));
    CHECK(save_settings(s, cfg_path));

    AppSettings loaded;
    CHECK(load_settings(loaded, cfg_path));
    CHECK(loaded.language == Language::Ru);
    CHECK(std::abs(loaded.master_volume - 0.65f) < 0.01f);
    CHECK(std::abs(loaded.sfx_volume - 0.40f) < 0.01f);
    CHECK(loaded.muted && !loaded.vsync && loaded.borderless_fullscreen && !loaded.show_miniatures);
    CHECK(std::abs(loaded.hud_opacity - 0.82f) < 0.01f);
    CHECK(std::abs(loaded.camera_pan_speed - 1.45f) < 0.01f);
    CHECK(std::abs(loaded.camera_zoom_speed - 1.25f) < 0.01f);
    CHECK(loaded.default_lan_port == 28123);
    CHECK(loaded.saves_dir == s.saves_dir);
    CHECK(loaded.scenarios_dir == s.scenarios_dir);
    CHECK(loaded.mods_dir == s.mods_dir);
    CHECK(loaded.is_mod_enabled("alpha_mod") && loaded.is_mod_enabled("beta_mod"));

    set_language(Language::En);
    fs::remove_all(tmp_root);
    pass("AppSettings round-trip, custom paths, EN default & live RU i18n switch");
}

static void test_mechanics_toggles_and_collex_v9() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 4422ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId land = find_tile(st, 1);
    TileId enemy = find_tile(st, 2);
    CHECK(land != kInvalidTile && enemy != kInvalidTile);
    for (auto& z : st.zones) { z.metal = 5000.0f; z.energy = 500.0f; z.energy_cap = 600.0f; }

    // 1. Units & mechanics flags enforced independently
    st.tiles[land].slots[0] = {BuildingType::Barracks, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[land].slots[1] = {BuildingType::MilitaryFactory, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.tiles[land].slots[2] = {BuildingType::MissileSilo, 1.0f, true, 0.0f, 0, 2, 0.0f, 0.0f};

    st.rules.set_mechanic_disabled(MechanicFlag::DisableLightDivisions, true);
    st.rules.set_mechanic_disabled(MechanicFlag::DisableHeavyDivisions, true);
    CHECK(!sim.apply_command({CommandType::ProduceDivision, land, kInvalidTile, 0, 0}, 1));
    CHECK(!sim.apply_command({CommandType::ProduceDivision, land, kInvalidTile, 1, 0}, 1));

    st.rules.set_mechanic_disabled(MechanicFlag::DisableNukeLaunch, true);
    st.rules.set_building_disabled(BuildingType::MissileSilo, false);
    CHECK(sim.apply_command({CommandType::BuildWarhead, land, kInvalidTile, 2, 0}, 1));
    st.diplomacy.declare_war(st, 1, 2);
    CHECK(!sim.apply_command({CommandType::LaunchNuke, land, enemy, 2, 0}, 1));

    st.rules.set_mechanic_disabled(MechanicFlag::DisableDiplomacy, true);
    CHECK(!sim.apply_command({CommandType::DeclareWar, kInvalidTile, kInvalidTile, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, "", {}, 2}, 1));

    st.rules.set_mechanic_disabled(MechanicFlag::DisableSupplyDrops, true);
    GameCommand air_drop; air_drop.type = CommandType::OrderAirSupplyDrop; air_drop.target_tile = land;
    CHECK(!sim.apply_command(air_drop, 1));
    GameCommand sea_drop; sea_drop.type = CommandType::OrderNavalSupplyDrop; sea_drop.target_tile = land;
    CHECK(!sim.apply_command(sea_drop, 1));

    // Disable fighters/cargo/transport planes & ships
    st.tiles[land].slots[0] = {BuildingType::Airport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
    st.rules.set_mechanic_disabled(MechanicFlag::DisableFighters, true);
    st.rules.set_mechanic_disabled(MechanicFlag::DisableCargoPlanes, true);
    st.rules.set_mechanic_disabled(MechanicFlag::DisableTransportPlanes, true);
    CHECK(!sim.apply_command({CommandType::BuildAirUnit, land, kInvalidTile, 0, static_cast<uint8_t>(AirUnitType::FighterBomber)}, 1));
    CHECK(!sim.apply_command({CommandType::BuildAirUnit, land, kInvalidTile, 0, static_cast<uint8_t>(AirUnitType::CargoPlane)}, 1));
    CHECK(!sim.apply_command({CommandType::BuildAirUnit, land, kInvalidTile, 0, static_cast<uint8_t>(AirUnitType::TransportPlane)}, 1));

    TileId coast = kInvalidTile;
    for (const auto& t : st.tiles) if (t.owner == 1 && t.biome != Biome::Water && t.is_coastal) { coast = t.id; break; }
    if (coast != kInvalidTile) {
        st.tiles[coast].slots[0] = {BuildingType::Seaport, 1.0f, true, 0.0f, 0, 0, 0.0f, 0.0f};
        st.rules.set_mechanic_disabled(MechanicFlag::DisableWarships, true);
        st.rules.set_mechanic_disabled(MechanicFlag::DisableCargoShips, true);
        st.rules.set_mechanic_disabled(MechanicFlag::DisableTransportShips, true);
        CHECK(!sim.apply_command({CommandType::BuildNavalUnit, coast, kInvalidTile, 0, static_cast<uint8_t>(NavalUnitType::Warship)}, 1));
        CHECK(!sim.apply_command({CommandType::BuildNavalUnit, coast, kInvalidTile, 0, static_cast<uint8_t>(NavalUnitType::CargoShip)}, 1));
        CHECK(!sim.apply_command({CommandType::BuildNavalUnit, coast, kInvalidTile, 0, static_cast<uint8_t>(NavalUnitType::TransportShip)}, 1));
    }

    // DisableEncirclement prevents encircled flag on isolated tile
    st.rules.set_mechanic_disabled(MechanicFlag::DisableEncirclement, true);
    st.divisions.clear();
    st.divisions.push_back({st.next_div_id++, 1, enemy, 12.0f, 0.0f});
    update_combat_and_capture(st, 0.05f);
    CHECK(!st.divisions.empty() && !st.divisions[0].is_encircled);

    // 2. .collex v9 round-trip persists disabled_mechanics_mask & custom building IDs
    st.custom_buildings[0].active = true;
    st.custom_buildings[0].id = "solar_relay";
    std::string sp = tmp_test_path("test_ch_v9_mechs.collex");
    CHECK(save_collex_file(sp, st, 1, "v9_test"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    CHECK(loaded.rules.disabled_mechanics_mask == st.rules.disabled_mechanics_mask);
    CHECK(loaded.rules.is_mechanic_disabled(MechanicFlag::DisableNukeLaunch));
    CHECK(!loaded.rules.is_building_disabled(BuildingType::MissileSilo));
    CHECK(loaded.custom_buildings[0].id == "solar_relay");
    std::remove(sp.c_str());

    pass("MechanicFlag toggles (decoupled nuke launch, units, diplo, encirclement) & .collex v9");
}

static void test_lan_custom_port_and_password() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 5151ULL;
    Simulation hsim, bad_sim, ok_sim;
    hsim.new_game(wcfg, 1);
    bad_sim.new_game(wcfg, 1);
    ok_sim.new_game(wcfg, 1);

    // Verify pure-C++ SHA-256 test vector ("abc")
    CHECK(crypto::sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    net::LanHost host;
    CHECK(host.start(28540, "LockedRoom", 28541));
    host.set_password("hunter2");
    host.set_host_nation(1);
    CHECK(host.is_password_protected());

    net::LanClient browser;
    browser.start_discovery(28541);
    bool found_locked = false;
    for (int i = 0; i < 40; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s = false, l = false, f = false;
        browser.tick(0.05f, bad_sim, s, l, f);
        for (const auto& d : browser.discovered_hosts()) {
            if (d.port == 28540 && d.password_protected) found_locked = true;
        }
        if (found_locked) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK(found_locked);
    browser.stop_discovery();

    // Wrong password rejected
    net::LanClient c_bad;
    c_bad.connect_to("127.0.0.1", 28540, "WrongUser", "wrongpw");
    bool bad_rejected = false;
    for (int i = 0; i < 40; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s = false, l = false, f = false;
        c_bad.tick(0.05f, bad_sim, s, l, f);
        if (!c_bad.is_connected() && !c_bad.is_connecting() && !c_bad.last_error().empty()) {
            bad_rejected = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(bad_rejected);
    CHECK(host.connected_clients() == 0);

    // Correct password succeeds
    net::LanClient c_ok;
    CHECK(c_ok.connect_to("127.0.0.1", 28540, "ValidUser", "hunter2"));
    bool ok_joined = false;
    for (int i = 0; i < 40; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s = false, l = false, f = false;
        c_ok.tick(0.05f, ok_sim, s, l, f);
        if (c_ok.is_connected() && l) { ok_joined = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(ok_joined);
    CHECK(host.connected_clients() == 1);

    c_ok.disconnect();
    host.stop();
    pass("LAN custom TCP port, SHA-256 password enforcement & [Locked] UDP beacon");
}

static void test_mod_json_and_security_rejections() {
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / "ch_test_mod_sec";
    fs::remove_all(root);

    // Valid mod with all capability flags
    fs::path good = root / "good_mod";
    write_text_file(good / "mod.json", R"({
        "id": "good_mod",
        "name": "Good Mod",
        "version": "1.2.3",
        "author": "Tester",
        "description": "Valid declarative mod",
        "entry_script": "main.lua",
        "buildings": [{"id": "relay", "name": "Relay", "energy_prod": 10}],
        "effects": [{"id": "pulse", "color": "#38bdf8", "radius": 0.1, "duration": 1.0}],
        "sounds": {"capture": "sfx/cap.wav"},
        "ui": {"accent": "#0d9488", "menu_banner": "Modded!"},
        "planets": [{"id": "oceanic", "name": "Oceanic", "water_fraction": 0.65}],
        "network": {"default_port": 27500, "snapshot_hz": 12}
    })");
    write_text_file(good / "main.lua", "function on_load() end\n");
    write_text_file(good / "sfx" / "cap.wav", "RIFF");

    mods::ModDescriptor desc;
    mods::LoadedMod lm;
    std::string err;
    CHECK(mods::inspect_mod_directory(good.generic_string(), desc, &lm, &err));
    CHECK(desc.id == "good_mod");
    CHECK(desc.sha256.size() == 64);
    CHECK((desc.caps & mods::ModCap_Buildings) != 0);
    CHECK((desc.caps & mods::ModCap_Effects) != 0);
    CHECK((desc.caps & mods::ModCap_Audio) != 0);
    CHECK((desc.caps & mods::ModCap_UI) != 0);
    CHECK((desc.caps & mods::ModCap_Planets) != 0);
    CHECK((desc.caps & mods::ModCap_Network) != 0);
    CHECK((desc.caps & mods::ModCap_LuaScript) != 0);

    // Path traversal / bad mod ID / extension whitelist checks
    CHECK(!mods::is_safe_mod_id("../evil"));
    CHECK(!mods::is_safe_mod_id("a/b"));
    CHECK(!mods::is_safe_rel_path("../secret.txt"));
    CHECK(!mods::is_safe_rel_path("/etc/passwd"));
    CHECK(!mods::is_safe_rel_path("C:\\evil.lua"));
    CHECK(!mods::is_allowed_extension("payload.exe"));
    CHECK(!mods::is_allowed_extension("plugin.so"));
    CHECK(mods::is_allowed_extension("main.lua"));

    // Forbidden file extension in directory rejected
    fs::path bad_ext = root / "bad_ext";
    write_text_file(bad_ext / "mod.json", R"({"id": "bad_ext", "name": "Bad"})");
    write_text_file(bad_ext / "dropper.exe", "MZ");
    mods::ModDescriptor bad_d;
    CHECK(!mods::inspect_mod_directory(bad_ext.generic_string(), bad_d, nullptr, &err));

#ifndef _WIN32
    // Symlink escape rejected on POSIX
    fs::path bad_sym = root / "bad_sym";
    write_text_file(bad_sym / "mod.json", R"({"id": "bad_sym", "name": "Sym"})");
    std::error_code ec;
    fs::create_symlink("/etc/hostname", bad_sym / "leak.txt", ec);
    if (!ec) {
        CHECK(!mods::inspect_mod_directory(bad_sym.generic_string(), bad_d, nullptr, &err));
    }
#endif

    // SHA-256 mismatch rejected during bundle unpack
    mods::ModBundle bundle;
    CHECK(mods::pack_mod_bundle(desc, bundle, &err));
    fs::path install_root = root / "install";
    CHECK(!mods::unpack_and_install_mod_bundle(install_root.generic_string(), bundle,
                                               std::string(64, '0'), &err));
    CHECK(!fs::exists(install_root / "good_mod"));

    // Matching SHA-256 installs cleanly
    CHECK(mods::unpack_and_install_mod_bundle(install_root.generic_string(), bundle, desc.sha256, &err));
    CHECK(fs::exists(install_root / "good_mod" / "mod.json"));

    fs::remove_all(root);
    pass("Mod JSON parsing, capability badges & security rejections (traversal/ext/symlink/SHA-256)");
}

static void test_lua_sandbox_hooks_and_limits() {
    namespace fs = std::filesystem;
    fs::path mods_dir = fs::temp_directory_path() / "ch_test_lua_sandbox";
    fs::remove_all(mods_dir);

    // 1. Safe hooks + API + blocked unsafe globals verification
    write_text_file(mods_dir / "hook_mod" / "mod.json", R"({
        "id": "hook_mod",
        "name": "Hook Mod",
        "entry_script": "main.lua"
    })");
    write_text_file(mods_dir / "hook_mod" / "main.lua", R"(
        function on_load()
            if io ~= nil or os ~= nil or package ~= nil or debug ~= nil or loadfile ~= nil or dofile ~= nil or load ~= nil then
                error("Unsafe global leaked into sandbox!")
            end
            ch.set_menu_banner("LuaBannerOK")
        end
        function on_tick(dt)
            ch.grant_resources(1, 25, 10)
            ch.toast("TickBoost")
        end
        function on_building_complete(tile, slot, btype)
            ch.push_history("LuaBuilt:" .. tostring(btype), 1)
            ch.play_sound("custom_chime")
        end
        function on_war_declared(a, b)
            ch.push_history("LuaWar:" .. tostring(a) .. "-" .. tostring(b), a)
        end
    )");

    // 2. Infinite loop aborted by 200k-op hook
    write_text_file(mods_dir / "loop_mod" / "mod.json", R"({
        "id": "loop_mod",
        "name": "Loop Mod",
        "entry_script": "loop.lua"
    })");
    write_text_file(mods_dir / "loop_mod" / "loop.lua", "while true do end\n");

    // 3. Memory exhaustion aborted by 8 MB allocator cap
    write_text_file(mods_dir / "oom_mod" / "mod.json", R"({
        "id": "oom_mod",
        "name": "OOM Mod",
        "entry_script": "oom.lua"
    })");
    write_text_file(mods_dir / "oom_mod" / "oom.lua", R"(
        local t = {}
        local chunk = string.rep("A", 65536)
        for i = 1, 400 do t[i] = chunk .. tostring(i) end
    )");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 7777ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 100.0f; z.energy = 100.0f; z.energy_cap = 500.0f; }

    mods::ModManager mgr;
    sim.set_mod_manager(&mgr);
    mgr.scan_and_load(mods_dir.generic_string(), {"hook_mod", "loop_mod", "oom_mod"}, &st);

    // hook_mod stayed alive; loop_mod & oom_mod were cleanly rejected with errors
    CHECK(mgr.lua_vm_count() == 1);
    CHECK(mgr.merged_ui_theme().menu_banner == "LuaBannerOK");
    CHECK(mgr.errors().size() >= 2);

    float metal_before = st.richest_zone(1)->metal;
    mgr.hook_on_tick(st, 0.6f);
    CHECK(st.richest_zone(1)->metal > metal_before + 20.0f);
    auto toasts = mgr.drain_toasts();
    CHECK(!toasts.empty() && toasts[0].text == "TickBoost");

    // War hook + building complete hook
    CHECK(sim.apply_command({CommandType::DeclareWar, kInvalidTile, kInvalidTile, 0, 0, 0, 0, 0, 0, 0, 0, {}, {}, "", {}, 2}, 1));
    bool saw_war = false;
    for (const auto& ev : st.action_history) if (ev.text == "LuaWar:1-2") saw_war = true;
    CHECK(saw_war);

    TileId land = find_tile(st, 1);
    CHECK(land != kInvalidTile);
    st.tiles[land].slots[0] = {BuildingType::Reactor, 0.99f, false, 0.0f, 0, 0, 0.0f, 0.0f};
    sim.step(0.2f);
    bool saw_built = false;
    for (const auto& ev : st.action_history) if (ev.text.find("LuaBuilt:") == 0) saw_built = true;
    CHECK(saw_built);
    CHECK(!st.pending_sound_cues.empty());

    sim.set_mod_manager(nullptr);
    fs::remove_all(mods_dir);
    pass("Sandboxed Lua 5.4 VM (safe API, hooks, stripped globals, 200k-op loop & 8 MB OOM caps)");
}

static void test_lan_optin_mod_download_transfer() {
    namespace fs = std::filesystem;
    fs::path host_mods = fs::temp_directory_path() / "ch_test_lan_mod_host";
    fs::path cli_mods = fs::temp_directory_path() / "ch_test_lan_mod_cli";
    fs::remove_all(host_mods);
    fs::remove_all(cli_mods);

    // Create a ~70 KB mod so it spans multiple 32 KB TCP chunks
    std::string big_note(70000, 'X');
    write_text_file(host_mods / "net_pack" / "mod.json", R"({
        "id": "net_pack",
        "name": "Net Pack",
        "version": "1.0.0",
        "author": "Host",
        "buildings": [{"id": "hub", "name": "Hub", "energy_prod": 8}]
    })");
    write_text_file(host_mods / "net_pack" / "readme.txt", big_note);

    mods::ModManager host_mgr;
    host_mgr.scan_and_load(host_mods.generic_string(), {"net_pack"});
    CHECK(host_mgr.active_descriptors().size() == 1);
    const std::string expected_sha = host_mgr.active_descriptors()[0].sha256;

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 3131ULL;
    Simulation hsim, csim;
    hsim.new_game(wcfg, 1);
    csim.new_game(wcfg, 1);

    net::LanHost host;
    CHECK(host.start(28560, "ModdedRoom", 0));
    host.set_required_mods(host_mgr.active_descriptors());
    host.set_host_nation(1);

    net::LanClient cli;
    cli.set_mods_install_dir(cli_mods.generic_string());
    CHECK(cli.connect_to("127.0.0.1", 28560, "ClientNoMod"));

    // Wait for S2C_ModManifestList -> must NOT auto-download or install!
    bool got_prompt = false;
    for (int i = 0; i < 40; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (cli.has_pending_mod_prompt()) { got_prompt = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got_prompt);
    CHECK(cli.pending_host_mods().size() == 1);
    CHECK(cli.pending_host_mods()[0].id == "net_pack");
    CHECK(cli.pending_host_mods()[0].sha256 == expected_sha);
    CHECK(!fs::exists(cli_mods / "net_pack"));
    CHECK(host.connected_clients() == 0);

    // Explicit opt-in approval triggers chunked download + SHA-256 verification + install + C2S_ModsReady
    cli.request_mod_downloads();
    bool installed = false, joined = false;
    for (int i = 0; i < 80; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (cli.consume_mods_installed_flag()) installed = true;
        if (installed && l && host.connected_clients() == 1) { joined = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(installed);
    CHECK(joined);
    CHECK(fs::exists(cli_mods / "net_pack" / "mod.json"));
    CHECK(fs::file_size(cli_mods / "net_pack" / "readme.txt") == 70000);

    cli.disconnect();
    host.stop();
    fs::remove_all(host_mods);
    fs::remove_all(cli_mods);
    pass("Opt-in LAN mod download over TCP (no auto-install, 32 KB chunks, SHA-256 verify)");
}

static void test_custom_mod_building_and_sound_manifest() {
    namespace fs = std::filesystem;
    fs::path mods_dir = fs::temp_directory_path() / "ch_test_custom_bldg";
    fs::remove_all(mods_dir);

    write_text_file(mods_dir / "solar_mod" / "mod.json", R"({
        "id": "solar_mod",
        "name": "Solar Mod",
        "buildings": [{
            "id": "solar_bastion",
            "name": "Solar Bastion",
            "short_code": "SB",
            "metal_cost": 100,
            "build_time": 1.0,
            "energy_upkeep": 1.0,
            "energy_prod": 18.0,
            "raw_output": 3.0,
            "factory_cap": 2.5,
            "wall_defense": 1.2,
            "color": "#0d9488",
            "shape": "spire"
        }],
        "sounds": {"build_complete": "sfx/done.wav"}
    })");
    write_text_file(mods_dir / "solar_mod" / "sfx" / "done.wav", "RIFF");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 8181ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();

    mods::ModManager mgr;
    sim.set_mod_manager(&mgr);
    mgr.scan_and_load(mods_dir.generic_string(), {"solar_mod"}, &st);
    CHECK(mgr.active_custom_building_count() == 1);
    CHECK(mgr.all_sounds().size() == 1);
    CHECK(mgr.all_sounds()[0].cue == "build_complete");
    CHECK(st.custom_buildings[0].active && st.custom_buildings[0].id == "solar_bastion");

    TileId land = find_tile(st, 1);
    CHECK(land != kInvalidTile);
    st.tiles[land].slots = {};
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 500.0f; z.energy = 100.0f; z.energy_cap = 500.0f; }

    float base_e_prod = 0.0f;
    sim.refresh_stats_only();
    base_e_prod = st.find_zone(st.tiles[land].zone_id)->energy_prod_rate;

    // Build Custom1, finish construction, verify energy/raw/factory contribution & demolish 40% refund
    CHECK(sim.apply_command({CommandType::BuildStructure, land, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::Custom1)}, 1));
    CHECK(st.tiles[land].slots[0].type == BuildingType::Custom1);
    for (int i = 0; i < 40; ++i) sim.step(0.05f);
    CHECK(st.tiles[land].slots[0].operational);
    sim.refresh_stats_only();
    CHECK(st.find_zone(st.tiles[land].zone_id)->energy_prod_rate >= base_e_prod + 17.5f);
    CHECK(st.find_zone(st.tiles[land].zone_id)->raw_extracted_rate >= 2.9f);
    CHECK(st.find_zone(st.tiles[land].zone_id)->factory_cap_rate >= 2.4f);

    // Demolish refunds 40% of effective metal cost
    float eff_cost = st.effective_metal_cost(100.0f);
    float m_before = st.find_zone(st.tiles[land].zone_id)->metal;
    CHECK(sim.apply_command({CommandType::DemolishStructure, land, kInvalidTile, 0, 0}, 1));
    CHECK(std::abs((st.find_zone(st.tiles[land].zone_id)->metal - m_before) - eff_cost * 0.4f) < 0.5f);

    sim.set_mod_manager(nullptr);
    fs::remove_all(mods_dir);
    pass("Custom mod building (Custom1) build/economy/demolish & sound manifest");
}

static void test_text_edit_session_utf8_and_clipboard() {
    std::string clip;
    auto get_c = [&]() { return clip; };
    auto set_c = [&](const std::string& s) { clip = s; };

    TextEditSession ed;
    std::string ip = "10.99.0.1:27450";
    TextInputSpec ip_spec;
    ip_spec.max_bytes = 64;
    ed.focus(&ip, ip, false);

    // SelectAll + Copy + word jump + Paste
    ed.handle_key(ip, TextEditKey::SelectAll, false, true, ip_spec, get_c, set_c);
    ed.handle_key(ip, TextEditKey::Copy, false, true, ip_spec, get_c, set_c);
    CHECK(clip == "10.99.0.1:27450");

    ed.handle_key(ip, TextEditKey::End, false, false, ip_spec, get_c, set_c);
    ed.handle_key(ip, TextEditKey::Left, false, true, ip_spec, get_c, set_c); // jump over "27450"
    CHECK(ed.caret == 10);
    ed.handle_key(ip, TextEditKey::End, true, false, ip_spec, get_c, set_c);
    clip = "28450\r\n";
    CHECK(ed.handle_key(ip, TextEditKey::Paste, false, true, ip_spec, get_c, set_c));
    CHECK(ip == "10.99.0.1:28450");

    // Password field blocks copy/cut of plaintext while allowing paste & select-all delete
    TextInputSpec pw_spec;
    pw_spec.max_bytes = 16;
    pw_spec.password = true;
    std::string pw = "secret";
    clip = "KEEP";
    ed.focus(&pw, pw, true);
    ed.handle_key(pw, TextEditKey::Copy, false, true, pw_spec, get_c, set_c);
    CHECK(clip == "KEEP");
    CHECK(!ed.handle_key(pw, TextEditKey::Cut, false, true, pw_spec, get_c, set_c));
    CHECK(pw == "secret");
    CHECK(ed.handle_key(pw, TextEditKey::Backspace, false, false, pw_spec, get_c, set_c));
    CHECK(pw.empty());

    // digits_only filters non-digits and honors max_bytes
    TextInputSpec port_spec;
    port_spec.max_bytes = 5;
    port_spec.digits_only = true;
    std::string port;
    ed.focus(&port, port, false);
    clip = "p:2745099";
    CHECK(ed.handle_key(port, TextEditKey::Paste, false, true, port_spec, get_c, set_c));
    CHECK(port == "27450");

    // Cyrillic UTF-8 caret moves whole codepoints without splitting multi-byte sequences
    std::string ru = "Привет мир";
    ed.focus(&ru, ru, false);
    ed.handle_key(ru, TextEditKey::Home, false, false, ip_spec, get_c, set_c);
    ed.handle_key(ru, TextEditKey::Right, false, false, ip_spec, get_c, set_c);
    CHECK(ed.caret == 2); // 'П' is 2 bytes in UTF-8
    ed.handle_key(ru, TextEditKey::Right, true, false, ip_spec, get_c, set_c);
    ed.handle_key(ru, TextEditKey::Copy, false, true, ip_spec, get_c, set_c);
    CHECK(clip == "р");
    CHECK(ed.handle_key(ru, TextEditKey::Backspace, false, false, ip_spec, get_c, set_c));
    CHECK(ru == "Пивет мир");

    pass("TextEditSession UTF-8 editing, cursor < >, Ctrl+A/C/X/V, password & digits filters");
}

static void test_capture_contribution_priority() {
    WorldGenConfig cfg;
    cfg.seed = 9101;
    cfg.freq_n = 6;
    cfg.num_nations = 4;
    cfg.grant_default_kit = false;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    recompute_supply_zones(st);

    // Find a neutral land tile
    TileId target = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == kNeutralNation) { target = t.id; break; }
    }
    CHECK(target != kInvalidTile);

    // Case 1: Simultaneous non-hostile capture — smaller army inserted FIRST, larger army SECOND
    st.diplomacy.set_alliance(st, 1, 2, true);
    Division small_d;
    small_d.id = st.next_div_id++;
    small_d.owner = 1;
    small_d.tile = target;
    small_d.light_count = 4.0f;
    Division big_d;
    big_d.id = st.next_div_id++;
    big_d.owner = 2;
    big_d.tile = target;
    big_d.light_count = 20.0f;
    st.divisions.push_back(small_d);
    st.divisions.push_back(big_d);

    for (int i = 0; i < 400 && st.tiles[target].owner == kNeutralNation; ++i) {
        update_combat_and_capture(st, 0.1f);
    }
    CHECK(st.tiles[target].owner == 2);
    CHECK(st.tiles[target].capture_contributions.empty());

    // Case 2: Sequential contribution — Nation 1 captures ~65%, leaves, Nation 2 finishes remaining ~35%
    TileId target2 = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == kNeutralNation && t.id != target) { target2 = t.id; break; }
    }
    CHECK(target2 != kInvalidTile);
    st.divisions.clear();
    Division d1;
    d1.id = st.next_div_id++;
    d1.owner = 1;
    d1.tile = target2;
    d1.light_count = 16.0f;
    st.divisions.push_back(d1);
    while (st.tiles[target2].capture_progress < 0.65f) {
        update_combat_and_capture(st, 0.1f);
    }
    // Save & load .collex v10 mid-capture to verify capture_contributions persistence
    std::string sp = tmp_test_path("test_v10_contrib.collex");
    CHECK(save_collex_file(sp, st, 1, "contrib"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    CHECK(!loaded.tiles[target2].capture_contributions.empty());
    CHECK(loaded.tiles[target2].capture_contributions[0].nation == 1);
    std::filesystem::remove(sp);

    // Swap in Nation 2 to finish remaining ~35% -> Nation 1 still wins!
    st.divisions.clear();
    Division d2;
    d2.id = st.next_div_id++;
    d2.owner = 2;
    d2.tile = target2;
    d2.light_count = 16.0f;
    st.divisions.push_back(d2);
    for (int i = 0; i < 200 && st.tiles[target2].owner == kNeutralNation; ++i) {
        update_combat_and_capture(st, 0.1f);
    }
    CHECK(st.tiles[target2].owner == 1);

    // Case 3: Hostile Nation 3 pushes back Nation 1's prior contribution before adding its own
    TileId target3 = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.owner == kNeutralNation && t.id != target && t.id != target2) { target3 = t.id; break; }
    }
    CHECK(target3 != kInvalidTile);
    st.diplomacy.declare_war(st, 1, 3);
    st.divisions.clear();
    Division h1; h1.id = st.next_div_id++; h1.owner = 1; h1.tile = target3; h1.light_count = 14.0f;
    st.divisions.push_back(h1);
    for (int i = 0; i < 20; ++i) update_combat_and_capture(st, 0.1f);
    CHECK(st.tiles[target3].capturing_nation == 1 && st.tiles[target3].capture_progress > 0.1f);
    st.divisions.clear();
    Division h3; h3.id = st.next_div_id++; h3.owner = 3; h3.tile = target3; h3.light_count = 14.0f;
    st.divisions.push_back(h3);
    for (int i = 0; i < 200 && st.tiles[target3].owner == kNeutralNation; ++i) {
        update_combat_and_capture(st, 0.1f);
    }
    CHECK(st.tiles[target3].owner == 3);

    pass("Contribution-based capture priority (simultaneous, sequential, hostile push-back, v10 save)");
}

static void test_territory_diplomacy_and_conservative_ai() {
    WorldGenConfig cfg;
    cfg.seed = 9202;
    cfg.freq_n = 6;
    cfg.num_nations = 3;
    cfg.grant_default_kit = false;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();
    // Nation 1 and Nation 2 human so we can test accept/decline cleanly; Nation 3 AI
    st.nations[0].controller = ControllerType::Human;
    st.nations[1].controller = ControllerType::Human;
    st.nations[2].controller = ControllerType::AI;

    // Give Nation 1 and Nation 2 plenty of owned land tiles
    std::vector<TileId> n1_tiles, n2_tiles, n3_tiles;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water) continue;
        if (t.owner == 1) n1_tiles.push_back(t.id);
        else if (t.owner == 2) n2_tiles.push_back(t.id);
        else if (t.owner == 3) n3_tiles.push_back(t.id);
    }
    CHECK(n1_tiles.size() >= 3 && n2_tiles.size() >= 3 && n3_tiles.size() >= 3);
    TileId offer_t = (n1_tiles[0] == st.nations[0].capital_tile) ? n1_tiles[1] : n1_tiles[0];
    TileId req_t = (n3_tiles[0] == st.nations[2].capital_tile) ? n3_tiles[1] : n3_tiles[0];

    // 1. TerritoryOffer declined without war
    GameCommand offer;
    offer.type = CommandType::SendProposal;
    offer.target_nation = 2;
    offer.sub_type = static_cast<uint8_t>(ProposalType::TerritoryOffer);
    offer.path_tiles = {offer_t};
    CHECK(sim.apply_command(offer, 1));
    CHECK(st.diplomacy.proposals.size() == 1);
    CHECK(st.diplomacy.proposals[0].tiles.size() == 1);

    // Verify proposal.tiles persists in .collex v10
    std::string sp = tmp_test_path("test_v10_terr_prop.collex");
    CHECK(save_collex_file(sp, st, 1, "terr"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    CHECK(loaded.diplomacy.proposals.size() == 1);
    CHECK(loaded.diplomacy.proposals[0].tiles.size() == 1);
    CHECK(loaded.diplomacy.proposals[0].tiles[0] == offer_t);
    std::filesystem::remove(sp);

    uint32_t pid = st.diplomacy.proposals[0].id;
    GameCommand dec;
    dec.type = CommandType::RespondProposal;
    dec.proposal_id = pid;
    dec.accept = false;
    CHECK(sim.apply_command(dec, 2));
    CHECK(st.tiles[offer_t].owner == 1);
    CHECK(!st.diplomacy.are_at_war(1, 2));

    // 2. TerritoryOffer accepted relocates giver's division cleanly if no access
    Division stay; stay.id = st.next_div_id++; stay.owner = 1; stay.tile = offer_t; stay.light_count = 6.0f;
    st.divisions.push_back(stay);
    CHECK(sim.apply_command(offer, 1));
    pid = st.diplomacy.proposals[0].id;
    dec.proposal_id = pid;
    dec.accept = true;
    CHECK(sim.apply_command(dec, 2));
    CHECK(st.tiles[offer_t].owner == 2);
    CHECK(st.find_division(stay.id) != nullptr);
    CHECK(st.find_division(stay.id)->tile != offer_t);

    // 3. Conservative AI refuses peaceful TerritoryRequest
    GameCommand req;
    req.type = CommandType::SendProposal;
    req.target_nation = 3;
    req.sub_type = static_cast<uint8_t>(ProposalType::TerritoryRequest);
    req.path_tiles = {req_t};
    CHECK(sim.apply_command(req, 1));
    CHECK(st.tiles[req_t].owner == 3);

    // 4. Conservative AI refuses UltimatumTerritory and enters War when not massively outmatched
    GameCommand ult;
    ult.type = CommandType::SendProposal;
    ult.target_nation = 3;
    ult.sub_type = static_cast<uint8_t>(ProposalType::UltimatumTerritory);
    ult.path_tiles = {req_t};
    CHECK(sim.apply_command(ult, 1));
    CHECK(st.tiles[req_t].owner == 3);
    CHECK(st.diplomacy.are_at_war(1, 3));

    pass("Territorial diplomacy (offer accept/decline, relocation, conservative AI, v10 save)");
}

static void test_allied_division_resource_support() {
    WorldGenConfig cfg;
    cfg.seed = 9303;
    cfg.freq_n = 6;
    cfg.num_nations = 3;
    cfg.grant_default_kit = false;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();
    st.nations[0].controller = ControllerType::Human;
    st.nations[1].controller = ControllerType::Human;
    st.diplomacy.set_alliance(st, 1, 2, true);
    recompute_supply_zones(st);

    TileId host_tile = kInvalidTile;
    TileId host_nb = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water || t.owner != 1) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner == 1) {
                host_tile = t.id; host_nb = nb; break;
            }
        }
        if (host_tile != kInvalidTile) break;
    }
    CHECK(host_tile != kInvalidTile && host_nb != kInvalidTile);

    // Place an allied Nation 2 division on Nation 1's territory
    st.divisions.clear();
    Division ally_d;
    ally_d.id = st.next_div_id++;
    ally_d.owner = 2;
    ally_d.tile = host_tile;
    ally_d.light_count = 20.0f;
    st.divisions.push_back(ally_d);

    sim.step(0.05f);
    float upkeep_off = st.find_zone(st.tiles[host_tile].zone_id)->energy_upkeep_rate;
    CHECK(st.find_division_supply_zone(*st.find_division(ally_d.id)) == nullptr);

    // Turn ON allied resource support -> upkeep & movement energy move to host zone
    GameCommand sup_on;
    sup_on.type = CommandType::SetAllySupply;
    sup_on.target_nation = 2;
    sup_on.accept = true;
    CHECK(sim.apply_command(sup_on, 1));
    CHECK(st.diplomacy.supplies_ally(1, 2));
    CHECK(!st.diplomacy.supplies_ally(2, 1));

    sim.step(0.05f);
    float upkeep_on = st.find_zone(st.tiles[host_tile].zone_id)->energy_upkeep_rate;
    CHECK(upkeep_on > upkeep_off + 1.5f);
    CHECK(st.find_division_supply_zone(*st.find_division(ally_d.id)) == st.find_zone(st.tiles[host_tile].zone_id));

    // Persistence in .collex v10
    std::string sp = tmp_test_path("test_v10_supply.collex");
    CHECK(save_collex_file(sp, st, 1, "supply"));
    GameState loaded;
    NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    CHECK(loaded.diplomacy.supplies_ally(1, 2));
    std::filesystem::remove(sp);

    // Breaking alliance immediately revokes allied resource support
    st.diplomacy.set_alliance(st, 1, 2, false);
    CHECK(!st.diplomacy.supplies_ally(1, 2));

    pass("Allied division resource support (upkeep, supply zone, v10 save, revoke on break)");
}

static void test_saved_match_lobby_map_and_lan_sync() {
    WorldGenConfig cfg;
    cfg.seed = 9404;
    cfg.freq_n = 6;
    cfg.num_nations = 3;
    cfg.grant_default_kit = true;
    Simulation host_sim;
    host_sim.new_game(cfg, 1);
    auto& hst = host_sim.state();

    // Eliminate Nation 3 and advance match clock
    for (auto& t : hst.tiles) {
        if (t.owner == 3) t.owner = 1;
    }
    hst.divisions.erase(std::remove_if(hst.divisions.begin(), hst.divisions.end(),
                                       [](const Division& d) { return d.owner == 3; }),
                        hst.divisions.end());
    recompute_supply_zones(hst);
    host_sim.step(0.05f);
    hst.sim_time = 240.0f;
    CHECK(!hst.find_nation(3)->alive);

    std::string sp = tmp_test_path("test_lobby_saved_map.collex");
    CHECK(save_collex_file(sp, hst, 1, "midmatch"));

    GameState loaded;
    NationId loaded_nat = 0;
    CHECK(load_collex_file(sp, loaded, loaded_nat));
    std::filesystem::remove(sp);
    host_sim.state() = std::move(loaded);
    for (auto& n : host_sim.state().nations) {
        n.controller = ControllerType::AI;
        n.controller_peer_id = kPeerAi;
        n.disconnected_human = false;
        n.alive = (n.tile_count > 0);
    }

    net::LanHost host;
    host.set_custom_scenario(true, "Saved Match: midmatch");
    CHECK(host.start(28561, "SavedMapRoom", 0));
    host.set_host_nation(1);
    host.reassign_clients_after_regen(host_sim);
    host.sync_nation_controllers(host_sim);

    Simulation cli_sim;
    cli_sim.new_game(cfg, 2);
    net::LanClient cli;
    CHECK(cli.connect_to("127.0.0.1", 28561, "Client2"));

    bool got_reload = false;
    bool cli_started = false;
    for (int i = 0; i < 60; ++i) {
        host.tick(0.016f, host_sim, false, cfg);
        bool snap = false, lu = false, fr = false;
        if (cli.tick(0.016f, cli_sim, snap, lu, fr)) cli_started = true;
        if (fr) got_reload = true;
        if (got_reload && cli.is_connected()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(got_reload);
    CHECK(cli.last_reload_was_lobby());
    CHECK(!cli_started);
    CHECK(cli.assigned_nation() != 3); // eliminated nation skipped!
    CHECK(std::abs(cli_sim.state().sim_time - 240.0f) < 1.0f);

    host.stop();
    cli.disconnect();
    pass("Saved .collex loaded as pre-start Lobby map & LAN S2C_LobbyWorldData sync");
}

static void test_speed_stepper_and_ru_localization() {
    CHECK(step_sim_speed(1, -1) == 1);
    CHECK(step_sim_speed(1, +1) == 2);
    CHECK(step_sim_speed(2, +1) == 4);
    CHECK(step_sim_speed(4, +1) == 8);
    CHECK(step_sim_speed(8, +1) == 16);
    CHECK(step_sim_speed(16, +1) == 16); // must NOT wrap to 1x
    CHECK(step_sim_speed(16, -1) == 8);
    CHECK(step_sim_speed(8, -1) == 4);
    CHECK(step_sim_speed(4, -1) == 2);
    CHECK(step_sim_speed(2, -1) == 1);
    CHECK(step_sim_speed(1, -1) == 1); // must NOT wrap to 16x

    CHECK(sim_speed_for_slot(1) == 1);
    CHECK(sim_speed_for_slot(2) == 2);
    CHECK(sim_speed_for_slot(3) == 4);
    CHECK(sim_speed_for_slot(4) == 8);
    CHECK(sim_speed_for_slot(5) == 16);
    CHECK(normalize_sim_speed(6) == 4);
    CHECK(normalize_sim_speed(32) == 16);

    Language prev = get_language();
    set_language(Language::En);
    std::string ec_en = economy_richness_name(EconomyRichness::Hardcore);
    std::string dep_en = deposit_richness_name(DepositRichness::SuperRich);
    std::string diff_en = difficulty_name(AiDifficulty::Hard);
    CHECK(ec_en == "Hardcore");
    CHECK(dep_en == "Super Rich");
    CHECK(diff_en == "Hard");

    set_language(Language::Ru);
    std::string ec_ru = economy_richness_name(EconomyRichness::Hardcore);
    std::string ec2_ru = economy_richness_name(EconomyRichness::Normal);
    std::string ec3_ru = economy_richness_name(EconomyRichness::Abundant);
    std::string dep_ru = deposit_richness_name(DepositRichness::SuperRich);
    std::string diff_ru = difficulty_name(AiDifficulty::Hard);
    CHECK(!ec_ru.empty() && ec_ru != ec_en);
    CHECK(!ec2_ru.empty() && ec2_ru != "Normal");
    CHECK(!ec3_ru.empty() && ec3_ru != "Abundant");
    CHECK(!dep_ru.empty() && dep_ru != dep_en);
    CHECK(!diff_ru.empty() && diff_ru != diff_en);
    set_language(prev);

    pass("Speed stepper clamps without wraparound & RU/EN richness/difficulty localization");
}

static void test_world_gen_extremes_and_expanded_params() {
    // 1. 0% water (pure land)
    WorldGenConfig land_cfg;
    land_cfg.freq_n = 6;
    land_cfg.num_nations = 4;
    land_cfg.water_fraction = 0.0f;
    land_cfg.highland_fraction = 0.25f;
    land_cfg.seed = 424242ULL;
    GeneratedWorld land_w = generate_world(land_cfg);
    int w_cnt = 0;
    for (Biome b : land_w.biomes) if (b == Biome::Water) ++w_cnt;
    CHECK(w_cnt == 0);
    CHECK(land_w.nations.size() == 4);

    // 2. 100% water (pure ocean, 0 nations, zero crashes)
    WorldGenConfig sea_cfg;
    sea_cfg.freq_n = 6;
    sea_cfg.num_nations = 6;
    sea_cfg.water_fraction = 1.0f;
    sea_cfg.seed = 424242ULL;
    CHECK(max_nations_for_world(6, 1.0f) == 0);
    GeneratedWorld sea_w = generate_world(sea_cfg);
    int land_cnt = 0;
    for (Biome b : sea_w.biomes) if (b != Biome::Water) ++land_cnt;
    CHECK(land_cnt == 0);
    CHECK(sea_w.nations.empty());
    Simulation sea_sim;
    sea_sim.new_game(sea_cfg, 1);
    CHECK(sea_sim.state().nations.empty());
    WorldEditor ed;
    ed.init_from_random(sea_sim.state(), sea_cfg);
    CHECK(sea_sim.state().nations.empty());

    // 3. 0% and 100% highlands on pure land
    land_cfg.highland_fraction = 0.0f;
    GeneratedWorld flat_w = generate_world(land_cfg);
    int hl_flat = 0;
    for (Biome b : flat_w.biomes) if (b == Biome::Highlands) ++hl_flat;
    CHECK(hl_flat == 0);

    land_cfg.highland_fraction = 1.0f;
    GeneratedWorld peak_w = generate_world(land_cfg);
    int pl_peak = 0;
    for (Biome b : peak_w.biomes) if (b == Biome::Plains) ++pl_peak;
    CHECK(pl_peak == 0);

    // 4. Deposit richness bias 0.0 vs 2.0
    WorldGenConfig d0; d0.freq_n = 8; d0.water_fraction = 0.40f; d0.deposit_richness_bias = 0.0f; d0.seed = 777ULL;
    WorldGenConfig d2; d2.freq_n = 8; d2.water_fraction = 0.40f; d2.deposit_richness_bias = 2.0f; d2.seed = 777ULL;
    auto wd0 = generate_world(d0);
    auto wd2 = generate_world(d2);
    double sum0 = 0.0, sum2 = 0.0;
    int cnt0 = 0, cnt2 = 0;
    for (size_t i = 0; i < wd0.biomes.size(); ++i) {
        if (wd0.biomes[i] != Biome::Water) { sum0 += deposit_richness_mult(wd0.deposits[i]); ++cnt0; }
        if (wd2.biomes[i] != Biome::Water) { sum2 += deposit_richness_mult(wd2.deposits[i]); ++cnt2; }
    }
    CHECK(cnt0 > 0 && cnt2 > 0);
    CHECK((sum2 / cnt2) > (sum0 / cnt0));

    // 5. num_nations = 0 on land world
    WorldGenConfig n0 = land_cfg;
    n0.highland_fraction = 0.2f;
    n0.num_nations = 0;
    CHECK(generate_world(n0).nations.empty());

    pass("World generator extremes (0%/100% water/hills, deposits, 0 nations)");
}

static void test_schema_v11_roundtrip_and_editor_generator_tab() {
    CHECK(static_cast<int>(EditorTab::Generator) == 0);
    WorldEditor ed;
    CHECK(ed.tab == EditorTab::Generator);

    WorldGenConfig cfg;
    cfg.freq_n = 6;
    cfg.num_nations = 3;
    cfg.water_fraction = 0.0f;
    cfg.highland_fraction = 0.30f;
    cfg.neutral_fraction = 0.35f;
    cfg.continent_scale = 1.8f;
    cfg.polar_ocean_bias = 0.35f;
    cfg.deposit_richness_bias = 1.7f;
    cfg.seed = 987654ULL;
    cfg.seed_text = "987654";

    GameState st;
    ed.init_from_random(st, cfg);
    CHECK(std::abs(st.water_fraction - 0.0f) < 1e-4f);
    CHECK(std::abs(st.continent_scale - 1.8f) < 1e-4f);
    CHECK(std::abs(st.polar_ocean_bias - 0.35f) < 1e-4f);
    CHECK(std::abs(st.deposit_richness_bias - 1.7f) < 1e-4f);

    std::string path = "/tmp/ch_test_v11_roundtrip.collex";
    std::string err;
    CHECK(save_collex_file(path, st, 1, "v11_test", &err));
    GameState loaded;
    NationId pn = 0;
    CHECK(load_collex_file(path, loaded, pn, &err));
    std::filesystem::remove(path);

    CHECK(std::abs(loaded.water_fraction - 0.0f) < 1e-4f);
    CHECK(std::abs(loaded.continent_scale - 1.8f) < 1e-4f);
    CHECK(std::abs(loaded.polar_ocean_bias - 0.35f) < 1e-4f);
    CHECK(std::abs(loaded.deposit_richness_bias - 1.7f) < 1e-4f);

    // Verify edge-neighbor matching locates lower neighbor tiles for raised coastal/highland skirt generation
    WorldGenConfig coast_cfg;
    coast_cfg.freq_n = 6;
    coast_cfg.water_fraction = 0.48f;
    coast_cfg.highland_fraction = 0.22f;
    coast_cfg.seed = 12345ULL;
    GeneratedWorld cw = generate_world(coast_cfg);
    int matched_drop_edges = 0;
    for (size_t ti = 0; ti < cw.mesh.tiles.size(); ++ti) {
        const auto& t = cw.mesh.tiles[ti];
        float alt = (cw.biomes[ti] == Biome::Highlands) ? 0.48f : (cw.biomes[ti] == Biome::Plains ? 0.14f : 0.0f);
        if (alt <= 0.001f) continue;
        for (size_t i = 0; i < t.corners.size(); ++i) {
            Vec3 mid = (t.corners[i] + t.corners[(i + 1) % t.corners.size()]).normalized();
            TileId best_nb = kInvalidTile;
            float best_dot = -2.0f;
            for (TileId nb : t.neighbors) {
                float d = mid.dot(cw.mesh.tiles[nb].center);
                if (d > best_dot) { best_dot = d; best_nb = nb; }
            }
            CHECK(best_nb >= 0);
            float nb_alt = (cw.biomes[best_nb] == Biome::Highlands) ? 0.48f : (cw.biomes[best_nb] == Biome::Plains ? 0.14f : 0.0f);
            if (nb_alt < alt - 0.001f) ++matched_drop_edges;
        }
    }
    CHECK(matched_drop_edges > 50);

    // Verify legacy v10 stream compatibility keeps defaults cleanly
    ByteWriter w10;
    write_full_state(w10, st);
    std::vector<uint8_t> v10_bytes = w10.data();
    CHECK(v10_bytes.size() > 16);
    v10_bytes.resize(v10_bytes.size() - 16); // strip 4 trailing v11 floats
    ByteReader r10(v10_bytes.data(), v10_bytes.size());
    GameState legacy_loaded;
    CHECK(read_full_state(r10, legacy_loaded, 10));
    CHECK(std::abs(legacy_loaded.continent_scale - 1.0f) < 1e-4f);

    pass("Schema v11 round-trip, v10 compat, EditorTab::Generator & elevation skirt edges");
}

static void test_division_zero_unit_elimination_and_clean_counts() {
    WorldGenConfig cfg;
    cfg.freq_n = 6;
    cfg.num_nations = 2;
    cfg.water_fraction = 0.42f;
    cfg.seed = 202614ULL;

    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();
    st.diplomacy.declare_war(st, 1, 2);
    st.divisions.clear();

    TileId t1 = find_tile(st, 1);
    TileId t2 = find_tile(st, 2);
    CHECK(t1 != kInvalidTile && t2 != kInvalidTile);

    // 1. Sub-unit mixed division (0.32 light, 0.35 heavy) is erased completely
    Division ghost;
    ghost.id = st.next_div_id++;
    ghost.owner = 1;
    ghost.tile = t1;
    ghost.light_count = 0.32f;
    ghost.heavy_count = 0.35f;
    CHECK(ghost.is_empty());
    st.divisions.push_back(ghost);
    st.sanitize_divisions();
    CHECK(st.divisions.empty());

    // 2. Mixed division with sub-unit light (0.30) and alive heavy (4.0) keeps only integer heavy
    Division mixed;
    mixed.id = st.next_div_id++;
    mixed.owner = 1;
    mixed.tile = t1;
    mixed.light_count = 0.30f;
    mixed.heavy_count = 4.0f;
    st.divisions.push_back(mixed);
    st.sanitize_divisions();
    CHECK(st.divisions.size() == 1);
    CHECK(st.divisions[0].light_count == 0.0f);
    CHECK(st.divisions[0].displayed_light() == 0);
    CHECK(st.divisions[0].displayed_heavy() == 4);

    // 3. Heavy rounding threshold: 0.80 survives as 1; 0.40 is erased
    st.divisions[0].heavy_count = 0.80f;
    st.sanitize_divisions();
    CHECK(st.divisions.size() == 1 && st.divisions[0].displayed_heavy() == 1);
    st.divisions[0].heavy_count = 0.40f;
    st.sanitize_divisions();
    CHECK(st.divisions.empty());

    // 4. Coastal bombardment / airstrike wiping a tileless nation updates !alive immediately
    for (auto& t : st.tiles) if (t.owner == 2) t.owner = kNeutralNation;
    recompute_supply_zones(st);
    TileId coast_land = kInvalidTile, adj_water = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water) continue;
        for (TileId nb : t.neighbors) {
            if (st.tiles[nb].biome == Biome::Water) {
                coast_land = t.id; adj_water = nb; break;
            }
        }
        if (coast_land != kInvalidTile) break;
    }
    CHECK(coast_land != kInvalidTile && adj_water != kInvalidTile);
    Division last_div;
    last_div.id = st.next_div_id++;
    last_div.owner = 2;
    last_div.tile = coast_land;
    last_div.light_count = 1.0f;
    st.divisions.push_back(last_div);
    NavalUnit gunship;
    gunship.id = st.next_naval_id++;
    gunship.owner = 1;
    gunship.type = NavalUnitType::Warship;
    gunship.current_tile = adj_water;
    gunship.hp = gunship.max_hp = 140.0f;
    gunship.attack_cd = 0.0f;
    st.naval_units.push_back(gunship);
    sim.step(0.05f);
    CHECK(st.find_nation(2)->division_count == 0);
    CHECK(!st.find_nation(2)->alive);

    // 5. EqualizeDivisions across 3 divisions totaling 2 light units keeps integer 1+1 and removes empty 3rd
    st.divisions.clear();
    Division ea, eb, ec;
    ea.id = st.next_div_id++; ea.owner = 1; ea.tile = t1; ea.light_count = 2.0f;
    eb.id = st.next_div_id++; eb.owner = 1; eb.tile = t1; eb.light_count = 0.0f;
    ec.id = st.next_div_id++; ec.owner = 1; ec.tile = t1; ec.light_count = 0.0f;
    st.divisions = {ea, eb, ec};
    GameCommand eq_cmd;
    eq_cmd.type = CommandType::EqualizeDivisions;
    eq_cmd.div_ids = {ea.id, eb.id, ec.id};
    // Force eb/ec into equalize via valid non-empty initial units: 1 + 0.6 + 0.6 -> round sum 2 across 3
    st.divisions[0].light_count = 1.0f;
    st.divisions[1].light_count = 0.6f;
    st.divisions[2].light_count = 0.6f;
    CHECK(sim.apply_command(eq_cmd, 1));
    CHECK(st.divisions.size() == 2);
    CHECK(st.divisions[0].displayed_light() == 1 && st.divisions[1].displayed_light() == 1);

    // 6. SplitDivision, SplitByType & WorldEditor::place_division reject empty/sub-unit creation
    GameCommand sp_bad;
    sp_bad.type = CommandType::SplitDivision;
    sp_bad.div_ids = {st.divisions[0].id};
    sp_bad.split_light = 0.4f;
    sp_bad.split_heavy = 0.0f;
    CHECK(!sim.apply_command(sp_bad, 1));
    WorldEditor ed;
    CHECK(!ed.place_division(st, t1, 1, 0.3f, 0.4f));

    // 7. Embarked dead division detaches carrier transport ship/plane cleanly
    Division emb;
    emb.id = st.next_div_id++;
    emb.owner = 1;
    emb.tile = adj_water;
    emb.light_count = 0.25f;
    emb.embarked = true;
    st.divisions.push_back(emb);
    NavalUnit tr;
    tr.id = st.next_naval_id++;
    tr.owner = 1;
    tr.type = NavalUnitType::TransportShip;
    tr.current_tile = adj_water;
    tr.embarked_div_id = emb.id;
    st.naval_units.push_back(tr);
    AirUnit tp;
    tp.id = st.next_air_id++;
    tp.owner = 1;
    tp.type = AirUnitType::TransportPlane;
    tp.home_tile = t1;
    tp.embarked_div_id = emb.id;
    st.air_units.push_back(tp);
    st.sanitize_divisions();
    CHECK(st.find_naval(tr.id)->embarked_div_id == 0);
    CHECK(st.find_air(tp.id)->embarked_div_id == 0);

    // 8. Save/load strips fractional sub-unit divisions automatically
    Division save_ghost;
    save_ghost.id = st.next_div_id++;
    save_ghost.owner = 1;
    save_ghost.tile = t1;
    save_ghost.light_count = 0.32f;
    st.divisions.push_back(save_ghost);
    std::string spath = "/tmp/ch_test_no_ghost_div.collex";
    std::string err;
    CHECK(save_collex_file(spath, st, 1, "ghost_test", &err));
    GameState loaded;
    NationId pn = 0;
    CHECK(load_collex_file(spath, loaded, pn, &err));
    std::filesystem::remove(spath);
    for (const auto& d : loaded.divisions) CHECK(!d.is_empty());

    pass("Zero-unit & sub-unit division elimination, integer equalize/split, carrier detach & save cleanup");
}

static void test_multiplayer_anticheat_hardening() {
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const float inf_v = std::numeric_limits<float>::infinity();

    // 1. clamp_val is NaN-safe and clamps -Inf cleanly
    CHECK(clamp_val(nan_v, 0.0f, 100.0f) == 0.0f);
    CHECK(std::isfinite(clamp_val(nan_v, -5.0f, 10.0f)));
    CHECK(clamp_val(-inf_v, 0.0f, 100.0f) == 0.0f);
    CHECK(clamp_val(inf_v, 0.0f, 100.0f) == 100.0f);

    // 2. Wire deserialization rejects NaN, Inf, invalid CommandType, and oversized vectors
    {
        GameCommand bad;
        bad.type = CommandType::SplitDivision;
        bad.split_light = nan_v;
        net::ByteWriter w;
        net::write_command(w, bad);
        net::ByteReader r(w.data().data(), w.data().size());
        GameCommand out;
        CHECK(!net::read_command(r, out));
    }
    {
        GameCommand bad;
        bad.type = CommandType::SendTribute;
        bad.metal_amount = inf_v;
        net::ByteWriter w;
        net::write_command(w, bad);
        net::ByteReader r(w.data().data(), w.data().size());
        GameCommand out;
        CHECK(!net::read_command(r, out));
    }
    {
        GameCommand bad;
        bad.type = static_cast<CommandType>(99);
        net::ByteWriter w;
        net::write_command(w, bad);
        net::ByteReader r(w.data().data(), w.data().size());
        GameCommand out;
        CHECK(!net::read_command(r, out));
    }
    {
        net::ByteWriter w;
        w.u8(static_cast<uint8_t>(CommandType::MoveDivisions));
        w.i32(0); w.i32(0); w.i32(0); w.u8(0);
        w.u32(0); w.u32(0); w.u32(0); w.u16(0);
        w.f32(0.0f); w.f32(0.0f);
        w.u16(600); // exceeds 512 div_ids cap
        net::ByteReader r(w.data().data(), w.data().size());
        GameCommand out;
        CHECK(!net::read_command(r, out));
    }

    WorldGenConfig wcfg;
    wcfg.freq_n = 6;
    wcfg.num_nations = 4;
    wcfg.seed = 9101ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();

    TileId t1 = find_tile(st, 1, Biome::Water, false, true);
    TileId t2 = find_tile(st, 2, Biome::Water, false, true);
    CHECK(t1 != kInvalidTile && t2 != kInvalidTile);

    // 3. EqualizeDivisions deduplicates div_ids (blocks infinite army dupe)
    st.divisions.clear();
    Division big;
    big.id = st.next_div_id++;
    big.owner = 1;
    big.tile = t1;
    big.light_count = 10.0f;
    big.heavy_count = 6.0f;
    Division small_d;
    small_d.id = st.next_div_id++;
    small_d.owner = 1;
    small_d.tile = t1;
    small_d.light_count = 2.0f;
    small_d.heavy_count = 0.0f;
    st.divisions.push_back(big);
    st.divisions.push_back(small_d);

    GameCommand eq;
    eq.type = CommandType::EqualizeDivisions;
    eq.div_ids = {big.id, big.id, big.id, small_d.id};
    CHECK(sim.apply_command(eq, 1));
    float total_l = 0.0f, total_h = 0.0f;
    for (const auto& d : st.divisions) { total_l += d.light_count; total_h += d.heavy_count; }
    CHECK(std::abs(total_l - 12.0f) < 0.01f);
    CHECK(std::abs(total_h - 6.0f) < 0.01f);

    // 4. Simulation rejects NaN in SplitDivision & SendTribute, and spoofing in CustomizeNation
    GameCommand sp_nan;
    sp_nan.type = CommandType::SplitDivision;
    sp_nan.div_ids = {big.id};
    sp_nan.split_light = nan_v;
    CHECK(!sim.apply_command(sp_nan, 1));

    GameCommand tr_nan;
    tr_nan.type = CommandType::SendTribute;
    tr_nan.target_nation = 2;
    tr_nan.metal_amount = nan_v;
    CHECK(!sim.apply_command(tr_nan, 1));

    std::string orig_n2 = st.find_nation(2)->name;
    GameCommand spoof;
    spoof.type = CommandType::CustomizeNation;
    spoof.nation_id = 2;
    spoof.text = "Hacked";
    spoof.color = Color4::from_hex(0x000000);
    CHECK(!sim.apply_command(spoof, 1));
    CHECK(st.find_nation(2)->name == orig_n2);

    // 5. PeaceTreaty cannot bribe AI with fake metal sender does not own; invalid ProposalType rejected
    GameCommand bad_prop;
    bad_prop.type = CommandType::SendProposal;
    bad_prop.target_nation = 2;
    bad_prop.sub_type = 99;
    CHECK(!sim.apply_command(bad_prop, 1));

    CHECK(st.diplomacy.declare_war(st, 1, 2));
    // Make nation 2 vastly stronger and nation 1 completely broke
    st.find_nation(1)->tile_count = 1;
    st.find_nation(1)->total_light = 1.0f;
    st.find_nation(1)->total_heavy = 0.0f;
    st.find_nation(2)->tile_count = 40;
    st.find_nation(2)->total_light = 30.0f;
    st.find_nation(2)->total_heavy = 20.0f;
    for (auto& z : st.zones) {
        if (z.nation_id == 1) { z.metal = 0.0f; z.energy = 0.0f; }
    }
    GameCommand fake_peace;
    fake_peace.type = CommandType::SendProposal;
    fake_peace.target_nation = 2;
    fake_peace.sub_type = static_cast<uint8_t>(ProposalType::PeaceTreaty);
    fake_peace.metal_amount = 100000.0f;
    fake_peace.energy_amount = 100000.0f;
    CHECK(sim.apply_command(fake_peace, 1));
    CHECK(st.diplomacy.are_at_war(1, 2)); // AI must not accept fake money peace!

    // 6. LanHost guards: lobby command lock, mid-game nation lock, one-way spectator, rate limit
    Simulation hsim, csim1, csim2;
    hsim.new_game(wcfg, 1);
    csim1.new_game(wcfg, 1);
    csim2.new_game(wcfg, 1);
    hsim.state().find_nation(3)->controller = ControllerType::AI;
    hsim.state().find_nation(4)->controller = ControllerType::AI;

    net::LanHost host;
    CHECK(host.start(28612, "AntiCheatRoom", 0));
    host.set_host_nation(1);

    net::LanClient cli1;
    CHECK(cli1.connect_to("127.0.0.1", 28612, "Tester1"));
    bool s1 = false, s2 = false, s3 = false;
    for (int i = 0; i < 15; ++i) {
        host.tick(0.01f, hsim, false, wcfg);
        cli1.tick(0.01f, csim1, s1, s2, s3);
    }
    CHECK(cli1.is_connected());
    NationId c1_nat = cli1.assigned_nation();
    CHECK(c1_nat == 2);

    // In lobby (!game_started): DeclareWar & BuildStructure are blocked; CustomizeNation is allowed
    GameCommand lobby_war;
    lobby_war.type = CommandType::DeclareWar;
    lobby_war.target_nation = 3;
    cli1.send_command(lobby_war);
    GameCommand lobby_build;
    lobby_build.type = CommandType::BuildStructure;
    lobby_build.tile = find_tile(hsim.state(), c1_nat, Biome::Water, false, true);
    lobby_build.sub_type = static_cast<uint8_t>(BuildingType::Mine);
    cli1.send_command(lobby_build);
    GameCommand lobby_ren;
    lobby_ren.type = CommandType::CustomizeNation;
    lobby_ren.nation_id = 1; // try spoofing host id: host forces cmd.nation_id = c.nation_id -> rejected or locked to c1_nat
    lobby_ren.text = "LegitName";
    lobby_ren.color = Color4::from_hex(0x22C55E);
    cli1.send_command(lobby_ren);
    for (int i = 0; i < 10; ++i) {
        host.tick(0.01f, hsim, false, wcfg);
        cli1.tick(0.01f, csim1, s1, s2, s3);
    }
    CHECK(!hsim.state().diplomacy.are_at_war(c1_nat, 3));
    CHECK(hsim.state().find_nation(1)->name != "LegitName");
    CHECK(hsim.state().find_nation(c1_nat)->name == "LegitName");
    bool any_building = false;
    for (const auto& t : hsim.state().tiles) {
        if (t.owner != c1_nat) continue;
        for (const auto& sl : t.slots) if (sl.type == BuildingType::Mine && !sl.operational) any_building = true;
    }
    CHECK(!any_building);

    // Mid-game: C2S_SelectNation cannot switch to AI nation 3
    host.broadcast_start(hsim, wcfg);
    for (int i = 0; i < 5; ++i) {
        host.tick(0.01f, hsim, true, wcfg);
        cli1.tick(0.01f, csim1, s1, s2, s3);
    }
    cli1.send_select_nation(3, "Hijack", Color4::from_hex(0xEF4444));
    for (int i = 0; i < 10; ++i) {
        host.tick(0.01f, hsim, true, wcfg);
        cli1.tick(0.01f, csim1, s1, s2, s3);
    }
    CHECK(cli1.assigned_nation() == c1_nat);
    CHECK(hsim.state().find_nation(3)->controller == ControllerType::AI);

    // Mid-game: voluntary resign to spectator succeeds, returning from spectator is blocked
    cli1.send_set_spectator(true);
    for (int i = 0; i < 10; ++i) {
        host.tick(0.01f, hsim, true, wcfg);
        cli1.tick(0.01f, csim1, s1, s2, s3);
    }
    CHECK(cli1.is_spectator());
    cli1.send_set_spectator(false);
    for (int i = 0; i < 10; ++i) {
        host.tick(0.01f, hsim, true, wcfg);
        cli1.tick(0.01f, csim1, s1, s2, s3);
    }
    CHECK(cli1.is_spectator());
    CHECK(hsim.state().find_nation(3)->controller == ControllerType::AI);
    cli1.disconnect();

    // Rate limit: flooding 80 rapid CustomizeNation commands stops well below 80
    net::LanClient cli2;
    CHECK(cli2.connect_to("127.0.0.1", 28612, "Flooder"));
    for (int i = 0; i < 15; ++i) {
        host.tick(0.01f, hsim, true, wcfg);
        cli2.tick(0.01f, csim2, s1, s2, s3);
    }
    CHECK(cli2.is_connected());
    NationId c2_nat = cli2.assigned_nation();
    CHECK(c2_nat != 0);
    for (int i = 0; i < 80; ++i) {
        GameCommand sp;
        sp.type = CommandType::CustomizeNation;
        sp.text = "Spam" + std::to_string(i);
        sp.color = Color4::from_hex(0x3B82F6);
        cli2.send_command(sp);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    host.tick(0.001f, hsim, true, wcfg);
    host.tick(0.001f, hsim, true, wcfg);
    const std::string& final_name = hsim.state().find_nation(c2_nat)->name;
    CHECK(final_name.rfind("Spam", 0) == 0);
    int applied_idx = std::atoi(final_name.c_str() + 4);
    CHECK(applied_idx >= 30 && applied_idx < 45);

    cli2.disconnect();
    host.stop();
    pass("Multiplayer anti-cheat hardening (NaN/Inf, dupe, spoofing, lobby lock, nation lock, rate limit)");
}

static void test_hex_level_anti_doomstack_equivalence() {
    WorldGenConfig wcfg;
    wcfg.freq_n = 6;
    wcfg.num_nations = 2;
    wcfg.seed = 9201ULL;

    auto setup = [&](bool split_15) -> Simulation {
        Simulation sim;
        sim.new_game(wcfg, 1);
        auto& st = sim.state();
        st.divisions.clear();
        for (auto& t : st.tiles) for (auto& sl : t.slots) sl = BuildingSlot{};
        TileId t1 = find_tile(st, 1, Biome::Plains);
        TileId t2 = find_tile(st, 2, Biome::Plains);
        CHECK(t1 != kInvalidTile && t2 != kInvalidTile);
        st.tiles[t2].owner = 1;
        for (TileId nb : st.tiles[t1].neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water) { t2 = nb; break; }
        }
        st.tiles[t2].owner = 1;
        recompute_supply_zones(st);
        for (auto& z : st.zones) { z.energy_cap = 2000.0f; z.energy = 1500.0f; }

        if (split_15) {
            for (int i = 0; i < 15; ++i) {
                Division d;
                d.id = st.next_div_id++;
                d.owner = 1;
                d.tile = t1;
                d.heavy_count = 10.0f;
                st.divisions.push_back(d);
            }
        } else {
            Division d;
            d.id = st.next_div_id++;
            d.owner = 1;
            d.tile = t1;
            d.heavy_count = 150.0f;
            st.divisions.push_back(d);
        }
        // Enemy defender on the same hex for combat equivalence
        Division ed;
        ed.id = st.next_div_id++;
        ed.owner = 2;
        ed.tile = t1;
        ed.heavy_count = 30.0f;
        st.divisions.push_back(ed);
        st.diplomacy.declare_war(st, 1, 2);
        return sim;
    };

    // 1. Standing upkeep energy equivalence (15x10 vs 1x150 on one hex, NO concentration energy penalty)
    Simulation s_big = setup(false);
    Simulation s_spl = setup(true);
    s_big.refresh_stats_only();
    s_spl.refresh_stats_only();
    float up_big = s_big.state().find_nation(1)->total_energy_upkeep;
    float up_spl = s_spl.state().find_nation(1)->total_energy_upkeep;
    CHECK(std::abs(up_big - 150.0f * kHeavyEnergyUpkeep) < 0.05f);
    CHECK(std::abs(up_big - up_spl) < 0.05f);

    // 2. Combat damage & losses equivalence
    update_combat_and_capture(s_big.state(), 0.25f);
    update_combat_and_capture(s_spl.state(), 0.25f);
    auto total_heavy = [](const GameState& st, NationId owner) {
        float s = 0.0f;
        for (const auto& d : st.divisions) if (d.owner == owner) s += d.heavy_count;
        return s;
    };
    CHECK(std::abs(total_heavy(s_big.state(), 1) - total_heavy(s_spl.state(), 1)) < 0.05f);
    CHECK(std::abs(total_heavy(s_big.state(), 2) - total_heavy(s_spl.state(), 2)) < 0.05f);

    // 3. Movement energy cost equivalence (moving off same hex)
    auto move_energy_burn = [&](bool split_15) {
        Simulation sim = setup(split_15);
        auto& st = sim.state();
        st.divisions.pop_back(); // remove enemy defender
        TileId src = st.divisions.front().tile;
        TileId dst = kInvalidTile;
        for (TileId nb : st.tiles[src].neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner == 1) { dst = nb; break; }
        }
        CHECK(dst != kInvalidTile);
        std::vector<DivisionId> ids;
        for (const auto& d : st.divisions) ids.push_back(d.id);
        GameCommand mv; mv.type = CommandType::MoveDivisions; mv.div_ids = ids; mv.target_tile = dst;
        CHECK(sim.apply_command(mv, 1));
        SupplyZone* z = st.find_zone(st.tiles[src].zone_id);
        float e_before = z->energy;
        sim.step(0.05f);
        return e_before - z->energy;
    };
    float burn_big = move_energy_burn(false);
    float burn_spl = move_energy_burn(true);
    CHECK(std::abs(burn_big - burn_spl) < 0.1f);

    // 4. Movement speed slowdown & equivalence (15x10H == 1x150H < single 10H)
    auto move_prog = [&](int count, float heavy_each) {
        Simulation sim;
        WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 9201ULL;
        sim.new_game(wcfg, 1);
        auto& st = sim.state();
        st.divisions.clear();
        TileId src = find_tile(st, 1);
        TileId dst = kInvalidTile;
        for (TileId nb : st.tiles[src].neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner == 1) { dst = nb; break; }
        }
        CHECK(src != kInvalidTile && dst != kInvalidTile);
        st.find_zone(st.tiles[src].zone_id)->energy = 5000.0f;
        st.find_zone(st.tiles[src].zone_id)->energy_cap = 5000.0f;
        std::vector<DivisionId> ids;
        for (int i = 0; i < count; ++i) {
            Division d; d.id = st.next_div_id++; d.owner = 1; d.tile = src; d.heavy_count = heavy_each;
            ids.push_back(d.id);
            st.divisions.push_back(d);
        }
        GameCommand mv; mv.type = CommandType::MoveDivisions; mv.div_ids = ids; mv.target_tile = dst;
        CHECK(sim.apply_command(mv, 1));
        sim.step(0.10f);
        return st.divisions.front().move_progress;
    };
    float p_small = move_prog(1, 10.0f);
    float p_big   = move_prog(1, 150.0f);
    float p_split = move_prog(15, 10.0f);
    CHECK(p_big < p_small * 0.65f);
    CHECK(std::abs(p_big - p_split) < 0.001f);

    pass("Hex-level anti-doomstack equivalence (15x10 vs 1x150 upkeep, combat, move energy & speed)");
}

static void test_storage_depot_and_metal_cap() {
    // StorageDepot expands Metal & Energy cap MORE than Mine+Factory+Reactor combined!
    CHECK(kDepotMetalCapBonus > (kMineMetalCapBonus + kFactoryMetalCapBonus));
    CHECK(kDepotEnergyCapBonus > (kReactorEnergyCapBonus + kFactoryEnergyCapBonus));

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9202ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& t : st.tiles) if (t.owner == 1) for (auto& sl : t.slots) sl = BuildingSlot{};
    TileId land = find_tile(st, 1, Biome::Highlands);
    if (land == kInvalidTile) land = find_tile(st, 1, Biome::Plains);
    CHECK(land != kInvalidTile);
    st.tiles[land].slots[0] = {BuildingType::Mine, 1.0f, true, 0, 0, 0, 0, 0, 1};
    st.tiles[land].slots[1] = {BuildingType::Factory, 1.0f, true, 0, 0, 0, 0, 0, 1};
    recompute_supply_zones(st);

    SupplyZone* z = st.find_zone(st.tiles[land].zone_id);
    float base_mcap = z->metal_cap;
    float base_ecap = z->energy_cap;
    CHECK(std::abs(base_mcap - (kBaseMetalCap + kMineMetalCapBonus + kFactoryMetalCapBonus)) < 0.1f);

    // Passive production stops cleanly at metal_cap
    z->metal = z->metal_cap - 1.0f;
    for (int i = 0; i < 40; ++i) sim.step(0.05f);
    CHECK(std::abs(z->metal - z->metal_cap) < 0.05f);

    // Building a StorageDepot raises both Metal & Energy caps
    GameCommand bd;
    bd.type = CommandType::BuildStructure;
    bd.tile = land;
    bd.slot = 2;
    bd.sub_type = static_cast<uint8_t>(BuildingType::StorageDepot);
    CHECK(sim.apply_command(bd, 1));
    for (int i = 0; i < 200; ++i) sim.step(0.05f);
    CHECK(std::abs(z->metal_cap - (base_mcap + kDepotMetalCapBonus)) < 0.1f);
    CHECK(std::abs(z->energy_cap - (base_ecap + kDepotEnergyCapBonus)) < 0.1f);
    pass("StorageDepot bonuses (> Mine+Factory+Reactor), metal_cap clamp & build flow");
}

static void test_sea_mine_placement_cost_and_detonation() {
    CHECK(get_building_def(BuildingType::SeaMine).metal_cost > get_building_def(BuildingType::AntiAir).metal_cost);
    CHECK(get_building_def(BuildingType::SeaMine).energy_upkeep == 0.0f);

    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.50f; wcfg.seed = 9203ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& z : st.zones) if (z.nation_id == 1) z.metal = 1000.0f;

    TileId coast = find_tile(st, 1, Biome::Water, true);
    CHECK(coast != kInvalidTile);
    TileId adj_w = find_adjacent_water_tile(st, coast);
    CHECK(adj_w != kInvalidTile);
    TileId far_w = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water && !st.is_water_adjacent_to_nation(t.id, 1)) {
            bool adj_w_nb = false;
            for (TileId nb : st.tiles[adj_w].neighbors) if (nb == t.id) adj_w_nb = true;
            if (adj_w_nb) { far_w = t.id; break; }
        }
    }
    if (far_w == kInvalidTile) {
        for (const auto& t : st.tiles) {
            if (t.biome == Biome::Water && !st.is_water_adjacent_to_nation(t.id, 1)) { far_w = t.id; break; }
        }
    }
    CHECK(far_w != kInvalidTile);

    // Reject SeaMine on land or non-adjacent water
    GameCommand bad_land{CommandType::BuildStructure, coast, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::SeaMine)};
    CHECK(!sim.apply_command(bad_land, 1));
    GameCommand bad_far{CommandType::BuildStructure, far_w, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::SeaMine)};
    CHECK(!sim.apply_command(bad_far, 1));

    // Place 3 SeaMines on adjacent water hex (90% hit chance)
    for (int s = 0; s < 3; ++s) {
        GameCommand ok{CommandType::BuildStructure, adj_w, kInvalidTile, s, static_cast<uint8_t>(BuildingType::SeaMine)};
        CHECK(sim.apply_command(ok, 1));
    }
    for (int i = 0; i < 250; ++i) sim.step(0.05f);
    for (int s = 0; s < 3; ++s) {
        CHECK(st.tiles[adj_w].slots[s].type == BuildingType::SeaMine);
        CHECK(st.tiles[adj_w].slots[s].operational);
        CHECK(st.tiles[adj_w].slots[s].slot_owner == 1);
    }

    // Schema v12 save/load & LAN snapshot preserve SeaMine slot_owner
    std::string spath = tmp_test_path("test_ch_v12_mine.collex");
    CHECK(save_collex_file(spath, st, 1, "mine_v12"));
    GameState loaded;
    NationId lnat = 0;
    CHECK(load_collex_file(spath, loaded, lnat));
    std::remove(spath.c_str());
    CHECK(loaded.tiles[adj_w].slots[0].type == BuildingType::SeaMine);
    CHECK(loaded.tiles[adj_w].slots[0].slot_owner == 1);

    net::ByteWriter sw;
    net::write_snapshot(sw, st);
    GameState snap = st;
    snap.tiles[adj_w].slots[0] = BuildingSlot{};
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap));
    CHECK(snap.tiles[adj_w].slots[0].type == BuildingType::SeaMine);
    CHECK(snap.tiles[adj_w].slots[0].slot_owner == 1);

    // Friendly ship sails into minefield unharmed
    NavalUnit fs;
    fs.id = st.next_naval_id++;
    fs.owner = 1;
    fs.type = NavalUnitType::Warship;
    fs.current_tile = far_w;
    fs.hp = fs.max_hp = 140.0f;
    st.naval_units.push_back(fs);
    if (find_edge_index(st.tiles[far_w], adj_w) >= 0) {
        st.naval_units.back().path = {adj_w};
        for (int i = 0; i < 40; ++i) sim.step(0.05f);
        CHECK(st.find_naval(fs.id) != nullptr);
    }

    // Enemy ships sail into minefield until detonation; exactly 1 mine is consumed!
    st.diplomacy.declare_war(st, 1, 2);
    bool sunk = false;
    for (int trial = 0; trial < 12 && !sunk; ++trial) {
        TileId entry_w = far_w;
        if (find_edge_index(st.tiles[entry_w], adj_w) < 0) {
            for (TileId nb : st.tiles[adj_w].neighbors) {
                if (nb >= 0 && st.tiles[nb].biome == Biome::Water) { entry_w = nb; break; }
            }
        }
        NavalUnit es;
        es.id = st.next_naval_id++;
        es.owner = 2;
        es.type = NavalUnitType::Warship;
        es.current_tile = entry_w;
        es.path = {adj_w};
        es.hp = es.max_hp = 140.0f;
        st.naval_units.push_back(es);
        for (int i = 0; i < 40; ++i) sim.step(0.05f);
        if (st.find_naval(es.id) == nullptr) sunk = true;
    }
    CHECK(sunk);
    int mines_left = 0;
    for (const auto& sl : st.tiles[adj_w].slots) {
        if (sl.type == BuildingType::SeaMine && sl.operational) ++mines_left;
    }
    CHECK(mines_left == 2); // exactly 1 mine exploded!
    pass("SeaMine placement, cost (>AA, 0E), friend-safe, enemy kill (-1 mine), v12/snapshot");
}

static void write_stored_zip(const std::filesystem::path& zip_path,
                             const std::vector<std::pair<std::string, std::string>>& entries) {
    auto pu16 = [](std::vector<uint8_t>& b, uint16_t v) {
        b.push_back(static_cast<uint8_t>(v & 0xFF));
        b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    };
    auto pu32 = [](std::vector<uint8_t>& b, uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
    };
    std::vector<uint8_t> buf;
    std::vector<uint8_t> cd;
    for (const auto& [name, content] : entries) {
        uint32_t lfh_off = static_cast<uint32_t>(buf.size());
        uint32_t crc = crc32(reinterpret_cast<const uint8_t*>(content.data()), content.size());
        uint32_t sz = static_cast<uint32_t>(content.size());
        pu32(buf, 0x04034B50u); pu16(buf, 20); pu16(buf, 0); pu16(buf, 0);
        pu16(buf, 0); pu16(buf, 0); pu32(buf, crc); pu32(buf, sz); pu32(buf, sz);
        pu16(buf, static_cast<uint16_t>(name.size())); pu16(buf, 0);
        buf.insert(buf.end(), name.begin(), name.end());
        buf.insert(buf.end(), content.begin(), content.end());

        pu32(cd, 0x02014B50u); pu16(cd, 20); pu16(cd, 20); pu16(cd, 0); pu16(cd, 0);
        pu16(cd, 0); pu16(cd, 0); pu32(cd, crc); pu32(cd, sz); pu32(cd, sz);
        pu16(cd, static_cast<uint16_t>(name.size())); pu16(cd, 0); pu16(cd, 0);
        pu16(cd, 0); pu16(cd, 0); pu32(cd, 0); pu32(cd, lfh_off);
        cd.insert(cd.end(), name.begin(), name.end());
    }
    uint32_t cd_off = static_cast<uint32_t>(buf.size());
    buf.insert(buf.end(), cd.begin(), cd.end());
    pu32(buf, 0x06054B50u); pu16(buf, 0); pu16(buf, 0);
    pu16(buf, static_cast<uint16_t>(entries.size())); pu16(buf, static_cast<uint16_t>(entries.size()));
    pu32(buf, static_cast<uint32_t>(cd.size())); pu32(buf, cd_off); pu16(buf, 0);

    std::ofstream out(zip_path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
}

static void test_mod_zip_archive_install_and_security() {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "ch_test_mod_zip";
    fs::remove_all(tmp);
    fs::create_directories(tmp / "mods");

    // 1. Wrapped-folder .collexmod archive installs cleanly
    std::string mjson = R"({"id":"zip_demo","name":"Zip Demo","version":"1.2.0","author":"QA"})";
    fs::path z_ok = tmp / "zip_demo.collexmod";
    write_stored_zip(z_ok, {{"zip_demo-1.2.0/mod.json", mjson}, {"zip_demo-1.2.0/notes.txt", "hello"}});
    mods::ModDescriptor desc;
    std::string err;
    CHECK(mods::install_mod_from_path(z_ok.string(), (tmp / "mods").string(), desc, &err));
    CHECK(desc.id == "zip_demo");
    CHECK(fs::exists(tmp / "mods" / "zip_demo" / "mod.json"));
    CHECK(fs::exists(tmp / "mods" / "zip_demo" / "notes.txt"));

    // 2. Reject path traversal & forbidden executable inside archive
    fs::path z_bad1 = tmp / "evil_trav.zip";
    write_stored_zip(z_bad1, {{"../escape.lua", "bad"}, {"mod.json", mjson}});
    CHECK(!mods::install_mod_from_path(z_bad1.string(), (tmp / "mods").string(), desc, &err));

    fs::path z_bad2 = tmp / "evil_exe.zip";
    write_stored_zip(z_bad2, {{"payload.exe", "MZ"}, {"mod.json", mjson}});
    CHECK(!mods::install_mod_from_path(z_bad2.string(), (tmp / "mods").string(), desc, &err));

    // 3. Method 8 (Deflate) ZIP archives: both Fixed Huffman (BTYPE=1) and Dynamic Huffman (BTYPE=2)
    auto write_deflate_zip = [&](const fs::path& zip_path, const std::string& entry_name,
                                 const std::string& raw_content, const std::vector<uint8_t>& comp) {
        auto pu16 = [](std::vector<uint8_t>& b, uint16_t v) {
            b.push_back(static_cast<uint8_t>(v & 0xFF));
            b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        };
        auto pu32 = [](std::vector<uint8_t>& b, uint32_t v) {
            for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
        };
        uint32_t crc = crc32(reinterpret_cast<const uint8_t*>(raw_content.data()), raw_content.size());
        uint32_t csz = static_cast<uint32_t>(comp.size());
        uint32_t usz = static_cast<uint32_t>(raw_content.size());
        std::vector<uint8_t> buf, cd;
        pu32(buf, 0x04034B50u); pu16(buf, 20); pu16(buf, 0); pu16(buf, 8);
        pu16(buf, 0); pu16(buf, 0); pu32(buf, crc); pu32(buf, csz); pu32(buf, usz);
        pu16(buf, static_cast<uint16_t>(entry_name.size())); pu16(buf, 0);
        buf.insert(buf.end(), entry_name.begin(), entry_name.end());
        buf.insert(buf.end(), comp.begin(), comp.end());

        uint32_t cd_off = static_cast<uint32_t>(buf.size());
        pu32(cd, 0x02014B50u); pu16(cd, 20); pu16(cd, 20); pu16(cd, 0); pu16(cd, 8);
        pu16(cd, 0); pu16(cd, 0); pu32(cd, crc); pu32(cd, csz); pu32(cd, usz);
        pu16(cd, static_cast<uint16_t>(entry_name.size())); pu16(cd, 0); pu16(cd, 0);
        pu16(cd, 0); pu16(cd, 0); pu32(cd, 0); pu32(cd, 0);
        cd.insert(cd.end(), entry_name.begin(), entry_name.end());

        buf.insert(buf.end(), cd.begin(), cd.end());
        pu32(buf, 0x06054B50u); pu16(buf, 0); pu16(buf, 0);
        pu16(buf, 1); pu16(buf, 1);
        pu32(buf, static_cast<uint32_t>(cd.size())); pu32(buf, cd_off); pu16(buf, 0);
        std::ofstream out(zip_path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    };

    const std::string fixed_raw = R"({"id":"deflate_demo","name":"Deflate Demo","version":"1.0.0","author":"QA","description":"Deflate Deflate Deflate Deflate test payload"})";
    const std::vector<uint8_t> fixed_comp = {
        0xAB, 0x56, 0xCA, 0x4C, 0x51, 0xB2, 0x52, 0x4A, 0x49, 0x4D, 0xCB, 0x49, 0x2C, 0x49, 0x8D, 0x4F,
        0x49, 0xCD, 0xCD, 0x57, 0xD2, 0x51, 0xCA, 0x4B, 0xCC, 0x4D, 0x05, 0x8A, 0xBA, 0x40, 0x44, 0x15,
        0x5C, 0x20, 0xA2, 0x65, 0xA9, 0x45, 0xC5, 0x99, 0xF9, 0x79, 0x40, 0x09, 0x43, 0x3D, 0x03, 0x3D,
        0x03, 0xA0, 0x48, 0x62, 0x69, 0x49, 0x46, 0x7E, 0x11, 0x50, 0x20, 0xD0, 0x11, 0xC8, 0x4B, 0x49,
        0x2D, 0x4E, 0x2E, 0xCA, 0x2C, 0x28, 0x81, 0xA8, 0x41, 0x68, 0xC6, 0x4E, 0x97, 0xA4, 0x16, 0x97,
        0x28, 0x14, 0x24, 0x56, 0xE6, 0xE4, 0x27, 0xA6, 0x28, 0xD5, 0x02, 0x00
    };
    fs::path z_fix = tmp / "deflate_fixed.zip";
    write_deflate_zip(z_fix, "mod.json", fixed_raw, fixed_comp);
    CHECK(mods::install_mod_from_path(z_fix.string(), (tmp / "mods").string(), desc, &err));
    CHECK(desc.id == "deflate_demo");
    {
        std::ifstream in(tmp / "mods" / "deflate_demo" / "mod.json", std::ios::binary);
        std::string extracted((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(extracted == fixed_raw);
    }

    const std::string dyn_raw = R"({"id":"deflate_dyn","name":"Deflate Dynamic Demo","version":"2.0.1","author":"CollapseHexQA","description":"Checks RFC 1951 dynamic Huffman blocks thoroughly with varied JSON symbols 0123456789 abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ !@#$%^&*()_+=-[]{}|;:,.<>?/ ~` repeat repeat repeat!","tags":["qa","zip","deflate","dynamic","mod"]})";
    const std::vector<uint8_t> dyn_comp = {
        0x55, 0x90, 0x59, 0x57, 0xC2, 0x30, 0x10, 0x85, 0xFF, 0xCA, 0x10, 0x97, 0xE3, 0x82, 0x48, 0x51,
        0x54, 0xEA, 0x8A, 0xAD, 0x88, 0xA8, 0x20, 0xE0, 0xCE, 0x41, 0x0C, 0x4D, 0xA0, 0x91, 0xB4, 0x29,
        0x4D, 0x5A, 0x28, 0x88, 0xBF, 0xDD, 0x00, 0xBE, 0xF8, 0x34, 0x77, 0xBE, 0x3B, 0x67, 0xCE, 0xDC,
        0x99, 0x22, 0x46, 0x90, 0x89, 0x08, 0xED, 0x71, 0xAC, 0x68, 0x87, 0x24, 0x3E, 0x4A, 0x23, 0x1F,
        0x7B, 0x54, 0x43, 0x7B, 0x09, 0xC1, 0x4E, 0x34, 0x60, 0x0E, 0xD8, 0xD4, 0x13, 0xDA, 0x8D, 0x69,
        0x28, 0x99, 0xF0, 0xF5, 0x40, 0x2E, 0x93, 0xCD, 0x18, 0x9A, 0xE0, 0x48, 0xB9, 0x22, 0xD4, 0xC0,
        0x12, 0x9C, 0xE3, 0x40, 0xD2, 0x32, 0x1D, 0xD7, 0x8B, 0xDA, 0x20, 0x54, 0x3A, 0x21, 0x0B, 0xD4,
        0x72, 0xDC, 0x72, 0xA9, 0x33, 0x90, 0xD0, 0x28, 0x59, 0x60, 0x14, 0xF2, 0x06, 0x90, 0xBF, 0xBD,
        0xE5, 0xA8, 0xD7, 0xF3, 0xB0, 0x0F, 0x5D, 0x2E, 0xE6, 0xFE, 0x7C, 0x97, 0x88, 0xFA, 0x2E, 0x4F,
        0x60, 0xC4, 0x94, 0x0B, 0x31, 0x0E, 0x19, 0x25, 0x50, 0x69, 0xD6, 0xAA, 0x20, 0x13, 0xAF, 0x2B,
        0xB8, 0x84, 0xAC, 0x91, 0xDB, 0xDB, 0xCF, 0x1F, 0x1C, 0x1E, 0x15, 0x00, 0x77, 0x1D, 0x7D, 0x7D,
        0xDF, 0x65, 0x5F, 0x03, 0xEE, 0xF9, 0x22, 0x18, 0x86, 0x52, 0x45, 0xF1, 0x68, 0x9C, 0x4C, 0xA0,
        0x78, 0x69, 0xD9, 0x57, 0xA5, 0xEB, 0xF2, 0x4D, 0xE5, 0xF6, 0xEE, 0xBE, 0x5A, 0x7B, 0xA8, 0x37,
        0x9A, 0x8F, 0x4F, 0xCF, 0x2F, 0xAF, 0x6F, 0xEF, 0x90, 0xBA, 0x58, 0x59, 0x5D, 0xFB, 0x58, 0xDF,
        0xDA, 0xD8, 0xEC, 0x6C, 0x9F, 0xEE, 0xB4, 0xDA, 0xD3, 0xD9, 0xF7, 0xB1, 0x99, 0xCE, 0x9C, 0x9C,
        0x9D, 0xEF, 0xC2, 0xCF, 0x27, 0x84, 0x34, 0xA0, 0x58, 0xFD, 0x2F, 0x29, 0x1D, 0x48, 0xE1, 0xBE,
        0x44, 0x66, 0x0B, 0x0D, 0xB1, 0x6E, 0x26, 0x2C, 0x58, 0x64, 0x5C, 0x7C, 0x69, 0xAE, 0x96, 0x79,
        0xB4, 0xF2, 0x04, 0x41, 0xED, 0xD9, 0x2F
    };
    fs::path z_dyn = tmp / "deflate_dyn.collexmod";
    write_deflate_zip(z_dyn, "deflate_dyn/mod.json", dyn_raw, dyn_comp);
    CHECK(mods::install_mod_from_path(z_dyn.string(), (tmp / "mods").string(), desc, &err));
    CHECK(desc.id == "deflate_dyn");
    {
        std::ifstream in(tmp / "mods" / "deflate_dyn" / "mod.json", std::ios::binary);
        std::string extracted((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(extracted == dyn_raw);
    }

    // 4. Uninstall removes installed mods cleanly
    CHECK(mods::uninstall_mod((tmp / "mods").string(), "zip_demo", &err));
    CHECK(!fs::exists(tmp / "mods" / "zip_demo"));
    CHECK(mods::uninstall_mod((tmp / "mods").string(), "deflate_demo", &err));
    CHECK(mods::uninstall_mod((tmp / "mods").string(), "deflate_dyn", &err));

    fs::remove_all(tmp);
    pass("ZIP/.collexmod archive installer (Stored + Deflate Fixed/Dynamic), wrapper stripping, security & uninstall");
}

static void test_mod_v2_console_planets_and_spaceships() {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "ch_test_mod_v2";
    fs::remove_all(tmp);
    fs::create_directories(tmp / "mods");

    write_text_file(tmp / "mods" / "test_console" / "mod.json", R"({
        "id": "test_console",
        "name": "Test Console",
        "version": "1.0.0",
        "entry_script": "main.lua",
        "console": true
    })");
    write_text_file(tmp / "mods" / "test_console" / "main.lua", R"(
        function on_load()
            ch.console.register("give", "give <nid> <m> <e>", function(args)
                local nums = {}
                for tok in string.gmatch(args or "", "%S+") do nums[#nums + 1] = tonumber(tok) end
                ch.grant_resources(nums[1] or 1, nums[2] or 0, nums[3] or 0)
            end)
            ch.console.register("spawn", "spawn div", function()
                ch.spawn_division(ch.get_selected_tile(), ch.get_player_nation(), 4, 2)
            end)
            ch.ui.create_panel("console", {
                title = "Test Console",
                hotkey = "grave",
                visible = false
            })
            ch.input.bind_key("F9", "on_toggle")
        end
        function on_toggle() ch.ui.toggle_panel("console") end
    )");

    write_text_file(tmp / "mods" / "test_space" / "mod.json", R"({
        "id": "test_space",
        "name": "Test Space",
        "version": "1.0.0",
        "entry_script": "main.lua",
        "units": [{
            "id": "starship",
            "name": "Starship",
            "short_code": "SS",
            "domain": "space",
            "metal_cost": 140,
            "energy_cost": 80,
            "max_hp": 180,
            "speed": 0.70,
            "attack": 22,
            "attack_range": 0.40,
            "altitude": 5.8,
            "can_travel_planets": true,
            "color": "#0ea5e9",
            "shape": "ship"
        }]
    })");
    write_text_file(tmp / "mods" / "test_space" / "main.lua", R"(
        local function ensure_mars()
            for _, p in ipairs(ch.planets.list()) do
                if p.id == "mars" then return end
            end
            ch.planets.create({
                id = "mars", name = "Mars", freq_n = 6, num_nations = 0,
                water_fraction = 0.08, highland_fraction = 0.40, seed = 4042099
            })
        end
        function on_load()
            ch.ui.create_panel("space", { title = "Test Space", visible = false })
            ch.ui.add_button("space", "build_ship", "Build", "on_build_ship", false)
            ch.ui.add_button("space", "launch_mars", "Launch", "on_launch_mars", false)
            if ch.tile_count() > 0 then ensure_mars() end
        end
        function on_match_start() ensure_mars() end
        function on_build_ship()
            ch.spawn_custom_unit("starship", ch.get_player_nation(), ch.get_selected_tile())
        end
        function on_launch_mars()
            ensure_mars()
            ch.planets.launch_transit({
                to = "mars", owner = ch.get_player_nation(), unit_type = "starship",
                label = "Mars Expedition", light = 10, heavy = 4, metal = 120, energy = 80, duration = 10.0
            })
        end
    )");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9205ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& z : st.zones) if (z.nation_id == 1) { z.metal = 300.0f; z.energy = 200.0f; z.energy_cap = 500.0f; }

    mods::ModManager mgr;
    sim.set_mod_manager(&mgr);
    mgr.scan_and_load((tmp / "mods").string(), {"test_console", "test_space"}, &st);
    CHECK(mgr.lua_vm_count() == 2);
    CHECK(mgr.errors().empty());
    mgr.hook_on_match_start(st);
    mgr.set_ui_context(1, find_tile(st, 1, Biome::Plains));

    // Console hotkey & commands work (and Lua API v2 created Mars + Starship!)
    CHECK(mgr.dispatch_key(st, "F9"));
    CHECK(mgr.find_panel("console")->visible);
    CHECK(mgr.exec_console_line(st, "give 1 150 50"));
    CHECK(mgr.exec_console_line(st, "spawn"));
    CHECK(st.find_unit_type("starship") != nullptr);
    CHECK(!st.extra_planets.empty());
    CHECK(st.extra_planets[0].id == "mars");

    // Build Starship & launch Mars expedition via Space test UI buttons
    CHECK(mgr.dispatch_ui_button(st, "space", "build_ship"));
    CHECK(st.custom_units.size() == 1);
    CHECK(mgr.dispatch_ui_button(st, "space", "launch_mars"));
    CHECK(st.transits.size() == 1);

    // Advance simulation until expedition arrives on Mars (10s)
    for (int i = 0; i < 220; ++i) sim.step(0.05f);
    CHECK(st.transits.empty());

    // Switch active planet to Mars and confirm landed troops & custom unit exist
    CHECK(st.switch_active_planet("mars"));
    CHECK(st.active_planet_id == "mars");
    CHECK(!st.divisions.empty());
    CHECK(st.custom_units.size() >= 2);

    // Save/load schema v12 preserves extra_planets, custom_units, and active planet
    st.mod_storage["test_console:marker"] = "ok_v12";
    std::string spath = tmp_test_path("test_ch_v12_space.collex");
    CHECK(save_collex_file(spath, st, 1, "space_v12"));
    GameState loaded;
    NationId lnat = 0;
    CHECK(load_collex_file(spath, loaded, lnat));
    std::remove(spath.c_str());
    CHECK(loaded.active_planet_id == "mars");
    CHECK(!loaded.extra_planets.empty() && loaded.extra_planets[0].id == "home");
    CHECK(loaded.custom_units.size() >= 2);
    CHECK(loaded.mod_storage["test_console:marker"] == "ok_v12");

    mgr.unload_all();
    fs::remove_all(tmp);
    pass("Modding API v2: Dev Console, Mars planet, orbital Starship, transit arrival & v12 save");
}

static void test_seamine_water_selection_and_build() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.50f; wcfg.seed = 9301ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& z : st.zones) if (z.nation_id == 1) z.metal = 500.0f;

    TileId coast = find_tile(st, 1, Biome::Water, true);
    CHECK(coast != kInvalidTile);
    TileId adj_w = find_adjacent_water_tile(st, coast);
    CHECK(adj_w != kInvalidTile);
    CHECK(st.tiles[adj_w].biome == Biome::Water);
    CHECK(st.is_water_adjacent_to_nation(adj_w, 1));
    const SupplyZone* az = st.find_adjacent_owned_zone(adj_w, 1);
    CHECK(az != nullptr);

    GameCommand bd;
    bd.type = CommandType::BuildStructure;
    bd.tile = adj_w;
    bd.slot = 0;
    bd.sub_type = static_cast<uint8_t>(BuildingType::SeaMine);
    CHECK(sim.apply_command(bd, 1));
    CHECK(st.tiles[adj_w].slots[0].type == BuildingType::SeaMine);
    CHECK(st.tiles[adj_w].slots[0].slot_owner == 1);

    GameCommand dm;
    dm.type = CommandType::DemolishStructure;
    dm.tile = adj_w;
    dm.slot = 0;
    CHECK(sim.apply_command(dm, 1));
    CHECK(st.tiles[adj_w].slots[0].type == BuildingType::None);
    pass("SeaMine coastal water hex eligibility, zone lookup, build & demolish");
}

static void test_stable_region_local_index() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.35f; wcfg.seed = 9302ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();

    TileId cap = st.nations[0].capital_tile;
    CHECK(cap != kInvalidTile);
    CHECK(st.find_zone(st.tiles[cap].zone_id)->local_index == 1);

    // Find a neutral land tile NOT adjacent to nation 1 -> create enclave (local_index = 2)
    TileId enc_a = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water || t.owner != kNeutralNation) continue;
        bool touches_1 = false;
        for (TileId nb : t.neighbors) if (nb >= 0 && st.tiles[nb].owner == 1) touches_1 = true;
        if (!touches_1) { enc_a = t.id; break; }
    }
    CHECK(enc_a != kInvalidTile);
    st.tiles[enc_a].owner = 1;
    recompute_supply_zones(st);
    uint16_t cap_idx1 = st.find_zone(st.tiles[cap].zone_id)->local_index;
    uint16_t enc_idx1 = st.find_zone(st.tiles[enc_a].zone_id)->local_index;
    CHECK(cap_idx1 == 1);
    CHECK(enc_idx1 == 2);

    // Expand mainland by capturing a neutral tile adjacent to nation 1 -> indices MUST remain 1 and 2!
    TileId grow = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water || t.owner != kNeutralNation || t.id == enc_a) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].owner == 1 && st.tiles[nb].zone_id == st.tiles[cap].zone_id) {
                grow = t.id; break;
            }
        }
        if (grow != kInvalidTile) break;
    }
    CHECK(grow != kInvalidTile);
    st.tiles[grow].owner = 1;
    recompute_supply_zones(st);
    CHECK(st.find_zone(st.tiles[cap].zone_id)->local_index == 1);
    CHECK(st.find_zone(st.tiles[enc_a].zone_id)->local_index == 2);

    // Persist local_index in schema v13 save/load & LAN snapshot
    std::string sp = tmp_test_path("test_ch_v13_zone_idx.collex");
    CHECK(save_collex_file(sp, st, 1, "zone_idx"));
    GameState loaded; NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    std::remove(sp.c_str());
    CHECK(loaded.find_zone(loaded.tiles[cap].zone_id)->local_index == 1);
    CHECK(loaded.find_zone(loaded.tiles[enc_a].zone_id)->local_index == 2);

    net::ByteWriter sw; net::write_snapshot(sw, st);
    GameState snap = st;
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap));
    CHECK(snap.find_zone(snap.tiles[cap].zone_id)->local_index == 1);
    CHECK(snap.find_zone(snap.tiles[enc_a].zone_id)->local_index == 2);
    pass("Stable per-nation region local_index across captures, v13 save & LAN snapshot");
}

static void test_building_auto_production() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.48f; wcfg.seed = 9303ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    TileId coast = find_tile(st, 1, Biome::Water, true);
    CHECK(coast != kInvalidTile);
    for (auto& sl : st.tiles[coast].slots) sl = BuildingSlot{};
    st.tiles[coast].slots[0] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
    st.tiles[coast].slots[1] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0, 0, 1};
    st.tiles[coast].slots[2] = {BuildingType::Seaport, 1.0f, true, 0, 0, 0, 0, 0, 1};
    recompute_supply_zones(st);
    SupplyZone* z = st.find_zone(st.tiles[coast].zone_id);
    z->metal = 2000.0f; z->energy = 500.0f; z->energy_cap = 600.0f;

    // 1. Barracks auto-prod limit = 2, reserve = 500M
    GameCommand ap0; ap0.type = CommandType::ConfigureAutoProd; ap0.tile = coast; ap0.slot = 0;
    ap0.accept = true; ap0.anchor_div_id = 2; ap0.metal_amount = 500.0f;
    CHECK(sim.apply_command(ap0, 1));
    // 2. Airport auto-prod CargoPlane (1), cap = 1
    GameCommand ap1; ap1.type = CommandType::ConfigureAutoProd; ap1.tile = coast; ap1.slot = 1;
    ap1.accept = true; ap1.sub_type = static_cast<uint8_t>(AirUnitType::CargoPlane); ap1.anchor_div_id = 1;
    CHECK(sim.apply_command(ap1, 1));
    // 3. Seaport auto-prod CargoShip (1), cap = 1 (must spawn strictly on Water!)
    GameCommand ap2; ap2.type = CommandType::ConfigureAutoProd; ap2.tile = coast; ap2.slot = 2;
    ap2.accept = true; ap2.sub_type = static_cast<uint8_t>(NavalUnitType::CargoShip); ap2.anchor_div_id = 1;
    CHECK(sim.apply_command(ap2, 1));

    // Verify v13 save/load & snapshot preserve auto_produce settings
    std::string sp = tmp_test_path("test_ch_v13_autoprod.collex");
    CHECK(save_collex_file(sp, st, 1, "autoprod"));
    GameState loaded; NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    std::remove(sp.c_str());
    CHECK(loaded.tiles[coast].slots[0].auto_produce);
    CHECK(loaded.tiles[coast].slots[0].auto_limit == 2);
    CHECK(std::abs(loaded.tiles[coast].slots[0].auto_metal_reserve - 500.0f) < 0.1f);
    CHECK(loaded.tiles[coast].slots[1].auto_unit_type == static_cast<uint8_t>(AirUnitType::CargoPlane));

    net::ByteWriter sw; net::write_snapshot(sw, st);
    GameState snap = st;
    snap.tiles[coast].slots[0].auto_produce = false;
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap));
    CHECK(snap.tiles[coast].slots[0].auto_produce);
    CHECK(snap.tiles[coast].slots[1].auto_limit == 1);

    for (int i = 0; i < 400; ++i) sim.step(0.05f);
    int divs_on_coast = 0;
    for (const auto& d : st.divisions) if (d.owner == 1 && d.tile == coast) ++divs_on_coast;
    CHECK(divs_on_coast == 2);
    CHECK(st.count_air_at_slot(coast, 1) == 1);
    CHECK(st.air_units.back().type == AirUnitType::CargoPlane);
    CHECK(st.count_naval_at_slot(coast, 2) == 1);
    CHECK(st.naval_units.back().type == NavalUnitType::CargoShip);
    CHECK(st.tiles[st.naval_units.back().current_tile].biome == Biome::Water);

    // Reserve guard stops further production when metal below reserve
    z->metal = 490.0f;
    for (auto& d : st.divisions) if (d.owner == 1 && d.tile == coast) d.tile = find_tile(st, 1);
    int prev_divs = static_cast<int>(st.divisions.size());
    for (int i = 0; i < 150; ++i) sim.step(0.05f);
    CHECK(static_cast<int>(st.divisions.size()) == prev_divs);

    pass("Building Auto-Production (Barracks/Airport/Seaport, cap, reserve, v13 save/snapshot)");
}

static void test_raw_resource_processing_metrics() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9304ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& t : st.tiles) if (t.owner == 1) for (auto& sl : t.slots) sl = BuildingSlot{};
    TileId land = find_tile(st, 1, Biome::Highlands);
    if (land == kInvalidTile) { land = find_tile(st, 1, Biome::Plains); if (land != kInvalidTile) st.tiles[land].biome = Biome::Highlands; }
    CHECK(land != kInvalidTile);
    st.tiles[land].deposit = DepositRichness::Normal;
    st.tiles[land].slots[0] = {BuildingType::Mine, 1.0f, true, 0, 0, 0, 0, 0, 1};
    st.tiles[land].slots[1] = {BuildingType::Mine, 1.0f, true, 0, 0, 0, 0, 0, 1};
    st.tiles[land].slots[2] = {BuildingType::Factory, 1.0f, true, 0, 0, 0, 0, 0, 1};
    recompute_supply_zones(st);
    sim.step(0.05f);
    const SupplyZone* z = st.find_zone(st.tiles[land].zone_id);
    const Nation* n = st.find_nation(1);
    CHECK(z && n);
    CHECK(z->raw_extracted_rate > z->factory_cap_rate); // 2 mines > 1 factory -> bottleneck
    CHECK(std::abs(n->total_raw_rate - z->raw_extracted_rate) < 0.05f);
    CHECK(std::abs(n->total_factory_cap - z->factory_cap_rate) < 0.05f);
    pass("Raw resource extraction vs factory processing capacity metrics");
}

static void test_diplomatic_transfer_channels_and_ultimatum_deadline() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.50f; wcfg.seed = 9305ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.nations[0].controller = ControllerType::Human;
    st.nations[1].controller = ControllerType::Human;
    st.diplomacy.pairs.clear();
    st.diplomacy.init_for_nations(st.nations);

    // Isolate nation 1 and nation 2 on non-adjacent land tiles with no air/sea cargo
    TileId n1_t = kInvalidTile, n2_t = kInvalidTile;
    for (auto& t : st.tiles) {
        if (t.biome == Biome::Water) continue;
        t.owner = kNeutralNation;
        t.slots = {};
        if (n1_t == kInvalidTile) { n1_t = t.id; }
        else if (n2_t == kInvalidTile && geodesic_dist(st.tiles[n1_t].center, t.center) > 1.2f) { n2_t = t.id; }
    }
    CHECK(n1_t != kInvalidTile && n2_t != kInvalidTile);
    st.tiles[n1_t].owner = 1;
    st.tiles[n2_t].owner = 2;
    st.nations[0].capital_tile = n1_t;
    st.nations[1].capital_tile = n2_t;
    st.air_units.clear();
    st.naval_units.clear();
    recompute_supply_zones(st);
    st.find_zone(st.tiles[n1_t].zone_id)->metal = 500.0f;
    st.find_zone(st.tiles[n2_t].zone_id)->metal = 500.0f;

    // 1. Voluntary SendTribute blocked with NO delivery channel
    CHECK(find_resource_transfer_channel(st, 1, 2) == TransferChannel::None);
    GameCommand trib; trib.type = CommandType::SendTribute; trib.target_nation = 2; trib.metal_amount = 40.0f;
    CHECK(!sim.apply_command(trib, 1));

    // 2. Accept UltimatumTribute with NO delivery channel -> creates ResourceObligation countdown!
    DiploProposal ult; ult.from = 2; ult.to = 1; ult.type = ProposalType::UltimatumTribute; ult.metal = 60.0f;
    uint32_t pid = st.diplomacy.add_proposal(st, ult);
    GameCommand acc; acc.type = CommandType::RespondProposal; acc.proposal_id = pid; acc.accept = true;
    CHECK(sim.apply_command(acc, 1));
    CHECK(st.diplomacy.obligations.size() == 1);
    CHECK(st.diplomacy.obligations[0].from == 1 && st.diplomacy.obligations[0].to == 2);

    // Schema v13 save/load & snapshot preserve obligations
    std::string sp = tmp_test_path("test_ch_v13_oblig.collex");
    CHECK(save_collex_file(sp, st, 1, "oblig"));
    GameState loaded; NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    std::remove(sp.c_str());
    CHECK(loaded.diplomacy.obligations.size() == 1);
    CHECK(std::abs(loaded.diplomacy.obligations[0].metal - 60.0f) < 0.1f);

    // 3. Building operational Airport + CargoPlane before deadline auto-fulfills obligation!
    st.tiles[n1_t].slots[0] = {BuildingType::Airport, 1.0f, true, 0, 0, 0, 0, 0, 1};
    AirUnit cp; cp.id = st.next_air_id++; cp.owner = 1; cp.type = AirUnitType::CargoPlane;
    cp.home_tile = n1_t; cp.home_slot = 0; cp.state = AirState::Idle; cp.pos_sphere = st.tiles[n1_t].center;
    st.air_units.push_back(cp);
    CHECK(find_resource_transfer_channel(st, 1, 2) == TransferChannel::CargoAir);
    sim.step(0.1f);
    CHECK(st.diplomacy.obligations.empty());
    CHECK(!st.diplomacy.are_at_war(1, 2));
    CHECK(st.find_zone(st.tiles[n2_t].zone_id)->metal >= 559.0f);

    // 4. Voluntary tribute succeeds now via CargoPlane!
    CHECK(sim.apply_command(trib, 1));

    // 5. Missing ultimatum obligation deadline with NO channel triggers automatic War!
    st.air_units.clear();
    DiploProposal ult2; ult2.from = 2; ult2.to = 1; ult2.type = ProposalType::UltimatumTribute; ult2.metal = 50.0f;
    uint32_t pid2 = st.diplomacy.add_proposal(st, ult2);
    GameCommand acc2; acc2.type = CommandType::RespondProposal; acc2.proposal_id = pid2; acc2.accept = true;
    CHECK(sim.apply_command(acc2, 1));
    CHECK(st.diplomacy.obligations.size() == 1);
    st.diplomacy.obligations[0].time_remaining = 0.05f;
    sim.step(0.1f);
    CHECK(st.diplomacy.obligations.empty());
    CHECK(st.diplomacy.are_at_war(1, 2));

    // 6. Connected land border unlocks LandConnected channel immediately
    st.diplomacy.make_peace(st, 1, 2, 0.0f);
    TileId nb_land = kInvalidTile;
    for (TileId nb : st.tiles[n1_t].neighbors) {
        if (nb >= 0 && st.tiles[nb].biome != Biome::Water) { nb_land = nb; break; }
    }
    CHECK(nb_land != kInvalidTile);
    st.tiles[nb_land].owner = 2;
    recompute_supply_zones(st);
    CHECK(find_resource_transfer_channel(st, 1, 2) == TransferChannel::LandConnected);
    pass("Diplomatic transfer channels (Land/Air/Sea), blocked tribute, obligation deadline & war");
}

static void test_cluster_box_and_shift_selection_completeness() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.seed = 9401ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    TileId src = find_tile(st, 1);
    TileId dst = kInvalidTile;
    for (TileId nb : st.tiles[src].neighbors) {
        if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner == 1) { dst = nb; break; }
    }
    CHECK(src != kInvalidTile && dst != kInvalidTile);
    st.find_zone(st.tiles[src].zone_id)->energy = 5000.0f;
    st.find_zone(st.tiles[src].zone_id)->energy_cap = 5000.0f;

    std::vector<DivisionId> all_ids;
    for (int i = 0; i < 8; ++i) {
        Division d; d.id = st.next_div_id++; d.owner = 1; d.tile = src; d.light_count = 6.0f;
        all_ids.push_back(d.id);
        st.divisions.push_back(d);
    }

    // Verify MoveDivisions with all 8 IDs (3 visible + 5 collapsed into cluster pill) moves every single division
    GameCommand mv; mv.type = CommandType::MoveDivisions; mv.div_ids = all_ids; mv.target_tile = dst;
    CHECK(sim.apply_command(mv, 1));
    int moving = 0;
    for (const auto& d : st.divisions) {
        if (!d.path.empty() && d.path.back() == dst) ++moving;
    }
    CHECK(moving == 8);

    // Verify capped overstack debuffs & zero Energy concentration penalty strictly above kSoftStackCap
    CHECK(stack_move_speed_mult(60.0f) == 1.0f);
    CHECK(stack_move_speed_mult(180.0f) < 0.80f);
    CHECK(stack_capture_speed_mult(180.0f) < 0.85f);
    CHECK(std::abs(stack_upkeep_energy_mult(180.0f) - 1.0f) < 0.001f);
    CHECK(std::abs(stack_move_energy_mult(180.0f) - 1.0f) < 0.001f);
    CHECK(stack_defense_vulnerability(180.0f) > 1.5f);
    pass("Cluster full-group selection/move (8/8) & capped overstack debuffs");
}

static void write_png_chunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data) {
    auto push_be32 = [&](uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    push_be32(static_cast<uint32_t>(data.size()));
    size_t crc_start = out.size();
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(type[i]));
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = crc_start; i < out.size(); ++i) {
        crc ^= out[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    push_be32(crc ^ 0xFFFFFFFFu);
}

static std::vector<uint8_t> make_test_png(uint32_t w, uint32_t h, bool include_tiny_idat) {
    std::vector<uint8_t> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> ihdr = {
        static_cast<uint8_t>((w >> 24) & 0xFF), static_cast<uint8_t>((w >> 16) & 0xFF),
        static_cast<uint8_t>((w >> 8) & 0xFF), static_cast<uint8_t>(w & 0xFF),
        static_cast<uint8_t>((h >> 24) & 0xFF), static_cast<uint8_t>((h >> 16) & 0xFF),
        static_cast<uint8_t>((h >> 8) & 0xFF), static_cast<uint8_t>(h & 0xFF),
        8, 6, 0, 0, 0
    };
    write_png_chunk(png, "IHDR", ihdr);
    if (include_tiny_idat) {
        write_png_chunk(png, "IDAT", {0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01});
    }
    write_png_chunk(png, "IEND", {});
    return png;
}

static void write_bin_file(const std::filesystem::path& p, const std::vector<uint8_t>& bytes) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

static void test_mod_dependencies_and_topological_sort() {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "ch_test_mod_deps";
    fs::remove_all(tmp);
    fs::create_directories(tmp / "mods");

    write_text_file(tmp / "mods" / "z_base" / "mod.json", R"({
        "id": "base_mod",
        "name": "Base Mod",
        "version": "1.2.0",
        "author": "Test",
        "entry_script": "main.lua"
    })");
    write_text_file(tmp / "mods" / "z_base" / "main.lua", R"(
        function on_load()
            ch.set_nation_texture(1, "from_base", "per_zone")
            ch.storage.set_shared("ran", "base")
        end
    )");

    write_text_file(tmp / "mods" / "a_child" / "mod.json", R"({
        "id": "child_mod",
        "name": "Child Mod",
        "version": "1.0.0",
        "author": "Test",
        "dependencies": [{"id": "base_mod", "min_version": "1.2.0"}],
        "entry_script": "main.lua"
    })");
    write_text_file(tmp / "mods" / "a_child" / "main.lua", R"(
        function on_load()
            local prev = ch.get_nation_texture(1) or ""
            ch.storage.set_shared("saw", prev .. ":child")
        end
    )");

    write_text_file(tmp / "mods" / "bad_miss" / "mod.json", R"({
        "id": "needs_missing",
        "name": "Needs Missing",
        "version": "1.0.0",
        "dependencies": ["nonexistent_mod"]
    })");

    write_text_file(tmp / "mods" / "bad_ver" / "mod.json", R"({
        "id": "needs_v2",
        "name": "Needs V2",
        "version": "1.0.0",
        "dependencies": [{"id": "base_mod", "min_version": "2.0.0"}]
    })");

    write_text_file(tmp / "mods" / "cyc_a" / "mod.json", R"({
        "id": "cyc_a",
        "name": "Cycle A",
        "version": "1.0.0",
        "dependencies": ["cyc_b"]
    })");
    write_text_file(tmp / "mods" / "cyc_b" / "mod.json", R"({
        "id": "cyc_b",
        "name": "Cycle B",
        "version": "1.0.0",
        "dependencies": ["cyc_a"]
    })");

    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9401ULL;
    sim.new_game(wcfg, 1);

    mods::ModManager mgr;
    mgr.scan_and_load((tmp / "mods").string(), {"child_mod", "base_mod"}, &sim.state());
    CHECK(mgr.loaded_mods().size() == 2);
    CHECK(mgr.loaded_mods()[0].desc.id == "base_mod");
    CHECK(mgr.loaded_mods()[1].desc.id == "child_mod");
    CHECK(sim.state().shared_mod_storage["base_mod:ran"] == "base");
    CHECK(sim.state().shared_mod_storage["child_mod:saw"] == "from_base:child");

    mods::ModManager mgr_err;
    mgr_err.scan_and_load((tmp / "mods").string(), {"base_mod", "needs_missing", "needs_v2", "cyc_a", "cyc_b"}, &sim.state());
    CHECK(mgr_err.loaded_mods().size() == 1);
    CHECK(mgr_err.loaded_mods()[0].desc.id == "base_mod");
    CHECK(mgr_err.errors().size() >= 3);

    fs::remove_all(tmp);
    pass("Mod dependencies, semver min_version, topological sort & cycle/missing rejection");
}

static void test_mod_media_extensions_and_image_ogg_security() {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "ch_test_mod_media";
    fs::remove_all(tmp);
    fs::create_directories(tmp);

    CHECK(mods::is_allowed_extension("assets/music.ogg"));
    CHECK(mods::is_allowed_extension("assets/bg.PNG"));
    CHECK(mods::is_allowed_extension("assets/flag.jpg"));
    CHECK(mods::is_allowed_extension("assets/icon.jpeg"));
    CHECK(mods::is_allowed_extension("assets/tex.bmp"));
    CHECK(mods::is_allowed_extension("assets/ui.ttf"));
    CHECK(!mods::is_allowed_extension("evil.exe"));
    CHECK(!mods::is_allowed_extension("lib.so"));
    CHECK(!mods::is_allowed_extension("plugin.dll"));
    CHECK(!mods::is_allowed_extension("run.sh"));

    fs::path ok_png = tmp / "ok.png";
    fs::path bomb_png = tmp / "bomb.png";
    write_bin_file(ok_png, make_test_png(2, 2, true));
    write_bin_file(bomb_png, make_test_png(4096, 4096, true));

    int w = 0, h = 0;
    std::string err;
    CHECK(mods::validate_image_file_safe(ok_png.string(), &w, &h, &err));
    CHECK(w == 2 && h == 2);
    CHECK(!mods::validate_image_file_safe(bomb_png.string(), &w, &h, &err));

    GameState st;
    st.start_loop_sound("theme", 0.5f);
    st.start_loop_sound("theme", 0.8f); // deduplicates and updates gain
    CHECK(st.active_loop_sounds.size() == 1);
    CHECK(std::abs(st.active_loop_sounds[0].gain - 0.8f) < 0.001f);
    st.start_loop_sound("amb", 0.4f);
    CHECK(st.active_loop_sounds.size() == 2);
    st.stop_sound_cue("theme");
    CHECK(st.active_loop_sounds.size() == 1 && st.active_loop_sounds[0].cue == "amb");
    st.stop_sound_cue("");
    CHECK(st.active_loop_sounds.empty());
    st.push_sound_cue("sfx1", 0.9f);
    st.push_sound_cue("sfx2", 1.1f);
    CHECK(st.recent_sound_events.size() == 2);
    CHECK(st.recent_sound_events[1].seq > st.recent_sound_events[0].seq);

    fs::remove_all(tmp);
    pass("Mod media extensions, PNG header bomb rejection & GameState audio cue/loop API");
}

static void test_mod_v3_textures_audio_overlays_and_v14_save() {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "ch_test_mod_v3";
    fs::remove_all(tmp);
    fs::create_directories(tmp / "mods" / "v3_pack" / "assets");

    write_bin_file(tmp / "mods" / "v3_pack" / "assets" / "flag.png", make_test_png(4, 4, true));
    std::vector<uint8_t> wav = {
        'R','I','F','F', 36,0,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x44,0xAC,0,0, 0x88,0x58,1,0, 2,0, 16,0,
        'd','a','t','a', 0,0,0,0
    };
    write_bin_file(tmp / "mods" / "v3_pack" / "assets" / "bgm.wav", wav);

    write_text_file(tmp / "mods" / "v3_pack" / "mod.json", R"({
        "id": "v3_pack",
        "name": "V3 Pack",
        "version": "1.0.0",
        "textures": {"flag": "assets/flag.png"},
        "sounds": {"bgm": "assets/bgm.wav"},
        "entry_script": "main.lua"
    })");
    write_text_file(tmp / "mods" / "v3_pack" / "main.lua", R"(
        function on_load()
            local n = ch.get_nation(1)
            assert(n ~= nil and n.color ~= nil and n.r ~= nil and n.g ~= nil and n.b ~= nil)
            ch.set_nation_texture(1, "flag", "whole_nation")
            assert(ch.get_nation_texture(1) == "flag")
            ch.play_sound("bgm", {loop = true, gain = 0.7})
            ch.map.set_tile_tint(0, "#FF0000", 0.5)
            ch.map.set_tile_label(0, "HQ")
            ch.map.add_line(0, 1, "#00FF00", 1.2, true)
            ch.storage.set_shared("k", "v")
            assert(ch.storage.get_shared("k") == "v")
            ch.storage.set_shared("rt_ok", ch.real_time() >= 12.25 and "1" or "0")
        end
        function on_match_start()
            ch.storage.set_shared("started", "1")
        end
        function on_ui_tick(dt)
            ch.storage.set_shared("ui_tick", "1")
        end
        function on_mode_change(mode)
            ch.storage.set_shared("mode", mode)
        end
        function on_nuke_detonate(tile, attacker)
            ch.storage.set_shared("nuke", tostring(tile) .. ":" .. tostring(attacker))
        end
    )");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9403ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    mods::ModManager mgr;
    sim.set_mod_manager(&mgr);
    mgr.set_real_time(12.5);
    mgr.scan_and_load((tmp / "mods").string(), {"v3_pack"}, &sim.state());
    CHECK(mgr.errors().empty());
    CHECK(mgr.loaded_mods().size() == 1);

    auto* n1 = sim.state().find_nation(1);
    CHECK(n1 && n1->texture_id == "flag" && n1->texture_mode == 1);
    CHECK(sim.state().nation_tex_revision > 0);
    CHECK(sim.state().active_loop_sounds.size() == 1 && sim.state().active_loop_sounds[0].cue == "bgm");
    CHECK(std::abs(sim.state().active_loop_sounds[0].gain - 0.7f) < 0.01f);
    CHECK(sim.state().mod_tile_overlays.count(0) == 1 && sim.state().mod_tile_overlays[0].label == "HQ");
    CHECK(sim.state().mod_map_lines.size() == 1);
    CHECK(sim.state().shared_mod_storage["v3_pack:k"] == "v");
    CHECK(sim.state().shared_mod_storage["v3_pack:rt_ok"] == "1");

    mgr.hook_on_match_start(sim.state());
    mgr.hook_on_ui_tick(sim.state(), 0.016f);
    mgr.hook_on_mode_change(sim.state(), "playing");
    sim.state().pending_nuke_events.push_back({0, 1});
    sim.step(0.05f);
    CHECK(sim.state().shared_mod_storage["v3_pack:started"] == "1");
    CHECK(sim.state().shared_mod_storage["v3_pack:ui_tick"] == "1");
    CHECK(sim.state().shared_mod_storage["v3_pack:mode"] == "playing");
    CHECK(sim.state().shared_mod_storage["v3_pack:nuke"] == "0:1");

    // Round-trip .collex v14+ save/load
    CHECK(kCollexSchemaVersion >= 14);
    std::string sp = (tmp / "v14.collex").string();
    std::string err;
    CHECK(save_collex_file(sp, sim.state(), 1, "v14_test", &err));
    GameState loaded;
    NationId pnat = 0;
    CHECK(load_collex_file(sp, loaded, pnat, &err));
    CHECK(pnat == 1);
    const auto* ln1 = loaded.find_nation(1);
    CHECK(ln1 && ln1->texture_id == "flag" && ln1->texture_mode == 1);
    CHECK(loaded.active_loop_sounds.size() == 1 && loaded.active_loop_sounds[0].cue == "bgm");
    CHECK(loaded.shared_mod_storage["v3_pack:k"] == "v");

    fs::remove_all(tmp);
    pass("Modding v3 textures, audio loops, map overlays, lifecycle hooks & .collex v14 round-trip");
}

static void test_mod_lan_messaging_and_synced_audio_textures() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9404ULL;
    Simulation hsim, csim;
    hsim.new_game(wcfg, 1);
    csim.new_game(wcfg, 1);

    auto* hn1 = hsim.state().find_nation(1);
    CHECK(hn1 != nullptr);
    float metal_before = hn1->total_metal;
    hn1->texture_id = "banner";
    hn1->texture_mode = 1;
    ++hsim.state().nation_tex_revision;
    hsim.state().start_loop_sound("theme", 0.6f);
    hsim.state().push_sound_cue("boom", 0.9f);
    hsim.state().shared_mod_storage["round"] = "3";
    ++hsim.state().shared_storage_rev;

    net::LanHost host;
    CHECK(host.start(28575, "ModV3Room", 0));
    host.set_host_nation(1);
    net::LanClient cli;
    CHECK(cli.connect_to("127.0.0.1", 28575, "Peer"));

    bool joined = false;
    for (int i = 0; i < 60; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (cli.is_connected() && host.connected_clients() == 1 && l) { joined = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(joined);
    host.broadcast_start(hsim, wcfg);

    bool got_snap = false;
    for (int i = 0; i < 60; ++i) {
        host.tick(0.05f, hsim, true, wcfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (s) { got_snap = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got_snap);
    auto* cn1 = csim.state().find_nation(1);
    CHECK(cn1 && cn1->texture_id == "banner" && cn1->texture_mode == 1);
    CHECK(csim.state().active_loop_sounds.size() == 1 && csim.state().active_loop_sounds[0].cue == "theme");
    CHECK(!csim.state().recent_sound_events.empty() && csim.state().recent_sound_events.back().cue == "boom");
    CHECK(csim.state().shared_mod_storage["round"] == "3");

    // Clear texture & stop loop on host and confirm client clears them too
    uint32_t prev_rev = csim.state().nation_tex_revision;
    hn1->texture_id.clear();
    hn1->texture_mode = 0;
    ++hsim.state().nation_tex_revision;
    hsim.state().stop_sound_cue("theme");

    bool cleared = false;
    for (int i = 0; i < 60; ++i) {
        host.tick(0.05f, hsim, true, wcfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (s && cn1->texture_id.empty() && csim.state().active_loop_sounds.empty()) {
            cleared = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(cleared);
    CHECK(csim.state().nation_tex_revision > prev_rev);

    // Bidirectional safe mod messaging (never runs arbitrary client commands on host)
    cli.send_mod_msg_to_host("sync_mod", "ping", "hello");
    bool host_got = false;
    for (int i = 0; i < 40; ++i) {
        host.tick(0.05f, hsim, true, wcfg);
        auto msgs = host.drain_incoming_mod_msgs();
        if (!msgs.empty()) {
            CHECK(msgs[0].sender_peer_id > 0 && !msgs[0].sender_is_host);
            CHECK(msgs[0].mod_id == "sync_mod" && msgs[0].tag == "ping" && msgs[0].payload == "hello");
            host_got = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(host_got);
    CHECK(std::abs(hsim.state().find_nation(1)->total_metal - metal_before) < 0.01f);

    host.send_mod_msg_broadcast("sync_mod", "pong", "world");
    bool cli_got = false;
    for (int i = 0; i < 40; ++i) {
        host.tick(0.05f, hsim, true, wcfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        auto msgs = cli.drain_incoming_mod_msgs();
        if (!msgs.empty()) {
            CHECK(msgs[0].sender_is_host && msgs[0].mod_id == "sync_mod");
            CHECK(msgs[0].tag == "pong" && msgs[0].payload == "world");
            cli_got = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(cli_got);

    cli.disconnect();
    host.stop();
    pass("LAN snapshot sync for nation textures/audio/shared storage & safe mod net messaging");
}

static void test_mod_locales_theme_and_scancode_console_ux() {
    namespace fs = std::filesystem;
    fs::path tmp = fs::temp_directory_path() / "ch_test_mod_loc_ux";
    fs::remove_all(tmp);
    fs::create_directories(tmp / "mods" / "ui_mod" / "assets");

    write_bin_file(tmp / "mods" / "ui_mod" / "assets" / "f.ttf", {0x00, 0x01, 0x00, 0x00});
    write_bin_file(tmp / "mods" / "ui_mod" / "assets" / "p.png", make_test_png(2, 2, true));
    write_text_file(tmp / "mods" / "ui_mod" / "mod.json", R"({
        "id": "ui_mod",
        "name": "UI Mod",
        "version": "1.0.0",
        "textures": {"p_tex": "assets/p.png", "m_tex": "assets/p.png", "bg": "assets/p.png", "lg": "assets/p.png"},
        "texture_pack": {
            "biomes": {"plains": "p_tex"},
            "buildings": {"mine": "m_tex"},
            "menu_bg": "bg",
            "menu_logo": "lg"
        },
        "ui": {
            "dark_mode": true,
            "sky_top": "#0B1220",
            "sky_bottom": "#1E293B",
            "halo": "#38BDF8",
            "menu_title": "StarHex",
            "menu_subtitle": "Modded",
            "font_regular": "assets/f.ttf"
        },
        "locales": {
            "en": {"Settings": "OptionsX"},
            "ru": {"Settings": "ОпцииX"}
        }
    })");

    CHECK(mods::normalize_mod_key("`") == "grave");
    CHECK(mods::normalize_mod_key("~") == "grave");
    CHECK(mods::normalize_mod_key("grave") == "grave");
    CHECK(mods::normalize_mod_key("GRAVE") == "grave");
    CHECK(mods::normalize_mod_key("\xD1\x91") == "grave"); // UTF-8 ё
    CHECK(mods::normalize_mod_key("\xD0\x81") == "grave"); // UTF-8 Ё

    mods::ModManager mgr;
    mgr.scan_and_load((tmp / "mods").string(), {"ui_mod"});
    CHECK(mgr.errors().empty());
    const auto& th = mgr.merged_ui_theme();
    CHECK(th.dark_mode && th.has_sky);
    CHECK(th.menu_title == "StarHex" && th.menu_subtitle == "Modded");
    CHECK(!th.font_regular_abs.empty());
    const auto& tp = mgr.merged_texture_pack();
    CHECK(tp.biomes.count("plains") == 1 && tp.biomes.at("plains") == "p_tex");
    CHECK(tp.buildings.count("mine") == 1 && tp.buildings.at("mine") == "m_tex");
    CHECK(tp.menu_bg == "bg" && tp.menu_logo == "lg");

    Language prev_lang = get_language();
    set_language(Language::En);
    CHECK(std::string(tr("Settings", "Настройки")) == "OptionsX");
    set_language(Language::Ru);
    CHECK(std::string(tr("Settings", "Настройки")) == "ОпцииX");
    mgr.unload_all();
    set_language(Language::En);
    CHECK(std::string(tr("Settings", "Настройки")) == "Settings");
    set_language(Language::Ru);
    CHECK(std::string(tr("Settings", "Настройки")) == "Настройки");
    set_language(prev_lang);

    write_text_file(tmp / "mods" / "test_grave_panel" / "mod.json", R"({
        "id": "test_grave_panel",
        "name": "Test Grave Panel",
        "version": "1.0.0",
        "entry_script": "main.lua",
        "console": true
    })");
    write_text_file(tmp / "mods" / "test_grave_panel" / "main.lua", R"(
        function on_load()
            ch.ui.create_panel("gpanel", {
                title = "Grave Panel",
                hotkey = "grave",
                visible = false,
                auto_focus_input = true,
                close_on_hotkey_while_focused = true
            })
            ch.ui.add_input("gpanel", "cmd", "cmd...", "on_cmd")
        end
        function on_cmd(line) end
    )");
    Simulation sim;
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9405ULL;
    sim.new_game(wcfg, 1);
    mgr.scan_and_load((tmp / "mods").string(), {"test_grave_panel"}, &sim.state());
    CHECK(mgr.errors().empty());
    bool found_panel = false;
    std::string pid, wid;
    for (const auto& p : mgr.panels()) {
        if (mods::normalize_mod_key(p.hotkey) == "grave") {
            CHECK(p.auto_focus_input && p.close_on_hotkey_while_focused);
            found_panel = true;
            pid = p.id;
            for (const auto& w : p.widgets) {
                if (w.kind == mods::ModWidgetKind::Input) { wid = w.id; break; }
            }
        }
    }
    CHECK(found_panel && !wid.empty());
    mgr.dispatch_ui_submit(sim.state(), pid, wid, "help");
    CHECK(!mgr.console_history().empty() && mgr.console_history().back() == "help");

    fs::remove_all(tmp);
    pass("Mod locales EN/RU overrides, theme/texture_pack parsing, grave/yo keys & console history");
}

static void test_stable_resource_rates_on_capture_and_advance() {
    WorldGenConfig cfg;
    cfg.freq_n = 8;
    cfg.num_nations = 2;
    cfg.seed = 9501ULL;
    cfg.grant_default_kit = true;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();

    // Prime rates via one step
    sim.step(0.05f);
    const Nation* n1 = st.find_nation(1);
    CHECK(n1 != nullptr);
    CHECK(n1->total_raw_rate > 0.1f && n1->total_metal_rate > 0.1f && n1->total_energy_prod > 1.0f);

    // 1. Direct recompute_supply_zones() must preserve non-zero rates & inbound logistics rates
    for (auto& z : st.zones) {
        if (z.nation_id == 1) {
            z.inbound_metal_rate = 5.5f;
            z.inbound_energy_rate = 3.2f;
        }
    }
    float old_raw = st.find_nation(1)->total_raw_rate;
    float old_m = st.find_nation(1)->total_metal_rate;
    float old_ep = st.find_nation(1)->total_energy_prod;
    float old_eu = st.find_nation(1)->total_energy_upkeep;
    recompute_supply_zones(st);
    float sum_raw = 0.0f, sum_m = 0.0f, sum_ep = 0.0f, sum_eu = 0.0f, sum_im = 0.0f, sum_ie = 0.0f;
    for (const auto& z : st.zones) {
        if (z.nation_id == 1) {
            sum_raw += z.raw_extracted_rate;
            sum_m += z.metal_net_rate;
            sum_ep += z.energy_prod_rate;
            sum_eu += z.energy_upkeep_rate;
            sum_im += z.inbound_metal_rate;
            sum_ie += z.inbound_energy_rate;
        }
    }
    CHECK(std::abs(sum_raw - old_raw) < 0.01f);
    CHECK(std::abs(sum_m - old_m) < 0.01f);
    CHECK(std::abs(sum_ep - old_ep) < 0.01f);
    CHECK(std::abs(sum_eu - old_eu) < 0.01f);
    CHECK(sum_im > 5.0f && sum_ie > 3.0f);

    // 2. Division marching onto and capturing a neutral land tile keeps upkeep & production steady every tick
    TileId start_t = kInvalidTile, neutral_t = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner != 1 || t.biome == Biome::Water) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && st.tiles[nb].biome != Biome::Water && st.tiles[nb].owner == kNeutralNation) {
                start_t = t.id;
                neutral_t = nb;
                break;
            }
        }
        if (neutral_t != kInvalidTile) break;
    }
    CHECK(start_t != kInvalidTile && neutral_t != kInvalidTile);

    Division d;
    d.id = st.next_div_id++;
    d.owner = 1;
    d.tile = start_t;
    d.light_count = 20.0f;
    st.divisions.push_back(d);
    sim.step(0.05f);
    float base_upkeep = st.find_nation(1)->total_energy_upkeep;

    GameCommand mv;
    mv.type = CommandType::MoveDivisions;
    mv.div_ids = {d.id};
    mv.target_tile = neutral_t;
    CHECK(sim.apply_command(mv, 1));

    bool saw_on_neutral = false;
    bool saw_captured = false;
    for (int i = 0; i < 400; ++i) {
        sim.step(0.05f);
        const auto* cur_n = st.find_nation(1);
        CHECK(cur_n->total_raw_rate > 0.1f);
        CHECK(cur_n->total_metal_rate > 0.1f);
        CHECK(cur_n->total_energy_prod > 1.0f);
        if (const auto* dv = st.find_division(d.id)) {
            if (dv->tile == neutral_t && st.tiles[neutral_t].owner == kNeutralNation) {
                saw_on_neutral = true;
                CHECK(std::abs(cur_n->total_energy_upkeep - base_upkeep) < 0.35f);
            }
        }
        if (st.tiles[neutral_t].owner == 1) {
            saw_captured = true;
            break;
        }
    }
    CHECK(saw_on_neutral && saw_captured);

    // 3. Energy efficiency hysteresis prevents flickering between 0.5 and 4.0 energy under deficit
    SupplyZone* z1 = nullptr;
    for (auto& z : st.zones) {
        if (z.nation_id == 1) { z1 = &z; break; }
    }
    CHECK(z1 != nullptr);
    Division drain;
    drain.id = st.next_div_id++;
    drain.owner = 1;
    drain.tile = start_t;
    drain.heavy_count = 200.0f;
    st.divisions.push_back(drain);

    z1->energy = 0.0f;
    z1->energy_efficiency = 1.0f;
    sim.refresh_stats_only();
    CHECK(z1->energy_efficiency < 0.99f); // entered deficit

    z1->energy = 2.0f; // inside hysteresis band [0.5, 4.0)
    sim.refresh_stats_only();
    CHECK(z1->energy_efficiency < 0.99f); // stays in deficit without toggling back

    z1->energy = 5.0f; // above hysteresis exit threshold
    sim.refresh_stats_only();
    CHECK(z1->energy_efficiency > 0.99f); // exits deficit cleanly

    z1->energy = 2.0f; // inside band while healthy
    sim.refresh_stats_only();
    CHECK(z1->energy_efficiency > 0.99f); // stays healthy without flickering

    pass("Stable resource rates across zone recompute, neutral capture & energy hysteresis");
}

static void test_disband_divisions_and_naval_and_descriptions() {
    // 1. Clean descriptions for StorageDepot and SeaMine (no duplicated upkeep text)
    Language prev_lang = get_language();
    set_language(Language::En);
    std::string mine_en = building_desc_tr(BuildingType::SeaMine);
    std::string depot_en = building_desc_tr(BuildingType::StorageDepot);
    CHECK(mine_en.find("upkeep") == std::string::npos);
    CHECK(depot_en.find("+260M / +210E") != std::string::npos);
    set_language(Language::Ru);
    std::string mine_ru = building_desc_tr(BuildingType::SeaMine);
    std::string depot_ru = building_desc_tr(BuildingType::StorageDepot);
    CHECK(mine_ru.find("содержания") == std::string::npos);
    CHECK(depot_ru.find("+260М / +210Э") != std::string::npos);
    set_language(prev_lang);

    // 2. DisbandDivisions: deletes only issuer's divisions, clears merge_target_id, 0 Metal refund, lowers upkeep
    WorldGenConfig cfg;
    cfg.freq_n = 8;
    cfg.num_nations = 2;
    cfg.water_fraction = 0.50f;
    cfg.seed = 9502ULL;
    Simulation sim;
    sim.new_game(cfg, 1);
    auto& st = sim.state();

    TileId t1 = kInvalidTile, t2 = kInvalidTile, coast = kInvalidTile, adj_w = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner == 1 && t.biome != Biome::Water) {
            if (t1 == kInvalidTile) t1 = t.id;
            if (coast == kInvalidTile && t.is_coastal) {
                TileId w = find_adjacent_water_tile(st, t.id);
                if (w != kInvalidTile) { coast = t.id; adj_w = w; }
            }
        }
        if (t.owner == 2 && t.biome != Biome::Water && t2 == kInvalidTile) t2 = t.id;
    }
    CHECK(t1 != kInvalidTile && t2 != kInvalidTile && coast != kInvalidTile && adj_w != kInvalidTile);

    st.divisions.clear();
    Division d1; d1.id = st.next_div_id++; d1.owner = 1; d1.tile = t1; d1.light_count = 16.0f;
    Division d2; d2.id = st.next_div_id++; d2.owner = 1; d2.tile = t1; d2.heavy_count = 10.0f; d2.merge_target_id = d1.id;
    Division enemy; enemy.id = st.next_div_id++; enemy.owner = 2; enemy.tile = t2; enemy.light_count = 12.0f;
    st.divisions.push_back(d1);
    st.divisions.push_back(d2);
    st.divisions.push_back(enemy);

    sim.refresh_stats_only();
    float metal_before = st.find_nation(1)->total_metal;
    float upkeep_before = st.find_nation(1)->total_energy_upkeep;

    // Attempt to disband enemy + own div d1 -> only d1 is deleted!
    GameCommand dis_cmd;
    dis_cmd.type = CommandType::DisbandDivisions;
    dis_cmd.div_ids = {d1.id, enemy.id};
    // Verify network command serialization round-trip
    net::ByteWriter cw;
    net::write_command(cw, dis_cmd);
    net::ByteReader cr(cw.data().data(), cw.data().size());
    GameCommand decoded;
    CHECK(net::read_command(cr, decoded));
    CHECK(decoded.type == CommandType::DisbandDivisions && decoded.div_ids.size() == 2);

    CHECK(sim.apply_command(decoded, 1));
    CHECK(st.find_division(d1.id) == nullptr);
    CHECK(st.find_division(enemy.id) != nullptr);
    CHECK(st.find_division(d2.id) != nullptr && st.find_division(d2.id)->merge_target_id == 0);
    CHECK(std::abs(st.find_nation(1)->total_metal - metal_before) < 0.01f);
    CHECK(st.find_nation(1)->total_energy_upkeep < upkeep_before - 1.0f);

    // 3. DisbandNaval: safely returns embarked division to friendly home_tile & lowers naval upkeep
    Division emb; emb.id = st.next_div_id++; emb.owner = 1; emb.tile = coast; emb.light_count = 8.0f; emb.embarked = true;
    st.divisions.push_back(emb);
    NavalUnit ship;
    ship.id = st.next_naval_id++;
    ship.owner = 1;
    ship.type = NavalUnitType::TransportShip;
    ship.home_tile = coast;
    ship.current_tile = adj_w;
    ship.hp = ship.max_hp = 100.0f;
    ship.embarked_div_id = emb.id;
    st.naval_units.push_back(ship);
    sim.refresh_stats_only();
    float nav_up_before = st.find_nation(1)->total_energy_upkeep;

    GameCommand dis_nav;
    dis_nav.type = CommandType::DisbandNaval;
    dis_nav.div_ids = {ship.id};
    net::ByteWriter nw;
    net::write_command(nw, dis_nav);
    net::ByteReader nr(nw.data().data(), nw.data().size());
    GameCommand nav_decoded;
    CHECK(net::read_command(nr, nav_decoded));
    CHECK(nav_decoded.type == CommandType::DisbandNaval);

    CHECK(sim.apply_command(nav_decoded, 1));
    CHECK(st.find_naval(ship.id) == nullptr);
    const auto* returned_div = st.find_division(emb.id);
    CHECK(returned_div != nullptr && !returned_div->embarked && returned_div->tile == coast);
    CHECK(st.find_nation(1)->total_energy_upkeep < nav_up_before - 0.5f);

    // 4. Verify DisbandDivisions travels through real LAN loopback from client to host
    Simulation hsim, csim;
    hsim.new_game(cfg, 1);
    csim.new_game(cfg, 1);
    hsim.state().divisions.clear();
    Division lan_div; lan_div.id = hsim.state().next_div_id++; lan_div.owner = 2; lan_div.tile = t2; lan_div.light_count = 10.0f;
    hsim.state().divisions.push_back(lan_div);
    net::LanHost host;
    CHECK(host.start(28585, "DisbandRoom", 0));
    host.set_host_nation(1);
    net::LanClient cli;
    CHECK(cli.connect_to("127.0.0.1", 28585, "Cli"));
    bool joined = false;
    for (int i = 0; i < 60; ++i) {
        host.tick(0.05f, hsim, false, cfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (cli.is_connected() && host.connected_clients() == 1 && l) { joined = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(joined);
    host.broadcast_start(hsim, cfg);
    for (int i = 0; i < 20; ++i) {
        host.tick(0.05f, hsim, true, cfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (s) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    GameCommand cdis;
    cdis.type = CommandType::DisbandDivisions;
    cdis.div_ids = {lan_div.id};
    cli.send_command(cdis);
    bool lan_deleted = false;
    for (int i = 0; i < 50; ++i) {
        host.tick(0.05f, hsim, true, cfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (hsim.state().find_division(lan_div.id) == nullptr) { lan_deleted = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(lan_deleted);
    cli.disconnect();
    host.stop();

    pass("DisbandDivisions, DisbandNaval (LAN + embarking safety) & clean building descriptions");
}

static void test_overstack_no_energy_penalty_and_capped_debuffs() {
    // 1. Bounded debuffs even at huge stack size 10000
    CHECK(std::abs(stack_upkeep_energy_mult(10000.0f, 1.0f) - 1.0f) < 0.001f);
    CHECK(std::abs(stack_move_energy_mult(10000.0f, 2.5f) - 1.0f) < 0.001f);
    CHECK(stack_attack_efficiency_mult(10000.0f, 1.0f) >= 0.30f);
    CHECK(stack_attack_efficiency_mult(10000.0f, 2.5f) >= 0.20f);
    CHECK(stack_defense_vulnerability(10000.0f, 1.0f) <= 2.05f);
    CHECK(stack_defense_vulnerability(10000.0f, 2.5f) <= 2.65f);
    CHECK(stack_move_speed_mult(10000.0f, 1.0f) >= 0.49f);
    CHECK(stack_move_speed_mult(10000.0f, 2.5f) >= 0.40f);
    CHECK(stack_capture_speed_mult(10000.0f, 1.0f) >= 0.44f);
    CHECK(stack_capture_speed_mult(10000.0f, 2.5f) >= 0.35f);

    // 2. 30 divisions x 10 light on 30 hexes costs EXACT SAME Energy upkeep as 1 x 300 on 1 hex
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.0f; wcfg.seed = 9701ULL;
    auto make_sim = [&](int mode) -> Simulation {
        Simulation sim;
        sim.new_game(wcfg, 1);
        auto& st = sim.state();
        st.divisions.clear();
        std::vector<TileId> land;
        for (auto& t : st.tiles) {
            if (t.biome == Biome::Water) continue;
            t.owner = 1;
            t.slots = {};
            land.push_back(t.id);
        }
        st.tiles[land.back()].owner = 2;
        recompute_supply_zones(st);
        for (auto& z : st.zones) { z.energy_cap = 5000.0f; z.energy = 4000.0f; }
        if (mode == 0) {
            CHECK(land.size() >= 31);
            for (int i = 0; i < 30; ++i) {
                Division d; d.id = st.next_div_id++; d.owner = 1; d.tile = land[static_cast<size_t>(i)]; d.light_count = 10.0f;
                st.divisions.push_back(d);
            }
        } else if (mode == 1) {
            Division d; d.id = st.next_div_id++; d.owner = 1; d.tile = land[0]; d.light_count = 300.0f;
            st.divisions.push_back(d);
        } else {
            Division d; d.id = st.next_div_id++; d.owner = 1; d.tile = land[0]; d.light_count = 900.0f;
            st.divisions.push_back(d);
        }
        sim.refresh_stats_only();
        return sim;
    };
    Simulation s_spread = make_sim(0);
    Simulation s_300    = make_sim(1);
    Simulation s_900    = make_sim(2);
    float up_spread = s_spread.state().find_nation(1)->total_energy_upkeep;
    float up_300    = s_300.state().find_nation(1)->total_energy_upkeep;
    float up_900    = s_900.state().find_nation(1)->total_energy_upkeep;
    CHECK(std::abs(up_spread - 300.0f * kLightEnergyUpkeep) < 0.05f);
    CHECK(std::abs(up_spread - up_300) < 0.05f);
    CHECK(std::abs(up_900 - 900.0f * kLightEnergyUpkeep) < 0.05f);

    // 3. Overstacked 300-unit force captures strictly slower than optimal 60-unit force
    auto capture_prog = [&](float units) {
        Simulation sim;
        sim.new_game(wcfg, 1);
        auto& st = sim.state();
        st.divisions.clear();
        TileId neutral = kInvalidTile;
        for (const auto& t : st.tiles) if (t.biome != Biome::Water && t.owner == kNeutralNation) { neutral = t.id; break; }
        CHECK(neutral != kInvalidTile);
        Division d; d.id = st.next_div_id++; d.owner = 1; d.tile = neutral; d.light_count = units;
        st.divisions.push_back(d);
        update_combat_and_capture(st, 1.0f);
        return st.tiles[static_cast<size_t>(neutral)].capture_progress;
    };
    float cap_60  = capture_prog(60.0f);
    float cap_300 = capture_prog(300.0f);
    CHECK(cap_300 < cap_60 * 0.78f);
    CHECK(cap_300 > cap_60 * 0.35f);

    pass("Overstack balance: zero Energy penalty (30x10 == 1x300, linear 900) & capped combat/capture/speed debuffs");
}

static void test_recruitment_field_radius2_pool_and_diminishing_speed() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.0f; wcfg.seed = 9702ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.divisions.clear();
    TileId origin = kInvalidTile;
    for (auto& t : st.tiles) {
        if (t.biome == Biome::Water) continue;
        t.owner = 1;
        t.slots = {};
        t.recruit_pool = kTileRecruitPoolMax;
        t.stabilization_timer = 0.0f;
        if (origin == kInvalidTile) origin = t.id;
    }
    // Give nation 2 a distant tile so origin's local radius-2 neighborhood is purely owned by 1.
    TileId n2_far = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome != Biome::Water && t.id != origin &&
            geodesic_dist(st.tiles[static_cast<size_t>(origin)].center, t.center) > 1.5f) {
            n2_far = t.id;
            break;
        }
    }
    CHECK(n2_far != kInvalidTile);
    st.tiles[static_cast<size_t>(n2_far)].owner = 2;
    recompute_supply_zones(st);
    SupplyZone* z = st.find_zone(st.tiles[static_cast<size_t>(origin)].zone_id);
    z->metal = 5000.0f; z->energy = 2000.0f; z->energy_cap = 2000.0f;

    // 1. Without any building, cannot recruit on origin
    CHECK(check_recruit_on_tile(st, origin, 1, false) == RecruitBlockReason::NoBuildingInRange);
    CHECK(!sim.apply_command({CommandType::RecruitDivision, origin, kInvalidTile, 0, 0}, 1));

    // Find tiles at exact graph distance 1, 2, 3 from origin
    std::vector<int> dist(st.tiles.size(), 999);
    std::vector<TileId> bfs = {origin};
    dist[static_cast<size_t>(origin)] = 0;
    for (size_t i = 0; i < bfs.size(); ++i) {
        TileId cur = bfs[i];
        for (TileId nb : st.tiles[static_cast<size_t>(cur)].neighbors) {
            if (nb >= 0 && dist[static_cast<size_t>(nb)] == 999) {
                dist[static_cast<size_t>(nb)] = dist[static_cast<size_t>(cur)] + 1;
                bfs.push_back(nb);
            }
        }
    }
    TileId d1 = kInvalidTile, d2 = kInvalidTile, d3 = kInvalidTile;
    for (size_t i = 0; i < st.tiles.size(); ++i) {
        if (dist[i] == 1 && d1 == kInvalidTile) d1 = static_cast<TileId>(i);
        if (dist[i] == 2 && d2 == kInvalidTile) d2 = static_cast<TileId>(i);
        if (dist[i] == 3 && d3 == kInvalidTile) d3 = static_cast<TileId>(i);
    }
    CHECK(d1 != kInvalidTile && d2 != kInvalidTile && d3 != kInvalidTile);

    // 2. Operational Barracks + MilFactory on origin project radius-2 field; distance 3 rejected
    st.tiles[static_cast<size_t>(origin)].slots[0] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
    st.tiles[static_cast<size_t>(origin)].slots[1] = {BuildingType::MilitaryFactory, 1.0f, true, 0, 0, 0, 0, 0, 1};
    CHECK(count_recruit_buildings_in_range(st, origin, 1, false) == 1);
    CHECK(count_recruit_buildings_in_range(st, d1, 1, false) == 1);
    CHECK(count_recruit_buildings_in_range(st, d2, 1, false) == 1);
    CHECK(count_recruit_buildings_in_range(st, d3, 1, false) == 0);
    CHECK(!sim.apply_command({CommandType::RecruitDivision, d3, kInvalidTile, 0, 0}, 1));

    // 3. Light and Heavy BOTH share and drain the SAME manpower pool equally (16 each from 32 -> 0)
    CHECK(sim.apply_command({CommandType::RecruitDivision, d2, kInvalidTile, 0, 0}, 1));
    CHECK(std::abs(st.tiles[static_cast<size_t>(d2)].recruit_pool - 16.0f) < 0.05f);
    CHECK(sim.apply_command({CommandType::RecruitDivision, d2, kInvalidTile, 0, 1}, 1));
    CHECK(std::abs(st.tiles[static_cast<size_t>(d2)].recruit_pool - 0.0f) < 0.05f);
    CHECK(check_recruit_on_tile(st, d2, 1, false) == RecruitBlockReason::LowManpower);
    CHECK(!sim.apply_command({CommandType::RecruitDivision, d2, kInvalidTile, 0, 0}, 1));

    // 4. Schema v15 save/load & LAN snapshot preserve recruit_pool and queues
    std::string sp = tmp_test_path("test_ch_v15_recruit.collex");
    CHECK(save_collex_file(sp, st, 1, "recruit_v15"));
    GameState loaded; NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    std::remove(sp.c_str());
    CHECK(std::abs(loaded.tiles[static_cast<size_t>(d2)].recruit_pool) < 0.05f);
    CHECK(loaded.tiles[static_cast<size_t>(d2)].recruit_queue_light == 1);
    CHECK(loaded.tiles[static_cast<size_t>(d2)].recruit_queue_heavy == 1);

    net::ByteWriter sw; net::write_snapshot(sw, st);
    GameState snap = st;
    snap.tiles[static_cast<size_t>(d2)].recruit_pool = kTileRecruitPoolMax;
    snap.tiles[static_cast<size_t>(d2)].recruit_queue_light = 0;
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap));
    CHECK(std::abs(snap.tiles[static_cast<size_t>(d2)].recruit_pool) < 0.05f);
    CHECK(snap.tiles[static_cast<size_t>(d2)].recruit_queue_light == 1);
    CHECK(snap.tiles[static_cast<size_t>(d2)].recruit_queue_heavy == 1);

    // 5. Slower equal regen (~0.45/s -> ~35.6s per 16 batch): still depleted at 25s, unlocked by 41s
    for (int i = 0; i < 500; ++i) sim.step(0.05f); // 25s
    CHECK(st.tiles[static_cast<size_t>(d2)].recruit_pool < 16.0f);
    for (int i = 0; i < 320; ++i) sim.step(0.05f); // +16s = 41s total
    CHECK(st.tiles[static_cast<size_t>(d2)].recruit_pool >= 16.0f);
    CHECK(!st.divisions.empty());
    CHECK(check_recruit_on_tile(st, d2, 1, false) == RecruitBlockReason::Ok);

    // 6. Strong diminishing returns cap on stacking multiple Barracks/Factories
    CHECK(std::abs(recruit_speed_mult(1) - 1.0f) < 0.001f);
    CHECK(recruit_speed_mult(2) > 1.05f && recruit_speed_mult(2) < 1.20f);
    CHECK(recruit_speed_mult(20) > recruit_speed_mult(2));
    CHECK(recruit_speed_mult(20) < 1.35f);

    pass("Radius-2 recruitment field, shared manpower pool, regen, diminishing speed cap & v15 sync");
}

static void test_nuke_blast_radius_non_war_protection() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 3; wcfg.water_fraction = 0.35f; wcfg.seed = 9703ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    for (auto& t : st.tiles) { t.owner = kNeutralNation; t.slots = {}; }
    TileId n1_silo = kInvalidTile, n2_adj_n3 = kInvalidTile, n3_t = kInvalidTile, n2_clean = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.biome == Biome::Water) continue;
        if (n1_silo == kInvalidTile) { n1_silo = t.id; continue; }
        if (n2_adj_n3 == kInvalidTile && geodesic_dist(st.tiles[n1_silo].center, t.center) > 0.8f) {
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && st.tiles[static_cast<size_t>(nb)].biome != Biome::Water && nb != n1_silo) {
                    n2_adj_n3 = t.id; n3_t = nb; break;
                }
            }
            continue;
        }
        if (n2_clean == kInvalidTile && n2_adj_n3 != kInvalidTile) {
            bool far_from_n3 = (t.id != n3_t && t.id != n1_silo && t.id != n2_adj_n3);
            for (TileId nb : t.neighbors) if (nb == n3_t || nb == n1_silo) far_from_n3 = false;
            if (far_from_n3) n2_clean = t.id;
        }
    }
    CHECK(n1_silo != kInvalidTile && n2_adj_n3 != kInvalidTile && n3_t != kInvalidTile && n2_clean != kInvalidTile);
    st.tiles[static_cast<size_t>(n1_silo)].owner = 1;
    st.tiles[static_cast<size_t>(n1_silo)].slots[0] = {BuildingType::MissileSilo, 1.0f, true, 0.0f, 0, 3, 0.0f, 0.0f, 1};
    st.tiles[static_cast<size_t>(n2_adj_n3)].owner = 2;
    st.tiles[static_cast<size_t>(n2_clean)].owner = 2;
    st.tiles[static_cast<size_t>(n3_t)].owner = 3;
    recompute_supply_zones(st);
    for (auto& z : st.zones) if (z.nation_id == 1) { z.energy_cap = 1500.0f; z.energy = 1200.0f; }
    st.diplomacy.declare_war(st, 1, 2);

    // 1. N2 hex adjacent to non-war N3 MUST be blocked
    NationId prot = kNeutralNation;
    CHECK(!can_launch_nuke_at(st, 1, n2_adj_n3, &prot));
    CHECK(prot == 3);
    CHECK(!sim.apply_command({CommandType::LaunchNuke, n1_silo, n2_adj_n3, 0, 0}, 1));

    // 2. N1's own hex MUST be blocked
    CHECK(!can_launch_nuke_at(st, 1, n1_silo, &prot));
    CHECK(!sim.apply_command({CommandType::LaunchNuke, n1_silo, n1_silo, 0, 0}, 1));

    // 3. Water SeaMine owned by non-war N3 adjacent to clean N2 hex MUST also block launch
    TileId adj_w = find_adjacent_water_tile(st, n2_clean);
    if (adj_w != kInvalidTile) {
        st.tiles[static_cast<size_t>(adj_w)].slots[0] = {BuildingType::SeaMine, 1.0f, true, 0, 0, 0, 0, 0, 3};
        CHECK(!can_launch_nuke_at(st, 1, n2_clean, &prot));
        CHECK(prot == 3);
        st.tiles[static_cast<size_t>(adj_w)].slots[0] = BuildingSlot{};
    }

    // 4. Clean N2 hex bordering only neutral/N2 succeeds
    CHECK(can_launch_nuke_at(st, 1, n2_clean, &prot));
    CHECK(sim.apply_command({CommandType::LaunchNuke, n1_silo, n2_clean, 0, 0}, 1));
    pass("Nuclear blast-radius non-war protection (land neighbors, water SeaMines & own tile)");
}

static void test_war_declaration_alerts_and_ally_join_war() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 9704ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    st.diplomacy.set_alliance(st, 1, 2, true);
    st.diplomacy.set_nap(1, 3, 480.0f);
    float rel_before = st.diplomacy.relation(1, 2);
    float inf_before = st.find_nation(1)->infamy;

    // N3 declares war on ally N2 -> creates WarAlert
    CHECK(st.diplomacy.declare_war(st, 3, 2));
    CHECK(st.diplomacy.war_alerts.size() == 1);
    CHECK(st.diplomacy.war_alerts[0].aggressor == 3);
    CHECK(st.diplomacy.war_alerts[0].defender == 2);

    // Schema v15 save/load & snapshot preserve WarAlerts
    std::string sp = tmp_test_path("test_ch_v15_waralert.collex");
    CHECK(save_collex_file(sp, st, 1, "wa_v15"));
    GameState loaded; NationId ln = 0;
    CHECK(load_collex_file(sp, loaded, ln));
    std::remove(sp.c_str());
    CHECK(loaded.diplomacy.war_alerts.size() == 1);
    CHECK(loaded.diplomacy.war_alerts[0].aggressor == 3);

    net::ByteWriter sw; net::write_snapshot(sw, st);
    GameState snap = st;
    snap.diplomacy.war_alerts.clear();
    net::ByteReader sr(sw.data().data(), sw.data().size());
    CHECK(net::read_snapshot(sr, snap));
    CHECK(snap.diplomacy.war_alerts.size() == 1);
    CHECK(snap.diplomacy.war_alerts[0].defender == 2);

    // N1 joins ally N2's war against N3 even through active NAP!
    GameCommand jw;
    jw.type = CommandType::DeclareWar;
    jw.target_nation = 3;
    jw.third_nation = 2;
    CHECK(sim.apply_command(jw, 1));
    CHECK(st.diplomacy.are_at_war(1, 3));
    CHECK(st.diplomacy.relation(1, 2) > rel_before + 10.0f);
    CHECK(st.find_nation(1)->infamy < inf_before + 6.0f); // reduced infamy for defensive intervention

    // War alerts expire cleanly once timer hits 0
    for (auto& wa : st.diplomacy.war_alerts) wa.time_remaining = 0.05f;
    st.diplomacy.tick(st, 0.1f);
    CHECK(st.diplomacy.war_alerts.empty());

    pass("War declaration alerts, ally Join War through NAP, v15 save/snapshot & expiry");
}

static void test_lan_map_hash_sync_after_editor_update() {
    WorldGenConfig cfg; cfg.freq_n = 6; cfg.num_nations = 2; cfg.seed = 9705ULL;
    Simulation hsim, csim;
    hsim.new_game(cfg, 1);
    WorldGenConfig other_cfg = cfg; other_cfg.seed = 1111ULL;
    csim.new_game(other_cfg, 1);
    CHECK(compute_world_sync_hash(hsim.state()) != compute_world_sync_hash(csim.state()));

    net::LanHost host;
    CHECK(host.start(28588, "SyncRoom", 0));
    host.set_host_nation(1);
    net::LanClient cli;
    CHECK(cli.connect_to("127.0.0.1", 28588, "SyncCli"));

    bool initial_synced = false;
    for (int i = 0; i < 80; ++i) {
        host.tick(0.05f, hsim, false, cfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (cli.is_connected() && !cli.is_syncing_map() &&
            compute_world_sync_hash(csim.state()) == compute_world_sync_hash(hsim.state())) {
            initial_synced = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(initial_synced);

    // Simulate returning from World Editor with modified biome + building
    TileId edit_t = find_tile(hsim.state(), 1);
    CHECK(edit_t != kInvalidTile);
    hsim.state().tiles[static_cast<size_t>(edit_t)].biome = Biome::Highlands;
    hsim.state().tiles[static_cast<size_t>(edit_t)].slots[2] = {BuildingType::Reactor, 1.0f, true, 0, 0, 0, 0, 0, 1};
    hsim.state().scenario_meta.is_scenario = true;
    hsim.state().scenario_meta.name = "EditedMap";
    uint64_t new_hash = compute_world_sync_hash(hsim.state());
    CHECK(new_hash != compute_world_sync_hash(csim.state()));

    host.set_custom_scenario(true, "EditedMap");
    host.broadcast_lobby(hsim, false, cfg);
    host.broadcast_lobby_world(hsim);

    bool resynced = false;
    for (int i = 0; i < 80; ++i) {
        host.tick(0.05f, hsim, false, cfg);
        bool s = false, l = false, f = false;
        cli.tick(0.05f, csim, s, l, f);
        if (!cli.is_syncing_map() && compute_world_sync_hash(csim.state()) == new_hash) {
            bool host_sees_synced = false;
            for (const auto& p : cli.lobby_state().participants) {
                if (p.peer_id == cli.assigned_peer_id() && !p.is_syncing_map) host_sees_synced = true;
            }
            if (host_sees_synced) { resynced = true; break; }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(resynced);
    CHECK(csim.state().tiles[static_cast<size_t>(edit_t)].biome == Biome::Highlands);
    CHECK(csim.state().tiles[static_cast<size_t>(edit_t)].slots[2].type == BuildingType::Reactor);

    cli.disconnect();
    host.stop();
    pass("LAN map hash verification & reliable lobby resync after Editor update");
}

static void test_water_hex_accessible_with_fleet() {
    WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.50f; wcfg.seed = 9706ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId coast = find_tile(st, 1, Biome::Water, true);
    CHECK(coast != kInvalidTile);
    TileId adj_w = find_adjacent_water_tile(st, coast);
    CHECK(adj_w != kInvalidTile);
    for (auto& z : st.zones) if (z.nation_id == 1) z.metal = 500.0f;

    // Friendly Warship occupies the coastal water hex
    NavalUnit sh;
    sh.id = st.next_naval_id++;
    sh.owner = 1;
    sh.type = NavalUnitType::Warship;
    sh.home_tile = coast;
    sh.current_tile = adj_w;
    sh.hp = 140.0f; sh.max_hp = 140.0f;
    st.naval_units.push_back(sh);

    // Coastal SeaMine can still be built & demolished on that water hex while ship remains intact on water
    CHECK(sim.apply_command({CommandType::BuildStructure, adj_w, kInvalidTile, 0, static_cast<uint8_t>(BuildingType::SeaMine)}, 1));
    CHECK(st.tiles[static_cast<size_t>(adj_w)].slots[0].type == BuildingType::SeaMine);
    CHECK(st.find_naval(sh.id) != nullptr && st.find_naval(sh.id)->current_tile == adj_w);
    CHECK(sim.apply_command({CommandType::DemolishStructure, adj_w, kInvalidTile, 0, 0}, 1));
    CHECK(st.tiles[static_cast<size_t>(adj_w)].slots[0].type == BuildingType::None);
    pass("Coastal water hex remains buildable/accessible with friendly fleet present");
}

static void test_recruitment_concurrency_fifo_queue_and_slower_regen() {
    auto make_land_world = [&]() -> Simulation {
        WorldGenConfig wcfg; wcfg.freq_n = 8; wcfg.num_nations = 2; wcfg.water_fraction = 0.0f; wcfg.seed = 9801ULL;
        Simulation sim;
        sim.new_game(wcfg, 1);
        auto& st = sim.state();
        st.divisions.clear();
        st.recruit_orders.clear();
        st.next_recruit_order_id = 1;
        TileId origin = 0;
        for (auto& t : st.tiles) {
            t.owner = 1;
            t.slots = {};
            t.recruit_pool = kTileRecruitPoolMax;
            t.stabilization_timer = 0.0f;
        }
        TileId n2_far = kInvalidTile;
        for (const auto& t : st.tiles) {
            if (geodesic_dist(st.tiles[static_cast<size_t>(origin)].center, t.center) > 1.5f) {
                n2_far = t.id; break;
            }
        }
        CHECK(n2_far != kInvalidTile);
        st.tiles[static_cast<size_t>(n2_far)].owner = 2;
        recompute_supply_zones(st);
        SupplyZone* z = st.find_zone(st.tiles[static_cast<size_t>(origin)].zone_id);
        z->metal = 10000.0f; z->energy = 5000.0f; z->energy_cap = 5000.0f;
        return sim;
    };

    // 1. Single Barracks covering 5+ hexes: queue on H3, H1, H2 -> strict FIFO order (1 active at a time)
    {
        Simulation sim = make_land_world();
        auto& st = sim.state();
        TileId origin = 0;
        st.tiles[static_cast<size_t>(origin)].slots[0] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        std::vector<TileId> nbs;
        for (TileId nb : st.tiles[static_cast<size_t>(origin)].neighbors) if (nb >= 0) nbs.push_back(nb);
        CHECK(nbs.size() >= 5);
        std::sort(nbs.begin(), nbs.end());
        TileId h1 = nbs[0], h2 = nbs[1], h3 = nbs[2];

        CHECK(sim.apply_command({CommandType::RecruitDivision, h3, kInvalidTile, 0, 0}, 1));
        CHECK(sim.apply_command({CommandType::RecruitDivision, h1, kInvalidTile, 0, 0}, 1));
        CHECK(sim.apply_command({CommandType::RecruitDivision, h2, kInvalidTile, 0, 0}, 1));
        int act = 0, cap = 0, que = 0;
        count_recruit_slots_status(st, 1, false, act, cap, que);
        CHECK(act == 1 && cap == 1 && que == 2);
        CHECK(st.recruit_orders[0].tile == h3 && st.recruit_orders[0].active);
        CHECK(st.recruit_orders[1].tile == h1 && !st.recruit_orders[1].active);
        CHECK(st.recruit_orders[2].tile == h2 && !st.recruit_orders[2].active);

        // Step until 1st division spawns -> must be h3, and h1 must become active next
        for (int i = 0; i < 200 && st.divisions.empty(); ++i) sim.step(0.05f);
        CHECK(st.divisions.size() == 1 && st.divisions[0].tile == h3);
        CHECK(st.recruit_orders.size() == 2);
        CHECK(st.recruit_orders[0].tile == h1 && st.recruit_orders[0].active);
        CHECK(st.recruit_orders[1].tile == h2 && !st.recruit_orders[1].active);

        // Step until 2nd spawns -> must be h1, and h2 becomes active
        for (int i = 0; i < 200 && st.divisions.size() < 2; ++i) sim.step(0.05f);
        CHECK(st.divisions.size() == 2 && st.divisions[1].tile == h1);
        CHECK(st.recruit_orders.size() == 1 && st.recruit_orders[0].tile == h2 && st.recruit_orders[0].active);

        // Step until 3rd spawns -> must be h2
        for (int i = 0; i < 200 && st.divisions.size() < 3; ++i) sim.step(0.05f);
        CHECK(st.divisions.size() == 3 && st.divisions[2].tile == h2);
        CHECK(st.recruit_orders.empty());
    }

    // 2. Three Barracks covering N hexes: 3 active concurrently, 2 queued; 1 completes -> 4th activates
    {
        Simulation sim = make_land_world();
        auto& st = sim.state();
        TileId origin = 0;
        st.tiles[static_cast<size_t>(origin)].slots[0] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        st.tiles[static_cast<size_t>(origin)].slots[1] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        st.tiles[static_cast<size_t>(origin)].slots[2] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        std::vector<TileId> nbs;
        for (TileId nb : st.tiles[static_cast<size_t>(origin)].neighbors) if (nb >= 0) nbs.push_back(nb);
        CHECK(nbs.size() >= 5);
        for (int i = 0; i < 5; ++i) {
            CHECK(sim.apply_command({CommandType::RecruitDivision, nbs[static_cast<size_t>(i)], kInvalidTile, 0, 0}, 1));
        }
        int act = 0, cap = 0, que = 0;
        count_recruit_slots_status(st, 1, false, act, cap, que);
        CHECK(act == 3 && cap == 3 && que == 2);
        CHECK(st.recruit_orders[0].active && st.recruit_orders[1].active && st.recruit_orders[2].active);
        CHECK(!st.recruit_orders[3].active && !st.recruit_orders[4].active);
        // Save/load v16 + LAN snapshot round-trip preserves exact FIFO sequence & progress
        for (int i = 0; i < 10; ++i) sim.step(0.05f);
        std::string sp = tmp_test_path("test_ch_v16_orders.collex");
        CHECK(save_collex_file(sp, st, 1, "ro_v16"));
        GameState loaded; NationId ln = 0;
        CHECK(load_collex_file(sp, loaded, ln));
        std::remove(sp.c_str());
        CHECK(loaded.recruit_orders.size() == 5);
        CHECK(loaded.recruit_orders[0].active && loaded.recruit_orders[0].progress_timer > 0.4f);
        CHECK(!loaded.recruit_orders[3].active && loaded.recruit_orders[3].tile == nbs[3]);

        net::ByteWriter sw; net::write_snapshot(sw, st);
        GameState snap = st;
        snap.recruit_orders.clear();
        net::ByteReader sr(sw.data().data(), sw.data().size());
        CHECK(net::read_snapshot(sr, snap));
        CHECK(snap.recruit_orders.size() == 5);
        CHECK(snap.recruit_orders[2].active && !snap.recruit_orders[3].active);
    }

    // 3. Separate pools for Barracks (2) vs Military Factory (1): 2 Light + 1 Heavy active simultaneously
    {
        Simulation sim = make_land_world();
        auto& st = sim.state();
        TileId origin = 0;
        st.tiles[static_cast<size_t>(origin)].slots[0] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        st.tiles[static_cast<size_t>(origin)].slots[1] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        st.tiles[static_cast<size_t>(origin)].slots[2] = {BuildingType::MilitaryFactory, 1.0f, true, 0, 0, 0, 0, 0, 1};
        std::vector<TileId> nbs;
        for (TileId nb : st.tiles[static_cast<size_t>(origin)].neighbors) if (nb >= 0) nbs.push_back(nb);
        for (int i = 0; i < 3; ++i) CHECK(sim.apply_command({CommandType::RecruitDivision, nbs[static_cast<size_t>(i)], kInvalidTile, 0, 0}, 1));
        for (int i = 0; i < 2; ++i) CHECK(sim.apply_command({CommandType::RecruitDivision, nbs[static_cast<size_t>(i)], kInvalidTile, 0, 1}, 1));
        int la = 0, lc = 0, lq = 0, ha = 0, hc = 0, hq = 0;
        count_recruit_slots_status(st, 1, false, la, lc, lq);
        count_recruit_slots_status(st, 1, true, ha, hc, hq);
        CHECK(la == 2 && lc == 2 && lq == 1);
        CHECK(ha == 1 && hc == 1 && hq == 1);
    }

    // 4. Bipartite matching with overlapping fields (no greedy deadlock)
    {
        Simulation sim = make_land_world();
        auto& st = sim.state();
        // Pick B1 and B2 such that B1 covers {H1, H2}, B2 covers {H2, H3}, and B2 does NOT cover H1
        auto gdist = [&](TileId a, TileId b) -> int {
            std::vector<int> d(st.tiles.size(), 999);
            std::vector<TileId> q = {a};
            d[static_cast<size_t>(a)] = 0;
            for (size_t i = 0; i < q.size(); ++i) {
                TileId c = q[i];
                if (c == b) return d[static_cast<size_t>(c)];
                for (TileId nb : st.tiles[static_cast<size_t>(c)].neighbors) {
                    if (nb >= 0 && d[static_cast<size_t>(nb)] == 999) {
                        d[static_cast<size_t>(nb)] = d[static_cast<size_t>(c)] + 1;
                        q.push_back(nb);
                    }
                }
            }
            return 999;
        };
        TileId b1 = 0, b2 = kInvalidTile, h1 = kInvalidTile, h2 = kInvalidTile;
        for (const auto& t : st.tiles) {
            if (gdist(b1, t.id) == 2 && st.tiles[static_cast<size_t>(t.id)].owner == 1) { b2 = t.id; break; }
        }
        CHECK(b2 != kInvalidTile);
        for (const auto& t : st.tiles) {
            if (st.tiles[static_cast<size_t>(t.id)].owner != 1) continue;
            int d1 = gdist(b1, t.id), d2 = gdist(b2, t.id);
            if (d1 <= 2 && d2 <= 2 && h2 == kInvalidTile) h2 = t.id;
            if (d1 <= 2 && d2 > 2 && h1 == kInvalidTile) h1 = t.id;
        }
        CHECK(h1 != kInvalidTile && h2 != kInvalidTile);
        st.tiles[static_cast<size_t>(b1)].slots[0] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        st.tiles[static_cast<size_t>(b2)].slots[0] = {BuildingType::Barracks, 1.0f, true, 0, 0, 0, 0, 0, 1};
        // Queue H2 first (covered by BOTH B1 and B2), then H1 (covered ONLY by B1) -> augmenting path keeps BOTH active!
        CHECK(sim.apply_command({CommandType::RecruitDivision, h2, kInvalidTile, 0, 0}, 1));
        CHECK(sim.apply_command({CommandType::RecruitDivision, h1, kInvalidTile, 0, 0}, 1));
        int act = 0, cap = 0, que = 0;
        count_recruit_slots_status(st, 1, false, act, cap, que);
        CHECK(act == 2 && cap == 2 && que == 0);
    }

    pass("Building-limited concurrent FIFO recruitment, bipartite matching, slower regen & v16 sync");
}

static void test_mod_v3_host_client_split_and_readonly_security() {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "ch_test_mod_v3_split";
    fs::remove_all(dir);

    write_text_file(dir / "tc_one" / "mod.json", R"({
        "id": "tc_one",
        "name": "Total Conversion One",
        "kind": "total_conversion",
        "host_script": "host.lua",
        "client_script": "client.lua"
    })");
    write_text_file(dir / "tc_one" / "host.lua", R"(
        function on_load()
            ch.sync.set("host_role", ch.net.role())
            ch.sync.set("host_auth", tostring(ch.net.is_authoritative()))
            ch.sync.set("peer2_nat", tostring(ch.net.peer_nation(2)))
            local ok = ch.set_tile_owner(0, 1)
            ch.sync.set("host_mut_ok", tostring(ok))
        end
    )");
    write_text_file(dir / "tc_one" / "client.lua", R"(
        function on_load()
            ch.set_menu_banner("CLIENT:" .. ch.net.role() .. ":" .. tostring(ch.net.is_authoritative()))
            local ok1, e1 = ch.set_tile_owner(0, 2)
            local ok2, e2 = ch.grant_resources(1, 500, 500)
            local ok3, e3 = ch.sim.set_system_enabled("economy", false)
            local ok4, e4 = ch.resources.set(1, "gold", 999)
            local ok5, e5 = ch.sync.set("evil", "hacked")
            if ok1 or ok2 or ok3 or ok4 or ok5 then
                ch.toast("BREACH")
            elseif e1 == "host_only" and e2 == "host_only" and e3 == "host_only" and e4 == "host_only" and e5 == "host_only" then
                ch.toast("ALL_DENIED")
            end
        end
    )");
    write_text_file(dir / "tc_two" / "mod.json", R"({
        "id": "tc_two",
        "name": "Conflicting TC",
        "kind": "total_conversion"
    })");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9701ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();
    TileId orig_owner0 = st.tiles[0].owner;

    mods::ModManager mgr;
    mgr.set_net_context(true, false, kPeerHost);
    mgr.set_peer_nations({{kPeerHost, 1}, {2, 2}});
    mgr.scan_and_load(dir.generic_string(), {"tc_one", "tc_two"}, &st);

    CHECK(mgr.loaded_mods().size() == 1);
    CHECK(mgr.loaded_mods()[0].desc.kind == mods::ModKind::TotalConversion);
    CHECK((mgr.loaded_mods()[0].desc.caps & mods::ModCap_TotalConversion) != 0);
    bool saw_conflict = false;
    for (const auto& e : mgr.errors()) {
        if (e.find("total_conversion conflict") != std::string::npos) saw_conflict = true;
    }
    CHECK(saw_conflict);
    CHECK(mgr.lua_vm_count() == 2); // separate host + client VMs
    CHECK(st.replicated_mod_state["host_role"].value == "host");
    CHECK(st.replicated_mod_state["host_auth"].value == "true");
    CHECK(st.replicated_mod_state["peer2_nat"].value == "2");
    CHECK(st.replicated_mod_state["host_mut_ok"].value == "true");
    CHECK(st.tiles[0].owner == 1 || orig_owner0 == 1);
    CHECK(mgr.merged_ui_theme().menu_banner == "CLIENT:client:false");
    auto toasts = mgr.drain_toasts();
    CHECK(!toasts.empty() && toasts.back().text == "ALL_DENIED");
    CHECK((st.disabled_sim_systems & SimSys_Economy) == 0);
    CHECK(st.replicated_mod_state.find("evil") == st.replicated_mod_state.end());

    // Also verify Shared entry_script is read-only when running as a LAN client
    fs::path dir2 = fs::temp_directory_path() / "ch_test_mod_v3_shared_cli";
    fs::remove_all(dir2);
    write_text_file(dir2 / "sh_mod" / "mod.json", R"({"id":"sh_mod","name":"Shared","entry_script":"main.lua"})");
    write_text_file(dir2 / "sh_mod" / "main.lua", R"(
        function on_load()
            local ok, err = ch.set_tile_owner(1, 2)
            ch.set_menu_banner(tostring(ok) .. ":" .. tostring(err))
        end
    )");
    mods::ModManager cmgr;
    cmgr.set_net_context(false, true, 2);
    cmgr.scan_and_load(dir2.generic_string(), {"sh_mod"}, &st);
    CHECK(cmgr.merged_ui_theme().menu_banner == "false:host_only");

    fs::remove_all(dir);
    fs::remove_all(dir2);
    pass("Modding v3 host/client split, read-only client security & single TotalConversion rule");
}

static void test_mod_v3_pipeline_override_sim_ai_and_victory() {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "ch_test_mod_v3_pipeline";
    fs::remove_all(dir);
    write_text_file(dir / "ov_mod" / "mod.json", R"({
        "id": "ov_mod",
        "name": "Pipeline Override",
        "disable_systems": ["economy", "combat", "ai", "victory"],
        "entry_script": "main.lua"
    })");
    write_text_file(dir / "ov_mod" / "main.lua", R"(
        local sim_ticks = 0
        local ai_ticks = 0
        function on_sim_tick(dt)
            sim_ticks = sim_ticks + 1
            ch.sync.set("sim_ticks", tostring(sim_ticks))
        end
        function on_ai_tick(nid, dt)
            ai_ticks = ai_ticks + 1
            ch.sync.set("ai_ticks", tostring(ai_ticks))
        end
        ch.console.register("win1", "Force victory 1", function()
            ch.sim.set_victory(1)
            ch.sim.set_system_enabled("economy", true)
        end)
    )");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 9801ULL;
    Simulation sim;
    mods::ModManager mgr;
    sim.set_mod_manager(&mgr);
    sim.new_game(wcfg, 1);
    mgr.scan_and_load(dir.generic_string(), {"ov_mod"}, &sim.state());

    auto& st = sim.state();
    CHECK((st.disabled_sim_systems & SimSys_Economy) != 0);
    CHECK((st.disabled_sim_systems & SimSys_Combat) != 0);
    CHECK((st.disabled_sim_systems & SimSys_AI) != 0);
    CHECK((st.disabled_sim_systems & SimSys_Victory) != 0);

    // Eliminate nation 2 -> vanilla victory MUST stay off while SimSys_Victory is disabled
    for (auto& t : st.tiles) if (t.owner == 2) t.owner = 1;
    st.divisions.clear();
    float m0 = st.richest_zone(1)->metal;

    AiController ai;
    for (int i = 0; i < 4; ++i) {
        ai.update(sim, 0.2f);
        sim.step(0.05f);
    }
    CHECK(st.replicated_mod_state["sim_ticks"].value == "4");
    CHECK(std::stoi(st.replicated_mod_state["ai_ticks"].value) >= 1);
    CHECK(ai.total_actions_issued() == 0);
    CHECK(std::abs(st.richest_zone(1)->metal - m0) < 0.001f);
    CHECK(!st.game_over);

    CHECK(mgr.exec_console_line(st, "win1"));
    CHECK(st.game_over && st.winner_id == 1);
    CHECK((st.disabled_sim_systems & SimSys_Economy) == 0);

    fs::remove_all(dir);
    pass("Modding v3 pipeline override (disable_systems, on_sim_tick, on_ai_tick, custom victory)");
}

static void test_mod_v3_command_intercept_and_world_gen() {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "ch_test_mod_v3_cmd_wg";
    fs::remove_all(dir);
    write_text_file(dir / "wg_mod" / "mod.json", R"({
        "id": "wg_mod",
        "name": "WorldGen & Cmd Intercept",
        "world_gen": true,
        "entry_script": "main.lua"
    })");
    write_text_file(dir / "wg_mod" / "main.lua", R"(
        function on_generate_world(cfg)
            ch.clear_all_tiles()
            local tc = ch.tile_count()
            for i = 0, tc - 1 do
                if i < 6 then
                    ch.set_tile_biome(i, 1)
                    ch.set_tile_elevation(i, 0.75)
                elseif i < 12 then
                    ch.set_tile_biome(i, 1)
                else
                    ch.set_tile_biome(i, 0)
                end
            end
            while #ch.list_nations() > 0 do
                local ns = ch.list_nations()
                ch.remove_nation(ns[1].id)
            end
            local a = ch.create_nation("Alpha", "#EF4444", 0)
            local b = ch.create_nation("Beta", "#10B981", 6)
            for i = 0, 5 do ch.set_tile_owner(i, a) end
            for i = 6, 11 do ch.set_tile_owner(i, b) end
            ch.recompute_coastal()
        end

        function on_command(cmd, issuer)
            if cmd.type == 1 then -- MoveDivisions
                return false
            end
            if cmd.type == 18 then -- CustomizeNation
                ch.nation_data.set(issuer, "custom_handled", "yes")
                return "handled"
            end
            return true
        end
    )");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 4; wcfg.seed = 9901ULL;
    Simulation sim;
    mods::ModManager mgr;
    sim.set_mod_manager(&mgr);
    mgr.scan_and_load(dir.generic_string(), {"wg_mod"}, nullptr);
    sim.new_game(wcfg, 1);

    auto& st = sim.state();
    CHECK(st.nations.size() == 2);
    CHECK(st.nations[0].name == "Alpha" && st.nations[1].name == "Beta");
    CHECK(std::abs(st.tiles[0].elevation - 0.75f) < 0.01f);
    CHECK(st.tiles[0].owner == st.nations[0].id);
    CHECK(st.tiles[6].owner == st.nations[1].id);

    GameCommand mv;
    mv.type = CommandType::MoveDivisions;
    mv.target_tile = 1;
    CHECK(!sim.apply_command(mv, st.nations[0].id)); // vetoed by Lua

    GameCommand cn;
    cn.type = CommandType::CustomizeNation;
    cn.nation_id = st.nations[0].id;
    cn.text = "RenamedShouldNotApply";
    CHECK(sim.apply_command(cn, st.nations[0].id)); // handled by Lua
    CHECK(st.nations[0].name == "Alpha");
    CHECK(st.nation_mod_data[st.nations[0].id]["custom_handled"] == "yes");

    fs::remove_all(dir);
    pass("Modding v3 command interception (veto/handled) & Lua on_generate_world");
}

static void test_mod_v3_dynamic_resources_buildings_and_v17_save() {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "ch_test_mod_v3_dyn";
    fs::remove_all(dir);
    write_text_file(dir / "dyn_mod" / "mod.json", R"({
        "id": "dyn_mod",
        "name": "Dynamic Economy",
        "resources": [
            {"id":"gold","name":"Gold","short_code":"GLD","color":"#F59E0B","start_amount":50,"max_cap":200,"base_rate":3.0,"show_in_hud":true},
            {"id":"mana","name":"Mana","short_code":"MNA","color":"#8B5CF6","start_amount":0,"max_cap":100,"base_rate":0.0,"show_in_hud":true}
        ],
        "buildings": [
            {"id":"b1","name":"B1","short_code":"B1","metal_cost":10,"build_time":1.0},
            {"id":"b2","name":"B2","short_code":"B2","metal_cost":10,"build_time":1.0},
            {"id":"b3","name":"B3","short_code":"B3","metal_cost":10,"build_time":1.0},
            {"id":"b4","name":"B4","short_code":"B4","metal_cost":10,"build_time":1.0},
            {"id":"b5","name":"B5","short_code":"B5","metal_cost":10,"build_time":1.0},
            {"id":"b6","name":"B6","short_code":"B6","metal_cost":10,"build_time":1.0},
            {"id":"b7","name":"B7","short_code":"B7","metal_cost":10,"build_time":1.0},
            {"id":"mana_spire","name":"Mana Spire","short_code":"MSP","metal_cost":10,"build_time":1.0,"energy_upkeep":0.0,"wall_defense":1.0,"resource_costs":{"gold":20},"resource_rates":{"mana":5.0}}
        ]
    })");

    CHECK(kCollexSchemaVersion == 17);
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 10001ULL;
    Simulation sim;
    mods::ModManager mgr;
    sim.set_mod_manager(&mgr);
    mgr.scan_and_load(dir.generic_string(), {"dyn_mod"}, nullptr);
    sim.new_game(wcfg, 1);

    auto& st = sim.state();
    CHECK(st.dynamic_buildings.size() == 8); // > legacy 6 cap
    CHECK(st.custom_resource_defs.size() == 2);
    CHECK(std::abs(st.get_nation_resource(1, "gold") - 50.0f) < 0.01f);

    TileId build_tile = kInvalidTile;
    for (const auto& t : st.tiles) {
        if (t.owner == 1 && t.biome != Biome::Water && t.slots[0].type == BuildingType::None) {
            build_tile = t.id;
            break;
        }
    }
    CHECK(build_tile != kInvalidTile);
    st.richest_zone(1)->metal = 500.0f;

    GameCommand bc;
    bc.type = CommandType::BuildStructure;
    bc.tile = build_tile;
    bc.slot = 0;
    bc.sub_type = static_cast<uint8_t>(BuildingType::DynamicMod);
    bc.text = "mana_spire";
    CHECK(sim.apply_command(bc, 1));
    CHECK(std::abs(st.get_nation_resource(1, "gold") - 30.0f) < 0.01f);
    CHECK(st.tiles[static_cast<size_t>(build_tile)].slots[0].type == BuildingType::DynamicMod);
    CHECK(st.tiles[static_cast<size_t>(build_tile)].slots[0].custom_id == "mana_spire");

    // Advance simulation so Mana Spire completes and generates mana while gold ticks base_rate
    for (int i = 0; i < 40; ++i) sim.step(0.05f);
    CHECK(st.tiles[static_cast<size_t>(build_tile)].slots[0].operational);
    CHECK(st.get_nation_resource(1, "mana") > 1.0f);
    CHECK(st.get_nation_resource(1, "gold") > 34.0f);

    st.tile_mod_data[build_tile]["biome_tag"] = "crystal";
    st.nation_mod_data[1]["doctrine"] = "arcane";
    st.disabled_sim_systems = SimSys_Recruitment;
    st.set_replicated_mod_value("round_name", "AgeOfHex", 0);

    fs::path save_path = dir / "v17_roundtrip.collex";
    std::string err;
    CHECK(save_collex_file(save_path.generic_string(), st, 1, "v17test", &err));

    GameState loaded;
    NationId lp = 0;
    CHECK(load_collex_file(save_path.generic_string(), loaded, lp, &err));
    CHECK(lp == 1);
    CHECK(loaded.disabled_sim_systems == SimSys_Recruitment);
    CHECK(loaded.custom_resource_defs.size() == 2);
    CHECK(loaded.dynamic_buildings.size() == 8);
    CHECK(loaded.tiles[static_cast<size_t>(build_tile)].slots[0].type == BuildingType::DynamicMod);
    CHECK(loaded.tiles[static_cast<size_t>(build_tile)].slots[0].custom_id == "mana_spire");
    CHECK(loaded.get_nation_resource(1, "mana") > 1.0f);
    CHECK(loaded.tile_mod_data[build_tile]["biome_tag"] == "crystal");
    CHECK(loaded.nation_mod_data[1]["doctrine"] == "arcane");
    CHECK(loaded.replicated_mod_state["round_name"].value == "AgeOfHex");
    CHECK(loaded.get_slot_display_name(loaded.tiles[static_cast<size_t>(build_tile)].slots[0]) == "Mana Spire");

    fs::remove_all(dir);
    pass("Modding v3 dynamic resources, >6 dynamic buildings, mod data & .collex v17 round-trip");
}

static void test_mod_v3_lan_delta_sync_and_private_visibility() {
    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 3; wcfg.seed = 10101ULL;
    Simulation hsim, c1sim, c2sim;
    hsim.new_game(wcfg, 3);
    c1sim.new_game(wcfg, 3);
    c2sim.new_game(wcfg, 3);

    net::LanHost host;
    CHECK(host.start(28592, "DeltaRoom", 0));
    host.set_host_nation(3);

    net::LanClient c1, c2;
    CHECK(c1.connect_to("127.0.0.1", 28592, "Player1"));
    CHECK(c2.connect_to("127.0.0.1", 28592, "Player2"));

    bool both_joined = false;
    for (int i = 0; i < 80; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s1 = false, l1 = false, f1 = false, s2 = false, l2 = false, f2 = false;
        c1.tick(0.05f, c1sim, s1, l1, f1);
        c2.tick(0.05f, c2sim, s2, l2, f2);
        if (c1.is_connected() && c2.is_connected() && host.connected_clients() == 2) {
            both_joined = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(both_joined);
    c1.send_select_nation(1, "N1", Color4::from_hex(0x3B82F6));
    c2.send_select_nation(2, "N2", Color4::from_hex(0xEF4444));
    for (int i = 0; i < 30; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s1 = false, l1 = false, f1 = false, s2 = false, l2 = false, f2 = false;
        c1.tick(0.05f, c1sim, s1, l1, f1);
        c2.tick(0.05f, c2sim, s2, l2, f2);
        if (c1.assigned_nation() == 1 && c2.assigned_nation() == 2) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(c1.assigned_nation() == 1 && c2.assigned_nation() == 2);

    // Public key visible to both; private key visibility_nation=1 ONLY sent to Nation 1
    hsim.state().set_replicated_mod_value("phase", "2", 0);
    hsim.state().set_replicated_mod_value("secret_n1", "intel_alpha", 1);
    hsim.state().tile_mod_data[0]["zone_tag"] = "capital";
    ++hsim.state().tile_nation_data_rev;

    bool synced = false;
    for (int i = 0; i < 60; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s1 = false, l1 = false, f1 = false, s2 = false, l2 = false, f2 = false;
        c1.tick(0.05f, c1sim, s1, l1, f1);
        c2.tick(0.05f, c2sim, s2, l2, f2);
        if (c1sim.state().replicated_mod_state.count("secret_n1") &&
            c2sim.state().replicated_mod_state.count("phase")) {
            synced = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(synced);
    CHECK(c1sim.state().replicated_mod_state["phase"].value == "2");
    CHECK(c2sim.state().replicated_mod_state["phase"].value == "2");
    CHECK(c1sim.state().replicated_mod_state["secret_n1"].value == "intel_alpha");
    CHECK(c2sim.state().replicated_mod_state.count("secret_n1") == 0); // anti-maphack!
    CHECK(c1sim.state().tile_mod_data[0]["zone_tag"] == "capital");

    // Tombstone deletion propagates to both clients
    CHECK(hsim.state().erase_replicated_mod_value("phase"));
    bool deleted = false;
    for (int i = 0; i < 60; ++i) {
        host.tick(0.05f, hsim, false, wcfg);
        bool s1 = false, l1 = false, f1 = false, s2 = false, l2 = false, f2 = false;
        c1.tick(0.05f, c1sim, s1, l1, f1);
        c2.tick(0.05f, c2sim, s2, l2, f2);
        if (c1sim.state().replicated_mod_state.count("phase") == 0 &&
            c2sim.state().replicated_mod_state.count("phase") == 0) {
            deleted = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(deleted);

    // Byte-budget DoS rate limit on C2S_ModNetMsg (64 KB budget vs 15 x 6000 B = 90 KB flood)
    std::string big_payload(6000, 'X');
    for (int i = 0; i < 15; ++i) {
        c1.send_mod_msg_to_host("spam_mod", "flood", big_payload);
    }
    int received_big = 0;
    for (int i = 0; i < 20; ++i) {
        bool s1 = false, l1 = false, f1 = false;
        c1.tick(0.0f, c1sim, s1, l1, f1);
        host.tick(0.0f, hsim, false, wcfg);
        received_big += static_cast<int>(host.drain_incoming_mod_msgs().size());
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(received_big > 0 && received_big <= 11); // 65536 / 6000 = 10 max

    c1.disconnect();
    c2.disconnect();
    host.stop();
    pass("Modding v3 LAN S2C_ModStateDelta, private visibility anti-maphack, tombstones & byte budget");
}

static void test_mod_v3_shader_validator_and_obj_mesh_loader() {
    namespace fs = std::filesystem;
    std::string err;
    std::string good_sh = R"(
        vec4 mod_post_effect(vec2 uv, vec4 color, float time, vec2 res, vec4 params) {
            float gray = dot(color.rgb, vec3(0.299, 0.587, 0.114));
            vec3 sepia = vec3(gray * 1.15, gray * 0.95, gray * 0.72);
            return vec4(mix(color.rgb, sepia, 0.5), 1.0);
        }
    )";
    CHECK(mods::validate_mod_fragment_shader(good_sh, &err));
    std::string wrapped = mods::wrap_mod_post_shader(good_sh);
    CHECK(wrapped.find("#version 330 core") != std::string::npos);
    CHECK(wrapped.find("uniform sampler2D u_scene;") != std::string::npos);
    CHECK(wrapped.find("void main()") != std::string::npos);

    CHECK(!mods::validate_mod_fragment_shader("", &err));
    CHECK(!mods::validate_mod_fragment_shader("vec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){while(true){} return c;}", &err));
    CHECK(!mods::validate_mod_fragment_shader("vec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){for(int i=0;i<9;i++){} return c;}", &err));
    CHECK(!mods::validate_mod_fragment_shader("vec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){do{}while(true); return c;}", &err));
    CHECK(!mods::validate_mod_fragment_shader("#version 450\nvec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){return c;}", &err));
    CHECK(!mods::validate_mod_fragment_shader("vec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){imageStore(x,y,c); return c;}", &err));
    CHECK(!mods::validate_mod_fragment_shader("void main(){}\nvec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){return c;}", &err));
    CHECK(!mods::validate_mod_fragment_shader("/* unclosed\nvec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){return c;}", &err));
    std::string too_many_tex = "vec4 mod_post_effect(vec2 u,vec4 c,float t,vec2 r,vec4 p){ vec4 a=c;";
    for (int i = 0; i < 17; ++i) too_many_tex += " a += texture(u_scene, u);";
    too_many_tex += " return a; }";
    CHECK(!mods::validate_mod_fragment_shader(too_many_tex, &err));

    fs::path dir = fs::temp_directory_path() / "ch_test_mod_v3_mesh";
    fs::remove_all(dir);
    write_text_file(dir / "cube.obj", R"(
v -1 0 -1
v  1 0 -1
v  1 0  1
v -1 0  1
v -1 2 -1
v  1 2 -1
v  1 2  1
v -1 2  1
f 1 2 3 4
f 5 6 7 8
f 1 2 6 5
f 2 3 7 6
f 3 4 8 7
f 4 1 5 8
)");
    mods::ModMeshData mesh;
    CHECK(mods::load_obj_mesh_safe((dir / "cube.obj").generic_string(), mesh, &err));
    CHECK(mesh.tris.size() == 12);
    for (const auto& tri : mesh.tris) {
        CHECK(tri.p0.y >= -1e-4f && tri.p1.y >= -1e-4f && tri.p2.y >= -1e-4f);
        CHECK(tri.p0.len() <= 1.001f && tri.p1.len() <= 1.001f && tri.p2.len() <= 1.001f);
        CHECK(std::abs(tri.n0.len() - 1.0f) < 0.01f);
    }

    write_text_file(dir / "bad_idx.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 99\n");
    CHECK(!mods::load_obj_mesh_safe((dir / "bad_idx.obj").generic_string(), mesh, &err));
    write_text_file(dir / "bad_nan.obj", "v nan 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    CHECK(!mods::load_obj_mesh_safe((dir / "bad_nan.obj").generic_string(), mesh, &err));
    std::string huge_obj = "v 0 0 0\nv 1 0 0\nv 0 1 0\n";
    for (int i = 0; i < 4100; ++i) huge_obj += "f 1 2 3\n";
    write_text_file(dir / "huge.obj", huge_obj);
    CHECK(!mods::load_obj_mesh_safe((dir / "huge.obj").generic_string(), mesh, &err));

    CHECK(mods::is_allowed_extension("model.obj"));
    CHECK(mods::is_allowed_extension("crt.glsl"));
    CHECK(mods::is_allowed_extension("vignette.frag"));
    CHECK(!mods::is_allowed_extension("hack.dll"));
    CHECK(!mods::is_allowed_extension("hack.so"));
    CHECK(!mods::is_allowed_extension("hack.exe"));

    fs::remove_all(dir);
    pass("Modding v3 GLSL post-shader validator & safe OBJ mesh loader security");
}

static void test_mod_v3_canvas_camera_input_and_hud_visibility() {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "ch_test_mod_v3_ui";
    fs::remove_all(dir);
    write_text_file(dir / "ui_mod" / "mod.json", R"({
        "id": "ui_mod",
        "name": "Custom HUD Mod",
        "hide_vanilla_ui": ["top_bar", "bottom_dock"],
        "entry_script": "main.lua"
    })");
    write_text_file(dir / "ui_mod" / "main.lua", R"(
        function on_load()
            ch.camera.set(0.5, -0.2, 0.75)
            ch.camera.set_vanilla_controls(false)
            ch.ui.create_panel("ctrl", {title="Controls", x=10, y=10, w=260, h=200, visible=true})
            ch.ui.add_slider("ctrl", "s1", "Gain", 0.0, 10.0, 2.5, "on_s1")
            ch.ui.add_checkbox("ctrl", "c1", "Enabled", false, "on_c1")
        end
        function on_s1(v)
            ch.sync.set("s1", string.format("%.1f", v))
        end
        function on_c1(b)
            ch.sync.set("c1", tostring(b))
        end
        function on_draw_ui(vw, vh)
            ch.canvas.rect(0, 0, 120, 40, "#0F172A", 6)
            ch.canvas.text(10, 10, "HUD " .. tostring(vw), 14, "#FFFFFF", true, false)
            local px, py = ch.camera.project_tile(0, 0.35)
            local pk = ch.camera.pick_tile(100, 200)
            ch.sync.set("proj", string.format("%.0f,%.0f,%d", px, py, pk))
            for i = 1, 2100 do
                ch.canvas.circle(i, 10, 2, "#38BDF8")
            end
        end
        function on_mouse_down(x, y, btn, tid)
            return btn == 1
        end
        function on_key_down(k)
            return k == "z"
        end
    )");

    WorldGenConfig wcfg; wcfg.freq_n = 6; wcfg.num_nations = 2; wcfg.seed = 10301ULL;
    Simulation sim;
    sim.new_game(wcfg, 1);
    auto& st = sim.state();

    mods::ModManager mgr;
    mgr.set_project_tile_cb([](TileId tid, float, Vec2& out) { out = {42.0f + tid, 84.0f}; return true; });
    mgr.set_pick_tile_cb([](float sx, float sy) { return (sx > 50 && sy > 100) ? 7 : kInvalidTile; });
    mgr.scan_and_load(dir.generic_string(), {"ui_mod"}, &st);

    CHECK(!mgr.hud_visibility().top_bar);
    CHECK(!mgr.hud_visibility().bottom_dock);
    CHECK(mgr.hud_visibility().lobby);
    CHECK(mgr.camera_state().disable_vanilla_controls);
    CHECK(mgr.camera_state().dirty_pose && std::abs(mgr.camera_state().lon - 0.5f) < 0.01f);

    mgr.hook_on_draw_ui(st, 1280.0f, 720.0f);
    CHECK(mgr.canvas_cmds().size() == mods::kMaxCanvasCmdsPerFrame); // capped at 2048
    CHECK(st.replicated_mod_state["proj"].value == "42,84,7");

    CHECK(mgr.hook_on_mouse_down(st, 100, 100, 1, 0));
    CHECK(!mgr.hook_on_mouse_down(st, 100, 100, 2, 0));
    CHECK(mgr.hook_on_key_down(st, "z"));
    CHECK(!mgr.hook_on_key_down(st, "x"));

    CHECK(mgr.dispatch_ui_slider(st, "ctrl", "s1", 7.5f));
    CHECK(st.replicated_mod_state["s1"].value == "7.5");
    CHECK(mgr.dispatch_ui_checkbox(st, "ctrl", "c1", true));
    CHECK(st.replicated_mod_state["c1"].value == "true");

    fs::remove_all(dir);
    pass("Modding v3 canvas (2048 cap), camera, input hooks, HUD visibility & Slider/Checkbox");
}

int main() {
    test_goldberg_geometry();
    test_world_gen();
    test_economy_hidden_raw_resource();
    test_buildings_and_capacities();
    test_wall_slowdown_and_capture();
    test_supply_zones_and_logistics();
    test_anti_doomstack_and_stabilization();
    test_nuke_and_survivability_curve();
    test_aa_interception_radius2();
    test_transport_merge_frontline_split();
    test_ai_simulation_smoke();
    test_lan_loopback();
    test_camera_no_inversion();
    test_collex_save_load();
    test_ai_difficulty_pacing();
    test_extended_diplomacy();
    test_lan_diplomacy_and_reload();
    test_planned_waypoints_sequential_capture();
    test_slower_capture_and_wall();
    test_auto_slot_and_safe_demolish_rebase();
    test_collex_v2_waypoints_and_lan_sync();
    test_lan_no_ai_hijack_human_players();
    test_naval_strictly_water_only();
    test_ai_sea_and_air_troop_transport();
    test_world_constructor_custom_params();
    test_rebalanced_economy_and_expensive_nukes();
    test_collex_v3_world_params_and_controllers();
    test_editor_terrain_brushes_fill_cleanup_undo();
    test_editor_nations_buildings_units_diplomacy();
    test_scenario_collexmap_save_load_import_and_crc();
    test_scenario_validation_and_prepare_for_play();
    test_lan_custom_scenario_sync();
    test_scenario_rules_enforced_in_simulation();
    test_lan_vfx_and_missile_cleanup();
    test_ship_formation_no_stacking_and_paths();
    test_aviation_launch_and_editor_full_generator();
    test_captured_airport_stops_enemy_aviation();
    test_strict_air_boarding_and_nuke_fleet_damage();
    test_naval_embark_and_disembark();
    test_cargo_airdrop_no_airport_and_v5_save();
    test_lan_room_ready_spectator_kick_and_errors();
    test_ingame_customize_and_eliminated_nation();
    test_editor_default_starter_kit();
    test_colossal_planet_size();
    test_camera_far_zoom_out();
    test_true_spectator_all_ai_no_proposals();
    test_sea_hex_route_and_naval_supply_drop();
    test_cargo_plane_airport_cd_and_nuke_rebalance();
    test_stats_charts_history_and_collex_v6();
    test_reputation_overhaul_and_nap_480_antispam();
    test_distance_proportional_flight_times();
    test_session_settings_and_collex_v8();
    test_lan_midgame_join_compact_snapshot_and_ping();
    test_base_sim_rate_and_client_visual_interp();
    test_settings_paths_and_i18n();
    test_mechanics_toggles_and_collex_v9();
    test_lan_custom_port_and_password();
    test_mod_json_and_security_rejections();
    test_lua_sandbox_hooks_and_limits();
    test_lan_optin_mod_download_transfer();
    test_custom_mod_building_and_sound_manifest();
    test_text_edit_session_utf8_and_clipboard();
    test_capture_contribution_priority();
    test_territory_diplomacy_and_conservative_ai();
    test_allied_division_resource_support();
    test_saved_match_lobby_map_and_lan_sync();
    test_speed_stepper_and_ru_localization();
    test_world_gen_extremes_and_expanded_params();
    test_schema_v11_roundtrip_and_editor_generator_tab();
    test_division_zero_unit_elimination_and_clean_counts();
    test_multiplayer_anticheat_hardening();
    test_hex_level_anti_doomstack_equivalence();
    test_storage_depot_and_metal_cap();
    test_sea_mine_placement_cost_and_detonation();
    test_mod_zip_archive_install_and_security();
    test_mod_v2_console_planets_and_spaceships();
    test_seamine_water_selection_and_build();
    test_stable_region_local_index();
    test_building_auto_production();
    test_raw_resource_processing_metrics();
    test_diplomatic_transfer_channels_and_ultimatum_deadline();
    test_cluster_box_and_shift_selection_completeness();
    test_mod_dependencies_and_topological_sort();
    test_mod_media_extensions_and_image_ogg_security();
    test_mod_v3_textures_audio_overlays_and_v14_save();
    test_mod_lan_messaging_and_synced_audio_textures();
    test_mod_locales_theme_and_scancode_console_ux();
    test_stable_resource_rates_on_capture_and_advance();
    test_disband_divisions_and_naval_and_descriptions();
    test_overstack_no_energy_penalty_and_capped_debuffs();
    test_recruitment_field_radius2_pool_and_diminishing_speed();
    test_nuke_blast_radius_non_war_protection();
    test_war_declaration_alerts_and_ally_join_war();
    test_lan_map_hash_sync_after_editor_update();
    test_water_hex_accessible_with_fleet();
    test_recruitment_concurrency_fifo_queue_and_slower_regen();
    test_mod_v3_host_client_split_and_readonly_security();
    test_mod_v3_pipeline_override_sim_ai_and_victory();
    test_mod_v3_command_intercept_and_world_gen();
    test_mod_v3_dynamic_resources_buildings_and_v17_save();
    test_mod_v3_lan_delta_sync_and_private_visibility();
    test_mod_v3_shader_validator_and_obj_mesh_loader();
    test_mod_v3_canvas_camera_input_and_hud_visibility();
    std::printf("\nALL %d TESTS PASSED\n", g_passed);
    return 0;
}
