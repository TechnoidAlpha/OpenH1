#ifndef fh7_BAKE
#define fh7_BAKE
uvec3 fh7_layout(uint p){
    if(p<2u) return uvec3(p-0u,2048u,1u);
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
    float modulate=1.;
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
        float rim=smoothstep(.045,.26,length(grad));
        slope+=.19*grad*rim;
        modulate=1.+.038*grain+.11*wear-.055*rim*(1.-wear);
    }else{
        // Separate high-pressure palm pads and finger ridges from the flexible backing.
        vec2 st=uv*512.;
        bool finger=st.x<84. && st.y>257.;
        bool palm=st.x>=84. && st.x<175. && st.y>265.;
        z=tone<.043?7u:finger?5u:palm?6u:4u;
        // Hexagonal knit with diagonal strands. Keep palm and finger rubber independent.
        vec2 tile=vec2(1.73205,1.);
        vec2 a=mod(q/13.,tile)-.5*tile;
        vec2 bcell=mod(q/13.+.5*tile,tile)-.5*tile;
        vec2 f=dot(a,a)<dot(bcell,bcell)?a:bcell;
        vec2 axis=dot(abs(f),vec2(.866,.5))>abs(f.y)?vec2(.866,.5):vec2(0.,1.);
        float ridge=dot(abs(f),axis);
        float seam=smoothstep(.35,.495,ridge);
        vec2 threads=sin(vec2(dot(q,vec2(1.28,1.18)),dot(q,vec2(-1.12,1.37))));
        vec2 bead=fract((q+1.25*threads)/7.)-.5;
        float bump=exp(-dot(bead,bead)*10.);
        float rib=sin(.68*q.y+.12*q.x);
        if(z==4u){
            slope+=.095*threads+.15*seam*sign(f)*axis;
            modulate=1.07-.26*seam+.09*threads.x*threads.y;
            rough=.684+.04*grain+.044*seam;
        }else if(z==5u||z==6u){
            slope+=.71*bump*bead+.032*threads;
            if(z==5u)slope+=vec2(.02,.104)*rib;
            modulate=.93+.21*bump+.037*grain+(z==5u?.056*rib:0.);
            rough=.703-.094*bump+.034*grain;
        }else{
            slope+=.036*threads;
            modulate=.96+.048*grain;
            rough=.764;
        }
    }
    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,(modulate-.25)/1.5);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
