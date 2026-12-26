#!/usr/bin/env python3
"""Measure bright outliers in warmed-up replay PNGs.

Compare identical 'hold' shots with --crop X0 Y0 X1 Y1 before after. Use
--lag N on consecutive shots to find positive excursions above
both neighbors N frames away. Use a stationary surface for that comparison,
since moving edges and real lighting changes can also produce excursions.
"""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


def stability(frames, lag=0, *, locate=False):
    """Luma excursions from the temporal median or both neighbors, in 8-bit codes."""
    if lag < 0 or len(frames) < max(3, 2 * lag + 1):
        raise ValueError("need a nonnegative lag and enough shots for two neighbors")
    # Process strips to bound the working memory for full 4K images.
    hist = np.zeros(1021, dtype=np.int64)
    total = 0
    peak = -np.inf
    for y in range(0, frames[0].shape[0], 128):
        values = np.stack([frame[y:y + 128] for frame in frames])
        total += int(values.sum())
        if lag:
            reference = np.maximum(values[:-2 * lag], values[2 * lag:])
            delta = values[lag:-lag].astype(np.int16) - reference
        else:
            delta = values - np.median(values, axis=0)
        if locate and delta.max() > peak:
            k, row, x = np.unravel_index(delta.argmax(), delta.shape)
            peak = delta[k, row, x]
            position = [int(k + lag), int(x), int(y + row)]
        # Even shot counts can give half-integer medians.
        hist += np.bincount((2 * delta + 510).astype(np.int16).ravel(), minlength=len(hist))
    levels = (np.arange(len(hist)) - 510) / 2
    count = int(hist.sum())
    return dict(**({"peak_position": position} if locate else {}),
                mean_code=total / (len(frames) * frames[0].size),
                rms=float(np.sqrt(hist @ (levels ** 2) / count)),
                p9999=float(levels[np.searchsorted(hist.cumsum(), 0.9999 * count)]),
                peak=float(levels[hist > 0][-1]),
                **{f"flashes_{k}_per_million": float(1e6 * hist[levels >= k].sum() / count)
                   for k in (3, 5, 8, 16, 32)})


def measure(folder, crop, lag):
    frames = []
    pattern = "hold_*_*.png" if not lag or any(folder.glob("hold_*_*.png")) else "rt_*_*.png"
    names = sorted(folder.glob(pattern),
                   key=lambda path: int(path.stem.split("_")[-1]))
    if len({path.stem.rsplit("_", 1)[0] for path in names}) > 1:
        raise ValueError(f"multiple replay requests in {folder}")
    if lag and names:
        numbers = [int(path.stem.split("_")[-1]) for path in names]
        if numbers[-1] - numbers[0] != len(numbers) - 1:
            raise ValueError(f"need consecutive frames in {folder}")
    for path in names:
        with Image.open(path) as image:
            if crop:
                x0, y0, x1, y1 = crop
                if not (0 <= x0 < x1 <= image.width and 0 <= y0 < y1 <= image.height):
                    raise ValueError(f"crop outside {path}")
                image = image.crop(crop)
            frames.append(np.asarray(image.convert("L")))
    return [path.name for path in names], stability(frames, lag)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    parser.add_argument("--crop", type=int, nargs=4, metavar=("X0", "Y0", "X1", "Y1"))
    parser.add_argument("--lag", type=int, default=0, help="neighbor distance for hold or rt_frames (every=1)")
    args = parser.parse_args()
    expected = None
    for folder in args.folders:
        shots, stats = measure(folder, args.crop, args.lag)
        if expected is not None and shots != expected:
            parser.error(f"shot numbers differ in {folder}")
        expected = shots
        print(json.dumps(dict(folder=str(folder), shots=len(shots), **stats)))


if __name__ == "__main__":
    main()
