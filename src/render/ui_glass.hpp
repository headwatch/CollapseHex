#pragma once

#include "core/math.hpp"
#include "core/text_input.hpp"
#include "mods/mod_manager.hpp"
#include "render/gl_utils.hpp"
#include "render/font.hpp"
#include <string>

namespace ch {

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool contains(Vec2 p) const {
        return p.x >= x && p.x <= x + w && p.y >= y && p.y <= y + h;
    }
};

class UiGlassRenderer {
public:
    UiGlassRenderer() = default;
    ~UiGlassRenderer();

    bool init();
    void shutdown();

    void begin_frame(float view_w, float view_h, GLuint blur_tex,
                     int fb_w = 0, int fb_h = 0,
                     TextEditSession* text_edit = nullptr,
                     float time_s = 0.0f, bool shift_held = false);

    void draw_glass_panel(const Rect& r, float radius = 16.0f,
                          const Color4& tint = {0.96f, 0.98f, 1.0f, 0.56f},
                          const Color4& border = {1.0f, 1.0f, 1.0f, 0.85f},
                          float shadow = 0.16f);

    void draw_textured_rect(const Rect& r, GLuint tex, float radius = 0.0f,
                            float alpha = 1.0f, const Color4& tint = {1.0f, 1.0f, 1.0f, 1.0f});

    void set_theme_override(const mods::ModUiTheme* theme) { theme_override_ = theme; }
    const mods::ModUiTheme* theme_override() const { return theme_override_; }

    void draw_solid_rect(const Rect& r, float radius, const Color4& fill,
                         const Color4& border = {1.0f, 1.0f, 1.0f, 0.0f});

    void draw_circle(Vec2 center, float radius, const Color4& fill,
                     const Color4& border = {1.0f, 1.0f, 1.0f, 0.0f});

    // Antialiased SDF vector primitives (for building icons & crisp glyphs)
    void draw_capsule_aa(Vec2 p0, Vec2 p1, float thickness, const Color4& color);
    void draw_triangle_aa(Vec2 p0, Vec2 p1, Vec2 p2, const Color4& color);
    void draw_arc_aa(Vec2 center, float radius, float stroke, float a0_rad, float a1_rad, const Color4& color);

    void draw_progress_bar(const Rect& r, float frac, const Color4& fill_col,
                           const Color4& bg_col = {0.12f, 0.18f, 0.28f, 0.12f});

    bool draw_button(FontRenderer& font, const Rect& r, const std::string& label,
                     Vec2 mouse, bool clicked, bool active = false, bool enabled = true,
                     const Color4& accent = {0.18f, 0.49f, 0.95f, 1.0f}, int font_size = 13);

    bool draw_slider(const Rect& r, float& val, float min_v, float max_v,
                     Vec2 mouse, bool mouse_down, bool clicked,
                     const Color4& accent = {0.18f, 0.49f, 0.95f, 1.0f});

    // Editable UTF-8 single-line text field with caret, selection, scrolling, and password masking.
    // Returns true when clicked inside the box so the caller can set its focus flag.
    bool draw_text_input(FontRenderer& font, const Rect& r, std::string& text, bool focused,
                         Vec2 mouse, bool clicked, bool lmb_held, const TextInputSpec& spec,
                         const Color4& border_accent = Color4::from_hex(0x2563EB),
                         int font_size = 11, float radius = 7.0f);

private:
    gl::ShaderProgram prog_;
    gl::ShaderProgram vec_prog_;
    gl::ShaderProgram tex_prog_;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLuint blur_tex_ = 0;
    const mods::ModUiTheme* theme_override_ = nullptr;
    float view_w_ = 1280.0f;
    float view_h_ = 720.0f;
    int fb_w_ = 1280;
    int fb_h_ = 720;
    TextEditSession* text_edit_ = nullptr;
    float time_s_ = 0.0f;
    bool shift_held_ = false;

    void emit_quad(const Rect& r, float pad, float radius, const Color4& tint,
                   const Color4& border, float is_glass, float shadow);
    void emit_vector_quad(const Rect& bounds, int shape_type, Vec2 p0, Vec2 p1, Vec2 p2,
                          float r, float stroke, Vec2 angles, const Color4& color);
};

} // namespace ch
