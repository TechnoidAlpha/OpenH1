// Role 1: Bounce-1 Specular/Glossy NVIDIA Hardware SER Model Closest-Hit Stage:
// Independent register budget (PBR_EVAL_MODEL_ONLY + PBR_EVAL_NO_SCENERY + PBR_EVAL_NO_RELIEF),
// zero inline rayQueryEXT bounce-2, zero is_bounce2 branches; smooth glossy (<0.22) hands off
// cleanly to coherent Hardware SER Phase 2 (Role 2 Terminal Bounce-2 SBT).
#version 460
#extension GL_GOOGLE_include_directive : require
#define SER_MODEL_HIT 1
#define SER_DIFFUSE_ONLY 0
#define SER_BOUNCE2_TERMINAL 0
#include "lt2_pt_ser_shade_core.glsl"
