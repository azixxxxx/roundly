#include "wallpaper_baker.h"
#include "roundly_live_wallpaper.h"

#include <wincodec.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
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

std::atomic<bool> g_forceWicScalerFailure{ false };
std::mutex g_stripCacheDirMutex;
std::wstring g_stripCacheDirOverride;

constexpr uint32_t kStripCacheMagic = 0x52534331u; // 'RSC1'
constexpr uint32_t kStripCacheVersion = 1u;
constexpr uint64_t kStripCacheMaxFileBytes = 16ULL * 1024ULL * 1024ULL;
constexpr size_t kStripCacheMaxFiles = 16u;

inline uint64_t fast_hash64_update(uint64_t seed, const void* data, size_t bytes) noexcept {
    constexpr uint64_t kP1 = 11400714785074694791ULL;
    constexpr uint64_t kP2 = 14029467366897019727ULL;
    constexpr uint64_t kP3 = 1609587929392839161ULL;
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h0 = seed ^ (bytes * kP3);
    uint64_t h1 = seed + kP1;
    uint64_t h2 = seed - kP2;
    uint64_t h3 = seed ^ kP3;

    size_t i = 0u;
    while (i + 32u <= bytes) {
        uint64_t v0 = 0u, v1 = 0u, v2 = 0u, v3 = 0u;
        std::memcpy(&v0, p + i + 0u, 8u);
        std::memcpy(&v1, p + i + 8u, 8u);
        std::memcpy(&v2, p + i + 16u, 8u);
        std::memcpy(&v3, p + i + 24u, 8u);
        h0 = (h0 ^ (v0 * kP2)) * kP1;
        h1 = (h1 ^ (v1 * kP2)) * kP1;
        h2 = (h2 ^ (v2 * kP2)) * kP1;
        h3 = (h3 ^ (v3 * kP2)) * kP1;
        i += 32u;
    }
    uint64_t h = (h0 ^ (h1 >> 17) ^ (h2 << 13) ^ (h3 >> 29)) * kP1;
    while (i + 8u <= bytes) {
        uint64_t v = 0u;
        std::memcpy(&v, p + i, 8u);
        h = (h ^ (v * kP2)) * kP1;
        i += 8u;
    }
    while (i < bytes) {
        h ^= static_cast<uint64_t>(p[i++]);
        h *= 1099511628211ULL;
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return h;
}

inline uint64_t fnv1a_update_bytes(uint64_t h, const void* data, size_t bytes) noexcept {
    return fast_hash64_update(h, data, bytes);
}

template <typename T>
inline uint64_t fnv1a_update_pod(uint64_t h, const T& value) noexcept {
    return fnv1a_update_bytes(h, &value, sizeof(T));
}

bool ensure_directory_recursive(const std::wstring& dirPath) {
    if (dirPath.empty()) return false;
    DWORD attrs = GetFileAttributesW(dirPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        return true;
    }
    const size_t sep = dirPath.find_last_of(L"\\/");
    if (sep != std::wstring::npos && sep > 0u) {
        const std::wstring parent = dirPath.substr(0u, sep);
        // Avoid recursing on drive root like "C:"
        if (parent.size() > 2u || (parent.size() == 2u && parent[1] != L':')) {
            if (!ensure_directory_recursive(parent)) {
                return false;
            }
        }
    }
    if (CreateDirectoryW(dirPath.c_str(), nullptr)) {
        return true;
    }
    const DWORD err = GetLastError();
    if (err == ERROR_ALREADY_EXISTS) {
        attrs = GetFileAttributesW(dirPath.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0u;
    }
    return false;
}

bool write_file_all(HANDLE hFile, const void* data, size_t bytes) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    size_t writtenTotal = 0u;
    while (writtenTotal < bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes - writtenTotal, 4u * 1024u * 1024u));
        DWORD written = 0u;
        if (!WriteFile(hFile, p + writtenTotal, chunk, &written, nullptr) || written == 0u) {
            return false;
        }
        writtenTotal += written;
    }
    return true;
}

bool read_file_all(HANDLE hFile, void* data, size_t bytes) noexcept {
    auto* p = static_cast<uint8_t*>(data);
    size_t readTotal = 0u;
    while (readTotal < bytes) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes - readTotal, 4u * 1024u * 1024u));
        DWORD rd = 0u;
        if (!ReadFile(hFile, p + readTotal, chunk, &rd, nullptr) || rd == 0u) {
            return false;
        }
        readTotal += rd;
    }
    return true;
}

void prune_old_strip_cache_files(const std::wstring& cacheDir, const std::wstring& keepFilePath) {
    if (cacheDir.empty()) return;
    struct CacheEntry {
        std::wstring path;
        uint64_t writeTime = 0u;
    };
    std::vector<CacheEntry> entries;
    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = cacheDir + L"\\strip_cache_v1_*.bin";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) continue;
        std::wstring fullPath = cacheDir + L"\\" + fd.cFileName;
        const uint64_t wt = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                            static_cast<uint64_t>(fd.ftLastWriteTime.dwLowDateTime);
        entries.push_back({ std::move(fullPath), wt });
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (entries.size() <= kStripCacheMaxFiles) return;
    std::sort(entries.begin(), entries.end(), [](const CacheEntry& a, const CacheEntry& b) {
        return a.writeTime > b.writeTime;
    });
    for (size_t i = kStripCacheMaxFiles; i < entries.size(); ++i) {
        if (_wcsicmp(entries[i].path.c_str(), keepFilePath.c_str()) != 0) {
            DeleteFileW(entries[i].path.c_str());
        }
    }
}

struct StripCacheFileHeader {
    uint32_t magic = 0u;
    uint32_t version = 0u;
    uint64_t keyHash = 0u;
    uint64_t payloadBytes = 0u;
    uint64_t payloadChecksum = 0u;
};
static_assert(sizeof(StripCacheFileHeader) == 32u, "StripCacheFileHeader must be 32 bytes with no padding");

struct StripCachePayloadMeta {
    uint64_t fileSize = 0u;
    uint64_t lastWriteTime = 0u;
    int32_t position = 0;
    uint32_t bgColor = 0u;
    int32_t monLeft = 0;
    int32_t monTop = 0;
    int32_t monRight = 0;
    int32_t monBottom = 0;
    int32_t virtLeft = 0;
    int32_t virtTop = 0;
    int32_t virtRight = 0;
    int32_t virtBottom = 0;
    uint32_t hasVirtualScreenRect = 0u;
    uint32_t edge = 0u;
    uint32_t taskbarWidthPx = 0u;
    uint32_t taskbarHeightPx = 0u;
    uint32_t blurMarginPx = 0u;
    uint32_t lightweight = 0u;
    uint32_t pathChars = 0u;
    uint32_t reserved0 = 0u;

    float monitorU0 = 0.0f;
    float monitorV0 = 0.0f;
    float monitorU1 = 1.0f;
    float monitorV1 = 1.0f;
    int32_t stripLeft = 0;
    int32_t stripTop = 0;
    int32_t stripRight = 0;
    int32_t stripBottom = 0;
    UvRect stripUvInTexture{};
    UvRect monitorBackdropUv{};
    uint32_t monitorKey = 0u;
    uint32_t texWidth = 0u;
    uint32_t texHeight = 0u;
    uint32_t bw0 = 0u, bh0 = 0u;
    uint32_t bw1 = 0u, bh1 = 0u;
    uint32_t bw2 = 0u, bh2 = 0u;
    uint32_t bw3 = 0u, bh3 = 0u;
    uint32_t bw4 = 0u, bh4 = 0u;
    uint32_t micaWidth = 0u;
    uint32_t micaHeight = 0u;
    uint32_t sharpCount = 0u;
    uint32_t mip0Count = 0u;
    uint32_t mip1Count = 0u;
    uint32_t mip2Count = 0u;
    uint32_t mip3Count = 0u;
    uint32_t mip4Count = 0u;
    uint32_t micaCount = 0u;
    uint32_t stripBudgetLimited = 0u;
    uint32_t stripResolutionReduced = 0u;
    float stripTexelScale = 1.0f;
    uint32_t usedRoiDecode = 0u;
    uint32_t usedOverview = 0u;
    uint32_t reserved1 = 0u;
    roundly::WallpaperAnalysis analysis{};
};

double qpc_now_ms() noexcept {
    static const double freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return (f.QuadPart > 0) ? static_cast<double>(f.QuadPart) : 1.0;
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / freq;
}

bool sleep_interruptible_ms(uint32_t ms, const std::atomic<bool>* cancelFlag) {
    const double endMs = qpc_now_ms() + static_cast<double>(ms);
    while (true) {
        if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
            return false;
        }
        const double remaining = endMs - qpc_now_ms();
        if (remaining <= 0.0) {
            return true;
        }
        const DWORD chunk = static_cast<DWORD>(std::min(10.0, remaining));
        Sleep(chunk > 0 ? chunk : 1u);
    }
}

HRESULT upload_bgra_texture(
    ID3D11Device* device,
    uint32_t w,
    uint32_t h,
    const void* pixels,
    uint32_t rowPitch,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv);

uint32_t sample_bgra_bilinear(const uint8_t* src, uint32_t w, uint32_t h, float u, float v) noexcept;

constexpr uint32_t kLinearLutMax = 16384u;

struct LinearBgra14 {
    uint16_t b = 0;
    uint16_t g = 0;
    uint16_t r = 0;
    uint16_t a = 0;
};

const std::array<uint16_t, 256>& srgb_u8_to_lin14_lut() noexcept {
    static const std::array<uint16_t, 256> kLut = []() {
        std::array<uint16_t, 256> lut{};
        for (size_t i = 0; i < 256u; ++i) {
            const float lin = roundly::srgb_to_linear(static_cast<float>(i) * (1.0f / 255.0f));
            const int q = static_cast<int>(std::lround(lin * static_cast<float>(kLinearLutMax)));
            lut[i] = static_cast<uint16_t>(std::clamp(q, 0, static_cast<int>(kLinearLutMax)));
        }
        return lut;
    }();
    return kLut;
}

const std::array<uint8_t, kLinearLutMax + 1u>& lin14_to_srgb_u8_lut() noexcept {
    static const std::array<uint8_t, kLinearLutMax + 1u> kLut = []() {
        std::array<uint8_t, kLinearLutMax + 1u> lut{};
        for (size_t i = 0; i <= kLinearLutMax; ++i) {
            const float srgb = roundly::linear_to_srgb(static_cast<float>(i) * (1.0f / static_cast<float>(kLinearLutMax)));
            const int q = static_cast<int>(std::lround(srgb * 255.0f));
            lut[i] = static_cast<uint8_t>(std::clamp(q, 0, 255));
        }
        return lut;
    }();
    return kLut;
}

void downsample_2x_box_srgb_to_linear(
    const uint32_t* src,
    uint32_t srcW,
    uint32_t srcH,
    std::vector<LinearBgra14>& dst,
    uint32_t dstW,
    uint32_t dstH) {
    const auto& toLin = srgb_u8_to_lin14_lut();
    dst.resize(static_cast<size_t>(dstW) * dstH);
    for (uint32_t y = 0; y < dstH; ++y) {
        const uint32_t sy0 = std::min(y * 2u, srcH - 1u);
        const uint32_t sy1 = std::min(y * 2u + 1u, srcH - 1u);
        const uint32_t* row0 = src + static_cast<size_t>(sy0) * srcW;
        const uint32_t* row1 = src + static_cast<size_t>(sy1) * srcW;
        LinearBgra14* dstRow = dst.data() + static_cast<size_t>(y) * dstW;
        for (uint32_t x = 0; x < dstW; ++x) {
            const uint32_t sx0 = std::min(x * 2u, srcW - 1u);
            const uint32_t sx1 = std::min(x * 2u + 1u, srcW - 1u);
            const uint32_t c00 = row0[sx0];
            const uint32_t c10 = row0[sx1];
            const uint32_t c01 = row1[sx0];
            const uint32_t c11 = row1[sx1];

            const uint32_t sumB = static_cast<uint32_t>(toLin[c00 & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[c10 & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[c01 & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[c11 & 0xFFu]);
            const uint32_t sumG = static_cast<uint32_t>(toLin[(c00 >> 8) & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[(c10 >> 8) & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[(c01 >> 8) & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[(c11 >> 8) & 0xFFu]);
            const uint32_t sumR = static_cast<uint32_t>(toLin[(c00 >> 16) & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[(c10 >> 16) & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[(c01 >> 16) & 0xFFu]) +
                                  static_cast<uint32_t>(toLin[(c11 >> 16) & 0xFFu]);
            const uint32_t sumA = ((c00 >> 24) & 0xFFu) + ((c10 >> 24) & 0xFFu) +
                                  ((c01 >> 24) & 0xFFu) + ((c11 >> 24) & 0xFFu);

            dstRow[x] = LinearBgra14{
                static_cast<uint16_t>((sumB + 2u) >> 2),
                static_cast<uint16_t>((sumG + 2u) >> 2),
                static_cast<uint16_t>((sumR + 2u) >> 2),
                static_cast<uint16_t>((sumA + 2u) >> 2)
            };
        }
    }
}

void downsample_2x_box_linear(
    const LinearBgra14* src,
    uint32_t srcW,
    uint32_t srcH,
    std::vector<LinearBgra14>& dst,
    uint32_t dstW,
    uint32_t dstH) {
    dst.resize(static_cast<size_t>(dstW) * dstH);
    for (uint32_t y = 0; y < dstH; ++y) {
        const uint32_t sy0 = std::min(y * 2u, srcH - 1u);
        const uint32_t sy1 = std::min(y * 2u + 1u, srcH - 1u);
        const LinearBgra14* row0 = src + static_cast<size_t>(sy0) * srcW;
        const LinearBgra14* row1 = src + static_cast<size_t>(sy1) * srcW;
        LinearBgra14* dstRow = dst.data() + static_cast<size_t>(y) * dstW;
        for (uint32_t x = 0; x < dstW; ++x) {
            const uint32_t sx0 = std::min(x * 2u, srcW - 1u);
            const uint32_t sx1 = std::min(x * 2u + 1u, srcW - 1u);
            const LinearBgra14& c00 = row0[sx0];
            const LinearBgra14& c10 = row0[sx1];
            const LinearBgra14& c01 = row1[sx0];
            const LinearBgra14& c11 = row1[sx1];

            dstRow[x] = LinearBgra14{
                static_cast<uint16_t>((static_cast<uint32_t>(c00.b) + c10.b + c01.b + c11.b + 2u) >> 2),
                static_cast<uint16_t>((static_cast<uint32_t>(c00.g) + c10.g + c01.g + c11.g + 2u) >> 2),
                static_cast<uint16_t>((static_cast<uint32_t>(c00.r) + c10.r + c01.r + c11.r + 2u) >> 2),
                static_cast<uint16_t>((static_cast<uint32_t>(c00.a) + c10.a + c01.a + c11.a + 2u) >> 2)
            };
        }
    }
}

void encode_linear14_to_srgb_bgra(
    const std::vector<LinearBgra14>& src,
    std::vector<uint32_t>& dst) {
    const auto& toSrgb = lin14_to_srgb_u8_lut();
    dst.resize(src.size());
    for (size_t i = 0; i < src.size(); ++i) {
        const LinearBgra14& p = src[i];
        const uint32_t b = toSrgb[std::min<uint32_t>(p.b, kLinearLutMax)];
        const uint32_t g = toSrgb[std::min<uint32_t>(p.g, kLinearLutMax)];
        const uint32_t r = toSrgb[std::min<uint32_t>(p.r, kLinearLutMax)];
        const uint32_t a = std::min<uint32_t>(p.a, 255u);
        dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
}

void blur_7tap_gaussian_passes_linear(
    std::vector<LinearBgra14>& cur,
    std::vector<LinearBgra14>& tmp,
    uint32_t bw,
    uint32_t bh,
    int passes) {
    static constexpr uint32_t kWeights[7] = { 1u, 6u, 15u, 20u, 15u, 6u, 1u };
    tmp.resize(static_cast<size_t>(bw) * bh);
    for (int pass = 0; pass < passes; ++pass) {
        for (uint32_t y = 0; y < bh; ++y) {
            const LinearBgra14* row = cur.data() + static_cast<size_t>(y) * bw;
            LinearBgra14* dst = tmp.data() + static_cast<size_t>(y) * bw;
            for (uint32_t x = 0; x < bw; ++x) {
                uint32_t accB = 0, accG = 0, accR = 0, accA = 0;
                for (int k = -3; k <= 3; ++k) {
                    const uint32_t sx = static_cast<uint32_t>(
                        std::clamp<int>(static_cast<int>(x) + k, 0, static_cast<int>(bw) - 1));
                    const uint32_t wt = kWeights[k + 3];
                    const LinearBgra14& px = row[sx];
                    accB += static_cast<uint32_t>(px.b) * wt;
                    accG += static_cast<uint32_t>(px.g) * wt;
                    accR += static_cast<uint32_t>(px.r) * wt;
                    accA += static_cast<uint32_t>(px.a) * wt;
                }
                dst[x] = LinearBgra14{
                    static_cast<uint16_t>((accB + 32u) >> 6),
                    static_cast<uint16_t>((accG + 32u) >> 6),
                    static_cast<uint16_t>((accR + 32u) >> 6),
                    static_cast<uint16_t>((accA + 32u) >> 6)
                };
            }
        }
        for (uint32_t y = 0; y < bh; ++y) {
            LinearBgra14* dst = cur.data() + static_cast<size_t>(y) * bw;
            for (uint32_t x = 0; x < bw; ++x) {
                uint32_t accB = 0, accG = 0, accR = 0, accA = 0;
                for (int k = -3; k <= 3; ++k) {
                    const uint32_t sy = static_cast<uint32_t>(
                        std::clamp<int>(static_cast<int>(y) + k, 0, static_cast<int>(bh) - 1));
                    const uint32_t wt = kWeights[k + 3];
                    const LinearBgra14& px = tmp[static_cast<size_t>(sy) * bw + x];
                    accB += static_cast<uint32_t>(px.b) * wt;
                    accG += static_cast<uint32_t>(px.g) * wt;
                    accR += static_cast<uint32_t>(px.r) * wt;
                    accA += static_cast<uint32_t>(px.a) * wt;
                }
                dst[x] = LinearBgra14{
                    static_cast<uint16_t>((accB + 32u) >> 6),
                    static_cast<uint16_t>((accG + 32u) >> 6),
                    static_cast<uint16_t>((accR + 32u) >> 6),
                    static_cast<uint16_t>((accA + 32u) >> 6)
                };
            }
        }
    }
}

void blur_7tap_gaussian_passes(
    std::vector<uint32_t>& cur,
    std::vector<uint32_t>& tmp,
    uint32_t bw,
    uint32_t bh,
    int passes) {
    (void)tmp;
    const size_t count = static_cast<size_t>(bw) * bh;
    if (count == 0u || cur.size() < count || passes <= 0) {
        return;
    }
    const auto& toLin = srgb_u8_to_lin14_lut();
    std::vector<LinearBgra14> linCur(count);
    std::vector<LinearBgra14> linTmp;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t px = cur[i];
        linCur[i] = LinearBgra14{
            toLin[px & 0xFFu],
            toLin[(px >> 8) & 0xFFu],
            toLin[(px >> 16) & 0xFFu],
            static_cast<uint16_t>((px >> 24) & 0xFFu)
        };
    }
    blur_7tap_gaussian_passes_linear(linCur, linTmp, bw, bh, passes);
    encode_linear14_to_srgb_bgra(linCur, cur);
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

void clamp_dimensions_to_strip_budget(uint32_t& w, uint32_t& h) noexcept {
    const uint64_t bytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ULL;
    if (bytes <= WallpaperBaker::kStripBudgetBytes) {
        return;
    }
    const double scale = std::sqrt(
        static_cast<double>(WallpaperBaker::kStripBudgetBytes) / static_cast<double>(bytes));
    uint32_t tw = std::max<uint32_t>(1u, static_cast<uint32_t>(std::floor(static_cast<double>(w) * scale)));
    uint32_t th = std::max<uint32_t>(1u, static_cast<uint32_t>(std::floor(static_cast<double>(h) * scale)));
    while (static_cast<uint64_t>(tw) * static_cast<uint64_t>(th) * 4ULL > WallpaperBaker::kStripBudgetBytes &&
           (tw > 1u || th > 1u)) {
        if (tw >= th && tw > 1u) {
            --tw;
        } else if (th > 1u) {
            --th;
        } else {
            break;
        }
    }
    w = tw;
    h = th;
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
    std::vector<float>().swap(linA);
    std::vector<float>().swap(linB);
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
    const uint32_t* mip4, uint32_t bw4, uint32_t bh4,
    winrt::com_ptr<ID3D11Texture2D>& outTex,
    winrt::com_ptr<ID3D11ShaderResourceView>& outSrv,
    uint64_t& outVramBytes) noexcept {
    outTex = nullptr;
    outSrv = nullptr;
    outVramBytes = 0;
    if (!device || !mip0 || !mip1 || !mip2 || !mip3 || bw0 < 8u || bh0 < 8u) return;

    // 5 mip levels are only valid when D3D11 can form a 16x8x4x2x1 chain.
    const bool useFifthMip = (std::max(bw0, bh0) >= 16u) && mip4 != nullptr;
    const UINT mipLevels = useFifthMip ? 5u : 4u;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = bw0;
    td.Height = bh0;
    td.MipLevels = mipLevels;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init[5]{};
    init[0].pSysMem = mip0;
    init[0].SysMemPitch = bw0 * 4u;
    init[1].pSysMem = mip1;
    init[1].SysMemPitch = bw1 * 4u;
    init[2].pSysMem = mip2;
    init[2].SysMemPitch = bw2 * 4u;
    init[3].pSysMem = mip3;
    init[3].SysMemPitch = bw3 * 4u;
    if (useFifthMip) {
        init[4].pSysMem = mip4;
        init[4].SysMemPitch = bw4 * 4u;
    }

    winrt::com_ptr<ID3D11Texture2D> tex;
    HRESULT hr = device->CreateTexture2D(&td, init, tex.put());
    if (FAILED(hr)) return;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd{};
    srvd.Format = td.Format;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MostDetailedMip = 0;
    srvd.Texture2D.MipLevels = mipLevels;

    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    hr = device->CreateShaderResourceView(tex.get(), &srvd, srv.put());
    if (FAILED(hr)) return;

    outTex = std::move(tex);
    outSrv = std::move(srv);
    outVramBytes =
        (static_cast<uint64_t>(bw0) * bh0 +
         static_cast<uint64_t>(bw1) * bh1 +
         static_cast<uint64_t>(bw2) * bh2 +
         static_cast<uint64_t>(bw3) * bh3 +
         (useFifthMip ? static_cast<uint64_t>(bw4) * bh4 : 0ULL)) * 4ULL;
}

void build_blurred_mip_pyramid_data(
    const uint32_t* srcBgra,
    uint32_t w,
    uint32_t h,
    uint32_t& bw0, uint32_t& bh0, std::vector<uint32_t>& mip0,
    uint32_t& bw1, uint32_t& bh1, std::vector<uint32_t>& mip1,
    uint32_t& bw2, uint32_t& bh2, std::vector<uint32_t>& mip2,
    uint32_t& bw3, uint32_t& bh3, std::vector<uint32_t>& mip3,
    uint32_t& bw4, uint32_t& bh4, std::vector<uint32_t>& mip4) {
    // Require mip0 dimensions >= 8x8 so D3D11 4-level mipmap dimensions divide strictly by 2 (bw0 -> bw1 -> bw2 -> bw3).
    bw0 = std::max(8u, w / 2u);
    bh0 = std::max(8u, h / 2u);
    bw1 = std::max(4u, bw0 / 2u);
    bh1 = std::max(4u, bh0 / 2u);
    bw2 = std::max(2u, bw1 / 2u);
    bh2 = std::max(2u, bh1 / 2u);
    bw3 = std::max(1u, bw2 / 2u);
    bh3 = std::max(1u, bh2 / 2u);
    bw4 = 0u;
    bh4 = 0u;
    mip4.clear();

    std::vector<LinearBgra14> linA;
    std::vector<LinearBgra14> linB;
    std::vector<LinearBgra14> linTmp;

    downsample_2x_box_srgb_to_linear(srcBgra, w, h, linA, bw0, bh0);
    blur_7tap_gaussian_passes_linear(linA, linTmp, bw0, bh0, 2);
    encode_linear14_to_srgb_bgra(linA, mip0);

    downsample_2x_box_linear(linA.data(), bw0, bh0, linB, bw1, bh1);
    blur_7tap_gaussian_passes_linear(linB, linTmp, bw1, bh1, 2);
    encode_linear14_to_srgb_bgra(linB, mip1);

    downsample_2x_box_linear(linB.data(), bw1, bh1, linA, bw2, bh2);
    blur_7tap_gaussian_passes_linear(linA, linTmp, bw2, bh2, 2);
    encode_linear14_to_srgb_bgra(linA, mip2);

    downsample_2x_box_linear(linA.data(), bw2, bh2, linB, bw3, bh3);
    // Deeper blur passes on mip3 (44 phys px) so the pyramid keeps attenuating toward mip4 (72 phys px).
    blur_7tap_gaussian_passes_linear(linB, linTmp, bw3, bh3, 4);
    encode_linear14_to_srgb_bgra(linB, mip3);

    if (std::max(bw0, bh0) >= 16u) {
        // D3D11 mip chain: level 4 = max(1, dim >> 4), strictly derived from bw0/bh0.
        bw4 = std::max(1u, bw0 >> 4u);
        bh4 = std::max(1u, bh0 >> 4u);
        downsample_2x_box_linear(linB.data(), bw3, bh3, linA, bw4, bh4);
        blur_7tap_gaussian_passes_linear(linA, linTmp, bw4, bh4, 4);
        encode_linear14_to_srgb_bgra(linA, mip4);
    }
    std::vector<LinearBgra14>().swap(linA);
    std::vector<LinearBgra14>().swap(linB);
    std::vector<LinearBgra14>().swap(linTmp);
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

    uint32_t bw0 = 0, bh0 = 0, bw1 = 0, bh1 = 0, bw2 = 0, bh2 = 0, bw3 = 0, bh3 = 0, bw4 = 0, bh4 = 0;
    std::vector<uint32_t> mip0, mip1, mip2, mip3, mip4;
    build_blurred_mip_pyramid_data(
        srcBgra, w, h,
        bw0, bh0, mip0,
        bw1, bh1, mip1,
        bw2, bh2, mip2,
        bw3, bh3, mip3,
        bw4, bh4, mip4);
    upload_blurred_mip_pyramid(
        device,
        mip0.data(), bw0, bh0,
        mip1.data(), bw1, bh1,
        mip2.data(), bw2, bh2,
        mip3.data(), bw3, bh3,
        mip4.empty() ? nullptr : mip4.data(), bw4, bh4,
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
    uint32_t bw4 = 0, bh4 = 0;
    std::vector<uint32_t> mip0;
    std::vector<uint32_t> mip1;
    std::vector<uint32_t> mip2;
    std::vector<uint32_t> mip3;
    std::vector<uint32_t> mip4;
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
        data->bw3, data->bh3, data->mip3,
        data->bw4, data->bh4, data->mip4);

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

HRESULT copy_bgra_blocks(
    IWICImagingFactory* wicFactory,
    IWICBitmapSource* frame,
    uint32_t regionL,
    uint32_t regionT,
    uint32_t regionW,
    uint32_t regionH,
    std::vector<uint8_t>& outPixels,
    uint64_t maxBudgetBytes = WallpaperBaker::kScratchBudgetBytes);

HRESULT decode_wic_frame_bgra_cpu(
    IWICImagingFactory* wicFactory,
    IWICBitmapFrameDecode* frame,
    uint32_t origImgW,
    uint32_t origImgH,
    uint32_t maxDim,
    std::vector<uint8_t>& outPixels,
    uint32_t& outTexW,
    uint32_t& outTexH,
    const std::atomic<bool>* cancelFlag = nullptr,
    uint64_t maxBudgetBytes = WallpaperBaker::kScratchBudgetBytes,
    bool* outUsedBlock = nullptr) {
    if (outUsedBlock) *outUsedBlock = false;
    if (!wicFactory || !frame || origImgW == 0u || origImgH == 0u) return E_INVALIDARG;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;

    UINT texW = origImgW;
    UINT texH = origImgH;
    winrt::com_ptr<IWICBitmapSource> source;
    source.copy_from(frame);
    bool scalerFailed = false;

    if (maxDim > 0 && (origImgW > maxDim || origImgH > maxDim)) {
        const double scale = std::min(
            static_cast<double>(maxDim) / static_cast<double>(origImgW),
            static_cast<double>(maxDim) / static_cast<double>(origImgH));
        texW = std::max<UINT>(1u, static_cast<UINT>(std::lround(static_cast<double>(origImgW) * scale)));
        texH = std::max<UINT>(1u, static_cast<UINT>(std::lround(static_cast<double>(origImgH) * scale)));

        winrt::com_ptr<IWICBitmapScaler> scaler;
        HRESULT hr = wicFactory->CreateBitmapScaler(scaler.put());
        if (SUCCEEDED(hr)) {
            // Fault injection models Initialize() failure after scaler creation (returns original dims).
            hr = g_forceWicScalerFailure.load(std::memory_order_acquire)
                ? E_FAIL
                : scaler->Initialize(source.get(), texW, texH, WICBitmapInterpolationModeLinear);
            if (SUCCEEDED(hr)) {
                source = scaler;
            } else {
                texW = origImgW;
                texH = origImgH;
                scalerFailed = true;
            }
        } else {
            texW = origImgW;
            texH = origImgH;
            scalerFailed = true;
        }
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) return E_ABORT;

    if (scalerFailed) {
        // Bounded row-block fallback when WIC scaler is unavailable or Initialize fails.
        HRESULT hrBlock = copy_bgra_blocks(wicFactory, frame, 0, 0, origImgW, origImgH, outPixels, maxBudgetBytes);
        if (FAILED(hrBlock)) {
            return hrBlock;
        }
        if (outUsedBlock) *outUsedBlock = true;
        outTexW = origImgW;
        outTexH = origImgH;
        return S_OK;
    }

    winrt::com_ptr<IWICFormatConverter> converter;
    HRESULT hr = wicFactory->CreateFormatConverter(converter.put());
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

    const uint64_t stride64 = static_cast<uint64_t>(texW) * 4ULL;
    if (stride64 == 0 || stride64 > 0xFFFFFFFFULL) {
        outPixels.clear();
        return E_OUTOFMEMORY;
    }
    const uint64_t outBytes = stride64 * static_cast<uint64_t>(texH);
    if (outBytes == 0 || outBytes > maxBudgetBytes || outBytes > WallpaperBaker::kScratchBudgetBytes) {
        outPixels.clear();
        return E_OUTOFMEMORY;
    }
    outPixels.resize(static_cast<size_t>(outBytes));
    const UINT stride = static_cast<UINT>(stride64);
    const UINT totalBytes = static_cast<UINT>(outBytes);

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
            hr = converter->CopyPixels(nullptr, stride, totalBytes, outPixels.data());
        }
    } else {
        hr = converter->CopyPixels(nullptr, stride, totalBytes, outPixels.data());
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

HRESULT decode_image_bgra_cpu(
    const std::wstring& filePath,
    uint32_t maxDim,
    std::vector<uint8_t>& outPixels,
    uint32_t& outImgW,
    uint32_t& outImgH,
    uint32_t& outTexW,
    uint32_t& outTexH,
    const std::atomic<bool>* cancelFlag = nullptr,
    uint64_t maxBudgetBytes = WallpaperBaker::kScratchBudgetBytes) {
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
    return decode_wic_frame_bgra_cpu(
        wicFactory.get(),
        frame.get(),
        imgW,
        imgH,
        maxDim,
        outPixels,
        outTexW,
        outTexH,
        cancelFlag,
        maxBudgetBytes);
}

// Streams a rectangular region of the WIC frame into BGRA8 pixels in bounded row blocks.
// Validates stride, byte-count overflow, and the global scratch budget before allocation.
HRESULT copy_bgra_blocks(
    IWICImagingFactory* wicFactory,
    IWICBitmapSource* frame,
    uint32_t regionL,
    uint32_t regionT,
    uint32_t regionW,
    uint32_t regionH,
    std::vector<uint8_t>& outPixels,
    uint64_t maxBudgetBytes) {
    outPixels.clear();
    if (!wicFactory || !frame || regionW == 0 || regionH == 0) {
        return E_INVALIDARG;
    }
    if (regionL > 0x7FFFFFFFu || regionT > 0x7FFFFFFFu || regionW > 0x7FFFFFFFu || regionH > 0x7FFFFFFFu) {
        return E_INVALIDARG;
    }
    const uint64_t stride64 = static_cast<uint64_t>(regionW) * 4ULL;
    const uint64_t totalBytes = stride64 * static_cast<uint64_t>(regionH);
    const uint64_t budget = std::min(maxBudgetBytes, WallpaperBaker::kScratchBudgetBytes);
    if (stride64 > 0xFFFFFFFFULL || totalBytes > budget) {
        return E_OUTOFMEMORY;
    }
    outPixels.resize(static_cast<size_t>(totalBytes));
    const uint32_t stride = static_cast<uint32_t>(stride64);
    constexpr uint32_t kMaxBandBytes = 4u * 1024u * 1024u;
    uint32_t bandH = kMaxBandBytes / std::max(1u, stride);
    bandH = std::clamp(bandH, 1u, regionH);
    std::vector<uint8_t> band;

    for (uint32_t y = 0; y < regionH; y += bandH) {
        const uint32_t bh = std::min(bandH, regionH - y);
        winrt::com_ptr<IWICBitmapClipper> clipper;
        HRESULT hr = wicFactory->CreateBitmapClipper(clipper.put());
        if (FAILED(hr)) return hr;
        WICRect rc{ static_cast<INT>(regionL), static_cast<INT>(regionT + y), static_cast<INT>(regionW), static_cast<INT>(bh) };
        hr = clipper->Initialize(frame, &rc);
        if (FAILED(hr)) return hr;

        winrt::com_ptr<IWICFormatConverter> converter;
        hr = wicFactory->CreateFormatConverter(converter.put());
        if (FAILED(hr)) return hr;
        hr = converter->Initialize(
            clipper.get(),
            GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0f,
            WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) return hr;

        const uint64_t bandBytes64 = static_cast<uint64_t>(stride) * static_cast<uint64_t>(bh);
        if (bandBytes64 > kMaxBandBytes) return E_OUTOFMEMORY;
        band.resize(static_cast<size_t>(bandBytes64));
        hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(band.size()), band.data());
        if (FAILED(hr)) {
            outPixels.clear();
            return hr;
        }
        std::memcpy(outPixels.data() + static_cast<size_t>(y) * stride, band.data(), static_cast<size_t>(bandBytes64));
    }
    std::vector<uint8_t>().swap(band);
    return S_OK;
}

// Decodes a source region either through WIC clipper+scaler (ROI path) or, when the scaler is
// unavailable/fails, via bounded row-block streaming. Returns final output dimensions in outW/outH.
HRESULT decode_region_scaled_or_blocked(
    IWICImagingFactory* wicFactory,
    IWICBitmapSource* frame,
    uint32_t imgW,
    uint32_t imgH,
    uint32_t regionL,
    uint32_t regionT,
    uint32_t regionW,
    uint32_t regionH,
    uint32_t targetW,
    uint32_t targetH,
    bool allowScaler,
    std::vector<uint8_t>& outPixels,
    uint32_t& outW,
    uint32_t& outH,
    bool& outUsedBlock,
    uint64_t maxBudgetBytes = WallpaperBaker::kScratchBudgetBytes,
    WICBitmapInterpolationMode interpMode = WICBitmapInterpolationModeFant) {
    outW = 0;
    outH = 0;
    outUsedBlock = false;
    outPixels.clear();
    if (!wicFactory || !frame || regionW == 0 || regionH == 0 || targetW == 0 || targetH == 0) {
        return E_INVALIDARG;
    }
    const uint64_t outBytes = static_cast<uint64_t>(targetW) * targetH * 4ULL;
    const uint64_t budget = std::min(maxBudgetBytes, WallpaperBaker::kScratchBudgetBytes);
    if (outBytes > budget) {
        return E_OUTOFMEMORY;
    }

    if (allowScaler) {
        bool ok = false;
        HRESULT hr = S_OK;
        winrt::com_ptr<IWICBitmapClipper> clipper;
        // Never wrap the frame in IWICBitmapClipper when decoding the full frame (overview):
        // passing the raw IWICBitmapFrameDecode directly to IWICBitmapScaler unlocks native
        // JPEG DCT 1/8 downscale via IWICBitmapSourceTransform.
        const bool needsClip = (regionL != 0 || regionT != 0 || regionW != imgW || regionH != imgH);
        IWICBitmapSource* scaleInput = frame;
        if (needsClip) {
            hr = wicFactory->CreateBitmapClipper(clipper.put());
            if (SUCCEEDED(hr)) {
                WICRect rc{ static_cast<INT>(regionL), static_cast<INT>(regionT), static_cast<INT>(regionW), static_cast<INT>(regionH) };
                hr = clipper->Initialize(frame, &rc);
                if (SUCCEEDED(hr)) {
                    scaleInput = clipper.get();
                }
            }
        }
        if (SUCCEEDED(hr)) {
            winrt::com_ptr<IWICBitmapScaler> scaler;
            hr = wicFactory->CreateBitmapScaler(scaler.put());
            if (SUCCEEDED(hr)) {
                // Fault injection models Initialize() failure after scaler creation.
                hr = g_forceWicScalerFailure.load(std::memory_order_acquire)
                    ? E_FAIL
                    : scaler->Initialize(scaleInput, targetW, targetH, interpMode);
            }
            if (SUCCEEDED(hr)) {
                winrt::com_ptr<IWICFormatConverter> converter;
                hr = wicFactory->CreateFormatConverter(converter.put());
                if (SUCCEEDED(hr)) {
                    hr = converter->Initialize(
                        scaler.get(),
                        GUID_WICPixelFormat32bppBGRA,
                        WICBitmapDitherTypeNone,
                        nullptr,
                        0.0f,
                        WICBitmapPaletteTypeCustom);
                }
                if (SUCCEEDED(hr)) {
                    outPixels.resize(static_cast<size_t>(outBytes));
                    const uint32_t stride = targetW * 4u;
                    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(outPixels.size()), outPixels.data());
                    if (SUCCEEDED(hr)) {
                        outW = targetW;
                        outH = targetH;
                        ok = true;
                    } else {
                        outPixels.clear();
                    }
                }
            }
        }
        if (ok) {
            return S_OK;
        }
    }

    // Block fallback: copy the source region at native resolution in bounded row bands.
    HRESULT hrBlock = copy_bgra_blocks(wicFactory, frame, regionL, regionT, regionW, regionH, outPixels, budget);
    if (FAILED(hrBlock)) {
        outPixels.clear();
        return hrBlock;
    }
    outW = regionW;
    outH = regionH;
    outUsedBlock = true;
    return S_OK;
}

HRESULT open_wic_frame(
    const std::wstring& filePath,
    winrt::com_ptr<IWICImagingFactory>& outFactory,
    winrt::com_ptr<IWICBitmapFrameDecode>& outFrame,
    uint32_t& outW,
    uint32_t& outH) {
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(outFactory.put()));
    if (FAILED(hr)) {
        hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(outFactory.put()));
    }
    if (FAILED(hr)) return hr;

    winrt::com_ptr<IWICBitmapDecoder> decoder;
    hr = outFactory->CreateDecoderFromFilename(
        filePath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.put());
    if (FAILED(hr)) return hr;
    hr = decoder->GetFrame(0, outFrame.put());
    if (FAILED(hr)) return hr;
    UINT w = 0, h = 0;
    hr = outFrame->GetSize(&w, &h);
    if (FAILED(hr) || w == 0 || h == 0) return FAILED(hr) ? hr : E_FAIL;
    outW = w;
    outH = h;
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
    float& outV1,
    const RECT* virtualScreenRect = nullptr) {
    const int monW = std::max<int>(1, static_cast<int>(monRect.right - monRect.left));
    const int monH = std::max<int>(1, static_cast<int>(monRect.bottom - monRect.top));

    if (pos == DWPOS_SPAN) {
        const bool useOverride = virtualScreenRect != nullptr &&
            (virtualScreenRect->right - virtualScreenRect->left) > 0 &&
            (virtualScreenRect->bottom - virtualScreenRect->top) > 0;
        const int virtX = useOverride ? static_cast<int>(virtualScreenRect->left) : GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtY = useOverride ? static_cast<int>(virtualScreenRect->top) : GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtW = useOverride
            ? static_cast<int>(virtualScreenRect->right - virtualScreenRect->left)
            : std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int virtH = useOverride
            ? static_cast<int>(virtualScreenRect->bottom - virtualScreenRect->top)
            : std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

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
    std::vector<DesktopWallpaperMonitorCandidate> candidates;
    entries.reserve(monCount);
    candidates.reserve(monCount);

    for (UINT i = 0; i < monCount; ++i) {
        LPWSTR monId = nullptr;
        if (SUCCEEDED(dw->GetMonitorDevicePathAt(i, &monId)) && monId) {
            RECT rc{};
            const bool rectOk = SUCCEEDED(dw->GetMonitorRECT(monId, &rc)) &&
                (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0;
            if (!rectOk) {
                // GA-09 MM-02: never substitute targetMonRect for a failed/empty GetMonitorRECT.
                CoTaskMemFree(monId);
                continue;
            }
            entries.push_back({ monId, rc });
            candidates.push_back({ rc, true });
        }
    }

    if (entries.empty()) {
        return false;
    }

    const int idx = WallpaperBaker::SelectWallpaperMonitorCandidate(candidates, targetMonRect);
    if (idx < 0 || idx >= static_cast<int>(entries.size())) {
        // GA-09 MM-02: never blindly fall back to idx = 0 when target monitor is unmatched.
        for (auto& e : entries) {
            if (e.id) CoTaskMemFree(e.id);
        }
        return false;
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

int WallpaperBaker::SelectWallpaperMonitorCandidate(
    const std::vector<DesktopWallpaperMonitorCandidate>& candidates,
    const RECT& targetMonRect) {
    std::vector<RECT> validRects;
    std::vector<int> originalIndices;
    validRects.reserve(candidates.size());
    originalIndices.reserve(candidates.size());
    for (size_t i = 0; i < candidates.size(); ++i) {
        const auto& c = candidates[i];
        if (!c.rectValid || (c.rc.right - c.rc.left) <= 0 || (c.rc.bottom - c.rc.top) <= 0) {
            continue;
        }
        validRects.push_back(c.rc);
        originalIndices.push_back(static_cast<int>(i));
    }
    if (validRects.empty()) {
        return -1;
    }
    const int matched = MatchMonitorIndexByRect(validRects, targetMonRect);
    if (matched < 0 || matched >= static_cast<int>(originalIndices.size())) {
        return -1;
    }
    return originalIndices[static_cast<size_t>(matched)];
}

uint64_t WallpaperBaker::ComputeStripCacheKeyHash(const StripCacheKey& key) noexcept {
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_update_pod(h, kStripCacheVersion);
    if (!key.wallpaperPath.empty()) {
        h = fnv1a_update_bytes(h, key.wallpaperPath.data(), key.wallpaperPath.size() * sizeof(wchar_t));
    }
    h = fnv1a_update_pod(h, key.fileSize);
    h = fnv1a_update_pod(h, key.lastWriteTime);
    const int32_t pos = static_cast<int32_t>(key.position);
    h = fnv1a_update_pod(h, pos);
    const uint32_t bg = static_cast<uint32_t>(key.bgColor);
    h = fnv1a_update_pod(h, bg);
    h = fnv1a_update_pod(h, key.monitorRect);
    const uint8_t hasVirt = key.hasVirtualScreenRect ? 1u : 0u;
    h = fnv1a_update_pod(h, hasVirt);
    if (key.hasVirtualScreenRect) {
        h = fnv1a_update_pod(h, key.virtualScreenRect);
    }
    const uint32_t edgeU32 = static_cast<uint32_t>(key.edge);
    h = fnv1a_update_pod(h, edgeU32);
    h = fnv1a_update_pod(h, key.taskbarWidthPx);
    h = fnv1a_update_pod(h, key.taskbarHeightPx);
    h = fnv1a_update_pod(h, key.blurMarginPx);
    const uint8_t lw = key.lightweight ? 1u : 0u;
    h = fnv1a_update_pod(h, lw);
    return h;
}

std::wstring WallpaperBaker::DefaultStripCacheDir() {
    {
        std::lock_guard<std::mutex> lock(g_stripCacheDirMutex);
        if (!g_stripCacheDirOverride.empty()) {
            return g_stripCacheDirOverride;
        }
    }
    wchar_t buf[1024]{};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    std::wstring base;
    if (len > 0u && len < std::size(buf)) {
        base.assign(buf, len);
    } else {
        len = GetTempPathW(static_cast<DWORD>(std::size(buf)), buf);
        if (len > 0u && len < std::size(buf)) {
            base.assign(buf, len);
        }
    }
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) {
        base.pop_back();
    }
    if (base.empty()) {
        return {};
    }
    return base + L"\\Roundly\\cache";
}

void WallpaperBaker::SetStripCacheDirForTests(const std::wstring& dir) {
    std::lock_guard<std::mutex> lock(g_stripCacheDirMutex);
    g_stripCacheDirOverride = dir;
}

std::wstring WallpaperBaker::StripCachePathForKey(const StripCacheKey& key, const std::wstring& cacheDir) {
    std::wstring dir = cacheDir.empty() ? DefaultStripCacheDir() : cacheDir;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }
    if (dir.empty()) {
        return {};
    }
    const uint64_t hash = ComputeStripCacheKeyHash(key);
    wchar_t fileName[64]{};
    std::swprintf(
        fileName,
        std::size(fileName),
        L"strip_cache_v1_%016llX.bin",
        static_cast<unsigned long long>(hash));
    return dir + L"\\" + fileName;
}

bool WallpaperBaker::LoadStripCacheFile(
    const std::wstring& cacheFilePath,
    const StripCacheKey& expectedKey,
    CpuBakedBackdrop& outCpu) {
    outCpu = {};
    if (cacheFilePath.empty() || expectedKey.wallpaperPath.empty()) {
        return false;
    }

    HANDLE hFile = CreateFileW(
        cacheFilePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }
    struct FileCloser {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~FileCloser() {
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
    } closer{ hFile };

    LARGE_INTEGER fileSizeLi{};
    if (!GetFileSizeEx(hFile, &fileSizeLi) || fileSizeLi.QuadPart <= 0) {
        return false;
    }
    const uint64_t fileBytes = static_cast<uint64_t>(fileSizeLi.QuadPart);
    if (fileBytes < sizeof(StripCacheFileHeader) + sizeof(StripCachePayloadMeta) ||
        fileBytes > kStripCacheMaxFileBytes) {
        return false;
    }

    StripCacheFileHeader hdr{};
    if (!read_file_all(hFile, &hdr, sizeof(hdr))) {
        return false;
    }
    if (hdr.magic != kStripCacheMagic || hdr.version != kStripCacheVersion) {
        return false;
    }
    const uint64_t expectedHash = ComputeStripCacheKeyHash(expectedKey);
    if (hdr.keyHash != expectedHash) {
        return false;
    }
    if (hdr.payloadBytes != fileBytes - sizeof(hdr) || hdr.payloadBytes < sizeof(StripCachePayloadMeta)) {
        return false;
    }

    StripCachePayloadMeta meta{};
    if (!read_file_all(hFile, &meta, sizeof(meta))) {
        return false;
    }
    if (meta.pathChars > 32768u) {
        return false;
    }
    const size_t pathBytes = static_cast<size_t>(meta.pathChars) * sizeof(wchar_t);
    if (hdr.payloadBytes - sizeof(meta) < pathBytes) {
        return false;
    }
    std::wstring storedPath(meta.pathChars, L'\0');
    if (pathBytes > 0u && !read_file_all(hFile, storedPath.data(), pathBytes)) {
        return false;
    }

    StripCacheKey storedKey{};
    storedKey.wallpaperPath = std::move(storedPath);
    storedKey.fileSize = meta.fileSize;
    storedKey.lastWriteTime = meta.lastWriteTime;
    storedKey.position = static_cast<DESKTOP_WALLPAPER_POSITION>(meta.position);
    storedKey.bgColor = static_cast<COLORREF>(meta.bgColor);
    storedKey.monitorRect = RECT{ meta.monLeft, meta.monTop, meta.monRight, meta.monBottom };
    storedKey.virtualScreenRect = RECT{ meta.virtLeft, meta.virtTop, meta.virtRight, meta.virtBottom };
    storedKey.hasVirtualScreenRect = (meta.hasVirtualScreenRect != 0u);
    storedKey.edge = static_cast<TaskbarEdge>(meta.edge);
    storedKey.taskbarWidthPx = meta.taskbarWidthPx;
    storedKey.taskbarHeightPx = meta.taskbarHeightPx;
    storedKey.blurMarginPx = meta.blurMarginPx;
    storedKey.lightweight = (meta.lightweight != 0u);
    if (storedKey != expectedKey) {
        return false;
    }

    const auto checkPixelCount = [](uint32_t w, uint32_t h, uint32_t count) noexcept -> bool {
        if (count == 0u) return w == 0u && h == 0u;
        if (w == 0u || h == 0u) return false;
        const uint64_t prod = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
        return prod == static_cast<uint64_t>(count);
    };

    if (!checkPixelCount(meta.micaWidth, meta.micaHeight, meta.micaCount) || meta.micaCount == 0u) {
        return false;
    }
    if (!storedKey.lightweight) {
        if (!checkPixelCount(meta.texWidth, meta.texHeight, meta.sharpCount) || meta.sharpCount == 0u) {
            return false;
        }
        const uint64_t sharpBytes = static_cast<uint64_t>(meta.sharpCount) * 4ULL;
        if (FAILED(ValidateStripBudget(sharpBytes))) {
            return false;
        }
        if (!checkPixelCount(meta.bw0, meta.bh0, meta.mip0Count) || meta.mip0Count == 0u ||
            !checkPixelCount(meta.bw1, meta.bh1, meta.mip1Count) || meta.mip1Count == 0u ||
            !checkPixelCount(meta.bw2, meta.bh2, meta.mip2Count) || meta.mip2Count == 0u ||
            !checkPixelCount(meta.bw3, meta.bh3, meta.mip3Count) || meta.mip3Count == 0u ||
            !checkPixelCount(meta.bw4, meta.bh4, meta.mip4Count)) {
            return false;
        }
        if (std::max(meta.bw0, meta.bh0) >= 16u && meta.mip4Count == 0u) {
            return false;
        }
    } else {
        if (meta.sharpCount != 0u || meta.mip0Count != 0u || meta.mip1Count != 0u ||
            meta.mip2Count != 0u || meta.mip3Count != 0u || meta.mip4Count != 0u) {
            return false;
        }
    }

    const uint64_t totalU32 =
        static_cast<uint64_t>(meta.sharpCount) +
        static_cast<uint64_t>(meta.mip0Count) +
        static_cast<uint64_t>(meta.mip1Count) +
        static_cast<uint64_t>(meta.mip2Count) +
        static_cast<uint64_t>(meta.mip3Count) +
        static_cast<uint64_t>(meta.mip4Count) +
        static_cast<uint64_t>(meta.micaCount);
    const uint64_t pixelBytesNeeded = totalU32 * 4ULL;
    if (hdr.payloadBytes - sizeof(meta) - pathBytes != pixelBytesNeeded) {
        return false;
    }

    uint64_t actualChecksum = 14695981039346656037ULL;
    actualChecksum = fnv1a_update_bytes(actualChecksum, &meta, sizeof(meta));
    if (pathBytes > 0u) {
        actualChecksum = fnv1a_update_bytes(actualChecksum, storedKey.wallpaperPath.data(), pathBytes);
    }

    CpuBakedBackdrop cpu{};
    auto readPixels = [&](std::vector<uint32_t>& dst, uint32_t count) -> bool {
        if (count == 0u) {
            dst.clear();
            return true;
        }
        dst.resize(count);
        const size_t bytes = static_cast<size_t>(count) * 4u;
        if (!read_file_all(hFile, dst.data(), bytes)) {
            return false;
        }
        actualChecksum = fnv1a_update_bytes(actualChecksum, dst.data(), bytes);
        return true;
    };

    if (!readPixels(cpu.sharpPixels, meta.sharpCount) ||
        !readPixels(cpu.mip0, meta.mip0Count) ||
        !readPixels(cpu.mip1, meta.mip1Count) ||
        !readPixels(cpu.mip2, meta.mip2Count) ||
        !readPixels(cpu.mip3, meta.mip3Count) ||
        !readPixels(cpu.mip4, meta.mip4Count) ||
        !readPixels(cpu.micaPixels, meta.micaCount)) {
        return false;
    }

    if (actualChecksum != hdr.payloadChecksum) {
        return false;
    }

    cpu.valid = true;
    cpu.isTiled = false;
    cpu.isSyntheticFallback = false;
    cpu.isSolidFallback = false;
    cpu.isPreCroppedStrip = true;
    cpu.lightweight = storedKey.lightweight;
    cpu.position = storedKey.position;
    cpu.backgroundColor = storedKey.bgColor;
    cpu.wallpaperPath = storedKey.wallpaperPath;
    cpu.monitorRect = storedKey.monitorRect;
    cpu.monitorU0 = meta.monitorU0;
    cpu.monitorV0 = meta.monitorV0;
    cpu.monitorU1 = meta.monitorU1;
    cpu.monitorV1 = meta.monitorV1;
    cpu.stripRectInMonitor = RECT{ meta.stripLeft, meta.stripTop, meta.stripRight, meta.stripBottom };
    cpu.stripUvInTexture = meta.stripUvInTexture;
    cpu.monitorBackdropUv = meta.monitorBackdropUv;
    cpu.monitorKey = meta.monitorKey;
    cpu.texWidth = meta.texWidth;
    cpu.texHeight = meta.texHeight;
    cpu.bw0 = meta.bw0; cpu.bh0 = meta.bh0;
    cpu.bw1 = meta.bw1; cpu.bh1 = meta.bh1;
    cpu.bw2 = meta.bw2; cpu.bh2 = meta.bh2;
    cpu.bw3 = meta.bw3; cpu.bh3 = meta.bh3;
    cpu.bw4 = meta.bw4; cpu.bh4 = meta.bh4;
    cpu.micaWidth = meta.micaWidth;
    cpu.micaHeight = meta.micaHeight;
    cpu.analysis = meta.analysis;
    cpu.signature = WallpaperSignature{
        storedKey.wallpaperPath,
        storedKey.fileSize,
        storedKey.lastWriteTime,
        storedKey.position,
        storedKey.bgColor
    };

    cpu.timings.usedRoiDecode = (meta.usedRoiDecode != 0u);
    cpu.timings.usedOverview = (meta.usedOverview != 0u);
    cpu.timings.usedBlockFallback = false;
    cpu.timings.usedDiskCache = true;
    cpu.timings.stripVramBytes = cpu.lightweight ? 0ULL : static_cast<uint64_t>(cpu.texWidth) * cpu.texHeight * 4ULL;
    cpu.timings.blurredVramBytes = cpu.lightweight ? 0ULL : ComputeBlurredPyramidBytes(cpu.texWidth, cpu.texHeight);
    cpu.timings.micaVramBytes = static_cast<uint64_t>(cpu.micaWidth) * cpu.micaHeight * 4ULL;
    cpu.timings.stripBudgetLimited = (meta.stripBudgetLimited != 0u);
    cpu.timings.stripResolutionReduced = (meta.stripResolutionReduced != 0u);
    cpu.timings.stripTexelScale = meta.stripTexelScale;
    cpu.timings.scratchBytes = pixelBytesNeeded;
    cpu.timings.peakScratchBytes = pixelBytesNeeded;

    outCpu = std::move(cpu);
    return true;
}

bool WallpaperBaker::SaveStripCacheFile(
    const std::wstring& cacheFilePath,
    const StripCacheKey& key,
    const CpuBakedBackdrop& cpu) {
    if (cacheFilePath.empty() || !cpu.valid || key.wallpaperPath.empty() ||
        cpu.isSyntheticFallback || cpu.isSolidFallback || cpu.micaPixels.empty()) {
        return false;
    }
    if (key.wallpaperPath.size() > 32768u) {
        return false;
    }
    if (!cpu.lightweight && (cpu.sharpPixels.empty() || cpu.mip0.empty() ||
                             cpu.mip1.empty() || cpu.mip2.empty() || cpu.mip3.empty())) {
        return false;
    }

    const size_t sep = cacheFilePath.find_last_of(L"\\/");
    std::wstring cacheDir;
    if (sep != std::wstring::npos && sep > 0u) {
        cacheDir = cacheFilePath.substr(0u, sep);
        if (!ensure_directory_recursive(cacheDir)) {
            return false;
        }
    }

    StripCachePayloadMeta meta{};
    std::memset(&meta, 0, sizeof(meta));
    meta.fileSize = key.fileSize;
    meta.lastWriteTime = key.lastWriteTime;
    meta.position = static_cast<int32_t>(key.position);
    meta.bgColor = static_cast<uint32_t>(key.bgColor);
    meta.monLeft = key.monitorRect.left;
    meta.monTop = key.monitorRect.top;
    meta.monRight = key.monitorRect.right;
    meta.monBottom = key.monitorRect.bottom;
    meta.virtLeft = key.virtualScreenRect.left;
    meta.virtTop = key.virtualScreenRect.top;
    meta.virtRight = key.virtualScreenRect.right;
    meta.virtBottom = key.virtualScreenRect.bottom;
    meta.hasVirtualScreenRect = key.hasVirtualScreenRect ? 1u : 0u;
    meta.edge = static_cast<uint32_t>(key.edge);
    meta.taskbarWidthPx = key.taskbarWidthPx;
    meta.taskbarHeightPx = key.taskbarHeightPx;
    meta.blurMarginPx = key.blurMarginPx;
    meta.lightweight = key.lightweight ? 1u : 0u;
    meta.pathChars = static_cast<uint32_t>(key.wallpaperPath.size());

    meta.monitorU0 = cpu.monitorU0;
    meta.monitorV0 = cpu.monitorV0;
    meta.monitorU1 = cpu.monitorU1;
    meta.monitorV1 = cpu.monitorV1;
    meta.stripLeft = cpu.stripRectInMonitor.left;
    meta.stripTop = cpu.stripRectInMonitor.top;
    meta.stripRight = cpu.stripRectInMonitor.right;
    meta.stripBottom = cpu.stripRectInMonitor.bottom;
    meta.stripUvInTexture = cpu.stripUvInTexture;
    meta.monitorBackdropUv = cpu.monitorBackdropUv;
    meta.monitorKey = cpu.monitorKey;
    meta.texWidth = cpu.lightweight ? 0u : cpu.texWidth;
    meta.texHeight = cpu.lightweight ? 0u : cpu.texHeight;
    meta.bw0 = cpu.lightweight ? 0u : cpu.bw0; meta.bh0 = cpu.lightweight ? 0u : cpu.bh0;
    meta.bw1 = cpu.lightweight ? 0u : cpu.bw1; meta.bh1 = cpu.lightweight ? 0u : cpu.bh1;
    meta.bw2 = cpu.lightweight ? 0u : cpu.bw2; meta.bh2 = cpu.lightweight ? 0u : cpu.bh2;
    meta.bw3 = cpu.lightweight ? 0u : cpu.bw3; meta.bh3 = cpu.lightweight ? 0u : cpu.bh3;
    meta.bw4 = cpu.lightweight ? 0u : cpu.bw4; meta.bh4 = cpu.lightweight ? 0u : cpu.bh4;
    meta.micaWidth = cpu.micaWidth;
    meta.micaHeight = cpu.micaHeight;
    meta.sharpCount = cpu.lightweight ? 0u : static_cast<uint32_t>(cpu.sharpPixels.size());
    meta.mip0Count = cpu.lightweight ? 0u : static_cast<uint32_t>(cpu.mip0.size());
    meta.mip1Count = cpu.lightweight ? 0u : static_cast<uint32_t>(cpu.mip1.size());
    meta.mip2Count = cpu.lightweight ? 0u : static_cast<uint32_t>(cpu.mip2.size());
    meta.mip3Count = cpu.lightweight ? 0u : static_cast<uint32_t>(cpu.mip3.size());
    meta.mip4Count = cpu.lightweight ? 0u : static_cast<uint32_t>(cpu.mip4.size());
    meta.micaCount = static_cast<uint32_t>(cpu.micaPixels.size());
    meta.stripBudgetLimited = cpu.timings.stripBudgetLimited ? 1u : 0u;
    meta.stripResolutionReduced = cpu.timings.stripResolutionReduced ? 1u : 0u;
    meta.stripTexelScale = cpu.timings.stripTexelScale;
    meta.usedRoiDecode = cpu.timings.usedRoiDecode ? 1u : 0u;
    meta.usedOverview = cpu.timings.usedOverview ? 1u : 0u;
    meta.analysis = cpu.analysis;

    const size_t pathBytes = key.wallpaperPath.size() * sizeof(wchar_t);
    const uint64_t pixelBytes =
        (static_cast<uint64_t>(meta.sharpCount) +
         static_cast<uint64_t>(meta.mip0Count) +
         static_cast<uint64_t>(meta.mip1Count) +
         static_cast<uint64_t>(meta.mip2Count) +
         static_cast<uint64_t>(meta.mip3Count) +
         static_cast<uint64_t>(meta.mip4Count) +
         static_cast<uint64_t>(meta.micaCount)) * 4ULL;
    const uint64_t payloadBytes = static_cast<uint64_t>(sizeof(meta)) + pathBytes + pixelBytes;
    if (sizeof(StripCacheFileHeader) + payloadBytes > kStripCacheMaxFileBytes) {
        return false;
    }

    uint64_t checksum = 14695981039346656037ULL;
    checksum = fnv1a_update_bytes(checksum, &meta, sizeof(meta));
    if (pathBytes > 0u) {
        checksum = fnv1a_update_bytes(checksum, key.wallpaperPath.data(), pathBytes);
    }
    const auto hashVec = [&](const std::vector<uint32_t>& v, uint32_t count) {
        if (count > 0u) {
            checksum = fnv1a_update_bytes(checksum, v.data(), static_cast<size_t>(count) * 4u);
        }
    };
    hashVec(cpu.sharpPixels, meta.sharpCount);
    hashVec(cpu.mip0, meta.mip0Count);
    hashVec(cpu.mip1, meta.mip1Count);
    hashVec(cpu.mip2, meta.mip2Count);
    hashVec(cpu.mip3, meta.mip3Count);
    hashVec(cpu.mip4, meta.mip4Count);
    hashVec(cpu.micaPixels, meta.micaCount);

    StripCacheFileHeader hdr{};
    hdr.magic = kStripCacheMagic;
    hdr.version = kStripCacheVersion;
    hdr.keyHash = ComputeStripCacheKeyHash(key);
    hdr.payloadBytes = payloadBytes;
    hdr.payloadChecksum = checksum;

    wchar_t tmpSuffix[64]{};
    std::swprintf(
        tmpSuffix,
        std::size(tmpSuffix),
        L".tmp.%lu.%lu",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long>(GetCurrentThreadId()));
    const std::wstring tmpPath = cacheFilePath + tmpSuffix;

    HANDLE hFile = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    bool ok = write_file_all(hFile, &hdr, sizeof(hdr)) &&
              write_file_all(hFile, &meta, sizeof(meta)) &&
              (pathBytes == 0u || write_file_all(hFile, key.wallpaperPath.data(), pathBytes));
    const auto writeVec = [&](const std::vector<uint32_t>& v, uint32_t count) {
        if (ok && count > 0u) {
            ok = write_file_all(hFile, v.data(), static_cast<size_t>(count) * 4u);
        }
    };
    writeVec(cpu.sharpPixels, meta.sharpCount);
    writeVec(cpu.mip0, meta.mip0Count);
    writeVec(cpu.mip1, meta.mip1Count);
    writeVec(cpu.mip2, meta.mip2Count);
    writeVec(cpu.mip3, meta.mip3Count);
    writeVec(cpu.mip4, meta.mip4Count);
    writeVec(cpu.micaPixels, meta.micaCount);

    CloseHandle(hFile);
    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), cacheFilePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!cacheDir.empty()) {
        prune_old_strip_cache_files(cacheDir, cacheFilePath);
    }
    return true;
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
    const bool vertical = (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right);

    StripCropPlan plan{};
    plan.requestedBlurMarginPx = blurMarginPx;

    uint32_t stripW = 0;
    uint32_t stripH = 0;
    RECT stripRect{};
    UvRect taskbarUv{};
    const auto buildGeometry = [&](uint32_t marginPx) {
        if (vertical) {
            const uint32_t tbW = std::clamp(taskbarWidthPx > 0 ? taskbarWidthPx : 48u, 1u, monW);
            const uint64_t candidateW = static_cast<uint64_t>(tbW) + static_cast<uint64_t>(marginPx);
            stripW = static_cast<uint32_t>(std::min<uint64_t>(monW, candidateW));
            stripH = monH;
            if (edge == TaskbarEdge::Left) {
                stripRect = RECT{ 0, 0, static_cast<LONG>(stripW), static_cast<LONG>(stripH) };
                taskbarUv = UvRect{ 0.0f, 0.0f, static_cast<float>(tbW) / static_cast<float>(stripW), 1.0f };
            } else {
                stripRect = RECT{ static_cast<LONG>(monW - stripW), 0, static_cast<LONG>(monW), static_cast<LONG>(stripH) };
                taskbarUv = UvRect{ static_cast<float>(stripW - tbW) / static_cast<float>(stripW), 0.0f, 1.0f, 1.0f };
            }
        } else {
            const uint32_t tbH = std::clamp(taskbarHeightPx > 0 ? taskbarHeightPx : 48u, 1u, monH);
            const uint64_t candidateH = static_cast<uint64_t>(tbH) + static_cast<uint64_t>(marginPx);
            stripW = monW;
            stripH = static_cast<uint32_t>(std::min<uint64_t>(monH, candidateH));
            if (edge == TaskbarEdge::Top) {
                stripRect = RECT{ 0, 0, static_cast<LONG>(stripW), static_cast<LONG>(stripH) };
                taskbarUv = UvRect{ 0.0f, 0.0f, 1.0f, static_cast<float>(tbH) / static_cast<float>(stripH) };
            } else {
                stripRect = RECT{ 0, static_cast<LONG>(monH - stripH), static_cast<LONG>(stripW), static_cast<LONG>(monH) };
                taskbarUv = UvRect{ 0.0f, static_cast<float>(stripH - tbH) / static_cast<float>(stripH), 1.0f, 1.0f };
            }
        }
    };
    const auto bytesFor = [](uint32_t w, uint32_t h) -> uint64_t {
        return static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4ULL;
    };
    const auto finishPlan = [&](uint32_t texW, uint32_t texH, uint32_t effectiveMargin, float texelScale, bool reduced) {
        plan.stripRectInMonitor = stripRect;
        plan.stripWidthPx = stripW;
        plan.stripHeightPx = stripH;
        plan.texWidth = texW;
        plan.texHeight = texH;
        plan.vramBytes = bytesFor(texW, texH);
        plan.taskbarUvInStrip = taskbarUv;
        plan.effectiveBlurMarginPx = effectiveMargin;
        plan.texelScale = texelScale;
        plan.resolutionReduced = reduced;
    };

    buildGeometry(blurMarginPx);
    const uint64_t nominalBytes = bytesFor(stripW, stripH);
    if (nominalBytes <= kStripBudgetBytes) {
        finishPlan(stripW, stripH, blurMarginPx, 1.0f, false);
        return plan;
    }

    plan.budgetLimited = true;

    // Step 1: reduce the blur/UV margin (never below kMinStripBlurMarginPx) while keeping 1:1 texels.
    const uint32_t minMargin = std::min(blurMarginPx, kMinStripBlurMarginPx);
    const uint32_t tb = vertical
        ? std::clamp(taskbarWidthPx > 0 ? taskbarWidthPx : 48u, 1u, monW)
        : std::clamp(taskbarHeightPx > 0 ? taskbarHeightPx : 48u, 1u, monH);
    const uint64_t maxMainExtent = kStripBudgetBytes /
        (4ULL * static_cast<uint64_t>(std::max<uint32_t>(1u, vertical ? monH : monW)));
    uint32_t marginCandidate = blurMarginPx;
    if (maxMainExtent > static_cast<uint64_t>(tb)) {
        const uint32_t maxExtent = static_cast<uint32_t>(std::min<uint64_t>(
            maxMainExtent, static_cast<uint64_t>(vertical ? monW : monH)));
        if (maxExtent > tb && maxExtent < static_cast<uint64_t>(tb) + blurMarginPx) {
            marginCandidate = maxExtent - tb;
        }
    }
    if (marginCandidate >= minMargin && marginCandidate < blurMarginPx) {
        buildGeometry(marginCandidate);
        if (bytesFor(stripW, stripH) <= kStripBudgetBytes) {
            finishPlan(stripW, stripH, marginCandidate, 1.0f, false);
            return plan;
        }
    }

    // Step 2: use the minimum acceptable margin and, if still over budget, uniformly reduce resolution
    // with UV/LOD recalculated from the same physical strip rectangle.
    buildGeometry(minMargin);
    if (bytesFor(stripW, stripH) <= kStripBudgetBytes) {
        finishPlan(stripW, stripH, minMargin, 1.0f, false);
        return plan;
    }

    const uint64_t physicalBytes = bytesFor(stripW, stripH);
    const double scale = std::sqrt(
        static_cast<double>(kStripBudgetBytes) / static_cast<double>(std::max<uint64_t>(1ULL, physicalBytes)));
    // Keep the rounded height and derive the width from the physical aspect; step down only if
    // the integer product still exceeds the byte budget.
    uint32_t texH = static_cast<uint32_t>(std::clamp<double>(
        static_cast<double>(std::llround(static_cast<double>(stripH) * scale)), 1.0,
        static_cast<double>(kMaxStripTextureDim)));
    uint32_t texW = static_cast<uint32_t>(std::clamp<double>(
        std::floor(static_cast<double>(stripW) * static_cast<double>(texH) / static_cast<double>(stripH)),
        1.0, static_cast<double>(kMaxStripTextureDim)));
    while (bytesFor(texW, texH) > kStripBudgetBytes && (texW > 1u || texH > 1u)) {
        if (texW >= texH) {
            if (texW > 1u) {
                --texW;
            } else if (texH > 1u) {
                --texH;
            }
        } else if (texH > 1u) {
            --texH;
            texW = static_cast<uint32_t>(std::clamp<double>(
                std::floor(static_cast<double>(stripW) * static_cast<double>(texH) / static_cast<double>(stripH)),
                1.0, static_cast<double>(kMaxStripTextureDim)));
        } else if (texW > 1u) {
            --texW;
        } else {
            break;
        }
    }
    const float texelScale = std::min(
        static_cast<float>(texW) / static_cast<float>(stripW),
        static_cast<float>(texH) / static_cast<float>(stripH));
    finishPlan(texW, texH, minMargin, texelScale, texW != stripW || texH != stripH);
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
    const uint64_t previewBytes = static_cast<uint64_t>(plan.texWidth) * static_cast<uint64_t>(plan.texHeight) * 4ULL;
    if (previewBytes > WallpaperBaker::kStripBudgetBytes) {
        plan.budgetLimited = true;
        const double shrink = std::sqrt(
            static_cast<double>(WallpaperBaker::kStripBudgetBytes) / static_cast<double>(previewBytes));
        uint32_t tw = std::max<uint32_t>(1u, static_cast<uint32_t>(std::floor(static_cast<double>(plan.texWidth) * shrink)));
        uint32_t th = std::max<uint32_t>(1u, static_cast<uint32_t>(std::floor(static_cast<double>(plan.texHeight) * shrink)));
        while (static_cast<uint64_t>(tw) * static_cast<uint64_t>(th) * 4ULL > WallpaperBaker::kStripBudgetBytes &&
               (tw > 1u || th > 1u)) {
            if (tw >= th && tw > 1u) {
                --tw;
            } else if (th > 1u) {
                --th;
            } else {
                break;
            }
        }
        plan.resolutionReduced = (tw != plan.texWidth || th != plan.texHeight);
        plan.texWidth = tw;
        plan.texHeight = th;
    }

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

roundly::BgraImageView make_strip_taskbar_view(
    const UvRect& taskbarUv,
    uint32_t texWidth,
    uint32_t texHeight,
    const std::vector<uint32_t>& stripPixels) noexcept {
    roundly::BgraImageView outView{};
    if (stripPixels.empty() || texWidth == 0 || texHeight == 0) {
        return outView;
    }
    const auto clampU = [](float v) noexcept { return std::clamp(v, 0.0f, 1.0f); };
    const uint32_t x0 = std::min<uint32_t>(
        texWidth - 1u,
        static_cast<uint32_t>(std::lround(static_cast<double>(clampU(taskbarUv.u0)) * static_cast<double>(texWidth))));
    const uint32_t y0 = std::min<uint32_t>(
        texHeight - 1u,
        static_cast<uint32_t>(std::lround(static_cast<double>(clampU(taskbarUv.v0)) * static_cast<double>(texHeight))));
    const uint32_t x1 = std::clamp<uint32_t>(
        static_cast<uint32_t>(std::lround(static_cast<double>(clampU(taskbarUv.u1)) * static_cast<double>(texWidth))),
        x0 + 1u,
        texWidth);
    const uint32_t y1 = std::clamp<uint32_t>(
        static_cast<uint32_t>(std::lround(static_cast<double>(clampU(taskbarUv.v1)) * static_cast<double>(texHeight))),
        y0 + 1u,
        texHeight);
    outView.pixels = reinterpret_cast<const uint8_t*>(
        stripPixels.data() + static_cast<size_t>(y0) * texWidth + x0);
    outView.width = x1 - x0;
    outView.height = y1 - y0;
    outView.strideBytes = texWidth * 4u;
    return outView;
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
        outCpu.bw3, outCpu.bh3, outCpu.mip3,
        outCpu.bw4, outCpu.bh4, outCpu.mip4);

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
    uint32_t width = std::clamp(stripW, 64u, 4096u);
    uint32_t height = std::clamp(stripH, 64u, 4096u);
    clamp_dimensions_to_strip_budget(width, height);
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
    outCpu.bw4 = data->bw4; outCpu.bh4 = data->bh4; outCpu.mip4 = data->mip4;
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
    const std::atomic<bool>* cancelFlag,
    bool lightweight,
    uint32_t artificialDelayMs,
    const RECT* virtualScreenRect) {
    outCpu = {};
    if (filePath.empty()) {
        return E_INVALIDARG;
    }
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }
    if (artificialDelayMs > 0 && !sleep_interruptible_ms(artificialDelayMs, cancelFlag)) {
        return E_ABORT;
    }

    const double tTotalStart = qpc_now_ms();
    const int monW = std::max<int>(1, static_cast<int>(monRect.right - monRect.left));
    const int monH = std::max<int>(1, static_cast<int>(monRect.bottom - monRect.top));

    RECT effectiveVirtRect{};
    const RECT* effectiveVirtPtr = nullptr;
    if (pos == DWPOS_SPAN) {
        if (virtualScreenRect &&
            (virtualScreenRect->right - virtualScreenRect->left) > 0 &&
            (virtualScreenRect->bottom - virtualScreenRect->top) > 0) {
            effectiveVirtRect = *virtualScreenRect;
        } else {
            const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
            const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
            const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
            effectiveVirtRect = RECT{ vx, vy, vx + vw, vy + vh };
        }
        effectiveVirtPtr = &effectiveVirtRect;
    }

    const WallpaperSignature fileSig = QueryFileSignature(filePath, pos, bgColor);
    const bool allowDiskCache =
        !g_forceWicScalerFailure.load(std::memory_order_acquire) &&
        artificialDelayMs == 0u &&
        fileSig.fileSize > 0u &&
        fileSig.lastWriteTime > 0u;
    StripCacheKey cacheKey{};
    std::wstring cacheFilePath;
    if (allowDiskCache) {
        cacheKey.wallpaperPath = filePath;
        cacheKey.fileSize = fileSig.fileSize;
        cacheKey.lastWriteTime = fileSig.lastWriteTime;
        cacheKey.position = pos;
        cacheKey.bgColor = bgColor;
        cacheKey.monitorRect = monRect;
        cacheKey.virtualScreenRect = effectiveVirtRect;
        cacheKey.hasVirtualScreenRect = (effectiveVirtPtr != nullptr);
        cacheKey.edge = edge;
        cacheKey.taskbarWidthPx = taskbarWidthPx;
        cacheKey.taskbarHeightPx = taskbarHeightPx;
        cacheKey.blurMarginPx = blurMarginPx;
        cacheKey.lightweight = lightweight;
        cacheFilePath = StripCachePathForKey(cacheKey);
        if (!cacheFilePath.empty() && LoadStripCacheFile(cacheFilePath, cacheKey, outCpu)) {
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                outCpu = {};
                return E_ABORT;
            }
            outCpu.timings.decodeMs = qpc_now_ms() - tTotalStart;
            return S_OK;
        }
    }

    ScopedComInit comInit;
    if (!comInit.ok()) {
        return comInit.hr;
    }

    const StripCropPlan plan = ComputeStripCropPlan(monRect, edge, taskbarWidthPx, taskbarHeightPx, blurMarginPx);
    if (!lightweight) {
        // Hard strip budget is enforced before any WIC decode or strip allocation.
        if (plan.texWidth == 0 || plan.texHeight == 0 ||
            FAILED(ValidateStripBudget(plan.vramBytes))) {
            return E_OUTOFMEMORY;
        }
    }
    uint32_t micaW = 0, micaH = 0;
    compute_mica_dimensions(static_cast<uint32_t>(monW), static_cast<uint32_t>(monH), micaW, micaH);

    const uint32_t bgBgra =
        (0xFFu << 24) |
        (static_cast<uint32_t>(GetRValue(bgColor)) << 16) |
        (static_cast<uint32_t>(GetGValue(bgColor)) << 8) |
        static_cast<uint32_t>(GetBValue(bgColor));
    float bgRLin = 0.0f, bgGLin = 0.0f, bgBLin = 0.0f;
    srgb_to_linear_rgb(bgBgra, bgRLin, bgGLin, bgBLin);

    winrt::com_ptr<IWICImagingFactory> wicFactory;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    uint32_t origImgW = 0, origImgH = 0;
    double tDecodeStart = qpc_now_ms();
    HRESULT hr = open_wic_frame(filePath, wicFactory, frame, origImgW, origImgH);
    if (FAILED(hr) || origImgW == 0 || origImgH == 0) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    double decodeMsAccum = qpc_now_ms() - tDecodeStart;
    double resizeMsAccum = 0.0;

    float monU0 = 0.0f, monV0 = 0.0f, monU1 = 1.0f, monV1 = 1.0f;
    compute_monitor_uv_for_position(pos, origImgW, origImgH, monRect, monU0, monV0, monU1, monV1, effectiveVirtPtr);

    const float uSpan = monU1 - monU0;
    const float vSpan = monV1 - monV0;
    const float invMonW = 1.0f / static_cast<float>(monW);
    const float invMonH = 1.0f / static_cast<float>(monH);
    const float stripPhysW = static_cast<float>(std::max<LONG>(
        1, plan.stripRectInMonitor.right - plan.stripRectInMonitor.left));
    const float stripPhysH = static_cast<float>(std::max<LONG>(
        1, plan.stripRectInMonitor.bottom - plan.stripRectInMonitor.top));
    const float texToMonX = stripPhysW / static_cast<float>(std::max<uint32_t>(1u, plan.texWidth));
    const float texToMonY = stripPhysH / static_cast<float>(std::max<uint32_t>(1u, plan.texHeight));
    const bool isTile = (pos == DWPOS_TILE);

    // Overview dimensions for Mica / adaptive palette (max side 512).
    uint32_t ovTargetW = origImgW;
    uint32_t ovTargetH = origImgH;
    constexpr uint32_t kOverviewMaxDim = 512u;
    if (origImgW > kOverviewMaxDim || origImgH > kOverviewMaxDim) {
        const double sc = std::min(
            static_cast<double>(kOverviewMaxDim) / static_cast<double>(origImgW),
            static_cast<double>(kOverviewMaxDim) / static_cast<double>(origImgH));
        ovTargetW = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<double>(origImgW) * sc)));
        ovTargetH = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<double>(origImgH) * sc)));
    }

    // Decide ROI path for large images (bounded scratch): decode only strip region + margin.
    bool useRoi = false;
    uint32_t roiL = 0, roiT = 0, roiW = 0, roiH = 0, roiOutW = 0, roiOutH = 0;
    const uint64_t fullImageBytes = static_cast<uint64_t>(origImgW) * static_cast<uint64_t>(origImgH) * 4ULL;
    const bool largeImage = fullImageBytes > 16ULL * 1024ULL * 1024ULL;
    if (!lightweight && largeImage && !isTile && pos != DWPOS_SPAN) {
        const float nx0 = static_cast<float>(plan.stripRectInMonitor.left) * invMonW;
        const float ny0 = static_cast<float>(plan.stripRectInMonitor.top) * invMonH;
        const float nx1 = static_cast<float>(plan.stripRectInMonitor.right) * invMonW;
        const float ny1 = static_cast<float>(plan.stripRectInMonitor.bottom) * invMonH;
        const float u0m = monU0 + uSpan * nx0;
        const float u1m = monU0 + uSpan * nx1;
        const float v0m = monV0 + vSpan * ny0;
        const float v1m = monV0 + vSpan * ny1;
        if (u0m >= 0.0f && u1m <= 1.0f && v0m >= 0.0f && v1m <= 1.0f && u1m > u0m && v1m > v0m) {
            const double exactL = static_cast<double>(u0m) * static_cast<double>(origImgW);
            const double exactR = static_cast<double>(u1m) * static_cast<double>(origImgW);
            const double exactT = static_cast<double>(v0m) * static_cast<double>(origImgH);
            const double exactB = static_cast<double>(v1m) * static_cast<double>(origImgH);
            constexpr double kRoiMarginSrcPx = 4.0;
            const uint32_t l = static_cast<uint32_t>(std::clamp(
                static_cast<double>(std::floor(exactL) - kRoiMarginSrcPx), 0.0, static_cast<double>(origImgW)));
            const uint32_t t = static_cast<uint32_t>(std::clamp(
                static_cast<double>(std::floor(exactT) - kRoiMarginSrcPx), 0.0, static_cast<double>(origImgH)));
            const uint32_t r = static_cast<uint32_t>(std::clamp(
                static_cast<double>(std::ceil(exactR) + kRoiMarginSrcPx), 0.0, static_cast<double>(origImgW)));
            const uint32_t b = static_cast<uint32_t>(std::clamp(
                static_cast<double>(std::ceil(exactB) + kRoiMarginSrcPx), 0.0, static_cast<double>(origImgH)));
            const double spanX = std::max(1.0, exactR - exactL);
            const double spanY = std::max(1.0, exactB - exactT);
            if (r > l && b > t) {
                const uint32_t outW = static_cast<uint32_t>(std::clamp(
                    std::ceil(static_cast<double>(plan.texWidth) * static_cast<double>(r - l) / spanX), 1.0, 8192.0));
                const uint32_t outH = static_cast<uint32_t>(std::clamp(
                    std::ceil(static_cast<double>(plan.texHeight) * static_cast<double>(b - t) / spanY), 1.0, 8192.0));
                if (static_cast<uint64_t>(outW) * outH * 4ULL <= kScratchBudgetBytes / 2ULL) {
                    roiL = l;
                    roiT = t;
                    roiW = r - l;
                    roiH = b - t;
                    roiOutW = outW;
                    roiOutH = outH;
                    useRoi = true;
                }
            }
        }
    }

    // Pre-allocation scratch budget estimate (peaks target WS <=120 MiB / Private <=140 MiB in v1.2).
    const uint64_t stripBytes = lightweight ? 0ULL : static_cast<uint64_t>(plan.texWidth) * plan.texHeight * 4ULL;
    const uint64_t overviewBytesEst = static_cast<uint64_t>(ovTargetW) * ovTargetH * 4ULL;
    uint64_t fullDecodeBytesEst = 0ULL;
    if (!lightweight && !useRoi) {
        uint32_t scaledW = origImgW;
        uint32_t scaledH = origImgH;
        if (origImgW > 4096u || origImgH > 4096u) {
            const double sc = std::min(4096.0 / static_cast<double>(origImgW), 4096.0 / static_cast<double>(origImgH));
            scaledW = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<double>(origImgW) * sc)));
            scaledH = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(static_cast<double>(origImgH) * sc)));
        }
        fullDecodeBytesEst = static_cast<uint64_t>(scaledW) * scaledH * 4ULL;
    }
    const uint64_t roiBytesEst = useRoi
        ? static_cast<uint64_t>(roiOutW) * roiOutH * 4ULL
        : fullDecodeBytesEst;
    const uint64_t micaBytesEst = static_cast<uint64_t>(micaW) * micaH * 4ULL;
    const uint64_t mipBytesEst = stripBytes / 3ULL;
    const uint64_t estimatedScratch =
        overviewBytesEst + roiBytesEst + stripBytes + micaBytesEst + mipBytesEst;
    outCpu.timings.scratchBytes = estimatedScratch;
    outCpu.timings.peakScratchBytes = estimatedScratch;
    hr = ValidateScratchBudget(estimatedScratch);
    if (FAILED(hr)) {
        return hr;
    }

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    // Track actual live scratch allocations separately from the strip texture size.
    uint64_t liveScratchBytes = 0ULL;
    uint64_t peakScratchBytes = 0ULL;
    const auto add_scratch = [&](uint64_t bytes) {
        liveScratchBytes += bytes;
        peakScratchBytes = std::max(peakScratchBytes, liveScratchBytes);
    };
    const auto remove_scratch = [&](uint64_t bytes) {
        liveScratchBytes = (liveScratchBytes >= bytes) ? (liveScratchBytes - bytes) : 0ULL;
    };
    const auto remaining_budget = [&]() -> uint64_t {
        return (liveScratchBytes < kScratchBudgetBytes) ? (kScratchBudgetBytes - liveScratchBytes) : 0ULL;
    };

    // 1. Decode bounded overview for Mica and adaptive palette using linear interpolation
    //    directly on the WIC frame (unlocks JPEG DCT 1/8 downscale via IWICBitmapSourceTransform).
    std::vector<uint8_t> overviewBytes;
    uint32_t ovW = 0, ovH = 0;
    bool ovUsedBlock = false;
    tDecodeStart = qpc_now_ms();
    hr = decode_region_scaled_or_blocked(
        wicFactory.get(),
        frame.get(),
        origImgW,
        origImgH,
        0,
        0,
        origImgW,
        origImgH,
        ovTargetW,
        ovTargetH,
        true,
        overviewBytes,
        ovW,
        ovH,
        ovUsedBlock,
        remaining_budget(),
        WICBitmapInterpolationModeLinear);
    decodeMsAccum += qpc_now_ms() - tDecodeStart;
    if (FAILED(hr) || ovW == 0 || ovH == 0) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    add_scratch(static_cast<uint64_t>(overviewBytes.size()));
    outCpu.timings.usedOverview = true;
    outCpu.timings.usedBlockFallback = ovUsedBlock;

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    // 2. Build Mica thumbnail + adaptive analysis from overview (and strip when available).
    double tResizeStart = qpc_now_ms();
    const uint64_t micaAllocBytes = static_cast<uint64_t>(micaW) * micaH * 4ULL;
    if (micaAllocBytes > remaining_budget()) {
        return E_OUTOFMEMORY;
    }
    add_scratch(micaAllocBytes);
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
                    const uint32_t samplePx = sample_bgra_bilinear(overviewBytes.data(), ovW, ovH, u, v);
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
    resizeMsAccum += qpc_now_ms() - tResizeStart;
    if (!lightweight) {
        // Overview is no longer needed once Mica/adaptive sampling is done; release its heap
        // capacity before the ROI/full strip decode so 8K decodes do not stack large buffers.
        remove_scratch(static_cast<uint64_t>(overviewBytes.size()));
        std::vector<uint8_t>().swap(overviewBytes);
    }

    // 3. Decode/sample sharp strip (skipped on lightweight T0/T1 path).
    std::vector<uint32_t> stripPixels;
    if (!lightweight) {
        if (stripBytes > remaining_budget()) {
            return E_OUTOFMEMORY;
        }
        add_scratch(stripBytes);
        stripPixels.resize(static_cast<size_t>(plan.texWidth) * static_cast<size_t>(plan.texHeight));
        if (useRoi) {
            std::vector<uint8_t> roiBytes;
            uint32_t roiFW = 0, roiFH = 0;
            bool roiUsedBlock = false;
            tDecodeStart = qpc_now_ms();
            hr = decode_region_scaled_or_blocked(
                wicFactory.get(),
                frame.get(),
                origImgW,
                origImgH,
                roiL,
                roiT,
                roiW,
                roiH,
                roiOutW,
                roiOutH,
                true,
                roiBytes,
                roiFW,
                roiFH,
                roiUsedBlock,
                remaining_budget());
            decodeMsAccum += qpc_now_ms() - tDecodeStart;
            if (FAILED(hr) || roiFW == 0 || roiFH == 0) {
                return FAILED(hr) ? hr : E_FAIL;
            }
            add_scratch(static_cast<uint64_t>(roiBytes.size()));
            outCpu.timings.usedRoiDecode = true;
            outCpu.timings.usedBlockFallback = outCpu.timings.usedBlockFallback || roiUsedBlock;
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                return E_ABORT;
            }
            tResizeStart = qpc_now_ms();
            const float invRoiW = 1.0f / static_cast<float>(roiW);
            const float invRoiH = 1.0f / static_cast<float>(roiH);
            for (uint32_t py = 0; py < plan.texHeight; ++py) {
                const float ny = (static_cast<float>(plan.stripRectInMonitor.top) +
                                  (static_cast<float>(py) + 0.5f) * texToMonY) * invMonH;
                const float v = std::clamp(monV0 + vSpan * ny, 0.0f, 1.0f);
                const float srcY = v * static_cast<float>(origImgH);
                const float rv = std::clamp((srcY - static_cast<float>(roiT)) * invRoiH, 0.0f, 1.0f);
                uint32_t* dstRow = stripPixels.data() + static_cast<size_t>(py) * plan.texWidth;
                for (uint32_t px = 0; px < plan.texWidth; ++px) {
                    const float nx = (static_cast<float>(plan.stripRectInMonitor.left) +
                                      (static_cast<float>(px) + 0.5f) * texToMonX) * invMonW;
                    const float u = std::clamp(monU0 + uSpan * nx, 0.0f, 1.0f);
                    const float srcX = u * static_cast<float>(origImgW);
                    const float ru = std::clamp((srcX - static_cast<float>(roiL)) * invRoiW, 0.0f, 1.0f);
                    dstRow[px] = sample_bgra_bilinear(roiBytes.data(), roiFW, roiFH, ru, rv);
                }
            }
            resizeMsAccum += qpc_now_ms() - tResizeStart;
            remove_scratch(static_cast<uint64_t>(roiBytes.size()));
            std::vector<uint8_t>().swap(roiBytes);
        } else {
            // Reuse the already-open WIC factory & frame instead of reopening the file a second time.
            std::vector<uint8_t> srcPixels;
            uint32_t srcTexW = 0, srcTexH = 0;
            bool fullUsedBlock = false;
            tDecodeStart = qpc_now_ms();
            hr = decode_wic_frame_bgra_cpu(
                wicFactory.get(),
                frame.get(),
                origImgW,
                origImgH,
                4096u,
                srcPixels,
                srcTexW,
                srcTexH,
                cancelFlag,
                remaining_budget(),
                &fullUsedBlock);
            decodeMsAccum += qpc_now_ms() - tDecodeStart;
            if (FAILED(hr) || srcTexW == 0 || srcTexH == 0) {
                return FAILED(hr) ? hr : E_FAIL;
            }
            outCpu.timings.usedBlockFallback = outCpu.timings.usedBlockFallback || fullUsedBlock;
            add_scratch(static_cast<uint64_t>(srcPixels.size()));
            if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
                return E_ABORT;
            }
            tResizeStart = qpc_now_ms();
            for (uint32_t py = 0; py < plan.texHeight; ++py) {
                const float ny = (static_cast<float>(plan.stripRectInMonitor.top) +
                                  (static_cast<float>(py) + 0.5f) * texToMonY) * invMonH;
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
                    const float nx = (static_cast<float>(plan.stripRectInMonitor.left) +
                                      (static_cast<float>(px) + 0.5f) * texToMonX) * invMonW;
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
            resizeMsAccum += qpc_now_ms() - tResizeStart;
            remove_scratch(static_cast<uint64_t>(srcPixels.size()));
            std::vector<uint8_t>().swap(srcPixels);
        }
    }

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return E_ABORT;
    }

    const double tAnalysisStart = qpc_now_ms();
    const roundly::BgraImageView monitorView{
        reinterpret_cast<const uint8_t*>(micaPixels.data()),
        micaW,
        micaH,
        micaW * 4u
    };
    roundly::BgraImageView stripNoMarginView{};
    if (!lightweight) {
        stripNoMarginView = make_strip_taskbar_view(
            plan.taskbarUvInStrip, plan.texWidth, plan.texHeight, stripPixels);
    } else {
        // Lightweight path: derive taskbar strip luma using monitor-local UV bounds
        // (accounts for DWPOS_FILL / DWPOS_SPAN / DWPOS_FIT / DWPOS_CENTER / DWPOS_TILE).
        float fx0 = 0.0f, fy0 = 0.0f, fx1 = 1.0f, fy1 = 1.0f;
        const float tbWF = std::clamp(
            static_cast<float>(taskbarWidthPx > 0 ? taskbarWidthPx : 48u) * invMonW, 0.0f, 1.0f);
        const float tbHF = std::clamp(
            static_cast<float>(taskbarHeightPx > 0 ? taskbarHeightPx : 48u) * invMonH, 0.0f, 1.0f);
        switch (edge) {
            case TaskbarEdge::Top:    fy1 = tbHF; break;
            case TaskbarEdge::Left:   fx1 = tbWF; break;
            case TaskbarEdge::Right:  fx0 = 1.0f - tbWF; break;
            case TaskbarEdge::Bottom:
            default:                  fy0 = 1.0f - tbHF; break;
        }
        const float mappedU0 = monU0 + uSpan * fx0;
        const float mappedU1 = monU0 + uSpan * fx1;
        const float mappedV0 = monV0 + vSpan * fy0;
        const float mappedV1 = monV0 + vSpan * fy1;
        const bool overviewUvDirect =
            !isTile &&
            mappedU0 >= 0.0f && mappedU1 <= 1.0f && mappedU1 > mappedU0 &&
            mappedV0 >= 0.0f && mappedV1 <= 1.0f && mappedV1 > mappedV0;
        if (overviewUvDirect) {
            const uint32_t x0 = std::min(ovW - 1u, static_cast<uint32_t>(std::lround(mappedU0 * static_cast<float>(ovW))));
            const uint32_t y0 = std::min(ovH - 1u, static_cast<uint32_t>(std::lround(mappedV0 * static_cast<float>(ovH))));
            const uint32_t x1 = std::clamp(
                static_cast<uint32_t>(std::lround(mappedU1 * static_cast<float>(ovW))), x0 + 1u, ovW);
            const uint32_t y1 = std::clamp(
                static_cast<uint32_t>(std::lround(mappedV1 * static_cast<float>(ovH))), y0 + 1u, ovH);
            stripNoMarginView = roundly::BgraImageView{
                overviewBytes.data() + static_cast<size_t>(y0) * ovW * 4u + static_cast<size_t>(x0) * 4u,
                x1 - x0,
                y1 - y0,
                ovW * 4u
            };
        } else {
            // For tiled/letterboxed modes, micaPixels (unblurred here) already holds monitor-local pixels.
            const uint32_t x0 = std::min(micaW - 1u, static_cast<uint32_t>(std::lround(fx0 * static_cast<float>(micaW))));
            const uint32_t y0 = std::min(micaH - 1u, static_cast<uint32_t>(std::lround(fy0 * static_cast<float>(micaH))));
            const uint32_t x1 = std::clamp(
                static_cast<uint32_t>(std::lround(fx1 * static_cast<float>(micaW))), x0 + 1u, micaW);
            const uint32_t y1 = std::clamp(
                static_cast<uint32_t>(std::lround(fy1 * static_cast<float>(micaH))), y0 + 1u, micaH);
            stripNoMarginView = roundly::BgraImageView{
                reinterpret_cast<const uint8_t*>(micaPixels.data() + static_cast<size_t>(y0) * micaW + x0),
                x1 - x0,
                y1 - y0,
                micaW * 4u
            };
        }
    }

    outCpu.analysis = roundly::analyze_wallpaper(monitorView, stripNoMarginView);
    if (lightweight) {
        // Lightweight strip luma sampled the overview; release it before Mica blur and return.
        remove_scratch(static_cast<uint64_t>(overviewBytes.size()));
        std::vector<uint8_t>().swap(overviewBytes);
    }
    outCpu.monitorKey = ComputeMonitorKey(monRect);
    outCpu.analysis.monitorKey = outCpu.monitorKey;
    outCpu.analysis.edge = edge;
    outCpu.analysis.colorSource = roundly::WallpaperColorSource::StaticWallpaper;
    const double analysisMs = qpc_now_ms() - tAnalysisStart;

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outCpu = {};
        return E_ABORT;
    }

    const double tBlurStart = qpc_now_ms();
    apply_mica_gaussian_blur(micaPixels, micaW, micaH, static_cast<uint32_t>(monW), static_cast<uint32_t>(monH));

    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        outCpu = {};
        return E_ABORT;
    }

    if (!lightweight) {
        build_blurred_mip_pyramid_data(
            stripPixels.data(),
            plan.texWidth,
            plan.texHeight,
            outCpu.bw0, outCpu.bh0, outCpu.mip0,
            outCpu.bw1, outCpu.bh1, outCpu.mip1,
            outCpu.bw2, outCpu.bh2, outCpu.mip2,
            outCpu.bw3, outCpu.bh3, outCpu.mip3,
            outCpu.bw4, outCpu.bh4, outCpu.mip4);
        const uint64_t mipBytes =
            static_cast<uint64_t>(outCpu.mip0.size() + outCpu.mip1.size() + outCpu.mip2.size() +
                                  outCpu.mip3.size() + outCpu.mip4.size()) * 4ULL;
        add_scratch(mipBytes);
    }
    const double blurMs = qpc_now_ms() - tBlurStart;

    outCpu.valid = true;
    outCpu.isTiled = false;
    outCpu.isSyntheticFallback = false;
    outCpu.isSolidFallback = false;
    outCpu.isPreCroppedStrip = true;
    outCpu.lightweight = lightweight;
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
    outCpu.texWidth = lightweight ? 0u : plan.texWidth;
    outCpu.texHeight = lightweight ? 0u : plan.texHeight;
    outCpu.sharpPixels = std::move(stripPixels);
    outCpu.micaWidth = micaW;
    outCpu.micaHeight = micaH;
    outCpu.micaPixels = std::move(micaPixels);
    outCpu.signature = fileSig;

    BakedWallpaper uvProbe{};
    uvProbe.monitorRect = monRect;
    const uint32_t tbStripW = (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right)
        ? std::clamp(taskbarWidthPx > 0 ? taskbarWidthPx : 48u, 1u, static_cast<uint32_t>(monW))
        : static_cast<uint32_t>(monW);
    const uint32_t tbStripH = (edge == TaskbarEdge::Left || edge == TaskbarEdge::Right)
        ? static_cast<uint32_t>(monH)
        : std::clamp(taskbarHeightPx > 0 ? taskbarHeightPx : 48u, 1u, static_cast<uint32_t>(monH));
    outCpu.monitorBackdropUv = ComputeMicaUvRect(uvProbe, edge, tbStripW, tbStripH);

    outCpu.timings.decodeMs = decodeMsAccum;
    outCpu.timings.resizeMs = resizeMsAccum;
    outCpu.timings.analysisMs = analysisMs;
    outCpu.timings.blurMs = blurMs;
    outCpu.timings.stripVramBytes = lightweight ? 0ULL : plan.vramBytes;
    outCpu.timings.blurredVramBytes = lightweight ? 0ULL : ComputeBlurredPyramidBytes(plan.texWidth, plan.texHeight);
    outCpu.timings.micaVramBytes = static_cast<uint64_t>(micaW) * static_cast<uint64_t>(micaH) * 4ULL;
    outCpu.timings.stripBudgetLimited = plan.budgetLimited;
    outCpu.timings.stripResolutionReduced = plan.resolutionReduced;
    outCpu.timings.stripTexelScale = plan.texelScale;
    outCpu.timings.peakScratchBytes = std::max(peakScratchBytes, static_cast<uint64_t>(stripBytes));
    if (outCpu.timings.peakScratchBytes > kScratchBudgetBytes) {
        outCpu = {};
        return E_OUTOFMEMORY;
    }
    if (allowDiskCache && !cacheFilePath.empty()) {
        SaveStripCacheFile(cacheFilePath, cacheKey, outCpu);
    }
    (void)tTotalStart;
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
    // Release the full decoded source before analysis, Mica blur and mip pyramid generation.
    std::vector<uint8_t>().swap(srcPixels);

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
        outCpu.bw3, outCpu.bh3, outCpu.mip3,
        outCpu.bw4, outCpu.bh4, outCpu.mip4);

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
    if (!device || !cpu.valid) {
        return E_INVALIDARG;
    }
    if (!cpu.lightweight) {
        if (cpu.texWidth == 0 || cpu.texHeight == 0) {
            return E_INVALIDARG;
        }
        const uint64_t sharpBytes = static_cast<uint64_t>(cpu.texWidth) * static_cast<uint64_t>(cpu.texHeight) * 4ULL;
        if (FAILED(ValidateStripBudget(sharpBytes))) {
            return E_OUTOFMEMORY;
        }
        if (cpu.sharpPixels.empty() ||
            cpu.sharpPixels.size() < static_cast<size_t>(cpu.texWidth) * static_cast<size_t>(cpu.texHeight)) {
            return E_INVALIDARG;
        }
        const auto mipValid = [](const std::vector<uint32_t>& pixels, uint32_t w, uint32_t h) noexcept {
            return w > 0u && h > 0u && pixels.size() >= static_cast<size_t>(w) * static_cast<size_t>(h);
        };
        if (!mipValid(cpu.mip0, cpu.bw0, cpu.bh0) || !mipValid(cpu.mip1, cpu.bw1, cpu.bh1) ||
            !mipValid(cpu.mip2, cpu.bw2, cpu.bh2) || !mipValid(cpu.mip3, cpu.bw3, cpu.bh3) ||
            (std::max(cpu.bw0, cpu.bh0) >= 16u && !mipValid(cpu.mip4, cpu.bw4, cpu.bh4))) {
            return E_INVALIDARG;
        }
    }

    BakedWallpaper wp{};
    if (!cpu.lightweight) {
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
            cpu.mip4.empty() ? nullptr : cpu.mip4.data(), cpu.bw4, cpu.bh4,
            wp.blurredTexture,
            wp.blurredSrv,
            wp.blurredVramBytes);
    }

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

    if (cpu.lightweight && !wp.micaSrv) {
        return E_FAIL;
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
    wp.isLightweight = cpu.lightweight;
    wp.stripRectInMonitor = cpu.stripRectInMonitor;
    wp.stripUvInTexture = cpu.stripUvInTexture;
    wp.monitorBackdropUv = cpu.monitorBackdropUv;
    wp.vramBytes = cpu.lightweight
        ? 0ULL
        : static_cast<uint64_t>(cpu.texWidth) * cpu.texHeight * 4ULL;
    wp.signature = cpu.signature;
    wp.analysis = cpu.analysis;
    wp.monitorKey = cpu.monitorKey;
    wp.timings = cpu.timings;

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
    clamp_dimensions_to_strip_budget(width, height);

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
        data->mip4.empty() ? nullptr : data->mip4.data(), data->bw4, data->bh4,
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

HRESULT WallpaperBaker::ValidateScratchBudget(uint64_t bytes) noexcept {
    return (bytes <= kScratchBudgetBytes) ? S_OK : E_OUTOFMEMORY;
}

HRESULT WallpaperBaker::ValidateStripBudget(uint64_t bytes) noexcept {
    return (bytes <= kStripBudgetBytes) ? S_OK : E_OUTOFMEMORY;
}

bool WallpaperBaker::IsStripPlanWithinBudget(const StripCropPlan& plan) noexcept {
    return plan.texWidth > 0u && plan.texHeight > 0u && plan.vramBytes > 0ULL &&
        plan.vramBytes <= kStripBudgetBytes;
}

uint64_t WallpaperBaker::ComputeBlurredPyramidBytes(uint32_t width, uint32_t height) noexcept {
    if (width < 2u || height < 2u) {
        return 0ULL;
    }
    const uint32_t bw0 = std::max(8u, width / 2u);
    const uint32_t bh0 = std::max(8u, height / 2u);
    const uint32_t bw1 = std::max(4u, bw0 / 2u);
    const uint32_t bh1 = std::max(4u, bh0 / 2u);
    const uint32_t bw2 = std::max(2u, bw1 / 2u);
    const uint32_t bh2 = std::max(2u, bh1 / 2u);
    const uint32_t bw3 = std::max(1u, bw2 / 2u);
    const uint32_t bh3 = std::max(1u, bh2 / 2u);
    uint64_t texels =
        static_cast<uint64_t>(bw0) * bh0 +
        static_cast<uint64_t>(bw1) * bh1 +
        static_cast<uint64_t>(bw2) * bh2 +
        static_cast<uint64_t>(bw3) * bh3;
    if (std::max(bw0, bh0) >= 16u) {
        const uint32_t bw4 = std::max(1u, bw0 >> 4u);
        const uint32_t bh4 = std::max(1u, bh0 >> 4u);
        texels += static_cast<uint64_t>(bw4) * bh4;
    }
    return texels * 4ULL;
}

uint64_t WallpaperBaker::ComputeBackdropVramBytes(const BakedWallpaper& wp) noexcept {
    return wp.vramBytes + wp.blurredVramBytes + wp.micaVramBytes;
}

uint64_t WallpaperBaker::EstimateDecodeScratchBytes(
    uint32_t srcW,
    uint32_t srcH,
    uint32_t roiW,
    uint32_t roiH,
    uint32_t overviewW,
    uint32_t overviewH,
    uint32_t stripW,
    uint32_t stripH,
    uint32_t micaW,
    uint32_t micaH) noexcept {
    const uint64_t srcBytes = (roiW > 0 && roiH > 0)
        ? static_cast<uint64_t>(roiW) * roiH * 4ULL
        : static_cast<uint64_t>(srcW) * srcH * 4ULL;
    const uint64_t ovBytes = static_cast<uint64_t>(overviewW) * overviewH * 4ULL;
    const uint64_t stripBytes = static_cast<uint64_t>(stripW) * stripH * 4ULL;
    const uint64_t micaBytes = static_cast<uint64_t>(micaW) * micaH * 4ULL;
    return srcBytes + ovBytes + stripBytes + micaBytes + stripBytes / 3ULL;
}

void WallpaperBaker::SetForceWicScalerFailureForTests(bool force) noexcept {
    g_forceWicScalerFailure.store(force, std::memory_order_release);
}

bool WallpaperBaker::ResolveWallpaperSourceForRect(
    const RECT& targetMonRect,
    std::wstring& outPath,
    DESKTOP_WALLPAPER_POSITION& outPos,
    COLORREF& outBgColor,
    RECT& outResolvedRect) {
    return query_wallpaper_info_for_rect(targetMonRect, outResolvedRect, outPath, outPos, outBgColor);
}

bool WallpaperBaker::IsForceWicScalerFailureForTests() noexcept {
    return g_forceWicScalerFailure.load(std::memory_order_acquire);
}

MonitorTopologyReconcileResult WallpaperBaker::ReconcileMonitorTopology(
    const std::vector<uint32_t>& pipelineKeys,
    const std::vector<uint32_t>& enumeratedKeys,
    uint32_t currentPrimaryKey) {
    MonitorTopologyReconcileResult out{};
    auto isEnumerated = [&](uint32_t key) {
        return std::find(enumeratedKeys.begin(), enumeratedKeys.end(), key) != enumeratedKeys.end();
    };
    for (uint32_t key : pipelineKeys) {
        if (isEnumerated(key)) {
            out.activeKeys.push_back(key);
        } else {
            out.staleKeys.push_back(key);
        }
    }
    if (!enumeratedKeys.empty()) {
        const bool primaryStale = !isEnumerated(currentPrimaryKey);
        if (primaryStale || currentPrimaryKey == 0u) {
            out.primaryKey = enumeratedKeys.front();
            out.primaryReassigned = (out.primaryKey != currentPrimaryKey);
        } else {
            out.primaryKey = currentPrimaryKey;
        }
    } else {
        out.primaryKey = currentPrimaryKey;
    }
    return out;
}

float WallpaperBaker::ComputeCrossfadeAlpha(uint64_t elapsedMs, uint64_t durationMs) noexcept {
    if (durationMs == 0u) return 1.0f;
    const float rawT = std::clamp(
        static_cast<float>(elapsedMs) / static_cast<float>(durationMs), 0.0f, 1.0f);
    return rawT * rawT * (3.0f - 2.0f * rawT);
}

float WallpaperBaker::CrossfadeTiming::AlphaAt(uint64_t nowTickMs, uint64_t durationMs) const noexcept {
    if (!active) return 1.0f;
    const uint64_t elapsed = (nowTickMs >= startTickMs) ? (nowTickMs - startTickMs) : 0ULL;
    return WallpaperBaker::ComputeCrossfadeAlpha(elapsed, durationMs);
}

bool WallpaperBaker::CrossfadeTiming::FinishedAt(uint64_t nowTickMs, uint64_t durationMs) const noexcept {
    if (!active) return true;
    if (durationMs == 0u) return true;
    const uint64_t elapsed = (nowTickMs >= startTickMs) ? (nowTickMs - startTickMs) : 0ULL;
    return elapsed >= durationMs;
}

bool WallpaperBaker::ShouldReleaseIdleGpu(
    bool allPipelinesLightTier,
    bool hasActiveCrossfade,
    bool hasPendingPrep,
    uint64_t idleMs,
    uint64_t thresholdMs) noexcept {
    return allPipelinesLightTier && !hasActiveCrossfade && !hasPendingPrep && idleMs >= thresholdMs;
}

bool WallpaperBaker::IsDegradedBackdrop(const BakedWallpaper& wp) noexcept {
    // Synthetic gradient is only an error fallback; solid color is a legitimate desktop background.
    return wp.isSyntheticFallback;
}

bool WallpaperBaker::ShouldReplaceBackdrop(const BakedWallpaper& previous, const BakedWallpaper& candidate) noexcept {
    if (!candidate.srv && !candidate.micaSrv) {
        return false;
    }
    if (IsDegradedBackdrop(candidate) && previous.srv != nullptr && !IsDegradedBackdrop(previous)) {
        return false;
    }
    return true;
}

TaskbarEdge WallpaperBaker::ResolveInitialTaskbarEdge(
    bool explicitLayout,
    bool appBarQuerySucceeded,
    TaskbarEdge appBarEdge,
    TaskbarEdge requestedEdge) noexcept {
    if (explicitLayout) {
        return requestedEdge;
    }
    if (appBarQuerySucceeded) {
        return appBarEdge;
    }
    return requestedEdge;
}

uint32_t WallpaperBaker::ResolvePrimaryMonitorKey(
    uint32_t currentPrimaryKey,
    uint32_t actualPrimaryKey,
    const std::vector<uint32_t>& enumeratedKeys,
    bool explicitSelection) noexcept {
    const auto isEnumerated = [&](uint32_t key) {
        return std::find(enumeratedKeys.begin(), enumeratedKeys.end(), key) != enumeratedKeys.end();
    };
    if (enumeratedKeys.empty()) {
        return currentPrimaryKey;
    }
    if (explicitSelection && currentPrimaryKey != 0u && isEnumerated(currentPrimaryKey)) {
        return currentPrimaryKey;
    }
    if (actualPrimaryKey != 0u && isEnumerated(actualPrimaryKey)) {
        return actualPrimaryKey;
    }
    if (currentPrimaryKey != 0u && isEnumerated(currentPrimaryKey)) {
        return currentPrimaryKey;
    }
    return enumeratedKeys.front();
}

bool StoppableThread::Start(std::function<void()> task) {
    if (m_thread.joinable() || !task) {
        return false;
    }
    m_stopRequested.store(false, std::memory_order_release);
    try {
        m_thread = std::thread([this, task = std::move(task)]() { task(); });
    } catch (...) {
        return false;
    }
    return m_thread.joinable();
}

void StoppableThread::RequestStop() noexcept {
    m_stopRequested.store(true, std::memory_order_release);
}

void StoppableThread::Join() noexcept {
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void StoppableThread::Stop() noexcept {
    RequestStop();
    Join();
}

void WallpaperPrepQueue::Request(const WallpaperJobSnapshot& job) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_topologyEpoch == 0u) {
        m_topologyEpoch = job.topologyEpoch;
    }
    if (job.topologyEpoch != m_topologyEpoch) {
        return;
    }
    WallpaperJobSnapshot stamped = job;
    stamped.requestSeq = ++m_nextSeq;
    if (m_hasActive && m_active.monitorKey == stamped.monitorKey) {
        // Newer request for the in-flight monitor cancels it; latest snapshot is kept as pending.
        m_activeCancel.store(true, std::memory_order_release);
        m_activeAccepted = false;
    }
    m_pending[stamped.monitorKey] = stamped;
    m_ready.erase(stamped.monitorKey);
}

bool WallpaperPrepQueue::PopNext(WallpaperJobSnapshot& outJob) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_hasActive || m_pending.empty()) {
        return false;
    }
    auto it = m_pending.begin();
    uint64_t bestSeq = it->second.requestSeq;
    for (auto cur = m_pending.begin(); cur != m_pending.end(); ++cur) {
        if (cur->second.requestSeq < bestSeq) {
            bestSeq = cur->second.requestSeq;
            it = cur;
        }
    }
    m_active = it->second;
    m_pending.erase(it);
    m_hasActive = true;
    m_activeAccepted = false;
    m_activeCancel.store(false, std::memory_order_release);
    outJob = m_active;
    return true;
}

bool WallpaperPrepQueue::Complete(const WallpaperJobSnapshot& job, HRESULT hr, CpuBakedBackdrop&& cpu) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_hasActive || job.requestSeq != m_active.requestSeq || job.monitorKey != m_active.monitorKey) {
        return false;
    }
    const bool canceled = m_activeCancel.load(std::memory_order_acquire);
    const bool epochOk = (job.topologyEpoch == m_topologyEpoch);
    m_hasActive = false;
    m_activeAccepted = false;
    m_activeCancel.store(false, std::memory_order_release);
    if (canceled || !epochOk) {
        return false;
    }
    ReadyEntry entry{};
    entry.job = job;
    entry.hr = hr;
    entry.cpu = std::move(cpu);
    m_ready[job.monitorKey] = std::move(entry);
    return true;
}

bool WallpaperPrepQueue::TakeReady(
    uint32_t monitorKey,
    WallpaperJobSnapshot& outJob,
    HRESULT& outHr,
    CpuBakedBackdrop& outCpu) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_ready.find(monitorKey);
    if (it == m_ready.end()) {
        return false;
    }
    outJob = it->second.job;
    outHr = it->second.hr;
    outCpu = std::move(it->second.cpu);
    m_ready.erase(it);
    return true;
}

void WallpaperPrepQueue::CancelActive() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_hasActive) {
        m_activeCancel.store(true, std::memory_order_release);
        m_activeAccepted = false;
    }
}

void WallpaperPrepQueue::CancelAll() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_hasActive) {
        m_activeCancel.store(true, std::memory_order_release);
        m_activeAccepted = false;
    }
    m_pending.clear();
    m_ready.clear();
}

void WallpaperPrepQueue::CancelMonitor(uint32_t monitorKey) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_hasActive && m_active.monitorKey == monitorKey) {
        m_activeCancel.store(true, std::memory_order_release);
        m_activeAccepted = false;
    }
    m_pending.erase(monitorKey);
    m_ready.erase(monitorKey);
}

void WallpaperPrepQueue::InvalidateTopology(uint64_t newTopologyEpoch) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_topologyEpoch = newTopologyEpoch;
    if (m_hasActive && m_active.topologyEpoch != newTopologyEpoch) {
        m_activeCancel.store(true, std::memory_order_release);
        m_activeAccepted = false;
    }
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (it->second.topologyEpoch != newTopologyEpoch) {
            it = m_pending.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = m_ready.begin(); it != m_ready.end();) {
        if (it->second.job.topologyEpoch != newTopologyEpoch) {
            it = m_ready.erase(it);
        } else {
            ++it;
        }
    }
}

bool WallpaperPrepQueue::HasActive() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_hasActive;
}

bool WallpaperPrepQueue::HasPending() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_pending.empty();
}

size_t WallpaperPrepQueue::ReadyCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_ready.size();
}

std::vector<uint32_t> WallpaperPrepQueue::PendingKeys() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<uint32_t> keys;
    keys.reserve(m_pending.size());
    for (const auto& kv : m_pending) {
        keys.push_back(kv.first);
    }
    return keys;
}

uint64_t WallpaperPrepQueue::CurrentTopologyEpoch() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_topologyEpoch;
}

} // namespace roundly::render
