#pragma once

#include "roundly_types.h"
#include "roundly_motion.h"

#include <Windows.h>
#include <sddl.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace roundly {

inline constexpr uint32_t kIpcMagic = 0x524E4459u; // "RNDY"
inline constexpr uint32_t kMaxIpcPayloadBytes = 1024u * 1024u;

inline constexpr const wchar_t* kDaemonPipeName = L"\\\\.\\pipe\\RoundlyDaemonIpc";
inline constexpr const wchar_t* kTapPipeName    = L"\\\\.\\pipe\\RoundlyTapIpc";
inline constexpr const wchar_t* kRenderPipeName = L"\\\\.\\pipe\\RoundlyRenderIpc";

// Single source of truth for RoundlyTAP COM CLSID:
// {8E4C7D21-9A5B-4C3E-B61F-2D8A4E9C7B03}
inline constexpr CLSID kRoundlyTapClsid =
    { 0x8e4c7d21, 0x9a5b, 0x4c3e, { 0xb6, 0x1f, 0x2d, 0x8a, 0x4e, 0x9c, 0x7b, 0x03 } };

enum class RoundlyIpcMsgType : uint32_t {
    Ping = 1,
    GetConfig = 2,
    SetConfig = 3,
    GetStatus = 4,
    ResetTaskbar = 5,
    ApplyPreset = 6,
    LayoutUpdate = 7,
    TransferSurfaceHandle = 8,
    TapHeartbeat = 9,
    ExitSafeMode = 10,
    Hello = 11,
    Detach = 12,
    LogBatch = 13,
    SetSelectorProfile = 14,
    RoleHealth = 15,
    WallpaperChanged = 16,
    GetWallpaperAnalysis = 17,     // daemon -> render: 12 B req, Ack + 72 B resp
    SetMonitorAppearance = 18,     // daemon -> render/TAP AND TAP -> daemon (phase=Applied): 244 B req, Ack + 0 B
    WallpaperAnalysisChanged = 19, // render -> daemon: 32 B req, Ack + 0 B
    GetMonitorAppearance = 20,     // Settings -> daemon: 12 B req, Ack + 244 B resp
    MotionCaps = 21,               // v1.2 motion capability query: empty/8 B -> Ack + RoundlyMotionCapsPayload (8 B)
    MotionPlan = 22,               // v1.2 motion plan: RoundlyMotionPlanHeader + count records
    MotionPointer = 23,            // v1.2 pointer: RoundlyMotionPointerPayload (32 B) -> Ack
    SurfaceState = 24,             // v1.2 surface state: RoundlySurfaceStatePayload (24 B) -> Ack
    Ack = 100,
    Error = 101
};

inline constexpr bool is_version_agnostic_control_msg(uint32_t type) noexcept {
    return type == static_cast<uint32_t>(RoundlyIpcMsgType::Ping) ||
           type == static_cast<uint32_t>(RoundlyIpcMsgType::Hello) ||
           type == static_cast<uint32_t>(RoundlyIpcMsgType::Detach) ||
           type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) ||
           type == static_cast<uint32_t>(RoundlyIpcMsgType::Error);
}

inline constexpr uint32_t kMaxProfileSelectorRules = 32u;

inline constexpr uint32_t kProfileFlagObservationOnly     = 1u << 0;
inline constexpr uint32_t kProfileFlagAllowStyleOnHealthy = 1u << 1;

inline constexpr uint32_t kSelectorRuleFlagAutoIdPrefix       = 1u << 0;
inline constexpr uint32_t kSelectorRuleFlagTypeOrName         = 1u << 1;
inline constexpr uint32_t kSelectorRuleFlagNameOrAutoId       = 1u << 2;
inline constexpr uint32_t kSelectorRuleFlagAutoIdOrAncestor   = 1u << 3;

inline constexpr uint32_t kRoleBitTaskbarFrame       = 1u << 0;
inline constexpr uint32_t kRoleBitBackgroundControl  = 1u << 1;
inline constexpr uint32_t kRoleBitBackgroundFill     = 1u << 2;
inline constexpr uint32_t kRoleBitItemsRepeater      = 1u << 3;
inline constexpr uint32_t kRoleBitRootGrid           = 1u << 4;
inline constexpr uint32_t kRoleBitBackgroundStroke   = 1u << 5;
inline constexpr uint32_t kRoleBitScreenEdgeStroke   = 1u << 6;
inline constexpr uint32_t kRoleBitGripper            = 1u << 7;
inline constexpr uint32_t kRoleBitStartButton        = 1u << 8;
inline constexpr uint32_t kRoleBitSearchButton       = 1u << 9;
inline constexpr uint32_t kRoleBitAppButton          = 1u << 10;
inline constexpr uint32_t kRoleBitSystemTrayFrame    = 1u << 11;
inline constexpr uint32_t kRoleBitControlCenter      = 1u << 12;
inline constexpr uint32_t kRoleBitNotificationCenter = 1u << 13;
inline constexpr uint32_t kRoleBitTrayChevron        = 1u << 14;
inline constexpr uint32_t kRoleBitOverflowRoot       = 1u << 15;
inline constexpr uint32_t kRoleBitOverflowBorder     = 1u << 16;

inline constexpr uint32_t kCriticalRoleMask =
    kRoleBitTaskbarFrame |
    kRoleBitBackgroundControl |
    kRoleBitBackgroundFill |
    kRoleBitItemsRepeater;

inline constexpr uint32_t kAppearancePayloadVersion = 1u;

enum class WallpaperColorSource : uint32_t {
    Unavailable = 0,
    StaticWallpaper = 1,
    SolidDesktop = 2,
    StaticWallpaperFallback = 3,
    SystemAccent = 4,
    NeutralFallback = 5
};

enum class AppearancePhase : uint32_t {
    PrepareRender = 0,
    ApplyTap = 1,
    Applied = 2
};

enum class AppearanceFallbackReason : uint32_t {
    None = 0,
    LiveWallpaper = 1,
    BatterySaver = 2,
    SoftwareAdapter = 3,
    GpuBudget = 4,
    NoStaticImage = 5,
    WallpaperBrushUnavailable = 6,
    HostBackdropUnavailable = 7,
    TransparencyDisabled = 8,
    HighContrast = 9,
    SurfaceUnavailable = 10,
    LegacyComponent = 11,
    DeviceLost = 12,
    AnalysisUnavailable = 13
};

inline constexpr uint32_t kAnalysisValid    = 1u << 0;
inline constexpr uint32_t kAnalysisHasHue   = 1u << 1;
inline constexpr uint32_t kAnalysisLive     = 1u << 2;
inline constexpr uint32_t kAnalysisSolid    = 1u << 3;
inline constexpr uint32_t kAnalysisHasStrip = 1u << 4;
inline constexpr uint32_t kAnalysisHasMica  = 1u << 5;
inline constexpr uint32_t kAnalysisSoftware = 1u << 6;
inline constexpr uint32_t kAnalysisHasLuma  = 1u << 7;

inline constexpr uint32_t kAppearanceAdaptive        = 1u << 0;
inline constexpr uint32_t kAppearanceLight           = 1u << 1;
inline constexpr uint32_t kAppearanceHighContrast    = 1u << 2;
inline constexpr uint32_t kAppearanceTransparencyOff = 1u << 3;
inline constexpr uint32_t kAppearanceSaver           = 1u << 4;
inline constexpr uint32_t kAppearanceTintApplied     = 1u << 5;
inline constexpr uint32_t kAppearanceNativeMica      = 1u << 6;
inline constexpr uint32_t kAppearanceSurfaceReady    = 1u << 7;
inline constexpr uint32_t kAppearanceApplied         = 1u << 8;
inline constexpr uint32_t kAppearanceCustom          = 1u << 9;
inline constexpr uint32_t kAppearanceDisabled        = 1u << 10;

inline constexpr uint32_t kWallpaperImageChanged   = 1u << 0;
inline constexpr uint32_t kWallpaperLayoutChanged  = 1u << 1;
inline constexpr uint32_t kWallpaperLiveChanged    = 1u << 2;
inline constexpr uint32_t kWallpaperDeviceChanged  = 1u << 3;
inline constexpr uint32_t kWallpaperMonitorRemoved = 1u << 4;

#pragma pack(push, 4)
struct RoundlyIpcHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t type;
    uint32_t payloadSize;
};
static_assert(sizeof(RoundlyIpcHeader) == 16, "RoundlyIpcHeader size mismatch");

struct RoundlySurfaceTransferPayload {
    uint64_t surfaceHandleValue;
    uint32_t widthPx;
    uint32_t heightPx;
    uint32_t monitorIndex;
    uint32_t reserved;
};
static_assert(sizeof(RoundlySurfaceTransferPayload) == 24, "RoundlySurfaceTransferPayload size mismatch");

struct RoundlyTapHelloPayload {
    uint32_t protocolVersion;
    uint32_t tapPid;
    char tapVersion[32];
};
static_assert(sizeof(RoundlyTapHelloPayload) == 40, "RoundlyTapHelloPayload size mismatch");

struct RoundlySelectorRule {
    uint32_t role;
    uint32_t flags;
    char typePattern[96];
    char namePattern[64];
    char automationId[64];
    char ancestorType[64];
    char ancestorName[64];
};
static_assert(sizeof(RoundlySelectorRule) == 360, "RoundlySelectorRule size mismatch");

struct RoundlySelectorProfile {
    uint32_t protocolVersion;
    uint32_t minBuild;
    uint32_t maxBuild;
    uint32_t flags;
    uint32_t criticalRoleMask;
    uint32_t maxDiagConnection;
    uint32_t ruleCount;
    char profileId[32];
    char displayName[64];
    RoundlySelectorRule rules[32];
};
static_assert(sizeof(RoundlySelectorProfile) == 11644, "RoundlySelectorProfile size mismatch");

struct RoundlyRoleHealthPayload {
    uint32_t protocolVersion;
    uint32_t foundRoleMask;
    uint32_t criticalRoleMask;
    uint32_t totalNodesSeen;
    uint32_t observationOnly;
    uint32_t stylingAllowed;
    char profileId[32];
};
static_assert(sizeof(RoundlyRoleHealthPayload) == 56, "RoundlyRoleHealthPayload size mismatch");

struct RoundlySurfaceRequestPayload {
    uint32_t targetPid;
    uint32_t monitorKey;
    uint32_t widthPx;
    uint32_t heightPx;
};
static_assert(sizeof(RoundlySurfaceRequestPayload) == 16, "RoundlySurfaceRequestPayload size mismatch");

struct RoundlyMonitorQueryPayload {
    uint32_t version;          // 0
    uint32_t sizeBytes;        // 4
    uint32_t monitorKey;       // 8 (0 = primary in request; canonical >=64 in response)
};
static_assert(sizeof(RoundlyMonitorQueryPayload) == 12, "RoundlyMonitorQueryPayload size mismatch");

struct RoundlyWallpaperAnalysisPayload {
    uint32_t version;          // 0
    uint32_t sizeBytes;        // 4
    uint32_t monitorKey;       // 8
    uint32_t flags;            // 12
    uint64_t workerEpoch;      // 16 (Windows FILETIME of worker start)
    uint64_t generation;       // 24
    uint32_t colorSource;      // 32 (WallpaperColorSource)
    uint32_t edge;             // 36 (TaskbarEdge)
    float dominantL;           // 40 (OKLab L)
    float dominantA;           // 44 (OKLab a)
    float dominantB;           // 48 (OKLab b)
    float confidence;          // 52
    float stripLumaP10;        // 56
    float stripLumaP50;        // 60
    float stripLumaP90;        // 64
    float startupGpuMs;        // 68
};
static_assert(sizeof(RoundlyWallpaperAnalysisPayload) == 72, "RoundlyWallpaperAnalysisPayload size mismatch");
static_assert(offsetof(RoundlyWallpaperAnalysisPayload, workerEpoch) == 16, "workerEpoch offset mismatch");
static_assert(offsetof(RoundlyWallpaperAnalysisPayload, dominantL) == 40, "dominantL offset mismatch");

struct RoundlyMonitorAppearancePayload {
    uint32_t version;          // 0
    uint32_t sizeBytes;        // 4
    uint64_t daemonEpoch;      // 8 (Windows FILETIME of daemon start)
    uint64_t serial;           // 16
    uint32_t configRevision;   // 24
    uint32_t activeState;      // 28
    uint32_t effectiveTier;    // 32
    uint32_t flags;            // 36
    uint32_t fallbackReason;   // 40 (AppearanceFallbackReason)
    uint32_t phase;            // 44 (AppearancePhase)
    RoundlyWallpaperAnalysisPayload analysis; // 48
    GlassMaterialParams material;             // 120
    float tintR;               // 196
    float tintG;               // 200
    float tintB;               // 204
    float tintOpacity;         // 208
    float luminosityOpacity;   // 212
    float noiseOpacity;        // 216
    float strokeR;             // 220
    float strokeG;             // 224
    float strokeB;             // 228
    float strokeOpacity;       // 232
    float minBackgroundY;      // 236
    float maxBackgroundY;      // 240
};
static_assert(sizeof(RoundlyMonitorAppearancePayload) == 244, "RoundlyMonitorAppearancePayload size mismatch");
static_assert(offsetof(RoundlyMonitorAppearancePayload, analysis) == 48, "analysis offset mismatch");
static_assert(offsetof(RoundlyMonitorAppearancePayload, material) == 120, "material offset mismatch");
static_assert(offsetof(RoundlyMonitorAppearancePayload, tintR) == 196, "tintR offset mismatch");
static_assert(offsetof(RoundlyMonitorAppearancePayload, maxBackgroundY) == 240, "maxBackgroundY offset mismatch");

struct RoundlyWallpaperAnalysisChangedPayload {
    uint32_t version;          // 0
    uint32_t sizeBytes;        // 4
    uint32_t monitorKey;       // 8
    uint32_t changeFlags;      // 12
    uint64_t workerEpoch;      // 16
    uint64_t generation;       // 24
};
static_assert(sizeof(RoundlyWallpaperAnalysisChangedPayload) == 32, "RoundlyWallpaperAnalysisChangedPayload size mismatch");
#pragma pack(pop)

inline bool is_valid_wallpaper_analysis_payload(const RoundlyWallpaperAnalysisPayload& p) noexcept {
    if (p.version != kAppearancePayloadVersion ||
        p.sizeBytes != sizeof(RoundlyWallpaperAnalysisPayload) ||
        p.colorSource > static_cast<uint32_t>(WallpaperColorSource::NeutralFallback) ||
        p.edge > static_cast<uint32_t>(TaskbarEdge::Bottom)) {
        return false;
    }
    if (!std::isfinite(p.dominantL) ||
        !std::isfinite(p.dominantA) ||
        !std::isfinite(p.dominantB) ||
        !std::isfinite(p.confidence) ||
        !std::isfinite(p.stripLumaP10) ||
        !std::isfinite(p.stripLumaP50) ||
        !std::isfinite(p.stripLumaP90) ||
        !std::isfinite(p.startupGpuMs)) {
        return false;
    }
    if (p.confidence < 0.0f || p.confidence > 1.0f ||
        p.stripLumaP10 > p.stripLumaP50 ||
        p.stripLumaP50 > p.stripLumaP90) {
        return false;
    }
    return true;
}

inline bool is_valid_monitor_appearance_payload(const RoundlyMonitorAppearancePayload& p) noexcept {
    if (p.version != kAppearancePayloadVersion ||
        p.sizeBytes != sizeof(RoundlyMonitorAppearancePayload) ||
        !is_valid_wallpaper_analysis_payload(p.analysis)) {
        return false;
    }
    const GlassMaterialParams& m = p.material;
    if (!std::isfinite(m.refraction) || !std::isfinite(m.edgeWidth) || !std::isfinite(m.dispersion) ||
        !std::isfinite(m.blur) || !std::isfinite(m.saturation) || !std::isfinite(m.smoothK) ||
        !std::isfinite(m.tintR) || !std::isfinite(m.tintG) || !std::isfinite(m.tintB) ||
        !std::isfinite(m.tintOpacity) || !std::isfinite(m.rimDarkening) ||
        !std::isfinite(m.specularIntensity) || !std::isfinite(m.specularSharpness) ||
        !std::isfinite(m.fresnel) || !std::isfinite(m.lightDirX) || !std::isfinite(m.lightDirY)) {
        return false;
    }
    if (!std::isfinite(p.tintR) || !std::isfinite(p.tintG) || !std::isfinite(p.tintB) ||
        !std::isfinite(p.tintOpacity) || !std::isfinite(p.luminosityOpacity) || !std::isfinite(p.noiseOpacity) ||
        !std::isfinite(p.strokeR) || !std::isfinite(p.strokeG) || !std::isfinite(p.strokeB) ||
        !std::isfinite(p.strokeOpacity) || !std::isfinite(p.minBackgroundY) || !std::isfinite(p.maxBackgroundY)) {
        return false;
    }
    if (p.minBackgroundY > p.maxBackgroundY) {
        return false;
    }
    return true;
}

inline uint32_t compute_monitor_rect_key(const RECT& rc) noexcept {
    // FNV-1a 32-bit hash of (left, top, right, bottom); guaranteed >= 64 so small indices 0..63 remain legacy indices
    uint32_t h = 2166136261u;
    auto mix = [&](int32_t v) {
        const uint32_t u = static_cast<uint32_t>(v);
        for (int i = 0; i < 4; ++i) {
            h ^= (u >> (i * 8)) & 0xFFu;
            h *= 16777619u;
        }
    };
    mix(rc.left);
    mix(rc.top);
    mix(rc.right);
    mix(rc.bottom);
    return (h < 64u) ? (h + 64u) : h;
}

struct CurrentUserSecurityAttributes {
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR sd = nullptr;

    CurrentUserSecurityAttributes() = default;
    ~CurrentUserSecurityAttributes() { reset(); }
    CurrentUserSecurityAttributes(const CurrentUserSecurityAttributes&) = delete;
    CurrentUserSecurityAttributes& operator=(const CurrentUserSecurityAttributes&) = delete;

    void reset() {
        if (sd) {
            LocalFree(sd);
            sd = nullptr;
        }
        sa = {};
    }

    bool init() {
        reset();
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            return false;
        }
        DWORD len = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &len);
        if (len == 0) {
            CloseHandle(token);
            return false;
        }
        std::vector<uint8_t> buf(len);
        BOOL ok = GetTokenInformation(token, TokenUser, buf.data(), len, &len);
        CloseHandle(token);
        if (!ok) return false;

        auto* tu = reinterpret_cast<const TOKEN_USER*>(buf.data());
        LPWSTR sidStr = nullptr;
        if (!ConvertSidToStringSidW(tu->User.Sid, &sidStr) || !sidStr) {
            return false;
        }
        std::wstring sddl = L"D:P(A;;GA;;;";
        sddl += sidStr;
        sddl += L")";
        LocalFree(sidStr);

        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) {
            sd = nullptr;
            return false;
        }
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
        return true;
    }
};

inline bool ipc_read_exact(HANDLE pipe, void* dst, uint32_t bytes) {
    auto* out = static_cast<uint8_t*>(dst);
    uint32_t total = 0;
    while (total < bytes) {
        DWORD rd = 0;
        if (!ReadFile(pipe, out + total, bytes - total, &rd, nullptr) || rd == 0) {
            return false;
        }
        total += rd;
    }
    return true;
}

inline bool ipc_write_exact(HANDLE pipe, const void* src, uint32_t bytes) {
    const auto* in = static_cast<const uint8_t*>(src);
    uint32_t total = 0;
    while (total < bytes) {
        DWORD wr = 0;
        if (!WriteFile(pipe, in + total, bytes - total, &wr, nullptr) || wr == 0) {
            return false;
        }
        total += wr;
    }
    return true;
}

inline bool ipc_send_message(HANDLE pipe, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize) {
    if (payloadSize > kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    RoundlyIpcHeader hdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    if (!ipc_write_exact(pipe, &hdr, sizeof(hdr))) return false;
    if (payloadSize > 0 && !ipc_write_exact(pipe, payload, payloadSize)) return false;
    return true;
}

inline bool ipc_recv_message(HANDLE pipe, RoundlyIpcHeader& outHdr, std::vector<uint8_t>& outPayload) {
    if (!ipc_read_exact(pipe, &outHdr, sizeof(outHdr))) return false;
    const bool allowAnyVersion = is_version_agnostic_control_msg(outHdr.type);
    if (outHdr.magic != kIpcMagic ||
        (!allowAnyVersion && outHdr.version != kProtocolVersion) ||
        outHdr.payloadSize > kMaxIpcPayloadBytes) {
        return false;
    }
    outPayload.resize(outHdr.payloadSize);
    if (outHdr.payloadSize > 0 && !ipc_read_exact(pipe, outPayload.data(), outHdr.payloadSize)) {
        return false;
    }
    return true;
}

} // namespace roundly
