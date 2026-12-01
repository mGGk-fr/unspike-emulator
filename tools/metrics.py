#!/usr/bin/env python3
"""metrics.py - summarise phase 0 runs (WSL reference and QEMU guest alike).

    python metrics.py <results dir> [tag ...]

Per run (<tag>.events / .log / .cpu, optional .hostcpu):
  booted_s   launch -> boot screen (>= 3 gst factory_make)
  attract_s  launch -> attract ([led] light show running)
  fps        steady frame rate: [eglshim] counters from attract+10 s to the end
  jitter_ms  worst 20-frame interval minus the median one, in that window
  drift_ms   eglshim's clock vs frames at the nominal 30 fps over the window
             (positive = frames fell behind and did not catch up)
  guest_cpu  game process CPU / wall in the steady window (cores, guest view)
  host_cpu   QEMU process CPU / wall in the steady window (cores, Windows view)
"""
import os
import re
import statistics
import sys

FR = re.compile(r'\[eglshim\] (\d+) frames in (\d+) ms')


def events(p):
    ev = {}
    for line in open(p):
        a = line.split()
        if len(a) >= 2:
            try:
                ev.setdefault(a[0], float(a[1]))
            except ValueError:
                pass
    return ev


def series(p, cols=2):
    out = []
    if os.path.exists(p):
        for line in open(p):
            a = line.replace(',', '.').split()
            if len(a) >= cols:
                try:
                    out.append(tuple(float(x) for x in a[:cols]))
                except ValueError:
                    pass
    return out


def rate(s, t0, t1):
    pts = [x for x in s if t0 <= x[0] <= t1]
    if len(pts) < 2:
        return None
    return (pts[-1][1] - pts[0][1]) / (pts[-1][0] - pts[0][0])


def run(d, tag):
    ev = events(os.path.join(d, tag + '.events'))
    frames = [(int(a), int(b)) for a, b in FR.findall(open(os.path.join(d, tag + '.log'), errors='replace').read())]
    r = {'tag': tag, 'booted_s': ev.get('booted'), 'attract_s': ev.get('attract')}
    cpu = series(os.path.join(d, tag + '.cpu'))
    end = cpu[-1][0] if cpu else None
    if r['attract_s'] is not None and frames and end:
        # eglshim's ms count from its first frame, the harness's t from launch;
        # line them up on the last sample (both end with the run)
        off = end - frames[-1][1] / 1000.0
        w0 = r['attract_s'] + 10
        win = [(n, ms) for n, ms in frames if ms / 1000.0 + off >= w0]
        if len(win) > 10:
            n0, m0 = win[0]; n1, m1 = win[-1]
            r['fps'] = round((n1 - n0) / ((m1 - m0) / 1000.0), 2)
            iv = [b[1] - a[1] for a, b in zip(win, win[1:]) if b[0] - a[0] == 20]
            if iv:
                r['jitter_ms'] = max(iv) - statistics.median(iv)
            r['drift_ms'] = round((m1 - m0) - (n1 - n0) * 1000.0 / 30.0, 1)
            r['window_s'] = round((m1 - m0) / 1000.0, 1)
        r['guest_cpu'] = round(rate(cpu, w0, end) or 0, 2)
        host = series(os.path.join(d, tag + '.hostcpu'))
        if host:
            r['host_cpu'] = round(rate(host, w0, end) or 0, 2)
    return r


def main():
    d = sys.argv[1]
    tags = sys.argv[2:] or sorted({f[:-7] for f in os.listdir(d) if f.endswith('.events')})
    keys = ['tag', 'booted_s', 'attract_s', 'fps', 'jitter_ms', 'drift_ms', 'window_s', 'guest_cpu', 'host_cpu']
    print('| ' + ' | '.join(keys) + ' |')
    print('|' + '---|' * len(keys))
    for t in tags:
        try:
            r = run(d, t)
        except FileNotFoundError:
            continue
        print('| ' + ' | '.join('' if r.get(k) is None else str(r[k]) for k in keys) + ' |')


if __name__ == '__main__':
    main()
