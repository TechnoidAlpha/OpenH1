#ifndef ARENA_PROPS_GLSL
#define ARENA_PROPS_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_ARENA_PROPS
#define PT_MAT_SCENERY_FAMILY_ARENA_PROPS 44u
#endif
// The draw has neither a color texture nor a multipurpose texture.
// Natural colors come from the instance. Do not add a second light to the scene.
void ar9_lens(uint p,vec3 si,vec3 cc,float gain,vec3 radiosity,
              out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emit,out float rough){
    vec3 signal=clamp(si,0.,1.);
    vec3 tint=vec3(1.);
    vec3 offColor=p==0u?vec3(.083,.037,.008):vec3(.072,.008,.006);
    diffuse=offColor*tint*(1.-.70*max(signal.r,max(signal.g,signal.b)));
    f0=vec3(.039);
    f90=vec3(1.);
    rough=p==0u?.346:.35;
    emit=any(greaterThan(radiosity,vec3(0.)))?max(radiosity,vec3(0.)):
         2.2*max(gain,0.)*pow(signal,vec3(2.2));
}
#ifndef LENS_UNIT
void ar9_lens_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,inout PbrSurface s){
    vec3 rad=(hot.flags & PBR_MAT_HAS_RADIOSITY_EMIT)!=0u?cold.emit_rad:vec3(0.);
    ar9_lens(hot.astra_prof,ctx.inst_si,ctx.inst_cc,cold.emission_scale,rad,
        s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    s.authored_rough=true;
    s.disable_toksvig=true;
}
#endif
#endif
