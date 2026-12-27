#!/usr/bin/env python3
"""Read the lines a Glassed host writes about its matches (port/linux/game/glassed_events.h and pool_watch.h).

    python tools/glassed_log.py halo.log            a summary of each match
        --match N                                   one match of the file
        --json OUT                                  the same facts as data
        --plot OUT.svg                              deaths on the island
        --picture FILE --box X0,Y0,X1,Y1            a picture under them, and the land it covers
        --check                                     exit 1 if any check fails

Only the lines with "glassed event:" or "glassed pool:" are read, so a name in the log's other lines never comes out.
Check 4 compares the deaths in the log with the game's own count. Each death line takes its counted from that same
count, so the check shows that no counted death is missing from the log. It does not prove the count.
"""

import argparse
import base64
import json
import math
import re
import sys
from collections import Counter
from pathlib import Path
from xml.sax.saxutils import escape

TICKS_PER_SECOND = 30
VERSION = 1
ISLAND = Path(__file__).resolve().parents[1] / "port/assets/glassed/b30.toml"

# the keys of each kind of line, after v, t, p and kind; an unknown key or kind is passed over
KEYS = {
    "start": "match round map config net players people bots squads solos gulag vehicles covenant marines ring_x ring_y "
             "reach_near reach_far dedicated",
    "settings": "fire wait alone closed last_surge",
    "player": "slot holder squad bot lobby_deaths lobby_kills",
    "land": "slot holder squad way how x y z air depth kit health shields",
    "death": "slot holder squad state cause weapon head by hit x y z stage surge front depth counted heat share back",
    "out": "slot holder squad why",
    "gulag_in": "slot holder squad ahead odd",
    "gulag_fight": "a b wait_a wait_b",
    "gulag_out": "slot holder squad result how vs wait fight limit",
    "beacon": "do slot mate squad beacon held why",
    "hunter": "n of cause by x y z",
    "prize": "do item slot after x y z",
    "fight": "do slot",
    "unit": "unit group cause by held x y z",
    "squad_out": "squad place left",
    "end": "match round result winner squads",
    "result": "slot holder squad place rule_kills screen_kills deaths here",
}
KEYS = {kind: keys.split() for kind, keys in KEYS.items()}

CHECKS = {
    1: "one start and one end",
    2: "every player lands from the drop, or dies or is out before landing",
    3: "every player has one result",
    4: "the deaths in the log are the game's",
    5: "every entry to the GULAG has its way out",
    6: "every beacon call has one end",
    7: "the Hunters die no more often than there are of them, and the prize follows the rules",
    8: "every squad has a place, and a winner alone is first",
    9: "no one acts after they are out, or without a player line",
    10: "no one waits in the GULAG past their limit with nobody to fight",
    11: "every death by fire fits the island's rule",
    12: "no unit of the Marines' fight dies to the AI while it is held",
}

# the game counts a wait as ended on the first tick past it that nothing else happens on
SLACK = TICKS_PER_SECOND


class Refused(Exception):
    pass


def parse(line):
    """a line of the log as (tag, fields), None for any other line"""
    found = re.search(r"glassed (event|pool): ", line)
    if not found:
        return None
    fields = dict(re.findall(r'(\w+)=([^\s"\\]+)', line[found.end():]))
    if int(fields.get("v", 0)) > VERSION:
        raise Refused(f"this log's lines are version {fields['v']}; this reader knows version {VERSION}")
    return found.group(1), fields


def number(fields, key, missing=-1):
    try:
        return int(fields[key])
    except (KeyError, ValueError):
        return missing


def who(fields):
    return number(fields, "slot"), number(fields, "holder")


def split(lines):
    """the matches of the lines, each from its start; the pool lines before a match's start are its own. A client
    writes no event, so each of its matches is its pool lines alone"""
    matches = []
    waiting = []
    hosted = client = None
    for line in lines:
        read = parse(line)
        if not read:
            continue
        tag, fields = read
        if tag == "event" and fields.get("kind") == "start":
            hosted = {"events": [fields], "pools": waiting}
            matches.append(hosted)
            waiting = []
            client = None
        elif tag == "event":
            if hosted:
                hosted["events"].append(fields)
        elif fields.get("host") == "0":
            # (the next match: its time starts again, or a pool's last line comes a second time)
            if client is None or number(fields, "t") < number(client["pools"][-1], "t") or \
                    any(said.get("do") == fields.get("do") == "most" and said.get("pool") == fields.get("pool")
                        for said in client["pools"]):
                client = {"events": [], "pools": []}
                matches.append(client)
            client["pools"].append(fields)
        elif not hosted or (fields.get("do") == "full" and number(fields, "p") < 0 and of_kind(hosted, "end")):
            waiting.append(fields)
        else:
            hosted["pools"].append(fields)
    return matches


def of_kind(match, kind):
    return [event for event in match["events"] if event.get("kind") == kind]


def until_end(match):
    """the events before the end's line"""
    events = []
    for event in match["events"]:
        if event.get("kind") == "end":
            break
        events.append(event)
    return events


# ---------- the checks: each gives the faults it finds, None for "not checked"

def check_1(match):
    ends = len(of_kind(match, "end"))
    return None if not ends else [] if ends == 1 else [f"{ends} end lines"]


def check_2(match):
    if not of_kind(match, "end"):
        return None
    events = until_end(match)
    faults = []
    for player in of_kind(match, "player"):
        mine = [event for event in events if "slot" in event and who(event) == who(player)]
        drops = sum(event["kind"] == "land" and event.get("way") == "drop" for event in mine)
        gone = any(event["kind"] in ("death", "out") for event in mine)
        if drops > 1 or (not drops and not gone):
            faults.append(f"slot {player.get('slot')} landed from the drop {drops} times")
    return faults


def check_3(match):
    if not of_kind(match, "end"):
        return None
    results = Counter(who(event) for event in of_kind(match, "result"))
    return [f"slot {p.get('slot')} has {results[who(p)]} results" for p in of_kind(match, "player") if results[who(p)] != 1]


def check_4(match):
    if not of_kind(match, "end"):
        return None
    deaths = Counter(who(event) for event in until_end(match) if event.get("kind") == "death"
                     and number(event, "counted") == 1)
    lobby = {who(event): number(event, "lobby_deaths", 0) for event in of_kind(match, "player")}
    return [f"slot {result.get('slot')}: {lobby[who(result)]} in the lobby and {deaths[who(result)]} counted in the log, "
            f"{result.get('deaths')} on the result" for result in of_kind(match, "result")
            if number(result, "here") == 1 and who(result) in lobby
            and lobby[who(result)] + deaths[who(result)] != number(result, "deaths")]


def check_5(match):
    inside = {}
    faults = []
    for event in until_end(match):
        kind = event.get("kind")
        if kind == "gulag_in":
            if who(event) in inside:
                faults.append(f"slot {event.get('slot')} went in twice")
            inside[who(event)] = True
        elif kind == "gulag_out":
            if not inside.pop(who(event), False):
                faults.append(f"slot {event.get('slot')} came out without going in")
        elif kind in ("land", "out") and who(event) in inside:
            faults.append(f"slot {event.get('slot')} was never let out of the GULAG")
            del inside[who(event)]
    return faults


def check_6(match):
    calls = set()
    faults = []
    for event in until_end(match):
        if event.get("kind") != "beacon":
            continue
        slot = who_slot(event)
        if event.get("do") == "call":
            if slot in calls:
                faults.append(f"slot {slot}'s call never ended")
            calls.add(slot)
        elif slot in calls:
            calls.remove(slot)
        else:
            faults.append(f"slot {slot}'s call ended and never began")
    return faults


def who_slot(event):
    return number(event, "slot")


def check_7(match):
    hunters = of_kind(match, "hunter")
    faults = []
    of = number(hunters[0], "of") if hunters else 0
    if len(hunters) > of:
        faults.append(f"{len(hunters)} Hunters died of {of}")
    if any(prize.get("do") == "placed" for prize in of_kind(match, "prize")):
        if not hunters or len(hunters) < of:
            faults.append("a prize placed with a Hunter alive")
        elif hunters[-1].get("cause") == "fire":
            faults.append("a prize placed though the fire took the last Hunter")
    return faults


def squad_places(match):
    places = {}
    for event in match["events"]:
        if event.get("kind") in ("squad_out", "result") and number(event, "place") > 0:
            places[number(event, "squad")] = number(event, "place")
    return places


def check_8(match):
    ends = of_kind(match, "end")
    if not ends:
        return None
    places = squad_places(match)
    squads = {number(player, "squad") for player in of_kind(match, "player")}
    faults = [f"squad {squad} has no place" for squad in sorted(squads) if squad not in places]
    if ends[0].get("result") == "win":
        first = sorted(squad for squad, place in places.items() if place == 1)
        if first != [number(ends[0], "winner")]:
            faults.append(f"squad {ends[0].get('winner')} won, and first place is {first}")
    return faults


def check_9(match):
    players = {who(event) for event in of_kind(match, "player")}
    out = set()
    faults = []
    for event in until_end(match):
        kind = event.get("kind")
        if kind == "beacon" and event.get("do") == "done":
            out = {entry for entry in out if entry[0] != number(event, "mate")}
            continue
        acts = kind in ("land", "gulag_in") or \
            (kind == "death" and event.get("state") not in ("out", "results", "none"))
        if (acts or kind == "death") and who(event) not in players:
            faults.append(f"slot {event.get('slot')} (holder {event.get('holder')}) has no player line")
        elif acts and who(event) in out:
            faults.append(f"slot {event.get('slot')} acted ({kind}) after going out")
        if kind == "out":
            out.add(who(event))
    return faults


def settings(match):
    """the start's second line: the numbers the checks need, None in a log without it"""
    found = of_kind(match, "settings")
    return found[0] if found else None


def numbers(said):
    return [] if said in (None, "none") else [float(value) for value in said.split(",")]


def ticks(seconds):
    return int(seconds * TICKS_PER_SECOND + 0.5)


def stays(match):
    """each stay in the line of the GULAG: who, their squad, in and out of the wait (a fight ends it), and the longest
    their wait may be, by the surges their death line says had started"""
    waits = numbers(settings(match).get("wait"))
    surges, waiting, done = {}, {}, []
    last = 0
    for event in match["events"]:
        kind = event.get("kind")
        t = last = number(event, "t", last)
        if kind == "death":
            surges[who(event)] = max(number(event, "surge"), 0)
        elif kind == "gulag_in":
            limit = ticks(waits[min(surges.get(who(event), 0), len(waits) - 1)])
            waiting[who(event)] = {"who": who(event), "squad": number(event, "squad"), "in": t, "bound": t + limit}
        elif kind == "gulag_fight":
            fighting = (number(event, "a"), number(event, "b"))
            for entry in [entry for entry in waiting if entry[0] in fighting]:
                done.append(dict(waiting.pop(entry), out=t))
        elif kind == "gulag_out" and who(event) in waiting:
            done.append(dict(waiting.pop(who(event)), out=t))
        elif kind == "end":
            break
    return done + [dict(stay, out=last) for stay in waiting.values()]


def check_10(match):
    if not of_kind(match, "end") or not settings(match):
        return None
    found = stays(match)
    faults = []
    for stay in found:
        # (someone of another squad waiting past the limit is someone to fight: from when the last of them left)
        others = [other["out"] for other in found if other is not stay and other["in"] <= stay["out"]
                  and other["out"] >= stay["bound"] and (stay["squad"] < 0 or other["squad"] != stay["squad"])]
        alone_from = max([stay["bound"], *others])
        if stay["out"] - alone_from > SLACK:
            faults.append(f"slot {stay['who'][0]} waited {seconds(stay['out'] - stay['in'])} s, "
                          f"{seconds(stay['out'] - alone_from)} s of it past their limit with nobody to fight")
    return faults


def fire_share(table, heat):
    """the share of the stage's damage after heat ticks in the fire (royale_beam.c's royale_beam_build_share)"""
    start, full, rise, top, most = table[0], ticks(table[1]), ticks(table[2]), ticks(table[3]), table[4]
    if heat < full:
        return start + (1.0 - start) * heat / full
    if heat < rise:
        return 1.0
    if heat < top:
        return 1.0 + (most - 1.0) * (heat - rise) / (top - rise)
    return most


def check_11(match):
    rule = settings(match)
    table = numbers(rule.get("fire")) if rule else []
    if not table:
        return None
    last_surge = number(rule, "last_surge")
    faults = []
    for death in of_kind(match, "death"):
        if death.get("cause") != "fire":
            continue
        heat, back = number(death, "heat"), number(death, "back")
        share = float(death.get("share", -1.0))
        if last_surge >= 0 and number(death, "p") >= last_surge:
            fits = [1.0]
        else:
            share_alone = fire_share(table, heat)
            # (the last tick of the lighter fire leaves none over)
            fits = [share_alone * table[7]] if back > 0 else [share_alone, share_alone * table[7]]
        if heat < 0 or back < 0 or all(abs(share - fit) > 0.002 for fit in fits):
            faults.append(f"slot {death.get('slot')} died at share {death.get('share')} after {heat} ticks in the fire, "
                          f"{back} lighter left; the rule gives {' or '.join(f'{fit:.4f}' for fit in fits)}")
    return faults


def check_12(match):
    return [f"unit {death.get('unit')} ({death.get('group')}) died to the {death.get('cause')} at t={death.get('t')} "
            "with the fight held"
            for death in of_kind(match, "unit")
            if death.get("held") == "1" and death.get("cause") in ("marine", "covenant", "hunter")]


CHECKERS = {1: check_1, 2: check_2, 3: check_3, 4: check_4, 5: check_5, 6: check_6, 7: check_7, 8: check_8, 9: check_9,
            10: check_10, 11: check_11, 12: check_12}


def checked(match):
    return {index: CHECKERS[index](match) if match["events"] else None for index in CHECKS}


# ---------- the summary

def clock(ticks):
    seconds = max(ticks, 0) // TICKS_PER_SECOND
    return f"{seconds // 60}:{seconds % 60:02d}"


def seconds(ticks):
    return f"{ticks / TICKS_PER_SECOND:.1f}".removesuffix(".0")


def slots_named(slots):
    return f"slot {slots[0]}" if len(slots) == 1 else "slots " + " and ".join(str(slot) for slot in slots)


def weapon_word(weapon):
    parts = weapon.split("/")
    return (parts[-2] if len(parts) > 1 else parts[0]).replace("_", " ")


def deaths_line(deaths):
    causes = Counter(death.get("cause", "unknown") for death in deaths)
    said = []
    for cause, count in causes.most_common():
        if cause == "player":
            gulag = sum(death.get("cause") == "player" and death.get("state") == "gulag" for death in deaths)
            said.append(f"by a player {count}" + (f", GULAG {gulag} of those" if gulag else ""))
        else:
            said.append(f"{'own hand' if cause == 'self' else cause} {count}")
    return f"Deaths {len(deaths)}   " + "   ".join(said)


def gulag_line(match):
    went = of_kind(match, "gulag_in")
    outs = of_kind(match, "gulag_out")
    back = sum(event.get("result") == "won" for event in outs)
    line = f"GULAG       {len(went)} went in, {back} came back."
    waits = sorted(number(event, "wait") for event in outs if number(event, "wait") >= 0)
    if waits:
        line += f"  Wait: middle {seconds(waits[len(waits) // 2])} s, longest {seconds(waits[-1])} s."
    alone = sum(event.get("how") == "alone" and event.get("result") == "won" for event in outs)
    time_up = sum(event.get("how") == "time" and event.get("result") == "won" for event in outs)
    if alone or time_up:
        line += f"  Alone wins {alone}, time up {time_up}."
    return line


def beacon_line(match):
    events = of_kind(match, "beacon")
    done = Counter(event.get("do") for event in events)
    line = f"Beacons     {done['call']} calls, {done['done']} done, {done['broken']} broken"
    said = []
    for event in events:
        if event.get("do") == "broken":
            why = event.get("why", "none")
            why = "" if why == "none" else why.replace("_", " ") + " "
            said.append(f"{why}after {seconds(number(event, 'held', 0))} s")
    return line + (f" ({', '.join(said)})" if said else "")


def hunter_line(match):
    hunters = of_kind(match, "hunter")
    prizes = of_kind(match, "prize")
    if not hunters and not prizes:
        return "Hunters     no lines"
    line = f"Hunters     {len(hunters)} of {number(hunters[0], 'of', 0) if hunters else 0} dead"
    if hunters:
        last = hunters[-1]
        by = f"slot {last.get('by')}" if number(last, "by") >= 0 else last.get("cause", "other")
        line += f" at {clock(number(last, 't'))}, last by {by}"
    taken = [prize for prize in prizes if prize.get("do") == "taken"]
    if taken:
        line += f".  Prize: {weapon_word(taken[0].get('item', 'none'))}, taken by slot {taken[0].get('slot')} after " \
            f"{seconds(number(taken[0], 'after', 0))} s"
    elif any(prize.get("do") == "none" for prize in prizes):
        line += ".  No prize"
    return line


def pools_of(match):
    """each pool's fullest and refusals, from its last lines"""
    pools = {}
    for fields in match["pools"]:
        pool = pools.setdefault(fields.get("pool", "none"), {"most": 0, "of": 0, "refused": 0, "damage": 0})
        pool["of"] = number(fields, "of", 0)
        pool["refused"] = max(pool["refused"], number(fields, "refused", 0))
        pool["damage"] = max(pool["damage"], number(fields, "damage", 0))
        most = pool["of"] if fields.get("do") == "full" else number(fields, "most", 0)
        pool["most"] = max(pool["most"], most)
    return pools


def pool_lines(match):
    pools = pools_of(match)
    if not pools:
        return ["Pools       no lines"]
    fullest = sorted(pools, key=lambda name: pools[name]["most"] / max(pools[name]["of"], 1), reverse=True)[:5]
    said = [f"{name.replace('_', ' ')} {pools[name]['most']} of {pools[name]['of']}" for name in fullest]
    refused = [name for name in pools if pools[name]["refused"]]
    lines = [f"Pools       {', '.join(said)} at most." + ("" if refused else "  None was full.")]
    for name in refused:
        lost = f", {pools[name]['damage']} exact effects lost" if pools[name]["damage"] else ""
        lines.append(f"            {name.replace('_', ' ')} was full: {pools[name]['refused']} refused{lost}")
    return lines


def table(match):
    results = of_kind(match, "result")
    squads = {}
    for player in of_kind(match, "player"):
        squads.setdefault(number(player, "squad"), []).append(who(player))
    places = squad_places(match)
    outs = {number(event, "squad"): number(event, "t") for event in of_kind(match, "squad_out")}
    winner = next((number(end, "winner") for end in of_kind(match, "end")), -1)
    lines = ["PLACE  SQUAD  PLAYERS                              OUT AT"]
    differ = []
    for squad in sorted(squads, key=lambda squad: (places.get(squad, 999), squad)):
        said = []
        for entry in squads[squad]:
            result = next((result for result in results if who(result) == entry), None)
            kills = number(result, "rule_kills", 0) if result else 0
            said.append(f"slot {entry[0]} ({kills} kills)" + (" left" if result and number(result, "here") == 0 else ""))
            if result and number(result, "screen_kills", 0) != kills:
                differ.append(f"slot {entry[0]}: the HUD counts {kills} kills, the report {result.get('screen_kills')}")
        out = "-" if squad == winner or squad not in outs else clock(outs[squad])
        lines.append(f"{places.get(squad, '-')!s:<7}{squad:<7}{', '.join(said):<37}{out}")
    return lines + differ


def summary(match, index, count):
    if not match["events"]:
        return "\n".join([f"MATCH {index} of {count}   a client's: its pool lines alone", "", *pool_lines(match)])
    start = match["events"][0]
    ends = of_kind(match, "end")
    lines = [f"MATCH {index} of {count}   seed {start.get('match')}   {start.get('map')}   network {start.get('net')}   "
             f"{start.get('players')} players ({start.get('people')} people, {start.get('bots')} bots), "
             f"{start.get('squads')} squads"]
    if not ends:
        lines.append("THE LOG STOPS BEFORE THE MATCH ENDED")
    else:
        end = ends[0]
        began = number(end, "t", 0) - number(end, "p", 0) if number(end, "p") >= 0 else 0
        if end.get("result") == "win":
            winners = [number(player, "slot") for player in of_kind(match, "player")
                       if player.get("squad") == end.get("winner")]
            won = f"squad {end.get('winner')} ({slots_named(winners)})"
        else:
            won = "a draw" if end.get("result") == "draw" else "no one"
        lines.append(f"Length {clock(number(end, 't', 0))}, play began at {clock(began)}. Winner: {won}.")
    deaths = [event for event in until_end(match) if event.get("kind") == "death"]
    weapons = Counter(weapon_word(death["weapon"]) for death in deaths
                      if death.get("cause") in ("player", "mate", "self") and death.get("weapon", "none") != "none")
    lines += ["", deaths_line(deaths),
              "Weapons     " + ("   ".join(f"{name} {count}" for name, count in weapons.most_common()) or "none"),
              gulag_line(match), beacon_line(match), hunter_line(match), *pool_lines(match), "", *table(match)]
    found = checked(match)
    good = sum(faults == [] for faults in found.values())
    unchecked = sum(faults is None for faults in found.values())
    lines.append(f"CHECKS  {good} of {len(found)} good" + (f", {unchecked} not checked" if unchecked else ""))
    for number_, faults in found.items():
        for fault in faults or []:
            lines.append(f"  check {number_} ({CHECKS[number_]}): {fault}")
    return "\n".join(lines)


def data(match):
    """the same facts as data"""
    return {"events": match["events"], "pools": pools_of(match),
            "checks": {index: "not checked" if faults is None else faults for index, faults in checked(match).items()}}


# ---------- the plot

SCALE = 6.0
MARKS = {"player": ("#d62728", "circle"), "mate": ("#ff7f0e", "circle"), "self": ("#9467bd", "diamond"),
         "fire": ("#e6a100", "triangle"), "covenant": ("#1f77b4", "square"), "hunter": ("#2ca02c", "square"),
         "marine": ("#17becf", "square"), "fall": ("#8c564b", "diamond"), "unknown": ("#555555", "cross")}


def island(path=ISLAND):
    """the island file's land, beacons and fire stages, as much of them as it has"""
    import tomllib

    return tomllib.loads(Path(path).read_text(encoding="utf-8"))


def outline(land):
    """the land's box with its corners cut: the most x + y, -x + y, -x - y and x - y on it"""
    (x0, y0), (x1, y1) = land["land_min"], land["land_max"]
    north_east, north_west, south_west, south_east = land["land_corners"]
    return [(x1, x1 - south_east), (x1, north_east - x1), (north_east - y1, y1), (y1 - north_west, y1),
            (x0, north_west + x0), (x0, -south_west - x0), (-south_west - y0, y0), (south_east + y0, y0)]


def land_box(land):
    (x0, y0), (x1, y1) = land["land_min"], land["land_max"]
    return x0 - 5, y0 - 5, x1 + 5, y1 + 5


def point(x, y, box):
    """a world place on the drawing: north up"""
    return (x - box[0]) * SCALE, (box[3] - y) * SCALE


def mark(cause, x, y):
    colour, shape = MARKS.get(cause, MARKS["unknown"])
    paint = f'fill="{colour}" stroke="#000000" stroke-width="0.6" class="death {cause}"'
    if shape == "circle":
        return f'<circle cx="{x:.1f}" cy="{y:.1f}" r="4" {paint}/>'
    if shape == "square":
        return f'<rect x="{x - 3.5:.1f}" y="{y - 3.5:.1f}" width="7" height="7" {paint}/>'
    corners = {"triangle": [(0, -5), (5, 4), (-5, 4)], "diamond": [(0, -5), (5, 0), (0, 5), (-5, 0)],
               "cross": [(-5, -3), (-3, -5), (0, -2), (3, -5), (5, -3), (2, 0), (5, 3), (3, 5), (0, 2), (-3, 5),
                         (-5, 3), (-2, 0)]}[shape]
    return f'<polygon points="{" ".join(f"{x + dx:.1f},{y + dy:.1f}" for dx, dy in corners)}" {paint}/>'


def fronts(match, land, box):
    """the fire's front as each surge ends, on a ring the start line places"""
    start = match["events"][0]
    try:
        x, y = float(start["ring_x"]), float(start["ring_y"])
        near, far = float(start["reach_near"]), float(start["reach_far"])
    except (KeyError, ValueError):
        return []
    if far <= near or far < 0:
        return []
    stages = land.get("beam_stage", [])
    drawn = []
    for surge, stage in enumerate(land.get("surge_stages", []), 1):
        if stage < len(stages):
            reach = (near + stages[stage]["end"] * (far - near)) * SCALE
            cx, cy = point(x, y, box)
            drawn.append(f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="{reach:.1f}" fill="none" stroke="#e6550d" '
                         f'stroke-dasharray="6 4" clip-path="url(#land)"><title>surge {surge}</title></circle>')
    return drawn


def plot(match, land, picture=None, box=None):
    box = box or land_box(land)
    width, height = (box[2] - box[0]) * SCALE, (box[3] - box[1]) * SCALE
    side = 190.0
    corners = " ".join(f"{x:.1f},{y:.1f}" for x, y in (point(x, y, box) for x, y in outline(land)))
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width + side:.0f} {height:.0f}" '
           f'width="{width + side:.0f}" height="{height:.0f}" font-family="sans-serif" font-size="12">',
           f'<rect width="100%" height="100%" fill="#ffffff"/><clipPath id="land"><polygon points="{corners}"/></clipPath>']
    if picture:
        suffix = Path(picture).suffix.lstrip(".").lower().replace("jpg", "jpeg")
        encoded = base64.b64encode(Path(picture).read_bytes()).decode("ascii")
        svg.append(f'<image x="0" y="0" width="{width:.1f}" height="{height:.1f}" preserveAspectRatio="none" '
                   f'href="data:image/{suffix};base64,{encoded}"/>')
    svg.append(f'<polygon points="{corners}" fill="none" stroke="#333333" stroke-width="2"/>')
    svg += fronts(match, land, box)
    for index, beacon in enumerate(land.get("beacon", [])):
        x, y = point(*beacon["position"][:2], box)
        svg.append(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="6" fill="none" stroke="#000000" stroke-width="2"/>'
                   f'<text x="{x + 9:.1f}" y="{y + 4:.1f}">beacon {index}</text>')
    deaths = [event for event in until_end(match) if event.get("kind") == "death"]
    inside = 0
    svg.append(f'<rect x="{width + 10:.1f}" y="10" width="{side - 20:.0f}" height="200" fill="none" stroke="#333333"/>'
               f'<text x="{width + 18:.1f}" y="28">In the GULAG</text>')
    for death in deaths:
        cause = death.get("cause", "unknown")
        if death.get("state") == "gulag":
            svg.append(mark(cause, width + 25 + (inside % 10) * 14, 45 + (inside // 10) * 14))
            inside += 1
        elif "x" in death and "y" in death and death["x"] != "-1.0":
            svg.append(mark(cause, *point(float(death["x"]), float(death["y"]), box)))
    causes = sorted({death.get("cause", "unknown") for death in deaths})
    for index, cause in enumerate(causes):
        y = 235 + index * 18
        svg.append(mark(cause, width + 22, y) + f'<text x="{width + 34:.1f}" y="{y + 4}">{escape(cause)}</text>')
    svg.append("</svg>")
    return "\n".join(svg) + "\n"


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("logs", nargs="+", metavar="LOG")
    parser.add_argument("--match", type=int, metavar="N")
    parser.add_argument("--json", metavar="OUT")
    parser.add_argument("--plot", metavar="OUT.svg")
    parser.add_argument("--picture", metavar="FILE")
    parser.add_argument("--box", metavar="X0,Y0,X1,Y1")
    parser.add_argument("--check", action="store_true")
    options = parser.parse_args(arguments)
    try:
        lines = [line for path in options.logs for line in Path(path).read_text(encoding="utf-8",
                                                                              errors="replace").splitlines()]
        matches = split(lines)
    except (OSError, Refused) as error:
        print(error, file=sys.stderr)
        return 2
    if not matches:
        print("no Glassed match in the log", file=sys.stderr)
        return 2
    count = len(matches)
    if options.match is not None:
        if not 1 <= options.match <= count:
            print(f"the log has {count} matches", file=sys.stderr)
            return 2
        chosen = [(options.match, matches[options.match - 1])]
    else:
        chosen = list(enumerate(matches, 1))
    print("\n\n".join(summary(match, index, count) for index, match in chosen))
    if options.json:
        Path(options.json).write_text(json.dumps({"matches": [data(match) for _, match in chosen]}, indent=1),
                                      encoding="utf-8")
    drawn = [match for _, match in chosen if match["events"]]
    if options.plot and drawn:
        box = tuple(float(value) for value in options.box.split(",")) if options.box else None
        # (one picture: the first of the matches chosen)
        Path(options.plot).write_text(plot(drawn[0], island(), options.picture, box), encoding="utf-8")
    failed = any(faults for _, match in chosen for faults in checked(match).values())
    return 1 if options.check and failed else 0


if __name__ == "__main__":
    sys.exit(main())
