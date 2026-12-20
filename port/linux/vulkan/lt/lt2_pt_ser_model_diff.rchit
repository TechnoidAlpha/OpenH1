// Wave 25A: Lean Split-SBT NVIDIA Hardware SER Diffuse-GI Model Closest-Hit Stage:
// Ultra-low VGPR diffuse-only hit group (PBR_EVAL_MODEL_ONLY + PBR_EVAL_NO_SCENERY,
// zero specular/glossy BRDF, zero tangent/bitangent, zero inline mb_ray).
#version 460
#extension GL_GOOGLE_include_directive : require
#define SER_MODEL_HIT 1
#define SER_DIFFUSE_ONLY 1
#define PBR_EVAL_NO_ARCH
#include "lt2_pt_ser_shade_core.glsl"
