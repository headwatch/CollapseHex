#pragma once

#include "render/gl_loader.hpp"
#include <string>

namespace ch::gl {

class ShaderProgram {
public:
    ShaderProgram() = default;
    ~ShaderProgram();

    ShaderProgram(const ShaderProgram&) = delete;
    ShaderProgram& operator=(const ShaderProgram&) = delete;
    ShaderProgram(ShaderProgram&& o) noexcept;
    ShaderProgram& operator=(ShaderProgram&& o) noexcept;

    bool build(const char* vert_src, const char* frag_src, const char* label);
    void use() const { glUseProgram(id_); }
    GLuint id() const { return id_; }

    GLint loc(const char* name) const { return glGetUniformLocation(id_, name); }
    void set_f(const char* name, float v) const { glUniform1f(loc(name), v); }
    void set_v2(const char* name, float x, float y) const { glUniform2f(loc(name), x, y); }
    void set_v3(const char* name, float x, float y, float z) const { glUniform3f(loc(name), x, y, z); }
    void set_v4(const char* name, float x, float y, float z, float w) const { glUniform4f(loc(name), x, y, z, w); }
    void set_i(const char* name, int v) const { glUniform1i(loc(name), v); }
    void set_mat4(const char* name, const float* m) const { glUniformMatrix4fv(loc(name), 1, GL_FALSE, m); }

private:
    GLuint id_ = 0;
};

struct Framebuffer {
    GLuint fbo = 0;
    GLuint color_tex = 0;
    GLuint depth_rbo = 0;
    int width = 0;
    int height = 0;

    bool ensure(int w, int h, bool with_depth);
    void destroy();
};

} // namespace ch::gl
