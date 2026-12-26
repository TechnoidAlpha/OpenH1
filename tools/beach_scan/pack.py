#!/usr/bin/env python3
"""The beach scans' .timg v1 as v2 (mipmapped BC7 + zstd), with the boulder pipeline's encoder
(pack_trellis_bc7_zstd.encode_rgba_bc7). Usage: pack.py <packer dir> <src dir> <dst dir>"""
import struct
import sys
import tempfile
from pathlib import Path

import numpy as np
import zstandard as zstd

sys.path.insert(0, sys.argv[1])
import pack_trellis_bc7_zstd as pk  # noqa: E402

src, dst = Path(sys.argv[2]), Path(sys.argv[3])
dst.mkdir(exist_ok=True)
total_raw = total_out = 0
for f in sorted(src.glob("*.timg")):
    raw = f.read_bytes()
    magic, ver, w, h = struct.unpack_from("<4I", raw, 0)
    assert magic == 0x54494D47 and ver == 1, f
    img = np.frombuffer(raw[16:], np.uint8).reshape(h, w, 4).copy()
    lvls = pk.mip_count(w, h)
    lam = 0.30 if f.name.endswith("_n.timg") or "ripple" in f.name else 0.55
    chunks = []
    with tempfile.TemporaryDirectory(prefix="bc7_beach_") as td:
        cur = img
        for lv in range(lvls):
            chunks.append(pk.encode_rgba_bc7(cur, lam, Path(td), f"m{lv}"))
            if lv + 1 < lvls:
                cur = pk.downsample_box_rgba(cur)
    bc7 = b"".join(chunks)
    comp = zstd.ZstdCompressor(level=19).compress(bc7)
    (dst / f.name).write_bytes(struct.pack("<8I", 0x54494D47, 2, w, h, lvls, 0, len(bc7), len(comp)) + comp)
    total_raw += w * h * 4 * 4 // 3
    total_out += len(bc7)
    print(f"{f.name} {w}x{h} file {len(comp) / 1e6:.1f} MB, GPU {len(bc7) / 1e6:.1f} MB")
print(f"GPU memory {total_out / 1e6:.0f} MB (RGBA8 with mips: {total_raw / 1e6:.0f} MB)")
