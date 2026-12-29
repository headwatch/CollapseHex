#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${PROJECT_DIR}"

BIN_PATH="${PROJECT_DIR}/dist/collapsehex"
APPDIR="${PROJECT_DIR}/build/AppDir"
TOOLS_DIR="${PROJECT_DIR}/build/tools"
APPIMAGETOOL="${TOOLS_DIR}/appimagetool-x86_64.AppImage"
OUT_APPIMAGE="${PROJECT_DIR}/dist/CollapseHex-x86_64.AppImage"
mkdir -p "${PROJECT_DIR}/dist"

if [[ ! -x "${BIN_PATH}" ]]; then
    make -j"$(nproc)" all
fi

echo "[AppImage] Preparing ${APPDIR}..."
rm -rf "${APPDIR}"
mkdir -p "${APPDIR}/usr/bin" "${APPDIR}/usr/lib" "${APPDIR}/usr/share/fonts"

cp "${BIN_PATH}" "${APPDIR}/usr/bin/collapsehex"
chmod +x "${APPDIR}/usr/bin/collapsehex"

# Bundle fonts (prefer OpenSans, fallback to DejaVuSans)
copy_font() {
    local dst="$1"
    shift
    for cand in "$@"; do
        if [[ -f "${cand}" ]]; then
            cp "${cand}" "${dst}"
            return 0
        fi
    done
    return 1
}

copy_font "${APPDIR}/usr/share/fonts/OpenSans-Regular.ttf" \
    /usr/share/fonts/truetype/OpenSans-Regular.ttf \
    /usr/share/fonts/truetype/DejaVuSans.ttf \
    /usr/share/fonts/TTF/DejaVuSans.ttf

copy_font "${APPDIR}/usr/share/fonts/OpenSans-Bold.ttf" \
    /usr/share/fonts/truetype/OpenSans-Bold.ttf \
    /usr/share/fonts/truetype/DejaVuSans-Bold.ttf \
    /usr/share/fonts/TTF/DejaVuSans-Bold.ttf

# Bundle non-core shared libraries resolved via ldd
is_excluded_lib() {
    local name="$1"
    case "${name}" in
        linux-vdso*|ld-linux*|libc.so*|libm.so*|libdl.so*|libpthread.so*|librt.so*|libresolv.so*|\
        libstdc++.so*|libgcc_s.so*|libGL*.so*|libEGL*.so*|libOpenGL*.so*|libGLX*.so*|libGLdispatch*.so*|\
        libX11*.so*|libxcb*.so*|libXau*.so*|libXdmcp*.so*|libXext*.so*|libXrender*.so*|libXfixes*.so*|\
        libXcursor*.so*|libXi*.so*|libXrandr*.so*|libXss*.so*|libXxf86vm*.so*|libxkbcommon*.so*|\
        libdrm*.so*|libwayland*.so*|libgbm*.so*|libpulse*.so*|libasound*.so*|libdbus*.so*|\
        libudev*.so*|libz.so*|libexpat*.so*|libfontconfig*.so*|libuuid*.so*)
            return 0
            ;;
        *)
            return 1
            ;;
    esac
}

echo "[AppImage] Bundling non-system shared libraries..."
declare -A COPIED_LIBS=()
queue_lib_deps() {
    local target="$1"
    while IFS= read -r line; do
        local libpath=""
        if [[ "${line}" =~ =\>[[:space:]](/[^[:space:]]+) ]]; then
            libpath="${BASH_REMATCH[1]}"
        fi
        [[ -z "${libpath}" || ! -f "${libpath}" ]] && continue
        local base
        base="$(basename "${libpath}")"
        if is_excluded_lib "${base}"; then
            continue
        fi
        if [[ -z "${COPIED_LIBS[${base}]+x}" ]]; then
            COPIED_LIBS["${base}"]=1
            cp -L "${libpath}" "${APPDIR}/usr/lib/${base}"
            chmod 0644 "${APPDIR}/usr/lib/${base}"
            echo "  + ${base}"
            queue_lib_deps "${libpath}"
        fi
    done < <(ldd "${target}" 2>/dev/null || true)
}

queue_lib_deps "${BIN_PATH}"

# Ensure direct dependencies are present
for direct in libSDL2-2.0.so.0 libSDL2_ttf-2.0.so.0 libepoxy.so.0; do
    if [[ ! -f "${APPDIR}/usr/lib/${direct}" ]]; then
        src="$(ldd "${BIN_PATH}" | awk -v d="${direct}" '$1 == d && $2 == "=>" { print $3; exit }')"
        if [[ -n "${src}" && -f "${src}" ]]; then
            cp -L "${src}" "${APPDIR}/usr/lib/${direct}"
            chmod 0644 "${APPDIR}/usr/lib/${direct}"
            echo "  + ${direct} (direct)"
        fi
    fi
done

# Generate crisp 256x256 PNG hex icon via Python stdlib (no Pillow required)
python3 - "${APPDIR}/collapsehex.png" <<'PY'
import math, struct, sys, zlib

W = H = 256
cx = cy = 127.5
out = bytearray(W * H * 4)

def hex_sdf(px, py, r):
    # Flat-top regular hexagon SDF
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

        # Minimalist light glass background + dark graphite ring + crisp slate-blue core
        t = clamp01((px + py) / 512.0)
        r = 236 + (212 - 236) * t
        g = 244 + (228 - 244) * t
        b = 252 + (246 - 252) * t

        # Dark graphite border band
        if d_inner > -2.0:
            edge_mix = clamp01((d_inner + 2.0) / 3.0)
            r = r * (1.0 - edge_mix) + 30.0 * edge_mix
            g = g * (1.0 - edge_mix) + 36.0 * edge_mix
            b = b * (1.0 - edge_mix) + 43.0 * edge_mix

        # Inner minimalist blue hexagon
        core_mix = clamp01(1.5 - d_core)
        if core_mix > 0.0:
            cr = 37.0 + (14.0 - 37.0) * clamp01(1.0 - (dy + 46.0) / 92.0)
            cg = 99.0 + (165.0 - 99.0) * clamp01(1.0 - (dy + 46.0) / 92.0)
            cb = 235.0 + (233.0 - 235.0) * clamp01(1.0 - (dy + 46.0) / 92.0)
            r = r * (1.0 - core_mix) + cr * core_mix
            g = g * (1.0 - core_mix) + cg * core_mix
            b = b * (1.0 - core_mix) + cb * core_mix

        # Subtle crisp white top highlight stroke
        hi = clamp01(1.5 - abs(hex_sdf(dx, dy + 2.0, 94.0)))
        if dy < 0 and hi > 0.0:
            r = r * (1.0 - hi * 0.45) + 255.0 * (hi * 0.45)
            g = g * (1.0 - hi * 0.45) + 255.0 * (hi * 0.45)
            b = b * (1.0 - hi * 0.45) + 255.0 * (hi * 0.45)

        idx = (py * W + px) * 4
        out[idx]     = int(r)
        out[idx + 1] = int(g)
        out[idx + 2] = int(b)
        out[idx + 3] = int(a_outer * 255.0)

def chunk(ctype, data):
    return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", zlib.crc32(ctype + data) & 0xFFFFFFFF)

raw = bytearray()
for y in range(H):
    raw.append(0)
    raw.extend(out[y * W * 4:(y + 1) * W * 4])

png = b"\x89PNG\r\n\x1a\n"
png += chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
png += chunk(b"IEND", b"")

with open(sys.argv[1], "wb") as f:
    f.write(png)
PY
cp "${APPDIR}/collapsehex.png" "${APPDIR}/.DirIcon"

cat > "${APPDIR}/collapsehex.desktop" <<'DESKTOP'
[Desktop Entry]
Type=Application
Name=CollapseHex
Comment=Native Hexagonal Geodesic RTS Strategy
Exec=collapsehex
Icon=collapsehex
Terminal=false
Categories=Game;StrategyGame;
DESKTOP

cat > "${APPDIR}/AppRun" <<'APPRUN'
#!/usr/bin/env bash
set -e
HERE="$(dirname "$(readlink -f "$0")")"
export APPDIR="${HERE}"
export LD_LIBRARY_PATH="${HERE}/usr/lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

# Use writable data directory (preserve saves/scenarios beside AppImage or in XDG_DATA_HOME)
DATA_DIR="${XDG_DATA_HOME:-${HOME}/.local/share}/CollapseHex"
if [[ -n "${APPIMAGE:-}" ]]; then
    IMG_DIR="$(dirname "${APPIMAGE}")"
    if [[ -w "${IMG_DIR}" ]]; then
        DATA_DIR="${IMG_DIR}"
    fi
fi
mkdir -p "${DATA_DIR}/saves" "${DATA_DIR}/scenarios" "${DATA_DIR}/mods"
export COLLAPSEHEX_DATA_DIR="${DATA_DIR}"
cd "${DATA_DIR}"
exec "${HERE}/usr/bin/collapsehex" "$@"
APPRUN
chmod +x "${APPDIR}/AppRun"

mkdir -p "${TOOLS_DIR}"
if [[ ! -x "${APPIMAGETOOL}" ]]; then
    echo "[AppImage] Downloading appimagetool-x86_64.AppImage..."
    curl -fSL "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage" \
        -o "${APPIMAGETOOL}"
    chmod +x "${APPIMAGETOOL}"
fi

echo "[AppImage] Packing ${OUT_APPIMAGE}..."
rm -f "${OUT_APPIMAGE}"
ARCH=x86_64 "${APPIMAGETOOL}" --appimage-extract-and-run "${APPDIR}" "${OUT_APPIMAGE}"
chmod +x "${OUT_APPIMAGE}"
ls -lh "${OUT_APPIMAGE}"
echo "[AppImage] Done: ${OUT_APPIMAGE}"
