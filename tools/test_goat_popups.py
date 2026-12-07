"""GOAT Settings' pop-ups as pre-PR Settings drew them: the list pop-up (goat_choices.xml) and the CHANGES pop-up
(goat_changes.xml) are list tables of rest="none" (no plate on a row at rest, the focused row's alone), and a change's
value is a control cell (kind="control", the value at its right with the revert mark)."""

from pathlib import Path
from xml.etree import ElementTree

SCREENS = Path(__file__).resolve().parents[1] / "port" / "assets" / "menus" / "screens"


def popup_problems(choices: str, changes: str) -> list:
    """what keeps the two pop-ups' XML from pre-PR's look"""
    problems = []
    for name, text in (("goat_choices", choices), ("goat_changes", changes)):
        table = ElementTree.fromstring(text).find("table")
        if table is None or table.get("style") != "list":
            problems.append(f"{name}: not a list table")
        elif table.get("rest") != "none":
            problems.append(f"{name}: rows at rest have plates")
    value = ElementTree.fromstring(changes).find("table/column[@id='value']")
    if value is None or value.get("kind") != "control":
        problems.append("goat_changes: the value is not a control cell")
    return problems


def _read(name: str) -> str:
    return (SCREENS / f"{name}.xml").read_text(encoding="utf-8")


def test_popups_as_pre():
    assert popup_problems(_read("goat_choices"), _read("goat_changes")) == []


def test_popup_negative_controls():
    choices, changes = _read("goat_choices"), _read("goat_changes")
    assert popup_problems(choices.replace(' rest="none"', ""), changes) == ["goat_choices: rows at rest have plates"]
    assert popup_problems(choices, changes.replace(' rest="none"', "")) == ["goat_changes: rows at rest have plates"]
    assert popup_problems(choices, changes.replace(' kind="control"', "")) == [
        "goat_changes: the value is not a control cell"]
    assert popup_problems(choices.replace('style="list"', 'style="plate"'), changes) == [
        "goat_choices: not a list table"]
