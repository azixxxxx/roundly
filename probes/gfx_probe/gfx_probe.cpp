#include <Unknwn.h>
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <DispatcherQueue.h>
#include <ShObjIdl_core.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <windows.ui.composition.interop.h>
#include <windows.graphics.interop.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include "probe_log.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wuc = winrt::Windows::UI::Composition;
namespace wucd = winrt::Windows::UI::Composition::Desktop;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgdx11 = winrt::Windows::Graphics::DirectX::Direct3D11;

using namespace roundly_probe;

namespace {

constexpr uint32_t kStripWidth = 2880;
constexpr uint32_t kStripHeight = 96;

struct alignas(16) GlassShapeGpu {
    float rect[4];
    float cornerRadius;
    float squircleExp;
    float groupId;
    float flags;
};

struct alignas(16) GlassParamsGpu {
    float viewportSize[2];
    float cursorPos[2];
    int32_t shapeCount;
    int32_t presetMode;
    float refraction;
    float edgeWidth;
    float dispersion;
    float blur;
    float saturation;
    float smoothK;
    float tintColor[4];
    float rimDarkening;
    float specularIntensity;
    float specularSharpness;
    float fresnel;
    float lightDir[2];
    float timeSec;
    float pad0;
};

struct WorkerInitPacket {
    uint64_t surfaceHandle;
    int32_t hrSurface;
    int32_t hrSwapChain;
    int32_t hrDupHandle;
};

struct WorkerBenchPacket {
    uint32_t validFrames;
    double avgGpuMs;
    double p95GpuMs;
    double minGpuMs;
    double maxGpuMs;
    double ios26AvgMs;
    double ios27AvgMs;
    int32_t hrShader;
    int32_t hrRender;
};

std::wstring get_exe_dir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    auto pos = s.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : s.substr(0, pos);
}

std::wstring find_shader_path() {
    std::wstring exeDir = get_exe_dir();
    std::vector<std::wstring> candidates = {
        exeDir + L"\\shaders\\liquid_glass.hlsl",
        exeDir + L"\\..\\shaders\\liquid_glass.hlsl",
        exeDir + L"\\..\\..\\shaders\\liquid_glass.hlsl",
        L"probes\\shaders\\liquid_glass.hlsl"
    };
    for (const auto& c : candidates) {
        if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return c;
        }
    }
    return candidates[1];
}

HRESULT find_adapter_by_luid(uint32_t lowPart, int32_t highPart, winrt::com_ptr<IDXGIAdapter1>& outAdapter) {
    winrt::com_ptr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.put()));
    if (FAILED(hr)) return hr;

    for (UINT i = 0;; ++i) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, adapter.put()) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            if (desc.AdapterLuid.LowPart == lowPart && desc.AdapterLuid.HighPart == highPart) {
                outAdapter = adapter;
                return S_OK;
            }
        }
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

int run_render_worker(DWORD parentPid, const std::wstring& pipeName, uint32_t luidLow, int32_t luidHigh) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)hr;

    HANDLE hPipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (hPipe == INVALID_HANDLE_VALUE) {
        return 2;
    }
    UniqueHandle pipeGuard(hPipe);

    winrt::com_ptr<IDXGIAdapter1> adapter;
    hr = find_adapter_by_luid(luidLow, luidHigh, adapter);
    if (FAILED(hr)) return 3;

    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL flOut{};
    D3D_FEATURE_LEVEL flReq[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    hr = D3D11CreateDevice(
        adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        flReq, 2, D3D11_SDK_VERSION, device.put(), &flOut, ctx.put());
    if (FAILED(hr)) return 4;

    HANDLE localSurf = nullptr;
    HRESULT hrSurf = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &localSurf);
    UniqueHandle localSurfGuard(localSurf);

    winrt::com_ptr<IDXGIFactory2> factory2;
    HRESULT hrSwap = E_FAIL;
    winrt::com_ptr<IDXGISwapChain1> swapChain;
    if (SUCCEEDED(hrSurf)) {
        winrt::com_ptr<IDXGIDevice> dxgiDev = device.as<IDXGIDevice>();
        winrt::com_ptr<IDXGIAdapter> dxgiAdapter;
        dxgiDev->GetAdapter(dxgiAdapter.put());
        dxgiAdapter->GetParent(IID_PPV_ARGS(factory2.put()));
        auto factoryMedia = factory2.try_as<IDXGIFactoryMedia>();
        if (factoryMedia) {
            DXGI_SWAP_CHAIN_DESC1 scd{};
            scd.Width = kStripWidth;
            scd.Height = kStripHeight;
            scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            scd.SampleDesc.Count = 1;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.BufferCount = 2;
            scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            hrSwap = factoryMedia->CreateSwapChainForCompositionSurfaceHandle(
                device.get(), localSurf, &scd, nullptr, swapChain.put());
        } else {
            hrSwap = E_NOINTERFACE;
        }
    }

    HANDLE dupInParent = nullptr;
    HRESULT hrDup = E_FAIL;
    if (SUCCEEDED(hrSurf)) {
        UniqueHandle hParent(OpenProcess(PROCESS_DUP_HANDLE, FALSE, parentPid));
        if (hParent.valid()) {
            if (DuplicateHandle(GetCurrentProcess(), localSurf, hParent.get(), &dupInParent, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                hrDup = S_OK;
            } else {
                hrDup = HRESULT_FROM_WIN32(GetLastError());
            }
        } else {
            hrDup = HRESULT_FROM_WIN32(GetLastError());
        }
    }

    WorkerInitPacket initPkt{};
    initPkt.surfaceHandle = reinterpret_cast<uint64_t>(dupInParent);
    initPkt.hrSurface = hrSurf;
    initPkt.hrSwapChain = hrSwap;
    initPkt.hrDupHandle = hrDup;
    DWORD written = 0;
    WriteFile(hPipe, &initPkt, sizeof(initPkt), &written, nullptr);

    WorkerBenchPacket bench{};
    if (FAILED(hrSwap) || !swapChain) {
        bench.hrRender = hrSwap;
        WriteFile(hPipe, &bench, sizeof(bench), &written, nullptr);
        return 5;
    }

    // Compile shader
    std::wstring shaderPath = find_shader_path();
    winrt::com_ptr<ID3DBlob> vsBlob, psBlob, errBlob;
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hrVs = D3DCompileFromFile(shaderPath.c_str(), nullptr, nullptr, "VSMain", "vs_5_0", flags, 0, vsBlob.put(), errBlob.put());
    HRESULT hrPs = D3DCompileFromFile(shaderPath.c_str(), nullptr, nullptr, "PSMain", "ps_5_0", flags, 0, psBlob.put(), errBlob.put());
    if (FAILED(hrVs) || FAILED(hrPs)) {
        bench.hrShader = FAILED(hrVs) ? hrVs : hrPs;
        WriteFile(hPipe, &bench, sizeof(bench), &written, nullptr);
        return 6;
    }

    winrt::com_ptr<ID3D11VertexShader> vs;
    winrt::com_ptr<ID3D11PixelShader> ps;
    device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, vs.put());
    device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, ps.put());

    // Create synthetic high-frequency wallpaper backdrop texture (2880x96)
    std::vector<uint32_t> bgPixels(kStripWidth * kStripHeight);
    for (uint32_t y = 0; y < kStripHeight; ++y) {
        for (uint32_t x = 0; x < kStripWidth; ++x) {
            float u = static_cast<float>(x) / kStripWidth;
            float v = static_cast<float>(y) / kStripHeight;
            uint8_t r = static_cast<uint8_t>(std::clamp(40.0f + 160.0f * u + ((x / 16 + y / 16) % 2) * 35.0f, 0.0f, 255.0f));
            uint8_t g = static_cast<uint8_t>(std::clamp(70.0f + 120.0f * sinf(u * 12.0f) * 0.5f + 50.0f * v, 0.0f, 255.0f));
            uint8_t b = static_cast<uint8_t>(std::clamp(130.0f + 110.0f * (1.0f - u), 0.0f, 255.0f));
            bgPixels[y * kStripWidth + x] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
        }
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = kStripWidth;
    td.Height = kStripHeight;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA initData{ bgPixels.data(), kStripWidth * 4, 0 };
    winrt::com_ptr<ID3D11Texture2D> bgTex;
    device->CreateTexture2D(&td, &initData, bgTex.put());
    winrt::com_ptr<ID3D11ShaderResourceView> bgSrv;
    device->CreateShaderResourceView(bgTex.get(), nullptr, bgSrv.put());

    // Build 24 shapes: 3 islands + 21 circles/squircles/capsules
    std::vector<GlassShapeGpu> shapes(24);
    shapes[0] = { { 24.0f, 8.0f, 260.0f, 80.0f }, 40.0f, 2.0f, 1.0f, 0.0f };
    shapes[1] = { { 720.0f, 8.0f, 1440.0f, 80.0f }, 26.0f, 4.2f, 2.0f, 0.0f };
    shapes[2] = { { 2460.0f, 8.0f, 396.0f, 80.0f }, 40.0f, 2.0f, 3.0f, 0.0f };
    for (int i = 0; i < 21; ++i) {
        float x = 750.0f + i * 66.0f;
        shapes[3 + i] = { { x, 16.0f, 56.0f, 64.0f }, (i % 3 == 0) ? 28.0f : 18.0f, (i % 2 == 0) ? 4.2f : 2.0f, 2.0f, (i == 7) ? 1.0f : 0.0f };
    }

    D3D11_BUFFER_DESC sbd{};
    sbd.ByteWidth = static_cast<UINT>(shapes.size() * sizeof(GlassShapeGpu));
    sbd.Usage = D3D11_USAGE_IMMUTABLE;
    sbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sbd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    sbd.StructureByteStride = sizeof(GlassShapeGpu);
    D3D11_SUBRESOURCE_DATA sInit{ shapes.data(), 0, 0 };
    winrt::com_ptr<ID3D11Buffer> shapeBuf;
    device->CreateBuffer(&sbd, &sInit, shapeBuf.put());
    winrt::com_ptr<ID3D11ShaderResourceView> shapeSrv;
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = DXGI_FORMAT_UNKNOWN;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srvd.Buffer.NumElements = static_cast<UINT>(shapes.size());
    device->CreateShaderResourceView(shapeBuf.get(), &srvd, shapeSrv.put());

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(GlassParamsGpu);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    winrt::com_ptr<ID3D11Buffer> cb;
    device->CreateBuffer(&cbd, nullptr, cb.put());

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    winrt::com_ptr<ID3D11SamplerState> samp;
    device->CreateSamplerState(&sd, samp.put());

    winrt::com_ptr<ID3D11Texture2D> backBuf;
    swapChain->GetBuffer(0, IID_PPV_ARGS(backBuf.put()));
    winrt::com_ptr<ID3D11RenderTargetView> rtv;
    device->CreateRenderTargetView(backBuf.get(), nullptr, rtv.put());

    D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(kStripWidth), static_cast<float>(kStripHeight), 0.0f, 1.0f };

    // Timestamp query ring (4 slots)
    constexpr int kTotalFrames = 130; // 10 warmup + 120 measured
    constexpr int kSlots = 4;
    struct QuerySlot {
        winrt::com_ptr<ID3D11Query> disjoint;
        winrt::com_ptr<ID3D11Query> start;
        winrt::com_ptr<ID3D11Query> end;
        int frameIndex = -1;
    } slots[kSlots];
    for (int s = 0; s < kSlots; ++s) {
        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        device->CreateQuery(&qd, slots[s].disjoint.put());
        qd.Query = D3D11_QUERY_TIMESTAMP;
        device->CreateQuery(&qd, slots[s].start.put());
        device->CreateQuery(&qd, slots[s].end.put());
    }

    std::vector<double> ios26Times, ios27Times, allTimes;
    auto collect_slot = [&](QuerySlot& slot) {
        if (slot.frameIndex < 10) return;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        while (ctx->GetData(slot.disjoint.get(), &dj, sizeof(dj), 0) == S_FALSE) {
            Sleep(0);
        }
        if (dj.Disjoint || dj.Frequency == 0) return;
        UINT64 t0 = 0, t1 = 0;
        while (ctx->GetData(slot.start.get(), &t0, sizeof(t0), 0) == S_FALSE) Sleep(0);
        while (ctx->GetData(slot.end.get(), &t1, sizeof(t1), 0) == S_FALSE) Sleep(0);
        double ms = (static_cast<double>(t1 - t0) * 1000.0) / static_cast<double>(dj.Frequency);
        allTimes.push_back(ms);
        if (slot.frameIndex < 70) ios26Times.push_back(ms);
        else ios27Times.push_back(ms);
    };

    for (int f = 0; f < kTotalFrames; ++f) {
        int s = f % kSlots;
        if (slots[s].frameIndex >= 0) {
            collect_slot(slots[s]);
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        ctx->Map(cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        auto* p = reinterpret_cast<GlassParamsGpu*>(mapped.pData);
        p->viewportSize[0] = static_cast<float>(kStripWidth);
        p->viewportSize[1] = static_cast<float>(kStripHeight);
        p->cursorPos[0] = 900.0f + f * 6.0f;
        p->cursorPos[1] = 48.0f;
        p->shapeCount = 24;
        bool is27 = (f >= 70);
        p->presetMode = is27 ? 1 : 0;
        p->refraction = is27 ? 14.0f : 26.0f;
        p->edgeWidth = is27 ? 14.0f : 20.0f;
        p->dispersion = is27 ? 1.0f : 3.5f;
        p->blur = is27 ? 3.5f : 1.5f;
        p->saturation = is27 ? 1.25f : 1.45f;
        p->smoothK = 6.0f;
        p->tintColor[0] = 0.92f; p->tintColor[1] = 0.95f; p->tintColor[2] = 1.0f;
        p->tintColor[3] = is27 ? 0.22f : 0.08f;
        p->rimDarkening = is27 ? 0.28f : 0.0f;
        p->specularIntensity = is27 ? 0.85f : 0.45f;
        p->specularSharpness = is27 ? 32.0f : 10.0f;
        p->fresnel = is27 ? 0.8f : 1.1f;
        p->lightDir[0] = -0.6f; p->lightDir[1] = -0.8f;
        p->timeSec = f * 0.016f;
        ctx->Unmap(cb.get(), 0);

        float clearCol[4] = { 0, 0, 0, 0 };
        ID3D11RenderTargetView* rtvs[] = { rtv.get() };
        ctx->OMSetRenderTargets(1, rtvs, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->ClearRenderTargetView(rtv.get(), clearCol);

        ctx->Begin(slots[s].disjoint.get());
        ctx->End(slots[s].start.get());

        ctx->VSSetShader(vs.get(), nullptr, 0);
        ctx->PSSetShader(ps.get(), nullptr, 0);
        ID3D11Buffer* cbs[] = { cb.get() };
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ID3D11ShaderResourceView* srvs[] = { shapeSrv.get(), bgSrv.get() };
        ctx->PSSetShaderResources(0, 2, srvs);
        ID3D11SamplerState* samps[] = { samp.get() };
        ctx->PSSetSamplers(0, 1, samps);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->Draw(3, 0);

        ctx->End(slots[s].end.get());
        ctx->End(slots[s].disjoint.get());
        slots[s].frameIndex = f;

        swapChain->Present(0, 0);
    }

    for (int s = 0; s < kSlots; ++s) {
        if (slots[s].frameIndex >= 0) collect_slot(slots[s]);
    }

    if (!allTimes.empty()) {
        std::sort(allTimes.begin(), allTimes.end());
        auto avg = [](const std::vector<double>& v) {
            return v.empty() ? 0.0 : std::accumulate(v.begin(), v.end(), 0.0) / v.size();
        };
        bench.validFrames = static_cast<uint32_t>(allTimes.size());
        bench.avgGpuMs = avg(allTimes);
        bench.minGpuMs = allTimes.front();
        bench.maxGpuMs = allTimes.back();
        bench.p95GpuMs = allTimes[static_cast<size_t>(std::min<size_t>(allTimes.size() - 1, (allTimes.size() * 95) / 100))];
        bench.ios26AvgMs = avg(ios26Times);
        bench.ios27AvgMs = avg(ios27Times);
        bench.hrRender = S_OK;
    }

    WriteFile(hPipe, &bench, sizeof(bench), &written, nullptr);
    FlushFileBuffers(hPipe);

    // Hold swapchain alive until parent tells us to exit
    char quitByte = 0;
    DWORD readBytes = 0;
    ReadFile(hPipe, &quitByte, 1, &readBytes, nullptr);
    return 0;
}

// Minimal D2D1 PathGeometry -> Windows.Graphics.IGeometrySource2D bridge
struct SquircleGeoSource : winrt::implements<
    SquircleGeoSource,
    winrt::Windows::Graphics::IGeometrySource2D,
    ABI::Windows::Graphics::IGeometrySource2DInterop> {

    winrt::com_ptr<ID2D1Geometry> m_geo;

    SquircleGeoSource(ID2D1Factory* factory, float w, float h, float n)
        : m_w(w), m_h(h), m_n(n) {
        build_with_factory(factory, m_geo.put());
    }

    float m_w, m_h, m_n;

    HRESULT build_with_factory(ID2D1Factory* factory, ID2D1Geometry** outGeo) const {
        if (!factory || !outGeo) return E_INVALIDARG;
        winrt::com_ptr<ID2D1PathGeometry> pg;
        HRESULT hr = factory->CreatePathGeometry(pg.put());
        if (FAILED(hr)) return hr;
        winrt::com_ptr<ID2D1GeometrySink> sink;
        hr = pg->Open(sink.put());
        if (FAILED(hr)) return hr;
        constexpr int kSteps = 96;
        const float cx = m_w * 0.5f;
        const float cy = m_h * 0.5f;
        const float rx = m_w * 0.5f;
        const float ry = m_h * 0.5f;
        auto sample = [&](int i) -> D2D1_POINT_2F {
            double theta = (2.0 * 3.14159265358979323846 * i) / kSteps;
            double ct = std::cos(theta);
            double st = std::sin(theta);
            double sx = std::copysign(std::pow(std::abs(ct), 2.0 / m_n), ct);
            double sy = std::copysign(std::pow(std::abs(st), 2.0 / m_n), st);
            return D2D1::Point2F(cx + static_cast<float>(rx * sx), cy + static_cast<float>(ry * sy));
        };
        sink->BeginFigure(sample(0), D2D1_FIGURE_BEGIN_FILLED);
        for (int i = 1; i < kSteps; ++i) {
            sink->AddLine(sample(i));
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        hr = sink->Close();
        if (FAILED(hr)) return hr;
        pg.as<ID2D1Geometry>().copy_to(outGeo);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetGeometry(ID2D1Geometry** value) override {
        if (!value) return E_POINTER;
        m_geo.as<ID2D1Geometry>().copy_to(value);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE TryGetGeometryUsingFactory(ID2D1Factory* factory, ID2D1Geometry** value) override {
        if (factory) {
            return build_with_factory(factory, value);
        }
        return GetGeometry(value);
    }
};

struct DibCapture {
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels; // BGRA top-down
};

bool capture_screen_rect(int x, int y, int w, int h, DibCapture& out) {
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;
    HDC memDc = CreateCompatibleDC(screenDc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }
    HGDIOBJ old = SelectObject(memDc, bmp);
    BOOL ok = BitBlt(memDc, 0, 0, w, h, screenDc, x, y, SRCCOPY);
    out.width = w;
    out.height = h;
    out.pixels.resize(static_cast<size_t>(w) * h);
    if (ok) {
        std::memcpy(out.pixels.data(), bits, out.pixels.size() * 4);
    }
    SelectObject(memDc, old);
    DeleteObject(bmp);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    return ok != FALSE;
}

double px_luma(uint32_t bgra) {
    double b = static_cast<double>(bgra & 0xFF);
    double g = static_cast<double>((bgra >> 8) & 0xFF);
    double r = static_cast<double>((bgra >> 16) & 0xFF);
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

LRESULT CALLBACK stripe_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
        HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
        for (int x = 0; x < rc.right; x += 2) {
            RECT r{ x, 0, std::min<LONG>(x + 2, rc.right), rc.bottom };
            FillRect(hdc, &r, ((x / 2) % 2 == 0) ? black : white);
        }
        DeleteObject(black);
        DeleteObject(white);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK dark_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void pump_messages_ms(DWORD ms) {
    DWORD start = GetTickCount();
    while (GetTickCount() - start < ms) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

HWND create_probe_window(const wchar_t* clsName, int x, int y, int w, int h, DWORD exStyle) {
    return CreateWindowExW(
        exStyle, clsName, L"RoundlyProbe",
        WS_POPUP, x, y, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 6 && wcscmp(argv[1], L"--render-worker") == 0) {
        DWORD ppid = wcstoul(argv[2], nullptr, 10);
        std::wstring pipeName = argv[3];
        uint32_t luidLow = wcstoul(argv[4], nullptr, 10);
        int32_t luidHigh = wcstol(argv[5], nullptr, 10);
        return run_render_worker(ppid, pipeName, luidLow, luidHigh);
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
    winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
    HRESULT hrDqc = CreateDispatcherQueueController(dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
    wuc::Compositor compositor;
    auto compInterop = compositor.as<ABI::Windows::UI::Composition::ICompositorInterop>();
    auto compDesktopInterop = compositor.as<ABI::Windows::UI::Composition::Desktop::ICompositorDesktopInterop>();

    // Register window classes
    WNDCLASSEXW wcDark{ sizeof(WNDCLASSEXW), 0, dark_wnd_proc, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"RoundlyDarkProbeWnd", nullptr };
    WNDCLASSEXW wcStripe{ sizeof(WNDCLASSEXW), 0, stripe_wnd_proc, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"RoundlyStripeProbeWnd", nullptr };
    RegisterClassExW(&wcDark);
    RegisterClassExW(&wcStripe);

    std::ostringstream json;
    json << "{\n";
    json << "  \"dispatcher_queue_hr\": " << json_escape(hr_hex(hrDqc)) << ",\n";

    // Environment flags: EnableTransparency + Power
    DWORD enableTransp = 1, sz = sizeof(enableTransp);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &enableTransp, &sz);
    SYSTEM_POWER_STATUS sps{};
    GetSystemPowerStatus(&sps);
    json << "  \"enable_transparency\": " << enableTransp << ",\n";
    json << "  \"ac_line_status\": " << static_cast<int>(sps.ACLineStatus) << ",\n";
    json << "  \"battery_saver_flag\": " << static_cast<int>(sps.SystemStatusFlag) << ",\n";

    // Enumerate DXGI adapters, find Intel Arc 140V (or Intel)
    winrt::com_ptr<IDXGIFactory1> dxgiFactory;
    CreateDXGIFactory1(IID_PPV_ARGS(dxgiFactory.put()));
    DXGI_ADAPTER_DESC1 selectedDesc{};
    bool hasSelected = false;
    json << "  \"adapters\": [\n";
    for (UINT i = 0;; ++i) {
        winrt::com_ptr<IDXGIAdapter1> ad;
        if (dxgiFactory->EnumAdapters1(i, ad.put()) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        ad->GetDesc1(&desc);
        if (i > 0) json << ",\n";
        json << "    {\"index\": " << i
             << ", \"name\": " << json_escape(desc.Description)
             << ", \"vendor_id\": " << desc.VendorId
             << ", \"dedicated_vram_mb\": " << (desc.DedicatedVideoMemory / (1024 * 1024))
             << ", \"shared_mem_mb\": " << (desc.SharedSystemMemory / (1024 * 1024))
             << "}";
        if (!hasSelected && std::wstring(desc.Description).find(L"Intel") != std::wstring::npos) {
            selectedDesc = desc;
            hasSelected = true;
        }
    }
    if (!hasSelected) {
        winrt::com_ptr<IDXGIAdapter1> ad0;
        if (SUCCEEDED(dxgiFactory->EnumAdapters1(0, ad0.put()))) {
            ad0->GetDesc1(&selectedDesc);
            hasSelected = true;
        }
    }
    json << "\n  ],\n";

    // =========================================================================
    // Test 2.1: Cross-process DComp Surface + 24-SDF HLSL GPU Benchmark
    // =========================================================================
    json << "  \"test_2_1_cross_process_dcomp_and_hlsl\": {\n";
    json << "    \"selected_adapter\": " << json_escape(selectedDesc.Description) << ",\n";

    wchar_t pipeBuf[128]{};
    swprintf_s(pipeBuf, L"\\\\.\\pipe\\RoundlyGfxProbe_%lu", GetCurrentProcessId());
    HANDLE hPipe = CreateNamedPipeW(pipeBuf, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096, 5000, nullptr);
    UniqueHandle pipeGuard(hPipe);

    wchar_t selfPath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    wchar_t cmdBuf[1024]{};
    swprintf_s(cmdBuf, L"\"%s\" --render-worker %lu %s %lu %ld",
        selfPath, GetCurrentProcessId(), pipeBuf,
        selectedDesc.AdapterLuid.LowPart, selectedDesc.AdapterLuid.HighPart);

    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    BOOL spawned = CreateProcessW(nullptr, cmdBuf, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    WorkerInitPacket initPkt{};
    WorkerBenchPacket benchPkt{};
    HRESULT hrHostBindSurface = E_FAIL;
    if (spawned && hPipe != INVALID_HANDLE_VALUE) {
        if (ConnectNamedPipe(hPipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            DWORD rd = 0;
            ReadFile(hPipe, &initPkt, sizeof(initPkt), &rd, nullptr);
            if (SUCCEEDED(initPkt.hrDupHandle) && initPkt.surfaceHandle != 0) {
                HANDLE dupHandle = reinterpret_cast<HANDLE>(initPkt.surfaceHandle);
                HWND hostWnd = create_probe_window(L"RoundlyDarkProbeWnd", 100, 100, 720, 24,
                    WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOPMOST);
                ShowWindow(hostWnd, SW_SHOWNOACTIVATE);

                wucd::DesktopWindowTarget target{ nullptr };
                HRESULT hrTgt = compDesktopInterop->CreateDesktopWindowTarget(
                    hostWnd, FALSE, reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(winrt::put_abi(target)));
                wuc::ICompositionSurface compSurf{ nullptr };
                hrHostBindSurface = compInterop->CreateCompositionSurfaceForHandle(
                    dupHandle, reinterpret_cast<ABI::Windows::UI::Composition::ICompositionSurface**>(winrt::put_abi(compSurf)));
                if (SUCCEEDED(hrTgt) && SUCCEEDED(hrHostBindSurface)) {
                    auto surfBrush = compositor.CreateSurfaceBrush(compSurf);
                    surfBrush.Stretch(wuc::CompositionStretch::Fill);
                    auto visual = compositor.CreateSpriteVisual();
                    visual.Size({ 720.0f, 24.0f });
                    visual.Brush(surfBrush);
                    target.Root(visual);
                }

                ReadFile(hPipe, &benchPkt, sizeof(benchPkt), &rd, nullptr);
                pump_messages_ms(120);
                char q = 1;
                DWORD wr = 0;
                WriteFile(hPipe, &q, 1, &wr, nullptr);
                CloseHandle(dupHandle);
                DestroyWindow(hostWnd);
            } else {
                DWORD rd2 = 0;
                ReadFile(hPipe, &benchPkt, sizeof(benchPkt), &rd2, nullptr);
            }
        }
        WaitForSingleObject(pi.hProcess, 3000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    json << "    \"worker_spawned\": " << (spawned ? "true" : "false") << ",\n"
         << "    \"hr_create_surface_handle\": " << json_escape(hr_hex(initPkt.hrSurface)) << ",\n"
         << "    \"hr_create_swapchain_for_handle\": " << json_escape(hr_hex(initPkt.hrSwapChain)) << ",\n"
         << "    \"hr_duplicate_handle\": " << json_escape(hr_hex(initPkt.hrDupHandle)) << ",\n"
         << "    \"hr_host_create_composition_surface_for_handle\": " << json_escape(hr_hex(hrHostBindSurface)) << ",\n"
         << "    \"hr_shader\": " << json_escape(hr_hex(benchPkt.hrShader)) << ",\n"
         << "    \"hr_render\": " << json_escape(hr_hex(benchPkt.hrRender)) << ",\n"
         << "    \"valid_frames\": " << benchPkt.validFrames << ",\n"
         << "    \"gpu_avg_ms\": " << benchPkt.avgGpuMs << ",\n"
         << "    \"gpu_p95_ms\": " << benchPkt.p95GpuMs << ",\n"
         << "    \"gpu_min_ms\": " << benchPkt.minGpuMs << ",\n"
         << "    \"gpu_max_ms\": " << benchPkt.maxGpuMs << ",\n"
         << "    \"gpu_ios26_avg_ms\": " << benchPkt.ios26AvgMs << ",\n"
         << "    \"gpu_ios27_avg_ms\": " << benchPkt.ios27AvgMs << "\n";
    json << "  },\n";

    // =========================================================================
    // Test 2.2: CreateHostBackdropBrush() Sharp vs Pre-Blurred
    // =========================================================================
    json << "  \"test_2_2_host_backdrop_sharp_vs_blurred\": {\n";
    HWND stripeBg = create_probe_window(L"RoundlyStripeProbeWnd", 300, 200, 400, 140,
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST);
    HWND backdropOverlay = create_probe_window(L"RoundlyDarkProbeWnd", 500, 200, 200, 140,
        WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOPMOST);

    ShowWindow(stripeBg, SW_SHOWNOACTIVATE);
    ShowWindow(backdropOverlay, SW_SHOWNOACTIVATE);
    BOOL useHb = TRUE;
    HRESULT hrDwmHb = DwmSetWindowAttribute(backdropOverlay, DWMWA_USE_HOSTBACKDROPBRUSH, &useHb, sizeof(useHb));
    SetWindowPos(backdropOverlay, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(stripeBg, backdropOverlay, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    wucd::DesktopWindowTarget hbTarget{ nullptr };
    HRESULT hrHbTarget = compDesktopInterop->CreateDesktopWindowTarget(
        backdropOverlay, TRUE, reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(winrt::put_abi(hbTarget)));
    HRESULT hrHbBrush = S_OK;
    if (SUCCEEDED(hrHbTarget)) {
        try {
            auto rawHb = compositor.CreateHostBackdropBrush();
            auto vis = compositor.CreateSpriteVisual();
            vis.Size({ 200.0f, 140.0f });
            vis.Brush(rawHb);
            hbTarget.Root(vis);
        } catch (const winrt::hresult_error& e) {
            hrHbBrush = e.code();
        }
    }
    UpdateWindow(stripeBg);
    pump_messages_ms(400);

    DibCapture cap22{};
    capture_screen_rect(300, 200, 400, 140, cap22);
    auto analyze_region = [&](int x0, int x1, int y0, int y1) {
        double minL = 255.0, maxL = 0.0, sumAdj = 0.0, sumStride2 = 0.0;
        int cntAdj = 0, cntS2 = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1 - 2; ++x) {
                double l0 = px_luma(cap22.pixels[y * cap22.width + x]);
                double l1 = px_luma(cap22.pixels[y * cap22.width + x + 1]);
                double l2 = px_luma(cap22.pixels[y * cap22.width + x + 2]);
                minL = std::min(minL, l0);
                maxL = std::max(maxL, l0);
                sumAdj += std::abs(l0 - l1);
                sumStride2 += std::abs(l0 - l2);
                ++cntAdj;
                ++cntS2;
            }
        }
        struct Stat { double minL, maxL, contrast, avgAdj, avgStride2; };
        return Stat{ minL, maxL, maxL - minL, cntAdj ? sumAdj / cntAdj : 0.0, cntS2 ? sumStride2 / cntS2 : 0.0 };
    };
    auto refStat = analyze_region(30, 170, 30, 110);
    auto ovStat = analyze_region(230, 370, 30, 110);
    std::string verdict22 = (ovStat.contrast > 100.0 && ovStat.avgStride2 > 80.0)
        ? "UNBLURRED_SHARP"
        : ((ovStat.contrast < 40.0) ? "PRE_BLURRED_OR_DWM_BLURRED" : "PARTIAL_OR_DIMMED");

    DestroyWindow(backdropOverlay);
    DestroyWindow(stripeBg);

    json << "    \"hr_target\": " << json_escape(hr_hex(hrHbTarget)) << ",\n"
         << "    \"hr_dwm_use_host_backdrop\": " << json_escape(hr_hex(hrDwmHb)) << ",\n"
         << "    \"hr_create_host_backdrop_brush\": " << json_escape(hr_hex(hrHbBrush)) << ",\n"
         << "    \"unoccluded_min_luma\": " << refStat.minL << ",\n"
         << "    \"unoccluded_max_luma\": " << refStat.maxL << ",\n"
         << "    \"unoccluded_stride2_diff\": " << refStat.avgStride2 << ",\n"
         << "    \"host_backdrop_min_luma\": " << ovStat.minL << ",\n"
         << "    \"host_backdrop_max_luma\": " << ovStat.maxL << ",\n"
         << "    \"host_backdrop_contrast\": " << ovStat.contrast << ",\n"
         << "    \"host_backdrop_adj_diff\": " << ovStat.avgAdj << ",\n"
         << "    \"host_backdrop_stride2_diff\": " << ovStat.avgStride2 << ",\n"
         << "    \"verdict\": " << json_escape(verdict22) << "\n";
    json << "  },\n";

    // =========================================================================
    // Test 2.3: Squircle AA & ExpressionAnimation (VisualSurface+ShapeVisual vs GeometricClip)
    // =========================================================================
    json << "  \"test_2_3_squircle_aa_and_expression_anim\": {\n";
    winrt::com_ptr<ID2D1Factory> d2dFactory;
    D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, d2dFactory.put());
    auto geoSrc = winrt::make_self<SquircleGeoSource>(d2dFactory.get(), 80.0f, 80.0f, 4.2f);
    winrt::Windows::Graphics::IGeometrySource2D geoIfc = geoSrc.as<winrt::Windows::Graphics::IGeometrySource2D>();

    HWND aaWnd = create_probe_window(L"RoundlyDarkProbeWnd", 300, 420, 420, 140,
        WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOPMOST);
    ShowWindow(aaWnd, SW_SHOWNOACTIVATE);
    DwmSetWindowAttribute(aaWnd, DWMWA_USE_HOSTBACKDROPBRUSH, &useHb, sizeof(useHb));
    wucd::DesktopWindowTarget aaTarget{ nullptr };
    HRESULT hrAaTarget = compDesktopInterop->CreateDesktopWindowTarget(
        aaWnd, FALSE, reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(winrt::put_abi(aaTarget)));
    HRESULT hrAaSetup = S_OK;
    HRESULT hrHbMaskTest = S_OK;
    std::string aaStep = "init";
    int shapeAaPixels = 0;
    int clipAaPixels = 0;
    int shapeNonBlack = 0;
    int clipNonBlack = 0;

    if (SUCCEEDED(hrAaTarget)) {
        try {
            aaStep = "root_bg";
            auto root = compositor.CreateContainerVisual();
            auto bgDark = compositor.CreateSpriteVisual();
            bgDark.Size({ 420.0f, 140.0f });
            bgDark.Brush(compositor.CreateColorBrush(winrt::Windows::UI::Color{ 255, 0, 0, 0 }));
            root.Children().InsertAtTop(bgDark);

            // 24 tracked targets + 24 ShapeVisuals inside CompositionVisualSurface + CompositionMaskBrush
            aaStep = "CreatePathGeometry";
            auto compPath = wuc::CompositionPath(geoIfc);
            auto pathGeo = compositor.CreatePathGeometry(compPath);
            auto whiteBrush = compositor.CreateColorBrush(winrt::Windows::UI::Color{ 255, 255, 255, 255 });

            auto maskTree = compositor.CreateContainerVisual();
            maskTree.Size({ 420.0f, 140.0f });

            std::vector<wuc::ContainerVisual> targets;
            targets.reserve(24);
            for (int i = 0; i < 24; ++i) {
                aaStep = "loop_target_" + std::to_string(i);
                auto t = compositor.CreateContainerVisual();
                float baseX = (i == 0) ? 30.0f : (140.0f + i * 10.0f);
                float baseY = (i == 0) ? 30.0f : 100.0f;
                t.Offset({ baseX, baseY, 0.0f });
                root.Children().InsertAtTop(t);
                targets.push_back(t);

                if (i > 0) {
                    aaStep = "loop_kfa_" + std::to_string(i);
                    auto anim = compositor.CreateVector3KeyFrameAnimation();
                    anim.InsertKeyFrame(0.0f, { baseX, baseY, 0.0f });
                    anim.InsertKeyFrame(0.5f, { baseX + 4.0f, baseY, 0.0f });
                    anim.InsertKeyFrame(1.0f, { baseX, baseY, 0.0f });
                    anim.Duration(std::chrono::milliseconds(600));
                    anim.IterationBehavior(wuc::AnimationIterationBehavior::Forever);
                    t.StartAnimation(L"Offset", anim);
                }

                aaStep = "loop_shape_" + std::to_string(i);
                auto sv = compositor.CreateShapeVisual();
                sv.Size({ 80.0f, 80.0f });
                auto spriteShape = compositor.CreateSpriteShape(pathGeo);
                spriteShape.FillBrush(whiteBrush);
                sv.Shapes().Append(spriteShape);

                aaStep = "loop_expr_" + std::to_string(i);
                auto expr = compositor.CreateExpressionAnimation(L"target.Offset");
                expr.SetReferenceParameter(L"target", t);
                sv.StartAnimation(L"Offset", expr);
                maskTree.Children().InsertAtTop(sv);
            }

            aaStep = "CreateVisualSurface";
            auto visSurf = compositor.CreateVisualSurface();
            visSurf.SourceVisual(maskTree);
            visSurf.SourceSize({ 420.0f, 140.0f });
            auto maskSurfBrush = compositor.CreateSurfaceBrush(visSurf);

            aaStep = "CreateMaskBrush_white";
            auto maskBrush = compositor.CreateMaskBrush();
            maskBrush.Source(whiteBrush);
            maskBrush.Mask(maskSurfBrush);

            // Separately verify whether MaskBrush accepts HostBackdropBrush as Source
            try {
                auto testHbMask = compositor.CreateMaskBrush();
                testHbMask.Source(compositor.CreateHostBackdropBrush());
                testHbMask.Mask(maskSurfBrush);
            } catch (const winrt::hresult_error& e) {
                hrHbMaskTest = e.code();
            }

            aaStep = "leftSprite";
            auto leftSprite = compositor.CreateSpriteVisual();
            leftSprite.Size({ 420.0f, 140.0f });
            leftSprite.Brush(maskBrush);
            root.Children().InsertAtTop(leftSprite);

            // Path B: CompositionGeometricClip on right side (x=220, y=30)
            aaStep = "CreateGeometricClip";
            auto clipSprite = compositor.CreateSpriteVisual();
            clipSprite.Offset({ 220.0f, 30.0f, 0.0f });
            clipSprite.Size({ 80.0f, 80.0f });
            clipSprite.Brush(whiteBrush);
            auto geoClip = compositor.CreateGeometricClip(pathGeo);
            clipSprite.Clip(geoClip);
            root.Children().InsertAtTop(clipSprite);

            aaStep = "Root_attach";
            aaTarget.Root(root);
            pump_messages_ms(300);

            DibCapture cap23{};
            capture_screen_rect(300, 420, 420, 140, cap23);
            auto count_aa = [&](int x0, int y0, int w, int h, int& outNonBlack) {
                int aa = 0;
                outNonBlack = 0;
                for (int y = y0; y < y0 + h; ++y) {
                    for (int x = x0; x < x0 + w; ++x) {
                        double l = px_luma(cap23.pixels[y * cap23.width + x]);
                        if (l > 5.0) ++outNonBlack;
                        if (l > 8.0 && l < 247.0) ++aa;
                    }
                }
                return aa;
            };
            shapeAaPixels = count_aa(30, 30, 28, 28, shapeNonBlack);
            clipAaPixels = count_aa(220, 30, 28, 28, clipNonBlack);
            aaStep = "done";
        } catch (const winrt::hresult_error& e) {
            hrAaSetup = e.code();
        }
    }
    DestroyWindow(aaWnd);

    json << "    \"hr_target\": " << json_escape(hr_hex(hrAaTarget)) << ",\n"
         << "    \"hr_setup\": " << json_escape(hr_hex(hrAaSetup)) << ",\n"
         << "    \"step\": " << json_escape(aaStep) << ",\n"
         << "    \"hr_host_backdrop_in_mask_brush\": " << json_escape(hr_hex(hrHbMaskTest)) << ",\n"
         << "    \"shape_visual_mask_24_expr_aa_pixels\": " << shapeAaPixels << ",\n"
         << "    \"shape_visual_mask_non_black_corner_pixels\": " << shapeNonBlack << ",\n"
         << "    \"geometric_clip_aa_pixels\": " << clipAaPixels << ",\n"
         << "    \"geometric_clip_non_black_corner_pixels\": " << clipNonBlack << "\n";
    json << "  },\n";

    // =========================================================================
    // Test 2.4: Borderless WGC + Child HWND check
    // =========================================================================
    json << "  \"test_2_4_wgc_borderless_and_child_hwnd\": {\n";
    int borderlessStatus = -1;
    HRESULT hrBorderlessReq = S_OK;
    try {
        auto status = wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
        borderlessStatus = static_cast<int>(status);
    } catch (const winrt::hresult_error& e) {
        hrBorderlessReq = e.code();
    }

    HWND wgcWnd = create_probe_window(L"RoundlyDarkProbeWnd", 300, 600, 120, 80,
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    ShowWindow(wgcWnd, SW_SHOWNOACTIVATE);
    pump_messages_ms(100);

    HRESULT hrWgcItem = E_FAIL;
    HRESULT hrWgcSession = E_FAIL;
    HRESULT hrWgcBorderlessSet = E_FAIL;
    bool wgcFrameArrived = false;
    {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{ nullptr };
        hrWgcItem = interop->CreateForWindow(wgcWnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
        if (SUCCEEDED(hrWgcItem) && item) {
            winrt::com_ptr<ID3D11Device> d3dDev;
            D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3dDev.put(), nullptr, nullptr);
            auto dxgiDev = d3dDev.as<IDXGIDevice>();
            winrt::com_ptr<IInspectable> inspDev;
            CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.get(), inspDev.put());
            auto rtDev = inspDev.as<wgdx11::IDirect3DDevice>();
            try {
                auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                    rtDev, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 1, item.Size());
                HANDLE frameEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                pool.FrameArrived([frameEvt](auto const&, auto const&) { SetEvent(frameEvt); });
                auto session = pool.CreateCaptureSession(item);
                hrWgcSession = S_OK;
                try {
                    session.IsBorderRequired(false);
                    hrWgcBorderlessSet = S_OK;
                } catch (const winrt::hresult_error& e) {
                    hrWgcBorderlessSet = e.code();
                }
                session.StartCapture();
                wgcFrameArrived = (WaitForSingleObject(frameEvt, 1000) == WAIT_OBJECT_0);
                CloseHandle(frameEvt);
                session.Close();
                pool.Close();
            } catch (const winrt::hresult_error& e) {
                hrWgcSession = e.code();
            }
        }
    }
    DestroyWindow(wgcWnd);

    // Child HWND under Progman check
    HWND progman = FindWindowW(L"Progman", nullptr);
    HWND childWallpaper = nullptr;
    std::wstring childClass;
    if (progman) {
        childWallpaper = FindWindowExW(progman, nullptr, L"WPEVideoWallpaper", nullptr);
        if (!childWallpaper) {
            childWallpaper = FindWindowExW(progman, nullptr, L"WorkerW", nullptr);
        }
        if (childWallpaper) {
            wchar_t cls[128]{};
            GetClassNameW(childWallpaper, cls, 128);
            childClass = cls;
        }
    }
    HRESULT hrChildWgc = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    if (childWallpaper) {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem childItem{ nullptr };
        hrChildWgc = interop->CreateForWindow(childWallpaper, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(childItem));
    }

    json << "    \"borderless_request_hr\": " << json_escape(hr_hex(hrBorderlessReq)) << ",\n"
         << "    \"borderless_status_enum\": " << borderlessStatus << ",\n"
         << "    \"top_level_create_for_window_hr\": " << json_escape(hr_hex(hrWgcItem)) << ",\n"
         << "    \"session_create_hr\": " << json_escape(hr_hex(hrWgcSession)) << ",\n"
         << "    \"is_border_required_false_hr\": " << json_escape(hr_hex(hrWgcBorderlessSet)) << ",\n"
         << "    \"frame_arrived\": " << (wgcFrameArrived ? "true" : "false") << ",\n"
         << "    \"progman_child_class\": " << json_escape(childClass) << ",\n"
         << "    \"child_hwnd_create_for_window_hr\": " << json_escape(hr_hex(hrChildWgc)) << "\n";
    json << "  },\n";

    // =========================================================================
    // Test 2.5: IDesktopWallpaper + Live Wallpaper detection
    // =========================================================================
    json << "  \"test_2_5_desktop_wallpaper\": {\n";
    winrt::com_ptr<IDesktopWallpaper> dw;
    HRESULT hrDw = CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(dw.put()));
    DESKTOP_WALLPAPER_POSITION wpPos = DWPOS_FILL;
    UINT monCount = 0;
    json << "    \"co_create_hr\": " << json_escape(hr_hex(hrDw)) << ",\n";
    if (SUCCEEDED(hrDw) && dw) {
        dw->GetPosition(&wpPos);
        dw->GetMonitorDevicePathCount(&monCount);
        json << "    \"position_enum\": " << static_cast<int>(wpPos) << ",\n";
        json << "    \"monitor_count\": " << monCount << ",\n";
        json << "    \"monitors\": [\n";
        for (UINT i = 0; i < monCount; ++i) {
            LPWSTR monId = nullptr;
            LPWSTR wpPath = nullptr;
            RECT r{};
            if (SUCCEEDED(dw->GetMonitorDevicePathAt(i, &monId))) {
                dw->GetMonitorRECT(monId, &r);
                dw->GetWallpaper(monId, &wpPath);
            }
            if (i > 0) json << ",\n";
            json << "      {\"index\": " << i
                 << ", \"id\": " << json_escape(monId ? monId : L"")
                 << ", \"wallpaper\": " << json_escape(wpPath ? wpPath : L"")
                 << ", \"rect\": [" << r.left << "," << r.top << "," << r.right << "," << r.bottom << "]}";
            if (wpPath) CoTaskMemFree(wpPath);
            if (monId) CoTaskMemFree(monId);
        }
        json << "\n    ],\n";
    } else {
        json << "    \"monitors\": [],\n";
    }
    json << "    \"live_wallpaper_detected_under_progman\": " << (childWallpaper && childClass == L"WPEVideoWallpaper" ? "true" : "false") << "\n";
    json << "  }\n";
    json << "}\n";

    std::wstring outPath = get_exe_dir() + L"\\gfx_probe_report.json";
    write_text_file_utf8(outPath, json.str());
    wprintf(L"gfx_probe completed. Report: %s\n", outPath.c_str());
    return 0;
}
