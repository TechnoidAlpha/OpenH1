#ifndef FORERUNNER_BAKE_GLSL
#define FORERUNNER_BAKE_GLSL
float fr_lum(vec4 c){return dot(c.rgb,vec3(.299,.587,.114));}
void fr_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,
             out vec4 enc,out vec4 orm)
{
    vec2 q=uv*512.;
    float y=fr_lum(b),avg=.25*(fr_lum(l)+fr_lum(r)+fr_lum(u)+fr_lum(d));
    vec2 slope=vec2(fr_lum(l)-fr_lum(r),fr_lum(u)-fr_lum(d));
    float cut=max(avg-y,0.);
    float ao=clamp(1.-2.4*cut,.55,1.);
    float lamp=0.;
    bool blue=b.b>max(b.g,b.r)+.058;
    uint z=0u;
    if(p==0u){
        bool lens=distance((q-vec2(342.,108.))/vec2(34.,35.),vec2(0.))<1. ||
                  distance(q,vec2(427.,107.))<23.;
        bool slot=q.x>307. && q.x<417. && ((q.y>311.&&q.y<350.)||(q.y>374.&&q.y<410.));
        if(lens && m.g>.06)z=4u;
        else if(slot && m.g>.31)z=5u;
        else if(blue || (m.g>.20 && q.y>240.))z=3u;
        else if(y<.175 || cut>.067)z=1u;
        else if(m.r<.20 || y<.27)z=2u;
    }else{
        if(m.g>.08){
            if(q.x>472. && q.y<145.)z=6u;
            else if(b.g>max(b.b,b.r)*1.1)z=7u;
            else z=5u;
        }
        else if(blue && b.b>.12)z=3u;
        else if(y<.097 || cut>.056)z=1u;
        else if(y<.255 || m.r<.115)z=2u;
    }
    float grain=.62*sin(q.y*2.77+1.34*sin(.064*q.x)+.29*sin(.73*q.y))+
                .38*sin(q.y*1.81+.39*cos(.155*q.x));
    float rough,metal;
    if(z>=4u){
        lamp=max(1./31.,smoothstep(.055,.99,m.g));
        if(z==4u)lamp=max(1./31.,lamp*(.13+.87*smoothstep(.12,.84,b.g)));
        slope*=.085;rough=z==4u?.184:.246;metal=0.;
    }else if(z==1u){
        slope*=.61;rough=.59-.09*m.r;metal=.28;ao*=.79;
    }else{
        slope*=p==0u?.33:.42;
        slope+=vec2(.003*cos(q.x*.28),.026*grain);
        rough=(z==0u?.405:z==2u?.513:.377)-.097*m.r+.021*grain;
        metal=z==0u?.87:z==2u?.68:.76;
    }
    if(p==0u && z<4u){
        vec2 delta=(q-vec2(342.,108.))/vec2(34.,35.);
        vec2 small=(q-vec2(427.,107.))/23.;
        if(dot(small,small)<dot(delta,delta))delta=small;
        float radial=length(delta);
        float bezel=1.-smoothstep(.055,.22,abs(radial-1.08));
        vec2 axis=delta/max(.01,radial);
        slope+=.134*bezel*axis*sin((radial-1.08)*22.);
        if(z==1u){
            ao*=.79;
            rough=.613-.044*m.r;
        }else{
            slope+=vec2(.003,.017)*grain;
            rough=mix(rough,.279+.017*grain,bezel);
        }
    }
    enc=vec4((normalize(vec3(clamp(slope,-.62,.62)*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(32u*z)+round(lamp*31.))/255.);
}
#endif
