#pragma once

#include "simulation/simulation.hpp"
#include <unordered_map>

namespace ch {

class AiController {
public:
    // Evaluates all non-human nations with staggered, difficulty-scaled decision intervals.
    void update(Simulation& sim, float dt);
    void reset();

    int total_actions_issued() const { return action_counter_; }

private:
    struct NationTimers {
        float econ = 0.0f;
        float prod = 0.0f;
        float army = 0.0f;
        float spec = 0.0f;
        float diplo = 0.0f;
        float transport = 0.0f;
    };

    struct PendingSeaDrop {
        NationId nation_id = 0;
        NavalUnitId ship_id = 0;
        DivisionId div_id = 0;
        TileId pickup_coast = kInvalidTile;
        TileId drop_coast = kInvalidTile;
        float ttl = 90.0f;
    };

    struct PendingAirDrop {
        NationId nation_id = 0;
        AirUnitId plane_id = 0;
        DivisionId div_id = 0;
        TileId airport_tile = kInvalidTile;
        TileId drop_tile = kInvalidTile;
        float ttl = 60.0f;
    };

    std::unordered_map<NationId, NationTimers> timers_;
    std::vector<PendingSeaDrop> pending_sea_drops_;
    std::vector<PendingAirDrop> pending_air_drops_;
    int action_counter_ = 0;

    bool has_overseas_theater(const GameState& st, NationId nid, const SupplyZone& z) const;
    bool is_div_reserved(DivisionId did) const;
    void evaluate_zone_economy(Simulation& sim, NationId nid, const SupplyZone& z, int nation_zones, const DifficultyDef& diff);
    void evaluate_military_production(Simulation& sim, NationId nid, const SupplyZone& z, const DifficultyDef& diff);
    void evaluate_armies(Simulation& sim, NationId nid, const DifficultyDef& diff);
    void evaluate_transports(Simulation& sim, NationId nid, const DifficultyDef& diff);
    void evaluate_air_naval_nukes(Simulation& sim, NationId nid, const DifficultyDef& diff);
    void evaluate_diplomacy(Simulation& sim, NationId nid, const DifficultyDef& diff);
};

} // namespace ch
