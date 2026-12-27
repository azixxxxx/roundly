#pragma once

#include "roundly_types.h"
#include "roundly_motion.h"

#include <Windows.h>
#include <sddl.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <new>
#include <string>
#include <vector>

namespace roundly {

inline constexpr uint32_t kIpcMagic = 0x524E4459u; // "RNDY"
inline constexpr uint32_t kMaxIpcPayloadBytes = 1024u * 1024u;
inline constexpr uint32_t kMaxLogBatchPayloadBytes = 32768u;
inline constexpr uint32_t kMaxLayoutDimensionPx = 16384u;
inline constexpr uint32_t kMinLayoutDpi = 48u;
inline constexpr uint32_t kMaxLayoutDpi = 960u;
inline constexpr DWORD kIpcServerClientTimeoutMs = 1000;
inline constexpr DWORD kIpcFlushTimeoutMs = 500;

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
    TransferSurfaceCancel = 21,    // daemon -> TAP: 24 B req, Ack (released) / Error (not owned)
    MotionCaps = 25,               // v1.2 motion capability query: empty/8 B -> Ack + RoundlyMotionCapsPayload (8 B)
    MotionPlan = 26,               // v1.2 motion plan: RoundlyMotionPlanHeader + count records
    MotionPointer = 27,            // v1.2 pointer: RoundlyMotionPointerPayload (32 B) -> Ack
    SurfaceState = 28,             // v1.2 surface state: RoundlySurfaceStatePayload (24 B) -> Ack
    TransferSurfaceV2 = 29,        // Surface v2 handle transfer: req 16 B -> resp/fwd RoundlySurfaceTransferV2Payload (60 B)
    GetPresentedSurface = 30,      // Surface v2 query: daemon -> render 12 B req -> Ack + RoundlyPresentedSurfacePayload (64 B)
    PresentedSurface = 31,         // Surface v2 readiness: render/daemon -> TAP RoundlyPresentedSurfacePayload (64 B) -> Ack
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

inline constexpr uint32_t kWallpaperImageChanged     = 1u << 0;
inline constexpr uint32_t kWallpaperLayoutChanged    = 1u << 1;
inline constexpr uint32_t kWallpaperLiveChanged      = 1u << 2;
inline constexpr uint32_t kWallpaperDeviceChanged    = 1u << 3;
inline constexpr uint32_t kWallpaperMonitorRemoved   = 1u << 4;
inline constexpr uint32_t kWallpaperSurfacePresented = 1u << 5;
inline constexpr uint32_t kWallpaperSurfaceInvalidated = 1u << 6;

inline constexpr uint32_t kSurfaceV2PayloadVersion = 2u;

enum class PresentedBackdropSource : uint32_t {
    None = 0u,
    Wallpaper = 1u,
    SolidFallback = 2u,
    LiveWindow = 3u
};

inline constexpr uint32_t kPresentedSurfaceFlagValid       = 1u << 0;
inline constexpr uint32_t kPresentedSurfaceFlagHasGeometry = 1u << 1;
inline constexpr uint32_t kPresentedSurfaceFlagHasBackdrop = 1u << 2;
inline constexpr uint32_t kPresentedSurfaceFlagInvalidated = 1u << 3;
inline constexpr uint32_t kPresentedSurfaceAllFlags =
    kPresentedSurfaceFlagValid |
    kPresentedSurfaceFlagHasGeometry |
    kPresentedSurfaceFlagHasBackdrop;

inline constexpr DWORD kIpcClientCreateFileFlags =
    FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;

inline constexpr uint32_t kSurfaceTransferV2AllFlags = 0u;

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
    uint64_t workerEpoch;      // 16 (non-zero monotonic worker start epoch)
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

struct SurfaceKey {
    uint64_t workerEpoch;       // 0  (non-zero monotonic worker start epoch)
    uint32_t monitorKey;        // 8  (non-zero monitor key; canonical FNV-1a >= 64 on live topology)
    uint64_t surfaceGeneration; // 12 (monotonic >= 1 per surface allocation / resize)
};
static_assert(sizeof(SurfaceKey) == 20, "SurfaceKey size mismatch");
static_assert(offsetof(SurfaceKey, workerEpoch) == 0, "SurfaceKey workerEpoch offset mismatch");
static_assert(offsetof(SurfaceKey, monitorKey) == 8, "SurfaceKey monitorKey offset mismatch");
static_assert(offsetof(SurfaceKey, surfaceGeneration) == 12, "SurfaceKey surfaceGeneration offset mismatch");

struct RoundlySurfaceTransferV2Payload {
    uint32_t version;           // 0  (kSurfaceV2PayloadVersion = 2)
    uint32_t sizeBytes;         // 4  (60)
    SurfaceKey key;             // 8  (20 B)
    uint32_t flags;             // 28 (0)
    uint64_t transferSerial;    // 32 (monotonic >= 1 per DuplicateHandle allocation)
    uint64_t surfaceHandleValue;// 40 (duplicated DComp surface HANDLE in targetPid)
    uint32_t targetPid;         // 48 (target explorer.exe PID)
    uint32_t widthPx;           // 52
    uint32_t heightPx;          // 56
};
static_assert(sizeof(RoundlySurfaceTransferV2Payload) == 60, "RoundlySurfaceTransferV2Payload size mismatch");
static_assert(offsetof(RoundlySurfaceTransferV2Payload, key) == 8, "SurfaceTransferV2 key offset mismatch");
static_assert(offsetof(RoundlySurfaceTransferV2Payload, transferSerial) == 32, "SurfaceTransferV2 transferSerial offset mismatch");
static_assert(offsetof(RoundlySurfaceTransferV2Payload, surfaceHandleValue) == 40, "SurfaceTransferV2 surfaceHandleValue offset mismatch");

struct RoundlyPresentedSurfacePayload {
    uint32_t version;           // 0  (kSurfaceV2PayloadVersion = 2)
    uint32_t sizeBytes;         // 4  (64)
    SurfaceKey key;             // 8  (20 B)
    uint32_t flags;             // 28 (kPresentedSurfaceAllFlags)
    uint64_t presentCount;      // 32 (monotonic >= 1 per valid Present on this key)
    uint64_t layoutSignature;   // 40 (FNV-1a 64-bit hash of presented RoundlyLayoutFrame geometry)
    uint32_t widthPx;           // 48
    uint32_t heightPx;          // 52
    uint32_t configRevision;    // 56
    uint32_t backdropSource;    // 60 (PresentedBackdropSource)
};
static_assert(sizeof(RoundlyPresentedSurfacePayload) == 64, "RoundlyPresentedSurfacePayload size mismatch");
static_assert(offsetof(RoundlyPresentedSurfacePayload, key) == 8, "PresentedSurface key offset mismatch");
static_assert(offsetof(RoundlyPresentedSurfacePayload, presentCount) == 32, "PresentedSurface presentCount offset mismatch");
static_assert(offsetof(RoundlyPresentedSurfacePayload, layoutSignature) == 40, "PresentedSurface layoutSignature offset mismatch");
static_assert(offsetof(RoundlyPresentedSurfacePayload, backdropSource) == 60, "PresentedSurface backdropSource offset mismatch");
#pragma pack(pop)

inline constexpr uint32_t kAnalysisAllFlags = 0xFFu;
// Bits 0..10 plus v1.2 glass-optics luma flags (1<<11..1<<13).
inline constexpr uint32_t kAppearanceAllFlags = 0x3FFFu;
inline constexpr uint32_t kProfileAllFlags =
    kProfileFlagObservationOnly | kProfileFlagAllowStyleOnHealthy;
inline constexpr uint32_t kSelectorRuleAllFlags =
    kSelectorRuleFlagAutoIdPrefix | kSelectorRuleFlagTypeOrName |
    kSelectorRuleFlagNameOrAutoId | kSelectorRuleFlagAutoIdOrAncestor;

template <size_t N>
inline std::string ipc_fixed_string(const char (&field)[N]) {
    size_t len = 0;
    while (len < N && field[len] != '\0') {
        ++len;
    }
    return std::string(field, len);
}

template <size_t N>
inline bool ipc_fixed_string_terminated(const char (&field)[N]) noexcept {
    return std::memchr(field, '\0', N) != nullptr;
}

inline std::string ipc_fixed_string_n(const char* field, size_t maxLen) {
    if (!field) return {};
    size_t len = 0;
    while (len < maxLen && field[len] != '\0') {
        ++len;
    }
    return std::string(field, len);
}

inline bool ipc_fixed_string_terminated_n(const char* field, size_t maxLen) noexcept {
    return field != nullptr && std::memchr(field, '\0', maxLen) != nullptr;
}

inline bool is_valid_material_params_ipc(const GlassMaterialParams& m) noexcept {
    if (m.material > static_cast<uint32_t>(MaterialKind::Aero7) ||
        m.preferredTier > static_cast<uint32_t>(RenderTier::T3_LiveExact) ||
        m.aeroReflections > 1u) {
        return false;
    }
    return std::isfinite(m.refraction) && std::isfinite(m.edgeWidth) && std::isfinite(m.dispersion) &&
           std::isfinite(m.blur) && std::isfinite(m.saturation) && std::isfinite(m.smoothK) &&
           std::isfinite(m.tintR) && std::isfinite(m.tintG) && std::isfinite(m.tintB) &&
           std::isfinite(m.tintOpacity) && std::isfinite(m.rimDarkening) &&
           std::isfinite(m.specularIntensity) && std::isfinite(m.specularSharpness) &&
           std::isfinite(m.fresnel) && std::isfinite(m.lightDirX) && std::isfinite(m.lightDirY);
}

inline bool is_valid_wallpaper_analysis_payload(const RoundlyWallpaperAnalysisPayload& p) noexcept {
    if (p.version != kAppearancePayloadVersion ||
        p.sizeBytes != sizeof(RoundlyWallpaperAnalysisPayload) ||
        (p.flags & ~kAnalysisAllFlags) != 0u ||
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
        p.stripLumaP10 < 0.0f || p.stripLumaP90 > 1.0f ||
        p.stripLumaP10 > p.stripLumaP50 ||
        p.stripLumaP50 > p.stripLumaP90) {
        return false;
    }
    return true;
}

inline bool is_valid_monitor_appearance_payload(const RoundlyMonitorAppearancePayload& p) noexcept {
    if (p.version != kAppearancePayloadVersion ||
        p.sizeBytes != sizeof(RoundlyMonitorAppearancePayload) ||
        (p.flags & ~kAppearanceAllFlags) != 0u ||
        p.activeState > static_cast<uint32_t>(DynamicStateId::FullscreenApp) ||
        p.effectiveTier > static_cast<uint32_t>(RenderTier::T3_LiveExact) ||
        p.fallbackReason > static_cast<uint32_t>(AppearanceFallbackReason::AnalysisUnavailable) ||
        p.phase > static_cast<uint32_t>(AppearancePhase::Applied) ||
        !is_valid_wallpaper_analysis_payload(p.analysis) ||
        !is_valid_material_params_ipc(p.material)) {
        return false;
    }
    if (!std::isfinite(p.tintR) || !std::isfinite(p.tintG) || !std::isfinite(p.tintB) ||
        !std::isfinite(p.tintOpacity) || !std::isfinite(p.luminosityOpacity) || !std::isfinite(p.noiseOpacity) ||
        !std::isfinite(p.strokeR) || !std::isfinite(p.strokeG) || !std::isfinite(p.strokeB) ||
        !std::isfinite(p.strokeOpacity) || !std::isfinite(p.minBackgroundY) || !std::isfinite(p.maxBackgroundY)) {
        return false;
    }
    if (p.tintR < 0.0f || p.tintR > 1.0f || p.tintG < 0.0f || p.tintG > 1.0f ||
        p.tintB < 0.0f || p.tintB > 1.0f || p.tintOpacity < 0.0f || p.tintOpacity > 1.0f ||
        p.luminosityOpacity < 0.0f || p.luminosityOpacity > 1.0f ||
        p.noiseOpacity < 0.0f || p.noiseOpacity > 1.0f ||
        p.strokeR < 0.0f || p.strokeR > 1.0f || p.strokeG < 0.0f || p.strokeG > 1.0f ||
        p.strokeB < 0.0f || p.strokeB > 1.0f || p.strokeOpacity < 0.0f || p.strokeOpacity > 1.0f ||
        p.minBackgroundY < 0.0f || p.maxBackgroundY > 1.0f) {
        return false;
    }
    if (p.minBackgroundY > p.maxBackgroundY) {
        return false;
    }
    return true;
}

inline bool is_valid_layout_frame_geometry(const RoundlyLayoutFrame& f) noexcept {
    if (f.protocolVersion != 0u && f.protocolVersion != kProtocolVersion) return false;
    if (f.edge > static_cast<uint32_t>(TaskbarEdge::Bottom)) return false;
    if (f.dpi < kMinLayoutDpi || f.dpi > kMaxLayoutDpi) return false;
    if (f.widthPx == 0u || f.widthPx > kMaxLayoutDimensionPx) return false;
    if (f.heightPx == 0u || f.heightPx > kMaxLayoutDimensionPx) return false;
    if (f.shapeCount > kMaxShapes) return false;
    if (!std::isfinite(f.cursorX) || !std::isfinite(f.cursorY)) return false;
    for (uint32_t i = 0; i < f.shapeCount; ++i) {
        const RoundlyShapeRect& s = f.shapes[i];
        if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.w) || !std::isfinite(s.h) ||
            !std::isfinite(s.cornerRadius) || !std::isfinite(s.squircleExp)) {
            return false;
        }
        if (s.w <= 0.0f || s.h <= 0.0f ||
            s.w > static_cast<float>(kMaxLayoutDimensionPx) ||
            s.h > static_cast<float>(kMaxLayoutDimensionPx) ||
            s.x < -1000000.0f || s.x > 1000000.0f ||
            s.y < -1000000.0f || s.y > 1000000.0f ||
            s.cornerRadius < 0.0f || s.cornerRadius > static_cast<float>(kMaxLayoutDimensionPx) ||
            s.squircleExp < 0.0f || s.squircleExp > 64.0f) {
            return false;
        }
    }
    return true;
}

inline bool is_valid_layout_frame_shapes(const RoundlyLayoutFrame& f) noexcept {
    if (f.shapeCount > kMaxShapes) return false;
    for (uint32_t i = 0; i < f.shapeCount; ++i) {
        const RoundlyShapeRect& s = f.shapes[i];
        if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.w) || !std::isfinite(s.h) ||
            !std::isfinite(s.cornerRadius) || !std::isfinite(s.squircleExp)) {
            return false;
        }
    }
    return true;
}

inline bool is_valid_selector_rule_payload(const RoundlySelectorRule& r) noexcept {
    if (r.role > static_cast<uint32_t>(TaskbarNodeRole::TextContent)) return false;
    if ((r.flags & ~kSelectorRuleAllFlags) != 0u) return false;
    return ipc_fixed_string_terminated(r.typePattern) &&
           ipc_fixed_string_terminated(r.namePattern) &&
           ipc_fixed_string_terminated(r.automationId) &&
           ipc_fixed_string_terminated(r.ancestorType) &&
           ipc_fixed_string_terminated(r.ancestorName);
}

inline bool is_valid_selector_profile_payload(const RoundlySelectorProfile& p) noexcept {
    if (p.protocolVersion != kProtocolVersion) return false;
    if (p.ruleCount > kMaxProfileSelectorRules) return false;
    if ((p.flags & ~kProfileAllFlags) != 0u) return false;
    if (p.maxDiagConnection > 64u) return false;
    if (!ipc_fixed_string_terminated(p.profileId) ||
        !ipc_fixed_string_terminated(p.displayName)) {
        return false;
    }
    for (uint32_t i = 0; i < p.ruleCount; ++i) {
        if (!is_valid_selector_rule_payload(p.rules[i])) return false;
    }
    return true;
}

inline bool is_valid_role_health_payload(const RoundlyRoleHealthPayload& p) noexcept {
    if (p.protocolVersion != kProtocolVersion) return false;
    if (p.observationOnly > 1u || p.stylingAllowed > 1u) return false;
    if (!ipc_fixed_string_terminated(p.profileId)) return false;
    return true;
}

inline constexpr bool is_valid_surface_key(const SurfaceKey& k) noexcept {
    return k.workerEpoch != 0ull && k.monitorKey != 0u && k.surfaceGeneration != 0ull;
}

inline constexpr bool surface_keys_equal(const SurfaceKey& a, const SurfaceKey& b) noexcept {
    return a.workerEpoch == b.workerEpoch &&
           a.monitorKey == b.monitorKey &&
           a.surfaceGeneration == b.surfaceGeneration;
}

inline constexpr bool is_valid_presented_backdrop_source(uint32_t src) noexcept {
    return src == static_cast<uint32_t>(PresentedBackdropSource::Wallpaper) ||
           src == static_cast<uint32_t>(PresentedBackdropSource::SolidFallback) ||
           src == static_cast<uint32_t>(PresentedBackdropSource::LiveWindow);
}

inline constexpr bool is_valid_surface_transfer_v2_payload(const RoundlySurfaceTransferV2Payload& p) noexcept {
    return p.version == kSurfaceV2PayloadVersion &&
           p.sizeBytes == sizeof(RoundlySurfaceTransferV2Payload) &&
           (p.flags & ~kSurfaceTransferV2AllFlags) == 0u &&
           is_valid_surface_key(p.key) &&
           p.transferSerial != 0ull &&
           p.surfaceHandleValue != 0ull &&
           p.targetPid != 0u &&
           p.widthPx > 0u && p.widthPx <= kMaxLayoutDimensionPx &&
           p.heightPx > 0u && p.heightPx <= kMaxLayoutDimensionPx;
}

inline constexpr bool is_valid_presented_surface_payload(const RoundlyPresentedSurfacePayload& p) noexcept {
    return p.version == kSurfaceV2PayloadVersion &&
           p.sizeBytes == sizeof(RoundlyPresentedSurfacePayload) &&
           (p.flags & ~kPresentedSurfaceAllFlags) == 0u &&
           (p.flags & kPresentedSurfaceAllFlags) == kPresentedSurfaceAllFlags &&
           is_valid_surface_key(p.key) &&
           p.presentCount != 0ull &&
           p.widthPx > 0u && p.widthPx <= kMaxLayoutDimensionPx &&
           p.heightPx > 0u && p.heightPx <= kMaxLayoutDimensionPx &&
           is_valid_presented_backdrop_source(p.backdropSource);
}

inline constexpr bool is_presented_surface_invalidated(const RoundlyPresentedSurfacePayload& p) noexcept {
    return p.version == kSurfaceV2PayloadVersion &&
           p.sizeBytes == sizeof(RoundlyPresentedSurfacePayload) &&
           (p.flags & kPresentedSurfaceFlagInvalidated) != 0u &&
           (p.flags & ~(kPresentedSurfaceAllFlags | kPresentedSurfaceFlagInvalidated)) == 0u &&
           p.key.workerEpoch != 0ull &&
           p.key.monitorKey != 0u;
}

inline constexpr bool is_valid_presented_surface_wire_payload(const RoundlyPresentedSurfacePayload& p) noexcept {
    return is_valid_presented_surface_payload(p) || is_presented_surface_invalidated(p);
}

inline constexpr RoundlyPresentedSurfacePayload make_invalidated_presented_surface_payload(
    uint64_t workerEpoch,
    uint32_t monitorKey,
    uint64_t surfaceGeneration = 0ull,
    uint64_t presentCount = 0ull) noexcept {
    RoundlyPresentedSurfacePayload p{};
    p.version = kSurfaceV2PayloadVersion;
    p.sizeBytes = static_cast<uint32_t>(sizeof(RoundlyPresentedSurfacePayload));
    p.key = SurfaceKey{ workerEpoch, monitorKey, surfaceGeneration };
    p.flags = kPresentedSurfaceFlagInvalidated;
    p.presentCount = presentCount;
    p.backdropSource = static_cast<uint32_t>(PresentedBackdropSource::None);
    return p;
}

inline constexpr bool is_presented_surface_stale(
    const RoundlyPresentedSurfacePayload& current,
    const RoundlyPresentedSurfacePayload& incoming) noexcept {
    if (incoming.key.monitorKey != current.key.monitorKey) {
        return false;
    }
    if (incoming.key.workerEpoch != current.key.workerEpoch) {
        return false;
    }
    if (incoming.key.surfaceGeneration < current.key.surfaceGeneration) {
        return true;
    }
    if (incoming.key.surfaceGeneration == current.key.surfaceGeneration) {
        if (incoming.presentCount < current.presentCount) {
            return true;
        }
        if (incoming.presentCount == current.presentCount &&
            current.configRevision != 0u &&
            incoming.configRevision != 0u &&
            incoming.configRevision < current.configRevision) {
            return true;
        }
    }
    return false;
}

inline constexpr bool are_surface_v2_records_compatible(
    const SurfaceKey& boundKey,
    uint32_t boundWidthPx,
    uint32_t boundHeightPx,
    const RoundlyPresentedSurfacePayload& presented,
    uint32_t expectedWidthPx = 0u,
    uint32_t expectedHeightPx = 0u) noexcept {
    if (!is_valid_surface_key(boundKey) || !is_valid_presented_surface_payload(presented)) {
        return false;
    }
    if (!surface_keys_equal(boundKey, presented.key)) {
        return false;
    }
    if (boundWidthPx != presented.widthPx || boundHeightPx != presented.heightPx) {
        return false;
    }
    if (expectedWidthPx != 0u && presented.widthPx != expectedWidthPx) {
        return false;
    }
    if (expectedHeightPx != 0u && presented.heightPx != expectedHeightPx) {
        return false;
    }
    return true;
}

inline uint64_t compute_layout_frame_surface_signature(const RoundlyLayoutFrame& f) noexcept {
    uint64_t h = 14695981039346656037ull;
    auto mix_u32 = [&](uint32_t v) noexcept {
        for (int i = 0; i < 4; ++i) {
            h ^= (v >> (i * 8)) & 0xFFu;
            h *= 1099511628211ull;
        }
    };
    auto mix_f32 = [&](float fval) noexcept {
        uint32_t bits = 0u;
        std::memcpy(&bits, &fval, sizeof(bits));
        mix_u32(bits);
    };
    mix_u32(f.monitorIndex);
    mix_u32(f.edge);
    mix_u32(f.dpi);
    mix_u32(f.widthPx);
    mix_u32(f.heightPx);
    const uint32_t count = (f.shapeCount <= kMaxShapes) ? f.shapeCount : kMaxShapes;
    mix_u32(count);
    for (uint32_t i = 0; i < count; ++i) {
        const RoundlyShapeRect& s = f.shapes[i];
        mix_f32(s.x);
        mix_f32(s.y);
        mix_f32(s.w);
        mix_f32(s.h);
        mix_f32(s.cornerRadius);
        mix_f32(s.squircleExp);
        mix_u32(s.groupId);
        mix_u32(s.flags);
    }
    return (h == 0ull) ? 1ull : h;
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
        sddl += L")S:(ML;;NW;;;ME)";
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

inline bool ipc_wait_overlapped_io(
    HANDLE pipe,
    OVERLAPPED& ov,
    ULONGLONG deadline,
    HANDLE stopEvent,
    DWORD& outBytes) noexcept {
    outBytes = 0;
    const ULONGLONG now = GetTickCount64();
    DWORD waitMs = 0;
    if (deadline <= now) {
        CancelIoEx(pipe, &ov);
        DWORD dummy = 0;
        GetOverlappedResult(pipe, &ov, &dummy, TRUE);
        return false;
    }
    const ULONGLONG remaining = deadline - now;
    waitMs = (remaining > 0xFFFFFFFFull) ? INFINITE : static_cast<DWORD>(remaining);
    HANDLE waits[2] = { ov.hEvent, stopEvent };
    const DWORD count = stopEvent ? 2u : 1u;
    const DWORD w = WaitForMultipleObjects(count, waits, FALSE, waitMs);
    if (w == WAIT_OBJECT_0) {
        return GetOverlappedResult(pipe, &ov, &outBytes, FALSE) != FALSE;
    }
    CancelIoEx(pipe, &ov);
    DWORD dummy = 0;
    GetOverlappedResult(pipe, &ov, &dummy, TRUE);
    return false;
}

inline bool ipc_read_exact_overlapped(
    HANDLE pipe,
    void* dst,
    uint32_t bytes,
    HANDLE ioEvent,
    ULONGLONG deadline,
    HANDLE stopEvent = nullptr) noexcept {
    auto* out = static_cast<uint8_t*>(dst);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD rd = 0;
        const BOOL ok = ReadFile(pipe, out + total, bytes - total, &rd, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            if (!ipc_wait_overlapped_io(pipe, ov, deadline, stopEvent, rd)) {
                return false;
            }
        }
        if (rd == 0) {
            return false;
        }
        total += rd;
    }
    return true;
}

inline bool ipc_write_exact_overlapped(
    HANDLE pipe,
    const void* src,
    uint32_t bytes,
    HANDLE ioEvent,
    ULONGLONG deadline,
    HANDLE stopEvent = nullptr) noexcept {
    const auto* in = static_cast<const uint8_t*>(src);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD wr = 0;
        const BOOL ok = WriteFile(pipe, in + total, bytes - total, &wr, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            if (!ipc_wait_overlapped_io(pipe, ov, deadline, stopEvent, wr)) {
                return false;
            }
        }
        if (wr == 0) {
            return false;
        }
        total += wr;
    }
    return true;
}

inline bool ipc_send_message_overlapped(
    HANDLE pipe,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    HANDLE ioEvent,
    ULONGLONG deadline,
    HANDLE stopEvent = nullptr) noexcept {
    if (payloadSize > kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    const RoundlyIpcHeader hdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    if (!ipc_write_exact_overlapped(pipe, &hdr, sizeof(hdr), ioEvent, deadline, stopEvent)) return false;
    if (payloadSize > 0 && !ipc_write_exact_overlapped(pipe, payload, payloadSize, ioEvent, deadline, stopEvent)) {
        return false;
    }
    return true;
}

inline bool ipc_recv_message_overlapped(
    HANDLE pipe,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    HANDLE ioEvent,
    ULONGLONG deadline,
    HANDLE stopEvent = nullptr,
    uint32_t maxPayloadBytes = kMaxIpcPayloadBytes) noexcept {
    if (!ipc_read_exact_overlapped(pipe, &outHdr, sizeof(outHdr), ioEvent, deadline, stopEvent)) return false;
    const bool allowAnyVersion = is_version_agnostic_control_msg(outHdr.type);
    if (outHdr.magic != kIpcMagic ||
        (!allowAnyVersion && outHdr.version != kProtocolVersion) ||
        outHdr.payloadSize > maxPayloadBytes ||
        outHdr.payloadSize > kMaxIpcPayloadBytes) {
        return false;
    }
    try {
        outPayload.resize(outHdr.payloadSize);
    } catch (...) {
        return false;
    }
    if (outHdr.payloadSize > 0 &&
        !ipc_read_exact_overlapped(pipe, outPayload.data(), outHdr.payloadSize, ioEvent, deadline, stopEvent)) {
        return false;
    }
    return true;
}

inline bool ipc_flush_pipe_bounded(HANDLE pipe, HANDLE stopEvent, DWORD timeoutMs) noexcept {
    if (!pipe || pipe == INVALID_HANDLE_VALUE) return false;
    (void)timeoutMs;
    if (stopEvent && WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
        return false;
    }
    // Overlapped WriteFile already commits the framed response into the kernel pipe
    // buffer. Never spawn a per-message OS thread or block the server loop on FlushFileBuffers.
    return true;
}

inline bool ipc_get_named_pipe_client_pid(HANDLE pipe, DWORD& outPid) noexcept {
    outPid = 0;
    if (!pipe || pipe == INVALID_HANDLE_VALUE) return false;
    ULONG pid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &pid) || pid == 0) return false;
    outPid = static_cast<DWORD>(pid);
    return true;
}

inline bool ipc_get_named_pipe_server_pid(HANDLE pipe, DWORD& outPid) noexcept {
    outPid = 0;
    if (!pipe || pipe == INVALID_HANDLE_VALUE) return false;
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &pid) || pid == 0) return false;
    outPid = static_cast<DWORD>(pid);
    return true;
}

inline bool ipc_token_user_sid(HANDLE process, std::vector<uint8_t>& buf, PSID& outSid) noexcept {
    outSid = nullptr;
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return false;
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    if (len == 0) {
        CloseHandle(token);
        return false;
    }
    try {
        buf.resize(len);
    } catch (...) {
        CloseHandle(token);
        return false;
    }
    const BOOL ok = GetTokenInformation(token, TokenUser, buf.data(), len, &len);
    CloseHandle(token);
    if (!ok) return false;
    outSid = reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid;
    return outSid != nullptr;
}

inline bool ipc_process_same_user_and_session(DWORD pid) noexcept {
    if (pid == 0) return false;
    DWORD currentSession = 0;
    DWORD targetSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &currentSession)) return false;
    if (!ProcessIdToSessionId(pid, &targetSession) || targetSession != currentSession) return false;

    HANDLE target = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!target) return false;
    std::vector<uint8_t> curBuf;
    std::vector<uint8_t> targetBuf;
    PSID curSid = nullptr;
    PSID targetSid = nullptr;
    const bool ok = ipc_token_user_sid(GetCurrentProcess(), curBuf, curSid) &&
                    ipc_token_user_sid(target, targetBuf, targetSid) &&
                    curSid != nullptr && targetSid != nullptr &&
                    EqualSid(curSid, targetSid) != FALSE;
    CloseHandle(target);
    return ok;
}

inline std::wstring ipc_process_image_name(DWORD pid) noexcept {
    if (pid == 0) return {};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[1024]{};
    DWORD len = static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]));
    const BOOL ok = QueryFullProcessImageNameW(h, 0, buf, &len);
    CloseHandle(h);
    if (!ok || len == 0) return {};
    std::wstring full(buf, len);
    const size_t pos = full.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? full : full.substr(pos + 1);
}

inline bool ipc_image_name_equals(const std::wstring& name, const wchar_t* expected) noexcept {
    return !name.empty() && expected != nullptr && _wcsicmp(name.c_str(), expected) == 0;
}

enum class IpcPeerRole : uint32_t {
    Unknown = 0,
    Settings = 1,
    Tap = 2,
    Render = 3,
    Daemon = 4
};

enum class IpcExpectedServer : uint32_t {
    Any = 0,
    Daemon = 1,
    Tap = 2,
    Render = 3
};

inline IpcPeerRole ipc_classify_peer_role(DWORD pid) noexcept {
    if (!ipc_process_same_user_and_session(pid)) return IpcPeerRole::Unknown;
    const std::wstring name = ipc_process_image_name(pid);
    if (ipc_image_name_equals(name, L"Roundly.Settings.exe")) return IpcPeerRole::Settings;
    if (ipc_image_name_equals(name, L"explorer.exe")) return IpcPeerRole::Tap;
    if (ipc_image_name_equals(name, L"roundly_render.exe")) return IpcPeerRole::Render;
    if (ipc_image_name_equals(name, L"roundlyd.exe")) return IpcPeerRole::Daemon;
    return IpcPeerRole::Unknown;
}

// Version-agnostic TAP Detach must work across a daemon restart where the new daemon
// has a different PID. Allow either the currently watched daemon PID or any same-user
// process running the daemon image name (roundlyd.exe); all other callers stay rejected.
inline bool ipc_detach_client_allowed(DWORD clientPid, DWORD expectedDaemonPid) noexcept {
    if (clientPid == 0) return false;
    if (expectedDaemonPid != 0 && clientPid == expectedDaemonPid) return true;
    if (!ipc_process_same_user_and_session(clientPid)) return false;
    return ipc_image_name_equals(ipc_process_image_name(clientPid), L"roundlyd.exe");
}

// A live TAP that survived a daemon restart must accept the new daemon PID on Hello.
// Only a same-user/same-session process running the daemon image (roundlyd.exe) may rebind.
inline bool ipc_hello_can_rebind_daemon(DWORD clientPid) noexcept {
    if (clientPid == 0) return false;
    if (!ipc_process_same_user_and_session(clientPid)) return false;
    return ipc_image_name_equals(ipc_process_image_name(clientPid), L"roundlyd.exe");
}

inline bool ipc_role_allowed_for_message(IpcPeerRole role, RoundlyIpcMsgType type) noexcept {
    switch (role) {
        case IpcPeerRole::Settings:
            switch (type) {
                case RoundlyIpcMsgType::Ping:
                case RoundlyIpcMsgType::GetConfig:
                case RoundlyIpcMsgType::SetConfig:
                case RoundlyIpcMsgType::GetStatus:
                case RoundlyIpcMsgType::ResetTaskbar:
                case RoundlyIpcMsgType::ApplyPreset:
                case RoundlyIpcMsgType::ExitSafeMode:
                case RoundlyIpcMsgType::GetMonitorAppearance:
                    return true;
                default:
                    return false;
            }
        case IpcPeerRole::Tap:
            switch (type) {
                case RoundlyIpcMsgType::Ping:
                case RoundlyIpcMsgType::TapHeartbeat:
                case RoundlyIpcMsgType::LogBatch:
                case RoundlyIpcMsgType::RoleHealth:
                case RoundlyIpcMsgType::LayoutUpdate:
                case RoundlyIpcMsgType::SetMonitorAppearance:
                case RoundlyIpcMsgType::MotionCaps:
                case RoundlyIpcMsgType::MotionPlan:
                case RoundlyIpcMsgType::MotionPointer:
                case RoundlyIpcMsgType::SurfaceState:
                    return true;
                default:
                    return false;
            }
        case IpcPeerRole::Render:
            return type == RoundlyIpcMsgType::Ping ||
                   type == RoundlyIpcMsgType::WallpaperAnalysisChanged ||
                   type == RoundlyIpcMsgType::SurfaceState ||
                   type == RoundlyIpcMsgType::PresentedSurface;
        case IpcPeerRole::Daemon:
            return type == RoundlyIpcMsgType::Ping;
        case IpcPeerRole::Unknown:
        default:
            return false;
    }
}

inline bool ipc_verify_server_identity(
    HANDLE pipe,
    IpcExpectedServer expected,
    DWORD expectedPid = 0) noexcept {
    DWORD serverPid = 0;
    if (!ipc_get_named_pipe_server_pid(pipe, serverPid)) return false;
    if (expectedPid != 0 && serverPid != expectedPid) return false;
    if (!ipc_process_same_user_and_session(serverPid)) return false;
    if (expected == IpcExpectedServer::Any) return true;
    const std::wstring name = ipc_process_image_name(serverPid);
    switch (expected) {
        case IpcExpectedServer::Daemon:
            return ipc_image_name_equals(name, L"roundlyd.exe");
        case IpcExpectedServer::Tap:
            return ipc_image_name_equals(name, L"explorer.exe");
        case IpcExpectedServer::Render:
            return ipc_image_name_equals(name, L"roundly_render.exe");
        default:
            return false;
    }
}

inline bool ipc_verify_peer_pid(HANDLE pipe, DWORD expectedPid) noexcept {
    if (expectedPid == 0) return false;
    DWORD clientPid = 0;
    if (!ipc_get_named_pipe_client_pid(pipe, clientPid)) return false;
    if (clientPid != expectedPid) return false;
    return ipc_process_same_user_and_session(clientPid);
}

inline bool ipc_verify_client_same_user_and_session(HANDLE pipe, DWORD* outPid = nullptr) noexcept {
    DWORD clientPid = 0;
    if (!ipc_get_named_pipe_client_pid(pipe, clientPid)) return false;
    if (!ipc_process_same_user_and_session(clientPid)) return false;
    if (outPid) *outPid = clientPid;
    return true;
}

} // namespace roundly
