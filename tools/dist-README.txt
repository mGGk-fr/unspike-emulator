UnSpike - Stern SPIKE 2 runtime for Windows - by mGGk
======================================================

UnSpike runs the software of a SPIKE 2 SD card on a 64-bit Windows 10/11 PC,
without a virtual machine and without WSL. Everything stays in this folder: it
can be moved or copied to a USB stick, nothing is written anywhere else.

Videos are decoded with Windows' own H.264 decoder (Media Foundation). On the
"N" editions of Windows, install Microsoft's Media Feature Pack to get them;
without it the games run, with no video.

Getting started
---------------
1. Copy the image of your SD card (a .raw / .img file: a raw copy of the whole
   card) into the roms\ folder. The file name does not matter: the image is
   recognised by its size and MD5.
2. Start unspike-launcher.exe. The roms\ folder is scanned (the first MD5
   check of a card takes a few seconds, a little longer for a 16 GB one; the
   result is then cached).
3. In the main menu, choose Test, select a game marked "compatible" and click
   Start (or double-click it). The game's screen opens in its own window.

Visual Pinball X tables
-----------------------
UnSpike can drive a Visual Pinball X table instead of Visual PinMAME: the
SPIKE 2 game runs in UnSpike, the table is its playfield. Tables that play
today, each with its card image in roms\:
  - marty02's "Godzilla Limited Edition" v2.6 (VPUniverse)
      card: Godzilla (Limited Edition) 1.16.0
  - Daphishbowl and Mr H.'s "Batman 66" 1.1.0 (VPUniverse)
      card: Batman 66 1.14.0
  - JPSalas & marty's "JAWS 50th Anniversary" 3.2 (VPUniverse)
      card: JAWS (Limited Edition) 1.02.0 (a 16 GB card)
Batman 66 and JAWS are scripted tributes: the table's own script stays as
the "shadow game" (mechanisms, animations, playfield sounds); the real game
runs the rules, the lights, the coils and the sound. The patcher knows the
tables of 16 more Stern games (see UnSpike's README); they play once their
card is supported too.
1. In the launcher, open Config and press "Prepare table", then pick your copy
   of one of these tables. It is only read: UnSpike recognises it, writes a
   rewired copy ("... (UnSpike).vpx") into the vpx\ folder, and registers
   unspike-vpx.dll (UnSpike.Controller) for your Windows user (no
   administrator needed). After moving or copying the folder, run
   register-vpx.cmd once to register the DLL at its new place.
2. Open that copy in Visual Pinball X 64-bit and play. The game starts with
   the table; its screen opens in a window of its own. Closing the table
   stops the game.

The folder
----------
  unspike.exe                 the emulator (command line)
  unspike-launcher.exe        the launcher
  unspike-vpx.dll             the Visual Pinball connector (UnSpike.Controller)
  register-vpx.cmd            registers unspike-vpx.dll for your Windows user
                              ("register-vpx.cmd /u" unregisters it)
  libEGL.dll, libGLESv2.dll   ANGLE: OpenGL ES rendering on Direct3D 11
  runtime\guest\              UnSpike's ARM libraries, loaded by the game
  roms\                       YOUR card images (never shipped with UnSpike)
  nvram\<game>\               each machine's memory: settings, audits, scores.
                              Delete this folder = factory-fresh machine.
  config\                     launcher settings, MD5 cache
  logs\<game>.log             the log of the last run
  tmp\                        temporary files, wiped at every start
  vpx\                        tables prepared for Visual Pinball (Config)
  licenses\                   component licences

An image marked "MD5 mismatch" is a modified card or a game version UnSpike
does not know yet: it is not started.

UnSpike contains no Stern Pinball code or data. Use only images of SD cards you
own. Stern and SPIKE are trademarks of Stern Pinball, Inc.; UnSpike is not
affiliated with or endorsed by Stern Pinball.
