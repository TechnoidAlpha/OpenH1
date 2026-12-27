"""The reader of Glassed's log lines (tools/glassed_log.py): it knows every key of the lines the game's own code writes
(port/linux/game/glassed_events.c and pool_watch.c), its totals are right, each check fails on the log that breaks it
and on no other, matches are told apart, names in the log's other lines never come out, and the plot puts a death
where it happened."""

import json
import re
import sys
import types
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import ROOT, build, mutated, read, run  # noqa: E402
from harness.tests.test_glassed_events import EVENTS, generated  # noqa: E402

READER = "tools/glassed_log.py"


def reader(fault=None):
    """the reader, with one fault if asked"""
    code = read(READER)
    if fault:
        code = mutated(code, *fault)
    module = types.ModuleType("glassed_log_under_test")
    module.__file__ = str(ROOT / READER)
    exec(compile(code, str(ROOT / READER), "exec"), module.__dict__)
    return module


def event(kind, t, **keys):
    said = " ".join(f"{key}={value}" for key, value in keys.items())
    return f"glassed event: v=1 t={t} p={t - 900 if t >= 900 else -1} kind={kind} {said}"


def slot(number, **keys):
    return {"slot": number, "holder": 1, "squad": number // 2, **keys}


def death(number, t, cause="player", state="alive", by=0, x=10.0, y=20.0, counted=1, surge=0, heat=0, share="0.0000",
          back=0):
    return event("death", t, **slot(number), state=state, cause=cause, weapon="weapons/pistol/bullet", head=0, by=by,
                 hit=by, x=x, y=y, z=2.0, stage=0, surge=surge, front=0.1, depth=-4.0, counted=counted, heat=heat,
                 share=share, back=back)


def settings():
    """the shipped island's numbers"""
    return event("settings", 0, fire="0.5,4,10,20,2,6,10,0.5", wait="45,30,20", alone="20", closed=5, last_surge=12150)


def land(number, t, way="drop"):
    return event("land", t, **slot(number), way=way, how="ground", x=1.0, y=2.0, z=3.0, air=90, depth=-30.0)


def result(number, t, place, deaths, kills=0, here=1, screen=None):
    return event("result", t, **slot(number), place=place, rule_kills=kills,
                 screen_kills=kills if screen is None else screen, deaths=deaths, here=here)


def good_match():
    """two squads of two: a death to the GULAG and back, a beacon's return, the Hunters and their prize"""
    return [
        event("start", 0, match="1a2b3c4d", round=1, map="b30", config="ee491833", net=50, players=4, people=2, bots=2,
              squads=2, solos=0, gulag=1, vehicles=1, covenant=1, marines=1, ring_x=140.0, ring_y=0.0, reach_near=40.0,
              reach_far=230.0, dedicated=0),
        settings(),
        *[event("player", 0, **slot(number), bot=int(number > 1), lobby_deaths=0, lobby_kills=0) for number in range(4)],
        *[land(number, 900) for number in range(4)],
        death(2, 1000), event("gulag_in", 1000, **slot(2), ahead=0, odd=1),
        event("gulag_out", 1600, **slot(2), result="won", how="alone", vs=-1, wait=600, fight=-1, limit="empty"),
        land(2, 1800, "gulag"),
        death(1, 2000, cause="fire", by=-1, heat=120, share="1.0000"), event("out", 2000, **slot(1), why="death"),
        event("beacon", 2100, do="call", slot=0, mate=1, squad=0, beacon=1, held=0, why="none"),
        event("beacon", 2400, do="done", slot=0, mate=1, squad=0, beacon=1, held=300, why="none"),
        land(1, 2600, "beacon"),
        event("hunter", 3000, n=1, of=2, cause="player", by=0, x=1.0, y=2.0, z=3.0),
        event("hunter", 3300, n=2, of=2, cause="player", by=1, x=1.0, y=2.0, z=3.0),
        event("prize", 3300, do="placed", item="weapons/rocket_launcher/rocket_launcher", slot=-1, after=0, x=1.0, y=2.0,
              z=3.0),
        event("prize", 3480, do="taken", item="weapons/rocket_launcher/rocket_launcher", slot=0, after=180, x=1.0, y=2.0,
              z=3.0),
        event("fight", 3500, do="start", slot=-1),
        event("unit", 3510, unit=40, group="marines", cause="player", by=0, held=1, x=1.0, y=2.0, z=3.0),
        event("fight", 3600, do="real", slot=0),
        event("unit", 3610, unit=41, group="covenant", cause="marine", by=-1, held=0, x=1.0, y=2.0, z=3.0),
        death(2, 4000), event("out", 4000, **slot(2), why="death"),
        death(3, 4100, state="alive", by=1), event("out", 4100, **slot(3), why="death"),
        event("squad_out", 4101, squad=0, place=1, left=1), event("squad_out", 4101, squad=1, place=2, left=1),
        event("end", 4101, match="1a2b3c4d", round=1, result="win", winner=0, squads=2),
        result(0, 4101, 1, 0, kills=2), result(1, 4101, 1, 1, kills=1), result(2, 4101, 2, 2), result(3, 4101, 2, 1),
        "glassed pool: v=1 t=4101 p=3201 do=most pool=effect most=612 of=2048 refused=0 damage=0 loses=damage host=1",
    ]


def without(lines, words):
    kept = [line for line in lines if words not in line]
    assert len(kept) == len(lines) - 1, words
    return kept


def twice(lines, words):
    index = next(index for index, line in enumerate(lines) if words in line)
    return lines[:index + 1] + lines[index:]


def changed(lines, words, before, after):
    index = next(index for index, line in enumerate(lines) if words in line)
    return lines[:index] + [mutated(lines[index], before, after)] + lines[index + 1:]


# the good match, damaged so that one check fails
BAD = {
    1: lambda lines: twice(lines, "kind=end "),
    2: lambda lines: twice(lines, "kind=land slot=0 "),
    3: lambda lines: without(lines, "kind=result slot=3 "),
    4: lambda lines: changed(lines, "kind=result slot=2 ", "deaths=2", "deaths=3"),
    5: lambda lines: twice(lines, "kind=gulag_in "),
    6: lambda lines: twice(lines, "do=call "),
    7: lambda lines: without(lines, "kind=hunter n=2 "),
    8: lambda lines: changed(lines, "kind=end ", "winner=0", "winner=1"),
    9: lambda lines: lines[:-6] + [land(3, 4100, "beacon")] + lines[-6:],
    10: lambda lines: changed(lines, "kind=gulag_out ", "t=1600", "t=2500"),
    11: lambda lines: changed(lines, "cause=fire", "share=1.0000", "share=0.8000"),
    12: lambda lines: changed(lines, "cause=marine", "held=0", "held=1"),
}


def failed(module, lines):
    [match] = module.split(lines)
    return [index for index, faults in module.checked(match).items() if faults]


def test_good_match():
    module = reader()
    [match] = module.split(good_match())
    assert module.checked(match) == {index: [] for index in range(1, 13)}
    said = module.summary(match, 1, 1)
    for part in ("MATCH 1 of 1   seed 1a2b3c4d   b30   network 50   4 players (2 people, 2 bots), 2 squads",
                 "Length 2:16, play began at 0:30. Winner: squad 0 (slots 0 and 1).",
                 "Deaths 4   by a player 3   fire 1",
                 "Weapons     pistol 3",
                 "GULAG       1 went in, 1 came back.  Wait: middle 20 s, longest 20 s.  Alone wins 1, time up 0.",
                 "Beacons     1 calls, 1 done, 0 broken",
                 "Hunters     2 of 2 dead at 1:50, last by slot 1.  Prize: rocket launcher, taken by slot 0 after 6 s",
                 "Pools       effect 612 of 2048 at most.  None was full.",
                 "1      0      slot 0 (2 kills), slot 1 (1 kills)",
                 "CHECKS  12 of 12 good"):
        assert part in said, f"{part!r} not in:\n{said}"


@pytest.mark.parametrize("check", BAD)
def test_bad_match(check):
    assert failed(reader(), BAD[check](good_match())) == [check]


@pytest.mark.parametrize("check", BAD)
def test_a_check_taken_out_is_seen(check):
    module = reader()
    module.CHECKERS[check] = lambda match: []
    assert failed(module, BAD[check](good_match())) == []


def test_a_gulag_out_left_out():
    """one who landed with no word of being let out: check 5's, and check 10's, whose wait then has no end"""
    module = reader()
    lines = without(good_match(), "kind=gulag_out ")
    assert failed(module, lines) == [5, 10]
    [match] = module.split(lines)
    assert module.check_5(match) == ["slot 2 was never let out of the GULAG"]


def test_one_never_let_out_unsaid_is_seen():
    fault = ("""faults.append(f"slot {event.get('slot')} was never let out of the GULAG")""", "pass")
    assert failed(reader(fault), without(good_match(), "kind=gulag_out ")) == [10]


def same_words(events_fault=None):
    """the lines of every kind, written by the game's own code, against the reader's keys"""
    module = reader()
    status, output = run(build("glassed_events", generated(events_fault)), "every-kind")
    assert status == 0, output
    found = {}
    for line in output.splitlines():
        tag, fields = module.parse(line)
        found.setdefault(fields["kind"], set()).update(set(fields) - {"v", "t", "p", "kind"})
    return {kind: found.get(kind, set()) ^ set(keys) for kind, keys in module.KEYS.items()
            if found.get(kind, set()) != set(keys)}


def test_same_words():
    assert same_words() == {}


def test_a_key_renamed_is_seen():
    assert same_words(("squad=%d ahead=%ld", "squad=%d in_front=%ld")) == {"gulag_in": {"ahead", "in_front"}}


def test_the_pools_words():
    watch = read("port/linux/game/pool_watch.c")
    written = re.findall(r'"glassed pool: v=1 ([^"]+)"', watch)
    keys = [re.findall(r"(\w+)=", line) for line in written]
    assert keys == [["t", "p", "do", "pool", "of", "refused", "since", "damage", "loses", "host"],
                    ["t", "p", "do", "pool", "most", "of", "refused", "damage", "loses", "host"]]


def client_pool(t, do, most=5):
    keys = f"do={do} pool=effect most={most} of=2048" if do == "most" else "do=full pool=effect of=2048"
    return f"glassed pool: v=1 t={t} p=-1 {keys} refused=0 damage=0 loses=damage host=0"


def a_clients():
    """two matches this machine joined: one with a full pool, the next one's time starting again"""
    return [client_pool(100, "full"), client_pool(4000, "most"), client_pool(50, "full"), client_pool(3000, "most", 9),
            client_pool(3600, "most", 7)]


def pools_apart(module):
    """how many pool lines each match has, a hosted one and then the client's three"""
    return [len(match["pools"]) for match in module.split([*good_match(), *a_clients()])]


def test_a_clients_pool_lines(tmp_path, capsys):
    module = reader()
    assert pools_apart(module) == [1, 2, 2, 1]
    log = tmp_path / "halo.log"
    log.write_text("\n".join(a_clients()), encoding="utf-8")
    assert module.main([str(log), "--check"]) == 0
    said = capsys.readouterr().out
    assert "MATCH 3 of 3   a client's: its pool lines alone" in said and "effect 7 of 2048" in said, said


def test_a_clients_lines_taken_for_the_hosts_is_seen():
    assert pools_apart(reader(('fields.get("host") == "0"', 'fields.get("host") == "2"'))) == [4]


PREFIXES = ["halo-linux: {}", "[2026-12-27 10:00:00] {}", '{{"time": "10:00", "message": "{}"}}']


def prefixed(module):
    lines = [PREFIXES[index % len(PREFIXES)].format(line) for index, line in enumerate(good_match())]
    matches = module.split(lines)
    return len(matches) == 1 and module.checked(matches[0]) == {index: [] for index in range(1, 13)}


def test_prefixes():
    assert prefixed(reader())


def test_the_tag_looked_for_only_at_the_start_is_seen():
    assert not prefixed(reader(('found = re.search(r"glassed', 'found = re.match(r"glassed')))


def lobby_deaths():
    lines = changed(good_match(), "kind=player slot=3 ", "lobby_deaths=0", "lobby_deaths=2")
    return changed(lines, "kind=result slot=3 ", "deaths=1", "deaths=3")


def test_lobby_deaths_are_added():
    assert failed(reader(), lobby_deaths()) == []
    assert failed(reader(("lobby[who(result)] + deaths[who(result)] != number", "deaths[who(result)] != number")),
                  lobby_deaths()) == [4]


def refilled():
    """slot 3's player leaves with their result, and another takes the slot: a death of theirs is no one's in this
    match, and the check for player lines says so"""
    lines = good_match()
    index = next(index for index, line in enumerate(lines) if "kind=death slot=3 " in line)
    leaver = [event("out", 4050, **slot(3), why="left"), result(3, 4050, -1, 0, here=0),
              mutated(death(3, 4060, cause="mode", state="none"), "holder=1", "holder=2")]
    lines = lines[:index] + leaver + lines[index + 2:]
    return without(lines, "kind=result slot=3 holder=1 squad=1 place=2")


def test_a_refilled_slot():
    assert failed(reader(), refilled()) == [9]
    assert failed(reader(('return number(fields, "slot"), number(fields, "holder")', 'return number(fields, "slot"), 1')),
                  refilled()) != [9]


def stay(number, t, out=None, surge=0, how="alone"):
    """a death to the GULAG at t, and out of it at out"""
    lines = [death(number, t, surge=surge), event("gulag_in", t, **slot(number), ahead=0, odd=1)]
    if out is not None:
        lines.append(event("gulag_out", out, **slot(number), result="won", how=how, vs=-1, wait=out - t, fight=-1,
                           limit="long"))
    return lines


def overdue(module, *stays):
    """check 10's faults for these stays, in a match that ends at 9000"""
    lines = good_match()[:2] + sorted((line for lines in stays for line in lines),
                                      key=lambda line: int(re.search(r" t=(\d+)", line).group(1)))
    [match] = module.split(lines + [event("end", 9000, result="win", winner=0, squads=2)])
    return module.check_10(match)


# (45 s is 1350 ticks, 20 s after two surges 600; slots 0 and 1 are one squad, 2 and 3 another)
WAITS = {
    "in-time": ([stay(2, 1000, 2350)], 0),
    "late": ([stay(2, 1000, 2500)], 1),
    "never-let-out": ([stay(2, 1000)], 1),
    "shorter-after-surges": ([stay(2, 1000, 1800, surge=2)], 1),
    "a-fight-waited-for": ([stay(2, 1000, 2500), stay(0, 1100, 2500)], 0),
    "a-squad-mate-is-no-one-to-fight": ([stay(2, 1000, 2500), stay(3, 1100, 2450)], 1),
    "alone-again-past-the-limit": ([stay(2, 1000, 2600), stay(0, 1100, 2400)], 1),
    "fighting": ([stay(2, 1000) + [event("gulag_fight", 2000, a=2, b=0, wait_a=1000, wait_b=0)]], 0),
}


@pytest.mark.parametrize("name", WAITS)
def test_an_odd_wait(name):
    stays, faults = WAITS[name]
    assert len(overdue(reader(), *stays)) == faults


def burnt(module, **keys):
    """check 11's faults for one death by fire"""
    lines = good_match()[:2] + [death(1, 2000, cause="fire", **keys), event("end", 9000, result="win", winner=0)]
    [match] = module.split(lines)
    return module.check_11(match)


# (heat in ticks: full at 120, rising from 300 to double at 600; the lighter fire is half)
BURNS = {
    "building": (dict(heat=60, share="0.7500"), 0),
    "full": (dict(heat=200, share="1.0000"), 0),
    "rising": (dict(heat=450, share="1.5000"), 0),
    "the-most": (dict(heat=900, share="2.0000"), 0),
    "lighter": (dict(heat=450, share="0.7500", back=12), 0),
    "lighter-on-its-last-tick": (dict(heat=450, share="0.7500"), 0),
    "lighter-and-not-halved": (dict(heat=450, share="1.5000", back=12), 1),
    "too-hot": (dict(heat=60, share="1.0000"), 1),
}


@pytest.mark.parametrize("name", BURNS)
def test_a_death_by_fire(name):
    keys, faults = BURNS[name]
    assert len(burnt(reader(), **keys)) == faults


def test_the_last_surge_is_the_stages_alone():
    """from the last surge (play began at 900, so tick 13050 on) the share is 1"""
    module = reader()
    for share, faults in (("1.0000", 0), ("2.0000", 1)):
        lines = good_match()[:2] + [death(1, 13100, cause="fire", heat=900, share=share),
                                    event("end", 14000, result="win", winner=0)]
        [match] = module.split(lines)
        assert len(module.check_11(match)) == faults


def test_cut_short():
    module = reader()
    lines = good_match()[:12]
    [match] = module.split(lines)
    said = module.summary(match, 1, 1)
    assert "THE LOG STOPS BEFORE THE MATCH ENDED" in said
    assert "not checked" in said
    assert failed(module, lines) == []


def test_two_matches():
    lines = good_match() + good_match()
    assert len(reader().split(lines)) == 2
    fault = ('if tag == "event" and fields.get("kind") == "start":',
             'if tag == "event" and fields.get("kind") == "start" and not matches:')
    assert len(reader(fault).split(lines)) == 1


def names_out(module, tmp_path, capsys):
    """every output of the reader, from a log whose other lines hold names"""
    log, data, drawing = tmp_path / "halo.log", tmp_path / "out.json", tmp_path / "out.svg"
    lines = good_match()
    lines.insert(8, "halo-linux: Zebedee killed the Hunters")
    log.write_text("\n".join(lines), encoding="utf-8")
    module.main([str(log), "--json", str(data), "--plot", str(drawing)])
    assert json.loads(data.read_text(encoding="utf-8"))["matches"]
    return capsys.readouterr().out + data.read_text(encoding="utf-8") + drawing.read_text(encoding="utf-8")


def test_no_names(tmp_path, capsys):
    assert "Zebedee" not in names_out(reader(), tmp_path, capsys)


def test_reading_other_lines_is_seen(tmp_path, capsys):
    fault = ("    if not found:\n        return None\n",
             '    if not found:\n        return "event", {"kind": "note", "text": line}\n')
    assert "Zebedee" in names_out(reader(fault), tmp_path, capsys)


def test_check_exits(tmp_path, capsys):
    module = reader()
    log = tmp_path / "halo.log"
    log.write_text("\n".join(good_match()), encoding="utf-8")
    assert module.main([str(log), "--check"]) == 0
    log.write_text("\n".join(BAD[4](good_match())), encoding="utf-8")
    assert module.main([str(log), "--check"]) == 1
    log.write_text("\n".join(changed(good_match(), "kind=start ", "v=1 ", "v=2 ")), encoding="utf-8")
    assert module.main([str(log)]) == 2
    assert "version 2" in capsys.readouterr().err


LAND = {"land_min": [-80.0, -80.0], "land_max": [100.0, 80.0], "land_corners": [150.0, 150.0, 150.0, 150.0],
        "surge_stages": [], "beacon": []}


def marks(module):
    lines = good_match()
    lines.insert(9, death(0, 950, cause="covenant", x=25.0, y=40.0))
    lines.insert(10, death(0, 960, cause="hunter", state="gulag"))
    [match] = module.split(lines)
    drawing = module.plot(match, LAND, box=(-100.0, -100.0, 100.0, 100.0))
    square = re.search(r'<rect x="([\d.]+)" y="([\d.]+)"[^>]*class="death covenant"', drawing)
    side = re.search(r'<rect x="([\d.]+)" y="([\d.]+)"[^>]*class="death hunter"', drawing)
    return (float(square.group(1)) + 3.5, float(square.group(2)) + 3.5), float(side.group(1))


def test_plot():
    place, side = marks(reader())
    # (6 units a world unit, north up)
    assert place == (125.0 * 6, 60.0 * 6)
    assert side > 200.0 * 6, "a death in the GULAG goes in the box at the side"
    assert marks(reader(("(box[3] - y) * SCALE", "(y - box[1]) * SCALE")))[0] != place


def test_the_island_file_is_drawn():
    module = reader()
    land = module.island()
    [match] = module.split(good_match())
    drawing = module.plot(match, land)
    assert drawing.count(">beacon ") == len(land["beacon"]) == 3
    assert drawing.count("<title>surge ") == len(land["surge_stages"]) == 4
