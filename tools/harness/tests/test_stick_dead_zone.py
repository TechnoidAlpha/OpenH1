"""Stick dead zones' STICK TEST (-2): the stick's tested dead zone, XInput's 24%/27% untested, -1 and the
percentages as before; and the Stick Test's suggestion from a drift."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from harness import build,read,constant,mutated,run,CHECK_FAILED

def generated(fault=None):
    code=read('port/linux/src/stick_dead_zone.inc')
    maximum=constant(read('port/linux/src/xinput_sdl.c'),'STICK_DEAD_ZONE_MAXIMUM')
    if fault=='tested': code=mutated(code,'if (setting != STICK_DEAD_ZONE_TESTED)','if (setting < STICK_DEAD_ZONE_TESTED)')
    if fault=='range': code=mutated(code,'if (tested >= 0 && tested <= STICK_DEAD_ZONE_MAXIMUM)','if (tested >= 0)')
    if fault=='fallback': code=mutated(code,'STICK_DEAD_ZONE_UNTESTED_RIGHT : STICK_DEAD_ZONE_UNTESTED_LEFT','STICK_DEAD_ZONE_UNTESTED_RIGHT : STICK_DEAD_ZONE_UNTESTED_RIGHT')
    if fault=='step': code=mutated(code,'/ STICK_DEAD_ZONE_SUGGESTION_STEP + 1)','/ STICK_DEAD_ZONE_SUGGESTION_STEP)')
    return (('constants.inc',f'#define STICK_DEAD_ZONE_MAXIMUM {maximum}\n'),('under_test.inc',code))

@pytest.mark.parametrize('case',['tested','untested','retail','suggestion'])
def test_case(case):
    status,output=run(build('stick_dead_zone',generated()),case)
    assert status==0,output

@pytest.mark.parametrize('fault,case',[('tested','retail'),('range','untested'),('fallback','untested'),('step','suggestion')])
def test_negative(fault,case):
    status,output=run(build('stick_dead_zone',generated(fault)),case)
    assert status==CHECK_FAILED,output
