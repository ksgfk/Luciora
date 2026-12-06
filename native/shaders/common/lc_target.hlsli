#ifndef LC_TARGET_HLSLI
#define LC_TARGET_HLSLI

float4 lcTargetClip(float4 clip) {
#ifndef __spirv__
    clip.y = -clip.y;
#endif
    return clip;
}

float4 lcClipToUvProj(float4 rawClip) {
    return float4((rawClip.xy + rawClip.ww) * 0.5, rawClip.zw);
}

float lcClipW(float4 svPosition) {
#ifdef __spirv__
    return rcp(svPosition.w);
#else
    return svPosition.w;
#endif
}

// Point pulling needs parameters on both targets. Native line draws need the base only on D3D12.
#define LC_DECLARE_POINT_PARAMS VK_BINDING(1, 3) cbuffer LcDrawParams : register(b1, space3) { uint4 lcParams[6]; };
#ifdef __spirv__
#define LC_DECLARE_STROKE_BASE uint lcStrokeVertex(uint vertex) { return vertex; }
#else
#define LC_DECLARE_STROKE_BASE LC_DECLARE_POINT_PARAMS uint lcStrokeVertex(uint vertex) { return vertex + lcParams[0].x; }
#endif

// Opt in only for programs that consume the D3D12 draw-base binding.
#ifdef __spirv__
#define LC_DECLARE_DRAW_BASES \
    uint lcApplyVertexBase(uint vertex) { return vertex; } \
    uint lcApplyInstanceBase(uint instance) { return instance; }
#else
#define LC_DECLARE_DRAW_BASES \
    cbuffer LcDrawBases : register(b1, space3) { int LcFirstVertex; uint LcFirstInstance; }; \
    uint lcApplyVertexBase(uint vertex) { return vertex + uint(LcFirstVertex); } \
    uint lcApplyInstanceBase(uint instance) { return instance + LcFirstInstance; }
#endif

#endif
