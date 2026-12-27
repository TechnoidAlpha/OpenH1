"""Glassed's calls in the game's own code, where the rules' tests (test_glassed_ai_rules.py and the screen's) cannot see:
the Marines' fight asks the drop's clock and not the players, the host works out each tick whether a person is near and
tells each side again, and a hit on the two groups is asked whether it is held before its share is taken. The prize's
line asks whether the prize is marked, not whether the Hunters fell, and the map's log names its marker. The beacon
tone's reach is raised only in a Glassed game, and put back in the start and the reset; the tone is started by the
rule that keeps one sound to a call, and each tick ends the tones whose calls have stopped."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402

AI = "port/linux/game/glassed_ai.c"
SCREEN = "port/linux/game/glassed_screen.c"
AUDIO = "port/linux/game/royale_audio.c"
ROYALE = "port/linux/game/royale.c"
FILES = (AI, SCREEN, AUDIO, ROYALE)

# what must be there, each once and in this order: the file, the function, the lines, and what is wrong without them
ORDERS = [
    (ROYALE, "royale_start_lanes", ("pool_watch_start();", "royale_events_start();"),
     "the pool watch or the match log is not started"),
    (ROYALE, "royale_update", ("glassed_screen_tick();",
                               "pool_watch_tick(royale.rules.match_time, royale.rules.play_start);"),
     "the pools are not counted after the tick's work"),
    (ROYALE, "royale_log_results", ("pool_watch_end();",), "the pools' last lines are not written"),
    (AI, "glassed_ai_fight_start", ("glassed_ai_marines_drop_start(royale_phase() == ROYALE_PHASE_INSERTION, "
                                    "royale_phase_time(),", "glassed_ai.fight = TRUE;", "glassed_ai_fight_tell();"),
     "the fight does not start by the drop's clock"),
    (AI, "glassed_ai_fight_near", ("any_people |= !player->quit_out_of_game && !bots_player_is_bot(",
                                   "person = !bots_player_is_bot(", "glassed_ai_marines_near(TRUE, person, any_people,",
                                   "glassed_ai.near_time = royale_match_time();"),
     "who is near the fight is not asked of the people"),
    (AI, "glassed_ai_covenant_tick", ("glassed_ai_fight_start(second);", "glassed_ai_fight_near(second);",
                                      "glassed_ai_fight_end(second);", "glassed_ai_marines_retell(",
                                      "glassed_ai_fight_tell();"),
     "nothing looks who is near, or tells a quiet side again"),
    (AI, "glassed_ai_damage", ("object_index = object->object.parent_object_index;",
                               "group = glassed_ai_unit_group(object_index);", "held = glassed_ai_marines_hit_held(",
                               "glassed_ai.marines_config->ai_damage, held);", "*damage *= share;",
                               "glassed_ai.side_hits[side]++;"),
     "a held hit is not asked for before its share"),
    (AI, "glassed_ai_prize_mark", ("glassed_ai_prize_place(&place);",
                                   "glassed_ai_prize_line_due(royale_match_time(), glassed_ai.prize_since, marked,",
                                   "THE HUNTERS' PRIZE IS ON THE GROUND"),
     "the prize's line does not ask the prize"),
    (SCREEN, "glassed_screen_log_model", ('{ "you", "squad", "beacon", "gulag", "pod", "hunter", "prize" };',),
     "a marker's kind has no name in the log"),
    (SCREEN, "glassed_screen_calls_tick", ("glassed_screen_call_step(",
                                           "royale_audio_beacon_tone(due.tone_beacon[index], &position);",
                                           "glassed_screen_call_told(", "A SQUAD IS CALLING A PELICAN"),
     "a call's tone or line is not asked of the rules"),
    (AUDIO, "royale_audio_start", ("royale_audio_call_give_back();", "csmemset(&royale_audio, 0",
                                   "if (royale_glassed())\n\t\troyale_audio_call_take();"),
     "the tone's reach is not raised in a Glassed game alone, or not put back first"),
    (AUDIO, "royale_audio_reset", ("royale_audio_call_give_back();", "csmemset(&royale_audio, 0"),
     "the tone's reach is not put back at the reset"),
    (AUDIO, "royale_audio_beacon_tone", ("if (royale_audio_call_tone_step(tone, now, TRUE, tone->ringing && "
                                         "sound_try_and_get(tone->sound)) !=\n\t\t_royale_audio_call_tone_start)",
                                         "tone->sound = unattached_impulse_sound_new("),
     "a tone's sound is started without asking whether one is going"),
    (AUDIO, "royale_audio_call_tick", ("if (royale_audio_call_tone_step(tone, now, FALSE, tone->ringing && "
                                       "sound_try_and_get(tone->sound)) ==\n\t\t\t_royale_audio_call_tone_stop)",
                                       "sound_stop_impulse(tone->sound);"),
     "a tone whose call has stopped is not ended"),
    (AUDIO, "royale_audio_tick", ("if (!royale_audio.started || !royale_active())", "royale_audio_call_tick();"),
     "the tones are not looked at each tick"),
    (AUDIO, "royale_audio_stop_all", ("sound_stop_impulse(royale_audio.call_tones[beacon].sound);",),
     "a tone still going is not ended with the game's other sounds"),
]


def bare(source):
    """the code without its comments (a call left in one is no call)"""
    return re.sub(r"/\*.*?\*/", "", source, flags=re.S)


def problems(files):
    """what a slip has undone: [] if nothing"""
    found = []
    for path, inside, lines, wrong in ORDERS:
        text = bare(function(files[path], inside))
        places = [text.find(line) for line in lines]
        once = all(text.count(line) == 1 for line in lines)
        if not once or places != sorted(places):
            found.append(f"{path}, {inside}: {wrong}")
    return found


def sources():
    return {path: read(path) for path in FILES}


def test_every_line_is_in_its_place():
    assert problems(sources()) == []


# a fault, the file it is in, and the words of the one problem it must be seen as
NEGATIVE_CONTROLS = {
    "pools-unstarted": (ROYALE, "\tpool_watch_start();\n", "", "is not started"),
    "events-unstarted": (ROYALE, "\troyale_events_start();\n}", "}", "is not started"),
    "pools-uncounted": (ROYALE, "\tpool_watch_tick(royale.rules.match_time, royale.rules.play_start);\n", "",
                        "after the tick's work"),
    "pools-unended": (ROYALE, "\tpool_watch_end();\n", "", "last lines"),
    "start-by-players": (AI, "if (!glassed_ai_marines_drop_start(", "if (!glassed_ai_marines_near(", "drop's clock"),
    "people-not-weighed": (AI, "glassed_ai_marines_near(TRUE, person, any_people,",
                           "glassed_ai_marines_near(TRUE, person, FALSE,", "asked of the people"),
    "bots-as-people": (AI, "person = !bots_player_is_bot(iterator.datum_index);", "person = TRUE;", "asked of the people"),
    "near-never-asked": (AI, "\t\t\tif (glassed_ai.fight)\n\t\t\t\tglassed_ai_fight_near(second);\n", "",
                         "nothing looks who is near"),
    "held-not-passed": (AI, "glassed_ai.marines_config->ai_damage, held);",
                        "glassed_ai.marines_config->ai_damage, FALSE);", "held hit"),
    "hit-on-what-is-held": (AI, "object_index = object->object.parent_object_index;", "break;", "held hit"),
    "line-by-the-fall": (AI, "glassed_ai_prize_line_due(royale_match_time(), glassed_ai.prize_since, marked,",
                         "glassed_ai_prize_line_due(royale_match_time(), glassed_ai.prize_since, glassed_ai.boss_down,",
                         "does not ask the prize"),
    "tone-unasked": (SCREEN, "royale_audio_beacon_tone(due.tone_beacon[index], &position);", ";", "tone or line"),
    "tone-every-pulse": (AUDIO, "if (royale_audio_call_tone_step(tone, now, TRUE, tone->ringing && "
                         "sound_try_and_get(tone->sound)) !=\n\t\t_royale_audio_call_tone_start)", "if (FALSE)",
                         "whether one is going"),
    "tone-never-ended": (AUDIO, "\t\t\tsound_stop_impulse(tone->sound);\n", "", "is not ended"),
    "tones-unwatched": (AUDIO, "\troyale_audio_call_tick();\n\tphase = royale_phase();", "\tphase = royale_phase();",
                        "each tick"),
    "tone-left-at-the-start": (AUDIO, "\t\t\tsound_stop_impulse(royale_audio.call_tones[beacon].sound);\n", "",
                               "other sounds"),
    "reach-in-royale": (AUDIO, "if (royale_glassed())\n\t\troyale_audio_call_take();", "royale_audio_call_take();",
                        "Glassed game alone"),
    "reach-kept-at-start": (AUDIO, "royale_audio_call_give_back();\n\tcsmemset(&royale_audio, 0, sizeof(royale_audio));"
                            "\n\tfor", "csmemset(&royale_audio, 0, sizeof(royale_audio));\n\tfor", "Glassed game alone"),
    "prize-unnamed": (SCREEN, '"hunter", "prize" };', '"hunter" };', "no name in the log"),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    path, before, after, message = NEGATIVE_CONTROLS[control]
    files = sources()
    files[path] = mutated(files[path], before, after)
    found = problems(files)
    assert len(found) == 1 and message in found[0], f"a fault ({control}) went unseen, or was seen as another: {found}"
