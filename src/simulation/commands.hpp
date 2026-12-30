#pragma once

#include "core/math.hpp"
#include "core/types.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace ch {

enum class CommandType : uint8_t {
    MoveDivisions = 1,
    DistributeFrontline = 2,
    RallyMergeDivisions = 3,
    SplitDivision = 4,
    SplitByType = 5,
    EqualizeDivisions = 6,
    BuildStructure = 7,
    DemolishStructure = 8,
    ProduceDivision = 9,
    BuildAirUnit = 10,
    BuildNavalUnit = 11,
    OrderAirStrike = 12,
    OrderAirTransport = 13,
    OrderNavalMove = 14,
    OrderNavalTransport = 15,
    BuildWarhead = 16,
    LaunchNuke = 17,
    CustomizeNation = 18,
    DeclareWar = 19,
    BreakTreaty = 20,
    SendTribute = 21,
    SendProposal = 22,
    RespondProposal = 23,
    QueueWaypoints = 24,
    OrderAirSupplyDrop = 25,
    EmbarkNaval = 26,
    DisembarkNaval = 27,
    OrderNavalSupplyDrop = 28,
    SetAllySupply = 29,
    ConfigureAutoProd = 30,
    DisbandDivisions = 31,
    DisbandNaval = 32,
    RecruitDivision = 33
};

struct GameCommand {
    CommandType type = CommandType::MoveDivisions;
    TileId tile = kInvalidTile;
    TileId target_tile = kInvalidTile;
    int32_t slot = 0;
    uint8_t sub_type = 0; // BuildingType / AirUnitType / NavalUnitType / ProposalType / BreakTreaty kind

    DivisionId anchor_div_id = 0;
    AirUnitId air_id = 0;
    NavalUnitId naval_id = 0;
    NationId nation_id = 0;

    float split_light = 0.0f;
    float split_heavy = 0.0f;

    std::vector<DivisionId> div_ids;
    std::vector<TileId> path_tiles;

    std::string text;
    Color4 color;

    // Diplomacy fields
    NationId target_nation = 0;
    NationId third_nation = 0;
    uint32_t proposal_id = 0;
    float metal_amount = 0.0f;
    float energy_amount = 0.0f;
    float duration = kNapDuration;
    bool accept = false;
};

} // namespace ch
