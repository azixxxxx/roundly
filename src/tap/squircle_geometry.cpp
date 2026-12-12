#include "squircle_geometry.h"

#include <algorithm>
#include <cmath>

namespace roundly::tap {

namespace {

constexpr double kHalfPi = 1.57079632679489661923;
constexpr int kStepsPerCorner = 24;

void append_squircle_figure(ID2D1GeometrySink* sink, const SquircleRect& rect) {
    if (!sink || rect.w <= 0.0f || rect.h <= 0.0f) return;

    const float x = rect.x;
    const float y = rect.y;
    const float w = rect.w;
    const float h = rect.h;
    const float r = std::clamp(rect.cornerRadius, 0.0f, std::min(w, h) * 0.5f);

    if (r <= 0.01f) {
        sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(x + w, y));
        sink->AddLine(D2D1::Point2F(x + w, y + h));
        sink->AddLine(D2D1::Point2F(x, y + h));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        return;
    }

    // Exact analytical circular/stadium arcs when exponent == 2 (Circles, Capsules, ChromeOS Pill)
    if (rect.squircleExp <= 2.01f) {
        sink->BeginFigure(D2D1::Point2F(x + r, y), D2D1_FIGURE_BEGIN_FILLED);
        if (w - 2.0f * r > 0.01f) {
            sink->AddLine(D2D1::Point2F(x + w - r, y));
        }
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x + w, y + r),
            D2D1::SizeF(r, r),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
        if (h - 2.0f * r > 0.01f) {
            sink->AddLine(D2D1::Point2F(x + w, y + h - r));
        }
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x + w - r, y + h),
            D2D1::SizeF(r, r),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
        if (w - 2.0f * r > 0.01f) {
            sink->AddLine(D2D1::Point2F(x + r, y + h));
        }
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x, y + h - r),
            D2D1::SizeF(r, r),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
        if (h - 2.0f * r > 0.01f) {
            sink->AddLine(D2D1::Point2F(x, y + r));
        }
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(x + r, y),
            D2D1::SizeF(r, r),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        return;
    }

    const double n = static_cast<double>(std::clamp(rect.squircleExp, 2.0f, 16.0f));
    const double p = 2.0 / n;

    auto pow_clamped = [p](double v) -> float {
        return static_cast<float>(std::pow(std::clamp(v, 0.0, 1.0), p));
    };

    // Start at end of top-left corner: (x + r, y), then sweep clockwise
    sink->BeginFigure(D2D1::Point2F(x + r, y), D2D1_FIGURE_BEGIN_FILLED);

    // 1. Top-right corner: center (x + w - r, y + r), from top to right
    {
        const float cx = x + w - r;
        const float cy = y + r;
        for (int i = 0; i <= kStepsPerCorner; ++i) {
            const double u = (kHalfPi * i) / kStepsPerCorner;
            const float px = cx + r * pow_clamped(std::sin(u));
            const float py = cy - r * pow_clamped(std::cos(u));
            sink->AddLine(D2D1::Point2F(px, py));
        }
    }

    // 2. Bottom-right corner: center (x + w - r, y + h - r), from right to bottom
    {
        const float cx = x + w - r;
        const float cy = y + h - r;
        for (int i = 0; i <= kStepsPerCorner; ++i) {
            const double u = (kHalfPi * i) / kStepsPerCorner;
            const float px = cx + r * pow_clamped(std::cos(u));
            const float py = cy + r * pow_clamped(std::sin(u));
            sink->AddLine(D2D1::Point2F(px, py));
        }
    }

    // 3. Bottom-left corner: center (x + r, y + h - r), from bottom to left
    {
        const float cx = x + r;
        const float cy = y + h - r;
        for (int i = 0; i <= kStepsPerCorner; ++i) {
            const double u = (kHalfPi * i) / kStepsPerCorner;
            const float px = cx - r * pow_clamped(std::sin(u));
            const float py = cy + r * pow_clamped(std::cos(u));
            sink->AddLine(D2D1::Point2F(px, py));
        }
    }

    // 4. Top-left corner: center (x + r, y + r), from left to top
    {
        const float cx = x + r;
        const float cy = y + r;
        for (int i = 0; i <= kStepsPerCorner; ++i) {
            const double u = (kHalfPi * i) / kStepsPerCorner;
            const float px = cx - r * pow_clamped(std::cos(u));
            const float py = cy - r * pow_clamped(std::sin(u));
            sink->AddLine(D2D1::Point2F(px, py));
        }
    }

    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

} // namespace

SquircleGeometrySource::SquircleGeometrySource(
    float x,
    float y,
    float width,
    float height,
    float cornerRadius,
    float squircleExp,
    ID2D1Factory* factory)
    : m_rects{ SquircleRect{ x, y, width, height, cornerRadius, squircleExp } } {
    if (factory) {
        m_factory.copy_from(factory);
    }
}

SquircleGeometrySource::SquircleGeometrySource(
    std::vector<SquircleRect> rects,
    ID2D1Factory* factory,
    bool inverseOuter,
    float outerWidth,
    float outerHeight)
    : m_rects(std::move(rects))
    , m_inverseOuter(inverseOuter)
    , m_outerWidth(outerWidth)
    , m_outerHeight(outerHeight) {
    if (factory) {
        m_factory.copy_from(factory);
    }
}

HRESULT SquircleGeometrySource::build_with_factory(ID2D1Factory* factory, ID2D1Geometry** outGeo) const noexcept {
    try {
        if (!outGeo) return E_POINTER;
        *outGeo = nullptr;
        if (!factory) return E_INVALIDARG;

        winrt::com_ptr<ID2D1PathGeometry> pathGeo;
        HRESULT hr = factory->CreatePathGeometry(pathGeo.put());
        if (FAILED(hr)) return hr;

        winrt::com_ptr<ID2D1GeometrySink> sink;
        hr = pathGeo->Open(sink.put());
        if (FAILED(hr)) return hr;

        if (m_inverseOuter && m_outerWidth > 0.0f && m_outerHeight > 0.0f) {
            sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
            sink->BeginFigure(D2D1::Point2F(0.0f, 0.0f), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(m_outerWidth, 0.0f));
            sink->AddLine(D2D1::Point2F(m_outerWidth, m_outerHeight));
            sink->AddLine(D2D1::Point2F(0.0f, m_outerHeight));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        } else {
            sink->SetFillMode(D2D1_FILL_MODE_WINDING);
        }
        for (const auto& rect : m_rects) {
            append_squircle_figure(sink.get(), rect);
        }

        hr = sink->Close();
        if (FAILED(hr)) return hr;

        winrt::com_ptr<ID2D1Geometry> geo = pathGeo.as<ID2D1Geometry>();
        geo.copy_to(outGeo);
        return S_OK;
    } catch (const winrt::hresult_error& e) {
        return e.code();
    } catch (...) {
        return E_FAIL;
    }
}

HRESULT SquircleGeometrySource::ensure_default_geometry() noexcept {
    try {
        if (m_cachedGeo) return S_OK;
        if (!m_factory) {
            HRESULT hr = D2D1CreateFactory(
                D2D1_FACTORY_TYPE_MULTI_THREADED,
                __uuidof(ID2D1Factory),
                nullptr,
                reinterpret_cast<void**>(m_factory.put()));
            if (FAILED(hr)) return hr;
        }
        return build_with_factory(m_factory.get(), m_cachedGeo.put());
    } catch (const winrt::hresult_error& e) {
        return e.code();
    } catch (...) {
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE SquircleGeometrySource::GetGeometry(ID2D1Geometry** value) noexcept {
    try {
        if (!value) return E_POINTER;
        *value = nullptr;

        std::lock_guard<std::mutex> lock(m_mutex);
        HRESULT hr = ensure_default_geometry();
        if (FAILED(hr)) return hr;

        m_cachedGeo.copy_to(value);
        return S_OK;
    } catch (const winrt::hresult_error& e) {
        return e.code();
    } catch (...) {
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE SquircleGeometrySource::TryGetGeometryUsingFactory(
    ID2D1Factory* factory,
    ID2D1Geometry** value) noexcept {
    try {
        if (!value) return E_POINTER;
        *value = nullptr;
        if (factory) {
            return build_with_factory(factory, value);
        }
        return GetGeometry(value);
    } catch (const winrt::hresult_error& e) {
        return e.code();
    } catch (...) {
        return E_FAIL;
    }
}

winrt::Windows::Graphics::IGeometrySource2D make_squircle_geometry_source(
    const std::vector<SquircleRect>& rects,
    ID2D1Factory* factory) {
    return winrt::make<SquircleGeometrySource>(rects, factory);
}

winrt::Windows::Graphics::IGeometrySource2D make_inverse_squircle_geometry_source(
    float outerWidth,
    float outerHeight,
    const std::vector<SquircleRect>& rects,
    ID2D1Factory* factory) {
    return winrt::make<SquircleGeometrySource>(rects, factory, true, outerWidth, outerHeight);
}

std::vector<SquircleRect> offset_squircle_rects(
    const std::vector<SquircleRect>& rects,
    float deltaDips) noexcept {
    std::vector<SquircleRect> out;
    out.reserve(rects.size());
    for (const auto& r : rects) {
        const float w = std::max(1.0f, r.w + 2.0f * deltaDips);
        const float h = std::max(1.0f, r.h + 2.0f * deltaDips);
        const float maxR = std::min(w, h) * 0.5f;
        const float cr = (r.cornerRadius > 0.05f)
            ? std::clamp(r.cornerRadius + deltaDips, 0.0f, maxR)
            : 0.0f;
        out.push_back(SquircleRect{
            r.x - deltaDips,
            r.y - deltaDips,
            w,
            h,
            cr,
            r.squircleExp
        });
    }
    return out;
}

winrt::Windows::UI::Composition::CompositionGeometricClip create_squircle_geometric_clip(
    const winrt::Windows::UI::Composition::Compositor& compositor,
    const std::vector<SquircleRect>& rects) {
    if (!compositor) return nullptr;
    auto source = make_squircle_geometry_source(rects);
    winrt::Windows::UI::Composition::CompositionPath path(source);
    auto pathGeo = compositor.CreatePathGeometry(path);
    return compositor.CreateGeometricClip(pathGeo);
}

} // namespace roundly::tap
