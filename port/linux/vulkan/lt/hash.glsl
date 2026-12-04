// The light pass's hash (the old light pass's sample numbers, the bounce's blocks) and the bounce's 2x2 blocks' traced pixels
// (the old light pass's BOUNCE, its upsampling, and the old denoiser's FOLD, which must agree on them).

// a hash of four words, each output bit depending on every input's (Jarzynski and Olano, "Hash Functions for GPU
// Rendering", JCGT 2020: pcg4d, the paper DLSS Ray Reconstruction's guide points to). A sample's numbers come from
// the hash of its pixel, frame and purpose: no correlation between pixels, frames or purposes (Ray Reconstruction
// takes every sample as independent; a linear mix of the pixel and the frame before one PCG step repeats its
// sequences along lines across the screen and time)
uvec4 pcg4d(uvec4 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    v ^= v >> 16u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    return v;
}

// the bounce's 2x2 block's pixels in turn: the one traced at a frame's phase (0 to 3), from the block's own start (the
// hash of the block): each block takes its four pixels in turn over four frames, as before, but the blocks are out
// of step with one another, so no pattern is shared across the screen (one pixel of every block at the same place
// each frame was a checkerboard, which DLSS Ray Reconstruction's guide rules out: it reads a shared pattern as signal)
ivec2 block_pixel(ivec2 block, int phase)
{
    const ivec2 order[4] = ivec2[4](ivec2(0, 0), ivec2(1, 1), ivec2(1, 0), ivec2(0, 1));
    return order[(phase + int(pcg4d(uvec4(uvec2(block), 0x424c4b53u, 0u)).x)) & 3];
}
