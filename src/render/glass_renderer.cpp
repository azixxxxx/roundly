#include "glass_renderer.h"
#include "roundly_glass_embedded.h"
#include "roundly_motion.h"
#include "roundly_visual_constants.h"

#ifndef NDEBUG
#include <d3dcompiler.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace roundly::render {

struct DeviceShaderCacheState {
    ID3D11Device* device = nullptr;
    uint64_t bytecodeHash = 0;
    winrt::com_ptr<ID3D11VertexShader> vs;
    winrt::com_ptr<ID3D11PixelShader> ps;
    winrt::com_ptr<ID3D11SamplerState> sampler;
    winrt::com_ptr<ID3D11RasterizerState> scissorRasterizer;
    uint32_t refs = 0;
};

namespace {

std::mutex g_testHooksMutex;
bool g_testShaderOverrideActive = false;
std::vector<uint8_t> g_testShaderOverrideVs;
std::vector<uint8_t> g_testShaderOverridePs;
std::atomic<HRESULT> g_testResizeBuffersHr{ S_OK };
std::atomic<int> g_testResizeBuffersFailCount{ 0 };
std::atomic<HRESULT> g_testCreateRtvHr{ S_OK };
std::atomic<int> g_testCreateRtvFailCount{ 0 };
std::atomic<HRESULT> g_testPresentHr{ S_OK };
std::atomic<int> g_testPresentFailCount{ 0 };
std::atomic<uint32_t> g_testQueryTimeoutMs{ 250u };
std::atomic<uint64_t> g_benchCacheTempSeq{ 0u };

uint32_t appearance_critical_bits(const roundly::ResolvedMaterialAppearance& a) noexcept {
    return a.flags & (roundly::kAppearanceHighContrast | roundly::kAppearanceDisabled |
                      roundly::kAppearanceTransparencyOff | roundly::kAppearanceLight);
}

HRESULT take_test_fault(std::atomic<HRESULT>& hr, std::atomic<int>& count) noexcept {
    int c = count.load(std::memory_order_acquire);
    while (c > 0 && !count.compare_exchange_weak(c, c - 1, std::memory_order_acq_rel)) {
    }
    if (c > 0) {
        return hr.load(std::memory_order_acquire);
    }
    return S_OK;
}

std::mutex g_gpuStatsMutex;
GpuResourceStats g_gpuStats{};

void stats_add_pipelines(int delta) {
    std::lock_guard<std::mutex> lock(g_gpuStatsMutex);
    if (delta > 0) g_gpuStats.pipelines += static_cast<uint32_t>(delta);
    else if (g_gpuStats.pipelines >= static_cast<uint32_t>(-delta)) g_gpuStats.pipelines -= static_cast<uint32_t>(-delta);
}

void stats_add_surfaces(int delta) {
    std::lock_guard<std::mutex> lock(g_gpuStatsMutex);
    if (delta > 0) g_gpuStats.surfaces += static_cast<uint32_t>(delta);
    else if (g_gpuStats.surfaces >= static_cast<uint32_t>(-delta)) g_gpuStats.surfaces -= static_cast<uint32_t>(-delta);
}

void stats_add_backdrops(int delta) {
    std::lock_guard<std::mutex> lock(g_gpuStatsMutex);
    if (delta > 0) g_gpuStats.backdrops += static_cast<uint32_t>(delta);
    else if (g_gpuStats.backdrops >= static_cast<uint32_t>(-delta)) g_gpuStats.backdrops -= static_cast<uint32_t>(-delta);
}

void stats_add_idle_release() {
    std::lock_guard<std::mutex> lock(g_gpuStatsMutex);
    ++g_gpuStats.idleReleases;
}

std::mutex g_deviceCacheMutex;
std::unordered_map<ID3D11Device*, std::vector<std::shared_ptr<DeviceShaderCacheState>>> g_deviceShaderCaches;

uint64_t shader_pair_hash(const std::vector<uint8_t>& vsBytes, const std::vector<uint8_t>& psBytes) noexcept {
    uint64_t h = 14695981039346656037ull;
    const auto mix_u64 = [&](uint64_t v) noexcept {
        for (int b = 0; b < 8; ++b) {
            h ^= (v & 0xFFull);
            h *= 1099511628211ull;
            v >>= 8u;
        }
    };
    mix_u64(static_cast<uint64_t>(vsBytes.size()));
    for (uint8_t b : vsBytes) {
        h ^= static_cast<uint64_t>(b);
        h *= 1099511628211ull;
    }
    mix_u64(0xA5A55A5AF0F00F0Full ^ static_cast<uint64_t>(psBytes.size()));
    for (uint8_t b : psBytes) {
        h ^= static_cast<uint64_t>(b);
        h *= 1099511628211ull;
    }
    h ^= (h >> 30u);
    h *= 0xbf58476d1ce4e5b9ull;
    h ^= (h >> 27u);
    h *= 0x94d049bb133111ebull;
    h ^= (h >> 31u);
    return h;
}

void query_srv_tex2d_dims(ID3D11ShaderResourceView* srv, uint32_t& outW, uint32_t& outH) noexcept {
    outW = 0u;
    outH = 0u;
    if (!srv) {
        return;
    }
    winrt::com_ptr<ID3D11Resource> res;
    srv->GetResource(res.put());
    if (!res) {
        return;
    }
    winrt::com_ptr<ID3D11Texture2D> tex2d = res.try_as<ID3D11Texture2D>();
    if (!tex2d) {
        return;
    }
    D3D11_TEXTURE2D_DESC td{};
    tex2d->GetDesc(&td);
    outW = td.Width;
    outH = td.Height;
}

struct CpuLiquidUvBounds {
    float loX = -1e20f;
    float loY = -1e20f;
    float hiX = 1e20f;
    float hiY = 1e20f;
    bool valid = true;
};

void intersect_cpu_uv_dimensions(
    CpuLiquidUvBounds& bounds,
    const UvRect& uvRect,
    float halfTexelX,
    float halfTexelY) noexcept {
    const float spanX = uvRect.u1 - uvRect.u0;
    if (std::fabs(spanX) < 1e-6f) {
        if (uvRect.u0 < halfTexelX || uvRect.u0 > 1.0f - halfTexelX) bounds.valid = false;
    } else {
        const float t0 = (halfTexelX - uvRect.u0) / spanX;
        const float t1 = (1.0f - halfTexelX - uvRect.u0) / spanX;
        bounds.loX = std::max(bounds.loX, std::min(t0, t1));
        bounds.hiX = std::min(bounds.hiX, std::max(t0, t1));
    }
    const float spanY = uvRect.v1 - uvRect.v0;
    if (std::fabs(spanY) < 1e-6f) {
        if (uvRect.v0 < halfTexelY || uvRect.v0 > 1.0f - halfTexelY) bounds.valid = false;
    } else {
        const float t0 = (halfTexelY - uvRect.v0) / spanY;
        const float t1 = (1.0f - halfTexelY - uvRect.v0) / spanY;
        bounds.loY = std::max(bounds.loY, std::min(t0, t1));
        bounds.hiY = std::min(bounds.hiY, std::max(t0, t1));
    }
    bounds.valid = bounds.valid && (bounds.loX <= bounds.hiX) && (bounds.loY <= bounds.hiY);
}

void intersect_cpu_texture_uv_bounds(
    CpuLiquidUvBounds& bounds,
    uint32_t sharpW,
    uint32_t sharpH,
    const UvRect& uvRect,
    bool tiled,
    bool hasBlur,
    uint32_t blurW,
    uint32_t blurH) noexcept {
    if (tiled) {
        return;
    }
    if (sharpW == 0u || sharpH == 0u) {
        bounds.valid = false;
        return;
    }
    intersect_cpu_uv_dimensions(
        bounds, uvRect, 0.5f / static_cast<float>(sharpW), 0.5f / static_cast<float>(sharpH));
    if (hasBlur) {
        if (blurW == 0u || blurH == 0u) {
            bounds.valid = false;
            return;
        }
        intersect_cpu_uv_dimensions(
            bounds, uvRect, 4.0f / static_cast<float>(blurW), 4.0f / static_cast<float>(blurH));
    }
}

std::shared_ptr<DeviceShaderCacheState> acquire_device_shader_cache(
    ID3D11Device* device,
    const std::vector<uint8_t>& vsBytes,
    const std::vector<uint8_t>& psBytes) {
    if (!device || vsBytes.empty() || psBytes.empty()) {
        return nullptr;
    }
    const uint64_t hash = shader_pair_hash(vsBytes, psBytes);
    std::lock_guard<std::mutex> lock(g_deviceCacheMutex);
    auto& entries = g_deviceShaderCaches[device];
    for (auto& existing : entries) {
        if (existing && existing->bytecodeHash == hash) {
            ++existing->refs;
            return existing;
        }
    }

    auto state = std::make_shared<DeviceShaderCacheState>();
    state->device = device;
    state->bytecodeHash = hash;
    if (FAILED(device->CreateVertexShader(vsBytes.data(), vsBytes.size(), nullptr, state->vs.put())) || !state->vs) {
        if (entries.empty()) g_deviceShaderCaches.erase(device);
        return nullptr;
    }
    if (FAILED(device->CreatePixelShader(psBytes.data(), psBytes.size(), nullptr, state->ps.put())) || !state->ps) {
        if (entries.empty()) g_deviceShaderCaches.erase(device);
        return nullptr;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxAnisotropy = 1;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MinLOD = 0.0f;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, state->sampler.put())) || !state->sampler) {
        if (entries.empty()) g_deviceShaderCaches.erase(device);
        return nullptr;
    }

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.FrontCounterClockwise = FALSE;
    rsd.DepthBias = D3D11_DEFAULT_DEPTH_BIAS;
    rsd.DepthBiasClamp = D3D11_DEFAULT_DEPTH_BIAS_CLAMP;
    rsd.SlopeScaledDepthBias = D3D11_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
    rsd.DepthClipEnable = TRUE;
    rsd.ScissorEnable = TRUE;
    rsd.MultisampleEnable = FALSE;
    rsd.AntialiasedLineEnable = FALSE;
    if (FAILED(device->CreateRasterizerState(&rsd, state->scissorRasterizer.put())) || !state->scissorRasterizer) {
        if (entries.empty()) g_deviceShaderCaches.erase(device);
        return nullptr;
    }

    state->refs = 1;
    entries.push_back(state);
    return state;
}

void release_device_shader_cache(const std::shared_ptr<DeviceShaderCacheState>& state) {
    if (!state) return;
    std::lock_guard<std::mutex> lock(g_deviceCacheMutex);
    auto it = g_deviceShaderCaches.find(state->device);
    if (it == g_deviceShaderCaches.end()) {
        return;
    }
    auto& entries = it->second;
    for (auto vit = entries.begin(); vit != entries.end(); ++vit) {
        if (vit->get() != state.get()) {
            continue;
        }
        if (state->refs > 0) {
            --state->refs;
        }
        if (state->refs == 0) {
            entries.erase(vit);
        }
        if (entries.empty()) {
            g_deviceShaderCaches.erase(it);
        }
        return;
    }
}

bool shader_file_matches_embedded(const std::wstring& path) {
    const size_t embeddedLen = std::strlen(kEmbeddedRoundlyGlassHlsl);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    bool matches = false;
    if (GetFileSizeEx(h, &size) && size.QuadPart == static_cast<LONGLONG>(embeddedLen) && embeddedLen > 0) {
        std::vector<char> bytes(embeddedLen);
        DWORD read = 0;
        if (ReadFile(h, bytes.data(), static_cast<DWORD>(embeddedLen), &read, nullptr) &&
            read == static_cast<DWORD>(embeddedLen) &&
            std::memcmp(bytes.data(), kEmbeddedRoundlyGlassHlsl, embeddedLen) == 0) {
            matches = true;
        }
    }
    CloseHandle(h);
    return matches;
}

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

UvRect compute_aspect_fitted_uv(
    const UvRect& baseUv,
    uint32_t texW,
    uint32_t texH,
    TaskbarEdge edge,
    uint32_t viewW,
    uint32_t viewH) noexcept {
    if (texW == 0u || texH == 0u || viewW == 0u || viewH == 0u) {
        return baseUv;
    }
    const float uSpan = baseUv.u1 - baseUv.u0;
    const float vSpan = baseUv.v1 - baseUv.v0;
    const float basePxW = uSpan * static_cast<float>(texW);
    const float basePxH = vSpan * static_cast<float>(texH);
    if (basePxW <= 0.0f || basePxH <= 0.0f) {
        return baseUv;
    }
    const float srcAspect = basePxW / basePxH;
    const float dstAspect = static_cast<float>(viewW) / static_cast<float>(viewH);
    if (std::fabs(srcAspect - dstAspect) <= 1e-3f) {
        return baseUv;
    }

    UvRect out = baseUv;
    if (dstAspect > srcAspect) {
        const float keepV = vSpan * (srcAspect / dstAspect);
        if (edge == TaskbarEdge::Top) {
            out.v1 = out.v0 + keepV;
        } else if (edge == TaskbarEdge::Bottom) {
            out.v0 = out.v1 - keepV;
        } else {
            const float centerV = 0.5f * (out.v0 + out.v1);
            out.v0 = centerV - 0.5f * keepV;
            out.v1 = centerV + 0.5f * keepV;
        }
    } else {
        const float keepU = uSpan * (dstAspect / srcAspect);
        if (edge == TaskbarEdge::Left) {
            out.u1 = out.u0 + keepU;
        } else if (edge == TaskbarEdge::Right) {
            out.u0 = out.u1 - keepU;
        } else {
            const float centerU = 0.5f * (out.u0 + out.u1);
            out.u0 = centerU - 0.5f * keepU;
            out.u1 = centerU + 0.5f * keepU;
        }
    }
    return out;
}

template <typename CreateFn>
HRESULT create_swapchain_with_frame_latency(
    DXGI_SWAP_CHAIN_DESC1 desc,
    CreateFn&& createFn,
    winrt::com_ptr<IDXGISwapChain1>& outSwapChain,
    HANDLE& outWaitable,
    UINT& outFlags) {
    outSwapChain = nullptr;
    outWaitable = nullptr;
    outFlags = 0u;

    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    winrt::com_ptr<IDXGISwapChain1> swapChain;
    HRESULT hr = createFn(desc, swapChain);
    if (SUCCEEDED(hr) && swapChain) {
        winrt::com_ptr<IDXGISwapChain2> swapChain2 = swapChain.try_as<IDXGISwapChain2>();
        if (swapChain2 && SUCCEEDED(swapChain2->SetMaximumFrameLatency(1))) {
            HANDLE waitable = swapChain2->GetFrameLatencyWaitableObject();
            if (waitable && waitable != INVALID_HANDLE_VALUE) {
                outSwapChain = std::move(swapChain);
                outWaitable = waitable;
                outFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
                return S_OK;
            }
        }
        swapChain = nullptr;
    }

    // Graceful fallback: non-waitable swapchain when the driver/session rejects the flag.
    desc.Flags = 0u;
    winrt::com_ptr<IDXGISwapChain1> fallback;
    hr = createFn(desc, fallback);
    outSwapChain = std::move(fallback);
    outWaitable = nullptr;
    outFlags = 0u;
    return hr;
}

bool query_adapter_bench_identity(IDXGIAdapter1* adapter, BenchCacheIdentity& out) {
    out = {};
    if (!adapter) return false;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc))) return false;
    out.luidLow = desc.AdapterLuid.LowPart;
    out.luidHigh = desc.AdapterLuid.HighPart;
    LARGE_INTEGER umd{};
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
        out.driverVersion = static_cast<int64_t>(umd.QuadPart);
    } else {
        out.driverVersion = 0;
    }
    return true;
}

bool parse_bench_ms_token(const std::string& token, double& outMs) {
    outMs = 0.0;
    if (token.empty() || token.size() > 64) return false;
    for (char c : token) {
        if (!((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-')) {
            return false;
        }
    }
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(token.c_str(), &end);
    if (errno != 0 || end != token.c_str() + token.size()) return false;
    if (!std::isfinite(value)) return false;
    if (value < 0.001 || value > 50.0) return false;
    outMs = value;
    return true;
}

bool read_small_text_file(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = false;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart <= 512) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        ok = ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) != FALSE &&
             read == static_cast<DWORD>(out.size());
        if (ok) out.resize(read);
    }
    CloseHandle(h);
    return ok;
}

bool ensure_parent_directories(const std::wstring& filePath) {
    const size_t pos = filePath.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return true;
    std::wstring dir = filePath.substr(0, pos);
    if (dir.empty()) return false;
    for (wchar_t& ch : dir) {
        if (ch == L'/') ch = L'\\';
    }
    size_t start = 0;
    if (dir.size() >= 2 && dir[1] == L':') start = 2;
    for (size_t i = start; i <= dir.size(); ++i) {
        if (i == dir.size() || dir[i] == L'\\') {
            const std::wstring sub = dir.substr(0, i);
            if (!sub.empty() && sub.back() != L':') {
                if (!CreateDirectoryW(sub.c_str(), nullptr)) {
                    const DWORD err = GetLastError();
                    if (err != ERROR_ALREADY_EXISTS) {
                        const DWORD attr = GetFileAttributesW(sub.c_str());
                        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                            return false;
                        }
                    }
                }
            }
        }
    }
    const DWORD attr = GetFileAttributesW(dir.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

} // namespace

HRESULT GlassRenderer::SelectPreferredAdapterFromEnumerator(
    const AdapterEnumFn& enumFn,
    winrt::com_ptr<IDXGIAdapter1>& outAdapter,
    DXGI_ADAPTER_DESC1* outDesc) {
    outAdapter = nullptr;
    if (!enumFn) return E_INVALIDARG;

    winrt::com_ptr<IDXGIAdapter1> intelAdapter;
    DXGI_ADAPTER_DESC1 intelDesc{};
    winrt::com_ptr<IDXGIAdapter1> firstHardwareAdapter;
    DXGI_ADAPTER_DESC1 firstHardwareDesc{};
    HRESULT enumError = S_OK;

    for (UINT i = 0;; ++i) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        const HRESULT hrEnum = enumFn(i, adapter);
        if (hrEnum == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (FAILED(hrEnum)) {
            enumError = hrEnum;
            break;
        }
        if (!adapter) {
            enumError = E_FAIL;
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
    if (FAILED(enumError)) {
        return enumError;
    }
    return DXGI_ERROR_NOT_FOUND;
}

HRESULT GlassRenderer::SelectPreferredAdapter(
    winrt::com_ptr<IDXGIAdapter1>& outAdapter,
    DXGI_ADAPTER_DESC1* outDesc) {
    winrt::com_ptr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.put()));
    if (FAILED(hr)) return hr;
    if (!factory) return E_FAIL;
    return SelectPreferredAdapterFromEnumerator(
        [&](UINT index, winrt::com_ptr<IDXGIAdapter1>& adapter) -> HRESULT {
            return factory->EnumAdapters1(index, adapter.put());
        },
        outAdapter,
        outDesc);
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

    if (!m_statsPipelineCounted) {
        stats_add_pipelines(1);
        m_statsPipelineCounted = true;
    }
    m_startTickMs = GetTickCount64();
    return S_OK;
}

HRESULT GlassRenderer::CompileShaders(bool forceEmbeddedShader) {
    const std::wstring shaderPath = forceEmbeddedShader ? std::wstring() : find_shader_file();
    std::vector<uint8_t> vsBytes;
    std::vector<uint8_t> psBytes;
    bool fromFile = false;
    std::wstring shaderSource;

    {
        std::lock_guard<std::mutex> lock(g_testHooksMutex);
        if (g_testShaderOverrideActive) {
            vsBytes = g_testShaderOverrideVs;
            psBytes = g_testShaderOverridePs;
            fromFile = false;
            shaderSource = L"<test-override>";
        }
    }

    if (vsBytes.empty() && !shaderPath.empty() && shader_file_matches_embedded(shaderPath)) {
        // Disk shader matches the single build-time source: use precompiled bytecode (no runtime compile).
        const size_t vsLen = std::size(kEmbeddedRoundlyGlassVsBytecode) - 1u;
        const size_t psLen = std::size(kEmbeddedRoundlyGlassPsBytecode) - 1u;
        vsBytes.assign(kEmbeddedRoundlyGlassVsBytecode, kEmbeddedRoundlyGlassVsBytecode + vsLen);
        psBytes.assign(kEmbeddedRoundlyGlassPsBytecode, kEmbeddedRoundlyGlassPsBytecode + psLen);
        fromFile = true;
        shaderSource = shaderPath;
    }

#ifndef NDEBUG
    if (vsBytes.empty() && !shaderPath.empty()) {
        // Debug-only hot reload when the HLSL file differs from the embedded build snapshot.
        winrt::com_ptr<ID3DBlob> vsBlob;
        winrt::com_ptr<ID3DBlob> psBlob;
        winrt::com_ptr<ID3DBlob> errBlob;
        const UINT compileFlags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
        HRESULT hrVs = D3DCompileFromFile(
            shaderPath.c_str(), nullptr, nullptr, "VSMain", "vs_5_0",
            compileFlags, 0, vsBlob.put(), errBlob.put());
        HRESULT hrPs = D3DCompileFromFile(
            shaderPath.c_str(), nullptr, nullptr, "PSMain", "ps_5_0",
            compileFlags, 0, psBlob.put(), errBlob.put());
        if (SUCCEEDED(hrVs) && SUCCEEDED(hrPs) && vsBlob && psBlob) {
            const auto* vsPtr = static_cast<const uint8_t*>(vsBlob->GetBufferPointer());
            const auto* psPtr = static_cast<const uint8_t*>(psBlob->GetBufferPointer());
            vsBytes.assign(vsPtr, vsPtr + vsBlob->GetBufferSize());
            psBytes.assign(psPtr, psPtr + psBlob->GetBufferSize());
            fromFile = true;
            shaderSource = shaderPath;
        }
    }
#endif

    if (vsBytes.empty() || psBytes.empty()) {
        const size_t vsLen = std::size(kEmbeddedRoundlyGlassVsBytecode) - 1u;
        const size_t psLen = std::size(kEmbeddedRoundlyGlassPsBytecode) - 1u;
        vsBytes.assign(kEmbeddedRoundlyGlassVsBytecode, kEmbeddedRoundlyGlassVsBytecode + vsLen);
        psBytes.assign(kEmbeddedRoundlyGlassPsBytecode, kEmbeddedRoundlyGlassPsBytecode + psLen);
        fromFile = false;
        shaderSource = L"<embedded>";
    }

    auto cache = acquire_device_shader_cache(m_device.get(), vsBytes, psBytes);
    if (!cache) {
        return E_FAIL;
    }
    if (m_deviceShaderCache) {
        release_device_shader_cache(m_deviceShaderCache);
    }
    m_deviceShaderCache = std::move(cache);
    m_vs = m_deviceShaderCache->vs;
    m_ps = m_deviceShaderCache->ps;
    m_sampler = m_deviceShaderCache->sampler;
    m_scissorRasterizer = m_deviceShaderCache->scissorRasterizer;
    m_shaderFromFile = fromFile;
    m_shaderSource = std::move(shaderSource);
    return S_OK;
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

    hr = create_swapchain_with_frame_latency(
        scd,
        [&](const DXGI_SWAP_CHAIN_DESC1& desc, winrt::com_ptr<IDXGISwapChain1>& out) {
            return factory2->CreateSwapChainForComposition(m_device.get(), &desc, nullptr, out.put());
        },
        m_swapChain,
        m_frameLatencyWaitableObject,
        m_swapChainFlags);
    if (SUCCEEDED(hr)) {
        m_mode = RenderTargetMode::CompositionSwapChain;
        m_width = widthPx;
        m_height = heightPx;
        hr = CreateRenderTargetViewFromSwapChain();
    } else {
        // Headless fallback if composition swapchain cannot be created in current session
        m_frameLatencyWaitableObject = nullptr;
        m_swapChainFlags = 0u;
        m_mode = RenderTargetMode::OffscreenTexture;
        m_width = widthPx;
        m_height = heightPx;
        hr = CreateOffscreenTarget(widthPx, heightPx);
    }
    if (FAILED(hr)) return hr;

    hr = LoadSyntheticBackdrop();
    if (FAILED(hr)) return hr;

    SetConfigForPreview(make_default_config());
    mark_surface_counted();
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

    hr = create_swapchain_with_frame_latency(
        scd,
        [&](const DXGI_SWAP_CHAIN_DESC1& desc, winrt::com_ptr<IDXGISwapChain1>& out) {
            return factoryMedia->CreateSwapChainForCompositionSurfaceHandle(
                m_device.get(), dcompSurfaceHandle, &desc, nullptr, out.put());
        },
        m_swapChain,
        m_frameLatencyWaitableObject,
        m_swapChainFlags);
    if (FAILED(hr)) return hr;

    m_mode = RenderTargetMode::SurfaceHandleSwapChain;
    m_width = widthPx;
    m_height = heightPx;

    hr = CreateRenderTargetViewFromSwapChain();
    if (FAILED(hr)) return hr;

    hr = LoadSyntheticBackdrop();
    if (FAILED(hr)) return hr;
    mark_surface_counted();
    if (!m_statsPipelineCounted) {
        stats_add_pipelines(1);
        m_statsPipelineCounted = true;
    }
    return S_OK;
}

HRESULT GlassRenderer::RebindCompositionSurfaceHandle(HANDLE dcompSurfaceHandle) {
    if (!dcompSurfaceHandle || !m_device || !m_context || m_width == 0 || m_height == 0) {
        return E_INVALIDARG;
    }
    if (m_mode != RenderTargetMode::SurfaceHandleSwapChain) {
        return E_NOT_VALID_STATE;
    }

    auto dxgiDevice = m_device.try_as<IDXGIDevice>();
    if (!dxgiDevice) return E_NOINTERFACE;

    winrt::com_ptr<IDXGIAdapter> dxgiAdapter;
    HRESULT hr = dxgiDevice->GetAdapter(dxgiAdapter.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IDXGIFactory2> factory2;
    hr = dxgiAdapter->GetParent(IID_PPV_ARGS(factory2.put()));
    if (FAILED(hr)) return hr;

    auto factoryMedia = factory2.try_as<IDXGIFactoryMedia>();
    if (!factoryMedia) return E_NOINTERFACE;

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = m_width;
    scd.Height = m_height;
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    winrt::com_ptr<IDXGISwapChain1> newSwapChain;
    HANDLE newWaitable = nullptr;
    UINT newFlags = 0u;
    hr = create_swapchain_with_frame_latency(
        scd,
        [&](const DXGI_SWAP_CHAIN_DESC1& desc, winrt::com_ptr<IDXGISwapChain1>& out) {
            return factoryMedia->CreateSwapChainForCompositionSurfaceHandle(
                m_device.get(), dcompSurfaceHandle, &desc, nullptr, out.put());
        },
        newSwapChain,
        newWaitable,
        newFlags);
    if (FAILED(hr)) return hr;

    ID3D11RenderTargetView* nullRtv = nullptr;
    m_context->OMSetRenderTargets(1, &nullRtv, nullptr);
    m_rtv = nullptr;
    if (m_frameLatencyWaitableObject) {
        CloseHandle(m_frameLatencyWaitableObject);
        m_frameLatencyWaitableObject = nullptr;
    }
    m_swapChain = std::move(newSwapChain);
    m_frameLatencyWaitableObject = newWaitable;
    m_swapChainFlags = newFlags;

    hr = CreateRenderTargetViewFromSwapChain();
    if (FAILED(hr)) return hr;

    return S_OK;
}

HRESULT GlassRenderer::InitializeWithSharedDevice(
    IDXGIAdapter1* adapter,
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const std::wstring& adapterName,
    HANDLE dcompSurfaceHandle,
    uint32_t widthPx,
    uint32_t heightPx,
    bool forceEmbeddedShader,
    bool loadDefaultBackdrop) {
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

    hr = create_swapchain_with_frame_latency(
        scd,
        [&](const DXGI_SWAP_CHAIN_DESC1& desc, winrt::com_ptr<IDXGISwapChain1>& out) {
            return factoryMedia->CreateSwapChainForCompositionSurfaceHandle(
                m_device.get(), dcompSurfaceHandle, &desc, nullptr, out.put());
        },
        m_swapChain,
        m_frameLatencyWaitableObject,
        m_swapChainFlags);
    if (FAILED(hr)) return hr;

    m_mode = RenderTargetMode::SurfaceHandleSwapChain;
    m_width = widthPx;
    m_height = heightPx;

    hr = CreateRenderTargetViewFromSwapChain();
    if (FAILED(hr)) return hr;

    if (loadDefaultBackdrop) {
        hr = LoadSyntheticBackdrop();
        if (FAILED(hr)) return hr;
    }
    mark_surface_counted();
    if (!m_statsPipelineCounted) {
        stats_add_pipelines(1);
        m_statsPipelineCounted = true;
    }
    return S_OK;
}

HRESULT GlassRenderer::InitializeOffscreenWithSharedDevice(
    IDXGIAdapter1* adapter,
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const std::wstring& adapterName,
    uint32_t widthPx,
    uint32_t heightPx,
    bool forceEmbeddedShader,
    bool loadDefaultBackdrop) {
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

    if (loadDefaultBackdrop) {
        hr = LoadSyntheticBackdrop();
        if (FAILED(hr)) return hr;
    }
    mark_surface_counted();
    if (!m_statsPipelineCounted) {
        stats_add_pipelines(1);
        m_statsPipelineCounted = true;
    }
    return S_OK;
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

    hr = LoadSyntheticBackdrop();
    if (FAILED(hr)) return hr;
    mark_surface_counted();
    return S_OK;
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
        in.batterySaverActive ||
        in.startupBenchAvgMs > in.maxBudgetPerMonitorMs) {
        return RenderTier::T1_CompositionLive;
    }
    if (in.liveWallpaperDetected) {
        return RenderTier::T3_LiveExact;
    }
    if (!in.hasStaticWallpaperImage) {
        return RenderTier::T1_CompositionLive;
    }
    return RenderTier::T2_BakedExact;
}

void GlassRenderer::SetSyncGpuQueries(bool enabled) {
    // Timing only: never replace or mutate the live composition swapchain here.
    m_syncGpuQueries = enabled;
}

HRESULT GlassRenderer::RunStartupMiniBenchmark(uint32_t frameCount, double& outAvgGpuMs) {
    outAvgGpuMs = 0.0;
    if (!m_device || !m_context || !m_rtv) return E_UNEXPECTED;
    const uint32_t iters = std::max(1u, frameCount);

    const auto savedShapes = m_shapesGpu;
    const auto savedMat = m_material;
    const bool savedSync = m_syncGpuQueries;
    const bool savedHasDaemonAppearance = m_hasDaemonAppearance;
    const auto savedDaemonAppearance = m_daemonAppearance;
    const bool savedCustomOverride = m_customOverride;
    const auto savedResolvedAppearance = m_resolvedAppearance;
    const auto savedDisplayAppearance = m_displayAppearance;
    const bool savedHasDisplayAppearance = m_hasDisplayAppearance;
    const auto savedAppearanceTransition = m_appearanceTransition;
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
    m_hasDaemonAppearance = savedHasDaemonAppearance;
    m_daemonAppearance = savedDaemonAppearance;
    m_customOverride = savedCustomOverride;
    RecomputeLocalAppearance();
    m_resolvedAppearance = savedResolvedAppearance;
    m_displayAppearance = savedDisplayAppearance;
    m_hasDisplayAppearance = savedHasDisplayAppearance;
    m_appearanceTransition = savedAppearanceTransition;

    if (FAILED(hr)) {
        RecordIfDeviceLost(hr);
        return hr;
    }
    if (!positive.empty()) {
        // Median of post-warmup samples prevents a single DWM preemption spike on iGPU from downgrading tier
        std::sort(positive.begin(), positive.end());
        outAvgGpuMs = positive[positive.size() / 2];
    }
    return S_OK;
}

bool GlassRenderer::QueryBenchCacheIdentity(BenchCacheIdentity& outIdentity) const {
    if (query_adapter_bench_identity(m_adapter.get(), outIdentity)) {
        return true;
    }
    if (!m_device) {
        return false;
    }
    winrt::com_ptr<IDXGIDevice> dxgiDev = m_device.try_as<IDXGIDevice>();
    if (!dxgiDev) {
        return false;
    }
    winrt::com_ptr<IDXGIAdapter> baseAdapter;
    if (FAILED(dxgiDev->GetAdapter(baseAdapter.put())) || !baseAdapter) {
        return false;
    }
    winrt::com_ptr<IDXGIAdapter1> adapter1;
    if (FAILED(baseAdapter->QueryInterface(IID_PPV_ARGS(adapter1.put()))) || !adapter1) {
        return false;
    }
    return query_adapter_bench_identity(adapter1.get(), outIdentity);
}

std::wstring GlassRenderer::DefaultBenchCachePath() {
    wchar_t buf[1024]{};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) {
        return {};
    }
    std::wstring base(buf, len);
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) {
        base.pop_back();
    }
    if (base.empty()) {
        return {};
    }
    return base + L"\\Roundly\\bench_cache.txt";
}

std::wstring GlassRenderer::FormatBenchCacheKey(const BenchCacheIdentity& identity) {
    wchar_t buf[128]{};
    std::swprintf(
        buf,
        std::size(buf),
        L"luid=%08X:%08X;drv=%016llX",
        static_cast<unsigned>(identity.luidLow),
        static_cast<unsigned>(static_cast<uint32_t>(identity.luidHigh)),
        static_cast<unsigned long long>(identity.driverVersion));
    return std::wstring(buf);
}

bool GlassRenderer::LoadBenchCache(const std::wstring& path, const std::wstring& expectedKey, double& outAvgGpuMs) {
    outAvgGpuMs = 0.0;
    if (path.empty() || expectedKey.empty()) {
        return false;
    }
    std::string content;
    if (!read_small_text_file(path, content)) {
        return false;
    }
    if (content.find('\0') != std::string::npos) {
        return false;
    }
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= content.size()) {
        const size_t nl = content.find('\n', pos);
        std::string line = (nl == std::string::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            lines.push_back(std::move(line));
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    if (lines.size() != 3u) {
        return false;
    }
    if (lines[0] != "roundly-bench-cache-v1") {
        return false;
    }
    if (lines[1].compare(0, 4, "key=") != 0 || lines[2].compare(0, 3, "ms=") != 0) {
        return false;
    }
    std::string expectedAscii;
    expectedAscii.reserve(expectedKey.size());
    for (wchar_t ch : expectedKey) {
        if (ch < 0x20 || ch > 0x7E) {
            return false;
        }
        expectedAscii.push_back(static_cast<char>(ch));
    }
    if (lines[1].substr(4) != expectedAscii) {
        return false;
    }
    double parsed = 0.0;
    if (!parse_bench_ms_token(lines[2].substr(3), parsed)) {
        return false;
    }
    outAvgGpuMs = parsed;
    return true;
}

bool GlassRenderer::SaveBenchCache(const std::wstring& path, const std::wstring& key, double avgGpuMs) {
    if (path.empty() || key.empty()) {
        return false;
    }
    if (!std::isfinite(avgGpuMs) || avgGpuMs < 0.001 || avgGpuMs > 50.0) {
        return false;
    }
    std::string keyAscii;
    keyAscii.reserve(key.size());
    for (wchar_t ch : key) {
        if (ch < 0x20 || ch > 0x7E) {
            return false;
        }
        keyAscii.push_back(static_cast<char>(ch));
    }
    if (!ensure_parent_directories(path)) {
        return false;
    }
    char valueBuf[48]{};
    std::snprintf(valueBuf, sizeof(valueBuf), "%.6f", avgGpuMs);
    std::string content;
    content.reserve(128u);
    content += "roundly-bench-cache-v1\nkey=";
    content += keyAscii;
    content += "\nms=";
    content += valueBuf;
    content += "\n";

    const uint64_t seq = g_benchCacheTempSeq.fetch_add(1u, std::memory_order_relaxed);
    const std::wstring tmpPath = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetCurrentThreadId()) + L"." + std::to_wstring(seq);
    HANDLE h = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    if (ok && written == static_cast<DWORD>(content.size())) {
        FlushFileBuffers(h);
    }
    CloseHandle(h);
    if (!ok || written != static_cast<DWORD>(content.size())) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    bool moved = false;
    for (int attempt = 0; attempt < 16 && !moved; ++attempt) {
        moved = MoveFileExW(
            tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        if (!moved) {
            SwitchToThread();
        }
    }
    if (!moved) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

HRESULT GlassRenderer::RunStartupMiniBenchmarkCached(uint32_t frameCount, double& outAvgGpuMs, bool& outCacheHit) {
    outAvgGpuMs = 0.0;
    outCacheHit = false;
    const std::wstring path = DefaultBenchCachePath();
    std::wstring key;
    BenchCacheIdentity identity{};
    const bool haveKey = !path.empty() && QueryBenchCacheIdentity(identity);
    if (haveKey) {
        key = FormatBenchCacheKey(identity);
        double cached = 0.0;
        if (LoadBenchCache(path, key, cached)) {
            outAvgGpuMs = cached;
            outCacheHit = true;
            return S_OK;
        }
    }
    const HRESULT hr = RunStartupMiniBenchmark(frameCount, outAvgGpuMs);
    if (SUCCEEDED(hr) && haveKey && std::isfinite(outAvgGpuMs) &&
        outAvgGpuMs >= 0.001 && outAvgGpuMs <= 50.0) {
        SaveBenchCache(path, key, outAvgGpuMs);
    }
    return hr;
}

void GlassRenderer::mark_surface_counted() noexcept {
    if (!m_statsSurfaceCounted) {
        stats_add_surfaces(1);
        m_statsSurfaceCounted = true;
    }
}

void GlassRenderer::mark_backdrop_counted(bool active) noexcept {
    if (active && !m_statsBackdropCounted) {
        stats_add_backdrops(1);
        m_statsBackdropCounted = true;
    } else if (!active && m_statsBackdropCounted) {
        stats_add_backdrops(-1);
        m_statsBackdropCounted = false;
    }
}

void GlassRenderer::release_tracked_stats() noexcept {
    if (m_statsPipelineCounted) {
        stats_add_pipelines(-1);
        m_statsPipelineCounted = false;
    }
    if (m_statsSurfaceCounted) {
        stats_add_surfaces(-1);
        m_statsSurfaceCounted = false;
    }
    mark_backdrop_counted(false);
}

uint32_t GlassRenderer::GetDeviceShaderCacheEntries() noexcept {
    std::lock_guard<std::mutex> lock(g_deviceCacheMutex);
    uint32_t count = 0;
    for (const auto& [dev, entries] : g_deviceShaderCaches) {
        (void)dev;
        count += static_cast<uint32_t>(entries.size());
    }
    return count;
}

bool GlassRenderer::DeviceShaderCacheRetainsBytecodeVectorsForTests() noexcept {
    return sizeof(DeviceShaderCacheState) >
        (sizeof(ID3D11Device*) + sizeof(uint64_t) + 4u * sizeof(winrt::com_ptr<IUnknown>) + sizeof(uint64_t));
}

void GlassRenderer::SetTestShaderBytecodeOverrideForTests(
    const std::vector<uint8_t>& vsBytes,
    const std::vector<uint8_t>& psBytes) {
    std::lock_guard<std::mutex> lock(g_testHooksMutex);
    g_testShaderOverrideVs = vsBytes;
    g_testShaderOverridePs = psBytes;
    g_testShaderOverrideActive = !vsBytes.empty() && !psBytes.empty();
}

void GlassRenderer::ClearTestShaderBytecodeOverrideForTests() {
    std::lock_guard<std::mutex> lock(g_testHooksMutex);
    g_testShaderOverrideActive = false;
    g_testShaderOverrideVs.clear();
    g_testShaderOverridePs.clear();
}

void GlassRenderer::SetTestResizeBuffersFailureForTests(HRESULT hr, int count) {
    g_testResizeBuffersHr.store(hr);
    g_testResizeBuffersFailCount.store(count);
}

void GlassRenderer::SetTestCreateRtvFailureForTests(HRESULT hr, int count) {
    g_testCreateRtvHr.store(hr);
    g_testCreateRtvFailCount.store(count);
}

void GlassRenderer::SetTestPresentFailureForTests(HRESULT hr, int count) {
    g_testPresentHr.store(hr);
    g_testPresentFailCount.store(count);
}

void GlassRenderer::SetTestQueryWaitTimeoutMsForTests(uint32_t timeoutMs) {
    g_testQueryTimeoutMs.store(timeoutMs == 0u ? 1u : timeoutMs);
}

void GlassRenderer::SimulateDeviceLostForTests(HRESULT reason) noexcept {
    m_deviceLost = true;
    m_deviceRemovedReason = (reason == S_OK) ? DXGI_ERROR_DEVICE_REMOVED : reason;
}

bool GlassRenderer::CollectQuerySlotFromCallbackForTests(
    const std::function<HRESULT(void* async, void* dst, UINT size, UINT flags)>& getData,
    uint32_t timeoutMs,
    bool& outTimedOut,
    HRESULT& outLastHr) {
    outTimedOut = false;
    outLastHr = S_OK;
    if (!getData) {
        outLastHr = E_INVALIDARG;
        return false;
    }
    const ULONGLONG startMs = GetTickCount64();
    const ULONGLONG deadlineMs = startMs + std::max<uint32_t>(1u, timeoutMs);
    const auto poll = [&](void* async, void* dst, UINT sz) -> HRESULT {
        for (;;) {
            HRESULT hr = getData(async, dst, sz, 0u);
            if (hr != S_FALSE) {
                outLastHr = hr;
                return hr;
            }
            if (GetTickCount64() >= deadlineMs) {
                outTimedOut = true;
                outLastHr = S_FALSE;
                return S_FALSE;
            }
            Sleep(1);
        }
    };
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    HRESULT hrDj = poll(reinterpret_cast<void*>(static_cast<uintptr_t>(1)), &dj, sizeof(dj));
    if (hrDj != S_OK) {
        return false;
    }
    UINT64 t0 = 0;
    HRESULT hrStart = poll(reinterpret_cast<void*>(static_cast<uintptr_t>(2)), &t0, sizeof(t0));
    if (hrStart != S_OK) {
        return false;
    }
    UINT64 t1 = 0;
    HRESULT hrEnd = poll(reinterpret_cast<void*>(static_cast<uintptr_t>(3)), &t1, sizeof(t1));
    if (hrEnd != S_OK) {
        return false;
    }
    return !dj.Disjoint && dj.Frequency != 0 && t1 >= t0;
}

GpuResourceStats GlassRenderer::QueryGpuResourceStats() noexcept {
    std::lock_guard<std::mutex> lock(g_gpuStatsMutex);
    return g_gpuStats;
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
    release_tracked_stats();
    if (m_deviceShaderCache) {
        release_device_shader_cache(m_deviceShaderCache);
        m_deviceShaderCache.reset();
    }
    m_idleGpuReleased = false;
    for (auto& q : m_queries) {
        q.disjoint = nullptr;
        q.start = nullptr;
        q.end = nullptr;
        q.inFlight = false;
    }
    m_prevMicaSrv = nullptr;
    m_prevBlurredSrv = nullptr;
    m_prevBackdropSrv = nullptr;
    m_prevBackdropW = 0u;
    m_prevBackdropH = 0u;
    m_prevBlurredW = 0u;
    m_prevBlurredH = 0u;
    m_prevBackdropUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_prevMicaUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_prevBackdropTiled = false;
    m_crossfadeAlpha = 1.0f;
    m_activeMicaSrv = nullptr;
    m_activeBlurredSrv = nullptr;
    m_activeBackdropSrv = nullptr;
    m_activeBackdropW = 0u;
    m_activeBackdropH = 0u;
    m_activeBlurredW = 0u;
    m_activeBlurredH = 0u;
    m_micaUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_wallpaper = {};
    m_systemLight = false;
    m_adaptiveColor = false;
    m_customOverride = false;
    m_hasDaemonAppearance = false;
    m_daemonAppearance = {};
    m_resolvedAppearance = {};
    m_displayAppearance = {};
    m_hasDisplayAppearance = false;
    m_animateAppearance = false;
    m_appearanceTransitionDurationMs = 180u;
    m_appearanceTransition = {};
    m_scissorRasterizer = nullptr;
    m_sampler = nullptr;
    m_shapeSrv = nullptr;
    m_shapeBuffer = nullptr;
    m_constantBuffer = nullptr;
    m_ps = nullptr;
    m_vs = nullptr;
    m_rtv = nullptr;
    m_offscreenTex = nullptr;
    if (m_frameLatencyWaitableObject) {
        CloseHandle(m_frameLatencyWaitableObject);
        m_frameLatencyWaitableObject = nullptr;
    }
    m_swapChainFlags = 0u;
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
    m_taskbarEdge = TaskbarEdge::Bottom;
    m_hasExplicitTaskbarEdge = false;
    m_previewBackdropMode = false;
    m_isSwatchMode = false;
    m_lastGpuMs = 0.0f;
    m_hasValidGpuMs = false;
    m_deviceLost = false;
    m_deviceRemovedReason = S_OK;
    m_idleGpuReleased = false;
    m_shapesSource.clear();
    m_shapeSourceIndices.clear();
    m_visualStates.clear();
    m_shapesGpu.clear();
    m_previewHoverTransitions.clear();
    m_previewPressTransitions.clear();
    m_shapesDirty = true;
    m_shapeMaxHover = 0.0f;
    m_shapeMaxPress = 0.0f;
    m_pointerPositionValid = false;
    m_pointerPositionOverride = false;
    m_previewHoverTarget = -1;
    m_previewPressTarget = -1;
    m_previewMotionDirty = false;
    m_suppressGpuTiming = false;
    m_motionOptics[0] = m_motionOptics[1] = m_motionOptics[2] = m_motionOptics[3] = 0.0f;
    m_motionHover = m_motionPress = 0.0f;
    m_externalGlintActive = true;
    m_lastScissorRect = D3D11_RECT{ 0, 0, 0, 0 };
    m_scissorEnabledForTests = true;
}

HRESULT GlassRenderer::Resize(uint32_t widthPx, uint32_t heightPx) {
    if (!m_device || !m_context) return E_UNEXPECTED;
    widthPx = std::max(1u, widthPx);
    heightPx = std::max(1u, heightPx);
    const bool sameSize = (widthPx == m_width && heightPx == m_height);
    if (sameSize && m_rtv) {
        return S_OK;
    }

    const auto create_target_with_fault = [&]() -> HRESULT {
        const HRESULT forced = take_test_fault(g_testCreateRtvHr, g_testCreateRtvFailCount);
        if (FAILED(forced)) {
            return forced;
        }
        if (m_swapChain) {
            return CreateRenderTargetViewFromSwapChain();
        }
        return CreateOffscreenTarget(m_width, m_height);
    };

    if (sameSize) {
        // Previous resize left dimensions updated but RTV missing: never report success without a valid view.
        const HRESULT hrRecreate = create_target_with_fault();
        if (FAILED(hrRecreate)) {
            RecordIfDeviceLost(hrRecreate);
            return hrRecreate;
        }
        if (!m_rtv) {
            return E_FAIL;
        }
        if (m_hasPreviewConfig) {
            std::vector<RoundlyShapeRect> shapes;
            BuildPreviewShapes(m_previewConfig, m_width, m_height, shapes, m_previewEdge, m_dpi);
            SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
            RefreshPreviewUvRect();
        }
        return S_OK;
    }

    ID3D11RenderTargetView* nullRtv = nullptr;
    m_context->OMSetRenderTargets(1, &nullRtv, nullptr);
    m_rtv = nullptr;

    if (m_swapChain) {
        const HRESULT forcedResize = take_test_fault(g_testResizeBuffersHr, g_testResizeBuffersFailCount);
        HRESULT hr = forcedResize;
        if (SUCCEEDED(hr)) {
            hr = m_swapChain->ResizeBuffers(2, widthPx, heightPx, DXGI_FORMAT_B8G8R8A8_UNORM, m_swapChainFlags);
        }
        if (FAILED(hr)) {
            RecordIfDeviceLost(hr);
            // Old buffers remain valid after ResizeBuffers failure; restore previous view for old dimensions.
            if (m_width > 0 && m_height > 0) {
                if (SUCCEEDED(CreateRenderTargetViewFromSwapChain())) {
                    // Old size stays active.
                }
            }
            return hr;
        }
        m_width = widthPx;
        m_height = heightPx;
        const HRESULT forcedRtv = take_test_fault(g_testCreateRtvHr, g_testCreateRtvFailCount);
        hr = FAILED(forcedRtv) ? forcedRtv : CreateRenderTargetViewFromSwapChain();
        if (FAILED(hr) || !m_rtv) {
            const HRESULT result = FAILED(hr) ? hr : E_FAIL;
            RecordIfDeviceLost(result);
            return result;
        }
    } else {
        const uint32_t oldW = m_width;
        const uint32_t oldH = m_height;
        m_width = widthPx;
        m_height = heightPx;
        const HRESULT forcedRtv = take_test_fault(g_testCreateRtvHr, g_testCreateRtvFailCount);
        HRESULT hr = FAILED(forcedRtv) ? forcedRtv : CreateOffscreenTarget(widthPx, heightPx);
        if (FAILED(hr) || !m_rtv) {
            const HRESULT result = FAILED(hr) ? hr : E_FAIL;
            RecordIfDeviceLost(result);
            if (oldW > 0 && oldH > 0) {
                m_width = oldW;
                m_height = oldH;
                CreateOffscreenTarget(oldW, oldH);
            } else {
                m_width = 0;
                m_height = 0;
            }
            return result;
        }
    }

    if (!m_rtv) {
        return E_FAIL;
    }
    if (m_hasPreviewConfig) {
        std::vector<RoundlyShapeRect> shapes;
        BuildPreviewShapes(m_previewConfig, m_width, m_height, shapes, m_previewEdge, m_dpi);
        SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
        RefreshPreviewUvRect();
    }
    return S_OK;
}

uint64_t GlassRenderer::NowQpc() noexcept {
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return static_cast<uint64_t>(counter.QuadPart);
}

void GlassRenderer::CommitResolvedAppearance(const roundly::ResolvedMaterialAppearance& next, bool allowAnimate) noexcept {
    const bool snap = !m_hasDisplayAppearance || !allowAnimate || !m_animateAppearance ||
        m_appearanceTransitionDurationMs == 0u ||
        appearance_critical_bits(m_displayAppearance) != appearance_critical_bits(next) ||
        appearance_critical_bits(m_resolvedAppearance) != appearance_critical_bits(next);
    const bool targetUnchanged = m_hasDisplayAppearance && roundly::same_resolved_appearance(m_resolvedAppearance, next);
    m_resolvedAppearance = next;
    if (snap) {
        m_displayAppearance = next;
        m_hasDisplayAppearance = true;
        m_appearanceTransition = {};
        return;
    }
    if (m_appearanceTransition.active) {
        if (roundly::same_resolved_appearance(m_appearanceTransition.target, next)) {
            return;
        }
        // Continue from the currently visible blend instead of jumping back to the old start.
    } else if (targetUnchanged) {
        return;
    }
    m_appearanceTransition.from = m_displayAppearance;
    m_appearanceTransition.target = next;
    m_appearanceTransition.startQpc = NowQpc();
    m_appearanceTransition.durationMs = m_appearanceTransitionDurationMs;
    m_appearanceTransition.active = true;
}

void GlassRenderer::RecomputeLocalAppearance() noexcept {
    roundly::ResolvedMaterialAppearance next{};
    if (m_hasDaemonAppearance) {
        next = roundly::appearance_from_payload(m_daemonAppearance);
    } else {
        roundly::AppearanceContext ctx{};
        ctx.systemLight = m_systemLight;
        ctx.adaptiveWallpaperColor = m_adaptiveColor;
        ctx.customOverride = m_customOverride;
        ctx.transparencyEnabled = true;
        ctx.surfaceReady = (m_activeBackdropSrv != nullptr);
        next = roundly::resolve_material_appearance(m_material, m_wallpaper.analysis, ctx);
    }
    CommitResolvedAppearance(next, true);
}

void GlassRenderer::ApplyMaterialAndNormalize(const GlassMaterialParams& material) noexcept {
    m_material = material;
    if (!m_hasPreviewConfig) {
        const MaterialId mid = material_id_from_kind(static_cast<MaterialKind>(material.material));
        const GlassMaterialParams defMat = make_material(mid);
        const bool customTintDiff =
            (std::fabs(material.tintR - defMat.tintR) > 0.015f) ||
            (std::fabs(material.tintG - defMat.tintG) > 0.015f) ||
            (std::fabs(material.tintB - defMat.tintB) > 0.015f) ||
            (material.material != static_cast<uint32_t>(MaterialKind::LiquidGlassIos26) &&
             material.material != static_cast<uint32_t>(MaterialKind::LiquidGlassIos27) &&
             std::fabs(material.tintOpacity - defMat.tintOpacity) > 0.025f);
        m_customOverride = customTintDiff;
    }
    // Normalize only the render copy. Wire snapshots and migration inputs remain untouched.
    m_material = roundly::normalize_liquid_render_optics(m_material);
}

void GlassRenderer::SetMaterial(const GlassMaterialParams& material) {
    m_hasDaemonAppearance = false;
    ApplyMaterialAndNormalize(material);
    RecomputeLocalAppearance();
}

void GlassRenderer::SetMaterialAndAppearance(
    const GlassMaterialParams& material,
    const RoundlyMonitorAppearancePayload& appearance) noexcept {
    if (!roundly::is_valid_monitor_appearance_payload(appearance)) {
        m_hasDaemonAppearance = false;
        ApplyMaterialAndNormalize(material);
        RecomputeLocalAppearance();
        return;
    }
    ApplyMaterialAndNormalize(material);
    m_daemonAppearance = appearance;
    m_hasDaemonAppearance = true;
    m_systemLight = ((appearance.flags & roundly::kAppearanceLight) != 0u);
    m_adaptiveColor = ((appearance.flags & roundly::kAppearanceAdaptive) != 0u);
    m_customOverride = ((appearance.flags & roundly::kAppearanceCustom) != 0u);
    CommitResolvedAppearance(roundly::appearance_from_payload(appearance), true);
}

void GlassRenderer::SetCursor(float x, float y) {
    m_cursorX = x;
    m_cursorY = y;
    m_pointerPositionValid = std::isfinite(x) && std::isfinite(y);
    m_pointerPositionOverride = true;
}

void GlassRenderer::SetPointerPosition(float x, float y, bool valid) noexcept {
    m_cursorX = x;
    m_cursorY = y;
    m_pointerPositionValid = valid && std::isfinite(x) && std::isfinite(y);
    m_pointerPositionOverride = true;
}

void GlassRenderer::ClearPointerPosition() noexcept {
    m_cursorX = 0.0f;
    m_cursorY = 0.0f;
    m_pointerPositionValid = false;
    m_pointerPositionOverride = true;
}

void GlassRenderer::SetDpi(uint32_t dpi) noexcept {
    const uint32_t nextDpi = (dpi > 0u) ? dpi : 96u;
    if (nextDpi == m_dpi) {
        return;
    }
    m_dpi = nextDpi;
    if (m_hasPreviewConfig && m_width > 0 && m_height > 0) {
        std::vector<RoundlyShapeRect> shapes;
        BuildPreviewShapes(m_previewConfig, m_width, m_height, shapes, m_previewEdge, m_dpi);
        SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
    }
}

uint32_t GlassRenderer::PackShapeFlags(uint32_t wireFlags, const ShapeVisualState& state) noexcept {
    const auto unitByte = [](float value) noexcept {
        const float finite = std::isfinite(value) ? value : 0.0f;
        return static_cast<uint32_t>(std::lround(std::clamp(finite, 0.0f, 1.0f) * 255.0f));
    };
    const float presence = std::isfinite(state.presence) ? std::clamp(state.presence, 0.0f, 1.0f) : 1.0f;
    const uint32_t wireLow = wireFlags & 0xFFu;
    const uint32_t presenceByte = static_cast<uint32_t>(std::lround((1.0f - presence) * 255.0f));
    return wireLow | (presenceByte << 8u) | (unitByte(state.hover) << 16u) | (unitByte(state.press) << 24u);
}

void GlassRenderer::ApplyShapeVisualStates() noexcept {
    m_shapeMaxHover = 0.0f;
    m_shapeMaxPress = 0.0f;
    if (m_visualStates.empty()) {
        m_visualStates.resize(m_shapesSource.size(), ShapeVisualState{});
    }
    for (size_t i = 0; i < m_shapesSource.size(); ++i) {
        ShapeVisualState& state = m_visualStates[i];
        state.presence = std::isfinite(state.presence) ? std::clamp(state.presence, 0.0f, 1.0f) : 1.0f;
        state.hover = std::isfinite(state.hover) ? std::clamp(state.hover, 0.0f, 1.0f) : 0.0f;
        state.press = std::isfinite(state.press) ? std::clamp(state.press, 0.0f, 1.0f) : 0.0f;
        if (state.presence > 0.0001f) {
            m_shapeMaxHover = std::max(m_shapeMaxHover, state.hover);
            m_shapeMaxPress = std::max(m_shapeMaxPress, state.press);
        }
    }
    for (size_t gpuIndex = 0; gpuIndex < m_shapesGpu.size() && gpuIndex < m_shapeSourceIndices.size(); ++gpuIndex) {
        const uint32_t sourceIndex = m_shapeSourceIndices[gpuIndex];
        if (sourceIndex < m_visualStates.size()) {
            m_shapesGpu[gpuIndex].packedFlags = PackShapeFlags(m_shapesSource[sourceIndex].flags, m_visualStates[sourceIndex]);
        }
    }
    m_shapesDirty = true;
}

void GlassRenderer::SetShapes(const RoundlyShapeRect* shapes, uint32_t count) {
    SetShapes(shapes, count, nullptr);
}

void GlassRenderer::SetShapes(
    const RoundlyShapeRect* shapes,
    uint32_t count,
    const ShapeVisualState* visualStates) {
    m_isSwatchMode = false;
    const uint32_t clamped = std::min(count, kMaxShapes);
    m_shapesGpu.clear();
    m_shapesGpu.reserve(clamped);
    m_shapesSource.clear();
    m_shapeSourceIndices.clear();
    m_shapeSourceIndices.reserve(clamped);
    m_visualStates.clear();
    m_shapeMaxHover = 0.0f;
    m_shapeMaxPress = 0.0f;
    if (shapes && clamped > 0) {
        m_shapesSource.assign(shapes, shapes + clamped);
        m_visualStates.resize(clamped, ShapeVisualState{});
        if (visualStates) {
            std::copy_n(visualStates, clamped, m_visualStates.begin());
        }
        for (size_t i = 0; i < m_visualStates.size(); ++i) {
            ShapeVisualState& state = m_visualStates[i];
            state.presence = std::isfinite(state.presence) ? std::clamp(state.presence, 0.0f, 1.0f) : 1.0f;
            state.hover = std::isfinite(state.hover) ? std::clamp(state.hover, 0.0f, 1.0f) : 0.0f;
            state.press = std::isfinite(state.press) ? std::clamp(state.press, 0.0f, 1.0f) : 0.0f;
            if (state.presence > 0.0001f) {
                m_shapeMaxHover = std::max(m_shapeMaxHover, state.hover);
                m_shapeMaxPress = std::max(m_shapeMaxPress, state.press);
            }
        }
    }

    const auto smoothstepf = [](float edge0, float edge1, float x) noexcept {
        const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };

    if (!m_shapesSource.empty()) {
        // Stable group ordering preserves source order inside each island and keeps visual-state indices aligned.
        // Stack-only insertion sort (<= kMaxShapes) replaces std::stable_sort here so the hot shape
        // path performs zero heap allocations while preserving tie order.
        m_shapeSourceIndices.resize(m_shapesSource.size());
        const uint32_t shapeCount = static_cast<uint32_t>(m_shapesSource.size());
        std::array<uint32_t, kMaxShapes> order{};
        bool alreadyOrdered = true;
        for (uint32_t i = 0; i < shapeCount; ++i) {
            order[i] = i;
            if (i > 0 && m_shapesSource[i].groupId < m_shapesSource[i - 1u].groupId) {
                alreadyOrdered = false;
            }
        }
        if (!alreadyOrdered) {
            for (uint32_t i = 1; i < shapeCount; ++i) {
                const uint32_t idx = order[i];
                const uint32_t keyGroup = m_shapesSource[idx].groupId;
                uint32_t j = i;
                while (j > 0 && m_shapesSource[order[j - 1u]].groupId > keyGroup) {
                    order[j] = order[j - 1u];
                    --j;
                }
                order[j] = idx;
            }
        }
        for (uint32_t i = 0; i < shapeCount; ++i) {
            m_shapeSourceIndices[i] = order[i];
        }

        for (const uint32_t idx : m_shapeSourceIndices) {
            const RoundlyShapeRect& s = m_shapesSource[idx];
            const float fullW = std::max(s.w, 1.0f);
            const float fullH = std::max(s.h, 1.0f);
            const float halfW = std::max(fullW * 0.5f, 0.5f);
            const float halfH = std::max(fullH * 0.5f, 0.5f);
            const float minSide = std::min(fullW, fullH);
            const float maxSide = std::max(fullW, fullH);
            const float clampedR = std::clamp(s.cornerRadius, 0.0f, minSide * 0.5f);
            const float expVal = (s.squircleExp >= 2.0f) ? s.squircleExp : 2.0f;

            GlassShapeGpu g{};
            g.rect[0] = s.x;
            g.rect[1] = s.y;
            g.rect[2] = s.w;
            g.rect[3] = s.h;
            g.cornerRadius = clampedR;
            g.squircleExp = expVal;
            g.groupId = static_cast<float>(s.groupId);
            g.packedFlags = PackShapeFlags(s.flags, m_visualStates[idx]);
            g.center[0] = s.x + halfW;
            g.center[1] = s.y + halfH;
            g.innerHalf[0] = halfW - clampedR;
            g.innerHalf[1] = halfH - clampedR;
            g.invSize[0] = 1.0f / fullW;
            g.invSize[1] = 1.0f / fullH;
            const float aspect = maxSide / std::max(minSide, 1.0f);
            const float rRatio = clampedR / std::max(minSide, 1.0f);
            const float isCircularArc = smoothstepf(0.44f, 0.485f, rRatio) * (1.0f - smoothstepf(2.05f, 2.35f, expVal));
            g.orbMask = (1.0f - smoothstepf(1.03f, 1.18f, aspect)) * isCircularArc;
            g.minSide = minSide;
            m_shapesGpu.push_back(g);
        }
    }

    m_shapesDirty = true;
    m_previewHoverTransitions.resize(m_shapesSource.size());
    m_previewPressTransitions.resize(m_shapesSource.size());
    if (m_previewHoverTarget >= static_cast<int32_t>(m_shapesSource.size())) m_previewHoverTarget = -1;
    if (m_previewPressTarget >= static_cast<int32_t>(m_shapesSource.size())) m_previewPressTarget = -1;
}

void GlassRenderer::UpdateShapeVisualStates(const ShapeVisualState* visualStates, uint32_t count) {
    if (!visualStates || count == 0u || count > m_visualStates.size()) {
        return;
    }
    std::copy_n(visualStates, count, m_visualStates.begin());
    ApplyShapeVisualStates();
}

void GlassRenderer::SetLayoutFrame(const RoundlyLayoutFrame& frame) {
    SetLayoutFrameWithStates(frame, nullptr, 0u);
}

void GlassRenderer::SetLayoutFrameWithStates(
    const RoundlyLayoutFrame& frame,
    const ShapeVisualState* visualStates,
    uint32_t stateCount) {
    m_hasPreviewConfig = false;
    m_previewBackdropMode = false;
    m_isSwatchMode = false;
    if (frame.edge <= static_cast<uint32_t>(TaskbarEdge::Bottom)) {
        m_taskbarEdge = static_cast<TaskbarEdge>(frame.edge);
        m_hasExplicitTaskbarEdge = true;
    }
    m_dpi = (frame.dpi > 0) ? frame.dpi : 96u;
    if (!m_pointerPositionOverride) {
        m_cursorX = frame.cursorX;
        m_cursorY = frame.cursorY;
        m_pointerPositionValid = std::isfinite(frame.cursorX) && std::isfinite(frame.cursorY);
    }
    const uint32_t clampedShapes = std::min(frame.shapeCount, kMaxShapes);
    if (!visualStates || stateCount == 0u || clampedShapes == 0u) {
        SetShapes(frame.shapes, frame.shapeCount, nullptr);
        return;
    }
    if (stateCount >= clampedShapes) {
        SetShapes(frame.shapes, frame.shapeCount, visualStates);
        return;
    }
    std::array<ShapeVisualState, kMaxShapes> paddedStates{};
    std::copy_n(visualStates, stateCount, paddedStates.begin());
    SetShapes(frame.shapes, frame.shapeCount, paddedStates.data());
}

void GlassRenderer::SetPreviewEdge(TaskbarEdge edge) {
    const uint32_t raw = static_cast<uint32_t>(edge);
    m_previewEdge = (raw <= static_cast<uint32_t>(TaskbarEdge::Bottom)) ? edge : TaskbarEdge::Bottom;
    m_taskbarEdge = m_previewEdge;
    m_hasExplicitTaskbarEdge = true;
    if (m_hasPreviewConfig && m_width > 0 && m_height > 0) {
        std::vector<RoundlyShapeRect> shapes;
        BuildPreviewShapes(m_previewConfig, m_width, m_height, shapes, m_previewEdge, m_dpi);
        SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
        RefreshPreviewUvRect();
    }
}

void GlassRenderer::SetTaskbarEdge(TaskbarEdge edge) noexcept {
    const uint32_t raw = static_cast<uint32_t>(edge);
    m_taskbarEdge = (raw <= static_cast<uint32_t>(TaskbarEdge::Bottom)) ? edge : TaskbarEdge::Bottom;
    m_hasExplicitTaskbarEdge = true;
}

void GlassRenderer::SetPreviewBackdropMode(bool enabled) noexcept {
    m_previewBackdropMode = enabled;
}

void GlassRenderer::SetSwatchShape(const RoundlyShapeRect& shape) {
    SetShapes(&shape, 1u);
    m_isSwatchMode = true;
}

void GlassRenderer::SetConfigForPreview(const RoundlyConfigSnapshot& cfg) {
    m_previewConfig = cfg;
    m_hasPreviewConfig = true;
    m_previewBackdropMode = false;
    m_isSwatchMode = false;
    m_taskbarEdge = m_previewEdge;
    m_hasExplicitTaskbarEdge = true;
    m_material = roundly::normalize_liquid_render_optics(cfg.baseMaterial);
    const DecodedMaterialCode dm = roundly::decode_material_code(cfg.activePresetIndex);
    m_adaptiveColor = dm.adaptiveWallpaperColor;
    m_customOverride = (dm.variant == roundly::kVariantCustom);
    m_hasDaemonAppearance = false;
    RecomputeLocalAppearance();
    std::vector<RoundlyShapeRect> shapes;
    BuildPreviewShapes(cfg, m_width, m_height, shapes, m_previewEdge, m_dpi);
    SetShapes(shapes.data(), static_cast<uint32_t>(shapes.size()));
}

void GlassRenderer::SetConfigForInitial(const RoundlyConfigSnapshot& cfg) {
    m_previewConfig = cfg;
    m_hasPreviewConfig = false;
    m_previewBackdropMode = false;
    m_material = roundly::normalize_liquid_render_optics(cfg.baseMaterial);
    const DecodedMaterialCode dm = roundly::decode_material_code(cfg.activePresetIndex);
    m_adaptiveColor = dm.adaptiveWallpaperColor;
    m_customOverride = (dm.variant == roundly::kVariantCustom);
    m_hasDaemonAppearance = false;
    RecomputeLocalAppearance();
    SetShapes(nullptr, 0u);
}

void GlassRenderer::SetPreviewSystemLight(bool light) noexcept {
    m_systemLight = light;
    if (!m_hasDaemonAppearance) {
        RecomputeLocalAppearance();
    }
}

void GlassRenderer::SetAppearance(const RoundlyMonitorAppearancePayload& appearance) noexcept {
    if (!roundly::is_valid_monitor_appearance_payload(appearance)) {
        return;
    }
    m_daemonAppearance = appearance;
    m_hasDaemonAppearance = true;
    m_systemLight = ((appearance.flags & roundly::kAppearanceLight) != 0u);
    m_adaptiveColor = ((appearance.flags & roundly::kAppearanceAdaptive) != 0u);
    m_customOverride = ((appearance.flags & roundly::kAppearanceCustom) != 0u);
    CommitResolvedAppearance(roundly::appearance_from_payload(appearance), true);
}

void GlassRenderer::ClearAppearance() noexcept {
    m_hasDaemonAppearance = false;
    m_daemonAppearance = {};
    RecomputeLocalAppearance();
}

void GlassRenderer::SetAppearanceAnimationEnabled(bool enabled) noexcept {
    m_animateAppearance = enabled;
    if (!enabled && m_appearanceTransition.active) {
        m_displayAppearance = m_resolvedAppearance;
        m_hasDisplayAppearance = true;
        m_appearanceTransition = {};
    }
}

void GlassRenderer::SetAppearanceTransitionDurationMs(uint32_t durationMs) noexcept {
    m_appearanceTransitionDurationMs = durationMs;
}

void GlassRenderer::BeginAppearanceTransition(const roundly::ResolvedMaterialAppearance& target, uint64_t nowQpc) noexcept {
    const bool snap = !m_hasDisplayAppearance || m_appearanceTransitionDurationMs == 0u ||
        appearance_critical_bits(m_displayAppearance) != appearance_critical_bits(target) ||
        appearance_critical_bits(m_resolvedAppearance) != appearance_critical_bits(target);
    if (snap) {
        m_systemLight = ((target.flags & roundly::kAppearanceLight) != 0u);
        m_resolvedAppearance = target;
        m_displayAppearance = target;
        m_hasDisplayAppearance = true;
        m_appearanceTransition = {};
        return;
    }
    m_systemLight = ((target.flags & roundly::kAppearanceLight) != 0u);
    m_resolvedAppearance = target;
    if (roundly::same_resolved_appearance(m_displayAppearance, target)) {
        m_appearanceTransition = {};
        return;
    }
    if (m_appearanceTransition.active &&
        roundly::same_resolved_appearance(m_appearanceTransition.target, target)) {
        return;
    }
    m_appearanceTransition.from = m_displayAppearance;
    m_appearanceTransition.target = target;
    m_appearanceTransition.startQpc = nowQpc;
    m_appearanceTransition.durationMs = m_appearanceTransitionDurationMs;
    m_appearanceTransition.active = true;
}

bool GlassRenderer::TickAppearanceTransition(uint64_t nowQpc) noexcept {
    if (!m_appearanceTransition.active) {
        return false;
    }
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    const double freqD = (freq.QuadPart > 0) ? static_cast<double>(freq.QuadPart) : 1.0;
    const double elapsedMs = (nowQpc > m_appearanceTransition.startQpc)
        ? (static_cast<double>(nowQpc - m_appearanceTransition.startQpc) * 1000.0 / freqD)
        : 0.0;
    const double durationMs = static_cast<double>(m_appearanceTransition.durationMs);
    if (durationMs <= 0.0 || elapsedMs >= durationMs) {
        m_displayAppearance = m_appearanceTransition.target;
        m_appearanceTransition = {};
        return false;
    }
    const float t = static_cast<float>(elapsedMs / durationMs);
    const float eased = t * t * (3.0f - 2.0f * t);
    m_displayAppearance = roundly::lerp_resolved_appearance_linear(
        m_appearanceTransition.from, m_appearanceTransition.target, eased);
    return true;
}

void GlassRenderer::AdvanceAppearanceTransitionForTests(float t) noexcept {
    if (!m_appearanceTransition.active) {
        return;
    }
    const float k = std::isfinite(t) ? std::clamp(t, 0.0f, 1.0f) : 1.0f;
    m_displayAppearance = roundly::lerp_resolved_appearance_linear(
        m_appearanceTransition.from, m_appearanceTransition.target, k);
    if (k >= 1.0f) {
        m_displayAppearance = m_appearanceTransition.target;
        m_appearanceTransition = {};
    }
}

void GlassRenderer::SetMotionOptics(float hover, float press, float parallaxDip, bool shaderGlintEnabled) noexcept {
    m_motionOptics[0] = std::isfinite(hover) ? std::clamp(hover, 0.0f, 1.0f) : 0.0f;
    m_motionOptics[1] = std::isfinite(press) ? std::clamp(press, 0.0f, 1.0f) : 0.0f;
    m_motionOptics[2] = std::max(0.0f, std::isfinite(parallaxDip) ? parallaxDip : 0.0f);
    m_motionOptics[3] = shaderGlintEnabled ? 1.0f : 0.0f;
}

void GlassRenderer::SetMotionPointer(bool hovered, bool pressed) noexcept {
    m_motionHover = hovered ? 1.0f : 0.0f;
    m_motionPress = pressed ? 1.0f : 0.0f;
    const LiquidMotionOptics optics = compute_liquid_motion_optics(
        m_motionHover, m_motionPress, m_externalGlintActive);
    SetMotionOptics(optics.hover, optics.press, optics.parallaxDip, optics.shaderGlintEnabled > 0.5f);
}

void GlassRenderer::SetExternalGlintActive(bool active) noexcept {
    m_externalGlintActive = active;
    // Ownership changes only shader-glint permission. Continuous hover/press/parallax stay untouched.
    m_motionOptics[3] = active ? 0.0f : 1.0f;
}

int GlassRenderer::HitTestShape(float xPx, float yPx) const noexcept {
    if (!std::isfinite(xPx) || !std::isfinite(yPx)) {
        return -1;
    }
    for (size_t i = m_shapesSource.size(); i-- > 0u;) {
        const RoundlyShapeRect& s = m_shapesSource[i];
        if (i < m_visualStates.size() && m_visualStates[i].presence <= 0.0001f) {
            continue;
        }
        const float halfW = std::max(s.w * 0.5f, 0.5f);
        const float halfH = std::max(s.h * 0.5f, 0.5f);
        const float radius = std::clamp(s.cornerRadius, 0.0f, std::min(halfW, halfH));
        const float qx = std::fabs(xPx - (s.x + halfW)) - (halfW - radius);
        const float qy = std::fabs(yPx - (s.y + halfH)) - (halfH - radius);
        const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) - radius;
        if (outside <= 0.0f) {
            return static_cast<int>(i);
        }
        const float exponent = std::clamp(s.squircleExp, 2.0f, 16.0f);
        if (exponent > 2.01f && qx > 0.0f && qy > 0.0f) {
            const float nx = qx / std::max(radius, 0.5f);
            const float ny = qy / std::max(radius, 0.5f);
            if (std::pow(nx, exponent) + std::pow(ny, exponent) <= 1.0f) {
                return static_cast<int>(i);
            }
        }
    }
    return -1;
}

void GlassRenderer::BeginPreviewValueTransition(
    size_t index,
    bool hover,
    float target,
    uint64_t nowQpc,
    uint32_t durationMs) noexcept {
    if (index >= m_visualStates.size()) {
        return;
    }
    auto& transitions = hover ? m_previewHoverTransitions : m_previewPressTransitions;
    if (transitions.size() != m_visualStates.size()) {
        transitions.resize(m_visualStates.size());
    }
    float& value = hover ? m_visualStates[index].hover : m_visualStates[index].press;
    PreviewValueTransition& transition = transitions[index];
    if (transition.active && transition.target == target) {
        return;
    }
    transition.from = value;
    transition.target = target;
    transition.startQpc = nowQpc;
    transition.durationMs = durationMs;
    transition.active = std::fabs(target - value) > 0.0001f;
    m_previewMotionDirty = true;
}

void GlassRenderer::ResetPreviewPointerMotion() noexcept {
    for (auto& state : m_visualStates) {
        state.hover = 0.0f;
        state.press = 0.0f;
    }
    for (auto& transition : m_previewHoverTransitions) transition.active = false;
    for (auto& transition : m_previewPressTransitions) transition.active = false;
    m_previewHoverTarget = -1;
    m_previewPressTarget = -1;
    m_previewMotionDirty = false;
    SetMotionOptics(0.0f, 0.0f, 0.0f, !m_externalGlintActive);
    ApplyShapeVisualStates();
}

bool GlassRenderer::SetPreviewPointerPhase(uint32_t phase, float xPx, float yPx, uint64_t nowQpc) noexcept {
    if (phase >= static_cast<uint32_t>(roundly::MotionPointerPhase::Count)) {
        return false;
    }
    const auto typed = static_cast<roundly::MotionPointerPhase>(phase);
    if (typed == roundly::MotionPointerPhase::None ||
        typed == roundly::MotionPointerPhase::Cancel ||
        typed == roundly::MotionPointerPhase::CaptureLost) {
        ResetPreviewPointerMotion();
        SetPointerPosition(xPx, yPx, false);
        return true;
    }

    SetPointerPosition(xPx, yPx, typed != roundly::MotionPointerPhase::Leave);
    const int hit = HitTestShape(xPx, yPx);
    if (typed == roundly::MotionPointerPhase::Down) {
        if (hit >= 0) {
            if (m_previewPressTarget >= 0 && m_previewPressTarget != hit) {
                BeginPreviewValueTransition(static_cast<size_t>(m_previewPressTarget), false, 0.0f, nowQpc, 130u);
            }
            m_previewPressTarget = hit;
            BeginPreviewValueTransition(static_cast<size_t>(hit), false, 1.0f, nowQpc,
                roundly::kMotionPressDurationMs);
        }
    } else if (typed == roundly::MotionPointerPhase::Up) {
        if (m_previewPressTarget >= 0) {
            const size_t index = static_cast<size_t>(m_previewPressTarget);
            if (index < m_previewPressTransitions.size() && index < m_visualStates.size()) {
                const auto& transition = m_previewPressTransitions[index];
                if (transition.active && transition.target == 1.0f && m_visualStates[index].press < 0.05f) {
                    // Preserve a visible short impulse when Down and Up arrive before the first sampled tick.
                    m_visualStates[index].press = 0.35f;
                }
            }
            BeginPreviewValueTransition(static_cast<size_t>(m_previewPressTarget), false, 0.0f, nowQpc, 130u);
        }
        m_previewPressTarget = -1;
        } else if (typed == roundly::MotionPointerPhase::Leave) {
        if (m_previewPressTarget >= 0) {
            BeginPreviewValueTransition(static_cast<size_t>(m_previewPressTarget), false, 0.0f, nowQpc, 130u);
        }
        m_previewPressTarget = -1;
        }

    if (hit != m_previewHoverTarget) {
        if (m_previewHoverTarget >= 0) {
            BeginPreviewValueTransition(static_cast<size_t>(m_previewHoverTarget), true, 0.0f, nowQpc,
                roundly::kMotionHoverExitDefaultMs);
        }
        m_previewHoverTarget = hit;
        if (hit >= 0) {
            BeginPreviewValueTransition(static_cast<size_t>(hit), true, 1.0f, nowQpc,
                static_cast<uint32_t>(roundly::kMotionHoverPeriodDefaultMs));
        }
    }
    m_previewMotionDirty = true;
    return true;
}

bool GlassRenderer::TickPreviewPointerMotion(uint64_t nowQpc) noexcept {
    bool anyActive = false;
    bool changed = m_previewMotionDirty;
    const auto tickOne = [&](ShapeVisualState& state, PreviewValueTransition& transition, bool hover) {
        if (!transition.active) {
            return;
        }
        anyActive = true;
        const long double elapsed = nowQpc > transition.startQpc
            ? static_cast<long double>(nowQpc - transition.startQpc) * 1000.0L /
                static_cast<long double>(std::max<uint32_t>(1u, transition.durationMs))
            : 0.0L;
        float t = elapsed >= 1.0L ? 1.0f : static_cast<float>(elapsed);
        t = roundly::motion_clamp01(t);
        const float eased = hover && transition.target > transition.from
            ? roundly::motion_spring_response(t * static_cast<float>(transition.durationMs), roundly::MotionHoverSpring{})
            : roundly::motion_ease_out_cubic(t);
        float& value = hover ? state.hover : state.press;
        value = roundly::motion_lerp(transition.from, transition.target, eased);
        if (t >= 1.0f) {
            value = transition.target;
            transition.active = false;
        } else {
            changed = true;
        }
    };
    for (size_t i = 0; i < m_visualStates.size(); ++i) {
        if (i < m_previewHoverTransitions.size()) tickOne(m_visualStates[i], m_previewHoverTransitions[i], true);
        if (i < m_previewPressTransitions.size()) tickOne(m_visualStates[i], m_previewPressTransitions[i], false);
    }
    if (changed || anyActive) {
        ApplyShapeVisualStates();
        const roundly::LiquidMotionOptics optics = roundly::compute_liquid_motion_optics(
            m_shapeMaxHover, m_shapeMaxPress, m_externalGlintActive);
        SetMotionOptics(optics.hover, optics.press, optics.parallaxDip, optics.shaderGlintEnabled > 0.5f);
    }
    m_previewMotionDirty = false;
    return anyActive || changed;
}

void GlassRenderer::BuildPreviewShapes(
    const RoundlyConfigSnapshot& cfg,
    uint32_t widthPx,
    uint32_t heightPx,
    std::vector<RoundlyShapeRect>& outShapes,
    TaskbarEdge edge,
    uint32_t dpi) {
    outShapes.clear();
    if (widthPx == 0 || heightPx == 0) return;

    const float dpiScale = std::max(0.5f, static_cast<float>(dpi > 0u ? dpi : 96u) / 96.0f);
    const float wDip = static_cast<float>(widthPx) / dpiScale;
    const float hDip = static_cast<float>(heightPx) / dpiScale;
    const LayoutGeometryParams& lay = cfg.baseLayout;
    const LayoutMode mode = static_cast<LayoutMode>(lay.mode);
    const bool vertical = (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right);
    const float mainLenDip = vertical ? hDip : wDip;
    const float crossLenDip = vertical ? wDip : hDip;

    float sizeFactor = 1.0f;
    switch (static_cast<TaskbarSizeMode>(lay.sizeMode)) {
        case TaskbarSizeMode::Compact:  sizeFactor = 0.84f; break;
        case TaskbarSizeMode::Spacious: sizeFactor = 1.16f; break;
        case TaskbarSizeMode::Custom:   sizeFactor = std::clamp(lay.customThicknessPx / 48.0f, 0.72f, 1.38f); break;
        case TaskbarSizeMode::Standard:
        default:                        sizeFactor = 1.0f; break;
    }

    const auto safe_clamp = [](float v, float lo, float hi) noexcept -> float {
        return std::clamp(v, lo, std::max(lo, hi));
    };

    float barThickDip = 48.0f;
    float uiScale = 1.0f;
    float edgeInsetDip = 0.0f;
    float endMarginDip = 12.0f;
    float availMainDip = 40.0f;

    if (vertical) {
        const float baseThickDip = safe_clamp(std::min(wDip, hDip) * 0.165f, 28.0f, 52.0f);
        barThickDip = safe_clamp(baseThickDip * sizeFactor, 26.0f, std::min(crossLenDip * 0.45f, 132.0f));
        uiScale = safe_clamp(barThickDip / 48.0f, 0.72f, 1.35f);
        edgeInsetDip = (mode == LayoutMode::Docked)
            ? 0.0f
            : safe_clamp(std::max(lay.outerMarginEdge, 3.0f) * uiScale * 1.4f, 6.0f, crossLenDip * 0.12f);
        endMarginDip = (mode == LayoutMode::Docked)
            ? 0.0f
            : safe_clamp(lay.outerMarginEnds * uiScale, 8.0f, mainLenDip * 0.10f);
        availMainDip = std::max(40.0f, mainLenDip - 2.0f * endMarginDip);
    } else {
        const float dDip = safe_clamp(wDip * 0.082f, 32.0f, 44.0f);
        const float baseThickDip = std::min(dDip + 4.0f, hDip * 0.42f);
        barThickDip = safe_clamp(baseThickDip * sizeFactor, 30.0f, std::min(hDip * 0.45f, 56.0f));
        uiScale = 1.0f;
        edgeInsetDip = (mode == LayoutMode::Docked)
            ? 0.0f
            : safe_clamp(std::max(lay.outerMarginEdge, 3.0f) * 2.0f, 12.0f, 16.0f);
        endMarginDip = (mode == LayoutMode::Docked)
            ? 0.0f
            : safe_clamp(lay.outerMarginEnds, 10.0f, 18.0f);
        availMainDip = std::max(40.0f, wDip - 2.0f * endMarginDip);
    }

    float crossStartDip = 0.0f;
    switch (edge) {
        case TaskbarEdge::Left:
            crossStartDip = edgeInsetDip;
            break;
        case TaskbarEdge::Top:
            crossStartDip = edgeInsetDip;
            break;
        case TaskbarEdge::Right:
            crossStartDip = std::max(0.0f, wDip - barThickDip - edgeInsetDip);
            break;
        case TaskbarEdge::Bottom:
        default:
            crossStartDip = std::max(0.0f, hDip - barThickDip - edgeInsetDip);
            break;
    }

    auto make_rect = [&](
        float mainStartDip,
        float mainSizeDip,
        float cornerRDip,
        float expVal,
        uint32_t groupId,
        uint32_t flags) -> RoundlyShapeRect {
        RoundlyShapeRect r{};
        if (vertical) {
            r.x = crossStartDip * dpiScale;
            r.y = mainStartDip * dpiScale;
            r.w = barThickDip * dpiScale;
            r.h = mainSizeDip * dpiScale;
        } else {
            r.x = mainStartDip * dpiScale;
            r.y = crossStartDip * dpiScale;
            r.w = mainSizeDip * dpiScale;
            r.h = barThickDip * dpiScale;
        }
        r.cornerRadius = std::clamp(cornerRDip * dpiScale, 0.0f, std::min(r.w, r.h) * 0.5f);
        r.squircleExp = std::max(expVal, 2.0f);
        r.groupId = groupId;
        r.flags = flags;
        return r;
    };

    const float baseExp = std::max(lay.squircleExp, 2.0f);
    const float gapDip = vertical
        ? safe_clamp(lay.islandGap * uiScale, 4.0f * uiScale, availMainDip * 0.055f)
        : safe_clamp(std::max(lay.islandGap, 6.0f), 6.0f, 10.0f);

    if (mode == LayoutMode::Docked) {
        outShapes.push_back(make_rect(0.0f, mainLenDip, 0.0f, 2.0f, 1u, 1u));
        return;
    }

    if (mode == LayoutMode::ChromebookPill && !vertical) {
        // Honor custom capsuleCornerRadius when < halfThickness (Fluent 9 DIP rounded-rect vs ChromeOS 50% stadium cap)
        const float scaledCapsRDip = lay.capsuleCornerRadius;
        const bool isStadiumCap = scaledCapsRDip >= (barThickDip * 0.45f);
        const float pillRDip = isStadiumCap ? (barThickDip * 0.5f) : std::clamp(scaledCapsRDip, 0.0f, barThickDip * 0.5f);
        const float pillExp = isStadiumCap ? 2.0f : baseExp;
        outShapes.push_back(make_rect(endMarginDip, availMainDip, pillRDip, pillExp, 1u, 1u));
        return;
    }

    if (mode == LayoutMode::Islands || (mode == LayoutMode::ChromebookPill && vertical)) {
        const float scaledCapsRDip = vertical ? (lay.capsuleCornerRadius * uiScale) : lay.capsuleCornerRadius;
        const bool isPillVertStadium = (mode == LayoutMode::ChromebookPill) && (scaledCapsRDip >= (barThickDip * 0.45f));
        const float radiusDip = isPillVertStadium
            ? (barThickDip * 0.5f)
            : std::clamp(scaledCapsRDip, 0.0f, barThickDip * 0.5f);
        const float shapeExp = isPillVertStadium ? 2.0f : baseExp;
        const float startLenDip = vertical
            ? safe_clamp(barThickDip * 0.88f, 22.0f, availMainDip * 0.18f)
            : safe_clamp(barThickDip * 1.10f, 28.0f, availMainDip * 0.20f);
        const float trayLenDip = vertical
            ? safe_clamp(availMainDip * 0.21f, barThickDip * 1.05f, barThickDip * 1.65f)
            : safe_clamp(barThickDip * 2.45f, 90.0f, 120.0f);
        const float maxAppsDip = std::max(24.0f, availMainDip - startLenDip - trayLenDip - 2.0f * gapDip);
        const float appsLenDip = vertical
            ? std::min(maxAppsDip * 0.82f, availMainDip * 0.44f)
            : std::min(maxAppsDip, availMainDip * 0.48f);

        const float s0 = endMarginDip;
        const float s2 = mainLenDip - endMarginDip - trayLenDip;
        const float minCenter = s0 + startLenDip + gapDip;
        const float maxCenter = std::max(minCenter, s2 - gapDip - appsLenDip);
        const float s1 = std::clamp((mainLenDip - appsLenDip) * 0.5f, minCenter, maxCenter);
        outShapes.push_back(make_rect(s0, startLenDip, radiusDip, shapeExp, 1u, 1u));
        outShapes.push_back(make_rect(s1, appsLenDip, radiusDip, shapeExp, 2u, 1u));
        // Carbon B1: the clock/tray island carries the WCAG AA text-corridor flag.
        outShapes.push_back(make_rect(
            s2, trayLenDip, radiusDip, shapeExp, 3u, 1u | roundly::kShapeFlagTextCorridor));
        return;
    }

    // IndividualElements (kShapeFlagElement = 2 disables sminBlend so circles never goo-merge)
    const bool compactVertPreview = vertical && (hDip < 360.0f);
    float btnDip = 0.0f;
    float btnGapDip = 0.0f;
    float grpGapDip = 0.0f;
    float trayDip = 0.0f;
    if (vertical) {
        const float rawBtnDip = barThickDip - 4.0f * uiScale;
        btnDip = compactVertPreview
            ? safe_clamp(rawBtnDip, 16.0f, (availMainDip * 0.84f) / 6.2f)
            : std::max(16.0f, rawBtnDip);
        btnGapDip = compactVertPreview
            ? safe_clamp(lay.appButtons.margin * 2.0f * uiScale, 3.5f * uiScale, 6.0f * uiScale)
            : std::max(lay.appButtons.margin * 2.0f * uiScale, 5.0f * uiScale);
        grpGapDip = compactVertPreview
            ? safe_clamp(std::max(gapDip, btnGapDip), btnGapDip, 8.5f * uiScale)
            : std::max(gapDip, btnGapDip);
        trayDip = safe_clamp(availMainDip * 0.21f, btnDip * 1.35f, btnDip * 1.75f);
    } else {
        btnDip = safe_clamp(barThickDip - 4.0f, 28.0f, 44.0f);
        btnGapDip = safe_clamp(std::max(lay.appButtons.margin * 2.0f, 6.0f), 6.0f, 8.0f);
        grpGapDip = safe_clamp(std::max(lay.islandGap, btnGapDip), 6.0f, 10.0f);
        trayDip = safe_clamp(btnDip * 2.65f, 94.0f, 116.0f);
    }
    const float btnCrossOffDip = (barThickDip - btnDip) * 0.5f;

    auto make_btn_rect = [&](float mainStartDip, float mainSizeDip, float cornerRDip, float expVal, uint32_t groupId, uint32_t flags) -> RoundlyShapeRect {
        RoundlyShapeRect r{};
        if (vertical) {
            r.x = (crossStartDip + btnCrossOffDip) * dpiScale;
            r.y = mainStartDip * dpiScale;
            r.w = btnDip * dpiScale;
            r.h = mainSizeDip * dpiScale;
        } else {
            r.x = mainStartDip * dpiScale;
            r.y = (crossStartDip + btnCrossOffDip) * dpiScale;
            r.w = mainSizeDip * dpiScale;
            r.h = btnDip * dpiScale;
        }
        r.cornerRadius = std::clamp(cornerRDip * dpiScale, 0.0f, std::min(r.w, r.h) * 0.5f);
        r.squircleExp = std::max(expVal, 2.0f);
        r.groupId = groupId;
        r.flags = flags;
        return r;
    };

    const float maxAppsSpanDip = std::max(btnDip, availMainDip - btnDip - trayDip - 2.0f * grpGapDip);
    const int desiredMax = vertical ? 3 : 5;
    const int nApps = std::clamp(static_cast<int>((maxAppsSpanDip + btnGapDip) / (btnDip + btnGapDip)), 1, desiredMax);
    const float appsSpanDip = nApps * btnDip + (nApps - 1) * btnGapDip;

    const float startPosDip = endMarginDip;
    const float trayPosDip = mainLenDip - endMarginDip - trayDip;
    const float minAppsDip = startPosDip + btnDip + grpGapDip;
    const float maxAppsDip = std::max(minAppsDip, trayPosDip - grpGapDip - appsSpanDip);
    const float appsStartDip = std::clamp((mainLenDip - appsSpanDip) * 0.5f, minAppsDip, maxAppsDip);

    // Start button (group 1, kShapeFlagElement = 2)
    outShapes.push_back(make_btn_rect(
        startPosDip,
        btnDip,
        resolve_element_radius(lay.startButton, btnDip, btnDip, uiScale),
        resolve_element_exp(lay.startButton, baseExp),
        1u,
        2u));

    // App buttons (group 2, kShapeFlagElement = 2)
    const float appRDip = resolve_element_radius(lay.appButtons, btnDip, btnDip, uiScale);
    const float appExp = resolve_element_exp(lay.appButtons, baseExp);
    for (int i = 0; i < nApps && outShapes.size() + 1 < kMaxShapes; ++i) {
        outShapes.push_back(make_btn_rect(
            appsStartDip + static_cast<float>(i) * (btnDip + btnGapDip),
            btnDip,
            appRDip,
            appExp,
            2u,
            2u));
    }

    // Unified System Tray capsule (group 3, kShapeFlagIsland | kShapeFlagElement | kShapeFlagTextCorridor)
    const float trayRadiusDip = vertical
        ? resolve_element_radius(lay.trayArea, barThickDip, trayDip, uiScale)
        : resolve_element_radius(lay.trayArea, trayDip, barThickDip, uiScale);
    outShapes.push_back(make_rect(
        trayPosDip,
        trayDip,
        trayRadiusDip,
        resolve_element_exp(lay.trayArea, baseExp),
        3u,
        3u | roundly::kShapeFlagTextCorridor));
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

    SetBakedWallpaper(std::move(wp), edge);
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
    m_activeMicaSrv = m_wallpaper.micaSrv;
    m_activeBackdropW = m_wallpaper.textureWidth;
    m_activeBackdropH = m_wallpaper.textureHeight;
    if (m_activeBackdropW == 0u || m_activeBackdropH == 0u) {
        query_srv_tex2d_dims(m_activeBackdropSrv.get(), m_activeBackdropW, m_activeBackdropH);
    }
    query_srv_tex2d_dims(m_activeBlurredSrv.get(), m_activeBlurredW, m_activeBlurredH);
    m_backdropUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_micaUvRect = m_wallpaper.monitorBackdropUv;
    m_backdropBgColor = m_wallpaper.backgroundColor;
    m_backdropTiled = false;
    m_idleGpuReleased = false;
    mark_backdrop_counted(m_wallpaper.srv != nullptr || m_wallpaper.micaSrv != nullptr);
    RecomputeLocalAppearance();
    return S_OK;
}

void GlassRenderer::RefreshPreviewUvRect() noexcept {
    if (!(m_hasPreviewConfig || m_previewBackdropMode || m_mode == RenderTargetMode::CompositionSwapChain) ||
        !m_wallpaper.isPreCroppedStrip ||
        m_wallpaper.isSolidFallback ||
        m_wallpaper.textureWidth == 0u ||
        m_wallpaper.textureHeight == 0u) {
        return;
    }
    const UvRect base = WallpaperBaker::ComputeStripUvRect(m_wallpaper, m_previewEdge, m_width, m_height);
    m_backdropUvRect = compute_aspect_fitted_uv(
        base, m_wallpaper.textureWidth, m_wallpaper.textureHeight, m_previewEdge, m_width, m_height);
}

void GlassRenderer::SetBakedWallpaper(BakedWallpaper&& wp, TaskbarEdge edge) noexcept {
    m_wallpaper = std::move(wp);
    m_idleGpuReleased = false;
    m_activeBackdropSrv = m_wallpaper.srv;
    m_activeBlurredSrv = m_wallpaper.blurredSrv;
    m_activeMicaSrv = m_wallpaper.micaSrv;
    m_activeBackdropW = m_wallpaper.textureWidth;
    m_activeBackdropH = m_wallpaper.textureHeight;
    if (m_activeBackdropW == 0u || m_activeBackdropH == 0u) {
        query_srv_tex2d_dims(m_activeBackdropSrv.get(), m_activeBackdropW, m_activeBackdropH);
    }
    query_srv_tex2d_dims(m_activeBlurredSrv.get(), m_activeBlurredW, m_activeBlurredH);
    mark_backdrop_counted(m_wallpaper.srv != nullptr || m_wallpaper.micaSrv != nullptr);
    m_backdropUvRect = WallpaperBaker::ComputeStripUvRect(m_wallpaper, edge, m_width, m_height);
    if ((m_hasPreviewConfig || m_previewBackdropMode || m_mode == RenderTargetMode::CompositionSwapChain) &&
        m_wallpaper.isPreCroppedStrip &&
        !m_wallpaper.isSolidFallback) {
        m_backdropUvRect = compute_aspect_fitted_uv(
            m_backdropUvRect, m_wallpaper.textureWidth, m_wallpaper.textureHeight, edge, m_width, m_height);
    }
    m_micaUvRect = m_wallpaper.isPreCroppedStrip
        ? m_wallpaper.monitorBackdropUv
        : WallpaperBaker::ComputeMicaUvRect(m_wallpaper, edge, m_width, m_height);
    m_backdropBgColor = m_wallpaper.backgroundColor;
    m_backdropTiled = m_wallpaper.isTiled;
    RecomputeLocalAppearance();
}

void GlassRenderer::SetCustomBackdrop(
    ID3D11ShaderResourceView* srv,
    const UvRect& uvRect,
    COLORREF bgColor,
    bool isTiled,
    ID3D11ShaderResourceView* blurredSrv,
    ID3D11ShaderResourceView* micaSrv,
    const UvRect& micaUvRect) {
    m_activeBackdropSrv.copy_from(srv);
    m_activeBlurredSrv.copy_from(blurredSrv);
    m_activeMicaSrv.copy_from(micaSrv);
    query_srv_tex2d_dims(srv, m_activeBackdropW, m_activeBackdropH);
    query_srv_tex2d_dims(blurredSrv, m_activeBlurredW, m_activeBlurredH);
    m_idleGpuReleased = false;
    mark_backdrop_counted(srv != nullptr || blurredSrv != nullptr || micaSrv != nullptr);
    m_backdropUvRect = uvRect;
    m_micaUvRect = micaUvRect;
    m_backdropBgColor = bgColor;
    m_backdropTiled = isTiled;
    if (!m_hasDaemonAppearance) {
        RecomputeLocalAppearance();
    }
}

void GlassRenderer::ReleaseIdleGpuResources() noexcept {
    const bool hadBackdrop =
        m_statsBackdropCounted ||
        m_activeBackdropSrv != nullptr || m_activeBlurredSrv != nullptr || m_activeMicaSrv != nullptr ||
        m_prevBackdropSrv != nullptr || m_prevBlurredSrv != nullptr || m_prevMicaSrv != nullptr ||
        m_wallpaper.srv != nullptr || m_wallpaper.micaSrv != nullptr;
    // Keep semantic state (analysis, signature, position, bg color, custom/adaptive flags) separate from GPU resources.
    BakedWallpaper semantic = m_wallpaper;
    semantic.texture = nullptr;
    semantic.srv = nullptr;
    semantic.blurredTexture = nullptr;
    semantic.blurredSrv = nullptr;
    semantic.micaTexture = nullptr;
    semantic.micaSrv = nullptr;
    semantic.vramBytes = 0ULL;
    semantic.blurredVramBytes = 0ULL;
    semantic.micaVramBytes = 0ULL;

    m_prevBackdropSrv = nullptr;
    m_prevBlurredSrv = nullptr;
    m_prevMicaSrv = nullptr;
    m_prevBackdropW = 0u;
    m_prevBackdropH = 0u;
    m_prevBlurredW = 0u;
    m_prevBlurredH = 0u;
    m_prevBackdropUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_prevMicaUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_prevBackdropTiled = false;
    m_crossfadeAlpha = 1.0f;
    m_activeMicaSrv = nullptr;
    m_activeBlurredSrv = nullptr;
    m_activeBackdropSrv = nullptr;
    m_activeBackdropW = 0u;
    m_activeBackdropH = 0u;
    m_activeBlurredW = 0u;
    m_activeBlurredH = 0u;
    m_micaUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_wallpaper = std::move(semantic);
    if (hadBackdrop) {
        mark_backdrop_counted(false);
    }
    m_idleGpuReleased = true;
    stats_add_idle_release();
    RecomputeLocalAppearance();
}

void GlassRenderer::SetCrossfadeBackdrop(
    ID3D11ShaderResourceView* prevSrv,
    const UvRect& prevUv,
    bool prevTiled,
    float alpha,
    ID3D11ShaderResourceView* prevBlurredSrv,
    ID3D11ShaderResourceView* prevMicaSrv,
    const UvRect& prevMicaUvRect) {
    m_prevBackdropSrv.copy_from(prevSrv);
    m_prevBlurredSrv.copy_from(prevBlurredSrv);
    m_prevMicaSrv.copy_from(prevMicaSrv);
    query_srv_tex2d_dims(prevSrv, m_prevBackdropW, m_prevBackdropH);
    query_srv_tex2d_dims(prevBlurredSrv, m_prevBlurredW, m_prevBlurredH);
    m_prevBackdropUvRect = prevUv;
    m_prevMicaUvRect = prevMicaUvRect;
    m_prevBackdropTiled = prevTiled;
    m_crossfadeAlpha = std::clamp(alpha, 0.0f, 1.0f);
}

void GlassRenderer::ClearCrossfade() {
    m_prevBackdropSrv = nullptr;
    m_prevBlurredSrv = nullptr;
    m_prevMicaSrv = nullptr;
    m_prevBackdropW = 0u;
    m_prevBackdropH = 0u;
    m_prevBlurredW = 0u;
    m_prevBlurredH = 0u;
    m_prevBackdropUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_prevMicaUvRect = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    m_prevBackdropTiled = false;
    m_crossfadeAlpha = 1.0f;
}

HRESULT GlassRenderer::PollQueryData(
    ID3D11Asynchronous* async,
    void* dst,
    UINT size,
    UINT flags,
    bool blockUntilReady,
    ULONGLONG deadlineMs,
    bool& outTimedOut) {
    outTimedOut = false;
    if (!m_context || !async) {
        return E_INVALIDARG;
    }
    for (;;) {
        const HRESULT hr = m_context->GetData(async, dst, size, flags);
        if (!blockUntilReady || hr != S_FALSE) {
            return hr;
        }
        if (GetTickCount64() >= deadlineMs) {
            outTimedOut = true;
            return S_FALSE;
        }
        // Yield without sleeping: a 1 ms Sleep lets the GPU queue drain and lets DVFS drop
        // clocks mid-benchmark, which skews synchronous GPU timestamp measurements.
        SwitchToThread();
    }
}

bool GlassRenderer::CollectQuerySlot(QuerySlot& slot, double& outMs, bool blockUntilReady) {
    if (!slot.inFlight || !m_context) return false;

    const UINT getFlags = blockUntilReady ? 0u : D3D11_ASYNC_GETDATA_DONOTFLUSH;
    const uint32_t timeoutMs = std::max<uint32_t>(1u, g_testQueryTimeoutMs.load(std::memory_order_acquire));
    const ULONGLONG deadlineMs = GetTickCount64() + timeoutMs;

    auto queryStep = [&](ID3D11Asynchronous* async, void* dst, UINT sz, bool& outTimedOut) -> HRESULT {
        const HRESULT hr = PollQueryData(async, dst, sz, getFlags, blockUntilReady, deadlineMs, outTimedOut);
        if (FAILED(hr)) {
            RecordIfDeviceLost(hr);
        }
        return hr;
    };

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    bool timedOut = false;
    HRESULT hrDj = queryStep(slot.disjoint.get(), &dj, sizeof(dj), timedOut);
    if (hrDj == S_FALSE) {
        if (timedOut) slot.inFlight = false;
        return false;
    }
    if (FAILED(hrDj)) {
        slot.inFlight = false;
        return false;
    }

    UINT64 t0 = 0;
    timedOut = false;
    HRESULT hrStart = queryStep(slot.start.get(), &t0, sizeof(t0), timedOut);
    if (hrStart == S_FALSE) {
        if (timedOut) slot.inFlight = false;
        return false;
    }
    if (FAILED(hrStart)) {
        slot.inFlight = false;
        return false;
    }

    UINT64 t1 = 0;
    timedOut = false;
    HRESULT hrEnd = queryStep(slot.end.get(), &t1, sizeof(t1), timedOut);
    if (hrEnd == S_FALSE) {
        if (timedOut) slot.inFlight = false;
        return false;
    }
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
    if (m_deviceLost) {
        return FAILED(m_deviceRemovedReason) ? m_deviceRemovedReason : DXGI_ERROR_DEVICE_REMOVED;
    }
    if (!m_device || !m_context || !m_rtv) {
        return E_UNEXPECTED;
    }
    if (m_appearanceTransition.active) {
        TickAppearanceTransition(NowQpc());
    }

    const uint32_t slotIdx = static_cast<uint32_t>(m_frameCounter % kQuerySlots);
    QuerySlot& slot = m_queries[slotIdx];
    if (!m_suppressGpuTiming && slot.inFlight) {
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

    const float dpiScale = static_cast<float>(m_dpi > 0 ? m_dpi : 96u) / 96.0f;
    const float shadowExt = roundly::kVisualBleedDips * dpiScale;
    const bool drawPreviewBg = (m_hasPreviewConfig || m_previewBackdropMode);
    const roundly::ResolvedMaterialAppearance& shownAppearance =
        m_hasDisplayAppearance ? m_displayAppearance : m_resolvedAppearance;
    const bool effectsDisabled = ((shownAppearance.flags & roundly::kAppearanceDisabled) != 0u);

    // Precompute active union-AABB (+ cullPad) and 16-bin 64-bit active shape bitmasks once per frame.
    const float cullPad = shadowExt + 1.5f * std::max(m_material.smoothK, 0.0f) + 3.0f;
    const float viewW = static_cast<float>(std::max(1u, m_width));
    const float viewH = static_cast<float>(std::max(1u, m_height));
    const bool useYAxis = (m_height > m_width);
    const float majorDim = useYAxis ? viewH : viewW;
    const float minorDim = useYAxis ? viewW : viewH;
    const float invBinWidth = 16.0f / std::max(majorDim, 1.0f);

    float activeMinX = viewW;
    float activeMinY = viewH;
    float activeMaxX = 0.0f;
    float activeMaxY = 0.0f;
    bool hasActiveShapes = false;
    uint64_t binMasks[16]{};

    const uint32_t gpuCount = static_cast<uint32_t>(std::min<size_t>(m_shapesGpu.size(), kMaxShapes));
    for (uint32_t i = 0; i < gpuCount; ++i) {
        const GlassShapeGpu& g = m_shapesGpu[i];
        const uint32_t inversePresence = (g.packedFlags >> 8u) & 0xFFu;
        if (inversePresence >= 255u) {
            continue;
        }
        const float x0 = g.rect[0] - cullPad;
        const float y0 = g.rect[1] - cullPad;
        const float x1 = g.rect[0] + g.rect[2] + cullPad;
        const float y1 = g.rect[1] + g.rect[3] + cullPad;
        if (x1 <= 0.0f || y1 <= 0.0f || x0 >= viewW || y0 >= viewH) {
            continue;
        }
        hasActiveShapes = true;
        activeMinX = std::min(activeMinX, x0);
        activeMinY = std::min(activeMinY, y0);
        activeMaxX = std::max(activeMaxX, x1);
        activeMaxY = std::max(activeMaxY, y1);

        const float majorLo = (useYAxis ? y0 : x0) - 1.0f;
        const float majorHi = (useYAxis ? y1 : x1) + 1.0f;
        const float minorLo = (useYAxis ? x0 : y0) - 1.0f;
        const float minorHi = (useYAxis ? x1 : y1) + 1.0f;
        if (minorHi >= 0.0f && minorLo <= minorDim) {
            const int b0 = std::clamp(static_cast<int>(std::floor(majorLo * invBinWidth)), 0, 15);
            const int b1 = std::clamp(static_cast<int>(std::floor(majorHi * invBinWidth)), 0, 15);
            const uint64_t bit = (1ull << i);
            for (int b = b0; b <= b1; ++b) {
                binMasks[b] |= bit;
            }
        }
    }

    D3D11_RECT scissorRect{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
    if (!drawPreviewBg && m_scissorEnabledForTests) {
        if (effectsDisabled || !hasActiveShapes) {
            scissorRect = D3D11_RECT{ 0, 0, 0, 0 };
        } else {
            const LONG left = std::clamp<LONG>(
                static_cast<LONG>(std::floor(activeMinX)), 0L, static_cast<LONG>(m_width));
            const LONG top = std::clamp<LONG>(
                static_cast<LONG>(std::floor(activeMinY)), 0L, static_cast<LONG>(m_height));
            const LONG right = std::clamp<LONG>(
                static_cast<LONG>(std::ceil(activeMaxX)), left, static_cast<LONG>(m_width));
            const LONG bottom = std::clamp<LONG>(
                static_cast<LONG>(std::ceil(activeMaxY)), top, static_cast<LONG>(m_height));
            scissorRect = D3D11_RECT{ left, top, right, bottom };
        }
    }
    m_lastScissorRect = scissorRect;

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
        p->cursorPos[0] = m_pointerPositionValid ? m_cursorX : -10000.0f;
        p->cursorPos[1] = m_pointerPositionValid ? m_cursorY : -10000.0f;
        p->shapeCount = static_cast<int32_t>(gpuCount);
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
        p->dpiScale = dpiScale;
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
        p->crossfadeParams[3] = drawPreviewBg ? 1.0f : 0.0f;

        p->shadowParams[0] = shadowExt;
        p->shadowParams[1] = std::max(0.75f, shadowExt * 0.30f);
        p->shadowParams[2] = drawPreviewBg ? 0.34f : 0.28f;
        p->shadowParams[3] = m_activeBlurredSrv ? 1.0f : 0.0f;

        const bool forceOpaqueSolidSwatch =
            m_isSwatchMode && (m_material.material == static_cast<uint32_t>(MaterialKind::Solid));
        p->resolvedTint[0] = shownAppearance.tint.r;
        p->resolvedTint[1] = shownAppearance.tint.g;
        p->resolvedTint[2] = shownAppearance.tint.b;
        p->resolvedTint[3] = forceOpaqueSolidSwatch ? 1.0f : shownAppearance.tintOpacity;

        p->resolvedStroke[0] = shownAppearance.stroke.r;
        p->resolvedStroke[1] = shownAppearance.stroke.g;
        p->resolvedStroke[2] = shownAppearance.stroke.b;
        p->resolvedStroke[3] = shownAppearance.strokeOpacity;

        p->materialOptics[0] = shownAppearance.luminosityOpacity;
        p->materialOptics[1] = shownAppearance.noiseOpacity;
        p->materialOptics[2] = shownAppearance.minBackgroundY;
        p->materialOptics[3] = shownAppearance.maxBackgroundY;

        const uint32_t prevFlagBits =
            (m_prevMicaSrv ? 1u : 0u) |
            (m_prevBlurredSrv ? 2u : 0u);
        p->appearanceFlags[0] = static_cast<float>(shownAppearance.flags);
        p->appearanceFlags[1] = m_systemLight ? 1.0f : 0.0f;
        p->appearanceFlags[2] = m_activeMicaSrv ? 1.0f : 0.0f;
        p->appearanceFlags[3] = static_cast<float>(prevFlagBits);

        p->micaUvRect[0] = m_micaUvRect.u0;
        p->micaUvRect[1] = m_micaUvRect.v0;
        p->micaUvRect[2] = m_micaUvRect.u1;
        p->micaUvRect[3] = m_micaUvRect.v1;

        p->prevMicaUvRect[0] = m_prevMicaUvRect.u0;
        p->prevMicaUvRect[1] = m_prevMicaUvRect.v0;
        p->prevMicaUvRect[2] = m_prevMicaUvRect.u1;
        p->prevMicaUvRect[3] = m_prevMicaUvRect.v1;

        p->motionOptics[0] = m_motionOptics[0];
        p->motionOptics[1] = m_motionOptics[1];
        p->motionOptics[2] = m_motionOptics[2];
        p->motionOptics[3] = m_motionOptics[3];

        // Precompute Liquid UV bounds (replaces 4x GetDimensions per pixel in HLSL).
        CpuLiquidUvBounds uvBounds{};
        intersect_cpu_texture_uv_bounds(
            uvBounds,
            m_activeBackdropW,
            m_activeBackdropH,
            m_backdropUvRect,
            m_backdropTiled,
            m_activeBlurredSrv != nullptr,
            m_activeBlurredW,
            m_activeBlurredH);
        if (m_prevBackdropSrv != nullptr && m_crossfadeAlpha < 0.999f) {
            intersect_cpu_texture_uv_bounds(
                uvBounds,
                m_prevBackdropW,
                m_prevBackdropH,
                m_prevBackdropUvRect,
                m_prevBackdropTiled,
                m_prevBlurredSrv != nullptr,
                m_prevBlurredW,
                m_prevBlurredH);
        }
        if (uvBounds.valid) {
            p->liquidUvBounds[0] = uvBounds.loX;
            p->liquidUvBounds[1] = uvBounds.loY;
            p->liquidUvBounds[2] = uvBounds.hiX;
            p->liquidUvBounds[3] = uvBounds.hiY;
        } else {
            p->liquidUvBounds[0] = 1.0f;
            p->liquidUvBounds[1] = 1.0f;
            p->liquidUvBounds[2] = -1.0f;
            p->liquidUvBounds[3] = -1.0f;
        }

        // Precompute linear RGB tint & stroke (replaces 6x pow(..., 2.4) per pixel in HLSL).
        const float tintLinR = roundly::srgb_to_linear(shownAppearance.tint.r);
        const float tintLinG = roundly::srgb_to_linear(shownAppearance.tint.g);
        const float tintLinB = roundly::srgb_to_linear(shownAppearance.tint.b);
        p->resolvedTintLinear[0] = tintLinR;
        p->resolvedTintLinear[1] = tintLinG;
        p->resolvedTintLinear[2] = tintLinB;
        p->resolvedTintLinear[3] = 0.2126f * tintLinR + 0.7152f * tintLinG + 0.0722f * tintLinB;

        p->resolvedStrokeLinear[0] = roundly::srgb_to_linear(shownAppearance.stroke.r);
        p->resolvedStrokeLinear[1] = roundly::srgb_to_linear(shownAppearance.stroke.g);
        p->resolvedStrokeLinear[2] = roundly::srgb_to_linear(shownAppearance.stroke.b);
        p->resolvedStrokeLinear[3] = shownAppearance.strokeOpacity;

        if (hasActiveShapes) {
            p->activeBounds[0] = activeMinX - 1.0f;
            p->activeBounds[1] = activeMinY - 1.0f;
            p->activeBounds[2] = activeMaxX + 1.0f;
            p->activeBounds[3] = activeMaxY + 1.0f;
        } else {
            p->activeBounds[0] = 1.0f;
            p->activeBounds[1] = 1.0f;
            p->activeBounds[2] = -1.0f;
            p->activeBounds[3] = -1.0f;
        }
        float dockedEdgeCode = 0.0f;
        if (m_hasExplicitTaskbarEdge) {
            switch (m_taskbarEdge) {
                case TaskbarEdge::Left:   dockedEdgeCode = 1.0f; break;
                case TaskbarEdge::Top:    dockedEdgeCode = 2.0f; break;
                case TaskbarEdge::Right:  dockedEdgeCode = 3.0f; break;
                case TaskbarEdge::Bottom: dockedEdgeCode = 4.0f; break;
                default:                  dockedEdgeCode = 0.0f; break;
            }
        }
        p->binAxisParams[0] = invBinWidth;
        p->binAxisParams[1] = useYAxis ? 1.0f : 0.0f;
        p->binAxisParams[2] = 1.0f;
        p->binAxisParams[3] = dockedEdgeCode;

        for (int k = 0; k < 4; ++k) {
            p->binMaskLo0[k] = static_cast<uint32_t>(binMasks[k] & 0xFFFFFFFFull);
            p->binMaskLo1[k] = static_cast<uint32_t>(binMasks[4 + k] & 0xFFFFFFFFull);
            p->binMaskLo2[k] = static_cast<uint32_t>(binMasks[8 + k] & 0xFFFFFFFFull);
            p->binMaskLo3[k] = static_cast<uint32_t>(binMasks[12 + k] & 0xFFFFFFFFull);
            p->binMaskHi0[k] = static_cast<uint32_t>((binMasks[k] >> 32u) & 0xFFFFFFFFull);
            p->binMaskHi1[k] = static_cast<uint32_t>((binMasks[4 + k] >> 32u) & 0xFFFFFFFFull);
            p->binMaskHi2[k] = static_cast<uint32_t>((binMasks[8 + k] >> 32u) & 0xFFFFFFFFull);
            p->binMaskHi3[k] = static_cast<uint32_t>((binMasks[12 + k] >> 32u) & 0xFFFFFFFFull);
        }

        m_context->Unmap(m_constantBuffer.get(), 0);
    }

    const float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ID3D11RenderTargetView* rtvs[] = { m_rtv.get() };
    D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };

    m_context->OMSetRenderTargets(1, rtvs, nullptr);
    m_context->RSSetViewports(1, &vp);
    m_context->RSSetState(m_scissorRasterizer.get());
    m_context->RSSetScissorRects(1, &scissorRect);
    m_context->ClearRenderTargetView(m_rtv.get(), clearCol);

    const bool recordTiming = !m_suppressGpuTiming && !slot.inFlight;
    if (recordTiming) {
        m_context->Begin(slot.disjoint.get());
        m_context->End(slot.start.get());
    }

    m_context->VSSetShader(m_vs.get(), nullptr, 0);
    m_context->PSSetShader(m_ps.get(), nullptr, 0);

    ID3D11Buffer* cbs[] = { m_constantBuffer.get() };
    m_context->PSSetConstantBuffers(0, 1, cbs);

    ID3D11ShaderResourceView* blurOrRaw = m_activeBlurredSrv ? m_activeBlurredSrv.get() : m_activeBackdropSrv.get();
    ID3D11ShaderResourceView* prevBlurOrRaw = m_prevBlurredSrv ? m_prevBlurredSrv.get() : m_prevBackdropSrv.get();
    ID3D11ShaderResourceView* micaOrBlur = m_activeMicaSrv ? m_activeMicaSrv.get() : blurOrRaw;
    ID3D11ShaderResourceView* prevMicaOrBlur = m_prevMicaSrv ? m_prevMicaSrv.get() : prevBlurOrRaw;
    ID3D11ShaderResourceView* srvs[] = {
        m_shapeSrv.get(),
        m_activeBackdropSrv.get(),
        m_prevBackdropSrv.get(),
        blurOrRaw,
        prevBlurOrRaw,
        micaOrBlur,
        prevMicaOrBlur
    };
    m_context->PSSetShaderResources(0, 7, srvs);

    ID3D11SamplerState* samps[] = { m_sampler.get() };
    m_context->PSSetSamplers(0, 1, samps);

    m_context->IASetInputLayout(nullptr);
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrvs[7] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    m_context->PSSetShaderResources(0, 7, nullSrvs);

    if (recordTiming) {
        m_context->End(slot.end.get());
        m_context->End(slot.disjoint.get());
        slot.inFlight = true;
    }

    HRESULT hr = S_OK;
    if (present && m_swapChain) {
        const HRESULT forcedPresent = take_test_fault(g_testPresentHr, g_testPresentFailCount);
        hr = FAILED(forcedPresent) ? forcedPresent : m_swapChain->Present(0, 0);
        if (FAILED(hr)) {
            RecordIfDeviceLost(hr);
        }
    }

    // Only block on first-frame timestamp readback when synchronous GPU queries were explicitly requested.
    if (m_syncGpuQueries && !m_suppressGpuTiming && !m_hasValidGpuMs && outGpuMs != nullptr && slot.inFlight) {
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
    if (m_deviceLost) {
        return FAILED(m_deviceRemovedReason) ? m_deviceRemovedReason : DXGI_ERROR_DEVICE_REMOVED;
    }
    if (!m_context || !m_rtv) return E_UNEXPECTED;
    const float clearCol[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ID3D11RenderTargetView* rtvs[] = { m_rtv.get() };
    m_context->OMSetRenderTargets(1, rtvs, nullptr);
    m_context->ClearRenderTargetView(m_rtv.get(), clearCol);
    if (present && m_swapChain) {
        const HRESULT forcedPresent = take_test_fault(g_testPresentHr, g_testPresentFailCount);
        HRESULT hr = FAILED(forcedPresent) ? forcedPresent : m_swapChain->Present(0, 0);
        if (FAILED(hr)) {
            RecordIfDeviceLost(hr);
        }
        return hr;
    }
    return S_OK;
}

HRESULT GlassRenderer::CaptureVisibleFrameAsBackdrop(BakedWallpaper& outSnapshot) noexcept {
    outSnapshot = {};
    if (!m_device || !m_context || !m_rtv) {
        return E_UNEXPECTED;
    }
    constexpr uint64_t kMaxSnapshotBytes = 16ull * 1024ull * 1024ull;
    const uint64_t bytes = static_cast<uint64_t>(m_width) * static_cast<uint64_t>(m_height) * 4ull;
    if (m_width == 0u || m_height == 0u || bytes > kMaxSnapshotBytes) {
        return E_OUTOFMEMORY;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = m_width;
    td.Height = m_height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    winrt::com_ptr<ID3D11Texture2D> tex;
    HRESULT hr = m_device->CreateTexture2D(&td, nullptr, tex.put());
    if (FAILED(hr) || !tex) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    winrt::com_ptr<ID3D11RenderTargetView> snapshotRtv;
    hr = m_device->CreateRenderTargetView(tex.get(), nullptr, snapshotRtv.put());
    if (FAILED(hr) || !snapshotRtv) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    winrt::com_ptr<ID3D11RenderTargetView> savedRtv = m_rtv;
    const GlassMaterialParams savedMaterial = m_material;
    const roundly::ResolvedMaterialAppearance savedAppearance = m_resolvedAppearance;
    const roundly::ResolvedMaterialAppearance savedDisplayAppearance = m_displayAppearance;
    const bool savedHasDisplayAppearance = m_hasDisplayAppearance;
    const AppearanceTransition savedAppearanceTransition = m_appearanceTransition;
    const bool savedPreviewConfig = m_hasPreviewConfig;
    const bool savedSuppressGpuTiming = m_suppressGpuTiming;
    const uint64_t savedFrameCounter = m_frameCounter;
    const D3D11_RECT savedScissor = m_lastScissorRect;
    m_rtv = snapshotRtv;
    // Capture the visible raw backdrop blend. Reusing the lit frame here would apply optics twice.
    m_material = make_material_clear();
    m_resolvedAppearance = savedAppearance;
    m_resolvedAppearance.tintOpacity = 0.0f;
    m_resolvedAppearance.flags &= ~(roundly::kAppearanceDisabled | roundly::kAppearanceHighContrast |
        roundly::kAppearanceTransparencyOff);
    m_displayAppearance = m_resolvedAppearance;
    m_hasDisplayAppearance = true;
    m_appearanceTransition = {};
    m_hasPreviewConfig = true;
    m_suppressGpuTiming = true;
    m_context->Flush();
    hr = RenderFrame(nullptr, false);
    m_context->Flush();
    m_rtv = savedRtv;
    m_material = savedMaterial;
    m_resolvedAppearance = savedAppearance;
    m_displayAppearance = savedDisplayAppearance;
    m_hasDisplayAppearance = savedHasDisplayAppearance;
    m_appearanceTransition = savedAppearanceTransition;
    m_hasPreviewConfig = savedPreviewConfig;
    m_suppressGpuTiming = savedSuppressGpuTiming;
    m_frameCounter = savedFrameCounter;
    m_lastScissorRect = savedScissor;
    if (FAILED(hr)) {
        return hr;
    }

    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    hr = m_device->CreateShaderResourceView(tex.get(), nullptr, srv.put());
    if (FAILED(hr) || !srv) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    outSnapshot.texture = tex;
    outSnapshot.srv = srv;
    outSnapshot.textureWidth = m_width;
    outSnapshot.textureHeight = m_height;
    outSnapshot.monitorRect = RECT{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
    outSnapshot.monitorU0 = 0.0f;
    outSnapshot.monitorV0 = 0.0f;
    outSnapshot.monitorU1 = 1.0f;
    outSnapshot.monitorV1 = 1.0f;
    outSnapshot.stripUvInTexture = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    outSnapshot.monitorBackdropUv = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    outSnapshot.position = DWPOS_STRETCH;
    outSnapshot.backgroundColor = RGB(0, 0, 0);
    outSnapshot.isPreCroppedStrip = true;
    outSnapshot.vramBytes = bytes;
    outSnapshot.monitorKey = m_wallpaper.monitorKey;
    outSnapshot.analysis = m_wallpaper.analysis;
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
