#pragma once

#include "roundly_types.h"

#include <Windows.h>
#include <sddl.h>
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
#pragma pack(pop)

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
