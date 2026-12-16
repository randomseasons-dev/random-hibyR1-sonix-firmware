#!/usr/bin/env python3
"""R1 fork 1.5.4: the two tile icon packs, drawn from scratch (the stock Line
set was removed in 1.5.5-beta2).

  Minimal  thin even strokes plus one small accent detail per icon. Stored as two
           A8 masks (ink, accent) that the firmware colours with the theme's text
           and accent colours, so the pack follows every theme.
  Tiles    a round button in a muted colour with a very small gradient, and a
           soft off-white symbol. Pre-rendered, RGB565A8, dithered.

Every symbol is drawn once, in a 100x100 design space at 4x and scaled down, so
both packs share the same shapes. Strokes and outlines are both centred on their
path, so a line that ends on a circle's edge runs into it without a step. Writes src/gui/shell/iconpacks.c and, with
--preview DIR, PNG previews.

    python tools/draw_iconpacks.py [--preview DIR]
"""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
OUT_C = os.path.join(REPO, "src", "gui", "shell", "iconpacks.c")
SS = 4
SIZE = 112       # the Minimal pictures
TILE_SIZE = 128  # the Tiles ones (1.5.7: larger); a multiple of 4, for the dither


NOTHING = "nothing"  # a colour that leaves what is there


class Pen:
    """Draws by distance: each shape is a smooth coverage mask, so curves have no
    corners and joins no bumps.

    zoom / cx / cy: the design is enlarged by `zoom` around (cx, cy), which lands
    in the middle of the picture. Strokes keep the width asked for.

    under: the colour painted below an accent that an ink outline closes in. The
    ink mask carries ink there, so no background shows through the seam."""

    def __init__(self, px, ink, accent, width, zoom=1.0, cx=50.0, cy=50.0, under=None):
        self.zoom, self.cx, self.cy, self.px = zoom, cx, cy, px
        self.k = px / 100.0 * zoom
        self.ink = ink
        self.accent = accent
        self.under = accent if under is None else under
        self.w = width / zoom
        self.a = np.zeros((px, px, 4))  # premultiplied, 0..1
        self.Y, self.X = np.mgrid[0:px, 0:px] + 0.5

    def p(self, x, y):
        return (self.px / 2 + (x - self.cx) * self.k, self.px / 2 + (y - self.cy) * self.k)

    def paint(self, dist, colour):
        """dist: signed distance in px, negative inside. A clear colour rubs out."""
        if colour == NOTHING:
            return
        m = np.clip(0.5 - dist, 0, 1)[..., None]
        al = colour[3] / 255.0
        src = np.array([c / 255.0 * al for c in colour[:3]] + [al])
        self.a = self.a * (1 - m) + src * m

    def segments(self, q):
        best = np.full((self.px, self.px), 1e9)
        for (x0, y0), (x1, y1) in zip(q, q[1:]):
            dx, dy = x1 - x0, y1 - y0
            n = dx * dx + dy * dy
            t = np.clip(((self.X - x0) * dx + (self.Y - y0) * dy) / n, 0, 1) if n else 0
            best = np.minimum(best, np.hypot(self.X - x0 - t * dx, self.Y - y0 - t * dy))
        return best

    def line(self, pts, colour=None, w=None):
        w = (w or self.w) * self.k
        self.paint(self.segments([self.p(*pt) for pt in pts]) - w / 2, self.ink if colour is None else colour)

    def shape(self, dist, colour, w, fill, under):
        w = (self.w if w is None else w) * self.k
        if fill is not None:
            self.paint(dist, self.under if under or (w > 0 and fill == self.accent) else fill)
        if w > 0:
            self.paint(np.abs(dist) - w / 2, self.ink if colour is None else colour)

    def circle(self, cx, cy, r, colour=None, w=None, fill=None, under=False):
        x, y = self.p(cx, cy)
        self.shape(np.hypot(self.X - x, self.Y - y) - r * self.k, colour, w, fill, under)

    def dot(self, cx, cy, r, colour=None):
        self.circle(cx, cy, r, w=0, fill=self.accent if colour is None else colour)

    def arc(self, cx, cy, r, a0, a1, colour=None, w=None):
        pts = [(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a)))
               for a in [a0 + (a1 - a0) * i / 60 for i in range(61)]]
        self.line(pts, colour, w)

    def rrect(self, x0, y0, x1, y1, r, colour=None, w=None, fill=None, under=False):
        ax, ay = self.p(x0, y0)
        bx, by = self.p(x1, y1)
        r *= self.k
        qx = np.abs(self.X - (ax + bx) / 2) - (bx - ax) / 2 + r
        qy = np.abs(self.Y - (ay + by) / 2) - (by - ay) / 2 + r
        dist = np.hypot(np.maximum(qx, 0), np.maximum(qy, 0)) + np.minimum(np.maximum(qx, qy), 0) - r
        self.shape(dist, colour, w, fill, under)

    def poly(self, pts, fill, under=False):
        q = [self.p(*pt) for pt in pts]
        q.append(q[0])
        inside = np.zeros((self.px, self.px), bool)
        for (x0, y0), (x1, y1) in zip(q, q[1:]):
            if y0 != y1:
                inside ^= ((y0 > self.Y) != (y1 > self.Y)) & (self.X < (x1 - x0) * (self.Y - y0) / (y1 - y0) + x0)
        # A little rounding, so a triangle matches the round stroke ends.
        d = self.segments(q)
        self.paint(np.where(inside, -d, d) - 0.8 * self.k, self.under if under else fill)


def bbox(a):
    ys, xs = np.nonzero(a[..., 3] > 0.02)
    return xs.min(), ys.min(), xs.max() + 1, ys.max() + 1


def shrink(a):
    """4x premultiplied picture down to its real size."""
    n = a.shape[0] // SS
    return a.reshape(n, SS, n, SS, -1).mean(axis=(1, 3))


# ---------------------------------------------------------------------------
# symbols (design space 100x100, inside roughly 16..84)
# ---------------------------------------------------------------------------
def s_music(p):
    p.line([(40, 70), (40, 26), (72, 20), (72, 62)])
    p.line([(40, 34), (72, 28)])
    p.circle(32, 70, 8, fill=p.accent)
    p.circle(64, 62, 8, fill=p.accent)


def s_streaming(p):
    p.line([(50, 54), (50, 80)])
    p.dot(50, 54, 6)
    p.arc(50, 54, 16, 215, 325)
    p.arc(50, 54, 28, 215, 325)
    p.line([(40, 80), (60, 80)])


def s_connection(p):
    p.line([(28, 36), (48, 56), (38, 66), (38, 26), (48, 36), (28, 56)])
    p.dot(66, 66, 5)
    p.arc(66, 66, 12, 225, 315)
    p.arc(66, 66, 22, 225, 315)


def s_audiobooks(p):
    p.arc(50, 50, 26, 180, 360)
    p.rrect(18, 48, 30, 68, 5, fill=p.accent, w=0)
    p.rrect(70, 48, 82, 68, 5, fill=p.accent, w=0)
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
        a = math.radians(i * 360 / 32 - 90 / 16 * 3)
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
    p.poly([(69, 50), (85, 56), (69, 62)], p.accent)
    p.circle(48, 54, 22)
    p.arc(44, 56, 10, 25, 155, w=p.w * 0.85)
    p.circle(56, 46.5, 5.5, w=p.w * 0.7)
    p.dot(57.5, 46.5, 2.2, p.ink)
    p.line([(27, 48), (18, 42)], w=p.w * 0.85)
    p.line([(26, 54), (16, 54)], w=p.w * 0.85)


FOLDER = [(20, 72), (20, 30), (40, 30), (46, 38), (80, 38), (80, 72), (20, 72)]


def s_folder(p):
    p.rrect(20, 49, 80, 72, 0, fill=p.under, w=0)  # no seam at the outline
    p.rrect(20, 46, 80, 72, 0, fill=p.accent, w=0)
    p.line(FOLDER)


def s_books(p):
    p.poly([(60, 28), (68, 26), (68, 46), (64, 42), (60, 46)], p.accent)
    p.line([(50, 32), (50, 76)])
    p.line([(50, 32), (36, 26), (20, 28), (20, 72), (36, 70), (50, 76)])
    p.line([(50, 32), (64, 26), (80, 28), (80, 72), (64, 70), (50, 76)])


def s_stopwatch(p):
    p.circle(50, 56, 25)
    p.line([(44, 22), (56, 22)])
    p.line([(50, 22), (50, 31)])
    p.line([(67.7, 38.3), (75, 31)])
    p.line([(50, 56), (50, 42)], p.accent)
    p.dot(50, 56, 4)


def s_countdown(p):
    p.line([(30, 22), (70, 22)])
    p.line([(30, 78), (70, 78)])
    p.line([(34, 22), (34, 30), (50, 50), (34, 70), (34, 78)])
    p.line([(66, 22), (66, 30), (50, 50), (66, 70), (66, 78)])
    p.poly([(40, 74), (60, 74), (50, 62)], p.accent)


def s_metronome(p):
    p.line([(50, 64), (57, 34)], p.accent)
    p.dot(55, 42.5, 4.5)
    p.line([(40, 22), (60, 22), (74, 78), (26, 78), (40, 22)])
    p.line([(29.5, 64), (70.5, 64)])


def s_stats(p):
    p.rrect(26, 52, 36, 78, 3)
    p.rrect(45, 36, 55, 78, 3, fill=p.accent, w=0)
    p.rrect(64, 24, 74, 78, 3)
    p.line([(18, 78), (82, 78)])  # last: the bars stand behind it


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
    p.line([(50, 64), (50, 80)])
    p.line([(38, 80), (62, 80)])


def s_all(p):
    p.line([(20, 30), (60, 30)])
    p.line([(20, 46), (60, 46)])
    p.line([(20, 62), (46, 62)])
    p.line([(72, 72), (72, 30), (82, 36)])
    p.circle(65, 72, 7, fill=p.accent)


def s_artist(p):
    p.circle(50, 36, 13, fill=p.accent)
    p.arc(50, 82, 28, 200, 340)


def s_album(p):
    p.circle(50, 50, 30)
    p.circle(50, 50, 11, fill=p.accent, w=0)
    p.dot(50, 50, 3, (0, 0, 0, 0))


def s_album_artist(p):
    p.circle(32, 32, 9)
    p.arc(32, 72, 18, 200, 340)
    p.circle(64, 58, 20, fill=(0, 0, 0, 0))
    p.dot(64, 58, 7)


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
    p.poly(pts, p.accent, under=True)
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
    p.rrect(21, 24, 33, 80, 3)
    p.rrect(38, 30, 50, 80, 3, fill=p.accent)
    p.line([(56, 31), (67, 28), (80, 77), (69, 80), (56, 31)])
    p.line([(15, 80), (85, 80)])


def s_ab_continue(p):
    p.circle(50, 50, 30)
    p.poly([(43, 36), (43, 64), (66, 50)], p.accent)


def s_ab_author(p):
    p.circle(38, 34, 12)
    p.arc(38, 78, 24, 200, 325)
    p.line([(62, 76), (80, 50)], p.accent, w=p.w * 1.6)
    p.line([(58, 82), (62, 76)], w=p.w * 0.8)


def s_ab_series(p):
    p.rrect(30, 22, 70, 36, 3)
    p.rrect(26, 43, 74, 57, 3, fill=p.accent)
    p.rrect(22, 64, 78, 78, 3)


# Line icon name -> (symbol, tile colours top/bottom). Brand logos (Tidal,
# Qobuz) are not redrawn: they keep their own art in every pack.
# Muted, a little warm, none brighter than its neighbours.
DUSTY = {
    "rose": (186, 104, 106), "clay": (199, 137, 99), "slate": (101, 133, 170), "lavender": (136, 116, 164),
    "graphite": (98, 103, 113), "stone": (129, 138, 143), "sage": (113, 151, 124), "sand": (199, 162, 98),
    "sea": (98, 147, 160), "terracotta": (172, 119, 91), "coral": (192, 117, 100), "teal": (95, 147, 138),
    "mauve": (161, 112, 141), "periwinkle": (114, 123, 168),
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


def fit(fn, full=FIT, biggest=MAX_ZOOM, stroke=3.8, size=SIZE):
    """Zoom and centre that make the symbol fill `full` of the picture."""
    px = size * SS
    white = (255, 255, 255, 255)
    pen = Pen(px, white, white, stroke)
    fn(pen)
    x0, y0, x1, y1 = (v * 100.0 / px for v in bbox(pen.a))
    return min(full / max(x1 - x0, y1 - y0), biggest), (x0 + x1) / 2, (y0 + y1) / 2


def minimal_layers(fn):
    """Two masks, the ink and the accent detail. The firmware lays the accent
    over the ink, so ink carries on under an accent it closes in."""
    px = SIZE * SS
    white = (255, 255, 255, 255)
    clear = (0, 0, 0, 0)
    zoom, cx, cy = fit(fn)
    ink = Pen(px, white, NOTHING, STROKE, zoom, cx, cy, under=white)
    fn(ink)
    acc = Pen(px, clear, white, STROKE, zoom, cx, cy)
    fn(acc)
    out = []
    for layer in (ink, acc):
        box = bbox(layer.a)
        if min(box[:2]) <= SS or max(box[2:]) >= px - SS:
            sys.exit("%s runs off the picture" % fn.__name__)
        out.append(Image.fromarray(np.rint(shrink(layer.a)[..., 3] * 255).astype(np.uint8), "L"))
    return out


def blur(mask, radius):
    im = Image.fromarray(np.rint(np.clip(mask, 0, 1) * 255).astype(np.uint8), "L")
    return np.asarray(im.filter(ImageFilter.GaussianBlur(radius))) / 255.0


# Tiles symbols (1.5.7). Centred between their weight and the smallest circle
# round them, so a note does not lean to one side, and as large as each other to
# the eye: EVEN is the mean of the farthest point and the half width, FILL what no
# point goes beyond, both as a share of the button's radius.
DISC = 0.462  # the button's radius, as a share of the picture
EVEN, FILL, TILE_ZOOM, TILE_STROKE = 0.705, 0.80, 1.12, 5.2
# The R1's screen shows colours stronger than a computer's: 80 % of the colour.
TILE_COLOUR = 0.80


def soften(c):
    grey = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]
    return tuple(int(round(grey + (v - grey) * TILE_COLOUR)) for v in c)


def enclosing_centre(pts):
    c = pts.mean(0)
    for i in range(1, 900):
        d = np.hypot(*(pts - c).T)
        c = c + (pts[d.argmax()] - c) / (i + 1)
    return c


def balanced(fn):
    """Zoom and centre of a symbol on its button."""
    px = TILE_SIZE * SS
    white = (255, 255, 255, 255)
    zoom, x, y = fit(fn, 54.0, 0.80, 5.0, TILE_SIZE)
    for _ in range(4):
        pen = Pen(px, white, white, TILE_STROKE, zoom, x, y)
        fn(pen)
        a = pen.a[..., 3]
        ys, xs = np.nonzero(a > 0.5)
        m = a[ys, xs]
        weight = np.array([(xs * m).sum(), (ys * m).sum()]) / m.sum() * 100 / px - 50
        edge = np.concatenate([np.stack([xs[ys == v][[0, -1]], [v, v]], 1) for v in np.unique(ys)]) * 100.0 / px - 50
        mid = (weight + enclosing_centre(edge)) / 2
        x += mid[0] / zoom
        y += mid[1] / zoom
        far = np.hypot(*(edge - mid).T).max() / (DISC * 100)
        half = np.abs(edge - mid).max() / (DISC * 100)
        zoom = min(zoom * min(EVEN * 2 / (far + half), FILL / far), TILE_ZOOM)
    return zoom, x, y


def tile_image(fn, base):
    """A round button: premultiplied 0..1, TILE_SIZE x TILE_SIZE."""
    base = soften(base)
    px = TILE_SIZE * SS
    yy, xx = np.mgrid[0:px, 0:px] + 0.5
    r = px * DISC
    cx, cy = px / 2, px * 0.482
    disc = np.clip(r + 0.5 - np.hypot(xx - cx, yy - cy), 0, 1)
    # The gradient: lit from the upper left, about a tenth either way.
    t = np.clip(((xx - cx) * 0.35 + (yy - cy)) / (2 * r) + 0.5, 0, 1)[..., None]
    b = np.array(base) / 255.0
    body = (b + (1 - b) * 0.15) * (1 - t) + b * 0.90 * t
    # A thin lighter rim fading downwards.
    ring = np.clip(1 - np.abs(r - 1.5 * SS - np.hypot(xx - cx, yy - cy)) / (1.2 * SS), 0, 1)[..., None]
    body = body + (1 - body) * ring * 0.20 * (1 - t)

    zoom, gx, gy = balanced(fn)
    white = (255, 251, 244, 255)
    soft = tuple(int(round(white[i] * 0.74 + base[i] * 0.26)) for i in range(3)) + (255,)
    pen = Pen(px, white, soft, TILE_STROKE, zoom, gx, gy)
    fn(pen)
    sym = np.roll(pen.a, int(round(cy - px / 2)), axis=0)
    shade = np.roll(blur(sym[..., 3], SS * 1.6), int(SS * 1.2), axis=0)[..., None]
    body = body * (1 - shade * 0.16)
    body = body * (1 - sym[..., 3:]) + sym[..., :3]

    drop = np.roll(blur(disc, SS * 2.2), int(SS * 1.8), axis=0) * 0.20
    out = np.zeros((px, px, 4))
    out[..., :3] = np.array((40, 28, 18)) / 255.0 * drop[..., None] * (1 - disc[..., None]) + body * disc[..., None]
    out[..., 3] = drop * (1 - disc) + disc
    return shrink(out)


def tile_preview(a):
    al = a[..., 3:]
    rgb = np.where(al > 0, a[..., :3] / np.maximum(al, 1e-6), 0)
    return Image.fromarray(np.rint(np.clip(np.concatenate([rgb, al], 2), 0, 1) * 255).astype(np.uint8), "RGBA")


BAYER = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]])


def rgb565a8(a):
    """RGB565 plane (little endian) then the A8 plane, as LVGL lays it out. The
    colours are dithered: so small a gradient would show steps in 565."""
    al = a[..., 3:]
    rgb = np.clip(np.where(al > 0, a[..., :3] / np.maximum(al, 1e-6), 0), 0, 1)
    d = (np.tile(BAYER, (a.shape[0] // 4, a.shape[1] // 4)) + 0.5) / 16
    r, g, b = (np.minimum(np.floor(rgb[..., i] * m + d), m).astype(np.uint16) for i, m in enumerate((31, 63, 31)))
    v = ((r << 11) | (g << 5) | b).astype("<u2")
    return v.tobytes() + np.rint(al * 255).astype(np.uint8).tobytes()


def c_bytes(name, data):
    lines = ["static const uint8_t %s[] = {" % name]
    for i in range(0, len(data), 24):
        lines.append("\t" + ",".join("0x%02x" % b for b in data[i:i + 24]) + ",")
    lines.append("};")
    return "\n".join(lines)


def c_dsc(name, data_name, cf, stride, size=SIZE):
    return ("static const lv_image_dsc_t %s = {\n"
            "\t.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = %s, .w = %d, .h = %d, .stride = %d},\n"
            "\t.data_size = sizeof(%s),\n\t.data = %s,\n};" % (name, cf, size, size, stride, data_name, data_name))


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
        parts.append(c_dsc("tile_%s" % short, "tile_%s_data" % short, "LV_COLOR_FORMAT_RGB565A8", TILE_SIZE * 2, TILE_SIZE))
        table.append((name, short))
        if preview:
            sheets.append((ink, acc, tile))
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
        for label, paper, ink, accent in (("light", (245, 243, 240), (40, 40, 42), (214, 120, 60)),
                                          ("sepia", (238, 227, 207), (72, 56, 38), (196, 120, 60)),
                                          ("dark", (18, 18, 20), (236, 236, 238), (230, 140, 70))):
            sheet = Image.new("RGB", (cols * 130 + 10, rows_n * 2 * 130 + 40), paper)
            for i, (mi, ma, tile) in enumerate(sheets):
                x = (i % cols) * 130 + 9
                y = (i // cols) * 130 + 9
                sheet.paste(ink, (x, y), mi)
                sheet.paste(accent, (x, y), ma)
                t = tile_preview(tile)
                sheet.paste(t, (x, y + rows_n * 130 + 20), t)
            sheet.save(os.path.join(preview, "iconpacks-%s.png" % label))


if __name__ == "__main__":
    main()
