// Static BSP light proposals for the next frame. Each of 65536 buckets has an
// exact triangle/direction key and three independently sampled emitter IDs.
// Half the original power/near proposal remains available even in a full bucket.
#define PT_SECONDARY_PREVIOUS LT2_BUFFER_OWN_VIS
#define PT_SECONDARY_CURRENT (LT2_BUFFER_OWN_VIS + 1)

uint pt_secondary_key = 0u, pt_secondary_at = 0u;
uvec2 pt_vote_random;
#ifdef PT_SECONDARY_DIAGNOSTICS
vec3 pt_secondary_reads = vec3(0.0), pt_secondary_writes = vec3(0.0);
#endif

void pt_secondary_receiver(uint triangle, vec3 outgoing)
{
    pt_secondary_key = 0u;
    // The sentinel used for object triangles also exceeds this limit.
    if (triangle >= 0x03ffffffu)
        return;
    if ((own.read.w & 4) != 0)
    {
        // The budget-only control needs just the eligibility flag.
        pt_secondary_key = 1u;
        return;
    }
    vec2 oct = outgoing.xy / dot(abs(outgoing), vec3(1.0));
    if (outgoing.z < 0.0)
        oct = (1.0 - abs(oct.yx)) * mix(vec2(-1.0), vec2(1.0), greaterThanEqual(oct, vec2(0.0)));
    uvec2 bin = uvec2(clamp(floor((oct + 1.0) * 4.0), vec2(0.0), vec2(7.0)));
    pt_secondary_key = ((triangle + 1u) << 6u) | (bin.y << 3u) | bin.x;
    uint hash = (pt_secondary_key ^ (pt_secondary_key >> 16u)) * 0x7feb352du;
    hash = (hash ^ (hash >> 15u)) * 0x846ca68bu;
    pt_secondary_at = ((hash ^ (hash >> 16u)) & 65535u) * 4u;
}

uvec3 pt_secondary_ids(uint count)
{
    if ((own.read.w & 2) == 0 || lt2_buffers[PT_SECONDARY_PREVIOUS].words[pt_secondary_at] != pt_secondary_key)
        return uvec3(0u);
    uvec3 ids = uvec3(lt2_buffers[PT_SECONDARY_PREVIOUS].words[pt_secondary_at + 1u],
        lt2_buffers[PT_SECONDARY_PREVIOUS].words[pt_secondary_at + 2u],
        lt2_buffers[PT_SECONDARY_PREVIOUS].words[pt_secondary_at + 3u]) & 65535u;
    return mix(uvec3(0u), ids, lessThanEqual(ids, uvec3(count)));
}

void pt_secondary_record(uint emitter, float contribution)
{
    // One path in sixteen proposes to one slot. The random values come from
    // independent dimensions of the pixel/frame/path seed, outside the trace RNG.
    if ((own.read.w & 4) != 0 || (pt_vote_random.x & 15u) != 0u || !(contribution > 0.0) || isinf(contribution))
        return;
    uint key = atomicCompSwap(lt2_buffers[PT_SECONDARY_CURRENT].words[pt_secondary_at], 0u, pt_secondary_key);
    if (key != 0u && key != pt_secondary_key)
        return;
    // An exponential race picks a visible ID with probability proportional to
    // its contribution. Seven mantissa bits suffice for ranking training votes.
    // Priority and ID are one atomic word, even when several hits race for it.
    float u = (float(pt_vote_random.y >> 9u) + 0.5) / 8388608.0;
    uint priority = floatBitsToUint(contribution / -log(u)) & 0xffff0000u;
    uint slot = 1u + ((pt_vote_random.x >> 4u) % 3u);
    atomicMax(lt2_buffers[PT_SECONDARY_CURRENT].words[pt_secondary_at + slot], priority | (emitter + 1u));
#ifdef PT_SECONDARY_DIAGNOSTICS
    pt_secondary_writes.y += 1.0;
#endif
}
