#ifndef ob8_BAKE
#define ob8_BAKE
uvec3 ob8_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<6u) return uvec3(p-2u,512u,2u);
    if(p<10u) return uvec3(p-6u,512u,2u);
    if(p<18u) return uvec3(p-10u,512u,4u);
    return uvec3(0,1024,1);
}

float ob8_noise(vec2 q){
    uvec2 t=uvec2(floor(q));
    uint x=t.x*1103515245u+t.y*1597334677u;
    x=(x^(x>>16u))*2246822519u;
    return float((x^(x>>13u))&65535u)/32767.5-1.;
}
float ob8_y(vec4 b){return dot(b.rgb,vec3(.25,.625,.125));}
void ob8_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*float(ob8_layout(p).y);
    float grain=ob8_noise(q),tone=ob8_y(b);
    vec2 grad=vec2(ob8_y(l)-ob8_y(r),ob8_y(u)-ob8_y(d));
    float peak=tone-ob8_y(.25*(l+r+u+d));
    float ao=1.-.13*smoothstep(.03,.24,-peak);
    float rough=.5,metal=0.,mask=0.;
    vec2 slope=.23*grad;
    uint z=0u;
    vec2 st=uv*256.;
    float rub=smoothstep(.024,.12,peak);
    if(p==0u){
        // Keep the source eye sockets a color/roughness variation. No cavity extrusion.
        z=tone<.23?1u:0u;
        slope=.095*grad+.027*vec2(grain,ob8_noise(q+61.));
        rough=z==1u?.742:.62+.033*grain-.075*m.r-.025*rub;
        ao=1.;
    }else if(p<=4u){
        z=p==2u?2u:p==3u?4u:3u;
        mask=p==4u?m.b:0.;
        float turn=sin(q.x*2.34+.057*q.y+.32*grain);
        slope=.061*grad+vec2(.082,.012)*turn;
        metal=p==2u?.89:p==3u?.85:.62;
        rough=(p==1u?.418:p==2u?.33:p==3u?.28:.369)+.024*grain-.051*m.r;
    }else if(p==7u || p==9u || p==11u || p==14u || p==17u){
        z=6u;mask=p==7u?0.:m.g;
        slope=vec2(0.);ao=1.;rough=.675;
    }else if(p>=12u){
        bool strap=p==13u || p==16u;
        z=5u;
        vec2 a=strap?vec2(.96,.28):vec2(.77,.638),b2=vec2(-a.y,a.x);
        vec2 thread=vec2(dot(q,a),dot(q,b2));
        vec2 weave=sin(vec2(2.11,2.44)*thread+.47*cos(thread.yx));
        slope=.12*grad+.065*(a*weave.x+b2*weave.y);
        rough=(strap?.653:.723)-.058*m.r+.02*grain;
    }else{
        bool isRound=p==10u && st.x>92. && st.y>106. && st.y<224. && b.r-b.b>.052;
        bool latch=p==5u && tone>.37 && abs(b.r-b.b)<.1;
        bool cover=p==10u && st.x>70. && st.y<88. && abs(b.r-b.b)<.11;
        z=isRound?2u:latch||cover?4u:p==6u?7u:1u;
        metal=isRound?.86:latch||cover?.61:0.;
        rough=(isRound?.31:latch||cover?.382:p==6u?.548:.487)-.058*m.r+.027*grain-.036*rub;
        slope=.17*grad+vec2(.026,.047)*sin(2.16*q.y+.07*q.x+.25*grain);
    }

    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
