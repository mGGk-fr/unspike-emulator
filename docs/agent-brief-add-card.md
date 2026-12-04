# Brief: add a new SPIKE 2 card image to UnSpike

For an AI coding agent working in this repository on the user's Windows machine. The user has copied one or more new Stern SPIKE 2 card images into `roms\`. Your job:

1. Find the images UnSpike does not know yet.
2. Work out the card's entry for `compat/roms.ini`.
3. Prove the game boots.
4. Add the card to the docs and the website.

Commit and push only if the user asks.

JAWS LE 1.02.0 was added this way on 2026-12-02. Its entry, commit `32f3ea3`, is the worked example; read it before you start.

## Hard rules

- **No Stern data in the repository, ever.** That means no card images, no files extracted from a card (game binaries, `.hex`, assets), no screenshots of the game, and no logs with game content. Only metadata goes in: sizes, MD5s, ids, addresses. `.gitignore` covers `roms/`, `*.raw` and `*.img`, but check `git status` before every commit anyway.
- Extract card files only into a work folder outside the repo, such as `C:\Users\mggk\spike2-work\<game>-probe`. Delete it when you are done.
- Never write into Ballzy's folder (`%APPDATA%\net.ballzy.desktop\...`). Its tables are read-only.
- The final runtime is never WSL. Do not reach for WSL to read the card; UnSpike itself reads it (see step 3).
- Everything UnSpike shows (UI strings, docs, site) is in English. The user writes in French; answer them in French.
- Mark a card `runs` only if you saw it reach attract mode. Otherwise it is a `known` card.

## Where things are

| What | Where |
|---|---|
| Repository | `d:\spike2-native` |
| Card images (git-ignored) | `roms\` in the repo; `dist\roms\` holds hard links to them |
| Build output | `C:\Users\mggk\spike2-work\build\s2run` (`unspike.exe`, `unspike-vpxtool.exe`, ...) |
| spike2-vpx reference clone (main, 0e45dc42d) | `C:\Users\mggk\spike2-work\dl\spike2-vpx`; its analysis tools are in `tools\spike2_emu\` |
| Card list | `compat/roms.ini`; its header documents every key. It is compiled into the launcher, so rebuild after editing |
| Table maps (30 maps, 19 Stern games) | `compat/vpx/*.shadow.json`, `compat/vpx/*.vpxmap.json` |

**Build.** `make` rebuilds with MSVC and copies the exes into `dist\`. The game and the launcher must be closed first.

**Website.** `cd site && npm run build`.

**Shells.** Git Bash and PowerShell are both available. Python 3.13 is `python`; run it with `-I`.

## Step 1: find the new images

1. List `roms\` (`*.raw`, `*.img`) with sizes.
2. Compute each file's MD5 with `md5sum`. This takes about 1 minute per 8 GB, so run it in the background.
3. Compare with the `md5=` lines of `compat/roms.ini`. An image whose MD5 is not there is new.

The usual file name is `<game>-<x_yy_z>.Release.<8G|16G>.sdcard.raw`. The name is only a hint: the launcher matches by size, then MD5. Known sizes:

| Card | Size in bytes |
|---|---|
| 8 GB | 7,861,174,272 |
| 16 GB (JAWS) | 15,494,807,552 |

The launcher takes the size from `roms.ini`, so a new size needs no code change.

## Step 2: look at the card

Run the card's own BusyBox through UnSpike. Use Git Bash, with `MSYS_NO_PATHCONV=1` so that Windows paths pass through:

```sh
cd /c/Users/mggk/spike2-work && mkdir -p X-probe
CARD='D:\spike2-native\roms\<image>'
MSYS_NO_PATHCONV=1 timeout 60 ./build/s2run/unspike.exe --card "$CARD" --root-part 2 --boot-part 1 \
  --part 3:/:/games --upper 'C:\Users\mggk\spike2-work\X-probe\up' --volatile 'C:\Users\mggk\spike2-work\X-probe\tmp' \
  --clearenv -- /bin/ls -la /games /games/<game>
```

- **Partitions.** Every card so far has root on partition 2, boot (FAT) on 1 and games on 3. If `/games` is empty or missing, try the other partitions.
- **Title folder.** `/games/<game>/` is the title folder (`jaws_le`, `batman`, ...). It holds `game` (the ARM ELF), node firmware `*.hex` and `assets/`.
- **Version.** The game version comes from the file name, or from the user if in doubt.

Two traps:

- **The guest cannot fork.** `/bin/sh -c '...'` fails, so run one command per `unspike.exe` invocation.
- **The `--volatile` folder is wiped at every start.** A file copied to guest `/tmp/` lands in `X-probe\tmp\tmp\`. Move it out before the next run.

Copy out `game` and every `*.hex`, one file per run:

```sh
mkdir -p X-elf
for f in game <each .hex name from the ls>; do
  MSYS_NO_PATHCONV=1 timeout 60 ./build/s2run/unspike.exe --card "$CARD" --root-part 2 --part 3:/:/games \
    --upper 'C:\Users\mggk\spike2-work\X-probe\up' --volatile 'C:\Users\mggk\spike2-work\X-probe\tmp' \
    --clearenv -- /bin/cp /games/<game>/$f /tmp/$f >/dev/null 2>&1
  mv X-probe/tmp/tmp/$f X-elf/ || echo "missing $f"
done
```

## Step 3: derive the entry's values

Run spike2-vpx's tools from `C:\Users\mggk\spike2-work\dl\spike2-vpx\tools\spike2_emu\`. Do not set `MSYS_NO_PATHCONV` here: it breaks Python's script path.

| Tool | Gives | Notes |
|---|---|---|
| `nbobjs.py <game>` | `PAD_NB_OBJS=0x...` | Prints nothing if the title has no such array. Then leave the variable out |
| `valsite.py <game>` | `PAD_VAL_MOD`, `PAD_VAL_AUD` | Optional diagnostics. JAWS printed nothing; leave them out in that case |
| `nbdir.py <game>` | `nodes=` | Needs the `.hex` files beside `game`, otherwise every node is "skipped". Turn each `node=N type=T part=P ... variant=V fw=F partno=X` line into `N:T:P:V:F:X`, joined with `;` |
| `nodecensus.py --elf <game> --values` | `PAD_NB_SILENT` and `PAD_NB_SILENT_FF` | `silent=` is the first; `silent-ff=` is the second, written `0` when empty |

**Switches.** These are ids in the title's own switch list, not +1000.

1. Start from the cabinet ids every known card shares: `service_select=25, service_plus=26, service_minus=27, service_back=28, interlock=33, action=34, start=36, tournament=37, tilt=38, coin_left=39, coin_center=40, coin_right=41, slam=45`.
2. Take the flippers and the trough from the title's table map in `compat/vpx`, subtracting 1000 where the map adds it:
   - shadow maps: `cabinet` (`left_flipper`, `right_flipper`, `up_left_flipper`, `up_right_flipper`, `start`, ...) and `trough.switches`;
   - ROM maps: `cabinet` and `switch_holds.trough`.
3. Write the trough as the range of the six ball switches, without the jam switch, which is the last one in the map (e.g. `trough=60-65`).
4. Join an upper flipper to its button with `+` (e.g. `flipper_right=53+55`).
5. Check every id against the switch table the game loads: the test run in step 5 prints `[sw] id=N num=... node=... bit=...` lines. Cabinet buttons sit on nodes 0 and 1; flipper buttons and the trough sit on a playfield node, often node 8.

If the title has no map, there is no reliable source for the flipper and trough ids. Tell the user, and add the card as `known` until they are confirmed.

## Step 4: write the entry

Append a section to `compat/roms.ini`, after the existing ones. Keep the file's line endings: write it with a script that reads and rewrites it as is, not with `sed` on a CRLF file.

```ini
[<game>-<x.yy.z>]
title=<Pinball name> (<Edition>) <x.yy.z>
file=<usual file name>
size=<bytes>
md5=<lower-case md5>
game=<title folder>
root_part=2
boot_part=1
games_part=3
switches=service_select=25,...,flipper_right=..,flipper_left=..,trough=..-..
nodes=1:pinnode:...;2:...
env=PAD_GAME=<game>|PAD_NB_OBJS=0x...|PAD_NB_SILENT=..|PAD_NB_SILENT_FF=..[|PAD_VAL_AUD=..|PAD_VAL_MOD=..]
```

The section name is the machine id, and the NVRAM lives in `nvram\<id>\`.

Then:

1. Run `make`. `roms.ini` is compiled in.
2. Hard-link the image into `dist\roms`; never copy 8-16 GB:
   ```powershell
   New-Item -ItemType HardLink -Path dist\roms\<image> -Target roms\<image>
   ```

## Step 5: prove it boots

Run the card the way the launcher does. The launcher writes the node list to the machine's upper layer and passes `PAD_NB_IDENT`, and this script does the same. Save it in your scratchpad as `runtest.sh`:

```sh
#!/bin/bash
# runtest.sh <id> <secs>: run a roms.ini entry as unspike-launcher does
ID=$1; SECS=$2; shift 2
D='D:/spike2-native/dist'
INI=/d/spike2-native/compat/roms.ini
get() { awk -v s="[$1]" -v k="$2" '{sub(/\r$/,"")} $0==s{f=1;next} /^\[/{f=0} f && index($0,k"=")==1{print substr($0,length(k)+2)}' $INI; }
FILE=$(get $ID file); GAME=$(get $ID game); SW=$(get $ID switches); NODES=$(get $ID nodes)
UP=/c/Users/mggk/spike2-work/test-nvram/$ID; mkdir -p "$UP/unspike"
ENVS=(); IFS='|' read -ra E1 <<< "$(get _common env)"; IFS='|' read -ra E2 <<< "$(get $ID env)"
for e in "${E1[@]}" "${E2[@]}"; do ENVS+=(--env "$e"); done
if [ -n "$NODES" ]; then
  { IFS=';' read -ra NS <<< "$NODES"; for n in "${NS[@]}"; do IFS=':' read -r a b c d e f <<< "$n"
      echo "node=$a type=$b part=$c variant=$d fw=$e partno=$f"; done; } > "$UP/unspike/node_ident.txt"
  ENVS+=(--env PAD_NB_IDENT=/unspike/node_ident.txt)
fi
export MSYS_NO_PATHCONV=1
timeout $SECS /c/Users/mggk/spike2-work/build/s2run/unspike.exe --card "$D/roms/$FILE" --root-part 2 --boot-part 1 \
  --part "3:/$GAME:/games/$GAME" --overlay "$D/runtime/guest:/opt/unspike" --upper "C:/Users/mggk/spike2-work/test-nvram/$ID" \
  --volatile "C:/Users/mggk/spike2-work/test-tmp/$ID" --switches "$SW" --clearenv "${ENVS[@]}" --cwd "/games/$GAME" --display "$@" -- ./game
echo "exit=$?"
```

Start from a fresh machine, so delete `test-nvram\<id>` and `test-tmp\<id>` first. Run it for 90-110 s with the output redirected to a log, in the background. A game window opens, always on top.

**The run is good when:**

- `exit=124` (the timeout), not a crash;
- `[eglshim] N frames ... = 25-30 fps`;
- `[vid] ch0 location -> ./assets/lcd/...` keeps changing (attract clips);
- the `[sw] id=` lines confirm the switch ids from step 3.

**Look at the screen too.**

1. Once the log shows about 1500 frames, capture the window. In PowerShell, take the `MainWindowHandle` of the `unspike` process, call `GetWindowRect`, then `Graphics.CopyFromScreen` into a PNG in the scratchpad.
2. Open the PNG with the Read tool. Attract mode shows score, high-score or credits screens. A "Tech Alert", "node N not registered" or "Game validation error" screen means the entry is wrong.
3. Delete the PNG afterwards.

**Messages that are not errors:**

- `[nbsilent] node=2` and `ExchangeData: read failed ... timed out` lines appear when a node is silenced on purpose.
- `[throw] do_stack_unwind_exception_t` happens a few times on every card.

**If the game sits on a Tech Alert,** suspect `PAD_NB_SILENT` (a node the title has no devices on is not silenced) or a missing `nodes=` line.

## Step 6: docs and website

Update every list of cards. All the places that changed for JAWS are in commit `78a4c7a`.

- **`README.md`** (CRLF line endings: keep them):
  - the card table under "Status", one row: `| **<Name>** (<Edition>) — runs | `<file>`<br>v<ver>, MD5 `<md5>` | <table link, or —> |`;
  - the size sentence under the table, when the card has a new size;
  - "**Tables.** ... Today that is Godzilla, Batman 66 and JAWS ...";
  - the "Not done yet" card list;
  - the "(N cards today)" count in the spike2-vpx comparison table.
- **`tools/dist-README.txt`** (the README of the program folder): the "Tables that play today" list (table, author, card) and the "N more Stern games" count. N is 19 minus the number of games that play.
- **`site/src/data/games.js`**: one object per card, before Venom.
  - `status`: `'runs'` or `'known'`.
  - `image`: `file`, `version` and `md5`, plus `size` when the card is not 8 GB.
  - `table`: `null`, or `{ title, version, authors, site, url, kind }`. Kind is `'Scripted tribute, kept as a shadow game'` for a `*.shadow.json` map, `'ROM table, rewired to the SPIKE 2 machine'` for a `*.vpxmap.json` one.
  - Take the table's release, authors and link from the map's `table` key, or from spike2-vpx's `Docs/Supported-Tables.md`.
- **`site/src/data/comparison.js`**: the "(N cards today)" count.
- **`site/src/pages/compatibility.astro`**: the sentence about sizes, when the card has a new size.

Then run `cd site && npm run build` (it must complete) and `make`.

## Step 7: finish

- Delete `X-probe`, `X-elf` and any screenshot.
- Show the user `git status`. It must list only `compat/roms.ini`, the docs and the site files, and no image or extracted file.
- If the user asks you to commit, make one commit per topic, as for JAWS:
  1. `Support the <NAME> <x.yy.z> card`: `compat/roms.ini`, with a body saying where each value came from;
  2. `Docs: <NAME> among the cards that run`: README, `tools/dist-README.txt`, site.

  End each commit message with the attribution line the session gives. Push to `origin main` (`github.com/mGGk-fr/unspike-emulator`).
- Report in French:
  - what the card is;
  - that it reaches attract mode (or why it is only `known`);
  - which values are verified and which are not;
  - that its Visual Pinball table needs nothing more if its map is in `compat/vpx`. Say that you have not played the table unless you have it.

## Common mistakes

- Running Python with `MSYS_NO_PATHCONV=1` set: the script path becomes `C:\c\Users\...`.
- Writing quoted text through Bash heredocs: some quote patterns end in "unexpected EOF". Write a script file instead, or use the Edit tool.
- Editing `README.md` with a Python string search: it has CRLF line endings, so normalise them first and write them back.
- Writing Windows paths in a normal Python string: `"\v"` is a vertical tab. Use raw strings.
- Copying the image into `dist\roms`: hard-link it.
- Forgetting `make` after editing `roms.ini`: the launcher still has the old list compiled in.
