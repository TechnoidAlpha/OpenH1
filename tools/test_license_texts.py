"""tools/license_texts.py: the licenses the game lists (Settings' LICENSES)
are those the releases carry, each named, reflowed to the table's column."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import license_texts  # noqa: E402
import linux_package  # noqa: E402


def test_every_release_license_is_listed_on_its_platforms():
    entries = {entry["release"]: entry for entry in license_texts.licenses()}
    for bit, platforms in license_texts.PLATFORMS:
        for platform in platforms:
            carried = {name for _, name in linux_package.notices(platform)} | {license_texts.PROJECT, license_texts.SDL}
            listed = {name for name, entry in entries.items() if entry["platforms"] & bit}
            assert carried == listed, platform


def test_platform_only_licenses():
    entries = {entry["release"]: entry for entry in license_texts.licenses()}
    assert not entries["mbedtls-LICENSE.txt"]["platforms"] & license_texts.PLATFORM_WINDOWS
    assert entries["astc-encoder-LICENSE.txt"]["platforms"] == (license_texts.PLATFORM_APPLE |
                                                                license_texts.PLATFORM_ANDROID)


def test_goat_h1_first_then_by_name():
    labels = [entry["label"] for entry in license_texts.licenses()]
    assert labels[0] == "GOAT H1"
    assert labels[1:] == sorted(labels[1:])


def test_lines_fit_and_are_ascii():
    for entry in license_texts.licenses():
        assert entry["lines"], entry["release"]
        for line in entry["lines"]:
            assert len(line) <= license_texts.WIDTH, (entry["release"], line)
            assert line.isascii(), (entry["release"], line)
        # (no blank line first or last, nor two together)
        assert entry["lines"][0] and entry["lines"][-1]
        assert all(entry["lines"][index] or entry["lines"][index + 1] for index in range(len(entry["lines"]) - 1))


def test_names_fit_the_table():
    for label, kind, about in license_texts.NAMES.values():
        assert label.isascii() and label == label.upper() and len(label) <= 30
        assert kind.isascii() and len(kind) <= 24
        assert about.endswith(".")


def test_reflow_joins_paragraphs_and_keeps_items():
    text = ("Copyright (c) 2001 One\nCopyright (c) 2002 Two\n\n"
            "Permission is granted to use this\nsoftware, provided that:\n\n"
            "  1. the notice is kept\n     with it;\n  2. nothing else.\n\n-----\n\nTHE END  OF  IT\n\n\n")
    assert license_texts.reflow(text, 40) == [
        "Copyright (c) 2001 One",
        "Copyright (c) 2002 Two",
        "",
        "Permission is granted to use this",
        "software, provided that:",
        "",
        "1. the notice is kept with it;",
        "2. nothing else.",
        "",
        "-----",
        "",
        "THE END OF IT",
    ]


def test_reflow_indented_first_line_and_marks():
    text = "  A paragraph whose first line is\nindented, its next ones not — “quoted”.\n"
    assert license_texts.reflow(text, 80) == ["A paragraph whose first line is indented, its next ones not - \"quoted\"."]
    # (a copyright mid-sentence does not start a line)
    assert license_texts.reflow("we\ncopyright the library", 80) == ["we copyright the library"]


def test_sdl_license_is_the_downloaded_one():
    # (as the builds downloaded it, where one has: tools/windows_build.py's
    # SDL_DIR, the other builds' third_party/SDL3)
    root = Path(__file__).resolve().parent.parent
    downloads = sorted((root / "build").glob("*/third_party/SDL3*/LICENSE.txt"))
    kept = license_texts.SDL_LICENSE.read_text(encoding="utf-8").replace("\r", "")
    assert "zlib" in license_texts.NAMES[license_texts.SDL][1].lower()
    for downloaded in downloads:
        assert downloaded.read_text(encoding="utf-8").replace("\r", "") == kept, downloaded
