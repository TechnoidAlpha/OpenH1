"""tools/rt2_bench_remake.py's player_config: a remake carries the recording's config.toml whole."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench_remake  # noqa: E402

CONFIG = """[display]
temporal_aa = "dlss"
shield_glow_intensity = "light_show"
shield_color = "default"
"""


def test_the_source_config_toml_is_carried_whole():
    # (settings naming the player's config as a data file and a HALO_* variable: neither is read)
    meta = {"settings": ["HALO_DEMO_STOP=439.80", "@data/report-settings.toml=[display]\\nfov = 100.0",
                         "HALO_ANISOTROPIC_FILTERING=4"]}
    assert rt2_bench_remake.player_config(meta, lambda: CONFIG, "x") == CONFIG.splitlines()
    assert rt2_bench_remake.player_config({"config": ["[display]", "fov = 90.0"]}, lambda: CONFIG, "x") == \
        ["[display]", "fov = 90.0"]


def test_no_config_toml_refuses_rather_than_rebuilding_from_the_environment():
    meta = {"settings": ["HALO_ANISOTROPIC_FILTERING=4", "HALO_TEMPORAL_AA=dlss"]}
    with pytest.raises(SystemExit):
        rt2_bench_remake.player_config(meta, lambda: "", "x")
    with pytest.raises(SystemExit):
        rt2_bench_remake.player_config(meta, lambda: "[display]\n", "x")
