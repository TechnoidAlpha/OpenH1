"""lt2's bake (port/linux/vulkan/xgpu_vulkan_lt2_bake.c): the lamps' alias table, the half floats, the rounds' ends, the
key's hash, and the disk cache's packed texels read back (lt/lt2_bake_unpack.comp) in the order lt/lt2_bake_pack.comp
packs them."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

SOURCE = "port/linux/vulkan/xgpu_vulkan_lt2_bake.c"
CASES = ["alias", "fixtures", "grid", "half", "rounds", "hash"]
FUNCTIONS = ["lt2_bake_put", "lt2_bake_get", "lt2_bake_alias", "lt2_bake_half", "lt2_bake_round_end",
             "lt2_bake_hash", "lt2_bake_hash_start", "lt2_bake_luminance", "lt2_bake_still_lights"]

CONTROLS = {
    # the alias's remainder not carried: the large lamps drawn too often
    "alias-remainder": (("scaled[more] = scaled[more] + scaled[less] - 1.0f;", "scaled[more] = scaled[more] - 1.0f;"),
                        "alias"),
    # the rounds a tenth of the samples apart again: the first bounce only after 64 passes
    "rounds-even": (("pass == first * ((1u << k) - 1u)", "pass == first * k * 8u"), "rounds"),
    "suns-as-fixtures": (("lights->axis[3] == LT2_LIGHT_SUN", "0"), "fixtures"),
}


def generated(fault=None):
    source = (read(SOURCE) + "\n" +
              read("port/linux/vulkan/xgpu_vulkan_lt2_emitters.inc") + "\n" +
              read("port/linux/vulkan/xgpu_vulkan_lt2_hybrid_legacy.inc"))
    header = read("port/linux/vulkan/xgpu_vulkan_lt2.h")
    decls = "".join(re.findall(r"^#define LT2_BAKE_(?:SUNS|SKY_AT|SKY_MOST|LAMPS_AT|LAMPS_MOST|LAMP_STILL)\b[^\n]*\n",
                               source, re.M))
    decls += structure(header, "xgpu_vulkan_lt2_light") + "\n" + enum_with(header, "LT2_LIGHT_SUN") + "\n"
    code = function(read("port/linux/vulkan/xgpu_vulkan_lt2_lights.c"), "xgpu_vulkan_lt2_lights_still") + "\n"
    code += "\n".join(function(source, name) for name in FUNCTIONS) + "\n"
    if fault:
        code = mutated(code, *fault)
    code += function(source, "lt2_bake_grid_update") + "\n"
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


PACKED = ["lamps.r", "lamps.g", "lamps.b", "back", "direction.x", "direction.y", "direction.z", "gather.r", "gather.g",
          "gather.b", "moment.x", "moment.y", "moment.z", "0.0"]
# what each of the bake's six vec4s holds after a read (lt/lt2_still.glsl's layout, counts 1); 2 the suns' bytes
UNPACKED = {0: ["lamps.r", "lamps.g", "lamps.b", "1.0"], 1: ["direction.x", "direction.y", "direction.z", "back"],
            3: ["gather.r", "gather.g", "gather.b", "1.0"], 4: ["moment.x", "moment.y", "moment.z", "0.0"],
            5: ["gather.r", "gather.g", "gather.b", "1.0"]}


def unpack_problems(unpack):
    """What lt/lt2_bake_unpack.comp's text reads wrong of the pack's order ([] none)."""
    body = unpack.split("void main()")[1]
    problems = []
    # (the halves: a's four words then b's first three, two a word, the low one first)
    for line in ("vec2 v = lt2_bake_unhalf2(a[k]);", "h[2 * k] = v.x;", "h[2 * k + 1] = v.y;",
                 "vec2 v = lt2_bake_unhalf2(b[k]);", "h[8 + 2 * k] = v.x;", "h[8 + 2 * k + 1] = v.y;"):
        if line not in body:
            problems.append("the halves not read as packed: " + line)
    for quad, want in UNPACKED.items():
        found = re.search(r"lt2_bake_put\(t, %du, vec4\(([^;]*)\)\);" % quad, body)
        if not found:
            problems.append("vec4 %d not written" % quad)
            continue
        got = []
        for part in (p.strip() for p in found.group(1).split(",")):
            index = re.fullmatch(r"h\[(\d+)\]", part)
            got.append(PACKED[int(index.group(1))] if index else part)
        if got != want:
            problems.append("vec4 %d reads %s, not %s" % (quad, got, want))
    if "lt2_bake_put(t, 2u, unpackUnorm4x8(b.w));" not in body:
        problems.append("the suns' visibilities not read from the second word's last")
    return problems


def test_pack_order():
    """The pack kernel's halves in the order the unpack kernel reads them."""
    kernel = read("port/linux/vulkan/lt/lt2_bake_pack.comp")
    body = kernel.split("void main()")[1]
    halves = re.findall(r"lt2_bake_half2\(([^,()]+), ([^,()]+)\)", body)
    order = [name.strip() for pair in halves for name in pair]
    assert order == PACKED
    assert "packUnorm4x8(seen)" in body
    assert re.search(r"uvec4 b = uvec4\([^;]*packUnorm4x8\(seen\)\);", body)
    assert unpack_problems(read("port/linux/vulkan/lt/lt2_bake_unpack.comp")) == []


@pytest.mark.parametrize("fault", [
    # the back share read from the gather's half
    ("vec4(h[4], h[5], h[6], h[3])", "vec4(h[4], h[5], h[6], h[7])"),
    # the suns' visibilities read from the first word
    ("unpackUnorm4x8(b.w)", "unpackUnorm4x8(a.w)"),
    # b's halves read from the start
    ("h[8 + 2 * k] = v.x;", "h[2 * k] = v.x;"),
])
def test_unpack_negative_control(fault):
    unpack = read("port/linux/vulkan/lt/lt2_bake_unpack.comp")
    assert fault[0] in unpack
    assert unpack_problems(unpack.replace(fault[0], fault[1])) != []
