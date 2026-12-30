#pragma once

#include "core/types.hpp"
#include "render/ui_glass.hpp"

namespace ch {

// Unified strictly monochrome icon palette
inline constexpr Color4 kIconMonoDark  = {0.118f, 0.141f, 0.169f, 1.0f}; // #1E242B graphite on light glass HUD
inline constexpr Color4 kIconMonoLight = {1.0f, 1.0f, 1.0f, 0.96f};      // pure white on dark/faction badges

// Strictly monochrome antialiased vector icons for all 12 building types.
void draw_building_icon(UiGlassRenderer& ui, BuildingType type, const Rect& box,
                        const Color4& mono_color, float alpha = 1.0f);

// Strictly monochrome antialiased vector icon for mod-defined custom/space units.
void draw_custom_unit_icon(UiGlassRenderer& ui, const std::string& shape, const Rect& box,
                           const Color4& mono_color, float alpha = 1.0f);

// Strictly monochrome antialiased vector icons for aircraft & naval units.
void draw_air_unit_icon(UiGlassRenderer& ui, AirUnitType type, const Rect& box,
                        const Color4& mono_color, float alpha = 1.0f);

void draw_naval_unit_icon(UiGlassRenderer& ui, NavalUnitType type, const Rect& box,
                          const Color4& mono_color, float alpha = 1.0f);

// Strictly monochrome antialiased vector icons for editor tools.
enum class EditorIcon : uint8_t {
    Brush = 0,
    Bucket = 1,
    Eyedropper = 2,
    Undo = 3,
    Redo = 4,
    Eraser = 5,
    Deposit = 6,
    Save = 7,
    Play = 8,
    Globe = 9
};

void draw_editor_icon(UiGlassRenderer& ui, EditorIcon icon, const Rect& box,
                      const Color4& mono_color, float alpha = 1.0f);

// Minimal antialiased monochrome trash-can icon for building demolish buttons.
void draw_trash_icon(UiGlassRenderer& ui, const Rect& box, const Color4& color, float alpha = 1.0f);

// Antialiased crossed-swords war declaration alert icon.
void draw_war_alert_icon(UiGlassRenderer& ui, const Rect& box, const Color4& color, float alpha = 1.0f);

} // namespace ch
