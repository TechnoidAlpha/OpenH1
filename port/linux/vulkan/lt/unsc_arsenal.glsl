#ifndef ua7_GLSL
#define ua7_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_UNSC_ARSENAL
#define PT_MAT_SCENERY_FAMILY_UNSC_ARSENAL 39u
#endif
#ifndef ua7_BAKE
uvec3 ua7_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<6u) return uvec3(p-2u,512u,2u);
    if(p<8u) return uvec3(p-6u,1024u,1u);
    if(p<12u) return uvec3(p-8u,1024u,2u);
    if(p<14u) return uvec3(p-12u,512u,1u);
    if(p<16u) return uvec3(p-14u,2048u,1u);
    return uvec3(0,1024,1);
}
#endif
void ua7_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    float value=.62+.7*mask;
    vec3 power=clamp(si,0.,1.)*clamp(gain,0.,1.);
    if(z==0u){
        bool parked=p==0u || p==8u;
        diffuse=(p==8u?vec3(.022,.024,.025):vec3(.027,.031,.038))*orm.r*value;
        f0=(parked?vec3(.082,.088,.096):vec3(.153,.169,.19))*value;
    }else if(z==1u){
        diffuse=vec3(.024,.024,.026)*orm.r*value;
        if(p==2u) diffuse=vec3(.152,.071,.052)*orm.r*value;
        if(p==3u) diffuse=.004+.65*c*orm.r;
        f0=vec3(.037,.039,.043);
    }else if(z==2u){
        diffuse=vec3(.013,.015,.017)*orm.r*value;
        f0=vec3(.029,.031,.033);
    }else if(z==3u){
        diffuse=vec3(.024,.017,.009)*orm.r;
        f0=vec3(.566,.356,.132)*value;
        f90=vec3(.99,.94,.78);
    }else if(z==4u){
        if(p==14u){
            diffuse=vec3(.29,.31,.28);f0=vec3(.032);
        }else{
            diffuse=.006+.63*c;f0=vec3(.023,.024,.026);
            if(p==0u){f90=vec3(.23);f0=vec3(.013+.009*y);}
            if(p==8u || p==9u || p==5u) emission=power*c*mask;
        }
    }else if(z==5u){
        if(p==14u){
            // Passive fallback for a tag without a valid faceplate chart.
            diffuse=vec3(.012,.001,.001); f0=vec3(.044); rough=.126;
        }else{
            diffuse=.57*c;f0=vec3(.042);emission=power*mask*c;
        }
    }else if(z==6u){
        diffuse=mix(vec3(.043,.057,.021),vec3(.123,.134,.071),mask)*orm.r;
        f0=mix(vec3(.047,.049,.043),vec3(.143,.138,.122),smoothstep(.49,.87,mask));
    }else{
        diffuse=p==1u?.56*c:vec3(.006,.007,.008);
        f0=vec3(p==14u && mask>.5?.0387:p==1u?.047:.031);
    }

}
#ifndef WAVE7_UNIT
#include "fp_sniper_finish.glsl"
void ua7_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    // Chart 32 includes UV islands outside the turned scope. Only the
    // original cap/barrel window belongs to the authored housing finish.
    if(p==14u && uv.x>=0. && uv.x<.5 && uv.y>=0. && uv.y<.5){
        const vec2 extent=vec2(405.72494087,386.95902953);
        vec2 st=vec2(81.77468528,57.03993286)+clamp((uv*2048.-8.)/1008.,0.,1.)*extent;
        if(all(greaterThan(st,vec2(315.,362.))) && all(lessThan(st,vec2(443.,457.)))){
            vec2 grad=extent*(2048./(1008.*512.));
            vec2 du=dx*grad,dv=dy*grad;
            vec2 fw=ctx.has_derivs?max(abs(du)+abs(dv),vec2(1.e-5)):vec2(1./512.);
            vec3 n=sn_safe_norm(ctx.geo_n,ctx.flat_n);
            vec3 U,B,mapped;
            float iu,iv;
            sn_chart_basis(n,ctx.dpx,ctx.dpy,du,dv,ctx.has_derivs,ctx.tbn[0],ctx.tbn[1],U,B,iu,iv);
            sn_r9_housing(st,fw,n,U,B,iu,iv,s.diffuse,s.f0,s.f90,s.emission,s.roughness,mapped);
            s.authored_rough=true;
            s.disable_toksvig=true;
            if(!secondary_diffuse){
                if(dot(mapped,ctx.flat_n)<0.) mapped=-mapped;
                s.normal=dot(mapped,ctx.view_dir)>0.?mapped:ctx.flat_n;
            }
            return;
        }
    }
    // Refined metal, chart 33. Invert the eight-texel gutter transform
    // from ua7_chart before evaluating the original view-dependent optics.
    // No baked dome normal or additive IR light is applied to this chart.
    if(p==14u && uv.x>=.5 && uv.x<1. && uv.y>=0. && uv.y<.5){
        const vec2 extent=vec2(123.40813306,43.23503471);
        vec2 chart=clamp((uv*2048.-vec2(1032.,8.))/1008.,0.,1.);
        vec2 st=vec2(319.88769360,463.35863279)+chart*extent;
        vec2 grad=extent*(2048./(1008.*512.));
        vec2 du=dx*grad, dv=dy*grad;
        vec2 fw=max(abs(du)+abs(dv),vec2(1.e-5));
        vec3 n=sn_safe_norm(ctx.geo_n,ctx.flat_n);
        vec3 U,B;
        float iu,iv;
        sn_chart_basis(n,ctx.dpx,ctx.dpy,du,dv,ctx.has_derivs,ctx.tbn[0],ctx.tbn[1],U,B,iu,iv);
        vec2 grainScale=vec2(.916,.799);
        float grit=sn_grain(st/512.*grainScale,fw*grainScale);
        vec3 mapped=n;
        s.diffuse=vec3(0.); s.f0=vec3(0.); s.f90=vec3(0.);
        s.emission=vec3(0.); s.roughness=.49;
        sn_r9_faceplate(st,fw,n,U,B,ctx.view_dir,iu,iv,1.,grit,
                        s.diffuse,s.f0,s.f90,s.emission,s.roughness,mapped);
        s.roughness=clamp(s.roughness,.085,.94);
        s.authored_rough=true;
        s.disable_toksvig=true;
        if(!secondary_diffuse){
            if(dot(mapped,ctx.flat_n)<0.) mapped=-mapped;
            s.normal=dot(mapped,ctx.view_dir)>0.?mapped:ctx.flat_n;
        }
        return;
    }
    // Refined metal, chart 8: sealed analytical side status window (green segmented gauge
    // + witness dot behind curved refracting glass, inverted from ua7_chart id==8).
    if(p==14u){
        vec2 px=uv*2048.;
        if(px.x>=341. && px.x<682. && px.y>=1280. && px.y<1536.){
            vec2 uv512=vec2(-62.89939727,-249.37099260)+
                clamp((px-vec2(349.,1288.))/vec2(325.,240.),0.,1.)*vec2(59.23527886,114.73612573);
            float q0=(-uv512.x*(1./128.)-.02)*(1./.96);
            float q1=(((uv512.y*(1./512.)+1.)*4.-2.)-.02)*(1./.96);
            vec2 s_mm=vec2((q0-.25)*20.,(q1-.5)*16.);
            const vec2 grad_s=vec2(-60.75413216,127.48458415);
            vec2 du_s=dx*grad_s, dv_s=dy*grad_s;
            vec2 fw_s=ctx.has_derivs?max(abs(du_s)+abs(dv_s),vec2(.02)):vec2(.08);
            vec3 n=sn_safe_norm(ctx.geo_n,ctx.flat_n);
            vec3 U,B,mapped;
            float iu,iv;
            sn_chart_basis(n,ctx.dpx,ctx.dpy,du_s*(1./512.),dv_s*(1./512.),
                           ctx.has_derivs,-ctx.tbn[0],ctx.tbn[1],U,B,iu,iv);
            sn_status_window(s_mm,fw_s,mat3(U,n,B),n,ctx.view_dir,
                             s.diffuse,s.emission,mapped,s.roughness,s.f0,s.f90);
            s.authored_rough=true;
            s.disable_toksvig=true;
            if(!secondary_diffuse){
                if(dot(mapped,ctx.flat_n)<0.) mapped=-mapped;
                s.normal=dot(mapped,ctx.view_dir)>0.?mapped:ctx.flat_n;
            }
            return;
        }
    }
    uvec3 grid=ua7_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=p>=14u?vec3(0.):pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    ua7_finish(p,base,orm,code,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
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
