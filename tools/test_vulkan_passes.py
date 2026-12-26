"""The Vulkan core's pass/load actions and layered image views over a fake Vulkan,
and what a draw costs the render thread: the texture stages looked up again,
and the guest's memory found mapped without a system call.

Compiles the actual core; no GPU, display, game data or Vulkan loader is
needed. Vulkan headers come from configure's downloaded host dependencies
or the system installation.
"""

import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

import pytest

ROOT = Path(__file__).resolve().parent.parent



def host_platform(tmp_path):
    """port/linux/src's headers beside the host's platform.h (xgpu_vulkan_platform.h), not the game's, as
    tools/vulkan_build.py copies them for the Vulkan backend's sources: a quoted include looks beside its file first"""
    folder = tmp_path / "host_platform"
    folder.mkdir(exist_ok=True)
    for header in (ROOT / "port/linux/src").glob("*.h"):
        shutil.copyfile(header, folder / header.name)
    shutil.copyfile(ROOT / "port/linux/vulkan/xgpu_vulkan_platform.h", folder / "platform.h")
    # (its xdk_enums.h, the build's xdk-enums step: xdk_pdb.h's enumerations and xdk_d3d8.h's D3D formats' and
    # sizes' defines)
    xdk = ROOT / "port/include/xdk"
    pdb = (xdk / "xdk_pdb.h").read_text().splitlines()
    start = next(i for i, line in enumerate(pdb) if line.startswith("/* ---------- enumerations"))
    end = next(i for i, line in enumerate(pdb) if line.startswith("/* ---------- structures and unions"))
    d3d8 = [line for line in (xdk / "xdk_d3d8.h").read_text().splitlines()
            if re.match(r"#define D3D(FORMAT|SIZE|TEXTURE)_", line)]
    (folder / "xdk_enums.h").write_text("\n".join(pdb[start:end] + d3d8) + "\n")
    return folder

@pytest.mark.parametrize("source", ["passes_test.c", "pt_mean_test.c", "lt2_volume_test.c"])
def test_vulkan_passes(tmp_path, source):
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc or not sys.platform.startswith("linux"):
        pytest.skip("needs a C compiler on Linux")
    candidates = [ROOT / f"build/{name}/third_party/vulkan-headers" for name in ("linux_x86_64", "linux_arm64")]
    headers = next((path for path in candidates + [Path("/usr/include")]
                    if (path / "vulkan/vulkan_core.h").exists()), None)
    if headers is None:
        pytest.skip("needs Vulkan headers (configure.py fetches them for the Linux build)")
    binary = tmp_path / "vulkan_passes"
    subprocess.run([
        cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
        f"-I{host_platform(tmp_path)}", f"-I{headers}", f"-I{ROOT / 'port/android/host'}", f"-I{ROOT / 'port/android/include'}",
        f"-I{ROOT / 'port/linux/src'}", str(ROOT / "port/linux/vulkan/tests" / source), "-o", str(binary), "-ldl", "-lm", "-pthread",
    ], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    assert run.returncode == 0, run.stdout + run.stderr


def test_pacing_presents_before_the_display_answers(tmp_path):
    # display.low_latency over a present wait that says nothing until a
    # frame is shown, or nothing ever (the Steam Deck's gamescope, where
    # build 940 showed no frame): the first frames go unpaced, no present
    # waits, a silent display is given up on, an answering one paces the
    # frames from the present after its first answer
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc or not sys.platform.startswith("linux"):
        pytest.skip("needs a C compiler on Linux")
    candidates = [ROOT / f"build/{name}/third_party/vulkan-headers" for name in ("linux_x86_64", "linux_arm64")]
    headers = next((path for path in candidates + [Path("/usr/include")]
                    if (path / "vulkan/vulkan_core.h").exists()), None)
    if headers is None:
        pytest.skip("needs Vulkan headers (configure.py fetches them for the Linux build)")
    binary = tmp_path / "pacing"
    subprocess.run([
        cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
        f"-I{host_platform(tmp_path)}", f"-I{headers}", f"-I{ROOT / 'port/android/host'}", f"-I{ROOT / 'port/android/include'}",
        f"-I{ROOT / 'port/linux/src'}", str(ROOT / "port/linux/vulkan/tests/pacing_test.c"), "-o", str(binary),
        "-pthread",
    ], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0, run.stdout + run.stderr


def test_vr_required_capabilities(tmp_path):
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc:
        pytest.skip("needs a native C compiler")
    # Compile the compositor's actual gate; it must reject an optional GPU
    # feature that the sky needs instead of silently changing its pixels.
    text = (ROOT / "port/linux/vulkan/host_vulkan_vr.c").read_text()
    function = text[text.index("static BOOL supported(void)"):
                    text.index("static BOOL sample_counting(void)")]
    source = tmp_path / "vr_capabilities.c"
    source.write_text(r"""
#include <assert.h>
#include <stdarg.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define HOST_LOG_WARN 1
struct xgpu_vulkan_capabilities { unsigned int multiview_views; int depth_clamp; };
static struct xgpu_vulkan_capabilities available;
static unsigned int warnings;
static void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *capabilities)
{
    *capabilities = available;
}
static void host_logf(int priority, const char *format, ...)
{
    assert(priority == HOST_LOG_WARN && format);
    warnings++;
}
""" + function + r"""
int main(void)
{
    available.multiview_views = 2;
    available.depth_clamp = 1;
    assert(supported() && !warnings);
    available.multiview_views = 4;
    assert(supported() && !warnings);
    available.depth_clamp = 0;
    assert(!supported() && warnings == 1);
    available.depth_clamp = 1;
    available.multiview_views = 1;
    assert(!supported() && warnings == 2);
    available.multiview_views = 0;
    assert(!supported() && warnings == 3);
    return 0;
}
""")
    binary = tmp_path / "vr_capabilities"
    subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror",
                    str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


def test_post_shaders(tmp_path):
    # The anti-aliasing passes' generated file (tools/vulkan_post_shaders.py),
    # with display.hdr's tone map, the last pass's encoding (display.gamma's
    # curve and the dither are in it, hdr_encode, since #1108) and
    # display.panini's projection: SMAA's lookup textures are
    # port/third_party/smaa's, inflated, and each module is valid for Vulkan
    # 1.1 where spirv-val is installed.
    text = (ROOT / "port/linux/vulkan/xgpu_vulkan_post_shaders.c").read_text()
    arrays = {name: [int(word, 16) for word in re.findall(r"0x([0-9a-f]{8})", body)]
              for name, body in re.findall(r"const uint32_t (\w+)\[\] =\n\{\n(.*?)\n\};", text, re.S)}
    for name, file, size in (("area", "area_tex.zlib", 160 * 560 * 2), ("search", "search_tex.zlib", 64 * 16)):
        texels = zlib.decompress((ROOT / "port/third_party/smaa" / file).read_bytes())
        words = arrays[f"xgpu_vulkan_post_{name}_texture"]
        assert len(texels) == size
        assert struct.pack(f"<{len(words)}I", *words)[:size] == texels
    modules = sorted(name for name in arrays if name.endswith(("_vert", "_frag")))
    # (and display.temporal_aa's motion resolve and debug.motion_vectors' view;
    # the loading screen's sharp frame, its caption and its picture; the MSAA
    # resolve's mean of the samples' light, #1227; display.contact_shadows' pass;
    # the depth's copy drawn, #1847)
    assert modules == ["clear_frag", "contact_shadows_frag", "depth_copy_frag", "fxaa_frag", "hdr_encode_frag", "hdr_tone_map_frag", "hdr_tone_map_ms_frag",
                       "loading_caption_frag", "loading_frag", "loading_picture_frag", "motion_resolve_frag", "motion_view_frag", "panini_frag", "post_vert", "resolve_light_frag", "rotate_frag", "smaa_blend_frag", "smaa_edges_frag",
                       "smaa_weights_frag"]
    validator = shutil.which("spirv-val")
    if not validator:
        pytest.skip("needs spirv-val (SPIRV-Tools)")
    for name in modules:
        assert arrays[name][0] == 0x07230203
        module = tmp_path / f"{name}.spv"
        module.write_bytes(struct.pack(f"<{len(arrays[name])}I", *arrays[name]))
        subprocess.run([validator, "--target-env", "vulkan1.1", str(module)], check=True)


def _post_module(name):
    text = (ROOT / "port/linux/vulkan/xgpu_vulkan_post_shaders.c").read_text()
    body = re.search(r"const uint32_t " + name + r"\[\] =\n\{\n(.*?)\n\};", text, re.S)[1]
    return [int(word, 16) for word in re.findall(r"0x([0-9a-f]{8})", body)]


def _disassembled(tmp_path, name):
    disassembler = shutil.which("spirv-dis")
    if not disassembler:
        pytest.skip("needs spirv-dis (SPIRV-Tools)")
    words = _post_module(name)
    module = tmp_path / f"{name}.spv"
    module.write_bytes(struct.pack(f"<{len(words)}I", *words))
    return subprocess.run([disassembler, "--raw-id", str(module)], check=True, capture_output=True,
                          text=True).stdout


def test_contact_shadows_casters_read_as_bits(tmp_path):
    # A caster's darkness is three bytes packed in a word of the pass's block
    # (rt_shadows_pack: red lowest, alpha 0), whose float view is a denormal
    # for most darknesses. Read as a float and turned back into bits, a driver
    # may flush it to zero or quiet it on the way (#1847's AMD driver was
    # suspected): the block's casters are uvec4s, and nothing in the pass
    # turns a float into a uint's bits.
    source = (ROOT / "tools/vulkan_post_shaders.py").read_text()
    shader = source[source.index('CONTACT_SHADOWS = """'):]
    shader = shader[:shader.index('"""\n', len('CONTACT_SHADOWS = """'))]
    assert "\\tuvec4 casters[CASTERS * 2];" in shader
    assert "floatBitsToUint" not in shader
    assembly = _disassembled(tmp_path, "contact_shadows_frag")
    types = dict(re.findall(r"^\s*(%\d+) = (OpType\w+.*)$", assembly, re.M))
    for result_type in re.findall(r"= OpBitcast (%\d+) ", assembly):
        kind = types[result_type]
        if kind.startswith("OpTypeVector"):
            kind = types[kind.split()[1]]
        assert kind.startswith("OpTypeFloat"), f"a bitcast into {kind}"
    # (a darkness whose float view is a denormal comes through whole: the
    # block's word is the packed one, unpacked as bytes)
    darkness = 0x00402010
    assert struct.unpack("<f", struct.pack("<I", darkness))[0] < 1.1754943508222875e-38
    assert [((darkness >> (8 * channel)) & 0xFF) for channel in range(3)] == [0x10, 0x20, 0x40]


def test_depth_copies_drawn(tmp_path):
    # #1847 (and #1247's explosions): the copy of a depth target its own draws
    # sample (target_depth_sampled), and the depth handed between the world
    # ambient occlusion's pre-pass and the window, are drawn into the copy's
    # depth attachment (DEPTH_COPY: its depth replaced by the depth it
    # samples, ALWAYS, the stencil untouched), never a vkCmdCopyImage of the
    # depth aspect alone, but where they cannot be drawn (a layered target,
    # the pipeline not made yet)
    assembly = _disassembled(tmp_path, "depth_copy_frag")
    assert re.search(r"OpExecutionMode %\d+ DepthReplacing", assembly)
    assert re.search(r"OpDecorate %\d+ BuiltIn FragDepth", assembly)
    assert "Location" not in assembly
    text = (ROOT / "port/linux/vulkan/xgpu_vulkan_stream.c").read_text()

    def body(signature):
        start = text.index(signature)
        return text[start:text.index("\n}\n", start)]

    for function, call in (
        ("static struct xgpu_vulkan_image *target_depth_sampled(", "depth_copy_make("),
        ("static uint32_t prepass_prime_begin(", "depth_copy_make_ex("),
        ("static void prepass_prime_end(", "depth_copy_make_ex("),
    ):
        assert "xgpu_vulkan_image_copy_depth" not in body(function)
        assert call in body(function)
    assert "depth_copy_make_ex(" in body("static int depth_copy_make(")
    make = body("static int depth_copy_make_ex(")
    assert make.count("xgpu_vulkan_image_copy_depth") == 1
    assert "source->depth_or_layers <= 1" in make and "targets_bind();" in make
    pipeline = body("static int depth_copy_pipeline(")
    assert "pipeline->depth_function = XGPU_COMPARE_ALWAYS;" in pipeline
    assert "pipeline->depth_write = 1;" in pipeline
    assert "stencil" not in pipeline
    assert "depth_copy_prepare();" in text[text.index("contact_shadows_prepare();\n\t\tdepth_copy_prepare();"):][:60]


def test_contact_shadows_skip_the_first_person_weapon(tmp_path):
    # #1861 (and #1847): the first-person weapon's pixels hold the depth of
    # its own projection (xgpu_stream.h's "two projections"), which the
    # world's unprojection puts about five times farther than the weapon,
    # near the floor below it. The contact pass marched into that and drew
    # the weapon's outline as a shadow on the floor under it. Its depth reads
    # go through one function, which reads the stencil's first bit (the
    # weapon's mark) beside the depth, from a stencil view at binding 2 of
    # the same image, and reads a marked pixel as the sky's.
    source = (ROOT / "tools/vulkan_post_shaders.py").read_text()
    shader = source[source.index('CONTACT_SHADOWS = """'):]
    shader = shader[:shader.index('"""\n', len('CONTACT_SHADOWS = """'))]
    assert "layout(set = 1, binding = 2) uniform usampler2D stencil_texture;" in shader
    depth_at = shader[shader.index("float depth_at(vec2 pixel)"):]
    depth_at = depth_at[:depth_at.index("\n}\n")]
    assert "if ((texelFetch(stencil_texture, texel, 0).r & 1u) != 0u)\n\\t\\treturn 1.0;" in depth_at
    # (every read of the depth is depth_at's, after that test)
    assert shader.count("texelFetch(depth_texture") == depth_at.count("texelFetch(depth_texture") == 2
    assert depth_at.index("stencil_texture") < depth_at.index("depth_texture")
    assembly = _disassembled(tmp_path, "contact_shadows_frag")
    uint = re.search(r"^\s*(%\d+) = OpTypeInt 32 0$", assembly, re.M)[1]
    assert re.search(r"OpTypeImage " + uint + r" 2D 0 0 0 1 Unknown", assembly)
    stream = (ROOT / "port/linux/vulkan/xgpu_vulkan_stream.c").read_text()

    def body(text, signature):
        start = text.index(signature)
        return text[start:text.index("\n}\n", start)]

    contact = body(stream, "static void stream_contact_shadows(")
    assert "target_stencil_sampled(depth)" in contact and "target_depth_sampled(" not in contact
    assert "draw.textures[2].image = draw.textures[0].image;" in contact
    assert "draw.textures[2].kind = XGPU_VULKAN_IMAGE_2D_STENCIL;" in contact
    assert "xgpu_vulkan_image_copy_stencil(target->image, copy)" in \
        body(stream, "static struct xgpu_vulkan_image *target_stencil_sampled(")
    resources = (ROOT / "port/linux/vulkan/xgpu_vulkan_resources.c").read_text()
    passes = (ROOT / "port/linux/vulkan/xgpu_vulkan_passes.c").read_text()
    assert "sampled == VIEW_STENCIL ? VK_IMAGE_ASPECT_STENCIL_BIT :" in resources
    assert "view_make(image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, VIEW_STENCIL)" in body(passes, "static int texture_images(")


def _native_cc():
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc:
        pytest.skip("needs a native C compiler")
    return cc


def test_texture_memory_in_the_guests_ranges_is_not_asked_of_the_kernel(tmp_path):
    # Without the base register (the Steam Frame's guest) readable() asked
    # mincore for each stage's header and palette at each bind. A range in
    # the memory the guest's heaps come from (host_low_owns: mapped whole,
    # reserved where unused) is readable without a system call; any other
    # range is still asked about, page by page as before.
    text = (ROOT / "port/linux/vulkan/xgpu_vulkan_textures.c").read_text()
    function = text[text.index("static BOOL readable(uint32_t address, uint32_t size)"):
                    text.index("static struct xgpu_vulkan_image *xbox_texture_get(")]
    source = tmp_path / "readable.c"
    source.write_text(r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define CONTIGUOUS_BASE 0x80000000ull
#define CONTIGUOUS_SIZE 0x08000000ull
#define POOL_BASE 0x20000000ull
#define POOL_SIZE 0x10000000ull
static unsigned asked, owned_asked;
static int mapped = 1;
static uint64_t host_page_size(void) { return 4096; }
static uintptr_t host_address(uint32_t address) { return address; }
static void *host_pointer(uint32_t address) { return (void *)(uintptr_t)address; }
static int host_low_owns(uintptr_t address, size_t size)
{
    owned_asked++;
    return address >= POOL_BASE && address + size <= POOL_BASE + POOL_SIZE;
}
static int mincore(void *address, size_t length, unsigned char *residency)
{
    (void)address; (void)residency;
    assert(length && length <= 4096 * 64);
    asked++;
    return mapped ? 0 : -1;
}
""" + function + r"""
int main(void)
{
    /* the window, as before: no question at all */
    assert(readable(0x80001000u, 20) && !asked && !owned_asked);
    /* a header in a pool: no system call */
    assert(readable(0x20000010u, 20) && !asked && owned_asked == 1);
    assert(readable(0x2ffffc00u, 1024) && !asked);
    /* across the pool's end, or outside it: mincore, as before */
    assert(readable(0x2ffffc00u, 2048) && asked == 1);
    mapped = 0;
    assert(!readable(0x10000000u, 1024) && asked == 2);
    /* nothing at 0, or past 4 GB */
    assert(!readable(0, 20) && !readable(0xfffffff0u, 64));
    return 0;
}
""")
    binary = tmp_path / "readable"
    subprocess.run([_native_cc(), "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


def test_only_the_texture_stages_that_changed_are_looked_up_again(tmp_path):
    # The guest sends the four stages when any changes; each stage's image and
    # sampler depend on that stage alone, so only the changed ones are looked
    # up again, and a stage keeps its sampler while its sampler is the same. A
    # watched page written, a sampled target drawn into and each frame's end
    # look at them all again; the targets set (before most draws), the stages
    # of targets and images alone; and a palettized texture's stage whenever
    # the stages are set (its palette is read as it is looked up, and is not
    # watched).
    text = (ROOT / "port/linux/vulkan/xgpu_vulkan_stream.c").read_text()
    set_textures = text[text.index("static int stage_palettized("):
                        text.index("/* a copy of a target the draw draws into")]
    bind = text[text.index("/* the stages' images and samplers for a draw */"):
                text.index("/* ---------- pipelines */")]
    set_targets = text[text.index("static void stream_set_targets("):
                       text.index("static void stream_clear(")]
    source = tmp_path / "textures_bind.c"
    source.write_text(r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "xgpu_stream.h"
typedef uint64_t VkSampler;
#define VK_NULL_HANDLE 0
#define TEXTURES_ALL ((1u << XGPU_STREAM_TEXTURE_STAGES) - 1)
#define XGPU_SPIRV_BINDING_NORMAL_MAP 4
#define XGPU_SPIRV_BINDING_ORM_MAP 5
#define D3DFORMAT_FORMAT_MASK 0x0000ff00u
#define D3DFORMAT_FORMAT_SHIFT 8
enum { _source_none, _source_texture, _source_target };
enum { _xgpu_sampler_2d, _xgpu_sampler_3d, _xgpu_sampler_cube, _xgpu_sampler_2d_layered };
enum { XGPU_VULKAN_IMAGE_2D, XGPU_VULKAN_IMAGE_2D_ARRAY, XGPU_VULKAN_IMAGE_3D, XGPU_VULKAN_IMAGE_CUBE };
struct host_render_texture_stage
{
    struct xgpu_stream_texture_stage stage;
    struct xgpu_stream_texture_level levels[XGPU_STREAM_MIP_LEVELS];
};
struct xgpu_vulkan_image_description { uint8_t type; };
struct xgpu_vulkan_image { struct xgpu_vulkan_image_description description; };
struct xgpu_vulkan_texture { struct xgpu_vulkan_image *image; VkSampler sampler; uint8_t kind; };
struct stream_target { struct xgpu_vulkan_image *image; };
static struct
{
    struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
    uint8_t border[XGPU_STREAM_TEXTURE_STAGES];
    unsigned int textures_dirty;
    int feedback_bound, uniforms_dirty;
    unsigned int uniforms_dirty_mask;
    uint32_t textures_serial, color, depth, samples, views, base;
    int hud_group, preparing;
    struct xgpu_vulkan_texture textures[XGPU_STREAM_TEXTURE_STAGES];
    struct xgpu_stream_sampler sampler_from[XGPU_STREAM_TEXTURE_STAGES];
    uint8_t sampler_axes[XGPU_STREAM_TEXTURE_STAGES], sampler_valid[XGPU_STREAM_TEXTURE_STAGES];
    VkSampler sampler_made[XGPU_STREAM_TEXTURE_STAGES];
} stream;
/* (M3: the composed view's state, which another window's targets end, and
its colour's while another's draws come between its own) */
static struct { int composed, owned, pt_deferred; uint32_t away_color; int away, away_composed, away_owned; } material;
/* (the deferred decals' run, which a set of the same targets keeps open) */
static struct { int run, drawing, making; struct xgpu_vulkan_image *depth; } decal;
static struct xgpu_vulkan_image images[4];
static unsigned looked_up[4], samplers, binds;
static uint32_t serial = 1;
static uint32_t host_memory_watch_serial(void) { return serial; }
static uint8_t border_axes(const struct xgpu_stream_sampler *sampler) { (void)sampler; return 0; }
static VkSampler sampler_get(const struct xgpu_stream_sampler *from, uint8_t axes)
{ (void)axes; samplers++; return 1 + from->minify; }
static struct stream_target *target_get(uint32_t number) { (void)number; return NULL; }
static void target_resolve(struct stream_target *target) { (void)target; }
static void target_resolve_kept(struct stream_target *target) { (void)target; }
static struct xgpu_vulkan_image *composite_get(const struct host_render_texture_stage *source)
{ (void)source; return NULL; }
static struct xgpu_vulkan_image *feedback_copy(uint32_t number, struct stream_target *target)
{ (void)number; (void)target; return NULL; }
static struct xgpu_vulkan_image *xgpu_vulkan_textures_get(const struct xgpu_stream_texture_stage *stage)
{
    looked_up[stage->resource - 1]++;
    return &images[stage->resource - 1];
}
static const struct xgpu_vulkan_image_description *xgpu_vulkan_image_description(const struct xgpu_vulkan_image *image)
{ return &image->description; }
static void targets_bind(void) { binds++; }
static void prepass_prepare(void) { }
static void stream_lt_prepare(void) { }
static void rt_shadows_prepare(void) { }
static void contact_shadows_prepare(void) { }
static void depth_copy_prepare(void) { }
#define XGPU_VULKAN_CLEAR_COLOR 1
#define XGPU_VULKAN_CLEAR_ALPHA 2
#define UNIFORMS_DIRTY_SAMPLERS 1u
static void coalesced_draw_flush(void) { }
static void glass_batch_flush(void) { }
static void pt_deferred_flush(void) { }
static int xgpu_vulkan_clear_prepare(int parts) { (void)parts; return 1; }
""" + set_textures + bind + set_targets + r"""
static void set(struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES])
{
    memset(looked_up, 0, sizeof(looked_up));
    stream_set_textures(NULL, stages);
    textures_bind();
}

int main(void)
{
    /* (the four stages, then a model's material maps: none here) */
    struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
    int index;

    memset(stages, 0, sizeof(stages));
    for (index = 0; index < 4; index++)
    {
        stages[index].stage.source = _source_texture;
        stages[index].stage.resource = (uint32_t)index + 1;
        stages[index].stage.resource_format = 0x0c00; /* DXT1 */
    }
    set(stages);
    for (index = 0; index < 4; index++)
        assert(looked_up[index] == 1 && stream.textures[index].image == &images[index]);
    assert(samplers == 4);
    /* one stage changed: it alone */
    stages[2].stage.sampler.minify = 2;
    set(stages);
    assert(!looked_up[0] && !looked_up[1] && looked_up[2] == 1 && !looked_up[3]);
    assert(stream.textures[2].sampler == 3 && stream.textures[0].image == &images[0] && samplers == 5);
    /* its texture changed, its sampler not: the sampler kept */
    stages[2].stage.resource = 4;
    set(stages);
    assert(looked_up[3] == 1 && stream.textures[2].image == &images[3] && stream.textures[2].sampler == 3);
    assert(samplers == 5);
    stages[2].stage.resource = 3;
    set(stages);
    assert(looked_up[2] == 1 && samplers == 5);
    /* the same stages again (another stage's levels written, say): none */
    binds = 0;
    set(stages);
    assert(!looked_up[0] && !looked_up[1] && !looked_up[2] && !looked_up[3] && !binds);
    /* a watched page written: all of them, their samplers kept */
    serial++;
    set(stages);
    for (index = 0; index < 4; index++)
        assert(looked_up[index] == 1);
    assert(samplers == 5);
    /* a palettized stage with a palette: whenever the stages are set */
    stages[1].stage.resource_format = 0x0b00;
    stages[1].stage.palette = 0x1000;
    set(stages);
    assert(looked_up[1] == 1 && !looked_up[0]);
    set(stages);
    assert(looked_up[1] == 1 && !looked_up[0] && !looked_up[2] && !looked_up[3]);
    /* the targets set: the stages of textures not (a target's would be) */
    {
        struct xgpu_stream_set_targets targets;

        memset(&targets, 0, sizeof(targets));
        targets.color = 7;
        stream_set_targets(NULL, &targets);
        /* (the material maps' stages, none here, are looked at again too) */
        assert(stream.color == 7 && !(stream.textures_dirty & 15u));
        stages[3].stage.source = _source_target;
        set(stages);
        stream_set_targets(NULL, &targets);
        assert((stream.textures_dirty & 15u) == 8u);
        stages[3].stage.source = _source_texture;
        set(stages);
        /* (a composed view's own draws around another target's (water's copy
        of the window): its composed and owned given back on its return) */
        material.composed = material.owned = 1;
        targets.color = 13;
        stream_set_targets(NULL, &targets);
        assert(!material.composed && !material.owned && material.away);
        targets.color = 7;
        stream_set_targets(NULL, &targets);
        assert(material.composed && material.owned && !material.away);
        /* (another window's: not given back) */
        targets.color = 9;
        stream_set_targets(NULL, &targets);
        targets.color = 11;
        stream_set_targets(NULL, &targets);
        assert(!material.composed && !material.owned);
    }
    /* a frame's end: all of them */
    stream.textures_dirty = TEXTURES_ALL;
    memset(looked_up, 0, sizeof(looked_up));
    textures_bind();
    for (index = 0; index < 4; index++)
        assert(looked_up[index] == 1);
    return 0;
}
""")
    binary = tmp_path / "textures_bind"
    subprocess.run([_native_cc(), "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    f"-I{ROOT / 'port/linux/src'}", str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


def test_gpu_choice(tmp_path):
    """#1269: a discrete GPU before an integrated one listed first, the
    monitor's adapter among equals, then memory; display.gpu's index and
    name, and its fallback to auto (port/linux/vulkan/tests/gpu_choose_test.c,
    the real xgpu_vulkan_gpu.c; no Vulkan headers needed)."""
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc:
        pytest.skip("needs a C compiler")
    binary = tmp_path / "gpu_choose"
    subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror",
                    str(ROOT / "port/linux/vulkan/tests/gpu_choose_test.c"), "-o", str(binary)], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
    assert run.returncode == 0, run.stdout + run.stderr
