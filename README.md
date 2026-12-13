# Mercedes-Benz World Racing for Switch 2

<img src="port/switch2/mwr/res/icon.jpg" width="128" alt="icon">

Mercedes-Benz World Racing (Synetic, 2003, PC) running on the Nintendo Switch 2 as homebrew: 16:9, up to 60 fps,
two-player split screen, controller support, sound, music and videos.

The game's Windows program is translated to native Switch code (static recompilation). A platform layer stands in
for Windows, Direct3D 8 (drawn with Vulkan), DirectSound and DirectInput.

**Status:** 0.2.0 (beta). Career races, two-player split screen, menus, profiles, saving and car colours work.
0.2.0 was tested on a Switch 2 with version 1.1.7 (1080p, default settings): single-player races on Nevada ran at
60 fps, split screen mostly at 40-60 fps. Online and LAN play are not included. See [Known issues](#known-issues).

You need your own copy of the game. This project contains none of the game's data files. For the NRO to work, you are
responsible for providing the proper `mbwr_pc.exe` and the game's files from your own installation.

## Setup

### What you need

- A Switch 2 that can run homebrew (hbmenu through kaiHEN).
- About 1.5 GB free on the SD card.
- The PC game, installed, with one of these `mbwr_pc.exe` files:

  | Version | Size | sha256 |
  | --- | --- | --- |
  | 1.1.7 (Computer Bild Spiele edition) | 1,519,616 bytes | `2201ca36b9f5b8fd0e0b201b5dfcf0e666a3e73880148f654878f1eb55843802` |
  | 1.1.6 (no-CD) | 1,425,408 bytes | `84675509688c95dac83e9fded4cbe07f57f6372125436c646d308c9b801f20b8` |

  Other versions are not tested. Copy-protected exes do not work. The `mbwr_pc_MX.exe` next to it is not needed.
- The NRO for your exe version from a [release](../../releases): `mwr-1.1.7.nro` or `mwr-1.1.6.nro`.

### Install

1. On the SD card, make the folder `switch/mwr/`.
2. Copy everything from your installed game folder (the one with `mbwr_pc.exe`) into it, and put the NRO next to it.
3. You should end up with:

   ```
   sdmc:/switch/mwr/mwr-1.1.7.nro      (or mwr-1.1.6.nro)
   sdmc:/switch/mwr/mbwr_pc.exe
   sdmc:/switch/mwr/Autos/
   sdmc:/switch/mwr/FrontEnd/
   sdmc:/switch/mwr/Scenarios/
   ... (the rest of the game's folders)
   ```

The NRO and `mbwr_pc.exe` must be the same version. If something is missing or the exe does not match, the app says so
on screen at start. The game files must be in `switch/mwr/`; the NRO's file name does not matter.

### Run

Start hbmenu through kaiHEN with title takeover (hold R while starting a game), then pick **World Racing**.
*Quit* in the game's main menu ends the app and returns to the HOME menu.

| Input | Menus | Race |
| --- | --- | --- |
| Left stick / d-pad | move | steer |
| A | confirm | |
| B | back | |
| ZR / ZL | | accelerate / brake |
| Y | Ins key (edit the player's name) | handbrake |
| X | Del key (edit the plate text, change the Race Schedule) | change camera |
| R / L | | shift up / down |
| Right stick | | look back (down), left, right |
| − | | reset car to the track |
| + | | pause menu |
| L3 + R3 | on-screen keyboard (names, plate text) | |

In the menus, press X or Y on controller 1 wherever the game shows its **Del** or **Ins** key. In the *Race Schedule*,
X moves a championship race to the end of the season or deletes another event; the game asks first.

To enter text, open the field first, then press L3 + R3 and type; the text is confirmed for you.

### Two players (split screen)

1. Connect the second controller: HOME > *Controllers* > *Change Grip/Order*. Player 1 is the handheld controls or
   controller 1, player 2 is the next controller. For one Joy-Con each, hold them sideways and press SL + SR on both.
2. In the game: *Multiplayer > New Game > Continue > Race Planning > Cars*.
3. At "Please press Return", player 1 presses A, then player 2 presses A.
4. Each player picks a car. Player 1 has the top half of the screen, player 2 the bottom half.

Both players use the race controls above, and either one can pause.

To rename a player: after *Multiplayer > New Game*, pick *Player 1* or *Player 2* with A. Press Y (name) or X (plate
text), then L3 + R3 and type. A confirms, B cancels.

A single sideways Joy-Con uses SR for gas and SL for brake. Its four face buttons work by position (right = A,
bottom = B, top = X, left = Y), its + or − pauses, and pressing the stick resets the car. It cannot shift gears, look
around or open the on-screen keyboard.

### Settings

`sdmc:/switch/mwr/mwr_settings.ini` is created at the first start:

- `resolution=1080` or `720` (720 = less GPU work)
- `hud_scale=2` (size of speedometer, map and lap times; 1 = as on a PC)
- `view_range=30` (how far the game draws when its View distance option is *high*: 15 = as on a PC, 30 = double,
  the default)
- `detail=200` (the game's limits for scenery objects and for how far other cars are drawn, in percent: 100 = as on
  a PC, 200 = double, the default, up to 300; less pop-in, more work per frame: try 150 or 100 if
  races are not smooth)

The game's own options (view distance, sound, controls) work as on the PC. To update, replace only the NRO with the
one for your exe version from a newer release; your profiles and saves stay.

If something goes wrong, `sdmc:/switch/mwr/mwr.log` has the log of the last run.

## Known issues

- With a single sideways Joy-Con, steering is wrong: the stick's directions are not rotated by 90 degrees to match how
  the Joy-Con is held.
- Only the two exe versions above are tested.

If you have questions or find a bug, please open an issue.

## Building from source

Needs Docker. Put `mbwr_pc.exe` into `exe/` and run `./build.sh` (Linux, macOS, WSL) or double-click `build.bat`
(Windows, Docker Desktop). The result is `output/mwr.nro`. The build uses only public tools (`Dockerfile`):
devkitPro's devkitA64, the ounce devkit for the Switch 2 (libounce, OunceVK) and vkd3d.

How it works: `tools/mwr/discover.py` finds the program's functions, `tools/recomp.py` translates them to C++,
`port/` holds the platform layer and the Vulkan renderer, and `port/switch2/mwr/` the Switch side.

## Credits

- Made by Stef-ZT with [Claude Code](https://claude.com/claude-code) (Anthropic).
- [ounce-devkit](https://pkg.ouncebrew.org): kaiHEN, libounce and OunceVK, on top of devkitPro and libnx.
- [vkd3d](https://gitlab.winehq.org/wine/vkd3d) for Direct3D shaders (patched in `third_party/vkd3d-1.19-mwr.patch`),
  [TLSF](https://github.com/mattconte/tlsf) for memory, and FFmpeg, libvorbis and mpg123 for videos, music and
  sound. Full list in [THIRD_PARTY.md](THIRD_PARTY.md).
- Thanks to SgtMetz's [fnv-web-recomp](https://github.com/SgtMetz/fnv-web-recomp) and Bugel's [fnvOunce](https://github.com/Bugel/fnvOunce).

Mercedes-Benz World Racing belongs to Synetic GmbH and its publishers. Mercedes-Benz is a trademark of Mercedes-Benz
Group AG. This project is not affiliated with or endorsed by them.

## License

[GPL-3.0](LICENSE) (see also [NOTICE](NOTICE)), for this project's own code only. It grants nothing in the game, its
program or its files, or in anything generated from them.
