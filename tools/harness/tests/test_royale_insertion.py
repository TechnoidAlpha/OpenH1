"""Royale's insertion (port/linux/game/royale_insertion.c): the Pelicans' paths from seeded random directions across
the play area, their jump windows (and a Pelican over the play area, as a client tells one), air control in the free fall, the landing rule, and the redeploy's safe area.
Glassed's rides back: a second ride flying the same way as one that came in less than the gap before comes in behind it,
its path begun further out. Glassed's drop: whoever is still aboard is put out at the last point of the ride over dry,
steady land, on each of the island file's flights either way, and falls straight down."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure

CASES = ['crosses', 'seeded', 'point', 'window', 'air', 'landed', 'landed-ground', 'spent', 'hopper',
         'steady', 'safe', 'ring-spot',
         'ring-spot-steady', 'spot-steady', 'ride-path', 'ride-window', 'ride-start', 'over', 'spot-dry',
         'leave-over-land', 'put-out']
FUNCTIONS = ['path_length', 'line_box2d', 'royale_insertion_path_draw', 'royale_insertion_path_speed',
             'royale_insertion_path_point', 'royale_insertion_path_window', 'royale_insertion_air_control',
             'royale_insertion_landed', 'royale_insertion_landed_on_ground', 'royale_insertion_fall_spent',
             'royale_insertion_steady_ticks',
             'royale_insertion_steady', 'royale_insertion_safe_area',
             'royale_insertion_redeploy_point', 'royale_insertion_ring_spot', 'royale_insertion_ring_spot_steady',
             'royale_insertion_spot_steady', 'royale_insertion_ride_path', 'royale_insertion_ride_window',
             'royale_insertion_ride_start', 'royale_insertion_ride_lead', 'royale_insertion_over_play_area',
             'royale_insertion_spot_dry', 'insertion_ground_around', 'insertion_leave_over_land', 'insertion_put_out']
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
    # (no end past the limit for one who never settles: a hopper falling, and out of the fire's reach, for good)
    ('return !airborne && ticks_falling >= ROYALE_INSERTION_FALL_LIMIT_TICKS;', 'return FALSE;', 'hopper'),
    # (a fall over in the air)
    ('return !airborne && ticks_falling >= ROYALE_INSERTION_FALL_LIMIT_TICKS;',
     'return ticks_falling >= ROYALE_INSERTION_FALL_LIMIT_TICKS;', 'spent'),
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
    # (Glassed's ride back: two rides at one beacon flown inside each other, as before)
    ('\t\t\t\tstart = other_start[index] + ROYALE_INSERTION_RIDE_GAP_TICKS;\n\t\t\t\tmoved = TRUE;\n', '', 'ride-start'),
    # (a ride waited for only once it has begun: the one waiting behind it passed by a later call)
    ('start > other_start[index] - ROYALE_INSERTION_RIDE_GAP_TICKS &&', 'start >= other_start[index] &&', 'ride-start'),
    # (one pass only: a third ride let into the second's gap)
    ('moved && pass <= count;', 'moved && pass < 1;', 'ride-start'),
    # (every ride waited for, whichever way it flies)
    ('dx * dx + dy * dy < ROYALE_INSERTION_RIDE_APART * ROYALE_INSERTION_RIDE_APART &&', '', 'ride-start'),
    # (a ride waited for long after it came in)
    ('start < other_start[index] + ROYALE_INSERTION_RIDE_GAP_TICKS)', 'TRUE)', 'ride-start'),
    # (the lead not taken: the second Pelican made inside the first)
    ('\tpath->start.y -= direction.j * back;\n', '', 'ride-start'),
    # (the lead the wrong way: the second Pelican made ahead of the first, over the island)
    ('\tpath->start.y -= direction.j * back;\n', '\tpath->start.y += direction.j * back;\n', 'ride-start'),
    # (the jump window past the island's edge)
    ('*leave_ticks = (long)floorf(t1 / per_tick);', '*leave_ticks = (long)floorf(t1 / per_tick) + 10;', 'window'),
    # (Glassed's drop: the sea's bed, solid to a ray from above, taken for land)
    ('#define ROYALE_INSERTION_SEA_LEVEL 0.0f', '#define ROYALE_INSERTION_SEA_LEVEL (-REAL_MAX)', 'leave-over-land'),
    # (Glassed's drop: the first land of the ride, not the last)
    ('for (ticks = pelican->leave_ticks; ticks >= pelican->enter_ticks; ticks -= INSERTION_LAND_STEP_TICKS)',
     'for (ticks = pelican->enter_ticks; ticks <= pelican->leave_ticks; ticks += INSERTION_LAND_STEP_TICKS)',
     'leave-over-land'),
    # (Glassed's drop: land too narrow to be steady passed over for the sea)
    ('\t\tif (land_ticks == NONE && ground > ROYALE_INSERTION_SEA_LEVEL)\n\t\t\tland_ticks = ticks;\n', '',
     'leave-over-land'),
    # (Glassed's drop: the water's edge taken: the squad's outer seats over the sea)
    ('if (!(around[index] > ROYALE_INSERTION_SEA_LEVEL))', 'if (0)', 'spot-dry'),
    # (Glassed's drop: the Pelican's speed kept, which carries them out to sea)
    ('\t\tobject_get(unit_index)->object.translational_velocity.i = 0.0f;\n'
     '\t\tobject_get(unit_index)->object.translational_velocity.j = 0.0f;\n', '\t\t;\n', 'put-out'),
    # (Royale's riders let go straight down too)
    ('if (royale_glassed() && unit_index != NONE)', 'if (unit_index != NONE)', 'put-out'),
]


def flights():
    """the island file's flights: the start's x and y, the end's x and y, the speed"""
    text = read('port/assets/glassed/b30.toml')
    found = re.findall(r'^\[\[flight_path\]\]\s*?\nstart = \[([-\d.]+), ([-\d.]+), [-\d.]+\]\s*?\n'
                       r'end = \[([-\d.]+), ([-\d.]+), [-\d.]+\]\s*?\nspeed = ([-\d.]+)', text, re.M)
    assert len(found) == text.count('[[flight_path]]') > 0
    return 'static real const flights[][5] = {' + ', '.join('{ ' + ', '.join(f'{number}f' for number in flight) + ' }'
                                                           for flight in found) + ' };\n'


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
    config += '\n'.join([
        ''.join(re.findall(r'^#define INSERTION_(?:STEADY_DIRECTIONS|LAND_STEP_TICKS) .*\n', source, re.M)),
        structure(source, 'insertion_pelican'), flights()])
    code = '\n'.join(function(source, name) for name in FUNCTIONS)
    if fault and fault[0] in config:
        config = mutated(config, *fault)
    elif fault:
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


# the ride's use of the two rules (royale_insertion_ride): the other rides only, with their own lead counted (a third
# at once is otherwise put inside the second), and its path begun further out by the lead it was given
RIDE_CALLS = {
    'others only': 'if (other == index || !insertion.rides[other].used)',
    'their lead counted': 'other_start[others] = insertion.rides[other].pelican.start_tick + '
                          'insertion.rides[other].lead_ticks;',
    'the start asked': 'ride->lead_ticks = royale_insertion_ride_start(ride->pelican.start_tick, '
                       'ride->pelican.path.end.x,\n\t\t\tride->pelican.path.end.y, other_x, other_y, other_start, '
                       'others) - ride->pelican.start_tick;',
    'the path led': 'royale_insertion_ride_lead(&ride->pelican.path, ride->lead_ticks);',
}


@pytest.mark.parametrize('what', RIDE_CALLS)
def test_the_ride_asks_the_rules(what):
    text = function(read('port/linux/game/royale_insertion.c'), 'royale_insertion_ride')
    assert text.count(RIDE_CALLS[what]) == 1, f'{what}: royale_insertion_ride no longer has {RIDE_CALLS[what]!r} once'


FALL_SPENT = '''\t\tif (royale_insertion_fall_spent(state->falling_ticks, airborne))
\t\t\tlanded = TRUE;
'''


def spent_asked(text):
    """insertion_fall asks whether the fall is spent once, after the canopy's say and before it acts on a landing"""
    if text.count(FALL_SPENT) != 1:
        return False
    canopy = text.index('landed = royale_insertion_landed_on_ground(')
    return canopy < text.index(FALL_SPENT) < text.index('\t\tif (landed)\n')


def test_the_fall_asks_whether_it_is_spent():
    assert spent_asked(function(read('port/linux/game/royale_insertion.c'), 'insertion_fall'))


def test_the_fall_not_asking_is_seen():
    assert not spent_asked(mutated(function(read('port/linux/game/royale_insertion.c'), 'insertion_fall'), FALL_SPENT, ''))


# who is let go how (insertion_fly), and where the drop's point is found (insertion_board, Glassed's alone, before the
# window is told)
DROP_CALLS = {
    'the ride over: put out': ('insertion_fly', 'else if (ticks >= pelican->leave_ticks || pelican->done || '
                               'pelican->object_index == NONE)\n\t\t{\n\t\t\tinsertion_put_out(iterator.datum_index, pelican);'),
    'a jump keeps its carry': ('insertion_fly', '((jump_down && !state->jump_was_down) || state->jump_requested))\n\t\t{\n'
                               '\t\t\tinsertion_jump(iterator.datum_index, pelican);'),
    'a seat left keeps it too': ('insertion_fly', '/* (out by the action button, or the seat lost) */\n'
                                 '\t\t\tinsertion_jump(iterator.datum_index, pelican);'),
    'the point over land': ('insertion_board', 'if (royale_glassed())\n\t\t\tinsertion_leave_over_land(pelican);\n'),
}


@pytest.mark.parametrize('what', DROP_CALLS)
def test_the_drop_asks_the_rules(what):
    name, call = DROP_CALLS[what]
    text = function(read('port/linux/game/royale_insertion.c'), name)
    assert text.count(call) == 1, f'{what}: {name} no longer has {call!r} once'
