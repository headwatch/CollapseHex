#include "render/gl_loader.hpp"

#ifdef _WIN32

#include <SDL2/SDL.h>
#include <cstdio>

namespace ch::gl_fn {
#define CH_DEF_GL_FN(ret, name, args) PFN_##name p_##name = nullptr;
CH_GL_FUNCTIONS(CH_DEF_GL_FN)
#undef CH_DEF_GL_FN
} // namespace ch::gl_fn

namespace ch::gl {

bool init_loader() {
    bool ok = true;
#define CH_LOAD_GL_FN(ret, name, args)                                             \
    do {                                                                           \
        void* sym = SDL_GL_GetProcAddress(#name);                                  \
        if (!sym) {                                                                \
            std::fprintf(stderr, "[GL] Missing OpenGL function: %s\n", #name);     \
            ok = false;                                                            \
        }                                                                          \
        ::ch::gl_fn::p_##name = reinterpret_cast<::ch::gl_fn::PFN_##name>(sym);    \
    } while (0);
    CH_GL_FUNCTIONS(CH_LOAD_GL_FN)
#undef CH_LOAD_GL_FN
    return ok;
}

} // namespace ch::gl

#endif // _WIN32
