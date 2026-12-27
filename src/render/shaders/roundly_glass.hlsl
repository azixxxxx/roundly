// Unified single-draw-call 64-SDF HLSL shader (SM 5.0) for Roundly
// Supports Material-First Liquid Glass, Mica, Mica Alt, Acrylic, Blur, Solid, and Clear
// over a 496 B float4-aligned cbuffer with 64 B packed-flag SDF shapes, 5-level blur mip pyramid (mip0..4),
// full-monitor Mica microtexture, one Snell rim ray, RGB dispersion, directed light,
// ITU-R BT.709 luminosity + tint with linear contrast bounds, and exact 1-phys-px AA outline.

struct GlassShape {
    float4 rect;          // x, y, width, height (pixels)
    float  cornerRadius;  // clamped radius (pixels)
    float  squircleExp;   // 2.0 = rounded rect/circle, ~4.2 = superellipse squircle
    float  groupId;       // island group ID for smooth-min morphing
    uint   packedFlags;  // b0..7 wire flags, b8..15 round(255*(1-presence)), b16..23 hover, b24..31 press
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
    float4 gLiquidUvBounds;     // precomputed UV guard bounds: xy = lo, zw = hi (lo.x > hi.x => invalid)
    float4 gResolvedTintLinear; // precomputed srgbToLinear(gResolvedTint.rgb) + luma709 in w
    float4 gResolvedStrokeLinear; // precomputed srgbToLinear(gResolvedStroke.rgb) + strokeOpacity in w
    float4 gActiveBounds;       // union-AABB of active shapes + cullPad: minX, minY, maxX, maxY
    float4 gBinAxisParams;      // x = 16.0 / majorDim, y = useYAxis (0/1), z = binMaskEnabled (0/1), w = dockedEdgeHint (0:auto, 1:L, 2:T, 3:R, 4:B)
    uint4  gBinMaskLo0;         // 16-bin 64-bit active shape bitmask: bins 0..3 low 32 bits
    uint4  gBinMaskLo1;         // bins 4..7 low 32 bits
    uint4  gBinMaskLo2;         // bins 8..11 low 32 bits
    uint4  gBinMaskLo3;         // bins 12..15 low 32 bits
    uint4  gBinMaskHi0;         // bins 0..3 high 32 bits
    uint4  gBinMaskHi1;         // bins 4..7 high 32 bits
    uint4  gBinMaskHi2;         // bins 8..11 high 32 bits
    uint4  gBinMaskHi3;         // bins 12..15 high 32 bits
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
            float sSafe = max(qn1.x * qSafe.x + qn1.y * qSafe.y, 1e-5f);
            float f = pow(sSafe, 1.0f / n);
            float2 gr = qn1 * (f / sSafe);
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

// C2 cubic polynomial smooth-minimum matching the k/4 midpoint sag of quadratic smin (R = 1.5*k)
// with C1 analytical derivative outH = d(smin)/da so merged surface normals stay C1 continuous.
float sminCubic(float a, float b, float k, out float outH) {
    if (k <= 0.001f) {
        outH = (a <= b) ? 1.0f : 0.0f;
        return min(a, b);
    }
    const float radius = 1.5f * k;
    const float u = max(radius - abs(a - b), 0.0f) / radius;
    outH = (a <= b) ? (1.0f - 0.5f * u * u) : (0.5f * u * u);
    return min(a, b) - u * u * u * radius * (1.0f / 6.0f);
}

float dropletSmoothPresence(float p) {
    const float t = saturate(p);
    return t * t * (3.0f - 2.0f * t);
}

float dropletShapeScale(float p) {
    return lerp(0.88f, 1.0f, dropletSmoothPresence(p));
}

uint selectUint4Comp(uint4 v, uint comp) {
    return (comp == 0u) ? v.x : ((comp == 1u) ? v.y : ((comp == 2u) ? v.z : v.w));
}

void fetchBinMask(uint binIdx, out uint outLo, out uint outHi) {
    const uint vecIdx = binIdx >> 2u;
    const uint comp = binIdx & 3u;
    uint4 vLo = gBinMaskLo0;
    uint4 vHi = gBinMaskHi0;
    if (vecIdx == 1u) {
        vLo = gBinMaskLo1;
        vHi = gBinMaskHi1;
    } else if (vecIdx == 2u) {
        vLo = gBinMaskLo2;
        vHi = gBinMaskHi2;
    } else if (vecIdx >= 3u) {
        vLo = gBinMaskLo3;
        vHi = gBinMaskHi3;
    }
    outLo = selectUint4Comp(vLo, comp);
    outHi = selectUint4Comp(vHi, comp);
}

uint shapeFlagBits(uint packedFlags) {
    return packedFlags & 0xFFu;
}

float shapePresence(uint packedFlags) {
    const uint inversePresence = (packedFlags >> 8u) & 0xFFu;
    return 1.0f - float(inversePresence) * (1.0f / 255.0f);
}

float shapeHoverWeight(uint packedFlags) {
    return float((packedFlags >> 16u) & 0xFFu) * (1.0f / 255.0f);
}

float shapePressWeight(uint packedFlags) {
    return float((packedFlags >> 24u) & 0xFFu) * (1.0f / 255.0f);
}

struct SceneSample {
    float d;
    float2 nrm;
    float gradWeight;
    float blendActivity;
    float groupId;
    uint flags;
    float presence;
    float hoverWeight;
    float pressWeight;
    float2 localUv;
    float minSide;
    float orbMask;
    float cornerBias;
    float cornerRadius;
    float2 rectSize;
    float textCorridor;
    float flushDocked;
};

// Single-pass L2 SDF with AABB cull preserving group boundaries, smin neighborhood, and endcap/corner bias.
SceneSample evalSceneSdf(float2 px, float cullLimit) {
    const int count = clamp(gShapeCount, 0, 64);
    float bestD = 1e6f;
    float bestGroupId = 0.0f;
    uint bestFlags = 0u;
    float2 bestNrm = float2(0.0f, -1.0f);
    float bestGradWeight = 0.0f;
    float bestBlendActivity = 0.0f;
    float2 bestLocalUv = float2(0.5f, 0.5f);
    float bestMinSide = 48.0f;
    float bestOrbMask = 0.0f;
    float bestCornerBias = 0.0f;
    float bestCornerRadius = 0.0f;
    float2 bestRectSize = float2(48.0f, 48.0f);
    float bestTextCorridor = 0.0f;
    float bestFlushDocked = 0.0f;
    float bestPresence = 0.0f;
    float bestHoverWeight = 0.0f;
    float bestPressWeight = 0.0f;

    float curGroupD = 1e6f;
    float2 curGroupNrm = float2(0.0f, -1.0f);
    float curGroupGradWeight = 0.0f;
    float curGroupBlendActivity = 0.0f;
    float2 curGroupLocalUv = float2(0.5f, 0.5f);
    float curGroupMinSide = 48.0f;
    float2 curGroupRectSize = float2(48.0f, 48.0f);
    float curGroupId = 0.0f;
    uint curGroupFlags = 0u;
    float curGroupPresence = 0.0f;
    float curGroupHoverWeight = 0.0f;
    float curGroupPressWeight = 0.0f;
    float curOrbMask = 0.0f;
    float curCornerBias = 0.0f;
    float curCornerRadius = 0.0f;
    float curGroupTextCorridor = 0.0f;
    float curFlushDocked = 0.0f;
    bool hasGroup = false;

    uint maskLo = 0u;
    uint maskHi = 0u;
    if (count >= 64) {
        maskLo = 0xFFFFFFFFu;
        maskHi = 0xFFFFFFFFu;
    } else if (count > 32) {
        maskLo = 0xFFFFFFFFu;
        maskHi = (1u << uint(count - 32)) - 1u;
    } else if (count == 32) {
        maskLo = 0xFFFFFFFFu;
        maskHi = 0u;
    } else if (count > 0) {
        maskLo = (1u << uint(count)) - 1u;
        maskHi = 0u;
    }

    if (gBinAxisParams.z > 0.5f) {
        if (px.x < gActiveBounds.x || px.y < gActiveBounds.y ||
            px.x > gActiveBounds.z || px.y > gActiveBounds.w) {
            maskLo = 0u;
            maskHi = 0u;
        } else {
            const float majorCoord = (gBinAxisParams.y > 0.5f) ? px.y : px.x;
            const uint binIdx = uint(clamp(int(floor(majorCoord * gBinAxisParams.x)), 0, 15));
            uint binLo = 0u;
            uint binHi = 0u;
            fetchBinMask(binIdx, binLo, binHi);
            maskLo &= binLo;
            maskHi &= binHi;
        }
    }

    [loop]
    for (int step = 0; step < 64 && (maskLo != 0u || maskHi != 0u); ++step) {
        int i = 0;
        if (maskLo != 0u) {
            const uint bit = firstbitlow(maskLo);
            maskLo &= (maskLo - 1u);
            i = int(bit);
        } else {
            const uint bit = firstbitlow(maskHi);
            maskHi &= (maskHi - 1u);
            i = 32 + int(bit);
        }
        GlassShape s = gShapes[i];
        const float shapeP = shapePresence(s.packedFlags);
        if (shapeP <= 0.0f) {
            continue;
        }
        const float shapeScale = dropletShapeScale(shapeP);
        const float2 scaledInnerHalf = s.innerHalf * shapeScale;
        const float scaledRadius = s.cornerRadius * shapeScale;
        float2 offset = px - s.center;
        float2 qShape = abs(offset) - scaledInnerHalf;
        float2 bq = qShape - scaledRadius;
        if (max(bq.x, bq.y) > cullLimit) {
            continue;
        }

        const float2 scaledRectSize = max(s.rect.zw * shapeScale, float2(0.5f, 0.5f));
        const float scaledMinSide = max(s.minSide * shapeScale, 0.5f);
        float2 nrm = float2(0.0f, -1.0f);
        float d = 0.0f;
        float shapeFlushDocked = 0.0f;
        if (scaledRadius < 0.5f) {
            const float2 halfExt = scaledInnerHalf + scaledRadius;
            const float2 sMin = s.center - halfExt;
            const float2 sMax = s.center + halfExt;
            bool touchL = (sMin.x <= 1.0f);
            bool touchT = (sMin.y <= 1.0f);
            bool touchR = (sMax.x >= gViewportSize.x - 1.0f);
            bool touchB = (sMax.y >= gViewportSize.y - 1.0f);
            const int touchCount = (touchL ? 1 : 0) + (touchT ? 1 : 0) + (touchR ? 1 : 0) + (touchB ? 1 : 0);
            if (touchCount >= 3) {
                // Flush screen-edge Docked bar: evaluate SDF strictly against the 1 free desktop-facing edge
                // so the 3 screen-clipped edges never form 45-degree corner miter bevels or bezel rims.
                shapeFlushDocked = 1.0f;
                if (touchCount == 4) {
                    const int edgeHint = int(gBinAxisParams.w + 0.5f);
                    const bool isVert = (scaledRectSize.y > scaledRectSize.x);
                    if (isVert) {
                        if (edgeHint == 3) {
                            touchL = false; // Right-docked: left edge faces desktop
                        } else {
                            touchR = false; // Left-docked: right edge faces desktop
                        }
                    } else {
                        if (edgeHint == 2) {
                            touchB = false; // Top-docked: bottom edge faces desktop
                        } else {
                            touchT = false; // Bottom-docked: top edge faces desktop
                        }
                    }
                }
                if (!touchR) {
                    d = px.x - sMax.x;
                    nrm = float2(1.0f, 0.0f);
                } else if (!touchL) {
                    d = sMin.x - px.x;
                    nrm = float2(-1.0f, 0.0f);
                } else if (!touchB) {
                    d = px.y - sMax.y;
                    nrm = float2(0.0f, 1.0f);
                } else {
                    d = sMin.y - px.y;
                    nrm = float2(0.0f, -1.0f);
                }
            } else {
                d = sdSquircleL2Fast(offset, scaledInnerHalf, scaledRadius, s.squircleExp, nrm);
            }
        } else {
            d = sdSquircleL2Fast(offset, scaledInnerHalf, scaledRadius, s.squircleExp, nrm);
        }
        float2 localUv = saturate(0.5f + offset * (s.invSize / shapeScale));
        float shapeCornerBias = (shapeFlushDocked > 0.5f)
            ? 0.0f
            : smoothstep(
                -max(scaledMinSide * 0.45f, scaledRadius + 8.0f * shapeScale),
                max(2.0f * shapeScale, scaledRadius * 0.25f),
                min(qShape.x, qShape.y));
        const uint sFlags = shapeFlagBits(s.packedFlags);
        const float sHoverWeight = shapeHoverWeight(s.packedFlags);
        const float sPressWeight = shapePressWeight(s.packedFlags);
        const float sTextCorridor = ((sFlags & 64u) != 0u) ? 1.0f : 0.0f;

        if (!hasGroup) {
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupGradWeight = 1.0f;
            curGroupBlendActivity = 0.0f;
            curGroupLocalUv = localUv;
            curGroupMinSide = scaledMinSide;
            curGroupRectSize = scaledRectSize;
            curGroupId = s.groupId;
            curGroupFlags = sFlags;
            curGroupPresence = shapeP;
            curGroupHoverWeight = sHoverWeight;
            curGroupPressWeight = sPressWeight;
            curOrbMask = s.orbMask;
            curCornerBias = shapeCornerBias;
            curCornerRadius = scaledRadius;
            curGroupTextCorridor = sTextCorridor;
            curFlushDocked = shapeFlushDocked;
            hasGroup = true;
        } else if (abs(s.groupId - curGroupId) < 0.25f) {
            const uint curFlagBits = shapeFlagBits(curGroupFlags);
            float effK = (((sFlags & 2u) != 0u) || ((curFlagBits & 2u) != 0u)) ? 0.0f : gSmoothK;
            bool useShapeFlags = d < curGroupD;
            float h = 1.0f;
            curGroupD = sminCubic(curGroupD, d, effK, h);
            curGroupBlendActivity = max(curGroupBlendActivity, h * (1.0f - h));
            // All optical coordinates follow the same smooth-min weight as distance.
            curGroupLocalUv = lerp(localUv, curGroupLocalUv, h);
            curGroupMinSide = lerp(scaledMinSide, curGroupMinSide, h);
            curGroupRectSize = lerp(scaledRectSize, curGroupRectSize, h);
            curCornerRadius = lerp(scaledRadius, curCornerRadius, h);
            curGroupPresence = lerp(shapeP, curGroupPresence, h);
            curGroupHoverWeight = lerp(sHoverWeight, curGroupHoverWeight, h);
            curGroupPressWeight = lerp(sPressWeight, curGroupPressWeight, h);
            if (useShapeFlags) {
                curGroupFlags = sFlags;
            }
            float2 mixN = lerp(nrm, curGroupNrm, h);
            float lenN = length(mixN);
            curGroupNrm = (lenN > 1e-4f) ? (mixN / lenN) : curGroupNrm;
            // Opposite normals cancel before normalization; fade the steep bevel by that length.
            curGroupGradWeight = smoothstep(0.02f, 0.45f, lenN);
            curOrbMask = lerp(s.orbMask, curOrbMask, h);
            curCornerBias = lerp(shapeCornerBias, curCornerBias, h);
            curGroupTextCorridor = lerp(sTextCorridor, curGroupTextCorridor, h);
            curFlushDocked = lerp(shapeFlushDocked, curFlushDocked, h);
        } else {
            if (curGroupD < bestD) {
                bestD = curGroupD;
                bestGroupId = curGroupId;
                bestFlags = curGroupFlags;
                bestNrm = curGroupNrm;
                bestGradWeight = curGroupGradWeight;
                bestBlendActivity = curGroupBlendActivity;
                bestLocalUv = curGroupLocalUv;
                bestMinSide = curGroupMinSide;
                bestOrbMask = curOrbMask;
                bestCornerBias = curCornerBias;
                bestCornerRadius = curCornerRadius;
                bestRectSize = curGroupRectSize;
                bestTextCorridor = curGroupTextCorridor;
                bestFlushDocked = curFlushDocked;
                bestPresence = curGroupPresence;
                bestHoverWeight = curGroupHoverWeight;
                bestPressWeight = curGroupPressWeight;
            }
            curGroupD = d;
            curGroupNrm = nrm;
            curGroupGradWeight = 1.0f;
            curGroupBlendActivity = 0.0f;
            curGroupLocalUv = localUv;
            curGroupMinSide = scaledMinSide;
            curGroupRectSize = scaledRectSize;
            curGroupId = s.groupId;
            curGroupFlags = sFlags;
            curGroupPresence = shapeP;
            curGroupHoverWeight = sHoverWeight;
            curGroupPressWeight = sPressWeight;
            curOrbMask = s.orbMask;
            curCornerBias = shapeCornerBias;
            curCornerRadius = scaledRadius;
            curGroupTextCorridor = sTextCorridor;
            curFlushDocked = shapeFlushDocked;
        }
    }

    if (hasGroup && curGroupD < bestD) {
        bestD = curGroupD;
        bestGroupId = curGroupId;
        bestFlags = curGroupFlags;
        bestNrm = curGroupNrm;
        bestGradWeight = curGroupGradWeight;
        bestBlendActivity = curGroupBlendActivity;
        bestLocalUv = curGroupLocalUv;
        bestMinSide = curGroupMinSide;
        bestOrbMask = curOrbMask;
        bestCornerBias = curCornerBias;
        bestCornerRadius = curCornerRadius;
        bestRectSize = curGroupRectSize;
        bestTextCorridor = curGroupTextCorridor;
        bestFlushDocked = curFlushDocked;
        bestPresence = curGroupPresence;
        bestHoverWeight = curGroupHoverWeight;
        bestPressWeight = curGroupPressWeight;
    }

    SceneSample result;
    result.d = bestD;
    result.nrm = bestNrm;
    result.gradWeight = bestGradWeight;
    result.blendActivity = bestBlendActivity;
    result.groupId = bestGroupId;
    result.flags = bestFlags;
    result.localUv = bestLocalUv;
    result.minSide = bestMinSide;
    result.orbMask = bestOrbMask;
    result.cornerBias = bestCornerBias;
    result.cornerRadius = bestCornerRadius;
    result.rectSize = bestRectSize;
    result.textCorridor = bestTextCorridor;
    result.flushDocked = bestFlushDocked;
    result.presence = bestPresence;
    result.hoverWeight = bestHoverWeight;
    result.pressWeight = bestPressWeight;
    return result;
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

// Screen-space Interleaved Gradient Noise (Jimenez 2014). One ALU chain, zero texture fetches.
float ign(float2 p) {
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

float2 capLength2(float2 value, float maxLength) {
    const float len = length(value);
    return (len > maxLength && len > 1e-6f) ? value * (maxLength / len) : value;
}

float2 safeNormalize2(float2 value) {
    const float len = length(value);
    return (len > 1e-6f) ? value / len : float2(0.0f, 0.0f);
}

float3 safeNormalize3(float3 value) {
    const float len = length(value);
    return (len > 1e-6f) ? value / len : float3(0.0f, 0.0f, 1.0f);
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

// Continuous 5-level mip pyramid sampling across sharp -> mip0..4 at blur levels 0, 4, 10, 22, 44, 72 phys px.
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
    } else {
        [branch]
        if (!hasBlur) {
            result = sample9TapWithRect(sharpTex, uvRect, tiled, viewportUv, blurPx);
        } else if (blurPx <= 4.0f) {
            float3 sharp = sampleTexWithRectLod(sharpTex, uvRect, tiled, viewportUv, 0.0f);
            float3 m0 = sampleTexWithRectLod(blurTex, uvRect, tiled, viewportUv, 0.0f);
            result = lerp(sharp, m0, saturate(blurPx / 4.0f));
        } else {
            float lod = 0.0f;
            if (blurPx <= 10.0f) {
                lod = (blurPx - 4.0f) / 6.0f;
            } else if (blurPx <= 22.0f) {
                lod = 1.0f + (blurPx - 10.0f) / 12.0f;
            } else if (blurPx <= 44.0f) {
                lod = 2.0f + (blurPx - 22.0f) / 22.0f;
            } else {
                lod = 3.0f + saturate((blurPx - 44.0f) / 28.0f);
            }
            result = sampleTexWithRectLod(blurTex, uvRect, tiled, viewportUv, lod);
        }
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

struct LiquidUvBounds {
    float2 lo;
    float2 hi;
    bool valid;
};

bool liquidPreviousParticipates() {
    return gCrossfadeParams.z > 0.5f && gCrossfadeParams.x < 0.999f;
}

bool liquidRgbAllowed() {
    if (gShadowParams.w <= 0.5f) {
        return false;
    }
    if (!liquidPreviousParticipates()) {
        return true;
    }
    const uint prevBits = uint(gAppearanceFlags.w + 0.5f);
    return (prevBits & 2u) != 0u;
}

LiquidUvBounds loadPrecomputedLiquidUvBounds() {
    LiquidUvBounds bounds;
    bounds.lo = gLiquidUvBounds.xy;
    bounds.hi = gLiquidUvBounds.zw;
    bounds.valid = (bounds.lo.x <= bounds.hi.x) && (bounds.lo.y <= bounds.hi.y);
    return bounds;
}

float constrainLiquidShiftScale(float2 baseUv, float2 stepUv, LiquidUvBounds bounds) {
    if (!bounds.valid) {
        return 0.0f;
    }
    float tMin = 0.0f;
    float tMax = 1.0f;
    if (abs(stepUv.x) < 1e-8f) {
        if (baseUv.x < bounds.lo.x || baseUv.x > bounds.hi.x) return 0.0f;
    } else {
        const float t0 = (bounds.lo.x - baseUv.x) / stepUv.x;
        const float t1 = (bounds.hi.x - baseUv.x) / stepUv.x;
        tMin = max(tMin, min(t0, t1));
        tMax = min(tMax, max(t0, t1));
    }
    if (abs(stepUv.y) < 1e-8f) {
        if (baseUv.y < bounds.lo.y || baseUv.y > bounds.hi.y) return 0.0f;
    } else {
        const float t0 = (bounds.lo.y - baseUv.y) / stepUv.y;
        const float t1 = (bounds.hi.y - baseUv.y) / stepUv.y;
        tMin = max(tMin, min(t0, t1));
        tMax = min(tMax, max(t0, t1));
    }
    if (tMax < max(tMin, 0.0f)) {
        return 0.0f;
    }
    return saturate(tMax);
}

float3 sampleLiquidSource(
    Texture2D<float4> sharpTex,
    Texture2D<float4> blurTex,
    float4 uvRect,
    bool tiled,
    bool hasBlur,
    float2 viewportUv,
    float blurPx) {
    float3 result = float3(0.0f, 0.0f, 0.0f);
    [branch]
    if (hasBlur) {
        result = samplePyramidWithTex(sharpTex, blurTex, uvRect, tiled, true, viewportUv, blurPx);
    } else {
        result = sampleTexWithRectLod(sharpTex, uvRect, tiled, viewportUv, 0.0f);
    }
    return result;
}

float3 sampleLiquidBackdrop(float2 viewportUv, float blurPx) {
    const bool hasCurBlur = gShadowParams.w > 0.5f;
    float3 curCol = sampleLiquidSource(
        gBackdrop, gBlurredBackdrop, gBackdropUvRect, gBackdropBgColor.a > 0.5f,
        hasCurBlur, viewportUv, blurPx);
    [branch]
    if (liquidPreviousParticipates()) {
        const uint prevBits = uint(gAppearanceFlags.w + 0.5f);
        const float3 prevCol = sampleLiquidSource(
            gPrevBackdrop, gPrevBlurredBackdrop, gPrevBackdropUvRect, gCrossfadeParams.y > 0.5f,
            (prevBits & 2u) != 0u, viewportUv, blurPx);
        curCol = lerp(prevCol, curCol, saturate(gCrossfadeParams.x));
    }
    return curCol;
}

struct LiquidOptics {
    float2 baseUv;
    float2 deltaDip;
    float2 parallaxDip;
    float2 grad;
    float3 normal;
    float2 lightDir;
    float blurPx;
    float splitPx;
    float u;
    float w;
    float thickness;
    float frostT;
    float edgeDistDip;
    float presence;
    float hover;
    float hoverWide;
    float press;
    float gradWeight;
    float blendActivity;
    float cornerBias;
    float coverage;
    float glintAllowed;
    float cursorDistDip;
};

LiquidOptics computeLiquidOptics(
    float2 baseUv,
    float d,
    float2 grad,
    float gradWeight,
    float blendActivity,
    float2 localUv,
    float minSidePx,
    float2 rectSizePx,
    float cornerRadiusPx,
    float cornerBias,
    float flushDocked,
    float presence,
    float hoverWeight,
    float pressWeight) {
    LiquidOptics o;
    o.baseUv = baseUv;
    o.grad = grad;
    o.gradWeight = gradWeight;
    o.blendActivity = saturate(blendActivity);
    o.cornerBias = cornerBias;
    o.presence = saturate(presence);
    o.coverage = dropletSmoothPresence(o.presence);
    o.glintAllowed = saturate(gMotionOptics.w);

    const float dpi = max(gDpiScale, 0.5f);
    const float2 px = baseUv * gViewportSize;
    const float2 cursorDeltaDip = (gCursorPos - px) / dpi;
    o.cursorDistDip = length(cursorDeltaDip);
    // Wide ambient wake (110 DIP) drives rim/specular glide; core (38 DIP) drives tactile deflection.
    const float falloffWide = 1.0f - smoothstep(0.0f, 110.0f, o.cursorDistDip);
    const float falloffCore = 1.0f - smoothstep(0.0f, 38.0f, o.cursorDistDip);
    o.hoverWide = saturate(gMotionOptics.x) * saturate(hoverWeight) * falloffWide;
    o.hover = saturate(gMotionOptics.x) * saturate(hoverWeight) * falloffCore;
    o.press = saturate(gMotionOptics.y) * saturate(pressWeight) * falloffCore;

    const float radius = max(0.5f, 0.5f * minSidePx / dpi);
    const float z = max(-d, 0.0f) / dpi;
    o.edgeDistDip = z;
    const float2 halfSize = max(0.5f, 0.5f * rectSizePx / dpi);
    const float2 xDip = (localUv - 0.5f) * rectSizePx / dpi;
    const float2 axis = max(halfSize - radius, 0.0f);
    float2 rawV = (xDip - clamp(xDip, -axis, axis)) / radius;

    const float cornerRadiusDip = max(cornerRadiusPx, 0.0f) / dpi;
    const float longAxisTaper = smoothstep(0.0f, 1.0f, cornerRadiusDip / radius);
    // Fade the long-axis taper by aspect ratio so equal sides never switch axis abruptly.
    const float aspect = (rectSizePx.x - rectSizePx.y) / max(rectSizePx.x, rectSizePx.y);
    const float longXWeight = smoothstep(0.02f, 0.2f, aspect);
    const float longYWeight = smoothstep(0.02f, 0.2f, -aspect);
    rawV.x *= lerp(1.0f, longAxisTaper, longXWeight);
    rawV.y *= lerp(1.0f, longAxisTaper, longYWeight);
    float2 v = capLength2(rawV, 1.0f);
    if (flushDocked > 0.5f) {
        const float freeRamp = saturate(0.5f + 0.5f * dot(v, grad));
        v = grad * (freeRamp * freeRamp);
    }

    const float edgeDev = clamp((gEdgeWidth - 10.0f) * 0.5f, -1.0f, 1.0f);
    o.w = min(13.0f, 0.54f * radius * (1.0f + 0.12f * edgeDev));
    o.u = saturate(1.0f - z / max(o.w, 0.001f));
    o.thickness = min(11.0f, min(0.49f * radius, 0.82f * o.w));
    o.frostT = saturate((gBlur - 1.2f) / 8.8f);
    const float ice = smoothstep(0.35f, 1.0f, o.frostT);

    // Attenuate only inside the actual rounded-corner zone. Straight sides keep the
    // calibrated section even when the corner radius is smaller than the bevel width.
    const float2 inner = max(halfSize - cornerRadiusDip, 0.0f);
    const float2 qShape = abs(xDip) - inner;
    const float cornerZone = smoothstep(0.0f, max(cornerRadiusDip, 0.001f), min(qShape.x, qShape.y));
    const float smallRadius = 1.0f - smoothstep(0.0f, max(o.w, 0.001f), cornerRadiusDip);
    const float cornerGuard = (flushDocked > 0.5f)
        ? 1.0f
        : (1.0f - 0.45f * smallRadius * cornerZone);

    // Continuous C2 meniscus-dome profile: s(uDeep) = u^3 * (3 - 2u) has zero value,
    // first and second derivatives at uDeep = 0 (z = wDeep), so there is no flat interior
    // shelf and no seam at z == w. At the rim uDeep = 1 the slope matches the calibrated bevel.
    const float wDeep = min(24.0f, 0.92f * radius);
    const float uDeep = saturate(1.0f - z / max(wDeep, 0.001f));
    const float meniscus = uDeep * uDeep * uDeep * (3.0f - 2.0f * uDeep);
    const float bevel = 1.20f * meniscus / max(0.45f, 1.0f - 0.55f * meniscus);
    // Dampen the bevel slightly across smooth-min blend bands so merged shapes stay seamless.
    const float blendDamp = 1.0f - 2.0f * o.blendActivity;
    const float2 body = 0.78f * v * (1.0f - 0.28f * dot(v, v));
    float2 slope = body * (1.0f + 0.05f * o.hover - 0.38f * o.press)
        + grad * bevel * blendDamp * gradWeight * cornerGuard * (1.0f - 0.16f * o.press);
    o.normal = safeNormalize3(float3(slope, 1.0f));

    const float g = saturate(gRefraction);
    const float refractRamp = o.coverage;
    const float3 ray = refract(float3(0.0f, 0.0f, -1.0f), o.normal, 1.0f / 1.48f);
    o.deltaDip = capLength2(
        refractRamp * g * (1.0f - 0.48f * ice) * (1.0f - 0.24f * o.press)
            * o.thickness * cornerGuard * ray.xy / max(-ray.z, 0.15f),
        0.42f * radius);

    float2 light2 = (dot(gLightDir, gLightDir) > 1e-4f) ? normalize(gLightDir) : float2(-0.52f, -0.85f);
    const float2 cursorDir = safeNormalize2(cursorDeltaDip);
    const float lightAngle = 0.174532925f * o.hoverWide * o.glintAllowed;
    o.lightDir = normalize(light2 * cos(lightAngle) + cursorDir * sin(lightAngle));

    const float2 tangent = float2(-grad.y, grad.x);
    const float2 projected = tangent * dot(cursorDeltaDip, tangent);
    o.parallaxDip = projected / max(18.0f, length(projected))
        * saturate(gMotionOptics.z) * o.hover * refractRamp * g * (1.0f - o.press)
        * (1.0f - smoothstep(0.45f, 0.90f, o.u)) * gradWeight;

    const float fog = smoothstep(0.25f, 1.0f, o.frostT);
    const float ring = smoothstep(0.20f, 0.78f, o.u);
    o.blurPx = clamp(
        refractRamp * gBlur * dpi * lerp(0.62f + 0.38f * fog, 0.21f + 0.53f * fog, ring),
        0.0f, 26.0f);

    float s = min(0.85f, 1.55f * clamp(gDispersion, 0.0f, 0.55f)) * smoothstep(0.15f, 0.83f, o.u);
    s *= (1.0f - 0.65f * ice) * (1.0f - 0.30f * o.press)
        * smoothstep(0.15f, 0.90f, length(o.deltaDip) * dpi)
        * smoothstep(3.0f, 8.0f, o.w * dpi) * refractRamp;
    o.splitPx = liquidRgbAllowed() ? s * smoothstep(0.06f, 0.12f, s) : 0.0f;
    return o;
}

LiquidOptics makeZeroLiquidOptics() {
    LiquidOptics o;
    o.baseUv = float2(0.0f, 0.0f);
    o.deltaDip = float2(0.0f, 0.0f);
    o.parallaxDip = float2(0.0f, 0.0f);
    o.grad = float2(0.0f, -1.0f);
    o.normal = float3(0.0f, 0.0f, 1.0f);
    o.lightDir = float2(-0.52f, -0.85f);
    o.blurPx = 0.0f;
    o.splitPx = 0.0f;
    o.u = 0.0f;
    o.w = 0.0f;
    o.thickness = 0.0f;
    o.frostT = 0.0f;
    o.edgeDistDip = 0.0f;
    o.presence = 1.0f;
    o.hover = 0.0f;
    o.hoverWide = 0.0f;
    o.press = 0.0f;
    o.gradWeight = 0.0f;
    o.blendActivity = 0.0f;
    o.cornerBias = 0.0f;
    o.coverage = 0.0f;
    o.glintAllowed = 0.0f;
    o.cursorDistDip = 0.0f;
    return o;
}

void resolveLiquidSampleUvs(
    LiquidOptics optics,
    out float2 uvR,
    out float2 uvG,
    out float2 uvB,
    out float splitPx) {
    const LiquidUvBounds bounds = loadPrecomputedLiquidUvBounds();
    const float dpi = max(gDpiScale, 0.5f);
    const float2 invViewport = 1.0f / max(gViewportSize, float2(1.0f, 1.0f));
    const float2 shiftUv = (optics.deltaDip + optics.parallaxDip) * dpi * invViewport;
    const float shiftScale = constrainLiquidShiftScale(optics.baseUv, shiftUv, bounds);
    uvG = optics.baseUv + shiftUv * shiftScale;

    const float2 offsetUv = 0.5f * optics.splitPx * safeNormalize2(optics.deltaDip) * invViewport;
    const float splitScale = min(
        constrainLiquidShiftScale(uvG, offsetUv, bounds),
        constrainLiquidShiftScale(uvG, -offsetUv, bounds));
    splitPx = optics.splitPx * splitScale;
    uvR = uvG - offsetUv * splitScale;
    uvB = uvG + offsetUv * splitScale;
}

float thinLineBand(float edgeDist, float widthPx, float aa) {
    return saturate((widthPx - edgeDist) / aa + 0.5f) * saturate(edgeDist / aa + 0.5f);
}

struct LiquidLighting {
    float environment;
    float fresnel;
    float specular;
    float caustic;
    float meniscus;
    float innerShadow;
    float softArc;
    float counterArc;
    float pressGlow;
    float hairlineDirection;
    float localBrightT;
};

LiquidLighting computeLiquidLighting(LiquidOptics optics, float bgY) {
    LiquidLighting l;
    const float isLightTheme = gAppearanceFlags.y;
    const float pRamp = optics.coverage;
    l.localBrightT = smoothstep(0.25f, 0.75f, bgY);

    const float f0 = 0.037461f;
    const float oneMinusNz = max(1.0f - saturate(optics.normal.z), 0.0f);
    const float om2 = oneMinusNz * oneMinusNz;
    l.fresnel = f0 + (1.0f - f0) * (om2 * om2 * oneMinusNz);
    const float envY = (isLightTheme > 0.5f) ? 0.16f : 0.08f;
    l.environment = l.fresnel * saturate(gFresnel) * envY * pRamp;

    const float3 light3 = normalize(float3(optics.lightDir, 0.65f));
    const float3 halfVector = normalize(light3 + float3(0.0f, 0.0f, 1.0f));
    const float specSharp = clamp(gSpecularSharpness, 14.0f, 24.0f);
    const float specBand = smoothstep(0.12f, 0.48f, optics.u);
    const float staticSpec = pow(saturate(dot(optics.normal, halfVector)), specSharp) * specBand;
    const float staticAmp = 0.23f * saturate(gSpecularIntensity)
        * (0.4f + 0.6f * saturate(gFresnel)) * lerp(0.35f, 1.0f, saturate(optics.cornerBias))
        * (1.0f - 0.20f * optics.press) * (1.0f + 0.20f * optics.hover + 0.06f * optics.hoverWide) * pRamp;
    const float cursorSpec = 0.10f * optics.hoverWide * optics.glintAllowed * specBand
        * saturate(gSpecularIntensity) * pRamp;
    l.specular = max(staticSpec * staticAmp, cursorSpec);

    const float arcFalloff = exp(-optics.edgeDistDip / 3.0f) * optics.gradWeight * pRamp;
    const float litDot = max(dot(optics.grad, optics.lightDir), 0.0f);
    const float oppositeDot = max(dot(optics.grad, -optics.lightDir), 0.0f);
    const float arcAmp = 0.28f * saturate(gResolvedStroke.a) * arcFalloff;
    l.softArc = arcAmp * litDot * litDot * litDot;
    l.counterArc = 0.35f * arcAmp * oppositeDot * oppositeDot * oppositeDot;

    const float causticBand = smoothstep(0.32f, 0.58f, optics.u)
        * (1.0f - smoothstep(0.70f, 0.94f, optics.u));
    l.caustic = causticBand * oppositeDot * oppositeDot * oppositeDot * oppositeDot
        * optics.gradWeight * lerp(0.075f, 0.035f, optics.frostT) * pRamp;

    // C1 meniscus darkening: u^2 is zero with zero slope at z = w (u = 0) and finite at the rim.
    const float meniscusProfile = optics.u * optics.u;
    l.meniscus = saturate(meniscusProfile * saturate(gRimDarkening)
        * (1.0f - 0.4f * saturate(dot(optics.grad, optics.lightDir)))
        * optics.gradWeight * pRamp);
    l.innerShadow = clamp(lerp(0.04f, 0.08f, l.localBrightT)
        * exp(-optics.edgeDistDip / 3.0f) * oppositeDot
        * optics.gradWeight * pRamp, 0.0f, 0.08f);

    l.pressGlow = exp(-0.5f * (optics.cursorDistDip / 26.0f) * (optics.cursorDistDip / 26.0f))
        * 0.06f * optics.press * pRamp * optics.glintAllowed;
    l.hairlineDirection = lerp(0.32f, 1.0f, max(litDot, oppositeDot * 0.65f)) * optics.gradWeight;
    return l;
}

float4 PSMain(VSOut inp) : SV_Target {
    float2 px = inp.uv * gViewportSize;
    float ext = max(gShadowParams.x, 1.5f);
    float cullLimit = ext + 1.5f * max(gSmoothK, 0.0f) + 2.0f;

    SceneSample scene = evalSceneSdf(px, cullLimit);
    float d = scene.d;
    float aa = clamp(fwidth(d), 0.75f, 1.5f);

    const bool drawPreviewBg = (gCrossfadeParams.w > 0.5f);
    const int appBits = int(gAppearanceFlags.x + 0.5f);
    const bool effectsDisabled = ((appBits & 1024) != 0);

    float4 outPixel = float4(0.0f, 0.0f, 0.0f, 0.0f);

    [branch]
    if (effectsDisabled || scene.presence <= 0.0f || d > ext + aa) {
        if (drawPreviewBg) {
            outPixel = float4(saturate(sampleBackdropAt(inp.uv)), 1.0f);
        }
    } else {
        float2 grad = scene.nrm;
        float gradWeight = scene.gradWeight;
        float blendActivity = scene.blendActivity;
        uint flags = scene.flags;
        float presence = saturate(scene.presence);
        float hoverWeight = scene.hoverWeight;
        float pressWeight = scene.pressWeight;
        float2 localUv = scene.localUv;
        float minDimPx = scene.minSide;
        float cornerBias = scene.cornerBias;
        float cornerRadiusPx = scene.cornerRadius;
        float2 rectSizePx = scene.rectSize;

        const float dropletPresence = dropletSmoothPresence(presence);
        const float materialPresence = dropletPresence;
        const float shapeMask = saturate(0.5f - d / aa);
        const float alpha = shapeMask * dropletPresence;

        const bool highContrast = ((appBits & 4) != 0);
        const bool transparencyOff = ((appBits & 8) != 0);
        const bool isClear = (gMaterialKind == 0);
        const uint shapeBits = shapeFlagBits(flags);
        const bool noBleed = ((shapeBits & 32u) != 0u);
        const float textCorridor = scene.textCorridor;
        const float dpiScale = max(gDpiScale, 0.5f);

        // Continuous shadow evaluation across d = 0 (weighted by (1 - shapeMask) and quadratic
        // shadowPresence = dropletPresence^2) so shrinking/closing droplets never leave a dark ghost ring.
        float shadowA = 0.0f;
        if (!isClear && !highContrast && !noBleed && d <= ext && shapeMask < 0.999f && gShadowParams.z > 0.001f) {
            const float sigma = max(gShadowParams.y, 0.5f);
            const float dPos = max(d, 0.0f);
            const float shadowPresence = dropletPresence * dropletPresence;
            const float rawShadow = gShadowParams.z * exp(-(dPos * dPos) / (2.0f * sigma * sigma))
                * saturate(1.0f - dPos / ext) * shadowPresence;
            shadowA = rawShadow * (1.0f - shapeMask);
        }

        [branch]
        if (alpha <= 0.0005f) {
            if (drawPreviewBg) {
                float3 bgCol = sampleBackdropAt(inp.uv);
                outPixel = float4(saturate(bgCol * (1.0f - shadowA)), 1.0f);
            } else if (shadowA > 0.0005f) {
                outPixel = float4(0.0f, 0.0f, 0.0f, shadowA);
            }
        } else {
            // Carbon B1 + Opus Round 2 B1: single elongated strips (Docked / horizontal Floating Bar)
            // have no per-island text-corridor flag, so smoothly enforce textCorridor = 1.0 across
            // the full trailing tray span (Clock 40..125 DIP, QuickSettings 120..195 DIP, InputIndicator
            // 195..245 DIP -> full protection through 260 DIP, ramping smoothly to 300 DIP) while keeping
            // the center app icon zone at the richer 0.30 ceiling.
            float effTextCorridor = saturate(textCorridor);
            if (gShapeCount == 1 && (shapeBits & 64u) == 0u && gAppearanceFlags.y < 0.5f &&
                gMaterialOptics.w < 0.999f && max(rectSizePx.x, rectSizePx.y) > 3.5f * minDimPx) {
                const float endDistDip = ((rectSizePx.x >= rectSizePx.y)
                    ? (1.0f - localUv.x) * rectSizePx.x
                    : (1.0f - localUv.y) * rectSizePx.y) / dpiScale;
                effTextCorridor = max(effTextCorridor, 1.0f - smoothstep(260.0f, 300.0f, endDistDip));
            }

            float edgeDist = max(-d, 0.0f);
            float3 effTintSrgb = gResolvedTint.rgb;
            float effTintOpacity = saturate(gResolvedTint.a);

            [branch]
            if (highContrast || transparencyOff) {
                float3 solidCol = saturate(effTintSrgb);
                float px1 = 1.0f;
                float strokeAlpha = saturate(gResolvedStroke.a) * materialPresence;
                if (strokeAlpha > 0.001f) {
                    float strokeBand = thinLineBand(edgeDist - 0.15f * px1, px1, aa);
                    solidCol = lerp(solidCol, saturate(gResolvedStroke.rgb), strokeBand * strokeAlpha);
                }
                if (drawPreviewBg) {
                    float3 bgCol = sampleBackdropAt(inp.uv);
                    float3 composed = bgCol * (1.0f - alpha - shadowA) + solidCol * alpha;
                    outPixel = float4(saturate(composed), 1.0f);
                } else {
                    outPixel = float4(solidCol * alpha, alpha + shadowA);
                }
            } else if (gMaterialKind == 0) {
                // 0 = Clear Minimal
                float clearA = (effTintOpacity > 0.001f) ? (effTintOpacity * alpha) : 0.0f;
                if (drawPreviewBg) {
                    float3 bgCol = sampleBackdropAt(inp.uv);
                    outPixel = float4(lerp(bgCol, saturate(effTintSrgb), clearA), 1.0f);
                } else if (clearA > 0.0005f) {
                    outPixel = float4(saturate(effTintSrgb) * clearA, clearA);
                }
            } else if (gMaterialKind == 1) {
                // 1 = Solid
                float outAlpha = ((effTintOpacity > 0.001f) ? effTintOpacity : 1.0f) * alpha;
                float3 solidCol = saturate(effTintSrgb);
                float strokeBand = thinLineBand(edgeDist - 0.15f, 1.0f, aa);
                solidCol = lerp(solidCol, saturate(gResolvedStroke.rgb), strokeBand * saturate(gResolvedStroke.a) * materialPresence);
                if (drawPreviewBg) {
                    float3 bgCol = sampleBackdropAt(inp.uv);
                    float3 composed = bgCol * (1.0f - outAlpha - shadowA) + solidCol * outAlpha;
                    outPixel = float4(saturate(composed), 1.0f);
                } else {
                    outPixel = float4(solidCol * outAlpha, outAlpha + shadowA);
                }
            } else {
                const bool isLiquid = (gMaterialKind == 6 || gMaterialKind == 7);
                const bool isMica = (gMaterialKind == 4 || gMaterialKind == 5);
                const bool isAcrylic = (gMaterialKind == 2 || gMaterialKind == 8);

                float2 primaryUv = inp.uv;
                float blurPhysPx = gBlur * dpiScale * materialPresence;
                if (!isLiquid) {
                    blurPhysPx = clamp(blurPhysPx, 0.0f, 72.0f);
                }
                float rimRelax = 0.0f;
                float liquidSplitPx = 0.0f;
                float2 liquidDeltaDip = float2(0.0f, 0.0f);
                float liquidHairlineDirection = 0.0f;
                float liquidLocalBright = 0.0f;
                LiquidOptics liquid = makeZeroLiquidOptics();
                if (isLiquid) {
                    liquid = computeLiquidOptics(
                        inp.uv, d, grad, gradWeight, blendActivity, localUv, minDimPx, rectSizePx, cornerRadiusPx,
                        cornerBias, scene.flushDocked, presence, hoverWeight, pressWeight);
                    // Text corridor: enforce a >= 4.5 DIP interior blur behind Clock/InputIndicator shapes,
                    // blended with the smooth-min weight so merged glyph/island shapes have no blur seam.
                    if (gShadowParams.w > 0.5f && liquid.blurPx > 0.001f) {
                        const float corridorFloorPx = 4.5f * dpiScale * liquid.coverage;
                        liquid.blurPx = clamp(
                            lerp(liquid.blurPx, max(liquid.blurPx, corridorFloorPx), effTextCorridor),
                            0.0f, 26.0f);
                    }
                    liquidDeltaDip = liquid.deltaDip;
                    float2 uvR = inp.uv;
                    float2 uvB = inp.uv;
                    resolveLiquidSampleUvs(liquid, uvR, primaryUv, uvB, liquidSplitPx);
                    blurPhysPx = liquid.blurPx;
                    // Relax contrast only inside the outer 2 DIP. Glyph area farther in stays fully clamped.
                    rimRelax = smoothstep(0.35f, 1.0f, liquid.u)
                        * (1.0f - smoothstep(1.5f, 2.0f, liquid.edgeDistDip));
                }

                float3 sampledBg = float3(0.0f, 0.0f, 0.0f);
                [branch]
                if (isMica) {
                    float3 micaCol = sampleMicaBackdrop(inp.uv, (gMaterialKind == 5) ? 26.0f : 22.0f);
                    [branch]
                    if (materialPresence < 0.999f) {
                        micaCol = lerp(sampleBackdropAt(inp.uv), micaCol, materialPresence);
                    }
                    sampledBg = micaCol;
                } else if (isLiquid) {
                    sampledBg = sampleLiquidBackdrop(primaryUv, blurPhysPx);
                    [branch]
                    if (liquidSplitPx > 0.0f) {
                        const float2 invViewport = 1.0f / max(gViewportSize, float2(1.0f, 1.0f));
                        const float2 splitOffset = 0.5f * liquidSplitPx * safeNormalize2(liquidDeltaDip) * invViewport;
                        const float3 rSamp = sampleLiquidBackdrop(primaryUv - splitOffset, blurPhysPx);
                        const float3 bSamp = sampleLiquidBackdrop(primaryUv + splitOffset, blurPhysPx);
                        sampledBg.r = rSamp.r;
                        sampledBg.b = bSamp.b;
                    }
                } else {
                    sampledBg = samplePyramidBackdrop(primaryUv, blurPhysPx);
                }

                // Composite Material-First Luminosity + Tint + Contrast Bounds strictly in Linear RGB.
                const float effSaturation = lerp(1.0f, max(gSaturation, 0.0f), materialPresence);
                float3 satBgSrgb = adjustSaturation(sampledBg, effSaturation);
                float3 bgLin = srgbToLinear(satBgSrgb);
                float bgY = luma709(bgLin);
                const float settledMinY = (gAppearanceFlags.y > 0.5f)
                    ? lerp(gMaterialOptics.z, gMaterialOptics.z * 0.72f, rimRelax)
                    : lerp(gMaterialOptics.z, 0.0f, rimRelax * 0.65f);
                float effMinY = settledMinY * materialPresence;
                // Dark Mode split contrast ceiling: text corridors keep the WCAG AA ceiling (<= 0.175)
                // while non-text icon zones are allowed the richer 0.30 luminance band (WCAG 1.4.11 >= 3.0:1).
                const float darkTextMaxY = min(gMaterialOptics.w, 0.175f);
                const float darkIconMaxY = (gMaterialOptics.w > 0.001f && gMaterialOptics.w < 0.999f)
                    ? max(gMaterialOptics.w, 0.30f)
                    : gMaterialOptics.w;
                const float splitMaxY = (gAppearanceFlags.y < 0.5f)
                    ? lerp(darkIconMaxY, darkTextMaxY, effTextCorridor)
                    : gMaterialOptics.w;
                const float settledMaxY = lerp(splitMaxY, 1.0f, rimRelax * 0.75f);
                float effMaxY = lerp(1.0f, settledMaxY, materialPresence);
                if (effMaxY < 0.999f) {
                    // Smooth Reinhard-style soft shoulder above the knee so vibrant wallpaper colors glow
                    // with depth instead of clipping to a flat dark grey.
                    const float kneeStart = effMaxY * 0.62f;
                    if (bgY > kneeStart) {
                        const float span = max(effMaxY - kneeStart, 1e-4f);
                        const float excess = bgY - kneeStart;
                        const float targetY = kneeStart + span * (excess / (excess + span));
                        if (bgY > 1e-4f) {
                            bgLin *= (targetY / bgY);
                        }
                    }
                } else if (bgY > effMaxY && bgY > 1e-4f) {
                    bgLin *= (effMaxY / bgY);
                }
                if (bgY < effMinY) {
                    if (bgY > 1e-4f) {
                        bgLin *= (effMinY / bgY);
                    } else {
                        bgLin = float3(effMinY, effMinY, effMinY);
                    }
                }

                const float3 tintLin = gResolvedTintLinear.rgb;
                const float tintLuma = gResolvedTintLinear.w;
                float lumAlpha = saturate(gMaterialOptics.x) * materialPresence;
                float3 lumLin = (lumAlpha > 0.001f) ? lerp(bgLin, setLum709(bgLin, tintLuma), lumAlpha) : bgLin;
                float3 colLin = lerp(lumLin, tintLin, effTintOpacity * materialPresence);

                if (isAcrylic) {
                    float cursorDist = length(px - gCursorPos);
                    colLin += exp(-cursorDist / (54.0f * dpiScale)) * gSpecularIntensity * 0.045f * materialPresence;
                } else if (isLiquid) {
                    LiquidLighting liquidLight = computeLiquidLighting(liquid, bgY);
                    liquidHairlineDirection = liquidLight.hairlineDirection;
                    liquidLocalBright = liquidLight.localBrightT;
                    const float colLumPre = luma709(colLin);
                    const float whiteHeadroom = 1.0f - smoothstep(0.55f, 0.95f, colLumPre);
                    const float totalDarkening = min(0.20f, liquidLight.meniscus + liquidLight.innerShadow);
                    colLin *= 1.0f - totalDarkening;

                    const float3 causticColor = lerp(float3(1.0f, 1.0f, 1.0f), bgLin, 0.25f);
                    colLin += whiteHeadroom * (
                        liquidLight.environment + liquidLight.specular + liquidLight.softArc
                        + liquidLight.counterArc + liquidLight.pressGlow);
                    colLin += causticColor * liquidLight.caustic * whiteHeadroom;
                    // Smooth-min changes the local optical depth across a seam. A small neutral
                    // lift in the blend band keeps that transition below the visible step.
                    colLin += (0.003f * smoothstep(0.02f, 0.25f, liquid.blendActivity)
                        * materialPresence * whiteHeadroom).xxx;
                    // Keep the dark Liquid preset inside its readability bands on a true black
                    // backdrop. The base lift is about one sRGB code; high Frost gets enough
                    // material body to remain above the 52-code floor. Both fade out off black.
                    const float nearBlack = 1.0f - smoothstep(0.0f, 0.02f, bgY);
                    const float darkTheme = 1.0f - step(0.5f, gAppearanceFlags.y);
                    const float midFrostBody = 0.0020f * smoothstep(0.20f, 0.35f, liquid.frostT);
                    const float highFrostBody = 0.0125f * smoothstep(0.50f, 1.0f, liquid.frostT);
                    colLin += float3(midFrostBody + highFrostBody, midFrostBody + highFrostBody, midFrostBody + highFrostBody)
                        * nearBlack * materialPresence * darkTheme * whiteHeadroom;
                }

                // Soft-Knee Luminance Shoulder: the outer 0..4.5 DIP rim keeps full highlight brilliance,
                // 4.5..5.2 DIP blends smoothly into the glyph zone, and inside the glyph zone luminance rolls
                // off with a C1 soft knee toward [minBackgroundY, maxBackgroundY] instead of hard clipping.
                {
                    const float glyphWeight = (isLiquid ? smoothstep(4.5f, 5.2f, liquid.edgeDistDip) : 1.0f) * materialPresence;
                    const float loY = gMaterialOptics.z;
                    const bool acrylicKnee = isAcrylic && gMaterialOptics.y > 0.0005f;
                    float effMaxFinal = acrylicKnee ? max(0.0f, gMaterialOptics.w - 0.015f) : gMaterialOptics.w;
                    if (gAppearanceFlags.y < 0.5f) {
                        effMaxFinal = acrylicKnee ? max(0.0f, splitMaxY - 0.015f) : splitMaxY;
                    }
                    const float hiY = max(loY, effMaxFinal);
                    const float knee = min(0.06f, 0.30f * max(hiY - loY, 1e-4f));
                    const float3 glyphCol = saturate(colLin);
                    const float yFin = luma709(glyphCol);
                    float targetY = yFin;
                    if (hiY < 0.999f && targetY > hiY - knee) {
                        targetY = hiY - knee * exp(-(targetY - (hiY - knee)) / max(knee, 1e-4f));
                    }
                    if (loY > 0.001f && targetY < loY + knee) {
                        targetY = loY + knee * exp(-((loY + knee) - targetY) / max(knee, 1e-4f));
                    }
                    targetY = clamp(targetY, loY, hiY);
                    float3 safeFin = (yFin > targetY)
                        ? glyphCol * (targetY / max(yFin, 1e-5f))
                        : lerp(glyphCol, float3(1.0f, 1.0f, 1.0f), saturate((targetY - yFin) / max(1.0f - yFin, 1e-5f)));
                    colLin = lerp(colLin, safeFin, glyphWeight);
                }

                // Unified 1.0-physical-pixel anti-aliased hairline outline (NEVER scaled by dpiScale).
                {
                    const float px1 = 1.0f;
                    const float isLightTheme = gAppearanceFlags.y;
                    const float outerDarkOpacity = ((isLightTheme > 0.5f)
                        ? 0.0f
                        : (isLiquid ? 0.035f : 0.06f)) * materialPresence;
                    if (outerDarkOpacity > 0.001f) {
                        const float outerBand = thinLineBand(edgeDist, 0.85f * px1, aa);
                        colLin *= (1.0f - outerBand * outerDarkOpacity);
                    }
                    float strokeAlpha = saturate(gResolvedStroke.a) * materialPresence;
                    if (isLiquid) {
                        strokeAlpha *= liquidHairlineDirection * 0.60f;
                    }
                    if (strokeAlpha > 0.001f) {
                        const float strokeBand = thinLineBand(edgeDist - 0.15f * px1, px1, aa);
                        const float3 strokeLin = gResolvedStrokeLinear.rgb;
                        colLin = lerp(colLin, strokeLin, strokeBand * strokeAlpha);
                        if (isLiquid && isLightTheme > 0.5f) {
                            colLin *= 1.0f - strokeBand * strokeAlpha * 0.25f * liquidLocalBright;
                        }
                    }
                    if (isLiquid) {
                        // Crisp 1.0-phys-px luminous inner rim strictly inside [rimInset, rimInset + 1.0px]
                        // (using signed edgeDist - rimInset so Light Mode's 1.15px inset never bleeds onto the
                        // outer dark stroke).
                        const float rimInset = (isLightTheme > 0.5f) ? 1.15f * px1 : 0.15f * px1;
                        const float innerRimBand = thinLineBand(edgeDist - rimInset, px1, aa);
                        const float litEdge = saturate(dot(liquid.grad, liquid.lightDir));
                        const float directionalRim = (isLightTheme > 0.5f)
                            ? lerp(0.18f, 1.0f, litEdge * litEdge)
                            : (litEdge * litEdge);
                        const float rimLit = directionalRim * liquid.gradWeight * materialPresence;
                        const float colLumRim = luma709(colLin);
                        const float rimHeadroom = (isLightTheme > 0.5f)
                            ? (1.0f - 0.60f * smoothstep(0.72f, 0.995f, colLumRim))
                            : (1.0f - smoothstep(0.55f, 0.98f, colLumRim));
                        const float rimAmp = (isLightTheme > 0.5f) ? 0.22f : 0.34f;
                        colLin += rimHeadroom * innerRimBand * rimLit * rimAmp * (0.85f + 0.15f * saturate(liquid.hoverWide));
                    }
                }

                float3 colSrgb = linearToSrgb(colLin);
                float noiseAmp = 0.0f;
                if (isLiquid) {
                    const float silicaAmp = lerp(1.0f / 255.0f, 0.015f, smoothstep(0.08f, 0.42f, liquid.frostT));
                    const float highlightMask = 1.0f - smoothstep(0.65f, 0.98f, luma709(colLin));
                    noiseAmp = silicaAmp * materialPresence * highlightMask;
                } else {
                    noiseAmp = saturate(gMaterialOptics.y) * materialPresence;
                }
                if (noiseAmp > 0.0005f) {
                    colSrgb = saturate(colSrgb + (ign(floor(px)) - 0.5f) * noiseAmp);
                }

                if (drawPreviewBg) {
                    float3 bgCol = sampleBackdropAt(inp.uv);
                    float3 composed = bgCol * (1.0f - alpha - shadowA) + saturate(colSrgb) * alpha;
                    outPixel = float4(saturate(composed), 1.0f);
                } else {
                    float finalAlpha = alpha + shadowA;
                    outPixel = float4(saturate(colSrgb) * alpha, finalAlpha);
                }
            }
        }
    }

    return outPixel;
}

struct OpticsDiagnosticOut {
    float4 uvRg : SV_Target0;
    float4 uvBSplitBlur : SV_Target1;
    float4 state : SV_Target2;
    float4 lightProfile : SV_Target3;
    float4 shadowProfile : SV_Target4;
};

// Test-only MRT entrypoint. Release PSMain never branches on diagnostics.
// Target0 = uvR.xy, uvG.xy; Target1 = uvB.xy, splitPx, blurPx;
// Target2 = u, presence, coverage, gradWeight; Target3 = F, specular, softArc, hairline;
// Target4 = caustic, meniscus, innerShadow, counterArc.
OpticsDiagnosticOut PSDiagnosticOpticsMain(VSOut inp) {
    OpticsDiagnosticOut output;
    output.uvRg = float4(0.0f, 0.0f, 0.0f, 0.0f);
    output.uvBSplitBlur = float4(0.0f, 0.0f, 0.0f, 0.0f);
    output.state = float4(0.0f, 0.0f, 0.0f, 0.0f);
    output.lightProfile = float4(0.0f, 0.0f, 0.0f, 0.0f);
    output.shadowProfile = float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (gMaterialKind != 6 && gMaterialKind != 7) {
        return output;
    }

    const float2 px = inp.uv * gViewportSize;
    const float ext = max(gShadowParams.x, 1.5f);
    const float cullLimit = ext + 1.5f * max(gSmoothK, 0.0f) + 2.0f;
    const SceneSample scene = evalSceneSdf(px, cullLimit);
    const float aa = clamp(fwidth(scene.d), 0.75f, 1.5f);
    if (scene.presence <= 0.0f || scene.d >= 0.0f) {
        return output;
    }

    LiquidOptics optics = computeLiquidOptics(
        inp.uv, scene.d, scene.nrm, scene.gradWeight, scene.blendActivity, scene.localUv, scene.minSide,
        scene.rectSize, scene.cornerRadius, scene.cornerBias, scene.flushDocked, scene.presence,
        scene.hoverWeight, scene.pressWeight);
    const float dpiScale = max(gDpiScale, 0.5f);
    const uint shapeBits = shapeFlagBits(scene.flags);
    float effTextCorridor = saturate(scene.textCorridor);
    if (gShapeCount == 1 && (shapeBits & 64u) == 0u && gAppearanceFlags.y < 0.5f &&
        gMaterialOptics.w < 0.999f &&
        max(scene.rectSize.x, scene.rectSize.y) > 3.5f * scene.minSide) {
        const float endDistDip = ((scene.rectSize.x >= scene.rectSize.y)
            ? (1.0f - scene.localUv.x) * scene.rectSize.x
            : (1.0f - scene.localUv.y) * scene.rectSize.y) / dpiScale;
        effTextCorridor = max(effTextCorridor, 1.0f - smoothstep(260.0f, 300.0f, endDistDip));
    }
    if (gShadowParams.w > 0.5f && optics.blurPx > 0.001f) {
        const float corridorFloorPx = 4.5f * dpiScale * optics.coverage;
        optics.blurPx = clamp(
            lerp(optics.blurPx, max(optics.blurPx, corridorFloorPx), effTextCorridor),
            0.0f, 26.0f);
    }
    float2 uvR = inp.uv;
    float2 uvG = inp.uv;
    float2 uvB = inp.uv;
    float splitPx = 0.0f;
    resolveLiquidSampleUvs(optics, uvR, uvG, uvB, splitPx);
    const float3 bg = sampleLiquidBackdrop(uvG, optics.blurPx);
    const float bgY = luma709(srgbToLinear(bg));
    const LiquidLighting lighting = computeLiquidLighting(optics, bgY);

    const float hairline = thinLineBand(-scene.d - 0.15f, 1.0f, aa);
    output.uvRg = float4(uvR, uvG);
    output.uvBSplitBlur = float4(uvB, splitPx, optics.blurPx);
    output.state = float4(optics.u, optics.presence, optics.coverage, optics.gradWeight);
    output.lightProfile = float4(lighting.fresnel, lighting.specular, lighting.softArc, hairline);
    output.shadowProfile = float4(
        lighting.caustic, lighting.meniscus, lighting.innerShadow, lighting.counterArc);
    return output;
}
