"""Recordings copied between the rigs (tools/rt2_bench_copy.py): a copy whose bytes, header or key differ from the
source's is refused and removed, a good one kept with its key; a copy is checked against the build's game side for
the platform it was recorded on. The real rig scripts run over made-up rig homes, one per rig."""

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench_copy as copier  # noqa: E402
import rt2_bench_hosts as hosts  # noqa: E402

KEY = "0123456789ab" + hosts.recipe_hash("a10_cryo")
RID = f"a10_cryo@{KEY}"


class Rigs(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.TemporaryDirectory()
        self.homes = {h: Path(self.root.name) / h for h in ("5900x", "omarchy")}
        folder = self.homes["5900x"] / "goat-rig" / "rt2-bench" / "shared" / RID
        folder.mkdir(parents=True)
        header = struct.pack("<8I", 0x4C505248, 8, 144, 4096, 8388608, 0, 0, 28)
        (folder / "moment.hrpl").write_bytes(header + os.urandom(4096))
        (folder / "meta.json").write_text('{"moment": "a10_cryo", "sha": "abc", "size": "1280x720", "frame": 9}')
        (folder / "manifest.json").write_text(json.dumps({"key": KEY, "moment": "a10_cryo", "platform": "linux"}))
        (folder / "game.log").write_text("log\n")
        (folder / "moment.hrpl.vkpipelines").write_text("the rig's own")
        self.registry = Path(self.root.name) / "rt2-recordings.md"
        self.registry.write_text("# list\n")
        self.corrupt = None
        fake = types.ModuleType("rt2_bench")
        fake.ssh = lambda host, script, check=True: subprocess.run(
            ["bash", "-s"], input=script, text=True, capture_output=True, check=True,
            env={**os.environ, "HOME": str(self.homes[host])}).stdout
        self.saved = {"module": sys.modules.get("rt2_bench"), "transfer": copier.transfer,
                      "registry": hosts.REGISTRY, "collect": hosts.collect, "free": copier.free_gb}
        sys.modules["rt2_bench"] = fake
        copier.transfer = self.transfer
        hosts.REGISTRY = self.registry
        hosts.collect = lambda host, keep=(): []
        copier.free_gb = lambda host: 500.0

    def tearDown(self):
        copier.transfer, copier.free_gb = self.saved["transfer"], self.saved["free"]
        hosts.REGISTRY, hosts.collect = self.saved["registry"], self.saved["collect"]
        if self.saved["module"] is None:
            del sys.modules["rt2_bench"]
        else:
            sys.modules["rt2_bench"] = self.saved["module"]
        self.root.cleanup()

    def bench(self, host):
        return self.homes[host] / "goat-rig" / "rt2-bench"

    def transfer(self, source, dest, name, part, files):
        into = self.bench(dest) / part
        into.mkdir(parents=True)
        for f in files:
            shutil.copy(self.bench(source) / name / f, into / f)
        if self.corrupt:
            self.corrupt(into)

    def test_good_copy_kept_with_its_key(self):
        self.assertEqual(copier.copy(f"shared/{RID}", "5900x", "omarchy"), f"shared/{RID}")
        there = self.bench("omarchy") / "shared" / RID
        record = json.loads((there / "copy.json").read_text())
        self.assertEqual((record["key"], record["platform"], record["header"][2]), (KEY, "linux", 28))
        self.assertFalse((there / "moment.hrpl.vkpipelines").exists())
        self.assertIn(f"shared/{RID} | omarchy (copy of 5900x's)", self.registry.read_text())
        # (again: the same files there already, used as they are)
        copier.copy(f"shared/{RID}", "5900x", "omarchy")

    def test_corrupted_or_mismatched_copy_refused(self):
        def flip(into):
            data = bytearray((into / "moment.hrpl").read_bytes())
            data[100] ^= 1
            (into / "moment.hrpl").write_bytes(bytes(data))

        def truncate(into):
            with (into / "moment.hrpl").open("r+b") as f:
                f.truncate(1000)

        def other_key(into):
            (into / "manifest.json").write_text(json.dumps({"key": "ffffffffffff", "platform": "linux"}))

        def other_stream(into):
            data = bytearray((into / "moment.hrpl").read_bytes())
            data[28:32] = struct.pack("<I", 29)
            (into / "moment.hrpl").write_bytes(bytes(data))

        for corrupt, said in ((flip, "SHA-256"), (truncate, "bytes"), (other_key, "manifest.json"),
                              (other_stream, "header")):
            with self.subTest(corrupt.__name__):
                self.corrupt = corrupt
                with self.assertRaises(SystemExit) as refused:
                    copier.copy(f"shared/{RID}", "5900x", "omarchy")
                self.assertIn("REFUSED", str(refused.exception))
                self.assertIn(said, str(refused.exception))
                # (nothing left: neither the recording nor its part folder)
                shared = self.bench("omarchy") / "shared"
                self.assertEqual([p.name for p in shared.iterdir()] if shared.exists() else [], [])
        # (the negative control: the same copy, untouched, is kept)
        self.corrupt = None
        copier.copy(f"shared/{RID}", "5900x", "omarchy")
        self.assertTrue((self.bench("omarchy") / "shared" / RID / "copy.json").exists())

    def test_another_recording_there_is_not_overwritten(self):
        other = self.bench("omarchy") / "shared" / RID
        other.mkdir(parents=True)
        (other / "moment.hrpl").write_bytes(b"another")
        (other / "meta.json").write_text("{}")
        with self.assertRaises(SystemExit) as refused:
            copier.copy(f"shared/{RID}", "5900x", "omarchy")
        self.assertIn("not overwritten", str(refused.exception))
        self.assertEqual((other / "moment.hrpl").read_bytes(), b"another")


class CopyCheckedForItsPlatform(unittest.TestCase):
    """a play-test recorded on a Linux rig and copied into the VM: checked against the build's LINUX game side (its
    copy.json's platform and key), refused when that differs"""

    def test_linux_copy_in_the_vm(self):
        with tempfile.TemporaryDirectory() as home:
            folder = Path(home) / "goat-rig" / "rt2-bench" / "playtest-x-r1080"
            folder.mkdir(parents=True)
            (folder / "meta.json").write_text('{"sha": "abc"}')
            fake = types.ModuleType("rt2_bench")
            fake.ssh = lambda host, script, check=True: subprocess.run(
                ["bash", "-s"], input=script, text=True, capture_output=True, check=True,
                env={**os.environ, "HOME": home}).stdout
            saved, key_of = sys.modules.get("rt2_bench"), hosts.key_of
            sys.modules["rt2_bench"] = fake
            # (the build's tree: one key per platform's game)
            hosts.key_of = lambda host, ref, recipe, platform=None: (
                "sha", {"linux": "aaaaaaaaaaaa", "windows": "bbbbbbbbbbbb", None: "bbbbbbbbbbbb"}[platform])
            os.environ.pop("RT2_DIAGNOSE", None)
            try:
                def check(key):
                    (folder / "copy.json").write_text(json.dumps({"key": key, "platform": "linux"}))
                    hosts.refuse_mismatch(argparse.Namespace(what="run", name="playtest-x-r1080", classic=None,
                                                             host="bosgame", build="master", moment="b30_fight"))
                check("aaaaaaaaaaaa")  # (the build's Linux key: used)
                for wrong in ("bbbbbbbbbbbb", "cccccccccccc"):  # (the VM's own platform's key, another game side)
                    with self.assertRaises(SystemExit) as refused:
                        check(wrong)
                    self.assertIn("REFUSED", str(refused.exception))
            finally:
                hosts.key_of = key_of
                if saved is None:
                    del sys.modules["rt2_bench"]
                else:
                    sys.modules["rt2_bench"] = saved


if __name__ == "__main__":
    unittest.main()
