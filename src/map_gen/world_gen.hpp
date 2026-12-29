#pragma once

#include "core/math.hpp"
#include "core/types.hpp"
#include "map_gen/goldberg.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace ch {

struct WorldGenConfig {
    int freq_n = 8;
    int num_nations = 6;
    float water_fraction = 0.46f;
    float highland_fraction = 0.18f;
    float neutral_fraction = 0.45f;
    float continent_scale = 1.0f;       // 0.4 .. 2.4 (lower = supercontinents, higher = archipelago)
    float polar_ocean_bias = 0.14f;     // 0.0 .. 0.50 (higher = wider polar oceans)
    float deposit_richness_bias = 1.0f; // 0.0 .. 2.0 (0 = scarce, 1 = balanced, 2 = rich)
    EconomyRichness economy_richness = EconomyRichness::Normal;
    bool grant_default_kit = true;
    uint64_t seed = 20261225ULL;
    std::string seed_text = "20261225";
};

uint64_t parse_or_hash_seed(const std::string& text);
int max_nations_for_world(int freq_n, float water_fraction);

struct GeneratedNationInit {
    NationId id = 0;
    std::string name;
    Color4 color;
    TileId capital_tile = kInvalidTile;
    std::vector<TileId> tiles;
};

struct GeneratedWorld {
    GoldbergMesh mesh;
    std::vector<Biome> biomes;
    std::vector<float> elevations;
    std::vector<DepositRichness> deposits;
    std::vector<bool> is_coastal;
    std::vector<GeneratedNationInit> nations;
};

GeneratedWorld generate_world(const WorldGenConfig& cfg);

} // namespace ch
