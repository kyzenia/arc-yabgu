# Makes Yabgu's desktop icons: python3 icons/make_icons.py (needs Pillow).
# The same icon as the Android app: a white capital Y on a black rounded
# square, like Bilge's B. The Y is drawn from Liberation Serif (SIL Open
# Font License), the free twin of Times New Roman, at the same size as
# Bilge's B.
import os, re
from PIL import Image, ImageChops, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
VIEW = 72        # the outline below uses a 72 x 72 grid, like the Android icon
RADIUS = 14      # corner radius on that grid
Y = ("M39.02 39.73V51.7L44.71 52.42V53.84H28.17V52.42L33.86 51.7V39.89L21.27 20.11L17.24 19.42V18"
     "H32.39V19.42L27.58 20.11L37.87 36.66L47.65 20.11L43.11 19.42V18H54.76V19.42L50.83 20.11Z")
SIZES = [16, 24, 32, 48, 64, 128, 256]


def outlines(path):
    """The closed outlines of an SVG path made of M, L, H, V, Q and Z."""
    tokens = re.findall(r"[MLHVQZ]|-?\d*\.?\d+", path)
    shapes, points, i, x, y, cmd = [], [], 0, 0.0, 0.0, None
    while i < len(tokens):
        if tokens[i].isalpha():
            cmd = tokens[i]
            i += 1
            if cmd == "Z":
                shapes.append(points)
                points = []
                continue
        num = lambda k: float(tokens[i + k])
        if cmd in "ML":
            x, y = num(0), num(1)
            points.append((x, y))
            i += 2
        elif cmd == "H":
            x = num(0)
            points.append((x, y))
            i += 1
        elif cmd == "V":
            y = num(0)
            points.append((x, y))
            i += 1
        elif cmd == "Q":
            cx, cy, ex, ey = num(0), num(1), num(2), num(3)
            for s in range(1, 17):
                t = s / 16
                points.append(((1 - t) ** 2 * x + 2 * (1 - t) * t * cx + t * t * ex,
                               (1 - t) ** 2 * y + 2 * (1 - t) * t * cy + t * t * ey))
            x, y = ex, ey
            i += 4
    return shapes


def icon(size):
    big = max(size * 16, 1024)                  # draw large, then shrink for smooth edges
    k = big / VIEW
    square = Image.new("L", (big, big), 0)
    ImageDraw.Draw(square).rounded_rectangle((0, 0, big - 1, big - 1), RADIUS * k, fill=255)
    letter = Image.new("1", (big, big), 0)
    for shape in outlines(Y):                   # even-odd fill (a Y has no holes, a B does)
        part = Image.new("1", (big, big), 0)
        ImageDraw.Draw(part).polygon([(px * k, py * k) for px, py in shape], fill=1)
        letter = ImageChops.logical_xor(letter, part)
    black = Image.new("RGBA", (big, big), (0, 0, 0, 255))
    white = Image.new("RGBA", (big, big), (255, 255, 255, 255))
    img = Image.composite(white, black, letter.convert("L"))
    img.putalpha(square)
    return img.resize((size, size), Image.LANCZOS)


def mac_icon(size):
    """macOS draws app icons smaller than their canvas (824 of 1024), so the
    square gets the same margin as other Mac apps' icons."""
    inner = round(size * 824 / 1024)
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    canvas.paste(icon(inner), ((size - inner) // 2, (size - inner) // 2))
    return canvas


images = {s: icon(s) for s in SIZES}
for s, img in images.items():
    img.save(os.path.join(HERE, "yabgu-%d.png" % s))
images[256].save(os.path.join(HERE, "yabgu.ico"), sizes=[(s, s) for s in SIZES],
                 append_images=[images[s] for s in SIZES[:-1]])
with open(os.path.join(HERE, "yabgu.svg"), "w") as f:
    f.write('<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256" viewBox="0 0 72 72">\n'
            '<rect width="72" height="72" rx="%d" fill="#000000"/>\n'
            '<path fill="#FFFFFF" fill-rule="evenodd" d="%s"/>\n</svg>\n' % (RADIUS, Y))
mac = [mac_icon(s) for s in (16, 32, 64, 128, 256, 512, 1024)]
mac[-1].save(os.path.join(HERE, "yabgu.icns"), append_images=mac[:-1])
print("made", ", ".join("yabgu-%d.png" % s for s in SIZES), "yabgu.ico, yabgu.svg and yabgu.icns")
