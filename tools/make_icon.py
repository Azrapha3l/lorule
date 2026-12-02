#!/usr/bin/env python3
"""Draws the Lorule icon (native/res/lorule.ico + lorule.png): a golden Triforce above its dark Lorule
reflection, on a deep purple tile. Run once when the design changes; the .ico is committed and used by
lorule.exe (native/res/lorule.rc, tools/link_pe.py) and Lorule Launcher.exe (tools/build_launcher.ps1).

  python tools/make_icon.py        (needs Pillow)
"""
import os
from PIL import Image, ImageChops, ImageDraw, ImageFilter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "native", "res")
S = 1024   # drawn at 1024 px, scaled down per icon size


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(len(a)))


def vgrad(w, h, top, bottom):
    g = Image.new("RGBA", (w, h))
    d = ImageDraw.Draw(g)
    for y in range(h):
        d.line([(0, y), (w, y)], fill=lerp(top, bottom, y / (h - 1)))
    return g


def triforce(d, cx, base_y, size, up, fill):
    """Three triangles; up=True: the Triforce (apex at the top), False: its mirror image."""
    h = size * 0.866
    s = 1 if up else -1
    top = base_y - s * h
    mid = base_y - s * h / 2
    pts = [
        [(cx, top), (cx - size / 4, mid), (cx + size / 4, mid)],
        [(cx - size / 4, mid), (cx - size / 2, base_y), (cx, base_y)],
        [(cx + size / 4, mid), (cx, base_y), (cx + size / 2, base_y)],
    ]
    for p in pts:
        d.polygon(p, fill=fill)


def draw():
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    # tile: rounded square, Hyrule's dusk above the horizon, Lorule's purple below
    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle([24, 24, S - 24, S - 24], radius=200, fill=255)
    hor = int(S * 0.60)
    bg = Image.new("RGBA", (S, S))
    bg.paste(vgrad(S, hor, (34, 40, 92, 255), (72, 52, 120, 255)), (0, 0))
    bg.paste(vgrad(S, S - hor, (58, 16, 52, 255), (22, 6, 26, 255)), (0, hor))
    img.paste(bg, (0, 0), mask)

    size, cx = S * 0.62, S / 2
    # glow behind the Triforce
    glow = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    triforce(ImageDraw.Draw(glow), cx, hor - 14, size, True, (255, 214, 90, 200))
    glow = glow.filter(ImageFilter.GaussianBlur(38))
    img.alpha_composite(glow)
    # the reflection below the horizon: Lorule's Triforce, dark red
    refl = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    triforce(ImageDraw.Draw(refl), cx, hor + 14, size * 0.86, False, (178, 34, 58, 255))
    a = Image.new("L", (S, S), 0)   # fades out downwards, like a reflection in water
    da = ImageDraw.Draw(a)
    for y in range(hor, S):
        da.line([(0, y), (S, y)], fill=int(235 * max(0.0, 1 - (y - hor) / (S * 0.42))))
    refl.putalpha(ImageChops.multiply(refl.getchannel("A"), a))
    img.alpha_composite(refl)
    # the Triforce: gold with a darker edge
    tri = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    td = ImageDraw.Draw(tri)
    triforce(td, cx, hor - 14, size, True, (150, 92, 18, 255))
    inner = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    triforce(ImageDraw.Draw(inner), cx, hor - 14 - 10, size - 46, True, (255, 255, 255, 255))
    goldg = vgrad(S, S, (255, 236, 140, 255), (226, 156, 32, 255))
    tri.paste(goldg, (0, 0), inner.getchannel("A"))
    img.alpha_composite(tri)
    # horizon line between the two worlds
    hl = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ImageDraw.Draw(hl).line([(110, hor), (S - 110, hor)], fill=(255, 230, 170, 150), width=8)
    img.alpha_composite(hl.filter(ImageFilter.GaussianBlur(3)))
    # keep everything inside the tile
    img.putalpha(Image.composite(img.getchannel("A"), Image.new("L", (S, S), 0), mask))
    return img


def main():
    os.makedirs(OUT, exist_ok=True)
    img = draw()
    img.resize((256, 256), Image.LANCZOS).save(os.path.join(OUT, "lorule.png"))
    sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    img.resize((256, 256), Image.LANCZOS).save(os.path.join(OUT, "lorule.ico"), sizes=sizes)
    print("wrote", os.path.join(OUT, "lorule.ico"))


if __name__ == "__main__":
    main()
