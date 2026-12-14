#ifndef LUCIORA_URP_HEIGHT_FIELD
#define LUCIORA_URP_HEIGHT_FIELD

// LabPBR alpha describes a piecewise constant column height per texel.
// Times are normalized depths below the model face. The ray never wraps
// into a neighbouring atlas entry, including on exact corner crossings.
struct UrpHeightRay {
    int2 cell;
    int2 step;
    float2 next;
    float2 stride;
};

UrpHeightRay urpHeightRay(float2 uv, float2 slope, int2 size) {
    UrpHeightRay r;
    float2 p = saturate(uv) * size;
    r.cell = min(int2(p), size - 1);
    float2 velocity = slope * size;
    r.step = int2(sign(velocity));
    r.stride = rcp(max(1e-8, abs(velocity)));
    float2 edge = r.cell + step(0, velocity);
    r.next = abs(edge - p) * r.stride;
    if (r.step.x == 0) r.next.x = 1e8;
    if (r.step.y == 0) r.next.y = 1e8;
    return r;
}

bool urpNextHeight(inout UrpHeightRay r, int2 size) {
    int2 crossing = int2(r.next <= r.next.yx);
    r.cell += crossing * r.step;
    r.next += crossing * r.stride;
    return all(r.cell >= 0) && all(r.cell < size);
}

float urpHeightHit(Texture2D<float4> atlas, int2 origin, int2 size, inout float2 uv, float2 slope) {
    UrpHeightRay r = urpHeightRay(uv, slope, size);
    float entry = 0;
    float hit = 0;
    int2 cell = r.cell;
    [loop]
    for (int i = 0; i < size.x + size.y; ++i) {
        float depth = 1 - atlas.Load(int3(origin + r.cell, 0)).a;
        float exit = min(r.next.x, r.next.y);
        cell = r.cell;
        hit = clamp(depth, entry, exit);
        if (depth <= exit || !urpNextHeight(r, size)) break;
        entry = exit;
    }
    // A vertical wall hit lies exactly on a texel boundary. Retain the
    // hit column for both directions and keep the footprint undisplaced.
    if (hit == 0) return 0;
    float2 p = (uv + slope * hit) * size;
    uv = clamp(p, cell + .00025, cell + .99975) / size;
    return hit;
}

float urpHeightVisibility(Texture2D<float4> atlas, int2 origin, int2 size, float2 uv,
                          float2 slope, float hit, float cosine) {
    UrpHeightRay r = urpHeightRay(uv, slope, size);
    float horizon = 0;
    float sine = sqrt(saturate(1 - cosine * cosine));
    // A vertical section through the light and hit gives a horizon angle.
    // Compare the silhouette to the solar disk, including grazing its limb.
    const float radius = .00465;
    float low = sine * (cosine - radius * sine) / max(1e-8, cosine * (sine + radius * cosine));
    [loop]
    for (int i = 0; i < size.x + size.y; ++i) {
        float entry = min(r.next.x, r.next.y);
        if (entry * max(max(horizon, low), 1e-6) > hit || !urpNextHeight(r, size)) break;
        float depth = 1 - atlas.Load(int3(origin + r.cell, 0)).a;
        horizon = max(horizon, (hit - depth) / max(1e-8, entry));
        float h = horizon * cosine;
        if ((h - cosine) * sine > radius * sqrt(h * h + sine * sine)) return 0;
    }
    if (horizon <= 0) return 1;
    float vertical = cosine * horizon;
    float gap = (vertical - cosine) * sine * rsqrt(max(1e-12, vertical * vertical + sine * sine));
    float x = clamp(gap / radius, -1, 1);
    return (acos(x) - x * sqrt(saturate(1 - x * x))) / 3.14159265;
}
#endif
