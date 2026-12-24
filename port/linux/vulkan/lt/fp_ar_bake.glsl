#include "fp_ar_layout.glsl"
#include "ma5b_machining.glsl"
float ma_y(vec4 b){return dot(b.rgb,vec3(.299,.587,.114));}
void ma_bake(uint p,vec2 uv,vec4 b,vec3 m,vec4 l,vec4 r,vec4 u,vec4 d,out vec4 enc,out vec4 orm){
    vec2 q=uv*512.;
    float y=ma_y(b),mean=.25*(ma_y(l)+ma_y(r)+ma_y(u)+ma_y(d));
    float cavity=clamp((mean-y)*2.3,0.,.3);
    float ao=1.-cavity,rough=.39,lamp=0.;
    vec2 slope=vec2(ma_y(l)-ma_y(r),ma_y(u)-ma_y(d));
    uint z=0u;
    if(p==2u){
        float edge=ar_display_edge_sdf(uv);
        float inside=smoothstep(.004,.013,edge);
        vec2 dx=vec2(1./1024.,0.);
        vec2 grad=vec2(ar_display_edge_sdf(uv+dx)-ar_display_edge_sdf(uv-dx),
                       ar_display_edge_sdf(uv+dx.yx)-ar_display_edge_sdf(uv-dx.yx));
        slope=grad/max(.00001,length(grad))*.42*(1.-smoothstep(.001,.009,abs(edge)));
        z=edge>.009?4u:3u;
        rough=mix(.66,.245,inside);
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
        ao=clamp(ao-.52*f.panel,.24,1.);
        slope*=.79;
        slope+=mill*(rubber?1.32:1.96);
        if(z==2u){
            vec3 pebble=micro_grain_grad(uv,440.);
            vec3 knurl=diagonal_weave_grad(uv,vec2(168.,168.));
            slope+=.16*pebble.yz+.082*knurl.yz;
            rough=.746+.079*pebble.x+.039*knurl.x-.062*wear;
        }else if(z==5u){
            slope*=.16;
            rough=.245;
        }else if(z==1u){
            vec3 grain=micro_grain_grad(uv,304.);
            slope+=.058*grain.yz;
            rough=.526+.048*grain.x-.078*wear+.056*f.panel;
        }else{
            vec3 brush=brushed_metal_grad(uv);
            slope+=.077*brush.yz;
            rough=.438-.112*m.r-.083*wear+.046*f.panel+.028*brush.x;
            if(handle){
                float v=q.y+.10*q.x;
                float band=smoothstep(146.,149.,v)*(1.-smoothstep(180.,183.,v));
                band*=1.-smoothstep(.21,.34,abs(q.x-24.)/40.);
                slope+=vec2(.1,1.)*.39*cos(v*1.48)*band;
                rough+=.064*band;
            }
        }
    }
    float metal=z==0u?.71:z==6u?.44:z==7u?.85:0.;
    enc=vec4((normalize(vec3(clamp(slope,-.64,.64)*vec2(1.,-1.),1.))*127.+128.)/255.,0.);
    orm=vec4(ao,clamp(rough,.21,.83),metal,(float(32u*z)+round(31.*lamp))/255.);
}
