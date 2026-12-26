#ifndef sp8_BAKE
#define sp8_BAKE
uvec3 sp8_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<6u) return uvec3(p-2u,512u,2u);
    if(p<10u) return uvec3(p-6u,256u,2u);
    return uvec3(0,1024,1);
}

float sp8_noise(vec2 q){
    uvec2 t=uvec2(floor(q));
    uint x=t.x*1103515245u+t.y*1597334677u;
    x=(x^(x>>16u))*2246822519u;
    return float((x^(x>>13u))&65535u)/32767.5-1.;
}
float sp8_y(vec4 b){return dot(b.rgb,vec3(.25,.625,.125));}
void sp8_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*float(sp8_layout(p).y);
    float grain=sp8_noise(q),tone=sp8_y(b);
    vec2 grad=vec2(sp8_y(l)-sp8_y(r),sp8_y(u)-sp8_y(d));
    float peak=tone-sp8_y(.25*(l+r+u+d));
    float ao=1.-.13*smoothstep(.03,.24,-peak);
    float rough=.5,metal=0.,mask=0.;
    vec2 slope=.23*grad;
    uint z=0u;
    vec2 st=uv*512.;
    bool tankWeave=(st.x<163. && st.y>217. && st.y<297.) ||
                   (st.y>293. && st.y<435. && st.x>277. && st.x<355.);
    bool hazard=st.x>164. && st.x<220. && st.y>299. && st.y<334.;
    bool jaw=st.x>342. && st.y>145. && st.y<256. && (b.r>b.g+.14 || tone>.53);
    bool contact=b.r>b.b+.23 && b.g>b.b+.16 && st.y<147.;
    bool led=b.g>max(b.r,b.b)+.15;
    if(p==0u){
        z=hazard||jaw?3u:tankWeave?1u:0u;
    }else if(p==1u)z=tankWeave?1u:2u;
    else if(p==6u)z=3u;
    else if(p==7u)z=st.x>227.?1u:2u;
    else if(p==8u)z=contact?7u:6u;
    else if(p==3u)z=1u;
    else z=led||p==5u?5u:4u;
    float rub=smoothstep(.04,.19,peak);
    mask=m.g;
    if(z==0u){
        float brush=sin(2.25*q.y+.056*q.x+.43*grain);
        slope=.15*grad+.062*vec2(.034,1.)*brush;
        metal=.51;rough=.426-.072*m.r-.046*rub+.024*grain;
    }else if(z==1u){
        vec2 warp=vec2(.78,.626),weft=vec2(-.626,.78);
        slope=.09*grad+.058*(warp*sin(2.07*dot(q,warp))+weft*sin(2.46*dot(q,weft)));
        rough=.684-.064*rub+.029*grain;
    }else if(z==2u){
        slope=.115*grad+.032*vec2(grain,sp8_noise(q+19.));
        rough=.464-.081*m.r-.057*rub+.022*grain;
    }else if(z==3u){
        slope=vec2(0);rough=.618;ao=1.;
        if(p==6u)mask=0.;
    }else if(z==4u){
        // Compress the painted bright rim. The shader supplies the moving highlight.
        slope=.068*grad+.027*vec2(grain,sp8_noise(q+37.));
        metal=p==4u?.65:.46;rough=(p==4u?.343:.413)-.06*m.r+.023*grain;
    }else if(z==5u){
        slope=.037*grad;rough=.26+.02*grain;ao=1.;
    }else if(z==6u){
        slope=.29*grad+.014*vec2(grain,sp8_noise(q+5.));
        rough=led?.31:.445-.074*m.r+.022*grain;
    }else{
        metal=.84;rough=.292+.023*grain;
        slope=.084*grad+vec2(.028,0.)*sin(2.21*q.x);
    }

    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
