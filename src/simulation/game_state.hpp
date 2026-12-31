#pragma once

#include "core/math.hpp"
#include "core/types.hpp"
#include "map_gen/world_gen.hpp"
#include "simulation/diplomacy.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ch {

struct BuildingSlot {
    BuildingType type = BuildingType::None;
    float build_progress = 0.0f; // 0..1
    bool operational = false;
    float prod_timer = 0.0f;     // seconds elapsed toward current unit/warhead
    int queue_count = 0;         // queued divisions/warheads
    int warhead_count = 0;       // stored nuclear warheads (for MissileSilo)
    float aa_cooldown = 0.0f;    // seconds until AntiAir can fire again
    float nuke_cooldown = 0.0f;  // seconds until MissileSilo can launch again
    NationId slot_owner = kNeutralNation; // owner for water-only slots such as SeaMine
    bool auto_produce = false;
    uint8_t auto_unit_type = 0;           // Airport: AirUnitType (0..2); Seaport: NavalUnitType (0..2)
    uint8_t auto_limit = 0;               // 0 = unlimited; Barracks/MilFac: max own divs on hex; Airport/Seaport: 1..5 in slot; Silo: max warheads
    float auto_metal_reserve = 0.0f;      // min Metal kept in SupplyZone before auto-spending
    std::string custom_id;                // identifier for BuildingType::DynamicMod
};

struct CaptureContribution {
    NationId nation = kNeutralNation;
    float amount = 0.0f;
};

struct TileState {
    TileId id = kInvalidTile;
    Vec3 center;
    std::vector<Vec3> corners;
    std::vector<TileId> neighbors;
    bool is_pentagon = false;

    Biome biome = Biome::Water;
    DepositRichness deposit = DepositRichness::Normal;
    float elevation = 0.0f;
    bool is_coastal = false;

    NationId owner = kNeutralNation;
    ZoneId zone_id = 0;
    NationId capturing_nation = kNeutralNation;
    float capture_progress = 0.0f;     // 0..1
    std::vector<CaptureContribution> capture_contributions;
    float stabilization_timer = 0.0f;  // >0 blocks building and keeps tile hatched
    float scorch_timer = 0.0f;         // nuke crater visual decay

    float recruit_pool = kTileRecruitPoolMax; // 0..kTileRecruitPoolMax, shared equally by light & heavy
    uint8_t recruit_queue_light = 0;
    uint8_t recruit_queue_heavy = 0;
    uint8_t recruit_active_type = 0;          // 0 = none, 1 = light, 2 = heavy
    float recruit_timer = 0.0f;

    std::array<BuildingSlot, kMaxBuildingSlots> slots{};

    bool has_operational(BuildingType bt) const {
        for (const auto& s : slots) {
            if (s.type == bt && s.operational) return true;
        }
        return false;
    }

    int count_operational(BuildingType bt) const {
        int c = 0;
        for (const auto& s : slots) {
            if (s.type == bt && s.operational) ++c;
        }
        return c;
    }
};

struct SupplyZone {
    ZoneId id = 0;
    uint16_t local_index = 1; // stable per-nation 1-based region index (capital/mainland is 1)
    NationId nation_id = 0;
    std::vector<TileId> tiles;

    float metal = 0.0f;
    float metal_cap = kBaseMetalCap;
    float energy = 0.0f;
    float energy_cap = kBaseEnergyCap;

    float raw_extracted_rate = 0.0f;   // hidden resource extracted by Mines
    float factory_cap_rate = 0.0f;     // processing capacity of Factories
    float metal_net_rate = 0.0f;       // actual Metal produced/s (after raw & energy efficiency)
    float energy_prod_rate = 0.0f;
    float energy_upkeep_rate = 0.0f;
    float energy_efficiency = 1.0f;    // 0.25..1.0

    float inbound_metal_rate = 0.0f;   // logistics transfer in (+) or out (-)
    float inbound_energy_rate = 0.0f;

    bool is_isolated = false;          // true if nation has >1 disconnected zone
    bool has_airport = false;
    bool has_seaport = false;
};

struct Division {
    DivisionId id = 0;
    NationId owner = 0;
    TileId tile = kInvalidTile;
    float light_count = 0.0f;
    float heavy_count = 0.0f;

    std::vector<TileId> path;          // remaining tiles to visit (front = next)
    std::vector<TileId> waypoints;     // queued offensive/planned target hexes (Shift+RMB)
    TileId next_tile = kInvalidTile;
    float move_progress = 0.0f;        // 0..1 from tile -> next_tile

    DivisionId merge_target_id = 0;    // non-zero when rallying to merge (Ctrl+RMB)
    bool in_combat = false;
    bool is_encircled = false;
    bool embarked = false;             // carried inside TransportPlane / TransportShip
    bool waiting_capture = false;      // holding on tile until 100% primary capture finishes

    static constexpr float kMinAliveUnits = 0.5f;

    float total_count() const { return light_count + heavy_count; }
    float effective_size() const { return light_count + 2.0f * heavy_count; }
    int displayed_light() const {
        return (light_count >= kMinAliveUnits) ? std::max(1, static_cast<int>(std::lround(light_count))) : 0;
    }
    int displayed_heavy() const {
        return (heavy_count >= kMinAliveUnits) ? std::max(1, static_cast<int>(std::lround(heavy_count))) : 0;
    }
    int displayed_total() const { return displayed_light() + displayed_heavy(); }
    bool is_empty() const { return displayed_light() == 0 && displayed_heavy() == 0; }
};

struct RecruitOrder {
    uint32_t id = 0;             // monotonic FIFO order ID
    NationId owner = kNeutralNation;
    TileId tile = kInvalidTile;  // target spawn hex
    bool is_heavy = false;       // false = Light (Barracks), true = Heavy (MilitaryFactory)
    float progress_timer = 0.0f; // seconds elapsed toward build time
    bool active = false;         // true when assigned to a free operational building slot
};

enum class AirState : uint8_t {
    Idle = 0,
    FlyingToTarget = 1,
    Returning = 2,
    LogisticsActive = 3,
    Destroyed = 4
};

struct AirUnit {
    AirUnitId id = 0;
    NationId owner = 0;
    AirUnitType type = AirUnitType::FighterBomber;
    TileId home_tile = kInvalidTile;
    int home_slot = 0;

    AirState state = AirState::Idle;
    TileId target_tile = kInvalidTile;
    TileId dest_airport_tile = kInvalidTile; // for active logistics route
    Vec3 pos_sphere{0, 1, 0};
    float flight_t = 0.0f;
    float cooldown = 0.0f;
    DivisionId embarked_div_id = 0;
    float cargo_metal = 0.0f;
    float cargo_energy = 0.0f;
    std::vector<TileId> route_tiles;
    int last_aa_check_idx = -1;
};

struct NavalUnit {
    NavalUnitId id = 0;
    NationId owner = 0;
    NavalUnitType type = NavalUnitType::Warship;
    TileId home_tile = kInvalidTile;
    int home_slot = 0;

    TileId current_tile = kInvalidTile;
    TileId next_tile = kInvalidTile;
    float move_progress = 0.0f;
    std::vector<TileId> path;

    float hp = 100.0f;
    float max_hp = 100.0f;
    float attack_cd = 0.0f;

    bool logistics_active = false;
    bool logistics_returning = false;
    TileId logistics_dest_port = kInvalidTile;
    DivisionId embarked_div_id = 0;
    TileId disembark_target_tile = kInvalidTile;
    float cargo_metal = 0.0f;
    float cargo_energy = 0.0f;
    TileId supply_drop_tile = kInvalidTile;
    float supply_drop_cooldown = 0.0f;
};

struct NuclearMissile {
    MissileId id = 0;
    NationId owner = 0;
    TileId launch_tile = kInvalidTile;
    TileId target_tile = kInvalidTile;
    std::vector<TileId> path_tiles;
    float progress = 0.0f; // 0..1
    float speed = 0.28f;
    bool intercepted = false;
    int last_aa_check_idx = -1;
};

struct LogisticsBridge {
    NationId owner = 0;
    ZoneId from_zone = 0;
    ZoneId to_zone = 0;
    TileId from_tile = kInvalidTile;
    TileId to_tile = kInvalidTile;
    bool is_sea = false;
    float metal_rate = 0.0f;
    float energy_rate = 0.0f;
    int vehicle_count = 0;
    std::vector<TileId> route_tiles;
};

struct NationMetricPoint {
    NationId nation_id = 0;
    int32_t tile_count = 0;
    float army_power = 0.0f;
    float metal_rate = 0.0f;
    float energy_net = 0.0f;
    float total_metal = 0.0f;
};

struct StatsSample {
    float sim_time = 0.0f;
    std::vector<NationMetricPoint> nations;
};

enum class HistoryCategory : uint8_t {
    War = 0,
    Diplomacy = 1,
    Economy = 2,
    Military = 3
};

struct HistoryEvent {
    float sim_time = 0.0f;
    HistoryCategory category = HistoryCategory::Diplomacy;
    NationId nation_id = 0;
    std::string text;
};

enum class VfxType : uint8_t {
    NukeExplosion = 0,
    AirStrike = 1,
    AATracer = 2,
    NavalShell = 3,
    InterceptFlash = 4,
    CaptureComplete = 5,
    SupplyDrop = 6,
    MineExplosion = 7
};

struct VfxEvent {
    uint32_t id = 0;
    VfxType type = VfxType::AirStrike;
    Vec3 from_pos;
    Vec3 to_pos;
    Color4 color;
    float age = 0.0f;
    float duration = 1.0f;
};

struct Nation {
    NationId id = 0;
    std::string name;
    Color4 color;
    std::string texture_id;    // optional mod texture ID projected onto nation's tiles
    uint8_t texture_mode = 0;  // 0 = per_zone (default), 1 = whole_nation
    ControllerType controller = ControllerType::AI;
    uint32_t controller_peer_id = kPeerAi;
    bool disconnected_human = false;
    bool alive = true;
    bool playable = true;
    AiPersonality ai_personality = AiPersonality::Balanced;
    float start_metal = 95.0f;
    float start_energy = 110.0f;
    float infamy = 0.0f; // 0..100 global threat / aggressive expansion + nuclear stigma
    TileId capital_tile = kInvalidTile;

    bool is_human() const { return controller == ControllerType::Human; }
    bool is_ai_active() const { return controller == ControllerType::AI && !disconnected_human; }

    // Aggregated stats for HUD/Statistics panel
    float total_raw_rate = 0.0f;
    float total_factory_cap = 0.0f;
    float total_metal_rate = 0.0f;
    float total_metal = 0.0f;
    float total_energy = 0.0f;
    float total_energy_prod = 0.0f;
    float total_energy_upkeep = 0.0f;
    int tile_count = 0;
    int zone_count = 0;
    int division_count = 0;
    float total_light = 0.0f;
    float total_heavy = 0.0f;
};

struct ScenarioMeta {
    std::string name = "New Scenario";
    std::string author = "Player";
    std::string description = "Custom CollapseHex map";
    bool is_scenario = false;
};

struct CustomBuildingDef {
    bool active = false;
    std::string id;
    std::string name;
    std::string short_code = "MD";
    std::string desc;
    float metal_cost = 90.0f;
    float build_time = 6.0f;
    float energy_upkeep = 2.0f;
    float energy_prod = 0.0f;
    float raw_output = 0.0f;
    float factory_cap = 0.0f;
    float wall_defense = 0.0f;
    bool requires_coastal = false;
    bool water_only = false;
    Color4 miniature_color{0.35f, 0.48f, 0.62f, 1.0f};
    std::string miniature_shape = "block";
};

struct CustomResourceDef {
    std::string id;
    std::string name;
    std::string short_code = "RS";
    Color4 color{0.95f, 0.65f, 0.12f, 1.0f};
    float start_amount = 0.0f;
    float max_cap = 0.0f; // 0 = unlimited
    float base_rate = 0.0f;
    bool show_in_hud = true;
};

struct DynamicBuildingDef {
    bool active = true;
    std::string id;
    std::string name;
    std::string short_code = "MD";
    std::string desc;
    float metal_cost = 90.0f;
    float build_time = 6.0f;
    float energy_upkeep = 2.0f;
    float energy_prod = 0.0f;
    float raw_output = 0.0f;
    float factory_cap = 0.0f;
    float wall_defense = 0.0f;
    bool requires_coastal = false;
    bool water_only = false;
    Color4 miniature_color{0.35f, 0.48f, 0.62f, 1.0f};
    std::string miniature_shape = "block";
    std::string icon_texture;
    std::unordered_map<std::string, float> resource_costs;
    std::unordered_map<std::string, float> resource_rates;
};

struct ReplicatedModEntry {
    std::string value;
    uint32_t rev = 0;
    NationId visibility_nation = 0; // 0 = public, else only visible to this nation
};

struct DeletedModKey {
    std::string key;
    uint32_t rev = 0;
};

struct ModUnitTypeDef {
    std::string id;
    std::string name;
    std::string short_code = "CU";
    std::string domain = "space"; // "land", "sea", "air", "space"
    float metal_cost = 120.0f;
    float energy_cost = 60.0f;
    float max_hp = 120.0f;
    float speed = 0.45f;
    float attack = 16.0f;
    float attack_range = 0.35f;
    float altitude = 5.5f;
    bool can_travel_planets = false;
    Color4 color{0.15f, 0.39f, 0.92f, 1.0f};
    std::string shape = "ship"; // "ship", "diamond", "ring", "hex"
    std::string mod_id;
};

struct CustomUnit {
    uint32_t id = 0;
    std::string type_id;
    NationId owner = kNeutralNation;
    std::string planet_id = "home";
    TileId tile = kInvalidTile;
    TileId target_tile = kInvalidTile;
    Vec3 pos_sphere{0.0f, 1.0f, 0.0f};
    float move_t = 0.0f;
    float hp = 100.0f;
    float max_hp = 100.0f;
    float attack_cd = 0.0f;
    float cargo_metal = 0.0f;
    float cargo_energy = 0.0f;
    float cargo_light = 0.0f;
    float cargo_heavy = 0.0f;
    std::string custom_tag;
};

struct PlanetLayer {
    std::string id;
    std::string name;
    std::string description;
    Color4 atmosphere_tint{0.55f, 0.78f, 1.0f, 1.0f};
    Color4 surface_tint{1.0f, 1.0f, 1.0f, 1.0f};
    WorldGenConfig gen_cfg;
    std::vector<TileState> tiles;
    std::vector<SupplyZone> zones;
    std::vector<Division> divisions;
    std::vector<AirUnit> air_units;
    std::vector<NavalUnit> naval_units;
    std::vector<NuclearMissile> missiles;
    std::vector<LogisticsBridge> logistics_bridges;
    float avg_tile_radius = 0.1f;
    int freq_n = 8;
};

struct InterplanetaryTransit {
    uint32_t id = 0;
    std::string from_planet;
    std::string to_planet;
    NationId owner = kNeutralNation;
    std::string unit_type_id;
    std::string label;
    float light_count = 0.0f;
    float heavy_count = 0.0f;
    float cargo_metal = 0.0f;
    float cargo_energy = 0.0f;
    TileId target_tile = kInvalidTile;
    float elapsed = 0.0f;
    float duration = 12.0f;
};

struct CustomVfxInstance {
    std::string effect_id;
    Vec3 from_pos;
    Vec3 to_pos;
    Color4 color{0.95f, 0.55f, 0.20f, 1.0f};
    float radius = 0.08f;
    float age = 0.0f;
    float duration = 1.2f;
    bool ring = true;
    bool beam = false;
};

struct ScenarioRules {
    float economy_output_mult = 1.0f;         // 0.5..2.0
    float economy_cost_mult = 1.0f;           // 0.5..2.0
    float capture_speed_mult = 1.0f;          // 0.4..2.5
    float ai_speed_mult = 1.0f;               // 0.4..2.0
    bool nukes_enabled = true;                // legacy v4-v8 field (mapped on load)

    // Extended session settings (schema v8+)
    uint16_t disabled_buildings_mask = 0;     // bit (1u << static_cast<int>(BuildingType))
    uint32_t disabled_mechanics_mask = 0;     // bitmask of MechanicFlag (schema v9)
    float doomstack_penalty_mult = 1.0f;      // 0.0..2.5
    float energy_deficit_penalty_mult = 1.0f; // 0.0..2.0
    float air_flight_duration_mult = 1.0f;    // 0.25..3.0
    float air_cooldown_mult = 1.0f;           // 0.25..3.0
    float stabilization_cd_mult = 1.0f;       // 0.0..3.0
    float wall_defense_mult = 1.0f;           // 0.25..2.5
    float nap_duration_sec = kNapDuration;    // 60..900
    float match_time_limit_sec = 0.0f;        // 0 = unlimited, else 600..7200

    bool is_building_disabled(BuildingType bt) const {
        if (bt == BuildingType::None || static_cast<int>(bt) >= kBuildingTypeCount) return false;
        return (disabled_buildings_mask & (1u << static_cast<int>(bt))) != 0;
    }

    void set_building_disabled(BuildingType bt, bool disabled) {
        if (bt == BuildingType::None || static_cast<int>(bt) >= kBuildingTypeCount) return;
        uint16_t bit = static_cast<uint16_t>(1u << static_cast<int>(bt));
        if (disabled) disabled_buildings_mask |= bit;
        else disabled_buildings_mask &= static_cast<uint16_t>(~bit);
    }

    bool is_mechanic_disabled(MechanicFlag flag) const {
        return (disabled_mechanics_mask & static_cast<uint32_t>(flag)) != 0;
    }

    void set_mechanic_disabled(MechanicFlag flag, bool disabled) {
        uint32_t bit = static_cast<uint32_t>(flag);
        if (disabled) disabled_mechanics_mask |= bit;
        else disabled_mechanics_mask &= ~bit;
    }

    bool is_air_type_disabled(AirUnitType t) const {
        switch (t) {
            case AirUnitType::FighterBomber:  return is_mechanic_disabled(MechanicFlag::DisableFighters);
            case AirUnitType::CargoPlane:     return is_mechanic_disabled(MechanicFlag::DisableCargoPlanes);
            case AirUnitType::TransportPlane: return is_mechanic_disabled(MechanicFlag::DisableTransportPlanes);
        }
        return false;
    }

    bool is_naval_type_disabled(NavalUnitType t) const {
        switch (t) {
            case NavalUnitType::Warship:       return is_mechanic_disabled(MechanicFlag::DisableWarships);
            case NavalUnitType::CargoShip:     return is_mechanic_disabled(MechanicFlag::DisableCargoShips);
            case NavalUnitType::TransportShip: return is_mechanic_disabled(MechanicFlag::DisableTransportShips);
        }
        return false;
    }

    bool nuke_launch_allowed() const {
        return !is_mechanic_disabled(MechanicFlag::DisableNukeLaunch);
    }

    void reset_defaults() {
        *this = ScenarioRules{};
    }

    bool is_default() const {
        return disabled_buildings_mask == 0 &&
               disabled_mechanics_mask == 0 &&
               nukes_enabled &&
               std::abs(economy_output_mult - 1.0f) < 0.005f &&
               std::abs(economy_cost_mult - 1.0f) < 0.005f &&
               std::abs(capture_speed_mult - 1.0f) < 0.005f &&
               std::abs(ai_speed_mult - 1.0f) < 0.005f &&
               std::abs(doomstack_penalty_mult - 1.0f) < 0.005f &&
               std::abs(energy_deficit_penalty_mult - 1.0f) < 0.005f &&
               std::abs(air_flight_duration_mult - 1.0f) < 0.005f &&
               std::abs(air_cooldown_mult - 1.0f) < 0.005f &&
               std::abs(stabilization_cd_mult - 1.0f) < 0.005f &&
               std::abs(wall_defense_mult - 1.0f) < 0.005f &&
               std::abs(nap_duration_sec - kNapDuration) < 0.5f &&
               match_time_limit_sec < 1.0f;
    }
};

struct GameState {
    uint64_t seed = 0;
    std::string seed_text = "20261225";
    int freq_n = 8;
    float water_fraction = 0.46f;
    float highland_fraction = 0.18f;
    float neutral_fraction = 0.45f;
    float continent_scale = 1.0f;
    float polar_ocean_bias = 0.14f;
    float deposit_richness_bias = 1.0f;
    EconomyRichness economy_richness = EconomyRichness::Normal;
    ScenarioMeta scenario_meta;
    ScenarioRules rules;
    float sim_time = 0.0f;
    uint64_t tick_count = 0;
    AiDifficulty difficulty = AiDifficulty::Medium;
    float avg_tile_radius = 0.1f;
    bool game_over = false;
    NationId winner_id = kNeutralNation;
    // Transient LAN snapshot sync for client smoothness & clock parity
    uint8_t host_sim_speed = 1;
    bool host_paused = false;

    float effective_metal_cost(float base_cost) const {
        return std::round(base_cost *
                          get_economy_richness_def(economy_richness).cost_mult *
                          clamp_val(rules.economy_cost_mult, 0.25f, 4.0f));
    }

    DiplomacyState diplomacy;

    std::vector<TileState> tiles;
    std::vector<Nation> nations;
    std::vector<SupplyZone> zones;
    std::vector<Division> divisions;
    std::vector<RecruitOrder> recruit_orders;
    uint32_t next_recruit_order_id = 1;
    std::vector<AirUnit> air_units;
    std::vector<NavalUnit> naval_units;
    std::vector<NuclearMissile> missiles;
    std::vector<LogisticsBridge> logistics_bridges;
    struct ModVfxRuntimeDef {
        std::string id;
        Color4 color{0.95f, 0.55f, 0.20f, 1.0f};
        float radius = 0.08f;
        float duration = 1.2f;
        bool ring = true;
        bool beam = false;
    };

    std::array<CustomBuildingDef, 6> custom_buildings{};
    std::array<CustomBuildingDef, kBuildingTypeCount> vanilla_building_overrides{};
    std::vector<DynamicBuildingDef> dynamic_buildings;
    std::vector<CustomResourceDef> custom_resource_defs;
    std::unordered_map<NationId, std::unordered_map<std::string, float>> nation_custom_resources;
    uint32_t disabled_sim_systems = 0;
    std::unordered_map<TileId, std::unordered_map<std::string, std::string>> tile_mod_data;
    std::unordered_map<NationId, std::unordered_map<std::string, std::string>> nation_mod_data;
    std::unordered_map<std::string, ReplicatedModEntry> replicated_mod_state;
    std::vector<DeletedModKey> replicated_deleted_keys;
    uint32_t replicated_state_rev = 0;
    uint32_t tile_nation_data_rev = 0;
    bool mod_pause_req_dirty = false;
    bool mod_pause_req = false;
    int mod_speed_req = 0;
    std::vector<ModVfxRuntimeDef> mod_vfx_defs;
    std::vector<CustomVfxInstance> custom_vfx;
    std::vector<std::string> pending_sound_cues;

    DynamicBuildingDef* find_dynamic_building(const std::string& id) {
        for (auto& b : dynamic_buildings) {
            if (b.id == id) return &b;
        }
        return nullptr;
    }
    const DynamicBuildingDef* find_dynamic_building(const std::string& id) const {
        for (const auto& b : dynamic_buildings) {
            if (b.id == id) return &b;
        }
        return nullptr;
    }
    bool register_dynamic_building(const DynamicBuildingDef& def) {
        if (def.id.empty()) return false;
        if (auto* existing = find_dynamic_building(def.id)) {
            *existing = def;
            existing->active = true;
            return true;
        }
        if (dynamic_buildings.size() >= 64) return false;
        DynamicBuildingDef cp = def;
        cp.active = true;
        dynamic_buildings.push_back(std::move(cp));
        return true;
    }

    CustomResourceDef* find_custom_resource(const std::string& id) {
        for (auto& r : custom_resource_defs) {
            if (r.id == id) return &r;
        }
        return nullptr;
    }
    const CustomResourceDef* find_custom_resource(const std::string& id) const {
        for (const auto& r : custom_resource_defs) {
            if (r.id == id) return &r;
        }
        return nullptr;
    }
    bool register_custom_resource(const CustomResourceDef& def) {
        if (def.id.empty()) return false;
        if (auto* existing = find_custom_resource(def.id)) {
            *existing = def;
            return true;
        }
        if (custom_resource_defs.size() >= 32) return false;
        custom_resource_defs.push_back(def);
        return true;
    }

    float get_nation_resource(NationId nid, const std::string& id) const {
        auto nit = nation_custom_resources.find(nid);
        if (nit == nation_custom_resources.end()) return 0.0f;
        auto rit = nit->second.find(id);
        return (rit != nit->second.end()) ? rit->second : 0.0f;
    }
    void set_nation_resource(NationId nid, const std::string& id, float val) {
        if (!std::isfinite(val)) return;
        float clamped = std::max(0.0f, val);
        if (const auto* def = find_custom_resource(id); def && def->max_cap > 0.0f) {
            clamped = std::min(clamped, def->max_cap);
        }
        nation_custom_resources[nid][id] = clamped;
    }
    void add_nation_resource(NationId nid, const std::string& id, float delta) {
        if (!std::isfinite(delta)) return;
        set_nation_resource(nid, id, get_nation_resource(nid, id) + delta);
    }

    bool set_replicated_mod_value(const std::string& key, const std::string& val, NationId visibility_nation = 0) {
        if (key.empty() || key.size() > 96 || val.size() > 2048) return false;
        auto it = replicated_mod_state.find(key);
        if (it == replicated_mod_state.end() && replicated_mod_state.size() >= 1024) return false;
        ++replicated_state_rev;
        replicated_mod_state[key] = ReplicatedModEntry{val, replicated_state_rev, visibility_nation};
        return true;
    }
    bool erase_replicated_mod_value(const std::string& key) {
        auto it = replicated_mod_state.find(key);
        if (it == replicated_mod_state.end()) return false;
        replicated_mod_state.erase(it);
        ++replicated_state_rev;
        if (replicated_deleted_keys.size() >= 512) {
            replicated_deleted_keys.erase(replicated_deleted_keys.begin());
        }
        replicated_deleted_keys.push_back(DeletedModKey{key, replicated_state_rev});
        return true;
    }

    std::string get_slot_display_name(const BuildingSlot& sl) const {
        if (is_dynamic_building(sl.type)) {
            if (const auto* def = find_dynamic_building(sl.custom_id)) return def->name;
            return sl.custom_id.empty() ? std::string("Mod Building") : sl.custom_id;
        }
        return get_building_display_name(sl.type);
    }
    std::string get_slot_short_code(const BuildingSlot& sl) const {
        if (is_dynamic_building(sl.type)) {
            if (const auto* def = find_dynamic_building(sl.custom_id)) return def->short_code;
            return "MD";
        }
        return get_building_short_code(sl.type);
    }
    std::string get_slot_desc(const BuildingSlot& sl) const {
        if (is_dynamic_building(sl.type)) {
            if (const auto* def = find_dynamic_building(sl.custom_id)) return def->desc;
            return "Dynamic building added by a mod";
        }
        return get_building_desc(sl.type);
    }
    float get_slot_energy_upkeep(const BuildingSlot& sl) const {
        if (is_dynamic_building(sl.type)) {
            if (const auto* def = find_dynamic_building(sl.custom_id)) return def->energy_upkeep;
            return 0.0f;
        }
        return get_building_energy_upkeep(sl.type);
    }

    bool is_building_available(BuildingType bt) const {
        if (bt == BuildingType::None) return false;
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            return idx >= 0 && idx < 6 && custom_buildings[static_cast<size_t>(idx)].active;
        }
        if (is_dynamic_building(bt)) return !dynamic_buildings.empty();
        return static_cast<int>(bt) < kBuildingTypeCount && !rules.is_building_disabled(bt);
    }

    float get_building_metal_cost(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            return (idx >= 0 && idx < 6) ? custom_buildings[static_cast<size_t>(idx)].metal_cost : 90.0f;
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].metal_cost;
        }
        return get_building_def(bt).metal_cost;
    }

    float get_building_build_time(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            return (idx >= 0 && idx < 6) ? custom_buildings[static_cast<size_t>(idx)].build_time : 6.0f;
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].build_time;
        }
        return get_building_def(bt).build_time;
    }

    float get_building_energy_upkeep(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            return (idx >= 0 && idx < 6) ? custom_buildings[static_cast<size_t>(idx)].energy_upkeep : 2.0f;
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].energy_upkeep;
        }
        return get_building_def(bt).energy_upkeep;
    }

    bool get_building_requires_coastal(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            return (idx >= 0 && idx < 6) ? custom_buildings[static_cast<size_t>(idx)].requires_coastal : false;
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].requires_coastal;
        }
        return get_building_def(bt).requires_coastal;
    }

    bool get_building_water_only(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            return (idx >= 0 && idx < 6) ? custom_buildings[static_cast<size_t>(idx)].water_only : false;
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].water_only;
        }
        return get_building_def(bt).water_only;
    }

    bool is_water_adjacent_to_nation(TileId water_tile, NationId nid) const {
        if (nid == kNeutralNation || water_tile < 0 || water_tile >= static_cast<TileId>(tiles.size())) return false;
        const TileState& wt = tiles[water_tile];
        if (wt.biome != Biome::Water) return false;
        for (TileId nb : wt.neighbors) {
            if (nb >= 0 && nb < static_cast<TileId>(tiles.size()) &&
                tiles[nb].biome != Biome::Water && tiles[nb].owner == nid) {
                return true;
            }
        }
        return false;
    }

    SupplyZone* find_adjacent_owned_zone(TileId water_tile, NationId nid) {
        if (nid == kNeutralNation || water_tile < 0 || water_tile >= static_cast<TileId>(tiles.size())) return nullptr;
        SupplyZone* best = nullptr;
        for (TileId nb : tiles[water_tile].neighbors) {
            if (nb < 0 || nb >= static_cast<TileId>(tiles.size())) continue;
            const TileState& lt = tiles[nb];
            if (lt.biome == Biome::Water || lt.owner != nid) continue;
            if (auto* z = find_zone(lt.zone_id)) {
                if (!best || z->metal + z->energy * 0.5f > best->metal + best->energy * 0.5f) {
                    best = z;
                }
            }
        }
        return best;
    }

    const SupplyZone* find_adjacent_owned_zone(TileId water_tile, NationId nid) const {
        if (nid == kNeutralNation || water_tile < 0 || water_tile >= static_cast<TileId>(tiles.size())) return nullptr;
        const SupplyZone* best = nullptr;
        for (TileId nb : tiles[water_tile].neighbors) {
            if (nb < 0 || nb >= static_cast<TileId>(tiles.size())) continue;
            const TileState& lt = tiles[nb];
            if (lt.biome == Biome::Water || lt.owner != nid) continue;
            if (const auto* z = find_zone(lt.zone_id)) {
                if (!best || z->metal + z->energy * 0.5f > best->metal + best->energy * 0.5f) {
                    best = z;
                }
            }
        }
        return best;
    }

    std::string active_planet_id = "home";
    std::string active_planet_name = "Homeworld";
    Color4 active_planet_surface_tint{1.0f, 1.0f, 1.0f, 1.0f};
    Color4 active_planet_atmo_tint{0.55f, 0.78f, 1.0f, 1.0f};
    std::vector<PlanetLayer> extra_planets;
    std::vector<InterplanetaryTransit> transits;
    std::vector<ModUnitTypeDef> mod_unit_types;
    std::vector<CustomUnit> custom_units;
    std::unordered_map<std::string, std::string> mod_storage;
    uint32_t next_custom_unit_id = 1;
    uint32_t next_transit_id = 1;
    bool planet_mesh_dirty = false;

    const ModUnitTypeDef* find_unit_type(const std::string& id) const {
        for (const auto& def : mod_unit_types) {
            if (def.id == id) return &def;
        }
        return nullptr;
    }

    CustomUnit* find_custom_unit(uint32_t id) {
        for (auto& u : custom_units) {
            if (u.id == id) return &u;
        }
        return nullptr;
    }

    const CustomUnit* find_custom_unit(uint32_t id) const {
        for (const auto& u : custom_units) {
            if (u.id == id) return &u;
        }
        return nullptr;
    }

    bool switch_active_planet(const std::string& target_id) {
        if (target_id == active_planet_id) return true;
        for (auto& pl : extra_planets) {
            if (pl.id != target_id) continue;
            std::swap(active_planet_id, pl.id);
            std::swap(active_planet_name, pl.name);
            std::swap(active_planet_surface_tint, pl.surface_tint);
            std::swap(active_planet_atmo_tint, pl.atmosphere_tint);
            std::swap(tiles, pl.tiles);
            std::swap(zones, pl.zones);
            std::swap(divisions, pl.divisions);
            std::swap(air_units, pl.air_units);
            std::swap(naval_units, pl.naval_units);
            std::swap(missiles, pl.missiles);
            std::swap(logistics_bridges, pl.logistics_bridges);
            std::swap(freq_n, pl.freq_n);
            std::swap(avg_tile_radius, pl.avg_tile_radius);
            planet_mesh_dirty = true;
            return true;
        }
        return false;
    }

    std::string get_building_display_name(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            if (idx >= 0 && idx < 6 && custom_buildings[static_cast<size_t>(idx)].active) {
                return custom_buildings[static_cast<size_t>(idx)].name;
            }
            return "Mod Building";
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active &&
            !vanilla_building_overrides[static_cast<size_t>(vi)].name.empty()) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].name;
        }
        return building_name_tr(bt);
    }

    std::string get_building_short_code(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            if (idx >= 0 && idx < 6 && custom_buildings[static_cast<size_t>(idx)].active) {
                return custom_buildings[static_cast<size_t>(idx)].short_code;
            }
            return "MD";
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active &&
            !vanilla_building_overrides[static_cast<size_t>(vi)].short_code.empty()) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].short_code;
        }
        return building_short_tr(bt);
    }

    std::string get_building_desc(BuildingType bt) const {
        if (is_custom_building(bt)) {
            int idx = custom_building_index(bt);
            if (idx >= 0 && idx < 6 && custom_buildings[static_cast<size_t>(idx)].active) {
                return custom_buildings[static_cast<size_t>(idx)].desc;
            }
            return "Custom building added by a mod";
        }
        int vi = static_cast<int>(bt);
        if (vi >= 0 && vi < kBuildingTypeCount && vanilla_building_overrides[static_cast<size_t>(vi)].active &&
            !vanilla_building_overrides[static_cast<size_t>(vi)].desc.empty()) {
            return vanilla_building_overrides[static_cast<size_t>(vi)].desc;
        }
        return building_desc_tr(bt);
    }

    void push_sound_cue(const std::string& cue, float gain = 1.0f) {
        if (cue.empty()) return;
        if (pending_sound_cues.size() < 32) pending_sound_cues.push_back(cue);
        SoundEvent ev;
        ev.seq = next_sound_seq++;
        ev.cue = cue;
        ev.gain = clamp_val(gain, 0.0f, 2.0f);
        recent_sound_events.push_back(std::move(ev));
        if (recent_sound_events.size() > 16) {
            recent_sound_events.erase(recent_sound_events.begin(),
                                      recent_sound_events.begin() + static_cast<ptrdiff_t>(recent_sound_events.size() - 16));
        }
    }

    void start_loop_sound(const std::string& cue, float gain = 1.0f) {
        if (cue.empty()) return;
        float g = clamp_val(gain, 0.0f, 2.0f);
        for (auto& ls : active_loop_sounds) {
            if (ls.cue == cue) { ls.gain = g; return; }
        }
        if (active_loop_sounds.size() >= 16) active_loop_sounds.erase(active_loop_sounds.begin());
        active_loop_sounds.push_back({cue, g});
    }

    void stop_sound_cue(const std::string& cue) {
        if (cue.empty()) {
            active_loop_sounds.clear();
            return;
        }
        active_loop_sounds.erase(
            std::remove_if(active_loop_sounds.begin(), active_loop_sounds.end(),
                           [&](const ActiveLoopSound& ls) { return ls.cue == cue; }),
            active_loop_sounds.end());
    }

    void push_custom_vfx(const std::string& fx_id, const Vec3& from, const Vec3& to) {
        if (custom_vfx.size() >= 64) {
            custom_vfx.erase(custom_vfx.begin());
        }
        CustomVfxInstance inst;
        inst.effect_id = fx_id;
        inst.from_pos = from;
        inst.to_pos = to;
        for (const auto& def : mod_vfx_defs) {
            if (def.id == fx_id) {
                inst.color = def.color;
                inst.radius = def.radius;
                inst.duration = def.duration;
                inst.ring = def.ring;
                inst.beam = def.beam;
                break;
            }
        }
        if ((from - to).len_sq() > 1e-5f) inst.beam = true;
        custom_vfx.push_back(std::move(inst));
    }

    struct SoundEvent {
        uint32_t seq = 0;
        std::string cue;
        float gain = 1.0f;
    };
    struct ActiveLoopSound {
        std::string cue;
        float gain = 1.0f;
    };
    struct ModTileOverlay {
        Color4 tint{0.0f, 0.0f, 0.0f, 0.0f};
        std::string label;
    };
    struct ModMapLine {
        TileId from = kInvalidTile;
        TileId to = kInvalidTile;
        Color4 color{0.2f, 0.7f, 1.0f, 0.9f};
        float height = 1.0f;
        bool dashed = true;
    };
    struct PendingNukeEvent {
        TileId target = kInvalidTile;
        NationId attacker = 0;
    };

    std::vector<VfxEvent> vfx_events;
    uint32_t next_sound_seq = 1;
    std::vector<SoundEvent> recent_sound_events;
    std::vector<ActiveLoopSound> active_loop_sounds;
    uint32_t nation_tex_revision = 0;
    std::unordered_map<std::string, std::string> shared_mod_storage;
    uint32_t shared_storage_rev = 0;
    std::unordered_map<TileId, ModTileOverlay> mod_tile_overlays;
    std::vector<ModMapLine> mod_map_lines;
    std::vector<PendingNukeEvent> pending_nuke_events;

    float next_stats_sample_time = 0.0f;
    std::vector<StatsSample> stats_history;
    std::vector<HistoryEvent> action_history;

    ZoneId next_zone_id = 1;
    DivisionId next_div_id = 1;
    AirUnitId next_air_id = 1;
    NavalUnitId next_naval_id = 1;
    MissileId next_missile_id = 1;
    uint32_t next_vfx_id = 1;

    // Deterministic RNG inside GameState for combat/AA/nuke rolls
    Rng rng{0x123456789ABCDEFULL};

    Nation* find_nation(NationId id) {
        for (auto& n : nations) if (n.id == id) return &n;
        return nullptr;
    }
    const Nation* find_nation(NationId id) const {
        for (const auto& n : nations) if (n.id == id) return &n;
        return nullptr;
    }
    SupplyZone* find_zone(ZoneId id) {
        for (auto& z : zones) if (z.id == id) return &z;
        return nullptr;
    }
    SupplyZone* richest_zone(NationId nid) {
        SupplyZone* best = nullptr;
        for (auto& z : zones) {
            if (z.nation_id != nid) continue;
            if (!best || z.metal + z.energy * 0.5f > best->metal + best->energy * 0.5f) {
                best = &z;
            }
        }
        return best;
    }
    const SupplyZone* find_zone(ZoneId id) const {
        for (const auto& z : zones) if (z.id == id) return &z;
        return nullptr;
    }
    SupplyZone* find_division_supply_zone(const Division& d) {
        if (d.tile < 0 || d.tile >= static_cast<TileId>(tiles.size())) return nullptr;
        const TileState& t = tiles[d.tile];
        if (t.owner == d.owner ||
            (t.owner != kNeutralNation && diplomacy.supplies_ally(t.owner, d.owner))) {
            return find_zone(t.zone_id);
        }
        return nullptr;
    }
    const SupplyZone* find_division_supply_zone(const Division& d) const {
        if (d.tile < 0 || d.tile >= static_cast<TileId>(tiles.size())) return nullptr;
        const TileState& t = tiles[d.tile];
        if (t.owner == d.owner ||
            (t.owner != kNeutralNation && diplomacy.supplies_ally(t.owner, d.owner))) {
            return find_zone(t.zone_id);
        }
        return nullptr;
    }
    Division* find_division(DivisionId id) {
        for (auto& d : divisions) if (d.id == id) return &d;
        return nullptr;
    }
    const Division* find_division(DivisionId id) const {
        for (const auto& d : divisions) if (d.id == id) return &d;
        return nullptr;
    }
    AirUnit* find_air(AirUnitId id) {
        for (auto& a : air_units) if (a.id == id) return &a;
        return nullptr;
    }
    const AirUnit* find_air(AirUnitId id) const {
        for (const auto& a : air_units) if (a.id == id) return &a;
        return nullptr;
    }
    NavalUnit* find_naval(NavalUnitId id) {
        for (auto& s : naval_units) if (s.id == id) return &s;
        return nullptr;
    }
    const NavalUnit* find_naval(NavalUnitId id) const {
        for (const auto& s : naval_units) if (s.id == id) return &s;
        return nullptr;
    }

    int count_air_at_slot(TileId tile, int slot) const {
        int c = 0;
        for (const auto& a : air_units) {
            if (a.state != AirState::Destroyed && a.home_tile == tile && a.home_slot == slot) ++c;
        }
        return c;
    }

    int count_naval_at_slot(TileId tile, int slot) const {
        int c = 0;
        for (const auto& s : naval_units) {
            if (s.hp > 0.0f && s.home_tile == tile && s.home_slot == slot) ++c;
        }
        return c;
    }

    void push_vfx(VfxType type, const Vec3& from, const Vec3& to, const Color4& color, float duration) {
        VfxEvent ev;
        ev.id = next_vfx_id++;
        ev.type = type;
        ev.from_pos = from;
        ev.to_pos = to;
        ev.color = color;
        ev.age = 0.0f;
        ev.duration = duration;
        vfx_events.push_back(ev);
        if (vfx_events.size() > 160) {
            vfx_events.erase(vfx_events.begin(), vfx_events.begin() + 40);
        }
    }

    void push_history(HistoryCategory cat, NationId nid, const std::string& text) {
        if (text.empty()) return;
        action_history.push_back({sim_time, cat, nid, text});
        if (action_history.size() > 150) {
            action_history.erase(action_history.begin(),
                                 action_history.begin() + static_cast<ptrdiff_t>(action_history.size() - 150));
        }
    }

    void record_stats_sample() {
        StatsSample sample;
        sample.sim_time = sim_time;
        sample.nations.reserve(nations.size());
        for (const auto& n : nations) {
            NationMetricPoint pt;
            pt.nation_id = n.id;
            pt.tile_count = n.tile_count;
            pt.army_power = n.total_light + 2.0f * n.total_heavy;
            pt.metal_rate = n.total_metal_rate;
            pt.energy_net = n.total_energy_prod - n.total_energy_upkeep;
            pt.total_metal = n.total_metal;
            sample.nations.push_back(pt);
        }
        stats_history.push_back(std::move(sample));
        if (stats_history.size() >= 180) {
            std::vector<StatsSample> thinned;
            thinned.reserve(stats_history.size());
            const size_t keep_old = 120;
            for (size_t i = 0; i < keep_old && i < stats_history.size(); i += 2) {
                thinned.push_back(std::move(stats_history[i]));
            }
            for (size_t i = keep_old; i < stats_history.size(); ++i) {
                thinned.push_back(std::move(stats_history[i]));
            }
            stats_history.swap(thinned);
        }
    }

    // Clamp sub-unit/non-finite counts to zero, detach dead embarked refs, and erase empty divisions.
    void sanitize_divisions() {
        std::vector<DivisionId> dead_ids;
        for (auto& d : divisions) {
            if (!std::isfinite(d.light_count) || d.light_count < Division::kMinAliveUnits) {
                d.light_count = 0.0f;
            }
            if (!std::isfinite(d.heavy_count) || d.heavy_count < Division::kMinAliveUnits) {
                d.heavy_count = 0.0f;
            }
            if (d.is_empty()) {
                dead_ids.push_back(d.id);
            }
        }
        if (dead_ids.empty()) return;
        for (auto& a : air_units) {
            if (a.embarked_div_id == 0) continue;
            for (DivisionId dead : dead_ids) {
                if (a.embarked_div_id == dead) { a.embarked_div_id = 0; break; }
            }
        }
        for (auto& sh : naval_units) {
            if (sh.embarked_div_id == 0) continue;
            for (DivisionId dead : dead_ids) {
                if (sh.embarked_div_id == dead) { sh.embarked_div_id = 0; break; }
            }
        }
        size_t w = 0;
        for (size_t i = 0; i < divisions.size(); ++i) {
            if (!divisions[i].is_empty()) {
                if (w != i) divisions[w] = std::move(divisions[i]);
                ++w;
            }
        }
        divisions.resize(w);
    }
};

} // namespace ch
