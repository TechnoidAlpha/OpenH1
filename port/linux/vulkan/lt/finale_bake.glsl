#ifndef fn9_BAKE
#define fn9_BAKE
uvec3 fn9_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<4u) return uvec3(p-2u,512u,1u);
    if(p<8u) return uvec3(p-4u,512u,2u);
    if(p<16u) return uvec3(p-8u,256u,4u);
    return uvec3(0,1024,1);
}

float fn9_noise(vec2 q){
    uvec2 t=uvec2(floor(q));
    uint x=t.x*1103515245u+t.y*1597334677u;
    x=(x^(x>>16u))*2246822519u;
    return float((x^(x>>13u))&65535u)/32767.5-1.;
}
float fn9_y(vec4 b){return dot(b.rgb,vec3(.25,.625,.125));}
void fn9_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*float(fn9_layout(p).y);
    float grain=fn9_noise(q),tone=fn9_y(b);
    vec2 grad=vec2(fn9_y(l)-fn9_y(r),fn9_y(u)-fn9_y(d));
    float peak=tone-fn9_y(.25*(l+r+u+d));
    float ao=1.-.13*smoothstep(.03,.24,-peak);
    float rough=.5,metal=0.,mask=0.;
    vec2 slope=.23*grad;
    uint z=0u;
    float wear=smoothstep(.026,.176,peak);
    // Each ring multi has a different nonzero green floor. Keep unlit plating under it.
    bool indicator=p==0u ? m.g>.325 : p==1u ? m.g>.59 :
        (p==7u || p==8u || p==10u || p==12u) && m.g>.035;
    if(indicator || p==5u){
        z=p==7u || p==8u?7u:4u;
        mask=m.g;
    }else if(p<=1u)z=m.r>.535?1u:0u;
    else if(p==2u)z=(uv.y<.033 || uv.y>.961 || uv.x<.022 || uv.x>.976)?1u:3u;
    else if(p==3u)z=6u;
    else if(p==4u)z=uv.x<.074 || uv.x>.813?1u:2u;
    else if(p==6u)z=tone<.173?5u:6u;
    else if(p==7u)z=tone<.051?5u:0u;
    else if(p==8u || p==9u || p==13u)z=2u;
    else if(p==10u)z=(uv.x>.627 && uv.y>.615)?2u:tone<.057?5u:0u;
    else if(p==11u)z=uv.x<.14 && b.g-b.b>.17?1u:2u;
    else z=tone<.086?5u:0u;
    if(z==4u || z==7u){
        slope=vec2(0.);rough=z==7u?.226:.318;ao=1.;
    }else if(z==6u && p==3u){
        // Panorama. Keep the original narrow landscape strip free of artificial relief.
        slope=vec2(0.);rough=.74-.12*m.r;ao=1.;
    }else if(z==0u || z==1u || z==6u){
        float brushing=sin(2.25*q.y+.037*q.x+.21*grain);
        float scale=p<=1u?.35:1.;
        slope=scale*(.137*grad+vec2(.017*grain,.046*brushing));
        metal=z==1u?.72:z==6u?.47:.32;
        rough=(z==1u?.386:z==6u?.334:.486)+.024*grain-.057*m.r-.035*wear;
        if(p<=1u)rough+=.084;
    }else if(z==3u){
        slope=.015*vec2(grain,fn9_noise(q+39.));rough=.746+.02*grain;ao=1.;
    }else if(p==13u){
        slope=.39*grad+.016*vec2(grain,fn9_noise(q+26.));
        rough=.41+.034*grain-.057*wear;
        if(b.a<.5){slope=vec2(0);ao=1.;}
    }else{
        slope=.117*grad+.042*vec2(grain,fn9_noise(q+17.));
        if(p==4u)slope.y+=.071*sin(q.y*1.64+.08*grain);
        rough=(z==5u?.698:p==4u?.671:.56)+.022*grain-.051*m.r;
    }

    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
