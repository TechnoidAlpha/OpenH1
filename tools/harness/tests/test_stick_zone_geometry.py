"""Stick-zone geometry unit and its deliberate negative controls."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import build, mutated, read, run, CHECK_FAILED
CASES = ['bars', 'marks', 'rim', 'bands']
CONTROLS = [('y_value = -(double)stick_zone_clamp(y)', 'y_value = (double)stick_zone_clamp(y)', 'bars'),
            ('if (drift > STICK_ZONE_TRAVEL)', 'if (0)', 'marks'),
            ('if (distance < (double)STICK_ZONE_RIM_LEAST)', 'if (distance < 0.0)', 'rim'),
            ('if (error < 5.0)', 'if (error < 6.0)', 'bands')]
def generated(fault=None):
    code = read('port/linux/src/stick_zone_geometry.inc')
    if fault: code = mutated(code, fault[0], fault[1])
    return (('under_test.inc', code),)
@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('stick_zone_geometry', generated()), case)
    assert status == 0, output
@pytest.mark.parametrize('fault', CONTROLS)
def test_negative(fault):
    status, output = run(build('stick_zone_geometry', generated(fault)), fault[2])
    assert status == CHECK_FAILED, output
