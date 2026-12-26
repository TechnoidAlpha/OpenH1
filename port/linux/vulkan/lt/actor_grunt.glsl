#ifndef ACTOR_GRUNT_GLSL
#define ACTOR_GRUNT_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_GRUNT
#define PT_MAT_SCENERY_FAMILY_GRUNT 28u
#endif
// ORM.a is a categorical mip-zero tag. Never interpolate its value.
void gr_finish(vec3 base,vec4 orm,uint tag,vec3 cc,vec3 si,float gain,
               out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=tag>>5u;
    diffuse=pow(clamp(base,0.,1.),vec3(2.2))*orm.r;
    f0=vec3(.04);f90=vec3(1.);emission=vec3(0.);rough=orm.g;
    if(z==1u){
        float tone=.23+.70*dot(base,vec3(.299,.587,.114));
        vec3 dye=pow(clamp(cc,0.,1.)*tone,vec3(2.2));
        float metal=clamp(orm.b,.68,.90);
        diffuse=dye*(1.-metal)*orm.r;
        f0=mix(vec3(.045),.065+.79*dye,metal);
        f90=vec3(.91,.86,1.);
        rough=clamp(rough,.23,.52);
        pbr_fold_coat(.59,diffuse,f0,rough,f90);
    } else if(z==0u){
        f0=vec3(.035);rough=clamp(rough,.51,.69);
    } else if(z==7u){
        // Dense horn, distinct from the soft hide and elbow spurs.
        f0=vec3(.043);rough=clamp(rough,.34,.44);
    } else if(z==2u){
        f0=vec3(.038);rough=clamp(rough,.38,.48);
    } else if(z==3u){
        diffuse*=.64;rough=clamp(rough,.58,.73);
    } else if(z==5u){
        vec3 light=clamp(si,0.,1.)*(float(tag&31u)/31.);
        emission=pow(base*light,vec3(2.2))*2.2*max(gain,0.);
        diffuse*=1.-.9*max(light.r,max(light.g,light.b));
        rough=.31;
    } else {
        float metal=z==6u?.43:.73;
        f0=mix(vec3(.04),.14+.47*diffuse,metal);
        diffuse*=1.-metal;
        rough=clamp(rough,z==6u?.48:.32,.59);
    }
}
#ifndef WAVE2_UNIT
void gr_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    float lod=clamp(log2(max(1.,512.*max(length(dx),length(dy)))),0.,9.);
    float edge=exp2(ceil(lod))/1024.;
    vec2 tc=clamp(fract(uv),edge,1.-edge);
    if(hot.astra_prof==1u || hot.astra_prof==2u)
        tc.x=.5*(tc.x+(hot.astra_prof==2u?1.:0.));
    vec2 tag_uv=fract(uv);
    if(hot.astra_prof==1u || hot.astra_prof==2u)
        tag_uv.x=.5*(tag_uv.x+(hot.astra_prof==2u?1.:0.));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint tag=uint(round(255.*pbr_texel(hot.orm_slot,tag_uv,vec2(0),vec2(0),true).a));
    gr_finish(base,orm,tag,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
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
