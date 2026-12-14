#!/usr/bin/env python3
"""Starfield: a procedural animated sidebar picture for Leyline's Night Sky theme.

Writes, for one variant, a still PNG and the per-frame patches + manifest that
`leyline-apngtool join` turns into a perfectly-looping animated PNG. Why drawn and
not painted by an image model: a seamless loop needs every twinkling star's exact
position so its brightness can be driven by hand, and an AI render gives a flat
picture with the positions lost.

The format's cheap shape (docs/themes.md "A picture that moves"): every patch frame
is laid over the still and taken away again (blend over, dispose previous), so the
still is the rest state and a play closes on it. Two moving things live in it:

  - a twinkle cluster, one compact rect in the top-right redrawn every frame, its
    stars breathing on whole-cycle sines so the last frame meets the first;
  - a shooting star, a small rect that moves across the upper sky once a loop.

The still bakes each cluster star's frame-0 brightness, so the loop closes whatever
the phases: the file always reverts to the still between frames. An amplitude
envelope eases the twinkle to its still state around the shooting-star window, so the
cluster does not strobe while the streak owns the screen.

Usage: starfield.py VARIANT OUTDIR   (VARIANT in calm|deep|lush)
"""
import math
import os
import sys
from dataclasses import dataclass, field

import numpy as np
from PIL import Image, ImageFilter

W, H = 500, 1500            # 2x the sidebar's 250 units; 1500 -> 750 units tall
FADE = 300                  # the bottom rows fade to transparent, as the cut recipe does
N = 160                     # states in a loop, the still counted as state 0
MS = 70                     # per-frame time; 160 * 70 ms = 11.2 s a loop

# Night Sky's palette (qt/themes/night-sky/theme.ini), as the stars' inks.
WINDOW = (0x11, 0x14, 0x2b)     # the theme's sidebar ground; the sky meets it at the fade
GOLD = (0xf2, 0xc1, 0x4e)       # lit: the warm bright stars
WARM = (0xe8, 0xc5, 0x6b)       # second/tag: softer gold
BLUE = (0x86, 0xb6, 0xff)       # link: the cool stars
WHITE = (0xf4, 0xf6, 0xff)      # heading: the plainest stars


@dataclass
class Variant:
    seed: int
    n_stars: int
    milky: float                # how bright the Milky Way band is
    gold_share: float           # fraction of stars that are warm/gold
    shoot_from: tuple           # shooting star entry point (x, y), top of the sky
    shoot_to: tuple             # exit point


VARIANTS = {
    # Calm: fewer stars, a faint band. The safe end.
    "calm": Variant(seed=204, n_stars=190, milky=0.10, gold_share=0.14,
                    shoot_from=(470, 150), shoot_to=(250, 470)),
    # Deep: a balanced sky with a clear Milky Way through the upper right.
    "deep": Variant(seed=1142, n_stars=300, milky=0.17, gold_share=0.18,
                    shoot_from=(485, 120), shoot_to=(200, 520)),
    # Lush: dense and generous, the band rich, more warm stars. The fuller end.
    "lush": Variant(seed=2047, n_stars=460, milky=0.26, gold_share=0.22,
                    shoot_from=(60, 140), shoot_to=(360, 500)),
}


def srgb_to_u8(canvas):
    return np.clip(canvas, 0.0, 1.0)


def stamp(canvas, cx, cy, sigma, amp, colour, spike=0.0):
    """Add one soft star (a Gaussian core, optional diffraction spikes) to canvas,
    additively, within a bounding box so a dense field stays fast."""
    h, w = canvas.shape[0], canvas.shape[1]
    r = max(2, int(math.ceil(sigma * 3.5)) + int(spike * 1.2))
    x0, x1 = max(0, int(cx) - r), min(w, int(cx) + r + 1)
    y0, y1 = max(0, int(cy) - r), min(h, int(cy) + r + 1)
    if x0 >= x1 or y0 >= y1:
        return
    xs = np.arange(x0, x1) - cx
    ys = np.arange(y0, y1) - cy
    gx = np.exp(-(xs ** 2) / (2 * sigma ** 2))
    gy = np.exp(-(ys ** 2) / (2 * sigma ** 2))
    glow = np.outer(gy, gx)
    if spike > 0:
        # thin bright cross, longer than it is wide, for the few brightest stars
        sx = np.exp(-(xs ** 2) / (2 * (sigma * 0.35) ** 2))
        sy = np.exp(-(ys ** 2) / (2 * (sigma * 0.35) ** 2))
        lx = np.exp(-(xs ** 2) / (2 * (sigma * spike) ** 2))
        ly = np.exp(-(ys ** 2) / (2 * (sigma * spike) ** 2))
        glow = glow + 0.5 * (np.outer(sy, lx) + np.outer(ly, sx))
    contrib = amp * glow
    col = np.array(colour, dtype=np.float32) / 255.0
    canvas[y0:y1, x0:x1, :] += contrib[:, :, None] * col[None, None, :]


@dataclass
class Star:
    x: float
    y: float
    sigma: float
    amp: float
    colour: tuple
    spike: float = 0.0
    live: bool = False
    cycles: int = 0             # whole sine cycles over the loop (perfect loop)
    phase: float = 0.0
    swing: float = 0.0          # twinkle amplitude, fraction of amp

    def factor(self, f, env=1.0):
        if not self.live:
            return 1.0
        dev = self.swing * math.sin(2 * math.pi * self.cycles * f / N + self.phase)
        return 1.0 + env * dev


def build_sky():
    """Deep indigo, a touch deeper toward the top (the zenith), meeting the theme's
    window colour low down where the picture fades out so the seam is invisible."""
    sky = np.zeros((H, W, 3), dtype=np.float32)
    top = np.array((0x0b, 0x0e, 0x22), np.float32) / 255.0      # a hair deeper than base
    bot = np.array(WINDOW, np.float32) / 255.0                  # the theme's own ground
    t = np.linspace(0.0, 1.0, H)[:, None]
    grad = top[None, :] * (1 - t) + bot[None, :] * t
    sky += grad[:, None, :]
    return sky


# The Milky Way band's geometry, shared by its glow and the faint stars seeded along
# it: a line through the upper right, with the perpendicular distance to it.
BAND_NX, BAND_NY = 0.86, 0.52         # the band's normal (sin/cos of its tilt)
BAND_CX, BAND_CY = 380, 215           # a point it passes through
BAND_SIGMA = 135.0                    # its half-width


def band_distance(xx, yy):
    return (xx - BAND_CX) * BAND_NX + (yy - BAND_CY) * BAND_NY


def build_milky(rng, strength):
    """A soft, dim band of galactic light: a Gaussian band times a heavily smoothed
    low-contrast cloud, cool with a faint warm heart, faded out before the bottom. It
    is the floor the faint band-stars sit on, not the feature itself."""
    if strength <= 0:
        return np.zeros((H, W, 3), np.float32)
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    band = np.exp(-(band_distance(xx, yy) ** 2) / (2 * BAND_SIGMA ** 2))
    # cloud: coarse noise, blurred hard, pulled to a narrow low-contrast range so it
    # is a gentle unevenness, not mottle
    small = rng.random((H // 12, W // 12)).astype(np.float32)
    cloud = Image.fromarray((small * 255).astype(np.uint8)).resize((W, H), Image.BILINEAR)
    cloud = np.array(cloud.filter(ImageFilter.GaussianBlur(26)), np.float32) / 255.0
    cloud = 0.80 + 0.40 * (cloud - cloud.mean())
    field = band * cloud
    field *= np.clip((H - 360 - yy) / (H - 360), 0, 1)
    cool = np.array((0.52, 0.62, 0.92), np.float32)
    warm = np.array((0.90, 0.80, 0.66), np.float32)
    core = np.clip(band - 0.55, 0, 1) * 0.6
    out = field[:, :, None] * (cool[None, None, :] * (1 - core[:, :, None]) + warm[None, None, :] * core[:, :, None])
    return out * strength


def place_stars(v, rng):
    stars = []
    for _ in range(v.n_stars):
        # right/upper bias for the subject; the left 45% kept calm and sparse
        if rng.random() < 0.70:
            x = rng.uniform(0.40, 1.0) * W
        else:
            x = rng.uniform(0.0, 0.45) * W
        y = rng.uniform(0, H - FADE // 2)
        calm = x < 0.45 * W
        # most stars faint; a few bright. Fainter and smaller on the calm left.
        q = rng.random()
        if q > 0.97:
            sigma, amp = rng.uniform(1.4, 2.0), rng.uniform(0.85, 1.1)
        elif q > 0.85:
            sigma, amp = rng.uniform(0.9, 1.3), rng.uniform(0.5, 0.8)
        else:
            sigma, amp = rng.uniform(0.55, 0.85), rng.uniform(0.18, 0.45)
        if calm:
            amp *= 0.6
        # colour: mostly white/blue, a measured sprinkle of gold
        r = rng.random()
        if r < v.gold_share * 0.6:
            colour = GOLD
        elif r < v.gold_share:
            colour = WARM
        elif r < v.gold_share + 0.34:
            colour = BLUE
        else:
            colour = WHITE
        spike = 0.0
        if amp > 0.8 and sigma > 1.3 and rng.random() < 0.6:
            spike = rng.uniform(3.0, 5.0)     # diffraction cross on the brightest
        stars.append(Star(x, y, sigma, amp, colour, spike))

    # The Milky Way is countless faint stars, not a smear: seed a dense dusting of
    # very small dim ones hugging the band, so it reads as a galaxy, not a cloud.
    n_band = int(v.n_stars * 1.3 * v.milky / 0.17)
    placed = 0
    attempts = 0
    while placed < n_band and attempts < n_band * 6:
        attempts += 1
        x = rng.uniform(0, W)
        y = rng.uniform(0, H - FADE)
        d = abs((x - BAND_CX) * BAND_NX + (y - BAND_CY) * BAND_NY)
        if rng.random() > math.exp(-(d ** 2) / (2 * (BAND_SIGMA * 0.9) ** 2)):
            continue
        if y > H - 360 and rng.random() > (H - y) / 360:
            continue
        colour = WARM if rng.random() < 0.10 else (BLUE if rng.random() < 0.3 else WHITE)
        stars.append(Star(x, y, rng.uniform(0.45, 0.72), rng.uniform(0.10, 0.30), colour))
        placed += 1
    return stars


def make_live_cluster(stars, rng):
    """Pick the twinkle cluster: the brighter stars inside a compact top-right box,
    to the right of the nav labels and above the page list. Give each a whole-cycle
    sine so the loop closes; mix slow shimmer and faster scintillation."""
    bx0, bx1, by0, by1 = 300, 492, 150, 358
    cand = [s for s in stars if bx0 <= s.x <= bx1 and by0 <= s.y <= by1 and s.amp > 0.22]
    cand.sort(key=lambda s: -s.amp)
    live = cand[:11]
    for s in live:
        s.live = True
        if rng.random() < 0.5:
            s.cycles = rng.choice([3, 4, 5])          # slow breath
            s.swing = rng.uniform(0.22, 0.38)
        else:
            s.cycles = rng.choice([14, 17, 21, 24])   # quicker scintillation
            s.swing = rng.uniform(0.10, 0.20)
        s.phase = rng.uniform(0, 2 * math.pi)
    if live:
        rx0 = max(0, int(min(s.x - s.sigma * 4 for s in live)) - 4)
        rx1 = min(W, int(max(s.x + s.sigma * 4 for s in live)) + 4)
        ry0 = max(0, int(min(s.y - s.sigma * 4 for s in live)) - 4)
        ry1 = min(H, int(max(s.y + s.sigma * 4 for s in live)) + 4)
    else:
        rx0, ry0, rx1, ry1 = bx0, by0, bx1, by1
    return live, (rx0, ry0, rx1 - rx0, ry1 - ry0)


def alpha_channel():
    a = np.ones((H, W), np.float32)
    ramp = np.linspace(1.0, 0.0, FADE) ** 1.3
    a[H - FADE:, :] = ramp[:, None]
    return a


def render_base(sky, milky, stars, f=0, env=1.0, exclude_live=False):
    """The whole sky at state f. exclude_live leaves the cluster out, to add it back
    per frame."""
    canvas = sky + milky
    for s in stars:
        if exclude_live and s.live:
            continue
        stamp(canvas, s.x, s.y, s.sigma, s.amp * s.factor(f, env), s.colour, s.spike)
    return canvas


def to_rgba(rgb, alpha):
    arr = np.empty((rgb.shape[0], rgb.shape[1], 4), np.uint8)
    arr[:, :, :3] = (srgb_to_u8(rgb) * 255 + 0.5).astype(np.uint8)
    arr[:, :, 3] = (np.clip(alpha, 0, 1) * 255 + 0.5).astype(np.uint8)
    return arr


def envelope(f, win_lo, win_hi, ease=7):
    """1 over the loop, eased to 0 across the shooting-star window so the twinkle sits
    at its still state there. Periodic by construction."""
    lo, hi = win_lo - ease, win_hi + ease
    if win_lo <= f <= win_hi:
        return 0.0
    if lo < f < win_lo:
        return 0.5 - 0.5 * math.cos(math.pi * (win_lo - f) / ease)
    if win_hi < f < hi:
        return 0.5 - 0.5 * math.cos(math.pi * (f - win_hi) / ease)
    return 1.0


def shooting_positions(v, win_lo, win_hi):
    fx, fy = v.shoot_from
    tx, ty = v.shoot_to
    steps = win_hi - win_lo + 1
    out = []
    for i in range(steps):
        u = i / (steps - 1)
        ease = u * u * (3 - 2 * u)            # smoothstep: slow in, slow out
        out.append((fx + (tx - fx) * ease, fy + (ty - fy) * ease, u))
    return out


def draw_streak(canvas, x, y, dirx, diry, length, head, colour=(1.0, 0.96, 0.85)):
    """A bright head with a tail fading back along the travel direction."""
    col = np.array(colour, np.float32)
    n = int(length)
    for k in range(n):
        t = k / max(1, n - 1)
        px = x - dirx * length * t
        py = y - diry * length * t
        amp = head * (1 - t) ** 1.8
        sig = 1.6 * (1 - 0.5 * t)
        stamp(canvas, px, py, sig, amp, tuple(int(c * 255) for c in col))


def main():
    variant = sys.argv[1] if len(sys.argv) > 1 else "deep"
    outdir = sys.argv[2] if len(sys.argv) > 2 else f"/tmp/starfield-{variant}"
    v = VARIANTS[variant]
    os.makedirs(outdir, exist_ok=True)
    rng = np.random.default_rng(v.seed)

    sky = build_sky()
    milky = build_milky(rng, v.milky)
    stars = place_stars(v, rng)
    live, region = make_live_cluster(stars, rng)
    rx, ry, rw, rh = region
    alpha = alpha_channel()

    # The shooting star was dropped (asked 2026-12-13: "a little too distracting"); the
    # subtheme is pure twinkle now. SHOOT=1 keeps the streak for the record.
    shoot_on = os.environ.get("SHOOT") == "1"
    win_lo, win_hi = (74, 90) if shoot_on else (-100, -100)
    shoot = shooting_positions(v, win_lo, win_hi) if shoot_on else []
    dirx = v.shoot_to[0] - v.shoot_from[0]
    diry = v.shoot_to[1] - v.shoot_from[1]
    dlen = math.hypot(dirx, diry) or 1.0
    dirx, diry = dirx / dlen, diry / dlen

    # STILL = state 0 (cluster at its frame-0 brightness). Also precompute the sky with
    # the cluster removed, cropped to the region, to add the cluster back per frame fast.
    still_rgb = render_base(sky, milky, stars, f=0, env=envelope(0, win_lo, win_hi))
    still = to_rgba(still_rgb, alpha)
    Image.fromarray(still).save(os.path.join(outdir, "still.png"))

    static_full = render_base(sky, milky, stars, f=0, exclude_live=True)  # no live stars
    static_region = static_full[ry:ry + rh, rx:rx + rw, :].copy()

    manifest = [str(MS)]
    frame_idx = 0

    def twinkle_patch(f):
        nonlocal frame_idx
        env = envelope(f, win_lo, win_hi)
        canvas = static_region.copy()
        for s in live:
            stamp(canvas, s.x - rx, s.y - ry, s.sigma, s.amp * s.factor(f, env), s.colour, s.spike)
        # local stamp() clips to W,H of the region-sized canvas via its own bounds:
        patch = to_rgba(canvas, np.ones((rh, rw), np.float32))
        name = f"p-{frame_idx:03d}.png"
        Image.fromarray(patch).save(os.path.join(outdir, name))
        manifest.append(f"{name} {rx} {ry} {MS}")
        frame_idx += 1

    def streak_patch(x, y, head):
        nonlocal frame_idx
        pad = 34
        sx0 = max(0, int(x - pad)); sx1 = min(W, int(x + pad))
        sy0 = max(0, int(y - pad)); sy1 = min(H, int(y + pad))
        # start from the still's own pixels in this box, add the streak over them
        sub = still_rgb[sy0:sy1, sx0:sx1, :].copy()
        # draw into a W,H-sized scratch then crop is simplest with the global stamp();
        scratch = np.zeros((H, W, 3), np.float32)
        scratch[sy0:sy1, sx0:sx1, :] = sub
        draw_streak(scratch, x, y, dirx, diry, length=22, head=head)
        patch = to_rgba(scratch[sy0:sy1, sx0:sx1, :], np.ones((sy1 - sy0, sx1 - sx0), np.float32))
        name = f"p-{frame_idx:03d}.png"
        Image.fromarray(patch).save(os.path.join(outdir, name))
        manifest.append(f"{name} {sx0} {sy0} {MS}")
        frame_idx += 1

    si = 0
    for f in range(1, N):                       # states 1..N-1 are the patches
        if win_lo <= f <= win_hi:
            x, y, u = shoot[si]; si += 1
            head = math.sin(math.pi * u) * 1.5 + 0.2   # brightens then fades
            streak_patch(x, y, head)
        else:
            twinkle_patch(f)

    with open(os.path.join(outdir, "manifest"), "w") as m:
        m.write("\n".join(manifest) + "\n")
    print(f"{variant}: still + {frame_idx} patches, region {rw}x{rh}+{rx}+{ry}, "
          f"{len(live)} live stars, loop {N*MS/1000:.1f}s")


if __name__ == "__main__":
    main()
