#!/usr/bin/env python3
"""The CC0 beach scans in the procedural beach LUTs' formats, as .timg v1 (raw RGBA8):
beach_ripple.timg (aerial_beach_01's height as a 10 m tile: R height, GB slope snorm8, A raking
occlusion, as lt2_surface_bake_terrain.comp's pass 2), beach_grain_n.timg and beach_grain_o.timg
(sand_03 as a 2 m tile: pass 3's normal and ORM).
Usage: ground_bake.py <ground dir> <aerial disp png16> <out dir>"""
import struct
import sys

import numpy as np
from PIL import Image
from scipy import ndimage

ground, aerial_png, out = sys.argv[1:4]
N_RIP = 2048
N_GRAIN = 2048
RIP_TILE_M = 10.0
POM_DEPTH_BEACH_M = 0.040


def write_timg(path, rgba):
    h, w, _ = rgba.shape
    b = np.clip(np.rint(rgba * 255.0), 0, 255).astype(np.uint8)
    with open(path, "wb") as f:
        f.write(struct.pack("<4I", 0x54494D47, 1, w, h))
        f.write(b.tobytes())
    print(f"wrote {path} {w}x{h}")


def snorm8(v):
    return (np.clip(v, -1, 1) * 127.0 + 128.0) / 255.0


def load(path, n, mode):
    im = Image.open(path)
    if mode == "I16":
        a = np.asarray(im, dtype=np.float32)
        a = a / 65535.0 if a.max() > 255 else a / 255.0
        if a.ndim == 3:
            a = a[..., 0]
        im = Image.fromarray(a, mode="F")
        return np.asarray(im.resize((n, n), Image.BOX), dtype=np.float32)
    im = im.convert(mode).resize((n, n), Image.BOX)
    return np.asarray(im, dtype=np.float32) / 255.0


# --- ripples: the whole 30 m scan as a 10 m tile, its dunes high-passed away ---
h = load(aerial_png, N_RIP, "I16").astype(np.float64)
h = h - ndimage.gaussian_filter(h, sigma=N_RIP / 24.0, mode="wrap")
lo, hi = np.percentile(h, [0.5, 99.5])
h = np.clip((h - lo) / (hi - lo), 0.0, 1.0)
eps_m = RIP_TILE_M / N_RIP
# the procedural ripples' steepness (slope rms ~0.17): the scan's full range is ~1.75x steeper
g0 = np.hypot(np.roll(h, -1, 1) - np.roll(h, 1, 1), np.roll(h, -1, 0) - np.roll(h, 1, 0)) * (0.5 * POM_DEPTH_BEACH_M / eps_m)
k = min(1.0, 0.17 / float(np.sqrt((g0 ** 2).mean())))
h = np.clip(0.5 + (h - h.mean()) * k, 0.0, 1.0)
print("ripple contrast scale", k)
gx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * (0.5 * POM_DEPTH_BEACH_M / eps_m)
gy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) * (0.5 * POM_DEPTH_BEACH_M / eps_m)
print("ripple slope rms", float(np.sqrt((gx ** 2 + gy ** 2).mean())), "clipped", float((np.abs(gx) > 1).mean()))
L = np.array([0.72 * 0.82 - 0.69 * 0.572, 0.72 * 0.572 + 0.69 * 0.82])
DH_PER_M = 0.30 / POM_DEPTH_BEACH_M
yy, xx = np.mgrid[0:N_RIP, 0:N_RIP].astype(np.float64)
occ = np.zeros_like(h)
for d, k in ((0.024, 3.0), (0.056, 2.4), (0.098, 1.8), (0.148, 1.4)):
    o = ndimage.map_coordinates(h, [yy + L[1] * d / eps_m, xx + L[0] * d / eps_m], order=1, mode="grid-wrap")
    occ = np.maximum(occ, (o - (h + d * DH_PER_M)) * k)
occ = np.clip(occ, 0, 1)
write_timg(f"{out}/beach_ripple.timg", np.stack([h, snorm8(gx), snorm8(gy), occ], -1))

def grain(name, out_name, size, slope_rms_max, height):
    """One scan as the grain LUTs: <out_name>_n (RGB slope normal, A height 0..1) and
    <out_name>_o (R AO, G roughness, B glint, A luminance multiplier packed over 0.25..1.75)."""
    g = f"{ground}/{name}/{name}"
    n = load(f"{g}_nor_gl_4k.png", size, "RGB") * 2.0 - 1.0
    nz = np.maximum(n[..., 2], 0.2)
    slope = np.stack([-n[..., 0] / nz, n[..., 1] / nz], -1)
    rms = float(np.sqrt((slope ** 2).sum(-1).mean()))
    slope *= min(1.0, slope_rms_max / rms)
    nn = np.concatenate([slope, np.ones_like(slope[..., :1])], -1)
    nn /= np.linalg.norm(nn, axis=-1, keepdims=True)
    enc = np.clip((nn * 127.0 + 128.0) / 255.0, 0, 1)
    if height:
        d = load(f"{out}/{name}_disp16.png", size, "I16").astype(np.float64)
        lo, hi = np.percentile(d, [1, 99])
        hgt = np.clip((d - lo) / max(hi - lo, 1e-6), 0, 1)
    else:
        hgt = np.zeros(enc.shape[:2])
    write_timg(f"{out}/{out_name}_n.timg", np.concatenate([enc, hgt[..., None]], -1))

    diff = load(f"{g}_diff_4k.png", size, "RGB")
    lin = np.where(diff <= 0.04045, diff / 12.92, ((diff + 0.055) / 1.055) ** 2.4)
    lum = lin @ np.array([0.2126, 0.7152, 0.0722])
    mul = np.clip(lum / lum.mean(), 0.25, 1.75)
    # glints: grains much brighter than their surroundings (quartz, mica, shell)
    local = ndimage.gaussian_filter(lum, sigma=size / 256.0, mode="wrap")
    glint = np.clip((lum / np.maximum(local, 1e-4) - 1.25) / 0.45, 0, 1)
    ao = np.clip(load(f"{g}_ao_4k.png", size, "L"), 0.48, 1.0)
    rough = np.clip(load(f"{g}_rough_4k.png", size, "L"), 0.36, 0.94)
    print(f"{out_name}: slope rms {rms:.3f} mul sd {float(mul.std()):.3f} glint>0.5 {float((glint > 0.5).mean()):.4f} "
          f"ao {float(ao.mean()):.2f} rough {float(rough.mean()):.2f}")
    write_timg(f"{out}/{out_name}_o.timg",
               np.stack([ao, rough, glint, np.clip((mul - 0.25) / 1.5, 0, 1)], -1))


grain("sand_03", "beach_grain", N_GRAIN, 0.14, False)
grain("damp_beach_sand_02", "beach_damp", 2048, 0.16, True)
grain("coast_sand_04", "beach_drift", 2048, 0.30, True)
grain("shell_floor_01", "beach_shell", 2048, 0.34, True)
grain("low_tide_rocks", "beach_pebble", 2048, 0.40, True)
