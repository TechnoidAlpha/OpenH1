"""GOAT Settings' changes' questions (port/assets/menus/screens/goat_revert_all.xml and goat_save_all.xml), as pre-PR
af62ba7bd's: CANCEL goes back to the changes ("goat changes", opened in the question's place), not to Settings."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import mutated, read  # noqa: E402

SOURCES = {"revert": "port/assets/menus/screens/goat_revert_all.xml",
           "save": "port/assets/menus/screens/goat_save_all.xml"}
CASES = list(SOURCES)

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    "revert-closes": ('label="CANCEL" do="goat changes"', 'label="CANCEL" do="back"', "revert"),
    "save-closes": ('label="CANCEL" do="goat changes"', 'label="CANCEL" do="back"', "save"),
}


def holds(source):
    cancel = re.search(r'<item id="cancel" [^>]*>', source)
    return cancel is not None and 'do="goat changes"' in cancel.group(0)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    assert holds(read(SOURCES[case])), case


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    old, new, case = NEGATIVE_CONTROLS[control]
    assert not holds(mutated(read(SOURCES[case]), old, new)), \
        f"the code with a fault ({control}) passed '{case}': the test cannot see it"
