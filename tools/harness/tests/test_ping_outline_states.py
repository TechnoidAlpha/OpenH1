"""A ping's outline gives back the render states its passes change, the fog among them: the game sets the fog once,
so an outline that left it off left every later draw unfogged (and each fogged shader made again without fog, in
play)."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run

CASES = ['fog', 'passes']


def generated(fault=None):
    shadows = read('source/rasterizer/xbox/rasterizer_xbox_shadows.c')
    kept = re.search(r'^static D3DRENDERSTATETYPE const ping_outline_states\[\] = \{.*?\};\n'
                     r'static DWORD ping_outline_kept\[[^\]]*\];', shadows, re.M | re.S)
    if not kept:
        raise LookupError('ping_outline_states not found in the sources')
    code = '\n'.join([
        'static short ping_outline_stencil_mode = NONE;',
        kept.group(0),
        function(shadows, 'rasterizer_ping_outline_begin'),
        function(shadows, 'rasterizer_ping_outline_end'),
    ])
    if fault:
        code = mutated(code, *fault)
    return (('config.inc', ''), ('under_test.inc', code))


@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('ping_outline_states', generated()), case)
    assert status == 0, output


FAULTS = [
    # (the end giving nothing back: the fog left off, as it was before the fix)
    ('for (index = 0; index < (long)NUMBEROF(ping_outline_states); index++)\n'
     '\t\tIDirect3DDevice8_SetRenderState(global_d3d_device, ping_outline_states[index], ping_outline_kept[index]);',
     '(void)index;'),
]


@pytest.mark.parametrize('fault', FAULTS, ids=['fog-left-off'])
def test_negative_control(fault):
    status, output = run(build('ping_outline_states', generated(fault)), 'fog')
    assert status == CHECK_FAILED, output
