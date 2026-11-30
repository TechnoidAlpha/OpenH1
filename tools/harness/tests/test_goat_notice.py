"""GOAT Settings notice unit and deliberate negative controls."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import build, mutated, read, run, CHECK_FAILED

CASES = ['not_saved_empty', 'not_saved_one', 'not_saved_more', 'not_saved_help', 'default_empty',
         'default_plain', 'default_same', 'default_changed', 'choice',
         'number_invalid', 'number_range', 'number_inside', 'raw_long',
         'truncation', 'size_zero']
CONTROLS = [('count - 1', 'count', 'not_saved_more'),
            ('if (!set_by_you)', 'if (1)', 'default_changed'),
            ('value < least || value > most', 'value <= least || value >= most', 'number_inside'),
            ("if (*end != '\\0')", 'if (0)', 'number_invalid'),
            ('shown = GOAT_NOTICE_RAW_MOST;', 'shown = length;', 'raw_long'),
            ('error == EACCES || error == EPERM || error == EROFS', 'error == EACCES', 'not_saved_help'),
            ('else if (error == ENOSPC', 'else if (error == -1', 'not_saved_help')]

def generated(fault=None):
    code = read('port/linux/game/goat_notice.inc')
    if fault:
        code = mutated(code, fault[0], fault[1])
    return (('under_test.inc', code),)

@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('goat_notice', generated()), case)
    assert status == 0, output

@pytest.mark.parametrize('fault', CONTROLS)
def test_negative(fault):
    status, output = run(build('goat_notice', generated(fault)), fault[2])
    assert status == CHECK_FAILED, output
