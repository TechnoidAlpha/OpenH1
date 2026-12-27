"""Nothing of a Royale match is left for the next game (port/linux/game/royale.c's royale_reset), and Royale's hooks
in the game's code act in Royale alone: every lane core starts has a reset that royale_reset calls; the game engine
calls it as every game starts and ends, of any game type; the beam's render and the campaign level's map mode
(no AI, scripts or BSP switches) ask for Royale, and the sealed doors' glow for the map mode (where their line is
told)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402

def sources():
    game = Path(__file__).resolve().parents[3] / "port/linux/game"
    names = {path.name for path in game.glob("royale*.c")} | {"bots_royale.c"}
    files = {name: read(f"port/linux/game/{name}") for name in sorted(names)}
    files["game_engine.c"] = read("source/game/game_engine.c")
    return files


def problems(files):
    """What lets a match's state leak, or a Royale hook act in another game type: [] if nothing."""
    found = []
    royale = files["royale.c"]
    started = re.findall(r"royale_(\w+)_start\(config\);", function(royale, "royale_start_lanes"))
    reset = function(royale, "royale_reset")
    for lane in started:
        if f"royale_{lane}_reset();" not in reset:
            found.append(f"royale_reset does not reset the {lane} lane")
        # (a lane with a start of its own, so a state of its own: its own reset)
        own = [text for name, text in files.items() if name != "royale_lanes_stub.c"]
        if any(re.search(rf"void royale_{lane}_start\(\s*struct royale_map_config", text) for text in own) and \
                not any(re.search(rf"void royale_{lane}_reset\(\s*void\)\s*\{{", text) for text in own):
            found.append(f"the {lane} lane has no reset of its own")
    for part in ("glassed_ai", "glassed_screen", "glassed_map", "pool_watch", "glassed_events"):
        if f"\t{part}_reset();" not in reset:
            found.append(f"royale_reset does not reset {part}")
    # (the beacon tone's raised reach, given back before the sounds are forgotten)
    if "royale_audio_call_give_back();" not in function(files["royale_audio.c"], "royale_audio_reset"):
        found.append("royale_audio_reset keeps the tone's reach raised")
    engine = files["game_engine.c"]
    for name in ("game_engine_initialize_for_new_map", "game_engine_dispose_from_old_map"):
        if "royale_reset();" not in function(engine, name):
            found.append(f"{name} does not call royale_reset")
    if "royale_active()" not in function(files["royale_beam.c"], "royale_beam_render"):
        found.append("royale_beam_render draws outside Royale")
    if "royale_active()" not in function(files["royale_map.c"], "royale_map_mode"):
        found.append("royale_map_mode holds in every game type")
    if "royale_map_mode()" not in function(files["royale_beam.c"], "royale_beam_render_doors"):
        found.append("the sealed doors' glow draws off the map mode, where no line is told")
    beam_reset = function(files["royale_beam.c"], "royale_beam_reset")
    for field in ("play_start", "contrail", "hum", "damage"):
        if f"royale_beam.{field} = NONE;" not in beam_reset:
            found.append(f"royale_beam_reset leaves {field}")
    if "csmemset(&royale_beam_fire, 0, sizeof(royale_beam_fire));" not in beam_reset:
        found.append("royale_beam_reset leaves the fire's table")
    if "csmemset(royale_beam_burns, 0, sizeof(royale_beam_burns));" not in beam_reset:
        found.append("royale_beam_reset leaves the players' time in the fire")
    return found


def test_nothing_leaks():
    assert problems(sources()) == []


# a fault, and the file it is in: each must be seen
NEGATIVE_CONTROLS = {
    "beam-not-reset": ("royale.c", "\troyale_beam_reset();\n", ""),
    "glassed-ai-not-reset": ("royale.c", "\tglassed_ai_reset();\n", ""),
    "glassed-screen-not-reset": ("royale.c", "\tglassed_screen_reset();\n", ""),
    "glassed-map-not-reset": ("royale.c", "\tglassed_map_reset();\n", ""),
    "pool-watch-not-reset": ("royale.c", "\tpool_watch_reset();\n", ""),
    "glassed-events-not-reset": ("royale.c", "\tglassed_events_reset();\n", ""),
    "tone-not-given-back": ("royale_audio.c", "\troyale_audio_call_give_back();\n\t/* (the map's sounds are let go",
                            "\t/* (the map's sounds are let go"),
    "no-reset-at-end": ("game_engine.c", "\troyale_map_restore();\n\troyale_reset();\n", "\troyale_map_restore();\n"),
    "beam-render-ungated": ("royale_beam.c", "\tif (!royale_active())\n\t\treturn;\n\troyale_beam_render_fire();",
                            "\troyale_beam_render_fire();"),
    "map-mode-any-game": ("royale_map.c", "_scenario_type_solo && royale_active();",
                          "_scenario_type_solo && game_engine_running();"),
    "contrail-kept": ("royale_beam.c", "\troyale_beam.contrail = NONE;\n", ""),
    "door-glow-any-map": ("royale_beam.c", "if (!royale_active() || !royale_map_mode() || !config",
                          "if (!royale_active() || !config"),
    "reset-keeps-heat": ("royale_beam.c", "sizeof(royale_beam_burns));\n\troyale_beam.play_start = NONE;\n"
                         "\troyale_beam.contrail", "sizeof(royale_beam_burns[0]));\n\troyale_beam.play_start = NONE;\n"
                         "\troyale_beam.contrail"),
    "reset-keeps-the-table": ("royale_beam.c", "sizeof(royale_beam_fire));\n\tcsmemset(royale_beam_burns, 0, "
                              "sizeof(royale_beam_burns));\n\troyale_beam.play_start = NONE;\n\troyale_beam.contrail",
                              "sizeof(royale_beam_fire.on));\n\tcsmemset(royale_beam_burns, 0, "
                              "sizeof(royale_beam_burns));\n\troyale_beam.play_start = NONE;\n\troyale_beam.contrail"),
    "loot-reset-missing": ("royale_loot.c", "void royale_loot_reset(", "void royale_loot_forget("),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    name, before, after = NEGATIVE_CONTROLS[control]
    files = sources()
    files[name] = mutated(files[name], before, after)
    assert problems(files), f"a fault ({control}) went unseen"
