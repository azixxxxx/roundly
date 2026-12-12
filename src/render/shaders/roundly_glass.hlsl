// Unified single-draw-call 64-SDF HLSL shader (SM 5.0) for Roundly
// Supports MaterialKind 0..8 over 176 B cbuffer with L2-corrected superellipse SDF,
// fwidth 1px uniform AA, continuous 3-level mip blur pyramid, unified Liquid 26/27 path,
// element-safe non-merging SDF, and clean Acrylic fallback (Aero removed).

struct GlassShape {
    float4 rect;          // x, y, width, height (pixels)
    float  cornerRadius;  // px
    float  squircleExp;   // 2.0 = rounded rect/circle, ~4.2 = superellipse squircle
    float  groupId;       // island group ID for smooth-min morphing
    float  flags;         // bit 0: island, bit 1: element (no smin), bit 5 (32): noBleed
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
    float4 gCrossfadeParams;    // x = alpha [0..1], y = prevTiled (>0.5 => tile), z = hasPrev (>0.5), w = drawPreviewBg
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
    float dist = 0.0f;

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
            dist = (abs(raw) < 0.5f * r) ? (raw / gl) : raw;
        } else {
            float l = length(q);
            outNrm = sg * (q / max(l, 1e-4f));
            dist = l - r;
        }
    } else {
        outNrm = (q.x > q.y) ? float2(sg.x, 0.0f) : float2(0.0f, sg.y);
        dist = max(q.x, q.y) - r;
    }

    return dist;
}

float sminBlend(float a, float b, float k, out float outH) {
    if (k <= 0.001f) {
        outH = (a <= b) ? 1.0f : 0.0f;
        return min(a, b);
    }
    outH = saturate(0.5f + 0.5f * (b - a) / k);
    return lerp(b, a, outH) - k * outH * (1.0f - outH);
}

// Single-pass L2 SDF + weighted outward normal + shape dimensions / orb mask.
// Disables sminBlend when kShapeFlagElement (bit 1) is set so circles/elements never goo-merge.
float evalSceneSdf(
    float2 px,
    out float2 outNrm,
    out float outGroupId,
    out float outFlags,
    out float2 outLocalUv,
    out float2 outShapeSize,
    out float outOrbMask) {
    int count = clamp(gShapeCount, 0, 64);
    if (count <= 0) {
        outNrm = float2(0.0f, -1.0f);
        outGroupId = 0.0f;
        outFlags = 0.0f;
        outLocalUv = float2(0.5f, 0.5f);
        outShapeSize = float2(48.0f, 48.0f);
        outOrbMask = 0.0f;
        return 1e6f;
    }

    float bestD = 1e6f;
    float2 bestNrm = float2(0.0f, -1.0f);
    float2 bestLocalUv = float2(0.5f, 0.5f);
    float2 bestSize = float2(48.0f, 48.0f);
    float bestOrbMask = 0.0f;
    outGroupId = 0.0f;
    outFlags = 0.0f;

    float curGroupD = 1e6f;
    float2 curGroupNrm = float2(0.0f, -1.0f);
    float2 curGroupLocalUv = float2(0.5f, 0.5f);
    float2 curGroupSize = float2(48.0f, 48.0f);
    float curGroupId = gShapes[0].groupId;
    float curGroupFlags = 0.0f;
    float curOrbMask = 0.0f;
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

        float minSide = min(fullSize.x, fullSize.y);
        float maxSide = max(fullSize.x, fullSize.y);
        float aspect = maxSide / max(minSide, 1.0f);
        float rRatio = s.cornerRadius / max(minSide, 1.0f);
        float isCircularArc = smoothstep(0.44f, 0.485f, rRatio) * (1.0f - smoothstep(2.05f, 2.35f, s.squircleExp));
        float shapeOrbMask = (1.0f - smoothstep(1.03f, 1.18f, aspect)) * isCircularArc;

        if (!hasGroup) {
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupLocalUv = localUv;
            curGroupSize = fullSize;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
            curOrbMask = shapeOrbMask;
            hasGroup = true;
        } else if (abs(s.groupId - curGroupId) < 0.25f) {
            int sFlagBits = int(s.flags + 0.5f);
            int curFlagBits = int(curGroupFlags + 0.5f);
            float effK = (((sFlagBits & 2) != 0) || ((curFlagBits & 2) != 0)) ? 0.0f : gSmoothK;
            if (d < curGroupD) {
                curGroupFlags = s.flags;
                curGroupLocalUv = localUv;
                curGroupSize = fullSize;
            }
            float h = 1.0f;
            curGroupD = sminBlend(curGroupD, d, effK, h);
            float2 mixN = lerp(nrm, curGroupNrm, h);
            float lenN = length(mixN);
            curGroupNrm = (lenN > 1e-4f) ? (mixN / lenN) : curGroupNrm;
            curOrbMask = lerp(shapeOrbMask, curOrbMask, h);
        } else {
            if (curGroupD < bestD) {
                bestD = curGroupD;
                bestNrm = curGroupNrm;
                bestLocalUv = curGroupLocalUv;
                bestSize = curGroupSize;
                bestOrbMask = curOrbMask;
                outGroupId = curGroupId;
                outFlags = curGroupFlags;
            }
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupLocalUv = localUv;
            curGroupSize = fullSize;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
            curOrbMask = shapeOrbMask;
        }
    }

    if (hasGroup && curGroupD < bestD) {
        bestD = curGroupD;
        bestNrm = curGroupNrm;
        bestLocalUv = curGroupLocalUv;
        bestSize = curGroupSize;
        bestOrbMask = curOrbMask;
        outGroupId = curGroupId;
        outFlags = curGroupFlags;
    }

    outNrm = bestNrm;
    outLocalUv = bestLocalUv;
    outShapeSize = bestSize;
    outOrbMask = bestOrbMask;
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

float3 sampleTexWithRectLod(Texture2D<float4> tex, float4 uvRect, bool tiled, float2 viewportUv, float mipLod) {
    float2 uv = lerp(uvRect.xy, uvRect.zw, viewportUv);
    float3 outCol = gBackdropBgColor.rgb;
    if (tiled) {
        outCol = tex.SampleLevel(gSampler, frac(uv), mipLod).rgb;
    } else if (uv.x >= 0.0f && uv.x <= 1.0f && uv.y >= 0.0f && uv.y <= 1.0f) {
        outCol = tex.SampleLevel(gSampler, uv, mipLod).rgb;
    }
    return outCol;
}

float3 sampleBackdropAt(float2 viewportUv) {
    float3 curCol = sampleTexWithRectLod(gBackdrop, gBackdropUvRect, (gBackdropBgColor.a > 0.5f), viewportUv, 0.0f);
    if (gCrossfadeParams.z > 0.5f && gCrossfadeParams.x < 0.999f) {
        float3 prevCol = sampleTexWithRectLod(gPrevBackdrop, gPrevBackdropUvRect, (gCrossfadeParams.y > 0.5f), viewportUv, 0.0f);
        curCol = lerp(prevCol, curCol, saturate(gCrossfadeParams.x));
    }
    return curCol;
}

float3 sample9TapWithRect(Texture2D<float4> tex, float4 uvRect, bool tiled, float2 uv, float blurPx) {
    static const float3 kTaps[9] = {
        float3( 0.0f,   0.0f,  0.24f),
        float3( 0.55f,  0.55f, 0.11f),
        float3(-0.55f,  0.55f, 0.11f),
        float3( 0.55f, -0.55f, 0.11f),
        float3(-0.55f, -0.55f, 0.11f),
        float3( 1.15f,  0.0f,  0.08f),
        float3(-1.15f,  0.0f,  0.08f),
        float3( 0.0f,   1.15f, 0.08f),
        float3( 0.0f,  -1.15f, 0.08f)
    };
    float2 scale = blurPx / max(gViewportSize, float2(1.0f, 1.0f));
    float3 acc = float3(0.0f, 0.0f, 0.0f);
    [loop]
    for (int i = 0; i < 9; ++i) {
        acc += sampleTexWithRectLod(tex, uvRect, tiled, uv + kTaps[i].xy * scale, 0.0f) * kTaps[i].z;
    }
    return acc;
}

// Continuous 3-level mip pyramid sampling across sharp -> mip0 -> mip1 -> mip2 at blur levels 0, 3.5, 7.5, 16
float3 samplePyramidBackdrop(float2 uv, float blurPx) {
    float3 curCol;
    bool tiled = (gBackdropBgColor.a > 0.5f);
    if (blurPx <= 0.25f) {
        curCol = sampleBackdropAt(uv);
    } else {
        [branch]
        if (gShadowParams.w > 0.5f) {
            if (blurPx <= 3.5f) {
                float3 sharp = sampleTexWithRectLod(gBackdrop, gBackdropUvRect, tiled, uv, 0.0f);
                float3 m0 = sampleTexWithRectLod(gBlurredBackdrop, gBackdropUvRect, tiled, uv, 0.0f);
                curCol = lerp(sharp, m0, saturate(blurPx / 3.5f));
            } else {
                float lod = (blurPx <= 7.5f)
                    ? ((blurPx - 3.5f) / 4.0f)
                    : (1.0f + saturate((blurPx - 7.5f) / 8.5f));
                curCol = sampleTexWithRectLod(gBlurredBackdrop, gBackdropUvRect, tiled, uv, lod);
            }
        } else {
            curCol = sample9TapWithRect(gBackdrop, gBackdropUvRect, tiled, uv, blurPx);
        }
        [branch]
        if (gCrossfadeParams.z > 0.5f && gCrossfadeParams.x < 0.999f) {
            float3 prevCol = sample9TapWithRect(gPrevBackdrop, gPrevBackdropUvRect, (gCrossfadeParams.y > 0.5f), uv, blurPx);
            curCol = lerp(prevCol, curCol, saturate(gCrossfadeParams.x));
        }
    }
    return curCol;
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
    float2 shapeSize = float2(48.0f, 48.0f);
    float orbMask = 0.0f;
    float d = evalSceneSdf(px, grad, gid, flags, localUv, shapeSize, orbMask);

    const bool isClear = (gMaterialKind == 0);
    const bool drawPreviewBg = (gCrossfadeParams.w > 0.5f);
    const int shapeFlagBits = int(flags + 0.5f);
    const bool noBleed = ((shapeFlagBits & 32) != 0);
    const float ext = max(gShadowParams.x, 1.5f);
    const float dpiScale = clamp(gShadowParams.x / 4.0f, 0.75f, 3.0f);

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
    float2 light2 = (dot(gLightDir, gLightDir) > 1e-4f) ? normalize(gLightDir) : float2(-0.52f, -0.85f);
    float rimLightDot = saturate(dot(grad, light2));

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
    float maxTopRimAlpha = 0.16f;

    float2 primaryUv = inp.uv;
    float primaryBlur = gBlur;
    float edgeT = 0.0f;
    float bezelSlope = 0.0f;
    float refractMagPx = 0.0f;
    float2 dispUv = float2(0.0f, 0.0f);
    float dispScale = 0.0f;

    if (gMaterialKind == 4 || gMaterialKind == 5) {
        primaryBlur = (gMaterialKind == 5) ? max(gBlur, 16.0f) : max(gBlur, 14.0f);
    } else if (gMaterialKind != 1 && gMaterialKind != 2 && gMaterialKind != 3 && gMaterialKind != 8) {
        float minDim = max(min(shapeSize.x, shapeSize.y), 16.0f);
        float effEdgeW = clamp(max(gEdgeWidth, 1.0f) * dpiScale, 2.0f * dpiScale, minDim * 0.45f);
        edgeT = saturate(1.0f - edgeDist / effEdgeW);
        bezelSlope = pow(edgeT, 1.65f);
        float outerLip = pow(edgeT, 2.80f);

        float2 invViewport = 1.0f / max(gViewportSize, float2(1.0f, 1.0f));
        float maxShiftPx = min(minDim * 0.40f, 22.0f * dpiScale);
        refractMagPx = min(bezelSlope * max(gRefraction, 0.0f) * dpiScale, maxShiftPx);
        dispUv = -grad * refractMagPx * invViewport;
        dispScale = clamp(gDispersion, 0.0f, 4.5f) * 0.018f * (0.35f + 0.65f * outerLip);
        if (refractMagPx > 0.15f) {
            primaryUv = saturate(inp.uv + dispUv);
        }
    }

    float3 sampledBg = (gMaterialKind != 1)
        ? samplePyramidBackdrop(primaryUv, primaryBlur)
        : gTintColor.rgb;

    if (gMaterialKind == 1) {
        // 1 = Solid
        outAlpha = ((gTintColor.a > 0.001f) ? saturate(gTintColor.a) : 1.0f) * alpha;
        col = gTintColor.rgb;
        float rimLine = thinLineBand(edgeDist, 1.0f, aa) * (0.04f + 0.08f * rimLightDot) * saturate(gSpecularIntensity);
        col += rimLine;
    } else if (gMaterialKind == 2 || gMaterialKind == 8) {
        // 2 = Acrylic (and 8 = legacy Aero7 -> clean Acrylic fallback, zero Aero glare)
        float3 bg = adjustSaturation(sampledBg, max(gSaturation, 0.0f));
        float bgLuma = dot(bg, float3(0.2126f, 0.7152f, 0.0722f));
        float tintLuma = dot(gTintColor.rgb, float3(0.2126f, 0.7152f, 0.0722f));
        float targetLum = (tintLuma > 0.55f) ? 0.86f : clamp(tintLuma + 0.06f, 0.12f, 0.28f);
        float lumWeight = 0.42f * saturate(0.45f + gTintColor.a * 0.75f);
        float normLuma = lerp(bgLuma, targetLum, lumWeight);
        float3 bgNorm = (bgLuma > 0.004f)
            ? saturate(bg * (normLuma / bgLuma))
            : lerp(gTintColor.rgb, float3(targetLum, targetLum, targetLum), 0.35f);
        col = lerp(bgNorm, gTintColor.rgb, saturate(gTintColor.a));
        col += (hash12(floor(px)) - 0.5f) * 0.014f;
        float cursorDist = length(px - gCursorPos);
        col += exp(-cursorDist / (54.0f * dpiScale)) * gSpecularIntensity * 0.14f;
        maxTopRimAlpha = clamp(0.06f + gSpecularIntensity * 0.95f, 0.05f, 0.16f);
    } else if (gMaterialKind == 3) {
        // 3 = WindowsBlur
        col = adjustSaturation(sampledBg, max(gSaturation, 0.0f));
        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));
        maxTopRimAlpha = clamp(0.06f + gSpecularIntensity * 0.90f, 0.05f, 0.16f);
    } else if (gMaterialKind == 4 || gMaterialKind == 5) {
        // 4 = Mica, 5 = MicaAlt
        bool isAlt = (gMaterialKind == 5);
        col = adjustSaturation(sampledBg, max(gSaturation, 0.0f) * (isAlt ? 0.90f : 1.05f));
        float baseTintMix = isAlt
            ? clamp(gTintColor.a + 0.18f, 0.50f, 0.94f)
            : clamp(gTintColor.a + 0.08f, 0.42f, 0.90f);
        col = lerp(col, gTintColor.rgb, baseTintMix);
        maxTopRimAlpha = clamp(0.05f + gSpecularIntensity * 0.85f, 0.04f, 0.14f);
    } else {
        // 6 = LiquidGlassIos26, 7 = LiquidGlassIos27 (unified continuous path, ZERO jump at 50%)
        col = sampledBg;
        [branch]
        if (refractMagPx > 0.15f && dispScale > 0.002f) {
            [loop]
            for (int ch = 0; ch < 2; ++ch) {
                float signDir = (ch == 0) ? 1.0f : -1.0f;
                float3 chSample = samplePyramidBackdrop(saturate(inp.uv + dispUv * (1.0f + signDir * dispScale)), primaryBlur);
                if (ch == 0) col.r = chSample.r;
                else col.b = chSample.b;
            }
        }

        col = adjustSaturation(col, max(gSaturation, 0.0f));

        // Subtle luminosity readability stabilization for high-opacity dark frost (0% crystal unaffected)
        float bgLuma = dot(col, float3(0.2126f, 0.7152f, 0.0722f));
        float tintLuma = dot(gTintColor.rgb, float3(0.2126f, 0.7152f, 0.0722f));
        float frostDensity = saturate((gTintColor.a - 0.12f) / 0.46f);
        if (tintLuma < 0.45f && frostDensity > 0.01f && bgLuma > 0.35f) {
            float targetL = lerp(bgLuma, 0.24f, frostDensity * 0.62f);
            col *= (targetL / max(bgLuma, 1e-4f));
        }

        col = lerp(col, gTintColor.rgb, saturate(gTintColor.a));
        col *= (1.0f - bezelSlope * saturate(gRimDarkening));

        float3 normal = normalize(float3(
            grad * bezelSlope * 1.15f,
            sqrt(saturate(1.0f - bezelSlope * bezelSlope * 0.55f))
        ));
        float3 viewDir = float3(0.0f, 0.0f, 1.0f);
        float fresnelTerm = pow(1.0f - saturate(dot(normal, viewDir)), 3.0f) * gFresnel;
        float3 light3 = normalize(float3(light2, 0.75f));
        float3 halfVec = normalize(light3 + viewDir);
        float spec = pow(saturate(dot(normal, halfVec)), max(gSpecularSharpness, 1.0f)) * gSpecularIntensity;

        float cursorDist = length(px - gCursorPos);
        float cursorGlint = exp(-cursorDist / (42.0f * dpiScale)) * (0.20f + 0.80f * edgeT) * gSpecularIntensity * 0.32f;
        float volumeAxis = saturate(0.5f + dot(localUv - float2(0.5f, 0.5f), light2));
        float bodyDepth = lerp(-0.04f, 0.09f, pow(volumeAxis, 1.5f)) * (0.5f + 0.5f * saturate(gSpecularIntensity));
        col += bodyDepth + (fresnelTerm * 0.28f + spec + cursorGlint) * float3(0.97f, 0.99f, 1.0f);

        maxTopRimAlpha = (orbMask > 0.5f)
            ? clamp(0.10f + 0.55f * gSpecularIntensity, 0.08f, 0.32f)
            : clamp(0.12f + 0.62f * gSpecularIntensity, 0.10f, 0.44f);
    }

    // Unified 1-physical-px directional specular rim + subtle dark outer hairline (matched to T1)
    if (gMaterialKind != 1) {
        float px1 = max(1.0f, dpiScale);
        float outerDarkRim = thinLineBand(edgeDist, 0.80f * px1, aa) * 0.18f;
        col *= (1.0f - outerDarkRim);
        float oppDot = saturate(dot(grad, -light2));
        float rimStr = lerp(maxTopRimAlpha * 0.22f, maxTopRimAlpha, max(rimLightDot, oppDot * 0.25f));
        float litRim = thinLineBand(max(0.0f, edgeDist - 0.35f * px1), px1, aa) * rimStr;
        col += litRim * float3(0.97f, 0.99f, 1.0f);
    }

    if (drawPreviewBg) {
        float3 bgCol = sampleBackdropAt(inp.uv);
        float3 composed = lerp(bgCol * (1.0f - shadowA), saturate(col), outAlpha);
        return float4(saturate(composed), 1.0f);
    }

    float finalAlpha = outAlpha + shadowA * (1.0f - outAlpha);
    return float4(saturate(col) * outAlpha, finalAlpha);
}
