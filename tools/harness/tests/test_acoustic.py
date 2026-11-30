"""audio.propagation (prototype): acoustic_ab.c, the acoustic scene (port/linux/src/acoustic.c) with the real mixer of
dsound_sdl.c, the Xbox's way and the enhanced one through scripted scenes.

    python tools/harness/tests/test_acoustic.py render <directory>   every scene both ways, to WAV files
    python tools/harness/tests/test_acoustic.py checks | bench | trace <scene>
(MIXER_SOURCE=path: of another dsound_sdl.c)
"""

import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from harness import build, function, mutated, read  # noqa: E402
import test_mixer  # noqa: E402

SCENES = ["wall", "doorway", "corner", "door", "materials", "lean", "clear", "near"]


def generated(source=None, fault=None):
    """the mixer (test_mixer's) with dsound_sdl_stream_set_acoustic where the source has it, and the acoustic scene"""
    text = source if source is not None else read(test_mixer.SOURCE)
    code = test_mixer.generated(text)[0][1]
    if "dsound_sdl_stream_set_acoustic" in text:
        code += "\n#define HAVE_ACOUSTIC_SETTER\n" + function(text, "dsound_sdl_stream_set_acoustic") + "\n"
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code), ("acoustic.h", read("port/linux/src/acoustic.h")),
            ("acoustic.c", read("port/linux/src/acoustic.c")))


def program(source=None, fault=None):
    return build("acoustic_ab", generated(source, fault))


def raw(executable, scene):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "scene.raw"
        subprocess.run([str(executable), "raw", scene, str(path)], check=True, timeout=300, capture_output=True)
        return path.read_bytes()


def test_checks():
    result = subprocess.run([str(program()), "checks"], capture_output=True, text=True, timeout=300)
    assert result.returncode == 0, result.stdout + result.stderr


BASELINE = os.environ.get("BASELINE_SOURCE")


@pytest.mark.skipif(not BASELINE, reason="BASELINE_SOURCE: the dsound_sdl.c before audio.propagation")
@pytest.mark.parametrize("scene", SCENES)
def test_propagation_default_is_the_mix_as_it_was(scene):
    """audio.propagation "xbox" (the default): every scene through the HRTF, the reverb and the game's obstruction
    mixed by the mixer with the setting and by the mixer before it, to the bit"""
    before = raw(program(Path(BASELINE).read_text(encoding="latin-1")), scene)
    after = raw(program(), scene)
    assert hashlib.sha256(before).hexdigest() == hashlib.sha256(after).hexdigest()


def test_negative_control_acoustic_always_on():
    """a mixer that takes the acoustic path though the setting is off: the comparison above must catch it"""
    fault = ("\tif (stream->acoustic.on)\n\t{\n\t\tstream->direct = stream->acoustic.direct;",
             "\tif (1)\n\t{\n\t\tstream->direct = stream->acoustic.direct;")
    assert raw(program(fault=fault), "wall") != raw(program(), "wall")


if __name__ == "__main__":
    command = sys.argv[1] if len(sys.argv) > 1 else "checks"
    source = Path(os.environ["MIXER_SOURCE"]).read_text(encoding="latin-1") if os.environ.get("MIXER_SOURCE") else None
    executable = program(source)
    if command == "render":
        out = Path(sys.argv[2])
        out.mkdir(parents=True, exist_ok=True)
        gain = sys.argv[3] if len(sys.argv) > 3 else "1.0"
        for scene in SCENES:
            for mode in ("xbox", "enhanced", "inhouse"):
                result = subprocess.run([str(executable), "scene", scene, mode, str(out / f"{scene}-{mode}.wav"), gain],
                                        capture_output=True, text=True, timeout=600)
                print(result.stdout.strip() or result.stderr.strip())
    else:
        sys.exit(subprocess.run([str(executable), *sys.argv[1:]]).returncode)
