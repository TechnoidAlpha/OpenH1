"""display.color_filter's matrices (port/linux/src/xgpu_hdr.h): the
simulations are tools/color_filter_matrices.py's, and each correction keeps
white, every grey and Rec.709 luminance while it moves the colours a
dichromat confuses apart"""
import re
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "port/linux/src/xgpu_hdr.h"
REC709_Y = (0.2126, 0.7152, 0.0722)


def _array(name):
    text = HEADER.read_text(encoding="utf-8")
    body = re.search(r"%s\[3\]\[9\] =\s*\{(.*?)\};" % name, text, re.S).group(1)
    rows = re.findall(r"\{([^}]*)\}", body)
    return [[float(v.strip().rstrip("f")) for v in row.split(",") if v.strip()] for row in rows]


SIMULATIONS = _array("xgpu_hdr_color_filter_simulations")
CORRECTIONS = _array("xgpu_hdr_color_filter_corrections")


def _filter(mode, strength=1.0):
    """xgpu_hdr_color_filter_rows's matrix: I + strength * E * (I - S)"""
    s, e = SIMULATIONS[mode], CORRECTIONS[mode]
    return [[(r == c) + strength * sum(e[r * 3 + k] * ((k == c) - s[k * 3 + c]) for k in range(3))
             for c in range(3)] for r in range(3)]


def _apply(m, v):
    return [sum(m[r][c] * v[c] for c in range(3)) for r in range(3)]


def test_simulations_are_the_generators():
    out = subprocess.run([sys.executable, str(ROOT / "tools/color_filter_matrices.py")], check=True,
                         capture_output=True, text=True).stdout
    for mode in range(3):
        found = re.search(r"#define XGPU_SIMULATION_%d \{([^}]*)\}" % mode, out).group(1)
        values = [float(v.strip().rstrip("f")) for v in found.split(",")]
        assert values == pytest.approx(SIMULATIONS[mode], abs=1e-7), mode


@pytest.mark.parametrize("mode", range(3))
@pytest.mark.parametrize("strength", (0.25, 1.0))
def test_greys_and_luminance_keep(mode, strength):
    m = _filter(mode, strength)
    for grey in (0.0, 0.18, 0.5, 1.0):
        assert _apply(m, (grey, grey, grey)) == pytest.approx((grey, grey, grey), abs=1e-4)
    # Rec.709 Y of any colour: Y's row through the matrix is Y's row
    assert [sum(REC709_Y[r] * m[r][c] for r in range(3)) for c in range(3)] == pytest.approx(REC709_Y, abs=2e-3)


@pytest.mark.parametrize("mode", range(3))
def test_confused_colours_move_apart(mode):
    """two colours the simulation shows alike end further apart than they
    started, corrected; a strength of 0 is no change"""
    s = SIMULATIONS[mode]
    grey = (0.5, 0.5, 0.5)
    # a direction the dichromat loses: (I - S)'s largest column, from grey
    lost = max(([(r == c) - s[r * 3 + c] for r in range(3)] for c in range(3)),
               key=lambda col: sum(x * x for x in col))
    a = [g + 0.1 * x for g, x in zip(grey, lost)]
    b = [g - 0.1 * x for g, x in zip(grey, lost)]
    sim = lambda v: [sum(s[r * 3 + c] * v[c] for c in range(3)) for r in range(3)]
    gap = lambda u, v: sum((x - y) ** 2 for x, y in zip(sim(u), sim(v))) ** 0.5
    m = _filter(mode)
    assert gap(_apply(m, a), _apply(m, b)) > gap(a, b)
    assert _filter(mode, 0.0) == [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]]
