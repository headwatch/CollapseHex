#include "render/texture_store.hpp"

#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#include "stb_image.h"

#include <cstdint>
#include <fstream>
#include <vector>

namespace ch {

namespace {
constexpr size_t kMaxImageFileBytes = 8u * 1024u * 1024u;
constexpr int kMaxImageDim = 2048;
} // namespace

TextureStore::~TextureStore() {
    clear();
}

void TextureStore::clear() {
    for (auto& [_, tex] : textures_) {
        if (tex.id != 0) glDeleteTextures(1, &tex.id);
    }
    textures_.clear();
}

bool TextureStore::load_from_file(const std::string& tex_id, const std::string& path,
                                  bool repeat, std::string* out_err) {
    if (tex_id.empty() || path.empty()) {
        if (out_err) *out_err = "Empty texture id or path";
        return false;
    }
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        if (out_err) *out_err = "Cannot open image file";
        return false;
    }
    std::streamoff sz = f.tellg();
    if (sz <= 0 || static_cast<size_t>(sz) > kMaxImageFileBytes) {
        if (out_err) *out_err = "Image file exceeds 8 MB limit";
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(bytes.data()), sz)) {
        if (out_err) *out_err = "Failed reading image file";
        return false;
    }

    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp) ||
        w <= 0 || h <= 0 || w > kMaxImageDim || h > kMaxImageDim) {
        if (out_err) *out_err = "Invalid image or exceeds 2048x2048";
        return false;
    }

    int loaded_comp = 0;
    unsigned char* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                                  &w, &h, &loaded_comp, 4);
    if (!pixels) {
        if (out_err) *out_err = "Failed decoding image pixels";
        return false;
    }

    auto old = textures_.find(tex_id);
    if (old != textures_.end()) {
        if (old->second.id != 0) glDeleteTextures(1, &old->second.id);
        textures_.erase(old);
    }

    GLuint gl_tex = 0;
    glGenTextures(1, &gl_tex);
    glBindTexture(GL_TEXTURE_2D, gl_tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    GLint wrap = repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    stbi_image_free(pixels);

    textures_[tex_id] = LoadedTexture{gl_tex, w, h};
    return true;
}

const LoadedTexture* TextureStore::get(const std::string& tex_id) const {
    auto it = textures_.find(tex_id);
    return (it == textures_.end()) ? nullptr : &it->second;
}

} // namespace ch
