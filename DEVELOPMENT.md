# Building and using the EmuHall player

This page is for developers. **To play games you need none of it:** [download EmuHall](https://getemuhall.com/download/) and open it.

This repository holds `emuhall-core-host`, the part of EmuHall that plays games: a small native program that loads a single [Libretro](https://www.libretro.com/) engine (an emulator "core"), runs one game and presents it.

The EmuHall app starts one player per game and talks to it only through command-line arguments, environment variables and pipes. If an engine crashes or hangs, only its player process goes down; the app stays open and offers to try again. On Android the player is a native library running in a process of its own.

```mermaid
flowchart LR
    L["EmuHall app<br/><sub>library, settings, UI</sub>"] -- "args · env · stdin commands" --> P
    P -- "JSON events on stdout · log on stderr" --> L
    subgraph P["emuhall-core-host (this repository)"]
        direction TB
        H["Libretro host<br/><sub>video · audio · input · saves</sub>"]
        E["Engine library<br/><sub>mGBA, Snes9x, melonDS DS, ...</sub>"]
        H <--> E
    end
```

The player is published in full because it shares a process with GPL-licensed engines. It is MIT-licensed, which is GPL-compatible, so you can read, build, audit and reuse it.

## Player features

| Area | What the player does |
|---|---|
| **Video** | OpenGL 3.3+ core contexts, Direct3D 11 and 12 (Windows), Vulkan (context negotiation v1) and software frames, presented on the display's real vblank with a three-frame queue. Integer and aspect-correct scaling, smoothing, CRT and LCD looks. |
| **Audio** | 48 kHz output with dynamic rate control and time stretching, so audio neither crackles nor drifts. |
| **Input** | SDL3 controllers (Xbox, PlayStation 3/4/5, Switch, generic) with XInput fallback, up to four ports with per-device profiles, analog sticks and triggers, rumble, keyboard remapping, and the mouse as the DS and 3DS touchscreen. |
| **Saves** | Battery saves that follow the game across engines. Save states in a verified envelope recording game, engine build, platform and payload checksum; a state still loads after an engine is rebuilt from the same source. Separate resume states written only after a verified save. |
| **Time** | Bounded in-memory rewind, fast forward, and runahead for engine builds that pass a canonical output comparison. All off by default. |
| **Achievements** | [RetroAchievements](https://retroachievements.org) through the official `rcheevos` client: sign-in by token, game identification, unlocks, progress, hardcore rules. EmuHall keeps hardcore mode off until RetroAchievements approves it. |
| **Cheats** | Engine cheats plus typed data-memory cheats where the platform's byte order is known. Disabled in hardcore and netplay. |
| **Netplay** | An original two-player delayed-lockstep protocol over direct TCP, with mismatch detection. Experimental and not yet tested between two real machines. |
| **Robustness** | Bounded waits, GPU device-loss handling and a watchdog end a broken session with a readable error instead of a frozen window. |

## Build it yourself

### What you need to build it

- [Rust](https://rustup.rs/) **1.99.1** with the `x86_64-pc-windows-gnu` target. `rustup` picks both up automatically from [`rust-toolchain.toml`](rust-toolchain.toml).
- A **MinGW-w64 GCC** toolchain on `PATH` (for example [WinLibs](https://winlibs.com/)) to compile the native host and the vendored C libraries.
- On **Linux**, the system GCC builds it instead; the player loads SDL3 (`libSDL3.so.0`) at run time.

### Build and test

```sh
git clone https://github.com/notyurigagarin/emuhall-player
cd emuhall-player
cargo build --release -p emuhall-core-host
cargo test --workspace
```

The tests compile original synthetic engines from [`tests/libretro-fake-cores`](tests/libretro-fake-cores) and exercise the real player against them: video, audio, input, saves and states, rewind, runahead, crashes, hangs, malformed engines and the launcher protocol. **No game data is needed, and none is included.**

## Usage

```text
emuhall-core-host <engine> <game> <save file> <frame limit> <mode>
```

| Argument | Meaning |
|---|---|
| `engine` | Path to a Libretro engine library (`.dll` on Windows, `.so` on Linux) |
| `game` | Path to the game file |
| `save file` | Battery save path. States, screenshots and `core-options.cfg` live in the same folder |
| `frame limit` | Stop after this many frames; `0` runs until quit |
| `mode` | `headless` (no window), `window` (standalone), `control` (no window, with the stdin/stdout protocol) or `embed:<window>` (draw inside a launcher window, with the protocol) |

### Launcher protocol

In `control` and `embed:` modes the player reads one command per line on **stdin** and writes one JSON event per line on **stdout**. The log goes to **stderr**. Closing stdin ends the session and keeps the save.

```text
stdin  →  menu | resume | save-state | load-state | rewind | fast-forward | reset | save-close | quit
          set <name> <value> | core-option <key> <value> | change-disc <index> | cheat ... | input-profile ...
stdout ←  {"event":"started", ...}  {"event":"state-saved", ...}  {"event":"achievement", ...}  {"event":"error","message":"..."}
```

### Environment

| Variable | Purpose |
|---|---|
| `EMUHALL_SYSTEM` | The console being played, for system-specific behaviour such as achievements and memory layout |
| `EMUHALL_CORE_SYSTEM_DIRECTORY` | Folder holding the system software (BIOS) the engine may ask for; defaults to the save folder |
| `EMUHALL_RESUME_SLOT`, `EMUHALL_STATE_IDENTITY` | Resume from a verified save state |
| `EMUHALL_STATE_SAME_SOURCE` | Hashes of other builds of the same engine source, as a JSON list; their save states are accepted too |
| `EMUHALL_EMBED_SOCKET` | Linux: the launcher's Wayland socket, to draw the game inside its window |
| `EMUHALL_INPUT_PROFILES` | Controller profiles and port assignments, as JSON |
| `EMUHALL_NETPLAY` | Netplay session configuration, as JSON |
| `EMUHALL_DIAGNOSTICS` | `1` adds timing, pacing and achievement diagnostics to the log |

### Diagnostics

| Command | What it does |
|---|---|
| `--controllers` | Lists connected controllers as the player sees them |
| `--input-test` | Streams live input from four ports without loading an engine |
| `--ra-hash <system> <file>` | Prints the RetroAchievements fingerprint of a game file |
| `--sdl-smoke`, `--shader-smoke` | Checks the portable window surface and the shader pipeline |
| `--relay-listen <address>` | Runs the netplay relay (requires `EMUHALL_RELAY_SIGNING_KEY`) |

## Repository layout

| Path | Contents |
|---|---|
| [`crates/emuhall-core-host`](crates/emuhall-core-host) | The player: Rust entry point and session runtime, plus the native host in `native/` (Libretro host, OpenGL, Direct3D, Vulkan, audio pacing, controllers, achievements) |
| [`crates/emuhall-player-runtime`](crates/emuhall-player-runtime) | Pure-Rust building blocks: controller profiles, save-state identity, the rewind timeline, cheats, video helpers and the netplay relay |
| [`tests/libretro-fake-cores`](tests/libretro-fake-cores) | Original synthetic engines used by the conformance tests |
| [`third-party`](third-party) | Code the player compiles against, each with its licence and an `EMUHALL-PROVENANCE.md`: Libretro API, rcheevos, SDL3, stb_truetype, Vulkan-Headers |

## Platform support

| Platform | Status |
|---|---|
| **Windows 10/11, x86-64** | Supported: OpenGL, Direct3D 11 and 12, Vulkan and software. |
| **Linux, x86-64** | Supported: OpenGL, Vulkan and software, on Wayland and X11. |
| **Android 7.0+, ARM64** | Supported: OpenGL ES and Vulkan. |
| **macOS** | Not available yet. |
