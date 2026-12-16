"""Record the actual secondary-emitter table lifecycle without a GPU."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run


def program(fault=None):
    source = read("port/linux/vulkan/xgpu_vulkan_lt2.c")
    start = source.index("enum pt_secondary_mode")
    decls = source[start:source.index("} pt;", start) + len("} pt;")]
    decls += "\n" + re.search(r"^#define PT_SECONDARY_BYTES .*", source, re.M)[0]
    code = "\n".join(function(source, name) for name in (
        "pt_count", "xgpu_vulkan_pt_on", "pt_feedback_continues", "pt_feedback_remember",
        "pt_native_trace", "pt_secondary_trace", "pt_feedback_trace",
    ))
    if fault:
        code = mutated(code, *fault)
    return build("pt_secondary", (("decls.inc", decls), ("under_test.inc", code)))


def test_lifecycle():
    status, output = run(program(), "lifecycle")
    assert status == 0, output


@pytest.mark.parametrize("fault", [
    ("pt.secondary_read = pt.secondary_write;", "pt.secondary_read = previous;"),
    ("generation == pt.feedback_generation", "1"),
    ("number == pt.feedback_frame + 1", "1"),
    ("pt.secondary_read = pt.secondary_write = NULL;", "pt.secondary_write = NULL;"),
])
def test_negative_control(fault):
    status, output = run(program(fault), "lifecycle")
    assert status == CHECK_FAILED, output
