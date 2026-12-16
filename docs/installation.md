# Installing UnSpike

UnSpike is a portable Windows program: unzip it, add your own SPIKE 2 card images, and play. Nothing is installed into Program Files, and nothing is written outside its folder, except the registration of its Visual Pinball connector for your Windows user.

Most players use UnSpike with [Visual Pinball X](https://github.com/vpinball/vpinball): the table is the playfield, UnSpike runs the card's game in place of Visual PinMAME, and the backbox LCD opens in UnSpike's own window beside the table. A playfield panel, as on Star Wars Limited Edition, is drawn on the table. This guide follows that path. UnSpike also runs a game on its own, without Visual Pinball, in its screen window with the keyboard as the cabinet buttons: see [Without Visual Pinball](#4-without-visual-pinball).

> Use only images of SD cards you own. UnSpike ships no Stern code, images or data. Stern and SPIKE are trademarks of Stern Pinball, Inc.; UnSpike is not affiliated with or endorsed by Stern Pinball.

## Requirements

| | |
|---|---|
| OS | 64-bit Windows 10 or 11 |
| Rights | No administrator needed to run a game |
| Card images | Raw copies of SPIKE 2 SD cards you own (`.raw` / `.img`) |
| Videos | Windows Media Foundation H.264. On Windows **N** editions, install Microsoft's [Media Feature Pack](https://support.microsoft.com/topic/media-feature-pack-list-for-windows-n-editions); without it games still run, without video |
| Visual Pinball | [Visual Pinball X](https://github.com/vpinball/vpinball) **64-bit**, to play on a table (the usual way). Without it, games run in UnSpike's own window |
| Tables | A supported table for each game, downloaded from its authors (see the [README](../README.md#status)) |

## 1. Download

1. Open the [Releases](https://github.com/mGGk-fr/unspike-emulator/releases) page.
2. Download `UnSpike-<version>.zip` from the latest release (for example `UnSpike-1.3.0-beta.1.zip`).
3. Unzip it somewhere convenient, for example next to your Visual Pinball tables. You get one top folder, `UnSpike-<version>\`.

The zip never contains card images. Those stay on your machine.

## 2. Add a game and its table

### With the wizard (recommended)

Start `unspike-launcher.exe` and open **Add game**. The wizard has four steps, with a progress bar, the current phase and a report of the finished steps for everything it does:

1. **Game**: pick one of the games UnSpike runs. *ready* means its card image is already in `roms\`.
2. **Card image**: **Open the download page** (Stern's [SD card images](https://www.sternpinball.com/support/sd-cards/) page), download the file the wizard names (for example `jaws_le-1_02_0.Release.16G.sdcard.raw.zip`; Premium and LE editions often share one file), then **Extract a .zip** and choose it. To use an image you already have (extracted before, or read from your own SD card), choose **Copy an image** instead. UnSpike streams the image out of the zip into `roms\`, checking its MD5 on the way (size, speed and time left are shown), and keeps it only if it is exactly the card it expects. When the card is already in `roms\`, this step has nothing to do.
3. **Table**: **Open the download page** of the table, download it, then **Choose the downloaded .vpx**. UnSpike only reads it and writes a prepared copy in `vpx\` (only the tables made for that card are accepted), and registers `UnSpike.Controller` for your Windows user. (**Skip** only if you will play without Visual Pinball.)
4. **Done**: the path of the prepared `.vpx`, with **Open folder** and **Copy path**.

The `.zip` is read with Windows' own `tar.exe` (Windows 10 1803 and later). If an archive uses a compression it cannot read, extract it with 7-Zip or Explorer and choose the `.raw` inside.

### By hand

1. Open the `roms\` folder inside UnSpike and copy your SPIKE 2 card images there (`.raw` or `.img`). The file name does not matter: UnSpike recognises a card by its size and MD5. Typical sizes today:

   | Card | Size (bytes) |
   |---|---|
   | 8 GB | 7,861,174,272 |
   | 16 GB (JAWS, Foo Fighters, James Bond, John Wick, Rush) | 15,494,807,552 |
   | 32 GB (Metallica Remastered) | 30,359,420,928 |

2. Start `unspike-launcher.exe`. It creates `nvram\`, `config\`, `logs\` and `tmp\` if they are missing, then scans `roms\`. The first MD5 check of a card takes a few seconds (longer for 16 and 32 GB); the result is cached in `config\romcache.ini`. Check that the card shows as *ready* in **Test**.
3. **Config › Prepare table**, then pick your copy of a supported table. The original is only read. UnSpike writes `vpx\<name> (UnSpike).vpx` and registers `UnSpike.Controller` for your Windows user (HKCU; no elevation for Prepare table).

Which titles UnSpike knows, which reach attract mode, and which table goes with each card are listed in the [README](../README.md#status). An image whose MD5 is unknown or mismatched shows as *unknown* / *MD5 mismatch* and will not start. Each table is matched to one release: **Prepare table** refuses another release rather than patching it wrongly.

## 3. Play in Visual Pinball X

1. Open the prepared `vpx\<name> (UnSpike).vpx` in Visual Pinball X **64-bit** (not the original table).
2. The game starts with the table; the backbox LCD opens in UnSpike's screen window, always on top. A machine that also has a playfield panel (Star Wars Limited Edition) draws that panel on the table, not in a second window. Closing the table stops the game.
3. The screen window is borderless: drag anywhere to move it, drag the edges to resize, double-click to maximize. Its place and size are remembered per game (in `nvram\<id>\unspike\screen.ini`, so emptying the NVRAM resets them).
4. The keyboard stays with Visual Pinball. Click the screen window once before using **F1** (the FPS / CPU / RAM panel) or **F2** (the quick guide).

At a game's first start a quick guide covers the screen: how to move it, the shortcuts, Stern's service menu on a fresh machine and the volume keys. Press **F2** to hide it; F2 brings it back at any time.

A new machine (empty NVRAM) can stop in Stern's service menu: move with `8` / `9`, confirm with `0`, go back with `7` (default keys). Many machines open on a **Guided Setup** list instead (language, country, pricing...). There the right flipper (Right Shift) moves down the list and `1` (Start) selects. To keep the factory settings, go down to **Save & Exit** and press `1`. Watch the highlighted line: once a line is opened, the flippers change its value instead. Left alone, the list can close by itself without saving.

### Backglass and cabinet toys (DOF)

A ROM table (Godzilla, Metallica, Turtles, The Beatles, Star Wars Limited Edition) starts B2S.Server beside the game, as with Visual PinMAME. Its `.directb2s` backglass shows, and the table script's own DOF calls reach B2S.Server's DirectOutput. A scripted tribute starts its own B2S.Server as before. Visual Pinball's **ForceDisableB2S** setting turns both off.

On a cabinet, **Config › Cabinet toys (DOF)** has UnSpike drive DOF itself. The toys then follow the machine: its coils, lamps and switches, under the original ROM's numbers, so your DOF Config Tool settings for that ROM apply. It works with Visual Pinball 10.8 and 10.9 alike:

- With VPX 10.9, UnSpike uses its **libdof** (`plugins\dof\dof64.dll`) and the `directoutputconfig\` folder of `[Plugin.DOF] DOFPath`, else of `%APPDATA%\VPinballX\10.9`.
- Without it, UnSpike uses **DirectOutput**, if that is installed and registered.
- With VPX 10.8, you can still use a VPX 10.9 libdof: give its path as `dll` in `config\launcher.ini`.

```ini
[dof]
backend = auto          ; off (default) | auto | libdof | legacy (DirectOutput)
dll = D:\VPX 10.9\plugins\dof\dof64.dll   ; optional
b2s_backglass = on      ; off = Config › No backglass with DOF (a fallback)
```

Only one program may drive the cabinet. While UnSpike drives DOF, the backglass stays on, but B2S.Server loads no plugin for UnSpike's tables. Its own DirectOutput plugin (`Plugins64\DirectOutput`) is then not a second driver. The switch is `ArePluginsOn` in `vpx\B2STableSettings.xml`, beside the prepared tables. Your other tables keep their B2S settings. UnSpike leaves the cabinet to the existing setup when:

- that file cannot be changed;
- VPX 10.9 has both `[Plugin.DOF]` and `[Plugin.B2S]` enabled.

Turn on **Config › No backglass with DOF** only if your B2S.Server ignores that setting. `logs\vpx.log` says which DOF started, or why none did. Prepared scripted tributes need **Update** on the Tables page to follow UnSpike's DOF.

After moving or copying the UnSpike folder, run `register-vpx.exe` once (UAC) so that `UnSpike.Controller` points at its new place. It can Install, Update, Reinstall or Uninstall. Shortcuts: `register-vpx.exe /install`, `/u`, `/status`.

## 4. Without Visual Pinball

UnSpike can also run a game on its own, in its screen window, with the keyboard as the cabinet buttons. It is handy to check a card, or to set a machine up in Stern's service menu.

1. Start `unspike-launcher.exe`.
2. Open **Test**, select a game marked *ready*, and press **Start** (or double-click it).
3. The game's screen opens as above. **Esc** stops the run; **F1** and **F2** work as above.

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

**Config** also holds the game screen, splash screen, mains frequency (50/60 Hz), CPU engine and log options. They apply at the next start, with or without Visual Pinball. **Azahar CPU engine** runs the game with `unspike-azahar.exe` (Azahar's dynarmic) instead of `unspike.exe` (Vita3K's, the default); if that exe is not in the folder, `unspike.exe` is used.

## 5. Updating

1. Download the newer `UnSpike-<version>.zip` and unzip it to a **new** folder (or replace the program files in place).
2. Keep your data: copy over `roms\`, `nvram\`, `config\` and `vpx\` from the old folder if you unzipped fresh.
3. Run `register-vpx.exe` again so that `UnSpike.Controller` points at the new `unspike-vpx.dll`. The launcher checks this when it starts: if the registered DLL is another folder's, it explains how to update it and offers to do it for you.

## Folder layout

```
unspike.exe                 runtime (also usable from other front ends)
unspike-launcher.exe        launcher
unspike-vpx.dll             Visual Pinball connector (UnSpike.Controller)
unspike-dof.exe             cabinet toys' host (DOF), when Config turns it on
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
| Esc does nothing while playing a VPX table | Esc stops Test runs only; close the table in Visual Pinball. |
| Cabinet toys stay still | Check **Config › Cabinet toys (DOF)**, then the `DOF for ...` line in `logs\vpx.log`: it names the backend or why there is none (B2S.Server's DirectOutput plugin, Plugin.DOF, no DOF found). |
| No backglass | B2S.Server must be installed and registered; **Config › No backglass with DOF** and Visual Pinball's ForceDisableB2S turn it off. |

Logs: `logs\<id>.log` for the game, `logs\vpx.log` for the connector, `%TEMP%\unspike-vpx.log` for the table side.

## Building from source

For developers: see [Building](../README.md#building) in the README. Maintainers publish a GitHub release with:

```sh
# Git Bash, from the repo root, with local.mk set up
tools/release.sh 0.2.0
```

That bumps `engine/version.h`, builds (`make full zip`), tags `v0.2.0`, pushes, and creates the GitHub release with `UnSpike-0.2.0.zip` and a changelog. Details are in the script header (`tools/release.sh`).
