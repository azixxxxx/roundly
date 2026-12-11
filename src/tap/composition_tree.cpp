#include "composition_tree.h"
#include "roundly_visual_constants.h"

#include <d2d1effects.h>
#include <windows.graphics.effects.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Effects.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wge = winrt::Windows::Graphics::Effects;
namespace wuc = winrt::Windows::UI::Composition;

namespace roundly::tap {

namespace {

inline constexpr GUID kEffectBlendClsid =
    { 0x81c5b77b, 0x13f8, 0x4cdd, { 0xad, 0x20, 0xc8, 0x90, 0x54, 0x7a, 0xc6, 0x5d } };
inline constexpr GUID kEffectCompositeClsid =
    { 0x48fc9f51, 0xf6ac, 0x48f1, { 0x8b, 0x58, 0x3b, 0x28, 0xac, 0x46, 0xf7, 0x6d } };
inline constexpr GUID kEffectFloodClsid =
    { 0x61c23c20, 0xae69, 0x4d8e, { 0x94, 0xcf, 0x50, 0x07, 0x8d, 0xf6, 0x38, 0xf2 } };

class D2DFloodEffect : public winrt::implements<
    D2DFloodEffect,
    wge::IGraphicsEffect,
    wge::IGraphicsEffectSource,
    ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
public:
    D2DFloodEffect(std::wstring name, float r, float g, float b, float a)
        : m_name(std::move(name)), m_rgba{ r, g, b, a } {}

    winrt::hstring Name() const { return winrt::hstring(m_name); }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        if (!id) return E_POINTER;
        *id = kEffectFloodClsid;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR name,
        UINT* index,
        ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override {
        if (!name || !index || !mapping) return E_POINTER;
        if (wcscmp(name, L"Color") == 0) {
            *index = D2D1_FLOOD_PROP_COLOR;
            *mapping = ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_COLOR_TO_VECTOR4;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index, ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (!value) return E_POINTER;
        *value = nullptr;
        if (index != D2D1_FLOOD_PROP_COLOR) return E_INVALIDARG;
        try {
            auto pv = wf::PropertyValue::CreateSingleArray(m_rgba).as<wf::IPropertyValue>();
            return pv.as(IID_PPV_ARGS(value));
        } catch (...) {
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT, ABI::Windows::Graphics::Effects::IGraphicsEffectSource** source) noexcept override {
        if (source) *source = nullptr;
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 0;
        return S_OK;
    }

private:
    std::wstring m_name;
    std::array<float, 4> m_rgba{};
};

class D2DMergeEffect : public winrt::implements<
    D2DMergeEffect,
    wge::IGraphicsEffect,
    wge::IGraphicsEffectSource,
    ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
public:
    D2DMergeEffect(GUID effectId, uint32_t modeValue, wge::IGraphicsEffectSource s0, wge::IGraphicsEffectSource s1)
        : m_effectId(effectId), m_mode(modeValue), m_sources{ std::move(s0), std::move(s1) } {}

    winrt::hstring Name() const { return winrt::hstring(m_name); }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        if (!id) return E_POINTER;
        *id = m_effectId;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR,
        UINT*,
        ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING*) noexcept override {
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index, ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (!value) return E_POINTER;
        *value = nullptr;
        if (index != 0) return E_INVALIDARG;
        try {
            auto pv = wf::PropertyValue::CreateUInt32(m_mode).as<wf::IPropertyValue>();
            return pv.as(IID_PPV_ARGS(value));
        } catch (...) {
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index, ABI::Windows::Graphics::Effects::IGraphicsEffectSource** source) noexcept override {
        if (!source) return E_POINTER;
        *source = nullptr;
        if (index >= 2 || !m_sources[index]) return E_INVALIDARG;
        return m_sources[index].as(IID_PPV_ARGS(source));
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 2;
        return S_OK;
    }

private:
    GUID m_effectId{};
    uint32_t m_mode = 0;
    std::wstring m_name;
    std::array<wge::IGraphicsEffectSource, 2> m_sources;
};

uint8_t scale_alpha(float a) noexcept {
    return static_cast<uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f));
}

} // namespace

bool query_system_animations_enabled() noexcept {
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
    return true;
}

bool query_battery_saver_active() noexcept {
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        return sps.SystemStatusFlag != 0;
    }
    return false;
}

bool squircle_rects_approx_equal(
    const std::vector<SquircleRect>& a,
    const std::vector<SquircleRect>& b,
    float eps) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::fabs(a[i].x - b[i].x) > eps ||
            std::fabs(a[i].y - b[i].y) > eps ||
            std::fabs(a[i].w - b[i].w) > eps ||
            std::fabs(a[i].h - b[i].h) > eps ||
            std::fabs(a[i].cornerRadius - b[i].cornerRadius) > eps ||
            std::fabs(a[i].squircleExp - b[i].squircleExp) > eps) {
            return false;
        }
    }
    return true;
}

void PersistentGlassVisualTree::try_init_effect_brush() noexcept {
    try {
        if (!m_compositor || !m_hostBackdropBrush || m_effectBrush) {
            return;
        }
        wuc::CompositionEffectSourceParameter backdropParam(L"Backdrop");
        auto lumFlood = winrt::make<D2DFloodEffect>(L"Lum", 0.14f, 0.15f, 0.19f, 0.45f);
        auto tintFlood = winrt::make<D2DFloodEffect>(L"Tint", 0.90f, 0.94f, 1.0f, 0.18f);
        auto lumBlend = winrt::make<D2DMergeEffect>(
            kEffectBlendClsid,
            static_cast<uint32_t>(D2D1_BLEND_MODE_LUMINOSITY),
            backdropParam.as<wge::IGraphicsEffectSource>(),
            lumFlood);
        auto tintComposite = winrt::make<D2DMergeEffect>(
            kEffectCompositeClsid,
            static_cast<uint32_t>(D2D1_COMPOSITE_MODE_SOURCE_OVER),
            lumBlend,
            tintFlood);

        std::vector<winrt::hstring> animatable = { winrt::hstring(L"Lum.Color"), winrt::hstring(L"Tint.Color") };
        m_effectFactory = m_compositor.CreateEffectFactory(tintComposite, animatable);
        if (m_effectFactory) {
            m_effectBrush = m_effectFactory.CreateBrush();
            if (m_effectBrush) {
                m_effectBrush.SetSourceParameter(L"Backdrop", m_hostBackdropBrush);
                m_capabilitiesMask |= kT1CapEffectBrush;
            }
        }
    } catch (...) {
        m_effectBrush = nullptr;
        m_effectFactory = nullptr;
    }
}

bool PersistentGlassVisualTree::ensure_initialized(const wuc::Compositor& compositor) noexcept {
    try {
        if (!compositor) return false;
        if (m_root && m_compositor == compositor) {
            return true;
        }
        if (m_root) {
            reset();
        }

        m_compositor = compositor;
        m_capabilitiesMask = 0;

        // Unclipped root holds shadow layer, clipped glass container, and unclipped vector rim overlay.
        m_root = compositor.CreateContainerVisual();
        m_root.Offset(wfn::float3{ 0.0f, 0.0f, 0.0f });

        // Tier A: Inverse-clipped soft elevation shadow behind glass (never darkens interior)
        m_maskFillBrush = compositor.CreateColorBrush(winrt::Windows::UI::Color{ 255, 0, 0, 0 });
        m_maskShapes = compositor.CreateShapeVisual();
        m_shadowSprite = compositor.CreateSpriteVisual();
        m_shadowSprite.Brush(compositor.CreateColorBrush(winrt::Windows::UI::Color{ 0, 0, 0, 0 }));
        m_shadowSprite.IsVisible(false);
        try {
            m_maskSurface = compositor.CreateVisualSurface();
            m_maskSurface.SourceVisual(m_maskShapes);
            m_maskSurfaceBrush = compositor.CreateSurfaceBrush(m_maskSurface);
            m_dropShadow = compositor.CreateDropShadow();
            m_dropShadow.Color(winrt::Windows::UI::Color{ 255, 0, 0, 0 });
            m_dropShadow.Offset(wfn::float3{ 0.0f, 1.0f, 0.0f });
            // Tail at kVisualBleedDips (4 DIP) stays strictly below kShadowAlphaCutoff (0.5/255)
            m_dropShadow.BlurRadius(3.5f);
            m_dropShadow.Opacity(0.28f);
            m_dropShadow.Mask(m_maskSurfaceBrush);
            m_shadowSprite.Shadow(m_dropShadow);
            m_capabilitiesMask |= kT1CapShadowMask;
        } catch (...) {
            m_dropShadow = nullptr;
            m_maskSurfaceBrush = nullptr;
            m_maskSurface = nullptr;
        }

        // Tier B: Clipped glass container (HostBackdrop / EffectBrush / External T2 / Sheen / Hover)
        m_glass = compositor.CreateContainerVisual();
        m_glass.Offset(wfn::float3{ 0.0f, 0.0f, 0.0f });

        // Layer 1: Out-of-process D3D11/DirectComposition surface (T2/T3)
        m_externalBrush = compositor.CreateSurfaceBrush();
        m_externalBrush.Stretch(wuc::CompositionStretch::Fill);
        m_externalSprite = compositor.CreateSpriteVisual();
        m_externalSprite.Brush(m_externalBrush);
        m_externalSprite.IsVisible(false);

        // Layer 2: In-process WinUI-style Luminosity+Tint Acrylic EffectBrush over HostBackdropBrush (with fallback)
        m_hostBackdropBrush = compositor.CreateHostBackdropBrush();
        try_init_effect_brush();
        m_backdropSprite = compositor.CreateSpriteVisual();
        m_backdropSprite.Brush(m_effectBrush ? m_effectBrush.as<wuc::CompositionBrush>() : m_hostBackdropBrush.as<wuc::CompositionBrush>());
        m_backdropSprite.IsVisible(false);

        // Layer 3: Fallback tint / Solid / Clear overlay
        m_tintBrush = compositor.CreateColorBrush(winrt::Windows::UI::Color{ 0, 255, 255, 255 });
        m_tintSprite = compositor.CreateSpriteVisual();
        m_tintSprite.Brush(m_tintBrush);
        m_tintSprite.IsVisible(false);

        // Layer 4: Per-island optical depth & specular cap vector shapes inside clip
        m_bodyVisual = compositor.CreateShapeVisual();
        m_bodyVisual.IsVisible(false);

        // Layer 5: Compositor-side hover specular highlight
        m_highlightBrush = compositor.CreateRadialGradientBrush();
        m_highlightBrush.MappingMode(wuc::CompositionMappingMode::Relative);
        m_highlightBrush.EllipseCenter(wfn::float2{ 0.5f, 0.5f });
        m_highlightBrush.EllipseRadius(wfn::float2{ 0.5f, 0.5f });
        auto stops = m_highlightBrush.ColorStops();
        stops.Append(compositor.CreateColorGradientStop(0.0f, winrt::Windows::UI::Color{ 255, 255, 255, 255 }));
        stops.Append(compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ 96, 255, 255, 255 }));
        stops.Append(compositor.CreateColorGradientStop(1.0f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));

        m_highlightSprite = compositor.CreateSpriteVisual();
        m_highlightSprite.Brush(m_highlightBrush);
        m_highlightSprite.Opacity(0.0f);
        m_highlightSprite.IsVisible(false);

        auto glassChildren = m_glass.Children();
        glassChildren.InsertAtTop(m_externalSprite);
        glassChildren.InsertAtTop(m_backdropSprite);
        glassChildren.InsertAtTop(m_tintSprite);
        glassChildren.InsertAtTop(m_bodyVisual);
        glassChildren.InsertAtTop(m_highlightSprite);

        // Tier C: Crisp vector AA rim overlay (3 concentric strokes per island/circle)
        m_outerFrameBrush = compositor.CreateColorBrush(winrt::Windows::UI::Color{ 76, 0, 0, 0 });
        m_rimVisual = compositor.CreateShapeVisual();
        m_rimVisual.IsVisible(false);
        m_capabilitiesMask |= kT1CapRimShapes;

        auto rootChildren = m_root.Children();
        rootChildren.InsertAtTop(m_shadowSprite);
        rootChildren.InsertAtTop(m_glass);
        rootChildren.InsertAtTop(m_rimVisual);

        // Reusable 200 ms implicit animations collection
        auto ease = compositor.CreateCubicBezierEasingFunction(
            wfn::float2{ 0.16f, 1.0f },
            wfn::float2{ 0.30f, 1.0f });

        auto sizeAnim = compositor.CreateVector2KeyFrameAnimation();
        sizeAnim.Target(L"Size");
        sizeAnim.Duration(std::chrono::milliseconds(200));
        sizeAnim.InsertExpressionKeyFrame(1.0f, L"this.FinalValue", ease);

        auto opacityAnim = compositor.CreateScalarKeyFrameAnimation();
        opacityAnim.Target(L"Opacity");
        opacityAnim.Duration(std::chrono::milliseconds(200));
        opacityAnim.InsertExpressionKeyFrame(1.0f, L"this.FinalValue", ease);

        m_implicitAnims = compositor.CreateImplicitAnimationCollection();
        m_implicitAnims.Insert(L"Size", sizeAnim);
        m_implicitAnims.Insert(L"Opacity", opacityAnim);

        m_hasAppliedAnimationsState = false;
        m_animationsApplied = false;
        m_clipAttached = false;
        m_lastShadowVisible = false;
        m_isHovered = false;
        ++m_creationCount;
        return true;
    } catch (...) {
        reset();
        return false;
    }
}

void PersistentGlassVisualTree::apply_implicit_animations(bool enable) noexcept {
    if (!m_root) return;
    if (m_hasAppliedAnimationsState && m_animationsApplied == enable) {
        return;
    }
    try {
        wuc::ImplicitAnimationCollection col = enable ? m_implicitAnims : nullptr;
        m_root.ImplicitAnimations(col);
        if (m_glass) m_glass.ImplicitAnimations(col);
        if (m_shadowSprite) m_shadowSprite.ImplicitAnimations(col);
        if (m_externalSprite) m_externalSprite.ImplicitAnimations(col);
        if (m_backdropSprite) m_backdropSprite.ImplicitAnimations(col);
        if (m_tintSprite) m_tintSprite.ImplicitAnimations(col);
        if (m_bodyVisual) m_bodyVisual.ImplicitAnimations(col);
        if (m_highlightSprite) m_highlightSprite.ImplicitAnimations(col);
        m_animationsApplied = enable;
        m_hasAppliedAnimationsState = true;
    } catch (...) {
    }
}

void PersistentGlassVisualTree::rebuild_geometry_and_rims(const VisualUpdateParams& params) {
    const wfn::float2 fullSize{ m_widthDips, m_heightDips };
    const float invDpi = (params.dpiScale > 0.2f) ? (1.0f / params.dpiScale) : 1.0f;

    // 1. Update inner glass CompositionGeometricClip
    auto clipSrc = make_squircle_geometry_source(params.clipRects);
    wuc::CompositionPath clipPath(clipSrc);
    if (!m_clipPathGeo || !m_clip) {
        m_clipPathGeo = m_compositor.CreatePathGeometry(clipPath);
        m_clip = m_compositor.CreateGeometricClip(m_clipPathGeo);
    } else {
        m_clipPathGeo.Path(clipPath);
    }

    // 2. Update DropShadow cutout mask & inverse clip
    if (m_maskShapes && m_dropShadow) {
        m_maskShapes.Size(fullSize);
        if (m_maskSurface) {
            m_maskSurface.SourceSize(fullSize);
        }
        auto maskChildren = m_maskShapes.Shapes();
        maskChildren.Clear();
        for (const auto& r : params.clipRects) {
            auto geo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
            auto sp = m_compositor.CreateSpriteShape(geo);
            sp.FillBrush(m_maskFillBrush);
            maskChildren.Append(sp);
        }
        auto invSrc = make_inverse_squircle_geometry_source(m_widthDips, m_heightDips, params.clipRects);
        wuc::CompositionPath invPath(invSrc);
        if (!m_shadowInvGeo || !m_shadowInvClip) {
            m_shadowInvGeo = m_compositor.CreatePathGeometry(invPath);
            m_shadowInvClip = m_compositor.CreateGeometricClip(m_shadowInvGeo);
        } else {
            m_shadowInvGeo.Path(invPath);
        }
        m_shadowSprite.Clip(m_shadowInvClip);
    }

    // 2b. Per-island optical volume & top specular cap (eliminates flat luminosity slab on dark wallpapers)
    const float lx = (std::fabs(params.lightDirX) + std::fabs(params.lightDirY) > 0.01f) ? -params.lightDirX : 0.6f;
    const float ly = (std::fabs(params.lightDirX) + std::fabs(params.lightDirY) > 0.01f) ? -params.lightDirY : 0.8f;
    const float lNorm = std::hypot(lx, ly);
    const float dx = lx / std::max(lNorm, 1e-3f);
    const float dy = ly / std::max(lNorm, 1e-3f);
    const float specScale = std::clamp(params.specularIntensity, 0.25f, 1.3f);

    if (m_bodyVisual) {
        m_bodyVisual.Size(fullSize);
        auto bodyShapes = m_bodyVisual.Shapes();
        bodyShapes.Clear();

        const uint8_t linHiAlpha = scale_alpha(std::clamp(0.08f + 0.10f * specScale, 0.09f, 0.18f));
        const uint8_t linMidAlpha = scale_alpha(std::clamp(0.04f + 0.03f * specScale, 0.03f, 0.07f));
        const uint8_t capHiAlpha = scale_alpha(std::clamp(0.12f + 0.08f * specScale, 0.12f, 0.24f));
        const uint8_t capMidAlpha = static_cast<uint8_t>(std::lround(static_cast<double>(capHiAlpha) * 0.35));

        for (const auto& r : params.clipRects) {
            auto shapePath = wuc::CompositionPath(make_squircle_geometry_source({ r }));
            auto bodyGeo = m_compositor.CreatePathGeometry(shapePath);
            auto capGeo = m_compositor.CreatePathGeometry(shapePath);

            const bool isCircle = (std::fabs(r.w - r.h) <= 1.5f) && (r.cornerRadius >= r.w * 0.48f);
            auto volShape = m_compositor.CreateSpriteShape(bodyGeo);
            if (isCircle) {
                const float rad = std::max(4.0f, r.w * 0.5f);
                auto radGrad = m_compositor.CreateRadialGradientBrush();
                radGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                radGrad.EllipseCenter(wfn::float2{ r.x + r.w * 0.5f, r.y + r.h * 0.5f });
                radGrad.EllipseRadius(wfn::float2{ rad * 1.2f, rad * 1.2f });
                radGrad.GradientOriginOffset(wfn::float2{ -dx * 0.25f * rad, -dy * 0.25f * rad });
                radGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                radGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ 36, 255, 255, 255 }));
                radGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ 14, 240, 248, 255 }));
                radGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.80f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                radGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 30, 0, 0, 0 }));
                volShape.FillBrush(radGrad);
            } else {
                const float len = std::clamp(0.6f * std::hypot(r.w, r.h), 24.0f, 72.0f);
                const float sx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                const float sy = (dy >= 0.0f) ? r.y : (r.y + r.h);
                auto linGrad = m_compositor.CreateLinearGradientBrush();
                linGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                linGrad.StartPoint(wfn::float2{ sx, sy });
                linGrad.EndPoint(wfn::float2{ sx + len * dx, sy + len * dy });
                linGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ linHiAlpha, 255, 255, 255 }));
                linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.30f, winrt::Windows::UI::Color{ linMidAlpha, 240, 248, 255 }));
                linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.60f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 26, 0, 0, 0 }));
                volShape.FillBrush(linGrad);
            }
            bodyShapes.Append(volShape);

            // Crisp directional top specular cap
            auto capShape = m_compositor.CreateSpriteShape(capGeo);
            const float capLen = std::max(8.0f, std::min(r.w, r.h));
            const float csx = (dx >= 0.0f) ? r.x : (r.x + r.w);
            const float csy = (dy >= 0.0f) ? r.y : (r.y + r.h);
            auto capGrad = m_compositor.CreateLinearGradientBrush();
            capGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
            capGrad.StartPoint(wfn::float2{ csx, csy });
            capGrad.EndPoint(wfn::float2{ csx + capLen * dx, csy + capLen * dy });
            capGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
            capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ capHiAlpha, 255, 255, 255 }));
            capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.12f, winrt::Windows::UI::Color{ capMidAlpha, 245, 250, 255 }));
            capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.24f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
            capShape.FillBrush(capGrad);
            bodyShapes.Append(capShape);
        }
        m_lastBodySpecular = params.specularIntensity;
        m_lastBodyLightX = params.lightDirX;
        m_lastBodyLightY = params.lightDirY;
    }

    // 3. Rebuild crisp vector AA optical rims on m_rimVisual (outer dark frame + lit rim + inner bevel)
    if (m_rimVisual) {
        m_rimVisual.Size(fullSize);
        auto shapes = m_rimVisual.Shapes();
        shapes.Clear();

        const float fresScale = std::clamp(params.fresnel, 0.25f, 1.5f);
        const uint8_t hiAlpha = scale_alpha(std::clamp(0.28f + 0.18f * specScale, 0.20f, 0.62f));
        const uint8_t loAlpha = scale_alpha(std::clamp(0.06f + 0.04f * fresScale, 0.05f, 0.16f));
        const uint8_t bevAlpha = scale_alpha(std::clamp(0.11f + 0.06f * specScale, 0.08f, 0.24f));

        const auto outerRects = offset_squircle_rects(params.clipRects, 0.5f * invDpi);
        const auto innerRects = offset_squircle_rects(params.clipRects, -1.5f * invDpi);

        for (size_t i = 0; i < params.clipRects.size(); ++i) {
            const auto& r = params.clipRects[i];
            const float L = std::max(16.0f, std::min(r.w, r.h) * 2.0f);
            const float sx = (dx >= 0.0f) ? r.x : (r.x + r.w);
            const float sy = (dy >= 0.0f) ? r.y : (r.y + r.h);

            // Outer 1px dark contrast frame (separates glass on bright wallpapers)
            {
                auto oGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ outerRects[i] })));
                auto oShape = m_compositor.CreateSpriteShape(oGeo);
                oShape.StrokeBrush(m_outerFrameBrush);
                oShape.StrokeThickness(1.0f);
                oShape.IsStrokeNonScaling(true);
                oShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                shapes.Append(oShape);
            }

            // Primary specular AA rim covering any geometric clip edge
            {
                auto rGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
                auto rShape = m_compositor.CreateSpriteShape(rGeo);
                auto grad = m_compositor.CreateLinearGradientBrush();
                grad.MappingMode(wuc::CompositionMappingMode::Absolute);
                grad.StartPoint(wfn::float2{ sx, sy });
                grad.EndPoint(wfn::float2{ sx + L * dx, sy + L * dy });
                grad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.0f, winrt::Windows::UI::Color{ hiAlpha, 255, 255, 255 }));
                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ static_cast<uint8_t>((hiAlpha + loAlpha) / 2), 235, 244, 255 }));
                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.0f, winrt::Windows::UI::Color{ loAlpha, 220, 232, 255 }));
                rShape.StrokeBrush(grad);
                rShape.StrokeThickness(std::max(1.0f, 1.0f * invDpi));
                rShape.IsStrokeNonScaling(true);
                rShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                shapes.Append(rShape);
            }

            // Subtle counter-lit inner bevel (gives 3D optical glass thickness even on black backgrounds)
            if (r.w > 8.0f && r.h > 8.0f) {
                const auto& ir = innerRects[i];
                auto iGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ ir })));
                auto iShape = m_compositor.CreateSpriteShape(iGeo);
                auto gradIn = m_compositor.CreateLinearGradientBrush();
                gradIn.MappingMode(wuc::CompositionMappingMode::Absolute);
                const float bx = (dx >= 0.0f) ? (ir.x + ir.w) : ir.x;
                const float by = (dy >= 0.0f) ? (ir.y + ir.h) : ir.y;
                gradIn.StartPoint(wfn::float2{ bx, by });
                gradIn.EndPoint(wfn::float2{ bx - L * dx, by - L * dy });
                gradIn.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                gradIn.ColorStops().Append(m_compositor.CreateColorGradientStop(0.0f, winrt::Windows::UI::Color{ bevAlpha, 255, 255, 255 }));
                gradIn.ColorStops().Append(m_compositor.CreateColorGradientStop(1.0f, winrt::Windows::UI::Color{ 5, 255, 255, 255 }));
                iShape.StrokeBrush(gradIn);
                iShape.StrokeThickness(1.0f);
                iShape.IsStrokeNonScaling(true);
                iShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                shapes.Append(iShape);
            }
        }
    }

    m_lastClipRects = params.clipRects;
    m_lastGeoWidth = m_widthDips;
    m_lastGeoHeight = m_heightDips;
    ++m_clipUpdateCount;
}

void PersistentGlassVisualTree::update(const VisualUpdateParams& params) noexcept {
    if (!m_root || !m_compositor || !m_glass) return;
    try {
        m_widthDips = std::max(0.0f, params.widthDips);
        m_heightDips = std::max(0.0f, params.heightDips);
        const wfn::float2 fullSize{ m_widthDips, m_heightDips };

        apply_implicit_animations(params.animationsEnabled);

        m_root.Size(fullSize);
        m_glass.Size(fullSize);
        if (m_shadowSprite) m_shadowSprite.Size(fullSize);

        const bool isClear = (params.materialKind == MaterialKind::Clear);
        const bool isSolid = (params.materialKind == MaterialKind::Solid);

        // External surface layer (T2 / T3) vs T1 optical glass
        if (params.useExternalSurface && params.externalSurface) {
            void* surfAbi = winrt::get_abi(params.externalSurface);
            if (surfAbi != m_lastExternalSurfaceAbi) {
                m_externalBrush.Surface(params.externalSurface);
                m_lastExternalSurfaceAbi = surfAbi;
            }
            m_externalSprite.Size(fullSize);
            m_externalSprite.IsVisible(true);

            m_backdropSprite.IsVisible(false);
            m_tintSprite.IsVisible(false);
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
        } else {
            m_externalSprite.IsVisible(false);

            const bool showBackdrop = !isClear && !isSolid;
            const bool showTint = !isClear && (params.tintOpacity > 0.001f || isSolid);

            if (showBackdrop) {
                if (m_effectBrush) {
                    const float effAlpha = std::clamp(std::max(params.tintOpacity, 0.16f), 0.10f, 0.85f);
                    const uint8_t aByte = scale_alpha(effAlpha);
                    const winrt::Windows::UI::Color lumCol{ 115, 28, 32, 42 };
                    const winrt::Windows::UI::Color effTint{
                        aByte,
                        params.tintColor.R,
                        params.tintColor.G,
                        params.tintColor.B
                    };
                    m_effectBrush.Properties().InsertColor(L"Lum.Color", lumCol);
                    m_effectBrush.Properties().InsertColor(L"Tint.Color", effTint);
                    m_backdropSprite.Brush(m_effectBrush);
                    m_tintSprite.IsVisible(false);
                } else {
                    m_backdropSprite.Brush(m_hostBackdropBrush);
                    if (showTint) {
                        m_tintBrush.Color(params.tintColor);
                        m_tintSprite.Size(fullSize);
                        m_tintSprite.IsVisible(true);
                    } else {
                        m_tintSprite.IsVisible(false);
                    }
                }
                m_backdropSprite.Size(fullSize);
                m_backdropSprite.IsVisible(true);
            } else {
                m_backdropSprite.IsVisible(false);
                if (showTint) {
                    m_tintBrush.Color(params.tintColor);
                    m_tintSprite.Size(fullSize);
                    m_tintSprite.IsVisible(true);
                } else {
                    m_tintSprite.IsVisible(false);
                }
            }
        }

        // Geometric clip & vector AA rims/body/shadow: apply/mutate only when squircle geometry changed
        if (params.clipEnabled && !params.clipRects.empty()) {
            const bool geoChanged = !m_clipPathGeo || !m_clip ||
                !squircle_rects_approx_equal(params.clipRects, m_lastClipRects) ||
                std::fabs(m_lastGeoWidth - m_widthDips) > 0.5f ||
                std::fabs(m_lastGeoHeight - m_heightDips) > 0.5f ||
                std::fabs(params.specularIntensity - m_lastBodySpecular) > 0.02f ||
                std::fabs(params.lightDirX - m_lastBodyLightX) > 0.02f ||
                std::fabs(params.lightDirY - m_lastBodyLightY) > 0.02f;
            if (geoChanged) {
                rebuild_geometry_and_rims(params);
            }
            if (!m_clipAttached && m_clip) {
                m_glass.Clip(m_clip);
                m_clipAttached = true;
            }
            const bool showOptical = !params.useExternalSurface && !isClear;
            if (m_bodyVisual) {
                m_bodyVisual.Size(fullSize);
                m_bodyVisual.IsVisible(showOptical);
            }
            if (m_rimVisual) m_rimVisual.IsVisible(showOptical);
            const bool showShadow = showOptical && !params.disableShadow && (m_dropShadow != nullptr);
            if (m_shadowSprite) m_shadowSprite.IsVisible(showShadow);
            m_lastShadowVisible = showShadow;
        } else {
            if (m_clipAttached) {
                m_glass.Clip(nullptr);
                m_clipAttached = false;
            }
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
            m_lastShadowVisible = false;
        }

        if (!params.hoverEligible && m_isHovered) {
            set_hover_active(false, nullptr, 0.0f, params.animationsEnabled);
        }
    } catch (...) {
    }
}

void PersistentGlassVisualTree::set_hover_active(
    bool hovered,
    const wuc::CompositionPropertySet& pointerProps,
    float specularIntensity,
    bool animationsEnabled) noexcept {
    if (!m_highlightSprite || !m_compositor) return;
    try {
        apply_implicit_animations(animationsEnabled);

        if (hovered && pointerProps && specularIntensity > 0.01f) {
            const float baseH = (m_heightDips > 1.0f) ? m_heightDips : 48.0f;
            const float hlW = std::max(180.0f, baseH * 3.2f);
            const float hlH = std::max(84.0f, baseH * 1.9f);

            m_highlightSprite.Size(wfn::float2{ hlW, hlH });
            m_highlightSprite.IsVisible(true);
            m_highlightSprite.Opacity(std::clamp(specularIntensity * 0.28f, 0.05f, 0.35f));

            if (!m_hoverOffsetExpr) {
                m_hoverOffsetExpr = m_compositor.CreateExpressionAnimation(
                    L"Vector3(pointer.Position.X - halfW, pointer.Position.Y - halfH, 0.0)");
            }
            m_hoverOffsetExpr.SetReferenceParameter(L"pointer", pointerProps);
            m_hoverOffsetExpr.SetScalarParameter(L"halfW", hlW * 0.5f);
            m_hoverOffsetExpr.SetScalarParameter(L"halfH", hlH * 0.5f);
            m_highlightSprite.StartAnimation(L"Offset", m_hoverOffsetExpr);
            m_isHovered = true;
        } else {
            m_highlightSprite.StopAnimation(L"Offset");
            m_highlightSprite.Opacity(0.0f);
            if (!animationsEnabled) {
                m_highlightSprite.IsVisible(false);
            }
            m_isHovered = false;
        }
    } catch (...) {
        m_isHovered = false;
    }
}

void PersistentGlassVisualTree::reset() noexcept {
    try {
        if (m_highlightSprite) {
            m_highlightSprite.StopAnimation(L"Offset");
        }
        if (m_glass) {
            m_glass.Clip(nullptr);
            m_glass.ImplicitAnimations(nullptr);
            m_glass.Children().RemoveAll();
        }
        if (m_shadowSprite) {
            m_shadowSprite.Clip(nullptr);
            m_shadowSprite.Shadow(nullptr);
        }
        if (m_rimVisual) {
            m_rimVisual.Shapes().Clear();
        }
        if (m_bodyVisual) {
            m_bodyVisual.Shapes().Clear();
        }
        if (m_maskShapes) {
            m_maskShapes.Shapes().Clear();
        }
        if (m_root) {
            m_root.Clip(nullptr);
            m_root.ImplicitAnimations(nullptr);
            m_root.Children().RemoveAll();
        }
    } catch (...) {
    }
    m_hoverOffsetExpr = nullptr;
    m_highlightSprite = nullptr;
    m_highlightBrush = nullptr;
    m_bodyVisual = nullptr;
    m_lastBodySpecular = -1.0f;
    m_lastBodyLightX = -99.0f;
    m_lastBodyLightY = -99.0f;
    m_tintSprite = nullptr;
    m_tintBrush = nullptr;
    m_backdropSprite = nullptr;
    m_effectBrush = nullptr;
    m_effectFactory = nullptr;
    m_hostBackdropBrush = nullptr;
    m_externalSprite = nullptr;
    m_externalBrush = nullptr;
    m_lastExternalSurfaceAbi = nullptr;
    m_rimVisual = nullptr;
    m_outerFrameBrush = nullptr;
    m_shadowInvClip = nullptr;
    m_shadowInvGeo = nullptr;
    m_dropShadow = nullptr;
    m_maskSurfaceBrush = nullptr;
    m_maskSurface = nullptr;
    m_maskShapes = nullptr;
    m_maskFillBrush = nullptr;
    m_shadowSprite = nullptr;
    m_clip = nullptr;
    m_clipPathGeo = nullptr;
    m_clipAttached = false;
    m_lastShadowVisible = false;
    m_lastClipRects.clear();
    m_lastGeoWidth = 0.0f;
    m_lastGeoHeight = 0.0f;
    m_implicitAnims = nullptr;
    m_hasAppliedAnimationsState = false;
    m_animationsApplied = false;
    m_glass = nullptr;
    m_root = nullptr;
    m_compositor = nullptr;
    m_isHovered = false;
    m_capabilitiesMask = 0;
}

} // namespace roundly::tap
