#ifndef CHIEF_R152_GLSL
#define CHIEF_R152_GLSL
// Top and underside of the projecting brow, above the separate visor lip.
bool chief_brow(vec2 st)
{
    return st.x>=203. && st.x<284. && st.y>=171. && st.y<200.;
}
// Medial thigh carrier on retail chart 2. Return coverage, seam, fastener and brush.
vec4 chief_strap(vec2 st)
{
    float x=st.x-38.+.17*(st.y-333.);
    float y=st.y-333.;
    float d=max(abs(x)-19.,abs(y)-31.);
    float cover=1.-smoothstep(-1.,.55,d);
    float edge=abs(abs(x)-15.);
    float belt=abs(abs(y+.13*x)-14.);
    float seam=1.-smoothstep(.35,1.15,min(edge,abs(belt-4.)));
    float r=length(vec2(abs(x)-10.,abs(y+.13*x)-14.));
    float head=1.-smoothstep(1.28,1.85,r);
    float slot=(1.-smoothstep(.13,.38,abs(abs(y+.13*x)-14.)))*head;
    float brush=sin(st.y*9.1+sin(st.x*.23));
    float plate=1.-smoothstep(3.2,4.,belt);
    return vec4(cover, max(seam,slot), head, plate*(.90+.10*brush));
}
float chief_strap_height(vec2 st)
{
    vec4 m=chief_strap(st);
    return m.x*(.32*m.w+.38*m.z-.33*m.y+.12);
}
#endif
