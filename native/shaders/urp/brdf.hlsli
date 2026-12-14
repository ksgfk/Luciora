#ifndef LUCIORA_URP_BRDF
#define LUCIORA_URP_BRDF
#include "urp/material.hlsli"
#include "urp/energy.hlsli"

static const float URP_FIBRE_SHEEN = .38;
static const float URP_FROST_SHEEN = .25;

float urpFrostSheen(float up, float wetness) {
    return URP_FROST_SHEEN * saturate(up) * wetness;
}

struct UrpSurface {
    float3 albedo;
    float3 f0;
    float roughness;
    float metal;
    float coat;
    float sheen;
    float transmission;
    float occlusion;
    uint optics;
};

float urpPow5(float x) {
    float x2 = x * x;
    return x2 * x2 * x;
}

// Normal-incidence Fresnel from shaderLABS 1.3 conductor optical constants.
float3 urpMetalF0(uint id, float3 tint) {
    const float3 eta[8] = {
        float3(2.9114,2.9497,2.5845), float3(.18299,.42108,1.3734),
        float3(1.3456,.96521,.61722), float3(3.1071,3.1812,2.3230),
        float3(.27105,.67693,1.3164), float3(1.91,1.83,1.44),
        float3(2.3757,2.0847,1.8453), float3(.15943,.14512,.13547)
    };
    const float3 absorption[8] = {
        float3(3.0893,2.9318,2.767), float3(3.4242,2.3459,1.7704),
        float3(7.4746,6.3995,5.3031), float3(3.3314,3.3291,3.135),
        float3(3.6092,2.6248,2.2921), float3(3.51,3.4,3.18),
        float3(4.2655,3.7153,3.1365), float3(3.9291,3.19,2.3808)
    };
    if (id >= 8) return tint;
    float3 n = eta[id], k = absorption[id];
    return tint * ((n - 1) * (n - 1) + k * k) / ((n + 1) * (n + 1) + k * k);
}

// The compact target stores the actual LabPBR green code or an intrinsic
// optical family. This preserves saturated conductors and dark metallic texels
// under both the sun and the deferred local lights.
void urpOptics(inout UrpSurface s, uint code) {
    s.optics = code;
    s.metal = code >= 230 ? 1 : 0;
    float3 color = s.albedo;
    if (code < 230) {
        s.f0 = code / 255.0;
    } else if (code < 238) {
        s.f0 = urpMetalF0(code - 230, color);
    } else if (code <= 243) {
        // The brightest texture channel estimates the exposed metal after
        // surface contamination. Keep the hue in the measured conductor F0.
        float exposure = sqrt(saturate(max(color.r, max(color.g, color.b))));
        float3 conductor = code == 238 ? float3(.56, .57, .58) :
                           code == 239 ? float3(1, .782, .344) : float3(.955, .638, .538);
        if (code >= 240) s.metal = 1 - (code - 240) / 3.0;
        s.f0 = lerp(.04, conductor * exposure, s.metal);
    } else if (code == 244) {
        float chroma = max(color.r, max(color.g, color.b)) - min(color.r, min(color.g, color.b));
        s.metal = smoothstep(.025, .13, chroma);
        s.f0 = lerp(.04, sqrt(color), s.metal);
    } else if (code == 245) {
        s.f0 = lerp(float3(.09, .072, .078), sqrt(color), .72);
    } else if (code < 255) {
        s.metal = (code - 246) * .125;
        s.f0 = lerp(.04, sqrt(color), s.metal);
    } else {
        s.f0 = color;
    }
}

// OrePalette fits these endpoints in the same linear colour space as the atlas SRV.
float urpMineral(float3 c, uint profile) {
    float y = dot(c, float3(.2126, .7152, .0722));
    uint axis = (profile >> 16) & 255;
    float signal = axis == 1 ? 1 - y : axis == 2 ? y : axis == 3 ? c.b - c.r : axis == 4 ? c.r - c.b :
                   axis == 5 ? c.g - c.b : axis == 6 ? c.g - c.r : max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    return smoothstep(float(profile & 255), float((profile >> 8) & 255), 255 * sqrt(saturate(signal)));
}

UrpSurface urpIntrinsic(uint material, float3 albedo, float ao, float wet) {
    uint k = material & 255;
    float oxidation = ((material >> 8) & 3) / 3.0;
    float luminance = dot(albedo, float3(.2126, .7152, .0722));
    uint optics = 10;
    float rough = .84;
    float coat = 0;
    bool leaf = urpFoliage(k);
    if (k == URP_IRON || k == URP_GOLD) {
        optics = k == URP_IRON ? 238 : 239;
        rough = .32;
    } else if (k == URP_GEM) {
        optics = 255;
        rough = .18;
    } else if (k == URP_COPPER) {
        optics = 240 + ((material >> 8) & 3);
        rough = lerp(.29, .78, oxidation);
        coat = (material & 1024) ? 1 : 0;
    } else if (k == URP_ORE) {
        optics = 244;
    } else if (k == URP_NETHERITE) {
        optics = 245;
        rough = .38;
    } else if (k == URP_REDSTONE) {
        rough = .24;
        optics = 20;
        coat = .55;
    } else if (k == URP_POLISHED || k == URP_OBSIDIAN || k == URP_GLAZE) {
        rough = k == URP_OBSIDIAN ? .26 : .45;
        coat = k == URP_GLAZE ? 1 : 0;
    } else if (k == URP_GLASS || k == URP_GEL || k == URP_HONEY || k == URP_ICE || k == URP_AMETHYST) {
        rough = k == URP_AMETHYST ? .23 : .13;
        if (k == URP_ICE) optics = 5;
        coat = k == URP_GEL || k == URP_HONEY ? .7 : 0;
    } else if (k == URP_SCULK) {
        coat = .45;
        rough = .47;
    } else if (k == URP_WIRE) {
        rough = .58;
    } else if (leaf) {
        rough = .53;
        optics = 7;
    }
    float porous = k == URP_WOOD || k == URP_CLOTH || k == 0 ? 1 : 0;
    UrpSurface s = (UrpSurface)0;
    s.albedo = albedo * (1 - .29 * wet * porous);
    urpOptics(s, optics);
    if (k == URP_ORE) rough = lerp(.9, .31, s.metal);
    s.roughness = clamp(lerp(rough + .12 * (.35 - luminance), .16, wet), .085, 1);
    s.coat = max(coat, wet);
    s.sheen = k == URP_CLOTH ? URP_FIBRE_SHEEN : 0;
    s.transmission = leaf ? (3.0 / 7) : k == URP_ICE ? (2.0 / 7) : 0;
    s.occlusion = ao;
    return s;
}

// Correlated Smith visibility. The lighting rig stores irradiance divided by pi.
float urpGgx(float nl, float nv, float nh, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float d = 1 - nh * nh + nh * nh * a2;
    float lambdaV = nl * sqrt(nv * nv * (1 - a2) + a2);
    float lambdaL = nv * sqrt(nl * nl * (1 - a2) + a2);
    return .5 * a2 / max(1e-12, d * d * (lambdaV + lambdaL));
}

// The azimuthal mean of the Burley retroreflection term has a closed
// form. At fixed N.L, N.V, only L.V = nl*nv + sinL*sinV*cos(phi) varies.
// Dividing by this mean redistributes diffuse energy without changing
// the directional albedo of the substrate or breaking reciprocity.
float urpBurley(float nv, float nl, float vl, float roughness) {
    float fv = urpPow5(1 - nv);
    float fl = urpPow5(1 - nl);
    float retro = roughness * (1 + vl) - .5;
    float mean = roughness * (1 + nv * nl) - .5;
    float variance = .5 * roughness * roughness * (1 - nv * nv) * (1 - nl * nl);
    float normalization = (1 + mean * fv) * (1 + mean * fl) + variance * fv * fl;
    return (1 + retro * fv) * (1 + retro * fl) / normalization;
}

// The front interface transmits the complement of the full GGX response,
// including multiple scattering. Account for each crossing and normalize
// by the cosine integral of the escape probability (the ZW LUT channels).
float3 urpSubstrate(float3 f0, float4 view, float4 light) {
    float3 repeated = urpRepeatedFresnel(f0, view.z);
    float3 tv = (1 - f0) * (view.x - view.y) + (1 - repeated) * (1 - view.x);
    float3 tl = (1 - f0) * (light.x - light.y) + (1 - repeated) * (1 - light.x);
    float3 average = (1 - f0) * (view.z - view.w) + (1 - repeated) * (1 - view.z);
    return tv * tl / max(1e-5, average);
}

#include "urp/coat.hlsli"
#include "urp/sheen.hlsli"

float urpCoatAlbedo(float4 energy) {
    return urpEnvironmentResponse(URP_COAT_F0, energy).x;
}

struct UrpResponse {
    float3 diffuse;
    float3 base;
    float coat;
};

UrpResponse urpResponse(UrpSurface s, float nv) {
    UrpResponse response;
    response.coat = 0;
    float cv = 0;
    float4 view = urpEnergy(nv, s.roughness);
    response.base = urpEnvironmentResponse(s.f0, view);
    response.diffuse = (1 - response.base) * s.albedo * (1 - s.metal);
    [branch]
    if (s.coat > 0) {
        cv = urpCoatAlbedo(urpEnergy(nv, URP_COAT_WIDTH));
        float4 weighted = urpWeightedEnergy(nv, s.roughness);
        float4 moment = urpEnergyColumn(128, s.roughness);
        UrpCoatIntegral layer = urpCoatIntegral(s, view, weighted, moment);
        UrpCoatReturn reflected = urpCoatReturn(s, layer, 1, view.xy, weighted.xy);
        UrpCoatReturn mean = urpCoatReturn(s, layer, moment.z, weighted.zw, moment.xy);
        // The same series under uniform illumination. Only the first
        // specular return keeps the incident direction for SSR and IBL.
        float3 average = urpEnvironmentResponse(s.f0, view.zwzw);
        float3 absorption = (1 - average) * (1 - layer.pigment);
        float3 gap = max(1e-5, moment.z - urpBothSides(mean));
        float3 escape = 1 - saturate(absorption * layer.escape / gap);
        float3 internal = urpBothSides(reflected) * escape;
        response.coat = s.coat * cv;
        response.base = lerp(response.base, max(0, response.base - reflected.specular) * (1 - cv), s.coat);
        float3 body = max(0, response.diffuse - reflected.diffuse - reflected.transmitted);
        response.diffuse = lerp(response.diffuse, (body + internal) * (1 - cv), s.coat);
    }
    [branch]
    if (s.sheen > 0) {
        response.base *= 1 - s.sheen;
        response.diffuse = lerp(response.diffuse, urpFabricResponse(s, nv, cv), s.sheen);
    }
    return response;
}

bool urpReflects(float roughness) {
    // Test the same UNORM8 value before and after G-buffer storage.
    return uint(round(roughness * 255)) < 174;
}

float3 urpDirect(UrpSurface s, float3 n, float3 v, float3 l, float coatWidth = URP_COAT_WIDTH) {
    float cosine = dot(n, l);
    bool back = cosine < 0;
    if (back && s.transmission <= 0) return 0;
    float nl = saturate(abs(cosine));
    float nv = max(.001, saturate(dot(n, v)));
    // On the opposite side of a thin sheet, unfold the light direction
    // across the tangent plane. The specular axis now points straight through.
    float3 incoming = back ? reflect(l, n) : l;
    float3 h = urpSafeUnit(v + incoming);
    float nh = saturate(dot(n, h));
    float lh = saturate(dot(incoming, h));
    float3 f = lerp(s.f0, 1, urpPow5(1 - lh));
    float4 view = urpEnergy(nv, s.roughness);
    float4 light = urpEnergy(nl, s.roughness);
    float distribution = urpGgx(nl, nv, nh, s.roughness);
    float3 escape = urpSubstrate(s.f0, view, light);
    float3 pigment = (1 - s.metal) * s.albedo;
    float underneath = 1;
    float crossing = 1;
    float film = 0;
    float3 internal = 0;
    [branch]
    if (s.coat > 0) {
        float4 topView = urpEnergy(nv, coatWidth);
        float4 topLight = urpEnergy(nl, coatWidth);
        // Emitter size broadens the observed highlight, not the material
        // that a photon inside the film encounters on its way back out.
        float cv = urpCoatAlbedo(topView);
        float cl = urpCoatAlbedo(topLight);
        if (coatWidth != URP_COAT_WIDTH) {
            cv = urpCoatAlbedo(urpEnergy(nv, URP_COAT_WIDTH));
            cl = urpCoatAlbedo(urpEnergy(nl, URP_COAT_WIDTH));
        }
        crossing = (1 - cv) * (1 - cl);
        underneath = lerp(1, crossing, s.coat);
        internal = s.coat * crossing * nl * urpCoatBounces(s, view, light, nv, nl, back);
        float fc = lerp(URP_COAT_F0, 1, urpPow5(1 - lh));
        film = s.coat * nl * (urpGgx(nl, nv, nh, coatWidth) * fc +
                              urpMultipleScatter(URP_COAT_F0, topView, topLight.x).x);
    }
    if (back) {
        // Split transmitted flux between a diffuse exit and a forward lobe.
        // The latter uses the Fresnel complement for every scattering order,
        // so both integrate to 1-E(view). The projected disk has variance 1/4
        // per axis. Weighting by the relative squared width also keeps the
        // forward peak finite as the texture approaches mirror smoothness.
        float missed = (1 - view.x) * (1 - light.x) / max(1e-4, 1 - view.z);
        float3 forward = (1 - f) * distribution + (1 - urpRepeatedFresnel(s.f0, view.z)) * missed;
        float alpha = s.roughness * s.roughness;
        float fraction = alpha * alpha / (.25 + alpha * alpha);
        return (1 - s.sheen) * (internal + underneath * pigment * s.transmission * lerp(escape, forward, fraction) * nl);
    }
    float3 specular = distribution * f + urpMultipleScatter(s.f0, view, light.x);
    float burley = urpBurley(nv, nl, dot(v, l), s.roughness);
    float3 diffuse = escape * pigment * (1 - s.transmission);
    float3 base = internal + underneath * (diffuse * burley + specular) * nl;
    [branch]
    if (s.sheen > 0) base = lerp(base, urpFabricLight(s, nv, nl, nh, burley, crossing), s.sheen);
    return film + base;
}
#endif
