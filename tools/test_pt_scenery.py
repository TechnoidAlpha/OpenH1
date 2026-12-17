"""Scenery compiler and portable material contract, without retail assets."""

import json
import shutil
import subprocess

import numpy as np
import pytest

from scenery import bake, catalog, preview


def test_placement_and_shader_matching():
    assert catalog.model_family(r"LEVELS\B40\scenery\b40_snowbush\b40_snowbush") == "bush"
    assert catalog.model_family("scenery/trees/oak") == "tree"
    assert catalog.model_family("scenery/debris/rocks_smoldering") is None
    assert catalog.material("tree", "trunk/whitebark_leaves") == "leaf"
    assert catalog.material("tree", "tree_wall_bark") == "bark"
    assert catalog.material("cliff", "levels/test/sidewinder/shaders/sidewinder cliff") == "ice"
    assert "levels/test/bloodgulch/shaders/cap_cliff01b" in catalog.WALLS
    for name in ["b40_cliff_ladder", "b40_cliffmetal", "b40_cliff_icefall"]:
        assert "levels/b40/shaders/"+name not in catalog.WALLS


def fixture():
    p = np.array([[0., 0., 0.], [0., 1., 0.], [1., 0., 0.]])
    return p, np.array([[0, 1, 2]]), p[:, :2], np.tile([0., 0., 1.], (3, 1))


def test_mesh_stride_budget_and_alignment():
    raw = fixture()
    assert bake.lod(raw, "beach", (3, 3)) is None
    assert len(bake.lod(raw, "beach", (3, 5))[1]) == 4
    buf = bytearray()
    info = bake.append_mesh(buf, raw)
    assert info == dict(offset=0, vertices=3, triangles=1)
    assert len(buf) == 108
    assert np.array_equal(np.frombuffer(buf, "<f4", 24).reshape(-1, 8)[:, 6:], raw[2])
    assert np.array_equal(np.frombuffer(buf, "<u4", offset=96), [0, 1, 2])


def test_cache_and_bounds(tmp_path):
    buf = bytearray()
    rec = bake.append_mesh(buf, fixture())
    model = dict(tag=7, path="scenery/rocks/test", family="rock", parts=[], placements=[],
                 shapes=[dict(permutation=0, lods=dict(near=rec))])
    pack = dict(version=1, profile="snow", map="sidewinder", profile_id=3, mesh_bytes=len(buf),
                mesh_sha256=bake.digest(buf), inventory=[[7, "mode", model["path"]]], models=[model], walls=[])
    bake.atomic(tmp_path/(pack["mesh_sha256"]+".bin"), buf)
    bake.atomic(tmp_path/"manifest.json", bake.encode(pack))
    assert bake.read(tmp_path) == (pack, bytes(buf))
    with pytest.raises(ValueError, match="digest"):
        bake.check(pack, buf[:-1])
    buf[-1] = 5
    pack["mesh_sha256"] = bake.digest(buf)
    with pytest.raises(ValueError, match="geometry"):
        bake.check(pack, buf)
    rec["offset"] = 4
    with pytest.raises(ValueError, match="range"):
        bake.check(pack, buf)
    (tmp_path/"manifest.json").write_text(json.dumps({"mesh_sha256":"../escape"}))
    with pytest.raises(ValueError, match="digest"):
        bake.read(tmp_path)


def test_cliff_keeps_uvs_and_signed_normals():
    vertices = np.zeros((3, 8), dtype="<f4")
    vertices[:, 3] = np.array([1023, 1025 << 11, 513 << 22], "<u4").view("<f4")
    vertices[:, 6:] = [[0, 1], [.1, -.2], [2, 3]]
    f = np.array([[0, 1, 2]])
    p, triangles, uv, n = preview.wall_batch(vertices, f)
    assert np.array_equal(n, np.diag([1., -1., -1.]))
    assert np.array_equal(p, vertices[:, :3]) and np.array_equal(uv, vertices[:, 6:])
    assert np.array_equal(f, triangles)


@pytest.mark.parametrize("stage", ["frag", "comp"])
def test_scenery_finish(tmp_path, stage):
    if not all(shutil.which(t) for t in ["glslangValidator", "spirv-val"]):
        pytest.skip("GLSL validation tools unavailable")
    source = tmp_path/("sample."+stage)
    output = tmp_path/"sample.spv"
    header = ("layout(location=0) out vec4 result;" if stage == "frag" else
              "layout(local_size_x=1) in; layout(binding=0) buffer Output { vec4 result; };")
    source.write_text("#version 450\n"+(bake.ROOT.parent/"rock_study/rock.glsl").read_text()+
                      (bake.ROOT/"surface.glsl").read_text()+header+"""
        layout(push_constant) uniform Input {int family, profile, tier; vec3 p;} args;
        void main(){
            SceneryFinish f=scenerySurface(args.family,args.profile,args.tier,args.p,vec3(0,0,1),
                                           vec3(3),vec3(.3),.01,1.);
            result=vec4(f.normal+f.color+f.f0+f.f90,f.roughness+f.transmission);
        }
    """)
    subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.2", "-o", output, source], check=True)
    subprocess.run(["spirv-val", "--target-env", "vulkan1.2", output], check=True)
