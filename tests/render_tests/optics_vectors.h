#pragma once

#include <cstdint>

namespace roundly::render::optics_vectors {

struct StraightSideVector {
    const char* id;
    float frost;
    float q;
    float dpi;
    float deltaX;
    float deltaY;
    float splitPx;
    float blurPx;
};

// Top-side section of a 96 x 38 DIP pill, R = 19 DIP, no hover/press/parallax.
// Regenerated for the C2 meniscus-dome profile (wDeep = min(24, 0.92R)).
inline constexpr StraightSideVector kStraightSide[] = {
    {"F0_q0.25", 0.0f, 0.250f, 1.0f, 0.0f, 0.636075f, 0.000000f, 0.744000f},
    {"F0_q0.50", 0.0f, 0.500f, 1.0f, 0.0f, 1.827199f, 0.000000f, 0.744000f},
    {"F0_q0.75", 0.0f, 0.750f, 1.0f, 0.0f, 3.883837f, 0.601321f, 0.379585f},
    {"F0_q0.90", 0.0f, 0.900f, 1.0f, 0.0f, 5.244983f, 0.850000f, 0.252000f},
    {"F35_q0.25", 35.0f, 0.250f, 1.0f, 0.0f, 0.486283f, 0.000000f, 2.032980f},
    {"F35_q0.50", 35.0f, 0.500f, 1.0f, 0.0f, 1.396904f, 0.000000f, 2.032980f},
    {"F35_q0.75", 35.0f, 0.750f, 1.0f, 0.0f, 2.969215f, 0.367518f, 1.144775f},
    {"F35_q0.90", 35.0f, 0.900f, 1.0f, 0.0f, 4.009818f, 0.576084f, 0.688590f},
    {"F50_q0.25", 50.0f, 0.250f, 1.0f, 0.0f, 0.413000f, 0.000000f, 2.916667f},
    {"F50_q0.50", 50.0f, 0.500f, 1.0f, 0.0f, 1.186390f, 0.000000f, 2.916667f},
    {"F50_q0.75", 50.0f, 0.750f, 1.0f, 0.0f, 2.521754f, 0.279652f, 1.802724f},
    {"F50_q0.90", 50.0f, 0.900f, 1.0f, 0.0f, 3.405538f, 0.463010f, 1.121667f},
    {"F100_q0.25", 100.0f, 0.250f, 1.0f, 0.0f, 0.084170f, 0.000000f, 10.000000f},
    {"F100_q0.50", 100.0f, 0.500f, 1.0f, 0.0f, 0.241787f, 0.000000f, 10.000000f},
    {"F100_q0.75", 100.0f, 0.750f, 1.0f, 0.0f, 0.513935f, 0.000000f, 8.808109f},
    {"F100_q0.90", 100.0f, 0.900f, 1.0f, 0.0f, 0.694051f, 0.000000f, 7.400000f},
};

struct FrostCurveVector {
    int frost;
    float refraction;
    float edgeWidth;
    float dispersion;
    float blur;
    float deltaY;
    float splitPx;
};

// Frost 49/50/51 use the preset eval_quad curve; delta/split are the q=0.90 CPU values.
inline constexpr FrostCurveVector kFrostCurve[] = {
    {49, 0.726776f, 10.040000f, 0.304706f, 4.412440f, 3.450381f, 0.471153f},
    {50, 0.720000f, 10.000000f, 0.300000f, 4.500000f, 3.405538f, 0.463010f},
    {51, 0.713176f, 9.960000f, 0.295306f, 4.588440f, 3.358552f, 0.454512f},
};

struct PackedFlagsVector {
    uint32_t packed;
    uint32_t lowFlags;
    float presence;
    float hover;
    float press;
};

inline constexpr PackedFlagsVector kPackedFlags[] = {
    {0x00000000u, 0x00u, 1.000000f, 0.000000f, 0.000000f},
    {0x00000001u, 0x01u, 1.000000f, 0.000000f, 0.000000f},
    {0x0000FF00u, 0x00u, 0.000000f, 0.000000f, 0.000000f},
    {0x00008000u, 0x00u, 0.498039f, 0.000000f, 0.000000f},
    {0x007F0000u, 0x00u, 1.000000f, 0.498039f, 0.000000f},
    {0x00FE0000u, 0x00u, 1.000000f, 0.996078f, 0.000000f},
    {0xFF000000u, 0x00u, 1.000000f, 0.000000f, 1.000000f},
    {0x80FE7F3Fu, 0x3Fu, 0.498039f, 0.996078f, 0.501961f},
};

struct CounterexampleVector {
    const char* id;
    float refraction;
    float tintOpacity;
    float gradSign;
    bool hasBlur;
    float presence;
    float deltaY;
    float splitPx;
    float blurPx;
};

inline constexpr float kFrost35Q90DeltaY = 4.009818f;
inline constexpr float kFrost35Q90SplitPx = 0.576084f;
inline constexpr float kFrost35Q90BlurPx = 0.688590f;

inline constexpr CounterexampleVector kCounterexamples[] = {
    {"g0", 0.0f, 0.1395f, -1.0f, true, 1.0f, 0.000000f, 0.000000f, 0.688590f},
    {"manual_tint_0", 0.8166f, 0.0f, -1.0f, true, 1.0f, 4.009818f, 0.576084f, 0.688590f},
    {"manual_tint_1", 0.8166f, 1.0f, -1.0f, true, 1.0f, 4.009818f, 0.576084f, 0.688590f},
    {"opposite_normal", 0.8166f, 0.1395f, 1.0f, true, 1.0f, -2.782654f, 0.576084f, 0.688590f},
    {"no_pyramid", 0.8166f, 0.1395f, -1.0f, false, 1.0f, 4.009818f, 0.000000f, 0.688590f},
    {"presence_0", 0.8166f, 0.1395f, -1.0f, true, 0.0f, 0.000000f, 0.000000f, 0.000000f},
};

} // namespace roundly::render::optics_vectors
