#!/usr/bin/env python3
"""R1 fork 1.5.4-beta2: bakes a thin soft shadow under every tile icon
(icon_menu_*) in src/gui/shell/icons.c, so tiles look slightly raised.

The shadow is part of the picture, so drawing it costs nothing at run time.
Each canvas grows by PAD px on every side (the icon stays centred); the
shadow is the icon's own outline, OFFSET px down, softened by BLUR px, at
STRENGTH of a dark brown.

Run once after svg_to_lvgl.py has (re)generated icons.c. It marks what it has
done in a comment, and refuses to run twice on the same file.

    python tools/bake_icon_shadows.py
"""
import os
import re
import sys

from PIL import Image, ImageFilter

PAD = 6
OFFSET = 3
BLUR = 2.2
STRENGTH = 0.38
COLOUR = (60, 40, 20)
MARK = "/* icon_menu_* shadows baked by tools/bake_icon_shadows.py */"

HERE = os.path.dirname(os.path.abspath(__file__))
PATH = os.path.join(HERE, "..", "src", "gui", "shell", "icons.c")


def to_c(data):
    lines = []
    for i in range(0, len(data), 12):
        lines.append("\t" + ", ".join("0x%02x" % b for b in data[i:i + 12]) + ",")
    return "\n".join(lines)


def bake(im):
    w, h = im.size
    out = Image.new("RGBA", (w + 2 * PAD, h + 2 * PAD), (0, 0, 0, 0))
    alpha = im.getchannel("A").point(lambda v: int(v * STRENGTH))
    shadow = Image.new("RGBA", im.size, COLOUR + (0,))
    shadow.putalpha(alpha)
    layer = Image.new("RGBA", out.size, (0, 0, 0, 0))
    layer.paste(shadow, (PAD, PAD + OFFSET), shadow)
    layer = layer.filter(ImageFilter.GaussianBlur(BLUR))
    out.alpha_composite(layer)
    out.alpha_composite(im, (PAD, PAD))
    return out


def main():
    src = open(PATH, encoding="utf-8").read()
    if MARK in src:
        sys.exit("shadows are already baked into icons.c")
    names = re.findall(r"const lv_image_dsc_t (icon_menu_\w+) = \{", src)
    for n in names:
        head = re.search(r"(const lv_image_dsc_t " + n + r" = \{.*?)\.w = (\d+),\s*\.h = (\d+),\s*\.stride = (\d+),", src, re.S)
        cf = re.search(r"const lv_image_dsc_t " + n + r" = \{.*?cf = (\w+)", src, re.S).group(1)
        if not cf.endswith("ARGB8888"):
            print("skipping", n, cf)
            continue
        w, h = int(head.group(2)), int(head.group(3))
        body = re.search(r"(static const uint8_t " + n + r"_data\[\] = \{\n)(.*?)(\n\};)", src, re.S)
        data = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body.group(2)))
        im = Image.frombytes("RGBA", (w, h), data[:w * h * 4], "raw", "BGRA")
        out = bake(im)
        raw = out.tobytes("raw", "BGRA")
        src = src[:body.start(2)] + to_c(raw) + src[body.end(2):]
        head = re.search(r"(const lv_image_dsc_t " + n + r" = \{.*?)\.w = (\d+),\s*\.h = (\d+),\s*\.stride = (\d+),", src, re.S)
        nw, nh = out.size
        new = head.group(1) + ".w = %d,\n\t\t.h = %d,\n\t\t.stride = %d," % (nw, nh, nw * 4)
        src = src[:head.start()] + new + src[head.end():]
        print(n, (w, h), "->", (nw, nh))
    src = MARK + "\n" + src
    open(PATH, "w", encoding="utf-8", newline="\n").write(src)
    print("baked", len(names))


main()
