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


def test_map_biome_ground_shader_classification(tmp_path):
    """xgpu_vulkan_scenery_detect_map_biome() classifies every stock map from its actual
    BSP ground shaders so shared cross-map props (e.g. levels/c10/ in c40/b40 or
    levels/d20/ in a50) never hijack a map's ground biome."""
    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    if not cc:
        pytest.skip("C compiler unavailable")

    vulkan_dir = bake.ROOT.parent.parent / "port" / "linux" / "vulkan"
    scenery_c = vulkan_dir / "xgpu_vulkan_scenery.c"
    harness = tmp_path / "test_biome.c"
    harness.write_text(
        r"""
        #include <assert.h>
        #include <stdint.h>
        #include "xgpu_vulkan_scenery.h"

        #define ARR_LEN(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

        int main(void)
        {
            /* c40: shares levels/c10/ Flood & interior materials, but ground is b40 snow */
            const char *c40[] = {
                "levels\\c10\\shaders\\c10light 100blue",
                "levels\\c10\\devices\\flood_door\\shaders\\door",
                "levels\\c10\\scenery\\c10_plantclump\\shaders\\leaf",
                "levels\\c40\\scenery\\c40_snowbush_dark\\shaders\\c40_snowbush_dark",
                "levels\\b40\\shaders\\b40_cliff_snow",
                "levels\\b40\\shaders\\b40_cliff_ice",
                "levels\\b30\\shaders\\forerunner metal",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(c40, ARR_LEN(c40)) == XGPU_SCENERY_ROCK_SNOW);

            /* b40: shares levels/c10/ and levels/b30/ interior shaders, ground is b40 snow */
            const char *b40[] = {
                "levels/c10/shaders/c10light bright overhead",
                "levels/b30/shaders/metal trim",
                "levels/b40/shaders/b40_cliff_snow",
                "levels/b40/shaders/b40_cliff_wall",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(b40, ARR_LEN(b40)) == XGPU_SCENERY_ROCK_SNOW);

            /* a50: references a levels/d20/ shader and levels/c10/ lights, ground is a50 desert */
            const char *a50[] = {
                "levels/d20/shaders/covenant inviz coolant",
                "levels/c10/shaders/c10light 50paleblue",
                "levels/a50/shaders/a50 cell01_ground",
                "levels/a50/shaders/a50 cell01_top",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(a50, ARR_LEN(a50)) == XGPU_SCENERY_ROCK_DESERT);

            /* d20: reuses a50 cliffs/interiors, ground is d20 volcanic */
            const char *d20[] = {
                "levels/a50/shaders/covenant plate floor",
                "levels/a50/shaders/a50 cliff_inner",
                "levels/b40/shaders/b40_tubeenergy",
                "levels/d20/shaders/d20_ground",
                "levels/d20/shaders/d20_ground_outer",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(d20, ARR_LEN(d20)) == XGPU_SCENERY_ROCK_VOLCANIC);

            /* c10: shares a50 light_ground device + b40/b30 shaders, ground is c10 swamp/moss */
            const char *c10[] = {
                "levels/a50/devices/light_ground/shaders/light fixture ground",
                "levels/b40/shaders/b40_panels generic ext",
                "levels/c10/shaders/c10 moss",
                "levels/c10/shaders/swamp_a",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(c10, ARR_LEN(c10)) == XGPU_SCENERY_ROCK_FOREST);

            /* a30: Halo */
            const char *a30[] = {
                "levels/b30/shaders/forerunner wall",
                "levels/a30/shaders/a30 ground",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(a30, ARR_LEN(a30)) == XGPU_SCENERY_ROCK_FOREST);

            /* b30: Silent Cartographer */
            const char *b30[] = {
                "levels/b30/shaders/beach_sand",
                "levels/b30/shaders/cliffs",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(b30, ARR_LEN(b30)) == XGPU_SCENERY_ROCK_BEACH);

            /* bloodgulch: shares b30/b40/beavercreek shaders, ground is bloodgulch desert */
            const char *bloodgulch[] = {
                "levels/b30/shaders/forerunner panel",
                "levels/b40/shaders/b40_tubeenergy",
                "levels/test/beavercreek/shaders/beavercreek metal",
                "levels/test/bloodgulch/shaders/blood ground",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(bloodgulch, ARR_LEN(bloodgulch)) == XGPU_SCENERY_ROCK_DESERT);

            /* sidewinder: snow MP map */
            const char *sidewinder[] = {
                "levels/b30/shaders/forerunner wall",
                "levels/test/sidewinder/shaders/sidewinder ground",
                "levels/test/sidewinder/shaders/sidewinder ice",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(sidewinder, ARR_LEN(sidewinder)) == XGPU_SCENERY_ROCK_SNOW);

            /* beavercreek: forest MP map */
            const char *beavercreek[] = {
                "levels/b30/shaders/forerunner wall",
                "levels/test/beavercreek/shaders/beavercreek ground",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(beavercreek, ARR_LEN(beavercreek)) == XGPU_SCENERY_ROCK_FOREST);

            /* ratrace: indoor MP map (no terrain ground shader; borrows 1 beavercreek cliff + b30/b40) */
            const char *ratrace[] = {
                "levels/b30/shaders/forerunner wall",
                "levels/b40/shaders/b40_panels generic ext",
                "levels/test/beavercreek/shaders/beavercreek cliffs",
                "levels/test/ratrace/shaders/rat cave floor",
                "levels/test/ratrace/shaders/ratlwhite",
                "levels/test/ratrace/shaders/ratlred",
            };
            assert(xgpu_vulkan_scenery_detect_map_biome(ratrace, ARR_LEN(ratrace)) == XGPU_SCENERY_ROCK_DESERT);

            /* Per-surface archetype classification on mixed-surface retail & Custom Edition maps */
            {
                uint32_t prof = 0u;
                uint32_t fam;

                /* b40 / c40: mixed snow canyon floor, frozen glacial ice lakes, dark rock wall, snow ledges */
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliff_cmap", XGPU_SCENERY_ROCK_SNOW, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SNOW_DRIFT);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliff_cmapb", XGPU_SCENERY_ROCK_SNOW, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SNOW_DRIFT);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliff_ice", XGPU_SCENERY_ROCK_SNOW, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_GLACIAL_ICE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliff_iceb", XGPU_SCENERY_ROCK_SNOW, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_GLACIAL_ICE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliff_wall", XGPU_SCENERY_ROCK_SNOW, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_SNOW_ROCK);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliff_snow", XGPU_SCENERY_ROCK_SNOW, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_SNOW_LEDGE);

                /* sidewinder: snow ground + glacial ice floor + glacial ice cliff */
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/sidewinder/shaders/sidewinder ground", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SNOW_DRIFT);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/sidewinder/shaders/sidewinder ice", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_GLACIAL_ICE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/sidewinder/shaders/sidewinder cliff", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_ICE);

                /* c10: swamp mud (including submerged mud beds) + mossy forest floor + mossy boulders */
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/swamp_a", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SWAMP_MUD);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/swamp_b_outer", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SWAMP_MUD);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/swamp_a_underwater", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SWAMP_MUD);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/swamp_b_underwater", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SWAMP_MUD);
                assert(xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/swamp_water", XGPU_SCENERY_ROCK_FOREST, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/c10 moss", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_FOREST_LOAM);
                fam = xgpu_vulkan_scenery_classify_shader_ex("scenery/rocks/boulder_moss_large/shaders/boulder_moss_large", XGPU_SCENERY_ROCK_DESERT, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_ROCK && prof == XGPU_SCENERY_ROCK_FOREST);

                /* a30: forest loam + wet riverbed + granite/slate cliffs */
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/a30/shaders/cell01_ground", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_FOREST_LOAM);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/a30/shaders/cell02_riverbed", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SWAMP_MUD);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/a30/shaders/cliff rock", XGPU_SCENERY_ROCK_FOREST, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_GRANITE_SLATE);

                /* b30, bloodgulch, beavercreek boulder, a50, d20, d40 */
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b30/shaders/beach", XGPU_SCENERY_ROCK_BEACH, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_BEACH_SAND);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/b30/shaders/cliffs", XGPU_SCENERY_ROCK_BEACH, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_COASTAL_SANDSTONE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/bloodgulch/shaders/blood ground", XGPU_SCENERY_ROCK_DESERT, 2, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_DESERT_HARDPAN);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/bloodgulch/shaders/cap_cliff01b", XGPU_SCENERY_ROCK_DESERT, 2, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_SANDSTONE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/beavercreek/shaders/beavercreek boulder", XGPU_SCENERY_ROCK_DESERT, 2, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_SANDSTONE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/beavercreek/shaders/beavercreek boulder", XGPU_SCENERY_ROCK_FOREST, 2, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_GRANITE_SLATE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/a50/shaders/a50 cliff_inner", XGPU_SCENERY_ROCK_DESERT, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_SANDSTONE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/a50/shaders/a50 cliff_inner", XGPU_SCENERY_ROCK_VOLCANIC, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_BASALT);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/d20/shaders/d20_ground", XGPU_SCENERY_ROCK_VOLCANIC, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_VOLCANIC_ASH);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/d40/shaders/d40_terrain", XGPU_SCENERY_ROCK_DESERT, 1, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_DESERT_HARDPAN);

                /* Halo PC outdoor MP maps: timberland, deathisland, dangercanyon, icefields, infinity, gephyrophobia, chillout */
                {
                    const char *timberland[] = { "levels/b30/shaders/metal flat generic", "levels/test/timberland/shaders/timberland_ground" };
                    const char *deathisland[] = { "levels/b30/shaders/metal flat generic", "levels/test/deathisland/shaders/deathisland_sand" };
                    const char *dangercanyon[] = { "levels/b30/shaders/metal flat generic", "levels/test/dangercanyon/shaders/dangercanyon_ground" };
                    const char *icefields[] = { "levels/b30/shaders/metal flat generic", "levels/test/icefields/shaders/icefields_snow" };
                    const char *infinity[] = { "levels/b30/shaders/metal flat generic", "levels/test/infinity/shaders/infinity_ground" };
                    const char *gephyro[] = { "levels/b30/shaders/metal flat generic", "levels/test/gephyrophobia/shaders/gephyrophobia_snow" };
                    const char *chillout[] = { "levels/b30/shaders/metal flat generic", "levels/test/chillout/shaders/chillout plate floor" };

                    assert(xgpu_vulkan_scenery_detect_map_biome(timberland, ARR_LEN(timberland)) == XGPU_SCENERY_ROCK_FOREST);
                    assert(xgpu_vulkan_scenery_detect_map_biome(deathisland, ARR_LEN(deathisland)) == XGPU_SCENERY_ROCK_BEACH);
                    assert(xgpu_vulkan_scenery_detect_map_biome(dangercanyon, ARR_LEN(dangercanyon)) == XGPU_SCENERY_ROCK_VOLCANIC);
                    assert(xgpu_vulkan_scenery_detect_map_biome(icefields, ARR_LEN(icefields)) == XGPU_SCENERY_ROCK_SNOW);
                    assert(xgpu_vulkan_scenery_detect_map_biome(infinity, ARR_LEN(infinity)) == XGPU_SCENERY_ROCK_FOREST);
                    assert(xgpu_vulkan_scenery_detect_map_biome(gephyro, ARR_LEN(gephyro)) == XGPU_SCENERY_ROCK_SNOW);
                    assert(xgpu_vulkan_scenery_detect_map_biome(chillout, ARR_LEN(chillout)) == XGPU_SCENERY_ROCK_DESERT);

                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/timberland/shaders/timberland_dirt", XGPU_SCENERY_ROCK_FOREST, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_FOREST_LOAM);
                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/timberland/shaders/timberland_cliff", XGPU_SCENERY_ROCK_FOREST, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_GRANITE_SLATE);

                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/deathisland/shaders/deathisland_sand", XGPU_SCENERY_ROCK_BEACH, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_BEACH_SAND);
                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/deathisland/shaders/deathisland_cliff", XGPU_SCENERY_ROCK_BEACH, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_COASTAL_SANDSTONE);

                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/dangercanyon/shaders/dangercanyon_ground", XGPU_SCENERY_ROCK_VOLCANIC, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_VOLCANIC_ASH);
                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/dangercanyon/shaders/dangercanyon_cliff", XGPU_SCENERY_ROCK_VOLCANIC, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_BASALT);

                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/icefields/shaders/icefields_snow", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SNOW_DRIFT);
                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/icefields/shaders/icefields_ice", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_GLACIAL_ICE);
                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/icefields/shaders/icefields_ice_cliff", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_ICE);

                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/infinity/shaders/infinity_ground", XGPU_SCENERY_ROCK_FOREST, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_FOREST_LOAM);
                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/infinity/shaders/infinity_rock", XGPU_SCENERY_ROCK_FOREST, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_GRANITE_SLATE);

                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/gephyrophobia/shaders/gephyrophobia_snow", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SNOW_DRIFT);
                    fam = xgpu_vulkan_scenery_classify_shader_ex("levels/test/gephyrophobia/shaders/gephyrophobia_cliff", XGPU_SCENERY_ROCK_SNOW, 2, &prof);
                    assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_SNOW_ROCK);

                    /* Indoor shaders on chillout & c40_hall must stay strictly untouched */
                    assert(xgpu_vulkan_scenery_classify_shader_ex("levels/test/chillout/shaders/chillout plate floor", XGPU_SCENERY_ROCK_DESERT, 2, &prof) == XGPU_SCENERY_FAMILY_NONE);
                    assert(xgpu_vulkan_scenery_classify_shader_ex("levels/test/chillout/shaders/chillout metal flat", XGPU_SCENERY_ROCK_DESERT, 2, &prof) == XGPU_SCENERY_FAMILY_NONE);
                    assert(xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_panels generic ext", XGPU_SCENERY_ROCK_SNOW, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
                }

                /* Custom Edition mixed-surface shaders & token-boundary safety (no false positives) */
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/custom/island/shaders/glacier_ice", UINT32_MAX, 0, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_GLACIAL_ICE);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/custom/island/shaders/marsh_mud", UINT32_MAX, 0, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_SWAMP_MUD);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/custom/island/shaders/volcanic_ash", UINT32_MAX, 0, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_TERRAIN && prof == XGPU_SCENERY_TERRAIN_VOLCANIC_ASH);
                fam = xgpu_vulkan_scenery_classify_shader_ex("levels/custom/island/shaders/basalt_cliff", UINT32_MAX, 0, &prof);
                assert(fam == XGPU_SCENERY_FAMILY_CLIFF && prof == XGPU_SCENERY_CLIFF_BASALT);
                assert(xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_flashlight", XGPU_SCENERY_ROCK_SNOW, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
                assert(xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/c10_crashtree", XGPU_SCENERY_ROCK_FOREST, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
                assert(xgpu_vulkan_scenery_classify_shader_ex("levels/a10/shaders/service_panel", XGPU_SCENERY_ROCK_BEACH, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
                assert(xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliff_icefall", XGPU_SCENERY_ROCK_SNOW, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
                assert(xgpu_vulkan_scenery_classify_shader_ex("levels/b40/shaders/b40_cliffmetal", XGPU_SCENERY_ROCK_SNOW, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
                assert(xgpu_vulkan_scenery_classify_shader_ex("levels/c10/shaders/swamp pipes", XGPU_SCENERY_ROCK_FOREST, 1, &prof) == XGPU_SCENERY_FAMILY_NONE);
            }

            return 0;
        }
        """,
        encoding="utf-8",
    )
    binary = tmp_path / "test_biome"
    subprocess.run(
        [
            cc,
            "-std=gnu89",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-DXGPU_SCENERY_STANDALONE",
            f"-I{vulkan_dir}",
            str(scenery_c),
            str(harness),
            "-lm",
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)


def test_terrain_pom_and_material_invariants():
    """Verify Wave 52A POM, horizon self-shadowing, grazing-clamp, distance-fade,
    and zero-[[dont_unroll]] invariants across terrain, cliff, rock, and bake shaders."""
    vulkan_dir = bake.ROOT.parent.parent / "port" / "linux" / "vulkan"
    lt_dir = vulkan_dir / "lt"

    terrain_src = (lt_dir / "terrain_pbr.glsl").read_text(encoding="utf-8")
    rock_src = (lt_dir / "scenery_rock.glsl").read_text(encoding="utf-8")
    bake_src = (lt_dir / "lt2_surface_bake_terrain.comp").read_text(encoding="utf-8")
    synth_src = (vulkan_dir / "xgpu_vulkan_surface_synth.c").read_text(encoding="utf-8")

    # Zero [[dont_unroll]] anywhere in terrain/cliff/rock/bake shaders
    for name, src in [
        ("terrain_pbr.glsl", terrain_src),
        ("scenery_rock.glsl", rock_src),
        ("lt2_surface_bake_terrain.comp", bake_src),
    ]:
        assert "dont_unroll" not in src, f"{name} must never use [[dont_unroll]]"

    # POM + secant refinement + live sun horizon self-shadowing + 18..30m fade + 0.28 grazing clamp
    assert "terr_pom_march(" in terrain_src
    assert "terr_horizon_shadow(" in terrain_src
    assert "terr_lut_sun_dir(" in terrain_src
    assert "terr_lut_water_z(" in terrain_src
    assert "smoothstep(18.0, 30.0, dist_m)" in terrain_src
    assert "max(vz_abs, 0.28)" in terrain_src
    assert "max(ndv_wall, 0.28)" in terrain_src
    assert "rockPomAndHorizon(" in rock_src
    assert "rock_lut_sun_dir(" in rock_src
    assert "smoothstep(18.0, 30.0, dist_m)" in rock_src
    assert "max(vz_abs, 0.28)" in rock_src

    # Baked cliff strata primary alpha stores true relief height st_c.x for POM
    assert "vec4(tb_encode_slope_normal(total_slope), st_c.x)" in bake_src
    # Exact Track 4 15-slot terrain LUT budget preserved
    assert "#define SURFACE_TERRAIN_LUT_COUNT 15u" in synth_src


def test_volumetric_grass_canopy_invariants():
    """Verify Wave 53A volumetric grass-canopy BRDF, multi-layer parallax turf depth,
    and upgraded clumped turf canopy LUT invariants across all grassy biomes."""
    vulkan_dir = bake.ROOT.parent.parent / "port" / "linux" / "vulkan"
    lt_dir = vulkan_dir / "lt"

    terrain_src = (lt_dir / "terrain_pbr.glsl").read_text(encoding="utf-8")
    bake_src = (lt_dir / "lt2_surface_bake_terrain.comp").read_text(encoding="utf-8")
    synth_src = (vulkan_dir / "xgpu_vulkan_surface_synth.c").read_text(encoding="utf-8")

    # Shared volumetric grass-canopy evaluator invoked across all 4 grassy biome paths (beach, desert, forest, swamp)
    assert "void terr_eval_grass_canopy(" in terrain_src
    assert terrain_src.count("terr_eval_grass_canopy(") >= 5, (
        "terr_eval_grass_canopy must be defined once and called across beach, desert, forest, and swamp grass"
    )
    assert "terr_eval_grass_carpet(" not in terrain_src

    # Near/mid POM + live-sun horizon shadowing into turf canopy with 18..32m smooth fade-out
    assert "POM_DEPTH_TURF_M" in terrain_src
    assert "smoothstep(18.0, 32.0, dist_m)" in terrain_src

    # All-distance physical volumetric canopy optics: Beer-Lambert thatch reveal, velvet sheen, backlit SSS, wind sweeps
    assert "exp(-tau_canopy / max(mu_v, 0.16))" in terrain_src
    assert "pow(clamp(1.0 - mu_v, 0.0, 1.0), 4.0)" in terrain_src
    assert "pow(max(dot(-v, sun_dir), 0.0), 3.2)" in terrain_src
    assert "TERR_WIND_R0" in terrain_src and "TERR_WIND_R1" in terrain_src

    # Upgraded organic fibrous thatch canopy LUT (no radial Voronoi starfish rosettes) inside 15-slot Track 4 budget
    assert "tb_turf_clump_layer(" not in bake_src
    assert "tb_turf_fiber_stratum(" in bake_src
    assert "tb_turf_canopy_eval(" in bake_src
    assert "vec4(tb_encode_slope_normal(total_slope), h_canopy)" in bake_src
    assert "vec4(thatch_ao, rough, tip_density, tb_pack_albedo_mod(mul))" in bake_src
    assert "#define SURFACE_TERRAIN_LUT_COUNT 15u" in synth_src
    assert "dont_unroll" not in terrain_src
    assert "dont_unroll" not in bake_src


def test_clutter_grass_brdf_slope_and_macro_mat_invariants(tmp_path):
    """Verify Wave 56B 64K 3-LOD grass blade carpet, living chlorophyll backlit SSS BRDF,
    deep root-to-tip AO, shadowed turf bed, transverse cross-blade normal rounding,
    continuous grassy slope coverage, wide asymmetric proto 3 meadow mats, and SPIR-V validity."""
    vulkan_dir = bake.ROOT.parent.parent / "port" / "linux" / "vulkan"
    lt_dir = vulkan_dir / "lt"

    frag_src = (lt_dir / "lt2_clutter_draw.frag").read_text(encoding="utf-8")
    vert_src = (lt_dir / "lt2_clutter_draw.vert").read_text(encoding="utf-8")
    scatter_src = (lt_dir / "lt2_clutter_scatter.comp").read_text(encoding="utf-8")
    cull_src = (lt_dir / "lt2_clutter_cull.comp").read_text(encoding="utf-8")
    di_core_src = (lt_dir / "pt_di_core.glsl").read_text(encoding="utf-8")
    terrain_pbr_src = (lt_dir / "terrain_pbr.glsl").read_text(encoding="utf-8")
    terrain_h_src = (vulkan_dir / "xgpu_vulkan_terrain.h").read_text(encoding="utf-8")
    inc_src = (vulkan_dir / "xgpu_vulkan_rt_clutter.inc").read_text(encoding="utf-8")

    # Zero [[dont_unroll]] in all clutter, terrain, and DI shaders
    for name, src in [
        ("lt2_clutter_draw.frag", frag_src),
        ("lt2_clutter_draw.vert", vert_src),
        ("lt2_clutter_scatter.comp", scatter_src),
        ("lt2_clutter_cull.comp", cull_src),
        ("pt_di_core.glsl", di_core_src),
        ("terrain_pbr.glsl", terrain_pbr_src),
    ]:
        assert "dont_unroll" not in src, f"{name} must never use [[dont_unroll]]"

    # 64K 3-LOD GPU-driven grass carpet (raster-only VisBuf, zero TLAS bloat)
    assert "#define XGPU_TERRAIN_CLUTTER_MAX_INSTANCES 65536u" in terrain_h_src
    assert "MAX_CLUTTER_INSTS    = 65536u" in scatter_src
    assert "clutter_mid_grass_r_zero(" in scatter_src
    assert "clutter_mid_grass_r_zero(" in cull_src
    assert "clutter_mid_grass_r_zero(" in vert_src

    # Living Halo 1 chlorophyll BRDF + deep root-to-tip AO + backlit SSS + shadowed turf bed
    assert "mix(0.18, 1.00, smoothstep(0.0, 0.52, h))" in frag_src
    assert "mix(0.74, 0.48, h)" in frag_src
    assert "vec3 f90_live" in frag_src
    assert "turf_target" in frag_src
    assert "max_luma" in frag_src
    assert "macro_r_bias" in frag_src
    assert "pow(max(dot(v.v, -l_dir), 0.0), 3.0)" in di_core_src
    assert "chloro_sss" in di_core_src
    assert "carpet_bed_w" in terrain_pbr_src
    assert "bed_canopy_ao" in terrain_pbr_src

    # Transverse cross-blade cylindrical normal rounding + per-blade pitch scatter + macro normal alignment
    assert "rib_curve" in vert_src
    assert "wside" in vert_src
    assert "scatter_k" in vert_src
    assert "macro_agg" in vert_src

    # Continuous grassy slope coverage + 1:1 terrain_pbr gdom match + Snow/Volcanic grass=0 + swirling proto 3 mats
    assert "biome == BIOME_SNOW || biome == BIOME_VOLCANIC" in scatter_src
    assert "slope_hill" in scatter_src
    assert "slope_cov" in scatter_src
    assert "vec2 sdir = gt.fn.xy / gxy_len;" in scatter_src
    assert "float swirl = terrain_noise2(" in scatter_src

    # Wide, low-profile, asymmetric 3-subpatch proto 3 meadow mat (24 tris / 40 verts) in xgpu_vulkan_rt_clutter.inc
    assert "rt_terrain_rebuild_macro_tuft_proto(" in inc_src
    assert "const uint32_t NUM_RIBBONS = 8u;" in inc_src
    assert "hub_xy[3][2]" in inc_src
    assert "XGPU_SCENERY_ROCK_SNOW" in inc_src and "XGPU_SCENERY_ROCK_VOLCANIC" in inc_src

    # Compile & validate all 4 clutter shaders against Vulkan 1.3 SPIR-V when tools are available
    if all(shutil.which(t) for t in ["glslangValidator", "spirv-val"]):
        for shader_name in [
            "lt2_clutter_draw.frag",
            "lt2_clutter_draw.vert",
            "lt2_clutter_scatter.comp",
            "lt2_clutter_cull.comp",
        ]:
            src_path = lt_dir / shader_name
            spv_path = tmp_path / (shader_name + ".spv")
            subprocess.run(
                ["glslangValidator", "-V", "--target-env", "vulkan1.3", "-o", str(spv_path), str(src_path)],
                check=True,
            )
            subprocess.run(
                ["spirv-val", "--target-env", "vulkan1.3", str(spv_path)],
                check=True,
            )


def test_arch_soso_door_classification_and_specular_aa_invariants(tmp_path):
    """Verify Wave 55A architectural SOSO/SENV_ON_MODEL door classification (Forerunner, Covenant,
    UNSC, Flood) with zero false positives on actors/weapons/vehicles/pickups/flora/lights, plus
    Kaplanyan-Hill specular AA, frequency separation, dual-scale LUT, and SPIR-V validity."""
    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    if not cc:
        pytest.skip("C compiler unavailable")

    vulkan_dir = bake.ROOT.parent.parent / "port" / "linux" / "vulkan"
    lt_dir = vulkan_dir / "lt"
    scenery_c = vulkan_dir / "xgpu_vulkan_scenery.c"
    harness = tmp_path / "test_arch_doors.c"
    harness.write_text(
        r"""
        #include <assert.h>
        #include <stdint.h>
        #include "xgpu_vulkan_scenery.h"

        static void assert_arch(const char *name, uint32_t eval_bits, float spec_bright, int has_normal,
            uint32_t want_faction, uint32_t want_type)
        {
            uint32_t prof = 0u;
            int ok = xgpu_vulkan_scenery_classify_arch_shader(name, eval_bits, spec_bright, has_normal, &prof);
            assert(ok == 1);
            assert(((prof >> 5u) & 3u) == want_faction);
            assert((prof & 0x1Fu) == want_type);
        }

        static void assert_not_arch(const char *name)
        {
            uint32_t prof = 0xFFu;
            int ok = xgpu_vulkan_scenery_classify_arch_shader(name, 0u, 0.5f, 0, &prof);
            assert(ok == 0);
        }

        int main(void)
        {
            /* Forerunner SOSO doors, platforms, bridges, and fixture frames (b30, b40, a30, c20) */
            assert_arch("levels/b40/devices/b40_outerdoor/shaders/b40_doorlock", 0u, 0.60f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/b30/devices/light fixtures/shaders/light frame", 0u, 0.0f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_TRIM_STRIP);
            assert_arch("levels/a30/devices/torpedo_bridge/shaders/metal flat generic bridge", 0u, 0.30f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/a30/devices/torpedo_bridge/shaders/metal strips narrow bridge", 0u, 0.30f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_TRIM_STRIP);
            assert_arch("levels/c20/devices/door_mainshaft/shaders/door_mainshaft", 0u, 1.0f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/c20/devices/door_large/shaders/metal flat generic-copper door", 0u, 0.0f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_COPPER_ALLOY);
            assert_arch("levels/c20/devices/door_large/shaders/metal panels generic door", 0u, 0.0f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/c20/devices/door_large/shaders/metal strips narrow door", 0u, 0.0f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_TRIM_STRIP);
            assert_arch("levels/c20/devices/platform/shaders/c20 platform", 0u, 0.68f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/c20/devices/platform/shaders/platform generator-copper", 0u, 0.0f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_COPPER_ALLOY);

            /* Covenant SOSO doors and light fixture housings (a50, d20) */
            assert_arch("levels/a50/devices/small door/shaders/covenant small door", 0u, 0.67f, 0,
                XGPU_ARCH_FACTION_COVENANT, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/a50/devices/mustering_door/shaders/mustering door", 0u, 0.60f, 0,
                XGPU_ARCH_FACTION_COVENANT, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/a50/devices/light_ceiling/shaders/light fixture metal", 0u, 0.54f, 0,
                XGPU_ARCH_FACTION_COVENANT, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/a50/devices/light_ground/shaders/light fixture ground", 0u, 0.42f, 0,
                XGPU_ARCH_FACTION_COVENANT, XGPU_ARCH_TYPE_METAL_PANEL);

            /* UNSC SOSO doors and structural rack mounts (a10, d40) */
            assert_arch("levels/a10/shaders/obj-door small", 0u, 0.39f, 0,
                XGPU_ARCH_FACTION_UNSC, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/a10/shaders/obj-door cryo", 0u, 0.39f, 0,
                XGPU_ARCH_FACTION_UNSC, XGPU_ARCH_TYPE_METAL_PANEL);
            assert_arch("levels/a10/shaders/obj-tech rack mount", 0u, 0.50f, 0,
                XGPU_ARCH_FACTION_UNSC, XGPU_ARCH_TYPE_TRIM_STRIP);

            /* Flood architectural door */
            assert_arch("levels/c10/devices/flood_door/shaders/door", 0u, 0.20f, 0,
                XGPU_ARCH_FACTION_FLOOD, XGPU_ARCH_TYPE_BIOMASS_FLESH);

            /* Structural MP flag/teleporter bases */
            assert_arch("scenery/teleporter_base/shaders/teleporter_base", 0u, 0.0f, 0,
                XGPU_ARCH_FACTION_FORERUNNER, XGPU_ARCH_TYPE_CONCRETE_STONE);

            /* Strict exclusions: glowing lock lights, symbols, sirens, holo, non-arch props,
             * characters, weapons, vehicles, pickups, flora, rocks, and Covenant R3 scenery */
            assert_not_arch("levels/b30/devices/doors/door small/shaders/door lock light");
            assert_not_arch("levels/a50/devices/small door/shaders/floor levels symbols");
            assert_not_arch("levels/b30/devices/light fixtures/shaders/area lights");
            assert_not_arch("levels/b30/devices/interior tech objects/holo control/shaders/holo control");
            assert_not_arch("levels/test/wizard/devices/wiz_alert_light/wizard light siren");
            assert_not_arch("levels/a10/shaders/obj-chair");
            assert_not_arch("levels/a10/shaders/obj oxy tank");
            assert_not_arch("levels/a10/shaders/bulletin board");
            assert_not_arch("levels/a10/shaders/obj-light lock");
            assert_not_arch("levels/a10/shaders/obj-shield charge");
            assert_not_arch("levels/a10/shaders/light-eye test");
            assert_not_arch("characters/cyborg/shaders/armor");
            assert_not_arch("weapons/pistol/fp/shaders/silver");
            assert_not_arch("vehicles/warthog/shaders/warthog hull");
            assert_not_arch("powerups/healthpack/shaders/healthpack");
            assert_not_arch("scenery/trees/tree_pine/shaders/pine_trunk");
            assert_not_arch("scenery/rocks/boulder/shaders/boulder");
            assert_not_arch("scenery/c_storage/shaders/c_storage");
            assert_not_arch("levels/b40/scenery/b40_snowbush/shaders/b40_snowbush");
            assert_not_arch("levels/c10/scenery/c10_lilypad/shaders/c10_lilypad");
            assert_not_arch("levels/b40/scenery/b40_metal_wide/shaders/b40_metaldamaged");
            assert_not_arch("levels/b40/scenery/b40_ctorch/shaders/ctorch");
            return 0;
        }
        """,
        encoding="utf-8",
    )
    binary = tmp_path / "test_arch_doors"
    subprocess.run(
        [
            cc,
            "-std=gnu89",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-DXGPU_SCENERY_STANDALONE",
            f"-I{vulkan_dir}",
            str(scenery_c),
            str(harness),
            "-lm",
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)

    # Verify Wave 55A signal-processing invariants & zero [[dont_unroll]]
    arch_pbr = (lt_dir / "arch_pbr.glsl").read_text(encoding="utf-8")
    bake_arch = (lt_dir / "lt2_surface_bake_arch.comp").read_text(encoding="utf-8")
    shade_arch = (lt_dir / "lt2_pt_primary_shade_arch.comp").read_text(encoding="utf-8")
    eval_pbr = (lt_dir / "pt_eval_pbr.glsl").read_text(encoding="utf-8")

    for name, src in [
        ("arch_pbr.glsl", arch_pbr),
        ("lt2_surface_bake_arch.comp", bake_arch),
        ("lt2_pt_primary_shade_arch.comp", shade_arch),
    ]:
        assert "dont_unroll" not in src, f"{name} must never use [[dont_unroll]]"

    # Kaplanyan-Hill specular AA over final combined normal + physical world-texel frequency separation
    assert "var_bump_deriv" in arch_pbr
    assert "var_bump_mip" in arch_pbr
    assert "var_bevel" in arch_pbr
    assert "var_lut" in arch_pbr
    assert "a2_aa = clamp(r2 * r2 + min(2.0 * var_total, 0.28)" in arch_pbr
    assert "w_bump_cm" in arch_pbr
    assert "w_alb_cm" in arch_pbr
    assert "arch_project_surface(" in arch_pbr
    assert "PBR_EVAL_BSP_ONLY" not in shade_arch
    assert "hot.astra_fam == PT_MAT_SCENERY_FAMILY_ARCH" in eval_pbr

    if all(shutil.which(t) for t in ["glslangValidator", "spirv-val"]):
        pt_dir = vulkan_dir / "pt"
        for shader_name in [
            "lt2_surface_bake_arch.comp",
            "lt2_pt_primary_shade_arch.comp",
            "lt2_pt_primary_shade_fast.comp",
            "lt2_visbuf_classify.comp",
        ]:
            src_path = lt_dir / shader_name
            spv_path = tmp_path / (shader_name + ".spv")
            subprocess.run(
                [
                    "glslangValidator",
                    "-V",
                    "--target-env",
                    "vulkan1.2",
                    f"-I{lt_dir}",
                    f"-I{pt_dir}",
                    "-o",
                    str(spv_path),
                    str(src_path),
                ],
                check=True,
            )
            subprocess.run(
                ["spirv-val", "--target-env", "vulkan1.2", str(spv_path)],
                check=True,
            )


def test_wave57a_ecological_field_micro_ring_and_humus_coupling(tmp_path):
    """Verify Wave 57A:
    1. Load-time BSP ecological shade_canopy field gates FOREST ferns (proto 4) strictly into
       shaded cliff/boulder pockets instead of wall-to-wall open sunlit a30 meadows.
    2. View-weighted world-locked 0.06 wu Ultra-Near micro-ring (Phase 7, tier 2) with 360-deg
       inner safety halo and exact 65,536-instance budget sums across all 5 biomes.
    3. Shadowed chlorophyll humus ground coupling, cliff-to-floor scree/moss seams, and
       physical 0..0.45 m capillary wet shorelines with zero [[dont_unroll]]."""
    vulkan_dir = bake.ROOT.parent.parent / "port" / "linux" / "vulkan"
    lt_dir = vulkan_dir / "lt"

    terrain_h = (vulkan_dir / "xgpu_vulkan_terrain.h").read_text(encoding="utf-8")
    terrain_c = (vulkan_dir / "xgpu_vulkan_terrain.c").read_text(encoding="utf-8")
    scatter_src = (lt_dir / "lt2_clutter_scatter.comp").read_text(encoding="utf-8")
    cull_src = (lt_dir / "lt2_clutter_cull.comp").read_text(encoding="utf-8")
    vert_src = (lt_dir / "lt2_clutter_draw.vert").read_text(encoding="utf-8")
    frag_src = (lt_dir / "lt2_clutter_draw.frag").read_text(encoding="utf-8")
    terrain_pbr = (lt_dir / "terrain_pbr.glsl").read_text(encoding="utf-8")

    # Zero [[dont_unroll]] in all touched shaders
    for name, src in [
        ("lt2_clutter_scatter.comp", scatter_src),
        ("lt2_clutter_cull.comp", cull_src),
        ("lt2_clutter_draw.vert", vert_src),
        ("lt2_clutter_draw.frag", frag_src),
        ("terrain_pbr.glsl", terrain_pbr),
    ]:
        assert "dont_unroll" not in src, f"{name} must never use [[dont_unroll]]"

    # View-weighted world-locked Ultra-Near 0.06 wu Micro-Ring (Phase 7, tier 2) bit-identical across shaders
    assert "#define XGPU_TERRAIN_CLUTTER_MICRO_STEP           0.06f" in terrain_h
    assert "#define XGPU_TERRAIN_CLUTTER_TIER_ULTRA_NEAR_GRASS 2u" in terrain_h
    assert "const float MICRO_STEP           = 0.06;" in scatter_src
    assert "if (pc.phase == 7u)" in scatter_src
    for name, src in [
        ("lt2_clutter_scatter.comp", scatter_src),
        ("lt2_clutter_cull.comp", cull_src),
        ("lt2_clutter_draw.vert", vert_src),
    ]:
        assert "if (tier == 2u)\n        return mix(2.20, 3.00, pow(u, 1.10));" in src, (
            f"{name} missing bit-identical tier-2 ultra-near dropout radius"
        )
    assert "cam_fwd_xy" in terrain_c
    assert "shade_canopy" in terrain_c and "gt.shade_canopy" in scatter_src

    # Radiometric shadowed chlorophyll humus ground coupling + cliff-base scree/moss + 0..0.45 m wet shoreline
    assert "deep_emerald_humus" in terrain_pbr
    assert "humus_bed_w" in terrain_pbr
    assert "smoothstep(-0.02, 0.45, z_cap_m)" in terrain_pbr
    assert "pow(max(res_col, vec3(0.001)), vec3(1.35)) * 0.52" in terrain_pbr
    assert "crease_div" in terrain_pbr and "seam_apron" in terrain_pbr and "bank_band" in terrain_pbr

    # Standalone C test verifying load-time shade_canopy cliff gating & 65536 budget sums
    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    if not cc:
        pytest.skip("C compiler unavailable")

    harness = tmp_path / "test_wave57a_terrain.c"
    harness.write_text(
        r"""
        #include <assert.h>
        #include <math.h>
        #include <stdint.h>
        #include <stdlib.h>
        #include <string.h>
        #include "xgpu_vulkan_terrain.h"

        static void build_test_mesh(struct xgpu_terrain_mesh_output *out, int add_cliffs)
        {
            const uint32_t N = 12u;
            const float step = 1.0f;
            uint32_t ground_verts = (N + 1u) * (N + 1u);
            uint32_t ground_tris = N * N * 2u;
            uint32_t wall_verts = add_cliffs ? 16u : 0u;
            uint32_t wall_tris = add_cliffs ? 8u : 0u;
            uint32_t x, y, t = 0u, v;

            memset(out, 0, sizeof(*out));
            out->vertex_count = ground_verts + wall_verts;
            out->tri_count = ground_tris + wall_tris;
            out->opaque_count = out->tri_count;
            out->ground_tri_count = ground_tris;
            out->positions = (float *)calloc((size_t)out->vertex_count * 3u, sizeof(float));
            out->attrs = (struct xgpu_terrain_rt_vertex *)calloc(out->vertex_count, sizeof(*out->attrs));
            out->indices = (uint32_t *)calloc((size_t)out->tri_count * 3u, sizeof(uint32_t));
            out->tri_materials = (uint16_t *)calloc(out->tri_count, sizeof(uint16_t));
            out->tri_is_ground = (uint8_t *)calloc(out->tri_count, 1u);

            for (y = 0u; y <= N; y++)
            {
                for (x = 0u; x <= N; x++)
                {
                    v = y * (N + 1u) + x;
                    out->positions[v * 3u + 0u] = (float)x * step - 6.0f;
                    out->positions[v * 3u + 1u] = (float)y * step - 6.0f;
                    out->positions[v * 3u + 2u] = 0.0f;
                    out->attrs[v].uv[0] = (float)x * 0.25f;
                    out->attrs[v].uv[1] = (float)y * 0.25f;
                }
            }
            for (y = 0u; y < N; y++)
            {
                for (x = 0u; x < N; x++)
                {
                    uint32_t v00 = y * (N + 1u) + x;
                    uint32_t v10 = v00 + 1u;
                    uint32_t v01 = v00 + (N + 1u);
                    uint32_t v11 = v01 + 1u;
                    out->indices[t * 3u + 0u] = v00;
                    out->indices[t * 3u + 1u] = v10;
                    out->indices[t * 3u + 2u] = v11;
                    out->tri_materials[t] = 0u;
                    out->tri_is_ground[t] = 1u;
                    t++;
                    out->indices[t * 3u + 0u] = v00;
                    out->indices[t * 3u + 1u] = v11;
                    out->indices[t * 3u + 2u] = v01;
                    out->tri_materials[t] = 0u;
                    out->tri_is_ground[t] = 1u;
                    t++;
                }
            }
            if (add_cliffs)
            {
                /* 4 steep vertical cliff walls (height 8 wu) enclosing the 4x4 wu pocket */
                static const float walls[4][4] = {
                    { -2.2f, -2.2f,  2.2f, -2.2f },
                    {  2.2f, -2.2f,  2.2f,  2.2f },
                    {  2.2f,  2.2f, -2.2f,  2.2f },
                    { -2.2f,  2.2f, -2.2f, -2.2f }
                };
                uint32_t w;
                for (w = 0u; w < 4u; w++)
                {
                    uint32_t bv = ground_verts + w * 4u;
                    out->positions[(bv + 0u) * 3u + 0u] = walls[w][0];
                    out->positions[(bv + 0u) * 3u + 1u] = walls[w][1];
                    out->positions[(bv + 0u) * 3u + 2u] = 0.0f;
                    out->positions[(bv + 1u) * 3u + 0u] = walls[w][2];
                    out->positions[(bv + 1u) * 3u + 1u] = walls[w][3];
                    out->positions[(bv + 1u) * 3u + 2u] = 0.0f;
                    out->positions[(bv + 2u) * 3u + 0u] = walls[w][2];
                    out->positions[(bv + 2u) * 3u + 1u] = walls[w][3];
                    out->positions[(bv + 2u) * 3u + 2u] = 8.0f;
                    out->positions[(bv + 3u) * 3u + 0u] = walls[w][0];
                    out->positions[(bv + 3u) * 3u + 1u] = walls[w][1];
                    out->positions[(bv + 3u) * 3u + 2u] = 8.0f;

                    out->indices[t * 3u + 0u] = bv + 0u;
                    out->indices[t * 3u + 1u] = bv + 1u;
                    out->indices[t * 3u + 2u] = bv + 2u;
                    out->tri_materials[t] = 1u;
                    out->tri_is_ground[t] = 0u;
                    t++;
                    out->indices[t * 3u + 0u] = bv + 0u;
                    out->indices[t * 3u + 1u] = bv + 2u;
                    out->indices[t * 3u + 2u] = bv + 3u;
                    out->tri_materials[t] = 1u;
                    out->tri_is_ground[t] = 0u;
                    t++;
                }
            }
        }

        int main(void)
        {
            const char *mat_names[2] = { "levels/a30/shaders/a30_grass", "levels/a30/shaders/cliff_rock" };
            struct xgpu_terrain_mesh_output open_bsp, cliff_bsp;
            struct xgpu_terrain_clutter_instance *insts;
            uint32_t pf[XGPU_TERRAIN_CLUTTER_PROTO_COUNT], pc[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
            float eye[3] = { 0.0f, 0.0f, 0.5f };
            float fwd[3] = { 1.0f, 0.0f, 0.0f };
            uint32_t b, p, n_open, n_cliff, open_ferns, cliff_ferns, open_grass, cliff_grass;

            /* 1. Every biome prototype budget must strictly sum to 65536 */
            for (b = 0u; b < 5u; b++)
            {
                uint32_t sum = 0u;
                xgpu_terrain_compute_proto_budgets(b, 0.65f, pf, pc);
                for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
                    sum += pc[p];
                assert(sum == XGPU_TERRAIN_CLUTTER_MAX_INSTANCES);
            }

            insts = (struct xgpu_terrain_clutter_instance *)calloc(
                XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, sizeof(*insts));
            assert(insts != NULL);

            /* 2. Open sunlit meadow: pure fine-blade grass ONLY (Wave 58 retired ferns & tall seed stalks) */
            build_test_mesh(&open_bsp, 0);
            n_open = xgpu_terrain_standalone_scatter(&open_bsp, mat_names, XGPU_SCENERY_ROCK_FOREST,
                NULL, 0u, eye, fwd, insts, XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, pf, pc);
            open_ferns = pc[4] + pc[5];
            open_grass = pc[0] + pc[1];
            assert(n_open > 1000u && open_grass > 1000u);
            assert(open_ferns == 0u);

            /* 3. Shaded cliff-enclosed pocket: pure fine-blade grass ONLY, zero fern rosettes */
            build_test_mesh(&cliff_bsp, 1);
            n_cliff = xgpu_terrain_standalone_scatter(&cliff_bsp, mat_names, XGPU_SCENERY_ROCK_FOREST,
                NULL, 0u, eye, fwd, insts, XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, pf, pc);
            cliff_ferns = pc[4] + pc[5];
            cliff_grass = pc[0] + pc[1];
            assert(n_cliff > 1000u && cliff_grass > 1000u);
            assert(cliff_ferns == 0u);

            free(insts);
            xgpu_terrain_mesh_output_free(&open_bsp);
            xgpu_terrain_mesh_output_free(&cliff_bsp);
            return 0;
        }
        """,
        encoding="utf-8",
    )
    binary = tmp_path / "test_wave57a_terrain"
    subprocess.run(
        [
            cc,
            "-std=gnu89",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-DXGPU_TERRAIN_STANDALONE",
            f"-I{vulkan_dir}",
            str(vulkan_dir / "xgpu_vulkan_terrain.c"),
            str(harness),
            "-lm",
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)


def test_wave58_pure_blade_meadow_and_worn_path_preservation(tmp_path):
    """Verify Wave 58:
    1. CLUTTER_ARCH_WOODLAND_FERN and CLUTTER_ARCH_TALL_SEED_GRASS are retired from all biome
       meadow slots (cap[4] == 0, cap[5] == 0) with budgets reallocated cleanly to pure slender
       Halo 1 fine-blade grass summing to exact 65536u across all 5 biomes.
    2. Worn dirt, sand, red-ochre, grey gravel, and mud paths on BEACH, DESERT, and FOREST —
       even on shaders named 'grass' and even with inverted c10 alpha — produce grass_mask == 0.0
       and zero grass instances on the path, while green meadow pixels produce lush grass with
       natural verge height tapering.
    3. All 5 biomes in terrain_pbr.glsl preserve worn paths with zero [[dont_unroll]]."""
    vulkan_dir = bake.ROOT.parent.parent / "port" / "linux" / "vulkan"
    lt_dir = vulkan_dir / "lt"

    terrain_c = (vulkan_dir / "xgpu_vulkan_terrain.c").read_text(encoding="utf-8")
    scatter_src = (lt_dir / "lt2_clutter_scatter.comp").read_text(encoding="utf-8")
    cull_src = (lt_dir / "lt2_clutter_cull.comp").read_text(encoding="utf-8")
    vert_src = (lt_dir / "lt2_clutter_draw.vert").read_text(encoding="utf-8")
    frag_src = (lt_dir / "lt2_clutter_draw.frag").read_text(encoding="utf-8")
    terrain_pbr = (lt_dir / "terrain_pbr.glsl").read_text(encoding="utf-8")

    # Zero [[dont_unroll]] in any touched shader
    for name, src in [
        ("lt2_clutter_scatter.comp", scatter_src),
        ("lt2_clutter_cull.comp", cull_src),
        ("lt2_clutter_draw.vert", vert_src),
        ("lt2_clutter_draw.frag", frag_src),
        ("terrain_pbr.glsl", terrain_pbr),
    ]:
        assert "dont_unroll" not in src, f"{name} must never use [[dont_unroll]]"

    # Zero active WOODLAND_FERN or TALL_SEED_GRASS entries in g_biome_clutter_specs
    specs_start = terrain_c.index("g_biome_clutter_specs[5]")
    specs_end = terrain_c.index("terrain_biome_clutter_spec_get", specs_start)
    specs_block = terrain_c[specs_start:specs_end]
    assert "CLUTTER_ARCH_WOODLAND_FERN" not in specs_block
    assert "CLUTTER_ARCH_TALL_SEED_GRASS" not in specs_block

    # Path verge tapering + flat road stone clearance + all-biome path preservation in shaders
    assert "float verge_h = mix(0.38, 1.0, smoothstep(0.16, 0.58, grass_mask));" in scatter_src
    assert "flat_path_center" in scatter_src
    assert "max(0.85, gdom)" not in scatter_src
    assert "max(0.80, gdom_desert)" not in scatter_src
    assert "trail_compact" in terrain_pbr
    assert "path_compact" in terrain_pbr
    assert "path_tread" in terrain_pbr
    assert "warm_trail" in terrain_pbr
    assert "moss_apron_ok" in terrain_pbr

    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    if not cc:
        pytest.skip("C compiler unavailable")

    harness = tmp_path / "test_wave58_paths.c"
    harness.write_text(
        r"""
        #include <assert.h>
        #include <math.h>
        #include <stdint.h>
        #include <stdlib.h>
        #include <string.h>
        #include "xgpu_vulkan_terrain.h"

        static void build_plane_mesh(struct xgpu_terrain_mesh_output *out)
        {
            const uint32_t N = 16u;
            uint32_t x, y, t = 0u, v;

            memset(out, 0, sizeof(*out));
            out->vertex_count = (N + 1u) * (N + 1u);
            out->tri_count = N * N * 2u;
            out->opaque_count = out->tri_count;
            out->ground_tri_count = out->tri_count;
            out->positions = (float *)calloc((size_t)out->vertex_count * 3u, sizeof(float));
            out->attrs = (struct xgpu_terrain_rt_vertex *)calloc(out->vertex_count, sizeof(*out->attrs));
            out->indices = (uint32_t *)calloc((size_t)out->tri_count * 3u, sizeof(uint32_t));
            out->tri_materials = (uint16_t *)calloc(out->tri_count, sizeof(uint16_t));
            out->tri_is_ground = (uint8_t *)calloc(out->tri_count, 1u);

            for (y = 0u; y <= N; y++)
            {
                for (x = 0u; x <= N; x++)
                {
                    v = y * (N + 1u) + x;
                    out->positions[v * 3u + 0u] = (float)x - 8.0f;
                    out->positions[v * 3u + 1u] = (float)y - 8.0f;
                    out->positions[v * 3u + 2u] = 0.0f;
                    out->attrs[v].uv[0] = (float)x / (float)N;
                    out->attrs[v].uv[1] = (float)y / (float)N;
                }
            }
            for (y = 0u; y < N; y++)
            {
                for (x = 0u; x < N; x++)
                {
                    uint32_t v00 = y * (N + 1u) + x;
                    uint32_t v10 = v00 + 1u;
                    uint32_t v01 = v00 + (N + 1u);
                    uint32_t v11 = v01 + 1u;
                    out->indices[t * 3u + 0u] = v00;
                    out->indices[t * 3u + 1u] = v10;
                    out->indices[t * 3u + 2u] = v11;
                    out->tri_materials[t] = 0u;
                    out->tri_is_ground[t] = 1u;
                    t++;
                    out->indices[t * 3u + 0u] = v00;
                    out->indices[t * 3u + 1u] = v11;
                    out->indices[t * 3u + 2u] = v01;
                    out->tri_materials[t] = 0u;
                    out->tri_is_ground[t] = 1u;
                    t++;
                }
            }
        }

        int main(void)
        {
            uint32_t pf[XGPU_TERRAIN_CLUTTER_PROTO_COUNT], pc[XGPU_TERRAIN_CLUTTER_PROTO_COUNT];
            uint32_t b, p;

            /* 1. Exact 65536 budget sums & zero WOODLAND_FERN / TALL_SEED_GRASS budgets across all 5 biomes */
            for (b = 0u; b < 5u; b++)
            {
                float ratios[3] = { -1.0f, 0.20f, 0.85f };
                int ri;
                for (ri = 0; ri < 3; ri++)
                {
                    uint32_t sum = 0u;
                    xgpu_terrain_compute_proto_budgets(b, ratios[ri], pf, pc);
                    assert(pc[4] == 0u);
                    assert(pc[5] == 0u);
                    for (p = 0u; p < XGPU_TERRAIN_CLUTTER_PROTO_COUNT; p++)
                        sum += pc[p];
                    assert(sum == XGPU_TERRAIN_CLUTTER_MAX_INSTANCES);
                }
            }

            /* 2. Worn-path grass_mask == 0.0 across BEACH, DESERT, FOREST — even on shaders named "grass",
             *    both has_blend_a = 0 and has_blend_a = 1, including inverted c10 mud alpha (a = 0)! */
            for (b = 0u; b < 3u; b++)
            {
                int hb;
                for (hb = 0; hb <= 1; hb++)
                {
                    /* Brown dirt Warthog road (a30/beavercreek) */
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 120u, 96u, 62u, 220u) == 0.0f);
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 120u, 96u, 62u, 110u) == 0.0f);
                    /* Tan sandy cliffside trail (b30) */
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 148u, 126u, 82u, 180u) == 0.0f);
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 148u, 126u, 82u, 20u) == 0.0f);
                    /* Red-ochre canyon road (bloodgulch/a50) */
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 145u, 96u, 60u, 200u) == 0.0f);
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 145u, 96u, 60u, 10u) == 0.0f);
                    /* Neutral grey gravel/rock path */
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 110u, 110u, 108u, 10u) == 0.0f);
                    /* Green meadow pixels MUST produce strong grass_mask */
                    assert(xgpu_terrain_standalone_sample_grass_mask(b, 1, hb, 62u, 105u, 36u, 12u) >= 0.80f);
                }
            }
            /* c10 swamp_a inverted alpha: brown mud at a=0 stays 0.0; green fungal moss at a=220 grows grass! */
            assert(xgpu_terrain_standalone_sample_grass_mask(XGPU_SCENERY_ROCK_FOREST, 1, 1, 96u, 92u, 42u, 0u) == 0.0f);
            assert(xgpu_terrain_standalone_sample_grass_mask(XGPU_SCENERY_ROCK_FOREST, 1, 1, 48u, 74u, 22u, 220u) >= 0.70f);
            /* Blood Gulch olive-green grass hill (a=10, g/r ~ 0.82) grows lush grass while bare red sand stays 0.0 */
            assert(xgpu_terrain_standalone_sample_grass_mask(XGPU_SCENERY_ROCK_DESERT, 0, 1, 98u, 88u, 52u, 10u) >= 0.75f);
            /* SNOW & VOLCANIC always 0.0 even on green-tinted pixels */
            assert(xgpu_terrain_standalone_sample_grass_mask(XGPU_SCENERY_ROCK_SNOW, 1, 1, 60u, 120u, 40u, 0u) == 0.0f);
            assert(xgpu_terrain_standalone_sample_grass_mask(XGPU_SCENERY_ROCK_VOLCANIC, 1, 1, 60u, 120u, 40u, 0u) == 0.0f);

            /* 3. End-to-end scatter on a shader named "grass" with a brown worn path down the middle (u in 0.35..0.65):
             *    ZERO grass instances inside x in [-1.8, +1.8], lush pure fine-blade grass on meadow flanks,
             *    ZERO proto 4/5 instances, and shorter verge scale near trail edges vs deep meadow! */
            {
                const char *mat_names[1] = { "levels/a30/shaders/a30_grass" };
                struct xgpu_terrain_mesh_output bsp;
                struct xgpu_terrain_clutter_instance *insts;
                uint8_t tex[64u * 4u * 4u];
                uint32_t tx, ty, i, n;
                float eye[3] = { 0.0f, 0.0f, 0.5f };
                float fwd[3] = { 1.0f, 0.0f, 0.0f };

                build_plane_mesh(&bsp);
                insts = (struct xgpu_terrain_clutter_instance *)calloc(
                    XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, sizeof(*insts));
                assert(insts != NULL);

                for (ty = 0u; ty < 4u; ty++)
                {
                    for (tx = 0u; tx < 64u; tx++)
                    {
                        uint8_t *px = tex + (ty * 64u + tx) * 4u;
                        float u = ((float)tx + 0.5f) / 64.0f;
                        float d_mid = fabsf(u - 0.5f);
                        if (d_mid < 0.14f)
                        {
                            /* Worn brown dirt Warthog road center (x in [-2.24, +2.24]) */
                            px[0] = 128u; px[1] = 102u; px[2] = 68u; px[3] = 220u;
                        }
                        else if (d_mid < 0.25f)
                        {
                            /* Trampled trail-edge verge (grass_mask ~ 0.17..0.32 -> short tapered blades) */
                            px[0] = 98u; px[1] = 102u; px[2] = 54u; px[3] = 165u;
                        }
                        else
                        {
                            /* Rich green Halo 1 highland meadow (grass_mask = 1.0 -> full blade height) */
                            px[0] = 64u; px[1] = 108u; px[2] = 38u; px[3] = 10u;
                        }
                    }
                }

                for (b = 0u; b < 3u; b++)
                {
                    int hb;
                    for (hb = 0; hb <= 1; hb++)
                    {
                        uint32_t path_grass = 0u, meadow_grass = 0u, verge_n = 0u, deep_n = 0u;
                        double verge_s = 0.0, deep_s = 0.0;

                        n = xgpu_terrain_standalone_scatter_with_tex(&bsp, mat_names, b, NULL, 0u,
                            0u, tex, 64u, 4u, hb, eye, fwd, insts, XGPU_TERRAIN_CLUTTER_MAX_INSTANCES, pf, pc);
                        assert(n > 500u);
                        assert(pc[4] == 0u && pc[5] == 0u);
                        for (i = 0u; i < n; i++)
                        {
                            uint32_t pid = insts[i].proto_flags & 0xFFu;
                            float px_w = insts[i].xform[0][3];
                            float sc = sqrtf(
                                insts[i].xform[0][0] * insts[i].xform[0][0] +
                                insts[i].xform[1][0] * insts[i].xform[1][0] +
                                insts[i].xform[2][0] * insts[i].xform[2][0]);
                            if (pid >= 6u)
                                continue;
                            assert(pid <= 3u);
                            if (fabsf(px_w) < 1.8f)
                                path_grass++;
                            else if (fabsf(px_w) > 4.6f)
                            {
                                meadow_grass++;
                                if (pid <= 1u) { deep_s += sc; deep_n++; }
                            }
                            else if (fabsf(px_w) >= 2.5f && fabsf(px_w) <= 3.7f && pid <= 1u)
                            {
                                verge_s += sc;
                                verge_n++;
                            }
                        }
                        assert(path_grass == 0u);
                        assert(meadow_grass > 300u);
                        if (verge_n > 20u && deep_n > 20u)
                            assert((verge_s / (double)verge_n) < (deep_s / (double)deep_n) * 0.85);
                    }
                }

                free(insts);
                xgpu_terrain_mesh_output_free(&bsp);
            }
            return 0;
        }
        """,
        encoding="utf-8",
    )
    binary = tmp_path / "test_wave58_paths"
    subprocess.run(
        [
            cc,
            "-std=gnu89",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-DXGPU_TERRAIN_STANDALONE",
            f"-I{vulkan_dir}",
            str(vulkan_dir / "xgpu_vulkan_terrain.c"),
            str(harness),
            "-lm",
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)
