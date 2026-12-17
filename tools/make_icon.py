"""Generates src/app.ico (python tools/make_icon.py [preview.png]). Requires Pillow."""
import sys
from pathlib import Path
from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
SS = 8

BEZEL = (58, 63, 71, 255)
EDGE = (138, 144, 153, 255)
SCREEN_TOP = (36, 66, 128)
SCREEN_BOTTOM = (17, 36, 77)
MOON = (255, 213, 74, 255)
STAR = (255, 236, 170, 255)


def render(size):
    n = size * SS
    u = n / 16.0
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    def box(x0, y0, x1, y1):
        return [round(x0 * u), round(y0 * u), round(x1 * u) - 1, round(y1 * u) - 1]

    edge = max(SS, round(0.4 * u))
    d.rounded_rectangle(box(6.6, 11.5, 9.4, 13.6), radius=0, fill=BEZEL)
    d.rounded_rectangle(box(4.0, 13.2, 12.0, 14.8), radius=round(0.6 * u), fill=BEZEL, outline=EDGE, width=edge)
    d.rounded_rectangle(box(0.6, 1.6, 15.4, 12.2), radius=round(1.4 * u), fill=BEZEL, outline=EDGE, width=edge)

    sx0, sy0, sx1, sy1 = box(1.9, 2.9, 14.1, 10.9)
    screen = Image.new("RGBA", (sx1 - sx0 + 1, sy1 - sy0 + 1))
    h = screen.height
    for y in range(h):
        t = y / max(1, h - 1)
        c = tuple(round(a + (b - a) * t) for a, b in zip(SCREEN_TOP, SCREEN_BOTTOM)) + (255,)
        ImageDraw.Draw(screen).line([(0, y), (screen.width, y)], fill=c)
    mask = Image.new("L", screen.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, screen.width - 1, screen.height - 1], radius=round(0.5 * u), fill=255)
    img.paste(screen, (sx0, sy0), mask)

    moon = Image.new("L", (n, n), 0)
    md = ImageDraw.Draw(moon)
    cx, cy, r = 7.6 * u, 6.9 * u, 2.9 * u
    md.ellipse([cx - r, cy - r, cx + r, cy + r], fill=255)
    cx2, cy2, r2 = 9.1 * u, 5.7 * u, 2.6 * u
    md.ellipse([cx2 - r2, cy2 - r2, cx2 + r2, cy2 + r2], fill=0)
    img.paste(Image.new("RGBA", (n, n), MOON), (0, 0), moon)

    if size >= 32:
        for x, y, rr in ((11.6, 4.6, 0.45), (12.6, 7.4, 0.3), (10.4, 8.9, 0.25)):
            d.ellipse([(x - rr) * u, (y - rr) * u, (x + rr) * u, (y + rr) * u], fill=STAR)

    return img.resize((size, size), Image.LANCZOS)


def main():
    root = Path(__file__).resolve().parent.parent
    images = [render(s) for s in SIZES]
    out = root / "src" / "app.ico"
    images[-1].save(out, format="ICO", sizes=[(s, s) for s in SIZES], append_images=images[:-1])
    print(f"wrote {out} ({out.stat().st_size} bytes)")
    if len(sys.argv) > 1:
        tiles = [(img, s) for img, s in zip(images, SIZES)]
        w = sum(s for _, s in tiles) + 16 * (len(tiles) + 1)
        sheet = Image.new("RGBA", (w * 2, 300), (0, 0, 0, 0))
        for half, bg in enumerate(((255, 255, 255, 255), (32, 32, 32, 255))):
            ImageDraw.Draw(sheet).rectangle([half * w, 0, half * w + w - 1, 299], fill=bg)
            x = half * w + 16
            for img, s in tiles:
                sheet.alpha_composite(img, (x, 150 - s // 2))
                x += s + 16
        sheet.save(sys.argv[1])
        print(f"preview {sys.argv[1]}")


if __name__ == "__main__":
    main()
