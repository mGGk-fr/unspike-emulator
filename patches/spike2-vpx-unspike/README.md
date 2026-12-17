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
- `swap-clock-per-display.patch`: `eglshim.c` paces every `eglSwapBuffers`
  on one clock (`PAD_SWAP_VBLANKS` refreshes of 60 Hz a swap), whichever
  surface it is. Star Wars draws its backbox LCD and its playfield panel on
  alternating swaps, so the two shared 30 swaps a second: 15 pictures a second
  on each. Each display now has its own clock, as each panel of the machine
  has its own refresh: Star Wars LE goes from 15 to 31 fps on the backbox for
  the same CPU (0.42 cores), and one-display titles are unchanged (Godzilla LE:
  30 fps, same hitches).
