#!/usr/bin/env python3
"""R1 fork 1.5.4: the two tile icon packs, drawn from scratch (the stock Line
set was removed in 1.5.5-beta2).

  Minimal  thin even strokes plus one small accent detail per icon. Stored as two
           A8 masks (ink, accent) that the firmware colours with the theme's text
           and accent colours, so the pack follows every theme.
  Tiles    stock-phone style: a rounded square with a calm two-tone gradient, a
           soft top shine and a white symbol. Pre-rendered, RGB565A8.

Every symbol is drawn once, in a 100x100 design space at 4x and scaled down, so
both packs share the same shapes. Writes src/gui/shell/iconpacks.c and, with
--preview DIR, PNG previews.

    python tools/draw_iconpacks.py [--preview DIR]
"""
import math
import os
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
OUT_C = os.path.join(REPO, "src", "gui", "shell", "iconpacks.c")
SS = 4
SIZE = 112  # one size for every page; the tile keeps the Line icon's box


class Pen:
    """zoom / cx / cy: the design is enlarged by `zoom` around (cx, cy), which
    lands in the middle of the picture. Strokes keep the width asked for."""

    def __init__(self, px, ink, accent, width, zoom=1.0, cx=50.0, cy=50.0):
        self.zoom = zoom
        self.cx = cx
        self.cy = cy
        self.px = px
        self.k = px / 100.0 * zoom
        self.img = Image.new("RGBA", (px, px), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.img)
        self.ink = ink
        self.accent = accent
        self.w = width / zoom

    def p(self, x, y):
        return (self.px / 2 + (x - self.cx) * self.k, self.px / 2 + (y - self.cy) * self.k)

    def line(self, pts, colour=None, w=None):
        colour = self.ink if colour is None else colour
        w = (w or self.w) * self.k
        q = [self.p(*pt) for pt in pts]
        self.d.line(q, fill=colour, width=int(round(w)), joint="curve")
        for x, y in q:
            self.d.ellipse((x - w / 2, y - w / 2, x + w / 2, y + w / 2), fill=colour)

    def circle(self, cx, cy, r, colour=None, w=None, fill=None):
        colour = self.ink if colour is None else colour
        w = (self.w if w is None else w) * self.k
        x0, y0 = self.p(cx - r, cy - r)
        x1, y1 = self.p(cx + r, cy + r)
        if fill is not None:
            self.d.ellipse((x0, y0, x1, y1), fill=fill)
        if w > 0:
            self.d.ellipse((x0, y0, x1, y1), outline=colour, width=int(round(w)))

    def dot(self, cx, cy, r, colour=None):
        self.circle(cx, cy, r, w=0, fill=self.accent if colour is None else colour)

    def arc(self, cx, cy, r, a0, a1, colour=None, w=None):
        pts = [(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a)))
               for a in [a0 + (a1 - a0) * i / 40 for i in range(41)]]
        self.line(pts, colour, w)

    def rrect(self, x0, y0, x1, y1, r, colour=None, w=None, fill=None):
        colour = self.ink if colour is None else colour
        w = (self.w if w is None else w) * self.k
        box = (*self.p(x0, y0), *self.p(x1, y1))
        self.d.rounded_rectangle(box, radius=r * self.k, outline=colour if w > 0 else None,
                                 width=int(round(w)) if w > 0 else 0, fill=fill)

    def poly(self, pts, fill):
        self.d.polygon([self.p(*pt) for pt in pts], fill=fill)


# ---------------------------------------------------------------------------
# symbols (design space 100x100, inside roughly 16..84)
# ---------------------------------------------------------------------------
def s_music(p):
    p.line([(40, 70), (40, 26), (72, 20), (72, 62)])
    p.line([(40, 34), (72, 28)])
    p.circle(32, 70, 8, fill=p.accent)
    p.circle(64, 62, 8, fill=p.accent)


def s_streaming(p):
    p.dot(50, 54, 6)
    p.arc(50, 54, 16, 215, 325)
    p.arc(50, 54, 28, 215, 325)
    p.line([(50, 62), (50, 80)])
    p.line([(40, 80), (60, 80)])


def s_connection(p):
    p.line([(28, 36), (48, 56), (38, 66), (38, 26), (48, 36), (28, 56)])
    p.dot(66, 66, 5)
    p.arc(66, 66, 12, 225, 315)
    p.arc(66, 66, 22, 225, 315)


def s_audiobooks(p):
    p.arc(50, 50, 26, 180, 360)
    p.rrect(20, 48, 32, 68, 5, fill=p.accent, w=0)
    p.rrect(68, 48, 80, 68, 5, fill=p.accent, w=0)
    p.line([(50, 66), (38, 62), (38, 80), (50, 84), (62, 80), (62, 62), (50, 66), (50, 84)], w=p.w * 0.85)


def s_more(p):
    for x, y, acc in [(26, 26, False), (54, 26, False), (26, 54, False), (54, 54, True)]:
        if acc:
            p.rrect(x, y, x + 20, y + 20, 6, fill=p.accent, w=0)
        else:
            p.rrect(x, y, x + 20, y + 20, 6)


def s_settings(p):
    pts = []
    for i in range(32):
        a = math.radians(i * 360 / 32 - 90 / 8)
        r = 30 if (i % 4) in (1, 2) else 23
        pts.append((50 + r * math.cos(a), 50 + r * math.sin(a)))
    p.line(pts + [pts[0]])
    p.circle(50, 50, 9, fill=p.accent)


def s_gearboy(p):
    p.rrect(18, 34, 82, 70, 17)
    p.line([(32, 52), (44, 52)])
    p.line([(38, 46), (38, 58)])
    p.dot(60, 50, 4)
    p.dot(68, 56, 4)


def s_flappy_bird(p):
    p.circle(48, 54, 22)
    p.arc(40, 56, 11, 20, 160, w=p.w * 0.85)
    p.circle(58, 46, 5.5, w=p.w * 0.7)
    p.dot(59.5, 46, 2.2, p.ink)
    p.poly([(68, 52), (84, 56), (68, 62)], p.accent)
    p.line([(27, 48), (18, 42)], w=p.w * 0.85)
    p.line([(26, 54), (16, 54)], w=p.w * 0.85)


FOLDER = [(20, 72), (20, 30), (40, 30), (46, 38), (80, 38), (80, 72), (20, 72)]


def s_folder(p):
    p.line(FOLDER)
    p.rrect(20, 46, 80, 72, 4, fill=p.accent, w=0)
    p.line(FOLDER)


def s_books(p):
    p.line([(50, 32), (50, 76)])
    p.line([(50, 32), (36, 26), (20, 28), (20, 72), (36, 70), (50, 76)])
    p.line([(50, 32), (64, 26), (80, 28), (80, 72), (64, 70), (50, 76)])
    p.poly([(60, 28), (68, 26), (68, 46), (64, 42), (60, 46)], p.accent)


def s_stopwatch(p):
    p.circle(50, 56, 25)
    p.line([(44, 22), (56, 22)])
    p.line([(50, 22), (50, 31)])
    p.line([(70, 34), (75, 29)])
    p.line([(50, 56), (50, 42)], p.accent)
    p.dot(50, 56, 4)


def s_countdown(p):
    p.line([(30, 22), (70, 22)])
    p.line([(30, 78), (70, 78)])
    p.line([(34, 22), (34, 30), (50, 50), (34, 70), (34, 78)])
    p.line([(66, 22), (66, 30), (50, 50), (66, 70), (66, 78)])
    p.poly([(40, 74), (60, 74), (50, 62)], p.accent)


def s_metronome(p):
    p.line([(40, 22), (60, 22), (74, 78), (26, 78), (40, 22)])
    p.line([(32, 64), (68, 64)])
    p.line([(50, 64), (64, 30)], p.accent)
    p.dot(60, 40, 4)


def s_stats(p):
    p.line([(20, 78), (80, 78)])
    p.rrect(26, 52, 36, 78, 3)
    p.rrect(45, 36, 55, 78, 3, fill=p.accent, w=0)
    p.rrect(64, 24, 74, 78, 3)


def s_wifi(p):
    p.dot(50, 70, 6)
    for r in (16, 28, 40):
        p.arc(50, 70, r, 225, 315)


def s_bluetooth(p):
    p.line([(36, 34), (64, 62), (50, 76), (50, 24), (64, 38), (36, 66)])
    p.dot(26, 50, 4)
    p.dot(74, 50, 4)


def s_wifi_transfer(p):
    p.dot(50, 46, 5)
    p.arc(50, 46, 12, 225, 315)
    p.arc(50, 46, 23, 225, 315)
    p.line([(50, 56), (50, 76)], p.accent)
    p.line([(42, 68), (50, 76), (58, 68)], p.accent)
    p.line([(30, 84), (70, 84)])


def s_dac(p):
    p.rrect(18, 32, 82, 66, 9)
    p.circle(36, 49, 7)
    p.dot(36, 49, 3)
    p.line([(54, 44), (70, 44)])
    p.line([(54, 54), (64, 54)], p.accent)
    p.line([(50, 66), (50, 82)])


def s_airplay(p):
    p.line([(36, 64), (24, 64), (20, 60), (20, 28), (24, 24), (76, 24), (80, 28), (80, 60), (76, 64), (64, 64)])
    p.poly([(50, 54), (68, 82), (32, 82)], p.accent)


def s_dlna(p):
    p.line([(50, 30), (30, 70)])
    p.line([(50, 30), (70, 70)])
    p.line([(30, 70), (70, 70)])
    p.circle(50, 28, 9, fill=(0, 0, 0, 0))
    p.circle(28, 72, 9, fill=(0, 0, 0, 0))
    p.circle(72, 72, 9, fill=p.accent)


def s_radio(p):
    p.rrect(18, 38, 82, 78, 9)
    p.line([(30, 38), (66, 20)])
    p.circle(38, 58, 10)
    p.dot(66, 51, 4)
    p.line([(58, 64), (72, 64)], p.accent)


def s_podcast(p):
    p.rrect(40, 18, 60, 56, 10, fill=p.accent)
    p.arc(50, 44, 20, 0, 180)
    p.line([(50, 64), (50, 78)])
    p.line([(38, 80), (62, 80)])


def s_all(p):
    p.line([(20, 30), (60, 30)])
    p.line([(20, 46), (60, 46)])
    p.line([(20, 62), (46, 62)])
    p.line([(72, 70), (72, 30), (82, 36)])
    p.circle(65, 72, 7, fill=p.accent)


def s_artist(p):
    p.circle(50, 36, 13, fill=p.accent)
    p.arc(50, 82, 28, 200, 340)


def s_album(p):
    p.circle(50, 50, 30)
    p.circle(50, 50, 11, fill=p.accent, w=0)
    p.dot(50, 50, 3, (0, 0, 0, 0))


def s_album_artist(p):
    p.circle(64, 58, 20)
    p.dot(64, 58, 7)
    p.circle(32, 32, 9)
    p.arc(32, 72, 18, 200, 340)


def s_genre(p):
    p.line([(22, 28), (50, 28), (78, 56), (56, 78), (22, 44), (22, 28)])
    p.dot(34, 40, 5)


def s_year(p):
    p.rrect(20, 26, 80, 80, 9)
    p.line([(20, 42), (80, 42)])
    p.line([(36, 18), (36, 32)])
    p.line([(64, 18), (64, 32)])
    p.rrect(52, 54, 68, 70, 3, fill=p.accent, w=0)


def heart_pts(cx, cy, s):
    pts = []
    for i in range(80):
        t = 2 * math.pi * i / 80
        x = 16 * math.sin(t) ** 3
        y = 13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t)
        pts.append((cx + x * s, cy - y * s))
    return pts


def s_favourites(p):
    pts = heart_pts(50, 50, 1.9)
    p.poly(pts, p.accent)
    p.line(pts + [pts[0]])


def s_most_played(p):
    p.line([(20, 80), (80, 80)])
    p.line([(22, 68), (40, 50), (54, 60), (74, 36)])
    p.poly([(64, 32), (80, 28), (78, 44)], p.accent)


def s_playlist(p):
    p.line([(20, 30), (70, 30)])
    p.line([(20, 46), (70, 46)])
    p.line([(20, 62), (42, 62)])
    p.poly([(54, 56), (54, 82), (78, 69)], p.accent)


def s_ab_library(p):
    p.rrect(22, 24, 34, 76, 3)
    p.rrect(38, 30, 50, 76, 3, fill=p.accent)
    p.line([(56, 32), (68, 28), (80, 74), (68, 78), (56, 32)])
    p.line([(16, 82), (84, 82)])


def s_ab_continue(p):
    p.circle(50, 50, 30)
    p.poly([(43, 36), (43, 64), (66, 50)], p.accent)


def s_ab_author(p):
    p.circle(38, 34, 12)
    p.arc(38, 78, 24, 200, 340)
    p.line([(62, 76), (80, 50)], p.accent, w=p.w * 1.6)
    p.line([(58, 82), (62, 76)], w=p.w * 0.8)


def s_ab_series(p):
    p.rrect(22, 62, 78, 78, 3)
    p.rrect(26, 44, 74, 60, 3, fill=p.accent)
    p.rrect(30, 26, 70, 42, 3)


# Line icon name -> (symbol, tile colours top/bottom). Brand logos (Tidal,
# Qobuz) are not redrawn: they keep their own art in every pack.
DUSTY = {
    "rose": ((214, 128, 132), (186, 98, 106)), "clay": ((222, 156, 112), (196, 126, 84)),
    "slate": ((118, 150, 196), (90, 120, 168)), "lavender": ((156, 132, 190), (128, 104, 164)),
    "graphite": ((132, 138, 150), (106, 112, 124)), "stone": ((150, 154, 158), (122, 126, 132)),
    "sage": ((120, 172, 138), (92, 144, 110)), "sand": ((222, 186, 108), (198, 158, 80)),
    "sea": ((112, 166, 182), (84, 138, 156)), "terracotta": ((190, 134, 106), (162, 106, 80)),
    "coral": ((208, 126, 110), (180, 98, 84)), "teal": ((112, 172, 160), (84, 144, 132)),
    "mauve": ((190, 128, 168), (162, 100, 140)), "periwinkle": ((130, 140, 196), (104, 112, 170)),
}
ICONS = [
    ("icon_menu_music", s_music, "rose"),
    ("icon_menu_streaming", s_streaming, "clay"),
    ("icon_menu_wireless", s_connection, "slate"),
    ("icon_menu_audiobooks", s_audiobooks, "lavender"),
    ("icon_menu_more", s_more, "graphite"),
    ("icon_menu_settings", s_settings, "stone"),
    ("icon_menu_gearboy", s_gearboy, "sage"),
    ("icon_menu_flappy_bird", s_flappy_bird, "sand"),
    ("icon_menu_file_explorer", s_folder, "sea"),
    ("icon_menu_books", s_books, "terracotta"),
    ("icon_menu_stopwatch", s_stopwatch, "coral"),
    ("icon_menu_countdown", s_countdown, "teal"),
    ("icon_menu_metronome", s_metronome, "mauve"),
    ("icon_menu_stats", s_stats, "periwinkle"),
    ("icon_menu_wifi_settings", s_wifi, "slate"),
    ("icon_menu_bluetooth", s_bluetooth, "periwinkle"),
    ("icon_menu_wifi_transfer", s_wifi_transfer, "sea"),
    ("icon_menu_dac", s_dac, "graphite"),
    ("icon_menu_airplay", s_airplay, "lavender"),
    ("icon_menu_dlna", s_dlna, "teal"),
    ("icon_menu_radio", s_radio, "clay"),
    ("icon_menu_podcast", s_podcast, "mauve"),
    ("icon_menu_all", s_all, "rose"),
    ("icon_menu_artist", s_artist, "coral"),
    ("icon_menu_album", s_album, "slate"),
    ("icon_menu_album_artist", s_album_artist, "lavender"),
    ("icon_menu_genre", s_genre, "sage"),
    ("icon_menu_year", s_year, "sand"),
    ("icon_menu_favourites", s_favourites, "rose"),
    ("icon_menu_most_played", s_most_played, "clay"),
    ("icon_menu_playlist", s_playlist, "teal"),
    ("icon_menu_explorer", s_folder, "sea"),
    ("icon_menu_audiobook_library", s_ab_library, "terracotta"),
    ("icon_menu_audiobook_continue", s_ab_continue, "sage"),
    ("icon_menu_audiobook_author", s_ab_author, "mauve"),
    ("icon_menu_audiobook_series", s_ab_series, "periwinkle"),
]
# The home-page copies share the drawing of the plain one.
HOME_ALIASES = {
    "icon_menu_gearboy_home": "icon_menu_gearboy", "icon_menu_flappy_bird_home": "icon_menu_flappy_bird",
    "icon_menu_file_explorer_home": "icon_menu_file_explorer", "icon_menu_books_home": "icon_menu_books",
    "icon_menu_stopwatch_home": "icon_menu_stopwatch", "icon_menu_countdown_home": "icon_menu_countdown",
    "icon_menu_metronome_home": "icon_menu_metronome", "icon_menu_stats_home": "icon_menu_stats",
}


FIT = 90.0       # how much of the picture a Minimal symbol fills, of 100
MAX_ZOOM = 1.45  # a small symbol is not blown up past this
STROKE = 4.5


def fit(fn):
    """Zoom and centre that make the symbol fill FIT of the picture."""
    px = SIZE * SS
    pen = Pen(px, (255, 255, 255, 255), (255, 255, 255, 255), 3.8)
    fn(pen)
    x0, y0, x1, y1 = (v * 100.0 / px for v in pen.img.getchannel("A").getbbox())
    return min(FIT / max(x1 - x0, y1 - y0), MAX_ZOOM), (x0 + x1) / 2, (y0 + y1) / 2


def minimal_layers(fn):
    """Two masks: the ink strokes, and the accent detail, never overlapping."""
    px = SIZE * SS
    white = (255, 255, 255, 255)
    clear = (0, 0, 0, 0)
    zoom, cx, cy = fit(fn)
    ink = Pen(px, white, clear, STROKE, zoom, cx, cy)
    fn(ink)
    acc = Pen(px, clear, white, STROKE, zoom, cx, cy)
    fn(acc)
    for layer in (ink, acc):
        box = layer.img.getchannel("A").getbbox()
        if box and (min(box[:2]) <= SS or max(box[2:]) >= px - SS):
            sys.exit("%s runs off the picture" % fn.__name__)
    a_ink = ink.img.resize((SIZE, SIZE), Image.LANCZOS).getchannel("A")
    a_acc = acc.img.resize((SIZE, SIZE), Image.LANCZOS).getchannel("A")
    return a_ink, a_acc


def tile_image(fn, colours):
    px = SIZE * SS
    top, bottom = colours
    grad = Image.new("RGBA", (px, px))
    gd = ImageDraw.Draw(grad)
    for y in range(px):
        t = y / (px - 1)
        gd.line([(0, y), (px, y)], fill=tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,))
    inset = int(px * 0.06)
    mask = Image.new("L", (px, px), 0)
    ImageDraw.Draw(mask).rounded_rectangle((inset, inset, px - inset, px - inset), radius=int(px * 0.23), fill=255)
    body = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    body.paste(grad, (0, 0), mask)
    sheen = Image.new("L", (px, px), 0)
    sd = ImageDraw.Draw(sheen)
    for y in range(px // 2):
        sd.line([(0, y), (px, y)], fill=int(44 * (1 - y / (px / 2)) ** 1.6))
    sheen = ImageChops.multiply(sheen, mask)
    white = Image.new("RGBA", (px, px), (255, 255, 255, 0))
    white.putalpha(sheen)
    body.alpha_composite(white)
    edge = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    ImageDraw.Draw(edge).rounded_rectangle((inset + 2, inset + 2, px - inset - 2, px - inset - 2),
                                           radius=int(px * 0.22), outline=(255, 255, 255, 60), width=SS * 2)
    body.alpha_composite(edge)
    acc = tuple(min(255, int(c * 0.25 + 255 * 0.75)) for c in top) + (255,)
    pen = Pen(px, (255, 255, 255, 255), acc, 5.0)
    fn(pen)
    sym = pen.img.resize((int(px * 0.72), int(px * 0.72)), Image.LANCZOS)
    sh = Image.new("RGBA", sym.size, (0, 0, 0, 0))
    sh.putalpha(sym.getchannel("A").point(lambda v: int(v * 0.22)))
    off = (px - sym.size[0]) // 2
    body.alpha_composite(sh.filter(ImageFilter.GaussianBlur(SS * 2)), (off, off + SS * 3))
    body.alpha_composite(sym, (off, off))
    out = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    shadow = Image.new("RGBA", (px, px), (40, 25, 10, 0))
    shadow.putalpha(mask.point(lambda v: int(v * 0.28)))
    out.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(SS * 4)), (0, SS * 4))
    out.alpha_composite(body)
    return out.resize((SIZE, SIZE), Image.LANCZOS)


def rgb565a8(img):
    """RGB565 plane (little endian) then the A8 plane, as LVGL lays it out."""
    rgb = bytearray()
    alpha = bytearray()
    for r, g, b, a in img.getdata():
        v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        rgb += bytes((v & 0xFF, v >> 8))
        alpha.append(a)
    return bytes(rgb + alpha)


def c_bytes(name, data):
    lines = ["static const uint8_t %s[] = {" % name]
    for i in range(0, len(data), 24):
        lines.append("\t" + ",".join("0x%02x" % b for b in data[i:i + 24]) + ",")
    lines.append("};")
    return "\n".join(lines)


def c_dsc(name, data_name, cf, stride):
    return ("static const lv_image_dsc_t %s = {\n"
            "\t.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = %s, .w = %d, .h = %d, .stride = %d},\n"
            "\t.data_size = sizeof(%s),\n\t.data = %s,\n};" % (name, cf, SIZE, SIZE, stride, data_name, data_name))


def main():
    preview = None
    if "--preview" in sys.argv:
        preview = sys.argv[sys.argv.index("--preview") + 1]
        os.makedirs(preview, exist_ok=True)

    parts = ["// Generated by tools/draw_iconpacks.py -- do not edit by hand.\n"
             "// R1 fork 1.5.4: the Minimal and Tiles icon packs (see iconpacks.h).\n",
             '#include "src/gui/shell/iconpacks.h"\n#include "src/gui/shell/icons.h"\n']
    # The names the pages use for their tiles. Keys only: one clear pixel each,
    # the pack's own picture is what is drawn (iconpacks_apply).
    parts.append("static const uint8_t key_pixel[4] = {0, 0, 0, 0};\n\n" + "\n".join(
        "const lv_image_dsc_t %s = {.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888, "
        ".w = 1, .h = 1, .stride = 4}, .data_size = 4, .data = key_pixel};" % n
        for n in [i[0] for i in ICONS] + list(HOME_ALIASES)))
    table = []
    sheets = []
    for name, fn, colour in ICONS:
        short = name[len("icon_menu_"):]
        ink, acc = minimal_layers(fn)
        tile = tile_image(fn, DUSTY[colour])
        parts.append(c_bytes("min_ink_%s_data" % short, ink.tobytes()))
        parts.append(c_dsc("min_ink_%s" % short, "min_ink_%s_data" % short, "LV_COLOR_FORMAT_A8", SIZE))
        parts.append(c_bytes("min_acc_%s_data" % short, acc.tobytes()))
        parts.append(c_dsc("min_acc_%s" % short, "min_acc_%s_data" % short, "LV_COLOR_FORMAT_A8", SIZE))
        parts.append(c_bytes("tile_%s_data" % short, rgb565a8(tile)))
        parts.append(c_dsc("tile_%s" % short, "tile_%s_data" % short, "LV_COLOR_FORMAT_RGB565A8", SIZE * 2))
        table.append((name, short))
        if preview:
            m = Image.new("RGBA", (SIZE, SIZE), (238, 227, 207, 255))
            m.paste((72, 56, 38, 255), (0, 0), ink)
            m.paste((196, 120, 60, 255), (0, 0), acc)
            sheets.append((short, m, tile))
    for alias, base in HOME_ALIASES.items():
        table.append((alias, base[len("icon_menu_"):]))

    rows = ["\t{&%s, &min_ink_%s, &min_acc_%s, &tile_%s}," % (n, s, s, s) for n, s in table]
    parts.append("typedef struct {\n\tconst lv_image_dsc_t *line;\n\tconst lv_image_dsc_t *min_ink;\n"
                 "\tconst lv_image_dsc_t *min_acc;\n\tconst lv_image_dsc_t *tile;\n} pack_row_t;\n\n"
                 "static const pack_row_t ROWS[] = {\n" + "\n".join(rows) + "\n};\n")
    parts.append("""bool iconpacks_lookup(const lv_image_dsc_t *line, int pack, const lv_image_dsc_t **main_out,
					  const lv_image_dsc_t **accent_out) {
	if (main_out) {
		*main_out = line;
	}
	if (accent_out) {
		*accent_out = NULL;
	}
	if (!line) {
		return false;
	}
	for (size_t i = 0; i < sizeof(ROWS) / sizeof(ROWS[0]); i++) {
		if (ROWS[i].line != line) {
			continue;
		}
		if (pack == ICONPACK_MINIMAL) {
			if (main_out) {
				*main_out = ROWS[i].min_ink;
			}
			if (accent_out) {
				*accent_out = ROWS[i].min_acc;
			}
		} else if (main_out) {
			*main_out = ROWS[i].tile;
		}
		return true;
	}
	return false;
}
""")
    with open(OUT_C, "w", newline="\n") as f:
        f.write("\n\n".join(parts))
    print("wrote", OUT_C, os.path.getsize(OUT_C), "bytes,", len(ICONS), "symbols")

    if preview:
        cols = 9
        rows_n = (len(sheets) + cols - 1) // cols
        sheet = Image.new("RGB", (cols * 130, rows_n * 2 * 130 + 20), (238, 227, 207))
        for i, (short, m, tile) in enumerate(sheets):
            x = (i % cols) * 130 + 9
            y = (i // cols) * 130 + 9
            sheet.paste(m.convert("RGB"), (x, y))
            sheet.paste(tile, (x, y + rows_n * 130 + 20), tile)
        sheet.save(os.path.join(preview, "iconpacks-all.png"))


if __name__ == "__main__":
    main()
