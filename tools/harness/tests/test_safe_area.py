"""display.safe_area: the percentage (85-100), the safe rectangle (the
view inset about its middle to keep inside the screen's inset), and the menus' screens fitted into it: inside the 5% TV area at the TV preset (90),
the whole screen as always at the PC preset (100), a split screen's view as before with no margin."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from harness import build,read,mutated,run,CHECK_FAILED

def generated(fault=None):
    code=read('port/linux/game/safe_area.inc')
    if fault=='whole': code=mutated(code,'setting > SAFE_AREA_MAXIMUM ? SAFE_AREA_MAXIMUM','setting > 99 ? 99')
    if fault=='clamp': code=mutated(code,'setting < SAFE_AREA_MINIMUM ? SAFE_AREA_MINIMUM','setting < 0 ? SAFE_AREA_MINIMUM')
    if fault=='inset': code=mutated(code,'(2 * SAFE_AREA_MAXIMUM)','SAFE_AREA_MAXIMUM')
    if fault=='centre': code=mutated(code,'- design_width) / 2;','- design_width) / 4;')
    if fault=='canvas': code=mutated(code,'fit->width = safe_area_round((view[2] - view[0]) / fit->scale);','fit->width = safe_area_round(safe_width / fit->scale);')
    if fault=='middle': code=mutated(code,'safe[2] = view[2] - across;','safe[2] = view[2] - (right > 0 ? right : 0);')
    return (('under_test.inc',code),)

CASES=['stock','range','inset','tv','pc','split','shrink']

@pytest.mark.parametrize('case',CASES)
def test_case(case):
    status,output=run(build('safe_area',generated()),case)
    assert status==0,output

@pytest.mark.parametrize('fault,case',[('whole','stock'),('clamp','range'),('inset','inset'),('centre','pc'),('canvas','tv'),('middle','tv')])
def test_negative(fault,case):
    status,output=run(build('safe_area',generated(fault)),case)
    assert status==CHECK_FAILED,output
