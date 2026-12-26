#ifndef SPIRIT_BAKE_GLSL
#define SPIRIT_BAKE_GLSL
// 0 troop bay, 1 carapace, 2 moving tracks, 3 dark seals, 4 trim,
// 5 optics, 6 intake. Both draws address the same raw UNORM chart.
bool sp_box(vec2 q,vec4 b){return all(greaterThanEqual(q,b.xy)) && all(lessThan(q,b.zw));}
uint sp_chart(vec2 q,vec3 m){
    if(m.g>.12) return 5u;
    if(sp_box(q,vec4(287,333,474,407))) return 2u;
    if(sp_box(q,vec4(287,407,474,417)) || sp_box(q,vec4(345,416,377,453))) return 3u;
    if(sp_box(q,vec4(393,233,421,280)) || sp_box(q,vec4(448,301,477,332)) ||
       sp_box(q,vec4(124,199,168,218)) || sp_box(q,vec4(276,199,319,218))) return 6u;
    if(sp_box(q,vec4(288,420,474,508)) || sp_box(q,vec4(4,200,378,314)) ||
       sp_box(q,vec4(4,125,73,200)) || m.b>.54) return 1u;
    if(sp_box(q,vec4(426,2,511,126)) || sp_box(q,vec4(4,42,163,123)) || sp_box(q,vec4(4,316,114,453)) ||
       sp_box(q,vec4(383,177,510,330)) || sp_box(q,vec4(58,453,146,511))) return 0u;
    if(sp_box(q,vec4(73,144,154,199)) && m.r<.24) return 3u;
    return 4u;
}
float sp_height(vec3 m){return .36*smoothstep(.04,.52,m.r)+.15*m.b-.30*m.g;}
void sp_bake(uint profile,vec2 uv,vec3 base,vec3 m,vec3 l,vec3 r,vec3 u,vec3 d,
             out vec4 enc,out vec4 orm){
    vec2 q=uv*512.;
    uint z=sp_chart(q,m);
    float grain=cos(q.x*2.76+.25*q.y)*sin(q.y*1.86+.41*q.x);
    vec2 bevel=vec2(sp_height(l)-sp_height(r),sp_height(u)-sp_height(d));
    float edge=smoothstep(.04,.38,length(bevel));
    float ink=1.-smoothstep(.07,.24,dot(base,vec3(.299,.587,.114)));
    vec2 slope=.47*bevel;
    float rough=.42,metal=.57,ao=1.;
    if(z==1u){
        rough=.365-.106*m.r+.049*edge+.014*grain;
        metal=.73+.13*m.r;
        slope+=vec2(.008*grain,-.008*grain);
        ao-=.16*edge*ink;
    } else if(z==2u){
        float phase=(q.y-334.)*.916;
        slope+=vec2(.011*grain,.214*cos(phase));
        rough=.478+.052*sin(phase)+.026*grain;
        metal=.62;ao=.88+.10*sin(phase);
    } else if(z==0u){
        rough=.59+.06*grain;metal=.27;
        ao=.98-.16*ink; slope+=.018*grain;
    } else if(z==3u){
        rough=.69+.03*grain;metal=0.;ao=.84;
    } else if(z==4u){
        rough=.449-.105*m.r+.019*grain;metal=.69;
        slope+=vec2(.009*grain,.015*cos(q.y*2.65));
    } else if(z==5u){
        rough=.225;metal=0.;slope*=.25;
    } else {
        float phase=q.x*1.44;
        rough=.514+.025*grain;metal=.5;ao=.79+.16*sin(phase);
        slope.x+=.18*cos(phase);
    }
    vec3 n=normalize(vec3(slope.x,-slope.y,1.));
    enc=vec4((n*127.+128.)/255.,0.);
    float lamp=z==5u ? round(31.*smoothstep(.08,.97,m.g)) : 0.;
    orm=vec4(ao,rough,metal,(float(z)*32.+lamp)/255.);
}
#endif
