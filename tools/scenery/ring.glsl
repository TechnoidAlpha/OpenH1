// Retail sky ring. The top and bottom meshes share a border at 6.7 degrees.
// The lower chart was folded in half to fit the Xbox atlas. Recover which
// half a fragment belongs to *before* sampling the continuous landscape.
// This requires the projected mesh UV Jacobian, unavailable in a texture bake.
vec3 ringLandscape(vec2 uv,vec2 dx,vec2 dy,vec3 base,bool dusk,float aspect) {
    if(aspect>1.2) return base;
    uv=fract(uv);
    float fold=.468-.408*pow(clamp((uv.y-.30)/.56,0.,1.),.79);
    bool lower=uv.x<fold && uv.y<.96;
    float signX=sign(dx.x*dy.y-dy.x*dx.y);
    float width=uv.y<.443 ? mix(.0815,.1335,(uv.y-.026)/.417)
                : uv.y<.669 ? mix(.1335,.1955,(uv.y-.443)/.226)
                : mix(.1955,.2765,(uv.y-.669)/.159);
    float halfSpan=uv.x<.113?mix(.938,.694,(uv.x-.005)/.108)
                     :uv.x<.253?mix(.694,.465,(uv.x-.113)/.14)
                     :mix(.465,.286,(uv.x-.253)/.185);
    float across=lower?signX*(uv.y-.008)/halfSpan:(uv.x-.562)/width;
    float along=lower?(uv.x-.438)*9.4:(.828-uv.y)*13.6;
    if(!lower && (uv.y>.831 || uv.y<.02 || abs(across)>1.05)) return base;
    float fp=max(length(dx),length(dy))*max(7.,.65/width);
    vec3 q=vec3(across*(1.65+1.85*(1.-smoothstep(-3.8,1.,along))),along*.79,5.83);
    // Kilometre-scale drainage and ridges follow a common continental divide.
    vec2 curl=vec2(fbm3_aa(q*1.24,5,fp*1.24),fbm3_aa(q*1.37+3.4,5,fp*1.37))-.5;
    vec3 w=q+vec3(.69*curl,0.);
    float shelf=fbm3_aa(w*2.1+19.,6,fp*2.1);
    float fine=fbm3_aa(w*12.7,5,fp*12.7)-.5;
    float divide=.75*sin(along*1.17+.62)+.52*sin(along*.65-1.1);
    float land=.22*(divide-w.x)+.75*(shelf-.5)+.31*fine+.054;
    float shore=smoothstep(-.009,.008,land);
    float shallow=exp(-abs(land)*19.);
    vec3 water=mix(vec3(.039,.147,.27),vec3(.09,.482,.57),shallow);
    vec3 mountain=w*vec3(6.,4.2,1.)+vec3(.9*fine);
    float relief=fbm3_aa(mountain,6,fp*7.);
    float ridge=1.-abs(2.*relief-1.);
    float crag=fbm3_aa(3.8*mountain+13.,5,fp*26.)-.5;
    float high=smoothstep(.063,.33,land)*smoothstep(.25,.89,ridge+.27*fine+.47*crag);
    vec3 forest=mix(vec3(.115,.245,.155),vec3(.416,.479,.234),clamp(shelf+fine,0.,1.));
    vec3 ground=mix(forest,vec3(.50,.429,.338),high);
    ground=mix(ground,vec3(.83,.862,.872),smoothstep(.94,1.19,high+.62*fine+.48*crag));
    float west=fbm3_aa(mountain+vec3(.061,.02,0.),5,fp*7.);
    float light=clamp(.93+(relief-west)*sign(.5-relief)*6.+.57*fine+.78*crag,.49,1.42);
    ground*=mix(1.,light,.31+.69*high);
    ground=mix(ground,vec3(.73,.64,.426),.74*exp(-abs(land)*124.));
    vec3 terrain=mix(water,ground,shore);
    // Thin cloud streets with an offset shadow reveal the scale of the land below.
    vec3 air=q*vec3(4.8,7.8,1.)+vec3(4.12*curl,8.);
    air.xy=mat2(.8,-.6,.6,.8)*air.xy;
    air.y+=1.4*shelf+.57*fine;
    float clouds=smoothstep(.535,.77,fbm3_aa(air,6,fp*9.));
    float shade=smoothstep(.535,.77,fbm3_aa(air+vec3(.12,.19,0.),5,fp*9.));
    terrain=mix(terrain*(1.-.35*shade),vec3(.91,.937,.958),clouds*.67);
    float rim=abs(across);
    vec3 steel=mix(vec3(.124,.164,.205),vec3(.34,.365,.397),smoothstep(.955,.97,rim));
    steel+=.37*exp(-abs(rim-.942)*146.);
    terrain=mix(terrain,steel,smoothstep(.916,.941,rim));
    float horizon=1.-smoothstep(-4.1,-.49,along);
    vec3 haze=dusk?vec3(.498,.529,.62):vec3(.86,.88,.95);
    vec3 atmosphere=dusk?vec3(.207,.277,.422):vec3(.56,.684,.858);
    vec3 surface=mix(terrain,atmosphere,dusk?.17:.37);
    if(dusk)surface=pow(max(surface,vec3(.0)),vec3(.74))*vec3(.96,.98,1.05);
    surface=mix(surface,haze,horizon*.94);
    float night=dusk?smoothstep(3.4,9.6,along):0.;
    surface*=1.-.63*night;
    return mix(base,surface,(1.-smoothstep(7.9,10.6,along))*.91);
}
