#include "config_store.h"
#include "ipc_server.h"
#include "profile_loader.h"
#include "roundly_appearance.h"
#include "roundly_ipc.h"
#include "roundly_log.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "state_engine.h"
#include "tray_icon.h"
#include "resource.h"
#include "watchdog.h"

#ifndef ROUNDLY_VERSION_STR
#define ROUNDLY_VERSION_STR "1.0.0.0"
#endif
#ifndef ROUNDLY_VERSION_WSTR
#define ROUNDLY_VERSION_WSTR L"1.0.0.0"
#endif

#include <Windows.h>
#include <WtsApi32.h>
#include <dbt.h>
#include <objbase.h>
#include <shellapi.h>

#pragma comment(lib, "wtsapi32.lib")

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using namespace roundly;
using namespace roundly::daemon;

constexpr const wchar_t* kSingleInstanceMutexName = L"Local\\RoundlyDaemonSingleInstanceMutex";
constexpr const wchar_t* kAutostartRegPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kAutostartValueName = L"Roundly";
constexpr const wchar_t* kDaemonWindowClass = L"RoundlyDaemonHiddenWnd";

constexpr UINT kMsgExplorerExited = WM_APP + 201;
constexpr UINT kMsgRenderExited   = WM_APP + 202;
constexpr UINT kMsgSyncTray       = WM_APP + 203;
constexpr UINT kMsgRequestAttach  = WM_APP + 204;
constexpr UINT kMsgQuitDaemon     = WM_APP + 205;
constexpr UINT kMsgEnsureRender   = WM_APP + 206;
constexpr UINT kMsgEvaluateRenderLifecycle = WM_APP + 207;
constexpr UINT kMsgTruthWatchdogUpdate = WM_APP + 208;
constexpr UINT kMsgRefreshStateEnv     = WM_APP + 209;
constexpr UINT_PTR kRenderRestartTimerId = 0x52454E44u; // "REND"
constexpr UINT_PTR kRenderIdleStopTimerId = 0x5249444Cu; // "RIDL"
constexpr UINT_PTR kTruthWatchdogTimerId = 0x54525554u; // "TRUT"
constexpr UINT_PTR kSessionResumeDebounceTimerId = 0x52534D45u; // "RSME"
constexpr UINT_PTR kWerAttributionTimerId = 0x57455241u; // "WERA"
constexpr UINT_PTR kTopologyDebounceTimerId = 0x544F504Fu; // "TOPO"
constexpr UINT_PTR kRenderReadyReplayTimerId = 0x5252504Cu; // "RRPL"
constexpr UINT kSessionResumeDebounceMs = 300u;
constexpr UINT kTopologyDebounceMs = 200u;
constexpr UINT kRenderReadyReplayMs = 250u;

// GUID_DEVINTERFACE_MONITOR ({E6F07B5F-EE97-4A90-B076-33F57BF4EAA7})
constexpr GUID kGuidDevInterfaceMonitor =
    { 0xe6f07b5f, 0xee97, 0x4a90, { 0xb0, 0x76, 0x33, 0xf5, 0x7b, 0xf4, 0xea, 0xa7 } };

std::atomic<HWND> g_consoleCtrlHwnd{ nullptr };

BOOL WINAPI daemon_console_ctrl_handler(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT) {
        HWND h = g_consoleCtrlHwnd.load(std::memory_order_acquire);
        if (h) {
            PostMessageW(h, kMsgQuitDaemon, 0, 0);
        }
        return TRUE;
    }
    return FALSE;
}

void wait_ms_or_abort(HANDLE abortEvent, DWORD ms) {
    if (ms == 0) return;
    if (abortEvent) {
        WaitForSingleObject(abortEvent, ms);
        return;
    }
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (ev) {
        WaitForSingleObject(ev, ms);
        CloseHandle(ev);
    }
}

using PFN_InitializeXamlDiagnosticsEx = HRESULT(WINAPI*)(
    LPCWSTR endPointName,
    DWORD pid,
    LPCWSTR wszDllXamlDiagnostics,
    LPCWSTR wszTAPDllName,
    CLSID tapClsid,
    LPCWSTR wszInitializationData);

using PFN_RtlGetVersion = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);

std::wstring get_exe_path() {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return (len > 0) ? std::wstring(buf, len) : std::wstring{};
}

std::wstring get_exe_dir() {
    std::wstring path = get_exe_path();
    auto pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

// VD01: obtain the QPC frequency once and pass it explicitly to every motion consumer.
uint64_t query_qpc_frequency_hz() noexcept {
    LARGE_INTEGER freq{};
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        return static_cast<uint64_t>(freq.QuadPart);
    }
    return kMotionQpcHzDefault;
}

DWORD get_taskbar_explorer_pid() {
    HWND hwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!hwnd) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return pid;
}

std::string query_os_build_string() {
    DWORD buildNumber = 0;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto rtlGetVersion = reinterpret_cast<PFN_RtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (rtlGetVersion) {
            RTL_OSVERSIONINFOW vi{};
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (rtlGetVersion(&vi) == 0) {
                buildNumber = vi.dwBuildNumber;
            }
        }
    }

    DWORD ubr = 0;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD type = 0;
        DWORD size = sizeof(ubr);
        RegQueryValueExW(hKey, L"UBR", nullptr, &type, reinterpret_cast<LPBYTE>(&ubr), &size);
        if (buildNumber == 0) {
            wchar_t buildBuf[32]{};
            DWORD bSize = sizeof(buildBuf);
            if (RegQueryValueExW(hKey, L"CurrentBuildNumber", nullptr, &type, reinterpret_cast<LPBYTE>(buildBuf), &bSize) == ERROR_SUCCESS) {
                buildNumber = static_cast<DWORD>(_wtoi(buildBuf));
            }
        }
        RegCloseKey(hKey);
    }

    char out[32]{};
    if (ubr > 0) {
        std::snprintf(out, sizeof(out), "%lu.%lu", static_cast<unsigned long>(buildNumber), static_cast<unsigned long>(ubr));
    } else {
        std::snprintf(out, sizeof(out), "%lu", static_cast<unsigned long>(buildNumber));
    }
    return std::string(out);
}

bool install_autostart() {
    std::wstring exePath = get_exe_path();
    if (exePath.empty()) return false;
    std::wstring cmd = L"\"" + exePath + L"\"";

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kAutostartRegPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
    LONG res = RegSetValueExW(hKey, kAutostartValueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), bytes);
    RegCloseKey(hKey);
    return res == ERROR_SUCCESS;
}

bool uninstall_autostart() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAutostartRegPath, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return true; // Key absent -> already uninstalled
    }
    LONG res = RegDeleteValueW(hKey, kAutostartValueName);
    RegCloseKey(hKey);
    return res == ERROR_SUCCESS || res == ERROR_FILE_NOT_FOUND;
}

void attach_console_if_available() {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* dummy = nullptr;
        freopen_s(&dummy, "CONOUT$", "w", stdout);
        freopen_s(&dummy, "CONOUT$", "w", stderr);
    }
}

int run_self_check() {
    attach_console_if_available();

    bool allOk = true;
    const std::string osBuild = query_os_build_string();

    CurrentUserSecurityAttributes sa;
    const bool aclOk = sa.init();
    allOk = allOk && aclOk;

    HMODULE hWux = LoadLibraryW(L"Windows.UI.Xaml.dll");
    auto pIxde = hWux
        ? reinterpret_cast<PFN_InitializeXamlDiagnosticsEx>(GetProcAddress(hWux, "InitializeXamlDiagnosticsEx"))
        : nullptr;
    const bool ixdeOk = (pIxde != nullptr);
    if (hWux) FreeLibrary(hWux);

    // Pure config serialization round-trip check
    RoundlyConfigSnapshot preset = make_default_config();
    std::string serialized = serialize_config_to_json(preset);
    RoundlyConfigSnapshot parsed{};
    const bool cfgOk = deserialize_config_from_json(serialized, parsed) &&
                       parsed.protocolVersion == kProtocolVersion &&
                       parsed.activePresetIndex == preset.activePresetIndex;
    allOk = allOk && cfgOk;

    // Pure state engine priority check
    StateSignals sig{};
    sig.fullscreenApp = true;
    sig.batterySaver = true;
    sig.maximizedWindow = true;
    const bool stateOk = (resolve_dynamic_state(sig) == DynamicStateId::FullscreenApp);
    allOk = allOk && stateOk;

    const bool dpiOk =
        GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) == DPI_AWARENESS_PER_MONITOR_AWARE;
    allOk = allOk && dpiOk;

    // Windows 11 compatibility profile loading check
    const std::wstring profilesPath = resolve_profiles_json_path(get_exe_dir());
    Win11ProfileDatabase profileDb;
    const bool profilesLoaded = !profilesPath.empty() && load_profiles_from_file(profilesPath, profileDb);
    const OsBuildVersion buildVer = roundly::daemon::parse_os_build_string(osBuild);
    const ProfileSelectionResult selectedProfile = select_profile_for_build(profileDb, buildVer.build, buildVer.ubr);
    const bool profileOk = profilesLoaded && profileDb.profiles.size() >= 4 && selectedProfile.wireProfile.ruleCount > 0;
    allOk = allOk && profileOk;

    // Read-only explorer conflict scan (never injects or modifies explorer)
    DWORD explorerPid = get_taskbar_explorer_pid();
    ConflictInfo conflict = (explorerPid != 0) ? detect_explorer_conflicts(explorerPid) : ConflictInfo{};

    std::printf("Roundly Daemon Self-Check\n");
    std::printf("  OS Build:            %s\n", osBuild.c_str());
    std::printf("  Win11 Profile:       %s (profiles=%zu, observe=%d)\n",
        selectedProfile.selectedProfileId.c_str(),
        profileDb.profiles.size(),
        selectedProfile.observationOnly ? 1 : 0);
    std::printf("  Pipe ACL (SDDL):     %s\n", aclOk ? "OK" : "FAIL");
    std::printf("  IXDE Available:      %s\n", ixdeOk ? "OK" : "MISSING");
    std::printf("  Config JSON:         %s\n", cfgOk ? "OK" : "FAIL");
    std::printf("  State Resolver:      %s\n", stateOk ? "OK" : "FAIL");
    std::printf("  DPI Awareness:       %s\n", dpiOk ? "OK (per-monitor)" : "FAIL (expected per-monitor)");
    std::printf("  Explorer PID:        %lu\n", static_cast<unsigned long>(explorerPid));
    std::printf("  Conflict Detected:   %s%s%s\n",
        conflict.detected ? "YES (" : "NO",
        conflict.detected ? conflict.conflictName.c_str() : "",
        conflict.detected ? ")" : "");
    std::fflush(stdout);

    return allOk ? 0 : 1;
}

int run_detach_tap() {
    if (!WaitNamedPipeW(kTapPipeName, 50) && GetLastError() == ERROR_FILE_NOT_FOUND) {
        std::printf("No live RoundlyTAP pipe found\n");
        std::fflush(stdout);
        return 0;
    }
    RoundlyIpcHeader detachHdr{};
    std::vector<uint8_t> detachPayload;
    const bool sent = ipc_client_request(
        kTapPipeName,
        RoundlyIpcMsgType::Detach,
        nullptr,
        0,
        detachHdr,
        detachPayload,
        3000,
        IpcExpectedServer::Tap);
    if (!sent || detachHdr.type != static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
        std::printf("Failed to detach live RoundlyTAP (sent=%d, respType=%u)\n",
            sent ? 1 : 0, static_cast<unsigned>(detachHdr.type));
        std::fflush(stdout);
        return 1;
    }
    bool gone = false;
    for (int w = 0; w < 50; ++w) {
        if (!WaitNamedPipeW(kTapPipeName, 50) && GetLastError() == ERROR_FILE_NOT_FOUND) {
            gone = true;
            break;
        }
        wait_ms_or_abort(nullptr, 50);
    }
    if (!gone) {
        std::printf("Detach acknowledged but RoundlyTAP pipe did not close in time\n");
        std::fflush(stdout);
        return 1;
    }
    wait_ms_or_abort(nullptr, 250);
    std::printf("Detached live RoundlyTAP\n");
    std::fflush(stdout);
    return 0;
}

uint64_t query_process_creation_epoch() noexcept {
    FILETIME createTime{}, exitTime{}, kernelTime{}, userTime{};
    if (GetProcessTimes(GetCurrentProcess(), &createTime, &exitTime, &kernelTime, &userTime)) {
        const uint64_t t =
            (static_cast<uint64_t>(createTime.dwHighDateTime) << 32) |
            static_cast<uint64_t>(createTime.dwLowDateTime);
        if (t != 0) return t;
    }
    GetSystemTimeAsFileTime(&createTime);
    const uint64_t t =
        (static_cast<uint64_t>(createTime.dwHighDateTime) << 32) |
        static_cast<uint64_t>(createTime.dwLowDateTime);
    return (t != 0) ? t : 1ULL;
}

std::string format_ipc_error_text(const std::vector<uint8_t>& payload) {
    if (payload.empty()) {
        return "none";
    }
    std::string out;
    const size_t limit = (payload.size() < 128u) ? payload.size() : 128u;
    out.reserve(limit);
    for (size_t i = 0; i < limit; ++i) {
        const unsigned char c = payload[i];
        if (c == '\0') break;
        out.push_back((c >= 0x20u && c <= 0x7Eu) ? static_cast<char>(c) : '?');
    }
    return out.empty() ? std::string("none") : out;
}

bool is_untouched_state_rule(const StateRuleOverride& cur, const StateRuleOverride& defRule) noexcept {
    if (cur.enabled != defRule.enabled) {
        return false;
    }
    GlassMaterialParams curMat = cur.material;
    GlassMaterialParams defMat = defRule.material;
    curMat.preferredTier = 0u;
    defMat.preferredTier = 0u;
    detail::sanitize_material_invariants(curMat);
    detail::sanitize_material_invariants(defMat);
    if (!detail::material_optical_approx_eq(curMat, defMat, true, true, true)) {
        return false;
    }

    LayoutGeometryParams curLay = cur.layout;
    LayoutGeometryParams defLay = defRule.layout;
    curLay.clickThroughBetweenIslands = 0u;
    defLay.clickThroughBetweenIslands = 0u;
    curLay.clickThroughBetweenIcons = 0u;
    defLay.clickThroughBetweenIcons = 0u;
    curLay.fittsEdgeExtend = 0u;
    defLay.fittsEdgeExtend = 0u;
    curLay.styleTrayOverflow = 0u;
    defLay.styleTrayOverflow = 0u;
    return detail::layout_approx_eq_flags(curLay, defLay, true);
}

RoundlyConfigSnapshot build_preset_preserving_behavior(
    const RoundlyConfigSnapshot& current,
    const RoundlyConfigSnapshot& targetPreset) noexcept {
    const uint32_t clickIslands = current.baseLayout.clickThroughBetweenIslands;
    const uint32_t clickIcons = current.baseLayout.clickThroughBetweenIcons;
    const uint32_t fittsExtend = current.baseLayout.fittsEdgeExtend;

    RoundlyConfigSnapshot curNormalized = current;
    if (preset_schema(curNormalized.activePresetIndex) <= kPresetSchemaV4) {
        migrate_config_snapshot(curNormalized);
    }
    const DecodedMaterialCode prevMatDec = decode_material_code(curNormalized.activePresetIndex);
    const RoundlyConfigSnapshot prevV4Def = make_material_config(
        prevMatDec.materialId,
        static_cast<LayoutMode>(
            curNormalized.baseLayout.mode <= static_cast<uint32_t>(LayoutMode::IndividualElements)
                ? curNormalized.baseLayout.mode
                : static_cast<uint32_t>(LayoutMode::Islands)),
        prevMatDec.variant,
        prevMatDec.compactPref,
        prevMatDec.adaptiveWallpaperColor);
    const DecodedMaterialCode rawPrevDec = decode_material_code(current.activePresetIndex);
    const RoundlyConfigSnapshot prevLegacyDef = make_material_config(
        rawPrevDec.materialId,
        legacy_preset_default_layout(current.activePresetIndex),
        rawPrevDec.variant,
        rawPrevDec.compactPref,
        false);
    const auto curBaseStates = make_default_states(curNormalized.baseMaterial, curNormalized.baseLayout);

    RoundlyConfigSnapshot updated = targetPreset;
    updated.protocolVersion = kProtocolVersion;
    updated.revision = current.revision + 1u;
    updated.enabled = 1u;

    detail::sanitize_material_invariants(updated.baseMaterial);
    updated.baseLayout.clickThroughBetweenIslands = clickIslands;
    updated.baseLayout.clickThroughBetweenIcons = clickIcons;
    updated.baseLayout.fittsEdgeExtend = fittsExtend;
    updated.baseLayout.styleTrayOverflow = 0u;

    for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
        const StateRuleOverride& curRule = current.states[i];
        const bool untouched =
            is_untouched_state_rule(curRule, prevV4Def.states[i]) ||
            is_untouched_state_rule(curRule, prevLegacyDef.states[i]) ||
            is_untouched_state_rule(curRule, curBaseStates[i]);
        if (untouched) {
            updated.states[i] = targetPreset.states[i];
            updated.states[i].layout.clickThroughBetweenIslands = clickIslands;
            updated.states[i].layout.clickThroughBetweenIcons = clickIcons;
            updated.states[i].layout.fittsEdgeExtend = fittsExtend;
        } else {
            updated.states[i] = curRule;
        }
        detail::sanitize_material_invariants(updated.states[i].material);
        updated.states[i].layout.styleTrayOverflow = 0u;
    }
    return updated;
}

class RoundlyDaemonApp {
public:
    explicit RoundlyDaemonApp(bool tryMode = false)
        : exeDir_(get_exe_dir()),
          configStore_(default_config_path()),
          watchdog_(default_roundly_data_dir()),
          osBuild_(query_os_build_string()),
          daemonEpoch_(query_process_creation_epoch()),
          coordinator_(daemonEpoch_),
          qpcHz_(query_qpc_frequency_hz()),
          tryMode_(tryMode) {}

    ~RoundlyDaemonApp() {
        shutdown();
    }

    int run(HINSTANCE hInst) {
        if (tryMode_) {
            attach_console_if_available();
            SetConsoleCtrlHandler(&daemon_console_ctrl_handler, TRUE);
        }

        // 1. Single-instance mutex with CurrentUser ACL
        if (!mutexSecAttrs_.init()) {
            return 2;
        }
        singleInstanceMutex_ = CreateMutexW(&mutexSecAttrs_.sa, TRUE, kSingleInstanceMutexName);
        if (!singleInstanceMutex_ || GetLastError() == ERROR_ALREADY_EXISTS) {
            if (singleInstanceMutex_) {
                CloseHandle(singleInstanceMutex_);
                singleInstanceMutex_ = nullptr;
            }
            return 0;
        }
        shutdownEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        // 1b. Install crash handlers & rotating logger (out-of-process only)
        const std::wstring dataDir = roundly::log::resolve_data_dir();
        roundly::log::install_crash_handlers(dataDir + L"\\dumps", L"roundlyd");
        if (!roundly::log::global_logger().start(dataDir + L"\\logs", L"roundlyd")) {
            serviceDegraded_ = true;
        }
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Info,
            "daemon",
            std::string("roundlyd started (ver=") + ROUNDLY_VERSION_STR + ", build=" + osBuild_ +
                ", packaged=" + (is_packaged_process() ? "1" : "0") + ")");

        // 2. Load configuration, Win11 XAML compatibility profile, and initialize watchdog (Safe Mode check)
        const std::wstring profilesPath = resolve_profiles_json_path(exeDir_);
        const OsBuildVersion buildVer = roundly::daemon::parse_os_build_string(osBuild_);
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (tryMode_) {
                // --try safe preview: strictly in-memory config & watchdog, never touch disk state.
                configStore_.set_read_only(true);
                watchdog_.set_read_only(true);
                config_ = make_try_mode_config();
            } else {
                const size_t cleanedTmp = configStore_.cleanup_orphaned_temp_files();
                if (cleanedTmp > 0u) {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Info,
                        "daemon",
                        "Cleaned " + std::to_string(cleanedTmp) + " orphaned config temp file(s)");
                }
                std::wstring quarantinedPath;
                const ConfigLoadStatus loadStatus = configStore_.load_or_recover(config_, &quarantinedPath);
                if (loadStatus == ConfigLoadStatus::Missing) {
                    config_ = make_default_config();
                    configStore_.save(config_);
                } else if (loadStatus == ConfigLoadStatus::Recovered) {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Warn,
                        "daemon",
                        "Corrupt/zero-byte config.json quarantined and recovered cleanly");
                } else if (loadStatus == ConfigLoadStatus::Error) {
                    config_ = make_default_config();
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Warn,
                        "daemon",
                        "config.json could not be loaded; using in-memory defaults");
                } else if (loadStatus == ConfigLoadStatus::Migrated) {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Info,
                        "daemon",
                        "config.json migrated and persisted with pre-migration backup");
                } else if (loadStatus == ConfigLoadStatus::FutureSchema) {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Warn,
                        "daemon",
                        "config.json uses a newer schema; loaded without rewriting");
                }
            }
            const bool loadedDb = !profilesPath.empty() && load_profiles_from_file(profilesPath, profileDb_);
            activeProfile_ = select_profile_for_build(profileDb_, buildVer.build, buildVer.ubr);
            if (!loadedDb) {
                serviceDegraded_ = true;
                roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "daemon",
                    "win11_profiles.json not loaded; using built-in observation profile");
            } else {
                roundly::log::global_logger().log(
                    activeProfile_.supported ? roundly::log::LogLevel::Info : roundly::log::LogLevel::Warn,
                    "daemon",
                    "Selected profile '" + activeProfile_.selectedProfileId + "' (build=" +
                        std::to_string(buildVer.build) + "." + std::to_string(buildVer.ubr) +
                        ", exact=" + (activeProfile_.matchedExactProfile ? "1" : "0") +
                        ", observe=" + (activeProfile_.observationOnly ? "1" : "0") +
                        ", supported=" + (activeProfile_.supported ? "1" : "0") + "): " +
                        activeProfile_.reason);
            }
            if (!watchdog_.initialize()) {
                serviceDegraded_ = true;
                roundly::log::global_logger().log(roundly::log::LogLevel::Error, "daemon",
                    "watchdog initialization failed; recovery state may be unavailable");
            }
            // initialize() reports recovery-state setup success; Safe Mode state is separate.
            const std::vector<uint32_t> activeMonitorKeys = query_active_monitor_keys();
            if (!activeMonitorKeys.empty()) {
                coordinator_.set_known_monitor_keys(activeMonitorKeys);
            } else {
                serviceDegraded_ = true;
                roundly::log::global_logger().log(roundly::log::LogLevel::Error, "daemon",
                    "monitor enumeration returned no active displays; appearance routing is degraded");
            }
            status_.protocolVersion = kProtocolVersion;
            status_.daemonPid = GetCurrentProcessId();
            status_.safeModeActive = watchdog_.is_safe_mode() ? 1u : 0u;
            status_.appliedRevision = config_.revision;
            strncpy_s(status_.osBuild, sizeof(status_.osBuild), osBuild_.c_str(), _TRUNCATE);
        }

        // 3. Create hidden top-level window (NOT HWND_MESSAGE so TaskbarCreated and WM_POWERBROADCAST are delivered)
        if (!create_hidden_window(hInst)) {
            shutdown();
            return 3;
        }
        register_session_and_power_notifications();
        if (tryMode_) {
            g_consoleCtrlHwnd.store(hwnd_, std::memory_order_release);
        }

        // 4. Start asynchronous IPC dispatch workers (keep fast motion IPC off slow appearance/surface retries)
        start_dispatch_worker();
        start_motion_dispatch_worker();

        // 5. Start Named Pipe IPC server (kDaemonPipeName)
        if (!start_ipc_server()) {
            // F2/P1-1C: log the Win32 error from the failed CreateNamedPipeW so fast
            // daemon restarts (<500ms) no longer exit silently with code 4.
            const DWORD ipcErr = ipcServer_.last_start_error();
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Error,
                "daemon",
                "[ERR] Failed to start daemon IPC server (CreateNamedPipeW error=" +
                    std::to_string(ipcErr) + ")");
            shutdown();
            return 4;
        }

        // 6. Initialize Tray Icon (orthogonal Material-First controls)
        TrayCallbacks trayCb{};
        trayCb.onOpenSettings = [this]() { launch_settings_app(exeDir_); };
        trayCb.onSelectMaterial = [this](uint32_t materialId) { apply_material_from_tray(materialId); };
        trayCb.onSelectLayoutMode = [this](uint32_t layoutMode) { apply_layout_from_tray(layoutMode); };
        trayCb.onToggleAdaptiveColor = [this](bool adaptive) { toggle_adaptive_color_from_tray(adaptive); };
        trayCb.onSelectMotionProfile = [this](uint32_t profile) { apply_motion_profile_from_tray(profile); };
        trayCb.onToggleEnabled = [this]() { toggle_enabled(); };
        trayCb.onResetTaskbar = [this]() { reset_taskbar(); };
        trayCb.onExitSafeMode = [this]() { exit_safe_mode(); };
        trayCb.onExit = [this]() {
            if (hwnd_) PostMessageW(hwnd_, kMsgQuitDaemon, 0, 0);
        };
        trayCb.onQueryMenuState = [this]() { return build_tray_state(); };
        if (!tray_.create(hwnd_, std::move(trayCb), build_tray_state())) {
            serviceDegraded_ = true;
            roundly::log::global_logger().log(roundly::log::LogLevel::Error, "daemon",
                "tray icon initialization failed; tray controls are unavailable");
        }

        // 7. Start event-driven state monitor (zero timer polling)
        stateMonitor_.start(
            hwnd_,
            [this](const StateSignals& signals, DynamicStateId state) {
                on_state_changed(signals, state);
            },
            [this]() {
                DWORD newPid = get_taskbar_explorer_pid();
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    coordinator_.on_explorer_session_changed();
                    reset_surface_truth_state_locked();
                    if (explorer_pid_transition_requires_reattach(status_.explorerPid, newPid)) {
                        // D01: a new explorer PID invalidates any previous attach state immediately.
                        status_.tapAttached = 0;
                        status_.explorerPid = newPid;
                    }
                    motionRouter_.reset_connection();
                    motionRouter_.note_peer_ready(MotionPeer::Tap);
                    pointerMailbox_.reset();
                }
                update_truth_watchdog_timer();
                enqueue_motion_caps_if_needed();
                tray_.on_taskbar_created();
                if (hwnd_) PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
            },
            [this]() {
                DispatchItem item{};
                item.kind = DispatchKind::NotifyWallpaperChanged;
                enqueue_dispatch(item);
            });

        // 8. Initial attachment to explorer.exe + start render helper if available
        PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);

        // 9. Message loop
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        shutdown();
        return 0;
    }

private:
    static LRESULT CALLBACK wnd_proc_static(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        RoundlyDaemonApp* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<RoundlyDaemonApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<RoundlyDaemonApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            return self->wnd_proc(hwnd, msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void register_session_and_power_notifications() {
        if (!hwnd_) return;
        wtsSessionNotifyRegistered_ =
            (WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION) != FALSE);
        consoleDisplayNotify_ = RegisterPowerSettingNotification(
            hwnd_, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
        sessionDisplayNotify_ = RegisterPowerSettingNotification(
            hwnd_, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
        suspendResumeNotify_ = RegisterSuspendResumeNotification(
            hwnd_, DEVICE_NOTIFY_WINDOW_HANDLE);
        DEV_BROADCAST_DEVICEINTERFACE_W devFilter{};
        devFilter.dbcc_size = sizeof(devFilter);
        devFilter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        devFilter.dbcc_classguid = kGuidDevInterfaceMonitor;
        monitorDeviceNotify_ = RegisterDeviceNotificationW(
            hwnd_, &devFilter, DEVICE_NOTIFY_WINDOW_HANDLE);
    }

    void unregister_session_and_power_notifications() {
        if (hwnd_ && sessionResumeTimerActive_) {
            KillTimer(hwnd_, kSessionResumeDebounceTimerId);
            sessionResumeTimerActive_ = false;
        }
        if (hwnd_ && topologyDebounceTimerActive_) {
            KillTimer(hwnd_, kTopologyDebounceTimerId);
            topologyDebounceTimerActive_ = false;
        }
        if (hwnd_ && renderReadyReplayTimerActive_) {
            KillTimer(hwnd_, kRenderReadyReplayTimerId);
            renderReadyReplayTimerActive_ = false;
        }
        if (monitorDeviceNotify_) {
            UnregisterDeviceNotification(monitorDeviceNotify_);
            monitorDeviceNotify_ = nullptr;
        }
        if (suspendResumeNotify_) {
            UnregisterSuspendResumeNotification(suspendResumeNotify_);
            suspendResumeNotify_ = nullptr;
        }
        if (sessionDisplayNotify_) {
            UnregisterPowerSettingNotification(sessionDisplayNotify_);
            sessionDisplayNotify_ = nullptr;
        }
        if (consoleDisplayNotify_) {
            UnregisterPowerSettingNotification(consoleDisplayNotify_);
            consoleDisplayNotify_ = nullptr;
        }
        if (wtsSessionNotifyRegistered_ && hwnd_) {
            WTSUnRegisterSessionNotification(hwnd_);
            wtsSessionNotifyRegistered_ = false;
        }
    }

    void apply_session_power_transition(const char* reason, bool triggerResumeIfActive) {
        bool pausedNow = false;
        const uint64_t nowMs = query_unbiased_time_ms();
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            pausedNow = sessionPowerState_.is_paused();
            if (pausedNow) {
                surfaceTruthWatchdog_.set_paused(true, nowMs);
            }
        }
        if (pausedNow) {
            if (hwnd_ && sessionResumeTimerActive_) {
                KillTimer(hwnd_, kSessionResumeDebounceTimerId);
                sessionResumeTimerActive_ = false;
            }
            apply_truth_watchdog_timer_state();
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Info,
                "daemon",
                std::string("Session/power paused (") + reason + "); watchdog frozen and recovery suppressed");
            return;
        }
        if (triggerResumeIfActive && hwnd_ && !shuttingDown_.load(std::memory_order_acquire)) {
            if (SetTimer(hwnd_, kSessionResumeDebounceTimerId, kSessionResumeDebounceMs, nullptr) != 0) {
                sessionResumeTimerActive_ = true;
            } else {
                on_session_resume_debounced();
            }
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Info,
                "daemon",
                std::string("Session/power resume signal (") + reason + "); scheduled 300ms debounced resync");
        }
    }

    void on_session_resume_debounced() {
        if (hwnd_ && sessionResumeTimerActive_) {
            KillTimer(hwnd_, kSessionResumeDebounceTimerId);
            sessionResumeTimerActive_ = false;
        }
        if (shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        const uint64_t nowMs = query_unbiased_time_ms();
        const std::vector<uint32_t> activeKeys = query_active_monitor_keys();
        bool stillPaused = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            stillPaused = sessionPowerState_.is_paused();
            if (stillPaused) {
                return;
            }
            if (!activeKeys.empty()) {
                coordinator_.set_known_monitor_keys(activeKeys);
                sceneCache_.prune_to_known_monitors(activeKeys);
                surfaceTruthWatchdog_.prune_to_known_monitors(activeKeys);
                motionRouter_.prune_to_known_monitors(activeKeys);
            }
            coordinator_.on_explorer_session_changed();
            coordinator_.clear_all_t1_fallbacks();
            surfaceTruthWatchdog_.set_paused(false, nowMs);
            surfaceTruthWatchdog_.clear_all_t1_fallbacks();
            motionRouter_.reset_connection();
            capsBackoff_.reset_all();
            pointerMailbox_.reset();
            renderConfigGate_.invalidate();
            resetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        cleanup_all_pending_surface_ownership();
        stateMonitor_.refresh();
        enqueue_effective_config_push();
        replay_effective_layout_all_monitors();
        enqueue_motion_caps_if_needed();
        apply_truth_watchdog_timer_state();
        schedule_render_lifecycle_eval();
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Info,
            "daemon",
            "Session/power debounced resync completed (activeMonitors=" +
                std::to_string(activeKeys.size()) + ")");
    }

    void schedule_topology_sync_debounced() {
        if (!hwnd_ || shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        if (SetTimer(hwnd_, kTopologyDebounceTimerId, kTopologyDebounceMs, nullptr) != 0) {
            topologyDebounceTimerActive_ = true;
        } else {
            on_topology_sync_debounced();
        }
    }

    void on_topology_sync_debounced() {
        if (hwnd_ && topologyDebounceTimerActive_) {
            KillTimer(hwnd_, kTopologyDebounceTimerId);
            topologyDebounceTimerActive_ = false;
        }
        if (shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        const std::vector<uint32_t> activeKeys = query_active_monitor_keys();
        if (activeKeys.empty()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            coordinator_.set_known_monitor_keys(activeKeys);
            sceneCache_.prune_to_known_monitors(activeKeys);
            surfaceTruthWatchdog_.prune_to_known_monitors(activeKeys);
            motionRouter_.prune_to_known_monitors(activeKeys);
        }
        std::vector<PendingSurfaceOwnership> prunedPending;
        {
            std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
            for (auto it = pendingSurfaceOwnership_.begin(); it != pendingSurfaceOwnership_.end();) {
                if (it->first != 0u &&
                    std::find(activeKeys.begin(), activeKeys.end(), it->first) == activeKeys.end()) {
                    prunedPending.push_back(it->second);
                    it = pendingSurfaceOwnership_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (const auto& item : prunedPending) {
            cancel_surface_transfer(item);
        }
        apply_truth_watchdog_timer_state();
        schedule_render_lifecycle_eval();
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Info,
            "daemon",
            "Monitor topology sync completed (activeMonitors=" +
                std::to_string(activeKeys.size()) +
                ", prunedPendingSurfaces=" + std::to_string(prunedPending.size()) + ")");
    }

    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (tray_.handle_window_message(msg, wParam, lParam)) {
            return 0;
        }
        if (msg == WM_WTSSESSION_CHANGE) {
            bool triggerResume = false;
            const char* reason = nullptr;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                switch (wParam) {
                    case WTS_SESSION_LOCK:
                        sessionPowerState_.sessionLocked = true;
                        reason = "WTS_SESSION_LOCK";
                        break;
                    case WTS_SESSION_UNLOCK:
                        sessionPowerState_.sessionLocked = false;
                        triggerResume = true;
                        reason = "WTS_SESSION_UNLOCK";
                        break;
                    case WTS_REMOTE_DISCONNECT:
                        sessionPowerState_.rdpDisconnected = true;
                        reason = "WTS_REMOTE_DISCONNECT";
                        break;
                    case WTS_CONSOLE_DISCONNECT:
                        sessionPowerState_.rdpDisconnected = true;
                        reason = "WTS_CONSOLE_DISCONNECT";
                        break;
                    case WTS_REMOTE_CONNECT:
                        sessionPowerState_.rdpDisconnected = false;
                        triggerResume = true;
                        reason = "WTS_REMOTE_CONNECT";
                        break;
                    case WTS_CONSOLE_CONNECT:
                        sessionPowerState_.rdpDisconnected = false;
                        triggerResume = true;
                        reason = "WTS_CONSOLE_CONNECT";
                        break;
                    default:
                        break;
                }
            }
            if (reason) {
                apply_session_power_transition(reason, triggerResume);
            }
            return 0;
        }
        if (msg == WM_POWERBROADCAST) {
            if (wParam == PBT_APMSUSPEND) {
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    sessionPowerState_.suspended = true;
                }
                apply_session_power_transition("PBT_APMSUSPEND", false);
            } else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    sessionPowerState_.suspended = false;
                    sessionPowerState_.displayOff = false;
                }
                apply_session_power_transition(
                    wParam == PBT_APMRESUMEAUTOMATIC ? "PBT_APMRESUMEAUTOMATIC" : "PBT_APMRESUMESUSPEND",
                    true);
            } else if (wParam == PBT_POWERSETTINGCHANGE && lParam != 0) {
                const auto* pbs = reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
                const bool isConsoleDisplay = IsEqualGUID(pbs->PowerSetting, GUID_CONSOLE_DISPLAY_STATE);
                const bool isSessionDisplay = IsEqualGUID(pbs->PowerSetting, GUID_SESSION_DISPLAY_STATUS);
                if ((isConsoleDisplay || isSessionDisplay) && pbs->DataLength >= sizeof(DWORD)) {
                    DWORD displayState = 1u;
                    std::memcpy(&displayState, pbs->Data, sizeof(DWORD));
                    const bool isOff = (displayState == 0u);
                    const bool isRemoteSession = (GetSystemMetrics(SM_REMOTESESSION) != 0);
                    // In an active RDP session, physical console display power-off does not mean
                    // the remote session display is off; rely on GUID_SESSION_DISPLAY_STATUS.
                    if (isConsoleDisplay && isRemoteSession) {
                        return 0;
                    }
                    bool changed = false;
                    {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        if (isSessionDisplay) {
                            hasSessionDisplayStatus_ = true;
                        }
                        if (isConsoleDisplay && hasSessionDisplayStatus_) {
                            changed = false;
                        } else if (sessionPowerState_.displayOff != isOff) {
                            sessionPowerState_.displayOff = isOff;
                            changed = true;
                        }
                    }
                    if (changed) {
                        apply_session_power_transition(
                            isOff ? "DisplayOff" : "DisplayOn",
                            !isOff);
                    }
                }
            }
        }
        if (msg == WM_DISPLAYCHANGE) {
            schedule_topology_sync_debounced();
            apply_session_power_transition("WM_DISPLAYCHANGE", true);
        }
        if (msg == WM_DEVICECHANGE) {
            if (wParam == DBT_DEVICEARRIVAL ||
                wParam == DBT_DEVICEREMOVECOMPLETE ||
                wParam == DBT_DEVNODES_CHANGED) {
                schedule_topology_sync_debounced();
            }
            return TRUE;
        }
        if (stateMonitor_.handle_window_message(msg, wParam, lParam)) {
            return 0;
        }

        switch (msg) {
            case kMsgExplorerExited:
                on_explorer_exited(static_cast<uint64_t>(wParam), static_cast<DWORD>(lParam));
                return 0;
            case kMsgRenderExited:
                on_render_exited();
                return 0;
            case kMsgSyncTray:
                tray_.update_state(build_tray_state());
                return 0;
            case kMsgRequestAttach:
                attach_to_explorer_and_render();
                return 0;
            case kMsgEnsureRender:
                ensure_render_ready_and_replay_layout();
                return 0;
            case kMsgEvaluateRenderLifecycle:
                evaluate_render_lifecycle();
                return 0;
            case kMsgTruthWatchdogUpdate:
                apply_truth_watchdog_timer_state();
                return 0;
            case kMsgRefreshStateEnv:
                stateMonitor_.refresh();
                return 0;
            case kMsgQuitDaemon:
                DestroyWindow(hwnd);
                return 0;
            case WM_TIMER:
                if (wParam == kRenderRestartTimerId) {
                    on_render_restart_timer();
                    return 0;
                }
                if (wParam == kRenderIdleStopTimerId) {
                    on_render_idle_timer();
                    return 0;
                }
                if (wParam == kTruthWatchdogTimerId) {
                    on_truth_watchdog_tick();
                    return 0;
                }
                if (wParam == kSessionResumeDebounceTimerId) {
                    on_session_resume_debounced();
                    return 0;
                }
                if (wParam == kTopologyDebounceTimerId) {
                    on_topology_sync_debounced();
                    return 0;
                }
                if (wParam == kWerAttributionTimerId) {
                    on_delayed_wer_attribution_timer();
                    return 0;
                }
                if (wParam == kRenderReadyReplayTimerId) {
                    if (hwnd_ && renderReadyReplayTimerActive_) {
                        KillTimer(hwnd_, kRenderReadyReplayTimerId);
                        renderReadyReplayTimerActive_ = false;
                    }
                    if (!shuttingDown_.load(std::memory_order_acquire) &&
                        renderWorkerActive_.load(std::memory_order_acquire)) {
                        enqueue_motion_caps_if_needed();
                        replay_effective_layout_all_monitors();
                        // Single bounded follow-up replay if the newly spawned worker was still
                        // opening its IPC pipe on the first 250ms tick.
                        bool stillUnconverged = false;
                        {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            stillUnconverged = surfaceTruthWatchdog_.any_unconverged();
                        }
                        if (stillUnconverged && renderReadyReplayAttempts_ < 2u && hwnd_) {
                            ++renderReadyReplayAttempts_;
                            if (SetTimer(hwnd_, kRenderReadyReplayTimerId, kRenderReadyReplayMs, nullptr) != 0) {
                                renderReadyReplayTimerActive_ = true;
                            }
                        }
                    }
                    return 0;
                }
                return DefWindowProcW(hwnd, msg, wParam, lParam);
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }

    bool create_hidden_window(HINSTANCE hInst) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &RoundlyDaemonApp::wnd_proc_static;
        wc.hInstance = hInst;
        wc.lpszClassName = kDaemonWindowClass;
        RegisterClassExW(&wc);

        hwnd_ = CreateWindowExW(
            0,
            kDaemonWindowClass,
            L"Roundly Daemon",
            WS_OVERLAPPED,
            0, 0, 0, 0,
            nullptr,
            nullptr,
            hInst,
            this);
        return hwnd_ != nullptr;
    }

    bool start_ipc_server() {
        DaemonIpcHandlers h{};
        h.authorizeClient = [this](DWORD clientPid, uint32_t msgType) {
            const IpcPeerRole role = ipc_classify_peer_role(clientPid);
            if (role == IpcPeerRole::Unknown) {
                return false;
            }
            if (!ipc_role_allowed_for_message(role, static_cast<RoundlyIpcMsgType>(msgType))) {
                return false;
            }
            if (role == IpcPeerRole::Tap) {
                DWORD expectedExplorerPid = 0;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    expectedExplorerPid = status_.explorerPid;
                }
                if (expectedExplorerPid != 0 && clientPid != expectedExplorerPid) {
                    return false;
                }
            }
            return true;
        };
        h.onGetConfig = [this]() {
            std::lock_guard<std::mutex> lock(stateMutex_);
            return config_;
        };
        h.onSetConfig = [this](const RoundlyConfigSnapshot& nextCfg) {
            bool needsRender = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                RoundlyConfigSnapshot normalized = nextCfg;
                normalized.protocolVersion = kProtocolVersion;
                if (normalized.revision == 0) normalized.revision = 1;
                const uint32_t preSchema = preset_schema(normalized.activePresetIndex);
                if (preSchema <= kPresetSchemaV4) {
                    migrate_config_snapshot(normalized);
                }
                if (!validate_config_snapshot(normalized)) {
                    return false;
                }
                if (normalized.revision <= config_.revision) {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Warn,
                        "daemon",
                        "Rejected stale SetConfig revision (" + std::to_string(normalized.revision) +
                            " <= current " + std::to_string(config_.revision) + ")");
                    return false;
                }
                if (!configStore_.save(normalized)) {
                    return false;
                }
                config_ = normalized;
                status_.appliedRevision = config_.revision;
                needsRender = compute_render_needed_locked();
                reset_surface_truth_state_locked();
            }
            update_truth_watchdog_timer();
            enqueue_effective_config_push();
            if (needsRender) {
                request_render_recovery("SetConfig");
            }
            if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            return true;
        };
        h.onGetStatus = [this]() {
            // Zero-stall: O(1) copy under stateMutex_, zero IPC calls, never wakes lazy render worker.
            std::lock_guard<std::mutex> lock(stateMutex_);
            return status_;
        };
        h.onResetTaskbar = [this]() {
            return reset_taskbar();
        };
        h.onApplyPreset = [this](uint32_t presetIdx) {
            return apply_preset(presetIdx);
        };
        h.onLayoutUpdate = [this](const RoundlyLayoutFrame& frame) {
            if (frame.monitorIndex != 0) {
                const std::vector<uint32_t> activeKeys = query_active_monitor_keys();
                if (!activeKeys.empty()) {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    coordinator_.set_known_monitor_keys(activeKeys);
                }
                if (frame.monitorIndex >= 64u &&
                    std::find(activeKeys.begin(), activeKeys.end(), frame.monitorIndex) == activeKeys.end()) {
                    return false;
                }
            }
            DispatchItem item{};
            item.kind = DispatchKind::ForwardLayout;
            item.layout = frame;
            enqueue_dispatch(item);

            // R14-W2: cache every valid layout frame so a started/restarted render worker
            // always receives the full scene replay (independent of TAP layout dedup).
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                sceneCache_.note_layout_frame(frame);
            }

            if (frame.monitorIndex != 0) {
                bool needSync = false;
                bool sizeChanged = false;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    sizeChanged = coordinator_.note_layout_frame(frame.monitorIndex, frame.widthPx, frame.heightPx);
                    const bool canPush = (status_.safeModeActive == 0 && status_.conflictDetected == 0);
                    if (canPush) {
                        needSync = !coordinator_.has_analysis(frame.monitorIndex);
                    } else {
                        sizeChanged = false;
                    }
                }
                if (needSync) {
                    DispatchItem syncItem{};
                    syncItem.kind = DispatchKind::SyncMonitorAnalysis;
                    syncItem.monitorKey = frame.monitorIndex;
                    enqueue_dispatch(syncItem);
                } else if (sizeChanged) {
                    DispatchItem pushItem{};
                    pushItem.kind = DispatchKind::PushMonitorAppearance;
                    pushItem.monitorKey = frame.monitorIndex;
                    enqueue_dispatch(pushItem);
                }
            }
            return true;
        };
        h.onTransferSurfaceHandle = [this](const RoundlySurfaceTransferPayload& payload) {
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                coordinator_.mark_surface_transferred(payload.monitorIndex, true);
            }
            DispatchItem item{};
            item.kind = DispatchKind::ForwardSurface;
            item.surface = payload;
            enqueue_dispatch(item);
            return true;
        };
        h.onTapHeartbeat = [this](uint32_t explorerPid) {
            bool attachTransition = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                // D03: verify marker deletion on disk; if it remains, crash-loop protection stays armed.
                if (!watchdog_.clear_injection_marker()) {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Warn,
                        "daemon",
                        "TAP heartbeat received but injection marker could not be removed; crash-loop marker remains");
                }
                const bool wasAttached = (status_.tapAttached != 0);
                const uint32_t prevPid = status_.explorerPid;
                status_.tapAttached = 1;
                if (explorerPid != 0) {
                    status_.explorerPid = explorerPid;
                }
                attachTransition = !wasAttached || (explorerPid != 0 && prevPid != explorerPid);
                if (attachTransition) {
                    coordinator_.on_explorer_session_changed();
                    reset_surface_truth_state_locked();
                    motionRouter_.reset_connection();
                    pointerMailbox_.reset();
                    // A fresh or restarted TAP starts with the default disabled config, so the
                    // dedupe gate must be reset before the attach push below.
                    effectiveConfigGate_.reset_for_attach();
                }
                // Heartbeat is a TAP readiness signal: bounded caps retry if not negotiated yet.
                motionRouter_.note_peer_ready(MotionPeer::Tap);
            }
            if (attachTransition) {
                update_truth_watchdog_timer();
                enqueue_selector_profile_push();
                enqueue_effective_config_push();
                // D02: TAP readiness must not skip render worker readiness/recovery (early heartbeat path).
                if (hwnd_) PostMessageW(hwnd_, kMsgEnsureRender, 0, 0);
                // D01: ensure explorer watch is registered for the PID reported by the live TAP.
                if (hwnd_) PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
                if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            }
            enqueue_motion_caps_if_needed();
            return true;
        };
        h.onExitSafeMode = [this]() {
            return exit_safe_mode();
        };
        h.onLogBatch = [](const std::string& batch) {
            roundly::log::global_logger().log_raw_batch("tap", batch);
        };
        h.onRoleHealth = [this](const RoundlyRoleHealthPayload& health) {
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lastRoleHealth_ = health;
                hasRoleHealth_ = true;
            }
            roundly::log::global_logger().log(
                (health.observationOnly != 0 && health.stylingAllowed == 0)
                    ? roundly::log::LogLevel::Warn
                    : roundly::log::LogLevel::Info,
                "daemon",
                std::string("TAP RoleHealth profile=") + ipc_fixed_string(health.profileId) +
                    " found=" + std::to_string(health.foundRoleMask) +
                    " critical=" + std::to_string(health.criticalRoleMask) +
                    " nodes=" + std::to_string(health.totalNodesSeen) +
                    " observe=" + std::to_string(health.observationOnly) +
                    " allowStyle=" + std::to_string(health.stylingAllowed));
            return true;
        };
        h.onSetMonitorAppearance = [this](const RoundlyMonitorAppearancePayload& appearance) {
            AppliedAppearanceAction act{};
            bool postBindPresentNudge = false;
            RoundlyLayoutFrame nudgeFrame{};
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                act = coordinator_.on_tap_applied(appearance);
                if (act.accepted) {
                    const bool surfaceReady = (appearance.flags & kAppearanceSurfaceReady) != 0u;
                    const bool exactTier =
                        appearance.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact) ||
                        appearance.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact);
                    if (exactTier && surfaceReady) {
                        coordinator_.clear_t1_fallback(act.monitorKey);
                        surfaceTruthWatchdog_.clear_t1_fallback(act.monitorKey);
                        // Ensure at least one Present() occurs AFTER TAP binds the DComp surface
                        // handle (fixes blank DWM swapchain when adopting an already-warm worker).
                        if (tapSurfaceReadyMonitors_.insert(act.monitorKey).second &&
                            sceneCache_.layout_frame(act.monitorKey, nudgeFrame)) {
                            postBindPresentNudge = true;
                        }
                    } else if (!surfaceReady) {
                        tapSurfaceReadyMonitors_.erase(act.monitorKey);
                    }
                    // R14-W2: TAP Applied confirmation feeds the surface-truth watchdog
                    // (converged when effectiveTier == desired && kAppearanceSurfaceReady).
                    surfaceTruthWatchdog_.note_tap_applied(
                        act.monitorKey,
                        appearance.effectiveTier,
                        surfaceReady,
                        query_unbiased_time_ms());
                }
                if (act.accepted &&
                    (act.monitorKey == coordinator_.primary_monitor_key() ||
                     coordinator_.primary_monitor_key() == 0)) {
                    status_.activeRenderTier = appearance.effectiveTier;
                    status_.lastRenderGpuMs = appearance.analysis.startupGpuMs;
                    if ((appearance.analysis.flags & kAnalysisLive) != 0u) {
                        status_.liveWallpaperDetected = 1u;
                    }
                }
            }
            update_truth_watchdog_timer();
            if (postBindPresentNudge) {
                DispatchItem layoutItem{};
                layoutItem.kind = DispatchKind::ForwardLayout;
                layoutItem.monitorKey = act.monitorKey;
                layoutItem.layout = nudgeFrame;
                enqueue_dispatch(layoutItem);
            }
            if (act.rerouteMonitorToT2) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "WallpaperBackdropBrush unavailable on monitor=" + std::to_string(act.monitorKey) +
                        " rev=" + std::to_string(appearance.configRevision) +
                        " serial=" + std::to_string(appearance.serial) +
                        "; falling back once to T2 microtexture");
                DispatchItem rerouteItem{};
                rerouteItem.kind = DispatchKind::PushMonitorAppearance;
                rerouteItem.monitorKey = act.monitorKey;
                enqueue_dispatch(rerouteItem);
            } else if (act.retrySurfaceTransfer) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "TAP reported SurfaceUnavailable on monitor=" + std::to_string(act.monitorKey) +
                        " rev=" + std::to_string(appearance.configRevision) +
                        " serial=" + std::to_string(appearance.serial) +
                        "; scheduling single bounded surface transfer retry");
                DispatchItem retryItem{};
                retryItem.kind = DispatchKind::PushMonitorAppearance;
                retryItem.monitorKey = act.monitorKey;
                enqueue_dispatch(retryItem);
            }
            if (act.rerouteMonitorToT2 || act.retrySurfaceTransfer) {
                schedule_render_lifecycle_eval();
            }
            return act.accepted;
        };
        h.onWallpaperAnalysisChanged = [this](const RoundlyWallpaperAnalysisChangedPayload& changed) {
            const bool removed = (changed.changeFlags & kWallpaperMonitorRemoved) != 0u;
            const bool surfacePresented = (changed.changeFlags & kWallpaperSurfacePresented) != 0u;
            const bool surfaceInvalidated = (changed.changeFlags & kWallpaperSurfaceInvalidated) != 0u;
            // R14-W2 / S2-03: pure surface-presented or surface-invalidated wakeups carry
            // no wallpaper image/layout/live/device change and must not churn analysis.
            const uint32_t nonSurfaceFlags =
                changed.changeFlags & ~(kWallpaperSurfacePresented | kWallpaperSurfaceInvalidated);
            const bool onlySurfaceEvent = (surfacePresented || surfaceInvalidated) && (nonSurfaceFlags == 0u);
            std::vector<uint32_t> targets;
            bool needConfigPush = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (!removed && !onlySurfaceEvent) {
                    coordinator_.mark_analysis_dirty(changed.monitorKey, changed.generation);
                }
                if (!removed) {
                    // D04: expand wildcard key 0 into concrete known/analyzed monitor keys.
                    targets = coordinator_.analysis_sync_targets(changed.monitorKey);
                } else {
                    targets.push_back(changed.monitorKey);
                }
                if (targets.empty()) {
                    targets.push_back(changed.monitorKey);
                }
                // Render worker analysis event is a readiness signal for late-started worker.
                motionRouter_.note_peer_ready(MotionPeer::Render);
                needConfigPush = !onlySurfaceEvent && !renderConfigGate_.hasPushed;
            }
            if (!onlySurfaceEvent) {
                if ((changed.changeFlags & kWallpaperLiveChanged) != 0u && hwnd_) {
                    PostMessageW(hwnd_, kMsgRefreshStateEnv, 0, 0);
                }
                {
                    std::lock_guard<std::mutex> lock(dispatchMutex_);
                    analysisRetryTracker_.cancel_for_monitor(changed.monitorKey, changed.monitorKey == 0);
                    for (uint32_t key : targets) {
                        analysisRetryTracker_.cancel_for_monitor(key, changed.monitorKey == 0);
                    }
                }
                for (uint32_t key : targets) {
                    DispatchItem item{};
                    item.monitorKey = key;
                    item.retryAttempt = 0;
                    item.kind = removed
                        ? DispatchKind::RemoveMonitorAppearance
                        : DispatchKind::SyncMonitorAnalysis;
                    enqueue_dispatch(item);
                }
            }
            if (surfaceInvalidated || removed) {
                for (uint32_t key : targets) {
                    if (key == 0u) continue;
                    enqueue_tap_surface_invalidation(key, changed.workerEpoch, 0ull);
                }
            }
            if (surfacePresented) {
                // R14-W2: valid Present wakeup -> query the render worker
                // (GetPresentedSurface) and forward PresentedSurface to TAP.
                for (uint32_t key : targets) {
                    DispatchItem item{};
                    item.kind = DispatchKind::SyncPresentedSurface;
                    item.monitorKey = key;
                    enqueue_dispatch(item);
                }
            }
            if (needConfigPush) {
                enqueue_effective_config_push();
            }
            if (!onlySurfaceEvent) {
                enqueue_motion_caps_if_needed();
                schedule_render_lifecycle_eval();
            }
            return true;
        };
        h.onGetMonitorAppearance = [this](
                                       const RoundlyMonitorQueryPayload& query,
                                       RoundlyMonitorAppearancePayload& outAppearance,
                                       std::string& outError) {
            const uint32_t osPrimary = query_primary_monitor_key();
            std::lock_guard<std::mutex> lock(stateMutex_);
            return coordinator_.query_monitor_appearance(query.monitorKey, osPrimary, outAppearance, outError);
        };
        h.onMotionPlan = [this](
                             const RoundlyMotionPlanHeader& header,
                             const std::vector<RoundlyMotionPlanRecord>& records) {
            LARGE_INTEGER counter{};
            QueryPerformanceCounter(&counter);
            const uint64_t nowQpc = static_cast<uint64_t>(counter.QuadPart);
            const size_t payloadBytes = sizeof(header) + records.size() * sizeof(RoundlyMotionPlanRecord);
            MotionRouteDecision decision{};
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                decision = motionRouter_.route_plan(
                    header,
                    records.empty() ? nullptr : records.data(),
                    payloadBytes,
                    nowQpc,
                    qpcHz_);
            }
            if (!decision.accepted) {
                if (decision.reason == MotionRejectReason::NoCaps) {
                    // Bounded reprobe via capsBackoff_: never bypass backoff on NoCaps storms.
                    bool needRecovery = false;
                    bool probeRender = false;
                    bool logWarn = false;
                    const bool renderDown = !renderWorkerActive_.load(std::memory_order_acquire);
                    const uint64_t nowTick = GetTickCount64();
                    {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        const MotionPeerCapsState rc = motionRouter_.peer_caps(MotionPeer::Render);
                        const bool renderCapsStale = !rc.negotiated && !rc.queryFailed;
                        if (renderDown || renderCapsStale) {
                            logWarn = capsBackoff_.should_log_warn(MotionPeer::Render, nowTick);
                            if (capsBackoff_.try_arm_retry(MotionPeer::Render, nowTick)) {
                                motionRouter_.note_peer_ready(MotionPeer::Render);
                                needRecovery = renderDown;
                                probeRender = true;
                            }
                        } else {
                            const MotionPeerCapsState tc = motionRouter_.peer_caps(MotionPeer::Tap);
                            const bool canRetry = !tc.negotiated && !tc.queryFailed;
                            if (canRetry && capsBackoff_.try_arm_retry(MotionPeer::Tap, nowTick)) {
                                motionRouter_.note_peer_ready(MotionPeer::Tap);
                                probeRender = true;
                            }
                            logWarn = capsBackoff_.should_log_warn(MotionPeer::Render, nowTick);
                        }
                    }
                    if (needRecovery) {
                        request_render_recovery("MotionPlanNoCaps");
                    } else if (probeRender) {
                        enqueue_motion_caps_if_needed();
                    }
                    if (logWarn) {
                        roundly::log::global_logger().log(
                            roundly::log::LogLevel::Warn,
                            "daemon",
                            "MotionPlan rejected (NoCaps mon=" + std::to_string(header.monitorKey) +
                                " gen=" + std::to_string(header.generation) +
                                " reprobe=" + (probeRender ? "1" : "0") + ")");
                    }
                }
                return false; // peer keeps existing LayoutUpdate fallback
            }
            DispatchItem item{};
            item.kind = DispatchKind::ForwardMotionPlan;
            item.motionPlanBytes = motion_encode_plan(
                header,
                records.empty() ? nullptr : records.data());
            enqueue_motion_dispatch(item);
            return true;
        };
        h.onMotionPointer = [this](const RoundlyMotionPointerPayload& pointer) {
            bool wake = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                const MotionRouteDecision decision = motionRouter_.route_pointer(pointer);
                if (!decision.accepted) {
                    return false;
                }
                wake = pointerMailbox_.post(pointer);
            }
            if (wake) {
                DispatchItem item{};
                item.kind = DispatchKind::ForwardMotionPointer;
                item.monitorKey = pointer.monitorKey;
                enqueue_motion_dispatch(item);
            }
            return true;
        };
        h.onSurfaceState = [this](const RoundlySurfaceStatePayload& state) {
            LARGE_INTEGER counter{};
            QueryPerformanceCounter(&counter);
            const uint64_t nowQpc = static_cast<uint64_t>(counter.QuadPart);
            MotionRouteDecision decision{};
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                // R14-W2: Ready commits only after TAP Acks the forward, so a failed
                // delivery never loses Ready permanently to DuplicateReady.
                const bool requireDeliveryConfirm =
                    static_cast<SurfaceStateKind>(state.state) == SurfaceStateKind::Ready;
                decision = motionRouter_.route_surface_state(state, nowQpc, qpcHz_, requireDeliveryConfirm);
            }
            if (!decision.accepted) {
                return false;
            }
            if (!decision.forward) {
                return true;
            }
            DispatchItem item{};
            item.kind = DispatchKind::ForwardSurfaceState;
            item.surfaceState = state;
            enqueue_motion_dispatch(item);
            return true;
        };
        return ipcServer_.start(kDaemonPipeName, std::move(h));
    }

    void negotiate_motion_caps() {
        auto queryPeer = [this](const wchar_t* pipeName, MotionPeer peer) {
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (!motionRouter_.should_query_caps(peer)) {
                    return;
                }
                if (peer == MotionPeer::Tap && status_.tapAttached == 0u) {
                    motionRouter_.note_peer_not_ready(peer);
                    return;
                }
            }
            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            const IpcExpectedServer expectedServer =
                peer == MotionPeer::Render ? IpcExpectedServer::Render : IpcExpectedServer::Tap;
            if (peer == MotionPeer::Render && !renderWorkerActive_.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> lock(stateMutex_);
                motionRouter_.note_peer_not_ready(peer);
                return;
            }
            const bool transportOk =
                outboundIpcPool_.request(pipeName, RoundlyIpcMsgType::MotionCaps, nullptr, 0, hdr, payload, 120, expectedServer);
            if (!transportOk) {
                // Peer not listening yet (worker still starting): not incompatible, bounded retry later.
                std::lock_guard<std::mutex> lock(stateMutex_);
                motionRouter_.note_peer_not_ready(peer);
                return;
            }
            const bool ok = hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                payload.size() == sizeof(RoundlyMotionCapsPayload);
            RoundlyMotionCapsPayload caps{};
            if (ok) {
                std::memcpy(&caps, payload.data(), sizeof(caps));
            }
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                motionRouter_.note_peer_caps(peer, ok, caps);
                if (ok && is_valid_motion_caps_payload(caps)) {
                    capsBackoff_.reset_peer(peer);
                }
            }
            if (!ok || !is_valid_motion_caps_payload(caps)) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    std::string("MotionCaps query failed (peer=") +
                        (peer == MotionPeer::Render ? "render" : "tap") +
                        ", hdrType=" + std::to_string(hdr.type) +
                        ", bytes=" + std::to_string(payload.size()) + ")");
            }
        };
        queryPeer(kRenderPipeName, MotionPeer::Render);
        queryPeer(kTapPipeName, MotionPeer::Tap);
    }

    void handle_motion_delivery_failure(MotionPeer peer, const char* kindName) {
        const uint64_t nowTick = GetTickCount64();
        bool reprobe = false;
        bool logWarn = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            motionRouter_.note_delivery_failure(peer);
            reprobe = capsBackoff_.try_arm_retry(peer, nowTick);
            if (reprobe) {
                motionRouter_.note_peer_ready(peer);
            }
            logWarn = capsBackoff_.should_log_warn(peer, nowTick);
        }
        if (logWarn) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Warn,
                "daemon",
                std::string("Motion IPC delivery failed (kind=") + kindName +
                    ", peer=" + (peer == MotionPeer::Render ? "render" : "tap") +
                    ", reprobe=" + (reprobe ? "1" : "0") + ")");
        }
        if (reprobe) {
            enqueue_motion_caps_if_needed();
        }
    }

    void enqueue_motion_caps_if_needed() {
        bool need = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            need = motionRouter_.should_query_caps(MotionPeer::Render) ||
                   motionRouter_.should_query_caps(MotionPeer::Tap);
        }
        if (!need) {
            return;
        }
        DispatchItem capsItem{};
        capsItem.kind = DispatchKind::NegotiateMotionCaps;
        uint32_t ignoredWake = 0;
        {
            std::lock_guard<std::mutex> lock(motionDispatchMutex_);
            for (const auto& existing : motionDispatchQueue_) {
                if (existing.kind == DispatchKind::NegotiateMotionCaps) {
                    return;
                }
            }
            motionDispatchQueue_.enqueue(capsItem, &ignoredWake);
        }
        motionDispatchCv_.notify_one();
    }

    void start_motion_dispatch_worker() {
        motionDispatchStop_.store(false, std::memory_order_release);
        motionDispatchWorker_ = std::thread([this]() {
            while (true) {
                DispatchItem item{};
                bool gotItem = false;
                {
                    std::unique_lock<std::mutex> lock(motionDispatchMutex_);
                    while (true) {
                        if (motionDispatchStop_.load(std::memory_order_acquire) && motionDispatchQueue_.empty()) {
                            break;
                        }
                        if (!motionDispatchQueue_.empty()) {
                            motionDispatchQueue_.pop_front(item);
                            gotItem = true;
                            break;
                        }
                        motionDispatchCv_.wait(lock);
                    }
                }
                if (!gotItem) {
                    break;
                }

                const uint64_t epochAtDequeue = resetEpoch_.load(std::memory_order_acquire);
                RoundlyIpcHeader respHdr{};
                std::vector<uint8_t> respPayload;
                switch (item.kind) {
                    case DispatchKind::NegotiateMotionCaps:
                        negotiate_motion_caps();
                        break;
                    case DispatchKind::ForwardMotionPlan: {
                        if (item.motionPlanBytes.empty() ||
                            resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) {
                            break;
                        }
                        if (!renderWorkerActive_.load(std::memory_order_acquire)) {
                            handle_motion_delivery_failure(MotionPeer::Render, "MotionPlan");
                            break;
                        }
                        const bool sent = outboundIpcPool_.request(
                            kRenderPipeName,
                            RoundlyIpcMsgType::MotionPlan,
                            item.motionPlanBytes.data(),
                            static_cast<uint32_t>(item.motionPlanBytes.size()),
                            respHdr,
                            respPayload,
                            150,
                            IpcExpectedServer::Render);
                        if (!sent) {
                            // Transport failure (broken pipe / timeout): bounded reprobe.
                            handle_motion_delivery_failure(MotionPeer::Render, "MotionPlan");
                        } else if (respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            capsBackoff_.reset_peer(MotionPeer::Render);
                        }
                        // Protocol rejection (MsgType::Error, e.g. stale/expired plan) MUST NOT
                        // wipe renderCaps_ or reset capsBackoff_.
                        break;
                    }
                    case DispatchKind::ForwardMotionPointer: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) {
                            break;
                        }
                        RoundlyMotionPointerPayload batch[MotionPointerMailbox::kMaxDrainPerWake]{};
                        uint32_t count = 0u;
                        {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            count = pointerMailbox_.take_batch(
                                item.monitorKey,
                                batch,
                                MotionPointerMailbox::kMaxDrainPerWake);
                            if (count > 0u && pointerMailbox_.has_pending(item.monitorKey)) {
                                DispatchItem wakeItem{};
                                wakeItem.kind = DispatchKind::ForwardMotionPointer;
                                wakeItem.monitorKey = item.monitorKey;
                                uint32_t ignoredWake = 0;
                                {
                                    std::lock_guard<std::mutex> dlock(motionDispatchMutex_);
                                    motionDispatchQueue_.enqueue(wakeItem, &ignoredWake);
                                }
                                motionDispatchCv_.notify_one();
                            }
                        }
                        if (count == 0u) {
                            break;
                        }
                        if (!renderWorkerActive_.load(std::memory_order_acquire)) {
                            {
                                std::lock_guard<std::mutex> lock(stateMutex_);
                                pointerMailbox_.drop_monitor(item.monitorKey);
                            }
                            handle_motion_delivery_failure(MotionPeer::Render, "MotionPointer");
                            break;
                        }
                        bool transportFailed = false;
                        for (uint32_t i = 0; i < count; ++i) {
                            if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) {
                                break;
                            }
                            const bool sent = outboundIpcPool_.request(
                                kRenderPipeName,
                                RoundlyIpcMsgType::MotionPointer,
                                &batch[i],
                                sizeof(batch[i]),
                                respHdr,
                                respPayload,
                                50,
                                IpcExpectedServer::Render);
                            if (!sent) {
                                transportFailed = true;
                                break;
                            }
                            // Protocol Error on a single pointer sample does not drop caps.
                        }
                        if (transportFailed) {
                            {
                                std::lock_guard<std::mutex> lock(stateMutex_);
                                pointerMailbox_.drop_monitor(item.monitorKey);
                            }
                            handle_motion_delivery_failure(MotionPeer::Render, "MotionPointer");
                        }
                        break;
                    }
                    case DispatchKind::ForwardSurfaceState: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) {
                            break;
                        }
                        const SurfaceStateKind kind =
                            static_cast<SurfaceStateKind>(item.surfaceState.state);
                        const bool toRender = (kind == SurfaceStateKind::Prepare ||
                                               kind == SurfaceStateKind::Released);
                        const wchar_t* targetPipe = toRender ? kRenderPipeName : kTapPipeName;
                        const IpcExpectedServer targetServer = toRender
                            ? IpcExpectedServer::Render
                            : IpcExpectedServer::Tap;
                        if (toRender && !renderWorkerActive_.load(std::memory_order_acquire)) {
                            handle_motion_delivery_failure(MotionPeer::Render, "SurfaceState");
                            break;
                        }
                        const bool sent = outboundIpcPool_.request(
                            targetPipe,
                            RoundlyIpcMsgType::SurfaceState,
                            &item.surfaceState,
                            sizeof(item.surfaceState),
                            respHdr,
                            respPayload,
                            150,
                            targetServer);
                        const bool delivered = sent &&
                            respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
                        if (kind == SurfaceStateKind::Ready && !toRender) {
                            // R14-W2: commit the Ready only when TAP Acked the forward;
                            // on failure roll back so a retry forwards cleanly.
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            if (delivered) {
                                motionRouter_.confirm_surface_ready_delivered(
                                    item.surfaceState.monitorKey,
                                    item.surfaceState.transitionId);
                            } else {
                                motionRouter_.note_surface_ready_delivery_failed(
                                    item.surfaceState.monitorKey,
                                    item.surfaceState.transitionId);
                            }
                        }
                        // Only transport failure wipes peer caps; protocol Error keeps caps intact.
                        if (!sent) {
                            const MotionPeer peer = toRender ? MotionPeer::Render : MotionPeer::Tap;
                            handle_motion_delivery_failure(peer, "SurfaceState");
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
        });
    }

    void stop_motion_dispatch_worker() {
        {
            std::lock_guard<std::mutex> lock(motionDispatchMutex_);
            motionDispatchStop_.store(true, std::memory_order_release);
        }
        motionDispatchCv_.notify_all();
        if (motionDispatchWorker_.joinable()) {
            motionDispatchWorker_.join();
        }
    }

    void enqueue_motion_dispatch(const DispatchItem& item) {
        uint32_t evictedWakeMonitor = 0;
        {
            std::lock_guard<std::mutex> lock(motionDispatchMutex_);
            motionDispatchQueue_.enqueue(item, &evictedWakeMonitor);
        }
        if (evictedWakeMonitor != 0) {
            bool needWake = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                needWake = pointerMailbox_.rearm_wake(evictedWakeMonitor);
            }
            if (needWake) {
                DispatchItem wakeItem{};
                wakeItem.kind = DispatchKind::ForwardMotionPointer;
                wakeItem.monitorKey = evictedWakeMonitor;
                uint32_t ignoredWake = 0;
                {
                    std::lock_guard<std::mutex> lock(motionDispatchMutex_);
                    motionDispatchQueue_.enqueue(wakeItem, &ignoredWake);
                }
            }
        }
        motionDispatchCv_.notify_one();
    }

    void start_dispatch_worker() {
        dispatchStop_.store(false, std::memory_order_release);
        dispatchWorker_ = std::thread([this]() {
            while (true) {
                DispatchItem item{};
                bool gotItem = false;
                {
                    std::unique_lock<std::mutex> lock(dispatchMutex_);
                    while (true) {
                        const uint64_t curEpoch = resetEpoch_.load(std::memory_order_acquire);
                        const auto now = std::chrono::steady_clock::now();
                        auto pushDue = [&](MonitorAnalysisRetryTracker& tracker, DispatchKind kind) {
                            auto due = tracker.pop_due(curEpoch, now);
                            for (const auto& [dueKey, nextAttempt] : due) {
                                DispatchItem retryItem{};
                                retryItem.kind = kind;
                                retryItem.monitorKey = dueKey;
                                retryItem.retryAttempt = nextAttempt;
                                dispatchQueue_.enqueue(retryItem);
                            }
                        };
                        pushDue(analysisRetryTracker_, DispatchKind::SyncMonitorAnalysis);

                        if (dispatchStop_.load(std::memory_order_acquire) && dispatchQueue_.empty()) {
                            break;
                        }
                        if (!dispatchQueue_.empty()) {
                            dispatchQueue_.pop_front(item);
                            gotItem = true;
                            break;
                        }

                        auto nextDue = analysisRetryTracker_.next_due_time(curEpoch);
                        if (nextDue.has_value()) {
                            dispatchCv_.wait_until(lock, *nextDue);
                        } else {
                            dispatchCv_.wait(lock);
                        }
                    }
                }
                if (!gotItem) {
                    break;
                }

                const uint64_t epochAtDequeue = resetEpoch_.load(std::memory_order_acquire);
                RoundlyIpcHeader respHdr{};
                std::vector<uint8_t> respPayload;
                switch (item.kind) {
                    case DispatchKind::PushConfig: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        const bool renderActive = renderWorkerActive_.load(std::memory_order_acquire);
                        const bool renderSent = renderActive && outboundIpcPool_.request(kRenderPipeName, RoundlyIpcMsgType::SetConfig, &item.config, sizeof(item.config), respHdr, respPayload, 500, IpcExpectedServer::Render);
                        const bool renderAck = renderSent && respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
                        {
                            // Track render config push state independently from effectiveConfigGate_
                            // so a render-only push or failure never clobbers a pending TAP attach push.
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            if (renderAck) {
                                renderConfigGate_.mark_pushed(item.config);
                            } else {
                                renderConfigGate_.invalidate();
                            }
                        }
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        if (!item.renderOnly) {
                            const bool tapSent = outboundIpcPool_.request(kTapPipeName, RoundlyIpcMsgType::SetConfig, &item.config, sizeof(item.config), respHdr, respPayload, 500, IpcExpectedServer::Tap);
                            const bool tapAck = tapSent && respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
                            if (!tapAck) {
                                std::lock_guard<std::mutex> lock(stateMutex_);
                                if (status_.tapAttached != 0) {
                                    effectiveConfigGate_.invalidate();
                                }
                            }
                        }
                        break;
                    }
                    case DispatchKind::PushSelectorProfile:
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        outboundIpcPool_.request(kTapPipeName, RoundlyIpcMsgType::SetSelectorProfile, &item.selectorProfile, sizeof(item.selectorProfile), respHdr, respPayload, 500, IpcExpectedServer::Tap);
                        break;
                    case DispatchKind::ForwardLayout:
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        if (!renderWorkerActive_.load(std::memory_order_acquire)) break;
                        outboundIpcPool_.request(kRenderPipeName, RoundlyIpcMsgType::LayoutUpdate, &item.layout, sizeof(item.layout), respHdr, respPayload, 500, IpcExpectedServer::Render);
                        break;
                    case DispatchKind::ForwardSurface:
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        outboundIpcPool_.request(kTapPipeName, RoundlyIpcMsgType::TransferSurfaceHandle, &item.surface, sizeof(item.surface), respHdr, respPayload, 500, IpcExpectedServer::Tap);
                        break;
                    case DispatchKind::NotifyWallpaperChanged: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        if (!renderWorkerActive_.load(std::memory_order_acquire)) break;
                        outboundIpcPool_.request(kRenderPipeName, RoundlyIpcMsgType::WallpaperChanged, nullptr, 0, respHdr, respPayload, 500, IpcExpectedServer::Render);
                        break;
                    }
                    case DispatchKind::SyncMonitorAnalysis: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        if (item.retryAttempt > 0u) {
                            bool needsSync = false;
                            {
                                std::lock_guard<std::mutex> lock(stateMutex_);
                                needsSync = coordinator_.needs_analysis_sync(item.monitorKey);
                            }
                            if (!needsSync) {
                                std::lock_guard<std::mutex> lock(dispatchMutex_);
                                analysisRetryTracker_.cancel_for_monitor(item.monitorKey, item.monitorKey != 0);
                                break;
                            }
                        }

                        RoundlyMonitorQueryPayload query{};
                        query.version = kAppearancePayloadVersion;
                        query.sizeBytes = sizeof(query);
                        query.monitorKey = item.monitorKey;

                        const bool renderActive = renderWorkerActive_.load(std::memory_order_acquire);
                        if (!renderActive) {
                            schedule_render_lifecycle_eval();
                        }
                        const bool ok =
                            renderActive &&
                            outboundIpcPool_.request(
                                kRenderPipeName,
                                RoundlyIpcMsgType::GetWallpaperAnalysis,
                                &query,
                                sizeof(query),
                                respHdr,
                                respPayload,
                                500,
                                IpcExpectedServer::Render) &&
                            respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack) &&
                            respPayload.size() == sizeof(RoundlyWallpaperAnalysisPayload);

                        if (!ok) {
                            if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue ||
                                dispatchStop_.load(std::memory_order_acquire)) {
                                break;
                            }
                            bool needsSync = false;
                            {
                                std::lock_guard<std::mutex> lock(stateMutex_);
                                needsSync = coordinator_.needs_analysis_sync(item.monitorKey);
                            }
                            if (needsSync && render_needed_now()) {
                                std::lock_guard<std::mutex> lock(dispatchMutex_);
                                analysisRetryTracker_.schedule_retry(
                                    item.monitorKey,
                                    epochAtDequeue,
                                    item.retryAttempt + 1u,
                                    std::chrono::steady_clock::now());
                            }
                            break;
                        }
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;

                        RoundlyWallpaperAnalysisPayload analysis{};
                        std::memcpy(&analysis, respPayload.data(), sizeof(analysis));
                        if (!analysis_response_matches_request(item.monitorKey, analysis.monitorKey)) {
                            // D04: reject a response whose monitor key does not match the explicit request.
                            if (!dispatchStop_.load(std::memory_order_acquire)) {
                                bool needsSync = false;
                                {
                                    std::lock_guard<std::mutex> lock(stateMutex_);
                                    needsSync = coordinator_.needs_analysis_sync(item.monitorKey);
                                }
                                if (needsSync) {
                                    std::lock_guard<std::mutex> lock(dispatchMutex_);
                                    analysisRetryTracker_.schedule_retry(
                                        item.monitorKey,
                                        epochAtDequeue,
                                        item.retryAttempt + 1u,
                                        std::chrono::steady_clock::now());
                                }
                            }
                            break;
                        }
                        const uint32_t osPrimary = query_primary_monitor_key();
                        bool recorded = false;
                        bool isPrimary = false;
                        bool stillDirty = false;
                        {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            isPrimary = analysis_response_is_primary(
                                analysis.monitorKey,
                                item.monitorKey,
                                coordinator_.primary_monitor_key(),
                                osPrimary);
                            recorded = coordinator_.record_wallpaper_analysis(analysis, isPrimary);
                            stillDirty = coordinator_.needs_analysis_sync(analysis.monitorKey);
                            if (recorded) {
                                status_.lastRenderGpuMs = analysis.startupGpuMs;
                                if ((analysis.flags & kAnalysisLive) != 0u) {
                                    status_.liveWallpaperDetected = 1u;
                                }
                                surfaceTruthWatchdog_.note_analysis_progress(
                                    analysis.monitorKey,
                                    analysis.generation,
                                    query_unbiased_time_ms());
                            }
                        }
                        {
                            std::lock_guard<std::mutex> lock(dispatchMutex_);
                            if (!stillDirty) {
                                analysisRetryTracker_.cancel_for_monitor(item.monitorKey, false);
                                analysisRetryTracker_.cancel_for_monitor(
                                    analysis.monitorKey,
                                    isPrimary || item.monitorKey == 0);
                            } else if (!dispatchStop_.load(std::memory_order_acquire)) {
                                analysisRetryTracker_.schedule_retry(
                                    item.monitorKey,
                                    epochAtDequeue,
                                    item.retryAttempt + 1u,
                                    std::chrono::steady_clock::now());
                            }
                        }
                        if (recorded && !stillDirty && resetEpoch_.load(std::memory_order_acquire) == epochAtDequeue) {
                            execute_push_monitor_appearance(analysis.monitorKey, epochAtDequeue, 0u);
                        }
                        if (recorded) {
                            schedule_render_lifecycle_eval();
                        }
                        break;
                    }
                    case DispatchKind::PushMonitorAppearance: {
                        execute_push_monitor_appearance(item.monitorKey, epochAtDequeue, item.retryAttempt);
                        break;
                    }
                    case DispatchKind::SyncPresentedSurface: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        execute_sync_presented_surface(item.monitorKey, epochAtDequeue);
                        break;
                    }
                    case DispatchKind::InvalidateTapSurface: {
                        if (item.monitorKey == 0u) break;
                        bool tapAttached = false;
                        uint64_t workerEpoch = item.invalidationWorkerEpoch;
                        {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            tapAttached = (status_.tapAttached != 0);
                            if (workerEpoch == 0ull) {
                                workerEpoch = coordinator_.analysis_worker_epoch(item.monitorKey);
                            }
                            if (workerEpoch == 0ull) {
                                workerEpoch = (nextSpawnedWorkerEpoch_ != 0ull) ? nextSpawnedWorkerEpoch_ : 1ull;
                            }
                        }
                        if (tapAttached) {
                            const RoundlyPresentedSurfacePayload inv =
                                make_invalidated_presented_surface_payload(
                                    workerEpoch,
                                    item.monitorKey,
                                    item.invalidationSurfaceGen,
                                    0ull);
                            RoundlyIpcHeader tapHdr{};
                            std::vector<uint8_t> tapPayload;
                            outboundIpcPool_.request(
                                kTapPipeName,
                                RoundlyIpcMsgType::PresentedSurface,
                                &inv,
                                sizeof(inv),
                                tapHdr,
                                tapPayload,
                                250,
                                IpcExpectedServer::Tap);
                        }
                        break;
                    }
                    case DispatchKind::RemoveMonitorAppearance: {
                        {
                            std::lock_guard<std::mutex> lock(dispatchMutex_);
                            analysisRetryTracker_.cancel_for_monitor(item.monitorKey, false);
                        }
                        {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            coordinator_.remove_monitor(item.monitorKey);
                            sceneCache_.remove_monitor(item.monitorKey);
                            surfaceTruthWatchdog_.remove_monitor(item.monitorKey);
                        }
                        update_truth_watchdog_timer();
                        break;
                    }
                    case DispatchKind::RequestAndForwardSurface: {
                        if (item.targetPid == 0) break;
                        SurfaceTransferArgs args{};
                        args.targetPid = item.targetPid;
                        args.monitorKey = item.monitorKey;
                        args.widthPx = item.widthPx;
                        args.heightPx = item.heightPx;
                        args.epoch = epochAtDequeue;
                        args.maxRetries = 20;
                        transfer_surface_for_monitor(args);
                        break;
                    }
                    case DispatchKind::ResetAll: {
                        // D05: idempotent emergency reset. Keep the worker/TAP snapshot disabled even when
                        // one endpoint rejects or is temporarily unavailable, and report completion separately
                        // from command acceptance (resetCommandEpoch_ vs resetCompletedEpoch_).
                        const uint64_t resetEpochValue = resetCommandEpoch_.load(std::memory_order_acquire);
                        RoundlyIpcHeader hdr{};
                        std::vector<uint8_t> payload;
                        const bool renderActive = renderWorkerActive_.load(std::memory_order_acquire);
                        const bool renderCfg = renderActive && outboundIpcPool_.request(
                            kRenderPipeName, RoundlyIpcMsgType::SetConfig, &item.config, sizeof(item.config), hdr, payload, 500, IpcExpectedServer::Render);
                        const bool tapCfg = outboundIpcPool_.request(
                            kTapPipeName, RoundlyIpcMsgType::SetConfig, &item.config, sizeof(item.config), hdr, payload, 500, IpcExpectedServer::Tap);
                        const bool renderReset = renderActive && outboundIpcPool_.request(
                            kRenderPipeName, RoundlyIpcMsgType::ResetTaskbar, nullptr, 0, hdr, payload, 500, IpcExpectedServer::Render);
                        const bool tapReset = outboundIpcPool_.request(
                            kTapPipeName, RoundlyIpcMsgType::ResetTaskbar, nullptr, 0, hdr, payload, 500, IpcExpectedServer::Tap);
                        resetCompletedEpoch_.store(resetEpochValue, std::memory_order_release);
                        roundly::log::global_logger().log(
                            (renderCfg && tapCfg && renderReset && tapReset)
                                ? roundly::log::LogLevel::Info
                                : roundly::log::LogLevel::Warn,
                            "daemon",
                            "Reset command completed (epoch=" + std::to_string(resetEpochValue) +
                                ", renderCfg=" + std::to_string(renderCfg ? 1 : 0) +
                                ", tapCfg=" + std::to_string(tapCfg ? 1 : 0) +
                                ", renderReset=" + std::to_string(renderReset ? 1 : 0) +
                                ", tapReset=" + std::to_string(tapReset ? 1 : 0) + ")");
                        break;
                    }
                    case DispatchKind::RefreshRenderStatus: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        if (!renderWorkerActive_.load(std::memory_order_acquire)) break;
                        RoundlyIpcHeader rHdr{};
                        std::vector<uint8_t> rPayload;
                        if (outboundIpcPool_.request(
                                kRenderPipeName,
                                RoundlyIpcMsgType::GetStatus,
                                nullptr,
                                0,
                                rHdr,
                                rPayload,
                                120,
                                IpcExpectedServer::Render) &&
                            rHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::GetStatus) &&
                            rPayload.size() == sizeof(RoundlyStatusSnapshot)) {
                            RoundlyStatusSnapshot renderSt{};
                            std::memcpy(&renderSt, rPayload.data(), sizeof(renderSt));
                            {
                                std::lock_guard<std::mutex> lock(stateMutex_);
                                status_.lastRenderGpuMs = renderSt.lastRenderGpuMs;
                                if (status_.activeRenderTier == static_cast<uint32_t>(RenderTier::Auto)) {
                                    status_.activeRenderTier = renderSt.activeRenderTier;
                                }
                                if (renderSt.liveWallpaperDetected != 0) {
                                    status_.liveWallpaperDetected = 1u;
                                }
                                motionRouter_.note_peer_ready(MotionPeer::Render);
                            }
                            enqueue_motion_caps_if_needed();
                        }
                        break;
                    }
                    case DispatchKind::NegotiateMotionCaps:
                    case DispatchKind::ForwardMotionPlan:
                    case DispatchKind::ForwardMotionPointer:
                    case DispatchKind::ForwardSurfaceState:
                        // Handled exclusively by motionDispatchWorker_.
                        break;
                }
            }
        });
    }

    struct PendingSurfaceOwnership {
        DWORD targetPid = 0;
        RoundlySurfaceTransferPayload payload{};   // v1 wire shape (TransferSurfaceCancel form)
        RoundlySurfaceTransferV2Payload payloadV2{};
        bool isV2 = false;
    };

    bool close_remote_surface_handle(DWORD targetPid, uint64_t handleValue) noexcept {
        if (targetPid == 0 || handleValue == 0) return false;
        // S2-01: verify targetPid still belongs to explorer.exe of the same user/session
        // before calling DuplicateHandle(..., DUPLICATE_CLOSE_SOURCE).
        if (!ipc_process_same_user_and_session(targetPid) ||
            !ipc_image_name_equals(ipc_process_image_name(targetPid), L"explorer.exe")) {
            return false;
        }
        HANDLE hTarget = OpenProcess(PROCESS_DUP_HANDLE, FALSE, targetPid);
        if (!hTarget) return false;
        HANDLE localDup = nullptr;
        const BOOL ok = DuplicateHandle(
            hTarget,
            reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handleValue)),
            GetCurrentProcess(),
            &localDup,
            0,
            FALSE,
            DUPLICATE_CLOSE_SOURCE);
        CloseHandle(hTarget);
        if (ok && localDup) {
            CloseHandle(localDup);
            return true;
        }
        return false;
    }

    // Cancel a two-phase transfer: TAP Ack means TAP released the handle; Error/transport failure
    // means daemon still owns the duplicated handle in targetPid and must close it exactly once.
    void cancel_surface_transfer(const PendingSurfaceOwnership& pending) noexcept {
        RoundlySurfaceTransferPayload cancelPayload = pending.payload;
        if (pending.isV2) {
            // TransferSurfaceCancel keeps the v1 24 B wire form; build it from the v2
            // record (TAP matches on monitorIndex + surfaceHandleValue).
            cancelPayload = RoundlySurfaceTransferPayload{};
            cancelPayload.surfaceHandleValue = pending.payloadV2.surfaceHandleValue;
            cancelPayload.widthPx = pending.payloadV2.widthPx;
            cancelPayload.heightPx = pending.payloadV2.heightPx;
            cancelPayload.monitorIndex = pending.payloadV2.key.monitorKey;
            cancelPayload.reserved = pending.targetPid;
        }
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        bool tapReleased = false;
        bool tapDenied = false;
        for (int attempt = 0; attempt < 2 && !tapReleased && !tapDenied; ++attempt) {
            if (outboundIpcPool_.request(
                    kTapPipeName,
                    RoundlyIpcMsgType::TransferSurfaceCancel,
                    &cancelPayload,
                    sizeof(cancelPayload),
                    hdr,
                    payload,
                    300,
                    IpcExpectedServer::Tap)) {
                if (hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                    tapReleased = true;
                } else if (hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error)) {
                    tapDenied = true;
                }
            }
        }
        if (!tapReleased) {
            close_remote_surface_handle(pending.targetPid, cancelPayload.surfaceHandleValue);
        }
    }

    void cleanup_pending_surface_for_monitor(uint32_t monitorKey) {
        PendingSurfaceOwnership pending{};
        bool had = false;
        {
            std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
            auto it = pendingSurfaceOwnership_.find(monitorKey);
            if (it != pendingSurfaceOwnership_.end()) {
                pending = it->second;
                pendingSurfaceOwnership_.erase(it);
                had = true;
            }
        }
        if (had) {
            cancel_surface_transfer(pending);
        }
    }

    void cleanup_all_pending_surface_ownership() {
        std::vector<PendingSurfaceOwnership> pending;
        {
            std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
            pending.reserve(pendingSurfaceOwnership_.size());
            for (const auto& [key, item] : pendingSurfaceOwnership_) {
                (void)key;
                pending.push_back(item);
            }
            pendingSurfaceOwnership_.clear();
        }
        for (const auto& item : pending) {
            cancel_surface_transfer(item);
        }
    }

    bool transfer_surface_for_monitor(const SurfaceTransferArgs& args) {
        if (args.targetPid == 0) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Warn,
                "daemon",
                "Surface transfer skipped (stage=ValidateTargetPid, targetPid=0, monitor=" +
                    std::to_string(args.monitorKey) + ", rev=" + std::to_string(args.configRevision) +
                    ", serial=" + std::to_string(args.serial) + ")");
            return false;
        }
        cleanup_pending_surface_for_monitor(args.monitorKey);

        const RoundlySurfaceRequestPayload req = build_surface_request_payload(args);

        // R14-W2 phase 1: prefer the Surface v2 transfer (msg 29). Fall back to the v1
        // transfer (msg 8) ONLY when the render server explicitly returns Error.
        bool v2Refused = false;
        {
            RoundlyIpcHeader v2Hdr{};
            std::vector<uint8_t> v2RespPayload;
            RoundlySurfaceTransferV2Payload v2{};
            bool gotResponse = false;
            bool gotV2 = false;
            for (int attempt = 0;
                 attempt < args.maxRetries &&
                 !dispatchStop_.load(std::memory_order_acquire) &&
                 resetEpoch_.load(std::memory_order_acquire) == args.epoch;
                 ++attempt) {
                if (renderWorkerActive_.load(std::memory_order_acquire) &&
                    outboundIpcPool_.request(
                        kRenderPipeName,
                        RoundlyIpcMsgType::TransferSurfaceV2,
                        &req,
                        sizeof(req),
                        v2Hdr,
                        v2RespPayload,
                        300,
                        IpcExpectedServer::Render)) {
                    gotResponse = true;
                    break;
                }
                if (!WaitNamedPipeW(kRenderPipeName, 100)) {
                    if (shutdownEvent_ && WaitForSingleObject(shutdownEvent_, 100) == WAIT_OBJECT_0) {
                        break;
                    }
                }
            }
            if (gotResponse) {
                if (v2Hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error)) {
                    // Legacy v1-only render server: fall back to the v1 transfer below.
                    v2Refused = true;
                } else {
                    const bool typeOk =
                        v2Hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) ||
                        v2Hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
                    if (typeOk && v2RespPayload.size() == sizeof(RoundlySurfaceTransferV2Payload)) {
                        std::memcpy(&v2, v2RespPayload.data(), sizeof(v2));
                        if (is_valid_surface_transfer_v2_payload(v2) && v2.targetPid == args.targetPid) {
                            gotV2 = true;
                        } else {
                            roundly::log::global_logger().log(
                                roundly::log::LogLevel::Warn,
                                "daemon",
                                "Surface v2 transfer returned an invalid payload (stage=InvalidV2Payload, monitor=" +
                                    std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                                    ", rev=" + std::to_string(args.configRevision) + ", serial=" +
                                    std::to_string(args.serial) + ")");
                        }
                    } else {
                        roundly::log::global_logger().log(
                            roundly::log::LogLevel::Warn,
                            "daemon",
                            "Surface v2 transfer returned an unexpected response (stage=UnexpectedV2Response, monitor=" +
                                std::to_string(args.monitorKey) + ", respType=" + std::to_string(v2Hdr.type) +
                                ", payloadBytes=" + std::to_string(v2RespPayload.size()) + ")");
                    }
                }
            }
            if (gotV2) {
                if (resetEpoch_.load(std::memory_order_acquire) != args.epoch ||
                    dispatchStop_.load(std::memory_order_acquire)) {
                    close_remote_surface_handle(args.targetPid, v2.surfaceHandleValue);
                    return false;
                }
                const uint32_t ownershipKey = (args.monitorKey != 0) ? args.monitorKey : v2.key.monitorKey;
                PendingSurfaceOwnership pending{};
                pending.targetPid = args.targetPid;
                pending.isV2 = true;
                pending.payloadV2 = v2;
                pending.payload.surfaceHandleValue = v2.surfaceHandleValue;
                pending.payload.widthPx = v2.widthPx;
                pending.payload.heightPx = v2.heightPx;
                pending.payload.monitorIndex = v2.key.monitorKey;
                pending.payload.reserved = args.targetPid;
                {
                    std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
                    pendingSurfaceOwnership_[ownershipKey] = pending;
                }

                bool ack = false;
                bool rejected = false;
                for (int attempt = 0; attempt < 3; ++attempt) {
                    if (resetEpoch_.load(std::memory_order_acquire) != args.epoch ||
                        dispatchStop_.load(std::memory_order_acquire)) {
                        break;
                    }
                    {
                        std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
                        auto ownIt = pendingSurfaceOwnership_.find(ownershipKey);
                        if (ownIt == pendingSurfaceOwnership_.end() ||
                            !ownIt->second.isV2 ||
                            ownIt->second.payloadV2.surfaceHandleValue != v2.surfaceHandleValue) {
                            // Ownership was canceled or superseded concurrently; never send a stale/closed handle.
                            break;
                        }
                    }
                    RoundlyIpcHeader tapHdr{};
                    std::vector<uint8_t> tapPayload;
                    const bool tapSent = outboundIpcPool_.request(
                        kTapPipeName,
                        RoundlyIpcMsgType::TransferSurfaceV2,
                        &v2,
                        sizeof(v2),
                        tapHdr,
                        tapPayload,
                        500,
                        IpcExpectedServer::Tap);
                    if (tapSent) {
                        if (tapHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                            ack = true;
                            break;
                        }
                        if (tapHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error)) {
                            rejected = true;
                            roundly::log::global_logger().log(
                                roundly::log::LogLevel::Error,
                                "daemon",
                                "Surface v2 transfer rejected on TAP (stage=TapSurfaceV2Rejection, monitor=" +
                                    std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                                    ", rev=" + std::to_string(args.configRevision) + ", serial=" +
                                    std::to_string(args.serial) +
                                    ", handle=" + std::to_string(v2.surfaceHandleValue) +
                                    ", err=" + format_ipc_error_text(tapPayload) + ")");
                            break;
                        }
                    }
                    if (attempt < 2) wait_ms_or_abort(shutdownEvent_, 50);
                }
                if (ack) {
                    {
                        std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
                        pendingSurfaceOwnership_.erase(ownershipKey);
                    }
                    {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        coordinator_.note_surface_v2_transferred(ownershipKey, v2.key);
                        sceneCache_.note_transferred_key(ownershipKey, v2.key);
                    }
                    return true;
                }
                if (rejected) {
                    {
                        std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
                        pendingSurfaceOwnership_.erase(ownershipKey);
                    }
                    close_remote_surface_handle(args.targetPid, v2.surfaceHandleValue);
                    return false;
                }
                if (resetEpoch_.load(std::memory_order_acquire) != args.epoch ||
                    dispatchStop_.load(std::memory_order_acquire)) {
                    cleanup_pending_surface_for_monitor(ownershipKey);
                    return false;
                }
                // Lost Ack is not a rejection: keep ownership pending for idempotent retry/cancel.
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "Surface v2 transfer awaiting idempotent confirmation (stage=TapAckLost, monitor=" +
                        std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                        ", rev=" + std::to_string(args.configRevision) + ", serial=" + std::to_string(args.serial) +
                        ", handle=" + std::to_string(v2.surfaceHandleValue) + ")");
                return false;
            }
        }

        if (!v2Refused) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Error,
                "daemon",
                "Surface v2 transfer failed (stage=RenderRequestTimeoutOrPipeError, monitor=" +
                    std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                    ", rev=" + std::to_string(args.configRevision) + ", serial=" + std::to_string(args.serial) +
                    ", lastErr=" + std::to_string(GetLastError()) + ")");
            return false;
        }

        // R14-W2 phase 2 (fallback): legacy v1 transfer for servers that refused msg 29.
        RoundlyIpcHeader respHdr{};
        std::vector<uint8_t> respPayload;
        bool gotSurface = false;
        for (int attempt = 0;
             attempt < args.maxRetries &&
             !dispatchStop_.load(std::memory_order_acquire) &&
             resetEpoch_.load(std::memory_order_acquire) == args.epoch;
             ++attempt) {
            if (renderWorkerActive_.load(std::memory_order_acquire) &&
                outboundIpcPool_.request(
                    kRenderPipeName,
                    RoundlyIpcMsgType::TransferSurfaceHandle,
                    &req,
                    sizeof(req),
                    respHdr,
                    respPayload,
                    300,
                    IpcExpectedServer::Render)) {
                gotSurface = true;
                break;
            }
            if (!WaitNamedPipeW(kRenderPipeName, 100)) {
                if (shutdownEvent_ && WaitForSingleObject(shutdownEvent_, 100) == WAIT_OBJECT_0) {
                    break;
                }
            }
        }
        if (!gotSurface) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Error,
                "daemon",
                "Surface transfer failed (stage=RenderRequestTimeoutOrPipeError, monitor=" +
                    std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                    ", rev=" + std::to_string(args.configRevision) + ", serial=" + std::to_string(args.serial) +
                    ", lastErr=" + std::to_string(GetLastError()) + ")");
            return false;
        }
        if (respHdr.type != static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceHandle) ||
            respPayload.size() != sizeof(RoundlySurfaceTransferPayload)) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Error,
                "daemon",
                "Surface transfer refused by render worker (stage=RenderWorkerRefusal, monitor=" +
                    std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                    ", rev=" + std::to_string(args.configRevision) + ", serial=" + std::to_string(args.serial) +
                    ", respType=" + std::to_string(respHdr.type) + ", payloadBytes=" + std::to_string(respPayload.size()) +
                    ", err=" + format_ipc_error_text(respPayload) + ")");
            return false;
        }

        RoundlySurfaceTransferPayload transfer{};
        std::memcpy(&transfer, respPayload.data(), sizeof(transfer));
        if (transfer.surfaceHandleValue == 0) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Error,
                "daemon",
                "Surface transfer returned null handle (stage=RenderHandleDuplicationFailed, monitor=" +
                    std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                    ", rev=" + std::to_string(args.configRevision) + ", serial=" + std::to_string(args.serial) + ")");
            return false;
        }
        if (transfer.reserved == 0) {
            transfer.reserved = args.targetPid;
        } else if (transfer.reserved != args.targetPid) {
            close_remote_surface_handle(args.targetPid, transfer.surfaceHandleValue);
            return false;
        }
        if (transfer.monitorIndex == 0 && args.monitorKey != 0) {
            transfer.monitorIndex = args.monitorKey;
        }
        const uint32_t ownershipKey = (args.monitorKey != 0) ? args.monitorKey : transfer.monitorIndex;
        if (resetEpoch_.load(std::memory_order_acquire) != args.epoch ||
            dispatchStop_.load(std::memory_order_acquire)) {
            close_remote_surface_handle(args.targetPid, transfer.surfaceHandleValue);
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
            pendingSurfaceOwnership_[ownershipKey] = PendingSurfaceOwnership{ args.targetPid, transfer };
        }

        bool ack = false;
        bool rejected = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (resetEpoch_.load(std::memory_order_acquire) != args.epoch ||
                dispatchStop_.load(std::memory_order_acquire)) {
                break;
            }
            RoundlyIpcHeader tapHdr{};
            std::vector<uint8_t> tapPayload;
            const bool tapSent = outboundIpcPool_.request(
                kTapPipeName,
                RoundlyIpcMsgType::TransferSurfaceHandle,
                &transfer,
                sizeof(transfer),
                tapHdr,
                tapPayload,
                500,
                IpcExpectedServer::Tap);
            if (tapSent) {
                if (tapHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                    ack = true;
                    break;
                }
                if (tapHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error)) {
                    rejected = true;
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Error,
                        "daemon",
                        "Surface transfer rejected on TAP (stage=TapSurfaceRejection, monitor=" +
                            std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                            ", rev=" + std::to_string(args.configRevision) + ", serial=" + std::to_string(args.serial) +
                            ", handle=" + std::to_string(transfer.surfaceHandleValue) +
                            ", err=" + format_ipc_error_text(tapPayload) + ")");
                    break;
                }
            }
            if (attempt < 2) wait_ms_or_abort(shutdownEvent_, 50);
        }
        if (ack) {
            {
                std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
                pendingSurfaceOwnership_.erase(ownershipKey);
            }
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                coordinator_.mark_surface_transferred(
                    (args.monitorKey != 0) ? args.monitorKey : transfer.monitorIndex,
                    true);
            }
            return true;
        }
        if (rejected) {
            {
                std::lock_guard<std::mutex> lock(surfaceOwnershipMutex_);
                pendingSurfaceOwnership_.erase(ownershipKey);
            }
            close_remote_surface_handle(args.targetPid, transfer.surfaceHandleValue);
            return false;
        }
        if (resetEpoch_.load(std::memory_order_acquire) != args.epoch ||
            dispatchStop_.load(std::memory_order_acquire)) {
            cleanup_pending_surface_for_monitor(ownershipKey);
            return false;
        }
        // Lost Ack is not a rejection: keep ownership pending for idempotent retry/cancel.
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Warn,
            "daemon",
            "Surface transfer awaiting idempotent confirmation (stage=TapAckLost, monitor=" +
                std::to_string(args.monitorKey) + ", targetPid=" + std::to_string(args.targetPid) +
                ", rev=" + std::to_string(args.configRevision) + ", serial=" + std::to_string(args.serial) +
                ", handle=" + std::to_string(transfer.surfaceHandleValue) + ")");
        return false;
    }

    void execute_push_monitor_appearance(uint32_t monitorKey, uint64_t epochAtDequeue, uint32_t retryAttempt = 0u) {
        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;

        MonitorRoutingDecision dec{};
        uint32_t targetPid = 0;
        bool tapAttached = false;
        bool safeOrConflict = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            const bool globalEnabled =
                (config_.enabled != 0 && status_.safeModeActive == 0 && status_.conflictDetected == 0);
            dec = coordinator_.evaluate_monitor(monitorKey, config_, lastSignals_, globalEnabled);
            targetPid = status_.explorerPid;
            tapAttached = (status_.tapAttached != 0);
            safeOrConflict = (status_.safeModeActive != 0 || status_.conflictDetected != 0);
            if (dec.valid) {
                // R14-W2: cache the latest resolved appearance for full-scene replay.
                sceneCache_.note_appearance(dec.monitorKey, dec.payload);
                if (dec.monitorKey == coordinator_.primary_monitor_key() ||
                    coordinator_.primary_monitor_key() == 0 ||
                    status_.activeRenderTier == static_cast<uint32_t>(RenderTier::Auto)) {
                    status_.activeRenderTier = dec.payload.effectiveTier;
                }
                if (lastSignals_.liveWallpaperDetected || ((dec.payload.analysis.flags & kAnalysisLive) != 0u)) {
                    status_.liveWallpaperDetected = 1u;
                }
            }
            // R14-W2: feed the surface-truth watchdog with the desired tier (T2/T3 only
            // when TAP is attached, safe/conflict is clear, and the monitor needs render prep).
            const uint32_t desiredTier =
                (dec.valid && dec.needsRenderPrep && tapAttached && !safeOrConflict)
                    ? dec.payload.effectiveTier
                    : 0u;
            surfaceTruthWatchdog_.note_desired_tier(
                dec.valid ? dec.monitorKey : monitorKey,
                desiredTier,
                query_unbiased_time_ms());
        }
        update_truth_watchdog_timer();

        if (!dec.valid || safeOrConflict) {
            return;
        }

        RoundlyIpcHeader respHdr{};
        std::vector<uint8_t> respPayload;

        if (dec.needsRenderPrep) {
            dec.payload.phase = static_cast<uint32_t>(AppearancePhase::PrepareRender);
            const bool renderActive = renderWorkerActive_.load(std::memory_order_acquire);
            if (!renderActive) {
                schedule_render_lifecycle_eval();
            }
            if (renderActive) {
                RoundlyConfigSnapshot cachedCfg{};
                bool pushCachedCfg = false;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    if (sceneCache_.config(cachedCfg) && renderConfigGate_.should_push(cachedCfg)) {
                        pushCachedCfg = true;
                    }
                }
                if (pushCachedCfg) {
                    RoundlyIpcHeader cfgHdr{};
                    std::vector<uint8_t> cfgPayload;
                    const bool cfgSent = outboundIpcPool_.request(
                        kRenderPipeName,
                        RoundlyIpcMsgType::SetConfig,
                        &cachedCfg,
                        sizeof(cachedCfg),
                        cfgHdr,
                        cfgPayload,
                        500,
                        IpcExpectedServer::Render);
                    if (cfgSent && cfgHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        renderConfigGate_.mark_pushed(cachedCfg);
                    }
                    if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;
                }
            }
            const bool prepSent = renderActive && outboundIpcPool_.request(
                kRenderPipeName,
                RoundlyIpcMsgType::SetMonitorAppearance,
                &dec.payload,
                sizeof(dec.payload),
                respHdr,
                respPayload,
                800,
                IpcExpectedServer::Render);
            if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;

            const bool prepAck = prepSent && (respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            if (!prepAck) {
                // R14-W2: no local surrender; the SurfaceTruthWatchdog bounded backoff
                // (100/250/500/1000/2000 ms) and recovery cycles own PrepareRender retries.
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "PrepareRender failed (stage=PrepareRender, monitor=" +
                        std::to_string(dec.monitorKey) + ", targetPid=" + std::to_string(targetPid) +
                        ", rev=" + std::to_string(dec.payload.configRevision) +
                        ", serial=" + std::to_string(dec.payload.serial) +
                        ", attempt=" + std::to_string(retryAttempt) +
                        ", sent=" + std::to_string(prepSent ? 1 : 0) +
                        ", respType=" + std::to_string(respHdr.type) +
                        ", err=" + format_ipc_error_text(respPayload) +
                        "; surface-truth watchdog retry pending)");
                return;
            }
            {
                RoundlyLayoutFrame cachedFrame{};
                bool hasCachedFrame = false;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    motionRouter_.note_peer_ready(MotionPeer::Render);
                    hasCachedFrame = sceneCache_.layout_frame(dec.monitorKey, cachedFrame);
                    if (!hasCachedFrame && dec.monitorKey == coordinator_.primary_monitor_key()) {
                        hasCachedFrame = sceneCache_.layout_frame(0u, cachedFrame);
                    }
                }
                if (hasCachedFrame) {
                    RoundlyIpcHeader layHdr{};
                    std::vector<uint8_t> layPayload;
                    outboundIpcPool_.request(
                        kRenderPipeName,
                        RoundlyIpcMsgType::LayoutUpdate,
                        &cachedFrame,
                        sizeof(cachedFrame),
                        layHdr,
                        layPayload,
                        500,
                        IpcExpectedServer::Render);
                    if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;
                }
            }
            enqueue_motion_caps_if_needed();
            enqueue_refresh_render_status();
            if (dec.needSurfaceTransfer && targetPid != 0) {
                SurfaceTransferArgs transferArgs{};
                transferArgs.targetPid = targetPid;
                transferArgs.monitorKey = dec.monitorKey;
                transferArgs.widthPx = dec.widthPx;
                transferArgs.heightPx = dec.heightPx;
                transferArgs.epoch = epochAtDequeue;
                transferArgs.maxRetries = 10;
                transferArgs.configRevision = dec.payload.configRevision;
                transferArgs.serial = dec.payload.serial;
                if (transfer_surface_for_monitor(transferArgs)) {
                    dec.payload.flags |= kAppearanceSurfaceReady;
                }
            } else if (dec.needSurfaceTransfer && targetPid == 0) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "Surface transfer deferred (stage=MissingTargetPid, monitor=" +
                        std::to_string(dec.monitorKey) + ", targetPid=0, rev=" +
                        std::to_string(dec.payload.configRevision) + ", serial=" +
                        std::to_string(dec.payload.serial) + ")");
            }
            // R14-W2: right after PrepareRender / TransferSurfaceV2, sync the presented
            // surface so TAP receives PresentedSurface for the fresh surface.
            execute_sync_presented_surface(dec.monitorKey, epochAtDequeue);
            if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;
        }

        if (tapAttached) {
            dec.payload.phase = static_cast<uint32_t>(AppearancePhase::ApplyTap);
            outboundIpcPool_.request(
                kTapPipeName,
                RoundlyIpcMsgType::SetMonitorAppearance,
                &dec.payload,
                sizeof(dec.payload),
                respHdr,
                respPayload,
                500,
                IpcExpectedServer::Tap);
        }
    }

    // R14-W2: query the render worker for the latest presented surface (GetPresentedSurface,
    // msg 30), reject stale/retired payloads, re-transfer the matching Surface v2 handle when
    // the recorded key does not match, and forward PresentedSurface (msg 31) to TAP.
    void execute_sync_presented_surface(uint32_t monitorKey, uint64_t epochAtDequeue) {
        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;
        if (dispatchStop_.load(std::memory_order_acquire)) return;
        if (!renderWorkerActive_.load(std::memory_order_acquire)) {
            schedule_render_lifecycle_eval();
            return;
        }

        RoundlyMonitorQueryPayload query{};
        query.version = kAppearancePayloadVersion;
        query.sizeBytes = sizeof(query);
        query.monitorKey = monitorKey;

        RoundlyIpcHeader respHdr{};
        std::vector<uint8_t> respPayload;
        const bool ok = outboundIpcPool_.request(
            kRenderPipeName,
            RoundlyIpcMsgType::GetPresentedSurface,
            &query,
            sizeof(query),
            respHdr,
            respPayload,
            300,
            IpcExpectedServer::Render);
        if (!ok ||
            respHdr.type != static_cast<uint32_t>(RoundlyIpcMsgType::Ack) ||
            respPayload.size() != sizeof(RoundlyPresentedSurfacePayload)) {
            // Not presented yet (Error NOT_PRESENTED) or worker unavailable: the
            // surface-truth watchdog retries while the monitor stays unconverged.
            return;
        }
        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;

        RoundlyPresentedSurfacePayload pres{};
        std::memcpy(&pres, respPayload.data(), sizeof(pres));
        if (!is_valid_presented_surface_payload(pres)) {
            return;
        }

        const uint32_t key = pres.key.monitorKey;
        uint32_t targetPid = 0;
        bool tapAttached = false;
        SurfaceKey recordedKey{};
        bool hasRecordedKey = false;
        RoundlyPresentedSurfacePayload lastForwarded{};
        bool hasLastForwarded = false;
        uint64_t analysisEpoch = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            targetPid = status_.explorerPid;
            tapAttached = (status_.tapAttached != 0);
            hasRecordedKey = coordinator_.transferred_surface_key(key, recordedKey);
            hasLastForwarded = coordinator_.forwarded_presented_surface(key, lastForwarded);
            analysisEpoch = coordinator_.analysis_worker_epoch(key);
        }

        // Reject stale payloads: older generation/presentCount/configRevision than the last
        // forwarded record, or a workerEpoch retired by a newer analysis epoch.
        if (hasLastForwarded && is_presented_surface_stale(lastForwarded, pres)) {
            return;
        }
        if (analysisEpoch != 0u && pres.key.workerEpoch < analysisEpoch) {
            return;
        }

        // Recorded transferred key mismatch (worker restarted or surface generation bumped
        // on resize): re-transfer first so TAP receives the matching TransferSurfaceV2 handle.
        if (targetPid != 0 && (!hasRecordedKey || !surface_keys_equal(recordedKey, pres.key))) {
            SurfaceTransferArgs transferArgs{};
            transferArgs.targetPid = targetPid;
            transferArgs.monitorKey = key;
            transferArgs.widthPx = pres.widthPx;
            transferArgs.heightPx = pres.heightPx;
            transferArgs.epoch = epochAtDequeue;
            transferArgs.maxRetries = 3;
            if (!transfer_surface_for_monitor(transferArgs)) {
                return;
            }
            if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) return;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                hasRecordedKey = coordinator_.transferred_surface_key(key, recordedKey);
            }
            if (!hasRecordedKey || !surface_keys_equal(recordedKey, pres.key)) {
                return;
            }
        }

        if (!tapAttached || targetPid == 0) {
            return;
        }

        RoundlyIpcHeader tapHdr{};
        std::vector<uint8_t> tapPayload;
        const bool sent = outboundIpcPool_.request(
            kTapPipeName,
            RoundlyIpcMsgType::PresentedSurface,
            &pres,
            sizeof(pres),
            tapHdr,
            tapPayload,
            300,
            IpcExpectedServer::Tap);
        if (sent && tapHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            coordinator_.note_presented_surface_forwarded(key, pres);
            sceneCache_.note_presented(key, pres);
            surfaceTruthWatchdog_.note_present_progress(
                key, pres.key.surfaceGeneration, pres.presentCount, query_unbiased_time_ms());
        }
    }

    void stop_dispatch_worker() {
        {
            std::lock_guard<std::mutex> lock(dispatchMutex_);
            dispatchStop_.store(true, std::memory_order_release);
            analysisRetryTracker_.cancel_all();
        }
        dispatchCv_.notify_all();
        if (dispatchWorker_.joinable()) {
            dispatchWorker_.join();
        }
    }

    void push_dispatch_locked(const DispatchItem& item, uint32_t& evictedWakeMonitor) {
        dispatchQueue_.enqueue(item, &evictedWakeMonitor);
    }

    void enqueue_dispatch(const DispatchItem& item) {
        uint32_t evictedWakeMonitor = 0;
        {
            std::lock_guard<std::mutex> lock(dispatchMutex_);
            push_dispatch_locked(item, evictedWakeMonitor);
        }
        if (evictedWakeMonitor != 0) {
            // Wake item was evicted: re-arm the mailbox and re-enqueue a wake if a coordinate is pending.
            bool needWake = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                needWake = pointerMailbox_.rearm_wake(evictedWakeMonitor);
            }
            if (needWake) {
                DispatchItem wakeItem{};
                wakeItem.kind = DispatchKind::ForwardMotionPointer;
                wakeItem.monitorKey = evictedWakeMonitor;
                uint32_t ignoredWake = 0;
                {
                    std::lock_guard<std::mutex> lock(dispatchMutex_);
                    push_dispatch_locked(wakeItem, ignoredWake);
                }
            }
        }
        dispatchCv_.notify_one();
    }

    void enqueue_sync_monitor_analysis_debounced(uint32_t monitorKey) {
        {
            std::lock_guard<std::mutex> lock(dispatchMutex_);
            const uint64_t curEpoch = resetEpoch_.load(std::memory_order_acquire);
            if (analysisRetryTracker_.has_pending(monitorKey, curEpoch)) {
                return;
            }
            if (dispatchQueue_.contains(DispatchKind::SyncMonitorAnalysis, monitorKey)) {
                return;
            }
            DispatchItem item{};
            item.kind = DispatchKind::SyncMonitorAnalysis;
            item.monitorKey = monitorKey;
            item.retryAttempt = 0;
            dispatchQueue_.enqueue(item);
        }
        dispatchCv_.notify_one();
    }

    void cancel_all_analysis_retries() {
        {
            std::lock_guard<std::mutex> lock(dispatchMutex_);
            analysisRetryTracker_.cancel_all();
        }
        dispatchCv_.notify_all();
    }

    void enqueue_selector_profile_push() {
        DispatchItem item{};
        item.kind = DispatchKind::PushSelectorProfile;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            item.selectorProfile = activeProfile_.wireProfile;
        }
        enqueue_dispatch(item);
    }

    void enqueue_tap_surface_invalidation(
        uint32_t monitorKey,
        uint64_t workerEpoch = 0ull,
        uint64_t surfaceGeneration = 0ull) {
        if (monitorKey == 0u || shuttingDown_.load(std::memory_order_acquire)) return;
        DispatchItem item{};
        item.kind = DispatchKind::InvalidateTapSurface;
        item.monitorKey = monitorKey;
        item.invalidationWorkerEpoch = workerEpoch;
        item.invalidationSurfaceGen = surfaceGeneration;
        enqueue_dispatch(item);
    }

    void enqueue_tap_surface_invalidation_all() {
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        std::vector<std::pair<uint32_t, uint64_t>> targets;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            const uint64_t fallbackEpoch = (nextSpawnedWorkerEpoch_ != 0ull) ? nextSpawnedWorkerEpoch_ : 1ull;
            for (uint32_t key : coordinator_.tracked_monitor_keys()) {
                if (key == 0u) continue;
                uint64_t ep = coordinator_.analysis_worker_epoch(key);
                if (ep == 0ull) ep = fallbackEpoch;
                targets.emplace_back(key, ep);
            }
        }
        for (const auto& [key, ep] : targets) {
            enqueue_tap_surface_invalidation(key, ep, 0ull);
        }
    }

    bool monitor_surface_keepalive_locked() const noexcept {
        // Any non-latched monitor on T2/T3 or holding a bound external DComp surface keeps
        // the render worker alive. Latched T1-fallback monitors must NOT keep the worker
        // alive or spin restarts.
        for (uint32_t key : coordinator_.tracked_monitor_keys()) {
            if (key == 0u) continue;
            if (coordinator_.t1_fallback_latched(key)) continue;
            RoundlyMonitorAppearancePayload ap{};
            std::string err;
            if (!coordinator_.query_monitor_appearance(key, 0u, ap, err)) {
                continue;
            }
            if (ap.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact) ||
                ap.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact)) {
                return true;
            }
            if ((ap.flags & kAppearanceSurfaceReady) != 0u) {
                return true;
            }
        }
        return false;
    }

    bool compute_render_needed_locked() const noexcept {
        if (status_.safeModeActive != 0 || status_.conflictDetected != 0) {
            return false;
        }
        if (coordinator_.all_tracked_monitors_t1_latched()) {
            return false;
        }
        const std::vector<uint32_t> trackedKeys = coordinator_.tracked_monitor_keys();
        if (all_monitors_fullscreen(lastSignals_, trackedKeys)) {
            return false;
        }
        if (monitor_surface_keepalive_locked()) {
            return true;
        }
        const bool adaptive = roundly::decode_material_code(config_.activePresetIndex).adaptiveWallpaperColor;
        const bool analysisPending = adaptive && !coordinator_.has_analysis(0);
        return config_needs_render_worker(
            config_,
            lastSignals_,
            coordinator_.session_mica_brush_unavailable(),
            analysisPending,
            trackedKeys);
    }

    // Bounded render recovery for T2 requests: starts the lazy worker and arms MotionCaps
    // reprobe strictly through capsBackoff_ (never bypassing exponential backoff).
    void request_render_recovery(const char* reason) {
        const bool renderDown = !renderWorkerActive_.load(std::memory_order_acquire);
        bool capsMissing = false;
        bool reprobeArmed = false;
        bool logRecovery = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            const uint64_t nowTick = GetTickCount64();
            const MotionPeerCapsState rc = motionRouter_.peer_caps(MotionPeer::Render);
            capsMissing = !rc.negotiated && !rc.queryFailed;
            if (renderDown) {
                motionRouter_.note_delivery_failure(MotionPeer::Render);
            }
            if (renderDown || capsMissing) {
                logRecovery = capsBackoff_.should_log_warn(MotionPeer::Render, nowTick);
                reprobeArmed = capsBackoff_.try_arm_retry(MotionPeer::Render, nowTick);
                if (reprobeArmed) {
                    motionRouter_.note_peer_ready(MotionPeer::Render);
                }
            }
        }
        if (renderDown && hwnd_) {
            PostMessageW(hwnd_, kMsgEnsureRender, 0, 0);
        }
        if (reprobeArmed) {
            enqueue_motion_caps_if_needed();
            if (logRecovery) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Info,
                    "daemon",
                    std::string("Render recovery requested (") + reason +
                        ", renderDown=" + std::to_string(renderDown ? 1 : 0) +
                        ", capsMissing=" + std::to_string(capsMissing ? 1 : 0) + ")");
            }
        }
    }

    bool render_needed_now() {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return compute_render_needed_locked();
    }

    bool render_is_owned_running() const noexcept {
        if (!renderOwned_ || !renderHandle_) return false;
        return WaitForSingleObject(renderHandle_, 0) == WAIT_TIMEOUT;
    }

    bool render_is_running() const noexcept {
        if (!renderHandle_) return false;
        return WaitForSingleObject(renderHandle_, 0) == WAIT_TIMEOUT;
    }

    void schedule_render_lifecycle_eval() {
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgEvaluateRenderLifecycle, 0, 0);
        }
    }

    void enqueue_refresh_render_status() {
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        DispatchItem item{};
        item.kind = DispatchKind::RefreshRenderStatus;
        enqueue_dispatch(item);
    }

    // R14-W2: reset the surface-truth watchdog and clear latched T1 fallbacks.
    // Callers must hold stateMutex_.
    void reset_surface_truth_state_locked() noexcept {
        surfaceTruthWatchdog_.reset();
        coordinator_.clear_all_t1_fallbacks();
        tapSurfaceReadyMonitors_.clear();
    }

    // R14-W2: the 250 ms truth watchdog timer runs ONLY while at least one active monitor
    // desires T2/T3 and has not yet converged; KillTimer stops it immediately otherwise
    // (zero idle CPU when converged / disabled / SafeMode / T0 / T1 / latched fallback).
    // UI-thread only: SetTimer/KillTimer with an HWND must run on the window's thread.
    void apply_truth_watchdog_timer_state() {
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        bool needed = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            needed = surfaceTruthWatchdog_.any_unconverged();
        }
        if (needed && !truthWatchdogTimerActive_ && hwnd_) {
            if (SetTimer(hwnd_, kTruthWatchdogTimerId,
                    static_cast<UINT>(SurfaceTruthWatchdog::kTickIntervalMs), nullptr) != 0) {
                truthWatchdogTimerActive_ = true;
            }
        } else if (!needed && truthWatchdogTimerActive_ && hwnd_) {
            KillTimer(hwnd_, kTruthWatchdogTimerId);
            truthWatchdogTimerActive_ = false;
        }
    }

    // Callable from any thread: marshals the arm/disarm decision to the window thread.
    void update_truth_watchdog_timer() {
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgTruthWatchdogUpdate, 0, 0);
        }
    }

    void on_truth_watchdog_tick() {
        if (hwnd_ && truthWatchdogTimerActive_) {
            KillTimer(hwnd_, kTruthWatchdogTimerId);
            truthWatchdogTimerActive_ = false;
        }
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        const uint64_t nowMs = query_unbiased_time_ms();
        std::vector<SurfaceTruthWatchdog::TickAction> actions;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (sessionPowerState_.is_paused()) {
                return;
            }
            actions = surfaceTruthWatchdog_.tick(nowMs);
        }
        for (const SurfaceTruthWatchdog::TickAction& action : actions) {
            execute_truth_watchdog_action(action, nowMs);
        }
        apply_truth_watchdog_timer_state();
    }

    // R14-W2: force a fresh Surface v2 transfer for a monitor (invalidates the recorded
    // transferred state first so the transfer is never skipped by dedup).
    void force_surface_retransfer(uint32_t monitorKey) {
        uint32_t targetPid = 0;
        uint32_t widthPx = 0;
        uint32_t heightPx = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            targetPid = status_.explorerPid;
            coordinator_.mark_surface_transferred(monitorKey, false);
            RoundlyLayoutFrame frame{};
            if (sceneCache_.layout_frame(monitorKey, frame)) {
                widthPx = frame.widthPx;
                heightPx = frame.heightPx;
            }
        }
        if (targetPid == 0) {
            return;
        }
        DispatchItem item{};
        item.kind = DispatchKind::RequestAndForwardSurface;
        item.targetPid = targetPid;
        item.monitorKey = monitorKey;
        item.widthPx = widthPx;
        item.heightPx = heightPx;
        enqueue_dispatch(item);
    }

    // R14-W2 recovery cycle 2: restart the owned render worker (unified RenderRestartBudget
    // permitting). Suppressed while session/display is paused (S0ix/Lock/RDP).
    bool restart_owned_render_worker_for_recovery(uint64_t nowMs) {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (sessionPowerState_.is_paused()) {
                return false;
            }
        }
        if (!render_is_owned_running()) {
            return false;
        }
        if (!renderRestartBudget_.record_restart(nowMs)) {
            return false;
        }
        if (hwnd_ && renderIdleTimerActive_) {
            KillTimer(hwnd_, kRenderIdleStopTimerId);
            renderIdleTimerActive_ = false;
        }
        enqueue_tap_surface_invalidation_all();
        renderLifecycle_.mark_intentional_stop_started();
        outboundIpcPool_.invalidate(kRenderPipeName);
        // clear_render_watch unregisters the wait first, so on_render_exited does not run
        // for this intentional restart; consume the classification flag now.
        clear_render_watch(true);
        (void)renderLifecycle_.classify_exit(0u);
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            motionRouter_.note_delivery_failure(MotionPeer::Render);
            // A restarted worker invalidates every DComp surface handle TAP holds.
            for (uint32_t key : coordinator_.tracked_monitor_keys()) {
                if (key != 0u) {
                    coordinator_.mark_surface_transferred(key, false);
                }
            }
            renderConfigGate_.invalidate();
        }
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Warn,
            "daemon",
            "Surface truth watchdog recovery cycle 2: restarting owned render worker");
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgEnsureRender, 0, 0);
        }
        return true;
    }

    void execute_truth_watchdog_action(const SurfaceTruthWatchdog::TickAction& action, uint64_t nowMs) {
        const uint32_t key = action.monitorKey;
        if (key == 0u) {
            return;
        }
        switch (action.action) {
            case SurfaceTruthWatchdog::Action::RetrySync: {
                // Step a due backoff attempt: ensure the render worker is started, re-push
                // config if TAP or Render lost an earlier SetConfig, sync missing analysis /
                // PrepareRender, replay the cached layout frame, and run SyncPresentedSurface.
                if (!renderWorkerActive_.load(std::memory_order_acquire) && hwnd_) {
                    PostMessageW(hwnd_, kMsgEnsureRender, 0, 0);
                }
                bool needCfgRepush = false;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    needCfgRepush = (!effectiveConfigGate_.hasPushed && status_.tapAttached != 0) ||
                                    !renderConfigGate_.hasPushed;
                }
                if (needCfgRepush) {
                    enqueue_effective_config_push();
                }
                DispatchItem syncItem{};
                syncItem.kind = DispatchKind::SyncMonitorAnalysis;
                syncItem.monitorKey = key;
                enqueue_dispatch(syncItem);

                DispatchItem pushItem{};
                pushItem.kind = DispatchKind::PushMonitorAppearance;
                pushItem.monitorKey = key;
                enqueue_dispatch(pushItem);

                RoundlyLayoutFrame frame{};
                bool hasFrame = false;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    hasFrame = sceneCache_.layout_frame(key, frame);
                }
                if (hasFrame) {
                    DispatchItem layoutItem{};
                    layoutItem.kind = DispatchKind::ForwardLayout;
                    layoutItem.layout = frame;
                    enqueue_dispatch(layoutItem);
                }

                DispatchItem presItem{};
                presItem.kind = DispatchKind::SyncPresentedSurface;
                presItem.monitorKey = key;
                enqueue_dispatch(presItem);
                break;
            }
            case SurfaceTruthWatchdog::Action::RecoveryReplay:
            case SurfaceTruthWatchdog::Action::RecoveryFinal: {
                // Full scene replay (SetConfig + PrepareRender + cached layouts) + force
                // re-transfer + SyncPresentedSurface.
                replay_effective_layout_all_monitors();
                force_surface_retransfer(key);
                DispatchItem presItem{};
                presItem.kind = DispatchKind::SyncPresentedSurface;
                presItem.monitorKey = key;
                enqueue_dispatch(presItem);
                break;
            }
            case SurfaceTruthWatchdog::Action::RecoveryRestart: {
                if (!restart_owned_render_worker_for_recovery(nowMs)) {
                    // Unowned/adopted peer or exhausted budget: invalidate the peer state
                    // and force a full scene replay instead of a restart.
                    {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        motionRouter_.note_delivery_failure(MotionPeer::Render);
                        renderConfigGate_.invalidate();
                    }
                    outboundIpcPool_.invalidate(kRenderPipeName);
                    replay_effective_layout_all_monitors();
                }
                force_surface_retransfer(key);
                DispatchItem presItem{};
                presItem.kind = DispatchKind::SyncPresentedSurface;
                presItem.monitorKey = key;
                enqueue_dispatch(presItem);
                break;
            }
            case SurfaceTruthWatchdog::Action::FallbackT1: {
                bool newlyLatched = false;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    newlyLatched = coordinator_.latch_t1_fallback(key);
                    surfaceTruthWatchdog_.note_t1_fallback_latched(key);
                    if (key == coordinator_.primary_monitor_key() ||
                        coordinator_.primary_monitor_key() == 0) {
                        status_.activeRenderTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                    }
                }
                if (newlyLatched) {
                    roundly::log::global_logger().log(
                        roundly::log::LogLevel::Warn,
                        "daemon",
                        "Surface truth watchdog exhausted 3 recovery cycles without TAP confirmation; latching honest T1 fallback (SurfaceUnavailable) on monitor=" +
                            std::to_string(key));
                    // Push SetMonitorAppearance(ApplyTap) with the latched T1 payload.
                    DispatchItem pushItem{};
                    pushItem.kind = DispatchKind::PushMonitorAppearance;
                    pushItem.monitorKey = key;
                    enqueue_dispatch(pushItem);
                }
                break;
            }
            default:
                break;
        }
    }

    void stop_render_for_idle() {
        if (!renderOwned_ || !renderHandle_) return;
        if (hwnd_ && renderIdleTimerActive_) {
            KillTimer(hwnd_, kRenderIdleStopTimerId);
            renderIdleTimerActive_ = false;
        }
        enqueue_tap_surface_invalidation_all();
        renderLifecycle_.mark_intentional_stop_started();
        outboundIpcPool_.invalidate(kRenderPipeName);
        clear_render_watch(true);
        // clear_render_watch synchronously unregisters renderWait_ and closes renderHandle_,
        // so on_render_exited will not run for this intentional stop; consume the flag now
        // so a future unexpected crash after restart is never misclassified.
        (void)renderLifecycle_.classify_exit(0u);
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            motionRouter_.note_delivery_failure(MotionPeer::Render);
            // A stopped worker invalidates every DComp surface handle TAP holds; clear the
            // transferred markers and config push gate so the next start re-transfers and
            // re-pushes config before T2/MotionCaps are used again.
            for (uint32_t key : coordinator_.tracked_monitor_keys()) {
                if (key != 0u) {
                    coordinator_.mark_surface_transferred(key, false);
                }
            }
            renderConfigGate_.invalidate();
        }
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Info,
            "daemon",
            "Render worker stopped after 30s idle (analysis cache preserved, restart budget untouched)");
    }

    void on_render_idle_timer() {
        renderIdleTimerActive_ = false;
        if (hwnd_) {
            KillTimer(hwnd_, kRenderIdleStopTimerId);
        }
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        evaluate_render_lifecycle();
    }

    void evaluate_render_lifecycle() {
        if (shuttingDown_.load(std::memory_order_acquire)) return;
        const bool needed = render_needed_now();
        // Use render_is_running() (owned OR adopted owned=0 peer) so an already-live adopted
        // render worker does NOT keep returning LifecycleAction::StartRender in an infinite loop.
        // Idle-stop actions still check ownedRunning (D09: never terminate an unowned peer).
        const bool anyRunning = render_is_running();
        const bool ownedRunning = render_is_owned_running();
        uint64_t remainingMs = 0;
        const RenderLifecycleController::LifecycleAction action =
            renderLifecycle_.evaluate(needed, anyRunning, GetTickCount64(), &remainingMs);
        switch (action) {
            case RenderLifecycleController::LifecycleAction::StartRender:
                ensure_render_helper_running();
                break;
            case RenderLifecycleController::LifecycleAction::ScheduleIdleStop:
                if (hwnd_ && ownedRunning) {
                    UINT ms = (remainingMs > 0x7FFFFFFFull)
                        ? 0x7FFFFFFFu
                        : static_cast<UINT>(remainingMs);
                    if (ms == 0u) ms = 1u;
                    SetTimer(hwnd_, kRenderIdleStopTimerId, ms, nullptr);
                    renderIdleTimerActive_ = true;
                }
                break;
            case RenderLifecycleController::LifecycleAction::CancelIdleStop:
                if (hwnd_ && renderIdleTimerActive_) {
                    KillTimer(hwnd_, kRenderIdleStopTimerId);
                }
                renderIdleTimerActive_ = false;
                break;
            case RenderLifecycleController::LifecycleAction::StopRenderIdle:
                if (ownedRunning) {
                    stop_render_for_idle();
                }
                break;
            case RenderLifecycleController::LifecycleAction::None:
            default:
                break;
        }
    }

    void enqueue_effective_config_push() {
        RoundlyConfigSnapshot effectiveSnap{};
        std::vector<uint32_t> monitorKeys;
        bool hasPrimary = false;
        bool safeOrConflict = false;
        bool pushConfig = false;
        bool pushRenderOnly = false;
        bool renderNeeded = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            const std::vector<uint32_t> trackedKeys = coordinator_.tracked_monitor_keys();
            StateSignals globalSnapSignals = lastSignals_;
            if (lastSignals_.fullscreenApp && !all_monitors_fullscreen(lastSignals_, trackedKeys)) {
                // Multi-monitor mixed setup: keep non-fullscreen monitors styled globally
                // while per-monitor PushMonitorAppearance pauses only the fullscreen monitor(s).
                globalSnapSignals.fullscreenApp = false;
            }
            EffectiveConfig eff = resolve_effective_config(config_, globalSnapSignals);
            effectiveSnap = config_;
            safeOrConflict = (status_.safeModeActive != 0 || status_.conflictDetected != 0);
            effectiveSnap.enabled = (eff.enabled && !safeOrConflict) ? 1u : 0u;
            effectiveSnap.baseMaterial = eff.material;
            effectiveSnap.baseLayout = eff.layout;
            // R14-W2: cache the latest effective config for full-scene replay.
            sceneCache_.note_config(effectiveSnap);
            // R12/R14-W2: dedupe TAP pushes via effectiveConfigGate_ and Render pushes via
            // renderConfigGate_ independently so render-worker restarts never drop a pending
            // TAP attach push or spam duplicate SetConfig to an already-configured TAP.
            const bool pushTap = effectiveConfigGate_.should_push(effectiveSnap);
            if (pushTap) {
                effectiveConfigGate_.mark_pushed(effectiveSnap);
            }
            const bool pushRender = renderConfigGate_.should_push(effectiveSnap);
            pushConfig = pushTap || pushRender;
            pushRenderOnly = !pushTap && pushRender;
            monitorKeys = coordinator_.analyzed_monitor_keys();
            hasPrimary = coordinator_.has_analysis(0);
            renderNeeded = compute_render_needed_locked();
        }
        if (pushConfig) {
            DispatchItem item{};
            item.kind = DispatchKind::PushConfig;
            item.config = effectiveSnap;
            item.renderOnly = pushRenderOnly;
            enqueue_dispatch(item);
        }

        if (!hasPrimary && !safeOrConflict && renderNeeded) {
            enqueue_sync_monitor_analysis_debounced(0);
        }
        for (uint32_t key : monitorKeys) {
            DispatchItem pushMon{};
            pushMon.kind = DispatchKind::PushMonitorAppearance;
            pushMon.monitorKey = key;
            enqueue_dispatch(pushMon);
        }
        schedule_render_lifecycle_eval();
    }

    TrayMenuState build_tray_state() {
        std::lock_guard<std::mutex> lock(stateMutex_);
        TrayMenuState s{};
        s.enabled = (config_.enabled != 0);
        s.safeMode = (status_.safeModeActive != 0);
        s.activePresetIndex = config_.activePresetIndex;
        s.layoutMode = config_.baseLayout.mode;
        s.systemUsesLightTheme = lastSignals_.systemUsesLightTheme;
        s.highContrast = lastSignals_.highContrast;
        s.motionActive = motionRouter_.can_forward_plan();
        bool anyMonitorT3 = false;
        if (s.enabled && !s.safeMode && status_.conflictDetected == 0u) {
            if (status_.activeRenderTier == static_cast<uint32_t>(RenderTier::T3_LiveExact) &&
                status_.liveWallpaperDetected != 0u) {
                anyMonitorT3 = true;
            }
            if (!anyMonitorT3) {
                for (uint32_t key : coordinator_.tracked_monitor_keys()) {
                    RoundlyMonitorAppearancePayload ap{};
                    std::string err;
                    if (coordinator_.query_monitor_appearance(key, 0u, ap, err) &&
                        ap.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact)) {
                        anyMonitorT3 = true;
                        break;
                    }
                }
            }
        }
        s.liveWallpaperActive = anyMonitorT3;
        s.tryMode = tryMode_;
        if (tryMode_) {
            s.statusTooltip = load_daemon_string(IDS_TIP_TRY_MODE, L"Roundly - Try Mode (Preview)");
        } else if (serviceDegraded_) {
            s.statusTooltip = L"Roundly - Degraded service; see roundlyd.log";
        } else if (s.safeMode) {
            s.statusTooltip = load_daemon_string(IDS_TIP_SAFE_MODE, L"Roundly - Safe Mode");
        } else if (status_.conflictDetected != 0) {
            s.statusTooltip = load_daemon_string(IDS_TIP_CONFLICT, L"Roundly - Conflict Detected");
        } else if (!s.enabled) {
            s.statusTooltip = load_daemon_string(IDS_TIP_PAUSED, L"Roundly - Paused");
        } else if (status_.tapAttached != 0) {
            s.statusTooltip = load_daemon_string(IDS_TIP_ACTIVE, L"Roundly - Active");
        } else {
            s.statusTooltip = load_daemon_string(IDS_TIP_WAITING, L"Roundly - Waiting for Taskbar");
        }
        return s;
    }

    bool apply_preset(uint32_t presetIdx) {
        const uint32_t schema = preset_schema(presetIdx);
        if (schema > kPresetSchemaV4) {
            return false;
        }

        bool needAttach = false;
        if (schema == kPresetSchemaV4) {
            const DecodedMaterialCode dm = decode_material_code(presetIdx);
            if (!dm.valid || dm.isFutureSchema) {
                return false;
            }
            std::lock_guard<std::mutex> lock(stateMutex_);
            RoundlyConfigSnapshot next = config_;
            if (preset_schema(next.activePresetIndex) <= kPresetSchemaV4) {
                migrate_config_snapshot(next);
            }
            const bool keepCustomMaterial =
                (dm.variant == kVariantCustom) &&
                (material_id_from_kind(static_cast<MaterialKind>(next.baseMaterial.material)) == dm.materialId);
            if (!keepCustomMaterial) {
                apply_material_selection(next, dm.materialId, dm.variant);
            }
            next.activePresetIndex = encode_preset_schema4(
                dm.materialId, dm.variant, dm.compactPref, dm.adaptiveWallpaperColor);
            next.protocolVersion = kProtocolVersion;
            next.enabled = 1u;
            next.revision += 1u;
            detail::sanitize_material_invariants(next.baseMaterial);
            next.baseLayout.styleTrayOverflow = 0u;
            for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
                detail::sanitize_material_invariants(next.states[i].material);
                next.states[i].layout.styleTrayOverflow = 0u;
            }
            if (!configStore_.save(next)) {
                return false;
            }
            config_ = next;
            status_.appliedRevision = config_.revision;
            needAttach = (status_.tapAttached == 0 && status_.safeModeActive == 0 && status_.conflictDetected == 0);
        } else {
            if (!is_valid_apply_preset_code(presetIdx)) {
                return false;
            }
            std::lock_guard<std::mutex> lock(stateMutex_);
            const RoundlyConfigSnapshot current = config_;
            const DecodedMaterialCode dm = decode_material_code(presetIdx);
            const RoundlyConfigSnapshot targetPreset = make_material_config(
                dm.materialId,
                legacy_preset_default_layout(presetIdx),
                dm.variant,
                dm.compactPref,
                false);
            RoundlyConfigSnapshot next = build_preset_preserving_behavior(current, targetPreset);
            migrate_config_snapshot(next);
            if (!configStore_.save(next)) {
                return false;
            }
            config_ = next;
            status_.appliedRevision = config_.revision;
            needAttach = (status_.tapAttached == 0 && status_.safeModeActive == 0 && status_.conflictDetected == 0);
        }

        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            reset_surface_truth_state_locked();
        }
        update_truth_watchdog_timer();
        enqueue_effective_config_push();
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            if (needAttach) {
                PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
            }
        }
        return true;
    }

    void apply_material_from_tray(uint32_t rawMaterialId) {
        if (!is_valid_material_id(rawMaterialId)) {
            return;
        }
        bool needAttach = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            RoundlyConfigSnapshot next = config_;
            if (preset_schema(next.activePresetIndex) <= kPresetSchemaV4) {
                migrate_config_snapshot(next);
            }
            const auto targetId = static_cast<MaterialId>(rawMaterialId);
            const DecodedMaterialCode prevDec = decode_material_code(next.activePresetIndex);
            uint32_t variant = kVariantDefault;
            if (targetId == MaterialId::LiquidGlass) {
                variant = (prevDec.materialId == MaterialId::LiquidGlass && prevDec.variant <= kLiquidFrostMax)
                    ? prevDec.variant
                    : 35u;
            }
            apply_material_selection(next, targetId, variant);
            next.protocolVersion = kProtocolVersion;
            next.enabled = 1u;
            next.revision += 1u;
            next.baseLayout.styleTrayOverflow = 0u;
            if (!configStore_.save(next)) {
                return;
            }
            config_ = next;
            status_.appliedRevision = config_.revision;
            needAttach = (status_.tapAttached == 0 && status_.safeModeActive == 0 && status_.conflictDetected == 0);
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            reset_surface_truth_state_locked();
        }
        update_truth_watchdog_timer();
        enqueue_effective_config_push();
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            if (needAttach) {
                PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
            }
        }
    }

    void apply_layout_from_tray(uint32_t rawMode) {
        if (rawMode > static_cast<uint32_t>(LayoutMode::IndividualElements)) {
            return;
        }
        bool needAttach = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            RoundlyConfigSnapshot next = config_;
            if (preset_schema(next.activePresetIndex) <= kPresetSchemaV4) {
                migrate_config_snapshot(next);
            }
            apply_layout_selection(next, static_cast<LayoutMode>(rawMode));
            next.protocolVersion = kProtocolVersion;
            next.enabled = 1u;
            next.revision += 1u;
            next.baseLayout.styleTrayOverflow = 0u;
            if (!configStore_.save(next)) {
                return;
            }
            config_ = next;
            status_.appliedRevision = config_.revision;
            needAttach = (status_.tapAttached == 0 && status_.safeModeActive == 0 && status_.conflictDetected == 0);
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            reset_surface_truth_state_locked();
        }
        update_truth_watchdog_timer();
        enqueue_effective_config_push();
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            if (needAttach) {
                PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
            }
        }
    }

    void toggle_adaptive_color_from_tray(bool adaptive) {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            RoundlyConfigSnapshot next = config_;
            if (preset_schema(next.activePresetIndex) <= kPresetSchemaV4) {
                migrate_config_snapshot(next);
            }
            next.activePresetIndex = with_adaptive_wallpaper_color(next.activePresetIndex, adaptive);
            next.revision += 1u;
            if (!configStore_.save(next)) {
                return;
            }
            config_ = next;
            status_.appliedRevision = config_.revision;
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            reset_surface_truth_state_locked();
        }
        update_truth_watchdog_timer();
        enqueue_effective_config_push();
        if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
    }

    void apply_motion_profile_from_tray(uint32_t rawProfile) {
        const MotionProfile profile = sanitize_motion_profile(rawProfile);
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            RoundlyConfigSnapshot next = config_;
            if (preset_schema(next.activePresetIndex) <= kPresetSchemaV4) {
                migrate_config_snapshot(next);
            }
            next.activePresetIndex = with_motion_profile(next.activePresetIndex, profile);
            next.revision += 1u;
            if (!configStore_.save(next)) {
                return;
            }
            config_ = next;
            status_.appliedRevision = config_.revision;
        }
        enqueue_effective_config_push();
        if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
    }

    bool toggle_enabled() {
        bool needAttach = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            RoundlyConfigSnapshot next = config_;
            next.enabled = (next.enabled != 0) ? 0u : 1u;
            next.revision += 1;
            if (!configStore_.save(next)) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "Pause toggle could not be persisted; keeping previous in-memory state");
                return false;
            }
            config_ = next;
            status_.appliedRevision = config_.revision;
            needAttach = (config_.enabled != 0 && status_.tapAttached == 0 &&
                          status_.safeModeActive == 0 && status_.conflictDetected == 0);
        }
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            reset_surface_truth_state_locked();
        }
        update_truth_watchdog_timer();
        enqueue_effective_config_push();
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            if (needAttach) {
                PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
            }
        }
        return true;
    }

    bool reset_taskbar() {
        bool saved = false;
        RoundlyConfigSnapshot disabledSnapshot{};
        uint64_t commandEpoch = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            RoundlyConfigSnapshot next = config_;
            next.enabled = 0;
            next.revision += 1;
            saved = configStore_.save(next);
            config_ = next;
            if (!saved) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "Emergency taskbar reset applied in memory but could not be persisted; state is unsaved until the next successful save");
            }
            status_.appliedRevision = config_.revision;
            status_.activeRenderTier = static_cast<uint32_t>(RenderTier::Auto);
            coordinator_.reset_all(true);
            reset_surface_truth_state_locked();
            commandEpoch = resetEpoch_.fetch_add(1, std::memory_order_acq_rel) + 1u;
            resetCommandEpoch_.store(commandEpoch, std::memory_order_release);
            disabledSnapshot = config_;
            motionRouter_.reset_all();
            capsBackoff_.reset_all();
            pointerMailbox_.reset();
            effectiveConfigGate_.invalidate();
            renderConfigGate_.invalidate();
            sceneCache_.clear();
        }
        outboundIpcPool_.invalidate(kTapPipeName);
        update_truth_watchdog_timer();
        schedule_render_lifecycle_eval();
        cleanup_all_pending_surface_ownership();
        DispatchItem item{};
        item.kind = DispatchKind::ResetAll;
        item.config = disabledSnapshot;
        {
            std::lock_guard<std::mutex> lock(motionDispatchMutex_);
            motionDispatchQueue_.clear();
        }
        motionDispatchCv_.notify_all();
        {
            std::lock_guard<std::mutex> lock(dispatchMutex_);
            analysisRetryTracker_.cancel_all();
            dispatchQueue_.clear();
            // Idempotent: repeated Reset replaces the pending reset command instead of stacking duplicates.
            dispatchQueue_.push_front(item);
        }
        dispatchCv_.notify_all();
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Warn,
            "daemon",
            "Reset command accepted (epoch=" + std::to_string(commandEpoch) +
                ", persisted=" + std::to_string(saved ? 1 : 0) + "); worker/TAP completion pending");
        enqueue_motion_caps_if_needed();
        if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
        return saved;
    }

    bool exit_safe_mode() {
        bool resetOk = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            // D03: confirm disk state before changing the status; keep Safe Mode on any uncertainty.
            resetOk = watchdog_.reset_safe_mode();
            if (resetOk) {
                status_.safeModeActive = 0;
                status_.activeRenderTier = static_cast<uint32_t>(RenderTier::Auto);
                coordinator_.reset_all(true);
                reset_surface_truth_state_locked();
                motionRouter_.reset_all();
                capsBackoff_.reset_all();
                pointerMailbox_.reset();
                effectiveConfigGate_.invalidate();
                renderConfigGate_.invalidate();
                sceneCache_.clear();
                resetEpoch_.fetch_add(1, std::memory_order_acq_rel);
            } else {
                status_.safeModeActive = 1;
            }
        }
        update_truth_watchdog_timer();
        if (!resetOk) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Error,
                "daemon",
                "Exit Safe Mode failed: watchdog state could not be cleared on disk; Safe Mode remains active");
            if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            return false;
        }
        cancel_all_analysis_retries();
        cleanup_all_pending_surface_ownership();
        schedule_render_lifecycle_eval();
        enqueue_motion_caps_if_needed();
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
        }
        return true;
    }

    void on_state_changed(const StateSignals& signals, DynamicStateId state) {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            const StateSignals prevSignals = lastSignals_;
            lastSignals_ = signals;
            coordinator_.on_theme_or_transparency_changed(prevSignals, signals);
            status_.activeState = static_cast<uint32_t>(state);
            status_.taskbarEdge = static_cast<uint32_t>(signals.taskbarEdge);
            status_.liveWallpaperDetected = signals.liveWallpaperDetected ? 1u : 0u;
        }
        enqueue_effective_config_push();
    }

    struct ExplorerWaitContext {
        RoundlyDaemonApp* self = nullptr;
        DWORD pid = 0;
        uint64_t generation = 0;
    };

    static void CALLBACK explorer_wait_callback(PVOID lpParameter, BOOLEAN /*timerOrWaitFired*/) {
        auto* ctx = static_cast<ExplorerWaitContext*>(lpParameter);
        if (ctx && ctx->self && ctx->self->hwnd_) {
            PostMessageW(ctx->self->hwnd_, kMsgExplorerExited,
                static_cast<WPARAM>(ctx->generation), static_cast<LPARAM>(ctx->pid));
        }
    }

    static void CALLBACK render_wait_callback(PVOID lpParameter, BOOLEAN /*timerOrWaitFired*/) {
        auto* self = static_cast<RoundlyDaemonApp*>(lpParameter);
        if (self && self->hwnd_) {
            PostMessageW(self->hwnd_, kMsgRenderExited, 0, 0);
        }
    }

    void clear_explorer_watch() {
        if (explorerWait_) {
            UnregisterWaitEx(explorerWait_, INVALID_HANDLE_VALUE);
            explorerWait_ = nullptr;
        }
        if (explorerHandle_) {
            CloseHandle(explorerHandle_);
            explorerHandle_ = nullptr;
        }
        delete explorerWaitCtx_;
        explorerWaitCtx_ = nullptr;
        watchedExplorerPid_ = 0;
        explorerWatchGate_.clear_watch();
    }

    void clear_render_watch(bool terminateChild) {
        outboundIpcPool_.invalidate(kRenderPipeName);
        renderWorkerActive_.store(false, std::memory_order_release);
        if (renderWait_) {
            UnregisterWaitEx(renderWait_, INVALID_HANDLE_VALUE);
            renderWait_ = nullptr;
        }
        if (renderHandle_) {
            if (terminateChild && renderOwned_) {
                TerminateProcess(renderHandle_, 0);
            }
            CloseHandle(renderHandle_);
            renderHandle_ = nullptr;
        }
        renderOwned_ = false;
    }

    void on_explorer_exited(uint64_t generation, DWORD pid) {
        if (!explorerWatchGate_.is_current(generation, pid) || watchedExplorerPid_ != pid) {
            // D01: late exit message from an older explorer registration must not clear a newer watch.
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Info,
                "daemon",
                "Ignored stale explorer exit message (pid=" + std::to_string(pid) +
                    ", generation=" + std::to_string(generation) +
                    ", currentPid=" + std::to_string(watchedExplorerPid_) +
                    ", currentGeneration=" + std::to_string(explorerWatchGate_.generation()) + ")");
            return;
        }
        const DWORD exitedPid = pid;
        const uint64_t exitTickMs = GetTickCount64();
        clear_explorer_watch();

        EventLogCrashCheck crashCheck = check_application_log_for_tap_crash(exitedPid, 120);
        CrashAttribution attribution = CrashAttribution::Unknown;
        if (crashCheck.roundlyTapFaulted) {
            attribution = CrashAttribution::ConfirmedRoundlyTap;
        } else if (crashCheck.foundExplorerCrash) {
            attribution = CrashAttribution::ConfirmedNonRoundly;
        }

        bool safe = false;
        bool alreadyRecordedByMarker = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            alreadyRecordedByMarker = (watchdog_.active_injection_pid() != 0u);
            safe = watchdog_.on_explorer_exited(current_unix_seconds(), attribution);
            if (attribution != CrashAttribution::Unknown || alreadyRecordedByMarker) {
                watchdog_.mark_exit_attributed(exitedPid, exitTickMs);
            }
            status_.tapAttached = 0;
            status_.explorerPid = 0;
            status_.safeModeActive = safe ? 1u : 0u;
            if (safe) {
                status_.activeRenderTier = static_cast<uint32_t>(RenderTier::Auto);
                coordinator_.reset_all(true);
                motionRouter_.reset_all();
            } else {
                coordinator_.on_explorer_session_changed();
                motionRouter_.reset_connection();
            }
            reset_surface_truth_state_locked();
            capsBackoff_.reset_all();
            pointerMailbox_.reset();
            effectiveConfigGate_.invalidate();
            resetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        update_truth_watchdog_timer();
        cancel_all_analysis_retries();
        cleanup_all_pending_surface_ownership();
        outboundIpcPool_.invalidate(kTapPipeName);
        schedule_render_lifecycle_eval();
        roundly::log::global_logger().log(
            safe ? roundly::log::LogLevel::Error : roundly::log::LogLevel::Warn,
            "daemon",
            "explorer.exe exited (pid=" + std::to_string(exitedPid) +
                ", evtQuery=" + (crashCheck.querySucceeded ? "1" : "0") +
                ", explorerCrash=" + (crashCheck.foundExplorerCrash ? "1" : "0") +
                ", tapFault=" + (crashCheck.roundlyTapFaulted ? "1" : "0") +
                ", faultModule=" + (crashCheck.faultingModule.empty() ? "none" : crashCheck.faultingModule) +
                ", safeMode=" + (safe ? "1" : "0") + ")");
        tray_.update_state(build_tray_state());
        if (attribution == CrashAttribution::Unknown && !alreadyRecordedByMarker && !safe && hwnd_ &&
            !shuttingDown_.load(std::memory_order_acquire)) {
            pendingWerPid_ = exitedPid;
            pendingWerExitTickMs_ = exitTickMs;
            pendingWerStep_ = 0u;
            if (SetTimer(hwnd_, kWerAttributionTimerId, 500u, nullptr) != 0) {
                werAttributionTimerActive_ = true;
            }
        }
        // Wait passively for Windows to broadcast TaskbarCreated once explorer restarts (zero polling).
    }

    void on_delayed_wer_attribution_timer() {
        if (hwnd_ && werAttributionTimerActive_) {
            KillTimer(hwnd_, kWerAttributionTimerId);
            werAttributionTimerActive_ = false;
        }
        if (shuttingDown_.load(std::memory_order_acquire) || pendingWerPid_ == 0u) {
            return;
        }
        // Query Application Event Log OUTSIDE stateMutex_ so IPC handlers never block on .evtx I/O.
        const EventLogCrashCheck crashCheck = check_application_log_for_tap_crash(pendingWerPid_, 120);
        DelayedAttributionResult res{};
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            res = watchdog_.evaluate_delayed_wer_attribution(
                pendingWerPid_,
                pendingWerExitTickMs_,
                GetTickCount64(),
                current_unix_seconds(),
                crashCheck);
            if (res.safeModeActive) {
                status_.safeModeActive = 1u;
                status_.activeRenderTier = static_cast<uint32_t>(RenderTier::Auto);
                coordinator_.reset_all(true);
                motionRouter_.reset_all();
                reset_surface_truth_state_locked();
                effectiveConfigGate_.invalidate();
                resetEpoch_.fetch_add(1, std::memory_order_acq_rel);
            }
        }
        if (res.status == DelayedAttributionStatus::Pending && pendingWerStep_ < 2u && hwnd_) {
            static constexpr UINT kDelaysMs[2] = { 1000u, 2000u };
            const UINT nextDelay = kDelaysMs[pendingWerStep_++];
            if (SetTimer(hwnd_, kWerAttributionTimerId, nextDelay, nullptr) != 0) {
                werAttributionTimerActive_ = true;
            }
            return;
        }
        if (res.crashRecorded) {
            roundly::log::global_logger().log(
                res.safeModeActive ? roundly::log::LogLevel::Error : roundly::log::LogLevel::Warn,
                "daemon",
                "Delayed WER attribution matched RoundlyTAP crash (pid=" + std::to_string(pendingWerPid_) +
                    ", faultModule=" + (res.faultingModule.empty() ? "none" : res.faultingModule) +
                    ", safeMode=" + (res.safeModeActive ? "1" : "0") + ")");
        }
        pendingWerPid_ = 0u;
        pendingWerExitTickMs_ = 0ull;
        pendingWerStep_ = 0u;
        if (res.safeModeActive) {
            update_truth_watchdog_timer();
            schedule_render_lifecycle_eval();
            RoundlyIpcHeader detachHdr{};
            std::vector<uint8_t> detachPayload;
            outboundIpcPool_.request(kTapPipeName, RoundlyIpcMsgType::ResetTaskbar, nullptr, 0, detachHdr, detachPayload, 250, IpcExpectedServer::Tap);
            outboundIpcPool_.request(kTapPipeName, RoundlyIpcMsgType::Detach, nullptr, 0, detachHdr, detachPayload, 250, IpcExpectedServer::Tap);
            outboundIpcPool_.invalidate(kTapPipeName);
            tray_.update_state(build_tray_state());
        }
    }

    void replay_effective_layout_all_monitors() {
        // R14-W2: whenever a render worker starts, restarts (crash/device-lost/idle stop),
        // or is recovered by the watchdog, it ALWAYS receives the full effective scene:
        // (1) full effective SetConfig (renderConfigGate_ invalidated so render PushConfig
        // is never skipped while TAP avoids redundant SetConfig churn), (2) SyncMonitorAnalysis
        // / SetMonitorAppearance(PrepareRender), and (3) every cached RoundlyLayoutFrame
        // (ForwardLayout) regardless of TAP's prior layout deduplication.
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            renderConfigGate_.invalidate();
        }
        enqueue_effective_config_push();

        std::vector<uint32_t> syncKeys;
        std::vector<RoundlyLayoutFrame> cachedLayouts;
        const bool renderNeeded = render_needed_now();
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            for (uint32_t key : sceneCache_.monitors_with_layout()) {
                RoundlyLayoutFrame frame{};
                if (sceneCache_.layout_frame(key, frame)) {
                    cachedLayouts.push_back(frame);
                    if (frame.monitorIndex != 0u) {
                        coordinator_.note_layout_frame(frame.monitorIndex, frame.widthPx, frame.heightPx);
                    }
                }
            }
            if (renderNeeded) {
                for (uint32_t key : coordinator_.tracked_monitor_keys()) {
                    if (coordinator_.needs_analysis_sync(key)) {
                        syncKeys.push_back(key);
                    }
                }
            }
        }
        for (uint32_t key : syncKeys) {
            enqueue_sync_monitor_analysis_debounced(key);
        }
        for (const RoundlyLayoutFrame& frame : cachedLayouts) {
            DispatchItem item{};
            item.kind = DispatchKind::ForwardLayout;
            item.layout = frame;
            enqueue_dispatch(item);
        }
    }

    void ensure_render_ready_and_replay_layout() {
        bool allowed = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            allowed = (status_.safeModeActive == 0 && status_.conflictDetected == 0 && config_.enabled != 0);
        }
        if (!allowed) {
            return;
        }
        evaluate_render_lifecycle();
        replay_effective_layout_all_monitors();
    }

    void schedule_render_restart_retry(uint64_t now) {
        if (!hwnd_ || renderRetryTimerActive_) {
            return;
        }
        const auto delayOpt = renderRestartBudget_.next_retry_delay_ms(now);
        if (!delayOpt.has_value()) {
            return;
        }
        const uint64_t clamped = (*delayOpt < 1000ULL) ? 1000ULL : ((*delayOpt > 60000ULL) ? 60000ULL : *delayOpt);
        if (SetTimer(hwnd_, kRenderRestartTimerId, static_cast<UINT>(clamped), nullptr) != 0) {
            renderRetryTimerActive_ = true;
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Warn,
                "daemon",
                "Render restart budget exhausted; scheduled one retry in " + std::to_string(clamped) + " ms");
        }
    }

    void on_render_restart_timer() {
        renderRetryTimerActive_ = false;
        if (hwnd_) {
            KillTimer(hwnd_, kRenderRestartTimerId);
        }
        if (shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        bool canRestart = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            canRestart = (status_.safeModeActive == 0 && status_.conflictDetected == 0 && config_.enabled != 0);
        }
        if (!canRestart) {
            return;
        }
        if (renderHandle_ && WaitForSingleObject(renderHandle_, 0) == WAIT_TIMEOUT) {
            return;
        }
        if (!render_needed_now()) {
            return;
        }
        const uint64_t now = GetTickCount64();
        if (!renderRestartBudget_.record_restart(now)) {
            schedule_render_restart_retry(now);
            return;
        }
        evaluate_render_lifecycle();
        replay_effective_layout_all_monitors();
    }

    void on_render_exited() {
        if (!renderHandle_) {
            // Already stopped and cleared by stop_render_for_idle() or shutdown(); ignore stale queued message.
            return;
        }

        // F2/P1-1B(a): GetExitCodeProcess can return STILL_ACTIVE (259) when the wait
        // callback fires spuriously or the process is still terminating. Do a bounded
        // wait and re-read; if the process is genuinely still alive, treat this as a
        // spurious callback and do NOT tear down the worker or consume crash budget.
        DWORD exitCode = 1u;
        bool gotExitCode = (GetExitCodeProcess(renderHandle_, &exitCode) != FALSE);
        if (gotExitCode && exitCode == STILL_ACTIVE) {
            WaitForSingleObject(renderHandle_, 200);
            gotExitCode = (GetExitCodeProcess(renderHandle_, &exitCode) != FALSE);
            if (gotExitCode && exitCode == STILL_ACTIVE) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "Ignoring spurious render exit callback: process still active (STILL_ACTIVE)");
                return;
            }
        }

        // Capture ownership BEFORE clear_render_watch resets renderOwned_.
        const bool wasOwned = renderOwned_;
        clear_render_watch(false);
        if (renderIdleTimerActive_ && hwnd_) {
            KillTimer(hwnd_, kRenderIdleStopTimerId);
            renderIdleTimerActive_ = false;
        }
        if (shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }

        const RenderLifecycleController::ExitClassification exitClass =
            renderLifecycle_.classify_exit(gotExitCode ? exitCode : 1u);
        if (exitClass == RenderLifecycleController::ExitClassification::IntentionalStop) {
            // Intentional idle stop / clean shutdown: preserve analysis cache and restart budget.
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                motionRouter_.note_delivery_failure(MotionPeer::Render);
            }
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Info,
                "daemon",
                "Render worker exited after intentional stop; restart budget preserved");
            schedule_render_lifecycle_eval();
            return;
        }

        // F2/P1-1B(b): A duplicate render instance exiting with code 2 (single-instance
        // mutex already held by a sibling) is NOT a crash. Do not consume restart budget,
        // do not tear down surface truth state, and do not disturb the active sibling.
        if (exitClass == RenderLifecycleController::ExitClassification::DuplicateInstance) {
            roundly::log::global_logger().log(
                roundly::log::LogLevel::Info,
                "daemon",
                "Duplicate render instance exited (exitCode=2, single-instance mutex held by sibling); ignoring");
            // The sibling worker is still alive and serving; just re-evaluate lifecycle.
            schedule_render_lifecycle_eval();
            return;
        }

        // Immediately invalidate any bound external DComp surfaces in TAP so Explorer
        // unbinds stale surfaces and falls back cleanly to T1 until the next valid Present.
        enqueue_tap_surface_invalidation_all();

        const bool isDeviceLost =
            (exitClass == RenderLifecycleController::ExitClassification::DeviceLost);
        const bool isCleanExit =
            (exitClass == RenderLifecycleController::ExitClassification::CleanExit);

        bool canRestart = false;
        bool sessionPaused = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sessionPaused = sessionPowerState_.is_paused();
            canRestart = !sessionPaused &&
                (status_.safeModeActive == 0 && status_.conflictDetected == 0 && config_.enabled != 0);
            status_.activeRenderTier = isDeviceLost
                ? static_cast<uint32_t>(RenderTier::T1_CompositionLive)
                : static_cast<uint32_t>(RenderTier::Auto);
            if (isDeviceLost) {
                coordinator_.record_device_lost_fallback();
            } else {
                coordinator_.reset_all(true);
            }
            reset_surface_truth_state_locked();
            motionRouter_.reset_connection();
            capsBackoff_.reset_all();
            pointerMailbox_.reset();
            renderConfigGate_.invalidate();
            resetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        roundly::log::global_logger().log(
            isCleanExit ? roundly::log::LogLevel::Info : roundly::log::LogLevel::Warn,
            "daemon",
            std::string("Render worker exited (exitCode=") +
                (gotExitCode ? std::to_string(exitCode) : std::string("unknown")) +
                ", class=" +
                (isCleanExit ? "CleanExit" : (isDeviceLost ? "DeviceLost" : "Crash")) +
                ", owned=" + (wasOwned ? "1" : "0") +
                ", paused=" + (sessionPaused ? "1" : "0") + ")");
        update_truth_watchdog_timer();
        cancel_all_analysis_retries();
        cleanup_all_pending_surface_ownership();
        outboundIpcPool_.invalidate(kRenderPipeName);
        if (!canRestart) {
            return;
        }

        const uint64_t now = query_unbiased_time_ms();
        if (!isCleanExit && !renderRestartBudget_.record_restart(now)) {
            // D02: budget exhausted; schedule one delayed recovery after the sliding window instead of giving up.
            schedule_render_restart_retry(now);
            return;
        }
        if (!render_needed_now()) {
            return;
        }

        // F2/P1-1B(d): when an adopted (owned=0) worker exits unexpectedly, respawn an
        // owned worker immediately. The spawn guard inside ensure_render_helper_running
        // prevents double-spawn; no artificial backoff is needed on first exit.
        ensure_render_helper_running();
        enqueue_motion_caps_if_needed();
        // Full scene replay pushes the effective config to render+TAP and re-sends every
        // cached layout frame, so the explicit config push below is no longer needed.
        replay_effective_layout_all_monitors();
    }

    DWORD query_render_pipe_server_pid() noexcept {
        const ULONGLONG deadline = GetTickCount64() + 200ull;
        HANDLE pipe = INVALID_HANDLE_VALUE;
        while (true) {
            pipe = CreateFileW(
                kRenderPipeName,
                GENERIC_READ | GENERIC_WRITE,
                0,
                nullptr,
                OPEN_EXISTING,
                SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                nullptr);
            if (pipe != INVALID_HANDLE_VALUE) break;
            const DWORD err = GetLastError();
            if (err != ERROR_PIPE_BUSY) return 0;
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return 0;
            DWORD waitMs = static_cast<DWORD>(deadline - now);
            if (waitMs > 50u) waitMs = 50u;
            WaitNamedPipeW(kRenderPipeName, waitMs);
        }
        DWORD serverPid = 0;
        const bool ok = ipc_get_named_pipe_server_pid(pipe, serverPid);
        CloseHandle(pipe);
        return ok ? serverPid : 0;
    }

    void adopt_render_process_for_monitoring(DWORD renderPid) {
        if (renderPid == 0 || renderHandle_) return;
        if (!ipc_process_same_user_and_session(renderPid)) return;
        const std::wstring imageName = ipc_process_image_name(renderPid);
        if (!ipc_image_name_equals(imageName, L"roundly_render.exe")) return;

        // D09: monitor the confirmed peer without owning it (never terminate a foreign process).
        HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, renderPid);
        if (!hProc) return;
        HANDLE waitHandle = nullptr;
        if (!RegisterWaitForSingleObject(
                &waitHandle,
                hProc,
                &RoundlyDaemonApp::render_wait_callback,
                this,
                INFINITE,
                WT_EXECUTEONLYONCE)) {
            CloseHandle(hProc);
            return;
        }
        renderHandle_ = hProc;
        renderWait_ = waitHandle;
        renderOwned_ = false;
        roundly::log::global_logger().log(
            roundly::log::LogLevel::Info,
            "daemon",
            "Monitoring existing roundly_render.exe peer (pid=" + std::to_string(renderPid) + ", owned=0)");
    }

    void ensure_render_helper_running() {
        // F2/P1-1B(c): prevent concurrent double-spawn of roundly_render.exe.
        // Coalesces kMsgEnsureRender / schedule_render_lifecycle_eval bursts so the
        // daemon NEVER launches two roundly_render.exe processes concurrently (the
        // second would exit with code 2 on the single-instance mutex).
        if (renderSpawnInFlight_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        struct SpawnInFlightGuard {
            std::atomic<bool>& flag;
            ~SpawnInFlightGuard() noexcept { flag.store(false, std::memory_order_release); }
        } spawnGuard{ renderSpawnInFlight_ };

        if (renderHandle_) {
            if (WaitForSingleObject(renderHandle_, 0) == WAIT_TIMEOUT) {
                renderWorkerActive_.store(true, std::memory_order_release);
                return; // Already running (owned or adopted monitor handle)
            }
            // Dead worker detected before on_render_exited ran: invalidate its pipe,
            // surface ownership, and config gate so the newly spawned worker replays cleanly.
            clear_render_watch(false);
            outboundIpcPool_.invalidate(kRenderPipeName);
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                for (uint32_t key : coordinator_.tracked_monitor_keys()) {
                    if (key != 0u) {
                        coordinator_.mark_surface_transferred(key, false);
                    }
                }
                renderConfigGate_.invalidate();
                motionRouter_.note_delivery_failure(MotionPeer::Render);
            }
            enqueue_tap_surface_invalidation_all();
        }

        // Check if roundly_render.exe is already serving kRenderPipeName
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const bool pingOk =
            outboundIpcPool_.request(kRenderPipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 150, IpcExpectedServer::Render);
        if (pingOk) {
            const DWORD serverPid = query_render_pipe_server_pid();
            RenderPeerFacts facts{};
            facts.pingOk = true;
            facts.alreadyOwned = (renderHandle_ != nullptr && renderOwned_);
            facts.verifiedSameUserSession = (serverPid != 0) && ipc_process_same_user_and_session(serverPid);
            facts.verifiedImageName = (serverPid != 0) &&
                ipc_image_name_equals(ipc_process_image_name(serverPid), L"roundly_render.exe");
            const RenderPeerAction action = decide_render_peer_action(facts);
            const bool adopted = (action == RenderPeerAction::AdoptMonitorOnly);
            if (adopted) {
                adopt_render_process_for_monitoring(serverPid);
            } else if (action == RenderPeerAction::None && !facts.alreadyOwned) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Warn,
                    "daemon",
                    "Render pipe is served by an unverified peer; leaving it unmonitored without ownership");
            }
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                motionRouter_.note_peer_ready(MotionPeer::Render);
                // A newly attached/restarted render worker starts from default config.
                renderConfigGate_.invalidate();
            }
            renderWorkerActive_.store(true, std::memory_order_release);
            renderLifecycle_.note_process_started();
            enqueue_motion_caps_if_needed();
            enqueue_refresh_render_status();
            // F2/P1-1A: when adopting an already-running roundly_render.exe (owned=0),
            // the worker may be serving stale or no config/surfaces. Force a full scene
            // replay (SetConfig + SetMonitorAppearance + cached LayoutUpdate frames +
            // SyncPresentedSurface) so the adopted worker ALWAYS re-renders the current
            // shapes & config onto its swap chain and publishes a fresh PresentedSurface.
            if (adopted) {
                replay_effective_layout_all_monitors();
            }
            return;
        }

        std::wstring renderExe = exeDir_ + L"\\roundly_render.exe";
        DWORD attrs = GetFileAttributesW(renderExe.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            renderWorkerActive_.store(false, std::memory_order_release);
            return;
        }

        uint64_t spawnEpoch = 1ull;
        {
            LARGE_INTEGER qpc{};
            QueryPerformanceCounter(&qpc);
            const uint64_t rawQpc = (qpc.QuadPart > 0) ? static_cast<uint64_t>(qpc.QuadPart) : 1ull;
            std::lock_guard<std::mutex> lock(stateMutex_);
            uint64_t floor = nextSpawnedWorkerEpoch_;
            for (uint32_t key : coordinator_.tracked_monitor_keys()) {
                const uint64_t seen = coordinator_.analysis_worker_epoch(key);
                if (seen > floor) {
                    floor = seen;
                }
            }
            spawnEpoch = (rawQpc > floor) ? rawQpc : (floor + 1ull);
            if (spawnEpoch == 0ull) {
                spawnEpoch = 1ull;
            }
            nextSpawnedWorkerEpoch_ = spawnEpoch;
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::wstring cmdLine = L"\"" + renderExe + L"\" --worker-epoch " + std::to_wstring(spawnEpoch);
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        if (CreateProcessW(
                renderExe.c_str(),
                cmdBuf.data(),
                nullptr,
                nullptr,
                FALSE,
                CREATE_NO_WINDOW,
                nullptr,
                exeDir_.c_str(),
                &si,
                &pi)) {
            CloseHandle(pi.hThread);
            HANDLE waitHandle = nullptr;
            if (RegisterWaitForSingleObject(
                    &waitHandle,
                    pi.hProcess,
                    &RoundlyDaemonApp::render_wait_callback,
                    this,
                    INFINITE,
                    WT_EXECUTEONLYONCE)) {
                renderHandle_ = pi.hProcess;
                renderWait_ = waitHandle;
                renderOwned_ = true;
                renderWorkerActive_.store(true, std::memory_order_release);
                renderLifecycle_.note_process_started();
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    renderConfigGate_.invalidate();
                    surfaceTruthWatchdog_.note_worker_starting(0u, query_unbiased_time_ms());
                }
                enqueue_refresh_render_status();
                enqueue_motion_caps_if_needed();
                replay_effective_layout_all_monitors();
                renderReadyReplayAttempts_ = 0u;
                if (hwnd_ && SetTimer(hwnd_, kRenderReadyReplayTimerId, kRenderReadyReplayMs, nullptr) != 0) {
                    renderReadyReplayTimerActive_ = true;
                }
            } else {
                // Owned child without a monitor is useless; terminate it cleanly.
                TerminateProcess(pi.hProcess, 0);
                CloseHandle(pi.hProcess);
                renderOwned_ = false;
                renderWorkerActive_.store(false, std::memory_order_release);
            }
        } else {
            renderWorkerActive_.store(false, std::memory_order_release);
        }
    }

    void attach_to_explorer_and_render() {
        if (attachInProgress_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        struct AttachInProgressGuard {
            std::atomic<bool>& flag;
            ~AttachInProgressGuard() noexcept { flag.store(false, std::memory_order_release); }
        } attachGuard{ attachInProgress_ };

        DWORD explorerPid = get_taskbar_explorer_pid();
        if (explorerPid == 0) {
            return;
        }

        // Register process exit watcher via RegisterWaitForSingleObject with immutable generation context (D01)
        if (watchedExplorerPid_ != explorerPid) {
            clear_explorer_watch();
            HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, explorerPid);
            if (hProc) {
                const uint64_t generation = explorerWatchGate_.begin_watch(explorerPid);
                auto* ctx = new (std::nothrow) ExplorerWaitContext{ this, explorerPid, generation };
                HANDLE waitHandle = nullptr;
                if (ctx && RegisterWaitForSingleObject(
                        &waitHandle,
                        hProc,
                        &RoundlyDaemonApp::explorer_wait_callback,
                        ctx,
                        INFINITE,
                        WT_EXECUTEONLYONCE)) {
                    explorerHandle_ = hProc;
                    explorerWait_ = waitHandle;
                    watchedExplorerPid_ = explorerPid;
                    explorerWaitCtx_ = ctx;
                } else {
                    delete ctx;
                    explorerWatchGate_.clear_watch();
                    CloseHandle(hProc);
                }
            }
        }

        // Scan for conflicting taskbar stylers/mods in explorer.exe before touching anything
        ConflictInfo conflict = detect_explorer_conflicts(explorerPid);
        bool safeMode = false;
        bool alreadyAttached = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (explorer_pid_transition_requires_reattach(status_.explorerPid, explorerPid)) {
                // D01: explorer PID changed; previous attach state is stale.
                status_.tapAttached = 0;
                coordinator_.on_explorer_session_changed();
                reset_surface_truth_state_locked();
            }
            status_.explorerPid = explorerPid;
            status_.conflictDetected = conflict.detected ? 1u : 0u;
            std::memset(status_.conflictName, 0, sizeof(status_.conflictName));
            if (conflict.detected) {
                strncpy_s(status_.conflictName, sizeof(status_.conflictName), conflict.conflictName.c_str(), _TRUNCATE);
            }
            safeMode = (status_.safeModeActive != 0);
            alreadyAttached = (status_.tapAttached != 0);
        }

        schedule_render_lifecycle_eval();
        tray_.update_state(build_tray_state());

        if (safeMode || conflict.detected) {
            return;
        }

        // D02: render worker readiness is independent from TAP attach state.
        // R13: lazy render spawn only when T2/T3 or wallpaper analysis is actually needed.
        evaluate_render_lifecycle();
        enqueue_motion_caps_if_needed();
        {
            bool hasPrimary = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                hasPrimary = coordinator_.has_analysis(0);
            }
            if (!hasPrimary && render_needed_now()) {
                enqueue_sync_monitor_analysis_debounced(0);
            }
        }

        if (alreadyAttached) {
            // TAP is already attached (heartbeat or earlier attach); still replay layout for all monitors.
            replay_effective_layout_all_monitors();
            return;
        }

        // Check if an existing TAP is already listening on kTapPipeName (e.g., daemon restart or MSIX update)
        {
            RoundlyIpcHeader helloHdr{};
            std::vector<uint8_t> helloPayload;
            if (outboundIpcPool_.request(kTapPipeName, RoundlyIpcMsgType::Hello, nullptr, 0, helloHdr, helloPayload, 150, IpcExpectedServer::Tap) &&
                helloHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Hello) &&
                helloPayload.size() == sizeof(RoundlyTapHelloPayload)) {
                RoundlyTapHelloPayload hello{};
                std::memcpy(&hello, helloPayload.data(), sizeof(hello));
                const bool sameProtocol = (hello.protocolVersion == kProtocolVersion);
                const bool sameVersion = (std::strncmp(hello.tapVersion, ROUNDLY_VERSION_STR, sizeof(hello.tapVersion)) == 0);
                const bool samePid = (hello.tapPid == explorerPid);
                if (sameProtocol && sameVersion && samePid) {
                    roundly::log::global_logger().log(roundly::log::LogLevel::Info, "daemon",
                        "Reattached to compatible live RoundlyTAP via Hello");
                    {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        watchdog_.clear_injection_marker();
                        status_.tapAttached = 1;
                        status_.explorerPid = explorerPid;
                        coordinator_.on_explorer_session_changed();
                        reset_surface_truth_state_locked();
                        motionRouter_.reset_connection();
                        motionRouter_.note_peer_ready(MotionPeer::Tap);
                        if (renderWorkerActive_.load(std::memory_order_acquire)) {
                            motionRouter_.note_peer_ready(MotionPeer::Render);
                        }
                        capsBackoff_.reset_all();
                        pointerMailbox_.reset();
                        // Reattached TAP starts disabled; force the effective config push below.
                        effectiveConfigGate_.reset_for_attach();
                    }
                    update_truth_watchdog_timer();
                    tray_.update_state(build_tray_state());
                    enqueue_selector_profile_push();
                    enqueue_effective_config_push();
                    enqueue_motion_caps_if_needed();
                    return;
                }

                roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "daemon",
                    "Detected mismatched/old RoundlyTAP; sending version-agnostic Detach");
                RoundlyIpcHeader detachHdr{};
                std::vector<uint8_t> detachPayload;
                outboundIpcPool_.request(kTapPipeName, RoundlyIpcMsgType::Detach, nullptr, 0, detachHdr, detachPayload, 300, IpcExpectedServer::Tap);
                outboundIpcPool_.invalidate(kTapPipeName);
                for (int w = 0; w < 10; ++w) {
                    if (!WaitNamedPipeW(kTapPipeName, 50) && GetLastError() == ERROR_FILE_NOT_FOUND) {
                        break;
                    }
                    wait_ms_or_abort(shutdownEvent_, 50);
                }
                wait_ms_or_abort(shutdownEvent_, 250);
            }
        }

        // Resolve TAP DLL path directly from package install dir in MSIX (avoids AppData virtualization)
        // or staged versioned path in %LOCALAPPDATA%\Roundly\stage when unpackaged.
        const bool packaged = is_packaged_process();
        TapInjectionPathResult tapPath = resolve_tap_injection_path(
            exeDir_,
            packaged,
            default_stage_dir(),
            ROUNDLY_VERSION_WSTR);
        if (!tapPath.ok) {
            roundly::log::global_logger().log(roundly::log::LogLevel::Error, "daemon",
                "Failed to resolve TAP DLL path (err=" + std::to_string(tapPath.win32Error) + ")");
            return;
        }

        HMODULE hWux = LoadLibraryW(L"Windows.UI.Xaml.dll");
        if (!hWux) return;
        auto pIxde = reinterpret_cast<PFN_InitializeXamlDiagnosticsEx>(
            GetProcAddress(hWux, "InitializeXamlDiagnosticsEx"));
        if (!pIxde) {
            FreeLibrary(hWux);
            return;
        }

        // Persist crash-loop marker on disk before invoking InitializeXamlDiagnosticsEx.
        // D03: without a confirmed marker, crash-loop protection is uncertain; refuse injection.
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (!watchdog_.mark_injection_started(explorerPid)) {
                roundly::log::global_logger().log(
                    roundly::log::LogLevel::Error,
                    "daemon",
                    "Refusing TAP injection: injection marker could not be persisted");
                FreeLibrary(hWux);
                return;
            }
        }

        uint32_t maxDiagConn = 64u;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (activeProfile_.wireProfile.maxDiagConnection > 0 &&
                activeProfile_.wireProfile.maxDiagConnection <= 64u) {
                maxDiagConn = activeProfile_.wireProfile.maxDiagConnection;
            }
        }

        const std::wstring initData = std::wstring(kDaemonPipeName) + L"|pid=" + std::to_wstring(GetCurrentProcessId());
        int matchedConn = 0;
        HRESULT finalHr = E_FAIL;
        for (int i = 1; i <= static_cast<int>(maxDiagConn); ++i) {
            wchar_t connBuf[64]{};
            swprintf_s(connBuf, L"VisualDiagConnection%d", i);
            HRESULT hr = pIxde(
                connBuf,
                explorerPid,
                L"",
                tapPath.dllPath.c_str(),
                roundly::kRoundlyTapClsid,
                initData.c_str());
            if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
                matchedConn = i;
                finalHr = hr;
                break;
            }
        }
        FreeLibrary(hWux);

        char hrBuf[32]{};
        std::snprintf(hrBuf, sizeof(hrBuf), "0x%08X", static_cast<unsigned>(finalHr));
        const std::string connLabel = matchedConn > 0
            ? ("VisualDiagConnection" + std::to_string(matchedConn))
            : "none";

        if (FAILED(finalHr)) {
            bool explorerExitedDuringInject = false;
            if (explorerHandle_) {
                explorerExitedDuringInject = (WaitForSingleObject(explorerHandle_, 0) == WAIT_OBJECT_0);
            } else {
                HANDLE hCheck = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, explorerPid);
                if (!hCheck) {
                    explorerExitedDuringInject = true;
                } else {
                    explorerExitedDuringInject = (WaitForSingleObject(hCheck, 0) == WAIT_OBJECT_0);
                    CloseHandle(hCheck);
                }
            }
            const bool explorerAlive = !explorerExitedDuringInject;
            bool markerPreserved = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                markerPreserved = watchdog_.on_injection_call_failed(explorerPid, explorerAlive);
            }
            if (markerPreserved) {
                roundly::log::global_logger().log(roundly::log::LogLevel::Error, "daemon",
                    std::string("InitializeXamlDiagnosticsEx failed and explorer.exe exited during inject (hr=") +
                    hrBuf + ", conn=" + connLabel + "); preserving injecting.marker for crash attribution");
            } else {
                roundly::log::global_logger().log(roundly::log::LogLevel::Error, "daemon",
                    std::string("InitializeXamlDiagnosticsEx failed (hr=") + hrBuf +
                    ", conn=" + connLabel + ", packaged=" + (packaged ? "1" : "0") + ")");
            }
        } else {
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "daemon",
                std::string("InitializeXamlDiagnosticsEx succeeded (hr=") + hrBuf +
                ", conn=" + connLabel + ", packaged=" + (packaged ? "1" : "0") + ")");
        }
    }

    void shutdown() {
        if (shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        shuttingDown_.store(true, std::memory_order_release);
        if (shutdownEvent_) {
            SetEvent(shutdownEvent_);
        }
        if (renderRetryTimerActive_ && hwnd_) {
            KillTimer(hwnd_, kRenderRestartTimerId);
            renderRetryTimerActive_ = false;
        }
        if (renderIdleTimerActive_ && hwnd_) {
            KillTimer(hwnd_, kRenderIdleStopTimerId);
            renderIdleTimerActive_ = false;
        }
        if (truthWatchdogTimerActive_ && hwnd_) {
            KillTimer(hwnd_, kTruthWatchdogTimerId);
            truthWatchdogTimerActive_ = false;
        }
        if (werAttributionTimerActive_ && hwnd_) {
            KillTimer(hwnd_, kWerAttributionTimerId);
            werAttributionTimerActive_ = false;
        }
        unregister_session_and_power_notifications();
        // Stop input/IPC/dispatch workers BEFORE try-mode teardown so no concurrent worker
        // push can race between ResetTaskbar and Detach.
        stateMonitor_.stop();
        tray_.destroy();
        ipcServer_.stop();
        stop_motion_dispatch_worker();
        stop_dispatch_worker();
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            pointerMailbox_.stop();
        }
        if (tryMode_ && hwnd_) {
            bool tapAttached = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                tapAttached = (status_.tapAttached != 0);
            }
            const bool renderRunning =
                (renderHandle_ != nullptr && WaitForSingleObject(renderHandle_, 0) == WAIT_TIMEOUT);
            execute_try_mode_teardown_ipc(
                outboundIpcPool_,
                kTapPipeName,
                kRenderPipeName,
                tapAttached,
                renderRunning);
            outboundIpcPool_.invalidate(kTapPipeName);
            outboundIpcPool_.invalidate(kRenderPipeName);
        }
        cleanup_all_pending_surface_ownership();
        clear_explorer_watch();
        renderLifecycle_.mark_intentional_stop_started();
        clear_render_watch(true);
        (void)renderLifecycle_.classify_exit();
        outboundIpcPool_.clear();
        roundly::log::global_logger().log(roundly::log::LogLevel::Info, "daemon", "roundlyd shutdown");
        roundly::log::global_logger().stop();

        if (hwnd_) {
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        if (shutdownEvent_) {
            CloseHandle(shutdownEvent_);
            shutdownEvent_ = nullptr;
        }
        if (tryMode_) {
            g_consoleCtrlHwnd.store(nullptr, std::memory_order_release);
            SetConsoleCtrlHandler(&daemon_console_ctrl_handler, FALSE);
        }
        if (singleInstanceMutex_) {
            ReleaseMutex(singleInstanceMutex_);
            CloseHandle(singleInstanceMutex_);
            singleInstanceMutex_ = nullptr;
        }
        mutexSecAttrs_.reset();
    }

    std::wstring exeDir_;
    ConfigStore configStore_;
    Watchdog watchdog_;
    std::string osBuild_;
    Win11ProfileDatabase profileDb_;
    ProfileSelectionResult activeProfile_{};
    RoundlyRoleHealthPayload lastRoleHealth_{};
    bool hasRoleHealth_ = false;
    bool serviceDegraded_ = false;
    bool tryMode_ = false;

    CurrentUserSecurityAttributes mutexSecAttrs_;
    HANDLE singleInstanceMutex_ = nullptr;
    HWND hwnd_ = nullptr;
    HANDLE shutdownEvent_ = nullptr;

    EventDrivenStateMonitor stateMonitor_;
    DaemonIpcServer ipcServer_;
    TrayIcon tray_;
    IpcClientPool outboundIpcPool_;

    std::mutex stateMutex_;
    uint64_t daemonEpoch_ = 1;
    MonitorAppearanceCoordinator coordinator_;
    // R14-W2: full-scene cache + surface-truth watchdog (both guarded by stateMutex_).
    MonitorSceneCache sceneCache_;
    SurfaceTruthWatchdog surfaceTruthWatchdog_;
    MotionRouter motionRouter_;
    CapsRetryBackoff capsBackoff_;
    MotionPointerMailbox pointerMailbox_;
    uint64_t qpcHz_ = kMotionQpcHzDefault;
    ConfigPushGate effectiveConfigGate_;
    ConfigPushGate renderConfigGate_;
    uint64_t nextSpawnedWorkerEpoch_ = 0ull;
    RoundlyConfigSnapshot config_{};
    RoundlyStatusSnapshot status_{};
    StateSignals lastSignals_{};

    HANDLE explorerHandle_ = nullptr;
    HANDLE explorerWait_ = nullptr;
    ExplorerWaitContext* explorerWaitCtx_ = nullptr;
    DWORD watchedExplorerPid_ = 0;
    ExplorerWatchGate explorerWatchGate_;

    HANDLE renderHandle_ = nullptr;
    HANDLE renderWait_ = nullptr;
    bool renderOwned_ = false;
    // F2/P1-1B: guards ensure_render_helper_running against concurrent double-spawn.
    std::atomic<bool> renderSpawnInFlight_{ false };
    RenderRestartBudget renderRestartBudget_;
    RenderLifecycleController renderLifecycle_;
    SessionPowerState sessionPowerState_{};
    bool hasSessionDisplayStatus_ = false;
    bool wtsSessionNotifyRegistered_ = false;
    HPOWERNOTIFY consoleDisplayNotify_ = nullptr;
    HPOWERNOTIFY sessionDisplayNotify_ = nullptr;
    HPOWERNOTIFY suspendResumeNotify_ = nullptr;
    HDEVNOTIFY monitorDeviceNotify_ = nullptr;
    bool sessionResumeTimerActive_ = false;
    bool topologyDebounceTimerActive_ = false;
    bool renderReadyReplayTimerActive_ = false;
    uint32_t renderReadyReplayAttempts_ = 0u;
    std::unordered_set<uint32_t> tapSurfaceReadyMonitors_;
    std::atomic<bool> attachInProgress_{ false };
    std::atomic<bool> renderWorkerActive_{ false };
    bool renderRetryTimerActive_ = false;
    bool renderIdleTimerActive_ = false;
    bool truthWatchdogTimerActive_ = false;
    bool werAttributionTimerActive_ = false;
    DWORD pendingWerPid_ = 0;
    uint64_t pendingWerExitTickMs_ = 0;
    uint32_t pendingWerStep_ = 0;
    std::atomic<uint64_t> resetCommandEpoch_{ 0 };
    std::atomic<uint64_t> resetCompletedEpoch_{ 0 };
    std::atomic<bool> shuttingDown_{ false };

    std::mutex dispatchMutex_;
    std::condition_variable dispatchCv_;
    DaemonDispatchQueue dispatchQueue_;
    MonitorAnalysisRetryTracker analysisRetryTracker_;
    std::atomic<bool> dispatchStop_{ false };
    std::atomic<uint64_t> resetEpoch_{ 0 };
    std::thread dispatchWorker_;

    std::mutex motionDispatchMutex_;
    std::condition_variable motionDispatchCv_;
    DaemonDispatchQueue motionDispatchQueue_;
    std::atomic<bool> motionDispatchStop_{ false };
    std::thread motionDispatchWorker_;
    std::mutex surfaceOwnershipMutex_;
    std::unordered_map<uint32_t, PendingSurfaceOwnership> pendingSurfaceOwnership_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*pCmdLine*/, int /*nCmdShow*/) {
    // Match TAP and render worker physical-pixel coordinates. Without per-monitor DPI awareness
    // EnumDisplayMonitors returns virtualized rects on >100% scaling, so monitor keys computed
    // here never match TAP/worker keys and analysis/surface routing stalls at T1.
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        SetProcessDPIAware();
    }
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int exitCode = 0;
    bool handledCli = false;
    bool tryMode = false;

    if (argv) {
        std::vector<std::wstring> args;
        if (argc > 1) {
            args.reserve(static_cast<size_t>(argc - 1));
            for (int i = 1; i < argc; ++i) {
                args.emplace_back(argv[i]);
            }
        }
        const DaemonCliOptions cli = parse_daemon_cli_args(args);
        if (cli.tryMode) {
            // --try takes precedence and never mutates autostart registry or config.json.
            tryMode = true;
        } else if (cli.selfCheck) {
            exitCode = run_self_check();
            handledCli = true;
        } else if (cli.detachTap) {
            exitCode = run_detach_tap();
            handledCli = true;
        } else if (cli.installAutostart) {
            exitCode = install_autostart() ? 0 : 1;
            handledCli = true;
        } else if (cli.uninstallAutostart) {
            exitCode = uninstall_autostart() ? 0 : 1;
            handledCli = true;
        }
        LocalFree(argv);
    }

    if (!handledCli) {
        RoundlyDaemonApp app(tryMode);
        exitCode = app.run(hInstance);
    }

    if (SUCCEEDED(coHr)) {
        CoUninitialize();
    }
    return exitCode;
}
