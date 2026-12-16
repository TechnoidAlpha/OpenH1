// During PT these slots hold one visible contribution per 4x4 pixels
// and four equally probable emitter IDs per 16x16 tile. Zero is empty.
#define PT_FEEDBACK_SAMPLES LT2_IMAGE_OWN_VIS
#define PT_FEEDBACK_TILES (LT2_IMAGE_OWN_VIS + 1)

ivec2 pt_feedback_pixel(ivec2 cell, uint frame)
{
    ivec2 phase = ivec2(frame & 3u, (frame >> 2u) & 3u);
    return min(pass.rectangle.xy + cell * 4 + phase, pass.rectangle.zw - 1);
}

uint pt_feedback_surface(uint owner, uint mesh, uint material)
{
    return (owner * 0x85ebca6bu) ^ (mesh * 0x9e3779b1u) ^ (material & 0x3fffu);
}
