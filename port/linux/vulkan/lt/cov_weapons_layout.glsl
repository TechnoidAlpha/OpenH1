#ifndef COV_WEAPONS_LAYOUT
#define COV_WEAPONS_LAYOUT
bool cw_world(uint p){return p==4u || p==8u || p==11u || p==13u;}
vec2 cw_cell(uint p){
    uint tile=cw_world(p)?(p==4u?0u:p==8u?1u:p==11u?2u:3u)
        :p==12u?3u:p>=9u?p-9u:p>=5u?p-5u:p;
    return vec2(tile&1u,tile>>1u);
}
vec3 cw_coord(uint p,vec2 uv,vec2 dx,vec2 dy,bool point){
    float n=cw_world(p)?256.:(p==9u||p==10u)?2048.:1024.;
    float lod=point?0.:clamp(log2(max(1.,n*max(length(dx),length(dy)))),0.,log2(n));
    float border=point?.5/n:.5*exp2(ceil(lod))/n;
    vec2 local=clamp(fract(uv),border,1.-border);
    return vec3((local+cw_cell(p))/vec2(2.,p==9u||p==10u?1.:2.),lod);
}
#endif
