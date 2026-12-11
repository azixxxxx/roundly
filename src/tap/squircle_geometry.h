#pragma once

#include <Unknwn.h>
#include <Windows.h>
#include <d2d1_1.h>

#include <winrt/base.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.UI.Composition.h>
#include <windows.graphics.interop.h>

#include <mutex>
#include <vector>

namespace roundly::tap {

struct SquircleRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float cornerRadius = 16.0f;
    float squircleExp = 4.2f;
};

// COM/WinRT IGeometrySource2D + IGeometrySource2DInterop bridge producing G2-continuous
// superellipse (squircle) D2D1 PathGeometry for Windows.UI.Composition CompositionGeometricClip.
class SquircleGeometrySource : public winrt::implements<
    SquircleGeometrySource,
    winrt::Windows::Graphics::IGeometrySource2D,
    ABI::Windows::Graphics::IGeometrySource2DInterop> {
public:
    SquircleGeometrySource(
        float x,
        float y,
        float width,
        float height,
        float cornerRadius,
        float squircleExp,
        ID2D1Factory* factory = nullptr);

    explicit SquircleGeometrySource(
        std::vector<SquircleRect> rects,
        ID2D1Factory* factory = nullptr,
        bool inverseOuter = false,
        float outerWidth = 0.0f,
        float outerHeight = 0.0f);

    // Builds an ID2D1PathGeometry for the configured squircle shapes using the provided factory.
    HRESULT build_with_factory(ID2D1Factory* factory, ID2D1Geometry** outGeo) const noexcept;

    // ABI::Windows::Graphics::IGeometrySource2DInterop
    HRESULT STDMETHODCALLTYPE GetGeometry(ID2D1Geometry** value) noexcept override;
    HRESULT STDMETHODCALLTYPE TryGetGeometryUsingFactory(ID2D1Factory* factory, ID2D1Geometry** value) noexcept override;

    const std::vector<SquircleRect>& rects() const noexcept { return m_rects; }

private:
    HRESULT ensure_default_geometry() noexcept;

    std::vector<SquircleRect> m_rects;
    bool m_inverseOuter = false;
    float m_outerWidth = 0.0f;
    float m_outerHeight = 0.0f;
    mutable std::mutex m_mutex;
    winrt::com_ptr<ID2D1Factory> m_factory;
    winrt::com_ptr<ID2D1Geometry> m_cachedGeo;
};

// Creates an IGeometrySource2D backed by SquircleGeometrySource for one or more squircle rects.
winrt::Windows::Graphics::IGeometrySource2D make_squircle_geometry_source(
    const std::vector<SquircleRect>& rects,
    ID2D1Factory* factory = nullptr);

// Creates an alternate-fill inverse geometry (outer rectangle minus squircles) for shadow cutout clips.
winrt::Windows::Graphics::IGeometrySource2D make_inverse_squircle_geometry_source(
    float outerWidth,
    float outerHeight,
    const std::vector<SquircleRect>& rects,
    ID2D1Factory* factory = nullptr);

// Creates outset/inset squircle rects while preserving concentric corner radii.
std::vector<SquircleRect> offset_squircle_rects(
    const std::vector<SquircleRect>& rects,
    float deltaDips) noexcept;

// Creates a CompositionGeometricClip from one or more squircle rects (safe for HostBackdropBrush).
winrt::Windows::UI::Composition::CompositionGeometricClip create_squircle_geometric_clip(
    const winrt::Windows::UI::Composition::Compositor& compositor,
    const std::vector<SquircleRect>& rects);

} // namespace roundly::tap
