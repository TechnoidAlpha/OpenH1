"""The workbench's shared recordings and host choice (tools/rt2_bench_hosts.py): what makes a recording stale, and
which host a try goes to. No rig: the key over made-up trees, the choice over made-up probes."""

import os
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench_hosts as hosts  # noqa: E402

TREE = {
    "port/linux/game/lt_lights.c": "a1",
    "port/linux/game/lt_lights.h": "a2",
    "port/linux/game/lt_lights_inputs.h": "a3",
    "port/linux/game/lt_lights_build.c": "a4",
    "port/linux/src/xgpu_stream.h": "a5",
    "port/linux/src/xgpu_spirv.c": "a6",
    "port/linux/vulkan/lt/e1.frag": "a7",
    "port/linux/vulkan/xgpu_vulkan_lt.c": "a8",
    "port/linux/vulkan/guest_vulkan.c": "a9",
    "port/tools/replay/host_render_replay.c": "b1",
    "port/android/host/host_render_record.c": "b2",
    "docs/replay_protocol.md": "b3",
    "tools/rt2_bench.py": "b4",
    "tools/port_settings.py": "b5",
    "port/linux/src/xgpu_stream_encode.c": "b6",
    "port/linux/game/render_prepared.c": "b7",
    "port/linux/src/d3d8_device.c": "b8",
    "port/linux/game/bots.c": "b9",
    "port/linux/game/menu_screen.c": "c2",
    "port/linux/src/dsound_sdl.c": "c3",
}


def tree(**changed):
    files = dict(TREE)
    for path, blob in changed.items():
        files[path.replace("__", "/").replace("_DOT_", ".")] = blob
    return "\n".join(f"100644 blob {blob}\t{path}" for path, blob in files.items())


def gk(text, platform):
    return hosts.game_key(text, platform, hosts.NOT_RENDER_SIDE, hosts.RENDER_SIDE_KEPT)


def key(**changed):
    return hosts.game_key(tree(**changed), "linux", hosts.NOT_RENDER_SIDE, hosts.RENDER_SIDE_KEPT)


def changed(path):
    files = dict(TREE)
    files[path] = "zz"
    return gk("\n".join(f"100644 blob {b}\t{p}" for p, b in files.items()), "linux")


class RecordingKey(unittest.TestCase):
    def test_stale_when_the_render_side_changes(self):
        base = key()
        for path in ("port/linux/game/lt_lights.c", "port/linux/game/lt_lights.h",
                     "port/linux/game/lt_lights_inputs.h", "port/linux/src/xgpu_stream.h",
                     "port/linux/src/xgpu_stream_encode.c", "port/linux/game/render_prepared.c",
                     "port/linux/src/d3d8_device.c", "port/android/host/host_render_record.c",
                     "port/linux/vulkan/guest_vulkan.c"):
            self.assertNotEqual(changed(path), base, path)

    def test_valid_when_only_gameplay_changes(self):
        # (the negative control: gameplay, menus, audio and tools never re-key; the encoder does)
        base = key()
        for path in ("port/linux/game/bots.c", "port/linux/game/menu_screen.c", "port/linux/src/dsound_sdl.c",
                     "tools/port_settings.py"):
            self.assertEqual(changed(path), base, path)
        self.assertNotEqual(changed("port/linux/src/xgpu_stream_encode.c"), base)

    def test_valid_when_only_the_replay_side_changes(self):
        base = key()
        for path in ("port/linux/vulkan/lt/e1.frag", "port/linux/vulkan/xgpu_vulkan_lt.c",
                     "port/linux/src/xgpu_spirv.c", "port/tools/replay/host_render_replay.c",
                     "port/linux/game/lt_lights_build.c", "docs/replay_protocol.md", "tools/rt2_bench.py"):
            self.assertEqual(changed(path), base, path)

    def test_a_new_unlisted_file_is_stale(self):
        self.assertNotEqual(gk(tree() + "\n100644 blob c1\tport/linux/game/new.c", "linux"), key())
        self.assertEqual(gk(tree() + "\n100644 blob c1\tport/linux/game/bots_new.c", "linux"), key())

    def test_platform_and_order(self):
        self.assertNotEqual(gk(tree(), "windows"), key())
        lines = tree().splitlines()
        self.assertEqual(gk("\n".join(reversed(lines)), "linux"), key())

    def test_the_rigs_compute_the_same_key(self):
        # (the rig runs game_key's own source: KEY_SCRIPT)
        import subprocess
        script = hosts.KEY_SCRIPT.format(source=__import__("inspect").getsource(hosts.game_key), platform="linux",
                                         excluded=hosts.NOT_RENDER_SIDE, kept=hosts.RENDER_SIDE_KEPT)
        out = subprocess.run([sys.executable, "-c", script], input=tree(), text=True, capture_output=True,
                             check=True).stdout.strip()
        self.assertEqual(out, key())

    def test_ids(self):
        self.assertEqual(hosts.shared_id("a50_shields", "k"), "a50_shields@k")
        self.assertEqual(hosts.shared_id("a50_shields", "k", setting_off=True), "a50_shields-classic@k")
        end = hosts.rt2_clips.MOMENTS["a50_shields"][2]
        self.assertEqual(hosts.shared_id("a50_shields", "k", at=end), "a50_shields@k")
        self.assertNotEqual(hosts.shared_id("a50_shields", "k", at=end - 1), "a50_shields@k")
        self.assertNotEqual(hosts.shared_id("a50_shields", "k", sets=["HALO_X=1"]), "a50_shields@k")

    def test_any_end_second(self):
        names = {"a50_shields-at46@k", "a50_shields-at40@k~2", "a50_shields-classic-at46@k", "a50_shields@kk"}
        self.assertEqual(hosts.newest(names, "a50_shields-at*@k"), "a50_shields-at40@k~2")
        self.assertEqual(hosts.newest(names | {"a50_shields@k"}, "a50_shields-at*@k"), "a50_shields@k")
        self.assertEqual(hosts.newest(names, "a50_shields-at46@k"), "a50_shields-at46@k")
        self.assertEqual(hosts.newest(names, "a50_shields-classic-at*@k"), "a50_shields-classic-at46@k")
        self.assertEqual(hosts.newest(names, "a50_shields-s12345678-at*@k"), None)
        # (a recording made with record --set: found by a query taking any settings; its own first, then one made
        # without; two others and none without: ambiguous, said)
        variant = {"a50_shields-at46-s11111111@k"}
        self.assertEqual(hosts.newest(variant, "a50_shields-at*-s*@k"), "a50_shields-at46-s11111111@k")
        both = variant | {"a50_shields-at46-s22222222@k"}
        self.assertEqual(len(hosts.ambiguous(both, "a50_shields-at*-s*@k")), 2)
        self.assertEqual(hosts.newest(both, "a50_shields-at*-s*22222222@k"), "a50_shields-at46-s22222222@k")
        self.assertEqual(hosts.newest(both | {"a50_shields-at46@k"}, "a50_shields-at*-s*@k"), "a50_shields-at46@k")

    def test_generations(self):
        names = {"a@k", "a@k~3", "a@k~2", "a-classic@k", "a@kk"}
        self.assertEqual(hosts.newest(names, "a@k"), "a@k~3")
        self.assertEqual(hosts.newest({"a@kk"}, "a@k"), None)
        self.assertEqual(hosts.newest({"a-classic@k"}, "a-classic@k"), "a-classic@k")


def state(host, replays=0, util=0, game="", lock="free", have=(), built=True):
    return {"host": host, "replays": replays, "util": util, "game": game, "lock": lock, "error": None,
            "built": {"b"} if built else set(), "keys": {"b": ("sha", "k")}, "have": set(have), "named": set()}


class HostChoice(unittest.TestCase):
    def pick(self, states, what="run"):
        import argparse
        args = argparse.Namespace(what=what, build="b", name=None, moment="a50_shields", classic=None, at=None)
        # (what a helper recorded: the moment to 46 s; run asks for it by --moment alone)
        rid = hosts.shared_id("a50_shields", "k" + hosts.recipe_hash("a50_shields"), at=46)
        by_host = {s["host"]: s for s in states}
        for s in states:
            s["have"] = {rid if h == "R" else h for h in s["have"]}
        original = hosts.probe
        hosts.probe = lambda host, refs: by_host[host]
        try:
            return hosts.choose([s["host"] for s in states], hosts.needs_for(args), describe=False,
                                work=hosts.WORK[what])[0]
        finally:
            hosts.probe = original

    def test_least_busy_with_the_recording(self):
        self.assertEqual(self.pick([state("5900x", replays=2, have=["R"]), state("omarchy", replays=0, have=["R"]),
                                    state("bosgame", replays=0)]), "5900x")
        self.assertEqual(self.pick([state("5900x", replays=8, have=["R"]), state("omarchy", replays=0, have=["R"]),
                                    state("bosgame", replays=0)]), "omarchy")

    def test_owner_playing_never_chosen(self):
        self.assertEqual(self.pick([state("5900x", have=["R"], game="openh1"), state("omarchy", replays=2,
                                                                                    have=["R"])]), "omarchy")

    def test_copy_when_the_holder_is_full(self):
        # (16 replays on the 5900X: for a triage, copying to an idle omarchy beats waiting; for one try it does not)
        self.assertEqual(self.pick([state("5900x", replays=16, have=["R"]), state("omarchy")], "triage"), "omarchy")
        self.assertEqual(self.pick([state("5900x", replays=16, have=["R"]), state("omarchy")]), "5900x")

    def test_no_copy_when_the_holder_has_room(self):
        self.assertEqual(self.pick([state("5900x", replays=1, util=40, have=["R"]), state("omarchy")]), "5900x")

    def test_the_vm_given_a_copy_only_when_that_beats_waiting(self):
        # (the copy into the VM, through omarchy, costs more than one rig to another: a busy 5900X still wins)
        self.assertEqual(self.pick([state("5900x", replays=8, util=100, have=["R"]), state("bosgame")]), "5900x")
        self.assertEqual(self.pick([state("5900x", replays=40, util=100, have=["R"]), state("bosgame")]), "bosgame")

    def test_none_eligible(self):
        with self.assertRaises(SystemExit):
            self.pick([state("5900x", game="openh1", have=["R"]), state("omarchy", game="x")])


class ReplayFreshness(unittest.TestCase):
    """a replay built from another commit than its ref's is built again before a try (goat-rig build <ref> alone
    leaves the replay as it was); one built from the ref's commit is used as it is. The probe's real bash line run
    over a made-up rig home: a mirror with the ref at the second of two commits, the replay and goat-rig's stamp"""

    def setUp(self):
        self.home = tempfile.TemporaryDirectory()
        home = Path(self.home.name)
        repo = home / "goat-rig" / "repo.git"
        git = ["git", "-C", str(repo), "-c", "user.name=t", "-c", "user.email=t@t", "-c", "commit.gpgsign=false"]
        subprocess.run(["git", "init", "-q", str(repo)], check=True)
        self.commits = []
        for n in range(2):
            subprocess.run(git + ["commit", "-q", "--allow-empty", "-m", str(n)], check=True)
            self.commits.append(subprocess.run(git + ["rev-parse", "HEAD"], capture_output=True, text=True,
                                               check=True).stdout.strip())
        subprocess.run(git + ["branch", "-q", "-f", "rt-x", self.commits[1]], check=True)
        self.replay = home / "goat-rig" / "builds" / "rt-x" / "build" / "linux_x86_64" / "halo_replay"
        self.replay.parent.mkdir(parents=True)
        self.replay.write_text("binary")
        os.utime(self.replay, (1000, 1000))

    def tearDown(self):
        self.home.cleanup()

    def stamp(self, commit, at=2000):
        stamp = Path(str(self.replay) + ".built-from")
        stamp.write_text(commit + "\n")
        os.utime(stamp, (at, at))

    def line(self):
        env = {**os.environ, "HOME": self.home.name}
        return subprocess.run(["bash", "-c", hosts.replay_from_command("omarchy", "rt-x")], env=env,
                              capture_output=True, text=True, check=True).stdout.split()

    def probed(self):
        """probe's state from that line (rt2_bench's ssh stood in for)"""
        text = f"built rt-x\nfrom rt-x {' '.join(self.line())}\n"
        fake = types.ModuleType("rt2_bench")
        fake.ssh = lambda host, script: text
        fake.replay_path = lambda host, ref: f"goat-rig/builds/{ref}/build/linux_x86_64/halo_replay"
        saved = sys.modules.get("rt2_bench")
        sys.modules["rt2_bench"] = fake
        try:
            return hosts.probe("omarchy", ["rt-x"])
        finally:
            if saved is None:
                del sys.modules["rt2_bench"]
            else:
                sys.modules["rt2_bench"] = saved

    def test_stale_replay_is_built_again(self):
        self.stamp(self.commits[0])  # (built from the ref's older commit: the game built since, not the replay)
        self.assertEqual(self.line(), [self.commits[0], self.commits[1]])
        self.assertFalse(hosts.replay_fresh(*self.line()))
        self.assertNotIn("rt-x", self.probed()["built"])

    def test_fresh_replay_is_used(self):
        # (the negative control: the same rig, the stamp naming the ref's commit)
        self.stamp(self.commits[1])
        self.assertTrue(hosts.replay_fresh(*self.line()))
        self.assertIn("rt-x", self.probed()["built"])

    def test_unknown_replay_is_built_again(self):
        self.assertEqual(self.line()[0], "-")  # (no stamp: built before stamps, or some other way)
        self.assertNotIn("rt-x", self.probed()["built"])
        self.stamp(self.commits[1], at=500)  # (the binary newer than its stamp: built again since by hand)
        self.assertFalse(hosts.replay_fresh(*self.line()))


class ReplayLaunchStamp(unittest.TestCase):
    """every replay launched on a rig (rt2_scorecard.remote_script's rt2_stability.replay_check: the workbench,
    demo_to_recording, rt2_bench_remake, the kept replay) is refused when its tree moved on without it (a game-only
    build), and starts when its stamp names the tree's commit. The real launch lines over a made-up rig home"""

    def setUp(self):
        import rt2_stability  # (rt2_scorecard's launch lines; rt2_scorecard itself needs numpy)
        self.stability = rt2_stability
        self.home = tempfile.TemporaryDirectory()
        self.tree = Path(self.home.name) / "goat-rig" / "builds" / "master"
        git = ["git", "-C", str(self.tree), "-c", "user.name=t", "-c", "user.email=t@t", "-c", "commit.gpgsign=false"]
        subprocess.run(["git", "init", "-q", str(self.tree)], check=True)
        self.commits = []
        for n in range(2):
            subprocess.run(git + ["commit", "-q", "--allow-empty", "-m", str(n)], check=True)
            self.commits.append(subprocess.run(git + ["rev-parse", "HEAD"], capture_output=True, text=True,
                                               check=True).stdout.strip())
        self.replay = "goat-rig/builds/master/build/linux_x86_64/halo_replay"
        binary = Path(self.home.name) / self.replay
        binary.parent.mkdir(parents=True)
        binary.write_text("binary")
        os.utime(binary, (1000, 1000))
        self.stamp_file = Path(str(binary) + ".built-from")

    def tearDown(self):
        self.home.cleanup()

    def launch(self, commit):
        self.stamp_file.write_text(commit + "\n")
        os.utime(self.stamp_file, (2000, 2000))
        script = "\n".join(["set -e", *self.stability.replay_check(self.replay), "echo started"])
        return subprocess.run(["bash", "-c", script], env={**os.environ, "HOME": self.home.name},
                              capture_output=True, text=True)

    def test_stale_replay_refused(self):
        result = self.launch(self.commits[0])  # (the tree at the newer commit, the replay the older one's)
        self.assertEqual(result.returncode, self.stability.REPLAY_STALE)
        self.assertNotIn("started", result.stdout)
        self.assertIn(self.commits[0], result.stderr)

    def test_fresh_replay_started(self):
        result = self.launch(self.commits[1])  # (the negative control: the stamp names the tree's commit)
        self.assertEqual((result.returncode, result.stdout.strip()), (0, "started"))


class RecordingUsedMatchesBuild(unittest.TestCase):
    """a recording reached by --name through a link (an alias, a link made by hand to an old shared folder) is
    checked by the key stored with the folder it really is, against the build's: refused when they differ, used
    when they match. The real rig script run over a made-up rig home"""

    def test_mismatched_link_refused_matching_used(self):
        import argparse
        recipe = hosts.recipe_hash("a50_shields")
        old, new = "0123456789ab" + recipe, "ba9876543210" + recipe
        with tempfile.TemporaryDirectory() as home:
            bench = Path(home) / "goat-rig" / "rt2-bench"
            for key in (old, new):
                folder = bench / "shared" / f"a50_shields@{key}"
                folder.mkdir(parents=True)
                (folder / "manifest.json").write_text(f'{{"key": "{key}", "moment": "a50_shields"}}')
                (folder / "meta.json").write_text('{"moment": "a50_shields", "sha": "abc"}')
            (bench / "hm-a50").symlink_to(f"shared/a50_shields@{old}")
            (bench / "hm-a50-new").symlink_to(f"shared/a50_shields@{new}")
            # (a link wearing the build's key in its name, to the old folder)
            (bench / "shared" / f"a50_shields@{new}~2").symlink_to(f"a50_shields@{old}")
            fake = types.ModuleType("rt2_bench")
            fake.ssh = lambda host, script, check=True: subprocess.run(
                ["bash", "-s"], input=script, text=True, capture_output=True, check=True,
                env={**os.environ, "HOME": home}).stdout
            saved, key_of = sys.modules.get("rt2_bench"), hosts.key_of
            sys.modules["rt2_bench"] = fake
            hosts.key_of = lambda host, ref, recipe: ("sha", new[:12])
            os.environ.pop("RT2_DIAGNOSE", None)
            try:
                def check(name):
                    hosts.refuse_mismatch(argparse.Namespace(what="run", name=name, classic=None, host="omarchy",
                                                             build="master", moment="a50_shields"))
                for name in ("hm-a50", f"shared/a50_shields@{new}~2"):
                    with self.assertRaises(SystemExit) as refused:
                        check(name)
                    self.assertIn("REFUSED", str(refused.exception))
                    self.assertIn(old, str(refused.exception))
                # (the negative control: the build's own recording, by its link and by its folder)
                check("hm-a50-new")
                check(f"shared/a50_shields@{new}")
            finally:
                hosts.key_of = key_of
                if saved is None:
                    del sys.modules["rt2_bench"]
                else:
                    sys.modules["rt2_bench"] = saved


class SharedRecordingNamed(unittest.TestCase):
    """a shared recording asked for by its name (--name <id> or shared/<id>: a moment's -classic one), and run
    --setting-off, find that recording, not the moment's ray-traced one (after #1536 the classic reference fell back
    to the game's own shot)"""

    def needs(self, have, **given):
        import argparse
        args = argparse.Namespace(what="run", build="b", name=None, moment="a10_cryo", classic=None, at=None,
                                  setting_off=False)
        for k, v in given.items():
            setattr(args, k, v)
        s = state("omarchy", have=have)
        return hosts.needs_for(args)(s)

    def test_a_classic_recording_by_name(self):
        rid = hosts.shared_id("a10_cryo", "k" + hosts.recipe_hash("a10_cryo"), setting_off=True)
        for name in (rid, "shared/" + rid):
            needs, ready = self.needs([rid], name=name)
            self.assertIn(("shared-named", rid), needs)
            self.assertIn(("shared-named", rid), ready)
        # (negative control: a private name is still a private folder, missing here)
        needs, ready = self.needs([rid], name="playtest-b30-1747-r1538-classic")
        self.assertIn(("named", "playtest-b30-1747-r1538-classic"), needs)
        self.assertNotIn(("named", "playtest-b30-1747-r1538-classic"), ready)

    def test_setting_off_asks_for_the_classic_recording(self):
        on = hosts.shared_id("a10_cryo", "k" + hosts.recipe_hash("a10_cryo"), at=hosts.ANY_AT, any_sets="")
        off = hosts.shared_id("a10_cryo", "k" + hosts.recipe_hash("a10_cryo"), setting_off=True, at=hosts.ANY_AT,
                              any_sets="")
        needs, _ = self.needs([], setting_off=True)
        self.assertIn(("shared", off), needs)
        self.assertNotIn(("shared", on), needs)


if __name__ == "__main__":
    unittest.main()
