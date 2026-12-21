    Vertex output;
    float3 translation = float3(origin - CameraBlock);
#if COMPACT
    uint3 shifts = uint3(0, 10, 20);
    uint3 hi = (packed.x >> shifts) & 1023u;
    uint3 lo = (packed.y >> shifts) & 1023u;
    float3 relative = ((hi << 10) | lo) * (32.0 / 1048576.0) - 8.0;
    uint localVertex = vertex;
#ifdef __spirv__
    localVertex -= offsets.z;
#endif
    uint4 tag = tagOrPage;
    if (offsets.w != 0xffffffffu) {
        uint offset = offsets.w + (localVertex >> 2) * 16;
#if INDEXED_PAGES
        tag = Pages[NonUniformResourceIndex(tagOrPage.x)].Load4(offset);
#else
        tag = Heap.Load4(offset);
#endif
    }
    // All-ones is outside the ABI v10 material encoding. Keep the complete tag read observable.
    if (all(tag == 0xffffffffu)) relative = 0;
#if !DEPTH_PASS
    float2 light = float2(data.xy) / 256.0;
    output.uv = float2(tex & 32767) / 32768.0 + (2.0 * float2(tex >> 15) - 1.0) * Shrink;
#endif
#else
    uint corner = vertex & 3;
    uint face = offsets.x * 16 + (vertex >> 2) * 32;
    uint4 a = Heap.Load4(face);
    uint4 b = Heap.Load4(face + 16);
    uint address = offsets.y * 16 + b.y * 128 + corner * 32;
    float4 baked = asfloat(Heap.Load4(address));
    float3 relative = (float3(bytesOf(a.x).xyz) - 7.0) / 15.0 + baked.xyz;
#if !DEPTH_PASS
    float brightness = bytesOf(a.z)[corner] / 255.0;
    float4 color = float4(bytesOf(a.y).yzw / 255.0 * brightness, 1);
    uint lightData = (corner < 2 ? a.w : b.x) >> ((corner & 1) * 16);
    float2 light = clamp(bytesOf(lightData).xy / 255.0 + 0.03125, 0.03125, 0.96875);
    output.uv = float2(baked.w, asfloat(Heap.Load(address + 16)));
#endif
#endif
    precise float3 position = (relative + translation) - CameraFraction;
    precise float4 clip = mul(Projection, mul(Rotation, float4(position, 1)));
#ifndef __spirv__
    clip.y = -clip.y;
#endif
    output.position = clip;
#if !DEPTH_PASS
    output.distance = float2(length(position), max(length(position.xz), abs(position.y)));
    output.visibility = lerp(1.0, visibility, saturate((output.distance.x - 16.0) / 16.0));
    output.color = color * Lightmap.SampleLevel(LightSampler, light, 0);
#endif
    return output;
