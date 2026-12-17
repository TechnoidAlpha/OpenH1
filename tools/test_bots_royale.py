"""The bots' Royale rules (port/linux/game/bots_royale_rules.c), apart from the game: the beam's margins and the way
in from behind it, the squads' jump points and landings, the free fall's steering, and what a bot puts first in play
(the beam before a fight, a revive only when calm, a Glassed beacon's call for a squadmate out after it, its squadmate,
the gulag), and the tally of who went out how (each player once, a Glassed player brought back and out again too). Each rule is checked with a case it must refuse beside
the one it must take; and the rules built with a planted fault (a fight put before the beam:
BOTS_ROYALE_RULES_MUTATION) must fail the checks, so that they are seen to catch one. Needs clang."""

import subprocess
from pathlib import Path

from mcc_test_support import compile_tool

ROOT = Path(__file__).resolve().parents[1]
RULES = ROOT / "port/linux/game/bots_royale_rules.c"

DRIVER = r'''
#include <math.h>
#include <stdio.h>
#include "bots_royale_rules.h"

static int failures;
#define CHECK(name, condition) do { if (!(condition)) { printf("FAIL %s\n", name); failures++; } \
	else printf("ok %s\n", name); } while (0)

static struct bots_royale_view calm(void)
{
	struct bots_royale_view view = { 0 };
	view.margin_now = BOTS_ROYALE_NO_BEAM;
	view.margin_target = BOTS_ROYALE_NO_BEAM;
	view.seconds_to_move = 1000.0f;
	view.mate_standing = 1;
	view.mate_distance = 5.0f;
	view.mate_margin_now = BOTS_ROYALE_NO_BEAM;
	view.seconds_since_enemy = 60.0f;
	return view;
}

int main(void)
{
	struct bots_royale_box box = { 0.0f, 0.0f, 100.0f, 200.0f };
	struct bots_royale_view view;
	float x, y, yaw, throttle, last;
	short rank, tries;

	/* the beam's margins: from each side, ahead positive, behind negative */
	CHECK("margin_west_ahead", fabsf(bots_royale_beam_margin(_bots_royale_side_west, 0.25f, &box, 50, 0) - 25) < 0.01f);
	CHECK("margin_west_behind", bots_royale_beam_margin(_bots_royale_side_west, 0.25f, &box, 10, 0) < 0);
	CHECK("margin_north_ahead", fabsf(bots_royale_beam_margin(_bots_royale_side_north, 0.5f, &box, 0, 50) - 50) < 0.01f);
	CHECK("margin_north_behind", bots_royale_beam_margin(_bots_royale_side_north, 0.5f, &box, 0, 150) < 0);
	CHECK("margin_east", fabsf(bots_royale_beam_margin(_bots_royale_side_east, 0.1f, &box, 80, 0) - 10) < 0.01f);
	CHECK("margin_south", fabsf(bots_royale_beam_margin(_bots_royale_side_south, 0.1f, &box, 0, 30) - 10) < 0.01f);
	CHECK("margin_no_beam", bots_royale_beam_margin(-1, 0.5f, &box, 0, 0) >= BOTS_ROYALE_NO_BEAM);

	/* the refuge: behind moves in to the margin; ahead stays */
	x = 10; y = 100;
	bots_royale_beam_refuge(_bots_royale_side_west, 0.25f, &box, 20, &x, &y);
	CHECK("refuge_moves_in", fabsf(x - 45) < 0.01f && fabsf(y - 100) < 0.01f);
	CHECK("refuge_is_safe", bots_royale_beam_margin(_bots_royale_side_west, 0.25f, &box, x, y) >= 20 - 0.01f);
	x = 70; y = 100;
	bots_royale_beam_refuge(_bots_royale_side_west, 0.25f, &box, 20, &x, &y);
	CHECK("refuge_ahead_stays", fabsf(x - 70) < 0.01f);
	x = 10; y = 100;
	bots_royale_beam_refuge(_bots_royale_side_west, 0.95f, &box, 20, &x, &y);
	CHECK("refuge_kept_in_box", x <= 100 && x >= 0);

	/* the ring (Glassed's beam), from a point off the box on each side and
	off a corner: a point's margin is its distance from the beam past the
	reach; the refuge goes straight away from the beam to the margin, on the
	land (here the box itself) */
	{
		static float const beams[5][2] = { { 50, 245 }, { 145, 100 }, { 50, -45 }, { -45, 100 }, { -30, -30 } };
		static float const cuts[4] = { 250, 150, -20, 80 };
		struct bots_royale_land land, cut;
		float reach_near, reach_far;
		short beam;
		int moved_away = 1, kept_in = 1, safe = 1, behind = 1;

		bots_royale_land_from_box(&box, 0, &land);

		CHECK("ring_margin_ahead", fabsf(bots_royale_ring_margin(50, -45, 60, 50, 35) - 20) < 0.01f);
		CHECK("ring_margin_behind", bots_royale_ring_margin(50, -45, 60, 50, 5) < 0);
		CHECK("ring_margin_corner", fabsf(bots_royale_ring_margin(-30, -30, 50, 10, 0) - 0) < 0.01f);
		for (beam = 0; beam < 5; beam++)
		{
			float bx = beams[beam][0], by = beams[beam][1];
			/* (a point 40 in from the box's edge nearest the beam, the reach past it) */
			float px = bx < 0 ? 40 : bx > 100 ? 60 : 50, py = by < 0 ? 40 : by > 200 ? 160 : 100;
			float reach = (float)sqrt((px - bx) * (px - bx) + (py - by) * (py - by)) + 10;
			float cross;

			if (bots_royale_ring_margin(bx, by, reach, px, py) >= 0)
				behind = 0;
			x = px; y = py;
			bots_royale_ring_refuge(bx, by, reach, &land, 20, &x, &y);
			if (bots_royale_ring_margin(bx, by, reach, x, y) < 20 - 0.01f)
				safe = 0;
			if (x < 4 - 0.01f || x > 96 + 0.01f || y < 4 - 0.01f || y > 196 + 0.01f)
				kept_in = 0;
			/* (on the line from the beam through the point, beyond it) */
			cross = (px - bx) * (y - by) - (py - by) * (x - bx);
			if (fabsf(cross) > 0.05f * reach || (x - px) * (px - bx) + (y - py) * (py - by) < 0)
				moved_away = 0;
		}
		CHECK("ring_point_behind", behind);
		CHECK("ring_refuge_safe", safe);
		CHECK("ring_refuge_in_box", kept_in);
		CHECK("ring_refuge_away_from_beam", moved_away);
		x = 50; y = 150;
		bots_royale_ring_refuge(50, -45, 60, &land, 20, &x, &y);
		CHECK("ring_refuge_ahead_stays", fabsf(x - 50) < 0.01f && fabsf(y - 150) < 0.01f);
		/* (no point of the box far enough: the furthest it has, never behind the box's corner) */
		x = 50; y = 100;
		bots_royale_ring_refuge(50, -45, 240, &land, 20, &x, &y);
		CHECK("ring_refuge_box_full", x >= 4 && x <= 96 && y >= 4 && y <= 196 &&
			bots_royale_ring_margin(50, -45, 240, x, y) >= bots_royale_ring_margin(50, -45, 240, 80, 180));
		/* (the straight way out leaves the land by its west edge, safe ground
		a few units up that edge: there, not the far corner) */
		x = 6; y = 60;
		bots_royale_ring_refuge(50, -45, 105, &land, 20, &x, &y);
		CHECK("ring_refuge_slides", x >= 4 - 0.01f && fabsf(x - 4) < 0.5f && fabsf(y - 71.2f) < 0.5f &&
			bots_royale_ring_margin(50, -45, 105, x, y) >= 20 - 0.01f);
		/* (a land with its corners cut: the refuge on it, never in the cut) */
		bots_royale_land_from_box(&box, cuts, &cut);
		x = 90; y = 190;
		bots_royale_ring_refuge(50, -45, 150, &cut, 20, &x, &y);
		CHECK("ring_refuge_on_cut_land", x + y <= 250 - 4 * 1.41421356f + 0.01f && x <= 96 + 0.01f && y <= 196 + 0.01f &&
			bots_royale_ring_margin(50, -45, 150, x, y) >= 20 - 0.01f);
		bots_royale_land_reach(&cut, 50, -45, &reach_near, &reach_far);
		CHECK("land_reach_cut", fabsf(reach_near - 45) < 0.01f && reach_far < (float)sqrt(50.0f * 50.0f + 245.0f * 245.0f) &&
			reach_far > 200);
	}
	/* a surge outruns a bot: far from where it lands, it goes in earlier than
	Royale's lead; near it, Royale's */
	CHECK("ring_lead_far", bots_royale_ring_move_in_seconds(80) > 50);
	CHECK("ring_lead_near", bots_royale_ring_move_in_seconds(10) == BOTS_ROYALE_MOVE_IN_SECONDS);

	/* the jump: squads in order along the path, within its middle, each in
	its own share whatever its random number */
	last = 0;
	for (rank = 0; rank < 8; rank++)
	{
		float low = bots_royale_jump_fraction(rank, 8, 0.0f), high = bots_royale_jump_fraction(rank, 8, 1.0f);
		if (low <= last || high < low || low < 0.1f || high > 0.9f)
			break;
		last = high;
	}
	CHECK("jump_spread", rank == 8);
	CHECK("jump_same_squad_same_point", bots_royale_jump_fraction(3, 8, 0.4f) == bots_royale_jump_fraction(3, 8, 0.4f));
	CHECK("jump_one_squad", bots_royale_jump_fraction(0, 1, 0.5f) > 0.4f && bots_royale_jump_fraction(0, 1, 0.5f) < 0.6f);

	/* the landing: beside the path, in the box */
	bots_royale_landing(0, 100, 100, 100, 0.5f, 1.0f, 30.0f, &box, &x, &y);
	CHECK("landing_beside_path", fabsf(x - 50) < 0.01f && fabsf(y - 130) < 0.01f);
	bots_royale_landing(0, 100, 100, 100, 0.5f, 0.0f, 30.0f, &box, &x, &y);
	CHECK("landing_on_path", fabsf(y - 100) < 0.01f);
	bots_royale_landing(0, 190, 100, 190, 0.5f, 1.0f, 40.0f, &box, &x, &y);
	CHECK("landing_in_box", y <= 200 - 4 + 0.01f);
	CHECK("chord_crosses", bots_royale_chord(&box, 50, 100, 1, 0, &x, &y, &yaw, &throttle) &&
		fabsf(x) < 0.01f && fabsf(y - 100) < 0.01f && fabsf(yaw - 100) < 0.01f && fabsf(throttle - 100) < 0.01f);
	CHECK("chord_from_outside", bots_royale_chord(&box, -50, 50, 1, 1, &x, &y, &yaw, &throttle) &&
		fabsf(x) < 0.01f && fabsf(y - 100) < 0.01f && fabsf(yaw - 100) < 0.01f && fabsf(throttle - 200) < 0.01f);
	CHECK("chord_misses", !bots_royale_chord(&box, -50, 50, 0, 1, &x, &y, &yaw, &throttle));
	CHECK("chord_still", !bots_royale_chord(&box, 50, 50, 0, 0, &x, &y, &yaw, &throttle));
	CHECK("jump_at_point", bots_royale_should_jump(0.5f, 0.4f, 1));
	CHECK("no_jump_before_point", !bots_royale_should_jump(0.3f, 0.4f, 1));
	CHECK("no_jump_off_island", !bots_royale_should_jump(0.5f, 0.4f, 0));
	CHECK("no_jump_before_island", !bots_royale_should_jump(-0.1f, 0.0f, 1));
	CHECK("jump_island_nearly_passed", bots_royale_should_jump(0.95f, 0.99f, 1));
	CHECK("progress", fabsf(bots_royale_path_progress(0, 0, 100, 0, 25, 7) - 0.25f) < 0.001f);

	/* the fall: towards the landing, easing off on it */
	bots_royale_fall_steer(0, 0, 0, 50, &yaw, &throttle);
	CHECK("fall_faces_landing", fabsf(yaw - 1.5707963f) < 0.001f && throttle == 1.0f);
	bots_royale_fall_steer(0, 0, 0.5f, 0, &yaw, &throttle);
	CHECK("fall_eases_off", throttle < 0.2f);

	/* play: nothing to do is bots.c's own play */
	view = calm();
	CHECK("calm_default", bots_royale_decide(&view) == _bots_royale_decide_default);
	/* behind the beam: out, even fighting */
	view = calm(); view.margin_now = 2; view.fighting = 1; view.seconds_since_enemy = 0;
	CHECK("flee_beam_while_fighting", bots_royale_decide(&view) == _bots_royale_decide_flee_beam);
	CHECK("flee_beam_in_fight", bots_royale_decision_in_fight(_bots_royale_decide_flee_beam));
	view = calm(); view.margin_now = 2;
	CHECK("flee_beam", bots_royale_decide(&view) == _bots_royale_decide_flee_beam);
	/* the front to move on to it soon: in; not yet for a while: stays */
	view = calm(); view.margin_now = 30; view.margin_target = 4; view.seconds_to_move = 10;
	CHECK("move_in_on_countdown", bots_royale_decide(&view) == _bots_royale_decide_move_in);
	view.seconds_to_move = 100;
	CHECK("no_move_in_long_before", bots_royale_decide(&view) == _bots_royale_decide_default);
	view.seconds_to_move = 100; view.beam_moving = 1;
	CHECK("move_in_while_moving", bots_royale_decide(&view) == _bots_royale_decide_move_in);
	view = calm(); view.margin_now = 30; view.margin_target = 4; view.seconds_to_move = 10; view.fighting = 1;
	CHECK("move_in_while_fighting", bots_royale_decide(&view) == _bots_royale_decide_move_in);
	/* a ring's surge: far from where it lands, in well before it; Royale's lead alone, not yet */
	view = calm(); view.margin_now = 30; view.margin_target = -60; view.seconds_to_move = 45;
	CHECK("no_move_in_royale_lead", bots_royale_decide(&view) == _bots_royale_decide_default);
	view.move_in_seconds = bots_royale_ring_move_in_seconds(72);
	CHECK("move_in_ring_lead", bots_royale_decide(&view) == _bots_royale_decide_move_in);
	/* revive: only calm, and not into the beam */
	view = calm(); view.mate_standing = 0; view.mate_downed = 1; view.mate_distance = 12;
	CHECK("revive_when_calm", bots_royale_decide(&view) == _bots_royale_decide_revive);
	view.fighting = 1;
	CHECK("no_revive_fighting", bots_royale_decide(&view) != _bots_royale_decide_revive);
	view.fighting = 0; view.seconds_since_enemy = 1;
	CHECK("no_revive_enemy_near", bots_royale_decide(&view) != _bots_royale_decide_revive);
	view.seconds_since_enemy = 60; view.mate_margin_now = -5;
	CHECK("no_revive_in_beam", bots_royale_decide(&view) != _bots_royale_decide_revive);
	CHECK("revive_not_in_fight", !bots_royale_decision_in_fight(_bots_royale_decide_revive));
	/* the beam before a revive */
	view = calm(); view.mate_standing = 0; view.mate_downed = 1; view.margin_now = 1;
	CHECK("beam_before_revive", bots_royale_decide(&view) == _bots_royale_decide_flee_beam);
	/* (Glassed's) a beacon's call for a squadmate out: only calm, at a lit
	beacon out of the beam, after the beam and a revive, before a regroup;
	never in Royale (its fields zero) */
	view = calm(); view.mate_standing = 0; view.mate_out = 1; view.beacon_lit = 1; view.beacon_margin_now = 40;
	CHECK("beacon_when_calm", bots_royale_decide(&view) == _bots_royale_decide_beacon);
	CHECK("beacon_not_in_fight", !bots_royale_decision_in_fight(_bots_royale_decide_beacon));
	view.fighting = 1;
	CHECK("no_beacon_fighting", bots_royale_decide(&view) != _bots_royale_decide_beacon);
	view.fighting = 0; view.seconds_since_enemy = 1;
	CHECK("no_beacon_enemy_near", bots_royale_decide(&view) != _bots_royale_decide_beacon);
	view.seconds_since_enemy = 60; view.beacon_margin_now = 2;
	CHECK("no_beacon_in_beam", bots_royale_decide(&view) != _bots_royale_decide_beacon);
	view.beacon_margin_now = 40; view.beacon_lit = 0;
	CHECK("no_beacon_dark", bots_royale_decide(&view) != _bots_royale_decide_beacon);
	view = calm(); view.mate_standing = 0; view.mate_out = 1; view.beacon_lit = 1; view.beacon_margin_now = 40;
	view.margin_now = 1;
	CHECK("beam_before_beacon", bots_royale_decide(&view) == _bots_royale_decide_flee_beam);
	view = calm(); view.mate_standing = 0; view.mate_downed = 1; view.mate_distance = 12;
	view.mate_out = 1; view.beacon_lit = 1; view.beacon_margin_now = 40;
	CHECK("revive_before_beacon", bots_royale_decide(&view) == _bots_royale_decide_revive);
	view = calm(); view.mate_distance = 45; view.mate_out = 1; view.beacon_lit = 1; view.beacon_margin_now = 40;
	CHECK("beacon_before_regroup", bots_royale_decide(&view) == _bots_royale_decide_beacon);
	view = calm(); view.mate_standing = 0; view.beacon_lit = 1; view.beacon_margin_now = 40;
	CHECK("no_beacon_royale", bots_royale_decide(&view) != _bots_royale_decide_beacon);
	CHECK("beacon_last_value", _bots_royale_decide_beacon == NUMBER_OF_BOTS_ROYALE_DECISIONS - 1 &&
		_bots_royale_decide_gulag == 5);
	/* its squadmate: back when strayed, not while fighting */
	view = calm(); view.mate_distance = 45;
	CHECK("regroup", bots_royale_decide(&view) == _bots_royale_decide_regroup);
	view.mate_distance = 15;
	CHECK("no_regroup_near", bots_royale_decide(&view) == _bots_royale_decide_default);
	view.mate_distance = 45; view.fighting = 1;
	CHECK("no_regroup_fighting", bots_royale_decide(&view) == _bots_royale_decide_default);
	/* the gulag: its fight, whatever else */
	view = calm(); view.in_gulag = 1; view.margin_now = -50; view.mate_downed = 1;
	CHECK("gulag_first", bots_royale_decide(&view) == _bots_royale_decide_gulag);
	CHECK("gulag_in_fight", bots_royale_decision_in_fight(_bots_royale_decide_gulag));
	view = calm(); view.in_gulag = 1; view.fighting = 1;
	CHECK("gulag_while_fighting", bots_royale_decide(&view) == _bots_royale_decide_gulag);

	/* loot tiers: worth more up the tiers, nothing for none */
	CHECK("tier_none", bots_royale_tier_value(-1) == 0);
	for (tries = 0; tries < 3; tries++)
		if (bots_royale_tier_value(tries + 1) <= bots_royale_tier_value(tries))
			break;
	CHECK("tier_rises", tries == 3);
	CHECK("tier_legendary_pistol_beats_common_rifle", 7 + bots_royale_tier_value(3) > 6 + bots_royale_tier_value(0));

	/* the tally: each player counted once, by their last way out (a Glassed
	player brought back and out again moves, never counts twice) */
	{
		signed char way[3] = { _bots_royale_out_none, _bots_royale_out_none, _bots_royale_out_none };
		long beam = 0, combat = 0;

		bots_royale_count_out(&way[0], 0, &beam, &combat);
		bots_royale_count_out(&way[1], 1, &beam, &combat);
		CHECK("tally_each_once", beam == 1 && combat == 1);
		bots_royale_count_out(&way[0], 1, &beam, &combat);
		CHECK("tally_returned_once", beam + combat == 2);
		CHECK("tally_last_way", beam == 2 && combat == 0);
		bots_royale_count_out(&way[2], 0, &beam, &combat);
		CHECK("tally_another", beam == 2 && combat == 1);
	}

	printf("failures %d\n", failures);
	return failures ? 1 : 0;
}
'''


def _run(tmp_path, mutation, fault=None):
    work = tmp_path / ("mutant" if mutation or fault else "rules")
    work.mkdir()
    driver = work / "driver.c"
    driver.write_text(DRIVER)
    rules = RULES
    if mutation or fault:
        text = RULES.read_text()
        if fault:
            assert fault[0] in text, f"the fault's text is not in the rules: {fault[0]}"
            text = text.replace(fault[0], fault[1], 1)
        rules = work / "bots_royale_rules.c"
        rules.write_text(("#define BOTS_ROYALE_RULES_MUTATION 1\n" if mutation else "") + text)
    exe = compile_tool(work, [driver, rules])
    result = subprocess.run([str(exe)], capture_output=True, text=True)
    return result.returncode, result.stdout


def test_bots_royale_rules(tmp_path):
    code, output = _run(tmp_path, False)
    assert code == 0, output
    assert "failures 0" in output


def test_bots_royale_rules_catch_a_fight_before_the_beam(tmp_path):
    """negative control: the rules with a fight put before the beam fail, and on that check"""
    code, output = _run(tmp_path, True)
    assert code != 0
    assert "FAIL flee_beam_while_fighting" in output
    assert "FAIL move_in_while_fighting" in output


# (Glassed's ring) a fault planted in the rules' text, and the check that must catch it
RING_FAULTS = {
    "ring-margin-inward": (("return (float)sqrt(dx * dx + dy * dy) - reach;",
                            "return reach - (float)sqrt(dx * dx + dy * dy);"), "ring_margin_ahead"),
    "ring-refuge-never-moves": (("if (distance >= 0.001f)\n\t{\n\t\tbots_royale_refuge_consider",
                                 "if (0)\n\t{\n\t\tbots_royale_refuge_consider"), "ring_refuge_away_from_beam"),
    "ring-refuge-toward-beam": (("beam_x + dx / distance * wanted,", "beam_x - dx / distance * wanted,"),
                                "ring_refuge_away_from_beam"),
    # (the review's fault: the straight way out leaving the land, off to the far corner)
    "ring-refuge-far-corner": (("*x = best < 1.0e30f ? best_x : far_x;", "*x = far_x;"), "ring_refuge_slides"),
    # (a refuge in the sea past the land's edge)
    "ring-refuge-off-land": (("if (distance2 < *best && bots_royale_land_contains(inner, x, y) &&",
                              "if (distance2 < *best && (bots_royale_land_contains(inner, x, y) || 1) &&"), "ring_refuge_slides"),
    # (the land's cut corners left uncut)
    "land-corners-ignored": (("land->limit[index] = corners && corners[index / 2] < corner ? corners[index / 2] : corner;",
                              "land->limit[index] = corners ? corner : corner;"), "ring_refuge_on_cut_land"),
    "ring-lead-royale": (("return seconds > BOTS_ROYALE_MOVE_IN_SECONDS ? seconds : BOTS_ROYALE_MOVE_IN_SECONDS;",
                          "return seconds * 0.0f + BOTS_ROYALE_MOVE_IN_SECONDS;"), "move_in_ring_lead"),
}


def test_bots_royale_rules_catch_ring_faults(tmp_path):
    """negative controls: each fault planted in the ring's rules fails its check"""
    for name, (fault, check) in RING_FAULTS.items():
        (tmp_path / name).mkdir()
        code, output = _run(tmp_path / name, False, fault)
        assert code != 0 and f"FAIL {check}" in output, f"the ring's fault {name} went unseen:\n{output}"


# (the tally) a fault planted in the rules' text, and the check that must catch it
TALLY_FAULTS = {
    # a player brought back and out again counted twice, as the tally did before
    "tally-counted-twice": (("\tif (*way == _bots_royale_out_beam)\n\t\t(*out_by_beam)--;\n"
                             "\telse if (*way == _bots_royale_out_combat)\n\t\t(*out_by_combat)--;\n", ""),
                            "tally_returned_once"),
}


# (Glassed's beacons) the rule's rank swapped with the revive's: the call before a downed squadmate's revive
REVIVE_RULE = ("""	/* a downed squadmate, no enemy about, and they are not in the beam */
	if (view->mate_downed && !view->fighting && view->seconds_since_enemy >= BOTS_ROYALE_REVIVE_CALM_SECONDS &&
		view->mate_margin_now >= BOTS_ROYALE_FLEE_MARGIN)
	{
		return _bots_royale_decide_revive;
	}
""")
BEACON_RULE = ("""	/* (Glassed's) its squadmate out, a beacon lit and out of the beam, no
	enemy about: a Pelican called for them */
	if (view->mate_out && view->beacon_lit && !view->fighting &&
		view->seconds_since_enemy >= BOTS_ROYALE_REVIVE_CALM_SECONDS && view->beacon_margin_now >= BOTS_ROYALE_FLEE_MARGIN)
	{
		return _bots_royale_decide_beacon;
	}
""")
BEACON_FAULTS = {
    "beacon-rank-swapped": ((REVIVE_RULE + BEACON_RULE, BEACON_RULE + REVIVE_RULE), "revive_before_beacon"),
    # (no calm asked: a call held under fire)
    "beacon-not-calm": (("if (view->mate_out && view->beacon_lit && !view->fighting &&",
                         "if (view->mate_out && view->beacon_lit &&"), "no_beacon_fighting"),
}


def test_bots_royale_rules_catch_beacon_faults(tmp_path):
    """negative controls: each fault planted in the beacon's rule fails its check"""
    for name, (fault, check) in BEACON_FAULTS.items():
        (tmp_path / name).mkdir()
        code, output = _run(tmp_path / name, False, fault)
        assert code != 0 and f"FAIL {check}" in output, f"the beacon's fault {name} went unseen:\n{output}"


def test_bots_royale_rules_catch_tally_faults(tmp_path):
    """negative controls: each fault planted in the tally fails its check"""
    for name, (fault, check) in TALLY_FAULTS.items():
        (tmp_path / name).mkdir()
        code, output = _run(tmp_path / name, False, fault)
        assert code != 0 and f"FAIL {check}" in output, f"the tally's fault {name} went unseen:\n{output}"
