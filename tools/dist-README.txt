UnSpike - Stern SPIKE 2 runtime for Windows - by mGGk
======================================================

UnSpike runs the software of a SPIKE 2 SD card on a 64-bit Windows 10/11 PC,
without a virtual machine and without WSL. Everything stays in this folder: it
can be moved or copied to a USB stick, nothing is written anywhere else.

Videos are decoded by FFmpeg, which is part of unspike.exe. Nothing else to
install for them, including on the "N" editions of Windows.

Getting started
---------------
Most players use UnSpike with Visual Pinball X 64-bit: the table is the
playfield, UnSpike runs the card's game in place of Visual PinMAME.
1. Start unspike-launcher.exe and open "Add game". Pick the game, get its card
   image (the wizard opens Stern's download page and extracts the .zip into
   roms\, checking its MD5), then its table (one of those listed below,
   downloaded from its authors): UnSpike writes a prepared copy into vpx\.
   Or copy the image of your SD card (a .raw / .img file: a raw copy of the
   whole card) into roms\ yourself, and use Config > "Prepare table" (below).
   The file name does not matter: the image is recognised by its size and
   MD5. The first MD5 check of a card takes a few seconds, a little longer for
   a 16 GB one; the result is then cached.
2. Open the prepared "... (UnSpike).vpx" in Visual Pinball X 64-bit. The game
   starts with the table; the backbox screen opens in a window of its own.
   A playfield panel (Star Wars LE) is drawn on the table.
3. Without Visual Pinball: in the launcher, choose Test, select a game marked
   "ready" and click Start (or double-click it). The game's screen opens in
   its own window, with the keyboard as the cabinet buttons.

Visual Pinball X tables
-----------------------
UnSpike can drive a Visual Pinball X table instead of Visual PinMAME: the
SPIKE 2 game runs in UnSpike, the table is its playfield. Tables that play
today, each with its card image in roms\:
  - marty02's "Godzilla Limited Edition" v2.6, or its "Godzilla 70th
    Anniversary Premium" v3.1 (VPUniverse)
      card: Godzilla (Limited Edition) 1.17.0 or 1.16.0
  - Daphishbowl and Mr H.'s "Batman 66" 1.1.0 (VPUniverse)
      card: Batman 66 1.14.0
  - JPSalas & marty's "JAWS 50th Anniversary" 3.2 (VPUniverse)
      card: JAWS (Limited Edition) 1.02.0 (a 16 GB card)
  - jpsalas's "JP's Foo Fighters" 0.5.0 (VPForums)
      card: Foo Fighters (Limited Edition) 1.05.0 (a 16 GB card)
  - marty & jpsalas's "The Mandalorian" script v4.0 (VPUniverse)
      card: The Mandalorian (Limited Edition) 1.45.0
  - Allknowing2012's "Aerosmith Pro Sterntribute 2017" 1.02 with VR (VPUniverse)
      card: Aerosmith (Pro) 1.16.0
  - jpsalas's "JP's Deadpool" 7.0.1, 7.0.0 or 6.1.0 (VPForums), or masonm's
    "Deadpool v610 nfozzy Color Rush" 1.0.0 (VPUniverse)
      card: Deadpool (Pro) 1.16.0
  - Pincredibles' "Guardians of the Galaxy" 2.1.1, or JoeShmoee's
    "Guardians of the Galaxy (Mod)" 1.1.0 (VPUniverse)
      card: Guardians of the Galaxy (Pro / LE) 1.15.0
  - Team Hackjob + VPW's "Iron Maiden Legacy of the Beast" 1.0.12 (VPUniverse)
      card: Iron Maiden: Legacy of the Beast (Limited Edition) 1.18.0
  - marty & jpsalas's "BOND" 4.3 (VPUniverse)
      card: James Bond 007 (Pro) 1.06.0 (a 16 GB card)
  - Vinch52 / Meakin68's "Black Knight Sword Of Rage LE" (VPUniverse)
      card: Black Knight: Sword of Rage (Limited Edition) 1.19.0
  - drhotwing's "Rush LE Tribute" 2.0.2 (VPUniverse)
      card: Rush (Limited Edition) 1.19.0 (a 16 GB card)
  - TreeFarmerCharlie, llyrric and Dazz's "Star Wars LE (Stern 2017)" v0.9.1 (VPUniverse)
      https://vpuniverse.com/files/file/33760-star-wars-le-stern-2017-v09-vr-tfc-mod-pinmame-nfozzyvpx/
      card: Star Wars (Limited Edition) 1.31.0
  - Llyrric's "Star Wars (Stern layout)", build of July 13, 2025 (VPUniverse forums)
      card: Star Wars (Pro) 1.31.0
  - "The Beatles (Original 2018)" v007 (VPUniverse)
      card: The Beatles 1.29.0
  - jpsalas's "JP's Foo Fighters" 0.5.0 (VPForums)
      card: Foo Fighters (Pro) 1.05.0 (a 16 GB card)
  - marty & jpsalas's "BOND" 4.3 (VPUniverse)
      card: James Bond 007 (Limited Edition) 1.06.0 (a 16 GB card)
  - JPSalas & marty's "John Wick" 3.0 (VPUniverse)
      card: John Wick (Pro / LE) 1.02.0 (a 16 GB card)
  - JPSalas & marty's "Jurassic Park Pro Le" 4.02, or RebelB's
    "Jurassic Park 30TH LE Tribute" 2.0 (VPUniverse)
      card: Jurassic Park (Pro / LE) 1.16.0
  - VPW's "Metallica Premium Monsters" 2.0.2 (VPUniverse)
      card: Metallica Remastered 1.05.0 (a 32 GB card)
  - Allknowing2012's "Munsters (Original 2020)" 1.05, or burger's
    "The Munsters Pro MOD" 1.0.0 (VPUniverse)
      card: The Munsters (Pro) 1.28.0
  - Bigus / Cheese3075's "TMNT (Stern-Data East mash-up)" v2.86d (VPUniverse)
      card: Teenage Mutant Ninja Turtles (Pro) 1.59.0
Most of these (except Godzilla, The Beatles, Metallica, Star Wars LE and TMNT) are scripted tributes: the
table's own script stays as the "shadow game" (mechanisms, animations,
playfield sounds); the real game runs the rules, the lights, the coils and
the sound. These are all the tables UnSpike's patcher knows (see UnSpike's
README).
1. In the launcher, open Config and press "Prepare table", then pick your copy
   of one of these tables. It is only read: UnSpike recognises it, writes a
   rewired copy ("... (UnSpike).vpx") into the vpx\ folder, and registers
   unspike-vpx.dll (UnSpike.Controller) for your Windows user (no
   administrator needed for Prepare table). After moving or copying the
   folder, run register-vpx.exe once (it asks for administrator elevation):
   it shows the registered version and offers Install, Update, Reinstall
   or Uninstall. ("register-vpx.exe /u" uninstalls without asking;
   /install and /status are also available.)
2. Open that copy in Visual Pinball X 64-bit and play. The game starts with
   the table; the backbox screen opens in a window of its own. A playfield
   panel (Star Wars LE) is drawn on the table, not in a second window.
   Closing the table stops the game.

The folder
----------
  unspike.exe                 the emulator (command line)
  unspike-launcher.exe        the launcher
  unspike-vpx.dll             the Visual Pinball connector (UnSpike.Controller)
  unspike-dof.exe             the cabinet toys' host (DOF), when Config turns
                              "Cabinet toys (DOF)" on
  register-vpx.exe            registers unspike-vpx.dll for your Windows user
                              (runs as administrator; /u uninstalls)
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
