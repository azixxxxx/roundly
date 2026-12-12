#include "config_store.h"
#include "ipc_server.h"
#include "profile_loader.h"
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
#include <objbase.h>
#include <shellapi.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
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
    RoundlyConfigSnapshot preset = make_preset_config(0);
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
    std::printf("  Explorer PID:        %lu\n", static_cast<unsigned long>(explorerPid));
    std::printf("  Conflict Detected:   %s%s%s\n",
        conflict.detected ? "YES (" : "NO",
        conflict.detected ? conflict.conflictName.c_str() : "",
        conflict.detected ? ")" : "");
    std::fflush(stdout);

    return allOk ? 0 : 1;
}

bool write_backup_atomic_no_replace(const std::wstring& backupPath, const std::string& content) {
    if (backupPath.empty()) return false;
    auto sep = backupPath.find_last_of(L"\\/");
    if (sep != std::wstring::npos) {
        if (!ensure_directory_exists(backupPath.substr(0, sep))) {
            return false;
        }
    }

    static std::atomic<uint64_t> tmpSeq{ 1 };
    wchar_t tmpSuffix[64]{};
    swprintf_s(tmpSuffix, L".tmp.%lu.%llu", GetCurrentProcessId(), tmpSeq.fetch_add(1, std::memory_order_relaxed));
    std::wstring tmpPath = backupPath + tmpSuffix;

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

    DWORD totalWritten = 0;
    BOOL ok = TRUE;
    while (totalWritten < content.size()) {
        DWORD wr = 0;
        if (!WriteFile(h, content.data() + totalWritten, static_cast<DWORD>(content.size() - totalWritten), &wr, nullptr) || wr == 0) {
            ok = FALSE;
            break;
        }
        totalWritten += wr;
    }
    if (ok) {
        ok = FlushFileBuffers(h);
    }
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), backupPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(tmpPath.c_str());
        return err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS;
    }
    return true;
}

void backup_pre_schema3_if_missing(const std::wstring& configPath, const RoundlyConfigSnapshot& preMigrationCfg) {
    if (configPath.empty()) return;
    const std::wstring backupPath = configPath + L".bak-pre-schema3";
    if (GetFileAttributesW(backupPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    write_backup_atomic_no_replace(backupPath, serialize_config_to_json(preMigrationCfg));
}

bool try_normalize_apply_preset_code(uint32_t rawCode, uint32_t& outSchema3Code) noexcept {
    const DecodedPresetCode d = decode_preset_code(rawCode);
    if (d.isFutureSchema || !d.validThemeId) {
        return false;
    }
    if ((d.schema == kPresetSchemaV1 || d.schema == kPresetSchemaV2) &&
        (rawCode & kPresetThemeIdMask) == kReservedRemovedAeroThemeId) {
        return false;
    }
    outSchema3Code = encode_preset_schema3(d.themeId, d.variant, d.compactPref);
    return true;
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
    if (preset_schema(curNormalized.activePresetIndex) <= kPresetSchemaV3) {
        migrate_config_snapshot(curNormalized);
    }
    const uint32_t prevTheme = preset_theme(curNormalized.activePresetIndex);
    const RoundlyConfigSnapshot prevByCode = make_preset_config(curNormalized.activePresetIndex);
    const RoundlyConfigSnapshot prevByTheme = make_preset_config(prevTheme);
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
            is_untouched_state_rule(curRule, prevByCode.states[i]) ||
            is_untouched_state_rule(curRule, prevByTheme.states[i]) ||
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
    RoundlyDaemonApp()
        : exeDir_(get_exe_dir()),
          configStore_(default_config_path()),
          watchdog_(default_roundly_data_dir()),
          osBuild_(query_os_build_string()) {}

    ~RoundlyDaemonApp() {
        shutdown();
    }

    int run(HINSTANCE hInst) {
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

        // 1b. Install crash handlers & rotating logger (out-of-process only)
        const std::wstring dataDir = roundly::log::resolve_data_dir();
        roundly::log::install_crash_handlers(dataDir + L"\\dumps", L"roundlyd");
        roundly::log::global_logger().start(dataDir + L"\\logs", L"roundlyd");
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
            if (!configStore_.load(config_)) {
                config_ = make_preset_config(0);
                configStore_.save(config_);
            }
            const bool loadedDb = !profilesPath.empty() && load_profiles_from_file(profilesPath, profileDb_);
            activeProfile_ = select_profile_for_build(profileDb_, buildVer.build, buildVer.ubr);
            if (!loadedDb) {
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
            watchdog_.initialize();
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

        // 4. Start asynchronous IPC dispatch worker (for talking to TAP & render helper without blocking WndProc)
        start_dispatch_worker();

        // 5. Start Named Pipe IPC server (kDaemonPipeName)
        if (!start_ipc_server()) {
            shutdown();
            return 4;
        }

        // 6. Initialize Tray Icon
        TrayCallbacks trayCb{};
        trayCb.onOpenSettings = [this]() { launch_settings_app(exeDir_); };
        trayCb.onSelectPreset = [this](uint32_t presetIdx) { apply_preset(presetIdx); };
        trayCb.onToggleEnabled = [this]() { toggle_enabled(); };
        trayCb.onResetTaskbar = [this]() { reset_taskbar(); };
        trayCb.onExitSafeMode = [this]() { exit_safe_mode(); };
        trayCb.onExit = [this]() {
            if (hwnd_) PostMessageW(hwnd_, kMsgQuitDaemon, 0, 0);
        };
        tray_.create(hwnd_, std::move(trayCb), build_tray_state());

        // 7. Start event-driven state monitor (zero timer polling)
        stateMonitor_.start(
            hwnd_,
            [this](const StateSignals& signals, DynamicStateId state) {
                on_state_changed(signals, state);
            },
            [this]() {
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
    enum class DispatchKind {
        PushConfig,
        PushSelectorProfile,
        ForwardLayout,
        ForwardSurface,
        RequestAndForwardSurface,
        NotifyWallpaperChanged,
        ResetAll
    };

    struct DispatchItem {
        DispatchKind kind = DispatchKind::PushConfig;
        RoundlyConfigSnapshot config{};
        RoundlySelectorProfile selectorProfile{};
        RoundlyLayoutFrame layout{};
        RoundlySurfaceTransferPayload surface{};
        uint32_t targetPid = 0;
        uint32_t monitorKey = 0;
        uint32_t widthPx = 0;
        uint32_t heightPx = 0;
    };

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

    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (tray_.handle_window_message(msg, wParam, lParam)) {
            return 0;
        }
        if (stateMonitor_.handle_window_message(msg, wParam, lParam)) {
            return 0;
        }

        switch (msg) {
            case kMsgExplorerExited:
                on_explorer_exited();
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
            case kMsgQuitDaemon:
                DestroyWindow(hwnd);
                return 0;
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
        h.onGetConfig = [this]() {
            std::lock_guard<std::mutex> lock(stateMutex_);
            return config_;
        };
        h.onSetConfig = [this](const RoundlyConfigSnapshot& nextCfg) {
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                RoundlyConfigSnapshot normalized = nextCfg;
                normalized.protocolVersion = kProtocolVersion;
                if (normalized.revision == 0) normalized.revision = 1;
                const uint32_t preSchema = preset_schema(normalized.activePresetIndex);
                if (preSchema <= kPresetSchemaV3) {
                    const RoundlyConfigSnapshot preMigration = normalized;
                    if (migrate_config_snapshot(normalized) && preSchema < kPresetSchemaV3) {
                        backup_pre_schema3_if_missing(configStore_.path(), preMigration);
                    }
                }
                config_ = normalized;
                configStore_.save(config_);
                status_.appliedRevision = config_.revision;
            }
            enqueue_effective_config_push();
            if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            return true;
        };
        h.onGetStatus = [this]() {
            RoundlyStatusSnapshot snapshot{};
            bool canQueryRender = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                snapshot = status_;
                canQueryRender = (status_.safeModeActive == 0 && status_.conflictDetected == 0);
            }
            if (canQueryRender) {
                RoundlyIpcHeader rHdr{};
                std::vector<uint8_t> rPayload;
                if (ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::GetStatus, nullptr, 0, rHdr, rPayload, 120) &&
                    rHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::GetStatus) &&
                    rPayload.size() == sizeof(RoundlyStatusSnapshot)) {
                    RoundlyStatusSnapshot renderSt{};
                    std::memcpy(&renderSt, rPayload.data(), sizeof(renderSt));
                    snapshot.lastRenderGpuMs = renderSt.lastRenderGpuMs;
                    snapshot.activeRenderTier = renderSt.activeRenderTier;
                    if (renderSt.liveWallpaperDetected != 0) {
                        snapshot.liveWallpaperDetected = 1;
                    }
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    status_.lastRenderGpuMs = snapshot.lastRenderGpuMs;
                    status_.activeRenderTier = snapshot.activeRenderTier;
                }
            }
            return snapshot;
        };
        h.onResetTaskbar = [this]() {
            reset_taskbar();
            return true;
        };
        h.onApplyPreset = [this](uint32_t presetIdx) {
            return apply_preset(presetIdx);
        };
        h.onLayoutUpdate = [this](const RoundlyLayoutFrame& frame) {
            DispatchItem item{};
            item.kind = DispatchKind::ForwardLayout;
            item.layout = frame;
            enqueue_dispatch(item);

            if (frame.monitorIndex != 0) {
                uint32_t targetPid = 0;
                bool needSurface = false;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    if (status_.explorerPid != 0 &&
                        status_.safeModeActive == 0 &&
                        status_.conflictDetected == 0 &&
                        transferredMonitors_.find(frame.monitorIndex) == transferredMonitors_.end()) {
                        transferredMonitors_.insert(frame.monitorIndex);
                        targetPid = status_.explorerPid;
                        needSurface = true;
                    }
                }
                if (needSurface && targetPid != 0) {
                    DispatchItem surfItem{};
                    surfItem.kind = DispatchKind::RequestAndForwardSurface;
                    surfItem.targetPid = targetPid;
                    surfItem.monitorKey = frame.monitorIndex;
                    surfItem.widthPx = frame.widthPx;
                    surfItem.heightPx = frame.heightPx;
                    enqueue_dispatch(surfItem);
                }
            }
            return true;
        };
        h.onTransferSurfaceHandle = [this](const RoundlySurfaceTransferPayload& payload) {
            DispatchItem item{};
            item.kind = DispatchKind::ForwardSurface;
            item.surface = payload;
            enqueue_dispatch(item);
            return true;
        };
        h.onTapHeartbeat = [this](uint32_t explorerPid) {
            bool attachTransition = false;
            uint32_t effectivePid = explorerPid;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                watchdog_.clear_injection_marker();
                const bool wasAttached = (status_.tapAttached != 0);
                const uint32_t prevPid = status_.explorerPid;
                status_.tapAttached = 1;
                if (explorerPid != 0) {
                    status_.explorerPid = explorerPid;
                } else {
                    effectivePid = status_.explorerPid;
                }
                attachTransition = !wasAttached || (explorerPid != 0 && prevPid != explorerPid);
                if (attachTransition) {
                    transferredMonitors_.clear();
                }
            }
            if (attachTransition) {
                if (effectivePid != 0) {
                    DispatchItem surfItem{};
                    surfItem.kind = DispatchKind::RequestAndForwardSurface;
                    surfItem.targetPid = effectivePid;
                    surfItem.monitorKey = 0;
                    enqueue_dispatch(surfItem);
                }
                enqueue_selector_profile_push();
                enqueue_effective_config_push();
                if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            }
            return true;
        };
        h.onExitSafeMode = [this]() {
            exit_safe_mode();
            return true;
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
                std::string("TAP RoleHealth profile=") + health.profileId +
                    " found=" + std::to_string(health.foundRoleMask) +
                    " critical=" + std::to_string(health.criticalRoleMask) +
                    " nodes=" + std::to_string(health.totalNodesSeen) +
                    " observe=" + std::to_string(health.observationOnly) +
                    " allowStyle=" + std::to_string(health.stylingAllowed));
            return true;
        };
        return ipcServer_.start(kDaemonPipeName, std::move(h));
    }

    void start_dispatch_worker() {
        dispatchStop_.store(false, std::memory_order_release);
        dispatchWorker_ = std::thread([this]() {
            while (true) {
                DispatchItem item{};
                {
                    std::unique_lock<std::mutex> lock(dispatchMutex_);
                    dispatchCv_.wait(lock, [this]() {
                        return dispatchStop_.load(std::memory_order_acquire) || !dispatchQueue_.empty();
                    });
                    if (dispatchStop_.load(std::memory_order_acquire) && dispatchQueue_.empty()) {
                        break;
                    }
                    item = dispatchQueue_.front();
                    dispatchQueue_.pop_front();
                }

                const uint64_t epochAtDequeue = resetEpoch_.load(std::memory_order_acquire);
                RoundlyIpcHeader respHdr{};
                std::vector<uint8_t> respPayload;
                switch (item.kind) {
                    case DispatchKind::PushConfig: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::SetConfig, &item.config, sizeof(item.config), respHdr, respPayload, 500);
                        RoundlyConfigSnapshot tapCfg = item.config;
                        if (tapCfg.baseMaterial.preferredTier == static_cast<uint32_t>(RenderTier::Auto)) {
                            RoundlyIpcHeader stHdr{};
                            std::vector<uint8_t> stPayload;
                            if (ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::GetStatus, nullptr, 0, stHdr, stPayload, 200) &&
                                stHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::GetStatus) &&
                                stPayload.size() == sizeof(RoundlyStatusSnapshot)) {
                                RoundlyStatusSnapshot renderSt{};
                                std::memcpy(&renderSt, stPayload.data(), sizeof(renderSt));
                                {
                                    std::lock_guard<std::mutex> lock(stateMutex_);
                                    renderAutoTier_ = static_cast<RenderTier>(renderSt.activeRenderTier);
                                }
                                if (renderSt.activeRenderTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive)) {
                                    tapCfg.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                                }
                            }
                        }
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        ipc_client_request(kTapPipeName, RoundlyIpcMsgType::SetConfig, &tapCfg, sizeof(tapCfg), respHdr, respPayload, 500);
                        break;
                    }
                    case DispatchKind::PushSelectorProfile:
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        ipc_client_request(kTapPipeName, RoundlyIpcMsgType::SetSelectorProfile, &item.selectorProfile, sizeof(item.selectorProfile), respHdr, respPayload, 500);
                        break;
                    case DispatchKind::ForwardLayout:
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::LayoutUpdate, &item.layout, sizeof(item.layout), respHdr, respPayload, 500);
                        break;
                    case DispatchKind::ForwardSurface:
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        ipc_client_request(kTapPipeName, RoundlyIpcMsgType::TransferSurfaceHandle, &item.surface, sizeof(item.surface), respHdr, respPayload, 500);
                        break;
                    case DispatchKind::NotifyWallpaperChanged: {
                        if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                        {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            renderAutoTier_ = RenderTier::Auto;
                        }
                        const bool acked =
                            ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::WallpaperChanged, nullptr, 0, respHdr, respPayload, 500) &&
                            respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack);
                        if (acked) {
                            std::unique_lock<std::mutex> waitLock(dispatchMutex_);
                            dispatchCv_.wait_for(waitLock, std::chrono::milliseconds(340), [this, epochAtDequeue]() {
                                return dispatchStop_.load(std::memory_order_acquire) ||
                                       resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue;
                            });
                            waitLock.unlock();
                            if (!dispatchStop_.load(std::memory_order_acquire) &&
                                resetEpoch_.load(std::memory_order_acquire) == epochAtDequeue) {
                                RoundlyIpcHeader stHdr{};
                                std::vector<uint8_t> stPayload;
                                if (ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::GetStatus, nullptr, 0, stHdr, stPayload, 1500) &&
                                    stHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::GetStatus) &&
                                    stPayload.size() == sizeof(RoundlyStatusSnapshot)) {
                                    RoundlyStatusSnapshot renderSt{};
                                    std::memcpy(&renderSt, stPayload.data(), sizeof(renderSt));
                                    std::lock_guard<std::mutex> lock(stateMutex_);
                                    renderAutoTier_ = static_cast<RenderTier>(renderSt.activeRenderTier);
                                    status_.activeRenderTier = renderSt.activeRenderTier;
                                    status_.lastRenderGpuMs = renderSt.lastRenderGpuMs;
                                }
                            }
                        }
                        if (!dispatchStop_.load(std::memory_order_acquire) &&
                            resetEpoch_.load(std::memory_order_acquire) == epochAtDequeue) {
                            enqueue_effective_config_push();
                        }
                        break;
                    }
                    case DispatchKind::RequestAndForwardSurface: {
                        if (item.targetPid == 0) break;
                        RoundlySurfaceRequestPayload req{};
                        req.targetPid = item.targetPid;
                        req.monitorKey = item.monitorKey;
                        req.widthPx = item.widthPx;
                        req.heightPx = item.heightPx;
                        bool gotSurface = false;
                        for (int attempt = 0; attempt < 20 && !dispatchStop_.load(std::memory_order_acquire) && resetEpoch_.load(std::memory_order_acquire) == epochAtDequeue; ++attempt) {
                            if (ipc_client_request(
                                    kRenderPipeName,
                                    RoundlyIpcMsgType::TransferSurfaceHandle,
                                    &req,
                                    sizeof(req),
                                    respHdr,
                                    respPayload,
                                    300)) {
                                gotSurface = true;
                                break;
                            }
                            if (!WaitNamedPipeW(kRenderPipeName, 100)) {
                                Sleep(100);
                            }
                        }
                        if (gotSurface &&
                            respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceHandle) &&
                            respPayload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                            RoundlySurfaceTransferPayload transfer{};
                            std::memcpy(&transfer, respPayload.data(), sizeof(transfer));
                            if (transfer.reserved == 0) {
                                transfer.reserved = item.targetPid;
                            }
                            if (transfer.monitorIndex == 0 && item.monitorKey != 0) {
                                transfer.monitorIndex = item.monitorKey;
                            }
                            if (resetEpoch_.load(std::memory_order_acquire) != epochAtDequeue) break;
                            RoundlyIpcHeader tapHdr{};
                            std::vector<uint8_t> tapPayload;
                            ipc_client_request(
                                kTapPipeName,
                                RoundlyIpcMsgType::TransferSurfaceHandle,
                                &transfer,
                                sizeof(transfer),
                                tapHdr,
                                tapPayload,
                                500);
                        } else if (item.monitorKey != 0) {
                            std::lock_guard<std::mutex> lock(stateMutex_);
                            transferredMonitors_.erase(item.monitorKey);
                        }
                        break;
                    }
                    case DispatchKind::ResetAll:
                        ipc_client_request(kTapPipeName, RoundlyIpcMsgType::ResetTaskbar, nullptr, 0, respHdr, respPayload, 500);
                        ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::ResetTaskbar, nullptr, 0, respHdr, respPayload, 500);
                        break;
                }
            }
        });
    }

    void stop_dispatch_worker() {
        dispatchStop_.store(true, std::memory_order_release);
        dispatchCv_.notify_all();
        if (dispatchWorker_.joinable()) {
            dispatchWorker_.join();
        }
    }

    void enqueue_dispatch(const DispatchItem& item) {
        {
            std::lock_guard<std::mutex> lock(dispatchMutex_);
            if (dispatchQueue_.size() >= 64) {
                dispatchQueue_.pop_front();
            }
            dispatchQueue_.push_back(item);
        }
        dispatchCv_.notify_one();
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

    void enqueue_effective_config_push() {
        RoundlyConfigSnapshot effectiveSnap{};
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            EffectiveConfig eff = resolve_effective_config(config_, lastSignals_);
            effectiveSnap = config_;
            effectiveSnap.enabled = (eff.enabled && status_.safeModeActive == 0 && status_.conflictDetected == 0) ? 1u : 0u;
            effectiveSnap.baseMaterial = eff.material;
            effectiveSnap.baseLayout = eff.layout;
            if ((lastSignals_.liveWallpaperDetected || lastSignals_.batterySaver) &&
                effectiveSnap.baseMaterial.preferredTier == static_cast<uint32_t>(RenderTier::Auto)) {
                effectiveSnap.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
            } else if (effectiveSnap.baseMaterial.preferredTier == static_cast<uint32_t>(RenderTier::Auto) &&
                       renderAutoTier_ == RenderTier::T1_CompositionLive) {
                effectiveSnap.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
            }
            status_.activeRenderTier = effectiveSnap.baseMaterial.preferredTier;
        }
        DispatchItem item{};
        item.kind = DispatchKind::PushConfig;
        item.config = effectiveSnap;
        enqueue_dispatch(item);
    }

    TrayMenuState build_tray_state() {
        std::lock_guard<std::mutex> lock(stateMutex_);
        TrayMenuState s{};
        s.enabled = (config_.enabled != 0);
        s.safeMode = (status_.safeModeActive != 0);
        s.activePresetIndex = config_.activePresetIndex;
        if (s.safeMode) {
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
        uint32_t normalizedCode = 0;
        if (!try_normalize_apply_preset_code(presetIdx, normalizedCode)) {
            return false;
        }

        bool needAttach = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            const RoundlyConfigSnapshot current = config_;
            const RoundlyConfigSnapshot targetPreset = make_preset_config(normalizedCode);

            if (preset_schema(current.activePresetIndex) < kPresetSchemaV3) {
                backup_pre_schema3_if_missing(configStore_.path(), current);
            }

            config_ = build_preset_preserving_behavior(current, targetPreset);
            configStore_.save(config_);
            status_.appliedRevision = config_.revision;
            needAttach = (status_.tapAttached == 0 && status_.safeModeActive == 0 && status_.conflictDetected == 0);
        }
        enqueue_effective_config_push();
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            if (needAttach) {
                PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
            }
        }
        return true;
    }

    void toggle_enabled() {
        bool needAttach = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            config_.enabled = (config_.enabled != 0) ? 0u : 1u;
            config_.revision += 1;
            configStore_.save(config_);
            status_.appliedRevision = config_.revision;
            needAttach = (config_.enabled != 0 && status_.tapAttached == 0 &&
                          status_.safeModeActive == 0 && status_.conflictDetected == 0);
        }
        enqueue_effective_config_push();
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            if (needAttach) {
                PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
            }
        }
    }

    void reset_taskbar() {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            config_.enabled = 0;
            config_.revision += 1;
            configStore_.save(config_);
            status_.appliedRevision = config_.revision;
            resetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        RoundlyIpcHeader tapRespHdr{};
        std::vector<uint8_t> tapRespPayload;
        ipc_client_request(kTapPipeName, RoundlyIpcMsgType::ResetTaskbar, nullptr, 0, tapRespHdr, tapRespPayload, 500);
        DispatchItem item{};
        item.kind = DispatchKind::ResetAll;
        {
            std::lock_guard<std::mutex> lock(dispatchMutex_);
            dispatchQueue_.clear();
            dispatchQueue_.push_front(item);
        }
        dispatchCv_.notify_all();
        if (hwnd_) PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
    }

    void exit_safe_mode() {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            watchdog_.reset_safe_mode();
            status_.safeModeActive = 0;
        }
        if (hwnd_) {
            PostMessageW(hwnd_, kMsgSyncTray, 0, 0);
            PostMessageW(hwnd_, kMsgRequestAttach, 0, 0);
        }
    }

    void on_state_changed(const StateSignals& signals, DynamicStateId state) {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastSignals_ = signals;
            status_.activeState = static_cast<uint32_t>(state);
            status_.taskbarEdge = static_cast<uint32_t>(signals.taskbarEdge);
            status_.liveWallpaperDetected = signals.liveWallpaperDetected ? 1u : 0u;
        }
        enqueue_effective_config_push();
    }

    static void CALLBACK explorer_wait_callback(PVOID lpParameter, BOOLEAN /*timerOrWaitFired*/) {
        auto* self = static_cast<RoundlyDaemonApp*>(lpParameter);
        if (self && self->hwnd_) {
            PostMessageW(self->hwnd_, kMsgExplorerExited, 0, 0);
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
        watchedExplorerPid_ = 0;
    }

    void clear_render_watch(bool terminateChild) {
        if (renderWait_) {
            UnregisterWaitEx(renderWait_, INVALID_HANDLE_VALUE);
            renderWait_ = nullptr;
        }
        if (renderHandle_) {
            if (terminateChild) {
                TerminateProcess(renderHandle_, 0);
            }
            CloseHandle(renderHandle_);
            renderHandle_ = nullptr;
        }
    }

    void on_explorer_exited() {
        const DWORD exitedPid = watchedExplorerPid_;
        clear_explorer_watch();

        EventLogCrashCheck crashCheck = check_application_log_for_tap_crash(exitedPid, 120);
        CrashAttribution attribution = CrashAttribution::Unknown;
        if (crashCheck.roundlyTapFaulted) {
            attribution = CrashAttribution::ConfirmedRoundlyTap;
        } else if (crashCheck.foundExplorerCrash) {
            attribution = CrashAttribution::ConfirmedNonRoundly;
        }

        bool safe = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            safe = watchdog_.on_explorer_exited(current_unix_seconds(), attribution);
            status_.tapAttached = 0;
            status_.explorerPid = 0;
            status_.safeModeActive = safe ? 1u : 0u;
            transferredMonitors_.clear();
        }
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
        // Wait passively for Windows to broadcast TaskbarCreated once explorer restarts (zero polling).
    }

    void on_render_exited() {
        clear_render_watch(false);
        if (shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }

        bool canRestart = false;
        uint32_t explorerPid = 0;
        bool tapAttached = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            canRestart = (status_.safeModeActive == 0 && status_.conflictDetected == 0 && config_.enabled != 0);
            explorerPid = status_.explorerPid;
            tapAttached = (status_.tapAttached != 0);
            transferredMonitors_.clear();
            renderAutoTier_ = RenderTier::Auto;
        }
        if (!canRestart) {
            return;
        }

        const ULONGLONG now = GetTickCount64();
        while (!renderRestartTimestamps_.empty() && (now - renderRestartTimestamps_.front()) > 60000ULL) {
            renderRestartTimestamps_.pop_front();
        }
        if (renderRestartTimestamps_.size() >= 3) {
            return; // Bounded restart budget (max 3 per 60s)
        }
        renderRestartTimestamps_.push_back(now);

        ensure_render_helper_running();
        if (tapAttached && explorerPid != 0) {
            DispatchItem surfItem{};
            surfItem.kind = DispatchKind::RequestAndForwardSurface;
            surfItem.targetPid = explorerPid;
            surfItem.monitorKey = 0;
            enqueue_dispatch(surfItem);
            enqueue_effective_config_push();
        }
    }

    void ensure_render_helper_running() {
        if (renderHandle_) {
            if (WaitForSingleObject(renderHandle_, 0) == WAIT_TIMEOUT) {
                return; // Already running
            }
            clear_render_watch(false);
        }

        // Check if roundly_render.exe is already serving kRenderPipeName
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        if (ipc_client_request(kRenderPipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 150)) {
            return;
        }

        std::wstring renderExe = exeDir_ + L"\\roundly_render.exe";
        DWORD attrs = GetFileAttributesW(renderExe.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return;
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::wstring cmdLine = L"\"" + renderExe + L"\"";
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
            renderHandle_ = pi.hProcess;
            RegisterWaitForSingleObject(
                &renderWait_,
                renderHandle_,
                &RoundlyDaemonApp::render_wait_callback,
                this,
                INFINITE,
                WT_EXECUTEONLYONCE);
        }
    }

    void attach_to_explorer_and_render() {
        DWORD explorerPid = get_taskbar_explorer_pid();
        if (explorerPid == 0) {
            return;
        }

        // Register process exit watcher via RegisterWaitForSingleObject
        if (watchedExplorerPid_ != explorerPid) {
            clear_explorer_watch();
            HANDLE hProc = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, explorerPid);
            if (hProc) {
                explorerHandle_ = hProc;
                watchedExplorerPid_ = explorerPid;
                RegisterWaitForSingleObject(
                    &explorerWait_,
                    explorerHandle_,
                    &RoundlyDaemonApp::explorer_wait_callback,
                    this,
                    INFINITE,
                    WT_EXECUTEONLYONCE);
            }
        }

        // Scan for conflicting taskbar stylers/mods in explorer.exe before touching anything
        ConflictInfo conflict = detect_explorer_conflicts(explorerPid);
        bool safeMode = false;
        bool alreadyAttached = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            status_.explorerPid = explorerPid;
            status_.conflictDetected = conflict.detected ? 1u : 0u;
            std::memset(status_.conflictName, 0, sizeof(status_.conflictName));
            if (conflict.detected) {
                strncpy_s(status_.conflictName, sizeof(status_.conflictName), conflict.conflictName.c_str(), _TRUNCATE);
            }
            safeMode = (status_.safeModeActive != 0);
            alreadyAttached = (status_.tapAttached != 0);
        }

        tray_.update_state(build_tray_state());

        if (safeMode || conflict.detected || alreadyAttached) {
            return;
        }

        // Start out-of-process D3D11/DirectComposition render helper if present
        ensure_render_helper_running();

        // Check if an existing TAP is already listening on kTapPipeName (e.g., daemon restart or MSIX update)
        {
            RoundlyIpcHeader helloHdr{};
            std::vector<uint8_t> helloPayload;
            if (ipc_client_request(kTapPipeName, RoundlyIpcMsgType::Hello, nullptr, 0, helloHdr, helloPayload, 150) &&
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
                        transferredMonitors_.clear();
                    }
                    tray_.update_state(build_tray_state());
                    DispatchItem surfItem{};
                    surfItem.kind = DispatchKind::RequestAndForwardSurface;
                    surfItem.targetPid = explorerPid;
                    surfItem.monitorKey = 0;
                    enqueue_dispatch(surfItem);
                    enqueue_selector_profile_push();
                    enqueue_effective_config_push();
                    return;
                }

                roundly::log::global_logger().log(roundly::log::LogLevel::Warn, "daemon",
                    "Detected mismatched/old RoundlyTAP; sending version-agnostic Detach");
                RoundlyIpcHeader detachHdr{};
                std::vector<uint8_t> detachPayload;
                ipc_client_request(kTapPipeName, RoundlyIpcMsgType::Detach, nullptr, 0, detachHdr, detachPayload, 300);
                for (int w = 0; w < 10; ++w) {
                    if (!WaitNamedPipeW(kTapPipeName, 50) && GetLastError() == ERROR_FILE_NOT_FOUND) {
                        break;
                    }
                    Sleep(50);
                }
                Sleep(250);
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

        // Persist crash-loop marker on disk before invoking InitializeXamlDiagnosticsEx
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            watchdog_.mark_injection_started(explorerPid);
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
            roundly::log::global_logger().log(roundly::log::LogLevel::Error, "daemon",
                std::string("InitializeXamlDiagnosticsEx failed (hr=") + hrBuf +
                ", conn=" + connLabel + ", packaged=" + (packaged ? "1" : "0") + ")");
            // Injection itself did not take place (e.g., XAML endpoint unavailable); clear marker cleanly.
            std::lock_guard<std::mutex> lock(stateMutex_);
            watchdog_.clear_injection_marker();
        } else {
            roundly::log::global_logger().log(roundly::log::LogLevel::Info, "daemon",
                std::string("InitializeXamlDiagnosticsEx succeeded (hr=") + hrBuf +
                ", conn=" + connLabel + ", packaged=" + (packaged ? "1" : "0") + ")");
        }
    }

    void shutdown() {
        shuttingDown_.store(true, std::memory_order_release);
        stateMonitor_.stop();
        tray_.destroy();
        ipcServer_.stop();
        stop_dispatch_worker();
        clear_explorer_watch();
        clear_render_watch(true);
        roundly::log::global_logger().log(roundly::log::LogLevel::Info, "daemon", "roundlyd shutdown");
        roundly::log::global_logger().stop();

        if (hwnd_) {
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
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

    CurrentUserSecurityAttributes mutexSecAttrs_;
    HANDLE singleInstanceMutex_ = nullptr;
    HWND hwnd_ = nullptr;

    EventDrivenStateMonitor stateMonitor_;
    DaemonIpcServer ipcServer_;
    TrayIcon tray_;

    std::mutex stateMutex_;
    std::unordered_set<uint32_t> transferredMonitors_;
    RenderTier renderAutoTier_ = RenderTier::Auto;
    RoundlyConfigSnapshot config_{};
    RoundlyStatusSnapshot status_{};
    StateSignals lastSignals_{};

    HANDLE explorerHandle_ = nullptr;
    HANDLE explorerWait_ = nullptr;
    DWORD watchedExplorerPid_ = 0;

    HANDLE renderHandle_ = nullptr;
    HANDLE renderWait_ = nullptr;
    std::deque<ULONGLONG> renderRestartTimestamps_;
    std::atomic<bool> shuttingDown_{ false };

    std::mutex dispatchMutex_;
    std::condition_variable dispatchCv_;
    std::deque<DispatchItem> dispatchQueue_;
    std::atomic<bool> dispatchStop_{ false };
    std::atomic<uint64_t> resetEpoch_{ 0 };
    std::thread dispatchWorker_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*pCmdLine*/, int /*nCmdShow*/) {
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int exitCode = 0;
    bool handledCli = false;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"--self-check") {
                exitCode = run_self_check();
                handledCli = true;
                break;
            } else if (arg == L"--install-autostart") {
                exitCode = install_autostart() ? 0 : 1;
                handledCli = true;
                break;
            } else if (arg == L"--uninstall-autostart") {
                exitCode = uninstall_autostart() ? 0 : 1;
                handledCli = true;
                break;
            }
        }
        LocalFree(argv);
    }

    if (!handledCli) {
        RoundlyDaemonApp app;
        exitCode = app.run(hInstance);
    }

    if (SUCCEEDED(coHr)) {
        CoUninitialize();
    }
    return exitCode;
}
