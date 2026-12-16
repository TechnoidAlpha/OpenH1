"""Exercise the renderer's secondary emitter proposal and RIS shaders on a four-light scene."""
from pathlib import Path
from struct import pack, unpack

import pytest

from harness import function

VULKAN = Path(__file__).resolve().parents[1] / "port/linux/vulkan"
SAMPLES = 1 << 18
GUIDED = 3
BUDGET = 4


class Sampler:
    def __init__(self, context):
        bake = (VULKAN / "lt/lt2_bake.glsl").read_text()
        functions = ("lt2_luminance", "lt2_bake_next", "lt2_bake_random", "lt2_bake_near_chance",
                     "lt2_bake_near_draw", "lt2_bake_lamps_near_which")
        source = (VULKAN / "tests/pt_secondary_sampling.comp").read_text()
        source = source.replace('#include "bake_functions"', "\n".join(function(bake, name) for name in functions))
        source = source.replace('#include "lt2_pt_secondary.glsl"', (VULKAN / "lt/lt2_pt_secondary.glsl").read_text())
        self.ctx = context
        self.shader = context.compute_shader(source)
        self.previous = context.buffer(reserve=65536 * 16)
        self.current = context.buffer(reserve=65536 * 16)
        self.result = context.buffer(reserve=SAMPLES * 16)
        for slot, buffer in enumerate((self.previous, self.current, self.result)):
            buffer.bind_to_storage_buffer(slot)
        self.run(operation=0)
        self.key, word_offset, _, _ = unpack("=4I", self.result.read(16))
        assert self.key and word_offset % 4 == 0 and word_offset < 65536 * 4
        self.offset = word_offset * 4

    def run(self, operation, mode=GUIDED, samples=64):
        self.shader["mode"].value = mode
        self.shader["operation"].value = operation
        self.shader.run(samples // 64)
        self.ctx.memory_barrier()

    def sample(self, mode, ids, collision=False, samples=SAMPLES):
        key = self.key + int(collision)
        self.previous.write(pack("=4I", key, *ids), self.offset)
        self.run(operation=2, mode=mode, samples=samples)
        return self.result.read(samples * 16)

    def vote(self, emitter, contribution, mode=GUIDED):
        self.shader["emitter"].value = emitter
        self.shader["contribution"].value = contribution
        self.run(operation=1, mode=mode)
        return unpack("=4I", self.current.read(16, self.offset))


@pytest.fixture(scope="module")
def sampler():
    moderngl = pytest.importorskip("moderngl")
    try:
        context = moderngl.create_standalone_context(backend="egl", require=450)
    except Exception as error:
        pytest.skip(f"requires an EGL OpenGL 4.5 context: {error}")
    try:
        yield Sampler(context)
    finally:
        context.release()


@pytest.mark.parametrize("mode, ids", [(BUDGET, (0, 0, 0)), (GUIDED, (2, 2, 3)),
                                       (GUIDED, (0, 2, 0)), (GUIDED, (0, 99, 2))])
def test_expected_light(sampler, mode, ids):
    np = pytest.importorskip("numpy")
    draws = sampler.sample(mode, ids)
    rgb = np.frombuffer(draws, dtype=np.float32).reshape(-1, 4)[:, :3]
    # Sum of all four emissions times their individual visibility. Allow five
    # standard errors of the mean, per channel, with a fixed reproducible seed.
    expected = np.array([0.75, 0.625, 3.5])
    mean = rgb.mean(axis=0, dtype=np.float64)
    error = 5 * rgb.std(axis=0, dtype=np.float64) / len(rgb) ** 0.5
    assert np.all(np.abs(mean - expected) <= error), (mean, expected, error)


def test_secondary_lookup(sampler):
    ids = (2, 2, 3)
    budget = sampler.sample(BUDGET, ids, samples=4096)
    assert sampler.sample(GUIDED, ids, samples=4096) != budget
    assert sampler.sample(1, ids, samples=4096) == budget  # cold cache
    assert sampler.sample(2, ids, samples=4096) == budget  # matched control
    assert sampler.sample(GUIDED, ids, collision=True, samples=4096) == budget
    assert sampler.sample(GUIDED, (0, 99, 2), samples=4096) == sampler.sample(GUIDED, (0, 0, 2), samples=4096)


def test_secondary_record(sampler):
    sampler.current.clear()
    key, first, second, third = sampler.vote(1, 50)
    assert key == sampler.key and first & 0xffff == 2 and second == third == 0
    assert sampler.vote(2, 10) == (key, first, 0, 0)
    assert sampler.vote(0, 100)[1] & 0xffff == 1
    collision = (key + 1, 19, 71, 42)
    sampler.current.write(pack("=4I", *collision), sampler.offset)
    assert sampler.vote(0, 100) == collision
    sampler.current.clear()
    assert sampler.vote(1, 50, BUDGET) == (0, 0, 0, 0)
