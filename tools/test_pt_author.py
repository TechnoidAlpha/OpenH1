"""Asset-free contracts for the offline material workflow. No device required."""

import json
import subprocess
import tomllib

import pt_finishes
import pytest
import vulkan_lt_shaders


def test_finishes():
    rows = pt_finishes.records()
    assert list(rows) == sorted(rows)
    assert pt_finishes.OUT.read_text() == pt_finishes.compile_table(rows)
    cameras = json.loads((pt_finishes.ART.parent / "pt_cameras.json").read_text())
    for item in rows.values():
        scene, i = item["view"].split("/")
        assert 0 <= int(i) < len(cameras[scene])
        assert 0 <= item["roughness"] <= item["recess"] <= 1


def test_manual_and_rejection():
    db = {
        "materials": {"tag": {"family": "tile", "confidence": "high", "view": "m/0", "why": "floor"}},
        "manual": {},
    }
    defaults = {"tile": {"roughness": 0.3, "range": [0.1, 0.6], "f0": 0.04}}
    db["manual"]["tag"] = {"roughness": 0.4, "recess": 0.6}
    assert dict(pt_finishes.resolve(db, defaults))["tag"]["roughness"] == 0.4
    for invalid in ({"recess": 0.2}, {"roughness": 0.7}, {"roughnes": 0.3}):
        db["manual"]["tag"] = invalid
        with pytest.raises(ValueError):
            list(pt_finishes.resolve(db, defaults))
    db["manual"]["tag"] = {"status": "rejected"}
    assert not list(pt_finishes.resolve(db, defaults))


def test_trial_preserves_best_match():
    settings = '["*"]\nglow_light=7\n["a/*"]\nglow_light=3\n["A/s"]\nemission_scale=2\n'
    rows = {key: {"roughness": 0.3, "f0": 0.5, "recess": 0.4} for key in ["a/s", "a/t", "b/w"]}
    trial = tomllib.loads(pt_finishes.trial_table(rows, settings))
    assert trial["a/s"] == {"emission_scale": 2, "roughness": 0.3, "reflectance": 0.5, "pt_recess": 0.4}
    assert trial["a/t"]["glow_light"] == 3 and trial["b/w"]["glow_light"] == 7
    assert "pt_recess" not in pt_finishes.trial_table(rows, settings, True)


def test_host_overlay_matches_trial(tmp_path):
    # Use the host parser, glob matcher, finish overlay, and canonical PbrMaterial baker directly.
    folder = pt_finishes.OUT.parent
    src_inc = folder.parent / "src"
    code = (folder / "xgpu_vulkan_lt2_materials.c").read_text()
    start = code.index("#define XGPU_VULKAN_LT2_OBJECT_GLOW_LIGHT")
    # Isolate the host table and canonical PbrMaterial baker from the Vulkan cubemap and buffer helpers.
    gpu = code.index("static float materials_smoothstep(")
    pbr_start = code.index("static uint16_t pbr_f32_to_f16(")
    sync_start = code.index("static void materials_sync_pbr(")
    finish = code.index("static void materials_finish(")
    end = code.index("void xgpu_vulkan_lt2_materials_names(")
    trial = tmp_path / "trial.toml"
    trial.write_text(pt_finishes.trial_table(pt_finishes.records(), pt_finishes.lt2_materials.TABLE.read_text()))
    source = tmp_path / "check.c"
    source.write_text(
        """
#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xgpu_stream.h"
#include "xgpu_pbr_material_abi.h"
#include "xgpu_vulkan_scenery.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_lt2_materials_table.inc"
static int xgpu_vulkan_rt_material_eval_pbr(uint32_t material, uint32_t *bits, uint32_t *cube, float *perp_a, float *para_a)
{
    (void)material; (void)bits; (void)cube; (void)perp_a; (void)para_a;
    return 0;
}
#define xgpu_vulkan_pt_on() 1
#define HOST_LOG_WARN 1
#define HOST_LOG_INFO 2
static void host_logf(int level, const char *format, ...) { (void)level; (void)format; }
"""
        + code[start:gpu] + code[pbr_start:sync_start] + code[finish:end]
        + """
int main(void) {
    static struct { const char *name; unsigned f, r, recess; } cases[] = {
#include "xgpu_vulkan_pt_finishes.inc"
    };
    struct materials_curated w = {0}, t = {0};
    materials_read();
    materials_finish("unknown", &w);
    assert(w.set == 0);
    t.set = MATERIALS_SPECULAR_TINT;
    t.spec_tint_rgba8 = 0xFF112233u;
    materials_finish("levels/b30/shaders/metal plate floor", &t);
    assert(t.set == (MATERIALS_SPECULAR_TINT | 17u));
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        const struct xgpu_pbr_material *pm;
        materials.names[i] = strdup(cases[i].name);
        assert(materials_match(i));
        pm = &materials.pbr[i];
        assert((pm->flags & (PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL)) ==
            (PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL));
        printf("%s %08x %08x %08x %08x %08x %08x %08x %f\\n",
            cases[i].name, pm->flags, pm->curated_rr, pm->spec_tint_rgba8,
            pm->emit_rad_b_scale, pm->coat_bump_scale, pm->relief_pom_bump,
            pm->relief_ao_cutoff, materials.glow_light[i]);
    }
    return 0;
}
"""
    )
    binary = tmp_path / "check"
    subprocess.run(["cc", "-I", folder, "-I", src_inc, source, "-lm", "-o", binary], check=True)

    def run(**env):
        return subprocess.check_output([binary], env=env)

    assert run(HALO_PT_MATERIAL_MODE="1") != run(HALO_PT_MATERIAL_MODE="2")
    assert run(HALO_PT_MATERIAL_MODE="2") == run(HALO_LT2_MATERIALS=str(trial))


def test_shader_outputs_unique():
    kernels = vulkan_lt_shaders.KERNELS + vulkan_lt_shaders.LT2_KERNELS
    assert len({vulkan_lt_shaders.kernel_name(s, d) for _, s, d in kernels}) == len(kernels)


def test_texture_vectors():
    pytest.importorskip("numpy")
    pytest.importorskip("PIL")
    from pt_inventory import decode

    info = {"width": 1, "height": 1, "flags": 16}
    assert decode(info | {"pixels": bytes([0]), "format": 17})[0, 0].tolist() == [122, 25, 204, 255]
    assert decode(info | {"pixels": bytes([0, 248]), "format": 6})[0, 0].tolist() == [255, 0, 0, 255]


def test_comparison():
    np = pytest.importorskip("numpy")
    pytest.importorskip("PIL")
    from pt_review import check_pair, oct_normal

    a = {"env": {"HALO_PT_MATERIAL_MODE": "0", "HALO_RANDOM_SEED": "1"}, "plays": 4, "shaders": "a"}
    check_pair(a, a | {"env": a["env"] | {"HALO_PT_MATERIAL_MODE": "2"}})
    for delta in ({"plays": 5}, {"shaders": "b"}, {"env": a["env"] | {"HALO_RANDOM_SEED": "2"}}):
        with pytest.raises(ValueError):
            check_pair(a, a | delta)
    assert np.allclose(
        oct_normal(np.array([[0.0, 0.0], [1.0, 1.0], [1.0, 0.0]])), [[0, 0, 1], [0, 0, -1], [1, 0, 0]]
    )


def test_regression(tmp_path):
    pytest.importorskip("numpy")
    image = pytest.importorskip("PIL.Image")
    from pt_review import colour, regression

    a, b = tmp_path / "a", tmp_path / "b"
    for folder in (a, b):
        (folder / "pose").mkdir(parents=True)
        image.new("RGB", (2, 2), tuple(colour("floor"))).save(folder / "pose/shader.png")
        image.new("RGB", (2, 2)).save(folder / "pose/after.png")
    assert not regression("pose", a, b, ["floor"])
    changed = image.new("RGB", (2, 2))
    changed.putpixel((0, 0), (0, 4, 0))
    changed.save(b / "pose/after.png")
    assert regression("pose", a, b, ["floor"])[0]["pixels"] == 1
    changed.save(b / "pose/shader.png")
    with pytest.raises(ValueError, match="coverage"):
        regression("pose", a, b, ["floor"])
