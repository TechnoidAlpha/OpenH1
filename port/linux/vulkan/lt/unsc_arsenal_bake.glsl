#ifndef ua7_BAKE
#define ua7_BAKE
uvec3 ua7_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<6u) return uvec3(p-2u,512u,2u);
    if(p<8u) return uvec3(p-6u,1024u,1u);
    if(p<12u) return uvec3(p-8u,1024u,2u);
    if(p<14u) return uvec3(p-12u,512u,1u);
    if(p<16u) return uvec3(p-14u,2048u,1u);
    return uvec3(0,1024,1);
}

int ua7_chart(uint p, vec2 px, out vec2 local){
    local=vec2(0.);
    if(p==14u){
        if(px.x>=0. && px.x<341. && px.y>=1024. && px.y<1280.){
            local=vec2(-116.93147173266193,-509.4374608987564)+clamp((px-vec2(8.0,1032.0))/vec2(325.0,240.0),0.,1.)*vec2(112.43921568627451,109.7829251544976);
            return 0;
        }
        if(px.x>=341. && px.x<682. && px.y>=1024. && px.y<1280.){
            local=vec2(-158.82273594262608,-431.99877927824826)+clamp((px-vec2(349.0,1032.0))/vec2(325.0,240.0),0.,1.)*vec2(12.547066453040372,6.04696726939801);
            return 1;
        }
        if(px.x>=682. && px.x<1023. && px.y>=1024. && px.y<1280.){
            local=vec2(-286.7465629053178,-431.79565117875944)+clamp((px-vec2(690.0,1032.0))/vec2(325.0,240.0),0.,1.)*vec2(12.375188830395984,5.109452964064985);
            return 2;
        }
        if(px.x>=1023. && px.x<1364. && px.y>=1024. && px.y<1280.){
            local=vec2(-44.46161593041886,-295.88732738231477)+clamp((px-vec2(1031.0,1032.0))/vec2(325.0,240.0),0.,1.)*vec2(15.812741283283739,12.703318837262486);
            return 4;
        }
        if(px.x>=1364. && px.x<1705. && px.y>=1024. && px.y<1280.){
            local=vec2(-171.19792477302204,-366.4821545738918)+clamp((px-vec2(1372.0,1032.0))/vec2(325.0,240.0),0.,1.)*vec2(12.609567406729212,55.938353551537375);
            return 5;
        }
        if(px.x>=1705. && px.x<2046. && px.y>=1024. && px.y<1280.){
            local=vec2(-318.62204928664073,-328.0596932936599)+clamp((px-vec2(1713.0,1032.0))/vec2(325.0,240.0),0.,1.)*vec2(21.515953307392977,7.031357289997743);
            return 6;
        }
        if(px.x>=0. && px.x<341. && px.y>=1280. && px.y<1536.){
            local=vec2(-452.87409781033034,-328.91908140688184)+clamp((px-vec2(8.0,1288.0))/vec2(325.0,240.0),0.,1.)*vec2(4.5625696192873875,5.937590600442547);
            return 7;
        }
        if(px.x>=341. && px.x<682. && px.y>=1280. && px.y<1536.){
            local=vec2(-62.89939726863508,-249.37099259937438)+clamp((px-vec2(349.0,1288.0))/vec2(325.0,240.0),0.,1.)*vec2(59.23527885862516,114.73612573434042);
            return 8;
        }
        if(px.x>=682. && px.x<1023. && px.y>=1280. && px.y<1536.){
            local=vec2(-248.51160448615244,-253.43355458915084)+clamp((px-vec2(690.0,1288.0))/vec2(325.0,240.0),0.,1.)*vec2(114.09549095902952,122.87687495231557);
            return 9;
        }
        if(px.x>=1023. && px.x<1364. && px.y>=1280. && px.y<1536.){
            local=vec2(-271.12132448310064,-198.93272297245747)+clamp((px-vec2(1031.0,1288.0))/vec2(325.0,240.0),0.,1.)*vec2(8.640756847486102,21.17219806210423);
            return 10;
        }
        if(px.x>=1364. && px.x<1705. && px.y>=1280. && px.y<1536.){
            local=vec2(-397.3732509346151,-202.2608987563897)+clamp((px-vec2(1372.0,1288.0))/vec2(325.0,240.0),0.,1.)*vec2(5.406332494087167,21.531578545815194);
            return 11;
        }
        if(px.x>=1705. && px.x<2046. && px.y>=1280. && px.y<1536.){
            local=vec2(-13.36739147020676,-71.74328221560998)+clamp((px-vec2(1713.0,1288.0))/vec2(325.0,240.0),0.,1.)*vec2(5.046952010376135,19.015915159838258);
            return 12;
        }
        if(px.x>=0. && px.x<341. && px.y>=1536. && px.y<1792.){
            local=vec2(-249.33974212252994,-104.65003433279927)+clamp((px-vec2(8.0,1544.0))/vec2(325.0,240.0),0.,1.)*vec2(111.79858091096361,73.51674677653162);
            return 13;
        }
        if(px.x>=341. && px.x<682. && px.y>=1536. && px.y<1792.){
            local=vec2(-332.57538719768064,-53.85238422217136)+clamp((px-vec2(349.0,1544.0))/vec2(325.0,240.0),0.,1.)*vec2(10.750164034485408,50.18826581216144);
            return 14;
        }
        if(px.x>=682. && px.x<1023. && px.y>=1536. && px.y<1792.){
            local=vec2(-429.98312352178226,-92.77485313191424)+clamp((px-vec2(690.0,1544.0))/vec2(325.0,240.0),0.,1.)*vec2(31.531731136034182,20.406561379415578);
            return 15;
        }
        if(px.x>=1023. && px.x<1364. && px.y>=1536. && px.y<1792.){
            local=vec2(-123.69719996948196,2.5547264820325015)+clamp((px-vec2(1031.0,1544.0))/vec2(325.0,240.0),0.,1.)*vec2(120.23620965896086,122.89250019073776);
            return 16;
        }
        if(px.x>=1364. && px.x<1705. && px.y>=1536. && px.y<1792.){
            local=vec2(-204.08905165178913,83.63408865491722)+clamp((px-vec2(1372.0,1544.0))/vec2(325.0,240.0),0.,1.)*vec2(53.5164415960937,32.67237354085603);
            return 17;
        }
        if(px.x>=1705. && px.x<2046. && px.y>=1536. && px.y<1792.){
            local=vec2(-376.62293430991076,71.55577935454338)+clamp((px-vec2(1713.0,1544.0))/vec2(325.0,240.0),0.,1.)*vec2(6.046967269398067,20.578439002059966);
            return 18;
        }
        if(px.x>=0. && px.x<341. && px.y>=1792. && px.y<2048.){
            local=vec2(-503.49987029831385,74.66520180056459)+clamp((px-vec2(8.0,1800.0))/vec2(325.0,240.0),0.,1.)*vec2(4.234439612420829,15.922117952239262);
            return 19;
        }
        if(px.x>=341. && px.x<682. && px.y>=1792. && px.y<2048.){
            local=vec2(-122.96281376363775,196.71393911650264)+clamp((px-vec2(349.0,1800.0))/vec2(325.0,240.0),0.,1.)*vec2(2.7344167238880033,18.82841229877164);
            return 20;
        }
        if(px.x>=682. && px.x<1023. && px.y>=1792. && px.y<2048.){
            local=vec2(-250.96476691844052,197.74520485236897)+clamp((px-vec2(690.0,1800.0))/vec2(325.0,240.0),0.,1.)*vec2(0.03125047684443416,16.73463035019455);
            return 21;
        }
        if(px.x>=0. && px.x<1024. && px.y>=0. && px.y<1024.){
            local=vec2(81.77468528267337,57.03993286030366)+clamp((px-vec2(8.0,8.0))/vec2(1008.0,1008.0),0.,1.)*vec2(405.72494087129013,386.95902952620736);
            return 32;
        }
        if(px.x>=1024. && px.x<2048. && px.y>=0. && px.y<1024.){
            local=vec2(319.8876935988403,463.35863279163806)+clamp((px-vec2(1032.0,8.0))/vec2(1008.0,1008.0),0.,1.)*vec2(123.40813305867096,43.23503471427483);
            return 33;
        }
        if(px.x>=1023. && px.x<1364. && px.y>=1792. && px.y<2048.){
            local=vec2(11.992370489051652,5.992278934920272)+clamp((px-vec2(1031.0,1800.0))/vec2(325.0,240.0),0.,1.)*vec2(96.00146486610208,42.50064850843061);
            return 34;
        }
    }
    if(p==15u){
        if(px.x>=0. && px.x<512. && px.y>=1024. && px.y<1365.){
            local=vec2(-508.65619897764554,-508.328068970779)+clamp((px-vec2(8.0,1032.0))/vec2(496.0,325.0),0.,1.)*vec2(121.31435111009387,120.65809109636075);
            return 3;
        }
        if(px.x>=512. && px.x<1024. && px.y>=1024. && px.y<1365.){
            local=vec2(-330.93473716334785,131.4160677500572)+clamp((px-vec2(520.0,1032.0))/vec2(496.0,325.0),0.,1.)*vec2(70.50107576104375,26.531654840924716);
            return 22;
        }
        if(px.x>=1024. && px.x<1536. && px.y>=1024. && px.y<1365.){
            local=vec2(-498.01541161211566,137.7911650263218)+clamp((px-vec2(1032.0,1032.0))/vec2(496.0,325.0),0.,1.)*vec2(35.531792172121754,114.03299000534065);
            return 23;
        }
        if(px.x>=1536. && px.x<2048. && px.y>=1024. && px.y<1365.){
            local=vec2(-84.04034485389487,266.76188296330207)+clamp((px-vec2(1544.0,1032.0))/vec2(496.0,325.0),0.,1.)*vec2(33.35988403143359,27.10978866254669);
            return 24;
        }
        if(px.x>=0. && px.x<512. && px.y>=1365. && px.y<1706.){
            local=vec2(-245.5584344243534,258.91801327534904)+clamp((px-vec2(8.0,1373.0))/vec2(496.0,325.0),0.,1.)*vec2(40.813122758831156,5.250080109864996);
            return 25;
        }
        if(px.x>=512. && px.x<1024. && px.y>=1365. && px.y<1706.){
            local=vec2(-381.01362630655376,258.9961394674601)+clamp((px-vec2(520.0,1373.0))/vec2(496.0,325.0),0.,1.)*vec2(76.90742351415275,37.12556649118795);
            return 26;
        }
        if(px.x>=1024. && px.x<1536. && px.y>=1365. && px.y<1706.){
            local=vec2(-447.12401007095445,284.44965285725186)+clamp((px-vec2(1032.0,1373.0))/vec2(496.0,325.0),0.,1.)*vec2(58.86027313649197,11.734554055085084);
            return 27;
        }
        if(px.x>=1536. && px.x<2048. && px.y>=1365. && px.y<1706.){
            local=vec2(-82.47782101167316,418.092317082475)+clamp((px-vec2(1544.0,1373.0))/vec2(496.0,325.0),0.,1.)*vec2(66.71976806286717,5.656336308842583);
            return 28;
        }
        if(px.x>=0. && px.x<512. && px.y>=1706. && px.y<2047.){
            local=vec2(-252.58979171435112,410.79533073929963)+clamp((px-vec2(8.0,1714.0))/vec2(496.0,325.0),0.,1.)*vec2(69.5635614557107,16.109620813305867);
            return 29;
        }
        if(px.x>=0. && px.x<1024. && px.y>=0. && px.y<1024.){
            local=vec2(-381.4198825055314,386.6074616617075)+clamp((px-vec2(8.0,8.0))/vec2(1008.0,1008.0),0.,1.)*vec2(122.84562447547114,122.78312352178227);
            return 30;
        }
        if(px.x>=1024. && px.x<2048. && px.y>=0. && px.y<1024.){
            local=vec2(-509.39058518348975,386.59183642328526)+clamp((px-vec2(1032.0,8.0))/vec2(1008.0,1008.0),0.,1.)*vec2(122.78312352178227,122.82999923704892);
            return 31;
        }
        if(px.x>=512. && px.x<1024. && px.y>=1706. && px.y<2047.){
            local=vec2(-117.0877241168841,-247.2928358892195)+clamp((px-vec2(520.0,1714.0))/vec2(496.0,325.0),0.,1.)*vec2(50.235141527428084,110.59543755245289);
            return 35;
        }
    }
    return -1;
}
float ua7_noise(vec2 q){
    uvec2 t=uvec2(floor(q));
    uint x=t.x*1103515245u+t.y*1597334677u;
    x=(x^(x>>16u))*2246822519u;
    return float((x^(x>>13u))&65535u)/32767.5-1.;
}
float ua7_y(vec4 b){return dot(b.rgb,vec3(.25,.625,.125));}
void ua7_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*float(ua7_layout(p).y);
    float grain=ua7_noise(q),tone=ua7_y(b);
    vec2 grad=vec2(ua7_y(l)-ua7_y(r),ua7_y(u)-ua7_y(d));
    float peak=tone-ua7_y(.25*(l+r+u+d));
    float ao=1.-.13*smoothstep(.03,.24,-peak);
    float rough=.5,metal=0.,mask=0.;
    vec2 slope=.23*grad;
    uint z=0u;
    vec2 st=uv*512.;
    int id=-1;
    float rub=smoothstep(.026,.19,peak);
    bool refined=p>=14u;
    if(refined){
        id=ua7_chart(p,q,st);
        if(p==14u){
            z=(id==6 || id==7)?3u:(id==8 || id==19 || id==21 || id==33)?7u:0u;
            /* Rear scope faceplate (zone 33): restore arched ruby IR collector lens & "IR" stencil. */
            if(id==33){
                vec2 ip=st-vec2(420.45,483.1);
                float ir_r=ip.y<0.?7.70:.52;
                vec2 ir_q=abs(ip)-vec2(7.85,7.72)+vec2(ir_r);
                float d_ir=length(max(ir_q,0.))+min(max(ir_q.x,ir_q.y),0.)-ir_r;
                if(d_ir<-.25){
                    z=5u;
                }else{
                    vec2 lbl=st-vec2(420.45,496.2);
                    vec2 qi=abs(lbl-vec2(-2.45,0.))-vec2(.36,1.94);
                    float I_ch=length(max(qi,0.))+min(max(qi.x,qi.y),0.)-.08;
                    vec2 qr1=abs(lbl-vec2(-.54,0.))-vec2(.34,1.94);
                    float R1=length(max(qr1,0.))+min(max(qr1.x,qr1.y),0.)-.08;
                    vec2 qr2=abs(lbl-vec2(.72,-.87))-vec2(1.29,.89)+vec2(.58);
                    float R2=abs(length(max(qr2,0.))+min(max(qr2.x,qr2.y),0.)-.58)-.29;
                    vec2 pa=lbl-vec2(.74,.04),ba=vec2(1.59,1.64);
                    float R3=length(pa-ba*clamp(dot(pa,ba)/dot(ba,ba),0.,1.))-.35;
                    if(min(I_ch,min(R1,min(R2,R3)))<0.) z=4u;
                }
            }
        }else{
            z=(id==30 || id==31 || id==23 || id==24)?2u:(id==3 || id==35)?7u:1u;
        }
    }else if(p==0u){
        vec2 corner=max(abs(st-vec2(20.5,453.5))-vec2(10.45,46.5),vec2(0));
        bool ink=length(corner)<8.;
        bool pad=length(max(abs(st-vec2(415.,458.))-vec2(72.,37.),vec2(0)))<14.;
        bool cyan=b.b-b.r>.16 && b.g>.34;
        bool amber=distance(st,vec2(285.,427.))<8. && b.r>b.b+.12;
        // Molded buttstock side walls, spine and return strips are separate islands.
        bool stock=st.x>=178. && st.x<509. && st.y<256. &&
            st.y>=max(104.,max(182.-.49*(st.x-286.),237.-.60*(st.x-189.)));
        stock=stock || (st.x>313. && st.y>77. && st.y<97.) ||
            (st.x>397. && st.y>37. && st.y<70.) ||
            (st.x>322. && st.x<431. && st.y>106. && st.y<156.);
        bool handle=(st.x>19. && st.x<127. && st.y>105. && st.y<257. &&
                     (st.x>56. || st.y<151.) && (st.x<69. || st.y>126.)) ||
                    (st.y>400. && ((st.x>130. && st.x<164.) || (st.x>187. && st.x<213.)));
        z=ink?4u:pad?2u:((cyan||amber)&&m.g>.06)?5u:(stock||handle)?1u:0u;
    }else if(p==1u)z=7u;
    else if(p==2u)z=st.x<128.?3u:tone>.74?4u:1u;
    else if(p==3u)z=m.g>.06?5u:1u;
    else if(p==4u || p==5u || p==12u)z=4u;
    else if(p==6u)z=0u;
    else if(p==7u)z=1u;
    else if(p==8u || p==9u){
        bool arrow=all(lessThan(abs(st-vec2(447.,174.)),vec2(21.,20.))) && b.g>.26;
        bool stripe=all(lessThan(abs(st-vec2(448.,498.)),vec2(64.,3.))) && b.g>.42;
        bool indicator=all(lessThan(abs(st-vec2(354.,490.)),vec2(18.,16.)));
        bool collar=distance(st,vec2(446.,261.))<54.;
        z=arrow||stripe||indicator?4u:collar?7u:p==9u?6u:0u;
    }else if(p==10u)z=2u;
    else if(p==11u)z=7u;
    else z=tone>.46?4u:0u;
    mask=refined?.52+.13*grain:.18+.74*tone;
    if(z==0u){
        float brush=sin(2.27*q.y+.078*q.x+.36*grain);
        bool turned=id==9 || id==15 || id==20 || id==2;
        slope=.12*grad+(turned?vec2(.088,.003):vec2(.003,.073))*
            (turned?sin(2.1*q.x+.16*q.y+.28*grain):brush);
        bool receiver=p==0u || p==8u;
        rough=(turned?.313:receiver?.459:.387)+.038*grain-.049*rub-.036*m.r;
        metal=receiver?.36:.62;
        if(p==14u && id==16)rough-=.018;
    }else if(z==1u){
        rough=.612+.037*grain-.072*rub;
        slope=.15*grad+.041*vec2(grain,ua7_noise(q+47.));
        if(p==2u){
            slope.x+=.09*sin(st.x*.579);
            rough-=.114;
        }
    }else if(z==2u){
        float polish=0.;
        if(p==0u){
            float phase=(st.x-359.)*.15707963;
            slope=.17*vec2(sin(phase),.08*grain);
            polish=smoothstep(.37,.97,cos(phase));
        }else if(p==10u){
            vec2 a=vec2(.96,1.35),b2=vec2(1.51,-.74);
            slope=.036*(a*sin(dot(st,a))+b2*sin(dot(st,b2)));
            polish=rub;
        }else{
            // R9 chart-local diamond tread, including the two distinct pad dimensions.
            bool front=id==30;
            vec2 local=(fract(vec2(-st.x,st.y+512.)/128.)-.02)/.96;
            vec2 halfsize=front?vec2(43.5,11.95):vec2(14.6,25.1);
            vec2 point=(local-.5)*(2.*halfsize+.02);
            vec2 phase=point/(front?vec2(4.5,3.75):vec2(4.16,4.68));
            float fade=smoothstep(1.8,3.6,min(halfsize.x-abs(point.x),halfsize.y-abs(point.y)));
            if(id==23 || id==24)fade=.65;
            vec2 tread=vec2(phase.x+phase.y,phase.x-phase.y);
            vec2 waves=sin(tread*6.283185);
            vec2 dist=abs(fract(tread)-.5);
            polish=fade*(1.-smoothstep(.13,.48,max(dist.x,dist.y)));
            slope=.094*fade*vec2(waves.x+waves.y,waves.x-waves.y);
        }
        rough=.661+.03*grain-.121*polish;
    }else if(z==3u){
        metal=.89;rough=.317+.027*grain-.045*m.r;
        slope=.065*vec2(.04,1.)*sin(2.03*q.y+.12*q.x);
    }else if(z==4u){
        slope=vec2(0.);ao=1.;rough=p==0u?.719:.613;
        if(p==5u || p==8u || p==9u)mask=m.g;
    }else if(z==5u){
        if(p==14u && id==33){
            /* Arched crimson-ruby IR collector optics: concentric iris rings & shallow dome normal. */
            vec2 ip=st-vec2(420.45,483.1);
            float iris=length(ip-vec2(0.,-.05));
            float ring=smoothstep(.45,0.,abs(iris-4.32))+.55*smoothstep(.35,0.,abs(iris-5.17));
            float core=1.-smoothstep(2.4,4.4,iris);
            slope=clamp(ip*.014,vec2(-.12),vec2(.12));
            rough=.095+.03*ring;
            ao=1.;
            mask=clamp(.28+.48*core+.32*ring,0.,1.);
        }else{
            slope=vec2(0.);rough=.208;ao=1.;mask=m.g;
        }
    }else if(z==6u){
        float fins=float(st.x>117. && st.x<381. && st.y>418. && st.y<461.);
        slope=.084*grad+.024*vec2(grain,ua7_noise(q+23.));
        slope.x+=fins*.091*sin((st.x-117.)*.448799);
        rough=.432+.026*grain-.052*rub;
        mask=.74*mask+.26*rub;
    }else{
        slope=vec2(0);rough=id==8?.115:p==1u?.195:.497;
        mask=id==8?1.:0.;
    }
    if(b.a<.5){slope=vec2(0.);ao=1.;}

    enc=vec4((normalize(vec3(slope*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,rough,metal,(float(z*32u)+round(31.*clamp(mask,0.,1.)))/255.);
}
#endif
