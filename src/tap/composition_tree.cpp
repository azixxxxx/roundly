#include "composition_tree.h"
#include "roundly_ipc.h"
#include "roundly_visual_constants.h"

#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.effects.interop.h>
#include <windows.ui.composition.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.Effects.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wge = winrt::Windows::Graphics::Effects;
namespace wgx = winrt::Windows::Graphics::DirectX;
namespace wuc = winrt::Windows::UI::Composition;

namespace roundly::tap {

namespace {

inline constexpr GUID kEffectCompositeClsid =
    { 0x48fc9f51, 0xf6ac, 0x48f1, { 0x8b, 0x58, 0x3b, 0x28, 0xac, 0x46, 0xf7, 0x6d } };
inline constexpr GUID kEffectFloodClsid =
    { 0x61c23c20, 0xae69, 0x4d8e, { 0x94, 0xcf, 0x50, 0x07, 0x8d, 0xf6, 0x38, 0xf2 } };
inline constexpr GUID kEffectBorderClsid =
    { 0x2a2d49c0, 0x4acf, 0x43c7, { 0x8c, 0x6a, 0x7c, 0x4a, 0x27, 0x87, 0x4d, 0x27 } };
inline constexpr GUID kEffectGaussianBlurClsid =
    { 0x1feb6d69, 0x2fe6, 0x4ac9, { 0x8c, 0x58, 0x1d, 0x7f, 0x93, 0xe7, 0xa6, 0xa5 } };
inline constexpr GUID kEffectLinearTransferClsid =
    { 0xad47c8fd, 0x63ef, 0x4acc, { 0x9b, 0x51, 0x67, 0x97, 0x9c, 0x03, 0x6c, 0x06 } };
inline constexpr GUID kEffectArithmeticCompositeClsid =
    { 0xfc151437, 0x049a, 0x4784, { 0xa2, 0x4a, 0xf1, 0xc4, 0xda, 0xf2, 0x09, 0x87 } };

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

void scale_gradient_brush_alpha(const wuc::CompositionBrush& brush, float mul) noexcept {
    if (!brush || std::fabs(mul - 1.0f) <= 0.0005f) return;
    const float clampedMul = std::clamp(mul, 0.0f, 2.0f);
    try {
        auto scale_stops = [clampedMul](auto const& gradient) {
            if (!gradient) return;
            auto stops = gradient.ColorStops();
            const uint32_t count = stops.Size();
            for (uint32_t i = 0; i < count; ++i) {
                auto stop = stops.GetAt(i);
                auto color = stop.Color();
                color.A = scale_alpha((static_cast<float>(color.A) / 255.0f) * clampedMul);
                stop.Color(color);
            }
        };
        if (auto lg = brush.try_as<wuc::CompositionLinearGradientBrush>()) {
            scale_stops(lg);
        } else if (auto rg = brush.try_as<wuc::CompositionRadialGradientBrush>()) {
            scale_stops(rg);
        }
    } catch (...) {
    }
}

void scale_sprite_shape_gradient_alpha(const wuc::CompositionShape& shape, float mul) noexcept {
    if (!shape || std::fabs(mul - 1.0f) <= 0.0005f) return;
    try {
        if (auto sp = shape.try_as<wuc::CompositionSpriteShape>()) {
            scale_gradient_brush_alpha(sp.FillBrush(), mul);
            scale_gradient_brush_alpha(sp.StrokeBrush(), mul);
        }
    } catch (...) {
    }
}

float srgb_to_linear_channel(float c) noexcept {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float eval_composite_luma(
    float linVal,
    float tintR,
    float tintG,
    float tintB,
    float effAlpha) noexcept {
    const float oneMinusA = std::max(0.0f, 1.0f - effAlpha);
    const float outR = std::clamp(tintR * effAlpha + linVal * oneMinusA, 0.0f, 1.0f);
    const float outG = std::clamp(tintG * effAlpha + linVal * oneMinusA, 0.0f, 1.0f);
    const float outB = std::clamp(tintB * effAlpha + linVal * oneMinusA, 0.0f, 1.0f);
    return 0.2126f * srgb_to_linear_channel(outR) +
           0.7152f * srgb_to_linear_channel(outG) +
           0.0722f * srgb_to_linear_channel(outB);
}

struct LinearTransferSolveResult {
    float yIntercept = 0.0f;
    float slope = 1.0f;
    winrt::Windows::UI::Color tintWithAlpha{};
};

LinearTransferSolveResult solve_linear_transfer_and_tint(
    float nominalYInt,
    float nominalSlope,
    winrt::Windows::UI::Color tintColor,
    float effOpacity,
    bool hasNoise,
    bool isLight,
    float rawMinBgY,
    float rawMaxBgY) noexcept {
    LinearTransferSolveResult out{};
    const uint8_t alphaByte = scale_alpha(effOpacity);
    const float effAlpha = static_cast<float>(alphaByte) / 255.0f;
    float tintR = static_cast<float>(tintColor.R) / 255.0f;
    float tintG = static_cast<float>(tintColor.G) / 255.0f;
    float tintB = static_cast<float>(tintColor.B) / 255.0f;

    float minBound = std::clamp(rawMinBgY, 0.0f, 1.0f);
    float maxBound = std::clamp(rawMaxBgY, 0.0f, 1.0f);
    if (minBound == 0.0f && maxBound == 1.0f) {
        minBound = isLight ? 0.238f : 0.0f;
        maxBound = isLight ? 1.0f : 0.165f;
    }
    if (minBound > maxBound) {
        if (isLight) {
            maxBound = 1.0f;
        } else {
            minBound = 0.0f;
        }
    }

    const float effMaxY = hasNoise ? std::max(0.0f, maxBound - 0.015f) : maxBound;
    const float effMinY = hasNoise ? std::min(effMaxY, minBound + 0.010f) : std::min(effMaxY, minBound);

    float yInt = std::clamp(nominalYInt, 0.0f, 1.0f);
    float slope = std::clamp(nominalSlope, 0.0f, 1.0f - yInt);

    // Protect Dark mode ceiling if an unusually bright custom tint exceeds effMaxY even at bg=0.
    if (effMaxY < 0.999f && eval_composite_luma(0.0f, tintR, tintG, tintB, effAlpha) > effMaxY) {
        float lo = 0.0f;
        float hi = 1.0f;
        for (int iter = 0; iter < 18; ++iter) {
            const float mid = 0.5f * (lo + hi);
            if (eval_composite_luma(0.0f, tintR * mid, tintG * mid, tintB * mid, effAlpha) <= effMaxY) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        tintR *= lo;
        tintG *= lo;
        tintB *= lo;
    }

    // Protect Light mode floor if an unusually dark custom tint falls below effMinY even at bg=1.
    if (effMinY > 0.001f && eval_composite_luma(1.0f, tintR, tintG, tintB, effAlpha) < effMinY) {
        float lo = 0.0f;
        float hi = 1.0f;
        for (int iter = 0; iter < 18; ++iter) {
            const float mid = 0.5f * (lo + hi);
            const float lr = tintR + (1.0f - tintR) * mid;
            const float lg = tintG + (1.0f - tintG) * mid;
            const float lb = tintB + (1.0f - tintB) * mid;
            if (eval_composite_luma(1.0f, lr, lg, lb, effAlpha) >= effMinY) {
                hi = mid;
            } else {
                lo = mid;
            }
        }
        tintR += (1.0f - tintR) * hi;
        tintG += (1.0f - tintG) * hi;
        tintB += (1.0f - tintB) * hi;
    }

    // Enforce minBackgroundY at worst-case black background (bg = 0 => lin = yInt).
    if (effMinY > 0.001f && eval_composite_luma(yInt, tintR, tintG, tintB, effAlpha) < effMinY) {
        float lo = 0.0f;
        float hi = 1.0f;
        if (eval_composite_luma(1.0f, tintR, tintG, tintB, effAlpha) >= effMinY) {
            for (int iter = 0; iter < 20; ++iter) {
                const float mid = 0.5f * (lo + hi);
                if (eval_composite_luma(mid, tintR, tintG, tintB, effAlpha) >= effMinY) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }
        }
        const float prevWhite = std::clamp(yInt + slope, hi, 1.0f);
        yInt = hi;
        slope = std::clamp(prevWhite - yInt, 0.0f, 1.0f - yInt);
    }

    // Enforce maxBackgroundY at worst-case white background (bg = 1 => lin = yInt + slope).
    const float linWhite = std::clamp(yInt + slope, 0.0f, 1.0f);
    if (effMaxY < 0.999f && eval_composite_luma(linWhite, tintR, tintG, tintB, effAlpha) > effMaxY) {
        float lo = 0.0f;
        float hi = 1.0f;
        if (eval_composite_luma(0.0f, tintR, tintG, tintB, effAlpha) <= effMaxY) {
            for (int iter = 0; iter < 20; ++iter) {
                const float mid = 0.5f * (lo + hi);
                if (eval_composite_luma(mid, tintR, tintG, tintB, effAlpha) <= effMaxY) {
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
        } else {
            lo = 0.0f;
        }
        if (yInt > lo) {
            yInt = lo;
        }
        slope = std::clamp(slope, 0.0f, std::max(0.0f, lo - yInt));
    }

    out.yIntercept = std::clamp(yInt, 0.0f, 1.0f);
    out.slope = std::clamp(slope, 0.0f, 1.0f - out.yIntercept);
    out.tintWithAlpha = winrt::Windows::UI::Color{
        alphaByte,
        static_cast<uint8_t>(std::lround(std::clamp(tintR, 0.0f, 1.0f) * 255.0f)),
        static_cast<uint8_t>(std::lround(std::clamp(tintG, 0.0f, 1.0f) * 255.0f)),
        static_cast<uint8_t>(std::lround(std::clamp(tintB, 0.0f, 1.0f) * 255.0f))
    };
    return out;
}

void apply_linear_transfer_brush_props(
    const wuc::CompositionEffectBrush& brush,
    float yInt,
    float slope,
    winrt::Windows::UI::Color tintWithAlpha) {
    auto props = brush.Properties();
    props.InsertScalar(L"Lin.RedYIntercept", yInt);
    props.InsertScalar(L"Lin.RedSlope", slope);
    props.InsertScalar(L"Lin.GreenYIntercept", yInt);
    props.InsertScalar(L"Lin.GreenSlope", slope);
    props.InsertScalar(L"Lin.BlueYIntercept", yInt);
    props.InsertScalar(L"Lin.BlueSlope", slope);
    props.InsertColor(L"Tint.Color", tintWithAlpha);
}

class D2DBorderEffect : public winrt::implements<
    D2DBorderEffect,
    wge::IGraphicsEffect,
    wge::IGraphicsEffectSource,
    ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
public:
    explicit D2DBorderEffect(wge::IGraphicsEffectSource source)
        : m_source(std::move(source)) {}

    winrt::hstring Name() const { return winrt::hstring(m_name); }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        if (!id) return E_POINTER;
        *id = kEffectBorderClsid;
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
        *count = 2;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index, ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (!value) return E_POINTER;
        *value = nullptr;
        if (index != D2D1_BORDER_PROP_EDGE_MODE_X && index != D2D1_BORDER_PROP_EDGE_MODE_Y) {
            return E_INVALIDARG;
        }
        try {
            auto pv = wf::PropertyValue::CreateUInt32(
                static_cast<uint32_t>(D2D1_BORDER_EDGE_MODE_WRAP)).as<wf::IPropertyValue>();
            return pv.as(IID_PPV_ARGS(value));
        } catch (...) {
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index, ABI::Windows::Graphics::Effects::IGraphicsEffectSource** source) noexcept override {
        if (!source) return E_POINTER;
        *source = nullptr;
        if (index != 0 || !m_source) return E_INVALIDARG;
        return m_source.as(IID_PPV_ARGS(source));
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }

private:
    std::wstring m_name;
    wge::IGraphicsEffectSource m_source;
};

class D2DGaussianBlurEffect : public winrt::implements<
    D2DGaussianBlurEffect,
    wge::IGraphicsEffect,
    wge::IGraphicsEffectSource,
    ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
public:
    D2DGaussianBlurEffect(std::wstring name, float stdDev, wge::IGraphicsEffectSource source)
        : m_name(std::move(name)), m_stdDev(stdDev), m_source(std::move(source)) {}

    winrt::hstring Name() const { return winrt::hstring(m_name); }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        if (!id) return E_POINTER;
        *id = kEffectGaussianBlurClsid;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR name,
        UINT* index,
        ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override {
        if (!name || !index || !mapping) return E_POINTER;
        if (wcscmp(name, L"StandardDeviation") == 0) {
            *index = D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION;
            *mapping = ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 3;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index, ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (!value) return E_POINTER;
        *value = nullptr;
        try {
            if (index == D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION) {
                auto pv = wf::PropertyValue::CreateSingle(m_stdDev).as<wf::IPropertyValue>();
                return pv.as(IID_PPV_ARGS(value));
            }
            if (index == D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION) {
                auto pv = wf::PropertyValue::CreateUInt32(
                    static_cast<uint32_t>(D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED)).as<wf::IPropertyValue>();
                return pv.as(IID_PPV_ARGS(value));
            }
            if (index == D2D1_GAUSSIANBLUR_PROP_BORDER_MODE) {
                auto pv = wf::PropertyValue::CreateUInt32(
                    static_cast<uint32_t>(D2D1_BORDER_MODE_HARD)).as<wf::IPropertyValue>();
                return pv.as(IID_PPV_ARGS(value));
            }
        } catch (...) {
            return E_FAIL;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index, ABI::Windows::Graphics::Effects::IGraphicsEffectSource** source) noexcept override {
        if (!source) return E_POINTER;
        *source = nullptr;
        if (index != 0 || !m_source) return E_INVALIDARG;
        return m_source.as(IID_PPV_ARGS(source));
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }

private:
    std::wstring m_name;
    float m_stdDev = 12.0f;
    wge::IGraphicsEffectSource m_source;
};

class D2DLinearTransferEffect : public winrt::implements<
    D2DLinearTransferEffect,
    wge::IGraphicsEffect,
    wge::IGraphicsEffectSource,
    ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
public:
    D2DLinearTransferEffect(std::wstring name, float yIntercept, float slope, wge::IGraphicsEffectSource source)
        : m_name(std::move(name)), m_yIntercept(yIntercept), m_slope(slope), m_source(std::move(source)) {}

    winrt::hstring Name() const { return winrt::hstring(m_name); }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        if (!id) return E_POINTER;
        *id = kEffectLinearTransferClsid;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR name,
        UINT* index,
        ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override {
        if (!name || !index || !mapping) return E_POINTER;
        *mapping = ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
        if (wcscmp(name, L"RedYIntercept") == 0) { *index = D2D1_LINEARTRANSFER_PROP_RED_Y_INTERCEPT; return S_OK; }
        if (wcscmp(name, L"RedSlope") == 0) { *index = D2D1_LINEARTRANSFER_PROP_RED_SLOPE; return S_OK; }
        if (wcscmp(name, L"GreenYIntercept") == 0) { *index = D2D1_LINEARTRANSFER_PROP_GREEN_Y_INTERCEPT; return S_OK; }
        if (wcscmp(name, L"GreenSlope") == 0) { *index = D2D1_LINEARTRANSFER_PROP_GREEN_SLOPE; return S_OK; }
        if (wcscmp(name, L"BlueYIntercept") == 0) { *index = D2D1_LINEARTRANSFER_PROP_BLUE_Y_INTERCEPT; return S_OK; }
        if (wcscmp(name, L"BlueSlope") == 0) { *index = D2D1_LINEARTRANSFER_PROP_BLUE_SLOPE; return S_OK; }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 13;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index, ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (!value) return E_POINTER;
        *value = nullptr;
        try {
            switch (index) {
                case D2D1_LINEARTRANSFER_PROP_RED_Y_INTERCEPT:
                case D2D1_LINEARTRANSFER_PROP_GREEN_Y_INTERCEPT:
                case D2D1_LINEARTRANSFER_PROP_BLUE_Y_INTERCEPT: {
                    auto pv = wf::PropertyValue::CreateSingle(m_yIntercept).as<wf::IPropertyValue>();
                    return pv.as(IID_PPV_ARGS(value));
                }
                case D2D1_LINEARTRANSFER_PROP_RED_SLOPE:
                case D2D1_LINEARTRANSFER_PROP_GREEN_SLOPE:
                case D2D1_LINEARTRANSFER_PROP_BLUE_SLOPE: {
                    auto pv = wf::PropertyValue::CreateSingle(m_slope).as<wf::IPropertyValue>();
                    return pv.as(IID_PPV_ARGS(value));
                }
                case D2D1_LINEARTRANSFER_PROP_RED_DISABLE:
                case D2D1_LINEARTRANSFER_PROP_GREEN_DISABLE:
                case D2D1_LINEARTRANSFER_PROP_BLUE_DISABLE: {
                    auto pv = wf::PropertyValue::CreateBoolean(false).as<wf::IPropertyValue>();
                    return pv.as(IID_PPV_ARGS(value));
                }
                case D2D1_LINEARTRANSFER_PROP_ALPHA_Y_INTERCEPT: {
                    auto pv = wf::PropertyValue::CreateSingle(0.0f).as<wf::IPropertyValue>();
                    return pv.as(IID_PPV_ARGS(value));
                }
                case D2D1_LINEARTRANSFER_PROP_ALPHA_SLOPE: {
                    auto pv = wf::PropertyValue::CreateSingle(1.0f).as<wf::IPropertyValue>();
                    return pv.as(IID_PPV_ARGS(value));
                }
                case D2D1_LINEARTRANSFER_PROP_ALPHA_DISABLE:
                case D2D1_LINEARTRANSFER_PROP_CLAMP_OUTPUT: {
                    auto pv = wf::PropertyValue::CreateBoolean(true).as<wf::IPropertyValue>();
                    return pv.as(IID_PPV_ARGS(value));
                }
                default:
                    return E_INVALIDARG;
            }
        } catch (...) {
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE GetSource(UINT index, ABI::Windows::Graphics::Effects::IGraphicsEffectSource** source) noexcept override {
        if (!source) return E_POINTER;
        *source = nullptr;
        if (index != 0 || !m_source) return E_INVALIDARG;
        return m_source.as(IID_PPV_ARGS(source));
    }

    HRESULT STDMETHODCALLTYPE GetSourceCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }

private:
    std::wstring m_name;
    float m_yIntercept = 0.0f;
    float m_slope = 1.0f;
    wge::IGraphicsEffectSource m_source;
};

class D2DArithmeticCompositeEffect : public winrt::implements<
    D2DArithmeticCompositeEffect,
    wge::IGraphicsEffect,
    wge::IGraphicsEffectSource,
    ABI::Windows::Graphics::Effects::IGraphicsEffectD2D1Interop> {
public:
    // Source index 0 is "Source" (coefficient B), index 1 is "Destination" (coefficient C):
    // Output = C1*Source*Destination + C2*Source + C3*Destination + C4.
    D2DArithmeticCompositeEffect(wge::IGraphicsEffectSource sourceNew, wge::IGraphicsEffectSource sourceOld)
        : m_sources{ std::move(sourceNew), std::move(sourceOld) } {}

    winrt::hstring Name() const { return winrt::hstring(m_name); }
    void Name(winrt::hstring const& value) { m_name = value; }

    HRESULT STDMETHODCALLTYPE GetEffectId(GUID* id) noexcept override {
        if (!id) return E_POINTER;
        *id = kEffectArithmeticCompositeClsid;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNamedPropertyMapping(
        LPCWSTR name,
        UINT* index,
        ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) noexcept override {
        if (!name || !index || !mapping) return E_POINTER;
        if (wcscmp(name, L"Coefficients") == 0) {
            *index = D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS;
            *mapping = ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        if (wcscmp(name, L"ClampOutput") == 0) {
            *index = D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT;
            *mapping = ABI::Windows::Graphics::Effects::GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyCount(UINT* count) noexcept override {
        if (!count) return E_POINTER;
        *count = 2;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetProperty(UINT index, ABI::Windows::Foundation::IPropertyValue** value) noexcept override {
        if (!value) return E_POINTER;
        *value = nullptr;
        try {
            if (index == D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS) {
                std::array<float, 4> coeffs{ 0.0f, 1.0f, 0.0f, 0.0f };
                auto pv = wf::PropertyValue::CreateSingleArray(coeffs).as<wf::IPropertyValue>();
                return pv.as(IID_PPV_ARGS(value));
            }
            if (index == D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT) {
                auto pv = wf::PropertyValue::CreateBoolean(true).as<wf::IPropertyValue>();
                return pv.as(IID_PPV_ARGS(value));
            }
        } catch (...) {
            return E_FAIL;
        }
        return E_INVALIDARG;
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
    std::wstring m_name = L"Blend";
    std::array<wge::IGraphicsEffectSource, 2> m_sources;
};

struct SharedCompositorNoise {
    wuc::CompositionGraphicsDevice graphicsDevice{ nullptr };
    wuc::CompositionDrawingSurface drawingSurface{ nullptr };
    wuc::CompositionSurfaceBrush surfaceBrush{ nullptr };
    wuc::CompositionEffectFactory borderFactory{ nullptr };
    wuc::CompositionBrush tileBrush{ nullptr };
    uint32_t creationIndex = 0;

    static std::shared_ptr<SharedCompositorNoise> get_or_create(const wuc::Compositor& compositor) noexcept {
        if (!compositor) return nullptr;
        void* const compAbi = winrt::get_abi(compositor);
        if (!compAbi) return nullptr;

        static std::mutex s_noiseMutex;
        static std::unordered_map<void*, std::weak_ptr<SharedCompositorNoise>> s_noiseCache;
        static uint32_t s_createdCount = 0;

        std::lock_guard<std::mutex> lock(s_noiseMutex);
        for (auto it = s_noiseCache.begin(); it != s_noiseCache.end(); ) {
            if (it->second.expired()) {
                it = s_noiseCache.erase(it);
            } else {
                ++it;
            }
        }
        if (auto it = s_noiseCache.find(compAbi); it != s_noiseCache.end()) {
            if (auto existing = it->second.lock()) {
                return existing;
            }
        }

        auto entry = std::make_shared<SharedCompositorNoise>();
        try {
            HMODULE hD3d11 = GetModuleHandleW(L"d3d11.dll");
            if (!hD3d11) {
                hD3d11 = LoadLibraryW(L"d3d11.dll");
            }
            auto pD3D11CreateDevice = hD3d11
                ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(hD3d11, "D3D11CreateDevice"))
                : nullptr;
            if (!pD3D11CreateDevice) {
                return nullptr;
            }

            winrt::com_ptr<ID3D11Device> d3dDevice;
            D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
            const D3D_FEATURE_LEVEL levels[] = {
                D3D_FEATURE_LEVEL_11_1,
                D3D_FEATURE_LEVEL_11_0,
                D3D_FEATURE_LEVEL_10_1,
                D3D_FEATURE_LEVEL_10_0
            };
            HRESULT hr = pD3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_HARDWARE,
                nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels,
                static_cast<UINT>(std::size(levels)),
                D3D11_SDK_VERSION,
                d3dDevice.put(),
                &fl,
                nullptr);
            if (FAILED(hr) || !d3dDevice) {
                hr = pD3D11CreateDevice(
                    nullptr,
                    D3D_DRIVER_TYPE_WARP,
                    nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                    levels,
                    static_cast<UINT>(std::size(levels)),
                    D3D11_SDK_VERSION,
                    d3dDevice.put(),
                    &fl,
                    nullptr);
            }
            if (FAILED(hr) || !d3dDevice) {
                return nullptr;
            }

            auto dxgiDevice = d3dDevice.try_as<IDXGIDevice>();
            if (!dxgiDevice) {
                return nullptr;
            }
            winrt::com_ptr<ID2D1Device> d2dDevice;
            hr = D2D1CreateDevice(dxgiDevice.get(), nullptr, d2dDevice.put());
            if (FAILED(hr) || !d2dDevice) {
                return nullptr;
            }

            auto compInterop = compositor.try_as<ABI::Windows::UI::Composition::ICompositorInterop>();
            if (!compInterop) {
                return nullptr;
            }
            winrt::com_ptr<ABI::Windows::UI::Composition::ICompositionGraphicsDevice> abiGfx;
            hr = compInterop->CreateGraphicsDevice(d2dDevice.get(), abiGfx.put());
            if (FAILED(hr) || !abiGfx) {
                return nullptr;
            }
            entry->graphicsDevice = abiGfx.as<wuc::CompositionGraphicsDevice>();

            constexpr uint32_t kTileSize = 128u;
            entry->drawingSurface = entry->graphicsDevice.CreateDrawingSurface(
                wf::Size{ static_cast<float>(kTileSize), static_cast<float>(kTileSize) },
                wgx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                wgx::DirectXAlphaMode::Premultiplied);
            if (!entry->drawingSurface) {
                return nullptr;
            }

            auto surfInterop = entry->drawingSurface.try_as<ABI::Windows::UI::Composition::ICompositionDrawingSurfaceInterop>();
            if (!surfInterop) {
                return nullptr;
            }

            winrt::com_ptr<ID2D1DeviceContext> d2dDc;
            POINT offset{};
            hr = surfInterop->BeginDraw(
                nullptr,
                __uuidof(ID2D1DeviceContext),
                reinterpret_cast<void**>(d2dDc.put()),
                &offset);
            if (FAILED(hr) || !d2dDc) {
                return nullptr;
            }

            std::vector<uint8_t> pixels(static_cast<size_t>(kTileSize) * kTileSize * 4u, 0u);
            uint32_t rng = 0x9E3779B9u;
            auto next_u8 = [&rng]() noexcept -> uint32_t {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                return (rng >> 24) & 0xFFu;
            };
            for (size_t i = 0; i < static_cast<size_t>(kTileSize) * kTileSize; ++i) {
                const uint32_t tri = (next_u8() + next_u8()) >> 1;
                const uint8_t v = static_cast<uint8_t>(std::clamp(static_cast<int>(tri), 16, 240));
                pixels[i * 4u + 0u] = v;
                pixels[i * 4u + 1u] = v;
                pixels[i * 4u + 2u] = v;
                pixels[i * 4u + 3u] = 255u;
            }

            D2D1_BITMAP_PROPERTIES1 bp{};
            bp.pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
            bp.dpiX = 96.0f;
            bp.dpiY = 96.0f;
            winrt::com_ptr<ID2D1Bitmap1> bmp;
            hr = d2dDc->CreateBitmap(D2D1::SizeU(kTileSize, kTileSize), pixels.data(), kTileSize * 4u, &bp, bmp.put());
            if (SUCCEEDED(hr) && bmp) {
                d2dDc->SetTransform(D2D1::Matrix3x2F::Identity());
                d2dDc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
                const D2D1_RECT_F dst = D2D1::RectF(
                    static_cast<float>(offset.x),
                    static_cast<float>(offset.y),
                    static_cast<float>(offset.x + static_cast<LONG>(kTileSize)),
                    static_cast<float>(offset.y + static_cast<LONG>(kTileSize)));
                d2dDc->DrawBitmap(bmp.get(), &dst, 1.0f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            }
            const HRESULT endHr = surfInterop->EndDraw();
            if (FAILED(endHr)) {
                return nullptr;
            }

            entry->surfaceBrush = compositor.CreateSurfaceBrush(entry->drawingSurface);
            entry->surfaceBrush.Stretch(wuc::CompositionStretch::None);
            entry->surfaceBrush.HorizontalAlignmentRatio(0.0f);
            entry->surfaceBrush.VerticalAlignmentRatio(0.0f);

            wuc::CompositionEffectSourceParameter noiseParam(L"Noise");
            auto borderFx = winrt::make<D2DBorderEffect>(noiseParam.as<wge::IGraphicsEffectSource>());
            entry->borderFactory = compositor.CreateEffectFactory(borderFx);
            if (entry->borderFactory) {
                auto tiled = entry->borderFactory.CreateBrush();
                if (tiled) {
                    tiled.SetSourceParameter(L"Noise", entry->surfaceBrush);
                    entry->tileBrush = tiled.as<wuc::CompositionBrush>();
                }
            }
            if (!entry->tileBrush) {
                entry->tileBrush = entry->surfaceBrush.as<wuc::CompositionBrush>();
            }
            entry->creationIndex = ++s_createdCount;
            s_noiseCache[compAbi] = entry;
            return entry;
        } catch (...) {
            return nullptr;
        }
    }
};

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

T1PremultipliedBlendSample t1_blend_premultiplied(float oldAlpha, float newAlpha, float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    T1PremultipliedBlendSample out{};
    out.oldWeight = 1.0f - k;
    out.newWeight = k;
    out.totalAlpha = std::clamp(oldAlpha, 0.0f, 1.0f) * out.oldWeight +
                     std::clamp(newAlpha, 0.0f, 1.0f) * out.newWeight;
    return out;
}

T1PremultipliedColor t1_blend_premultiplied_rgba(
    const T1PremultipliedColor& oldColor,
    const T1PremultipliedColor& newColor,
    float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    const float wOld = 1.0f - k;
    T1PremultipliedColor out{};
    out.r = oldColor.r * wOld + newColor.r * k;
    out.g = oldColor.g * wOld + newColor.g * k;
    out.b = oldColor.b * wOld + newColor.b * k;
    out.a = oldColor.a * wOld + newColor.a * k;
    return out;
}

float t1_source_over_independent_alpha(float oldAlpha, float newAlpha, float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    const float oldA = std::clamp(oldAlpha, 0.0f, 1.0f) * (1.0f - k);
    const float newA = std::clamp(newAlpha, 0.0f, 1.0f) * k;
    return newA + oldA * (1.0f - newA);
}

T1PremultipliedColor t1_source_over_independent_rgba(
    const T1PremultipliedColor& oldColor,
    const T1PremultipliedColor& newColor,
    float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    const float oldA = std::clamp(oldColor.a, 0.0f, 1.0f) * (1.0f - k);
    const float newA = std::clamp(newColor.a, 0.0f, 1.0f) * k;
    const float oldPremul = std::clamp(oldColor.a, 0.0f, 1.0f) > 1e-6f ? oldA / oldColor.a : 0.0f;
    const float newPremul = std::clamp(newColor.a, 0.0f, 1.0f) > 1e-6f ? newA / newColor.a : 0.0f;
    T1PremultipliedColor out{};
    out.r = newColor.r * newPremul + oldColor.r * oldPremul * (1.0f - newA);
    out.g = newColor.g * newPremul + oldColor.g * oldPremul * (1.0f - newA);
    out.b = newColor.b * newPremul + oldColor.b * oldPremul * (1.0f - newA);
    out.a = newA + oldA * (1.0f - newA);
    return out;
}

float t1_interaction_highlight_opacity(float specularIntensity, float hoverWeight, float pressWeight) noexcept {
    const float h = std::clamp(hoverWeight, 0.0f, 1.0f);
    const float p = std::clamp(pressWeight, 0.0f, 1.0f);
    const float base = std::clamp(specularIntensity * 0.12f, 0.02f, kT1HoverMaxOpacity);
    const float hoverPart = base * (1.0f + kT1HoverAmplitudeGain * h) *
                            (1.0f - (1.0f - kT1PressBrightnessGain) * p);
    const float glowPart = kT1PressGlowPeakOpacity * p;
    return std::clamp(hoverPart + glowPart, 0.0f, kT1HoverMaxOpacity);
}

float t1_hover_body_gain(float hoverWeight, float pressWeight) noexcept {
    const float h = std::clamp(hoverWeight, 0.0f, 1.0f);
    const float p = std::clamp(pressWeight, 0.0f, 1.0f);
    return 1.0f + kT1HoverBodyGain * h * (1.0f - 0.20f * p);
}

float t1_presence_coverage(float presence, bool hasGlyph) noexcept {
    if (hasGlyph) return 1.0f;
    const float p = std::clamp(presence, 0.0f, 1.0f);
    const float t = std::clamp(p / kT1PresenceCoverageEdge, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float t1_presence_scale(bool appearing, float progress, float currentScale) noexcept {
    const float cur = std::clamp(currentScale, 0.5f, 1.5f);
    const float k = std::clamp(progress, 0.0f, 1.0f);
    if (appearing) {
        const float remaining = 1.0f - k;
        const float eased = 1.0f - remaining * remaining * remaining;
        return cur + (1.0f - cur) * eased;
    }
    const float smooth = k * k * (3.0f - 2.0f * k);
    return cur + (kT1RemoveScaleTo - cur) * smooth;
}

SquircleRect t1_local_shape_rect(const SquircleRect& base, float scale) noexcept {
    const float s = std::clamp(std::isfinite(scale) ? scale : 1.0f, 0.5f, 1.5f);
    const float cx = base.x + base.w * 0.5f;
    const float cy = base.y + base.h * 0.5f;
    SquircleRect out = base;
    out.w = base.w * s;
    out.h = base.h * s;
    out.x = cx - out.w * 0.5f;
    out.y = cy - out.h * 0.5f;
    out.cornerRadius = base.cornerRadius * s;
    return out;
}

bool t1_local_shape_states_approx_equal(
    const std::vector<T1LocalShapeState>& a,
    const std::vector<T1LocalShapeState>& b,
    float eps) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::fabs(a[i].presence - b[i].presence) > eps ||
            std::fabs(a[i].scale - b[i].scale) > eps ||
            std::fabs(a[i].hover - b[i].hover) > eps ||
            std::fabs(a[i].press - b[i].press) > eps ||
            a[i].hasGlyph != b[i].hasGlyph) {
            return false;
        }
    }
    return true;
}

void PersistentGlassVisualTree::try_init_effect_brush() noexcept {
    if (!m_compositor) {
        return;
    }
    wuc::CompositionBrush inProcessSource{ nullptr };
    if (m_backdropBrush) {
        inProcessSource = m_backdropBrush.as<wuc::CompositionBrush>();
    } else if (m_hostBackdropBrush) {
        inProcessSource = m_hostBackdropBrush.as<wuc::CompositionBrush>();
    }

    // 1. Mica / Mica Alt factory: Backdrop -> LinearTransfer -> Composite(SOURCE_OVER, Tint) (ZERO extra GaussianBlur)
    try {
        if (!m_micaEffectFactory) {
            wuc::CompositionEffectSourceParameter backdropParam(L"Backdrop");
            auto linFx = winrt::make<D2DLinearTransferEffect>(
                L"Lin",
                0.10f,
                0.20f,
                backdropParam.as<wge::IGraphicsEffectSource>());
            auto tintFlood = winrt::make<D2DFloodEffect>(L"Tint", 0.13f, 0.13f, 0.13f, 0.80f);
            auto compFx = winrt::make<D2DMergeEffect>(
                kEffectCompositeClsid,
                static_cast<uint32_t>(D2D1_COMPOSITE_MODE_SOURCE_OVER),
                linFx,
                tintFlood);
            std::vector<winrt::hstring> anim = {
                winrt::hstring(L"Lin.RedYIntercept"),
                winrt::hstring(L"Lin.RedSlope"),
                winrt::hstring(L"Lin.GreenYIntercept"),
                winrt::hstring(L"Lin.GreenSlope"),
                winrt::hstring(L"Lin.BlueYIntercept"),
                winrt::hstring(L"Lin.BlueSlope"),
                winrt::hstring(L"Tint.Color")
            };
            m_micaEffectFactory = m_compositor.CreateEffectFactory(compFx, anim);
        }
    } catch (...) {
        m_micaEffectFactory = nullptr;
    }

    // 2. Acrylic & Liquid T1 factory: Backdrop -> GaussianBlur(Balanced, Hard) -> LinearTransfer -> Composite(SOURCE_OVER, Tint)
    try {
        if (!m_acrylicEffectFactory) {
            wuc::CompositionEffectSourceParameter backdropParam(L"Backdrop");
            auto blurFx = winrt::make<D2DGaussianBlurEffect>(
                L"Blur",
                22.0f,
                backdropParam.as<wge::IGraphicsEffectSource>());
            auto linFx = winrt::make<D2DLinearTransferEffect>(
                L"Lin",
                0.145f,
                0.25f,
                blurFx);
            auto tintFlood = winrt::make<D2DFloodEffect>(L"Tint", 0.17f, 0.17f, 0.17f, 0.15f);
            auto compFx = winrt::make<D2DMergeEffect>(
                kEffectCompositeClsid,
                static_cast<uint32_t>(D2D1_COMPOSITE_MODE_SOURCE_OVER),
                linFx,
                tintFlood);
            std::vector<winrt::hstring> anim = {
                winrt::hstring(L"Blur.StandardDeviation"),
                winrt::hstring(L"Lin.RedYIntercept"),
                winrt::hstring(L"Lin.RedSlope"),
                winrt::hstring(L"Lin.GreenYIntercept"),
                winrt::hstring(L"Lin.GreenSlope"),
                winrt::hstring(L"Lin.BlueYIntercept"),
                winrt::hstring(L"Lin.BlueSlope"),
                winrt::hstring(L"Tint.Color")
            };
            m_acrylicEffectFactory = m_compositor.CreateEffectFactory(compFx, anim);
        }
        if (m_acrylicEffectFactory && inProcessSource && !m_acrylicEffectBrush) {
            m_acrylicEffectBrush = m_acrylicEffectFactory.CreateBrush();
            if (m_acrylicEffectBrush) {
                m_acrylicEffectBrush.SetSourceParameter(L"Backdrop", inProcessSource);
                m_capabilitiesMask |= kT1CapEffectBrush;
            }
        }
    } catch (...) {
        m_acrylicEffectBrush = nullptr;
        m_acrylicEffectFactory = nullptr;
    }

    // 3. WinUI 3 Blur factory: Backdrop -> GaussianBlur(Balanced, Hard) -> LinearTransfer -> Composite(SOURCE_OVER, Tint)
    try {
        if (!m_blurEffectFactory) {
            wuc::CompositionEffectSourceParameter backdropParam(L"Backdrop");
            auto blurFx = winrt::make<D2DGaussianBlurEffect>(
                L"Blur",
                11.0f,
                backdropParam.as<wge::IGraphicsEffectSource>());
            auto linFx = winrt::make<D2DLinearTransferEffect>(
                L"Lin",
                0.025f,
                0.34f,
                blurFx);
            auto tintFlood = winrt::make<D2DFloodEffect>(L"Tint", 0.13f, 0.14f, 0.16f, 0.18f);
            auto compFx = winrt::make<D2DMergeEffect>(
                kEffectCompositeClsid,
                static_cast<uint32_t>(D2D1_COMPOSITE_MODE_SOURCE_OVER),
                linFx,
                tintFlood);
            std::vector<winrt::hstring> anim = {
                winrt::hstring(L"Blur.StandardDeviation"),
                winrt::hstring(L"Lin.RedYIntercept"),
                winrt::hstring(L"Lin.RedSlope"),
                winrt::hstring(L"Lin.GreenYIntercept"),
                winrt::hstring(L"Lin.GreenSlope"),
                winrt::hstring(L"Lin.BlueYIntercept"),
                winrt::hstring(L"Lin.BlueSlope"),
                winrt::hstring(L"Tint.Color")
            };
            m_blurEffectFactory = m_compositor.CreateEffectFactory(compFx, anim);
        }
        if (m_blurEffectFactory && inProcessSource && !m_blurEffectBrush) {
            m_blurEffectBrush = m_blurEffectFactory.CreateBrush();
            if (m_blurEffectBrush) {
                m_blurEffectBrush.SetSourceParameter(L"Backdrop", inProcessSource);
                m_capabilitiesMask |= kT1CapEffectBrush;
            }
        }
    } catch (...) {
        m_blurEffectBrush = nullptr;
        m_blurEffectFactory = nullptr;
    }
}

void PersistentGlassVisualTree::try_init_blend_graph() noexcept {
    if (!m_compositor || m_blendFactory) {
        return;
    }
    try {
        wuc::CompositionEffectSourceParameter newParam(L"New");
        wuc::CompositionEffectSourceParameter oldParam(L"Old");
        auto blendFx = winrt::make<D2DArithmeticCompositeEffect>(
            newParam.as<wge::IGraphicsEffectSource>(),
            oldParam.as<wge::IGraphicsEffectSource>());
        std::vector<winrt::hstring> anim = {
            winrt::hstring(L"Blend.Coefficients")
        };
        m_blendFactory = m_compositor.CreateEffectFactory(blendFx, anim);
        if (m_blendFactory) {
            m_capabilitiesMask |= kT1CapArithmeticBlend;
        }
    } catch (...) {
        m_blendFactory = nullptr;
        m_blendBrush = nullptr;
    }
}

void PersistentGlassVisualTree::try_init_blurred_wallpaper_brush() noexcept {
    if (!m_compositor || m_micaBrushAttempted || m_blurredWallpaperBrush) {
        return;
    }
    m_micaBrushAttempted = true;
    try {
        auto compWithWp = m_compositor.try_as<wuc::ICompositorWithBlurredWallpaperBackdropBrush>();
        if (!compWithWp) {
            return;
        }
        auto wpBrush = compWithWp.TryCreateBlurredWallpaperBackdropBrush();
        if (!wpBrush) {
            return;
        }
        m_blurredWallpaperBrush = std::move(wpBrush);
        m_capabilitiesMask |= kT1CapBlurredWallpaper;
        if (m_micaEffectFactory) {
            auto micaBrush = m_micaEffectFactory.CreateBrush();
            if (micaBrush) {
                micaBrush.SetSourceParameter(L"Backdrop", m_blurredWallpaperBrush);
                m_micaEffectBrush = std::move(micaBrush);
                m_capabilitiesMask |= kT1CapEffectBrush;
            }
        }
    } catch (...) {
        m_blurredWallpaperBrush = nullptr;
        m_micaEffectBrush = nullptr;
    }
}

void PersistentGlassVisualTree::try_init_noise_layer() noexcept {
    if (!m_compositor || m_noiseBrush) {
        return;
    }
    auto shared = SharedCompositorNoise::get_or_create(m_compositor);
    if (shared && shared->tileBrush) {
        m_noiseBrush = shared->tileBrush;
        m_noiseCreationCount = shared->creationIndex;
        m_sharedNoiseHandle = std::move(shared);
        m_capabilitiesMask |= kT1CapNoiseTile;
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

        // Dedicated content layer: clip-transition opacity animates here, while motionOpacity
        // stays the single owner of m_glass.Opacity.
        m_content = compositor.CreateContainerVisual();
        m_content.Offset(wfn::float3{ 0.0f, 0.0f, 0.0f });

        // Layer 1: Out-of-process D3D11/DirectComposition surface (T2/T3)
        m_externalBrush = compositor.CreateSurfaceBrush();
        m_externalBrush.Stretch(wuc::CompositionStretch::Fill);
        m_externalSprite = compositor.CreateSpriteVisual();
        m_externalSprite.Brush(m_externalBrush);
        m_externalSprite.IsVisible(false);

        // Layer 2: In-process BackdropBrush (+ GaussianBlur) & BlurredWallpaperBackdropBrush (Mica)
        try {
            m_backdropBrush = compositor.CreateBackdropBrush();
        } catch (...) {
            m_backdropBrush = nullptr;
        }
        try {
            m_hostBackdropBrush = compositor.CreateHostBackdropBrush();
        } catch (...) {
            m_hostBackdropBrush = nullptr;
        }
        try_init_effect_brush();
        try_init_blend_graph();
        try_init_blurred_wallpaper_brush();
        m_backdropSprite = compositor.CreateSpriteVisual();
        if (m_acrylicEffectBrush) {
            m_backdropSprite.Brush(m_acrylicEffectBrush);
        } else if (m_blurEffectBrush) {
            m_backdropSprite.Brush(m_blurEffectBrush);
        } else if (m_backdropBrush) {
            m_backdropSprite.Brush(m_backdropBrush);
        } else if (m_hostBackdropBrush) {
            m_backdropSprite.Brush(m_hostBackdropBrush);
        }
        m_backdropSprite.IsVisible(false);

        // Layer 3: Fallback tint / Blur / Liquid / Solid / Clear overlay
        m_tintBrush = compositor.CreateColorBrush(winrt::Windows::UI::Color{ 0, 255, 255, 255 });
        m_tintSprite = compositor.CreateSpriteVisual();
        m_tintSprite.Brush(m_tintBrush);
        m_tintSprite.IsVisible(false);

        // Layer 3b: Static tiled monochrome noise surface (Acrylic 2% grain, NEVER animated)
        try_init_noise_layer();
        m_noiseSprite = compositor.CreateSpriteVisual();
        if (m_noiseBrush) {
            m_noiseSprite.Brush(m_noiseBrush);
        }
        m_noiseSprite.Opacity(0.02f);
        m_noiseSprite.IsVisible(false);

        // Layer 4: Per-island optical depth & specular cap vector shapes inside clip
        m_bodyVisual = compositor.CreateShapeVisual();
        m_bodyVisual.IsVisible(false);

        // Layer 4b: Per-island inner shadow (contour gradient on the shadow side, inside clip)
        m_innerShadowVisual = compositor.CreateShapeVisual();
        m_innerShadowVisual.IsVisible(false);
        m_capabilitiesMask |= kT1CapInnerShadow;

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

        auto contentChildren = m_content.Children();
        contentChildren.InsertAtTop(m_externalSprite);
        contentChildren.InsertAtTop(m_backdropSprite);
        contentChildren.InsertAtTop(m_tintSprite);
        contentChildren.InsertAtTop(m_noiseSprite);
        contentChildren.InsertAtTop(m_bodyVisual);
        contentChildren.InsertAtTop(m_innerShadowVisual);
        contentChildren.InsertAtTop(m_highlightSprite);

        m_pendingExternalBrush = compositor.CreateSurfaceBrush();
        m_pendingExternalBrush.Stretch(wuc::CompositionStretch::Fill);
        m_capabilitiesMask |= kT1CapLocalShapeStates;

        auto glassChildren = m_glass.Children();
        glassChildren.InsertAtTop(m_content);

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
        m_pressed = false;
        m_systemEffectsBlocked = false;
        m_hoverBaseOpacity = 0.0f;
        m_highlightScale = 1.0f;
        m_reflectionGain = 1.0f;
        m_lastMotionOffsetX = 0.0f;
        m_lastMotionOffsetY = 0.0f;
        m_lastMotionScale = 1.0f;
        m_lastMotionOpacity = 1.0f;
        m_motionApplyCount = 0;
        m_clipTransitionCount = 0;
        m_localShapeStatesActive = false;
        m_sourceSwitch = SourceSwitchState{};
        m_sourceSwitchBeginQpc = 0u;
        m_lastNowQpc = 0u;
        m_pendingReleaseTransitionIds.clear();
        m_lastInProcessBackdropBrush = nullptr;
        m_lastBlendOldBrush = nullptr;
        m_lastBlendNewBrush = nullptr;
        m_activeExternalTransitionId = 0u;
        m_rejectedReadyCount = 0u;
        m_sourceSwitchActive = false;
        m_activeSource = T1SourceKind::InProcess;
        m_pendingTarget = T1SourceKind::InProcess;
        m_previousSource = T1SourceKind::InProcess;
        m_lastBlendMode = T1SourceBlendMode::None;
        m_lastFallbackReason = T1SourceFallbackReason::None;
        m_glintOwner = T1GlintOwner::None;
        m_blendProgress = 0.0f;
        m_blendOldWeight = 1.0f;
        m_blendNewWeight = 0.0f;
        m_t1LayerWeight = 1.0f;
        m_noiseLayerOpacity = 0.0f;
        m_blendInProgress = false;
        m_externalShown = false;
        m_pendingExternalSurface = nullptr;
        m_activeExternalSurface = nullptr;
        m_pendingExternalAbi = nullptr;
        m_activeExternalAbi = nullptr;
        m_hoverWeight = 0.0f;
        m_pressWeight = 0.0f;
        m_lastSpecular = 0.5f;
        m_highlightOpacityTarget = 0.0f;
        m_highlightGlowRadiusDips = 0.0f;
        m_highlightMinDimDips = 24.0f;
        m_lastHighlightDurationMs = 0u;
        m_lastHighlightSpring = false;
        m_lastLightX = 0.52f;
        m_lastLightY = 0.85f;
        m_lastRimStrokeDips = 1.0f;
        m_lastLocalShapeStates.clear();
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

wuc::CompositionSpriteShape PersistentGlassVisualTree::acquire_shape_slot(
    std::vector<GeoSlot>& pool,
    size_t& used,
    const std::vector<SquircleRect>& rects,
    bool allowRounded,
    bool inPlace) {
    if (rects.empty() || !m_compositor) return nullptr;
    const bool canRounded = allowRounded && rects.size() == 1u &&
        rects[0].squircleExp <= 2.01f && rects[0].w > 0.0f && rects[0].h > 0.0f;
    if (inPlace) {
        if (used >= pool.size()) return nullptr;
        GeoSlot& slot = pool[used++];
        if (!slot.shape || !slot.geometry) return nullptr;
        try {
            if (canRounded) {
                auto rr = slot.geometry.try_as<wuc::CompositionRoundedRectangleGeometry>();
                if (!rr) return nullptr;
                const auto& r = rects[0];
                rr.Offset(wfn::float2{ r.x, r.y });
                rr.Size(wfn::float2{ r.w, r.h });
                rr.CornerRadius(wfn::float2{ r.cornerRadius, r.cornerRadius });
            } else {
                auto pg = slot.geometry.try_as<wuc::CompositionPathGeometry>();
                if (!pg) return nullptr;
                pg.Path(wuc::CompositionPath(make_squircle_geometry_source(rects)));
            }
            return slot.shape;
        } catch (...) {
            return nullptr;
        }
    }
    wuc::CompositionGeometry geo{ nullptr };
    if (canRounded) {
        auto rr = m_compositor.CreateRoundedRectangleGeometry();
        const auto& r = rects[0];
        rr.Offset(wfn::float2{ r.x, r.y });
        rr.Size(wfn::float2{ r.w, r.h });
        rr.CornerRadius(wfn::float2{ r.cornerRadius, r.cornerRadius });
        geo = rr;
    } else {
        geo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source(rects)));
    }
    auto shape = m_compositor.CreateSpriteShape(geo);
    pool.push_back(GeoSlot{ shape, geo });
    return shape;
}

bool PersistentGlassVisualTree::can_update_geometry_in_place(const VisualUpdateParams& params) const noexcept {
    if (!m_geoPoolsBuilt || m_lastClipRects.empty() || params.clipRects.empty()) return false;
    if (!m_lastClipEnabled || !params.clipEnabled) return false;
    if (m_lastClipRects.size() != params.clipRects.size()) return false;
    if (m_lastUseExternalSurface != (params.useExternalSurface && params.externalSurface != nullptr)) return false;
    if (m_lastMaterialKind != params.materialKind) return false;
    if (m_lastIsDocked != params.isDocked) return false;
    if (std::fabs(m_lastGeoWidth - m_widthDips) > 0.5f ||
        std::fabs(m_lastGeoHeight - m_heightDips) > 0.5f) return false;
    if (std::fabs(params.dpiScale - m_lastDpiScale) > 0.001f) return false;
    if (std::fabs(params.fresnel - m_lastFresnel) > 0.02f) return false;
    if (std::fabs(params.specularIntensity - m_lastBodySpecular) > 0.02f) return false;
    if (std::fabs(params.tintOpacity - m_lastTintOpacity) > 0.01f) return false;
    if (std::fabs(params.rimDarkening - m_lastRimDarkening) > 0.02f) return false;
    if (std::fabs(params.blurDips - m_lastBlurDips) > 0.10f) return false;
    if (std::fabs(params.luminosityOpacity - m_lastLumOpacity) > 0.01f) return false;
    if (std::fabs(params.noiseOpacity - m_lastNoiseOpacity) > 0.005f) return false;
    if (std::fabs(params.strokeOpacity - m_lastStrokeOpacity) > 0.01f) return false;
    if (m_lastAppearanceFlags != params.appearanceFlags) return false;
    if (m_lastHasResolvedAppearance != params.hasResolvedAppearance) return false;
    if (std::fabs(params.minBackgroundY - m_lastMinBgY) > 0.002f) return false;
    if (std::fabs(params.maxBackgroundY - m_lastMaxBgY) > 0.002f) return false;
    if (std::fabs(params.lightDirX - m_lastBodyLightX) > 0.02f) return false;
    if (std::fabs(params.lightDirY - m_lastBodyLightY) > 0.02f) return false;
    if (m_lastTintColor.R != params.tintColor.R ||
        m_lastTintColor.G != params.tintColor.G ||
        m_lastTintColor.B != params.tintColor.B) return false;
    if (m_lastStrokeColor.R != params.strokeColor.R ||
        m_lastStrokeColor.G != params.strokeColor.G ||
        m_lastStrokeColor.B != params.strokeColor.B) return false;
    // Island template (circle/elongated/minDim) must stay identical so cached slots match.
    for (size_t i = 0; i < params.clipRects.size(); ++i) {
        const auto& a = m_lastClipRects[i];
        const auto& b = params.clipRects[i];
        const float minA = std::min(a.w, a.h);
        const float maxA = std::max(a.w, a.h);
        const float minB = std::min(b.w, b.h);
        const float maxB = std::max(b.w, b.h);
        const bool cirA = (std::fabs(a.w - a.h) <= 1.5f) && (a.cornerRadius >= minA * 0.45f);
        const bool cirB = (std::fabs(b.w - b.h) <= 1.5f) && (b.cornerRadius >= minB * 0.45f);
        const bool elA = !cirA && (maxA > minA * 1.45f);
        const bool elB = !cirB && (maxB > minB * 1.45f);
        if (cirA != cirB || elA != elB) return false;
        if ((minA > 8.0f) != (minB > 8.0f)) return false;
        if ((a.squircleExp <= 2.01f) != (b.squircleExp <= 2.01f)) return false;
    }
    return true;
}

bool PersistentGlassVisualTree::rebuild_geometry_and_rims(const VisualUpdateParams& params, bool inPlace) {
    const wfn::float2 fullSize{ m_widthDips, m_heightDips };
    const float safeDpi = std::clamp(params.dpiScale, 0.5f, 4.0f);
    const float px1 = std::clamp(1.0f / safeDpi, 0.25f, 2.0f);
    const bool hasClip = params.clipEnabled && !params.clipRects.empty();
    size_t maskUsed = 0u;
    size_t bodyUsed = 0u;
    size_t innerUsed = 0u;
    size_t rimUsed = 0u;
    if (!inPlace) {
        m_maskShapeCache.clear();
        m_bodyShapeCache.clear();
        m_innerShapeCache.clear();
        m_rimShapeCache.clear();
        m_geoPoolsBuilt = false;
    }
    const bool isDisabled = ((params.appearanceFlags & kAppearanceDisabled) != 0u);
    const bool isOpaqueFallback = ((params.appearanceFlags & (kAppearanceHighContrast | kAppearanceTransparencyOff)) != 0u);
    const bool isClear = (params.materialKind == MaterialKind::Clear);
    const bool isSolid = (params.materialKind == MaterialKind::Solid);
    const bool isMica = (params.materialKind == MaterialKind::MicaEmulated ||
                         params.materialKind == MaterialKind::MicaAltEmulated);
    const bool isBlur = (params.materialKind == MaterialKind::WindowsBlur);
    const bool isAcrylic = (params.materialKind == MaterialKind::Acrylic ||
                            params.materialKind == MaterialKind::Aero7);
    const bool isLiquid = (params.materialKind == MaterialKind::LiquidGlassIos26 ||
                           params.materialKind == MaterialKind::LiquidGlassIos27);

    // 1. Update inner glass CompositionGeometricClip
    if (hasClip) {
        const bool clipPathChanged = !m_clipPathGeo || !m_clip ||
            !squircle_rects_approx_equal(params.clipRects, m_lastClipRects);
        auto clipSrc = make_squircle_geometry_source(params.clipRects);
        wuc::CompositionPath clipPath(clipSrc);
        if (!m_clipPathGeo || !m_clip) {
            m_clipPathGeo = m_compositor.CreatePathGeometry(clipPath);
            m_clip = m_compositor.CreateGeometricClip(m_clipPathGeo);
        } else {
            m_clipPathGeo.Path(clipPath);
        }
        // Stream D: explicit clip transition on the dedicated content layer only when requested
        // and system motion is allowed. Never touches m_glass.Opacity (motionOpacity owner).
        const bool clipMotionAllowed = should_enable_motion_effects(
            params.animationsEnabled,
            (params.appearanceFlags & kAppearanceSaver) != 0u,
            (params.appearanceFlags & kAppearanceHighContrast) != 0u);
        if (clipPathChanged && params.motionClipTransition && clipMotionAllowed && m_content &&
            !params.useLocalShapeStates) {
            try {
                auto settle = m_compositor.CreateScalarKeyFrameAnimation();
                settle.Duration(std::chrono::milliseconds(kMotionAppearDurationMs));
                auto ease = m_compositor.CreateCubicBezierEasingFunction(
                    wfn::float2{ 0.16f, 1.0f }, wfn::float2{ 0.30f, 1.0f });
                settle.InsertKeyFrame(0.0f, kMotionBackdropScaleFrom);
                settle.InsertKeyFrame(1.0f, 1.0f, ease);
                m_content.StartAnimation(L"Opacity", settle);
                ++m_clipTransitionCount;
            } catch (...) {
            }
        }

        // 2. Update DropShadow cutout mask & inverse clip
        if (m_maskShapes && m_dropShadow) {
            m_maskShapes.Size(fullSize);
            if (m_maskSurface) {
                m_maskSurface.SourceSize(fullSize);
            }
            auto maskChildren = m_maskShapes.Shapes();
            if (!inPlace) maskChildren.Clear();
            for (const auto& r : params.clipRects) {
                auto sp = acquire_shape_slot(m_maskShapeCache, maskUsed, { r }, true, inPlace);
                if (!sp) return false;
                sp.FillBrush(m_maskFillBrush);
                if (!inPlace) maskChildren.Append(sp);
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
    m_lastLightX = dx;
    m_lastLightY = dy;
    m_lastRimStrokeDips = px1;

    const bool hasLocalStates = params.useLocalShapeStates &&
        !params.clipRects.empty() &&
        params.localShapeStates.size() == params.clipRects.size();
    auto state_for = [&](size_t idx) -> T1LocalShapeState {
        if (hasLocalStates && idx < params.localShapeStates.size()) {
            return params.localShapeStates[idx];
        }
        return T1LocalShapeState{};
    };
    auto body_mul_for = [&](size_t idx) -> float {
        const T1LocalShapeState st = state_for(idx);
        const float cov = t1_presence_coverage(st.presence, st.hasGlyph);
        const float h = std::clamp(st.hover, 0.0f, 1.0f);
        const float p = std::clamp(st.press, 0.0f, 1.0f);
        return cov * (1.0f + 0.05f * h) * (1.0f - 0.20f * p);
    };
    auto cap_mul_for = [&](size_t idx) -> float {
        const T1LocalShapeState st = state_for(idx);
        const float cov = t1_presence_coverage(st.presence, st.hasGlyph);
        const float h = std::clamp(st.hover, 0.0f, 1.0f);
        const float p = std::clamp(st.press, 0.0f, 1.0f);
        return cov * (1.0f + 0.25f * h) * (1.0f - 0.20f * p);
    };
    auto append_body = [&](const wuc::CompositionShape& shape, float mul) {
        scale_sprite_shape_gradient_alpha(shape, mul);
        if (!inPlace) m_bodyVisual.Shapes().Append(shape);
    };
    auto append_rim = [&](const wuc::CompositionShape& shape, float mul) {
        scale_sprite_shape_gradient_alpha(shape, mul);
        try {
            // ColorBrush has no gradient stops to scale. Clone it per shape so a
            // shared nominal brush is never mutated and neighbors keep their alpha.
            if (std::fabs(mul - 1.0f) > 0.0005f) {
                if (auto sp = shape.try_as<wuc::CompositionSpriteShape>()) {
                    if (auto colorBrush = sp.StrokeBrush().try_as<wuc::CompositionColorBrush>()) {
                        auto color = colorBrush.Color();
                        const float clampedMul = std::clamp(mul, 0.0f, 2.0f);
                        color.A = scale_alpha((static_cast<float>(color.A) / 255.0f) * clampedMul);
                        sp.StrokeBrush(m_compositor.CreateColorBrush(color));
                    }
                }
            }
        } catch (...) {
        }
        if (!inPlace) m_rimVisual.Shapes().Append(shape);
    };

    // 2b. Per-island subtle optical depth, top specular cap & opposite-side caustic (ONLY for Liquid Glass T1 inside clip)
    if (m_bodyVisual) {
        m_bodyVisual.Size(fullSize);
        auto bodyShapes = m_bodyVisual.Shapes();
        if (!inPlace) bodyShapes.Clear();

        if (!isDisabled && !isOpaqueFallback && isLiquid && !params.useExternalSurface && hasClip) {
            const float frostNorm = (params.blurDips > 0.001f)
                ? std::clamp((params.blurDips - 1.2f) / 8.8f, 0.0f, 1.0f)
                : std::clamp((params.tintOpacity - 0.075f) / 0.305f, 0.0f, 1.0f);
            const float matBodyScale = 1.0f - 0.30f * frostNorm;
            const float specNorm = std::clamp(specAmt, 0.05f, 1.2f);
            const float crystalClear = 1.0f - frostNorm;
            const bool isLightTheme = ((params.appearanceFlags & kAppearanceLight) != 0u);
            const uint8_t linHiAlpha = scale_alpha(
                std::clamp((0.030f + 0.040f * frostNorm) * (0.65f + 0.35f * specNorm), 0.015f, 0.09f));
            const uint8_t linMidAlpha = scale_alpha(
                std::clamp(0.01f + 0.025f * frostNorm, 0.005f, 0.04f));
            const uint8_t causticAlpha = scale_alpha(
                std::clamp((0.055f + 0.065f * specNorm) * (1.0f - 0.45f * frostNorm), 0.02f, 0.14f));
            const uint8_t causticR = static_cast<uint8_t>(std::clamp(
                static_cast<int>(std::lround(195.0f + 0.23f * params.tintColor.R)), 160, 255));
            const uint8_t causticG = static_cast<uint8_t>(std::clamp(
                static_cast<int>(std::lround(212.0f + 0.17f * params.tintColor.G)), 175, 255));
            const uint8_t causticB = static_cast<uint8_t>(std::clamp(
                static_cast<int>(std::lround(228.0f + 0.11f * params.tintColor.B)), 190, 255));
            const uint8_t capHiAlpha = scale_alpha(std::clamp((0.080f + 0.070f * specNorm) * (1.0f - 0.38f * frostNorm), 0.03f, 0.15f));
            const uint8_t capMidAlpha = static_cast<uint8_t>(std::lround(static_cast<double>(capHiAlpha) * (0.32 + 0.18 * frostNorm)));
            const uint8_t capSecAlphaCircle = static_cast<uint8_t>(std::lround(static_cast<double>(capHiAlpha) * 0.80));
            const uint8_t capSecAlphaRect = static_cast<uint8_t>(std::lround(static_cast<double>(capHiAlpha) * 0.65));

            size_t bodyShapeIndex = 0u;
            for (const auto& r : params.clipRects) {
                const float bodyMul = body_mul_for(bodyShapeIndex);
                const float capMul = cap_mul_for(bodyShapeIndex);
                ++bodyShapeIndex;
                const float minDim = std::min(r.w, r.h);
                const float maxDim = std::max(r.w, r.h);
                const bool isCircle = (std::fabs(r.w - r.h) <= 1.5f) && (r.cornerRadius >= minDim * 0.45f);
                const bool isElongated = !isCircle && (maxDim > minDim * 1.45f);
                auto volShape = acquire_shape_slot(m_bodyShapeCache, bodyUsed, { r }, true, inPlace);
                if (!volShape) return false;
                if (isCircle) {
                    const float cx = r.x + r.w * 0.5f;
                    const float cy = r.y + r.h * 0.5f;
                    const float rad = std::max(4.0f, minDim * 0.5f);
                    auto linGrad = m_compositor.CreateLinearGradientBrush();
                    linGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                    linGrad.StartPoint(wfn::float2{ cx - dx * rad, cy - dy * rad });
                    linGrad.EndPoint(wfn::float2{ cx + dx * rad, cy + dy * rad });
                    linGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ scale_alpha(0.075f * matBodyScale), 235, 244, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ scale_alpha(0.025f * frostNorm), 190, 210, 232 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.84f, winrt::Windows::UI::Color{ causticAlpha, causticR, causticG, causticB }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ scale_alpha((isLightTheme ? 0.03f : 0.06f) * matBodyScale), 0, 0, 0 }));
                    volShape.FillBrush(linGrad);
                } else if (isElongated) {
                    const bool horizontal = (r.w >= r.h);
                    const float cx = r.x + r.w * 0.5f;
                    const float cy = r.y + r.h * 0.5f;
                    const float spanShift = (horizontal ? r.h : r.w) * 0.5f;
                    const wfn::float2 pStart = horizontal
                        ? wfn::float2{ cx, (dy >= 0.0f) ? r.y : (r.y + r.h) }
                        : wfn::float2{ (dx >= 0.0f) ? r.x : (r.x + r.w), cy };
                    const wfn::float2 pEnd = horizontal
                        ? wfn::float2{ cx, (dy >= 0.0f) ? (r.y + r.h) : r.y }
                        : wfn::float2{ (dx >= 0.0f) ? (r.x + r.w) : r.x, cy };
                    (void)spanShift;
                    const uint8_t flatHi = static_cast<uint8_t>(std::lround(static_cast<double>(linHiAlpha) * 0.35));
                    const uint8_t flatCaustic = static_cast<uint8_t>(std::lround(static_cast<double>(causticAlpha) * 0.35));
                    auto linGrad = m_compositor.CreateLinearGradientBrush();
                    linGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                    linGrad.StartPoint(pStart);
                    linGrad.EndPoint(pEnd);
                    linGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ flatHi, 235, 245, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.84f, winrt::Windows::UI::Color{ flatCaustic, causticR, causticG, causticB }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ scale_alpha((0.025f + 0.010f * crystalClear) * matBodyScale), 0, 0, 0 }));
                    volShape.FillBrush(linGrad);
                } else {
                    const float sx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                    const float sy = (dy >= 0.0f) ? r.y : (r.y + r.h);
                    const float ox = (dx >= 0.0f) ? (r.x + r.w) : r.x;
                    const float oy = (dy >= 0.0f) ? (r.y + r.h) : r.y;
                    auto linGrad = m_compositor.CreateLinearGradientBrush();
                    linGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                    linGrad.StartPoint(wfn::float2{ sx, sy });
                    linGrad.EndPoint(wfn::float2{ ox, oy });
                    linGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ linHiAlpha, 235, 245, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.24f + 0.18f * frostNorm, winrt::Windows::UI::Color{ linMidAlpha, 215, 228, 245 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.50f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.84f, winrt::Windows::UI::Color{ causticAlpha, causticR, causticG, causticB }));
                    linGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ scale_alpha((0.04f + 0.02f * crystalClear) * matBodyScale), 0, 0, 0 }));
                    volShape.FillBrush(linGrad);
                }
                append_body(volShape, bodyMul);

                // Local per-endcap spotlights on elongated capsules (no flat gradient across straight span);
                // twin-pole linear specular cap on Circles (secondary 0.80 * primary) & compact rects.
                if (isElongated) {
                    const bool horizontal = (r.w >= r.h);
                    const float endInset = std::min(minDim * 0.42f, (r.cornerRadius > 1.0f) ? r.cornerRadius : (minDim * 0.35f));
                    const float priCx = (dx >= 0.0f) ? (r.x + endInset) : (r.x + r.w - endInset);
                    const float priCy = (dy >= 0.0f) ? (r.y + endInset) : (r.y + r.h - endInset);
                    const float secCx = (dx >= 0.0f) ? (r.x + r.w - endInset) : (r.x + endInset);
                    const float secCy = (dy >= 0.0f) ? (r.y + r.h - endInset) : (r.y + endInset);
                    const float endRadMajor = std::min(maxDim * 0.42f, minDim * 1.25f);
                    const float endRadMinor = minDim * 0.88f;
                    const wfn::float2 priRadius = horizontal
                        ? wfn::float2{ endRadMajor, endRadMinor }
                        : wfn::float2{ endRadMinor, endRadMajor };
                    const wfn::float2 secRadius = horizontal
                        ? wfn::float2{ endRadMajor * 0.90f, endRadMinor * 0.90f }
                        : wfn::float2{ endRadMinor * 0.90f, endRadMajor * 0.90f };

                    auto capPriShape = acquire_shape_slot(m_bodyShapeCache, bodyUsed, { r }, true, inPlace);
                    if (!capPriShape) return false;
                    auto capPriBrush = m_compositor.CreateRadialGradientBrush();
                    capPriBrush.MappingMode(wuc::CompositionMappingMode::Absolute);
                    capPriBrush.EllipseCenter(wfn::float2{ priCx - dx * endInset * 0.40f, priCy - dy * endInset * 0.40f });
                    capPriBrush.EllipseRadius(priRadius);
                    capPriBrush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    capPriBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ capHiAlpha, 248, 252, 255 }));
                    capPriBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.40f, winrt::Windows::UI::Color{ capMidAlpha, 230, 240, 252 }));
                    capPriBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    capPriShape.FillBrush(capPriBrush);
                    append_body(capPriShape, capMul);

                    auto capSecShape = acquire_shape_slot(m_bodyShapeCache, bodyUsed, { r }, true, inPlace);
                    if (!capSecShape) return false;
                    auto capSecBrush = m_compositor.CreateRadialGradientBrush();
                    capSecBrush.MappingMode(wuc::CompositionMappingMode::Absolute);
                    capSecBrush.EllipseCenter(wfn::float2{ secCx + dx * endInset * 0.40f, secCy + dy * endInset * 0.40f });
                    capSecBrush.EllipseRadius(secRadius);
                    capSecBrush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    capSecBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ capSecAlphaRect, 236, 244, 255 }));
                    capSecBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ static_cast<uint8_t>(capSecAlphaRect / 3), 232, 242, 255 }));
                    capSecBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    capSecShape.FillBrush(capSecBrush);
                    append_body(capSecShape, capMul);
                } else {
                    const uint8_t capSecAlpha = isCircle ? capSecAlphaCircle : capSecAlphaRect;
                    auto capShape = acquire_shape_slot(m_bodyShapeCache, bodyUsed, { r }, true, inPlace);
                    if (!capShape) return false;
                    const float csx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                    const float csy = (dy >= 0.0f) ? r.y : (r.y + r.h);
                    const float cox = (dx >= 0.0f) ? (r.x + r.w) : r.x;
                    const float coy = (dy >= 0.0f) ? (r.y + r.h) : r.y;
                    auto capGrad = m_compositor.CreateLinearGradientBrush();
                    capGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                    capGrad.StartPoint(wfn::float2{ csx, csy });
                    capGrad.EndPoint(wfn::float2{ cox, coy });
                    capGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ capHiAlpha, 248, 252, 255 }));
                    capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.14f + 0.12f * frostNorm, winrt::Windows::UI::Color{ capMidAlpha, 230, 240, 252 }));
                    capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.36f + 0.18f * frostNorm, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.88f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    capGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ capSecAlpha, 236, 244, 255 }));
                    capShape.FillBrush(capGrad);
                    append_body(capShape, capMul);
                }
            }
        }
        m_lastBodySpecular = params.specularIntensity;
        m_lastBodyLightX = params.lightDirX;
        m_lastBodyLightY = params.lightDirY;
    }

    // 2c. Per-island inner shadow (4..8% dark contour gradient on the shadow side, inside clip)
    if (m_innerShadowVisual) {
        m_innerShadowVisual.Size(fullSize);
        auto innerShapes = m_innerShadowVisual.Shapes();
        if (!inPlace) innerShapes.Clear();
        if (!isDisabled && !isOpaqueFallback && isLiquid && !params.useExternalSurface && hasClip) {
            const float frostNorm = (params.blurDips > 0.001f)
                ? std::clamp((params.blurDips - 1.2f) / 8.8f, 0.0f, 1.0f)
                : std::clamp((params.tintOpacity - 0.075f) / 0.305f, 0.0f, 1.0f);
            const bool isLightTheme = ((params.appearanceFlags & kAppearanceLight) != 0u);
            const float baseShadow = (0.04f + 0.04f * frostNorm) * (isLightTheme ? 0.85f : 1.0f);
            for (size_t i = 0; i < params.clipRects.size(); ++i) {
                const auto& r = params.clipRects[i];
                const T1LocalShapeState st = state_for(i);
                const float cov = t1_presence_coverage(st.presence, st.hasGlyph);
                const float pressMul = 1.0f - 0.20f * std::clamp(st.press, 0.0f, 1.0f);
                const uint8_t shadowAlpha = scale_alpha(baseShadow * cov * pressMul);
                if (shadowAlpha == 0u) {
                    continue;
                }
                const float minDim = std::min(r.w, r.h);
                if (minDim <= 2.0f) {
                    continue;
                }
                const float inset = std::clamp(minDim * 0.06f, 1.0f, 3.0f);
                const auto innerRects = offset_squircle_rects({ r }, -inset);
                auto innerShape = acquire_shape_slot(m_innerShapeCache, innerUsed, innerRects, true, inPlace);
                if (!innerShape) return false;
                const float sx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                const float sy = (dy >= 0.0f) ? r.y : (r.y + r.h);
                const float ox = (dx >= 0.0f) ? (r.x + r.w) : r.x;
                const float oy = (dy >= 0.0f) ? (r.y + r.h) : r.y;
                auto shadowGrad = m_compositor.CreateLinearGradientBrush();
                shadowGrad.MappingMode(wuc::CompositionMappingMode::Absolute);
                shadowGrad.StartPoint(wfn::float2{ sx, sy });
                shadowGrad.EndPoint(wfn::float2{ ox, oy });
                shadowGrad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                shadowGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ 0, 0, 0, 0 }));
                shadowGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.55f, winrt::Windows::UI::Color{ 0, 0, 0, 0 }));
                shadowGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.82f, winrt::Windows::UI::Color{ static_cast<uint8_t>(std::lround(shadowAlpha * 0.55)), 0, 0, 0 }));
                shadowGrad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ shadowAlpha, 0, 0, 0 }));
                innerShape.StrokeBrush(shadowGrad);
                innerShape.StrokeThickness(inset * 2.0f);
                innerShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                if (!inPlace) innerShapes.Append(innerShape);
            }
        }
    }

    // 3. Rebuild unified 1-physical-px rims / elevation borders
    if (m_rimVisual) {
        m_rimVisual.Size(fullSize);
        auto shapes = m_rimVisual.Shapes();
        if (!inPlace) shapes.Clear();

        if (!isDisabled && !isClear && !params.useExternalSurface) {
            const bool isFlatElevation = isMica || isAcrylic || isBlur || isSolid || isOpaqueFallback;
            const bool hasCustomStroke = params.hasResolvedAppearance && (params.strokeOpacity >= 0.0f);
            const bool isLightTheme = ((params.appearanceFlags & kAppearanceLight) != 0u);

            if (hasClip) {
                if (isFlatElevation) {
                    uint8_t strokeAlpha = 0u;
                    winrt::Windows::UI::Color strokeRgb{ 255, 255, 255, 255 };
                    if (hasCustomStroke) {
                        strokeAlpha = scale_alpha(params.strokeOpacity);
                        strokeRgb = params.strokeColor;
                    } else if (isSolid) {
                        strokeAlpha = (specAmt > 0.05f) ? scale_alpha(std::clamp(specAmt * 0.16f, 0.0f, kT1RimMaxAlphaSolid)) : 0u;
                    } else if (isMica) {
                        strokeAlpha = scale_alpha(isLightTheme ? 0.07f : 0.085f);
                        strokeRgb = isLightTheme ? winrt::Windows::UI::Color{ strokeAlpha, 0, 0, 0 } : winrt::Windows::UI::Color{ strokeAlpha, 255, 255, 255 };
                    } else {
                        strokeAlpha = scale_alpha(isLightTheme ? 0.08f : 0.11f);
                        strokeRgb = isLightTheme ? winrt::Windows::UI::Color{ strokeAlpha, 0, 0, 0 } : winrt::Windows::UI::Color{ strokeAlpha, 255, 255, 255 };
                    }
                    strokeRgb.A = strokeAlpha;

                    if (strokeAlpha > 0u) {
                        auto strokeBrush = m_compositor.CreateColorBrush(strokeRgb);
                        for (size_t i = 0; i < params.clipRects.size(); ++i) {
                            const auto& r = params.clipRects[i];
                            auto rShape = acquire_shape_slot(m_rimShapeCache, rimUsed, { r }, true, inPlace);
                            if (!rShape) return false;
                            rShape.StrokeBrush(strokeBrush);
                            rShape.StrokeThickness(px1);
                            rShape.IsStrokeNonScaling(true);
                            rShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                            append_rim(rShape, cap_mul_for(i));
                        }
                    }
                } else {
                    // Liquid Glass T1: adaptive 1 phys px outer contour + twin-pole diagonal specular rims
                    bool anyCircle = false;
                    for (const auto& r : params.clipRects) {
                        if ((std::fabs(r.w - r.h) <= 1.5f) && (r.cornerRadius >= std::min(r.w, r.h) * 0.45f)) {
                            anyCircle = true;
                            break;
                        }
                    }
                    const float maxTopAlpha = anyCircle ? kT1RimMaxAlphaCircles : kT1RimMaxAlphaLiquid;
                    const float topRimAlpha = anyCircle
                        ? std::clamp(0.10f + 0.55f * specAmt, 0.08f, maxTopAlpha)
                        : std::clamp(0.12f + 0.62f * specAmt, 0.10f, maxTopAlpha);
                    const float fresScale = std::clamp(params.fresnel, 0.15f, 1.4f);
                    const float specNorm = std::clamp(specAmt, 0.05f, 1.2f);
                    const uint8_t hiAlpha = scale_alpha(topRimAlpha);
                    const uint8_t loAlpha = scale_alpha(std::clamp(topRimAlpha * (0.12f + 0.06f * fresScale), 0.01f, maxTopAlpha * 0.25f));

                    winrt::Windows::UI::Color outerCol{};
                    if (hasCustomStroke && isLightTheme) {
                        outerCol = params.strokeColor;
                        outerCol.A = scale_alpha(std::clamp(params.strokeOpacity, 0.08f, 0.36f));
                    } else if (hasCustomStroke && !isLightTheme) {
                        const uint8_t darkAlpha = scale_alpha(std::clamp(0.10f + 0.16f * std::clamp(params.rimDarkening, 0.0f, 1.0f), 0.08f, 0.18f));
                        outerCol = winrt::Windows::UI::Color{ darkAlpha, 0, 0, 0 };
                    } else {
                        const uint8_t darkAlpha = scale_alpha(std::clamp(0.14f + 0.25f * std::clamp(params.rimDarkening, 0.0f, 1.0f), 0.12f, 0.24f));
                        outerCol = winrt::Windows::UI::Color{ darkAlpha, 0, 0, 0 };
                    }
                    if (m_outerFrameBrush) {
                        m_outerFrameBrush.Color(outerCol);
                    }

                    const auto outerRects = offset_squircle_rects(params.clipRects, 0.5f * px1);
                    for (size_t i = 0; i < params.clipRects.size(); ++i) {
                        const auto& r = params.clipRects[i];
                        const float rimMul = cap_mul_for(i);
                        const float minDim = std::min(r.w, r.h);
                        const float maxDim = std::max(r.w, r.h);
                        const bool isCircle = (std::fabs(r.w - r.h) <= 1.5f) && (r.cornerRadius >= minDim * 0.45f);
                        const bool isElongated = !isCircle && (maxDim > minDim * 1.45f);
                        const float secRatio = isCircle ? 0.80f : 0.72f;
                        const uint8_t secAlpha = scale_alpha(std::clamp(topRimAlpha * secRatio, 0.04f, maxTopAlpha * (isCircle ? 0.85f : 0.75f)));
                        const float sx = (dx >= 0.0f) ? r.x : (r.x + r.w);
                        const float sy = (dy >= 0.0f) ? r.y : (r.y + r.h);
                        const float ox = (dx >= 0.0f) ? (r.x + r.w) : r.x;
                        const float oy = (dy >= 0.0f) ? (r.y + r.h) : r.y;

                        // 1 phys px outer contour hairline
                        if (outerCol.A > 0u) {
                            auto oShape = acquire_shape_slot(m_rimShapeCache, rimUsed, { outerRects[i] }, true, inPlace);
                            if (!oShape) return false;
                            oShape.StrokeBrush(m_outerFrameBrush);
                            oShape.StrokeThickness(px1);
                            oShape.IsStrokeNonScaling(true);
                            oShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                            append_rim(oShape, rimMul);
                        }

                        if (hiAlpha > 0) {
                            if (isElongated) {
                                // Faint perimeter baseline + local per-endcap radial specular rims (no flat straight stretch)
                                auto baseShape = acquire_shape_slot(m_rimShapeCache, rimUsed, { r }, true, inPlace);
                                if (!baseShape) return false;
                                baseShape.StrokeBrush(m_compositor.CreateColorBrush(winrt::Windows::UI::Color{ loAlpha, 224, 236, 255 }));
                                baseShape.StrokeThickness(px1);
                                baseShape.IsStrokeNonScaling(true);
                                baseShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                                append_rim(baseShape, rimMul);

                                const float endRimRad = std::min(maxDim * 0.40f, minDim * 1.35f);

                                auto priShape = acquire_shape_slot(m_rimShapeCache, rimUsed, { r }, true, inPlace);
                                if (!priShape) return false;
                                auto priBrush = m_compositor.CreateRadialGradientBrush();
                                priBrush.MappingMode(wuc::CompositionMappingMode::Absolute);
                                priBrush.EllipseCenter(wfn::float2{ sx, sy });
                                priBrush.EllipseRadius(wfn::float2{ endRimRad, endRimRad });
                                priBrush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                                priBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ hiAlpha, 255, 255, 255 }));
                                priBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.50f, winrt::Windows::UI::Color{ loAlpha, 236, 244, 255 }));
                                priBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 0, 224, 236, 255 }));
                                priShape.StrokeBrush(priBrush);
                                priShape.StrokeThickness(px1);
                                priShape.IsStrokeNonScaling(true);
                                priShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                                append_rim(priShape, rimMul);

                                auto secShape = acquire_shape_slot(m_rimShapeCache, rimUsed, { r }, true, inPlace);
                                if (!secShape) return false;
                                auto secBrush = m_compositor.CreateRadialGradientBrush();
                                secBrush.MappingMode(wuc::CompositionMappingMode::Absolute);
                                secBrush.EllipseCenter(wfn::float2{ ox, oy });
                                secBrush.EllipseRadius(wfn::float2{ endRimRad * 0.92f, endRimRad * 0.92f });
                                secBrush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                                secBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ secAlpha, 242, 248, 255 }));
                                secBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.55f, winrt::Windows::UI::Color{ loAlpha, 228, 238, 255 }));
                                secBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 0, 224, 236, 255 }));
                                secShape.StrokeBrush(secBrush);
                                secShape.StrokeThickness(px1);
                                secShape.IsStrokeNonScaling(true);
                                secShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                                append_rim(secShape, rimMul);
                            } else {
                                auto rShape = acquire_shape_slot(m_rimShapeCache, rimUsed, { r }, true, inPlace);
                                if (!rShape) return false;
                                auto grad = m_compositor.CreateLinearGradientBrush();
                                grad.MappingMode(wuc::CompositionMappingMode::Absolute);
                                grad.StartPoint(wfn::float2{ sx, sy });
                                grad.EndPoint(wfn::float2{ ox, oy });
                                grad.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ hiAlpha, 255, 255, 255 }));
                                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.28f, winrt::Windows::UI::Color{ static_cast<uint8_t>((hiAlpha + loAlpha) / 2), 238, 246, 255 }));
                                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.55f, winrt::Windows::UI::Color{ loAlpha, 224, 236, 255 }));
                                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(0.84f, winrt::Windows::UI::Color{ static_cast<uint8_t>((secAlpha + loAlpha) / 2), 228, 238, 255 }));
                                grad.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ secAlpha, 242, 248, 255 }));
                                rShape.StrokeBrush(grad);
                                rShape.StrokeThickness(px1);
                                rShape.IsStrokeNonScaling(true);
                                rShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                                append_rim(rShape, rimMul);
                            }
                        }

                        // Cached inner diagonal arc at 1.50 DIP inset (in [1.25..1.75]), bounded strictly to opposite (-lightDir) quadrant
                        if (minDim > 8.0f) {
                            constexpr float kInnerArcInsetDips = 1.50f;
                            const auto innerRects = offset_squircle_rects({ r }, -kInnerArcInsetDips);
                            const auto& ir = innerRects[0];
                            const float irMin = std::min(ir.w, ir.h);
                            const float capRad = (ir.cornerRadius > 1.0f)
                                ? std::clamp(ir.cornerRadius, 2.0f, irMin * 0.5f)
                                : std::max(2.0f, irMin * 0.25f);
                            const float ecx = isCircle
                                ? (ir.x + ir.w * 0.5f)
                                : ((dx >= 0.0f) ? (ir.x + ir.w - capRad) : (ir.x + capRad));
                            const float ecy = isCircle
                                ? (ir.y + ir.h * 0.5f)
                                : ((dy >= 0.0f) ? (ir.y + ir.h - capRad) : (ir.y + capRad));
                            const float arcCenterX = ecx + dx * capRad;
                            const float arcCenterY = ecy + dy * capRad;
                            const float arcRadius = isCircle ? (capRad * 0.95f) : (capRad * 1.15f);
                            const float arcPeak = isLightTheme
                                ? std::clamp(0.08f * (0.85f + 0.15f * specNorm), 0.06f, 0.10f)
                                : std::clamp(0.12f * (0.85f + 0.15f * specNorm), 0.10f, 0.16f);
                            const uint8_t arcPeakAlpha = (specAmt >= 0.05f) ? scale_alpha(arcPeak) : 0u;

                            if (arcPeakAlpha > 0u) {
                                auto innerShape = acquire_shape_slot(m_rimShapeCache, rimUsed, innerRects, true, inPlace);
                                if (!innerShape) return false;
                                auto innerBrush = m_compositor.CreateRadialGradientBrush();
                                innerBrush.MappingMode(wuc::CompositionMappingMode::Absolute);
                                innerBrush.EllipseCenter(wfn::float2{ arcCenterX, arcCenterY });
                                innerBrush.EllipseRadius(wfn::float2{ arcRadius, arcRadius });
                                innerBrush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                                innerBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ arcPeakAlpha, 245, 250, 255 }));
                                innerBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ static_cast<uint8_t>(arcPeakAlpha / 2), 232, 242, 255 }));
                                innerBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.85f, winrt::Windows::UI::Color{ static_cast<uint8_t>(arcPeakAlpha / 8), 224, 236, 255 }));
                                innerBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 0, 224, 236, 255 }));
                                innerShape.StrokeBrush(innerBrush);
                                innerShape.StrokeThickness(px1);
                                innerShape.IsStrokeNonScaling(true);
                                innerShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                                append_rim(innerShape, rimMul);
                            }
                        }
                    }
                }
            } else if (params.isDocked && m_widthDips > 2.0f && m_heightDips > 2.0f) {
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
                winrt::Windows::UI::Color dockedCol{ 0, 255, 255, 255 };
                if (hasCustomStroke) {
                    dockedCol = params.strokeColor;
                    dockedCol.A = scale_alpha(params.strokeOpacity);
                } else {
                    const uint8_t dockedAlpha = isSolid
                        ? (specAmt > 0.05f ? scale_alpha(std::clamp(specAmt * 0.14f, 0.0f, kT1RimMaxAlphaSolid)) : 0u)
                        : scale_alpha(std::clamp(0.06f + 0.65f * specAmt, 0.04f, kT1RimMaxAlphaFluent));
                    dockedCol = winrt::Windows::UI::Color{ dockedAlpha, 255, 255, 255 };
                }
                if (dockedCol.A > 0) {
                    if (inPlace) return false;
                    auto lg = m_compositor.CreateLineGeometry();
                    lg.Start(p0);
                    lg.End(p1);
                    auto sp = m_compositor.CreateSpriteShape(lg);
                    sp.StrokeBrush(m_compositor.CreateColorBrush(dockedCol));
                    sp.StrokeThickness(px1);
                    sp.IsStrokeNonScaling(true);
                    append_rim(sp, cap_mul_for(0));
                }
            }
        }
    }

    if (inPlace) {
        if (maskUsed != m_maskShapeCache.size() ||
            bodyUsed != m_bodyShapeCache.size() ||
            innerUsed != m_innerShapeCache.size() ||
            rimUsed != m_rimShapeCache.size()) {
            return false;
        }
        m_geoPoolsBuilt = true;
        ++m_geometryInplaceUpdateCount;
    } else {
        m_geoPoolsBuilt = true;
        ++m_geometryFullRebuildCount;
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
    m_lastLumOpacity = params.luminosityOpacity;
    m_lastNoiseOpacity = params.noiseOpacity;
    m_lastStrokeOpacity = params.strokeOpacity;
    m_lastAppearanceFlags = params.appearanceFlags;
    m_lastHasResolvedAppearance = params.hasResolvedAppearance;
    m_lastMinBgY = params.minBackgroundY;
    m_lastMaxBgY = params.maxBackgroundY;
    m_lastTintColor = params.tintColor;
    m_lastStrokeColor = params.strokeColor;
    m_lastLocalShapeStates = hasLocalStates ? params.localShapeStates : std::vector<T1LocalShapeState>{};
    ++m_clipUpdateCount;
    return true;
}

void PersistentGlassVisualTree::update(const VisualUpdateParams& params) noexcept {
    update(params, params.nowQpc);
}

void PersistentGlassVisualTree::update(const VisualUpdateParams& params, uint64_t nowQpc) noexcept {
    if (!m_root || !m_compositor || !m_glass) return;
    try {
        const uint64_t effectiveNow = (nowQpc != 0u) ? nowQpc : params.nowQpc;
        if (effectiveNow != 0u) m_lastNowQpc = effectiveNow;
        const uint64_t sampleNow = (effectiveNow != 0u) ? effectiveNow : m_lastNowQpc;

        m_widthDips = std::max(0.0f, params.widthDips);
        m_heightDips = std::max(0.0f, params.heightDips);
        const wfn::float2 fullSize{ m_widthDips, m_heightDips };

        // GA-02 P1-4: Disable 200ms implicit Opacity/Size animations while frame-by-frame
        // motion sampling is driving visuals on T1 fallback so they never fight each other.
        const bool localStatesDriving =
            params.useLocalShapeStates && !params.clipRects.empty() &&
            params.localShapeStates.size() == params.clipRects.size();
        const bool frameDrivenMotion =
            !params.useExternalSurface &&
            (localStatesDriving ||
             params.motionClipTransition ||
             std::fabs(params.motionOffsetX) > 1e-4f ||
             std::fabs(params.motionOffsetY) > 1e-4f ||
             std::fabs(params.motionScale - 1.0f) > 1e-4f ||
             std::fabs(params.motionOpacity - 1.0f) > 1e-4f);
        apply_implicit_animations(params.animationsEnabled && !frameDrivenMotion);

        // Stream D: reduced motion, High Contrast or Battery Saver immediately cancel all decorative effects.
        const bool saverActive = ((params.appearanceFlags & kAppearanceSaver) != 0u);
        const bool highContrastActive = ((params.appearanceFlags & kAppearanceHighContrast) != 0u);
        const bool transparencyOff = ((params.appearanceFlags & kAppearanceTransparencyOff) != 0u);
        const bool isDisabled = ((params.appearanceFlags & kAppearanceDisabled) != 0u);
        const bool isOpaqueFallback = highContrastActive || transparencyOff;
        const bool policySafeT1 = isDisabled || isOpaqueFallback || saverActive;
        m_systemEffectsBlocked = saverActive || highContrastActive;
        const bool motionEffectsAllowed = should_enable_motion_effects(
            params.animationsEnabled, saverActive, highContrastActive);
        if (!motionEffectsAllowed) {
            reset_interaction(false);
            if (m_content) {
                try {
                    m_content.StopAnimation(L"Opacity");
                    m_content.Opacity(1.0f);
                } catch (...) {
                }
            }
        }
        if (policySafeT1 && (m_sourceSwitchActive || m_activeSource == T1SourceKind::External)) {
            cancel_source_switch_for_policy(T1SourceFallbackReason::PolicyRestricted);
        }
        if (m_sourceSwitchActive && params.animationsEnabled && frameDrivenMotion) {
            // Preserve source-switch cross-fade blending when system animations are on,
            // while keeping 200ms implicit Size/Opacity animations detached from T1 visuals.
            m_animationsApplied = true;
            advance_source_switch(sampleNow);
            m_animationsApplied = false;
        } else {
            advance_source_switch(sampleNow);
        }

        m_root.Size(fullSize);
        m_glass.Size(fullSize);
        if (m_shadowSprite) m_shadowSprite.Size(fullSize);

        // Effective clip rects: per-shape local scale for T1 local shape states.
        VisualUpdateParams p = params;
        const bool localStatesValid = p.useLocalShapeStates && !p.clipRects.empty() &&
            p.localShapeStates.size() == p.clipRects.size();
        m_localShapeStatesActive = localStatesValid;
        if (localStatesValid) {
            if (!motionEffectsAllowed || policySafeT1) {
                // Reduced Motion, High Contrast, Transparency off and Battery Saver
                // commit the static endpoint; no presence, scale or interaction impulse survives.
                for (auto& state : p.localShapeStates) {
                    state.presence = 1.0f;
                    state.scale = 1.0f;
                    state.hover = 0.0f;
                    state.press = 0.0f;
                }
            }
            for (size_t i = 0; i < p.clipRects.size(); ++i) {
                p.clipRects[i] = t1_local_shape_rect(p.clipRects[i], p.localShapeStates[i].scale);
            }
        } else {
            p.useLocalShapeStates = false;
        }

        {
            if (!motionEffectsAllowed) {
                // VD08: forbidden motion always resets own-layer motion to neutral values.
                apply_motion_visual(0.0f, 0.0f, 1.0f, 1.0f, false);
            } else if (p.useLocalShapeStates) {
                // Local per-shape motion owns geometry/layers; never scale the whole panel with a dominant record.
                if (std::fabs(m_lastMotionOffsetX) > 1e-4f || std::fabs(m_lastMotionOffsetY) > 1e-4f ||
                    std::fabs(m_lastMotionScale - 1.0f) > 1e-4f || std::fabs(m_lastMotionOpacity - 1.0f) > 1e-4f) {
                    apply_motion_visual(0.0f, 0.0f, 1.0f, 1.0f, false);
                }
                if (m_content) {
                    try {
                        m_content.StopAnimation(L"Opacity");
                        m_content.Opacity(1.0f);
                    } catch (...) {
                    }
                }
            } else {
                const float targetScale = std::clamp(params.motionScale, 0.5f, 1.5f);
                const float targetOpacity = std::clamp(params.motionOpacity, 0.0f, 1.0f);
                if (std::fabs(params.motionOffsetX - m_lastMotionOffsetX) > 1e-4f ||
                    std::fabs(params.motionOffsetY - m_lastMotionOffsetY) > 1e-4f ||
                    std::fabs(targetScale - m_lastMotionScale) > 1e-4f ||
                    std::fabs(targetOpacity - m_lastMotionOpacity) > 1e-4f) {
                    apply_motion_visual(
                        params.motionOffsetX,
                        params.motionOffsetY,
                        targetScale,
                        targetOpacity,
                        true);
                }
            }
        }

        const bool externalReadyParams = params.useExternalSurface && (params.externalSurface != nullptr);
        const bool externalParams = (params.useExternalSurface || params.externalSurfacePending) &&
            (params.externalSurface != nullptr);
        const bool isClear = (params.materialKind == MaterialKind::Clear);
        const bool isSolid = (params.materialKind == MaterialKind::Solid);
        const bool isMica = (params.materialKind == MaterialKind::MicaEmulated ||
                             params.materialKind == MaterialKind::MicaAltEmulated);
        const bool isMicaAlt = (params.materialKind == MaterialKind::MicaAltEmulated);
        const bool isBlur = (params.materialKind == MaterialKind::WindowsBlur);
        const bool isAcrylic = (params.materialKind == MaterialKind::Acrylic ||
                                params.materialKind == MaterialKind::Aero7);
        const bool isLiquid = (params.materialKind == MaterialKind::LiquidGlassIos26 ||
                               params.materialKind == MaterialKind::LiquidGlassIos27);
        const bool isLightTheme = ((params.appearanceFlags & kAppearanceLight) != 0u);
        const float effOpacity = std::clamp(params.tintOpacity, 0.0f, 1.0f);
        const wuc::CompositionBrush fallbackInProcessBrush = m_backdropBrush
            ? m_backdropBrush.as<wuc::CompositionBrush>()
            : m_hostBackdropBrush.as<wuc::CompositionBrush>();
        m_nativeMicaActive = false;
        m_lastAppliedBlurStdDev = 0.0f;
        m_lastAppliedLinYIntercept = 0.0f;
        m_lastAppliedLinSlope = 1.0f;
        m_lastInProcessBackdropBrush = nullptr;
        m_noiseLayerOpacity = 0.0f;

        // Resolve Ready-gated switch vs legacy immediate external mode.
        bool showT1 = false;
        bool showExternalSettled = false;
        bool blendActive = false;
        if (m_sourceSwitchActive) {
            if (m_blendInProgress) {
                blendActive = true;
            } else if (m_activeSource == T1SourceKind::External && m_externalShown) {
                showExternalSettled = true;
            } else {
                showT1 = true;
            }
        } else if (m_sourceSwitch.phase == SourceSwitchPhase::Failed) {
            if (m_activeSource == T1SourceKind::External && (!externalReadyParams || policySafeT1)) {
                if (m_activeExternalTransitionId != 0u) {
                    queue_pending_release(m_activeExternalTransitionId);
                    m_activeExternalTransitionId = 0u;
                }
                m_activeSource = T1SourceKind::InProcess;
                m_externalShown = false;
                m_activeExternalSurface = nullptr;
                m_activeExternalAbi = nullptr;
            }
            showT1 = (m_activeSource != T1SourceKind::External);
            showExternalSettled = !showT1;
        } else {
            if (policySafeT1 || !externalReadyParams) {
                if (m_activeSource == T1SourceKind::External && m_activeExternalTransitionId != 0u) {
                    queue_pending_release(m_activeExternalTransitionId);
                    m_activeExternalTransitionId = 0u;
                }
                m_activeSource = T1SourceKind::InProcess;
                m_externalShown = false;
                m_activeExternalSurface = nullptr;
                m_activeExternalAbi = nullptr;
                showT1 = true;
            } else {
                m_activeSource = T1SourceKind::External;
                m_externalShown = true;
                showExternalSettled = true;
            }
        }

        // Bind pending external surface while a switch to External is in flight.
        if (externalParams && m_sourceSwitchActive && m_pendingTarget == T1SourceKind::External) {
            void* surfAbi = winrt::get_abi(params.externalSurface);
            if (surfAbi != m_pendingExternalAbi || !m_pendingExternalSurface) {
                m_pendingExternalBrush.Surface(params.externalSurface);
                m_pendingExternalSurface = params.externalSurface;
                m_pendingExternalAbi = surfAbi;
            }
        } else if (showExternalSettled && externalReadyParams && !m_sourceSwitchActive) {
            void* surfAbi = winrt::get_abi(params.externalSurface);
            if (!m_activeExternalSurface || surfAbi != m_activeExternalAbi) {
                m_activeExternalSurface = params.externalSurface;
                m_activeExternalAbi = surfAbi;
                m_externalBrush.Surface(params.externalSurface);
                m_lastExternalSurfaceAbi = surfAbi;
            }
        }

        const bool t1Involved = m_sourceSwitchActive &&
            (m_previousSource == T1SourceKind::InProcess || m_pendingTarget == T1SourceKind::InProcess);
        const bool t1Prepared = !isDisabled &&
            (showT1 || t1Involved || (blendActive && m_previousSource == T1SourceKind::InProcess));
        VisualUpdateParams t1Params = p;
        t1Params.useExternalSurface = false;
        t1Params.externalSurface = nullptr;
        VisualUpdateParams geomParams = t1Prepared ? t1Params : p;

        // External surface layer (T2 / T3) vs T1 persistent graphs
        if (isDisabled) {
            m_externalSprite.IsVisible(false);
            m_backdropSprite.IsVisible(false);
            if (m_noiseSprite) m_noiseSprite.IsVisible(false);
            m_tintSprite.IsVisible(false);
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_innerShadowVisual) m_innerShadowVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
        } else if (!t1Prepared) {
            // External-only: T1 backdrop/tint/noise layers stay hidden.
            m_backdropSprite.IsVisible(false);
            if (m_noiseSprite) m_noiseSprite.IsVisible(false);
            m_tintSprite.IsVisible(false);
        } else {
            m_externalSprite.IsVisible(false);

            if (isClear) {
                m_backdropSprite.IsVisible(false);
                if (m_noiseSprite) m_noiseSprite.IsVisible(false);
                if (effOpacity > 0.001f) {
                    winrt::Windows::UI::Color clearTint = params.tintColor;
                    clearTint.A = scale_alpha(effOpacity);
                    m_tintBrush.Color(clearTint);
                    m_tintSprite.Size(fullSize);
                    m_tintSprite.IsVisible(true);
                } else {
                    m_tintSprite.IsVisible(false);
                }
            } else if (isSolid || isOpaqueFallback) {
                m_backdropSprite.IsVisible(false);
                if (m_noiseSprite) m_noiseSprite.IsVisible(false);
                winrt::Windows::UI::Color solidTint = params.tintColor;
                solidTint.A = (effOpacity > 0.001f)
                    ? scale_alpha(effOpacity)
                    : ((solidTint.A > 0) ? solidTint.A : 255u);
                m_tintBrush.Color(solidTint);
                m_tintSprite.Size(fullSize);
                m_tintSprite.IsVisible(true);
            } else if (isMica) {
                if (m_noiseSprite) m_noiseSprite.IsVisible(false);
                try_init_blurred_wallpaper_brush();
                const float nomYInt = isMicaAlt ? (isLightTheme ? 0.500f : 0.105f) : (isLightTheme ? 0.550f : 0.100f);
                const float nomSlope = isMicaAlt ? (isLightTheme ? 0.350f : 0.120f) : (isLightTheme ? 0.350f : 0.200f);
                const auto solved = solve_linear_transfer_and_tint(
                    nomYInt, nomSlope, params.tintColor, effOpacity, false, isLightTheme,
                    params.minBackgroundY, params.maxBackgroundY);
                m_lastAppliedLinYIntercept = solved.yIntercept;
                m_lastAppliedLinSlope = solved.slope;

                if (m_micaEffectBrush && m_blurredWallpaperBrush) {
                    apply_linear_transfer_brush_props(
                        m_micaEffectBrush, solved.yIntercept, solved.slope, solved.tintWithAlpha);
                    m_backdropSprite.Brush(m_micaEffectBrush);
                    m_backdropSprite.Opacity(1.0f);
                    m_backdropSprite.Size(fullSize);
                    m_backdropSprite.IsVisible(true);
                    m_tintSprite.IsVisible(false);
                    m_nativeMicaActive = true;
                } else {
                    // Graceful temporary fallback while daemon routes monitor once to T2 microtexture
                    if (m_acrylicEffectBrush) {
                        m_lastAppliedBlurStdDev = 22.0f;
                        m_acrylicEffectBrush.Properties().InsertScalar(L"Blur.StandardDeviation", 22.0f);
                        apply_linear_transfer_brush_props(
                            m_acrylicEffectBrush, solved.yIntercept, solved.slope, solved.tintWithAlpha);
                        m_backdropSprite.Brush(m_acrylicEffectBrush);
                        m_tintSprite.IsVisible(false);
                    } else {
                        m_backdropSprite.Brush(fallbackInProcessBrush);
                        m_tintBrush.Color(solved.tintWithAlpha);
                        m_tintSprite.Size(fullSize);
                        m_tintSprite.IsVisible(effOpacity > 0.001f);
                    }
                    m_backdropSprite.Opacity(1.0f);
                    m_backdropSprite.Size(fullSize);
                    m_backdropSprite.IsVisible(true);
                }
            } else if (isAcrylic) {
                const float effNoise = (params.noiseOpacity >= 0.0f)
                    ? std::clamp(params.noiseOpacity, 0.0f, 0.10f)
                    : 0.02f;
                const bool hasNoise = (effNoise > 0.0005f) && (m_noiseBrush != nullptr);
                const float blurStdDev = (params.blurDips > 0.001f)
                    ? std::clamp(params.blurDips * 1.4f, 16.0f, 24.0f)
                    : 22.0f;
                const float nomYInt = isLightTheme ? 0.520f : 0.145f;
                const float nomSlope = isLightTheme ? 0.380f : 0.250f;
                const auto solved = solve_linear_transfer_and_tint(
                    nomYInt, nomSlope, params.tintColor, effOpacity, hasNoise, isLightTheme,
                    params.minBackgroundY, params.maxBackgroundY);
                m_lastAppliedLinYIntercept = solved.yIntercept;
                m_lastAppliedLinSlope = solved.slope;

                if (m_acrylicEffectBrush) {
                    m_lastAppliedBlurStdDev = blurStdDev;
                    m_acrylicEffectBrush.Properties().InsertScalar(L"Blur.StandardDeviation", blurStdDev);
                    apply_linear_transfer_brush_props(
                        m_acrylicEffectBrush, solved.yIntercept, solved.slope, solved.tintWithAlpha);
                    m_backdropSprite.Brush(m_acrylicEffectBrush);
                    m_tintSprite.IsVisible(false);
                } else {
                    m_backdropSprite.Brush(fallbackInProcessBrush);
                    m_tintBrush.Color(solved.tintWithAlpha);
                    m_tintSprite.Size(fullSize);
                    m_tintSprite.IsVisible(effOpacity > 0.001f);
                }
                m_backdropSprite.Opacity(1.0f);
                m_backdropSprite.Size(fullSize);
                m_backdropSprite.IsVisible(true);

                if (m_noiseSprite) {
                    if (hasNoise) {
                        m_noiseLayerOpacity = effNoise;
                        m_noiseSprite.Size(fullSize);
                        m_noiseSprite.Opacity(effNoise);
                        m_noiseSprite.IsVisible(true);
                    } else {
                        m_noiseSprite.IsVisible(false);
                    }
                }
            } else if (isBlur) {
                if (m_noiseSprite) m_noiseSprite.IsVisible(false);
                const float blurStdDev = (params.blurDips > 0.001f)
                    ? std::clamp(params.blurDips * 0.9f, 8.0f, 12.0f)
                    : 11.0f;
                const float nomYInt = isLightTheme ? 0.450f : 0.025f;
                const float nomSlope = isLightTheme ? 0.450f : 0.340f;
                const auto solved = solve_linear_transfer_and_tint(
                    nomYInt, nomSlope, params.tintColor, effOpacity, false, isLightTheme,
                    params.minBackgroundY, params.maxBackgroundY);
                m_lastAppliedLinYIntercept = solved.yIntercept;
                m_lastAppliedLinSlope = solved.slope;

                if (m_blurEffectBrush) {
                    m_lastAppliedBlurStdDev = blurStdDev;
                    m_blurEffectBrush.Properties().InsertScalar(L"Blur.StandardDeviation", blurStdDev);
                    apply_linear_transfer_brush_props(
                        m_blurEffectBrush, solved.yIntercept, solved.slope, solved.tintWithAlpha);
                    m_backdropSprite.Brush(m_blurEffectBrush);
                    m_tintSprite.IsVisible(false);
                } else {
                    m_backdropSprite.Brush(fallbackInProcessBrush);
                    if (effOpacity > 0.001f) {
                        m_tintBrush.Color(solved.tintWithAlpha);
                        m_tintSprite.Size(fullSize);
                        m_tintSprite.IsVisible(true);
                    } else {
                        m_tintSprite.IsVisible(false);
                    }
                }
                m_backdropSprite.Opacity(1.0f);
                m_backdropSprite.Size(fullSize);
                m_backdropSprite.IsVisible(true);
            } else {
                // Liquid Glass T1 (live wallpaper optical fallback / preview): GaussianBlur -> LinearTransfer -> Composite(SOURCE_OVER, Tint)
                if (m_noiseSprite) m_noiseSprite.IsVisible(false);
                const float blurNorm = (params.blurDips > 0.001f)
                    ? std::clamp((params.blurDips - 1.2f) / 8.8f, 0.0f, 1.0f)
                    : 0.0f;
                const float blurFrost = (blurNorm > 0.0f) ? std::pow(blurNorm, 0.8f) : 0.0f;
                const float blurS = blurFrost * blurFrost * (3.0f - 2.0f * blurFrost);
                const float opFrost = std::clamp((effOpacity - 0.075f) / 0.305f, 0.0f, 1.0f);
                const float density = (params.blurDips > 0.001f) ? std::max(blurS, opFrost) : opFrost;

                const float rawBlurSrc = (params.blurDips > 0.001f) ? params.blurDips : (1.2f + 8.8f * density);
                const float blurStdDev = std::clamp(rawBlurSrc * 1.4f, 2.0f, 16.0f);
                const float nomYInt = isLightTheme
                    ? (0.440f + (0.560f - 0.440f) * density)
                    : (0.050f + (0.185f - 0.050f) * density);
                const float nomSlope = isLightTheme
                    ? (0.480f + (0.340f - 0.480f) * density)
                    : (0.320f + (0.210f - 0.320f) * density);
                const auto solved = solve_linear_transfer_and_tint(
                    nomYInt, nomSlope, params.tintColor, effOpacity, false, isLightTheme,
                    params.minBackgroundY, params.maxBackgroundY);
                m_lastAppliedLinYIntercept = solved.yIntercept;
                m_lastAppliedLinSlope = solved.slope;

                if (m_acrylicEffectBrush) {
                    m_lastAppliedBlurStdDev = blurStdDev;
                    m_acrylicEffectBrush.Properties().InsertScalar(L"Blur.StandardDeviation", blurStdDev);
                    apply_linear_transfer_brush_props(
                        m_acrylicEffectBrush, solved.yIntercept, solved.slope, solved.tintWithAlpha);
                    m_backdropSprite.Brush(m_acrylicEffectBrush);
                    m_tintSprite.IsVisible(false);
                } else {
                    m_backdropSprite.Brush(fallbackInProcessBrush);
                    if (effOpacity > 0.001f) {
                        m_tintBrush.Color(solved.tintWithAlpha);
                        m_tintSprite.Size(fullSize);
                        m_tintSprite.IsVisible(true);
                    } else {
                        m_tintSprite.IsVisible(false);
                    }
                }
                m_backdropSprite.Opacity(1.0f);
                m_backdropSprite.Size(fullSize);
                m_backdropSprite.IsVisible(true);
            }
        }

        // Keep the actual T1 effect brush selected by the material branch above.
        // Solid/Clear/tint-only and backdrop fallbacks intentionally stay null so
        // source handoff uses AtomicFallback instead of blending a hidden layer.
        m_lastInProcessBackdropBrush = nullptr;
        if (m_backdropSprite && m_backdropSprite.IsVisible()) {
            m_lastInProcessBackdropBrush = m_backdropSprite.Brush();
        }

        // Apply Ready-gated external visibility and arithmetic blend graph.
        if (blendActive && m_pendingTarget == T1SourceKind::External && !m_pendingExternalSurface) {
            source_switch_on_failed(m_sourceSwitch, m_sourceSwitch.transitionId);
            m_sourceSwitchActive = false;
            m_blendInProgress = false;
            m_blendBrush = nullptr;
            if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
            m_lastFallbackReason = T1SourceFallbackReason::ExternalSurfaceUnavailable;
            blendActive = false;
            if (m_activeSource == T1SourceKind::External) {
                showExternalSettled = true;
                showT1 = false;
            } else {
                showT1 = true;
                showExternalSettled = false;
            }
        }
        if (blendActive) {
            if (setup_blend_brush()) {
                m_lastBlendMode = T1SourceBlendMode::ArithmeticComposite;
                m_backdropSprite.Brush(m_blendBrush);
                m_backdropSprite.Opacity(1.0f);
                m_backdropSprite.Size(fullSize);
                m_backdropSprite.IsVisible(true);
                m_tintSprite.IsVisible(false);
                m_externalSprite.IsVisible(false);
            } else {
                // Graph unavailable: safe atomic replacement after Ready with recorded reason.
                m_lastBlendMode = T1SourceBlendMode::AtomicFallback;
                m_lastFallbackReason = T1SourceFallbackReason::EffectGraphUnavailable;
                const T1SourceKind target = m_pendingTarget;
                settle_source_switch(target);
                blendActive = false;
                if (m_activeSource == T1SourceKind::External) {
                    showExternalSettled = true;
                    showT1 = false;
                } else {
                    showT1 = true;
                    showExternalSettled = false;
                }
            }
        }
        if (isDisabled) {
            m_externalSprite.IsVisible(false);
        } else if (!blendActive && showExternalSettled) {
            m_externalSprite.Size(fullSize);
            m_externalSprite.IsVisible(true);
            m_backdropSprite.IsVisible(false);
            if (m_noiseSprite) m_noiseSprite.IsVisible(false);
            m_tintSprite.IsVisible(false);
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_innerShadowVisual) m_innerShadowVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
        } else if (!blendActive) {
            m_externalSprite.IsVisible(false);
        }

        // Geometric clip & vector AA rims/body/shadow: include all optical/tier state in dirty check
        // The settled external surface already carries the shader silhouette. A
        // second target clip would turn any sampled geometry mismatch into R ∩ C.
        // T1 and the Ready-gated blend keep the geometric clip.
        const bool hasClip = !isDisabled && geomParams.clipEnabled &&
            !geomParams.clipRects.empty() && !showExternalSettled;
        const bool needGeoOrDecor = hasClip || (!isDisabled && t1Prepared && !isClear && geomParams.isDocked);
        if (needGeoOrDecor) {
            const bool geoChanged =
                (hasClip && (!m_clipPathGeo || !m_clip || !squircle_rects_approx_equal(geomParams.clipRects, m_lastClipRects))) ||
                (m_lastClipEnabled != hasClip) ||
                (m_lastUseExternalSurface != (geomParams.useExternalSurface && geomParams.externalSurface != nullptr)) ||
                (m_lastMaterialKind != geomParams.materialKind) ||
                (m_lastIsDocked != geomParams.isDocked) ||
                std::fabs(m_lastGeoWidth - m_widthDips) > 0.5f ||
                std::fabs(m_lastGeoHeight - m_heightDips) > 0.5f ||
                std::fabs(geomParams.dpiScale - m_lastDpiScale) > 0.01f ||
                std::fabs(geomParams.fresnel - m_lastFresnel) > 0.02f ||
                std::fabs(geomParams.specularIntensity - m_lastBodySpecular) > 0.02f ||
                std::fabs(geomParams.tintOpacity - m_lastTintOpacity) > 0.01f ||
                std::fabs(geomParams.rimDarkening - m_lastRimDarkening) > 0.02f ||
                std::fabs(geomParams.blurDips - m_lastBlurDips) > 0.10f ||
                std::fabs(geomParams.luminosityOpacity - m_lastLumOpacity) > 0.01f ||
                std::fabs(geomParams.noiseOpacity - m_lastNoiseOpacity) > 0.005f ||
                std::fabs(geomParams.strokeOpacity - m_lastStrokeOpacity) > 0.01f ||
                (m_lastAppearanceFlags != geomParams.appearanceFlags) ||
                (m_lastHasResolvedAppearance != geomParams.hasResolvedAppearance) ||
                std::fabs(geomParams.minBackgroundY - m_lastMinBgY) > 0.002f ||
                std::fabs(geomParams.maxBackgroundY - m_lastMaxBgY) > 0.002f ||
                std::fabs(geomParams.lightDirX - m_lastBodyLightX) > 0.02f ||
                std::fabs(geomParams.lightDirY - m_lastBodyLightY) > 0.02f ||
                (m_lastTintColor.R != geomParams.tintColor.R ||
                 m_lastTintColor.G != geomParams.tintColor.G ||
                 m_lastTintColor.B != geomParams.tintColor.B) ||
                (m_lastStrokeColor.R != geomParams.strokeColor.R ||
                 m_lastStrokeColor.G != geomParams.strokeColor.G ||
                 m_lastStrokeColor.B != geomParams.strokeColor.B) ||
                !t1_local_shape_states_approx_equal(geomParams.localShapeStates, m_lastLocalShapeStates);
            if (geoChanged) {
                bool updatedInPlace = false;
                if (can_update_geometry_in_place(geomParams)) {
                    updatedInPlace = rebuild_geometry_and_rims(geomParams, true);
                }
                if (!updatedInPlace) {
                    rebuild_geometry_and_rims(geomParams, false);
                }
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
            const bool showOpticalBody = t1Prepared && !isDisabled && !isOpaqueFallback && isLiquid && hasClip;
            const bool showRim = t1Prepared && !isDisabled && !isClear && (hasClip || geomParams.isDocked);
            if (m_bodyVisual) {
                m_bodyVisual.Size(fullSize);
                m_bodyVisual.IsVisible(showOpticalBody);
            }
            if (m_innerShadowVisual) {
                m_innerShadowVisual.Size(fullSize);
                m_innerShadowVisual.IsVisible(showOpticalBody);
            }
            if (m_rimVisual) {
                m_rimVisual.Size(fullSize);
                m_rimVisual.IsVisible(showRim);
            }
            const bool showShadow = t1Prepared && !isDisabled && !isClear && hasClip && !geomParams.disableShadow && (m_dropShadow != nullptr);
            if (m_shadowSprite) m_shadowSprite.IsVisible(showShadow);
            m_lastShadowVisible = showShadow;
        } else {
            if (m_clipAttached) {
                m_glass.Clip(nullptr);
                m_clipAttached = false;
            }
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_innerShadowVisual) m_innerShadowVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
            m_lastShadowVisible = false;
            m_lastClipEnabled = false;
            m_lastUseExternalSurface = geomParams.useExternalSurface && (geomParams.externalSurface != nullptr);
        }

        // Layer weights: T1 own layers fade linearly during source blend; external-only hides them.
        const float wT1 = blendActive
            ? ((m_previousSource == T1SourceKind::InProcess ? m_blendOldWeight : 0.0f) +
               (m_pendingTarget == T1SourceKind::InProcess ? m_blendNewWeight : 0.0f))
            : (showT1 ? 1.0f : 0.0f);
        m_t1LayerWeight = std::clamp(wT1, 0.0f, 1.0f);
        if (isDisabled || (!showT1 && !blendActive)) {
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_innerShadowVisual) m_innerShadowVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
        }
        if (saverActive) {
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_innerShadowVisual) m_innerShadowVisual.IsVisible(false);
        }
        apply_layer_interaction_opacity();

        // Single glint ownership: WUC on active T1, shader on settled external, none during handoff.
        if (isDisabled || policySafeT1 || !motionEffectsAllowed) {
            m_glintOwner = T1GlintOwner::None;
        } else if (m_sourceSwitchActive) {
            m_glintOwner = T1GlintOwner::None;
        } else if (!blendActive && showExternalSettled) {
            m_glintOwner = T1GlintOwner::Shader;
        } else if (showT1 && params.hoverEligible && params.animationsEnabled && !isClear && !isSolid && !isMica) {
            m_glintOwner = T1GlintOwner::Wuc;
        } else {
            m_glintOwner = T1GlintOwner::None;
        }

        const bool effectiveHover = motionEffectsAllowed && params.animationsEnabled && params.hoverEligible &&
            !showExternalSettled && !blendActive && !isDisabled && !isOpaqueFallback &&
            !isClear && !isSolid && !isMica && !saverActive;
        if (!effectiveHover && m_isHovered) {
            set_hover_active(false, nullptr, 0.0f, params.animationsEnabled);
        }
        if (m_sourceSwitchActive && (m_isHovered || m_pressed)) {
            reset_interaction(false);
        }
    } catch (...) {
    }
}

void PersistentGlassVisualTree::advance_source_switch(uint64_t nowQpc) noexcept {
    if (!m_sourceSwitchActive) {
        return;
    }
    const uint64_t now = (nowQpc != 0u) ? nowQpc : m_sourceSwitch.readyQpc;
    if (m_sourceSwitch.phase == SourceSwitchPhase::Preparing) {
        const uint64_t timeoutTicks = motion_ms_to_qpc(kT1SourceSwitchTimeoutMs, tap_qpc_frequency());
        if (m_sourceSwitchBeginQpc != 0u && now >= m_sourceSwitchBeginQpc + timeoutTicks) {
            source_switch_on_failed(m_sourceSwitch, m_sourceSwitch.transitionId);
            m_sourceSwitchActive = false;
            m_blendInProgress = false;
            m_blendBrush = nullptr;
            m_lastFallbackReason = T1SourceFallbackReason::Timeout;
            if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
            m_pendingExternalSurface = nullptr;
            m_pendingExternalAbi = nullptr;
            if (m_activeSource == T1SourceKind::External) {
                if (m_activeExternalTransitionId != 0u) {
                    queue_pending_release(m_activeExternalTransitionId);
                    m_activeExternalTransitionId = 0u;
                }
                m_activeSource = T1SourceKind::InProcess;
                m_externalShown = false;
                m_activeExternalSurface = nullptr;
                m_activeExternalAbi = nullptr;
            }
        }
        return;
    }
    if (m_sourceSwitch.phase == SourceSwitchPhase::Ready ||
        m_sourceSwitch.phase == SourceSwitchPhase::Blending) {
        if (!m_animationsApplied) {
            // Reduced Motion / system animations off: commit the exact endpoint now.
            settle_source_switch(m_pendingTarget);
            return;
        }
        if (m_sourceSwitch.phase == SourceSwitchPhase::Ready && !m_blendFactory) {
            // No arithmetic graph available: atomic replacement after Ready with recorded reason.
            m_lastBlendMode = T1SourceBlendMode::AtomicFallback;
            m_lastFallbackReason = T1SourceFallbackReason::EffectGraphUnavailable;
            settle_source_switch(m_pendingTarget);
            return;
        }
        const SourceBlendSample sample = source_switch_sample(m_sourceSwitch, now, tap_qpc_frequency());
        m_blendProgress = sample.progress;
        m_blendOldWeight = sample.oldWeight;
        m_blendNewWeight = sample.newWeight;
        m_blendInProgress = sample.active;
        if (!sample.active || m_sourceSwitch.phase == SourceSwitchPhase::Settled) {
            settle_source_switch(m_pendingTarget);
        }
    }
}

void PersistentGlassVisualTree::settle_source_switch(T1SourceKind newKind) noexcept {
    const T1SourceKind oldKind = m_previousSource;
    if (oldKind == T1SourceKind::External && m_activeExternalTransitionId != 0u) {
        if (newKind != T1SourceKind::External ||
            m_activeExternalTransitionId != m_sourceSwitch.transitionId) {
            queue_pending_release(m_activeExternalTransitionId);
        }
    }
    if (newKind == T1SourceKind::External) {
        if (m_pendingExternalSurface) {
            m_activeExternalSurface = m_pendingExternalSurface;
            m_activeExternalAbi = m_pendingExternalAbi;
            m_externalBrush.Surface(m_activeExternalSurface);
            m_lastExternalSurfaceAbi = m_activeExternalAbi;
        }
        if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
        if (m_backdropSprite) m_backdropSprite.Brush(nullptr);
        m_activeExternalTransitionId = m_sourceSwitch.transitionId;
        m_externalShown = true;
    } else {
        m_externalShown = false;
        m_activeExternalTransitionId = 0u;
        m_activeExternalSurface = nullptr;
        m_activeExternalAbi = nullptr;
    }
    m_activeSource = newKind;
    m_sourceSwitchActive = false;
    m_blendInProgress = false;
    m_blendProgress = 1.0f;
    m_blendOldWeight = 0.0f;
    m_blendNewWeight = 1.0f;
    m_blendBrush = nullptr;
    if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
    m_pendingExternalSurface = nullptr;
    m_pendingExternalAbi = nullptr;
    if (m_sourceSwitch.phase != SourceSwitchPhase::Settled) {
        m_sourceSwitch.phase = SourceSwitchPhase::Settled;
    }
}

void PersistentGlassVisualTree::cancel_source_switch_for_policy(T1SourceFallbackReason reason) noexcept {
    if (m_sourceSwitchActive) {
        source_switch_on_failed(m_sourceSwitch, m_sourceSwitch.transitionId);
        m_sourceSwitchActive = false;
        m_blendInProgress = false;
        m_lastFallbackReason = reason;
    }
    m_blendBrush = nullptr;
    m_pendingExternalSurface = nullptr;
    m_pendingExternalAbi = nullptr;
    m_pendingExternalBrush.Surface(nullptr);
    if (m_activeSource == T1SourceKind::External) {
        if (m_activeExternalTransitionId != 0u) {
            queue_pending_release(m_activeExternalTransitionId);
            m_activeExternalTransitionId = 0u;
        }
        m_activeSource = T1SourceKind::InProcess;
        m_externalShown = false;
        m_activeExternalSurface = nullptr;
        m_activeExternalAbi = nullptr;
    }
    if (m_externalSprite) m_externalSprite.IsVisible(false);
    reset_interaction(false);
}

bool PersistentGlassVisualTree::setup_blend_brush() noexcept {
    if (!m_compositor || !m_blendFactory) {
        return false;
    }
    try {
        wuc::CompositionBrush oldBrush{ nullptr };
        wuc::CompositionBrush newBrush{ nullptr };
        auto inProcessBrush = [&]() -> wuc::CompositionBrush {
            if (!m_backdropSprite || !m_backdropSprite.IsVisible()) return nullptr;
            auto brush = m_backdropSprite.Brush();
            // Only an effect brush represents the prepared T1 backdrop. A raw
            // backdrop/tint fallback cannot participate in the arithmetic graph.
            if (!brush.try_as<wuc::CompositionEffectBrush>()) return nullptr;
            return brush;
        };
        if (m_previousSource == T1SourceKind::External) {
            oldBrush = m_externalBrush.as<wuc::CompositionBrush>();
        } else {
            oldBrush = inProcessBrush();
        }
        if (m_pendingTarget == T1SourceKind::External) {
            newBrush = m_pendingExternalBrush.as<wuc::CompositionBrush>();
        } else {
            newBrush = inProcessBrush();
        }
        if (!oldBrush || !newBrush) {
            m_lastBlendOldBrush = nullptr;
            m_lastBlendNewBrush = nullptr;
            return false;
        }
        m_lastBlendOldBrush = oldBrush;
        m_lastBlendNewBrush = newBrush;
        if (!m_blendBrush) {
            m_blendBrush = m_blendFactory.CreateBrush();
        }
        if (!m_blendBrush) {
            return false;
        }
        m_blendBrush.SetSourceParameter(L"New", newBrush);
        m_blendBrush.SetSourceParameter(L"Old", oldBrush);
        // D2D arithmetic composite: Output = C1*Source*Destination + C2*Source + C3*Destination + C4.
        // Source (index 0) is New with C2 = newWeight; Destination (index 1) is Old with C3 = oldWeight.
        m_blendBrush.Properties().InsertVector4(
            L"Blend.Coefficients",
            wfn::float4{ 0.0f, m_blendNewWeight, m_blendOldWeight, 0.0f });
        return true;
    } catch (...) {
        m_blendBrush = nullptr;
        return false;
    }
}

void PersistentGlassVisualTree::apply_layer_interaction_opacity() noexcept {
    try {
        const float bodyGain = m_localShapeStatesActive
            ? 1.0f
            : t1_hover_body_gain(m_hoverWeight, m_pressWeight);
        const float rimGain = m_localShapeStatesActive
            ? 1.0f
            : (1.0f + 0.25f * m_hoverWeight) * (1.0f - 0.20f * m_pressWeight);
        const float motionOp = std::clamp(m_lastMotionOpacity, 0.0f, 1.0f);
        if (m_bodyVisual) m_bodyVisual.Opacity(std::clamp(m_t1LayerWeight * bodyGain, 0.0f, 1.5f));
        if (m_innerShadowVisual) m_innerShadowVisual.Opacity(std::clamp(m_t1LayerWeight * bodyGain, 0.0f, 1.5f));
        if (m_rimVisual) m_rimVisual.Opacity(std::clamp(m_t1LayerWeight * rimGain * motionOp, 0.0f, 1.5f));
        if (m_shadowSprite) m_shadowSprite.Opacity(std::clamp(m_t1LayerWeight * motionOp, 0.0f, 1.0f));
        if (m_noiseSprite) {
            const float noiseOpacity = std::clamp(m_noiseLayerOpacity * m_t1LayerWeight, 0.0f, 0.10f);
            m_noiseSprite.Opacity(noiseOpacity);
            m_noiseSprite.IsVisible(noiseOpacity > 0.0005f);
        }
    } catch (...) {
    }
}

bool PersistentGlassVisualTree::begin_source_switch(
    uint32_t monitorKey,
    uint32_t epoch,
    uint32_t generation,
    uint64_t transitionId,
    uint64_t nowQpc,
    T1SourceKind target,
    uint32_t blendDurationMs) noexcept {
    if (monitorKey == 0u || epoch == 0u || generation == 0u || transitionId == 0u) {
        return false;
    }
    if (m_sourceSwitchActive) {
        // Retarget: roll back the in-flight switch to the previously visible source.
        if (m_pendingTarget == T1SourceKind::External &&
            (m_sourceSwitch.phase == SourceSwitchPhase::Ready ||
             m_sourceSwitch.phase == SourceSwitchPhase::Blending) &&
            m_sourceSwitch.transitionId != 0u) {
            queue_pending_release(m_sourceSwitch.transitionId);
        }
        m_sourceSwitchActive = false;
        m_blendInProgress = false;
        m_blendBrush = nullptr;
        if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
        m_pendingExternalSurface = nullptr;
        m_pendingExternalAbi = nullptr;
        m_activeSource = m_previousSource;
        m_externalShown = (m_previousSource == T1SourceKind::External);
    }
    if (!source_switch_begin(m_sourceSwitch, monitorKey, epoch, generation, transitionId, nowQpc, blendDurationMs)) {
        return false;
    }
    m_sourceSwitchActive = true;
    m_sourceSwitchBeginQpc = nowQpc;
    m_pendingTarget = target;
    m_previousSource = m_activeSource;
    m_lastBlendMode = T1SourceBlendMode::None;
    m_lastFallbackReason = T1SourceFallbackReason::None;
    m_blendProgress = 0.0f;
    m_blendOldWeight = 1.0f;
    m_blendNewWeight = 0.0f;
    m_blendInProgress = false;
    reset_interaction(false);
    m_glintOwner = T1GlintOwner::None;
    return true;
}

bool PersistentGlassVisualTree::notify_source_ready(
    uint32_t epoch,
    uint32_t generation,
    uint64_t transitionId,
    uint64_t nowQpc,
    bool firstFrameValid) noexcept {
    if (!m_sourceSwitchActive || m_sourceSwitch.phase != SourceSwitchPhase::Preparing) {
        ++m_rejectedReadyCount;
        return false;
    }
    const uint64_t timeoutTicks = motion_ms_to_qpc(kT1SourceSwitchTimeoutMs, tap_qpc_frequency());
    if (m_sourceSwitchBeginQpc != 0u && nowQpc >= m_sourceSwitchBeginQpc + timeoutTicks) {
        source_switch_on_failed(m_sourceSwitch, m_sourceSwitch.transitionId);
        m_sourceSwitchActive = false;
        m_blendInProgress = false;
        m_blendBrush = nullptr;
        if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
        m_lastFallbackReason = T1SourceFallbackReason::Timeout;
        m_pendingExternalSurface = nullptr;
        m_pendingExternalAbi = nullptr;
        ++m_rejectedReadyCount;
        return false;
    }
    if (!source_switch_on_ready(m_sourceSwitch, epoch, generation, transitionId, firstFrameValid,
            nowQpc, tap_qpc_frequency())) {
        ++m_rejectedReadyCount;
        return false;
    }
    m_lastNowQpc = nowQpc;
    m_blendProgress = 0.0f;
    m_blendOldWeight = 1.0f;
    m_blendNewWeight = 0.0f;
    m_blendInProgress = true;
    m_lastBlendMode = T1SourceBlendMode::None;
    return true;
}

bool PersistentGlassVisualTree::accept_external_generation(
    uint32_t epoch,
    uint32_t generation,
    uint64_t transitionId,
    const wuc::ICompositionSurface& surface,
    uint64_t nowQpc) noexcept {
    if (epoch == 0u || generation == 0u || transitionId == 0u || !surface ||
        m_sourceSwitchActive ||
        m_activeSource != T1SourceKind::External || !m_externalShown ||
        !m_activeExternalSurface || !m_activeExternalAbi ||
        winrt::get_abi(surface) != m_activeExternalAbi) {
        return false;
    }
    m_activeExternalTransitionId = transitionId;
    m_sourceSwitch = SourceSwitchState{};
    m_sourceSwitch.monitorKey = 0u;
    m_sourceSwitch.epoch = epoch;
    m_sourceSwitch.generation = generation;
    m_sourceSwitch.transitionId = transitionId;
    m_sourceSwitch.phase = SourceSwitchPhase::Settled;
    m_sourceSwitch.prepareStartQpc = nowQpc;
    m_sourceSwitch.readyQpc = nowQpc;
    m_lastNowQpc = nowQpc;
    m_lastFallbackReason = T1SourceFallbackReason::None;
    return true;
}

bool PersistentGlassVisualTree::notify_source_failed(uint64_t transitionId) noexcept {
    if (m_activeSource == T1SourceKind::External &&
        m_activeExternalTransitionId != 0u &&
        (transitionId == 0u || transitionId == m_activeExternalTransitionId)) {
        if (m_activeExternalTransitionId != 0u) {
            queue_pending_release(m_activeExternalTransitionId);
        }
        m_activeSource = T1SourceKind::InProcess;
        m_externalShown = false;
        m_activeExternalTransitionId = 0u;
        m_activeExternalSurface = nullptr;
        m_activeExternalAbi = nullptr;
        if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
        m_pendingExternalSurface = nullptr;
        m_pendingExternalAbi = nullptr;
        if (m_externalBrush) m_externalBrush.Surface(nullptr);
        m_lastExternalSurfaceAbi = nullptr;
        m_sourceSwitch.phase = SourceSwitchPhase::Failed;
        m_sourceSwitchActive = false;
        m_blendInProgress = false;
        m_blendBrush = nullptr;
        m_lastFallbackReason = T1SourceFallbackReason::Failed;
        if (m_externalSprite) m_externalSprite.IsVisible(false);
        if (m_backdropSprite) m_backdropSprite.Brush(nullptr);
        reset_interaction(false);
        return true;
    }
    if (!m_sourceSwitchActive) {
        return false;
    }
    if (!source_switch_on_failed(m_sourceSwitch, transitionId)) {
        return false;
    }
    m_sourceSwitchActive = false;
    m_blendInProgress = false;
    m_blendBrush = nullptr;
    if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
    m_lastFallbackReason = T1SourceFallbackReason::Failed;
    m_pendingExternalSurface = nullptr;
    m_pendingExternalAbi = nullptr;
    if (m_activeSource == T1SourceKind::InProcess) {
        m_externalShown = false;
    }
    return true;
}

bool PersistentGlassVisualTree::notify_device_lost(uint64_t transitionId) noexcept {
    (void)transitionId;
    bool changed = false;
    if (m_sourceSwitchActive) {
        source_switch_on_failed(m_sourceSwitch, m_sourceSwitch.transitionId);
        m_sourceSwitchActive = false;
        changed = true;
    }
    if (m_activeSource == T1SourceKind::External) {
        // A settled external source has no active switch object to fail. Leave a
        // tombstone so a later useExternalSurface=true cannot resurrect it without Ready.
        m_sourceSwitch.phase = SourceSwitchPhase::Failed;
        if (m_activeExternalTransitionId != 0u) {
            queue_pending_release(m_activeExternalTransitionId);
            m_activeExternalTransitionId = 0u;
        }
        m_activeSource = T1SourceKind::InProcess;
        m_externalShown = false;
        m_activeExternalSurface = nullptr;
        m_activeExternalAbi = nullptr;
        changed = true;
    }
    if (m_pendingExternalSurface || m_pendingExternalAbi) {
        if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
        m_pendingExternalSurface = nullptr;
        m_pendingExternalAbi = nullptr;
        changed = true;
    }
    m_blendInProgress = false;
    m_blendBrush = nullptr;
    m_lastFallbackReason = T1SourceFallbackReason::DeviceLost;
    m_glintOwner = T1GlintOwner::None;
    if (m_externalSprite) m_externalSprite.IsVisible(false);
    reset_interaction(false);
    return changed;
}

void PersistentGlassVisualTree::notify_surface_released(uint64_t transitionId) noexcept {
    if (transitionId == 0u) {
        return;
    }
    for (auto it = m_pendingReleaseTransitionIds.begin(); it != m_pendingReleaseTransitionIds.end(); ) {
        if (*it == transitionId) {
            it = m_pendingReleaseTransitionIds.erase(it);
        } else {
            ++it;
        }
    }
    if (m_sourceSwitchActive && m_sourceSwitch.transitionId == transitionId) {
        source_switch_on_failed(m_sourceSwitch, transitionId);
        m_sourceSwitchActive = false;
        m_blendInProgress = false;
        m_blendBrush = nullptr;
        m_lastFallbackReason = T1SourceFallbackReason::StaleReady;
        if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
        m_pendingExternalSurface = nullptr;
        m_pendingExternalAbi = nullptr;
    }
    // A Released for the visible surface is authoritative: it must never be
    // reused by a later tier change. Confirmation of an already queued release
    // only clears brush bindings because the tree has already left that source.
    if (m_activeSource == T1SourceKind::External &&
        m_activeExternalTransitionId == transitionId) {
        m_sourceSwitchActive = false;
        m_blendInProgress = false;
        m_blendBrush = nullptr;
        if (m_pendingExternalBrush) m_pendingExternalBrush.Surface(nullptr);
        m_pendingExternalSurface = nullptr;
        m_pendingExternalAbi = nullptr;
        m_activeSource = T1SourceKind::InProcess;
        m_externalShown = false;
        m_activeExternalTransitionId = 0u;
        m_activeExternalSurface = nullptr;
        m_activeExternalAbi = nullptr;
        m_lastFallbackReason = T1SourceFallbackReason::StaleReady;
        m_sourceSwitch.phase = SourceSwitchPhase::Failed;
        if (m_externalSprite) m_externalSprite.IsVisible(false);
        if (m_backdropSprite) m_backdropSprite.Brush(nullptr);
        if (m_externalBrush) m_externalBrush.Surface(nullptr);
        m_lastExternalSurfaceAbi = nullptr;
        reset_interaction(false);
        return;
    }
    // Closing a plan never destroys a different active surface identity.
    if (m_activeSource != T1SourceKind::External &&
        m_activeExternalTransitionId != transitionId &&
        m_externalBrush) {
        m_externalBrush.Surface(nullptr);
        m_activeExternalSurface = nullptr;
        m_activeExternalAbi = nullptr;
        m_lastExternalSurfaceAbi = nullptr;
    }
}

uint64_t PersistentGlassVisualTree::take_pending_release_transition_id() noexcept {
    if (m_pendingReleaseTransitionIds.empty()) {
        return 0u;
    }
    const uint64_t id = m_pendingReleaseTransitionIds.front();
    m_pendingReleaseTransitionIds.erase(m_pendingReleaseTransitionIds.begin());
    return id;
}

void PersistentGlassVisualTree::queue_pending_release(uint64_t transitionId) noexcept {
    if (transitionId == 0u) return;
    for (uint64_t existing : m_pendingReleaseTransitionIds) {
        if (existing == transitionId) return;
    }
    m_pendingReleaseTransitionIds.push_back(transitionId);
}

void PersistentGlassVisualTree::animate_highlight_opacity(
    float targetOpacity,
    uint32_t durationMs,
    bool animationsEnabled) noexcept {
    if (!m_highlightSprite) return;
    m_highlightOpacityTarget = std::clamp(targetOpacity, 0.0f, 1.0f);
    try {
        if (!animationsEnabled || !m_compositor) {
            m_highlightSprite.StopAnimation(L"Opacity");
            m_highlightSprite.Opacity(m_highlightOpacityTarget);
            return;
        }
        auto anim = m_compositor.CreateScalarKeyFrameAnimation();
        anim.Duration(std::chrono::milliseconds(durationMs));
        auto ease = m_compositor.CreateCubicBezierEasingFunction(
            wfn::float2{ 0.16f, 1.0f }, wfn::float2{ 0.30f, 1.0f });
        anim.InsertKeyFrame(1.0f, m_highlightOpacityTarget, ease);
        m_highlightSprite.StartAnimation(L"Opacity", anim);
    } catch (...) {
        try {
            m_highlightSprite.Opacity(m_highlightOpacityTarget);
        } catch (...) {
        }
    }
}

void PersistentGlassVisualTree::configure_highlight_radius(bool pressed) noexcept {
    m_highlightGlowRadiusDips = pressed ? kT1PressGlowRadiusDips : 0.0f;
    if (!m_highlightBrush) return;
    try {
        const float minDim = std::max(24.0f, m_highlightMinDimDips);
        const float rel = pressed
            ? std::clamp(kT1PressGlowRadiusDips / minDim, 0.05f, 1.0f)
            : 0.5f;
        m_highlightBrush.EllipseRadius(wfn::float2{ rel, rel });
    } catch (...) {
    }
}

void PersistentGlassVisualTree::apply_highlight_scale(
    float targetScale,
    uint32_t durationMs,
    bool animationsEnabled,
    bool spring,
    float dampingRatio) noexcept {
    if (!m_highlightSprite) return;
    m_highlightScale = targetScale;
    m_lastHighlightDurationMs = durationMs;
    m_lastHighlightSpring = spring;
    try {
        if (!animationsEnabled || !m_compositor) {
            m_highlightSprite.StopAnimation(L"Scale");
            m_highlightSprite.Scale(wfn::float3{ targetScale, targetScale, 1.0f });
            return;
        }
        if (spring) {
            auto anim = m_compositor.CreateSpringVector3Animation();
            anim.DampingRatio(std::clamp(dampingRatio, 0.1f, 1.0f));
            anim.Period(std::chrono::milliseconds(static_cast<int32_t>((std::max)(1u, durationMs))));
            anim.FinalValue(winrt::box_value(wfn::float3{ targetScale, targetScale, 1.0f })
                                .as<winrt::Windows::Foundation::IReference<wfn::float3>>());
            m_highlightSprite.StartAnimation(L"Scale", anim);
            return;
        }
        auto anim = m_compositor.CreateVector3KeyFrameAnimation();
        anim.Duration(std::chrono::milliseconds(durationMs));
        auto ease = m_compositor.CreateCubicBezierEasingFunction(
            wfn::float2{ 0.16f, 1.0f }, wfn::float2{ 0.30f, 1.0f });
        anim.InsertKeyFrame(1.0f, wfn::float3{ targetScale, targetScale, 1.0f }, ease);
        m_highlightSprite.StartAnimation(L"Scale", anim);
    } catch (...) {
        try {
            m_highlightSprite.Scale(wfn::float3{ targetScale, targetScale, 1.0f });
        } catch (...) {
        }
    }
}

void PersistentGlassVisualTree::apply_motion_visual(
    float offsetX,
    float offsetY,
    float scale,
    float opacity,
    bool animationsEnabled) noexcept {
    if (!m_glass) return;
    try {
        const float safeScale = std::clamp(scale, 0.5f, 1.5f);
        const float safeOpacity = std::clamp(opacity, 0.0f, 1.0f);
        const wfn::float3 center{ m_widthDips * 0.5f, m_heightDips * 0.5f, 0.0f };
        const wfn::float3 offset{ offsetX, offsetY, 0.0f };
        const wfn::float3 scaleVec{ safeScale, safeScale, 1.0f };
        // VD11: shadow, glass content and rim share one transform so the three layers stay
        // aligned on intermediate frames of offset/scale motion.
        auto applyLayer = [&](const winrt::Windows::UI::Composition::Visual& layer) {
            if (!layer) return;
            if (!animationsEnabled) {
                layer.StopAnimation(L"Offset");
                layer.StopAnimation(L"Scale");
                layer.StopAnimation(L"Opacity");
            }
            layer.CenterPoint(center);
            layer.Offset(offset);
            layer.Scale(scaleVec);
            layer.Opacity(safeOpacity);
        };
        applyLayer(m_glass);
        applyLayer(m_shadowSprite);
        applyLayer(m_rimVisual);
        m_lastMotionOffsetX = offsetX;
        m_lastMotionOffsetY = offsetY;
        m_lastMotionScale = safeScale;
        m_lastMotionOpacity = safeOpacity;
        ++m_motionApplyCount;
    } catch (...) {
    }
}

void PersistentGlassVisualTree::set_press_active(bool pressed, bool animationsEnabled) noexcept {
    if (!m_highlightSprite) return;
    if (m_systemEffectsBlocked) {
        m_pressed = false;
        m_pressWeight = 0.0f;
        m_reflectionGain = 1.0f;
        apply_layer_interaction_opacity();
        return;
    }
    const bool effectiveAnimations = animationsEnabled && !m_systemEffectsBlocked;
    if (pressed) {
        m_pressed = true;
        m_pressWeight = 1.0f;
        if (!m_isHovered) {
            apply_layer_interaction_opacity();
            return;
        }
        try {
            m_reflectionGain = kMotionPressReflectionGain;
            configure_highlight_radius(true);
            apply_highlight_scale(kMotionPressScale, kCalmPressDownDurationMs, effectiveAnimations, false, kCalmSpringDampingCritical);
            animate_highlight_opacity(
                t1_interaction_highlight_opacity(m_lastSpecular, m_hoverWeight, m_pressWeight),
                kCalmPressDownDurationMs,
                effectiveAnimations);
            apply_layer_interaction_opacity();
        } catch (...) {
        }
    } else {
        m_pressed = false;
        m_pressWeight = 0.0f;
        m_reflectionGain = 1.0f;
        if (!m_isHovered) {
            try {
                m_highlightSprite.StopAnimation(L"Scale");
                m_highlightSprite.Scale(wfn::float3{ 1.0f, 1.0f, 1.0f });
            } catch (...) {
            }
            m_highlightScale = 1.0f;
            m_highlightOpacityTarget = 0.0f;
            configure_highlight_radius(false);
            apply_layer_interaction_opacity();
            return;
        }
        try {
            configure_highlight_radius(false);
            apply_highlight_scale(kMotionHoverScaleTarget, kCalmPressUpDurationMs, effectiveAnimations, true, kCalmPressUpDamping);
            animate_highlight_opacity(
                t1_interaction_highlight_opacity(m_lastSpecular, m_hoverWeight, 0.0f),
                kCalmPressUpDurationMs,
                effectiveAnimations);
            apply_layer_interaction_opacity();
        } catch (...) {
        }
    }
}

void PersistentGlassVisualTree::reset_interaction(bool animationsEnabled) noexcept {
    (void)animationsEnabled;
    if (m_highlightSprite) {
        try {
            m_highlightSprite.StopAnimation(L"Offset");
            m_highlightSprite.StopAnimation(L"Scale");
            m_highlightSprite.StopAnimation(L"Opacity");
            m_highlightSprite.Opacity(0.0f);
            m_highlightSprite.Scale(wfn::float3{ 1.0f, 1.0f, 1.0f });
            m_highlightSprite.Offset(wfn::float3{ 0.0f, 0.0f, 0.0f });
            m_highlightSprite.IsVisible(false);
        } catch (...) {
        }
    }
    m_isHovered = false;
    m_pressed = false;
    m_hoverWeight = 0.0f;
    m_pressWeight = 0.0f;
    m_highlightScale = 1.0f;
    m_reflectionGain = 1.0f;
    m_hoverBaseOpacity = 0.0f;
    m_highlightOpacityTarget = 0.0f;
    configure_highlight_radius(false);
    apply_layer_interaction_opacity();
}

void PersistentGlassVisualTree::set_hover_active(
    bool hovered,
    const wuc::CompositionPropertySet& pointerProps,
    float specularIntensity,
    bool animationsEnabled) noexcept {
    if (!m_highlightSprite || !m_compositor) return;
    try {
        apply_implicit_animations(animationsEnabled && !m_localShapeStatesActive);
        const bool effectiveAnimations = animationsEnabled && !m_systemEffectsBlocked;
        const bool wucHoverAllowed = !m_sourceSwitchActive &&
            !(m_activeSource == T1SourceKind::External && m_externalShown);

        if (hovered && wucHoverAllowed && effectiveAnimations && pointerProps && specularIntensity > 0.01f) {
            const float minDim = std::max(24.0f, std::min(
                (m_widthDips > 1.0f) ? m_widthDips : 48.0f,
                (m_heightDips > 1.0f) ? m_heightDips : 48.0f));
            m_highlightMinDimDips = minDim;
            const float hlW = minDim * 2.0f;
            const float hlH = minDim * 2.0f;

            m_highlightSprite.Size(wfn::float2{ hlW, hlH });
            m_highlightSprite.IsVisible(true);
            m_lastSpecular = specularIntensity;
            m_hoverBaseOpacity = std::clamp(specularIntensity * 0.12f, 0.02f, kT1HoverMaxOpacity);
            m_hoverWeight = 1.0f;
            const float targetOpacity = t1_interaction_highlight_opacity(
                specularIntensity, m_hoverWeight, m_pressWeight);
            m_highlightOpacityTarget = targetOpacity;
            // Base value stays at the target so synchronous Opacity() reads > 0,
            // while the explicit 165 ms calm fade-in animates the DWM visual.
            m_highlightSprite.Opacity(targetOpacity);
            if (effectiveAnimations) {
                try {
                    auto fadeIn = m_compositor.CreateScalarKeyFrameAnimation();
                    fadeIn.Duration(std::chrono::milliseconds(static_cast<int32_t>(kCalmHoverDurationMs)));
                    auto ease = m_compositor.CreateCubicBezierEasingFunction(
                        wfn::float2{ 0.16f, 1.0f }, wfn::float2{ 0.30f, 1.0f });
                    fadeIn.InsertKeyFrame(0.0f, 0.0f);
                    fadeIn.InsertKeyFrame(1.0f, targetOpacity, ease);
                    m_highlightSprite.StartAnimation(L"Opacity", fadeIn);
                } catch (...) {
                }
            }

            if (!m_hoverOffsetExpr) {
                m_hoverOffsetExpr = m_compositor.CreateExpressionAnimation(
                    L"Vector3(pointer.Position.X - halfW, pointer.Position.Y - halfH, 0.0)");
            }
            m_hoverOffsetExpr.SetReferenceParameter(L"pointer", pointerProps);
            m_hoverOffsetExpr.SetScalarParameter(L"halfW", hlW * 0.5f);
            m_hoverOffsetExpr.SetScalarParameter(L"halfH", hlH * 0.5f);
            m_highlightSprite.StartAnimation(L"Offset", m_hoverOffsetExpr);
            configure_highlight_radius(m_pressed);
            if (m_pressed) {
                m_pressWeight = 1.0f;
                m_reflectionGain = kMotionPressReflectionGain;
                apply_highlight_scale(kMotionPressScale, kCalmPressDownDurationMs, effectiveAnimations, false, kCalmSpringDampingCritical);
            } else {
                m_pressWeight = 0.0f;
                m_reflectionGain = 1.0f;
                apply_highlight_scale(kMotionHoverScaleTarget, kCalmHoverDurationMs, effectiveAnimations, true, kCalmHoverDamping);
            }
            m_isHovered = true;
            apply_layer_interaction_opacity();
        } else {
            const bool animateExit = hovered == false && effectiveAnimations && m_isHovered && wucHoverAllowed;
            if (animateExit) {
                m_isHovered = false;
                m_pressed = false;
                m_hoverWeight = 0.0f;
                m_pressWeight = 0.0f;
                m_reflectionGain = 1.0f;
                configure_highlight_radius(false);
                apply_highlight_scale(1.0f, kT1HoverExitDurationMs, true, false);
                animate_highlight_opacity(0.0f, kT1HoverExitDurationMs, true);
                apply_layer_interaction_opacity();
            } else {
                m_highlightSprite.StopAnimation(L"Offset");
                m_highlightSprite.StopAnimation(L"Scale");
                m_highlightSprite.StopAnimation(L"Opacity");
                m_highlightSprite.Opacity(0.0f);
                m_highlightSprite.Scale(wfn::float3{ 1.0f, 1.0f, 1.0f });
                m_highlightSprite.Offset(wfn::float3{ 0.0f, 0.0f, 0.0f });
                m_highlightSprite.IsVisible(false);
                m_isHovered = false;
                m_pressed = false;
                m_hoverWeight = 0.0f;
                m_pressWeight = 0.0f;
                m_highlightScale = 1.0f;
                m_reflectionGain = 1.0f;
                m_hoverBaseOpacity = 0.0f;
                m_highlightOpacityTarget = 0.0f;
                configure_highlight_radius(false);
                apply_layer_interaction_opacity();
            }
        }
    } catch (...) {
        m_isHovered = false;
        m_pressed = false;
        m_hoverWeight = 0.0f;
        m_pressWeight = 0.0f;
        m_highlightScale = 1.0f;
        m_reflectionGain = 1.0f;
        m_highlightOpacityTarget = 0.0f;
        apply_layer_interaction_opacity();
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
        if (m_content) {
            m_content.StopAnimation(L"Opacity");
            m_content.Children().RemoveAll();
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
        if (m_innerShadowVisual) {
            m_innerShadowVisual.Shapes().Clear();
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
    m_content = nullptr;
    m_maskShapeCache.clear();
    m_bodyShapeCache.clear();
    m_innerShapeCache.clear();
    m_rimShapeCache.clear();
    m_geoPoolsBuilt = false;
    m_lastMotionOffsetX = 0.0f;
    m_lastMotionOffsetY = 0.0f;
    m_lastMotionScale = 1.0f;
    m_lastMotionOpacity = 1.0f;
    m_isHovered = false;
    m_pressed = false;
    m_systemEffectsBlocked = false;
    m_hoverBaseOpacity = 0.0f;
    m_highlightScale = 1.0f;
    m_reflectionGain = 1.0f;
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
    m_lastLumOpacity = -1.0f;
    m_lastNoiseOpacity = -1.0f;
    m_lastStrokeOpacity = -1.0f;
    m_lastAppearanceFlags = 0u;
    m_lastHasResolvedAppearance = false;
    m_lastMinBgY = 0.0f;
    m_lastMaxBgY = 1.0f;
    m_lastTintColor = winrt::Windows::UI::Color{ 0, 0, 0, 0 };
    m_lastStrokeColor = winrt::Windows::UI::Color{ 0, 255, 255, 255 };
    m_noiseSprite = nullptr;
    m_noiseBrush = nullptr;
    m_sharedNoiseHandle.reset();
    m_tintSprite = nullptr;
    m_tintBrush = nullptr;
    m_backdropSprite = nullptr;
    m_micaEffectBrush = nullptr;
    m_micaEffectFactory = nullptr;
    m_acrylicEffectBrush = nullptr;
    m_acrylicEffectFactory = nullptr;
    m_blurEffectBrush = nullptr;
    m_blurEffectFactory = nullptr;
    m_backdropBrush = nullptr;
    m_hostBackdropBrush = nullptr;
    m_blurredWallpaperBrush = nullptr;
    m_micaBrushAttempted = false;
    m_nativeMicaActive = false;
    m_lastAppliedBlurStdDev = 0.0f;
    m_lastAppliedLinYIntercept = 0.0f;
    m_lastAppliedLinSlope = 1.0f;
    m_noiseCreationCount = 0;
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

    m_innerShadowVisual = nullptr;
    m_blendFactory = nullptr;
    m_blendBrush = nullptr;
    m_pendingExternalBrush = nullptr;
    m_pendingExternalSurface = nullptr;
    m_activeExternalSurface = nullptr;
    m_pendingExternalAbi = nullptr;
    m_activeExternalAbi = nullptr;
    m_sourceSwitch = SourceSwitchState{};
    m_sourceSwitchBeginQpc = 0u;
    m_lastNowQpc = 0u;
    m_pendingReleaseTransitionIds.clear();
    m_activeExternalTransitionId = 0u;
    m_rejectedReadyCount = 0u;
    m_sourceSwitchActive = false;
    m_activeSource = T1SourceKind::InProcess;
    m_pendingTarget = T1SourceKind::InProcess;
    m_previousSource = T1SourceKind::InProcess;
    m_lastBlendMode = T1SourceBlendMode::None;
    m_lastFallbackReason = T1SourceFallbackReason::None;
    m_glintOwner = T1GlintOwner::None;
    m_blendProgress = 0.0f;
    m_blendOldWeight = 1.0f;
    m_blendNewWeight = 0.0f;
    m_t1LayerWeight = 1.0f;
    m_blendInProgress = false;
    m_externalShown = false;
    m_hoverWeight = 0.0f;
    m_pressWeight = 0.0f;
    m_lastSpecular = 0.5f;
    m_highlightOpacityTarget = 0.0f;
    m_highlightGlowRadiusDips = 0.0f;
    m_highlightMinDimDips = 24.0f;
    m_lastHighlightDurationMs = 0u;
    m_lastHighlightSpring = false;
    m_lastLightX = 0.52f;
    m_lastLightY = 0.85f;
    m_lastRimStrokeDips = 1.0f;
    m_lastLocalShapeStates.clear();
    m_localShapeStatesActive = false;
}

} // namespace roundly::tap
