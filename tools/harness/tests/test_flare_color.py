"""A lens-flare-only light is lit by the enhanced dynamic lights in the color its flare draws in: a tinted
reflection's tint at the light's strength, an untinted one's the light's own, mixed by how bright each draws
(source/rasterizer/rasterizer_lights.c's rasterizer_lens_flare_port_color, #1856: the Banshee's cockpit)."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED,build,function,mutated,read,run,structure

CONTROLS={
    'light-color':(('tinted ? PIN(reflection->tint_color.red, 0.0f, 1.0f) * strength : color->red','color->red'),
                   'tinted'),
    'tint-unscaled':(('PIN(reflection->tint_color.green, 0.0f, 1.0f) * strength','PIN(reflection->tint_color.green, 0.0f, 1.0f)'),
                     'tinted-dim'),
    'unweighted':(('mixed.red += drawn *','mixed.red += 0.5f *'),'mixed'),
    'unguarded':(('if (total > 0.0f)','if (TRUE)'),'out'),
}

def generated(control=None):
    source=read('source/rasterizer/rasterizer_lights.c')
    types='\n'.join((structure(read('source/tag_files/tag_groups.h'),'tag_reference'),
                     structure(source,'lens_flare_definition'),structure(source,'lens_flare_reflection')))
    code=function(source,'rasterizer_lens_flare_port_color')
    if control:
        before,after=CONTROLS[control][0]
        code=mutated(code,before,after)
    return (('under_test_types.inc',types),('under_test.inc',code))

@pytest.mark.parametrize('case',['tinted','tinted-dim','untinted','mixed','out'])
def test_flare_color(case):
    status,output=run(build('flare_color',generated()),case)
    assert status==0,output

@pytest.mark.parametrize('control',sorted(CONTROLS))
def test_negative_control(control):
    status,output=run(build('flare_color',generated(control)),CONTROLS[control][1])
    assert status==CHECK_FAILED,output
