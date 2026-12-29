#ifndef SDL_MAIN_HANDLED
#define SDL_MAIN_HANDLED
#endif
#include "app.hpp"

#include <SDL2/SDL.h>
#include <cstring>
#include <filesystem>
#include <string>

int main(int argc, char** argv) {
    std::string screenshot_dir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--screenshot-test") == 0 && i + 1 < argc) {
            screenshot_dir = argv[++i];
        }
    }

#ifdef _WIN32
    if (screenshot_dir.empty()) {
        if (char* base_raw = SDL_GetBasePath()) {
            try {
                std::string utf8(base_raw);
                std::filesystem::path exe_dir(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
                std::filesystem::current_path(exe_dir);
            } catch (...) {
            }
            SDL_free(base_raw);
        }
    }
#endif

    ch::App app;
    if (!screenshot_dir.empty()) {
        if (!app.init(1280, 720, true)) return 1;
        bool ok = app.run_screenshot_test(screenshot_dir);
        return ok ? 0 : 1;
    }

    if (!app.init(1280, 720, false)) return 1;
    app.run();
    return 0;
}
