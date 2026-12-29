#include "map_gen/world_gen.hpp"
#include "core/i18n.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <numeric>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace ch {

namespace {

// Hash-based 3D gradient/value noise for seamless spherical planets
float hash3(int x, int y, int z, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393U ^
                 static_cast<uint32_t>(y) * 668265263U ^
                 static_cast<uint32_t>(z) * 2147483647U ^
                 (seed * 1274126177U);
    h = (h ^ (h >> 13)) * 1274126177U;
    h = h ^ (h >> 16);
    return static_cast<float>(h & 0xFFFFFFU) / static_cast<float>(0xFFFFFFU);
}

float fade(float t) {
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

float value_noise3(const Vec3& p, uint32_t seed) {
    int xi = static_cast<int>(std::floor(p.x));
    int yi = static_cast<int>(std::floor(p.y));
    int zi = static_cast<int>(std::floor(p.z));
    float fx = fade(p.x - xi);
    float fy = fade(p.y - yi);
    float fz = fade(p.z - zi);

    float c000 = hash3(xi, yi, zi, seed);
    float c100 = hash3(xi + 1, yi, zi, seed);
    float c010 = hash3(xi, yi + 1, zi, seed);
    float c110 = hash3(xi + 1, yi + 1, zi, seed);
    float c001 = hash3(xi, yi, zi + 1, seed);
    float c101 = hash3(xi + 1, yi, zi + 1, seed);
    float c011 = hash3(xi, yi + 1, zi + 1, seed);
    float c111 = hash3(xi + 1, yi + 1, zi + 1, seed);

    float x00 = lerp(c000, c100, fx);
    float x10 = lerp(c010, c110, fx);
    float x01 = lerp(c001, c101, fx);
    float x11 = lerp(c011, c111, fx);
    float y0 = lerp(x00, x10, fy);
    float y1 = lerp(x01, x11, fy);
    return lerp(y0, y1, fz);
}

float fbm3(const Vec3& p, uint32_t seed, int octaves = 5) {
    float sum = 0.0f;
    float amp = 0.5f;
    float freq = 1.0f;
    float norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * value_noise3(p * freq, seed + static_cast<uint32_t>(i * 97));
        norm += amp;
        amp *= 0.52f;
        freq *= 2.05f;
    }
    return sum / norm;
}

struct CornerKey {
    int32_t x, y, z;
    bool operator==(const CornerKey& o) const {
        return x == o.x && y == o.y && z == o.z;
    }
};
struct CornerKeyHash {
    size_t operator()(const CornerKey& k) const noexcept {
        return static_cast<size_t>(
            static_cast<uint64_t>(k.x) * 73856093ULL ^
            static_cast<uint64_t>(k.y) * 19349663ULL ^
            static_cast<uint64_t>(k.z) * 83492791ULL);
    }
};

const char* kDefaultNamesEn[36] = {
    "Northern Union", "Auralia", "Westeria", "Solaris", "Cedra", "Nordmark",
    "Helios", "Orion", "Valkyria", "Borea", "Tharsis", "Lumenia",
    "Astralis", "Kartenia", "Zender", "Montero", "Nova Eire", "Elysium",
    "Krona", "Floria", "Salvia", "Dracontia", "Octavia", "Albion",
    "Thalassia", "Nebula", "Calypso", "Riviana", "Sardia", "Vector",
    "Polaris", "Corvus", "Indigo", "Mirage", "Zephyria", "Lyra"
};

const char* kDefaultNamesRu[36] = {
    "Северный Союз",
    "Ауралия",
    "Вестерия",
    "Солярис",
    "Кедра",
    "Нордмарк",
    "Гелиос",
    "Орион",
    "Валькирия",
    "Борея",
    "Тарсис",
    "Люмения",
    "Астралис",
    "Картения",
    "Зендер",
    "Монтеро",
    "Ирландия Нова",
    "Элизиум",
    "Крона",
    "Флория",
    "Сальвия",
    "Драконтия",
    "Октавия",
    "Альбион",
    "Талассия",
    "Небула",
    "Калипсо",
    "Ривиана",
    "Сардия",
    "Вектор",
    "Полярис",
    "Корвус",
    "Индиго",
    "Мираж",
    "Зефирия",
    "Лира"
};

const uint32_t kDefaultColors[8] = {
    0x3B82F6, // crisp azure blue
    0xEF4444, // vivid coral red
    0x10B981, // fresh emerald
    0xF59E0B, // warm amber
    0x8B5CF6, // soft violet
    0xEC4899, // rose pink
    0x06B6D4, // bright cyan
    0x84CC16  // lime green
};

Color4 hsv_to_color4(float h_deg, float s, float v) {
    float h = std::fmod(h_deg, 360.0f);
    if (h < 0.0f) h += 360.0f;
    float c = v * s;
    float x = c * (1.0f - std::abs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (h < 60.0f) { r = c; g = x; }
    else if (h < 120.0f) { r = x; g = c; }
    else if (h < 180.0f) { g = c; b = x; }
    else if (h < 240.0f) { g = x; b = c; }
    else if (h < 300.0f) { r = x; b = c; }
    else { r = c; b = x; }
    return {r + m, g + m, b + m, 1.0f};
}

Color4 nation_color_for_index(size_t idx) {
    if (idx < 8) return Color4::from_hex(kDefaultColors[idx], 1.0f);
    float hue = std::fmod(static_cast<float>(idx - 8) * 137.508f + 18.0f, 360.0f);
    float sat = 0.64f + 0.14f * (static_cast<float>(idx % 3) * 0.5f);
    float val = 0.74f + 0.14f * static_cast<float>((idx / 3) % 2);
    return hsv_to_color4(hue, sat, val);
}

} // namespace

uint64_t parse_or_hash_seed(const std::string& text) {
    if (text.empty()) return 20261225ULL;
    bool all_digits = true;
    for (unsigned char ch_u : text) {
        if (!std::isdigit(ch_u)) { all_digits = false; break; }
    }
    if (all_digits && text.size() <= 19) {
        return static_cast<uint64_t>(std::strtoull(text.c_str(), nullptr, 10));
    }
    // 64-bit FNV-1a hash for arbitrary text seeds
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char ch_u : text) {
        h ^= static_cast<uint64_t>(ch_u);
        h *= 1099511628211ULL;
    }
    return h == 0 ? 1ULL : h;
}

int max_nations_for_world(int freq_n, float water_fraction) {
    int fn = clamp_val(freq_n, 4, 18);
    int n_tiles = 10 * fn * fn + 2;
    float wf = clamp_val(water_fraction, 0.0f, 1.0f);
    int est_land = static_cast<int>(std::floor(n_tiles * (1.0f - wf)));
    if (est_land <= 0) return 0;
    if (est_land < 8) return est_land;
    return clamp_val(est_land / 4, 2, 48);
}

GeneratedWorld generate_world(const WorldGenConfig& cfg) {
    GeneratedWorld world;
    int fn = clamp_val(cfg.freq_n, 4, 18);
    float wf = clamp_val(cfg.water_fraction, 0.0f, 1.0f);
    float hf = clamp_val(cfg.highland_fraction, 0.0f, 1.0f);
    float nf = clamp_val(cfg.neutral_fraction, 0.0f, 1.0f);
    float cscale = clamp_val(cfg.continent_scale, 0.4f, 2.4f);
    float pbias = clamp_val(cfg.polar_ocean_bias, 0.0f, 0.50f);
    float dbias = clamp_val(cfg.deposit_richness_bias, 0.0f, 2.0f);

    world.mesh = generate_goldberg(fn);
    const int n_tiles = static_cast<int>(world.mesh.tiles.size());

    Rng rng(cfg.seed);
    uint32_t noise_seed = static_cast<uint32_t>(rng.next_u64() & 0xFFFFFFFFU);
    Vec3 offset{rng.range_float(-20.0f, 20.0f), rng.range_float(-20.0f, 20.0f), rng.range_float(-20.0f, 20.0f)};

    world.elevations.resize(n_tiles, 0.0f);
    for (int i = 0; i < n_tiles; ++i) {
        const Vec3& c = world.mesh.tiles[i].center;
        Vec3 p = c * (2.15f * cscale) + offset;
        // Domain warp for organic continent coastlines
        Vec3 warp{
            fbm3(p + Vec3{1.7f, 9.2f, 3.1f}, noise_seed + 11, 3) - 0.5f,
            fbm3(p + Vec3{8.3f, 2.8f, 5.4f}, noise_seed + 23, 3) - 0.5f,
            fbm3(p + Vec3{4.1f, 6.5f, 1.9f}, noise_seed + 37, 3) - 0.5f
        };
        float cont = fbm3(p + warp * 0.75f, noise_seed, 5);
        float ridge = 1.0f - std::abs(fbm3(c * (4.4f * cscale) + offset * 0.5f, noise_seed + 101, 4) * 2.0f - 1.0f);
        float polar_bias = 1.0f - pbias * std::abs(c.y) * std::abs(c.y);
        world.elevations[i] = (cont * 0.76f + ridge * ridge * 0.24f) * polar_bias;
    }

    // Exact rank-order biome assignment supporting 0%..100% water and 0%..100% highlands
    std::vector<int> order(n_tiles);
    for (int i = 0; i < n_tiles; ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        if (world.elevations[a] != world.elevations[b]) return world.elevations[a] < world.elevations[b];
        return a < b;
    });

    int water_count = clamp_val(static_cast<int>(std::lround(n_tiles * wf)), 0, n_tiles);
    int land_count = n_tiles - water_count;
    int highland_count = clamp_val(static_cast<int>(std::lround(land_count * hf)), 0, land_count);
    int plains_count = land_count - highland_count;

    world.biomes.assign(n_tiles, Biome::Water);
    for (int k = water_count; k < water_count + plains_count; ++k) {
        world.biomes[order[k]] = Biome::Plains;
    }
    for (int k = water_count + plains_count; k < n_tiles; ++k) {
        world.biomes[order[k]] = Biome::Highlands;
    }

    // Deterministic mineral deposit richness: uniform Normal at default 1.0x, procedural bias when adjusted
    world.deposits.assign(n_tiles, DepositRichness::Normal);
    if (std::abs(dbias - 1.0f) >= 0.01f) {
        for (int i = 0; i < n_tiles; ++i) {
            if (world.biomes[i] == Biome::Water) continue;
            const Vec3& c = world.mesh.tiles[i].center;
            float mn = fbm3(c * 3.8f + offset * 1.3f, noise_seed + 313, 3);
            float score = mn + (world.biomes[i] == Biome::Highlands ? 0.22f : -0.05f) + (dbias - 1.0f) * 0.45f;
            if (score < 0.34f) world.deposits[i] = DepositRichness::Poor;
            else if (score < 0.64f) world.deposits[i] = DepositRichness::Normal;
            else if (score < 0.86f) world.deposits[i] = DepositRichness::Rich;
            else world.deposits[i] = DepositRichness::SuperRich;
        }
    }

    // Compute coastal flags
    world.is_coastal.assign(n_tiles, false);
    for (int i = 0; i < n_tiles; ++i) {
        if (world.biomes[i] == Biome::Water) continue;
        for (TileId nb : world.mesh.tiles[i].neighbors) {
            if (nb >= 0 && world.biomes[nb] == Biome::Water) {
                world.is_coastal[i] = true;
                break;
            }
        }
    }

    // Spawn starting nations via farthest-point sampling on land tiles
    std::vector<TileId> land_tiles;
    for (int i = 0; i < n_tiles; ++i) {
        if (world.biomes[i] != Biome::Water) land_tiles.push_back(i);
    }

    if (land_tiles.empty() || cfg.num_nations <= 0) {
        return world;
    }

    int cap_max = std::min(48, static_cast<int>(land_tiles.size()));
    int num_nations = clamp_val(cfg.num_nations, 0, cap_max);
    if (num_nations <= 0) {
        return world;
    }

    std::vector<TileId> capitals;
    {
        // Pick first capital near a coastal+highland rich region
        std::vector<TileId> good_starts;
        for (TileId t : land_tiles) {
            int land_nbs = 0;
            bool has_hl = (world.biomes[t] == Biome::Highlands);
            for (TileId nb : world.mesh.tiles[t].neighbors) {
                if (world.biomes[nb] != Biome::Water) ++land_nbs;
                if (world.biomes[nb] == Biome::Highlands) has_hl = true;
            }
            if (land_nbs >= 3 && has_hl) good_starts.push_back(t);
        }
        const auto& pool = good_starts.empty() ? land_tiles : good_starts;
        TileId first = pool[rng.range_int(0, static_cast<int>(pool.size()) - 1)];
        capitals.push_back(first);

        while (static_cast<int>(capitals.size()) < num_nations) {
            TileId best_t = kInvalidTile;
            float best_score = -1.0f;
            for (TileId t : land_tiles) {
                bool is_cap = false;
                float min_d = 1e9f;
                for (TileId c : capitals) {
                    if (t == c) { is_cap = true; break; }
                    float d = geodesic_dist(world.mesh.tiles[t].center, world.mesh.tiles[c].center);
                    if (d < min_d) min_d = d;
                }
                if (is_cap) continue;
                int land_nbs = 0;
                for (TileId nb : world.mesh.tiles[t].neighbors) {
                    if (world.biomes[nb] != Biome::Water) ++land_nbs;
                }
                float score = min_d + 0.04f * land_nbs + (world.is_coastal[t] ? 0.03f : 0.0f);
                if (score > best_score) {
                    best_score = score;
                    best_t = t;
                }
            }
            if (best_t == kInvalidTile) break;
            capitals.push_back(best_t);
        }
    }

    // Fair round-robin expansion honoring neutral_fraction
    std::vector<NationId> owner(n_tiles, kNeutralNation);
    int actual_nations = static_cast<int>(capitals.size());
    int target_per_nation = 1;
    if (nf < 0.999f && actual_nations > 0) {
        int target_claimed = clamp_val(static_cast<int>(std::lround(land_tiles.size() * (1.0f - nf))),
                                       actual_nations, static_cast<int>(land_tiles.size()));
        target_per_nation = std::max(1, target_claimed / actual_nations);
    }
    bool use_buffer = (nf >= 0.25f);

    struct GrowState {
        bool has_highland = false;
        bool has_plains = false;
        bool has_coastal = false;
        bool stalled = false;
    };
    std::vector<GrowState> gstates(capitals.size());
    world.nations.reserve(capitals.size());

    for (size_t i = 0; i < capitals.size(); ++i) {
        GeneratedNationInit ni;
        ni.id = static_cast<NationId>(i + 1);
        ni.name = (i < 36) ? std::string(tr(kDefaultNamesEn[i], kDefaultNamesRu[i]))
                           : (std::string(tr("Republic #", "Республика #")) + std::to_string(i + 1));
        ni.color = nation_color_for_index(i);
        ni.capital_tile = capitals[i];
        owner[capitals[i]] = ni.id;
        ni.tiles.push_back(capitals[i]);

        gstates[i].has_highland = (world.biomes[capitals[i]] == Biome::Highlands);
        gstates[i].has_plains = (world.biomes[capitals[i]] == Biome::Plains);
        gstates[i].has_coastal = world.is_coastal[capitals[i]];
        world.nations.push_back(std::move(ni));
    }

    bool any_grew = (target_per_nation > 1);
    while (any_grew) {
        any_grew = false;
        for (size_t i = 0; i < world.nations.size(); ++i) {
            auto& ni = world.nations[i];
            auto& gs = gstates[i];
            if (gs.stalled || static_cast<int>(ni.tiles.size()) >= target_per_nation) continue;

            TileId best_nb = kInvalidTile;
            float best_score = -1e9f;
            for (TileId cur : ni.tiles) {
                for (TileId nb : world.mesh.tiles[cur].neighbors) {
                    if (nb < 0 || world.biomes[nb] == Biome::Water || owner[nb] != kNeutralNation) continue;
                    if (use_buffer) {
                        bool near_other = false;
                        for (size_t j = 0; j < capitals.size(); ++j) {
                            if (j == i) continue;
                            if (geodesic_dist(world.mesh.tiles[nb].center, world.mesh.tiles[capitals[j]].center) <
                                world.mesh.avg_tile_radius * 2.2f) {
                                near_other = true;
                                break;
                            }
                        }
                        if (near_other) continue;
                    }
                    float s = 0.0f;
                    if (!gs.has_highland && world.biomes[nb] == Biome::Highlands) s += 4.0f;
                    if (!gs.has_plains && world.biomes[nb] == Biome::Plains) s += 3.0f;
                    if (!gs.has_coastal && world.is_coastal[nb]) s += 2.2f;
                    s -= geodesic_dist(world.mesh.tiles[nb].center, world.mesh.tiles[capitals[i]].center) * 2.4f;
                    if (s > best_score) {
                        best_score = s;
                        best_nb = nb;
                    }
                }
            }

            if (best_nb != kInvalidTile) {
                owner[best_nb] = ni.id;
                ni.tiles.push_back(best_nb);
                if (world.biomes[best_nb] == Biome::Highlands) gs.has_highland = true;
                if (world.biomes[best_nb] == Biome::Plains) gs.has_plains = true;
                if (world.is_coastal[best_nb]) gs.has_coastal = true;
                any_grew = true;
            } else {
                gs.stalled = true;
            }
        }
    }

    // Guarantee starter Highland & Plains tiles when biome extremes are not requested
    for (size_t i = 0; i < world.nations.size(); ++i) {
        auto& ni = world.nations[i];
        auto& gs = gstates[i];
        if (!gs.has_highland && ni.tiles.size() >= 2 && hf >= 0.05f && hf <= 0.95f) {
            world.biomes[ni.tiles[1]] = Biome::Highlands;
        }
        if (!gs.has_plains && !ni.tiles.empty() && hf <= 0.95f) {
            world.biomes[ni.tiles[0]] = Biome::Plains;
        }
    }

    return world;
}

} // namespace ch
