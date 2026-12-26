#ifndef MA5B_LAYOUT
#define MA5B_LAYOUT
vec2 ma_cell(uint p){return vec2(p&1u,0);}
vec3 ma_coord(uint p,vec2 uv,vec2 dx,vec2 dy,bool point){
    float side=p<2u?2048.:1024.;
    float lod=point?0.:clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 q=clamp(fract(uv),edge,1.-edge);
    return vec3((q+ma_cell(p))*vec2(.5,1.),lod);
}
#endif
