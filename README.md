# CollapseHex

**CollapseHex** is a native desktop real-time strategy (RTS) game played on a procedural geodesic hexagonal planet (Goldberg polyhedron with 12 mathematically required pentagons) that seamlessly morphs between a 3D orbital globe and a flat 2D tactical map.

Built in **C++20 / OpenGL 3.3 Core / SDL2 / SDL2_ttf** with zero web views, zero external engine dependencies, a portable Linux `.AppImage` and Windows x86_64 `.zip` distribution, authoritative LAN multiplayer tuned for virtual LAN meshes, a full World & Scenario Editor, and a declarative + **sandboxed Lua 5.4.7** modding engine.

---

## Table of Contents

1. [Architecture & Modules](#architecture--modules)
2. [World Geometry & 3D <-> 2D Projection](#world-geometry--3d---2d-projection)
3. [Economy, Supply Zones & Logistics](#economy-supply-zones--logistics)
4. [Buildings & Exact Balance Reference](#buildings--exact-balance-reference)
5. [Units, Combat, Anti-Doomstack & Capture](#units-combat-anti-doomstack--capture)
6. [Diplomacy & Reputation](#diplomacy--reputation)
7. [Controls (Hearts of Iron Style)](#controls-hearts-of-iron-style)
8. [Session Settings & Mechanics Toggles](#session-settings--mechanics-toggles)
9. [World & Scenario Editor](#world--scenario-editor)
10. [Game Settings, Localization & Paths](#game-settings-localization--paths)
11. [LAN Multiplayer & Security](#lan-multiplayer--security)
12. [Modding Guide & Sandboxed Lua 5.4 API](#modding-guide--sandboxed-lua-54-api)
13. [Audio Engine](#audio-engine)
14. [Building, Packaging & Testing](#building-packaging--testing)
15. [License](#license)

---

## Architecture & Modules

The codebase is separated into headless simulation/logic modules (`HEADLESS_SRCS`, linkable without SDL2 or OpenGL for automated testing) and native rendering/audio/UI modules (`RENDER_SRCS`):

| Module | Directory | Responsibility |
|---|---|---|
| Core | `src/core/` | Math, vectors, spherical SLERP, binary serialization (`CRC32`), pure-C++ SHA-256 (`crypto.hpp`), EN/RU localization (`i18n`), persistent `settings.cfg` & portable data-root resolver (`settings`). |
| Map Generation | `src/map_gen/` | Goldberg geodesic mesh subdivision (`goldberg`), 3D fBM procedural biomes, coasts, deposits, balanced starting territories (`world_gen`). |
| Simulation | `src/simulation/` | `GameState`, `Simulation` authoritative command processor & fixed substep engine, A* land/water/air pathfinding, connected-component supply zones & logistics, contribution-based capture, combat/AA/nukes, diplomacy/territory transfers & allied resource support, `.collex` / `.collexmap` schema v11 persistence. |
| AI | `src/ai/` | Interval-based strategic AI with 4 difficulty tiers (`Easy`, `Medium`, `Hard`, `Insane`), explicit `ControllerType::Human` vs `AI` isolation, anti-doomstack splitting, coordinated air/sea invasions, diplomacy evaluation, nuke discipline. |
| Editor | `src/editor/` | Non-simulated world/scenario editing with 50-step Undo/Redo stack, BFS radius brush, connected-area flood fill, eyedropper, deposits, nations, buildings, units, diplomacy matrix, validation. |
| Networking | `src/net/` | Cross-platform POSIX / Winsock2 non-blocking TCP + UDP discovery, custom host port & SHA-256 room password, sparse dynamic state snapshots, backpressure coalescing, RTT ping/pong, mid-game join, opt-in chunked mod transfer. |
| Modding | `src/mods/` | Strict recursive-descent JSON parser (`json_lite`), `ModManager`, asset/manifest validator, atomic bundle staging, vendored ISO C Lua 5.4.7 VM (`third_party/lua/`). |
| Audio | `src/audio/` | Native SDL2 Audio float32 stereo WAV mixer (`44100 Hz`, 16 voices). Intentionally silent by default (no built-in procedural SFX); mods supply `.wav` cues. |
| Rendering & UI | `src/render/` | OpenGL 3.3 Core loader (`libepoxy` on Linux, native `wglGetProcAddress` on Windows), geodesic + morphed 2D shader renderer, 3D building miniatures, two-pass blurred Liquid Glass HUD, monochrome SDF vector icons, Game Settings & Mod Warning modals, World Editor UI. |
| Entry | `src/app.*`, `src/main.cpp` | Window lifecycle, HoI input routing, camera rig, network pump, mod/audio integration, headless `--screenshot-test` harness. |

---

## World Geometry & 3D <-> 2D Projection

- **Goldberg Polyhedron:** Generated from an icosahedron subdivided at frequency `n`, producing `10 * n^2 + 2` tiles (exact 12 pentagons integrated seamlessly into the adjacency graph).
- **Planet Size Presets:**

| Preset | Frequency `n` | Tile Count |
|---|---|---|
| Compact | `6` | `362` |
| Standard | `8` | `642` |
| Large | `10` | `1002` |
| Huge | `12` | `1442` |
| Colossal | `17` | `2892` |

- **Seamless Morph:** A smooth vertex interpolation parameter drives the transition between a 3D orbital globe (trackball/local-basis camera clamped against zenith/nadir flip) and a flat 2D tactical map. Screen-space `WASD`/Arrow panning and MMB dragging always match screen axes regardless of globe orientation.
- **Terrain & Elevation Bases:** `Ocean/Water`, `Plains`, `Highlands/Mountains`, coastal flags, and deposit richness multipliers (`Poor 0.55x`, `Normal 1.00x`, `Rich 1.65x`, `Super Rich 2.50x`). Raised hexes (`Plains` and `Highlands`) render solid shaded vertical cliff skirts extending down to sea level in each tile's own dynamic color so oblique 3D and 2D views show zero gaps between elevation tiers.

---

## Economy, Supply Zones & Logistics

- **Three Resources:**
  1. **Raw Ore (hidden intermediate):** Extracted by Mines (`Highlands` produce over 3x more than `Plains`), multiplied by deposit richness and economy modifiers. Converted into Metal by Factories.
  2. **Metal:** Primary construction and unit production currency.
  3. **Energy:** Powers buildings, armies, air/naval upkeep, air sorties, supply drops, warhead assembly, and nuclear launches. Stored per supply zone up to `energy_cap`.
- **Disconnected Supply Zones:** Every nation is partitioned into connected land components each time ownership changes. Isolated regions (separated by water, neutrals, or enemies) maintain separate local Metal and Energy pools. The top HUD bar explicitly labels **Global** totals, while clicking a territory highlights **Region `#id`** pools in the bottom dock.
- **Energy Deficit:** When zone energy drops to `~0` with negative net flow, efficiency scales down toward `raw_eff = clamp(prod / upkeep, 0.15, 1.0)` modulated by `energy_deficit_penalty_mult` (floor `0.10`). Low efficiency slows construction, refining, production, and warhead assembly.
- **Air & Sea Logistics:**
  - Operational **Airports** with `CargoPlane` units form air bridges across isolated zones (up to 30 hexes) or perform manual airdrops (`35M / 40E` to non-airport land, `95M / 110E` to another region's Airport, `14s` cooldown, `18E` sortie cost).
  - Operational **Seaports** with `CargoShip` units navigate **strictly over Water hexes** between coastal regions carrying `120M / 120E` per trip, and can perform manual coastal supply drops (`55M / 60E`, `12s` cooldown, `14E` energy cost).
  - When a land corridor is restored, regional pools automatically merge and idle transports re-task to other enclaves.

---

## Buildings & Exact Balance Reference

Each land hex provides **3 building slots**. Placing a building auto-selects the first free slot if the selected slot is occupied. Demolishing a building refunds **40%** of its effective Metal cost, cancels slot queues, and rebases Airports/Seaports units inside the same zone (or safely disbands if no slot remains).

Base simulation clock: `kBaseSimRate = 0.25` simulated seconds per wall-clock second at `1x`. Speed steps: **`1x`, `2x`, `4x`, `8x`, `16x`**.

| Building | Base Metal | Build Time | Energy Upkeep | Notes |
|---|---|---|---|---|
| **Mine** | `48` | `4.5s` | `1.8/s` | Raw ore: `1.9/s` Plains, `6.0/s` Highlands (x deposit x economy). |
| **Factory** | `72` | `5.5s` | `3.6/s` | Refines `4.8/s` Raw Ore into Metal (x economy). |
| **Reactor** | `65` | `4.8s` | `0.0/s` | Produces `+16.0/s` Energy, `+150` Energy Cap. |
| **Military Factory** | `125` | `7.0s` | `4.8/s` | Trains Heavy Divisions (`10` units, `92M`, `10.5s`). |
| **Barracks** | `68` | `5.0s` | `2.2/s` | Trains Light Divisions (`16` units, `42M`, `7.0s`). |
| **Wall** | `55` | `4.8s` | `0.8/s` | Slows **ALL** armies (`0.52x` speed) & adds `+1.25x` enemy capture time. |
| **Airport** | `145` | `8.0s` | `4.5/s` | Capacity `5` aircraft. Builds Fighter, Cargo, Transport planes. |
| **Seaport** *(coastal)* | `135` | `7.5s` | `4.0/s` | Capacity `5` ships. Ships strictly spawn & move on Water hexes. |
| **Missile Silo** | `580` | `18.0s` | `14.0/s` | Assembles (`440M`, `38s`, `+7.5E/s`) & launches nukes (`215E`, `55s` CD). |
| **Anti-Air** | `105` | `6.0s` | `3.8/s` | Radius `2` hexes, `2.0s` CD. Intercept: `55%` air, `22%` nuke. |

Up to **6 custom mod buildings** (`Custom1..Custom6`) can be registered by active mods alongside the 10 vanilla buildings.

### Unit Costs & Upkeep

| Unit | Metal Cost | Energy Upkeep | Notes |
|---|---|---|---|
| Light Division (`16` units) | `42` | `0.095/s` per unit | Move energy `0.11` / unit; effective size `1.0`. |
| Heavy Division (`10` units) | `92` | `0.24/s` per unit | Move energy `0.26` / unit; effective size `2.0`. |
| Fighter-Bomber | `105` | `3.2/s` | Sortie `24E`, angular speed `0.72 rad/s`. |
| Cargo Plane | `82` | `2.5/s` | Angular speed `0.50 rad/s`; air bridge & airdrop. |
| Transport Plane | `98` | `2.8/s` | Angular speed `0.55 rad/s`; boards division **on** exact Airport hex. |
| Warship (`140 HP`) | `125` | `2.8/s` | Water-only; auto-engages enemy ships & bombards coasts. |
| Cargo Ship (`75 HP`) | `92` | `1.8/s` | Water-only; real sea-lane freighter (`120M/120E`) & coastal drop. |
| Transport Ship (`75 HP`) | `112` | `2.2/s` | Water-only; amphibious embark/disembark across adjacent coastal hex. |

Flight travel rates scale by great-circle arc length so longer flights take proportionally longer:
```text
progress_rate = angular_speed_rad_s / (max(0.06, arc_rad) * clamp(duration_mult, 0.25, 3.0))
```

---

## Units, Combat, Anti-Doomstack & Capture

- **Soft Stack Cap:** `kSoftStackCap = 60` effective size (`light + 2 * heavy`). Above cap, stacks suffer diminishing attack returns, elevated defense vulnerability, and superlinear movement energy cost (all scaled by `doomstack_penalty_mult`):
  - Attack efficiency: `60 * (size / 60)^0.35` (blended by `doomstack_penalty_mult`)
  - Defense vulnerability: `1 + 0.55 * pm * ((size - 60) / 60)^0.85`
  - Move energy multiplier: `1 + ((size / 60)^1.65 - 1) * pm`
- **Encirclement (Pockets):** Any division whose hex has zero friendly neighbors is flagged encircled (unless disabled in Session Settings).
- **Capture & Stabilization:** Base primary capture duration is `9.5s` (`0.70x` on neutral land), scaled by Walls and capture power. When two or more non-hostile nations capture the same hex simultaneously or sequentially, accumulated capture contributions are tracked proportionally to each faction's effective capture power (`capture_contributions`, persisted in `.collex` v10); ownership goes to the highest contributor. Hostile capturers push back prior enemy progress first. After hitting 100%, ownership flips and a stabilization cooldown (`12.0s * stabilization_cd_mult`) prevents building while planned waypoint queues advance automatically to the next hex.
- **Nuclear Strike Curve:** Central hex destroys 100% of buildings, applies stabilization & scorch (`35s`), and uses an exponential survival curve where very large groupings retain a tiny remnant (`surv_prob = 1 - exp(-N/60)`). Neighbor hexes take `45%` probabilistic building destruction and `32%..56%` surviving unit fraction. Nuclear strikes heavily penalize global infamy and relations.

---

## Diplomacy & Reputation

Open via **`F2`** or the bottom dock **Diplomacy** button.

- **Statuses:** `Ally` (shared pass, joint war, safe AA), `Neutral`, `War`.
- **Treaties & Actions:** One-way or mutual **Military Access**, **Non-Aggression Pact** (default `480s`, anti-spam renewal window `90s`, cooldown `45s`), **Peace Treaty**, **Tribute** (opinion bonus capped at `+25`), **Alliance / Call to Arms**, **Ultimatums**, **Territorial Diplomacy** (`Offer Land`, `Request Land`, `Demand Land!`), and **Allied Division Resource Support** (`Supply Ally Troops: ON/OFF`).
- **Territorial Diplomacy & Allied Supply:** Selecting any territorial action opens an interactive map-selection toolbar (LMB click/drag to select hexes, RMB click/drag to deselect, hover incoming proposal cards to preview hexes or click `Map` to focus). Receivers can freely accept or decline offered territory without war; declining a territorial ultimatum triggers war. AI factions are deliberately conservative and refuse most land requests and ultimatums unless overwhelmingly outmatched. When an ally enables **Supply Ally Troops**, allied divisions standing on that host's land draw upkeep and movement energy from the host's local supply zone and avoid encirclement penalties.
- **Pre-Start Saved Match Map:** In the Lobby right panel (`Saved Match` tab) or `.collex` modal (`As Map`), any previously started `.collex` save can be loaded as a pre-start map without wiping buildings, armies, diplomacy, or clock. Eliminated nations are marked `[Eliminated]` and skipped by host/client seat assignment, and LAN clients receive `S2C_LobbyWorldData` while staying in the lobby until match start.
- **Reputation Breakdown:** Dynamic target relation derived from treaties, shared enemies, border friction, global infamy/threat (wars & nukes), trust, tribute, and grievances.
- **Live Sync:** All treaties, proposals, and relation shifts synchronize over LAN and persist in `.collex` saves.

---

## Controls (Hearts of Iron Style)

| Action | Input |
|---|---|
| Select division / ship / hex | **LMB** |
| Multi-select box / additive | **LMB + drag** or **Shift + LMB** |
| Select all same-type units on screen | **Double LMB** |
| Move / Attack / Fleet course (clear queue) | **RMB** on target hex |
| Offensive planned waypoint chain | **Shift + RMB** (click or drag across hexes) |
| Draw frontline spread (BAR style) | **Alt + RMB drag** |
| Quick rally-merge to target | **Ctrl + RMB** |
| Composition menu (merge/split/equalize) | **TAB** |
| Demolish selected building slot | **Delete** (or inline trash icon + confirm) |
| Statistics & graphs | **F1** or **I** |
| Diplomacy modal | **F2** |
| Save / Menu modal | **F3** |
| Session Rules modal | **F4** |
| Quick Save (`quicksave.collex`) | **F5** |
| Game Settings modal | **F10** |
| Toggle 3D globe / 2D flat map | **V** |
| Focus home capital | **H** or **Home** |
| Inspect hex buildings under division | **B** |
| Quick merge selected divisions | **G** |
| Camera pan / rotate | **MMB + drag** or **WASD / Arrow keys** |
| Zoom & 3D <-> 2D morph | **Mouse wheel** |
| Pause / Resume | **Space** or **P** |
| Step simulation speed (no wraparound) | **`-` / `[`** and **`+` / `=` / `]`** (or HUD `[-]` `[Nx]` `[+]`) |
| Direct speed `1x / 2x / 4x / 8x / 16x` | **`1`–`5`** (Playing mode) |
| Editor tabs (`1`–`6`) / brush radius / Save | **`1`–`6`**, **`[` / `]`**, **`Ctrl+S`**, **`V`** |
| Text input editing (all fields) | **Ctrl+A / C / X / V** (layout-independent), **Ctrl+Ins / Shift+Ins / Shift+Del**, **Left / Right / Home / End**, **Ctrl+Left/Right** (word jump), **Shift+Select**, double/triple click |
| Territory selection mode | **LMB click/drag** select area, **RMB click/drag** deselect, **Add/Remove**, **Clear**, **Send**, **Esc** cancel |
| Cancel / Deselect / Pause menu | **Esc** |

---

## Session Settings & Mechanics Toggles

Accessible from the Lobby (host/singleplayer editable, client read-only) via **Session Rules**. Organized into 3 tabs plus **Reset to Defaults**:

1. **Balance & Timers:** Economy output, build cost multiplier, capture speed, wall defense/slow, stabilization CD, doomstack penalty, energy deficit penalty, air/missile flight time, air/missile cooldown, AI pace, NAP duration (`60..900s`), match time limit (`None / 15m / 30m / 45m / 60m / 90m`), and LAN mid-game join toggle.
2. **Buildings:** Toggle construction of each of the 10 vanilla buildings independently (including `MissileSilo`).
3. **Units & Mechanics:** 12 independent toggles decoupled from building availability:
   - Light Divisions, Heavy Divisions
   - Fighters, Cargo Planes, Transport Planes
   - Warships, Cargo Ships, Transport Ships
   - **Nuclear Launch** (allows building silos for deterrence/scenarios while disabling launch)
   - Supply Drops (air & naval)
   - Diplomacy Actions
   - Encirclement (pockets)

---

## World & Scenario Editor

Accessible from the main Lobby via **World Editor**. Simulation is strictly frozen while editing; 3D globe/2D map navigation and building miniatures remain live.

- **6 Tabs:** `Generator` (1st tab: planet size including `Colossal 2892`, nations `0..max`, water `0%–100%`, highlands `0%–100%`, neutral land `0%–100%`, continent scale, polar ocean bias, deposit richness bias, localized economy richness, seed, starter kit toggle, blank templates), `Terrain` (biome brush, deposits), `Nations`, `Buildings`, `Units` (Land / Sea / Air), `Diplomacy` (matrix & world rules).
- **Bottom Quick-Palette:** Direct brush buttons (**`Water`**, **`Plains`**, **`Hills`**, **`Neutral`**, and active **Nation** swatch) accessible from *any* tab without switching tabs or using the Eyedropper.
- **Tools:** Brush (`1`, `R1`, `R2`, `R3`), connected Flood Fill, Eyedropper (`Alt+LMB`), 50-step Undo/Redo (`Ctrl+Z` / `Ctrl+Y`), Test Play (preserves editor draft on return), `.collexmap` save/load with configurable `scenarios/` directory, and `.collex` import.

---

## Game Settings, Localization & Paths

Click **Settings** in the Lobby or Pause/Save modal (`settings.cfg` inside the portable data root):

- **General & Graphics:** Live language switch (**English default**, **Russian**), borderless fullscreen, VSync, 3D building miniatures toggle, HUD glass opacity, camera pan/zoom speeds, default LAN TCP port.
- **Audio:** Master volume, SFX/Mod cues volume, mute toggle.
- **Paths:** Editable directories for `saves/` (`.collex`), `scenarios/` (`.collexmap`), and `mods/` (also editable inline inside Save/Load and Editor Save/Load modals).
- **Mods:** Lists discovered mods with Enable/Disable toggles, version, author, size, capability badges, truncated SHA-256 fingerprint, error output, and **Rescan & Reload**.

**Portable Data Root Resolution Order:**
1. `COLLAPSEHEX_DATA_DIR` environment variable (set automatically by `AppRun` in `.AppImage`).
2. Directory beside the executable / `.AppImage` if writable.
3. `${XDG_DATA_HOME:-~/.local/share}/CollapseHex` (Linux) or `%APPDATA%\CollapseHex` (Windows).

---

## LAN Multiplayer & Security

- **Custom Port & Password:** Hosts choose any TCP port (`1024..65535`, default `27450`) and an optional room password (hashed with SHA-256 using domain tag `CHEX_PW:` and verified in constant time). UDP discovery stays on port `27451` and tags password-protected rooms with **`[Locked]`**.
- **Virtual LAN Tuning:** Automatically prefers `10.99.x.y` interfaces, broadcasts discovery beacons to `255.255.255.255`, `10.99.255.255`, and loopback, uses sparse dynamic snapshots, TCP backpressure coalescing (`48 KB` threshold / `16 KB` resume), non-blocking `8s` connect timeout, `18s` idle timeout, `2s` RTT ping/pong, and configurable mid-game join.
- **Strict Controller Isolation:** Each nation explicitly tracks `ControllerType::Human` (`controller_peer_id`) vs `AI`. The AI controller strictly skips every human-occupied nation.
- **Opt-In Mod Sync (No Auto-Installer):** On `C2S_Hello`, the client sends its local `(mod_id, sha256)` pairs. If the host has active mods that are missing or mismatched, the host pauses the join (`awaiting_mods`) and sends `S2C_ModManifestList`. The client displays an amber **Security Warning Modal** listing each mod's name, version, author, size, capability badges, and SHA-256 digest. **Nothing is downloaded or installed unless the player explicitly clicks `Download & Install`.** Bundles stream in `32 KB` TCP chunks, pass full path/extension/size/SHA-256 checks in memory, and commit atomically into `mods_dir/<id>/`.

---

## Modding Guide & Sandboxed Lua 5.4 API

Place each mod in its own subfolder inside your `mods/` directory containing a `mod.json` manifest:

```json
{
  "id": "solar_expansion",
  "name": "Solar Expansion",
  "version": "1.0.0",
  "author": "AuthorName",
  "description": "Adds a Solar Relay building, beam VFX, WAV cues, and Lua hooks.",
  "entry_script": "main.lua",
  "buildings": [
    {
      "id": "solar_relay",
      "name": "Solar Relay",
      "short_code": "SR",
      "description": "Generates +12 Energy/s",
      "metal_cost": 80,
      "build_time": 5.0,
      "energy_upkeep": 0.0,
      "energy_prod": 12.0,
      "color": "#0d9488",
      "shape": "spire"
    }
  ],
  "effects": [
    {
      "id": "pulse_ring",
      "color": "#38bdf8",
      "radius": 0.10,
      "duration": 1.1,
      "ring": true,
      "beam": false
    }
  ],
  "sounds": {
    "build_complete": "sfx/build.wav",
    "capture": "sfx/capture.wav"
  },
  "ui": {
    "accent": "#0d9488",
    "menu_banner": "Solar Expansion Active",
    "window_title_suffix": "[Solar]"
  },
  "planets": [
    {
      "id": "archipelago_solar",
      "name": "Solar Archipelago",
      "description": "High-water planet preset",
      "freq_n": 8,
      "num_nations": 6,
      "water_fraction": 0.62,
      "highland_fraction": 0.22,
      "neutral_fraction": 0.45,
      "economy_richness": 1
    }
  ],
  "network": {
    "default_port": 27450,
    "allow_midgame_join": true,
    "snapshot_hz": 10
  }
}
```

Use `"override": "mine"` (or `factory`, `reactor`, `militaryfactory`, `barracks`, `wall`, `airport`, `seaport`, `missilesilo`, `antiair`) on a building entry to modify a vanilla building's cost, build time, upkeep, or output rates.

### Mod Security Sandbox
- **ID & Path Rules:** Mod IDs match `[a-zA-Z0-9_-]{1,48}`. No absolute paths, `..`, drive letters, backslashes, control characters, or symlinks.
- **Extension Whitelist:** `.json`, `.lua`, `.wav`, `.txt`, `.md` only.
- **Hard Caps:** Max `64` files, `8 MB` per file, `16 MB` total per mod. Deterministic SHA-256 over sorted `(rel_path + '\0' + bytes)`.
- **Lua 5.4.7 Sandbox:** Vendored ISO C runtime built **without** `linit.c`, `liolib.c`, `loslib.c`, `loadlib.c`, or `ldblib.c` (and no `LUA_USE_DLOPEN` / `LUA_DL_DLL`). Globals `dofile`, `loadfile`, `load`, `collectgarbage`, `require`, `package`, `io`, `os`, and `debug` are unavailable. Custom `lua_Alloc` enforces an **8 MB hard memory cap**, and a `LUA_MASKCOUNT` hook aborts runaway scripts at **200,000 instructions**.

### Lua Lifecycle Hooks
- `on_load()`
- `on_match_start()`
- `on_tick(dt)` *(called every `0.5s` simulated time)*
- `on_building_complete(tile_id, slot_idx, building_type)`
- `on_tile_captured(tile_id, new_owner, old_owner)`
- `on_nuke_detonate(target_tile, attacker_id)`
- `on_war_declared(nation_a, nation_b)`

### Lua `ch.*` API
- Read: `ch.sim_time()`, `ch.tile_count()`, `ch.nation_count()`, `ch.get_nation(id)`, `ch.get_tile(id)`, `ch.are_at_war(a, b)`
- Visuals / Audio: `ch.play_sound(cue)`, `ch.spawn_effect(effect_id, tile_id)`, `ch.spawn_beam(effect_id, from_tile, to_tile)`, `ch.toast(text)`, `ch.push_history(text, nation_id?)`, `ch.set_menu_banner(text)`
- Economy: `ch.grant_resources(nation_id, metal_delta, energy_delta)` *(clamped to `[-500, +500]`)*

---

## Audio Engine

CollapseHex uses a native SDL2 float32 stereo mixer (`44100 Hz`, 16 voices, automatic resampling via `SDL_BuildAudioCVT`, `8 MB` / `64` clip caps). **By design, the base game ships with zero built-in procedural sound effects and remains silent unless mods supply `.wav` cues.** Built-in events emit cues including `build_start`, `build_complete`, `capture`, `nuke_launch`, `nuke_explode`, and `war_declared`.

---

## Building, Packaging & Testing

### Linux Dependencies
- `g++` (C++20), `gcc` (C99), `make`, `pkg-config`
- `libsdl2-dev`, `libsdl2-ttf-dev`, `libepoxy-dev`, OpenGL headers

### Build & Run (Linux)
```bash
make -j$(nproc) all test
./build/test_suite
./dist/collapsehex
```

### Portable Packages (`dist/`)
All runnable binaries and release containers are emitted into `dist/` (ignored by `.gitignore` alongside `build/`, `saves/`, `scenarios/`, `mods/`, and `settings.cfg`):
```bash
make appimage   # Produces dist/CollapseHex-x86_64.AppImage
make windows    # Cross-compiles dist/CollapseHex-win64/ and dist/CollapseHex-win64.zip via zig
make dist       # Builds Linux binary, AppImage, and Windows zip into dist/
```

### Verification Commands
```bash
# Headless automated suite (70 checks covering geometry, combat, economy, AI, LAN, mods, Lua 5.4 sandbox, generator extremes, speed stepping, zero-unit division cleanup)
./build/test_suite

# Windows test suite via Wine (when cross-compiled)
WINEDEBUG=-all wine build/win64/test_suite.exe

# Hidden offscreen screenshot capture
./dist/CollapseHex-x86_64.AppImage --screenshot-test /tmp/ch_shots
```

### Persistence Schema
Saves (`.collex`) and scenarios (`.collexmap`) use CRC32-verified **schema v11** with backward compatibility for legacy **v1–v10** files (legacy `nukes_enabled = false` maps to both `MissileSilo` disabled and `DisableNukeLaunch`; v11 adds expanded world generator settings).

---

## License

CollapseHex is free software licensed under the **GNU General Public License v3.0 (GPL-3.0)**. See [LICENSE](LICENSE) for the full license text.

### Third-Party Components
- **Lua 5.4.7** (`third_party/lua/`): MIT License (see `third_party/lua/LICENSE`).
- **SDL2 & SDL2_ttf**: zlib License.
- **libepoxy**: MIT License.
