"""Tabs drawn as folders, <tabs style="folder"> (port/linux/game/menu_screen_tall.inc): whether a tab is marked, a
folder's width, the folders' places along the strip and where folders wider than the room are shown from. The
folder's shape is test_menu_shape_folder.py's."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
HELPERS = ("tall_word_in", "tall_folder_width", "tall_folders_along", "tall_folders_start", "tall_tabs_glide",
           "tall_folder_in")

CASES = ["word", "width", "along", "start", "glide", "in"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # an id found inside another word
    "word-inside": ("if ((at == words || at[-1] == ' ') && (at[length] == 0 || at[length] == ' '))",
                    "if (at[length] == 0 || at[length] == ' ')", "word"),
    # a word's start taken as the word
    "word-start": ("if ((at == words || at[-1] == ' ') && (at[length] == 0 || at[length] == ' '))",
                   "if (at == words || at[-1] == ' ')", "word"),
    # no room for a marked tab's dot
    "width-no-dot": ("(marked ? TALL_FOLDER_DOT_ROOM : 0)", "0", "width"),
    # a hidden folder taking room
    "hidden-room": ("span[index] = hidden[index] ? 0 : tall_folder_width(", "span[index] = tall_folder_width(",
                    "along"),
    # folders that fit not spread
    "not-spread": ("spread = (real)(room - total) / (real)(shown - 1);", "spread = 0.0f;", "along"),
    # folders side by side with no gap
    "no-gap": ("at += (real)(span[index] + TALL_FOLDER_GAP) + spread;", "at += (real)span[index] + spread;", "along"),
    # the tab kept not kept in sight
    "keep-ignored": ("if (keep != NONE && last_first > 0)", "if (0)", "start"),
    # shown from a tab past where the last's right meets the room's
    "past-last": ("return MIN(along[*first], MAX(total - room, 0));", "return along[*first];", "start"),
    # the first frame gliding in from nowhere
    "glide-first": ("\tif (elapsed < 0)\n\t\treturn target;", "\tif (elapsed < 0)\n\t\telapsed = 0;", "glide"),
    # no glide: there at once
    "glide-none": ("at += (target - at) * (real)elapsed / ((real)elapsed + TALL_TABS_GLIDE_MS);", "at = target;",
                   "glide"),
    # never quite there
    "glide-never": ("return left < 0.5f && left > -0.5f ? target : at;", "return at;", "glide"),
    # a cut folder partly past the keys not shown
    "cut-whole": ("\tif (cut)\n\t\treturn x + (real)span > 0.0f && x < (real)room;", "", "in"),
    # a folder partly out shown where they are not cut
    "whole-part": ("return x > -0.5f && x + (real)span < (real)room + 0.5f;", "return x + (real)span > 0.0f && x < (real)room;",
                   "in"),
}

def generated(control=None):
    source = read(TALL)
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    constants = "\n".join(re.findall(r"^#define TALL_(?:FOLDER_\w+|TABS_GLIDE_MS) .*$", source, re.M))
    return (("under_test.inc", constants + "\n\n" + "\n\n".join(function(source, name) for name in HELPERS) + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_tabs_folder", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_tabs_folder", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
