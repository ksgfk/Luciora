float toAbsorbance(float transmittance) { return clamp(-log(max(transmittance,0.0001)),0,4); }
float toTransmittance(float absorbance) { return clamp(exp(-absorbance),0.0001,1); }
float oitNormalizeDepth(float4 bounds, float linearDepth) {
    float range=max(bounds.g+bounds.r,0.0001);
    float depth=clamp(linearDepth+bounds.r,0,range);
    if(0.75*range<=10) return depth/range;
    return depth<=10 ? depth/10*0.75 : 0.75+(depth-10)/(range-10)*0.25;
}
float oitSampleTransmittance(float4 c0, float4 c1, float originalDepth, float currentTransmittance) {
    float coefficients[8]={c0.x,c0.y,c0.z,c0.w,c1.x,c1.y,c1.z,c1.w};
    if(coefficients[0]==0) return 1;
    float measured=originalDepth*7,depth=measured/8;
    float absorbance=toAbsorbance(currentTransmittance);
    float average=coefficients[0]-absorbance*(1-depth);
    int b=clamp(int(floor(measured)),0,7);
    bool sampleA=b>=1;
    int a=(sampleA?b-1:b)+8; b+=8;
    float sb=average,sa=sampleA?average:0;
    for(int level=0;level<=2;level++) {
        int power=2-level,parentB=b>>1,rightB=b&1,signB=1-(rightB<<1);
        float width=exp2(-float(power)),height=exp2(power*0.5);
        float offset=depth-width*float(parentB&((1<<power)-1));
        float cb=coefficients[parentB]-(rightB*width+signB*offset)*height*absorbance;
        sb-=height*cb*signB; b=parentB;
        if(sampleA) {
            int parentA=a>>1,signA=1-((a&1)<<1);
            sa-=height*(parentA==parentB?cb:coefficients[parentA])*signA; a=parentA;
        }
    }
    return toTransmittance(lerp(sa,sb,measured>=8?1:frac(measured)));
}

struct OitCoefficients {
    float4 a : SV_Target0;
    float4 b : SV_Target1;
};

OitCoefficients oitCoefficients(float original, float transmittance) {
    float absorbance = toAbsorbance(transmittance);
    float depth = original * 7 / 8;
    float c[8]={absorbance*(1-depth),0,0,0,0,0,0,0};
    int tree=int(floor(original*7))+8;
    for(int level=0;level<=2;level++) {
        int power=2-level,parent=tree>>1,right=tree&1,sign=1-(right<<1);
        float width=exp2(-float(power)),height=exp2(power*0.5);
        float offset=depth-width*float(parent&((1<<power)-1));
        c[parent]=(right*width+sign*offset)*height*absorbance; tree=parent;
    }
    OitCoefficients output; output.a=float4(c[0],c[1],c[2],c[3]); output.b=float4(c[4],c[5],c[6],c[7]);
    return output;
}
