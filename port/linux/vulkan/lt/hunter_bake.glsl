// A50 source coordinates, replicated on all six retail sets.
float hu_y(vec4 c){return dot(c.rgb,vec3(.27,.56,.17));}
float hu_sd(vec2 p,vec2 a,vec2 b){
    vec2 v=b-a;
    return length(p-a-v*clamp(dot(p-a,v)/dot(v,v),0.,1.));
}
float hu_scratch(vec2 q){
    return min(min(hu_sd(q,vec2(23,125),vec2(41,110)),hu_sd(q,vec2(25,128),vec2(36,119))),
               min(hu_sd(q,vec2(56,171),vec2(76,157)),hu_sd(q,vec2(68,51),vec2(75,61))));
}
// Symmetric stepped shield outline. Recess the inner seam and chamfer the lip.
float hu_panel(vec2 q){
    vec2 a=vec2(abs(q.x-52.),q.y);
    float width=12.+36.*smoothstep(31.,65.,a.y)-18.*smoothstep(74.,91.,a.y)
                   +20.*smoothstep(126.,151.,a.y)-43.*smoothstep(169.,213.,a.y);
    return width-a.x;
}
float hu_rim(vec2 q){
    float d=hu_panel(q);
    return .43*smoothstep(.2,3.2,d)-.18*(1.-smoothstep(.1,1.4,abs(d-5.)));
}
void hu_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*(p==0u?vec2(128,256):vec2(p==3u?128:256));
    float lum=hu_y(b),warm=b.r-b.b;
    bool eye=p==3u && q.y>=73. && q.y<79. &&
        ((q.x>=20. && q.x<29.) || (q.x>=51. && q.x<59.)) && m.r>.54;
    bool core=p==0u && q.y>85. && q.y<111. && q.x>27. && q.x<65. &&
        b.g>max(b.r,b.b)+.24 && b.g>.53;
    // G/B mark worm bundles, including dark interstices. Never treat these as lamps.
    bool neck=p==3u && q.x<100. && q.y>71. &&
        (m.g>.045 || warm>.042 || (q.y>81. && b.r>=b.b));
    bool chest=p==4u && q.x<156. && q.y>46. && q.y<124. && (m.g>.04 || warm>.04);
    bool root=p==4u && q.y>139. && q.x>204. && (m.b>.1 || warm>.038);
    bool plate=p==2u && q.x<104. && q.y<218.;
    bool trim=p==2u && ((q.x>=179. && q.y>182.) || (q.x<104. && q.y>=218.));
    bool shell=plate || trim || (p!=0u && (b.b>b.r+.038 || (p==3u && lum>.11)));
    bool joint=(p==2u && q.x>=104. && q.x<219. && q.y>79. && q.y<110.) ||
               (p==1u && q.x>111. && q.x<151. && q.y>139. && q.y<180.);
    float seam=plate?abs(hu_panel(q)-5.):99.;
    float scratch=plate?hu_scratch(q):99.;
    uint z=core?4u:eye?5u:(neck||chest||root)?0u:joint?2u:
           shell?((seam<.92 || lum<.064)?6u:(scratch<.47 || lum>.51)?7u:1u):
           (lum<.115 && m.r<.19)?2u:3u;
    vec2 grad=vec2(hu_y(r)-hu_y(l),hu_y(d)-hu_y(u));
    float avg=.25*(hu_y(r)+hu_y(l)+hu_y(u)+hu_y(d));
    float pit=clamp(3.*(avg-lum),0.,.24);
    vec2 slope=-grad*(z==0u?1.64:z==2u?.48:1.17);
    if(plate && abs(hu_panel(q))<8.)
        slope-=vec2(hu_rim(q+vec2(.5,0))-hu_rim(q-vec2(.5,0)),
                    hu_rim(q+vec2(0,.5))-hu_rim(q-vec2(0,.5)));
    if(scratch<1.2){
        vec2 dx=vec2(.25,0.),dy=dx.yx;
        slope-=.54*vec2(min(.91,hu_scratch(q+dx))-min(.91,hu_scratch(q-dx)),
                        min(.91,hu_scratch(q+dy))-min(.91,hu_scratch(q-dy)));
    }
    if(core||eye) slope*=.16;
    vec3 n=normalize(vec3(clamp(slope,-.56,.56),1.));
    enc=vec4((n*127.+128.)/255.,0.);
    float rough=z==0u?.46-.092*m.g:z==1u?.395-.105*m.r:z==2u?.735:z==3u?.58-.14*m.r:
                z==6u?.54:z==7u?.426:.225;
    float metal=z==1u?.81:z==7u?.67:z==6u?.47:0.;
    float lamp=core?(.38+.62*m.g):eye?m.r:0.;
    float tag=float(32u*z)+round(31.*lamp);
    orm=vec4((z==6u?.78:1.)-pit,rough+.11*pit,metal,tag/255.);
}
