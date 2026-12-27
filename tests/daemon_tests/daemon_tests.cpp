#include "config_store.h"
#include "ipc_server.h"
#include "profile_loader.h"
#include "resource.h"
#include "roundly_appearance.h"
#include "roundly_ipc.h"
#include "roundly_log.h"
#include "roundly_motion.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "state_engine.h"
#include "tray_icon.h"
#include "watchdog.h"
#include "motion_scheduler.h"
#include "../../src/tap/motion_adapter.h"

#include <Windows.h>
#include <aclapi.h>
#include <sddl.h>

#pragma comment(lib, "windowsapp.lib")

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
#include <atomic>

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
        CHECK(wd.initialize(1000));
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
        CHECK(wdAfterReset.initialize(1060));
        CHECK(!wdAfterReset.is_safe_mode());
    }

    // 2b. Two crashes separated by > 60 seconds -> Normal (NOT Safe Mode)
    {
        ScopedTempDir dir(L"wd_crash_slow");
        Watchdog wd(dir.path.wstring());
        CHECK(wd.initialize(2000));
        CHECK(!wd.is_safe_mode());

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
        CHECK(wd.initialize(3000));
        CHECK(!wd.is_safe_mode());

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
            CHECK(wd1.initialize(4000));
            CHECK(!wd1.is_safe_mode());
            CHECK(wd1.mark_injection_started(4100, 4001));
            // Simulate abrupt crash without clearing marker
        }
        {
            Watchdog wd2(dir.path.wstring());
            CHECK(wd2.initialize(4010)); // 1st crash recorded
            CHECK(!wd2.is_safe_mode());
            CHECK(wd2.recent_crash_count(4010) == 1);
            CHECK(wd2.mark_injection_started(4101, 4015));
        }
        {
            Watchdog wd3(dir.path.wstring());
            CHECK(wd3.initialize(4025)); // 2nd crash within 15s -> Safe Mode!
            CHECK(wd3.is_safe_mode());
        }
    }

    // 2e. Initialization failure keeps Safe Mode active conservatively (D03).
    {
        ScopedTempDir dir(L"wd_init_fail");
        const fs::path blockedStateDir = dir.path / L"state_is_a_file";
        {
            std::ofstream f(blockedStateDir, std::ios::binary);
            f << "not a directory";
        }
        Watchdog wd(blockedStateDir.wstring());
        CHECK(!wd.initialize(5000));
        CHECK(wd.is_safe_mode());

        // A clean directory still reports successful initialization and normal mode.
        Watchdog clean(dir.path.wstring());
        CHECK(clean.initialize(5001));
        CHECK(!clean.is_safe_mode());
    }

    // 2f. Conflict detector (pure module list, zero live explorer touch)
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

    // 2g. Versioned DLL staging & cleanup in isolated %TEMP%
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
    // R13 Wave 1B: use ThemeDefault for compact pref — ConfigStore::load runs migration
    // which normalizes compact bits (16..17) to ThemeDefault.
    const uint32_t customCode = encode_preset_schema4(
        MaterialId::LiquidGlass, kVariantCustom, CompactDockPref::ThemeDefault, true);
    RoundlyConfigSnapshot custom = make_material_config(
        MaterialId::LiquidGlass, LayoutMode::IndividualElements, kVariantCustom, CompactDockPref::ThemeDefault, true);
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
    RoundlyMotionPlanHeader lastMotionPlan{};
    bool gotMotionPlan = false;
    RoundlyMotionPointerPayload lastMotionPointer{};
    bool gotMotionPointer = false;
    RoundlySurfaceStatePayload lastSurfaceState{};
    bool gotSurfaceState = false;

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
    handlers.onMotionPlan = [&](const RoundlyMotionPlanHeader& header, const std::vector<RoundlyMotionPlanRecord>& records) {
        std::lock_guard<std::mutex> lock(mtx);
        lastMotionPlan = header;
        gotMotionPlan = !records.empty() && records[0].token == 11u;
        return gotMotionPlan;
    };
    handlers.onMotionPointer = [&](const RoundlyMotionPointerPayload& pointer) {
        std::lock_guard<std::mutex> lock(mtx);
        lastMotionPointer = pointer;
        gotMotionPointer = true;
        return true;
    };
    handlers.onSurfaceState = [&](const RoundlySurfaceStatePayload& state) {
        std::lock_guard<std::mutex> lock(mtx);
        lastSurfaceState = state;
        gotSurfaceState = true;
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

    // v1.2 motion IPC 25..28 round-trip and exact-length rejection
    {
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::MotionCaps, nullptr, 0, hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        CHECK(payload.size() == sizeof(RoundlyMotionCapsPayload));
        RoundlyMotionCapsPayload caps{};
        std::memcpy(&caps, payload.data(), sizeof(caps));
        CHECK(is_valid_motion_caps_payload(caps));
        CHECK((caps.flags & (kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface)) ==
              (kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface));

        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 77u;
        ph.startQpc = 1000u;
        RoundlyMotionPlanRecord rec{};
        rec.token = 11u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 20.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const std::vector<uint8_t> planBytes = motion_encode_plan(ph, &rec);
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::MotionPlan, planBytes.data(),
              static_cast<uint32_t>(planBytes.size()), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        {
            std::lock_guard<std::mutex> lock(mtx);
            CHECK(gotMotionPlan && lastMotionPlan.transitionId == 77u);
        }
        // Truncated/oversized plan must be rejected before handler.
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::MotionPlan, planBytes.data(),
              static_cast<uint32_t>(planBytes.size() - 1u), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

        RoundlyMotionPointerPayload ptr{};
        ptr.monitorKey = 1001u;
        ptr.epoch = 1u;
        ptr.generation = 1u;
        ptr.phase = static_cast<uint32_t>(MotionPointerPhase::Move);
        ptr.xPx = 12.0f;
        ptr.yPx = 24.0f;
        ptr.qpc = 55u;
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::MotionPointer, &ptr, sizeof(ptr), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        {
            std::lock_guard<std::mutex> lock(mtx);
            CHECK(gotMotionPointer && lastMotionPointer.qpc == 55u);
        }
        RoundlyMotionPointerPayload badPtr = ptr;
        badPtr.phase = static_cast<uint32_t>(MotionPointerPhase::None);
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::MotionPointer, &badPtr, sizeof(badPtr), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

        RoundlySurfaceStatePayload st{};
        st.monitorKey = 1001u;
        st.epoch = 1u;
        st.generation = 1u;
        st.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
        st.transitionId = 77u;
        CHECK(ipc_client_request(testPipe, RoundlyIpcMsgType::SurfaceState, &st, sizeof(st), hdr, payload));
        CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        {
            std::lock_guard<std::mutex> lock(mtx);
            CHECK(gotSurfaceState && lastSurfaceState.state == static_cast<uint32_t>(SurfaceStateKind::Ready));
        }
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
        CHECK(wd.initialize(10000));
        CHECK(!wd.is_safe_mode());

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
        IDS_MENU_ADAPTIVE_COLOR,
        IDS_MENU_MOTION_ACTIVE,
        IDS_MENU_MOTION_STATIC,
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
        IDS_TIP_SAFE_MODE,
        IDS_TIP_CONFLICT,
        IDS_TIP_PAUSED,
        IDS_TIP_ACTIVE,
        IDS_TIP_WAITING,
        IDS_TIP_TRY_MODE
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
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_MOTION_ACTIVE, enUs, L"") == L"Motion: Active");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_MOTION_ACTIVE, ruRu, L"") == L"\u0414\u0432\u0438\u0436\u0435\u043D\u0438\u0435: \u0430\u043A\u0442\u0438\u0432\u043D\u043E");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_MOTION_STATIC, enUs, L"") == L"Motion: Static");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_MENU_MOTION_STATIC, ruRu, L"") == L"\u0414\u0432\u0438\u0436\u0435\u043D\u0438\u0435: \u0441\u0442\u0430\u0442\u0438\u0447\u043D\u043E");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_TIP_TRY_MODE, enUs, L"") == L"Roundly - Try Mode (Preview)");
    CHECK(load_daemon_string_for_lang(hDaemonRes, IDS_TIP_TRY_MODE, ruRu, L"") == L"Roundly - \u041F\u0440\u043E\u0431\u043D\u044B\u0439 \u0440\u0435\u0436\u0438\u043C");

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

    // R13 Wave 1B: resolve_compact_dock_enabled is inert — always false across all schemas/modes/prefs.
    // Bits 16..17 still decode safely (Reserved->ThemeDefault) without error.
    CHECK(resolve_compact_dock_enabled(0x03000000u, LayoutMode::Islands) == false);
    CHECK(resolve_compact_dock_enabled(0x03000002u, LayoutMode::ChromebookPill) == false);
    CHECK(resolve_compact_dock_enabled(0x03000003u, LayoutMode::Islands) == false);
    CHECK(resolve_compact_dock_enabled(0x03000004u, LayoutMode::IndividualElements) == false);
    CHECK(resolve_compact_dock_enabled(0x03000005u, LayoutMode::Docked) == false);
    CHECK(resolve_compact_dock_enabled(0x03000006u, LayoutMode::ChromebookPill) == false);
    CHECK(resolve_compact_dock_enabled(with_compact_pref(0x03000000u, CompactDockPref::ExplicitOff), LayoutMode::Islands) == false);
    CHECK(resolve_compact_dock_enabled(with_compact_pref(0x03000002u, CompactDockPref::ExplicitOn), LayoutMode::ChromebookPill) == false);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema4(MaterialId::LiquidGlass, 35u, CompactDockPref::ThemeDefault, false), LayoutMode::Islands) == false);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ThemeDefault, false), LayoutMode::ChromebookPill) == false);
    CHECK(resolve_compact_dock_enabled(encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ExplicitOn, false), LayoutMode::ChromebookPill) == false);
    CHECK(resolve_compact_dock_enabled(0x00000000u, LayoutMode::Islands) == false);
    CHECK(resolve_compact_dock_enabled(0x05000000u, LayoutMode::Islands) == false);
    CHECK(default_compact_for_layout(LayoutMode::Islands) == false);
    CHECK(default_compact_for_layout(LayoutMode::Docked) == false);
    CHECK(default_compact_for_layout(LayoutMode::ChromebookPill) == false);
    CHECK(default_compact_for_layout(LayoutMode::IndividualElements) == false);
    // Bits 16..17 decode safely as inert: Reserved(3) -> ThemeDefault, all values decode without error.
    CHECK(decode_material_code(0x04030000u).compactPref == CompactDockPref::ThemeDefault); // Reserved 3 -> ThemeDefault
    CHECK(decode_material_code(0x04010000u).compactPref == CompactDockPref::ExplicitOff);  // bits still decode
    CHECK(decode_material_code(0x04020000u).compactPref == CompactDockPref::ExplicitOn);   // bits still decode
    CHECK(decode_material_code(0x05030000u).compactPref == CompactDockPref::ThemeDefault); // future schema Reserved -> ThemeDefault
    CHECK(decode_material_code(0x05020000u).isFutureSchema == true);                        // future schema preserved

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

    CHECK(d2.valid && d2.needsRenderPrep);
    CHECK(d2.needSurfaceTransfer);
    CHECK(d2.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
    CHECK(d2.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::None));

    // Live wallpaper with stale static sunset hue must NOT tint glass yellow (neutral chroma only)
    {
        RoundlyWallpaperAnalysisPayload liveWarm = makeAnalysis(
            1004u, kAnalysisValid | kAnalysisHasStrip | kAnalysisHasHue | kAnalysisLive,
            WallpaperColorSource::StaticWallpaper, 1u);
        liveWarm.dominantL = 0.72f;
        liveWarm.dominantA = 0.08f;
        liveWarm.dominantB = 0.14f; // strong yellow/orange sunset hue
        liveWarm.confidence = 1.0f;
        CHECK(coord.record_wallpaper_analysis(liveWarm, false));

        RoundlyConfigSnapshot adaptCfg = cfg;
        adaptCfg.activePresetIndex = with_adaptive_wallpaper_color(adaptCfg.activePresetIndex, true);
        StateSignals liveSigTest = sig;
        liveSigTest.liveWallpaperDetected = true;
        MonitorRoutingDecision dLiveWarm = coord.evaluate_monitor(1004u, adaptCfg, liveSigTest, true);
        CHECK(dLiveWarm.valid && dLiveWarm.needsRenderPrep);
        CHECK(dLiveWarm.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
        CHECK((dLiveWarm.payload.flags & kAppearanceTintApplied) == 0u);
        CHECK(std::fabs(dLiveWarm.payload.tintR - dLiveWarm.payload.tintG) < 0.01f);
        CHECK(std::fabs(dLiveWarm.payload.tintG - dLiveWarm.payload.tintB) < 0.01f);
    }

    // Layout size change resets surfaceTransferred
    coord.mark_surface_transferred(1001u, true);
    CHECK(!coord.evaluate_monitor(1001u, cfg, sig, true).needSurfaceTransfer);
    CHECK(coord.note_layout_frame(1001u, 2560u, 48u));
    CHECK(coord.evaluate_monitor(1001u, cfg, sig, true).needSurfaceTransfer);

    // No-static-mica analysis: valid payload without kAnalysisValid / kAnalysisHasMica
    CHECK(coord.record_wallpaper_analysis(
        makeAnalysis(1003u, kAnalysisHasStrip, WallpaperColorSource::NeutralFallback, 1u),
        false));

    // Auto Mica -> T2 baked microtexture (Win11 HostBackdropBrush renders flat black on the taskbar)
    apply_material_selection(cfg, MaterialId::Mica);
    MonitorRoutingDecision micaAuto = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(micaAuto.valid && micaAuto.needsRenderPrep);
    CHECK(micaAuto.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact));
    CHECK(micaAuto.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::None));
    CHECK((micaAuto.payload.flags & kAppearanceNativeMica) == 0u);

    // Auto Mica T1 fallbacks: no static image, live wallpaper, battery saver keep native brush candidate
    MonitorRoutingDecision micaNoTex = coord.evaluate_monitor(1003u, cfg, sig, true);
    CHECK(micaNoTex.valid && !micaNoTex.needsRenderPrep);
    CHECK(micaNoTex.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    CHECK(micaNoTex.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::NoStaticImage));
    CHECK((micaNoTex.payload.flags & kAppearanceNativeMica) != 0u);

    MonitorRoutingDecision micaLive = coord.evaluate_monitor(1002u, cfg, sig, true);
    CHECK(micaLive.valid && micaLive.needsRenderPrep);
    CHECK(micaLive.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
    CHECK(micaLive.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::None));
    CHECK((micaLive.payload.flags & kAppearanceNativeMica) == 0u);

    StateSignals batterySig = sig;
    batterySig.batterySaver = true;
    RoundlyConfigSnapshot cfgBattery = cfg;
    cfgBattery.states[static_cast<size_t>(DynamicStateId::BatterySaver)].enabled = 0u;
    MonitorRoutingDecision micaBattery = coord.evaluate_monitor(1001u, cfgBattery, batterySig, true);
    CHECK(micaBattery.valid && !micaBattery.needsRenderPrep);
    CHECK(micaBattery.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    CHECK(micaBattery.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::BatterySaver));
    CHECK((micaBattery.payload.flags & kAppearanceNativeMica) != 0u);

    // Explicit T1 preferredTier -> T1 native candidate; WallpaperBrushUnavailable reroutes ONCE to T2
    cfg.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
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

    // Restoring transparency re-routes explicit T1 Mica to T1 native candidate
    coord.on_theme_or_transparency_changed(transpOff, sig);
    MonitorRoutingDecision micaRestored = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(micaRestored.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    CHECK((micaRestored.payload.flags & kAppearanceNativeMica) != 0u);

    // HighContrast overrides to T0 system panel
    StateSignals hcSig = sig;
    hcSig.highContrast = true;
    MonitorRoutingDecision hcDec = coord.evaluate_monitor(1001u, cfg, hcSig, true);
    CHECK(hcDec.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T0_Static));
    CHECK(hcDec.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::HighContrast));
    CHECK((hcDec.payload.flags & kAppearanceHighContrast) != 0u);

    // Auto Acrylic & Blur bake via T2 (no black HostBackdropBrush); explicit T1 and saver/live stay T1
    apply_material_selection(cfg, MaterialId::Acrylic);
    MonitorRoutingDecision acrylicAuto = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(acrylicAuto.valid && acrylicAuto.needsRenderPrep);
    CHECK(acrylicAuto.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact));
    RoundlyConfigSnapshot cfgAcrylicBattery = cfg;
    cfgAcrylicBattery.states[static_cast<size_t>(DynamicStateId::BatterySaver)].enabled = 0u;
    MonitorRoutingDecision acrylicSaver = coord.evaluate_monitor(1001u, cfgAcrylicBattery, batterySig, true);
    CHECK(acrylicSaver.valid && !acrylicSaver.needsRenderPrep);
    CHECK(acrylicSaver.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    CHECK(acrylicSaver.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::BatterySaver));
    cfg.baseMaterial.preferredTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
    MonitorRoutingDecision acrylicExplicitT1 = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(acrylicExplicitT1.valid && !acrylicExplicitT1.needsRenderPrep);
    CHECK(acrylicExplicitT1.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));

    apply_material_selection(cfg, MaterialId::Blur);
    MonitorRoutingDecision blurAuto = coord.evaluate_monitor(1001u, cfg, sig, true);
    CHECK(blurAuto.valid && blurAuto.needsRenderPrep);
    CHECK(blurAuto.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact));
    StateSignals liveSig = sig;
    liveSig.liveWallpaperDetected = true;
    MonitorRoutingDecision blurLive = coord.evaluate_monitor(1001u, cfg, liveSig, true);
    CHECK(blurLive.valid && blurLive.needsRenderPrep);
    CHECK(blurLive.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
    CHECK(blurLive.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::None));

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
    int adaptiveToggleCount = 0;
    bool lastAdaptiveVal = false;

    TrayCallbacks cb{};
    cb.onSelectMaterial = [&](uint32_t id) { pickedMaterial = id; };
    cb.onSelectLayoutMode = [&](uint32_t m) { pickedLayout = m; };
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
        // GA-4A Items: Open Settings (0), Pause/Enable (1), Separator (2), Material (3),
        // Taskbar Shape (4), Adaptive Color (5), Separator (6), Reset (7), Separator (8), Exit (9)
        CHECK(GetMenuItemCount(hMenu) == 10);

        HMENU hMaterial = GetSubMenu(hMenu, 3);
        CHECK(hMaterial != nullptr && GetMenuItemCount(hMaterial) == 4);
        CHECK((GetMenuState(hMaterial, 2, MF_BYPOSITION) & MF_CHECKED) != 0u); // Mica (canonical for MicaAlt) at index 2
        CHECK((GetMenuState(hMaterial, 0, MF_BYPOSITION) & MF_CHECKED) == 0u);

        HMENU hShape = GetSubMenu(hMenu, 4);
        CHECK(hShape != nullptr && GetMenuItemCount(hShape) == 4);
        CHECK((GetMenuState(hShape, 1, MF_BYPOSITION) & MF_CHECKED) != 0u); // Capsule at index 1
        CHECK((GetMenuState(hShape, 0, MF_BYPOSITION) & MF_CHECKED) == 0u);

        CHECK((GetMenuState(hMenu, 5, MF_BYPOSITION) & MF_CHECKED) != 0u); // Adaptive checked
        // Dead greyed-out Motion indicator is no longer emitted when onSelectMotionProfile is unset.
        CHECK(GetMenuState(hMenu, TrayIcon::kCmdMotionIndicator, MF_BYCOMMAND) == static_cast<UINT>(-1));
        DestroyMenu(hMenu);
    }

    tray.dispatch_command(TrayIcon::kCmdMaterialBase + static_cast<UINT>(MaterialId::Blur));
    CHECK(pickedMaterial == static_cast<uint32_t>(MaterialId::Blur));

    tray.dispatch_command(TrayIcon::kCmdLayoutBase + static_cast<UINT>(LayoutMode::Docked));
    CHECK(pickedLayout == static_cast<uint32_t>(LayoutMode::Docked));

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

    // Legitimate T1/T0 fallbacks (e.g. BatterySaver) must NEVER trigger surface transfer retry
    StateSignals batSig = sig;
    batSig.batterySaver = true;
    RoundlyConfigSnapshot cfgBat = cfg;
    cfgBat.states[static_cast<size_t>(DynamicStateId::BatterySaver)].enabled = 0u;
    MonitorRoutingDecision dBat = coord.evaluate_monitor(0x12FA5060u, cfgBat, batSig, true);
    CHECK(dBat.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T1_CompositionLive));
    RoundlyMonitorAppearancePayload appBat = dBat.payload;
    appBat.phase = static_cast<uint32_t>(AppearancePhase::Applied);
    appBat.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::BatterySaver);
    AppliedAppearanceAction actBat = coord.on_tap_applied(appBat);
    CHECK(actBat.accepted && !actBat.retrySurfaceTransfer && !actBat.rerouteMonitorToT2);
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

        // Replaceable jobs keep their FIFO slot. Repeated LayoutUpdate traffic must not
        // push the first analysis/surface-transfer job behind an endless Ready stream.
        q.clear();
        DispatchItem sync{};
        sync.kind = DispatchKind::SyncMonitorAnalysis;
        sync.monitorKey = 1001u;
        sync.retryAttempt = 0u;
        q.enqueue(sync);
        DispatchItem ready{};
        ready.kind = DispatchKind::ForwardSurfaceState;
        ready.surfaceState.monitorKey = 1001u;
        ready.surfaceState.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
        q.enqueue(ready);
        sync.retryAttempt = 1u;
        q.enqueue(sync);
        CHECK(q.size() == 2u);
        CHECK(q.pop_front(popped) && popped.kind == DispatchKind::SyncMonitorAnalysis && popped.retryAttempt == 1u);
        CHECK(q.pop_front(popped) && popped.kind == DispatchKind::ForwardSurfaceState);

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
        CHECK(wd.initialize(1000));
        CHECK(!wd.is_safe_mode());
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
        CHECK(wd2.initialize(2000));
        CHECK(!wd2.is_safe_mode());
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
        CHECK(wd3.initialize(3000));
        CHECK(!wd3.is_safe_mode());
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

        FullscreenWindowTraits sameProcessOwned = borderlessGame;
        sameProcessOwned.hasOwnerWithoutAppWindow = true;
        sameProcessOwned.ownerSameProcess = true;
        CHECK(is_fullscreen_window_candidate(sameProcessOwned));

        FullscreenWindowTraits sameProcessToolWindow = sameProcessOwned;
        sameProcessToolWindow.toolWindow = true;
        CHECK(!is_fullscreen_window_candidate(sameProcessToolWindow));

        FullscreenWindowTraits crossProcessOwned = borderlessGame;
        crossProcessOwned.hasOwnerWithoutAppWindow = true;
        crossProcessOwned.ownerSameProcess = false;
        CHECK(!is_fullscreen_window_candidate(crossProcessOwned));

        FullscreenWindowTraits notCovering = borderlessGame;
        notCovering.coversMonitor = false;
        CHECK(!is_fullscreen_window_candidate(notCovering));
    }
}

// ============================================================================
// v1.2 Stream D: Motion contracts, sampling, routing, scheduler
// ============================================================================
void test_v12_motion_contracts() {
    std::printf("[TEST] v1.2 motion contracts & validation...\n");

    static_assert(sizeof(RoundlyMotionCapsPayload) == 8);
    static_assert(sizeof(RoundlyMotionPlanHeader) == 40);
    static_assert(sizeof(RoundlyMotionPlanRecord) == 80);
    static_assert(sizeof(RoundlyMotionPointerPayload) == 32);
    static_assert(sizeof(RoundlySurfaceStatePayload) == 24);
    static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceCancel) == 21u);
    static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::MotionCaps) == 25u);
    static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::MotionPlan) == 26u);
    static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::MotionPointer) == 27u);
    static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::SurfaceState) == 28u);
    CHECK(ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::MotionCaps));
    CHECK(ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::MotionPlan));
    CHECK(ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::MotionPointer));
    CHECK(ipc_role_allowed_for_message(IpcPeerRole::Tap, RoundlyIpcMsgType::SurfaceState));
    CHECK(ipc_role_allowed_for_message(IpcPeerRole::Render, RoundlyIpcMsgType::SurfaceState));
    CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::MotionPlan));

    // Caps validation
    RoundlyMotionCapsPayload caps{};
    caps.version = kMotionCapsVersion;
    caps.flags = kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface;
    CHECK(is_valid_motion_caps_payload(caps));
    caps.version = 2u;
    CHECK(!is_valid_motion_caps_payload(caps));
    caps.version = kMotionCapsVersion;
    caps.flags = 1u << 31;
    CHECK(!is_valid_motion_caps_payload(caps));

    // Plan header validation
    RoundlyMotionPlanHeader h{};
    h.monitorKey = 1001u;
    h.epoch = 1u;
    h.generation = 1u;
    h.durationMs = 160u;
    h.count = 1u;
    h.flags = 0u;
    h.transitionId = 7u;
    h.startQpc = 1000000u;
    CHECK(is_valid_motion_plan_header(h));
    CHECK(motion_plan_wire_size(0u) == sizeof(RoundlyMotionPlanHeader));
    CHECK(motion_plan_wire_size(1u) == sizeof(RoundlyMotionPlanHeader) + sizeof(RoundlyMotionPlanRecord));
    CHECK(motion_plan_wire_size(64u) == kMotionPlanMaxWireBytes);
    CHECK(motion_plan_wire_size(65u) == 0u);
    CHECK(kMotionPlanMaxWireBytes <= kMaxIpcPayloadBytes);

    auto badHeader = h;
    badHeader.monitorKey = 0u;
    CHECK(!is_valid_motion_plan_header(badHeader));
    badHeader = h; badHeader.epoch = 0u;
    CHECK(!is_valid_motion_plan_header(badHeader));
    badHeader = h; badHeader.generation = 0u;
    CHECK(!is_valid_motion_plan_header(badHeader));
    badHeader = h; badHeader.transitionId = 0u;
    CHECK(!is_valid_motion_plan_header(badHeader));
    badHeader = h; badHeader.durationMs = 0u;
    CHECK(!is_valid_motion_plan_header(badHeader));
    badHeader = h; badHeader.durationMs = kMotionPlanDurationMaxMs + 1u;
    CHECK(!is_valid_motion_plan_header(badHeader));
    badHeader = h; badHeader.count = kMotionMaxPlanRecords + 1u;
    CHECK(!is_valid_motion_plan_header(badHeader));
    badHeader = h; badHeader.flags = 1u << 30;
    CHECK(!is_valid_motion_plan_header(badHeader));

    // Plan record validation
    RoundlyMotionPlanRecord r{};
    r.token = 11u;
    r.role = static_cast<uint32_t>(MotionRole::StartButton);
    r.action = static_cast<uint32_t>(MotionAction::Move);
    r.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
    r.to = RoundlyShapeRect{ 0.0f, 20.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
    CHECK(is_valid_motion_plan_record(r));
    auto badR = r;
    badR.token = 0u;
    CHECK(!is_valid_motion_plan_record(badR));
    badR = r; badR.role = static_cast<uint32_t>(MotionRole::Count);
    CHECK(!is_valid_motion_plan_record(badR));
    badR = r; badR.action = static_cast<uint32_t>(MotionAction::None);
    CHECK(!is_valid_motion_plan_record(badR));
    badR = r; badR.action = static_cast<uint32_t>(MotionAction::Count);
    CHECK(!is_valid_motion_plan_record(badR));
    badR = r; badR.from.x = std::numeric_limits<float>::quiet_NaN();
    CHECK(!is_valid_motion_plan_record(badR));
    badR = r; badR.to.w = -1.0f;
    CHECK(!is_valid_motion_plan_record(badR));
    badR = r; badR.to.squircleExp = -2.0f;
    CHECK(!is_valid_motion_plan_record(badR));

    // Exact wire length validation and encode/decode round-trip
    RoundlyMotionPlanRecord recs[2]{};
    recs[0] = r;
    recs[1] = r;
    recs[1].token = 12u;
    recs[1].role = static_cast<uint32_t>(MotionRole::AppButton);
    RoundlyMotionPlanHeader h2 = h;
    h2.count = 2u;
    const uint32_t expectedBytes = motion_plan_wire_size(2u);
    CHECK(expectedBytes == 40u + 2u * 80u);
    CHECK(is_valid_motion_plan(h2, recs, expectedBytes));
    CHECK(!is_valid_motion_plan(h2, recs, expectedBytes - 1u));
    CHECK(!is_valid_motion_plan(h2, recs, expectedBytes + 1u));
    CHECK(!is_valid_motion_plan(h2, nullptr, expectedBytes));
    RoundlyMotionPlanRecord badRecs[2]{};
    std::memcpy(badRecs, recs, sizeof(recs));
    badRecs[1].token = 0u;
    CHECK(!is_valid_motion_plan(h2, badRecs, expectedBytes));

    const std::vector<uint8_t> encoded = motion_encode_plan(h2, recs);
    CHECK(encoded.size() == expectedBytes);
    RoundlyMotionPlanHeader decodedH{};
    std::memcpy(&decodedH, encoded.data(), sizeof(decodedH));
    CHECK(decodedH.count == 2u && decodedH.transitionId == 7u);
    RoundlyMotionPlanRecord decodedRecs[2]{};
    std::memcpy(decodedRecs, encoded.data() + sizeof(decodedH), sizeof(decodedRecs));
    CHECK(decodedRecs[1].token == 12u && decodedRecs[1].role == static_cast<uint32_t>(MotionRole::AppButton));

    // Pointer validation
    RoundlyMotionPointerPayload ptr{};
    ptr.monitorKey = 1001u;
    ptr.epoch = 1u;
    ptr.generation = 1u;
    ptr.phase = static_cast<uint32_t>(MotionPointerPhase::Move);
    ptr.xPx = 24.0f;
    ptr.yPx = 413.0f;
    ptr.qpc = 42u;
    CHECK(is_valid_motion_pointer(ptr));
    auto badPtr = ptr;
    badPtr.phase = static_cast<uint32_t>(MotionPointerPhase::None);
    CHECK(!is_valid_motion_pointer(badPtr));
    badPtr = ptr; badPtr.phase = static_cast<uint32_t>(MotionPointerPhase::Count);
    CHECK(!is_valid_motion_pointer(badPtr));
    badPtr = ptr; badPtr.xPx = std::numeric_limits<float>::infinity();
    CHECK(!is_valid_motion_pointer(badPtr));
    badPtr = ptr; badPtr.monitorKey = 0u;
    CHECK(!is_valid_motion_pointer(badPtr));

    // SurfaceState validation
    RoundlySurfaceStatePayload sst{};
    sst.monitorKey = 1001u;
    sst.epoch = 1u;
    sst.generation = 1u;
    sst.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
    sst.transitionId = 7u;
    CHECK(is_valid_surface_state(sst));
    auto badS = sst;
    badS.state = static_cast<uint32_t>(SurfaceStateKind::None);
    CHECK(!is_valid_surface_state(badS));
    badS = sst; badS.state = static_cast<uint32_t>(SurfaceStateKind::Count);
    CHECK(!is_valid_surface_state(badS));
    badS = sst; badS.transitionId = 0u;
    CHECK(!is_valid_surface_state(badS));
}

void test_v12_motion_sampling_and_policy() {
    std::printf("[TEST] v1.2 motion sampling, retarget, press/hover, matching...\n");

    // Shape interpolation: center, half sizes, radius, exponent, endpoints
    RoundlyShapeRect from{ 10.0f, 20.0f, 40.0f, 60.0f, 8.0f, 4.0f, 1u, 0u };
    RoundlyShapeRect to{ 30.0f, 40.0f, 80.0f, 20.0f, 20.0f, 2.0f, 2u, 3u };
    RoundlyShapeRect s0 = motion_interpolate_shape(from, to, 0.0f);
    CHECK(approx_eq(s0.x, from.x) && approx_eq(s0.y, from.y) && approx_eq(s0.w, from.w) && approx_eq(s0.h, from.h));
    CHECK(approx_eq(s0.cornerRadius, from.cornerRadius) && approx_eq(s0.squircleExp, from.squircleExp));
    RoundlyShapeRect s1 = motion_interpolate_shape(from, to, 1.0f);
    CHECK(approx_eq(s1.x, to.x) && approx_eq(s1.y, to.y) && approx_eq(s1.w, to.w) && approx_eq(s1.h, to.h));
    CHECK(approx_eq(s1.cornerRadius, to.cornerRadius) && approx_eq(s1.squircleExp, to.squircleExp));
    CHECK(s1.groupId == to.groupId && s1.flags == to.flags);
    RoundlyShapeRect sm = motion_interpolate_shape(from, to, 0.5f);
    CHECK(approx_eq(sm.x + sm.w * 0.5f, 0.5f * ((from.x + from.w * 0.5f) + (to.x + to.w * 0.5f))));
    CHECK(approx_eq(sm.w, 60.0f) && approx_eq(sm.h, 40.0f));
    CHECK(approx_eq(sm.cornerRadius, 14.0f) && approx_eq(sm.squircleExp, 3.0f));
    for (int i = 0; i <= 20; ++i) {
        const float t = static_cast<float>(i) / 20.0f;
        const RoundlyShapeRect s = motion_interpolate_shape(from, to, t);
        const float minX = std::min(from.x, to.x), maxX = std::max(from.x, to.x);
        const float minY = std::min(from.y, to.y), maxY = std::max(from.y, to.y);
        CHECK(s.x >= minX - 1e-3f && s.x <= maxX + 1e-3f);
        CHECK(s.y >= minY - 1e-3f && s.y <= maxY + 1e-3f);
        CHECK(s.w >= std::min(from.w, to.w) - 1e-3f && s.w <= std::max(from.w, to.w) + 1e-3f);
        CHECK(s.h >= std::min(from.h, to.h) - 1e-3f && s.h <= std::max(from.h, to.h) + 1e-3f);
    }

    // Appear/backdrop: 0.94 -> 1 and opacity 0 -> 1 over 140-180 ms
    CHECK(approx_eq(motion_appear_scale(0.0f), 0.94f));
    CHECK(approx_eq(motion_appear_scale(1.0f), 1.0f));
    CHECK(approx_eq(motion_appear_opacity(0.0f), 0.0f));
    CHECK(approx_eq(motion_appear_opacity(1.0f), 1.0f));
    CHECK(motion_appear_duration_ms(100u) == 140u);
    CHECK(motion_appear_duration_ms(220u) == 180u);
    CHECK(motion_appear_duration_ms(160u) == 160u);
    for (int i = 1; i <= 20; ++i) {
        CHECK(motion_appear_scale(static_cast<float>(i) / 20.0f) >= motion_appear_scale(static_cast<float>(i - 1) / 20.0f) - 1e-5f);
        CHECK(motion_appear_opacity(static_cast<float>(i) / 20.0f) >= motion_appear_opacity(static_cast<float>(i - 1) / 20.0f) - 1e-5f);
    }
    // Stagger 18-24 ms per item, total <= 72 ms
    CHECK(motion_stagger_delay_ms(0u) == 0u);
    CHECK(motion_stagger_delay_ms(1u, 18u) == 18u);
    CHECK(motion_stagger_delay_ms(1u, 24u) == 24u);
    CHECK(motion_stagger_delay_ms(1u, 5u) == 18u);
    CHECK(motion_stagger_delay_ms(1u, 99u) == 24u);
    CHECK(motion_stagger_delay_ms(4u, 20u) == 72u);
    CHECK(motion_stagger_delay_ms(100u, 24u) == 72u);

    // Press: 0.96 over 60-80 ms, reflection -20%
    CHECK(approx_eq(motion_press_scale(false, 30.0f), 1.0f));
    CHECK(approx_eq(motion_press_scale(true, 0.0f), 1.0f));
    CHECK(approx_eq(motion_press_scale(true, 1000.0f), 0.96f));
    CHECK(motion_press_duration_ms(10u) == 60u);
    CHECK(motion_press_duration_ms(200u) == 80u);
    CHECK(approx_eq(kMotionPressReflectionGain, 0.8f));
    for (int i = 1; i <= 10; ++i) {
        CHECK(motion_press_scale(true, static_cast<float>(i * 7)) <= motion_press_scale(true, static_cast<float>((i - 1) * 7)) + 1e-5f);
    }

    // Hover spring bounds, response and exit
    MotionHoverSpring sp{};
    sp.dampingRatio = 0.10f;
    sp.periodMs = 10.0f;
    MotionHoverSpring clamped = motion_hover_spring_clamped(sp);
    CHECK(approx_eq(clamped.dampingRatio, 0.82f));
    CHECK(approx_eq(clamped.periodMs, 180.0f));
    sp.dampingRatio = 2.0f;
    sp.periodMs = 500.0f;
    clamped = motion_hover_spring_clamped(sp);
    CHECK(approx_eq(clamped.dampingRatio, 0.90f));
    CHECK(approx_eq(clamped.periodMs, 220.0f));
    const MotionHoverSpring def{};
    CHECK(approx_eq(motion_spring_response(0.0f, def), 0.0f));
    CHECK(motion_hover_scale(2000.0f, def) > 1.055f);
    CHECK(motion_hover_scale(2000.0f, def) <= 1.0601f);
    CHECK(motion_hover_exit_duration_ms(10u) == 120u);
    CHECK(motion_hover_exit_duration_ms(999u) == 160u);
    CHECK(approx_eq(motion_hover_exit_scale(0.0f), 1.06f));
    CHECK(approx_eq(motion_hover_exit_scale(500.0f), 1.0f));

    // Linear color mixing differs from naive sRGB midpoint at 0.5
    MotionRgb black{ 0.0f, 0.0f, 0.0f };
    MotionRgb white{ 1.0f, 1.0f, 1.0f };
    MotionRgb mid = motion_mix_color_linear(black, white, 0.5f);
    CHECK(mid.r > 0.70f && mid.r < 0.74f);
    MotionRgb startMix = motion_mix_color_linear(black, white, 0.0f);
    MotionRgb endMix = motion_mix_color_linear(black, white, 1.0f);
    CHECK(approx_eq(startMix.r, 0.0f) && approx_eq(endMix.r, 1.0f));

    // Exactly one highlight source
    CHECK(select_highlight_source(true, true) == HighlightSource::Wuc);
    CHECK(select_highlight_source(true, false) == HighlightSource::Wuc);
    CHECK(select_highlight_source(false, true) == HighlightSource::Shader);
    CHECK(select_highlight_source(false, false) == HighlightSource::None);

    // Reduced motion / system constraints
    CHECK(should_enable_motion_effects(true, false, false));
    CHECK(!should_enable_motion_effects(false, false, false));
    CHECK(!should_enable_motion_effects(true, true, false));
    CHECK(!should_enable_motion_effects(true, false, true));

    // Split/merge matching by role and overlap
    {
        std::vector<MotionShapeCandidate> prev = {
            { 1u, static_cast<uint32_t>(MotionRole::AppButton), RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u } },
            { 2u, static_cast<uint32_t>(MotionRole::SystemTray), RoundlyShapeRect{ 100.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u } }
        };
        std::vector<MotionShapeCandidate> next = {
            { 10u, static_cast<uint32_t>(MotionRole::AppButton), RoundlyShapeRect{ 2.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u } },
            { 11u, static_cast<uint32_t>(MotionRole::SystemTray), RoundlyShapeRect{ 102.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u } }
        };
        auto pairs = match_motion_shapes(prev, next);
        CHECK(pairs.size() == 2u);
        CHECK(pairs[0].action == MotionAction::Move && pairs[0].fromToken == 1u && pairs[0].toToken == 10u);
        CHECK(pairs[1].action == MotionAction::Move && pairs[1].fromToken == 2u && pairs[1].toToken == 11u);

        // Cross-role overlap must never match (protects Apps/System gap)
        std::vector<MotionShapeCandidate> crossNext = {
            { 12u, static_cast<uint32_t>(MotionRole::SystemTray), RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u } }
        };
        std::vector<MotionShapeCandidate> onlyApp = { prev[0] };
        auto crossPairs = match_motion_shapes(onlyApp, crossNext);
        CHECK(crossPairs.size() == 2u);
        bool sawAppear = false, sawRemove = false;
        for (const auto& p : crossPairs) {
            if (p.action == MotionAction::Appear) sawAppear = true;
            if (p.action == MotionAction::Remove) sawRemove = true;
            CHECK(p.action != MotionAction::Move);
        }
        CHECK(sawAppear && sawRemove);

        // Ambiguous two predecessors for one target -> dissolve, no morph
        std::vector<MotionShapeCandidate> twoPrev = {
            { 20u, static_cast<uint32_t>(MotionRole::AppButton), RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u } },
            { 21u, static_cast<uint32_t>(MotionRole::AppButton), RoundlyShapeRect{ 2.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u } }
        };
        std::vector<MotionShapeCandidate> oneNext = {
            { 30u, static_cast<uint32_t>(MotionRole::AppButton), RoundlyShapeRect{ 1.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u } }
        };
        auto ambPairs = match_motion_shapes(twoPrev, oneNext);
        bool sawDissolve = false;
        for (const auto& p : ambPairs) {
            if (p.action == MotionAction::Dissolve) sawDissolve = true;
        }
        CHECK(sawDissolve);
    }

    // MotionSampler: interpolation, retarget continuation, no overshoot, duplicate rejection, speed cap
    {
        MotionSampler sampler;
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 100u;
        ph.startQpc = 1000000u;
        RoundlyMotionPlanRecord rec{};
        rec.token = 501u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 10.0f, 10.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 10.0f, 110.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        CHECK(sampler.submit(ph, &rec, ph.startQpc));
        CHECK(!sampler.submit(ph, &rec, ph.startQpc)); // duplicate transition rejected
        MotionSample sampStart = sampler.sample(ph.startQpc);
        CHECK(sampStart.active && sampStart.count == 1u);
        CHECK(approx_eq(sampStart.shapes[0].shape.y, 10.0f));
        const uint64_t midQpc = ph.startQpc + motion_ms_to_qpc(80u);
        MotionSample smid = sampler.sample(midQpc);
        CHECK(smid.shapes[0].shape.y > 10.0f && smid.shapes[0].shape.y < 110.0f);
        const uint64_t endQpc = motion_plan_deadline_qpc(ph);
        MotionSample send = sampler.sample(endQpc);
        CHECK(!send.active);
        CHECK(approx_eq(send.shapes[0].shape.y, 110.0f));
        CHECK(sampler.active(ph.startQpc));
        CHECK(!sampler.active(endQpc));
        CHECK(sampler.next_deadline_qpc() == endQpc);

        // Retarget while in flight: new plan continues from current position, no overshoot.
        RoundlyMotionPlanHeader ph2 = ph;
        ph2.transitionId = 101u;
        ph2.generation = 2u;
        ph2.startQpc = midQpc;
        ph2.durationMs = 160u;
        RoundlyMotionPlanRecord rec2 = rec;
        rec2.to = RoundlyShapeRect{ 10.0f, 30.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        CHECK(sampler.submit(ph2, &rec2, midQpc));
        MotionSample sRetarget = sampler.sample(midQpc);
        CHECK(approx_eq(sRetarget.shapes[0].shape.y, smid.shapes[0].shape.y, 1e-3f));
        const float curY = smid.shapes[0].shape.y;
        const uint64_t end2 = motion_plan_deadline_qpc(ph2);
        for (int i = 0; i <= 16; ++i) {
            const uint64_t t = midQpc + (end2 - midQpc) * static_cast<uint64_t>(i) / 16u;
            MotionSample ss = sampler.sample(t);
            CHECK(ss.shapes[0].shape.y >= std::min(curY, 30.0f) - 1e-3f);
            CHECK(ss.shapes[0].shape.y <= std::max(curY, 30.0f) + 1e-3f);
        }

        // Speed cap: huge jump over short duration clamps effective start toward target.
        RoundlyMotionPlanHeader ph3 = ph;
        ph3.transitionId = 102u;
        ph3.generation = 3u;
        ph3.durationMs = 100u;
        ph3.startQpc = 5000000u;
        RoundlyMotionPlanRecord rec3 = rec;
        rec3.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec3.to = RoundlyShapeRect{ 0.0f, 1000.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        CHECK(sampler.submit(ph3, &rec3, ph3.startQpc));
        MotionSample s3 = sampler.sample(ph3.startQpc);
        const float distFromTarget = 1000.0f - s3.shapes[0].shape.y;
        CHECK(distFromTarget <= kMotionMaxSpeedPxPerMs * 100.0f + 1e-2f);
        CHECK(distFromTarget > 0.0f);
    }

    // Pointer mailbox: one latest coordinate per monitor, one wake on empty -> non-empty, stop on exit
    {
        MotionPointerMailbox mb;
        RoundlyMotionPointerPayload p{};
        p.monitorKey = 1001u;
        p.epoch = 1u;
        p.generation = 1u;
        p.phase = static_cast<uint32_t>(MotionPointerPhase::Move);
        p.xPx = 10.0f; p.yPx = 20.0f; p.qpc = 1u;
        CHECK(mb.post(p));
        CHECK(mb.wake_count() == 1u);
        p.xPx = 30.0f; p.yPx = 40.0f; p.qpc = 2u;
        CHECK(!mb.post(p)); // coalesced, no second wake
        CHECK(mb.wake_count() == 1u);
        CHECK(mb.pending_monitor_count() == 1u);
        RoundlyMotionPointerPayload out{};
        CHECK(mb.take_latest(1001u, out));
        CHECK(approx_eq(out.xPx, 30.0f) && approx_eq(out.yPx, 40.0f));
        CHECK(!mb.take_latest(1001u, out));
        CHECK(mb.post(p));
        CHECK(mb.wake_count() == 2u);

        RoundlyMotionPointerPayload other = p;
        other.monitorKey = 1002u;
        CHECK(mb.post(other));
        CHECK(mb.wake_count() == 3u);
        CHECK(mb.pending_monitor_count() == 2u);

        mb.stop();
        CHECK(mb.stopped());
        CHECK(!mb.post(p));
        CHECK(mb.pending_monitor_count() == 0u);
        mb.reset();
        CHECK(!mb.stopped());
        CHECK(mb.post(p));
    }

    // Source switch T1 <-> T2: Prepare -> first valid Ready -> 120-180 ms blend; stale/failed keep old T1
    {
        SourceSwitchState st{};
        const uint64_t t0 = 1000000u;
        CHECK(source_switch_begin(st, 1001u, 1u, 1u, 77u, t0, 150u));
        CHECK(st.phase == SourceSwitchPhase::Preparing);
        CHECK(approx_eq(static_cast<float>(st.blendDurationMs), 150.0f));
        // Late/wrong Ready rejected
        CHECK(!source_switch_on_ready(st, 1u, 1u, 77u, false, t0 + 100u));
        CHECK(!source_switch_on_ready(st, 1u, 1u, 78u, true, t0 + 100u));
        CHECK(!source_switch_on_ready(st, 1u, 2u, 77u, true, t0 + 100u));
        CHECK(st.phase == SourceSwitchPhase::Preparing);
        SourceBlendSample before = source_switch_sample(st, t0 + 100u);
        CHECK(approx_eq(before.oldWeight, 1.0f) && approx_eq(before.newWeight, 0.0f));
        // First valid frame enables blend
        const uint64_t readyAt = t0 + 200u;
        CHECK(source_switch_on_ready(st, 1u, 1u, 77u, true, readyAt));
        CHECK(!source_switch_on_ready(st, 1u, 1u, 77u, true, readyAt + 1u)); // duplicate Ready
        SourceBlendSample sb0 = source_switch_sample(st, readyAt);
        CHECK(approx_eq(sb0.oldWeight, 1.0f) && approx_eq(sb0.newWeight, 0.0f));
        SourceBlendSample bm = source_switch_sample(st, readyAt + motion_ms_to_qpc(75u));
        CHECK(bm.progress > 0.45f && bm.progress < 0.55f);
        CHECK(approx_eq(bm.oldWeight + bm.newWeight, 1.0f, 1e-4f));
        SourceBlendSample b1 = source_switch_sample(st, readyAt + motion_ms_to_qpc(150u));
        CHECK(approx_eq(b1.oldWeight, 0.0f) && approx_eq(b1.newWeight, 1.0f));
        CHECK(st.phase == SourceSwitchPhase::Settled);

        // Failure keeps old source fully visible
        SourceSwitchState fail{};
        CHECK(source_switch_begin(fail, 1001u, 1u, 1u, 88u, t0, 150u));
        CHECK(source_switch_on_failed(fail, 88u));
        CHECK(fail.phase == SourceSwitchPhase::Failed);
        SourceBlendSample bf = source_switch_sample(fail, t0 + motion_ms_to_qpc(50u));
        CHECK(approx_eq(bf.oldWeight, 1.0f) && approx_eq(bf.newWeight, 0.0f));

        // Premultiplied edge blend has no transparent dip (constant sum for equal edge alpha)
        for (int i = 0; i <= 10; ++i) {
            const float t = static_cast<float>(i) / 10.0f;
            PremultipliedBlend pb = source_blend_premultiplied(0.5f, 0.5f, t);
            CHECK(approx_eq(pb.totalAlpha, 0.5f, 1e-4f));
            CHECK(approx_eq(pb.oldAlpha + pb.newAlpha, pb.totalAlpha, 1e-4f));
        }
        PremultipliedBlend pb2 = source_blend_premultiplied(0.2f, 0.8f, 0.5f);
        CHECK(approx_eq(pb2.oldAlpha, 0.1f) && approx_eq(pb2.newAlpha, 0.4f));
        CHECK(pb2.totalAlpha >= 0.2f);
    }
}

void test_v12_motion_state_and_router() {
    std::printf("[TEST] v1.2 motion state policy & daemon router...\n");

    // State engine: equal effective styles -> zero rebuilds; Start/Search 120-160; Maximized 180-220 no spring
    {
        RoundlyConfigSnapshot cfg = make_default_config();
        StateSignals desktop{};
        StateSignals visible{};
        visible.visibleWindow = true;
        EffectiveConfig effDesk = resolve_effective_config(cfg, desktop);
        EffectiveConfig effVis = resolve_effective_config(cfg, visible);
        CHECK(effective_configs_style_equal(effDesk, effVis));
        StateMotionPlan pSame = plan_state_motion(effDesk, effVis, visible, true);
        CHECK(!pSame.styleChanged);
        CHECK(pSame.durationMs == 0u);
        CHECK(!pSame.stopDecorations);

        // Tiny epsilon difference still equal
        EffectiveConfig effTiny = effDesk;
        effTiny.material.tintR += 1e-6f;
        CHECK(effective_configs_style_equal(effDesk, effTiny));
        effTiny.material.tintR += 0.01f;
        CHECK(!effective_configs_style_equal(effDesk, effTiny));

        // StartOpen with explicit style change -> 140 ms in [120, 160]
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].enabled = 1u;
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].material = cfg.baseMaterial;
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].material.tintR = 0.5f;
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].layout = cfg.baseLayout;
        StateSignals start{};
        start.startOpen = true;
        EffectiveConfig effStart = resolve_effective_config(cfg, start);
        CHECK(!effective_configs_style_equal(effDesk, effStart));
        StateMotionPlan pStart = plan_state_motion(effDesk, effStart, start, true);
        CHECK(pStart.styleChanged);
        CHECK(pStart.durationMs >= 120u && pStart.durationMs <= 160u);
        CHECK(!pStart.useSpring);
        CHECK(!pStart.stopDecorations);

        // Search -> Start redirect uses same 120-160 range
        StateSignals search{};
        search.searchOpen = true;
        cfg.states[static_cast<size_t>(DynamicStateId::SearchOpen)].enabled = 1u;
        cfg.states[static_cast<size_t>(DynamicStateId::SearchOpen)].material = cfg.baseMaterial;
        cfg.states[static_cast<size_t>(DynamicStateId::SearchOpen)].material.tintR = 0.8f;
        cfg.states[static_cast<size_t>(DynamicStateId::SearchOpen)].layout = cfg.baseLayout;
        EffectiveConfig effSearch = resolve_effective_config(cfg, search);
        StateMotionPlan pSearchToStart = plan_state_motion(effSearch, effStart, start, true);
        CHECK(pSearchToStart.styleChanged);
        CHECK(pSearchToStart.durationMs >= 120u && pSearchToStart.durationMs <= 160u);

        // Maximized explicit layout override -> 180-220 ms, no spring
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 1u;
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material = cfg.baseMaterial;
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout = cfg.baseLayout;
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout.mode = static_cast<uint32_t>(LayoutMode::Docked);
        StateSignals maxSig{};
        maxSig.maximizedWindow = true;
        EffectiveConfig effMax = resolve_effective_config(cfg, maxSig);
        StateMotionPlan pMax = plan_state_motion(effDesk, effMax, maxSig, true);
        CHECK(pMax.styleChanged);
        CHECK(pMax.durationMs >= 180u && pMax.durationMs <= 220u);
        CHECK(!pMax.useSpring);

        // Fullscreen/BatterySaver/HighContrast stop decorations immediately
        StateSignals fs{};
        fs.fullscreenApp = true;
        StateMotionPlan pFs = plan_state_motion(effDesk, effStart, fs, true);
        CHECK(pFs.stopDecorations && !pFs.motionAllowed && pFs.durationMs == 0u);
        StateSignals saver{};
        saver.batterySaver = true;
        StateMotionPlan pSaver = plan_state_motion(effDesk, effStart, saver, true);
        CHECK(pSaver.stopDecorations && !pSaver.motionAllowed && pSaver.durationMs == 0u);
        StateSignals hc{};
        hc.highContrast = true;
        StateMotionPlan pHc = plan_state_motion(effDesk, effStart, hc, true);
        CHECK(pHc.stopDecorations && !pHc.motionAllowed && pHc.durationMs == 0u);
        StateMotionPlan pAnimOff = plan_state_motion(effDesk, effStart, start, false);
        CHECK(!pAnimOff.motionAllowed && pAnimOff.stopDecorations && pAnimOff.durationMs == 0u);
    }

    // MotionRouter: caps negotiation, fallback without per-frame retries, epoch/generation ordering
    {
        MotionRouter router;
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.flags = 0u;
        ph.transitionId = 10u;
        ph.startQpc = 1000000u;
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        const uint64_t now = ph.startQpc + motion_ms_to_qpc(10u);

        // No caps -> static fallback, not accepted
        MotionRouteDecision d = router.route_plan(ph, &rec, bytes, now);
        CHECK(!d.accepted && d.reason == MotionRejectReason::NoCaps && d.staticFallback);
        RoundlyMotionPointerPayload ptr{};
        ptr.monitorKey = 1001u; ptr.epoch = 1u; ptr.generation = 1u;
        ptr.phase = static_cast<uint32_t>(MotionPointerPhase::Move);
        ptr.xPx = 12.0f; ptr.yPx = 12.0f; ptr.qpc = 1u;
        CHECK(!router.route_pointer(ptr).accepted);
        CHECK(router.should_query_caps(MotionPeer::Render));
        CHECK(router.should_query_caps(MotionPeer::Tap));

        // Failed query disables retries until reset
        RoundlyMotionCapsPayload emptyCaps{};
        router.note_peer_caps(MotionPeer::Render, false, emptyCaps);
        CHECK(!router.should_query_caps(MotionPeer::Render));
        CHECK(!router.can_forward_plan());
        router.reset_connection();
        CHECK(router.should_query_caps(MotionPeer::Render));

        // Both peers with plan+pointer but render lacks surface -> plan/pointer ok, surface no
        RoundlyMotionCapsPayload tapCaps{ kMotionCapsVersion, kMotionCapsFlagPlan | kMotionCapsFlagPointer };
        RoundlyMotionCapsPayload renderCaps{ kMotionCapsVersion, kMotionCapsFlagPlan | kMotionCapsFlagPointer };
        router.note_peer_caps(MotionPeer::Tap, true, tapCaps);
        router.note_peer_caps(MotionPeer::Render, true, renderCaps);
        CHECK(router.can_forward_plan());
        CHECK(router.can_forward_pointer());
        CHECK(!router.can_forward_surface_state());

        d = router.route_plan(ph, &rec, bytes, now);
        CHECK(d.accepted && d.forward);
        CHECK(router.has_monitor(1001u));
        CHECK(router.monitor_state(1001u).generation == 1u);

        // Duplicate transition rejected
        d = router.route_plan(ph, &rec, bytes, now);
        CHECK(!d.accepted && d.reason == MotionRejectReason::DuplicateTransition);
        // Stale generation rejected
        auto phStaleGen = ph;
        phStaleGen.transitionId = 11u;
        phStaleGen.generation = 1u;
        d = router.route_plan(phStaleGen, &rec, bytes, now);
        CHECK(!d.accepted && d.reason == MotionRejectReason::StaleGeneration);
        // Stale epoch rejected
        auto phStaleEpoch = ph;
        phStaleEpoch.epoch = 0u;
        // epoch 0 is invalid header
        CHECK(!router.route_plan(phStaleEpoch, &rec, bytes, now).accepted);

        // Expired plan -> static fallback
        auto phExpired = ph;
        phExpired.generation = 2u;
        phExpired.transitionId = 12u;
        d = router.route_plan(phExpired, &rec, bytes, motion_plan_deadline_qpc(phExpired) + 1u);
        CHECK(!d.accepted && d.reason == MotionRejectReason::Expired && d.staticFallback);
        // Future start beyond lead window rejected as invalid
        auto phFuture = ph;
        phFuture.generation = 3u;
        phFuture.transitionId = 13u;
        phFuture.startQpc = now + motion_ms_to_qpc(6000u);
        d = router.route_plan(phFuture, &rec, bytes, now);
        CHECK(!d.accepted && d.reason == MotionRejectReason::Invalid);

        // Pointer ordering: accepted for current epoch/generation, stale generation rejected
        d = router.route_pointer(ptr);
        CHECK(d.accepted && d.forward);
        ptr.generation = 0u;
        CHECK(!router.route_pointer(ptr).accepted);
        ptr.generation = 1u;
        ptr.epoch = 2u;
        CHECK(!router.route_pointer(ptr).accepted); // epoch must match active plan epoch

        // New epoch resets generation progression
        auto phEpoch2 = ph;
        phEpoch2.epoch = 2u;
        phEpoch2.generation = 1u;
        phEpoch2.transitionId = 14u;
        d = router.route_plan(phEpoch2, &rec, bytes, now);
        CHECK(d.accepted);
        ptr.epoch = 2u;
        ptr.generation = 1u;
        CHECK(router.route_pointer(ptr).accepted);
    }

    // CapsRetryBackoff: exponential backoff (250 -> 500 -> 1000 -> 2000 ms), no immediate spin, reset on success
    {
        CapsRetryBackoff backoff;
        uint64_t t = 1000ull;
        CHECK(backoff.try_arm_retry(MotionPeer::Render, t));
        CHECK(backoff.backoffMs[CapsRetryBackoff::peer_index(MotionPeer::Render)] == 250u);
        CHECK(!backoff.try_arm_retry(MotionPeer::Render, t));
        CHECK(!backoff.try_arm_retry(MotionPeer::Render, t + 249ull));
        // Per-peer isolation: Tap is unaffected by Render backoff
        CHECK(backoff.try_arm_retry(MotionPeer::Tap, t));
        CHECK(backoff.backoffMs[CapsRetryBackoff::peer_index(MotionPeer::Tap)] == 250u);

        // Doubling capped at 2000 ms
        t += 250ull;
        CHECK(backoff.try_arm_retry(MotionPeer::Render, t));
        CHECK(backoff.backoffMs[CapsRetryBackoff::peer_index(MotionPeer::Render)] == 500u);
        t += 500ull;
        CHECK(backoff.try_arm_retry(MotionPeer::Render, t));
        CHECK(backoff.backoffMs[CapsRetryBackoff::peer_index(MotionPeer::Render)] == 1000u);
        t += 1000ull;
        CHECK(backoff.try_arm_retry(MotionPeer::Render, t));
        CHECK(backoff.backoffMs[CapsRetryBackoff::peer_index(MotionPeer::Render)] == 2000u);
        t += 2000ull;
        CHECK(backoff.try_arm_retry(MotionPeer::Render, t));
        CHECK(backoff.backoffMs[CapsRetryBackoff::peer_index(MotionPeer::Render)] == 2000u);

        // Reset clears backoff so immediate retry succeeds at 250 ms initial step
        backoff.reset_peer(MotionPeer::Render);
        CHECK(backoff.try_arm_retry(MotionPeer::Render, t));
        CHECK(backoff.backoffMs[CapsRetryBackoff::peer_index(MotionPeer::Render)] == 250u);

        // Rate-limited warning logger (2000 ms window)
        CHECK(backoff.should_log_warn(MotionPeer::Render, 5000ull));
        CHECK(!backoff.should_log_warn(MotionPeer::Render, 5000ull));
        CHECK(!backoff.should_log_warn(MotionPeer::Render, 6999ull));
        CHECK(backoff.should_log_warn(MotionPeer::Render, 7000ull));
    }

    // EventDrivenStateMonitor: cached taskbarEdge + 2000 ms env-refresh throttle + stop cleanup
    {
        EventDrivenStateMonitor monitor;
        CHECK(!monitor.has_cached_taskbar_edge());
        CHECK(monitor.should_refresh_env_on_window_event(1000ull));

        monitor.set_cached_taskbar_edge_for_test(TaskbarEdge::Left, 5000ull);
        CHECK(monitor.has_cached_taskbar_edge());
        CHECK(monitor.cached_taskbar_edge() == TaskbarEdge::Left);
        CHECK(!monitor.should_refresh_env_on_window_event(5000ull));
        CHECK(!monitor.should_refresh_env_on_window_event(6999ull));
        CHECK(monitor.should_refresh_env_on_window_event(7000ull));

        monitor.stop();
        CHECK(!monitor.has_cached_taskbar_edge());
    }

    // Surface state gate: Prepare -> Ready(first frame) -> Released; stale Ready and failure do not switch source
    {
        MotionRouter router;
        RoundlyMotionCapsPayload caps{ kMotionCapsVersion, kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        router.note_peer_caps(MotionPeer::Tap, true, caps);
        router.note_peer_caps(MotionPeer::Render, true, caps);
        CHECK(router.can_forward_surface_state());

        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 50u;
        ph.startQpc = 1000000u;
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        const uint64_t now = ph.startQpc + motion_ms_to_qpc(10u);
        CHECK(router.route_plan(ph, &rec, bytes, now).accepted);

        RoundlySurfaceStatePayload ready{};
        ready.monitorKey = 1001u;
        ready.epoch = 1u;
        ready.generation = 1u;
        ready.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
        ready.transitionId = 50u;
        // Ready before Prepare -> rejected
        CHECK(!router.route_surface_state(ready).accepted);
        // Wrong prepare transition -> rejected
        CHECK(!router.note_surface_prepare(1001u, 1u, 1u, 999u));
        CHECK(router.note_surface_prepare(1001u, 1u, 1u, 50u));
        // Stale Ready transition -> rejected
        auto staleReady = ready;
        staleReady.transitionId = 51u;
        CHECK(router.route_surface_state(staleReady).reason == MotionRejectReason::StaleReady);
        // Valid Ready accepted, duplicate rejected
        MotionRouteDecision d = router.route_surface_state(ready);
        CHECK(d.accepted && d.forward);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(router.monitor_state(1001u).surfaceReady);
        CHECK(router.route_surface_state(ready).reason == MotionRejectReason::DuplicateReady);
        auto duplicatePrepare = ready;
        duplicatePrepare.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
        d = router.route_surface_state(duplicatePrepare);
        CHECK(d.accepted && !d.forward);
        CHECK(router.monitor_state(1001u).surfaceReady);
        // Cannot release before Released
        CHECK(!router.can_release_surface(1001u, 50u));

        // New plan arriving while surface is ready invalidates old Ready for new transition
        auto ph2 = ph;
        ph2.generation = 2u;
        ph2.transitionId = 60u;
        CHECK(router.route_plan(ph2, &rec, bytes, now).accepted);
        CHECK(!router.monitor_state(1001u).surfaceReady);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        auto lateReady = ready;
        lateReady.generation = 2u;
        lateReady.transitionId = 50u;
        CHECK(!router.route_surface_state(lateReady).accepted);

        // Failure during prepare leaves old T1 and does not mark surface ready
        CHECK(router.note_surface_prepare(1001u, 1u, 2u, 60u));
        RoundlySurfaceStatePayload failed{};
        failed.monitorKey = 1001u; failed.epoch = 1u; failed.generation = 2u;
        failed.state = static_cast<uint32_t>(SurfaceStateKind::Failed);
        failed.transitionId = 60u;
        CHECK(router.route_surface_state(failed).accepted);
        CHECK(!router.monitor_state(1001u).surfaceReady);
        CHECK(!router.monitor_state(1001u).hasPreparedSurface);

        // Ready then Released -> release permitted only after Released
        CHECK(router.note_surface_prepare(1001u, 1u, 2u, 60u));
        auto ready2 = ready;
        ready2.generation = 2u;
        ready2.transitionId = 60u;
        CHECK(router.route_surface_state(ready2).accepted);
        CHECK(!router.can_release_surface(1001u, 60u));
        RoundlySurfaceStatePayload released = ready2;
        released.state = static_cast<uint32_t>(SurfaceStateKind::Released);
        CHECK(router.route_surface_state(released).accepted);
        CHECK(router.can_release_surface(1001u, 60u));
        CHECK(!router.can_release_surface(1001u, 50u));
        MotionRouteDecision duplicateReleased = router.route_surface_state(released);
        CHECK(duplicateReleased.accepted && !duplicateReleased.forward);

        // Connection break resets caps/epoch but keeps in-use guard until Released arrives.
        auto ph3 = ph2;
        ph3.generation = 3u;
        ph3.transitionId = 70u;
        CHECK(router.route_plan(ph3, &rec, bytes, now).accepted);
        CHECK(router.note_surface_prepare(1001u, 1u, 3u, 70u));
        auto ready3 = ready2;
        ready3.generation = 3u;
        ready3.transitionId = 70u;
        CHECK(router.route_surface_state(ready3).accepted);
        router.reset_connection();
        CHECK(!router.can_forward_surface_state());
        CHECK(router.should_query_caps(MotionPeer::Render));
        CHECK(!router.can_release_surface(1001u, 70u));
        router.note_peer_caps(MotionPeer::Tap, true, caps);
        router.note_peer_caps(MotionPeer::Render, true, caps);
        auto released3 = ready3;
        released3.state = static_cast<uint32_t>(SurfaceStateKind::Released);
        CHECK(router.route_surface_state(released3).accepted);
        CHECK(router.can_release_surface(1001u, 70u));
    }
}

void test_v12_motion_scheduler_and_cadence() {
    std::printf("[TEST] v1.2 motion scheduler cadence & metrics...\n");

    const uint64_t hz = kMotionQpcHzDefault;
    const uint64_t now = 1000000u;
    const uint64_t step = motion_ms_to_qpc(8u, hz); // 8 ms refresh
    CHECK(motion_scheduler_timeout_ms(now, now + motion_ms_to_qpc(8u), false, hz) == kMotionSchedulerInfiniteTimeoutMs);
    CHECK(motion_scheduler_timeout_ms(now, now, true, hz) == 0u);
    CHECK(motion_scheduler_timeout_ms(now, now - 100u, true, hz) == 0u);
    CHECK(motion_scheduler_timeout_ms(now, now + motion_ms_to_qpc(8u), true, hz) == 8u);
    CHECK(motion_scheduler_timeout_ms(now, now + motion_ms_to_qpc(9u), true, hz) == 9u);

    // Missed deadlines are skipped: next deadline is now + refresh, not old deadline + refresh
    const uint64_t oldDeadline = now - motion_ms_to_qpc(100u);
    const uint64_t next = motion_scheduler_next_deadline(now, oldDeadline, true, hz, 8u);
    CHECK(next == now + step);
    CHECK(motion_scheduler_skipped_missed_tick(now, oldDeadline, hz, 8u));
    const uint64_t future = now + motion_ms_to_qpc(5u);
    CHECK(motion_scheduler_next_deadline(now, future, true, hz, 8u) == future);
    CHECK(!motion_scheduler_skipped_missed_tick(now, future, hz, 8u));
    CHECK(motion_scheduler_next_deadline(now, future, false, hz, 8u) == 0u);

    // Synthetic 120 Hz cadence: 121 timestamps at 8.33 ms -> p95 <= 10 ms, zero intervals > 1.5 period
    {
        std::vector<uint64_t> ts;
        const uint64_t step833 = 83300u; // 8.33 ms at 10 MHz
        for (int i = 0; i <= 120; ++i) {
            ts.push_back(now + static_cast<uint64_t>(i) * step833);
        }
        MotionCadenceStats st = compute_motion_cadence_stats(ts, 8.33, hz);
        CHECK(st.count == 120u);
        CHECK(st.avgIntervalMs > 8.2 && st.avgIntervalMs < 8.5);
        CHECK(st.p95IntervalMs <= 10.0);
        CHECK(st.over150PeriodRatio == 0.0);
    }
    // Jitter with 2 missed frames among 100 -> share > 1.5 period = 2% and p95 still measured
    {
        std::vector<uint64_t> ts;
        uint64_t t = now;
        for (int i = 0; i < 101; ++i) {
            ts.push_back(t);
            t += 83300u;
            if (i == 30 || i == 70) {
                t += 250000u; // 25 ms gap
            }
        }
        MotionCadenceStats st = compute_motion_cadence_stats(ts, 8.33, hz);
        CHECK(st.count == 100u);
        CHECK(st.over150PeriodRatio > 0.015 && st.over150PeriodRatio < 0.025);
        CHECK(st.maxIntervalMs > 33.0 && st.maxIntervalMs < 34.0);
    }
    // Empty/degenerate input safe
    {
        std::vector<uint64_t> ts;
        MotionCadenceStats st = compute_motion_cadence_stats(ts, 8.33, hz);
        CHECK(st.count == 0u);
    }

    // Offline sampler throughput measurement (printed as evidence, no live desktop).
    {
        MotionSampler sampler;
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 16u;
        ph.transitionId = 900u;
        ph.startQpc = 1000000u;
        RoundlyMotionPlanRecord recs[16]{};
        for (uint32_t i = 0; i < 16u; ++i) {
            recs[i].token = i + 1u;
            recs[i].role = static_cast<uint32_t>(MotionRole::AppButton);
            recs[i].action = static_cast<uint32_t>(MotionAction::Move);
            recs[i].from = RoundlyShapeRect{ 10.0f, static_cast<float>(i) * 50.0f, 48.0f, 48.0f, 24.0f, 4.0f, i, 0u };
            recs[i].to = RoundlyShapeRect{ 10.0f, static_cast<float>(i) * 50.0f + 20.0f, 48.0f, 48.0f, 24.0f, 4.0f, i, 0u };
        }
        CHECK(sampler.submit(ph, recs, ph.startQpc));
        LARGE_INTEGER freq{}, c0{}, c1{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&c0);
        constexpr int kIters = 20000;
        volatile float sink = 0.0f;
        for (int i = 0; i < kIters; ++i) {
            const uint64_t t = ph.startQpc + static_cast<uint64_t>(i % 161) * 10000u;
            MotionSample s = sampler.sample(t);
            sink = sink + s.shapes[0].shape.y;
        }
        QueryPerformanceCounter(&c1);
        const double totalMs = static_cast<double>(c1.QuadPart - c0.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
        const double perSampleUs = (totalMs * 1000.0) / static_cast<double>(kIters);
        (void)sink;
        std::printf("  [metric] MotionSampler 16 shapes: %.3f us/sample (%d samples)\n", perSampleUs, kIters);
        CHECK(perSampleUs < 100.0); // 16-shape sample must stay far below 1 ms offline budget
    }
}

// ============================================================================
// v1.2 FIX-8 regressions: R11, R12, VD01, VD02, VD04, VD05, VD06
// ============================================================================
void test_v12_fix8_regressions() {
    std::printf("[TEST] v1.2 FIX-8 QPC frequencies, caps readiness, delivery, mailbox, scheduler, crossfade...\n");

    // VD01: same millisecond boundaries at 3, 10 and 24 MHz, including exact end
    for (uint64_t hz : { 3000000ull, 10000000ull, 24000000ull }) {
        MotionRouter router;
        RoundlyMotionCapsPayload caps{ kMotionCapsVersion, kMotionCapsFlagPlan | kMotionCapsFlagPointer };
        router.note_peer_caps(MotionPeer::Tap, true, caps);
        router.note_peer_caps(MotionPeer::Render, true, caps);

        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 1u;
        ph.startQpc = 1000u * hz; // 1000 ms in ticks at this frequency
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        const uint64_t now = ph.startQpc + motion_ms_to_qpc(80u, hz);

        // Lead boundary: exactly 5000 ms ahead accepted, one tick more rejected.
        auto phLead = ph;
        phLead.generation = 10u;
        phLead.transitionId = 10u;
        phLead.startQpc = now + motion_ms_to_qpc(5000u, hz);
        MotionRouteDecision d = router.route_plan(phLead, &rec, bytes, now, hz);
        CHECK(d.accepted && d.forward);

        auto phTooFar = phLead;
        phTooFar.generation = 11u;
        phTooFar.transitionId = 11u;
        phTooFar.startQpc = now + motion_ms_to_qpc(5000u, hz) + 1u;
        d = router.route_plan(phTooFar, &rec, bytes, now, hz);
        CHECK(!d.accepted && d.reason == MotionRejectReason::Invalid);

        // Expiry boundary: one tick before deadline accepted, exact deadline expired.
        auto phExp = ph;
        phExp.generation = 12u;
        phExp.transitionId = 12u;
        phExp.startQpc = now;
        const uint64_t deadline = motion_plan_deadline_qpc(phExp, hz);
        CHECK(deadline == now + motion_ms_to_qpc(160u, hz));
        d = router.route_plan(phExp, &rec, bytes, deadline - 1u, hz);
        CHECK(d.accepted);

        auto phEnd = phExp;
        phEnd.generation = 13u;
        phEnd.transitionId = 13u;
        d = router.route_plan(phEnd, &rec, bytes, deadline, hz);
        CHECK(!d.accepted && d.reason == MotionRejectReason::Expired && d.staticFallback);

        // Sampler and scheduler use the same explicit frequency.
        MotionSampler sampler;
        CHECK(sampler.submit(ph, &rec, ph.startQpc, hz));
        MotionSample mid = sampler.sample(ph.startQpc + motion_ms_to_qpc(80u, hz));
        CHECK(approx_eq(mid.progress, 0.5f, 0.01f));
        MotionSample end = sampler.sample(deadline);
        CHECK(!end.active && approx_eq(end.progress, 1.0f));
        CHECK(motion_scheduler_timeout_ms(now, now + motion_ms_to_qpc(8u, hz), true, hz) == 8u);
        CHECK(motion_scheduler_timeout_ms(now, now - 1u, true, hz) == 0u);
    }

    // VD02: distinguish not-ready from incompatible; bounded retries per readiness generation.
    {
        MotionRouter router;
        CHECK(router.should_query_caps(MotionPeer::Render));
        router.note_peer_not_ready(MotionPeer::Render);
        CHECK(router.should_query_caps(MotionPeer::Render));
        router.note_peer_not_ready(MotionPeer::Render);
        CHECK(router.should_query_caps(MotionPeer::Render));
        router.note_peer_not_ready(MotionPeer::Render);
        CHECK(!router.should_query_caps(MotionPeer::Render)); // bounded attempts exhausted
        CHECK(router.peer_caps(MotionPeer::Render).readinessGeneration == 0u);
        router.note_peer_ready(MotionPeer::Render); // late worker readiness signal
        CHECK(router.peer_caps(MotionPeer::Render).readinessGeneration == 1u);
        CHECK(router.should_query_caps(MotionPeer::Render));

        RoundlyMotionCapsPayload renderCaps{ kMotionCapsVersion, kMotionCapsFlagPlan | kMotionCapsFlagPointer };
        RoundlyMotionCapsPayload tapCaps{ kMotionCapsVersion, kMotionCapsFlagPlan | kMotionCapsFlagPointer };
        router.note_peer_caps(MotionPeer::Render, true, renderCaps);
        router.note_peer_caps(MotionPeer::Tap, true, tapCaps);
        CHECK(router.can_forward_plan());
        CHECK(!router.should_query_caps(MotionPeer::Render));

        // Reconnect clears caps and allows renegotiation.
        router.reset_connection();
        CHECK(router.should_query_caps(MotionPeer::Render));
        CHECK(router.should_query_caps(MotionPeer::Tap));

        // Old peer without support: answered Error -> incompatible, readiness signal does not retry.
        RoundlyMotionCapsPayload emptyCaps{};
        router.note_peer_caps(MotionPeer::Render, false, emptyCaps);
        CHECK(!router.should_query_caps(MotionPeer::Render));
        const uint32_t genBefore = router.peer_caps(MotionPeer::Render).readinessGeneration;
        router.note_peer_ready(MotionPeer::Render);
        CHECK(router.peer_caps(MotionPeer::Render).readinessGeneration == genBefore + 1u);
        CHECK(!router.should_query_caps(MotionPeer::Render));
        router.note_peer_not_ready(MotionPeer::Render);
        CHECK(!router.should_query_caps(MotionPeer::Render)); // incompatible stays incompatible
        CHECK(!router.can_forward_plan());
        router.reset_connection();
        CHECK(router.should_query_caps(MotionPeer::Render));
    }

    // VD04: old peer gets only static fallback; delivery failure drops caps until ready.
    {
        MotionRouter router;
        RoundlyMotionCapsPayload caps{ kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        router.note_peer_caps(MotionPeer::Tap, true, caps); // render caps missing (old peer)
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 20u;
        ph.startQpc = 1000u * kMotionQpcHzDefault;
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        const uint64_t now = ph.startQpc + motion_ms_to_qpc(10u);
        MotionRouteDecision d = router.route_plan(ph, &rec, bytes, now);
        CHECK(!d.accepted && d.reason == MotionRejectReason::NoCaps && d.staticFallback);
        RoundlyMotionPointerPayload ptr{};
        ptr.monitorKey = 1001u; ptr.epoch = 1u; ptr.generation = 1u;
        ptr.phase = static_cast<uint32_t>(MotionPointerPhase::Move);
        ptr.xPx = 12.0f; ptr.yPx = 12.0f; ptr.qpc = 1u;
        CHECK(router.route_pointer(ptr).staticFallback);
        RoundlySurfaceStatePayload st{};
        st.monitorKey = 1001u; st.epoch = 1u; st.generation = 1u;
        st.state = static_cast<uint32_t>(SurfaceStateKind::Prepare); st.transitionId = 20u;
        CHECK(router.route_surface_state(st).staticFallback);

        // Two new peers confirm plan, pointer and surface state.
        router.note_peer_caps(MotionPeer::Render, true, caps);
        CHECK(router.can_forward_plan());
        d = router.route_plan(ph, &rec, bytes, now);
        CHECK(d.accepted && d.forward);
        CHECK(router.route_pointer(ptr).accepted);
        CHECK(router.note_surface_prepare(1001u, 1u, 1u, 20u));
        st.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
        CHECK(router.route_surface_state(st).accepted);
        st.state = static_cast<uint32_t>(SurfaceStateKind::Released);
        CHECK(router.route_surface_state(st).accepted);

        // Delivery failure to render: static fallback, then recovery on readiness + caps.
        router.note_delivery_failure(MotionPeer::Render);
        CHECK(!router.can_forward_plan());
        auto ph2 = ph;
        ph2.generation = 2u;
        ph2.transitionId = 21u;
        d = router.route_plan(ph2, &rec, bytes, now);
        CHECK(!d.accepted && d.reason == MotionRejectReason::NoCaps && d.staticFallback);
        CHECK(!router.should_query_caps(MotionPeer::Render));
        router.note_peer_ready(MotionPeer::Render);
        CHECK(router.should_query_caps(MotionPeer::Render));
        router.note_peer_caps(MotionPeer::Render, true, caps);
        CHECK(router.can_forward_plan());
        d = router.route_plan(ph2, &rec, bytes, now);
        CHECK(d.accepted && d.forward);
    }

    // Ready/Failed reach TAP even when render caps were dropped by a transient delivery timeout.
    {
        MotionRouter router;
        RoundlyMotionCapsPayload caps{ kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        router.note_peer_caps(MotionPeer::Tap, true, caps);
        router.note_peer_caps(MotionPeer::Render, true, caps);
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 30u;
        ph.startQpc = 1000u * kMotionQpcHzDefault;
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        const uint64_t now = ph.startQpc + motion_ms_to_qpc(10u);
        CHECK(router.route_plan(ph, &rec, bytes, now).accepted);
        RoundlySurfaceStatePayload prep{};
        prep.monitorKey = 1001u; prep.epoch = 1u; prep.generation = 1u;
        prep.state = static_cast<uint32_t>(SurfaceStateKind::Prepare); prep.transitionId = 30u;
        CHECK(router.route_surface_state(prep, now).accepted);
        router.note_delivery_failure(MotionPeer::Render);
        RoundlySurfaceStatePayload ready = prep;
        ready.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
        const MotionRouteDecision readyDecision =
            router.route_surface_state(ready, now + motion_ms_to_qpc(5u));
        CHECK(readyDecision.accepted && readyDecision.forward);
        RoundlySurfaceStatePayload prep2 = prep;
        prep2.generation = 2u; prep2.transitionId = 31u;
        const MotionRouteDecision prepDecision = router.route_surface_state(prep2, now);
        CHECK(!prepDecision.accepted && prepDecision.reason == MotionRejectReason::NoCaps && prepDecision.staticFallback);
    }

    // VD05: wake evicted by queue overflow re-arms; latest coordinate delivered once.
    {
        MotionPointerMailbox mb;
        RoundlyMotionPointerPayload p{};
        p.monitorKey = 1001u;
        p.epoch = 1u;
        p.generation = 1u;
        p.phase = static_cast<uint32_t>(MotionPointerPhase::Move);
        p.xPx = 10.0f; p.yPx = 20.0f; p.qpc = 1u;
        CHECK(mb.post(p));
        CHECK(mb.wake_count() == 1u);
        p.xPx = 15.0f; p.qpc = 2u;
        CHECK(!mb.post(p)); // coalesced while wake queued
        // Simulate dispatch queue overflow evicting the wake item.
        CHECK(mb.rearm_wake(1001u));
        p.xPx = 25.0f; p.qpc = 3u;
        CHECK(mb.post(p)); // new wake after re-arm
        CHECK(mb.wake_count() == 2u);
        RoundlyMotionPointerPayload out{};
        CHECK(mb.take_latest(1001u, out));
        CHECK(approx_eq(out.xPx, 25.0f) && out.qpc == 3u);
        CHECK(!mb.take_latest(1001u, out)); // delivered exactly once
        CHECK(!mb.rearm_wake(1001u)); // nothing pending to wake
    }

    // VD06: far deadline, overdue frame, uint64 limit, inactive mode, overflow-safe late check.
    {
        const uint64_t hz = kMotionQpcHzDefault;
        const uint64_t now = 1000000u;
        const uint64_t maxU = std::numeric_limits<uint64_t>::max();
        const uint64_t refresh = motion_ms_to_qpc(8u, hz);

        CHECK(motion_scheduler_timeout_ms(now, maxU, false, hz) == kMotionSchedulerInfiniteTimeoutMs);
        CHECK(motion_scheduler_timeout_ms(now, maxU, true, hz) == kMotionSchedulerInfiniteTimeoutMs - 1u);
        CHECK(motion_scheduler_next_deadline(now, maxU, true, hz, 8u) == maxU);
        CHECK(motion_scheduler_next_deadline(maxU, maxU - 1u, true, hz, 8u) == maxU);
        CHECK(motion_scheduler_next_deadline(maxU, 0u, true, hz, 8u) == maxU);
        CHECK(motion_scheduler_next_deadline(now, maxU, false, hz, 8u) == 0u);

        const uint64_t overdue = now - 3u * refresh;
        CHECK(motion_scheduler_timeout_ms(now, overdue, true, hz) == 0u);
        CHECK(motion_scheduler_next_deadline(now, overdue, true, hz, 8u) == now + refresh);
        CHECK(motion_scheduler_skipped_missed_tick(now, now - refresh, hz, 8u));
        CHECK(!motion_scheduler_skipped_missed_tick(now, now, hz, 8u));
        CHECK(!motion_scheduler_skipped_missed_tick(now, now + refresh, hz, 8u));

        // Near uint64 max: late computation must not overflow.
        CHECK(motion_scheduler_skipped_missed_tick(maxU, maxU - refresh, hz, 8u));
        CHECK(!motion_scheduler_skipped_missed_tick(maxU, maxU - refresh + 1u, hz, 8u));
        CHECK(!motion_scheduler_skipped_missed_tick(maxU, maxU, hz, 8u));
    }

    // R11: crossfade decision respects system motion/accessibility constraints.
    {
        CHECK(motion_crossfade_allowed(true, false, false));
        CHECK(!motion_crossfade_allowed(false, false, false));
        CHECK(!motion_crossfade_allowed(true, true, false));
        CHECK(!motion_crossfade_allowed(true, false, true));
        CHECK(motion_crossfade_should_complete(false, false, false, true, true, 10u, 300u));
        CHECK(motion_crossfade_should_complete(true, false, false, true, true, 10u, 300u) == false);
        CHECK(motion_crossfade_should_complete(true, false, false, true, true, 300u, 300u));
        CHECK(motion_crossfade_should_complete(true, true, false, true, true, 10u, 300u));
        CHECK(motion_crossfade_should_complete(true, false, true, true, true, 10u, 300u));
        CHECK(motion_crossfade_should_complete(true, false, false, false, true, 10u, 300u));
        CHECK(motion_crossfade_should_complete(true, false, false, true, false, 10u, 300u));
    }

    // R12: repeated effective style does not push SetConfig; style changes do.
    {
        RoundlyConfigSnapshot cfg = make_default_config();
        StateSignals desktop{};
        EffectiveConfig effA = resolve_effective_config(cfg, desktop);
        CHECK(effective_config_push_needed(false, effA, effA));
        CHECK(!effective_config_push_needed(true, effA, effA)); // repeated signal, same style
        EffectiveConfig effMat = effA;
        effMat.material.tintR += 0.01f;
        CHECK(effective_config_push_needed(true, effA, effMat));
        EffectiveConfig effLay = effA;
        effLay.layout.islandGap += 1.0f;
        CHECK(effective_config_push_needed(true, effA, effLay));
        EffectiveConfig effEnabled = effA;
        effEnabled.enabled = !effA.enabled;
        CHECK(effective_config_push_needed(true, effA, effEnabled));

        RoundlyConfigSnapshot cfg2 = cfg;
        CHECK(config_snapshots_style_equal(cfg, cfg2));
        CHECK(config_snapshot_push_needed(false, cfg, cfg2));
        CHECK(!config_snapshot_push_needed(true, cfg, cfg2));
        cfg2.baseMaterial.tintR += 0.01f;
        CHECK(!config_snapshots_style_equal(cfg, cfg2));
        CHECK(config_snapshot_push_needed(true, cfg, cfg2));
        RoundlyConfigSnapshot cfg3 = cfg;
        cfg3.activePresetIndex ^= 1u;
        CHECK(config_snapshot_push_needed(true, cfg, cfg3));
    }

    // FIX-LIVE-2: TAP attach/reattach must force SetConfig even after a prior push,
    // while repeated state signals without a style change stay deduped.
    {
        ConfigPushGate gate;
        RoundlyConfigSnapshot effective = make_default_config();
        effective.enabled = 1u;
        CHECK(gate.should_push(effective));
        gate.mark_pushed(effective);
        CHECK(!gate.should_push(effective)); // repeated signal, same style

        // TAP attach transition / Hello reattach resets the dedupe gate.
        gate.reset_for_attach();
        CHECK(!gate.hasPushed);
        CHECK(gate.should_push(effective));
        gate.mark_pushed(effective);
        CHECK(!gate.should_push(effective));

        // A real style change still pushes without attach.
        RoundlyConfigSnapshot changed = effective;
        changed.baseMaterial.tintR += 0.01f;
        CHECK(gate.should_push(changed));
        gate.mark_pushed(changed);
        CHECK(!gate.should_push(changed));

        // Second attach after another push must push again.
        gate.reset_for_attach();
        CHECK(gate.should_push(changed));
    }
}


void test_v13_motion_fifo_and_router() {
    std::printf("[TEST] v1.3 motion FIFO mailbox, router pointer/press, surface timeout...\n");
    const uint64_t hz = kMotionQpcHzDefault;
    auto ms = [hz](uint32_t v) { return motion_ms_to_qpc(v, hz); };
    auto make_ptr = [](uint32_t mon, uint32_t ep, uint32_t gen, MotionPointerPhase ph, float x, float y, uint64_t qpc) {
        RoundlyMotionPointerPayload p{};
        p.monitorKey = mon;
        p.epoch = ep;
        p.generation = gen;
        p.phase = static_cast<uint32_t>(ph);
        p.xPx = x;
        p.yPx = y;
        p.qpc = qpc;
        return p;
    };

    // FIFO: only adjacent Move for same monitor/epoch/generation coalesces; barriers stay in order.
    {
        MotionPointerMailbox mb;
        const uint64_t t0 = 1000000u;
        CHECK(mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Move, 10.0f, 20.0f, t0)));
        CHECK(!mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Move, 15.0f, 25.0f, t0 + 10u)));
        CHECK(mb.pending_count(1u) == 1u);
        mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Down, 15.0f, 25.0f, t0 + 20u));
        mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Move, 16.0f, 26.0f, t0 + 30u));
        mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Up, 16.0f, 26.0f, t0 + 40u));
        mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Move, 17.0f, 27.0f, t0 + 50u));
        mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Move, 18.0f, 28.0f, t0 + 60u));
        CHECK(mb.pending_count(1u) == 5u);
        mb.post(make_ptr(1u, 1u, 2u, MotionPointerPhase::Move, 19.0f, 29.0f, t0 + 70u));
        mb.post(make_ptr(1u, 1u, 2u, MotionPointerPhase::Move, 20.0f, 30.0f, t0 + 80u));
        CHECK(mb.pending_count(1u) == 6u);
        RoundlyMotionPointerPayload batch[8]{};
        CHECK(mb.take_batch(1u, batch, 8u) == 6u);
        CHECK(static_cast<MotionPointerPhase>(batch[0].phase) == MotionPointerPhase::Move && approx_eq(batch[0].xPx, 15.0f));
        CHECK(static_cast<MotionPointerPhase>(batch[1].phase) == MotionPointerPhase::Down);
        CHECK(static_cast<MotionPointerPhase>(batch[2].phase) == MotionPointerPhase::Move && approx_eq(batch[2].xPx, 16.0f));
        CHECK(static_cast<MotionPointerPhase>(batch[3].phase) == MotionPointerPhase::Up);
        CHECK(static_cast<MotionPointerPhase>(batch[4].phase) == MotionPointerPhase::Move && approx_eq(batch[4].xPx, 18.0f));
        CHECK(static_cast<MotionPointerPhase>(batch[5].phase) == MotionPointerPhase::Move && approx_eq(batch[5].xPx, 20.0f) && batch[5].generation == 2u);
        CHECK(!mb.has_pending(1u));
        CHECK(mb.wake_count() == 1u);
    }

    // One wake drains up to 8 FIFO events; remainder stays pending; two monitors are independent.
    {
        MotionPointerMailbox mb;
        const uint64_t t0 = 2000000u;
        for (int i = 0; i < 10; ++i) {
            const auto ph = (i % 2 == 0) ? MotionPointerPhase::Down : MotionPointerPhase::Up;
            CHECK(!mb.post(make_ptr(100u, 1u, 1u, ph, 10.0f + static_cast<float>(i), 20.0f, t0 + static_cast<uint64_t>(i) * 10u)) || i == 0);
        }
        CHECK(mb.pending_count(100u) == 10u);
        CHECK(mb.wake_count() == 1u);
        RoundlyMotionPointerPayload batch[8]{};
        CHECK(mb.take_batch(100u, batch, 8u) == 8u);
        CHECK(static_cast<MotionPointerPhase>(batch[0].phase) == MotionPointerPhase::Down);
        CHECK(static_cast<MotionPointerPhase>(batch[7].phase) == MotionPointerPhase::Up);
        CHECK(mb.has_pending(100u));
        CHECK(mb.pending_count(100u) == 2u);
        CHECK(mb.take_batch(100u, batch, 8u) == 2u);
        CHECK(!mb.has_pending(100u));
        CHECK(mb.post(make_ptr(100u, 1u, 1u, MotionPointerPhase::Move, 1.0f, 1.0f, t0 + 100u)));
        CHECK(mb.post(make_ptr(200u, 1u, 1u, MotionPointerPhase::Move, 2.0f, 2.0f, t0 + 101u)));
        CHECK(mb.pending_monitor_count() == 2u);
        mb.drop_monitor(100u);
        CHECK(!mb.has_pending(100u));
        CHECK(mb.has_pending(200u));
        mb.stop();
        CHECK(mb.stopped());
        CHECK(!mb.post(make_ptr(200u, 1u, 1u, MotionPointerPhase::Move, 3.0f, 3.0f, t0 + 102u)));
        CHECK(mb.pending_monitor_count() == 0u);
        mb.reset();
        CHECK(!mb.stopped());
        CHECK(mb.post(make_ptr(200u, 1u, 1u, MotionPointerPhase::Move, 4.0f, 4.0f, t0 + 103u)));
        mb.reset();
        // Reconnect: old Down is not carried into the new session.
        CHECK(mb.post(make_ptr(300u, 1u, 1u, MotionPointerPhase::Down, 5.0f, 5.0f, t0 + 200u)));
        mb.reset();
        CHECK(!mb.has_pending(300u));
        CHECK(mb.post(make_ptr(300u, 2u, 1u, MotionPointerPhase::Move, 6.0f, 6.0f, t0 + 201u)));
        RoundlyMotionPointerPayload out{};
        CHECK(mb.take_batch(300u, &out, 1u) == 1u);
        CHECK(static_cast<MotionPointerPhase>(out.phase) == MotionPointerPhase::Move && out.epoch == 2u);

        // Wake race: remainder keeps wake armed (no duplicate wake from a new post);
        // evicted wake re-arms once and next post arms exactly one new wake.
        MotionPointerMailbox race;
        const uint64_t r0 = 2500000u;
        for (int i = 0; i < 10; ++i) {
            const auto ph = (i % 2 == 0) ? MotionPointerPhase::Down : MotionPointerPhase::Up;
            race.post(make_ptr(7u, 1u, 1u, ph, 1.0f, 1.0f, r0 + static_cast<uint64_t>(i)));
        }
        CHECK(race.wake_count() == 1u);
        RoundlyMotionPointerPayload b8[8]{};
        CHECK(race.take_batch(7u, b8, 8u) == 8u);
        CHECK(race.has_pending(7u));
        CHECK(race.pending_count(7u) == 2u);
        CHECK(!race.post(make_ptr(7u, 1u, 1u, MotionPointerPhase::Move, 2.0f, 2.0f, r0 + 20u)));
        CHECK(race.wake_count() == 1u);
        CHECK(race.pending_count(7u) == 3u);
        CHECK(race.take_batch(7u, b8, 8u) == 3u);
        CHECK(!race.has_pending(7u));
        CHECK(race.post(make_ptr(7u, 1u, 1u, MotionPointerPhase::Down, 3.0f, 3.0f, r0 + 30u)));
        CHECK(race.wake_count() == 2u);
        CHECK(race.rearm_wake(7u)); // queued wake item evicted
        CHECK(race.post(make_ptr(7u, 1u, 1u, MotionPointerPhase::Up, 3.0f, 3.0f, r0 + 31u)));
        CHECK(race.wake_count() == 3u);
        CHECK(race.take_batch(7u, b8, 8u) == 2u);
        CHECK(static_cast<MotionPointerPhase>(b8[0].phase) == MotionPointerPhase::Down);
        CHECK(static_cast<MotionPointerPhase>(b8[1].phase) == MotionPointerPhase::Up);
    }

    // Overflow: 32 phases per monitor; drop an intermediate Move, else clear with guaranteed Cancel and wait for Down.
    {
        MotionPointerMailbox mb;
        const uint64_t t0 = 3000000u;
        for (int i = 0; i < 15; ++i) {
            mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Down, 1.0f, 1.0f, t0 + static_cast<uint64_t>(i) * 4u));
            mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Up, 1.0f, 1.0f, t0 + static_cast<uint64_t>(i) * 4u + 1u));
        }
        mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Move, 5.0f, 5.0f, t0 + 200u));
        mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Down, 6.0f, 6.0f, t0 + 210u));
        CHECK(mb.pending_count(1u) == 32u);
        CHECK(!mb.post(make_ptr(1u, 1u, 1u, MotionPointerPhase::Move, 7.0f, 7.0f, t0 + 220u)));
        CHECK(mb.pending_count(1u) == 32u);
        CHECK(!mb.awaiting_down(1u));
        bool sawOldMove = false;
        bool sawLastMove = false;
        for (int i = 0; i < 4; ++i) {
            RoundlyMotionPointerPayload batch[8]{};
            const uint32_t n = mb.take_batch(1u, batch, 8u);
            for (uint32_t j = 0; j < n; ++j) {
                if (static_cast<MotionPointerPhase>(batch[j].phase) == MotionPointerPhase::Move) {
                    if (approx_eq(batch[j].xPx, 5.0f)) sawOldMove = true;
                    if (approx_eq(batch[j].xPx, 7.0f)) sawLastMove = true;
                }
            }
        }
        CHECK(!sawOldMove);
        CHECK(sawLastMove);
        CHECK(!mb.has_pending(1u));

        MotionPointerMailbox mb2;
        for (int i = 0; i < 16; ++i) {
            mb2.post(make_ptr(2u, 1u, 1u, MotionPointerPhase::Down, 1.0f, 1.0f, t0 + static_cast<uint64_t>(i) * 4u));
            mb2.post(make_ptr(2u, 1u, 1u, MotionPointerPhase::Up, 1.0f, 1.0f, t0 + static_cast<uint64_t>(i) * 4u + 1u));
        }
        CHECK(mb2.pending_count(2u) == 32u);
        // Simulate evicted wake then overflow without any Move: must clear and guarantee Cancel + arm wake.
        CHECK(mb2.rearm_wake(2u));
        CHECK(mb2.post(make_ptr(2u, 1u, 1u, MotionPointerPhase::Move, 8.0f, 8.0f, t0 + 300u)));
        CHECK(mb2.awaiting_down(2u));
        CHECK(mb2.pending_count(2u) == 1u);
        CHECK(mb2.wake_count() == 2u);
        RoundlyMotionPointerPayload c{};
        CHECK(mb2.take_batch(2u, &c, 1u) == 1u);
        CHECK(static_cast<MotionPointerPhase>(c.phase) == MotionPointerPhase::Cancel);
        // While awaiting Down, other phases are ignored; a new Down is accepted.
        CHECK(!mb2.post(make_ptr(2u, 1u, 1u, MotionPointerPhase::Up, 9.0f, 9.0f, t0 + 310u)));
        CHECK(!mb2.post(make_ptr(2u, 1u, 1u, MotionPointerPhase::Move, 9.0f, 9.0f, t0 + 311u)));
        CHECK(!mb2.has_pending(2u));
        CHECK(mb2.post(make_ptr(2u, 1u, 1u, MotionPointerPhase::Down, 10.0f, 10.0f, t0 + 320u)));
        CHECK(!mb2.awaiting_down(2u));
        RoundlyMotionPointerPayload d{};
        CHECK(mb2.take_batch(2u, &d, 1u) == 1u);
        CHECK(static_cast<MotionPointerPhase>(d.phase) == MotionPointerPhase::Down);
    }

    // Router pointer rules: initial static pair, stale QPC, future generation, press reset, mixed peers.
    {
        MotionRouter router;
        const RoundlyMotionCapsPayload all{ kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        const RoundlyMotionCapsPayload planOnly{ kMotionCapsVersion, kMotionCapsFlagPlan | kMotionCapsFlagSurface };
        router.note_peer_caps(MotionPeer::Tap, true, all);
        router.note_peer_caps(MotionPeer::Render, true, planOnly);
        CHECK(router.can_forward_plan());
        CHECK(!router.can_forward_pointer());
        auto p0 = make_ptr(1001u, 1u, 1u, MotionPointerPhase::Move, 10.0f, 10.0f, 5000u);
        MotionRouteDecision d = router.route_pointer(p0);
        CHECK(!d.accepted && d.reason == MotionRejectReason::NoCaps && d.staticFallback);
        router.note_peer_caps(MotionPeer::Render, true, all);
        CHECK(router.can_forward_pointer());

        // Static layout: valid initial pointer pair before any plan.
        d = router.route_pointer(p0);
        CHECK(d.accepted && d.forward);
        CHECK(router.has_monitor(1001u));
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 1u, MotionPointerPhase::Move, 11.0f, 11.0f, 4999u)).reason == MotionRejectReason::StaleQpc);
        auto pDown = make_ptr(1001u, 1u, 1u, MotionPointerPhase::Down, 11.0f, 11.0f, 5000u);
        CHECK(router.route_pointer(pDown).accepted);
        CHECK(router.monitor_state(1001u).pressActive);

        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 1u;
        ph.startQpc = 5000u;
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 10.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        const uint64_t now = ph.startQpc + ms(10u);
        d = router.route_plan(ph, &rec, bytes, now, hz);
        CHECK(d.accepted && d.forward);
        CHECK(router.monitor_state(1001u).pressActive); // same generation plan keeps press

        // Future generation/epoch pointer is not applied to the old surface.
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 2u, MotionPointerPhase::Move, 12.0f, 12.0f, now + 1u)).reason ==
              MotionRejectReason::FutureGeneration);
        CHECK(router.route_pointer(make_ptr(1001u, 2u, 1u, MotionPointerPhase::Move, 12.0f, 12.0f, now + 2u)).reason ==
              MotionRejectReason::FutureEpoch);

        // New generation plan confirms new generation and resets press; old Up is rejected.
        ph.generation = 2u;
        ph.transitionId = 2u;
        ph.startQpc = now;
        CHECK(router.route_plan(ph, &rec, bytes, now, hz).accepted);
        CHECK(!router.monitor_state(1001u).pressActive);
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 1u, MotionPointerPhase::Up, 11.0f, 11.0f, now + 3u)).reason ==
              MotionRejectReason::StaleGeneration);
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 2u, MotionPointerPhase::Move, 12.0f, 12.0f, now + 4u)).accepted);
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 2u, MotionPointerPhase::Up, 12.0f, 12.0f, now + 5u)).reason ==
              MotionRejectReason::StalePress); // Up without accepted Down is never applied
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 2u, MotionPointerPhase::Down, 12.0f, 12.0f, now + 6u)).accepted);
        CHECK(router.monitor_state(1001u).pressActive);
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 2u, MotionPointerPhase::Up, 12.0f, 12.0f, now + 7u)).accepted);
        CHECK(!router.monitor_state(1001u).pressActive);

        // Reconnect resets pointer/press tracking without losing the in-use surface guard.
        router.reset_connection();
        CHECK(!router.route_pointer(make_ptr(1001u, 1u, 2u, MotionPointerPhase::Up, 12.0f, 12.0f, now + 8u)).accepted);
        router.note_peer_caps(MotionPeer::Tap, true, all);
        router.note_peer_caps(MotionPeer::Render, true, all);
        CHECK(router.route_pointer(make_ptr(1001u, 2u, 1u, MotionPointerPhase::Move, 13.0f, 13.0f, now + 9u)).accepted);

        // New epoch plan resets press and confirms epoch; old epoch pointer rejected.
        ph.epoch = 2u;
        ph.generation = 1u;
        ph.transitionId = 3u;
        ph.startQpc = now + 10u;
        CHECK(router.route_plan(ph, &rec, bytes, now + 10u, hz).accepted);
        CHECK(router.route_pointer(make_ptr(1001u, 1u, 2u, MotionPointerPhase::Move, 13.0f, 13.0f, now + 11u)).reason ==
              MotionRejectReason::StaleEpoch);
        CHECK(router.route_pointer(make_ptr(1001u, 2u, 1u, MotionPointerPhase::Down, 13.0f, 13.0f, now + 12u)).accepted);
        CHECK(router.route_pointer(make_ptr(1001u, 2u, 1u, MotionPointerPhase::Leave, 0.0f, 0.0f, now + 13u)).accepted);
        CHECK(!router.monitor_state(1001u).pressActive);
    }

    // Surface state: 500 ms prepare timeout, late Ready rejected, retired surface release keeps new surface.
    {
        MotionRouter router;
        const RoundlyMotionCapsPayload all{ kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        router.note_peer_caps(MotionPeer::Tap, true, all);
        router.note_peer_caps(MotionPeer::Render, true, all);
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1001u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 50u;
        ph.startQpc = 1000u * hz;
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        const uint64_t t0 = ph.startQpc + ms(10u);
        CHECK(router.route_plan(ph, &rec, bytes, t0, hz).accepted);

        RoundlySurfaceStatePayload st{};
        st.monitorKey = 1001u;
        st.epoch = 1u;
        st.generation = 1u;
        st.transitionId = 50u;
        st.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
        CHECK(router.note_surface_prepare(1001u, 1u, 1u, 50u, t0));
        st.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
        // Ready before first frame invalid flag is tested via source_switch; router accepts valid Ready before timeout.
        MotionRouteDecision d = router.route_surface_state(st, t0 + ms(499u), hz);
        CHECK(d.accepted && d.forward);
        CHECK(router.monitor_state(1001u).readyTransitionId == 50u && router.monitor_state(1001u).surfaceInUse);

        // New plan closes old plan progression but keeps active surface identity.
        auto ph2 = ph;
        ph2.generation = 2u;
        ph2.transitionId = 60u;
        ph2.startQpc = t0 + ms(500u);
        CHECK(router.route_plan(ph2, &rec, bytes, t0 + ms(500u), hz).accepted);
        CHECK(router.monitor_state(1001u).readyTransitionId == 50u);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(!router.monitor_state(1001u).surfaceReady);

        // Prepare timeout at 500 ms: late Ready rejected, old T1/surface remains.
        CHECK(router.note_surface_prepare(1001u, 1u, 2u, 60u, t0 + ms(500u)));
        st.generation = 2u;
        st.transitionId = 60u;
        st.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
        d = router.route_surface_state(st, t0 + ms(500u) + ms(500u), hz);
        CHECK(!d.accepted && d.reason == MotionRejectReason::PrepareTimeout);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(router.monitor_state(1001u).readyTransitionId == 50u);

        // Failed during prepare keeps old source; late Ready rejected.
        CHECK(router.note_surface_prepare(1001u, 1u, 2u, 60u, t0 + ms(1001u)));
        RoundlySurfaceStatePayload failed = st;
        failed.state = static_cast<uint32_t>(SurfaceStateKind::Failed);
        CHECK(router.route_surface_state(failed, t0 + ms(1002u), hz).accepted);
        CHECK(!router.monitor_state(1001u).hasPreparedSurface);
        CHECK(router.monitor_state(1001u).readyTransitionId == 50u);
        CHECK(router.route_surface_state(st, t0 + ms(1003u), hz).reason == MotionRejectReason::SurfaceNotPrepared);

        // New surface Ready retires old surface 50; Released 50 frees old only, not just-shown 60.
        CHECK(router.note_surface_prepare(1001u, 1u, 2u, 60u, t0 + ms(1100u)));
        CHECK(router.route_surface_state(st, t0 + ms(1200u), hz).accepted);
        CHECK(router.monitor_state(1001u).readyTransitionId == 60u);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        RoundlySurfaceStatePayload releasedOld = st;
        releasedOld.transitionId = 50u;
        releasedOld.state = static_cast<uint32_t>(SurfaceStateKind::Released);
        const MotionRouteDecision releasedOldDecision =
            router.route_surface_state(releasedOld, t0 + ms(1300u), hz);
        CHECK(releasedOldDecision.accepted);
        CHECK(!releasedOldDecision.forward); // superseded release is daemon cleanup, not a render message
        CHECK(router.can_release_surface(1001u, 50u));
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(router.monitor_state(1001u).readyTransitionId == 60u);
        CHECK(!router.can_release_surface(1001u, 60u));
        RoundlySurfaceStatePayload releasedNew = st;
        releasedNew.state = static_cast<uint32_t>(SurfaceStateKind::Released);
        CHECK(router.route_surface_state(releasedNew, t0 + ms(1400u), hz).accepted);
        CHECK(router.can_release_surface(1001u, 60u));
        MotionRouteDecision duplicateReleasedNew = router.route_surface_state(releasedNew, t0 + ms(1401u), hz);
        CHECK(duplicateReleasedNew.accepted && !duplicateReleasedNew.forward);
    }
}

void test_v13_motion_timeline_and_local() {
    std::printf("[TEST] v1.3 motion timeline curves, sampler presence/stagger, local pointer helper...\n");
    const uint64_t hz = kMotionQpcHzDefault;
    auto ms = [hz](uint32_t v) { return motion_ms_to_qpc(v, hz); };

    // Unified curves and QPC progress with delay.
    CHECK(approx_eq(motion_ease_smoothstep(0.0f), 0.0f));
    CHECK(approx_eq(motion_ease_smoothstep(0.5f), 0.5f));
    CHECK(approx_eq(motion_ease_smoothstep(1.0f), 1.0f));
    CHECK(approx_eq(motion_ease_smoothstep(0.25f), 0.25f * 0.25f * (3.0f - 0.5f)));
    CHECK(approx_eq(motion_ease_out_cubic(0.5f), 0.875f));
    CHECK(approx_eq(motion_qpc_progress(1000u + 500000u, 1000u, 0u, 1000000u), 0.5f));
    CHECK(motion_qpc_progress(1000u, 1000u, 0u, 1000000u) == 0.0f);
    CHECK(motion_qpc_progress(1000u + 1000000u, 1000u, 0u, 1000000u) == 1.0f);
    CHECK(approx_eq(motion_qpc_progress(1000u + 500000u, 1000u, 250000u, 1000000u), 0.25f));
    CHECK(motion_qpc_progress(1000u + 100000u, 1000u, 250000u, 1000000u) == 0.0f);
    // Unified QPC scale at real 3/10/24 MHz frequencies (exact endpoint, no ms rounding drift).
    for (uint64_t freq : { 3000000ull, 10000000ull, 24000000ull }) {
        const uint64_t start = 12345u;
        const uint64_t dur = motion_ms_to_qpc(160u, freq);
        CHECK(approx_eq(motion_qpc_progress(start + dur / 2u, start, 0u, dur), 0.5f, 1e-3f));
        CHECK(motion_qpc_progress(start + dur, start, 0u, dur) == 1.0f);
        CHECK(motion_qpc_progress(start - 1u, start, 0u, dur) == 0.0f);
        MotionSampler freqSampler;
        RoundlyMotionPlanHeader fh{};
        fh.monitorKey = 1u;
        fh.epoch = 1u;
        fh.generation = 1u;
        fh.durationMs = 160u;
        fh.count = 1u;
        fh.transitionId = 1u;
        fh.startQpc = start;
        RoundlyMotionPlanRecord fr{};
        fr.token = 1u;
        fr.role = static_cast<uint32_t>(MotionRole::AppButton);
        fr.action = static_cast<uint32_t>(MotionAction::Move);
        fr.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        fr.to = RoundlyShapeRect{ 0.0f, 80.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        CHECK(freqSampler.submit(fh, &fr, start, freq));
        CHECK(freqSampler.next_deadline_qpc() == start + dur);
        CHECK(approx_eq(freqSampler.sample(start + dur / 2u).progress, 0.5f, 1e-3f));
        CHECK(!freqSampler.active(start + dur));
    }

    RoundlyShapeRect full{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
    RoundlyShapeRect wide{ 0.0f, 0.0f, 96.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
    RoundlyShapeRect scaled = full;
    scaled.x = 24.0f - 24.0f * kMotionBackdropScaleFrom;
    scaled.y = 24.0f - 24.0f * kMotionBackdropScaleFrom;
    scaled.w = 48.0f * kMotionBackdropScaleFrom;
    scaled.h = 48.0f * kMotionBackdropScaleFrom;
    scaled.cornerRadius = 24.0f * kMotionBackdropScaleFrom;

    // Action timing and curves.
    CHECK(motion_record_duration_ms(static_cast<uint32_t>(MotionAction::Appear), full, full, 160u) == 160u);
    CHECK(motion_record_duration_ms(static_cast<uint32_t>(MotionAction::Remove), full, full, 160u) == 90u);
    CHECK(motion_record_duration_ms(static_cast<uint32_t>(MotionAction::Move), full, wide, 100u) == 100u);
    CHECK(motion_record_duration_ms(static_cast<uint32_t>(MotionAction::Morph), full, wide, 160u) == 200u);
    CHECK(motion_record_duration_ms(static_cast<uint32_t>(MotionAction::Morph), wide, full, 160u) == 160u);
    CHECK(motion_record_duration_ms(static_cast<uint32_t>(MotionAction::Dissolve), full, wide, 160u) == 160u);
    CHECK(motion_record_curve(static_cast<uint32_t>(MotionAction::Appear), full, full) == MotionCurve::EaseOutCubic);
    CHECK(motion_record_curve(static_cast<uint32_t>(MotionAction::Remove), full, full) == MotionCurve::Smoothstep);
    CHECK(motion_record_curve(static_cast<uint32_t>(MotionAction::Move), full, wide) == MotionCurve::EaseOutCubic);
    CHECK(motion_record_curve(static_cast<uint32_t>(MotionAction::Morph), full, wide) == MotionCurve::EaseOutCubic);
    CHECK(motion_record_curve(static_cast<uint32_t>(MotionAction::Morph), wide, full) == MotionCurve::Smoothstep);
    CHECK(motion_record_curve(static_cast<uint32_t>(MotionAction::Dissolve), full, wide) == MotionCurve::Smoothstep);
    CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Appear), 0u, scaled, full) == 0u);
    CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Appear), 1u, scaled, full) == 20u);
    CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Appear), 3u, scaled, full) == 60u);
    CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Appear), 4u, scaled, full) == 72u);
    CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Appear), 10u, scaled, full) == 72u);
    CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Appear), 2u, full, full) == 0u);
    CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Move), 5u, full, wide) == 0u);

    // Appear: p = E(t), stagger delay 20 ms capped at 72 ms, full duration = max(delay + duration).
    {
        MotionSampler sm;
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 2u;
        ph.transitionId = 7u;
        ph.startQpc = 1000000u;
        RoundlyMotionPlanRecord recs[2]{};
        recs[0].token = 11u;
        recs[0].role = static_cast<uint32_t>(MotionRole::AppButton);
        recs[0].action = static_cast<uint32_t>(MotionAction::Appear);
        recs[0].from = scaled;
        recs[0].to = full;
        recs[1] = recs[0];
        recs[1].token = 12u;
        recs[1].to.x = 60.0f;
        recs[1].from.x = 60.0f + (24.0f - 24.0f * kMotionBackdropScaleFrom);
        CHECK(motion_plan_deadline_with_records_qpc(ph, recs, 2u, hz) == ph.startQpc + ms(180u));
        CHECK(sm.submit(ph, recs, ph.startQpc, hz));
        MotionSample s0 = sm.sample(ph.startQpc);
        CHECK(approx_eq(s0.shapes[0].presence, 0.0f) && approx_eq(s0.shapes[1].presence, 0.0f));
        CHECK(s0.shapes[0].delayMs == 0u && s0.shapes[1].delayMs == 20u);
        CHECK(approx_eq(s0.shapes[0].shape.x, scaled.x));
        MotionSample s80 = sm.sample(ph.startQpc + ms(80u));
        CHECK(approx_eq(s80.shapes[0].progress, 0.5f, 1e-3f));
        CHECK(approx_eq(s80.shapes[0].presence, motion_ease_out_cubic(0.5f), 1e-3f));
        CHECK(approx_eq(s80.shapes[1].progress, 0.375f, 1e-3f));
        CHECK(approx_eq(s80.shapes[1].presence, motion_ease_out_cubic(0.375f), 1e-3f));
        MotionSample s160 = sm.sample(ph.startQpc + ms(160u));
        CHECK(s160.shapes[0].shape.x == full.x && s160.shapes[0].shape.w == full.w);
        CHECK(s160.shapes[0].presence == 1.0f);
        CHECK(s160.shapes[1].presence < 1.0f);
        CHECK(s160.active);
        MotionSample s180 = sm.sample(ph.startQpc + ms(180u));
        CHECK(!s180.active);
        CHECK(s180.shapes[1].shape.x == recs[1].to.x && s180.shapes[1].shape.w == recs[1].to.w);
        CHECK(s180.shapes[1].presence == 1.0f);
        CHECK(approx_eq(s180.progress, 1.0f));
        // Already shown glyph (from == to): no stagger delay.
        RoundlyMotionPlanRecord shown = recs[1];
        shown.from = shown.to;
        CHECK(motion_record_delay_ms(static_cast<uint32_t>(MotionAction::Appear), 3u, shown.from, shown.to) == 0u);
    }

    // Remove: 90 ms, p = 1 - S(t), exact endpoint.
    {
        MotionSampler sm;
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 8u;
        ph.startQpc = 2000000u;
        RoundlyMotionPlanRecord rec{};
        rec.token = 21u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Remove);
        rec.from = full;
        rec.to = scaled;
        CHECK(sm.submit(ph, &rec, ph.startQpc, hz));
        CHECK(sm.next_deadline_qpc() == ph.startQpc + ms(90u));
        MotionSample s45 = sm.sample(ph.startQpc + ms(45u));
        CHECK(approx_eq(s45.shapes[0].progress, 0.5f, 1e-3f));
        CHECK(approx_eq(s45.shapes[0].presence, 0.5f, 1e-3f));
        MotionSample s90 = sm.sample(ph.startQpc + ms(90u));
        CHECK(!s90.active);
        CHECK(s90.shapes[0].presence == 0.0f);
        CHECK(s90.shapes[0].shape.w == scaled.w && s90.shapes[0].shape.cornerRadius == scaled.cornerRadius);
    }

    // Repeat same target does not restart the clock; retarget during Appear starts from visible presence.
    {
        MotionSampler sm;
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 1u;
        ph.epoch = 1u;
        ph.generation = 1u;
        ph.durationMs = 160u;
        ph.count = 1u;
        ph.transitionId = 30u;
        ph.startQpc = 3000000u;
        RoundlyMotionPlanRecord rec{};
        rec.token = 31u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 100.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        CHECK(sm.submit(ph, &rec, ph.startQpc, hz));
        const uint64_t mid = ph.startQpc + ms(80u);
        MotionSample a = sm.sample(mid);
        CHECK(approx_eq(a.progress, 0.5f, 1e-3f));
        auto phRepeat = ph;
        phRepeat.generation = 2u;
        phRepeat.transitionId = 31u;
        phRepeat.startQpc = mid;
        CHECK(sm.submit(phRepeat, &rec, mid, hz));
        MotionSample b = sm.sample(mid);
        CHECK(approx_eq(b.progress, 0.5f, 1e-3f)); // clock not restarted
        CHECK(sm.next_deadline_qpc() == ph.startQpc + ms(160u));
        CHECK(!sm.active(ph.startQpc + ms(160u)));

        // Retarget during Appear keeps current presence/geometry as visible start.
        MotionSampler sm2;
        RoundlyMotionPlanHeader pa{};
        pa.monitorKey = 1u;
        pa.epoch = 1u;
        pa.generation = 1u;
        pa.durationMs = 160u;
        pa.count = 1u;
        pa.transitionId = 40u;
        pa.startQpc = 4000000u;
        RoundlyMotionPlanRecord ra{};
        ra.token = 41u;
        ra.role = static_cast<uint32_t>(MotionRole::AppButton);
        ra.action = static_cast<uint32_t>(MotionAction::Appear);
        ra.from = scaled;
        ra.to = full;
        CHECK(sm2.submit(pa, &ra, pa.startQpc, hz));
        const uint64_t half = pa.startQpc + ms(80u);
        MotionSample vis = sm2.sample(half);
        const float visPresence = vis.shapes[0].presence;
        const float visX = vis.shapes[0].shape.x;
        CHECK(visPresence > 0.8f && visPresence < 1.0f);
        auto pb = pa;
        pb.generation = 2u;
        pb.transitionId = 41u;
        pb.startQpc = half;
        CHECK(sm2.submit(pb, &ra, half, hz));
        MotionSample retarget = sm2.sample(half);
        CHECK(approx_eq(retarget.shapes[0].presence, visPresence, 1e-3f));
        CHECK(approx_eq(retarget.shapes[0].shape.x, visX, 1e-3f));
        MotionSample end = sm2.sample(pb.startQpc + ms(160u));
        CHECK(end.shapes[0].presence == 1.0f && end.shapes[0].shape.x == full.x);
    }

    // State policy: priority, 140/200/160 S, restore, and forbidden states.
    {
        StateSignals s{};
        s.visibleWindow = true;
        s.maximizedWindow = true;
        s.searchOpen = true;
        s.startOpen = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::StartOpen);
        s.startOpen = false;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::SearchOpen);
        s.searchOpen = false;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::MaximizedWindow);
        s.maximizedWindow = false;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::VisibleWindow);
        s.visibleWindow = false;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::Desktop);
        s.batterySaver = true;
        s.startOpen = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::BatterySaver);
        s.fullscreenApp = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::FullscreenApp);

        auto pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, true, false, false, false, true);
        CHECK(pol.styleChanged && pol.motionAllowed && !pol.stopDecorations && !pol.useSpring && pol.useSmoothstep);
        CHECK(pol.durationMs == kMotionStateStartDurationMs && pol.durationMs == 140u);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::SearchOpen, true, true, false, false, false, true);
        CHECK(pol.durationMs == 140u && pol.useSmoothstep);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::MaximizedWindow, true, true, false, false, false, true);
        CHECK(pol.durationMs == kMotionStateMaximizeDurationMs && pol.durationMs == 200u && pol.useSmoothstep && !pol.useSpring);
        pol = motion_state_transition_policy(DynamicStateId::MaximizedWindow, DynamicStateId::VisibleWindow, true, true, false, false, false, true);
        CHECK(pol.durationMs == 200u && pol.useSmoothstep); // restore
        pol = motion_state_transition_policy(DynamicStateId::MaximizedWindow, DynamicStateId::Desktop, true, true, false, false, false, true);
        CHECK(pol.durationMs == 200u && pol.useSmoothstep);
        pol = motion_state_transition_policy(DynamicStateId::StartOpen, DynamicStateId::Desktop, true, true, false, false, false, true);
        CHECK(pol.durationMs == 160u && pol.useSmoothstep);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::VisibleWindow, true, true, false, false, false, true);
        CHECK(pol.durationMs == kMotionStateDefaultDurationMs && pol.durationMs == 160u);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::VisibleWindow, false, true, false, false, false, true);
        CHECK(pol.durationMs == 0u && !pol.stopDecorations);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, true, true, false, false, true);
        CHECK(pol.stopDecorations && !pol.motionAllowed && pol.durationMs == 0u);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, true, false, true, false, true);
        CHECK(pol.stopDecorations && !pol.motionAllowed && pol.durationMs == 0u);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, true, false, false, true, true);
        CHECK(pol.stopDecorations && !pol.motionAllowed && pol.durationMs == 0u);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, false, false, false, false, true);
        CHECK(pol.stopDecorations && !pol.motionAllowed && pol.durationMs == 0u);
        pol = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, true, false, false, false, false);
        CHECK(pol.stopDecorations && !pol.motionAllowed && pol.durationMs == 0u); // transparency off

        RoundlyConfigSnapshot cfg = make_default_config();
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].enabled = 1u;
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].material = cfg.baseMaterial;
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].material.tintR = 0.4f;
        cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].layout = cfg.baseLayout;
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 1u;
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material = cfg.baseMaterial;
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout = cfg.baseLayout;
        cfg.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout.mode = static_cast<uint32_t>(LayoutMode::Docked);
        cfg.baseLayout.mode = static_cast<uint32_t>(LayoutMode::Islands);
        StateSignals desk{};
        StateSignals startSig{};
        startSig.startOpen = true;
        StateSignals maxSig{};
        maxSig.maximizedWindow = true;
        StateSignals visSig{};
        visSig.visibleWindow = true;
        EffectiveConfig effDesk = resolve_effective_config(cfg, desk);
        EffectiveConfig effStart = resolve_effective_config(cfg, startSig);
        EffectiveConfig effMax = resolve_effective_config(cfg, maxSig);
        EffectiveConfig effVis = resolve_effective_config(cfg, visSig);
        StateMotionPlan pStart = plan_state_motion(effDesk, effStart, startSig, true);
        CHECK(pStart.styleChanged && pStart.durationMs == 140u && pStart.useSmoothstep && !pStart.useSpring);
        StateMotionPlan pRestore = plan_state_motion(effMax, effVis, visSig, true);
        CHECK(pRestore.styleChanged && pRestore.durationMs == 200u && pRestore.useSmoothstep && !pRestore.useSpring);
        StateSignals hc{};
        hc.highContrast = true;
        hc.startOpen = true;
        StateMotionPlan pHc = plan_state_motion(effDesk, effStart, hc, true);
        CHECK(pHc.stopDecorations && !pHc.motionAllowed && pHc.durationMs == 0u);
        StateSignals trOff{};
        trOff.transparencyEnabled = false;
        trOff.startOpen = true;
        StateMotionPlan pTr = plan_state_motion(effDesk, effStart, trOff, true);
        CHECK(pTr.stopDecorations && !pTr.motionAllowed && pTr.durationMs == 0u);
    }

    // Local target selection: rounded rect, squircle, gap, shadow, Remove, not-ready, topmost order.
    {
        const RoundlyShapeRect rectA{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        CHECK(motion_shape_contains_point(rectA, 24.0f, 24.0f));
        CHECK(motion_shape_contains_point(rectA, 0.0f, 24.0f));
        CHECK(!motion_shape_contains_point(rectA, -1.0f, 24.0f));
        const RoundlyShapeRect circle{ 0.0f, 0.0f, 40.0f, 40.0f, 20.0f, 2.0f, 1u, 0u };
        CHECK(motion_shape_contains_point(circle, 20.0f, 0.0f));
        CHECK(!motion_shape_contains_point(circle, 1.0f, 1.0f));
        const RoundlyShapeRect squircle{ 0.0f, 0.0f, 40.0f, 40.0f, 8.0f, 4.0f, 1u, 0u };
        CHECK(motion_shape_contains_point(squircle, 2.0f, 2.0f));
        CHECK(!motion_shape_contains_point(squircle, 0.1f, 0.1f));

        MotionHitShape hitShapes[6]{};
        hitShapes[0].token = 1u;
        hitShapes[0].role = static_cast<uint32_t>(MotionRole::AppButton);
        hitShapes[0].groupId = 2u;
        hitShapes[0].action = static_cast<uint32_t>(MotionAction::Move);
        hitShapes[0].rect = RoundlyShapeRect{ 0.0f, 0.0f, 44.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        hitShapes[1] = hitShapes[0];
        hitShapes[1].token = 2u;
        hitShapes[1].rect = RoundlyShapeRect{ 48.0f, 0.0f, 44.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        hitShapes[2] = hitShapes[0];
        hitShapes[2].token = 3u;
        hitShapes[2].action = static_cast<uint32_t>(MotionAction::Remove);
        hitShapes[2].rect = RoundlyShapeRect{ 100.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        hitShapes[3] = hitShapes[0];
        hitShapes[3].token = 4u;
        hitShapes[3].ready = false;
        hitShapes[3].rect = RoundlyShapeRect{ 150.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        hitShapes[4] = hitShapes[0];
        hitShapes[4].token = 5u;
        hitShapes[4].rect = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        hitShapes[5] = hitShapes[0];
        hitShapes[5].token = 6u;
        hitShapes[5].rect = RoundlyShapeRect{ 20.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        CHECK(motion_select_target_token(hitShapes, 6u, 10.0f, 24.0f) == 5u); // last in draw order wins
        CHECK(motion_select_target_token(hitShapes, 6u, 30.0f, 24.0f) == 6u);
        CHECK(motion_select_target_token(hitShapes, 2u, 46.0f, 24.0f) == 0u); // gap between islands
        CHECK(motion_select_target_token(hitShapes, 6u, 110.0f, 24.0f) == 0u); // Remove excluded
        CHECK(motion_select_target_token(hitShapes, 6u, 160.0f, 24.0f) == 0u); // not ready excluded
        CHECK(motion_select_target_token(hitShapes, 6u, 30.0f, -1.0f) == 0u); // shadow excluded
        CHECK(motion_select_target_token(hitShapes, 6u, std::numeric_limits<float>::quiet_NaN(), 1.0f) == 0u);

        // Docked: one continuous backdrop is a valid target even in the gap between children.
        MotionHitShape docked[3]{};
        docked[0] = hitShapes[0];
        docked[0].token = 900u;
        docked[0].role = static_cast<uint32_t>(MotionRole::Background);
        docked[0].groupId = 0u;
        docked[0].rect = RoundlyShapeRect{ 0.0f, 0.0f, 200.0f, 48.0f, 24.0f, 2.0f, 0u, 0u };
        docked[1] = hitShapes[0];
        docked[1].token = 1u;
        docked[1].groupId = 2u;
        docked[1].rect = RoundlyShapeRect{ 0.0f, 0.0f, 44.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        docked[2] = hitShapes[1];
        docked[2].token = 2u;
        docked[2].groupId = 2u;
        docked[2].rect = RoundlyShapeRect{ 48.0f, 0.0f, 44.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        CHECK(motion_select_target_token(docked, 3u, 46.0f, 24.0f) == 900u);
        CHECK(motion_select_target_token(docked, 3u, 10.0f, 24.0f) == 1u);
        CHECK(motion_select_target_token(docked, 3u, 60.0f, 24.0f) == 2u);
        CHECK(motion_select_target_token(docked, 3u, 220.0f, 24.0f) == 0u);
    }

    // Local pointer state machine: hover/press/hold/impulse/cancel/leave/removal/motion ban.
    {
        const RoundlyShapeRect rectA{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const RoundlyShapeRect rectB{ 48.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        MotionLocalTarget targets[3]{};
        targets[0].token = 101u;
        targets[0].role = static_cast<uint32_t>(MotionRole::AppButton);
        targets[0].groupId = 2u;
        targets[0].action = static_cast<uint32_t>(MotionAction::Move);
        targets[0].rect = rectA;
        targets[1].token = 102u;
        targets[1].role = static_cast<uint32_t>(MotionRole::AppButton);
        targets[1].groupId = 2u;
        targets[1].action = static_cast<uint32_t>(MotionAction::Move);
        targets[1].rect = rectB;
        targets[2].token = 103u;
        targets[2].role = static_cast<uint32_t>(MotionRole::AppButton);
        targets[2].groupId = 2u;
        targets[2].action = static_cast<uint32_t>(MotionAction::Remove);
        targets[2].rect = RoundlyShapeRect{ 100.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };

        MotionLocalPointerState local;
        const uint64_t q0 = 1000000u;
        CHECK(local.on_phase(MotionPointerPhase::Move, 10.0f, 24.0f, q0, targets, 3u));
        MotionLocalSample smp0 = local.sample(q0, targets, 3u);
        CHECK(smp0.hoverToken == 101u && smp0.hover == 0.0f && smp0.active);
        CHECK(local.next_deadline_qpc(q0, targets, 3u) == q0 + ms(200u));
        MotionLocalSample smp100 = local.sample(q0 + ms(100u), targets, 3u);
        CHECK(smp100.hoverToken == 101u && smp100.hover > 0.3f && smp100.hover < 1.0f && smp100.active);
        MotionLocalSample smp200 = local.sample(q0 + ms(200u), targets, 3u);
        CHECK(smp200.hoverToken == 101u && approx_eq(smp200.hover, 1.0f));
        CHECK(!smp200.active && smp200.nextDeadlineQpc == 0u);

        const uint64_t tDown = q0 + ms(300u);
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, tDown, targets, 3u));
        MotionLocalSample d0 = local.sample(tDown, targets, 3u);
        CHECK(d0.heldToken == 101u && d0.pressToken == 101u && d0.press == 0.0f && d0.active);
        CHECK(local.next_deadline_qpc(tDown, targets, 3u) == tDown + ms(70u));
        MotionLocalSample d70 = local.sample(tDown + ms(70u), targets, 3u);
        CHECK(approx_eq(d70.press, 1.0f) && d70.pressToken == 101u);

        const uint64_t tMove = tDown + ms(100u);
        CHECK(local.on_phase(MotionPointerPhase::Move, 60.0f, 24.0f, tMove, targets, 3u));
        MotionLocalSample m0 = local.sample(tMove, targets, 3u);
        CHECK(m0.hoverToken == 102u && m0.heldToken == 101u && m0.pressToken == 101u);
        MotionLocalSample m65 = local.sample(tMove + ms(65u), targets, 3u);
        CHECK(m65.heldToken == 101u && m65.pressToken == 101u && m65.press > 0.0f && m65.press < 1.0f);
        float h102 = 0.0f, p102 = 0.0f;
        motion_local_weights_for_token(m65, 102u, h102, p102);
        CHECK(p102 == 0.0f && h102 >= 0.0f);
        // Neighbor press is never transferred.
        float h101 = 0.0f, p101 = 0.0f;
        motion_local_weights_for_token(m65, 101u, h101, p101);
        CHECK(approx_eq(p101, m65.press));

        const uint64_t tBack = tMove + ms(100u);
        CHECK(local.on_phase(MotionPointerPhase::Move, 10.0f, 24.0f, tBack, targets, 3u));
        MotionLocalSample b0 = local.sample(tBack, targets, 3u);
        CHECK(b0.heldToken == 101u && b0.pressToken == 101u && b0.press > 0.0f && b0.press < 1.0f);
        MotionLocalSample b70 = local.sample(tBack + ms(70u), targets, 3u);
        CHECK(approx_eq(b70.press, 1.0f));

        const uint64_t tUp = tBack + ms(80u);
        CHECK(local.on_phase(MotionPointerPhase::Up, 10.0f, 24.0f, tUp, targets, 3u));
        MotionLocalSample u0 = local.sample(tUp, targets, 3u);
        CHECK(u0.heldToken == 0u && u0.hoverToken == 101u && u0.pressToken == 101u && approx_eq(u0.press, 1.0f));
        MotionLocalSample u130 = local.sample(tUp + ms(130u), targets, 3u);
        CHECK(u130.pressToken == 0u && u130.press == 0.0f && !u130.active);

        // Fast Down -> Up before any frame: one short impulse on the same visible target.
        local.reset();
        const uint64_t f0 = q0 + ms(1000u);
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0, targets, 3u));
        CHECK(local.on_phase(MotionPointerPhase::Up, 10.0f, 24.0f, f0 + ms(10u), targets, 3u));
        MotionLocalSample fi = local.sample(f0 + ms(20u), targets, 3u);
        CHECK(fi.pressToken == 101u && fi.press > 0.0f && fi.heldToken == 0u && fi.impulse && fi.active);

        // Cancel: no impulse.
        local.reset();
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0, targets, 3u));
        CHECK(local.on_phase(MotionPointerPhase::Cancel, 0.0f, 0.0f, f0 + ms(10u), targets, 3u));
        MotionLocalSample ca = local.sample(f0 + ms(20u), targets, 3u);
        CHECK(ca.pressToken == 0u && ca.press == 0.0f && ca.hoverToken == 0u && !ca.impulse && !ca.active);
        CHECK(!ca.pointerValid);

        // CaptureLost and Leave clear hold; Leave exits hover from current value.
        local.reset();
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0, targets, 3u));
        CHECK(local.on_phase(MotionPointerPhase::Leave, 0.0f, 0.0f, f0 + ms(50u), targets, 3u));
        MotionLocalSample lv = local.sample(f0 + ms(50u), targets, 3u);
        CHECK(lv.heldToken == 0u && !lv.pointerValid && lv.hoverToken == 0u);
        CHECK(local.next_deadline_qpc(f0 + ms(50u), targets, 3u) == f0 + ms(50u) + ms(kMotionPressReleaseDurationMs));
        local.reset();
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0, targets, 3u));
        CHECK(local.on_phase(MotionPointerPhase::CaptureLost, 0.0f, 0.0f, f0 + ms(10u), targets, 3u));
        MotionLocalSample cl = local.sample(f0 + ms(20u), targets, 3u);
        CHECK(cl.heldToken == 0u && cl.pressToken == 0u && !cl.active);

        // Target removal clears hold immediately.
        local.reset();
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0, targets, 3u));
        MotionLocalSample removed = local.sample(f0 + ms(10u), &targets[1], 1u);
        CHECK(removed.heldToken == 0u && removed.pressToken == 0u && removed.press == 0.0f);
        // Target becomes not ready: same immediate clear.
        local.reset();
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0, targets, 3u));
        MotionLocalTarget notReady[1] = { targets[0] };
        notReady[0].ready = false;
        MotionLocalSample nr = local.sample(f0 + ms(10u), notReady, 1u);
        CHECK(nr.heldToken == 0u && nr.pressToken == 0u);

        // Motion ban: immediate final state, zero hover/press, no impulse.
        local.reset();
        CHECK(local.on_phase(MotionPointerPhase::Move, 10.0f, 24.0f, f0, targets, 3u));
        local.set_motion_allowed(false, f0 + ms(10u));
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0 + ms(20u), targets, 3u));
        CHECK(local.on_phase(MotionPointerPhase::Up, 10.0f, 24.0f, f0 + ms(30u), targets, 3u));
        MotionLocalSample ban = local.sample(f0 + ms(40u), targets, 3u);
        CHECK(ban.hover == 0.0f && ban.press == 0.0f && ban.hoverToken == 0u && ban.pressToken == 0u);
        CHECK(ban.heldToken == 0u && !ban.impulse && !ban.active && ban.nextDeadlineQpc == 0u);
        local.set_motion_allowed(true, f0 + ms(50u));
        CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, f0 + ms(60u), targets, 3u));
        MotionLocalSample afterBan = local.sample(f0 + ms(70u), targets, 3u);
        CHECK(afterBan.pressToken == 101u && afterBan.press > 0.0f);

        // Presence coverage helper: full coverage immediately when a glyph exists.
        CHECK(motion_presence_coverage(1.0f, false) == 1.0f);
        CHECK(motion_presence_coverage(0.0f, false) == 0.0f);
        CHECK(approx_eq(motion_presence_coverage(0.075f, false), 0.5f, 1e-3f));
        CHECK(motion_presence_coverage(0.0f, true) == 1.0f);
    }
}

void test_v13_d2_review_counterexample() {
    std::printf("[TEST] v1.3 D2 review counterexample: layout stopped, short click, tier change, motion ban...\n");
    const uint64_t hz = kMotionQpcHzDefault;
    auto ms = [hz](uint32_t v) { return motion_ms_to_qpc(v, hz); };
    auto make_ptr = [](uint32_t mon, uint32_t ep, uint32_t gen, MotionPointerPhase ph, float x, float y, uint64_t qpc) {
        RoundlyMotionPointerPayload p{};
        p.monitorKey = mon;
        p.epoch = ep;
        p.generation = gen;
        p.phase = static_cast<uint32_t>(ph);
        p.xPx = x;
        p.yPx = y;
        p.qpc = qpc;
        return p;
    };

    // 1) Layout stopped (no MotionPlan/LayoutUpdate): initial pointer pair works on static layout.
    MotionRouter router;
    const RoundlyMotionCapsPayload all{ kMotionCapsVersion,
        kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
    router.note_peer_caps(MotionPeer::Tap, true, all);
    router.note_peer_caps(MotionPeer::Render, true, all);
    const uint64_t t0 = 1000000u;
    CHECK(router.route_pointer(make_ptr(1001u, 5u, 1u, MotionPointerPhase::Move, 10.0f, 24.0f, t0)).accepted);
    CHECK(router.route_pointer(make_ptr(1001u, 5u, 1u, MotionPointerPhase::Down, 10.0f, 24.0f, t0 + ms(10u))).accepted);
    CHECK(router.monitor_state(1001u).pressActive);
    CHECK(router.route_pointer(make_ptr(1001u, 5u, 1u, MotionPointerPhase::Up, 10.0f, 24.0f, t0 + ms(20u))).accepted);
    CHECK(!router.monitor_state(1001u).pressActive);

    // Local helper keeps a short click impulse without any layout update or plan.
    const RoundlyShapeRect rectA{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
    MotionLocalTarget target{};
    target.token = 101u;
    target.role = static_cast<uint32_t>(MotionRole::AppButton);
    target.groupId = 2u;
    target.action = static_cast<uint32_t>(MotionAction::Move);
    target.rect = rectA;
    MotionLocalPointerState local;
    CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, t0, &target, 1u));
    CHECK(local.on_phase(MotionPointerPhase::Up, 10.0f, 24.0f, t0 + ms(10u), &target, 1u));
    MotionLocalSample impulse = local.sample(t0 + ms(20u), &target, 1u);
    CHECK(impulse.pressToken == 101u && impulse.press > 0.0f && impulse.impulse && impulse.heldToken == 0u);
    MotionLocalSample impulseEnd = local.sample(t0 + ms(200u), &target, 1u);
    CHECK(impulseEnd.pressToken == 0u && impulseEnd.press == 0.0f && !impulseEnd.active);

    // 2) Tier change: source switch keeps T1 until Ready, blends linearly 150 ms, timeout keeps old T1.
    SourceSwitchState sw{};
    CHECK(source_switch_begin(sw, 1001u, 5u, 2u, 77u, t0 + ms(300u), 150u));
    SourceBlendSample pre = source_switch_sample(sw, t0 + ms(400u), hz);
    CHECK(pre.active && approx_eq(pre.oldWeight, 1.0f) && approx_eq(pre.newWeight, 0.0f));
    CHECK(source_switch_on_ready(sw, 5u, 2u, 77u, true, t0 + ms(500u), hz));
    SourceBlendSample mid = source_switch_sample(sw, t0 + ms(575u), hz);
    CHECK(mid.active && mid.progress > 0.45f && mid.progress < 0.55f);
    CHECK(approx_eq(mid.oldWeight + mid.newWeight, 1.0f));
    SourceBlendSample done = source_switch_sample(sw, t0 + ms(650u), hz);
    CHECK(!done.active && approx_eq(done.newWeight, 1.0f) && sw.phase == SourceSwitchPhase::Settled);
    SourceSwitchState swTimeout{};
    CHECK(source_switch_begin(swTimeout, 1001u, 5u, 3u, 78u, t0, 150u));
    SourceBlendSample to = source_switch_sample(swTimeout, t0 + ms(500u), hz);
    CHECK(swTimeout.phase == SourceSwitchPhase::Failed && !to.active && approx_eq(to.oldWeight, 1.0f));
    CHECK(!source_switch_on_ready(swTimeout, 5u, 3u, 78u, true, t0 + ms(501u), hz));
    // Device loss during blend fails the switch and keeps old T1 fully visible.
    SourceSwitchState swLost{};
    CHECK(source_switch_begin(swLost, 1001u, 5u, 4u, 79u, t0, 150u));
    CHECK(source_switch_on_ready(swLost, 5u, 4u, 79u, true, t0 + ms(100u), hz));
    SourceBlendSample lostMid = source_switch_sample(swLost, t0 + ms(175u), hz);
    CHECK(lostMid.active && lostMid.progress > 0.45f && lostMid.progress < 0.55f);
    CHECK(source_switch_on_device_lost(swLost));
    SourceBlendSample lostAfter = source_switch_sample(swLost, t0 + ms(180u), hz);
    CHECK(swLost.phase == SourceSwitchPhase::Failed && !lostAfter.active);
    CHECK(approx_eq(lostAfter.oldWeight, 1.0f) && approx_eq(lostAfter.newWeight, 0.0f));

    // Tier switch plan with unchanged geometry confirms next generation and rejects old Up.
    RoundlyMotionPlanHeader ph{};
    ph.monitorKey = 1001u;
    ph.epoch = 5u;
    ph.generation = 2u;
    ph.durationMs = 150u;
    ph.count = 1u;
    ph.transitionId = 77u;
    ph.startQpc = t0 + ms(300u);
    RoundlyMotionPlanRecord rec{};
    rec.token = 101u;
    rec.role = static_cast<uint32_t>(MotionRole::AppButton);
    rec.action = static_cast<uint32_t>(MotionAction::Move);
    rec.from = rectA;
    rec.to = rectA;
    const size_t bytes = motion_plan_wire_size(1u);
    CHECK(router.route_plan(ph, &rec, bytes, ph.startQpc + ms(10u), hz).accepted);
    CHECK(router.route_pointer(make_ptr(1001u, 5u, 1u, MotionPointerPhase::Up, 10.0f, 24.0f, ph.startQpc + ms(20u))).reason ==
          MotionRejectReason::StaleGeneration);
    CHECK(router.route_pointer(make_ptr(1001u, 5u, 2u, MotionPointerPhase::Down, 10.0f, 24.0f, ph.startQpc + ms(30u))).accepted);
    CHECK(router.monitor_state(1001u).pressActive);
    CHECK(router.route_pointer(make_ptr(1001u, 5u, 2u, MotionPointerPhase::Up, 10.0f, 24.0f, ph.startQpc + ms(40u))).accepted);

    // 3) Motion banned (High Contrast / animations off / transparency off): no click impulse, zero state.
    auto polHC = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, true, false, true, false, true);
    CHECK(polHC.stopDecorations && !polHC.motionAllowed && polHC.durationMs == 0u);
    auto polAnim = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, false, false, false, false, true);
    CHECK(polAnim.stopDecorations && !polAnim.motionAllowed && polAnim.durationMs == 0u);
    auto polTr = motion_state_transition_policy(DynamicStateId::Desktop, DynamicStateId::StartOpen, true, true, false, false, false, false);
    CHECK(polTr.stopDecorations && !polTr.motionAllowed && polTr.durationMs == 0u);

    RoundlyConfigSnapshot cfg = make_default_config();
    cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].enabled = 1u;
    cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].material = cfg.baseMaterial;
    cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].material.tintR = 0.4f;
    cfg.states[static_cast<size_t>(DynamicStateId::StartOpen)].layout = cfg.baseLayout;
    StateSignals desk{};
    StateSignals startSig{};
    startSig.startOpen = true;
    startSig.highContrast = true;
    EffectiveConfig effDesk = resolve_effective_config(cfg, desk);
    EffectiveConfig effStart = resolve_effective_config(cfg, startSig);
    StateMotionPlan pHC = plan_state_motion(effDesk, effStart, startSig, true);
    CHECK(pHC.stopDecorations && !pHC.motionAllowed && pHC.durationMs == 0u);

    local.set_motion_allowed(false, ph.startQpc + ms(50u));
    CHECK(local.on_phase(MotionPointerPhase::Down, 10.0f, 24.0f, ph.startQpc + ms(60u), &target, 1u));
    CHECK(local.on_phase(MotionPointerPhase::Up, 10.0f, 24.0f, ph.startQpc + ms(70u), &target, 1u));
    MotionLocalSample banned = local.sample(ph.startQpc + ms(80u), &target, 1u);
    CHECK(banned.hover == 0.0f && banned.press == 0.0f && banned.pressToken == 0u && banned.heldToken == 0u);
    CHECK(!banned.impulse && !banned.active && banned.nextDeadlineQpc == 0u);
    // Router still rejects stale pointer after ban/tier switch without applying old Up.
    CHECK(router.route_pointer(make_ptr(1001u, 5u, 2u, MotionPointerPhase::Up, 10.0f, 24.0f, ph.startQpc + ms(90u))).reason ==
          MotionRejectReason::StalePress);
}

void test_v13_r13_04_surface_release_isolation() {
    std::printf("[TEST] v1.3 R13-04 surface release isolation...\n");
    const uint64_t hz = kMotionQpcHzDefault;
    auto ms = [hz](uint32_t v) { return motion_ms_to_qpc(v, hz); };
    const uint64_t t0 = 1000000u;

    auto make_router = [] {
        MotionRouter router;
        const RoundlyMotionCapsPayload all{ kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        router.note_peer_caps(MotionPeer::Tap, true, all);
        router.note_peer_caps(MotionPeer::Render, true, all);
        return router;
    };
    auto make_state = [](SurfaceStateKind kind, uint32_t generation, uint64_t transitionId) {
        RoundlySurfaceStatePayload state{};
        state.monitorKey = 1001u;
        state.epoch = 1u;
        state.generation = generation;
        state.transitionId = transitionId;
        state.state = static_cast<uint32_t>(kind);
        return state;
    };

    RoundlyMotionPlanRecord rec{};
    rec.token = 1u;
    rec.role = static_cast<uint32_t>(MotionRole::AppButton);
    rec.action = static_cast<uint32_t>(MotionAction::Move);
    rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
    rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
    const size_t bytes = motion_plan_wire_size(1u);
    auto accept_plan = [&](MotionRouter& router, uint32_t generation, uint64_t transitionId, uint64_t startQpc) {
        RoundlyMotionPlanHeader plan{};
        plan.monitorKey = 1001u;
        plan.epoch = 1u;
        plan.generation = generation;
        plan.durationMs = 160u;
        plan.count = 1u;
        plan.transitionId = transitionId;
        plan.startQpc = startQpc;
        return router.route_plan(plan, &rec, bytes, startQpc + ms(1u), hz).accepted;
    };
    auto ready_surface = [&](MotionRouter& router, uint32_t generation, uint64_t transitionId, uint64_t nowQpc) {
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Prepare, generation, transitionId), nowQpc, hz).accepted);
        return router.route_surface_state(make_state(SurfaceStateKind::Ready, generation, transitionId), nowQpc + ms(1u), hz);
    };

    // A -> B retires A. Prepare C, then late Released A must not invalidate C.
    {
        MotionRouter router = make_router();
        CHECK(accept_plan(router, 1u, 10u, t0));
        CHECK(ready_surface(router, 1u, 10u, t0 + ms(10u)).accepted);
        CHECK(accept_plan(router, 2u, 20u, t0 + ms(500u)));
        CHECK(ready_surface(router, 2u, 20u, t0 + ms(510u)).accepted);
        CHECK(router.monitor_state(1001u).hasRetiredSurface);
        CHECK(router.monitor_state(1001u).retiredTransitionId == 10u);

        CHECK(accept_plan(router, 3u, 30u, t0 + ms(1000u)));
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Prepare, 3u, 30u), t0 + ms(1010u), hz).accepted);
        CHECK(!router.monitor_state(1001u).surfaceReady);
        CHECK(router.monitor_state(1001u).hasPreparedSurface);
        CHECK(router.monitor_state(1001u).preparedTransitionId == 30u);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(router.monitor_state(1001u).readyTransitionId == 20u);

        const auto releasedA = make_state(SurfaceStateKind::Released, 1u, 10u);
        MotionRouteDecision d = router.route_surface_state(releasedA, t0 + ms(1020u), hz);
        CHECK(d.accepted && !d.forward);
        CHECK(!router.monitor_state(1001u).hasRetiredSurface);
        CHECK(router.monitor_state(1001u).retiredTransitionId == 0u);
        CHECK(!router.monitor_state(1001u).surfaceReleased);
        CHECK(router.can_release_surface(1001u, 10u));
        CHECK(!router.can_release_surface(1001u, 20u));
        CHECK(router.monitor_state(1001u).hasPreparedSurface);
        CHECK(router.monitor_state(1001u).preparedTransitionId == 30u);

        d = router.route_surface_state(releasedA, t0 + ms(1021u), hz);
        CHECK(d.accepted && !d.forward);
        CHECK(router.monitor_state(1001u).hasPreparedSurface);
        CHECK(!router.monitor_state(1001u).surfaceReleased);

        d = router.route_surface_state(make_state(SurfaceStateKind::Ready, 3u, 30u), t0 + ms(1030u), hz);
        CHECK(d.accepted && d.forward);
        CHECK(router.monitor_state(1001u).surfaceReady);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(router.monitor_state(1001u).readyTransitionId == 30u);
        CHECK(router.can_release_surface(1001u, 10u));
        CHECK(!router.can_release_surface(1001u, 30u));
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Ready, 3u, 30u), t0 + ms(1031u), hz).reason ==
              MotionRejectReason::DuplicateReady);

        // B became retired when C was shown. Its later release must not erase A's release history.
        CHECK(router.monitor_state(1001u).hasRetiredSurface);
        CHECK(router.monitor_state(1001u).retiredTransitionId == 20u);
        const auto releasedB = make_state(SurfaceStateKind::Released, 2u, 20u);
        d = router.route_surface_state(releasedB, t0 + ms(1040u), hz);
        CHECK(d.accepted && !d.forward);
        CHECK(router.can_release_surface(1001u, 10u));
        CHECK(router.can_release_surface(1001u, 20u));
        CHECK(!router.can_release_surface(1001u, 30u));
        CHECK(router.route_surface_state(releasedB, t0 + ms(1041u), hz).accepted);
        CHECK(!router.route_surface_state(releasedB, t0 + ms(1042u), hz).forward);
    }

    // Released active B during Prepare C ends B only. C becomes Ready; A and B stay releasable.
    {
        MotionRouter router = make_router();
        CHECK(accept_plan(router, 1u, 10u, t0));
        CHECK(ready_surface(router, 1u, 10u, t0 + ms(10u)).accepted);
        CHECK(accept_plan(router, 2u, 20u, t0 + ms(500u)));
        CHECK(ready_surface(router, 2u, 20u, t0 + ms(510u)).accepted);
        CHECK(accept_plan(router, 3u, 30u, t0 + ms(1000u)));
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Prepare, 3u, 30u), t0 + ms(1010u), hz).accepted);

        const auto releasedB = make_state(SurfaceStateKind::Released, 2u, 20u);
        MotionRouteDecision d = router.route_surface_state(releasedB, t0 + ms(1020u), hz);
        CHECK(d.accepted && d.forward);
        CHECK(!router.monitor_state(1001u).surfaceInUse);
        CHECK(!router.monitor_state(1001u).surfaceReady);
        CHECK(router.monitor_state(1001u).hasPreparedSurface);
        CHECK(router.monitor_state(1001u).preparedTransitionId == 30u);
        CHECK(router.can_release_surface(1001u, 20u));
        CHECK(!router.can_release_surface(1001u, 30u));

        d = router.route_surface_state(releasedB, t0 + ms(1021u), hz);
        CHECK(d.accepted && !d.forward);
        CHECK(router.monitor_state(1001u).hasPreparedSurface);

        // Retired cleanup remains independent even after active B was released.
        const auto releasedA = make_state(SurfaceStateKind::Released, 1u, 10u);
        d = router.route_surface_state(releasedA, t0 + ms(1022u), hz);
        CHECK(d.accepted && !d.forward);
        CHECK(router.can_release_surface(1001u, 10u));
        CHECK(router.can_release_surface(1001u, 20u));
        CHECK(router.monitor_state(1001u).hasPreparedSurface);
        CHECK(!router.monitor_state(1001u).surfaceReady);

        d = router.route_surface_state(make_state(SurfaceStateKind::Ready, 3u, 30u), t0 + ms(1030u), hz);
        CHECK(d.accepted && d.forward);
        CHECK(router.monitor_state(1001u).surfaceReady);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(router.monitor_state(1001u).readyTransitionId == 30u);
        CHECK(router.can_release_surface(1001u, 10u));
        CHECK(router.can_release_surface(1001u, 20u));
        CHECK(!router.can_release_surface(1001u, 30u));
        CHECK(router.route_surface_state(releasedA, t0 + ms(1031u), hz).accepted);
        CHECK(!router.route_surface_state(releasedA, t0 + ms(1032u), hz).forward);
        CHECK(router.route_surface_state(releasedB, t0 + ms(1033u), hz).accepted);
        CHECK(!router.route_surface_state(releasedB, t0 + ms(1034u), hz).forward);
    }

    // Duplicate Prepare B after retired A release is Ack-only and preserves B Ready.
    {
        MotionRouter router = make_router();
        CHECK(accept_plan(router, 1u, 10u, t0));
        CHECK(ready_surface(router, 1u, 10u, t0 + ms(10u)).accepted);
        CHECK(accept_plan(router, 2u, 20u, t0 + ms(500u)));
        CHECK(ready_surface(router, 2u, 20u, t0 + ms(510u)).accepted);
        const auto releasedA = make_state(SurfaceStateKind::Released, 1u, 10u);
        CHECK(router.route_surface_state(releasedA, t0 + ms(520u), hz).accepted);
        CHECK(!router.monitor_state(1001u).surfaceReleased);

        MotionRouteDecision d = router.route_surface_state(make_state(SurfaceStateKind::Prepare, 2u, 20u), t0 + ms(530u), hz);
        CHECK(d.accepted && !d.forward);
        CHECK(router.monitor_state(1001u).surfaceReady);
        CHECK(router.monitor_state(1001u).readyTransitionId == 20u);
        CHECK(router.monitor_state(1001u).surfaceInUse);
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Ready, 2u, 20u), t0 + ms(531u), hz).reason ==
              MotionRejectReason::DuplicateReady);
        // A late duplicate Ready after the 500 ms prepare window stays DuplicateReady and
        // keeps the active surface; duplicate Prepare remains Ack-only.
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Ready, 2u, 20u), t0 + ms(1500u), hz).reason ==
              MotionRejectReason::DuplicateReady);
        CHECK(router.monitor_state(1001u).surfaceReady);
        const MotionRouteDecision dupLate =
            router.route_surface_state(make_state(SurfaceStateKind::Prepare, 2u, 20u), t0 + ms(1501u), hz);
        CHECK(dupLate.accepted && !dupLate.forward);
        CHECK(router.monitor_state(1001u).surfaceReady);
    }

    // A Released prepared transition cannot later become Ready; its duplicate stays idempotent.
    {
        MotionRouter router = make_router();
        CHECK(accept_plan(router, 1u, 40u, t0));
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Prepare, 1u, 40u), t0 + ms(10u), hz).accepted);
        const auto releasedPrepared = make_state(SurfaceStateKind::Released, 1u, 40u);
        CHECK(router.route_surface_state(releasedPrepared, t0 + ms(20u), hz).accepted);
        CHECK(router.route_surface_state(make_state(SurfaceStateKind::Ready, 1u, 40u), t0 + ms(21u), hz).reason ==
              MotionRejectReason::SurfaceNotPrepared);
        CHECK(!router.monitor_state(1001u).surfaceReady);
        CHECK(!router.monitor_state(1001u).surfaceInUse);
        CHECK(router.can_release_surface(1001u, 40u));
        CHECK(router.route_surface_state(releasedPrepared, t0 + ms(22u), hz).accepted);
        CHECK(!router.route_surface_state(releasedPrepared, t0 + ms(23u), hz).forward);
    }
}

// ============================================================================
// R13: popup anchor, persistent IPC pool, lazy render, --try mode, modern tray
// ============================================================================

std::wstring make_test_pipe_name(const wchar_t* tag) {
    static std::atomic<uint32_t> seq{ 0 };
    const uint32_t n = seq.fetch_add(1, std::memory_order_acq_rel) + 1u;
    wchar_t buf[192]{};
    swprintf_s(
        buf,
        L"\\\\.\\pipe\\RoundlyR13_%ls_%lu_%llu_%u",
        tag,
        GetCurrentProcessId(),
        static_cast<unsigned long long>(GetTickCount64()),
        static_cast<unsigned>(n));
    return buf;
}

class MockPipeServer {
public:
    MockPipeServer(std::wstring pipeName, int closeAfterRequests = 0)
        : pipeName_(std::move(pipeName)), closeAfterRequests_(closeAfterRequests) {}

    ~MockPipeServer() {
        stop();
    }

    MockPipeServer(const MockPipeServer&) = delete;
    MockPipeServer& operator=(const MockPipeServer&) = delete;

    bool start() {
        stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stopEvent_) return false;
        thread_ = std::thread([this]() { accept_loop(); });
        return true;
    }

    void stop() {
        if (stopEvent_) {
            SetEvent(stopEvent_);
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (stopEvent_) {
            CloseHandle(stopEvent_);
            stopEvent_ = nullptr;
        }
    }

    int accepted_count() const noexcept { return acceptedCount_.load(std::memory_order_acquire); }
    int request_count() const noexcept { return requestCount_.load(std::memory_order_acquire); }

    std::vector<RoundlyIpcMsgType> received_types() {
        std::lock_guard<std::mutex> lock(mtx_);
        return received_;
    }

    void clear_received() {
        std::lock_guard<std::mutex> lock(mtx_);
        received_.clear();
    }

private:
    static bool read_exact(HANDLE pipe, void* dst, uint32_t bytes, HANDLE ioEvent, HANDLE stopEvent) {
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
                if (err != ERROR_IO_PENDING) return false;
                HANDLE waits[2] = { ioEvent, stopEvent };
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w != WAIT_OBJECT_0) {
                    CancelIoEx(pipe, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                    return false;
                }
                if (!GetOverlappedResult(pipe, &ov, &rd, FALSE)) return false;
            }
            if (rd == 0) return false;
            total += rd;
        }
        return true;
    }

    static bool write_exact(HANDLE pipe, const void* src, uint32_t bytes, HANDLE ioEvent, HANDLE stopEvent) {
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
                if (err != ERROR_IO_PENDING) return false;
                HANDLE waits[2] = { ioEvent, stopEvent };
                const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w != WAIT_OBJECT_0) {
                    CancelIoEx(pipe, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                    return false;
                }
                if (!GetOverlappedResult(pipe, &ov, &wr, FALSE)) return false;
            }
            if (wr == 0) return false;
            total += wr;
        }
        return true;
    }

    bool stop_requested() const noexcept {
        return stopEvent_ && WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0;
    }

    void handle_connection(HANDLE pipe) {
        HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ioEvent) return;
        int served = 0;
        while (!stop_requested()) {
            RoundlyIpcHeader hdr{};
            if (!read_exact(pipe, &hdr, sizeof(hdr), ioEvent, stopEvent_)) break;
            if (hdr.magic != kIpcMagic || hdr.payloadSize > kMaxIpcPayloadBytes) break;
            std::vector<uint8_t> payload;
            if (hdr.payloadSize > 0) {
                payload.resize(hdr.payloadSize);
                if (!read_exact(pipe, payload.data(), hdr.payloadSize, ioEvent, stopEvent_)) break;
            }
            {
                std::lock_guard<std::mutex> lock(mtx_);
                received_.push_back(static_cast<RoundlyIpcMsgType>(hdr.type));
            }
            requestCount_.fetch_add(1, std::memory_order_acq_rel);
            ++served;

            bool writeOk = false;
            if (static_cast<RoundlyIpcMsgType>(hdr.type) == RoundlyIpcMsgType::GetStatus) {
                RoundlyStatusSnapshot st{};
                st.protocolVersion = kProtocolVersion;
                st.lastRenderGpuMs = 1.5f;
                const RoundlyIpcHeader out{
                    kIpcMagic,
                    kProtocolVersion,
                    static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                    static_cast<uint32_t>(sizeof(st))
                };
                writeOk = write_exact(pipe, &out, sizeof(out), ioEvent, stopEvent_) &&
                          write_exact(pipe, &st, sizeof(st), ioEvent, stopEvent_);
            } else {
                const RoundlyIpcHeader out{
                    kIpcMagic,
                    kProtocolVersion,
                    static_cast<uint32_t>(RoundlyIpcMsgType::Ack),
                    0u
                };
                writeOk = write_exact(pipe, &out, sizeof(out), ioEvent, stopEvent_);
            }
            if (!writeOk) break;
            if (closeAfterRequests_ > 0 && served >= closeAfterRequests_) {
                break;
            }
        }
        CloseHandle(ioEvent);
    }

    void accept_loop() {
        while (!stop_requested()) {
            HANDLE pipe = CreateNamedPipeW(
                pipeName_.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                PIPE_UNLIMITED_INSTANCES,
                65536,
                65536,
                0,
                nullptr);
            if (pipe == INVALID_HANDLE_VALUE) {
                if (WaitForSingleObject(stopEvent_, 5) == WAIT_OBJECT_0) break;
                continue;
            }
            HANDLE connectEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            bool connected = false;
            if (connectEvent) {
                OVERLAPPED ov{};
                ov.hEvent = connectEvent;
                BOOL ok = ConnectNamedPipe(pipe, &ov);
                if (!ok) {
                    const DWORD err = GetLastError();
                    if (err == ERROR_PIPE_CONNECTED) {
                        ok = TRUE;
                    } else if (err == ERROR_IO_PENDING) {
                        HANDLE waits[2] = { stopEvent_, connectEvent };
                        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                        if (w == WAIT_OBJECT_0) {
                            CancelIoEx(pipe, &ov);
                            CloseHandle(connectEvent);
                            CloseHandle(pipe);
                            break;
                        }
                        DWORD transferred = 0;
                        ok = GetOverlappedResult(pipe, &ov, &transferred, FALSE);
                    }
                }
                connected = (ok != FALSE);
                CloseHandle(connectEvent);
            }
            if (!connected) {
                CloseHandle(pipe);
                continue;
            }
            acceptedCount_.fetch_add(1, std::memory_order_acq_rel);
            handle_connection(pipe);
            ipc_flush_pipe_bounded(pipe, stopEvent_, kIpcFlushTimeoutMs);
            CloseHandle(pipe);
        }
    }

    std::wstring pipeName_;
    int closeAfterRequests_ = 0;
    HANDLE stopEvent_ = nullptr;
    std::thread thread_;
    std::atomic<int> acceptedCount_{ 0 };
    std::atomic<int> requestCount_{ 0 };
    std::mutex mtx_;
    std::vector<RoundlyIpcMsgType> received_;
};

void test_r13_persistent_ipc_pool() {
    std::printf("[TEST] R13 persistent IPC client pool & zero-stall GetStatus...\n");

    // 1. Persistent server: single connection reused across requests
    {
        const std::wstring pipeName = make_test_pipe_name(L"pool_persist");
        MockPipeServer server(pipeName, 0);
        CHECK(server.start());
        {
            IpcClientPool pool;
            for (int i = 0; i < 4; ++i) {
                RoundlyIpcHeader hdr{};
                std::vector<uint8_t> payload;
                CHECK(pool.request(pipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 1500, IpcExpectedServer::Any));
                CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            }
            const IpcClientPoolStats st = pool.stats();
            CHECK(st.hits >= 3);
            CHECK(st.misses == 1);
            CHECK(st.reconnects == 0);
            CHECK(st.activeConnections == 1);
            CHECK(server.accepted_count() == 1);

            CHECK(IpcClientPool::kMaxPooledPipes == 8);
            CHECK(IpcClientPool::kMaxHandlesPerPipe == 1);
            CHECK(IpcClientPool::kIdleTtlMs == 30000);

            // invalidate closes pooled handles; next request reconnects transparently
            pool.invalidate(pipeName);
            CHECK(pool.stats().activeConnections == 0);
            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            CHECK(pool.request(pipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 1500, IpcExpectedServer::Any));
            CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(server.accepted_count() == 2);
            CHECK(pool.stats().misses == 2);
            CHECK(pool.stats().hits >= 3);

            pool.clear();
            CHECK(pool.stats().activeConnections == 0);
        }
        server.stop();
    }

    // 2. Server closes each connection after one response: transparent reconnect, zero failed requests
    {
        const std::wstring pipeName = make_test_pipe_name(L"pool_broken");
        MockPipeServer server(pipeName, 1);
        CHECK(server.start());
        {
            IpcClientPool pool;
            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            CHECK(pool.request(pipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 2000, IpcExpectedServer::Any));
            CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            hdr = RoundlyIpcHeader{};
            payload.clear();
            CHECK(pool.request(pipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 2000, IpcExpectedServer::Any));
            CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            const IpcClientPoolStats st = pool.stats();
            CHECK(st.reconnects >= 1);
            CHECK(server.request_count() >= 2);
            CHECK(pool.stats().activeConnections == 1);
            pool.clear();
        }
        server.stop();
    }

    // 3. DaemonIpcServer GetStatus responds immediately without blocking on render IPC
    {
        const std::wstring pipeName = make_test_pipe_name(L"status_fast");
        DaemonIpcHandlers handlers{};
        handlers.onGetStatus = []() {
            RoundlyStatusSnapshot st{};
            st.protocolVersion = kProtocolVersion;
            st.daemonPid = GetCurrentProcessId();
            st.tapAttached = 1;
            return st;
        };
        DaemonIpcServer server;
        CHECK(server.start(pipeName, std::move(handlers)));
        {
            const auto t0 = std::chrono::steady_clock::now();
            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            CHECK(ipc_client_request(pipeName, RoundlyIpcMsgType::GetStatus, nullptr, 0, hdr, payload, 500));
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(payload.size() == sizeof(RoundlyStatusSnapshot));
            CHECK(elapsedMs < 250);
        }
        server.stop();
    }
}

void test_r13_lazy_render_and_try_mode() {
    std::printf("[TEST] R13 lazy render lifecycle & --try safe preview mode...\n");

    // 1. config_needs_render_worker matrix
    {
        StateSignals sig{};
        sig.transparencyEnabled = true;
        sig.highContrast = false;
        sig.batterySaver = false;
        sig.liveWallpaperDetected = false;

        const RoundlyConfigSnapshot clearCfg = make_material_config(MaterialId::Clear, LayoutMode::Islands);
        const RoundlyConfigSnapshot solidCfg = make_material_config(MaterialId::Solid, LayoutMode::Islands);
        const RoundlyConfigSnapshot acrylicCfg = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
        const RoundlyConfigSnapshot blurCfg = make_material_config(MaterialId::Blur, LayoutMode::Islands);
        const RoundlyConfigSnapshot micaCfg = make_material_config(MaterialId::Mica, LayoutMode::Islands);
        const RoundlyConfigSnapshot liquidCfg = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 35u);

        CHECK(!config_needs_render_worker(clearCfg, sig, false, false));
        CHECK(!config_needs_render_worker(solidCfg, sig, false, false));
        // Auto Acrylic/Blur/Mica now route to T2_BakedExact (needs render prep).
        CHECK(config_needs_render_worker(acrylicCfg, sig, false, false));
        CHECK(config_needs_render_worker(blurCfg, sig, false, false));
        CHECK(config_needs_render_worker(micaCfg, sig, false, false));
        CHECK(config_needs_render_worker(liquidCfg, sig, false, false));
        CHECK(config_needs_render_worker(micaCfg, sig, true, false));

        // BatterySaver routes Liquid Glass and Auto blur/acrylic/mica to T1 -> no render worker.
        // Live wallpaper routes them to T3_LiveExact (WGC GPU backdrop) -> needs render worker!
        StateSignals batterySig = sig;
        batterySig.batterySaver = true;
        CHECK(!config_needs_render_worker(liquidCfg, batterySig, false, false));
        CHECK(!config_needs_render_worker(acrylicCfg, batterySig, false, false));
        CHECK(!config_needs_render_worker(blurCfg, batterySig, false, false));
        CHECK(!config_needs_render_worker(micaCfg, batterySig, false, false));
        StateSignals liveSig = sig;
        liveSig.liveWallpaperDetected = true;
        CHECK(config_needs_render_worker(liquidCfg, liveSig, false, false));
        CHECK(config_needs_render_worker(acrylicCfg, liveSig, false, false));
        CHECK(config_needs_render_worker(blurCfg, liveSig, false, false));
        CHECK(config_needs_render_worker(micaCfg, liveSig, false, false));
        // BatterySaver + live wallpaper still clamps down to T1 -> no render worker
        StateSignals liveBatterySig = liveSig;
        liveBatterySig.batterySaver = true;
        CHECK(!config_needs_render_worker(liquidCfg, liveBatterySig, false, false));
        CHECK(!config_needs_render_worker(micaCfg, liveBatterySig, false, false));

        // High contrast / transparency off / disabled config always false
        StateSignals hcSig = sig;
        hcSig.highContrast = true;
        CHECK(!config_needs_render_worker(liquidCfg, hcSig, false, false));
        CHECK(!config_needs_render_worker(liquidCfg, hcSig, false, true));
        StateSignals noTransp = sig;
        noTransp.transparencyEnabled = false;
        CHECK(!config_needs_render_worker(liquidCfg, noTransp, false, false));
        RoundlyConfigSnapshot disabledCfg = liquidCfg;
        disabledCfg.enabled = 0;
        CHECK(!config_needs_render_worker(disabledCfg, sig, false, false));
        CHECK(!config_needs_render_worker(disabledCfg, sig, false, true));

        // analysisPending forces render worker for otherwise T0/T1 configs
        CHECK(config_needs_render_worker(clearCfg, sig, false, true));
        CHECK(config_needs_render_worker(acrylicCfg, sig, false, true));
        CHECK(config_needs_render_worker(micaCfg, sig, false, true));
        CHECK(config_needs_render_worker(liquidCfg, batterySig, false, true));
        CHECK(config_needs_render_worker(liquidCfg, liveSig, false, true));
    }

    // 2. RenderLifecycleController state machine + budget classification
    {
        RenderLifecycleController lc;
        uint64_t remaining = 0;
        CHECK(lc.evaluate(false, false, 0, &remaining) == RenderLifecycleController::LifecycleAction::None);
        CHECK(remaining == 0);
        CHECK(lc.evaluate(true, false, 1000, &remaining) == RenderLifecycleController::LifecycleAction::StartRender);
        CHECK(lc.evaluate(true, true, 1000, &remaining) == RenderLifecycleController::LifecycleAction::None);
        CHECK(lc.evaluate(false, true, 1000, &remaining) == RenderLifecycleController::LifecycleAction::ScheduleIdleStop);
        CHECK(remaining == 30000);
        CHECK(lc.evaluate(false, true, 16000, &remaining) == RenderLifecycleController::LifecycleAction::ScheduleIdleStop);
        CHECK(remaining == 15000);
        CHECK(lc.evaluate(true, true, 20000, &remaining) == RenderLifecycleController::LifecycleAction::CancelIdleStop);
        CHECK(lc.evaluate(true, true, 20001, &remaining) == RenderLifecycleController::LifecycleAction::None);
        CHECK(lc.evaluate(false, true, 30000, &remaining) == RenderLifecycleController::LifecycleAction::ScheduleIdleStop);
        CHECK(remaining == 30000);
        CHECK(lc.evaluate(false, true, 59999, &remaining) == RenderLifecycleController::LifecycleAction::ScheduleIdleStop);
        CHECK(remaining == 1);
        CHECK(lc.evaluate(false, true, 60000, &remaining) == RenderLifecycleController::LifecycleAction::StopRenderIdle);

        // Intentional stop does not charge RenderRestartBudget; unexpected crash does.
        RenderRestartBudget budget;
        lc.mark_intentional_stop_started();
        CHECK(lc.intentional_stop_in_flight());
        if (lc.classify_exit() == RenderLifecycleController::ExitClassification::UnexpectedCrash) {
            budget.record_restart(1000);
        }
        CHECK(!lc.intentional_stop_in_flight());
        CHECK(budget.recent_count(1000) == 0);
        if (lc.classify_exit() == RenderLifecycleController::ExitClassification::UnexpectedCrash) {
            CHECK(budget.record_restart(2000));
        }
        CHECK(budget.recent_count(2000) == 1);
        CHECK(budget.record_restart(3000));
        CHECK(budget.record_restart(4000));
        CHECK(!budget.record_restart(5000));
        CHECK(budget.recent_count(5000) == 3);
    }

    // 3. ConfigStore read-only / --try mode
    {
        ScopedTempDir dir(L"r13_try");
        const fs::path cfgPath = dir.path / L"config.json";
        const std::string sentinel = "SENTINEL_CONFIG_BYTES_DO_NOT_TOUCH_0123456789";
        {
            std::ofstream out(cfgPath, std::ios::binary | std::ios::trunc);
            out.write(sentinel.data(), static_cast<std::streamsize>(sentinel.size()));
        }
        CHECK(fs::exists(cfgPath));
        ConfigStore store(cfgPath.wstring());
        store.set_read_only(true);
        CHECK(store.is_read_only());
        CHECK(store.save(make_try_mode_config()));
        std::ifstream in(cfgPath, std::ios::binary);
        std::string after((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(after == sentinel);
        size_t fileCount = 0;
        for (const auto& entry : fs::directory_iterator(dir.path)) {
            (void)entry;
            ++fileCount;
        }
        CHECK(fileCount == 1);

        const fs::path missingPath = dir.path / L"never_created" / L"config.json";
        ConfigStore missingStore(missingPath.wstring());
        missingStore.set_read_only(true);
        CHECK(missingStore.save(make_try_mode_config()));
        CHECK(!fs::exists(missingPath));
        CHECK(!fs::exists(missingPath.parent_path()));
    }

    // 4. make_try_mode_config + parse_daemon_cli_args
    {
        const RoundlyConfigSnapshot cfg = make_try_mode_config();
        const DecodedMaterialCode dm = decode_material_code(cfg.activePresetIndex);
        CHECK(cfg.protocolVersion == kProtocolVersion);
        CHECK(cfg.revision == 1u);
        CHECK(cfg.enabled == 1u);
        CHECK(dm.materialId == MaterialId::LiquidGlass);
        CHECK(static_cast<LayoutMode>(cfg.baseLayout.mode) == LayoutMode::Islands);
        CHECK(dm.compactPref == CompactDockPref::ThemeDefault);
        CHECK(!dm.adaptiveWallpaperColor);

        const DaemonCliOptions none = parse_daemon_cli_args({});
        CHECK(!none.selfCheck && !none.detachTap && !none.installAutostart && !none.uninstallAutostart && !none.tryMode);
        const DaemonCliOptions tryOpt = parse_daemon_cli_args({ L"--try" });
        CHECK(tryOpt.tryMode && !tryOpt.selfCheck && !tryOpt.detachTap);
        const DaemonCliOptions combo = parse_daemon_cli_args({ L"--self-check", L"--try", L"--detach-tap", L"--unknown" });
        CHECK(combo.selfCheck && combo.tryMode && combo.detachTap);
        CHECK(!combo.installAutostart && !combo.uninstallAutostart);

        // --try combined with autostart flags must neutralize autostart mutation
        const DaemonCliOptions tryAuto = parse_daemon_cli_args({ L"--try", L"--install-autostart", L"--uninstall-autostart" });
        CHECK(tryAuto.tryMode);
        CHECK(!tryAuto.installAutostart);
        CHECK(!tryAuto.uninstallAutostart);

        // Watchdog read-only mode (used under --try) never creates or modifies files on disk
        {
            ScopedTempDir wdDir(L"try_watchdog_ro");
            const fs::path nestedState = wdDir.path / L"never_created_subdir";
            Watchdog wdMissing(nestedState.wstring());
            wdMissing.set_read_only(true);
            CHECK(wdMissing.is_read_only());
            CHECK(wdMissing.initialize(1000));
            CHECK(wdMissing.mark_injection_started(1234, 1001));
            CHECK(wdMissing.has_injection_marker());
            CHECK(wdMissing.clear_injection_marker());
            CHECK(!wdMissing.has_injection_marker());
            wdMissing.on_explorer_exited(1002, CrashAttribution::ConfirmedRoundlyTap);
            wdMissing.on_explorer_exited(1003, CrashAttribution::ConfirmedRoundlyTap);
            CHECK(wdMissing.is_safe_mode());
            CHECK(wdMissing.reset_safe_mode());
            CHECK(!wdMissing.is_safe_mode());
            CHECK(!fs::exists(nestedState));

            // Pre-existing sentinel marker on disk must stay untouched under read-only Watchdog
            const fs::path existingMarker = wdDir.path / L"injecting.marker";
            {
                std::ofstream out(existingMarker, std::ios::binary | std::ios::trunc);
                out << "pid=999\nts=500\n";
            }
            Watchdog wdExisting(wdDir.path.wstring());
            wdExisting.set_read_only(true);
            CHECK(wdExisting.initialize(2000));
            CHECK(!wdExisting.is_safe_mode());
            CHECK(fs::exists(existingMarker));
            CHECK(!fs::exists(wdDir.path / L"crash_history.txt"));
            CHECK(!fs::exists(wdDir.path / L"safe_mode.flag"));
        }

        // Idle-stop -> restart -> subsequent unexpected crash must NOT be misclassified as intentional
        {
            RenderLifecycleController lc;
            RenderRestartBudget budget;
            uint64_t rem = 0;
            CHECK(lc.evaluate(false, true, 1000ull, &rem) == RenderLifecycleController::LifecycleAction::ScheduleIdleStop);
            CHECK(lc.evaluate(false, true, 31000ull, &rem) == RenderLifecycleController::LifecycleAction::StopRenderIdle);
            // Mirrors stop_render_for_idle(): intentional stop consumed immediately when watch is unregistered
            lc.mark_intentional_stop_started();
            CHECK(lc.classify_exit() == RenderLifecycleController::ExitClassification::IntentionalStop);
            CHECK(budget.recent_count(31000ull) == 0u);
            // Restarted render process later crashes unexpectedly
            CHECK(lc.evaluate(true, false, 40000ull, &rem) == RenderLifecycleController::LifecycleAction::StartRender);
            lc.note_process_started();
            CHECK(!lc.intentional_stop_in_flight());
            CHECK(lc.classify_exit() == RenderLifecycleController::ExitClassification::UnexpectedCrash);
            CHECK(budget.record_restart(45000ull));
            CHECK(budget.recent_count(45000ull) == 1u);
        }
    }

    // 5. execute_try_mode_teardown_ipc ordering against mock TAP / render pipe servers
    {
        const std::wstring tapPipe = make_test_pipe_name(L"try_tap");
        const std::wstring renderPipe = make_test_pipe_name(L"try_render");
        MockPipeServer tapServer(tapPipe, 0);
        MockPipeServer renderServer(renderPipe, 0);
        CHECK(tapServer.start());
        CHECK(renderServer.start());
        {
            IpcClientPool pool;
            CHECK(execute_try_mode_teardown_ipc(
                pool,
                tapPipe,
                renderPipe,
                true,
                true,
                IpcExpectedServer::Any,
                IpcExpectedServer::Any));
            const auto tapTypes = tapServer.received_types();
            const auto renderTypes = renderServer.received_types();
            CHECK(tapTypes.size() == 2);
            if (tapTypes.size() == 2) {
                CHECK(tapTypes[0] == RoundlyIpcMsgType::ResetTaskbar);
                CHECK(tapTypes[1] == RoundlyIpcMsgType::Detach);
            }
            CHECK(renderTypes.size() == 1);
            if (!renderTypes.empty()) {
                CHECK(renderTypes[0] == RoundlyIpcMsgType::ResetTaskbar);
            }

            // Tap-only teardown (render not running)
            tapServer.clear_received();
            CHECK(execute_try_mode_teardown_ipc(
                pool,
                tapPipe,
                renderPipe,
                true,
                false,
                IpcExpectedServer::Any,
                IpcExpectedServer::Any));
            const auto tapOnly = tapServer.received_types();
            CHECK(tapOnly.size() == 2);
            if (tapOnly.size() == 2) {
                CHECK(tapOnly[0] == RoundlyIpcMsgType::ResetTaskbar);
                CHECK(tapOnly[1] == RoundlyIpcMsgType::Detach);
            }
            CHECK(renderServer.received_types().size() == 1);

            // Nothing attached: no IPC traffic, still success
            tapServer.clear_received();
            CHECK(execute_try_mode_teardown_ipc(
                pool,
                tapPipe,
                renderPipe,
                false,
                false,
                IpcExpectedServer::Any,
                IpcExpectedServer::Any));
            CHECK(tapServer.received_types().empty());
            CHECK(renderServer.received_types().size() == 1);
            pool.clear();
        }
        tapServer.stop();
        renderServer.stop();
    }
}

void test_r13_modern_tray_menu() {
    std::printf("[TEST] R13 modern Windows 11 tray menu theme & Motion indicator...\n");

    // 1. PreferredAppMode resolution
    CHECK(resolve_tray_menu_app_mode(false, false) == PreferredAppMode::AllowDark);
    CHECK(resolve_tray_menu_app_mode(true, false) == PreferredAppMode::AllowDark);
    CHECK(resolve_tray_menu_app_mode(false, true) == PreferredAppMode::Default);
    CHECK(resolve_tray_menu_app_mode(true, true) == PreferredAppMode::Default);

    // 2. apply_tray_menu_theme on hidden top-level test HWND (safe, no crash)
    {
        const std::wstring clsName = L"RoundlyTestTrayThemeWnd_" + std::to_wstring(GetCurrentProcessId());
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = clsName.c_str();
        ATOM atom = RegisterClassExW(&wc);
        CHECK(atom != 0);
        HWND hwnd = CreateWindowExW(
            0, clsName.c_str(), L"", WS_OVERLAPPED, 0, 0, 10, 10,
            nullptr, nullptr, wc.hInstance, nullptr);
        CHECK(hwnd != nullptr);
        if (hwnd) {
            CHECK(apply_tray_menu_theme(hwnd, false, false));
            CHECK(apply_tray_menu_theme(hwnd, true, false));
            CHECK(apply_tray_menu_theme(hwnd, false, true));
            CHECK(apply_tray_menu_theme(hwnd, true, true));
            DestroyWindow(hwnd);
        }
        if (atom != 0) {
            UnregisterClassW(clsName.c_str(), wc.hInstance);
        }
    }

    // 3. Motion indicator present & disabled in both en-US and ru-RU
    {
        HMODULE hDaemonRes = LoadLibraryExW(ROUNDLYD_EXE_PATH, nullptr, LOAD_LIBRARY_AS_DATAFILE);
        CHECK(hDaemonRes != nullptr);
        const LANGID enUs = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
        const LANGID ruRu = MAKELANGID(LANG_RUSSIAN, SUBLANG_RUSSIAN_RUSSIA);
        const LANGID prevLang = GetThreadUILanguage();

        TrayMenuState st{};
        st.enabled = true;
        st.layoutMode = static_cast<uint32_t>(LayoutMode::Islands);
        st.activePresetIndex = encode_preset_schema4(
            MaterialId::LiquidGlass, 28u, CompactDockPref::ThemeDefault, false);
        st.liveWallpaperActive = true;

        uint32_t selectedMotion = 999u;
        TrayCallbacks motionCb{};
        motionCb.onSelectMotionProfile = [&](uint32_t p) { selectedMotion = p; };

        TrayIcon tray;
        tray.configure_menu(motionCb, st);

        auto check_live_wp_item = [&](LANGID lang, bool liveActive, const wchar_t* expectedText) {
            SetThreadUILanguage(lang);
            st.liveWallpaperActive = liveActive;
            tray.configure_menu(motionCb, st);
            HMENU hMenu = tray.build_context_menu(hDaemonRes);
            CHECK(hMenu != nullptr);
            if (hMenu) {
                // Interactive Motion & Feel submenu is present at index 6 when callback is wired.
                HMENU hMotion = GetSubMenu(hMenu, 6);
                CHECK(hMotion != nullptr && GetMenuItemCount(hMotion) == 3);
                const UINT state = GetMenuState(hMenu, TrayIcon::kCmdLiveWallpaperIndicator, MF_BYCOMMAND);
                if (liveActive) {
                    CHECK((state & MF_DISABLED) != 0u);
                    CHECK((state & MF_GRAYED) != 0u);
                    wchar_t buf[128]{};
                    const int len = GetMenuStringW(
                        hMenu, TrayIcon::kCmdLiveWallpaperIndicator, buf, static_cast<int>(std::size(buf)), MF_BYCOMMAND);
                    CHECK(len > 0);
                    CHECK(std::wstring(buf) == expectedText);
                } else {
                    CHECK(state == static_cast<UINT>(-1));
                }
                DestroyMenu(hMenu);
            }
        };

        check_live_wp_item(enUs, true, L"Live Wallpaper Capture: Active");
        check_live_wp_item(enUs, false, L"");
        check_live_wp_item(ruRu, true, L"\u0416\u0438\u0432\u044B\u0435 \u043E\u0431\u043E\u0438: \u0430\u043A\u0442\u0438\u0432\u043D\u044B");
        check_live_wp_item(ruRu, false, L"");
        tray.dispatch_command(TrayIcon::kCmdMotionBase + static_cast<UINT>(MotionProfile::Calm));
        CHECK(selectedMotion == static_cast<uint32_t>(MotionProfile::Calm));
        SetThreadUILanguage(prevLang);

        if (hDaemonRes) {
            FreeLibrary(hDaemonRes);
        }
    }
}

// ============================================================================
// R14-W2: Surface v2 daemon slice - scene cache, truth watchdog, ready confirm
// ============================================================================
void test_r14w2_surface_v2_daemon() {
    std::printf("[TEST] R14-W2 Surface v2 daemon: scene cache, truth watchdog, ready confirm...\n");

    const uint32_t kMon = 0x12FA5060u;
    const uint32_t kT2 = static_cast<uint32_t>(RenderTier::T2_BakedExact);
    const uint32_t kT3 = static_cast<uint32_t>(RenderTier::T3_LiveExact);
    const uint32_t kT1 = static_cast<uint32_t>(RenderTier::T1_CompositionLive);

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
    auto makeLayoutFrame = [](uint32_t monKey, uint32_t w, uint32_t h) {
        RoundlyLayoutFrame f{};
        f.protocolVersion = kProtocolVersion;
        f.monitorIndex = monKey;
        f.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        f.dpi = 96u;
        f.widthPx = w;
        f.heightPx = h;
        f.shapeCount = 1u;
        f.shapes[0] = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        return f;
    };
    auto makeSurfaceKey = [](uint64_t epoch, uint32_t mon, uint64_t gen) {
        SurfaceKey k{};
        k.workerEpoch = epoch;
        k.monitorKey = mon;
        k.surfaceGeneration = gen;
        return k;
    };
    auto makePresented = [](const SurfaceKey& key, uint64_t presentCount, uint32_t w, uint32_t h, uint32_t configRev) {
        RoundlyPresentedSurfacePayload p{};
        p.version = kSurfaceV2PayloadVersion;
        p.sizeBytes = sizeof(p);
        p.key = key;
        p.flags = kPresentedSurfaceAllFlags;
        p.presentCount = presentCount;
        p.layoutSignature = 12345ull;
        p.widthPx = w;
        p.heightPx = h;
        p.configRevision = configRev;
        p.backdropSource = static_cast<uint32_t>(PresentedBackdropSource::Wallpaper);
        return p;
    };

    // 1. MonitorSceneCache: full-scene {config, appearance, layout} record & replay.
    {
        MonitorSceneCache cache;
        const RoundlyConfigSnapshot cfg = make_default_config();
        cache.note_config(cfg);
        RoundlyConfigSnapshot outCfg{};
        CHECK(cache.config(outCfg));
        CHECK(outCfg.activePresetIndex == cfg.activePresetIndex);

        const RoundlyLayoutFrame f1 = makeLayoutFrame(kMon, 2560u, 48u);
        cache.note_layout_frame(f1);
        RoundlyLayoutFrame outFrame{};
        CHECK(cache.layout_frame(kMon, outFrame));
        CHECK(outFrame.widthPx == 2560u && outFrame.heightPx == 48u);
        CHECK(outFrame.shapeCount == 1u);

        // Latest resolved appearance is cached per monitor.
        MonitorAppearanceCoordinator coord(7777u);
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 500u, 1u), true));
        coord.note_layout_frame(kMon, 2560u, 48u);
        RoundlyConfigSnapshot evalCfg = make_default_config();
        evalCfg.revision = 7u;
        StateSignals sig{};
        sig.transparencyEnabled = true;
        const MonitorRoutingDecision dec = coord.evaluate_monitor(kMon, evalCfg, sig, true);
        CHECK(dec.valid && dec.needsRenderPrep);
        cache.note_appearance(kMon, dec.payload);
        RoundlyMonitorAppearancePayload outAp{};
        CHECK(cache.appearance(kMon, outAp));
        CHECK(outAp.serial == dec.payload.serial);

        // Scenario #1 (late worker start): the cache retains the full scene so a worker
        // that starts late still receives config + appearance + every cached layout frame.
        const std::vector<uint32_t> replayKeys = cache.monitors_with_layout();
        CHECK(replayKeys.size() == 1u && replayKeys[0] == kMon);

        // Scenario #4 (worker restart with unchanged layout): TAP layout dedup would skip
        // an identical frame, but the cache records every valid frame and replay
        // enumerates it regardless of prior deduplication.
        cache.note_layout_frame(f1);
        CHECK(cache.monitors_with_layout().size() == 1u);
        RoundlyLayoutFrame replayFrame{};
        CHECK(cache.layout_frame(kMon, replayFrame));
        CHECK(replayFrame.widthPx == 2560u && replayFrame.heightPx == 48u);

        // Transferred SurfaceKey + forwarded PresentedSurface recording.
        const SurfaceKey key = makeSurfaceKey(9001ull, kMon, 3ull);
        cache.note_transferred_key(kMon, key);
        SurfaceKey outKey{};
        CHECK(cache.transferred_key(kMon, outKey));
        CHECK(surface_keys_equal(outKey, key));
        // Invalid keys are rejected and never clobber a valid record.
        cache.note_transferred_key(kMon, SurfaceKey{});
        CHECK(cache.transferred_key(kMon, outKey));
        CHECK(surface_keys_equal(outKey, key));

        const RoundlyPresentedSurfacePayload pres = makePresented(key, 5ull, 2560u, 48u, 7u);
        cache.note_presented(kMon, pres);
        RoundlyPresentedSurfacePayload outPres{};
        CHECK(cache.presented(kMon, outPres));
        CHECK(outPres.presentCount == 5ull);
        cache.note_presented(kMon, RoundlyPresentedSurfacePayload{}); // invalid: rejected
        CHECK(cache.presented(kMon, outPres));
        CHECK(outPres.presentCount == 5ull);

        // remove_monitor drops per-monitor records; the global config survives.
        cache.remove_monitor(kMon);
        CHECK(!cache.layout_frame(kMon, outFrame));
        CHECK(cache.monitors_with_layout().empty());
        CHECK(cache.config(outCfg));
        cache.clear();
        CHECK(!cache.config(outCfg));
        CHECK(cache.monitor_count() == 0u);

        // Bounded capacity: never grows past kMaxMonitors.
        for (uint32_t i = 0u; i < MonitorSceneCache::kMaxMonitors + 4u; ++i) {
            cache.note_layout_frame(makeLayoutFrame(1000u + i, 100u, 100u));
        }
        CHECK(cache.monitor_count() <= MonitorSceneCache::kMaxMonitors);
    }

    // 2. SurfaceTruthWatchdog: bounded backoff (100/250/500/1000/2000 ms), > 1.5 s
    //    recovery escalation, 3 failed cycles -> honest T1 fallback.
    {
        SurfaceTruthWatchdog wd;
        const uint64_t t0 = 100000ull;
        CHECK(!wd.any_unconverged());

        wd.note_desired_tier(kMon, kT2, t0);
        CHECK(wd.any_unconverged());
        CHECK(wd.monitor_unconverged(kMon));
        CHECK(!wd.converged(kMon));

        // Backoff due times: cumulative delays 100, 250, 500, 1000, 2000 ms
        // -> attempts due at +100, +350, +850, +1850, +3850 ms from desire start.
        CHECK(wd.tick(t0 + 99u).empty());
        const auto a1 = wd.tick(t0 + 100u);
        CHECK(a1.size() == 1u && a1[0].action == SurfaceTruthWatchdog::Action::RetrySync);
        CHECK(a1[0].monitorKey == kMon);
        CHECK(wd.backoff_attempts(kMon) == 1u);
        CHECK(wd.tick(t0 + 349u).empty());
        const auto a2 = wd.tick(t0 + 350u);
        CHECK(a2.size() == 1u && a2[0].action == SurfaceTruthWatchdog::Action::RetrySync);
        CHECK(wd.tick(t0 + 849u).empty());
        const auto a3 = wd.tick(t0 + 850u);
        CHECK(a3.size() == 1u && a3[0].action == SurfaceTruthWatchdog::Action::RetrySync);
        CHECK(wd.backoff_attempts(kMon) == 3u);

        // > 1500 ms without TAP confirmation -> recovery cycle 1 (full scene replay).
        CHECK(wd.tick(t0 + 1500u).empty()); // strictly greater than 1500 ms required
        const auto c1 = wd.tick(t0 + 1501u);
        CHECK(c1.size() == 1u && c1[0].action == SurfaceTruthWatchdog::Action::RecoveryReplay);
        CHECK(c1[0].recoveryCycle == 1u);
        CHECK(wd.recovery_cycles(kMon) == 1u);

        // Backoff steps 4 and 5 still fire on the desire-anchored schedule.
        const auto a4 = wd.tick(t0 + 1850u);
        CHECK(a4.size() == 1u && a4[0].action == SurfaceTruthWatchdog::Action::RetrySync);
        CHECK(wd.backoff_attempts(kMon) == 4u);

        // Another > 1500 ms window -> recovery cycle 2 (owned worker restart).
        const auto c2 = wd.tick(t0 + 3002u);
        CHECK(c2.size() == 1u && c2[0].action == SurfaceTruthWatchdog::Action::RecoveryRestart);
        CHECK(c2[0].recoveryCycle == 2u);

        const auto a5 = wd.tick(t0 + 3850u);
        CHECK(a5.size() == 1u && a5[0].action == SurfaceTruthWatchdog::Action::RetrySync);
        CHECK(wd.backoff_attempts(kMon) == 5u);
        // Bounded: the schedule never exceeds 5 attempts.
        CHECK(wd.tick(t0 + 3900u).empty());

        // 3rd > 1500 ms window -> recovery cycle 3 (final attempt).
        const auto c3 = wd.tick(t0 + 4503u);
        CHECK(c3.size() == 1u && c3[0].action == SurfaceTruthWatchdog::Action::RecoveryFinal);
        CHECK(c3[0].recoveryCycle == 3u);
        CHECK(wd.recovery_cycles(kMon) == 3u);

        // 4th failed window -> honest T1 fallback; the watchdog stops immediately.
        const auto fb = wd.tick(t0 + 6004u);
        CHECK(fb.size() == 1u && fb[0].action == SurfaceTruthWatchdog::Action::FallbackT1);
        CHECK(wd.t1_fallback_latched(kMon));
        CHECK(!wd.any_unconverged());
        CHECK(wd.tick(t0 + 99999u).empty());
    }

    // 3. Convergence: TAP Applied with matching tier + kAppearanceSurfaceReady stops the
    //    watchdog immediately; a new failure after convergence gets a fresh budget.
    {
        SurfaceTruthWatchdog wd;
        const uint64_t t0 = 200000ull;
        wd.note_desired_tier(kMon, kT2, t0);
        CHECK(wd.any_unconverged());

        // Applied without surface-ready -> still unconverged.
        wd.note_tap_applied(kMon, kT2, false, t0 + 10u);
        CHECK(wd.any_unconverged());
        // Applied with a mismatched tier -> still unconverged.
        wd.note_tap_applied(kMon, kT1, true, t0 + 20u);
        CHECK(wd.any_unconverged());
        // Applied with matching tier + surface ready -> converged, zero idle timer.
        wd.note_tap_applied(kMon, kT2, true, t0 + 30u);
        CHECK(!wd.any_unconverged());
        CHECK(wd.converged(kMon));
        CHECK(wd.tick(t0 + 40u).empty());

        // New failure after convergence -> fresh backoff + recovery budget.
        wd.note_tap_applied(kMon, kT2, false, t0 + 50u);
        CHECK(wd.any_unconverged());
        CHECK(wd.recovery_cycles(kMon) == 0u);
        CHECK(wd.backoff_attempts(kMon) == 0u);
        const auto r1 = wd.tick(t0 + 150u);
        CHECK(r1.size() == 1u && r1[0].action == SurfaceTruthWatchdog::Action::RetrySync);

        // Desire cleared (disabled / SafeMode / T0 / T1) -> watchdog stops.
        wd.note_desired_tier(kMon, 0u, t0 + 160u);
        CHECK(!wd.any_unconverged());
        CHECK(wd.tick(t0 + 170u).empty());

        // Re-desire starts a fresh phase with a fresh budget.
        wd.note_desired_tier(kMon, kT3, t0 + 180u);
        CHECK(wd.any_unconverged());
        CHECK(wd.backoff_attempts(kMon) == 0u);
        CHECK(wd.recovery_cycles(kMon) == 0u);

        wd.remove_monitor(kMon);
        CHECK(!wd.any_unconverged());

        // reset() clears everything (SetConfig / reattach / power-resume path).
        wd.note_desired_tier(kMon, kT2, t0 + 190u);
        CHECK(wd.any_unconverged());
        wd.reset();
        CHECK(!wd.any_unconverged());
    }

    // 4. Honest T1 fallback latch: explicit non-None SurfaceUnavailable reason visible in
    //    the resolved appearance; cleared on config change / explorer session change.
    {
        MonitorAppearanceCoordinator coord(8888u);
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 500u, 1u), true));
        coord.note_layout_frame(kMon, 2560u, 48u);
        RoundlyConfigSnapshot cfg = make_default_config();
        cfg.revision = 7u;
        StateSignals sig{};
        sig.transparencyEnabled = true;

        const MonitorRoutingDecision before = coord.evaluate_monitor(kMon, cfg, sig, true);
        CHECK(before.valid && before.needsRenderPrep);
        CHECK(before.payload.effectiveTier == kT2 || before.payload.effectiveTier == kT3);

        // Latch the fallback (watchdog FallbackT1 action); idempotent on repeat.
        CHECK(coord.latch_t1_fallback(kMon));
        CHECK(coord.t1_fallback_latched(kMon));
        CHECK(!coord.latch_t1_fallback(kMon));

        // evaluate_monitor now routes to honest T1 with an explicit non-None reason.
        const MonitorRoutingDecision after = coord.evaluate_monitor(kMon, cfg, sig, true);
        CHECK(after.valid);
        CHECK(!after.needsRenderPrep);
        CHECK(!after.needSurfaceTransfer);
        CHECK(after.payload.effectiveTier == kT1);
        CHECK(after.payload.fallbackReason ==
              static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable));
        CHECK(after.payload.fallbackReason !=
              static_cast<uint32_t>(AppearanceFallbackReason::None));
        CHECK((after.payload.flags & kAppearanceSurfaceReady) == 0u);
        CHECK(after.payload.phase == static_cast<uint32_t>(AppearancePhase::ApplyTap));

        // Reset on config change (SetConfig path) restores T2/T3 routing.
        coord.clear_all_t1_fallbacks();
        CHECK(!coord.t1_fallback_latched(kMon));
        const MonitorRoutingDecision recovered = coord.evaluate_monitor(kMon, cfg, sig, true);
        CHECK(recovered.valid && recovered.needsRenderPrep);
        CHECK(recovered.payload.effectiveTier == kT2 || recovered.payload.effectiveTier == kT3);

        // Explorer reattach also clears the latch.
        CHECK(coord.latch_t1_fallback(kMon));
        coord.on_explorer_session_changed();
        CHECK(!coord.t1_fallback_latched(kMon));
    }

    // 5. Scenario #3/#5: presented-surface tracking, stale rejection after resize /
    //    generation bump, retired workerEpoch detection, watchdog-driven recovery.
    {
        MonitorAppearanceCoordinator coord(9999u);
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 500u, 1u), true));
        coord.note_layout_frame(kMon, 2560u, 48u);

        const SurfaceKey keyV1 = makeSurfaceKey(500ull, kMon, 1ull);
        coord.note_surface_v2_transferred(kMon, keyV1);
        SurfaceKey outKey{};
        CHECK(coord.transferred_surface_key(kMon, outKey));
        CHECK(surface_keys_equal(outKey, keyV1));

        // First PresentedSurface forward recorded (scenario #3 happy path).
        const RoundlyPresentedSurfacePayload pres1 = makePresented(keyV1, 1ull, 2560u, 48u, 7u);
        coord.note_presented_surface_forwarded(kMon, pres1);
        RoundlyPresentedSurfacePayload outPres{};
        CHECK(coord.forwarded_presented_surface(kMon, outPres));
        CHECK(outPres.presentCount == 1ull);

        // Scenario #5: after a resize bumps the surface generation, an old-generation
        // payload is stale and must be rejected.
        const SurfaceKey keyV2 = makeSurfaceKey(500ull, kMon, 2ull);
        const RoundlyPresentedSurfacePayload presGen2 = makePresented(keyV2, 1ull, 2560u, 48u, 7u);
        coord.note_presented_surface_forwarded(kMon, presGen2);
        const RoundlyPresentedSurfacePayload oldGen = makePresented(keyV1, 5ull, 2560u, 48u, 7u);
        CHECK(is_presented_surface_stale(presGen2, oldGen));
        CHECK(!is_presented_surface_stale(presGen2, presGen2));

        // Lower presentCount on the same generation -> stale.
        const RoundlyPresentedSurfacePayload presCount2 = makePresented(keyV2, 2ull, 2560u, 48u, 7u);
        coord.note_presented_surface_forwarded(kMon, presCount2);
        const RoundlyPresentedSurfacePayload olderCount = makePresented(keyV2, 1ull, 2560u, 48u, 7u);
        CHECK(is_presented_surface_stale(presCount2, olderCount));
        // Lower configRevision on the same generation+count -> stale.
        const RoundlyPresentedSurfacePayload olderRev = makePresented(keyV2, 2ull, 2560u, 48u, 6u);
        CHECK(is_presented_surface_stale(presCount2, olderRev));
        // Different monitor key or different workerEpoch -> not suppressed by this check.
        const RoundlyPresentedSurfacePayload otherMon =
            makePresented(makeSurfaceKey(500ull, 0xABCDEF01u, 1ull), 1ull, 100u, 100u, 7u);
        CHECK(!is_presented_surface_stale(presCount2, otherMon));
        const RoundlyPresentedSurfacePayload otherEpoch =
            makePresented(makeSurfaceKey(999ull, kMon, 2ull), 1ull, 2560u, 48u, 7u);
        CHECK(!is_presented_surface_stale(presCount2, otherEpoch));

        // Retired workerEpoch: a newer analysis epoch retires older presented payloads.
        CHECK(coord.analysis_worker_epoch(kMon) == 500ull);
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon, 900ull, 1u), true));
        CHECK(coord.analysis_worker_epoch(kMon) == 900ull);
        CHECK(presGen2.key.workerEpoch < coord.analysis_worker_epoch(kMon));

        // Scenario #3 recovery: while TAP never confirmed, the watchdog stays unconverged
        // and its RetrySync action drives the SyncPresentedSurface re-query path.
        SurfaceTruthWatchdog wd;
        const uint64_t t0 = 300000ull;
        wd.note_desired_tier(kMon, kT2, t0);
        const auto actions = wd.tick(t0 + 100u);
        CHECK(actions.size() == 1u && actions[0].action == SurfaceTruthWatchdog::Action::RetrySync);
        CHECK(wd.any_unconverged());

        // Invalidating the surface (resize / worker stop) drops the v2 records.
        coord.mark_surface_transferred(kMon, false);
        CHECK(!coord.transferred_surface_key(kMon, outKey));
        CHECK(!coord.forwarded_presented_surface(kMon, outPres));
    }

    // 6. MotionRouter requireDeliveryConfirm: TAP delivery failure must NOT lose Ready.
    {
        const uint64_t hz = kMotionQpcHzDefault;
        auto ms = [hz](uint32_t v) { return motion_ms_to_qpc(v, hz); };
        const uint64_t t0 = 1000000u;

        const RoundlyMotionCapsPayload all{ kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        auto makeRouter = [&]() {
            MotionRouter router;
            router.note_peer_caps(MotionPeer::Tap, true, all);
            router.note_peer_caps(MotionPeer::Render, true, all);
            return router;
        };
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t bytes = motion_plan_wire_size(1u);
        RoundlyMotionPlanHeader plan{};
        plan.monitorKey = kMon;
        plan.epoch = 1u;
        plan.generation = 1u;
        plan.durationMs = 160u;
        plan.count = 1u;
        plan.transitionId = 42u;
        plan.startQpc = t0;
        auto makeState = [&](SurfaceStateKind kind, uint64_t transitionId) {
            RoundlySurfaceStatePayload s{};
            s.monitorKey = kMon;
            s.epoch = 1u;
            s.generation = 1u;
            s.transitionId = transitionId;
            s.state = static_cast<uint32_t>(kind);
            return s;
        };

        MotionRouter router = makeRouter();
        CHECK(router.route_plan(plan, &rec, bytes, t0 + ms(1u), hz).accepted);
        CHECK(router.route_surface_state(
            makeState(SurfaceStateKind::Prepare, 42u), t0 + ms(10u), hz, true).accepted);

        // Ready with requireDeliveryConfirm=true: accepted+forward but NOT yet committed.
        const MotionRouteDecision r1 = router.route_surface_state(
            makeState(SurfaceStateKind::Ready, 42u), t0 + ms(20u), hz, true);
        CHECK(r1.accepted && r1.forward);
        CHECK(!router.monitor_state(kMon).surfaceReady);
        CHECK(router.monitor_state(kMon).readyDeliveryPending);
        CHECK(router.monitor_state(kMon).pendingReadyTransitionId == 42u);
        CHECK(router.monitor_state(kMon).hasPreparedSurface);

        // Duplicate Prepare while Ready delivery is pending re-forwards (worker re-arms).
        const MotionRouteDecision p2 = router.route_surface_state(
            makeState(SurfaceStateKind::Prepare, 42u), t0 + ms(25u), hz, true);
        CHECK(p2.accepted && p2.forward);

        // TAP delivery failed -> retry of the same Ready forwards cleanly (no DuplicateReady).
        router.note_surface_ready_delivery_failed(kMon, 42u);
        CHECK(!router.monitor_state(kMon).readyDeliveryPending);
        const MotionRouteDecision r2 = router.route_surface_state(
            makeState(SurfaceStateKind::Ready, 42u), t0 + ms(30u), hz, true);
        CHECK(r2.accepted && r2.forward);
        CHECK(r2.reason == MotionRejectReason::None);
        CHECK(router.monitor_state(kMon).readyDeliveryPending);

        // Retry while still pending (before confirm) also forwards.
        const MotionRouteDecision r3 = router.route_surface_state(
            makeState(SurfaceStateKind::Ready, 42u), t0 + ms(40u), hz, true);
        CHECK(r3.accepted && r3.forward);

        // expire_prepared_surface must NOT wipe an in-flight unconfirmed Ready delivery,
        // even if the prepare deadline elapses while TAP pipe delivery is completing.
        CHECK(!router.expire_prepared_surface(kMon, t0 + ms(2000u), hz));
        CHECK(router.monitor_state(kMon).readyDeliveryPending);

        // TAP Acks -> confirm commits the surface as ready/in-use.
        CHECK(router.confirm_surface_ready_delivered(kMon, 42u));
        CHECK(router.monitor_state(kMon).surfaceReady);
        CHECK(router.monitor_state(kMon).surfaceInUse);
        CHECK(router.monitor_state(kMon).readyTransitionId == 42u);
        CHECK(!router.monitor_state(kMon).readyDeliveryPending);
        CHECK(!router.monitor_state(kMon).hasPreparedSurface);

        // After confirmation, a duplicate Ready is rejected as DuplicateReady.
        const MotionRouteDecision r4 = router.route_surface_state(
            makeState(SurfaceStateKind::Ready, 42u), t0 + ms(50u), hz, true);
        CHECK(!r4.accepted);
        CHECK(r4.reason == MotionRejectReason::DuplicateReady);

        // confirm is idempotent for an already-committed Ready.
        CHECK(router.confirm_surface_ready_delivered(kMon, 42u));

        // note_surface_ready_delivery_failed also rolls back an optimistically committed
        // Ready (requireDeliveryConfirm == false) so retries forward cleanly.
        MotionRouter router2 = makeRouter();
        CHECK(router2.route_plan(plan, &rec, bytes, t0 + ms(1u), hz).accepted);
        CHECK(router2.route_surface_state(
            makeState(SurfaceStateKind::Prepare, 42u), t0 + ms(10u), hz).accepted);
        const MotionRouteDecision o1 = router2.route_surface_state(
            makeState(SurfaceStateKind::Ready, 42u), t0 + ms(20u), hz);
        CHECK(o1.accepted && o1.forward);
        CHECK(router2.monitor_state(kMon).surfaceReady);
        router2.note_surface_ready_delivery_failed(kMon, 42u);
        CHECK(!router2.monitor_state(kMon).surfaceReady);
        const MotionRouteDecision o2 = router2.route_surface_state(
            makeState(SurfaceStateKind::Ready, 42u), t0 + ms(30u), hz);
        CHECK(o2.accepted && o2.forward);
        CHECK(o2.reason == MotionRejectReason::None);
        CHECK(router2.monitor_state(kMon).surfaceReady);
    }

    // 7. DispatchKind::SyncPresentedSurface is replaceable per monitorKey.
    {
        CHECK(DaemonDispatchQueue::is_replaceable(DispatchKind::SyncPresentedSurface));
        DaemonDispatchQueue q;
        DispatchItem a{};
        a.kind = DispatchKind::SyncPresentedSurface;
        a.monitorKey = kMon;
        DispatchItem b = a;
        b.monitorKey = kMon + 1u;
        q.enqueue(a);
        q.enqueue(b);
        q.enqueue(a); // same kind+key: coalesced in place
        CHECK(q.size() == 2u);
        CHECK(q.contains(DispatchKind::SyncPresentedSurface, kMon));
        CHECK(q.contains(DispatchKind::SyncPresentedSurface, kMon + 1u));

        // PushConfig coalescing: a renderOnly push must NEVER downgrade an already-queued
        // TAP+Render PushConfig (renderOnly=false), while a full push upgrades renderOnly=true.
        DaemonDispatchQueue cfgQ;
        DispatchItem fullPush{};
        fullPush.kind = DispatchKind::PushConfig;
        fullPush.config.revision = 10u;
        fullPush.renderOnly = false;
        DispatchItem renderOnlyPush = fullPush;
        renderOnlyPush.config.revision = 11u;
        renderOnlyPush.renderOnly = true;
        cfgQ.enqueue(fullPush);
        cfgQ.enqueue(renderOnlyPush);
        CHECK(cfgQ.size() == 1u);
        DispatchItem poppedCfg{};
        CHECK(cfgQ.pop_front(poppedCfg));
        CHECK(!poppedCfg.renderOnly && poppedCfg.config.revision == 11u);

        cfgQ.enqueue(renderOnlyPush);
        fullPush.config.revision = 12u;
        cfgQ.enqueue(fullPush);
        CHECK(cfgQ.pop_front(poppedCfg));
        CHECK(!poppedCfg.renderOnly && poppedCfg.config.revision == 12u);
    }

    // 8. Surface v2 wire contract: built payloads pass the locked shared validators.
    {
        const SurfaceKey key = makeSurfaceKey(4242ull, kMon, 7ull);
        CHECK(is_valid_surface_key(key));
        CHECK(sizeof(RoundlySurfaceTransferV2Payload) == 60u);
        CHECK(sizeof(RoundlyPresentedSurfacePayload) == 64u);

        RoundlySurfaceTransferV2Payload tv2{};
        tv2.version = kSurfaceV2PayloadVersion;
        tv2.sizeBytes = sizeof(tv2);
        tv2.key = key;
        tv2.flags = 0u;
        tv2.transferSerial = 1ull;
        tv2.surfaceHandleValue = 0xDEADBEEFull;
        tv2.targetPid = 1234u;
        tv2.widthPx = 2560u;
        tv2.heightPx = 48u;
        CHECK(is_valid_surface_transfer_v2_payload(tv2));

        const RoundlyPresentedSurfacePayload pres = makePresented(key, 3ull, 2560u, 48u, 7u);
        CHECK(is_valid_presented_surface_payload(pres));
        CHECK(are_surface_v2_records_compatible(key, 2560u, 48u, pres));
        CHECK(!are_surface_v2_records_compatible(key, 1920u, 48u, pres));
        CHECK(are_surface_v2_records_compatible(key, 2560u, 48u, pres, 2560u, 48u));
        CHECK(!are_surface_v2_records_compatible(key, 2560u, 48u, pres, 1920u, 48u));
    }
}

} // namespace

void test_ipc_peer_role_offline() {
    std::printf("[TEST] IPC peer role offline classification...\n");
    wchar_t sysDir[MAX_PATH]{};
    const UINT sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
    CHECK(sysLen > 0 && sysLen < MAX_PATH);
    if (sysLen == 0 || sysLen >= MAX_PATH) return;
    const fs::path pingSrc = fs::path(sysDir) / L"PING.EXE";
    CHECK(fs::exists(pingSrc));
    if (!fs::exists(pingSrc)) return;

    ScopedTempDir dir(L"ipc_peer_roles");
    const fs::path settingsExe = dir.path / L"Roundly.Settings.exe";
    const fs::path daemonExe = dir.path / L"roundlyd.exe";
    const fs::path unknownExe = dir.path / L"not_a_roundly_peer.exe";
    CHECK(CopyFileW(pingSrc.c_str(), settingsExe.c_str(), FALSE) != FALSE);
    CHECK(CopyFileW(pingSrc.c_str(), daemonExe.c_str(), FALSE) != FALSE);
    CHECK(CopyFileW(pingSrc.c_str(), unknownExe.c_str(), FALSE) != FALSE);

    auto launch = [](const fs::path& exe) -> HANDLE {
        std::wstring cmd = L"\"" + exe.wstring() + L"\" -n 30 127.0.0.1";
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return nullptr;
        }
        CloseHandle(pi.hThread);
        return pi.hProcess;
    };

    HANDLE hSettings = launch(settingsExe);
    HANDLE hDaemon = launch(daemonExe);
    HANDLE hUnknown = launch(unknownExe);
    CHECK(hSettings != nullptr && hDaemon != nullptr && hUnknown != nullptr);
    if (hSettings) {
        const DWORD settingsPid = GetProcessId(hSettings);
        const DWORD daemonPid = hDaemon ? GetProcessId(hDaemon) : 0;
        const DWORD unknownPid = hUnknown ? GetProcessId(hUnknown) : 0;
        IpcPeerRole settingsRole = IpcPeerRole::Unknown;
        for (int i = 0; i < 40; ++i) {
            settingsRole = ipc_classify_peer_role(settingsPid);
            if (settingsRole == IpcPeerRole::Settings) break;
            Sleep(50);
        }
        CHECK(settingsRole == IpcPeerRole::Settings);
        CHECK(ipc_role_allowed_for_message(settingsRole, RoundlyIpcMsgType::GetStatus));
        CHECK(ipc_role_allowed_for_message(settingsRole, RoundlyIpcMsgType::SetConfig));
        if (daemonPid != 0) {
            IpcPeerRole daemonRole = IpcPeerRole::Unknown;
            for (int i = 0; i < 40; ++i) {
                daemonRole = ipc_classify_peer_role(daemonPid);
                if (daemonRole == IpcPeerRole::Daemon) break;
                Sleep(50);
            }
            CHECK(daemonRole == IpcPeerRole::Daemon);
            CHECK(ipc_detach_client_allowed(daemonPid, 12345u));
            CHECK(ipc_detach_client_allowed(daemonPid, daemonPid));
        }
        if (unknownPid != 0) {
            CHECK(ipc_classify_peer_role(unknownPid) == IpcPeerRole::Unknown);
        }
        CHECK(!ipc_detach_client_allowed(settingsPid, 12345u));
        if (daemonPid != 0) {
            CHECK(!ipc_detach_client_allowed(settingsPid, daemonPid));
        }
        CHECK(!ipc_detach_client_allowed(0, 0));
    }
    auto stop = [](HANDLE h) {
        if (!h) return;
        TerminateProcess(h, 0);
        WaitForSingleObject(h, 2000);
        CloseHandle(h);
    };
    stop(hSettings);
    stop(hDaemon);
    stop(hUnknown);
}

void test_ga1c_ipc_surface_and_power_recovery() {
    std::printf("[TEST] GA-1C single-connection persistent IPC, TapSurfaceV2Tracker AlreadyReleased, S0ix watchdog & DeviceLost...\n");

    // 1. Single-connection persistent IPC: 2 concurrent callers (simulating dispatchWorker_ +
    //    motionDispatchWorker_) serialize on 1 handle with ZERO 2-handle HoL stall.
    {
        const std::wstring pipeName = make_test_pipe_name(L"ga1c_no_hol");
        MockPipeServer server(pipeName, 0);
        CHECK(server.start());
        {
            IpcClientPool pool;
            std::atomic<int> okCount{ 0 };
            const auto t0 = std::chrono::steady_clock::now();
            auto worker = [&]() {
                for (int i = 0; i < 20; ++i) {
                    RoundlyIpcHeader hdr{};
                    std::vector<uint8_t> payload;
                    if (pool.request(pipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr, payload, 1500, IpcExpectedServer::Any) &&
                        hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                        okCount.fetch_add(1, std::memory_order_acq_rel);
                    }
                }
            };
            std::thread t1(worker);
            std::thread t2(worker);
            t1.join();
            t2.join();
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            CHECK(okCount.load() == 40);
            CHECK(server.accepted_count() == 1);
            CHECK(server.request_count() == 40);
            CHECK(pool.stats().activeConnections == 1);
            CHECK(elapsedMs < 800);
            pool.clear();
        }
        server.stop();
    }

    // 2. FILE_FLAG_FIRST_PIPE_INSTANCE blocks duplicate server on the same pipe name,
    //    and DaemonIpcServer serves persistent bursts while yielding immediately to a 2nd client.
    {
        const std::wstring pipeName = make_test_pipe_name(L"ga1c_first_inst");
        DaemonIpcServer server1;
        DaemonIpcHandlers h1{};
        CHECK(server1.start(pipeName, std::move(h1)));

        DaemonIpcServer server2;
        DaemonIpcHandlers h2{};
        CHECK(!server2.start(pipeName, std::move(h2)));

        // Open persistent client 1 and send 3 requests on the same handle.
        HANDLE p1 = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, kIpcClientCreateFileFlags, nullptr);
        CHECK(p1 != INVALID_HANDLE_VALUE);
        HANDLE ev1 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(ev1 != nullptr);
        if (p1 != INVALID_HANDLE_VALUE && ev1) {
            for (int i = 0; i < 3; ++i) {
                RoundlyIpcHeader hdr{};
                std::vector<uint8_t> payload;
                const ULONGLONG dl = GetTickCount64() + 1000ull;
                CHECK(ipc_send_message_overlapped(p1, RoundlyIpcMsgType::Ping, nullptr, 0, ev1, dl));
                CHECK(ipc_recv_message_overlapped(p1, hdr, payload, ev1, dl));
                CHECK(hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            }
            // While client 1 keeps its handle open, client 2 connects and must not starve.
            const auto t0 = std::chrono::steady_clock::now();
            RoundlyIpcHeader hdr2{};
            std::vector<uint8_t> payload2;
            CHECK(ipc_client_request(pipeName, RoundlyIpcMsgType::Ping, nullptr, 0, hdr2, payload2, 1000));
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0).count();
            CHECK(hdr2.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(elapsedMs < 500);
        }
        if (ev1) CloseHandle(ev1);
        if (p1 != INVALID_HANDLE_VALUE) CloseHandle(p1);
        server1.stop();
    }

    // 3. Stale MotionPlan (gen=68 after gen=69 Ack) & protocol error does NOT wipe MotionCaps.
    {
        MotionRouter router;
        const RoundlyMotionCapsPayload caps{
            kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface
        };
        router.note_peer_caps(MotionPeer::Tap, true, caps);
        router.note_peer_caps(MotionPeer::Render, true, caps);
        CHECK(router.can_forward_plan());

        const uint64_t hz = kMotionQpcHzDefault;
        const uint64_t t0 = 5000000ull;
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 0.0f, 0.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        rec.to = RoundlyShapeRect{ 0.0f, 40.0f, 48.0f, 48.0f, 24.0f, 4.0f, 1u, 0u };
        const size_t wireBytes = motion_plan_wire_size(1u);

        RoundlyMotionPlanHeader h69{};
        h69.monitorKey = 1001u;
        h69.epoch = 1u;
        h69.generation = 69u;
        h69.transitionId = 690u;
        h69.startQpc = t0;
        h69.durationMs = 200u;
        h69.count = 1u;
        const auto d69 = router.route_plan(h69, &rec, wireBytes, t0, hz);
        CHECK(d69.accepted && d69.forward);

        // Stale gen=68 arrives after gen=69 Ack -> rejected as StaleGeneration, caps stay intact!
        RoundlyMotionPlanHeader h68 = h69;
        h68.generation = 68u;
        h68.transitionId = 680u;
        const auto d68 = router.route_plan(h68, &rec, wireBytes, t0 + 1000u, hz);
        CHECK(!d68.accepted && d68.reason == MotionRejectReason::StaleGeneration);
        CHECK(router.can_forward_plan());
        CHECK(router.peer_caps(MotionPeer::Render).negotiated);

        // Subsequent gen=70 still succeeds cleanly without renegotiation.
        RoundlyMotionPlanHeader h70 = h69;
        h70.generation = 70u;
        h70.transitionId = 700u;
        const auto d70 = router.route_plan(h70, &rec, wireBytes, t0 + 2000u, hz);
        CHECK(d70.accepted && d70.forward);
    }

    // 4. TapSurfaceV2Tracker: AlreadyReleased on replayed closed handle (zero DUPLICATE_CLOSE_SOURCE)
    //    and explicit surface invalidation (on_invalidated).
    {
        roundly::tap::TapSurfaceV2Tracker tracker;
        const uint32_t mon = 2002u;
        auto makeTransfer = [mon](uint64_t epoch, uint64_t gen, uint64_t serial, uint64_t handle) {
            RoundlySurfaceTransferV2Payload p{};
            p.version = kSurfaceV2PayloadVersion;
            p.sizeBytes = sizeof(p);
            p.key = SurfaceKey{ epoch, mon, gen };
            p.flags = 0u;
            p.transferSerial = serial;
            p.surfaceHandleValue = handle;
            p.targetPid = 4242u;
            p.widthPx = 1920u;
            p.heightPx = 48u;
            return p;
        };
        auto makePres = [mon](uint64_t epoch, uint64_t gen, uint64_t count) {
            RoundlyPresentedSurfacePayload p{};
            p.version = kSurfaceV2PayloadVersion;
            p.sizeBytes = sizeof(p);
            p.key = SurfaceKey{ epoch, mon, gen };
            p.flags = kPresentedSurfaceAllFlags;
            p.presentCount = count;
            p.layoutSignature = 0x5555ull;
            p.widthPx = 1920u;
            p.heightPx = 48u;
            p.configRevision = 1u;
            p.backdropSource = static_cast<uint32_t>(PresentedBackdropSource::Wallpaper);
            return p;
        };

        // Accept and bind handle 0xA001 on epoch=100, gen=1, serial=1 (TAP closes the Win32 HANDLE).
        const auto t1 = makeTransfer(100ull, 1ull, 1ull, 0xA001ull);
        CHECK(tracker.on_transfer_v2(t1, false).disposition ==
              roundly::tap::TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, t1.key, t1.transferSerial, t1.surfaceHandleValue, 1920u, 48u));
        CHECK(tracker.on_presented(makePres(100ull, 1ull, 1ull)) ==
              roundly::tap::TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.is_ready_for_display(mon, 1920u, 48u));

        // Explicit surface invalidation immediately clears display readiness.
        const auto inv = make_invalidated_presented_surface_payload(100ull, mon, 1ull, 0ull);
        CHECK(tracker.on_invalidated(inv));
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));

        // New worker epoch=200 arrives with a fresh handle 0xB002.
        const auto t2 = makeTransfer(200ull, 1ull, 1ull, 0xB002ull);
        CHECK(tracker.on_transfer_v2(t2, false).disposition ==
              roundly::tap::TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, t2.key, t2.transferSerial, t2.surfaceHandleValue, 1920u, 48u));

        // Replayed t1 from retired epoch=100 for already-closed handle 0xA001 MUST return
        // AlreadyReleased (Ack) instead of RejectedStale, so Daemon never runs DUPLICATE_CLOSE_SOURCE!
        const auto replayOldEpoch = tracker.on_transfer_v2(t1, true);
        CHECK(replayOldEpoch.disposition == roundly::tap::TapSurfaceV2TransferDisposition::AlreadyReleased);
        CHECK(!replayOldEpoch.closeCandidate);

        // Unknown handle from retired epoch still returns RejectedStale.
        const auto unknownOld = makeTransfer(100ull, 2ull, 2ull, 0xDEADull);
        CHECK(tracker.on_transfer_v2(unknownOld, true).disposition ==
              roundly::tap::TapSurfaceV2TransferDisposition::RejectedStale);
    }

    // 5. S0ix / Lock / RDP watchdog freeze + 12s startup grace + progress-aware suppression +
    //    reversible T1 fallback latch + exit-code-3 DeviceLost classification.
    {
        const uint32_t mon = 0x55667788u;
        const uint32_t kT2 = static_cast<uint32_t>(RenderTier::T2_BakedExact);
        SurfaceTruthWatchdog wd;
        const uint64_t t0 = 500000ull;

        wd.note_desired_tier(mon, kT2, t0);
        CHECK(wd.any_unconverged());

        // Freeze during S0ix / Lock / RDP disconnect: 1 hour passes with zero escalations!
        wd.set_paused(true, t0 + 400u);
        CHECK(wd.is_paused());
        CHECK(!wd.any_unconverged());
        CHECK(wd.tick(t0 + 3600000u).empty());
        CHECK(wd.recovery_cycles(mon) == 0u);
        CHECK(!wd.t1_fallback_latched(mon));

        // Resume shifts anchors by paused duration: immediate tick does NOT escalate!
        wd.set_paused(false, t0 + 3600400u);
        CHECK(!wd.is_paused());
        CHECK(wd.any_unconverged());
        const auto afterResume = wd.tick(t0 + 3600500u);
        for (const auto& a : afterResume) {
            CHECK(a.action == SurfaceTruthWatchdog::Action::RetrySync);
        }
        CHECK(wd.recovery_cycles(mon) == 0u);

        // Startup grace (12s): suppresses RecoveryReplay/RecoveryRestart while worker starts.
        SurfaceTruthWatchdog wdGrace;
        wdGrace.note_desired_tier(mon, kT2, t0);
        wdGrace.note_worker_starting(mon, t0);
        const auto midGrace = wdGrace.tick(t0 + 5000u);
        CHECK(wdGrace.recovery_cycles(mon) == 0u);
        for (const auto& a : midGrace) {
            CHECK(a.action == SurfaceTruthWatchdog::Action::RetrySync);
        }

        // Progress-aware suppression: advancing token every 1000ms prevents kill/escalation.
        SurfaceTruthWatchdog wdProg;
        wdProg.note_desired_tier(mon, kT2, t0);
        for (uint64_t step = 1; step <= 5; ++step) {
            wdProg.note_progress(mon, step, t0 + step * 1000u);
            const auto acts = wdProg.tick(t0 + step * 1000u + 100u);
            for (const auto& a : acts) {
                CHECK(a.action == SurfaceTruthWatchdog::Action::RetrySync);
            }
        }
        CHECK(wdProg.recovery_cycles(mon) == 0u);

        // Reversible T1 fallback latch + all_tracked_monitors_t1_latched stops restart spin.
        MonitorAppearanceCoordinator coord(4242u);
        RoundlyWallpaperAnalysisPayload an{};
        an.version = kAppearancePayloadVersion;
        an.sizeBytes = sizeof(an);
        an.monitorKey = mon;
        an.flags = kAnalysisValid | kAnalysisHasMica;
        an.workerEpoch = 10ull;
        an.generation = 1ull;
        an.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
        an.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        an.confidence = 0.8f;
        an.stripLumaP10 = 0.1f;
        an.stripLumaP50 = 0.3f;
        an.stripLumaP90 = 0.6f;
        CHECK(coord.record_wallpaper_analysis(an, true));
        CHECK(!coord.all_tracked_monitors_t1_latched());
        CHECK(coord.latch_t1_fallback(mon));
        CHECK(coord.all_tracked_monitors_t1_latched());
        coord.clear_t1_fallback(mon);
        CHECK(!coord.all_tracked_monitors_t1_latched());

        // Exit code classification: 0 -> CleanExit, 3 -> DeviceLost, other -> UnexpectedCrash.
        RenderLifecycleController lc;
        lc.note_process_started();
        CHECK(lc.classify_exit(0u) == RenderLifecycleController::ExitClassification::CleanExit);
        lc.note_process_started();
        CHECK(lc.classify_exit(3u) == RenderLifecycleController::ExitClassification::DeviceLost);
        lc.note_process_started();
        CHECK(lc.classify_exit(99u) == RenderLifecycleController::ExitClassification::UnexpectedCrash);
        lc.note_process_started();
        lc.mark_intentional_stop_started();
        CHECK(lc.classify_exit(0u) == RenderLifecycleController::ExitClassification::IntentionalStop);

        // DeviceLost fallback records AppearanceFallbackReason::DeviceLost.
        RoundlyConfigSnapshot cfg = make_default_config();
        StateSignals sig{};
        sig.transparencyEnabled = true;
        const auto dec = coord.evaluate_monitor(mon, cfg, sig, true);
        CHECK(dec.valid);
        coord.record_device_lost_fallback();
        RoundlyMonitorAppearancePayload queried{};
        std::string err;
        CHECK(coord.query_monitor_appearance(mon, mon, queried, err));
        CHECK(queried.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::DeviceLost));
        CHECK((queried.flags & kAppearanceSurfaceReady) == 0u);
    }
}

void test_ga3b_fullscreen_multimon_and_throttle() {
    std::printf("[TEST] GA-3B: Per-monitor fullscreen pause, live wallpaper isolation, topology prune, broadcast throttle...\n");

    auto makeAnalysis = [](uint32_t monKey, uint32_t flags, uint64_t gen = 1u) {
        RoundlyWallpaperAnalysisPayload a{};
        a.version = kAppearancePayloadVersion;
        a.sizeBytes = sizeof(a);
        a.monitorKey = monKey;
        a.flags = flags;
        a.workerEpoch = 500u;
        a.generation = gen;
        a.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
        a.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
        a.dominantL = 0.55f;
        a.dominantA = 0.04f;
        a.dominantB = -0.06f;
        a.confidence = 0.9f;
        a.stripLumaP10 = 0.1f;
        a.stripLumaP50 = 0.35f;
        a.stripLumaP90 = 0.7f;
        return a;
    };

    const uint32_t kMon1 = 0x10010001u;
    const uint32_t kMon2 = 0x20020002u;

    // 1. Single-monitor fullscreen gaming pauses T2/T3/WGC and resumes immediately on exit.
    {
        MonitorAppearanceCoordinator coord(7777u);
        coord.set_known_monitor_keys({ kMon1 });
        CHECK(coord.record_wallpaper_analysis(
            makeAnalysis(kMon1, kAnalysisValid | kAnalysisHasMica | kAnalysisLive), true));
        coord.mark_surface_transferred(kMon1, true);

        RoundlyConfigSnapshot cfg = make_default_config(); // LiquidGlass
        StateSignals desktopSig{};
        desktopSig.transparencyEnabled = true;
        desktopSig.liveWallpaperDetected = true;

        MonitorRoutingDecision beforeFs = coord.evaluate_monitor(kMon1, cfg, desktopSig, true);
        CHECK(beforeFs.valid && beforeFs.needsRenderPrep);
        CHECK(beforeFs.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
        CHECK((beforeFs.payload.flags & kAppearanceSurfaceReady) != 0u);
        CHECK(config_needs_render_worker(cfg, desktopSig, false, false));

        StateSignals fsSig = desktopSig;
        fsSig.fullscreenApp = true;
        MonitorRoutingDecision duringFs = coord.evaluate_monitor(kMon1, cfg, fsSig, true);
        CHECK(duringFs.valid && !duringFs.needsRenderPrep && !duringFs.needSurfaceTransfer);
        CHECK(duringFs.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T0_Static));
        CHECK(duringFs.payload.activeState == static_cast<uint32_t>(DynamicStateId::FullscreenApp));
        CHECK(duringFs.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::GpuBudget));
        CHECK((duringFs.payload.flags & kAppearanceSurfaceReady) == 0u);
        CHECK(is_valid_monitor_appearance_payload(duringFs.payload));

        // Render worker must NOT be woken during single-monitor fullscreen (even with analysisPending=true).
        CHECK(!config_needs_render_worker(cfg, fsSig, false, false));
        CHECK(!config_needs_render_worker(cfg, fsSig, false, true));

        // Immediate resume on fullscreen exit.
        MonitorRoutingDecision afterFs = coord.evaluate_monitor(kMon1, cfg, desktopSig, true);
        CHECK(afterFs.valid && afterFs.needsRenderPrep);
        CHECK(afterFs.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
        CHECK(afterFs.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::None));
        CHECK(config_needs_render_worker(cfg, desktopSig, false, false));
    }

    // 2. Per-monitor fullscreen isolation: Monitor 1 fullscreen pauses Monitor 1 while Monitor 2 stays styled.
    {
        MonitorAppearanceCoordinator coord(8888u);
        coord.set_known_monitor_keys({ kMon1, kMon2 });
        CHECK(coord.record_wallpaper_analysis(
            makeAnalysis(kMon1, kAnalysisValid | kAnalysisHasMica), true));
        CHECK(coord.record_wallpaper_analysis(
            makeAnalysis(kMon2, kAnalysisValid | kAnalysisHasMica), false));

        RoundlyConfigSnapshot cfg = make_default_config();
        StateSignals mixedFs{};
        mixedFs.transparencyEnabled = true;
        mixedFs.fullscreenApp = true;
        mixedFs.fullscreenMonitors = { kMon1 };

        MonitorRoutingDecision d1 = coord.evaluate_monitor(kMon1, cfg, mixedFs, true);
        MonitorRoutingDecision d2 = coord.evaluate_monitor(kMon2, cfg, mixedFs, true);
        CHECK(d1.valid && !d1.needsRenderPrep);
        CHECK(d1.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T0_Static));
        CHECK(d1.payload.activeState == static_cast<uint32_t>(DynamicStateId::FullscreenApp));
        CHECK(d1.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::GpuBudget));

        CHECK(d2.valid && d2.needsRenderPrep);
        CHECK(d2.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact));
        CHECK(d2.payload.activeState == static_cast<uint32_t>(DynamicStateId::Desktop));
        CHECK(d2.payload.fallbackReason == static_cast<uint32_t>(AppearanceFallbackReason::None));

        // Mixed setup still needs render worker for Monitor 2; all-monitors fullscreen stops render worker.
        const std::vector<uint32_t> tracked{ kMon1, kMon2 };
        CHECK(!all_monitors_fullscreen(mixedFs, tracked));
        CHECK(config_needs_render_worker(cfg, mixedFs, false, false, tracked));

        StateSignals bothFs = mixedFs;
        bothFs.fullscreenMonitors = { kMon1, kMon2 };
        CHECK(all_monitors_fullscreen(bothFs, tracked));
        CHECK(!config_needs_render_worker(cfg, bothFs, false, false, tracked));
        CHECK(!config_needs_render_worker(cfg, bothFs, false, true, tracked));
    }

    // 3. Per-monitor live wallpaper isolation: live Monitor 1 + static Monitor 2 stay completely isolated.
    {
        MonitorAppearanceCoordinator coord(9999u);
        coord.set_known_monitor_keys({ kMon1, kMon2 });
        CHECK(coord.record_wallpaper_analysis(
            makeAnalysis(kMon1, kAnalysisValid | kAnalysisHasMica), true));
        CHECK(coord.record_wallpaper_analysis(
            makeAnalysis(kMon2, kAnalysisValid | kAnalysisHasMica), false));

        RoundlyConfigSnapshot cfg = make_default_config();
        StateSignals mixedLive{};
        mixedLive.transparencyEnabled = true;
        mixedLive.liveWallpaperDetected = true;
        mixedLive.liveWallpaperMonitors = { kMon1 };

        MonitorRoutingDecision dLive = coord.evaluate_monitor(kMon1, cfg, mixedLive, true);
        MonitorRoutingDecision dStatic = coord.evaluate_monitor(kMon2, cfg, mixedLive, true);
        CHECK(dLive.valid && dLive.needsRenderPrep);
        CHECK(dLive.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T3_LiveExact));
        CHECK(dStatic.valid && dStatic.needsRenderPrep);
        CHECK(dStatic.payload.effectiveTier == static_cast<uint32_t>(RenderTier::T2_BakedExact));
    }

    // 4. Topology prune across coordinator, sceneCache, surfaceTruthWatchdog, and MotionRouter.
    {
        MonitorAppearanceCoordinator coord(1234u);
        coord.set_known_monitor_keys({ kMon1, kMon2 });
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon1, kAnalysisValid | kAnalysisHasMica), true));
        CHECK(coord.record_wallpaper_analysis(makeAnalysis(kMon2, kAnalysisValid | kAnalysisHasMica), false));
        CHECK(coord.entry_count() == 2u);

        MonitorSceneCache cache;
        RoundlyLayoutFrame f1{}; f1.monitorIndex = kMon1; f1.widthPx = 1920u; f1.heightPx = 48u; f1.dpi = 96u;
        RoundlyLayoutFrame f2{}; f2.monitorIndex = kMon2; f2.widthPx = 2560u; f2.heightPx = 48u; f2.dpi = 144u;
        cache.note_layout_frame(f1);
        cache.note_layout_frame(f2);
        CHECK(cache.monitor_count() == 2u);

        SurfaceTruthWatchdog wd;
        wd.note_desired_tier(kMon1, static_cast<uint32_t>(RenderTier::T2_BakedExact), 1000ull);
        wd.note_desired_tier(kMon2, static_cast<uint32_t>(RenderTier::T2_BakedExact), 1000ull);
        CHECK(wd.monitor_unconverged(kMon1) && wd.monitor_unconverged(kMon2));

        MotionRouter router;
        RoundlyMotionCapsPayload caps{ kMotionCapsVersion, kMotionCapsKnownFlags };
        router.note_peer_caps(MotionPeer::Tap, true, caps);
        router.note_peer_caps(MotionPeer::Render, true, caps);
        RoundlyMotionPointerPayload p1{ kMon1, 1u, 1u, static_cast<uint32_t>(MotionPointerPhase::Move), 10.0f, 10.0f, 100ull };
        RoundlyMotionPointerPayload p2{ kMon2, 1u, 1u, static_cast<uint32_t>(MotionPointerPhase::Move), 10.0f, 10.0f, 100ull };
        CHECK(router.route_pointer(p1).accepted);
        CHECK(router.route_pointer(p2).accepted);
        CHECK(router.has_monitor(kMon1) && router.has_monitor(kMon2));

        // Monitor 2 unplugged -> atomic prune removes kMon2 from all 4 trackers while keeping kMon1.
        const std::vector<uint32_t> remaining{ kMon1 };
        coord.set_known_monitor_keys(remaining);
        cache.prune_to_known_monitors(remaining);
        wd.prune_to_known_monitors(remaining);
        router.prune_to_known_monitors(remaining);

        CHECK(coord.entry_count() == 1u);
        CHECK(coord.has_analysis(kMon1) && !coord.has_analysis(kMon2));
        CHECK(cache.monitor_count() == 1u);
        RoundlyLayoutFrame outF{};
        CHECK(cache.layout_frame(kMon1, outF) && !cache.layout_frame(kMon2, outF));
        CHECK(wd.monitor_unconverged(kMon1) && !wd.monitor_unconverged(kMon2));
        CHECK(router.has_monitor(kMon1) && !router.has_monitor(kMon2));
    }

    // 5. EventDrivenStateMonitor broadcast burst coalescing through debounce + 2s throttle.
    {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        const std::wstring cls = L"RoundlyGA3BThrottleTest_" + std::to_wstring(GetTickCount64());
        wc.lpszClassName = cls.c_str();
        ATOM atom = RegisterClassExW(&wc);
        HWND hwnd = CreateWindowExW(0, cls.c_str(), L"", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
        if (hwnd) {
            int stateChanges = 0;
            int wallpaperHits = 0;
            EventDrivenStateMonitor monitor;
            CHECK(monitor.start(
                hwnd,
                [&](const StateSignals&, DynamicStateId) { ++stateChanges; },
                nullptr,
                [&]() { ++wallpaperHits; }));
            const int initialChanges = stateChanges;

            // Burst of 10 WM_SETTINGCHANGE / WM_THEMECHANGED messages must NOT synchronously
            // spam evaluate_and_notify (they coalesce into the debounce timer).
            for (int i = 0; i < 5; ++i) {
                monitor.handle_window_message(WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"));
                monitor.handle_window_message(WM_THEMECHANGED, 0, 0);
            }
            CHECK(stateChanges == initialChanges);
            CHECK(wallpaperHits == 0);
            // Throttle gate blocks immediate re-probe within 2000 ms window.
            CHECK(!monitor.should_refresh_env_on_window_event(GetTickCount64()));

            monitor.stop();
            DestroyWindow(hwnd);
        }
        if (atom != 0) UnregisterClassW(cls.c_str(), wc.hInstance);
    }
}

// F2: Daemon owned=0 Render Recovery, exitCode=259/2 classification,
// CreateNamedPipeW restart retry, and Win11 26H2 StartOpen detection.
void test_f2_daemon_render_recovery() {
    std::printf("[TEST] F2: Daemon render recovery, exit classification, StartOpen 26H2...\n");

    // 1. classify_exit(2) returns DuplicateInstance (non-crash, does NOT consume budget).
    {
        RenderLifecycleController lc;
        lc.note_process_started();
        const auto cls = lc.classify_exit(2u);
        CHECK(cls == RenderLifecycleController::ExitClassification::DuplicateInstance);
        CHECK(cls != RenderLifecycleController::ExitClassification::UnexpectedCrash);
        CHECK(cls != RenderLifecycleController::ExitClassification::CleanExit);
        CHECK(cls != RenderLifecycleController::ExitClassification::DeviceLost);
        CHECK(cls != RenderLifecycleController::ExitClassification::IntentionalStop);

        // DuplicateInstance must NOT consume restart budget.
        RenderRestartBudget budget;
        if (cls == RenderLifecycleController::ExitClassification::UnexpectedCrash) {
            budget.record_restart(1000);
        }
        CHECK(budget.recent_count(1000) == 0u);

        // Verify other exit codes still classify correctly.
        RenderLifecycleController lc2;
        lc2.note_process_started();
        CHECK(lc2.classify_exit(0u) == RenderLifecycleController::ExitClassification::CleanExit);
        RenderLifecycleController lc3;
        lc3.note_process_started();
        CHECK(lc3.classify_exit(3u) == RenderLifecycleController::ExitClassification::DeviceLost);
        RenderLifecycleController lc4;
        lc4.note_process_started();
        CHECK(lc4.classify_exit(1u) == RenderLifecycleController::ExitClassification::UnexpectedCrash);
        RenderLifecycleController lc5;
        lc5.note_process_started();
        CHECK(lc5.classify_exit(259u) == RenderLifecycleController::ExitClassification::UnexpectedCrash);

        // Intentional stop still takes priority over exit code.
        RenderLifecycleController lc6;
        lc6.note_process_started();
        lc6.mark_intentional_stop_started();
        CHECK(lc6.classify_exit(2u) == RenderLifecycleController::ExitClassification::IntentionalStop);
    }

    // 2. StartOpen classification: ShellHost.exe + ShellUXFrameWindowClass (Win11 26H2)
    //    and StartMenuExperienceHost.exe (classic) both recognized.
    {
        // Classic StartMenuExperienceHost.exe
        CHECK(is_start_menu_host_process(L"startmenuexperiencehost.exe", L"Windows.UI.Core.CoreWindow"));
        CHECK(is_start_menu_host_process(L"startmenuexperiencehost.exe", L""));
        // Win11 26H2 ShellHost.exe + ShellUXFrameWindowClass
        CHECK(is_start_menu_host_process(L"shellhost.exe", L"ShellUXFrameWindowClass"));
        // ShellHost.exe with wrong class is NOT Start
        CHECK(!is_start_menu_host_process(L"shellhost.exe", L"Windows.UI.Core.CoreWindow"));
        CHECK(!is_start_menu_host_process(L"shellhost.exe", L""));
        // Wrong process with ShellUXFrameWindowClass is NOT Start
        CHECK(!is_start_menu_host_process(L"explorer.exe", L"ShellUXFrameWindowClass"));
        CHECK(!is_start_menu_host_process(L"searchhost.exe", L"ShellUXFrameWindowClass"));
        // Search hosts
        CHECK(is_search_host_process(L"searchhost.exe"));
        CHECK(is_search_host_process(L"searchapp.exe"));
        CHECK(!is_search_host_process(L"shellhost.exe"));
        CHECK(!is_search_host_process(L"startmenuexperiencehost.exe"));
        // Shell host window class helper
        CHECK(is_shell_host_window_class(L"ShellUXFrameWindowClass"));
        CHECK(!is_shell_host_window_class(L"Shell_TrayWnd"));
        CHECK(!is_shell_host_window_class(L"Windows.UI.Core.CoreWindow"));
        CHECK(!is_shell_host_window_class(L""));
    }

    // 3. resolve_dynamic_state still prioritizes StartOpen correctly.
    {
        StateSignals s{};
        s.startOpen = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::StartOpen);
        // Fullscreen still beats StartOpen.
        s.fullscreenApp = true;
        CHECK(resolve_dynamic_state(s) == DynamicStateId::FullscreenApp);
    }

    // 4. Adopted-worker (owned=0) recovery contract:
    //    decide_render_peer_action returns AdoptMonitorOnly for a verified peer,
    //    and the RenderPeerFacts contract ensures adoption never claims ownership.
    {
        // Verified peer -> AdoptMonitorOnly (owned=0 monitoring, not SpawnOwned).
        RenderPeerFacts verified{};
        verified.pingOk = true;
        verified.verifiedSameUserSession = true;
        verified.verifiedImageName = true;
        verified.alreadyOwned = false;
        CHECK(decide_render_peer_action(verified) == RenderPeerAction::AdoptMonitorOnly);

        // Already-owned peer -> None (no double-adopt, no double-spawn).
        RenderPeerFacts owned = verified;
        owned.alreadyOwned = true;
        CHECK(decide_render_peer_action(owned) == RenderPeerAction::None);

        // Unverified peer -> None (never adopt foreign process).
        RenderPeerFacts foreign = verified;
        foreign.verifiedImageName = false;
        CHECK(decide_render_peer_action(foreign) == RenderPeerAction::None);

        RenderPeerFacts wrongSession = verified;
        wrongSession.verifiedSameUserSession = false;
        CHECK(decide_render_peer_action(wrongSession) == RenderPeerAction::None);

        // No peer at all -> SpawnOwned.
        RenderPeerFacts none{};
        CHECK(decide_render_peer_action(none) == RenderPeerAction::SpawnOwned);
    }

    // 5. RenderRestartBudget: DuplicateInstance exits must not burn budget.
    //    Simulate the on_render_exited flow: only UnexpectedCrash consumes budget.
    {
        RenderRestartBudget budget;
        RenderLifecycleController lc;

        // Simulate: adopted worker killed -> classify as crash -> consumes budget.
        lc.note_process_started();
        auto cls1 = lc.classify_exit(1u); // generic crash
        CHECK(cls1 == RenderLifecycleController::ExitClassification::UnexpectedCrash);
        if (cls1 == RenderLifecycleController::ExitClassification::UnexpectedCrash) {
            CHECK(budget.record_restart(1000));
        }
        CHECK(budget.recent_count(1000) == 1u);

        // Simulate: double-spawn duplicate exits with code 2 -> NOT a crash, no budget.
        lc.note_process_started();
        auto cls2 = lc.classify_exit(2u);
        CHECK(cls2 == RenderLifecycleController::ExitClassification::DuplicateInstance);
        if (cls2 == RenderLifecycleController::ExitClassification::UnexpectedCrash) {
            budget.record_restart(2000);
        }
        CHECK(budget.recent_count(2000) == 1u); // still 1, not 2

        // Budget allows up to 3 restarts in the window.
        CHECK(budget.record_restart(3000));
        CHECK(budget.record_restart(4000));
        CHECK(!budget.record_restart(5000)); // 4th would exceed kMaxRestarts=3
        CHECK(budget.recent_count(5000) == 3u);
    }

    // 6. ConfigPushGate: renderConfigGate_ invalidate + should_push contract for
    //    adopted-worker re-sync (P1-1A). After invalidate(), the next config must push.
    {
        ConfigPushGate gate;
        RoundlyConfigSnapshot cfg = make_default_config();

        // First push always goes through.
        CHECK(gate.should_push(cfg));
        gate.mark_pushed(cfg);
        // Identical config is deduped.
        CHECK(!gate.should_push(cfg));
        // After invalidate() (simulating worker adoption/restart), push goes through again.
        gate.invalidate();
        CHECK(gate.should_push(cfg));
        gate.mark_pushed(cfg);
        CHECK(!gate.should_push(cfg));
        // reset_for_attach() also forces a re-push.
        gate.reset_for_attach();
        CHECK(gate.should_push(cfg));
    }
}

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

    test_v12_motion_contracts();
    test_v12_motion_sampling_and_policy();
    test_v12_motion_state_and_router();
    test_v12_motion_scheduler_and_cadence();
    test_v12_fix8_regressions();
    test_v13_motion_fifo_and_router();
    test_v13_motion_timeline_and_local();
    test_v13_d2_review_counterexample();
    test_v13_r13_04_surface_release_isolation();
    test_ipc_peer_role_offline();
    test_r13_persistent_ipc_pool();
    test_r13_lazy_render_and_try_mode();
    test_r13_modern_tray_menu();
    test_r14w2_surface_v2_daemon();
    test_ga1c_ipc_surface_and_power_recovery();
    test_ga3b_fullscreen_multimon_and_throttle();
    test_f2_daemon_render_recovery();

    std::printf("Roundly Daemon Tests: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}