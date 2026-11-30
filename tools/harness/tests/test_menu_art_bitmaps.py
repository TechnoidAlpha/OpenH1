"""The bitmaps of the screens' <art>s (port/linux/game/menu_tags.c's art_bitmaps_collect and art_bitmap_name): each
SVG at each size once, in the order the screens have them; past the most, the rest logged and not drawn; each tag
named as the screens find it."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

TAGS = "port/linux/game/menu_tags.c"

CASES = ["each-once", "most", "named"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # an SVG at another size taken as the same bitmap: drawn stretched
    "size-ignored": ("bitmaps[index].width == art->box_width &&\n\t\t\t\t\tbitmaps[index].height == art->box_height",
                     "1", "each-once"),
    # past the most, written past the table
    "most-unchecked": ("\t\t\tif (count == most)\n", "\t\t\tif (0)\n", "most"),
    # a tag's name keeping .svg: the screens find none
    "name-keeps-svg": ("(int)(length > 4 ? length - 4 : length)", "(int)length", "named"),
}


def generated(control=None):
    source = read(TAGS)
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    code = [structure(source, "menu_art_bitmap")]
    code += [function(source, name) for name in ("art_bitmaps_collect", "art_bitmap_name")]
    return (("under_test.inc", "\n\n".join(code) + "\n"), ("menu_screens.h", read("port/linux/include/menu_screens.h")))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_art_bitmaps", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_art_bitmaps", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
