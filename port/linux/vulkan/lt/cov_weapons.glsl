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

    if(p>=9u && p<=11u){
        if(z==0u||z==7u){
            vec3 dye=mix(vec3(.165,.052,.34),vec3(.356,.083,.291),
                smoothstep(-.11,.19,base.r-base.b));
            float wear=z==7u?.53:0.;
            f0=mix(dye*(.84+.46*base.g),vec3(.384,.363,.428),wear);
            diffuse=(.19*dye+.039*color)*orm.r;
            rough=clamp(orm.g,.252,.58);
        }else if(z==1u||z==6u){
            diffuse=(vec3(.014,.009,.024)+.28*color)*orm.r;
            f0=vec3(.091,.069,.126);
            rough=clamp(orm.g,.44,.68);
        }else if(z==5u){
            f0=vec3(.088,.046,.108);
            f90=vec3(.98,.72,.99);
        }
    }
}

void cw_shell(uint p,uint tag,float alpha,float mu,inout vec3 al,inout vec3 f0,inout vec3 f90){
    uint zone=tag>>5u;
    if(p==0u && zone==0u)pt_thin_film_apply(f0,f90,mu,316.,1.47,.46);
    if(p<9u||p>11u)return;
    float modulate=.25+1.50*alpha;
    al*=modulate;
    if(zone==0u||zone==7u){
        f0*=mix(1.,modulate,.52);
        pt_thin_film_apply(f0,f90,mu,342.,1.46,zone==7u?.21:.54);
    }
}
