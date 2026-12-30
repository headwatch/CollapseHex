#pragma once

#ifndef _WIN32

#include <epoxy/gl.h>

namespace ch::gl {
inline bool init_loader() { return true; }
} // namespace ch::gl

#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <GL/gl.h>
#include <cstddef>

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;

#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#endif
#ifndef GL_STREAM_DRAW
#define GL_STREAM_DRAW 0x88E0
#endif
#ifndef GL_STATIC_DRAW
#define GL_STATIC_DRAW 0x88E4
#endif
#ifndef GL_DYNAMIC_DRAW
#define GL_DYNAMIC_DRAW 0x88E8
#endif
#ifndef GL_FRAGMENT_SHADER
#define GL_FRAGMENT_SHADER 0x8B30
#endif
#ifndef GL_VERTEX_SHADER
#define GL_VERTEX_SHADER 0x8B31
#endif
#ifndef GL_COMPILE_STATUS
#define GL_COMPILE_STATUS 0x8B81
#endif
#ifndef GL_LINK_STATUS
#define GL_LINK_STATUS 0x8B82
#endif
#ifndef GL_INFO_LOG_LENGTH
#define GL_INFO_LOG_LENGTH 0x8B84
#endif
#ifndef GL_DEPTH_COMPONENT24
#define GL_DEPTH_COMPONENT24 0x81A6
#endif
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_RENDERBUFFER
#define GL_RENDERBUFFER 0x8D41
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_DEPTH_ATTACHMENT
#define GL_DEPTH_ATTACHMENT 0x8D00
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif

#define CH_GL_FUNCTIONS(X) \
    X(void,   glActiveTexture,          (GLenum texture)) \
    X(void,   glAttachShader,           (GLuint program, GLuint shader)) \
    X(void,   glBindBuffer,             (GLenum target, GLuint buffer)) \
    X(void,   glBindFramebuffer,        (GLenum target, GLuint framebuffer)) \
    X(void,   glBindRenderbuffer,       (GLenum target, GLuint renderbuffer)) \
    X(void,   glBindVertexArray,        (GLuint array)) \
    X(void,   glBufferData,             (GLenum target, GLsizeiptr size, const void* data, GLenum usage)) \
    X(void,   glBufferSubData,          (GLenum target, GLintptr offset, GLsizeiptr size, const void* data)) \
    X(GLenum, glCheckFramebufferStatus, (GLenum target)) \
    X(void,   glCompileShader,          (GLuint shader)) \
    X(GLuint, glCreateProgram,          (void)) \
    X(GLuint, glCreateShader,           (GLenum type)) \
    X(void,   glDeleteBuffers,          (GLsizei n, const GLuint* buffers)) \
    X(void,   glDeleteFramebuffers,     (GLsizei n, const GLuint* framebuffers)) \
    X(void,   glDeleteProgram,          (GLuint program)) \
    X(void,   glDeleteRenderbuffers,    (GLsizei n, const GLuint* renderbuffers)) \
    X(void,   glDeleteShader,           (GLuint shader)) \
    X(void,   glDeleteVertexArrays,     (GLsizei n, const GLuint* arrays)) \
    X(void,   glEnableVertexAttribArray,(GLuint index)) \
    X(void,   glFramebufferRenderbuffer,(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer)) \
    X(void,   glFramebufferTexture2D,   (GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)) \
    X(void,   glGenBuffers,             (GLsizei n, GLuint* buffers)) \
    X(void,   glGenFramebuffers,        (GLsizei n, GLuint* framebuffers)) \
    X(void,   glGenRenderbuffers,       (GLsizei n, GLuint* renderbuffers)) \
    X(void,   glGenVertexArrays,        (GLsizei n, GLuint* arrays)) \
    X(void,   glGenerateMipmap,         (GLenum target)) \
    X(void,   glGetProgramInfoLog,      (GLuint program, GLsizei bufSize, GLsizei* length, GLchar* infoLog)) \
    X(void,   glGetProgramiv,           (GLuint program, GLenum pname, GLint* params)) \
    X(void,   glGetShaderInfoLog,       (GLuint shader, GLsizei bufSize, GLsizei* length, GLchar* infoLog)) \
    X(void,   glGetShaderiv,            (GLuint shader, GLenum pname, GLint* params)) \
    X(GLint,  glGetUniformLocation,     (GLuint program, const GLchar* name)) \
    X(void,   glLinkProgram,            (GLuint program)) \
    X(void,   glRenderbufferStorage,    (GLenum target, GLenum internalformat, GLsizei width, GLsizei height)) \
    X(void,   glShaderSource,           (GLuint shader, GLsizei count, const GLchar* const* string, const GLint* length)) \
    X(void,   glUniform1f,              (GLint location, GLfloat v0)) \
    X(void,   glUniform1i,              (GLint location, GLint v0)) \
    X(void,   glUniform2f,              (GLint location, GLfloat v0, GLfloat v1)) \
    X(void,   glUniform3f,              (GLint location, GLfloat v0, GLfloat v1, GLfloat v2)) \
    X(void,   glUniform4f,              (GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3)) \
    X(void,   glUniformMatrix4fv,       (GLint location, GLsizei count, GLboolean transpose, const GLfloat* value)) \
    X(void,   glUseProgram,             (GLuint program)) \
    X(void,   glVertexAttribPointer,    (GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer))

namespace ch::gl_fn {
#define CH_DECL_GL_FN(ret, name, args) using PFN_##name = ret (APIENTRY*) args; extern PFN_##name p_##name;
CH_GL_FUNCTIONS(CH_DECL_GL_FN)
#undef CH_DECL_GL_FN
} // namespace ch::gl_fn

#define glActiveTexture           ::ch::gl_fn::p_glActiveTexture
#define glAttachShader            ::ch::gl_fn::p_glAttachShader
#define glBindBuffer              ::ch::gl_fn::p_glBindBuffer
#define glBindFramebuffer         ::ch::gl_fn::p_glBindFramebuffer
#define glBindRenderbuffer        ::ch::gl_fn::p_glBindRenderbuffer
#define glBindVertexArray         ::ch::gl_fn::p_glBindVertexArray
#define glBufferData              ::ch::gl_fn::p_glBufferData
#define glBufferSubData           ::ch::gl_fn::p_glBufferSubData
#define glCheckFramebufferStatus  ::ch::gl_fn::p_glCheckFramebufferStatus
#define glCompileShader           ::ch::gl_fn::p_glCompileShader
#define glCreateProgram           ::ch::gl_fn::p_glCreateProgram
#define glCreateShader            ::ch::gl_fn::p_glCreateShader
#define glDeleteBuffers           ::ch::gl_fn::p_glDeleteBuffers
#define glDeleteFramebuffers      ::ch::gl_fn::p_glDeleteFramebuffers
#define glDeleteProgram           ::ch::gl_fn::p_glDeleteProgram
#define glDeleteRenderbuffers     ::ch::gl_fn::p_glDeleteRenderbuffers
#define glDeleteShader            ::ch::gl_fn::p_glDeleteShader
#define glDeleteVertexArrays      ::ch::gl_fn::p_glDeleteVertexArrays
#define glEnableVertexAttribArray ::ch::gl_fn::p_glEnableVertexAttribArray
#define glFramebufferRenderbuffer ::ch::gl_fn::p_glFramebufferRenderbuffer
#define glFramebufferTexture2D    ::ch::gl_fn::p_glFramebufferTexture2D
#define glGenBuffers              ::ch::gl_fn::p_glGenBuffers
#define glGenFramebuffers         ::ch::gl_fn::p_glGenFramebuffers
#define glGenRenderbuffers        ::ch::gl_fn::p_glGenRenderbuffers
#define glGenVertexArrays         ::ch::gl_fn::p_glGenVertexArrays
#define glGenerateMipmap          ::ch::gl_fn::p_glGenerateMipmap
#define glGetProgramInfoLog       ::ch::gl_fn::p_glGetProgramInfoLog
#define glGetProgramiv            ::ch::gl_fn::p_glGetProgramiv
#define glGetShaderInfoLog        ::ch::gl_fn::p_glGetShaderInfoLog
#define glGetShaderiv             ::ch::gl_fn::p_glGetShaderiv
#define glGetUniformLocation      ::ch::gl_fn::p_glGetUniformLocation
#define glLinkProgram             ::ch::gl_fn::p_glLinkProgram
#define glRenderbufferStorage     ::ch::gl_fn::p_glRenderbufferStorage
#define glShaderSource            ::ch::gl_fn::p_glShaderSource
#define glUniform1f               ::ch::gl_fn::p_glUniform1f
#define glUniform1i               ::ch::gl_fn::p_glUniform1i
#define glUniform2f               ::ch::gl_fn::p_glUniform2f
#define glUniform3f               ::ch::gl_fn::p_glUniform3f
#define glUniform4f               ::ch::gl_fn::p_glUniform4f
#define glUniformMatrix4fv        ::ch::gl_fn::p_glUniformMatrix4fv
#define glUseProgram              ::ch::gl_fn::p_glUseProgram
#define glVertexAttribPointer     ::ch::gl_fn::p_glVertexAttribPointer

namespace ch::gl {
bool init_loader();
} // namespace ch::gl

#endif // _WIN32
