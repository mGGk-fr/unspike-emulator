<p align="center">
  <img src="assets/logo.png" alt="UnSpike logo" width="480">
</p>

<p align="center">
  <a href="https://github.com/mGGk-fr/unspike-emulator"><img src="https://img.shields.io/badge/GitHub-unspike-181717?logo=github&logoColor=white" alt="UnSpike on GitHub"></a>
  <a href="https://discord.gg/XrZ72e62NZ"><img src="https://img.shields.io/badge/Discord-%23unspike--emulator-5865F2?logo=discord&logoColor=white" alt="Ballzy Discord, #unspike-emulator"></a>
</p>

# UnSpike

> [!IMPORTANT]
> # 🚀 UnSpike is moving forward as Kiki Pinball!
>
> Development of **UnSpike has come to an end**, as we are now joining forces under a new project: **[Kiki Pinball](https://kiki-pinball.com/)**.
>
> This is not a failure or a step backwards. Quite the opposite! This marks the beginning of a new chapter, bringing together developers and their expertise to build a more unified, accessible and standardized approach to emulating modern pinball platforms.
>
> Initially focused on **Stern Spike 2**, Kiki Pinball aims to expand support to additional platforms very soon.
>
> The project is now developed by a new team, including myself, working together to share knowledge, improve existing technologies and build a common foundation for the future of modern pinball emulation.
>
> **Where to find us?**
>
> - 🌐 Website: https://kiki-pinball.com/
> - 💬 Discord: [Virtual Pinball Chat](https://discord.com/invite/virtual-pinball-chat-652274650524418078)
> - 📢 Discussions: `#spike-kiki`
>
> Thank you to everyone who supported, tested and contributed to UnSpike. Everything we learned along the way will help shape what comes next.
>
> **UnSpike was just the beginning. Stay tuned! ❤️**

**UnSpike** runs Stern SPIKE 2 pinball software on 64-bit Windows 10/11 from an image of an SD card you own. It needs no virtual machine, no WSL and no administrator rights. It can also drive a [Visual Pinball X](https://github.com/vpinball/vpinball) table as the game's playfield, in place of [Visual PinMAME](https://github.com/vpinball/pinmame).

- `unspike.exe` is the runtime. It runs the card's ARM Linux programs inside a normal Windows process.
- `unspike-launcher.exe` is the launcher. It finds your card images, starts a game and holds the settings and keys.
- `unspike-vpx.dll` is the Visual Pinball connector. It provides `UnSpike.Controller`, a COM object that a table script drives like `VPinMAME.Controller`.

> UnSpike contains no Stern Pinball code, images or data, and never will. Card images stay on the user's machine. Stern and SPIKE are trademarks of Stern Pinball, Inc. UnSpike is not affiliated with or endorsed by Stern Pinball.

---

## Contents

- [How it works](#how-it-works)
- [Status](#status)
- [UnSpike and spike2-vpx](#unspike-and-spike2-vpx)
- [Installation](#installation)
- [Using UnSpike](#using-unspike)
- [Visual Pinball X](#visual-pinball-x)
- [Building](#building)
- [Repository layout](#repository-layout)
- [Adding a card or a table](#adding-a-card-or-a-table)
- [Community](#community)
- [Rules for contributors](#rules-for-contributors)
- [Credits and licences](#credits-and-licences)

---

## How it works

A SPIKE 2 game is a dynamically linked **armhf (32-bit ARM) Linux** program, plus its libraries, assets and videos. They are spread over three partitions of the machine's SD card. UnSpike runs that program unchanged, in user mode:

| Layer | What UnSpike does | Source |
|---|---|---|
| CPU | ARMv7 (ARM, Thumb, VFP, NEON) is recompiled to x64 by [dynarmic](https://github.com/Vita3K/dynarmic) (Vita3K's fork; [Azahar's](https://github.com/azahar-emu/dynarmic) as an option, `unspike-azahar.exe`) | `engine/cpu.cpp` |
| Loader | It loads the card's own `ld-linux` and libc. No library is replaced, except the ones UnSpike adds below. | `engine/loader.cpp` |
| Linux | Linux system calls are translated to Win32: files, `mmap`, threads and futexes, clocks, signals, sockets, `/proc` | `engine/syscall.cpp`, `engine/proc.cpp`, `engine/memory.cpp`, `engine/timer.cpp` |
| Files | The card's ext4 and FAT partitions are read straight from the image. Writes go to a per-machine upper layer (`nvram\<id>\`), and `/tmp`, `/run` and `/dev/shm` are volatile. | `engine/lowerfs.cpp`, `engine/vfs.cpp` |
| Hardware | The display processor, NVRAM and node-board bus are simulated by `hwshim.so`, an ARM library from spike2-vpx loaded with `LD_PRELOAD` | built by `tools/build-guest.sh` |
| Screen | The game's GLES calls go through a guest-side bridge into a host window, drawn with [ANGLE](https://chromium.googlesource.com/angle/angle) (GLES on Direct3D 11) | `engine/display.cpp`, `guest/` |
| Video | The game's H.264 clips are decoded by [FFmpeg](https://ffmpeg.org) (LGPL), on the graphics card when it can | `engine/video.cpp` |
| Sound | The game's PCM is played through WASAPI | `engine/audio.cpp` |
| Cabinet | Keyboard keys become the cabinet's switches (flippers, start, coin door, service buttons) | `engine/input.cpp`, `engine/keys.h` |

Switch, lamp and coil states are exchanged through the same shared blocks spike2-vpx uses (`/dev/shm/padsw` and `/dev/shm/padled`). That keeps the Visual Pinball side compatible with spike2-vpx's tables and maps.

The phase-0 study that chose this design over a QEMU virtual machine is in [`phase0-rapport.md`](phase0-rapport.md) (in French). The project brief is in [`BRIEF.md`](BRIEF.md).

## Status

Version **1.3.0-beta.2**. These card images are known (`compat/roms.ini`). A card is recognised by its size and MD5, whatever its file name.

| Pinball name | ROM image | Table link |
|---|---|---|
| **Aerosmith** (Pro) — runs | `aerosmith-1_16_0.Release.8G.sdcard.raw`<br>v1.16.0, MD5 `3ddd330d45894b848f2c606a715e7e80` | [*Aerosmith Pro Sterntribute 2017* 1.02 with VR](https://vpuniverse.com/files/file/13403-aerosmith-pro-sterntribute-2017-v102zip-with-vr/) by Allknowing2012 (VPUniverse) |
| **Batman 66** — runs | `batman-1_14_0.Release.8G.sdcard.raw`<br>v1.14.0, MD5 `4b448cd37e796c187db6285dcfd062c8` | [*Batman 66* 1.1.0](https://vpuniverse.com/files/file/6868-batman-66-stern-tribute/) by Daphishbowl and Mr H. (VPUniverse), tested |
| **The Beatles** — runs | `beatles-1_29_0.Release.8G.sdcard.raw`<br>v1.29.0, MD5 `e162134cf2073a3987d4ea4e7ab23e65` | [*The Beatles (Original 2018)* v007](https://vpuniverse.com/files/file/27903-the-beatles/) by an unnamed author (VPUniverse). The page lists 1.0.0: take v007 from its version history. |
| **Black Knight: Sword of Rage** (Limited Edition) — runs | `sword_of_rage_le-1_19_0.Release.8G.sdcard.raw`<br>v1.19.0, MD5 `4ef63fee7791d9fb9dc5fb5a9917f98e` | [*Black Knight Sword Of Rage LE*](https://vpuniverse.com/files/file/32118-black-knight-sword-of-rage-stern-2019/) by Vinch52 / Meakin68 (VPUniverse) |
| **Deadpool** (Pro) — runs | `deadpool_pro-1_16_0.Release.8G.sdcard.raw`<br>v1.16.0, MD5 `da6bad2e4d08330250667eb1cf94fae8` | [*JP's Deadpool* 7.0.1, 7.0.0 or 6.1.0](https://www.vpforums.org/index.php?app=downloads&showfile=15967) by jpsalas (VPForums), or masonm's [*Deadpool v610 nfozzy Color Rush* 1.0.0](https://vpuniverse.com/files/file/28212-deadpool-v610-nfozzy-color-rush/) (VPUniverse) |
| **Foo Fighters** (Limited Edition) — runs | `foo_fighters_le-1_05_0_spike2.Release.16G.sdcard.raw`<br>v1.05.0, MD5 `c54e35b04917c533970cb354ed36f80d` | [*JP's Foo Fighters* 0.5.0](https://www.vpforums.org/index.php?app=downloads&showfile=19519) by jpsalas (VPForums) |
| **Foo Fighters** (Pro) — runs | `foo_fighters_pro-1_05_0_spike2.Release.16G.sdcard.raw`<br>v1.05.0, MD5 `6198223396cebc8ea19fefdd54fcd8b3` | [*JP's Foo Fighters* 0.5.0](https://www.vpforums.org/index.php?app=downloads&showfile=19519) by jpsalas (VPForums) |
| **Godzilla** (Limited Edition) — runs | `godzilla_le-1_17_0_spike2.Release.8G.sdcard.raw`<br>v1.17.0, MD5 `41efb9247472242595f2128de2756001` | [*Godzilla Limited Edition* v2.6](https://vpuniverse.com/files/file/8449-godzilla-limited-edition/) by marty02 (VPUniverse), or marty02's [*Godzilla 70th Anniversary Premium* v3.1](https://vpuniverse.com/files/file/26391-godzilla-70th-anniversary-premium/) (VPUniverse) |
| **Godzilla** (Limited Edition) — runs | `godzilla_le-1_16_0_spike2.Release.8G.sdcard.raw`<br>v1.16.0, MD5 `e5a13f9507237eeb774a59ab64199931` | [*Godzilla Limited Edition* v2.6](https://vpuniverse.com/files/file/8449-godzilla-limited-edition/) by marty02 (VPUniverse), tested, or marty02's [*Godzilla 70th Anniversary Premium* v3.1](https://vpuniverse.com/files/file/26391-godzilla-70th-anniversary-premium/) (VPUniverse) |
| **Guardians of the Galaxy** (Limited Edition) — runs | `guardians_le-1_15_0.Release.8G.sdcard.raw`<br>v1.15.0, MD5 `e2c5a1439dfe370c660869ccd54931b6` | [*Guardians of the Galaxy* 2.1.1](https://vpuniverse.com/files/file/6127-guardians-of-the-galaxy/) by Pincredibles (VPUniverse), or JoeShmoee's [*Guardians of the Galaxy (Mod)* 1.1.0](https://vpuniverse.com/files/file/33014-guardians-of-the-galaxy-mod/) (VPUniverse) |
| **Guardians of the Galaxy** (Pro) — runs | `guardians-1_15_0.Release.8G.sdcard.raw`<br>v1.15.0, MD5 `f0e93edbd011bd500e646cdbfea5e29b` | [*Guardians of the Galaxy* 2.1.1](https://vpuniverse.com/files/file/6127-guardians-of-the-galaxy/) by Pincredibles (VPUniverse), or JoeShmoee's [*Guardians of the Galaxy (Mod)* 1.1.0](https://vpuniverse.com/files/file/33014-guardians-of-the-galaxy-mod/) (VPUniverse) |
| **Iron Maiden: Legacy of the Beast** (Limited Edition) — runs | `iron_maiden_le-1_18_0.Release.8G.sdcard.raw`<br>v1.18.0, MD5 `257fa083df8f7888fa0a11e1c12c43aa` | [*Iron Maiden Legacy of the Beast* VPW 1.0.12](https://vpuniverse.com/files/file/12603-iron-maiden-legacy-of-the-beast-original-2022-vpw/) by Team Hackjob + VPW (VPUniverse) |
| **James Bond 007** (Limited Edition) — runs | `james_bond_le-1_06_0.Release.16G.sdcard.raw`<br>v1.06.0, MD5 `9c1f42176808e0ee50e07560adca6950` | [*BOND* 4.3](https://vpuniverse.com/files/file/11827-bond-60-th/) by marty & jpsalas (VPUniverse) |
| **James Bond 007** (Pro) — runs | `james_bond_pro-1_06_0.Release.16G.sdcard.raw`<br>v1.06.0, MD5 `29479077e980afd8d9835f815ff60fd8` | [*BOND* 4.3](https://vpuniverse.com/files/file/11827-bond-60-th/) by marty & jpsalas (VPUniverse) |
| **JAWS** (Limited Edition) — runs | `jaws_le-1_02_0.Release.16G.sdcard.raw`<br>v1.02.0, MD5 `a1b1af33768975dc7a53d6e23e8af39b` | [*JAWS 50th Anniversary* 3.2](https://vpuniverse.com/files/file/25943-jaws_50th_anniversary/) by JPSalas & marty (VPUniverse) |
| **JAWS** (Pro) — known card | `jaws_pro-1_02_0.Release.16G.sdcard.raw`<br>v1.02.0, MD5 `4cd8a2f46d64421cabe201c351011622` | — |
| **John Wick** (Limited Edition) — runs | `john_wick_le-1_02_0.Release.16G.sdcard.raw`<br>v1.02.0, MD5 `72a2aaab0b57df916a6b7175b5a1652b` | [*John Wick* 3.0](https://vpuniverse.com/files/file/32204-john-wick-legend/) by JPSalas & marty (VPUniverse) |
| **John Wick** (Pro) — runs | `john_wick_pro-1_02_0.Release.16G.sdcard.raw`<br>v1.02.0, MD5 `e2b0288be15c912d2e97faa71fa29277` | [*John Wick* 3.0](https://vpuniverse.com/files/file/32204-john-wick-legend/) by JPSalas & marty (VPUniverse) |
| **Jurassic Park** (Limited Edition) — runs | `jurassic_park_le-1_16_0.Release.8G.sdcard.raw`<br>v1.16.0, MD5 `fa48aa2eb9cf7da40199857e7ecbf557` | [*Jurassic Park Pro Le* 4.02](https://vpuniverse.com/files/file/20502-jurassic-park-pro-le/) by JPSalas & marty (VPUniverse), or RebelB's [*Jurassic Park 30TH LE Tribute* 2.0](https://vpuniverse.com/files/file/20485-jurassic-park-30th-le-stern-2023-tribute/) (VPUniverse) |
| **Jurassic Park** (Pro) — runs | `jurassic_park_pro-1_16_0.Release.8G.sdcard.raw`<br>v1.16.0, MD5 `d84789f005804204e3065f29e9bf9992` | [*Jurassic Park Pro Le* 4.02](https://vpuniverse.com/files/file/20502-jurassic-park-pro-le/) by JPSalas & marty (VPUniverse), or RebelB's [*Jurassic Park 30TH LE Tribute* 2.0](https://vpuniverse.com/files/file/20485-jurassic-park-30th-le-stern-2023-tribute/) (VPUniverse) |
| **The Mandalorian** (Limited Edition) — runs | `mando_le-1_45_0.Release.8G.sdcard.raw`<br>v1.45.0, MD5 `c84b5b6c191c7531c4a612a031e4aac9` | [*The Mandalorian* script v4.0](https://vpuniverse.com/files/file/16087-the-mandalorian/) by marty & jpsalas (VPUniverse) |
| **Metallica Remastered** — runs | `metallica_spike-1_05_0_spike2.Release.32G.sdcard.raw`<br>v1.05.0, MD5 `2cc18a62f5bfa87a539846f461eb57c8` | [*Metallica Premium Monsters* VPW 2.0.2](https://vpuniverse.com/files/file/6058-metallica-premium-monsters-stern-2013-vpw-mod/) by VPW (VPUniverse) |
| **The Munsters** (Pro) — runs | `munsters_pro-1_28_0.Release.8G.sdcard.raw`<br>v1.28.0, MD5 `ade55d0c7fae714e845c34704c4ad396` | [*Munsters (Original 2020)* 1.05](https://vpuniverse.com/files/file/10068-munsters-original-2020-105vpx/) by Allknowing2012 (VPUniverse), or burger's [*The Munsters Pro MOD* 1.0.0](https://vpuniverse.com/files/file/33195-the-munsters-prooriginal-2020-mod/) (VPUniverse) |
| **Rush** (Limited Edition) — runs | `rush_le-1_19_0.Release.16G.sdcard.raw`<br>v1.19.0, MD5 `82bdd6df8cc2fc2fd2eb6da0e4c3ac45` | [*Rush LE Tribute* 2.0.2](https://vpuniverse.com/files/file/32514-rush-le-tribute-20/) by drhotwing (VPUniverse) |
| **Star Wars** (Limited Edition) — runs | `star_wars_le-1_31_0.Release.8G.sdcard.raw`<br>v1.31.0, MD5 `2a10f29370daf7c01370987eafa34e88` | [*Star Wars LE (Stern 2017)* v0.9.1](https://vpuniverse.com/files/file/33760-star-wars-le-stern-2017-v09-vr-tfc-mod-pinmame-nfozzyvpx/) by TreeFarmerCharlie, llyrric and Dazz (VPUniverse) |
| **Star Wars** (Pro) — runs | `star_wars_pro-1_31_0.Release.8G.sdcard.raw`<br>v1.31.0, MD5 `1a69b9a395307a44e35af4c9ec7a279c` | [*Star Wars (Stern layout)*, build of July 13, 2025](https://vpuniverse.com/forums/topic/6988-star-wars-2017-stern-inspired/page/2/) by Llyrric (VPUniverse forums) |
| **Stranger Things** (Limited Edition) — known card | `stranger_things_le-1_13_0.Release.8G.sdcard.raw`<br>v1.13.0, MD5 `3329984fbdb04e58fa120024f7ca1873` | — |
| **Teenage Mutant Ninja Turtles** (Limited Edition) — known card | `turtles_le-1_59_0.Release.8G.sdcard.raw`<br>v1.59.0, MD5 `846e8eefd3cdd5ca1cc1b6e68fa6cf8a` | — The card boots, but no game starts on it yet: the v2.86d table plays with the Pro card. |
| **Teenage Mutant Ninja Turtles** (Pro) — runs | `turtles_pro-1_59_0.Release.8G.sdcard.raw`<br>v1.59.0, MD5 `2afb796c83325b373148010484e51d8c` | [*TMNT (Stern–Data East mash-up)* v2.86d](https://vpuniverse.com/files/file/22296-teenage-mutant-ninja-turtles-stern-data-east-remix-v286-table/) by Bigus / Cheese3075 (VPUniverse) |
| **Venom** (Pro) — known card | `venom_pro-1_07_0.Release.8G.sdcard.raw`<br>v1.07.0, MD5 `d8fc6a20b1a176ab4a3f435db6b65678` | — |

The file name is only a hint: UnSpike matches the image by size (7,861,174,272 bytes for the 8 GB cards, 15,494,807,552 for the 16 GB JAWS, Foo Fighters, James Bond, John Wick and Rush cards, 30,359,420,928 for the 32 GB Metallica Remastered card) and MD5. The tables belong to their authors; UnSpike ships none.

SPIKE 3 cards are not supported: their partitions are encrypted with a key kept inside the machine.

**Tables.** The patcher has all 34 table maps of spike2-vpx 0.8.5 built in, for 19 Stern games, plus the Dungeons & Dragons LE map, which is not listed: like spike2-vpx, UnSpike carries it for a private fan table that has no public release. Star Wars LE's map is UnSpike's own, for the VPMU table on the LE card: the backbox stays in UnSpike's window, and the playfield panel (the machine's second display) is drawn on the table. UnSpike also switches off the TMNT LE maps (the v2.86d table for the LE card, and Msaint30's TMNT LE with Glider): the LE card starts no game yet, so the TMNT mash-up is prepared for the Pro card only. Every patch was checked against spike2-vpx's own Python patchers: same script and objects out, batched controller calls included. A title plays once its card image is in `compat/roms.ini` too, and today all 19 do. Stranger Things LE, Venom Pro and JAWS Pro are recognised cards without a table map.

| Stern game | Table release | Kind |
|---|---|---|
| Aerosmith (Pro) | Aerosmith Pro Sterntribute 2017 1.02 with VR | tribute |
| Batman ’66 | Batman 66 1.1.0 | tribute |
| The Beatles | The Beatles v007 | ROM table |
| Black Knight: Sword of Rage (LE) | Black Knight Sword Of Rage LE | tribute |
| Deadpool (Pro) | JP’s Deadpool 7.0.1, 7.0.0 or 6.1.0, or its Color Rush mod 1.0.0 | tribute |
| Foo Fighters (Pro, LE) | JP’s Foo Fighters 0.5.0 | tribute |
| Godzilla (LE) | Godzilla Limited Edition v2.6, or Godzilla 70th Anniversary Premium v3.1 | ROM table |
| Guardians of the Galaxy (Pro, LE) | Guardians of the Galaxy 2.1.1, or its Mod 1.1.0 by JoeShmoee | tribute |
| Iron Maiden: Legacy of the Beast (LE) | Iron Maiden (Original 2022) VPW 1.0.12 | tribute |
| James Bond 007 (Pro, LE) | BOND for Visual Pinball X 4.3 | tribute |
| JAWS (LE) | JAWS 50th Anniversary 3.2 | tribute |
| John Wick (Pro, LE) | John Wick 3.0 | tribute |
| Jurassic Park (Pro, LE) | Jurassic Park Pro Le 4.02, or Jurassic Park 30TH LE Tribute 2.0 | tribute |
| The Mandalorian (LE) | The Mandalorian, script v4.0 | tribute |
| Metallica Remastered | Metallica Premium Monsters VPW 2.0.2 | ROM table |
| The Munsters (Pro) | Munsters (Original 2020) 1.05, or The Munsters Pro MOD 1.0.0 | tribute |
| Rush (LE) | Rush LE Tribute 2.0.2 | tribute |
| Star Wars 2017 (Limited Edition) | Star Wars LE (Stern 2017) v0.9.1 | ROM table |
| Star Wars 2017 (Pro) | Llyrric’s Stern-layout build of July 13, 2025 | tribute |
| Teenage Mutant Ninja Turtles (Pro) | TMNT (Stern–Data East mash-up) v2.86d | ROM table |

Msaint30's TMNT LE with Glider (spike2-vpx's patch of the TMNT mash-up with a glider built in) is switched off in UnSpike until the LE card starts a game: its map and the merge it needs (`engine/vpx/vpxmerge.cpp`, the port of `vpxmerge.py`) are built in, but the launcher does not offer it (`kSwitchedOff` in `engine/vpx/patch_table.cpp`).

A *ROM table* was built for another machine's ROM and is rewired to the SPIKE 2 game. A *tribute* is a scripted table: its script stays as a shadow game while the real game plays. spike2-vpx's [Supported Tables](https://github.com/ajbergh/spike2-vpx/blob/main/Docs/Supported-Tables.md) page has the download links.

Not done yet:
- table maps for Stranger Things, Venom and JAWS Pro;
- scores and game state for outside clients;
- CPU cost tuning.

## UnSpike and spike2-vpx

Two approaches to the same goal: playing the game from your own SPIKE 2 card in a Visual Pinball table. [spike2-vpx](https://github.com/ajbergh/spike2-vpx) by A. J. Bergh hosted the card in a WSL 2 Linux runtime up to 0.7.2; since 0.8.0 it runs natively on Windows too, on `s2v-engine.exe`, UnSpike 1.0.0's engine with spike2-vpx's own patch, and it has a Linux build. UnSpike reuses spike2-vpx's table maps and hardware shim.

| | UnSpike | spike2-vpx |
|---|---|---|
| How the game runs | The card's ARM programs are recompiled to x64 (dynarmic) inside one Windows process; Linux system calls are translated to Win32 | The same engine (`s2v-engine.exe`, UnSpike 1.0.0 patched); 0.7.x and earlier used a Linux runtime in WSL 2 |
| Systems | Windows 10/11 64-bit | Windows 10 build 19044+ x64; Linux x64 (VPX 10.9 plugin) |
| Administrator rights | Not used; the VPX connector is registered for the current user | Not needed: a per-user installation |
| Installation | A folder to unzip; it can be moved or copied | A Windows installer (unsigned), or a Linux archive |
| Card image | Read in place from `roms\`; recognised by size and MD5 | A `.raw` is read in place, a ZIP is unpacked into a sparse cache; option to get the image from Stern |
| Visual Pinball X connector | `UnSpike.Controller` | `Spike2Vpx.Controller` |
| Tables mapped | 19 titles (38 maps): the same 34 as spike2-vpx 0.8.5, plus Star Wars LE, JoeShmoee's Guardians of the Galaxy mod (Pro and LE cards) and a Turtles Pro variant for an RGB-modded table; a title plays once its card is known (30 cards today) | 19 titles (34 maps) |
| Without Visual Pinball | The game can run alone in a window, cabinet on the keyboard | — |
| VR | — | VPX 10.8 OpenGL (OpenVR) or 10.9 BGFX (OpenXR), Stern LCD in the VR backbox |
| DOF | The machine's S/L/W and the script's E events, through libdof or DirectOutput | The same, plus cabinet buttons, shaker, Stern overlays |
| Cabinet lighting | — | Expression lighting (blades, speakers, topper) |
| Front ends | — | Launch script export (LaunchBox and others) |
| Written in | C++ | Python (Tk app), UnSpike's C++ engine and C guest libraries |
| Version | 1.3.0-beta.2 | 0.8.5 |
| Licence | MIT | MIT |

From each project's documentation, spike2-vpx v0.8.5 and UnSpike 1.3.0-beta.2.

## Installation

End users: download the release zip, run the launcher's **Add game** wizard for each game (it puts the card image in `roms\` and prepares the game's Visual Pinball table), then open the prepared table in Visual Pinball X 64-bit. Playing on a Visual Pinball table is the usual way to use UnSpike; a game also runs on its own, in UnSpike's window. Step-by-step instructions, updates and troubleshooting are in **[docs/installation.md](docs/installation.md)**.

## Using UnSpike

The program folder (`dist\`, or the release zip) is self-contained and portable:

```
unspike.exe, unspike-launcher.exe, unspike-vpx.dll, register-vpx.exe
libEGL.dll, libGLESv2.dll     ANGLE
runtime\guest\                UnSpike's ARM libraries (hwshim, GL bridge)
roms\                         your card images (raw copies of the whole SD card)
nvram\<id>\                   each machine's NVRAM, settings and audits (delete = factory fresh)
config\                       launcher settings, keys, MD5 cache
logs\<id>.log                 the last run's log
tmp\                          wiped at every start
vpx\                          tables prepared for Visual Pinball
licenses\                     component licences
```

1. Start `unspike-launcher.exe` and open **Add game**: it links to the download page, extracts the downloaded `.zip` into `roms\` while checking its MD5, then prepares the game's Visual Pinball table, with progress shown at every step. (Or copy your card image, `.raw` or `.img`, into `roms\` and use **Config › Prepare table**.) The first MD5 check of an image takes a few seconds (a little longer for a 16 GB card); the result is cached.
2. Open the prepared `vpx\<name> (UnSpike).vpx` in Visual Pinball X 64-bit. The game starts with the table, and its LCD opens in UnSpike's screen window. See [Visual Pinball X](#visual-pinball-x).
3. Without Visual Pinball: choose **Test**, select a game marked *ready* and press **Start**. Default keys follow Visual Pinball's layout. You can change them under **Config › Cabinet keys**.

   | Key | Function |
   |---|---|
   | `1` | Start |
   | `5` | Coin |
   | Left and right Shift | Flippers |
   | Left Ctrl | Lockbar / launch |
   | `7` / `8` / `9` / `0` | Service Back / Minus / Plus / Select |
   | `End` | Coin door interlock |
   | `T` | Tilt |

   On the game screen, **F1** shows the FPS / CPU / RAM panel and **F2** the quick guide (shown at a game's first start until you hide it); **Esc** stops a Test run. F1 and F2 cannot be bound to cabinet functions. The screen's position and size are remembered per game.

### Performance log

**Config › Performance log** records how a run performs. Each run writes `logs\perf\<date>-<time>-<card>.jsonl`, and a Visual Pinball run also writes `<date>-<time>-vpx.jsonl` beside it. Each file gets one line per second. The game's file records:

- frame rate, frame times and hitches (frames more than 50 ms late);
- CPU per thread (the game's threads carry the names the game gives them);
- the busiest syscalls;
- memory, page faults and I/O;
- GPU use;
- JIT activity (code invalidations, threads compiled from scratch);
- Visual Pinball's CPU, memory and GPU.

The Visual Pinball file records the table's calls to the connector, gaps between its frame polls, and Visual Pinball's busiest threads.

To read the newest run, use `python tools/perf-report.py [file or folder]`. The report covers averages, the busiest threads and syscalls, the memory trend, and a timeline. It also compares the bad seconds (a hitch, a drop below 27 fps, a late Visual Pinball frame) with the rest. The monitor costs about 3 ms of CPU a second. On the command line, the option is `--perf <file>` (or `UNSPIKE_PERF=<file>`).

### Video decoding

Game videos are decoded by FFmpeg, on the graphics card when its driver can (D3D11), and on the CPU otherwise. No Windows media pack is required. The game log says which: `[video] decoder: hardware (<card>)` or `software (<reason>)`. If the card fails on a clip, that clip switches to software. After 3 failures, the card is not used again until the game restarts. To decode on the CPU, turn off Config › Hardware video decoding (on by default). The launcher then passes `UNSPIKE_VIDEO_HW=0`. To reopen a clip on every request, as before, put `UNSPIKE_VIDEO_REOPEN=1` there. Every `UNSPIKE_` variable in that box also applies to UnSpike itself, not only to the game.

### Command line

The launcher builds this command for you. It is documented here for other front ends:

```
unspike (--tar <guest.tar> | --card <card.raw> --root-part N [--boot-part N])
        [--part N:<dir>:<guest path>]... [--overlay <host dir>:<guest path>]...
        [--upper <dir>] [--volatile <dir>] [--null-dev <path>]... [--display [--no-activate] [--splash] [--title <text>]]
        [--switches <fn>=<ids>,...] [--keys <fn>=<vk>,...]
        [--perf <file.jsonl>] [--strace] [-v] [--cwd <dir>] [--env K=V]... [--clearenv] -- <guest program> [args...]
```

`unspike-launcher --vpx <game> --handoff <file>` starts a game without a window and writes where its shared blocks are. This is how the Visual Pinball connector starts a run.

## Visual Pinball X

The connector takes the place of [Visual PinMAME](https://github.com/vpinball/pinmame): the SPIKE 2 game runs in UnSpike, the table is its playfield.

1. In the launcher, open **Config › Prepare table** and pick your copy of a supported table, or use **Add game**, which accepts only the tables made for the chosen card. The original is only read.
2. UnSpike recognises the table and checks its release and its signature (the MAC that Visual Pinball verifies). It then writes a rewired copy, `vpx\<name> (UnSpike).vpx`, signs that copy again, and registers `unspike-vpx.dll` for the current Windows user (HKCU; no administrator needed). `register-vpx.exe` in the program folder does the same on its own (it asks for administrator elevation): it detects whether `UnSpike.Controller` is already registered and whether that DLL is outdated, then offers Install, Update, Reinstall or Uninstall. Run it after moving or copying the folder (`register-vpx.exe /u` uninstalls without asking; `/install` and `/status` are also available).
3. Open the copy in [Visual Pinball X](https://github.com/vpinball/vpinball) (64-bit). The game starts with the table, and its screen opens in a window of its own. Closing the table stops the game.

There are two kinds of table, and each has its own patcher. Both are ported from spike2-vpx's Python tools.

- **ROM tables** (`*.vpxmap.json`, `engine/vpx/patch_godzilla.cpp`). The table was written for a PinMAME ROM, and its script is rewired:
  - switch numbers become SPIKE 2 ids;
  - solenoid callbacks follow the SPIKE 2 coils;
  - lamps follow their LEDs;
  - missing inserts are added as new lights.
- **Scripted tributes** (`*.shadow.json`, `engine/vpx/patch_shadow.cpp`). The table has its own rules in VBScript. That script stays as a *shadow game* for the mechanisms, animations and playfield sounds. Its switch subs are taken over by the bridge, ball creation is cut out, and the real game runs the rules, lights, coils and sound.

The table's own music and voices are replaced by silence, because the game plays the real ones.

Numbering, shared with spike2-vpx:

| Kind | Number |
|---|---|
| Switch | `1000 + id` |
| Lamp | `1000 + node × 100 + LED index` |
| Coil | the map's small number |
| Coin door service buttons | `9008`–`9011` |

### Backglass and cabinet toys (DOF)

A ROM table starts B2S.Server beside UnSpike's controller, as `controller.vbs` does with VPinMAME. Its `.directb2s` backglass shows, and the script's own `DOF n` calls (E events) reach B2S.Server's DirectOutput. B2S.Server passes nothing else from a controller other than VPinMAME. A scripted tribute keeps its own B2S.Server. Visual Pinball's **ForceDisableB2S** setting, or the table's `B2SOff`, turns both off.

**Config › Cabinet toys (DOF)** has UnSpike drive DOF itself. `unspike-dof.exe` then hears the machine's coils, lamps and switches under the original ROM's numbers (S, L and W, read backwards from the map), plus the script's E events. That works with Visual Pinball 10.8 and 10.9 alike, because the host runs in its own process:

- **libdof** is VPX 10.9's `plugins\dof\dof64.dll`. Its configuration is `directoutputconfig\` under `[Plugin.DOF] DOFPath`, else under `%APPDATA%\VPinballX\10.9`. Under VPX 10.8, give the path of a VPX 10.9 `dof64.dll` in `config\launcher.ini`.
- **DirectOutput** is the legacy framework, as registered for COM (`DirectOutput.ComObject`).

`config\launcher.ini`:

```ini
[dof]
backend = auto          ; off (default) | auto (libdof, else DirectOutput) | libdof | legacy
dll = D:\VPX 10.9\plugins\dof\dof64.dll   ; optional: libdof outside Visual Pinball's folder
b2s_backglass = on      ; off: no B2S.Server while UnSpike hosts DOF (Config › No backglass with DOF, a fallback)
```

Only one program may own the cabinet's devices. B2S.Server's own DirectOutput plugin (`Plugins64\DirectOutput`) would be a second one, so while UnSpike hosts DOF the backglass stays and its plugins go: `vpx\B2STableSettings.xml`, beside the prepared tables, says `<ArePluginsOn>0</ArePluginsOn>` (as spike2-vpx 0.8.5 does for its staged tables). The launcher writes it when DOF is on and puts it back to 1 when DOF is off. Tables elsewhere keep their own B2S settings. UnSpike does not host DOF:

- when that file cannot be changed (B2S.Server's plugin then keeps the cabinet);
- for a table outside UnSpike's `vpx\` folder while B2S.Server has that plugin;
- when VPX 10.9 has both `[Plugin.DOF]` and `[Plugin.B2S]` enabled.

The script's DOF calls then stay with B2S.Server, and `logs\vpx.log` says why. **No backglass with DOF** is only for a B2S.Server that ignores `ArePluginsOn`. The cabinet's own extras in spike2-vpx (button LEDs, shaker, Expression Lighting strips, Stern overlays) are not ported.

Logs:
- `logs\vpx.log`: the controller, DOF included (`DirectOutput.log` is in DOF's configuration folder, else in `logs\`);
- `logs\<id>.log`: the game;
- `%TEMP%\unspike-vpx.log`: the table side.

## Building

Requirements:
- Windows 10/11 x64;
- Visual Studio 2022 (C++ desktop workload) with CMake and Ninja;
- GNU make, from [Git for Windows](https://gitforwindows.org) (Git Bash) or [MSYS2](https://www.msys2.org).

The ARM guest libraries also need [LLVM](https://llvm.org) (clang and lld). No GCC and no WSL are used.

Dependencies, each in a folder of its own outside the repository:

| Variable | What |
|---|---|
| `DYNARMIC` | a [dynarmic](https://github.com/Vita3K/dynarmic) checkout (0BSD) |
| `DYNARMIC_AZAHAR` | optional: an [Azahar dynarmic](https://github.com/azahar-emu/dynarmic) checkout (0BSD), for `unspike-azahar.exe` (see below) |
| `BOOST` | [Boost](https://www.boost.org) headers (`boost_1_xx_x`, headers only) |
| `VPX` | a [spike2-vpx](https://github.com/ajbergh/spike2-vpx) checkout (MIT): the guest libraries' sources and its licence |
| `LLVM` | [LLVM](https://llvm.org) with `clang` and `lld`, for the guest libraries |
| `SYSROOT` | a folder whose `lib/` holds the card's `libc.so.6`, `libdl.so.2` and `libgcc_s.so.1`, linked against only and never copied (they come from your card: keep them out of the repository) |
| `ANGLE` | a folder with [ANGLE](https://chromium.googlesource.com/angle/angle)'s `libEGL.dll` and `libGLESv2.dll` |
| `BUILD` | the CMake build folder (default `build/`) |

Put the paths in a `local.mk` at the root. It is git-ignored. Use Windows paths with forward slashes and no spaces:

```make
BUILD    = C:/work/build/unspike
DYNARMIC = C:/work/ext/dynarmic
BOOST    = C:/work/ext/boost_1_86_0
VPX      = C:/work/ext/spike2-vpx
LLVM     = C:/work/ext/LLVM
SYSROOT  = C:/work/guest/sysroot
ANGLE    = C:/work/ext/angle
```

### The Azahar CPU engine (optional)

`unspike-azahar.exe` is the same engine built with [Azahar's dynarmic](https://github.com/azahar-emu/dynarmic) instead of Vita3K's. Turn on **Config › Azahar CPU engine** in the launcher to use it; `config\launcher.ini` then holds `jit=azahar`, which Visual Pinball's `--vpx` mode follows too. If the exe is missing, the launcher uses `unspike.exe`. The two forks cannot be linked into one exe (same namespace, same CMake targets), so the build makes a second exe: a sub-build in `<BUILD>/unspike-azahar/`.

Azahar's fork lacks one NEON instruction the games use, VADDHN/VRADDHN (Godzilla stops on it). Apply Vita3K's implementation to your checkout once:

```sh
git clone --recursive https://github.com/azahar-emu/dynarmic C:/work/ext/dynarmic-azahar
git -C C:/work/ext/dynarmic-azahar apply "$PWD/patches/dynarmic-azahar/0001-simd-Implement-VADDHN-VRADDHN.patch"
```

Then add `DYNARMIC_AZAHAR = C:/work/ext/dynarmic-azahar` to `local.mk`. CMake warns if the patch is missing.

Then:

| Command | What it does |
|---|---|
| `make` | builds `unspike.exe`, `unspike-launcher.exe`, `unspike-vpx.dll`, `register-vpx.exe` and `unspike-vpxtool.exe`, and copies the first four into `dist/` (and `unspike-azahar.exe` when `DYNARMIC_AZAHAR` is set) |
| `make guest` | rebuilds the ARM guest libraries into `dist/` |
| `make full` | builds everything: exes, guest libraries, licences, README (`dist/`'s roms, nvram, config and logs are kept) |
| `make zip` | packs the program into `release/UnSpike-<version>.zip` |
| `make clean` | cleans the build folder |

`make` refuses to run while UnSpike or the launcher is running, because Windows locks the files in use.

**Publishing a GitHub release** (maintainers), from Git Bash with `local.mk` and `gh` signed in:

```sh
tools/release.sh 0.2.0          # bump version.h, make full zip, tag v0.2.0, push, gh release + changelog
tools/release.sh 0.2.0 --dry-run
```

See the header of [`tools/release.sh`](tools/release.sh) for `--no-push`, `--skip-build` and `--notes-file`.

`unspike-vpxtool` is a development tool: `verify`, `script`, `items`, `patch <table.vpx> <out dir>`. It runs the same patcher as the launcher's button, from a console.

## Repository layout

```
engine/         unspike.exe: CPU, loader, syscalls, filesystems, screen, video, sound, input
engine/vpx/     the Visual Pinball connector and table patchers
engine/dof/     unspike-dof.exe: the DOF host the connector starts
launcher/       unspike-launcher.exe
  controller.cpp    UnSpike.Controller (COM, in-process): switches in, lamps and coils out
  register_vpx.cpp  register-vpx.exe: install / update / uninstall UnSpike.Controller
  vpxfile.cpp       read, patch and re-sign a .vpx (OLE storage, MD2 MAC)
  patch_godzilla.cpp, patch_shadow.cpp, patch_table.cpp, maps.h
guest/          small ARM sources added to the guest GL bridge
compat/         roms.ini (known cards: sizes, MD5s, partitions, switch ids; no Stern data)
compat/vpx/     table maps (from spike2-vpx, MIT) and UnSpike.vbs
tools/          build and packaging scripts, dist README; tools/ref, tools/vm, tools/strace
                and the measurement scripts are the phase-0 study's
licenses/       third-party licences shipped with the program
assets/         the UnSpike logo and icon (full size)
site/           the website (Astro): pages, layout, and the game and comparison data
```

Card metadata (`compat/roms.ini`), table maps and `UnSpike.vbs` are compiled into the executables.

### Website

The website (home, compatibility and comparison pages) is built with [Astro](https://astro.build) from `site/`. It needs [Node.js](https://nodejs.org) 20.3 or later.

```sh
cd site
npm install
npm run dev      # local preview with live reload
npm run build    # writes the static pages into site/dist
```

The game list is `site/src/data/games.js` and the comparison table `site/src/data/comparison.js`; links shared by the pages are in `site/src/data/links.js`. The pages need no JavaScript and link to each other relatively, so `site/dist/` also opens straight from the disk.

## Adding a card or a table

**A card.** Add a section to `compat/roms.ini`. It needs:
- the image's size and MD5;
- the partitions;
- the title's directory;
- the cabinet switch ids, which differ per title;
- the node boards;
- the build-specific guest variables.

The file's header documents every key. The launcher only starts images whose MD5 is listed.

**The Add game wizard's links.** `compat/wizard.ini` (compiled in as well) gives each card its `rom_url`, the download page of its image (by default `[_common] rom_url`, Stern's [SD card images](https://www.sternpinball.com/support/sd-cards/) page). Optionally, it also gives `tables`, the maps that run it (by default, the maps of its `game`), and `table_url`.

**A table.** The maps come from spike2-vpx. To take a newer release's:
1. Run `python -I tools/import-vpx-maps.py <spike2-vpx folder>`. It copies every `*.shadow.json` and `*.vpxmap.json` into `compat/vpx/`, adds the MIT credit, renames the output to `… (UnSpike).vpx` and rewrites `engine/vpx/maps_list.h`.
2. Rebuild. CMake compiles in every `compat/vpx/*.json`.

A scripted tribute's map (`*.shadow.json`) goes through `engine/vpx/patch_shadow.cpp`, the port of `vpxshadow.py`. A ROM table's map (`*.vpxmap.json`) goes through the patcher its `patcher` key names: `patch_godzilla.cpp`, `patch_beatles.cpp`, `patch_metallica.cpp` or `patch_turtles.cpp`. A map that asks for something not ported is refused rather than half-patched. Today that is only `test_shoot`, which no map uses. Port the missing part first, then check it against the Python original. `unspike-vpxtool apply <table> <map> <dir> [script]` runs one map's patcher as it is: give it and spike2-vpx's patcher the same script and the same table objects, and compare the scripts and objects they write.

## Community

Development is followed and discussed on the **Ballzy Discord**, in the **#unspike-emulator** channel: progress, test builds, new tables, bug reports and questions. Join with [discord.gg/XrZ72e62NZ](https://discord.gg/XrZ72e62NZ).

The source code is on [GitHub](https://github.com/mGGk-fr/unspike-emulator). Issues and pull requests are welcome; read the rules below first.

## Rules for contributors

- **No Stern code, image or asset** in the repository, in committed logs or in published pages: no card images, no files extracted from a card, no screenshots of game art. `.gitignore` keeps card images, tables, NVRAM and logs out, but check before committing.
- **Nothing that distributes or transforms Stern code.** UnSpike runs the user's own card as it is.
- Community tables belong to their authors. UnSpike only patches the user's own copy, and ships no tables.
- Anything downloaded goes in a folder of its own, outside the repository.
- Keep the MIT credits (D. Vanderburgh, A. J. Bergh) on everything ported from spike2-vpx or pinball-asset-decryptor.
- WSL is not a path for this project.
- The program's UI is English.
- UnSpike is designed by a human and implemented with AI. [AI.md](AI.md) explains how, and the rules for using AI in this repository.

## Credits and licences

- **[spike2-vpx](https://github.com/ajbergh/spike2-vpx)** (MIT, © A. J. Bergh), after **[pinball-asset-decryptor](https://github.com/davidvanderburgh/pinball-asset-decryptor)** (MIT, © D. Vanderburgh):
  - the guest hardware shim and GL bridge;
  - the shared-block layout;
  - the Visual Pinball controller design, the table patchers and the table maps that UnSpike ports or compiles in.
- **[dynarmic](https://github.com/Vita3K/dynarmic)** (0BSD) and its dependencies: [fmt](https://github.com/fmtlib/fmt), [mcl](https://github.com/merryhime/mcl), [robin-map](https://github.com/Tessil/robin-map), [xbyak](https://github.com/herumi/xbyak), [zycore](https://github.com/zyantific/zycore-c), [zydis](https://github.com/zyantific/zydis).
- **[ANGLE](https://chromium.googlesource.com/angle/angle)** (BSD-3-Clause).
- **[Boost](https://www.boost.org)** (Boost Software License), headers only.
- Tables: marty02's [*Godzilla Limited Edition*](https://vpuniverse.com/files/file/8449-godzilla-limited-edition/), and Daphishbowl and Mr H.'s [*Batman 66*](https://vpuniverse.com/files/file/6868-batman-66-stern-tribute/) (VPUniverse). UnSpike ships neither.
- **[Visual Pinball X](https://github.com/vpinball/vpinball)** and **[PinMAME](https://github.com/vpinball/pinmame)**: the table player and the ROM emulator whose controller interface UnSpike's connector follows.

The program folder's `licenses\` holds the full texts.

UnSpike is by mGGk and is released under the [MIT licence](LICENSE). The parts ported from spike2-vpx and pinball-asset-decryptor keep their own MIT copyright notices (D. Vanderburgh, A. J. Bergh).
