#ifndef PT_SCENERY_FOLIAGE
#define PT_SCENERY_FOLIAGE
// Include after rock.glsl and surface.glsl. Work in undeformed model space.
// Species 0 leafy tree, 1 pine, 2 snow pine, 3 desert tree, 4 stump, 5 wall tree,
// 6 fern, 7 snow bush, 8 swamp, 9 yellow plant, 10 broadleaf, 11 fallen trunk.
// The caller retains the Xbox alpha test, both faces and the node transforms.

// The cutouts are small. Reject transparent neighbors when estimating the
// underlying pigment at their edges. Preserve the original test and coverage.
vec3 foliagePigment(vec4 center, vec4 a, vec4 b, vec4 c, vec4 d) {
    vec4 weights=vec4(a.a,b.a,c.a,d.a);
    vec3 color=a.rgb*weights.x+b.rgb*weights.y+c.rgb*weights.z+d.rgb*weights.w;
    float sum=dot(weights,vec4(1.));
    vec3 mean=mix(center.rgb,color/max(sum,.001),smoothstep(.05,1.4,sum));
    vec3 local=mix(mean,center.rgb,smoothstep(.43,.93,center.a));
    vec3 detail=clamp(local-mean,-.095,.095)*.58;
    return clamp(local+detail,0.,1.);
}

// The few atlases with one identifiable blade per patch can use the painted
// stem as a guide. Avoid drawing a vein across a whole cluster of leaves.
float foliageRib(vec2 uv, int species, float px) {
    vec2 t=fract(uv);
    float span, d;
    if (species==6) {
        // Two fern fronds of different widths, both rooted at the bottom.
        d=t.x<.614 ? t.x-.241 : t.x-.778;
        span=.006*mix(.35,1.,t.y);
    } else if (species==8 || species==10) {
        if (t.x>.63) return 0.;
        // Upper and lower blade share the spine. Stem is a separate strip.
        d=mod(t.y,.5)-.25-.024*(t.x-.12);
        span=.008*(1.-t.x);
    } else if (species==9) {
        d=t.x-.57-.088*(1.-t.y)*(1.-t.y);
        span=.017*mix(.33,1.,t.y);
    } else return 0.;
    return (1.-smoothstep(.12*span,1.6*span,abs(d)))*(1.-smoothstep(.001,.008,px));
}

// Each pinna and each smaller lobe carries its own local length and width
// inside an opaque patch. Never run a secondary vein across a leaf gap.
vec4 fernVeins(vec2 uv, float px) {
    const vec2 patches[10]=vec2[10](
        vec2(196,208),vec2(197,180),vec2(192,128),vec2(194,119),vec2(183,136),
        vec2(80,187),vec2(28,135),vec2(57,74),vec2(38,83),vec2(80,83));
    vec2 t=fract(uv)*256.-vec2(4.,2.);
    vec2 d=vec2(100.);
    for(int i=0;i<10;i++){
        vec2 a=t-patches[i];
        if(dot(a,a)<dot(d,d))d=a;
    }
    if(abs(d.x)>3.29 || abs(d.y)>1.48)return vec4(0.);
    bool lobe=d.x>0.;
    float u=clamp((d.x+(lobe?-.25:3.25))/3.,0.,1.);
    float v=d.y/1.45;
    float edge=abs(v);
    float detail=1.-smoothstep(.00031,.00184,px);
    float taper=1.-smoothstep(.60,1.,u);
    float rib=(1.-smoothstep(.016,(lobe?.21:.38)*mix(.47,1.,taper),edge))
        *(lobe?.62:1.0)*taper;
    float spacing=lobe?4.:9.;
    float arc=spacing*u-.47*edge+.15*v+.09*sin(17.*u);
    float lateral=abs(fract(arc+.5)-.5);
    float vein=(1.-smoothstep(.025,.133,lateral))*(1.-edge);
    float rim=smoothstep(.58,.99,edge);
    float lamina=lobe?smoothstep(.04,.38,u)*(1.-.57*smoothstep(.61,1.,u)):0.;
    return vec4(rib,detail*vein,lamina,rim);
}

// The two stumps share a weathered atlas. The cap UV island is a projection
// across the broken end. The narrow strip along v=0 is the torn bark lip.
SceneryFinish stumpSurface(vec3 p, vec3 n, vec3 v, vec3 base, vec2 uv, float px, mat3 rot) {
    vec4 fleck=sceneryGrain(p,87.,px,rot);
    vec4 dust=sceneryGrain(p,246.,px,transpose(rot));
    vec4 chip=sceneryGrain(p,21.,px,rot);
    vec4 patina=sceneryGrain(p,5.7,px,transpose(rot));
    vec3 grain=vec3(1.,1.,.154);
    vec3 q=p*grain+vec3(.023,-.027,.008)*patina.x+vec3(.006,.004,.002)*chip.x;
    vec4 scales=sceneryGrain(q,23.,px,rot);
    vec4 strands=sceneryGrain(q+.0028*scales.x,82.,px,transpose(rot));
    vec4 hairs=sceneryGrain(q+.001*strands.x,178.,px,rot);
    float line=scales.x+.28*strands.x+.11*hairs.x;
    float fade=1.-smoothstep(.002,.013,px);
    float depth=fade*(1.-smoothstep(.009,.186,abs(line)))*smoothstep(-.46,.52,chip.x+.79*patina.x);
    float split=fade*(1.-smoothstep(.004,.106,abs(strands.x+.23*fleck.x)))*smoothstep(-.43,.52,line-.21*chip.x);
    float weather=.14*patina.x+.165*chip.x+.157*fleck.x+.119*dust.x;
    float gain=1.+weather+.18*scales.x+.34*strands.x+.24*hairs.x-.72*depth-.43*split;
    vec3 lift=grain*((.134+.41*sign(line)*depth)*scales.yzw+.202*strands.yzw+.123*hairs.yzw);
    vec3 slope=lift+.078*chip.yzw+.068*fleck.yzw+.049*dust.yzw;
    vec3 color=mix(base,vec3(.221,.171,.127),.38)*clamp(gain,.32,1.73);
    color*=vec3(1.)+vec3(.12,.003,-.07)*scales.x;
    float lip=1.-smoothstep(.058,.105,uv.y);
    color*=1.-.21*lip;
    // Keep the two cap charts separate from their vertical bark islands.
    bool tall=p.z>.9;
    vec2 capUV=tall ? vec2(.747,.659)-p.xy*vec2(.265,.553)
                    : vec2(.768,.629)+p.xy*vec2(.219,-.495);
    if (dot(uv-capUV,uv-capUV)<.0026 && n.z>.3) {
        vec2 r=p.xy+(tall ? vec2(.084,-.052):vec2(.051,-.017));
        float radius=length(r);
        vec2 radial=r/max(.0001,radius);
        float warp=.023*patina.x+.004*chip.x+.0011*fleck.x;
        float ringPhase=(radius+warp)*32.5+.18*sin(91.*radius)+.095*chip.x;
        float ringDist=abs(fract(ringPhase+.5)-.5);
        float ring=(1.-smoothstep(.01,.214,ringDist))*fade;
        float bright=sin(6.283185*ringPhase)*fade;
        // Taper radial splits to a fine line before they reach the pith.
        float crack=0.;
        for(int k=0;k<7;k++){
            float a=float(k)*2.408+.61;
            vec2 dir=vec2(cos(a),sin(a));
            float start=.053+.17*fract(5.43*float(k)+.7);
            float w=smoothstep(start,start+.182,dot(r,dir));
            float d=abs(dot(r,vec2(dir.y,-dir.x))+.008*chip.x+.002*fleck.x);
            crack=max(crack,w*(1.-smoothstep(.0013,.012*w+px,d)));
        }
        vec3 wood=mix(base,vec3(.36,.202,.108),.36);
        float gainWood=1.+weather-.39*ring+.104*bright+.14*fleck.x-1.08*crack;
        color=wood*clamp(gainWood,.10,1.57)*(1.-.29*smoothstep(.76,1.,radius/(tall?.54:.45)));
        slope=vec3(radial,0.)*(.152*bright-.43*crack)+.11*chip.yzw+.08*fleck.yzw+.061*dust.yzw;
    }
    return SceneryFinish(clamp(color,0.,1.),sceneryTilt(n,slope,v),vec3(.022),vec3(.45),
                         clamp(.844+.074*chip.x+.08*depth,.71,.96),0.);
}

SceneryFinish foliageSurface(int material, int profile_id, int tier,
        vec3 pos, vec3 normal, vec3 eye, vec3 base, float footprint, vec2 uv, int species) {
    float px=max(footprint,.00001);
    vec3 n=dot(normal,normal)>1e-8 ? normalize(normal) : vec3(0,0,1);
    vec3 v=(eye-pos)/max(length(eye-pos),.00001);
    float luma=dot(base,vec3(.24,.68,.08));
    bool needle=species==1 || species==2;
    bool frozen=species==2 || species==7;
    bool dry=species==3 || species==5 || species==9;
    bool damp=species==8 || species==10;
    SceneryFinish s=SceneryFinish(base,n,vec3(.034),vec3(.70),.79,0.);
    // Rotate the noise lattice between scales to avoid alignment with cards.
    mat3 rot=mat3(.36,.48,-.8, -.8,.60,0., .48,.64,.60);
    // The swamp and broadleaf atlas dedicates the rightmost strip to the
    // stems. Shade them as solid stalks, including their tapered ends.
    if (damp && (material==SC_BARK || (material==SC_LEAF && fract(uv.x)>.88))) {
        if (tier<=0) return s;
        vec3 seed=material==SC_BARK ? vec3(.11,.133,.041) : vec3(.078,.050,.019);
        vec4 bend=sceneryGrain(pos,9.,px,rot);
        vec3 axis=vec3(1.,1.,.12);
        vec3 q=pos*axis+vec3(.005,-.004,.002)*bend.x;
        vec4 flute=sceneryGrain(q,65.,px,transpose(rot));
        vec4 fiber=sceneryGrain(q,211.,px,rot);
        float gain=1.+.18*bend.x+.40*flute.x+.35*fiber.x;
        s.color=mix(seed,clamp(base,.33*seed,1.9*seed),.19)*gain;
        s.normal=sceneryTilt(n,axis*(.19*flute.yzw+.089*fiber.yzw)+.047*bend.yzw,v);
        s.roughness=.57+.073*flute.x+.065*bend.x;
        s.transmission=.015;
        return s;
    }
    if (material==SC_BARK) {
        if (tier<=0) return s;
        if (species==4) return stumpSurface(pos,n,v,base,uv,px,rot);
        // Fold and split vertical fibers in model space. Gradually vary the
        // length of the fissures along the stem, retaining narrow unbroken
        // ridges between them. Pine scales curl off the edge of a fissure.
        bool logWood=species==11;
        vec3 axis=logWood?vec3(.14,1.,1.):vec3(1.,1.,needle?.163:.117);
        vec4 burl=sceneryGrain(pos,3.36,px,rot);
        vec4 fault=sceneryGrain(pos,12.7,px,transpose(rot));
        vec4 curl=sceneryGrain(pos,34.,px,rot*rot);
        vec4 flake=sceneryGrain(pos,83.,px,transpose(rot));
        vec3 warp=vec3(.019,-.017,.011)*burl.x+vec3(.006,.004,-.002)*fault.x;
        vec3 q=pos*axis+warp+vec3(.0017,-.002,.001)*curl.x;
        vec4 flute=sceneryGrain(q,needle?13.:17.,px,transpose(rot));
        vec4 grain=sceneryGrain(q+.004*flute.x,needle?40.:49.,px,rot);
        vec4 fiber=sceneryGrain(q+.002*grain.x,101.,px,rot*rot);
        float d=flute.x+.24*grain.x+.09*fiber.x+.099*curl.x;
        float f=grain.x+.22*fiber.x+.09*flake.x;
        float m=1.-smoothstep(.004,.027,px);
        float h=1.-smoothstep(.0018,.012,px);
        float broken=smoothstep(-.58,.47,.92*fault.x+.51*curl.x+.68*burl.x);
        float opening=(1.-smoothstep(.027,.22,abs(d)))*(.27+.73*broken)*m;
        float split=(1.-smoothstep(.014,.177,abs(f)))*smoothstep(-.54,.36,flute.x+.26*fault.x)*h;
        float rolled=(1.-smoothstep(.02,.155,abs(d-.221)))*broken*m;
        float lift=needle?.29:.12;
        float gain=1.+.104*burl.x+.123*fault.x+.124*curl.x+.131*flake.x;
        gain+=.189*flute.x+.257*grain.x+.34*fiber.x+lift*rolled-.47*split;
        // Shorter ribbons of exposed cambium interrupt long dark fissures.
        float ribbon=(1.-smoothstep(.025,.216,abs(f+.26)))*h;
        float flank=smoothstep(-.31,.58,grain.x+.41*curl.x-.45*fault.x);
        gain+=.203*ribbon*broken+.105*flank;
        if (needle) {
            // Thin longitudinal splits in overlapping, weathered bark.
            float groove=abs(fiber.x+.21*f+.091*flake.x);
            float narrow=(1.-smoothstep(.01,.179,groove))*h*flank;
            float upright=smoothstep(.06,.59,abs(dot(flute.yzw,cross(n,vec3(0,0,1)))));
            gain+=.099*grain.x+.132*fiber.x-.38*narrow;
            opening*=.11+.83*upright;
        }
        vec3 slope=axis*((.117+.53*sign(d)*opening-.17*rolled)*flute.yzw+
                         (.144+.29*sign(f)*split)*grain.yzw+.12*fiber.yzw);
        if (tier>1) {
            vec4 whisker=sceneryGrain(q+.00093*fiber.x,228.,px,transpose(rot));
            vec4 dust=sceneryGrain(pos,404.,px,rot);
            slope+=.101*whisker.yzw*axis+.055*dust.yzw;
            gain+=.265*whisker.x+.163*dust.x;
        }
        vec3 seed=vec3(.112,.076,.047);
        if (species==1) seed=vec3(.083,.055,.023);
        if (species==2) seed=vec3(.134,.121,.106);
        if (species==5) seed=vec3(.292,.201,.144);
        if (logWood) seed=vec3(.244,.19,.138);
        vec3 pigment=mix(seed,clamp(base,.19*seed,2.6*seed),.51);
        vec3 hue=vec3(1.)+vec3(.121,.018,-.051)*flute.x;
        if (species==3) {
            // The two desert atlases share a material class. Preserve the
            // B/G ratio where ochre wood fades into sun-bleached patches.
            float pale=smoothstep(.27,.54,base.b/max(.01,base.g));
            seed=mix(vec3(.381,.144,.028),vec3(.633,.501,.377),pale);
            pigment=mix(seed,base,.275);
            gain=mix(1.,gain,.64)+.066*fiber.x;
            opening*=.67;
            slope*=.69;
        }
        s.color=pigment*hue*clamp(gain,.33,1.67)*(1.-.75*opening);
        s.normal=sceneryTilt(n,slope+.08*curl.yzw+.07*flake.yzw+.044*fault.yzw,v);
        s.f0=vec3(dry?.016:.023);
        s.f90=vec3(dry?.30:.49);
        s.roughness=clamp((dry?.92:.83)+.08*opening+.054*fiber.x-.049*rolled,.69,.98);
    } else if (material==SC_LEAF) {
        // Only cool, already bright regions of the snow maps get a powder
        // response. Do not whiten the canopy or frost dark twigs.
        float snow=frozen ? smoothstep(.14,.49,luma)*smoothstep(.48,.91,base.b/max(.001,base.g)) : 0.;
        float blade=dry ? smoothstep(.015,.17,luma) :
            smoothstep(-.06,.20,(base.g-base.r)/max(.018,base.g+base.r));
        float tissue=mix(.29,1.,blade)*(1.-.81*snow);
        s.transmission=(needle?.22:(frozen?.18:(dry?.27:.38)))*tissue;
        s.roughness=mix(damp?.46:(dry?.64:.55),.82,snow);
        s.f0=vec3(mix(.029,.019,snow));
        s.f90=vec3(mix(.74,.56,snow));
        if (tier<=0) return s;
        float scale=needle?.65:(species==6 || species==7 ? 1.6 : 1.);
        vec4 variation=sceneryGrain(pos,3.2*scale,px,rot);
        vec4 fold=sceneryGrain(pos+.017*variation.x,15.*scale,px,transpose(rot));
        vec4 cell=sceneryGrain(pos,52.*scale,px,rot*rot);
        vec3 slope=.117*fold.yzw+.077*cell.yzw;
        float gain=1.+.15*variation.x+.109*fold.x+.084*cell.x;
        float gloss=.058*fold.x-.057*variation.x;
        if (tier>1) {
            float rib=foliageRib(uv,species,px);
            vec4 wax=sceneryGrain(pos,193.*scale,px,rot);
            slope+=.046*wax.yzw;
            gain+=.116*wax.x+.24*rib;
            gloss+=.038*wax.x+.10*rib;
            s.transmission*=1.-.48*rib;
            if (species==6) {
                vec4 veins=fernVeins(uv,px);
                // A shaded line alongside the raised midrib makes each
                // illuminated row distinct. Taper the tint into its edges.
                vec4 patchLight=sceneryGrain(pos,99.,px,rot);
                float sunlit=veins.z*(1.-.46*veins.w);
                float warm=clamp(.50+.42*variation.x+.22*patchLight.x,.0,1.);
                base*=mix(vec3(.67,.83,.67),vec3(1.04,.96,.68),warm);
                base*=.65+.84*sunlit-.075*veins.w+.17*patchLight.x;
                base+=vec3(.057,.078,.012)*(veins.x+.70*veins.y+.61*sunlit);
                gain+=.27*veins.x+.16*veins.y+.081*patchLight.x;
                slope+=.071*patchLight.yzw+.042*cell.yzw;
                gloss+=.11*veins.x-.060*sunlit+.079*veins.w;
                s.transmission*=.77+.66*sunlit+.29*veins.w-.43*veins.x;
            } else if (species==8 || species==9 || species==10) {
                // Fine lateral folds branch off the spine of each leaf.
                // Vary the spacing and fade before the folds alias.
                vec2 t=fract(uv);
                vec2 leaf=species==9 ? vec2(1.-t.y,t.x-.57-.088*(1.-t.y)*(1.-t.y)) :
                          vec2(t.x,mod(t.y,.5)-.25-.024*(t.x-.12));
                float crosswise=abs(leaf.y);
                float along=leaf.x-.39*crosswise-.37*crosswise*crosswise;
                float vein=abs(fract(along*31.+.21*fold.x+.08*cell.x+.5)-.5);
                float fade=(1.-smoothstep(.001,.006,px))*smoothstep(.002,.013,crosswise);
                if (species==8 || species==10) fade*=1.-smoothstep(.57,.63,t.x);
                float relief=(1.-smoothstep(.01,.118,vein))*fade;
                gain+=.11*relief;
                gloss+=.043*relief;
                slope+=.08*relief*cell.yzw;
            }
            if (needle) {
                // Needles scatter rough highlights within each painted spray.
                vec4 tip=sceneryGrain(pos+.004*cell.x,93.,px,transpose(rot));
                gain+=.174*tip.x;
                slope+=.132*tip.yzw;
                gloss+=.076*tip.x;
            }
        }
        vec3 hue=vec3(1.)+vec3(.114,.018,-.09)*variation.x*tissue;
        s.color=base*hue*clamp(gain,.56,1.49);
        if (species==6) {
            // Small patches near the tips sample the bright side of the atlas.
            float shade=1.-smoothstep(.026,.28,luma);
            s.color*=mix(vec3(.65,.774,.67),vec3(.91,.95,.88),shade);
            s.transmission*=.76;
        }
        s.normal=sceneryTilt(n,slope*(1.-.34*snow),v);
        s.roughness=clamp(s.roughness+gloss,.37,.93);
    } else {
        return scenerySurface(material,profile_id,tier,pos,n,eye,base,px,1e4);
    }
    s.color=clamp(s.color,0.,1.);
    return s;
}
#endif
