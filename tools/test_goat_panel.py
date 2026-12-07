"""GOAT Settings' panel as pre-PR Settings laid it out: the default's line ({goat.default}) has no if=, so a row
without a default (a link, a HELP topic) keeps the line empty and its help starts at the same height."""

from pathlib import Path
from xml.etree import ElementTree

SCREEN = Path(__file__).resolve().parents[1] / "port" / "assets" / "menus" / "screens" / "goat_settings.xml"


def panel_problems(text: str) -> list:
    """what keeps the panel's lines from pre-PR's"""
    lines = list(ElementTree.fromstring(text).find("panel"))
    texts = [line.get("text") for line in lines]
    if texts[:3] != ["{goat.title}", "{goat.default}", "{goat.help}"]:
        return ["not title, default, help"]
    return ["the default's line goes when empty"] if lines[1].get("if") else []


def test_panel_as_pre():
    assert panel_problems(SCREEN.read_text(encoding="utf-8")) == []


def test_panel_negative_controls():
    text = SCREEN.read_text(encoding="utf-8")
    line = '<text text="{goat.default}" lines="1"/>'
    assert panel_problems(text.replace(line, '<text text="{goat.default}" if="goat.default" lines="1"/>')) == [
        "the default's line goes when empty"]
    assert panel_problems(text.replace(line, "")) == ["not title, default, help"]
