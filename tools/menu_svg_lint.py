"""The SVG subset the menus' <art> may use (docs/menu_screens.md, "Vector art"): what plutosvg draws the same
everywhere, each shape one path. Each problem printed as file:line: message; exit status 1 if any."""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path
from xml.parsers import expat


MAXIMUM_SIZE = 256 * 1024
ALLOWED = {"svg", "g", "defs", "path", "linearGradient", "radialGradient", "stop", "clipPath", "title", "desc"}
SHAPES = {"rect", "circle", "ellipse", "line", "polyline", "polygon"}
COLOR_ATTRIBUTES = {"fill", "stroke", "stop-color", "color"}
COLOR_NAMES = {"none", "transparent", "currentcolor", "black", "white", "red", "green", "blue", "yellow", "gray", "grey",
               "silver", "maroon", "purple", "fuchsia", "magenta", "lime", "olive", "navy", "teal", "aqua", "orange"}


def problem(path, line, message):
    return f"{path}:{line}: {message}"


def color_ok(value):
    value = value.strip().lower()
    return (value in COLOR_NAMES or re.fullmatch(r"#[0-9a-f]{3,4}|#[0-9a-f]{6}|#[0-9a-f]{8}", value) is not None or
            re.fullmatch(r"rgba?\([^)]*\)", value) is not None or re.fullmatch(r"hsla?\([^)]*\)", value) is not None)


def lint(path):
    """Return each problem in one SVG, with its source line."""
    path = Path(path)
    problems = []
    try:
        data = path.read_bytes()
    except OSError as error:
        return [problem(path, 0, str(error))]
    if len(data) > MAXIMUM_SIZE:
        problems.append(problem(path, 0, "SVG is larger than 256 KB"))
    stack = []
    root = []

    def start(name, attributes):
        line = parser.CurrentLineNumber
        parent = stack[-1] if stack else None
        node = (name, dict(attributes), line, parent)
        stack.append(node)
        root.append(node)
        if name not in ALLOWED:
            message = "draw it as one path" if name in SHAPES else f"<{name}> is not allowed"
            problems.append(problem(path, line, message))
        if "class" in attributes:
            problems.append(problem(path, line, "class is not allowed"))
        for attribute, value in attributes.items():
            if "data:" in value.lower():
                problems.append(problem(path, line, "embedded data is not allowed"))
            for target in re.findall(r"url\(\s*['\"]?([^)'\" ]+)", value, re.I):
                if not target.startswith("#"):
                    problems.append(problem(path, line, "url() must name a local #id"))
            if attribute in COLOR_ATTRIBUTES and not color_ok(value) and not value.lower().startswith("url(#"):
                problems.append(problem(path, line, f"{attribute} is not a color plutosvg parses"))

    def end(name):
        if stack:
            stack.pop()

    parser = expat.ParserCreate()
    parser.StartElementHandler = start
    parser.EndElementHandler = end
    try:
        parser.Parse(data, True)
    except expat.ExpatError as error:
        problems.append(problem(path, error.lineno, f"invalid XML: {error}"))
        return problems
    if not root or root[0][0] != "svg":
        problems.append(problem(path, 1, "root is not <svg>"))
    elif "viewBox" not in root[0][1]:
        problems.append(problem(path, root[0][2], "<svg> has no viewBox"))
    else:
        attributes = root[0][1]
        values = attributes["viewBox"].replace(",", " ").split()
        try:
            ratio = float(values[2]) / float(values[3])
            for dimension, expected in (("width", ratio), ("height", 1 / ratio)):
                if dimension in attributes:
                    value = float(re.sub(r"(?:px)?$", "", attributes[dimension]))
                    other = float(re.sub(r"(?:px)?$", "", attributes["height" if dimension == "width" else "width"])) if (
                        "width" in attributes and "height" in attributes) else None
                    if other is not None and abs((value / other) - expected) > 0.0001:
                        problems.append(problem(path, root[0][2], "<svg>'s width and height are not its viewBox ratio"))
                        break
        except (IndexError, ValueError, ZeroDivisionError):
            problems.append(problem(path, root[0][2], "<svg>'s viewBox is four nonzero numbers"))
    # (a shape cut in pieces: two paths of one fill side by side, in a <g> or the <svg> itself)
    for group in root:
        if group[0] not in ("g", "svg"):
            continue
        children = [node for node in root if node[3] is group and node[0] == "path"]
        fills = [node[1].get("fill", "black") for node in children if "stroke" not in node[1]]
        if len(fills) != len(set(fills)):
            problems.append(problem(path, group[2], f"two same-fill paths in one <{group[0]}> are not one shape"))
    return problems


def menu_art_files(root):
    """Each <art src> of the screens' files, and the problems of one not in menus.json (not in the game)."""
    menus = root / "port/assets/menus"
    listed = set(json.loads((menus / "menus.json").read_text(encoding="utf-8"))["files"])
    paths, problems = [], []
    for screen in sorted((menus / "screens").glob("*.xml")):
        found = []

        def start(name, attributes, found=found):
            if name == "art" and "src" in attributes:
                found.append((attributes["src"], parser.CurrentLineNumber))

        parser = expat.ParserCreate()
        parser.StartElementHandler = start
        try:
            parser.Parse(screen.read_bytes(), True)
        except expat.ExpatError:
            continue  # (the screens' reader reports it)
        for source, line in found:
            if source not in listed:
                problems.append(problem(screen, line, f"{source} is not in menus.json"))
            if menus / source not in paths:
                paths.append(menus / source)
    return paths, problems


def main(arguments=None):
    arguments = list(sys.argv[1:] if arguments is None else arguments)
    if arguments:
        paths, problems = [Path(value) for value in arguments], []
    else:
        paths, problems = menu_art_files(Path(__file__).resolve().parents[1])
    problems += [item for path in paths for item in lint(path)]
    if problems:
        print("\n".join(problems))
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())
