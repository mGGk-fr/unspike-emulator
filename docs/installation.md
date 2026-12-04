# Installing UnSpike

UnSpike is a portable Windows program: unzip it, put your own SPIKE 2 card images next to it, and play. Nothing is installed into Program Files, and nothing is written outside its folder (except optional COM registration for Visual Pinball).

> Use only images of SD cards you own. UnSpike ships no Stern code, images or data. Stern and SPIKE are trademarks of Stern Pinball, Inc.; UnSpike is not affiliated with or endorsed by Stern Pinball.

## Requirements

| | |
|---|---|
| OS | 64-bit Windows 10 or 11 |
| Rights | No administrator needed to run a game |
| Card images | Raw copies of SPIKE 2 SD cards you own (`.raw` / `.img`) |
| Videos | Windows Media Foundation H.264. On Windows **N** editions, install Microsoft's [Media Feature Pack](https://support.microsoft.com/topic/media-feature-pack-list-for-windows-n-editions); without it games still run, without video |
| Optional | [Visual Pinball X](https://github.com/vpinball/vpinball) 64-bit, for tables instead of the standalone screen |

## 1. Download

1. Open the [Releases](https://github.com/mGGk-fr/unspike-emulator/releases) page.
2. Download `UnSpike-<version>.zip` from the latest release (for example `UnSpike-0.1.0.zip`).
3. Unzip it somewhere convenient: a folder on the desktop, a USB stick, or next to your Visual Pinball tables. You get one top folder, `UnSpike-<version>\`.

The zip never contains card images. Those stay on your machine.

## 2. Add a game

### With the wizard (recommended)

Start `unspike-launcher.exe` and open **Add game**. The wizard has four steps, with a progress bar, the current phase and a report of the finished steps for everything it does:

1. **Game**: pick one of the games UnSpike runs. *ready* means its card image is already in `roms\`.
2. **Card image**: **Open the download page** (Stern's [SD card images](https://www.sternpinball.com/support/sd-cards/) page), download the file the wizard names (for example `jaws_le-1_02_0.Release.16G.sdcard.raw.zip`; Premium and LE editions often share one file), then **Extract a .zip** and choose it. To use an image you already have (extracted before, or read from your own SD card), choose **Copy an image** instead. UnSpike streams the image out of the zip into `roms\`, checking its MD5 on the way (size, speed and time left are shown), and keeps it only if it is exactly the card it expects. When the card is already in `roms\`, this step has nothing to do.
3. **Table**: **Open the download page** of the table, download it, then **Choose the downloaded .vpx**. UnSpike only reads it and writes a prepared copy in `vpx\` (only the tables made for that card are accepted). **Skip** if you play without Visual Pinball.
4. **Done**: the path of the prepared `.vpx`, with **Open folder** and **Copy path**. Open that file with Visual Pinball X 64-bit.

The `.zip` is read with Windows' own `tar.exe` (Windows 10 1803 and later). If an archive uses a compression it cannot read, extract it with 7-Zip or Explorer and choose the `.raw` inside.

### By hand

1. Open the `roms\` folder inside UnSpike.
2. Copy your SPIKE 2 card images there (`.raw` or `.img`). The file name does not matter: UnSpike recognises a card by its size and MD5.
3. Typical sizes today:

| Card | Size (bytes) |
|---|---|
| 8 GB | 7,861,174,272 |
| 16 GB (JAWS, Foo Fighters, James Bond, John Wick, Rush) | 15,494,807,552 |
| 32 GB (Metallica Remastered) | 30,359,420,928 |

Which titles UnSpike knows, and which reach attract mode, is listed in the [README](../README.md#status). An image whose MD5 is unknown or mismatched shows as *unknown* / *MD5 mismatch* and will not start.

## 3. First launch

1. Start `unspike-launcher.exe`.
2. The launcher creates `nvram\`, `config\`, `logs\` and `tmp\` if they are missing, then scans `roms\`. The first MD5 check of a card takes a few seconds (longer for 16 and 32 GB); the result is cached in `config\romcache.ini`.
3. Open **Test**, select a game marked *ready*, and press **Start** (or double-click it).
4. The game's screen opens in its own borderless window (always on top). Drag anywhere to move it; drag the edges to resize; double-click to maximize. Its place and size are remembered per game (in `nvram\<id>\unspike\screen.ini`, so emptying the NVRAM resets them). **Esc** stops the run; **F1** shows or hides the FPS / CPU / RAM panel.

   At a game's first start a quick guide covers the screen: how to move it, the shortcuts, Stern's service menu on a fresh machine and the volume keys. Press **F2** to hide it; F2 brings it back at any time.

Default cabinet keys follow Visual Pinball's layout (change them under **Config › Cabinet keys**):

| Key | Function |
|---|---|
| `1` | Start |
| `5` | Coin |
| Left / right Shift | Flippers |
| Left Ctrl | Lockbar / launch |
| `7` / `8` / `9` / `0` | Service Back / Minus / Plus / Select |
| `End` | Coin door interlock (on by default) |
| `T` | Tilt |

**Config** also holds the game screen, splash screen, mains frequency (50/60 Hz), CPU engine and log options. They apply at the next start. **Azahar CPU engine** runs the game with `unspike-azahar.exe` (Azahar's dynarmic) instead of `unspike.exe` (Vita3K's, the default); if that exe is not in the folder, `unspike.exe` is used.

## 4. Visual Pinball X (optional)

UnSpike can drive a VPX table as the playfield in place of Visual PinMAME. **Add game** (above) does steps 1 and 2 for one game; by hand:

1. Put the matching card image in `roms\` and confirm it shows as *ready* in **Test**.
2. In the launcher: **Config › Prepare table**, then pick your copy of a supported table. The original is only read. UnSpike writes `vpx\<name> (UnSpike).vpx` and registers `UnSpike.Controller` for your Windows user (HKCU; no elevation for Prepare table).
3. After moving or copying the UnSpike folder, run `register-vpx.exe` once (UAC). It can Install, Update, Reinstall or Uninstall. Shortcuts: `register-vpx.exe /install`, `/u`, `/status`.
4. Open the prepared `.vpx` in Visual Pinball X **64-bit**. The game starts with the table; the SPIKE LCD opens in UnSpike's screen window. Closing the table stops the game. Click the screen window once before using F1 / F2: until then the keyboard stays with Visual Pinball.

Supported tables and card pairings are in the [README](../README.md#status).

## 5. Updating

1. Download the newer `UnSpike-<version>.zip` and unzip it to a **new** folder (or replace the program files in place).
2. Keep your data: copy over `roms\`, `nvram\`, `config\` and `vpx\` from the old folder if you unzipped fresh.
3. If you use Visual Pinball, run `register-vpx.exe` again so `UnSpike.Controller` points at the new `unspike-vpx.dll`.

## Folder layout

```
unspike.exe                 runtime (also usable from other front ends)
unspike-launcher.exe        launcher
unspike-vpx.dll             Visual Pinball connector (UnSpike.Controller)
register-vpx.exe            register / update / uninstall the connector
libEGL.dll, libGLESv2.dll   ANGLE (OpenGL ES on Direct3D 11)
runtime\guest\              UnSpike's ARM guest libraries
roms\                       your card images
nvram\<id>\                 each machine's NVRAM, settings, audits (delete = factory fresh)
config\                     launcher settings, keys, MD5 cache
logs\                       last run logs
tmp\                        wiped at every start
vpx\                        tables prepared for Visual Pinball
licenses\                   third-party licences
README.txt                  short notes shipped in the zip
```

## Troubleshooting

| Symptom | What to try |
|---|---|
| Game listed as *unknown* or *MD5 mismatch* | Wrong or modified image, or a version UnSpike does not list yet. Check size and MD5 against the README. |
| Black screen / no video | Install the Media Feature Pack on Windows N. |
| `libEGL.dll` / `libGLESv2.dll` missing | Restore them from the release zip next to `unspike.exe`. |
| VPX table does not start the game | Run `register-vpx.exe /status`, then Install or Update; open the `*(UnSpike).vpx` copy, not the original. |
| Screen window off-screen or the wrong size | Delete `nvram\<id>\unspike\screen.ini` to get the default place back. A saved position on a monitor that is gone is ignored automatically. |
| F1 / F2 do nothing under VPX | Click the screen window first; Visual Pinball has the keyboard. |
| Esc does nothing while playing a VPX table | Esc-to-quit is for Test mode only; close the table in Visual Pinball. |

Logs: `logs\<id>.log` for the game, `logs\vpx.log` for the connector, `%TEMP%\unspike-vpx.log` for the table side.

## Building from source

For developers: see [Building](../README.md#building) in the README. Maintainers publish a GitHub release with:

```sh
# Git Bash, from the repo root, with local.mk set up
tools/release.sh 0.2.0
```

That bumps `src/version.h`, builds (`make full zip`), tags `v0.2.0`, pushes, and creates the GitHub release with `UnSpike-0.2.0.zip` and a changelog. Details are in the script header (`tools/release.sh`).
