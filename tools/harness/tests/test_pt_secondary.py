"""Record the actual wavefront secondary-emitter table lifecycle without a GPU."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure


def _extract_block(source, header):
    start = source.index(header)
    open_brace = source.index("{", start)
    depth = 1
    end = open_brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def program(fault=None):
    config_h = read("port/linux/vulkan/pt/pt_config.h")
    config_c = read("port/linux/vulkan/pt/pt_config.c")
    internal_h = read("port/linux/vulkan/pt/pt_internal.h")
    wf_internal_h = read("port/linux/vulkan/pt/pt_wf_internal.h")
    lt2_c = read("port/linux/vulkan/xgpu_vulkan_lt2.c")
    wf_res_c = read("port/linux/vulkan/pt/pt_wf_resources.c")
    wf_c = read("port/linux/vulkan/pt/pt_wavefront.c")

    decls = "\n".join((
        enum_with(config_h, "PT_CFG_SECONDARY_OFF"),
        structure(config_h, "pt_config"),
        enum_with(internal_h, "PT_WF_RAY_BYTES"),
        enum_with(internal_h, "PT_SECONDARY_OFF"),
        structure(internal_h, "pt_trace_args"),
        structure(internal_h, "pt_wf_args"),
        structure(internal_h, "lt2_pt_state"),
        structure(internal_h, "lt2_pt_native_view"),
        re.search(r"^#define PT_WF_COUNT_BYTES\b.*", wf_internal_h, re.M).group(0),
        re.search(r"^#define PT_WF_PROBE_BYTES\b.*", wf_internal_h, re.M).group(0),
        re.search(r"^#define PT_SECONDARY_BYTES\b.*", wf_internal_h, re.M).group(0),
        structure(wf_internal_h, "pt_wf_transient_layout"),
    ))

    commit_block = _extract_block(wf_c, "\tif (layout.use_secondary)\n\t{")
    flags_match = re.search(
        r"\(!layout\.use_secondary \? 0 : layout\.sec_budget \? 4 :\n\t\t\t\(\(layout\.sec_history \? 2 : 0\) \| \(lt2_pt\.secondary_mode == PT_SECONDARY_GUIDED\)\)\)",
        wf_c,
    )
    assert flags_match, "secondary flag computation not found in pt_wavefront.c"

    config_body = config_c[config_c.index("enum pt_cfg_kind"):]
    code = "\n".join((
        config_body,
        function(lt2_c, "xgpu_vulkan_pt_on"),
        function(wf_res_c, "pt_wf_feedback_continues"),
        function(wf_res_c, "pt_wf_feedback_remember"),
        function(wf_res_c, "pt_wf_ensure_transient_buffers"),
        "static int pt_wf_secondary_flags(struct pt_wf_transient_layout layout)\n{\n\treturn " +
        flags_match.group(0) + ";\n}",
        "static void pt_wf_commit_secondary(const struct xgpu_vulkan_lt2_frame *frame, uint64_t number, "
        "uint64_t generation, struct pt_wf_transient_layout layout)\n{\n" + commit_block + "\n}",
    ))
    if fault:
        code = mutated(code, *fault)
    return build("pt_secondary", (("decls.inc", decls), ("under_test.inc", code)))


def test_lifecycle():
    status, output = run(program(), "lifecycle")
    assert status == 0, output


@pytest.mark.parametrize("fault", [
    ("lt2_pt.secondary_read = lt2_pt.secondary_write;", "lt2_pt.secondary_read = previous;"),
    ("generation == lt2_pt.feedback_generation", "1"),
    ("number == lt2_pt.feedback_frame + 1", "1"),
    ("if (lt2_pt.secondary_mode != PT_SECONDARY_GUIDED && lt2_pt.secondary_mode != PT_SECONDARY_CONTROL)\n"
     "\t\t{\n"
     "\t\t\txgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_read);\n"
     "\t\t\txgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_write);\n"
     "\t\t\tlt2_pt.secondary_read = lt2_pt.secondary_write = NULL;\n"
     "\t\t}",
     "if (lt2_pt.secondary_mode != PT_SECONDARY_GUIDED && lt2_pt.secondary_mode != PT_SECONDARY_CONTROL)\n"
     "\t\t{\n"
     "\t\t\txgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_read);\n"
     "\t\t\txgpu_vulkan_lt2_buffer_free(lt2_pt.secondary_write);\n"
     "\t\t\tlt2_pt.secondary_write = NULL;\n"
     "\t\t}"),
    ("int bypass_secondary = out->use_lamp_grid && out->use_sharc && lt2_pt.secondary_mode == PT_SECONDARY_GUIDED &&\n"
     "\t\t\t!lt2_pt.secondary_force;",
     "int bypass_secondary = 0;"),
])
def test_negative_control(fault):
    status, output = run(program(fault), "lifecycle")
    assert status == CHECK_FAILED, output
