#ifndef CAPTAIN_BAKE_GLSL
#define CAPTAIN_BAKE_GLSL
bool ck_box(vec2 q,vec4 b){return all(greaterThanEqual(q,b.xy))&&all(lessThan(q,b.zw));}
uint ck_zone(uint p,vec2 uv,vec4 b,vec3 m){
    if(p==3u)return 7u;
    if(p==2u)return 6u;
    vec2 q=uv*512.;
    if(p==0u){
        q.y*=.5;
        if(ck_box(q,vec4(8,1,81,90)) && b.r>b.g*1.10)return 3u;
        vec2 belt=abs(q-vec2(40.,242.));
        if(belt.x<7. && belt.y<3.8 && belt.x+belt.y<9.4)return 2u;
        if(ck_box(q,vec4(216,152,242,248)) && (m.r>.12 || b.r>.49))return 2u;
        if(ck_box(q,vec4(345,184,374,204)) || ck_box(q,vec4(102,3,143,31)))return 2u;
        if(ck_box(q,vec4(217,61,373,151)) || ck_box(q,vec4(421,10,432,229)) ||
           ck_box(q,vec4(0,238,218,256)) || ck_box(q,vec4(241,185,346,200)))return 1u;
        return 0u;
    }
    // Coordinates expressed on a 512-square grid, two units per source texel.
    if(length((q-vec2(387.,371.))/vec2(54.,23.))<1. || ck_box(q,vec4(448,467,512,512)) ||
       ck_box(q,vec4(346,477,448,512)) || ck_box(q,vec4(460,0,512,55)))return 5u;
    // Grey swept hair and temples around, but never inside, the ear.
    bool ear=length((q-vec2(168.,257.))/vec2(40.,64.))<1.;
    float line=69.+.4*max(0.,268.-q.x);
    if(!ear && (q.y<line || (q.x<228. && q.y<224.) ||
        (q.x<136. && q.y<350.-.16*q.x)))return 4u;
    if(length((q-vec2(q.x<390.?325.:454.,226.))/vec2(32.,13.))<1.)return 5u;
    vec2 brow=(q-vec2(q.x<390.?323.:455.,202.))/vec2(49.,23.);
    if((length(brow)<1. && b.r-b.g<.15 && b.r<.61) ||
       q.y<65.)return 4u;

    if(q.y>417.+.17*q.x && q.x<346.)return 0u;
    return 3u;
}
float ck_y(vec4 b){return dot(b.rgb,vec3(.299,.587,.114));}
void ck_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    uint z=ck_zone(p,uv,b,m);
    vec2 q=uv*512.;
    vec2 grad=vec2(ck_y(l)-ck_y(r),ck_y(u)-ck_y(d));
    float weave=sin(q.x*1.63)*cos(q.y*1.39);
    vec2 slope=.25*grad;float rough=.72,metal=0.;
    float ao=clamp(1.-1.6*(.25*(ck_y(l)+ck_y(r)+ck_y(u)+ck_y(d))-ck_y(b)),.74,1.);
    if(z==0u){
        slope+=.055*vec2(weave,cos(q.x*1.63)*sin(q.y*1.39));rough+=.035*weave;
    }else if(z==1u){
        slope+=.026*vec2(weave,sin(dot(q,vec2(.73,1.9))));rough=.48+.038*weave;
    }else if(z==2u){
        slope.y+=.035*cos(2.32*q.y+.046*q.x);rough=.386-.078*m.r;metal=.79;
    }else if(z==3u){
        slope*=.65;rough=.479+.018*weave;
    }else if(z==4u){
        float x=q.x+.31*q.y+6.*sin(q.y*.034);
        float root=.5+.5*sin(.49*x);
        slope+=vec2(.094,.032)*sin(x*1.69+.55*root);
        ao*=.79+.14*root;
        rough=.76+.065*root;
    }else if(z==5u){slope*=.55;rough=.398;}
    else if(z==6u){slope=vec2(0);ao=1.;rough=.147+.04*(1.-m.r);}
    else{
        slope=.07*grad+.063*vec2(.36,1.)*sin(dot(q,vec2(.87,1.94)));
        rough=.765+.032*weave;
        if(b.a<.5){slope=vec2(0);ao=1.;}
    }
    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,float(32u*z)/255.);
}
#endif
