# Mercedes-Benz World Racing for Switch 2

<img src="port/switch2/mwr/res/icon.jpg" width="128" alt="icon">

Mercedes-Benz World Racing (Synetic, 2003, PC) running on the Nintendo Switch 2 as homebrew: 16:9, 60 fps,
controller, sound, music and videos.

The game's Windows program is translated to native Switch code (static recompilation). A platform layer stands in
for Windows, Direct3D 8 (drawn with Vulkan), DirectSound and DirectInput.

**You need your own copy of the game. This project contains no game files, and the game is not part of any release.**
You build `mwr.nro` from your own `mbwr_pc.exe`. GitHub can do that for you in the browser: nothing to install.

**Status:** 0.1.0 (beta). Career races, menus, profiles, saving and car colours work at 60 fps (1.1.6 and 1.1.7
tested on a Switch 2). See [Known issues](#known-issues).

## What you need

- A Switch 2 that can run homebrew (hbmenu through kaiHEN).
- About 1.5 GB free on the SD card.
- The PC game, installed, with one of these `mbwr_pc.exe` files:

  | Version | Size | sha256 |
  | --- | --- | --- |
  | 1.1.7 (Computer Bild Spiele edition) | 1,519,616 bytes | `2201ca36b9f5b8fd0e0b201b5dfcf0e666a3e73880148f654878f1eb55843802` |
  | 1.1.6 (no-CD) | 1,425,408 bytes | `84675509688c95dac83e9fded4cbe07f57f6372125436c646d308c9b801f20b8` |

  Other versions are not tested. Copy-protected exes do not work. The `mbwr_pc_MX.exe` next to it is not needed.
- A free GitHub account (for building in the browser).

## Step 1: build mwr.nro (in the browser)

1. At the top of this page, click **Use this template → Create a new repository**. Pick a name, choose
   **Private**, and click **Create repository**.
2. In your new repository, open the `exe` folder, click **Add file → Upload files**, drop your `mbwr_pc.exe` in and
   click **Commit changes**. This starts the build.
3. Open the **Actions** tab. The build **Build mwr.nro** takes about an hour. When it has a green tick, click it
   and download **mwr-nro** under *Artifacts*.
4. Unzip the download: inside is `mwr.nro`.

Your exe stays in your own private repository; nobody else can see it. If the build does not start by itself:
**Actions → Build mwr.nro → Run workflow**. If the Actions tab asks you to enable workflows, enable them.
The download needs you to be logged in to GitHub. Building uses about an hour of the free monthly Actions minutes
of a private repository (2,000 on a free account).

To get a newer version later, make a new copy with **Use this template** and upload your exe again (copies don't
update by themselves).

## Step 2: copy to the SD card

1. On the SD card, make the folder `switch/mwr/`.
2. Copy everything from your installed game folder (the one with `mbwr_pc.exe`) into it, and `mwr.nro` next to it.
   It must be the same `mbwr_pc.exe` you built `mwr.nro` from.
3. You should end up with:

   ```
   sdmc:/switch/mwr/mwr.nro
   sdmc:/switch/mwr/mbwr_pc.exe
   sdmc:/switch/mwr/Autos/
   sdmc:/switch/mwr/FrontEnd/
   sdmc:/switch/mwr/Scenarios/
   ... (the rest of the game's folders)
   ```

If something is missing or the exe does not match, the app says so on screen at start.

## Run

Start hbmenu through kaiHEN with title takeover (hold R while starting a game), then pick **World Racing
(recompiled)**. *Quit* in the game's main menu ends the app and returns to the HOME menu.

| Input | Menus | Race |
| --- | --- | --- |
| Left stick / d-pad | move | steer |
| A | confirm | |
| B | back | |
| ZR / ZL | | accelerate / brake |
| Y | | handbrake |
| X | | change camera |
| R / L | | shift up / down |
| Right stick | | look back (down), left, right |
| − | | reset car to the track |
| + | | pause menu |
| L3 + R3 | on-screen keyboard (profile name) | |

Settings are in `sdmc:/switch/mwr/mwr_settings.ini` (made at the first start):

- `resolution=1080` or `720` (720 = less GPU work)
- `hud_scale=2` (size of speedometer, map and lap times; 1 = as on a PC)
- `view_range=30` (how far the game draws when its View distance option is *high*: 15 = as on a PC, 30 = double, the default)

The game's own options (view distance, sound, controls) work as on the PC. `sdmc:/switch/mwr/mwr.log` has the log
of the last run. To update, replace only `mwr.nro` (built again from the same exe); your profiles and saves stay.

## Known issues

- Split-screen multiplayer is untested (two controllers); online and LAN play are not supported.
- Only the two exe versions above are tested.

## Building on your own computer

With Docker installed, put `mbwr_pc.exe` into `exe/` and run `./build.sh` (Linux, macOS, WSL) or double-click
`build.bat` (Windows, Docker Desktop). The result is `output/mwr.nro`. The build uses only public tools (`Dockerfile`):
devkitPro's devkitA64, the ounce devkit for the Switch 2 (libounce, OunceVK), and vkd3d.

How it works: `tools/mwr/discover.py` finds the program's functions, `tools/recomp.py` translates them to C++,
`port/` holds the platform layer and the Vulkan renderer, and `port/switch2/mwr/` the Switch side.

## Credits

Made by Stef-ZT with Claude Code.

Built on:

- The static recompiler and the base of the platform layer: SgtMetz and contributors (MIT, see
  `LICENSE-recompiler-MIT`).
- [vkd3d](https://gitlab.winehq.org/wine/vkd3d) (Direct3D shaders to SPIR-V, LGPL-2.1), patched in
  `third_party/vkd3d-1.19-mwr.patch`.
- [TLSF](https://github.com/mattconte/tlsf) memory allocator (BSD).
- [devkitPro](https://devkitpro.org), libnx, and the ounce devkit (libounce, OunceVK, libkaihen).
- FFmpeg, libvorbis and mpg123 (from devkitPro's portlibs) for videos, music and sound.

Licenses of the libraries in a built `mwr.nro`: [THIRD_PARTY.md](THIRD_PARTY.md).

Mercedes-Benz World Racing is © Synetic GmbH and its publishers. Mercedes-Benz is a trademark of Mercedes-Benz Group AG.
This project is not affiliated with or endorsed by them.

## License

GPL-3.0 (see `LICENSE` and `NOTICE`). The licence covers this project's own code only. It grants no rights in the
game, its program or its data, or in anything generated from them (such as the translated code in `out/` and the
built `mwr.nro`).
