#pragma once

#include "map_gen/world_gen.hpp"
#include "simulation/commands.hpp"
#include "simulation/game_state.hpp"

namespace ch {

namespace mods { class ModManager; }

class Simulation {
public:
    Simulation() = default;

    void set_mod_manager(mods::ModManager* mgr) { mod_mgr_ = mgr; }
    mods::ModManager* mod_manager() const { return mod_mgr_; }

    void init_from_world(const GeneratedWorld& world, NationId human_nation_id = 1);
    void new_game(const WorldGenConfig& cfg, NationId human_nation_id = 1);

    // Authoritative command handler. Returns true if command was accepted.
    bool apply_command(const GameCommand& cmd, NationId issuer);

    // Advances simulation by dt seconds (clamped internally for stability).
    void step(float dt);

    // Advances purely visual timers (VFX expiration, crater decay & smooth interpolation) on LAN clients.
    void advance_client_visuals(float dt, float client_sim_rate = 0.0f);

    // Refreshes economy rates (dt=0) and nation aggregate stats without advancing sim time.
    void refresh_stats_only();

    // Copies a scenario state into an active match and initializes supply zones/start resources.
    void load_scenario_for_play(const GameState& scenario_state, NationId human_nation_id = 1);

    GameState& state() { return state_; }
    const GameState& state() const { return state_; }

private:
    GameState state_;
    mods::ModManager* mod_mgr_ = nullptr;

    void tick_construction_and_production(float dt);
    void tick_economy(float dt);
    void tick_divisions(float dt);
    void tick_air_and_missiles(float dt);
    void tick_naval(float dt);
    void tick_planets_and_custom_units(float dt);
    void tick_vfx(float dt);
    void aggregate_nation_stats();
};

} // namespace ch
