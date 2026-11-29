#ifndef RN_TARGET_HLSLI
#define RN_TARGET_HLSLI

float4 rnTargetClip(float4 clip) {
#ifndef __spirv__
    clip.y = -clip.y;
#endif
    return clip;
}

float4 rnClipToUvProj(float4 rawClip) {
    return float4((rawClip.xy + rawClip.ww) * 0.5, rawClip.zw);
}

float rnClipW(float4 svPosition) {
#ifdef __spirv__
    return rcp(svPosition.w);
#else
    return svPosition.w;
#endif
}

// Opt in only for programs that consume the D3D12 draw-base binding.
#ifdef __spirv__
#define RN_DECLARE_DRAW_BASES \
    uint rnApplyVertexBase(uint vertex) { return vertex; } \
    uint rnApplyInstanceBase(uint instance) { return instance; }
#else
#define RN_DECLARE_DRAW_BASES \
    cbuffer RnDrawBases : register(b1, space3) { int RnFirstVertex; uint RnFirstInstance; }; \
    uint rnApplyVertexBase(uint vertex) { return vertex + uint(RnFirstVertex); } \
    uint rnApplyInstanceBase(uint instance) { return instance + RnFirstInstance; }
#endif

#endif
