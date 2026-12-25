#include "cov_weapons_layout.glsl"
float cw_y(vec4 c){return dot(c.rgb,vec3(.26,.60,.14));}
void cw_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    bool lod=cw_world(p);
    vec2 q=uv*(lod?128.:512.);
    float y=cw_y(b),mean=.25*(cw_y(l)+cw_y(r)+cw_y(u)+cw_y(d));
    float cavity=clamp(3.*(mean-y),0.,.42);
    vec2 slope=vec2(cw_y(l)-cw_y(r),cw_y(u)-cw_y(d));
    float edge=smoothstep(.08,.42,length(slope));
    bool cyan=b.g>b.r+.20 && b.b>b.r+.22;
    bool amber=b.r>b.g+.14 && b.g>b.b+.045;
    bool socket=(p==9u||p==10u) && q.x<38. && q.y>361. && q.y<448. && m.g>.055;
    bool vent=(p==2u||p==7u) && m.g>.048 && cyan;
    bool glow=socket||vent||(p==4u && q.y>49. && q.y<66. && amber)||(p==3u && amber && m.g>.04)||(p==8u && cyan);
    bool dull=p==1u || p==6u || p==10u || ((p==4u||p==8u) && b.b-b.r<.043 && m.r<.28) ||
              (p==11u && q.y>27. && q.y<93. && q.x>39. && q.x>q.y*.57 && b.b-b.r<.026);
    bool lens=p==2u||p==7u||p==3u;
    bool worn=y-mean>.045 && edge>.31 && m.r>.48;
    uint z=glow?(socket?5u:(p==3u||p==4u)?4u:3u):lens?2u:dull?1u:
        (y<.058 && m.r<.18)?6u:worn?7u:0u;
    float lamp=glow?(lod?.38:clamp(m.g*(socket?1.6:1.12),.08,1.)):0.;
    float rough=z==1u?.71-.094*m.r:z==6u?.585:z==7u?.394:z==0u?.418-.105*m.r:.248;
    float metal=z==0u?.68:z==7u?.78:0.;
    float grain=sin(dot(q,vec2(1.12,2.277)))*cos(q.x*3.47);
    slope*=z==1u?.72:lens||glow?.16:1.12;
    if(z==1u) slope+=.036*vec2(grain,sin(q.y*2.82));
    if(z==0u||z==7u) slope+=vec2(.009*grain,.017*sin(q.y*4.14));
    float modulate=1.;
    if(p>=9u && p<=11u){
        vec2 pixel=uv*(lod?256.:2048.);
        // Small dished inclusions on the alloy, bounded bevels along the source relief.
        vec2 cell=pixel/5.4;
        vec2 h=fract(sin(vec2(dot(floor(cell),vec2(37.,173.)),dot(floor(cell),vec2(97.,23.))))*1643.);
        vec2 v=fract(cell)-.32-.36*h;
        float pit=exp(-dot(v,v)*35.)*smoothstep(.44,.88,h.x);
        float rub=edge*smoothstep(.005,.11,y-mean);
        float grit=sin(pixel.y*2.21+sin(pixel.x*.27))*cos(pixel.x*1.63);
        if(z==0u||z==7u){
            float wear=z==7u?.85:rub;
            slope=.53*slope+(lod?0.:1.)*(.43*pit*v+.016*vec2(grit,grain));
            rough=.364-.072*m.r+.052*pit-.042*wear+.012*grit;
            metal=.79+.09*wear;
            cavity*=.46;
            modulate=1.+.11*wear-.16*pit+.031*grit;
        }else if(z==1u||z==6u){
            slope*=.57;
            rough=z==1u?.57:.494;
            cavity*=.42;
            modulate=1.+.038*grit+.055*rub;
        }else if(z==5u){
            rough=.222;
            cavity=0.;
        }
        if(lod)modulate=1.;
    }
    vec3 n=normalize(vec3(clamp(slope,-.48,.48)*vec2(1.,-1.),1.));
    enc=vec4((n*127.+128.)/255.,p>=9u?(modulate-.25)/1.5:0.);
    orm=vec4(1.-cavity,rough+.012*grain+.045*cavity,metal,(float(z*32u)+round(31.*lamp))/255.);
}
