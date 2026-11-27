"""Settings build-line unit and deliberate negative controls."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import build, mutated, read, run, CHECK_FAILED

CASES = ['os_windows_11', 'os_windows_other', 'os_unix', 'os_defaults', 'os_size_zero',
         'about_all', 'about_empty', 'about_clean', 'about_cut_order', 'about_small',
         'version_branches', 'version_clean', 'version_small']
CONTROLS = [
    ('build >= 22000 ? " 11 (" : " 10 ("', 'build >= 22000 ? " 10 (" : " 10 ("', 'os_windows_11'),
    ("return c == ' ' || c == '\\t' || c == '\\r' || c == '\\n';", "return c == ' ' || c == '\\t' || c == '\\r';", 'about_clean'),
    ('if (include_gpu && total >= size)', 'if (include_processor && total >= size)', 'about_cut_order'),
    ('out != NULL && size != 0', 'out != NULL', 'os_size_zero'),
    ('build_line_put(out, size, &used, ".");', 'build_line_put(out, size, &used, ".\\n");', 'version_branches'),
]

def generated(fault=None):
    source = read('port/linux/src/build_line.c')
    header = read('port/linux/src/build_line.h')
    if fault:
        source = mutated(source, fault[0], fault[1])
    return (('under_test.c', source), ('build_line.h', header))

@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('build_line', generated()), case)
    assert status == 0, output

@pytest.mark.parametrize('fault', CONTROLS)
def test_negative(fault):
    status, output = run(build('build_line', generated(fault)), fault[2])
    assert status == CHECK_FAILED, output
