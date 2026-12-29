#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <unordered_set>

namespace ch {

int find_edge_index(const TileState& from, TileId to) {
    for (size_t i = 0; i < from.neighbors.size(); ++i) {
        if (from.neighbors[i] == to) return static_cast<int>(i);
    }
    return -1;
}

bool crosses_wall(const GameState& state, TileId a, TileId b) {
    if (a < 0 || b < 0) return false;
    if (a >= static_cast<TileId>(state.tiles.size()) || b >= static_cast<TileId>(state.tiles.size())) return false;
    return state.tiles[a].has_operational(BuildingType::Wall) ||
           state.tiles[b].has_operational(BuildingType::Wall);
}

std::vector<TileId> find_land_path(const GameState& state, TileId start, TileId goal, NationId mover) {
    const int n = static_cast<int>(state.tiles.size());
    if (start < 0 || goal < 0 || start >= n || goal >= n || start == goal) return {};
    if (state.tiles[start].biome == Biome::Water || state.tiles[goal].biome == Biome::Water) return {};
    if (mover != kNeutralNation && !state.diplomacy.can_enter_territory(mover, state.tiles[goal].owner)) {
        return {};
    }

    const float h_scale = 1.0f / std::max(0.05f, state.avg_tile_radius * 1.65f);
    std::vector<float> g_score(n, std::numeric_limits<float>::infinity());
    std::vector<TileId> came_from(n, kInvalidTile);
    std::vector<uint8_t> closed(n, 0);

    using PQItem = std::pair<float, TileId>;
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> open;

    g_score[start] = 0.0f;
    float h0 = geodesic_dist(state.tiles[start].center, state.tiles[goal].center) * h_scale;
    open.push({h0, start});

    while (!open.empty()) {
        TileId cur = open.top().second;
        open.pop();
        if (closed[cur]) continue;
        closed[cur] = 1;
        if (cur == goal) break;

        const TileState& ct = state.tiles[cur];
        for (size_t i = 0; i < ct.neighbors.size(); ++i) {
            TileId nb = ct.neighbors[i];
            if (nb < 0 || nb >= n || closed[nb]) continue;
            const TileState& nt = state.tiles[nb];
            if (nt.biome == Biome::Water) continue;
            if (mover != kNeutralNation && !state.diplomacy.can_enter_territory(mover, nt.owner)) continue;

            float step_cost = 1.0f;
            if (nt.biome == Biome::Highlands) step_cost += 0.25f;
            // Wall slows both entering and exiting for ALL divisions
            if (ct.has_operational(BuildingType::Wall) || nt.has_operational(BuildingType::Wall)) {
                step_cost += 0.85f;
            }

            float tent_g = g_score[cur] + step_cost;
            if (tent_g < g_score[nb]) {
                g_score[nb] = tent_g;
                came_from[nb] = cur;
                float f = tent_g + geodesic_dist(nt.center, state.tiles[goal].center) * h_scale;
                open.push({f, nb});
            }
        }
    }

    if (came_from[goal] == kInvalidTile) return {};
    std::vector<TileId> path;
    for (TileId c = goal; c != start; c = came_from[c]) {
        path.push_back(c);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

TileId find_adjacent_water_tile(const GameState& state, TileId coastal_tile, TileId prefer_near) {
    const int n = static_cast<int>(state.tiles.size());
    if (coastal_tile < 0 || coastal_tile >= n) return kInvalidTile;
    if (state.tiles[coastal_tile].biome == Biome::Water) return coastal_tile;

    TileId best = kInvalidTile;
    float best_d = std::numeric_limits<float>::infinity();
    bool has_pref = (prefer_near >= 0 && prefer_near < n);
    for (TileId nb : state.tiles[coastal_tile].neighbors) {
        if (nb < 0 || nb >= n || state.tiles[nb].biome != Biome::Water) continue;
        if (!has_pref) return nb;
        float d = geodesic_dist(state.tiles[nb].center, state.tiles[prefer_near].center);
        if (d < best_d) {
            best_d = d;
            best = nb;
        }
    }
    return best;
}

std::vector<TileId> find_naval_path_to_coast(const GameState& state, TileId start_water, TileId coastal_land,
                                             bool& out_already_adjacent) {
    out_already_adjacent = false;
    const int n = static_cast<int>(state.tiles.size());
    if (start_water < 0 || coastal_land < 0 || start_water >= n || coastal_land >= n) return {};
    if (state.tiles[start_water].biome != Biome::Water) return {};
    if (state.tiles[coastal_land].biome == Biome::Water || !state.tiles[coastal_land].is_coastal) return {};

    std::vector<TileId> goal_waters;
    std::vector<uint8_t> is_goal(n, 0);
    for (TileId nb : state.tiles[coastal_land].neighbors) {
        if (nb >= 0 && nb < n && state.tiles[nb].biome == Biome::Water) {
            if (nb == start_water) {
                out_already_adjacent = true;
                return {};
            }
            goal_waters.push_back(nb);
            is_goal[nb] = 1;
        }
    }
    if (goal_waters.empty()) return {};

    const float h_scale = 1.0f / std::max(0.05f, state.avg_tile_radius * 1.65f);
    auto heuristic = [&](TileId tid) -> float {
        float min_d = std::numeric_limits<float>::infinity();
        const Vec3& p = state.tiles[tid].center;
        for (TileId gw : goal_waters) {
            float d = geodesic_dist(p, state.tiles[gw].center);
            if (d < min_d) min_d = d;
        }
        return min_d * h_scale;
    };

    std::vector<float> g_score(n, std::numeric_limits<float>::infinity());
    std::vector<TileId> came_from(n, kInvalidTile);
    std::vector<uint8_t> closed(n, 0);

    using PQItem = std::pair<float, TileId>;
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> open;

    g_score[start_water] = 0.0f;
    open.push({heuristic(start_water), start_water});

    TileId reached = kInvalidTile;
    while (!open.empty()) {
        TileId cur = open.top().second;
        open.pop();
        if (closed[cur]) continue;
        closed[cur] = 1;
        if (is_goal[cur]) { reached = cur; break; }

        for (TileId nb : state.tiles[cur].neighbors) {
            if (nb < 0 || nb >= n || closed[nb]) continue;
            if (state.tiles[nb].biome != Biome::Water) continue; // strictly water only

            float tent_g = g_score[cur] + 1.0f;
            if (tent_g < g_score[nb]) {
                g_score[nb] = tent_g;
                came_from[nb] = cur;
                open.push({tent_g + heuristic(nb), nb});
            }
        }
    }

    if (reached == kInvalidTile) return {};
    std::vector<TileId> path;
    for (TileId c = reached; c != start_water; c = came_from[c]) {
        path.push_back(c);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

std::vector<TileId> find_naval_path(const GameState& state, TileId start, TileId goal) {
    const int n = static_cast<int>(state.tiles.size());
    if (start < 0 || goal < 0 || start >= n || goal >= n || start == goal) return {};
    if (state.tiles[start].biome != Biome::Water) return {};

    if (state.tiles[goal].biome != Biome::Water) {
        if (!state.tiles[goal].is_coastal) return {};
        bool adj = false;
        return find_naval_path_to_coast(state, start, goal, adj);
    }

    const float h_scale = 1.0f / std::max(0.05f, state.avg_tile_radius * 1.65f);
    std::vector<float> g_score(n, std::numeric_limits<float>::infinity());
    std::vector<TileId> came_from(n, kInvalidTile);
    std::vector<uint8_t> closed(n, 0);

    using PQItem = std::pair<float, TileId>;
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> open;

    g_score[start] = 0.0f;
    open.push({geodesic_dist(state.tiles[start].center, state.tiles[goal].center) * h_scale, start});

    while (!open.empty()) {
        TileId cur = open.top().second;
        open.pop();
        if (closed[cur]) continue;
        closed[cur] = 1;
        if (cur == goal) break;

        for (TileId nb : state.tiles[cur].neighbors) {
            if (nb < 0 || nb >= n || closed[nb]) continue;
            if (state.tiles[nb].biome != Biome::Water) continue; // strictly water only

            float tent_g = g_score[cur] + 1.0f;
            if (tent_g < g_score[nb]) {
                g_score[nb] = tent_g;
                came_from[nb] = cur;
                float f = tent_g + geodesic_dist(state.tiles[nb].center, state.tiles[goal].center) * h_scale;
                open.push({f, nb});
            }
        }
    }

    if (came_from[goal] == kInvalidTile) return {};
    std::vector<TileId> path;
    for (TileId c = goal; c != start; c = came_from[c]) {
        path.push_back(c);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

std::vector<TileId> find_air_route(const GameState& state, TileId start, TileId goal) {
    const int n = static_cast<int>(state.tiles.size());
    if (start < 0 || goal < 0 || start >= n || goal >= n) return {};
    if (start == goal) return {start};

    std::vector<TileId> route;
    route.push_back(start);
    std::unordered_set<TileId> visited;
    visited.insert(start);

    TileId cur = start;
    const Vec3& goal_pos = state.tiles[goal].center;
    for (int step = 0; step < 140 && cur != goal; ++step) {
        TileId best_nb = kInvalidTile;
        float best_d = 1e9f;
        for (TileId nb : state.tiles[cur].neighbors) {
            if (nb < 0 || nb >= n || visited.count(nb)) continue;
            float d = geodesic_dist(state.tiles[nb].center, goal_pos);
            if (d < best_d) {
                best_d = d;
                best_nb = nb;
            }
        }
        if (best_nb == kInvalidTile) break;
        route.push_back(best_nb);
        visited.insert(best_nb);
        cur = best_nb;
    }
    if (route.back() != goal) route.push_back(goal);
    return route;
}

Vec3 compute_ship_sphere_pos(const GameState& state, const NavalUnit& ship) {
    const TileId n_tiles = static_cast<TileId>(state.tiles.size());
    if (ship.current_tile < 0 || ship.current_tile >= n_tiles) return {0.0f, 1.0f, 0.0f};

    // Moving ships sharing the same transit edge spread laterally in formation
    if (ship.next_tile >= 0 && ship.next_tile < n_tiles) {
        std::vector<NavalUnitId> group;
        for (const auto& s : state.naval_units) {
            if (s.hp <= 0.0f) continue;
            if (s.current_tile == ship.current_tile && s.next_tile == ship.next_tile) {
                group.push_back(s.id);
            }
        }
        std::sort(group.begin(), group.end());
        size_t idx = 0;
        for (size_t i = 0; i < group.size(); ++i) {
            if (group[i] == ship.id) { idx = i; break; }
        }
        const Vec3& a = state.tiles[ship.current_tile].center;
        const Vec3& b = state.tiles[ship.next_tile].center;
        Vec3 base = slerp_unit(a, b, clamp_val(ship.move_progress, 0.0f, 1.0f));
        if (group.size() <= 1) return base;

        Vec3 dir = b - a;
        dir = dir - base * dir.dot(base);
        if (dir.len_sq() < 1e-8f) return base;
        dir = dir.normalized();
        Vec3 side = base.cross(dir).normalized();
        float lane = (static_cast<float>(idx) - 0.5f * static_cast<float>(group.size() - 1)) *
                     state.avg_tile_radius * 0.24f;
        return (base + side * lane).normalized();
    }

    // Stationary ships on the same water hex spread on a ring strictly inside the hex
    std::vector<NavalUnitId> group;
    for (const auto& s : state.naval_units) {
        if (s.hp <= 0.0f || s.next_tile >= 0) continue;
        if (s.current_tile == ship.current_tile) {
            group.push_back(s.id);
        }
    }
    std::sort(group.begin(), group.end());
    size_t idx = 0;
    for (size_t i = 0; i < group.size(); ++i) {
        if (group[i] == ship.id) { idx = i; break; }
    }
    const size_t cnt = group.size();
    const Vec3& c = state.tiles[ship.current_tile].center;
    if (cnt <= 1) {
        if (ship.path.empty() && ship.home_tile >= 0 && ship.home_tile < n_tiles &&
            find_edge_index(state.tiles[ship.current_tile], ship.home_tile) >= 0) {
            return slerp_unit(c, state.tiles[ship.home_tile].center, 0.22f);
        }
        return c;
    }

    Vec3 ref = (std::abs(c.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    Vec3 tx = ref.cross(c).normalized();
    Vec3 ty = c.cross(tx).normalized();

    float ring_r = 0.0f;
    float ang = 0.0f;
    if (cnt <= 6) {
        ring_r = state.avg_tile_radius * (cnt == 2 ? 0.30f : (cnt == 3 ? 0.35f : 0.40f));
        ang = kTwoPi * (static_cast<float>(idx) / static_cast<float>(cnt)) + 0.35f;
    } else if (idx < 6) {
        ring_r = state.avg_tile_radius * 0.42f;
        ang = kTwoPi * (static_cast<float>(idx) / 6.0f) + 0.35f;
    } else {
        size_t inner_cnt = cnt - 6;
        size_t inner_idx = idx - 6;
        ring_r = state.avg_tile_radius * 0.22f;
        ang = kTwoPi * (static_cast<float>(inner_idx) / static_cast<float>(inner_cnt)) + 0.85f;
    }
    return (c + (tx * std::cos(ang) + ty * std::sin(ang)) * ring_r).normalized();
}

int hex_graph_distance(const GameState& state, TileId a, TileId b, int max_dist) {
    const int n = static_cast<int>(state.tiles.size());
    if (a < 0 || b < 0 || a >= n || b >= n) return max_dist + 1;
    if (a == b) return 0;

    std::queue<std::pair<TileId, int>> q;
    std::vector<TileId> seen;
    seen.reserve(32);
    q.push({a, 0});
    seen.push_back(a);

    auto was_seen = [&](TileId t) {
        for (TileId s : seen) if (s == t) return true;
        return false;
    };

    while (!q.empty()) {
        auto [cur, dist] = q.front();
        q.pop();
        if (dist >= max_dist) continue;
        for (TileId nb : state.tiles[cur].neighbors) {
            if (nb == b) return dist + 1;
            if (nb >= 0 && nb < n && !was_seen(nb)) {
                seen.push_back(nb);
                q.push({nb, dist + 1});
            }
        }
    }
    return max_dist + 1;
}

bool has_sea_route(const GameState& state, TileId port_a, TileId port_b) {
    const int n = static_cast<int>(state.tiles.size());
    if (port_a < 0 || port_b < 0 || port_a >= n || port_b >= n) return false;
    if (!state.tiles[port_a].is_coastal || !state.tiles[port_b].is_coastal) return false;

    std::vector<uint8_t> visited(n, 0);
    std::queue<TileId> q;
    for (TileId nb : state.tiles[port_a].neighbors) {
        if (nb >= 0 && nb < n && state.tiles[nb].biome == Biome::Water && !visited[nb]) {
            visited[nb] = 1;
            q.push(nb);
        }
    }
    while (!q.empty()) {
        TileId cur = q.front();
        q.pop();
        for (TileId nb : state.tiles[cur].neighbors) {
            if (nb == port_b) return true;
            if (nb >= 0 && nb < n && state.tiles[nb].biome == Biome::Water && !visited[nb]) {
                visited[nb] = 1;
                q.push(nb);
            }
        }
    }
    return false;
}

} // namespace ch
