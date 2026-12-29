#pragma once

#include "core/math.hpp"
#include "core/types.hpp"
#include "map_gen/world_gen.hpp"
#include "simulation/game_state.hpp"
#include <string>
#include <vector>

namespace ch {

enum class EditorTab : uint8_t {
    Generator = 0,
    Terrain = 1,
    Nations = 2,
    Buildings = 3,
    Units = 4,
    Diplomacy = 5
};

enum class EditorBrushMode : uint8_t {
    Paint = 0,
    Fill = 1,
    Eyedropper = 2
};

enum class TerrainTool : uint8_t {
    Water = 0,
    Plains = 1,
    Highlands = 2,
    Deposit = 3
};

enum class BorderTool : uint8_t {
    PaintNation = 0,
    EraseNeutral = 1
};

enum class UnitTool : uint8_t {
    Division = 0,
    Ship = 1,
    Aircraft = 2,
    Erase = 3
};

struct ScenarioValidation {
    bool has_warnings = false;
    std::vector<std::string> warnings;
};

class WorldEditor {
public:
    static constexpr size_t kMaxHistory = 50;

    // Active tool state
    EditorTab tab = EditorTab::Generator;
    EditorBrushMode brush_mode = EditorBrushMode::Paint;
    int brush_radius = 0; // 0 = 1 hex, 1..3 = BFS radius

    TerrainTool terrain_tool = TerrainTool::Plains;
    DepositRichness deposit_brush = DepositRichness::Rich;

    BorderTool border_tool = BorderTool::PaintNation;
    NationId selected_nation = 1;

    BuildingType selected_building = BuildingType::Mine;
    int selected_slot = 0;
    TileId selected_tile = kInvalidTile;

    UnitTool unit_tool = UnitTool::Division;
    float div_light = 18.0f;
    float div_heavy = 0.0f;
    NavalUnitType ship_type = NavalUnitType::Warship;
    AirUnitType air_type = AirUnitType::FighterBomber;

    NationId diplo_a = 1;
    NationId diplo_b = 2;

    int template_freq_n = 8;

    // History (Undo / Redo up to 50 steps)
    void clear_history();
    void begin_stroke(const GameState& st);
    bool undo(GameState& st);
    bool redo(GameState& st);
    bool can_undo() const { return !undo_stack_.empty(); }
    bool can_redo() const { return !redo_stack_.empty(); }
    size_t undo_count() const { return undo_stack_.size(); }
    size_t redo_count() const { return redo_stack_.size(); }

    // Base planet generators
    void init_blank_ocean(GameState& st, int freq_n);
    void init_blank_plains(GameState& st, int freq_n);
    void init_from_random(GameState& st, const WorldGenConfig& cfg);
    void convert_save_to_scenario(GameState& st, const std::string& scenario_name);
    bool apply_default_starter_kit(GameState& st, NationId only_nation = 0);

    // Brush helpers
    std::vector<TileId> collect_brush_tiles(const GameState& st, TileId center) const;
    bool apply_eyedropper(const GameState& st, TileId tile);

    // Tab 1: Terrain & Deposits
    bool apply_terrain_paint(GameState& st, TileId center, const Vec3& hit_sphere_pt);

    // Tab 2: Nations & Borders
    NationId add_nation(GameState& st, const std::string& name, const Color4& color);
    bool remove_nation(GameState& st, NationId nid);
    bool apply_border_paint(GameState& st, TileId center);
    void clear_nation_territory(GameState& st, NationId nid);
    void clear_all_borders(GameState& st);

    // Tab 3: Buildings & Warheads (free instant placement)
    bool place_building(GameState& st, TileId tile, int slot_pref, BuildingType bt);
    bool remove_building(GameState& st, TileId tile, int slot);
    bool adjust_silo_warheads(GameState& st, TileId tile, int slot, int delta);

    // Tab 4: Divisions, Ships (water-only), Aircraft (airport slots)
    bool place_division(GameState& st, TileId tile, NationId owner, float light, float heavy);
    bool place_ship(GameState& st, TileId tile, NationId owner, NavalUnitType type);
    bool place_aircraft(GameState& st, TileId tile, NationId owner, AirUnitType type);
    bool erase_units_on_tile(GameState& st, TileId tile);

    // Tab 5: Diplomacy Matrix
    void set_diplomacy_status(GameState& st, NationId a, NationId b, DiploStatus status);
    void set_diplomacy_access(GameState& st, NationId a, NationId b, bool a_to_b, bool b_to_a);
    void set_diplomacy_nap(GameState& st, NationId a, NationId b, float duration_sec);
    void set_diplomacy_relation(GameState& st, NationId a, NationId b, float relation);

    // Validation & Launch prep
    void refresh_topology(GameState& st);
    ScenarioValidation validate_scenario(const GameState& st) const;
    void prepare_for_play(GameState& st, NationId human_nation) const;

    bool consume_mesh_dirty() {
        bool d = mesh_dirty_;
        mesh_dirty_ = false;
        return d;
    }

private:
    std::vector<GameState> undo_stack_;
    std::vector<GameState> redo_stack_;
    bool mesh_dirty_ = false;

    void push_snapshot(std::vector<GameState>& stack, const GameState& st);
    void clear_tile_to_water(GameState& st, TileId tid);
    void ensure_valid_selection(const GameState& st);
    void refresh_nation_counts(GameState& st) const;
};

} // namespace ch
