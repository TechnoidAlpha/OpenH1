#ifndef ELITE_ZONES_GLSL
#define ELITE_ZONES_GLSL
// R1 local profile numbers. 6 is deliberately unassigned (separate keratin draw).
const uint EL_SPECIAL=0u, EL_ARMS=1u, EL_HEAD=2u, EL_CRESCENT=3u,
           EL_LEGS=4u, EL_POINTED=5u, EL_TORSO=7u;
const uint EL_FLEX=0u, EL_PLATE=1u, EL_SKIN=2u, EL_LIGHT=3u;
bool el_paired(uint p) { return p>=EL_HEAD && p<=EL_POINTED; }
bool el_right(uint p) { return p==EL_CRESCENT || p==EL_POINTED; }
bool el_box(vec2 q,vec4 b) { return all(greaterThanEqual(q,b.xy)) && all(lessThan(q,b.zw)); }
// Inset stripes and the center LED interrupt blue inside the two chest islands.
// Keep the surrounding plate underneath the entire footprint of their glow.
bool el_inset(vec2 uv) {
    vec2 q=fract(uv)*vec2(512.,256.);
    return el_box(q,vec4(10,46,39,139)) || el_box(q,vec4(106,46,139,139)) ||
           el_box(q,vec4(48,23,99,52));
}
// Chart coordinates use a normalized 256 square even on the wide torso sheet.
uint el_zone(uint p,vec2 uv,vec3 mask)
{
    vec2 q=fract(uv)*256.0;
    // Unlit change-color texels override approximate skin rectangles.
    // Keep the separate lamp and chest-glow rules at mixed B/G borders.
    if (mask.b>.64 && mask.g<=.085) return EL_PLATE;
    if (p==EL_HEAD || p==EL_CRESCENT) {
        // Head green is empty. Pin the small shared white slit, away from jaw teeth.
        if (el_box(q,vec4(216,98,218,106))) return EL_LIGHT;
        bool mouth=q.x>=87.0 && (q.x<224.0 || q.y<55.0) &&
            (q.y<76.0 || (q.y<93.0 && (q.x<149.0 || q.x>182.0)));
        if (mouth || (q.x<110.0 && q.y<(p==EL_HEAD ? 256.0 : 141.0)))
            return EL_SKIN;
        if (mask.b>.64) return EL_PLATE;
        return EL_FLEX;
    }
    if (p==EL_SPECIAL) {
        if (el_box(q,vec4(178,0,242,34)) || el_box(q,vec4(215,85,256,142)) ||
            el_box(q,vec4(85,116,159,161)) || el_box(q,vec4(91,162,173,195)))
            return EL_SKIN;
        if (el_box(q,vec4(232,16,255,51)) || el_box(q,vec4(20,123,40,154)))
            return EL_LIGHT;
    }
    if (p==EL_ARMS && el_box(q,vec4(179,153,256,256))) return EL_SKIN;
    // Chest panels are luminous paint on continuous armor, even at full G.
    if (p==EL_TORSO && (mask.b>.64 || (el_inset(uv) && mask.g>.085))) return EL_PLATE;
    // Green takes precedence at the rim of amber / cyan cells, including B+G overlaps.
    if (mask.g>(mask.b>.64 ? .78 : .085)) return EL_LIGHT;
    if (mask.b>.64) return EL_PLATE;
    if (p==EL_LEGS && el_box(q,vec4(82,59,150,231))) return EL_SKIN;
    if (p==EL_POINTED && el_box(q,vec4(70,74,168,254))) return EL_SKIN;
    if (p==EL_TORSO && el_box(q,vec4(13,110,60,256))) return EL_SKIN;
    return EL_FLEX;
}
#endif
