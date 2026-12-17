#ifndef PT_SCENERY_SURFACE
#define PT_SCENERY_SURFACE
// Include rock_study/rock.glsl first. Sample in linear RGB after the native
// texture combiners. Keep alpha, visibility, light maps and emission upstream.
const int SC_ROCK=0, SC_CLIFF=1, SC_ICE=2, SC_BARK=3, SC_LEAF=4;
struct SceneryFinish {
    vec3 color;
    vec3 normal;
    vec3 f0;
    vec3 f90;
    float roughness;
    float transmission;
};

vec3 sceneryTilt(vec3 n, vec3 slope, vec3 v) {
    vec3 t=normalize(n-(slope-n*dot(n,slope)));
    return normalize(t+max(0.,min(.1,dot(n,v))-dot(t,v))*v);
}

// Blend three offset patches on a triangular lattice. Gradients are taken
// before changing the sample coordinates, so mip selection is continuous.
// Supply the same original sampler, derivatives and scales in both hit paths.
vec2 sceneryOffset(ivec2 cell) {
    uint h=stoneHash(ivec3(cell,43));
    return vec2(uvec2(h,h>>16)&65535u)/65536.;
}
vec4 sceneryDetail(sampler2D tex, vec2 uv, vec2 dx, vec2 dy) {
    vec2 grid=mat2(1.,0.,-.57735027,1.15470054)*uv*1.87;
    ivec2 cell=ivec2(floor(grid));
    vec2 f=fract(grid);
    float z=1.-f.x-f.y;
    vec3 w=z>=0.?vec3(z,f):vec3(-z,1.-f.y,1.-f.x);
    w=w*w*(3.-2.*w);
    w/=dot(w,vec3(1.));
    vec2 a=uv+sceneryOffset(cell+(z>=0.?ivec2(0):ivec2(1)));
    vec2 b=uv+sceneryOffset(cell+ivec2(1,0));
    vec2 c=uv+sceneryOffset(cell+ivec2(0,1));
    return w.x*textureGrad(tex,a,dx,dy)+w.y*textureGrad(tex,b,dx,dy)+w.z*textureGrad(tex,c,dx,dy);
}

// Rotate small-scale gradients back into world space so the lattice is
// not aligned with either the wall axes or the next frequency band.
vec4 sceneryGrain(vec3 p, float rate, float px, mat3 basis) {
    vec4 grain=stoneBand(basis*p,rate,px);
    return vec4(grain.x,transpose(basis)*grain.yzw);
}

// p is world space for stationary rock and terrain, undeformed local
// position for vegetation. Normals and eye must be in the same space.
// quality 2 near, 1 mid, 0 far. px is a ray cone or pixel width in map units.
SceneryFinish scenerySurface(int material, int profile, int quality, vec3 p,
        vec3 n, vec3 eye, vec3 base, float px, float aboveGround) {
    n=normalize(n);
    SceneryFinish s=SceneryFinish(base,n,vec3(.035),vec3(.72),.79,0.);
    vec3 v=(eye-p)/max(length(eye-p),.00001);
    if(material==SC_LEAF){
        // Preserve the original alpha silhouette on both faces. Apply this
        // diffuse share against back lighting, never against opacity.
        s.transmission=profile==3?.14:.32;
        s.roughness=profile==3?.74:.56;
        s.f0=vec3(.027);
        if(quality>0){
            vec4 curl=stoneBand(p,16.,px),wax=stoneBand(p,88.,px);
            s.normal=sceneryTilt(n,.057*curl.yzw+.025*wax.yzw,v);
            s.roughness+=.062*curl.x;
            s.color=base*(1.+.055*curl.x+.027*wax.x);
        }
    }else if(material==SC_BARK){
        if(quality>0){
            // Elongated ridges with a slower twist around the trunk.
            vec3 q=p*vec3(1.,1.,.19);
            vec4 split=stoneBand(q,18.,px);
            vec4 fiber=stoneBand(q+.012*split.x,72.,px);
            float x=split.x+.23*fiber.x;
            float fissure=(1.-smoothstep(.015,.14,abs(x)))*(1.-smoothstep(.008,.045,px));
            vec3 slope=(.105*sign(x)*split.yzw+.076*fiber.yzw)*vec3(1.,1.,.19);
            if(quality>1)slope+=.046*stoneBand(q,245.,px).yzw;
            s.color=base*(.99+.115*x-.28*fissure+.08*fiber.x);
            s.normal=sceneryTilt(n,slope,v);
            s.roughness=.78+.08*fissure+.05*fiber.x;
        }
    }else if(material==SC_ROCK){
        if(quality==2){
            rockSurface(p,n,eye,base,px,aboveGround,profile,s.color,s.normal,s.roughness,s.f0,s.f90);
        }else if(quality==1){
            vec4 cut=stoneBand(p,5.3,px),grain=stoneBand(p,35.,px);
            s.color=base*(1.+.14*cut.x+.11*grain.x);
            s.normal=sceneryTilt(n,.108*cut.yzw+.083*grain.yzw,v);
        }
    }else if(material==SC_CLIFF||material==SC_ICE){
        bool ice=material==SC_ICE;
        s.roughness=ice?.39:.82;
        s.f0=ice?vec3(.021):vec3(.036);
        if(quality>0){
            // Stable across BSP batches. Bedding cuts across texture seams.
            vec4 mass=stoneBand(p,.54,px),fracture=stoneBand(p,2.65,px);
            vec4 shelf=stoneBand((p+vec3(.03*fracture.x+.07*mass.x))*vec3(.51,.58,1.55),1.7,px);
            vec3 slope=.139*mass.yzw+.173*fracture.yzw+.125*shelf.yzw;
            float gain=1.+.14*shelf.x+.124*mass.x+.103*fracture.x;
            if(quality==2){
                vec3 q=p*vec3(.77,.83,1.22)+.074*mass.x+.025*fracture.x;
                mat3 basis=mat3(.36,.48,-.8,-.8,.60,0.,.48,.64,.6);
                vec4 chip=sceneryGrain(q,12.,px,basis);
                vec4 grain=sceneryGrain(p,48.,px,transpose(basis));
                vec4 grit=sceneryGrain(p,215.,px,basis*basis);
                vec3 axis;
                float tint;
                float edge=stoneJoint(q*1.24+.044*chip.x,axis,tint);
                float cut=(1.-smoothstep(.003,.043,edge))*smoothstep(-.16,.61,chip.x+.47*fracture.x);
                cut*=1.-smoothstep(.024,.128,px);
                slope+=.136*chip.yzw+.106*grain.yzw+.061*grit.yzw+.53*axis*cut;
                gain+=.107*chip.x+.13*grain.x+.11*grit.x-.34*cut+.107*tint;
                s.roughness+=.067*grain.x+.08*cut;
                if(profile==1&&!ice){
                    // Broken, local ledges. No periodic height bands.
                    vec3 bed=vec3(.57,.7,1.87);
                    vec4 layer=stoneBand((p+.058*fracture.x+.014*chip.x)*bed,4.7,px);
                    float seam=layer.x+.31*shelf.x+.17*chip.x+.065*grain.x;
                    float wear=smoothstep(-.27,.49,.5*fracture.x+.42*chip.x+.37*grain.x);
                    float notch=1.-smoothstep(.005,.17,abs(seam));
                    slope+=(2.*smoothstep(-.118,.118,seam)-1.)*layer.yzw*bed*(.15*notch*wear);
                    gain+=.125*layer.x-.24*notch*wear;
                    vec4 sand=stoneBand(p,451.,px);
                    float vein=chip.x+.38*grain.x+.18*grit.x;
                    float rind=(1.-smoothstep(.015,.18,abs(vein)))*smoothstep(-.27,.52,fracture.x);
                    slope+=.112*grit.yzw+.111*sand.yzw+.095*grain.yzw;
                    slope+=(2.*smoothstep(-.116,.116,vein)-1.)*rind*(.17*chip.yzw+.085*grain.yzw);
                    gain+=.134*chip.x+.085*grit.x+.15*sand.x-.145*rind;
                    // Preserve the map's local hue while compressing baked streaks.
                    float y=dot(base,vec3(.27,.62,.11));
                    base*=clamp(pow(.207/max(y,.015),.42),.68,1.68);
                    base*=vec3(1.,.96,.92)+vec3(.02,.065,.10)*chip.x;
                }
            }
            s.color=base*mix(1.,clamp(gain,.36,1.68),ice?.52:1.);
            s.normal=sceneryTilt(n,slope*(ice?.56:1.),v);
            if(profile==3){
                float frost=smoothstep(.53,.94,n.z+.10*mass.x+.064*fracture.x);
                s.color=mix(s.color,vec3(.69,.75,.82),.54*frost);
                s.roughness=mix(s.roughness,.89,frost);
            }
        }
    }
    s.roughness=clamp(s.roughness,.22,.96);
    s.color=clamp(s.color,0.,1.);
    return s;
}
#endif
