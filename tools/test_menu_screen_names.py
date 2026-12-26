"""Every hand-written screen (port/assets/menus/screens) names only bindings the game gives the screens'
reader (screen_binding_names in port/linux/game/menu_screen.c): a text's {name}, an if="name" and a dim="name". The reader
refuses a whole file for one unknown name (port/linux/src/menu_screens.c, text_check and binding_check), so a
screen whose binding is missing from the list does not open. Negative control: a name taken out of the list is
caught."""
from pathlib import Path
import re
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "port/linux/game/menu_screen.c"
SCREENS = ROOT / "port/assets/menus/screens"


def binding_names(text):
    found = re.search(r"static char const \*const screen_binding_names\[\] =\s*\{(.*?)\};", text, re.S)
    assert found, "menu_screen.c has no screen_binding_names"
    body = re.sub(r"/\*.*?\*/", "", found.group(1), flags=re.S)
    return set(re.findall(r'"([^"]*)"', body))


def screen_names(path):
    """(name, where) of each binding a screen file names."""
    named = []
    for element in ET.parse(path).iter():
        for attribute, value in element.attrib.items():
            if attribute in ("if", "dim"):
                named.append((value, f"<{element.tag} {attribute}>"))
            for name in re.findall(r"\{([^{}]*)\}", value):
                named.append((name, f"<{element.tag} {attribute}>"))
    return named


def unknown(names):
    return [(path.name, name, where) for path in sorted(SCREENS.glob("*.xml"))
            for name, where in screen_names(path) if name not in names]


def test_screens_name_known_bindings():
    names = binding_names(ENGINE.read_text())
    assert not unknown(names)


def test_missing_binding_caught():
    names = binding_names(ENGINE.read_text())
    assert ("goat_settings.xml", "goat.vr", "<tab if>") in unknown(names - {"goat.vr"})
    assert ("lobby.xml", "lobby.map.kept", "<choice dim>") in unknown(names - {"lobby.map.kept"})
