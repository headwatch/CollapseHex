#pragma once

#include "core/types.hpp"
#include "simulation/game_state.hpp"
#include <vector>

namespace ch {

// Returns the edge index on tile `from` leading to `to`, or -1 if not adjacent.
int find_edge_index(const TileState& from, TileId to);

// Returns true if moving from `a` to `b` enters or exits a tile with an operational Wall.
bool crosses_wall(const GameState& state, TileId a, TileId b);

// A* shortest path over land tiles (excludes start, includes goal).
// If mover != kNeutralNation, respects diplomacy (only own, neutral, allied, war, or military-access tiles).
std::vector<TileId> find_land_path(const GameState& state, TileId start, TileId goal,
                                   NationId mover = kNeutralNation);

// Returns an adjacent Water tile beside `coastal_tile` (preferring closest to `prefer_near`), or kInvalidTile.
TileId find_adjacent_water_tile(const GameState& state, TileId coastal_tile, TileId prefer_near = kInvalidTile);

// A* shortest path STRICTLY over Water tiles from `start_water` to any Water tile adjacent to `coastal_land`.
// If `start_water` is already adjacent to `coastal_land`, sets `out_already_adjacent = true` and returns {}.
std::vector<TileId> find_naval_path_to_coast(const GameState& state, TileId start_water, TileId coastal_land,
                                             bool& out_already_adjacent);

// A* shortest path STRICTLY over Water tiles (never includes or traverses land tiles).
// If `goal` is a coastal land tile, routes to an adjacent Water tile beside it.
std::vector<TileId> find_naval_path(const GameState& state, TileId start, TileId goal);

// Geodesic hex sequence from start to goal (includes start and goal) for air/missile AA checks.
std::vector<TileId> find_air_route(const GameState& state, TileId start, TileId goal);

// Bounded BFS graph distance between tiles a and b; returns max_dist + 1 if farther.
int hex_graph_distance(const GameState& state, TileId a, TileId b, int max_dist);

// Returns true if two tiles are connected across navigable water (for sea logistics bridges).
bool has_sea_route(const GameState& state, TileId port_a, TileId port_b);

// Computes deterministic sphere position for a ship so multiple ships sharing a water hex
// spread cleanly in a non-overlapping formation strictly inside the hex.
Vec3 compute_ship_sphere_pos(const GameState& state, const NavalUnit& ship);

} // namespace ch
