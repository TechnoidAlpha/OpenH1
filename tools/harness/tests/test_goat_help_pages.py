"""GOAT Settings' HELP pages (port/linux/game/goat_help.inc): its links, A opening a page, B back a page on the row
that opened it, the pages opened bounded, another tab back at TOPICS; and HELP the last tab, in goat_settings.inc's
order and screens/goat_settings.xml's."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_help.inc"
SCREEN = "port/linux/game/menu_screen.c"
XML = "port/assets/menus/screens/goat_settings.xml"
CASES = ["links", "open-back", "depth", "reset"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the row a page was opened from not kept: B back on TOPICS' first row
    "from-lost": ("place->from[place->depth] = (short)(line + 1);", "place->from[place->depth] = 0;", "open-back"),
    # B on TOPICS kept by HELP: Settings never left
    "back-at-topics": ("if (!place->depth)\n\t\treturn FALSE;", "if (!place->depth)\n\t\treturn TRUE;", "open-back"),
    # the stack's last place left unused (a page past it the sanitizer's bounds catch)
    "depth-short": ("place->depth >= GOAT_HELP_DEPTH)", "place->depth >= GOAT_HELP_DEPTH - 1)", "depth"),
    # a row without a link opening a page
    "no-link-opens": ("if (page == NONE || place->depth", "if (place->depth", "open-back"),
    # every id found as TOPICS
    "find-first": ("\t\t\treturn page;\n", "\t\t\treturn 0;\n", "links"),
    # another tab keeping the page shown
    "reset-keeps": ("\tplace->depth = 0;\n\tplace->jump = 0;\n}", "\tplace->jump = 0;\n}", "reset"),
    # a page opened choosing a row left from before
    "jump-kept": ("\tplace->jump = 0;\n\treturn TRUE;", "\treturn TRUE;", "open-back"),
    # TOPICS shown whatever is opened
    "topics-always": ("place->depth ? place->stack[place->depth - 1] : 0", "0", "open-back"),
}


def generated(fault=None):
    code = read(SOURCE)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_help_pages", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_help_pages", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def missing_tab_actions(screen_code, screen_xml):
    """the tabs' do="" that menu_screen.c's actions or its action names lack"""
    names = re.search(r"screen_action_names\[\] =\s*\{(.*?)\};", screen_code, re.S).group(1)
    missing = []
    for action in re.findall(r'<tab id="[a-z]+"[^>]*do="([^"]+)"', screen_xml):
        if f'{{ "{action}",' not in screen_code or f'"{action}"' not in names:
            missing.append(action)
    return missing


def test_tab_actions_known():
    """each tab's do is a screen action: an unknown one does nothing, and LB or RB onto that tab falls through to
    the stock settings screens' bumpers (P28)"""
    assert missing_tab_actions(read(SCREEN), read(XML)) == []


@pytest.mark.parametrize("where", ["actions", "names"])
def test_tab_actions_negative_control(where):
    code = read(SCREEN)
    if where == "actions":
        code = mutated(code, '{ "goat tab help",', '{ "goat tab helped",')
    else:
        code = mutated(code, '"goat tab vr", "goat tab help",', '"goat tab vr",')
    assert missing_tab_actions(code, read(XML)) == ["goat tab help"], "a tab's missing action passed"


def test_help_last_tab():
    ids = re.search(r"goat_tab_ids\[GOAT_TAB_COUNT\] =\s*\{\s*([^}]*)\}", read("port/linux/game/goat_settings.inc"))
    code_ids = re.findall(r'"([a-z]+)"', ids.group(1))
    xml_ids = re.findall(r'<tab id="([a-z]+)"', read("port/assets/menus/screens/goat_settings.xml"))
    assert code_ids[-1] == "help" and xml_ids == code_ids, (code_ids, xml_ids)
    count = re.search(r"#define GOAT_TAB_COUNT (\d+)", read("port/linux/game/goat_settings.inc"))
    assert int(count.group(1)) == len(code_ids)
