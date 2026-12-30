#include "mods/mod_manager.hpp"
#include "core/crypto.hpp"
#include "map_gen/world_gen.hpp"
#include "simulation/combat.hpp"
#include "simulation/game_state.hpp"
#include "simulation/logistics.hpp"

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
    if (l == "storagedepot" || l == "storage_depot" || l == "depot" || l == "storage") return BuildingType::StorageDepot;
    if (l == "seamine" || l == "sea_mine" || l == "mine_sea") return BuildingType::SeaMine;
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
    if (root.get_bool("console", false)) {
        desc.caps |= ModCap_Console;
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
            e.water_only = item.get_bool("water_only", false);
            std::string col = item.get_string("color", "");
            if (!col.empty()) parse_hex_color(col, e.miniature_color);
            e.miniature_shape = to_lower(item.get_string("shape", "block"));
            loaded.buildings.push_back(std::move(e));
        }
    }

    if (const auto* units = root.find("units"); units && units->is_array()) {
        if (!units->arr_val.empty()) desc.caps |= ModCap_Units;
        for (const auto& item : units->arr_val) {
            if (!item.is_object()) continue;
            ModUnitEntry u;
            u.mod_id = desc.id;
            u.id = item.get_string("id");
            if (!is_safe_mod_id(u.id)) continue;
            u.name = item.get_string("name", u.id).substr(0, 40);
            u.short_code = item.get_string("short_code", "CU").substr(0, 4);
            u.domain = to_lower(item.get_string("domain", "space"));
            if (u.domain != "land" && u.domain != "sea" && u.domain != "air" && u.domain != "space") {
                u.domain = "space";
            }
            u.metal_cost = std::clamp(static_cast<float>(item.get_number("metal_cost", 120.0)), 0.0f, 5000.0f);
            u.energy_cost = std::clamp(static_cast<float>(item.get_number("energy_cost", 60.0)), 0.0f, 5000.0f);
            u.max_hp = std::clamp(static_cast<float>(item.get_number("max_hp", 120.0)), 1.0f, 10000.0f);
            u.speed = std::clamp(static_cast<float>(item.get_number("speed", 0.45)), 0.02f, 5.0f);
            u.attack = std::clamp(static_cast<float>(item.get_number("attack", 16.0)), 0.0f, 500.0f);
            u.attack_range = std::clamp(static_cast<float>(item.get_number("attack_range", 0.35)), 0.05f, 3.0f);
            u.altitude = std::clamp(static_cast<float>(item.get_number("altitude", 5.5)), 0.2f, 12.0f);
            u.can_travel_planets = item.get_bool("can_travel_planets", u.domain == "space");
            std::string col = item.get_string("color", "#0ea5e9");
            parse_hex_color(col, u.color);
            u.shape = to_lower(item.get_string("shape", "ship"));
            loaded.unit_types.push_back(std::move(u));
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

// ---------- Modding API v2: World, Nations, Units, Diplomacy ----------

int l_get_player_nation(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    lua_pushinteger(L, mgr ? static_cast<lua_Integer>(mgr->ctx_player_nation()) : 1);
    return 1;
}

int l_get_selected_tile(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    lua_pushinteger(L, mgr ? static_cast<lua_Integer>(mgr->ctx_selected_tile()) : kInvalidTile);
    return 1;
}

int l_set_tile_owner(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    NationId ow = static_cast<NationId>(luaL_checkinteger(L, 2));
    if (st && tid >= 0 && tid < static_cast<int>(st->tiles.size())) {
        st->tiles[static_cast<size_t>(tid)].owner = ow;
        recompute_supply_zones(*st);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_set_tile_biome(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    int b = std::clamp(static_cast<int>(luaL_checkinteger(L, 2)), 0, 2);
    if (st && tid >= 0 && tid < static_cast<int>(st->tiles.size())) {
        st->tiles[static_cast<size_t>(tid)].biome = static_cast<Biome>(b);
        st->planet_mesh_dirty = true;
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_set_tile_deposit(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    int dep = std::clamp(static_cast<int>(luaL_checkinteger(L, 2)), 0, 3);
    if (st && tid >= 0 && tid < static_cast<int>(st->tiles.size())) {
        st->tiles[static_cast<size_t>(tid)].deposit = static_cast<DepositRichness>(dep);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_get_tile_neighbors(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    lua_newtable(L);
    if (st && tid >= 0 && tid < static_cast<int>(st->tiles.size())) {
        const auto& nbs = st->tiles[static_cast<size_t>(tid)].neighbors;
        for (size_t i = 0; i < nbs.size(); ++i) {
            lua_pushinteger(L, nbs[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
    }
    return 1;
}

int l_build_instant(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    int slot = static_cast<int>(luaL_checkinteger(L, 2));
    int bt_raw = static_cast<int>(luaL_checkinteger(L, 3));
    if (st && tid >= 0 && tid < static_cast<int>(st->tiles.size()) &&
        slot >= 0 && slot < kMaxBuildingSlots && bt_raw >= 1 && bt_raw < kMaxBuildingTypes) {
        auto& sl = st->tiles[static_cast<size_t>(tid)].slots[slot];
        sl = BuildingSlot{};
        sl.type = static_cast<BuildingType>(bt_raw);
        sl.slot_owner = static_cast<NationId>(luaL_optinteger(L, 4, st->tiles[static_cast<size_t>(tid)].owner));
        sl.build_progress = 1.0f;
        sl.operational = true;
        recompute_supply_zones(*st);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_clear_slot(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    int slot = static_cast<int>(luaL_checkinteger(L, 2));
    if (st && tid >= 0 && tid < static_cast<int>(st->tiles.size()) &&
        slot >= 0 && slot < kMaxBuildingSlots) {
        st->tiles[static_cast<size_t>(tid)].slots[slot] = BuildingSlot{};
        recompute_supply_zones(*st);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_recompute_zones(lua_State* L) {
    if (GameState* st = get_state_from_lua(L)) recompute_supply_zones(*st);
    return 0;
}

int l_detonate_nuke(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    NationId att = static_cast<NationId>(luaL_optinteger(L, 2, 1));
    if (st && tid >= 0 && tid < static_cast<int>(st->tiles.size())) {
        detonate_nuke(*st, att, tid);
        recompute_supply_zones(*st);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_list_nations(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_newtable(L);
    if (!st) return 1;
    for (size_t i = 0; i < st->nations.size(); ++i) {
        const auto& n = st->nations[i];
        lua_newtable(L);
        lua_pushinteger(L, n.id); lua_setfield(L, -2, "id");
        lua_pushstring(L, n.name.c_str()); lua_setfield(L, -2, "name");
        lua_pushboolean(L, n.alive ? 1 : 0); lua_setfield(L, -2, "alive");
        lua_pushinteger(L, n.tile_count); lua_setfield(L, -2, "tiles");
        lua_pushnumber(L, n.total_metal); lua_setfield(L, -2, "metal");
        lua_pushnumber(L, n.total_energy); lua_setfield(L, -2, "energy");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_set_nation_name(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    NationId id = static_cast<NationId>(luaL_checkinteger(L, 1));
    const char* name = luaL_checkstring(L, 2);
    if (st && name) {
        if (auto* n = st->find_nation(id)) {
            n->name = std::string(name).substr(0, 48);
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_set_nation_color(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    NationId id = static_cast<NationId>(luaL_checkinteger(L, 1));
    const char* hex = luaL_checkstring(L, 2);
    Color4 c;
    if (st && hex && parse_hex_color(hex, c)) {
        if (auto* n = st->find_nation(id)) {
            n->color = c;
            n->color.a = 1.0f;
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_set_resources(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    NationId id = static_cast<NationId>(luaL_checkinteger(L, 1));
    float m = std::max(0.0f, static_cast<float>(luaL_checknumber(L, 2)));
    float e = std::max(0.0f, static_cast<float>(luaL_checknumber(L, 3)));
    if (st) {
        if (auto* z = st->richest_zone(id)) {
            z->metal = m;
            z->energy = std::min(e, z->energy_cap);
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_get_rules(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_newtable(L);
    if (!st) return 1;
    lua_pushnumber(L, st->rules.economy_output_mult); lua_setfield(L, -2, "economy_output_mult");
    lua_pushnumber(L, st->rules.economy_cost_mult); lua_setfield(L, -2, "economy_cost_mult");
    lua_pushnumber(L, st->rules.capture_speed_mult); lua_setfield(L, -2, "capture_speed_mult");
    lua_pushnumber(L, st->rules.doomstack_penalty_mult); lua_setfield(L, -2, "doomstack_penalty_mult");
    lua_pushnumber(L, st->rules.wall_defense_mult); lua_setfield(L, -2, "wall_defense_mult");
    return 1;
}

int l_set_rule(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    const char* key = luaL_checkstring(L, 1);
    float val = static_cast<float>(luaL_checknumber(L, 2));
    if (!st || !key) { lua_pushboolean(L, 0); return 1; }
    std::string k(key);
    bool ok = true;
    if (k == "economy_output_mult") st->rules.economy_output_mult = clamp_val(val, 0.25f, 4.0f);
    else if (k == "economy_cost_mult") st->rules.economy_cost_mult = clamp_val(val, 0.25f, 4.0f);
    else if (k == "capture_speed_mult") st->rules.capture_speed_mult = clamp_val(val, 0.25f, 3.0f);
    else if (k == "doomstack_penalty_mult") st->rules.doomstack_penalty_mult = clamp_val(val, 0.0f, 2.5f);
    else if (k == "wall_defense_mult") st->rules.wall_defense_mult = clamp_val(val, 0.25f, 2.5f);
    else ok = false;
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

int l_spawn_division(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    NationId owner = static_cast<NationId>(luaL_checkinteger(L, 2));
    float l = std::max(0.0f, static_cast<float>(luaL_optnumber(L, 3, 10.0)));
    float h = std::max(0.0f, static_cast<float>(luaL_optnumber(L, 4, 0.0)));
    if (!st || tid < 0 || tid >= static_cast<int>(st->tiles.size()) ||
        st->tiles[static_cast<size_t>(tid)].biome == Biome::Water || (l < 0.5f && h < 0.5f)) {
        lua_pushinteger(L, 0);
        return 1;
    }
    Division d;
    d.id = st->next_div_id++;
    d.owner = owner;
    d.tile = tid;
    d.light_count = l;
    d.heavy_count = h;
    st->divisions.push_back(d);
    lua_pushinteger(L, static_cast<lua_Integer>(d.id));
    return 1;
}

int l_list_divisions(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_newtable(L);
    if (!st) return 1;
    for (size_t i = 0; i < st->divisions.size(); ++i) {
        const auto& d = st->divisions[i];
        lua_newtable(L);
        lua_pushinteger(L, d.id); lua_setfield(L, -2, "id");
        lua_pushinteger(L, d.owner); lua_setfield(L, -2, "owner");
        lua_pushinteger(L, d.tile); lua_setfield(L, -2, "tile");
        lua_pushnumber(L, d.light_count); lua_setfield(L, -2, "light");
        lua_pushnumber(L, d.heavy_count); lua_setfield(L, -2, "heavy");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_remove_division(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    DivisionId did = static_cast<DivisionId>(luaL_checkinteger(L, 1));
    if (st) {
        if (auto* d = st->find_division(did)) {
            d->light_count = 0.0f;
            d->heavy_count = 0.0f;
            st->sanitize_divisions();
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_spawn_ship(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    NationId owner = static_cast<NationId>(luaL_checkinteger(L, 2));
    int type_i = std::clamp(static_cast<int>(luaL_optinteger(L, 3, 0)), 0, 2);
    if (!st || tid < 0 || tid >= static_cast<int>(st->tiles.size()) ||
        st->tiles[static_cast<size_t>(tid)].biome != Biome::Water) {
        lua_pushinteger(L, 0);
        return 1;
    }
    NavalUnit s;
    s.id = st->next_naval_id++;
    s.owner = owner;
    s.type = static_cast<NavalUnitType>(type_i);
    s.current_tile = tid;
    s.max_hp = (s.type == NavalUnitType::Warship) ? 140.0f : 75.0f;
    s.hp = s.max_hp;
    st->naval_units.push_back(s);
    lua_pushinteger(L, static_cast<lua_Integer>(s.id));
    return 1;
}

int l_spawn_air(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    int tid = static_cast<int>(luaL_checkinteger(L, 1));
    NationId owner = static_cast<NationId>(luaL_checkinteger(L, 2));
    int type_i = std::clamp(static_cast<int>(luaL_optinteger(L, 3, 0)), 0, 2);
    if (!st || tid < 0 || tid >= static_cast<int>(st->tiles.size())) {
        lua_pushinteger(L, 0);
        return 1;
    }
    AirUnit a;
    a.id = st->next_air_id++;
    a.owner = owner;
    a.type = static_cast<AirUnitType>(type_i);
    a.home_tile = tid;
    a.pos_sphere = st->tiles[static_cast<size_t>(tid)].center;
    st->air_units.push_back(a);
    lua_pushinteger(L, static_cast<lua_Integer>(a.id));
    return 1;
}

int l_register_unit_type(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!st || st->mod_unit_types.size() >= 32) { lua_pushboolean(L, 0); return 1; }
    ModUnitTypeDef u;
    u.mod_id = get_mod_id_from_lua(L);
    lua_getfield(L, 1, "id"); u.id = lua_isstring(L, -1) ? lua_tostring(L, -1) : ""; lua_pop(L, 1);
    if (!is_safe_mod_id(u.id)) { lua_pushboolean(L, 0); return 1; }
    lua_getfield(L, 1, "name"); if (lua_isstring(L, -1)) u.name = std::string(lua_tostring(L, -1)).substr(0, 40); lua_pop(L, 1);
    if (u.name.empty()) u.name = u.id;
    lua_getfield(L, 1, "domain"); if (lua_isstring(L, -1)) u.domain = to_lower(lua_tostring(L, -1)); lua_pop(L, 1);
    lua_getfield(L, 1, "max_hp"); if (lua_isnumber(L, -1)) u.max_hp = std::max(1.0f, static_cast<float>(lua_tonumber(L, -1))); lua_pop(L, 1);
    lua_getfield(L, 1, "speed"); if (lua_isnumber(L, -1)) u.speed = clamp_val(static_cast<float>(lua_tonumber(L, -1)), 0.02f, 5.0f); lua_pop(L, 1);
    lua_getfield(L, 1, "attack"); if (lua_isnumber(L, -1)) u.attack = std::max(0.0f, static_cast<float>(lua_tonumber(L, -1))); lua_pop(L, 1);
    lua_getfield(L, 1, "altitude"); if (lua_isnumber(L, -1)) u.altitude = clamp_val(static_cast<float>(lua_tonumber(L, -1)), 0.2f, 12.0f); lua_pop(L, 1);
    lua_getfield(L, 1, "color"); if (lua_isstring(L, -1)) parse_hex_color(lua_tostring(L, -1), u.color); lua_pop(L, 1);
    lua_getfield(L, 1, "shape"); if (lua_isstring(L, -1)) u.shape = to_lower(lua_tostring(L, -1)); lua_pop(L, 1);
    for (auto& existing : st->mod_unit_types) {
        if (existing.id == u.id) { existing = u; lua_pushboolean(L, 1); return 1; }
    }
    st->mod_unit_types.push_back(std::move(u));
    lua_pushboolean(L, 1);
    return 1;
}

int l_spawn_custom_unit(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    const char* type_id = luaL_checkstring(L, 1);
    NationId owner = static_cast<NationId>(luaL_checkinteger(L, 2));
    int tid = static_cast<int>(luaL_checkinteger(L, 3));
    if (!st || !type_id || st->custom_units.size() >= 256 ||
        tid < 0 || tid >= static_cast<int>(st->tiles.size())) {
        lua_pushinteger(L, 0);
        return 1;
    }
    const auto* def = st->find_unit_type(type_id);
    if (!def) { lua_pushinteger(L, 0); return 1; }
    CustomUnit u;
    u.id = st->next_custom_unit_id++;
    u.type_id = def->id;
    u.owner = owner;
    u.planet_id = st->active_planet_id;
    u.tile = tid;
    u.pos_sphere = st->tiles[static_cast<size_t>(tid)].center;
    u.max_hp = def->max_hp;
    u.hp = def->max_hp;
    st->custom_units.push_back(std::move(u));
    lua_pushinteger(L, static_cast<lua_Integer>(st->custom_units.back().id));
    return 1;
}

int l_move_custom_unit(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    uint32_t uid = static_cast<uint32_t>(luaL_checkinteger(L, 1));
    int target = static_cast<int>(luaL_checkinteger(L, 2));
    if (st && target >= 0 && target < static_cast<int>(st->tiles.size())) {
        if (auto* u = st->find_custom_unit(uid)) {
            u->target_tile = target;
            u->move_t = 0.0f;
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_list_custom_units(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_newtable(L);
    if (!st) return 1;
    for (size_t i = 0; i < st->custom_units.size(); ++i) {
        const auto& u = st->custom_units[i];
        lua_newtable(L);
        lua_pushinteger(L, u.id); lua_setfield(L, -2, "id");
        lua_pushstring(L, u.type_id.c_str()); lua_setfield(L, -2, "type_id");
        lua_pushinteger(L, u.owner); lua_setfield(L, -2, "owner");
        lua_pushstring(L, u.planet_id.c_str()); lua_setfield(L, -2, "planet_id");
        lua_pushinteger(L, u.tile); lua_setfield(L, -2, "tile");
        lua_pushnumber(L, u.hp); lua_setfield(L, -2, "hp");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_remove_custom_unit(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    uint32_t uid = static_cast<uint32_t>(luaL_checkinteger(L, 1));
    if (st) {
        auto it = std::remove_if(st->custom_units.begin(), st->custom_units.end(),
                                 [uid](const CustomUnit& u) { return u.id == uid; });
        if (it != st->custom_units.end()) {
            st->custom_units.erase(it, st->custom_units.end());
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_set_war(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    NationId a = static_cast<NationId>(luaL_checkinteger(L, 1));
    NationId b = static_cast<NationId>(luaL_checkinteger(L, 2));
    bool war = (lua_toboolean(L, 3) != 0);
    if (st) {
        bool ok = war ? st->diplomacy.declare_war(*st, a, b) : st->diplomacy.make_peace(*st, a, b, 60.0f);
        lua_pushboolean(L, ok ? 1 : 0);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_set_ally(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    NationId a = static_cast<NationId>(luaL_checkinteger(L, 1));
    NationId b = static_cast<NationId>(luaL_checkinteger(L, 2));
    bool ally = (lua_toboolean(L, 3) != 0);
    if (st) {
        lua_pushboolean(L, st->diplomacy.set_alliance(*st, a, b, ally) ? 1 : 0);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_set_relation(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    NationId a = static_cast<NationId>(luaL_checkinteger(L, 1));
    NationId b = static_cast<NationId>(luaL_checkinteger(L, 2));
    float val = clamp_val(static_cast<float>(luaL_checknumber(L, 3)), -100.0f, 100.0f);
    if (st) {
        if (auto* p = st->diplomacy.get_pair(a, b)) {
            p->relation = val;
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

// ---------- ch.planets ----------

int l_planets_create(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!st || st->extra_planets.size() >= 8) { lua_pushboolean(L, 0); return 1; }
    PlanetLayer pl;
    lua_getfield(L, 1, "id"); if (lua_isstring(L, -1)) pl.id = lua_tostring(L, -1); lua_pop(L, 1);
    if (!is_safe_mod_id(pl.id) || pl.id == st->active_planet_id) { lua_pushboolean(L, 0); return 1; }
    for (const auto& ex : st->extra_planets) {
        if (ex.id == pl.id) { lua_pushboolean(L, 1); return 1; }
    }
    lua_getfield(L, 1, "name"); pl.name = lua_isstring(L, -1) ? std::string(lua_tostring(L, -1)).substr(0, 48) : pl.id; lua_pop(L, 1);
    lua_getfield(L, 1, "description"); if (lua_isstring(L, -1)) pl.description = std::string(lua_tostring(L, -1)).substr(0, 140); lua_pop(L, 1);
    lua_getfield(L, 1, "surface_tint"); if (lua_isstring(L, -1)) parse_hex_color(lua_tostring(L, -1), pl.surface_tint); lua_pop(L, 1);
    lua_getfield(L, 1, "atmo_tint"); if (lua_isstring(L, -1)) parse_hex_color(lua_tostring(L, -1), pl.atmosphere_tint); lua_pop(L, 1);

    WorldGenConfig cfg;
    cfg.freq_n = 6;
    cfg.num_nations = 0;
    cfg.water_fraction = 0.20f;
    cfg.highland_fraction = 0.30f;
    cfg.neutral_fraction = 1.0f;
    cfg.seed = 900100ULL + static_cast<uint64_t>(st->extra_planets.size() * 777ULL);
    lua_getfield(L, 1, "freq_n"); if (lua_isnumber(L, -1)) cfg.freq_n = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 6, 12); lua_pop(L, 1);
    lua_getfield(L, 1, "num_nations"); if (lua_isnumber(L, -1)) cfg.num_nations = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 0, 16); lua_pop(L, 1);
    lua_getfield(L, 1, "water_fraction"); if (lua_isnumber(L, -1)) cfg.water_fraction = clamp_val(static_cast<float>(lua_tonumber(L, -1)), 0.0f, 1.0f); lua_pop(L, 1);
    lua_getfield(L, 1, "highland_fraction"); if (lua_isnumber(L, -1)) cfg.highland_fraction = clamp_val(static_cast<float>(lua_tonumber(L, -1)), 0.0f, 1.0f); lua_pop(L, 1);
    lua_getfield(L, 1, "seed"); if (lua_isnumber(L, -1)) cfg.seed = static_cast<uint64_t>(std::max(0.0, lua_tonumber(L, -1))); lua_pop(L, 1);
    cfg.seed_text = std::to_string(cfg.seed);

    GeneratedWorld gw = generate_world(cfg);
    pl.gen_cfg = cfg;
    pl.freq_n = gw.mesh.freq_n;
    pl.avg_tile_radius = gw.mesh.avg_tile_radius;
    pl.tiles.resize(gw.mesh.tiles.size());
    for (size_t i = 0; i < gw.mesh.tiles.size(); ++i) {
        TileState ts;
        ts.id = gw.mesh.tiles[i].id;
        ts.center = gw.mesh.tiles[i].center;
        ts.corners = gw.mesh.tiles[i].corners;
        ts.neighbors = gw.mesh.tiles[i].neighbors;
        ts.is_pentagon = gw.mesh.tiles[i].is_pentagon;
        ts.biome = gw.biomes[i];
        ts.elevation = gw.elevations[i];
        ts.deposit = (i < gw.deposits.size()) ? gw.deposits[i] : DepositRichness::Normal;
        ts.is_coastal = gw.is_coastal[i];
        pl.tiles[i] = std::move(ts);
    }
    st->extra_planets.push_back(std::move(pl));
    lua_pushboolean(L, 1);
    return 1;
}

int l_planets_list(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_newtable(L);
    if (!st) return 1;
    int idx = 1;
    lua_newtable(L);
    lua_pushstring(L, st->active_planet_id.c_str()); lua_setfield(L, -2, "id");
    lua_pushstring(L, st->active_planet_name.c_str()); lua_setfield(L, -2, "name");
    lua_pushinteger(L, static_cast<lua_Integer>(st->tiles.size())); lua_setfield(L, -2, "tiles");
    lua_pushboolean(L, 1); lua_setfield(L, -2, "active");
    lua_rawseti(L, -2, idx++);
    for (const auto& pl : st->extra_planets) {
        lua_newtable(L);
        lua_pushstring(L, pl.id.c_str()); lua_setfield(L, -2, "id");
        lua_pushstring(L, pl.name.c_str()); lua_setfield(L, -2, "name");
        lua_pushinteger(L, static_cast<lua_Integer>(pl.tiles.size())); lua_setfield(L, -2, "tiles");
        lua_pushboolean(L, 0); lua_setfield(L, -2, "active");
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int l_planets_active(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_newtable(L);
    if (!st) return 1;
    lua_pushstring(L, st->active_planet_id.c_str()); lua_setfield(L, -2, "id");
    lua_pushstring(L, st->active_planet_name.c_str()); lua_setfield(L, -2, "name");
    lua_pushinteger(L, static_cast<lua_Integer>(st->tiles.size())); lua_setfield(L, -2, "tiles");
    return 1;
}

int l_planets_switch_to(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    const char* pid = luaL_checkstring(L, 1);
    lua_pushboolean(L, (st && pid && st->switch_active_planet(pid)) ? 1 : 0);
    return 1;
}

int l_planets_launch_transit(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!st || st->transits.size() >= 128) { lua_pushinteger(L, 0); return 1; }
    InterplanetaryTransit tr;
    tr.id = st->next_transit_id++;
    tr.from_planet = st->active_planet_id;
    lua_getfield(L, 1, "to"); if (lua_isstring(L, -1)) tr.to_planet = lua_tostring(L, -1); lua_pop(L, 1);
    bool exists = (tr.to_planet == st->active_planet_id);
    for (const auto& pl : st->extra_planets) if (pl.id == tr.to_planet) { exists = true; break; }
    if (!exists) { lua_pushinteger(L, 0); return 1; }
    lua_getfield(L, 1, "owner"); tr.owner = lua_isnumber(L, -1) ? static_cast<NationId>(lua_tointeger(L, -1)) : 1; lua_pop(L, 1);
    lua_getfield(L, 1, "unit_type"); if (lua_isstring(L, -1)) tr.unit_type_id = lua_tostring(L, -1); lua_pop(L, 1);
    lua_getfield(L, 1, "label"); if (lua_isstring(L, -1)) tr.label = std::string(lua_tostring(L, -1)).substr(0, 64); lua_pop(L, 1);
    lua_getfield(L, 1, "light"); if (lua_isnumber(L, -1)) tr.light_count = std::max(0.0f, static_cast<float>(lua_tonumber(L, -1))); lua_pop(L, 1);
    lua_getfield(L, 1, "heavy"); if (lua_isnumber(L, -1)) tr.heavy_count = std::max(0.0f, static_cast<float>(lua_tonumber(L, -1))); lua_pop(L, 1);
    lua_getfield(L, 1, "metal"); if (lua_isnumber(L, -1)) tr.cargo_metal = std::max(0.0f, static_cast<float>(lua_tonumber(L, -1))); lua_pop(L, 1);
    lua_getfield(L, 1, "energy"); if (lua_isnumber(L, -1)) tr.cargo_energy = std::max(0.0f, static_cast<float>(lua_tonumber(L, -1))); lua_pop(L, 1);
    lua_getfield(L, 1, "target_tile"); if (lua_isnumber(L, -1)) tr.target_tile = static_cast<TileId>(lua_tointeger(L, -1)); lua_pop(L, 1);
    lua_getfield(L, 1, "duration"); if (lua_isnumber(L, -1)) tr.duration = clamp_val(static_cast<float>(lua_tonumber(L, -1)), 0.5f, 300.0f); lua_pop(L, 1);
    st->transits.push_back(tr);
    lua_pushinteger(L, static_cast<lua_Integer>(tr.id));
    return 1;
}

int l_planets_list_transits(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    lua_newtable(L);
    if (!st) return 1;
    for (size_t i = 0; i < st->transits.size(); ++i) {
        const auto& tr = st->transits[i];
        lua_newtable(L);
        lua_pushinteger(L, tr.id); lua_setfield(L, -2, "id");
        lua_pushstring(L, tr.from_planet.c_str()); lua_setfield(L, -2, "from");
        lua_pushstring(L, tr.to_planet.c_str()); lua_setfield(L, -2, "to");
        lua_pushstring(L, tr.label.c_str()); lua_setfield(L, -2, "label");
        lua_pushnumber(L, tr.elapsed); lua_setfield(L, -2, "elapsed");
        lua_pushnumber(L, tr.duration); lua_setfield(L, -2, "duration");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// ---------- ch.ui ----------

int l_ui_create_panel(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    const char* pid = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    if (!mgr || !pid || !is_safe_mod_id(pid)) { lua_pushboolean(L, 0); return 1; }
    std::string mod_id = get_mod_id_from_lua(L);
    ModUiPanel* p = mgr->find_panel(pid);
    if (!p) {
        if (mgr->panels().size() >= 12) { lua_pushboolean(L, 0); return 1; }
        ModUiPanel np;
        np.id = pid;
        np.mod_id = mod_id;
        mgr->panels_mut().push_back(std::move(np));
        p = &mgr->panels_mut().back();
    }
    p->mod_id = mod_id;
    lua_getfield(L, 2, "title"); if (lua_isstring(L, -1)) p->title = std::string(lua_tostring(L, -1)).substr(0, 64); lua_pop(L, 1);
    lua_getfield(L, 2, "x"); if (lua_isnumber(L, -1)) p->rect.x = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
    lua_getfield(L, 2, "y"); if (lua_isnumber(L, -1)) p->rect.y = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
    lua_getfield(L, 2, "w"); if (lua_isnumber(L, -1)) p->rect.w = clamp_val(static_cast<float>(lua_tonumber(L, -1)), 220.0f, 820.0f); lua_pop(L, 1);
    lua_getfield(L, 2, "h"); if (lua_isnumber(L, -1)) p->rect.h = clamp_val(static_cast<float>(lua_tonumber(L, -1)), 140.0f, 640.0f); lua_pop(L, 1);
    lua_getfield(L, 2, "hotkey"); if (lua_isstring(L, -1)) p->hotkey = std::string(lua_tostring(L, -1)).substr(0, 16); lua_pop(L, 1);
    lua_getfield(L, 2, "visible"); if (lua_isboolean(L, -1)) p->visible = (lua_toboolean(L, -1) != 0); lua_pop(L, 1);
    lua_pushboolean(L, 1);
    return 1;
}

int l_ui_set_visible(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    const char* pid = luaL_checkstring(L, 1);
    bool vis = (lua_toboolean(L, 2) != 0);
    if (mgr && pid) {
        if (auto* p = mgr->find_panel(pid)) { p->visible = vis; lua_pushboolean(L, 1); return 1; }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_ui_is_visible(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    const char* pid = luaL_checkstring(L, 1);
    if (mgr && pid) {
        if (auto* p = mgr->find_panel(pid)) { lua_pushboolean(L, p->visible ? 1 : 0); return 1; }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_ui_toggle_panel(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    const char* pid = luaL_checkstring(L, 1);
    if (mgr && pid) {
        if (auto* p = mgr->find_panel(pid)) { p->visible = !p->visible; lua_pushboolean(L, p->visible ? 1 : 0); return 1; }
    }
    lua_pushboolean(L, 0);
    return 1;
}

int l_ui_clear_widgets(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    const char* pid = luaL_checkstring(L, 1);
    if (mgr && pid) {
        if (auto* p = mgr->find_panel(pid)) p->widgets.clear();
    }
    return 0;
}

int l_ui_add_label(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    auto* p = mgr ? mgr->find_panel(luaL_checkstring(L, 1)) : nullptr;
    if (!p || p->widgets.size() >= 32) return 0;
    ModUiWidget w;
    w.kind = ModWidgetKind::Label;
    w.id = luaL_checkstring(L, 2);
    w.text = std::string(luaL_checkstring(L, 3)).substr(0, 140);
    if (lua_isstring(L, 4)) parse_hex_color(lua_tostring(L, 4), w.color);
    p->widgets.push_back(std::move(w));
    return 0;
}

int l_ui_add_button(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    auto* p = mgr ? mgr->find_panel(luaL_checkstring(L, 1)) : nullptr;
    if (!p || p->widgets.size() >= 32) return 0;
    ModUiWidget w;
    w.kind = ModWidgetKind::Button;
    w.id = luaL_checkstring(L, 2);
    w.text = std::string(luaL_checkstring(L, 3)).substr(0, 64);
    w.callback = luaL_checkstring(L, 4);
    w.same_row = (lua_toboolean(L, 5) != 0);
    w.color = Color4::from_hex(0x2563EB);
    p->widgets.push_back(std::move(w));
    return 0;
}

int l_ui_add_input(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    auto* p = mgr ? mgr->find_panel(luaL_checkstring(L, 1)) : nullptr;
    if (!p || p->widgets.size() >= 32) return 0;
    ModUiWidget w;
    w.kind = ModWidgetKind::Input;
    w.id = luaL_checkstring(L, 2);
    w.placeholder = std::string(luaL_optstring(L, 3, "")).substr(0, 80);
    w.callback = luaL_checkstring(L, 4);
    p->widgets.push_back(std::move(w));
    return 0;
}

int l_ui_add_log(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    auto* p = mgr ? mgr->find_panel(luaL_checkstring(L, 1)) : nullptr;
    if (!p) return 0;
    Color4 col = Color4::from_hex(0x0F172A);
    if (lua_isstring(L, 3)) parse_hex_color(lua_tostring(L, 3), col);
    p->log_lines.emplace_back(std::string(luaL_checkstring(L, 2)).substr(0, 180), col);
    if (p->log_lines.size() > 160) p->log_lines.erase(p->log_lines.begin());
    return 0;
}

int l_ui_clear_log(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    auto* p = mgr ? mgr->find_panel(luaL_checkstring(L, 1)) : nullptr;
    if (p) p->log_lines.clear();
    return 0;
}

// ---------- ch.input / ch.console / ch.storage ----------

int l_input_bind_key(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    if (!mgr) return 0;
    std::string key = to_lower(luaL_checkstring(L, 1));
    std::string cb = luaL_checkstring(L, 2);
    std::string mod_id = get_mod_id_from_lua(L);
    for (auto& kb : mgr->key_bindings_mut()) {
        if (kb.mod_id == mod_id && kb.key_name == key) { kb.callback = cb; return 0; }
    }
    if (mgr->key_bindings_mut().size() < 64) {
        mgr->key_bindings_mut().push_back({mod_id, key, cb});
    }
    return 0;
}

int l_console_register(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    if (!mgr) return 0;
    std::string name = to_lower(luaL_checkstring(L, 1));
    std::string help = std::string(luaL_optstring(L, 2, "")).substr(0, 120);
    std::string cb;
    if (lua_isfunction(L, 3)) {
        // Store anonymous Lua function in registry keyed by mod_id + command name
        std::string reg_key = "_ch_cmd_" + get_mod_id_from_lua(L) + "_" + name;
        lua_pushvalue(L, 3);
        lua_setfield(L, LUA_REGISTRYINDEX, reg_key.c_str());
        cb = "__REG__:" + reg_key;
    } else if (lua_isstring(L, 3)) {
        cb = lua_tostring(L, 3);
    } else {
        return 0;
    }
    std::string mod_id = get_mod_id_from_lua(L);
    mgr->register_console_cap(mod_id);
    for (auto& c : mgr->console_cmds_mut()) {
        if (c.name == name) { c = {mod_id, name, help, cb}; return 0; }
    }
    if (mgr->console_cmds_mut().size() < 96) {
        mgr->console_cmds_mut().push_back({mod_id, name, help, cb});
    }
    return 0;
}

int l_console_exec(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    GameState* st = get_state_from_lua(L);
    const char* line = luaL_checkstring(L, 1);
    lua_pushboolean(L, (mgr && st && line && mgr->exec_console_line(*st, line)) ? 1 : 0);
    return 1;
}

int l_console_list(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    lua_newtable(L);
    if (!mgr) return 1;
    const auto& cmds = mgr->console_cmds_mut();
    for (size_t i = 0; i < cmds.size(); ++i) {
        lua_newtable(L);
        lua_pushstring(L, cmds[i].name.c_str()); lua_setfield(L, -2, "name");
        lua_pushstring(L, cmds[i].help.c_str()); lua_setfield(L, -2, "help");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_console_log(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    if (mgr) {
        mgr->console_history_mut().push_back(std::string(luaL_checkstring(L, 1)).substr(0, 180));
        if (mgr->console_history_mut().size() > 160) mgr->console_history_mut().erase(mgr->console_history_mut().begin());
    }
    return 0;
}

int l_console_history(lua_State* L) {
    ModManager* mgr = get_mgr_from_lua(L);
    lua_newtable(L);
    if (!mgr) return 1;
    const auto& h = mgr->console_history();
    for (size_t i = 0; i < h.size(); ++i) {
        lua_pushstring(L, h[i].c_str());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

int l_storage_set(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    if (!st || st->mod_storage.size() >= 512) return 0;
    std::string key = get_mod_id_from_lua(L) + ":" + std::string(luaL_checkstring(L, 1)).substr(0, 64);
    st->mod_storage[key] = std::string(luaL_checkstring(L, 2)).substr(0, 256);
    return 0;
}

int l_storage_get(lua_State* L) {
    GameState* st = get_state_from_lua(L);
    if (!st) { lua_pushnil(L); return 1; }
    std::string key = get_mod_id_from_lua(L) + ":" + std::string(luaL_checkstring(L, 1)).substr(0, 64);
    auto it = st->mod_storage.find(key);
    if (it == st->mod_storage.end()) lua_pushnil(L);
    else lua_pushstring(L, it->second.c_str());
    return 1;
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
        {"get_player_nation", l_get_player_nation},
        {"get_selected_tile", l_get_selected_tile},
        {"set_tile_owner", l_set_tile_owner},
        {"set_tile_biome", l_set_tile_biome},
        {"set_tile_deposit", l_set_tile_deposit},
        {"get_tile_neighbors", l_get_tile_neighbors},
        {"build_instant", l_build_instant},
        {"clear_slot", l_clear_slot},
        {"recompute_zones", l_recompute_zones},
        {"detonate_nuke", l_detonate_nuke},
        {"list_nations", l_list_nations},
        {"set_nation_name", l_set_nation_name},
        {"set_nation_color", l_set_nation_color},
        {"set_resources", l_set_resources},
        {"get_rules", l_get_rules},
        {"set_rule", l_set_rule},
        {"spawn_division", l_spawn_division},
        {"list_divisions", l_list_divisions},
        {"remove_division", l_remove_division},
        {"spawn_ship", l_spawn_ship},
        {"spawn_air", l_spawn_air},
        {"register_unit_type", l_register_unit_type},
        {"spawn_custom_unit", l_spawn_custom_unit},
        {"move_custom_unit", l_move_custom_unit},
        {"list_custom_units", l_list_custom_units},
        {"remove_custom_unit", l_remove_custom_unit},
        {"set_war", l_set_war},
        {"set_ally", l_set_ally},
        {"set_relation", l_set_relation},
        {nullptr, nullptr}
    };
    lua_newtable(L);
    luaL_setfuncs(L, kChFuncs, 0);

    static const luaL_Reg kPlanetFuncs[] = {
        {"create", l_planets_create},
        {"list", l_planets_list},
        {"active", l_planets_active},
        {"switch_to", l_planets_switch_to},
        {"launch_transit", l_planets_launch_transit},
        {"list_transits", l_planets_list_transits},
        {nullptr, nullptr}
    };
    lua_newtable(L);
    luaL_setfuncs(L, kPlanetFuncs, 0);
    lua_setfield(L, -2, "planets");

    static const luaL_Reg kUiFuncs[] = {
        {"create_panel", l_ui_create_panel},
        {"set_visible", l_ui_set_visible},
        {"is_visible", l_ui_is_visible},
        {"toggle_panel", l_ui_toggle_panel},
        {"clear_widgets", l_ui_clear_widgets},
        {"add_label", l_ui_add_label},
        {"add_button", l_ui_add_button},
        {"add_input", l_ui_add_input},
        {"add_log", l_ui_add_log},
        {"clear_log", l_ui_clear_log},
        {nullptr, nullptr}
    };
    lua_newtable(L);
    luaL_setfuncs(L, kUiFuncs, 0);
    lua_setfield(L, -2, "ui");

    static const luaL_Reg kInputFuncs[] = {
        {"bind_key", l_input_bind_key},
        {nullptr, nullptr}
    };
    lua_newtable(L);
    luaL_setfuncs(L, kInputFuncs, 0);
    lua_setfield(L, -2, "input");

    static const luaL_Reg kConsoleFuncs[] = {
        {"register", l_console_register},
        {"exec", l_console_exec},
        {"list", l_console_list},
        {"log", l_console_log},
        {"history", l_console_history},
        {nullptr, nullptr}
    };
    lua_newtable(L);
    luaL_setfuncs(L, kConsoleFuncs, 0);
    lua_setfield(L, -2, "console");

    static const luaL_Reg kStorageFuncs[] = {
        {"set", l_storage_set},
        {"get", l_storage_get},
        {nullptr, nullptr}
    };
    lua_newtable(L);
    luaL_setfuncs(L, kStorageFuncs, 0);
    lua_setfield(L, -2, "storage");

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
            if (out_err) *out_err = "Mod exceeds total size limit (32 MB)";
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
            if (out_err) *out_err = "Mod bundle exceeds 32 MB total size limit";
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
    all_unit_types_.clear();
    all_effects_.clear();
    all_sounds_.clear();
    all_planets_.clear();
    panels_.clear();
    key_bindings_.clear();
    console_cmds_.clear();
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
        // Merge custom unit types
        for (const auto& u : mod.unit_types) all_unit_types_.push_back(u);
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
            dst.water_only = src.water_only;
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
        dst.water_only = ov.water_only;
    }

    st.mod_unit_types.clear();
    for (const auto& u : all_unit_types_) {
        ModUnitTypeDef rt;
        rt.id = u.id;
        rt.name = u.name;
        rt.short_code = u.short_code;
        rt.domain = u.domain;
        rt.metal_cost = u.metal_cost;
        rt.energy_cost = u.energy_cost;
        rt.max_hp = u.max_hp;
        rt.speed = u.speed;
        rt.attack = u.attack;
        rt.attack_range = u.attack_range;
        rt.altitude = u.altitude;
        rt.can_travel_planets = u.can_travel_planets;
        rt.color = u.color;
        rt.shape = u.shape;
        rt.mod_id = u.mod_id;
        st.mod_unit_types.push_back(std::move(rt));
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

ModUiPanel* ModManager::find_panel(const std::string& id) {
    for (auto& p : panels_) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

void ModManager::register_console_cap(const std::string& mod_id) {
    for (auto& d : available_) if (d.id == mod_id) d.caps |= ModCap_Console;
    for (auto& m : loaded_) if (m.desc.id == mod_id) m.desc.caps |= ModCap_Console;
}

bool ModManager::call_mod_func(const std::string& mod_id, const std::string& func_name, GameState& st,
                               int nargs, const std::function<void(lua_State*)>& push_args) {
    for (LuaVm* vm : vms_) {
        if (!vm || !vm->L || vm->mod_id != mod_id) continue;
        lua_State* L = vm->L;
        lua_pushlightuserdata(L, &st);
        lua_setfield(L, LUA_REGISTRYINDEX, "_ch_state");
        if (func_name.rfind("__REG__:", 0) == 0) {
            lua_getfield(L, LUA_REGISTRYINDEX, func_name.c_str() + 8);
        } else {
            lua_getglobal(L, func_name.c_str());
        }
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 1);
            return false;
        }
        if (push_args) push_args(L);
        lua_sethook(L, &lua_instruction_limit_hook, LUA_MASKCOUNT, kLuaMaxInstructionsPerHook);
        if (lua_pcall(L, nargs, 0, 0) != LUA_OK) {
            const char* msg = lua_tostring(L, -1);
            errors_.push_back(vm->mod_id + " " + func_name + ": " + (msg ? msg : "error"));
            lua_pop(L, 1);
            return false;
        }
        return true;
    }
    return false;
}

bool ModManager::dispatch_key(GameState& st, const std::string& key_name) {
    std::string low = to_lower(key_name);
    bool handled = false;
    for (auto& p : panels_) {
        if (!p.hotkey.empty() && to_lower(p.hotkey) == low) {
            p.visible = !p.visible;
            handled = true;
        }
    }
    for (const auto& kb : key_bindings_) {
        if (kb.key_name == low) {
            call_mod_func(kb.mod_id, kb.callback, st, 0);
            handled = true;
        }
    }
    return handled;
}

bool ModManager::dispatch_ui_button(GameState& st, const std::string& panel_id, const std::string& widget_id) {
    auto* p = find_panel(panel_id);
    if (!p) return false;
    for (const auto& w : p->widgets) {
        if (w.id == widget_id && w.kind == ModWidgetKind::Button) {
            return call_mod_func(p->mod_id, w.callback, st, 0);
        }
    }
    return false;
}

bool ModManager::dispatch_ui_submit(GameState& st, const std::string& panel_id,
                                    const std::string& widget_id, const std::string& value) {
    auto* p = find_panel(panel_id);
    if (!p) return false;
    for (const auto& w : p->widgets) {
        if (w.id == widget_id && w.kind == ModWidgetKind::Input) {
            return call_mod_func(p->mod_id, w.callback, st, 1, [&value](lua_State* L) {
                lua_pushstring(L, value.c_str());
            });
        }
    }
    return false;
}

bool ModManager::exec_console_line(GameState& st, const std::string& line) {
    size_t start = line.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return false;
    std::string trimmed = line.substr(start);
    size_t sp = trimmed.find_first_of(" \t");
    std::string cmd = to_lower(sp == std::string::npos ? trimmed : trimmed.substr(0, sp));
    std::string args = (sp == std::string::npos) ? "" : trimmed.substr(sp + 1);
    size_t astart = args.find_first_not_of(" \t");
    if (astart != std::string::npos) args = args.substr(astart);
    else args.clear();

    for (const auto& c : console_cmds_) {
        if (c.name == cmd) {
            return call_mod_func(c.mod_id, c.callback, st, 1, [&args](lua_State* L) {
                lua_pushstring(L, args.c_str());
            });
        }
    }
    return false;
}

void ModManager::hook_on_planet_arrival(GameState& st, const InterplanetaryTransit& tr) {
    if (vms_.empty()) return;
    call_hook("on_planet_arrival", st, 1, [&tr](lua_State* L) {
        lua_newtable(L);
        lua_pushinteger(L, tr.id); lua_setfield(L, -2, "id");
        lua_pushstring(L, tr.from_planet.c_str()); lua_setfield(L, -2, "from");
        lua_pushstring(L, tr.to_planet.c_str()); lua_setfield(L, -2, "to");
        lua_pushinteger(L, tr.owner); lua_setfield(L, -2, "owner");
        lua_pushstring(L, tr.label.c_str()); lua_setfield(L, -2, "label");
        lua_pushnumber(L, tr.light_count); lua_setfield(L, -2, "light");
        lua_pushnumber(L, tr.heavy_count); lua_setfield(L, -2, "heavy");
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
