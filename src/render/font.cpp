#include "render/font.hpp"
#include "render/shaders.hpp"

#include <SDL2/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace ch {

namespace {

bool file_exists(const char* p) {
    if (SDL_RWops* rw = SDL_RWFromFile(p, "rb")) {
        SDL_RWclose(rw);
        return true;
    }
    return false;
}

} // namespace

FontRenderer::~FontRenderer() {
    shutdown();
}

bool FontRenderer::init() {
    if (TTF_Init() != 0) {
        std::fprintf(stderr, "[Font] TTF_Init failed: %s\n", TTF_GetError());
        return false;
    }

    std::vector<std::string> reg_candidates;
    std::vector<std::string> bold_candidates;
    if (char* base_raw = SDL_GetBasePath()) {
        std::string base(base_raw);
        SDL_free(base_raw);
        reg_candidates.push_back(base + "fonts/OpenSans-Regular.ttf");
        bold_candidates.push_back(base + "fonts/OpenSans-Bold.ttf");
    }
    reg_candidates.push_back("fonts/OpenSans-Regular.ttf");
    bold_candidates.push_back("fonts/OpenSans-Bold.ttf");
    if (const char* appdir = std::getenv("APPDIR")) {
        std::string base(appdir);
        reg_candidates.push_back(base + "/usr/share/fonts/OpenSans-Regular.ttf");
        bold_candidates.push_back(base + "/usr/share/fonts/OpenSans-Bold.ttf");
    }
#ifdef _WIN32
    reg_candidates.insert(reg_candidates.end(), {
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arial.ttf"
    });
    bold_candidates.insert(bold_candidates.end(), {
        "C:/Windows/Fonts/segoeuib.ttf",
        "C:/Windows/Fonts/arialbd.ttf"
    });
#else
    reg_candidates.insert(reg_candidates.end(), {
        "/usr/share/fonts/truetype/OpenSans-Regular.ttf",
        "/usr/share/fonts/truetype/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf"
    });
    bold_candidates.insert(bold_candidates.end(), {
        "/usr/share/fonts/truetype/OpenSans-Bold.ttf",
        "/usr/share/fonts/truetype/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"
    });
#endif

    for (const auto& p : reg_candidates) {
        if (file_exists(p.c_str())) { regular_path_ = p; break; }
    }
    for (const auto& p : bold_candidates) {
        if (file_exists(p.c_str())) { bold_path_ = p; break; }
    }
    if (regular_path_.empty()) {
        std::fprintf(stderr, "[Font] No Cyrillic-capable TTF font found!\n");
        return false;
    }
    if (bold_path_.empty()) bold_path_ = regular_path_;
    default_regular_path_ = regular_path_;
    default_bold_path_ = bold_path_;

    if (!prog_.build(shaders::kTextVert, shaders::kTextFrag, "Text")) return false;

    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(float) * 6 * 4, nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glBindVertexArray(0);
    return true;
}

void FontRenderer::shutdown() {
    for (auto& [_, tex] : cache_) {
        if (tex.tex) glDeleteTextures(1, &tex.tex);
    }
    cache_.clear();
    lru_.clear();
    for (auto& [_, f] : fonts_) {
        if (f) TTF_CloseFont(f);
    }
    fonts_.clear();
    if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
    if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
}

void FontRenderer::set_mod_fonts(const std::string& reg_path, const std::string& bold_path) {
    std::string next_reg = (!reg_path.empty() && file_exists(reg_path.c_str())) ? reg_path : default_regular_path_;
    std::string next_bold = (!bold_path.empty() && file_exists(bold_path.c_str())) ? bold_path : default_bold_path_;
    if (next_reg.empty()) next_reg = default_regular_path_;
    if (next_bold.empty()) next_bold = next_reg;
    if (next_reg == regular_path_ && next_bold == bold_path_) return;
    regular_path_ = next_reg;
    bold_path_ = next_bold;
    for (auto& [_, tex] : cache_) {
        if (tex.tex) glDeleteTextures(1, &tex.tex);
    }
    cache_.clear();
    lru_.clear();
    for (auto& [_, f] : fonts_) {
        if (f) TTF_CloseFont(f);
    }
    fonts_.clear();
}

TTF_Font* FontRenderer::get_font(int px_size, bool bold) {
    int key = px_size * 2 + (bold ? 1 : 0);
    auto it = fonts_.find(key);
    if (it != fonts_.end()) return it->second;
    const std::string& path = bold ? bold_path_ : regular_path_;
    TTF_Font* f = TTF_OpenFont(path.c_str(), px_size);
    if (f) fonts_[key] = f;
    return f;
}

const FontRenderer::CachedTex* FontRenderer::get_or_rasterize(const std::string& text, int px_size, bool bold) {
    if (text.empty()) return nullptr;
    CacheKey key{text, px_size, bold};
    auto it = cache_.find(key);
    if (it != cache_.end()) return &it->second;

    TTF_Font* font = get_font(px_size, bold);
    if (!font) return nullptr;

    SDL_Color white{255, 255, 255, 255};
    SDL_Surface* surf = TTF_RenderUTF8_Blended(font, text.c_str(), white);
    if (!surf) return nullptr;

    SDL_Surface* rgba = SDL_ConvertSurfaceFormat(surf, SDL_PIXELFORMAT_ABGR8888, 0);
    SDL_FreeSurface(surf);
    if (!rgba) return nullptr;

    // Evict oldest if cache exceeds 512 entries
    if (cache_.size() >= 512 && !lru_.empty()) {
        CacheKey old = lru_.front();
        lru_.pop_front();
        auto oit = cache_.find(old);
        if (oit != cache_.end()) {
            glDeleteTextures(1, &oit->second.tex);
            cache_.erase(oit);
        }
    }

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rgba->w, rgba->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba->pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    CachedTex ct{tex, rgba->w, rgba->h};
    SDL_FreeSurface(rgba);

    lru_.push_back(key);
    auto [ins_it, _] = cache_.emplace(std::move(key), ct);
    return &ins_it->second;
}

void FontRenderer::begin_frame(float view_w, float view_h) {
    view_w_ = view_w;
    view_h_ = view_h;
}

Vec2 FontRenderer::measure_text(const std::string& text, int px_size, bool bold) {
    if (text.empty()) return {0.0f, static_cast<float>(px_size)};
    CacheKey key{text, px_size, bold};
    auto it = cache_.find(key);
    if (it != cache_.end()) return {static_cast<float>(it->second.w), static_cast<float>(it->second.h)};
    TTF_Font* f = get_font(px_size, bold);
    if (!f) return {0.0f, static_cast<float>(px_size)};
    int w = 0, h = 0;
    TTF_SizeUTF8(f, text.c_str(), &w, &h);
    return {static_cast<float>(w), static_cast<float>(h)};
}

void FontRenderer::draw_text(const std::string& text, float x, float y, int px_size, const Color4& color, bool bold) {
    const CachedTex* ct = get_or_rasterize(text, px_size, bold);
    if (!ct) return;

    float x0 = std::floor(x);
    float y0 = std::floor(y);
    float x1 = x0 + static_cast<float>(ct->w);
    float y1 = y0 + static_cast<float>(ct->h);

    float verts[24] = {
        x0, y0, 0.0f, 0.0f,
        x1, y0, 1.0f, 0.0f,
        x1, y1, 1.0f, 1.0f,
        x0, y0, 0.0f, 0.0f,
        x1, y1, 1.0f, 1.0f,
        x0, y1, 0.0f, 1.0f
    };

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);

    prog_.use();
    prog_.set_v2("u_viewport", view_w_, view_h_);
    prog_.set_v4("u_color", color.r, color.g, color.b, color.a);
    prog_.set_i("u_tex", 0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ct->tex);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void FontRenderer::draw_text_centered(const std::string& text, float cx, float cy, int px_size, const Color4& color, bool bold) {
    Vec2 sz = measure_text(text, px_size, bold);
    draw_text(text, cx - sz.x * 0.5f, cy - sz.y * 0.5f, px_size, color, bold);
}

void FontRenderer::draw_text_right(const std::string& text, float rx, float y, int px_size, const Color4& color, bool bold) {
    Vec2 sz = measure_text(text, px_size, bold);
    draw_text(text, rx - sz.x, y, px_size, color, bold);
}

} // namespace ch
