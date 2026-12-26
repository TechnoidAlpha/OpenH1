#ifndef COV_GEAR_BAKE_GLSL
#define COV_GEAR_BAKE_GLSL
float cg6_y(vec4 b){return dot(b.rgb,vec3(.299,.587,.114));}
void cg6_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*256.;
    vec2 grad=vec2(cg6_y(l)-cg6_y(r),cg6_y(u)-cg6_y(d));
    float y=cg6_y(b);
    float ao=clamp(1.-1.9*(.25*(cg6_y(l)+cg6_y(r)+cg6_y(u)+cg6_y(d))-y),.68,1.);
    uint z;
    if(p==0u){
        bool gold=b.r>b.b+.024 && b.g>b.b+.018 && q.x<115.;
        z=gold?2u:(m.r<.57 || y<.063)?1u:0u;
    }else if(p==1u)z=3u;
    else if(p==2u)z=4u;
    else z=q.x<51.?6u:(y>.35 || (q.y>59. && q.y<71.))?7u:5u;
    float streak=sin(2.64*q.y+.17*sin(q.x*.53));
    vec2 slope=grad*.22;
    float metal=0.,rough,lamp=0.;
    if(z==0u){metal=.73;rough=.398-.083*m.r;}
    else if(z==1u){metal=.52;rough=.472-.057*m.r;slope*=1.5;}
    else if(z==2u){metal=.77;rough=.376;}
    else if(z==3u){rough=.329;lamp=.41*smoothstep(.09,.99,m.g);}
    else if(z==4u){rough=.212;lamp=m.g;slope=vec2(0.);ao=1.;}
    else{
        metal=z==5u?.45:.81;
        rough=(z==5u?.47:z==6u?.346:.302)+.023*streak;
        slope+=vec2(.005*cos(q.x*1.9),.046*streak);
    }
    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(32u*z)+round(31.*lamp))/255.);
}
#endif
