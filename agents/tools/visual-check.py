#!/usr/bin/env python3
"""Pixel checks for agents/test-visual.sh.

Usage: visual-check.py focused.png unfocused.png after.png THICKNESS RADIUS SCALE

focused.png   two windows: front one has the red focused border, the one
              behind it the blue unfocused border
after.png     the front window closed: the remaining window must be red
"""
import sys
from PIL import Image

RED, BLUE = (255, 0, 0), (0, 0, 255)
fails = 0


def ok(msg):
    print("ok   " + msg)


def bad(msg):
    global fails
    fails += 1
    print("FAIL " + msg)


def check(cond, msg):
    (ok if cond else bad)(msg)


def near(p, c, tol=40):
    return all(abs(p[i] - c[i]) <= tol for i in range(3))


def bbox(img, colour):
    w, h = img.size
    px = img.load()
    xs, ys = [], []
    for y in range(h):
        for x in range(w):
            if near(px[x, y][:3], colour, 30):
                xs.append(x)
                ys.append(y)
    return (min(xs), min(ys), max(xs), max(ys)) if xs else None


def inspect(path, colour, name, thick, radius, scale):
    img = Image.open(path).convert("RGB")
    px = img.load()
    box = bbox(img, colour)
    if not box:
        bad("%s: no %s border pixels found" % (name, colour))
        return None
    x0, y0, x1, y1 = box
    t = round(thick * scale)
    r = round(radius * scale)
    ym = (y0 + y1) // 2
    xm = (x0 + x1) // 2

    # Thickness: run of border colour from the left edge at mid height.
    run = 0
    while near(px[x0 + run, ym][:3], colour, 30):
        run += 1
    check(abs(run - t) <= 1, "%s: border thickness %dpx (want %d)" % (name, run, t))

    # Content is not covered: just inside the border is the dark window.
    inner = px[xm, y0 + t + 3][:3]
    check(max(inner) < 80 and not near(inner, colour), "%s: content visible inside the border %s" % (name, inner))

    # Straight edges continuous (no seams or gaps), where this window is on top.
    return img, box, t, r


def edges_continuous(img, box, t, r, colour, name, top_only=False):
    px = img.load()
    x0, y0, x1, y1 = box
    gaps = 0
    for x in range(x0 + r, x1 - r):
        if not near(px[x, y0 + t // 2][:3], colour, 30):
            gaps += 1
    check(gaps == 0, "%s: top edge continuous (%d gaps)" % (name, gaps))
    if not top_only:
        gaps = 0
        for y in range(y0 + r, y1 - r):
            if not near(px[x0 + t // 2, y][:3], colour, 30):
                gaps += 1
            if not near(px[x1 - t // 2, y][:3], colour, 30):
                gaps += 1
        check(gaps == 0, "%s: side edges continuous (%d gaps)" % (name, gaps))


def corner_clipped(img, box, colour, r, name):
    px = img.load()
    x0, y0 = box[0], box[1]
    if r < 4:
        ok("%s: radius 0, corner clip not checked" % name)
        return
    p = px[x0, y0][:3]
    check(not near(p, colour, 60),
          "%s: outer corner pixel is outside the rounded border %s" % (name, p))


def main():
    foc, unf, aft = sys.argv[1:4]
    thick, radius, scale = int(sys.argv[4]), int(sys.argv[5]), float(sys.argv[6])

    res = inspect(foc, RED, "focused", thick, radius, scale)
    if res:
        img, box, t, r = res
        edges_continuous(img, box, t, r, RED, "focused")
        corner_clipped(img, box, RED, r, "focused")
    res = inspect(unf, BLUE, "unfocused", thick, radius, scale)
    if res:
        img, box, t, r = res
        edges_continuous(img, box, t, r, BLUE, "unfocused", top_only=True)
        corner_clipped(img, box, BLUE, r, "unfocused")

    # After closing the front window the remaining one becomes focused.
    img = Image.open(aft).convert("RGB")
    check(bbox(img, RED) is not None and bbox(img, BLUE) is None,
          "focus swap: remaining window is red, no blue left")
    sys.exit(1 if fails else 0)


main()
