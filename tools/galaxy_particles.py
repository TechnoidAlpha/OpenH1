"""Read and write the compressed rows used by the menu particle galaxy."""

from __future__ import annotations

from pathlib import Path
import struct
from typing import Iterable
import zlib

MAGIC = b"GALX"
VERSION = 1
ROW_FLOATS = 8
_HEADER = struct.Struct("<4sIII")


def write(path: str | Path, rows_float32_Nx8: Iterable[Iterable[float]]) -> None:
    """Write rows as zlib-compressed, little-endian IEEE binary16 values."""
    rows = [tuple(row) for row in rows_float32_Nx8]
    if any(len(row) != ROW_FLOATS for row in rows):
        raise ValueError("every galaxy particle row has eight values")
    data = bytearray(_HEADER.pack(MAGIC, VERSION, len(rows), 0))
    for row in rows:
        data.extend(struct.pack("<8e", *row))
    Path(path).write_bytes(zlib.compress(bytes(data), 9))


def read(path: str | Path) -> list[tuple[float, ...]]:
    """Read a particle file, rejecting malformed headers and truncated rows."""
    data = zlib.decompress(Path(path).read_bytes())
    if len(data) < _HEADER.size:
        raise ValueError("short galaxy particle header")
    magic, version, count, flags = _HEADER.unpack_from(data)
    if magic != MAGIC or version != VERSION or flags != 0:
        raise ValueError("unsupported galaxy particle file")
    expected = _HEADER.size + count * 16
    if len(data) != expected:
        raise ValueError("galaxy particle row length")
    return [struct.unpack_from("<8e", data, _HEADER.size + index * 16) for index in range(count)]
