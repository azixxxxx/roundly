#include "config_store.h"
#include "ipc_server.h"
#include "profile_loader.h"
#include "resource.h"
#include "roundly_ipc.h"
#include "roundly_log.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "state_engine.h"
#include "tray_icon.h"
#include "watchdog.h"

#include <Windows.h>
#include <aclapi.h>
#include <sddl.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace roundly;
using namespace roundly::daemon;

int g_failed = 0;
int g_passed = 0;

void check_impl(bool cond, const char* expr, int line) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

bool approx_eq(float a, float b, float eps = 1e-5f) {
    return std::fabs(a - b) <= eps;
}

bool materials_equal(const GlassMaterialParams& a, const GlassMaterialParams& b) {
    return a.material == b.material &&
           a.preferredTier == b.preferredTier &&
           approx_eq(a.refraction, b.refraction) &&
           approx_eq(a.edgeWidth, b.edgeWidth) &&
           approx_eq(a.dispersion, b.dispersion) &&
           approx_eq(a.blur, b.blur) &&
           approx_eq(a.saturation, b.saturation) &&
           approx_eq(a.smoothK, b.smoothK) &&
           approx_eq(a.tintR, b.tintR) &&
           approx_eq(a.tintG, b.tintG) &&
           approx_eq(a.tintB, b.tintB) &&
           approx_eq(a.tintOpacity, b.tintOpacity) &&
           approx_eq(a.rimDarkening, b.rimDarkening) &&
           approx_eq(a.specularIntensity, b.specularIntensity) &&
           approx_eq(a.specularSharpness, b.specularSharpness) &&
           approx_eq(a.fresnel, b.fresnel) &&
           approx_eq(a.lightDirX, b.lightDirX) &&
           approx_eq(a.lightDirY, b.lightDirY) &&
           a.aeroReflections == b.aeroReflections;
}

bool elem_equal(const ElementStyleParams& a, const ElementStyleParams& b) {
    return a.shape == b.shape &&
           approx_eq(a.cornerRadius, b.cornerRadius) &&
           approx_eq(a.squircleExp, b.squircleExp) &&
           approx_eq(a.padding, b.padding) &&
           approx_eq(a.margin, b.margin) &&
           a.showOwnBackdrop == b.showOwnBackdrop;
}

bool layouts_equal(const LayoutGeometryParams& a, const LayoutGeometryParams& b) {
    return a.mode == b.mode &&
           a.sizeMode == b.sizeMode &&
           approx_eq(a.customThicknessPx, b.customThicknessPx) &&
           approx_eq(a.outerMarginEdge, b.outerMarginEdge) &&
           approx_eq(a.outerMarginEnds, b.outerMarginEnds) &&
           approx_eq(a.islandGap, b.islandGap) &&
           approx_eq(a.capsuleCornerRadius, b.capsuleCornerRadius) &&
           approx_eq(a.squircleExp, b.squircleExp) &&
           a.clickThroughBetweenIslands == b.clickThroughBetweenIslands &&
           a.clickThroughBetweenIcons == b.clickThroughBetweenIcons &&
           a.fittsEdgeExtend == b.fittsEdgeExtend &&
           a.styleTrayOverflow == b.styleTrayOverflow &&
           elem_equal(a.startButton, b.startButton) &&
           elem_equal(a.appButtons, b.appButtons) &&
           elem_equal(a.trayArea, b.trayArea) &&
           elem_equal(a.notificationArea, b.notificationArea);
}

struct ScopedTempDir {
    fs::path path;
    explicit ScopedTempDir(const std::wstring& tag) {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
        wchar_t sub[128]{};
        swprintf_s(sub, L"roundly_daemon_test_%ls_%lu_%llu",
            tag.c_str(), GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
        path = fs::path(tmp) / sub;
        fs::create_directories(path);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// ============================================================================
// 1. State Engine Tests
// ============================================================================
void test_state_engine() {
    std::printf("[TEST] state_engine...\n");

    // Default (Desktop)
    {
        StateSignals s{};
        CHECK(resolve_dynamic_state(s) == DynamicStateId::Desktop);
    }

    // Priority chain: FullscreenApp -> BatterySaver -> StartOpen -> SearchOpen -> MaximizedWindow -> VisibleWindow -> Desktop
    {
        StateSignals s{};
        s.visibleWindow = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::VisibleWindow);

        s.maximizedWindow = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::MaximizedWindow);

        s.searchOpen = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::SearchOpen);

        s.startOpen = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::StartOpen);

        s.batterySaver = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::BatterySaver);

        s.fullscreenApp = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::FullscreenApp);
    }

    // Pairwise dominance checks
    {
        StateSignals s{};
        s.fullscreenApp = true;
        s.startOpen = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::FullscreenApp);

        s = {};
        s.batterySaver = true;
        s.maximizedWindow = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::BatterySaver);

        s = {};
        s.startOpen = true;
        s.searchOpen = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::StartOpen);
    }

    // resolve_effective_config tests
    {
        RoundlyConfigSnapshot cfg = make_preset_config(0); // iOS 26 Islands, has MaximizedWindow & BatterySaver overrides
        StateSignals desktopSig{};
        EffectiveConfig effDesk = resolve_effective_config(cfg, desktopSig);
        CHECK(effDesk.enabled == true);
        CHECK(effDesk.state == DynamicStateId::Desktop);
        CHECK(effDesk.layout.mode == static_cast<uint32_t>(LayoutMode::Islands));
        CHECK(materials_equal(effDesk.material, cfg.baseMaterial));

        // Fresh preset 0 has MaximizedWindow disabled by default -> floating Islands stay floating
        StateSignals maxSig{};
        maxSig.maximizedWindow = true;
        maxSig.visibleWindow = true;
        EffectiveConfig effMaxDefault = resolve_effective_config(cfg, maxSig);
        CHECK(effMaxDefault.state == DynamicStateId::MaximizedWindow);
        CHECK(effMaxDefault.layout.mode == static_cast<uint32_t>(LayoutMode::Islands));

        // When user explicitly enables MaximizedWindow override, it switches floating islands to Docked
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 1;
        EffectiveConfig effMax = resolve_effective_config(cfg, maxSig);
        CHECK(effMax.state == DynamicStateId::MaximizedWindow);
        CHECK(effMax.layout.mode == static_cast<uint32_t>(LayoutMode::Docked));

        // BatterySaver beats MaximizedWindow and switches material to Clear + T0_Static
        StateSignals batSig = maxSig;
        batSig.batterySaver = true;
        EffectiveConfig effBat = resolve_effective_config(cfg, batSig);
        CHECK(effBat.state == DynamicStateId::BatterySaver);
        CHECK(effBat.material.material == static_cast<uint32_t>(MaterialKind::Clear));
        CHECK(effBat.material.preferredTier == static_cast<uint32_t>(RenderTier::T0_Static));

        // Disabled override falls back to base
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 0;
        EffectiveConfig effMaxDisabled = resolve_effective_config(cfg, maxSig);
        CHECK(effMaxDisabled.state == DynamicStateId::MaximizedWindow);
        CHECK(effMaxDisabled.layout.mode == static_cast<uint32_t>(LayoutMode::Islands));

        // Global enabled == 0 keeps enabled false and does not apply overrides
        cfg.enabled = 0;
        EffectiveConfig effGlobalOff = resolve_effective_config(cfg, batSig);
        CHECK(effGlobalOff.enabled == false);
        CHECK(materials_equal(effGlobalOff.material, cfg.baseMaterial));
    }

    // EventDrivenStateMonitor sleep resume (WM_POWERBROADCAST PBT_APMRESUME*) notifications
    {
        HWND testHwnd = CreateWindowExW(
            0, L"STATIC", L"RoundlyStateResumeTest", 0,
            0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(testHwnd != nullptr);
        if (testHwnd) {
            int stateCbCount = 0;
            int wpCbCount = 0;
            EventDrivenStateMonitor monitor;
            const bool started = monitor.start(
                testHwnd,
                [&](const StateSignals&, DynamicStateId) { ++stateCbCount; },
                nullptr,
                [&]() { ++wpCbCount; });
            CHECK(started);

            const int baseStateCb = stateCbCount;
            const int baseWpCb = wpCbCount;
            CHECK(!monitor.handle_window_message(WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0));
            CHECK(stateCbCount > baseStateCb);
            CHECK(wpCbCount > baseWpCb);

            const int afterAutoState = stateCbCount;
            const int afterAutoWp = wpCbCount;
            CHECK(!monitor.handle_window_message(WM_POWERBROADCAST, PBT_APMRESUMESUSPEND, 0));
            CHECK(stateCbCount > afterAutoState);
            CHECK(wpCbCount > afterAutoWp);

            monitor.stop();
            DestroyWindow(testHwnd);
        }
    }
}

// ============================================================================
// 2. Watchdog Tests (Crash-loop, Safe Mode, Conflicts, Staging)
// ============================================================================
void test_watchdog() {
    std::printf("[TEST] watchdog...\n");

    // 2a. Two crashes within < 60 seconds -> Safe Mode activated & persisted
    {
        ScopedTempDir dir(L"wd_crash_fast");
        Watchdog wd(dir.path.wstring());
        CHECK(!wd.initialize(1000));
        CHECK(!wd.is_safe_mode());

        // Injection 1 -> explorer crashes at t=1010 before heartbeat
        CHECK(wd.mark_injection_started(1234, 1005));
        CHECK(wd.has_injection_marker());
        CHECK(!wd.on_explorer_exited(1010));
        CHECK(!wd.is_safe_mode());
        CHECK(!wd.has_injection_marker());
        CHECK(wd.recent_crash_count(1010) == 1);

        // Injection 2 -> explorer crashes at t=1045 (35s later < 60s) -> Safe Mode!
        CHECK(wd.mark_injection_started(1235, 1040));
        CHECK(wd.on_explorer_exited(1045));
        CHECK(wd.is_safe_mode());
        CHECK(wd.recent_crash_count(1045) == 2);

        // Reload in a fresh Watchdog instance -> Safe Mode stays active
        Watchdog wdReload(dir.path.wstring());
        CHECK(wdReload.initialize(1050));
        CHECK(wdReload.is_safe_mode());

        // Reset Safe Mode -> exits cleanly
        CHECK(wdReload.reset_safe_mode());
        CHECK(!wdReload.is_safe_mode());
        CHECK(wdReload.recent_crash_count(1055) == 0);

        // Fresh reload after reset -> normal mode
        Watchdog wdAfterReset(dir.path.wstring());
        CHECK(!wdAfterReset.initialize(1060));
        CHECK(!wdAfterReset.is_safe_mode());
    }

    // 2b. Two crashes separated by > 60 seconds -> Normal (NOT Safe Mode)
    {
        ScopedTempDir dir(L"wd_crash_slow");
        Watchdog wd(dir.path.wstring());
        CHECK(!wd.initialize(2000));

        CHECK(wd.mark_injection_started(2001, 2000));
        CHECK(!wd.on_explorer_exited(2010));
        CHECK(!wd.is_safe_mode());

        // 75 seconds later (> 60s window) -> first crash pruned -> NOT Safe Mode
        CHECK(wd.mark_injection_started(2002, 2080));
        CHECK(!wd.on_explorer_exited(2085));
        CHECK(!wd.is_safe_mode());
        CHECK(wd.recent_crash_count(2085) == 1);
    }

    // 2c. Heartbeat clears marker -> subsequent explorer exit does NOT trigger crash or Safe Mode
    {
        ScopedTempDir dir(L"wd_heartbeat");
        Watchdog wd(dir.path.wstring());
        CHECK(!wd.initialize(3000));

        for (int i = 0; i < 4; ++i) {
            int64_t t = 3000 + i * 5;
            CHECK(wd.mark_injection_started(3000 + i, t));
            CHECK(wd.has_injection_marker());
            CHECK(wd.clear_injection_marker());
            CHECK(!wd.has_injection_marker());
            CHECK(!wd.on_explorer_exited(t + 2));
            CHECK(!wd.is_safe_mode());
        }
        CHECK(wd.recent_crash_count(3030) == 0);
    }

    // 2d. Stale marker left on disk on startup counts as crash
    {
        ScopedTempDir dir(L"wd_stale_marker");
        {
            Watchdog wd1(dir.path.wstring());
            CHECK(!wd1.initialize(4000));
            CHECK(wd1.mark_injection_started(4100, 4001));
            // Simulate abrupt crash without clearing marker
        }
        {
            Watchdog wd2(dir.path.wstring());
            CHECK(!wd2.initialize(4010)); // 1st crash recorded
            CHECK(wd2.recent_crash_count(4010) == 1);
            CHECK(wd2.mark_injection_started(4101, 4015));
        }
        {
            Watchdog wd3(dir.path.wstring());
            CHECK(wd3.initialize(4025)); // 2nd crash within 15s -> Safe Mode!
            CHECK(wd3.is_safe_mode());
        }
    }

    // 2e. Conflict detector (pure module list, zero live explorer touch)
    {
        std::vector<std::wstring> cleanMods = {
            L"C:\\Windows\\explorer.exe",
            L"C:\\Windows\\System32\\ntdll.dll",
            L"C:\\Windows\\System32\\Windows.UI.Xaml.dll",
            L"C:\\Users\\Test\\AppData\\Local\\Roundly\\stage\\RoundlyTAP_1.0.0_12345.dll"
        };
        ConflictInfo cClean = detect_conflict_in_module_list(cleanMods);
        CHECK(!cClean.detected);

        std::vector<std::wstring> ttbMods = cleanMods;
        ttbMods.push_back(L"C:\\Program Files\\WindowsApps\\TranslucentTB\\ExplorerTAP.dll");
        ConflictInfo cTtb = detect_conflict_in_module_list(ttbMods);
        CHECK(cTtb.detected);
        CHECK(cTtb.conflictName.find("ExplorerTAP") != std::string::npos ||
              cTtb.conflictName.find("TranslucentTB") != std::string::npos);

        std::vector<std::wstring> whMods = cleanMods;
        whMods.push_back(L"C:\\ProgramData\\Windhawk\\Engine\\Mods\\64\\windhawk.dll");
        ConflictInfo cWh = detect_conflict_in_module_list(whMods);
        CHECK(cWh.detected);
        CHECK(cWh.conflictName.find("Windhawk") != std::string::npos);

        std::vector<std::wstring> stylerMods = cleanMods;
        stylerMods.push_back(L"C:\\ProgramData\\Windhawk\\Engine\\Mods\\64\\windows-11-taskbar-styler_1.3.dll");
        ConflictInfo cStyler = detect_conflict_in_module_list(stylerMods);
        CHECK(cStyler.detected);
        CHECK(cStyler.conflictName.find("Taskbar Styler") != std::string::npos);
    }

    // 2f. Versioned DLL staging & cleanup in isolated %TEMP%
    {
        ScopedTempDir dir(L"wd_stage");
        fs::path dummySrc = dir.path / L"RoundlyTAP.dll";
        {
            std::ofstream ofs(dummySrc, std::ios::binary);
            ofs << "DUMMY_ROUNDLY_TAP_PAYLOAD_V1";
        }
        fs::path stageDir = dir.path / L"stage";

        StagedDllResult s1 = stage_tap_dll(dummySrc.wstring(), stageDir.wstring(), L"1.2.3", 1001);
        StagedDllResult s2 = stage_tap_dll(dummySrc.wstring(), stageDir.wstring(), L"1.2.3", 1002);
        StagedDllResult s3 = stage_tap_dll(dummySrc.wstring(), stageDir.wstring(), L"1.2.3", 1003);
        CHECK(s1.ok && s2.ok && s3.ok);
        CHECK(s1.stagedPath != s2.stagedPath && s2.stagedPath != s3.stagedPath);
        CHECK(fs::exists(s1.stagedPath) && fs::exists(s2.stagedPath) && fs::exists(s3.stagedPath));
        CHECK(s3.stagedPath.find(L"RoundlyTAP_1.2.3_1003.dll") != std::wstring::npos);

        // Verify staged content matches original
        std::ifstream ifs(s3.stagedPath, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        CHECK(content == "DUMMY_ROUNDLY_TAP_PAYLOAD_V1");

        // Cleanup keeping s3 and maxKeep = 1 -> removes s1 and s2
        size_t removed = cleanup_old_staged_dlls(stageDir.wstring(), s3.stagedPath, 1);
        CHECK(removed == 2);
        CHECK(fs::exists(s3.stagedPath));
        CHECK(!fs::exists(s1.stagedPath));
        CHECK(!fs::exists(s2.stagedPath));
    }
}

// ============================================================================
// 3. ConfigStore Round-Trip & Atomic Write Tests
// ============================================================================
void test_config_store() {
    std::printf("[TEST] config_store...\n");

    ScopedTempDir dir(L"cfg_store");
    fs::path cfgPath = dir.path / L"nested" / L"config.json";
    ConfigStore store(cfgPath.wstring());

    // Missing file returns false and gives valid preset 0
    RoundlyConfigSnapshot loaded{};
    CHECK(!store.load(loaded));
    CHECK(loaded.protocolVersion == kProtocolVersion);

    // Construct heavily customized RoundlyConfigSnapshot to test every field (Schema 3 custom)
    RoundlyConfigSnapshot custom = make_preset_config(encode_preset_schema3(4u, kVariantCustom));
    custom.revision = 42;
    custom.enabled = 1;
    custom.activePresetIndex = encode_preset_schema3(4u, kVariantCustom);
    custom.baseMaterial.material = static_cast<uint32_t>(MaterialKind::LiquidGlassIos27);
    custom.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T3_LiveExact);
    custom.baseMaterial.refraction = 19.25f;
    custom.baseMaterial.edgeWidth = 17.5f;
    custom.baseMaterial.dispersion = 2.75f;
    custom.baseMaterial.blur = 3.25f;
    custom.baseMaterial.saturation = 1.38f;
    custom.baseMaterial.smoothK = 5.5f;
    custom.baseMaterial.tintR = 0.81f;
    custom.baseMaterial.tintG = 0.88f;
    custom.baseMaterial.tintB = 0.99f;
    custom.baseMaterial.tintOpacity = 0.19f;
    custom.baseMaterial.rimDarkening = 0.22f;
    custom.baseMaterial.specularIntensity = 0.77f;
    custom.baseMaterial.specularSharpness = 28.5f;
    custom.baseMaterial.fresnel = 1.05f;
    custom.baseMaterial.lightDirX = -0.42f;
    custom.baseMaterial.lightDirY = -0.91f;
    custom.baseMaterial.aeroReflections = 2; // bit 0 stripped in Schema 3; upper bits preserved

    custom.baseLayout.mode = static_cast<uint32_t>(LayoutMode::IndividualElements);
    custom.baseLayout.sizeMode = static_cast<uint32_t>(TaskbarSizeMode::Custom);
    custom.baseLayout.customThicknessPx = 54.0f;
    custom.baseLayout.outerMarginEdge = 8.5f;
    custom.baseLayout.outerMarginEnds = 18.0f;
    custom.baseLayout.islandGap = 12.5f;
    custom.baseLayout.capsuleCornerRadius = 20.0f;
    custom.baseLayout.squircleExp = 4.6f;
    custom.baseLayout.clickThroughBetweenIslands = 1;
    custom.baseLayout.clickThroughBetweenIcons = 1;
    custom.baseLayout.fittsEdgeExtend = 0;
    custom.baseLayout.styleTrayOverflow = 0;
    custom.baseLayout.trayArea.padding = 4.5f;
    custom.baseLayout.trayArea.margin = 3.25f;
    custom.baseLayout.trayArea.showOwnBackdrop = 1;

    custom.states[static_cast<size_t>(DynamicStateId::StartOpen)].enabled = 1;
    custom.states[static_cast<size_t>(DynamicStateId::StartOpen)].material = make_material_acrylic();
    custom.states[static_cast<size_t>(DynamicStateId::StartOpen)].layout = make_default_layout(LayoutMode::ChromebookPill);

    CHECK(store.save(custom));
    CHECK(fs::exists(cfgPath));

    RoundlyConfigSnapshot roundTrip{};
    CHECK(store.load(roundTrip));
    CHECK(roundTrip.protocolVersion == custom.protocolVersion);
    CHECK(roundTrip.revision == custom.revision);
    CHECK(roundTrip.enabled == custom.enabled);
    CHECK(roundTrip.activePresetIndex == custom.activePresetIndex);
    CHECK(materials_equal(roundTrip.baseMaterial, custom.baseMaterial));
    CHECK(layouts_equal(roundTrip.baseLayout, custom.baseLayout));
    for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
        CHECK(roundTrip.states[i].enabled == custom.states[i].enabled);
        CHECK(materials_equal(roundTrip.states[i].material, custom.states[i].material));
        CHECK(layouts_equal(roundTrip.states[i].layout, custom.states[i].layout));
    }

    // Verify atomic overwrite leaves no stray .tmp files
    custom.revision = 43;
    CHECK(store.save(custom));
    int tmpCount = 0;
    for (const auto& entry : fs::directory_iterator(cfgPath.parent_path())) {
        if (entry.path().filename().wstring().find(L".tmp.") != std::wstring::npos) {
            ++tmpCount;
        }
    }
    CHECK(tmpCount == 0);

    // Corrupted JSON file returns false and yields valid fallback
    {
        std::ofstream ofs(cfgPath, std::ios::binary | std::ios::trunc);
        ofs << "{ corrupted json !!!";
    }
    RoundlyConfigSnapshot fallback{};
    CHECK(!store.load(fallback));
    CHECK(fallback.protocolVersion == kProtocolVersion);
}

// ============================================================================
// 4. Named Pipe ACL & IPC Round-Trip Tests
// ============================================================================
std::wstring get_current_user_sid_string() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    std::vector<uint8_t> buf(len);
    BOOL ok = GetTokenInformation(token, TokenUser, buf.data(), len, &len);
    CloseHandle(token);
    if (!ok) return {};
    auto* tu = reinterpret_cast<const TOKEN_USER*>(buf.data());
    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(tu->User.Sid, &sidStr) || !sidStr) return {};
    std::wstring res(sidStr);
    LocalFree(sidStr);
    return res;
}

void test_ipc_named_pipe() {
    std::printf("[TEST] ipc_named_pipe (ACL + round-trip)...\n");

    wchar_t pipeBuf[128]{};
    swprintf_s(pipeBuf, L"\\\\.\\pipe\\RoundlyDaemonTest_%lu_%llu",
        GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
    const std::wstring testPipe = pipeBuf;

    std::mutex mtx;
    RoundlyConfigSnapshot stateCfg = make_preset_config(0);
    RoundlyStatusSnapshot stateStatus{};
    stateStatus.protocolVersion = kProtocolVersion;
    stateStatus.daemonPid = GetCurrentProcessId();
    stateStatus.explorerPid = 9999;
    stateStatus.safeModeActive = 1;
    strncpy_s(stateStatus.osBuild, sizeof(stateStatus.osBuild), "26300.10075", _TRUNCATE);

    bool resetCalled = false;
    bool exitSafeCalled = false;
    uint32_t lastHeartbeatPid = 0;
    uint32_t lastLayoutShapes = 0;
    uint64_t lastSurfaceHandle = 0;
    std::string lastLogBatch;
    RoundlyRoleHealthPayload lastRoleHealth{};
    bool gotRoleHealth = false;

    DaemonIpcHandlers handlers{};
    handlers.onGetConfig = [&]() {
        std::lock_guard<std::mutex> lock(mtx);
        return stateCfg;
    };
    handlers.onSetConfig = [&](const RoundlyConfigSnapshot& cfg) {
        std::lock_guard<std::mutex> lock(mtx);
        stateCfg = cfg;
        stateStatus.appliedRevision = cfg.revision;
        return true;
    };
    handlers.onGetStatus = [&]() {
        std::lock_guard<std::mutex> lock(mtx);
        return stateStatus;
    };
    handlers.onResetTaskbar = [&]() {
        std::lock_guard<std::mutex> lock(mtx);
        resetCalled = true;
        return true;
    };
    handlers.onApplyPreset = [&](uint32_t idx) {
        std::lock_guard<std::mutex> lock(mtx);
        stateCfg = make_preset_config(idx);
        stateCfg.revision = 77;
        return true;
    };
    handlers.onLayoutUpdate = [&](const RoundlyLayoutFrame& f) {
        std::lock_guard<std::mutex> lock(mtx);
        lastLayoutShapes = f.shapeCount;
        return true;
    };
    handlers.onTransferSurfaceHandle = [&](const RoundlySurfaceTransferPayload& p) {
        std::lock_guard<std::mutex> lock(mtx);
        lastSurfaceHandle = p.surfaceHandleValue;
        return true;
    };
    handlers.onTapHeartbeat = [&](uint32_t pid) {
        std::lock_guard<std::mutex> lock(mtx);
        lastHeartbeatPid = pid;
        stateStatus.tapAttached = 1;
        return true;
    };
    handlers.onExitSafeMode = [&]() {
        std::lock_guard<std::mutex> lock(mtx);
        exitSafeCalled = true;
        stateStatus.safeModeActive = 0;
        return true;
    };
    handlers.onLogBatch = [&](const std::string& batch) {
        std::lock_guard<std::mutex> lock(mtx);
        lastLogBatch = batch;
    };
    handlers.onRoleHealth = [&](const RoundlyRoleHealthPayload& health) {
        std::lock_guard<std::mutex> lock(mtx);
        lastRoleHealth = health;
        gotRoleHealth = true;
        return true;
    };

    DaemonIpcServer server;
    CHECK(server.start(testPipe, std::move(handlers)));
    CHECK(server.is_running());

    // Verify ACL on the live Named Pipe kernel object matches CurrentUserSecurityAttributes
    {
        HANDLE hInspect = CreateFileW(testPipe.c_str(), READ_CONTROL, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(hInspect != INVALID_HANDLE_VALUE);
        if (hInspect != INVALID_HANDLE_VALUE) {
            PSECURITY_DESCRIPTOR sd = nullptr;
            PACL pDacl = nullptr;
            DWORD secRes = GetSecurityInfo(
                hInspect,
                SE_KERNEL_OBJECT,
                DACL_SECURITY_INFORMATION,
                nullptr, nullptr, &pDacl, nullptr, &sd);
            CHECK(secRes == ERROR_SUCCESS && sd != nullptr && pDacl != nullptr);
            if (secRes == ERROR_SUCCESS && sd != nullptr) {
                std::wstring userSid = get_current_user_sid_string();
                CHECK(!userSid.empty());
                if (pDacl != nullptr && !userSid.empty()) {
                    PSID expectedUserSid = nullptr;
                    CHECK(ConvertStringSidToSidW(userSid.c_str(), &expectedUserSid) != FALSE && expectedUserSid != nullptr);

                    BYTE worldSidBuf[SECURITY_MAX_SID_SIZE]{};
                    DWORD worldSidSize = sizeof(worldSidBuf);
                    CHECK(CreateWellKnownSid(WinWorldSid, nullptr, worldSidBuf, &worldSidSize) != FALSE);

                    ACL_SIZE_INFORMATION aclInfo{};
                    CHECK(GetAclInformation(pDacl, &aclInfo, sizeof(aclInfo), AclSizeInformation) != FALSE);
                    CHECK(aclInfo.AceCount >= 1);

                    bool foundUserAce = false;
                    bool foundWorldAce = false;
                    for (DWORD i = 0; i < aclInfo.AceCount; ++i) {
                        LPVOID acePtr = nullptr;
                        if (GetAce(pDacl, i, &acePtr) && acePtr) {
                            auto* hdr = reinterpret_cast<PACE_HEADER>(acePtr);
                            if (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) {
                                auto* allowed = reinterpret_cast<PACCESS_ALLOWED_ACE>(acePtr);
                                PSID aceSid = reinterpret_cast<PSID>(&allowed->SidStart);
                                if (expectedUserSid && EqualSid(aceSid, expectedUserSid)) {
                                    foundUserAce = true;
                                }
                                if (EqualSid(aceSid, worldSidBuf)) {
                                    foundWorldAce = true;
                                }
                            }
                        }
                    }
                    CHECK(foundUserAce);
                    CHECK(!foundWorldAce);
                    if (expectedUserSid) {
                        LocalFree(expectedUserSid);
                    }
                }

                LPWSTR sddl = nullptr;
                BOOL ok = ConvertSecurityDescriptorToStringSecurityDescriptorW(
                    sd, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &sddl, nullptr);
                CHECK(ok && sddl != nullptr);
                if (ok && sddl != nullptr) {
                    std::wstring daclStr(sddl);
                    // Must NOT grant Everyone (WD / S-1-1-0)
                    CHECK(daclStr.find(L";WD)") == std::wstring::npos);
                    CHECK(daclStr.find(L"S-1-1-0") == std::wstring::npos);
                    LocalFree(sddl);
                }
                LocalFree(sd);
            }
            CloseHandle(hInspect);
        }
    }

    // Ping
    RoundlyIpcHeader hdr{};
    std::vector<uint8_t> payload;
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

    // GetConfig
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetConfig, nullptr, 0, hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(payload.size() == sizeof(RoundlyConfigSnapshot));
    RoundlyConfigSnapshot gotCfg{};
    std::memcpy(&gotCfg, payload.data(), sizeof(gotCfg));
    CHECK(gotCfg.activePresetIndex == encode_preset_schema3(0u, 0u));

    // SetConfig
    RoundlyConfigSnapshot newCfg = make_preset_config(3);
    newCfg.revision = 99;
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::SetConfig, &newCfg, sizeof(newCfg), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

    // Confirm SetConfig persisted on server
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetConfig, nullptr, 0, hdr, payload));
    CHECK(payload.size() == sizeof(RoundlyConfigSnapshot));
    std::memcpy(&gotCfg, payload.data(), sizeof(gotCfg));
    CHECK(gotCfg.activePresetIndex == encode_preset_schema3(3u, 0u) && gotCfg.revision == 99);

    // ApplyPreset
    uint32_t presetIdx = 6;
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::ApplyPreset, &presetIdx, sizeof(presetIdx), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetConfig, nullptr, 0, hdr, payload));
    std::memcpy(&gotCfg, payload.data(), sizeof(gotCfg));
    CHECK(gotCfg.activePresetIndex == encode_preset_schema3(6u, 0u) && gotCfg.revision == 77);

    // TapHeartbeat
    uint32_t fakeExplorerPid = 4242;
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::TapHeartbeat, &fakeExplorerPid, sizeof(fakeExplorerPid), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(lastHeartbeatPid == 4242);

    // LayoutUpdate
    RoundlyLayoutFrame frame{};
    frame.protocolVersion = kProtocolVersion;
    frame.shapeCount = 5;
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(frame), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(lastLayoutShapes == 5);

    // TransferSurfaceHandle
    RoundlySurfaceTransferPayload surf{};
    surf.surfaceHandleValue = 0xCAFEBABE1234ull;
    surf.widthPx = 1920;
    surf.heightPx = 48;
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::TransferSurfaceHandle, &surf, sizeof(surf), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(lastSurfaceHandle == 0xCAFEBABE1234ull);

    // ExitSafeMode & ResetTaskbar
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::ExitSafeMode, nullptr, 0, hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(exitSafeCalled);

    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::ResetTaskbar, nullptr, 0, hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(resetCalled);

    // GetStatus reflects updated fields
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetStatus, nullptr, 0, hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(payload.size() == sizeof(RoundlyStatusSnapshot));
    RoundlyStatusSnapshot gotStatus{};
    std::memcpy(&gotStatus, payload.data(), sizeof(gotStatus));
    CHECK(gotStatus.tapAttached == 1);
    CHECK(gotStatus.safeModeActive == 0);
    CHECK(std::string(gotStatus.osBuild) == "26300.10075");

    // LogBatch (TAP -> Daemon)
    const std::string sampleBatch = "line one\nline two";
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::LogBatch, sampleBatch.data(), static_cast<uint32_t>(sampleBatch.size()), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    {
        std::lock_guard<std::mutex> lock(mtx);
        CHECK(lastLogBatch == sampleBatch);
    }

    // RoleHealth (TAP -> Daemon)
    {
        RoundlyRoleHealthPayload rh{};
        rh.protocolVersion = kProtocolVersion;
        rh.foundRoleMask = kCriticalRoleMask | kRoleBitStartButton;
        rh.criticalRoleMask = kCriticalRoleMask;
        rh.totalNodesSeen = 42;
        rh.observationOnly = 1;
        rh.stylingAllowed = 1;
        strncpy_s(rh.profileId, sizeof(rh.profileId), "win11-unknown-observe", _TRUNCATE);
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::RoleHealth, &rh, sizeof(rh), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        std::lock_guard<std::mutex> lock(mtx);
        CHECK(gotRoleHealth);
        CHECK(lastRoleHealth.foundRoleMask == rh.foundRoleMask);
        CHECK(lastRoleHealth.totalNodesSeen == 42u);
        CHECK(std::string(lastRoleHealth.profileId) == "win11-unknown-observe");
    }

    // D6: Version-agnostic control message (Ping with version=999 must succeed; SetConfig with version=999 must fail)
    {
        HANDLE pCtrl = CreateFileW(testPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(pCtrl != INVALID_HANDLE_VALUE);
        if (pCtrl != INVALID_HANDLE_VALUE) {
            RoundlyIpcHeader oldPing{ kIpcMagic, 999u, static_cast<uint32_t>(RoundlyIpcMsgType::Ping), 0u };
            RoundlyIpcHeader respH{};
            std::vector<uint8_t> respP;
            CHECK(ipc_write_exact(pCtrl, &oldPing, sizeof(oldPing)));
            CHECK(ipc_recv_message(pCtrl, respH, respP));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CloseHandle(pCtrl);
        }

        HANDLE pData = CreateFileW(testPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(pData != INVALID_HANDLE_VALUE);
        if (pData != INVALID_HANDLE_VALUE) {
            RoundlyConfigSnapshot dummyCfg = make_preset_config(0);
            RoundlyIpcHeader oldSet{ kIpcMagic, 999u, static_cast<uint32_t>(RoundlyIpcMsgType::SetConfig), sizeof(dummyCfg) };
            RoundlyIpcHeader respH{};
            std::vector<uint8_t> respP;
            std::vector<uint8_t> packet(sizeof(oldSet) + sizeof(dummyCfg));
            std::memcpy(packet.data(), &oldSet, sizeof(oldSet));
            std::memcpy(packet.data() + sizeof(oldSet), &dummyCfg, sizeof(dummyCfg));
            if (ipc_write_exact(pData, packet.data(), static_cast<uint32_t>(packet.size()))) {
                CHECK(!ipc_recv_message(pData, respH, respP));
            } else {
                // Server closed pipe immediately after rejecting version=999 header before remaining bytes drained
                CHECK(true);
            }
            CloseHandle(pData);
        }
    }

    server.stop();
    CHECK(!server.is_running());
}

// ============================================================================
// 5. M1 Packaged TAP Path & Rotating Logger Tests (D1 + roundly_log)
// ============================================================================
void test_m1_packaged_path_and_logging() {
    std::printf("[TEST] M1 packaged TAP path & roundly_log...\n");

    const fs::path tempRoot = fs::temp_directory_path() /
        (L"roundly_m1_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    const fs::path exeDir = tempRoot / L"pkg_bin";
    const fs::path stageDir = tempRoot / L"stage";
    const fs::path logDir = tempRoot / L"logs";
    fs::create_directories(exeDir, ec);

    {
        std::ofstream ofs(exeDir / L"RoundlyTAP.dll", std::ios::binary);
        ofs << "dummy_tap_binary_for_path_test";
    }

    // Packaged MSIX must resolve directly to exeDir\RoundlyTAP.dll (no %LOCALAPPDATA% virtualization)
    TapInjectionPathResult pkgRes = resolve_tap_injection_path(exeDir.wstring(), true, stageDir.wstring(), L"1.0.0.0");
    CHECK(pkgRes.ok);
    CHECK(!pkgRes.wasStaged);
    CHECK(fs::path(pkgRes.dllPath) == (exeDir / L"RoundlyTAP.dll"));

    // Unpackaged must copy into versioned stageDir
    TapInjectionPathResult unpkgRes = resolve_tap_injection_path(exeDir.wstring(), false, stageDir.wstring(), L"1.0.0.0");
    CHECK(unpkgRes.ok);
    CHECK(unpkgRes.wasStaged);
    CHECK(fs::exists(unpkgRes.dllPath));
    CHECK(fs::path(unpkgRes.dllPath).filename().wstring().find(L"RoundlyTAP_1.0.0.0_") == 0);

    // FileLogger bounded async rotation test (max 300 bytes/file, max 3 files)
    {
        roundly::log::FileLogger logger;
        CHECK(logger.start(logDir.wstring(), L"m1test", 300, 3));
        for (int i = 0; i < 30; ++i) {
            logger.log(roundly::log::LogLevel::Info, "daemon", "rotation test payload message line #" + std::to_string(i));
        }
        logger.log_raw_batch("tap", "tap batch alpha\ntap batch beta");
        logger.flush();
        logger.stop();

        CHECK(fs::exists(logDir / L"m1test.log"));
        CHECK(fs::exists(logDir / L"m1test.log.1"));
        CHECK(fs::exists(logDir / L"m1test.log.2"));
        CHECK(!fs::exists(logDir / L"m1test.log.3"));
    }

    fs::remove_all(tempRoot, ec);
}

// ============================================================================
// 5. Profiles JSON Sanity Check
// ============================================================================
void test_win11_profiles() {
    std::printf("[TEST] win11_profiles.json...\n");

    fs::path profPath = fs::path(ROUNDLY_SOURCE_DIR) / L"profiles" / L"win11_profiles.json";
    CHECK(fs::exists(profPath));
    std::ifstream ifs(profPath, std::ios::binary);
    std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    CHECK(!raw.empty());

    // Verify all 4 target Windows 11 builds are present
    CHECK(raw.find("26100") != std::string::npos); // 24H2
    CHECK(raw.find("26200") != std::string::npos); // 25H2
    CHECK(raw.find("28000") != std::string::npos); // 26H1
    CHECK(raw.find("26300") != std::string::npos); // 26H2

    // Verify real Phase 0 XAML selectors are present
    CHECK(raw.find("Taskbar.TaskbarFrame") != std::string::npos);
    CHECK(raw.find("BackgroundControl") != std::string::npos);
    CHECK(raw.find("TaskbarFrameRepeater") != std::string::npos);
    CHECK(raw.find("LaunchListButton") != std::string::npos);
    CHECK(raw.find("Taskbar.TaskListButton") != std::string::npos);
    CHECK(raw.find("SystemTray.SystemTrayFrame") != std::string::npos);
    CHECK(raw.find("SystemTrayFrameGrid") != std::string::npos);
    CHECK(raw.find("OverflowFlyoutBackgroundBorder") != std::string::npos);
    CHECK(raw.find("ControlCenterButton") != std::string::npos);
    CHECK(raw.find("NotificationCenterButton") != std::string::npos);
}

// ============================================================================
// 6. M2 Compatibility, Profiles, D16 Conflicts & Event 1000 Crash Attribution
// ============================================================================
void test_m2_compatibility_and_profiles() {
    std::printf("[TEST] M2 profiles, D16 conflicts & crash attribution...\n");

    // 6a. Parse build strings
    {
        OsBuildVersion v1 = roundly::daemon::parse_os_build_string("26300.10075");
        CHECK(v1.build == 26300 && v1.ubr == 10075);
        OsBuildVersion v2 = roundly::daemon::parse_os_build_string("26100");
        CHECK(v2.build == 26100 && v2.ubr == 0);
        OsBuildVersion v3 = roundly::daemon::parse_os_build_string("10.0.26200.4000");
        CHECK(v3.build == 26200 && v3.ubr == 4000);
    }

    // 6b. Load real win11_profiles.json & verify all 4 profiles + boundaries
    fs::path profPath = fs::path(ROUNDLY_SOURCE_DIR) / L"profiles" / L"win11_profiles.json";
    Win11ProfileDatabase db;
    CHECK(load_profiles_from_file(profPath.wstring(), db));
    CHECK(db.schemaVersion == 1);
    CHECK(db.profiles.size() == 4);
    for (const auto& entry : db.profiles) {
        CHECK(entry.wireProfile.protocolVersion == kProtocolVersion);
        CHECK(entry.wireProfile.ruleCount > 0);
        CHECK(entry.wireProfile.criticalRoleMask == kCriticalRoleMask);
    }

    // Build boundary checks
    ProfileSelectionResult r22621 = select_profile_for_build(db, 22621, 0);
    CHECK(!r22621.supported);
    CHECK(!r22621.matchedExactProfile);
    CHECK(r22621.observationOnly);
    CHECK((r22621.wireProfile.flags & kProfileFlagAllowStyleOnHealthy) == 0);

    ProfileSelectionResult r26099 = select_profile_for_build(db, 26099, 9999);
    CHECK(!r26099.supported);
    CHECK(!r26099.matchedExactProfile);
    CHECK(r26099.observationOnly);
    CHECK((r26099.wireProfile.flags & kProfileFlagAllowStyleOnHealthy) == 0);

    ProfileSelectionResult r26100 = select_profile_for_build(db, 26100, 1);
    CHECK(r26100.supported && r26100.matchedExactProfile && !r26100.observationOnly);
    CHECK(r26100.selectedProfileId == "win11-24h2");

    ProfileSelectionResult r26199 = select_profile_for_build(db, 26199, 500);
    CHECK(r26199.supported && r26199.matchedExactProfile && r26199.selectedProfileId == "win11-24h2");

    ProfileSelectionResult r26200 = select_profile_for_build(db, 26200, 0);
    CHECK(r26200.supported && r26200.matchedExactProfile && r26200.selectedProfileId == "win11-25h2");

    ProfileSelectionResult r26299 = select_profile_for_build(db, 26299, 1);
    CHECK(r26299.supported && r26299.matchedExactProfile && r26299.selectedProfileId == "win11-25h2");

    ProfileSelectionResult r26300 = select_profile_for_build(db, 26300, 10075);
    CHECK(r26300.supported && r26300.matchedExactProfile && r26300.selectedProfileId == "win11-26h2");

    ProfileSelectionResult r27999 = select_profile_for_build(db, 27999, 0);
    CHECK(r27999.supported && r27999.matchedExactProfile && r27999.selectedProfileId == "win11-26h2");

    ProfileSelectionResult r28000 = select_profile_for_build(db, 28000, 0);
    CHECK(r28000.supported && r28000.matchedExactProfile && r28000.selectedProfileId == "win11-26h1");

    ProfileSelectionResult r29999 = select_profile_for_build(db, 29999, 0);
    CHECK(r29999.supported && r29999.matchedExactProfile && r29999.selectedProfileId == "win11-26h1");

    // Unknown newer build 30000 -> observation mode cloning rules from latest profile (win11-26h1)
    ProfileSelectionResult r30000 = select_profile_for_build(db, 30000, 1);
    CHECK(r30000.supported);
    CHECK(!r30000.matchedExactProfile);
    CHECK(r30000.observationOnly);
    CHECK(r30000.selectedProfileId == "win11-unknown-observe");
    CHECK(r30000.wireProfile.flags == (kProfileFlagObservationOnly | kProfileFlagAllowStyleOnHealthy));
    CHECK(r30000.wireProfile.ruleCount == r28000.wireProfile.ruleCount);

    // Optional UBR matching
    {
        const std::string ubrJson = R"JSON({
            "schemaVersion": 1,
            "profiles": [
                { "id": "base-26200", "minBuild": 26200, "maxBuild": 26299, "selectors": { "taskbarFrame": { "type": "Taskbar.TaskbarFrame", "name": "TaskbarFrame" } } },
                { "id": "hotfix-26200", "minBuild": 26200, "maxBuild": 26200, "minUbr": 1000, "maxUbr": 2000, "selectors": { "taskbarFrame": { "type": "Taskbar.TaskbarFrame", "name": "TaskbarFrame" } } }
            ]
        })JSON";
        Win11ProfileDatabase ubrDb;
        CHECK(load_profiles_from_json(ubrJson, ubrDb));
        CHECK(select_profile_for_build(ubrDb, 26200, 1500).selectedProfileId == "hotfix-26200");
        CHECK(select_profile_for_build(ubrDb, 26200, 500).selectedProfileId == "base-26200");
    }

    // 6c. D16 Conflict Detector: ExplorerPatcher + StartAllBack without false positives on System32\dxgi.dll
    {
        ConflictInfo epDxgi = detect_conflict_in_module_list({ L"C:\\Windows\\System32\\ntdll.dll", L"C:\\Windows\\dxgi.dll" });
        CHECK(epDxgi.detected && epDxgi.conflictName == "ExplorerPatcher");

        ConflictInfo epTaskbar = detect_conflict_in_module_list({ L"C:\\Program Files\\ExplorerPatcher\\ep_taskbar.2.dll" });
        CHECK(epTaskbar.detected && epTaskbar.conflictName == "ExplorerPatcher");

        ConflictInfo epDwm = detect_conflict_in_module_list({ L"C:\\Windows\\ep_dwm.dll" });
        CHECK(epDwm.detected && epDwm.conflictName == "ExplorerPatcher");

        ConflictInfo sab1 = detect_conflict_in_module_list({ L"C:\\Program Files\\StartAllBack\\StartAllBackX64.dll" });
        CHECK(sab1.detected && sab1.conflictName == "StartAllBack");

        ConflictInfo sab2 = detect_conflict_in_module_list({ L"StartAllBack64.dll" });
        CHECK(sab2.detected && sab2.conflictName == "StartAllBack");

        // Negative: genuine Windows System32/SysWOW64/WinSxS dxgi.dll must NEVER trigger a conflict
        ConflictInfo sysDxgi = detect_conflict_in_module_list({
            L"C:\\Windows\\System32\\dxgi.dll",
            L"C:\\Windows\\SysWOW64\\dxgi.dll",
            L"C:\\Windows\\WinSxS\\amd64_microsoft-windows-dxgi_31bf3856ad364e35\\dxgi.dll"
        });
        CHECK(!sysDxgi.detected);
    }

    // 6d. Event Log EventID=1000 XML crash attribution & Watchdog behavior
    {
        const std::wstring tapNamedXml =
            L"<Event><System><Provider Name='Application Error'/><EventID>1000</EventID></System>"
            L"<EventData>"
            L"<Data Name='AppName'>explorer.exe</Data>"
            L"<Data Name='AppVersion'>10.0.26300.1</Data>"
            L"<Data Name='ModuleName'>RoundlyTAP.dll</Data>"
            L"<Data Name='ProcessId'>0x2094</Data>"
            L"</EventData></Event>";
        std::string mod;
        CHECK(parse_explorer_crash_event_xml(tapNamedXml, 8340u, mod));
        CHECK(mod == "RoundlyTAP.dll");
        CHECK(is_roundly_tap_crash_event_xml(tapNamedXml, 8340u, &mod));
        CHECK(!is_roundly_tap_crash_event_xml(tapNamedXml, 9999u, &mod)); // Mismatched PID

        const std::wstring stagedTapPositionalXml =
            L"<Event><System><EventID>1000</EventID></System><EventData>"
            L"<Data>C:\\Windows\\explorer.exe</Data>"
            L"<Data>10.0.26300.1</Data><Data>65001122</Data>"
            L"<Data>RoundlyTAP_1.0.0.0_77.dll</Data>"
            L"<Data>1.0.0.0</Data><Data>65001122</Data><Data>c0000005</Data><Data>00001234</Data>"
            L"<Data>8340</Data>"
            L"</EventData></Event>";
        CHECK(is_roundly_tap_crash_event_xml(stagedTapPositionalXml, 8340u, &mod));
        CHECK(mod == "RoundlyTAP_1.0.0.0_77.dll");

        const std::wstring thirdPartyExplorerCrashXml =
            L"<Event><System><EventID>1000</EventID></System><EventData>"
            L"<Data Name='AppName'>explorer.exe</Data>"
            L"<Data Name='ModuleName'>ShellExt.dll</Data>"
            L"<Data Name='ProcessId'>8340</Data>"
            L"</EventData></Event>";
        CHECK(parse_explorer_crash_event_xml(thirdPartyExplorerCrashXml, 8340u, mod));
        CHECK(mod == "ShellExt.dll");
        CHECK(!is_roundly_tap_crash_event_xml(thirdPartyExplorerCrashXml, 8340u, &mod));

        const std::wstring otherProcessCrashXml =
            L"<Event><System><EventID>1000</EventID></System><EventData>"
            L"<Data Name='AppName'>notepad.exe</Data>"
            L"<Data Name='ModuleName'>RoundlyTAP.dll</Data>"
            L"</EventData></Event>";
        CHECK(!parse_explorer_crash_event_xml(otherProcessCrashXml, 0u, mod));
        CHECK(!is_roundly_tap_crash_event_xml(otherProcessCrashXml, 0u, &mod));

        // Watchdog attribution policy test in isolated temp directory
        const fs::path wdDir = fs::temp_directory_path() / (L"roundly_m2_wd_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(wdDir, ec);

        Watchdog wd(wdDir.wstring());
        CHECK(!wd.initialize(10000));

        // Non-Roundly crash twice even with stale injection marker must NOT trigger Safe Mode
        wd.mark_injection_started(8340u, 10005);
        CHECK(!wd.on_explorer_exited(10010, CrashAttribution::ConfirmedNonRoundly));
        CHECK(!wd.has_injection_marker());
        CHECK(wd.recent_crash_count(10010) == 0);

        wd.mark_injection_started(8340u, 10015);
        CHECK(!wd.on_explorer_exited(10020, CrashAttribution::ConfirmedNonRoundly));
        CHECK(!wd.is_safe_mode());
        CHECK(wd.recent_crash_count(10020) == 0);

        // Confirmed RoundlyTAP crash twice within 60s even WITHOUT marker must trigger Safe Mode
        CHECK(!wd.on_explorer_exited(10030, CrashAttribution::ConfirmedRoundlyTap));
        CHECK(wd.recent_crash_count(10030) == 1);
        CHECK(!wd.is_safe_mode());

        CHECK(wd.on_explorer_exited(10045, CrashAttribution::ConfirmedRoundlyTap));
        CHECK(wd.recent_crash_count(10045) == 2);
        CHECK(wd.is_safe_mode());

        fs::remove_all(wdDir, ec);
    }
}

void test_m3_wallpaper_change_dispatch() {
    const std::wstring clsName = L"RoundlyTestMsgWnd_" + std::to_wstring(GetCurrentProcessId());
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = clsName.c_str();
    ATOM atom = RegisterClassExW(&wc);
    CHECK(atom != 0);

    HWND hwnd = CreateWindowExW(
        0, clsName.c_str(), L"", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    CHECK(hwnd != nullptr);

    if (hwnd) {
        int wallpaperHits = 0;
        EventDrivenStateMonitor monitor;
        CHECK(monitor.start(
            hwnd,
            [](const StateSignals&, DynamicStateId) {},
            nullptr,
            [&wallpaperHits]() { ++wallpaperHits; }));

        monitor.handle_window_message(WM_SETTINGCHANGE, SPI_SETDESKWALLPAPER, 0);
        CHECK(wallpaperHits == 1);

        monitor.handle_window_message(WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
        CHECK(wallpaperHits == 2);

        monitor.handle_window_message(WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"WindowsThemeElement"));
        CHECK(wallpaperHits == 3);

        monitor.handle_window_message(WM_SETTINGCHANGE, 0, 0);
        CHECK(wallpaperHits == 4);

        // Unrelated setting changes and arbitrary messages must NOT fire wallpaper callback
        monitor.handle_window_message(WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"));
        CHECK(wallpaperHits == 4);

        monitor.handle_window_message(WM_USER + 42, 0, 0);
        CHECK(wallpaperHits == 4);

        monitor.stop();
        DestroyWindow(hwnd);
    }
    if (atom != 0) {
        UnregisterClassW(clsName.c_str(), wc.hInstance);
    }
}

void test_m5_daemon_resources() {
    std::printf("[TEST] M5 daemon localized resources (en-US / ru-RU)...\n");

    HMODULE hDaemonRes = LoadLibraryExW(ROUNDLYD_EXE_PATH, nullptr, LOAD_LIBRARY_AS_DATAFILE);
    CHECK(hDaemonRes != nullptr);
    if (!hDaemonRes) return;

    const LANGID enUs = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    const LANGID ruRu = MAKELANGID(LANG_RUSSIAN, SUBLANG_RUSSIAN_RUSSIA);
    const LANGID frFr = MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH);

    constexpr UINT kAllIds[] = {
        IDS_MENU_OPEN_SETTINGS,
        IDS_MENU_QUICK_PRESETS,
        IDS_MENU_PAUSE,
        IDS_MENU_ENABLE,
        IDS_MENU_RESET_TASKBAR,
        IDS_MENU_EXIT_SAFE_MODE,
        IDS_MENU_EXIT,
        IDS_PRESET_0,
        IDS_PRESET_2,
        IDS_PRESET_3,
        IDS_PRESET_4,
        IDS_PRESET_5,
        IDS_PRESET_6,
        IDS_TIP_SAFE_MODE,
        IDS_TIP_CONFLICT,
        IDS_TIP_PAUSED,
        IDS_TIP_ACTIVE,
        IDS_TIP_WAITING
    };

    for (UINT id : kAllIds) {
        const std::wstring en = load_daemon_string_for_lang(hDaemonRes, id, enUs, L"MISSING");
        const std::wstring ru = load_daemon_string_for_lang(hDaemonRes, id, ruRu, L"MISSING");
        const std::wstring fallbackToEn = load_daemon_string_for_lang(hDaemonRes, id, frFr, L"MISSING");
        CHECK(!en.empty() && en != L"MISSING");
        CHECK(!ru.empty() && ru != L"MISSING");
        CHECK(fallbackToEn == en);
        CHECK(en.find(L"Aero") == std::wstring::npos);
        CHECK(ru.find(L"Aero") == std::wstring::npos);
    }

    // Permanent IDs 1 and 7 must not exist in daemon tray string table
    CHECK(load_daemon_string_for_lang(hDaemonRes, 2001, enUs, L"") == L"");
    CHECK(load_daemon_string_for_lang(hDaemonRes, 2007, enUs, L"") == L"");

    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_OPEN_SETTINGS, enUs, L"") == L"Open Settings");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_OPEN_SETTINGS, ruRu, L"") == L"\u041E\u0442\u043A\u0440\u044B\u0442\u044C \u043D\u0430\u0441\u0442\u0440\u043E\u0439\u043A\u0438");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_TIP_ACTIVE, enUs, L"") == L"Roundly - Active");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_TIP_CONFLICT, ruRu, L"") == L"Roundly - \u043E\u0431\u043D\u0430\u0440\u0443\u0436\u0435\u043D \u043A\u043E\u043D\u0444\u043B\u0438\u043A\u0442");

    FreeLibrary(hDaemonRes);
}

void test_phase3_schema3_and_migration() {
    std::printf("[TEST] Phase 3 Schema 3 codec, 6-theme catalog & migration...\n");

    // 1. 6-theme catalog invariants & MaximizedWindow default disabled
    CHECK(kThemeCount == 6u);
    CHECK(!is_valid_theme_id(1u));
    CHECK(!is_valid_theme_id(7u));
    for (uint32_t tid : kOrderedThemeIds) {
        CHECK(is_valid_theme_id(tid));
        const RoundlyConfigSnapshot s = make_preset_config(tid);
        CHECK(preset_schema(s.activePresetIndex) == kPresetSchemaV3);
        CHECK(preset_theme(s.activePresetIndex) == tid);
        CHECK(s.baseLayout.styleTrayOverflow == 0u);
        CHECK((s.baseMaterial.aeroReflections & detail::kLegacyAeroReflectionBit) == 0u);
        CHECK(s.baseMaterial.material != static_cast<uint32_t>(MaterialKind::Aero7));
        CHECK(s.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled == 0u);
        for (size_t st = 0; st < static_cast<size_t>(DynamicStateId::Count); ++st) {
            CHECK(s.states[st].layout.styleTrayOverflow == 0u);
        }
    }

    // CompactDock defaults + bitmask overrides + Liquid frost 0/50/100%
    CHECK(resolve_compact_dock_enabled(encode_preset_schema3(0u, 0u)) == true);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema3(2u, 0u)) == false);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema3(3u, 0u)) == true);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema3(4u, 0u)) == true);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema3(5u, 0u)) == false);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema3(6u, 0u)) == true);
    CHECK(resolve_compact_dock_enabled(with_compact_pref(encode_preset_schema3(0u, 0u), CompactDockPref::ExplicitOff)) == false);
    CHECK(resolve_compact_dock_enabled(with_compact_pref(encode_preset_schema3(2u, 0u), CompactDockPref::ExplicitOn)) == true);
    CHECK(make_preset_config(2u).baseLayout.mode == static_cast<uint32_t>(LayoutMode::ChromebookPill));

    const RoundlyConfigSnapshot liq0 = make_preset_config(encode_preset_schema3(0u, 0u));
    const RoundlyConfigSnapshot liq50 = make_preset_config(encode_preset_schema3(0u, 50u));
    const RoundlyConfigSnapshot liq100 = make_preset_config(encode_preset_schema3(0u, 100u));
    CHECK(liq0.baseMaterial.blur < liq50.baseMaterial.blur);
    CHECK(liq50.baseMaterial.blur < liq100.baseMaterial.blur);
    CHECK(preset_variant(liq50.activePresetIndex) == 50u);

    // 2. All legacy 0..7 migrations -> Schema 3 (including Aero 2 -> 6 Fluent Acrylic)
    const uint32_t expectedLegacyThemes[8] = { 0u, 0u, 6u, 2u, 3u, 4u, 5u, 6u };
    for (uint32_t leg = 0u; leg <= 7u; ++leg) {
        RoundlyConfigSnapshot cfg{};
        cfg.protocolVersion = kProtocolVersion;
        cfg.enabled = 1u;
        cfg.activePresetIndex = leg;
        switch (leg) {
            case 0u:
                cfg.baseMaterial = detail::make_legacy0_ios26();
                cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::Islands);
                cfg.baseLayout.islandGap = 14.0f;
                break;
            case 1u:
                cfg.baseMaterial = detail::make_legacy0_ios27();
                cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::Islands);
                cfg.baseLayout.islandGap = 14.0f;
                break;
            case 2u:
                cfg.baseMaterial = detail::make_legacy0_aero7();
                cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::Docked);
                break;
            case 3u:
                cfg.baseMaterial = detail::make_legacy0_ios27();
                cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::ChromebookPill);
                cfg.baseLayout.outerMarginEnds = 24.0f;
                break;
            case 4u:
                cfg.baseMaterial = detail::make_legacy0_acrylic();
                cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::Islands);
                cfg.baseLayout.islandGap = 14.0f;
                break;
            case 5u:
                cfg.baseMaterial = detail::make_legacy0_ios26();
                cfg.baseLayout = make_default_layout(LayoutMode::IndividualElements);
                break;
            case 6u:
                cfg.baseMaterial = make_material_clear(static_cast<uint32_t>(RenderTier::T0_Static));
                cfg.baseLayout = make_default_layout(LayoutMode::Docked);
                break;
            case 7u:
            default:
                cfg.baseMaterial = detail::make_legacy0_acrylic();
                cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::ChromebookPill);
                cfg.baseLayout.outerMarginEnds = 24.0f;
                break;
        }
        // Inject forbidden legacy state in rules (bit 0, Aero7, overflow styling)
        for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
            cfg.states[i].material = detail::make_legacy0_aero7();
            cfg.states[i].material.aeroReflections = 0x5u; // bit 0 + bit 2
            cfg.states[i].layout.styleTrayOverflow = 1u;
        }
        CHECK(migrate_config_snapshot(cfg));
        CHECK(preset_schema(cfg.activePresetIndex) == kPresetSchemaV3);
        CHECK(preset_theme(cfg.activePresetIndex) == expectedLegacyThemes[leg]);
        if (leg == 1u) {
            CHECK(preset_variant(cfg.activePresetIndex) == 100u);
        }
        CHECK(cfg.baseMaterial.material != static_cast<uint32_t>(MaterialKind::Aero7));
        CHECK((cfg.baseMaterial.aeroReflections & detail::kLegacyAeroReflectionBit) == 0u);
        for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
            CHECK(cfg.states[i].layout.styleTrayOverflow == 0u);
            CHECK(cfg.states[i].material.material == static_cast<uint32_t>(MaterialKind::Acrylic));
            CHECK(cfg.states[i].material.aeroReflections == 0x4u);
        }
        // 2nd pass MUST be completely idempotent
        CHECK(!migrate_config_snapshot(cfg));
    }

    // 3. Schema 1 & 2 migration: 0x01000001 -> Fluent Acrylic (6), 0x02000005 -> 0x03000005, Liquid blur recovery, Custom tint
    {
        RoundlyConfigSnapshot s1Aero = make_preset_config(6u);
        s1Aero.activePresetIndex = 0x01000001u;
        s1Aero.baseMaterial = detail::make_v1001_aero7();
        s1Aero.baseLayout = detail::make_v1001_layout(LayoutMode::Docked);
        CHECK(migrate_config_snapshot(s1Aero));
        CHECK(s1Aero.activePresetIndex == 0x03000006u);
        CHECK(s1Aero.baseMaterial.material == static_cast<uint32_t>(MaterialKind::Acrylic));
        CHECK(!migrate_config_snapshot(s1Aero));

        RoundlyConfigSnapshot s2Clear = make_preset_config(5u);
        s2Clear.activePresetIndex = 0x02000005u;
        CHECK(migrate_config_snapshot(s2Clear));
        CHECK(s2Clear.activePresetIndex == 0x03000005u);
        CHECK(!migrate_config_snapshot(s2Clear));

        RoundlyConfigSnapshot s2Liquid = make_preset_config(0u);
        s2Liquid.activePresetIndex = 0x02000000u;
        s2Liquid.baseMaterial = detail::make_v1001_ios_liquid(0.55f);
        s2Liquid.baseLayout = detail::make_v1001_layout(LayoutMode::Islands);
        s2Liquid.baseLayout.capsuleCornerRadius = 14.0f;
        s2Liquid.baseLayout.islandGap = 14.0f;
        CHECK(migrate_config_snapshot(s2Liquid));
        CHECK(preset_theme(s2Liquid.activePresetIndex) == 0u);
        CHECK(preset_variant(s2Liquid.activePresetIndex) == 55u);
        CHECK(!migrate_config_snapshot(s2Liquid));

        // Custom color tweak in Schema 2 -> kVariantCustom (0xFF) preserving color
        RoundlyConfigSnapshot s2Custom = make_preset_config(3u);
        s2Custom.activePresetIndex = 0x02000003u;
        s2Custom.baseMaterial.tintR = 0.33f;
        s2Custom.baseLayout.outerMarginEnds = 29.0f;
        CHECK(migrate_config_snapshot(s2Custom));
        CHECK(preset_theme(s2Custom.activePresetIndex) == 3u);
        CHECK(preset_variant(s2Custom.activePresetIndex) == kVariantCustom);
        CHECK(approx_eq(s2Custom.baseMaterial.tintR, 0.33f));
        CHECK(approx_eq(s2Custom.baseLayout.outerMarginEnds, 29.0f));
        CHECK(!migrate_config_snapshot(s2Custom));
    }

    // 4. Unknown future schema (> 3) MUST be left untouched
    {
        RoundlyConfigSnapshot fut = make_preset_config(2u);
        fut.activePresetIndex = 0x04020502u;
        fut.baseLayout.styleTrayOverflow = 1u;
        const RoundlyConfigSnapshot orig = fut;
        CHECK(!migrate_config_snapshot(fut));
        CHECK(std::memcmp(&fut, &orig, sizeof(fut)) == 0);
    }

    // 5. ConfigStore backup creation (.bak-pre-schema3) and future-schema disk preservation
    {
        ScopedTempDir dir(L"schema3_mig");
        const fs::path cfgPath = dir.path / L"config.json";
        const fs::path bakPath = cfgPath.wstring() + L".bak-pre-schema3";

        RoundlyConfigSnapshot legacyDisk = make_preset_config(5u);
        legacyDisk.activePresetIndex = 0x02000005u;
        const std::string origRaw = serialize_config_to_json(legacyDisk);
        {
            std::ofstream ofs(cfgPath, std::ios::binary);
            ofs.write(origRaw.data(), static_cast<std::streamsize>(origRaw.size()));
        }

        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot loaded{};
        CHECK(store.load(loaded));
        CHECK(loaded.activePresetIndex == 0x03000005u);
        CHECK(fs::exists(bakPath));
        {
            std::ifstream bfs(bakPath, std::ios::binary);
            std::string bakContent((std::istreambuf_iterator<char>(bfs)), std::istreambuf_iterator<char>());
            CHECK(bakContent == origRaw);
        }

        // Future schema on disk: no rewrite, no backup
        const fs::path futPath = dir.path / L"future_config.json";
        const fs::path futBakPath = futPath.wstring() + L".bak-pre-schema3";
        RoundlyConfigSnapshot futDisk = make_preset_config(2u);
        futDisk.activePresetIndex = 0x04000002u;
        futDisk.baseLayout.styleTrayOverflow = 1u;
        const std::string futRaw = serialize_config_to_json(futDisk);
        {
            std::ofstream ofs(futPath, std::ios::binary);
            ofs.write(futRaw.data(), static_cast<std::streamsize>(futRaw.size()));
        }
        ConfigStore futStore(futPath.wstring());
        RoundlyConfigSnapshot futLoaded{};
        CHECK(futStore.load(futLoaded));
        CHECK(futLoaded.activePresetIndex == 0x04000002u);
        CHECK(futLoaded.baseLayout.styleTrayOverflow == 1u);
        CHECK(!fs::exists(futBakPath));
    }
}

} // namespace

int main() {
    test_state_engine();
    test_watchdog();
    test_config_store();
    test_ipc_named_pipe();
    test_m1_packaged_path_and_logging();
    test_win11_profiles();
    test_m2_compatibility_and_profiles();
    test_m3_wallpaper_change_dispatch();
    test_m5_daemon_resources();
    test_phase3_schema3_and_migration();

    std::printf("Roundly Daemon Tests: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
