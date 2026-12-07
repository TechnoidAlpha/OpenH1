"""GOAT Settings' typed slider numbers (port/linux/game/goat_settings.inc's goat_click_types and goat_typing_gate), as
pre-PR af62ba7bd's: a double click on a slider's bar, or Ctrl and a click, types its number (a choice's bar never);
while it is typed, B lets go of it, a tab drops it, APPLY keeps it, A or a click is the row's, and the rest waits."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["clicks", "choices", "gate"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a double click types nothing
    "no-double": ("pick == MENU_TABLE_CONTROL_TYPED || ", "", "clicks"),
    # a choice's bar typed
    "choice-typed": ("return slider && (", "return (", "choices"),
    # B while typing waits, the field kept
    "back-waits": ('if (!strcmp(name, "goat cancel"))\n\t\treturn GOAT_TYPING_BACK;', "", "gate"),
}


def generated(fault=None):
    source = read(SOURCE)
    enum = source[source.index("enum\n{\n\tGOAT_TYPING_WAIT"):]
    enum = enum[:enum.index("};") + 2]
    code = "\n\n".join([function(source, "goat_click_types"), enum, function(source, "goat_typing_gate")])
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_typed_number", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_typed_number", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
