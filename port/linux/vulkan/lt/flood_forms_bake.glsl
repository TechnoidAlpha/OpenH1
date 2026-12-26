#ifndef FLOOD_FORMS_BAKE_GLSL
#define FLOOD_FORMS_BAKE_GLSL
bool ff_box(vec2 q,vec4 box){
    return all(greaterThanEqual(q,box.xy)) && all(lessThan(q,box.zw));
}
uint ff_zone(uint p,vec2 uv,vec4 base,vec3 m){
    if(base.a<.5)return 7u;
    vec2 q=uv*512.;
    float y=dot(base.rgb,vec3(.299,.587,.114));
    if(p==0u){
        // Carrier. Preserve the narrow rib, hoof tip and dark cap as hard surfaces.
        if(ff_box(q,vec4(142,222,196,512)) || (q.x<146. && q.y>=486.) ||
           (q.x<120. && q.y<234.))return 6u;
        if(q.x>=196.){
            if(distance((q-vec2(352,157))/vec2(36,32),vec2(0.))<1.)return 1u;
            if(m.g>.075 || (y>.53 && m.g>.012))return 1u;
            if(y<.30 && q.y<412.)return 2u;
        }else if(q.y>=235. && q.y<480. && base.r>1.14*base.g)return 2u;
        return 0u;
    }
    if(p==1u){
        // Keyes. Guard intact and punched head sheets, the ribbed collar,
        // the bony protrusions and the mouth before any pale-mass test.
        if(ff_box(q,vec4(256,378,512,411)) || ff_box(q,vec4(233,309,325,374)) ||
           ff_box(q,vec4(351,318,400,359)) || ff_box(q,vec4(168,193,238,255)))return 6u;
        if(q.y>=250. && q.x>=322. && q.y<385.)return 5u;
        if(q.y<250. || (q.x<180. && q.y<455.)){
            if(m.g>.058 && y>.245)return 4u;
            if(base.r>1.22*base.g && y<.36)return 2u;
            return 0u;
        }
        return 5u;
    }
    if(p==2u){
        // Infection chart wraps in U. Pointed ends of the three leg strips
        // have a distinct horn response. Keep the entire leg group out of SSS.
        if(q.y>=386.){
            bool tip=q.x>(q.y<425.?346.:q.y<467.?350.:431.);
            return q.x>=139. && tip ? 6u : 5u;
        }
        if(m.g>.11 || (y>.54 && m.g>.018))return 3u;
        return 0u;
    }
    // Thin tentacle cards have no volume. Keep their red filaments separate.
    return base.r>1.45*base.g ? 5u : 6u;
}
float ff_value(vec4 b,vec4 center){
    return dot(b.a>=.5?b.rgb:center.rgb,vec3(.299,.587,.114));
}
void ff_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,
             out vec4 enc,out vec4 orm){
    uint z=ff_zone(p,uv,b,m);
    vec2 q=uv*(p<2u?512.:256.);
    float y=ff_value(b,b),L=ff_value(l,b),R=ff_value(r,b),U=ff_value(u,b),D=ff_value(d,b);
    vec2 grad=vec2(L-R,U-D);
    float ao=clamp(1.-2.1*(.25*(L+R+U+D)-y),.65,1.);
    float grit=sin(.91*q.x+.33*q.y)*cos(1.35*q.y-.21*q.x);
    float fiber=cos(q.x*.47+q.y*1.16+sin(.17*q.x));
    vec2 slope=.25*grad+.015*vec2(grit,fiber);
    float rough=.55+.049*grit;
    if(z==1u || z==3u){
        slope=.34*grad+.008*vec2(grit,fiber);
        rough=(z==1u?.345:.335)-.063*m.g+.014*grit;
    }else if(z==2u){
        slope=.39*grad+.042*vec2(.3,1.)*fiber;rough=.352+.025*grit;
    }else if(z==4u){
        slope=.29*grad+.012*vec2(grit,fiber);rough=.413-.094*m.g+.017*grit;
    }else if(z==5u){
        slope=.29*grad+.029*vec2(.24,1.)*fiber;rough=(p==3u?.338:.528)+.037*grit;
    }else if(z==6u){
        slope=.23*grad;rough=(p==3u?.36:.415)+.022*grit;
    }else if(z==7u){slope=vec2(0);rough=.65;ao=1.;}
    // Bake a perturbed cellular slope only into living tissue. The point
    // tag keeps dry scrap, horn, fabric and cutout texels out of the lobe.
    if (z>=1u && z<=4u){
        vec2 v=q*.185+.135*sin(q.yx*.36);
        vec2 cell=fract(v)-.5;
        float w=1.-smoothstep(.04,.248,dot(cell,cell));
        slope+=.17*w*cell;
        rough=clamp(.78*rough+.024-.026*w,.24,.378);
    }
    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,0.,float(z*32u)/255.);
}
#endif
