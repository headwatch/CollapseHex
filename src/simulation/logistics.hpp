#pragma once

#include "simulation/game_state.hpp"

namespace ch {

// Recomputes connected supply zones per nation.
// Splits distribute resources proportionally; merges sum pools and free redundant cargo vehicles.
void recompute_supply_zones(GameState& state);

// Updates Air/Sea cargo bridges to transfer resources from surplus zones into the most deficient disconnected zone.
void update_logistics(GameState& state, float dt);

} // namespace ch
