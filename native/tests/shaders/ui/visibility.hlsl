#include "urp/world_volume.hlsli"
#include "urp/clusters.hlsli"
#include "urp/water_medium.hlsli"
#include "urp/waves.hlsli"
#include "urp/water_transfer.hlsli"
#include "urp/point_shadow.hlsli"
#include "urp/transport.hlsli"
#include "urp/filter_depth.hlsli"
#include "urp/vegetation.hlsli"
#include "urp/foliage_motion.hlsli"
#include "urp/history_lookup.hlsli"
#include "urp/temporal_filter.hlsli"
#include "urp/height_field.hlsli"
#include "urp/fog_depth.hlsli"
#include "urp/fog_transport.hlsli"
#include "urp/scattering.hlsli"
#include "urp/sky_chart.hlsli"
VK_BINDING(3, 2) Texture2D<float> Farthest : register(t3, space2);
VK_BINDING(0, 2) RWStructuredBuffer<float4> Output : register(u0, space2);
VK_BINDING(1, 2) Texture2D<float4> OpticalTotal : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> OpticalMoment : register(t2, space2);

float3 filterAt(int2 pixel, float receiver) {
    return urpOpticalDepth(OpticalTotal.Load(int3(pixel, 0)), OpticalMoment.Load(int3(pixel, 0)), receiver);
}

float beam(float y, float extent) {
    UrpLight source = {float3(3, y, 0), 8 + extent, 0xffffff, 1, 32, extent};
    float3 d = urpLightVector(source, 0);
    return urpLightRadiance(source, dot(d, d)).x;
}

float4 attackRay(float3 center, float extent, uint axis) {
    UrpLight source = {center, 8 + extent, 0xffffff, 1, 1 | 32 | 2048 | axis, extent};
    float3 d = urpLightVector(source, 0);
    return float4(d, urpLightRadiance(source, dot(d, d)).r);
}

float4 disk(float3 p, uint face) {
    UrpLight source = {float3(0, 0, 0), 17, 0xffffff, 3.14159265, 8 | ((face + 1) << 7), 1};
    float3 d = urpLightVector(source, p);
    return float4(normalize(d) * (source.intensity / (.25 + dot(d, d))), source.radius);
}

float visibility(float3 receiver, float3 source) {
    return urpLightPath(receiver, source, true).x;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void CSMain() {
    static const uint slabs[6] = {URP_GLASS, URP_GLASS | 256, URP_GLASS | 512, URP_ICE, URP_HONEY, URP_GEL};
    [loop]
    for (uint i = 0; i < 30; ++i) {
        UrpBoundary slab = urpBoundary(slabs[i / 5], float4(.8, .2, .05, .64), .25 * (i % 5));
        Output[129 + 2 * i] = float4(slab.through, slab.distance);
        Output[130 + 2 * i] = float4(slab.reflection, slab.opacity);
    }
    uint horizontal = 511u << 12;
    Output[90] = attackRay(float3(2, 0, 3), 6, horizontal);
    Output[91] = attackRay(float3(6, 0, 3), 2, 513u << 12);
    Output[92] = attackRay(float3(0, 0, 3), 4, horizontal);
    Output[93] = attackRay(float3(0, 3, 2), 6, (511u << 12) | (511u << 22));
    Output[94] = attackRay(float3(0, 0, 3), 6, 256u << 12 | 224u << 22);
    Output[95] = attackRay(float3(0, 8, 0), 4, horizontal);
    uint2 aFog = uint2(112, 45), leftEdge = uint2(113, 45);
    uint2 rightEdge = uint2(137, 45), bFog = uint2(138, 45);
    UrpBedHit bed;
    float3 originBed = float3(-1, 6, 3);
    bool found = urpFindBed(originBed, float3(0, -1, 0), bed);
    Output[48] = float4(float(found), bed.p);
    UrpBedHit face = bed;
    face.material = 0x8fff8040;
    Output[49] = float4(urpBedAlbedo(OpticalTotal, face, 0), bed.emission);
    face = bed;
    face.p = float3(-.875, 3.5, 3.25);
    Output[56] = float4(urpBedAlbedo(OpticalTotal, face, 0), face.normal.y);
    face.p = float3(.25, .375, 2.75);
    face.normal = float3(1, 0, 0);
    Output[57] = float4(urpBedAlbedo(OpticalTotal, face, .1), face.emission);
    face.normal = float3(0, 0, 1);
    Output[58] = float4(urpBedAlbedo(OpticalTotal, face, 16), face.emission);
    face.normal = float3(-1, 0, 0);
    Output[59] = float4(urpBedAlbedo(OpticalTotal, face, 0), 0);
    face.normal = float3(0, 0, -1);
    float pastSprite = length(urpBedAlbedo(OpticalTotal, face, .1));
    face.material += 1;
    Output[60] = float4(urpBedAlbedo(OpticalTotal, face, .1), pastSprite);
    Output[50] = float4(bed.light, bed.normal.y, float(all(bed.transmission < 1) && bed.transmission.b > bed.transmission.r));
    bool dry = urpFindBed(float3(-2, 6, 3), float3(0, -1, 0), bed);
    bool above = urpFindBed(originBed, float3(0, 1, 0), bed);
    bool far = urpFindBed(float3(-17, 6, 3), float3(0, -1, 0), bed);
    bool empty = urpFindBed(float3(6, 6, 3), float3(0, -1, 0), bed);
    Output[51] = float4(dry, above, far, empty);
    Output[47] = float4(urpFogSlices(urpFogDepth(Farthest, aFog), aFog),
                        urpFogSlices(urpFogDepth(Farthest, leftEdge), leftEdge),
                        urpFogSlices(urpFogDepth(Farthest, rightEdge), rightEdge),
                        urpFogSlices(urpFogDepth(Farthest, bFog), bFog));
    Output[0] = float4(visibility(0, float3(3, 0, 0)),
                       visibility(float3(3, 0, 0), 0),
                       visibility(0, float3(1, 0, 0)),
                       visibility(0, float3(3, 3, 0)));
    Output[1] = float4(visibility(0, float3(0, 0, -3)),
                       visibility(0, 0),
                       beam(0, 4), beam(-2, 2) + beam(2, 2));
    UrpAirSample one = urpAirAt(float3(3, 2, 2));
    UrpAirSample between = urpAirAt(float3(5, 2, 2));
    Output[2] = float4(one.sky, one.block, one.water, one.density);
    Output[3] = float4(between.sky, between.block, between.water, between.density);
    float ior = 1 + .666 * one.water;
    Output[4] = float4(urpDielectric(1, ior), urpDielectric(1, rcp(ior)),
                       urpDielectric(cos(radians(48.5)), ior), urpDielectric(cos(radians(48.7)), ior));
    UrpWaterMedium clear = urpWaterMedium(1, 0);
    Output[5] = float4(urpWaterPath(clear, 16 * one.water, 1, 0), urpWaterPath(clear, 0, 1, 0).x);
    UrpTransport path = {float3(.75, .625, .5), float3(0, .125, .5)};
    float3 surface = float3(2, 3, 4);
    float3 hit = path.S + path.T * surface;
    float3 returnLight = path.S + urpWaterPath(clear, 8, urpThroughInterface(path, hit), 0);
    Output[6] = float4(returnLight, urpThroughInterface(path, 0).x);
    float3 start = float3(-1, 0, 3);
    UrpWaterColumn low = urpColumnAt(start);
    Output[7] = float4(low.tint, low.turbidity);
    Output[8] = float4(low.depth, urpColumnAt(start + float3(0, 2, 0)).depth, urpColumnAt(start + float3(0, 3, 0)).depth, urpColumnAt(start + float3(0, 4, 0)).depth);
    Output[9] = float4(urpColumnAt(start + float3(0, 9, 0)).depth, urpColumnAt(start + float3(0, 16, 0)).depth,
                       urpColumnAt(float3(1, 0, 0)).depth, urpColumnAt(float3(-64, 0, 0)).depth);
    float3 upper = start + float3(0, 4, 0);
    float3 end = upper + float3(0, 12, 0);
    Output[10] = float4(urpLightPath(upper, end, true), urpLightPath(end, upper, true).x);
    float3 lower = float3(-4, 0, 3);
    float3 top = lower + float3(0, 5, 0);
    Output[11] = float4(urpLightPath(lower, top, false), urpLightPath(top, lower, true).x);
    float3 rim = lower + float3(0, 2, 0);
    Output[12] = float4(urpLightPath(rim, rim + float3(.25, 0, 0), true),
                        urpLightPath(rim - float3(0, .4, 0), rim, true).x);
    float3 outside = float3(-64, 0, 0);
    float3 inside = float3(-60, 0, 0);
    Output[13] = float4(urpLightPath(outside, inside, true, .2), urpLightPath(inside, outside, true, .2).x);
    Output[14] = float4(urpLightPath(outside, outside - float3(2, 0, 0), true, .2).x,
                        urpLightPath(outside, float3(64, 0, 0), false).x,
                        urpLightPath(outside, float3(64, 0, 0), true).x,
                        urpLightPath(float3(64, 0, 0), outside, true).x);

    Output[15] = float4(filterAt(int2(0, 0), -15), filterAt(int2(0, 0), -16).r);
    Output[16] = float4(filterAt(int2(0, 0), -24), filterAt(int2(0, 0), -28).b);
    Output[17] = float4(filterAt(int2(0, 0), -32), filterAt(int2(0, 1), 16).g);
    float3 light = float3(.6, .8, 0);
    Output[18] = float4(urpChordOffset(float3(.125, 0, .5), light),
                       urpChordOffset(float3(.875, 1, .5), light),
                       urpChordOffset(float3(.875, 1, .5), -light),
                       urpChordOffset(float3(.125, 0, .5), -light));
    Output[19] = float4(filterAt(int2(1, 1), 24), filterAt(int2(2, 0), -32).g);
    Output[20] = float4(filterAt(int2(3, 0), -32), urpChordOffset(0, float3(0, 1, 0)));
    Output[21] = disk(float3(0, 1, 0), 2);
    Output[22] = disk(float3(0, -2, 0), 3);
    Output[23] = disk(float3(-1, 1, 0), 2);
    Output[24] = disk(float3(-1, 1, 0), 0);
    Output[25] = disk(float3(0, 0, -1), 5);
    Output[26] = disk(float3(2, 0, .00001), 4);
    Output[27] = disk(float3(-.00001, 0, 0), 1);

    float3 up = float3(0, 1, 0);
    UrpWaterTransfer split = urpWetSegment(lower, up, 5, clear);
    UrpWaterTransfer forward = urpWetSegment(start, up, 17, clear);
    UrpWaterTransfer backward = urpWetSegment(start + 17 * up, -up, 17, clear);
    UrpWaterTransfer emptyWater = urpWetSegment(start + 2 * up, up, 1, clear);
    UrpWaterTransfer first = urpWetSegment(start, up, 64, clear, true);
    UrpWaterTransfer layered = urpWetSegment(start - float3(0, 0, 1), up, 12, clear, true);
    UrpWaterTransfer down = urpWetSegment(upper, -up, 6, clear, true);
    UrpWaveExposure wetRoof = urpExposure(start);
    UrpWaveExposure awning = urpExposure(start + float3(.5, 0, .5));
    UrpWaveExposure dryRoof = urpExposure(start + float3(1, 0, 0));
    UrpWaveExposure desert = urpExposure(start - float3(1, 0, 0));
    Output[78] = float4(wetRoof.wind, wetRoof.rain, dryRoof.wind, dryRoof.rain);
    Output[79] = float4(desert.wind, desert.rain, urpExposure(start + up).wind, awning.wind);
    Output[80] = float4(awning.slope, awning.hessian.y, length(wetRoof.hessian));
    UrpWave pulse = (UrpWave)0;
    pulse.displacement.y = 2;
    pulse.gradient = float2(3, 5);
    pulse.hessian = float3(7, 11, 13);
    urpWaveForcing(pulse, awning, 1);
    Output[81] = float4(pulse.displacement.y, pulse.gradient, length(dryRoof.slope));
    Output[82] = float4(pulse.hessian, urpExposure(start - up).wind);
    // A bundle crossing internal Y planes at non-integral distances.
    // Every five-metre segment stays inside the same continuous bath.
    float4 errors = 0;
    [loop]
    for (int i = -20; i <= 20; ++i) {
        float3 sloped = normalize(float3(1, .0263 * i, .21));
        UrpWaterTransfer full = urpWetSegment(float3(-12, 4, 11), sloped, 5, clear, true);
        errors = max(errors, abs(float4(full.through, full.distance) - float4(urpWaterPath(clear, 5, 1, 0), 5)));
    }
    Output[83] = errors;
    UrpFogPath fog = (UrpFogPath)0;
    fog.air = 1;
    fog.throughput = 1;
    float4 fogSource = float4(.2, .45, 1.7, .05);
    float3 extinction = clear.absorption + clear.scattering;
    urpFogInterval(fog, fogSource, 3, 3 * extinction);
    urpFogInterval(fog, fogSource, 5, 5 * extinction);
    Output[84] = float4(fog.source, fog.air);
    Output[85] = float4(fog.throughput, urpFogEnergy(1, 1, 1.5));
    Output[86] = float4(urpFogIntegral(float3(0, 1e-7, 1e-4), exp(-float3(0, 1e-7, 1e-4))),
                        urpFogEnergy(.5, .25, 2));
    uint paletteSlot = urpWaterSlot(uint3(48, 48, 48));
    uint4 missed = 0;
    [loop]
    for (uint tileSample = 0; tileSample < 64; ++tileSample) {
        uint3 offset = uint3(tileSample & 3, tileSample >> 4, (tileSample >> 2) & 3);
        uint3 origin = uint3(48, 60, 60) + offset;
        uint index2 = (tileSample ^ (tileSample >> 5)) & 1;
        uint index4 = (tileSample ^ (tileSample >> 4)) & 3;
        missed.x += urpWaterOpticsWord(origin + uint3(4, 0, 0), paletteSlot) != (index2 ? 0xabcdef01u : 0x12345678u);
        missed.y += urpWaterOpticsWord(origin + uint3(8, 0, 0), paletteSlot) != 0x12345670u + index4;
        missed.z += urpWaterOpticsWord(origin + uint3(12, 0, 0), paletteSlot) != 0xabcdef00u + tileSample;
        missed.w += urpWaterOpticsWord(uint3(60, 48, 48) + offset, paletteSlot) != 0x22446688u;
    }
    Output[88] = float4(missed);
    // DDA spans two palette entries in a single 4x4x4 group. The
    // upward solar leg must agree with the downward viewing leg.
    float3 startCell = float3(52.5, 60.5, 60.5) - urpGridPoint(0);
    [unroll]
    for (int mode = 1; mode <= 3; ++mode) {
        float3 origin = startCell + float3(4 * (mode - 1), 0, 0);
        UrpSubmergedRay toSun = urpWaterExit(origin, up, 4);
        UrpWaterTransfer toEye = urpWetSegment(origin + up * (2.5 + 8.0 / 9), -up, 2.5 + 8.0 / 9, clear);
        Output[95 + mode] = float4(exp(-toSun.opticalDepth) - toEye.through, toSun.distance);
    }
    Output[89] = float4(urpCrest(0xf3bf8080u), urpCrest(0x73f00000u), urpFallTime(1), urpFallTime(19));
    Output[87] = float4(first.exited, layered.exited, down.exited, urpWetSegment(start, up, 1, clear, true).exited);
    Output[74] = float4(first.through, first.distance);
    Output[75] = float4(first.response, down.distance);
    Output[76] = float4(layered.through, layered.distance);
    Output[77] = float4(layered.response, urpWetSegment(start, up, .125, clear, true).distance);
    Output[61] = float4(split.through, split.distance);
    Output[62] = float4(forward.through, forward.distance);
    Output[63] = float4(forward.response, length(backward.through - forward.through));
    Output[64] = float4(backward.response, backward.distance);
    Output[65] = float4(emptyWater.through, emptyWater.distance);
    Output[66] = float4(urpTransmittedWater(lower, top, clear, 5, 1, 0), 0);
    UrpSubmergedRay basin = urpWaterExit(lower, up, 2);
    UrpSubmergedRay deep = urpWaterExit(upper, up, 13);
    UrpSubmergedRay slant = urpWaterExit(lower, float3(-.6, .8, 0), 3);
    UrpSubmergedRay wall = urpWaterExit(lower, float3(.6, .8, 0), 3);
    Output[28] = float4(basin.opticalDepth, basin.distance);
    Output[29] = float4(deep.opticalDepth, deep.distance);
    Output[30] = float4(slant.opticalDepth, slant.distance);
    Output[31] = float4(slant.blocked, wall.blocked, wall.distance, urpWaterExit(rim, up, 1).distance);

    UrpWave wave = (UrpWave)0;
    float3 sun = float3(.8, .6, 0);
    float3 incident = -refract(-sun, up, 1 / 1.333);
    float flat = urpFootprint(urpPortJacobian(wave, 5, up, sun, incident), float3(.01, 0, .01));
    wave.hessian.x = -.06;
    float parallel = urpFootprint(urpPortJacobian(wave, 5, up, sun, incident), float3(.01, 0, .01));
    wave.hessian = wave.hessian.zyx;
    float across = urpFootprint(urpPortJacobian(wave, 5, up, sun, incident), float3(.01, 0, .01));
    Output[32] = float4(flat, parallel, across, urpFootprint(urpPortJacobian(wave, 5, up, up, up), float3(.01, 0, .01)));
    wave.gradient = float2(-.16, .11);
    wave.hessian = float3(.18, -.05, -.09);
    float3 portNormal = normalize(float3(-wave.gradient.x, 1, -wave.gradient.y));
    [unroll]
    for (int angle = 0; angle < 3; ++angle) {
        float3 key = normalize(float3(.52 * angle, 1, -.64));
        float3 refracted = -refract(-key, portNormal, 1 / 1.333);
        Output[99 + angle] = urpPortJacobian(wave, 4.75, portNormal, key, refracted);
    }
    Output[102] = float4(urpFootprint(float4(1, 0, 0, 1), float3(.08, 0, .08)), urpFootprint(float4(0, 0, 0, 1), float3(.0625, 0, .0625)),
                         urpFootprint(0, float3(.25, 0, .25)), urpFootprint(float4(1, 2, 0, -1), float3(.125, 0, .125)));
    [unroll]
    for (uint r = 0; r < 4; ++r) {
        float2 pixel = float2((r & 1) ? 255 : 109, (r & 2) ? 54 : 1);
        float3 path = urpBeamPath(pixel);
        float2 coord = urpBeamUv(path.x, path.y);
        Output[103 + r] = float4(path, length(coord * URP_TRANSMITTANCE_SIZE - .5 - pixel));
        float endHeight = urpRayHeight(path.x, path.y, path.z);
        float closest = urpRayHeight(path.x, path.y, max(0, -path.y * (URP_GROUND + path.x)));
        Output[107 + r] = float4(endHeight, closest, urpSolarSegment(float(r) - 1.5));
    }
    bool ground;
    float nadir = urpAirPath(.00025, -1, ground);
    Output[111] = float4(nadir, ground, urpSolarSegment(0));
    Output[112] = float4(urpSourceIntegral(float3(0, 1e-7, .35), .1), urpTopPath(.01, 1));
    [unroll]
    for (uint k = 0; k < 4; ++k) {
        float h = k == 3 ? 99 : (k == 2 ? 1 : 0);
        float mu = k == 0 ? 1 : -sqrt(urpTangent2(h)) / (URP_GROUND + h);
        float3 column = urpColumnDensity(float3(h, mu, urpTopPath(h, mu)));
        float3 dry = urpAirCoefficients(column, 1).extinction;
        float3 storm = urpAirCoefficients(column, 4).extinction;
        Output[113 + k] = float4(column, storm.x - dry.x);
    }
    [unroll]
    for (uint k = 0; k < 8; ++k) {
        float longitude = k / 7.;
        float2 meridian = normalize(float2(.82, -.24));
        float2 axis = urpSkyAzimuth(longitude, meridian);
        float decoded = urpSkyLongitude(.76 * axis, meridian);
        float elevation = 2 * longitude - 1;
        uint2 extent = uint2(192, 108);
        float2 chart = urpSkyUv(decoded, elevation, extent) * extent;
        float2 row = urpSkyRow(elevation, extent) * extent;
        float2 reconstructed = urpSkyAzimuth((chart.x - .5) / 190, meridian);
        Output[117 + k] = float4(length(reconstructed - axis), chart.x, row.x, chart.y - row.y);
    }
    [unroll]
    for (uint i = 0; i < 4; ++i) {
        float3 key = i == 0 ? up : normalize(float3(.7, 1.55 - .5 * i, -.45));
        float3 axis = i < 2 ? up : portNormal;
        float3 tx = -refract(-key, axis, 1 / 1.333);
        float3 projected = urpProjectedDisk(axis, key, tx);
        float gain = urpFootprint(float4(.45, -.83, .51, -.91), .125 * projected);
        Output[125 + i] = float4(projected, gain);
    }
    uint blade = URP_HERB | (3u << 20);
    float3 calm = float3(54, 0, 0), storm = float3(54.1, 1, 1);
    float3 tip = urpBendOffset(0, blade, 1, 1, 0, calm, 0);
    float3 wind = urpBendOffset(0, blade, 1, 1, 0, storm, 0);
    float3 edge = urpBendOffset(0, blade, 1, 1, 0, storm, float3(50, 0, 0));
    Output[33] = float4(length(urpBendOffset(0, blade, 0, 1, 0, storm, 0)),
                        length(urpBendOffset(0, blade, 1, 0, 0, storm, 0)),
                        length(urpBendOffset(0, URP_LICHEN, 1, 1, 0, storm, 0)),
                        length(urpBendOffset(0, URP_LEAF, 1, 1, 0, storm, float3(0, 0, 65))));
    Output[34] = float4(length(tip - wind), length(urpBendOffset(0, blade, 1, 0, 127, storm, 0)),
                        length(edge.xz) / length(wind.xz), length(urpPackBend(wind - wind)));
    float2 last = urpHalfLightingIndex(float2(640.5, 360.5), int2(641, 361));
    float2 interior = urpHalfLightingIndex(float2(640, 359.5), int2(641, 361));
    Output[35] = float4(last, interior);
    Output[36] = float4(urpHalfLightingIndex(0, 1), urpHalfLightingIndex(float2(5.5, 8.5), int2(640, 360)));
    // The centre between two samples with depths 8 and 32 must never accept depth 20.
    Output[37] = urpHistoryRadiance(OpticalTotal, float2(3, 1.5), int2(4, 2), 8, .1);
    Output[38] = urpHistoryRadiance(OpticalTotal, float2(3, 1.5), int2(4, 2), 20, .1);
    Output[39] = urpHistoryRadiance(OpticalTotal, float2(3.25, 1.5), int2(4, 2), 32, .1);
    // Positive and negative cubic lobes span the step. A lone valid negative
    // lobe cannot contribute if no receiver is present in the centre.
    Output[52] = urpTemporalFootprint(OpticalTotal, float2(3, 1.5), int2(4, 2), 8, 0);
    Output[53] = urpTemporalFootprint(OpticalTotal, float2(3, 1.5), int2(4, 2), 20, 0);
    Output[54] = urpTemporalFootprint(OpticalTotal, float2(3.25, 1.5), int2(4, 2), 32, 0);
    Output[55] = urpTemporalFootprint(OpticalTotal, float2(1, 1.5), int2(4, 2), 8, 0);
    float4 frontMotion = float4(-.25, .125, 8, 0);
    float4 backMotion = float4(0, .03125, 32, 0);
    Output[67] = urpEdgeMotion(backMotion, frontMotion, backMotion, 1, 1);
    Output[68] = urpEdgeMotion(frontMotion, frontMotion, backMotion, 0, 1);
    // Neither boundary belongs to the third surface at depth 20.
    float4 middle = urpEdgeMotion(float4(0, .03125, 20, 0), frontMotion, backMotion, .5, 1);
    Output[69] = float4(middle.xy, urpSurfaceHistory(8, float2(20, middle.z), middle.w),
                         urpSurfaceHistory(32, float2(20, middle.z), middle.w));
    frontMotion.w = 1;
    Output[70] = urpEdgeMotion(backMotion, frontMotion, backMotion, 1, 1);
    float2 surfaces = float2(8, 32);
    Output[71] = float4(urpSurfaceHistory(8, surfaces, 0), urpSurfaceHistory(32, surfaces, .25),
                         urpSurfaceHistory(20, surfaces, 1), urpSurfaceHistory(32, surfaces, 1));
    Output[72] = urpTemporalFootprint(OpticalTotal, float2(3, 1.5), int2(4, 2), surfaces, 1);
    // A torch attached to the positive X side of cell (15,0,0).
    // The eye in the adjacent section has a half-block fractional part.
    int3 section = int3(-30000000, 176, 29999984);
    uint lamp = 232 | (7 << 8) | (7 << 16);
    Output[73] = float4(urpPointOwner(section, lamp, float3(.27, .42, 0)),
                        urpPointOwner(section, lamp, float3(.5, .42, 0)),
                        urpPointOwner(section + int3(16, 0, 0), 0x70707, float3(.5, .42, 0)),
                        urpPointOwner(section, lamp, float3(-.501, .42, 0)));
    Output[40] = float4(urpLightPath(float3(1, .75, 8), float3(3, .75, 8), true).x,
                        urpLightPath(float3(1, 1.25, 8), float3(3, 1.25, 8), true).x,
                        urpLightPath(float3(1, 1, 8), float3(3, 1, 8), true).x,
                        urpLightPath(float3(1, .75, 8), float3(3, .75, 8), false).x);
    float3 a = float3(4, 1, 8), b = float3(7, 1, 8), midGlass = float3(5, 1, 8);
    float3 leftGlass = float3(4.5, 1, 7.75), rightGlass = float3(5.5, 1, 8.25);
    Output[189] = float4(urpLightPath(leftGlass, rightGlass, true), urpLightPath(rightGlass, leftGlass, true).b);
    float3 inner = float3(4.75, 1, 8), other = float3(5.25, 1, 8);
    Output[190] = float4(urpLightPath(inner, other, false), urpLightPath(other, inner, true).g);
    Output[41] = float4(urpLightPath(a, b, true), urpLightPath(b, a, false).b);
    Output[42] = float4(urpLightPath(a, midGlass, true).g, urpLightPath(midGlass, a, false).g,
                        urpLightPath(a, midGlass, true).b, urpLightPath(a, midGlass, true).r);
    Output[43] = float4(urpLightPath(float3(7, 1.25, 7.75), float3(9, 1.25, 7.75), true).x,
                        urpLightPath(float3(7, 1.25, 8.25), float3(9, 1.25, 8.25), true).x,
                        urpLightPath(float3(7, .75, 7.75), float3(9, .75, 7.75), true).x,
                        urpLightPath(float3(7, 1.25, 8.25), float3(9, 1.25, 8.25), false).x);
    int2 origin = int2(0, 2);
    int2 size = int2(4, 1);
    float2 left = float2(.125, .5), right = float2(.875, .5), uv_edge = right, uv_flat = left;
    float aDepth = urpHeightHit(OpticalTotal, origin, size, left, float2(16, 0));
    float bDepth = urpHeightHit(OpticalTotal, origin, size, right, float2(-16, 0));
    Output[44] = float4(aDepth, bDepth, left.x, right.x);
    Output[45] = float4(urpHeightHit(OpticalTotal, origin, size, uv_edge, float2(.25, 0)),
                        urpHeightHit(OpticalTotal, origin, size, uv_flat, 0), uv_edge.x, uv_flat.x);
    Output[46] = float4(urpHeightVisibility(OpticalTotal, origin, size, uv_flat, float2(16, 0), .75, .6),
                        urpHeightVisibility(OpticalTotal, origin, size, uv_flat, float2(-16, 0), .75, .6),
                        urpHeightVisibility(OpticalTotal, origin, size, uv_flat, float2(.5, 0), .75, .6),
                        urpHeightVisibility(OpticalTotal, origin, size, uv_flat, 0, .75, 1));
}
