#include "wallpaper_baker.h"
#include "roundly_live_wallpaper.h"

#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

namespace roundly::render {

namespace {

struct ScopedComInit {
    HRESULT hr = E_FAIL;
    bool needsUninit = false;

    ScopedComInit() {
        hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            needsUninit = true;
        }
        // RPC_E_CHANGED_MODE means COM is already initialized on this thread (e.g. STA) -> valid!
    }

    ~ScopedComInit() {
        if (needsUninit) {
            CoUninitialize();
        }
    }

    bool ok() const {
        return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    }
};

HRESULT upload_bgra_texture(
    ID3D11Device* device,
    uint32_t w,
    uint32_t h,
    const void* pixels,
    uint32_t rowPitch,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv);

uint32_t sample_bgra_bilinear(const uint8_t* src, uint32_t w, uint32_t h, float u, float v) noexcept;

void downsample_2x_box(
    const uint32_t* src,
    uint32_t srcW,
    uint32_t srcH,
    std::vector<uint32_t>& dst,
    uint32_t dstW,
    uint32_t dstH) {
    dst.resize(static_cast<size_t>(dstW) * dstH);
    for (uint32_t y = 0; y < dstH; ++y) {
        const uint32_t sy0 = std::min(y * 2u, srcH - 1u);
        const uint32_t sy1 = std::min(y * 2u + 1u, srcH - 1u);
        for (uint32_t x = 0; x < dstW; ++x) {
            const uint32_t sx0 = std::min(x * 2u, srcW - 1u);
            const uint32_t sx1 = std::min(x * 2u + 1u, srcW - 1u);
            const uint32_t c00 = src[static_cast<size_t>(sy0) * srcW + sx0];
            const uint32_t c10 = src[static_cast<size_t>(sy0) * srcW + sx1];
            const uint32_t c01 = src[static_cast<size_t>(sy1) * srcW + sx0];
            const uint32_t c11 = src[static_cast<size_t>(sy1) * srcW + sx1];
            uint32_t out = 0;
            for (int ch = 0; ch < 4; ++ch) {
                const uint32_t shift = static_cast<uint32_t>(ch * 8);
                const uint32_t sum = ((c00 >> shift) & 0xFFu) + ((c10 >> shift) & 0xFFu) +
                                     ((c01 >> shift) & 0xFFu) + ((c11 >> shift) & 0xFFu);
                out |= ((sum + 2u) >> 2) << shift;
            }
            dst[static_cast<size_t>(y) * dstW + x] = out;
        }
    }
}

void blur_7tap_gaussian_passes(
    std::vector<uint32_t>& cur,
    std::vector<uint32_t>& tmp,
    uint32_t bw,
    uint32_t bh,
    int passes) {
    static constexpr uint32_t kWeights[7] = { 1u, 6u, 15u, 20u, 15u, 6u, 1u };
    tmp.resize(static_cast<size_t>(bw) * bh);
    for (int pass = 0; pass < passes; ++pass) {
        for (uint32_t y = 0; y < bh; ++y) {
            const uint32_t* row = cur.data() + static_cast<size_t>(y) * bw;
            uint32_t* dst = tmp.data() + static_cast<size_t>(y) * bw;
            for (uint32_t x = 0; x < bw; ++x) {
                uint32_t acc[4]{};
                for (int k = -3; k <= 3; ++k) {
                    const uint32_t sx = static_cast<uint32_t>(
                        std::clamp<int>(static_cast<int>(x) + k, 0, static_cast<int>(bw) - 1));
                    const uint32_t wt = kWeights[k + 3];
                    const uint32_t px = row[sx];
                    acc[0] += (px & 0xFFu) * wt;
                    acc[1] += ((px >> 8) & 0xFFu) * wt;
                    acc[2] += ((px >> 16) & 0xFFu) * wt;
                    acc[3] += ((px >> 24) & 0xFFu) * wt;
                }
                dst[x] = (((acc[3] + 32u) >> 6) << 24) |
                         (((acc[2] + 32u) >> 6) << 16) |
                         (((acc[1] + 32u) >> 6) << 8) |
                         ((acc[0] + 32u) >> 6);
            }
        }
        for (uint32_t y = 0; y < bh; ++y) {
            uint32_t* dst = cur.data() + static_cast<size_t>(y) * bw;
            for (uint32_t x = 0; x < bw; ++x) {
                uint32_t acc[4]{};
                for (int k = -3; k <= 3; ++k) {
                    const uint32_t sy = static_cast<uint32_t>(
                        std::clamp<int>(static_cast<int>(y) + k, 0, static_cast<int>(bh) - 1));
                    const uint32_t wt = kWeights[k + 3];
                    const uint32_t px = tmp[static_cast<size_t>(sy) * bw + x];
                    acc[0] += (px & 0xFFu) * wt;
                    acc[1] += ((px >> 8) & 0xFFu) * wt;
                    acc[2] += ((px >> 16) & 0xFFu) * wt;
                    acc[3] += ((px >> 24) & 0xFFu) * wt;
                }
                dst[x] = (((acc[3] + 32u) >> 6) << 24) |
                         (((acc[2] + 32u) >> 6) << 16) |
                         (((acc[1] + 32u) >> 6) << 8) |
                         ((acc[0] + 32u) >> 6);
            }
        }
    }
}

void srgb_to_linear_rgb(uint32_t bgra, float& outR, float& outG, float& outB) noexcept {
    const float b = static_cast<float>(bgra & 0xFFu) / 255.0f;
    const float g = static_cast<float>((bgra >> 8) & 0xFFu) / 255.0f;
    const float r = static_cast<float>((bgra >> 16) & 0xFFu) / 255.0f;
    outR = roundly::srgb_to_linear(r);
    outG = roundly::srgb_to_linear(g);
    outB = roundly::srgb_to_linear(b);
}

uint32_t linear_rgb_to_bgra(float rLin, float gLin, float bLin) noexcept {
    const float rSrgb = roundly::linear_to_srgb(rLin);
    const float gSrgb = roundly::linear_to_srgb(gLin);
    const float bSrgb = roundly::linear_to_srgb(bLin);
    const uint8_t r = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(rSrgb * 255.0f)), 0, 255));
    const uint8_t g = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(gSrgb * 255.0f)), 0, 255));
    const uint8_t b = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(bSrgb * 255.0f)), 0, 255));
    return (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

void compute_mica_dimensions(uint32_t monW, uint32_t monH, uint32_t& outW, uint32_t& outH) noexcept {
    monW = std::max(1u, monW);
    monH = std::max(1u, monH);
    if (monW >= monH) {
        uint32_t w = 128u;
        uint32_t h = static_cast<uint32_t>(std::lround(128.0 * static_cast<double>(monH) / static_cast<double>(monW)));
        if (h > 72u) {
            h = 72u;
            w = static_cast<uint32_t>(std::lround(72.0 * static_cast<double>(monW) / static_cast<double>(monH)));
        }
        outW = std::clamp(w, 8u, 128u);
        outH = std::clamp(h, 8u, 72u);
    } else {
        uint32_t h = 128u;
        uint32_t w = static_cast<uint32_t>(std::lround(128.0 * static_cast<double>(monW) / static_cast<double>(monH)));
        if (w > 72u) {
            w = 72u;
            h = static_cast<uint32_t>(std::lround(72.0 * static_cast<double>(monH) / static_cast<double>(monW)));
        }
        outW = std::clamp(w, 8u, 72u);
        outH = std::clamp(h, 8u, 128u);
    }
}

void build_1d_gaussian_kernel(float sigma, std::vector<float>& outWeights, int& outRadius) {
    if (sigma <= 0.25f) {
        outRadius = 0;
        outWeights.assign(1, 1.0f);
        return;
    }
    outRadius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 64);
    const int len = outRadius * 2 + 1;
    outWeights.resize(static_cast<size_t>(len));
    const double invTwoVar = 1.0 / (2.0 * static_cast<double>(sigma) * static_cast<double>(sigma));
    double sum = 0.0;
    for (int k = -outRadius; k <= outRadius; ++k) {
        const double w = std::exp(-static_cast<double>(k * k) * invTwoVar);
        outWeights[static_cast<size_t>(k + outRadius)] = static_cast<float>(w);
        sum += w;
    }
    const float invSum = (sum > 0.0) ? static_cast<float>(1.0 / sum) : 1.0f;
    for (float& w : outWeights) {
        w *= invSum;
    }
}

void apply_mica_gaussian_blur(
    std::vector<uint32_t>& pixels,
    uint32_t w,
    uint32_t h,
    uint32_t monW,
    uint32_t monH) {
    if (pixels.empty() || w < 2u || h < 2u) return;

    const uint32_t minMon = std::max(1u, std::min(monW, monH));
    const float sigmaPhys = std::clamp(140.0f * (static_cast<float>(minMon) / 1080.0f), 100.0f, 180.0f);
    const float sigmaX = sigmaPhys * (static_cast<float>(w) / static_cast<float>(std::max(1u, monW)));
    const float sigmaY = sigmaPhys * (static_cast<float>(h) / static_cast<float>(std::max(1u, monH)));

    std::vector<float> kernelX;
    std::vector<float> kernelY;
    int radiusX = 0;
    int radiusY = 0;
    build_1d_gaussian_kernel(sigmaX, kernelX, radiusX);
    build_1d_gaussian_kernel(sigmaY, kernelY, radiusY);

    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<float> linA(count * 3u);
    std::vector<float> linB(count * 3u);
    for (size_t i = 0; i < count; ++i) {
        srgb_to_linear_rgb(pixels[i], linA[i * 3u + 0u], linA[i * 3u + 1u], linA[i * 3u + 2u]);
    }

    for (uint32_t y = 0; y < h; ++y) {
        const size_t rowBase = static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            for (int k = -radiusX; k <= radiusX; ++k) {
                const uint32_t sx = static_cast<uint32_t>(
                    std::clamp<int>(static_cast<int>(x) + k, 0, static_cast<int>(w) - 1));
                const float wt = kernelX[static_cast<size_t>(k + radiusX)];
                const size_t srcIdx = (rowBase + sx) * 3u;
                r += linA[srcIdx + 0u] * wt;
                g += linA[srcIdx + 1u] * wt;
                b += linA[srcIdx + 2u] * wt;
            }
            const size_t dstIdx = (rowBase + x) * 3u;
            linB[dstIdx + 0u] = r;
            linB[dstIdx + 1u] = g;
            linB[dstIdx + 2u] = b;
        }
    }

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float r = 0.0f, g = 0.0f, b = 0.0f;
            for (int k = -radiusY; k <= radiusY; ++k) {
                const uint32_t sy = static_cast<uint32_t>(
                    std::clamp<int>(static_cast<int>(y) + k, 0, static_cast<int>(h) - 1));
                const float wt = kernelY[static_cast<size_t>(k + radiusY)];
                const size_t srcIdx = (static_cast<size_t>(sy) * w + x) * 3u;
                r += linB[srcIdx + 0u] * wt;
                g += linB[srcIdx + 1u] * wt;
                b += linB[srcIdx + 2u] * wt;
            }
            pixels[static_cast<size_t>(y) * w + x] = linear_rgb_to_bgra(r, g, b);
        }
    }
}

roundly::WallpaperAnalysis build_solid_analysis(
    COLORREF color,
    uint32_t monitorKey,
    TaskbarEdge edge) noexcept {
    const float rLin = roundly::srgb_to_linear(static_cast<float>(GetRValue(color)) / 255.0f);
    const float gLin = roundly::srgb_to_linear(static_cast<float>(GetGValue(color)) / 255.0f);
    const float bLin = roundly::srgb_to_linear(static_cast<float>(GetBValue(color)) / 255.0f);
    const float yLin = std::clamp(0.2126f * rLin + 0.7152f * gLin + 0.0722f * bLin, 0.0f, 1.0f);

    const uint32_t bgra =
        (0xFFu << 24) |
        (static_cast<uint32_t>(GetRValue(color)) << 16) |
        (static_cast<uint32_t>(GetGValue(color)) << 8) |
        static_cast<uint32_t>(GetBValue(color));
    std::vector<uint32_t> tiny(64u, bgra);
    roundly::BgraImageView view{ reinterpret_cast<const uint8_t*>(tiny.data()), 8u, 8u, 32u };
    roundly::WallpaperAnalysis a = roundly::analyze_wallpaper(view, view);
    a.monitorKey = monitorKey;
    a.edge = edge;
    a.colorSource = roundly::WallpaperColorSource::SolidDesktop;
    a.flags |= roundly::kAnalysisValid | roundly::kAnalysisSolid | roundly::kAnalysisHasStrip | roundly::kAnalysisHasLuma;
    a.stripLumaP10 = yLin;
    a.stripLumaP50 = yLin;
    a.stripLumaP90 = yLin;
    return a;
}

void upload_blurred_mip_pyramid(
    ID3D11Device* device,
    const uint32_t* mip0, uint32_t bw0, uint32_t bh0,
    const uint32_t* mip1, uint32_t bw1, uint32_t bh1,
    const uint32_t* mip2, uint32_t bw2, uint32_t bh2,
    const uint32_t* mip3, uint32_t bw3, uint32_t bh3,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
    uint64_t& outVramBytes) noexcept {
    outTex = nullptr;
    outSrv = nullptr;
    outVramBytes = 0;
    if (!device || !mip0 || !mip1 || !mip2 || !mip3 || bw0 < 8u || bh0 < 8u) return;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = bw0;
    td.Height = bh0;
    td.MipLevels = 4;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init[4]{};
    init[0].pSysMem = mip0;
    init[0].SysMemPitch = bw0 * 4u;
    init[1].pSysMem = mip1;
    init[1].SysMemPitch = bw1 * 4u;
    init[2].pSysMem = mip2;
    init[2].SysMemPitch = bw2 * 4u;
    init[3].pSysMem = mip3;
    init[3].SysMemPitch = bw3 * 4u;

    winrt::com_ptr<ID3D11Texture2D> tex;
    HRESULT hr = device->CreateTexture2D(&td, init, tex.put());
    if (FAILED(hr)) return;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = td.Format;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MostDetailedMip = 0;
    srvd.Texture2D.MipLevels = 4;

    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    hr = device->CreateShaderResourceView(tex.get(), &srvd, srv.put());
    if (FAILED(hr)) return;

    outTex = std::move(tex);
    outSrv = std::move(srv);
    outVramBytes =
        (static_cast<uint64_t>(bw0) * bh0 +
         static_cast<uint64_t>(bw1) * bh1 +
         static_cast<uint64_t>(bw2) * bh2 +
         static_cast<uint64_t>(bw3) * bh3) * 4ULL;
}

void build_blurred_mip_pyramid_data(
    const uint32_t* srcBgra,
    uint32_t w,
    uint32_t h,
    uint32_t& bw0, uint32_t& bh0, std::vector<uint32_t>& mip0,
    uint32_t& bw1, uint32_t& bh1, std::vector<uint32_t>& mip1,
    uint32_t& bw2, uint32_t& bh2, std::vector<uint32_t>& mip2,
    uint32_t& bw3, uint32_t& bh3, std::vector<uint32_t>& mip3) {
    // Require mip0 dimensions >= 8x8 so D3D11 4-level mipmap dimensions divide strictly by 2 (bw0 -> bw1 -> bw2 -> bw3).
    bw0 = std::max(8u, w / 2u);
    bh0 = std::max(8u, h / 2u);
    bw1 = std::max(4u, bw0 / 2u);
    bh1 = std::max(4u, bh0 / 2u);
    bw2 = std::max(2u, bw1 / 2u);
    bh2 = std::max(2u, bh1 / 2u);
    bw3 = std::max(1u, bw2 / 2u);
    bh3 = std::max(1u, bh2 / 2u);

    std::vector<uint32_t> tmp;
    downsample_2x_box(srcBgra, w, h, mip0, bw0, bh0);
    blur_7tap_gaussian_passes(mip0, tmp, bw0, bh0, 2);

    downsample_2x_box(mip0.data(), bw0, bh0, mip1, bw1, bh1);
    blur_7tap_gaussian_passes(mip1, tmp, bw1, bh1, 2);

    downsample_2x_box(mip1.data(), bw1, bh1, mip2, bw2, bh2);
    blur_7tap_gaussian_passes(mip2, tmp, bw2, bh2, 2);

    downsample_2x_box(mip2.data(), bw2, bh2, mip3, bw3, bh3);
    blur_7tap_gaussian_passes(mip3, tmp, bw3, bh3, 3);
}

void create_blurred_mip_pyramid(
    ID3D11Device* device,
    const uint32_t* srcBgra,
    uint32_t w,
    uint32_t h,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
    uint64_t& outVramBytes) noexcept {
    outTex = nullptr;
    outSrv = nullptr;
    outVramBytes = 0;
    if (!device || !srcBgra || w < 2 || h < 2) return;

    uint32_t bw0 = 0, bh0 = 0, bw1 = 0, bh1 = 0, bw2 = 0, bh2 = 0, bw3 = 0, bh3 = 0;
    std::vector<uint32_t> mip0, mip1, mip2, mip3;
    build_blurred_mip_pyramid_data(srcBgra, w, h, bw0, bh0, mip0, bw1, bh1, mip1, bw2, bh2, mip2, bw3, bh3, mip3);
    upload_blurred_mip_pyramid(
        device,
        mip0.data(), bw0, bh0,
        mip1.data(), bw1, bh1,
        mip2.data(), bw2, bh2,
        mip3.data(), bw3, bh3,
        outTex, outSrv, outVramBytes);
}

struct SyntheticBackdropData {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint32_t> pixels;
    uint32_t bw0 = 0, bh0 = 0;
    uint32_t bw1 = 0, bh1 = 0;
    uint32_t bw2 = 0, bh2 = 0;
    uint32_t bw3 = 0, bh3 = 0;
    std::vector<uint32_t> mip0;
    std::vector<uint32_t> mip1;
    std::vector<uint32_t> mip2;
    std::vector<uint32_t> mip3;
    uint32_t micaWidth = 0;
    uint32_t micaHeight = 0;
    std::vector<uint32_t> micaPixels;
    roundly::WallpaperAnalysis analysis{};
};

std::shared_ptr<const SyntheticBackdropData> get_or_build_synthetic_backdrop(uint32_t width, uint32_t height) {
    static std::mutex s_synMutex;
    static std::vector<std::shared_ptr<const SyntheticBackdropData>> s_synCache;

    std::lock_guard<std::mutex> lock(s_synMutex);
    for (const auto& entry : s_synCache) {
        if (entry && entry->width == width && entry->height == height) {
            return entry;
        }
    }

    auto data = std::make_shared<SyntheticBackdropData>();
    data->width = width;
    data->height = height;
    data->pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
    const float invW = 1.0f / static_cast<float>(width);
    const float invH = 1.0f / static_cast<float>(height);
    for (uint32_t y = 0; y < height; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) * invH;
        for (uint32_t x = 0; x < width; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) * invW;
            // Calm dark slate-indigo alpine twilight gradient (low-contrast neutral backdrop for preview)
            const float skyT = std::clamp(v / 0.66f, 0.0f, 1.0f);
            const float skySmooth = skyT * skyT * (3.0f - 2.0f * skyT);
            const float horizonGlow = std::exp(-std::pow((v - 0.58f) / 0.24f, 2.0f)) *
                                      (0.65f + 0.35f * std::cos((u - 0.38f) * 3.14159f));

            const float skyR = 16.0f + 22.0f * skySmooth + 18.0f * horizonGlow + 5.0f * u;
            const float skyG = 22.0f + 30.0f * skySmooth + 24.0f * horizonGlow + 6.0f * (1.0f - u * 0.4f);
            const float skyB = 36.0f + 46.0f * skySmooth + 36.0f * horizonGlow + 8.0f * (1.0f - u * 0.3f);

            const float ridge = 0.64f + 0.045f * std::sin(u * 4.4f + 0.65f) + 0.025f * std::cos(u * 9.5f - 1.1f);
            const float ridgeSpan = std::clamp((v - (ridge - 0.035f)) / 0.07f, 0.0f, 1.0f);
            const float mountainMask = ridgeSpan * ridgeSpan * (3.0f - 2.0f * ridgeSpan);

            const float mtDepth = std::clamp((v - ridge) / 0.36f, 0.0f, 1.0f);
            const float mtR = 22.0f - 7.0f * mtDepth + 4.0f * horizonGlow * (1.0f - mtDepth);
            const float mtG = 31.0f - 9.0f * mtDepth + 5.0f * horizonGlow * (1.0f - mtDepth);
            const float mtB = 49.0f - 13.0f * mtDepth + 8.0f * horizonGlow * (1.0f - mtDepth);

            const float rf = skyR * (1.0f - mountainMask) + mtR * mountainMask;
            const float gf = skyG * (1.0f - mountainMask) + mtG * mountainMask;
            const float bf = skyB * (1.0f - mountainMask) + mtB * mountainMask;

            const uint8_t r = static_cast<uint8_t>(std::clamp(rf, 0.0f, 255.0f));
            const uint8_t g = static_cast<uint8_t>(std::clamp(gf, 0.0f, 255.0f));
            const uint8_t b = static_cast<uint8_t>(std::clamp(bf, 0.0f, 255.0f));
            data->pixels[static_cast<size_t>(y) * width + x] =
                (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
        }
    }

    build_blurred_mip_pyramid_data(
        data->pixels.data(),
        width,
        height,
        data->bw0, data->bh0, data->mip0,
        data->bw1, data->bh1, data->mip1,
        data->bw2, data->bh2, data->mip2,
        data->bw3, data->bh3, data->mip3);

    compute_mica_dimensions(width, height, data->micaWidth, data->micaHeight);
    data->micaPixels.resize(static_cast<size_t>(data->micaWidth) * data->micaHeight);
    const uint8_t* srcBytes = reinterpret_cast<const uint8_t*>(data->pixels.data());
    for (uint32_t y = 0; y < data->micaHeight; ++y) {
        const float vBase = static_cast<float>(y) / static_cast<float>(data->micaHeight);
        for (uint32_t x = 0; x < data->micaWidth; ++x) {
            const float uBase = static_cast<float>(x) / static_cast<float>(data->micaWidth);
            float accR = 0.0f, accG = 0.0f, accB = 0.0f;
            for (int sy = 0; sy < 4; ++sy) {
                const float v = vBase + (static_cast<float>(sy) + 0.5f) / (4.0f * static_cast<float>(data->micaHeight));
                for (int sx = 0; sx < 4; ++sx) {
                    const float u = uBase + (static_cast<float>(sx) + 0.5f) / (4.0f * static_cast<float>(data->micaWidth));
                    const uint32_t sPx = sample_bgra_bilinear(srcBytes, width, height, u, v);
                    float rLin = 0.0f, gLin = 0.0f, bLin = 0.0f;
                    srgb_to_linear_rgb(sPx, rLin, gLin, bLin);
                    accR += rLin;
                    accG += gLin;
                    accB += bLin;
                }
            }
            data->micaPixels[static_cast<size_t>(y) * data->micaWidth + x] =
                linear_rgb_to_bgra(accR * (1.0f / 16.0f), accG * (1.0f / 16.0f), accB * (1.0f / 16.0f));
        }
    }

    const roundly::BgraImageView fullView{
        reinterpret_cast<const uint8_t*>(data->micaPixels.data()),
        data->micaWidth,
        data->micaHeight,
        data->micaWidth * 4u
    };
    const uint32_t synStripH = std::max<uint32_t>(1u, std::min<uint32_t>(height, 48u));
    const roundly::BgraImageView stripView{
        reinterpret_cast<const uint8_t*>(data->pixels.data() + static_cast<size_t>(height - synStripH) * width),
        width,
        synStripH,
        width * 4u
    };
    data->analysis = roundly::analyze_wallpaper(fullView, stripView);
    data->analysis.colorSource = roundly::WallpaperColorSource::StaticWallpaperFallback;
    data->analysis.edge = TaskbarEdge::Bottom;

    apply_mica_gaussian_blur(data->micaPixels, data->micaWidth, data->micaHeight, width, height);

    if (s_synCache.size() >= 4u) {
        s_synCache.erase(s_synCache.begin());
    }
    s_synCache.push_back(data);
    return data;
}

HRESULT upload_bgra_texture(
    ID3D11Device* device,
    uint32_t width,
    uint32_t height,
    const void* pixels,
    uint32_t rowPitch,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv) {
    if (!device || !pixels || width == 0 || height == 0) {
        return E_INVALIDARG;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels;
    init.SysMemPitch = rowPitch;

    winrt::com_ptr<ID3D11Texture2D> tex;
    HRESULT hr = device->CreateTexture2D(&td, &init, tex.put());
    if (FAILED(hr)) return hr;

    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    hr = device->CreateShaderResourceView(tex.get(), nullptr, srv.put());
    if (FAILED(hr)) return hr;

    outTex = std::move(tex);
    outSrv = std::move(srv);
    return S_OK;
}

HRESULT decode_image_bgra_cpu(
    const std::wstring& filePath,
    uint32_t maxDim,
    std::vector<uint8_t>& outPixels,
    uint32_t& outImgW,
    uint32_t& outImgH,
    uint32_t& outTexW,
    uint32_t& outTexH,
    const std::atomic<bool>* cancelFlag = nullptr) {
    if (filePath.empty()) return E_INVALIDARG;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;

    ScopedComInit comInit;
    if (!comInit.ok()) {
        return comInit.hr;
    }

    winrt::com_ptr<IWICImagingFactory> wicFactory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wicFactory.put()));
    if (FAILED(hr)) {
        hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wicFactory.put()));
    }
    if (FAILED(hr)) return hr;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;

    winrt::com_ptr<IWICBitmapDecoder> decoder;
    hr = wicFactory->CreateDecoderFromFilename(
        filePath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.put());
    if (FAILED(hr)) return hr;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;

    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, frame.put());
    if (FAILED(hr)) return hr;

    UINT imgW = 0;
    UINT imgH = 0;
    hr = frame->GetSize(&imgW, &imgH);
    if (FAILED(hr) || imgW == 0 || imgH == 0) return FAILED(hr) ? hr : E_FAIL;

    outImgW = imgW;
    outImgH = imgH;

    UINT texW = imgW;
    UINT texH = imgH;
    winrt::com_ptr<IWICBitmapSource> source = frame;

    if (maxDim > 0 && (imgW > maxDim || imgH > maxDim)) {
        const double scale = std::min(
            static_cast<double>(maxDim) / static_cast<double>(imgW),
            static_cast<double>(maxDim) / static_cast<double>(imgH));
        texW = std::max<UINT>(1u, static_cast<UINT>(std::lround(static_cast<double>(imgW) * scale)));
        texH = std::max<UINT>(1u, static_cast<UINT>(std::lround(static_cast<double>(imgH) * scale)));

        winrt::com_ptr<IWICBitmapScaler> scaler;
        hr = wicFactory->CreateBitmapScaler(scaler.put());
        if (SUCCEEDED(hr)) {
            hr = scaler->Initialize(source.get(), texW, texH, WICBitmapInterpolationModeFant);
            if (SUCCEEDED(hr)) {
                source = scaler;
            } else {
                texW = imgW;
                texH = imgH;
            }
        }
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;

    winrt::com_ptr<IWICFormatConverter> converter;
    hr = wicFactory->CreateFormatConverter(converter.put());
    if (FAILED(hr)) return hr;

    hr = converter->Initialize(
        source.get(),
        GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0f,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) return hr;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;

    const uint32_t stride = texW * 4u;
    const size_t totalBytes = static_cast<size_t>(stride) * static_cast<size_t>(texH);
    if (totalBytes == 0 || totalBytes > 0xFFFFFFFFull) return E_OUTOFMEMORY;
    outPixels.resize(totalBytes);

    // Copy in bounded row bands so cancellation can interrupt long WIC decodes (R29).
    constexpr uint32_t kRowsPerChunk = 64u;
    const bool chunked = texH > kRowsPerChunk;
    if (chunked) {
        bool fallbackToFullCopy = false;
        for (uint32_t y = 0; y < texH; y += kRowsPerChunk) {
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                outPixels.clear();
                return E_ABORT;
            }
            const uint32_t rows = std::min(kRowsPerChunk, texH - y);
            const UINT cbChunk = rows * stride;
            WICRect rc{ 0, static_cast<INT>(y), static_cast<INT>(texW), static_cast<INT>(rows) };
            hr = converter->CopyPixels(&rc, stride, cbChunk, outPixels.data() + static_cast<size_t>(y) * stride);
            if (FAILED(hr)) {
                if (hr == E_INVALIDARG || hr == WINCODEC_ERR_UNSUPPORTEDOPERATION) {
                    fallbackToFullCopy = true;
                    break;
                }
                outPixels.clear();
                return hr;
            }
        }
        if (fallbackToFullCopy) {
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                outPixels.clear();
                return E_ABORT;
            }
            hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(totalBytes), outPixels.data());
        }
    } else {
        hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(totalBytes), outPixels.data());
    }
    if (FAILED(hr)) {
        outPixels.clear();
        return hr;
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outPixels.clear();
        return E_ABORT;
    }

    outTexW = texW;
    outTexH = texH;
    return S_OK;
}

uint32_t sample_bgra_bilinear(const uint8_t* src, uint32_t w, uint32_t h, float u, float v) noexcept {
    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(w - 1u);
    const float fy = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(h - 1u);
    const uint32_t x0 = static_cast<uint32_t>(fx);
    const uint32_t y0 = static_cast<uint32_t>(fy);
    const uint32_t x1 = std::min(x0 + 1u, w - 1u);
    const uint32_t y1 = std::min(y0 + 1u, h - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const uint8_t* p00 = src + (static_cast<size_t>(y0) * w + x0) * 4u;
    const uint8_t* p10 = src + (static_cast<size_t>(y0) * w + x1) * 4u;
    const uint8_t* p01 = src + (static_cast<size_t>(y1) * w + x0) * 4u;
    const uint8_t* p11 = src + (static_cast<size_t>(y1) * w + x1) * 4u;

    const float w00 = (1.0f - tx) * (1.0f - ty);
    const float w10 = tx * (1.0f - ty);
    const float w01 = (1.0f - tx) * ty;
    const float w11 = tx * ty;

    const uint8_t b = static_cast<uint8_t>(std::lround(p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11));
    const uint8_t g = static_cast<uint8_t>(std::lround(p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11));
    const uint8_t r = static_cast<uint8_t>(std::lround(p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11));
    const uint8_t a = static_cast<uint8_t>(std::lround(p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11));
    return (static_cast<uint32_t>(a) << 24) |
           (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) |
           static_cast<uint32_t>(b);
}

void compute_monitor_uv_for_position(
    DESKTOP_WALLPAPER_POSITION pos,
    uint32_t origImgW,
    uint32_t origImgH,
    const RECT& monRect,
    float& outU0,
    float& outV0,
    float& outU1,
    float& outV1) {
    const int monW = std::max<int>(1, static_cast<int>(monRect.right - monRect.left));
    const int monH = std::max<int>(1, static_cast<int>(monRect.bottom - monRect.top));

    if (pos == DWPOS_SPAN) {
        const int virtX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtY = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtW = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int virtH = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

        float vu0 = 0.0f, vv0 = 0.0f, vu1 = 1.0f, vv1 = 1.0f;
        WallpaperBaker::ComputeCropRect(
            static_cast<int>(DWPOS_SPAN),
            static_cast<int>(origImgW),
            static_cast<int>(origImgH),
            virtW,
            virtH,
            &vu0, &vv0, &vu1, &vv1);

        const float rx0 = static_cast<float>(monRect.left - virtX) / static_cast<float>(virtW);
        const float ry0 = static_cast<float>(monRect.top - virtY) / static_cast<float>(virtH);
        const float rx1 = static_cast<float>(monRect.right - virtX) / static_cast<float>(virtW);
        const float ry1 = static_cast<float>(monRect.bottom - virtY) / static_cast<float>(virtH);

        outU0 = vu0 + (vu1 - vu0) * rx0;
        outV0 = vv0 + (vv1 - vv0) * ry0;
        outU1 = vu0 + (vu1 - vu0) * rx1;
        outV1 = vv0 + (vv1 - vv0) * ry1;
        return;
    }

    WallpaperBaker::ComputeCropRect(
        static_cast<int>(pos),
        static_cast<int>(origImgW),
        static_cast<int>(origImgH),
        monW,
        monH,
        &outU0, &outV0, &outU1, &outV1);
}

bool query_wallpaper_info_for_rect(
    const RECT& targetMonRect,
    RECT& outResolvedRect,
    std::wstring& outWpPath,
    DESKTOP_WALLPAPER_POSITION& outPos,
    COLORREF& outBgColor) {
    outResolvedRect = targetMonRect;
    outWpPath.clear();
    outPos = DWPOS_FILL;
    outBgColor = RGB(18, 22, 30);

    ScopedComInit comInit;
    if (!comInit.ok()) {
        return false;
    }

    winrt::com_ptr<IDesktopWallpaper> dw;
    HRESULT hr = CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(dw.put()));
    if (FAILED(hr) || !dw) {
        return false;
    }

    dw->GetPosition(&outPos);
    dw->GetBackgroundColor(&outBgColor);

    UINT monCount = 0;
    hr = dw->GetMonitorDevicePathCount(&monCount);
    if (FAILED(hr) || monCount == 0) {
        return false;
    }

    struct MonEntry {
        LPWSTR id = nullptr;
        RECT rc{};
    };
    std::vector<MonEntry> entries;
    std::vector<RECT> rects;
    entries.reserve(monCount);
    rects.reserve(monCount);

    for (UINT i = 0; i < monCount; ++i) {
        LPWSTR monId = nullptr;
        if (SUCCEEDED(dw->GetMonitorDevicePathAt(i, &monId)) && monId) {
            RECT rc{};
            if (FAILED(dw->GetMonitorRECT(monId, &rc)) || (rc.right - rc.left) <= 0 || (rc.bottom - rc.top) <= 0) {
                rc = targetMonRect;
            }
            entries.push_back({ monId, rc });
            rects.push_back(rc);
        }
    }

    if (entries.empty()) {
        return false;
    }

    int idx = WallpaperBaker::MatchMonitorIndexByRect(rects, targetMonRect);
    if (idx < 0 || idx >= static_cast<int>(entries.size())) {
        idx = 0;
    }

    outResolvedRect = entries[static_cast<size_t>(idx)].rc;
    LPWSTR wpRaw = nullptr;
    if (SUCCEEDED(dw->GetWallpaper(entries[static_cast<size_t>(idx)].id, &wpRaw)) && wpRaw) {
        outWpPath = wpRaw;
        CoTaskMemFree(wpRaw);
    }

    for (auto& e : entries) {
        if (e.id) CoTaskMemFree(e.id);
    }
    return true;
}

} // namespace

HRESULT WallpaperBaker::ComputeCropRect(
    int positionEnum,
    int imgW,
    int imgH,
    int monW,
    int monH,
    float* outU0,
    float* outV0,
    float* outU1,
    float* outV1) {
    if (!outU0 || !outV0 || !outU1 || !outV1) {
        return E_POINTER;
    }
    if (imgW <= 0 || imgH <= 0 || monW <= 0 || monH <= 0) {
        return E_INVALIDARG;
    }
    if (positionEnum < static_cast<int>(DWPOS_CENTER) ||
        positionEnum > static_cast<int>(DWPOS_SPAN)) {
        return E_INVALIDARG;
    }

    const double iw = static_cast<double>(imgW);
    const double ih = static_cast<double>(imgH);
    const double mw = static_cast<double>(monW);
    const double mh = static_cast<double>(monH);

    double u0 = 0.0;
    double v0 = 0.0;
    double u1 = 1.0;
    double v1 = 1.0;

    switch (static_cast<DESKTOP_WALLPAPER_POSITION>(positionEnum)) {
        case DWPOS_CENTER: {
            // 1:1 pixel mapping centered on monitor.
            // If monitor > image, UVs extend outside [0, 1] (filled with desktop background color).
            const double uSpan = mw / iw;
            const double vSpan = mh / ih;
            u0 = 0.5 - 0.5 * uSpan;
            u1 = 0.5 + 0.5 * uSpan;
            v0 = 0.5 - 0.5 * vSpan;
            v1 = 0.5 + 0.5 * vSpan;
            break;
        }

        case DWPOS_TILE: {
            // 1:1 pixel mapping anchored at top-left, tiled across monitor.
            u0 = 0.0;
            v0 = 0.0;
            u1 = mw / iw;
            v1 = mh / ih;
            break;
        }

        case DWPOS_STRETCH: {
            // Non-uniform stretch covering the entire monitor.
            u0 = 0.0;
            v0 = 0.0;
            u1 = 1.0;
            v1 = 1.0;
            break;
        }

        case DWPOS_FIT: {
            // Uniform scale to fit entirely inside monitor (letterbox/pillarbox outside [0, 1]).
            const double scale = std::min(mw / iw, mh / ih);
            const double dispW = iw * scale;
            const double dispH = ih * scale;
            const double uSpan = mw / dispW;
            const double vSpan = mh / dispH;
            u0 = 0.5 - 0.5 * uSpan;
            u1 = 0.5 + 0.5 * uSpan;
            v0 = 0.5 - 0.5 * vSpan;
            v1 = 0.5 + 0.5 * vSpan;
            break;
        }

        case DWPOS_FILL:
        case DWPOS_SPAN: {
            // Uniform scale to cover target rectangle completely, cropping excess symmetrically.
            // For multi-monitor DWPOS_SPAN, callers pass virtual desktop dimensions and sub-slice per monitor.
            const double scale = std::max(mw / iw, mh / ih);
            const double dispW = iw * scale;
            const double dispH = ih * scale;
            const double uSpan = mw / dispW;
            const double vSpan = mh / dispH;
            u0 = 0.5 - 0.5 * uSpan;
            u1 = 0.5 + 0.5 * uSpan;
            v0 = 0.5 - 0.5 * vSpan;
            v1 = 0.5 + 0.5 * vSpan;
            break;
        }

        default:
            return E_INVALIDARG;
    }

    *outU0 = static_cast<float>(u0);
    *outV0 = static_cast<float>(v0);
    *outU1 = static_cast<float>(u1);
    *outV1 = static_cast<float>(v1);
    return S_OK;
}

uint32_t WallpaperBaker::ComputeMonitorKey(const RECT& rc) noexcept {
    return roundly::compute_monitor_rect_key(rc);
}

std::vector<DisplayMonitorInfo> WallpaperBaker::EnumerateDisplayMonitors() {
    std::vector<DisplayMonitorInfo> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hMon, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<DisplayMonitorInfo>*>(lp);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            DisplayMonitorInfo info{};
            info.deviceName = mi.szDevice;
            info.rcMonitor = mi.rcMonitor;
            info.monitorKey = ComputeMonitorKey(mi.rcMonitor);
            info.isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            list->push_back(std::move(info));
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));

    std::sort(out.begin(), out.end(), [](const DisplayMonitorInfo& a, const DisplayMonitorInfo& b) {
        if (a.isPrimary != b.isPrimary) return a.isPrimary > b.isPrimary;
        if (a.rcMonitor.left != b.rcMonitor.left) return a.rcMonitor.left < b.rcMonitor.left;
        return a.rcMonitor.top < b.rcMonitor.top;
    });
    return out;
}

int WallpaperBaker::MatchMonitorIndexByRect(const std::vector<RECT>& candidateRects, const RECT& targetRect) {
    for (size_t i = 0; i < candidateRects.size(); ++i) {
        const RECT& c = candidateRects[i];
        if (c.left == targetRect.left &&
            c.top == targetRect.top &&
            c.right == targetRect.right &&
            c.bottom == targetRect.bottom) {
            return static_cast<int>(i);
        }
    }

    int bestIdx = -1;
    int64_t bestArea = 0;
    for (size_t i = 0; i < candidateRects.size(); ++i) {
        RECT inter{};
        if (IntersectRect(&inter, &candidateRects[i], &targetRect)) {
            const int64_t w = std::max<int64_t>(0, inter.right - inter.left);
            const int64_t h = std::max<int64_t>(0, inter.bottom - inter.top);
            const int64_t area = w * h;
            if (area > bestArea) {
                bestArea = area;
                bestIdx = static_cast<int>(i);
            }
        }
    }
    return bestIdx;
}

WallpaperSignature WallpaperBaker::QueryFileSignature(
    const std::wstring& path,
    DESKTOP_WALLPAPER_POSITION pos,
    COLORREF bgColor) {
    WallpaperSignature sig{};
    sig.path = path;
    sig.position = pos;
    sig.bgColor = bgColor;

    if (!path.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
            sig.fileSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | static_cast<uint64_t>(fad.nFileSizeLow);
            sig.lastWriteTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                                static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
        }
    }
    return sig;
}

bool WallpaperBaker::QueryCurrentWallpaperSignatureForRect(
    const RECT& targetMonRect,
    WallpaperSignature& outSig) {
    RECT resolved{};
    std::wstring wpPath;
    DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
    COLORREF bg = RGB(18, 22, 30);
    if (!query_wallpaper_info_for_rect(targetMonRect, resolved, wpPath, pos, bg)) {
        return false;
    }
    outSig = QueryFileSignature(wpPath, pos, bg);
    return true;
}

StripCropPlan WallpaperBaker::ComputeStripCropPlan(
    const RECT& monRect,
    TaskbarEdge edge,
    uint32_t taskbarWidthPx,
    uint32_t taskbarHeightPx,
    uint32_t blurMarginPx) {
    const uint32_t monW = static_cast<uint32_t>(std::max<LONG>(1, monRect.right - monRect.left));
    const uint32_t monH = static_cast<uint32_t>(std::max<LONG>(1, monRect.bottom - monRect.top));

    StripCropPlan plan{};
    if (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right) {
        const uint32_t tbW = std::clamp(taskbarWidthPx > 0 ? taskbarWidthPx : 48u, 1u, monW);
        const uint32_t stripW = std::min(monW, tbW + blurMarginPx);
        plan.texWidth = stripW;
        plan.texHeight = monH;
        if (edge == TaskbarEdge::Left) {
            plan.stripRectInMonitor = RECT{ 0, 0, static_cast<LONG>(stripW), static_cast<LONG>(monH) };
            plan.taskbarUvInStrip = UvRect{ 0.0f, 0.0f, static_cast<float>(tbW) / static_cast<float>(stripW), 1.0f };
        } else {
            plan.stripRectInMonitor = RECT{ static_cast<LONG>(monW - stripW), 0, static_cast<LONG>(monW), static_cast<LONG>(monH) };
            plan.taskbarUvInStrip = UvRect{ static_cast<float>(stripW - tbW) / static_cast<float>(stripW), 0.0f, 1.0f, 1.0f };
        }
    } else {
        const uint32_t tbH = std::clamp(taskbarHeightPx > 0 ? taskbarHeightPx : 48u, 1u, monH);
        const uint32_t stripH = std::min(monH, tbH + blurMarginPx);
        plan.texWidth = monW;
        plan.texHeight = stripH;
        if (edge == TaskbarEdge::Top) {
            plan.stripRectInMonitor = RECT{ 0, 0, static_cast<LONG>(monW), static_cast<LONG>(stripH) };
            plan.taskbarUvInStrip = UvRect{ 0.0f, 0.0f, 1.0f, static_cast<float>(tbH) / static_cast<float>(stripH) };
        } else {
            plan.stripRectInMonitor = RECT{ 0, static_cast<LONG>(monH - stripH), static_cast<LONG>(monW), static_cast<LONG>(monH) };
            plan.taskbarUvInStrip = UvRect{ 0.0f, static_cast<float>(stripH - tbH) / static_cast<float>(stripH), 1.0f, 1.0f };
        }
    }

    plan.vramBytes = static_cast<uint64_t>(plan.texWidth) * static_cast<uint64_t>(plan.texHeight) * 4ULL;
    return plan;
}

UvRect WallpaperBaker::ComputeStripUvRect(
    const BakedWallpaper& wp,
    TaskbarEdge edge,
    uint32_t stripWidthPx,
    uint32_t stripHeightPx) {
    if (wp.isPreCroppedStrip) {
        return wp.stripUvInTexture;
    }

    const float monW = static_cast<float>(std::max<LONG>(1, wp.monitorRect.right - wp.monitorRect.left));
    const float monH = static_cast<float>(std::max<LONG>(1, wp.monitorRect.bottom - wp.monitorRect.top));

    const float fracW = std::clamp(static_cast<float>(stripWidthPx) / monW, 0.0f, 1.0f);
    const float fracH = std::clamp(static_cast<float>(stripHeightPx) / monH, 0.0f, 1.0f);

    float nx0 = 0.0f;
    float ny0 = 0.0f;
    float nx1 = 1.0f;
    float ny1 = 1.0f;

    switch (edge) {
        case TaskbarEdge::Bottom:
            nx0 = 0.0f;
            nx1 = 1.0f;
            ny0 = 1.0f - fracH;
            ny1 = 1.0f;
            break;
        case TaskbarEdge::Top:
            nx0 = 0.0f;
            nx1 = 1.0f;
            ny0 = 0.0f;
            ny1 = fracH;
            break;
        case TaskbarEdge::Left:
            nx0 = 0.0f;
            nx1 = fracW;
            ny0 = 0.0f;
            ny1 = 1.0f;
            break;
        case TaskbarEdge::Right:
            nx0 = 1.0f - fracW;
            nx1 = 1.0f;
            ny0 = 0.0f;
            ny1 = 1.0f;
            break;
        default:
            nx0 = 0.0f;
            nx1 = 1.0f;
            ny0 = 1.0f - fracH;
            ny1 = 1.0f;
            break;
    }

    UvRect out{};
    out.u0 = wp.monitorU0 + (wp.monitorU1 - wp.monitorU0) * nx0;
    out.v0 = wp.monitorV0 + (wp.monitorV1 - wp.monitorV0) * ny0;
    out.u1 = wp.monitorU0 + (wp.monitorU1 - wp.monitorU0) * nx1;
    out.v1 = wp.monitorV0 + (wp.monitorV1 - wp.monitorV0) * ny1;
    return out;
}

UvRect WallpaperBaker::ComputeMicaUvRect(
    const BakedWallpaper& wp,
    TaskbarEdge edge,
    uint32_t stripWidthPx,
    uint32_t stripHeightPx) noexcept {
    const float monW = static_cast<float>(std::max<LONG>(1, wp.monitorRect.right - wp.monitorRect.left));
    const float monH = static_cast<float>(std::max<LONG>(1, wp.monitorRect.bottom - wp.monitorRect.top));

    const float fracW = std::clamp(static_cast<float>(stripWidthPx) / monW, 0.0f, 1.0f);
    const float fracH = std::clamp(static_cast<float>(stripHeightPx) / monH, 0.0f, 1.0f);

    switch (edge) {
        case TaskbarEdge::Bottom:
            return UvRect{ 0.0f, 1.0f - fracH, 1.0f, 1.0f };
        case TaskbarEdge::Top:
            return UvRect{ 0.0f, 0.0f, 1.0f, fracH };
        case TaskbarEdge::Left:
            return UvRect{ 0.0f, 0.0f, fracW, 1.0f };
        case TaskbarEdge::Right:
            return UvRect{ 1.0f - fracW, 0.0f, 1.0f, 1.0f };
        default:
            return UvRect{ 0.0f, 1.0f - fracH, 1.0f, 1.0f };
    }
}

UvRect WallpaperBaker::ComputeBackdropMicaUv(
    const BakedWallpaper& wp,
    TaskbarEdge edge,
    uint32_t stripWidthPx,
    uint32_t stripHeightPx) noexcept {
    if (wp.isSyntheticFallback || wp.isSolidFallback) {
        return UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    }
    return ComputeMicaUvRect(wp, edge, stripWidthPx, stripHeightPx);
}

bool WallpaperBaker::ShouldReloadBackdrop(
    bool paramsMatchLoaded,
    bool loadedIsFallback,
    bool haveSignature,
    const WallpaperSignature& currentSignature,
    const WallpaperSignature& loadedSignature) noexcept {
    if (!paramsMatchLoaded) {
        return true;
    }
    if (loadedIsFallback) {
        // Fallback must recover both when a real source appears and when the probe
        // itself is temporarily unavailable (R15).
        if (!haveSignature) {
            return true;
        }
        return !(currentSignature == loadedSignature);
    }
    return haveSignature && !(currentSignature == loadedSignature);
}

PreviewCropPlan WallpaperBaker::ComputePreviewCropPlan(
    const RECT& monRect,
    TaskbarEdge edge,
    uint32_t previewWidthPx,
    uint32_t previewHeightPx,
    uint32_t blurMarginPx) noexcept {
    const uint32_t monW = static_cast<uint32_t>(std::max<LONG>(1, monRect.right - monRect.left));
    const uint32_t monH = static_cast<uint32_t>(std::max<LONG>(1, monRect.bottom - monRect.top));
    const uint32_t viewW = std::max(1u, previewWidthPx);
    const uint32_t viewH = std::max(1u, previewHeightPx);

    const double scale = std::max(
        static_cast<double>(viewW) / static_cast<double>(monW),
        static_cast<double>(viewH) / static_cast<double>(monH));
    const double cropWf = static_cast<double>(viewW) / scale;
    const double cropHf = static_cast<double>(viewH) / scale;

    const uint32_t cropW = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(cropWf)), 1u, monW);
    const uint32_t cropH = std::clamp<uint32_t>(static_cast<uint32_t>(std::lround(cropHf)), 1u, monH);

    uint32_t x0 = 0;
    uint32_t y0 = 0;
    switch (edge) {
        case TaskbarEdge::Top:
            x0 = (monW - cropW) / 2u;
            y0 = 0u;
            break;
        case TaskbarEdge::Left:
            x0 = 0u;
            y0 = (monH - cropH) / 2u;
            break;
        case TaskbarEdge::Right:
            x0 = monW - cropW;
            y0 = (monH - cropH) / 2u;
            break;
        case TaskbarEdge::Bottom:
        default:
            x0 = (monW - cropW) / 2u;
            y0 = monH - cropH;
            break;
    }
    const uint32_t x1 = x0 + cropW;
    const uint32_t y1 = y0 + cropH;

    const uint32_t tx0 = (x0 > blurMarginPx) ? (x0 - blurMarginPx) : 0u;
    const uint32_t ty0 = (y0 > blurMarginPx) ? (y0 - blurMarginPx) : 0u;
    const uint32_t tx1 = std::min(monW, x1 + blurMarginPx);
    const uint32_t ty1 = std::min(monH, y1 + blurMarginPx);
    const uint32_t texMonW = std::max(1u, tx1 - tx0);
    const uint32_t texMonH = std::max(1u, ty1 - ty0);

    const double desiredW = std::max<double>(static_cast<double>(viewW), 768.0);
    const double desiredH = std::max<double>(static_cast<double>(viewH), 256.0);
    double texScale = std::min(
        1.0,
        std::max(desiredW / static_cast<double>(cropW), desiredH / static_cast<double>(cropH)));
    if (static_cast<double>(texMonW) * texScale > 2048.0) {
        texScale = 2048.0 / static_cast<double>(texMonW);
    }
    if (static_cast<double>(texMonH) * texScale > 2048.0) {
        texScale = 2048.0 / static_cast<double>(texMonH);
    }

    PreviewCropPlan plan{};
    plan.cropRectInMonitor = RECT{
        static_cast<LONG>(x0), static_cast<LONG>(y0),
        static_cast<LONG>(x1), static_cast<LONG>(y1)
    };
    plan.textureRectInMonitor = RECT{
        static_cast<LONG>(tx0), static_cast<LONG>(ty0),
        static_cast<LONG>(tx1), static_cast<LONG>(ty1)
    };
    plan.cropWidth = cropW;
    plan.cropHeight = cropH;
    plan.texWidth = std::max<uint32_t>(16u, static_cast<uint32_t>(std::lround(static_cast<double>(texMonW) * texScale)));
    plan.texHeight = std::max<uint32_t>(16u, static_cast<uint32_t>(std::lround(static_cast<double>(texMonH) * texScale)));

    const double invTexMonW = 1.0 / static_cast<double>(texMonW);
    const double invTexMonH = 1.0 / static_cast<double>(texMonH);
    plan.stripUvInTexture = UvRect{
        static_cast<float>(static_cast<double>(x0 - tx0) * invTexMonW),
        static_cast<float>(static_cast<double>(y0 - ty0) * invTexMonH),
        static_cast<float>(static_cast<double>(x1 - tx0) * invTexMonW),
        static_cast<float>(static_cast<double>(y1 - ty0) * invTexMonH)
    };

    const double invMonW = 1.0 / static_cast<double>(monW);
    const double invMonH = 1.0 / static_cast<double>(monH);
    plan.monitorBackdropUv = UvRect{
        static_cast<float>(static_cast<double>(x0) * invMonW),
        static_cast<float>(static_cast<double>(y0) * invMonH),
        static_cast<float>(static_cast<double>(x1) * invMonW),
        static_cast<float>(static_cast<double>(y1) * invMonH)
    };
    return plan;
}

namespace {

uint32_t compute_mica_strip_coord_rect(
    TaskbarEdge edge,
    uint32_t texWidth,
    uint32_t texHeight,
    uint32_t taskbarWidthPx,
    uint32_t taskbarHeightPx,
    const std::vector<uint32_t>& stripPixels,
    roundly::BgraImageView& outView) noexcept {
    if (stripPixels.empty() || texWidth == 0 || texHeight == 0) {
        outView = {};
        return 0;
    }
    const uint32_t strideBytes = texWidth * 4u;
    if (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right) {
        const uint32_t tbW = std::clamp(taskbarWidthPx > 0 ? taskbarWidthPx : 48u, 1u, texWidth);
        const uint32_t offsetX = (edge == TaskbarEdge::Right) ? (texWidth - tbW) : 0u;
        outView.pixels = reinterpret_cast<const uint8_t*>(stripPixels.data() + offsetX);
        outView.width = tbW;
        outView.height = texHeight;
        outView.strideBytes = strideBytes;
        return tbW;
    }
    const uint32_t tbH = std::clamp(taskbarHeightPx > 0 ? taskbarHeightPx : 48u, 1u, texHeight);
    const uint32_t offsetY = (edge == TaskbarEdge::Top) ? 0u : (texHeight - tbH);
    outView.pixels = reinterpret_cast<const uint8_t*>(
        stripPixels.data() + static_cast<size_t>(offsetY) * texWidth);
    outView.width = texWidth;
    outView.height = tbH;
    outView.strideBytes = strideBytes;
    return tbH;
}

void build_solid_cpu_backdrop(
    COLORREF color,
    DESKTOP_WALLPAPER_POSITION pos,
    const RECT& monRect,
    TaskbarEdge edge,
    uint32_t taskbarWidthPx,
    uint32_t taskbarHeightPx,
    CpuBakedBackdrop& outCpu) {
    outCpu = {};
    const uint32_t monW = static_cast<uint32_t>(std::max<LONG>(1, monRect.right - monRect.left));
    const uint32_t monH = static_cast<uint32_t>(std::max<LONG>(1, monRect.bottom - monRect.top));
    const uint32_t bgra =
        (0xFFu << 24) |
        (static_cast<uint32_t>(GetRValue(color)) << 16) |
        (static_cast<uint32_t>(GetGValue(color)) << 8) |
        static_cast<uint32_t>(GetBValue(color));

    outCpu.valid = true;
    outCpu.isSolidFallback = true;
    outCpu.fallbackReason = static_cast<uint32_t>(BackdropFallbackReason::Solid);
    outCpu.isPreCroppedStrip = true;
    outCpu.position = pos;
    outCpu.backgroundColor = color;
    outCpu.monitorRect = RECT{ 0, 0, static_cast<LONG>(monW), static_cast<LONG>(monH) };
    outCpu.texWidth = 16u;
    outCpu.texHeight = 16u;
    outCpu.sharpPixels.assign(256u, bgra);

    build_blurred_mip_pyramid_data(
        outCpu.sharpPixels.data(), 16u, 16u,
        outCpu.bw0, outCpu.bh0, outCpu.mip0,
        outCpu.bw1, outCpu.bh1, outCpu.mip1,
        outCpu.bw2, outCpu.bh2, outCpu.mip2,
        outCpu.bw3, outCpu.bh3, outCpu.mip3);

    outCpu.micaWidth = 16u;
    outCpu.micaHeight = 16u;
    outCpu.micaPixels.assign(256u, bgra);
    outCpu.monitorKey = WallpaperBaker::ComputeMonitorKey(monRect);
    outCpu.signature = WallpaperSignature{ {}, 0, 0, pos, color };
    outCpu.analysis = build_solid_analysis(color, outCpu.monitorKey, edge);

    const float fracW = std::clamp(static_cast<float>(taskbarWidthPx > 0 ? taskbarWidthPx : 48u) / static_cast<float>(monW), 0.0f, 1.0f);
    const float fracH = std::clamp(static_cast<float>(taskbarHeightPx > 0 ? taskbarHeightPx : 48u) / static_cast<float>(monH), 0.0f, 1.0f);
    switch (edge) {
        case TaskbarEdge::Top:    outCpu.monitorBackdropUv = UvRect{ 0.0f, 0.0f, 1.0f, fracH }; break;
        case TaskbarEdge::Left:   outCpu.monitorBackdropUv = UvRect{ 0.0f, 0.0f, fracW, 1.0f }; break;
        case TaskbarEdge::Right:  outCpu.monitorBackdropUv = UvRect{ 1.0f - fracW, 0.0f, 1.0f, 1.0f }; break;
        case TaskbarEdge::Bottom:
        default:                  outCpu.monitorBackdropUv = UvRect{ 0.0f, 1.0f - fracH, 1.0f, 1.0f }; break;
    }
}

void build_synthetic_cpu_backdrop(
    const RECT& monRect,
    TaskbarEdge edge,
    uint32_t stripW,
    uint32_t stripH,
    const UvRect& stripUv,
    CpuBakedBackdrop& outCpu) {
    outCpu = {};
    const uint32_t width = std::clamp(stripW, 64u, 4096u);
    const uint32_t height = std::clamp(stripH, 64u, 4096u);
    const auto data = get_or_build_synthetic_backdrop(width, height);
    if (!data || data->pixels.empty()) return;

    outCpu.valid = true;
    outCpu.isSyntheticFallback = true;
    outCpu.fallbackReason = static_cast<uint32_t>(BackdropFallbackReason::Synthetic);
    outCpu.isPreCroppedStrip = true;
    outCpu.position = DWPOS_STRETCH;
    outCpu.backgroundColor = RGB(20, 29, 46);
    outCpu.monitorRect = monRect;
    outCpu.stripUvInTexture = stripUv;
    outCpu.monitorBackdropUv = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    outCpu.texWidth = width;
    outCpu.texHeight = height;
    outCpu.sharpPixels = data->pixels;
    outCpu.bw0 = data->bw0; outCpu.bh0 = data->bh0; outCpu.mip0 = data->mip0;
    outCpu.bw1 = data->bw1; outCpu.bh1 = data->bh1; outCpu.mip1 = data->mip1;
    outCpu.bw2 = data->bw2; outCpu.bh2 = data->bh2; outCpu.mip2 = data->mip2;
    outCpu.bw3 = data->bw3; outCpu.bh3 = data->bh3; outCpu.mip3 = data->mip3;
    outCpu.micaWidth = data->micaWidth;
    outCpu.micaHeight = data->micaHeight;
    outCpu.micaPixels = data->micaPixels;
    outCpu.monitorKey = WallpaperBaker::ComputeMonitorKey(monRect);
    outCpu.analysis = data->analysis;
    outCpu.analysis.monitorKey = outCpu.monitorKey;
    outCpu.analysis.edge = edge;
}

} // namespace

HRESULT WallpaperBaker::DecodeStripFromImageFileCpu(
    const std::wstring& filePath,
    DESKTOP_WALLPAPER_POSITION pos,
    COLORREF bgColor,
    const RECT& monRect,
    TaskbarEdge edge,
    uint32_t taskbarWidthPx,
    uint32_t taskbarHeightPx,
    uint32_t blurMarginPx,
    CpuBakedBackdrop& outCpu,
    const std::atomic<bool>* cancelFlag) {
    outCpu = {};
    if (filePath.empty()) {
        return E_INVALIDARG;
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    const int monW = std::max<int>(1, static_cast<int>(monRect.right - monRect.left));
    const int monH = std::max<int>(1, static_cast<int>(monRect.bottom - monRect.top));

    std::vector<uint8_t> srcPixels;
    uint32_t origImgW = 0, origImgH = 0, srcTexW = 0, srcTexH = 0;
    HRESULT hr = decode_image_bgra_cpu(filePath, 4096u, srcPixels, origImgW, origImgH, srcTexW, srcTexH, cancelFlag);
    if (FAILED(hr) || srcTexW == 0 || srcTexH == 0) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    float monU0 = 0.0f, monV0 = 0.0f, monU1 = 1.0f, monV1 = 1.0f;
    compute_monitor_uv_for_position(pos, origImgW, origImgH, monRect, monU0, monV0, monU1, monV1);

    const StripCropPlan plan = ComputeStripCropPlan(monRect, edge, taskbarWidthPx, taskbarHeightPx, blurMarginPx);
    std::vector<uint32_t> stripPixels(static_cast<size_t>(plan.texWidth) * static_cast<size_t>(plan.texHeight));

    const uint32_t bgBgra =
        (0xFFu << 24) |
        (static_cast<uint32_t>(GetRValue(bgColor)) << 16) |
        (static_cast<uint32_t>(GetGValue(bgColor)) << 8) |
        static_cast<uint32_t>(GetBValue(bgColor));
    float bgRLin = 0.0f, bgGLin = 0.0f, bgBLin = 0.0f;
    srgb_to_linear_rgb(bgBgra, bgRLin, bgGLin, bgBLin);

    const float uSpan = monU1 - monU0;
    const float vSpan = monV1 - monV0;
    const float invMonW = 1.0f / static_cast<float>(monW);
    const float invMonH = 1.0f / static_cast<float>(monH);
    const bool isTile = (pos == DWPOS_TILE);

    for (uint32_t py = 0; py < plan.texHeight; ++py) {
        const float ny = (static_cast<float>(plan.stripRectInMonitor.top) + static_cast<float>(py) + 0.5f) * invMonH;
        float v = monV0 + vSpan * ny;
        if (isTile) {
            v = v - std::floor(v);
        }
        const bool vOut = (!isTile && (v < 0.0f || v >= 1.0f));
        uint32_t* dstRow = stripPixels.data() + static_cast<size_t>(py) * plan.texWidth;

        for (uint32_t px = 0; px < plan.texWidth; ++px) {
            if (vOut) {
                dstRow[px] = bgBgra;
                continue;
            }
            const float nx = (static_cast<float>(plan.stripRectInMonitor.left) + static_cast<float>(px) + 0.5f) * invMonW;
            float u = monU0 + uSpan * nx;
            if (isTile) {
                u = u - std::floor(u);
            } else if (u < 0.0f || u >= 1.0f) {
                dstRow[px] = bgBgra;
                continue;
            }
            dstRow[px] = sample_bgra_bilinear(srcPixels.data(), srcTexW, srcTexH, u, v);
        }
    }

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    // Build visible full-monitor thumbnail (<= 36,864 bytes) via 4x4 linear box supersampling across all 6 modes.
    uint32_t micaW = 0, micaH = 0;
    compute_mica_dimensions(static_cast<uint32_t>(monW), static_cast<uint32_t>(monH), micaW, micaH);
    std::vector<uint32_t> micaPixels(static_cast<size_t>(micaW) * static_cast<size_t>(micaH));
    for (uint32_t ty = 0; ty < micaH; ++ty) {
        const float nyBase = static_cast<float>(ty) / static_cast<float>(micaH);
        uint32_t* dstRow = micaPixels.data() + static_cast<size_t>(ty) * micaW;
        for (uint32_t tx = 0; tx < micaW; ++tx) {
            const float nxBase = static_cast<float>(tx) / static_cast<float>(micaW);
            float accR = 0.0f, accG = 0.0f, accB = 0.0f;
            for (int sy = 0; sy < 4; ++sy) {
                const float ny = nyBase + (static_cast<float>(sy) + 0.5f) / (4.0f * static_cast<float>(micaH));
                float v = monV0 + vSpan * ny;
                if (isTile) v = v - std::floor(v);
                const bool vOut = (!isTile && (v < 0.0f || v >= 1.0f));
                for (int sx = 0; sx < 4; ++sx) {
                    if (vOut) {
                        accR += bgRLin;
                        accG += bgGLin;
                        accB += bgBLin;
                        continue;
                    }
                    const float nx = nxBase + (static_cast<float>(sx) + 0.5f) / (4.0f * static_cast<float>(micaW));
                    float u = monU0 + uSpan * nx;
                    if (isTile) {
                        u = u - std::floor(u);
                    } else if (u < 0.0f || u >= 1.0f) {
                        accR += bgRLin;
                        accG += bgGLin;
                        accB += bgBLin;
                        continue;
                    }
                    const uint32_t samplePx = sample_bgra_bilinear(srcPixels.data(), srcTexW, srcTexH, u, v);
                    float rLin = 0.0f, gLin = 0.0f, bLin = 0.0f;
                    srgb_to_linear_rgb(samplePx, rLin, gLin, bLin);
                    accR += rLin;
                    accG += gLin;
                    accB += bLin;
                }
            }
            dstRow[tx] = linear_rgb_to_bgra(accR * (1.0f / 16.0f), accG * (1.0f / 16.0f), accB * (1.0f / 16.0f));
        }
    }

    // Analyze full-monitor thumbnail + unblurred taskbar strip BEFORE blurring into Mica.
    const roundly::BgraImageView monitorView{
        reinterpret_cast<const uint8_t*>(micaPixels.data()),
        micaW,
        micaH,
        micaW * 4u
    };
    roundly::BgraImageView stripNoMarginView{};
    compute_mica_strip_coord_rect(
        edge, plan.texWidth, plan.texHeight, taskbarWidthPx, taskbarHeightPx, stripPixels, stripNoMarginView);

    outCpu.analysis = roundly::analyze_wallpaper(monitorView, stripNoMarginView);
    outCpu.monitorKey = ComputeMonitorKey(monRect);
    outCpu.analysis.monitorKey = outCpu.monitorKey;
    outCpu.analysis.edge = edge;
    outCpu.analysis.colorSource = roundly::WallpaperColorSource::StaticWallpaper;

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outCpu = {};
        return E_ABORT;
    }

    apply_mica_gaussian_blur(micaPixels, micaW, micaH, static_cast<uint32_t>(monW), static_cast<uint32_t>(monH));

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outCpu = {};
        return E_ABORT;
    }

    build_blurred_mip_pyramid_data(
        stripPixels.data(),
        plan.texWidth,
        plan.texHeight,
        outCpu.bw0, outCpu.bh0, outCpu.mip0,
        outCpu.bw1, outCpu.bh1, outCpu.mip1,
        outCpu.bw2, outCpu.bh2, outCpu.mip2,
        outCpu.bw3, outCpu.bh3, outCpu.mip3);

    outCpu.valid = true;
    outCpu.isTiled = false;
    outCpu.isSyntheticFallback = false;
    outCpu.isSolidFallback = false;
    outCpu.isPreCroppedStrip = true;
    outCpu.position = pos;
    outCpu.backgroundColor = bgColor;
    outCpu.wallpaperPath = filePath;
    outCpu.monitorRect = monRect;
    outCpu.monitorU0 = monU0;
    outCpu.monitorV0 = monV0;
    outCpu.monitorU1 = monU1;
    outCpu.monitorV1 = monV1;
    outCpu.stripRectInMonitor = plan.stripRectInMonitor;
    outCpu.stripUvInTexture = plan.taskbarUvInStrip;
    outCpu.texWidth = plan.texWidth;
    outCpu.texHeight = plan.texHeight;
    outCpu.sharpPixels = std::move(stripPixels);
    outCpu.micaWidth = micaW;
    outCpu.micaHeight = micaH;
    outCpu.micaPixels = std::move(micaPixels);
    outCpu.signature = QueryFileSignature(filePath, pos, bgColor);

    BakedWallpaper uvProbe{};
    uvProbe.monitorRect = monRect;
    const uint32_t tbStripW = (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right)
        ? std::clamp(taskbarWidthPx > 0 ? taskbarWidthPx : 48u, 1u, static_cast<uint32_t>(monW))
        : static_cast<uint32_t>(monW);
    const uint32_t tbStripH = (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right)
        ? static_cast<uint32_t>(monH)
        : std::clamp(taskbarHeightPx > 0 ? taskbarHeightPx : 48u, 1u, static_cast<uint32_t>(monH));
    outCpu.monitorBackdropUv = ComputeMicaUvRect(uvProbe, edge, tbStripW, tbStripH);
    return S_OK;
}

HRESULT WallpaperBaker::DecodePreviewMonitorBackdropCpu(
    uint32_t monitorKey,
    TaskbarEdge edge,
    uint32_t previewWidthPx,
    uint32_t previewHeightPx,
    CpuBakedBackdrop& outCpu,
    const std::atomic<bool>* cancelFlag) {
    outCpu = {};
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    const uint32_t safeW = std::clamp(previewWidthPx, 64u, 4096u);
    const uint32_t safeH = std::clamp(previewHeightPx, 64u, 4096u);
    RECT targetMonRect{ 0, 0, static_cast<LONG>(safeW), static_cast<LONG>(safeH) };

    const auto monitors = EnumerateDisplayMonitors();
    bool matchedMon = false;
    if (!monitors.empty()) {
        if (monitorKey != 0u) {
            for (const auto& m : monitors) {
                if (m.monitorKey == monitorKey) {
                    targetMonRect = m.rcMonitor;
                    matchedMon = true;
                    break;
                }
            }
        }
        if (!matchedMon) {
            targetMonRect = monitors[0].rcMonitor;
        }
    }

    RECT resolvedRect = targetMonRect;
    std::wstring wpPath;
    DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
    COLORREF bgColor = RGB(18, 22, 30);
    if (!query_wallpaper_info_for_rect(targetMonRect, resolvedRect, wpPath, pos, bgColor)) {
        if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;
        build_synthetic_cpu_backdrop(targetMonRect, edge, safeW, safeH, UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, outCpu);
        if (outCpu.valid && monitorKey != 0u && !matchedMon) {
            outCpu.fallbackReason = static_cast<uint32_t>(BackdropFallbackReason::MonitorUnavailable);
        }
        return outCpu.valid ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT hr = DecodePreviewFromImageFileCpu(
        wpPath, pos, bgColor, resolvedRect, edge, safeW, safeH, outCpu, cancelFlag);
    if (SUCCEEDED(hr) && outCpu.valid && monitorKey != 0u && !matchedMon) {
        outCpu.fallbackReason = static_cast<uint32_t>(BackdropFallbackReason::MonitorUnavailable);
    }
    return hr;
}

HRESULT WallpaperBaker::DecodePreviewFromImageFileCpu(
    const std::wstring& filePath,
    DESKTOP_WALLPAPER_POSITION pos,
    COLORREF bgColor,
    const RECT& monRect,
    TaskbarEdge edge,
    uint32_t previewWidthPx,
    uint32_t previewHeightPx,
    CpuBakedBackdrop& outCpu,
    const std::atomic<bool>* cancelFlag) {
    outCpu = {};
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    const uint32_t safeW = std::clamp(previewWidthPx, 64u, 4096u);
    const uint32_t safeH = std::clamp(previewHeightPx, 64u, 4096u);
    const RECT resolvedRect = (monRect.right > monRect.left && monRect.bottom > monRect.top)
        ? monRect
        : RECT{ 0, 0, static_cast<LONG>(safeW), static_cast<LONG>(safeH) };
    const uint32_t monW = static_cast<uint32_t>(std::max<LONG>(1, resolvedRect.right - resolvedRect.left));
    const uint32_t monH = static_cast<uint32_t>(std::max<LONG>(1, resolvedRect.bottom - resolvedRect.top));
    const PreviewCropPlan plan = ComputePreviewCropPlan(resolvedRect, edge, safeW, safeH, 48u);

    if (filePath.empty()) {
        build_solid_cpu_backdrop(bgColor, pos, resolvedRect, edge, plan.cropWidth, plan.cropHeight, outCpu);
        outCpu.monitorBackdropUv = plan.monitorBackdropUv;
        return outCpu.valid ? S_OK : E_FAIL;
    }

    std::vector<uint8_t> srcPixels;
    uint32_t origImgW = 0, origImgH = 0, srcTexW = 0, srcTexH = 0;
    HRESULT hr = decode_image_bgra_cpu(filePath, 4096u, srcPixels, origImgW, origImgH, srcTexW, srcTexH, cancelFlag);
    if (hr == E_ABORT || (cancelFlag && cancelFlag->load(std::memory_order_acquire))) {
        return E_ABORT;
    }
    if (FAILED(hr) || srcTexW == 0 || srcTexH == 0) {
        build_synthetic_cpu_backdrop(resolvedRect, edge, safeW, safeH, UvRect{ 0.0f, 0.0f, 1.0f, 1.0f }, outCpu);
        return outCpu.valid ? S_OK : hr;
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    float monU0 = 0.0f, monV0 = 0.0f, monU1 = 1.0f, monV1 = 1.0f;
    compute_monitor_uv_for_position(pos, origImgW, origImgH, resolvedRect, monU0, monV0, monU1, monV1);

    const uint32_t bgBgra =
        (0xFFu << 24) |
        (static_cast<uint32_t>(GetRValue(bgColor)) << 16) |
        (static_cast<uint32_t>(GetGValue(bgColor)) << 8) |
        static_cast<uint32_t>(GetBValue(bgColor));
    float bgRLin = 0.0f, bgGLin = 0.0f, bgBLin = 0.0f;
    srgb_to_linear_rgb(bgBgra, bgRLin, bgGLin, bgBLin);

    const float uSpan = monU1 - monU0;
    const float vSpan = monV1 - monV0;
    const float invMonW = 1.0f / static_cast<float>(monW);
    const float invMonH = 1.0f / static_cast<float>(monH);
    const bool isTile = (pos == DWPOS_TILE);

    const float texMonL = static_cast<float>(plan.textureRectInMonitor.left);
    const float texMonT = static_cast<float>(plan.textureRectInMonitor.top);
    const float texMonW = static_cast<float>(std::max<LONG>(1, plan.textureRectInMonitor.right - plan.textureRectInMonitor.left));
    const float texMonH = static_cast<float>(std::max<LONG>(1, plan.textureRectInMonitor.bottom - plan.textureRectInMonitor.top));

    std::vector<uint32_t> stripPixels(static_cast<size_t>(plan.texWidth) * static_cast<size_t>(plan.texHeight));
    const float invOutW = 1.0f / static_cast<float>(plan.texWidth);
    const float invOutH = 1.0f / static_cast<float>(plan.texHeight);
    for (uint32_t py = 0; py < plan.texHeight; ++py) {
        const float ny = (texMonT + (static_cast<float>(py) + 0.5f) * invOutH * texMonH) * invMonH;
        float v = monV0 + vSpan * ny;
        if (isTile) v = v - std::floor(v);
        const bool vOut = (!isTile && (v < 0.0f || v >= 1.0f));
        uint32_t* dstRow = stripPixels.data() + static_cast<size_t>(py) * plan.texWidth;
        for (uint32_t px = 0; px < plan.texWidth; ++px) {
            if (vOut) {
                dstRow[px] = bgBgra;
                continue;
            }
            const float nx = (texMonL + (static_cast<float>(px) + 0.5f) * invOutW * texMonW) * invMonW;
            float u = monU0 + uSpan * nx;
            if (isTile) {
                u = u - std::floor(u);
            } else if (u < 0.0f || u >= 1.0f) {
                dstRow[px] = bgBgra;
                continue;
            }
            dstRow[px] = sample_bgra_bilinear(srcPixels.data(), srcTexW, srcTexH, u, v);
        }
    }

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    uint32_t micaW = 0, micaH = 0;
    compute_mica_dimensions(monW, monH, micaW, micaH);
    std::vector<uint32_t> micaPixels(static_cast<size_t>(micaW) * static_cast<size_t>(micaH));
    for (uint32_t ty = 0; ty < micaH; ++ty) {
        const float nyBase = static_cast<float>(ty) / static_cast<float>(micaH);
        uint32_t* dstRow = micaPixels.data() + static_cast<size_t>(ty) * micaW;
        for (uint32_t tx = 0; tx < micaW; ++tx) {
            const float nxBase = static_cast<float>(tx) / static_cast<float>(micaW);
            float accR = 0.0f, accG = 0.0f, accB = 0.0f;
            for (int sy = 0; sy < 4; ++sy) {
                const float ny = nyBase + (static_cast<float>(sy) + 0.5f) / (4.0f * static_cast<float>(micaH));
                float v = monV0 + vSpan * ny;
                if (isTile) v = v - std::floor(v);
                const bool vOut = (!isTile && (v < 0.0f || v >= 1.0f));
                for (int sx = 0; sx < 4; ++sx) {
                    if (vOut) {
                        accR += bgRLin;
                        accG += bgGLin;
                        accB += bgBLin;
                        continue;
                    }
                    const float nx = nxBase + (static_cast<float>(sx) + 0.5f) / (4.0f * static_cast<float>(micaW));
                    float u = monU0 + uSpan * nx;
                    if (isTile) {
                        u = u - std::floor(u);
                    } else if (u < 0.0f || u >= 1.0f) {
                        accR += bgRLin;
                        accG += bgGLin;
                        accB += bgBLin;
                        continue;
                    }
                    const uint32_t samplePx = sample_bgra_bilinear(srcPixels.data(), srcTexW, srcTexH, u, v);
                    float rLin = 0.0f, gLin = 0.0f, bLin = 0.0f;
                    srgb_to_linear_rgb(samplePx, rLin, gLin, bLin);
                    accR += rLin;
                    accG += gLin;
                    accB += bLin;
                }
            }
            dstRow[tx] = linear_rgb_to_bgra(accR * (1.0f / 16.0f), accG * (1.0f / 16.0f), accB * (1.0f / 16.0f));
        }
    }

    const roundly::BgraImageView monitorView{
        reinterpret_cast<const uint8_t*>(micaPixels.data()),
        micaW,
        micaH,
        micaW * 4u
    };
    const uint32_t rx0 = std::min(plan.texWidth - 1u, static_cast<uint32_t>(std::lround(plan.stripUvInTexture.u0 * plan.texWidth)));
    const uint32_t ry0 = std::min(plan.texHeight - 1u, static_cast<uint32_t>(std::lround(plan.stripUvInTexture.v0 * plan.texHeight)));
    const uint32_t rx1 = std::clamp(static_cast<uint32_t>(std::lround(plan.stripUvInTexture.u1 * plan.texWidth)), rx0 + 1u, plan.texWidth);
    const uint32_t ry1 = std::clamp(static_cast<uint32_t>(std::lround(plan.stripUvInTexture.v1 * plan.texHeight)), ry0 + 1u, plan.texHeight);
    const roundly::BgraImageView stripNoMarginView{
        reinterpret_cast<const uint8_t*>(stripPixels.data() + static_cast<size_t>(ry0) * plan.texWidth + rx0),
        rx1 - rx0,
        ry1 - ry0,
        plan.texWidth * 4u
    };

    outCpu.analysis = roundly::analyze_wallpaper(monitorView, stripNoMarginView);
    outCpu.monitorKey = ComputeMonitorKey(resolvedRect);
    outCpu.analysis.monitorKey = outCpu.monitorKey;
    outCpu.analysis.edge = edge;
    outCpu.analysis.colorSource = roundly::WallpaperColorSource::StaticWallpaper;

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outCpu = {};
        return E_ABORT;
    }

    apply_mica_gaussian_blur(micaPixels, micaW, micaH, monW, monH);

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outCpu = {};
        return E_ABORT;
    }

    build_blurred_mip_pyramid_data(
        stripPixels.data(),
        plan.texWidth,
        plan.texHeight,
        outCpu.bw0, outCpu.bh0, outCpu.mip0,
        outCpu.bw1, outCpu.bh1, outCpu.mip1,
        outCpu.bw2, outCpu.bh2, outCpu.mip2,
        outCpu.bw3, outCpu.bh3, outCpu.mip3);

    outCpu.valid = true;
    outCpu.isTiled = false;
    outCpu.isSyntheticFallback = false;
    outCpu.isSolidFallback = false;
    outCpu.isPreCroppedStrip = true;
    outCpu.position = pos;
    outCpu.backgroundColor = bgColor;
    outCpu.wallpaperPath = filePath;
    outCpu.monitorRect = resolvedRect;
    outCpu.monitorU0 = monU0;
    outCpu.monitorV0 = monV0;
    outCpu.monitorU1 = monU1;
    outCpu.monitorV1 = monV1;
    outCpu.stripRectInMonitor = plan.textureRectInMonitor;
    outCpu.stripUvInTexture = plan.stripUvInTexture;
    outCpu.monitorBackdropUv = plan.monitorBackdropUv;
    outCpu.texWidth = plan.texWidth;
    outCpu.texHeight = plan.texHeight;
    outCpu.sharpPixels = std::move(stripPixels);
    outCpu.micaWidth = micaW;
    outCpu.micaHeight = micaH;
    outCpu.micaPixels = std::move(micaPixels);
    outCpu.signature = QueryFileSignature(filePath, pos, bgColor);
    return S_OK;
}

HRESULT WallpaperBaker::UploadCpuBackdropToGpu(
    ID3D11Device* device,
    const CpuBakedBackdrop& cpu,
    BakedWallpaper& outBaked) {
    if (!device || !cpu.valid || cpu.sharpPixels.empty() || cpu.texWidth == 0 || cpu.texHeight == 0) {
        return E_INVALIDARG;
    }

    BakedWallpaper wp{};
    HRESULT hr = upload_bgra_texture(
        device,
        cpu.texWidth,
        cpu.texHeight,
        cpu.sharpPixels.data(),
        cpu.texWidth * 4u,
        wp.texture,
        wp.srv);
    if (FAILED(hr)) return hr;

    upload_blurred_mip_pyramid(
        device,
        cpu.mip0.data(), cpu.bw0, cpu.bh0,
        cpu.mip1.data(), cpu.bw1, cpu.bh1,
        cpu.mip2.data(), cpu.bw2, cpu.bh2,
        cpu.mip3.data(), cpu.bw3, cpu.bh3,
        wp.blurredTexture,
        wp.blurredSrv,
        wp.blurredVramBytes);

    if (!cpu.micaPixels.empty() && cpu.micaWidth > 0 && cpu.micaHeight > 0) {
        if (SUCCEEDED(upload_bgra_texture(
                device,
                cpu.micaWidth,
                cpu.micaHeight,
                cpu.micaPixels.data(),
                cpu.micaWidth * 4u,
                wp.micaTexture,
                wp.micaSrv))) {
            wp.micaVramBytes = static_cast<uint64_t>(cpu.micaWidth) * cpu.micaHeight * 4ULL;
        }
    }

    wp.textureWidth = cpu.texWidth;
    wp.textureHeight = cpu.texHeight;
    wp.monitorRect = cpu.monitorRect;
    wp.monitorU0 = cpu.monitorU0;
    wp.monitorV0 = cpu.monitorV0;
    wp.monitorU1 = cpu.monitorU1;
    wp.monitorV1 = cpu.monitorV1;
    wp.position = cpu.position;
    wp.backgroundColor = cpu.backgroundColor;
    wp.wallpaperPath = cpu.wallpaperPath;
    wp.isTiled = cpu.isTiled;
    wp.isSyntheticFallback = cpu.isSyntheticFallback;
    wp.isSolidFallback = cpu.isSolidFallback;
    wp.fallbackReason = cpu.fallbackReason;
    wp.isPreCroppedStrip = cpu.isPreCroppedStrip;
    wp.stripRectInMonitor = cpu.stripRectInMonitor;
    wp.stripUvInTexture = cpu.stripUvInTexture;
    wp.monitorBackdropUv = cpu.monitorBackdropUv;
    wp.vramBytes = static_cast<uint64_t>(cpu.texWidth) * cpu.texHeight * 4ULL;
    wp.signature = cpu.signature;
    wp.analysis = cpu.analysis;
    wp.monitorKey = cpu.monitorKey;

    outBaked = std::move(wp);
    return S_OK;
}

bool WallpaperBaker::DetectLiveWallpaper(std::wstring* outDetectedClass) {
    return roundly::detect_live_wallpaper_host(false, outDetectedClass);
}

HRESULT WallpaperBaker::LoadImageFileToTexture(
    ID3D11Device* device,
    const std::wstring& filePath,
    uint32_t maxDim,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
    uint32_t& outImgW,
    uint32_t& outImgH,
    uint32_t& outTexW,
    uint32_t& outTexH) {
    if (!device || filePath.empty()) {
        return E_INVALIDARG;
    }

    std::vector<uint8_t> pixels;
    HRESULT hr = decode_image_bgra_cpu(filePath, maxDim, pixels, outImgW, outImgH, outTexW, outTexH, nullptr);
    if (FAILED(hr)) return hr;

    const uint32_t stride = outTexW * 4u;
    return upload_bgra_texture(device, outTexW, outTexH, pixels.data(), stride, outTex, outSrv);
}

HRESULT WallpaperBaker::LoadStripFromImageFile(
    ID3D11Device* device,
    const std::wstring& filePath,
    DESKTOP_WALLPAPER_POSITION pos,
    COLORREF bgColor,
    const RECT& monRect,
    TaskbarEdge edge,
    uint32_t taskbarWidthPx,
    uint32_t taskbarHeightPx,
    uint32_t blurMarginPx,
    BakedWallpaper& outBaked) {
    if (!device || filePath.empty()) {
        return E_INVALIDARG;
    }

    CpuBakedBackdrop cpu{};
    HRESULT hr = DecodeStripFromImageFileCpu(
        filePath,
        pos,
        bgColor,
        monRect,
        edge,
        taskbarWidthPx,
        taskbarHeightPx,
        blurMarginPx,
        cpu,
        nullptr);
    if (FAILED(hr)) return hr;

    return UploadCpuBackdropToGpu(device, cpu, outBaked);
}

HRESULT WallpaperBaker::LoadStripForMonitor(
    ID3D11Device* device,
    const RECT& targetMonRect,
    TaskbarEdge edge,
    uint32_t taskbarWidthPx,
    uint32_t taskbarHeightPx,
    uint32_t blurMarginPx,
    BakedWallpaper& outBaked) {
    if (!device) return E_INVALIDARG;

    RECT resolvedRect = targetMonRect;
    std::wstring wpPath;
    DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
    COLORREF bgColor = RGB(18, 22, 30);

    if (!query_wallpaper_info_for_rect(targetMonRect, resolvedRect, wpPath, pos, bgColor)) {
        const uint32_t fw = static_cast<uint32_t>(std::max<LONG>(1, targetMonRect.right - targetMonRect.left));
        const uint32_t fh = static_cast<uint32_t>(std::max<LONG>(1, targetMonRect.bottom - targetMonRect.top));
        const StripCropPlan plan = ComputeStripCropPlan(targetMonRect, edge, taskbarWidthPx, taskbarHeightPx, blurMarginPx);
        HRESULT hrSyn = CreateSyntheticBackdrop(device, std::min(plan.texWidth, fw), std::min(plan.texHeight, fh), outBaked);
        if (SUCCEEDED(hrSyn)) {
            outBaked.monitorRect = targetMonRect;
            outBaked.isPreCroppedStrip = true;
            outBaked.stripUvInTexture = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
            outBaked.monitorBackdropUv = ComputeBackdropMicaUv(outBaked, edge, taskbarWidthPx, taskbarHeightPx);
            outBaked.vramBytes = static_cast<uint64_t>(outBaked.textureWidth) * outBaked.textureHeight * 4ULL;
            outBaked.monitorKey = ComputeMonitorKey(targetMonRect);
            outBaked.analysis.monitorKey = outBaked.monitorKey;
            outBaked.analysis.edge = edge;
        }
        return hrSyn;
    }

    const uint32_t monW = static_cast<uint32_t>(std::max<LONG>(1, resolvedRect.right - resolvedRect.left));
    const uint32_t monH = static_cast<uint32_t>(std::max<LONG>(1, resolvedRect.bottom - resolvedRect.top));

    if (wpPath.empty()) {
        HRESULT hrSolid = CreateSolidBackdrop(device, bgColor, monW, monH, outBaked);
        if (SUCCEEDED(hrSolid)) {
            outBaked.monitorRect = resolvedRect;
            outBaked.position = pos;
            outBaked.isPreCroppedStrip = true;
            outBaked.stripUvInTexture = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
            outBaked.monitorBackdropUv = ComputeBackdropMicaUv(outBaked, edge, taskbarWidthPx, taskbarHeightPx);
            outBaked.vramBytes = static_cast<uint64_t>(outBaked.textureWidth) * outBaked.textureHeight * 4ULL;
            outBaked.signature = WallpaperSignature{ {}, 0, 0, pos, bgColor };
            outBaked.monitorKey = ComputeMonitorKey(resolvedRect);
            outBaked.analysis.monitorKey = outBaked.monitorKey;
            outBaked.analysis.edge = edge;
        }
        return hrSolid;
    }

    HRESULT hrStrip = LoadStripFromImageFile(
        device,
        wpPath,
        pos,
        bgColor,
        resolvedRect,
        edge,
        taskbarWidthPx,
        taskbarHeightPx,
        blurMarginPx,
        outBaked);
    if (FAILED(hrStrip)) {
        const StripCropPlan plan = ComputeStripCropPlan(resolvedRect, edge, taskbarWidthPx, taskbarHeightPx, blurMarginPx);
        HRESULT hrSyn = CreateSyntheticBackdrop(device, plan.texWidth, plan.texHeight, outBaked);
        if (SUCCEEDED(hrSyn)) {
            outBaked.monitorRect = resolvedRect;
            outBaked.isPreCroppedStrip = true;
            outBaked.stripUvInTexture = plan.taskbarUvInStrip;
            outBaked.monitorBackdropUv = ComputeBackdropMicaUv(outBaked, edge, taskbarWidthPx, taskbarHeightPx);
            outBaked.vramBytes = static_cast<uint64_t>(outBaked.textureWidth) * outBaked.textureHeight * 4ULL;
            outBaked.monitorKey = ComputeMonitorKey(resolvedRect);
            outBaked.analysis.monitorKey = outBaked.monitorKey;
            outBaked.analysis.edge = edge;
        }
        return hrSyn;
    }
    return S_OK;
}

HRESULT WallpaperBaker::CreateSyntheticBackdrop(
    ID3D11Device* device,
    uint32_t width,
    uint32_t height,
    BakedWallpaper& outBaked) {
    if (!device) return E_INVALIDARG;
    width = std::clamp(width, 64u, 4096u);
    height = std::clamp(height, 64u, 4096u);

    const std::shared_ptr<const SyntheticBackdropData> data = get_or_build_synthetic_backdrop(width, height);
    if (!data || data->pixels.empty()) return E_OUTOFMEMORY;

    BakedWallpaper wp{};
    HRESULT hr = upload_bgra_texture(device, width, height, data->pixels.data(), width * 4u, wp.texture, wp.srv);
    if (FAILED(hr)) return hr;

    upload_blurred_mip_pyramid(
        device,
        data->mip0.data(), data->bw0, data->bh0,
        data->mip1.data(), data->bw1, data->bh1,
        data->mip2.data(), data->bw2, data->bh2,
        data->mip3.data(), data->bw3, data->bh3,
        wp.blurredTexture,
        wp.blurredSrv,
        wp.blurredVramBytes);

    if (!data->micaPixels.empty() && data->micaWidth > 0 && data->micaHeight > 0) {
        if (SUCCEEDED(upload_bgra_texture(
                device,
                data->micaWidth,
                data->micaHeight,
                data->micaPixels.data(),
                data->micaWidth * 4u,
                wp.micaTexture,
                wp.micaSrv))) {
            wp.micaVramBytes = static_cast<uint64_t>(data->micaWidth) * data->micaHeight * 4ULL;
        }
    }

    wp.textureWidth = width;
    wp.textureHeight = height;
    wp.vramBytes = static_cast<uint64_t>(width) * height * 4ULL;
    wp.monitorRect = RECT{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    wp.monitorU0 = 0.0f;
    wp.monitorV0 = 0.0f;
    wp.monitorU1 = 1.0f;
    wp.monitorV1 = 1.0f;
    wp.monitorBackdropUv = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    wp.position = DWPOS_STRETCH;
    wp.backgroundColor = RGB(20, 29, 46);
    wp.isTiled = false;
    wp.isSyntheticFallback = true;
    wp.analysis = data->analysis;

    outBaked = std::move(wp);
    return S_OK;
}

HRESULT WallpaperBaker::CreateSolidBackdrop(
    ID3D11Device* device,
    COLORREF color,
    uint32_t monW,
    uint32_t monH,
    BakedWallpaper& outBaked) {
    if (!device) return E_INVALIDARG;

    const uint8_t r = GetRValue(color);
    const uint8_t g = GetGValue(color);
    const uint8_t b = GetBValue(color);
    const uint32_t bgra = (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);

    std::vector<uint32_t> pixels(256u, bgra); // 16x16 allows full 4-level mip pyramid (8x8 -> 4x4 -> 2x2 -> 1x1)
    BakedWallpaper wp{};
    HRESULT hr = upload_bgra_texture(device, 16u, 16u, pixels.data(), 64u, wp.texture, wp.srv);
    if (FAILED(hr)) return hr;

    create_blurred_mip_pyramid(
        device,
        pixels.data(),
        16u,
        16u,
        wp.blurredTexture,
        wp.blurredSrv,
        wp.blurredVramBytes);

    if (SUCCEEDED(upload_bgra_texture(device, 16u, 16u, pixels.data(), 64u, wp.micaTexture, wp.micaSrv))) {
        wp.micaVramBytes = 1024ULL;
    }

    wp.textureWidth = 16u;
    wp.textureHeight = 16u;
    wp.vramBytes = 1024ULL;
    wp.monitorRect = RECT{ 0, 0, static_cast<LONG>(std::max(1u, monW)), static_cast<LONG>(std::max(1u, monH)) };
    wp.monitorU0 = 0.0f;
    wp.monitorV0 = 0.0f;
    wp.monitorU1 = 1.0f;
    wp.monitorV1 = 1.0f;
    wp.monitorBackdropUv = UvRect{ 0.0f, 0.0f, 1.0f, 1.0f };
    wp.position = DWPOS_STRETCH;
    wp.backgroundColor = color;
    wp.isTiled = false;
    wp.isSyntheticFallback = false;
    wp.isSolidFallback = true;
    wp.analysis = build_solid_analysis(color, 0u, TaskbarEdge::Bottom);

    outBaked = std::move(wp);
    return S_OK;
}

HRESULT WallpaperBaker::LoadForMonitor(
    ID3D11Device* device,
    uint32_t monitorIndex,
    uint32_t fallbackWidth,
    uint32_t fallbackHeight,
    BakedWallpaper& outBaked) {
    if (!device) return E_INVALIDARG;

    ScopedComInit comInit;
    if (!comInit.ok()) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    winrt::com_ptr<IDesktopWallpaper> dw;
    HRESULT hr = CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(dw.put()));
    if (FAILED(hr) || !dw) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
    dw->GetPosition(&pos);

    COLORREF bgColor = RGB(18, 22, 30);
    dw->GetBackgroundColor(&bgColor);

    UINT monCount = 0;
    hr = dw->GetMonitorDevicePathCount(&monCount);
    if (FAILED(hr) || monCount == 0) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    const UINT clampedIdx = std::min<UINT>(monitorIndex, monCount - 1u);
    LPWSTR monId = nullptr;
    hr = dw->GetMonitorDevicePathAt(clampedIdx, &monId);
    if (FAILED(hr) || !monId) {
        return CreateSyntheticBackdrop(device, fallbackWidth, fallbackHeight, outBaked);
    }

    RECT monRect{};
    HRESULT hrRect = dw->GetMonitorRECT(monId, &monRect);
    LPWSTR wpPathRaw = nullptr;
    HRESULT hrWp = dw->GetWallpaper(monId, &wpPathRaw);

    std::wstring wpPath = (SUCCEEDED(hrWp) && wpPathRaw) ? std::wstring(wpPathRaw) : std::wstring();
    if (wpPathRaw) CoTaskMemFree(wpPathRaw);
    CoTaskMemFree(monId);

    if (FAILED(hrRect) || (monRect.right - monRect.left) <= 0 || (monRect.bottom - monRect.top) <= 0) {
        monRect = RECT{ 0, 0, static_cast<LONG>(std::max(1u, fallbackWidth)), static_cast<LONG>(std::max(1u, fallbackHeight)) };
    }

    const int monW = static_cast<int>(monRect.right - monRect.left);
    const int monH = static_cast<int>(monRect.bottom - monRect.top);

    // If solid-color desktop (no wallpaper file path), return solid backdrop
    if (wpPath.empty()) {
        HRESULT hrSolid = CreateSolidBackdrop(device, bgColor, static_cast<uint32_t>(monW), static_cast<uint32_t>(monH), outBaked);
        if (SUCCEEDED(hrSolid)) {
            outBaked.monitorRect = monRect;
            outBaked.position = pos;
        }
        return hrSolid;
    }

    // Load wallpaper via WIC (cap GPU texture dimension at 4096 while preserving original dimensions for exact UV math)
    BakedWallpaper baked{};
    uint32_t origImgW = 0;
    uint32_t origImgH = 0;
    uint32_t texW = 0;
    uint32_t texH = 0;
    hr = LoadImageFileToTexture(device, wpPath, 4096u, baked.texture, baked.srv, origImgW, origImgH, texW, texH);
    if (FAILED(hr)) {
        return CreateSyntheticBackdrop(device, static_cast<uint32_t>(monW), static_cast<uint32_t>(monH), outBaked);
    }

    baked.textureWidth = texW;
    baked.textureHeight = texH;
    baked.monitorRect = monRect;
    baked.position = pos;
    baked.backgroundColor = bgColor;
    baked.wallpaperPath = wpPath;
    baked.isTiled = (pos == DWPOS_TILE);
    baked.isSyntheticFallback = false;

    if (pos == DWPOS_SPAN) {
        const int virtX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtY = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtW = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int virtH = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

        float vu0 = 0.0f, vv0 = 0.0f, vu1 = 1.0f, vv1 = 1.0f;
        ComputeCropRect(static_cast<int>(DWPOS_SPAN), static_cast<int>(origImgW), static_cast<int>(origImgH), virtW, virtH, &vu0, &vv0, &vu1, &vv1);

        const float rx0 = static_cast<float>(monRect.left - virtX) / static_cast<float>(virtW);
        const float ry0 = static_cast<float>(monRect.top - virtY) / static_cast<float>(virtH);
        const float rx1 = static_cast<float>(monRect.right - virtX) / static_cast<float>(virtW);
        const float ry1 = static_cast<float>(monRect.bottom - virtY) / static_cast<float>(virtH);

        baked.monitorU0 = vu0 + (vu1 - vu0) * rx0;
        baked.monitorV0 = vv0 + (vv1 - vv0) * ry0;
        baked.monitorU1 = vu0 + (vu1 - vu0) * rx1;
        baked.monitorV1 = vv0 + (vv1 - vv0) * ry1;
    } else {
        ComputeCropRect(
            static_cast<int>(pos),
            static_cast<int>(origImgW),
            static_cast<int>(origImgH),
            monW,
            monH,
            &baked.monitorU0,
            &baked.monitorV0,
            &baked.monitorU1,
            &baked.monitorV1);
    }

    outBaked = std::move(baked);
    return S_OK;
}

} // namespace roundly::render
