// Unified single-pass SDF Liquid Glass + Aero 7 HLSL shader (SM 5.0)

struct GlassShape {
    float4 rect;          // x, y, width, height (pixels)
    float  cornerRadius;  // px
    float  squircleExp;   // 2.0 = rounded rect/circle, ~4.2 = Apple squircle
    float  groupId;       // island group ID for smooth-min morph
    float  flags;         // bit 0: active/hover boost
};

cbuffer GlassParams : register(b0) {
    float2 gViewportSize;
    float2 gCursorPos;
    int    gShapeCount;
    int    gPresetMode;       // 0 = iOS 26, 1 = iOS 27, 2 = Aero 7
    float  gRefraction;
    float  gEdgeWidth;
    float  gDispersion;
    float  gBlur;
    float  gSaturation;
    float  gSmoothK;
    float4 gTintColor;        // rgb + tintOpacity in a
    float  gRimDarkening;
    float  gSpecularIntensity;
    float  gSpecularSharpness;
    float  gFresnel;
    float2 gLightDir;
    float  gTimeSec;
    float  gPad0;
};

StructuredBuffer<GlassShape> gShapes : register(t0);
Texture2D<float4> gBackdrop : register(t1);
SamplerState gSampler : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    return o;
}

float sdSquircleBox(float2 p, float2 halfSize, float radius, float expN) {
    float r = clamp(radius, 0.0f, min(halfSize.x, halfSize.y));
    float2 q = abs(p) - (halfSize - r);
    float outside;
    if (q.x > 0.0f && q.y > 0.0f) {
        float n = max(expN, 2.0f);
        outside = pow(pow(q.x, n) + pow(q.y, n), 1.0f / n);
    } else {
        outside = length(max(q, 0.0f));
    }
    return min(max(q.x, q.y), 0.0f) + outside - r;
}

float smin(float a, float b, float k) {
    if (k <= 0.001f) return min(a, b);
    float h = saturate(0.5f + 0.5f * (b - a) / k);
    return lerp(b, a, h) - k * h * (1.0f - h);
}

float2 evalSceneSdf(float2 px, out float outGroupId, out float outFlags) {
    float bestD = 1e6f;
    outGroupId = 0.0f;
    outFlags = 0.0f;

    [loop]
    for (int i = 0; i < gShapeCount; ++i) {
        GlassShape s = gShapes[i];
        float2 halfSize = s.rect.zw * 0.5f;
        float2 center = s.rect.xy + halfSize;
        float d = sdSquircleBox(px - center, halfSize, s.cornerRadius, s.squircleExp);

        if (i == 0) {
            bestD = d;
            outGroupId = s.groupId;
            outFlags = s.flags;
        } else if (abs(s.groupId - outGroupId) < 0.25f && gSmoothK > 0.01f) {
            float merged = smin(bestD, d, gSmoothK);
            if (d < bestD) outFlags = s.flags;
            bestD = merged;
        } else {
            if (d < bestD) {
                bestD = d;
                outGroupId = s.groupId;
                outFlags = s.flags;
            }
        }
    }
    return float2(bestD, outGroupId);
}

float3 adjustSaturation(float3 c, float sat) {
    float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    return lerp(float3(luma, luma, luma), c, sat);
}

float3 sampleBlurredBackdrop(float2 uv, float blurPx) {
    if (blurPx <= 0.25f) {
        return gBackdrop.SampleLevel(gSampler, uv, 0).rgb;
    }
    float2 texel = blurPx / gViewportSize;
    float3 acc = gBackdrop.SampleLevel(gSampler, uv, 0).rgb * 0.40f;
    acc += gBackdrop.SampleLevel(gSampler, uv + float2( texel.x,  texel.y), 0).rgb * 0.15f;
    acc += gBackdrop.SampleLevel(gSampler, uv + float2(-texel.x,  texel.y), 0).rgb * 0.15f;
    acc += gBackdrop.SampleLevel(gSampler, uv + float2( texel.x, -texel.y), 0).rgb * 0.15f;
    acc += gBackdrop.SampleLevel(gSampler, uv + float2(-texel.x, -texel.y), 0).rgb * 0.15f;
    return acc;
}

float4 PSMain(VSOut inp) : SV_Target {
    float2 px = inp.uv * gViewportSize;
    float gid = 0.0f;
    float flags = 0.0f;
    float d = evalSceneSdf(px, gid, flags).x;

    // Anti-aliased SDF coverage
    float alpha = smoothstep(0.75f, -0.75f, d);
    if (alpha <= 0.001f) {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    // Finite-difference SDF gradient for bezel normal
    float g0, f0;
    const float eps = 1.0f;
    float dx = evalSceneSdf(px + float2(eps, 0.0f), g0, f0).x - evalSceneSdf(px - float2(eps, 0.0f), g0, f0).x;
    float dy = evalSceneSdf(px + float2(0.0f, eps), g0, f0).x - evalSceneSdf(px - float2(0.0f, eps), g0, f0).x;
    float2 grad = float2(dx, dy);
    float gradLen = max(length(grad), 1e-4f);
    grad /= gradLen;

    float edgeDist = max(-d, 0.0f);
    float edgeT = saturate(1.0f - edgeDist / max(gEdgeWidth, 1.0f));
    float bezelSlope = pow(edgeT, 1.6f);

    float3 col;
    if (gPresetMode == 2) {
        // Windows 7 Aero Glass: blur + tint + screen-space diagonal reflection bands + crisp dual border
        col = sampleBlurredBackdrop(inp.uv, max(gBlur, 4.0f));
        col = adjustSaturation(col, gSaturation);
        col = lerp(col, gTintColor.rgb, gTintColor.a);

        float diag = (px.x * 0.65f + px.y * 1.15f) * 0.025f;
        float stripe = pow(saturate(sin(diag) * 0.5f + 0.5f), 6.0f) * 0.22f
                     + pow(saturate(sin(diag * 2.3f + 1.1f) * 0.5f + 0.5f), 10.0f) * 0.14f;
        col += stripe;

        float innerGlow = smoothstep(2.5f, 0.8f, edgeDist) * smoothstep(0.0f, 0.9f, edgeDist);
        float outerDark = smoothstep(1.2f, 0.0f, edgeDist);
        col += innerGlow * 0.35f;
        col *= (1.0f - outerDark * 0.30f);
    } else {
        // iOS 26 / iOS 27 parametric Liquid Glass
        float2 disp = -grad * bezelSlope * gRefraction / gViewportSize;
        float dispScale = gDispersion * 0.02f;

        float3 bgR = sampleBlurredBackdrop(inp.uv + disp * (1.0f + dispScale), gBlur);
        float3 bgG = sampleBlurredBackdrop(inp.uv + disp, gBlur);
        float3 bgB = sampleBlurredBackdrop(inp.uv + disp * (1.0f - dispScale), gBlur);
        col = float3(bgR.r, bgG.g, bgB.b);

        col = adjustSaturation(col, gSaturation);
        col = lerp(col, gTintColor.rgb, gTintColor.a);

        // Rim darkening (prominent in iOS 27 for text/icon readability)
        col *= (1.0f - bezelSlope * gRimDarkening);

        // 3D bezel normal + Fresnel + directional & cursor specular highlight
        float3 normal = normalize(float3(grad * bezelSlope * 1.4f, sqrt(saturate(1.0f - bezelSlope * bezelSlope * 0.6f))));
        float3 viewDir = float3(0.0f, 0.0f, 1.0f);
        float fresnelTerm = pow(1.0f - saturate(dot(normal, viewDir)), 3.0f) * gFresnel;

        float3 light3 = normalize(float3(gLightDir, 0.75f));
        float3 halfVec = normalize(light3 + viewDir);
        float spec = pow(saturate(dot(normal, halfVec)), max(gSpecularSharpness, 1.0f)) * gSpecularIntensity;

        float cursorDist = length(px - gCursorPos);
        float cursorGlint = exp(-cursorDist * 0.025f) * (0.25f + 0.75f * edgeT) * gSpecularIntensity * 0.6f;

        col += (fresnelTerm * 0.35f + spec + cursorGlint) * float3(1.0f, 1.0f, 1.0f);
        if (flags > 0.5f) {
            col += 0.06f; // subtle hover/active lift
        }
    }

    return float4(saturate(col) * alpha, alpha);
}
