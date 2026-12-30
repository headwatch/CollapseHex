#pragma once

#include "core/serialize.hpp"
#include "simulation/game_state.hpp"
#include <string>
#include <vector>

namespace ch {

constexpr uint32_t kCollexSchemaVersion = 16;

struct SaveFileMeta {
    std::string path;
    std::string filename;
    std::string save_name;
    std::string timestamp;
    std::string nation_name;
    Color4 nation_color;
    NationId player_nation = 1;
    AiDifficulty difficulty = AiDifficulty::Medium;
    int freq_n = 8;
    float sim_time = 0.0f;
    bool valid = false;
};

struct ScenarioFileMeta {
    std::string path;
    std::string filename;
    std::string name;
    std::string author;
    std::string description;
    std::string timestamp;
    int freq_n = 8;
    int tile_count = 0;
    int nation_count = 0;
    bool valid = false;
};

// Full lossless state serialization shared by .collex saves, .collexmap scenarios, and LAN reloads.
void write_full_state(ByteWriter& w, const GameState& st);
bool read_full_state(ByteReader& r, GameState& st, uint32_t schema_version = kCollexSchemaVersion);
uint64_t compute_world_sync_hash(const GameState& st);

bool save_collex_file(const std::string& path, const GameState& state,
                      NationId player_nation, const std::string& save_name,
                      std::string* out_err = nullptr);

bool load_collex_file(const std::string& path, GameState& out_state,
                      NationId& out_player_nation, std::string* out_err = nullptr);

std::vector<SaveFileMeta> list_collex_saves(const std::string& dir = "saves");

bool save_scenario_file(const std::string& path, const GameState& state,
                        std::string* out_err = nullptr);

bool load_scenario_file(const std::string& path, GameState& out_state,
                        std::string* out_err = nullptr);

std::vector<ScenarioFileMeta> list_scenarios(const std::string& dir = "scenarios");

} // namespace ch
