// Wave 25A: Lean Split-SBT NVIDIA Hardware SER Diffuse-GI BSP Closest-Hit Stage:
// Ultra-low VGPR diffuse-only hit group (PBR_EVAL_BSP_ONLY + PBR_EVAL_NO_TERRAIN,
// zero specular/glossy BRDF, zero tangent/bitangent, zero inline mb_ray).
#version 460
#extension GL_GOOGLE_include_directive : require
#define SER_MODEL_HIT 0
#define SER_DIFFUSE_ONLY 1
#define PBR_EVAL_NO_ARCH
#include "lt2_pt_ser_shade_core.glsl"
