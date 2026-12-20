#!/usr/bin/env python3
"""Render koto's boot screens: 480 x 800 baseline JPEGs for the stock boot script.

S11jpeg_display_shell shows /etc/logo.jpeg, logo1.jpeg or logo2.jpeg (a theme byte in mtd5 picks one) with
cmd_jpeg_display from the moment /dev/fb0 exists until koto draws. The overlay keeps the stock logos by default.
--install NAME overrides all three. The framebuffer is RGB565, so each screen is
dithered to 565 here (its gradients would band) and saved with every channel at a 565 level; --preview also writes
what the R1 shows. Fonts come from build/fontgen (tools/fonts/gen.sh installs them).

    python3 tools/bootscreen/render.py [--out build/bootscreen] [--preview] [NAME...]
    python3 tools/bootscreen/render.py --install NAME

To look at one on the R1 without an image: adb push it to /tmp and run cmd_jpeg_display /tmp/NAME.jpeg (it stays
until koto redraws).
"""

import argparse
import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

W, H = 480, 800
ROOT = Path(__file__).resolve().parents[2]
FONT_ROOT = ROOT / "build/fontgen/node_modules/@fontsource"
RNG = np.random.default_rng(7)  # fixed: the same screens on every run
OVERLAY_ETC = ROOT / "tools/packer/overlays/r1player/etc"
LOGOS = ("logo.jpeg", "logo1.jpeg", "logo2.jpeg")  # every theme byte shows the same screen


# ---- fonts and text -------------------------------------------------------------------------------------------

def inter(weight, size, root):
    return ImageFont.truetype(str(root / f"inter/files/inter-latin-{weight}-normal.woff2"), size)


def serif(size, root, italic=False):
    style = "italic" if italic else "normal"
    return ImageFont.truetype(str(root / f"dm-serif-display/files/dm-serif-display-latin-400-{style}.woff2"), size)


def text_mask(text, f, cx, cy, tracking=0.0):
    """An L mask of text centred on (cx, cy) by its ink box, tracking px between letters."""
    m = Image.new("L", (W, H), 0)
    d = ImageDraw.Draw(m)
    widths = [f.getlength(c) for c in text]
    total = sum(widths) + tracking * (len(text) - 1)
    _, t, _, b = f.getbbox(text)
    x, y = cx - total / 2, cy - (t + b) / 2
    for c, w in zip(text, widths):
        d.text((x, y), c, font=f, fill=255)
        x += w + tracking
    return m


# ---- float image helpers (H x W x 3, 0..1) --------------------------------------------------------------------

def rgb(hexstr):
    return np.array([int(hexstr[i:i + 2], 16) for i in (1, 3, 5)], dtype=np.float32) / 255


YY, XX = np.mgrid[0:H, 0:W].astype(np.float32)


def vgrad(stops):
    """Vertical gradient through (y fraction, colour) stops."""
    t = YY[:, :, None] / (H - 1)
    out = np.zeros((H, W, 3), np.float32)
    for (t0, c0), (t1, c1) in zip(stops, stops[1:]):
        k = np.clip((t - t0) / max(t1 - t0, 1e-6), 0, 1)
        sel = (t >= t0) & (t <= t1)
        out = np.where(sel, rgb(c0) * (1 - k) + rgb(c1) * k, out)
    return out


def blob(cx, cy, rx, ry, colour, strength=1.0):
    """A soft gaussian light, to add."""
    g = np.exp(-(((XX - cx) / rx) ** 2 + ((YY - cy) / ry) ** 2))
    return g[:, :, None] * rgb(colour) * strength


def layer_from_mask(mask, colour, alpha=1.0):
    a = np.asarray(mask, np.float32)[:, :, None] / 255 * alpha
    return a, rgb(colour) if isinstance(colour, str) else colour


def over(img, mask, colour, alpha=1.0):
    a, c = layer_from_mask(mask, colour, alpha)
    return img * (1 - a) + c * a


def glow(img, mask, colour, radius, strength=1.0):
    """Add a blurred copy of mask in colour (screen-like light)."""
    blurred = mask.filter(ImageFilter.GaussianBlur(radius))
    a = np.asarray(blurred, np.float32)[:, :, None] / 255 * strength
    return 1 - (1 - img) * (1 - a * rgb(colour))


def grain(img, amount):
    n = RNG.normal(0, amount, (H, W, 1)).astype(np.float32)
    return img + n


def vignette(img, strength=0.55, power=2.2):
    d = np.sqrt(((XX - W / 2) / (W * 0.75)) ** 2 + ((YY - H / 2) / (H * 0.62)) ** 2)
    return img * (1 - strength * np.clip(d, 0, 1) ** power)[:, :, None]


def canvas_mask():
    m = Image.new("L", (W, H), 0)
    return m, ImageDraw.Draw(m)


# ---- RGB565 ---------------------------------------------------------------------------------------------------

BAYER = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.float32) / 16 - 0.5 + 1 / 32


def to565(img):
    """img (float 0..1) dithered to RGB565 and written back at full 8-bit levels: r5 -> r5 << 3 | r5 >> 2, so a
    decoder that truncates or rounds lands on the same 565 colour."""
    th = np.tile(BAYER, (H // 4 + 1, W // 4 + 1))[:H, :W, None]
    levels = np.array([31, 63, 31], np.float32)
    q = np.clip(np.floor(np.clip(img, 0, 1) * levels + 0.5 + th), 0, levels).astype(np.uint16)
    r, g, b = q[..., 0], q[..., 1], q[..., 2]
    out = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1)
    return Image.fromarray(out.astype(np.uint8), "RGB")


def as_shown(jpeg_path):
    """What the R1's 16-bit framebuffer shows for a JPEG (truncated to 565)."""
    a = np.asarray(Image.open(jpeg_path).convert("RGB")).astype(np.uint16)
    r, g, b = a[..., 0] >> 3, a[..., 1] >> 2, a[..., 2] >> 3
    out = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1)
    return Image.fromarray(out.astype(np.uint8), "RGB")


# ---- the screens ----------------------------------------------------------------------------------------------

def strings(fr):
    """Thirteen koto strings in low light, their bridges in a diagonal, one plucked in blue light."""
    img = vgrad([(0, "#0A0E1C"), (0.55, "#06070D"), (1, "#120A08")])
    img += blob(W * 0.5, H * 1.05, 360, 260, "#5A2A12", 0.55)  # warm light off the wood below
    img += blob(W * 0.5, H * 0.24, 300, 160, "#1B2B5C", 0.45)  # cool haze behind the name
    lines, d = canvas_mask()
    pluck, dp = canvas_mask()
    bridges, db = canvas_mask()
    top, bottom = 330, 840
    n, plucked = 13, 8
    for i in range(n):
        u = i - (n - 1) / 2
        x0, x1 = W / 2 + u * 15, W / 2 + u * 33  # converging upward: a little perspective
        if i == plucked:
            # a sounding string: blurred between its two extremes (a lens of faint light), bright down the middle
            for k in range(-6, 7):
                amp = 9 * k / 6
                pts = [(x0 + (x1 - x0) * t + amp * math.sin(math.pi * t), top + (bottom - top) * t)
                       for t in np.linspace(0, 1, 120)]
                dp.line(pts, fill=60 if k else 255, width=2 if k == 0 else 1)
        else:
            d.line([(x0, top), (x1, bottom)], fill=150, width=1)
        # the bridge (ji): a small ivory trapezoid under the string, on a curve running down and across
        t = 0.30 + 0.035 * i + 0.05 * math.sin(i * 0.9)
        bx, by = x0 + (x1 - x0) * t, top + (bottom - top) * t
        sz = 0.75 + 0.5 * t
        db.polygon([(bx - 9 * sz, by + 5 * sz), (bx - 3 * sz, by - 4 * sz), (bx + 3 * sz, by - 4 * sz),
                    (bx + 9 * sz, by + 5 * sz)], fill=255)
    fade = np.clip((YY - top) / 140, 0, 1)[:, :, None]  # strings come out of the dark
    lines_a = np.asarray(lines, np.float32)[:, :, None] / 255 * fade
    img = glow(img, bridges, "#E8D8BE", 6, 0.3)
    img = over(img, bridges, "#D9C9AE", 0.92)
    img = img * (1 - lines_a * 0.8) + rgb("#C9C2B8") * lines_a * 0.8
    img = glow(img, pluck, "#4C8DFF", 16, 0.8)
    img = glow(img, pluck, "#8FC0FF", 3, 0.6)
    img = 1 - (1 - img) * (1 - np.asarray(pluck, np.float32)[:, :, None] / 255 * rgb("#DDEBFF"))
    name = text_mask("koto", serif(118, fr), W / 2, 205)
    img = glow(img, name, "#6FA4FF", 22, 0.45)
    img = over(img, name, "#F4F1EC")
    return grain(vignette(img, 0.45), 0.012)


def aurora_bg():
    """Soft colour light drifting across black."""
    img = np.zeros((H, W, 3), np.float32) + rgb("#04040A")
    img += blob(90, 170, 260, 210, "#3B1FA8", 0.95)
    img += blob(420, 300, 230, 260, "#0E6BD8", 0.85)
    img += blob(150, 560, 280, 220, "#C2237A", 0.75)
    img += blob(410, 700, 260, 200, "#F08A2B", 0.55)
    img += blob(250, 420, 180, 120, "#7A4CFF", 0.35)
    # a ribbon of light swept across
    ribbon, d = canvas_mask()
    pts = [(x, 470 + 80 * math.sin(x / 95 + 0.6) - x * 0.25) for x in range(-20, W + 21, 4)]
    d.line(pts, fill=255, width=36)
    img = glow(img, ribbon, "#9FD4FF", 40, 0.35)
    return vignette(img, 0.6, 1.8)


def blurred(img, radius):
    return np.asarray(Image.fromarray((np.clip(img, 0, 1) * 255).astype(np.uint8)).filter(
        ImageFilter.GaussianBlur(radius)), np.float32) / 255


def frost(img, mask, radius=18, lift=0.10, keep=0.75):
    """Frosted glass in mask: the light behind it blurred, a little milky."""
    a = np.asarray(mask.filter(ImageFilter.GaussianBlur(0.8)), np.float32)[:, :, None] / 255
    return img * (1 - a) + (blurred(img, radius) * keep + lift) * a


def rim(img, mask, width=2, alpha=0.6, light=(-1, -1)):
    """A glass edge: brighter where it faces the light (top left), faint on the far side."""
    m = np.asarray(mask, np.float32) / 255
    inner = np.asarray(mask.filter(ImageFilter.MinFilter(2 * width + 1)), np.float32) / 255
    edge = np.clip(m - inner, 0, 1)
    gy, gx = np.gradient(np.asarray(mask.filter(ImageFilter.GaussianBlur(3)), np.float32))
    n = np.sqrt(gx ** 2 + gy ** 2) + 1e-6
    facing = np.clip((-(gx * light[0] + gy * light[1]) / n) * 0.5 + 0.5, 0, 1) ** 1.5
    a = (edge * (0.25 + 0.75 * facing) * alpha)[:, :, None]
    return img * (1 - a) + a


def aurora(fr):
    """The aurora, the name in white on a frosted card."""
    img = aurora_bg()
    card, dc = canvas_mask()
    dc.rounded_rectangle((70, 330, 410, 470), radius=34, fill=255)
    img = frost(img, card)
    edge, de = canvas_mask()
    de.rounded_rectangle((70, 330, 410, 470), radius=34, outline=255, width=1)
    img = over(img, edge, "#FFFFFF", 0.28)
    name = text_mask("koto", inter(600, 84, fr), W / 2, 400, tracking=-2)
    img = glow(img, name, "#FFFFFF", 12, 0.35)
    img = over(img, name, "#FFFFFF")
    return grain(img, 0.018)


def aurora_serif(fr, img=None):
    """The aurora, the name in white serif with a soft glow, nothing round it."""
    img = aurora_bg() if img is None else img
    name = text_mask("koto", serif(128, fr), W / 2, 400, tracking=-1)
    img = glow(img, name, "#FFFFFF", 14, 0.35)
    img = over(img, name, "#FFFFFF")
    return grain(img, 0.018)


def serif_black(fr):
    """The name in white serif with a soft glow, on black."""
    return aurora_serif(fr, np.zeros((H, W, 3), np.float32))


def aurora_glass(fr, name=None):
    """The name itself in frosted glass, big, its edges catching the light."""
    img = aurora_bg()
    name = name or text_mask("koto", inter(800, 150, fr), W / 2, 400, tracking=-5)
    shadow = name.filter(ImageFilter.GaussianBlur(14))
    img *= (1 - np.asarray(shadow, np.float32)[:, :, None] / 255 * 0.35)
    img = frost(img, name, radius=10, lift=0.30, keep=0.85)
    img = rim(img, name, width=2, alpha=0.85)
    img = glow(img, name, "#CFE3FF", 20, 0.18)
    return grain(img, 0.018)


def aurora_glass_serif(fr):
    """Glass, in the serif."""
    return aurora_glass(fr, text_mask("koto", serif(176, fr), W / 2, 400, tracking=-2))


def aurora_glass_italic(fr):
    """Glass, in the serif's italic."""
    return aurora_glass(fr, text_mask("koto", serif(176, fr, italic=True), W / 2, 400, tracking=-2))


def aurora_icon(fr):
    """A frosted app-icon tile with a serif k glowing in it and the name below."""
    img = aurora_bg()
    x0, y0, sz = W / 2 - 92, 250, 184
    tile, dt = canvas_mask()
    dt.rounded_rectangle((x0, y0, x0 + sz, y0 + sz), radius=48, fill=255)
    shadow = tile.filter(ImageFilter.GaussianBlur(20))
    img *= (1 - np.asarray(shadow, np.float32)[:, :, None] / 255 * 0.45)
    img = frost(img, tile, radius=22, lift=0.14, keep=0.7)
    # a soft sheen across the top of the glass
    sheen = np.clip(1 - (YY - y0) / (sz * 0.55), 0, 1) ** 2 * (np.asarray(tile, np.float32) / 255)
    img += sheen[:, :, None] * 0.10
    img = rim(img, tile, width=2, alpha=0.7)
    k = text_mask("k", serif(150, fr), W / 2 + 4, y0 + sz / 2 + 2)
    img = glow(img, k, "#8FB8FF", 18, 0.6)
    img = glow(img, k, "#FFFFFF", 5, 0.5)
    img = over(img, k, "#FFFFFF")
    name = text_mask("koto", inter(600, 58, fr), W / 2, 520, tracking=-1)
    img = glow(img, name, "#FFFFFF", 10, 0.3)
    img = over(img, name, "#FFFFFF")
    return grain(img, 0.018)


def aurora_strings(fr):
    """Thirteen strings of light running down through a frosted card; one sounds."""
    img = aurora_bg()
    n, plucked = 13, 7
    xs = [W / 2 + (i - (n - 1) / 2) * 24 for i in range(n)]
    lines, d = canvas_mask()
    pluck, dp = canvas_mask()
    for i, x in enumerate(xs):
        if i == plucked:
            for k in range(-5, 6):
                amp = 8 * k / 5
                pts = [(x + amp * math.sin(math.pi * t), -10 + (H + 20) * t) for t in np.linspace(0, 1, 160)]
                dp.line(pts, fill=70 if k else 255, width=1 if k else 2)
        else:
            d.line([(x, -10), (x, H + 10)], fill=255, width=1)
    fade = (0.25 + 0.75 * np.exp(-((YY - 400) / 300) ** 2))[:, :, None]
    la = np.asarray(lines, np.float32)[:, :, None] / 255 * fade * 0.45
    img = img * (1 - la) + la
    img = glow(img, pluck, "#9FD0FF", 14, 0.7)
    img = 1 - (1 - img) * (1 - np.asarray(pluck, np.float32)[:, :, None] / 255 * fade)
    card, dc = canvas_mask()
    dc.rounded_rectangle((60, 320, 420, 480), radius=36, fill=255)
    shadow = card.filter(ImageFilter.GaussianBlur(18))
    img *= (1 - np.asarray(shadow, np.float32)[:, :, None] / 255 * 0.35)
    img = frost(img, card, radius=12, lift=0.10, keep=0.78)
    img = rim(img, card, width=2, alpha=0.6)
    name = text_mask("koto", serif(110, fr), W / 2, 392)
    img = glow(img, name, "#FFFFFF", 12, 0.35)
    img = over(img, name, "#FFFFFF")
    return grain(img, 0.018)


def aurora_neon(fr):
    """The name drawn as a neon tube: a white-hot core, a blue-violet halo, a split of colour at the edges."""
    img = aurora_bg() * 0.8
    f = serif(150, fr, italic=True)
    name = text_mask("koto", f, W / 2, 400)
    outline = name.filter(ImageFilter.MaxFilter(5))
    tube = Image.fromarray(np.clip(np.asarray(outline, np.int16) - np.asarray(name.filter(ImageFilter.MinFilter(3)), np.int16), 0, 255).astype(np.uint8))
    shift = lambda m, dx: m.transform(m.size, Image.AFFINE, (1, 0, -dx, 0, 1, 0))
    img = glow(img, tube, "#7A4CFF", 30, 0.9)
    img = glow(img, tube, "#4FA8FF", 10, 0.9)
    img = 1 - (1 - img) * (1 - np.asarray(shift(tube, -2), np.float32)[:, :, None] / 255 * rgb("#FF3DA8") * 0.8)
    img = 1 - (1 - img) * (1 - np.asarray(shift(tube, 2), np.float32)[:, :, None] / 255 * rgb("#3DD8FF") * 0.8)
    img = 1 - (1 - img) * (1 - np.asarray(tube, np.float32)[:, :, None] / 255 * rgb("#FFFFFF"))
    return grain(img, 0.018)


def vinyl(fr):
    """A record under a spot light: fine grooves, a turning sheen, the name on a blue label."""
    img = vgrad([(0, "#15110F"), (1, "#050404")])
    img += blob(W * 0.5, H * 0.18, 260, 220, "#3A2F28", 0.6)
    cx, cy, R = W / 2, 370, 214
    dx, dy = XX - cx, YY - cy
    r = np.sqrt(dx ** 2 + dy ** 2)
    ang = np.arctan2(dy, dx)
    disc = np.clip(R - r + 0.5, 0, 1)
    grooves = 0.5 + 0.5 * np.sin(r * 1.9)  # fine rings
    sheen = (np.cos(2 * (ang + 0.7)) ** 2) ** 6  # two opposed highlights, like light on grooves
    base = 0.035 + 0.025 * grooves * (r > 92) * (r < R - 6)
    shine = sheen * (r > 92) * 0.28 * (0.75 + 0.25 * grooves)
    rec = (base + shine)[:, :, None] * rgb("#E9E4F2") + (sheen * (r > 92) * 0.06)[:, :, None] * rgb("#4C8DFF")
    # a soft shadow round the record
    img *= (1 - 0.6 * np.exp(-np.clip(r - R, 0, None) / 22) * (r > R))[:, :, None]
    img = img * (1 - disc[:, :, None]) + rec * disc[:, :, None]
    # the label
    lab = np.clip(88 - r + 0.5, 0, 1)[:, :, None]
    label = (rgb("#2F6BFF") * (1 - (YY - (cy - 88)) / 176)[:, :, None] + rgb("#7A3DF0") * ((YY - (cy - 88)) / 176)[:, :, None])
    label = label * (0.85 + 0.15 * np.cos(ang - 1.0))[:, :, None]
    img = img * (1 - lab) + label * lab
    hole = np.clip(6 - r + 0.5, 0, 1)[:, :, None]
    img = img * (1 - hole) + rgb("#0A0808") * hole
    on_label = text_mask("koto", serif(40, fr, italic=True), cx, cy - 30)
    img = over(img, on_label, "#FFFFFF", 0.95)
    rim, d = canvas_mask()
    d.ellipse((cx - R, cy - R, cx + R, cy + R), outline=255, width=1)
    img = over(img, rim, "#FFFFFF", 0.12)
    name = text_mask("koto", serif(84, fr), W / 2, 680)
    img = glow(img, name, "#C9B8FF", 16, 0.3)
    img = over(img, name, "#F3EEE8")
    return grain(vignette(img, 0.4), 0.012)


def dusk(fr):
    """A warm dusk: a striped sun sinking into still water, the name in cream above."""
    img = vgrad([(0, "#1A0B2E"), (0.32, "#5B1A4F"), (0.52, "#D9544A"), (0.60, "#F2A65A"), (0.6001, "#2A0F2E"),
                 (1, "#07040C")])
    horizon, cx, cy, R = 480, W / 2, 400, 128
    sun = np.zeros((H, W), np.float32)
    r = np.sqrt((XX - cx) ** 2 + (YY - cy) ** 2)
    inside = (r < R) & (YY < horizon)
    # gaps that widen toward the horizon
    k = np.clip((YY - (cy - 10)) / (horizon - cy + 10), 0, 1)
    period = 18
    gap = (np.mod(YY - cy, period) < (k * 9)) & (YY > cy - 10)
    sun[inside & ~gap] = 1
    sun_img = Image.fromarray((sun * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(0.6))
    s = np.asarray(sun_img, np.float32)[:, :, None] / 255
    t = np.clip((YY - (cy - R)) / (2 * R), 0, 1)[:, :, None]
    sun_col = rgb("#FFE9A8") * (1 - t) + rgb("#FF5E62") * t
    img += blob(cx, cy, 230, 200, "#FF7A59", 0.35) * (YY < horizon)[:, :, None]
    img = img * (1 - s) + sun_col * s
    # reflection: broken bars on the water
    refl, d = canvas_mask()
    for i, y in enumerate(range(horizon + 10, 760, 16)):
        half = (R * 0.95) * (1 - (y - horizon) / 330) * (0.75 + 0.25 * math.sin(i * 1.7))
        if half <= 4:
            continue
        w = max(2, 5 - i // 3)
        off = 9 * math.sin(i * 2.3)
        d.line([(cx - half + off, y), (cx + half + off, y)], fill=255, width=w)
    refl_a = np.asarray(refl.filter(ImageFilter.GaussianBlur(0.8)), np.float32)[:, :, None] / 255
    fade = np.clip(1 - (YY - horizon) / 300, 0, 1)[:, :, None]
    img = img + refl_a * fade * rgb("#FF8A5C") * 0.75
    hl, dh = canvas_mask()
    dh.line([(0, horizon), (W, horizon)], fill=255, width=1)
    img = over(img, hl, "#FFC48A", 0.5)
    name = text_mask("koto", serif(104, fr, italic=True), W / 2, 160)
    img = glow(img, name, "#FF9A7A", 20, 0.4)
    img = over(img, name, "#FFF1DE")
    return grain(img, 0.014)


def wave(fr):
    """Sound as light: woven sine waves in cyan, blue and magenta over black."""
    img = np.zeros((H, W, 3), np.float32) + rgb("#030308")
    img += blob(W / 2, 420, 300, 120, "#16205A", 0.6)
    cols = ["#00D4FF", "#3B6BFF", "#8A4DFF", "#FF3DA8", "#47F0C8"]
    for j, c in enumerate(cols):
        m, d = canvas_mask()
        pts = []
        for x in range(-10, W + 11, 2):
            env = math.sin(math.pi * (x + 10) / (W + 20)) ** 1.6
            y = 420 + env * (60 - j * 7) * math.sin(x / (34 + j * 6) + j * 1.3) * math.cos(x / 120 - j * 0.5)
            pts.append((x, y))
        d.line(pts, fill=255, width=2)
        img = glow(img, m, c, 16, 0.55)
        img = glow(img, m, c, 4, 0.7)
        img = 1 - (1 - img) * (1 - np.asarray(m, np.float32)[:, :, None] / 255 * (0.55 + 0.45 * rgb(c)))
    # a faint mirrored floor
    img += blob(W / 2, 560, 220, 30, "#3B6BFF", 0.12)
    name = text_mask("koto", inter(300, 74, fr), W / 2, 250, tracking=14)
    img = glow(img, name, "#7FB2FF", 14, 0.35)
    img = over(img, name, "#F2F6FF")
    return grain(vignette(img, 0.5), 0.012)


def enso(fr):
    """Washi paper, an ink circle left open, a red seal."""
    img = np.zeros((H, W, 3), np.float32) + rgb("#EFE6D6")
    fibres = RNG.normal(0, 1, (H // 2, W // 2)).astype(np.float32)
    fib = np.asarray(Image.fromarray(((fibres * 30) + 128).clip(0, 255).astype(np.uint8)).resize(
        (W, H), Image.BICUBIC).filter(ImageFilter.GaussianBlur(1.2)), np.float32) / 255 - 0.5
    img += fib[:, :, None] * 0.06
    img = vignette(img, 0.18, 2.5)
    # the brush stroke: many bristles around an open circle, thick to thin, dry at the end
    cx, cy, R = W / 2, 360, 150
    ink = np.zeros((H, W), np.float32)
    m = Image.new("L", (W, H), 0)
    d = ImageDraw.Draw(m)
    start, sweep = math.radians(-70), math.radians(318)
    for b in range(160):
        off = RNG.uniform(-1, 1)  # where across the brush this bristle sits
        dry = RNG.uniform(0.45, 1.0) if abs(off) > 0.5 else RNG.uniform(0.75, 1.05)
        wob = RNG.uniform(0, 6.28)
        shade = int(RNG.uniform(170, 255))
        pts = []
        for s_ in range(500):
            t = s_ / 500
            if t > dry and RNG.random() < (t - dry) * 9:  # dry brush breaks up toward the end
                if len(pts) > 1:
                    d.line(pts, fill=shade, width=2)
                pts = []
                continue
            # pressed hard at the start, lifting off at the end
            width = 26 * (0.35 + 0.65 * (1 - t) ** 0.8) * (1 + 0.25 * math.exp(-((t - 0.04) / 0.05) ** 2))
            a = start + sweep * t
            rr = R + off * width + 1.5 * math.sin(t * 9 + wob) + 6 * math.sin(t * 3.1)
            pts.append((cx + rr * math.cos(a), cy + rr * math.sin(a)))
        if len(pts) > 1:
            d.line(pts, fill=shade, width=2)
    ink = np.asarray(m.filter(ImageFilter.GaussianBlur(0.6)), np.float32)[:, :, None] / 255
    img = img * (1 - ink) + rgb("#0E0D0C") * ink
    bleed = np.asarray(m.filter(ImageFilter.GaussianBlur(6)), np.float32)[:, :, None] / 255
    img = img * (1 - bleed * 0.10)
    name = text_mask("koto", serif(80, fr), W / 2 - 22, 610)
    img = over(img, name, "#1A1714")
    # the seal: a red square, koto's k reversed out
    seal, ds = canvas_mask()
    sx, sy, sz = 332, 588, 36
    ds.rounded_rectangle((sx, sy, sx + sz, sy + sz), radius=5, fill=255)
    k = text_mask("k", serif(30, fr), sx + sz / 2, sy + sz / 2 + 1)
    s = np.asarray(seal, np.float32) / 255
    s = s * (1 - np.asarray(k, np.float32) / 255)
    s *= (RNG.random((H, W)) > 0.06)  # worn ink
    seal = Image.fromarray((s * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(0.5))
    img = over(img, seal, "#B8322A", 0.92)
    return grain(img, 0.01)


SCREENS = {"strings": strings, "aurora": aurora, "aurora_serif": aurora_serif, "serif_black": serif_black,
           "aurora_glass": aurora_glass, "aurora_glass_serif": aurora_glass_serif,
           "aurora_glass_italic": aurora_glass_italic, "aurora_icon": aurora_icon,
           "aurora_strings": aurora_strings, "aurora_neon": aurora_neon, "vinyl": vinyl, "dusk": dusk, "wave": wave, "enso": enso}


def save(img, path):
    # Baseline (the stock decoder's), 4:4:4 and high quality, so the dither survives.
    to565(img).save(path, "JPEG", quality=95, subsampling=0, progressive=False)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, default=ROOT / "build/bootscreen")
    ap.add_argument("--font-root", type=Path, default=FONT_ROOT)
    ap.add_argument("--preview", action="store_true", help="also write NAME.shown.png, as the R1 shows it")
    ap.add_argument("--install", metavar="NAME", help="write NAME as the overlay's three logos")
    ap.add_argument("names", nargs="*", metavar="NAME", help=", ".join(SCREENS) + " (default: all)")
    args = ap.parse_args()
    for name in args.names + ([args.install] if args.install else []):
        if name not in SCREENS:
            ap.error(f"no screen {name!r} (screens: {', '.join(SCREENS)})")
    if args.install:
        img = SCREENS[args.install](args.font_root)
        for logo in LOGOS:
            save(img, OVERLAY_ETC / logo)
            print(OVERLAY_ETC / logo)
        return
    args.out.mkdir(parents=True, exist_ok=True)
    for name in args.names or SCREENS:
        path = args.out / f"{name}.jpeg"
        save(SCREENS[name](args.font_root), path)
        if args.preview:
            as_shown(path).save(args.out / f"{name}.shown.png")
        print(path)


if __name__ == "__main__":
    main()
