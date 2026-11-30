"""The render stream's WORLD_AO_MESH record kinds (port/linux/src/xgpu_stream.h's XGPU_WORLD_AO_MESH_*): every kind the
encoder writes is one the host's decoder (port/android/host/host_render_stream.c) takes, with its own size check, and
one the Vulkan backend's dispatch (port/linux/vulkan/xgpu_vulkan_stream.c) handles. A kind the encoder learns but the
decoder does not stops the whole stream with ray-traced lighting on (#1537's instance colours, fixed by #1538)."""
import re
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import read, mutated

STREAM = 'port/linux/src/xgpu_stream.h'
ENCODER = 'port/linux/src/xgpu_stream_encode.c'
DECODER = 'port/android/host/host_render_stream.c'
BACKEND = 'port/linux/vulkan/xgpu_vulkan_stream.c'


def kinds(header):
    """the kinds' names and numbers, as the header defines them"""
    return {name: int(value) for name, value in
            re.findall(r'^#define (XGPU_WORLD_AO_MESH_[A-Z_]+) (\d+)u$', header, re.M)}


def decoder_case(decoder):
    """the decoder's WORLD_AO_MESH case, up to the next case"""
    match = re.search(r'\tcase XGPU_STREAM_WORLD_AO_MESH:\n(.*?)\n\tcase ', decoder, re.S)
    assert match, "host_render_stream.c's case XGPU_STREAM_WORLD_AO_MESH"
    return match.group(1)


def faults(header, encoder, decoder, backend):
    """what is wrong with the kinds (empty: nothing)"""
    found = []
    named = kinds(header)
    numbers = sorted(named.values())
    if numbers != list(range(len(numbers))):
        found.append(f"the kinds are not numbered 0 to {len(numbers) - 1}: {sorted(named.items(), key=lambda k: k[1])}")
    last = max(named, key=named.get)
    case = decoder_case(decoder)
    # (the decoder's bound: the last kind's name, so a kind past it is refused and none before it is)
    bound = re.search(r'mesh->kind > (XGPU_WORLD_AO_MESH_[A-Z_]+)', case)
    if not bound or bound.group(1) != last:
        found.append(f"the decoder refuses kinds past {bound.group(1) if bound else 'nothing'}, not past the last, "
                     f"{last}")
    written = set(re.findall(r'XGPU_WORLD_AO_MESH_[A-Z_]+', encoder)) & set(named)
    for name in sorted(named):
        # (every kind but the plain triangles, the default of both, has its own size check in the decoder's case: a
        # test of it followed by its condition)
        checked = r'mesh->kind == %s( \|\| mesh->kind == XGPU_WORLD_AO_MESH_[A-Z_]+)*\)? &&' % name
        if name != 'XGPU_WORLD_AO_MESH_TRIANGLES' and not re.search(checked, case):
            found.append(f"the decoder has no check of {name}")
        if name != 'XGPU_WORLD_AO_MESH_TRIANGLES' and name in written and name not in backend:
            found.append(f"the backend's dispatch does not handle {name}, which the encoder writes")
    return found


def test_mesh_kinds_decoded():
    """every kind the encoder writes is decoded, size-checked and dispatched"""
    assert not faults(read(STREAM), read(ENCODER), read(DECODER), read(BACKEND))


def test_mesh_kinds_decoded_negative():
    """the decoder as before #1538 (the instance colours refused as past MATERIAL_FRAME): seen"""
    decoder = read(DECODER)
    decoder = mutated(decoder, 'mesh->kind > XGPU_WORLD_AO_MESH_INSTANCE_COLOURS', 'mesh->kind > XGPU_WORLD_AO_MESH_MATERIAL_FRAME')
    decoder = re.sub(r'\t\t\t\(mesh->kind == XGPU_WORLD_AO_MESH_INSTANCE_COLOURS && .*?\) \|\|\n', '', decoder, flags=re.S,
                     count=1)
    found = faults(read(STREAM), read(ENCODER), decoder, read(BACKEND))
    assert any('past XGPU_WORLD_AO_MESH_MATERIAL_FRAME' in fault for fault in found), found
    assert any('no check of XGPU_WORLD_AO_MESH_INSTANCE_COLOURS' in fault for fault in found), found
