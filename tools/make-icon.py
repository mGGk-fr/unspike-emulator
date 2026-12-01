# make-icon.py - build assets/unspike.ico from assets/icon.png (Pillow).
# The PNG's transparent margin is cropped so the small sizes stay legible.
# The .ico is committed: the build does not need Python.
#   python tools/make-icon.py
import pathlib
from PIL import Image

root = pathlib.Path(__file__).resolve().parent.parent
im = Image.open(root / "assets/icon.png").convert("RGBA")
l, t, r, b = im.getchannel("A").point(lambda a: 255 if a > 16 else 0).getbbox()
side = max(r - l, b - t)
pad = side // 64
cx, cy = (l + r) // 2, (t + b) // 2
half = side // 2 + pad
im = im.crop((cx - half, cy - half, cx + half, cy + half))
im.save(root / "assets/unspike.ico",
        sizes=[(16, 16), (20, 20), (24, 24), (32, 32), (40, 40), (48, 48), (64, 64), (128, 128), (256, 256)])
