#!/usr/bin/env python3
"""perf-report.py - read a performance log (launcher: Config > Performance log) and say
where a run's time went.

    python tools/perf-report.py [<game.jsonl> | <logs/perf folder>] [--vpx <vpx.jsonl>] [--skip S]

With a folder (default dist/logs/perf), the newest game file is read. Visual Pinball's file
of the same run (<date>-<time>-vpx.jsonl, written by unspike-vpx.dll) is found by time.
--skip drops the first S seconds (start-up: loading, shader compiles; default 20).

Files: unspike.exe writes one JSON object a second (engine/perf.cpp), unspike-vpx.dll too
(engine/vpx/controller.cpp, namespace perfmon)."""
import json
import os
import statistics as st
import sys
from collections import defaultdict


def load(path):
    hdr, rows = None, []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                o = json.loads(line)
            except ValueError:
                continue  # a line cut by the end of the run
            if o.get("hdr"):
                hdr = o
            else:
                rows.append(o)
    return hdr or {}, rows


def pick_files(arg, vpx_arg):
    if arg is None:
        here = os.path.dirname(os.path.abspath(__file__))
        arg = os.path.join(here, "..", "dist", "logs", "perf")
    game = arg
    if os.path.isdir(arg):
        files = [os.path.join(arg, f) for f in os.listdir(arg) if f.endswith(".jsonl") and not f.endswith("-vpx.jsonl")]
        if not files:
            sys.exit(f"no performance log in {arg}")
        game = max(files, key=os.path.getmtime)
    vpx = vpx_arg
    if vpx is None:  # the connector's file whose time span overlaps the game's
        _, g = load(game)
        if g:
            g0, g1 = g[0]["wall"], g[-1]["wall"]
            d = os.path.dirname(game)
            best = None
            for f in os.listdir(d):
                if not f.endswith("-vpx.jsonl"):
                    continue
                _, v = load(os.path.join(d, f))
                if not v:
                    continue
                overlap = min(g1, v[-1]["wall"]) - max(g0, v[0]["wall"])
                if overlap > 0 and (best is None or overlap > best[0]):
                    best = (overlap, os.path.join(d, f))
            vpx = best[1] if best else None
    return game, vpx


def pct(v, p):
    if not v:
        return 0.0
    v = sorted(v)
    return v[min(len(v) - 1, int(p * len(v)))]


def mean(v):
    return st.mean(v) if v else 0.0


def fmt_table(rows, header):
    w = [max(len(str(x)) for x in col) for col in zip(header, *rows)] if rows else [len(h) for h in header]
    out = ["  " + "  ".join(str(h).ljust(w[i]) for i, h in enumerate(header))]
    for r in rows:
        out.append("  " + "  ".join(str(x).rjust(w[i]) if isinstance(x, (int, float)) else str(x).ljust(w[i])
                                    for i, x in enumerate(r)))
    return "\n".join(out)


def main():
    args = sys.argv[1:]
    vpx_arg, skip, pos = None, 20, []
    i = 0
    while i < len(args):
        if args[i] == "--vpx":
            vpx_arg = args[i + 1]
            i += 2
        elif args[i] == "--skip":
            skip = int(args[i + 1])
            i += 2
        else:
            pos.append(args[i])
            i += 1
    game_path, vpx_path = pick_files(pos[0] if pos else None, vpx_arg)
    hdr, allrows = load(game_path)
    rows = [r for r in allrows if r.get("t", 0) > skip]
    if not rows:
        sys.exit(f"{game_path}: nothing after the first {skip} s ({len(allrows)} s in all)")
    vhdr, vrows_all = load(vpx_path) if vpx_path else ({}, [])
    t_wall0 = allrows[0]["wall"] - allrows[0]["t"] * 1000
    vrows = [v for v in vrows_all if (v["wall"] - t_wall0) / 1000 > skip]

    p = print
    p(f"== {os.path.basename(game_path)}")
    p(f"   {hdr.get('game', '?')}  UnSpike {hdr.get('version', '?')} ({hdr.get('jit', '?')})  "
      f"{hdr.get('cpu', '?').strip()}, {hdr.get('ncpu', '?')} threads, {hdr.get('ram_mb', 0) / 1024:.0f} GB")
    p(f"   {len(allrows)} s recorded, the first {skip} s left out: {len(rows)} s read")
    p(f"   Visual Pinball: {os.path.basename(vpx_path) if vpx_path else 'no file (perf off in its run, or not a VPX run)'}")

    # ---- the screen
    fps = [r["fps"] for r in rows if "fps" in r]
    if fps:
        hitches = [(h[0], h[1]) for r in rows for h in r.get("hitch", [])]
        p("\n-- Game screen")
        p(f"   fps: mean {mean(fps):.1f}, 5th percentile {pct(fps, 0.05):.1f}, min {min(fps):.1f}; "
          f"{sum(f < 28 for f in fps)} s of {len(fps)} below 28 fps")
        p(f"   frame time (median second): p50 {pct([r['ft']['p50'] for r in rows if 'ft' in r], 0.5):.1f} ms, "
          f"p95 {pct([r['ft']['p95'] for r in rows if 'ft' in r], 0.5):.1f} ms; "
          f"in the worst 5 % of seconds p95 {pct([r['ft']['p95'] for r in rows if 'ft' in r], 0.95):.1f} ms, "
          f"worst {max(r['ft']['max'] for r in rows if 'ft' in r):.0f} ms")
        p(f"   hitches (a frame > 50 ms after the previous one): {len(hitches)}"
          + (f", {len(hitches) / (len(fps) / 60):.1f} a minute" if fps else ""))
        if hitches:
            worst = sorted(hitches, key=lambda h: -h[1])[:12]
            p("   worst: " + ", ".join(f"{ms:.0f} ms at {t:.0f} s" for t, ms in sorted(worst)))
        wait = [r["wait"] for r in rows if "wait" in r]
        p(f"   the screen waited on the game {mean(wait) * 100:.0f} % of the time "
          "(high with low fps: the game itself is slow; low: drawing is)")
        p(f"   per frame: {mean([r['ring_kb'] for r in rows if 'ring_kb' in r]):.0f} kB of GL commands "
          f"(max {max(r.get('ring_kb_max', 0) for r in rows):.0f}), {mean([r['cmds'] for r in rows if 'cmds' in r]):.0f} commands")

    # ---- the machine and the processes
    p("\n-- CPU (cores; 1.00 = one core busy)")
    cpu = [r["cpu"] for r in rows if "cpu" in r]
    busy = [r["sys_busy"] for r in rows if "sys_busy" in r]
    vcpu = [r["vpx"]["cpu"] for r in rows if "vpx" in r]
    p(f"   unspike.exe: mean {mean(cpu):.2f}, p95 {pct(cpu, 0.95):.2f}, max {max(cpu) if cpu else 0:.2f}")
    if vcpu:
        p(f"   Visual Pinball: mean {mean(vcpu):.2f}, p95 {pct(vcpu, 0.95):.2f}, max {max(vcpu):.2f}")
    p(f"   whole machine busy: mean {mean(busy) * 100:.0f} %, max {max(busy) * 100 if busy else 0:.0f} % "
      f"of {hdr.get('ncpu', '?')} threads")

    p("\n-- Memory (MB)")
    def mem_line(name, key, src):
        v = [r[key] for r in src if key in r]
        if not v:
            return
        dur_min = max(1, len(v)) / 60
        p(f"   {name}: start {v[0]:.0f}, peak {max(v):.0f}, end {v[-1]:.0f} "
          f"({(v[-1] - v[0]) / dur_min:+.0f} MB a minute)")
    mem_line("unspike.exe private", "priv_mb", rows)
    mem_line("unspike.exe working set", "ws_mb", rows)
    vr = [r["vpx"] for r in rows if "vpx" in r]
    mem_line("Visual Pinball private", "priv_mb", vr)
    mem_line("Visual Pinball working set", "ws_mb", vr)
    av = [r["avail_mb"] for r in rows if "avail_mb" in r]
    if av:
        p(f"   machine RAM available: min {min(av):.0f} MB")
    p(f"   unspike.exe page faults: {mean([r.get('pf', 0) for r in rows]):.0f} a second; "
      f"reads {mean([r.get('rd_mb', 0) for r in rows]):.1f} MB/s")

    if any("gpu3d" in r for r in rows):
        p("\n-- GPU")
        p(f"   unspike.exe: 3D {mean([r.get('gpu3d', 0) for r in rows]):.0f} % (max {max(r.get('gpu3d', 0) for r in rows):.0f}), "
          f"video decode {mean([r.get('gpu_vdec', 0) for r in rows]):.0f} %, {mean([r.get('gpu_mb', 0) for r in rows]):.0f} MB")
        if vr:
            p(f"   Visual Pinball: 3D {mean([v.get('gpu3d', 0) for v in vr]):.0f} % (max {max(v.get('gpu3d', 0) for v in vr):.0f}), "
              f"{mean([v.get('gpu_mb', 0) for v in vr]):.0f} MB")

    # ---- threads and syscalls
    def thread_avg(src):
        tot = defaultdict(float)
        for r in src:
            for name, ms, _n in r.get("thr", []):
                tot[name] += ms
        return {k: v / max(1, len(src)) for k, v in tot.items()}

    avg = thread_avg(rows)
    p("\n-- unspike.exe threads (CPU ms per second, mean; 1000 = one core)")
    p(fmt_table([(k, round(v, 1)) for k, v in sorted(avg.items(), key=lambda kv: -kv[1])[:15]], ["group", "ms/s"]))

    sc_n, sc_t = defaultdict(int), defaultdict(float)
    for r in rows:
        for name, n, ms in r.get("sys", []):
            sc_n[name] += n
            sc_t[name] += ms
    secs = len(rows)
    p("\n-- syscalls (wall time in the call: a blocking wait counts)")
    p(f"   {mean([r.get('sysn', 0) for r in rows]):.0f} calls a second")
    p(fmt_table([(k, round(sc_n[k] / secs), round(sc_t[k] / secs, 1)) for k in sorted(sc_t, key=lambda k: -sc_t[k])[:12]],
                ["syscall", "calls/s", "ms/s"]))

    ctr = defaultdict(float)
    for r in rows:
        for k, v in r.get("ctr", {}).items():
            ctr[k] += v
    p("\n-- engine counters (per second)")
    p("   " + ", ".join(f"{k} {v / secs:.1f}" for k, v in ctr.items()))
    selfc = [r["self"]["all"] for r in rows if "self" in r]
    if selfc:
        p(f"   (the monitor itself: {mean(selfc):.1f} ms a second)")

    # ---- Visual Pinball's side
    if vrows:
        p("\n-- Visual Pinball (unspike-vpx.dll)")
        for poll in ("padlampframe", "changedlamps", "changedsolenoids"):
            pv = [v["poll"][poll] for v in vrows if poll in v.get("poll", {})]
            if not pv:
                continue
            hits = [(h[0], h[1]) for x in pv for h in x["hitch"]]
            p(f"   {poll}: {mean([x['n'] for x in pv]):.0f} a second, gap p95 {pct([x['p95'] for x in pv], 0.5):.1f} ms, "
              f"worst {max(x['max'] for x in pv):.0f} ms, {len(hits)} gaps > 50 ms")
            if hits:
                worst = sorted(hits, key=lambda h: -h[1])[:10]
                p("      worst: " + ", ".join(f"{ms:.0f} ms at {t:.0f} s" for t, ms in sorted(worst)))
        calls = defaultdict(lambda: [0, 0.0, 0.0])
        for v in vrows:
            for name, n, ms, mx in v.get("calls", []):
                c = calls[name]
                c[0] += n
                c[1] += ms
                c[2] = max(c[2], mx)
        p("   the table's calls:")
        p(fmt_table([(k, round(c[0] / len(vrows)), round(c[1] / len(vrows), 2), round(c[2], 2))
                     for k, c in sorted(calls.items(), key=lambda kv: -kv[1][1])[:10]],
                    ["call", "calls/s", "ms/s", "longest ms"]))
        vavg = thread_avg(vrows)
        p("   Visual Pinball threads (CPU ms per second):")
        p(fmt_table([(k, round(v, 1)) for k, v in sorted(vavg.items(), key=lambda kv: -kv[1])[:10]], ["group", "ms/s"]))

    # ---- the bad seconds against the others
    bad = [r for r in rows if r.get("fps", 99) < 27 or r.get("hitch")]
    vbad_walls = set()
    for v in vrows:
        if any(x.get("hitch") for x in v.get("poll", {}).values()):
            vbad_walls.add(v["wall"] // 1000)
    vbad = [r for r in rows if r["wall"] // 1000 in vbad_walls or r["wall"] // 1000 - 1 in vbad_walls]
    for title, sel in (("seconds with a game-screen hitch or < 27 fps", bad),
                       ("seconds with a Visual Pinball gap > 50 ms", vbad)):
        good = [r for r in rows if r not in sel]
        if not sel or not good:
            continue
        p(f"\n-- {len(sel)} {title}, against the {len(good)} others (mean)")
        keys = [("cpu", "unspike.exe cores"), ("sys_busy", "machine busy"), ("pf", "page faults/s"),
                ("rd_mb", "read MB/s"), ("gpu3d", "GPU 3D %"), ("wait", "screen waiting"), ("ring_kb", "kB per frame")]
        lines = []
        for k, label in keys:
            a, b = mean([r[k] for r in sel if k in r]), mean([r[k] for r in good if k in r])
            lines.append((label, round(a, 2), round(b, 2)))
        a, b = mean([r["vpx"]["cpu"] for r in sel if "vpx" in r]), mean([r["vpx"]["cpu"] for r in good if "vpx" in r])
        if a or b:
            lines.append(("VPX cores", round(a, 2), round(b, 2)))
        for k in ("inval", "zero_mb", "thr_new"):
            lines.append((k + "/s", round(mean([r["ctr"].get(k, 0) for r in sel]), 2),
                          round(mean([r["ctr"].get(k, 0) for r in good]), 2)))
        p(fmt_table(lines, ["", "bad", "others"]))
        ta, tb = thread_avg(sel), thread_avg(good)
        diff = sorted(((k, ta.get(k, 0) - tb.get(k, 0)) for k in set(ta) | set(tb)), key=lambda kv: -kv[1])[:8]
        p("   threads that took more CPU then (ms/s, bad - others):")
        p(fmt_table([(k, round(d, 1), round(ta.get(k, 0), 1)) for k, d in diff if d > 1], ["group", "more", "bad"]))
        sa, sb = defaultdict(float), defaultdict(float)
        for r in sel:
            for name, n, ms in r.get("sys", []):
                sa[name] += ms / len(sel)
        for r in good:
            for name, n, ms in r.get("sys", []):
                sb[name] += ms / len(good)
        # calls that block (their time is waiting, counted when the wait ends) say nothing here
        blocking = {"futex", "nanosleep", "clock_nanosleep", "poll", "_newselect", "rt_sigtimedwait", "read", "recv",
                    "recvfrom"}
        sd = sorted(((k, sa[k] - sb.get(k, 0)) for k in sa if k not in blocking), key=lambda kv: -kv[1])[:5]
        if sd and sd[0][1] > 1:
            p("   syscalls that took more time then (ms/s): " + ", ".join(f"{k} +{d:.0f}" for k, d in sd if d > 1))

    # ---- a timeline, 10 s a row
    p("\n-- timeline (10 s a row)")
    out = []
    for i in range(0, len(rows), 10):
        chunk = rows[i:i + 10]
        walls = {r["wall"] // 1000 for r in chunk}
        vh = sum(len(x.get("hitch", [])) for v in vrows if v["wall"] // 1000 in walls for x in v.get("poll", {}).values())
        out.append((f"{chunk[0]['t']}-{chunk[-1]['t']}", round(mean([r.get("fps", 0) for r in chunk]), 1),
                    sum(len(r.get("hitch", [])) for r in chunk), vh,
                    round(mean([r.get("cpu", 0) for r in chunk]), 2),
                    round(mean([r["vpx"]["cpu"] for r in chunk if "vpx" in r]), 2),
                    round(mean([r.get("sys_busy", 0) for r in chunk]) * 100),
                    round(chunk[-1].get("priv_mb", 0)),
                    round(chunk[-1]["vpx"]["priv_mb"]) if "vpx" in chunk[-1] else "-"))
    p(fmt_table(out, ["s", "fps", "hitch", "vpx gaps", "cpu", "vpx cpu", "busy %", "priv MB", "vpx MB"]))


if __name__ == "__main__":
    main()
