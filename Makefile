CXX := g++
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -MMD -MP -Isrc -Ithird_party/stb

SDL_CFLAGS := $(shell pkg-config --cflags sdl2 SDL2_ttf epoxy gl)
SDL_LIBS := $(shell pkg-config --libs sdl2 SDL2_ttf epoxy gl) -lpthread

BUILD_DIR := build
DIST_DIR := dist

HEADLESS_SRCS := \
	src/core/i18n.cpp \
	src/core/settings.cpp \
	src/mods/json_lite.cpp \
	src/mods/mod_manager.cpp \
	src/mods/mod_archive.cpp \
	src/mods/mod_shader_validator.cpp \
	src/mods/mod_mesh.cpp \
	src/map_gen/goldberg.cpp \
	src/map_gen/world_gen.cpp \
	src/simulation/pathfinding.cpp \
	src/simulation/diplomacy.cpp \
	src/simulation/logistics.cpp \
	src/simulation/combat.cpp \
	src/simulation/simulation.cpp \
	src/simulation/save_load.cpp \
	src/editor/world_editor.cpp \
	src/ai/ai_controller.cpp \
	src/net/lan_net.cpp

# Exclude linit, liolib, loslib, loadlib, and ldblib so unsafe libraries are never linked.
LUA_SRCS := \
	third_party/lua/lapi.c \
	third_party/lua/lauxlib.c \
	third_party/lua/lbaselib.c \
	third_party/lua/lcode.c \
	third_party/lua/lcorolib.c \
	third_party/lua/lctype.c \
	third_party/lua/ldebug.c \
	third_party/lua/ldo.c \
	third_party/lua/ldump.c \
	third_party/lua/lfunc.c \
	third_party/lua/lgc.c \
	third_party/lua/llex.c \
	third_party/lua/lmathlib.c \
	third_party/lua/lmem.c \
	third_party/lua/lobject.c \
	third_party/lua/lopcodes.c \
	third_party/lua/lparser.c \
	third_party/lua/lstate.c \
	third_party/lua/lstring.c \
	third_party/lua/lstrlib.c \
	third_party/lua/ltable.c \
	third_party/lua/ltablib.c \
	third_party/lua/ltm.c \
	third_party/lua/lundump.c \
	third_party/lua/lutf8lib.c \
	third_party/lua/lvm.c \
	third_party/lua/lzio.c

RENDER_SRCS := \
	src/audio/audio_mixer.cpp \
	src/render/gl_loader.cpp \
	src/render/gl_utils.cpp \
	src/render/camera.cpp \
	src/render/font.cpp \
	src/render/texture_store.cpp \
	src/render/world_renderer.cpp \
	src/render/ui_glass.cpp \
	src/render/vector_icons.cpp \
	src/render/settings_ui.cpp \
	src/render/editor_ui.cpp \
	src/render/hud.cpp \
	src/app.cpp \
	src/main.cpp

HEADLESS_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/headless/%.o,$(HEADLESS_SRCS))
LUA_OBJS := $(patsubst third_party/lua/%.c,$(BUILD_DIR)/lua/%.o,$(LUA_SRCS))
STB_VORBIS_OBJ := $(BUILD_DIR)/stb/stb_vorbis.o
RENDER_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/render/%.o,$(RENDER_SRCS))
TEST_OBJ := $(BUILD_DIR)/tests/test_suite.o

APP_BIN := $(DIST_DIR)/collapsehex
TEST_BIN := $(BUILD_DIR)/test_suite

.PHONY: all run test clean appimage windows dist

all: $(APP_BIN)

dist: all appimage windows

test: $(TEST_BIN)

run: $(APP_BIN)
	./$(APP_BIN)

$(APP_BIN): $(HEADLESS_OBJS) $(LUA_OBJS) $(STB_VORBIS_OBJ) $(RENDER_OBJS)
	@mkdir -p $(dir $@)
	$(CXX) $^ -o $@ $(SDL_LIBS)

$(TEST_BIN): $(HEADLESS_OBJS) $(LUA_OBJS) $(STB_VORBIS_OBJ) $(TEST_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $^ -o $@ -lpthread

$(BUILD_DIR)/headless/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -Ithird_party/lua -c $< -o $@

$(BUILD_DIR)/lua/%.o: third_party/lua/%.c
	@mkdir -p $(dir $@)
	gcc -std=c99 -O2 -w -c $< -o $@

$(STB_VORBIS_OBJ): third_party/stb/stb_vorbis.c
	@mkdir -p $(dir $@)
	gcc -std=c99 -O2 -w -c $< -o $@

$(BUILD_DIR)/render/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -Ithird_party/lua -c $< -o $@

$(BUILD_DIR)/tests/test_suite.o: tests/test_suite.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -Ithird_party/lua -c $< -o $@

appimage: $(APP_BIN)
	chmod +x packaging/build_appimage.sh && bash packaging/build_appimage.sh

windows:
	chmod +x packaging/build_windows.sh && bash packaging/build_windows.sh

clean:
	rm -rf $(BUILD_DIR) $(DIST_DIR)

DEPS := $(HEADLESS_OBJS:.o=.d) $(RENDER_OBJS:.o=.d) $(TEST_OBJ:.o=.d)
-include $(DEPS)
