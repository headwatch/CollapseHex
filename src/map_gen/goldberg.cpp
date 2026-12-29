#include "map_gen/goldberg.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <unordered_map>

namespace ch {

namespace {

struct QuantKey {
    int32_t x, y, z;
    bool operator==(const QuantKey& o) const {
        return x == o.x && y == o.y && z == o.z;
    }
};

struct QuantKeyHash {
    size_t operator()(const QuantKey& k) const noexcept {
        uint64_t h = static_cast<uint64_t>(k.x) * 73856093ULL ^
                     static_cast<uint64_t>(k.y) * 19349663ULL ^
                     static_cast<uint64_t>(k.z) * 83492791ULL;
        return static_cast<size_t>(h);
    }
};

struct Tri {
    int a, b, c;
};

struct EdgeKey {
    int u, v;
    EdgeKey(int a, int b) : u(std::min(a, b)), v(std::max(a, b)) {}
    bool operator==(const EdgeKey& o) const { return u == o.u && v == o.v; }
};

struct EdgeKeyHash {
    size_t operator()(const EdgeKey& e) const noexcept {
        return (static_cast<uint64_t>(e.u) << 32) ^ static_cast<uint64_t>(e.v);
    }
};

struct IcoData {
    std::vector<Vec3> verts;
    std::vector<Tri> tris;
};

IcoData build_icosahedron() {
    IcoData ico;
    const float t = (1.0f + std::sqrt(5.0f)) * 0.5f;
    const Vec3 raw[12] = {
        {-1,  t,  0}, { 1,  t,  0}, {-1, -t,  0}, { 1, -t,  0},
        { 0, -1,  t}, { 0,  1,  t}, { 0, -1, -t}, { 0,  1, -t},
        { t,  0, -1}, { t,  0,  1}, {-t,  0, -1}, {-t,  0,  1}
    };
    ico.verts.reserve(12);
    for (const auto& v : raw) ico.verts.push_back(v.normalized());

    const int faces[20][3] = {
        {0, 11, 5},  {0, 5, 1},   {0, 1, 7},   {0, 7, 10}, {0, 10, 11},
        {1, 5, 9},   {5, 11, 4},  {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
        {3, 9, 4},   {3, 4, 2},   {3, 2, 6},   {3, 6, 8},  {3, 8, 9},
        {4, 9, 5},   {2, 4, 11},  {6, 2, 10},  {8, 6, 7},  {9, 8, 1}
    };

    ico.tris.reserve(20);
    for (const auto& f : faces) {
        Tri tri{f[0], f[1], f[2]};
        // Ensure strictly outward CCW winding
        Vec3 n = (ico.verts[tri.b] - ico.verts[tri.a]).cross(ico.verts[tri.c] - ico.verts[tri.a]);
        Vec3 c = ico.verts[tri.a] + ico.verts[tri.b] + ico.verts[tri.c];
        if (n.dot(c) < 0.0f) std::swap(tri.b, tri.c);
        ico.tris.push_back(tri);
    }
    return ico;
}

} // namespace

GoldbergMesh generate_goldberg(int freq_n) {
    if (freq_n < 2) freq_n = 2;
    GoldbergMesh mesh;
    mesh.freq_n = freq_n;

    IcoData ico = build_icosahedron();

    // Subdivide each icosahedron face with frequency n and weld vertices via spatial hash
    std::vector<Vec3> verts;
    std::vector<Tri> tris;
    std::unordered_map<QuantKey, int, QuantKeyHash> vert_map;
    constexpr float kScale = 10000.0f;

    auto get_or_add = [&](const Vec3& p_in) -> int {
        Vec3 p = p_in.normalized();
        int qx = static_cast<int>(std::llround(p.x * kScale));
        int qy = static_cast<int>(std::llround(p.y * kScale));
        int qz = static_cast<int>(std::llround(p.z * kScale));
        QuantKey exact{qx, qy, qz};
        auto it = vert_map.find(exact);
        if (it != vert_map.end()) return it->second;

        // Check immediate neighbors to prevent rounding boundary splits
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    if (dx == 0 && dy == 0 && dz == 0) continue;
                    auto nit = vert_map.find({qx + dx, qy + dy, qz + dz});
                    if (nit != vert_map.end()) {
                        if ((verts[nit->second] - p).len_sq() < 1e-6f) {
                            return nit->second;
                        }
                    }
                }
            }
        }
        int id = static_cast<int>(verts.size());
        verts.push_back(p);
        vert_map.emplace(exact, id);
        return id;
    };

    const int n = freq_n;
    std::vector<std::vector<int>> grid(n + 1);
    for (int i = 0; i <= n; ++i) grid[i].resize(n - i + 1);

    for (const Tri& f : ico.tris) {
        const Vec3& va = ico.verts[f.a];
        const Vec3& vb = ico.verts[f.b];
        const Vec3& vc = ico.verts[f.c];
        for (int i = 0; i <= n; ++i) {
            for (int j = 0; j <= n - i; ++j) {
                int k = n - i - j;
                float u = static_cast<float>(i) / static_cast<float>(n);
                float v = static_cast<float>(j) / static_cast<float>(n);
                float w = static_cast<float>(k) / static_cast<float>(n);
                Vec3 p = va * w + vb * u + vc * v;
                grid[i][j] = get_or_add(p);
            }
        }
        auto push_tri = [&](int a, int b, int c) {
            Vec3 normal = (verts[b] - verts[a]).cross(verts[c] - verts[a]);
            Vec3 mid = verts[a] + verts[b] + verts[c];
            if (normal.dot(mid) < 0.0f) std::swap(b, c);
            tris.push_back({a, b, c});
        };
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n - i; ++j) {
                push_tri(grid[i][j], grid[i + 1][j], grid[i][j + 1]);
                if (i + j + 1 < n) {
                    push_tri(grid[i + 1][j], grid[i + 1][j + 1], grid[i][j + 1]);
                }
            }
        }
    }

    const int num_verts = static_cast<int>(verts.size());
    const int num_tris = static_cast<int>(tris.size());

    // Build vertex -> incident triangle list and edge -> incident triangles
    std::vector<std::vector<int>> v_tris(num_verts);
    std::unordered_map<EdgeKey, std::pair<int, int>, EdgeKeyHash> edge_tris;
    edge_tris.reserve(static_cast<size_t>(num_tris) * 2);

    auto add_edge_tri = [&](int u, int v, int t_idx) {
        EdgeKey ek(u, v);
        auto it = edge_tris.find(ek);
        if (it == edge_tris.end()) {
            edge_tris.emplace(ek, std::make_pair(t_idx, -1));
        } else {
            it->second.second = t_idx;
        }
    };

    for (int t = 0; t < num_tris; ++t) {
        const Tri& tr = tris[t];
        v_tris[tr.a].push_back(t);
        v_tris[tr.b].push_back(t);
        v_tris[tr.c].push_back(t);
        add_edge_tri(tr.a, tr.b, t);
        add_edge_tri(tr.b, tr.c, t);
        add_edge_tri(tr.c, tr.a, t);
    }

    // Light spherical centroid relaxation of primal vertices for uniform dual cells
    std::vector<Vec3> relaxed_verts = verts;
    std::vector<std::vector<int>> v_neighbors(num_verts);
    for (const auto& kv : edge_tris) {
        v_neighbors[kv.first.u].push_back(kv.first.v);
        v_neighbors[kv.first.v].push_back(kv.first.u);
    }
    for (int iter = 0; iter < 2; ++iter) {
        std::vector<Vec3> next = relaxed_verts;
        for (int i = 0; i < num_verts; ++i) {
            if (v_neighbors[i].empty()) continue;
            Vec3 avg{0, 0, 0};
            for (int nb : v_neighbors[i]) avg += relaxed_verts[nb];
            avg = avg / static_cast<float>(v_neighbors[i].size());
            next[i] = lerp(relaxed_verts[i], avg, 0.35f).normalized();
        }
        relaxed_verts.swap(next);
    }

    // Dual corners are centroids of primal triangles projected to unit sphere
    std::vector<Vec3> tri_centers(num_tris);
    for (int t = 0; t < num_tris; ++t) {
        const Tri& tr = tris[t];
        tri_centers[t] = (relaxed_verts[tr.a] + relaxed_verts[tr.b] + relaxed_verts[tr.c]).normalized();
    }

    // Build dual tiles sorted strictly CCW around center, keeping neighbors edge-aligned
    mesh.tiles.resize(num_verts);
    int pent_count = 0;
    float radius_sum = 0.0f;
    int radius_cnt = 0;

    for (int v = 0; v < num_verts; ++v) {
        HexTileGeom tile;
        tile.id = v;
        tile.center = relaxed_verts[v];

        // Local tangent basis (right, up) with center pointing outward (+Z)
        Vec3 ref = std::abs(tile.center.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
        Vec3 tangent_x = ref.cross(tile.center).normalized();
        Vec3 tangent_y = tile.center.cross(tangent_x).normalized();

        struct CornerEntry {
            int tri_idx;
            float angle;
            Vec3 pos;
        };
        std::vector<CornerEntry> entries;
        entries.reserve(v_tris[v].size());
        for (int t_idx : v_tris[v]) {
            Vec3 p = tri_centers[t_idx];
            Vec3 d = p - tile.center;
            float ang = std::atan2(d.dot(tangent_y), d.dot(tangent_x));
            entries.push_back({t_idx, ang, p});
        }
        std::sort(entries.begin(), entries.end(), [](const CornerEntry& a, const CornerEntry& b) {
            return a.angle < b.angle;
        });

        const int deg = static_cast<int>(entries.size());
        tile.is_pentagon = (deg == 5);
        if (tile.is_pentagon) ++pent_count;

        tile.corners.resize(deg);
        tile.neighbors.resize(deg, kInvalidTile);

        for (int i = 0; i < deg; ++i) {
            tile.corners[i] = entries[i].pos;
            radius_sum += (entries[i].pos - tile.center).len();
            ++radius_cnt;
        }

        // For each edge corners[i] -> corners[(i+1)%deg], find shared primal vertex != v across triangles t0 and t1
        for (int i = 0; i < deg; ++i) {
            const Tri& t0 = tris[entries[i].tri_idx];
            const Tri& t1 = tris[entries[(i + 1) % deg].tri_idx];
            int t0v[3] = {t0.a, t0.b, t0.c};
            int t1v[3] = {t1.a, t1.b, t1.c};
            int shared_nb = kInvalidTile;
            for (int a : t0v) {
                if (a == v) continue;
                for (int b : t1v) {
                    if (a == b) {
                        shared_nb = a;
                        break;
                    }
                }
                if (shared_nb != kInvalidTile) break;
            }
            tile.neighbors[i] = shared_nb;
        }

        // Verify strictly positive CCW signed area from outside
        if (deg >= 3) {
            Vec3 e1 = tile.corners[1] - tile.corners[0];
            Vec3 e2 = tile.corners[2] - tile.corners[0];
            if (e1.cross(e2).dot(tile.center) < 0.0f) {
                std::reverse(tile.corners.begin(), tile.corners.end());
                std::vector<TileId> rev_nb(deg);
                for (int i = 0; i < deg; ++i) {
                    // Edge reversed[i] -> reversed[i+1] corresponds to old edge (deg-2-i) -> (deg-1-i)
                    int old_edge = (deg - 2 - i + deg) % deg;
                    rev_nb[i] = tile.neighbors[old_edge];
                }
                tile.neighbors.swap(rev_nb);
            }
        }

        mesh.tiles[v] = std::move(tile);
    }

    mesh.pentagon_count = pent_count;
    mesh.avg_tile_radius = radius_cnt > 0 ? radius_sum / static_cast<float>(radius_cnt) : 0.1f;

    assert(static_cast<int>(mesh.tiles.size()) == 10 * freq_n * freq_n + 2);
    assert(pent_count == 12);

    return mesh;
}

} // namespace ch
