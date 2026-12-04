"""shot.py - drive a game's run and look at its screen, for testing.

    python tools/shot.py start <card>          start the card as the launcher would (its command line
                                               from unspike-launcher --command), stats panel (F1) on
    python tools/shot.py press <function> [ms] a cabinet key (start, coin_left, flipper_right,
                                               service_select...), held ms (150)
    python tools/shot.py look                  the screen now, half size: dist/tmp/shots/look.jpg
    python tools/shot.py keep                  the screen now, whole: dist/tmp/shots/<game>.png
    python tools/shot.py stop                  end the run

For checking a card by hand or from an agent: that it boots, reaches attract
mode, starts a game, what its frame rate is. The run is unspike --shot-ctl: it
reads dist/tmp/shots/ctl/cmd.txt and writes each frame at the game's own size
with the stats panel in its corner.

The frames show the game's own art: they stay in dist/tmp (git-ignored) and
are never committed or published (README, Rules for contributors).
"""
import os
import subprocess
import sys
import time

from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, 'dist')
OUT = os.path.join(DIST, 'tmp', 'shots')
CTL = os.path.join(OUT, 'ctl')


def ctl(line):
    with open(os.path.join(CTL, 'cmd.txt'), 'a', encoding='utf-8') as f:
        f.write(line + '\n')


def shot(name):
    bmp = os.path.join(CTL, name + '.bmp')
    if os.path.exists(bmp):
        os.remove(bmp)
    ctl('shot ' + name)
    for _ in range(100):
        if os.path.exists(bmp):
            img = Image.open(bmp)
            img.load()
            os.remove(bmp)
            return img
        time.sleep(0.1)
    sys.exit('no frame: is the run alive? (stop, then start again)')


def game():
    with open(os.path.join(CTL, 'game'), encoding='utf-8') as f:
        return f.read().strip()


def stop():
    try:
        with open(os.path.join(CTL, 'pid')) as f:
            pid = int(f.read())
    except (OSError, ValueError):
        return
    subprocess.run(['taskkill', '/F', '/T', '/PID', str(pid)], capture_output=True)
    os.remove(os.path.join(CTL, 'pid'))


def start(card):
    stop()
    os.makedirs(CTL, exist_ok=True)
    for f in os.listdir(CTL):
        os.remove(os.path.join(CTL, f))
    out = os.path.join(CTL, 'command.txt')
    subprocess.run([os.path.join(DIST, 'unspike-launcher.exe'), '--command', card, out], check=False)
    with open(out, encoding='utf-8') as f:
        lines = f.read().splitlines()
    if len(lines) < 2:
        sys.exit('unspike-launcher --command: ' + ' '.join(lines))
    log_id, cmd = lines[0], lines[1]
    g = log_id.rsplit('-', 1)[0]
    cmd = cmd.replace(' --no-activate', '').replace(' -- ', f' --shot-ctl "{CTL}" -- ', 1)
    log = open(os.path.join(DIST, 'logs', log_id + '.shot.log'), 'w', encoding='utf-8')
    p = subprocess.Popen(cmd, cwd=DIST, stdout=log, stderr=subprocess.STDOUT,
                         creationflags=subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP)
    with open(os.path.join(CTL, 'pid'), 'w') as f:
        f.write(str(p.pid))
    with open(os.path.join(CTL, 'game'), 'w', encoding='utf-8') as f:
        f.write(g)
    print(f'{g}: started (pid {p.pid}, log dist/logs/{log_id}.shot.log)')


def main():
    a = sys.argv[1:]
    if not a:
        sys.exit(__doc__)
    if a[0] == 'start':
        start(a[1])
    elif a[0] == 'press':
        ctl(f'press {a[1]} {a[2] if len(a) > 2 else 150}')
    elif a[0] == 'look':
        img = shot('look')
        path = os.path.join(OUT, 'look.jpg')
        img.convert('RGB').resize((img.width // 2, img.height // 2), Image.LANCZOS).save(path, quality=80)
        print(path)
    elif a[0] == 'keep':
        path = os.path.join(OUT, game() + '.png')
        shot('keep').save(path)
        print(path)
    elif a[0] == 'stop':
        stop()
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
