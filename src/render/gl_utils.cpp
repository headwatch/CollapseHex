#include "render/gl_utils.hpp"

#include <SDL2/SDL.h>
#include <cstdio>
#include <vector>

namespace ch::gl {

namespace {

GLuint compile_shader(GLenum type, const char* src, const char* label) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetShaderiv(s, GL_INFO_LOG_LENGTH, &len);
        std::vector<char> log(std::max(1, len));
        glGetShaderInfoLog(s, len, nullptr, log.data());
        std::fprintf(stderr, "[Shader %s] compile error:\n%s\n", label, log.data());
        glDeleteShader(s);
        return 0;
    }
    return s;
}

} // namespace

ShaderProgram::~ShaderProgram() {
    if (id_ != 0 && SDL_GL_GetCurrentContext() != nullptr) {
        glDeleteProgram(id_);
    }
}

ShaderProgram::ShaderProgram(ShaderProgram&& o) noexcept : id_(o.id_) {
    o.id_ = 0;
}

ShaderProgram& ShaderProgram::operator=(ShaderProgram&& o) noexcept {
    if (this != &o) {
        if (id_ != 0) glDeleteProgram(id_);
        id_ = o.id_;
        o.id_ = 0;
    }
    return *this;
}

bool ShaderProgram::build(const char* vert_src, const char* frag_src, const char* label) {
    if (id_ != 0) {
        glDeleteProgram(id_);
        id_ = 0;
    }
    GLuint vs = compile_shader(GL_VERTEX_SHADER, vert_src, label);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, frag_src, label);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    id_ = glCreateProgram();
    glAttachShader(id_, vs);
    glAttachShader(id_, fs);
    glLinkProgram(id_);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = 0;
    glGetProgramiv(id_, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint len = 0;
        glGetProgramiv(id_, GL_INFO_LOG_LENGTH, &len);
        std::vector<char> log(std::max(1, len));
        glGetProgramInfoLog(id_, len, nullptr, log.data());
        std::fprintf(stderr, "[Program %s] link error:\n%s\n", label, log.data());
        glDeleteProgram(id_);
        id_ = 0;
        return false;
    }
    return true;
}

bool Framebuffer::ensure(int w, int h, bool with_depth) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (fbo != 0 && width == w && height == h) return true;
    destroy();

    width = w;
    height = h;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);

    glGenTextures(1, &color_tex);
    glBindTexture(GL_TEXTURE_2D, color_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_tex, 0);

    if (with_depth) {
        glGenRenderbuffers(1, &depth_rbo);
        glBindRenderbuffer(GL_RENDERBUFFER, depth_rbo);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_rbo);
    }

    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        std::fprintf(stderr, "[FBO] incomplete framebuffer status: 0x%x\n", status);
        destroy();
        return false;
    }
    return true;
}

void Framebuffer::destroy() {
    if (depth_rbo) { glDeleteRenderbuffers(1, &depth_rbo); depth_rbo = 0; }
    if (color_tex) { glDeleteTextures(1, &color_tex); color_tex = 0; }
    if (fbo) { glDeleteFramebuffers(1, &fbo); fbo = 0; }
    width = height = 0;
}

} // namespace ch::gl
