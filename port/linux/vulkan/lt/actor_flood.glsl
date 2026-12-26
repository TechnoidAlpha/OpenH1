#ifndef ACTOR_FLOOD_GLSL
#define ACTOR_FLOOD_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_FLOOD
#define PT_MAT_SCENERY_FAMILY_FLOOD 29u
#endif
void fl_finish(vec3 base,vec4 orm,uint tag,vec3 si,float gain,
               out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=tag>>5u;
    diffuse=pow(clamp(base,0.,1.),vec3(2.2))*orm.r;
    f90=vec3(1.); emission=vec3(0.);
    // Reconstruct the lobe from the point tag. Never mix filtered metal into tissue.
    f0=vec3(.034);rough=clamp(orm.g,.58,.76);
    if(z==1u){
        f0=.064+.19*diffuse;diffuse*=.67;rough=clamp(orm.g,.58,.76);
    } else if(z==2u || z==4u){
        f0=vec3(.041);rough=clamp(orm.g,.24,.38);
    } else if(z==3u){
        f0=vec3(.038);rough=clamp(orm.g,.24,.38);
    } else if(z==5u){
        f0=vec3(.036);rough=clamp(orm.g,.65,.81);
    } else if(z==6u){
        f0=vec3(.039);rough=clamp(orm.g,.395,.50);
    }
    if (z>=2u && z<=4u){
        f0=vec3(.043);
        diffuse*=vec3(.988,.936,.898);
    }
}
#ifndef WAVE3_UNIT
void fl_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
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
    fl_finish(base,orm,tag,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    s.aux_weight=0.;
    uint fl_z=tag>>5u;
    if(fl_z==2u){s.aux_weight=10./14.;s.sss_profile=2u;}
    else if(fl_z==3u){s.aux_weight=14./14.;s.sss_profile=2u;}
    else if(fl_z==4u){s.aux_weight=8./14.;s.sss_profile=2u;}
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
