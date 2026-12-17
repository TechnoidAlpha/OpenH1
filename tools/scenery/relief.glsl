// Sample the study's packed height with explicit gradients. Reconstruct
// surface slopes from screen differentials, including mirrored UV islands.
void sceneryRelief(inout SceneryFinish s, sampler2D tex, vec2 uv, vec3 p,
                   vec3 n, vec3 eye, float depth, float width) {
    vec3 v=normalize(eye-p);
    vec3 dx=dFdx(p),dy=dFdy(p);
    vec2 tx=dFdx(uv),ty=dFdy(uv);
    vec3 a=cross(dy,n),b=cross(n,dx);
    float det=dot(dx,a);
    if(abs(det)<1e-12)return;
    vec2 ray=(dot(a,v)*tx+dot(b,v)*ty)/det;
    ray*=depth/max(.29,dot(n,v));
    float t=.5;
    for(int j=0;j<7;j++){
        float h=textureGrad(tex,uv+ray*t,tx,ty).a-.5;
        if(t<=h)break;
        t-=clamp((t-h)*.8,.018,.15);
    }
    vec2 hit=uv+ray*t;
    float h=textureGrad(tex,hit,tx,ty).a;
    float x=textureGrad(tex,hit+tx*width,tx,ty).a-textureGrad(tex,hit-tx*width,tx,ty).a;
    float y=textureGrad(tex,hit+ty*width,tx,ty).a-textureGrad(tex,hit-ty*width,tx,ty).a;
    vec3 slope=(x*a+y*b)*depth/(2.*width*det);
    slope*=min(1.,.78/max(.01,length(slope)));
    s.normal=sceneryTilt(s.normal,slope,v);
    float cavity=1.-smoothstep(.15,.53,h);
    s.color*=1.12-.27*cavity;
    s.roughness=clamp(s.roughness+.092*cavity-.067*h,.32,.94);
}
