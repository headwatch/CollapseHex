#include "mods/mod_mesh.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace ch::mods {

namespace {

bool parse_obj_index(const std::string& tok, int& out_v, int& out_vn, bool& has_vn) {
    out_v = 0;
    out_vn = 0;
    has_vn = false;
    if (tok.empty()) return false;

    size_t s1 = tok.find('/');
    std::string sv = (s1 == std::string::npos) ? tok : tok.substr(0, s1);
    if (sv.empty()) return false;
    char* endp = nullptr;
    long v = std::strtol(sv.c_str(), &endp, 10);
    if (!endp || *endp != '\0' || v == 0) return false;
    out_v = static_cast<int>(v);

    if (s1 != std::string::npos) {
        size_t s2 = tok.find('/', s1 + 1);
        if (s2 != std::string::npos && s2 + 1 < tok.size()) {
            std::string svn = tok.substr(s2 + 1);
            char* endn = nullptr;
            long vn = std::strtol(svn.c_str(), &endn, 10);
            if (!endn || *endn != '\0' || vn == 0) return false;
            out_vn = static_cast<int>(vn);
            has_vn = true;
        }
    }
    return true;
}

bool resolve_obj_index(int raw_idx, size_t count, size_t& out_idx) {
    if (raw_idx > 0) {
        size_t idx = static_cast<size_t>(raw_idx - 1);
        if (idx >= count) return false;
        out_idx = idx;
        return true;
    }
    if (raw_idx < 0) {
        int resolved = static_cast<int>(count) + raw_idx;
        if (resolved < 0 || static_cast<size_t>(resolved) >= count) return false;
        out_idx = static_cast<size_t>(resolved);
        return true;
    }
    return false;
}

bool is_finite_vec3(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

} // namespace

bool load_obj_mesh_safe(const std::string& path, ModMeshData& out_mesh, std::string* out_err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p(path);
    if (!fs::exists(p, ec) || !fs::is_regular_file(p, ec) || fs::is_symlink(p, ec)) {
        if (out_err) *out_err = "OBJ file missing or not a regular file";
        return false;
    }
    auto sz = fs::file_size(p, ec);
    if (ec || sz == 0 || sz > kMaxModMeshFileBytes) {
        if (out_err) *out_err = "OBJ file empty or exceeds 2 MB limit";
        return false;
    }

    std::ifstream f(p, std::ios::binary);
    if (!f.is_open()) {
        if (out_err) *out_err = "Failed to open OBJ file";
        return false;
    }

    std::vector<Vec3> verts;
    std::vector<Vec3> norms;
    std::vector<ModMeshTri> tris;
    std::string line;
    while (std::getline(f, line)) {
        if (line.size() > 4096) {
            if (out_err) *out_err = "OBJ line exceeds safe length limit";
            return false;
        }
        size_t start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t' || line[start] == '\r')) ++start;
        if (start >= line.size() || line[start] == '#') continue;

        std::istringstream iss(line.substr(start));
        std::string head;
        iss >> head;
        if (head == "v") {
            if (verts.size() >= kMaxModMeshVerts) {
                if (out_err) *out_err = "OBJ exceeds maximum vertex count (4096)";
                return false;
            }
            Vec3 v{};
            if (!(iss >> v.x >> v.y >> v.z) || !is_finite_vec3(v)) {
                if (out_err) *out_err = "Invalid vertex coordinates in OBJ";
                return false;
            }
            verts.push_back(v);
        } else if (head == "vn") {
            if (norms.size() >= kMaxModMeshVerts * 2) continue;
            Vec3 n{};
            if (!(iss >> n.x >> n.y >> n.z) || !is_finite_vec3(n)) {
                if (out_err) *out_err = "Invalid normal vector in OBJ";
                return false;
            }
            norms.push_back(n.len_sq() > 1e-12f ? n.normalized() : Vec3{0.0f, 1.0f, 0.0f});
        } else if (head == "f") {
            struct FaceRef { size_t vi = 0; size_t ni = 0; bool has_n = false; };
            std::vector<FaceRef> refs;
            std::string tok;
            while (iss >> tok) {
                int rv = 0, rn = 0;
                bool hn = false;
                if (!parse_obj_index(tok, rv, rn, hn)) {
                    if (out_err) *out_err = "Malformed face index in OBJ";
                    return false;
                }
                FaceRef fr;
                if (!resolve_obj_index(rv, verts.size(), fr.vi)) {
                    if (out_err) *out_err = "OBJ vertex index out of bounds";
                    return false;
                }
                if (hn) {
                    if (!resolve_obj_index(rn, norms.size(), fr.ni)) {
                        if (out_err) *out_err = "OBJ normal index out of bounds";
                        return false;
                    }
                    fr.has_n = true;
                }
                refs.push_back(fr);
                if (refs.size() > 64) {
                    if (out_err) *out_err = "OBJ face polygon too large";
                    return false;
                }
            }
            if (refs.size() < 3) continue;
            for (size_t i = 1; i + 1 < refs.size(); ++i) {
                if (tris.size() >= kMaxModMeshTris) {
                    if (out_err) *out_err = "OBJ exceeds maximum triangle count (4096)";
                    return false;
                }
                const auto& r0 = refs[0];
                const auto& r1 = refs[i];
                const auto& r2 = refs[i + 1];
                ModMeshTri tri;
                tri.p0 = verts[r0.vi];
                tri.p1 = verts[r1.vi];
                tri.p2 = verts[r2.vi];
                Vec3 face_n = (tri.p1 - tri.p0).cross(tri.p2 - tri.p0);
                if (face_n.len_sq() > 1e-12f) face_n = face_n.normalized();
                else face_n = {0.0f, 1.0f, 0.0f};
                tri.n0 = r0.has_n ? norms[r0.ni] : face_n;
                tri.n1 = r1.has_n ? norms[r1.ni] : face_n;
                tri.n2 = r2.has_n ? norms[r2.ni] : face_n;
                tris.push_back(tri);
            }
        }
    }

    if (tris.empty()) {
        if (out_err) *out_err = "OBJ contains no valid triangles";
        return false;
    }

    float min_x = tris[0].p0.x, max_x = min_x;
    float min_y = tris[0].p0.y, max_y = min_y;
    float min_z = tris[0].p0.z, max_z = min_z;
    auto expand = [&](const Vec3& p) {
        min_x = std::min(min_x, p.x); max_x = std::max(max_x, p.x);
        min_y = std::min(min_y, p.y); max_y = std::max(max_y, p.y);
        min_z = std::min(min_z, p.z); max_z = std::max(max_z, p.z);
    };
    for (const auto& t : tris) {
        expand(t.p0);
        expand(t.p1);
        expand(t.p2);
    }

    float cx = 0.5f * (min_x + max_x);
    float cz = 0.5f * (min_z + max_z);
    float max_r = 1e-5f;
    auto upd_r = [&](const Vec3& p) {
        float rx = p.x - cx;
        float ry = p.y - min_y;
        float rz = p.z - cz;
        max_r = std::max(max_r, std::sqrt(rx * rx + ry * ry + rz * rz));
    };
    for (const auto& t : tris) {
        upd_r(t.p0);
        upd_r(t.p1);
        upd_r(t.p2);
    }
    float inv_scale = 1.0f / max_r;
    auto norm_pt = [&](Vec3& p) {
        p.x = (p.x - cx) * inv_scale;
        p.y = (p.y - min_y) * inv_scale;
        p.z = (p.z - cz) * inv_scale;
    };
    for (auto& t : tris) {
        norm_pt(t.p0);
        norm_pt(t.p1);
        norm_pt(t.p2);
    }

    out_mesh.tris = std::move(tris);
    return true;
}

} // namespace ch::mods
