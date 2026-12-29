#pragma once

#include "core/math.hpp"
#include "core/types.hpp"
#include <vector>

namespace ch {

struct HexTileGeom {
    TileId id = kInvalidTile;
    Vec3 center;
    std::vector<Vec3> corners;       // 5 or 6 unit-sphere vertices, CCW viewed from outside
    std::vector<TileId> neighbors;   // edge corners[i] -> corners[(i+1)%deg] borders neighbors[i]
    bool is_pentagon = false;
};

struct GoldbergMesh {
    int freq_n = 8;
    std::vector<HexTileGeom> tiles;
    int pentagon_count = 0;
    float avg_tile_radius = 0.0f; // chord distance center -> corner
};

// Generates a Goldberg polyhedron with 10*n^2 + 2 dual faces (12 pentagons, rest hexagons).
GoldbergMesh generate_goldberg(int freq_n);

} // namespace ch
