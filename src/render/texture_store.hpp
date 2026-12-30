#pragma once

#include "render/gl_loader.hpp"
#include <string>
#include <unordered_map>

namespace ch {

struct LoadedTexture {
    GLuint id = 0;
    int w = 0;
    int h = 0;
};

// Safely decodes mod images (PNG/JPEG/BMP <= 2048x2048) into GL RGBA8 textures with mipmaps.
class TextureStore {
public:
    TextureStore() = default;
    ~TextureStore();

    TextureStore(const TextureStore&) = delete;
    TextureStore& operator=(const TextureStore&) = delete;

    bool load_from_file(const std::string& tex_id, const std::string& path,
                        bool repeat = false, std::string* out_err = nullptr);
    const LoadedTexture* get(const std::string& tex_id) const;
    bool has(const std::string& tex_id) const { return textures_.find(tex_id) != textures_.end(); }
    void clear();
    void shutdown() { clear(); }

private:
    std::unordered_map<std::string, LoadedTexture> textures_;
};

} // namespace ch
