#ifndef lm8_BAKE
#define lm8_BAKE
uvec3 lm8_layout(uint p){
    if(p<4u) return uvec3(p-0u,1024u,2u);
    if(p<8u) return uvec3(p-4u,512u,2u);
    if(p<12u) return uvec3(p-8u,512u,2u);
    if(p<16u) return uvec3(p-12u,512u,2u);
    return uvec3(0,1024,1);
}

float lm8_noise(vec2 q){
    uvec2 t=uvec2(floor(q));
    uint x=t.x*1103515245u+t.y*1597334677u;
    x=(x^(x>>16u))*2246822519u;
    return float((x^(x>>13u))&65535u)/32767.5-1.;
}
float lm8_y(vec4 b){return dot(b.rgb,vec3(.25,.625,.125));}
void lm8_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*float(lm8_layout(p).y);
    float grain=lm8_noise(q),tone=lm8_y(b);
    vec2 grad=vec2(lm8_y(l)-lm8_y(r),lm8_y(u)-lm8_y(d));
    float peak=tone-lm8_y(.25*(l+r+u+d));
    float ao=1.-.13*smoothstep(.03,.24,-peak);
    float rough=.5,metal=0.,mask=0.;
    vec2 slope=.23*grad;
    uint z=0u;
    float rub=smoothstep(.021,.13,peak);
    float pit=smoothstep(.033,.20,-peak);
    bool lock=p==4u || p==6u;
    bool live=p<=2u || lock || p==10u;
    if(live && m.g>.026){
        z=m.b>.28?3u:6u;
        mask=m.g;
    }else if(p<=1u){
        bool bare=p==1u && abs(b.r-b.b)<.032 && tone>.22 && tone<.708;
        z=tone<.156?2u:bare?1u:0u;
    }else if(p==2u)z=tone<.077?7u:2u;
    else if(p==3u){z=0u;mask=m.b;}
    else if(lock)z=tone<.168?7u:1u;
    else if(p==5u)z=tone<.066?7u:1u;
    else if(p==7u || p==15u)z=tone<.084?7u:0u;
    else if(p>=12u)z=tone<.071?7u:5u;
    else z=tone<.065?7u:4u;
    if(z==3u || z==6u){
        slope=vec2(0);ao=1.;rough=lock?.26:.331;
    }else if(z==0u){
        float eroded=p==7u?1.:0.;
        slope=(.18+.11*eroded)*grad+(.021+.034*eroded)*vec2(grain,lm8_noise(q+17.));
        rough=(p==15u?.509:.476)+.079*eroded-.065*m.r+.023*grain-.027*rub;
    }else if(z==1u || z==4u || z==5u){
        bool along=p==9u || p==12u;
        vec2 axis=along?vec2(1.,.041):vec2(.037,1.);
        float grainline=sin(dot(q,axis)*2.27+grain*.32);
        slope=.184*grad+axis*(.058*grainline+.021*grain);
        metal=z==5u?.76:z==1u?.44:.58;
        rough=(z==5u?.403:z==1u?.461:p==9u?.348:.427)-.066*m.r+.02*grain+.035*pit-.027*rub;
    }else{
        slope=.14*grad+.026*vec2(grain,lm8_noise(q+47.));
        rough=(z==7u?.67:.58)-.059*m.r+.026*grain;
    }

    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
