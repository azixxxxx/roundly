// Unified single-draw-call 64-SDF HLSL shader (SM 5.0) for Roundly
// Supports all MaterialKind values (0..8) with L2-corrected superellipse SDF,
// fwidth 1px uniform AA, pre-baked half-res blur, 3-layer optical rim, and outer drop shadow.

struct GlassShape {
    float4 rect;          // x, y, width, height (pixels)
    float  cornerRadius;  // px
    float  squircleExp;   // 2.0 = rounded rect/circle, ~4.2 = superellipse squircle
    float  groupId;       // island group ID for smooth-min morphing
    float  flags;         // bit 0: island, bit 5 (32): noBleed shadow suppression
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
    float4 gPrevBackdropUvRect; // u0, v0, u1, v1 for previous wallpaper during crossfade
    float4 gCrossfadeParams;    // x = alpha [0..1], y = prevTiled (>0.5 => tile), z = hasPrev (>0.5)
    float4 gShadowParams;       // x = shadowExtentPx, y = shadowSigmaPx, z = shadowOpacity, w = hasBlurTex (>0.5)
};

StructuredBuffer<GlassShape> gShapes : register(t0);
Texture2D<float4> gBackdrop : register(t1);
Texture2D<float4> gPrevBackdrop : register(t2);
Texture2D<float4> gBlurredBackdrop : register(t3);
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

float sdSquircleL2(float2 p, float2 halfSize, float radius, float expN, out float2 outNrm) {
    float r = clamp(radius, 0.0f, min(halfSize.x, halfSize.y));
    float2 sg = float2(p.x >= 0.0f ? 1.0f : -1.0f, p.y >= 0.0f ? 1.0f : -1.0f);
    float2 q = abs(p) - (halfSize - r);

    if (q.x > 0.0f && q.y > 0.0f) {
        if (expN > 2.05f) {
            float n = clamp(expN, 2.0f, 16.0f);
            float2 qSafe = max(q, float2(1e-5f, 1e-5f));
            float2 qn1 = pow(qSafe, n - 1.0f);
            float f = pow(qn1.x * qSafe.x + qn1.y * qSafe.y, 1.0f / n);
            float2 gr = qn1 * pow(max(f, 1e-4f), 1.0f - n);
            float gl = max(length(gr), 1e-4f);
            outNrm = sg * (gr / gl);
            float raw = f - r;
            return (abs(raw) < 0.5f * r) ? (raw / gl) : raw;
        }
        float l = length(q);
        outNrm = sg * (q / max(l, 1e-4f));
        return l - r;
    }

    outNrm = (q.x > q.y) ? float2(sg.x, 0.0f) : float2(0.0f, sg.y);
    return max(q.x, q.y) - r;
}

float sminBlend(float a, float b, float k, out float outH) {
    if (k <= 0.001f) {
        outH = (a <= b) ? 1.0f : 0.0f;
        return min(a, b);
    }
    outH = saturate(0.5f + 0.5f * (b - a) / k);
    return lerp(b, a, outH) - k * outH * (1.0f - outH);
}

// Single-pass L2 SDF + weighted outward normal (eliminates 4 extra gradient passes).
float evalSceneSdf(float2 px, out float2 outNrm, out float outGroupId, out float outFlags, out float2 outLocalUv) {
    int count = clamp(gShapeCount, 0, 64);
    if (count <= 0) {
        outNrm = float2(0.0f, -1.0f);
        outGroupId = 0.0f;
        outFlags = 0.0f;
        outLocalUv = float2(0.5f, 0.5f);
        return 1e6f;
    }

    float bestD = 1e6f;
    float2 bestNrm = float2(0.0f, -1.0f);
    float2 bestLocalUv = float2(0.5f, 0.5f);
    outGroupId = 0.0f;
    outFlags = 0.0f;

    float curGroupD = 1e6f;
    float2 curGroupNrm = float2(0.0f, -1.0f);
    float2 curGroupLocalUv = float2(0.5f, 0.5f);
    float curGroupId = gShapes[0].groupId;
    float curGroupFlags = 0.0f;
    bool hasGroup = false;

    [loop]
    for (int i = 0; i < count; ++i) {
        GlassShape s = gShapes[i];
        float2 fullSize = max(s.rect.zw, float2(1.0f, 1.0f));
        float2 halfSize = max(fullSize * 0.5f, float2(0.5f, 0.5f));
        float2 center = s.rect.xy + halfSize;
        float2 nrm = float2(0.0f, -1.0f);
        float d = sdSquircleL2(px - center, halfSize, s.cornerRadius, s.squircleExp, nrm);
        float2 localUv = saturate((px - s.rect.xy) / fullSize);

        if (!hasGroup) {
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupLocalUv = localUv;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
            hasGroup = true;
        } else if (abs(s.groupId - curGroupId) < 0.25f) {
            if (d < curGroupD) {
                curGroupFlags = s.flags;
                curGroupLocalUv = localUv;
            }
            float h = 1.0f;
            curGroupD = sminBlend(curGroupD, d, gSmoothK, h);
            float2 mixN = lerp(nrm, curGroupNrm, h);
            float lenN = length(mixN);
            curGroupNrm = (lenN > 1e-4f) ? (mixN / lenN) : curGroupNrm;
        } else {
            if (curGroupD < bestD) {
                bestD = curGroupD;
                bestNrm = curGroupNrm;
                bestLocalUv = curGroupLocalUv;
                outGroupId = curGroupId;
                outFlags = curGroupFlags;
            }
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupLocalUv = localUv;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
        }
    }

    if (hasGroup && curGroupD < bestD) {
        bestD = curGroupD;
        bestNrm = curGroupNrm;
        bestLocalUv = curGroupLocalUv;
        outGroupId = curGroupId;
        outFlags = curGroupFlags;
    }

    outNrm = bestNrm;
    outLocalUv = bestLocalUv;
    return bestD;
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

float3 sampleTexWithRect(Texture2D<float4> tex, float4 uvRect, bool tiled, float2 viewportUv) {
    float2 uv = lerp(uvRect.xy, uvRect.zw, viewportUv);
    if (tiled) {
        uv = frac(uv);
        return tex.SampleLevel(gSampler, uv, 0).rgb;
    }
    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) {
        return gBackdropBgColor.rgb;
    }
    return tex.SampleLevel(gSampler, uv, 0).rgb;
}

float3 sampleBackdropAt(float2 viewportUv) {
    float3 curCol = sampleTexWithRect(gBackdrop, gBackdropUvRect, (gBackdropBgColor.a > 0.5f), viewportUv);
    if (gCrossfadeParams.z > 0.5f && gCrossfadeParams.x < 0.999f) {
        float3 prevCol = sampleTexWithRect(gPrevBackdrop, gPrevBackdropUvRect, (gCrossfadeParams.y > 0.5f), viewportUv);
        return lerp(prevCol, curCol, saturate(gCrossfadeParams.x));
    }
    return curCol;
}

float3 sampleBlurredBackdropFast(float2 uv, float blurPx) {
    if (blurPx <= 0.25f) {
        return sampleBackdropAt(uv);
    }
    if (gShadowParams.w > 0.5f) {
        float3 pre = sampleTexWithRect(gBlurredBackdrop, gBackdropUvRect, (gBackdropBgColor.a > 0.5f), uv);
        if (blurPx < 5.0f) {
            float3 sharp = sampleBackdropAt(uv);
            return lerp(sharp, pre, saturate(blurPx / 5.0f));
        }
        return pre;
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
    if (gShadowParams.w > 0.5f) {
        float3 pre = sampleTexWithRect(gBlurredBackdrop, gBackdropUvRect, (gBackdropBgColor.a > 0.5f), uv);
        if (blurPx < 6.0f) {
            return lerp(sampleBackdropAt(uv), pre, saturate(blurPx / 6.0f));
        }
        return pre;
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

float thinLineBand(float edgeDist, float widthPx, float aa) {
    return saturate((widthPx - edgeDist) / aa + 0.5f) * saturate(edgeDist / aa + 0.5f);
}

float4 PSMain(VSOut inp) : SV_Target {
    float2 px = inp.uv * gViewportSize;
    float2 grad = float2(0.0f, -1.0f);
    float gid = 0.0f;
    float flags = 0.0f;
    float2 localUv = float2(0.5f, 0.5f);
    float d = evalSceneSdf(px, grad, gid, flags, localUv);

    const bool isClear = (gMaterialKind == 0);
    const bool drawPreviewBg = (gCrossfadeParams.w > 0.5f);
    const int shapeFlagBits = int(flags + 0.5f);
    const bool noBleed = ((shapeFlagBits & 32) != 0);
    const float ext = max(gShadowParams.x, 1.5f);

    float aa = clamp(fwidth(d), 0.75f, 1.5f);
    float alpha = saturate(0.5f - d / aa);

    float shadowA = 0.0f;
    if (!isClear && !noBleed && d > 0.0f && d <= ext && gShadowParams.z > 0.001f) {
        float sigma = max(gShadowParams.y, 0.5f);
        shadowA = gShadowParams.z * exp(-(d * d) / (2.0f * sigma * sigma)) * saturate(1.0f - d / ext);
    }

    if (alpha <= 0.001f) {
        if (drawPreviewBg) {
            float3 bgCol = sampleBackdropAt(inp.uv);
            return float4(saturate(bgCol * (1.0f - shadowA)), 1.0f);
        }
        if (shadowA > 0.001f) {
            return float4(0.0f, 0.0f, 0.0f, shadowA);
        }
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    float edgeDist = max(-d, 0.0f);
    float edgeT = saturate(1.0f - edgeDist / max(gEdgeWidth, 1.0f));
    float bezelSlope = pow(edgeT, 1.6f);
    float2 light2 = (dot(gLightDir, gLightDir) > 1e-4f) ? normalize(gLightDir) : float2(-0.6f, -0.8f);
    float rimLightDot = saturate(dot(grad, -light2));

    // 0 = Clear
    if (gMaterialKind == 0) {
        float clearA = saturate(gTintColor.a) * alpha;
        if (drawPreviewBg) {
            float3 bgCol = sampleBackdropAt(inp.uv);
            return float4(lerp(bgCol, saturate(gTintColor.rgb), clearA), 1.0f);
        }
        if (clearA <= 0.001f) {
            return float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        return float4(saturate(gTintColor.rgb) * clearA, clearA);
    }

    float3 col;
    float outAlpha = alpha;

    if (gMaterialKind == 1) {
        // 1 = Solid
        outAlpha = ((gTintColor.a > 0.001f) ? saturate(gTintColor.a) : 1.0f) * alpha;
        col = gTintColor.rgb;
        if ((shapeFlagBits & 1) != 0) col += 0.05f;
        float rimLine = thinLineBand(edgeDist, 1.1f, aa) * (0.08f + 0.14f * rimLightDot) * max(gSpecularIntensity, 0.4f);
        col += rimLine;
    } else if (gMaterialKind == 2) {
        // 2 = Acrylic
        col = sampleBlurredBackdrop9(inp.uv, max(gBlur, 8.0f));
        col = adjustSaturation(col, max(gSaturation, 0.0f));
        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));
        col += (hash12(floor(px)) - 0.5f) * 0.032f;
        float cursorDist = length(px - gCursorPos);
        col += exp(-cursorDist * 0.018f) * gSpecularIntensity * 0.25f;
        if ((shapeFlagBits & 1) != 0) col += 0.05f;
    } else if (gMaterialKind == 3) {
        // 3 = WindowsBlur
        col = sampleBlurredBackdrop9(inp.uv, max(gBlur, 10.0f));
        col = adjustSaturation(col, max(gSaturation, 0.0f));
        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));
        if ((shapeFlagBits & 1) != 0) col += 0.04f;
    } else if (gMaterialKind == 4 || gMaterialKind == 5) {
        // 4 = Mica, 5 = MicaAlt
        bool isAlt = (gMaterialKind == 5);
        float blurRadius = isAlt ? max(gBlur, 22.0f) : max(gBlur, 16.0f);
        col = sampleBlurredBackdrop9(inp.uv, blurRadius);
        col = adjustSaturation(col, max(gSaturation, 0.0f) * (isAlt ? 0.90f : 1.05f));
        float baseTintMix = isAlt
            ? clamp(gTintColor.a + 0.20f, 0.55f, 0.94f)
            : clamp(gTintColor.a + 0.10f, 0.45f, 0.90f);
        col = lerp(col, gTintColor.rgb, baseTintMix);
        if ((shapeFlagBits & 1) != 0) col += 0.04f;
    } else if (gMaterialKind == 8) {
        // 8 = Aero7
        col = sampleBlurredBackdrop9(inp.uv, max(gBlur, 5.0f));
        col = adjustSaturation(col, max(gSaturation, 0.0f));
        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));
        if (gAeroReflections != 0) {
            float diag = (px.x * 0.65f + px.y * 1.15f) * 0.024f;
            float stripe1 = pow(saturate(sin(diag) * 0.5f + 0.5f), 6.0f) * 0.22f;
            float stripe2 = pow(saturate(sin(diag * 2.3f + 1.1f) * 0.5f + 0.5f), 10.0f) * 0.14f;
            float sheenBand = smoothstep(0.55f, 0.0f, inp.uv.y) * 0.10f;
            col += (stripe1 + stripe2 + sheenBand);
        }
        float innerGlow = smoothstep(2.6f, 0.9f, edgeDist) * smoothstep(0.0f, 0.9f, edgeDist);
        float outerDark = smoothstep(1.1f, 0.0f, edgeDist);
        col += innerGlow * (0.35f + 0.15f * gSpecularIntensity);
        col *= (1.0f - outerDark * (0.28f + 0.20f * gRimDarkening));
        float cursorDist = length(px - gCursorPos);
        col += exp(-cursorDist * 0.022f) * gSpecularIntensity * 0.22f;
        if ((shapeFlagBits & 1) != 0) col += 0.06f;
    } else {
        // 6 = LiquidGlassIos26, 7 = LiquidGlassIos27
        if (bezelSlope > 0.001f) {
            float2 disp = -grad * bezelSlope * gRefraction / max(gViewportSize, float2(1.0f, 1.0f));
            float dispScale = gDispersion * 0.02f;
            float3 bgR = sampleBlurredBackdropFast(inp.uv + disp * (1.0f + dispScale), gBlur);
            float3 bgG = sampleBlurredBackdropFast(inp.uv + disp, gBlur);
            float3 bgB = sampleBlurredBackdropFast(inp.uv + disp * (1.0f - dispScale), gBlur);
            col = float3(bgR.r, bgG.g, bgB.b);
        } else {
            col = sampleBlurredBackdropFast(inp.uv, gBlur);
        }
        col = adjustSaturation(col, max(gSaturation, 0.0f));
        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));

        float rimDark = saturate(gRimDarkening);
        if (gMaterialKind == 7) {
            float outerRim = smoothstep(3.0f, 0.0f, edgeDist) * 0.12f * rimDark;
            col *= (1.0f - saturate(bezelSlope * rimDark + outerRim));
        } else {
            col *= (1.0f - bezelSlope * rimDark);
        }

        float3 normal = normalize(float3(
            grad * bezelSlope * 1.4f,
            sqrt(saturate(1.0f - bezelSlope * bezelSlope * 0.6f))
        ));
        float3 viewDir = float3(0.0f, 0.0f, 1.0f);
        float fresnelTerm = pow(1.0f - saturate(dot(normal, viewDir)), 3.0f) * gFresnel;
        float3 light3 = normalize(float3(light2, 0.75f));
        float3 halfVec = normalize(light3 + viewDir);
        float spec = pow(saturate(dot(normal, halfVec)), max(gSpecularSharpness, 1.0f)) * gSpecularIntensity;

        float cursorDist = length(px - gCursorPos);
        float cursorGlint = exp(-cursorDist * 0.025f) * (0.25f + 0.75f * edgeT) * gSpecularIntensity * 0.60f;
        float volumeAxis = saturate(0.5f + dot(localUv - float2(0.5f, 0.5f), light2));
        float bodyDepth = lerp(-0.04f, 0.09f, pow(volumeAxis, 1.5f)) * (0.5f + 0.5f * saturate(gSpecularIntensity));
        col += bodyDepth + (fresnelTerm * 0.35f + spec + cursorGlint) * float3(1.0f, 1.0f, 1.0f);
        if ((shapeFlagBits & 1) != 0) col += 0.03f;
    }

    // Precision 3-layer optical edge polish (outer dark frame + lit rim + subtle inner bevel)
    if (gMaterialKind != 1 && gMaterialKind != 8) {
        float outerDarkRim = thinLineBand(edgeDist, 0.75f, aa) * 0.24f;
        col *= (1.0f - outerDarkRim);
        float litRim = thinLineBand(max(0.0f, edgeDist - 0.35f), 1.05f, aa) *
                       lerp(0.07f, 0.38f, rimLightDot) * clamp(gSpecularIntensity + 0.25f, 0.4f, 1.3f);
        float innerBevel = thinLineBand(max(0.0f, edgeDist - 1.6f), 0.95f, aa) *
                           lerp(0.02f, 0.12f, 1.0f - rimLightDot);
        col += (litRim + innerBevel) * float3(1.0f, 1.0f, 1.0f);
    }

    if (drawPreviewBg) {
        float3 bgCol = sampleBackdropAt(inp.uv);
        float3 composed = lerp(bgCol * (1.0f - shadowA), saturate(col), outAlpha);
        return float4(saturate(composed), 1.0f);
    }

    float finalAlpha = outAlpha + shadowA * (1.0f - outAlpha);
    return float4(saturate(col) * outAlpha, finalAlpha);
}
