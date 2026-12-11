#pragma once

#include <cstdint>

namespace roundly {

inline constexpr float kVisualBleedDips          = 4.0f;
inline constexpr float kMinClickThroughDips      = 2.0f;
inline constexpr float kShadowAlphaCutoff        = 0.5f / 255.0f;
inline constexpr float kInnerChromePadDips       = 2.0f;
inline constexpr float kTextContentPadDips       = 3.0f;

inline constexpr float kChromeInsetDips          = 3.0f;
inline constexpr float kNativeChromeInsetDips    = 4.0f;
inline constexpr float kIconRingClearanceDips    = 2.0f;
inline constexpr float kPipMaxLenDips            = 16.0f;
inline constexpr float kPipThicknessDips         = 3.0f;
inline constexpr float kPipChromeEdgeDips        = 0.5f;
inline constexpr float kPipCircleRimClearanceDips = 1.5f;
inline constexpr float kTrayMainInsetDips        = 3.0f;
inline constexpr float kMinIslandGapDips         = 4.0f;
inline constexpr float kTextChromePadDips        = 1.0f;
inline constexpr float kTextChromeMinInsetDips   = 2.0f;
inline constexpr float kRimInnerExtentDips       = 1.25f;

inline constexpr uint32_t kShapeFlagNoBleed  = 1u << 5;

} // namespace roundly
