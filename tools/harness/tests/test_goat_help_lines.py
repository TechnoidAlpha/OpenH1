"""GOAT Settings' help on a touch screen (port/assets/menus/screens/goat_settings.xml), as pre-PR af62ba7bd's: five
lines of the chosen row's help (touch-lines="5")."""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import mutated, read  # noqa: E402

SCREEN = "port/assets/menus/screens/goat_settings.xml"


def touch_lines(source):
    help_text = re.search(r'<text text="\{goat\.help\}"[^>]*>', source)
    lines = help_text and re.search(r'touch-lines="(\d+)"', help_text.group(0))
    return int(lines.group(1)) if lines else None


def test_five_lines():
    assert touch_lines(read(SCREEN)) == 5


def test_negative_control():
    # (four lines, tip's before: the test must see it)
    assert touch_lines(mutated(read(SCREEN), 'touch-lines="5"', 'touch-lines="4"')) != 5
