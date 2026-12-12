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
    const float safeDpi = std::clamp(params.dpiScale, 0.5f, 4.0f);
    const float px1 = std::clamp(1.0f / safeDpi, 0.25f, 2.0f);
    const bool hasClip = params.clipEnabled && !params.clipRects.empty();
    const bool isClear = (params.materialKind == MaterialKind::Clear);
    const bool isSolid = (params.materialKind == MaterialKind::Solid);
    const bool isLiquid = (params.materialKind == MaterialKind::LiquidGlassIos26 ||
                           params.materialKind == MaterialKind::LiquidGlassIos27);

    // 1. Update inner glass CompositionGeometricClip
    if (hasClip) {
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
    }

    // Light vector in screen space (lightDir points toward light source; gradient sweeps from lit edge to shadow edge)
    const float lx = (std::fabs(params.lightDirX) + std::fabs(params.lightDirY) > 0.01f) ? -params.lightDirX : 0.52f;
    const float ly = (std::fabs(params.lightDirX) + std::fabs(params.lightDirY) > 0.01f) ? -params.lightDirY : 0.85f;
    const float lNorm = std::hypot(lx, ly);
    const float dx = lx / std::max(lNorm, 1e-3f);
    const float dy = ly / std::max(lNorm, 1e-3f);
    const float specAmt = std::clamp(params.specularIntensity, 0.0f, 1.5f);

    // 2b. Per-island subtle optical depth & top specular cap (no liquid dome on Clear/Solid; clean discs on Circles)
    if (m_bodyVisual) {
        m_bodyVisual.Size(fullSize);
        auto bodyShapes = m_bodyVisual.Shapes();
        bodyShapes.Clear();

        if (!isClear && !isSolid && !params.useExternalSurface && hasClip) {
            const float frostNorm = (params.blurDips > 0.001f)
                ? std::clamp((params.blurDips - 0.6f) / 15.4f, 0.0f, 1.0f)
                : std::clamp((params.tintOpacity - 0.075f) / 0.505f, 0.0f, 1.0f);
            const float matBodyScale = isLiquid ? (1.0f - 0.30f * frostNorm) : 0.42f;
            const float specNorm = std::clamp(specAmt, 0.05f, 1.2f);
            // Keep 0% Liquid interior crystal clear; lift smoothly into soft satin wash toward 100%
            const float crystalClear = isLiquid ? (1.0f - frostNorm) : 0.0f;
            const uint8_t linHiAlpha = scale_alpha(
                isLiquid
                    ? std::clamp((0.025f + 0.045f * frostNorm) * (0.65f + 0.35f * specNorm), 0.015f, 0.09f)
                    : std::clamp((0.05f + 0.07f * specNorm) * matBodyScale, 0.02f, 0.14f));
            const uint8_t linMidAlpha = scale_alpha(
                isLiquid
                    ? std::clamp(0.01f + 0.025f * frostNorm, 0.005f, 0.04f)
                    : std::clamp((0.02f + 0.025f * specNorm) * matBodyScale, 0.01f, 0.05f));
            const uint8_t capHiAlpha = scale_alpha(std::clamp((0.075f + 0.075f * specNorm) * (1.0f - 0.38f * frostNorm) * (isLiquid ? 1.0f : 0.42f), 0.03f, 0.15f));
            const uint8_t capMidAlpha = static_cast<uint8_t>(std::lround(static_cast<double>(capHiAlpha) * (0.32 + 0.18 * frostNorm)));

            for (const auto& r : params.clipRects) {
                auto shapePath = wuc::CompositionPath(make_squircle_geometry_source({ r }));
                auto bodyGeo = m_compositor.CreatePathGeometry(shapePath);
                auto capGeo = m_compositor.CreatePathGeometry(shapePath);

                const bool isCircle = (std::fabs(r.w - r.h) <= 1.5f) && (r.cornerRadius >= std::min(r.w, r.h) * 0.45f);
                auto volShape = m_compositor.CreateSpriteShape(bodyGeo);
                if (isCircle) {
                    // Clean uniform subtle glass sheen on 38 DIP circles (no multi-color chaotic blobs)
                    const float cx = r.x + r.w * 0.5f;
                    const float cy = r.y + r.h * 0.5f;
                    const float rad = std::max(4.0f, std::min(r.w, r.h) * 0.5f);
                    auto linGrad = m_compositor.CreateLinearGradientBrush();
                    linGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                    linGrad.StartPoint(wfn::float2{ cx - dx * rad, cy - dy * rad });
                    linGrad.EndPoint(wfn::float2{ cx + dx * rad, cy + dy * rad });
                    linGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ scale_alpha(0.07f * matBodyScale), 235, 244, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.42f, winrt::Windows::UI::Color{ isLiquid ? scale_alpha(0.03f * frostNorm) : 0u, 190, 210, 232 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ scale_alpha(0.06f * matBodyScale), 0, 0, 0 }));
                    volShape.FillBrush(linGrad);
                } else {
                    const float len = std::clamp(0.6f * std::hypot(r.w, r.h), 24.0f, 72.0f);
                    const float sx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                    const float sy = (dy >= 0.0f) ? r.y : (r.y + r.h);
                    auto linGrad = m_compositor.CreateLinearGradientBrush();
                    linGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                    linGrad.StartPoint(wfn::float2{ sx, sy });
                    linGrad.EndPoint(wfn::float2{ sx + len * dx, sy + len * dy });
                    linGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ linHiAlpha, 235, 245, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.28f + 0.24f * frostNorm, winrt::Windows::UI::Color{ linMidAlpha, 215, 228, 245 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.55f + 0.25f * frostNorm, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ scale_alpha((0.05f + 0.02f * crystalClear) * matBodyScale), 0, 0, 0 }));
                    volShape.FillBrush(linGrad);
                }
                bodyShapes.Append(volShape);

                // Crisp top specular cap on 0% crystal softening into wider velvety satin wash toward 100%
                auto capShape = m_compositor.CreateSpriteShape(capGeo);
                const float capLen = std::max(8.0f, std::min(r.w, r.h));
                const float csx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                const float csy = (dy >= 0.0f) ? r.y : (r.y + r.h);
                auto capGrad = m_compositor.CreateLinearGradientBrush();
                capGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                capGrad.StartPoint(wfn::float2{ csx, csy });
                capGrad.EndPoint(wfn::float2{ csx + capLen * dx, csy + capLen * dy });
                capGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ capHiAlpha, 248, 252, 255 }));
                capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.12f + 0.14f * frostNorm, winrt::Windows::UI::Color{ capMidAlpha, 230, 240, 252 }));
                capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.24f + 0.28f * frostNorm, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                capShape.FillBrush(capGrad);
                bodyShapes.Append(capShape);
            }
        }
        m_lastBodySpecular = params.specularIntensity;
        m_lastBodyLightX = params.lightDirX;
        m_lastBodyLightY = params.lightDirY;
    }

    // 3. Rebuild unified 1-physical-px directional specular rim + subtle dark outer hairline
    if (m_rimVisual) {
        m_rimVisual.Size(fullSize);
        auto shapes = m_rimVisual.Shapes();
        shapes.Clear();

        if (!isClear && !params.useExternalSurface) {
            if (hasClip) {
                bool anyCircle = false;
                for (const auto& r : params.clipRects) {
                    if ((std::fabs(r.w - r.h) <= 1.5f) && (r.cornerRadius >= std::min(r.w, r.h) * 0.45f)) {
                        anyCircle = true;
                        break;
                    }
                }
                const bool singlePill = (params.clipRects.size() == 1) &&
                    (params.clipRects[0].cornerRadius >= std::min(params.clipRects[0].w, params.clipRects[0].h) * 0.45f);
                const bool singleRounded = (params.clipRects.size() == 1) && !singlePill;

                float maxTopAlpha = kT1RimMaxAlphaIslands;
                float topRimAlpha = 0.0f;
                if (isSolid) {
                    maxTopAlpha = kT1RimMaxAlphaSolid;
                    topRimAlpha = (specAmt > 0.05f) ? std::clamp(specAmt * 0.16f, 0.0f, maxTopAlpha) : 0.0f;
                } else if (isLiquid) {
                    if (anyCircle) {
                        maxTopAlpha = kT1RimMaxAlphaCircles;
                        topRimAlpha = std::clamp(0.10f + 0.55f * specAmt, 0.08f, maxTopAlpha);
                    } else {
                        maxTopAlpha = kT1RimMaxAlphaLiquid;
                        topRimAlpha = std::clamp(0.12f + 0.62f * specAmt, 0.10f, maxTopAlpha);
                    }
                } else if (singlePill) {
                    maxTopAlpha = kT1RimMaxAlphaChromeOs;
                    topRimAlpha = std::clamp(0.06f + 1.00f * specAmt, 0.05f, maxTopAlpha);
                } else if (singleRounded) {
                    maxTopAlpha = kT1RimMaxAlphaFluent;
                    topRimAlpha = std::clamp(0.05f + 0.90f * specAmt, 0.04f, maxTopAlpha);
                } else {
                    maxTopAlpha = kT1RimMaxAlphaIslands;
                    topRimAlpha = std::clamp(0.04f + 0.75f * specAmt, 0.03f, maxTopAlpha);
                }

                const float fresScale = std::clamp(params.fresnel, 0.15f, 1.4f);
                const uint8_t hiAlpha = scale_alpha(topRimAlpha);
                const uint8_t loAlpha = scale_alpha(std::clamp(topRimAlpha * (0.18f + 0.08f * fresScale), 0.01f, maxTopAlpha * 0.35f));
                const uint8_t darkAlpha = scale_alpha(std::clamp(0.14f + 0.25f * std::clamp(params.rimDarkening, 0.0f, 1.0f), 0.12f, 0.24f));
                if (m_outerFrameBrush) {
                    m_outerFrameBrush.Color(winrt::Windows::UI::Color{ darkAlpha, 0, 0, 0 });
                }

                const auto outerRects = offset_squircle_rects(params.clipRects, 0.5f * px1);
                for (size_t i = 0; i < params.clipRects.size(); ++i) {
                    const auto& r = params.clipRects[i];
                    const float L = std::max(16.0f, std::min(r.w, r.h) * 2.0f);
                    const float sx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                    const float sy = (dy >= 0.0f) ? r.y : (r.y + r.h);

                    // Subtle dark outer hairline (separates glass on bright wallpapers)
                    {
                        auto oGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ outerRects[i] })));
                        auto oShape = m_compositor.CreateSpriteShape(oGeo);
                        oShape.StrokeBrush(m_outerFrameBrush);
                        oShape.StrokeThickness(px1);
                        oShape.IsStrokeNonScaling(true);
                        oShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                        shapes.Append(oShape);
                    }

                    // Unified 1-physical-px directional specular rim
                    if (hiAlpha > 0) {
                        auto rGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
                        auto rShape = m_compositor.CreateSpriteShape(rGeo);
                        auto grad = m_compositor.CreateLinearGradientBrush();
                        grad.MappingMode(wuc::CompositionMappingMode::Absolute);
                        grad.StartPoint(wfn::float2{ sx, sy });
                        grad.EndPoint(wfn::float2{ sx + L * dx, sy + L * dy });
                        grad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                        grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.0f, winrt::Windows::UI::Color{ hiAlpha, 255, 255, 255 }));
                        grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.50f, winrt::Windows::UI::Color{ static_cast<uint8_t>((hiAlpha + loAlpha) / 2), 238, 246, 255 }));
                        grad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.0f, winrt::Windows::UI::Color{ loAlpha, 224, 236, 255 }));
                        rShape.StrokeBrush(grad);
                        rShape.StrokeThickness(px1);
                        rShape.IsStrokeNonScaling(true);
                        rShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                        shapes.Append(rShape);
                    }
                }
            } else if (params.isDocked && m_widthDips > 2.0f && m_heightDips > 2.0f) {
                // Docked taskbar: subtle 1-physical-px desktop-facing specular hairline
                const bool vertical = (m_heightDips > m_widthDips);
                const float d0 = 0.5f * px1;
                wfn::float2 p0{};
                wfn::float2 p1{};
                if (vertical) {
                    const float xEdge = (dx >= 0.0f) ? (m_widthDips - d0) : d0;
                    p0 = { xEdge, 0.0f };
                    p1 = { xEdge, m_heightDips };
                } else {
                    const float yEdge = (dy >= 0.0f) ? d0 : (m_heightDips - d0);
                    p0 = { 0.0f, yEdge };
                    p1 = { m_widthDips, yEdge };
                }
                const uint8_t dockedAlpha = isSolid
                    ? (specAmt > 0.05f ? scale_alpha(std::clamp(specAmt * 0.14f, 0.0f, kT1RimMaxAlphaSolid)) : 0u)
                    : scale_alpha(std::clamp(0.06f + 0.65f * specAmt, 0.04f, kT1RimMaxAlphaFluent));
                if (dockedAlpha > 0) {
                    auto lg = m_compositor.CreateLineGeometry();
                    lg.Start(p0);
                    lg.End(p1);
                    auto sp = m_compositor.CreateSpriteShape(lg);
                    sp.StrokeBrush(m_compositor.CreateColorBrush(winrt::Windows::UI::Color{ dockedAlpha, 255, 255, 255 }));
                    sp.StrokeThickness(px1);
                    sp.IsStrokeNonScaling(true);
                    shapes.Append(sp);
                }
            }
        }
    }

    m_lastClipRects = hasClip ? params.clipRects : std::vector<SquircleRect>{};
    m_lastGeoWidth = m_widthDips;
    m_lastGeoHeight = m_heightDips;
    m_lastUseExternalSurface = params.useExternalSurface && (params.externalSurface != nullptr);
    m_lastMaterialKind = params.materialKind;
    m_lastIsDocked = params.isDocked;
    m_lastClipEnabled = hasClip;
    m_lastDpiScale = params.dpiScale;
    m_lastFresnel = params.fresnel;
    m_lastTintOpacity = params.tintOpacity;
    m_lastRimDarkening = params.rimDarkening;
    m_lastBlurDips = params.blurDips;
    m_lastTintColor = params.tintColor;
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

        const bool usingExternal = params.useExternalSurface && (params.externalSurface != nullptr);
        const bool isClear = (params.materialKind == MaterialKind::Clear);
        const bool isSolid = (params.materialKind == MaterialKind::Solid);
        const bool isLiquid = (params.materialKind == MaterialKind::LiquidGlassIos26 ||
                               params.materialKind == MaterialKind::LiquidGlassIos27);
        const float effOpacity = std::clamp(params.tintOpacity, 0.0f, 1.0f);

        // External surface layer (T2 / T3) vs T1 optical glass
        if (usingExternal) {
            void* surfAbi = winrt::get_abi(params.externalSurface);
            if (surfAbi != m_lastExternalSurfaceAbi) {
                m_externalBrush.Surface(params.externalSurface);
                m_lastExternalSurfaceAbi = surfAbi;
            }
            m_externalSprite.Size(fullSize);
            m_externalSprite.IsVisible(true);

            // NEVER draw T1 backdrop, tint, body, rim, or shadow on top of active external T2 surface
            m_backdropSprite.IsVisible(false);
            m_tintSprite.IsVisible(false);
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
        } else {
            m_externalSprite.IsVisible(false);

            if (isClear) {
                m_backdropSprite.IsVisible(false);
                if (effOpacity > 0.001f) {
                    winrt::Windows::UI::Color clearTint = params.tintColor;
                    clearTint.A = scale_alpha(effOpacity);
                    m_tintBrush.Color(clearTint);
                    m_tintSprite.Size(fullSize);
                    m_tintSprite.IsVisible(true);
                } else {
                    m_tintSprite.IsVisible(false);
                }
            } else if (isSolid) {
                m_backdropSprite.IsVisible(false);
                winrt::Windows::UI::Color solidTint = params.tintColor;
                solidTint.A = (effOpacity > 0.001f)
                    ? scale_alpha(effOpacity)
                    : ((solidTint.A > 0) ? solidTint.A : 255u);
                m_tintBrush.Color(solidTint);
                m_tintSprite.Size(fullSize);
                m_tintSprite.IsVisible(true);
            } else {
                const float tintLuma =
                    (0.2126f * params.tintColor.R + 0.7152f * params.tintColor.G + 0.0722f * params.tintColor.B) / 255.0f;

                float backdropOpacity = 1.0f;
                winrt::Windows::UI::Color lumCol{ 115, 28, 32, 42 };

                if (isLiquid) {
                    const float blurNorm = (params.blurDips > 0.001f)
                        ? std::clamp((params.blurDips - 0.6f) / 15.4f, 0.0f, 1.0f)
                        : 0.0f;
                    const float blurFrost = (blurNorm > 0.0f) ? std::pow(blurNorm, 0.8f) : 0.0f;
                    const float blurS = blurFrost * blurFrost * (3.0f - 2.0f * blurFrost);
                    const float opFrost = std::clamp((effOpacity - 0.075f) / 0.505f, 0.0f, 1.0f);
                    const float density = (params.blurDips > 0.001f) ? std::max(blurS, opFrost) : opFrost;

                    // 0% crystal keeps minimal dark/clear glass luminance (#161B22) & light HostBackdrop weight;
                    // 50..100% satin lifts smoothly to cool smoked-slate scatter (#44566B) -> ~#2A3746 settled mix over pure black.
                    backdropOpacity = std::clamp(0.18f + 0.82f * density, 0.18f, 1.0f);
                    if (tintLuma > 0.60f && density > 0.45f) {
                        const float lumA = std::clamp(0.28f * density, 0.08f, 0.36f);
                        lumCol = winrt::Windows::UI::Color{ scale_alpha(lumA), 228, 234, 244 };
                    } else {
                        const float lumA = 0.08f + (0.72f - 0.08f) * density;
                        const uint8_t lr = static_cast<uint8_t>(std::lround(22.0f + (68.0f - 22.0f) * density));
                        const uint8_t lg = static_cast<uint8_t>(std::lround(27.0f + (86.0f - 27.0f) * density));
                        const uint8_t lb = static_cast<uint8_t>(std::lround(34.0f + (107.0f - 34.0f) * density));
                        lumCol = winrt::Windows::UI::Color{ scale_alpha(lumA), lr, lg, lb };
                    }
                } else if (params.materialKind == MaterialKind::WindowsBlur) {
                    lumCol = (tintLuma > 0.55f)
                        ? winrt::Windows::UI::Color{ scale_alpha(0.28f), 232, 238, 245 }
                        : winrt::Windows::UI::Color{ scale_alpha(0.24f), 32, 36, 46 };
                } else if (params.materialKind == MaterialKind::MicaEmulated ||
                           params.materialKind == MaterialKind::MicaAltEmulated) {
                    const float micaLumA = (params.materialKind == MaterialKind::MicaAltEmulated) ? 0.68f : 0.54f;
                    lumCol = (tintLuma > 0.55f)
                        ? winrt::Windows::UI::Color{ scale_alpha(micaLumA), 236, 240, 246 }
                        : winrt::Windows::UI::Color{ scale_alpha(micaLumA), 26, 30, 38 };
                } else {
                    // Acrylic (ChromeOS Pill, Linux Islands, Fluent Acrylic, or migrated Aero7)
                    const float lumA = std::clamp(0.38f + 0.32f * effOpacity, 0.35f, 0.72f);
                    if (tintLuma > 0.55f) {
                        lumCol = winrt::Windows::UI::Color{ scale_alpha(lumA), 236, 240, 246 };
                    } else {
                        const uint8_t lr = static_cast<uint8_t>(std::clamp(22 + static_cast<int>(params.tintColor.R) / 4, 20, 72));
                        const uint8_t lg = static_cast<uint8_t>(std::clamp(26 + static_cast<int>(params.tintColor.G) / 4, 22, 78));
                        const uint8_t lb = static_cast<uint8_t>(std::clamp(32 + static_cast<int>(params.tintColor.B) / 4, 28, 90));
                        lumCol = winrt::Windows::UI::Color{ scale_alpha(lumA), lr, lg, lb };
                    }
                }

                // Single HostBackdropBrush layer + Luminosity; single tint layer applied once on m_tintSprite (no 0.16 floor!)
                if (m_effectBrush) {
                    m_effectBrush.Properties().InsertColor(L"Lum.Color", lumCol);
                    m_effectBrush.Properties().InsertColor(L"Tint.Color", winrt::Windows::UI::Color{ 0, 0, 0, 0 });
                    m_backdropSprite.Brush(m_effectBrush);
                } else {
                    m_backdropSprite.Brush(m_hostBackdropBrush);
                }
                m_backdropSprite.Opacity(backdropOpacity);
                m_backdropSprite.Size(fullSize);
                m_backdropSprite.IsVisible(true);

                if (effOpacity > 0.001f) {
                    winrt::Windows::UI::Color singleTint{
                        scale_alpha(effOpacity),
                        params.tintColor.R,
                        params.tintColor.G,
                        params.tintColor.B
                    };
                    m_tintBrush.Color(singleTint);
                    m_tintSprite.Size(fullSize);
                    m_tintSprite.IsVisible(true);
                } else {
                    m_tintSprite.IsVisible(false);
                }
            }
        }

        // Geometric clip & vector AA rims/body/shadow: include all optical/tier state in dirty check
        const bool hasClip = params.clipEnabled && !params.clipRects.empty();
        const bool needGeoOrDecor = hasClip || (!usingExternal && !isClear && params.isDocked);
        if (needGeoOrDecor) {
            const bool geoChanged =
                (hasClip && (!m_clipPathGeo || !m_clip || !squircle_rects_approx_equal(params.clipRects, m_lastClipRects))) ||
                (m_lastClipEnabled != hasClip) ||
                (m_lastUseExternalSurface != usingExternal) ||
                (m_lastMaterialKind != params.materialKind) ||
                (m_lastIsDocked != params.isDocked) ||
                std::fabs(m_lastGeoWidth - m_widthDips) > 0.5f ||
                std::fabs(m_lastGeoHeight - m_heightDips) > 0.5f ||
                std::fabs(params.dpiScale - m_lastDpiScale) > 0.01f ||
                std::fabs(params.fresnel - m_lastFresnel) > 0.02f ||
                std::fabs(params.specularIntensity - m_lastBodySpecular) > 0.02f ||
                std::fabs(params.tintOpacity - m_lastTintOpacity) > 0.01f ||
                std::fabs(params.rimDarkening - m_lastRimDarkening) > 0.02f ||
                std::fabs(params.blurDips - m_lastBlurDips) > 0.10f ||
                std::fabs(params.lightDirX - m_lastBodyLightX) > 0.02f ||
                std::fabs(params.lightDirY - m_lastBodyLightY) > 0.02f ||
                (m_lastTintColor.R != params.tintColor.R ||
                 m_lastTintColor.G != params.tintColor.G ||
                 m_lastTintColor.B != params.tintColor.B);
            if (geoChanged) {
                rebuild_geometry_and_rims(params);
            }
            if (hasClip) {
                if (!m_clipAttached && m_clip) {
                    m_glass.Clip(m_clip);
                    m_clipAttached = true;
                }
            } else if (m_clipAttached) {
                m_glass.Clip(nullptr);
                m_clipAttached = false;
            }
            const bool showOpticalBody = !usingExternal && !isClear && !isSolid && hasClip;
            const bool showRim = !usingExternal && !isClear && (hasClip || params.isDocked);
            if (m_bodyVisual) {
                m_bodyVisual.Size(fullSize);
                m_bodyVisual.IsVisible(showOpticalBody);
            }
            if (m_rimVisual) {
                m_rimVisual.Size(fullSize);
                m_rimVisual.IsVisible(showRim);
            }
            const bool showShadow = !usingExternal && !isClear && hasClip && !params.disableShadow && (m_dropShadow != nullptr);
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
            m_lastClipEnabled = false;
            m_lastUseExternalSurface = usingExternal;
        }

        const bool effectiveHover = params.hoverEligible && !usingExternal && !isClear && !isSolid;
        if (!effectiveHover && m_isHovered) {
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
            const float minDim = std::max(24.0f, std::min(
                (m_widthDips > 1.0f) ? m_widthDips : 48.0f,
                (m_heightDips > 1.0f) ? m_heightDips : 48.0f));
            const float hlW = minDim * 2.0f;
            const float hlH = minDim * 2.0f;

            m_highlightSprite.Size(wfn::float2{ hlW, hlH });
            m_highlightSprite.IsVisible(true);
            m_highlightSprite.Opacity(std::clamp(specularIntensity * 0.12f, 0.02f, kT1HoverMaxOpacity));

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
    m_lastUseExternalSurface = false;
    m_lastMaterialKind = MaterialKind::Clear;
    m_lastIsDocked = false;
    m_lastClipEnabled = false;
    m_lastDpiScale = -1.0f;
    m_lastFresnel = -1.0f;
    m_lastTintOpacity = -1.0f;
    m_lastRimDarkening = -1.0f;
    m_lastBlurDips = -1.0f;
    m_lastTintColor = winrt::Windows::UI::Color{ 0, 0, 0, 0 };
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
