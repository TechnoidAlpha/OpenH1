#ifndef ELITE_BAKE_GLSL
#define ELITE_BAKE_GLSL
#include "elite_zones.glsl"
// z is source specular detail. The blue change-color boundary drives a bevel.
// Use red ridges, not white painted diffuse highlights, to drive the recess.
float el_height(vec3 m) {
    return .47*smoothstep(.21,.89,m.b) + .20*smoothstep(.05,.62,m.r)
        - .18*smoothstep(.06,.55,m.g);
}
float el_noise(uvec2 xy) {
    uint n=xy.x*747796405u+xy.y*2891336453u;
    n=((n>>((n>>28u)+4u))^n)*277803737u;
    return float(((n>>22u)^n)&65535u)/65535.0;
}
void el_bake(uint profile,vec2 uv,vec3 base,vec3 m,vec3 l,vec3 r,vec3 u,vec3 d,
             out vec4 encoded,out vec4 orm)
{
    uint zone=el_zone(profile,uv,m);
    vec2 q=uv*vec2(profile==EL_TORSO ? 512 : 256,256);
    float grit=el_noise(uvec2(q*2.0))-.5;
    vec2 slope=vec2(0);
    float ao=1.,rough=.35,metal=0.,mul=1.;
    if (zone==EL_PLATE) {
        vec2 bevel=vec2(el_height(l)-el_height(r),el_height(u)-el_height(d));
        // The blue holes and green gradients encode lamp art, not holes in the chest.
        if (profile==EL_TORSO && el_inset(uv) && m.g>.085) bevel=vec2(0.);
        float edge=smoothstep(.045,.45,length(bevel));
        float seam=(1.-smoothstep(.02,.16,m.r))*edge;
        float wear=edge*(.55+.75*grit);
        float hot=smoothstep(.56,.94,dot(base,vec3(.299,.587,.114)));
        slope=.65*bevel+vec2(grit,-grit)*.012;
        ao=1.-.23*seam;
        rough=clamp(.346-.112*m.r+.067*seam+.033*wear+.018*grit,.23,.43);
        metal=.76+.11*m.r+.08*wear;
        mul=1.+.085*wear-.14*hot-.055*seam;
    } else if (zone==EL_FLEX) {
        float phase=dot(q,vec2(.37,1.78));
        slope=vec2(.026*cos(q.x*1.31),.114*cos(phase))+.017*grit;
        rough=.659+.043*sin(phase)+.026*grit;
        ao=.966+.031*sin(phase);
    } else if (zone==EL_SKIN) {
        bool jaw=(profile==EL_HEAD || profile==EL_CRESCENT || profile==EL_SPECIAL)
                 && base.r>base.b*1.27;
        slope=.039*vec2(grit,el_noise(uvec2(q*2.0)+17u)-.5);
        rough=(jaw ? .356 : .505)+.046*grit;
    } else {
        rough=.29;
    }
    vec3 n=normalize(vec3(slope.x,-slope.y,1.));
    encoded=vec4((127.*n+128.)/255.,zone==EL_SKIN ? 1. : 0.);
    orm=vec4(ao,rough,metal,(mul-.25)/1.5);
}
#endif
