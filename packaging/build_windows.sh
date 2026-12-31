#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${PROJECT_DIR}"

ZIG_BIN="$(command -v zig || true)"
if [[ -z "${ZIG_BIN}" && -x "${HOME}/.local/bin/zig" ]]; then
    ZIG_BIN="${HOME}/.local/bin/zig"
fi
if [[ -z "${ZIG_BIN}" ]]; then
    echo "[Win64] ERROR: zig compiler not found in PATH or ~/.local/bin/zig" >&2
    exit 1
fi

BUILD_ROOT="${PROJECT_DIR}/build/win64"
DEPS_DIR="${BUILD_ROOT}/deps"
OBJ_DIR="${BUILD_ROOT}/obj"
DIST_PARENT="${PROJECT_DIR}/dist"
DIST_DIR="${DIST_PARENT}/CollapseHex-win64"
OUT_ZIP="${DIST_PARENT}/CollapseHex-win64.zip"
mkdir -p "${DIST_PARENT}"

SDL2_VER="2.30.11"
SDL2_TTF_VER="2.24.0"
SDL2_TAR="${DEPS_DIR}/SDL2-devel-${SDL2_VER}-mingw.tar.gz"
SDL2_TTF_TAR="${DEPS_DIR}/SDL2_ttf-devel-${SDL2_TTF_VER}-mingw.tar.gz"
SDL2_DIR="${DEPS_DIR}/sdl2"
SDL2_TTF_DIR="${DEPS_DIR}/sdl2_ttf"

mkdir -p "${DEPS_DIR}" "${OBJ_DIR}"

download_if_missing() {
    local url="$1"
    local dst="$2"
    if [[ ! -s "${dst}" ]]; then
        echo "[Win64] Downloading $(basename "${dst}")..."
        curl -fSL --retry 3 -o "${dst}.part" "${url}"
        mv "${dst}.part" "${dst}"
    fi
}

download_if_missing \
    "https://github.com/libsdl-org/SDL/releases/download/release-${SDL2_VER}/SDL2-devel-${SDL2_VER}-mingw.tar.gz" \
    "${SDL2_TAR}"
download_if_missing \
    "https://github.com/libsdl-org/SDL_ttf/releases/download/release-${SDL2_TTF_VER}/SDL2_ttf-devel-${SDL2_TTF_VER}-mingw.tar.gz" \
    "${SDL2_TTF_TAR}"

if [[ ! -d "${SDL2_DIR}/x86_64-w64-mingw32" ]]; then
    echo "[Win64] Extracting SDL2..."
    rm -rf "${SDL2_DIR}"
    mkdir -p "${SDL2_DIR}"
    tar -xzf "${SDL2_TAR}" -C "${SDL2_DIR}" --strip-components=1
fi
if [[ ! -d "${SDL2_TTF_DIR}/x86_64-w64-mingw32" ]]; then
    echo "[Win64] Extracting SDL2_ttf..."
    rm -rf "${SDL2_TTF_DIR}"
    mkdir -p "${SDL2_TTF_DIR}"
    tar -xzf "${SDL2_TTF_TAR}" -C "${SDL2_TTF_DIR}" --strip-components=1
fi

SDL2_PREFIX="${SDL2_DIR}/x86_64-w64-mingw32"
SDL2_TTF_PREFIX="${SDL2_TTF_DIR}/x86_64-w64-mingw32"

# Generate 256x256 PNG-in-ICO icon matching the AppImage minimalist hexagon
ICO_PATH="${BUILD_ROOT}/collapsehex.ico"
RC_PATH="${BUILD_ROOT}/collapsehex.rc"
RES_PATH="${BUILD_ROOT}/collapsehex.res"
python3 - "${ICO_PATH}" <<'PY'
import math, struct, sys, zlib

W = H = 256
cx = cy = 127.5
out = bytearray(W * H * 4)

def hex_sdf(px, py, r):
    x = abs(px)
    y = abs(py)
    k = (-0.866025404, 0.5, 0.577350269)
    dot = min(0.0, k[0] * x + k[1] * y)
    x -= 2.0 * dot * k[0]
    y -= 2.0 * dot * k[1]
    x -= max(-k[2] * r, min(k[2] * r, x))
    y -= r
    d = math.hypot(x, y)
    return d if y > 0 else -d

def clamp01(v):
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)

for py in range(H):
    for px in range(W):
        dx = px - cx
        dy = py - cy
        d_outer = hex_sdf(dx, dy, 102.0)
        d_inner = hex_sdf(dx, dy, 84.0)
        d_core  = hex_sdf(dx, dy, 46.0)
        a_outer = clamp01(1.5 - d_outer)
        if a_outer <= 0.001:
            continue
        t = clamp01((px + py) / 512.0)
        r = 236 + (212 - 236) * t
        g = 244 + (228 - 244) * t
        b = 252 + (246 - 252) * t
        if d_inner > -2.0:
            edge_mix = clamp01((d_inner + 2.0) / 3.0)
            r = r * (1.0 - edge_mix) + 30.0 * edge_mix
            g = g * (1.0 - edge_mix) + 36.0 * edge_mix
            b = b * (1.0 - edge_mix) + 43.0 * edge_mix
        core_mix = clamp01(1.5 - d_core)
        if core_mix > 0.0:
            cr = 37.0 + (14.0 - 37.0) * clamp01(1.0 - (dy + 46.0) / 92.0)
            cg = 99.0 + (165.0 - 99.0) * clamp01(1.0 - (dy + 46.0) / 92.0)
            cb = 235.0 + (233.0 - 235.0) * clamp01(1.0 - (dy + 46.0) / 92.0)
            r = r * (1.0 - core_mix) + cr * core_mix
            g = g * (1.0 - core_mix) + cg * core_mix
            b = b * (1.0 - core_mix) + cb * core_mix
        idx = (py * W + px) * 4
        out[idx + 0] = int(max(0, min(255, round(r))))
        out[idx + 1] = int(max(0, min(255, round(g))))
        out[idx + 2] = int(max(0, min(255, round(b))))
        out[idx + 3] = int(max(0, min(255, round(a_outer * 255.0))))

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

raw = bytearray()
stride = W * 4
for y in range(H):
    raw.append(0)
    raw.extend(out[y * stride:(y + 1) * stride])
png = (b"\x89PNG\r\n\x1a\n"
       + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
       + chunk(b"IEND", b""))

# Vista+ PNG-in-ICO header (0 means 256px)
ico_hdr = struct.pack("<HHH", 0, 1, 1)
ico_ent = struct.pack("<BBBBHHII", 0, 0, 0, 0, 1, 32, len(png), 22)
with open(sys.argv[1], "wb") as f:
    f.write(ico_hdr + ico_ent + png)
PY

RC_OBJ=""
printf 'IDI_ICON1 ICON "%s"\n' "collapsehex.ico" > "${RC_PATH}"
if "${ZIG_BIN}" rc /fo "${RES_PATH}" "${RC_PATH}" >/dev/null 2>&1 && [[ -s "${RES_PATH}" ]]; then
    RC_OBJ="${RES_PATH}"
    echo "[Win64] Compiled icon resource via zig rc"
else
    echo "[Win64] Note: zig rc skipped icon resource (continuing without embedded icon)"
fi

HEADLESS_SRCS=(
    src/core/i18n.cpp
    src/core/settings.cpp
    src/mods/json_lite.cpp
    src/mods/mod_manager.cpp
    src/mods/mod_archive.cpp
    src/mods/mod_shader_validator.cpp
    src/mods/mod_mesh.cpp
    src/map_gen/goldberg.cpp
    src/map_gen/world_gen.cpp
    src/simulation/pathfinding.cpp
    src/simulation/diplomacy.cpp
    src/simulation/logistics.cpp
    src/simulation/combat.cpp
    src/simulation/simulation.cpp
    src/simulation/save_load.cpp
    src/editor/world_editor.cpp
    src/ai/ai_controller.cpp
    src/net/lan_net.cpp
)

# Exclude linit, liolib, loslib, loadlib, and ldblib so unsafe libraries are never linked.
LUA_SRCS=(
    third_party/lua/lapi.c
    third_party/lua/lauxlib.c
    third_party/lua/lbaselib.c
    third_party/lua/lcode.c
    third_party/lua/lcorolib.c
    third_party/lua/lctype.c
    third_party/lua/ldebug.c
    third_party/lua/ldo.c
    third_party/lua/ldump.c
    third_party/lua/lfunc.c
    third_party/lua/lgc.c
    third_party/lua/llex.c
    third_party/lua/lmathlib.c
    third_party/lua/lmem.c
    third_party/lua/lobject.c
    third_party/lua/lopcodes.c
    third_party/lua/lparser.c
    third_party/lua/lstate.c
    third_party/lua/lstring.c
    third_party/lua/lstrlib.c
    third_party/lua/ltable.c
    third_party/lua/ltablib.c
    third_party/lua/ltm.c
    third_party/lua/lundump.c
    third_party/lua/lutf8lib.c
    third_party/lua/lvm.c
    third_party/lua/lzio.c
)

RENDER_SRCS=(
    src/audio/audio_mixer.cpp
    src/render/gl_loader.cpp
    src/render/gl_utils.cpp
    src/render/camera.cpp
    src/render/font.cpp
    src/render/texture_store.cpp
    src/render/world_renderer.cpp
    src/render/ui_glass.cpp
    src/render/vector_icons.cpp
    src/render/settings_ui.cpp
    src/render/editor_ui.cpp
    src/render/hud.cpp
    src/app.cpp
    src/main.cpp
)

COMMON_FLAGS=(
    -target x86_64-windows-gnu
    -std=c++20 -O2
    -Wall -Wextra -Wno-unused-parameter
    -DSDL_MAIN_HANDLED
    -Isrc
    -Ithird_party/lua
    -Ithird_party/stb
    "-I${SDL2_PREFIX}/include"
    "-I${SDL2_PREFIX}/include/SDL2"
    "-I${SDL2_TTF_PREFIX}/include"
    "-I${SDL2_TTF_PREFIX}/include/SDL2"
)

echo "[Win64] Compiling vendored Lua 5.4.7 C sources with zig cc..."
LUA_OBJS=()
NPROC="$(nproc 2>/dev/null || echo 4)"
pids=()
for src in "${LUA_SRCS[@]}"; do
    obj="${OBJ_DIR}/$(echo "${src}" | sed 's|/|_|g; s|\.c$|.o|')"
    LUA_OBJS+=("${obj}")
    ("${ZIG_BIN}" cc -target x86_64-windows-gnu -std=c99 -O2 -w -Ithird_party/lua -c "${src}" -o "${obj}") &
    pids+=("$!")
    if (( ${#pids[@]} >= NPROC )); then
        for pid in "${pids[@]}"; do wait "${pid}"; done
        pids=()
    fi
done
for pid in "${pids[@]}"; do wait "${pid}"; done

echo "[Win64] Compiling vendored stb_vorbis.c with zig cc..."
STB_VORBIS_OBJ="${OBJ_DIR}/third_party_stb_stb_vorbis.o"
"${ZIG_BIN}" cc -target x86_64-windows-gnu -std=c99 -O2 -w -c third_party/stb/stb_vorbis.c -o "${STB_VORBIS_OBJ}"

echo "[Win64] Compiling C++ sources with zig c++..."
ALL_SRCS=("${HEADLESS_SRCS[@]}" "${RENDER_SRCS[@]}" tests/test_suite.cpp)

pids=()
for src in "${ALL_SRCS[@]}"; do
    obj="${OBJ_DIR}/$(echo "${src}" | sed 's|/|_|g; s|\.cpp$|.o|')"
    if [[ "${src}" == tests/* ]]; then
        ("${ZIG_BIN}" c++ "${COMMON_FLAGS[@]}" -Wno-missing-field-initializers -c "${src}" -o "${obj}") &
    else
        ("${ZIG_BIN}" c++ "${COMMON_FLAGS[@]}" -c "${src}" -o "${obj}") &
    fi
    pids+=("$!")
    if (( ${#pids[@]} >= NPROC )); then
        for pid in "${pids[@]}"; do wait "${pid}"; done
        pids=()
    fi
done
for pid in "${pids[@]}"; do wait "${pid}"; done

HEADLESS_OBJS=()
for src in "${HEADLESS_SRCS[@]}"; do
    HEADLESS_OBJS+=("${OBJ_DIR}/$(echo "${src}" | sed 's|/|_|g; s|\.cpp$|.o|')")
done
RENDER_OBJS=()
for src in "${RENDER_SRCS[@]}"; do
    RENDER_OBJS+=("${OBJ_DIR}/$(echo "${src}" | sed 's|/|_|g; s|\.cpp$|.o|')")
done
TEST_OBJ="${OBJ_DIR}/tests_test_suite.o"

rm -rf "${DIST_DIR}"
mkdir -p "${DIST_DIR}/fonts" "${DIST_DIR}/saves" "${DIST_DIR}/scenarios" "${DIST_DIR}/mods"

EXTRA_RES=()
if [[ -n "${RC_OBJ}" ]]; then
    EXTRA_RES+=("${RC_OBJ}")
fi

echo "[Win64] Linking CollapseHex.exe..."
"${ZIG_BIN}" c++ -target x86_64-windows-gnu -std=c++20 -O2 -mwindows \
    "${HEADLESS_OBJS[@]}" "${LUA_OBJS[@]}" "${STB_VORBIS_OBJ}" "${RENDER_OBJS[@]}" "${EXTRA_RES[@]}" \
    -o "${DIST_DIR}/CollapseHex.exe" \
    "${SDL2_PREFIX}/lib/libSDL2.dll.a" "${SDL2_TTF_PREFIX}/lib/libSDL2_ttf.dll.a" \
    -lopengl32 -lws2_32 -lgdi32 -luser32 -lshell32 -lole32 -loleaut32 -limm32 -lwinmm -lversion -lsetupapi

# Keep debug symbols outside the distributable archive
if [[ -f "${DIST_DIR}/CollapseHex.pdb" ]]; then
    mv -f "${DIST_DIR}/CollapseHex.pdb" "${BUILD_ROOT}/CollapseHex.pdb"
fi

echo "[Win64] Linking test_suite.exe..."
"${ZIG_BIN}" c++ -target x86_64-windows-gnu -std=c++20 -O2 \
    "${HEADLESS_OBJS[@]}" "${LUA_OBJS[@]}" "${STB_VORBIS_OBJ}" "${TEST_OBJ}" \
    -o "${BUILD_ROOT}/test_suite.exe" \
    -lws2_32 -lshell32

# Bundle runtime DLLs from official MinGW SDL2 & SDL2_ttf packages
echo "[Win64] Copying SDL2 / SDL2_ttf DLLs..."
cp "${SDL2_PREFIX}/bin/"*.dll "${DIST_DIR}/"
cp "${SDL2_TTF_PREFIX}/bin/"*.dll "${DIST_DIR}/"

# Bundle Cyrillic-capable fonts
copy_font() {
    local dst="$1"
    shift
    for cand in "$@"; do
        if [[ -f "${cand}" ]]; then
            cp "${cand}" "${dst}"
            return 0
        fi
    done
    echo "[Win64] ERROR: no suitable TTF font found for ${dst}" >&2
    return 1
}

copy_font "${DIST_DIR}/fonts/OpenSans-Regular.ttf" \
    "${PROJECT_DIR}/build/AppDir/usr/share/fonts/OpenSans-Regular.ttf" \
    /usr/share/fonts/truetype/OpenSans-Regular.ttf \
    /usr/share/fonts/truetype/DejaVuSans.ttf \
    /usr/share/fonts/TTF/DejaVuSans.ttf

copy_font "${DIST_DIR}/fonts/OpenSans-Bold.ttf" \
    "${PROJECT_DIR}/build/AppDir/usr/share/fonts/OpenSans-Bold.ttf" \
    /usr/share/fonts/truetype/OpenSans-Bold.ttf \
    /usr/share/fonts/truetype/DejaVuSans-Bold.ttf \
    /usr/share/fonts/TTF/DejaVuSans-Bold.ttf

cat > "${DIST_DIR}/README.txt" <<'TXT'
CollapseHex - Windows x86_64 (Portable Build)
=============================================

Quick Start:
1. Extract the entire CollapseHex-win64 folder to a writable location.
2. Run CollapseHex.exe.

Requirements:
- Windows 10 / 11 (or Windows 7 SP1+, 64-bit)
- GPU driver with OpenGL 3.3 Core support

User Data Directories (configurable inside Settings -> Paths):
- saves\      Session saves (.collex, schema v11)
- scenarios\  Custom worlds & scenarios (.collexmap)
- mods\       Optional mods (subfolders containing mod.json + Lua 5.4 / WAV)
- settings.cfg Application configuration (language, audio, graphics, paths)

Keyboard Hotkeys:
- Space / P   Pause or resume simulation
- - / + or [ / ]  Decrease / increase speed (1x..16x, no wraparound)
- 1..5        Jump directly to 1x, 2x, 4x, 8x, 16x speed
- F1 / I      Statistics & graphs
- F2          Diplomacy
- F3          Save / Menu
- F4          Session Rules
- F5          Quick Save (quicksave.collex)
- F10         Game Settings
- V           Toggle 3D globe / 2D flat map
- H / Home    Focus home capital
- B           Inspect hex buildings under selected division
- G           Merge selected divisions
- Tab         Division composition menu (2+ selected)
- Delete      Demolish building in selected slot (press twice)

LAN Multiplayer:
- Default TCP port: 27450 (customizable per room, optional password)
- UDP LAN discovery port: 27451 (broadcasts to LAN and 10.99.255.255)
- Allow CollapseHex.exe on private networks when prompted by Windows Firewall.

Audio:
- The built-in SDL2 audio mixer is intentionally silent (no procedural SFX).
  Install mods containing .wav audio cues to enable sound effects.

License:
- CollapseHex is licensed under the GNU General Public License v3.0 (GPL-3.0).
TXT

# Inspect PE import table of CollapseHex.exe for unexpected non-system DLLs
echo "[Win64] Inspecting PE imports of CollapseHex.exe..."
python3 - "${DIST_DIR}/CollapseHex.exe" <<'PY'
import struct, sys

data = open(sys.argv[1], "rb").read()
pe_off = struct.unpack_from("<I", data, 0x3C)[0]
assert data[pe_off:pe_off+4] == b"PE\x00\x00", "Invalid PE signature"
num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
opt_sz = struct.unpack_from("<H", data, pe_off + 20)[0]
opt_off = pe_off + 24
magic = struct.unpack_from("<H", data, opt_off)[0]
assert magic == 0x20B, f"Expected PE32+, got 0x{magic:x}"
# Import directory is DataDirectory[1] at opt_off + 112 + 8
imp_rva, imp_sz = struct.unpack_from("<II", data, opt_off + 112 + 8)
sec_off = opt_off + opt_sz
sections = []
for i in range(num_sec):
    o = sec_off + i * 40
    vsz, va, rsz, raw = struct.unpack_from("<IIII", data, o + 8)
    sections.append((va, max(vsz, rsz), raw))

def rva_to_off(rva):
    for va, sz, raw in sections:
        if va <= rva < va + sz:
            return raw + (rva - va)
    return None

def read_cstr(off):
    end = data.index(b"\x00", off)
    return data[off:end].decode("ascii", errors="replace")

dlls = []
cur = rva_to_off(imp_rva)
while cur is not None:
    orig, ts, fwd, name_rva, ft = struct.unpack_from("<IIIII", data, cur)
    if orig == 0 and name_rva == 0 and ft == 0:
        break
    no = rva_to_off(name_rva)
    if no is not None:
        dlls.append(read_cstr(no))
    cur += 20

print("  Imports:", ", ".join(dlls))
bad = [d for d in dlls if d.lower() in {"libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll", "libc++.dll", "libunwind.dll"}]
if bad:
    print("  ERROR: Unexpected MinGW/LLVM runtime DLL dependency:", bad, file=sys.stderr)
    sys.exit(1)
PY

echo "[Win64] Creating ${OUT_ZIP}..."
rm -f "${OUT_ZIP}"
python3 - "${DIST_PARENT}" "${OUT_ZIP}" <<'PY'
import os, sys, zipfile

root = sys.argv[1]
target_dir = os.path.join(root, "CollapseHex-win64")
out_zip = sys.argv[2]

with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
    for dirpath, dirnames, filenames in os.walk(target_dir):
        dirnames.sort()
        filenames.sort()
        rel_dir = os.path.relpath(dirpath, root)
        if not filenames and not dirnames:
            zf.writestr(rel_dir.replace(os.sep, "/") + "/", b"")
        for fn in filenames:
            full = os.path.join(dirpath, fn)
            arc = os.path.relpath(full, root).replace(os.sep, "/")
            zf.write(full, arc)
print(f"  Packaged {out_zip} ({os.path.getsize(out_zip) / (1024*1024):.2f} MB)")
PY

echo "[Win64] Done!"
ls -lh "${DIST_DIR}" "${OUT_ZIP}"
