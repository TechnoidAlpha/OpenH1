#ifndef LIFEPOD_BAKE_GLSL
#define LIFEPOD_BAKE_GLSL
float lp6_y(vec4 c){return dot(c.rgb,vec3(.299,.587,.114));}
void lp6_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*512.;
    float y=lp6_y(b);
    bool heat=(q.y>114. && q.y<292. && q.x<303. && q.y>101.+.46*q.x);
    bool soot=(p==2u || p==3u) && ((heat && (y<.275 || b.r>1.23*b.g)) ||
              (q.x>36. && q.x<273. && q.y>101. && q.y<218. && y<.309 && m.r<.24));
    uint z=0u;
    if(p==5u)z=5u;
    else if(p!=6u && m.g>.27)z=7u;
    else if(p==6u)z=6u;
    else if(p==4u)z=4u;
    else if(soot)z=3u;
    else if(m.b>.35)z=2u;
    else if(y<.20 || (heat && y<.31))z=1u;
    float ao=clamp(1.-2.34*(.25*(lp6_y(l)+lp6_y(r)+lp6_y(u)+lp6_y(d))-y),.66,1.);
    vec2 grad=vec2(lp6_y(l)-lp6_y(r),lp6_y(u)-lp6_y(d));
    float g=sin(dot(q,vec2(1.37,1.82)))*cos(1.13*q.y-.46*q.x);
    float brush=sin(q.y*2.51+.9*sin(q.x*.057))+.53*sin(q.y*1.29+.31*sin(q.x*.11));
    vec2 slope=grad*.44;
    float rough,metal=0.,lamp=0.;
    if(z==7u){
        lamp=smoothstep(.22,.96,m.g);rough=.246;slope*=.18;
    }else if(z==5u){
        // Rounded, padded ribs running across the backrest.
        float rib=sin((q.y+.33*sin(.071*q.x))*.54);
        slope+=vec2(.026*g,.105*rib+.022*g);
        rough=.538+.032*g+.027*rib;
    }else if(z==6u){
        slope=.245*grad+.034*vec2(g,sin(.95*q.x-1.64*q.y));
        rough=.452+.034*g;
    }else if(z==3u){
        slope=.52*grad+.063*vec2(g,cos(1.91*q.x+.8*q.y));
        rough=.748+.045*g;
    }else if(z==2u){
        metal=.08;rough=.494-.061*m.r+.018*g;slope*=.63;
    }else{
        slope.y+=(z==1u?.013:.026)*brush;
        rough=(z==0u?.473:z==1u?.583:.49)-.137*m.r+.014*brush;
        metal=z==0u?.74:z==1u?.53:.68;
    }
    enc=vec4((normalize(vec3(clamp(slope,-.63,.63)*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    float low=z==7u?max(1.,round(31.*lamp)):0.;
    orm=vec4(ao,rough,metal,(float(z*32u)+low)/255.);
}
#endif
