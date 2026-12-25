#ifndef sh9_BAKE
#define sh9_BAKE
uvec3 sh9_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<4u) return uvec3(p-2u,512u,1u);
    if(p<6u) return uvec3(p-4u,256u,1u);
    return uvec3(0,1024,1);
}

float sh9_noise(vec2 q){
    uvec2 t=uvec2(floor(q));
    uint x=t.x*1103515245u+t.y*1597334677u;
    x=(x^(x>>16u))*2246822519u;
    return float((x^(x>>13u))&65535u)/32767.5-1.;
}
float sh9_y(vec4 b){return dot(b.rgb,vec3(.25,.625,.125));}
void sh9_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*float(sh9_layout(p).y);
    float grain=sh9_noise(q),tone=sh9_y(b);
    vec2 grad=vec2(sh9_y(l)-sh9_y(r),sh9_y(u)-sh9_y(d));
    float peak=tone-sh9_y(.25*(l+r+u+d));
    float ao=1.-.13*smoothstep(.03,.24,-peak);
    float rough=.5,metal=0.,mask=0.;
    vec2 slope=.23*grad;
    uint z=0u;
    float rub=smoothstep(.03,.15,peak);
    if(p==4u)z=5u;
    else if(p<4u && m.g>.04){z=4u;mask=m.g;}
    else if(p<=1u){
        bool rail=(p==1u && uv.y>.90) || (tone>.33 && b.b-b.r<.038 && m.r>.55);
        z=tone<.145?3u:rail?1u:m.r<.18?7u:0u;
    }else if(p==5u)z=tone<.17?2u:m.r>.5?1u:7u;
    else z=tone<.137?2u:p==3u?6u:1u;
    if(z==0u){
        slope=.138*grad+.021*vec2(grain,sh9_noise(q+36.));
        rough=.332-.068*m.r+.019*grain-.034*rub;
        metal=.42;
    }else if(z==1u || z==7u){
        vec2 axis=p==5u?vec2(1.,.03):vec2(.05,1.);
        slope=.14*grad+.071*axis*sin(2.18*dot(q,axis)+.27*grain);
        metal=z==1u?.72:.46;
        rough=(z==1u?.391:.451)-.079*m.r+.022*grain-.03*rub;
    }else if(z==4u || z==5u){
        ao=1.;slope=vec2(0);rough=z==4u?.223:.56;
    }else{
        slope=.11*grad+.034*vec2(grain,sh9_noise(q+27.));
        rough=(z==3u?.68:z==6u?.545:.617)+.024*grain-.038*m.r;
    }

    if(p==2u){
        // Lamp glass follows the three separate green masks in the 256-square
        // control map. Preserve the existing source mask and radiance.
        vec2 st=uv*256.;
        float cx=st.x<99.5?72.:st.x<157.?127.:187.;
        float radius=length(st-vec2(cx,233.));
        if(z==4u){
            // The Near mesh supplies curvature. Keep the interface smooth.
            rough=.145+.08*smoothstep(10.,14.,radius);
        }else if(radius<17.){
            float gasket=1.-smoothstep(.46,1.16,abs(radius-14.45));
            float chamfer=1.-smoothstep(.24,.82,abs(radius-15.95));
            slope*=.22;
            rough=mix(.325,.66,gasket)-.057*chamfer;
            ao*=1.-.48*gasket;
            z=gasket>.5?2u:1u;
        }else if(z==1u){
            // Isotropic satin enamel between rolled borders.
            float border=1.-smoothstep(.4,1.5,abs(abs(st.y-78.)-19.));
            border*=smoothstep(33.,48.,st.x)*(1.-smoothstep(206.,222.,st.x));
            slope=.095*grad+.018*vec2(grain,sh9_noise(q+31.));
            rough=.425-.064*m.r+.024*grain-.081*border;
        }
    }

    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
