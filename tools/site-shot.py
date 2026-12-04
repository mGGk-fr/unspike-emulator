"""site-shot.py - screenshots of games in play, for the website.

    python tools/site-shot.py start <card>          start the card as the launcher would (its command
                                                    line from unspike-launcher --command), stats panel on
    python tools/site-shot.py press <function> [ms] a cabinet key (start, flipper_left, service_select...)
    python tools/site-shot.py look                  the screen now, half size: dist/tmp/shots/look.jpg
    python tools/site-shot.py keep                  the screen now, for the site: kept whole in
                                                    dist/tmp/shots/<game>.png, then marked (below)
    python tools/site-shot.py stop                  end the run
    python tools/site-shot.py mark <game>           the watermark again on dist/tmp/shots/<game>.png:
                                                    site/public/img/shots/<game>.jpg

The run is unspike --shot-ctl: it reads dist/tmp/shots/ctl/cmd.txt and writes
each frame at the game's own size with the stats panel (F1) in its corner.
The site's picture gets a translucent "Running with UnSpike" top right.
"""
import os
import subprocess
import sys
import time

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, 'dist')
OUT = os.path.join(ROOT, 'site', 'public', 'img', 'shots')
LOGO = os.path.join(ROOT, 'assets', 'logo.png')
RAW = os.path.join(DIST, 'tmp', 'shots')  # the frames as written, to redo the watermark alone
CTL = os.path.join(RAW, 'ctl')
OPACITY = 0.3


def watermark(img):
    w, h = img.size
    logo = Image.open(LOGO).convert('RGBA')
    logo = logo.crop(logo.getchannel('A').getbbox())
    lw = w // 7
    logo = logo.resize((lw, round(logo.height * lw / logo.width)), Image.LANCZOS)
    font = ImageFont.truetype('C:/Windows/Fonts/segoeuib.ttf', max(12, h // 40))
    tw = round(font.getlength('Running with'))
    asc, desc = font.getmetrics()
    margin = h // 40
    layer = Image.new('RGBA', img.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    x_logo, y_text = w - margin - lw, margin
    d.text((x_logo + (lw - tw) // 2, y_text), 'Running with', font=font, fill=(255, 255, 255, 255),
           stroke_width=2, stroke_fill=(10, 14, 40, 255))
    layer.alpha_composite(logo, (x_logo, y_text + asc + desc))
    layer.putalpha(layer.getchannel('A').point(lambda a: round(a * OPACITY)))
    out = img.convert('RGBA')
    out.alpha_composite(layer)
    return out.convert('RGB')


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


def mark(g):
    os.makedirs(OUT, exist_ok=True)
    jpg = os.path.join(OUT, g + '.jpg')
    watermark(Image.open(os.path.join(RAW, g + '.png'))).save(jpg, quality=86, optimize=True, progressive=True)
    print(jpg)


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
        path = os.path.join(RAW, 'look.jpg')
        img.convert('RGB').resize((img.width // 2, img.height // 2), Image.LANCZOS).save(path, quality=80)
        print(path)
    elif a[0] == 'keep':
        g = game()
        shot('keep').save(os.path.join(RAW, g + '.png'))
        mark(g)
    elif a[0] == 'stop':
        stop()
    elif a[0] == 'mark':
        mark(a[1])
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
