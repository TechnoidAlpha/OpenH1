"""Settings' SAFE AREA (tools/port_settings.py's SAFE_AREAS, port/assets/menus/model/settings.xml), as pre-PR
af62ba7bd's: a slider along 85% to 100%, a number typed from 85 to 100, 90% named TV and 100% MONITOR."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import mutated, read  # noqa: E402

MODEL = "port/assets/menus/model/settings.xml"
CASES = ["slider", "typed", "named"]

# a fault in the model, and the case that must catch it
NEGATIVE_CONTROLS = {
    "choice": ('<row key="safe_area" kind="slider"', '<row key="safe_area" kind="choice"', "slider"),
    "untyped": ('when="goat_menus" least="85" most="100" step="1" typed_least="85" typed_most="100"',
                'when="goat_menus" least="85" most="100" step="1" typed_least="85" typed_most="85"', "typed"),
    "unnamed": ('"90% TV"', '"90%"', "named"),
}


def row(source):
    found = re.search(r'<row key="safe_area" [^>]*setting="display\.safe_area"[^>]*>(.*?)</row>', source, re.S)
    return (found.group(0), found.group(1)) if found else ("", "")


def holds(case, source):
    head, inner = row(source.replace("\r\n", "\n"))
    if case == "slider":
        return head.startswith('<row key="safe_area" kind="slider"') and 'least="85"' in head and 'most="100"' in head
    if case == "typed":
        return 'typed_least="85"' in head and 'typed_most="100"' in head
    return '"90% TV"' in inner and '"100% MONITOR"' in inner


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    assert holds(case, read(MODEL)), case


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    old, new, case = NEGATIVE_CONTROLS[control]
    source = read(MODEL).replace("\r\n", "\n")
    assert not holds(case, mutated(source, old, new)), \
        f"the code with a fault ({control}) passed '{case}': the test cannot see it"
