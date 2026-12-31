#pragma once

#include "core/math.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace ch::mods {

constexpr size_t kMaxModMeshVerts = 4096;
constexpr size_t kMaxModMeshTris = 4096;
constexpr size_t kMaxModMeshFileBytes = 2u * 1024u * 1024u;

struct ModMeshTri {
    Vec3 p0, p1, p2;
    Vec3 n0, n1, n2;
};

struct ModMeshData {
    std::string id;
    std::vector<ModMeshTri> tris;
};

// Parses an ASCII Wavefront .obj safely (bounds-checked, finite floats, fan-triangulated,
// centered horizontally at (0, 0) with min_y = 0 and uniform max horizontal/vertical radius <= 1).
bool load_obj_mesh_safe(const std::string& path, ModMeshData& out_mesh, std::string* out_err = nullptr);

} // namespace ch::mods
