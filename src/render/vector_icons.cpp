#include "render/vector_icons.hpp"

#include <algorithm>

namespace ch {

void draw_building_icon(UiGlassRenderer& ui, BuildingType type, const Rect& box,
                        const Color4& mono_color, float alpha) {
    Color4 c = mono_color.with_alpha(mono_color.a * alpha);
    Color4 c_soft = mono_color.with_alpha(mono_color.a * alpha * 0.42f);

    float s = std::min(box.w, box.h);
    float ox = box.x + (box.w - s) * 0.5f;
    float oy = box.y + (box.h - s) * 0.5f;
    auto pt = [&](float u, float v) -> Vec2 { return {ox + u * s, oy + v * s}; };
    float sw = std::max(1.3f, s * 0.085f);

    switch (type) {
        case BuildingType::None:
            ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.24f, sw * 0.7f, 0.0f, kTwoPi, c_soft);
            break;

        case BuildingType::Mine:
            // Outlined mountain ridge + crossing pickaxe (strictly monochrome)
            ui.draw_capsule_aa(pt(0.12f, 0.80f), pt(0.42f, 0.34f), sw * 0.78f, c_soft);
            ui.draw_capsule_aa(pt(0.42f, 0.34f), pt(0.72f, 0.80f), sw * 0.78f, c_soft);
            ui.draw_capsule_aa(pt(0.12f, 0.80f), pt(0.72f, 0.80f), sw * 0.78f, c_soft);
            ui.draw_capsule_aa(pt(0.28f, 0.78f), pt(0.74f, 0.26f), sw * 1.05f, c);
            ui.draw_arc_aa(pt(0.56f, 0.44f), s * 0.27f, sw * 1.1f, -kPi * 0.74f, -kPi * 0.06f, c);
            break;

        case BuildingType::Factory:
            // Sawtooth industrial hall + tall smokestack + smoke wisp
            ui.draw_solid_rect({ox + 0.12f * s, oy + 0.52f * s, 0.54f * s, 0.30f * s}, s * 0.03f, c);
            ui.draw_triangle_aa(pt(0.12f, 0.52f), pt(0.12f, 0.34f), pt(0.36f, 0.52f), c);
            ui.draw_triangle_aa(pt(0.36f, 0.52f), pt(0.36f, 0.34f), pt(0.60f, 0.52f), c);
            ui.draw_solid_rect({ox + 0.72f * s, oy + 0.24f * s, 0.14f * s, 0.58f * s}, s * 0.025f, c);
            ui.draw_arc_aa(pt(0.78f, 0.14f), s * 0.065f, sw * 0.65f, 0.0f, kTwoPi, c_soft);
            break;

        case BuildingType::Reactor:
            // Atomic core + orbital rings + axis ticks
            ui.draw_circle(pt(0.50f, 0.50f), s * 0.11f, c);
            ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.26f, sw * 0.80f, 0.0f, kTwoPi, c);
            ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.39f, sw * 0.68f, -kPi * 0.24f, kPi * 0.34f, c);
            ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.39f, sw * 0.68f, kPi * 0.76f, kPi * 1.34f, c);
            ui.draw_capsule_aa(pt(0.50f, 0.10f), pt(0.50f, 0.23f), sw * 0.82f, c);
            ui.draw_capsule_aa(pt(0.50f, 0.77f), pt(0.50f, 0.90f), sw * 0.82f, c);
            break;

        case BuildingType::MilitaryFactory:
            // Heavy armored tank silhouette
            ui.draw_solid_rect({ox + 0.10f * s, oy + 0.61f * s, 0.78f * s, 0.20f * s}, s * 0.10f, c);
            ui.draw_solid_rect({ox + 0.24f * s, oy + 0.41f * s, 0.38f * s, 0.22f * s}, s * 0.06f, c);
            ui.draw_solid_rect({ox + 0.32f * s, oy + 0.34f * s, 0.16f * s, 0.08f * s}, s * 0.03f, c);
            ui.draw_capsule_aa(pt(0.58f, 0.48f), pt(0.90f, 0.43f), sw * 1.05f, c);
            ui.draw_capsule_aa(pt(0.16f, 0.87f), pt(0.82f, 0.87f), sw * 0.55f, c_soft);
            break;

        case BuildingType::Barracks:
            // Clean outlined shield + twin rank chevrons (visible on any bg)
            ui.draw_capsule_aa(pt(0.22f, 0.20f), pt(0.78f, 0.20f), sw * 0.92f, c);
            ui.draw_capsule_aa(pt(0.22f, 0.20f), pt(0.22f, 0.55f), sw * 0.92f, c);
            ui.draw_capsule_aa(pt(0.78f, 0.20f), pt(0.78f, 0.55f), sw * 0.92f, c);
            ui.draw_capsule_aa(pt(0.22f, 0.55f), pt(0.50f, 0.86f), sw * 0.92f, c);
            ui.draw_capsule_aa(pt(0.78f, 0.55f), pt(0.50f, 0.86f), sw * 0.92f, c);
            ui.draw_capsule_aa(pt(0.35f, 0.45f), pt(0.50f, 0.33f), sw * 0.85f, c);
            ui.draw_capsule_aa(pt(0.50f, 0.33f), pt(0.65f, 0.45f), sw * 0.85f, c);
            ui.draw_capsule_aa(pt(0.35f, 0.61f), pt(0.50f, 0.49f), sw * 0.85f, c);
            ui.draw_capsule_aa(pt(0.50f, 0.49f), pt(0.65f, 0.61f), sw * 0.85f, c);
            break;

        case BuildingType::Wall:
            // Fortress crenellations + separated masonry course
            ui.draw_solid_rect({ox + 0.12f * s, oy + 0.22f * s, 0.19f * s, 0.21f * s}, s * 0.025f, c);
            ui.draw_solid_rect({ox + 0.405f * s, oy + 0.22f * s, 0.19f * s, 0.21f * s}, s * 0.025f, c);
            ui.draw_solid_rect({ox + 0.69f * s, oy + 0.22f * s, 0.19f * s, 0.21f * s}, s * 0.025f, c);
            ui.draw_solid_rect({ox + 0.12f * s, oy + 0.42f * s, 0.76f * s, 0.16f * s}, s * 0.025f, c);
            ui.draw_solid_rect({ox + 0.12f * s, oy + 0.64f * s, 0.35f * s, 0.18f * s}, s * 0.025f, c);
            ui.draw_solid_rect({ox + 0.53f * s, oy + 0.64f * s, 0.35f * s, 0.18f * s}, s * 0.025f, c);
            break;

        case BuildingType::Airport:
            // Swept-wing jet aircraft climbing diagonally
            ui.draw_capsule_aa(pt(0.18f, 0.80f), pt(0.80f, 0.18f), sw * 1.15f, c);
            ui.draw_triangle_aa(pt(0.42f, 0.52f), pt(0.12f, 0.35f), pt(0.58f, 0.35f), c);
            ui.draw_triangle_aa(pt(0.48f, 0.58f), pt(0.65f, 0.88f), pt(0.65f, 0.42f), c);
            ui.draw_capsule_aa(pt(0.16f, 0.68f), pt(0.32f, 0.84f), sw * 0.80f, c);
            break;

        case BuildingType::Seaport:
            // Maritime anchor emblem
            ui.draw_arc_aa(pt(0.50f, 0.23f), s * 0.095f, sw * 0.82f, 0.0f, kTwoPi, c);
            ui.draw_capsule_aa(pt(0.50f, 0.32f), pt(0.50f, 0.81f), sw, c);
            ui.draw_capsule_aa(pt(0.29f, 0.44f), pt(0.71f, 0.44f), sw * 0.92f, c);
            ui.draw_arc_aa(pt(0.50f, 0.52f), s * 0.31f, sw, kPi * 0.13f, kPi * 0.87f, c);
            break;

        case BuildingType::MissileSilo:
            // Strategic rocket silhouette + launch pad bar
            ui.draw_triangle_aa(pt(0.50f, 0.10f), pt(0.36f, 0.34f), pt(0.64f, 0.34f), c);
            ui.draw_solid_rect({ox + 0.37f * s, oy + 0.35f * s, 0.26f * s, 0.36f * s}, s * 0.03f, c);
            ui.draw_triangle_aa(pt(0.36f, 0.54f), pt(0.18f, 0.78f), pt(0.36f, 0.70f), c);
            ui.draw_triangle_aa(pt(0.64f, 0.54f), pt(0.82f, 0.78f), pt(0.64f, 0.70f), c);
            ui.draw_capsule_aa(pt(0.24f, 0.86f), pt(0.76f, 0.86f), sw * 0.95f, c);
            break;

        case BuildingType::AntiAir:
            // Radar dish + feed horn + outward arcs + pedestal
            ui.draw_capsule_aa(pt(0.28f, 0.84f), pt(0.66f, 0.84f), sw * 0.95f, c);
            ui.draw_capsule_aa(pt(0.45f, 0.82f), pt(0.39f, 0.58f), sw * 0.95f, c);
            ui.draw_arc_aa(pt(0.35f, 0.46f), s * 0.24f, sw * 1.1f, kPi * 0.55f, kPi * 1.25f, c);
            ui.draw_capsule_aa(pt(0.36f, 0.48f), pt(0.56f, 0.33f), sw * 0.75f, c);
            ui.draw_arc_aa(pt(0.48f, 0.39f), s * 0.22f, sw * 0.72f, -kPi * 0.56f, -kPi * 0.02f, c);
            ui.draw_arc_aa(pt(0.48f, 0.39f), s * 0.36f, sw * 0.62f, -kPi * 0.56f, -kPi * 0.02f, c_soft);
            break;

        case BuildingType::StorageDepot:
            // Reinforced warehouse roof + three horizontal storage bands / silos
            ui.draw_triangle_aa(pt(0.50f, 0.14f), pt(0.14f, 0.36f), pt(0.86f, 0.36f), c);
            ui.draw_solid_rect({ox + 0.18f * s, oy + 0.39f * s, 0.64f * s, 0.12f * s}, s * 0.02f, c);
            ui.draw_solid_rect({ox + 0.18f * s, oy + 0.56f * s, 0.64f * s, 0.12f * s}, s * 0.02f, c_soft);
            ui.draw_solid_rect({ox + 0.18f * s, oy + 0.73f * s, 0.64f * s, 0.13f * s}, s * 0.02f, c);
            break;

        case BuildingType::SeaMine:
            // Naval contact mine: solid core + 8 radiating contact horns
            ui.draw_circle(pt(0.50f, 0.50f), s * 0.24f, c);
            for (int hi = 0; hi < 8; ++hi) {
                float ang = static_cast<float>(hi) * (kTwoPi / 8.0f);
                Vec2 p0 = pt(0.50f + std::cos(ang) * 0.20f, 0.50f + std::sin(ang) * 0.20f);
                Vec2 p1 = pt(0.50f + std::cos(ang) * 0.42f, 0.50f + std::sin(ang) * 0.42f);
                ui.draw_capsule_aa(p0, p1, sw * 0.85f, c);
            }
            break;

        default:
            // Clean hexagonal emblem for custom mod buildings
            ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.34f, sw * 0.95f, 0.0f, kTwoPi, c);
            ui.draw_solid_rect({ox + 0.34f * s, oy + 0.34f * s, 0.32f * s, 0.32f * s}, s * 0.05f, c);
            break;
    }
}

void draw_custom_unit_icon(UiGlassRenderer& ui, const std::string& shape, const Rect& box,
                           const Color4& mono_color, float alpha) {
    Color4 c = mono_color.with_alpha(mono_color.a * alpha);
    float s = std::min(box.w, box.h);
    float ox = box.x + (box.w - s) * 0.5f;
    float oy = box.y + (box.h - s) * 0.5f;
    auto pt = [&](float u, float v) -> Vec2 { return {ox + u * s, oy + v * s}; };
    float sw = std::max(1.2f, s * 0.095f);

    if (shape == "diamond") {
        ui.draw_triangle_aa(pt(0.50f, 0.12f), pt(0.18f, 0.50f), pt(0.82f, 0.50f), c);
        ui.draw_triangle_aa(pt(0.50f, 0.88f), pt(0.18f, 0.50f), pt(0.82f, 0.50f), c);
    } else if (shape == "ring") {
        ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.33f, sw * 1.15f, 0.0f, kTwoPi, c);
        ui.draw_circle(pt(0.50f, 0.50f), s * 0.13f, c);
    } else if (shape == "hex") {
        ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.34f, sw, 0.0f, kTwoPi, c);
        ui.draw_solid_rect({ox + 0.34f * s, oy + 0.34f * s, 0.32f * s, 0.32f * s}, s * 0.04f, c);
    } else {
        // Sleek spacecraft chevron silhouette
        ui.draw_triangle_aa(pt(0.50f, 0.10f), pt(0.14f, 0.82f), pt(0.50f, 0.62f), c);
        ui.draw_triangle_aa(pt(0.50f, 0.10f), pt(0.86f, 0.82f), pt(0.50f, 0.62f), c);
        ui.draw_capsule_aa(pt(0.36f, 0.82f), pt(0.64f, 0.82f), sw * 0.85f, c);
    }
}

void draw_air_unit_icon(UiGlassRenderer& ui, AirUnitType type, const Rect& box,
                        const Color4& mono_color, float alpha) {
    Color4 c = mono_color.with_alpha(mono_color.a * alpha);
    float s = std::min(box.w, box.h);
    float ox = box.x + (box.w - s) * 0.5f;
    float oy = box.y + (box.h - s) * 0.5f;
    auto pt = [&](float u, float v) -> Vec2 { return {ox + u * s, oy + v * s}; };
    float sw = std::max(1.2f, s * 0.095f);

    switch (type) {
        case AirUnitType::FighterBomber:
            // Sleek delta-wing fighter pointing upward
            ui.draw_capsule_aa(pt(0.50f, 0.12f), pt(0.50f, 0.86f), sw * 1.1f, c);
            ui.draw_triangle_aa(pt(0.50f, 0.28f), pt(0.14f, 0.68f), pt(0.50f, 0.60f), c);
            ui.draw_triangle_aa(pt(0.50f, 0.28f), pt(0.86f, 0.68f), pt(0.50f, 0.60f), c);
            ui.draw_capsule_aa(pt(0.32f, 0.82f), pt(0.68f, 0.82f), sw * 0.85f, c);
            break;

        case AirUnitType::CargoPlane:
            // Wide straight-wing heavy freighter
            ui.draw_capsule_aa(pt(0.50f, 0.16f), pt(0.50f, 0.84f), sw * 1.35f, c);
            ui.draw_capsule_aa(pt(0.10f, 0.44f), pt(0.90f, 0.44f), sw * 1.3f, c);
            ui.draw_capsule_aa(pt(0.32f, 0.34f), pt(0.32f, 0.50f), sw * 0.8f, c);
            ui.draw_capsule_aa(pt(0.68f, 0.34f), pt(0.68f, 0.50f), sw * 0.8f, c);
            ui.draw_capsule_aa(pt(0.30f, 0.80f), pt(0.70f, 0.80f), sw * 0.95f, c);
            break;

        case AirUnitType::TransportPlane:
            // Parachute canopy + shroud lines + drop pod (instantly readable airborne transport)
            ui.draw_arc_aa(pt(0.50f, 0.44f), s * 0.32f, sw * 1.15f, -kPi * 0.96f, -kPi * 0.04f, c);
            ui.draw_capsule_aa(pt(0.20f, 0.44f), pt(0.46f, 0.72f), sw * 0.68f, c);
            ui.draw_capsule_aa(pt(0.80f, 0.44f), pt(0.54f, 0.72f), sw * 0.68f, c);
            ui.draw_capsule_aa(pt(0.50f, 0.14f), pt(0.50f, 0.72f), sw * 0.65f, c);
            ui.draw_solid_rect({ox + 0.36f * s, oy + 0.70f * s, 0.28f * s, 0.18f * s}, s * 0.04f, c);
            break;
    }
}

void draw_naval_unit_icon(UiGlassRenderer& ui, NavalUnitType type, const Rect& box,
                          const Color4& mono_color, float alpha) {
    Color4 c = mono_color.with_alpha(mono_color.a * alpha);
    Color4 c_soft = mono_color.with_alpha(mono_color.a * alpha * 0.48f);
    float s = std::min(box.w, box.h);
    float ox = box.x + (box.w - s) * 0.5f;
    float oy = box.y + (box.h - s) * 0.5f;
    auto pt = [&](float u, float v) -> Vec2 { return {ox + u * s, oy + v * s}; };
    float sw = std::max(1.2f, s * 0.09f);

    switch (type) {
        case NavalUnitType::Warship:
            // Sleek destroyer hull + stepped bridge + turret barrel
            ui.draw_triangle_aa(pt(0.08f, 0.58f), pt(0.92f, 0.58f), pt(0.76f, 0.78f), c);
            ui.draw_triangle_aa(pt(0.08f, 0.58f), pt(0.76f, 0.78f), pt(0.18f, 0.78f), c);
            ui.draw_solid_rect({ox + 0.26f * s, oy + 0.40f * s, 0.22f * s, 0.20f * s}, s * 0.025f, c);
            ui.draw_solid_rect({ox + 0.32f * s, oy + 0.26f * s, 0.10f * s, 0.15f * s}, s * 0.02f, c);
            ui.draw_capsule_aa(pt(0.56f, 0.52f), pt(0.82f, 0.43f), sw * 0.85f, c);
            ui.draw_capsule_aa(pt(0.14f, 0.86f), pt(0.86f, 0.86f), sw * 0.6f, c_soft);
            break;

        case NavalUnitType::CargoShip:
            // Freighter hull + stern bridge + twin separated cargo containers
            ui.draw_triangle_aa(pt(0.08f, 0.58f), pt(0.92f, 0.58f), pt(0.80f, 0.78f), c);
            ui.draw_triangle_aa(pt(0.08f, 0.58f), pt(0.80f, 0.78f), pt(0.16f, 0.78f), c);
            ui.draw_solid_rect({ox + 0.16f * s, oy + 0.30f * s, 0.16f * s, 0.28f * s}, s * 0.02f, c);
            ui.draw_solid_rect({ox + 0.38f * s, oy + 0.41f * s, 0.18f * s, 0.15f * s}, s * 0.02f, c);
            ui.draw_solid_rect({ox + 0.61f * s, oy + 0.41f * s, 0.18f * s, 0.15f * s}, s * 0.02f, c);
            ui.draw_capsule_aa(pt(0.14f, 0.86f), pt(0.86f, 0.86f), sw * 0.6f, c_soft);
            break;

        case NavalUnitType::TransportShip:
            // Amphibious landing craft + angled bow ramp + cabin
            ui.draw_solid_rect({ox + 0.12f * s, oy + 0.58f * s, 0.64f * s, 0.18f * s}, s * 0.03f, c);
            ui.draw_capsule_aa(pt(0.76f, 0.72f), pt(0.92f, 0.46f), sw * 1.15f, c);
            ui.draw_solid_rect({ox + 0.14f * s, oy + 0.38f * s, 0.20f * s, 0.20f * s}, s * 0.025f, c);
            ui.draw_capsule_aa(pt(0.46f, 0.42f), pt(0.62f, 0.32f), sw * 0.78f, c);
            ui.draw_capsule_aa(pt(0.46f, 0.42f), pt(0.62f, 0.52f), sw * 0.78f, c);
            ui.draw_capsule_aa(pt(0.14f, 0.86f), pt(0.86f, 0.86f), sw * 0.6f, c_soft);
            break;
    }
}

void draw_trash_icon(UiGlassRenderer& ui, const Rect& box, const Color4& color, float alpha) {
    Color4 c = color.with_alpha(color.a * alpha);
    float s = std::min(box.w, box.h);
    float ox = box.x + (box.w - s) * 0.5f;
    float oy = box.y + (box.h - s) * 0.5f;
    auto pt = [&](float u, float v) -> Vec2 { return {ox + u * s, oy + v * s}; };
    float sw = std::max(1.2f, s * 0.11f);

    ui.draw_capsule_aa(pt(0.38f, 0.16f), pt(0.62f, 0.16f), sw * 0.9f, c);
    ui.draw_capsule_aa(pt(0.20f, 0.27f), pt(0.80f, 0.27f), sw * 1.05f, c);
    ui.draw_capsule_aa(pt(0.27f, 0.32f), pt(0.32f, 0.84f), sw, c);
    ui.draw_capsule_aa(pt(0.73f, 0.32f), pt(0.68f, 0.84f), sw, c);
    ui.draw_capsule_aa(pt(0.32f, 0.84f), pt(0.68f, 0.84f), sw, c);
    ui.draw_capsule_aa(pt(0.44f, 0.42f), pt(0.45f, 0.74f), sw * 0.72f, c);
    ui.draw_capsule_aa(pt(0.56f, 0.42f), pt(0.55f, 0.74f), sw * 0.72f, c);
}

void draw_editor_icon(UiGlassRenderer& ui, EditorIcon icon, const Rect& box,
                      const Color4& mono_color, float alpha) {
    Color4 c = mono_color.with_alpha(mono_color.a * alpha);
    Color4 c_soft = mono_color.with_alpha(mono_color.a * alpha * 0.42f);
    float s = std::min(box.w, box.h);
    float ox = box.x + (box.w - s) * 0.5f;
    float oy = box.y + (box.h - s) * 0.5f;
    auto pt = [&](float u, float v) -> Vec2 { return {ox + u * s, oy + v * s}; };
    float sw = std::max(1.2f, s * 0.095f);

    switch (icon) {
        case EditorIcon::Brush:
            ui.draw_capsule_aa(pt(0.24f, 0.76f), pt(0.76f, 0.24f), sw * 1.15f, c);
            ui.draw_triangle_aa(pt(0.14f, 0.86f), pt(0.20f, 0.62f), pt(0.38f, 0.80f), c);
            ui.draw_arc_aa(pt(0.76f, 0.24f), s * 0.08f, sw * 0.75f, 0.0f, kTwoPi, c);
            break;

        case EditorIcon::Bucket:
            ui.draw_capsule_aa(pt(0.22f, 0.46f), pt(0.52f, 0.20f), sw, c);
            ui.draw_capsule_aa(pt(0.52f, 0.20f), pt(0.76f, 0.48f), sw, c);
            ui.draw_capsule_aa(pt(0.76f, 0.48f), pt(0.46f, 0.74f), sw, c);
            ui.draw_capsule_aa(pt(0.46f, 0.74f), pt(0.22f, 0.46f), sw, c);
            ui.draw_triangle_aa(pt(0.80f, 0.64f), pt(0.72f, 0.84f), pt(0.88f, 0.84f), c);
            break;

        case EditorIcon::Eyedropper:
            ui.draw_capsule_aa(pt(0.26f, 0.76f), pt(0.68f, 0.34f), sw * 1.05f, c);
            ui.draw_capsule_aa(pt(0.58f, 0.24f), pt(0.80f, 0.46f), sw * 0.9f, c);
            ui.draw_circle(pt(0.75f, 0.25f), s * 0.11f, c);
            ui.draw_capsule_aa(pt(0.18f, 0.84f), pt(0.26f, 0.76f), sw * 0.75f, c);
            break;

        case EditorIcon::Undo:
            ui.draw_arc_aa(pt(0.54f, 0.56f), s * 0.28f, sw * 1.05f, -kPi * 0.88f, kPi * 0.28f, c);
            ui.draw_capsule_aa(pt(0.20f, 0.42f), pt(0.36f, 0.28f), sw, c);
            ui.draw_capsule_aa(pt(0.20f, 0.42f), pt(0.38f, 0.48f), sw, c);
            break;

        case EditorIcon::Redo:
            ui.draw_arc_aa(pt(0.46f, 0.56f), s * 0.28f, sw * 1.05f, kPi * 0.72f, kPi * 1.88f, c);
            ui.draw_capsule_aa(pt(0.80f, 0.42f), pt(0.64f, 0.28f), sw, c);
            ui.draw_capsule_aa(pt(0.80f, 0.42f), pt(0.62f, 0.48f), sw, c);
            break;

        case EditorIcon::Eraser:
            ui.draw_capsule_aa(pt(0.18f, 0.62f), pt(0.52f, 0.26f), sw * 1.3f, c);
            ui.draw_capsule_aa(pt(0.52f, 0.26f), pt(0.82f, 0.54f), sw * 1.3f, c_soft);
            ui.draw_capsule_aa(pt(0.18f, 0.82f), pt(0.86f, 0.82f), sw * 0.9f, c);
            break;

        case EditorIcon::Deposit:
            ui.draw_triangle_aa(pt(0.50f, 0.14f), pt(0.84f, 0.50f), pt(0.50f, 0.86f), c);
            ui.draw_triangle_aa(pt(0.50f, 0.14f), pt(0.16f, 0.50f), pt(0.50f, 0.86f), c_soft);
            break;

        case EditorIcon::Save:
            ui.draw_capsule_aa(pt(0.20f, 0.18f), pt(0.70f, 0.18f), sw, c);
            ui.draw_capsule_aa(pt(0.70f, 0.18f), pt(0.82f, 0.30f), sw, c);
            ui.draw_capsule_aa(pt(0.82f, 0.30f), pt(0.82f, 0.82f), sw, c);
            ui.draw_capsule_aa(pt(0.82f, 0.82f), pt(0.18f, 0.82f), sw, c);
            ui.draw_capsule_aa(pt(0.18f, 0.82f), pt(0.18f, 0.18f), sw, c);
            ui.draw_solid_rect({ox + 0.32f * s, oy + 0.54f * s, 0.36f * s, 0.28f * s}, s * 0.03f, c_soft);
            ui.draw_solid_rect({ox + 0.34f * s, oy + 0.18f * s, 0.28f * s, 0.18f * s}, s * 0.02f, c);
            break;

        case EditorIcon::Play:
            ui.draw_triangle_aa(pt(0.28f, 0.18f), pt(0.84f, 0.50f), pt(0.28f, 0.82f), c);
            break;

        case EditorIcon::Globe:
            ui.draw_arc_aa(pt(0.50f, 0.50f), s * 0.36f, sw * 0.9f, 0.0f, kTwoPi, c);
            ui.draw_capsule_aa(pt(0.14f, 0.50f), pt(0.86f, 0.50f), sw * 0.7f, c);
            ui.draw_capsule_aa(pt(0.50f, 0.14f), pt(0.50f, 0.86f), sw * 0.7f, c);
            break;
    }
}

void draw_war_alert_icon(UiGlassRenderer& ui, const Rect& box, const Color4& color, float alpha) {
    float s = std::min(box.w, box.h);
    float ox = box.x + (box.w - s) * 0.5f;
    float oy = box.y + (box.h - s) * 0.5f;
    auto pt = [&](float nx, float ny) -> Vec2 { return {ox + nx * s, oy + ny * s}; };
    Color4 c = color.with_alpha(alpha);
    Color4 cs = color.with_alpha(alpha * 0.85f);
    float sw = std::max(1.2f, s * 0.095f);

    // Crossed blades
    ui.draw_capsule_aa(pt(0.22f, 0.78f), pt(0.76f, 0.22f), sw, c);
    ui.draw_capsule_aa(pt(0.78f, 0.78f), pt(0.24f, 0.22f), sw, c);
    // Blade tips
    ui.draw_triangle_aa(pt(0.76f, 0.22f), pt(0.86f, 0.14f), pt(0.68f, 0.18f), c);
    ui.draw_triangle_aa(pt(0.24f, 0.22f), pt(0.14f, 0.14f), pt(0.32f, 0.18f), c);
    // Crossguards
    ui.draw_capsule_aa(pt(0.23f, 0.57f), pt(0.43f, 0.77f), sw * 0.85f, cs);
    ui.draw_capsule_aa(pt(0.77f, 0.57f), pt(0.57f, 0.77f), sw * 0.85f, cs);
    // Pommels
    ui.draw_circle(pt(0.18f, 0.82f), sw * 0.9f, c);
    ui.draw_circle(pt(0.82f, 0.82f), sw * 0.9f, c);
}

} // namespace ch
