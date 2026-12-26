// Role 2: Ultra-Lean Terminal Bounce-2 & Reflection Model Closest-Hit Stage (SER_BOUNCE2_TERMINAL = 1):
// Independent register budget (PBR_EVAL_MODEL_ONLY + PBR_EVAL_NO_SCENERY + PBR_EVAL_NO_RELIEF),
// SHaRC fast early-out -> ReGIR/BVH direct lighting + sun/changing + emission -> terminal return.
// Zero bounce-3, zero ReSTIR GI/Spec init, zero Kulla-Conty continuation, zero inline rayQueryEXT bounce.
#version 460
#extension GL_GOOGLE_include_directive : require
#define SER_MODEL_HIT 1
#define SER_DIFFUSE_ONLY 0
#define SER_BOUNCE2_TERMINAL 1
#include "lt2_pt_ser_shade_core.glsl"
