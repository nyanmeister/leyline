#!/usr/bin/env python3
"""Sunset: a procedural animated sidebar picture for Leyline's Dusk theme (asked
2026-12-13: a setting sun reflected in a lake). A plum-to-peach evening sky, a low sun
on the horizon, and a lake that mirrors it in a rippling column of light.

Drawn, not painted, for the same reason as Starfield: a seamless loop needs the water's
reflection placed exactly so the ripple can be driven by hand. The only motion is the
water: one compact vertical region below the horizon, redrawn each frame with its glints
drifting down, so the cheap shape holds (blend over, dispose previous; the still is the
rest state). The sky and sun are still. Whole-cycle sines close the loop; the still bakes
the frame-0 water, and the ripple's shimmer fades out with depth so the animated column
meets the static reflection below it without a seam.

Usage: sunset.py VARIANT OUTDIR   (VARIANT in rose|ember|afterglow)
"""
import math
import os
import sys
from dataclasses import dataclass

import numpy as np
from PIL import Image, ImageFilter

W, H = 500, 1500
FADE = 300
N = 160
MS = 70

WINDOW = (0x24, 0x1f, 0x2e)     # Dusk's sidebar ground; the lake fades into it


@dataclass
class Variant:
    sky_top: tuple          # the high plum
    sky_mid: tuple          # the rose/mauve middle
    glow: tuple             # the peach/orange band at the horizon
    sun: tuple              # the sun's warm light
    sun_x: int
    horizon_y: int
    sun_y: int              # the disc's centre, near the horizon
    sun_r: float
    ripple: float           # how strong the water's shimmer is


VARIANTS = {
    # Rose: the Dusk palette forward — plum sky, rose middle, a golden-peach sun.
    "rose": Variant(sky_top=(40, 28, 56), sky_mid=(126, 66, 104), glow=(243, 150, 112),
                    sun=(255, 214, 150), sun_x=348, horizon_y=472, sun_y=452, sun_r=30, ripple=1.0),
    # Ember: lower, hotter, more dramatic — a deep orange sun, darker plum.
    "ember": Variant(sky_top=(30, 19, 42), sky_mid=(116, 48, 74), glow=(236, 112, 70),
                     sun=(255, 176, 100), sun_x=360, horizon_y=502, sun_y=492, sun_r=34, ripple=1.15),
    # Afterglow: softer and higher, more lavender in the sky, a pale peach sun. The calm end.
    "afterglow": Variant(sky_top=(48, 38, 70), sky_mid=(154, 112, 152), glow=(246, 184, 150),
                         sun=(255, 228, 188), sun_x=338, horizon_y=444, sun_y=424, sun_r=27, ripple=0.82),
}


def lerp(a, b, t):
    a = np.array(a, np.float32); b = np.array(b, np.float32)
    return a + (b - a) * t


def build_sky(v):
    """A three-stop vertical gradient down to the horizon: plum, rose, the peach glow
    gathering at the waterline."""
    sky = np.zeros((H, W, 3), np.float32)
    hy = v.horizon_y
    top = np.array(v.sky_top, np.float32) / 255.0
    mid = np.array(v.sky_mid, np.float32) / 255.0
    glow = np.array(v.glow, np.float32) / 255.0
    for y in range(0, hy):
        t = y / max(1, hy - 1)
        if t < 0.62:
            c = lerp(top, mid, (t / 0.62) ** 1.1)
        else:
            c = lerp(mid, glow, ((t - 0.62) / 0.38) ** 1.6)
        sky[y, :, :] = c
    return sky


def add_glow(canvas, cx, cy, radius, amp, colour, power=1.8):
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    d = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2) / radius
    g = np.clip(1 - d, 0, 1) ** power
    canvas += (g * amp)[:, :, None] * (np.array(colour, np.float32) / 255.0)[None, None, :]


def add_clouds(canvas, v, rng):
    """A few soft horizontal wisps near the horizon, lit warm on the underside."""
    glow = np.array(v.glow, np.float32) / 255.0
    for _ in range(rng.integers(3, 6)):
        cy = rng.integers(v.horizon_y - 230, v.horizon_y - 30)
        cx = rng.integers(120, 480)
        cw = rng.integers(120, 300)
        ch = rng.integers(8, 20)
        yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
        band = np.exp(-((xx - cx) ** 2) / (2 * cw ** 2)) * np.exp(-((yy - cy) ** 2) / (2 * ch ** 2))
        warm = 0.9 - np.clip((cy - (v.horizon_y - 230)) / 200, 0, 1) * 0.5
        canvas += (band * 0.22)[:, :, None] * glow[None, None, :] * warm


def build_sun(canvas, v):
    """A bright disc sitting on the horizon, hot in the centre, with a bloom. The part
    below the horizon line is left to the water."""
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    d = np.sqrt((xx - v.sun_x) ** 2 + (yy - v.sun_y) ** 2)
    sun = np.array(v.sun, np.float32) / 255.0
    core = np.clip(1 - d / v.sun_r, 0, 1) ** 0.6
    core = core + np.clip(1 - d / (v.sun_r * 0.5), 0, 1) * 0.8      # hotter middle
    disc = np.minimum(core, 1.3)
    mask = yy < v.horizon_y + 2
    white = lerp(sun, (1.0, 1.0, 0.96), 0.5)
    canvas += (disc * mask)[:, :, None] * white[None, None, :]
    add_glow(canvas, v.sun_x, v.sun_y, v.sun_r * 6.5, 0.5, v.sun, power=2.2)


def build_water_base(v):
    """The lake without its reflection: a dim mirror of the sky, darker and plum, going
    to the theme's window colour where the picture fades out."""
    water = np.zeros((H, W, 3), np.float32)
    hy = v.horizon_y
    waterline = lerp(np.array(v.glow, np.float32) / 255.0, np.array(v.sky_top, np.float32) / 255.0, 0.45) * 0.7
    deep = np.array(v.sky_top, np.float32) / 255.0 * 0.5
    win = np.array(WINDOW, np.float32) / 255.0
    for y in range(hy, H):
        d = y - hy
        t = min(1.0, d / (H - hy - FADE))
        if t < 0.55:
            c = lerp(waterline, deep, (t / 0.55) ** 0.9)
        else:
            c = lerp(deep, win, (t - 0.55) / 0.45)
        water[y, :, :] = c
    return water


def reflection(v, ry0, ry1, rx0, rx1, f, refl_h):
    """Additive warm light of the sun's reflection over the water region [ry0:ry1,
    rx0:rx1] at state f. A horizontal Gaussian at the sun's column, widening and dimming
    with depth, broken into drifting horizontal glints; the shimmer fades out with depth
    (over refl_h, the animated height, shared by the still so the two agree at f=0) so the
    animated region meets the static reflection below it."""
    hy = v.horizon_y
    ys = np.arange(ry0, ry1)[:, None].astype(np.float32)
    xs = np.arange(rx0, rx1)[None, :].astype(np.float32)
    d = np.clip(ys - hy, 0.0, None)                       # depth below the horizon
    # the column widens and the sun's image sways a little with depth and time
    w = 7.0 + 0.11 * d
    sway = (2.4 * np.sin(2 * math.pi * (3 * d / refl_h) - 2 * math.pi * 2 * f / N)
            + 1.3 * np.sin(2 * math.pi * (6 * d / refl_h) - 2 * math.pi * 3 * f / N))
    prof = np.exp(-((xs - v.sun_x - sway) ** 2) / (2 * w ** 2))
    # overall brightness: bright at the waterline, decaying with depth
    bright = 1.05 * np.exp(-d / 230.0) + 0.9 * np.exp(-d / 46.0)
    # drifting glints (bands in depth that move down over the loop) + a steady floor
    ac = (0.42 * np.sin(2 * math.pi * (9 * d / refl_h) - 2 * math.pi * 3 * f / N)
          + 0.26 * np.sin(2 * math.pi * (17 * d / refl_h) - 2 * math.pi * 5 * f / N)
          + 0.16 * np.sin(2 * math.pi * (26 * d / refl_h) - 2 * math.pi * 8 * f / N))
    fade = np.clip((refl_h - d) / (refl_h * 0.5), 0.0, 1.0)     # shimmer gone by the bottom
    glint = np.clip(0.72 + v.ripple * fade * ac, 0.0, 1.6)
    amp = (prof * bright * glint)[:, :, None]
    # colour: the sun near the top, warming toward the glow deeper down
    col = lerp(np.array(v.sun, np.float32) / 255.0, np.array(v.glow, np.float32) / 255.0,
               np.clip(d / 320.0, 0, 1))
    if col.ndim == 2:
        col = col[:, None, :]
    return amp * col


def alpha_channel():
    a = np.ones((H, W), np.float32)
    a[H - FADE:, :] = (np.linspace(1.0, 0.0, FADE) ** 1.3)[:, None]
    return a


def to_rgba(rgb, alpha):
    arr = np.empty((rgb.shape[0], rgb.shape[1], 4), np.uint8)
    arr[:, :, :3] = (np.clip(rgb, 0, 1) * 255 + 0.5).astype(np.uint8)
    arr[:, :, 3] = (np.clip(alpha, 0, 1) * 255 + 0.5).astype(np.uint8)
    return arr


def main():
    variant = sys.argv[1] if len(sys.argv) > 1 else "rose"
    outdir = sys.argv[2] if len(sys.argv) > 2 else f"/tmp/sunset-{variant}"
    v = VARIANTS[variant]
    os.makedirs(outdir, exist_ok=True)
    rng = np.random.default_rng(hash(variant) & 0xffff)

    sky = build_sky(v)
    add_clouds(sky, v, rng)
    build_sun(sky, v)
    water_base = build_water_base(v)

    # the animated reflection region: the sun's column and the bright upper lake, kept
    # compact (the deeper reflection shimmers little and is drawn static in the still)
    rx0 = max(0, v.sun_x - 66); rx1 = min(W, v.sun_x + 66)
    ry0 = v.horizon_y; ry1 = min(H - FADE, v.horizon_y + 382)
    REFL_H = ry1 - v.horizon_y                 # the shimmer's depth scale, shared below

    # the full still reflection runs deeper than the animated region (static, dim) so the
    # column does not stop dead; it is drawn with the f=0 shimmer, faded out with depth. It
    # starts exactly at the horizon, as the patches do, so the still equals state 0 in the
    # animated region and the loop rests on it without a pop.
    full_r0, full_r1 = v.horizon_y, min(H - FADE + 120, v.horizon_y + 760)
    still = sky.copy()
    still[v.horizon_y:, :, :] = water_base[v.horizon_y:, :, :]
    fx0, fx1 = max(0, v.sun_x - 120), min(W, v.sun_x + 120)
    still[full_r0:full_r1, fx0:fx1, :] += reflection(v, full_r0, full_r1, fx0, fx1, 0, REFL_H)
    alpha = alpha_channel()
    Image.fromarray(to_rgba(still, alpha)).save(os.path.join(outdir, "still.png"))

    # static water under the animated region (no reflection), to add reflection(f) back
    static_region = water_base[ry0:ry1, rx0:rx1, :].copy()

    manifest = [str(MS)]
    for f in range(1, N):
        patch = static_region + reflection(v, ry0, ry1, rx0, rx1, f, REFL_H)
        name = f"p-{f:03d}.png"
        Image.fromarray(to_rgba(patch, np.ones((ry1 - ry0, rx1 - rx0), np.float32))).save(os.path.join(outdir, name))
        manifest.append(f"{name} {rx0} {ry0} {MS}")
    with open(os.path.join(outdir, "manifest"), "w") as m:
        m.write("\n".join(manifest) + "\n")
    print(f"{variant}: still + {N-1} patches, region {rx1-rx0}x{ry1-ry0}+{rx0}+{ry0}, loop {N*MS/1000:.1f}s")


if __name__ == "__main__":
    main()
