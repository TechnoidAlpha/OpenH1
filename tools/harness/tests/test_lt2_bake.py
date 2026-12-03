"""lt2's bake (port/linux/vulkan/xgpu_vulkan_lt2_bake.c): the lamps' alias table, the disk cache's packed texels read
back (and lt/lt2_bake_pack.comp packing them in the order read), the key's hash."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/vulkan/xgpu_vulkan_lt2_bake.c"
CASES = ["alias", "half", "unpack", "hash"]
FUNCTIONS = ["lt2_bake_put", "lt2_bake_get", "lt2_bake_alias", "lt2_bake_half", "lt2_bake_unpack",
             "lt2_bake_hash", "lt2_bake_hash_start"]

CONTROLS = {
    # the alias's remainder not carried: the large lamps drawn too often
    "alias-remainder": (("scaled[more] = scaled[more] + scaled[less] - 1.0f;", "scaled[more] = scaled[more] - 1.0f;"),
                        "alias"),
    # the back share read from the suns' half
    "unpack-back": (("out[7] = h[3];", "out[7] = h[7];"), "unpack"),
    # the suns' visibilities read from the wrong bytes
    "unpack-suns": (("(packed[7] >> (8 * k))", "(packed[7] >> (8 * (3 - k)))"), "unpack"),
}


def generated(fault=None):
    source = read(SOURCE)
    decls = "".join(re.findall(r"^#define LT2_BAKE_(?:SUNS|LAMPS_AT)\b[^\n]*\n", source, re.M))
    code = "\n".join(function(source, name) for name in FUNCTIONS) + "\n"
    if fault:
        code = mutated(code, *fault)
    return (("decls.inc", decls), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("lt2_bake", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", sorted(CONTROLS))
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("lt2_bake", generated(fault)), case)
    assert status == CHECK_FAILED, output


def test_pack_order():
    """The pack kernel's halves in the order lt2_bake_unpack reads them."""
    kernel = read("port/linux/vulkan/lt/lt2_bake_pack.comp")
    body = kernel.split("void main()")[1]
    halves = re.findall(r"lt2_bake_half2\(([^,()]+), ([^,()]+)\)", body)
    order = [name.strip() for pair in halves for name in pair]
    assert order == ["lamps.r", "lamps.g", "lamps.b", "back", "direction.x", "direction.y", "direction.z", "gather.r",
                     "gather.g", "gather.b", "moment.x", "moment.y", "moment.z", "0.0"]
    assert "packUnorm4x8(seen)" in body
