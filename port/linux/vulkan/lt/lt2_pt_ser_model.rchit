// True Multi-Stage NVIDIA Hardware SER Model Closest-Hit Stage (Full Specular/Glossy/Bounce-2):
// Independent register budget (PBR_EVAL_MODEL_ONLY + PBR_EVAL_NO_SCENERY + hit_skinned)
// invoked in hardware-reordered mat_id-coherent warps.
#version 460
#extension GL_GOOGLE_include_directive : require
#define SER_MODEL_HIT 1
#define SER_DIFFUSE_ONLY 0
#include "lt2_pt_ser_shade_core.glsl"
