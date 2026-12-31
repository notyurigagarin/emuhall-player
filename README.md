<div align="center">

<a href="https://getemuhall.com"><img src=".github/assets/banner.png" alt="EmuHall: Every console. One hall." width="100%" /></a>

# EmuHall

**Every console. One hall.**<br />
A free, controller-first game library and emulation app for Windows, Linux and Android.

[![Latest version](https://img.shields.io/github/v/release/notyurigagarin/emuhall-player?style=flat-square&label=latest&color=2268f4)](https://github.com/notyurigagarin/emuhall-player/releases/latest)
[![Runs on Windows, Linux and Android](https://img.shields.io/badge/runs%20on-Windows%20%C2%B7%20Linux%20%C2%B7%20Android-0d1117?style=flat-square)](#download)
[![Price: free](https://img.shields.io/badge/price-free-0d1117?style=flat-square)](#download)

[Website](https://getemuhall.com) · [Download](https://getemuhall.com/download/) · [What's new](https://github.com/notyurigagarin/emuhall-player/releases/latest) · [Credits](https://getemuhall.com/credits/) · [Contributing](CONTRIBUTING.md) · [Security](SECURITY.md)

</div>

---

## Your games. Right at home.

Point EmuHall at your games folder and it recognizes what you have, finds the artwork, picks the right engine for every console and lets you play all of it from one place, on the couch or on your phone.

<table><tr>
<td width="33%"><img src=".github/assets/screen-home.jpg" alt="EmuHall home screen" /></td>
<td width="33%"><img src=".github/assets/screen-library.jpg" alt="EmuHall library" /></td>
<td width="33%"><img src=".github/assets/screen-pause.jpg" alt="EmuHall pause menu" /></td>
</tr></table>

- **30 consoles, one app.** From the Atari 2600 to the Dreamcast, the Wii and the 3DS. [See the full list](#consoles-and-engines).
- **Nothing to set up.** No emulators to hunt down and no cores to configure. Games are recognized by their contents, not their file names, and `.zip` and `.7z` archives work as they are.
- **Made for a controller.** Every screen works with a gamepad. Xbox, PlayStation, Switch and generic pads get their own button prompts.
- **Made for your phone too.** Touch controls drawn for each console, which you can move, resize and fade, plus Bluetooth and USB controllers.
- **A real pause menu.** Ten save-state slots with previews, rewind, fast forward, disc swapping, screenshots, cheats and per-game settings, one button away.
- **Saves you can find.** One plainly named file per game, sorted by console, easy to back up, export and import.
- **RetroAchievements** built in, with progress, challenge indicators and your unlock history.
- **Private.** No account needed, no ads, no tracking. The portable version keeps your library and saves in one folder you can carry on a USB drive.

## Download

| | Get this file | Works on |
|---|---|---|
| **Windows** | `windows-x64-setup.exe`, or `windows-x64.zip` for a portable copy | Windows 10 and 11, 64-bit |
| **Linux** | `.AppImage` for any distribution, or `.deb`, `.rpm`, `.tar.gz` | Ubuntu 22.04 or newer and equivalents, x86-64 |
| **Android** | `android-arm64.apk` | Android 7.0 or newer, 64-bit ARM |

**[Download EmuHall →](https://getemuhall.com/download/)** or pick a file from the [latest release](https://github.com/notyurigagarin/emuhall-player/releases/latest). It is free: if you paid for it, you were scammed.

> EmuHall does not include games, BIOS files or console keys, and it does not decrypt games. You bring your own legally obtained, already-decrypted game files.

## Consoles and engines

| Maker | Console | Engine |
|---|---|---|
| **Nintendo** | Game Boy, Game Boy Color | [mGBA](https://github.com/mgba-emu/mgba), [Gambatte](https://github.com/libretro/gambatte-libretro) |
| | Game Boy Advance | [mGBA](https://github.com/mgba-emu/mgba), [gpSP](https://github.com/libretro/gpsp) |
| | NES, Famicom Disk System | [FCEUmm](https://github.com/libretro/libretro-fceumm), [Nestopia UE](https://github.com/libretro/nestopia) |
| | Super Nintendo | [Snes9x](https://github.com/snes9xgit/snes9x) |
| | Nintendo 64 | [Mupen64Plus-Next](https://github.com/libretro/mupen64plus-libretro-nx) |
| | GameCube, Wii | [Dolphin](https://github.com/libretro/dolphin) |
| | Nintendo DS | [melonDS DS](https://github.com/JesseTG/melonds-ds) |
| | Nintendo 3DS | [Azahar](https://github.com/azahar-emu/azahar), built without key loading, so it cannot decrypt games |
| | Virtual Boy | [Beetle VB](https://github.com/libretro/beetle-vb-libretro) |
| **Sony** | PlayStation | [SwanStation](https://github.com/libretro/swanstation) |
| | PlayStation 2 | EmuHall PS2, from [PCEE2](https://github.com/WizzardSK/pcee2-libretro) and [PCSX2](https://github.com/PCSX2/pcsx2); [ARMSX2](https://github.com/ARMSX2/ARMSX2) on Android |
| | PSP | [PPSSPP](https://github.com/hrydgard/ppsspp) |
| **Sega** | Mega Drive / Genesis, Sega CD | [Genesis Plus GX](https://github.com/libretro/Genesis-Plus-GX) |
| | Master System, Game Gear | [Genesis Plus GX](https://github.com/libretro/Genesis-Plus-GX), [Gearsystem](https://github.com/drhelius/Gearsystem) |
| | Dreamcast | [Flycast](https://github.com/flyinghead/flycast) |
| **NEC** | PC Engine / TurboGrafx-16, PC Engine CD | [Beetle PCE Fast](https://github.com/libretro/beetle-pce-fast-libretro) |
| **SNK** | Neo Geo, Neo Geo CD | [Geolith](https://github.com/libretro/geolith-libretro) |
| | Neo Geo Pocket, Neo Geo Pocket Color | [Beetle NeoPop](https://github.com/libretro/beetle-ngp-libretro) |
| **Bandai** | WonderSwan, WonderSwan Color | [Beetle Cygne](https://github.com/libretro/beetle-wswan-libretro) |
| **Atari** | Atari 2600 | [Stella](https://github.com/stella-emu/stella) |
| | Atari 7800 | [ProSystem](https://github.com/libretro/prosystem-libretro) |

PlayStation 2, Neo Geo, Neo Geo CD, Sega CD, PC Engine CD and Famicom Disk System games need system files (BIOS) from your own console.

Each engine keeps its own licence and is credited on [getemuhall.com/credits](https://getemuhall.com/credits/). Their complete source is published beside each release.

## Is it open source?

EmuHall has two parts:

| | What it is | Licence |
|---|---|---|
| **The app** | What you open and see: the library, menus and settings | Free to use, not open source |
| **The player** | What runs your games when you press play | **Open source** (MIT). Its code is in this repository |

The download has both, so there is nothing else to install. The emulation engines are open source too, each under its own licence.

Want to read the player's code, build it or use it in your own project? See [DEVELOPMENT.md](DEVELOPMENT.md).

## Contributing

Bug reports, fixes and test improvements are welcome. Please read [CONTRIBUTING.md](CONTRIBUTING.md) first; in short: original test content only, never game files or BIOS dumps, and every change comes with a test.

Security issues: please report privately as described in [SECURITY.md](SECURITY.md).

## Licence

The player ([`crates/emuhall-core-host`](crates/emuhall-core-host)) and its runtime ([`crates/emuhall-player-runtime`](crates/emuhall-player-runtime)) are released under the [MIT licence](LICENSE), copyright Braza IO Capital Holding.

Third-party code in [`third-party`](third-party) keeps its own licence; see the licence and provenance files in each folder.

The EmuHall name, logo and icon are trademarks of Braza IO Capital Holding and are **not** licensed under MIT. See [TRADEMARKS.md](TRADEMARKS.md).

EmuHall does not include or distribute games, BIOS files or console keys. Console names are trademarks of their respective owners. EmuHall is not affiliated with or endorsed by any console maker or engine author.

## Acknowledgements

EmuHall stands on years of work by emulator authors and the [Libretro](https://www.libretro.com/), [RetroAchievements](https://retroachievements.org) and [SDL](https://www.libsdl.org/) communities. Thank you.

<div align="center"><sub>Made by <a href="https://www.brazaholding.com/">Braza IO</a> · <a href="https://getemuhall.com">getemuhall.com</a></sub></div>
