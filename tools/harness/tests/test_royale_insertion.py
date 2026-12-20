"""Royale's insertion (port/linux/game/royale_insertion.c): the Pelicans' paths from seeded random directions across
the play area, their jump windows (and a Pelican over the play area, as a client tells one), air control in the free fall, the landing rule, and the redeploy's safe area."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run

CASES = ['crosses', 'seeded', 'point', 'window', 'air', 'landed', 'landed-ground', 'steady', 'safe', 'ring-spot',
         'ring-spot-steady', 'spot-steady', 'ride-path', 'ride-window', 'over']
FUNCTIONS = ['path_length', 'line_box2d', 'royale_insertion_path_draw', 'royale_insertion_path_speed',
             'royale_insertion_path_point', 'royale_insertion_path_window', 'royale_insertion_air_control',
             'royale_insertion_landed', 'royale_insertion_landed_on_ground', 'royale_insertion_steady_ticks',
             'royale_insertion_steady', 'royale_insertion_safe_area',
             'royale_insertion_redeploy_point', 'royale_insertion_ring_spot', 'royale_insertion_ring_spot_steady',
             'royale_insertion_spot_steady', 'royale_insertion_ride_path', 'royale_insertion_ride_window',
             'royale_insertion_over_play_area']
CONTROLS = [
    # (no margin: the Pelicans start over the island)
    ('line_box2d(cx, cy, dx, dy, bounds, ROYALE_INSERTION_PATH_MARGIN, &t0, &t1)',
     'line_box2d(cx, cy, dx, dy, bounds, 0.0f, &t0, &t1)', 'crosses'),
    # (no acceleration limit: steering snaps)
    ('if (change > step)', 'if (0)', 'air'),
    # (steering with no throttle brakes the jump's carry)
    ('\tif (throttle <= 0.0f)\n\t\treturn;\n', '', 'air'),
    # (no settling: a brush of a ledge on the way down ends the fall and its immunity)
    ('return ticks_falling > ROYALE_INSERTION_LANDING_GRACE_TICKS && ground_ticks >= ROYALE_INSERTION_SETTLE_TICKS;',
     'return ticks_falling > ROYALE_INSERTION_LANDING_GRACE_TICKS && ground_ticks > 0;', 'landed'),
    # (Glassed's: a settled stand on a canopy taken for the ground)
    ('(on_structure || ground_ticks >= ROYALE_INSERTION_PERCHED_TICKS ||', '(TRUE ||', 'landed-ground'),
    # (Glassed's: no way off a canopy that is never left: falling, and immune, for good)
    ('(on_structure || ground_ticks >= ROYALE_INSERTION_PERCHED_TICKS ||\n\t\tticks_falling >= ROYALE_INSERTION_FALL_LIMIT_TICKS)',
     '(on_structure)', 'landed-ground'),
    # (Glassed's: a slide down a slope taken for standing)
    ('if (airborne || fabsf(z - *steady_z) > ROYALE_INSERTION_STEADY_HEIGHT)', 'if (airborne)', 'steady'),
    # (Glassed's: no limit, immune for good on a long slope)
    (' ||\n\t\tticks_landed >= (airborne ? ROYALE_INSERTION_STEADY_AIR_LIMIT_TICKS : ROYALE_INSERTION_STEADY_LIMIT_TICKS)',
     '', 'steady'),
    # (Glassed's: the limit reached in the middle of a drop)
    ('(airborne ? ROYALE_INSERTION_STEADY_AIR_LIMIT_TICKS : ROYALE_INSERTION_STEADY_LIMIT_TICKS)',
     'ROYALE_INSERTION_STEADY_LIMIT_TICKS', 'steady'),
    # (the beam's side read backwards: redeploys into the glass)
    ('case ROYALE_SIDE_NORTH: safe->maximum.y = bounds->maximum.y - size_y * fraction;',
     'case ROYALE_SIDE_NORTH: safe->minimum.y = bounds->minimum.y + size_y * fraction;', 'safe'),
    # (a ring's redeploy: a drawn spot taken behind the fire)
    ('if (margins[spot] >= ROYALE_INSERTION_REDEPLOY_MARGIN)', 'if (spot >= 0)', 'ring-spot'),
    # (none drawn ahead: the spot nearest the fire taken, not the farthest ahead)
    ('if (margins[index] > margins[best])', 'if (margins[index] < margins[best])', 'ring-spot'),
    # (Glassed's redeploy: a drawn spot beside a drop taken)
    ('if (steady[spot] && margins[spot] >= ROYALE_INSERTION_REDEPLOY_MARGIN)',
     'if (margins[spot] >= ROYALE_INSERTION_REDEPLOY_MARGIN)', 'ring-spot-steady'),
    # (Glassed's redeploy: with none drawn, a steady spot behind the fire taken over the old choice)
    ('if (steady[index] && margins[index] >= ROYALE_INSERTION_REDEPLOY_MARGIN &&',
     'if (steady[index] &&', 'ring-spot-steady'),
    # (Glassed's redeploy: the drop measured the wrong way, a rise taken for a ledge)
    ('if (!(around[index] >= ground - ROYALE_INSERTION_STEADY_DROP))',
     'if (!(around[index] <= ground + ROYALE_INSERTION_STEADY_DROP))', 'spot-steady'),
    # (Glassed's redeploy: no ground beside a spot taken for flat ground)
    ('if (!(around[index] >= ground - ROYALE_INSERTION_STEADY_DROP))',
     'if (around[index] > -REAL_MAX && around[index] < ground - ROYALE_INSERTION_STEADY_DROP)', 'spot-steady'),
    # (Glassed's ride back: in from the farthest side, not the nearest)
    ('if (edge[index] < edge[side])', 'if (edge[index] > edge[side])', 'ride-path'),
    # (Glassed's ride back: no margin, the Pelican made over the island)
    ('path->start.x = bounds->minimum.x - ROYALE_INSERTION_PATH_MARGIN;', 'path->start.x = bounds->minimum.x;',
     'ride-path'),
    # (Glassed's ride back: the path through the island's middle, not over the spot)
    ('\tpath->start.x = path->end.x = x;\n',
     '\tpath->start.x = path->end.x = 0.5f * (bounds->minimum.x + bounds->maximum.x);\n', 'ride-path'),
    # (Glassed's ride back: a rider who does nothing put out at the far edge, not over the spot)
    ('\tif (past < *leave_ticks)\n\t\t*leave_ticks = past;\n', '', 'ride-window'),
    # (Glassed's ride back: the window open from the path's start, out over the sea)
    ('\tif (past < *leave_ticks)\n', '\t*enter_ticks = 0;\n\tif (past < *leave_ticks)\n', 'ride-window'),
    # (PRESS JUMP said out over the sea, before a jump does anything)
    ('return position->x >= bounds->minimum.x - ROYALE_INSERTION_EDGE_SLACK &&',
     'return position->x >= bounds->minimum.x - 20.0f &&', 'over'),
    # (never said on one half of the island)
    ('position->y <= bounds->maximum.y + ROYALE_INSERTION_EDGE_SLACK;', 'position->y <= 0.0f;', 'over'),
    # (the jump window past the island's edge)
    ('*leave_ticks = (long)floorf(t1 / per_tick);', '*leave_ticks = (long)floorf(t1 / per_tick) + 10;', 'window'),
]


def generated(fault=None):
    royale = read('port/linux/game/royale.h')
    header = read('port/linux/game/royale_insertion.h')
    config = '\n'.join([
        re.search(r'enum royale_side\n\{.*?\};', royale, re.S).group(0),
        re.search(r'struct royale_bounds\n\{.*?\};', royale, re.S).group(0),
        re.search(r'struct royale_flight_path\n\{.*?\};', royale, re.S).group(0),
        re.search(r'enum\n\{\n\t/\* the Pelicans\' passengers.*?\};', header, re.S).group(0),
        ''.join(re.findall(r'^#define ROYALE_INSERTION_\w+ .*\n', header, re.M)),
    ]) + '\n'
    source = read('port/linux/game/royale_insertion.c')
    code = '\n'.join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (('config.inc', config), ('under_test.inc', code))


@pytest.mark.parametrize('case', CASES)
def test_case(case):
    status, output = run(build('royale_insertion', generated()), case)
    assert status == 0, output


@pytest.mark.parametrize('before,after,case', CONTROLS)
def test_negative_control(before, after, case):
    status, output = run(build('royale_insertion', generated((before, after))), case)
    assert status == CHECK_FAILED, output
