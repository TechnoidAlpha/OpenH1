#ifndef FLOOD_BAKE_GLSL
#define FLOOD_BAKE_GLSL
// C10 Combat forms. All coordinates in 512-square source texels.
// No specular, change-colour or emission inference from multipurpose RGB.
bool fl_box(vec2 q,vec4 b){return all(greaterThanEqual(q,b.xy))&&all(lessThan(q,b.zw));}
uint fl_zone(uint p,vec2 q,vec3 b){
    bool brown=b.r>b.g*1.14 && b.g>b.b*1.20;
    bool olive=b.g>b.b*1.14 && b.g>=b.r*.955;
    bool pale=b.r>.48 && b.g>.39 && b.b>.26;
    if(p==0u){
        if(fl_box(q,vec4(114,280,137,508)) || fl_box(q,vec4(239,393,282,511))) return 4u;
        if(fl_box(q,vec4(431,42,493,99))) return 3u;
        if(brown && !pale) return 2u;
        if(fl_box(q,vec4(355,233,505,289)) && b.r<.36 && b.b>b.r*.87) return 1u;
        if((
            fl_box(q,vec4(187,144,375,171))) && b.b>b.r+.012 && b.r<.29) return 1u;
        if(b.b>=b.r*.81 && b.g>=b.r*.96 && !pale) return 0u;
        if(pale && (q.y>277. || q.x>311.)) return 3u;
        return 0u;
    }
    if(p==1u){
        if(fl_box(q,vec4(401,226,511,280))) return 4u;
        if(brown || fl_box(q,vec4(94,263,211,355))) return 2u;
        if(q.y>293. || fl_box(q,vec4(392,106,505,222))) return 3u;
        return 0u;
    }
    if(p==2u){
        if(fl_box(q,vec4(133,0,184,200)) || fl_box(q,vec4(184,69,221,176))) return 4u;
        bool textile=q.y<232. && q.x<133. || (q.y>224. && q.x>347.) ||
            (q.y>415. && q.x<300.);
        if(brown && !pale) return 2u;
        if(textile && olive && b.g<.42) return 5u;
        if(fl_box(q,vec4(299,409,367,511))) return 6u;
        if(pale && (textile || q.x>203. && q.y<217.)) return 3u;
        return 0u;
    }
    if(q.y>410. && olive && b.g<.36) return 5u;
    if(q.y>463. && q.x<248. && pale) return 6u;
    if((b.r>1.30*b.g && b.r>.15) || (brown && !pale)) return 2u;
    if(q.x>366. && q.y>215.) return 3u;
    return 0u;
}
float fl_value(vec4 b,vec4 c){
    // Do not derive normal discontinuities from the transparent side of a torn edge.
    return dot(b.a>.5 ? b.rgb:c.rgb,vec3(.299,.587,.114));
}
void fl_bake(uint p,vec2 uv,vec4 b,vec3 multi,vec4 l,vec4 r,vec4 u,vec4 d,
             out vec4 enc,out vec4 orm){
    vec2 q=uv*512.;
    uint z=fl_zone(p,q,b.rgb);
    float grit=sin(dot(q,vec2(1.53,.73)))*cos(dot(q,vec2(.25,2.3)));
    vec2 grad=vec2(fl_value(l,b)-fl_value(r,b),fl_value(u,b)-fl_value(d,b));
    vec2 slope=.19*grad;
    float rough=.648+.047*grit,metal=0.,ao=1.-.11*smoothstep(.04,.35,length(grad));
    if(z==1u){
        slope=.40*grad;metal=.265;rough=.642+.035*grit;
    } else if(z==2u || z==4u){
        float phase=(z==2u ? q.x+.46*q.y+.91*sin(q.y*.27) : 1.67*q.x);
        slope+=.057*cos(phase)*vec2(1.,.3);
        rough=(z==2u?.315:.368)+.027*grit;
    } else if(z==3u){
        slope=.27*grad+.009*grit;
        rough=.402+.028*grit;
    } else if(z==5u){
        slope+=.037*cos(2.6*q);rough=.727+.049*grit;
    } else if(z==6u){
        rough=.44+.044*grit;
    } else {
        slope+=.025*vec2(grit,sin(q.x*.37+1.77*q.y));
    }
    if(b.a<.5){slope=vec2(0);ao=1.;metal=0.;rough=.64;z=7u;}
    // Bake a perturbed cellular slope only into living tissue. The point
    // tag keeps dry scrap, horn, fabric and cutout texels out of the lobe.
    if (z>=2u && z<=4u){
        vec2 v=q*.185+.135*sin(q.yx*.36);
        vec2 cell=fract(v)-.5;
        float w=1.-smoothstep(.04,.248,dot(cell,cell));
        slope+=.17*w*cell;
        rough=clamp(.78*rough+.024-.026*w,.24,.378);
    }
    enc=vec4((normalize(vec3(slope.x,-slope.y,1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,float(z*32u)/255.);
}
#endif
