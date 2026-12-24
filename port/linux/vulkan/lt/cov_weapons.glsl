#include "cov_weapons_layout.glsl"
void cw_finish(uint p,vec3 base,vec4 orm,uint tag,vec3 si,float gain,
    out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=tag>>5u;
    vec3 color=pow(clamp(base,0.,1.),vec3(2.2));
    diffuse=color*orm.r;
    rough=orm.g;f0=vec3(.045);f90=vec3(.85);emission=vec3(0.);
    if(z==0u||z==7u){
        vec3 pearl=p<5u?vec3(.041,.114,.39):p<9u?vec3(.092,.249,.151):vec3(.205,.051,.321);
        float t=dot(base,vec3(.24,.62,.14));
        vec3 dye=pearl*(.54+1.02*t)+.18*color/(1.+1.8*color);
        if(z==7u)dye=mix(dye,vec3(.27,.31,.39),.32);
        diffuse=dye*.27*orm.r;
        f0=.023+.83*dye;
        f90=p<5u?vec3(.52,.74,1.):p<9u?vec3(.82,.58,1.):vec3(.99,.52,.84);
        rough=clamp(rough,.298,.57);
    } else if(z==1u || z==6u){
        diffuse*=z==1u?.74:.48;
        f0=vec3(z==6u?.069:.046);
        f90=vec3(.34);
        rough=clamp(rough,.55,.78);
    } else {
        vec3 tint=z==5u?vec3(.89,.104,.92):z==4u?vec3(1.,.29,.026):vec3(.032,.84,.95);
        if(z!=2u)emission=tint*(float(tag&31u)/31.)*clamp(si,0.,1.)*max(gain,0.)*1.94;
        diffuse*=.43;
        rough=clamp(rough,.215,.42);
    }
}
