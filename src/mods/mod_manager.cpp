#include "mods/mod_manager.hpp"
#include "core/crypto.hpp"
#include "simulation/game_state.hpp"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>

namespace ch::mods {

namespace fs = std::filesystem;

namespace {

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool read_file_bytes(const fs::path& p, std::vector<uint8_t>& out, size_t max_bytes) {
    std::error_code ec;
    auto sz = fs::file_size(p, ec);
    if (ec || sz > max_bytes) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f.is_open()) return false;
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(sz));
        if (!f.good()) return false;
    }
    return true;
}

bool parse_hex_color(const std::string& s, Color4& out) {
    if (s.empty()) return false;
    size_t off = (s[0] == '#') ? 1 : 0;
    std::string hex = s.substr(off);
    if (hex.size() != 6 && hex.size() != 8) return false;
    for (char c : hex) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    uint32_t v = static_cast<uint32_t>(std::strtoul(hex.c_str(), nullptr, 16));
    if (hex.size() == 6) {
        out = Color4::from_hex(v, 1.0f);
    } else {
        out.r = static_cast<float>((v >> 24) & 0xFFu) / 255.0f;
        out.g = static_cast<float>((v >> 16) & 0xFFu) / 255.0f;
        out.b = static_cast<float>((v >> 8) & 0xFFu) / 255.0f;
        out.a = static_cast<float>(v & 0xFFu) / 255.0f;
    }
    return true;
}

BuildingType parse_vanilla_building(const std::string& s) {
    std::string l = to_lower(s);
    if (l == "mine") return BuildingType::Mine;
    if (l == "factory") return BuildingType::Factory;
    if (l == "reactor") return BuildingType::Reactor;
    if (l == "militaryfactory" || l == "military_factory") return BuildingType::MilitaryFactory;
    if (l == "barracks") return BuildingType::Barracks;
    if (l == "wall") return BuildingType::Wall;
    if (l == "airport") return BuildingType::Airport;
    if (l == "seaport") return BuildingType::Seaport;
    if (l == "missilesilo" || l == "missile_silo" || l == "silo") return BuildingType::MissileSilo;
    if (l == "antiair" || l == "anti_air" || l == "aa") return BuildingType::AntiAir;
    return BuildingType::None;
}

std::string compute_files_sha256(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& sorted_files) {
    crypto::Sha256 h;
    for (const auto& kv : sorted_files) {
        h.update(kv.first);
        uint8_t nul = 0;
        h.update(&nul, 1);
        if (!kv.second.empty()) {
            h.update(kv.second.data(), kv.second.size());
        }
    }
    return crypto::digest_to_hex(h.finish());
}

bool parse_mod_json(const std::string& json_text,
                    const std::string& mod_dir,
                    ModDescriptor& desc,
                    LoadedMod& loaded,
                    std::string* out_err) {
    json::JsonValue root;
    std::string jerr;
    if (!json::parse(json_text, root, &jerr)) {
        if (out_err) *out_err = "Invalid mod.json: " + jerr;
        return false;
    }
    if (!root.is_object()) {
        if (out_err) *out_err = "mod.json root must be an object";
        return false;
    }

    desc.id = root.get_string("id");
    if (!is_safe_mod_id(desc.id)) {
        if (out_err) *out_err = "Invalid or unsafe mod id (use [a-zA-Z0-9_-]{1,48})";
        return false;
    }
    desc.name = root.get_string("name", desc.id).substr(0, 64);
    desc.version = root.get_string("version", "1.0.0").substr(0, 24);
    desc.author = root.get_string("author", "Unknown").substr(0, 48);
    desc.description = root.get_string("description", "").substr(0, 240);
    desc.caps = ModCap_None;
    desc.dir_path = mod_dir;

    std::string entry = root.get_string("entry_script", "");
    if (!entry.empty()) {
        if (!is_safe_rel_path(entry) || to_lower(fs::path(entry).extension().string()) != ".lua") {
            if (out_err) *out_err = "entry_script must be a safe relative .lua file";
            return false;
        }
        loaded.entry_script = entry;
        desc.caps |= ModCap_LuaScript;
    }

    if (const auto* bld = root.find("buildings"); bld && bld->is_array()) {
        if (!bld->arr_val.empty()) desc.caps |= ModCap_Buildings;
        for (const auto& item : bld->arr_val) {
            if (!item.is_object()) continue;
            ModBuildingEntry e;
            e.mod_id = desc.id;
            e.id = item.get_string("id");
            if (!is_safe_mod_id(e.id)) continue;
            e.override_name = item.get_string("override", "");
            e.name = item.get_string("name", e.id).substr(0, 40);
            e.short_code = item.get_string("short_code", "MD").substr(0, 4);
            e.desc = item.get_string("description", item.get_string("desc", "")).substr(0, 140);
            e.metal_cost = std::clamp(static_cast<float>(item.get_number("metal_cost", 90.0)), 5.0f, 5000.0f);
            e.build_time = std::clamp(static_cast<float>(item.get_number("build_time", 6.0)), 0.5f, 120.0f);
            e.energy_upkeep = std::clamp(static_cast<float>(item.get_number("energy_upkeep", 2.0)), 0.0f, 100.0f);
            e.energy_prod = std::clamp(static_cast<float>(item.get_number("energy_prod", 0.0)), 0.0f, 200.0f);
            e.raw_output = std::clamp(static_cast<float>(item.get_number("raw_output", 0.0)), 0.0f, 50.0f);
            e.factory_cap = std::clamp(static_cast<float>(item.get_number("factory_cap", 0.0)), 0.0f, 50.0f);
            e.wall_defense = std::clamp(static_cast<float>(item.get_number("wall_defense", 0.0)), 0.0f, 5.0f);
            e.requires_coastal = item.get_bool("requires_coastal", false);
            std::string col = item.get_string("color", "");
            if (!col.empty()) parse_hex_color(col, e.miniature_color);
            e.miniature_shape = to_lower(item.get_string("shape", "block"));
            loaded.buildings.push_back(std::move(e));
        }
    }

    if (const auto* fx = root.find("effects"); fx && fx->is_array()) {
        if (!fx->arr_val.empty()) desc.caps |= ModCap_Effects;
        for (const auto& item : fx->arr_val) {
            if (!item.is_object()) continue;
            ModVfxDef d;
            d.id = item.get_string("id");
            if (!is_safe_mod_id(d.id)) continue;
            std::string col = item.get_string("color", "#f59e0b");
            parse_hex_color(col, d.color);
            d.radius = std::clamp(static_cast<float>(item.get_number("radius", 0.08)), 0.01f, 0.45f);
            d.duration = std::clamp(static_cast<float>(item.get_number("duration", 1.2)), 0.1f, 10.0f);
            d.ring = item.get_bool("ring", true);
            d.beam = item.get_bool("beam", false);
            loaded.effects.push_back(std::move(d));
        }
    }

    if (const auto* snd = root.find("sounds"); snd && snd->is_object()) {
        if (!snd->obj_val.empty()) desc.caps |= ModCap_Audio;
        for (const auto& kv : snd->obj_val) {
            if (!kv.second.is_string()) continue;
            std::string rel = kv.second.str_val;
            if (!is_safe_rel_path(rel) || to_lower(fs::path(rel).extension().string()) != ".wav") continue;
            ModSoundEntry se;
            se.cue = kv.first.substr(0, 48);
            se.rel_path = rel;
            se.abs_path = (fs::path(mod_dir) / rel).generic_string();
            loaded.sounds.push_back(std::move(se));
        }
    }

    if (const auto* ui = root.find("ui"); ui && ui->is_object()) {
        bool any_ui = false;
        std::string acc = ui->get_string("accent", "");
        if (!acc.empty() && parse_hex_color(acc, loaded.ui.accent)) {
            loaded.ui.has_accent = true;
            any_ui = true;
        }
        std::string tint = ui->get_string("panel_tint", "");
        if (!tint.empty() && parse_hex_color(tint, loaded.ui.panel_tint)) {
            loaded.ui.has_panel_tint = true;
            any_ui = true;
        }
        std::string banner = ui->get_string("menu_banner", "");
        if (!banner.empty()) {
            loaded.ui.menu_banner = banner.substr(0, 120);
            any_ui = true;
        }
        std::string title_suf = ui->get_string("window_title_suffix", "");
        if (!title_suf.empty()) {
            loaded.ui.window_title_suffix = title_suf.substr(0, 40);
            any_ui = true;
        }
        if (any_ui) desc.caps |= ModCap_UI;
    }

    if (const auto* pl = root.find("planets"); pl && pl->is_array()) {
        if (!pl->arr_val.empty()) desc.caps |= ModCap_Planets;
        for (const auto& item : pl->arr_val) {
            if (!item.is_object()) continue;
            ModPlanetPreset pr;
            pr.id = item.get_string("id");
            if (!is_safe_mod_id(pr.id)) continue;
            pr.name = item.get_string("name", pr.id).substr(0, 48);
            pr.description = item.get_string("description", "").substr(0, 120);
            pr.freq_n = std::clamp(item.get_int("freq_n", 8), 6, 17);
            pr.num_nations = std::clamp(item.get_int("num_nations", 6), 2, 32);
            pr.water_fraction = std::clamp(static_cast<float>(item.get_number("water_fraction", 0.46)), 0.0f, 1.0f);
            pr.highland_fraction = std::clamp(static_cast<float>(item.get_number("highland_fraction", 0.18)), 0.0f, 1.0f);
            pr.neutral_fraction = std::clamp(static_cast<float>(item.get_number("neutral_fraction", 0.45)), 0.0f, 1.0f);
            int econ = item.get_int("economy_richness", 1);
            pr.economy_richness = static_cast<EconomyRichness>(std::clamp(econ, 0, 2));
            if (const auto* sv = item.find("seed"); sv && sv->is_number()) {
                pr.seed = static_cast<uint64_t>(std::max(0.0, sv->num_val));
                pr.use_fixed_seed = true;
            }
            loaded.planets.push_back(std::move(pr));
        }
    }

    if (const auto* nw = root.find("network"); nw && nw->is_object()) {
        bool any_net = false;
        if (const auto* pv = nw->find("default_port"); pv && pv->is_number()) {
            int port = static_cast<int>(pv->num_val);
            if (port >= 1024 && port <= 65535) {
                loaded.net.has_default_port = true;
                loaded.net.default_port = static_cast<uint16_t>(port);
                any_net = true;
            }
        }
        if (const auto* mv = nw->find("allow_midgame_join"); mv && mv->is_bool()) {
            loaded.net.has_allow_midgame_join = true;
            loaded.net.allow_midgame_join = mv->bool_val;
            any_net = true;
        }
        if (const auto* hz = nw->find("snapshot_hz"); hz && hz->is_number()) {
            loaded.net.has_snapshot_hz = true;
            loaded.net.snapshot_hz = std::clamp(static_cast<float>(hz->num_val), 2.0f, 20.0f);
            any_net = true;
        }
        if (any_net) desc.caps |= ModCap_Network;
    }

    loaded.desc = desc;
    return true;
}

void* capped_lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto* st = static_cast<LuaAllocState*>(ud);
    if (nsize == 0) {
        if (ptr && st) {
            if (st->used_bytes >= osize) st->used_bytes -= osize;
            else st->used_bytes = 0;
        }
        std::free(ptr);
        return nullptr;
    }
    size_t prev = ptr ? osize : 0;
    if (st) {
        size_t next_used = (nsize > prev) ? (st->used_bytes + (nsize - prev)) : (st->used_bytes - (prev - nsize));
        if (next_used > st->limit_bytes) {
            return nullptr;
        }
        void* p = std::realloc(ptr, nsize);
        if (p) st->used_bytes = next_used;
        return p;
    }
    return std::realloc(ptr, nsize);
}

void lua_instruction_limit_hook(lua_State* L, lua_Debug*) {
    luaL_error(L, "Mod script instruction limit exceeded");
}

ModManager* get_mgr_from_lua(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, "_ch_mgr");
    auto* mgr = static_cast<ModManager*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return mgr;
}

GameState* get_state_from_lua(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, "_ch_state");
    auto* st = static_cast<GameState*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return st;
}

std::string get_mod_id_from_lua(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, "_ch_mod_id");
    const char* s = lua_tostring(L, -1);
    std::string out = s ? s : "";
    lua_pop(L, 1);
    return out;
}

int l_sim_time(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_pushnumber(L, st ? static_cast<lua_Number>(st->sim_time) : 0.0);
    return 1;
}

int l_tile_count(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_pushinteger(L, st ? static_cast<lua_Integer>(st->tiles.size()) : 0);
    return 1;
}

int l_nation_count(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_pushinteger(L, st ? static_cast<lua_Integer>(st->nations.size()) : 0);
    return 1;
}

int l_get_nation(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    if (!st) {
        lua_pushnil(L);
        return 1;
    }
    NationId id = static_cast<NationId>(luaL_checkinteger(L, 1));
    const Nation* n = st->find_nation(id);
    if (!n) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, n->id); lua_setfield(L, -2, "id");
    lua_pushstring(L, n->name.c_str()); lua_setfield(L, -2, "name");
    lua_pushboolean(L, n->alive ? 1 : 0); lua_setfield(L, -2, "alive");
    lua_pushinteger(L, n->tile_count); lua_setfield(L, -2, "tiles");
    lua_pushnumber(L, n->total_metal); lua_setfield(L, -2, "metal");
    lua_pushnumber(L, n->total_energy); lua_setfield(L, -2, "energy");
    lua_pushnumber(L, n->total_metal_rate); lua_setfield(L, -2, "metal_rate");
    lua_pushnumber(L, n->total_energy_prod); lua_setfield(L, -2, "energy_prod");
    lua_pushnumber(L, n->total_energy_upkeep); lua_setfield(L, -2, "energy_upkeep");
    lua_pushnumber(L, n->infamy); lua_setfield(L, -2, "infamy");
    return 1;
}

int l_get_tile(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    if (!st) {
        lua_pushnil(L);
        return 1;
    }
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    if (tid < 0 || tid >= static_cast<int>(st->tiles.size())) {
        lua_pushnil(L);
        return 1;
    }
    const TileState& t = st->tiles[static_cast<size_t>(tid)];
    lua_newtable(L);
    lua_pushinteger(L, t.id); lua_setfield(L, -2, "id");
    lua_pushinteger(L, t.owner); lua_setfield(L, -2, "owner");
    lua_pushinteger(L, static_cast<lua_Integer>(t.biome)); lua_setfield(L, -2, "biome");
    lua_pushboolean(L, t.is_coastal ? 1 : 0); lua_setfield(L, -2, "coastal");
    lua_pushboolean(L, t.biome == Biome::Highlands ? 1 : 0); lua_setfield(L, -2, "highlands");
    lua_pushnumber(L, t.capture_progress); lua_setfield(L, -2, "capture_progress");
    return 1;
}

int l_are_at_war(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    if (!st) {
        lua_pushboolean(L, 0);
        return 1;
    }
    NationId a = static_cast<NationId>(luaL_checkinteger(L, 1));
    NationId b = static_cast<NationId>(luaL_checkinteger(L, 2));
    lua_pushboolean(L, st->diplomacy.are_at_war(a, b) ? 1 : 0);
    return 1;
}

int l_play_sound(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    const char* cue = luaL_checkstring(L, 1);
    if (st && cue && cue[0] != '\0') {
        st->push_sound_cue(cue);
    }
    return 0;
}

int l_spawn_effect(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    const char* fx_id = luaL_checkstring(L, 1);
    int tid = static_cast<int>(luaL_checkinteger(L, 2));
    if (st && fx_id && tid >= 0 && tid < static_cast<int>(st->tiles.size())) {
        const Vec3& p = st->tiles[static_cast<size_t>(tid)].center;
        st->push_custom_vfx(fx_id, p, p);
    }
    return 0;
}

int l_spawn_beam(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    const char* fx_id = luaL_checkstring(L, 1);
    int a = static_cast<int>(luaL_checkinteger(L, 2));
    int b = static_cast<int>(luaL_checkinteger(L, 3));
    if (st && fx_id &&
        a >= 0 && a < static_cast<int>(st->tiles.size()) &&
        b >= 0 && b < static_cast<int>(st->tiles.size())) {
        st->push_custom_vfx(fx_id, st->tiles[static_cast<size_t>(a)].center,
                            st->tiles[static_cast<size_t>(b)].center);
    }
    return 0;
}

int l_push_history(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    const char* text = luaL_checkstring(L, 1);
    NationId nid = static_cast<NationId>(luaL_optinteger(L, 2, 0));
    if (st && text && text[0] != '\0') {
        st->push_history(HistoryCategory::Diplomacy, nid, std::string(text).substr(0, 140));
    }
    return 0;
}

int l_toast(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    const char* text = luaL_checkstring(L, 1);
    if (mgr && text && text[0] != '\0') {
        std::string mod_id = get_mod_id_from_lua(L);
        ModToast t{std::string(text).substr(0, 120), mod_id};
        // Accessed via friend-free helper: keep toast queue through registry pointer.
        lua_getfield(L, LUA_REGISTRYINDEX, "_ch_toasts");
        auto* q = static_cast<std::vector<ModToast>*>(lua_touserdata(L, -1));
        lua_pop(L, 1);
        if (q && q->size() < 24) q->push_back(std::move(t));
    }
    return 0;
}

int l_grant_resources(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    if (!st) return 0;
    NationId nid = static_cast<NationId>(luaL_checkinteger(L, 1));
    float dm = std::clamp(static_cast<float>(luaL_optnumber(L, 2, 0.0)), -500.0f, 500.0f);
    float de = std::clamp(static_cast<float>(luaL_optnumber(L, 3, 0.0)), -500.0f, 500.0f);
    if (SupplyZone* z = st->richest_zone(nid)) {
        z->metal = std::max(0.0f, z->metal + dm);
        z->energy = std::clamp(z->energy + de, 0.0f, z->energy_cap);
    }
    return 0;
}

int l_set_menu_banner(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    const char* text = luaL_checkstring(L, 1);
    if (mgr && text) {
        mgr->menu_banner_mut() = std::string(text).substr(0, 160);
    }
    return 0;
}

void open_safe_lua_libs(lua_State* L) {
    static const luaL_Reg kSafeLibs[] = {
        {LUA_GNAME, luaopen_base},
        {LUA_COLIBNAME, luaopen_coroutine},
        {LUA_TABLIBNAME, luaopen_table},
        {LUA_STRLIBNAME, luaopen_string},
        {LUA_MATHLIBNAME, luaopen_math},
        {LUA_UTF8LIBNAME, luaopen_utf8},
        {nullptr, nullptr}
    };
    for (const luaL_Reg* lib = kSafeLibs; lib->func; ++lib) {
        luaL_requiref(L, lib->name, lib->func, 1);
        lua_pop(L, 1);
    }

    // Explicitly remove dynamic code execution and GC manipulation primitives.
    static const char* kBlockedGlobals[] = {
        "dofile", "loadfile", "load", "collectgarbage", "require", "package", "io", "os", "debug"
    };
    for (const char* name : kBlockedGlobals) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
}

void register_ch_api(lua_State* L, ModManager* mgr, std::vector<ModToast>* toasts, const std::string& mod_id) {
    lua_pushlightuserdata(L, mgr);
    lua_setfield(L, LUA_REGISTRYINDEX, "_ch_mgr");
    lua_pushlightuserdata(L, toasts);
    lua_setfield(L, LUA_REGISTRYINDEX, "_ch_toasts");
    lua_pushstring(L, mod_id.c_str());
    lua_setfield(L, LUA_REGISTRYINDEX, "_ch_mod_id");
    lua_pushlightuserdata(L, nullptr);
    lua_setfield(L, LUA_REGISTRYINDEX, "_ch_state");

    static const luaL_Reg kChFuncs[] = {
        {"sim_time", l_sim_time},
        {"tile_count", l_tile_count},
        {"nation_count", l_nation_count},
        {"get_nation", l_get_nation},
        {"get_tile", l_get_tile},
        {"are_at_war", l_are_at_war},
        {"play_sound", l_play_sound},
        {"spawn_effect", l_spawn_effect},
        {"spawn_beam", l_spawn_beam},
        {"push_history", l_push_history},
        {"toast", l_toast},
        {"grant_resources", l_grant_resources},
        {"set_menu_banner", l_set_menu_banner},
        {nullptr, nullptr}
    };
    lua_newtable(L);
    luaL_setfuncs(L, kChFuncs, 0);
    lua_setglobal(L, "ch");
}

} // namespace

bool is_safe_mod_id(const std::string& id) {
    if (id.empty() || id.size() > 48) return false;
    for (char c : id) {
        unsigned char u = static_cast<unsigned char>(c);
        if (!((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
              (u >= '0' && u <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool is_safe_rel_path(const std::string& rel) {
    if (rel.empty() || rel.size() > 128) return false;
    if (rel[0] == '/' || rel[0] == '\\') return false;
    if (rel.find(':') != std::string::npos) return false;
    if (rel.find('\0') != std::string::npos) return false;
    std::string norm = rel;
    std::replace(norm.begin(), norm.end(), '\\', '/');
    if (norm.find("//") != std::string::npos) return false;
    std::string seg;
    for (size_t i = 0; i <= norm.size(); ++i) {
        if (i == norm.size() || norm[i] == '/') {
            if (seg.empty() || seg == "." || seg == "..") return false;
            seg.clear();
        } else {
            unsigned char c = static_cast<unsigned char>(norm[i]);
            if (c < 0x20u || c == 0x7Fu) return false;
            seg.push_back(norm[i]);
        }
    }
    return true;
}

bool is_allowed_extension(const std::string& rel) {
    std::string ext = to_lower(fs::path(rel).extension().string());
    return ext == ".json" || ext == ".lua" || ext == ".wav" || ext == ".txt" || ext == ".md";
}

bool inspect_mod_directory(const std::string& dir_path, ModDescriptor& out_desc,
                           LoadedMod* out_loaded, std::string* out_err) {
    std::error_code ec;
    fs::path root(dir_path);
    if (!fs::exists(root, ec) || !fs::is_directory(root, ec) || fs::is_symlink(root, ec)) {
        if (out_err) *out_err = "Mod directory missing or is a symlink";
        return false;
    }

    std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    size_t total_bytes = 0;
    std::string manifest_text;

    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    for (; it != end && !ec; it.increment(ec)) {
        const fs::path& cur = it->path();
        std::error_code sec;
        if (fs::is_symlink(cur, sec)) {
            if (out_err) *out_err = "Symlinks are forbidden inside mod directories";
            return false;
        }
        if (fs::is_directory(cur, sec)) continue;
        if (!fs::is_regular_file(cur, sec)) continue;

        if (files.size() >= kMaxModFiles) {
            if (out_err) *out_err = "Mod exceeds maximum file count (64)";
            return false;
        }
        std::string rel = fs::relative(cur, root, sec).generic_string();
        if (sec || !is_safe_rel_path(rel)) {
            if (out_err) *out_err = "Unsafe relative path inside mod: " + rel;
            return false;
        }
        if (!is_allowed_extension(rel)) {
            if (out_err) *out_err = "Forbidden file extension inside mod: " + rel;
            return false;
        }
        std::vector<uint8_t> bytes;
        if (!read_file_bytes(cur, bytes, kMaxModSingleFileBytes)) {
            if (out_err) *out_err = "Mod file exceeds 8 MB limit or cannot be read: " + rel;
            return false;
        }
        total_bytes += bytes.size();
        if (total_bytes > kMaxModTotalBytes) {
            if (out_err) *out_err = "Mod exceeds total size limit (16 MB)";
            return false;
        }
        if (rel == "mod.json") {
            manifest_text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
        files.emplace_back(std::move(rel), std::move(bytes));
    }

    if (manifest_text.empty()) {
        if (out_err) *out_err = "Missing mod.json manifest";
        return false;
    }

    std::sort(files.begin(), files.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    LoadedMod tmp_loaded;
    ModDescriptor desc;
    if (!parse_mod_json(manifest_text, root.generic_string(), desc, tmp_loaded, out_err)) {
        return false;
    }
    desc.total_bytes = static_cast<uint32_t>(total_bytes);
    desc.sha256 = compute_files_sha256(files);
    tmp_loaded.desc = desc;

    out_desc = desc;
    if (out_loaded) *out_loaded = std::move(tmp_loaded);
    return true;
}

bool pack_mod_bundle(const ModDescriptor& desc, ModBundle& out_bundle, std::string* out_err) {
    ModDescriptor verified;
    if (!inspect_mod_directory(desc.dir_path, verified, nullptr, out_err)) {
        return false;
    }

    out_bundle = ModBundle{};
    out_bundle.desc = verified;

    std::error_code ec;
    fs::path root(desc.dir_path);
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    for (; it != end && !ec; it.increment(ec)) {
        const fs::path& cur = it->path();
        if (fs::is_symlink(cur, ec) || !fs::is_regular_file(cur, ec)) continue;
        std::string rel = fs::relative(cur, root, ec).generic_string();
        if (ec || !is_safe_rel_path(rel) || !is_allowed_extension(rel)) {
            if (out_err) *out_err = "Unsafe file encountered during pack";
            return false;
        }
        ModBundleFile mf;
        mf.rel_path = rel;
        if (!read_file_bytes(cur, mf.bytes, kMaxModSingleFileBytes)) {
            if (out_err) *out_err = "Failed reading mod file during pack";
            return false;
        }
        out_bundle.files.push_back(std::move(mf));
    }

    std::sort(out_bundle.files.begin(), out_bundle.files.end(),
              [](const ModBundleFile& a, const ModBundleFile& b) { return a.rel_path < b.rel_path; });
    return true;
}

bool unpack_and_install_mod_bundle(const std::string& mods_root,
                                   const ModBundle& bundle,
                                   const std::string& expected_sha256,
                                   std::string* out_err) {
    if (!is_safe_mod_id(bundle.desc.id)) {
        if (out_err) *out_err = "Invalid mod ID in bundle";
        return false;
    }
    if (bundle.files.empty() || bundle.files.size() > kMaxModFiles) {
        if (out_err) *out_err = "Invalid mod file count in bundle";
        return false;
    }

    size_t total = 0;
    std::string manifest_text;
    std::vector<std::pair<std::string, std::vector<uint8_t>>> sorted_files;
    sorted_files.reserve(bundle.files.size());

    for (const auto& f : bundle.files) {
        if (!is_safe_rel_path(f.rel_path) || !is_allowed_extension(f.rel_path)) {
            if (out_err) *out_err = "Rejected unsafe path or extension in bundle: " + f.rel_path;
            return false;
        }
        if (f.bytes.size() > kMaxModSingleFileBytes) {
            if (out_err) *out_err = "Mod bundle file exceeds 8 MB limit: " + f.rel_path;
            return false;
        }
        total += f.bytes.size();
        if (total > kMaxModTotalBytes) {
            if (out_err) *out_err = "Mod bundle exceeds 16 MB total size limit";
            return false;
        }
        if (f.rel_path == "mod.json") {
            manifest_text.assign(reinterpret_cast<const char*>(f.bytes.data()), f.bytes.size());
        }
        sorted_files.emplace_back(f.rel_path, f.bytes);
    }

    if (manifest_text.empty()) {
        if (out_err) *out_err = "Bundle missing mod.json";
        return false;
    }

    std::sort(sorted_files.begin(), sorted_files.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    // Reject duplicate relative paths before hashing or extracting.
    for (size_t i = 1; i < sorted_files.size(); ++i) {
        if (sorted_files[i].first == sorted_files[i - 1].first) {
            if (out_err) *out_err = "Duplicate file path in mod bundle";
            return false;
        }
    }

    std::string actual_sha = compute_files_sha256(sorted_files);
    if (!expected_sha256.empty() && !crypto::sha256_equal(actual_sha, expected_sha256)) {
        if (out_err) *out_err = "SHA-256 verification failed (mod bundle corrupted or tampered)";
        return false;
    }

    ModDescriptor parsed_desc;
    LoadedMod parsed_loaded;
    if (!parse_mod_json(manifest_text, "", parsed_desc, parsed_loaded, out_err)) {
        return false;
    }
    if (parsed_desc.id != bundle.desc.id) {
        if (out_err) *out_err = "mod.json ID does not match bundle ID";
        return false;
    }

    std::error_code ec;
    fs::path root(mods_root);
    fs::create_directories(root, ec);
    fs::path staging = root / (".staging_" + bundle.desc.id);
    fs::path final_dir = root / bundle.desc.id;
    fs::remove_all(staging, ec);
    fs::create_directories(staging, ec);
    if (ec) {
        if (out_err) *out_err = "Failed creating staging directory";
        return false;
    }

    for (const auto& f : sorted_files) {
        fs::path target = staging / f.first;
        fs::create_directories(target.parent_path(), ec);
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            fs::remove_all(staging, ec);
            if (out_err) *out_err = "Failed writing extracted file: " + f.first;
            return false;
        }
        if (!f.second.empty()) {
            out.write(reinterpret_cast<const char*>(f.second.data()),
                      static_cast<std::streamsize>(f.second.size()));
        }
        if (!out.good()) {
            fs::remove_all(staging, ec);
            if (out_err) *out_err = "I/O error writing file: " + f.first;
            return false;
        }
    }

    fs::remove_all(final_dir, ec);
    fs::rename(staging, final_dir, ec);
    if (ec) {
        fs::remove_all(staging, ec);
        if (out_err) *out_err = "Failed committing installed mod directory";
        return false;
    }
    return true;
}

ModManager::~ModManager() {
    unload_all();
}

void ModManager::unload_all() {
    for (LuaVm* vm : vms_) {
        if (vm) {
            if (vm->L) lua_close(vm->L);
            delete vm;
        }
    }
    vms_.clear();
    loaded_.clear();
    toasts_.clear();
    custom_buildings_ = {};
    custom_building_count_ = 0;
    vanilla_overrides_.clear();
    all_effects_.clear();
    all_sounds_.clear();
    all_planets_.clear();
    merged_ui_ = ModUiTheme{};
    merged_net_ = ModNetDefaults{};
    tick_accum_ = 0.0f;
}

void ModManager::scan_and_load(const std::string& mods_dir,
                               const std::vector<std::string>& enabled_ids,
                               GameState* optional_state) {
    unload_all();
    errors_.clear();
    available_.clear();
    mods_dir_ = mods_dir;

    std::error_code ec;
    fs::path root(mods_dir);
    if (!fs::exists(root, ec)) {
        fs::create_directories(root, ec);
    }
    if (!fs::is_directory(root, ec)) return;

    std::vector<fs::path> subdirs;
    for (const auto& entry : fs::directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
        if (!entry.is_directory(ec)) continue;
        std::string name = entry.path().filename().string();
        if (name.empty() || name[0] == '.') continue;
        subdirs.push_back(entry.path());
    }
    std::sort(subdirs.begin(), subdirs.end());

    std::map<std::string, LoadedMod> parsed_by_id;
    for (const auto& dir : subdirs) {
        ModDescriptor desc;
        LoadedMod mod;
        std::string err;
        if (!inspect_mod_directory(dir.generic_string(), desc, &mod, &err)) {
            errors_.push_back(dir.filename().string() + ": " + err);
            continue;
        }
        if (parsed_by_id.count(desc.id)) {
            errors_.push_back(dir.filename().string() + ": duplicate mod id '" + desc.id + "'");
            continue;
        }
        available_.push_back(desc);
        parsed_by_id.emplace(desc.id, std::move(mod));
    }

    for (const auto& id : enabled_ids) {
        auto it = parsed_by_id.find(id);
        if (it == parsed_by_id.end()) continue;
        LoadedMod mod = std::move(it->second);

        // Merge buildings
        for (const auto& b : mod.buildings) {
            if (!b.override_name.empty()) {
                if (parse_vanilla_building(b.override_name) != BuildingType::None) {
                    vanilla_overrides_.push_back(b);
                }
            } else if (custom_building_count_ < kMaxCustomBuildings) {
                custom_buildings_[static_cast<size_t>(custom_building_count_)] = b;
                ++custom_building_count_;
            }
        }
        // Merge VFX
        for (const auto& fx : mod.effects) all_effects_.push_back(fx);
        // Merge sounds
        for (const auto& s : mod.sounds) all_sounds_.push_back(s);
        // Merge planets
        for (const auto& p : mod.planets) all_planets_.push_back(p);
        // Merge UI theme
        if (mod.ui.has_accent) {
            merged_ui_.has_accent = true;
            merged_ui_.accent = mod.ui.accent;
        }
        if (mod.ui.has_panel_tint) {
            merged_ui_.has_panel_tint = true;
            merged_ui_.panel_tint = mod.ui.panel_tint;
        }
        if (!mod.ui.menu_banner.empty()) merged_ui_.menu_banner = mod.ui.menu_banner;
        if (!mod.ui.window_title_suffix.empty()) merged_ui_.window_title_suffix = mod.ui.window_title_suffix;
        // Merge network defaults
        if (mod.net.has_default_port) {
            merged_net_.has_default_port = true;
            merged_net_.default_port = mod.net.default_port;
        }
        if (mod.net.has_allow_midgame_join) {
            merged_net_.has_allow_midgame_join = true;
            merged_net_.allow_midgame_join = mod.net.allow_midgame_join;
        }
        if (mod.net.has_snapshot_hz) {
            merged_net_.has_snapshot_hz = true;
            merged_net_.snapshot_hz = mod.net.snapshot_hz;
        }

        if (!mod.entry_script.empty()) {
            init_lua_vm(mod, optional_state);
        }
        loaded_.push_back(std::move(mod));
    }

    if (optional_state) {
        apply_to_game_state(*optional_state);
        hook_on_load(*optional_state);
    }
}

std::vector<ModDescriptor> ModManager::active_descriptors() const {
    std::vector<ModDescriptor> out;
    out.reserve(loaded_.size());
    for (const auto& m : loaded_) out.push_back(m.desc);
    return out;
}

std::vector<ModPlanetPreset> ModManager::all_planet_presets() const {
    return all_planets_;
}

void ModManager::apply_to_game_state(GameState& st) const {
    for (int i = 0; i < kMaxCustomBuildings; ++i) {
        auto& dst = st.custom_buildings[static_cast<size_t>(i)];
        if (i < custom_building_count_) {
            const auto& src = custom_buildings_[static_cast<size_t>(i)];
            dst.active = true;
            dst.id = src.id;
            dst.name = src.name;
            dst.short_code = src.short_code;
            dst.desc = src.desc;
            dst.metal_cost = src.metal_cost;
            dst.build_time = src.build_time;
            dst.energy_upkeep = src.energy_upkeep;
            dst.energy_prod = src.energy_prod;
            dst.raw_output = src.raw_output;
            dst.factory_cap = src.factory_cap;
            dst.wall_defense = src.wall_defense;
            dst.requires_coastal = src.requires_coastal;
            dst.miniature_color = src.miniature_color;
            dst.miniature_shape = src.miniature_shape;
        } else {
            dst = CustomBuildingDef{};
        }
    }

    st.vanilla_building_overrides = {};
    for (const auto& ov : vanilla_overrides_) {
        BuildingType bt = parse_vanilla_building(ov.override_name);
        if (bt == BuildingType::None || static_cast<int>(bt) >= kBuildingTypeCount) continue;
        auto& dst = st.vanilla_building_overrides[static_cast<size_t>(bt)];
        dst.active = true;
        dst.id = ov.id;
        dst.name = ov.name;
        dst.short_code = ov.short_code;
        dst.desc = ov.desc;
        dst.metal_cost = ov.metal_cost;
        dst.build_time = ov.build_time;
        dst.energy_upkeep = ov.energy_upkeep;
        dst.energy_prod = ov.energy_prod;
        dst.raw_output = ov.raw_output;
        dst.factory_cap = ov.factory_cap;
        dst.wall_defense = ov.wall_defense;
        dst.requires_coastal = ov.requires_coastal;
    }

    st.mod_vfx_defs.clear();
    for (const auto& fx : all_effects_) {
        GameState::ModVfxRuntimeDef rt;
        rt.id = fx.id;
        rt.color = fx.color;
        rt.radius = fx.radius;
        rt.duration = fx.duration;
        rt.ring = fx.ring;
        rt.beam = fx.beam;
        st.mod_vfx_defs.push_back(std::move(rt));
    }
}

std::vector<ModToast> ModManager::drain_toasts() {
    std::vector<ModToast> out;
    out.swap(toasts_);
    return out;
}

bool ModManager::init_lua_vm(const LoadedMod& mod, GameState* opt_state) {
    fs::path script_path = fs::path(mod.desc.dir_path) / mod.entry_script;
    std::vector<uint8_t> code;
    if (!read_file_bytes(script_path, code, kMaxModSingleFileBytes)) {
        errors_.push_back(mod.desc.id + ": failed reading script " + mod.entry_script);
        return false;
    }

    auto* vm = new LuaVm();
    vm->mod_id = mod.desc.id;
    vm->mgr = this;
    vm->alloc.used_bytes = 0;
    vm->alloc.limit_bytes = kLuaMemoryCapBytes;

    lua_State* L = lua_newstate(&capped_lua_alloc, &vm->alloc);
    if (!L) {
        delete vm;
        errors_.push_back(mod.desc.id + ": failed allocating Lua VM");
        return false;
    }
    vm->L = L;

    open_safe_lua_libs(L);
    register_ch_api(L, this, &toasts_, mod.desc.id);

    lua_pushlightuserdata(L, opt_state);
    lua_setfield(L, LUA_REGISTRYINDEX, "_ch_state");

    lua_sethook(L, &lua_instruction_limit_hook, LUA_MASKCOUNT, kLuaMaxInstructionsPerHook);
    int load_rc = luaL_loadbufferx(L, reinterpret_cast<const char*>(code.data()),
                                   code.size(), mod.entry_script.c_str(), "t");
    if (load_rc != LUA_OK) {
        const char* msg = lua_tostring(L, -1);
        errors_.push_back(mod.desc.id + " Lua compile error: " + (msg ? msg : "unknown"));
        lua_close(L);
        delete vm;
        return false;
    }
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        const char* msg = lua_tostring(L, -1);
        errors_.push_back(mod.desc.id + " Lua init error: " + (msg ? msg : "unknown"));
        lua_close(L);
        delete vm;
        return false;
    }

    vms_.push_back(vm);
    return true;
}

void ModManager::call_hook(const char* hook_name, GameState& st, int nargs,
                           const std::function<void(lua_State*)>& push_args) {
    for (LuaVm* vm : vms_) {
        if (!vm || !vm->L) continue;
        lua_State* L = vm->L;
        lua_pushlightuserdata(L, &st);
        lua_setfield(L, LUA_REGISTRYINDEX, "_ch_state");

        lua_getglobal(L, hook_name);
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 1);
            continue;
        }
        if (push_args) push_args(L);
        lua_sethook(L, &lua_instruction_limit_hook, LUA_MASKCOUNT, kLuaMaxInstructionsPerHook);
        if (lua_pcall(L, nargs, 0, 0) != LUA_OK) {
            const char* msg = lua_tostring(L, -1);
            errors_.push_back(vm->mod_id + " " + hook_name + ": " + (msg ? msg : "error"));
            lua_pop(L, 1);
        }
    }
}

void ModManager::hook_on_load(GameState& st) {
    call_hook("on_load", st, 0);
}

void ModManager::hook_on_match_start(GameState& st) {
    call_hook("on_match_start", st, 0);
}

void ModManager::hook_on_tick(GameState& st, float dt) {
    if (vms_.empty()) return;
    tick_accum_ += dt;
    if (tick_accum_ < 0.5f) return;
    float elapsed = tick_accum_;
    tick_accum_ = 0.0f;
    call_hook("on_tick", st, 1, [elapsed](lua_State* L) {
        lua_pushnumber(L, static_cast<lua_Number>(elapsed));
    });
}

void ModManager::hook_on_building_complete(GameState& st, TileId tile, int slot, int building_type) {
    if (vms_.empty()) return;
    call_hook("on_building_complete", st, 3, [tile, slot, building_type](lua_State* L) {
        lua_pushinteger(L, tile);
        lua_pushinteger(L, slot);
        lua_pushinteger(L, building_type);
    });
}

void ModManager::hook_on_tile_captured(GameState& st, TileId tile, NationId new_owner, NationId old_owner) {
    if (vms_.empty()) return;
    call_hook("on_tile_captured", st, 3, [tile, new_owner, old_owner](lua_State* L) {
        lua_pushinteger(L, tile);
        lua_pushinteger(L, new_owner);
        lua_pushinteger(L, old_owner);
    });
}

void ModManager::hook_on_nuke_detonate(GameState& st, TileId target, NationId attacker) {
    if (vms_.empty()) return;
    call_hook("on_nuke_detonate", st, 2, [target, attacker](lua_State* L) {
        lua_pushinteger(L, target);
        lua_pushinteger(L, attacker);
    });
}

void ModManager::hook_on_war_declared(GameState& st, NationId a, NationId b) {
    if (vms_.empty()) return;
    call_hook("on_war_declared", st, 2, [a, b](lua_State* L) {
        lua_pushinteger(L, a);
        lua_pushinteger(L, b);
    });
}

} // namespace ch::mods
