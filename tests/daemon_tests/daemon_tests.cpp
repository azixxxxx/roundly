#include "config_store.h"
#include "ipc_server.h"
#include "profile_loader.h"
#include "resource.h"
#include "roundly_appearance.h"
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

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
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
        RoundlyConfigSnapshot cfg = make_default_config(); // Liquid Glass Islands, has MaximizedWindow (disabled) & BatterySaver overrides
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

    // Missing file returns false and gives valid default v4 config
    RoundlyConfigSnapshot loaded{};
    CHECK(!store.load(loaded));
    CHECK(loaded.protocolVersion == kProtocolVersion);
    CHECK(preset_schema(loaded.activePresetIndex) == kPresetSchemaV4);

    // Construct heavily customized RoundlyConfigSnapshot to test every field (Schema 4 custom)
    const uint32_t customCode = encode_preset_schema4(
        MaterialId::LiquidGlass, kVariantCustom, CompactDockPref::ExplicitOn, true);
    RoundlyConfigSnapshot custom = make_material_config(
        MaterialId::LiquidGlass, LayoutMode::IndividualElements, kVariantCustom, CompactDockPref::ExplicitOn, true);
    custom.revision = 42;
    custom.enabled = 1;
    custom.activePresetIndex = customCode;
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
    custom.states[static_cast<size_t>(DynamicStateId::StartOpen)].material = make_material(MaterialId::Acrylic);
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
    RoundlyConfigSnapshot stateCfg = make_default_config();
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
    RoundlyMonitorAppearancePayload lastAppliedAppearance{};
    bool gotAppliedAppearance = false;
    RoundlyWallpaperAnalysisChangedPayload lastAnalysisChanged{};
    bool gotAnalysisChanged = false;
    RoundlyMonitorAppearancePayload mockStoredAppearance{};
    bool hasMockMonitor = false;
    bool hasMockAnalysis = false;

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
        if (!is_valid_apply_preset_code(idx)) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mtx);
        const DecodedMaterialCode dm = decode_material_code(idx);
        stateCfg = make_material_config(
            dm.materialId,
            legacy_preset_default_layout(idx),
            dm.variant,
            dm.compactPref,
            dm.adaptiveWallpaperColor);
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
    handlers.onSetMonitorAppearance = [&](const RoundlyMonitorAppearancePayload& appearance) {
        std::lock_guard<std::mutex> lock(mtx);
        lastAppliedAppearance = appearance;
        gotAppliedAppearance = true;
        return true;
    };
    handlers.onWallpaperAnalysisChanged = [&](const RoundlyWallpaperAnalysisChangedPayload& changed) {
        std::lock_guard<std::mutex> lock(mtx);
        lastAnalysisChanged = changed;
        gotAnalysisChanged = true;
        return true;
    };
    handlers.onGetMonitorAppearance = [&](
                                          const RoundlyMonitorQueryPayload& query,
                                          RoundlyMonitorAppearancePayload& outAppearance,
                                          std::string& outError) {
        std::lock_guard<std::mutex> lock(mtx);
        if (!hasMockMonitor || (query.monitorKey != 0 && query.monitorKey != 1001u)) {
            outError = "MONITOR_NOT_FOUND";
            return false;
        }
        if (!hasMockAnalysis) {
            outError = "ANALYSIS_PENDING";
            return false;
        }
        outAppearance = mockStoredAppearance;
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
    CHECK(gotCfg.activePresetIndex == make_default_config().activePresetIndex);

    // SetConfig
    const uint32_t micaCode = encode_preset_schema4(
        MaterialId::Mica, kVariantDefault, CompactDockPref::ThemeDefault, true);
    RoundlyConfigSnapshot newCfg = make_material_config(
        MaterialId::Mica, LayoutMode::ChromebookPill, kVariantDefault, CompactDockPref::ThemeDefault, true);
    newCfg.revision = 99;
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::SetConfig, &newCfg, sizeof(newCfg), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

    // Confirm SetConfig persisted on server
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetConfig, nullptr, 0, hdr, payload));
    CHECK(payload.size() == sizeof(RoundlyConfigSnapshot));
    std::memcpy(&gotCfg, payload.data(), sizeof(gotCfg));
    CHECK(gotCfg.activePresetIndex == micaCode && gotCfg.revision == 99);

    // ApplyPreset (Schema v4 code)
    uint32_t presetIdx = encode_preset_schema4(
        MaterialId::Acrylic, kVariantDefault, CompactDockPref::ExplicitOn, false);
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::ApplyPreset, &presetIdx, sizeof(presetIdx), hdr, payload));
    CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
    CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetConfig, nullptr, 0, hdr, payload));
    std::memcpy(&gotCfg, payload.data(), sizeof(gotCfg));
    CHECK(gotCfg.activePresetIndex == presetIdx && gotCfg.revision == 77);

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

    // IPC 18/19/20 (SetMonitorAppearance, WallpaperAnalysisChanged, GetMonitorAppearance)
    {
        RoundlyWallpaperAnalysisChangedPayload changed{};
        changed.version = kAppearancePayloadVersion;
        changed.sizeBytes = sizeof(changed);
        changed.monitorKey = 1001u;
        changed.changeFlags = kWallpaperImageChanged;
        changed.workerEpoch = 555u;
        changed.generation = 2u;
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::WallpaperAnalysisChanged, &changed, sizeof(changed), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        {
            std::lock_guard<std::mutex> lock(mtx);
            CHECK(gotAnalysisChanged);
            CHECK(lastAnalysisChanged.monitorKey == 1001u);
            CHECK(lastAnalysisChanged.generation == 2u);
        }

        RoundlyMonitorQueryPayload q{};
        q.version = kAppearancePayloadVersion;
        q.sizeBytes = sizeof(q);
        q.monitorKey = 0u;
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetMonitorAppearance, &q, sizeof(q), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
        CHECK(std::string(reinterpret_cast<const char*>(payload.data()), payload.size()) == "MONITOR_NOT_FOUND");

        {
            std::lock_guard<std::mutex> lock(mtx);
            hasMockMonitor = true;
            hasMockAnalysis = false;
        }
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetMonitorAppearance, &q, sizeof(q), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
        CHECK(std::string(reinterpret_cast<const char*>(payload.data()), payload.size()) == "ANALYSIS_PENDING");

        RoundlyMonitorAppearancePayload app{};
        app.version = kAppearancePayloadVersion;
        app.sizeBytes = sizeof(app);
        app.daemonEpoch = 777u;
        app.serial = 9u;
        app.configRevision = 3u;
        app.effectiveTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
        app.flags = kAppearanceApplied | kAppearanceNativeMica;
        app.phase = static_cast<uint32_t>(AppearancePhase::Applied);
        app.analysis.version = kAppearancePayloadVersion;
        app.analysis.sizeBytes = sizeof(app.analysis);
        app.analysis.monitorKey = 1001u;
        app.analysis.flags = kAnalysisValid | kAnalysisHasMica;
        app.analysis.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
        app.material = make_material(MaterialId::Mica);
        app.maxBackgroundY = 0.183f;
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::SetMonitorAppearance, &app, sizeof(app), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        {
            std::lock_guard<std::mutex> lock(mtx);
            CHECK(gotAppliedAppearance);
            CHECK(lastAppliedAppearance.serial == 9u);
            mockStoredAppearance = app;
            hasMockAnalysis = true;
        }

        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::GetMonitorAppearance, &q, sizeof(q), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        CHECK(payload.size() == sizeof(RoundlyMonitorAppearancePayload));
        RoundlyMonitorAppearancePayload gotApp{};
        std::memcpy(&gotApp, payload.data(), sizeof(gotApp));
        CHECK(gotApp.serial == 9u);
        CHECK(gotApp.analysis.monitorKey == 1001u);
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
            RoundlyConfigSnapshot dummyCfg = make_default_config();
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

    // P18: short writes and failed flushes must be reported, never acknowledged.
    {
        class FaultLogger final : public roundly::log::FileLogger {
        public:
            std::atomic<bool> failWrites{ false };
            std::atomic<bool> failFlush{ false };
        protected:
            bool write_bytes(const char*, DWORD size, DWORD& written) noexcept override {
                if (failWrites.load()) {
                    written = size / 2;
                    return true;
                }
                written = size;
                return true;
            }
            bool flush_bytes() noexcept override {
                return !failFlush.load();
            }
        };
        FaultLogger logger;
        CHECK(logger.start(logDir.wstring(), L"p18test", 4096, 2));
        logger.failWrites.store(true);
        logger.log(roundly::log::LogLevel::Info, "test", "short write");
        CHECK(!logger.flush());
        logger.failWrites.store(false);
        logger.failFlush.store(true);
        logger.log(roundly::log::LogLevel::Info, "test", "flush failure");
        CHECK(!logger.flush());
        logger.failFlush.store(false);
        logger.log(roundly::log::LogLevel::Info, "test", "recovered write");
        CHECK(logger.flush());
        logger.stop();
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

    // D08: schema/type validation and order-independent profile selection.
    {
        const std::string legacy = R"JSON({
            "schemaVersion": 1,
            "profiles": [
                { "id": "newer", "displayName": "Newer", "minBuild": 26100, "maxBuild": 26299,
                  "selectors": { "taskbarFrame": { "type": "Taskbar.NewFrame", "name": "TaskbarFrame" } } },
                { "id": "legacy", "displayName": "Legacy", "minBuild": 22621, "maxBuild": 26099,
                  "selectors": { "taskbarFrame": { "type": "Taskbar.LegacyFrame", "name": "TaskbarFrame" } } }
            ]
        })JSON";
        Win11ProfileDatabase legacyDb;
        CHECK(load_profiles_from_json(legacy, legacyDb));
        CHECK(select_profile_for_build(legacyDb, 22000, 0).wireProfile.rules[2].typePattern ==
              std::string("Taskbar.LegacyFrame"));
        CHECK(select_profile_for_build(legacyDb, 26100, 0).selectedProfileId == "newer");

        const std::string reordered = R"JSON({
            "schemaVersion": 1,
            "profiles": [
                { "id": "legacy", "displayName": "Legacy", "minBuild": 22621, "maxBuild": 26099,
                  "selectors": { "taskbarFrame": { "type": "Taskbar.LegacyFrame", "name": "TaskbarFrame" } } },
                { "id": "newer", "displayName": "Newer", "minBuild": 26100, "maxBuild": 26299,
                  "selectors": { "taskbarFrame": { "type": "Taskbar.NewFrame", "name": "TaskbarFrame" } } }
            ]
        })JSON";
        Win11ProfileDatabase reorderedDb;
        CHECK(load_profiles_from_json(reordered, reorderedDb));
        CHECK(select_profile_for_build(reorderedDb, 22000, 0).wireProfile.rules[2].typePattern ==
              std::string("Taskbar.LegacyFrame"));
        CHECK(select_profile_for_build(reorderedDb, 30000, 0).selectedProfileId == "win11-unknown-observe");

        const std::string invalidFixtures[] = {
            R"JSON({"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"selectors":{"taskbarFrame":{"type":"T"}}}]})JSON",
            R"JSON({"schemaVersion":2,"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"selectors":{"taskbarFrame":{"type":"T"}}}]})JSON",
            R"JSON({"schemaVersion":1,"profiles":[{"id":"x","displayName":"X","minBuild":26100.5,"maxBuild":26199,"selectors":{"taskbarFrame":{"type":"T"}}}]})JSON",
            R"JSON({"schemaVersion":1,"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"selectors":{"taskbarFrame":{"type":7}}}]})JSON",
            R"JSON({"schemaVersion":1,"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"selectors":{}}]})JSON",
            R"JSON({"schemaVersion":1,"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"xamlDiagnostics":{"maxConnectionIndex":65},"selectors":{"taskbarFrame":{"type":"T"}}}]})JSON",
            R"JSON({"schemaVersion":1,"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"xamlDiagnostics":{"maxConnectionIndex":"64"},"selectors":{"taskbarFrame":{"type":"T"}}}]})JSON",
            R"JSON({"schemaVersion":1,"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"compositionCapabilities":7,"selectors":{"taskbarFrame":{"type":"T"}}}]})JSON",
            R"JSON({"schemaVersion":1,"profiles":[{"id":"x","displayName":"X","minBuild":26100,"maxBuild":26199,"selectors":{"taskbarFrame":{"type":"T"}}},{"id":"x","displayName":"X2","minBuild":26200,"maxBuild":26299,"selectors":{"taskbarFrame":{"type":"T"}}}]})JSON"
        };
        for (const auto& fixture : invalidFixtures) {
            Win11ProfileDatabase invalidDb;
            CHECK(!load_profiles_from_json(fixture, invalidDb));
            CHECK(invalidDb.profiles.empty());
        }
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
    std::printf("[TEST] M5/Wave2 daemon localized resources (en-US / ru-RU)...\n");

    HMODULE hDaemonRes = LoadLibraryExW(ROUNDLYD_EXE_PATH, nullptr, LOAD_LIBRARY_AS_DATAFILE);
    CHECK(hDaemonRes != nullptr);
    if (!hDaemonRes) return;

    const LANGID enUs = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    const LANGID ruRu = MAKELANGID(LANG_RUSSIAN, SUBLANG_RUSSIAN_RUSSIA);
    const LANGID frFr = MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH);

    constexpr UINT kAllIds[] = {
        IDS_MENU_OPEN_SETTINGS,
        IDS_MENU_MATERIAL,
        IDS_MENU_SHAPE,
        IDS_MENU_COMPACT_DOCK,
        IDS_MENU_ADAPTIVE_COLOR,
        IDS_MENU_PAUSE,
        IDS_MENU_ENABLE,
        IDS_MENU_RESET_TASKBAR,
        IDS_MENU_EXIT_SAFE_MODE,
        IDS_MENU_EXIT,
        IDS_MATERIAL_LIQUID_GLASS,
        IDS_MATERIAL_MICA,
        IDS_MATERIAL_MICA_ALT,
        IDS_MATERIAL_ACRYLIC,
        IDS_MATERIAL_BLUR,
        IDS_SHAPE_ISLANDS,
        IDS_SHAPE_CAPSULE,
        IDS_SHAPE_CIRCLES,
        IDS_SHAPE_FULL_WIDTH,
        IDS_COMPACT_AUTO,
        IDS_COMPACT_ON,
        IDS_COMPACT_OFF,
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

    // Legacy removed Aero/preset IDs must not exist in daemon tray string table
    CHECK(load_daemon_string_for_lang(hDaemonRes, 2001, enUs, L"") == L"");
    CHECK(load_daemon_string_for_lang(hDaemonRes, 2007, enUs, L"") == L"");

    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_OPEN_SETTINGS, enUs, L"") == L"Open Settings");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_OPEN_SETTINGS, ruRu, L"") == L"\u041E\u0442\u043A\u0440\u044B\u0442\u044C \u043D\u0430\u0441\u0442\u0440\u043E\u0439\u043A\u0438");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_MATERIAL, enUs, L"") == L"Material");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_MATERIAL, ruRu, L"") == L"\u041C\u0430\u0442\u0435\u0440\u0438\u0430\u043B");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_SHAPE, enUs, L"") == L"Taskbar Shape");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_SHAPE, ruRu, L"") == L"\u0424\u043E\u0440\u043C\u0430 \u043F\u0430\u043D\u0435\u043B\u0438");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_SHAPE_ISLANDS, ruRu, L"") == L"\u041E\u0441\u0442\u0440\u043E\u0432\u043A\u0438");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_ADAPTIVE_COLOR, enUs, L"") == L"Adapt color to wallpaper");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_ADAPTIVE_COLOR, ruRu, L"") == L"\u041F\u043E\u0434\u0441\u0442\u0440\u0430\u0438\u0432\u0430\u0442\u044C \u0446\u0432\u0435\u0442 \u043F\u043E\u0434 \u043E\u0431\u043E\u0438");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_TIP_ACTIVE, enUs, L"") == L"Roundly - Active");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_TIP_CONFLICT, ruRu, L"") == L"Roundly - \u043E\u0431\u043D\u0430\u0440\u0443\u0436\u0435\u043D \u043A\u043E\u043D\u0444\u043B\u0438\u043A\u0442");

    FreeLibrary(hDaemonRes);
}

void test_phase3_and_schema4_migration() {
    std::printf("[TEST] Schema v4 codec, migration & .bak-pre-schema4 backup...\n");

    // 1. Primary Material-First catalog invariants & MaximizedWindow default disabled
    for (MaterialId mid : kPrimaryMaterials) {
        CHECK(is_valid_material_id(mid));
        const RoundlyConfigSnapshot s = make_material_config(mid, LayoutMode::Islands);
        CHECK(preset_schema(s.activePresetIndex) == kPresetSchemaV4);
        CHECK(decode_material_code(s.activePresetIndex).materialId == mid);
        CHECK(s.baseLayout.styleTrayOverflow == 0u);
        CHECK((s.baseMaterial.aeroReflections & detail::kLegacyAeroReflectionBit) == 0u);
        CHECK(s.baseMaterial.material != static_cast<uint32_t>(MaterialKind::Aero7));
        CHECK(s.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled == 0u);
        for (size_t st = 0; st < static_cast<size_t>(DynamicStateId::Count); ++st) {
            CHECK(s.states[st].layout.styleTrayOverflow == 0u);
        }
    }

    // CompactDock defaults + 2-arg Material-First resolution + ApplyPreset legacy validation + Liquid frost 0/50/100%
    CHECK(resolve_compact_dock_enabled(0x03000000u, LayoutMode::Islands) == true);
    CHECK(resolve_compact_dock_enabled(0x03000002u, LayoutMode::ChromebookPill) == false);
    CHECK(resolve_compact_dock_enabled(0x03000003u, LayoutMode::Islands) == true);
    CHECK(resolve_compact_dock_enabled(0x03000004u, LayoutMode::IndividualElements) == true);
    CHECK(resolve_compact_dock_enabled(0x03000005u, LayoutMode::Docked) == false);
    CHECK(resolve_compact_dock_enabled(0x03000006u, LayoutMode::ChromebookPill) == true);
    CHECK(resolve_compact_dock_enabled(with_compact_pref(0x03000000u, CompactDockPref::ExplicitOff), LayoutMode::Islands) == false);
    CHECK(resolve_compact_dock_enabled(with_compact_pref(0x03000002u, CompactDockPref::ExplicitOn), LayoutMode::ChromebookPill) == true);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema4(MaterialId::LiquidGlass, 35u, CompactDockPref::ThemeDefault, false), LayoutMode::Islands) == true);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ThemeDefault, false), LayoutMode::ChromebookPill) == false);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ExplicitOn, false), LayoutMode::ChromebookPill) == true);

    CHECK(is_valid_apply_preset_code(0u));
    CHECK(is_valid_apply_preset_code(7u));
    CHECK(!is_valid_apply_preset_code(8u));
    CHECK(!is_valid_apply_preset_code(0x01000001u));
    CHECK(!is_valid_apply_preset_code(0x02000001u));
    CHECK(!is_valid_apply_preset_code(0x03000001u));
    CHECK(!is_valid_apply_preset_code(0x05000000u));
    CHECK(legacy_preset_default_layout(3u) == LayoutMode::ChromebookPill);
    CHECK(legacy_preset_default_layout(0x03000002u) == LayoutMode::ChromebookPill);
    CHECK(legacy_preset_default_layout(0x03000004u) == LayoutMode::IndividualElements);
    CHECK(legacy_preset_default_layout(0x03000005u) == LayoutMode::Docked);

    const RoundlyConfigSnapshot liq0 = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 0u);
    const RoundlyConfigSnapshot liq50 = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 50u);
    const RoundlyConfigSnapshot liq100 = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 100u);
    CHECK(liq0.baseMaterial.blur < liq50.baseMaterial.blur);
    CHECK(liq50.baseMaterial.blur < liq100.baseMaterial.blur);
    CHECK(preset_variant(liq50.activePresetIndex) == 50u);

    // 2. All legacy 0..7 migrations -> Schema 4 directly
    const MaterialId expectedLegacyMaterials[8] = {
        MaterialId::LiquidGlass,
        MaterialId::LiquidGlass,
        MaterialId::Acrylic,
        MaterialId::Acrylic,
        MaterialId::Acrylic,
        MaterialId::LiquidGlass,
        MaterialId::Clear,
        MaterialId::Acrylic
    };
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
                cfg.baseMaterial = detail::make_legacy0_id2();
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
        for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
            cfg.states[i].material = detail::make_legacy0_id2();
            cfg.states[i].material.aeroReflections = 0x5u; // bit 0 stripped, bit 2 kept
            cfg.states[i].layout.styleTrayOverflow = 1u;
        }
        CHECK(migrate_config_snapshot(cfg));
        CHECK(preset_schema(cfg.activePresetIndex) == kPresetSchemaV4);
        CHECK(decode_material_code(cfg.activePresetIndex).materialId == expectedLegacyMaterials[leg]);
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

    // 3. Schema 1, 2 & 3 -> Schema 4 direct migration checks
    {
        RoundlyConfigSnapshot s1Fallback = make_default_config();
        s1Fallback.activePresetIndex = 0x01000001u;
        s1Fallback.baseMaterial = detail::make_v1001_id1();
        s1Fallback.baseLayout = detail::make_v1001_layout(LayoutMode::Docked);
        CHECK(migrate_config_snapshot(s1Fallback));
        CHECK(preset_schema(s1Fallback.activePresetIndex) == kPresetSchemaV4);
        CHECK(decode_material_code(s1Fallback.activePresetIndex).materialId == MaterialId::Acrylic);
        CHECK(s1Fallback.baseMaterial.material == static_cast<uint32_t>(MaterialKind::Acrylic));
        CHECK(!migrate_config_snapshot(s1Fallback));

        RoundlyConfigSnapshot s2Clear = make_material_config(MaterialId::Clear, LayoutMode::Docked);
        s2Clear.activePresetIndex = 0x02000005u;
        CHECK(migrate_config_snapshot(s2Clear));
        CHECK(preset_schema(s2Clear.activePresetIndex) == kPresetSchemaV4);
        CHECK(decode_material_code(s2Clear.activePresetIndex).materialId == MaterialId::Clear);
        CHECK(!migrate_config_snapshot(s2Clear));

        RoundlyConfigSnapshot s3Capsule = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill);
        s3Capsule.activePresetIndex = 0x03000002u;
        s3Capsule.baseMaterial = detail::make_v3_id2_material();
        CHECK(preset_schema(s3Capsule.activePresetIndex) == kPresetSchemaV3);
        CHECK(migrate_config_snapshot(s3Capsule));
        CHECK(preset_schema(s3Capsule.activePresetIndex) == kPresetSchemaV4);
        CHECK(decode_material_code(s3Capsule.activePresetIndex).materialId == MaterialId::Acrylic);
        CHECK(s3Capsule.baseLayout.mode == static_cast<uint32_t>(LayoutMode::ChromebookPill));
        CHECK(!migrate_config_snapshot(s3Capsule));

        // Custom color tweak in Schema 2 -> kVariantCustom (0xFF) preserving custom tint
        RoundlyConfigSnapshot s2Custom = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
        s2Custom.activePresetIndex = 0x02000003u;
        s2Custom.baseMaterial.tintR = 0.33f;
        s2Custom.baseLayout.outerMarginEnds = 29.0f;
        CHECK(migrate_config_snapshot(s2Custom));
        CHECK(preset_schema(s2Custom.activePresetIndex) == kPresetSchemaV4);
        CHECK(preset_variant(s2Custom.activePresetIndex) == kVariantCustom);
        CHECK(approx_eq(s2Custom.baseMaterial.tintR, 0.33f));
        CHECK(approx_eq(s2Custom.baseLayout.outerMarginEnds, 29.0f));
        CHECK(!migrate_config_snapshot(s2Custom));
    }

    // 4. Unknown future schema (> 4) MUST be left untouched
    {
        RoundlyConfigSnapshot fut = make_default_config();
        fut.activePresetIndex = 0x05020500u;
        fut.baseLayout.styleTrayOverflow = 1u;
        const RoundlyConfigSnapshot orig = fut;
        CHECK(!migrate_config_snapshot(fut));
        CHECK(std::memcmp(&fut, &orig, sizeof(fut)) == 0);
    }

    // 5. ConfigStore backup creation (.bak-pre-schema4), idempotency, future schema preservation, and write-failure propagation
    {
        ScopedTempDir dir(L"schema4_mig");
        const fs::path cfgPath = dir.path / L"config.json";
        const fs::path bakPath = cfgPath.wstring() + L".bak-pre-schema4";
        const fs::path oldBak3Path = cfgPath.wstring() + L".bak-pre-schema3";

        RoundlyConfigSnapshot v3Disk = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 50u);
        v3Disk.baseMaterial = detail::make_v3_liquid_glass_material(50u);
        v3Disk.activePresetIndex = 0x03003200u;
        const std::string origRaw = serialize_config_to_json(v3Disk);
        {
            std::ofstream ofs(cfgPath, std::ios::binary);
            ofs.write(origRaw.data(), static_cast<std::streamsize>(origRaw.size()));
        }

        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot loaded{};
        CHECK(store.load(loaded));
        CHECK(preset_schema(loaded.activePresetIndex) == kPresetSchemaV4);
        CHECK(decode_material_code(loaded.activePresetIndex).materialId == MaterialId::LiquidGlass);
        CHECK(decode_material_code(loaded.activePresetIndex).variant == 50u);
        CHECK(fs::exists(bakPath));
        CHECK(!fs::exists(oldBak3Path));
        {
            std::ifstream bfs(bakPath, std::ios::binary);
            std::string bakContent((std::istreambuf_iterator<char>(bfs)), std::istreambuf_iterator<char>());
            CHECK(bakContent == origRaw);
        }

        // Subsequent save must NOT overwrite an existing .bak-pre-schema4
        RoundlyConfigSnapshot nextCfg = make_default_config();
        nextCfg.revision = 9u;
        CHECK(store.save(nextCfg));
        {
            std::ifstream bfs(bakPath, std::ios::binary);
            std::string bakContent((std::istreambuf_iterator<char>(bfs)), std::istreambuf_iterator<char>());
            CHECK(bakContent == origRaw);
        }

        // Direct save() of v4 over pre-v4 file on disk also writes byte-exact .bak-pre-schema4
        const fs::path directCfgPath = dir.path / L"direct_v3.json";
        const fs::path directBakPath = directCfgPath.wstring() + L".bak-pre-schema4";
        RoundlyConfigSnapshot s2Disk = make_material_config(MaterialId::Clear, LayoutMode::Docked);
        s2Disk.activePresetIndex = 0x02000005u;
        const std::string s2Raw = serialize_config_to_json(s2Disk);
        {
            std::ofstream ofs(directCfgPath, std::ios::binary);
            ofs.write(s2Raw.data(), static_cast<std::streamsize>(s2Raw.size()));
        }
        ConfigStore directStore(directCfgPath.wstring());
        CHECK(directStore.save(make_default_config()));
        CHECK(fs::exists(directBakPath));
        {
            std::ifstream bfs(directBakPath, std::ios::binary);
            std::string bakContent((std::istreambuf_iterator<char>(bfs)), std::istreambuf_iterator<char>());
            CHECK(bakContent == s2Raw);
        }

        // Future schema (> 4) on disk: load leaves untouched, no backup, save refuses overwrite
        const fs::path futPath = dir.path / L"future_config.json";
        const fs::path futBakPath = futPath.wstring() + L".bak-pre-schema4";
        RoundlyConfigSnapshot futDisk = make_default_config();
        futDisk.activePresetIndex = 0x05000000u;
        futDisk.baseLayout.styleTrayOverflow = 1u;
        const std::string futRaw = serialize_config_to_json(futDisk);
        {
            std::ofstream ofs(futPath, std::ios::binary);
            ofs.write(futRaw.data(), static_cast<std::streamsize>(futRaw.size()));
        }
        ConfigStore futStore(futPath.wstring());
        RoundlyConfigSnapshot futLoaded{};
        CHECK(futStore.load(futLoaded));
        CHECK(futLoaded.activePresetIndex == 0x05000000u);
        CHECK(futLoaded.baseLayout.styleTrayOverflow == 1u);
        CHECK(!fs::exists(futBakPath));
        CHECK(!futStore.save(make_default_config()));
        {
            std::ifstream ffs(futPath, std::ios::binary);
            std::string afterRaw((std::istreambuf_iterator<char>(ffs)), std::istreambuf_iterator<char>());
            CHECK(afterRaw == futRaw);
        }

        // Write failure must report false rather than faking migration persistence success
        const fs::path roPath = dir.path / L"readonly_v3.json";
        {
            std::ofstream ofs(roPath, std::ios::binary);
            ofs.write(origRaw.data(), static_cast<std::streamsize>(origRaw.size()));
        }
        CHECK(SetFileAttributesW(roPath.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE);
        ConfigStore roStore(roPath.wstring());
        RoundlyConfigSnapshot roLoaded{};
        CHECK(!roStore.load(roLoaded));
        SetFileAttributesW(roPath.c_str(), FILE_ATTRIBUTE_NORMAL);
    }
}

void test_wave2_monitor_routing_and_shell_theme() {
    std::printf("[TEST] Wave 2 Astra per-monitor routing & SystemUsesLightTheme...\n");

    auto makeAnalysis = [](uint32_t monKey, uint32_t flags, WallpaperColorSource src, uint64_t gen, float l = 0.65f, float a = 0.08f, float b = -0.14f) {
        RoundlyWallpaperAnalysisPayload p{};
        p.version = kAppearancePayloadVersion;
        p.sizeBytes = sizeof(p);
        p.monitorKey = monKey;
        p.flags = flags;
        p.workerEpoch = 5000u;
        p.generation = gen;
        p.colorSource = static_cast<uint32_t>(src);
        p.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        p.dominantL = l;
        p.dominantA = a;
        p.dominantB = b;
        p.confidence = 0.85f;
        p.stripLumaP10 = 0.1f;
        p.stripLumaP50 = 0.25f;
        p.stripLumaP90 = 0.5f;
        return p;
    };

    MonitorAppearanceCoordinator coord(9001u);

    // Initially empty -> MONITOR_NOT_FOUND
    RoundlyMonitorAppearancePayload queried{};
    std::string err;
    CHECK(!coord.query_monitor_appearance(0u, 1001u, queried, err));
    CHECK(err == "MONITOR_NOT_FOUND");

    // Known monitor without analysis yet -> ANALYSIS_PENDING
    coord.note_layout_frame(1001u, 1920u, 48u);
    CHECK(!coord.query_monitor_appearance(0u, 1001u, queried, err));
    CHECK(err == "ANALYSIS_PENDING");

    // Multi-monitor independent routing: Monitor 1001 static, Monitor 1002 live
    CHECK(coord.record_wallpaper_analysis(
        makeAnalysis(1001u, kAnalysisValid | kAnalysisHasStrip | kAnalysisHasMica | kAnalysisHasHue, WallpaperColorSource::StaticWallpaper, 1u),
        true));
    CHECK(coord.record_wallpaper_analysis(
        makeAnalysis(1002u, kAnalysisValid | kAnalysisLive, WallpaperColorSource::Unavailable, 1u),
        false));

    // Reject stale generation on same workerEpoch
    CHECK(!coord.record_wallpaper_analysis(
        makeAnalysis(1001u, kAnalysisValid, WallpaperColorSource::NeutralFallback, 0u),
        false));

    RoundlyConfigSnapshot cfg = make_default_config(); // LiquidGlass
    StateSignals sig{};
    sig.systemUsesLightTheme = false;
    sig.transparencyEnabled = true;

    MonitorRoutingDecision d1 = coord.evaluate_monitor(1001u, cfg, sig, true);
    MonitorRoutingDecision d2 = coord.evaluate_monitor(1002u, cfg, sig, true);
    CHECK(d1.valid && d1.needsRenderPrep);
    CHECK(d1.needSurfaceTransfer);
    CHECK(d1.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact));
    CHECK(d1.payload.daemonEpoch == 9001u);

    CHECK(d2.valid && !d2.needsRenderPrep);
    CHECK(d2.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    CHECK(d2.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::LiveWallpaper));

    // Layout size change resets surfaceTransferred
    coord.mark_surface_transferred(1001u, true);
    CHECK(!coord.evaluate_monitor(1001u, cfg, sig, true).needSurfaceTransfer);
    CHECK(coord.note_layout_frame(1001u, 2560u, 48u));
    CHECK(coord.evaluate_monitor(1001u, cfg, sig, true).needSurfaceTransfer);

    // Mica -> T1 native candidate; WallpaperBrushUnavailable reroutes ONCE to T2
    apply_material_selection(cfg, MaterialId::Mica);
    MonitorRoutingDecision mica1 = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(mica1.valid && !mica1.needsRenderPrep);
    CHECK(mica1.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    CHECK((mica1.payload.flags & kAppearanceNativeMica) != 0u);

    RoundlyMonitorAppearancePayload tapFail = mica1.payload;
    tapFail.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    tapFail.flags = kAppearanceApplied;
    tapFail.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::WallpaperBrushUnavailable);
    AppliedAppearanceAction act1 = coord.on_tap_applied(tapFail);
    CHECK(act1.accepted);
    CHECK(act1.rerouteMonitorToT2);
    CHECK(act1.monitorKey == 1001u);

    MonitorRoutingDecision micaFallback = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(micaFallback.valid && micaFallback.needsRenderPrep);
    CHECK(micaFallback.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact));
    CHECK(micaFallback.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::WallpaperBrushUnavailable));
    CHECK((micaFallback.payload.flags & kAppearanceNativeMica) == 0u);

    // Repeated WallpaperBrushUnavailable must NOT trigger infinite reroute loop
    RoundlyMonitorAppearancePayload tapRepeatFail = micaFallback.payload;
    tapRepeatFail.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    tapRepeatFail.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::WallpaperBrushUnavailable);
    AppliedAppearanceAction actRepeat = coord.on_tap_applied(tapRepeatFail);
    CHECK(actRepeat.accepted);
    CHECK(!actRepeat.rerouteMonitorToT2);

    // Transparency toggle clears session Mica fallback and retries T1 native brush
    StateSignals transpOff = sig;
    transpOff.transparencyEnabled = false;
    coord.on_theme_or_transparency_changed(sig, transpOff);
    CHECK(!coord.session_mica_brush_unavailable());

    MonitorRoutingDecision transpOffDec = coord.evaluate_monitor(1001u, cfg, transpOff, true);
    CHECK(transpOffDec.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T0_Static));
    CHECK(transpOffDec.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::TransparencyDisabled));
    CHECK((transpOffDec.payload.flags & kAppearanceTransparencyOff) != 0u);
    CHECK(approx_eq(transpOffDec.payload.tintOpacity, 1.0f));
    CHECK(approx_eq(transpOffDec.payload.luminosityOpacity, 1.0f));

    // Restoring transparency re-routes Mica to T1 native candidate
    coord.on_theme_or_transparency_changed(transpOff, sig);
    MonitorRoutingDecision micaRestored = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(micaRestored.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));

    // HighContrast overrides to T0 system panel
    StateSignals hcSig = sig;
    hcSig.highContrast = true;
    MonitorRoutingDecision hcDec = coord.evaluate_monitor(1001u, cfg, hcSig, true);
    CHECK(hcDec.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T0_Static));
    CHECK(hcDec.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::HighContrast));
    CHECK((hcDec.payload.flags & kAppearanceHighContrast) != 0u);

    // Acrylic & Blur stay on T1 HostBackdrop
    apply_material_selection(cfg, MaterialId::Acrylic);
    CHECK(coord.evaluate_monitor(1001u, cfg, sig, true).payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    apply_material_selection(cfg, MaterialId::Blur);
    CHECK(coord.evaluate_monitor(1001u, cfg, sig, true).payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));

    // Light vs Dark SystemUsesLightTheme + AdaptiveWallpaperColor changes resolved tint
    cfg.activePresetIndex = with_adaptive_wallpaper_color(cfg.activePresetIndex, true);
    StateSignals lightSig = sig;
    lightSig.systemUsesLightTheme = true;
    MonitorRoutingDecision darkRes = coord.evaluate_monitor(1001u, cfg, sig, true);
    MonitorRoutingDecision lightRes = coord.evaluate_monitor(1001u, cfg, lightSig, true);
    CHECK((darkRes.payload.flags & kAppearanceAdaptive) != 0u);
    CHECK((darkRes.payload.flags & kAppearanceLight) == 0u);
    CHECK((lightRes.payload.flags & kAppearanceLight) != 0u);
    CHECK(lightRes.payload.tintR > darkRes.payload.tintR);

    // Query primary via monitorKey=0 and reject stale daemonEpoch in Applied
    CHECK(coord.query_monitor_appearance(0u, 1001u, queried, err));
    CHECK(queried.analysis.monitorKey == 1001u);

    RoundlyMonitorAppearancePayload wrongEpoch = lightRes.payload;
    wrongEpoch.daemonEpoch = 12345u;
    wrongEpoch.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    CHECK(!coord.on_tap_applied(wrongEpoch).accepted);

    // Remove monitor & reset_all cleanup
    coord.remove_monitor(1002u);
    CHECK(!coord.query_monitor_appearance(1002u, 1001u, queried, err));
    CHECK(err == "MONITOR_NOT_FOUND");
    coord.reset_all();
    CHECK(!coord.query_monitor_appearance(0u, 1001u, queried, err));
    CHECK(err == "MONITOR_NOT_FOUND");

    // Registry helper must read SystemUsesLightTheme (NOT AppsUseLightTheme) and EnableTransparency
    const std::wstring regSubkey = L"Software\\RoundlyDaemonTest_" + std::to_wstring(GetCurrentProcessId());
    HKEY hTestKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, regSubkey.c_str(), 0, nullptr, 0, KEY_WRITE | KEY_READ, nullptr, &hTestKey, nullptr) == ERROR_SUCCESS) {
        DWORD appsLight = 1u;
        DWORD sysLight = 0u;
        DWORD transp = 1u;
        RegSetValueExW(hTestKey, L"AppsUseLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&appsLight), sizeof(appsLight));
        RegSetValueExW(hTestKey, L"SystemUsesLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&sysLight), sizeof(sysLight));
        RegSetValueExW(hTestKey, L"EnableTransparency", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&transp), sizeof(transp));

        ShellThemeSignals ts1 = query_personalize_key_signals(hTestKey);
        CHECK(!ts1.systemUsesLightTheme);
        CHECK(ts1.transparencyEnabled);

        appsLight = 0u;
        sysLight = 1u;
        transp = 0u;
        RegSetValueExW(hTestKey, L"AppsUseLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&appsLight), sizeof(appsLight));
        RegSetValueExW(hTestKey, L"SystemUsesLightTheme", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&sysLight), sizeof(sysLight));
        RegSetValueExW(hTestKey, L"EnableTransparency", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&transp), sizeof(transp));

        ShellThemeSignals ts2 = query_personalize_key_signals(hTestKey);
        CHECK(ts2.systemUsesLightTheme);
        CHECK(!ts2.transparencyEnabled);

        RegCloseKey(hTestKey);
        RegDeleteKeyW(HKEY_CURRENT_USER, regSubkey.c_str());
    }
}

void test_wave2_orthogonal_tray_menu() {
    std::printf("[TEST] Wave 2 orthogonal tray menu & commands...\n");

    HMODULE hDaemonRes = LoadLibraryExW(ROUNDLYD_EXE_PATH, nullptr, LOAD_LIBRARY_AS_DATAFILE);
    CHECK(hDaemonRes != nullptr);

    uint32_t pickedMaterial = 999u;
    uint32_t pickedLayout = 999u;
    uint32_t pickedCompact = 999u;
    int adaptiveToggleCount = 0;
    bool lastAdaptiveVal = false;

    TrayCallbacks cb{};
    cb.onSelectMaterial = [&](uint32_t id) { pickedMaterial = id; };
    cb.onSelectLayoutMode = [&](uint32_t m) { pickedLayout = m; };
    cb.onSelectCompactPref = [&](uint32_t p) { pickedCompact = p; };
    cb.onToggleAdaptiveColor = [&](bool a) {
        ++adaptiveToggleCount;
        lastAdaptiveVal = a;
    };

    TrayMenuState st{};
    st.enabled = true;
    st.safeMode = false;
    st.layoutMode = static_cast<uint32_t>(LayoutMode::ChromebookPill);
    st.activePresetIndex = encode_preset_schema4(
        MaterialId::MicaAlt, kVariantDefault, CompactDockPref::ThemeDefault, true);

    TrayIcon tray;
    tray.configure_menu(cb, st);

    HMENU hMenu = tray.build_context_menu(hDaemonRes);
    CHECK(hMenu != nullptr);
    if (hMenu) {
        // Items: Open Settings (0), Material (1), Taskbar Shape (2), Compact Dock (3), Adaptive Color (4), Separator (5), Pause (6), Reset (7), Separator (8), Exit (9)
        CHECK(GetMenuItemCount(hMenu) == 10);

        HMENU hMaterial = GetSubMenu(hMenu, 1);
        CHECK(hMaterial != nullptr && GetMenuItemCount(hMaterial) == 5);
        CHECK((GetMenuState(hMaterial, 2, MF_BYPOSITION) & MF_CHECKED) != 0u); // MicaAlt at index 2
        CHECK((GetMenuState(hMaterial, 0, MF_BYPOSITION) & MF_CHECKED) == 0u);

        HMENU hShape = GetSubMenu(hMenu, 2);
        CHECK(hShape != nullptr && GetMenuItemCount(hShape) == 4);
        CHECK((GetMenuState(hShape, 1, MF_BYPOSITION) & MF_CHECKED) != 0u); // Capsule at index 1
        CHECK((GetMenuState(hShape, 0, MF_BYPOSITION) & MF_CHECKED) == 0u);

        HMENU hCompact = GetSubMenu(hMenu, 3);
        CHECK(hCompact != nullptr && GetMenuItemCount(hCompact) == 3);
        CHECK((GetMenuState(hCompact, 0, MF_BYPOSITION) & MF_CHECKED) != 0u); // Auto checked

        CHECK((GetMenuState(hMenu, 4, MF_BYPOSITION) & MF_CHECKED) != 0u); // Adaptive checked
        DestroyMenu(hMenu);
    }

    tray.dispatch_command(TrayIcon::kCmdMaterialBase + static_cast<UINT>(MaterialId::Blur));
    CHECK(pickedMaterial == static_cast<uint32_t>(MaterialId::Blur));

    tray.dispatch_command(TrayIcon::kCmdLayoutBase + static_cast<UINT>(LayoutMode::Docked));
    CHECK(pickedLayout == static_cast<uint32_t>(LayoutMode::Docked));

    tray.dispatch_command(TrayIcon::kCmdCompactOn);
    CHECK(pickedCompact == static_cast<uint32_t>(CompactDockPref::ExplicitOn));

    tray.dispatch_command(TrayIcon::kCmdToggleAdaptiveColor);
    CHECK(adaptiveToggleCount == 1);
    CHECK(lastAdaptiveVal == false);

    if (hDaemonRes) {
        FreeLibrary(hDaemonRes);
    }
}

void test_wave1a_analysis_retry_and_cancellation() {
    std::printf("[TEST] Wave 1A bounded SyncMonitorAnalysis retry & cancellation...\n");

    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    MonitorAnalysisRetryTracker tracker;

    // 1. Bounded scheduling at 350 ms interval + debounce + exhaustion after 8 retries
    CHECK(!tracker.next_due_time(1u).has_value());
    CHECK(tracker.schedule_retry(0u, 1u, 1u, t0));
    CHECK(tracker.has_pending(0u, 1u));
    CHECK(tracker.pending_count() == 1u);

    // Duplicate schedule while already pending at same epoch must debounce (keep original deadline)
    CHECK(tracker.schedule_retry(0u, 1u, 2u, t0 + std::chrono::milliseconds(150)));
    const auto due1 = tracker.next_due_time(1u);
    CHECK(due1.has_value() && *due1 == t0 + MonitorAnalysisRetryTracker::kRetryInterval);

    // Before 350ms -> nothing due
    CHECK(tracker.pop_due(1u, t0 + std::chrono::milliseconds(349)).empty());
    // At 350ms -> retry 1 pops cleanly
    auto popped = tracker.pop_due(1u, t0 + MonitorAnalysisRetryTracker::kRetryInterval);
    CHECK(popped.size() == 1u);
    CHECK(popped[0].first == 0u && popped[0].second == 1u);
    CHECK(tracker.pending_count() == 0u);

    // Max retries check: 8 succeeds, 9 fails cleanly
    CHECK(tracker.schedule_retry(1001u, 1u, MonitorAnalysisRetryTracker::kMaxRetries, t0));
    CHECK(tracker.has_pending(1001u, 1u));
    CHECK(!tracker.schedule_retry(2002u, 1u, MonitorAnalysisRetryTracker::kMaxRetries + 1u, t0));
    CHECK(!tracker.has_pending(2002u, 1u));

    // 2. resetEpoch_ advance cancels all stale-epoch retries automatically
    CHECK(tracker.schedule_retry(0u, 1u, 1u, t0));
    CHECK(tracker.pending_count() == 2u);
    CHECK(!tracker.next_due_time(2u).has_value());
    CHECK(tracker.pending_count() == 0u);

    // 3. Primary monitor 19 WallpaperAnalysisChanged arrival cancels both canonical key and wildcard 0
    CHECK(tracker.schedule_retry(0u, 2u, 1u, t0));
    CHECK(tracker.schedule_retry(0x12FA5060u, 2u, 1u, t0));
    CHECK(tracker.pending_count() == 2u);
    tracker.cancel_for_monitor(0x12FA5060u, true);
    CHECK(!tracker.has_pending(0u, 2u));
    CHECK(!tracker.has_pending(0x12FA5060u, 2u));
    CHECK(tracker.pending_count() == 0u);

    // 4. cancel_all clears everything immediately
    CHECK(tracker.schedule_retry(0u, 2u, 1u, t0));
    CHECK(tracker.schedule_retry(3003u, 2u, 2u, t0));
    tracker.cancel_all();
    CHECK(tracker.pending_count() == 0u);
    CHECK(!tracker.next_due_time(2u).has_value());

    // 5. Coordinator stops needing retry once primary analysis is recorded
    MonitorAppearanceCoordinator coord(42u);
    CHECK(!coord.has_analysis(0u));
    RoundlyWallpaperAnalysisPayload p{};
    p.version = kAppearancePayloadVersion;
    p.sizeBytes = sizeof(p);
    p.monitorKey = 0x12FA5060u;
    p.flags = kAnalysisValid | kAnalysisHasStrip | kAnalysisHasMica;
    p.workerEpoch = 88u;
    p.generation = 1u;
    p.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
    p.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
    CHECK(coord.record_wallpaper_analysis(p, true));
    CHECK(coord.has_analysis(0u));
    CHECK(coord.has_analysis(0x12FA5060u));
}

void test_wave3b0_surface_transfer_and_retry() {
    std::printf("[TEST] Wave 3B.0 SurfaceTransferArgs PID & SurfaceUnavailable retry...\n");

    // 1. Named struct prevents swapping targetPid vs monitorKey in serialized RoundlySurfaceRequestPayload
    SurfaceTransferArgs args{};
    args.targetPid = 3896u;
    args.monitorKey = 0x12FA5060u;
    args.widthPx = 2560u;
    args.heightPx = 48u;
    args.epoch = 5u;
    args.maxRetries = 10;
    args.configRevision = 7u;
    args.serial = 42u;

    const RoundlySurfaceRequestPayload req = build_surface_request_payload(args);
    uint8_t rawBytes[sizeof(RoundlySurfaceRequestPayload)]{};
    std::memcpy(rawBytes, &req, sizeof(req));
    uint32_t wireTargetPid = 0;
    uint32_t wireMonitorKey = 0;
    uint32_t wireWidth = 0;
    uint32_t wireHeight = 0;
    std::memcpy(&wireTargetPid, rawBytes + 0, sizeof(uint32_t));
    std::memcpy(&wireMonitorKey, rawBytes + 4, sizeof(uint32_t));
    std::memcpy(&wireWidth, rawBytes + 8, sizeof(uint32_t));
    std::memcpy(&wireHeight, rawBytes + 12, sizeof(uint32_t));
    CHECK(wireTargetPid == 3896u);
    CHECK(wireTargetPid != 0x12FA5060u);
    CHECK(wireMonitorKey == 0x12FA5060u);
    CHECK(wireWidth == 2560u);
    CHECK(wireHeight == 48u);

    // 2. Bounded single retry on SurfaceUnavailable per (monitorKey, configRevision)
    MonitorAppearanceCoordinator coord(1234u);
    RoundlyWallpaperAnalysisPayload analysis{};
    analysis.version = kAppearancePayloadVersion;
    analysis.sizeBytes = sizeof(analysis);
    analysis.monitorKey = 0x12FA5060u;
    analysis.flags = kAnalysisValid | kAnalysisHasStrip | kAnalysisHasMica;
    analysis.workerEpoch = 777u;
    analysis.generation = 1u;
    analysis.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
    analysis.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
    CHECK(coord.record_wallpaper_analysis(analysis, true));
    coord.note_layout_frame(0x12FA5060u, 2560u, 48u);

    RoundlyConfigSnapshot cfg = make_default_config();
    cfg.revision = 7u;
    StateSignals sig{};
    sig.transparencyEnabled = true;

    MonitorRoutingDecision d1 = coord.evaluate_monitor(0x12FA5060u, cfg, sig, true);
    CHECK(d1.valid && d1.needsRenderPrep && d1.needSurfaceTransfer);
    coord.mark_surface_transferred(0x12FA5060u, true);

    MonitorRoutingDecision d2 = coord.evaluate_monitor(0x12FA5060u, cfg, sig, true);
    CHECK(d2.valid && d2.needsRenderPrep && !d2.needSurfaceTransfer);
    CHECK((d2.payload.flags & kAppearanceSurfaceReady) != 0u);

    // First SurfaceUnavailable on rev=7 -> clears stale surfaceTransferred and triggers single retry
    RoundlyMonitorAppearancePayload appFail1 = d2.payload;
    appFail1.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    appFail1.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable);
    AppliedAppearanceAction act1 = coord.on_tap_applied(appFail1);
    CHECK(act1.accepted);
    CHECK(!act1.rerouteMonitorToT2);
    CHECK(act1.retrySurfaceTransfer);

    MonitorRoutingDecision dRetry = coord.evaluate_monitor(0x12FA5060u, cfg, sig, true);
    CHECK(dRetry.valid && dRetry.needsRenderPrep && dRetry.needSurfaceTransfer);
    CHECK((dRetry.payload.flags & kAppearanceSurfaceReady) == 0u);

    // Second SurfaceUnavailable on SAME rev=7 -> blocked (no infinite loop)
    RoundlyMonitorAppearancePayload appFail2 = dRetry.payload;
    appFail2.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    appFail2.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable);
    AppliedAppearanceAction act2 = coord.on_tap_applied(appFail2);
    CHECK(act2.accepted);
    CHECK(!act2.retrySurfaceTransfer);

    // Advancing configRevision resets the bounded retry guard for the new revision
    cfg.revision = 8u;
    MonitorRoutingDecision dRev8 = coord.evaluate_monitor(0x12FA5060u, cfg, sig, true);
    RoundlyMonitorAppearancePayload appFailRev8 = dRev8.payload;
    appFailRev8.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    appFailRev8.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable);
    AppliedAppearanceAction actRev8 = coord.on_tap_applied(appFailRev8);
    CHECK(actRev8.accepted);
    CHECK(actRev8.retrySurfaceTransfer);

    // Legitimate T1/T0 fallbacks must NEVER trigger surface transfer retry
    StateSignals liveSig = sig;
    liveSig.liveWallpaperDetected = true;
    MonitorRoutingDecision dLive = coord.evaluate_monitor(0x12FA5060u, cfg, liveSig, true);
    CHECK(dLive.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    RoundlyMonitorAppearancePayload appLive = dLive.payload;
    appLive.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    appLive.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::LiveWallpaper);
    AppliedAppearanceAction actLive = coord.on_tap_applied(appLive);
    CHECK(actLive.accepted && !actLive.retrySurfaceTransfer && !actLive.rerouteMonitorToT2);
}

void test_wave3b1_dirty_refresh_and_prep_retry() {
    std::printf("[TEST] Wave 3B.1 dirty analysis refresh & PrepareRender retry...\n");

    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    constexpr uint32_t kMon = 0x12FA5060u;

    auto makeAnalysis = [](uint32_t monKey, uint64_t epoch, uint64_t gen) {
        RoundlyWallpaperAnalysisPayload p{};
        p.version = kAppearancePayloadVersion;
        p.sizeBytes = sizeof(p);
        p.monitorKey = monKey;
        p.flags = kAnalysisValid | kAnalysisHasStrip | kAnalysisHasMica;
        p.workerEpoch = epoch;
        p.generation = gen;
        p.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
        p.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        return p;
    };

    MonitorAppearanceCoordinator coord(4000u);
    MonitorAnalysisRetryTracker analysisTracker;

    // 1. Existing gen=1 analysis recorded -> clean
    CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 500u, 1u), true));
    CHECK(coord.has_analysis(kMon));
    CHECK(!coord.needs_analysis_sync(kMon));
    CHECK(!coord.needs_analysis_sync(0u));

    // 2. IPC 19 WallpaperAnalysisChanged(kMon, gen=2) marks alreadyHave monitor dirty
    coord.mark_analysis_dirty(kMon, 2u);
    CHECK(coord.has_analysis(kMon));
    CHECK(coord.needs_analysis_sync(kMon));
    CHECK(coord.needs_analysis_sync(0u));

    // Transient IPC 17 failure on dirty monitor MUST allow bounded retry scheduling
    CHECK(analysisTracker.schedule_retry(kMon, 7u, 1u, t0));
    CHECK(analysisTracker.has_pending(kMon, 7u));

    // Stale gen=1 return under same workerEpoch keeps needs_analysis_sync true
    CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 500u, 1u), true));
    CHECK(coord.needs_analysis_sync(kMon));
    auto due1 = analysisTracker.pop_due(7u, t0 + MonitorAnalysisRetryTracker::kRetryInterval);
    CHECK(due1.size() == 1u && due1[0].first == kMon && due1[0].second == 1u);

    // Next attempt hits transient failure -> schedules retry 2
    CHECK(analysisTracker.schedule_retry(kMon, 7u, 2u, t0 + std::chrono::milliseconds(350)));
    CHECK(analysisTracker.has_pending(kMon, 7u));

    // Fresh gen=2 arrives -> clears dirty & cancels retries
    CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 500u, 2u), true));
    CHECK(!coord.needs_analysis_sync(kMon));
    analysisTracker.cancel_for_monitor(kMon, true);
    CHECK(!analysisTracker.has_pending(kMon, 7u));

    // 3. New workerEpoch clears dirty even if generation restarts at 1
    coord.mark_analysis_dirty(kMon, 5u);
    CHECK(coord.needs_analysis_sync(kMon));
    CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 501u, 1u), true));
    CHECK(!coord.needs_analysis_sync(kMon));

    // 4. resetEpoch_ bump purges any in-flight dirty refresh retry immediately
    coord.mark_analysis_dirty(kMon, 3u);
    CHECK(analysisTracker.schedule_retry(kMon, 7u, 1u, t0));
    CHECK(!analysisTracker.next_due_time(8u).has_value());
    CHECK(analysisTracker.pending_count() == 0u);

    // 5. PrepareRender bounded single 50 ms retry configuration
    MonitorAnalysisRetryTracker prepTracker(1u, std::chrono::milliseconds(50));
    CHECK(prepTracker.max_retries() == 1u);
    CHECK(prepTracker.interval() == std::chrono::milliseconds(50));
    CHECK(prepTracker.schedule_retry(kMon, 10u, 1u, t0));
    CHECK(prepTracker.pop_due(10u, t0 + std::chrono::milliseconds(49)).empty());
    auto prepDue = prepTracker.pop_due(10u, t0 + std::chrono::milliseconds(50));
    CHECK(prepDue.size() == 1u && prepDue[0].first == kMon && prepDue[0].second == 1u);
    // Second retry exceeds cap of 1
    CHECK(!prepTracker.schedule_retry(kMon, 10u, 2u, t0 + std::chrono::milliseconds(50)));
    CHECK(prepTracker.pending_count() == 0u);
}

void test_fix1_config_safety() {
    std::printf("[TEST] FIX-1 config safety (K01/K05/K06/K08)...\n");

    auto read_bytes = [](const fs::path& p) {
        std::ifstream ifs(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    };
    auto write_bytes = [](const fs::path& p, const std::string& s) {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs.write(s.data(), static_cast<std::streamsize>(s.size()));
    };

    // K01: corrupt JSON and foreign protocolVersion are Errors (never Missing), file stays byte-exact.
    {
        ScopedTempDir dir(L"fix1_k01");
        const fs::path cfgPath = dir.path / L"config.json";

        const std::string corrupt = "{ broken json !!!";
        write_bytes(cfgPath, corrupt);
        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot loaded{};
        CHECK(store.load_status(loaded) == ConfigLoadStatus::Error);
        CHECK(!store.load(loaded));
        CHECK(read_bytes(cfgPath) == corrupt);
        CHECK(!fs::exists(cfgPath.wstring() + L".bak-pre-schema4"));

        RoundlyConfigSnapshot valid = make_default_config();
        valid.revision = 12;
        std::string validJson = serialize_config_to_json(valid);
        const std::string protoMarker = "\"protocolVersion\": 1";
        const size_t protoPos = validJson.find(protoMarker);
        CHECK(protoPos != std::string::npos);
        std::string foreignJson = validJson;
        foreignJson.replace(protoPos, protoMarker.size(), "\"protocolVersion\": 99");
        write_bytes(cfgPath, foreignJson);
        CHECK(store.load_status(loaded) == ConfigLoadStatus::Error);
        CHECK(read_bytes(cfgPath) == foreignJson);

        // Missing file stays Missing and does not create anything.
        const fs::path missingPath = dir.path / L"nested_missing" / L"config.json";
        ConfigStore missingStore(missingPath.wstring());
        CHECK(missingStore.load_status(loaded) == ConfigLoadStatus::Missing);
        CHECK(!fs::exists(missingPath));

        // K01: v3->v4 backup failure (permanent and transient) leaves original intact; retry migrates.
        RoundlyConfigSnapshot v3Disk = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 50u);
        v3Disk.baseMaterial = detail::make_v3_liquid_glass_material(50u);
        v3Disk.activePresetIndex = 0x03003200u;
        const std::string origRaw = serialize_config_to_json(v3Disk);
        write_bytes(cfgPath, origRaw);
        const fs::path bakPath = cfgPath.wstring() + L".bak-pre-schema4";
        fs::create_directories(bakPath); // forces backup write failure
        CHECK(store.load_status(loaded) == ConfigLoadStatus::Error);
        CHECK(read_bytes(cfgPath) == origRaw);
        CHECK(store.load_status(loaded) == ConfigLoadStatus::Error);
        CHECK(read_bytes(cfgPath) == origRaw);
        // Transient: remove obstruction; next load succeeds with exact backup.
        fs::remove(bakPath);
        CHECK(store.load_status(loaded) == ConfigLoadStatus::Migrated);
        CHECK(preset_schema(loaded.activePresetIndex) == kPresetSchemaV4);
        CHECK(read_bytes(bakPath) == origRaw);
        CHECK(read_bytes(cfgPath) != origRaw);
    }

    // K05: partial states arrays (0, 1, 6, 7) are filled identically with canonical defaults.
    {
        RoundlyConfigSnapshot def = make_default_config();
        def.revision = 7;
        const std::string fullJson = serialize_config_to_json(def);
        const std::string arrKey = "\"states\": [";
        const size_t keyPos = fullJson.find(arrKey);
        CHECK(keyPos != std::string::npos);
        const size_t arrOpen = fullJson.find('[', keyPos);
        const size_t arrClose = fullJson.find(']', arrOpen);
        CHECK(arrOpen != std::string::npos && arrClose != std::string::npos);

        std::vector<std::string> objs;
        size_t p = arrOpen + 1;
        while (p < arrClose) {
            while (p < arrClose && (fullJson[p] == ' ' || fullJson[p] == '\n' || fullJson[p] == '\r' || fullJson[p] == '\t' || fullJson[p] == ',')) ++p;
            if (p >= arrClose || fullJson[p] != '{') break;
            const size_t start = p;
            int depth = 0;
            for (; p < arrClose; ++p) {
                if (fullJson[p] == '{') ++depth;
                else if (fullJson[p] == '}') {
                    --depth;
                    if (depth == 0) { ++p; break; }
                }
            }
            objs.push_back(fullJson.substr(start, p - start));
        }
        CHECK(objs.size() == 7u);

        for (size_t count : { size_t(0), size_t(1), size_t(6), size_t(7) }) {
            std::string replacement = "[\n";
            for (size_t i = 0; i < count; ++i) {
                replacement += "    " + objs[i] + (i + 1 < count ? ",\n" : "\n");
            }
            replacement += "  ]";
            std::string json = fullJson.substr(0, arrOpen) + replacement + fullJson.substr(arrClose + 1);
            RoundlyConfigSnapshot parsed{};
            CHECK(deserialize_config_from_json(json, parsed));
            CHECK(detail::config_exact_eq(parsed, def));
            const auto defaults = make_default_states(def.baseMaterial, def.baseLayout);
            for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
                CHECK(parsed.states[i].enabled == defaults[i].enabled);
                CHECK(materials_equal(parsed.states[i].material, defaults[i].material));
                CHECK(layouts_equal(parsed.states[i].layout, defaults[i].layout));
            }
        }
    }

    // K06: strict parsing/validation rejects missing fields, extremes, NaN, unknown enums without changing file/revision.
    {
        ScopedTempDir dir(L"fix1_k06");
        const fs::path cfgPath = dir.path / L"config.json";
        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot def = make_default_config();
        CHECK(store.save(def));
        const std::string baseline = read_bytes(cfgPath);

        // Missing field in JSON
        std::string missingField = serialize_config_to_json(def);
        const size_t aeroKeyPos = missingField.find("\"aeroReflections\"");
        CHECK(aeroKeyPos != std::string::npos);
        const size_t aeroLineStart = missingField.rfind('\n', aeroKeyPos) + 1;
        const size_t aeroLineEnd = missingField.find('\n', aeroKeyPos);
        CHECK(aeroLineEnd != std::string::npos);
        missingField.erase(aeroLineStart, aeroLineEnd - aeroLineStart + 1);
        RoundlyConfigSnapshot parsed{};
        CHECK(!deserialize_config_from_json(missingField, parsed));

        // Huge/out-of-range number in JSON
        std::string hugeJson = serialize_config_to_json(def);
        const std::string revMarker = "\"revision\": 1";
        const size_t revPos = hugeJson.find(revMarker);
        CHECK(revPos != std::string::npos);
        hugeJson.replace(revPos, revMarker.size(), "\"revision\": 1e30");
        CHECK(!deserialize_config_from_json(hugeJson, parsed));

        // Unknown enum / NaN / extreme finite values rejected by validator and save leaves file intact.
        RoundlyConfigSnapshot bad = def;
        bad.baseLayout.mode = 99u;
        const char* reason = nullptr;
        CHECK(!validate_config_snapshot(bad, &reason));
        CHECK(!store.save(bad));
        CHECK(read_bytes(cfgPath) == baseline);

        bad = def;
        bad.baseMaterial.blur = std::numeric_limits<float>::quiet_NaN();
        CHECK(!validate_config_snapshot(bad));
        CHECK(!store.save(bad));
        CHECK(read_bytes(cfgPath) == baseline);

        bad = def;
        bad.baseMaterial.refraction = 1.0e6f;
        CHECK(!validate_config_snapshot(bad));
        CHECK(!store.save(bad));
        CHECK(read_bytes(cfgPath) == baseline);

        bad = def;
        bad.states[static_cast<size_t>(DynamicStateId::StartOpen)].enabled = 2u;
        CHECK(!validate_config_snapshot(bad));
    }

    // K08: tray/base changes inherit per-parameter (Max tier, Battery thickness/Fitts preserved; inherited fields follow base).
    {
        RoundlyConfigSnapshot cfg = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 35u);
        const size_t maxIdx = static_cast<size_t>(DynamicStateId::MaximizedWindow);
        const size_t batIdx = static_cast<size_t>(DynamicStateId::BatterySaver);

        // User customizations in state rules.
        cfg.states[maxIdx].material.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
        cfg.states[maxIdx].layout.fittsEdgeExtend = 0u;
        cfg.states[batIdx].layout.customThicknessPx = 61.0f;
        cfg.states[batIdx].layout.clickThroughBetweenIcons = 1u;

        apply_material_selection(cfg, MaterialId::Mica, 0u);
        CHECK(cfg.states[maxIdx].material.material == static_cast<uint32_t>(MaterialKind::MicaEmulated));
        CHECK(cfg.states[maxIdx].material.preferredTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
        CHECK(cfg.states[maxIdx].layout.fittsEdgeExtend == 0u);

        apply_layout_selection(cfg, LayoutMode::Docked);
        CHECK(cfg.baseLayout.mode == static_cast<uint32_t>(LayoutMode::Docked));
        CHECK(cfg.states[maxIdx].layout.mode == static_cast<uint32_t>(LayoutMode::Docked));
        CHECK(cfg.states[maxIdx].layout.fittsEdgeExtend == 0u);
        CHECK(approx_eq(cfg.states[batIdx].layout.customThicknessPx, 61.0f));
        CHECK(cfg.states[batIdx].layout.clickThroughBetweenIcons == 1u);
        CHECK(cfg.states[batIdx].layout.mode == static_cast<uint32_t>(LayoutMode::Docked));
        CHECK(cfg.states[batIdx].material.material == static_cast<uint32_t>(MaterialKind::Clear));
    }
}

void test_fix2_ipc_contract() {
    std::printf("[TEST] fix2 ipc contract (timeouts, validation, roles, queue, topology)...\n");

    // I03: bounded fixed-field converter and validation.
    {
        char full[4] = { 'A', 'B', 'C', 'D' };
        CHECK(ipc_fixed_string(full) == "ABCD");
        CHECK(!ipc_fixed_string_terminated(full));
        char early[6] = { 'A', 'B', '\0', 'C', 'D', '\0' };
        CHECK(ipc_fixed_string(early) == "AB");
        CHECK(ipc_fixed_string_terminated(early));
        char empty[4] = { 0, 0, 0, 0 };
        CHECK(ipc_fixed_string(empty).empty());
        CHECK(ipc_fixed_string_terminated(empty));

        RoundlySelectorProfile prof{};
        prof.protocolVersion = kProtocolVersion;
        prof.flags = kProfileFlagAllowStyleOnHealthy;
        prof.maxDiagConnection = 64u;
        prof.ruleCount = 1u;
        strncpy_s(prof.profileId, sizeof(prof.profileId), "win11-builtin", _TRUNCATE);
        strncpy_s(prof.displayName, sizeof(prof.displayName), "Builtin", _TRUNCATE);
        prof.rules[0].role = static_cast<uint32_t>(TaskbarNodeRole::TaskbarFrame);
        prof.rules[0].flags = kSelectorRuleFlagTypeOrName;
        strncpy_s(prof.rules[0].typePattern, sizeof(prof.rules[0].typePattern), "Taskbar.TaskbarFrame", _TRUNCATE);
        CHECK(is_valid_selector_profile_payload(prof));

        RoundlySelectorProfile bad = prof;
        std::memset(bad.profileId, 'X', sizeof(bad.profileId));
        CHECK(!is_valid_selector_profile_payload(bad));
        bad = prof;
        std::memset(bad.rules[0].typePattern, 'Y', sizeof(bad.rules[0].typePattern));
        CHECK(!is_valid_selector_profile_payload(bad));

        RoundlyRoleHealthPayload rh{};
        rh.protocolVersion = kProtocolVersion;
        strncpy_s(rh.profileId, sizeof(rh.profileId), "win11-builtin", _TRUNCATE);
        CHECK(is_valid_role_health_payload(rh));
        std::memset(rh.profileId, 'Z', sizeof(rh.profileId));
        CHECK(!is_valid_role_health_payload(rh));
    }

    // I07/I14: appearance payload validation parity cases.
    {
        auto makeValid = []() {
            RoundlyMonitorAppearancePayload ap{};
            ap.version = kAppearancePayloadVersion;
            ap.sizeBytes = sizeof(RoundlyMonitorAppearancePayload);
            ap.daemonEpoch = 1000u;
            ap.serial = 1u;
            ap.configRevision = 1u;
            ap.activeState = 0u;
            ap.effectiveTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
            ap.flags = kAppearanceAdaptive;
            ap.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
            ap.phase = static_cast<uint32_t>(AppearancePhase::ApplyTap);
            ap.analysis.version = kAppearancePayloadVersion;
            ap.analysis.sizeBytes = sizeof(RoundlyWallpaperAnalysisPayload);
            ap.analysis.monitorKey = 1001u;
            ap.analysis.flags = kAnalysisValid | kAnalysisHasLuma;
            ap.analysis.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
            ap.analysis.edge = static_cast<uint32_t>(TaskbarEdge::Left);
            ap.analysis.confidence = 0.8f;
            ap.analysis.stripLumaP10 = 0.1f;
            ap.analysis.stripLumaP50 = 0.2f;
            ap.analysis.stripLumaP90 = 0.4f;
            ap.material = make_material(MaterialId::Mica);
            ap.tintR = 0.13f;
            ap.tintG = 0.14f;
            ap.tintB = 0.16f;
            ap.tintOpacity = 0.80f;
            ap.luminosityOpacity = 1.0f;
            ap.noiseOpacity = 0.0f;
            ap.strokeR = 1.0f;
            ap.strokeG = 1.0f;
            ap.strokeB = 1.0f;
            ap.strokeOpacity = 0.08f;
            ap.minBackgroundY = 0.0f;
            ap.maxBackgroundY = 0.183f;
            return ap;
        };
        const RoundlyMonitorAppearancePayload valid = makeValid();
        CHECK(is_valid_monitor_appearance_payload(valid));
        RoundlyMonitorAppearancePayload bad = valid;
        bad.analysis.dominantL = std::numeric_limits<float>::quiet_NaN();
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.analysis.edge = 4u;
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.analysis.flags |= (1u << 20);
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.flags |= (1u << 20);
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.activeState = 7u;
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.effectiveTier = 5u;
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.fallbackReason = 14u;
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.phase = 3u;
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.material.blur = std::numeric_limits<float>::quiet_NaN();
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.tintR = 1.5f;
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.minBackgroundY = 0.5f; bad.maxBackgroundY = 0.2f;
        CHECK(!is_valid_monitor_appearance_payload(bad));
        bad = valid; bad.analysis.stripLumaP10 = 0.5f; bad.analysis.stripLumaP50 = 0.2f;
        CHECK(!is_valid_monitor_appearance_payload(bad));
    }

    // I07: layout geometry validation.
    {
        RoundlyLayoutFrame f{};
        f.protocolVersion = kProtocolVersion;
        f.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        f.dpi = 96u;
        f.widthPx = 1200u;
        f.heightPx = 48u;
        f.shapeCount = 1u;
        f.shapes[0] = { 10.0f, 5.0f, 100.0f, 38.0f, 10.0f, 3.8f, 1u, 1u };
        CHECK(is_valid_layout_frame_geometry(f));
        RoundlyLayoutFrame bad = f; bad.edge = 4u;
        CHECK(!is_valid_layout_frame_geometry(bad));
        bad = f; bad.dpi = 0u;
        CHECK(!is_valid_layout_frame_geometry(bad));
        bad = f; bad.dpi = 1000u;
        CHECK(!is_valid_layout_frame_geometry(bad));
        bad = f; bad.widthPx = 0u;
        CHECK(!is_valid_layout_frame_geometry(bad));
        bad = f; bad.widthPx = 20000u;
        CHECK(!is_valid_layout_frame_geometry(bad));
        bad = f; bad.shapeCount = 65u;
        CHECK(!is_valid_layout_frame_geometry(bad));
        bad = f; bad.shapes[0].x = std::numeric_limits<float>::quiet_NaN();
        CHECK(!is_valid_layout_frame_geometry(bad));
        bad = f; bad.shapes[0].w = -1.0f;
        CHECK(!is_valid_layout_frame_geometry(bad));
    }

    // I04: role matrix.
    {
        CHECK(ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::SetConfig));
        CHECK(ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::GetStatus));
        CHECK(ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::GetMonitorAppearance));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::LayoutUpdate));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::TransferSurfaceHandle));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::RoleHealth));
        CHECK(ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::LayoutUpdate));
        CHECK(ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::TapHeartbeat));
        CHECK(ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::SetMonitorAppearance));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::SetConfig));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::TransferSurfaceHandle));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::GetMonitorAppearance));
        CHECK(ipc_role_allowed_for_message(IpcPeerRole::Render, RoundlyIpcMsgType::WallpaperAnalysisChanged));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Render, RoundlyIpcMsgType::SetConfig));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Render, RoundlyIpcMsgType::LayoutUpdate));
        CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Unknown, RoundlyIpcMsgType::Ping));
    }

    // I01/I05: overall client deadline against silent peer + expected server identity rejection.
    {
        wchar_t pipeBuf[128]{};
        swprintf_s(pipeBuf, L"\\\\.\\pipe\\RoundlyFix2SilentPeer_%lu_%llu",
            GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
        const std::wstring silentPipe = pipeBuf;
        HANDLE readyEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE stopEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread peer([&]() {
            HANDLE p = CreateNamedPipeW(
                silentPipe.c_str(),
                PIPE_ACCESS_DUPLEX,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1, 4096, 4096, 0, nullptr);
            if (p != INVALID_HANDLE_VALUE) {
                SetEvent(readyEvt);
                ConnectNamedPipe(p, nullptr);
                WaitForSingleObject(stopEvt, 5000);
                CloseHandle(p);
            }
        });
        WaitForSingleObject(readyEvt, 2000);
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        const ULONGLONG t0 = GetTickCount64();
        CHECK(!ipc_client_request(silentPipe, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 200));
        const ULONGLONG dt = GetTickCount64() - t0;
        CHECK(dt < 1500);
        CHECK(!ipc_client_request(silentPipe, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 200, IpcExpectedServer::Render));
        SetEvent(stopEvt);
        if (peer.joinable()) peer.join();
        CloseHandle(readyEvt);
        CloseHandle(stopEvt);
    }

    // I04/I02: daemon server rejects unauthorized role without state change and stops with idle client.
    {
        wchar_t pipeBuf[128]{};
        swprintf_s(pipeBuf, L"\\\\.\\pipe\\RoundlyFix2Auth_%lu_%llu",
            GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
        const std::wstring authPipe = pipeBuf;
        bool setConfigCalled = false;
        DaemonIpcHandlers handlers{};
        handlers.authorizeClient = [](DWORD, uint32_t msgType) {
            return msgType == static_cast<uint32_t>(RoundlyIpcMsgType::Ping);
        };
        handlers.onSetConfig = [&](const RoundlyConfigSnapshot&) {
            setConfigCalled = true;
            return true;
        };
        DaemonIpcServer server;
        CHECK(server.start(authPipe, std::move(handlers)));
        RoundlyConfigSnapshot cfg = make_default_config();
        RoundlyIpcHeader hdr{};
        std::vector<uint8_t> payload;
        CHECK(ipc_client_request(authPipe, RoundlyIpcMsgType::SetConfig, &cfg, sizeof(cfg), hdr, payload, 1000));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
        CHECK(!setConfigCalled);
        CHECK(ipc_client_request(authPipe, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 1000));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

        // I02: slow reader must not block the server indefinitely (bounded flush) or a following client.
        HANDLE slowReader = CreateFileW(authPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(slowReader != INVALID_HANDLE_VALUE);
        if (slowReader != INVALID_HANDLE_VALUE) {
            RoundlyIpcHeader pingHdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(RoundlyIpcMsgType::Ping), 0u };
            CHECK(ipc_write_exact(slowReader, &pingHdr, sizeof(pingHdr)));
            Sleep(700);
            const ULONGLONG t1 = GetTickCount64();
            CHECK(ipc_client_request(authPipe, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 1500));
            CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(GetTickCount64() - t1 < 1500);
            CloseHandle(slowReader);
        }

        HANDLE idleClient = CreateFileW(authPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(idleClient != INVALID_HANDLE_VALUE);
        Sleep(50);
        const ULONGLONG stopStart = GetTickCount64();
        server.stop();
        const ULONGLONG stopDt = GetTickCount64() - stopStart;
        CHECK(stopDt < 2500);
        if (idleClient != INVALID_HANDLE_VALUE) CloseHandle(idleClient);
    }

    // I08: dispatch queue coalescing and control-command protection.
    {
        DaemonDispatchQueue q;
        DispatchItem cfgItem{};
        cfgItem.kind = DispatchKind::PushConfig;
        cfgItem.config.revision = 1u;
        q.enqueue(cfgItem);
        cfgItem.config.revision = 2u;
        q.enqueue(cfgItem);
        CHECK(q.size() == 1);
        DispatchItem layoutA{};
        layoutA.kind = DispatchKind::ForwardLayout;
        layoutA.layout.monitorIndex = 1001u;
        layoutA.layout.shapeCount = 1u;
        q.enqueue(layoutA);
        DispatchItem layoutB = layoutA;
        layoutB.layout.shapeCount = 7u;
        q.enqueue(layoutB);
        CHECK(q.size() == 2);
        DispatchItem popped{};
        CHECK(q.pop_front(popped) && popped.kind == DispatchKind::PushConfig && popped.config.revision == 2u);
        CHECK(q.pop_front(popped) && popped.kind == DispatchKind::ForwardLayout && popped.layout.shapeCount == 7u);

        q.clear();
        for (uint32_t i = 0; i < 64u; ++i) {
            DispatchItem l{};
            l.kind = DispatchKind::ForwardLayout;
            l.layout.monitorIndex = 1000u + i;
            q.enqueue(l);
        }
        CHECK(q.size() == 64u);
        DispatchItem reset{};
        reset.kind = DispatchKind::ResetAll;
        q.enqueue(reset);
        CHECK(q.size() == 64u);
        CHECK(q.contains(DispatchKind::ResetAll, 0u));
        CHECK(!q.contains(DispatchKind::ForwardLayout, 1000u));

        DaemonDispatchQueue controls;
        for (uint32_t i = 0; i < 64u; ++i) {
            DispatchItem c{};
            c.kind = DispatchKind::ResetAll;
            controls.enqueue(c);
        }
        DispatchItem replaceable{};
        replaceable.kind = DispatchKind::ForwardLayout;
        replaceable.layout.monitorIndex = 5u;
        controls.enqueue(replaceable);
        CHECK(controls.size() == 64u);
        CHECK(!controls.contains(DispatchKind::ForwardLayout, 5u));
        CHECK(controls.contains(DispatchKind::ResetAll, 0u));
    }

    // I06: active topology check, quota and generation prune.
    {
        const uint32_t primary = query_primary_monitor_key();
        CHECK(primary != 0u);
        if (primary != 0u) {
            CHECK(is_active_monitor_key(primary));
        }
        CHECK(!is_active_monitor_key(0xDEAD0001u));

        auto makeAnalysis = [](uint32_t key) {
            RoundlyWallpaperAnalysisPayload p{};
            p.version = kAppearancePayloadVersion;
            p.sizeBytes = sizeof(RoundlyWallpaperAnalysisPayload);
            p.monitorKey = key;
            p.flags = kAnalysisValid | kAnalysisHasStrip;
            p.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
            p.workerEpoch = 1u;
            p.generation = 1u;
            p.confidence = 0.9f;
            p.stripLumaP10 = 0.1f;
            p.stripLumaP50 = 0.2f;
            p.stripLumaP90 = 0.3f;
            return p;
        };

        MonitorAppearanceCoordinator coord(123u);
        coord.set_known_monitor_keys({ 1001u, 1002u });
        CHECK(!coord.note_layout_frame(1003u, 1920u, 48u));
        CHECK(coord.entry_count() == 0u);
        coord.note_layout_frame(1001u, 1920u, 48u);
        CHECK(coord.entry_count() == 1u);
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(1001u), true));
        CHECK(!coord.record_wallpaper_analysis(makeAnalysis(1003u), false));
        CHECK(coord.entry_count() == 1u);

        std::vector<uint32_t> many;
        many.reserve(40u);
        for (uint32_t i = 0; i < 40u; ++i) many.push_back(2000u + i);
        coord.set_known_monitor_keys(many);
        CHECK(coord.entry_count() == 0u);
        for (uint32_t i = 0; i < 40u; ++i) {
            coord.note_layout_frame(2000u + i, 1920u, 48u);
        }
        CHECK(coord.entry_count() <= MonitorAppearanceCoordinator::kMaxMonitoredKeys);
        coord.set_known_monitor_keys({ 2000u });
        CHECK(coord.entry_count() <= 1u);
        coord.note_layout_frame(2000u, 1920u, 48u);
        coord.note_layout_frame(2001u, 1920u, 48u);
        CHECK(coord.entry_count() == 1u);
    }
}

void test_fix4_daemon_state() {
    std::printf("[TEST] FIX-4 daemon restart, watchdog, wildcard, reset and fullscreen state...\n");

    // D01: stale explorer exit message must not clear a newer watch/attach.
    {
        ExplorerWatchGate gate;
        const uint64_t gen1 = gate.begin_watch(100u);
        CHECK(gate.is_current(gen1, 100u));
        // TaskbarCreated + attach replaces watch with new explorer PID before old exit message is handled.
        const uint64_t gen2 = gate.begin_watch(200u);
        CHECK(!gate.is_current(gen1, 100u));
        CHECK(!gate.is_current(gen1, 200u));
        CHECK(!gate.is_current(gen2, 100u));
        CHECK(gate.is_current(gen2, 200u));
        CHECK(gate.watched_pid() == 200u);
        gate.clear_watch();
        CHECK(!gate.is_current(gen2, 200u));
        CHECK(explorer_pid_transition_requires_reattach(100u, 200u));
        CHECK(!explorer_pid_transition_requires_reattach(0u, 200u));
        CHECK(!explorer_pid_transition_requires_reattach(200u, 200u));
    }

    // D02: bounded render restart budget plus one delayed retry after the window.
    {
        RenderRestartBudget budget;
        CHECK(budget.record_restart(1000));
        CHECK(budget.record_restart(2000));
        CHECK(budget.record_restart(3000));
        CHECK(!budget.record_restart(11000)); // 4th exit within 60s rejected
        CHECK(budget.recent_count(11000) == 3);
        const auto delay = budget.next_retry_delay_ms(11000);
        CHECK(delay.has_value());
        if (delay.has_value()) {
            CHECK(*delay == 50000ull); // 1000 + 60000 - 11000
        }
        CHECK(!budget.can_restart(60999));
        CHECK(budget.can_restart(61000));
        CHECK(!budget.next_retry_delay_ms(61000).has_value());
        CHECK(budget.record_restart(61000));
        budget.reset();
        CHECK(budget.can_restart(62000));
    }

    // D03: watchdog confirms disk state before leaving Safe Mode and checks marker deletion.
    {
        ScopedTempDir dir(L"wd_fix4_disk_fail");
        Watchdog wd(dir.path.wstring());
        CHECK(!wd.initialize(1000));
        CHECK(wd.mark_injection_started(4242u, 1001));
        CHECK(wd.has_injection_marker());
        const std::wstring markerPath = wd.marker_path();
        CHECK(SetFileAttributesW(markerPath.c_str(), FILE_ATTRIBUTE_READONLY) != 0);
        CHECK(!wd.clear_injection_marker());
        CHECK(wd.has_injection_marker());
        CHECK(SetFileAttributesW(markerPath.c_str(), FILE_ATTRIBUTE_NORMAL) != 0);
        CHECK(wd.clear_injection_marker());
        CHECK(!wd.has_injection_marker());

        CHECK(!wd.record_crash(1010));
        CHECK(wd.record_crash(1020));
        CHECK(wd.is_safe_mode());
        const std::wstring flagPath = wd.safe_mode_flag_path();
        CHECK(SetFileAttributesW(flagPath.c_str(), FILE_ATTRIBUTE_READONLY) != 0);
        CHECK(!wd.reset_safe_mode());
        CHECK(wd.is_safe_mode());
        CHECK(SetFileAttributesW(flagPath.c_str(), FILE_ATTRIBUTE_NORMAL) != 0);
        CHECK(wd.reset_safe_mode());
        CHECK(!wd.is_safe_mode());

        // Flag write failure keeps Safe Mode active in memory (conservative uncertainty).
        ScopedTempDir dir2(L"wd_fix4_write_fail");
        Watchdog wd2(dir2.path.wstring());
        CHECK(!wd2.initialize(2000));
        std::error_code ec;
        fs::create_directories(wd2.safe_mode_flag_path(), ec);
        CHECK(fs::exists(wd2.safe_mode_flag_path()));
        CHECK(!wd2.record_crash(2010));
        CHECK(wd2.record_crash(2020));
        CHECK(wd2.is_safe_mode());
        CHECK(!wd2.reset_safe_mode()); // occupied flag path must not report success
        CHECK(wd2.is_safe_mode());
        fs::remove(wd2.safe_mode_flag_path(), ec);
        CHECK(wd2.reset_safe_mode());

        // Marker creation failure is reported to the caller.
        ScopedTempDir dir3(L"wd_fix4_marker_fail");
        Watchdog wd3(dir3.path.wstring());
        CHECK(!wd3.initialize(3000));
        fs::create_directories(wd3.marker_path(), ec);
        CHECK(!wd3.mark_injection_started(4243u, 3001));
        fs::remove(wd3.marker_path(), ec);
        CHECK(wd3.mark_injection_started(4243u, 3002));
    }

    // D04: wildcard analysis event expands into all known monitors; response keys are validated.
    {
        auto makeAnalysis = [](uint32_t key, uint64_t gen) {
            RoundlyWallpaperAnalysisPayload p{};
            p.version = kAppearancePayloadVersion;
            p.sizeBytes = sizeof(RoundlyWallpaperAnalysisPayload);
            p.monitorKey = key;
            p.flags = kAnalysisValid | kAnalysisHasStrip;
            p.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
            p.workerEpoch = 1u;
            p.generation = gen;
            p.confidence = 0.9f;
            p.stripLumaP10 = 0.1f;
            p.stripLumaP50 = 0.2f;
            p.stripLumaP90 = 0.3f;
            return p;
        };
        MonitorAppearanceCoordinator coord(55u);
        coord.set_known_monitor_keys({ 1001u, 1002u });
        coord.note_layout_frame(1001u, 1920u, 48u);
        coord.note_layout_frame(1002u, 2560u, 48u);
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(1001u, 1u), true));
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(1002u, 1u), false));
        coord.mark_analysis_dirty(0u, 5u);
        const auto targets = coord.analysis_sync_targets(0u);
        CHECK(targets.size() == 2u);
        CHECK(coord.needs_analysis_sync(1001u));
        CHECK(coord.needs_analysis_sync(1002u));
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(1001u, 4u), true));
        CHECK(coord.needs_analysis_sync(1001u));
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(1001u, 5u), true));
        CHECK(!coord.needs_analysis_sync(1001u));
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(1002u, 5u), false));
        CHECK(!coord.needs_analysis_sync(1002u));
        CHECK(analysis_response_matches_request(1001u, 1001u));
        CHECK(!analysis_response_matches_request(1001u, 1002u));
        CHECK(analysis_response_matches_request(0u, 1002u));
        CHECK(!analysis_response_matches_request(1001u, 0u));
        CHECK(analysis_response_is_primary(1001u, 0u, 0u, 1001u));
        CHECK(!analysis_response_is_primary(1002u, 0u, 0u, 1001u));
        CHECK(analysis_response_is_primary(1002u, 1002u, 1002u, 1001u));
    }

    // D05: reset command is idempotent, keeps emergency priority, and disables effective config.
    {
        DaemonDispatchQueue q;
        DispatchItem reset{};
        reset.kind = DispatchKind::ResetAll;
        reset.config = make_default_config();
        reset.config.enabled = 0u;
        q.push_front(reset);
        q.clear();
        q.push_front(reset); // repeated Reset replaces previous pending reset
        CHECK(q.size() == 1u);
        for (uint32_t i = 0; i < 80u; ++i) {
            DispatchItem layout{};
            layout.kind = DispatchKind::ForwardLayout;
            layout.layout.monitorIndex = 2000u + i;
            q.enqueue(layout);
        }
        CHECK(q.size() == DaemonDispatchQueue::kMaxItems);
        CHECK(q.contains(DispatchKind::ResetAll, 0u));
        DispatchItem first{};
        CHECK(q.pop_front(first));
        CHECK(first.kind == DispatchKind::ResetAll);
        CHECK(first.config.enabled == 0u);

        RoundlyConfigSnapshot disabled = make_default_config();
        disabled.enabled = 0u;
        StateSignals signals{};
        signals.fullscreenApp = true;
        const EffectiveConfig eff = resolve_effective_config(disabled, signals);
        CHECK(!eff.enabled);
        MonitorAppearanceCoordinator coord(77u);
        coord.set_known_monitor_keys({ 1001u });
        coord.note_layout_frame(1001u, 1920u, 48u);
        coord.mark_surface_transferred(1001u, true);
        coord.reset_all(true);
        CHECK(coord.entry_count() == 0u);
        CHECK(!coord.session_mica_brush_unavailable());
    }

    // D07: missing PID in named fields is rejected for precise attribution; page scanner continues.
    {
        const std::wstring noPidXml =
            L"<Event><System><EventID>1000</EventID></System><EventData>"
            L"<Data Name='AppName'>explorer.exe</Data>"
            L"<Data Name='ModuleName'>RoundlyTAP.dll</Data>"
            L"</EventData></Event>";
        std::string mod;
        CHECK(!parse_explorer_crash_event_xml(noPidXml, 8340u, mod));
        CHECK(parse_explorer_crash_event_xml(noPidXml, 0u, mod)); // without expected PID still parses
        const std::wstring otherPidXml =
            L"<Event><System><EventID>1000</EventID></System><EventData>"
            L"<Data Name='AppName'>explorer.exe</Data>"
            L"<Data Name='ModuleName'>RoundlyTAP.dll</Data>"
            L"<Data Name='ProcessId'>9999</Data>"
            L"</EventData></Event>";
        CHECK(!parse_explorer_crash_event_xml(otherPidXml, 8340u, mod));

        const int64_t nowUnix = current_unix_seconds();
        auto makeCrashXml = [](int64_t unixSec, const wchar_t* module, const wchar_t* pid) {
            SYSTEMTIME st{};
            ULARGE_INTEGER ui{};
            ui.QuadPart = (static_cast<uint64_t>(unixSec) + 11644473600ULL) * 10000000ULL;
            FILETIME ft{ ui.LowPart, ui.HighPart };
            FileTimeToSystemTime(&ft, &st);
            wchar_t timeBuf[48]{};
            swprintf_s(timeBuf, L"%04u-%02u-%02uT%02u:%02u:%02u.0000000Z",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
            std::wstring xml =
                L"<Event><System><EventID>1000</EventID><TimeCreated SystemTime='" + std::wstring(timeBuf) +
                L"'/></System><EventData>"
                L"<Data Name='AppName'>explorer.exe</Data>"
                L"<Data Name='ModuleName'>" + std::wstring(module) + L"</Data>"
                L"<Data Name='ProcessId'>" + std::wstring(pid) +
                L"</Data></EventData></Event>";
            return xml;
        };
        CrashEventXmlScanner scanner(8340u, nowUnix, 120);
        EventLogCrashCheck result{};
        // Page 1: unrelated explorer crash; page 2: RoundlyTAP crash after the first page boundary.
        CHECK(scanner.process(makeCrashXml(nowUnix - 30, L"ShellExt.dll", L"8340"), result));
        CHECK(result.foundExplorerCrash);
        CHECK(!result.roundlyTapFaulted);
        CHECK(!scanner.process(makeCrashXml(nowUnix - 10, L"RoundlyTAP.dll", L"8340"), result));
        CHECK(result.roundlyTapFaulted);
        CHECK(result.faultingModule == "RoundlyTAP.dll");

        CrashEventXmlScanner expiredScanner(8340u, nowUnix, 120);
        EventLogCrashCheck expiredResult{};
        CHECK(!expiredScanner.process(makeCrashXml(nowUnix - 500, L"RoundlyTAP.dll", L"8340"), expiredResult));
        CHECK(!expiredResult.foundExplorerCrash);
        CHECK(!expiredResult.roundlyTapFaulted);
    }

    // D09: verified existing render peer is monitored without ownership; foreign peer is not adopted.
    {
        RenderPeerFacts none{};
        CHECK(decide_render_peer_action(none) == RenderPeerAction::SpawnOwned);
        RenderPeerFacts verified{};
        verified.pingOk = true;
        verified.verifiedSameUserSession = true;
        verified.verifiedImageName = true;
        CHECK(decide_render_peer_action(verified) == RenderPeerAction::AdoptMonitorOnly);
        RenderPeerFacts foreign = verified;
        foreign.verifiedImageName = false;
        CHECK(decide_render_peer_action(foreign) == RenderPeerAction::None);
        RenderPeerFacts owned = verified;
        owned.alreadyOwned = true;
        CHECK(decide_render_peer_action(owned) == RenderPeerAction::None);
    }

    // D11: fullscreen candidate filters cloaked/tool/service windows and keeps real borderless apps.
    {
        FullscreenWindowTraits borderlessGame{};
        borderlessGame.visible = true;
        borderlessGame.coversMonitor = true;
        borderlessGame.hasCaption = false;
        borderlessGame.hasBorder = false;
        CHECK(is_fullscreen_window_candidate(borderlessGame));

        FullscreenWindowTraits presentation = borderlessGame;
        presentation.hasCaption = true;
        presentation.hasBorder = true;
        CHECK(!is_fullscreen_window_candidate(presentation));

        FullscreenWindowTraits toolWindow = borderlessGame;
        toolWindow.toolWindow = true;
        CHECK(!is_fullscreen_window_candidate(toolWindow));

        FullscreenWindowTraits cloaked = borderlessGame;
        cloaked.cloaked = true;
        CHECK(!is_fullscreen_window_candidate(cloaked));

        FullscreenWindowTraits noActivate = borderlessGame;
        noActivate.noActivate = true;
        CHECK(!is_fullscreen_window_candidate(noActivate));

        FullscreenWindowTraits shellDesktop = borderlessGame;
        shellDesktop.shellDesktopClass = true;
        CHECK(!is_fullscreen_window_candidate(shellDesktop));

        FullscreenWindowTraits owned = borderlessGame;
        owned.hasOwnerWithoutAppWindow = true;
        CHECK(!is_fullscreen_window_candidate(owned));

        FullscreenWindowTraits notCovering = borderlessGame;
        notCovering.coversMonitor = false;
        CHECK(!is_fullscreen_window_candidate(notCovering));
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
    test_phase3_and_schema4_migration();
    test_wave2_monitor_routing_and_shell_theme();
    test_wave2_orthogonal_tray_menu();
    test_wave1a_analysis_retry_and_cancellation();
    test_wave3b0_surface_transfer_and_retry();
    test_wave3b1_dirty_refresh_and_prep_retry();
    test_fix1_config_safety();
    test_fix2_ipc_contract();
    test_fix4_daemon_state();

    std::printf("Roundly Daemon Tests: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
