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

// Point pulling needs parameters on both targets. Native line draws need the base only on D3D12.
#define RN_DECLARE_POINT_PARAMS VK_BINDING(1, 3) cbuffer RnDrawParams : register(b1, space3) { uint4 rnParams[6]; };
#ifdef __spirv__
#define RN_DECLARE_STROKE_BASE uint rnStrokeVertex(uint vertex) { return vertex; }
#else
#define RN_DECLARE_STROKE_BASE RN_DECLARE_POINT_PARAMS uint rnStrokeVertex(uint vertex) { return vertex + rnParams[0].x; }
#endif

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
