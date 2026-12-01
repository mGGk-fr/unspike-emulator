#!/usr/bin/env python3
"""analyze.py - deduplicated syscall inventory from qemu-user -strace traces.

    python3 analyze.py <trace dir> [--offsets <tag>.offsets] [--events <tag>.events]
                       [--json out.json] [--md out.md]

Input: one file per guest process (QEMU_LOG_FILENAME=.../trace.%d), qemu-user's
strace format, e.g.

    1234 openat(AT_FDCWD,"/dev/spidev1.0",O_RDWR|O_LARGEFILE) = 5
    1234 futex(0x7c1a2c,FUTEX_WAIT_PRIVATE,2,NULL,NULL,0) = 0
    --- SIGCHLD {si_signo=SIGCHLD, si_code=1, ...} ---

Threads of one process share a pid in this format and their lines can be
interleaved mid-line, so calls are found with a regex anywhere in a line
rather than by line structure.

Phases: with --offsets (t, file, size sampled each second during the run) and
--events (booted / attract / game times), every byte range of every trace file
is attributed to boot, techalerts, attract or game.

Output: per-syscall counts (total and per phase) and the options in use -
clone flags, mmap/mprotect flags, futex ops, clock ids, signals installed and
delivered, ioctl requests by device, files opened by area, socket families.
No file contents and no game data leave the trace: only syscall names, flag
names, device/area names and counts.
"""
import collections
import json
import os
import re
import sys

CALL = re.compile(r'(?:^|\s)(\d+) ([a-z_][a-z0-9_]*)\(')
SIG = re.compile(r'--- (SIG[A-Z0-9]+) ')
UNKNOWN = re.compile(r'Unknown syscall (\d+)')


def split_args(s, start):
    """Arguments of the call whose '(' is at s[start-1]; stops at the matching ')'."""
    depth, i, cur, args, q = 1, start, [], [], False
    while i < len(s):
        c = s[i]
        if q:
            cur.append(c)
            if c == '\\' and i + 1 < len(s):
                cur.append(s[i + 1]); i += 1
            elif c == '"':
                q = False
        elif c == '"':
            q = True; cur.append(c)
        elif c in '({[':
            depth += 1; cur.append(c)
        elif c in ')}]':
            depth -= 1
            if depth == 0:
                args.append(''.join(cur).strip())
                rest = s[i + 1:]
                m = re.match(r'\s*=\s*(-?\w+)', rest)
                return args, (m.group(1) if m else None)
            cur.append(c)
        elif c == ',' and depth == 1:
            args.append(''.join(cur).strip()); cur = []
        else:
            cur.append(c)
        i += 1
    args.append(''.join(cur).strip())
    return args, None


def area(path):
    p = path.strip('"')
    for pre in ('/dev/', '/proc/', '/sys/', '/dump/', '/data/', '/games/', '/tmp/',
                '/run/', '/mnt/', '/usr/lib/', '/lib/', '/etc/', '/connectivity/', '/media'):
        if p.startswith(pre):
            if pre == '/dev/':
                return p          # devices are named individually
            return pre + '*'
    return 'other'


class Inv:
    def __init__(self):
        self.calls = collections.Counter()
        self.byphase = collections.defaultdict(collections.Counter)
        self.opts = collections.defaultdict(collections.Counter)
        self.fds = {}

    def add(self, line, phase, fdmap):
        for m in SIG.finditer(line):
            self.opts['signal delivered'][m.group(1)] += 1
        for m in UNKNOWN.finditer(line):
            self.opts['unknown syscall'][m.group(1)] += 1
        for m in CALL.finditer(line):
            name = m.group(2)
            self.calls[name] += 1
            self.byphase[phase][name] += 1
            args, ret = split_args(line, m.end())
            self.detail(name, args, ret, fdmap)

    def detail(self, name, a, ret, fdmap):
        o = self.opts
        g = lambda i: a[i] if len(a) > i else ''
        if name == 'clone':
            o['clone flags'][g(0)] += 1
        elif name in ('mmap', 'mmap2'):
            o[name + ' prot|flags'][g(2) + ' | ' + g(3)] += 1
        elif name == 'mprotect':
            o['mprotect prot'][g(2)] += 1
        elif name == 'madvise':
            o['madvise advice'][g(2)] += 1
        elif name in ('futex', 'futex_time64'):
            o['futex op'][g(1)] += 1
        elif name.startswith('clock_') or name in ('timer_create',):
            o[name + ' clock'][g(0)] += 1
        elif name in ('rt_sigaction', 'sigaction'):
            o['sigaction signal'][g(0)] += 1
        elif name in ('rt_sigprocmask', 'sigprocmask'):
            o['sigprocmask how'][g(0)] += 1
        elif name in ('kill', 'tgkill', 'tkill'):
            o[name + ' signal'][a[-1] if a else ''] += 1
        elif name in ('open', 'openat'):
            path = g(1) if name == 'openat' else g(0)
            flags = g(2) if name == 'openat' else g(1)
            o['open area'][area(path)] += 1
            acc = flags.split('|')[0] if flags else ''
            o['open access'][acc] += 1
            if ret and ret.isdigit():
                fdmap[ret] = area(path)
        elif name == 'ioctl':
            dev = fdmap.get(g(0), 'fd%s(unknown)' % g(0))
            o['ioctl device:request'][dev + ' : ' + g(1)] += 1
        elif name in ('socket', 'socketpair'):
            o[name + ' family/type'][g(0) + ' ' + g(1)] += 1
        elif name in ('fcntl', 'fcntl64'):
            o['fcntl cmd'][g(1)] += 1
        elif name in ('prctl',):
            o['prctl option'][g(0)] += 1
        elif name in ('sched_setscheduler', 'sched_setaffinity', 'setpriority'):
            o[name][','.join(a[1:])] += 1
        elif name in ('nanosleep', 'clock_nanosleep', 'clock_nanosleep_time64'):
            pass
        elif name in ('poll', 'ppoll', 'select', '_newselect', 'pselect6', 'epoll_wait', 'epoll_ctl'):
            o['wait family'][name] += 1


def load_offsets(path):
    """{file: [(t, size), ...]} sorted by t."""
    out = collections.defaultdict(list)
    if not path:
        return out
    for line in open(path):
        p = line.split()
        if len(p) == 3:
            out[p[1]].append((float(p[0]), int(p[2])))
    return out


def load_events(path):
    ev = {}
    if path and os.path.exists(path):
        for line in open(path):
            p = line.split()
            if len(p) >= 2:
                try:
                    ev.setdefault(p[0], float(p[1]))
                except ValueError:
                    pass
    return ev


def phase_bounds(ev):
    b = [('boot', 0.0)]
    if 'booted' in ev: b.append(('techalerts', ev['booted']))
    if 'attract' in ev: b.append(('attract', ev['attract']))
    if 'game' in ev: b.append(('game', ev['game']))
    return b


def size_at(samples, t):
    s = 0
    for ts, sz in samples:
        if ts <= t:
            s = sz
        else:
            break
    return s


def main():
    argv = sys.argv[1:]
    if not argv:
        print(__doc__); return 2
    d = argv[0]
    opt = lambda k: argv[argv.index(k) + 1] if k in argv else None
    offs = load_offsets(opt('--offsets'))
    ev = load_events(opt('--events'))
    bounds = phase_bounds(ev)
    inv = Inv()
    files = sorted(f for f in os.listdir(d) if f.startswith('trace.'))
    per_file = {}
    for f in files:
        fdmap = {'0': 'stdin', '1': 'stdout', '2': 'stderr'}
        path = os.path.join(d, f)
        cuts = [(name, size_at(offs.get(f, []), t)) for name, t in bounds]
        pos = 0
        before = sum(inv.calls.values())
        with open(path, 'r', errors='replace') as fh:
            for line in fh:
                pos += len(line.encode('utf-8', 'replace'))
                phase = cuts[0][0]
                for name, at in cuts:
                    if pos > at:
                        phase = name
                inv.add(line, phase, fdmap)
        per_file[f] = sum(inv.calls.values()) - before
    res = {
        'files': per_file,
        'events': ev,
        'total': dict(inv.calls.most_common()),
        'by_phase': {p: dict(c.most_common()) for p, c in inv.byphase.items()},
        'options': {k: dict(c.most_common(40)) for k, c in sorted(inv.opts.items())},
    }
    if opt('--json'):
        json.dump(res, open(opt('--json'), 'w'), indent=1)
    md = [render_md(res)]
    if opt('--md'):
        open(opt('--md'), 'w').write('\n'.join(md))
    else:
        print('\n'.join(md))
    return 0


def render_md(r):
    phases = [p for p in ('boot', 'techalerts', 'attract', 'game') if p in r['by_phase']]
    L = ['## Appels système (%d distincts, %d appels)\n' % (len(r['total']), sum(r['total'].values())),
         '| appel | total | ' + ' | '.join(phases) + ' |',
         '|---|---:|' + '---:|' * len(phases)]
    for name, n in r['total'].items():
        L.append('| `%s` | %d | ' % (name, n) + ' | '.join(str(r['by_phase'][p].get(name, 0)) for p in phases) + ' |')
    for k, c in r['options'].items():
        L += ['', '### %s' % k, '', '| valeur | n |', '|---|---:|']
        for v, n in c.items():
            L.append('| `%s` | %d |' % (v.replace('|', '\\|')[:160], n))
    return '\n'.join(L)


if __name__ == '__main__':
    sys.exit(main())
