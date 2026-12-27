"""The island files are the ones the game plays: port/linux/game/royale_maps.inc, the text of Royale's and Glassed's map
configs built into the game, is what tools/royale_maps.py makes of port/assets/royale and port/assets/glassed. A place or a
time changed in a .toml alone would leave the game on the old one, with every other test green."""

import shutil
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
import royale_maps  # noqa: E402

STALE = "royale_maps.inc is not what the .toml files say: run tools/royale_maps.py"


def built_in():
    """the .inc as the tool wrote it (its own encoding, the line endings of a checkout aside)"""
    return royale_maps.OUTPUT.read_text(encoding="utf-8")


def test_the_game_has_the_files():
    assert royale_maps.generated() == built_in(), STALE


def test_each_mode_has_its_island():
    """(a folder moved would leave the table empty on both sides, and the two still the same)"""
    for table, configs in royale_maps.CONFIGS:
        assert (configs / "b30.toml").exists(), f"{table}: no b30.toml in {configs}"


# a file changed and the .inc not made again: each must be seen
@pytest.mark.parametrize("folder,before,after", [
    ("glassed", "gulag_closes_at_surge = 3", "gulag_closes_at_surge = 2"),
    ("glassed", "[gulag]", "[gulag] # moved"),
    ("royale", "[gulag]", "[gulag] # moved"),
])
def test_a_changed_file_is_seen(tmp_path, monkeypatch, folder, before, after):
    configs = []
    for table, source in royale_maps.CONFIGS:
        copy = tmp_path / source.name
        shutil.copytree(source, copy)
        configs.append((table, copy))
        if source.name == folder:
            text = (copy / "b30.toml").read_text(encoding="utf-8")
            assert before in text, f"{folder}/b30.toml no longer has {before!r}"
            (copy / "b30.toml").write_text(text.replace(before, after, 1), encoding="utf-8")
    monkeypatch.setattr(royale_maps, "CONFIGS", configs)
    assert royale_maps.generated() != built_in(), f"{folder}: {after!r} went unseen"


def test_a_stale_copy_is_seen():
    """... and a line of the .inc changed by hand"""
    text = built_in()
    stale = text.replace("gulag_closes_at_surge = 3", "gulag_closes_at_surge = 2", 1)
    assert stale != text and royale_maps.generated() != stale
