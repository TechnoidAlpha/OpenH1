#ifndef ACTOR_FORERUNNER_GLSL
#define ACTOR_FORERUNNER_GLSL
#include "pt_thin_film.glsl"

#ifndef PT_MAT_SCENERY_FAMILY_FORERUNNER
#define PT_MAT_SCENERY_FAMILY_FORERUNNER 33u
#endif
void fr_finish(vec3 base,vec4 orm,uint tag,vec3 si,float gain,
               out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough)
{
    uint z=tag>>5u;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    emission=vec3(0.);
    if(z>=4u){
        vec3 color=z==4u?vec3(.023,.45,1.):z==5u?vec3(.043,.228,1.):
                   z==6u?vec3(1.,.052,.016):vec3(.029,1.,.14);
        if(z==4u)color=mix(vec3(.011,.094,.77),vec3(.29,.85,1.),smoothstep(.2,.99,base.g));
        float strength=float(tag&31u)/31.;
        emission=color*clamp(si,0.,1.)*max(gain,0.)*strength*(z==4u?2.35:1.36);
        diffuse=c*.25*orm.r;
        f0=vec3(.044);f90=vec3(.93,.97,1.);
        rough=clamp(orm.g,.18,.27);
    }else{
        float metal=z==0u?.87:z==1u?.28:z==2u?.68:.76;
        vec3 tint=z==0u?vec3(.305,.332,.364):z==1u?vec3(.057,.066,.082):
                  z==2u?vec3(.138,.161,.185):vec3(.051,.099,.234);
        vec3 dye=c/(1.+2.4*c);
        if(z==3u)dye*=.42;
        diffuse=(dye+.24*tint)*orm.r*(1.-metal);
        f0=mix(vec3(.041),tint+.67*dye,metal);
        f90=vec3(.90,.935,.972);
        rough=z==1u?clamp(orm.g,.48,.67):clamp(orm.g,.27,.57);
    }
}
#ifndef WAVE5_UNIT
void fr_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    float lod=clamp(log2(max(1.,512.*max(length(dx),length(dy)))),0.,9.);
    float edge=exp2(ceil(lod))/1024.;
    vec2 tc=clamp(fract(uv),edge,1.-edge);
    tc.x=.5*(tc.x+((hot.astra_prof&1u)!=0u?1.:0.));
    vec2 tag_uv=fract(uv);
    tag_uv.x=.5*(tag_uv.x+((hot.astra_prof&1u)!=0u?1.:0.));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint tag=uint(round(255.*pbr_texel(hot.orm_slot,tag_uv,vec2(0),vec2(0),true).a));
    fr_finish(base,orm,tag,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    if(hot.astra_prof==0u){
        if((tag>>5u)==4u){
            s.emission*=vec3(.62,.84,1.13);
            s.roughness=.166;
        }
        if((tag>>5u)==0u || (tag>>5u)==3u){
            vec2 q=fract(uv)*512.;
            float r=min(length((q-vec2(342.,108.))/vec2(34.,35.)),length(q-vec2(427.,107.))/23.);
            float rim=1.-smoothstep(.055,.22,abs(r-1.08));
            if(rim>.001) pt_thin_film_apply(s.f0,s.f90,abs(dot(ctx.view_dir,ctx.geo_n)),359.,1.47,.34*rim);
        }
    }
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
