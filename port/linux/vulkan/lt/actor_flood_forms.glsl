#ifndef ACTOR_FLOOD_FORMS_GLSL
#define ACTOR_FLOOD_FORMS_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_FLOOD_FORMS
#define PT_MAT_SCENERY_FAMILY_FLOOD_FORMS 34u
#endif
// Permit only known profile / zone combinations. Always overwrite inherited aux.
uint ff_step(uint p,uint tag){
    uint z=tag>>5u;
    if(p==0u && z==1u)return 12u;
    if(p<=1u && z==2u)return 8u;
    if(p==2u && z==3u)return 14u;
    if(p==1u && z==4u)return 10u;
    return 0u;
}
void ff_finish(vec3 base,vec4 orm,uint tag,
               out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough)
{
    uint z=tag>>5u;
    diffuse=pow(clamp(base,0.,1.),vec3(2.2))*orm.r;
    f0=vec3(.034);f90=vec3(1.);emission=vec3(0.);
    rough=clamp(orm.g,.49,.68);
    if(z==1u || z==3u){
        f0=vec3(.041);rough=clamp(orm.g,.24,.38);
    }else if(z==2u){
        f0=vec3(.040);rough=clamp(orm.g,.24,.38);
    }else if(z==4u){
        f0=vec3(.038);rough=clamp(orm.g,.24,.38);
    }else if(z==5u){
        f0=vec3(.035);rough=clamp(orm.g,.30,.61);
    }else if(z==6u){
        f0=vec3(.045);rough=clamp(orm.g,.32,.475);
    }
    if (z>=1u && z<=4u){
        f0=vec3(.043);
        diffuse*=vec3(.988,.936,.898);
    }
}
#ifndef WAVE5_UNIT
void ff_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    float side=hot.astra_prof<2u?512.:256.;
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,hot.astra_prof<2u?9.:8.);
    float edge=exp2(ceil(lod))/(2.*side);
    vec2 tc=clamp(fract(uv),edge,1.-edge);
    tc.x=.5*(tc.x+((hot.astra_prof&1u)!=0u?1.:0.));
    vec2 tag_uv=fract(uv);
    tag_uv.x=.5*(tag_uv.x+((hot.astra_prof&1u)!=0u?1.:0.));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint tag=uint(round(255.*pbr_texel(hot.orm_slot,tag_uv,vec2(0),vec2(0),true).a));
    ff_finish(base,orm,tag,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    uint k=ff_step(hot.astra_prof,tag);
    s.aux_weight=float(k)/14.;
    s.sss_profile=k!=0u?2u:0u;
    if(hot.astra_prof==3u && (tag>>5u)!=7u)
        s.roughness=clamp(s.roughness,.30,.38);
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
