"""A network co-op host's measure of how far along each player is (players.c's players_coop_progress), which a team
wipe regroups by, and its round trip through a demo's G record as a later part (demo.c's demo_later_parts_held): a
demo recorded before it still plays."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run, structure

CASES = ['held_all', 'held_before_progress', 'held_none', 'held_other', 'ahead', 'unknown', 'round_trip']
# (faults, and the case that must catch each)
CONTROLS = [
    # (a demo recorded before the measure refused: only the whole later parts or none, as before)
    ('size -= (unsigned long)part_size;', 'size = 0;', 'held_before_progress'),
    # (a volume found again made the newest: going back counts as ahead)
    ('if (!progress->volume_found[trigger_volume_index])\n\t\tprogress->volume_found[trigger_volume_index] = now;',
     'progress->volume_found[trigger_volume_index] = now;', 'ahead'),
    # (the volume alone, not the BSP first)
    ('if (bsp_found_a != bsp_found_b)\n\t\treturn bsp_found_a > bsp_found_b;\n', '', 'ahead'),
    # (a player found nowhere ahead of one found)
    ('if (volume_a == NONE || bsp_a == NONE)\n\t\treturn FALSE;', 'if (volume_a == NONE && volume_b != NONE)\n\t\treturn TRUE;',
     'unknown'),
    # (the checkpoint's copy left out of the part)
    ('*size = sizeof(players_coop_progress);', '*size = sizeof(players_coop_progress.now);', 'round_trip'),
]


def generated(fault=None):
    players = read('source/game/players.c')
    config = '\n'.join([
        enum_with(read('source/game/game.h'), '_game_connection_local = 0'),
        f"#define MAXIMUM_TRIGGER_VOLUMES_PER_SCENARIO {constant(read('source/scenario/scenario.h'), 'MAXIMUM_TRIGGER_VOLUMES_PER_SCENARIO')}",
        "#define NETWORK_GAME_MAXIMUM_PLAYER_COUNT 16",
        f"#define COOP_PROGRESS_BSPS {constant(players, 'COOP_PROGRESS_BSPS')}",
        structure(players, 'players_coop_progress'),
        # (players.c's two of them: now and at the last checkpoint)
        players[players.index('static struct\n{\n\tstruct players_coop_progress now;'):
                players.index('} players_coop_progress;') + len('} players_coop_progress;')],
    ]) + '\n'
    demo = read('port/linux/game/demo.c')
    code = '\n'.join([
        function(players, 'players_coop_progress_reset'),
        function(players, 'players_coop_note_volume'),
        function(players, 'players_coop_progress_ahead'),
        function(players, 'players_coop_progress_forget'),
        function(players, 'players_coop_progress_port_demo_state'),
        function(demo, 'demo_outside_later_part'),
        function(demo, 'demo_later_parts_held'),
    ])
    if fault:
        code = mutated(code, *fault)
    return (('config.inc', config), ('under_test.inc', code))


@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('coop_progress', generated()), case)
    assert status == 0, output


@pytest.mark.parametrize('before,after,case', CONTROLS)
def test_negative_control(before, after, case):
    status, output = run(build('coop_progress', generated((before, after))), case)
    assert status == CHECK_FAILED, output
