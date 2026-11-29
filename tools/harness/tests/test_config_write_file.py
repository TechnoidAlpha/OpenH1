"""config_write_file (port/linux/src/port_config.c): config.toml written whole to config.toml.new and renamed over the
old one, so a write that fails or a game stopped in the middle of one leaves the last good file, and a dedicated
server's file is made private before it takes the name."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["whole", "failed", "stopped", "server"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    "written-in-place": (('"%s.new", path', '"%s", path'), "failed"),
    "part-file-kept": (("\tif (!written)\n\t\tremove(temporary);\n", ""), "failed"),
    "failure-unreported": (("\treturn written;\n", "\treturn 1;\n"), "failed"),
    "not-renamed": (("if (written && rename(temporary, path) != 0)", "if (0)"), "whole"),
}


def generated(fault=None):
    code = function(read("port/linux/src/port_config.c"), "config_write_file")
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("config_write_file", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("config_write_file", generated(fault)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
