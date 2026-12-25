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

// Shared T1/T2 optical rim & hover specular caps (do NOT duplicate kPipIconClearanceDips here).
inline constexpr float kT1HoverMaxOpacity        = 0.08f;
inline constexpr float kT1RimMaxAlphaLiquid      = 0.44f;
inline constexpr float kT1RimMaxAlphaCircles     = 0.32f;
inline constexpr float kT1RimMaxAlphaChromeOs    = 0.16f;
inline constexpr float kT1RimMaxAlphaIslands     = 0.10f;
inline constexpr float kT1RimMaxAlphaFluent      = 0.13f;
inline constexpr float kT1RimMaxAlphaSolid       = 0.08f;

inline constexpr uint32_t kShapeFlagNoBleed      = 1u << 5;
inline constexpr uint32_t kShapeFlagTextCorridor = 1u << 6; // Clock/InputIndicator/SystemTray: >= 4.5 DIP blur

} // namespace roundly
