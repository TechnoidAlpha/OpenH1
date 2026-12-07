"""GOAT Settings' PIN and Y (port/assets/menus/screens/goat_settings.xml, port/linux/game/goat_settings.inc), as
pre-PR af62ba7bd's: PIN (R3) is offered only while the chosen row can be pinned (goat.can_pin: it has a pin id), and
Y with nothing waiting is held by a key-only APPLY that does nothing."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import mutated, read  # noqa: E402

SCREEN = "port/assets/menus/screens/goat_settings.xml"
SOURCE = "port/linux/game/goat_settings.inc"
SOURCES = {"pin": SCREEN, "can-pin": SOURCE, "y-key": SCREEN, "y-held": SOURCE}
CASES = list(SOURCES)
CAN_PIN = 'if (!strcmp(name, "goat.can_pin"))\n\t{\n\t\tchar id[GOAT_PIN_LENGTH];\n\n\t\tif ('

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    "pin-always": (' if="goat.can_pin" do="goat pin"', ' do="goat pin"', "pin"),
    "can-pin-never": (CAN_PIN + "goat_pin_id(", CAN_PIN + "FALSE && goat_pin_id(", "can-pin"),
    "no-y-key": ('<button key="y" label="APPLY" side="right" do="goat apply" key-only="true"/>', "", "y-key"),
    "y-passes": ("if (!settings_pending.count)\n\t\t\treturn TRUE;\n\t\tgoat_save(",
                 "if (!settings_pending.count)\n\t\t\treturn FALSE;\n\t\tgoat_save(", "y-held"),
}


def holds(case, source):
    source = source.replace("\r\n", "\n")
    if case == "pin":
        pin = re.search(r'<button key="r3" [^>]*>', source)
        return pin is not None and 'if="goat.can_pin"' in pin.group(0)
    if case == "can-pin":
        return CAN_PIN + "goat_pin_id(listed, id, sizeof(id)))" in source
    if case == "y-key":
        return any("if=" not in button and 'key-only="true"' in button
                   for button in re.findall(r'<button key="y" [^>]*do="goat apply"[^>]*>', source))
    apply = source[source.index('if (!strcmp(name, "goat apply"))'):]
    apply = apply[:apply.index("goat_save(")]
    return re.search(r"if \(!settings_pending\.count\)\s*return TRUE;", apply) is not None


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    assert holds(case, read(SOURCES[case])), case


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    old, new, case = NEGATIVE_CONTROLS[control]
    source = read(SOURCES[case]).replace("\r\n", "\n")
    assert not holds(case, mutated(source, old, new)), \
        f"the code with a fault ({control}) passed '{case}': the test cannot see it"
