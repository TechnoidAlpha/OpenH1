"""tools/menu_svg_lint.py: the menus' <art> SVGs (docs/menu_screens.md, "Vector art"): the fixtures' plate and ring
pass; text, images, a shape not a path, a shape in pieces, no viewBox and a link out of the file refused; every <art>
the shipped screens name passes and is in menus.json."""

import importlib.util
from pathlib import Path

import pytest


HERE = Path(__file__).resolve().parent
FIXTURES = HERE / "harness/tests/menu_art"
spec = importlib.util.spec_from_file_location("menu_svg_lint", HERE / "menu_svg_lint.py")
lint = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lint)


def test_fixtures_pass():
    assert lint.lint(FIXTURES / "plate.svg") == []
    assert lint.lint(FIXTURES / "ring.svg") == []


@pytest.mark.parametrize(("name", "svg", "message"), [
    ("text", '<svg viewBox="0 0 1 1"><text>no</text></svg>', "<text> is not allowed"),
    ("image", '<svg viewBox="0 0 1 1"><image href="bad.png"/></svg>', "<image> is not allowed"),
    ("rect", '<svg viewBox="0 0 1 1"><rect width="1" height="1"/></svg>', "draw it as one path"),
    ("split", '<svg viewBox="0 0 1 1"><g><path d="M0 0" fill="#fff"/><path d="M1 1" fill="#fff"/></g></svg>',
     "two same-fill paths in one <g> are not one shape"),
    ("split-root", '<svg viewBox="0 0 1 1"><path d="M0 0" fill="#fff"/><path d="M1 1" fill="#fff"/></svg>',
     "two same-fill paths in one <svg> are not one shape"),
    ("viewbox", '<svg><path d="M0 0"/></svg>', "<svg> has no viewBox"),
    ("external", '<svg viewBox="0 0 1 1"><path fill="url(http://bad)" d="M0 0"/></svg>', "url() must name a local #id"),
])
def test_negative_controls(tmp_path, name, svg, message):
    path = tmp_path / f"{name}.svg"
    path.write_text(svg, encoding="utf-8")
    assert any(item.endswith(message) for item in lint.lint(path))


def test_shipped_art():
    """Every <art> the screens name is in menus.json and passes (none yet: the check stands for the first)."""
    paths, problems = lint.menu_art_files(HERE.parent)
    problems += [item for path in paths for item in lint.lint(path)]
    assert not problems, problems


def test_unlisted_refused(tmp_path):
    """An <art> whose SVG is not in menus.json is refused: it would not be in the game."""
    menus = tmp_path / "port/assets/menus"
    (menus / "screens").mkdir(parents=True)
    (menus / "menus.json").write_text('{"files": []}', encoding="utf-8")
    (menus / "screens/a.xml").write_text('<screen name="a"><art src="art/x.svg" width="8" height="8"/></screen>',
                                         encoding="utf-8")
    _, problems = lint.menu_art_files(tmp_path)
    assert problems and problems[0].endswith("art/x.svg is not in menus.json"), problems
