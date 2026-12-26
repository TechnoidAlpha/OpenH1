#ifndef GRUNT_BAKE_GLSL
#define GRUNT_BAKE_GLSL
// 0 hide, 1 rank paint, 2 claw, 3 rubber, 4 fitting, 5 lamp, 6 intake mesh, 7 toenail.
// Profiles 1 and 2 share the atlas with independent chart halves.
bool gr_rect(vec2 q,vec4 b){return all(greaterThanEqual(q,b.xy)) && all(lessThan(q,b.zw));}
bool gr_ellipse(vec2 q,vec2 c,vec2 size){vec2 d=(q-c)/size;return dot(d,d)<1.;}
// Four shared left/right foot islands. The last island wraps the rear toe.
// Barycentric edge distance keeps the dark root and tip independent of albedo.
float gr_nail(vec2 q,vec2 a,vec2 b,vec2 c){
    vec2 v=inverse(mat2(b-a,c-a))*(q-a);
    return min(min(v.x,v.y),1.-v.x-v.y);
}
float gr_nails(vec2 q){
    return max(max(gr_nail(q,vec2(162,184),vec2(157,212),vec2(184,200)),
                   gr_nail(q,vec2(184,169),vec2(186,201),vec2(209,188))),
               max(gr_nail(q,vec2(207,162),vec2(218,184),vec2(236,176)),
                   gr_nail(q,vec2(227,143),vec2(248,168),vec2(258,142))));
}
uint gr_chart(uint p,vec2 q,vec3 b,vec3 m){
    // The trim around the respirator and the edge of the torso plate
    // cross several chart boxes. Let rank paint win outside glow cells.
    if(m.b>.68 && m.g<=.085) return 1u;
    if(p==0u){
        if(q.x<97. && q.y<83. && m.b>.68) return 1u;
        if(gr_nails(q)>=0.) return 7u;
        bool spur=gr_ellipse(q,vec2(50,118),vec2(10,36)) && b.r>.38;
        bool digit=gr_nail(q,vec2(122,175),vec2(121,195),vec2(136,192))>=0.;
        if(spur || digit || (q.y>216. && q.x>106. && b.g>.25)) return 2u;
        return 0u;
    }
    if(p<3u){
        // Shellback diffuse maps the respirator endcap over a plate on head/back.
        if(p==1u && gr_rect(q,vec4(94,209,128,250))) return 6u;
        if(gr_rect(q,vec4(3,15,82,32)) && m.g>.16) return 5u;
        if(gr_rect(q,vec4(129,70,139,114)) || gr_rect(q,vec4(129,11,146,28))) return 6u;
        if(gr_ellipse(q,vec2(206,198),vec2(22,37)) && b.b>b.r*1.08) return 0u;
        if(q.x>146. && q.y>78.){
            if(m.r>.21 || (q.y>148. && b.r>.34)) return 4u;
            return 3u;
        }
        if(q.x<14. && q.y>40.) return 4u;
        if(m.b>.68 && m.g<.30) return 1u;
        if(q.x<151. && q.y>40.) return 4u;
        return 3u;
    }
    if(gr_ellipse(q,vec2(92,42),vec2(27,27)) ||
       gr_ellipse(q,vec2(129,92),vec2(15,15))) return 6u;
    if(m.g>.24) return 5u;
    if(gr_rect(q,vec4(145,0,169,56)) || (q.x<40. && q.y>140.)) return 3u;
    if(m.b>.68) return 1u;
    if(b.b>b.r*1.08 && q.y>75. && q.x<222.) return 0u;
    return b.r>.32 || m.r>.18 ? 4u : 3u;
}
float gr_height(vec3 m){return .38*smoothstep(.3,.87,m.b)+.18*m.r-.22*m.g;}
void gr_bake(uint p,vec2 uv,vec3 base,vec3 m,vec3 l,vec3 r,vec3 u,vec3 d,
             out vec4 enc,out vec4 orm){
    vec2 q=uv*256.;
    uint z=gr_chart(p,q,base,m);
    vec2 bevel=vec2(gr_height(l)-gr_height(r),gr_height(u)-gr_height(d));
    float rim=smoothstep(.04,.41,length(bevel));
    float grain=sin(2.37*q.x+.81*q.y)*cos(1.31*q.y-.76*q.x);
    vec2 slope=vec2(0.);
    float rough=.55,metal=0.,ao=1.;
    if(z==1u){
        slope=.63*bevel+.009*grain;
        rough=.348-.106*m.r+.043*rim;
        metal=.78+.09*m.r;
        ao-=.14*rim*(1.-m.r);
    } else if(z==0u){
        vec2 cell=q*.31;
        cell.x+=.5*mod(floor(cell.y),2.);
        vec2 local=fract(cell)-.5;
        slope=.19*local*(1.-smoothstep(.08,.25,dot(local,local)))+.022*grain;
        rough=.584+.039*grain;
    } else if(z==7u){
        float edge=gr_nails(q);
        vec2 grad=vec2(gr_nails(q+vec2(.5,0))-gr_nails(q-vec2(.5,0)),
                       gr_nails(q+vec2(0,.5))-gr_nails(q-vec2(0,.5)));
        float rimN=1.-smoothstep(.0,.095,edge);
        slope=-1.6*grad*rimN+vec2(.021*sin(q.x*2.83+.68*q.y),.007*grain);
        rough=.362+.046*rimN+.014*grain;
        ao=1.-.09*rimN;
    } else if(z==2u){
        rough=.406+.023*grain;
        slope=.027*vec2(sin(2.1*q.x),grain);
    } else if(z==3u){
        float rib=dot(q,vec2(.62,1.62));
        slope=.096*cos(rib)*vec2(.38,1.);
        rough=.65+.031*grain;ao=.955+.04*sin(rib);
    } else if(z==4u){
        slope=.47*bevel+vec2(.009*grain,.029*sin(q.y*2.51));
        rough=.394+.054*grain;metal=.73;
    } else if(z==6u){
        vec2 rib=cos(q*2.16);
        slope=.16*rib;ao=.77+.09*(rib.x+rib.y);rough=.53;metal=.43;
    } else rough=.31;
    vec3 n=normalize(vec3(slope.x,-slope.y,1.));
    enc=vec4((n*127.+128.)/255.,z==0u?1.:0.);
    float lamp=z==5u ? round(31.*smoothstep(.14,.92,m.g)) : 0.;
    orm=vec4(ao,rough,metal,(float(z)*32.+lamp)/255.);
}
#endif
