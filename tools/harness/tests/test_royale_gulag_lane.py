"""The game's side of Royale's gulag (port/linux/game/royale_gulag.c): a client knows each one's squad in the host's
line, which does not send them, so every machine agrees who can fight whom; and the host's line stands still once a
Glassed round is decided, so no one is spawned behind the results."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["client-squads", "died-squads", "results-still", "results-royale", "play-default", "results-leave",
         "client-next", "royale-no-waits", "client-wait", "told", "tick-hands"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # the wait rule not handed the surges started, or that the gulag has closed
    "surges-unhanded": (("royale_beam_surges_started(), closed, &longest,", "0, closed, &longest,"), "tick-hands",
                        "with two surges started"),
    "closing-unhanded": (("royale_beam_surges_started(), closed, &longest,", "royale_beam_surges_started(), FALSE, &longest,"),
                         "tick-hands", "with the gulag closed"),
    # the squads left as the network's read has them, none given: the host alone knows
    "client-squads-unnoted": (("\tfor (index = 0; index < royale_gulag.queue.waiting_count; index++)\n"
                               "\t\troyale_gulag_note_squad(royale_gulag.queue.waiting[index]);\n", "\n"), "client-squads",
                              "a client has a squadmate as the first one's opponent"),
    "client-next-unnoted": (("\tfor (index = 0; index < royale_gulag.queue.waiting_count; index++)\n"
                             "\t\troyale_gulag_note_squad(royale_gulag.queue.waiting[index]);\n", "\n"), "client-next",
                            "a client's plan is not the host's"),
    # the waits read and left
    "waits-not-taken": (("royale_gulag.waits = royale_gulag.received_waits;", ";"), "client-wait",
                        "a client shows"),
    # Royale's line given Glassed's clocks
    "royale-clocked": (("royale_glassed() ? &clocks : NULL, &event);", "&clocks, &event);"), "royale-no-waits",
                       "Royale's line clocked"),
    # Royale's line given squads, whose line has none
    "royale-squads-noted": (("if (royale_glassed() && VALID_INDEX(DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)",
                             "if (VALID_INDEX(DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)"), "client-squads",
                            "Royale's line given squads"),
    # the line's clock runs on behind the results
    "results-run-on": (("if (!royale_glassed() || royale_phase() != ROYALE_PHASE_RESULTS)", "if (1)"), "results-still",
                       "a unit asked for behind the results"),
    # Royale's line stopped too
    "royale-still": (("if (!royale_glassed() || royale_phase() != ROYALE_PHASE_RESULTS)",
                      "if (royale_phase() != ROYALE_PHASE_RESULTS)"), "results-royale", "Royale's win by default"),
    # the match log not told how one left, or which limit ended a wait
    "default-untold": (("glassed_events_gulag_how(slot, _glassed_events_how_alone, NONE);", ";"), "told",
                       "a default win during a fight"),
    "time-untold": (("glassed_events_gulag_how(second, _glassed_events_how_time, first);", ";"), "told", "time up"),
    "kill-untold": (("glassed_events_gulag_how(DATUM_INDEX_TO_ABSOLUTE_INDEX(winner), _glassed_events_how_kill,\n"
                     "\t\t\tDATUM_INDEX_TO_ABSOLUTE_INDEX(player_index));", ";"), "told", "a kill"),
    "quit-untold": (("glassed_events_gulag_how(DATUM_INDEX_TO_ABSOLUTE_INDEX(winner), _glassed_events_how_quit,\n"
                     "\t\t\t\t\tDATUM_INDEX_TO_ABSOLUTE_INDEX(player_index));", ";"), "told", "a quit"),
    "fight-untold": (("glassed_events_gulag_fight(royale_rules_now(), ", "(void)("), "told", "the fight"),
    "odd-untold": (("fights_before[royale_gulag_queue_place(&royale_gulag.queue, player_index)] == NONE);",
                    "FALSE);"), "told", "odd:"),
    "limit-always-long": ((": _royale_gulag_limit_empty;", ": _royale_gulag_limit_long;"), "told", "empty:"),
    "limit-closed-unsaid": (("clocks.closed = closed;", "clocks.closed = FALSE;"), "told", "closed:"),
    # the line stopped before the round is decided
    "endgame-still": (("if (!royale_glassed() || royale_phase() != ROYALE_PHASE_RESULTS)",
                       "if (!royale_glassed() || royale_phase() < ROYALE_PHASE_ENDGAME)"), "play-default",
                      "a win by default in the endgame"),
}


def between(source, start, end):
    """the text from one mark to the next"""
    at = source.index(start)
    return source[at:source.index(end, at)]


def generated(fault=None):
    royale = read("port/linux/game/royale.h")
    header = read("port/linux/game/royale_gulag.h")
    gulag = read("port/linux/game/royale_gulag.c")
    players = constant(royale + read("port/linux/include/halo_port_limits.h"), "ROYALE_MAXIMUM_PLAYERS")
    rules = "\n".join([
        f"#define ROYALE_MAXIMUM_PLAYERS {players}", *re.findall(r"^#define ROYALE_GULAG_\w+.*$", header, re.M),
        enum_with(royale, "ROYALE_PHASE_NONE = -1"), enum_with(royale, "ROYALE_PLAYER_NONE = -1"),
        enum_with(royale, "ROYALE_BEAM_LINE = 0"),
        enum_with(read("port/linux/game/royale_insertion.h"), "ROYALE_INSERTION_RIDE_GULAG = 0"),
        enum_with(header, "ROYALE_GULAG_EVENT_FIGHT"), structure(header, "royale_gulag_event"),
        enum_with(header, "_royale_gulag_limit_long = 0"),
        enum_with(read("port/linux/game/glassed_events.h"), "_glassed_events_how_kill = 0"),
        structure(header, "royale_gulag_queue"),
        structure(header, "royale_gulag_clocks"),
        structure(header, "royale_gulag_waits"), structure(royale, "royale_bounds"), structure(royale, "royale_gulag_arena")])
    code = "\n".join([
        between(gulag, "/* ---- the line and the arena", "boolean royale_gulag_spawn_point("),
        *(function(gulag, name) for name in ("royale_gulag_player_of_slot", "royale_gulag_write_network_state",
                                             "royale_gulag_read_network_state", "royale_gulag_write_waits",
                                             "royale_gulag_read_waits", "royale_gulag_take_network_state"))])
    return ("rules.inc", rules), ("generated.inc", mutated(code, *fault) if fault else code)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_gulag_lane", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_gulag_lane", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_gulag_lane with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, \
        f"royale_gulag_lane with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
