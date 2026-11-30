"""The real rule for the items a Royale bot may set off for (port/linux/game/bots_royale.c's bots_royale_item_allowed):
a gulag fighter only the arena's; in a Glassed game, whose gulag is indoors, only those on its floor, never the roof's
over it; Royale's by x and y alone, as before."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["floor", "roof"]

# a fault in the rule, and the case that must catch it
NEGATIVE_CONTROLS = {
    # (no height test: the roof's loot taken for the floor's)
    "no-height": (("point->z >= arena->minimum.z && point->z <= arena->maximum.z",
                   "TRUE"), "roof"),
    # (the height tested in Royale too: its answer changed)
    "royale-height": (("return !royale_glassed() || (", "return ("), "roof"),
}


def generated(fault=None):
    source = read("port/linux/game/bots_royale.c")
    body = function(source, "bots_royale_item_allowed")
    if fault:
        body = mutated(body, *fault)
    return (("generated.inc", body),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("bots_royale_item", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("bots_royale_item", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"bots_royale_item with a fault ({control}) passed '{case}': the test cannot see it"
