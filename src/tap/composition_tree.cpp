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
        minBound = isLight ? 0.195f : 0.0f;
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
        contentChildren.InsertAtTop(m_highlightSprite);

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
        if (clipPathChanged && params.motionClipTransition && clipMotionAllowed && m_content) {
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

    // 2b. Per-island subtle optical depth, top specular cap & opposite-side caustic (ONLY for Liquid Glass T1 inside clip)
    if (m_bodyVisual) {
        m_bodyVisual.Size(fullSize);
        auto bodyShapes = m_bodyVisual.Shapes();
        bodyShapes.Clear();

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

            for (const auto& r : params.clipRects) {
                auto shapePath = wuc::CompositionPath(make_squircle_geometry_source({ r }));
                auto bodyGeo = m_compositor.CreatePathGeometry(shapePath);
                auto capGeo = m_compositor.CreatePathGeometry(shapePath);

                const float minDim = std::min(r.w, r.h);
                const float maxDim = std::max(r.w, r.h);
                const bool isCircle = (std::fabs(r.w - r.h) <= 1.5f) && (r.cornerRadius >= minDim * 0.45f);
                const bool isElongated = !isCircle && (maxDim > minDim * 1.45f);
                auto volShape = m_compositor.CreateSpriteShape(bodyGeo);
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
                bodyShapes.Append(volShape);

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

                    auto capPriShape = m_compositor.CreateSpriteShape(capGeo);
                    auto capPriBrush = m_compositor.CreateRadialGradientBrush();
                    capPriBrush.MappingMode(wuc::CompositionMappingMode::Absolute);
                    capPriBrush.EllipseCenter(wfn::float2{ priCx - dx * endInset * 0.40f, priCy - dy * endInset * 0.40f });
                    capPriBrush.EllipseRadius(priRadius);
                    capPriBrush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    capPriBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ capHiAlpha, 248, 252, 255 }));
                    capPriBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.40f, winrt::Windows::UI::Color{ capMidAlpha, 230, 240, 252 }));
                    capPriBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    capPriShape.FillBrush(capPriBrush);
                    bodyShapes.Append(capPriShape);

                    auto secCapGeo = m_compositor.CreatePathGeometry(shapePath);
                    auto capSecShape = m_compositor.CreateSpriteShape(secCapGeo);
                    auto capSecBrush = m_compositor.CreateRadialGradientBrush();
                    capSecBrush.MappingMode(wuc::CompositionMappingMode::Absolute);
                    capSecBrush.EllipseCenter(wfn::float2{ secCx + dx * endInset * 0.40f, secCy + dy * endInset * 0.40f });
                    capSecBrush.EllipseRadius(secRadius);
                    capSecBrush.ExtendMode(wuc::CompositionGradientExtendMode::Clamp);
                    capSecBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.00f, winrt::Windows::UI::Color{ capSecAlphaRect, 236, 244, 255 }));
                    capSecBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(0.45f, winrt::Windows::UI::Color{ static_cast<uint8_t>(capSecAlphaRect / 3), 232, 242, 255 }));
                    capSecBrush.ColorStops().Append(m_compositor.CreateColorGradientStop(1.00f, winrt::Windows::UI::Color{ 0, 255, 255, 255 }));
                    capSecShape.FillBrush(capSecBrush);
                    bodyShapes.Append(capSecShape);
                } else {
                    const uint8_t capSecAlpha = isCircle ? capSecAlphaCircle : capSecAlphaRect;
                    auto capShape = m_compositor.CreateSpriteShape(capGeo);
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
                    bodyShapes.Append(capShape);
                }
            }
        }
        m_lastBodySpecular = params.specularIntensity;
        m_lastBodyLightX = params.lightDirX;
        m_lastBodyLightY = params.lightDirY;
    }

    // 3. Rebuild unified 1-physical-px rims / elevation borders
    if (m_rimVisual) {
        m_rimVisual.Size(fullSize);
        auto shapes = m_rimVisual.Shapes();
        shapes.Clear();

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
                        for (const auto& r : params.clipRects) {
                            auto rGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
                            auto rShape = m_compositor.CreateSpriteShape(rGeo);
                            rShape.StrokeBrush(strokeBrush);
                            rShape.StrokeThickness(px1);
                            rShape.IsStrokeNonScaling(true);
                            rShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                            shapes.Append(rShape);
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
                            auto oGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ outerRects[i] })));
                            auto oShape = m_compositor.CreateSpriteShape(oGeo);
                            oShape.StrokeBrush(m_outerFrameBrush);
                            oShape.StrokeThickness(px1);
                            oShape.IsStrokeNonScaling(true);
                            oShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                            shapes.Append(oShape);
                        }

                        if (hiAlpha > 0) {
                            if (isElongated) {
                                // Faint perimeter baseline + local per-endcap radial specular rims (no flat straight stretch)
                                auto baseGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
                                auto baseShape = m_compositor.CreateSpriteShape(baseGeo);
                                baseShape.StrokeBrush(m_compositor.CreateColorBrush(winrt::Windows::UI::Color{ loAlpha, 224, 236, 255 }));
                                baseShape.StrokeThickness(px1);
                                baseShape.IsStrokeNonScaling(true);
                                baseShape.StrokeLineJoin(wuc::CompositionStrokeLineJoin::Round);
                                shapes.Append(baseShape);

                                const float endRimRad = std::min(maxDim * 0.40f, minDim * 1.35f);

                                auto priGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
                                auto priShape = m_compositor.CreateSpriteShape(priGeo);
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
                                shapes.Append(priShape);

                                auto secGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
                                auto secShape = m_compositor.CreateSpriteShape(secGeo);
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
                                shapes.Append(secShape);
                            } else {
                                auto rGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source({ r })));
                                auto rShape = m_compositor.CreateSpriteShape(rGeo);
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
                                shapes.Append(rShape);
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
                                auto innerGeo = m_compositor.CreatePathGeometry(wuc::CompositionPath(make_squircle_geometry_source(innerRects)));
                                auto innerShape = m_compositor.CreateSpriteShape(innerGeo);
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
                                shapes.Append(innerShape);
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
                    auto lg = m_compositor.CreateLineGeometry();
                    lg.Start(p0);
                    lg.End(p1);
                    auto sp = m_compositor.CreateSpriteShape(lg);
                    sp.StrokeBrush(m_compositor.CreateColorBrush(dockedCol));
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
    m_lastLumOpacity = params.luminosityOpacity;
    m_lastNoiseOpacity = params.noiseOpacity;
    m_lastStrokeOpacity = params.strokeOpacity;
    m_lastAppearanceFlags = params.appearanceFlags;
    m_lastHasResolvedAppearance = params.hasResolvedAppearance;
    m_lastMinBgY = params.minBackgroundY;
    m_lastMaxBgY = params.maxBackgroundY;
    m_lastTintColor = params.tintColor;
    m_lastStrokeColor = params.strokeColor;
    ++m_clipUpdateCount;
}

void PersistentGlassVisualTree::update(const VisualUpdateParams& params) noexcept {
    if (!m_root || !m_compositor || !m_glass) return;
    try {
        m_widthDips = std::max(0.0f, params.widthDips);
        m_heightDips = std::max(0.0f, params.heightDips);
        const wfn::float2 fullSize{ m_widthDips, m_heightDips };

        apply_implicit_animations(params.animationsEnabled);

        // Stream D: reduced motion, High Contrast or Battery Saver immediately cancel all decorative effects.
        const bool saverActive = ((params.appearanceFlags & kAppearanceSaver) != 0u);
        const bool highContrastActive = ((params.appearanceFlags & kAppearanceHighContrast) != 0u);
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

        m_root.Size(fullSize);
        m_glass.Size(fullSize);
        if (m_shadowSprite) m_shadowSprite.Size(fullSize);

        {
            if (!motionEffectsAllowed) {
                // VD08: forbidden motion always resets own-layer motion to neutral values.
                apply_motion_visual(0.0f, 0.0f, 1.0f, 1.0f, false);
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

        const bool usingExternal = params.useExternalSurface && (params.externalSurface != nullptr);
        const bool isDisabled = ((params.appearanceFlags & kAppearanceDisabled) != 0u);
        const bool isOpaqueFallback = ((params.appearanceFlags & (kAppearanceHighContrast | kAppearanceTransparencyOff)) != 0u);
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

        // External surface layer (T2 / T3) vs T1 persistent graphs
        if (isDisabled) {
            m_externalSprite.IsVisible(false);
            m_backdropSprite.IsVisible(false);
            if (m_noiseSprite) m_noiseSprite.IsVisible(false);
            m_tintSprite.IsVisible(false);
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
        } else if (usingExternal) {
            void* surfAbi = winrt::get_abi(params.externalSurface);
            if (surfAbi != m_lastExternalSurfaceAbi) {
                m_externalBrush.Surface(params.externalSurface);
                m_lastExternalSurfaceAbi = surfAbi;
            }
            m_externalSprite.Size(fullSize);
            m_externalSprite.IsVisible(true);

            // NEVER draw T1 backdrop, noise, tint, body, rim, or shadow on top of active external T2 surface
            m_backdropSprite.IsVisible(false);
            if (m_noiseSprite) m_noiseSprite.IsVisible(false);
            m_tintSprite.IsVisible(false);
            if (m_bodyVisual) m_bodyVisual.IsVisible(false);
            if (m_rimVisual) m_rimVisual.IsVisible(false);
            if (m_shadowSprite) m_shadowSprite.IsVisible(false);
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

        // Geometric clip & vector AA rims/body/shadow: include all optical/tier state in dirty check
        const bool hasClip = !isDisabled && params.clipEnabled && !params.clipRects.empty();
        const bool needGeoOrDecor = hasClip || (!isDisabled && !usingExternal && !isClear && params.isDocked);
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
                std::fabs(params.luminosityOpacity - m_lastLumOpacity) > 0.01f ||
                std::fabs(params.noiseOpacity - m_lastNoiseOpacity) > 0.005f ||
                std::fabs(params.strokeOpacity - m_lastStrokeOpacity) > 0.01f ||
                (m_lastAppearanceFlags != params.appearanceFlags) ||
                (m_lastHasResolvedAppearance != params.hasResolvedAppearance) ||
                std::fabs(params.minBackgroundY - m_lastMinBgY) > 0.002f ||
                std::fabs(params.maxBackgroundY - m_lastMaxBgY) > 0.002f ||
                std::fabs(params.lightDirX - m_lastBodyLightX) > 0.02f ||
                std::fabs(params.lightDirY - m_lastBodyLightY) > 0.02f ||
                (m_lastTintColor.R != params.tintColor.R ||
                 m_lastTintColor.G != params.tintColor.G ||
                 m_lastTintColor.B != params.tintColor.B) ||
                (m_lastStrokeColor.R != params.strokeColor.R ||
                 m_lastStrokeColor.G != params.strokeColor.G ||
                 m_lastStrokeColor.B != params.strokeColor.B);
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
            const bool showOpticalBody = !usingExternal && !isDisabled && !isOpaqueFallback && isLiquid && hasClip;
            const bool showRim = !usingExternal && !isDisabled && !isClear && (hasClip || params.isDocked);
            if (m_bodyVisual) {
                m_bodyVisual.Size(fullSize);
                m_bodyVisual.IsVisible(showOpticalBody);
            }
            if (m_rimVisual) {
                m_rimVisual.Size(fullSize);
                m_rimVisual.IsVisible(showRim);
            }
            const bool showShadow = !usingExternal && !isDisabled && !isClear && hasClip && !params.disableShadow && (m_dropShadow != nullptr);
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

        const bool effectiveHover = params.animationsEnabled && params.hoverEligible && !usingExternal && !isDisabled && !isOpaqueFallback &&
            !isClear && !isSolid && !isMica;
        if (!effectiveHover && m_isHovered) {
            set_hover_active(false, nullptr, 0.0f, params.animationsEnabled);
        }
    } catch (...) {
    }
}

void PersistentGlassVisualTree::apply_highlight_scale(
    float targetScale,
    uint32_t durationMs,
    bool animationsEnabled,
    bool spring) noexcept {
    if (!m_highlightSprite) return;
    m_highlightScale = targetScale;
    try {
        if (!animationsEnabled || !m_compositor) {
            m_highlightSprite.StopAnimation(L"Scale");
            m_highlightSprite.Scale(wfn::float3{ targetScale, targetScale, 1.0f });
            return;
        }
        if (spring) {
            auto anim = m_compositor.CreateSpringVector3Animation();
            const MotionHoverSpring p = motion_hover_spring_clamped(MotionHoverSpring{});
            anim.DampingRatio(p.dampingRatio);
            anim.Period(std::chrono::milliseconds(static_cast<int32_t>(std::lround(p.periodMs))));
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
        m_reflectionGain = 1.0f;
        return;
    }
    m_pressed = pressed;
    if (!m_isHovered) {
        if (!pressed) {
            m_reflectionGain = 1.0f;
            m_highlightScale = 1.0f;
        }
        return;
    }
    try {
        if (pressed) {
            m_reflectionGain = kMotionPressReflectionGain;
            apply_highlight_scale(kMotionPressScale, kMotionPressDurationMs, animationsEnabled, false);
            const float targetOpacity = m_hoverBaseOpacity * kMotionPressReflectionGain;
            if (animationsEnabled && m_compositor) {
                auto anim = m_compositor.CreateScalarKeyFrameAnimation();
                anim.Duration(std::chrono::milliseconds(kMotionPressDurationMs));
                auto ease = m_compositor.CreateCubicBezierEasingFunction(
                    wfn::float2{ 0.16f, 1.0f }, wfn::float2{ 0.30f, 1.0f });
                anim.InsertKeyFrame(1.0f, targetOpacity, ease);
                m_highlightSprite.StartAnimation(L"Opacity", anim);
            } else {
                m_highlightSprite.StopAnimation(L"Opacity");
                m_highlightSprite.Opacity(targetOpacity);
            }
        } else {
            m_reflectionGain = 1.0f;
            apply_highlight_scale(kMotionHoverScaleTarget, kMotionHoverExitDefaultMs, animationsEnabled, true);
            if (animationsEnabled && m_compositor) {
                auto anim = m_compositor.CreateScalarKeyFrameAnimation();
                anim.Duration(std::chrono::milliseconds(motion_hover_exit_duration_ms(kMotionHoverExitDefaultMs)));
                auto ease = m_compositor.CreateCubicBezierEasingFunction(
                    wfn::float2{ 0.16f, 1.0f }, wfn::float2{ 0.30f, 1.0f });
                anim.InsertKeyFrame(1.0f, m_hoverBaseOpacity, ease);
                m_highlightSprite.StartAnimation(L"Opacity", anim);
            } else {
                m_highlightSprite.StopAnimation(L"Opacity");
                m_highlightSprite.Opacity(m_hoverBaseOpacity);
            }
        }
    } catch (...) {
    }
}

void PersistentGlassVisualTree::reset_interaction(bool animationsEnabled) noexcept {
    if (!m_highlightSprite) {
        m_isHovered = false;
        m_pressed = false;
        m_highlightScale = 1.0f;
        m_reflectionGain = 1.0f;
        return;
    }
    try {
        m_highlightSprite.StopAnimation(L"Offset");
        m_highlightSprite.StopAnimation(L"Scale");
        m_highlightSprite.StopAnimation(L"Opacity");
        m_highlightSprite.Opacity(0.0f);
        m_highlightSprite.Scale(wfn::float3{ 1.0f, 1.0f, 1.0f });
        if (!animationsEnabled) {
            m_highlightSprite.IsVisible(false);
        }
    } catch (...) {
    }
    m_isHovered = false;
    m_pressed = false;
    m_highlightScale = 1.0f;
    m_reflectionGain = 1.0f;
    m_hoverBaseOpacity = 0.0f;
}

void PersistentGlassVisualTree::set_hover_active(
    bool hovered,
    const wuc::CompositionPropertySet& pointerProps,
    float specularIntensity,
    bool animationsEnabled) noexcept {
    if (!m_highlightSprite || !m_compositor) return;
    try {
        apply_implicit_animations(animationsEnabled);
        const bool effectiveAnimations = animationsEnabled && !m_systemEffectsBlocked;

        if (hovered && effectiveAnimations && pointerProps && specularIntensity > 0.01f) {
            const float minDim = std::max(24.0f, std::min(
                (m_widthDips > 1.0f) ? m_widthDips : 48.0f,
                (m_heightDips > 1.0f) ? m_heightDips : 48.0f));
            const float hlW = minDim * 2.0f;
            const float hlH = minDim * 2.0f;

            m_highlightSprite.Size(wfn::float2{ hlW, hlH });
            m_highlightSprite.IsVisible(true);
            m_hoverBaseOpacity = std::clamp(specularIntensity * 0.12f, 0.02f, kT1HoverMaxOpacity);
            m_highlightSprite.Opacity(m_hoverBaseOpacity);

            if (!m_hoverOffsetExpr) {
                m_hoverOffsetExpr = m_compositor.CreateExpressionAnimation(
                    L"Vector3(pointer.Position.X - halfW, pointer.Position.Y - halfH, 0.0)");
            }
            m_hoverOffsetExpr.SetReferenceParameter(L"pointer", pointerProps);
            m_hoverOffsetExpr.SetScalarParameter(L"halfW", hlW * 0.5f);
            m_hoverOffsetExpr.SetScalarParameter(L"halfH", hlH * 0.5f);
            m_highlightSprite.StartAnimation(L"Offset", m_hoverOffsetExpr);
            if (m_pressed) {
                m_reflectionGain = kMotionPressReflectionGain;
                m_highlightSprite.Opacity(m_hoverBaseOpacity * kMotionPressReflectionGain);
                apply_highlight_scale(kMotionPressScale, kMotionPressDurationMs, effectiveAnimations, false);
            } else {
                m_reflectionGain = 1.0f;
                apply_highlight_scale(kMotionHoverScaleTarget, 200u, effectiveAnimations, true);
            }
            m_isHovered = true;
        } else {
            m_highlightSprite.StopAnimation(L"Offset");
            m_highlightSprite.StopAnimation(L"Scale");
            m_highlightSprite.Opacity(0.0f);
            m_highlightSprite.Scale(wfn::float3{ 1.0f, 1.0f, 1.0f });
            if (!animationsEnabled) {
                m_highlightSprite.IsVisible(false);
            }
            m_isHovered = false;
            m_pressed = false;
            m_highlightScale = 1.0f;
            m_reflectionGain = 1.0f;
            m_hoverBaseOpacity = 0.0f;
        }
    } catch (...) {
        m_isHovered = false;
        m_pressed = false;
        m_highlightScale = 1.0f;
        m_reflectionGain = 1.0f;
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
}

} // namespace roundly::tap
