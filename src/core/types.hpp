#pragma once

#include "core/i18n.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace ch {

using TileId = int32_t;
using NationId = uint16_t; // 0 = neutral
using ZoneId = uint32_t;
using DivisionId = uint32_t;
using AirUnitId = uint32_t;
using NavalUnitId = uint32_t;
using MissileId = uint32_t;

constexpr TileId kInvalidTile = -1;
constexpr NationId kNeutralNation = 0;

enum class Biome : uint8_t {
    Water = 0,
    Plains = 1,
    Highlands = 2
};

enum class BuildingType : uint8_t {
    None = 0,
    Mine = 1,
    Factory = 2,
    Reactor = 3,
    MilitaryFactory = 4,
    Barracks = 5,
    Wall = 6,
    Airport = 7,
    Seaport = 8,
    MissileSilo = 9,
    AntiAir = 10,
    StorageDepot = 11,
    SeaMine = 12,
    Custom1 = 13,
    Custom2 = 14,
    Custom3 = 15,
    Custom4 = 16,
    Custom5 = 17,
    Custom6 = 18,
    DynamicMod = 19
};

constexpr int kBuildingTypeCount = 13;
constexpr int kMaxBuildingTypes = 20;

inline bool is_custom_building(BuildingType bt) {
    int v = static_cast<int>(bt);
    return v >= static_cast<int>(BuildingType::Custom1) && v <= static_cast<int>(BuildingType::Custom6);
}

inline bool is_dynamic_building(BuildingType bt) {
    return bt == BuildingType::DynamicMod;
}

inline int custom_building_index(BuildingType bt) {
    return static_cast<int>(bt) - static_cast<int>(BuildingType::Custom1);
}

enum SimSystemFlag : uint32_t {
    SimSys_None        = 0u,
    SimSys_Economy     = 1u << 0,
    SimSys_Production  = 1u << 1,
    SimSys_Divisions   = 1u << 2,
    SimSys_Combat      = 1u << 3,
    SimSys_Logistics   = 1u << 4,
    SimSys_AirMissiles = 1u << 5,
    SimSys_Naval       = 1u << 6,
    SimSys_Diplomacy   = 1u << 7,
    SimSys_AI          = 1u << 8,
    SimSys_Victory     = 1u << 9,
    SimSys_Recruitment = 1u << 10,
    SimSys_All         = 0x7FFu
};

inline uint32_t parse_sim_system_flag(const std::string& name) {
    if (name == "economy") return SimSys_Economy;
    if (name == "production") return SimSys_Production;
    if (name == "divisions") return SimSys_Divisions;
    if (name == "combat") return SimSys_Combat;
    if (name == "logistics") return SimSys_Logistics;
    if (name == "air_missiles" || name == "air" || name == "missiles") return SimSys_AirMissiles;
    if (name == "naval") return SimSys_Naval;
    if (name == "diplomacy") return SimSys_Diplomacy;
    if (name == "ai") return SimSys_AI;
    if (name == "victory") return SimSys_Victory;
    if (name == "recruitment") return SimSys_Recruitment;
    if (name == "all") return SimSys_All;
    return SimSys_None;
}

enum class MechanicFlag : uint32_t {
    DisableLightDivisions  = 1u << 0,
    DisableHeavyDivisions  = 1u << 1,
    DisableFighters        = 1u << 2,
    DisableCargoPlanes     = 1u << 3,
    DisableTransportPlanes = 1u << 4,
    DisableWarships        = 1u << 5,
    DisableCargoShips      = 1u << 6,
    DisableTransportShips  = 1u << 7,
    DisableNukeLaunch      = 1u << 8,
    DisableSupplyDrops     = 1u << 9,
    DisableDiplomacy       = 1u << 10,
    DisableEncirclement    = 1u << 11,
};

constexpr uint32_t kMechanicFlagCount = 12;

enum class AirUnitType : uint8_t {
    FighterBomber = 0,
    CargoPlane = 1,
    TransportPlane = 2
};

enum class NavalUnitType : uint8_t {
    Warship = 0,
    CargoShip = 1,
    TransportShip = 2
};

enum class DepositRichness : uint8_t {
    Poor = 0,
    Normal = 1,
    Rich = 2,
    SuperRich = 3
};

inline float deposit_richness_mult(DepositRichness d) {
    switch (d) {
        case DepositRichness::Poor:      return 0.55f;
        case DepositRichness::Normal:    return 1.00f;
        case DepositRichness::Rich:      return 1.65f;
        case DepositRichness::SuperRich: return 2.50f;
    }
    return 1.0f;
}

inline const char* deposit_richness_name(DepositRichness d) {
    switch (d) {
        case DepositRichness::Poor:      return tr("Poor", "Бедный");
        case DepositRichness::Normal:    return tr("Normal", "Обычный");
        case DepositRichness::Rich:      return tr("Rich", "Богатый");
        case DepositRichness::SuperRich: return tr("Super Rich", "Сверхбогатый");
    }
    return tr("Normal", "Обычный");
}

inline const char* deposit_richness_short(DepositRichness d) {
    switch (d) {
        case DepositRichness::Poor:      return "0.5x";
        case DepositRichness::Normal:    return "1x";
        case DepositRichness::Rich:      return "1.7x";
        case DepositRichness::SuperRich: return "2.5x";
    }
    return "1x";
}

enum class AiPersonality : uint8_t {
    Balanced = 0,
    Aggressive = 1,
    Defensive = 2,
    Economist = 3
};

inline const char* ai_personality_name(AiPersonality p) {
    switch (p) {
        case AiPersonality::Balanced:   return tr("Balanced", "Сбалансированный");
        case AiPersonality::Aggressive: return tr("Aggressive", "Агрессивный");
        case AiPersonality::Defensive:  return tr("Defensive", "Оборонительный");
        case AiPersonality::Economist:  return tr("Economist", "Экономист");
    }
    return tr("Balanced", "Сбалансированный");
}

enum class ControllerType : uint8_t {
    AI = 0,
    Human = 1
};

constexpr uint32_t kPeerAi = 0;
constexpr uint32_t kPeerHost = 1;

enum class EconomyRichness : uint8_t {
    Hardcore = 0,
    Normal = 1,
    Abundant = 2
};

struct EconomyRichnessDef {
    EconomyRichness id;
    const char* name;
    float output_mult;
    float cost_mult;
    float start_res_mult;
};

constexpr std::array<EconomyRichnessDef, 3> kEconomyRichnessDefs = {{
    {EconomyRichness::Hardcore, "Hardcore", 0.72f, 1.20f, 0.80f},
    {EconomyRichness::Normal,   "Normal",   1.00f, 1.00f, 1.00f},
    {EconomyRichness::Abundant, "Abundant", 1.45f, 0.82f, 1.35f},
}};

inline const char* economy_richness_name(EconomyRichness r) {
    switch (r) {
        case EconomyRichness::Hardcore: return tr("Hardcore", "Хардкор");
        case EconomyRichness::Normal:   return tr("Normal", "Обычный");
        case EconomyRichness::Abundant: return tr("Abundant", "Изобилие");
    }
    return tr("Normal", "Обычный");
}

inline const EconomyRichnessDef& get_economy_richness_def(EconomyRichness r) {
    uint8_t idx = static_cast<uint8_t>(r);
    if (idx >= kEconomyRichnessDefs.size()) return kEconomyRichnessDefs[1];
    return kEconomyRichnessDefs[idx];
}

inline float scaled_metal_cost(float base_cost, EconomyRichness r) {
    return std::round(base_cost * get_economy_richness_def(r).cost_mult);
}

constexpr std::array<int, 5> kSimSpeedSteps = {1, 2, 4, 8, 16};

inline int normalize_sim_speed(int spd) {
    int best = kSimSpeedSteps[0];
    int best_diff = std::abs(spd - best);
    for (int s : kSimSpeedSteps) {
        int d = std::abs(spd - s);
        if (d < best_diff) {
            best = s;
            best_diff = d;
        }
    }
    return best;
}

inline int step_sim_speed(int cur, int delta) {
    int norm = normalize_sim_speed(cur);
    int idx = 0;
    for (int i = 0; i < static_cast<int>(kSimSpeedSteps.size()); ++i) {
        if (kSimSpeedSteps[i] == norm) {
            idx = i;
            break;
        }
    }
    int next_idx = idx + delta;
    if (next_idx < 0) next_idx = 0;
    if (next_idx >= static_cast<int>(kSimSpeedSteps.size())) {
        next_idx = static_cast<int>(kSimSpeedSteps.size()) - 1;
    }
    return kSimSpeedSteps[static_cast<size_t>(next_idx)];
}

inline int sim_speed_for_slot(int slot_1_to_5) {
    if (slot_1_to_5 < 1) return kSimSpeedSteps[0];
    if (slot_1_to_5 > static_cast<int>(kSimSpeedSteps.size())) {
        return kSimSpeedSteps.back();
    }
    return kSimSpeedSteps[static_cast<size_t>(slot_1_to_5 - 1)];
}

enum class MapSize : int {
    Compact = 6,   // 362 tiles
    Standard = 8,  // 642 tiles
    Large = 10,    // 1002 tiles
    Huge = 12,     // 1442 tiles
    Colossal = 17  // 2892 tiles
};

enum class AiDifficulty : uint8_t {
    Easy = 0,
    Medium = 1,
    Hard = 2,
    Insane = 3
};

struct DifficultyDef {
    AiDifficulty id;
    const char* name;
    const char* hint;
    float econ_interval;
    float prod_interval;
    float army_interval;
    float spec_interval;
    float diplo_interval;
    float transport_interval;
    float aggression;
    float nuke_willingness;
    float transport_willingness;
};

constexpr std::array<DifficultyDef, 4> kDifficultyDefs = {{
    {AiDifficulty::Easy,   "Easy",   "Slow pace, rare nukes",          6.5f, 7.0f, 4.5f, 14.0f, 16.0f, 22.0f, 0.30f, 0.15f, 0.20f},
    {AiDifficulty::Medium, "Medium", "Balanced strategic pace",        3.6f, 4.0f, 2.5f,  8.0f, 10.0f, 10.5f, 0.60f, 0.55f, 0.65f},
    {AiDifficulty::Hard,   "Hard",   "Active air/sea & coalitions",    2.0f, 2.2f, 1.4f,  4.5f,  6.5f,  6.0f, 0.85f, 0.85f, 0.90f},
    {AiDifficulty::Insane, "Insane", "No cheats, fastest AI cadence",  1.0f, 1.2f, 0.75f, 2.5f,  4.5f,  3.8f, 1.00f, 1.00f, 1.00f},
}};

inline const char* difficulty_name(AiDifficulty d) {
    switch (d) {
        case AiDifficulty::Easy:   return tr("Easy", "Лёгкий");
        case AiDifficulty::Medium: return tr("Medium", "Средний");
        case AiDifficulty::Hard:   return tr("Hard", "Сложный");
        case AiDifficulty::Insane: return tr("Insane", "Безумный");
    }
    return tr("Medium", "Средний");
}

inline const char* difficulty_hint(AiDifficulty d) {
    switch (d) {
        case AiDifficulty::Easy:   return tr("Slow pace, rare nukes", "Медленный темп, редкое ЯО");
        case AiDifficulty::Medium: return tr("Balanced strategic pace", "Сбалансированный темп");
        case AiDifficulty::Hard:   return tr("Active air/sea & coalitions", "Активная авиация и коалиции");
        case AiDifficulty::Insane: return tr("No cheats, fastest AI cadence", "Без читов, макс. темп");
    }
    return tr("Balanced strategic pace", "Сбалансированный темп");
}

inline const DifficultyDef& get_difficulty_def(AiDifficulty d) {
    uint8_t idx = static_cast<uint8_t>(d);
    if (idx >= kDifficultyDefs.size()) return kDifficultyDefs[1];
    return kDifficultyDefs[idx];
}

struct BuildingDef {
    BuildingType type;
    const char* name;
    const char* short_code;
    const char* desc;
    float metal_cost;
    float build_time;
    float energy_upkeep;
    bool requires_coastal;
    bool water_only = false;
};

constexpr std::array<BuildingDef, kBuildingTypeCount> kBuildingDefs = {{
    {BuildingType::None,            "Empty",         "-",   "Empty build slot",                                                        0.0f,   0.0f,  0.0f, false, false},
    {BuildingType::Mine,            "Mine",          "MN",  "Extracts raw ore (much higher on highlands)",                             48.0f,  4.5f,  1.8f, false, false},
    {BuildingType::Factory,         "Factory",       "FC",  "Refines raw ore into Metal",                                              72.0f,  5.5f,  3.6f, false, false},
    {BuildingType::Reactor,         "Reactor",       "RC",  "Generates Energy (+16/s)",                                                65.0f,  4.8f,  0.0f, false, false},
    {BuildingType::MilitaryFactory, "Mil. Factory",  "MF",  "Opens heavy recruitment field (radius 2)",                                125.0f, 7.0f,  4.8f, false, false},
    {BuildingType::Barracks,        "Barracks",      "BK",  "Opens light recruitment field (radius 2)",                                68.0f,  5.0f,  2.2f, false, false},
    {BuildingType::Wall,            "Wall",          "WL",  "Slows ALL movement and enemy capture",                                    55.0f,  4.8f,  0.8f, false, false},
    {BuildingType::Airport,         "Airport",       "AP",  "Up to 5 aircraft: fighter, cargo, transport",                             145.0f, 8.0f,  4.5f, false, false},
    {BuildingType::Seaport,         "Seaport",       "SP",  "Up to 5 ships (coastal): combat, cargo, land",                            135.0f, 7.5f,  4.0f, true,  false},
    {BuildingType::MissileSilo,     "Missile Silo",  "MS",  "Builds and launches nuclear warheads",                                    580.0f, 18.0f, 14.0f, false, false},
    {BuildingType::AntiAir,         "Anti-Air",      "AA",  "Intercepts air and nukes within 2 hexes",                                 105.0f, 6.0f,  3.8f, false, false},
    {BuildingType::StorageDepot,    "Storage Depot", "DP",  "Increases regional storage cap (+260M / +210E)",                             85.0f,  5.2f,  1.2f, false, false},
    {BuildingType::SeaMine,         "Sea Mine",      "SM",  "Placed on coastal water: +30% chance to destroy an enemy ship",                 130.0f, 6.5f,  0.0f, false, true},
}};

inline const char* building_name_tr(BuildingType t) {
    switch (t) {
        case BuildingType::None:            return tr("Empty", "Пусто");
        case BuildingType::Mine:            return tr("Mine", "Шахта");
        case BuildingType::Factory:         return tr("Factory", "Фабрика");
        case BuildingType::Reactor:         return tr("Reactor", "Реактор");
        case BuildingType::MilitaryFactory: return tr("Mil. Factory", "Военный завод");
        case BuildingType::Barracks:        return tr("Barracks", "Казарма");
        case BuildingType::Wall:            return tr("Wall", "Стена");
        case BuildingType::Airport:         return tr("Airport", "Аэропорт");
        case BuildingType::Seaport:         return tr("Seaport", "Морпорт");
        case BuildingType::MissileSilo:     return tr("Missile Silo", "Ракетный комп.");
        case BuildingType::AntiAir:         return tr("Anti-Air", "ПВО");
        case BuildingType::StorageDepot:    return tr("Storage Depot", "Склад");
        case BuildingType::SeaMine:         return tr("Sea Mine", "Мина");
        default:                            return tr("Mod Building", "Мод-постройка");
    }
}

inline const char* building_desc_tr(BuildingType t) {
    switch (t) {
        case BuildingType::None:            return tr("Empty build slot", "Свободный слот");
        case BuildingType::Mine:            return tr("Extracts raw ore (much higher on highlands)", "Добывает сырьё (на горах значительно больше)");
        case BuildingType::Factory:         return tr("Refines raw ore into Metal", "Перерабатывает сырьё в Металл");
        case BuildingType::Reactor:         return tr("Generates Energy (+16/s)", "Производит Энергию (+16/с)");
        case BuildingType::MilitaryFactory: return tr("Opens heavy recruitment field (radius 2)", "Открывает набор тяжёлых войск (радиус 2)");
        case BuildingType::Barracks:        return tr("Opens light recruitment field (radius 2)", "Открывает набор лёгких войск (радиус 2)");
        case BuildingType::Wall:            return tr("Slows ALL movement and enemy capture", "Замедляет вход/выход ВСЕХ и захват врагом");
        case BuildingType::Airport:         return tr("Up to 5 aircraft: fighter, cargo, transport", "До 5 самолётов: бой, груз и десант");
        case BuildingType::Seaport:         return tr("Up to 5 ships (coastal): combat, cargo, land", "До 5 кораблей (побережье): бой, груз, десант");
        case BuildingType::MissileSilo:     return tr("Builds and launches nuclear warheads", "Производит и запускает ядерные ракеты");
        case BuildingType::AntiAir:         return tr("Intercepts air and nukes within 2 hexes", "Перехват авиации и ЯО в радиусе 2 гексов");
        case BuildingType::StorageDepot:    return tr("Increases regional storage cap (+260M / +210E)", "Увеличивает лимит хранения региона (+260М / +210Э)");
        case BuildingType::SeaMine:         return tr("Placed on coastal water: +30% chance to destroy an enemy ship", "На воде у берега: +30% шанс уничтожить вражеский корабль");
        default:                            return tr("Custom building added by a mod", "Пользовательская постройка из мода");
    }
}

inline const char* building_short_tr(BuildingType t) {
    switch (t) {
        case BuildingType::None:            return "-";
        case BuildingType::Mine:            return tr("MN", "ШХ");
        case BuildingType::Factory:         return tr("FC", "ФБ");
        case BuildingType::Reactor:         return tr("RC", "РК");
        case BuildingType::MilitaryFactory: return tr("MF", "ВЗ");
        case BuildingType::Barracks:        return tr("BK", "КЗ");
        case BuildingType::Wall:            return tr("WL", "СТ");
        case BuildingType::Airport:         return tr("AP", "АП");
        case BuildingType::Seaport:         return tr("SP", "МП");
        case BuildingType::MissileSilo:     return tr("MS", "ЯО");
        case BuildingType::AntiAir:         return tr("AA", "ПВО");
        case BuildingType::StorageDepot:    return tr("DP", "СК");
        case BuildingType::SeaMine:         return tr("SM", "МН");
        default:                            return "MD";
    }
}

inline const BuildingDef& get_building_def(BuildingType t) {
    static constexpr BuildingDef kCustomFallback{
        BuildingType::Custom1, "Mod Building", "MD", "Custom building added by a mod",
        90.0f, 6.0f, 2.0f, false, false
    };
    uint8_t idx = static_cast<uint8_t>(t);
    if (idx < kBuildingTypeCount) return kBuildingDefs[idx];
    if (idx < kMaxBuildingTypes) return kCustomFallback;
    return kBuildingDefs[0];
}

// Balance constants
constexpr int kMaxBuildingSlots = 3;
constexpr int kHangarCapacity = 5;
constexpr int kDockCapacity = 5;
constexpr int kAARadius = 2;
constexpr float kAAAirInterceptChance = 0.55f;
constexpr float kAANukeInterceptChance = 0.22f;
constexpr float kAACooldown = 2.0f;

constexpr float kMineRawPlains = 1.9f;
constexpr float kMineRawHighlands = 6.0f;
constexpr float kFactoryConvertRate = 4.8f;
constexpr float kReactorEnergyProd = 16.0f;
constexpr float kBaseMetalCap = 400.0f;
constexpr float kMineMetalCapBonus = 80.0f;
constexpr float kFactoryMetalCapBonus = 120.0f;
constexpr float kFactoryEnergyCapBonus = 20.0f;
constexpr float kDepotMetalCapBonus = 260.0f;
constexpr float kDepotEnergyCapBonus = 210.0f;
constexpr float kBaseEnergyCap = 220.0f;
constexpr float kReactorEnergyCapBonus = 150.0f;
constexpr float kBaseTileEnergy = 2.0f;
constexpr float kSeaMineTriggerChance = 0.30f;

constexpr float kSoftStackCap = 60.0f;
constexpr float kBaseCaptureDuration = 9.5f; // ~2.4x slower tactical capture pace
constexpr float kWallCaptureBonus = 1.25f;
constexpr float kWallSpeedMult = 0.52f;
constexpr float kStabilizationDuration = 12.0f;
constexpr float kScorchDuration = 35.0f;

constexpr float kLightDivBatch = 16.0f;
constexpr float kLightDivMetalCost = 42.0f;
constexpr float kLightDivBuildTime = 7.0f;

constexpr float kHeavyDivBatch = 10.0f;
constexpr float kHeavyDivMetalCost = 92.0f;
constexpr float kHeavyDivBuildTime = 10.5f;

constexpr int kRecruitFieldRadius = 2;
constexpr float kTileRecruitPoolMax = 32.0f;      // 2 full batches per hex; shared by light & heavy
constexpr float kTileRecruitBatchDrain = 16.0f;   // equal drain for both light & heavy batches
constexpr float kTileRecruitRegenPerSec = 0.45f;  // equal slower regen for both light & heavy (~35.6s per batch)

constexpr float kLightEnergyUpkeep = 0.095f;
constexpr float kHeavyEnergyUpkeep = 0.24f;
constexpr float kLightMoveEnergy = 0.11f;
constexpr float kHeavyMoveEnergy = 0.26f;
constexpr float kBaseMoveSpeed = 0.62f; // tiles per second on plains

constexpr float kAirMetalCost[3] = {105.0f, 82.0f, 98.0f};
constexpr float kAirBuildTime[3] = {7.0f, 6.0f, 6.5f};
constexpr float kAirEnergyUpkeep[3] = {3.2f, 2.5f, 2.8f};
constexpr float kAirCargoMetalRate = 9.0f;
constexpr float kAirCargoEnergyRate = 11.0f;
constexpr int kMaxAirBridgeDist = 30;

constexpr float kNavalMetalCost[3] = {125.0f, 92.0f, 112.0f};
constexpr float kNavalBuildTime[3] = {8.0f, 6.5f, 7.0f};
constexpr float kNavalEnergyUpkeep[3] = {2.8f, 1.8f, 2.2f};
constexpr float kSeaCargoMetalRate = 14.0f;
constexpr float kSeaCargoEnergyRate = 14.0f;
constexpr float kSeaLaneMetalRate = 10.0f;
constexpr float kSeaLaneEnergyRate = 10.0f;
constexpr float kSeaShipCargoMetal = 120.0f;
constexpr float kSeaShipCargoEnergy = 120.0f;
constexpr float kNavalDropEnergyCost = 14.0f;
constexpr float kNavalDropMetalPayload = 55.0f;
constexpr float kNavalDropEnergyPayload = 60.0f;
constexpr float kNavalDropCooldown = 12.0f;

// Diplomacy & Reputation constants
constexpr float kNapDuration = 480.0f;
constexpr float kNapRenewalWindow = 90.0f;
constexpr float kDiploProposalCooldown = 25.0f;
constexpr float kNapCooldown = 45.0f;
constexpr float kMaxTributeOpinion = 25.0f;

constexpr float kWarheadMetalCost = 440.0f;
constexpr float kWarheadBuildTime = 38.0f;
constexpr float kWarheadAssemblyEnergyRate = 7.5f;
constexpr float kNukeLaunchEnergy = 215.0f;
constexpr float kNukeLaunchCooldown = 55.0f;
constexpr float kAirSortieEnergy = 24.0f;
constexpr float kAirdropEnergyCost = 18.0f;
constexpr float kAirdropMetalPayload = 35.0f;
constexpr float kAirdropEnergyPayload = 40.0f;
constexpr float kAirAirportCargoMetalPayload = 95.0f;
constexpr float kAirAirportCargoEnergyPayload = 110.0f;
constexpr float kAirdropCooldown = 14.0f;

// Constant angular flight speeds (radians per simulated second) for distance-proportional travel time
constexpr float kFighterAngularSpeed = 0.72f;
constexpr float kTransportAngularSpeed = 0.55f;
constexpr float kCargoAirAngularSpeed = 0.50f;
constexpr float kMissileAngularSpeed = 0.45f;

inline float compute_air_flight_rate(float arc_rad, float angular_speed_rad_s, float duration_mult = 1.0f) {
    float safe_arc = (arc_rad > 0.06f) ? arc_rad : 0.06f;
    float mult = duration_mult;
    if (mult < 0.25f) mult = 0.25f;
    if (mult > 3.0f) mult = 3.0f;
    return angular_speed_rad_s / (safe_arc * mult);
}

// Base simulation rate at 1x speed (halved again for deliberate tactical RTS pacing; speeds 1x..16x)
constexpr float kBaseSimRate = 0.25f;

inline const char* air_unit_name(AirUnitType t) {
    switch (t) {
        case AirUnitType::FighterBomber: return tr("Fighter", "Истребитель");
        case AirUnitType::CargoPlane: return tr("Cargo Plane", "Грузовой");
        case AirUnitType::TransportPlane: return tr("Transport", "Десантный");
    }
    return tr("Aircraft", "Авиация");
}

inline const char* naval_unit_name(NavalUnitType t) {
    switch (t) {
        case NavalUnitType::Warship: return tr("Warship", "Корабль");
        case NavalUnitType::CargoShip: return tr("Cargo Ship", "Сухогруз");
        case NavalUnitType::TransportShip: return tr("Transport", "Десант");
    }
    return tr("Fleet", "Флот");
}

inline const char* biome_name(Biome b) {
    switch (b) {
        case Biome::Water: return tr("Ocean", "Океан");
        case Biome::Plains: return tr("Plains", "Равнина");
        case Biome::Highlands: return tr("Highlands", "Горы");
    }
    return tr("Land", "Земля");
}

} // namespace ch
