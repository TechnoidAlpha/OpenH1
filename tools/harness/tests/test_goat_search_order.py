"""GOAT Settings' search across its tabs (port/linux/game/goat_settings.inc's goat_search_order): the rows found
grouped by tab and section, the
tab and the section with the best match first, the best match first in each."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["best_tab_first", "ties", "grouped", "sections"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the tabs in their own order, not by their best match
    "tab-order": ("if (tab_best[before->order] != tab_best[entry.order])", "if (FALSE)", "best_tab_first"),
    # sections in the tab's own order, not by their best match
    "section-order": ("else if (section_best[before->order] != section_best[entry.order])", "else if (FALSE)",
                      "sections"),
    # a tab's sections' rows mixed by score
    "sections-mixed": ("else if (before->section != entry.section)", "else if (FALSE)", "sections"),
    # worst match first in a tab
    "score-down": ("after = before->score > entry.score;", "after = before->score < entry.score;", "best_tab_first"),
    # equal rows not in the order read
    "unstable": ("after = before->order < entry.order;", "after = FALSE;", "ties"),
    # equal tabs not in the tabs' order
    "tab-ties": ("after = before->tab < entry.tab;", "after = before->tab > entry.tab;", "ties"),
}


def generated(fault=None):
    source = read(SOURCE)
    code = "\n".join((structure(source, "goat_found"), function(source, "goat_found_best"),
                      function(source, "goat_search_order")))
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_search_order", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_search_order", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
