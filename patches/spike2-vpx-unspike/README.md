# spike2-vpx: UnSpike's own fixes (local patches)

Changes to spike2-vpx's guest sources (MIT, (c) A. J. Bergh) that UnSpike
needs and spike2-vpx's `main` does not have. `tools/build-guest.sh` applies
every `*.patch` here to a copy of the sources it is given, and skips a patch
those sources already contain. Remove a patch once spike2-vpx has the change.

- `switch-scan-large-data.patch`: `hwshim.c` looks for the game's switch table
  by its shape in every writable mapping under 64 MB. Metallica Remastered
  1.05.0 and Rush LE 1.19.0 keep theirs in their `.data`/`.bss`, which is 117
  and 179 MB, so it was never found: no key reached the game (flippers, coins,
  Start, the coin door), the cabinet board answered nothing, and the game
  ended in a Slam Tilt. The limit becomes 256 MB. With it, the tables are
  found (106 and 105 switches) and match `compat/roms.ini`.
