#pragma once

#include "core/types.hpp"
#include "simulation/game_state.hpp"

namespace ch {

// Anti-doomstack scaling helpers (pen_mult = state.rules.doomstack_penalty_mult)
// Concentration never penalizes Energy upkeep or move Energy; combat/capture/speed debuffs are capped.
float stack_attack_efficiency_mult(float total_hex_size, float pen_mult = 1.0f);  // bounded efficiency multiplier (floor > 0)
float stack_attack_efficiency(float total_hex_size, float pen_mult = 1.0f);       // total_hex_size * efficiency multiplier
float stack_defense_vulnerability(float total_hex_size, float pen_mult = 1.0f);   // bounded >1.0 above kSoftStackCap
float stack_move_energy_mult(float div_size, float pen_mult = 1.0f);              // always 1.0f (no energy concentration penalty)
float stack_move_speed_mult(float total_hex_size, float pen_mult = 1.0f);         // bounded <1.0 slowdown above kSoftStackCap
float stack_capture_speed_mult(float total_hex_size, float pen_mult = 1.0f);      // bounded <1.0 slowdown above kSoftStackCap
float stack_upkeep_energy_mult(float total_hex_size, float pen_mult = 1.0f);      // always 1.0f (no energy concentration penalty)

// Radius-2 recruitment field helpers (shared manpower pool & capped diminishing speed bonus).
enum class RecruitBlockReason : uint8_t {
    Ok = 0,
    InvalidTile = 1,
    Stabilizing = 2,
    Disabled = 3,
    NoBuildingInRange = 4,
    LowManpower = 5,
    QueueFull = 6,
    LowMetal = 7
};

int count_recruit_buildings_in_range(const GameState& state, TileId tile, NationId owner, bool heavy);
float recruit_speed_mult(int covering_buildings);
RecruitBlockReason check_recruit_on_tile(const GameState& state, TileId tile, NationId owner, bool heavy,
                                         int* out_buildings = nullptr);

// Building-limited FIFO concurrent recruitment slot matching (Barracks / Military Factory).
void sync_tile_recruit_mirrors(GameState& state);
void assign_active_recruit_orders(GameState& state);
void count_recruit_slots_status(const GameState& state, NationId owner, bool is_heavy,
                                int& out_active, int& out_capacity, int& out_queued);
bool has_free_recruit_slot_for_tile(const GameState& state, TileId tile, NationId owner, bool is_heavy);

// Checks target tile and all blast-radius neighbors against non-war nations (including water slot owners).
bool can_launch_nuke_at(const GameState& state, NationId attacker, TileId target_tile,
                        NationId* out_protected_nation = nullptr);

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
