#ifndef ACTOR_ELITE_GLSL
#define ACTOR_ELITE_GLSL
#include "elite_zones.glsl"
#ifndef PT_MAT_SCENERY_FAMILY_ELITE
#define PT_MAT_SCENERY_FAMILY_ELITE 27u
#endif
// Called before the generic SOSO combiner, once, for both primary and secondary.
// Categorical mip-zero classification is separate from filtered optical parameters.
void el_finish(uint p,vec2 uv,vec3 base,vec3 mask,float chest_g,vec4 orm,vec3 cc,vec3 si,float gain,
               out vec3 albedo,out vec3 f0,out vec3 f90,out vec3 emission,out float rough)
{
    uint z=el_zone(p,uv,mask);
    vec3 dye=pow(clamp(base,0.,1.),vec3(2.2));
    albedo=dye;
    emission=vec3(0);
    f0=vec3(.04);
    f90=vec3(1);
    rough=orm.g;
    if (z==EL_PLATE) {
        vec3 rank=clamp(cc,0.,1.);
        float peak=max(rank.r,max(rank.g,rank.b));
        vec3 hue=rank/max(peak,.001);
        float sat=1.-min(hue.r,min(hue.g,hue.b));
        float tone=dot(base,vec3(.299,.587,.114));
        vec3 paint=pow(hue,vec3(2.32))*pow(peak,1.65)*(.25+.47*tone);
        float metal=clamp(orm.b,.69,.94);
        albedo=paint*(1.-metal)*orm.r;
        f0=mix(vec3(.035),vec3(.012)+.85*paint,metal);
        f0*=clamp(.25+1.5*orm.a,.82,1.08);
        f90=mix(vec3(.94),vec3(.41,.35,.54)+.45*hue,sat);
        rough=clamp(rough+.084,.322,.54);
        pbr_fold_coat(.18,albedo,f0,rough,f90);
        if (p==EL_TORSO) {
            float halo=smoothstep(.085,.98,chest_g);
            emission=vec3(.072,.36,1.)*clamp(si,0.,1.)*max(gain,0.)*(.94*halo);
        }
    } else if (z==EL_SKIN) {
        if (p==EL_SPECIAL && el_box(fract(uv)*256.,vec4(215,85,256,142))) albedo*=vec3(.24,.31,.42);
        f0=vec3(.032);
        rough=clamp(rough,.33,.56);
    } else if (z==EL_LIGHT) {
        float lit=smoothstep(.085,.80,mask.g);
        if (p==EL_HEAD || p==EL_CRESCENT) lit=smoothstep(.24,.66,base.r);
        if (p==EL_SPECIAL) lit=max(lit,smoothstep(.36,.90,base.g-base.r));
        vec3 radiance=clamp(si,0.,1.)*lit;
        emission=pow(base*radiance,vec3(2.2))*2.2*max(gain,0.);
        albedo*=1.-.9*max(radiance.x,max(radiance.y,radiance.z));
        rough=.29;
    } else {
        albedo*=orm.r;
        rough=clamp(rough,.58,.72);
    }
}
vec3 el_baked_mask(float metal) {
    return vec3(0.,0.,step(.5,metal));
}
#ifndef ELITE_UNIT
// A half atlas is an independent 512 square through mip 9. At both LODs
// clamp to at least half a coarse texel inside its rectangle.
vec3 el_coord(uint p,vec2 uv,vec2 dx,vec2 dy) {
    vec2 dim=p==EL_SPECIAL ? vec2(1024.) : (p==EL_TORSO ? vec2(1024.,512.) : vec2(512.));
    float lod=clamp(log2(max(1.,max(length(dx*dim),length(dy*dim)))),0.,log2(dim.y));
    vec2 edge=.5*exp2(ceil(lod))/dim;
    vec2 tc=clamp(fract(uv),edge,1.-edge);
    if (el_paired(p)) tc.x=.5*(tc.x+(el_right(p) ? 1. : 0.));
    return vec3(tc,lod);
}
void el_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    uint p=hot.astra_prof;
    vec3 coord=el_coord(p,uv,dx,dy);
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    // A late material alias can have the atlas and no live multi
    // descriptor. Its mip-zero metallic is nonzero only on EL_PLATE.
    // Read that half at LOD 0, never the filtered metal across a seam.
    bool live=(hot.flags & PBR_MAT_HAS_MULTI_MAP)!=0u;
    vec3 m;
    if (live)
        m=pbr_texel(hot.multi_slot,uv,vec2(0),vec2(0),true).rgb;
    else {
        vec2 at=el_coord(p,uv,vec2(0),vec2(0)).xy;
        m=el_baked_mask(pbr_texel(hot.orm_slot,at,vec2(0),vec2(0),true).b);
    }
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],coord.xy,coord.z);
    // Preserve point selection for lamps and organic zones. Filter only torso radiance.
    float halo=live && p==EL_TORSO ? pbr_texel(hot.multi_slot,uv,dx,dy,false).g : 0.;
    el_finish(p,uv,base,m,halo,orm,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    if (p != EL_SPECIAL && el_zone(p, uv, m) == EL_PLATE) {
        vec3 cc_r = clamp(ctx.inst_cc, 0.0, 1.0);
        if (cc_r.b >= 0.65 && cc_r.b >= 1.5 * max(cc_r.r, cc_r.g)) {
            float mu = clamp(dot(ctx.geo_n, ctx.view_dir), 0.0, 1.0);
            pt_thin_film_apply(s.f0, s.f90, mu, 355.0, 1.43, 0.355);
        }
    }
    s.authored_rough=true;
    s.disable_toksvig=true; // prefiltered at load
    if (!secondary_diffuse) {
        vec3 raw=textureLod(hit_textures[nonuniformEXT(hot.normal_slot)],coord.xy,coord.z).rgb;
        vec3 n=ctx.has_derivs
            ? pbr_decode_dx_normal_derivs(raw,ctx.geo_n,ctx.dpx,ctx.dpy,dx,dy,ctx.tbn)
            : pbr_decode_dx_normal_tbn(raw,ctx.tbn,ctx.geo_n);
        if (dot(n,ctx.flat_n)<0.) n=-n;
        s.normal=dot(n,ctx.view_dir)>0. ? n : ctx.flat_n;
    }
}
#endif
#endif
