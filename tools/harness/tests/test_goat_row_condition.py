"""A row's condition as GOAT Settings reads it (port/linux/game/menu_functions.c's settings_condition_term and
settings_condition, with no page's widgets): a term "<key>=<value>" reads that row's setting's value, so the rows
a display mode or another row turns off are dimmed (Resolution in WINDOWED, Window Size in the others)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_functions.c"
# (settings_condition_term's terms after "<key>=<value>" call the game's state: here only goat_menus, on)
OTHER_TERMS = '\tsnprintf(name, sizeof(name), "%.*s", (int)length, term);'
CASES = ["goat", "dims", "and", "search"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # with no page's widgets, every "<key>=<value>" reads false (the fault preview5 showed)
    "no-list": ("(!list || menu_engine_search_screen(list))", "menu_engine_search_screen(list)", "goat"),
    # a NOT term read as its term
    "not-ignored": ("condition + not, term - not) == not)", "condition + not, term - not) == FALSE)", "dims"),
    # "+" read as "or"
    "and-as-or": ("\t\t\t\tall = FALSE;", "\t\t\t\t;", "and"),
    # a page without the row reads the stored value as well
    "search-everywhere": ("(!list || menu_engine_search_screen(list))", "TRUE", "search"),
}


def term_function(source):
    code = function(source, "settings_condition_term").replace("\r\n", "\n")
    head = code[:code.index(OTHER_TERMS)]
    return head + '\treturn !strncmp(term, "goat_menus", length) && length == 10;\n}'


def generated(fault=None):
    source = read(SOURCE)
    code = term_function(source) + "\n\n" + function(source, "settings_condition").replace("\r\n", "\n")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_row_condition", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_row_condition", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
