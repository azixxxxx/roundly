// Unified single-draw-call 64-SDF HLSL shader (SM 5.0) for Roundly
// Supports all MaterialKind values (0..8):
//   0 = Clear
//   1 = Solid
//   2 = Acrylic
//   3 = WindowsBlur
//   4 = MicaEmulated
//   5 = MicaAltEmulated
//   6 = LiquidGlassIos26
//   7 = LiquidGlassIos27
//   8 = Aero7

struct GlassShape {
    float4 rect;          // x, y, width, height (pixels)
    float  cornerRadius;  // px
    float  squircleExp;   // 2.0 = rounded rect/circle, ~4.2 = superellipse squircle
    float  groupId;       // island group ID for smooth-min morphing
    float  flags;         // bit 0: active/hover lift
};

cbuffer GlassParams : register(b0) {
    float2 gViewportSize;
    float2 gCursorPos;
    int    gShapeCount;
    int    gMaterialKind;      // MaterialKind 0..8
    float  gRefraction;
    float  gEdgeWidth;
    float  gDispersion;
    float  gBlur;
    float  gSaturation;
    float  gSmoothK;
    float4 gTintColor;         // rgb + tintOpacity in a
    float  gRimDarkening;
    float  gSpecularIntensity;
    float  gSpecularSharpness;
    float  gFresnel;
    float2 gLightDir;
    float  gTimeSec;
    int    gAeroReflections;
    float4 gBackdropUvRect;    // u0, v0, u1, v1
    float4 gBackdropBgColor;   // fallback background rgb + tiled flag in a (>0.5 => tile)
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
        if (expN <= 2.05f) {
            outside = length(q);
        } else {
            float n = clamp(expN, 2.0f, 16.0f);
            outside = pow(pow(q.x, n) + pow(q.y, n), 1.0f / n);
        }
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

// Shapes are grouped by groupId on CPU; same groupId merges via smin, distinct groups combine via min.
float evalSceneSdf(float2 px, out float outGroupId, out float outFlags) {
    int count = clamp(gShapeCount, 0, 64);
    if (count <= 0) {
        outGroupId = 0.0f;
        outFlags = 0.0f;
        return 1e6f;
    }

    float bestD = 1e6f;
    outGroupId = 0.0f;
    outFlags = 0.0f;

    float curGroupD = 1e6f;
    float curGroupId = gShapes[0].groupId;
    float curGroupFlags = 0.0f;
    bool hasGroup = false;

    [loop]
    for (int i = 0; i < count; ++i) {
        GlassShape s = gShapes[i];
        float2 halfSize = max(s.rect.zw * 0.5f, float2(0.5f, 0.5f));
        float2 center = s.rect.xy + halfSize;
        float d = sdSquircleBox(px - center, halfSize, s.cornerRadius, s.squircleExp);

        if (!hasGroup) {
            curGroupD = d;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
            hasGroup = true;
        } else if (abs(s.groupId - curGroupId) < 0.25f) {
            if (d < curGroupD) {
                curGroupFlags = s.flags;
            }
            curGroupD = (gSmoothK > 0.01f) ? smin(curGroupD, d, gSmoothK) : min(curGroupD, d);
        } else {
            if (curGroupD < bestD) {
                bestD = curGroupD;
                outGroupId = curGroupId;
                outFlags = curGroupFlags;
            }
            curGroupD = d;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
        }
    }

    if (hasGroup && curGroupD < bestD) {
        bestD = curGroupD;
        outGroupId = curGroupId;
        outFlags = curGroupFlags;
    }

    return bestD;
}

float2 evalSdfGradient(float2 px) {
    float g0, f0;
    const float eps = 1.0f;
    float dx = evalSceneSdf(px + float2(eps, 0.0f), g0, f0) - evalSceneSdf(px - float2(eps, 0.0f), g0, f0);
    float dy = evalSceneSdf(px + float2(0.0f, eps), g0, f0) - evalSceneSdf(px - float2(0.0f, eps), g0, f0);
    float2 grad = float2(dx, dy);
    float len = max(length(grad), 1e-4f);
    return grad / len;
}

float3 adjustSaturation(float3 c, float sat) {
    float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    return lerp(float3(luma, luma, luma), c, sat);
}

float hash12(float2 p) {
    float3 p3 = frac(float3(p.xyx) * 0.1031f);
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.x + p3.y) * p3.z);
}

float3 sampleBackdropAt(float2 viewportUv) {
    float2 uv = lerp(gBackdropUvRect.xy, gBackdropUvRect.zw, viewportUv);
    if (gBackdropBgColor.a > 0.5f) {
        uv = frac(uv);
        return gBackdrop.SampleLevel(gSampler, uv, 0).rgb;
    }
    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) {
        return gBackdropBgColor.rgb;
    }
    return gBackdrop.SampleLevel(gSampler, uv, 0).rgb;
}

float3 sampleBlurredBackdrop5(float2 uv, float blurPx) {
    if (blurPx <= 0.25f) {
        return sampleBackdropAt(uv);
    }
    float2 texel = blurPx / max(gViewportSize, float2(1.0f, 1.0f));
    float3 acc = sampleBackdropAt(uv) * 0.40f;
    acc += sampleBackdropAt(uv + float2( texel.x,  texel.y)) * 0.15f;
    acc += sampleBackdropAt(uv + float2(-texel.x,  texel.y)) * 0.15f;
    acc += sampleBackdropAt(uv + float2( texel.x, -texel.y)) * 0.15f;
    acc += sampleBackdropAt(uv + float2(-texel.x, -texel.y)) * 0.15f;
    return acc;
}

float3 sampleBlurredBackdrop9(float2 uv, float blurPx) {
    if (blurPx <= 0.25f) {
        return sampleBackdropAt(uv);
    }
    float2 t1 = (blurPx * 0.55f) / max(gViewportSize, float2(1.0f, 1.0f));
    float2 t2 = (blurPx * 1.15f) / max(gViewportSize, float2(1.0f, 1.0f));
    float3 acc = sampleBackdropAt(uv) * 0.24f;
    acc += sampleBackdropAt(uv + float2( t1.x,  t1.y)) * 0.11f;
    acc += sampleBackdropAt(uv + float2(-t1.x,  t1.y)) * 0.11f;
    acc += sampleBackdropAt(uv + float2( t1.x, -t1.y)) * 0.11f;
    acc += sampleBackdropAt(uv + float2(-t1.x, -t1.y)) * 0.11f;
    acc += sampleBackdropAt(uv + float2( t2.x,  0.0f)) * 0.08f;
    acc += sampleBackdropAt(uv + float2(-t2.x,  0.0f)) * 0.08f;
    acc += sampleBackdropAt(uv + float2( 0.0f,  t2.y)) * 0.08f;
    acc += sampleBackdropAt(uv + float2( 0.0f, -t2.y)) * 0.08f;
    return acc;
}

float4 PSMain(VSOut inp) : SV_Target {
    float2 px = inp.uv * gViewportSize;
    float gid = 0.0f;
    float flags = 0.0f;
    float d = evalSceneSdf(px, gid, flags);

    // Anti-aliased SDF coverage
    float alpha = smoothstep(0.75f, -0.75f, d);
    if (alpha <= 0.001f) {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    float edgeDist = max(-d, 0.0f);
    float edgeT = saturate(1.0f - edgeDist / max(gEdgeWidth, 1.0f));
    float bezelSlope = pow(edgeT, 1.6f);

    // 0 = Clear
    if (gMaterialKind == 0) {
        float clearA = saturate(gTintColor.a) * alpha;
        if (clearA <= 0.001f) {
            return float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        return float4(saturate(gTintColor.rgb) * clearA, clearA);
    }

    // 1 = Solid
    if (gMaterialKind == 1) {
        float solidA = ((gTintColor.a > 0.001f) ? saturate(gTintColor.a) : 1.0f) * alpha;
        float3 col = gTintColor.rgb;
        if (flags > 0.5f) {
            col += 0.05f;
        }
        float rimLine = smoothstep(1.5f, 0.0f, edgeDist) * gSpecularIntensity * 0.15f;
        col += rimLine;
        return float4(saturate(col) * solidA, solidA);
    }

    // 2 = Acrylic
    if (gMaterialKind == 2) {
        float3 col = sampleBlurredBackdrop9(inp.uv, max(gBlur, 8.0f));
        col = adjustSaturation(col, max(gSaturation, 0.0f));
        // Luminosity blend + tint
        float3 tinted = lerp(col, gTintColor.rgb, saturate(gTintColor.a));
        // Subtle Fluent Acrylic procedural noise texture
        float grain = (hash12(floor(px)) - 0.5f) * 0.032f;
        col = tinted + grain;
        // Subtle rim specular & cursor sheen
        float rim = smoothstep(2.0f, 0.0f, edgeDist) * (0.12f + 0.18f * gFresnel);
        float cursorDist = length(px - gCursorPos);
        float cursorGlint = exp(-cursorDist * 0.018f) * gSpecularIntensity * 0.25f;
        col += rim + cursorGlint;
        if (flags > 0.5f) {
            col += 0.05f;
        }
        return float4(saturate(col) * alpha, alpha);
    }

    // 3 = WindowsBlur
    if (gMaterialKind == 3) {
        float3 col = sampleBlurredBackdrop9(inp.uv, max(gBlur, 10.0f));
        col = adjustSaturation(col, max(gSaturation, 0.0f));
        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));
        float rim = smoothstep(1.6f, 0.0f, edgeDist) * 0.08f;
        col += rim;
        if (flags > 0.5f) {
            col += 0.04f;
        }
        return float4(saturate(col) * alpha, alpha);
    }

    // 4 = MicaEmulated, 5 = MicaAltEmulated
    if (gMaterialKind == 4 || gMaterialKind == 5) {
        bool isAlt = (gMaterialKind == 5);
        float blurRadius = isAlt ? max(gBlur, 22.0f) : max(gBlur, 16.0f);
        float3 col = sampleBlurredBackdrop9(inp.uv, blurRadius);
        col = adjustSaturation(col, max(gSaturation, 0.0f) * (isAlt ? 0.90f : 1.05f));
        float baseTintMix = isAlt
            ? clamp(gTintColor.a + 0.20f, 0.55f, 0.94f)
            : clamp(gTintColor.a + 0.10f, 0.45f, 0.90f);
        col = lerp(col, gTintColor.rgb, baseTintMix);
        // Soft top-edge highlight characteristic of Mica surfaces
        float topRim = smoothstep(2.0f, 0.0f, edgeDist) * 0.10f;
        col += topRim;
        if (flags > 0.5f) {
            col += 0.04f;
        }
        return float4(saturate(col) * alpha, alpha);
    }

    // 8 = Aero7 (Windows 7 Aero Glass)
    if (gMaterialKind == 8) {
        float3 col = sampleBlurredBackdrop9(inp.uv, max(gBlur, 5.0f));
        col = adjustSaturation(col, max(gSaturation, 0.0f));
        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));

        // Screen-space diagonal reflection bands
        if (gAeroReflections != 0) {
            float diag = (px.x * 0.65f + px.y * 1.15f) * 0.024f;
            float stripe1 = pow(saturate(sin(diag) * 0.5f + 0.5f), 6.0f) * 0.22f;
            float stripe2 = pow(saturate(sin(diag * 2.3f + 1.1f) * 0.5f + 0.5f), 10.0f) * 0.14f;
            float sheenBand = smoothstep(0.55f, 0.0f, inp.uv.y) * 0.10f;
            col += (stripe1 + stripe2 + sheenBand);
        }

        // Crisp Aero dual border: inner bright glass highlight + outer dark framing line
        float innerGlow = smoothstep(2.6f, 0.9f, edgeDist) * smoothstep(0.0f, 0.9f, edgeDist);
        float outerDark = smoothstep(1.1f, 0.0f, edgeDist);
        col += innerGlow * (0.35f + 0.15f * gSpecularIntensity);
        col *= (1.0f - outerDark * (0.28f + 0.20f * gRimDarkening));

        float cursorDist = length(px - gCursorPos);
        float cursorGlint = exp(-cursorDist * 0.022f) * gSpecularIntensity * 0.22f;
        col += cursorGlint;
        if (flags > 0.5f) {
            col += 0.06f;
        }
        return float4(saturate(col) * alpha, alpha);
    }

    // 6 = LiquidGlassIos26, 7 = LiquidGlassIos27 (default parametric Liquid Glass)
    float2 grad = float2(0.0f, 0.0f);
    float3 col;
    if (bezelSlope > 0.001f) {
        grad = evalSdfGradient(px);
        float2 disp = -grad * bezelSlope * gRefraction / max(gViewportSize, float2(1.0f, 1.0f));
        float dispScale = gDispersion * 0.02f;

        float3 bgR = sampleBlurredBackdrop5(inp.uv + disp * (1.0f + dispScale), gBlur);
        float3 bgG = sampleBlurredBackdrop5(inp.uv + disp, gBlur);
        float3 bgB = sampleBlurredBackdrop5(inp.uv + disp * (1.0f - dispScale), gBlur);
        col = float3(bgR.r, bgG.g, bgB.b);
    } else {
        col = sampleBlurredBackdrop5(inp.uv, gBlur);
    }

    col = adjustSaturation(col, max(gSaturation, 0.0f));
    col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));

    // Rim darkening (prominent in iOS 27 for icon/text legibility)
    float rimDark = saturate(gRimDarkening);
    if (gMaterialKind == 7) {
        // Subtle frosted depth boost + crisp dark rim edge for iOS 27
        float outerRim = smoothstep(3.0f, 0.0f, edgeDist) * 0.12f * rimDark;
        col *= (1.0f - saturate(bezelSlope * rimDark + outerRim));
    } else {
        col *= (1.0f - bezelSlope * rimDark);
    }

    // 3D bezel normal + Fresnel + directional & cursor-reactive specular highlight
    float3 normal = normalize(float3(
        grad * bezelSlope * 1.4f,
        sqrt(saturate(1.0f - bezelSlope * bezelSlope * 0.6f))
    ));
    float3 viewDir = float3(0.0f, 0.0f, 1.0f);
    float fresnelTerm = pow(1.0f - saturate(dot(normal, viewDir)), 3.0f) * gFresnel;

    float2 light2 = (dot(gLightDir, gLightDir) > 1e-4f) ? normalize(gLightDir) : float2(-0.6f, -0.8f);
    float3 light3 = normalize(float3(light2, 0.75f));
    float3 halfVec = normalize(light3 + viewDir);
    float spec = pow(saturate(dot(normal, halfVec)), max(gSpecularSharpness, 1.0f)) * gSpecularIntensity;

    float cursorDist = length(px - gCursorPos);
    float cursorGlint = exp(-cursorDist * 0.025f) * (0.25f + 0.75f * edgeT) * gSpecularIntensity * 0.60f;

    col += (fresnelTerm * 0.35f + spec + cursorGlint) * float3(1.0f, 1.0f, 1.0f);
    if (flags > 0.5f) {
        col += 0.06f;
    }

    return float4(saturate(col) * alpha, alpha);
}
