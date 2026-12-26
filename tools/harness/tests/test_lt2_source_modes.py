"""Exercise PT source publication and hybrid bake transitions without Vulkan or map assets."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402


def program(fault=None):
    source = (read("port/linux/vulkan/xgpu_vulkan_lt2_bake.c") + "\n" +
              read("port/linux/vulkan/xgpu_vulkan_lt2_emitters.inc") + "\n" +
              read("port/linux/vulkan/xgpu_vulkan_lt2_hybrid_legacy.inc"))
    code = "\n".join(function(source, name) for name in (
        "lt2_bake_alpha_words", "lt2_bake_alpha_texels", "lt2_bake_texel_buffers", "lt2_bake_sources_settle",
        "lt2_bake_mode", "lt2_bake_glow_run", "lt2_bake_glow_busy", "lt2_bake_lights_bound", "lt2_bake_near",
        "xgpu_vulkan_lt2_pt_sources_draw", "lt2_sources_ready", "xgpu_vulkan_lt2_bake_settled",
        "xgpu_vulkan_lt2_bake_lamps_generation", "lt2_bake_hold_light", "lt2_bake_hold_letting",
        "xgpu_vulkan_lt2_bake_hold",
    ))
    if fault:
        code = mutated(code, *fault)
    defines = re.findall(
        r"^#define LT2_BAKE_(?:HOLD_\w+|STEADY_SECONDS|TEXEL_BYTES|SUNS|SKY_AT|SKY_MOST|LAMPS_AT|LAMPS_MOST|LAMP_WORDS|NEAR)\s+[^\n]+",
        source, re.M)
    defines += re.findall(r"^#define XGPU_STREAM_BAKE_HOLD_\w+[^\n]+", read("port/linux/src/xgpu_stream.h"), re.M)
    return build("lt2_source_modes", (("decls.inc", "\n".join(defines)), ("under_test.inc", code)))


@pytest.mark.parametrize("case", ["switch", "publish", "load", "allocation", "glow", "missing"])
def test_mode(case):
    status, output = run(program(), case)
    assert status == 0, output


@pytest.mark.parametrize("case,fault", [
    ("switch", ("bake.near_wanted++;", "")),
    ("allocation", ("bake.shown_held = bake.shown = bake.ready = 0;", "")),
    ("glow", ("*serial = xgpu_vulkan_serial();", "(void)serial;")),
    ("missing", ("return !bake.have_lattice && lt2_bake_lights_bound(frame);", "return 1;")),
    ("load", ("return light ? 0u : lt2_bake_hold_letting(now);",
              "return light || bake.sources_only ? 0u : lt2_bake_hold_letting(now);")),
    ("publish", ("bake.lamps_uploaded && bake.inputs &&", "bake.lamps_uploaded &&")),
    ("publish", ("if (!bake.present)\n\t\treturn !bake.have_lattice && lt2_bake_lights_bound(frame);\n\txgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, bake.lamps);",
                 "if (!bake.present)\n\t\treturn !bake.have_lattice && lt2_bake_lights_bound(frame);\n\txgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, bake.lamps_shown);")),
])
def test_negative_control(case, fault):
    status, output = run(program(fault), case)
    assert status == CHECK_FAILED, output
