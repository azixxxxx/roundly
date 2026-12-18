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

inline constexpr uint32_t kT1CapEffectBrush       = 1u << 0;
inline constexpr uint32_t kT1CapRimShapes         = 1u << 1;
inline constexpr uint32_t kT1CapShadowMask        = 1u << 2;
inline constexpr uint32_t kT1CapBlurredWallpaper  = 1u << 3;
inline constexpr uint32_t kT1CapNoiseTile         = 1u << 4;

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

    uint32_t creation_count() const noexcept { return m_creationCount; }
    uint32_t clip_update_count() const noexcept { return m_clipUpdateCount; }
    uint32_t noise_creation_count() const noexcept { return m_noiseCreationCount; }
    bool native_mica_active() const noexcept { return m_nativeMicaActive; }
    bool native_mica_attempted() const noexcept { return m_micaBrushAttempted; }
    bool noise_surface_ready() const noexcept { return m_noiseBrush != nullptr; }
    bool mica_effect_ready() const noexcept { return m_micaEffectBrush != nullptr; }
    bool acrylic_effect_ready() const noexcept { return m_acrylicEffectBrush != nullptr; }
    bool blur_effect_ready() const noexcept { return m_blurEffectBrush != nullptr; }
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
    uint32_t capabilities_mask() const noexcept { return m_capabilitiesMask; }
    bool animations_enabled() const noexcept { return m_animationsApplied; }
    bool is_hovered() const noexcept { return m_isHovered; }
    bool is_pressed() const noexcept { return m_pressed; }
    float highlight_scale() const noexcept { return m_highlightScale; }
    float reflection_gain() const noexcept { return m_reflectionGain; }
    uint32_t motion_apply_count() const noexcept { return m_motionApplyCount; }
    uint32_t clip_transition_count() const noexcept { return m_clipTransitionCount; }

private:
    void apply_implicit_animations(bool enable) noexcept;
    void apply_highlight_scale(float targetScale, uint32_t durationMs, bool animationsEnabled, bool spring) noexcept;
    void try_init_effect_brush() noexcept;
    void try_init_blurred_wallpaper_brush() noexcept;
    void try_init_noise_layer() noexcept;
    void rebuild_geometry_and_rims(const VisualUpdateParams& params);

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
    uint32_t m_creationCount = 0;
    uint32_t m_clipUpdateCount = 0;
    uint32_t m_noiseCreationCount = 0;
    uint32_t m_capabilitiesMask = 0;
};

} // namespace roundly::tap
