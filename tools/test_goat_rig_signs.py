"""goat-rig's run summary (tools/rig/goat-rig's failed_signs, failure_signs): a render stream's refused record fails
the run though the game exited 0; a run without one is not failed. No rig: made-up logs."""

import importlib.machinery
import importlib.util
import unittest
from pathlib import Path

RIG = Path(__file__).resolve().parent / "rig" / "goat-rig"
loader = importlib.machinery.SourceFileLoader("goat_rig", str(RIG))
spec = importlib.util.spec_from_loader("goat_rig", loader)
rig = importlib.util.module_from_spec(spec)
loader.exec_module(rig)

LOG = """halo-host: render record: recording to /tmp/moment.hrpl
halo-host: render stream: display.ambient_occlusion "world"'s walk played twice, as the pre-pass's and as the surfaces'
halo-linux: bitmaps added to the map's
halo-host: render record: 1649 frames, 61367 records
halo-host: the game exited (0)
"""
ERROR = "halo-host: error: render stream: record 72 of 2080 bytes at 37698560: error 2"


class StreamErrorFails(unittest.TestCase):
    def test_error_fails_and_is_quoted(self):
        log = LOG.replace("halo-linux: bitmaps", ERROR + "\nhalo-linux: bitmaps")
        self.assertEqual(rig.failed_signs(log), [ERROR])
        self.assertIn(f"FAIL {ERROR}", rig.failure_signs(log))

    def test_backend_out_of_memory_fails(self):
        # (an image the device had no memory for: textures and the HUD left out of every picture after, silently)
        error = ("halo-host: error: vulkan: no memory for a 1024x1024 image of format 3 (4194304 bytes): the pictures "
                 "from here on are wrong (what it is missing left out)")
        log = LOG.replace("halo-linux: bitmaps", error + "\nhalo-linux: bitmaps")
        self.assertEqual(rig.failed_signs(log), [error])

    def test_ray_reconstruction_frame_not_recorded_fails(self):
        # (DLSS RR refused a frame, or said it did: the lighting undenoised from there on)
        error = ("halo-host: error: vulkan: DLSS Ray Reconstruction: a frame not recorded: the pictures from here on "
                 "are wrong (what it is missing left out)")
        log = LOG.replace("halo-linux: bitmaps", error + "\nhalo-linux: bitmaps")
        self.assertEqual(rig.failed_signs(log), [error])
        self.assertIn(f"FAIL {error}", rig.failure_signs(log))

    def test_negative_control_clean_log(self):
        self.assertEqual(rig.failed_signs(LOG), [])
        self.assertFalse(any(line.startswith("FAIL") for line in rig.failure_signs(LOG)))


if __name__ == "__main__":
    unittest.main()
