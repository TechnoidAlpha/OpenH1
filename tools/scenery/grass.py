"""Deterministic dry grass coloring for the Blood Gulch material study."""

import numpy as np

from .canyon import _sample


def smooth(t):
    t = np.clip(t, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def straw_colors(roots, height, rgb, profile):
    """Tint short blades using stable XY roots and height in local map units.

    Input rgb contains display space colors in [0, 1], ordered root to tip
    per blade. Profile is the relative brightness at each vertex. Return byte
    RGB and one dry weight per blade, independent of the draw or batch order.
    """
    roots = np.asarray(roots)
    h = np.asarray(height)
    rgb = np.asarray(rgb, dtype=float)
    stride = len(profile)
    if (
        roots.shape != (len(h), 2)
        or h.ndim != 1
        or rgb.shape != (len(h), stride, 3)
        or stride < 2
    ):
        raise ValueError("Expected one XY root, height and RGB profile per blade")
    x, y = roots.T
    end = rgb[:, -1]
    arid = smooth((end[:, 0] / np.maximum(0.05, end[:, 1]) - 0.78) / 0.45)
    # Modulate the dead tips in irregular groups with smaller outliers.
    grid = np.random.default_rng(931).random((512, 512))

    def field(k):
        return _sample(grid, (x * 0.8 + y * 0.6) * k, (y * 0.8 - x * 0.6) * k)

    patch = 0.62 * field(2.94) + 0.38 * field(11.9)
    rooted = field(831.55)
    short = 1.0 - smooth((h - 0.011) / 0.019)
    chance = short * (0.368 + 0.339 * arid + 1.83 * (patch - 0.5))
    amount = 0.93 * smooth(short * 3.0) * smooth((chance - rooted + 0.055) * 6.6)
    value = 0.84 + 0.29 * field(177)
    straw = np.array([0.885, 0.717, 0.366]) + (
        (field(81.7) - 0.5)[:, None] * [0.062, 0.094, 0.163]
    )
    target = straw[:, None, :] * value[:, None, None] * np.array(profile)[None, :, None]
    weight = amount[:, None, None] * np.linspace(0.54, 1.0, stride)[None, :, None]
    color = np.clip(np.rint((rgb * (1.0 - weight) + target * weight) * 255), 0, 255)
    return color.astype("u1"), amount
