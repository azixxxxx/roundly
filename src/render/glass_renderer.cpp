#include "glass_renderer.h"
#include "roundly_glass_embedded.h"
#include "roundly_visual_constants.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace roundly::render {

namespace {

void module_anchor() {}

std::wstring get_module_dir(HMODULE mod) {
    wchar_t path[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L".";
    std::wstring s(path, n);
    auto pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : s.substr(0, pos);
}

std::wstring get_current_module_dir() {
    HMODULE hMod = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&module_anchor),
            &hMod) && hMod) {
        return get_module_dir(hMod);
    }
    return get_module_dir(nullptr);
}

bool file_exists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool query_file_stamp(const std::wstring& path, uint64_t& outWriteTime, uint64_t& outSize) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    outWriteTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                   static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
              static_cast<uint64_t>(fad.nFileSizeLow);
    return true;
}

struct CachedShaderProgram {
    std::vector<uint8_t> vsBytecode;
    std::vector<uint8_t> psBytecode;
    bool fromFile = false;
    std::wstring shaderSource;
    uint64_t fileLastWrite = 0;
    uint64_t fileSize = 0;
};

std::wstring find_shader_file() {
    const std::wstring modDir = get_current_module_dir();
    const std::wstring exeDir = get_module_dir(nullptr);

    const std::wstring candidates[] = {
        modDir + L"\\shaders\\roundly_glass.hlsl",
        modDir + L"\\roundly_glass.hlsl",
        exeDir + L"\\shaders\\roundly_glass.hlsl",
        exeDir + L"\\roundly_glass.hlsl",
        modDir + L"\\..\\shaders\\roundly_glass.hlsl",
        exeDir + L"\\..\\shaders\\roundly_glass.hlsl",
        L"src\\render\\shaders\\roundly_glass.hlsl"
    };

    for (const auto& c : candidates) {
        if (file_exists(c)) {
            return c;
        }
    }
    return {};
}

bool contains_case_insensitive(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty()) return true;
    std::wstring h = haystack;
    std::wstring n = needle;
    for (wchar_t& ch : h) ch = static_cast<wchar_t>(std::towlower(ch));
    for (wchar_t& ch : n) ch = static_cast<wchar_t>(std::towlower(ch));
    return h.find(n) != std::wstring::npos;
}

float resolve_element_radius(const ElementStyleParams& elem, float w, float h, float uiScale = 1.0f) {
    const float maxR = std::min(w, h) * 0.5f;
    switch (static_cast<ElementShapeKind>(elem.shape)) {
        case ElementShapeKind::Circle:
            return maxR;
        case ElementShapeKind::Square:
            return 0.0f;
        case ElementShapeKind::Capsule:
            return maxR;
        case ElementShapeKind::Squircle:
        case ElementShapeKind::Default:
        default:
            return std::clamp(elem.cornerRadius * uiScale, 0.0f, maxR);
    }
}

float resolve_element_exp(const ElementStyleParams& elem, float fallbackExp) {
    switch (static_cast<ElementShapeKind>(elem.shape)) {
        case ElementShapeKind::Circle:
        case ElementShapeKind::Capsule:
        case ElementShapeKind::Square:
            return 2.0f;
        case ElementShapeKind::Squircle:
            return std::max(elem.squircleExp, 2.0f);
        case ElementShapeKind::Default:
        default:
            return std::max(fallbackExp, 2.0f);
    }
}

} // namespace

HRESULT GlassRenderer::SelectPreferredAdapter(
    winrt::com_ptr<IDXGIAdapter1>& outAdapter,
    DXGI_ADAPTER_DESC1* outDesc) {
    winrt::com_ptr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.put()));
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIAdapter1> intelAdapter;
    DXGI_ADAPTER_DESC1 intelDesc{};
    winrt::com_ptr<IDXGIAdapter1> firstHardwareAdapter;
    DXGI_ADAPTER_DESC1 firstHardwareDesc{};

    for (UINT i = 0;; ++i) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, adapter.put()) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) {
            continue;
        }

        // Skip Microsoft Basic Render Driver / software adapters
        const bool isSoftware =
            ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
            (desc.VendorId == 0x1414u) ||
            contains_case_insensitive(desc.Description, L"Basic Render Driver");
        if (isSoftware) {
            continue;
        }

        if (!firstHardwareAdapter) {
            firstHardwareAdapter = adapter;
            firstHardwareDesc = desc;
        }

        // Prefer Intel hardware GPU (iGPU driving the display, avoids waking discrete dGPU)
        const bool isIntel = (desc.VendorId == 0x8086u) || contains_case_insensitive(desc.Description, L"Intel");
        if (isIntel && !intelAdapter) {
            intelAdapter = adapter;
            intelDesc = desc;
        }
    }

    if (intelAdapter) {
        outAdapter = std::move(intelAdapter);
        if (outDesc) *outDesc = intelDesc;
        return S_OK;
    }
    if (firstHardwareAdapter) {
        outAdapter = std::move(firstHardwareAdapter);
        if (outDesc) *outDesc = firstHardwareDesc;
        return S_OK;
    }
    return DXGI_ERROR_NOT_FOUND;
}

void GlassRenderer::InspectCreatedDeviceAdapter(
    ID3D11Device* device,
    winrt::com_ptr<IDXGIAdapter1>& outAdapter,
    std::wstring& outAdapterName,
    bool& outIsSoftware) {
    outAdapter = nullptr;
    outAdapterName = L"Default Hardware Adapter";
    outIsSoftware = false;
    if (!device) {
        return;
    }

    winrt::com_ptr<IDXGIDevice> dxgiDev;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(dxgiDev.put()))) || !dxgiDev) {
        return;
    }
    winrt::com_ptr<IDXGIAdapter> baseAdapter;
    if (FAILED(dxgiDev->GetAdapter(baseAdapter.put())) || !baseAdapter) {
        return;
    }
    winrt::com_ptr<IDXGIAdapter1> adapter1;
    if (FAILED(baseAdapter->QueryInterface(IID_PPV_ARGS(adapter1.put()))) || !adapter1) {
        return;
    }

    DXGI_ADAPTER_DESC1 actualDesc{};
    if (FAILED(adapter1->GetDesc1(&actualDesc))) {
        return;
    }
    outAdapter = std::move(adapter1);
    outAdapterName = actualDesc.Description;
    outIsSoftware =
        ((actualDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
        (actualDesc.VendorId == 0x1414u) ||
        contains_case_insensitive(actualDesc.Description, L"Basic Render Driver") ||
        contains_case_insensitive(actualDesc.Description, L"WARP");
}

HRESULT GlassRenderer::InitializeDeviceAndPipeline(bool forceEmbeddedShader) {
    Shutdown();
    m_isSoftwareAdapter = false;

    DXGI_ADAPTER_DESC1 desc{};
    HRESULT hr = SelectPreferredAdapter(m_adapter, &desc);

    D3D_FEATURE_LEVEL flOut{};
    const D3D_FEATURE_LEVEL flReq[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    const UINT createFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

    if (SUCCEEDED(hr) && m_adapter) {
        m_adapterName = desc.Description;
        m_isSoftwareAdapter =
            ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
            (desc.VendorId == 0x1414u);
        hr = D3D11CreateDevice(
            m_adapter.get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            createFlags,
            flReq,
            static_cast<UINT>(std::size(flReq)),
            D3D11_SDK_VERSION,
            m_device.put(),
            &flOut,
            m_context.put());
    }

    if (FAILED(hr) || !m_device) {
        // Fallback to default hardware driver, then WARP only as last resort
        m_adapter = nullptr;
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            createFlags,
            flReq,
            static_cast<UINT>(std::size(flReq)),
            D3D11_SDK_VERSION,
            m_device.put(),
            &flOut,
            m_context.put());
        if (SUCCEEDED(hr)) {
            InspectCreatedDeviceAdapter(m_device.get(), m_adapter, m_adapterName, m_isSoftwareAdapter);
        } else {
            hr = D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_WARP,
                nullptr,
                createFlags,
                flReq,
                static_cast<UINT>(std::size(flReq)),
                D3D11_SDK_VERSION,
                m_device.put(),
                &flOut,
                m_context.put());
            if (FAILED(hr)) return hr;
            m_adapterName = L"WARP Fallback";
            m_isSoftwareAdapter = true;
        }
    }

    hr = CompileShaders(forceEmbeddedShader);
    if (FAILED(hr)) return hr;

    hr = CreatePipelineResources();
    if (FAILED(hr)) return hr;

    m_startTickMs = GetTickCount64();
    return S_OK;
}

HRESULT GlassRenderer::CompileShaders(bool forceEmbeddedShader) {
    static std::mutex s_cacheMutex;
    static std::unordered_map<std::wstring, std::shared_ptr<const CachedShaderProgram>> s_shaderCache;

    const std::wstring shaderPath = forceEmbeddedShader ? std::wstring() : find_shader_file();
    const std::wstring cacheKey = shaderPath.empty() ? std::wstring(L"<embedded>") : shaderPath;
    uint64_t diskWrite = 0;
    uint64_t diskSize = 0;
    const bool haveDiskStamp = !shaderPath.empty() && query_file_stamp(shaderPath, diskWrite, diskSize);

    std::shared_ptr<const CachedShaderProgram> program;
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        auto it = s_shaderCache.find(cacheKey);
        if (it != s_shaderCache.end() && it->second) {
            const CachedShaderProgram& cached = *it->second;
            const bool stampMatches =
                !cached.fromFile ||
                (haveDiskStamp && cached.fileLastWrite == diskWrite && cached.fileSize == diskSize);
            if (stampMatches && !cached.vsBytecode.empty() && !cached.psBytecode.empty()) {
                program = it->second;
            }
        }

        if (!program) {
            winrt::com_ptr<ID3DBlob> vsBlob;
            winrt::com_ptr<ID3DBlob> psBlob;
            winrt::com_ptr<ID3DBlob> errBlob;

            const UINT compileFlags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
            HRESULT hrVs = E_FAIL;
            HRESULT hrPs = E_FAIL;
            bool fromFile = false;
            std::wstring shaderSource;

            if (!shaderPath.empty()) {
                hrVs = D3DCompileFromFile(
                    shaderPath.c_str(), nullptr, nullptr, "VSMain", "vs_5_0",
                    compileFlags, 0, vsBlob.put(), errBlob.put());
                hrPs = D3DCompileFromFile(
                    shaderPath.c_str(), nullptr, nullptr, "PSMain", "ps_5_0",
                    compileFlags, 0, psBlob.put(), errBlob.put());
                if (SUCCEEDED(hrVs) && SUCCEEDED(hrPs) && vsBlob && psBlob) {
                    fromFile = true;
                    shaderSource = shaderPath;
                }
            }

            if (!fromFile) {
                if (cacheKey != L"<embedded>") {
                    auto embIt = s_shaderCache.find(L"<embedded>");
                    if (embIt != s_shaderCache.end() && embIt->second &&
                        !embIt->second->vsBytecode.empty() && !embIt->second->psBytecode.empty()) {
                        program = embIt->second;
                    }
                }

                if (!program) {
                    vsBlob = nullptr;
                    psBlob = nullptr;
                    errBlob = nullptr;

                    const char* src = kEmbeddedRoundlyGlassHlsl;
                    const size_t srcLen = std::strlen(src);
                    hrVs = D3DCompile(
                        src, srcLen, "roundly_glass_embedded.hlsl", nullptr, nullptr,
                        "VSMain", "vs_5_0", compileFlags, 0, vsBlob.put(), errBlob.put());
                    if (FAILED(hrVs) || !vsBlob) {
                        return FAILED(hrVs) ? hrVs : E_FAIL;
                    }

                    hrPs = D3DCompile(
                        src, srcLen, "roundly_glass_embedded.hlsl", nullptr, nullptr,
                        "PSMain", "ps_5_0", compileFlags, 0, psBlob.put(), errBlob.put());
                    if (FAILED(hrPs) || !psBlob) {
                        return FAILED(hrPs) ? hrPs : E_FAIL;
                    }

                    shaderSource = L"<embedded>";
                }
            }

            if (!program) {
                auto entry = std::make_shared<CachedShaderProgram>();
                const auto* vsPtr = static_cast<const uint8_t*>(vsBlob->GetBufferPointer());
                const auto* psPtr = static_cast<const uint8_t*>(psBlob->GetBufferPointer());
                entry->vsBytecode.assign(vsPtr, vsPtr + vsBlob->GetBufferSize());
                entry->psBytecode.assign(psPtr, psPtr + psBlob->GetBufferSize());
                entry->fromFile = fromFile;
                entry->shaderSource = std::move(shaderSource);
                entry->fileLastWrite = fromFile ? diskWrite : 0;
                entry->fileSize = fromFile ? diskSize : 0;
                s_shaderCache[fromFile ? cacheKey : std::wstring(L"<embedded>")] = entry;
                program = std::move(entry);
            }
        }
    }

    m_shaderFromFile = program->fromFile;
    m_shaderSource = program->shaderSource;

    HRESULT hr = m_device->CreateVertexShader(
        program->vsBytecode.data(), program->vsBytecode.size(), nullptr, m_vs.put());
    if (FAILED(hr)) return hr;

    hr = m_device->CreatePixelShader(
        program->psBytecode.data(), program->psBytecode.size(), nullptr, m_ps.put());
    return hr;
}

HRESULT GlassRenderer::CreatePipelineResources() {
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(GlassParamsGpu);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT hr = m_device->CreateBuffer(&cbd, nullptr, m_constantBuffer.put());
    if (FAILED(hr)) return hr;

    D3D11_BUFFER_DESC sbd{};
    sbd.ByteWidth = static_cast<UINT>(kMaxShapes * sizeof(GlassShapeGpu));
    sbd.Usage = D3D11_USAGE_DYNAMIC;
    sbd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    sbd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    sbd.StructureByteStride = sizeof(GlassShapeGpu);
    hr = m_device->CreateBuffer(&sbd, nullptr, m_shapeBuffer.put());
    if (FAILED(hr)) return hr;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = DXGI_FORMAT_UNKNOWN;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srvd.Buffer.FirstElement = 0;
    srvd.Buffer.NumElements = kMaxShapes;
    hr = m_device->CreateShaderResourceView(m_shapeBuffer.get(), &srvd, m_shapeSrv.put());
    if (FAILED(hr)) return hr;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxAnisotropy = 1;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MinLOD = 0.0f;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    hr = m_device->CreateSamplerState(&sd, m_sampler.put());
    if (FAILED(hr)) return hr;

    for (uint32_t i = 0; i < kQuerySlots; ++i) {
        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        hr = m_device->CreateQuery(&qd, m_queries[i].disjoint.put());
        if (FAILED(hr)) return hr;
        qd.Query = D3D11_QUERY_TIMESTAMP;
        hr = m_device->CreateQuery(&qd, m_queries[i].start.put());
        if (FAILED(hr)) return hr;
        hr = m_device->CreateQuery(&qd, m_queries[i].end.put());
        if (FAILED(hr)) return hr;
        m_queries[i].inFlight = false;
    }

    return S_OK;
}

HRESULT GlassRenderer::CreateRenderTargetViewFromSwapChain() {
    m_rtv = nullptr;
    if (!m_swapChain) return E_UNEXPECTED;
    winrt::com_ptr<ID3D11Texture2D> backBuf;
    HRESULT hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuf.put()));
    if (FAILED(hr)) return hr;
    return m_device->CreateRenderTargetView(backBuf.get(), nullptr, m_rtv.put());
}

HRESULT GlassRenderer::CreateOffscreenTarget(uint32_t widthPx, uint32_t heightPx) {
    m_rtv = nullptr;
    m_offscreenTex = nullptr;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = std::max(1u, widthPx);
    td.Height = std::max(1u, heightPx);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, m_offscreenTex.put());
    if (FAILED(hr)) return hr;
    return m_device->CreateRenderTargetView(m_offscreenTex.get(), nullptr, m_rtv.put());
}

HRESULT GlassRenderer::InitializeComposition(uint32_t widthPx, uint32_t heightPx, bool forceEmbeddedShader) {
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);

    HRESULT hr = InitializeDeviceAndPipeline(forceEmbeddedShader);
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIDevice> dxgiDev = m_device.try_as<IDXGIDevice>();
    if (!dxgiDev) return E_NOINTERFACE;

    winrt::com_ptr<IDXGIAdapter> dxgiAdapter;
    hr = dxgiDev->GetAdapter(dxgiAdapter.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIFactory2> factory2;
    hr = dxgiAdapter->GetParent(IID_PPV_ARGS(factory2.put()));
    if (FAILED(hr)) return hr;

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = widthPx;
    scd.Height = heightPx;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    hr = factory2->CreateSwapChainForComposition(m_device.get(), &scd, nullptr, m_swapChain.put());
    if (SUCCEEDED(hr)) {
        m_mode = RenderTargetMode::CompositionSwapChain;
        m_width = widthPx;
        m_height = heightPx;
        hr = CreateRenderTargetViewFromSwapChain();
    } else {
        // Headless fallback if composition swapchain cannot be created in current session
        m_mode = RenderTargetMode::OffscreenTexture;
        m_width = widthPx;
        m_height = heightPx;
        hr = CreateOffscreenTarget(widthPx, heightPx);
    }
    if (FAILED(hr)) return hr;

    hr = LoadSyntheticBackdrop();
    if (FAILED(hr)) return hr;

    SetConfigForPreview(make_preset_config(0));
    return S_OK;
}

HRESULT GlassRenderer::InitializeForSurfaceHandle(
    HANDLE dcompSurfaceHandle,
    uint32_t widthPx,
    uint32_t heightPx,
    bool forceEmbeddedShader) {
    if (!dcompSurfaceHandle) return E_INVALIDARG;
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);

    HRESULT hr = InitializeDeviceAndPipeline(forceEmbeddedShader);
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIDevice> dxgiDev = m_device.try_as<IDXGIDevice>();
    if (!dxgiDev) return E_NOINTERFACE;

    winrt::com_ptr<IDXGIAdapter> dxgiAdapter;
    hr = dxgiDev->GetAdapter(dxgiAdapter.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIFactory2> factory2;
    hr = dxgiAdapter->GetParent(IID_PPV_ARGS(factory2.put()));
    if (FAILED(hr)) return hr;

    auto factoryMedia = factory2.try_as<IDXGIFactoryMedia>();
    if (!factoryMedia) return E_NOINTERFACE;

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = widthPx;
    scd.Height = heightPx;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    hr = factoryMedia->CreateSwapChainForCompositionSurfaceHandle(
        m_device.get(), dcompSurfaceHandle, &scd, nullptr, m_swapChain.put());
    if (FAILED(hr)) return hr;

    m_mode = RenderTargetMode::SurfaceHandleSwapChain;
    m_width = widthPx;
    m_height = heightPx;

    hr = CreateRenderTargetViewFromSwapChain();
    if (FAILED(hr)) return hr;

    return LoadSyntheticBackdrop();
}

HRESULT GlassRenderer::InitializeWithSharedDevice(
    IDXGIAdapter1* adapter,
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const std::wstring& adapterName,
    HANDLE dcompSurfaceHandle,
    uint32_t widthPx,
    uint32_t heightPx,
    bool forceEmbeddedShader) {
    if (!device || !context || !dcompSurfaceHandle) return E_INVALIDARG;
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);

    Shutdown();
    m_ownsDevice = false;
    m_adapter.copy_from(adapter);
    m_device.copy_from(device);
    m_context.copy_from(context);
    m_adapterName = adapterName;
    m_isSoftwareAdapter = contains_case_insensitive(adapterName, L"WARP") ||
        contains_case_insensitive(adapterName, L"Basic Render Driver");
    if (adapter) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            m_isSoftwareAdapter = m_isSoftwareAdapter ||
                ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
                (desc.VendorId == 0x1414u);
        }
    }
    m_startTickMs = GetTickCount64();

    HRESULT hr = CompileShaders(forceEmbeddedShader);
    if (FAILED(hr)) return hr;

    hr = CreatePipelineResources();
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIDevice> dxgiDev = m_device.try_as<IDXGIDevice>();
    if (!dxgiDev) return E_NOINTERFACE;

    winrt::com_ptr<IDXGIAdapter> dxgiAdapter;
    hr = dxgiDev->GetAdapter(dxgiAdapter.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIFactory2> factory2;
    hr = dxgiAdapter->GetParent(IID_PPV_ARGS(factory2.put()));
    if (FAILED(hr)) return hr;

    auto factoryMedia = factory2.try_as<IDXGIFactoryMedia>();
    if (!factoryMedia) return E_NOINTERFACE;

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = widthPx;
    scd.Height = heightPx;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    hr = factoryMedia->CreateSwapChainForCompositionSurfaceHandle(
        m_device.get(), dcompSurfaceHandle, &scd, nullptr, m_swapChain.put());
    if (FAILED(hr)) return hr;

    m_mode = RenderTargetMode::SurfaceHandleSwapChain;
    m_width = widthPx;
    m_height = heightPx;

    hr = CreateRenderTargetViewFromSwapChain();
    if (FAILED(hr)) return hr;

    return LoadSyntheticBackdrop();
}

HRESULT GlassRenderer::InitializeOffscreenWithSharedDevice(
    IDXGIAdapter1* adapter,
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const std::wstring& adapterName,
    uint32_t widthPx,
    uint32_t heightPx,
    bool forceEmbeddedShader) {
    if (!device || !context) return E_INVALIDARG;
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);

    Shutdown();
    m_ownsDevice = false;
    m_adapter.copy_from(adapter);
    m_device.copy_from(device);
    m_context.copy_from(context);
    m_adapterName = adapterName;
    m_isSoftwareAdapter = contains_case_insensitive(adapterName, L"WARP") ||
        contains_case_insensitive(adapterName, L"Basic Render Driver");
    if (adapter) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            m_isSoftwareAdapter = m_isSoftwareAdapter ||
                ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
                (desc.VendorId == 0x1414u);
        }
    }
    m_startTickMs = GetTickCount64();

    HRESULT hr = CompileShaders(forceEmbeddedShader);
    if (FAILED(hr)) return hr;

    hr = CreatePipelineResources();
    if (FAILED(hr)) return hr;

    m_mode = RenderTargetMode::OffscreenTexture;
    m_width = widthPx;
    m_height = heightPx;

    hr = CreateOffscreenTarget(widthPx, heightPx);
    if (FAILED(hr)) return hr;

    return LoadSyntheticBackdrop();
}

HRESULT GlassRenderer::InitializeOffscreen(uint32_t widthPx, uint32_t heightPx, bool forceEmbeddedShader) {
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);

    HRESULT hr = InitializeDeviceAndPipeline(forceEmbeddedShader);
    if (FAILED(hr)) return hr;

    m_mode = RenderTargetMode::OffscreenTexture;
    m_width = widthPx;
    m_height = heightPx;

    hr = CreateOffscreenTarget(widthPx, heightPx);
    if (FAILED(hr)) return hr;

    return LoadSyntheticBackdrop();
}

RenderTier GlassRenderer::EvaluateAutoTierPolicy(const AutoTierInput& in) noexcept {
    if (in.forcedTier != RenderTier::Auto) {
        return in.forcedTier;
    }
    if (in.preferredTier != RenderTier::Auto) {
        if (in.batterySaverActive &&
            (in.preferredTier == RenderTier::T2_BakedExact || in.preferredTier == RenderTier::T3_LiveExact)) {
            return RenderTier::T1_CompositionLive;
        }
        return in.preferredTier;
    }
    if (in.isSoftwareAdapter ||
        in.liveWallpaperDetected ||
        !in.hasStaticWallpaperImage ||
        in.batterySaverActive ||
        in.startupBenchAvgMs > in.maxBudgetPerMonitorMs) {
        return RenderTier::T1_CompositionLive;
    }
    return RenderTier::T2_BakedExact;
}

HRESULT GlassRenderer::RunStartupMiniBenchmark(uint32_t frameCount, double& outAvgGpuMs) {
    outAvgGpuMs = 0.0;
    if (!m_device || !m_context || !m_rtv) return E_UNEXPECTED;
    const uint32_t iters = std::max(1u, frameCount);

    const auto savedShapes = m_shapesGpu;
    const auto savedMat = m_material;
    const bool savedSync = m_syncGpuQueries;
    const float w = static_cast<float>(std::max(64u, m_width));
    const float h = static_cast<float>(std::max(16u, m_height));

    const float sx = w / 2880.0f;
    const float sy = h / 96.0f;
    std::vector<RoundlyShapeRect> benchShapes(24);
    benchShapes[0] = RoundlyShapeRect{ 24.0f * sx, 8.0f * sy, 260.0f * sx, 80.0f * sy, 40.0f * sy, 2.0f, 1u, 0u };
    benchShapes[1] = RoundlyShapeRect{ 720.0f * sx, 8.0f * sy, 1440.0f * sx, 80.0f * sy, 26.0f * sy, 4.2f, 2u, 0u };
    benchShapes[2] = RoundlyShapeRect{ 2460.0f * sx, 8.0f * sy, 396.0f * sx, 80.0f * sy, 40.0f * sy, 2.0f, 3u, 0u };
    for (uint32_t i = 0; i < 21u; ++i) {
        const float x = (750.0f + static_cast<float>(i) * 66.0f) * sx;
        benchShapes[3u + i] = RoundlyShapeRect{
            x,
            16.0f * sy,
            56.0f * sx,
            64.0f * sy,
            ((i % 3u) == 0u ? 28.0f : 18.0f) * sy,
            ((i % 2u) == 0u) ? 4.2f : 2.0f,
            2u,
            (i == 7u) ? 1u : 0u
        };
    }

    SetShapes(benchShapes.data(), static_cast<uint32_t>(benchShapes.size()));
    SetMaterial(make_material_ios26());

    // Clear any pre-existing queries, warm PSO cache & iGPU DVFS clock with 8 pipelined frames,
    // then collect real GPU timestamps from `iters` post-warmup frames via FlushGpuQueries.
    std::vector<double> discard;
    FlushGpuQueries(discard);

    SetSyncGpuQueries(false);
    HRESULT hr = S_OK;
    for (int wIdx = 0; wIdx < 8; ++wIdx) {
        hr = RenderFrame(nullptr, false);
        if (FAILED(hr)) break;
    }
    discard.clear();
    FlushGpuQueries(discard);

    SetSyncGpuQueries(true);
    std::vector<double> measuredMs;
    measuredMs.reserve(iters);
    if (SUCCEEDED(hr)) {
        for (uint32_t i = 0; i < iters; ++i) {
            hr = RenderFrame(nullptr, false);
            if (FAILED(hr)) break;
            if (((i + 1u) % kQuerySlots) == 0u || (i + 1u) == iters) {
                FlushGpuQueries(measuredMs);
            }
        }
    }

    std::vector<double> positive;
    positive.reserve(measuredMs.size());
    for (double d : measuredMs) {
        if (d > 0.0) {
            positive.push_back(d);
        }
    }

    SetSyncGpuQueries(savedSync);
    m_shapesGpu = savedShapes;
    m_shapesDirty = true;
    m_material = savedMat;

    if (FAILED(hr)) return hr;
    if (!positive.empty()) {
        // Median of post-warmup samples prevents a single DWM preemption spike on iGPU from downgrading tier
        std::sort(positive.begin(), positive.end());
        outAvgGpuMs = positive[positive.size() / 2];
    }
    return S_OK;
}

bool GlassRenderer::IsDeviceLostHr(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_DEVICE_REMOVED ||
           hr == DXGI_ERROR_DEVICE_RESET ||
           hr == DXGI_ERROR_DEVICE_HUNG ||
           hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

void GlassRenderer::RecordIfDeviceLost(HRESULT hr) noexcept {
    if (!IsDeviceLostHr(hr)) return;
    m_deviceLost = true;
    m_deviceRemovedReason = m_device ? m_device->GetDeviceRemovedReason() : hr;
}

void GlassRenderer::Shutdown() {
    if (m_ownsDevice && m_context) {
        m_context->ClearState();
        m_context->Flush();
    }
    for (auto& q : m_queries) {
        q.disjoint = nullptr;
        q.start = nullptr;
        q.end = nullptr;
        q.inFlight = false;
    }
    m_prevBackdropSrv = nullptr;
    m_crossfadeAlpha = 1.0f;
    m_activeBlurredSrv = nullptr;
    m_activeBackdropSrv = nullptr;
    m_wallpaper = {};
    m_sampler = nullptr;
    m_shapeSrv = nullptr;
    m_shapeBuffer = nullptr;
    m_constantBuffer = nullptr;
    m_ps = nullptr;
    m_vs = nullptr;
    m_rtv = nullptr;
    m_offscreenTex = nullptr;
    m_swapChain = nullptr;
    m_context = nullptr;
    m_device = nullptr;
    m_adapter = nullptr;
    m_ownsDevice = true;
    m_mode = RenderTargetMode::None;
    m_width = 0;
    m_height = 0;
    m_frameCounter = 0;
    m_previewEdge = TaskbarEdge::Bottom;
    m_lastGpuMs = 0.0f;
    m_hasValidGpuMs = false;
    m_deviceLost = false;
    m_deviceRemovedReason = S_OK;
}

HRESULT GlassRenderer::Resize(uint32_t widthPx, uint32_t heightPx) {
    if (!m_device || !m_context) return E_UNEXPECTED;
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);
    if (widthPx == m_width && heightPx == m_height) {
        return S_OK;
    }

    ID3D11RenderTargetView* nullRtv = nullptr;
    m_context->OMSetRenderTargets(1, &nullRtv, nullptr);
    m_rtv = nullptr;

    HRESULT hr = S_OK;
    if (m_swapChain) {
        hr = m_swapChain->ResizeBuffers(2, widthPx, heightPx, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        if (FAILED(hr)) {
            RecordIfDeviceLost(hr);
            return hr;
        }
        m_width = widthPx;
        m_height = heightPx;
        hr = CreateRenderTargetViewFromSwapChain();
    } else {
        m_width = widthPx;
        m_height = heightPx;
        hr = CreateOffscreenTarget(widthPx, heightPx);
    }

    if (FAILED(hr)) {
        RecordIfDeviceLost(hr);
    }
    if (SUCCEEDED(hr) && m_hasPreviewConfig) {
        std::vector<RoundlyShapeRect> shapes;
        BuildPreviewShapes(m_previewConfig, m_width, m_height, shapes, m_previewEdge);
        SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
    }
    return hr;
}

void GlassRenderer::SetMaterial(const GlassMaterialParams& material) {
    m_material = material;
}

void GlassRenderer::SetCursor(float x, float y) {
    m_cursorX = x;
    m_cursorY = y;
}

void GlassRenderer::SetShapes(const RoundlyShapeRect* shapes, uint32_t count) {
    const uint32_t clamped = std::min(count, kMaxShapes);
    m_shapesGpu.clear();
    m_shapesGpu.reserve(clamped);

    if (shapes && clamped > 0) {
        // Stable-sort by groupId so contiguous runs in HLSL evalSceneSdf smooth-min accurately per island group
        std::vector<uint32_t> indices(clamped);
        for (uint32_t i = 0; i < clamped; ++i) indices[i] = i;
        std::stable_sort(indices.begin(), indices.end(), [&](uint32_t a, uint32_t b) {
            return shapes[a].groupId < shapes[b].groupId;
        });

        for (uint32_t idx : indices) {
            const RoundlyShapeRect& s = shapes[idx];
            GlassShapeGpu g{};
            g.rect[0] = s.x;
            g.rect[1] = s.y;
            g.rect[2] = s.w;
            g.rect[3] = s.h;
            g.cornerRadius = s.cornerRadius;
            g.squircleExp = (s.squircleExp >= 2.0f) ? s.squircleExp : 2.0f;
            g.groupId = static_cast<float>(s.groupId);
            g.flags = static_cast<float>(s.flags);
            m_shapesGpu.push_back(g);
        }
    }

    m_shapesDirty = true;
}

void GlassRenderer::SetLayoutFrame(const RoundlyLayoutFrame& frame) {
    m_hasPreviewConfig = false;
    m_dpi = (frame.dpi > 0) ? frame.dpi : 96u;
    m_cursorX = frame.cursorX;
    m_cursorY = frame.cursorY;
    SetShapes(frame.shapes, frame.shapeCount);
}

void GlassRenderer::SetPreviewEdge(TaskbarEdge edge) {
    const uint32_t raw = static_cast<uint32_t>(edge);
    m_previewEdge = (raw <= static_cast<uint32_t>(TaskbarEdge::Bottom)) ? edge : TaskbarEdge::Bottom;
    if (m_hasPreviewConfig && m_width > 0 && m_height > 0) {
        std::vector<RoundlyShapeRect> shapes;
        BuildPreviewShapes(m_previewConfig, m_width, m_height, shapes, m_previewEdge);
        SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
    }
}

void GlassRenderer::SetConfigForPreview(const RoundlyConfigSnapshot& cfg) {
    m_previewConfig = cfg;
    m_hasPreviewConfig = true;
    m_material = cfg.baseMaterial;
    std::vector<RoundlyShapeRect> shapes;
    BuildPreviewShapes(cfg, m_width, m_height, shapes, m_previewEdge);
    SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
}

void GlassRenderer::BuildPreviewShapes(
    const RoundlyConfigSnapshot& cfg,
    uint32_t widthPx,
    uint32_t heightPx,
    std::vector<RoundlyShapeRect>& outShapes,
    TaskbarEdge edge) {
    outShapes.clear();
    if (widthPx == 0 || heightPx == 0) return;

    const float W = static_cast<float>(widthPx);
    const float H = static_cast<float>(heightPx);
    const LayoutGeometryParams& lay = cfg.baseLayout;
    const LayoutMode mode = static_cast<LayoutMode>(lay.mode);
    const bool vertical = (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right);
    const float mainLen = vertical ? H : W;
    const float crossLen = vertical ? W : H;

    float sizeFactor = 1.0f;
    switch (static_cast<TaskbarSizeMode>(lay.sizeMode)) {
        case TaskbarSizeMode::Compact:  sizeFactor = 0.84f; break;
        case TaskbarSizeMode::Spacious: sizeFactor = 1.16f; break;
        case TaskbarSizeMode::Custom:   sizeFactor = std::clamp(lay.customThicknessPx / 48.0f, 0.72f, 1.38f); break;
        case TaskbarSizeMode::Standard:
        default:                        sizeFactor = 1.0f; break;
    }

    const float baseThick = vertical
        ? std::clamp(std::min(W, H) * 0.165f, 28.0f, 52.0f)
        : std::clamp(H * 0.25f, 40.0f, 112.0f);
    const float barThick = std::clamp(baseThick * sizeFactor, vertical ? 26.0f : 30.0f, std::min(crossLen * 0.45f, 132.0f));
    const float uiScale = vertical
        ? std::clamp(barThick / 48.0f, 0.72f, 1.35f)
        : std::max(0.85f, barThick / 48.0f);

    const float edgeInset = (mode == LayoutMode::Docked)
        ? 0.0f
        : std::clamp(std::max(lay.outerMarginEdge, 3.0f) * uiScale * 1.4f, 6.0f, crossLen * 0.12f);

    float crossStart = 0.0f;
    switch (edge) {
        case TaskbarEdge::Left:
            crossStart = edgeInset;
            break;
        case TaskbarEdge::Top:
            crossStart = edgeInset;
            break;
        case TaskbarEdge::Right:
            crossStart = std::max(0.0f, W - barThick - edgeInset);
            break;
        case TaskbarEdge::Bottom:
        default:
            crossStart = std::max(0.0f, H - barThick - edgeInset);
            break;
    }

    auto make_rect = [&](
        float mainStart,
        float mainSize,
        float cornerR,
        float expVal,
        uint32_t groupId,
        uint32_t flags) -> RoundlyShapeRect {
        RoundlyShapeRect r{};
        if (vertical) {
            r.x = crossStart;
            r.y = mainStart;
            r.w = barThick;
            r.h = mainSize;
        } else {
            r.x = mainStart;
            r.y = crossStart;
            r.w = mainSize;
            r.h = barThick;
        }
        r.cornerRadius = std::clamp(cornerR, 0.0f, std::min(r.w, r.h) * 0.5f);
        r.squircleExp = std::max(expVal, 2.0f);
        r.groupId = groupId;
        r.flags = flags;
        return r;
    };

    const float endMargin = vertical
        ? std::clamp(lay.outerMarginEnds * uiScale, 8.0f, mainLen * 0.10f)
        : std::clamp(lay.outerMarginEnds * uiScale, 6.0f * uiScale, mainLen * 0.14f);
    const float availMain = std::max(40.0f, mainLen - 2.0f * endMargin);
    const float baseExp = std::max(lay.squircleExp, 2.0f);
    const float gap = vertical
        ? std::clamp(lay.islandGap * uiScale, 4.0f * uiScale, availMain * 0.055f)
        : std::clamp(lay.islandGap * uiScale, 4.0f * uiScale, availMain * 0.12f);
    const bool isCompact = roundly::resolve_compact_dock_enabled(cfg.activePresetIndex);

    if (mode == LayoutMode::Docked) {
        outShapes.push_back(make_rect(0.0f, mainLen, 0.0f, 2.0f, 1u, 1u));
        return;
    }

    if (mode == LayoutMode::ChromebookPill) {
        // Honor custom capsuleCornerRadius when < halfThickness (Fluent 9 DIP rounded-rect vs ChromeOS 50% stadium cap)
        const bool isStadiumCap = (lay.capsuleCornerRadius * uiScale) >= (barThick * 0.45f);
        const float pillR = isStadiumCap ? (barThick * 0.5f) : std::clamp(lay.capsuleCornerRadius * uiScale, 0.0f, barThick * 0.5f);
        const float pillExp = isStadiumCap ? 2.0f : baseExp;

        if (isCompact) {
            const float targetCluster = vertical
                ? std::min(availMain * 0.88f, std::max(barThick * 3.8f, mainLen * 0.66f) + gap)
                : std::min(availMain, std::max(barThick * 7.2f, mainLen * 0.52f) + gap * 2.0f);
            const float startM = (mainLen - targetCluster) * 0.5f;
            outShapes.push_back(make_rect(startM, targetCluster, pillR, pillExp, 1u, 1u));
        } else {
            outShapes.push_back(make_rect(endMargin, availMain, pillR, pillExp, 1u, 1u));
        }
        return;
    }

    if (mode == LayoutMode::Islands) {
        const float radius = std::clamp(lay.capsuleCornerRadius * uiScale, 0.0f, barThick * 0.5f);
        const float startLen = vertical
            ? std::clamp(barThick * 0.88f, 22.0f, availMain * 0.18f)
            : std::clamp(barThick * 1.10f, 28.0f, availMain * 0.20f);
        const float trayLen = vertical
            ? std::clamp(availMain * 0.21f, barThick * 1.05f, barThick * 1.65f)
            : std::clamp(availMain * 0.18f, barThick * 1.75f, barThick * 3.60f);
        const float maxApps = std::max(24.0f, availMain - startLen - trayLen - 2.0f * gap);
        const float appsLen = vertical
            ? std::min(maxApps * 0.82f, isCompact ? (barThick * 2.25f) : (availMain * 0.44f))
            : std::min(maxApps, isCompact ? (barThick * 4.6f) : (availMain * 0.48f));

        if (isCompact) {
            const float totalCluster = startLen + gap + appsLen + gap + trayLen;
            const float s0 = (mainLen - totalCluster) * 0.5f;
            const float s1 = s0 + startLen + gap;
            const float s2 = s1 + appsLen + gap;
            outShapes.push_back(make_rect(s0, startLen, radius, baseExp, 1u, 1u));
            outShapes.push_back(make_rect(s1, appsLen, radius, baseExp, 2u, 1u));
            outShapes.push_back(make_rect(s2, trayLen, radius, baseExp, 3u, 1u));
        } else {
            const float s0 = endMargin;
            const float s2 = mainLen - endMargin - trayLen;
            const float minCenter = s0 + startLen + gap;
            const float maxCenter = std::max(minCenter, s2 - gap - appsLen);
            const float s1 = std::clamp((mainLen - appsLen) * 0.5f, minCenter, maxCenter);
            outShapes.push_back(make_rect(s0, startLen, radius, baseExp, 1u, 1u));
            outShapes.push_back(make_rect(s1, appsLen, radius, baseExp, 2u, 1u));
            outShapes.push_back(make_rect(s2, trayLen, radius, baseExp, 3u, 1u));
        }
        return;
    }

    // IndividualElements (kShapeFlagElement = 2 disables sminBlend so circles never goo-merge)
    const bool compactVertPreview = vertical && (heightPx < 360u);
    const float rawBtnSize = barThick - 4.0f * uiScale;
    const float btnSize = compactVertPreview
        ? std::clamp(rawBtnSize, 16.0f, (availMain * 0.84f) / 6.2f)
        : std::max(16.0f, rawBtnSize);
    const float btnCrossOff = (barThick - btnSize) * 0.5f;
    const float btnGap = compactVertPreview
        ? std::clamp(lay.appButtons.margin * 2.0f * uiScale, 3.5f * uiScale, 6.0f * uiScale)
        : std::max(lay.appButtons.margin * 2.0f * uiScale, 5.0f * uiScale);
    const float grpGap = compactVertPreview
        ? std::clamp(std::max(gap, btnGap), btnGap, 8.5f * uiScale)
        : std::max(gap, btnGap);
    const float trayLen = vertical
        ? std::clamp(availMain * 0.21f, btnSize * 1.35f, btnSize * 1.75f)
        : std::clamp(availMain * 0.18f, btnSize * 1.85f, btnSize * 3.60f);

    auto make_btn_rect = [&](float mainStart, float mainSize, float cornerR, float expVal, uint32_t groupId, uint32_t flags) -> RoundlyShapeRect {
        RoundlyShapeRect r{};
        if (vertical) {
            r.x = crossStart + btnCrossOff;
            r.y = mainStart;
            r.w = btnSize;
            r.h = mainSize;
        } else {
            r.x = mainStart;
            r.y = crossStart + btnCrossOff;
            r.w = mainSize;
            r.h = btnSize;
        }
        r.cornerRadius = std::clamp(cornerR, 0.0f, std::min(r.w, r.h) * 0.5f);
        r.squircleExp = std::max(expVal, 2.0f);
        r.groupId = groupId;
        r.flags = flags;
        return r;
    };

    const float maxAppsSpan = std::max(btnSize, availMain - btnSize - trayLen - 2.0f * grpGap);
    const int desiredMax = vertical ? 3 : (isCompact ? 5 : 9);
    const int nApps = std::clamp(static_cast<int>((maxAppsSpan + btnGap) / (btnSize + btnGap)), 1, desiredMax);
    const float appsSpan = nApps * btnSize + (nApps - 1) * btnGap;

    float startPos = endMargin;
    float appsStart = endMargin + btnSize + grpGap;
    float trayPos = mainLen - endMargin - trayLen;
    if (isCompact) {
        const float clusterLen = btnSize + grpGap + appsSpan + grpGap + trayLen;
        startPos = (mainLen - clusterLen) * 0.5f;
        appsStart = startPos + btnSize + grpGap;
        trayPos = appsStart + appsSpan + grpGap;
    } else {
        const float minApps = startPos + btnSize + grpGap;
        const float maxApps = std::max(minApps, trayPos - grpGap - appsSpan);
        appsStart = std::clamp((mainLen - appsSpan) * 0.5f, minApps, maxApps);
    }

    // Start button (group 1, kShapeFlagElement = 2)
    outShapes.push_back(make_btn_rect(
        startPos,
        btnSize,
        resolve_element_radius(lay.startButton, btnSize, btnSize, uiScale),
        resolve_element_exp(lay.startButton, baseExp),
        1u,
        2u));

    // App buttons (group 2, kShapeFlagElement = 2)
    const float appR = resolve_element_radius(lay.appButtons, btnSize, btnSize, uiScale);
    const float appExp = resolve_element_exp(lay.appButtons, baseExp);
    for (int i = 0; i < nApps && outShapes.size() + 1 < kMaxShapes; ++i) {
        outShapes.push_back(make_btn_rect(
            appsStart + static_cast<float>(i) * (btnSize + btnGap),
            btnSize,
            appR,
            appExp,
            2u,
            2u));
    }

    // Unified System Tray capsule (group 3, kShapeFlagIsland | kShapeFlagElement = 3)
    const float trayRadius = vertical
        ? resolve_element_radius(lay.trayArea, barThick, trayLen, uiScale)
        : resolve_element_radius(lay.trayArea, trayLen, barThick, uiScale);
    outShapes.push_back(make_rect(
        trayPos,
        trayLen,
        trayRadius,
        resolve_element_exp(lay.trayArea, baseExp),
        3u,
        3u));
}

HRESULT GlassRenderer::LoadDesktopWallpaperBackdrop(uint32_t monitorIndex, TaskbarEdge edge) {
    if (!m_device) return E_UNEXPECTED;
    const auto monitors = WallpaperBaker::EnumerateDisplayMonitors();
    RECT targetRect{};
    if (!monitors.empty()) {
        const size_t idx = std::min<size_t>(monitorIndex, monitors.size() - 1);
        targetRect = monitors[idx].rcMonitor;
    } else {
        targetRect = RECT{ 0, 0, std::max(1, GetSystemMetrics(SM_CXSCREEN)), std::max(1, GetSystemMetrics(SM_CYSCREEN)) };
    }
    return LoadDesktopWallpaperStripForRect(targetRect, edge, 48u);
}

HRESULT GlassRenderer::LoadDesktopWallpaperStripForRect(const RECT& monRect, TaskbarEdge edge, uint32_t blurMarginPx) {
    if (!m_device) return E_UNEXPECTED;
    BakedWallpaper wp{};
    HRESULT hr = WallpaperBaker::LoadStripForMonitor(
        m_device.get(), monRect, edge, m_width, m_height, blurMarginPx, wp);
    if (FAILED(hr)) return hr;

    m_wallpaper = std::move(wp);
    m_activeBackdropSrv = m_wallpaper.srv;
    m_activeBlurredSrv = m_wallpaper.blurredSrv;
    m_backdropUvRect = WallpaperBaker::ComputeStripUvRect(m_wallpaper, edge, m_width, m_height);
    m_backdropBgColor = m_wallpaper.backgroundColor;
    m_backdropTiled = m_wallpaper.isTiled;
    return S_OK;
}

HRESULT GlassRenderer::LoadSyntheticBackdrop() {
    if (!m_device) return E_UNEXPECTED;
    BakedWallpaper wp{};
    HRESULT hr = WallpaperBaker::CreateSyntheticBackdrop(
        m_device.get(), std::max(m_width, 512u), std::max(m_height, 128u), wp);
    if (FAILED(hr)) return hr;

    m_wallpaper = std::move(wp);
    m_activeBackdropSrv = m_wallpaper.srv;
    m_activeBlurredSrv = m_wallpaper.blurredSrv;
    m_backdropUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_backdropBgColor = m_wallpaper.backgroundColor;
    m_backdropTiled = false;
    return S_OK;
}

void GlassRenderer::SetCustomBackdrop(
    ID3D11ShaderResourceView* srv,
    const UvRect& uvRect,
    COLORREF bgColor,
    bool isTiled,
    ID3D11ShaderResourceView* blurredSrv) {
    m_activeBackdropSrv.copy_from(srv);
    m_activeBlurredSrv.copy_from(blurredSrv);
    m_backdropUvRect = uvRect;
    m_backdropBgColor = bgColor;
    m_backdropTiled = isTiled;
}

void GlassRenderer::SetCrossfadeBackdrop(
    ID3D11ShaderResourceView* prevSrv,
    const UvRect& prevUv,
    bool prevTiled,
    float alpha) {
    m_prevBackdropSrv.copy_from(prevSrv);
    m_prevBackdropUvRect = prevUv;
    m_prevBackdropTiled = prevTiled;
    m_crossfadeAlpha = std::clamp(alpha, 0.0f, 1.0f);
}

void GlassRenderer::ClearCrossfade() {
    m_prevBackdropSrv = nullptr;
    m_prevBackdropUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_prevBackdropTiled = false;
    m_crossfadeAlpha = 1.0f;
}

bool GlassRenderer::CollectQuerySlot(QuerySlot& slot, double& outMs, bool blockUntilReady) {
    if (!slot.inFlight || !m_context) return false;

    const UINT getFlags = blockUntilReady ? 0u : D3D11_ASYNC_GETDATA_DONOTFLUSH;
    auto queryStep = [this, getFlags, blockUntilReady](ID3D11Asynchronous* async, void* dst, UINT sz) -> HRESULT {
        HRESULT hr = m_context->GetData(async, dst, sz, getFlags);
        if (!blockUntilReady) {
            return hr;
        }
        while (hr == S_FALSE) {
            Sleep(0);
            hr = m_context->GetData(async, dst, sz, 0);
        }
        return hr;
    };

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    HRESULT hrDj = queryStep(slot.disjoint.get(), &dj, sizeof(dj));
    if (hrDj == S_FALSE) return false;
    if (FAILED(hrDj)) {
        slot.inFlight = false;
        return false;
    }

    UINT64 t0 = 0;
    HRESULT hrStart = queryStep(slot.start.get(), &t0, sizeof(t0));
    if (hrStart == S_FALSE) return false;
    if (FAILED(hrStart)) {
        slot.inFlight = false;
        return false;
    }

    UINT64 t1 = 0;
    HRESULT hrEnd = queryStep(slot.end.get(), &t1, sizeof(t1));
    if (hrEnd == S_FALSE) return false;
    slot.inFlight = false;
    if (FAILED(hrEnd)) {
        return false;
    }

    if (dj.Disjoint || dj.Frequency == 0 || t1 < t0) {
        return false;
    }
    outMs = (static_cast<double>(t1 - t0) * 1000.0) / static_cast<double>(dj.Frequency);
    return true;
}

void GlassRenderer::FlushGpuQueries(std::vector<double>& outDurationsMs) {
    for (uint32_t i = 0; i < kQuerySlots; ++i) {
        if (m_queries[i].inFlight) {
            double ms = 0.0;
            if (CollectQuerySlot(m_queries[i], ms, true)) {
                m_lastGpuMs = static_cast<float>(ms);
                m_hasValidGpuMs = true;
                outDurationsMs.push_back(ms);
            }
        }
    }
}

HRESULT GlassRenderer::RenderFrame(float* outGpuMs, bool present) {
    if (!m_device || !m_context || !m_rtv) {
        return E_UNEXPECTED;
    }

    const uint32_t slotIdx = static_cast<uint32_t>(m_frameCounter % kQuerySlots);
    QuerySlot& slot = m_queries[slotIdx];
    if (slot.inFlight) {
        double ms = 0.0;
        if (CollectQuerySlot(slot, ms, m_syncGpuQueries)) {
            m_lastGpuMs = static_cast<float>(ms);
            m_hasValidGpuMs = true;
        }
    }

    // Upload shapes if modified
    if (m_shapesDirty) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hrMap = m_context->Map(m_shapeBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hrMap)) {
            RecordIfDeviceLost(hrMap);
            return hrMap;
        }
        if (!m_shapesGpu.empty()) {
            std::memcpy(mapped.pData, m_shapesGpu.data(), m_shapesGpu.size() * sizeof(GlassShapeGpu));
        }
        m_context->Unmap(m_shapeBuffer.get(), 0);
        m_shapesDirty = false;
    }

    // Upload constant buffer
    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hrMap = m_context->Map(m_constantBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hrMap)) {
            RecordIfDeviceLost(hrMap);
            return hrMap;
        }

        auto* p = reinterpret_cast<GlassParamsGpu*>(mapped.pData);
        p->viewportSize[0] = static_cast<float>(m_width);
        p->viewportSize[1] = static_cast<float>(m_height);
        p->cursorPos[0] = m_cursorX;
        p->cursorPos[1] = m_cursorY;
        p->shapeCount = static_cast<int32_t>(m_shapesGpu.size());
        p->materialKind = static_cast<int32_t>(m_material.material);
        p->refraction = m_material.refraction;
        p->edgeWidth = m_material.edgeWidth;
        p->dispersion = m_material.dispersion;
        p->blur = m_material.blur;
        p->saturation = m_material.saturation;
        p->smoothK = m_material.smoothK;
        p->tintColor[0] = m_material.tintR;
        p->tintColor[1] = m_material.tintG;
        p->tintColor[2] = m_material.tintB;
        p->tintColor[3] = m_material.tintOpacity;
        p->rimDarkening = m_material.rimDarkening;
        p->specularIntensity = m_material.specularIntensity;
        p->specularSharpness = m_material.specularSharpness;
        p->fresnel = m_material.fresnel;
        p->lightDir[0] = m_material.lightDirX;
        p->lightDir[1] = m_material.lightDirY;
        p->timeSec = static_cast<float>(GetTickCount64() - m_startTickMs) * 0.001f;
        p->aeroReflections = static_cast<int32_t>(m_material.aeroReflections);
        p->backdropUvRect[0] = m_backdropUvRect.u0;
        p->backdropUvRect[1] = m_backdropUvRect.v0;
        p->backdropUvRect[2] = m_backdropUvRect.u1;
        p->backdropUvRect[3] = m_backdropUvRect.v1;
        p->backdropBgColor[0] = static_cast<float>(GetRValue(m_backdropBgColor)) / 255.0f;
        p->backdropBgColor[1] = static_cast<float>(GetGValue(m_backdropBgColor)) / 255.0f;
        p->backdropBgColor[2] = static_cast<float>(GetBValue(m_backdropBgColor)) / 255.0f;
        p->backdropBgColor[3] = m_backdropTiled ? 1.0f : 0.0f;
        p->prevBackdropUvRect[0] = m_prevBackdropUvRect.u0;
        p->prevBackdropUvRect[1] = m_prevBackdropUvRect.v0;
        p->prevBackdropUvRect[2] = m_prevBackdropUvRect.u1;
        p->prevBackdropUvRect[3] = m_prevBackdropUvRect.v1;
        p->crossfadeParams[0] = m_prevBackdropSrv ? m_crossfadeAlpha : 1.0f;
        p->crossfadeParams[1] = m_prevBackdropTiled ? 1.0f : 0.0f;
        p->crossfadeParams[2] = m_prevBackdropSrv ? 1.0f : 0.0f;
        p->crossfadeParams[3] = m_hasPreviewConfig ? 1.0f : 0.0f;

        const float dpiScale = static_cast<float>(m_dpi > 0 ? m_dpi : 96u) / 96.0f;
        const float shadowExt = roundly::kVisualBleedDips * dpiScale;
        p->shadowParams[0] = shadowExt;
        p->shadowParams[1] = std::max(0.75f, shadowExt * 0.30f);
        p->shadowParams[2] = m_hasPreviewConfig ? 0.34f : 0.28f;
        p->shadowParams[3] = m_activeBlurredSrv ? 1.0f : 0.0f;

        m_context->Unmap(m_constantBuffer.get(), 0);
    }

    const float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ID3D11RenderTargetView* rtvs[] = { m_rtv.get() };
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };

    m_context->OMSetRenderTargets(1, rtvs, nullptr);
    m_context->RSSetViewports(1, &vp);
    m_context->ClearRenderTargetView(m_rtv.get(), clearCol);

    const bool recordTiming = !slot.inFlight;
    if (recordTiming) {
        m_context->Begin(slot.disjoint.get());
        m_context->End(slot.start.get());
    }

    m_context->VSSetShader(m_vs.get(), nullptr, 0);
    m_context->PSSetShader(m_ps.get(), nullptr, 0);

    ID3D11Buffer* cbs[] = { m_constantBuffer.get() };
    m_context->PSSetConstantBuffers(0, 1, cbs);

    ID3D11ShaderResourceView* blurOrRaw = m_activeBlurredSrv ? m_activeBlurredSrv.get() : m_activeBackdropSrv.get();
    ID3D11ShaderResourceView* srvs[] = { m_shapeSrv.get(), m_activeBackdropSrv.get(), m_prevBackdropSrv.get(), blurOrRaw };
    m_context->PSSetShaderResources(0, 4, srvs);

    ID3D11SamplerState* samps[] = { m_sampler.get() };
    m_context->PSSetSamplers(0, 1, samps);

    m_context->IASetInputLayout(nullptr);
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrvs[4] = { nullptr, nullptr, nullptr, nullptr };
    m_context->PSSetShaderResources(0, 4, nullSrvs);

    if (recordTiming) {
        m_context->End(slot.end.get());
        m_context->End(slot.disjoint.get());
        slot.inFlight = true;
    }

    HRESULT hr = S_OK;
    if (present && m_swapChain) {
        hr = m_swapChain->Present(0, 0);
        if (FAILED(hr)) {
            RecordIfDeviceLost(hr);
        }
    }

    // Only block on first-frame timestamp readback when synchronous GPU queries were explicitly requested.
    if (m_syncGpuQueries && !m_hasValidGpuMs && outGpuMs != nullptr && slot.inFlight) {
        double ms = 0.0;
        if (CollectQuerySlot(slot, ms, true)) {
            m_lastGpuMs = static_cast<float>(ms);
            m_hasValidGpuMs = true;
        }
    }

    if (outGpuMs) {
        *outGpuMs = m_lastGpuMs;
    }

    ++m_frameCounter;
    return hr;
}

HRESULT GlassRenderer::ClearTransparent(bool present) {
    if (!m_context || !m_rtv) return E_UNEXPECTED;
    const float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ID3D11RenderTargetView* rtvs[] = { m_rtv.get() };
    m_context->OMSetRenderTargets(1, rtvs, nullptr);
    m_context->ClearRenderTargetView(m_rtv.get(), clearCol);
    if (present && m_swapChain) {
        HRESULT hr = m_swapChain->Present(0, 0);
        if (FAILED(hr)) {
            RecordIfDeviceLost(hr);
        }
        return hr;
    }
    return S_OK;
}

HRESULT GlassRenderer::ReadbackPixels(std::vector<uint32_t>& outBgra, uint32_t& outW, uint32_t& outH) {
    if (!m_device || !m_context) return E_UNEXPECTED;

    winrt::com_ptr<ID3D11Texture2D> srcTex;
    if (m_offscreenTex) {
        srcTex = m_offscreenTex;
    } else if (m_swapChain) {
        HRESULT hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(srcTex.put()));
        if (FAILED(hr)) return hr;
    } else {
        return E_UNEXPECTED;
    }

    D3D11_TEXTURE2D_DESC desc{};
    srcTex->GetDesc(&desc);

    D3D11_TEXTURE2D_DESC stDesc = desc;
    stDesc.Usage = D3D11_USAGE_STAGING;
    stDesc.BindFlags = 0;
    stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stDesc.MiscFlags = 0;

    winrt::com_ptr<ID3D11Texture2D> staging;
    HRESULT hr = m_device->CreateTexture2D(&stDesc, nullptr, staging.put());
    if (FAILED(hr)) return hr;

    m_context->CopyResource(staging.get(), srcTex.get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = m_context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return hr;

    outW = desc.Width;
    outH = desc.Height;
    outBgra.resize(static_cast<size_t>(outW) * static_cast<size_t>(outH));

    const auto* srcBytes = static_cast<const uint8_t*>(mapped.pData);
    for (uint32_t y = 0; y < outH; ++y) {
        std::memcpy(
            outBgra.data() + static_cast<size_t>(y) * outW,
            srcBytes + static_cast<size_t>(y) * mapped.RowPitch,
            static_cast<size_t>(outW) * 4u);
    }

    m_context->Unmap(staging.get(), 0);
    return S_OK;
}

} // namespace roundly::render
