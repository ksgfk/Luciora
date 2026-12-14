#ifndef LUCIORA_URP_PARTS
#define LUCIORA_URP_PARTS

// One-based index into this frame's immutable pose table. Zero is the
// untracked fallback used by renderers submitting ordinary instance streams.
struct UrpPart {
    float4 previousX;
    float4 previousY;
    float4 previousZ;
    float4 uvRect;
};
VK_BINDING(15, 0) StructuredBuffer<UrpPart> UrpParts : register(t15, space0);

bool urpPartValid(uint2 part) {
    uint count, stride;
    UrpParts.GetDimensions(count, stride);
    return part.x > 0 && part.x <= count;
}

float2 urpPartUV(uint2 part, float2 uv) {
    if (!(part.y & 2) || !urpPartValid(part)) return uv;
    float4 rect = UrpParts[part.x - 1].uvRect;
    return rect.xy + uv * rect.zw;
}
#endif
