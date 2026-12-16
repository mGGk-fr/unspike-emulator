"""import-vpx-maps.py - copy spike2-vpx's table maps into compat/vpx/ (UnSpike's built-in maps).

    python tools/import-vpx-maps.py <spike2-vpx checkout>

Each <title>.shadow.json / <title>.vpxmap.json of <spike2-vpx>/tools/spike2_emu/vpx/
is copied as it is written there, with two changes:
  - its "_" notes start with a credit line naming the file and UnSpike's reader;
  - its output table is "<name> (UnSpike).vpx" instead of "<name> (PAD).vpx".
Then engine/vpx/maps_list.h is written: the list CMakeLists.txt embeds and maps.h builds
its registry from. A map spike2-vpx dropped is reported, not deleted, and leaves the
list. A map that lives only in compat/vpx/ (its notes do not start "From spike2-vpx")
stays on disk and stays in the list.
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
DST = os.path.join(REPO, "compat", "vpx")

# the patcher of a ROM table's map ("patcher" in the map), in UnSpike's C++
PATCHERS = {"patch_godzilla.py": "patch_godzilla.cpp", "patch_beatles.py": "patch_beatles.cpp",
            "patch_metallica_spike.py": "patch_metallica.cpp", "patch_turtles_le.py": "patch_turtles.cpp",
            "patch_star_wars.py": "patch_star_wars.cpp"}


def credit(fname, m):
    if fname.endswith(".shadow.json"):
        reader = "patch_shadow.cpp"
    elif "patcher" in m:
        reader = PATCHERS[m["patcher"]]
    else:   # a table that loads the controller itself (dungeons_and_dragons_le): no patcher
        return ["From spike2-vpx (MIT, (c) D. Vanderburgh, A. J. Bergh): its %s, which UnSpike's" % fname,
                "controller (engine/vpx/controller.cpp) reads compiled in."]
    return ["From spike2-vpx (MIT, (c) D. Vanderburgh, A. J. Bergh): its %s, which UnSpike's" % fname,
            "patcher (engine/vpx/%s) and controller (engine/vpx/controller.cpp) read compiled in." % reader]


def convert(fname, text):
    m = json.loads(text)
    lines = credit(fname, m)
    head = "".join("\n    %s," % json.dumps(s) for s in lines)
    # the map's own notes: a top-level "_" (two spaces in), not a member's
    mo = re.search(r'^(  )"_":\s*\[', text, re.M)
    one = re.search(r'^(  )"_":\s*("(?:[^"\\]|\\.)*")', text, re.M)
    if one and one.start() < text.index('"title"') and not (mo and mo.start() < one.start()):
        # a single-string note (deadpool_pro_mod): a list of the credit, then it
        text = text[:one.start()] + one.group(1) + '"_": [' + head + "\n" + one.group(1) + "  " + one.group(2) \
            + "\n" + one.group(1) + "]" + text[one.end():]
    elif mo and mo.start() < text.index('"title"'):
        text = text[:mo.end()] + head + ("" if text[mo.end():].startswith("\n") else "\n    ") + text[mo.end():]
    else:   # no notes before the title: a "_" of its own, first
        brace = text.index("{") + 1
        text = text[:brace] + '\n  "_": [' + head.rstrip(",") + "\n  ]," + text[brace:]
    out = m.get("output", "")
    if out:
        new = re.sub(r"\s*\(PAD\)\.vpx$", " (UnSpike).vpx", out)
        if new == out:
            new = out[:-4] + " (UnSpike).vpx"
        text = text.replace('"output": %s' % json.dumps(out), '"output": %s' % json.dumps(new), 1)
    m2 = json.loads(text)
    assert m2.get("output", "").endswith("(UnSpike).vpx") or "output" not in m, fname
    assert m2["_"][:2] == lines, fname
    return text


def ident(fname):
    stem = fname.split(".")[0]
    return "kMap_" + stem


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    src = os.path.join(argv[1], "tools", "spike2_emu", "vpx")
    names = sorted(f for f in os.listdir(src) if f.endswith((".shadow.json", ".vpxmap.json")))
    for f in names:
        with open(os.path.join(src, f), encoding="utf-8", newline="") as fh:
            text = fh.read()
        text = convert(f, text)
        with open(os.path.join(DST, f), "w", encoding="utf-8", newline="") as fh:
            fh.write(text)
    local = []
    for f in sorted(x for x in os.listdir(DST) if x.endswith((".shadow.json", ".vpxmap.json")) and x not in names):
        with open(os.path.join(DST, f), encoding="utf-8") as mf:
            note = json.load(mf).get("_")
        head = note[0] if isinstance(note, list) and note else note if isinstance(note, str) else ""
        if str(head).startswith("From spike2-vpx"):
            print("not in spike2-vpx any more (kept): %s" % f)
        else:
            local.append(f)
            print("UnSpike's own map (kept, and listed): %s" % f)
    with open(os.path.join(REPO, "engine", "vpx", "maps_list.h"), "w", encoding="utf-8", newline="\n") as fh
        fh.write("// maps_list.h - the table maps built into UnSpike, one S2_MAP(file, title, shadow) each.\n"
                 "// Written by tools/import-vpx-maps.py; CMakeLists.txt embeds each file as kMap_<stem>.\n"
                 "// spike2-vpx's maps, plus a map that lives only in compat/vpx/.\n")
        for f in sorted(names + local):
            with open(os.path.join(DST, f), encoding="utf-8") as mf:
                title = json.load(mf)["title"]
            fh.write('S2_MAP(%s, "%s", %s)\n' % (f.split(".")[0], title, "true" if f.endswith(".shadow.json") else "false"))
    print("%d maps into %s (%d of them UnSpike's own)" % (len(names) + len(local), DST, len(local)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
