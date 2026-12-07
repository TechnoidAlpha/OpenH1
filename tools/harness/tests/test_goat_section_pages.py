"""GOAT Settings' page sections (port/linux/game/goat_settings.inc): a model <section page="true"/> lists in its
tab as one row opening a page of its rows, under its title; B back to that row; the model reader takes page="true"."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["lists", "page", "back"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a page section a heading, its rows listed in the tab (the split's HDR CALIBRATION)
    "page-as-heading": ("return page ? GOAT_SECTION_LINK : GOAT_SECTION_HEADING;", "return GOAT_SECTION_HEADING;",
                        "lists"),
    # a page section's rows listed in its tab too
    "rows-in-tab": ("\treturn !paged;", "\treturn TRUE;", "lists"),
    # every row on a page section's page
    "page-all-rows": ("\t\treturn under == open;", "\t\treturn TRUE;", "page"),
    # the page's title not its heading
    "no-page-title": ("return at == open ? GOAT_SECTION_HEADING : GOAT_SECTION_NONE;",
                      "return GOAT_SECTION_NONE;", "page"),
    # B back on the tab's first row, not the section's
    "jump-lost": ("\t*jump = *open;", "\t*jump = 0;", "back"),
    # B on a page left open
    "back-stays": ("\t*open = 0;", "", "back"),
}

DEFINES = "#define GOAT_SECTION_NONE 0\n#define GOAT_SECTION_HEADING 1\n#define GOAT_SECTION_LINK 2\n\n"


def generated(fault=None):
    source = read(SOURCE)
    code = DEFINES + "\n\n".join(function(source, name) for name in
                                  ("goat_section_kind", "goat_section_lists", "goat_section_back"))
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_section_pages", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_section_pages", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def wired(goat, model):
    """what of the rule's wiring is missing: the model's attribute, the list's use, A and B"""
    missing = []
    if '{ "page", NULL, NULL, NULL, &row.page }' not in model:
        missing.append("model page")
    if "goat_section_lists(goat.section, under, paged)" not in function(goat, "goat_list"):
        missing.append("list")
    if "if (goat_section_back(&goat.section, &goat.section_jump))" not in goat:
        missing.append("back")
    if "goat.section = goat.rows[index].section;" not in goat:
        missing.append("open")
    return missing


def test_wired():
    assert wired(read(SOURCE), read("port/linux/src/menu_model.c")) == []


@pytest.mark.parametrize("cut", ["model page", "list", "back", "open"])
def test_wired_negative_control(cut):
    goat, model = read(SOURCE), read("port/linux/src/menu_model.c")
    if cut == "model page":
        model = mutated(model, '{ "page", NULL, NULL, NULL, &row.page }', "")
    elif cut == "list":
        goat = mutated(goat, "if (!goat_section_lists(goat.section, under, paged))", "if (0)")
    elif cut == "back":
        goat = mutated(goat, "if (goat_section_back(&goat.section, &goat.section_jump))", "if (0)")
    else:
        goat = mutated(goat, "goat.section = goat.rows[index].section;", "")
    assert cut in wired(goat, model)
