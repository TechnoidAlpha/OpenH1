"""Check the PT surface response and its packed camera guide on the same texels."""
from pathlib import Path
from struct import unpack

import pytest

from harness import function

LT = Path(__file__).resolve().parents[1] / 'port/linux/vulkan/lt'
SPECULAR = (0.19, 0.08, 0.22)
MODEL_GRAZING = (0.125, 0.25, 0.75)


@pytest.fixture(scope="module", params=["environment", "model"])
def shader(request):
    moderngl = pytest.importorskip("moderngl")
    try:
        context = moderngl.create_standalone_context(backend="egl", require=430)
    except Exception as error:
        pytest.skip(f"requires an EGL OpenGL 4.3 context: {error}")
    materials = (LT / 'lt2_material.glsl').read_text()
    draw = (LT / 'material_draw.frag').read_text()

    def definition(source, name):
        return next(line for line in source.splitlines() if line.startswith("#define " + name + " "))

    kind = request.param
    source = """#version 430
        layout(local_size_x = 1) in;
        layout(std430, binding = 0) writeonly buffer Result { vec4 outputs[4]; };
        uniform vec3 specular, coverage, grazing;
        uniform float reflectance;
        uniform uint guide_index;
        uvec4 guides = uvec4(0u, 0xffffffffu, 0u, 0u);
        float lt2_material_reflectance(uint material) { return reflectance; }
        #define MATERIAL_PT true
    """ + ('#define MODEL\n' if kind == 'model' else '') + '\n'.join([
        definition(materials, 'LT2_REFLECT_CONDUCTOR'),
        definition(draw, 'GUIDES_MATERIAL_AUTHORED'), definition(draw, 'GUIDES_MATERIAL_MARK'),
        function(draw, 'share_byte'), function(draw, 'pt_material_guide'),
        function(materials, 'lt2_pt_default_grazing'), function(materials, 'lt2_pt_reflectance'),
        function(materials, 'lt2_pt_guide_reflectance'),
    ]) + """
        void main() {
            vec3 f0, f90;
        #ifdef MODEL
            pt_material_guide(guide_index, specular, grazing);
            lt2_pt_reflectance(reflectance, specular, grazing, vec3(-1.0), coverage.r, f0, f90);
        #else
            pt_material_guide(guide_index, specular, coverage);
            lt2_pt_reflectance(reflectance, specular, any(greaterThan(specular, vec3(0))) ? coverage : vec3(0), coverage, -1.0, f0, f90);
        #endif
            outputs[0] = vec4(f0, 0);
            outputs[1] = vec4(f90, 0);
            vec3 stored = vec3(unpackHalf2x16(packHalf2x16(specular.rg)),
                               unpackHalf2x16(packHalf2x16(specular.bb)).x);
            lt2_pt_guide_reflectance(0u, guides, vec4(stored, coverage.r), f0, f90);
            outputs[2] = vec4(f0, 0);
            outputs[3] = vec4(f90, 0);
        }
    """
    try:
        kernel = context.compute_shader(source)
        result = context.buffer(reserve=64)
        result.bind_to_storage_buffer(0)

        def evaluate(reflectance, coverage, specular=SPECULAR, guide_index=1):
            kernel['reflectance'].value = reflectance
            kernel['specular'].value = specular
            kernel['guide_index'].value = guide_index
            if kind == 'model':
                kernel['grazing'].value = MODEL_GRAZING
            kernel['coverage'].value = coverage
            kernel.run()
            context.memory_barrier()
            values = unpack("=16f", result.read())
            return [values[start:start + 3] for start in (0, 4, 8, 12)]

        yield kind, evaluate
    finally:
        context.release()


@pytest.mark.parametrize("reflectance", [-1.0, 0.0, 0.04, 0.2, 0.55])
@pytest.mark.parametrize("mask", [(0., 0., 0.), (0.1, 0.4, 0.8), (1., 1., 1.)])
def test_reflectance_endpoints(shader, reflectance, mask):
    kind, evaluate = shader
    if reflectance < 0:
        f0 = SPECULAR
        f90 = MODEL_GRAZING if kind == 'model' else mask
    elif kind == 'environment' and reflectance >= 0.2:
        f0 = tuple(reflectance * x for x in mask)
        f90 = mask
    elif reflectance >= 0.2:
        f0 = (0.04 + (reflectance - 0.04) * mask[0],) * 3
        f90 = (1.,) * 3
    else:
        f0 = (reflectance,) * 3
        f90 = (float(reflectance > 0),) * 3
    raw0, raw90, guide0, guide90 = evaluate(reflectance, mask)
    assert raw0 == pytest.approx(f0, abs=1e-6)
    assert raw90 == pytest.approx(f90, abs=1e-6)
    # The camera transports albedo in FP16 and coverage (or model F90) in RGB10 with gamma 2.
    assert guide0 == pytest.approx(f0, abs=0.001)
    assert guide90 == pytest.approx(f90, abs=0.001)


@pytest.mark.parametrize("index", [0, 0x4000])
def test_unclassified_guide_ignores_normal_bits(shader, index):
    _, evaluate = shader
    _, _, f0, f90 = evaluate(0.55, (0.0, 0.0, 0.0), guide_index=index)
    assert f0 == pytest.approx((0.55,) * 3)
    assert f90 == (1.,) * 3


def test_subnormal_specular_keeps_grazing_endpoint(shader):
    kind, evaluate = shader
    _, _, f0, f90 = evaluate(-1, (1., 1., 1.), specular=(1e-10,) * 3)
    assert f0 == (0.,) * 3
    assert f90 == pytest.approx(MODEL_GRAZING if kind == 'model' else (1.,) * 3, abs=0.001)
