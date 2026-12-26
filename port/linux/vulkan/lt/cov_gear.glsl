#ifndef COV_GEAR_GLSL
#define COV_GEAR_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_COV_GEAR
#define PT_MAT_SCENERY_FAMILY_COV_GEAR 36u
#endif
#include "pt_thin_film.glsl"
void cg6_finish(uint p,vec3 base,vec4 orm,uint code,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    emission=vec3(0.);rough=orm.g;
    if(z==0u || z==1u){
        vec3 dye=vec3(.036,.089,.355)*(.61+.85*dot(base,vec3(.26,.57,.17)))+.19*c;
        if(z==1u)dye*=.51;
        diffuse=.26*dye*orm.r;f0=.022+.74*dye;
        f90=vec3(.56,.71,.97);rough=z==0u?clamp(rough,.29,.41):clamp(rough,.39,.54);
    }else if(z==3u || z==4u){
        f0=vec3(.042);f90=vec3(.96);
        diffuse=c*orm.r*(z==3u?.59:.19);
        emission=vec3(1.,.034+.29*c.g,.004)*float(code&31u)/31.*
                 clamp(si,0.,1.)*max(gain,0.)*(z==4u?1.95:.86);
        rough=z==3u?clamp(rough,.28,.39):clamp(rough,.18,.25);
    }else{
        vec3 tint=z==2u?vec3(.42,.28,.091):z==5u?vec3(.074,.067,.095):
                  z==6u?vec3(.244,.264,.336):vec3(.297,.326,.414);
        float met=z==5u?.45:z==2u?.77:.81;
        diffuse=(.14*tint+c)*(1.-met)*orm.r;
        f0=mix(vec3(.04),tint+.37*c,met);
        f90=vec3(.89,.86,1.);rough=clamp(rough,.27,.545);
    }
}
void cg6_coating(uint p,uint code,float mu,float gain,inout vec3 f0,inout vec3 f90){
    if(p==0u && (code>>5u)==0u && gain>0.)
        pt_thin_film_apply(f0,f90,mu,324.,1.46,gain);
}
#ifndef WAVE6_UNIT
void cg6_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    float lod=clamp(log2(max(1.,256.*max(length(dx),length(dy)))),0.,8.);
    float edge=exp2(ceil(lod))/512.;
    vec2 tc=clamp(fract(uv),edge,1.-edge);
    uint p=hot.astra_prof;
    vec2 offset=vec2(p&1u,(p>>1u)&1u);
    tc=.5*(tc+offset);
    vec2 tag_uv=.5*(fract(uv)+offset);
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint tag=uint(round(255.*pbr_texel(hot.orm_slot,tag_uv,vec2(0),vec2(0),true).a));
    cg6_finish(p,base,orm,tag,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    cg6_coating(p,tag,clamp(dot(ctx.geo_n,ctx.view_dir),0.,1.),0.,s.f0,s.f90);
    s.sss_profile=0u;
    s.aux_weight=0.;
    s.authored_rough=true;
    s.disable_toksvig=true;
    if(!secondary_diffuse){
        vec3 raw=textureLod(hit_textures[nonuniformEXT(hot.normal_slot)],tc,lod).rgb;
        vec3 n=ctx.has_derivs
            ? pbr_decode_dx_normal_derivs(raw,ctx.geo_n,ctx.dpx,ctx.dpy,dx,dy,ctx.tbn)
            : pbr_decode_dx_normal_tbn(raw,ctx.tbn,ctx.geo_n);
        if(dot(n,ctx.flat_n)<0.) n=-n;
        s.normal=dot(n,ctx.view_dir)>0.?n:ctx.flat_n;
    }
}
#endif
#endif
