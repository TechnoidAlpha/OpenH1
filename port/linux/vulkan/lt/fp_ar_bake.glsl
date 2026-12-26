#include "fp_ar_layout.glsl"
#include "ma5b_machining.glsl"
float ma_y(vec4 b){return dot(b.rgb,vec3(.299,.587,.114));}
void ma_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*512.;
    float y=ma_y(b),mean=.25*(ma_y(l)+ma_y(r)+ma_y(u)+ma_y(d));
    float cavity=clamp((mean-y)*2.3,0.,.3);
    float ao=1.-cavity,rough=.39,lamp=0.,alb_mod=1.;
    vec2 slope=vec2(ma_y(l)-ma_y(r),ma_y(u)-ma_y(d));
    uint z=0u;
    float burnish=0.;
    if(p==2u){
        float edge=ar_display_edge_sdf(uv);
        float inside=smoothstep(.004,.013,edge);
        vec2 dx=vec2(1./1024.,0.);
        vec2 grad=vec2(ar_display_edge_sdf(uv+dx)-ar_display_edge_sdf(uv-dx),
                       ar_display_edge_sdf(uv+dx.yx)-ar_display_edge_sdf(uv-dx.yx));
        slope=grad/max(.00001,length(grad))*.42*(1.-smoothstep(.001,.009,abs(edge)));
        z=edge>.009?4u:3u;
        burnish=1.-smoothstep(.004,.021,abs(edge));
        rough=z==3u?.395-.10*burnish:mix(.66,.245,inside);
        lamp=z==4u?m.g:0.;
        ao=.82+.18*inside;
    }else if(p==3u){
        // The 128x64 carried/dropped model has its own island layout.
        vec2 t=uv*vec2(128,64);
        bool lower=t.y>26. && t.y<45. && t.x>22.;
        bool shell=t.y<16. && t.x>18. && t.x<92.;
        z=lower?2u:shell?1u:0u;
        rough=lower?.74:shell?.54:.448-.088*m.r;
        slope*=.57;
    }else{
        ArAtlasFeat f=eval_ar_atlas(uv);
        vec2 dx=vec2(1./2048.,0.);
        vec2 mill=vec2(ar_machined_height(uv-dx)-ar_machined_height(uv+dx),
                       ar_machined_height(uv-dx.yx)-ar_machined_height(uv+dx.yx));
        bool handle=p==1u && q.x<97. && q.y>137. && q.y<201.;
        bool enamel=f.green_dot>.48 || (q.x>425. && q.y>380. && b.g>max(b.r,b.b)+.058);
        // Follow the receiver's rolled corner around the charging slot.
        // The muzzle shroud wraps beneath this line forward of the port.
        float roll=clamp(q.x-378.,0.,24.);
        float cut=248.-sqrt(max(0.,576.-roll*roll));
        bool front=q.x>=293. && q.y>179. && q.y<304. && (q.y<cut || q.x>402.);
        bool cowling=p==0u && ((q.y<47. && q.x>98.) ||
                    (q.y>103. && q.y<224. && q.x>91. && q.x<293.) || front);
        float edge=smoothstep(.055,.31,length(slope));
        float wear=clamp(f.scuffs+.32*f.lip+.24*edge,0.,1.);
        bool rubber=p==1u && !handle;
        z=enamel?5u:rubber?2u:cowling?1u:f.panel>.63?6u:wear>.47?7u:0u;
        ao=clamp(ao-.58*f.panel,.20,1.);
        // Favor crisp 2048px analytical machining + micro-texture over blurry 512px Xbox base gradients.
        slope*=.42;
        slope+=mill*(rubber?1.55:2.35);
        if(z==2u){
            vec3 pebble=micro_grain_grad(uv,440.);
            vec3 knurl=diagonal_weave_grad(uv,vec2(168.,168.));
            slope+=.22*pebble.yz+.092*knurl.yz;
            rough=.746+.085*pebble.x+.042*knurl.x-.062*wear+.06*f.panel;
            alb_mod=clamp(.88*(1.+.30*pebble.x+.10*knurl.x-.24*f.panel),.35,1.35);
        }else if(z==5u){
            slope*=.16;
            rough=.245;
            alb_mod=1.18;
        }else if(z==1u){
            vec3 grain=micro_grain_grad(uv,304.);
            slope+=.082*grain.yz;
            burnish=clamp(.21+.37*m.r+.48*wear+.24*f.lip-.21*f.panel,0.,1.);
            rough=.475+.043*grain.x-.135*burnish+.056*f.panel;
            alb_mod=clamp(.96*(1.+.09*grain.x+.16*f.lip-.24*f.panel)+.12*wear,.40,1.45);
        }else{
            vec3 brush=brushed_metal_grad(uv);
            vec3 grain=micro_grain_grad(uv,304.);
            slope+=.110*brush.yz+.058*grain.yz;
            rough=.438-.112*m.r-.095*wear+.055*f.panel+.038*brush.x;
            if(p==0u){
                burnish=clamp(.36+.36*m.r+.32*wear+.23*f.lip-.24*f.panel,0.,1.);
                rough=.427-.156*burnish+.049*f.panel+.034*brush.x;
            }
            alb_mod=clamp(.94*(1.+.06*grain.x+.11*brush.x+.24*f.lip-.28*f.panel)+.20*wear+.26*f.scuffs,.35,1.65);
            if(handle){
                float v=q.y+.10*q.x;
                float band=smoothstep(146.,149.,v)*(1.-smoothstep(180.,183.,v));
                band*=1.-smoothstep(.21,.34,abs(q.x-24.)/40.);
                float tooth=smoothstep(.15,.68,sin(v*1.48))*band;
                slope+=vec2(.1,1.)*.42*cos(v*1.48)*band;
                rough+=.08*tooth;
                alb_mod=clamp(.92*(1.+.18*grain.x-.40*tooth+.18*wear),.35,1.40);
            }
        }
    }
    float metal=z==0u?.71:z==6u?.44:z==7u?.85:0.;
    if(p==0u && z==1u) metal=mix(.24,.63,burnish);
    if(p==0u && z==0u) metal=mix(.60,.86,burnish);
    if(p==2u && z==3u) metal=mix(.43,.78,burnish);
    float enc_a=clamp((alb_mod-.25)/1.5,0.,1.);
    enc=vec4((normalize(vec3(clamp(slope,-.64,.64)*vec2(1.,-1.),1.))*127.+128.)/255.,enc_a);
    orm=vec4(ao,clamp(rough,.21,.83),metal,(float(32u*z)+round(31.*lamp))/255.);
}
