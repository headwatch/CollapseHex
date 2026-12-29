#pragma once

#include "editor/world_editor.hpp"
#include "render/font.hpp"
#include "render/ui_glass.hpp"
#include "simulation/save_load.hpp"
#include <string>
#include <vector>

namespace ch {

struct EditorUiState {
    bool show_save_load = false;
    bool load_import_saves_tab = false;

    bool editing_scen_name = false;
    bool editing_scen_author = false;
    bool editing_scen_desc = false;
    bool editing_scen_file = false;
    bool editing_scen_dir = false;
    bool editing_nat_name = false;
    bool editing_nat_hex = false;

    std::string scen_file_text = "custom_world";
    std::string scen_dir_buf = "scenarios";
    std::string nat_hex_text = "#3B82F6";

    int nation_scroll = 0;
    int diplo_scroll = 0;
    int file_scroll = 0;
    int diplo_subtab = 0; // 0 = Matrix, 1 = Scenario Rules
    bool editing_gen_seed = false;
    std::string gen_seed_text = "20261225";

    std::vector<ScenarioFileMeta> scenario_files;
    std::vector<SaveFileMeta> save_files;

    WorldGenConfig rand_cfg;

    bool any_text_editing() const {
        return editing_scen_name || editing_scen_author || editing_scen_desc ||
               editing_scen_file || editing_scen_dir || editing_nat_name || editing_nat_hex || editing_gen_seed;
    }

    void clear_text_focus() {
        editing_scen_name = false;
        editing_scen_author = false;
        editing_scen_desc = false;
        editing_scen_file = false;
        editing_scen_dir = false;
        editing_nat_name = false;
        editing_nat_hex = false;
        editing_gen_seed = false;
    }
};

struct EditorUiAction {
    bool return_to_lobby = false;
    bool test_play = false;
    bool undo = false;
    bool redo = false;
    bool toggle_3d2d = false;
    bool refresh_files = false;

    bool save_scenario = false;
    std::string save_filename;
    bool apply_scenarios_dir = false;
    std::string new_scenarios_dir;
    bool load_scenario = false;
    std::string load_path;
    bool import_save = false;
    std::string import_path;

    bool init_blank_ocean = false;
    bool init_blank_plains = false;
    bool init_random = false;
    int template_freq_n = 8;

    bool add_nation = false;
    bool remove_nation = false;
    NationId target_nation = 0;
    bool clear_nation_territory = false;
    bool clear_all_borders = false;
    bool grant_default_kit_nation = false;
    bool grant_default_kit_all = false;

    bool place_building = false;
    BuildingType building_type = BuildingType::None;
    bool remove_building = false;
    int target_slot = 0;
    int warhead_delta = 0;

    bool toast = false;
    std::string toast_msg;
};

class EditorUiRenderer {
public:
    bool render(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                UiGlassRenderer& ui, FontRenderer& font,
                float view_w, float view_h, Vec2 mouse, bool clicked, bool lmb_held,
                TileId hovered_tile, float zoom_val, EditorUiAction& out_act);

    bool hits_ui(Vec2 mouse) const {
        for (const auto& r : blocked_rects_) {
            if (r.contains(mouse)) return true;
        }
        return false;
    }

private:
    std::vector<Rect> blocked_rects_;
    bool has_tooltip_ = false;
    Rect tooltip_anchor_;
    std::string tooltip_title_;
    std::string tooltip_desc_;

    void draw_top_bar(const GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                      UiGlassRenderer& ui, FontRenderer& font,
                      float view_w, Vec2 mouse, bool clicked, float zoom_val, EditorUiAction& act);

    void draw_left_panel(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                         UiGlassRenderer& ui, FontRenderer& font,
                         float view_h, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act);

    void draw_tab_generator(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                            UiGlassRenderer& ui, FontRenderer& font,
                            float x, float y, float w, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act);

    void draw_tab_terrain(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                          UiGlassRenderer& ui, FontRenderer& font,
                          float x, float y, float w, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act);

    void draw_tab_nations(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                          UiGlassRenderer& ui, FontRenderer& font,
                          float x, float y, float w, float bottom_y, Vec2 mouse, bool clicked, EditorUiAction& act);

    void draw_tab_buildings(GameState& state, WorldEditor& editor,
                            UiGlassRenderer& ui, FontRenderer& font,
                            float x, float y, float w, Vec2 mouse, bool clicked, EditorUiAction& act);

    void draw_tab_units(GameState& state, WorldEditor& editor,
                        UiGlassRenderer& ui, FontRenderer& font,
                        float x, float y, float w, Vec2 mouse, bool clicked, EditorUiAction& act);

    void draw_tab_diplomacy(GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                            UiGlassRenderer& ui, FontRenderer& font,
                            float x, float y, float w, float bottom_y, Vec2 mouse, bool clicked, bool lmb_held, EditorUiAction& act);

    void draw_bottom_bar(const GameState& state, WorldEditor& editor,
                         UiGlassRenderer& ui, FontRenderer& font,
                         float view_w, float view_h, Vec2 mouse, bool clicked,
                         TileId hovered_tile, const ScenarioValidation& val);

    void draw_save_load_modal(const GameState& state, WorldEditor& editor, EditorUiState& ui_state,
                              UiGlassRenderer& ui, FontRenderer& font,
                              float view_w, float view_h, Vec2 mouse, bool clicked,
                              const ScenarioValidation& val, EditorUiAction& act);
};

} // namespace ch
