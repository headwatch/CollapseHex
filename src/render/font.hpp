#pragma once

#include "core/math.hpp"
#include "render/gl_utils.hpp"
#include <SDL2/SDL_ttf.h>
#include "render/gl_loader.hpp"
#include <list>
#include <string>
#include <unordered_map>

namespace ch {

class FontRenderer {
public:
    FontRenderer() = default;
    ~FontRenderer();

    bool init();
    void shutdown();
    void set_mod_fonts(const std::string& reg_path, const std::string& bold_path);

    void begin_frame(float view_w, float view_h);
    Vec2 measure_text(const std::string& text, int px_size, bool bold = false);
    void draw_text(const std::string& text, float x, float y, int px_size, const Color4& color, bool bold = false);
    void draw_text_centered(const std::string& text, float cx, float cy, int px_size, const Color4& color, bool bold = false);
    void draw_text_right(const std::string& text, float rx, float y, int px_size, const Color4& color, bool bold = false);

private:
    struct CachedTex {
        GLuint tex = 0;
        int w = 0;
        int h = 0;
    };
    struct CacheKey {
        std::string text;
        int size;
        bool bold;
        bool operator==(const CacheKey& o) const {
            return size == o.size && bold == o.bold && text == o.text;
        }
    };
    struct CacheKeyHash {
        size_t operator()(const CacheKey& k) const noexcept {
            return std::hash<std::string>{}(k.text) ^ (static_cast<size_t>(k.size) << 8) ^ (k.bold ? 1ULL : 0ULL);
        }
    };

    TTF_Font* get_font(int px_size, bool bold);
    const CachedTex* get_or_rasterize(const std::string& text, int px_size, bool bold);

    std::string default_regular_path_;
    std::string default_bold_path_;
    std::string regular_path_;
    std::string bold_path_;
    std::unordered_map<int, TTF_Font*> fonts_;
    std::unordered_map<CacheKey, CachedTex, CacheKeyHash> cache_;
    std::list<CacheKey> lru_;

    gl::ShaderProgram prog_;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    float view_w_ = 1280.0f;
    float view_h_ = 720.0f;
};

} // namespace ch
