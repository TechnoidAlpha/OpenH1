"""Saved-benchmark reader unit and deliberate negative controls."""
import sys
from pathlib import Path
import pytest
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import build, mutated, read, run, CHECK_FAILED

CASES = ['scenario_new', 'scenario_crlf', 'scenario_small', 'scenario_missing',
         'measure_new', 'measure_old', 'measure_not_measured', 'measure_reordered',
         'measure_gpu_time', 'measure_junk']
CONTROLS = [
    ("*cut != ';'", "*cut != '\\n'", 'scenario_new'),
    ("end[-1] == '\\r'", "0 && end[-1] == '\\r'", 'scenario_crlf'),
    ('measure->p1_ms = value;', 'measure->p50_ms = value;', 'measure_new'),
    ("if (benchmark_read_starts(line, BENCHMARK_GPU_TIME))\n\t\treturn 0;\n\treturn line[3] == ':' || (line[3] == ' ' && line[4] == '(');", "return line[3] == ':' || (line[3] == ' ' && line[4] != '(');", 'measure_gpu_time'),
    ('measure->frames > 0 && measure->average_fps >= 0.0', 'measure->frames >= 0 && measure->average_fps >= 0.0', 'measure_junk'),
]

REPORT_HEADER = '''
struct report_measure
{
    unsigned long frames, hitches;
    double seconds, average_ms, average_fps, low_1_fps, low_01_fps, p1_ms, p50_ms, p95_ms, p99_ms;
    double gpu_ms, game_ms, render_ms, waited_ms, paced_percent;
};
'''

def generated(fault=None):
    source = read('port/linux/src/benchmark_read.c')
    header = read('port/linux/src/benchmark_read.h')
    if fault:
        source = mutated(source, fault[0], fault[1])
    return (('under_test.c', source), ('benchmark_read.h', header), ('report.h', REPORT_HEADER))

@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('benchmark_read', generated()), case)
    assert status == 0, output

@pytest.mark.parametrize('fault', CONTROLS)
def test_negative(fault):
    status, output = run(build('benchmark_read', generated(fault)), fault[2])
    assert status == CHECK_FAILED, output
