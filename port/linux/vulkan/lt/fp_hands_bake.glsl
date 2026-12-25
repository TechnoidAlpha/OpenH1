#ifndef fh7_BAKE
#define fh7_BAKE
uvec3 fh7_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    return uvec3(0,1024,1);
}

float fh7_noise(vec2 q){
    uvec2 t=uvec2(floor(q));
    uint x=t.x*1103515245u+t.y*1597334677u;
    x=(x^(x>>16u))*2246822519u;
    return float((x^(x>>13u))&65535u)/32767.5-1.;
}
float fh7_y(vec4 b){return dot(b.rgb,vec3(.25,.625,.125));}
void fh7_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*float(fh7_layout(p).y);
    float grain=fh7_noise(q),tone=fh7_y(b);
    vec2 grad=vec2(fh7_y(l)-fh7_y(r),fh7_y(u)-fh7_y(d));
    float peak=tone-fh7_y(.25*(l+r+u+d));
    float ao=1.-.13*smoothstep(.03,.24,-peak);
    float rough=.5,metal=0.,mask=0.;
    vec2 slope=.23*grad;
    uint z=0u;
    if(p==0u){
        // The blue CC mask is shared with the liner draw. Use it only on intact plate paint.
        float stress=smoothstep(.04,.17,peak)*(.88+.25*grain);
        float wear=stress*smoothstep(.29,.55,tone);
        z=m.b<.12?3u:wear>.90?2u:wear>.68?1u:0u;
        if(z==0u) mask=m.b;
        metal=z==2u?.84:0.;
        float flake=smoothstep(.74,.99,grain);
        rough=z==3u?.59:z==2u?.327:z==1u?.47:.398-.065*m.r-.023*flake;
        slope+=vec2(grain,fh7_noise(q+118.))*(.023+.019*flake);
    }else{
        // Separate high-pressure palm pads and finger ridges from the flexible backing.
        vec2 st=uv*512.;
        bool finger=st.x<84. && st.y>257.;
        bool palm=st.x>=84. && st.x<175. && st.y>265.;
        z=tone<.043?7u:finger?5u:palm?6u:4u;
        vec2 warp=vec2(.81,.59),weft=vec2(-.59,.81);
        vec2 weave=warp*sin(2.18*dot(q,warp))+weft*sin(2.31*dot(q,weft));
        slope+=z==5u?vec2(.024,.112)*sin(1.14*q.y+.16*q.x):.052*weave;
        float rub=smoothstep(.06,.25,tone);
        rough=(z==7u?.74:z==6u?.63:z==5u?.665:.705)-.084*rub+.018*grain;
    }

    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
