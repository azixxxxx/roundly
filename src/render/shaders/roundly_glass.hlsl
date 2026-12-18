// Unified single-draw-call 64-SDF HLSL shader (SM 5.0) for Roundly
// Supports Material-First Liquid Glass, Mica, Mica Alt, Acrylic, Blur, Solid, and Clear
// over a 288 B float4-aligned cbuffer with 48 B precomputed SDF shapes, 4-level blur mip pyramid,
// full-monitor Mica microtexture, physical Snell rim refraction (0.15 / 0.85), twin-pole Fresnel,
// ITU-R BT.709 Luminosity + Tint with linear contrast bounds, and exact 1-phys-px AA outline.

struct GlassShape {
    float4 rect;          // x, y, width, height (pixels)
    float  cornerRadius;  // clamped radius (pixels)
    float  squircleExp;   // 2.0 = rounded rect/circle, ~4.2 = superellipse squircle
    float  groupId;       // island group ID for smooth-min morphing
    float  flags;         // bit 0: island, bit 1: element (no smin), bit 5 (32): noBleed
    float2 center;        // precomputed rect.xy + 0.5 * rect.zw
    float2 innerHalf;     // precomputed halfSize - cornerRadius
    float2 invSize;       // precomputed 1.0 / max(rect.zw, 1.0)
    float  orbMask;       // precomputed circular button mask [0..1]
    float  minSide;       // precomputed min(width, height)
};

cbuffer GlassParams : register(b0) {
    float2 gViewportSize;
    float2 gCursorPos;
    int    gShapeCount;
    int    gMaterialKind;       // MaterialKind 0..8
    float  gRefraction;
    float  gEdgeWidth;
    float  gDispersion;
    float  gBlur;
    float  gSaturation;
    float  gSmoothK;
    float4 gTintColor;          // rgb + tintOpacity in a
    float  gRimDarkening;
    float  gSpecularIntensity;
    float  gSpecularSharpness;
    float  gFresnel;
    float2 gLightDir;
    float  gTimeSec;
    float  gDpiScale;
    float4 gBackdropUvRect;     // u0, v0, u1, v1
    float4 gBackdropBgColor;    // fallback background rgb + tiled flag in a (>0.5 => tile)
    float4 gPrevBackdropUvRect; // u0, v0, u1, v1 for previous wallpaper during crossfade
    float4 gCrossfadeParams;    // x = alpha [0..1], y = prevTiled (>0.5), z = hasPrev (>0.5), w = drawPreviewBg
    float4 gShadowParams;       // x = shadowExtentPx, y = shadowSigmaPx, z = shadowOpacity, w = hasBlurTex (>0.5)
    float4 gResolvedTint;       // Material-First resolved sRGB tint rgb + tintOpacity in a
    float4 gResolvedStroke;     // Material-First resolved sRGB stroke rgb + strokeOpacity in a
    float4 gMaterialOptics;     // x = luminosityOpacity, y = noiseOpacity, z = minBackgroundY, w = maxBackgroundY
    float4 gAppearanceFlags;    // x = flags bitmask, y = systemLight (0/1), z = hasMicaTex (0/1), w = prevBits (1:mica, 2:blur)
    float4 gMicaUvRect;         // u0, v0, u1, v1 inside full-monitor Mica texture
    float4 gPrevMicaUvRect;     // u0, v0, u1, v1 for previous Mica texture during crossfade
    float4 gMotionOptics;       // x = hover, y = press, z = parallaxDip, w = shaderGlintEnabled (0 when WUC owns glint)
};

StructuredBuffer<GlassShape> gShapes : register(t0);
Texture2D<float4> gBackdrop : register(t1);
Texture2D<float4> gPrevBackdrop : register(t2);
Texture2D<float4> gBlurredBackdrop : register(t3);
Texture2D<float4> gPrevBlurredBackdrop : register(t4);
Texture2D<float4> gMicaTex : register(t5);
Texture2D<float4> gPrevMicaTex : register(t6);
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

float sdSquircleL2Fast(float2 p, float2 innerHalf, float radius, float expN, out float2 outNrm) {
    float2 sg = float2(p.x >= 0.0f ? 1.0f : -1.0f, p.y >= 0.0f ? 1.0f : -1.0f);
    float2 q = abs(p) - innerHalf;
    float dist = 0.0f;

    if (q.x > 0.0f && q.y > 0.0f) {
        if (expN > 2.05f) {
            float n = clamp(expN, 2.0f, 16.0f);
            float2 qSafe = max(q, float2(1e-5f, 1e-5f));
            float2 qn1 = pow(qSafe, n - 1.0f);
            float f = pow(max(qn1.x * qSafe.x + qn1.y * qSafe.y, 1e-5f), 1.0f / n);
            float2 gr = qn1 * pow(max(f, 1e-4f), 1.0f - n);
            float gl = max(length(gr), 1e-4f);
            outNrm = sg * (gr / gl);
            float raw = f - radius;
            dist = (abs(raw) < 0.5f * radius) ? (raw / gl) : raw;
        } else {
            float l = length(q);
            outNrm = sg * (q / max(l, 1e-4f));
            dist = l - radius;
        }
    } else {
        outNrm = (q.x > q.y) ? float2(sg.x, 0.0f) : float2(0.0f, sg.y);
        dist = max(q.x, q.y) - radius;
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

// Single-pass L2 SDF with AABB cull preserving group boundaries, smin neighborhood, and endcap/corner bias.
float evalSceneSdf(
    float2 px,
    float cullLimit,
    out float2 outNrm,
    out float outGroupId,
    out float outFlags,
    out float2 outLocalUv,
    out float outMinSide,
    out float outOrbMask,
    out float outCornerBias,
    out float2 outRectSize) {
    int count = clamp(gShapeCount, 0, 64);
    if (count <= 0) {
        outNrm = float2(0.0f, -1.0f);
        outGroupId = 0.0f;
        outFlags = 0.0f;
        outLocalUv = float2(0.5f, 0.5f);
        outMinSide = 48.0f;
        outOrbMask = 0.0f;
        outCornerBias = 0.0f;
        outRectSize = float2(48.0f, 48.0f);
        return 1e6f;
    }

    float bestD = 1e6f;
    float2 bestNrm = float2(0.0f, -1.0f);
    float2 bestLocalUv = float2(0.5f, 0.5f);
    float bestMinSide = 48.0f;
    float bestOrbMask = 0.0f;
    float bestCornerBias = 0.0f;
    float2 bestRectSize = float2(48.0f, 48.0f);
    outGroupId = 0.0f;
    outFlags = 0.0f;

    float curGroupD = 1e6f;
    float2 curGroupNrm = float2(0.0f, -1.0f);
    float2 curGroupLocalUv = float2(0.5f, 0.5f);
    float curGroupMinSide = 48.0f;
    float2 curGroupRectSize = float2(48.0f, 48.0f);
    float curGroupId = 0.0f;
    float curGroupFlags = 0.0f;
    float curOrbMask = 0.0f;
    float curCornerBias = 0.0f;
    bool hasGroup = false;

    [loop]
    for (int i = 0; i < count; ++i) {
        GlassShape s = gShapes[i];
        float2 offset = px - s.center;
        float2 qShape = abs(offset) - s.innerHalf;
        float2 bq = qShape - s.cornerRadius;
        if (max(bq.x, bq.y) > cullLimit) {
            continue;
        }

        float2 nrm = float2(0.0f, -1.0f);
        float d = sdSquircleL2Fast(offset, s.innerHalf, s.cornerRadius, s.squircleExp, nrm);
        float2 localUv = saturate((px - s.rect.xy) * s.invSize);
        float shapeCornerBias = smoothstep(
            -max(s.minSide * 0.45f, s.cornerRadius + 8.0f),
            max(2.0f, s.cornerRadius * 0.25f),
            min(qShape.x, qShape.y));

        if (!hasGroup) {
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupLocalUv = localUv;
            curGroupMinSide = s.minSide;
            curGroupRectSize = s.rect.zw;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
            curOrbMask = s.orbMask;
            curCornerBias = shapeCornerBias;
            hasGroup = true;
        } else if (abs(s.groupId - curGroupId) < 0.25f) {
            int sFlagBits = int(s.flags + 0.5f);
            int curFlagBits = int(curGroupFlags + 0.5f);
            float effK = (((sFlagBits & 2) != 0) || ((curFlagBits & 2) != 0)) ? 0.0f : gSmoothK;
            bool useShapeFlags = d < curGroupD;
            float h = 1.0f;
            curGroupD = sminBlend(curGroupD, d, effK, h);
            // All dome coordinates must follow the same smooth-min weight as distance. Selecting
            // a local shape by d< creates a visible normal/UV jump at the ownership seam.
            curGroupLocalUv = lerp(localUv, curGroupLocalUv, h);
            curGroupMinSide = lerp(s.minSide, curGroupMinSide, h);
            curGroupRectSize = lerp(s.rect.zw, curGroupRectSize, h);
            if (useShapeFlags) {
                curGroupFlags = s.flags;
            }
            float2 mixN = lerp(nrm, curGroupNrm, h);
            float lenN = length(mixN);
            curGroupNrm = (lenN > 1e-4f) ? (mixN / lenN) : curGroupNrm;
            curOrbMask = lerp(s.orbMask, curOrbMask, h);
            curCornerBias = lerp(shapeCornerBias, curCornerBias, h);
        } else {
            if (curGroupD < bestD) {
                bestD = curGroupD;
                bestNrm = curGroupNrm;
                bestLocalUv = curGroupLocalUv;
                bestMinSide = curGroupMinSide;
                bestOrbMask = curOrbMask;
                bestCornerBias = curCornerBias;
                bestRectSize = curGroupRectSize;
                outGroupId = curGroupId;
                outFlags = curGroupFlags;
            }
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupLocalUv = localUv;
            curGroupMinSide = s.minSide;
            curGroupRectSize = s.rect.zw;
            curGroupId = s.groupId;
            curGroupFlags = s.flags;
            curOrbMask = s.orbMask;
            curCornerBias = shapeCornerBias;
        }
    }

    if (hasGroup && curGroupD < bestD) {
        bestD = curGroupD;
        bestNrm = curGroupNrm;
        bestLocalUv = curGroupLocalUv;
        bestMinSide = curGroupMinSide;
        bestOrbMask = curOrbMask;
        bestCornerBias = curCornerBias;
        bestRectSize = curGroupRectSize;
        outGroupId = curGroupId;
        outFlags = curGroupFlags;
    }

    outNrm = bestNrm;
    outLocalUv = bestLocalUv;
    outMinSide = bestMinSide;
    outOrbMask = bestOrbMask;
    outCornerBias = bestCornerBias;
    outRectSize = bestRectSize;
    return bestD;
}

float luma709(float3 c) {
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

float3 srgbToLinear(float3 c) {
    c = saturate(c);
    float3 lo = c / 12.92f;
    float3 hi = pow(max((c + 0.055f) / 1.055f, float3(1e-5f, 1e-5f, 1e-5f)), 2.4f);
    return lerp(hi, lo, step(c, float3(0.04045f, 0.04045f, 0.04045f)));
}

float3 linearToSrgb(float3 c) {
    c = saturate(c);
    float3 lo = c * 12.92f;
    float3 hi = 1.055f * pow(max(c, float3(1e-5f, 1e-5f, 1e-5f)), 1.0f / 2.4f) - 0.055f;
    return lerp(hi, lo, step(c, float3(0.0031308f, 0.0031308f, 0.0031308f)));
}

float3 clipColor709(float3 c) {
    float l = luma709(c);
    float n = min(c.r, min(c.g, c.b));
    float x = max(c.r, max(c.g, c.b));
    if (n < 0.0f) {
        c = l + (c - l) * (l / max(l - n, 1e-5f));
    }
    if (x > 1.0f) {
        c = l + (c - l) * ((1.0f - l) / max(x - l, 1e-5f));
    }
    return saturate(c);
}

float3 setLum709(float3 c, float targetL) {
    float d = targetL - luma709(c);
    return clipColor709(c + d);
}

float3 adjustSaturation(float3 c, float sat) {
    float luma = luma709(c);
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

// Continuous 4-level mip pyramid sampling across sharp -> mip0..3 at blur levels 0, 3.5, 7.5, 14, 26 phys px.
float3 samplePyramidWithTex(
    Texture2D<float4> sharpTex,
    Texture2D<float4> blurTex,
    float4 uvRect,
    bool tiled,
    bool hasBlur,
    float2 viewportUv,
    float blurPx) {
    float3 result = float3(0.0f, 0.0f, 0.0f);
    if (blurPx <= 0.25f) {
        result = sampleTexWithRectLod(sharpTex, uvRect, tiled, viewportUv, 0.0f);
    } else if (!hasBlur) {
        result = sample9TapWithRect(sharpTex, uvRect, tiled, viewportUv, blurPx);
    } else if (blurPx <= 3.5f) {
        float3 sharp = sampleTexWithRectLod(sharpTex, uvRect, tiled, viewportUv, 0.0f);
        float3 m0 = sampleTexWithRectLod(blurTex, uvRect, tiled, viewportUv, 0.0f);
        result = lerp(sharp, m0, saturate(blurPx / 3.5f));
    } else {
        float lod = 0.0f;
        if (blurPx <= 7.5f) {
            lod = (blurPx - 3.5f) / 4.0f;
        } else if (blurPx <= 14.0f) {
            lod = 1.0f + (blurPx - 7.5f) / 6.5f;
        } else {
            lod = 2.0f + saturate((blurPx - 14.0f) / 12.0f);
        }
        result = sampleTexWithRectLod(blurTex, uvRect, tiled, viewportUv, lod);
    }
    return result;
}

float3 samplePyramidBackdrop(float2 uv, float blurPx) {
    bool tiled = (gBackdropBgColor.a > 0.5f);
    bool hasCurBlur = (gShadowParams.w > 0.5f);
    float3 curCol = samplePyramidWithTex(gBackdrop, gBlurredBackdrop, gBackdropUvRect, tiled, hasCurBlur, uv, blurPx);

    [branch]
    if (gCrossfadeParams.z > 0.5f && gCrossfadeParams.x < 0.999f) {
        int prevBits = int(gAppearanceFlags.w + 0.5f);
        bool hasPrevBlur = ((prevBits & 2) != 0);
        float3 prevCol = samplePyramidWithTex(
            gPrevBackdrop,
            gPrevBlurredBackdrop,
            gPrevBackdropUvRect,
            (gCrossfadeParams.y > 0.5f),
            hasPrevBlur,
            uv,
            blurPx);
        curCol = lerp(prevCol, curCol, saturate(gCrossfadeParams.x));
    }
    return curCol;
}

float3 sampleMicaBackdrop(float2 viewportUv, float fallbackBlurPx) {
    bool hasCurMica = (gAppearanceFlags.z > 0.5f);
    float3 curCol = hasCurMica
        ? sampleTexWithRectLod(gMicaTex, gMicaUvRect, false, viewportUv, 0.0f)
        : samplePyramidWithTex(
              gBackdrop,
              gBlurredBackdrop,
              gBackdropUvRect,
              (gBackdropBgColor.a > 0.5f),
              (gShadowParams.w > 0.5f),
              viewportUv,
              fallbackBlurPx);

    [branch]
    if (gCrossfadeParams.z > 0.5f && gCrossfadeParams.x < 0.999f) {
        int prevBits = int(gAppearanceFlags.w + 0.5f);
        bool hasPrevMica = ((prevBits & 1) != 0);
        bool hasPrevBlur = ((prevBits & 2) != 0);
        float3 prevCol = hasPrevMica
            ? sampleTexWithRectLod(gPrevMicaTex, gPrevMicaUvRect, false, viewportUv, 0.0f)
            : samplePyramidWithTex(
                  gPrevBackdrop,
                  gPrevBlurredBackdrop,
                  gPrevBackdropUvRect,
                  (gCrossfadeParams.y > 0.5f),
                  hasPrevBlur,
                  viewportUv,
                  fallbackBlurPx);
        curCol = lerp(prevCol, curCol, saturate(gCrossfadeParams.x));
    }
    return curCol;
}

float thinLineBand(float edgeDist, float widthPx, float aa) {
    return saturate((widthPx - edgeDist) / aa + 0.5f) * saturate(edgeDist / aa + 0.5f);
}

float4 PSMain(VSOut inp) : SV_Target {
    float2 px = inp.uv * gViewportSize;
    float ext = max(gShadowParams.x, 1.5f);
    float cullLimit = ext + max(gSmoothK, 0.0f) + 2.0f;

    float2 grad = float2(0.0f, -1.0f);
    float gid = 0.0f;
    float flags = 0.0f;
    float2 localUv = float2(0.5f, 0.5f);
    float minDimPx = 48.0f;
    float orbMask = 0.0f;
    float cornerBias = 0.0f;
    float2 rectSizePx = float2(48.0f, 48.0f);
    float d = evalSceneSdf(px, cullLimit, grad, gid, flags, localUv, minDimPx, orbMask, cornerBias, rectSizePx);

    float aa = clamp(fwidth(d), 0.75f, 1.5f);
    float alpha = saturate(0.5f - d / aa);

    const bool drawPreviewBg = (gCrossfadeParams.w > 0.5f);
    const int appBits = int(gAppearanceFlags.x + 0.5f);
    const bool effectsDisabled = ((appBits & 1024) != 0);
    const bool highContrast = ((appBits & 4) != 0);
    const bool transparencyOff = ((appBits & 8) != 0);
    const bool isClear = (gMaterialKind == 0);
    const int shapeFlagBits = int(flags + 0.5f);
    const bool noBleed = ((shapeFlagBits & 32) != 0);
    const float dpiScale = max(gDpiScale, 0.5f);

    if (effectsDisabled) {
        if (drawPreviewBg) {
            return float4(saturate(sampleBackdropAt(inp.uv)), 1.0f);
        }
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    float shadowA = 0.0f;
    if (!isClear && !highContrast && !noBleed && d > 0.0f && d <= ext && gShadowParams.z > 0.001f) {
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

    float3 effTintSrgb = gResolvedTint.rgb;
    float effTintOpacity = saturate(gResolvedTint.a);

    if (highContrast || transparencyOff) {
        float3 solidCol = saturate(effTintSrgb);
        float px1 = 1.0f;
        float strokeAlpha = saturate(gResolvedStroke.a);
        if (strokeAlpha > 0.001f) {
            float strokeBand = thinLineBand(max(0.0f, edgeDist - 0.15f * px1), px1, aa);
            solidCol = lerp(solidCol, saturate(gResolvedStroke.rgb), strokeBand * strokeAlpha);
        }
        if (drawPreviewBg) {
            float3 bgCol = sampleBackdropAt(inp.uv);
            return float4(lerp(bgCol * (1.0f - shadowA), solidCol, alpha), 1.0f);
        }
        float finalAlpha = alpha + shadowA * (1.0f - alpha);
        return float4(solidCol * alpha, finalAlpha);
    }

    // 0 = Clear Minimal
    if (gMaterialKind == 0) {
        float clearA = (effTintOpacity > 0.001f) ? (effTintOpacity * alpha) : 0.0f;
        if (drawPreviewBg) {
            float3 bgCol = sampleBackdropAt(inp.uv);
            return float4(lerp(bgCol, saturate(effTintSrgb), clearA), 1.0f);
        }
        if (clearA <= 0.001f) {
            return float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        return float4(saturate(effTintSrgb) * clearA, clearA);
    }

    // 1 = Solid
    if (gMaterialKind == 1) {
        float outAlpha = ((effTintOpacity > 0.001f) ? effTintOpacity : 1.0f) * alpha;
        float3 solidCol = saturate(effTintSrgb);
        float strokeBand = thinLineBand(max(0.0f, edgeDist - 0.15f), 1.0f, aa);
        solidCol = lerp(solidCol, saturate(gResolvedStroke.rgb), strokeBand * saturate(gResolvedStroke.a));
        if (drawPreviewBg) {
            float3 bgCol = sampleBackdropAt(inp.uv);
            return float4(lerp(bgCol * (1.0f - shadowA), solidCol, outAlpha), 1.0f);
        }
        float finalAlpha = outAlpha + shadowA * (1.0f - outAlpha);
        return float4(solidCol * outAlpha, finalAlpha);
    }

    const bool isLiquid = (gMaterialKind != 2 && gMaterialKind != 3 && gMaterialKind != 4 && gMaterialKind != 5 && gMaterialKind != 8);
    const bool isMica = (gMaterialKind == 4 || gMaterialKind == 5);
    const bool isAcrylic = (gMaterialKind == 2 || gMaterialKind == 8);
    const bool isBlur = (gMaterialKind == 3);

    float2 primaryUv = inp.uv;
    float primaryBlur = gBlur;
    float edgeT = 0.0f;
    float uLens = 0.0f;
    float frostT = 0.0f;
    float edgeDistDip = 0.0f;
    float3 domeN = float3(0.0f, 0.0f, 1.0f);
    float2 shiftPx = float2(0.0f, 0.0f);
    float2 invVp = 1.0f / max(gViewportSize, float2(1.0f, 1.0f));

    // C1: broad zero-slope-center dome coordinates from localUv. Radial for circles,
    // transverse across the short axis for long shapes with a smooth radial transition at the ends.
    float domeQ = 0.0f;
    float2 domeDir = float2(0.0f, 0.0f);
    {
        float2 rectPx = max(rectSizePx, float2(1.0f, 1.0f));
        float2 localPx = (localUv - 0.5f) * rectPx;
        float halfShort = 0.5f * min(rectPx.x, rectPx.y);
        float halfLong = 0.5f * max(rectPx.x, rectPx.y);
        float safeHalfShort = max(halfShort, 1e-3f);
        bool wide = (rectPx.x >= rectPx.y);
        float pShort = wide ? localPx.y : localPx.x;
        float pLong = wide ? localPx.x : localPx.y;
        float2 shortAxis = wide ? float2(0.0f, 1.0f) : float2(1.0f, 0.0f);
        float radialLen = length(localPx);
        float2 radialDir = (radialLen > 1e-4f) ? (localPx / radialLen) : float2(0.0f, 0.0f);
        float qRad = saturate(radialLen / safeHalfShort);
        float qShort = saturate(abs(pShort) / safeHalfShort);
        float2 dirShort = shortAxis * ((pShort >= 0.0f) ? 1.0f : -1.0f);
        bool isRadial = (orbMask > 0.5f) || (halfLong <= halfShort * 1.02f);
        float endStart = saturate((halfLong - halfShort) / max(halfLong, 1e-3f));
        float endT = isRadial ? 1.0f : smoothstep(endStart, 1.0f, abs(pLong) / max(halfLong, 1e-3f));
        domeQ = saturate(lerp(qShort, qRad, endT));
        float2 mixedDir = lerp(dirShort, radialDir, endT);
        float mixedLen = length(mixedDir);
        domeDir = (mixedLen > 1e-4f) ? (mixedDir / mixedLen) : float2(0.0f, 0.0f);
    }
    // Profile 4*q*(1-q^2): zero slope at center and at the edge, max 1.5396 at q = 1/sqrt(3).
    float domeProfile = 4.0f * domeQ * (1.0f - domeQ * domeQ);

    if (isLiquid) {
        float minDimDip = max(minDimPx, 16.0f) / dpiScale;
        edgeDistDip = edgeDist / dpiScale;
        float opticalStrength = saturate(gRefraction);
        frostT = saturate(max((gBlur - 1.2f) / 8.8f, (effTintOpacity - 0.08f) / 0.30f));

        // C2: normalized deviation of gEdgeWidth from the current preset range [8..12] DIP, bounded to +/-15%.
        float edgeDev = clamp((clamp(gEdgeWidth, 8.0f, 12.0f) - 10.0f) / 2.0f, -1.0f, 1.0f);
        float wDip = clamp(minDimDip * (orbMask > 0.5f ? 0.18f : 0.20f), 6.0f, 9.5f) * (1.0f + 0.15f * edgeDev);
        wDip = clamp(wDip, 6.0f, 9.5f);
        uLens = saturate(1.0f - edgeDistDip / wDip);
        edgeT = uLens;

        // C1: dome amplitude 0.3-0.8 DIP at Frost 35%, weakening toward 100%.
        float domeAmpBaseDip = 0.60f * (1.0f - 0.55f * smoothstep(0.45f, 1.0f, frostT));
        float domeSlopeMax = domeAmpBaseDip / (0.324f * max(wDip, 1.0f) * 1.5396f);

        float qLens = max(1.0f - uLens * uLens * uLens, 1e-4f);
        float rLens = pow(qLens, 1.0f / 3.0f);
        float hDip = wDip * (0.15f + 0.85f * rLens);
        float slopeBevel = 0.85f * uLens * uLens / (rLens * rLens);
        float2 slopeVec = grad * slopeBevel + domeDir * (domeSlopeMax * domeProfile);
        slopeVec *= (1.0f - 0.55f * saturate(gMotionOptics.y));
        domeN = normalize(float3(slopeVec, 1.0f));
        float slopeLen = length(slopeVec);

        if (opticalStrength > 1e-4f && slopeLen > 1e-5f) {
            float3 rayT = refract(float3(0.0f, 0.0f, -1.0f), domeN, 1.0f / 1.48f);
            float rayLen = length(rayT.xy);
            float rawShiftDip = rayLen * hDip / max(-rayT.z, 0.1f);
            float limitDip = 0.22f * minDimDip;
            float2 lensDir = (rayLen > 1e-6f) ? (rayT.xy / rayLen) : float2(0.0f, 0.0f);
            float shiftDip = clamp(rawShiftDip * opticalStrength, -limitDip, limitDip);
            shiftPx = lensDir * (shiftDip * dpiScale);
            // NEVER saturate primaryUv before gBackdropUvRect mapping so 48px blur margin is preserved.
            primaryUv = inp.uv + shiftPx * invVp;
        }
        float motionParallaxPx = saturate(gMotionOptics.z) * dpiScale * saturate(gMotionOptics.x);
        if (motionParallaxPx > 0.001f) {
            float2 parDir = (length(domeDir) > 1e-4f) ? domeDir : float2(0.0f, -1.0f);
            primaryUv += parDir * (motionParallaxPx * invVp);
        }

        float midBell = smoothstep(0.08f, 0.25f, frostT) * (1.0f - smoothstep(0.55f, 0.85f, frostT));
        float centerBlurScale = lerp(0.85f, 0.36f, midBell);
        float edgeBlurScale = lerp(1.0f, 1.12f, uLens * uLens);
        primaryBlur = gBlur * lerp(centerBlurScale, edgeBlurScale, smoothstep(0.0f, 0.75f, uLens));
    }

    float blurPhysPx = primaryBlur * dpiScale;
    float3 sampledBg = isMica
        ? sampleMicaBackdrop(inp.uv, (gMaterialKind == 5) ? 26.0f : 22.0f)
        : samplePyramidBackdrop(primaryUv, blurPhysPx);

    if (isLiquid) {
        // C4: dispersion only on the outer bevel, capped at 0.45 physical px (down from 0.55).
        float dispPx = clamp(gDispersion, 0.0f, 0.45f) * smoothstep(0.55f, 0.85f, uLens);
        float shiftLen = length(shiftPx);
        if (dispPx > 0.02f && shiftLen > 0.05f) {
            float2 dispDir = shiftPx / shiftLen;
            float3 rSamp = samplePyramidBackdrop(primaryUv + dispDir * (dispPx * 0.5f * invVp), blurPhysPx);
            float3 bSamp = samplePyramidBackdrop(primaryUv - dispDir * (dispPx * 0.5f * invVp), blurPhysPx);
            sampledBg.r = rSamp.r;
            sampledBg.b = bSamp.b;
        }
    }

    // Composite Material-First Luminosity + Tint + Contrast Bounds strictly in Linear RGB.
    float3 satBgSrgb = adjustSaturation(sampledBg, max(gSaturation, 0.0f) * ((gMaterialKind == 5) ? 0.92f : 1.0f));
    float3 bgLin = srgbToLinear(satBgSrgb);
    float bgY = luma709(bgLin);
    float rimRelax = smoothstep(0.35f, 1.0f, edgeT);
    float effMinY = lerp(gMaterialOptics.z, 0.0f, rimRelax * 0.65f);
    float effMaxY = lerp(gMaterialOptics.w, 1.0f, rimRelax * 0.75f);
    if (bgY > effMaxY && bgY > 1e-4f) {
        bgLin *= (effMaxY / bgY);
    } else if (bgY < effMinY) {
        if (bgY > 1e-4f) {
            bgLin *= (effMinY / bgY);
        } else {
            bgLin = float3(effMinY, effMinY, effMinY);
        }
    }

    float3 tintLin = srgbToLinear(effTintSrgb);
    float lumAlpha = saturate(gMaterialOptics.x);
    float3 lumLin = (lumAlpha > 0.001f) ? lerp(bgLin, setLum709(bgLin, luma709(tintLin)), lumAlpha) : bgLin;
    float3 colLin = lerp(lumLin, tintLin, effTintOpacity);

    if (isAcrylic) {
        float cursorDist = length(px - gCursorPos);
        colLin += exp(-cursorDist / (54.0f * dpiScale)) * gSpecularIntensity * 0.045f;
    } else if (isLiquid) {
        colLin *= (1.0f - pow(max(uLens, 0.0f), 1.5f) * saturate(gRimDarkening));

        float isLightTheme = gAppearanceFlags.y;
        float colLumPre = luma709(colLin);
        float whiteHeadroom = 1.0f - smoothstep(0.55f, 0.95f, colLumPre);
        float spanGain = lerp(0.35f, 1.0f, cornerBias);

        // C3: combine resolver strip-luma flags with local background luminance for reflection/shadow balance.
        bool lumaLightBg = ((appBits & 4096) != 0);
        bool lumaDarkBg = ((appBits & 8192) != 0);
        float localBrightT = smoothstep(0.25f, 0.75f, bgY);
        float reflectTone = lumaLightBg ? max(localBrightT, 0.65f) : (lumaDarkBg ? min(localBrightT, 0.35f) : localBrightT);
        float2 nLat = (length(domeN.xy) > 1e-4f) ? normalize(domeN.xy) : grad;
        float edgeLightEnergy = saturate(gResolvedStroke.a);

        // Dielectric Fresnel (F0 = 0.037) attenuated by bright-surface headroom + frosted ambient scatter
        float fresnelGain = saturate(gFresnel);
        float ndotv = saturate(domeN.z);
        float fresnelDielectric = 0.037f + (1.0f - 0.037f) * pow(max(1.0f - ndotv, 0.0f), 5.0f);
        float envY = (isLightTheme > 0.5f) ? 0.16f : 0.08f;
        float frostScatter = (isLightTheme > 0.5f) ? 0.0f : (0.013f * frostT);
        colLin += fresnelDielectric * envY * fresnelGain * whiteHeadroom + frostScatter;

        // C2/C4: single shared-normal glint lobe; gSpecularSharpness normalized to [14..24].
        float glintBand = smoothstep(0.72f, 0.92f, uLens);
        float3 light3 = normalize(float3(light2, 0.65f));
        float3 half1 = normalize(light3 + float3(0.0f, 0.0f, 1.0f));
        float specSharpDev = clamp((gSpecularSharpness - 19.0f) / 5.0f, -1.0f, 1.0f);
        float specExp = 19.0f + 5.0f * specSharpDev;
        float spec1 = pow(saturate(dot(domeN, half1)), specExp);
        float specMod = saturate(gSpecularIntensity) * (0.4f + 0.6f * fresnelGain);
        float glintMag = spec1 * 0.14f * specMod * glintBand * spanGain * whiteHeadroom;

        // Narrow opposite-edge internal caustic tied to the same shared normal
        float causticBand = smoothstep(0.40f, 0.69f, uLens) * (1.0f - smoothstep(0.76f, 0.94f, uLens));
        float opposite = pow(saturate(dot(nLat, -light2)), 5.0f);
        float causticGain = lerp(0.075f, 0.035f, frostT);
        float tintChroma = max(max(tintLin.r, tintLin.g), tintLin.b) - min(min(tintLin.r, tintLin.g), tintLin.b);
        float3 normTintDir = (tintChroma > 1e-4f)
            ? (normalize(max(tintLin, float3(0.001f, 0.001f, 0.001f))) * 1.732f)
            : float3(1.0f, 1.0f, 1.0f);
        float3 causticColor = lerp(float3(1.0f, 1.0f, 1.0f), normTintDir, (isLightTheme > 0.5f) ? 0.30f : 0.18f);
        float3 caustic = causticColor * (causticBand * opposite * causticGain * spanGain * (0.4f + 0.6f * fresnelGain));

        // Subtle inner meniscus band (~0.25..0.75) using existing pyramid sample
        float meniscusMask = smoothstep(0.20f, 0.45f, uLens) * (1.0f - smoothstep(0.65f, 0.85f, uLens));
        float meniscusGain = ((isLightTheme > 0.5f) ? 0.006f : 0.012f) * meniscusMask * (0.5f + 0.5f * fresnelGain) * whiteHeadroom;
        float3 meniscusCol = lerp(float3(1.0f, 1.0f, 1.0f), saturate(sampledBg), 0.35f) * meniscusGain;

        // C2: soft reflected light 2-4 DIP on the light side, opposite inner shadow 3-6% with smooth falloff.
        float softWidthDip = clamp(lerp(2.4f, 3.6f, reflectTone), 2.0f, 4.0f);
        float softGain = lerp(1.35f, 0.55f, reflectTone);
        float softLight = exp(-edgeDistDip / max(softWidthDip, 1.0f)) * saturate(rimLightDot)
            * edgeLightEnergy * 0.35f * softGain * whiteHeadroom;
        float3 softCol = lerp(float3(1.0f, 1.0f, 1.0f), saturate(sampledBg), 0.25f) * softLight;
        float shadowGain = lerp(0.75f, 1.40f, reflectTone);
        float shadowAmt = clamp(0.045f * shadowGain, 0.03f, 0.06f);
        float shadowMask = exp(-edgeDistDip / 3.0f) * saturate(dot(nLat, -light2));

        float cursorDist = length(px - gCursorPos);
        float cursorGlint = exp(-cursorDist / (42.0f * dpiScale)) * (0.20f + 0.80f * uLens) * gSpecularIntensity * 0.06f * glintBand * saturate(gMotionOptics.w);
        // C4: never sum two strong highlights; keep a single glint source at any moment.
        float glintTotal = max(glintMag, cursorGlint);
        colLin = colLin * (1.0f - shadowAmt * shadowMask) + caustic + meniscusCol + glintTotal + softCol;
    }

    // Final post-lighting linear luminance clamp guaranteeing white/black glyph contrast headroom (3B.2.D)
    {
        float centerMask = isLiquid ? (1.0f - smoothstep(0.30f, 0.88f, uLens)) : 1.0f;
        float effMaxFinal = (isAcrylic && gMaterialOptics.y > 0.0005f) ? max(0.0f, gMaterialOptics.w - 0.015f) : gMaterialOptics.w;
        float yFin = luma709(colLin);
        float targetY = clamp(yFin, gMaterialOptics.z, effMaxFinal);
        float3 safeFin = (yFin > targetY)
            ? colLin * (targetY / max(yFin, 1e-5f))
            : lerp(colLin, float3(1.0f, 1.0f, 1.0f), saturate((targetY - yFin) / max(1.0f - yFin, 1e-5f)));
        colLin = lerp(colLin, safeFin, centerMask);
    }

    // Unified 1.0-physical-pixel anti-aliased hairline outline (NEVER scaled by dpiScale).
    {
        float px1 = 1.0f;
        float isLightTheme = gAppearanceFlags.y;
        float outerDarkOpacity = (isLightTheme > 0.5f)
            ? 0.0f
            : (isLiquid ? 0.09f : 0.06f);
        if (outerDarkOpacity > 0.001f) {
            float outerBand = thinLineBand(edgeDist, 0.85f * px1, aa);
            colLin *= (1.0f - outerBand * outerDarkOpacity);
        }
        float oppDotRim = saturate(dot(grad, -light2));
        float dirFactor = isLiquid
            ? lerp(0.32f, 1.0f, max(rimLightDot, oppDotRim * 0.65f))
            : 1.0f;
        // C2: reduce constant hairline line energy by 32% for Liquid Glass (25-40% target).
        float strokeScale = isLiquid ? 0.68f : 1.0f;
        float strokeAlpha = saturate(gResolvedStroke.a) * dirFactor * strokeScale;
        if (strokeAlpha > 0.001f) {
            float strokeBand = thinLineBand(max(0.0f, edgeDist - 0.15f * px1), px1, aa);
            float3 strokeLin = srgbToLinear(gResolvedStroke.rgb);
            colLin = lerp(colLin, strokeLin, strokeBand * strokeAlpha);
        }
    }

    float3 colSrgb = linearToSrgb(colLin);
    float noiseOpacity = saturate(gMaterialOptics.y);
    if (noiseOpacity > 0.0005f) {
        colSrgb = saturate(colSrgb + (hash12(floor(px)) - 0.5f) * noiseOpacity);
    }

    if (drawPreviewBg) {
        float3 bgCol = sampleBackdropAt(inp.uv);
        float3 composed = lerp(bgCol * (1.0f - shadowA), colSrgb, alpha);
        return float4(saturate(composed), 1.0f);
    }

    float finalAlpha = alpha + shadowA * (1.0f - alpha);
    return float4(saturate(colSrgb) * alpha, finalAlpha);
}
