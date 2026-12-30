#pragma once

#include "core/types.hpp"
#include "simulation/game_state.hpp"

namespace ch {

// Anti-doomstack scaling helpers (pen_mult = state.rules.doomstack_penalty_mult)
float stack_attack_efficiency(float total_hex_size, float pen_mult = 1.0f);       // sublinear power above kSoftStackCap
float stack_defense_vulnerability(float total_hex_size, float pen_mult = 1.0f);   // >1.0 above kSoftStackCap
float stack_move_energy_mult(float div_size, float pen_mult = 1.0f);              // superlinear above kSoftStackCap
float stack_move_speed_mult(float total_hex_size, float pen_mult = 1.0f);         // <1.0 slowdown above kSoftStackCap
float stack_upkeep_energy_mult(float total_hex_size, float pen_mult = 1.0f);      // superlinear above kSoftStackCap

// Total effective army size of `owner` standing on `tile`.
float tile_stack_size(const GameState& state, TileId tile, NationId owner);

// True if division at `tile` has zero friendly neighbor tiles.
bool is_tile_encircled(const GameState& state, TileId tile, NationId owner);

// Combat, capture progress, and stabilization cooldown update. Returns true if any tile changed owner.
bool update_combat_and_capture(GameState& state, float dt);

// Nuclear strike resolution with central 100% destruction, probabilistic neighbor damage, and survivability curve.
void detonate_nuke(GameState& state, NationId attacker, TileId target_tile);

// Checks enemy operational AntiAir within radius 2. Returns true if target was intercepted.
bool check_aa_interception(GameState& state, NationId attacker, TileId over_tile, bool is_nuke, const Vec3& target_pos);

// Computes nuclear survivability curve fraction (for testing & tooltips).
float nuke_center_survival_prob(float total_units);
float nuke_center_remnant_fraction(float total_units);
float nuke_neighbor_survival_fraction(float total_units);

} // namespace ch
