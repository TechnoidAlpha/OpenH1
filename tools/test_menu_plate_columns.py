"""Plate tables' columns fit their plates (docs/menu_screens.md, `style`): in a `plate` table every screen's
columns, from the cells' start (14 in from the plate's left, with or without a pin: a pin mark's room moves
only the labels, menu_screen_tall.inc's tall_row_in),
one after another with their gaps (4 where none is given), end no further right than 14 in from the plate's
right, and their growth is no more than the plate's. A column past that edge draws its value and arrows under
the panel beside the plates. The numbers are read from port/linux/game/menu_screen_tall.inc. Each check has a
negative control: a table that does not fit, which it must catch."""
from pathlib import Path
import re
import xml.etree.ElementTree as ET

import pytest

ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "port/linux/game/menu_screen_tall.inc"
SCREENS = ROOT / "port/assets/menus/screens"
DEFAULT_GAP = 4


def defines(text):
    found = dict(re.findall(r"^#define (TALL_\w+) (-?\d+)\s*$", text, re.M))
    wanted = ("TALL_TABLE_WIDTH", "TALL_TABLE_GROW", "TALL_PLATE_CELLS_X")
    missing = [name for name in wanted if name not in found]
    if missing:
        raise ValueError("menu_screen_tall.inc has no " + ", ".join(missing))
    return {name: int(found[name]) for name in wanted}


def plate_fit(table, numbers):
    """(end, inner edge, grow) of a <table style="plate">'s columns."""
    x = numbers["TALL_PLATE_CELLS_X"]
    grow = 0
    for index, column in enumerate(table.iter("column")):
        if index:
            x += int(column.get("gap", DEFAULT_GAP))
        x += int(column.get("width"))
        grow += int(column.get("grow", 0))
    return x, numbers["TALL_TABLE_WIDTH"] - numbers["TALL_PLATE_CELLS_X"], grow


def misfits(text, numbers):
    problems = []
    for table in ET.fromstring(text).iter("table"):
        if table.get("style") != "plate" or int(table.get("lanes", 1)) > 1:
            continue
        end, edge, grow = plate_fit(table, numbers)
        if end > edge:
            problems.append(f"{table.get('source')}: columns end at {end}, past {edge}")
        if grow > numbers["TALL_TABLE_GROW"]:
            problems.append(f"{table.get('source')}: growth {grow}, over {numbers['TALL_TABLE_GROW']}")
    return problems


NUMBERS = defines(ENGINE.read_text())


def screen(columns, pin=False):
    return ('<screen><table source="s" style="plate"' + (' pin="p"' if pin else '') + '>'
            + ''.join(f'<column id="c{i}" {attributes}/>' for i, attributes in enumerate(columns)) + '</table></screen>')


@pytest.mark.parametrize("path", sorted(SCREENS.glob("*.xml")), ids=lambda path: path.name)
def test_screen_plate_columns_fit(path):
    assert misfits(path.read_text(encoding="utf-8"), NUMBERS) == []


def test_exact_fit_passes_and_one_over_fails():
    edge = NUMBERS["TALL_TABLE_WIDTH"] - 2 * NUMBERS["TALL_PLATE_CELLS_X"]
    assert misfits(screen([f'width="{edge}"']), NUMBERS) == []
    assert misfits(screen([f'width="{edge + 1}"']), NUMBERS)


def test_pin_takes_no_column_room():
    width = NUMBERS["TALL_TABLE_WIDTH"] - 2 * NUMBERS["TALL_PLATE_CELLS_X"]
    assert misfits(screen([f'width="{width}"'], pin=True), NUMBERS) == []
    assert misfits(screen([f'width="{width + 1}"'], pin=True), NUMBERS)


def test_default_gap_counts():
    edge = NUMBERS["TALL_TABLE_WIDTH"] - 2 * NUMBERS["TALL_PLATE_CELLS_X"]
    assert misfits(screen(['width="100"', f'width="{edge - 100}" gap="0"']), NUMBERS) == []
    assert misfits(screen(['width="100"', f'width="{edge - 100}"']), NUMBERS)


def test_growth_over_the_plate_fails():
    assert misfits(screen(['width="100" grow="100"', 'width="100" grow="45"']), NUMBERS)
    assert misfits(screen(['width="100" grow="100"', 'width="100" grow="44"']), NUMBERS) == []


def test_missing_define_fails_loudly():
    with pytest.raises(ValueError):
        defines("#define TALL_TABLE_WIDTH 404\n")
