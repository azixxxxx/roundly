#pragma once

#include <Unknwn.h>
#include <Windows.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>

#include "roundly_motion.h"
#include "roundly_types.h"
#include "squircle_geometry.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace roundly::tap {

inline uint64_t tap_qpc_now() noexcept {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return static_cast<uint64_t>(li.QuadPart);
}

inline uint64_t tap_qpc_frequency() noexcept {
    static const uint64_t freq = []() -> uint64_t {
        LARGE_INTEGER li{};
        if (QueryPerformanceFrequency(&li) && li.QuadPart > 0) {
            return static_cast<uint64_t>(li.QuadPart);
        }
        return kMotionQpcHzDefault;
    }();
    return freq;
}

inline constexpr uint32_t kT1CapEffectBrush       = 1u << 0;
inline constexpr uint32_t kT1CapRimShapes         = 1u << 1;
inline constexpr uint32_t kT1CapShadowMask        = 1u << 2;
inline constexpr uint32_t kT1CapBlurredWallpaper  = 1u << 3;
inline constexpr uint32_t kT1CapNoiseTile         = 1u << 4;
inline constexpr uint32_t kT1CapInnerShadow       = 1u << 5;
inline constexpr uint32_t kT1CapArithmeticBlend   = 1u << 6;
inline constexpr uint32_t kT1CapLocalShapeStates  = 1u << 7;

// v1.3 T1 constants shared with tests and TAP adapters.
inline constexpr uint32_t kT1SourceSwitchTimeoutMs  = 500u;
inline constexpr uint32_t kT1PressReleaseDurationMs = 130u;
inline constexpr uint32_t kT1HoverExitDurationMs    = 140u;
inline constexpr float kT1PressGlowRadiusDips       = 26.0f;
inline constexpr float kT1PressGlowPeakOpacity      = 0.06f;
inline constexpr float kT1HoverAmplitudeGain        = 0.20f;
inline constexpr float kT1HoverBodyGain             = 0.05f;
inline constexpr float kT1PressBrightnessGain       = 0.80f;
inline constexpr float kT1PresenceCoverageEdge      = 0.15f;
inline constexpr float kT1PresenceScaleFrom         = 0.94f;
inline constexpr float kT1RemoveScaleTo             = 0.94f;

enum class T1GlintOwner : uint32_t {
    None = 0,
    Wuc = 1,
    Shader = 2
};

enum class T1SourceKind : uint32_t {
    InProcess = 0,
    External = 1
};

enum class T1SourceBlendMode : uint32_t {
    None = 0,
    ArithmeticComposite = 1,
    AtomicFallback = 2
};

enum class T1SourceFallbackReason : uint32_t {
    None = 0,
    EffectGraphUnavailable = 1,
    ExternalSurfaceUnavailable = 2,
    StaleReady = 3,
    Failed = 4,
    Timeout = 5,
    DeviceLost = 6,
    PolicyRestricted = 7
};

// Per-shape local presence/interaction state for T1, parallel to VisualUpdateParams::clipRects.
struct T1LocalShapeState {
    float presence = 1.0f;
    float scale = 1.0f;
    float hover = 0.0f;
    float press = 0.0f;
    bool hasGlyph = false;
};

struct T1PremultipliedColor {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

struct T1PremultipliedBlendSample {
    float oldWeight = 1.0f;
    float newWeight = 0.0f;
    float totalAlpha = 1.0f;
};

// Linear premultiplied source blend: (1-t)*old + t*new. Weight sum stays 1, so alpha never dips.
T1PremultipliedBlendSample t1_blend_premultiplied(float oldAlpha, float newAlpha, float t) noexcept;
T1PremultipliedColor t1_blend_premultiplied_rgba(
    const T1PremultipliedColor& oldColor,
    const T1PremultipliedColor& newColor,
    float t) noexcept;

// Independent opacity (1-t) and t composited through source-over: documents the forbidden alpha dip.
float t1_source_over_independent_alpha(float oldAlpha, float newAlpha, float t) noexcept;
T1PremultipliedColor t1_source_over_independent_rgba(
    const T1PremultipliedColor& oldColor,
    const T1PremultipliedColor& newColor,
    float t) noexcept;

float t1_interaction_highlight_opacity(float specularIntensity, float hoverWeight, float pressWeight) noexcept;
float t1_hover_body_gain(float hoverWeight, float pressWeight) noexcept;
float t1_presence_coverage(float presence, bool hasGlyph) noexcept;
float t1_presence_scale(bool appearing, float progress, float currentScale) noexcept;
SquircleRect t1_local_shape_rect(const SquircleRect& base, float scale) noexcept;
bool t1_local_shape_states_approx_equal(
    const std::vector<T1LocalShapeState>& a,
    const std::vector<T1LocalShapeState>& b,
    float eps = 0.002f) noexcept;

// Queries SPI_GETCLIENTAREAANIMATION (returns true on API failure so default UX stays smooth).
bool query_system_animations_enabled() noexcept;

// Queries GetSystemPowerStatus()->SystemStatusFlag != 0 (true when Windows Battery Saver is active).
bool query_battery_saver_active() noexcept;

// Implicit animations are enabled only when OS animations are on AND Battery Saver is off.
inline bool should_enable_implicit_animations(bool systemAnimationsEnabled, bool batterySaverActive) noexcept {
    return systemAnimationsEnabled && !batterySaverActive;
}

// Compares two squircle clip vectors with floating-point tolerance to avoid redundant PathGeometry rebuilds.
bool squircle_rects_approx_equal(
    const std::vector<SquircleRect>& a,
    const std::vector<SquircleRect>& b,
    float eps = 0.05f) noexcept;

struct VisualUpdateParams {
    float widthDips = 0.0f;
    float heightDips = 0.0f;
    float dpiScale = 1.0f;
    bool useExternalSurface = false;
    bool externalSurfacePending = false;
    winrt::Windows::UI::Composition::ICompositionSurface externalSurface{ nullptr };
    MaterialKind materialKind = MaterialKind::LiquidGlassIos26;
    winrt::Windows::UI::Color tintColor{ 0, 255, 255, 255 };
    float tintOpacity = 0.0f;
    float rimDarkening = 0.0f;
    float specularIntensity = 0.5f;
    float fresnel = 0.85f;
    float lightDirX = -0.6f;
    float lightDirY = -0.8f;
    bool clipEnabled = false;
    bool disableShadow = false;
    std::vector<SquircleRect> clipRects;
    bool animationsEnabled = true;
    bool hoverEligible = false;
    bool isDocked = false;
    float blurDips = 0.0f;
    float luminosityOpacity = -1.0f;
    float noiseOpacity = -1.0f;
    winrt::Windows::UI::Color strokeColor{ 0, 255, 255, 255 };
    float strokeOpacity = -1.0f;
    uint32_t appearanceFlags = 0u;
    bool hasResolvedAppearance = false;
    float minBackgroundY = 0.0f;
    float maxBackgroundY = 1.0f;
    // Stream D own-layer motion (T1): Offset/Scale/Opacity and explicit clip transition flag.
    float motionOffsetX = 0.0f;
    float motionOffsetY = 0.0f;
    float motionScale = 1.0f;
    float motionOpacity = 1.0f;
    bool motionClipTransition = false;
    // v1.3 T1 local per-shape presence/interaction (parallel to clipRects, optional).
    // When enabled, T1 never scales the whole panel with a dominant record.
    bool useLocalShapeStates = false;
    std::vector<T1LocalShapeState> localShapeStates;
    // QPC timestamp used to sample the Ready-gated T1<->T2 blend (0 = last stored timestamp).
    uint64_t nowQpc = 0u;
};

// Reusable Windows.UI.Composition visual hierarchy for one taskbar or overflow host element (fixes D4).
// Uses non-clipping m_root so outer AA vector rims (ShapeVisual) and inverse-clipped DropShadow never slice glass corners.
class PersistentGlassVisualTree {
public:
    PersistentGlassVisualTree() = default;
    ~PersistentGlassVisualTree() { reset(); }

    PersistentGlassVisualTree(const PersistentGlassVisualTree&) = delete;
    PersistentGlassVisualTree& operator=(const PersistentGlassVisualTree&) = delete;

    // Creates the non-clipping ContainerVisual + shadow/glass/rim hierarchy once for `compositor`.
    bool ensure_initialized(const winrt::Windows::UI::Composition::Compositor& compositor) noexcept;

    // Updates dimensions, surface/backdrop/effect brushes, clip geometry, vector rims, shadow, and animations in-place.
    void update(const VisualUpdateParams& params) noexcept;
    void update(const VisualUpdateParams& params, uint64_t nowQpc) noexcept;

    // Enables or disables the compositor-side radial hover specular sheen driven by `pointerProps`.
    void set_hover_active(
        bool hovered,
        const winrt::Windows::UI::Composition::CompositionPropertySet& pointerProps,
        float specularIntensity,
        bool animationsEnabled) noexcept;

    // Stream D: apply sampled T1 own-layer motion (Offset, Scale, Opacity) without touching native glyphs.
    void apply_motion_visual(
        float offsetX,
        float offsetY,
        float scale,
        float opacity,
        bool animationsEnabled) noexcept;

    // Stream D: press compresses own highlight to 0.96 and lowers reflection by 20%.
    // Caller must reset on PointerReleased/Canceled/CaptureLost/leave/removal.
    void set_press_active(bool pressed, bool animationsEnabled) noexcept;

    // Stream D: immediate cancel of hover/press effects (reduced motion, High Contrast, leave, removal).
    void reset_interaction(bool animationsEnabled) noexcept;

    // v1.3 T1 <-> T2 source handoff. Begin keeps the current source visible until Ready
    // (same monitor/epoch/generation/transitionId, valid first frame, within 500 ms).
    // Ready then blends linearly for 150 ms; Failed/timeout/device loss keeps T1.
    bool begin_source_switch(
        uint32_t monitorKey,
        uint32_t epoch,
        uint32_t generation,
        uint64_t transitionId,
        uint64_t nowQpc,
        T1SourceKind target,
        uint32_t blendDurationMs = kMotionSourceBlendDefaultMs) noexcept;
    bool notify_source_ready(
        uint32_t epoch,
        uint32_t generation,
        uint64_t transitionId,
        uint64_t nowQpc,
        bool firstFrameValid = true) noexcept;
    bool notify_source_failed(uint64_t transitionId) noexcept;
    // Same bound surface may present a new generation without a visual T2->T2 blend.
    // The transition identity changes only after that generation's own Ready.
    bool accept_external_generation(
        uint32_t epoch,
        uint32_t generation,
        uint64_t transitionId,
        const winrt::Windows::UI::Composition::ICompositionSurface& surface,
        uint64_t nowQpc) noexcept;
    bool notify_device_lost(uint64_t transitionId = 0u) noexcept;
    void notify_surface_released(uint64_t transitionId) noexcept;
    uint64_t pending_release_transition_id() const noexcept {
        return m_pendingReleaseTransitionIds.empty() ? 0u : m_pendingReleaseTransitionIds.front();
    }
    uint64_t take_pending_release_transition_id() noexcept;

    // Allows native Mica blurred-wallpaper brush probe to re-evaluate after resume/theme/unlock.
    void refresh_wallpaper_brush_on_resume() noexcept {
        if (!m_blurredWallpaperBrush) {
            m_micaBrushAttempted = false;
        }
    }

    void reset() noexcept;

    winrt::Windows::UI::Composition::ContainerVisual root_visual() const noexcept { return m_root; }
    winrt::Windows::UI::Composition::ContainerVisual glass_visual() const noexcept { return m_glass; }
    // Dedicated clip-transition opacity layer inside m_glass so motionOpacity and clip fade
    // never fight over the same Opacity property.
    winrt::Windows::UI::Composition::ContainerVisual content_visual() const noexcept { return m_content; }
    winrt::Windows::UI::Composition::SpriteVisual shadow_visual() const noexcept { return m_shadowSprite; }
    winrt::Windows::UI::Composition::ShapeVisual rim_visual() const noexcept { return m_rimVisual; }
    winrt::Windows::UI::Composition::SpriteVisual external_visual() const noexcept { return m_externalSprite; }
    winrt::Windows::UI::Composition::SpriteVisual backdrop_visual() const noexcept { return m_backdropSprite; }
    winrt::Windows::UI::Composition::SpriteVisual tint_visual() const noexcept { return m_tintSprite; }
    winrt::Windows::UI::Composition::SpriteVisual noise_visual() const noexcept { return m_noiseSprite; }
    winrt::Windows::UI::Composition::SpriteVisual highlight_visual() const noexcept { return m_highlightSprite; }
    winrt::Windows::UI::Composition::ShapeVisual body_visual() const noexcept { return m_bodyVisual; }
    winrt::Windows::UI::Composition::ShapeVisual inner_shadow_visual() const noexcept { return m_innerShadowVisual; }

    uint32_t creation_count() const noexcept { return m_creationCount; }
    uint32_t clip_update_count() const noexcept { return m_clipUpdateCount; }
    uint32_t geometry_full_rebuild_count() const noexcept { return m_geometryFullRebuildCount; }
    uint32_t geometry_inplace_update_count() const noexcept { return m_geometryInplaceUpdateCount; }
    uint32_t noise_creation_count() const noexcept { return m_noiseCreationCount; }
    bool native_mica_active() const noexcept { return m_nativeMicaActive; }
    bool native_mica_attempted() const noexcept { return m_micaBrushAttempted; }
    bool noise_surface_ready() const noexcept { return m_noiseBrush != nullptr; }
    bool mica_effect_ready() const noexcept { return m_micaEffectBrush != nullptr; }
    bool acrylic_effect_ready() const noexcept { return m_acrylicEffectBrush != nullptr; }
    bool blur_effect_ready() const noexcept { return m_blurEffectBrush != nullptr; }
    winrt::Windows::UI::Composition::CompositionBrush last_in_process_backdrop_brush() const noexcept { return m_lastInProcessBackdropBrush; }
    winrt::Windows::UI::Composition::CompositionBrush last_blend_old_brush() const noexcept { return m_lastBlendOldBrush; }
    winrt::Windows::UI::Composition::CompositionBrush last_blend_new_brush() const noexcept { return m_lastBlendNewBrush; }
    bool backdrop_brush_ready() const noexcept { return m_backdropBrush != nullptr; }
    float last_applied_blur_std_dev() const noexcept { return m_lastAppliedBlurStdDev; }
    float last_applied_lin_y_intercept() const noexcept { return m_lastAppliedLinYIntercept; }
    float last_applied_lin_slope() const noexcept { return m_lastAppliedLinSlope; }
    uint32_t body_shape_count() const noexcept {
        return m_bodyVisual ? static_cast<uint32_t>(m_bodyVisual.Shapes().Size()) : 0u;
    }
    uint32_t rim_shape_count() const noexcept {
        return m_rimVisual ? static_cast<uint32_t>(m_rimVisual.Shapes().Size()) : 0u;
    }
    uint32_t inner_shadow_shape_count() const noexcept {
        return m_innerShadowVisual ? static_cast<uint32_t>(m_innerShadowVisual.Shapes().Size()) : 0u;
    }
    uint32_t content_child_count() const noexcept {
        return m_content ? static_cast<uint32_t>(m_content.Children().Count()) : 0u;
    }
    uint32_t last_clip_rect_count() const noexcept { return static_cast<uint32_t>(m_lastClipRects.size()); }
    const std::vector<SquircleRect>& last_clip_rects() const noexcept { return m_lastClipRects; }
    bool local_shape_states_active() const noexcept { return m_localShapeStatesActive; }
    const std::vector<T1LocalShapeState>& last_local_shape_states() const noexcept { return m_lastLocalShapeStates; }
    uint32_t capabilities_mask() const noexcept { return m_capabilitiesMask; }
    bool animations_enabled() const noexcept { return m_animationsApplied; }
    bool is_hovered() const noexcept { return m_isHovered; }
    bool is_pressed() const noexcept { return m_pressed; }
    float highlight_scale() const noexcept { return m_highlightScale; }
    float reflection_gain() const noexcept { return m_reflectionGain; }
    float highlight_opacity_target() const noexcept { return m_highlightOpacityTarget; }
    float highlight_glow_radius_dips() const noexcept { return m_highlightGlowRadiusDips; }
    float hover_weight() const noexcept { return m_hoverWeight; }
    float press_weight() const noexcept { return m_pressWeight; }
    float body_slope_gain() const noexcept {
        return m_localShapeStatesActive ? 1.0f : t1_hover_body_gain(m_hoverWeight, m_pressWeight);
    }
    uint32_t last_highlight_duration_ms() const noexcept { return m_lastHighlightDurationMs; }
    bool last_highlight_spring() const noexcept { return m_lastHighlightSpring; }
    float last_resolved_light_x() const noexcept { return m_lastLightX; }
    float last_resolved_light_y() const noexcept { return m_lastLightY; }
    float last_rim_stroke_dips() const noexcept { return m_lastRimStrokeDips; }
    uint32_t motion_apply_count() const noexcept { return m_motionApplyCount; }
    uint32_t clip_transition_count() const noexcept { return m_clipTransitionCount; }

    // v1.3 source handoff and single-glint diagnostics.
    SourceSwitchPhase source_switch_phase() const noexcept { return m_sourceSwitch.phase; }
    bool source_switch_active() const noexcept { return m_sourceSwitchActive; }
    uint64_t source_switch_transition_id() const noexcept { return m_sourceSwitch.transitionId; }
    uint32_t source_switch_epoch() const noexcept { return m_sourceSwitch.epoch; }
    uint32_t source_switch_generation() const noexcept { return m_sourceSwitch.generation; }
    T1SourceKind active_source() const noexcept { return m_activeSource; }
    T1SourceKind pending_source() const noexcept { return m_pendingTarget; }
    bool external_visible() const noexcept { return m_externalShown; }
    bool blend_active() const noexcept { return m_blendInProgress; }
    float blend_progress() const noexcept { return m_blendProgress; }
    float blend_old_weight() const noexcept { return m_blendOldWeight; }
    float blend_new_weight() const noexcept { return m_blendNewWeight; }
    T1SourceBlendMode source_blend_mode() const noexcept { return m_lastBlendMode; }
    T1SourceFallbackReason source_fallback_reason() const noexcept { return m_lastFallbackReason; }
    uint32_t rejected_ready_count() const noexcept { return m_rejectedReadyCount; }
    bool arithmetic_blend_available() const noexcept { return m_blendFactory != nullptr; }
    T1GlintOwner glint_owner() const noexcept { return m_glintOwner; }
    uint64_t active_external_transition_id() const noexcept { return m_activeExternalTransitionId; }

private:
    void apply_implicit_animations(bool enable) noexcept;
    void apply_highlight_scale(
        float targetScale,
        uint32_t durationMs,
        bool animationsEnabled,
        bool spring,
        float dampingRatio = kCalmHoverDamping) noexcept;
    void animate_highlight_opacity(float targetOpacity, uint32_t durationMs, bool animationsEnabled) noexcept;
    void configure_highlight_radius(bool pressed) noexcept;
    void apply_layer_interaction_opacity() noexcept;
    void try_init_effect_brush() noexcept;
    void try_init_blend_graph() noexcept;
    void try_init_blurred_wallpaper_brush() noexcept;
    void try_init_noise_layer() noexcept;
    struct GeoSlot {
        winrt::Windows::UI::Composition::CompositionSpriteShape shape{ nullptr };
        winrt::Windows::UI::Composition::CompositionGeometry geometry{ nullptr };
    };
    winrt::Windows::UI::Composition::CompositionSpriteShape acquire_shape_slot(
        std::vector<GeoSlot>& pool,
        size_t& used,
        const std::vector<SquircleRect>& rects,
        bool allowRounded,
        bool inPlace);
    bool can_update_geometry_in_place(const VisualUpdateParams& params) const noexcept;
    bool rebuild_geometry_and_rims(const VisualUpdateParams& params, bool inPlace);
    void advance_source_switch(uint64_t nowQpc) noexcept;
    void settle_source_switch(T1SourceKind newKind) noexcept;
    void cancel_source_switch_for_policy(T1SourceFallbackReason reason) noexcept;
    bool setup_blend_brush() noexcept;
    void queue_pending_release(uint64_t transitionId) noexcept;

    winrt::Windows::UI::Composition::Compositor m_compositor{ nullptr };
    winrt::Windows::UI::Composition::ContainerVisual m_root{ nullptr };
    winrt::Windows::UI::Composition::ContainerVisual m_glass{ nullptr };
    winrt::Windows::UI::Composition::ContainerVisual m_content{ nullptr };

    winrt::Windows::UI::Composition::SpriteVisual m_shadowSprite{ nullptr };
    winrt::Windows::UI::Composition::DropShadow m_dropShadow{ nullptr };
    winrt::Windows::UI::Composition::ShapeVisual m_maskShapes{ nullptr };
    winrt::Windows::UI::Composition::CompositionVisualSurface m_maskSurface{ nullptr };
    winrt::Windows::UI::Composition::CompositionSurfaceBrush m_maskSurfaceBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionColorBrush m_maskFillBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionPathGeometry m_shadowInvGeo{ nullptr };
    winrt::Windows::UI::Composition::CompositionGeometricClip m_shadowInvClip{ nullptr };

    winrt::Windows::UI::Composition::SpriteVisual m_externalSprite{ nullptr };
    winrt::Windows::UI::Composition::CompositionSurfaceBrush m_externalBrush{ nullptr };
    void* m_lastExternalSurfaceAbi = nullptr;

    winrt::Windows::UI::Composition::SpriteVisual m_backdropSprite{ nullptr };
    winrt::Windows::UI::Composition::CompositionBackdropBrush m_backdropBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionBackdropBrush m_hostBackdropBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionBackdropBrush m_blurredWallpaperBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionEffectFactory m_micaEffectFactory{ nullptr };
    winrt::Windows::UI::Composition::CompositionEffectBrush m_micaEffectBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionEffectFactory m_acrylicEffectFactory{ nullptr };
    winrt::Windows::UI::Composition::CompositionEffectBrush m_acrylicEffectBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionEffectFactory m_blurEffectFactory{ nullptr };
    winrt::Windows::UI::Composition::CompositionEffectBrush m_blurEffectBrush{ nullptr };

    winrt::Windows::UI::Composition::SpriteVisual m_tintSprite{ nullptr };
    winrt::Windows::UI::Composition::CompositionColorBrush m_tintBrush{ nullptr };

    winrt::Windows::UI::Composition::SpriteVisual m_noiseSprite{ nullptr };
    winrt::Windows::UI::Composition::CompositionBrush m_noiseBrush{ nullptr };
    std::shared_ptr<void> m_sharedNoiseHandle;

    winrt::Windows::UI::Composition::ShapeVisual m_bodyVisual{ nullptr };
    winrt::Windows::UI::Composition::ShapeVisual m_innerShadowVisual{ nullptr };
    float m_lastBodySpecular = -1.0f;
    float m_lastBodyLightX = -99.0f;
    float m_lastBodyLightY = -99.0f;
    bool m_lastUseExternalSurface = false;
    MaterialKind m_lastMaterialKind = MaterialKind::Clear;
    bool m_lastIsDocked = false;
    bool m_lastClipEnabled = false;
    float m_lastDpiScale = -1.0f;
    float m_lastFresnel = -1.0f;
    float m_lastTintOpacity = -1.0f;
    float m_lastRimDarkening = -1.0f;
    float m_lastBlurDips = -1.0f;
    float m_lastLumOpacity = -1.0f;
    float m_lastNoiseOpacity = -1.0f;
    float m_lastStrokeOpacity = -1.0f;
    uint32_t m_lastAppearanceFlags = 0u;
    bool m_lastHasResolvedAppearance = false;
    winrt::Windows::UI::Color m_lastTintColor{ 0, 0, 0, 0 };
    winrt::Windows::UI::Color m_lastStrokeColor{ 0, 255, 255, 255 };

    winrt::Windows::UI::Composition::SpriteVisual m_highlightSprite{ nullptr };
    winrt::Windows::UI::Composition::CompositionRadialGradientBrush m_highlightBrush{ nullptr };
    winrt::Windows::UI::Composition::ExpressionAnimation m_hoverOffsetExpr{ nullptr };

    // v1.3 source handoff (T1 <-> T2) and single glint ownership.
    winrt::Windows::UI::Composition::CompositionEffectFactory m_blendFactory{ nullptr };
    winrt::Windows::UI::Composition::CompositionEffectBrush m_blendBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionBrush m_lastInProcessBackdropBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionBrush m_lastBlendOldBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionBrush m_lastBlendNewBrush{ nullptr };
    winrt::Windows::UI::Composition::CompositionSurfaceBrush m_pendingExternalBrush{ nullptr };
    winrt::Windows::UI::Composition::ICompositionSurface m_pendingExternalSurface{ nullptr };
    winrt::Windows::UI::Composition::ICompositionSurface m_activeExternalSurface{ nullptr };
    void* m_pendingExternalAbi = nullptr;
    void* m_activeExternalAbi = nullptr;
    SourceSwitchState m_sourceSwitch{};
    uint64_t m_sourceSwitchBeginQpc = 0u;
    uint64_t m_lastNowQpc = 0u;
    std::vector<uint64_t> m_pendingReleaseTransitionIds;
    uint64_t m_activeExternalTransitionId = 0u;
    uint32_t m_rejectedReadyCount = 0u;
    bool m_sourceSwitchActive = false;
    T1SourceKind m_activeSource = T1SourceKind::InProcess;
    T1SourceKind m_pendingTarget = T1SourceKind::InProcess;
    T1SourceKind m_previousSource = T1SourceKind::InProcess;
    T1SourceBlendMode m_lastBlendMode = T1SourceBlendMode::None;
    T1SourceFallbackReason m_lastFallbackReason = T1SourceFallbackReason::None;
    T1GlintOwner m_glintOwner = T1GlintOwner::None;
    float m_blendProgress = 0.0f;
    float m_blendOldWeight = 1.0f;
    float m_blendNewWeight = 0.0f;
    float m_t1LayerWeight = 1.0f;
    float m_noiseLayerOpacity = 0.0f;
    bool m_blendInProgress = false;
    bool m_externalShown = false;

    float m_hoverWeight = 0.0f;
    float m_pressWeight = 0.0f;
    float m_lastSpecular = 0.5f;
    float m_highlightOpacityTarget = 0.0f;
    float m_highlightGlowRadiusDips = 0.0f;
    float m_highlightMinDimDips = 24.0f;
    uint32_t m_lastHighlightDurationMs = 0u;
    bool m_lastHighlightSpring = false;
    float m_lastLightX = 0.52f;
    float m_lastLightY = 0.85f;
    float m_lastRimStrokeDips = 1.0f;
    std::vector<T1LocalShapeState> m_lastLocalShapeStates;

    winrt::Windows::UI::Composition::ShapeVisual m_rimVisual{ nullptr };
    winrt::Windows::UI::Composition::CompositionColorBrush m_outerFrameBrush{ nullptr };

    winrt::Windows::UI::Composition::CompositionPathGeometry m_clipPathGeo{ nullptr };
    winrt::Windows::UI::Composition::CompositionGeometricClip m_clip{ nullptr };
    bool m_clipAttached = false;
    bool m_lastShadowVisible = false;
    std::vector<SquircleRect> m_lastClipRects;
    float m_lastGeoWidth = 0.0f;
    float m_lastGeoHeight = 0.0f;

    winrt::Windows::UI::Composition::ImplicitAnimationCollection m_implicitAnims{ nullptr };
    bool m_hasAppliedAnimationsState = false;
    bool m_animationsApplied = false;
    bool m_micaBrushAttempted = false;
    bool m_nativeMicaActive = false;

    float m_widthDips = 0.0f;
    float m_heightDips = 0.0f;
    float m_lastAppliedBlurStdDev = 0.0f;
    float m_lastAppliedLinYIntercept = 0.0f;
    float m_lastAppliedLinSlope = 1.0f;
    float m_lastMinBgY = 0.0f;
    float m_lastMaxBgY = 1.0f;
    bool m_isHovered = false;
    bool m_pressed = false;
    bool m_systemEffectsBlocked = false;
    float m_hoverBaseOpacity = 0.0f;
    float m_highlightScale = 1.0f;
    float m_reflectionGain = 1.0f;
    float m_lastMotionOffsetX = 0.0f;
    float m_lastMotionOffsetY = 0.0f;
    float m_lastMotionScale = 1.0f;
    float m_lastMotionOpacity = 1.0f;
    uint32_t m_motionApplyCount = 0;
    uint32_t m_clipTransitionCount = 0;
    bool m_localShapeStatesActive = false;
    uint32_t m_creationCount = 0;
    uint32_t m_clipUpdateCount = 0;
    uint32_t m_noiseCreationCount = 0;
    uint32_t m_capabilitiesMask = 0;
    std::vector<GeoSlot> m_maskShapeCache;
    std::vector<GeoSlot> m_bodyShapeCache;
    std::vector<GeoSlot> m_innerShapeCache;
    std::vector<GeoSlot> m_rimShapeCache;
    uint32_t m_geometryFullRebuildCount = 0;
    uint32_t m_geometryInplaceUpdateCount = 0;
    bool m_geoPoolsBuilt = false;
};

} // namespace roundly::tap
