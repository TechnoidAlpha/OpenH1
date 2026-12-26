#ifndef HUMAN_HAIR_GLSL
#define HUMAN_HAIR_GLSL
// Head sheets only. The crew-body skin islands contain hands. The face draws
// use the same 128-unit chart for helmeted, field and ship personnel.
bool hum_hair(int profile, vec2 uv, vec3 c)
{
    if (profile == 8)
    {
        vec2 p = fract(uv)*512.;
        if (p.x < 241. || p.x > 505. || p.y > 177.) return false;
        bool brow = abs(p.y-95.) < 5. && (abs(p.x-411.)<18. || abs(p.x-476.)<18.);
        bool crown = (p.x < 398. && p.y < 99.) || (p.x > 386. && p.y > 27. && p.y < 67.);
        bool side = p.x < 357. && p.y < 167. && length((p-vec2(315.,130.))/vec2(21.,29.))>1.;
        return (brow || crown || side) && c.r<.255 && c.g<.225;
    }
    if (profile != 9) return false;
    vec2 p=fract(uv)*128.;
    // Sideburn, nape, temple, crown. Cut out the ear and the collar.
    bool ear=length((p-vec2(34.,72.))/vec2(11.7,17.5))<1.;
    bool side=!ear && p.x<47. && p.y<93.-max(0.,p.x-20.)*.88;
    bool nape=p.x<22. && p.y<103.-.36*p.x;
    float hairline=17.+.31*max(0.,61.-p.x);
    bool top=p.y<hairline || (p.x>121. && p.y<37.);
    bool shortHair=(p.y<25. || p.x<54. && p.y<66. || p.x>119. && p.y<45.) && c.r<.32;
    bool brow=length((p-vec2(p.x<89.?73.:105.,47.))/vec2(12.,3.5))<1. && c.r<.355;
    bool beard=p.y>104. && p.y<123. && abs(p.x-88.)<9. && c.r<.385 && c.g<.27 && c.b<.158 && c.r-c.b>.121;
    return side || nape || top || shortHair || brow || beard;
}
vec2 hum_strand(vec2 uv, out float root)
{
    vec2 q=fract(uv)*512.;
    float x=q.x+.37*q.y+5.*sin(.032*q.y+.011*q.x);
    float ribbon=sin(1.56*x+.34*sin(q.y*.11));
    root=.5+.5*sin(.42*x+.9*ribbon);
    return vec2(.092,.031)*ribbon+vec2(.026,.017)*sin(2.57*x);
}
#endif
