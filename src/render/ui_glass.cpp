#include "render/ui_glass.hpp"
#include "render/shaders.hpp"

#include <algorithm>
#include <cmath>

namespace ch {

UiGlassRenderer::~UiGlassRenderer() {
    shutdown();
}

bool UiGlassRenderer::init() {
    if (!prog_.build(shaders::kGlassVert, shaders::kGlassFrag, "LiquidGlass")) return false;
    if (!vec_prog_.build(shaders::kVectorVert, shaders::kVectorFrag, "VectorSDF")) return false;
    if (!tex_prog_.build(shaders::kTexQuadVert, shaders::kTexQuadFrag, "TexQuad")) return false;
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(float) * 6 * 2, nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), reinterpret_cast<void*>(0));
    glBindVertexArray(0);
    return true;
}

void UiGlassRenderer::shutdown() {
    if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
}

void UiGlassRenderer::begin_frame(float view_w, float view_h, GLuint blur_tex,
                                int fb_w, int fb_h, TextEditSession* text_edit,
                                float time_s, bool shift_held) {
    view_w_ = view_w;
    view_h_ = view_h;
    blur_tex_ = blur_tex;
    fb_w_ = (fb_w > 0) ? fb_w : static_cast<int>(view_w);
    fb_h_ = (fb_h > 0) ? fb_h : static_cast<int>(view_h);
    text_edit_ = text_edit;
    time_s_ = time_s;
    shift_held_ = shift_held;
}

void UiGlassRenderer::emit_quad(const Rect& r, float pad, float radius, const Color4& tint,
                                const Color4& border, float is_glass, float shadow) {
    float x0 = r.x - pad;
    float y0 = r.y - pad;
    float x1 = r.x + r.w + pad;
    float y1 = r.y + r.h + pad;

    float verts[12] = {
        x0, y0, x1, y0, x1, y1,
        x0, y0, x1, y1, x0, y1
    };

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);

    prog_.use();
    prog_.set_v2("u_viewport", view_w_, view_h_);
    prog_.set_v4("u_rect", r.x, r.y, r.w, r.h);
    prog_.set_f("u_radius", radius);
    prog_.set_v4("u_tint", tint.r, tint.g, tint.b, tint.a);
    prog_.set_v4("u_border_col", border.r, border.g, border.b, border.a);
    prog_.set_f("u_is_glass", is_glass);
    prog_.set_f("u_shadow", shadow);
    prog_.set_i("u_blur_tex", 0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, blur_tex_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void UiGlassRenderer::emit_vector_quad(const Rect& bounds, int shape_type, Vec2 p0, Vec2 p1, Vec2 p2,
                                       float r, float stroke, Vec2 angles, const Color4& color) {
    float x0 = bounds.x, y0 = bounds.y;
    float x1 = bounds.x + bounds.w, y1 = bounds.y + bounds.h;
    float verts[12] = {
        x0, y0, x1, y0, x1, y1,
        x0, y0, x1, y1, x0, y1
    };

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);

    vec_prog_.use();
    vec_prog_.set_v2("u_viewport", view_w_, view_h_);
    vec_prog_.set_i("u_shape_type", shape_type);
    vec_prog_.set_v2("u_p0", p0.x, p0.y);
    vec_prog_.set_v2("u_p1", p1.x, p1.y);
    vec_prog_.set_v2("u_p2", p2.x, p2.y);
    vec_prog_.set_f("u_r", r);
    vec_prog_.set_f("u_stroke", stroke);
    vec_prog_.set_v2("u_angles", angles.x, angles.y);
    vec_prog_.set_v4("u_color", color.r, color.g, color.b, color.a);

    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void UiGlassRenderer::draw_capsule_aa(Vec2 p0, Vec2 p1, float thickness, const Color4& color) {
    float r = std::max(0.5f, thickness * 0.5f);
    float pad = r + 2.0f;
    float x0 = std::min(p0.x, p1.x) - pad;
    float y0 = std::min(p0.y, p1.y) - pad;
    float x1 = std::max(p0.x, p1.x) + pad;
    float y1 = std::max(p0.y, p1.y) + pad;
    emit_vector_quad({x0, y0, x1 - x0, y1 - y0}, 0, p0, p1, {0, 0}, r, thickness, {0, 0}, color);
}

void UiGlassRenderer::draw_triangle_aa(Vec2 p0, Vec2 p1, Vec2 p2, const Color4& color) {
    float x0 = std::min({p0.x, p1.x, p2.x}) - 2.0f;
    float y0 = std::min({p0.y, p1.y, p2.y}) - 2.0f;
    float x1 = std::max({p0.x, p1.x, p2.x}) + 2.0f;
    float y1 = std::max({p0.y, p1.y, p2.y}) + 2.0f;
    emit_vector_quad({x0, y0, x1 - x0, y1 - y0}, 1, p0, p1, p2, 0.0f, 0.0f, {0, 0}, color);
}

void UiGlassRenderer::draw_arc_aa(Vec2 center, float radius, float stroke, float a0_rad, float a1_rad, const Color4& color) {
    float pad = radius + stroke + 2.0f;
    emit_vector_quad({center.x - pad, center.y - pad, pad * 2.0f, pad * 2.0f},
                     2, center, {0, 0}, {0, 0}, radius, stroke, {a0_rad, a1_rad}, color);
}

void UiGlassRenderer::draw_glass_panel(const Rect& r, float radius, const Color4& tint,
                                       const Color4& border, float shadow) {
    Color4 use_tint = tint;
    Color4 use_border = border;
    if (theme_override_) {
        if (theme_override_->has_panel_tint) use_tint = theme_override_->panel_tint;
        if (theme_override_->has_panel_border) use_border = theme_override_->panel_border;
    }
    emit_quad(r, shadow > 0.0f ? 18.0f : 2.0f, radius, use_tint, use_border, 1.0f, shadow);
}

void UiGlassRenderer::draw_textured_rect(const Rect& r, GLuint tex, float radius,
                                         float alpha, const Color4& tint) {
    if (tex == 0 || r.w <= 0.0f || r.h <= 0.0f || alpha <= 0.005f) return;
    float verts[12] = {
        r.x, r.y, r.x + r.w, r.y, r.x + r.w, r.y + r.h,
        r.x, r.y, r.x + r.w, r.y + r.h, r.x, r.y + r.h
    };
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);

    tex_prog_.use();
    tex_prog_.set_v2("u_viewport", view_w_, view_h_);
    tex_prog_.set_v4("u_rect", r.x, r.y, r.w, r.h);
    tex_prog_.set_f("u_radius", radius);
    tex_prog_.set_f("u_alpha", alpha);
    tex_prog_.set_v4("u_tint", tint.r, tint.g, tint.b, tint.a);
    tex_prog_.set_i("u_tex", 0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void UiGlassRenderer::draw_solid_rect(const Rect& r, float radius, const Color4& fill,
                                      const Color4& border) {
    emit_quad(r, 2.0f, radius, fill, border, 0.0f, 0.0f);
}

void UiGlassRenderer::draw_circle(Vec2 center, float radius, const Color4& fill,
                                  const Color4& border) {
    Rect r{center.x - radius, center.y - radius, radius * 2.0f, radius * 2.0f};
    emit_quad(r, 2.0f, radius, fill, border, 0.0f, 0.0f);
}

void UiGlassRenderer::draw_progress_bar(const Rect& r, float frac, const Color4& fill_col,
                                        const Color4& bg_col) {
    frac = clamp_val(frac, 0.0f, 1.0f);
    draw_solid_rect(r, r.h * 0.5f, bg_col);
    if (frac > 0.02f) {
        Rect fr{r.x, r.y, r.w * frac, r.h};
        draw_solid_rect(fr, r.h * 0.5f, fill_col);
    }
}

bool UiGlassRenderer::draw_button(FontRenderer& font, const Rect& r, const std::string& label,
                                  Vec2 mouse, bool clicked, bool active, bool enabled,
                                  const Color4& accent, int font_size) {
    bool hover = enabled && r.contains(mouse);
    Color4 fill;
    Color4 border;
    Color4 text_col;

    if (!enabled) {
        fill = {0.90f, 0.92f, 0.95f, 0.45f};
        border = {0.75f, 0.80f, 0.86f, 0.5f};
        text_col = {0.45f, 0.50f, 0.58f, 0.9f};
    } else if (active) {
        fill = accent.with_alpha(hover ? 0.98f : 0.90f);
        border = {1.0f, 1.0f, 1.0f, 0.72f};
        text_col = {1.0f, 1.0f, 1.0f, 1.0f};
    } else {
        fill = hover ? Color4{1.0f, 1.0f, 1.0f, 0.90f} : Color4{0.96f, 0.98f, 1.0f, 0.68f};
        border = hover ? accent.with_alpha(0.75f) : Color4{0.78f, 0.84f, 0.91f, 0.62f};
        text_col = {0.10f, 0.16f, 0.25f, 1.0f};
    }

    draw_solid_rect(r, 10.0f, fill, border);
    font.draw_text_centered(label, r.x + r.w * 0.5f, r.y + r.h * 0.5f, font_size, text_col, active);
    return enabled && hover && clicked;
}

bool UiGlassRenderer::draw_slider(const Rect& r, float& val, float min_v, float max_v,
                                  Vec2 mouse, bool mouse_down, bool clicked,
                                  const Color4& accent) {
    float span = std::max(1e-5f, max_v - min_v);
    float frac = clamp_val((val - min_v) / span, 0.0f, 1.0f);
    Rect hit{r.x - 4.0f, r.y - 5.0f, r.w + 8.0f, r.h + 10.0f};
    bool changed = false;
    if ((clicked || mouse_down) && hit.contains(mouse)) {
        float nf = clamp_val((mouse.x - r.x) / std::max(1.0f, r.w), 0.0f, 1.0f);
        float nv = min_v + nf * span;
        if (std::abs(nv - val) > 1e-4f) {
            val = nv;
            frac = nf;
            changed = true;
        }
    }
    float track_h = 6.0f;
    float ty = r.y + (r.h - track_h) * 0.5f;
    draw_solid_rect({r.x, ty, r.w, track_h}, 3.0f, {0.14f, 0.20f, 0.30f, 0.14f});
    if (frac > 0.01f) {
        draw_solid_rect({r.x, ty, r.w * frac, track_h}, 3.0f, accent.with_alpha(0.90f));
    }
    Vec2 knob{r.x + r.w * frac, r.y + r.h * 0.5f};
    draw_circle(knob, 7.0f, {1.0f, 1.0f, 1.0f, 0.98f}, accent.with_alpha(0.92f));
    return changed;
}

bool UiGlassRenderer::draw_text_input(FontRenderer& font, const Rect& r, std::string& text, bool focused,
                                      Vec2 mouse, bool clicked, bool lmb_held, const TextInputSpec& spec,
                                      const Color4& border_accent, int font_size, float radius) {
    bool hit = clicked && r.contains(mouse);
    const float pad_x = 8.0f;
    float pref_w = spec.prefix.empty() ? 0.0f : font.measure_text(spec.prefix, font_size).x;
    float suff_w = spec.suffix.empty() ? 0.0f : font.measure_text(spec.suffix, font_size).x;
    float inner_x = r.x + pad_x + pref_w;
    float inner_w = std::max(12.0f, r.w - pad_x * 2.0f - pref_w - suff_w);

    auto make_disp = [&](const std::string& src) -> std::string {
        if (!spec.password) return src;
        return std::string(utf8_codepoint_count(src), '*');
    };
    auto byte_to_disp = [&](size_t bpos) -> size_t {
        if (!spec.password) return utf8_clamp(text, bpos);
        return utf8_byte_to_cp_index(text, bpos);
    };
    auto disp_to_byte = [&](size_t dpos) -> size_t {
        if (!spec.password) return utf8_clamp(text, dpos);
        return utf8_cp_index_to_byte(text, dpos);
    };

    std::string disp = make_disp(text);
    auto offset_from_x = [&](float target_x, float scroll_x) -> size_t {
        float rel_x = target_x - inner_x + scroll_x;
        if (rel_x <= 0.0f) return 0;
        size_t best_pos = 0;
        float best_dist = rel_x;
        for (size_t pos = 0; pos < disp.size();) {
            size_t nxt = utf8_next(disp, pos);
            float w = font.measure_text(disp.substr(0, nxt), font_size).x;
            float dist = std::abs(w - rel_x);
            if (dist < best_dist) {
                best_dist = dist;
                best_pos = nxt;
            }
            if (w > rel_x + best_dist) break;
            pos = nxt;
        }
        return disp_to_byte(best_pos);
    };

    if (hit && text_edit_) {
        bool was_same = (text_edit_->active_id == &text);
        if (!was_same) {
            text_edit_->focus(&text, text, false);
        } else {
            text_edit_->sync_bounds(text);
        }
        float dt_click = time_s_ - text_edit_->last_click_t;
        text_edit_->last_click_t = time_s_;
        if (was_same && dt_click >= 0.0f && dt_click < 0.36f) {
            text_edit_->click_streak = std::min(3, text_edit_->click_streak + 1);
        } else {
            text_edit_->click_streak = 1;
        }

        if (text_edit_->click_streak == 3) {
            text_edit_->sel_anchor = 0;
            text_edit_->caret = text.size();
            text_edit_->dragging = false;
        } else if (text_edit_->click_streak == 2) {
            size_t cp = offset_from_x(mouse.x, text_edit_->scroll_x);
            text_edit_->sel_anchor = utf8_prev_word(text, cp);
            text_edit_->caret = utf8_next_word(text, cp);
            text_edit_->dragging = false;
        } else {
            size_t cp = offset_from_x(mouse.x, text_edit_->scroll_x);
            text_edit_->caret = cp;
            if (!shift_held_) text_edit_->sel_anchor = cp;
            text_edit_->dragging = true;
        }
        text_edit_->blink_t = 0.0f;
        focused = true;
    }

    if (focused && text_edit_ && text_edit_->active_id == &text) {
        text_edit_->sync_bounds(text);
        if (lmb_held && text_edit_->dragging) {
            text_edit_->caret = offset_from_x(mouse.x, text_edit_->scroll_x);
            text_edit_->blink_t = 0.0f;
        } else if (!lmb_held) {
            text_edit_->dragging = false;
        }
    }

    Color4 fill = focused ? Color4{1.0f, 1.0f, 1.0f, 0.96f} : Color4{0.97f, 0.985f, 1.0f, 0.88f};
    Color4 bord = focused ? border_accent : Color4::from_hex(0xCBD5E1);
    draw_solid_rect(r, radius, fill, bord);

    float line_h = font.measure_text("Ag", font_size).y;
    float text_y = r.y + (r.h - line_h) * 0.5f;

    float sx = (view_w_ > 1.0f) ? (static_cast<float>(fb_w_) / view_w_) : 1.0f;
    float sy = (view_h_ > 1.0f) ? (static_cast<float>(fb_h_) / view_h_) : 1.0f;
    int sc_x = std::max(0, static_cast<int>(std::floor((r.x + 2.0f) * sx)));
    int sc_w = std::max(0, static_cast<int>(std::ceil((r.w - 4.0f) * sx)));
    int sc_y = std::max(0, fb_h_ - static_cast<int>(std::ceil((r.y + r.h - 2.0f) * sy)));
    int sc_h = std::max(0, static_cast<int>(std::ceil((r.h - 4.0f) * sy)));

    glEnable(GL_SCISSOR_TEST);
    glScissor(sc_x, sc_y, sc_w, sc_h);

    if (!spec.prefix.empty()) {
        font.draw_text(spec.prefix, r.x + pad_x, text_y, font_size, Color4::from_hex(0x475569));
    }

    float scroll_x = 0.0f;
    bool has_active_edit = (focused && text_edit_ && text_edit_->active_id == &text);
    if (has_active_edit) {
        size_t dc = byte_to_disp(text_edit_->caret);
        float caret_rel = font.measure_text(disp.substr(0, dc), font_size).x;
        float full_w = font.measure_text(disp, font_size).x;
        if (full_w <= inner_w) {
            text_edit_->scroll_x = 0.0f;
        } else {
            if (caret_rel - text_edit_->scroll_x > inner_w - 4.0f) {
                text_edit_->scroll_x = caret_rel - inner_w + 4.0f;
            }
            if (caret_rel - text_edit_->scroll_x < 0.0f) {
                text_edit_->scroll_x = caret_rel;
            }
            float max_scroll = std::max(0.0f, full_w - inner_w + 4.0f);
            text_edit_->scroll_x = clamp_val(text_edit_->scroll_x, 0.0f, max_scroll);
        }
        scroll_x = text_edit_->scroll_x;
    }

    float draw_x = inner_x - scroll_x;
    if (has_active_edit && text_edit_->has_selection()) {
        size_t da = byte_to_disp(text_edit_->sel_start());
        size_t db = byte_to_disp(text_edit_->sel_end());
        float x0 = draw_x + font.measure_text(disp.substr(0, da), font_size).x;
        float x1 = draw_x + font.measure_text(disp.substr(0, db), font_size).x;
        float cx0 = std::max(inner_x, x0);
        float cx1 = std::min(inner_x + inner_w, x1);
        if (cx1 > cx0) {
            draw_solid_rect({cx0, r.y + 3.0f, cx1 - cx0, std::max(4.0f, r.h - 6.0f)}, 2.0f,
                            Color4::from_hex(0x3B82F6, 0.28f));
        }
    }

    if (disp.empty() && !focused && !spec.placeholder.empty()) {
        font.draw_text(spec.placeholder, inner_x, text_y, font_size, Color4::from_hex(0x94A3B8));
    } else if (!disp.empty()) {
        font.draw_text(disp, draw_x, text_y, font_size, Color4::from_hex(0x0F172A));
    }

    if (!spec.suffix.empty()) {
        float text_end_x = inner_x + std::min(inner_w, font.measure_text(disp, font_size).x - scroll_x);
        float sx_pos = std::min(r.x + r.w - pad_x - suff_w, text_end_x + 2.0f);
        font.draw_text(spec.suffix, sx_pos, text_y, font_size, Color4::from_hex(0x64748B));
    }

    if (has_active_edit) {
        bool blink_on = (std::fmod(text_edit_->blink_t, 1.06f) < 0.56f);
        if (blink_on) {
            size_t dc = byte_to_disp(text_edit_->caret);
            float cx = draw_x + font.measure_text(disp.substr(0, dc), font_size).x;
            float top = r.y + std::max(3.0f, (r.h - line_h) * 0.5f);
            float ch = std::min(r.h - 6.0f, line_h + 1.0f);
            draw_solid_rect({cx, top, 1.5f, std::max(6.0f, ch)}, 0.5f, Color4::from_hex(0x0F172A, 0.92f));
        }
    }

    glDisable(GL_SCISSOR_TEST);
    return hit;
}

} // namespace ch
