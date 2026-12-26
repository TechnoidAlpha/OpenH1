#include "fp_ar_layout.glsl"
void ma_finish(uint p,vec3 base,vec4 orm,uint tag,float norm_a,vec3 si,float gain,
    out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=tag>>5u;
    float alb_mod=norm_a>.001?mix(.25,1.75,clamp(norm_a,0.,1.)):1.;
    vec3 linear=pow(clamp(base,0.,1.),vec3(2.2))*alb_mod;
    diffuse=linear*orm.r;
    rough=orm.g;
    f0=vec3(.04);f90=vec3(.72);emission=vec3(0.);
    // Preserve the separate carried atlas, grip rubber and emissive glass.
    if(p==0u && z==1u){
        float metal=clamp(orm.b,.24,.63);
        diffuse=orm.r*(vec3(.014,.016,.017)*alb_mod+linear*.72)*(1.-metal);
        f0=mix(vec3(.039),vec3(.111,.127,.145)*alb_mod+.28*linear,metal);
        f90=vec3(.75,.79,.83);
        rough=clamp(rough,.32,.61);
    }else if(p==2u && z==3u){
        float metal=clamp(orm.b,.43,.78);
        diffuse=orm.r*(.007*alb_mod+.26*linear)*(1.-metal);
        f0=mix(vec3(.034),vec3(.091,.112,.137)*alb_mod+.18*linear,metal);
        f90=vec3(.71,.77,.84);
        rough=clamp(rough,.29,.54);
    }else if(z==1u){
        diffuse=orm.r*(vec3(.019,.022,.018)*alb_mod+linear*vec3(.64,.68,.59));
        rough=clamp(rough,.43,.625);
    }else if(z==2u || z==3u){
        diffuse=orm.r*(.008*alb_mod+linear*(z==2u?.54:.33));
        f0=vec3(.033);f90=vec3(.33);
        rough=clamp(rough,.59,.82);
    }else if(z==4u){
        diffuse*=.25;f0=vec3(.042);f90=vec3(.79);
        rough=clamp(rough,.23,.36);
        emission=pow(clamp(base,0.,1.),vec3(2.2))*clamp(si,0.,1.)*max(gain,0.)*float(tag&31u)/31.;
    }else if(z==5u){
        diffuse*=vec3(.78,1.21,.81);
        rough=.245;f90=vec3(.92);
    }else{
        float steel=z==7u?.85:z==6u?.44:.71;
        if(p==0u && z==0u) steel=clamp(orm.b,.60,.86);
        diffuse*=1.-steel;
        f0=clamp(mix(vec3(.042),vec3(.139,.153,.169)*alb_mod+.4*linear,steel),vec3(0.),vec3(.95));
        f90=vec3(.78,.82,.86);
        rough=clamp(rough,.28,.55);
    }
}
