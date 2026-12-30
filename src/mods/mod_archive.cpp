#include "mods/mod_archive.hpp"
#include "core/crypto.hpp"
#include "core/serialize.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ch::mods {

namespace fs = std::filesystem;

namespace {

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// ---------- Pure-C++ RFC 1951 Inflate (stored, fixed Huffman, dynamic Huffman) ----------

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t byte_pos = 0;
    uint64_t bit_buf = 0;
    int bit_cnt = 0;

    void fill() {
        while (bit_cnt <= 56 && byte_pos < size) {
            bit_buf |= static_cast<uint64_t>(data[byte_pos++]) << bit_cnt;
            bit_cnt += 8;
        }
    }

    bool need(int n) {
        fill();
        return bit_cnt >= n;
    }

    uint32_t peek(int n) {
        fill();
        return static_cast<uint32_t>(bit_buf & ((1ULL << n) - 1ULL));
    }

    void consume(int n) {
        bit_buf >>= n;
        bit_cnt -= n;
    }

    bool read_bits(int n, uint32_t& out) {
        if (!need(n)) return false;
        out = peek(n);
        consume(n);
        return true;
    }

    void align_byte() {
        int drop = bit_cnt & 7;
        if (drop > 0) consume(drop);
    }

    bool read_aligned_bytes(uint8_t* dst, size_t n) {
        align_byte();
        for (size_t i = 0; i < n; ++i) {
            if (bit_cnt >= 8) {
                dst[i] = static_cast<uint8_t>(bit_buf & 0xFFu);
                consume(8);
            } else if (byte_pos < size) {
                dst[i] = data[byte_pos++];
            } else {
                return false;
            }
        }
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<int> symbols;

    bool build(const int* lengths, int num_syms) {
        count.fill(0);
        int max_len = 0;
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] < 0 || lengths[i] > kMaxBits) return false;
            count[static_cast<size_t>(lengths[i])]++;
            if (lengths[i] > max_len) max_len = lengths[i];
        }
        if (count[0] == num_syms) {
            symbols.clear();
            return true;
        }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[static_cast<size_t>(len)];
            if (left < 0) return false;
        }
        std::array<int, kMaxBits + 1> offs{};
        int off = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            offs[static_cast<size_t>(len)] = off;
            off += count[static_cast<size_t>(len)];
        }
        symbols.assign(static_cast<size_t>(off), 0);
        for (int sym = 0; sym < num_syms; ++sym) {
            int l = lengths[sym];
            if (l != 0) {
                symbols[static_cast<size_t>(offs[static_cast<size_t>(l)]++)] = sym;
            }
        }
        return true;
    }

    bool decode(BitReader& br, int& out_sym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int c = count[static_cast<size_t>(len)];
            if (code - c < first) {
                size_t si = static_cast<size_t>(index + (code - first));
                if (si >= symbols.size()) return false;
                out_sym = symbols[si];
                return true;
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return false;
    }
};

bool inflate_codes(BitReader& br, const HuffTable& litlen, const HuffTable& dist,
                   std::vector<uint8_t>& out, size_t max_out) {
    static constexpr int kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr int kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        int sym = 0;
        if (!litlen.decode(br, sym)) return false;
        if (sym < 256) {
            if (out.size() >= max_out) return false;
            out.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            int li = sym - 257;
            if (li < 0 || li >= 29) return false;
            uint32_t ex = 0;
            if (kLenExtra[li] > 0 && !br.read_bits(kLenExtra[li], ex)) return false;
            size_t len = static_cast<size_t>(kLenBase[li]) + ex;

            int dsym = 0;
            if (!dist.decode(br, dsym)) return false;
            if (dsym < 0 || dsym >= 30) return false;
            uint32_t dex = 0;
            if (kDistExtra[dsym] > 0 && !br.read_bits(kDistExtra[dsym], dex)) return false;
            size_t distance = static_cast<size_t>(kDistBase[dsym]) + dex;
            if (distance == 0 || distance > out.size() || out.size() + len > max_out) return false;

            for (size_t i = 0; i < len; ++i) {
                uint8_t b = out[out.size() - distance];
                out.push_back(b);
            }
        }
    }
}

bool inflate_deflate(const uint8_t* src, size_t src_len,
                     std::vector<uint8_t>& out, size_t expected_len, size_t max_out) {
    out.clear();
    if (expected_len > max_out) return false;
    out.reserve(std::min(expected_len, max_out));

    BitReader br;
    br.data = src;
    br.size = src_len;

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) return false;

        if (btype == 0) {
            uint8_t hdr[4]{};
            if (!br.read_aligned_bytes(hdr, 4)) return false;
            uint16_t len = rd_u16(hdr);
            uint16_t nlen = rd_u16(hdr + 2);
            if ((len ^ nlen) != 0xFFFFu) return false;
            if (out.size() + len > max_out) return false;
            size_t start = out.size();
            out.resize(start + len);
            if (len > 0 && !br.read_aligned_bytes(out.data() + start, len)) return false;
        } else if (btype == 1) {
            int llengths[288];
            for (int i = 0; i <= 143; ++i) llengths[i] = 8;
            for (int i = 144; i <= 255; ++i) llengths[i] = 9;
            for (int i = 256; i <= 279; ++i) llengths[i] = 7;
            for (int i = 280; i <= 287; ++i) llengths[i] = 8;
            int dlengths[32];
            for (int i = 0; i < 32; ++i) dlengths[i] = 5;
            HuffTable lt, dt;
            if (!lt.build(llengths, 288) || !dt.build(dlengths, 32)) return false;
            if (!inflate_codes(br, lt, dt, out, max_out)) return false;
        } else if (btype == 2) {
            static constexpr int kOrder[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            uint32_t hlit_r = 0, hdist_r = 0, hclen_r = 0;
            if (!br.read_bits(5, hlit_r) || !br.read_bits(5, hdist_r) || !br.read_bits(4, hclen_r)) return false;
            int nlen = static_cast<int>(hlit_r) + 257;
            int ndist = static_cast<int>(hdist_r) + 1;
            int ncode = static_cast<int>(hclen_r) + 4;
            if (nlen > 286 || ndist > 30) return false;

            int clen[19]{};
            for (int i = 0; i < ncode; ++i) {
                uint32_t v = 0;
                if (!br.read_bits(3, v)) return false;
                clen[kOrder[i]] = static_cast<int>(v);
            }
            HuffTable ct;
            if (!ct.build(clen, 19)) return false;

            int all_len[320]{};
            int idx = 0;
            while (idx < nlen + ndist) {
                int sym = 0;
                if (!ct.decode(br, sym)) return false;
                if (sym < 16) {
                    all_len[idx++] = sym;
                } else {
                    int rep_val = 0;
                    uint32_t extra = 0;
                    int rep = 0;
                    if (sym == 16) {
                        if (idx == 0 || !br.read_bits(2, extra)) return false;
                        rep_val = all_len[idx - 1];
                        rep = 3 + static_cast<int>(extra);
                    } else if (sym == 17) {
                        if (!br.read_bits(3, extra)) return false;
                        rep = 3 + static_cast<int>(extra);
                    } else if (sym == 18) {
                        if (!br.read_bits(7, extra)) return false;
                        rep = 11 + static_cast<int>(extra);
                    } else {
                        return false;
                    }
                    if (idx + rep > nlen + ndist) return false;
                    for (int k = 0; k < rep; ++k) all_len[idx++] = rep_val;
                }
            }
            HuffTable lt, dt;
            if (!lt.build(all_len, nlen) || !dt.build(all_len + nlen, ndist)) return false;
            if (!inflate_codes(br, lt, dt, out, max_out)) return false;
        } else {
            return false;
        }
    } while (!bfinal);
    return true;
}

bool read_zip_bundle(const fs::path& zip_path, ModBundle& out_bundle, std::string* out_err) {
    std::error_code ec;
    auto fsz = fs::file_size(zip_path, ec);
    if (ec || fsz < 22 || fsz > kMaxModTotalBytes * 2) {
        if (out_err) *out_err = "Invalid archive size";
        return false;
    }
    std::ifstream in(zip_path, std::ios::binary);
    if (!in.is_open()) {
        if (out_err) *out_err = "Cannot open archive file";
        return false;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(fsz));
    if (!in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(fsz))) {
        if (out_err) *out_err = "Failed reading archive file";
        return false;
    }

    // Locate End of Central Directory (EOCD)
    size_t search_start = (raw.size() > 65557) ? (raw.size() - 65557) : 0;
    size_t eocd = raw.size();
    for (size_t i = raw.size() - 22 + 1; i-- > search_start; ) {
        if (rd_u32(raw.data() + i) == 0x06054B50u) {
            eocd = i;
            break;
        }
    }
    if (eocd == raw.size()) {
        if (out_err) *out_err = "Archive is not a valid ZIP/.collexmod file";
        return false;
    }

    uint16_t entry_count = rd_u16(raw.data() + eocd + 10);
    uint32_t cd_size = rd_u32(raw.data() + eocd + 12);
    uint32_t cd_off = rd_u32(raw.data() + eocd + 16);
    if (entry_count == 0 || entry_count > kMaxModFiles * 2 ||
        static_cast<size_t>(cd_off) + cd_size > raw.size()) {
        if (out_err) *out_err = "Invalid ZIP central directory";
        return false;
    }

    struct RawEntry {
        std::string name;
        std::vector<uint8_t> bytes;
    };
    std::vector<RawEntry> extracted;
    size_t total_uncompressed = 0;
    size_t pos = cd_off;

    for (uint16_t i = 0; i < entry_count; ++i) {
        if (pos + 46 > raw.size() || rd_u32(raw.data() + pos) != 0x02014B50u) {
            if (out_err) *out_err = "Corrupt ZIP central directory entry";
            return false;
        }
        uint16_t method = rd_u16(raw.data() + pos + 10);
        uint32_t crc = rd_u32(raw.data() + pos + 16);
        uint32_t comp_sz = rd_u32(raw.data() + pos + 20);
        uint32_t uncomp_sz = rd_u32(raw.data() + pos + 24);
        uint16_t name_len = rd_u16(raw.data() + pos + 28);
        uint16_t extra_len = rd_u16(raw.data() + pos + 30);
        uint16_t cmt_len = rd_u16(raw.data() + pos + 32);
        uint32_t ext_attr = rd_u32(raw.data() + pos + 38);
        uint32_t lfh_off = rd_u32(raw.data() + pos + 42);

        if (pos + 46 + name_len + extra_len + cmt_len > raw.size()) {
            if (out_err) *out_err = "Truncated ZIP entry header";
            return false;
        }
        std::string name(reinterpret_cast<const char*>(raw.data() + pos + 46), name_len);
        std::replace(name.begin(), name.end(), '\\', '/');
        pos += 46 + name_len + extra_len + cmt_len;

        // Skip directory entries
        if (name.empty() || name.back() == '/') continue;

        // Reject Unix symlinks packed in ZIP
        uint32_t unix_mode = (ext_attr >> 16) & 0xF000u;
        if (unix_mode == 0xA000u) {
            if (out_err) *out_err = "Symlinks inside ZIP archives are forbidden";
            return false;
        }

        if (!is_safe_rel_path(name)) {
            if (out_err) *out_err = "Unsafe path inside archive: " + name;
            return false;
        }
        if (uncomp_sz > kMaxModSingleFileBytes || total_uncompressed + uncomp_sz > kMaxModTotalBytes) {
            if (out_err) *out_err = "Archive exceeds mod size limit (32 MB total / 8 MB file)";
            return false;
        }
        if (static_cast<size_t>(lfh_off) + 30 > raw.size() ||
            rd_u32(raw.data() + lfh_off) != 0x04034B50u) {
            if (out_err) *out_err = "Corrupt ZIP local file header";
            return false;
        }
        uint16_t l_name_len = rd_u16(raw.data() + lfh_off + 26);
        uint16_t l_extra_len = rd_u16(raw.data() + lfh_off + 28);
        size_t data_off = static_cast<size_t>(lfh_off) + 30 + l_name_len + l_extra_len;
        if (data_off + comp_sz > raw.size()) {
            if (out_err) *out_err = "Truncated ZIP file payload";
            return false;
        }

        std::vector<uint8_t> data;
        if (method == 0) {
            if (comp_sz != uncomp_sz) {
                if (out_err) *out_err = "Mismatched stored ZIP size";
                return false;
            }
            data.assign(raw.data() + data_off, raw.data() + data_off + comp_sz);
        } else if (method == 8) {
            if (!inflate_deflate(raw.data() + data_off, comp_sz, data, uncomp_sz, kMaxModSingleFileBytes)) {
                if (out_err) *out_err = "Failed inflating ZIP entry: " + name;
                return false;
            }
        } else {
            if (out_err) *out_err = "Unsupported ZIP compression method (use Store or Deflate)";
            return false;
        }

        if (crc32(data.data(), data.size()) != crc) {
            if (out_err) *out_err = "CRC-32 mismatch inside archive: " + name;
            return false;
        }
        total_uncompressed += data.size();
        extracted.push_back({std::move(name), std::move(data)});
    }

    if (extracted.empty()) {
        if (out_err) *out_err = "Archive contains no mod files";
        return false;
    }

    // Strip a single top-level wrapper folder if mod.json is 1 directory deep
    bool has_root_manifest = false;
    std::string common_prefix;
    bool same_prefix = true;
    for (const auto& e : extracted) {
        if (e.name == "mod.json") { has_root_manifest = true; break; }
        size_t slash = e.name.find('/');
        if (slash == std::string::npos) { same_prefix = false; break; }
        std::string pref = e.name.substr(0, slash + 1);
        if (common_prefix.empty()) common_prefix = pref;
        else if (common_prefix != pref) { same_prefix = false; break; }
    }
    if (!has_root_manifest && same_prefix && !common_prefix.empty()) {
        bool has_wrapped_manifest = false;
        for (const auto& e : extracted) {
            if (e.name == common_prefix + "mod.json") { has_wrapped_manifest = true; break; }
        }
        if (has_wrapped_manifest) {
            for (auto& e : extracted) e.name = e.name.substr(common_prefix.size());
        }
    }

    if (extracted.size() > kMaxModFiles) {
        if (out_err) *out_err = "Archive exceeds maximum mod file count (128)";
        return false;
    }

    out_bundle = ModBundle{};
    std::string manifest_text;
    for (auto& e : extracted) {
        if (!is_safe_rel_path(e.name) || !is_allowed_extension(e.name)) {
            if (out_err) *out_err = "Forbidden file inside archive: " + e.name;
            return false;
        }
        if (e.name == "mod.json") {
            manifest_text.assign(reinterpret_cast<const char*>(e.bytes.data()), e.bytes.size());
        }
        out_bundle.files.push_back({std::move(e.name), std::move(e.bytes)});
    }
    if (manifest_text.empty()) {
        if (out_err) *out_err = "Archive is missing mod.json";
        return false;
    }

    // Parse mod.json using a temporary directory check via json_lite
    json::JsonValue root;
    std::string jerr;
    if (!json::parse(manifest_text, root, &jerr) || !root.is_object()) {
        if (out_err) *out_err = "Invalid mod.json inside archive: " + jerr;
        return false;
    }
    out_bundle.desc.id = root.get_string("id");
    if (!is_safe_mod_id(out_bundle.desc.id)) {
        if (out_err) *out_err = "Invalid mod id in mod.json";
        return false;
    }
    out_bundle.desc.name = root.get_string("name", out_bundle.desc.id).substr(0, 64);
    out_bundle.desc.version = root.get_string("version", "1.0.0").substr(0, 24);
    out_bundle.desc.author = root.get_string("author", "Unknown").substr(0, 48);
    out_bundle.desc.description = root.get_string("description", "").substr(0, 240);
    out_bundle.desc.total_bytes = static_cast<uint32_t>(total_uncompressed);
    if (!root.get_string("entry_script", "").empty()) out_bundle.desc.caps |= ModCap_LuaScript;
    if (const auto* b = root.find("buildings"); b && b->is_array() && !b->arr_val.empty()) out_bundle.desc.caps |= ModCap_Buildings;
    if (const auto* u = root.find("units"); u && u->is_array() && !u->arr_val.empty()) out_bundle.desc.caps |= ModCap_Units;
    if (const auto* p = root.find("planets"); p && p->is_array() && !p->arr_val.empty()) out_bundle.desc.caps |= ModCap_Planets;
    if (root.get_bool("console", false)) out_bundle.desc.caps |= ModCap_Console;

    std::sort(out_bundle.files.begin(), out_bundle.files.end(),
              [](const ModBundleFile& a, const ModBundleFile& b) { return a.rel_path < b.rel_path; });
    crypto::Sha256 sha;
    for (const auto& f : out_bundle.files) {
        sha.update(f.rel_path);
        uint8_t nul = 0;
        sha.update(&nul, 1);
        if (!f.bytes.empty()) sha.update(f.bytes.data(), f.bytes.size());
    }
    out_bundle.desc.sha256 = crypto::digest_to_hex(sha.finish());
    return true;
}

bool write_file_str(const fs::path& p, const std::string& content, std::string* out_err) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        if (out_err) *out_err = "Failed writing file: " + p.string();
        return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out.good()) {
        if (out_err) *out_err = "Write error: " + p.string();
        return false;
    }
    return true;
}

} // namespace

bool inspect_mod_source(const std::string& path, ModDescriptor& out_desc, std::string* out_err) {
    std::error_code ec;
    fs::path p(path);
    if (!fs::exists(p, ec)) {
        if (out_err) *out_err = "Path does not exist";
        return false;
    }
    if (fs::is_directory(p, ec)) {
        return inspect_mod_directory(path, out_desc, nullptr, out_err);
    }
    std::string ext = to_lower(p.extension().string());
    if (ext == ".zip" || ext == ".collexmod") {
        ModBundle bundle;
        if (!read_zip_bundle(p, bundle, out_err)) return false;
        out_desc = bundle.desc;
        return true;
    }
    if (out_err) *out_err = "Select a mod folder, .zip, or .collexmod archive";
    return false;
}

bool install_mod_from_path(const std::string& source_path,
                           const std::string& mods_root,
                           ModDescriptor& out_desc,
                           std::string* out_err) {
    std::error_code ec;
    fs::path src(source_path);
    if (!fs::exists(src, ec)) {
        if (out_err) *out_err = "Source path does not exist";
        return false;
    }
    ModBundle bundle;
    if (fs::is_directory(src, ec)) {
        ModDescriptor desc;
        if (!inspect_mod_directory(source_path, desc, nullptr, out_err)) return false;
        if (!pack_mod_bundle(desc, bundle, out_err)) return false;
    } else {
        std::string ext = to_lower(src.extension().string());
        if (ext != ".zip" && ext != ".collexmod") {
            if (out_err) *out_err = "Unsupported mod format (expected folder, .zip, or .collexmod)";
            return false;
        }
        if (!read_zip_bundle(src, bundle, out_err)) return false;
    }

    if (!unpack_and_install_mod_bundle(mods_root, bundle, bundle.desc.sha256, out_err)) {
        return false;
    }
    out_desc = bundle.desc;
    out_desc.dir_path = (fs::path(mods_root) / bundle.desc.id).generic_string();
    return true;
}

bool uninstall_mod(const std::string& mods_root, const std::string& mod_id, std::string* out_err) {
    if (!is_safe_mod_id(mod_id)) {
        if (out_err) *out_err = "Invalid mod id";
        return false;
    }
    std::error_code ec;
    fs::path target = fs::path(mods_root) / mod_id;
    if (!fs::exists(target, ec)) {
        if (out_err) *out_err = "Mod folder not found";
        return false;
    }
    fs::remove_all(target, ec);
    if (ec) {
        if (out_err) *out_err = "Failed removing mod folder";
        return false;
    }
    return true;
}

bool create_starter_console_mod(const std::string& mods_root, std::string* out_err) {
    fs::path dir = fs::path(mods_root) / "dev_console";
    const std::string manifest = R"({
  "id": "dev_console",
  "name": "Developer Console",
  "version": "2.0.0",
  "author": "CollapseHex",
  "description": "In-game scripting console (F9 or `) with give, spawn, war, peace, nuke, planets, tp.",
  "entry_script": "main.lua",
  "console": true
}
)";
    const std::string script = R"CHLUA(local function split_args(line)
  local out = {}
  for tok in string.gmatch(line or "", "%S+") do
    out[#out + 1] = tok
  end
  return out
end

local function log(msg, col)
  ch.ui.add_log("console", msg, col or "#0f172a")
end

local function register_commands()
  ch.console.register("help", "Show all console commands", function()
    local list = ch.console.list()
    log("Available commands:", "#2563eb")
    for i = 1, #list do
      log("  " .. list[i].name .. " - " .. list[i].help, "#334155")
    end
  end)

  ch.console.register("info", "Show active planet & nation summary", function()
    local ap = ch.planets.active()
    local pnat = ch.get_player_nation()
    local sel = ch.get_selected_tile()
    log(string.format("Planet: %s (%s) | Hexes: %d | Player: #%d | Sel: #%d",
      ap.name, ap.id, ch.tile_count(), pnat, sel), "#0f766e")
  end)

  ch.console.register("give", "give <nation_id> <metal> <energy>", function(args)
    local t = split_args(args)
    local nid = tonumber(t[1]) or ch.get_player_nation()
    local dm = tonumber(t[2]) or 200
    local de = tonumber(t[3]) or 100
    ch.grant_resources(nid, dm, de)
    log(string.format("Granted %+.0fM %+.0fE to nation #%d", dm, de, nid), "#059669")
  end)

  ch.console.register("spawn", "spawn <tile> <nation> <light> <heavy>", function(args)
    local t = split_args(args)
    local tid = tonumber(t[1]) or ch.get_selected_tile()
    local nid = tonumber(t[2]) or ch.get_player_nation()
    local l = tonumber(t[3]) or 10
    local h = tonumber(t[4]) or 4
    local did = ch.spawn_division(tid, nid, l, h)
    log(string.format("Spawned division #%d on hex #%d (%dL/%dH)", did, tid, l, h), "#059669")
  end)

  ch.console.register("war", "war <a> <b>", function(args)
    local t = split_args(args)
    local a = tonumber(t[1]) or 1
    local b = tonumber(t[2]) or 2
    ch.set_war(a, b, true)
    log(string.format("War declared: #%d vs #%d", a, b), "#dc2626")
  end)

  ch.console.register("peace", "peace <a> <b>", function(args)
    local t = split_args(args)
    local a = tonumber(t[1]) or 1
    local b = tonumber(t[2]) or 2
    ch.set_war(a, b, false)
    log(string.format("Peace restored: #%d <-> #%d", a, b), "#0284c7")
  end)

  ch.console.register("nuke", "nuke <tile> [attacker]", function(args)
    local t = split_args(args)
    local tid = tonumber(t[1]) or ch.get_selected_tile()
    local att = tonumber(t[2]) or ch.get_player_nation()
    ch.detonate_nuke(tid, att)
    log(string.format("Detonated nuke on hex #%d", tid), "#ea580c")
  end)

  ch.console.register("planets", "List all planets", function()
    local list = ch.planets.list()
    for i = 1, #list do
      local p = list[i]
      log(string.format("  %s (%s)%s - %d tiles",
        p.id, p.name, p.active and " [ACTIVE]" or "", p.tiles), "#2563eb")
    end
  end)

  ch.console.register("tp", "tp <planet_id>", function(args)
    local t = split_args(args)
    local pid = t[1] or "home"
    local ok = ch.planets.switch_to(pid)
    log(ok and ("Switched to planet: " .. pid) or ("Planet not found: " .. pid), ok and "#059669" or "#dc2626")
  end)
end

local function setup_ui()
  ch.ui.create_panel("console", {
    title = "Dev Console (F9 / ~)",
    x = 18, y = 78, w = 520, h = 340,
    hotkey = "grave",
    visible = false,
    auto_focus_input = true,
    close_on_hotkey_while_focused = true
  })
  ch.ui.clear_widgets("console")
  ch.ui.add_button("console", "b_help", "Help", "on_btn_help", false)
  ch.ui.add_button("console", "b_info", "Info", "on_btn_info", true)
  ch.ui.add_button("console", "b_clear", "Clear", "on_btn_clear", true)
  ch.ui.add_input("console", "cmd", "Enter command (help, give, spawn, planets, tp...)", "on_cmd")
  ch.input.bind_key("F9", "on_toggle_key")
end

function on_load()
  register_commands()
  setup_ui()
  log("Dev Console ready. Type 'help' to list commands.", "#2563eb")
end

function on_toggle_key()
  ch.ui.toggle_panel("console")
end

function on_cmd(line)
  log("> " .. line, "#475569")
  local ok = ch.console.exec(line)
  if not ok then
    log("Unknown command. Try 'help'.", "#dc2626")
  end
end

function on_btn_help() on_cmd("help") end
function on_btn_info() on_cmd("info") end
function on_btn_clear() ch.ui.clear_log("console") end
)CHLUA";
    return write_file_str(dir / "mod.json", manifest, out_err) &&
           write_file_str(dir / "main.lua", script, out_err);
}

bool create_starter_space_mod(const std::string& mods_root, std::string* out_err) {
    fs::path dir = fs::path(mods_root) / "space_frontiers";
    const std::string manifest = R"({
  "id": "space_frontiers",
  "name": "Space Frontiers",
  "version": "2.0.0",
  "author": "CollapseHex",
  "description": "Adds Spaceport, orbital Starships, secondary Mars planet, and interplanetary expeditions (F8).",
  "entry_script": "main.lua",
  "buildings": [
    {
      "id": "spaceport",
      "name": "Spaceport",
      "short_code": "SX",
      "description": "Orbital launchpad enabling Starships and expeditions to Mars.",
      "metal_cost": 160,
      "build_time": 7.5,
      "energy_upkeep": 4.5,
      "color": "#0284c7",
      "shape": "spire"
    }
  ],
  "units": [
    {
      "id": "starship",
      "name": "Starship",
      "short_code": "SS",
      "domain": "space",
      "metal_cost": 140,
      "energy_cost": 80,
      "max_hp": 180,
      "speed": 0.70,
      "attack": 22,
      "attack_range": 0.40,
      "altitude": 5.8,
      "can_travel_planets": true,
      "color": "#0ea5e9",
      "shape": "ship"
    }
  ]
}
)";
    const std::string script = R"CHLUA(local function ensure_mars()
  local list = ch.planets.list()
  for i = 1, #list do
    if list[i].id == "mars" then return end
  end
  ch.planets.create({
    id = "mars",
    name = "Mars",
    description = "Arid iron-rich world ready for colonization.",
    freq_n = 6,
    num_nations = 0,
    water_fraction = 0.08,
    highland_fraction = 0.40,
    seed = 4042099,
    surface_tint = "#d97757",
    atmo_tint = "#f59e0b"
  })
end

local function setup_ui()
  ch.ui.create_panel("space", {
    title = "Space Command (F8)",
    x = 18, y = 78, w = 360, h = 260,
    hotkey = "F8",
    visible = false
  })
  ch.ui.clear_widgets("space")
  ch.ui.add_label("space", "hdr", "Orbital Corps & Mars Program", "#0284c7")
  ch.ui.add_button("space", "build_ship", "Build Starship (140M/80E)", "on_build_ship", false)
  ch.ui.add_button("space", "launch_mars", "Launch Expedition -> Mars", "on_launch_mars", false)
  ch.ui.add_button("space", "sw_home", "Homeworld", "on_switch_home", false)
  ch.ui.add_button("space", "sw_mars", "Mars", "on_switch_mars", true)
end

function on_load()
  setup_ui()
  if ch.tile_count() > 0 then
    ensure_mars()
  end
end

function on_match_start()
  ensure_mars()
  setup_ui()
  ch.ui.add_log("space", "Mars charted! Press F8 for Space Command.", "#0284c7")
end

function on_build_ship()
  local nat = ch.get_player_nation()
  if nat == 0 then return end
  local tile = ch.get_selected_tile()
  if tile < 0 then tile = 0 end
  local id = ch.spawn_custom_unit("starship", nat, tile)
  if id > 0 then
    ch.grant_resources(nat, -140, -80)
    ch.ui.add_log("space", "Starship #" .. tostring(id) .. " entered orbit.", "#059669")
    ch.toast("Starship #" .. tostring(id) .. " launched!")
  end
end

function on_launch_mars()
  ensure_mars()
  local nat = ch.get_player_nation()
  if nat == 0 then return end
  local tid = ch.planets.launch_transit({
    to = "mars",
    owner = nat,
    unit_type = "starship",
    label = "Mars Expedition",
    light = 10,
    heavy = 4,
    metal = 120,
    energy = 80,
    duration = 10.0
  })
  if tid > 0 then
    ch.ui.add_log("space", "Transit #" .. tostring(tid) .. " launched to Mars (10s).", "#d97706")
    ch.toast("Expedition en route to Mars!")
  end
end

function on_switch_home()
  ch.planets.switch_to("home")
  ch.ui.add_log("space", "Camera moved to Homeworld.", "#334155")
end

function on_switch_mars()
  ensure_mars()
  ch.planets.switch_to("mars")
  ch.ui.add_log("space", "Camera moved to Mars.", "#b45309")
end

function on_planet_arrival(info)
  local msg = (info.label or "Ship") .. " landed on " .. (info.to or "?") .. "!"
  ch.ui.add_log("space", msg, "#059669")
  ch.toast(msg)
end
)CHLUA";
    return write_file_str(dir / "mod.json", manifest, out_err) &&
           write_file_str(dir / "main.lua", script, out_err);
}

bool open_folder_in_file_manager(const std::string& dir_path) {
    std::error_code ec;
    fs::path p(dir_path);
    if (!fs::exists(p, ec)) {
        fs::create_directories(p, ec);
    }
    if (!fs::is_directory(p, ec)) return false;
#ifdef _WIN32
    HINSTANCE res = ShellExecuteA(nullptr, "open", p.string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<uintptr_t>(res) > 32;
#else
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        std::string target = p.string();
        execlp("xdg-open", "xdg-open", target.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    return pid > 0;
#endif
}

} // namespace ch::mods
