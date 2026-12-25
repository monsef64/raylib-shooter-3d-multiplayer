# BLOCKYARD 3D — raylib FPS with Steamworks multiplayer

A small first-person shooter built with [raylib](https://github.com/raysan5/raylib),
[raygui](https://github.com/raysan5/raygui) menus, a custom player HUD, procedurally
generated sound effects and **Steamworks multiplayer** (host / discover / join public
Steam lobbies over SteamNetworkingSockets P2P), using the **Spacewar development
AppID 480**.

It also works without Steam: if the Steam client/SDK is unavailable it automatically
falls back to a LAN-UDP transport with broadcast discovery on port 7777, and it has an
offline mode with bots so it is always immediately playable.

![genre](https://img.shields.io/badge/genre-FPS-blue) ![raylib](https://img.shields.io/badge/raylib-5.5-orange) ![steam](https://img.shields.io/badge/Steamworks-lobbies%20%2B%20P2P-brightgreen)

## Features

- **First-person shooter** — mouse-look, WASD movement, sprint, jump, crouch,
  auto-step stairs, reload, recoil/bob viewmodel, tracers, impact particles,
  hitmarker + kill confirm, damage direction indicator.
- **Five weapons** — M4 carbine (full-auto, 30 rounds), pistol (12 rounds,
  harder hitting), knife (silent melee stab), a **sniper rifle** that spawns at
  the centre platform (5 rounds, huge damage, wild hip-fire — hold `RMB` to
  scope in with a tight zoom — scoped shots get a gentle aim assist, near-zero
  spread and a forgiving hitbox, so sniping feels fair; death drops it, it
  respawns at the centre after 20 s), and **grenades** (3 carried, click to throw: gravity, bounce, 2.5 s
  fuse, splash damage + knockback — grenade jumping works). Everyone respawns
  with the M4, pistol, knife and 3 grenades. Switch with `1`–`5` or the wheel.
  Kills drop a **health pack** with a red crescent (hilal) emblem (+50 HP) on
  the ground where the victim fell — grab it before the enemy does (it
  despawns after 30 s). **Armor vests** (+100 armor, absorbs 65% of damage)
  spawn at random spots on the map and respawn elsewhere 20 s after pickup.
  The kill feed draws a small **weapon icon** between killer and victim.
  Deaths topple into randomized ragdoll-style corpses (backward, faceplant
  or sideways falls with a ground slide, dust burst and sometimes a dropped
  weapon) that sink away after 10 s. Headshots play a special metallic
  *dink*. Pickups never spawn on top of another item. And
  every soldier wears a helmet, plate carrier and goggles.
- **Half-Life style movement** — Quake/HL air-accelerate + ground-friction skip:
  hold jump and strafe to bunny-hop and build speed past walk speed. Press `C`
  **while sprinting** to dodge-roll in your move direction (burst of speed,
  camera roll, whoosh; ~1 s cooldown). Only the sniper aims down sights —
  M4/pistol stay hip-fire.
- **Directional shadows** — real-time PCF shadow mapping (custom shader on the
  raylib shadowmap technique) so blocks, players and grenades cast shadows; falls
  back to flat lighting + blob shadows on GPUs where shaders fail.
- **Realistic graphics mode (off by default)** — enable in Settings (or the
  pause menu) for procedurally generated detail textures on the ground, walls,
  crates and concrete, a gradient sky dome with sun and drifting clouds,
  distance fog, softer 5×5 PCF shadows, tactical character details
  (vest/backpack/helmet/boots) and a warm vignette grade. Applies instantly;
  the classic flat look stays one checkbox away.
- **Footsteps** — your own boots thud left/right in time with your stride
  (quieter when crouched, pitch varies by surface: wood vs concrete). Other
  players' and bots' footsteps are positional, panned and deliberately very
  quiet (~16 m range). Bots also *hear* you: a sprinting player within ~12 m
  makes nearby bots investigate the noise — crouch to stay silent.
- **Bot vision cones** — bots only target enemies inside their 130° field of
  view (plus a point-blank proximity sense) with line of sight, and hunt your
  last seen position briefly. Sneak up behind them safely.
- **Two selectable maps** — the classic **BLOCKYARD arena** (64×64 m, the default)
  and the large **ERANGEL island** (1024×1024 m): pick in Host/Settings (or
  `--map arena|erangel`); the host advertises its map and clients load the same
  world automatically. Erangel features five towns
  (Pochinki-style main town, prison compound with watchtowers, container yard,
  military barracks, farm with barn/silo), stepped hills, forests, roads, fields
  and a beach ring — with the classic central platform kept in the middle.
- **Up to 1024 bots** — the host simulates up to 1024 bots on top of the 12
  real-player slots. Built to stay fast at that scale: a spatial grid index
  over static boxes drives physics queries, bot vision scans are staggered
  and neighbourhood-only (spatial hash) with far bots ticking physics at 1/3
  rate, rendering culls boxes/entities by distance, the shadow light follows
  the camera, and state broadcasts are interest-managed per client (260 m
  radius) instead of sending every entity to everyone.
  chest-high barriers (full cover when crouched), concrete pillars and a raised
  central platform with stairs. 8 spawn points, farthest-from-enemy respawn picks.
- **Generated shooting sound** — the gunshot (and hit/kill/reload/empty/spawn/pistol/
  knife/sniper/throw/explosion/pickup cues)
  is synthesised sample-by-sample: high-frequency crack + low-passed noise body +
  pitch-dropping thump + mechanism click. The **M4** gets a Squad-style action
  sequence between shots — muzzle crack, bolt-carrier rear clack, buffer-spring
  shing, chamber clack and casing tink — in three cycling variants, and the
  pistol has its own shorter crack. WAVs are generated into `assets/sfx/` with
  `tools/gen_sounds.py`; at runtime the game loads those files if present and falls
  back to in-memory synthesis (`src/core/audio_synth.*`) otherwise — no audio assets
  are ever required.
- **Menus with raygui + full HUD** — title/host/server-browser/settings/pause screens
  are [raygui](https://github.com/raysan5/raygui) controls (vendored in
  `third_party/raygui/`). The in-game HUD shows crosshair, health bar, ammo/reload,
  killfeed, chat, scoreboard (Tab), compass, minimap, damage vignette and respawn timer.
- **Toast notifications** — top-centre popups for connection problems, timeouts,
  sniper pickups/respawns and other info/warning/error events (colour-coded, auto-fading).
- **Developer console** — press `` ` `` in game for a cheat console (`help` lists
  commands): `noclip` fly mode, `god`, `notarget`, `give sniper`/`give ammo`, `heal`,
  `kill`, `addbot`. Host-authoritative cheats require host/offline; `noclip` is local.
  Up/Down arrows recall command history.
- **Chat for real players only** — `T` chats with other humans; bots never send or
  receive chat, join/leave spam stays in the killfeed, and offline mode explains
  chat is disabled instead of opening a dead input box.
- **Steamworks multiplayer (AppID 480 / Spacewar)**
  - `SteamAPI_InitEx` with `steam_appid.txt` (480) copied next to the executable.
  - **Host:** creates a *public Steam lobby* (`CreateLobby`) with metadata
    (server name, map, version, player count) and a `SteamNetworkingSockets`
    P2P listen socket.
  - **Discover:** `RequestLobbyList` filtered to this game’s version; the browser
    lists open lobbies with map + players/max.
  - **Join:** `JoinLobby` → connect P2P to the lobby owner. Friend invite /
    rich-presence joins (`GameLobbyJoinRequested`) are handled from the menus too.
  - **Game traffic:** reliable SteamNetworkingSockets messages (player state uses
    unreliable/no-delay), persona name shown in-game.
- **Host-authoritative gameplay** — clients send shots/state to the host; the host
  raycasts against the map and player hitboxes (headshots ×2.2), owns
  health/kills/deaths/respawns and broadcasts tracers/damage/death events. Clients
  predict tracers/sound locally for responsiveness.
- **Offline bots** — host players can add 0–1024 simple bots (waypoint wandering,
  vision-cone combat) so matches are testable solo and against friends.
- **LAN fallback** — same wire protocol over UDP with broadcast discovery
  (`255.255.255.255:7777`) and manual `IP:PORT` connect when Steam is unavailable.
- **FBX first-person viewmodels (optional)** — drop in your own FPS
  arms + weapon `.fbx` packs (rigged mesh + animation stacks) and they replace
  the built-in box viewmodels per weapon, animated for idle/shoot/reload/equip.
  Loaded with the vendored [ufbx](https://github.com/ufbx/ufbx) library;
  see [FBX viewmodel weapons](#fbx-viewmodel-weapons-ufbx) below.

## Controls

| Input | Action |
|---|---|
| `W A S D` / arrows | Move |
| Mouse | Look |
| `LMB` (hold) | Fire |
| `R` | Reload |
| `Shift` | Sprint |
| `Space` | Jump (hold + strafe to bunny-hop) |
| `1` `2` `3` `4` `5` / wheel | Switch weapon: M4 / pistol / knife / sniper / grenade |
| `RMB` (hold) | Aim down sights (sniper scopes in fully) |
| `Ctrl` / `C` | Crouch |
| `T` | Chat (online, real players only) |
| `Tab` (hold) | Scoreboard |
| `Esc` | Pause / menu |
| `` ` `` (backtick) | Developer console — type `help` for cheats |
| ``vmtune`` / ``vm_setanim`` (console) | Viewmodel tuner windows + per-action animation overrides |

CLI helpers: `./blockyard3d --offline [--bots N]`, `--host`, `--connect 192.168.1.5[:7777]`,
`--name <name>`.

## FBX viewmodel weapons (ufbx)

raylib itself cannot load `.fbx`, so this game vendors
[ufbx](https://github.com/ufbx/ufbx) (single-file C loader, MIT/public-domain,
see `third_party/ufbx/`) and loads first-person arms/weapon packs through it.
Without any files present the game looks exactly as before (box viewmodels).

### Adding a pack

Put one rigged scene per weapon in `assets/models/` (the usual FPS-pack
layout below works out of the box; `assets/models/viewmodels/<name>.fbx`
and `models/...` are searched too, as fallback):

| File | Weapon |
|---|---|
| `m4.fbx` | M4 |
| `pistol.fbx` | pistol |
| `knife.fbx` | knife (legacy `katana.fbx` also found) |
| `sniper.fbx` | sniper (legacy `rpg.fbx` also found) |
| `grenade.fbx` or `throwable_grenade.fbx` | grenade throw |

First-person only: remote players and bots are procedurally **generated
characters** (articulated cylinder limbs, animated walk/crouch and a grip
pose) holding generated weapon meshes.

Each file should contain the arms + weapon meshes, their shared skeleton and
the animation stacks. Diffuse textures are picked up automatically: embedded
FBX textures, or external image files next to the `.fbx` referenced by the
material. Models are converted to a right-handed Y-up space in metres
(centimetre/inches exports are rescaled); for Blender-exported packs the
model's +X-right/+Y-up/-Z-muzzle convention matches the camera directly.

Animation stacks are matched **by name** (case-insensitive substring):

| Slot | Name contains |
|---|---|
| idle (looping) | `idle`, `default`, `neutral`, `stand` |
| shoot / fire | `shoot`, `shot`, `fire` |
| aim down sights (looping) | `ads`, `aim`, `scope`, `sight` |
| ADS fire | both of the above (`aim ... fire`, `*_ads_shoot`, ...) |
| reload | `reload` |
| draw / equip | `equip`, `draw`, `raise`, `switch`, `deploy` |
| holster | `holster`, `putaway`, `put away`, `lower` |
| melee / knife attack | `melee`, `swing`, `slash`, `attack`, `chop`, `stab`, `knife` |
| grenade throw | `throw`, `toss`, `grenade` |
| walk / run / jump (loops) | `walk` / `run`, `sprint` / `jump`, `leap` |

Matching is most-specific-first, so e.g. `Aim Down Sight Fire` is the scoped
shot (not the plain shot) and `Melee attack` is the knife swing. If there is
no `idle`-named stack, the first stack loops as idle. One-shots (shoot /
reload / equip / throw / melee) play once on the matching action and fall
back to the loop layer (idle/ADS/walk/run/jump by movement state). For the
knife without a swing animation the swing is procedural.

### Console commands (`` ` ``)

```text
viewmodel                              status of all five weapons + tune
loadviewmodel m4 C:\packs\fps\rifle.fbx   load any path (saved to save.cfg)
unloadviewmodel m4 | all               back to the box viewmodel
vm_anim                                list the current weapon's animations
vm_play fire                           play a matching animation once
vmtune [weapon]                        interactive viewmodel tuner (see below)
vm_offset 0.05 -0.02 0.10              nudge placement (metres, camera space)
vm_rotate 0 180 0                      yaw/pitch/roll in degrees
vm_scale 1.2                           uniform scale
vm_reset                               reset the current weapon's tune
```

**Viewmodel tuner:** run ``vmtune`` (optionally `vmtune sniper`) to open the
in-game tuner. The weapon previews **from your player camera**, in exactly the
first-person position it has in gameplay (drag on it to orbit in place, wheel
to pull it toward/away from the camera). Placement is edited with sliders
(offset X/Y/Z, yaw, pitch, roll, scale, per weapon, autosaved) and keys:
`1`-`5`/`Tab` switch weapon, arrows/WASD offset, `R`/`F` pitch, `T`/`G` yaw,
`Z`/`X` roll, `+`/`-` scale (hold `Shift` for coarse steps). `Esc` or **Done**
saves and closes; tuning is stored per weapon in `save.cfg` (the old global
`vm_*` keys still load). Two **floating windows** — drag the title bars to move
them, `-`/`+` folds them:

- **VIEWMODEL TUNING**: the placement sliders for the selected weapon.
- **ANIMATIONS**: choose which FBX animation stack plays for each action
  (idle, shoot, ADS, ADS fire, reload, draw, holster, melee, throw, walk,
  run, jump) with `< >`. The first position per row is auto-detect; a green
  name is your saved override (grey shows the auto-detected pick). Overrides
  persist as `vm_anim_<weapon>_<action>=<stack name>` in `save.cfg` and can
  also be set from the console with ``vm_setanim <action> <stack|auto>`` for
  the held weapon — handy when auto-detection picks the wrong clip.
  Action pacing follows the clips: reload, draw, melee swing, grenade throw
  and the minimum shot interval take their length from the assigned FBX
  animation (falling back to the weapon table when a pack lacks one).
  ``vmdumpanim`` writes every stack's name and duration to ``anim_dump.txt``
  for checking a pack's timings.

`loadviewmodel` paths (and all `vm_*` tuning) persist in `save.cfg`, so a
pack outside the repo folder works too. Use the tune commands when a model
faces the wrong way, sits too high/low or is the wrong size for your pack —
every pack assumes a slightly different origin.

### Notes and limits

- Third person uses generated articulated characters with generated
  weapon meshes in their hands (the FBX pack itself is first-person).
- Material colours are read in linear space and converted for correct
  display; a specular map is derived per part from the diffuse texture plus
  the authored specular colour/PBR metalness, so weapons and hands get
  proper highlights with realistic graphics on.
- Top-4 bone influences per vertex; one skin deformer per mesh (the first);
  blend shapes and vertex-cache (`.fbxcache`) deformation are not evaluated.
- Bring your own pack: only import FBX files you have the rights to use.
- Android: the files must exist under `assets/models/` at APK build time to
  be bundled (or use embedded textures), since the game can only read plain
  files on device.

## Building

Requires CMake ≥ 3.16 and a C++17 compiler. On Linux, raylib needs the usual
X11/OpenGL development packages (e.g. `libx11-dev libgl1-mesa-dev libxrandr-dev
libxinerama-dev libxcursor-dev libxi-dev` on Debian/Ubuntu). raylib 5.5 itself is
fetched automatically by CMake if no system install is found.

```bash
./build.sh                     # configure (Release) + build
./build/blockyard3d            # play
ctest --test-dir build         # simulation-core tests (headless-safe)
```

Headless CI (no GPU/X11): `cmake -S . -B build -DBLOCKYARD_HEADLESS_TESTS_ONLY=ON`
builds only the core tests.

### Continuous integration

GitHub Actions ([`.github/workflows/build.yml`](.github/workflows/build.yml)) builds
the game with the Steamworks backend on **Linux** (`ubuntu-24.04`) and **Windows**
(`windows-2022`, MSVC) on every push and pull request, runs the core tests, and
uploads a runnable artifact per platform (`blockyard3d-Linux` /
`blockyard3d-Windows`: executable + `assets/` + `steam_appid.txt` + the Steamworks
runtime library) to the run summary.

### Enabling Steamworks

The Steam backend compiles only when the Steamworks SDK is present; otherwise the
game builds with the LAN transport and says so in the menus. To enable Steam:

```bash
./scripts/fetch_steamworks_sdk.sh     # clones a public SDK mirror into third_party/steamworks/
./build.sh
```

…or copy an official SDK (from <https://partner.steamgames.com>, free partner
account) with `scripts/fetch_steamworks_sdk.sh /path/to/steamworks_sdk`. CMake
auto-detects `third_party/steamworks/`, `$STEAMWORKS_SDK_PATH`, or
`-DSTEAMWORKS_SDK_PATH=...`, links `libsteam_api` (`steam_api64` on Windows),
copies the runtime library next to the executable, and sets `$ORIGIN` rpath on Linux.

Notes on the dev AppID:

- `steam_appid.txt` contains `480` (Spacewar). Steam must be **running and logged in**
  for init/lobbies to work; with AppID 480 you are testing inside the Spacewar
  universe, so lobby browsing shows other Spacewar dev lobbies (filtered by our
  `ver=1` lobby metadata key).
- **For a real release, get your own AppID** from Steamworks and replace `480`
  in `steam_appid.txt` (and the `kSteamAppId` constant is informational only —
  the client reads the file).

### LAN play (no Steam)

Host or join from the menus — servers announce themselves by UDP broadcast on
port 7777 every second. Works on a single subnet; for two instances on one machine
set `RC_LAN_PORT` to different values per instance and connect to `127.0.0.1:<port>`.
Open UDP 7777 in your firewall if needed.

## Sound generation

```bash
python3 tools/gen_sounds.py   # regenerates assets/sfx/*.wav (mono 44.1 kHz)
```

The same recipes live in `src/core/audio_synth.cpp` and are used at runtime as a
fallback (and are covered by unit tests: peak/RMS/duration/WAV-header checks).

## Architecture

```
src/main.cpp                  Game shell: loop, FPS controller, rendering, HUD, host logic
src/ui/ui.cpp                 raygui screens (single RAYGUI_IMPLEMENTATION unit)
src/core/math3d.h             Dependency-free vec3/AABB/ray math
src/core/map.*                BLOCKYARD arena + ERANGEL island data, spatial grid, raycasts
src/core/player_physics.*     AABB character controller (gravity/jump/crouch/step-up)
src/core/protocol.*           Binary wire format shared by all transports
src/core/audio_synth.*        Procedural SFX synthesis + WAV writer
src/settings.*                save.cfg persistence (sensitivity/volume/name/bots)
src/net/transport.h           ITransport abstraction (host/client/discovery)
src/net/transport_steam.*     Steamworks: matchmaking lobbies + NetworkingSockets P2P
src/net/transport_lan.*       Fallback UDP transport + broadcast discovery
tests/core_tests.cpp          Headless tests for the core (185 checks)
tools/gen_sounds.py           Generates assets/sfx/*.wav
assets/sfx/*.wav              Generated gunshot/M4-cycle/footsteps/hit/kill/reload/empty/spawn/pistol/knife/sniper/throw/explosion/pickup sounds
third_party/raygui/           Vendored raygui 5.0 (MIT)
```

Design choices worth knowing:

- **Simulation core is raylib-free.** Map/physics/protocol/audio compile and are
  tested without a GPU/Steam, which keeps CI honest (`ctest`).
- **One protocol, two transports.** Steam (reliable P2P) and LAN (UDP) carry the
  same payloads; the transport is chosen at startup (Steam if `SteamAPI_InitEx`
  succeeds, else LAN) and reuses one object for menus → session → disconnect.
- **Host authority, client prediction.** Shots are validated by the host (origin
  clamped near the shooter’s eye, map + hitbox raycast); the shooter still sees an
  instant tracer/sound and impact effects are confirmed by the host echo.
- **Interpolation.** Remote players are smoothed (position lerp + yaw damping) so
  20 Hz state updates look continuous; first sightings snap instead of gliding.

## Troubleshooting

- *“Steam unavailable -> LAN fallback” in the menu* — the Steam client isn’t running
  (or the SDK wasn’t linked at build time; see above). The game still works on LAN.
- *No servers in the browser* — press **REFRESH**; on Steam, check a friend is
  actually hosting with this build (`ver=1` filter); on LAN, both machines must be
  on the same subnet with UDP 7777 reachable.
- *No sound* — the game runs silently if no audio output device is available
  (logs a raylib warning); shots etc. are still generated/played when a device exists.
- *Window doesn’t open headless* — this is a desktop OpenGL game; use a real
  display or Xvfb (`xvfb-run ./build/blockyard3d --offline`).

## Credits / licenses

- [raylib](https://github.com/raysan5/raylib) 5.5 and [raygui](https://github.com/raysan5/raygui) 5.0 — MIT/zlib (raygui vendored in `third_party/raygui/`).
- [ufbx](https://github.com/ufbx/ufbx) 0.25.0 — MIT / public-domain (vendored in `third_party/ufbx/`, see `UPSTREAM.txt` there for the pinned commit). Two tiny `.fbx` test fixtures in `tests/fixtures/` come from ufbx's own test data.
- Steamworks SDK — © Valve Corporation; not redistributed in this repo (fetched locally by the script above, git-ignored).
- Game code and generated sounds in this repo: MIT.
