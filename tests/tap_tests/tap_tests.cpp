#include <Unknwn.h>
#include <Windows.h>
#include <DispatcherQueue.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi.h>
#include <ocidl.h>
#include <oleauto.h>
#include <xamlom.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <windows.graphics.interop.h>
#include <windows.ui.composition.interop.h>

#include "roundly_appearance.h"
#include "roundly_chrome_fit.h"
#include "roundly_ipc.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "roundly_visual_constants.h"
#include "squircle_sdf.h"

#include "appearance_epoch_cache.h"
#include "anim_sync.h"
#include "compact_dock_controller.h"
#include "compact_dock_solver.h"
#include "composition_tree.h"
#include "fitcheck_settle.h"
#include "motion_adapter.h"
#include "property_rollback.h"
#include "rgn_calculator.h"
#include "roundly_transition_trace.h"
#include "selector_engine.h"
#include "squircle_geometry.h"
#include "tap_clsid.h"
#include "tap_config_gate.h"
#include "tap_debug_privacy.h"

#include <cstring>
#include <limits>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using namespace roundly;
using namespace roundly::tap;

int g_failed = 0;
int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            ++g_failed;                                                                  \
            std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
        }                                                                                \
    } while (0)

bool tap_ipc_test_exchange(
    const std::wstring& pipeName,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload) {
    HANDLE hp = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 80; ++i) {
        hp = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (hp != INVALID_HANDLE_VALUE) break;
        Sleep(25);
    }
    if (hp == INVALID_HANDLE_VALUE) return false;
    RoundlyIpcHeader req{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    const bool ok = ipc_write_exact(hp, &req, sizeof(req)) &&
                    (payloadSize == 0 || ipc_write_exact(hp, payload, payloadSize)) &&
                    ipc_recv_message(hp, outHdr, outPayload);
    CloseHandle(hp);
    return ok;
}

// Helper mode for FIX-LIVE-2 tap_tests: launched from a copied test executable named
// roundlyd.exe (authorized daemon image) or foreign.exe (foreign image) to exercise the
// TAP Hello PID rebind and authorization boundary across real process identities.
int run_tap_ipc_helper(const std::wstring& pipeName, DWORD explorerPid) {
    std::printf("ready\n");
    std::fflush(stdout);

    bool hasLastSurf = false;
    RoundlySurfaceTransferPayload lastSurf{};

    char line[256]{};
    while (std::fgets(line, sizeof(line), stdin)) {
        if (std::strncmp(line, "hello", 5) == 0) {
            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            const bool ok = tap_ipc_test_exchange(pipeName, RoundlyIpcMsgType::Hello, nullptr, 0, hdr, payload);
            std::printf("hello %d %u\n", ok ? 1 : 0, ok ? static_cast<unsigned>(hdr.type) : 0u);
        } else if (std::strncmp(line, "setconfig", 9) == 0) {
            unsigned rev = 1u;
            unsigned enabled = 1u;
            (void)sscanf_s(line + 9, "%u %u", &rev, &enabled);
            RoundlyConfigSnapshot cfg = make_default_config();
            cfg.revision = rev;
            cfg.enabled = enabled ? 1u : 0u;
            RoundlyIpcHeader hdr{};
            std::vector<uint8_t> payload;
            const bool ok = tap_ipc_test_exchange(pipeName, RoundlyIpcMsgType::SetConfig, &cfg, sizeof(cfg), hdr, payload);
            std::printf("setconfig %d %u\n", ok ? 1 : 0, ok ? static_cast<unsigned>(hdr.type) : 0u);
        } else if (std::strncmp(line, "transfer", 8) == 0) {
            unsigned monKey = 0u;
            (void)sscanf_s(line + 8, "%u", &monKey);
            bool ok = false;
            uint32_t respType = 0u;
            HANDLE hSurf = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (hSurf && explorerPid != 0) {
                HANDLE hExplorer = OpenProcess(PROCESS_DUP_HANDLE, FALSE, explorerPid);
                HANDLE dup = nullptr;
                if (hExplorer &&
                    DuplicateHandle(GetCurrentProcess(), hSurf, hExplorer, &dup, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                    RoundlySurfaceTransferPayload surf{};
                    surf.surfaceHandleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dup));
                    surf.widthPx = 1920u;
                    surf.heightPx = 48u;
                    surf.monitorIndex = monKey;
                    surf.reserved = explorerPid;
                    RoundlyIpcHeader hdr{};
                    std::vector<uint8_t> payload;
                    ok = tap_ipc_test_exchange(pipeName, RoundlyIpcMsgType::TransferSurfaceHandle, &surf, sizeof(surf), hdr, payload);
                    respType = ok ? hdr.type : 0u;
                    if (ok && hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                        lastSurf = surf;
                        hasLastSurf = true;
                    } else {
                        HANDLE dummy = nullptr;
                        (void)DuplicateHandle(hExplorer, dup, nullptr, &dummy, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
                    }
                }
                if (hExplorer) CloseHandle(hExplorer);
            }
            if (hSurf) CloseHandle(hSurf);
            std::printf("transfer %d %u\n", ok ? 1 : 0, respType);
        } else if (std::strncmp(line, "cancel", 6) == 0) {
            bool ok = false;
            uint32_t respType = 0u;
            if (hasLastSurf) {
                RoundlyIpcHeader hdr{};
                std::vector<uint8_t> payload;
                ok = tap_ipc_test_exchange(pipeName, RoundlyIpcMsgType::TransferSurfaceCancel, &lastSurf, sizeof(lastSurf), hdr, payload);
                respType = ok ? hdr.type : 0u;
                if (ok && hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                    hasLastSurf = false;
                }
            }
            std::printf("cancel %d %u\n", ok ? 1 : 0, respType);
        } else if (std::strncmp(line, "quit", 4) == 0) {
            break;
        }
        std::fflush(stdout);
    }
    return 0;
}

struct TapIpcChildProcess {
    PROCESS_INFORMATION pi{};
    HANDLE inWrite = nullptr;
    HANDLE outRead = nullptr;
    bool started = false;

    ~TapIpcChildProcess() { stop(); }

    bool read_line(std::string& line, DWORD timeoutMs) {
        line.clear();
        if (!outRead) return false;
        const ULONGLONG deadline = GetTickCount64() + timeoutMs;
        while (GetTickCount64() < deadline) {
            DWORD avail = 0;
            if (!PeekNamedPipe(outRead, nullptr, 0, nullptr, &avail, nullptr)) return false;
            if (avail == 0) {
                Sleep(5);
                continue;
            }
            char ch = 0;
            DWORD rd = 0;
            if (!ReadFile(outRead, &ch, 1, &rd, nullptr) || rd != 1) return false;
            if (ch == '\n') {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return true;
            }
            line.push_back(ch);
        }
        return false;
    }

    bool start(const std::wstring& exePath, const std::wstring& pipeName, DWORD explorerPid) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE inRead = nullptr;
        HANDLE inWriteLocal = nullptr;
        HANDLE outReadLocal = nullptr;
        HANDLE outWrite = nullptr;
        if (!CreatePipe(&inRead, &inWriteLocal, &sa, 0)) return false;
        if (!CreatePipe(&outReadLocal, &outWrite, &sa, 0)) {
            CloseHandle(inRead);
            CloseHandle(inWriteLocal);
            return false;
        }
        SetHandleInformation(inWriteLocal, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(outReadLocal, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = inRead;
        si.hStdOutput = outWrite;
        si.hStdError = outWrite;
        std::wstring cmd = L"\"" + exePath + L"\" --tap-ipc-helper \"" + pipeName + L"\" " +
            std::to_wstring(explorerPid);
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');
        const BOOL ok = CreateProcessW(
            exePath.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
            nullptr, nullptr, &si, &pi);
        CloseHandle(inRead);
        CloseHandle(outWrite);
        if (!ok) {
            CloseHandle(inWriteLocal);
            CloseHandle(outReadLocal);
            return false;
        }
        inWrite = inWriteLocal;
        outRead = outReadLocal;
        started = true;
        std::string ready;
        if (!read_line(ready, 5000) || ready != "ready") {
            stop();
            return false;
        }
        return true;
    }

    bool command(const std::string& cmd, std::string& reply, DWORD timeoutMs = 4000) {
        if (!started || !inWrite) return false;
        const std::string wire = cmd + "\n";
        DWORD written = 0;
        if (!WriteFile(inWrite, wire.data(), static_cast<DWORD>(wire.size()), &written, nullptr) ||
            written != static_cast<DWORD>(wire.size())) {
            return false;
        }
        return read_line(reply, timeoutMs);
    }

    void stop() {
        if (started) {
            if (inWrite) {
                const char quit[] = "quit\n";
                DWORD written = 0;
                (void)WriteFile(inWrite, quit, 5, &written, nullptr);
            }
            if (WaitForSingleObject(pi.hProcess, 1500) != WAIT_OBJECT_0) {
                TerminateProcess(pi.hProcess, 0);
                WaitForSingleObject(pi.hProcess, 1000);
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            pi = {};
            started = false;
        }
        if (inWrite) {
            CloseHandle(inWrite);
            inWrite = nullptr;
        }
        if (outRead) {
            CloseHandle(outRead);
            outRead = nullptr;
        }
    }
};


// =============================================================================
// 1. SelectorEngine tests on real Windows Build 26300.10075 XAML tree
// =============================================================================
void test_selector_engine_build_26300() {
    std::printf("--- test_selector_engine_build_26300 ---\n");
    XamlTreeIndex tree;

    // Tree 1: Main Taskbar (exact handles/types/names from probes/build/tap_probe_report.json)
    tree.upsert({ 283880096, 0,         L"Windows.UI.Xaml.Hosting.DesktopWindowXamlSource", L"", L"", L"", true });
    tree.upsert({ 275072552, 283880096, L"Windows.UI.Xaml.Internal.RootScrollViewer",       L"", L"", L"", true });
    tree.upsert({ 277964376, 275072552, L"Windows.UI.Xaml.Controls.ScrollContentPresenter", L"", L"", L"", true });
    tree.upsert({ 282712072, 277964376, L"Windows.UI.Xaml.Controls.Border",                 L"", L"", L"", true });
    tree.upsert({ 286156568, 282712072, L"Taskbar.TaskbarFrame",                            L"TaskbarFrame", L"", L"", true });
    tree.upsert({ 325340280, 286156568, L"Windows.UI.Xaml.Controls.Grid",                   L"RootGrid", L"", L"", true });
    tree.upsert({ 326823848, 325340280, L"Taskbar.TaskbarBackground",                       L"BackgroundControl", L"", L"", true });
    tree.upsert({ 326925512, 326823848, L"Windows.UI.Xaml.Controls.Grid",                   L"", L"", L"", true });
    tree.upsert({ 282709096, 326925512, L"Windows.UI.Xaml.Shapes.Rectangle",                L"BackgroundFill", L"", L"", true });
    tree.upsert({ 282717528, 326925512, L"Windows.UI.Xaml.Shapes.Rectangle",                L"BackgroundStroke", L"", L"", true });
    tree.upsert({ 287403784, 325340280, L"Microsoft.UI.Xaml.Controls.ItemsRepeater",        L"TaskbarFrameRepeater", L"", L"", true });
    tree.upsert({ 275123512, 325340280, L"Taskbar.Gripper",                                 L"GripperControl", L"", L"", true });
    tree.upsert({ 282708104, 325340280, L"Windows.UI.Xaml.Shapes.Rectangle",                L"ScreenEdgeStroke", L"", L"", true });

    // Start, App buttons, and SystemTrayExtension under TaskbarFrameRepeater
    tree.upsert({ 125425656, 287403784, L"Taskbar.ExperienceToggleButton",                  L"LaunchListButton", L"StartButton", L"Пуск", true });
    tree.upsert({ 420699992, 287403784, L"Taskbar.TaskListButton",                          L"TaskListButton", L"Appid: Microsoft.Windows.Explorer", L"Проводник", true });
    tree.upsert({ 617499800, 287403784, L"Taskbar.TaskListButton",                          L"TaskListButton", L"Appid: Chrome", L"Google Chrome", true });
    tree.upsert({ 418419768, 420699992, L"Windows.UI.Xaml.Controls.Grid",                   L"IconPanel", L"", L"", true });
    tree.upsert({ 423043560, 418419768, L"Windows.UI.Xaml.Controls.Border",                 L"BackgroundElement", L"", L"", true });

    tree.upsert({ 285954344, 287403784, L"Taskbar.TaskbarExtensionElement",                 L"", L"", L"", true });
    tree.upsert({ 285737304, 285954344, L"Windows.UI.Xaml.Controls.ContentPresenter",       L"", L"", L"", true });
    tree.upsert({ 286173336, 285737304, L"SystemTray.SystemTrayFrame",                      L"", L"", L"", true });
    tree.upsert({ 285830792, 286173336, L"Windows.UI.Xaml.Controls.StackPanel",             L"SystemTrayFrameGrid", L"", L"", true });
    tree.upsert({ 329553592, 285830792, L"SystemTray.OmniButton",                           L"ControlCenterButton", L"ControlCenterButton", L"", true });
    tree.upsert({ 329541592, 285830792, L"SystemTray.OmniButton",                           L"NotificationCenterButton", L"NotificationCenterButton", L"", true });
    tree.upsert({ 329549272, 285830792, L"SystemTray.Stack",                                L"ShowDesktopStack", L"", L"", true });
    tree.upsert({ 326409656, 285830792, L"SystemTray.ChevronIconView",                      L"", L"SystemTrayIcon", L"Показать скрытые значки", true });

    // Tree 2: Second root SystemTray.NotificationAreaOverflow
    tree.upsert({ 423437680, 0,         L"Windows.UI.Xaml.Hosting.DesktopWindowXamlSource", L"", L"", L"", true });
    tree.upsert({ 332889688, 423437680, L"Windows.UI.Xaml.Internal.RootScrollViewer",       L"", L"", L"", true });
    tree.upsert({ 273895352, 332889688, L"Windows.UI.Xaml.Controls.ScrollContentPresenter", L"", L"", L"", true });
    tree.upsert({ 423060920, 273895352, L"Windows.UI.Xaml.Controls.Border",                 L"", L"", L"", true });
    tree.upsert({ 333870424, 423060920, L"SystemTray.NotificationAreaOverflow",             L"", L"", L"", true });
    tree.upsert({ 277080408, 333870424, L"Windows.UI.Xaml.Controls.Grid",                   L"OverflowRootGrid", L"", L"", true });
    tree.upsert({ 423053480, 277080408, L"Windows.UI.Xaml.Controls.Border",                 L"OverflowFlyoutBackgroundBorder", L"", L"", true });

    // Wrapper detection
    CHECK(SelectorEngine::is_transparent_wrapper(L"Windows.UI.Xaml.Internal.RootScrollViewer"));
    CHECK(SelectorEngine::is_transparent_wrapper(L"Windows.UI.Xaml.Controls.ScrollContentPresenter"));
    CHECK(!SelectorEngine::is_transparent_wrapper(L"Windows.UI.Xaml.Controls.Border"));

    // Child '>' skips RootScrollViewer + ScrollContentPresenter transparently
    CHECK(tree.logical_parent(282712072, true) == 283880096);
    CHECK(SelectorEngine::matches(
        *tree.find(286156568), tree,
        L"DesktopWindowXamlSource > Border > Taskbar.TaskbarFrame#TaskbarFrame"));

    // Deep background chain
    CHECK(SelectorEngine::matches(
        *tree.find(282709096), tree,
        L"Taskbar.TaskbarFrame#TaskbarFrame > Grid#RootGrid > Taskbar.TaskbarBackground#BackgroundControl > Grid > Rectangle#BackgroundFill"));
    CHECK(!SelectorEngine::matches(
        *tree.find(282717528), tree,
        L"Taskbar.TaskbarBackground#BackgroundControl > Grid > Rectangle#BackgroundFill"));

    // AutomationId exact & prefix matching
    CHECK(SelectorEngine::matches(
        *tree.find(125425656), tree,
        L"ItemsRepeater#TaskbarFrameRepeater > Taskbar.ExperienceToggleButton#LaunchListButton[AutomationId=StartButton]"));
    CHECK(SelectorEngine::matches(
        *tree.find(420699992), tree,
        L"ItemsRepeater#TaskbarFrameRepeater > Taskbar.TaskListButton[AutomationId^=Appid: ]"));
    CHECK(SelectorEngine::matches(
        *tree.find(617499800), tree,
        L"Taskbar.TaskListButton#TaskListButton[AutomationId^=\"Appid: \"]"));
    CHECK(!SelectorEngine::matches(
        *tree.find(125425656), tree,
        L"Taskbar.ExperienceToggleButton[AutomationId^=Appid: ]"));

    // Descendant matching into SystemTrayFrame through TaskbarExtensionElement + ContentPresenter
    CHECK(SelectorEngine::matches(
        *tree.find(286173336), tree,
        L"Taskbar.TaskbarFrame#TaskbarFrame >> SystemTray.SystemTrayFrame"));
    CHECK(SelectorEngine::matches(
        *tree.find(329553592), tree,
        L"SystemTray.SystemTrayFrame StackPanel#SystemTrayFrameGrid > SystemTray.OmniButton[AutomationId=ControlCenterButton]"));

    // Overflow root tree matching skipping wrappers
    CHECK(SelectorEngine::matches(
        *tree.find(423053480), tree,
        L"DesktopWindowXamlSource > Border > SystemTray.NotificationAreaOverflow > Grid#OverflowRootGrid > Border#OverflowFlyoutBackgroundBorder"));

    // Role classification
    CHECK(SelectorEngine::classify_node(*tree.find(286156568), tree) == TaskbarNodeRole::TaskbarFrame);
    CHECK(SelectorEngine::classify_node(*tree.find(325340280), tree) == TaskbarNodeRole::RootGrid);
    CHECK(SelectorEngine::classify_node(*tree.find(326823848), tree) == TaskbarNodeRole::BackgroundControl);
    CHECK(SelectorEngine::classify_node(*tree.find(282709096), tree) == TaskbarNodeRole::BackgroundFill);
    CHECK(SelectorEngine::classify_node(*tree.find(282717528), tree) == TaskbarNodeRole::BackgroundStroke);
    CHECK(SelectorEngine::classify_node(*tree.find(282708104), tree) == TaskbarNodeRole::ScreenEdgeStroke);
    CHECK(SelectorEngine::classify_node(*tree.find(275123512), tree) == TaskbarNodeRole::Gripper);
    CHECK(SelectorEngine::classify_node(*tree.find(287403784), tree) == TaskbarNodeRole::ItemsRepeater);
    CHECK(SelectorEngine::classify_node(*tree.find(125425656), tree) == TaskbarNodeRole::StartButton);
    CHECK(SelectorEngine::classify_node(*tree.find(420699992), tree) == TaskbarNodeRole::AppButton);
    CHECK(SelectorEngine::classify_node(*tree.find(617499800), tree) == TaskbarNodeRole::AppButton);
    CHECK(SelectorEngine::classify_node(*tree.find(423043560), tree) == TaskbarNodeRole::AppButtonBackground);
    CHECK(SelectorEngine::classify_node(*tree.find(285954344), tree) == TaskbarNodeRole::SystemTrayExtension);
    CHECK(SelectorEngine::classify_node(*tree.find(286173336), tree) == TaskbarNodeRole::SystemTrayFrame);
    CHECK(SelectorEngine::classify_node(*tree.find(329553592), tree) == TaskbarNodeRole::ControlCenterButton);
    CHECK(SelectorEngine::classify_node(*tree.find(329541592), tree) == TaskbarNodeRole::NotificationCenterButton);
    CHECK(SelectorEngine::classify_node(*tree.find(329549272), tree) == TaskbarNodeRole::ShowDesktopButton);
    CHECK(SelectorEngine::classify_node(*tree.find(326409656), tree) == TaskbarNodeRole::TrayChevronButton);
    CHECK(SelectorEngine::classify_node(*tree.find(333870424), tree) == TaskbarNodeRole::OverflowRoot);
    CHECK(SelectorEngine::classify_node(*tree.find(423053480), tree) == TaskbarNodeRole::OverflowBackgroundBorder);

    // Invalid selectors rejected cleanly
    CHECK(!SelectorEngine::parse(L"").valid);
    CHECK(!SelectorEngine::parse(L"Grid >").valid);
    CHECK(!SelectorEngine::parse(L"Grid[Unclosed").valid);
    CHECK(!SelectorEngine::parse(L"Grid#").valid);

    // M2 custom selector profile override test (simulated future Win11 renamed type)
    {
        RoundlySelectorProfile customProf = SelectorEngine::make_builtin_default_profile();
        for (uint32_t i = 0; i < customProf.ruleCount; ++i) {
            if (static_cast<TaskbarNodeRole>(customProf.rules[i].role) == TaskbarNodeRole::BackgroundControl) {
                std::memset(customProf.rules[i].typePattern, 0, sizeof(customProf.rules[i].typePattern));
                std::memset(customProf.rules[i].namePattern, 0, sizeof(customProf.rules[i].namePattern));
                strncpy_s(customProf.rules[i].typePattern, sizeof(customProf.rules[i].typePattern), "Taskbar.FutureGlassBg", _TRUNCATE);
                strncpy_s(customProf.rules[i].namePattern, sizeof(customProf.rules[i].namePattern), "FutureGlassControl", _TRUNCATE);
                customProf.rules[i].flags = kSelectorRuleFlagTypeOrName;
                break;
            }
        }
        XamlNodeInfo futureNode{ 999111, 286156568, L"Taskbar.FutureGlassBg", L"FutureGlassControl", L"", L"", true };
        CHECK(SelectorEngine::classify_node(futureNode, tree) == TaskbarNodeRole::Unknown);
        CHECK(SelectorEngine::classify_node_with_profile(futureNode, tree, customProf) == TaskbarNodeRole::BackgroundControl);
    }

    // M2 compute_role_health checks (observation mode gate on critical roles)
    {
        RoundlySelectorProfile obsProf = SelectorEngine::make_builtin_default_profile();
        obsProf.flags = kProfileFlagObservationOnly | kProfileFlagAllowStyleOnHealthy;
        strncpy_s(obsProf.profileId, sizeof(obsProf.profileId), "win11-unknown-observe", _TRUNCATE);

        std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>> partialRoles;
        partialRoles[TaskbarNodeRole::TaskbarFrame].insert(1);
        partialRoles[TaskbarNodeRole::BackgroundControl].insert(2);
        partialRoles[TaskbarNodeRole::BackgroundFill].insert(3);

        RoundlyRoleHealthPayload partialHealth = SelectorEngine::compute_role_health(partialRoles, 25, obsProf);
        CHECK(partialHealth.observationOnly == 1);
        CHECK(partialHealth.stylingAllowed == 0);
        CHECK(partialHealth.criticalRoleMask == kCriticalRoleMask);
        CHECK(partialHealth.totalNodesSeen == 25);

        partialRoles[TaskbarNodeRole::ItemsRepeater].insert(4);
        RoundlyRoleHealthPayload healthyPayload = SelectorEngine::compute_role_health(partialRoles, 40, obsProf);
        CHECK(healthyPayload.observationOnly == 1);
        CHECK(healthyPayload.stylingAllowed == 1);
        CHECK((healthyPayload.foundRoleMask & kCriticalRoleMask) == kCriticalRoleMask);

        // Unsupported build (<26100): observationOnly WITHOUT AllowStyleOnHealthy must always disallow styling
        obsProf.flags = kProfileFlagObservationOnly;
        RoundlyRoleHealthPayload legacyBlocked = SelectorEngine::compute_role_health(partialRoles, 40, obsProf);
        CHECK(legacyBlocked.observationOnly == 1);
        CHECK(legacyBlocked.stylingAllowed == 0);
    }
}

// =============================================================================
// 2. RgnCalculator tests across ALL 4 screen edges (Left/Top/Right/Bottom)
// =============================================================================
LayoutCalcInput make_edge_input(TaskbarEdge edge, LayoutMode mode) {
    LayoutCalcInput in{};
    in.monitorIndex = 0;
    in.edge = edge;
    in.dpi = 96;
    in.autoHideActive = false;
    in.shadowExpandPx = 4.0f;
    in.layout = make_default_layout(mode);
    in.layout.outerMarginEdge = 6.0f;
    in.layout.outerMarginEnds = 12.0f;
    in.layout.islandGap = 14.0f;
    in.layout.capsuleCornerRadius = 14.0f;
    in.layout.clickThroughBetweenIslands = 1;
    in.layout.clickThroughBetweenIcons = 0;
    in.layout.fittsEdgeExtend = 1;

    const bool vertical = RgnCalculator::is_vertical_edge(edge);
    if (vertical) {
        in.widthPx = 48;
        in.heightPx = 900;
        // Start [20..68], Apps [160..204, 212..256, 264..308], Tray [620..730], Notif [790..870]
        in.elements = {
            { TaskbarElementKind::StartButton,      0.0f,  20.0f, 48.0f,  48.0f, true, false, false },
            { TaskbarElementKind::AppButton,        0.0f, 160.0f, 48.0f,  44.0f, true, false, false },
            { TaskbarElementKind::AppButton,        0.0f, 212.0f, 48.0f,  44.0f, true, false, true  },
            { TaskbarElementKind::AppButton,        0.0f, 264.0f, 48.0f,  44.0f, true, false, false },
            { TaskbarElementKind::TrayArea,         0.0f, 620.0f, 48.0f, 110.0f, true, false, false },
            { TaskbarElementKind::NotificationArea, 0.0f, 790.0f, 48.0f,  80.0f, true, false, false },
        };
    } else {
        in.widthPx = 1920;
        in.heightPx = 48;
        // Start [20..68], Apps [720..764, 772..816, 824..868], Tray [1620..1730], Notif [1800..1890]
        in.elements = {
            { TaskbarElementKind::StartButton,       20.0f, 0.0f,  48.0f, 48.0f, true, false, false },
            { TaskbarElementKind::AppButton,        720.0f, 0.0f,  44.0f, 48.0f, true, false, false },
            { TaskbarElementKind::AppButton,        772.0f, 0.0f,  44.0f, 48.0f, true, false, true  },
            { TaskbarElementKind::AppButton,        824.0f, 0.0f,  44.0f, 48.0f, true, false, false },
            { TaskbarElementKind::TrayArea,        1620.0f, 0.0f, 110.0f, 48.0f, true, false, false },
            { TaskbarElementKind::NotificationArea,1800.0f, 0.0f,  90.0f, 48.0f, true, false, false },
        };
    }
    return in;
}

void test_rgn_calculator_all_4_edges() {
    std::printf("--- test_rgn_calculator_all_4_edges ---\n");

    const TaskbarEdge edges[4] = {
        TaskbarEdge::Left,
        TaskbarEdge::Top,
        TaskbarEdge::Right,
        TaskbarEdge::Bottom
    };

    for (TaskbarEdge edge : edges) {
        const bool vertical = RgnCalculator::is_vertical_edge(edge);
        LayoutCalcInput in = make_edge_input(edge, LayoutMode::Islands);

        RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
        CHECK(frame.protocolVersion == kProtocolVersion);
        CHECK(frame.edge == static_cast<uint32_t>(edge));
        CHECK(frame.shapeCount == 3); // Start, Apps, unified System (Tray + NotificationArea)

        // Verify 3 islands are non-overlapping and separated
        for (uint32_t i = 0; i + 1 < frame.shapeCount; ++i) {
            if (vertical) {
                CHECK(frame.shapes[i].y + frame.shapes[i].h <= frame.shapes[i + 1].y);
            } else {
                CHECK(frame.shapes[i].x + frame.shapes[i].w <= frame.shapes[i + 1].x);
            }
        }

        // Test with Fitts's Law enabled
        RgnResult rgn = RgnCalculator::compute_window_rgn(in, frame);
        CHECK(rgn.useCustomRgn);
        CHECK(rgn.hrgn != nullptr);
        CHECK(rgn.rgnRects.size() == 3);

        // Hit inside each island center
        for (uint32_t i = 0; i < frame.shapeCount; ++i) {
            int cx = static_cast<int>(frame.shapes[i].x + frame.shapes[i].w * 0.5f);
            int cy = static_cast<int>(frame.shapes[i].y + frame.shapes[i].h * 0.5f);
            CHECK(RgnCalculator::hit_test(rgn, cx, cy, in.widthPx, in.heightPx));
        }

        // Click-through in gap between Start and Apps, and between Apps and System
        if (vertical) {
            CHECK(!RgnCalculator::hit_test(rgn, 24, 114, in.widthPx, in.heightPx));
            CHECK(!RgnCalculator::hit_test(rgn, 24, 460, in.widthPx, in.heightPx));
        } else {
            CHECK(!RgnCalculator::hit_test(rgn, 400, 24, in.widthPx, in.heightPx));
            CHECK(!RgnCalculator::hit_test(rgn, 1250, 24, in.widthPx, in.heightPx));
        }

        // Fitts's Law: outermost screen-edge pixel aligned with each island MUST be hit
        for (uint32_t i = 0; i < frame.shapeCount; ++i) {
            int edgeX = static_cast<int>(frame.shapes[i].x + frame.shapes[i].w * 0.5f);
            int edgeY = static_cast<int>(frame.shapes[i].y + frame.shapes[i].h * 0.5f);
            switch (edge) {
                case TaskbarEdge::Bottom: edgeY = static_cast<int>(in.heightPx) - 1; break;
                case TaskbarEdge::Top:    edgeY = 0; break;
                case TaskbarEdge::Left:   edgeX = 0; break;
                case TaskbarEdge::Right:  edgeX = static_cast<int>(in.widthPx) - 1; break;
            }
            CHECK(RgnCalculator::hit_test(rgn, edgeX, edgeY, in.widthPx, in.heightPx));
        }

        // Without Fitts's Law (fittsEdgeExtend = 0): outermost screen-edge pixel in outerMarginEdge must pass through
        LayoutCalcInput noFitts = in;
        noFitts.layout.fittsEdgeExtend = 0;
        RgnResult rgnNoFitts = RgnCalculator::compute_window_rgn(noFitts, frame);
        CHECK(rgnNoFitts.useCustomRgn);
        {
            int edgeX = static_cast<int>(frame.shapes[1].x + frame.shapes[1].w * 0.5f);
            int edgeY = static_cast<int>(frame.shapes[1].y + frame.shapes[1].h * 0.5f);
            switch (edge) {
                case TaskbarEdge::Bottom: edgeY = static_cast<int>(in.heightPx) - 1; break;
                case TaskbarEdge::Top:    edgeY = 0; break;
                case TaskbarEdge::Left:   edgeX = 0; break;
                case TaskbarEdge::Right:  edgeX = static_cast<int>(in.widthPx) - 1; break;
            }
            CHECK(!RgnCalculator::hit_test(rgnNoFitts, edgeX, edgeY, in.widthPx, in.heightPx));
        }

        // Auto-hide active: must disable custom HRGN so edge unhide works everywhere
        LayoutCalcInput autoHide = in;
        autoHide.autoHideActive = true;
        RgnResult rgnAutoHide = RgnCalculator::compute_window_rgn(autoHide, frame);
        CHECK(!rgnAutoHide.useCustomRgn);
        CHECK(rgnAutoHide.hrgn == nullptr);
        if (vertical) {
            CHECK(RgnCalculator::hit_test(rgnAutoHide, 24, 460, in.widthPx, in.heightPx));
        } else {
            CHECK(RgnCalculator::hit_test(rgnAutoHide, 1250, 24, in.widthPx, in.heightPx));
        }
    }

    // clickThroughBetweenIcons = 1 vs 0 on Bottom taskbar
    {
        LayoutCalcInput in = make_edge_input(TaskbarEdge::Bottom, LayoutMode::IndividualElements);
        // App 0: [720..764], gap [764..772] (8px), App 1: [772..816]
        in.layout.appButtons.margin = 2.0f; // Insets each app to [722..762] and [774..814] -> 12px gap, mid = 768
        in.layout.clickThroughBetweenIslands = 1;
        in.layout.clickThroughBetweenIcons = 1;

        RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
        CHECK(frame.shapeCount == 5); // Start, 3 App circles/shapes, unified System capsule
        RgnResult rgnIcons = RgnCalculator::compute_window_rgn(in, frame);
        CHECK(rgnIcons.useCustomRgn);
        CHECK(RgnCalculator::hit_test(rgnIcons, 742, 24, in.widthPx, in.heightPx));  // Inside App 0
        CHECK(RgnCalculator::hit_test(rgnIcons, 794, 24, in.widthPx, in.heightPx));  // Inside App 1
        CHECK(!RgnCalculator::hit_test(rgnIcons, 768, 24, in.widthPx, in.heightPx)); // Gap between App 0 and App 1 -> click-through!

        // Now turn clickThroughBetweenIcons OFF (keep clickThroughBetweenIslands ON):
        // Gap between App 0 and App 1 becomes clickable, while gap between Apps and Tray stays click-through!
        in.layout.clickThroughBetweenIcons = 0;
        RgnResult rgnGrouped = RgnCalculator::compute_window_rgn(in, frame);
        CHECK(rgnGrouped.useCustomRgn);
        CHECK(RgnCalculator::hit_test(rgnGrouped, 768, 24, in.widthPx, in.heightPx));  // Same island -> clickable
        CHECK(!RgnCalculator::hit_test(rgnGrouped, 1250, 24, in.widthPx, in.heightPx)); // Between islands -> click-through
    }

    // Docked mode and ChromebookPill mode
    {
        LayoutCalcInput docked = make_edge_input(TaskbarEdge::Bottom, LayoutMode::Docked);
        RoundlyLayoutFrame fDocked = RgnCalculator::compute_layout_frame(docked);
        CHECK(fDocked.shapeCount == 1);
        CHECK(fDocked.shapes[0].w == 1920.0f && fDocked.shapes[0].h == 48.0f);
        RgnResult rDocked = RgnCalculator::compute_window_rgn(docked, fDocked);
        CHECK(!rDocked.useCustomRgn);

        // Full Width (Docked) must be one continuous full-edge strip on all 4 edges.
        const TaskbarEdge dockedEdges[4] = {
            TaskbarEdge::Left, TaskbarEdge::Top, TaskbarEdge::Right, TaskbarEdge::Bottom
        };
        for (TaskbarEdge de : dockedEdges) {
            LayoutCalcInput dockedEdge = make_edge_input(de, LayoutMode::Docked);
            const RoundlyLayoutFrame fEdge = RgnCalculator::compute_layout_frame(dockedEdge);
            CHECK(fEdge.shapeCount == 1);
            CHECK(fEdge.shapes[0].x == 0.0f && fEdge.shapes[0].y == 0.0f);
            CHECK(fEdge.shapes[0].w == static_cast<float>(dockedEdge.widthPx));
            CHECK(fEdge.shapes[0].h == static_cast<float>(dockedEdge.heightPx));
            CHECK(fEdge.shapes[0].cornerRadius == 0.0f);
            CHECK((fEdge.shapes[0].flags & kShapeFlagIsland) != 0);
            const RgnResult rEdge = RgnCalculator::compute_window_rgn(dockedEdge, fEdge);
            CHECK(!rEdge.useCustomRgn);
        }

        LayoutCalcInput pill = make_edge_input(TaskbarEdge::Bottom, LayoutMode::ChromebookPill);
        pill.elements = {
            { TaskbarElementKind::StartButton, 600.0f, 0.0f, 48.0f, 48.0f, true, false, false },
            { TaskbarElementKind::AppButton,   650.0f, 0.0f, 44.0f, 48.0f, true, false, false },
            { TaskbarElementKind::TrayArea,   1200.0f, 0.0f, 80.0f, 48.0f, true, false, false },
        };
        RoundlyLayoutFrame fPill = RgnCalculator::compute_layout_frame(pill);
        CHECK(fPill.shapeCount == 1);
        RgnResult rPill = RgnCalculator::compute_window_rgn(pill, fPill);
        CHECK(rPill.useCustomRgn);
        CHECK(RgnCalculator::hit_test(rPill, 900, 24, pill.widthPx, pill.heightPx));
        CHECK(!RgnCalculator::hit_test(rPill, 100, 24, pill.widthPx, pill.heightPx));
        CHECK(!RgnCalculator::hit_test(rPill, 1800, 24, pill.widthPx, pill.heightPx));
    }

    // Vertical packed taskbar at 200% DPI (96x1800, Left): outerMarginEnds must never clip Start or bottom Clock
    {
        LayoutCalcInput vPill{};
        vPill.edge = TaskbarEdge::Left;
        vPill.dpi = 192;
        vPill.widthPx = 96;
        vPill.heightPx = 1800;
        vPill.layout = make_default_layout(LayoutMode::ChromebookPill);
        vPill.layout.outerMarginEnds = 20.0f; // 40px @ 192 DPI
        vPill.elements = {
            { TaskbarElementKind::StartButton,      4.0f,    4.0f, 88.0f, 72.0f, true, false, false },
            { TaskbarElementKind::AppButton,        4.0f,  100.0f, 88.0f, 72.0f, true, false, false },
            { TaskbarElementKind::NotificationArea, 4.0f, 1720.0f, 88.0f, 76.0f, true, false, false },
        };
        RoundlyLayoutFrame fVPill = RgnCalculator::compute_layout_frame(vPill);
        CHECK(fVPill.shapeCount == 1);
        CHECK(fVPill.shapes[0].y <= 4.0f);
        CHECK(fVPill.shapes[0].y + fVPill.shapes[0].h >= 1796.0f);
        RgnResult rVPill = RgnCalculator::compute_window_rgn(vPill, fVPill);
        CHECK(rVPill.useCustomRgn);
        CHECK(RgnCalculator::hit_test(rVPill, 48, 12, vPill.widthPx, vPill.heightPx));
        CHECK(RgnCalculator::hit_test(rVPill, 48, 1790, vPill.widthPx, vPill.heightPx));

        LayoutCalcInput vIslands = vPill;
        vIslands.layout = make_default_layout(LayoutMode::Islands);
        vIslands.layout.outerMarginEnds = 12.0f; // 24px @ 192 DPI
        RoundlyLayoutFrame fVIslands = RgnCalculator::compute_layout_frame(vIslands);
        CHECK(fVIslands.shapeCount == 3);
        CHECK(fVIslands.shapes[0].y <= 4.0f);
        CHECK(fVIslands.shapes[2].y + fVIslands.shapes[2].h >= 1796.0f);
    }

    // 64-shape cap test
    {
        LayoutCalcInput many = make_edge_input(TaskbarEdge::Bottom, LayoutMode::IndividualElements);
        many.elements.clear();
        for (int i = 0; i < 80; ++i) {
            many.elements.push_back({ TaskbarElementKind::AppButton, 20.0f + i * 22.0f, 0.0f, 20.0f, 48.0f, true, false, false });
        }
        RoundlyLayoutFrame fMany = RgnCalculator::compute_layout_frame(many);
        CHECK(fMany.shapeCount == kMaxShapes);
    }

    // TaskbarSizeMode thickness calculation
    CHECK(RgnCalculator::compute_taskbar_thickness_dips(TaskbarSizeMode::Compact, 48.0f) == 36.0f);
    CHECK(RgnCalculator::compute_taskbar_thickness_dips(TaskbarSizeMode::Standard, 48.0f) == 48.0f);
    CHECK(RgnCalculator::compute_taskbar_thickness_dips(TaskbarSizeMode::Spacious, 48.0f) == 60.0f);
    CHECK(RgnCalculator::compute_taskbar_thickness_dips(TaskbarSizeMode::Custom, 54.0f) == 54.0f);
    CHECK(RgnCalculator::compute_taskbar_thickness_dips(TaskbarSizeMode::Custom, 10.0f) == 28.0f);
    CHECK(RgnCalculator::compute_taskbar_thickness_dips(TaskbarSizeMode::Custom, 200.0f) == 96.0f);
}

// =============================================================================
// 3. PropertyRollback tests
// =============================================================================
class MockPropertyBackend final : public IPropertyRollbackBackend {
public:
    std::unordered_map<std::wstring, PropertyValue> values;
    std::unordered_map<uint64_t, std::string> visuals;
    std::set<uint64_t> failingHandles;
    int clearCalls = 0;
    int setCalls = 0;
    int visualSetCalls = 0;

    static std::wstring key(uint64_t h, const std::wstring& p) {
        return std::to_wstring(h) + L"|" + p;
    }

    bool read_local_value(uint64_t h, const std::wstring& p, PropertyValue& out) noexcept override {
        if (failingHandles.count(h)) return false;
        auto it = values.find(key(h, p));
        if (it == values.end()) {
            out = PropertyValue::unset();
        } else {
            out = it->second;
        }
        return true;
    }

    bool set_value(uint64_t h, const std::wstring& p, const PropertyValue& v) noexcept override {
        if (failingHandles.count(h)) return false;
        ++setCalls;
        values[key(h, p)] = v;
        return true;
    }

    bool clear_value(uint64_t h, const std::wstring& p) noexcept override {
        if (failingHandles.count(h)) return false;
        ++clearCalls;
        values.erase(key(h, p));
        return true;
    }

    bool get_child_visual(uint64_t h, std::any& out) noexcept override {
        if (failingHandles.count(h)) return false;
        auto it = visuals.find(h);
        out = (it != visuals.end()) ? std::any(it->second) : std::any(std::string{});
        return true;
    }

    bool set_child_visual(uint64_t h, const std::any& vis) noexcept override {
        if (failingHandles.count(h)) return false;
        ++visualSetCalls;
        if (vis.has_value()) {
            if (const auto* s = std::any_cast<std::string>(&vis)) {
                visuals[h] = *s;
                return true;
            }
        }
        visuals[h].clear();
        return true;
    }
};

void test_property_rollback() {
    std::printf("--- test_property_rollback ---\n");
    MockPropertyBackend mock;
    PropertyRollbackJournal journal(&mock);

    // Handle 10: Opacity starts UnsetValue (not locally set)
    // Handle 20: CornerRadius starts with local value 4.0
    mock.values[MockPropertyBackend::key(20, L"CornerRadius")] = PropertyValue::from(4.0);
    // Handle 30: ChildVisual starts empty; Handle 40: ChildVisual starts "NativeVisual"
    mock.visuals[40] = "NativeVisual";
    // Handle 50: will be forgotten before rollback
    mock.values[MockPropertyBackend::key(50, L"Opacity")] = PropertyValue::from(1.0);
    // Handle 60: will fail during rollback (simulating closed XAML object)
    mock.values[MockPropertyBackend::key(60, L"Opacity")] = PropertyValue::from(0.8);

    // Apply multiple updates (first-write-wins must preserve original values)
    CHECK(journal.set_property(10, L"Opacity", PropertyValue::from(0.0)));
    CHECK(journal.set_property(10, L"Opacity", PropertyValue::from(0.2)));
    CHECK(journal.set_property(20, L"CornerRadius", PropertyValue::from(12.0)));
    CHECK(journal.set_property(20, L"CornerRadius", PropertyValue::from(20.0)));
    CHECK(journal.set_child_visual(30, std::any(std::string("GlassSprite"))));
    CHECK(journal.set_child_visual(30, std::any(std::string("AcrylicSprite"))));
    CHECK(journal.set_child_visual(40, std::any(std::string("OverrideVisual"))));
    CHECK(journal.set_property(50, L"Opacity", PropertyValue::from(0.0)));
    CHECK(journal.set_property(60, L"Opacity", PropertyValue::from(0.0)));

    CHECK(journal.tracked_property_count() == 4);
    CHECK(journal.tracked_visual_count() == 2);
    CHECK(journal.has_property(10, L"Opacity"));
    CHECK(std::any_cast<double>(mock.values[MockPropertyBackend::key(20, L"CornerRadius")].payload) == 20.0);
    CHECK(mock.visuals[30] == "AcrylicSprite");

    // Forget handle 50 (simulating node removed from XAML tree)
    journal.forget_element(50);
    CHECK(journal.tracked_property_count() == 3);
    CHECK(!journal.has_property(50, L"Opacity"));

    // Mark handle 60 as dead before rollback
    mock.failingHandles.insert(60);

    RollbackStats stats = journal.rollback_all();
    CHECK(stats.clearedValues == 1);    // Handle 10 cleared back to UnsetValue
    CHECK(stats.restoredValues == 1);   // Handle 20 restored to 4.0
    CHECK(stats.restoredVisuals == 2);  // Handles 30 and 40 restored
    CHECK(stats.failedOps == 1);        // Handle 60 failed gracefully without aborting others

    CHECK(mock.values.find(MockPropertyBackend::key(10, L"Opacity")) == mock.values.end());
    CHECK(std::any_cast<double>(mock.values[MockPropertyBackend::key(20, L"CornerRadius")].payload) == 4.0);
    CHECK(mock.visuals[30].empty());
    CHECK(mock.visuals[40] == "NativeVisual");
    CHECK(std::any_cast<double>(mock.values[MockPropertyBackend::key(50, L"Opacity")].payload) == 0.0); // Untouched because forgotten
    CHECK(journal.tracked_property_count() == 0);
    CHECK(journal.tracked_visual_count() == 0);

    // Second rollback is an idempotent no-op
    RollbackStats stats2 = journal.rollback_all();
    // FIX-3 T04: a failed first write never transfers ownership.
    MockPropertyBackend failed;
    PropertyRollbackJournal failedJournal(&failed);
    failed.values[MockPropertyBackend::key(70, L"Opacity")] = PropertyValue::from(0.7);
    failed.failingHandles.insert(70);
    CHECK(!failedJournal.set_property(70, L"Opacity", PropertyValue::from(0.0)));
    CHECK(!failedJournal.has_property(70, L"Opacity"));
    failed.failingHandles.clear();
    failed.values[MockPropertyBackend::key(70, L"Opacity")] = PropertyValue::from(0.9);
    CHECK(failedJournal.rollback_all().failedOps == 0);
    CHECK(std::any_cast<double>(failed.values[MockPropertyBackend::key(70, L"Opacity")].payload) == 0.9);

    // FIX-3 T04: rollback must preserve a later external edit, for regular and compact journals.
    MockPropertyBackend foreign;
    PropertyRollbackJournal foreignJournal(&foreign);
    CHECK(foreignJournal.set_property(71, L"Opacity", PropertyValue::from(0.2)));
    foreign.values[MockPropertyBackend::key(71, L"Opacity")] = PropertyValue::from(0.8);
    CHECK(foreignJournal.set_compact_property(1, 71, L"Margin", PropertyValue::from(4.0)));
    foreign.values[MockPropertyBackend::key(71, L"Margin")] = PropertyValue::from(9.0);
    CHECK(foreignJournal.rollback_all().failedOps == 0);
    CHECK(std::any_cast<double>(foreign.values[MockPropertyBackend::key(71, L"Opacity")].payload) == 0.8);
    CHECK(std::any_cast<double>(foreign.values[MockPropertyBackend::key(71, L"Margin")].payload) == 9.0);

    // FIX-3 T05: failed child visual attachment remains retryable and restores the original.
    MockPropertyBackend visualRetry;
    PropertyRollbackJournal visualJournal(&visualRetry);
    visualRetry.visuals[72] = "Native";
    visualRetry.failingHandles.insert(72);
    CHECK(!visualJournal.set_child_visual(72, std::any(std::string("Glass"))));
    visualRetry.failingHandles.clear();
    CHECK(visualJournal.set_child_visual(72, std::any(std::string("Glass"))));
    CHECK(visualJournal.rollback_all().restoredVisuals == 1);
    CHECK(visualRetry.visuals[72] == "Native");
}

void test_fix3_synthetic_rollback_contract() {
    std::printf("--- FIX-3 synthetic rollback contract ---\n");
    // Mirrors tap_site.cpp: a missing/incomplete walk rolls back live objects before unregister.
    MockPropertyBackend mock;
    PropertyRollbackJournal journal(&mock);
    mock.values[MockPropertyBackend::key(80, L"Margin")] = PropertyValue::from(7.0);
    mock.values[MockPropertyBackend::key(80, L"Width")] = PropertyValue::from(40.0);
    CHECK(journal.set_property(80, L"Margin", PropertyValue::from(0.0)));
    CHECK(journal.set_property(80, L"Width", PropertyValue::from(20.0)));
    CHECK(journal.rollback_element(80).failedOps == 0);
    CHECK(std::any_cast<double>(mock.values[MockPropertyBackend::key(80, L"Margin")].payload) == 7.0);
    CHECK(std::any_cast<double>(mock.values[MockPropertyBackend::key(80, L"Width")].payload) == 40.0);
    CHECK(!journal.has_element(80));
    CHECK(journal.rollback_all().failedOps == 0);
}

// =============================================================================
// 4. SquircleGeometrySource COM & CompositionGeometricClip tests
// =============================================================================
void test_squircle_geometry_source() {
    std::printf("--- test_squircle_geometry_source ---\n");

    winrt::com_ptr<ID2D1Factory> factory;
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_MULTI_THREADED,
        __uuidof(ID2D1Factory),
        nullptr,
        reinterpret_cast<void**>(factory.put()));
    CHECK(SUCCEEDED(hr) && factory != nullptr);

    // Single squircle source
    auto source = winrt::make<SquircleGeometrySource>(10.0f, 6.0f, 200.0f, 36.0f, 16.0f, 4.2f);
    auto interop = source.try_as<ABI::Windows::Graphics::IGeometrySource2DInterop>();
    CHECK(interop != nullptr);

    // GetGeometry (lazy internal factory)
    winrt::com_ptr<ID2D1Geometry> geo1;
    CHECK(SUCCEEDED(interop->GetGeometry(geo1.put())) && geo1 != nullptr);

    // TryGetGeometryUsingFactory (explicit caller factory)
    winrt::com_ptr<ID2D1Geometry> geo2;
    CHECK(SUCCEEDED(interop->TryGetGeometryUsingFactory(factory.get(), geo2.put())) && geo2 != nullptr);

    D2D1_RECT_F bounds{};
    CHECK(SUCCEEDED(geo2->GetBounds(nullptr, &bounds)));
    CHECK(std::fabs(bounds.left - 10.0f) < 0.5f);
    CHECK(std::fabs(bounds.top - 6.0f) < 0.5f);
    CHECK(std::fabs(bounds.right - 210.0f) < 0.5f);
    CHECK(std::fabs(bounds.bottom - 42.0f) < 0.5f);

    BOOL containsCenter = FALSE;
    BOOL containsCornerOutside = TRUE;
    BOOL containsMidEdge = FALSE;
    CHECK(SUCCEEDED(geo2->FillContainsPoint(D2D1::Point2F(110.0f, 24.0f), nullptr, &containsCenter)));
    CHECK(SUCCEEDED(geo2->FillContainsPoint(D2D1::Point2F(10.5f, 6.5f), nullptr, &containsCornerOutside)));
    CHECK(SUCCEEDED(geo2->FillContainsPoint(D2D1::Point2F(110.0f, 7.0f), nullptr, &containsMidEdge)));
    CHECK(containsCenter == TRUE);
    CHECK(containsCornerOutside == FALSE);
    CHECK(containsMidEdge == TRUE);

    // Multi-island squircle geometry
    std::vector<SquircleRect> islands = {
        { 12.0f, 6.0f, 52.0f, 36.0f, 14.0f, 4.2f },
        { 120.0f, 6.0f, 200.0f, 36.0f, 14.0f, 4.2f },
        { 400.0f, 6.0f, 120.0f, 36.0f, 14.0f, 4.2f }
    };
    auto multiSrc = make_squircle_geometry_source(islands, factory.get());
    auto multiInterop = multiSrc.try_as<ABI::Windows::Graphics::IGeometrySource2DInterop>();
    CHECK(multiInterop != nullptr);
    winrt::com_ptr<ID2D1Geometry> multiGeo;
    CHECK(SUCCEEDED(multiInterop->TryGetGeometryUsingFactory(factory.get(), multiGeo.put())) && multiGeo != nullptr);

    BOOL hit1 = FALSE, hit2 = FALSE, hit3 = FALSE, hitGap = TRUE;
    CHECK(SUCCEEDED(multiGeo->FillContainsPoint(D2D1::Point2F(38.0f, 24.0f), nullptr, &hit1)));
    CHECK(SUCCEEDED(multiGeo->FillContainsPoint(D2D1::Point2F(220.0f, 24.0f), nullptr, &hit2)));
    CHECK(SUCCEEDED(multiGeo->FillContainsPoint(D2D1::Point2F(460.0f, 24.0f), nullptr, &hit3)));
    CHECK(SUCCEEDED(multiGeo->FillContainsPoint(D2D1::Point2F(90.0f, 24.0f), nullptr, &hitGap)));
    CHECK(hit1 == TRUE && hit2 == TRUE && hit3 == TRUE && hitGap == FALSE);

    // Real Windows.UI.Composition CompositionGeometricClip + HostBackdropBrush (NO CompositionMaskBrush!)
    DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
    winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
    HRESULT hrDqc = CreateDispatcherQueueController(
        dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
    CHECK(SUCCEEDED(hrDqc) && dqc != nullptr);
    if (SUCCEEDED(hrDqc)) {
        winrt::Windows::UI::Composition::Compositor compositor;
        auto clip = create_squircle_geometric_clip(compositor, islands);
        CHECK(clip != nullptr);

        auto container = compositor.CreateContainerVisual();
        container.Size({ 600.0f, 48.0f });
        container.Clip(clip);

        auto sprite = compositor.CreateSpriteVisual();
        sprite.Size({ 600.0f, 48.0f });
        sprite.Brush(compositor.CreateHostBackdropBrush());
        container.Children().InsertAtTop(sprite);
        CHECK(container.Clip() != nullptr);
    }
}

class MockXamlDiagnostics final : public IXamlDiagnostics {
public:
    explicit MockXamlDiagnostics(std::wstring initData) : m_initData(std::move(initData)) {}
    ~MockXamlDiagnostics() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IXamlDiagnostics)) {
            *ppv = static_cast<IXamlDiagnostics*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1);
    }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        long c = m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (c == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(c);
    }
    HRESULT STDMETHODCALLTYPE GetDispatcher(IInspectable** ppDispatcher) noexcept override {
        if (ppDispatcher) *ppDispatcher = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetUiLayer(IInspectable** ppLayer) noexcept override {
        if (ppLayer) *ppLayer = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetApplication(IInspectable** ppApplication) noexcept override {
        if (ppApplication) *ppApplication = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetIInspectableFromHandle(InstanceHandle, IInspectable** ppInstance) noexcept override {
        if (ppInstance) *ppInstance = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetHandleFromIInspectable(IInspectable*, InstanceHandle*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE HitTest(RECT, unsigned int* pCount, InstanceHandle**) noexcept override {
        if (pCount) *pCount = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE RegisterInstance(IInspectable*, InstanceHandle*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetInitializationData(BSTR* pInitializationData) noexcept override {
        if (!pInitializationData) return E_POINTER;
        *pInitializationData = SysAllocString(m_initData.c_str());
        return (*pInitializationData != nullptr) ? S_OK : E_OUTOFMEMORY;
    }

private:
    std::atomic<long> m_ref{ 1 };
    std::wstring m_initData;
};

// Mock TAP host that exposes both IXamlDiagnostics and IVisualTreeService3 and delivers
// the initial visual-tree snapshot synchronously from AdviseVisualTreeChange, matching
// real XAML TAP behavior (SetSite -> Advise -> OnVisualTreeChange Add events).
class MockXamlDiagnosticsWithTree final : public IXamlDiagnostics, public IVisualTreeService3 {
public:
    explicit MockXamlDiagnosticsWithTree(std::wstring initData) : m_initData(std::move(initData)) {}
    ~MockXamlDiagnosticsWithTree() {
        if (m_callback) {
            m_callback->Release();
            m_callback = nullptr;
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IXamlDiagnostics)) {
            *ppv = static_cast<IXamlDiagnostics*>(this);
        } else if (riid == __uuidof(IVisualTreeService3)) {
            *ppv = static_cast<IVisualTreeService3*>(this);
        } else if (riid == __uuidof(IVisualTreeService2)) {
            *ppv = static_cast<IVisualTreeService2*>(this);
        } else if (riid == __uuidof(IVisualTreeService)) {
            *ppv = static_cast<IVisualTreeService*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1);
    }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        long c = m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (c == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(c);
    }

    // IXamlDiagnostics
    HRESULT STDMETHODCALLTYPE GetDispatcher(IInspectable** ppDispatcher) noexcept override {
        if (ppDispatcher) *ppDispatcher = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetUiLayer(IInspectable** ppLayer) noexcept override {
        if (ppLayer) *ppLayer = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetApplication(IInspectable** ppApplication) noexcept override {
        if (ppApplication) *ppApplication = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetIInspectableFromHandle(InstanceHandle, IInspectable** ppInstance) noexcept override {
        if (ppInstance) *ppInstance = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetHandleFromIInspectable(IInspectable*, InstanceHandle*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE HitTest(RECT, unsigned int* pCount, InstanceHandle**) noexcept override {
        if (pCount) *pCount = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE RegisterInstance(IInspectable*, InstanceHandle*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetInitializationData(BSTR* pInitializationData) noexcept override {
        if (!pInitializationData) return E_POINTER;
        *pInitializationData = SysAllocString(m_initData.c_str());
        return (*pInitializationData != nullptr) ? S_OK : E_OUTOFMEMORY;
    }

    // IVisualTreeService
    HRESULT STDMETHODCALLTYPE AdviseVisualTreeChange(IVisualTreeServiceCallback* pCallback) noexcept override {
        if (!pCallback) return E_POINTER;
        if (m_callback) m_callback->Release();
        m_callback = pCallback;
        m_callback->AddRef();
        ++adviseCalls;
        auto addNode = [&](InstanceHandle parent, InstanceHandle h, const wchar_t* type, const wchar_t* name) {
            ParentChildRelation rel{ parent, h, 0u };
            VisualElement ve{};
            ve.Handle = h;
            ve.Type = SysAllocString(type);
            ve.Name = SysAllocString(name);
            if (m_callback) m_callback->OnVisualTreeChange(rel, ve, Add);
            SysFreeString(ve.Type);
            SysFreeString(ve.Name);
            ++snapshotEvents;
        };
        addNode(0, 3001, L"Taskbar.TaskbarFrame", L"TaskbarFrame");
        addNode(3001, 3002, L"Taskbar.TaskbarBackground", L"BackgroundControl");
        addNode(3002, 3003, L"Windows.UI.Xaml.Shapes.Rectangle", L"BackgroundFill");
        addNode(3001, 3004, L"Microsoft.UI.Xaml.Controls.ItemsRepeater", L"TaskbarFrameRepeater");
        addNode(3004, 3005, L"Taskbar.ExperienceToggleButton", L"LaunchListButton");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UnadviseVisualTreeChange(IVisualTreeServiceCallback* pCallback) noexcept override {
        ++unadviseCalls;
        if (m_callback && (!pCallback || m_callback == pCallback)) {
            m_callback->Release();
            m_callback = nullptr;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEnums(unsigned int* pCount, EnumType**) noexcept override {
        if (pCount) *pCount = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(BSTR, BSTR, InstanceHandle*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValuesChain(
        InstanceHandle, unsigned int* pSourceCount, PropertyChainSource**,
        unsigned int* pPropertyCount, PropertyChainValue**) noexcept override {
        if (pSourceCount) *pSourceCount = 0;
        if (pPropertyCount) *pPropertyCount = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetProperty(InstanceHandle, InstanceHandle, unsigned int) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ClearProperty(InstanceHandle, unsigned int) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetCollectionCount(InstanceHandle, unsigned int* pCollectionSize) noexcept override {
        if (pCollectionSize) *pCollectionSize = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetCollectionElements(
        InstanceHandle, unsigned int, unsigned int* pElementCount, CollectionElementValue**) noexcept override {
        if (pElementCount) *pElementCount = 0;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE AddChild(InstanceHandle, InstanceHandle, unsigned int) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE RemoveChild(InstanceHandle, unsigned int) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ClearChildren(InstanceHandle) noexcept override {
        return E_NOTIMPL;
    }

    // IVisualTreeService2
    HRESULT STDMETHODCALLTYPE GetPropertyIndex(InstanceHandle, LPCWSTR, unsigned int*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetProperty(InstanceHandle, unsigned int, InstanceHandle*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ReplaceResource(InstanceHandle, InstanceHandle, InstanceHandle) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE RenderTargetBitmap(
        InstanceHandle, RenderTargetBitmapOptions, unsigned int, unsigned int, IBitmapData**) noexcept override {
        return E_NOTIMPL;
    }

    // IVisualTreeService3
    HRESULT STDMETHODCALLTYPE ResolveResource(InstanceHandle, LPCWSTR, ResourceType, unsigned int) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetDictionaryItem(InstanceHandle, LPCWSTR, BOOL, InstanceHandle*) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE AddDictionaryItem(InstanceHandle, InstanceHandle, InstanceHandle) noexcept override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE RemoveDictionaryItem(InstanceHandle, InstanceHandle) noexcept override {
        return E_NOTIMPL;
    }

    std::atomic<int> adviseCalls{ 0 };
    std::atomic<int> unadviseCalls{ 0 };
    std::atomic<int> snapshotEvents{ 0 };

private:
    std::atomic<long> m_ref{ 1 };
    std::wstring m_initData;
    IVisualTreeServiceCallback* m_callback = nullptr;
};

// =============================================================================
// 5. Autonomous COM & Protocol M1 Contract check for RoundlyTAP.dll (NO explorer.exe!)
// =============================================================================
void test_tap_dll_com_exports() {
    std::printf("--- test_tap_dll_com_exports ---\n");

    static_assert(sizeof(RoundlyTapHelloPayload) == 40, "RoundlyTapHelloPayload size mismatch");
    CHECK(is_version_agnostic_control_msg(static_cast<uint32_t>(RoundlyIpcMsgType::Ping)));
    CHECK(is_version_agnostic_control_msg(static_cast<uint32_t>(RoundlyIpcMsgType::Hello)));
    CHECK(is_version_agnostic_control_msg(static_cast<uint32_t>(RoundlyIpcMsgType::Detach)));
    CHECK(!is_version_agnostic_control_msg(static_cast<uint32_t>(RoundlyIpcMsgType::SetConfig)));

    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();

    std::vector<std::filesystem::path> candidates = {
        exeDir / L"RoundlyTAP.dll",
        exeDir.parent_path().parent_path() / L"src" / L"tap" / L"RoundlyTAP.dll",
        exeDir.parent_path() / L"src" / L"tap" / L"RoundlyTAP.dll"
    };

    std::filesystem::path dllPath;
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c)) {
            dllPath = c;
            break;
        }
    }
    CHECK(!dllPath.empty());
    if (dllPath.empty()) return;

    HMODULE mod = LoadLibraryW(dllPath.c_str());
    CHECK(mod != nullptr);
    if (!mod) return;

    using PFN_DllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    using PFN_DllCanUnloadNow = HRESULT(STDAPICALLTYPE*)();

    auto pGetClassObject = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    auto pCanUnloadNow = reinterpret_cast<PFN_DllCanUnloadNow>(GetProcAddress(mod, "DllCanUnloadNow"));
    CHECK(pGetClassObject != nullptr);
    CHECK(pCanUnloadNow != nullptr);

    if (pGetClassObject && pCanUnloadNow) {
        CHECK(pCanUnloadNow() == S_OK);

        // Unknown CLSID must return CLASS_E_CLASSNOTAVAILABLE
        CLSID bogusClsid = { 0x11111111, 0x2222, 0x3333, { 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb } };
        winrt::com_ptr<IClassFactory> bogusFactory;
        CHECK(pGetClassObject(bogusClsid, IID_IClassFactory, reinterpret_cast<void**>(bogusFactory.put())) == CLASS_E_CLASSNOTAVAILABLE);

        // Canonical CLSID_RoundlyTap + M1 Hello/D7/Detach protocol test against local mock site (0 explorer windows touched)
        {
            winrt::com_ptr<IClassFactory> factory;
            CHECK(SUCCEEDED(pGetClassObject(CLSID_RoundlyTap, IID_IClassFactory, reinterpret_cast<void**>(factory.put()))));
            CHECK(factory != nullptr);
            CHECK(pCanUnloadNow() == S_FALSE);

            winrt::com_ptr<IObjectWithSite> site;
            CHECK(SUCCEEDED(factory->CreateInstance(nullptr, __uuidof(IObjectWithSite), reinterpret_cast<void**>(site.put()))));
            CHECK(site != nullptr);

            winrt::com_ptr<IVisualTreeServiceCallback2> cb2;
            CHECK(SUCCEEDED(site->QueryInterface(__uuidof(IVisualTreeServiceCallback2), reinterpret_cast<void**>(cb2.put()))));
            CHECK(cb2 != nullptr);

            // Spin up lightweight mock daemon pipe for TapHeartbeat + LogBatch
            const std::wstring mockDaemonPipe = L"\\\\.\\pipe\\RoundlyTapTestDaemon_" + std::to_wstring(GetCurrentProcessId());
            std::atomic<bool> stopMock{ false };
            HANDLE mockReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            HANDLE mockStopEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            std::atomic<bool> gotHeartbeat{ false };
            std::atomic<bool> gotLogBatch{ false };
            std::mutex healthMtx;
            std::vector<RoundlyRoleHealthPayload> healthReports;

            auto ov_read = [&](HANDLE hp, void* dst, uint32_t bytes, HANDLE ovEvt) -> bool {
                auto* out = static_cast<uint8_t*>(dst);
                uint32_t total = 0;
                while (total < bytes) {
                    ResetEvent(ovEvt);
                    OVERLAPPED ov{};
                    ov.hEvent = ovEvt;
                    DWORD rd = 0;
                    if (!ReadFile(hp, out + total, bytes - total, &rd, &ov)) {
                        if (GetLastError() != ERROR_IO_PENDING) return false;
                        HANDLE ws[2] = { mockStopEvt, ovEvt };
                        if (WaitForMultipleObjects(2, ws, FALSE, 2000) != WAIT_OBJECT_0 + 1) {
                            CancelIoEx(hp, &ov);
                            DWORD d = 0;
                            GetOverlappedResult(hp, &ov, &d, TRUE);
                            return false;
                        }
                        if (!GetOverlappedResult(hp, &ov, &rd, FALSE)) return false;
                    }
                    if (rd == 0) return false;
                    total += rd;
                }
                return true;
            };

            auto ov_write = [&](HANDLE hp, const void* src, uint32_t bytes, HANDLE ovEvt) -> bool {
                const auto* in = static_cast<const uint8_t*>(src);
                uint32_t total = 0;
                while (total < bytes) {
                    ResetEvent(ovEvt);
                    OVERLAPPED ov{};
                    ov.hEvent = ovEvt;
                    DWORD wr = 0;
                    if (!WriteFile(hp, in + total, bytes - total, &wr, &ov)) {
                        if (GetLastError() != ERROR_IO_PENDING) return false;
                        HANDLE ws[2] = { mockStopEvt, ovEvt };
                        if (WaitForMultipleObjects(2, ws, FALSE, 2000) != WAIT_OBJECT_0 + 1) {
                            CancelIoEx(hp, &ov);
                            DWORD d = 0;
                            GetOverlappedResult(hp, &ov, &d, TRUE);
                            return false;
                        }
                        if (!GetOverlappedResult(hp, &ov, &wr, FALSE)) return false;
                    }
                    if (wr == 0) return false;
                    total += wr;
                }
                return true;
            };

            std::thread mockServer([&]() {
                HANDLE ovEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                HANDLE hPipe = CreateNamedPipeW(
                    mockDaemonPipe.c_str(),
                    PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                    PIPE_UNLIMITED_INSTANCES,
                    16384, 16384, 0, nullptr);
                if (mockReady) SetEvent(mockReady);
                while (!stopMock.load(std::memory_order_acquire) && hPipe != INVALID_HANDLE_VALUE) {
                    ResetEvent(ovEvt);
                    OVERLAPPED ov{};
                    ov.hEvent = ovEvt;
                    BOOL conn = ConnectNamedPipe(hPipe, &ov);
                    if (!conn) {
                        DWORD e = GetLastError();
                        if (e == ERROR_PIPE_CONNECTED) {
                            conn = TRUE;
                        } else if (e == ERROR_IO_PENDING) {
                            HANDLE ws[2] = { mockStopEvt, ovEvt };
                            if (WaitForMultipleObjects(2, ws, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                                CancelIoEx(hPipe, &ov);
                                DWORD d = 0;
                                GetOverlappedResult(hPipe, &ov, &d, TRUE);
                                break;
                            }
                            DWORD d = 0;
                            conn = GetOverlappedResult(hPipe, &ov, &d, FALSE);
                        }
                    }
                    if (conn) {
                        HANDLE nextPipe = CreateNamedPipeW(
                            mockDaemonPipe.c_str(),
                            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES,
                            16384, 16384, 0, nullptr);
                        RoundlyIpcHeader h{};
                        if (ov_read(hPipe, &h, sizeof(h), ovEvt) && h.magic == kIpcMagic && h.payloadSize <= 65536u) {
                            std::vector<uint8_t> p(h.payloadSize);
                            bool payloadOk = (h.payloadSize == 0) || ov_read(hPipe, p.data(), h.payloadSize, ovEvt);
                            if (payloadOk) {
                                if (h.type == static_cast<uint32_t>(RoundlyIpcMsgType::TapHeartbeat)) {
                                    gotHeartbeat.store(true, std::memory_order_release);
                                } else if (h.type == static_cast<uint32_t>(RoundlyIpcMsgType::LogBatch)) {
                                    gotLogBatch.store(true, std::memory_order_release);
                                } else if (h.type == static_cast<uint32_t>(RoundlyIpcMsgType::RoleHealth) &&
                                           p.size() == sizeof(RoundlyRoleHealthPayload)) {
                                    RoundlyRoleHealthPayload rh{};
                                    std::memcpy(&rh, p.data(), sizeof(rh));
                                    std::lock_guard<std::mutex> hlock(healthMtx);
                                    healthReports.push_back(rh);
                                }
                                RoundlyIpcHeader ack{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(RoundlyIpcMsgType::Ack), 0 };
                                ov_write(hPipe, &ack, sizeof(ack), ovEvt);
                            }
                        }
                        FlushFileBuffers(hPipe);
                        DisconnectNamedPipe(hPipe);
                        CloseHandle(hPipe);
                        hPipe = nextPipe;
                    } else {
                        CloseHandle(hPipe);
                        hPipe = INVALID_HANDLE_VALUE;
                    }
                }
                if (hPipe != INVALID_HANDLE_VALUE) CloseHandle(hPipe);
                if (ovEvt) CloseHandle(ovEvt);
            });

            if (mockReady) WaitForSingleObject(mockReady, 2000);

            const std::wstring mockTapPipe =
                L"\\\\.\\pipe\\RoundlyTapIpcTest_" + std::to_wstring(GetCurrentProcessId());
            winrt::com_ptr<IXamlDiagnostics> mockDiag;
            mockDiag.attach(new MockXamlDiagnostics(
                mockDaemonPipe + L"|pid=" + std::to_wstring(GetCurrentProcessId()) + L"|tappipe=" + mockTapPipe));
            CHECK(site->SetSite(mockDiag.get()) == S_OK);

            // Helper to send a raw request to isolated mockTapPipe
            auto tap_req = [&mockTapPipe](uint32_t version, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize,
                              RoundlyIpcHeader& outHdr, std::vector<uint8_t>& outPayload) -> bool {
                HANDLE hp = INVALID_HANDLE_VALUE;
                for (int i = 0; i < 40; ++i) {
                    hp = CreateFileW(mockTapPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                    if (hp != INVALID_HANDLE_VALUE) break;
                    Sleep(50);
                }
                if (hp == INVALID_HANDLE_VALUE) return false;
                RoundlyIpcHeader req{ kIpcMagic, version, static_cast<uint32_t>(type), payloadSize };
                bool ok = ipc_write_exact(hp, &req, sizeof(req)) &&
                          (payloadSize == 0 || ipc_write_exact(hp, payload, payloadSize)) &&
                          ipc_recv_message(hp, outHdr, outPayload);
                CloseHandle(hp);
                return ok;
            };

            // 5a. M1 Hello handshake
            {
                RoundlyIpcHeader respH{};
                std::vector<uint8_t> respP;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::Hello, nullptr, 0, respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Hello));
                CHECK(respP.size() == sizeof(RoundlyTapHelloPayload));
                if (respP.size() == sizeof(RoundlyTapHelloPayload)) {
                    RoundlyTapHelloPayload hp{};
                    std::memcpy(&hp, respP.data(), sizeof(hp));
                    CHECK(hp.protocolVersion == kProtocolVersion);
                    CHECK(hp.tapPid == GetCurrentProcessId());
                    CHECK(std::strlen(hp.tapVersion) > 0);
                }
            }

            // 5b. D7 TransferSurfaceHandle with reserved == 0 must be rejected cleanly
            {
                RoundlySurfaceTransferPayload badSurf{};
                badSurf.surfaceHandleValue = 0x1234ull;
                badSurf.widthPx = 1920;
                badSurf.heightPx = 48;
                badSurf.reserved = 0; // Forbidden! Must match target explorer PID
                RoundlyIpcHeader respH{};
                std::vector<uint8_t> respP;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::TransferSurfaceHandle, &badSurf, sizeof(badSurf), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
            }

            // 5b-ext. M3 Multi-monitor TransferSurfaceHandle with monitorKey and matching PID
            // FIX-2 I11: idempotent duplicate Ack, cancel releases once, repeated cancel rejected.
            {
                HANDLE hDummySurface = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                CHECK(hDummySurface != nullptr);
                if (hDummySurface) {
                    RoundlySurfaceTransferPayload mmSurf{};
                    mmSurf.surfaceHandleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hDummySurface));
                    mmSurf.widthPx = 1920;
                    mmSurf.heightPx = 48;
                    mmSurf.monitorIndex = compute_monitor_rect_key(RECT{ -1920, 0, 0, 1080 });
                    mmSurf.reserved = GetCurrentProcessId();
                    RoundlyIpcHeader respH{};
                    std::vector<uint8_t> respP;
                    const bool reqOk = tap_req(kProtocolVersion, RoundlyIpcMsgType::TransferSurfaceHandle, &mmSurf, sizeof(mmSurf), respH, respP);
                    CHECK(reqOk && respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                    if (!reqOk || respH.type != static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
                        CloseHandle(hDummySurface);
                    } else {
                        CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::TransferSurfaceHandle, &mmSurf, sizeof(mmSurf), respH, respP) &&
                              respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                        CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::TransferSurfaceCancel, &mmSurf, sizeof(mmSurf), respH, respP) &&
                              respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                        CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::TransferSurfaceCancel, &mmSurf, sizeof(mmSurf), respH, respP) &&
                              respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                        HANDLE hDummySurface2 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                        CHECK(hDummySurface2 != nullptr);
                        if (hDummySurface2) {
                            RoundlySurfaceTransferPayload mmSurf2 = mmSurf;
                            mmSurf2.surfaceHandleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hDummySurface2));
                            CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::TransferSurfaceHandle, &mmSurf2, sizeof(mmSurf2), respH, respP) &&
                                  respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                        }
                    }
                }
            }

            // Confirm outbound TapHeartbeat & LogBatch arrived at mock daemon
            for (int i = 0; i < 60 && !(gotHeartbeat.load() && gotLogBatch.load()); ++i) {
                Sleep(25);
            }
            CHECK(gotHeartbeat.load());
            CHECK(gotLogBatch.load());

            // 5b-M2. SetSelectorProfile (observation mode) + live OnVisualTreeChange RoleHealth progression
            {
                RoundlySelectorProfile obsProf = SelectorEngine::make_builtin_default_profile();
                obsProf.flags = kProfileFlagObservationOnly | kProfileFlagAllowStyleOnHealthy;
                strncpy_s(obsProf.profileId, sizeof(obsProf.profileId), "win11-unknown-observe", _TRUNCATE);

                {
                    std::lock_guard<std::mutex> hlock(healthMtx);
                    healthReports.clear();
                }

                RoundlyIpcHeader respH{};
                std::vector<uint8_t> respP;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetSelectorProfile, &obsProf, sizeof(obsProf), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

                // FIX-2 I03: unterminated profileId must be rejected without changing active profile.
                {
                    RoundlySelectorProfile badProf = obsProf;
                    std::memset(badProf.profileId, 'A', sizeof(badProf.profileId));
                    CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetSelectorProfile, &badProf, sizeof(badProf), respH, respP));
                    CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
                    // FIX-2 I04/K06: invalid config payload rejected.
                    RoundlyConfigSnapshot badCfg = make_default_config();
                    badCfg.baseMaterial.blur = std::numeric_limits<float>::quiet_NaN();
                    CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetConfig, &badCfg, sizeof(badCfg), respH, respP));
                    CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
                }

                auto add_mock_node = [&](InstanceHandle parent, InstanceHandle handle, const wchar_t* typeStr, const wchar_t* nameStr) {
                    ParentChildRelation rel{ parent, handle, 0u };
                    VisualElement ve{};
                    ve.Handle = handle;
                    ve.Type = SysAllocString(typeStr);
                    ve.Name = SysAllocString(nameStr);
                    HRESULT hrAdd = cb2->OnVisualTreeChange(rel, ve, Add);
                    SysFreeString(ve.Type);
                    SysFreeString(ve.Name);
                    return hrAdd;
                };

                // Add 3 of 4 critical nodes (ItemsRepeater missing yet) -> observationOnly=1, stylingAllowed=0
                CHECK(add_mock_node(0, 1001, L"Taskbar.TaskbarFrame", L"TaskbarFrame") == S_OK);
                CHECK(add_mock_node(1001, 1002, L"Taskbar.TaskbarBackground", L"BackgroundControl") == S_OK);
                CHECK(add_mock_node(1002, 1003, L"Windows.UI.Xaml.Shapes.Rectangle", L"BackgroundFill") == S_OK);

                bool sawBlockedObserve = false;
                for (int i = 0; i < 60 && !sawBlockedObserve; ++i) {
                    {
                        std::lock_guard<std::mutex> hlock(healthMtx);
                        for (const auto& rh : healthReports) {
                            if (std::string(rh.profileId) == "win11-unknown-observe" &&
                                rh.observationOnly == 1 &&
                                rh.stylingAllowed == 0 &&
                                (rh.foundRoleMask & kRoleBitTaskbarFrame) != 0 &&
                                (rh.foundRoleMask & kRoleBitBackgroundControl) != 0 &&
                                (rh.foundRoleMask & kRoleBitBackgroundFill) != 0) {
                                sawBlockedObserve = true;
                                break;
                            }
                        }
                    }
                    if (!sawBlockedObserve) Sleep(25);
                }
                CHECK(sawBlockedObserve);

                // Add 4th critical node (ItemsRepeater) -> stylingAllowed transitions to 1
                CHECK(add_mock_node(1001, 1004, L"Microsoft.UI.Xaml.Controls.ItemsRepeater", L"TaskbarFrameRepeater") == S_OK);
                bool sawHealthyObserve = false;
                for (int i = 0; i < 60 && !sawHealthyObserve; ++i) {
                    {
                        std::lock_guard<std::mutex> hlock(healthMtx);
                        for (const auto& rh : healthReports) {
                            if (std::string(rh.profileId) == "win11-unknown-observe" &&
                                rh.observationOnly == 1 &&
                                rh.stylingAllowed == 1 &&
                                (rh.foundRoleMask & kCriticalRoleMask) == kCriticalRoleMask) {
                                sawHealthyObserve = true;
                                break;
                            }
                        }
                    }
                    if (!sawHealthyObserve) Sleep(25);
                }
                CHECK(sawHealthyObserve);
            }

            // 5b-W2. Wave 2 IPC 18 SetMonitorAppearance (ApplyTap validation + stale epoch/serial rejection)
            {
                auto make_apply_tap = [](uint32_t monKey, uint64_t epoch, uint64_t serial) {
                    RoundlyMonitorAppearancePayload ap{};
                    ap.version = kAppearancePayloadVersion;
                    ap.sizeBytes = sizeof(RoundlyMonitorAppearancePayload);
                    ap.daemonEpoch = epoch;
                    ap.serial = serial;
                    ap.configRevision = 1u;
                    ap.activeState = 0u;
                    ap.effectiveTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                    ap.flags = kAppearanceAdaptive;
                    ap.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
                    ap.phase = static_cast<uint32_t>(AppearancePhase::ApplyTap);
                    ap.analysis.version = kAppearancePayloadVersion;
                    ap.analysis.sizeBytes = sizeof(RoundlyWallpaperAnalysisPayload);
                    ap.analysis.monitorKey = monKey;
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
                    ap.luminosityOpacity = 1.00f;
                    ap.noiseOpacity = 0.0f;
                    ap.strokeR = 1.0f;
                    ap.strokeG = 1.0f;
                    ap.strokeB = 1.0f;
                    ap.strokeOpacity = 0.08f;
                    ap.minBackgroundY = 0.0f;
                    ap.maxBackgroundY = 0.183f;
                    return ap;
                };

                const uint32_t mkTest = compute_monitor_rect_key(RECT{ 0, 0, 2560, 1440 });
                RoundlyIpcHeader respH{};
                std::vector<uint8_t> respP;

                // Malformed size -> Error
                uint32_t tiny = 0u;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &tiny, sizeof(tiny), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                // Wrong phase (PrepareRender) -> Error
                auto badPhase = make_apply_tap(mkTest, 1000ull, 1ull);
                badPhase.phase = static_cast<uint32_t>(AppearancePhase::PrepareRender);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &badPhase, sizeof(badPhase), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                // Zero epoch/serial -> Error
                auto zeroEpoch = make_apply_tap(mkTest, 0ull, 1ull);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &zeroEpoch, sizeof(zeroEpoch), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                // Valid initial ApplyTap -> Ack
                auto ap1 = make_apply_tap(mkTest, 1000ull, 1ull);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &ap1, sizeof(ap1), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

                // Duplicate/stale serial in same epoch -> Error
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &ap1, sizeof(ap1), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                // Stale earlier daemonEpoch -> Error
                auto staleEpoch = make_apply_tap(mkTest, 999ull, 999ull);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &staleEpoch, sizeof(staleEpoch), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                // Monotonic next serial -> Ack
                auto ap2 = make_apply_tap(mkTest, 1000ull, 2ull);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &ap2, sizeof(ap2), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

                // FIX-2 I14: invalid nested/edge/flags payload rejected.
                auto badEdge = make_apply_tap(mkTest, 1000ull, 3ull);
                badEdge.analysis.edge = 4u;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &badEdge, sizeof(badEdge), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
                auto badFlags = make_apply_tap(mkTest, 1000ull, 3ull);
                badFlags.flags |= (1u << 20);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &badFlags, sizeof(badFlags), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                // Newer daemon restart epoch resets serial watermark -> Ack, then older epoch rejected
                auto newEpoch = make_apply_tap(mkTest, 2000ull, 1ull);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &newEpoch, sizeof(newEpoch), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                auto oldAfterRestart = make_apply_tap(mkTest, 1000ull, 999ull);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::SetMonitorAppearance, &oldAfterRestart, sizeof(oldAfterRestart), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                // ApplyPreset Wave 2C: Schema v4 + valid legacy/v3 codes -> Ack; reserved ID 1 & future schema -> Error
                const uint32_t v4Mica = encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ThemeDefault, true);
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::ApplyPreset, &v4Mica, sizeof(v4Mica), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                const uint32_t legacyZero = 0u;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::ApplyPreset, &legacyZero, sizeof(legacyZero), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                const uint32_t v3Hex = 0x03000003u;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::ApplyPreset, &v3Hex, sizeof(v3Hex), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                const uint32_t reservedAero = 0x02000001u;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::ApplyPreset, &reservedAero, sizeof(reservedAero), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
                const uint32_t futureSchema = 0x05000000u;
                CHECK(tap_req(kProtocolVersion, RoundlyIpcMsgType::ApplyPreset, &futureSchema, sizeof(futureSchema), respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
            }

            // 5c. D6 Version-agnostic Detach (hdr.version = 999) must reply Ack and shut down mockTapPipe
            {
                RoundlyIpcHeader respH{};
                std::vector<uint8_t> respP;
                CHECK(tap_req(999u, RoundlyIpcMsgType::Detach, nullptr, 0, respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

                bool pipeClosed = false;
                for (int w = 0; w < 20; ++w) {
                    if (!WaitNamedPipeW(mockTapPipe.c_str(), 50) && GetLastError() == ERROR_FILE_NOT_FOUND) {
                        pipeClosed = true;
                        break;
                    }
                    Sleep(25);
                }
                CHECK(pipeClosed);
            }

            // FIX-LIVE: re-attaching the same COM site must reset lifecycle flags before
            // AdviseVisualTreeChange so the synchronous initial snapshot is not dropped;
            // Detach must close pending surface handles and ignore post-detach tree events.
            {
                const std::wstring reattachTapPipe =
                    L"\\\\.\\pipe\\RoundlyTapReattach_" + std::to_wstring(GetCurrentProcessId());
                winrt::com_ptr<IClassFactory> rfactory;
                CHECK(SUCCEEDED(pGetClassObject(CLSID_RoundlyTap, IID_IClassFactory, reinterpret_cast<void**>(rfactory.put()))));
                winrt::com_ptr<IObjectWithSite> rsite;
                CHECK(rfactory && SUCCEEDED(rfactory->CreateInstance(nullptr, __uuidof(IObjectWithSite), reinterpret_cast<void**>(rsite.put()))));
                if (rsite) {
                    winrt::com_ptr<IVisualTreeServiceCallback2> rcb2;
                    CHECK(SUCCEEDED(rsite->QueryInterface(__uuidof(IVisualTreeServiceCallback2), reinterpret_cast<void**>(rcb2.put()))));
                    auto* mockVts = new MockXamlDiagnosticsWithTree(
                        mockDaemonPipe + L"|pid=" + std::to_wstring(GetCurrentProcessId()) + L"|tappipe=" + reattachTapPipe);
                    winrt::com_ptr<IXamlDiagnostics> rdiag;
                    rdiag.attach(mockVts);

                    auto wait_nodes = [&](size_t minNodes) -> bool {
                        for (int i = 0; i < 100; ++i) {
                            {
                                std::lock_guard<std::mutex> hlock(healthMtx);
                                for (const auto& rh : healthReports) {
                                    if (rh.totalNodesSeen >= minNodes) return true;
                                }
                            }
                            Sleep(25);
                        }
                        return false;
                    };

                    auto rreq = [&reattachTapPipe](uint32_t version, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize,
                                      RoundlyIpcHeader& outHdr, std::vector<uint8_t>& outPayload) -> bool {
                        HANDLE hp = INVALID_HANDLE_VALUE;
                        for (int i = 0; i < 40; ++i) {
                            hp = CreateFileW(reattachTapPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                            if (hp != INVALID_HANDLE_VALUE) break;
                            Sleep(50);
                        }
                        if (hp == INVALID_HANDLE_VALUE) return false;
                        RoundlyIpcHeader req{ kIpcMagic, version, static_cast<uint32_t>(type), payloadSize };
                        bool ok = ipc_write_exact(hp, &req, sizeof(req)) &&
                                  (payloadSize == 0 || ipc_write_exact(hp, payload, payloadSize)) &&
                                  ipc_recv_message(hp, outHdr, outPayload);
                        CloseHandle(hp);
                        return ok;
                    };

                    {
                        std::lock_guard<std::mutex> hlock(healthMtx);
                        healthReports.clear();
                    }
                    CHECK(rsite->SetSite(rdiag.get()) == S_OK);
                    CHECK(wait_nodes(5));
                    CHECK(mockVts->adviseCalls.load() == 1);
                    CHECK(mockVts->snapshotEvents.load() == 5);

                    HANDLE pendingSurf = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                    CHECK(pendingSurf != nullptr);
                    bool transferAccepted = false;
                    if (pendingSurf) {
                        RoundlySurfaceTransferPayload surf{};
                        surf.surfaceHandleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pendingSurf));
                        surf.widthPx = 1920;
                        surf.heightPx = 48;
                        surf.monitorIndex = 777;
                        surf.reserved = GetCurrentProcessId();
                        RoundlyIpcHeader rh{};
                        std::vector<uint8_t> rp;
                        CHECK(rreq(kProtocolVersion, RoundlyIpcMsgType::TransferSurfaceHandle, &surf, sizeof(surf), rh, rp));
                        transferAccepted = (rh.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                        CHECK(transferAccepted);
                        if (!transferAccepted) CloseHandle(pendingSurf);
                    }

                    {
                        RoundlyIpcHeader rh{};
                        std::vector<uint8_t> rp;
                        CHECK(rreq(999u, RoundlyIpcMsgType::Detach, nullptr, 0, rh, rp));
                        CHECK(rh.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                    }
                    if (transferAccepted) {
                        DWORD flags = 0;
                        CHECK(!GetHandleInformation(pendingSurf, &flags));
                    }

                    bool rPipeClosed = false;
                    for (int w = 0; w < 40; ++w) {
                        if (!WaitNamedPipeW(reattachTapPipe.c_str(), 50) && GetLastError() == ERROR_FILE_NOT_FOUND) {
                            rPipeClosed = true;
                            break;
                        }
                        Sleep(25);
                    }
                    CHECK(rPipeClosed);
                    CHECK(mockVts->unadviseCalls.load() >= 1);

                    {
                        ParentChildRelation rel{ 0, 3999, 0u };
                        VisualElement ve{};
                        ve.Handle = 3999;
                        ve.Type = SysAllocString(L"Taskbar.TaskbarFrame");
                        ve.Name = SysAllocString(L"TaskbarFrame");
                        if (rcb2) CHECK(rcb2->OnVisualTreeChange(rel, ve, Add) == S_OK);
                        SysFreeString(ve.Type);
                        SysFreeString(ve.Name);
                    }

                    {
                        std::lock_guard<std::mutex> hlock(healthMtx);
                        healthReports.clear();
                    }
                    CHECK(rsite->SetSite(rdiag.get()) == S_OK);
                    CHECK(wait_nodes(5));
                    CHECK(mockVts->adviseCalls.load() == 2);
                    CHECK(mockVts->snapshotEvents.load() == 10);
                    CHECK(rsite->SetSite(nullptr) == S_OK);
                }
            }

            // FIX-LIVE-2: Hello from a restarted same-user roundlyd.exe rebinds m_daemonPid,
            // while a foreign process Hello must not. SetConfig/TransferSurface follow the rebind.
            {
                const std::wstring helloTapPipe =
                    L"\\\\.\\pipe\\RoundlyTapHelloRebind_" + std::to_wstring(GetCurrentProcessId());
                winrt::com_ptr<IClassFactory> hfactory;
                CHECK(SUCCEEDED(pGetClassObject(CLSID_RoundlyTap, IID_IClassFactory, reinterpret_cast<void**>(hfactory.put()))));
                winrt::com_ptr<IObjectWithSite> hsite;
                CHECK(hfactory && SUCCEEDED(hfactory->CreateInstance(nullptr, __uuidof(IObjectWithSite), reinterpret_cast<void**>(hsite.put()))));
                if (hsite) {
                    winrt::com_ptr<IXamlDiagnostics> hdiag;
                    hdiag.attach(new MockXamlDiagnostics(
                        mockDaemonPipe + L"|pid=" + std::to_wstring(GetCurrentProcessId()) +
                        L"|tappipe=" + helloTapPipe));
                    CHECK(hsite->SetSite(hdiag.get()) == S_OK);

                    auto hreq = [&helloTapPipe](RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize,
                                      RoundlyIpcHeader& outHdr, std::vector<uint8_t>& outPayload) -> bool {
                        return tap_ipc_test_exchange(helloTapPipe, type, payload, payloadSize, outHdr, outPayload);
                    };

                    // Baseline: current process PID (from init string) is authorized for SetConfig.
                    RoundlyConfigSnapshot cfg = make_default_config();
                    cfg.enabled = 1u;
                    cfg.revision = 10u;
                    RoundlyIpcHeader bh{};
                    std::vector<uint8_t> bp;
                    CHECK(hreq(RoundlyIpcMsgType::SetConfig, &cfg, sizeof(cfg), bh, bp));
                    CHECK(bh.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

                    // Prepare helper processes: same helper binary copied as roundlyd.exe and foreign.exe.
                    wchar_t selfPath[MAX_PATH]{};
                    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
                    wchar_t tmpPath[MAX_PATH]{};
                    GetTempPathW(MAX_PATH, tmpPath);
                    const std::wstring helperDir = std::wstring(tmpPath) +
                        L"roundly_tap_hello_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                        std::to_wstring(GetTickCount64());
                    std::filesystem::create_directories(helperDir);
                    const std::wstring daemonHelperExe = helperDir + L"\\roundlyd.exe";
                    const std::wstring foreignHelperExe = helperDir + L"\\foreign.exe";
                    CHECK(CopyFileW(selfPath, daemonHelperExe.c_str(), FALSE) != FALSE);
                    CHECK(CopyFileW(selfPath, foreignHelperExe.c_str(), FALSE) != FALSE);

                    TapIpcChildProcess daemonHelper;
                    TapIpcChildProcess foreignHelper;
                    const bool daemonStarted = daemonHelper.start(daemonHelperExe, helloTapPipe, GetCurrentProcessId());
                    CHECK(daemonStarted);
                    if (daemonStarted) {
                        std::string reply;
                        CHECK(daemonHelper.command("hello", reply));
                        CHECK(reply == "hello 1 11");
                        // New daemon PID is now authorized: SetConfig and TransferSurface are accepted.
                        CHECK(daemonHelper.command("setconfig 11 1", reply));
                        CHECK(reply == "setconfig 1 100");
                        CHECK(daemonHelper.command("transfer 0", reply));
                        CHECK(reply == "transfer 1 100");
                        CHECK(daemonHelper.command("cancel 0", reply));
                        CHECK(reply == "cancel 1 100");

                        // Old daemon PID (test process) must no longer be authorized.
                        RoundlyConfigSnapshot staleCfg = cfg;
                        staleCfg.revision = 12u;
                        bh = {};
                        bp.clear();
                        CHECK(hreq(RoundlyIpcMsgType::SetConfig, &staleCfg, sizeof(staleCfg), bh, bp));
                        CHECK(bh.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                        // Foreign same-user process Hello must NOT rebind the daemon PID.
                        const bool foreignStarted = foreignHelper.start(foreignHelperExe, helloTapPipe, GetCurrentProcessId());
                        CHECK(foreignStarted);
                        if (foreignStarted) {
                            CHECK(foreignHelper.command("hello", reply));
                            CHECK(reply == "hello 1 11");
                            CHECK(foreignHelper.command("setconfig 13 1", reply));
                            CHECK(reply == "setconfig 1 101");
                            CHECK(foreignHelper.command("transfer 1", reply));
                            CHECK(reply == "transfer 1 101");
                            // Authorized daemon helper remains authorized after foreign Hello.
                            CHECK(daemonHelper.command("setconfig 14 1", reply));
                            CHECK(reply == "setconfig 1 100");
                            foreignHelper.stop();
                        }
                        daemonHelper.stop();
                    }
                    CHECK(hsite->SetSite(nullptr) == S_OK);
                    std::error_code ec;
                    std::filesystem::remove_all(helperDir, ec);
                }
            }

            stopMock.store(true, std::memory_order_release);
            if (mockStopEvt) SetEvent(mockStopEvt);
            if (mockServer.joinable()) mockServer.join();
            if (mockReady) CloseHandle(mockReady);
            if (mockStopEvt) CloseHandle(mockStopEvt);

            // SetSite(nullptr) must return S_OK quickly without blocking
            ULONGLONG t0 = GetTickCount64();
            CHECK(site->SetSite(nullptr) == S_OK);
            ULONGLONG dt = GetTickCount64() - t0;
            CHECK(dt < 500);
        }

        // FIX-2 I04: unknown daemon pid (0) must be rejected for privileged TAP operations.
        {
            winrt::com_ptr<IClassFactory> factory2;
            CHECK(SUCCEEDED(pGetClassObject(CLSID_RoundlyTap, IID_IClassFactory, reinterpret_cast<void**>(factory2.put()))));
            if (factory2) {
                winrt::com_ptr<IObjectWithSite> site2;
                CHECK(SUCCEEDED(factory2->CreateInstance(nullptr, __uuidof(IObjectWithSite), reinterpret_cast<void**>(site2.put()))));
                if (site2) {
                    const std::wstring unknownTapPipe =
                        L"\\\\.\\pipe\\RoundlyTapUnknownIpc_" + std::to_wstring(GetCurrentProcessId());
                    winrt::com_ptr<IXamlDiagnostics> mockDiag2;
                    mockDiag2.attach(new MockXamlDiagnostics(
                        L"\\\\.\\pipe\\RoundlyTapUnknownDaemon_" + std::to_wstring(GetCurrentProcessId()) +
                        L"|pid=0|tappipe=" + unknownTapPipe));
                    CHECK(site2->SetSite(mockDiag2.get()) == S_OK);

                    auto unknown_req = [&unknownTapPipe](RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize,
                                              RoundlyIpcHeader& outHdr, std::vector<uint8_t>& outPayload) -> bool {
                        HANDLE hp = INVALID_HANDLE_VALUE;
                        for (int i = 0; i < 40; ++i) {
                            hp = CreateFileW(unknownTapPipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                            if (hp != INVALID_HANDLE_VALUE) break;
                            Sleep(50);
                        }
                        if (hp == INVALID_HANDLE_VALUE) return false;
                        RoundlyIpcHeader req{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
                        bool ok = ipc_write_exact(hp, &req, sizeof(req)) &&
                                  (payloadSize == 0 || ipc_write_exact(hp, payload, payloadSize)) &&
                                  ipc_recv_message(hp, outHdr, outPayload);
                        CloseHandle(hp);
                        return ok;
                    };

                    RoundlyIpcHeader respH{};
                    std::vector<uint8_t> respP;
                    RoundlyConfigSnapshot cfg = make_default_config();
                    CHECK(unknown_req(RoundlyIpcMsgType::SetConfig, &cfg, sizeof(cfg), respH, respP));
                    CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                    HANDLE hSurf = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                    CHECK(hSurf != nullptr);
                    if (hSurf) {
                        RoundlySurfaceTransferPayload surf{};
                        surf.surfaceHandleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hSurf));
                        surf.widthPx = 1920;
                        surf.heightPx = 48;
                        surf.monitorIndex = 0;
                        surf.reserved = GetCurrentProcessId();
                        CHECK(unknown_req(RoundlyIpcMsgType::TransferSurfaceHandle, &surf, sizeof(surf), respH, respP));
                        CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
                        CloseHandle(hSurf);
                    }

                    CHECK(unknown_req(RoundlyIpcMsgType::Detach, nullptr, 0, respH, respP));
                    CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                    ULONGLONG t1 = GetTickCount64();
                    CHECK(site2->SetSite(nullptr) == S_OK);
                    CHECK(GetTickCount64() - t1 < 500);
                }
            }
        }

        // FIX-3 T01: last Release from a worker without SetSite(nullptr) must destroy exactly once.
        {
            winrt::com_ptr<IClassFactory> factory3;
            winrt::com_ptr<IObjectWithSite> site3;
            CHECK(SUCCEEDED(pGetClassObject(CLSID_RoundlyTap, IID_IClassFactory, reinterpret_cast<void**>(factory3.put()))));
            CHECK(factory3 && SUCCEEDED(factory3->CreateInstance(nullptr, __uuidof(IObjectWithSite), reinterpret_cast<void**>(site3.put()))));
            if (site3) {
                winrt::com_ptr<IXamlDiagnostics> diag3;
                diag3.attach(new MockXamlDiagnostics(L"\\\\.\\pipe\\RoundlyTapFinalReleaseDaemon_" + std::to_wstring(GetCurrentProcessId()) +
                    L"|pid=" + std::to_wstring(GetCurrentProcessId()) +
                    L"|tappipe=\\\\.\\pipe\\RoundlyTapFinalRelease_" + std::to_wstring(GetCurrentProcessId())));
                CHECK(site3->SetSite(diag3.get()) == S_OK);
                std::thread finalRelease([&]() { site3.detach()->Release(); });
                finalRelease.join();
            }
        }

        // After releasing all COM references, DllCanUnloadNow must return S_OK
        CHECK(pCanUnloadNow() == S_OK);
    }

    FreeLibrary(mod);
}

void test_m3_multimonitor_root_isolation() {
    std::printf("--- M3 Multi-Monitor Root Isolation ---\n");

    XamlTreeIndex tree;
    // Root 1: Primary monitor TaskbarFrame
    tree.upsert({ 100, 0, L"Taskbar.TaskbarFrame", L"", L"", L"", true });
    tree.upsert({ 201, 100, L"Taskbar.TaskbarBackground", L"BackgroundControl", L"", L"", true });
    tree.upsert({ 202, 100, L"Microsoft.UI.Xaml.Controls.ItemsRepeater", L"TaskbarFrameRepeater", L"", L"", true });
    tree.upsert({ 203, 100, L"SystemTray.SystemTrayFrame", L"", L"", L"", true });

    // Root 2: Secondary monitor TaskbarFrame
    tree.upsert({ 500, 0, L"Taskbar.TaskbarFrame", L"", L"", L"", true });
    tree.upsert({ 601, 500, L"Taskbar.TaskbarBackground", L"BackgroundControl", L"", L"", true });
    tree.upsert({ 602, 500, L"Microsoft.UI.Xaml.Controls.ItemsRepeater", L"TaskbarFrameRepeater", L"", L"", true });
    tree.upsert({ 603, 500, L"SystemTray.SystemTrayFrame", L"", L"", L"", true });

    // Root 3: Tray Overflow root
    tree.upsert({ 900, 0, L"SystemTray.NotificationAreaOverflow", L"", L"", L"", true });
    tree.upsert({ 901, 900, L"Windows.UI.Xaml.Controls.Border", L"", L"", L"", true });

    CHECK(tree.root_handle(100) == 100);
    CHECK(tree.root_handle(202) == 100);
    CHECK(tree.root_handle(602) == 500);
    CHECK(tree.root_handle(901) == 900);

    const RoundlySelectorProfile profile = SelectorEngine::make_builtin_default_profile();
    std::unordered_map<uint64_t, TaskbarNodeRole> handleRoles;
    for (const auto& [h, node] : tree.nodes()) {
        const TaskbarNodeRole role = SelectorEngine::classify_node_with_profile(node, tree, profile);
        if (role != TaskbarNodeRole::Unknown) {
            handleRoles[h] = role;
        }
    }

    const SelectorEngine::RootRoleMap grouped = SelectorEngine::group_roles_by_root(tree, handleRoles);
    CHECK(grouped.count(100) == 1);
    CHECK(grouped.count(500) == 1);
    CHECK(grouped.count(900) == 1);

    const auto& r1 = grouped.at(100);
    CHECK(r1.at(TaskbarNodeRole::TaskbarFrame).count(100) == 1);
    CHECK(r1.at(TaskbarNodeRole::BackgroundControl).count(201) == 1);
    CHECK(r1.at(TaskbarNodeRole::BackgroundControl).count(601) == 0);
    CHECK(r1.at(TaskbarNodeRole::ItemsRepeater).count(202) == 1);
    CHECK(r1.at(TaskbarNodeRole::SystemTrayFrame).count(203) == 1);

    const auto& r2 = grouped.at(500);
    CHECK(r2.at(TaskbarNodeRole::TaskbarFrame).count(500) == 1);
    CHECK(r2.at(TaskbarNodeRole::BackgroundControl).count(601) == 1);
    CHECK(r2.at(TaskbarNodeRole::BackgroundControl).count(201) == 0);
    CHECK(r2.at(TaskbarNodeRole::ItemsRepeater).count(602) == 1);
    CHECK(r2.at(TaskbarNodeRole::SystemTrayFrame).count(603) == 1);

    const auto& r3 = grouped.at(900);
    CHECK(r3.at(TaskbarNodeRole::OverflowRoot).count(900) == 1);
    CHECK(r3.count(TaskbarNodeRole::BackgroundControl) == 0);

    const uint32_t mkPrimary = compute_monitor_rect_key(RECT{ 0, 0, 1920, 1080 });
    const uint32_t mkSecondary = compute_monitor_rect_key(RECT{ -1920, 0, 0, 1080 });
    CHECK(mkPrimary >= 64u);
    CHECK(mkSecondary >= 64u);
    CHECK(mkPrimary != mkSecondary);
}

void test_m4_persistent_composition_tree() {
    std::printf("--- M4 Persistent Composition Tree & Auto-Anim Policy ---\n");

    // 1. Reduce Motion & Battery Saver policy truth table
    CHECK(should_enable_implicit_animations(true, false) == true);
    CHECK(should_enable_implicit_animations(false, false) == false);
    CHECK(should_enable_implicit_animations(true, true) == false);
    CHECK(should_enable_implicit_animations(false, true) == false);

    // 2. Squircle clip deduplication epsilon helper
    const std::vector<SquircleRect> clipsA = {
        { 12.0f, 6.0f, 52.0f, 36.0f, 14.0f, 4.2f },
        { 120.0f, 6.0f, 200.0f, 36.0f, 14.0f, 4.2f }
    };
    const std::vector<SquircleRect> clipsSame = {
        { 12.01f, 6.0f, 52.0f, 36.0f, 14.0f, 4.2f },
        { 120.0f, 6.0f, 200.0f, 36.0f, 14.0f, 4.2f }
    };
    const std::vector<SquircleRect> clipsChanged = {
        { 16.0f, 6.0f, 56.0f, 36.0f, 14.0f, 4.2f },
        { 120.0f, 6.0f, 200.0f, 36.0f, 14.0f, 4.2f }
    };
    CHECK(squircle_rects_approx_equal(clipsA, clipsSame));
    CHECK(!squircle_rects_approx_equal(clipsA, clipsChanged));

    // Ensure DispatcherQueue exists on current thread
    winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
    if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
        DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
        HRESULT hrDqc = CreateDispatcherQueueController(
            dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
        CHECK(SUCCEEDED(hrDqc) && dqc != nullptr);
    }

    winrt::Windows::UI::Composition::Compositor compositor;
    PersistentGlassVisualTree tree;
    CHECK(tree.ensure_initialized(compositor));
    CHECK(tree.creation_count() == 1);

    void* const rootAbi = winrt::get_abi(tree.root_visual());
    void* const extAbi = winrt::get_abi(tree.external_visual());
    void* const backdropAbi = winrt::get_abi(tree.backdrop_visual());
    void* const tintAbi = winrt::get_abi(tree.tint_visual());
    void* const highlightAbi = winrt::get_abi(tree.highlight_visual());
    CHECK(rootAbi != nullptr && extAbi != nullptr && backdropAbi != nullptr && tintAbi != nullptr && highlightAbi != nullptr);

    // 3. 50 updates across dimensions, colors, clip geometries, and animation states must NOT recreate visuals (fixes D4)
    for (int i = 0; i < 50; ++i) {
        CHECK(tree.ensure_initialized(compositor));
        VisualUpdateParams vp{};
        vp.widthDips = 800.0f + static_cast<float>(i * 8);
        vp.heightDips = 48.0f + static_cast<float>((i % 3) * 4);
        vp.useExternalSurface = false;
        vp.materialKind = (i % 5 == 0) ? MaterialKind::Solid : MaterialKind::LiquidGlassIos26;
        vp.tintColor = winrt::Windows::UI::Color{
            static_cast<uint8_t>(120 + (i % 60)),
            static_cast<uint8_t>(40 + i),
            120,
            220
        };
        vp.tintOpacity = 0.35f;
        vp.specularIntensity = 0.75f;
        vp.clipEnabled = (i % 7 != 0);
        vp.clipRects = (i % 2 == 0) ? clipsA : clipsChanged;
        vp.animationsEnabled = (i % 2 == 0);
        vp.hoverEligible = (vp.materialKind != MaterialKind::Solid);
        tree.update(vp);

        CHECK(tree.creation_count() == 1);
        CHECK(winrt::get_abi(tree.root_visual()) == rootAbi);
        CHECK(winrt::get_abi(tree.external_visual()) == extAbi);
        CHECK(winrt::get_abi(tree.backdrop_visual()) == backdropAbi);
        CHECK(winrt::get_abi(tree.tint_visual()) == tintAbi);
        CHECK(winrt::get_abi(tree.highlight_visual()) == highlightAbi);
    }

    // 4. Identical clip rects must NOT rebuild PathGeometry
    VisualUpdateParams dedupVp{};
    dedupVp.widthDips = 1200.0f;
    dedupVp.heightDips = 48.0f;
    dedupVp.materialKind = MaterialKind::LiquidGlassIos26;
    dedupVp.tintColor = winrt::Windows::UI::Color{ 90, 200, 220, 255 };
    dedupVp.tintOpacity = 0.35f;
    dedupVp.specularIntensity = 0.8f;
    dedupVp.clipEnabled = true;
    dedupVp.clipRects = clipsA;
    dedupVp.animationsEnabled = true;
    dedupVp.hoverEligible = true;
    tree.update(dedupVp);
    CHECK(tree.body_shape_count() == 5u);
    const uint32_t clipsBefore = tree.clip_update_count();
    dedupVp.clipRects = clipsSame;
    tree.update(dedupVp);
    CHECK(tree.clip_update_count() == clipsBefore);

    // 5. ImplicitAnimationCollection toggling
    CHECK(tree.animations_enabled());
    CHECK(tree.root_visual().ImplicitAnimations() != nullptr);
    dedupVp.animationsEnabled = false;
    tree.update(dedupVp);
    CHECK(!tree.animations_enabled());
    CHECK(tree.root_visual().ImplicitAnimations() == nullptr);

    // 6. Compositor-side hover specular ExpressionAnimation
    auto ptrProps = compositor.CreatePropertySet();
    ptrProps.InsertVector3(L"Position", winrt::Windows::Foundation::Numerics::float3{ 160.0f, 24.0f, 0.0f });
    tree.set_hover_active(true, ptrProps, 0.8f, true);
    CHECK(tree.is_hovered());
    CHECK(tree.highlight_visual().IsVisible());
    CHECK(tree.highlight_visual().Opacity() > 0.0f);

    tree.set_hover_active(false, ptrProps, 0.0f, false);
    CHECK(!tree.is_hovered());
    CHECK(tree.highlight_visual().Opacity() == 0.0f);
    CHECK(!tree.highlight_visual().IsVisible());

    // FIX-6 T19: Reduced Motion must not start the hover expression.
    tree.set_hover_active(true, ptrProps, 0.8f, false);
    CHECK(!tree.is_hovered());
    CHECK(tree.highlight_visual().Opacity() == 0.0f);
    CHECK(!tree.highlight_visual().IsVisible());

    tree.set_hover_active(true, ptrProps, 0.8f, true);
    CHECK(tree.is_hovered());
    tree.reset();
    CHECK(!tree.is_hovered());
    CHECK(tree.root_visual() == nullptr);
}

void test_geometry_invariants() {
    std::printf("--- test_geometry_invariants (G1-G10, R1-R5, S1, C1) ---\n");

    // G1-G3: Synthetic 200% DPI 96x1800 left taskbar reproducing live Build 26300.10075 [TAPDUMP]
    {
        LayoutCalcInput in{};
        in.monitorIndex = 0;
        in.edge = TaskbarEdge::Left;
        in.dpi = 192;
        in.widthPx = 96;
        in.heightPx = 1800;
        in.shadowExpandPx = 4.0f;
        in.layout = make_default_layout(LayoutMode::Islands);
        in.layout.clickThroughBetweenIslands = 1;
        in.layout.fittsEdgeExtend = 0;

        MeasuredElement startBtn{};
        startBtn.kind = TaskbarElementKind::StartButton;
        startBtn.x = 0.0f; startBtn.y = 0.0f; startBtn.w = 96.0f; startBtn.h = 110.0f;
        startBtn.chrome = { 8.0f, 24.0f, 80.0f, 82.0f };
        startBtn.content = { 24.0f, 41.0f, 48.0f, 48.0f };
        startBtn.handle = 101;
        in.elements.push_back(startBtn);

        // Recycled virtualized button off-screen at -20096 must be filtered
        MeasuredElement recycled{};
        recycled.kind = TaskbarElementKind::AppButton;
        recycled.x = -20096.0f; recycled.y = -20088.0f; recycled.w = 96.0f; recycled.h = 88.0f;
        recycled.visible = true;
        recycled.handle = 102;
        in.elements.push_back(recycled);

        for (int i = 0; i < 2; ++i) {
            MeasuredElement app{};
            app.kind = TaskbarElementKind::AppButton;
            app.x = 0.0f;
            app.y = 740.0f + i * 90.0f;
            app.w = 96.0f;
            app.h = 84.0f;
            app.chrome = { 8.0f, app.y + 4.0f, 80.0f, 76.0f };
            app.content = { 24.0f, app.y + 18.0f, 48.0f, 48.0f };
            app.handle = static_cast<uint64_t>(103 + i);
            in.elements.push_back(app);
        }

        MeasuredElement lang{};
        lang.kind = TaskbarElementKind::InputIndicator;
        lang.x = 0.0f; lang.y = 1472.0f; lang.w = 96.0f; lang.h = 56.0f;
        lang.chrome = { 8.0f, 1472.0f, 80.0f, 56.0f };
        lang.content = { 26.0f, 1484.0f, 44.0f, 32.0f };
        lang.isText = true;
        lang.handle = 105;
        in.elements.push_back(lang);

        MeasuredElement clock{};
        clock.kind = TaskbarElementKind::Clock;
        clock.x = 0.0f; clock.y = 1528.0f; clock.w = 96.0f; clock.h = 92.0f;
        clock.chrome = { 8.0f, 1532.0f, 80.0f, 84.0f };
        clock.content = { 16.0f, 1546.0f, 64.0f, 56.0f };
        clock.isText = true;
        clock.handle = 106;
        in.elements.push_back(clock);

        MeasuredElement showDesk{};
        showDesk.kind = TaskbarElementKind::ShowDesktop;
        showDesk.x = 0.0f; showDesk.y = 1790.0f; showDesk.w = 96.0f; showDesk.h = 10.0f;
        showDesk.handle = 107;
        in.elements.push_back(showDesk);

        const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
        CHECK(frame.shapeCount == 3);

        // G1: Start island vertical symmetry around its 48x48 icon content [41..89]
        const RoundlyShapeRect& startShape = frame.shapes[0];
        const float topPad = startBtn.content.y - startShape.y;
        const float botPad = (startShape.y + startShape.h) - (startBtn.content.y + startBtn.content.h);
        CHECK(topPad >= 4.0f && botPad >= 4.0f);
        CHECK(std::fabs(topPad - botPad) <= 2.0f);
        CHECK(startShape.x <= startBtn.content.x && startShape.x + startShape.w >= startBtn.content.x + startBtn.content.w);

        // G2 & G3: Unified System island encloses BOTH InputIndicator ("RUS") and Clock text boxes cleanly
        const RoundlyShapeRect& systemShape = frame.shapes[2];
        CHECK(systemShape.x <= lang.content.x && systemShape.x + systemShape.w >= lang.content.x + lang.content.w);
        CHECK(systemShape.y <= lang.content.y && systemShape.y + systemShape.h >= lang.content.y + lang.content.h);
        CHECK(systemShape.x <= clock.content.x && systemShape.x + systemShape.w >= clock.content.x + clock.content.w);
        CHECK(systemShape.y <= clock.content.y && systemShape.y + systemShape.h >= clock.content.y + clock.content.h);
        CHECK(frame.shapes[1].y + frame.shapes[1].h < systemShape.y);

        for (uint32_t i = 0; i < frame.shapeCount; ++i) {
            const auto& s = frame.shapes[i];
            CHECK(std::floor(s.x) == s.x && std::floor(s.y) == s.y);
            CHECK(std::floor(s.w) == s.w && std::floor(s.h) == s.h);
        }

        // G7-G10: Rectangular-only HRGN (no jagged multi-band curve rects), bleed superset, gap click-through, autoHide
        const RgnResult rgn = RgnCalculator::compute_window_rgn(in, frame);
        CHECK(rgn.useCustomRgn && rgn.hrgn != nullptr);
        DWORD sz = GetRegionData(rgn.hrgn, 0, nullptr);
        CHECK(sz >= sizeof(RGNDATAHEADER));
        std::vector<uint8_t> buf(sz);
        CHECK(GetRegionData(rgn.hrgn, sz, reinterpret_cast<RGNDATA*>(buf.data())) == sz);
        const auto* hdr = reinterpret_cast<const RGNDATAHEADER*>(buf.data());
        CHECK(hdr->nCount >= 3 && hdr->nCount <= 8);

        for (uint32_t i = 0; i < frame.shapeCount; ++i) {
            const auto& s = frame.shapes[i];
            CHECK(PtInRegion(rgn.hrgn, static_cast<int>(s.x) + 1, static_cast<int>(s.y) + 1));
            CHECK(PtInRegion(rgn.hrgn, static_cast<int>(s.x + s.w) - 1, static_cast<int>(s.y + s.h) - 1));
        }
        // Gap between Start and Apps is click-through
        CHECK(!RgnCalculator::hit_test(rgn, 48, 400, in.widthPx, in.heightPx));

        LayoutCalcInput fittsIn = in;
        fittsIn.layout.fittsEdgeExtend = 1;
        const RgnResult fittsRgn = RgnCalculator::compute_window_rgn(fittsIn, frame);
        CHECK(fittsRgn.useCustomRgn && RgnCalculator::hit_test(fittsRgn, 0, static_cast<int>(startShape.y + 10), in.widthPx, in.heightPx));

        LayoutCalcInput hideIn = in;
        hideIn.autoHideActive = true;
        const RgnResult hideRgn = RgnCalculator::compute_window_rgn(hideIn, frame);
        CHECK(!hideRgn.useCustomRgn && hideRgn.hrgn == nullptr);
    }

    // G4-G6: IndividualElements non-overlap, ContentFit capsule for text, and all 4 edges valid
    {
        LayoutCalcInput indIn{};
        indIn.edge = TaskbarEdge::Left;
        indIn.dpi = 192;
        indIn.widthPx = 96;
        indIn.heightPx = 1800;
        indIn.layout = make_material_config(MaterialId::LiquidGlass, LayoutMode::IndividualElements).baseLayout;

        MeasuredElement s{};
        s.kind = TaskbarElementKind::StartButton;
        s.x = 0; s.y = 0; s.w = 96; s.h = 110;
        s.content = { 24, 41, 48, 48 };
        indIn.elements.push_back(s);

        MeasuredElement app{};
        app.kind = TaskbarElementKind::AppButton;
        app.x = 0; app.y = 700; app.w = 96; app.h = 84;
        app.content = { 24, 718, 48, 48 };
        indIn.elements.push_back(app);

        MeasuredElement txt{};
        txt.kind = TaskbarElementKind::InputIndicator;
        txt.x = 0; txt.y = 1472; txt.w = 96; txt.h = 56;
        txt.content = { 26, 1484, 44, 32 };
        txt.isText = true;
        indIn.elements.push_back(txt);

        MeasuredElement clk{};
        clk.kind = TaskbarElementKind::Clock;
        clk.x = 0; clk.y = 1528; clk.w = 96; clk.h = 92;
        clk.content = { 16, 1546, 64, 56 };
        clk.isText = true;
        indIn.elements.push_back(clk);

        const RoundlyLayoutFrame indFrame = RgnCalculator::compute_layout_frame(indIn);
        CHECK(indFrame.shapeCount == 3); // Start circle, App circle, unified System capsule
        CHECK(indFrame.shapes[0].w == indFrame.shapes[0].h && indFrame.shapes[0].cornerRadius == indFrame.shapes[0].w * 0.5f);
        CHECK(indFrame.shapes[1].w == indFrame.shapes[1].h && indFrame.shapes[1].cornerRadius == indFrame.shapes[1].w * 0.5f);
        CHECK(indFrame.shapes[2].cornerRadius > 0.0f && indFrame.shapes[2].squircleExp == 2.0f);
        for (uint32_t i = 0; i < indFrame.shapeCount; ++i) {
            for (uint32_t j = i + 1; j < indFrame.shapeCount; ++j) {
                const auto& a = indFrame.shapes[i];
                const auto& b = indFrame.shapes[j];
                const bool overlap = !(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
                CHECK(!overlap);
            }
        }

        const TaskbarEdge edges[4] = { TaskbarEdge::Bottom, TaskbarEdge::Top, TaskbarEdge::Left, TaskbarEdge::Right };
        for (TaskbarEdge e : edges) {
            LayoutCalcInput ei{};
            ei.edge = e;
            ei.dpi = 96;
            ei.widthPx = RgnCalculator::is_vertical_edge(e) ? 48u : 1200u;
            ei.heightPx = RgnCalculator::is_vertical_edge(e) ? 900u : 48u;
            ei.layout = make_default_layout(LayoutMode::Islands);
            MeasuredElement me{};
            me.kind = TaskbarElementKind::AppButton;
            me.x = RgnCalculator::is_vertical_edge(e) ? 0.0f : 560.0f;
            me.y = RgnCalculator::is_vertical_edge(e) ? 420.0f : 0.0f;
            me.w = 48.0f;
            me.h = 48.0f;
            ei.elements.push_back(me);
            const auto ef = RgnCalculator::compute_layout_frame(ei);
            CHECK(ef.shapeCount == 1);
            CHECK(ef.shapes[0].x >= 0.0f && ef.shapes[0].y >= 0.0f);
        }
    }

    // R1-R5: PropertyRollbackJournal LIFO concentric chrome + RunningIndicator margin nudge
    {
        class MockProps final : public IPropertyRollbackBackend {
        public:
            std::unordered_map<uint64_t, std::unordered_map<std::wstring, PropertyValue>> vals;
            std::vector<std::wstring> ops;
            bool read_local_value(uint64_t h, const std::wstring& k, PropertyValue& out) noexcept override {
                auto it = vals[h].find(k);
                out = (it == vals[h].end()) ? PropertyValue::unset() : it->second;
                return true;
            }
            bool set_value(uint64_t h, const std::wstring& k, const PropertyValue& v) noexcept override {
                vals[h][k] = v;
                ops.push_back(L"set:" + k);
                return true;
            }
            bool clear_value(uint64_t h, const std::wstring& k) noexcept override {
                vals[h].erase(k);
                ops.push_back(L"clear:" + k);
                return true;
            }
            bool get_child_visual(uint64_t, std::any& out) noexcept override { out.reset(); return true; }
            bool set_child_visual(uint64_t, const std::any&) noexcept override { return true; }
        };

        MockProps mock;
        mock.vals[500][L"Margin"] = PropertyValue::from(std::wstring(L"1,1,1,1"));
        PropertyRollbackJournal j(&mock);
        CHECK(j.set_property(400, L"Width", PropertyValue::from(36.0)));
        CHECK(j.set_property(400, L"Height", PropertyValue::from(36.0)));
        CHECK(j.set_property(400, L"CornerRadius", PropertyValue::from(10.0)));
        CHECK(j.set_property(500, L"Margin", PropertyValue::from(std::wstring(L"3,1,3,1"))));
        CHECK(j.tracked_property_count() == 4);
        mock.ops.clear();
        const RollbackStats rs = j.rollback_all();
        CHECK(rs.clearedValues == 3 && rs.restoredValues == 1 && rs.failedOps == 0);
        CHECK(std::any_cast<std::wstring>(mock.vals[500][L"Margin"].payload) == L"1,1,1,1");
        CHECK(mock.ops.size() == 4 && mock.ops[0] == L"set:Margin");
    }

    // S1 & C1: sd_squircle_l2 continuity at corner junction + inverse D2D clip geometry
    {
        float nx = 0.0f, ny = 0.0f;
        const float d = roundly::sd_squircle_l2(16.0f, 32.0f, 32.0f, 32.0f, 16.0f, 4.2f, nx, ny);
        CHECK(std::fabs(d) <= 0.05f);
        CHECK(std::fabs(std::hypot(nx, ny) - 1.0f) <= 1e-4f);

        winrt::com_ptr<ID2D1Factory1> factory;
        CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, reinterpret_cast<void**>(factory.put()))));
        const std::vector<SquircleRect> shadowBoxes = { { 10.0f, 10.0f, 64.0f, 64.0f, 16.0f, 4.2f } };
        auto invSrc = make_inverse_squircle_geometry_source(100.0f, 100.0f, shadowBoxes, factory.get());
        auto invInterop = invSrc.try_as<ABI::Windows::Graphics::IGeometrySource2DInterop>();
        CHECK(invInterop != nullptr);
        winrt::com_ptr<ID2D1Geometry> invGeo;
        CHECK(SUCCEEDED(invInterop->TryGetGeometryUsingFactory(factory.get(), invGeo.put())) && invGeo != nullptr);
        BOOL insideCenter = TRUE, insideOuter = FALSE;
        CHECK(SUCCEEDED(invGeo->FillContainsPoint(D2D1::Point2F(42.0f, 42.0f), nullptr, &insideCenter)));
        CHECK(SUCCEEDED(invGeo->FillContainsPoint(D2D1::Point2F(2.0f, 2.0f), nullptr, &insideOuter)));
        CHECK(insideCenter == FALSE && insideOuter == TRUE);
    }
}

void test_f1_f12_live_tapdump_contract() {
    std::printf("--- test_f1_f12_live_tapdump_contract (F1-F12 across Schema v4 configs x DPI x edges) ---\n");

    std::vector<RoundlyConfigSnapshot> configs;
    configs.push_back(make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 0u));
    configs.push_back(make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 100u));
    configs.push_back(make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill));
    {
        RoundlyConfigSnapshot tightIslands = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
        tightIslands.baseLayout.capsuleCornerRadius = 7.0f;
        tightIslands.baseLayout.squircleExp = 4.5f;
        tightIslands.baseLayout.islandGap = 9.0f;
        configs.push_back(tightIslands);
    }
    configs.push_back(make_material_config(MaterialId::LiquidGlass, LayoutMode::IndividualElements));
    configs.push_back(make_material_config(MaterialId::Clear, LayoutMode::Docked));
    {
        RoundlyConfigSnapshot roundedPill = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill);
        roundedPill.baseLayout.capsuleCornerRadius = 9.0f;
        roundedPill.baseLayout.squircleExp = 3.2f;
        roundedPill.baseLayout.islandGap = 12.0f;
        configs.push_back(roundedPill);
    }

    const uint32_t dpis[] = { 96u, 144u, 192u };
    const TaskbarEdge edges[] = { TaskbarEdge::Left, TaskbarEdge::Top, TaskbarEdge::Right, TaskbarEdge::Bottom };

    for (const RoundlyConfigSnapshot& cfg : configs) {
        for (uint32_t dpi : dpis) {
            const float s = static_cast<float>(dpi) / 96.0f;
            for (TaskbarEdge edge : edges) {
                const bool vertical = RgnCalculator::is_vertical_edge(edge);
                const float mainLen = 1000.0f * s;
                const float crossLen = 48.0f * s;

                LayoutCalcInput in{};
                in.edge = edge;
                in.dpi = dpi;
                in.widthPx = static_cast<uint32_t>(std::lround(vertical ? crossLen : mainLen));
                in.heightPx = static_cast<uint32_t>(std::lround(vertical ? mainLen : crossLen));
                in.shadowExpandPx = kVisualBleedDips;
                in.layout = cfg.baseLayout;
                in.layout.clickThroughBetweenIslands = 1;
                in.layout.clickThroughBetweenIcons = (cfg.baseLayout.mode == static_cast<uint32_t>(LayoutMode::IndividualElements)) ? 1u : 0u;
                in.layout.fittsEdgeExtend = 0;

                auto make_item = [&](TaskbarElementKind kind, float mPos, float mSize, float iconOrTextW, float iconOrTextH, bool isText, uint64_t h) {
                    MeasuredElement el{};
                    el.kind = kind;
                    el.visible = true;
                    el.isText = isText;
                    el.handle = h;
                    el.x = vertical ? 0.0f : mPos;
                    el.y = vertical ? mPos : 0.0f;
                    el.w = vertical ? crossLen : mSize;
                    el.h = vertical ? mSize : crossLen;
                    el.chrome = {
                        el.x + 4.0f * s,
                        el.y + 4.0f * s,
                        std::max(8.0f, el.w - 8.0f * s),
                        std::max(8.0f, el.h - 8.0f * s)
                    };
                    el.content = {
                        el.x + (el.w - iconOrTextW) * 0.5f,
                        el.y + (el.h - iconOrTextH) * 0.5f,
                        iconOrTextW,
                        iconOrTextH
                    };
                    return el;
                };

                const float iconSz = 24.0f * s;
                in.elements.push_back(make_item(TaskbarElementKind::StartButton, 8.0f * s, 48.0f * s, iconSz, iconSz, false, 1));
                in.elements.push_back(make_item(TaskbarElementKind::AppButton, 90.0f * s, 44.0f * s, iconSz, iconSz, false, 2));
                in.elements.push_back(make_item(TaskbarElementKind::AppButton, 134.0f * s, 44.0f * s, iconSz, iconSz, false, 3));
                in.elements.push_back(make_item(TaskbarElementKind::AppButton, 178.0f * s, 44.0f * s, iconSz, iconSz, false, 4));
                in.elements.push_back(make_item(TaskbarElementKind::TrayArea, 760.0f * s, 28.0f * s, 14.0f * s, 14.0f * s, false, 5));
                in.elements.push_back(make_item(TaskbarElementKind::InputIndicator, 790.0f * s, 28.0f * s, vertical ? 22.0f * s : 24.0f * s, vertical ? 16.0f * s : 18.0f * s, true, 6));
                in.elements.push_back(make_item(TaskbarElementKind::TrayArea, 820.0f * s, 72.0f * s, 20.0f * s, 20.0f * s, false, 7));
                in.elements.push_back(make_item(TaskbarElementKind::Clock, 896.0f * s, 54.0f * s, vertical ? 32.0f * s : 44.0f * s, vertical ? 28.0f * s : 32.0f * s, true, 8));

                const ChromeFitPlan plan = RgnCalculator::compute_chrome_fit_plan(in);
                const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);

                // F9: Idempotency across repeated calls
                const RoundlyLayoutFrame frame2 = RgnCalculator::compute_layout_frame(in);
                CHECK(std::memcmp(&frame, &frame2, sizeof(RoundlyLayoutFrame)) == 0);

                // F6 & F7: Integer bounds & pairwise non-overlap
                for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                    const auto& a = frame.shapes[i];
                    CHECK(std::floor(a.x) == a.x && std::floor(a.y) == a.y);
                    CHECK(std::floor(a.w) == a.w && std::floor(a.h) == a.h);
                    CHECK(a.w > 0.0f && a.h > 0.0f);
                    for (uint32_t j = i + 1; j < frame.shapeCount; ++j) {
                        const auto& b = frame.shapes[j];
                        const bool overlap = !(a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y);
                        CHECK(!overlap);
                    }
                }

                // F1 & F5: Chrome & RunningIndicator geometry bounds inside shapes
                CHECK(plan.chromePx + 2 * plan.insetPx == plan.bandPx);
                CHECK(plan.sysChromePx + 2 * plan.sysInsetPx == plan.bandPx);
                CHECK(plan.chromePx >= plan.pipLenPx);
                CHECK(plan.pipFromChromePx >= 1);
                {
                    const float rOuter = static_cast<float>(plan.circlePx) * 0.5f;
                    const float rx = rOuter - static_cast<float>(plan.pipFromCirclePx);
                    const float ry = static_cast<float>(plan.pipLenPx) * 0.5f;
                    CHECK(std::hypot(rx, ry) <= rOuter + 0.5f);
                }

                const auto mode = static_cast<LayoutMode>(cfg.baseLayout.mode);
                if (mode == LayoutMode::Islands) {
                    // F2: 3 islands (Start, Apps, unified System) with >= min gap
                    CHECK(frame.shapeCount == 3);
                    const float g01 = vertical
                        ? (frame.shapes[1].y - (frame.shapes[0].y + frame.shapes[0].h))
                        : (frame.shapes[1].x - (frame.shapes[0].x + frame.shapes[0].w));
                    const float g12 = vertical
                        ? (frame.shapes[2].y - (frame.shapes[1].y + frame.shapes[1].h))
                        : (frame.shapes[2].x - (frame.shapes[1].x + frame.shapes[1].w));
                    CHECK(g01 >= kMinIslandGapDips * s - 0.5f);
                    CHECK(g12 >= kMinIslandGapDips * s - 0.5f);

                    // Content boxes for Start (0) & Clock (7) fit inside their islands
                    const auto& c0 = in.elements[0].content;
                    const auto& s0 = frame.shapes[0];
                    CHECK(c0.x >= s0.x && c0.x + c0.w <= s0.x + s0.w);
                    CHECK(c0.y >= s0.y && c0.y + c0.h <= s0.y + s0.h);

                    const auto& cClk = in.elements[7].content;
                    const auto& sSys = frame.shapes[2];
                    CHECK(cClk.x >= sSys.x && cClk.x + cClk.w <= sSys.x + sSys.w);
                    CHECK(cClk.y >= sSys.y && cClk.y + cClk.h <= sSys.y + sSys.h);
                } else if (mode == LayoutMode::ChromebookPill) {
                    // F3: Explicit capsuleCornerRadius (< half thickness) honors 9 DIP rounded-rect; 999 gets 50% stadium radius
                    CHECK(frame.shapeCount == 1);
                    if (cfg.baseLayout.capsuleCornerRadius < static_cast<float>(plan.pillRadiusPx) / s) {
                        const float expR = static_cast<float>(std::lround(cfg.baseLayout.capsuleCornerRadius * s));
                        CHECK(std::fabs(frame.shapes[0].cornerRadius - expR) <= 1.0f);
                        CHECK(frame.shapes[0].cornerRadius < static_cast<float>(plan.pillRadiusPx));
                    } else {
                        CHECK(std::fabs(frame.shapes[0].cornerRadius - static_cast<float>(plan.pillRadiusPx)) <= 1.0f);
                    }
                    CHECK(plan.insetPx >= static_cast<int>(std::lround(2.5f * s)));
                } else if (mode == LayoutMode::IndividualElements) {
                    // F4: Start + 3 App circles (diag fit!) + 1 unified System Capsule = 5 shapes
                    CHECK(frame.shapeCount == 5);
                    constexpr float kSqrt2 = 1.4142135623730951f;
                    CHECK(static_cast<float>(plan.circlePx) >= std::ceil(iconSz * kSqrt2 + 2.0f * kIconRingClearanceDips * s) - 0.5f);
                    for (uint32_t k = 0; k < 4; ++k) {
                        const auto& cs = frame.shapes[k];
                        CHECK(std::fabs(cs.w - cs.h) <= 0.5f);
                        CHECK(std::fabs(cs.cornerRadius - cs.w * 0.5f) <= 0.5f);
                        CHECK(cs.squircleExp == 2.0f);
                    }
                    CHECK(frame.shapes[4].groupId == 3 && frame.shapes[4].squircleExp == 2.0f);
                }

                // F8, F10-F12: HRGN invariants
                const RgnResult rgn = RgnCalculator::compute_window_rgn(in, frame);
                if (mode == LayoutMode::Docked && !in.compactDockActive) {
                    CHECK(!rgn.useCustomRgn && rgn.hrgn == nullptr);
                    continue;
                }
                CHECK(rgn.useCustomRgn && rgn.hrgn != nullptr);
                CHECK(rgn.rgnRects.size() == frame.shapeCount);

                if (mode != LayoutMode::ChromebookPill) {
                    const auto& sA = frame.shapes[0];
                    const auto& sB = frame.shapes[frame.shapeCount - 1];
                    const int gapMidX = static_cast<int>(vertical ? (sA.x + sA.w * 0.5f) : (sA.x + sA.w + (frame.shapes[1].x - (sA.x + sA.w)) * 0.5f));
                    const int gapMidY = static_cast<int>(vertical ? (sA.y + sA.h + (frame.shapes[1].y - (sA.y + sA.h)) * 0.5f) : (sA.y + sA.h * 0.5f));
                    CHECK(!RgnCalculator::hit_test(rgn, gapMidX, gapMidY, in.widthPx, in.heightPx));
                    const int sysCx = static_cast<int>(sB.x + sB.w * 0.5f);
                    const int sysCy = static_cast<int>(sB.y + sB.h * 0.5f);
                    CHECK(RgnCalculator::hit_test(rgn, sysCx, sysCy, in.widthPx, in.heightPx));
                }

                LayoutCalcInput fittsIn = in;
                fittsIn.layout.fittsEdgeExtend = 1;
                const RgnResult fittsRgn = RgnCalculator::compute_window_rgn(fittsIn, frame);
                int fx = static_cast<int>(frame.shapes[0].x + frame.shapes[0].w * 0.5f);
                int fy = static_cast<int>(frame.shapes[0].y + frame.shapes[0].h * 0.5f);
                if (edge == TaskbarEdge::Left) fx = 0;
                else if (edge == TaskbarEdge::Right) fx = static_cast<int>(in.widthPx) - 1;
                else if (edge == TaskbarEdge::Top) fy = 0;
                else fy = static_cast<int>(in.heightPx) - 1;
                CHECK(RgnCalculator::hit_test(fittsRgn, fx, fy, in.widthPx, in.heightPx));

                LayoutCalcInput hideIn = in;
                hideIn.autoHideActive = true;
                const RgnResult hideRgn = RgnCalculator::compute_window_rgn(hideIn, frame);
                CHECK(!hideRgn.useCustomRgn && hideRgn.hrgn == nullptr);
            }
        }
    }
}

void test_compact_dock_solver_and_controller() {
    std::printf("--- test_compact_dock_solver_and_controller (edges, DPI, RTL, hysteresis, dedup, rollback) ---\n");

    // 1. All 4 edges & DPIs 100/125/150/175/200%: centering error <= 1 px
    const TaskbarEdge edges[4] = { TaskbarEdge::Bottom, TaskbarEdge::Top, TaskbarEdge::Left, TaskbarEdge::Right };
    const uint32_t dpis[5] = { 96u, 120u, 144u, 168u, 192u };
    for (TaskbarEdge edge : edges) {
        (void)edge;
        for (uint32_t dpi : dpis) {
            const float s = static_cast<float>(dpi) / 96.0f;
            const float L = 1920.0f * s;
            CompactDockInput in{};
            in.windowMainPx = L;
            in.appsStartPx = 600.0f * s;
            in.appsEndPx = 1040.0f * s;
            in.hasApps = true;
            in.trayStartPx = 1720.0f * s;
            in.trayEndPx = 1912.0f * s;
            in.hasTray = true;
            in.gapPx = 8.0f * s;
            in.endMarginPx = 12.0f * s;
            in.dpiScale = s;

            const CompactDockSolution sol = CompactDockSolver::solve(in);
            CHECK(sol.active && !sol.inFallback);
            CHECK(std::fabs(sol.weight - 1.0f) <= 1e-4f);
            const float appsShifted0 = in.appsStartPx + static_cast<float>(sol.appliedAppsOffsetPx);
            const float trayShifted1 = in.trayEndPx + static_cast<float>(sol.appliedTrayOffsetPx);
            const float dockCenter = (appsShifted0 + trayShifted1) * 0.5f;
            CHECK(std::fabs(dockCenter - L * 0.5f) <= 1.0f);
        }
    }

    // 2. RTL mirror symmetry
    {
        CompactDockInput ltr{};
        ltr.windowMainPx = 1600.0f;
        ltr.appsStartPx = 500.0f;
        ltr.appsEndPx = 820.0f;
        ltr.hasApps = true;
        ltr.trayStartPx = 1420.0f;
        ltr.trayEndPx = 1588.0f;
        ltr.hasTray = true;
        ltr.gapPx = 8.0f;
        ltr.endMarginPx = 12.0f;
        ltr.dpiScale = 1.0f;

        CompactDockInput rtl = ltr;
        rtl.isRtl = true;
        rtl.appsStartPx = ltr.windowMainPx - ltr.appsEndPx;
        rtl.appsEndPx = ltr.windowMainPx - ltr.appsStartPx;
        rtl.trayStartPx = ltr.windowMainPx - ltr.trayEndPx;
        rtl.trayEndPx = ltr.windowMainPx - ltr.trayStartPx;

        const CompactDockSolution sLtr = CompactDockSolver::solve(ltr);
        const CompactDockSolution sRtl = CompactDockSolver::solve(rtl);
        CHECK(sLtr.active && sRtl.active);
        CHECK(std::abs(sLtr.appliedAppsOffsetPx + sRtl.appliedAppsOffsetPx) <= 1);
        CHECK(std::abs(sLtr.appliedTrayOffsetPx + sRtl.appliedTrayOffsetPx) <= 1);
    }

    // 3. Missing tray & edge extremes & free <= 0 -> 0 offset fallback
    {
        CompactDockInput noTray{};
        noTray.windowMainPx = 1200.0f;
        noTray.appsStartPx = 100.0f; // flush near left extreme
        noTray.appsEndPx = 420.0f;
        noTray.hasApps = true;
        noTray.hasTray = false;
        noTray.endMarginPx = 12.0f;
        noTray.dpiScale = 1.0f;
        const CompactDockSolution solNoTray = CompactDockSolver::solve(noTray);
        CHECK(solNoTray.active && solNoTray.appliedTrayOffsetPx == 0);
        const float center = (noTray.appsStartPx + noTray.appsEndPx) * 0.5f + static_cast<float>(solNoTray.appliedAppsOffsetPx);
        CHECK(std::fabs(center - 600.0f) <= 1.0f);

        CompactDockInput tight = noTray;
        tight.appsStartPx = 12.0f;
        tight.appsEndPx = 1188.0f; // free = 1200 - (1176 + 24) = 0 -> InsufficientSpace
        const CompactDockSolution solTight = CompactDockSolver::solve(tight);
        CHECK(!solTight.active && solTight.inFallback);
        CHECK(solTight.fallbackReason == CompactDockFallbackReason::InsufficientSpace);
        CHECK(solTight.appliedAppsOffsetPx == 0 && solTight.appliedTrayOffsetPx == 0);
    }

    // 4. Smoothstep transition & fallback hysteresis re-entry (>= 16 DIP + 2 frames)
    {
        CompactDockInput base{};
        base.windowMainPx = 1000.0f;
        base.appsStartPx = 100.0f;
        base.appsEndPx = 400.0f;
        base.hasApps = true;
        base.endMarginPx = 12.0f;
        base.dpiScale = 1.0f;

        // Place free in (0, 32) by setting appsSpan = 1000 - 24 - free
        auto solve_with_free = [&](float freeVal) {
            CompactDockInput c = base;
            const float span = 1000.0f - 24.0f - freeVal;
            c.appsStartPx = 40.0f;
            c.appsEndPx = 40.0f + span;
            return CompactDockSolver::solve(c);
        };
        const CompactDockSolution s8 = solve_with_free(8.0f);
        const CompactDockSolution s16 = solve_with_free(16.0f);
        const CompactDockSolution s32 = solve_with_free(32.0f);
        CHECK(s8.active && s16.active && s32.active);
        CHECK(s8.weight > 0.0f && s8.weight < s16.weight && s16.weight < s32.weight);
        CHECK(std::fabs(s16.weight - 0.5f) <= 1e-4f);
        CHECK(std::fabs(s32.weight - 1.0f) <= 1e-4f);

        // Fallback hysteresis: free = 15 < 16 DIP stays blocked; free = 16 needs 2 agreeing frames
        CompactDockInput h15 = base;
        h15.wasInFallback = true;
        h15.agreeingFramesSinceFallback = 2u;
        h15.appsStartPx = 40.0f;
        h15.appsEndPx = 40.0f + (1000.0f - 24.0f - 15.0f);
        const CompactDockSolution r15 = CompactDockSolver::solve(h15);
        CHECK(!r15.active && r15.fallbackReason == CompactDockFallbackReason::HysteresisWaiting);

        CompactDockInput h16 = h15;
        h16.appsEndPx = 40.0f + (1000.0f - 24.0f - 16.0f);
        h16.agreeingFramesSinceFallback = 1u;
        const CompactDockSolution r16Wait = CompactDockSolver::solve(h16);
        CHECK(!r16Wait.active && r16Wait.fallbackReason == CompactDockFallbackReason::HysteresisWaiting);

        h16.agreeingFramesSinceFallback = 2u;
        const CompactDockSolution r16Pass = CompactDockSolver::solve(h16);
        CHECK(r16Pass.active && !r16Pass.inFallback);
    }

    // 5. CompactDockController 1000 identical frames -> 0 redundant writes after frame 1
    //    plus HwndRgnDeduplicator on dummy hidden HWND
    {
        HWND dummyHwnd = CreateWindowExW(
            0, L"STATIC", L"RoundlyCompactControllerTest",
            0, 0, 0, 1920, 48, nullptr, nullptr, nullptr, nullptr);
        CHECK(dummyHwnd != nullptr);
        if (dummyHwnd) {
            const RoundlyConfigSnapshot cfg = make_default_config();
            const ChromeFitPlan plan = compute_chrome_fit(cfg.baseLayout, 96u, 48, 24.0f, 18.0f);
            PropertyRollbackJournal journal;
            CompactDockController ctrl;

            std::vector<MeasuredElement> elements;
            auto push_el = [&](uint64_t handle, TaskbarElementKind kind, float x, float w, bool inRep) {
                MeasuredElement el{};
                el.handle = handle;
                el.kind = kind;
                el.visible = true;
                el.x = x; el.y = 0.0f; el.w = w; el.h = 48.0f;
                el.chrome = { x + 4.0f, 4.0f, (std::max)(8.0f, w - 8.0f), 40.0f };
                el.content = { x + w * 0.5f - 12.0f, 12.0f, 24.0f, 24.0f };
                (void)inRep;
                elements.push_back(el);
            };
            push_el(11, TaskbarElementKind::StartButton, 620.0f, 48.0f, true);
            push_el(12, TaskbarElementKind::AppButton, 672.0f, 44.0f, true);
            push_el(13, TaskbarElementKind::AppButton, 716.0f, 44.0f, true);
            push_el(20, TaskbarElementKind::TrayArea, 1740.0f, 168.0f, false);

            CompactDockRootRequest req{};
            req.rootH = 1001;
            req.tbHwnd = dummyHwnd;
            req.hasConfirmedHwndBinding = true;
            req.monitorKey = 1;
            req.edge = TaskbarEdge::Bottom;
            req.dpi = 96;
            req.dpiScale = 1.0f;
            req.windowMainPx = 1920.0f;
            req.windowCrossPx = 48.0f;
            req.compactRequested = true;
            req.configRevision = cfg.revision;
            req.config = &cfg;
            req.fitPlan = &plan;
            req.repeaterHandle = 50;
            req.trayFrameHandle = 60;
            req.inRepeaterHandles = { 11, 12, 13 };
            req.elements = &elements;

            const std::vector<MeasuredElement> rawElements = elements;
            int writesCount = 0;
            for (int frameIdx = 0; frameIdx < 1000; ++frameIdx) {
                elements = rawElements; // Natural XAML measurements remain unshifted when repeaterEl/trayEl == nullptr
                CompactDockEvalResult evalRes{};
                ctrl.evaluate_and_apply(req, journal, evalRes);
                CHECK(evalRes.active && !evalRes.inFallback);
                if (evalRes.transformsWritten) {
                    ++writesCount;
                }
            }
            CHECK(writesCount == 1);

            HwndRgnDeduplicator rgnDedup;
            LayoutCalcInput rgnIn{};
            rgnIn.edge = TaskbarEdge::Bottom;
            rgnIn.dpi = 96;
            rgnIn.widthPx = 1920;
            rgnIn.heightPx = 48;
            rgnIn.layout = cfg.baseLayout;
            rgnIn.elements = elements;
            const RoundlyLayoutFrame lf = RgnCalculator::compute_layout_frame(rgnIn);
            RgnResult r1 = RgnCalculator::compute_window_rgn(rgnIn, lf);
            RgnResult r2 = RgnCalculator::compute_window_rgn(rgnIn, lf);
            CHECK(rgnDedup.apply_rgn(dummyHwnd, r1) && r1.hrgn == nullptr);
            // Identical HRGN is deduplicated without SetWindowRgn and resets r2
            CHECK(rgnDedup.apply_rgn(dummyHwnd, r2) && r2.hrgn == nullptr);
            rgnDedup.restore_hwnd(dummyHwnd);
            HRGN checkNull = CreateRectRgn(0, 0, 1, 1);
            const int rgnType = GetWindowRgn(dummyHwnd, checkNull);
            DeleteObject(checkNull);
            CHECK(rgnType == ERROR);

            // FIX-6 T17: a pre-existing custom region survives Roundly apply/unapply.
            HRGN original = CreateRectRgn(10, 10, 30, 30);
            CHECK(original && SetWindowRgn(dummyHwnd, original, TRUE));
            HwndRgnDeduplicator customDedup;
            RgnResult customApplied;
            customApplied.useCustomRgn = true;
            customApplied.hrgn = CreateRectRgn(0, 0, 100, 20);
            CHECK(customDedup.apply_rgn(dummyHwnd, customApplied));
            RgnResult fullWindow;
            CHECK(customDedup.apply_rgn(dummyHwnd, fullWindow));
            HRGN restored = CreateRectRgn(0, 0, 0, 0);
            RECT restoredBox{};
            CHECK(GetWindowRgn(dummyHwnd, restored) == SIMPLEREGION);
            CHECK(GetRgnBox(restored, &restoredBox) != NULLREGION);
            CHECK(restoredBox.left == 10 && restoredBox.top == 10 && restoredBox.right == 30 && restoredBox.bottom == 30);
            DeleteObject(restored);
            customDedup.restore_hwnd(dummyHwnd);
            SetWindowRgn(dummyHwnd, nullptr, TRUE);

            DestroyWindow(dummyHwnd);
        }
    }

    // 6. PropertyRollbackJournal compact root isolation + failure injection
    {
        class FailingCompactBackend final : public IPropertyRollbackBackend {
        public:
            std::unordered_map<uint64_t, std::unordered_map<std::wstring, PropertyValue>> state;
            bool failOnRead = false;
            int failOnSetCount = -1;
            int setCalls = 0;
            bool read_local_value(uint64_t h, const std::wstring& k, PropertyValue& out) noexcept override {
                if (failOnRead) return false;
                auto itH = state.find(h);
                if (itH == state.end()) { out = PropertyValue::unset(); return true; }
                auto itK = itH->second.find(k);
                out = (itK == itH->second.end()) ? PropertyValue::unset() : itK->second;
                return true;
            }
            bool set_value(uint64_t h, const std::wstring& k, const PropertyValue& v) noexcept override {
                ++setCalls;
                if (failOnSetCount > 0 && setCalls == failOnSetCount) {
                    return false;
                }
                state[h][k] = v;
                return true;
            }
            bool clear_value(uint64_t h, const std::wstring& k) noexcept override {
                if (state.count(h)) state[h].erase(k);
                return true;
            }
            bool get_child_visual(uint64_t, std::any& out) noexcept override { out.reset(); return true; }
            bool set_child_visual(uint64_t, const std::any&) noexcept override { return true; }
        };

        FailingCompactBackend backend;
        backend.state[201][kPropRenderTransform] = PropertyValue::from(std::wstring(L"orig_root1"));
        backend.state[301][kPropRenderTransform] = PropertyValue::from(std::wstring(L"orig_root2"));

        PropertyRollbackJournal j(&backend);
        // Set regular style property + two isolated compact roots
        CHECK(j.set_property(201, L"Margin", PropertyValue::from(std::wstring(L"2,2,2,2"))));
        CHECK(j.set_compact_property(1, 201, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_1"))));
        CHECK(j.set_compact_property(2, 301, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_2"))));

        // Roll back only root 1: regular Margin & root 2 must remain untouched!
        const RollbackStats rs1 = j.rollback_compact_root(1);
        CHECK(rs1.restoredValues == 1 && rs1.failedOps == 0);
        CHECK(std::any_cast<std::wstring>(backend.state[201][kPropRenderTransform].payload) == L"orig_root1");
        CHECK(std::any_cast<std::wstring>(backend.state[301][kPropRenderTransform].payload) == L"shift_2");
        CHECK(j.has_property(201, L"Margin"));

        // Failure injection on read_local_value leaves element untracked
        backend.failOnRead = true;
        CHECK(!j.set_compact_property(1, 202, kPropRenderTransform, PropertyValue::from(std::wstring(L"fail_read"))));
        CHECK(!j.has_compact_property(202, kPropRenderTransform));
        backend.failOnRead = false;

        // Failure injection during rollback_compact_all counts failedOps == 1 cleanly without crash
        backend.state[302][kPropRenderTransform] = PropertyValue::from(std::wstring(L"orig_root2_b"));
        CHECK(j.set_compact_property(2, 302, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_2_b"))));
        backend.failOnSetCount = backend.setCalls + 1;
        const RollbackStats rsFail = j.rollback_compact_all();
        CHECK(rsFail.failedOps == 1 && rsFail.restoredValues == 1);
        CHECK(j.tracked_compact_property_count() == 0);
        backend.failOnSetCount = -1;
        CHECK(std::any_cast<std::wstring>(backend.state[301][kPropRenderTransform].payload) == L"orig_root2");

        // Selective rollback_compact_root(root, &skip) skips foreign-clobbered handle ONLY,
        // without stranding Roundly-owned handles or erasing non-compact properties, plus rollback_compact_element.
        backend.state[201][kPropRenderTransform] = PropertyValue::from(std::wstring(L"orig_201"));
        backend.state[203][kPropRenderTransform] = PropertyValue::from(std::wstring(L"orig_203"));
        backend.state[204][kPropRenderTransform] = PropertyValue::from(std::wstring(L"orig_204"));
        backend.state[301][kPropRenderTransform] = PropertyValue::from(std::wstring(L"orig_301"));
        CHECK(j.set_compact_property(1, 201, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_201"))));
        CHECK(j.set_compact_property(1, 203, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_203"))));
        CHECK(j.set_compact_property(1, 204, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_204"))));
        CHECK(j.set_compact_property(2, 301, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_301"))));
        backend.state[203][kPropRenderTransform] = PropertyValue::from(std::wstring(L"foreign_clobbered"));
        std::unordered_set<uint64_t> skipForeign{ 203 };
        const RollbackStats rsSkip = j.rollback_compact_root(1, &skipForeign);
        CHECK(rsSkip.restoredValues == 2 && rsSkip.failedOps == 0);
        CHECK(std::any_cast<std::wstring>(backend.state[201][kPropRenderTransform].payload) == L"orig_201");
        CHECK(std::any_cast<std::wstring>(backend.state[204][kPropRenderTransform].payload) == L"orig_204");
        CHECK(std::any_cast<std::wstring>(backend.state[203][kPropRenderTransform].payload) == L"foreign_clobbered");
        CHECK(!j.has_compact_property(201, kPropRenderTransform));
        CHECK(!j.has_compact_property(203, kPropRenderTransform));
        CHECK(!j.has_compact_property(204, kPropRenderTransform));
        CHECK(j.has_property(201, L"Margin"));
        CHECK(std::any_cast<std::wstring>(backend.state[201][L"Margin"].payload) == L"2,2,2,2");
        CHECK(j.has_compact_property(301, kPropRenderTransform));

        const RollbackStats rsElem = j.rollback_compact_element(301);
        CHECK(rsElem.restoredValues == 1 && rsElem.failedOps == 0);
        CHECK(std::any_cast<std::wstring>(backend.state[301][kPropRenderTransform].payload) == L"orig_301");
        CHECK(!j.has_compact_property(301, kPropRenderTransform));

        CHECK(j.set_compact_property(2, 301, kPropRenderTransform, PropertyValue::from(std::wstring(L"shift_301_b"))));
        j.forget_compact_element(301);
        CHECK(!j.has_compact_property(301, kPropRenderTransform));
        CHECK(std::any_cast<std::wstring>(backend.state[301][kPropRenderTransform].payload) == L"shift_301_b");
    }

    // 7. Individual-button Compact Dock parity (TaskbarFrameRepeater stays untouched even when SystemTray shares repeater parent)
    {
        HWND dummyHwnd = CreateWindowExW(
            0, L"STATIC", L"RoundlyIndividualButtonsParityTest",
            0, 0, 0, 48, 1440, HWND_MESSAGE, nullptr, nullptr, nullptr);
        CHECK(dummyHwnd != nullptr);
        if (dummyHwnd) {
            const RoundlyConfigSnapshot cfg = make_default_config();
            const ChromeFitPlan plan = compute_chrome_fit(cfg.baseLayout, 96u, 48, 24.0f, 18.0f);
            PropertyRollbackJournal journal;
            CompactDockController ctrl;

            XamlTreeIndex tree;
            auto add_node = [&](uint64_t h, uint64_t parent, const wchar_t* type, const wchar_t* name) {
                XamlNodeInfo n{};
                n.handle = h;
                n.parentHandle = parent;
                n.type = type;
                n.name = name;
                n.visible = true;
                tree.upsert(n);
            };
            add_node(1001, 0, L"Taskbar.TaskbarFrame", L"TaskbarFrame");
            add_node(50, 1001, L"Microsoft.UI.Xaml.Controls.ItemsRepeater", L"TaskbarFrameRepeater");
            add_node(11, 50, L"Taskbar.ExperienceToggleButton", L"LaunchListButton");
            add_node(12, 50, L"Taskbar.TaskListButton", L"TaskListButton");
            add_node(13, 50, L"Taskbar.TaskListButton", L"TaskListButton");
            add_node(60, 50, L"SystemTray.SystemTrayFrame", L"");

            auto make_vert_el = [&](uint64_t handle, TaskbarElementKind kind, float y, float h) {
                MeasuredElement el{};
                el.handle = handle;
                el.kind = kind;
                el.visible = true;
                el.x = 0.0f; el.y = y; el.w = 48.0f; el.h = h;
                el.chrome = { 4.0f, y + 4.0f, 40.0f, (std::max)(8.0f, h - 8.0f) };
                el.content = { 12.0f, y + h * 0.5f - 12.0f, 24.0f, 24.0f };
                return el;
            };
            std::vector<MeasuredElement> raw5{
                make_vert_el(11, TaskbarElementKind::StartButton, 0.0f, 55.0f),
                make_vert_el(12, TaskbarElementKind::AppButton, 55.0f, 44.0f),
                make_vert_el(13, TaskbarElementKind::AppButton, 99.0f, 44.0f),
                make_vert_el(60, TaskbarElementKind::TrayArea, 1248.0f, 192.0f)
            };
            std::vector<MeasuredElement> elements = raw5;

            CompactDockRootRequest req{};
            req.rootH = 1001;
            req.tbHwnd = dummyHwnd;
            req.hasConfirmedHwndBinding = true;
            req.monitorKey = 1;
            req.edge = TaskbarEdge::Left;
            req.dpi = 96;
            req.dpiScale = 1.0f;
            req.windowMainPx = 1440.0f;
            req.windowCrossPx = 48.0f;
            req.compactRequested = true;
            req.configRevision = cfg.revision;
            req.config = &cfg;
            req.fitPlan = &plan;
            req.repeaterHandle = 50;
            req.trayFrameHandle = 60;
            req.treeIndex = &tree;
            req.inRepeaterHandles = { 11, 12, 13 };
            req.elements = &elements;

            CompactDockEvalResult evalA{};
            ctrl.evaluate_and_apply(req, journal, evalA);
            CHECK(evalA.active && !evalA.inFallback);
            CHECK(evalA.transformsWritten);
            CHECK(!journal.has_compact_property(50, kPropRenderTransform));
            // Direct tray offset without repeater subtraction (~-480..-550, never ~-965..-1100)
            CHECK(evalA.appliedAppsOffsetPx > 450 && evalA.appliedAppsOffsetPx < 650);
            CHECK(evalA.appliedTrayOffsetPx < -450 && evalA.appliedTrayOffsetPx > -650);
            const float expectedStartY = 0.0f + static_cast<float>(evalA.appliedAppsOffsetPx + evalA.appliedStartRelOffsetPx);
            const float expectedTrayY = 1248.0f + static_cast<float>(evalA.appliedTrayOffsetPx);
            CHECK(std::fabs(elements[0].y - expectedStartY) <= 0.5f);
            CHECK(std::fabs(elements[3].y - expectedTrayY) <= 0.5f);

            // Simulate closing AppButton 13 -> re-centers around shorter span and detects structural delta
            std::vector<MeasuredElement> raw4{
                make_vert_el(11, TaskbarElementKind::StartButton, 0.0f, 55.0f),
                make_vert_el(12, TaskbarElementKind::AppButton, 55.0f, 44.0f),
                make_vert_el(60, TaskbarElementKind::TrayArea, 1248.0f, 192.0f)
            };
            elements = raw4;
            req.inRepeaterHandles = { 11, 12 };
            CompactDockEvalResult evalB{};
            ctrl.evaluate_and_apply(req, journal, evalB);
            CHECK(evalB.active && !evalB.inFallback);
            CHECK(evalB.transformsWritten);
            CHECK(evalB.appliedAppsOffsetPx > evalA.appliedAppsOffsetPx);
            CHECK(!journal.has_compact_property(50, kPropRenderTransform));

            // Frame C: subpixel 0.2 px jitter on identical layout quantizes to same 1 px integer bucket (0 redundant writes)
            std::vector<MeasuredElement> jitter4 = raw4;
            for (auto& el : jitter4) {
                el.y += 0.2f;
                el.chrome.y += 0.2f;
            }
            elements = jitter4;
            CompactDockEvalResult evalC{};
            ctrl.evaluate_and_apply(req, journal, evalC);
            CHECK(evalC.active && !evalC.inFallback);
            CHECK(!evalC.transformsWritten);
            CHECK(evalC.appliedAppsOffsetPx == evalB.appliedAppsOffsetPx);
            CHECK(evalC.appliedTrayOffsetPx == evalB.appliedTrayOffsetPx);

            // Single outer ShowDesktop handle parity: keep ShowDesktop at trailing end without triggering oscillation
            std::vector<MeasuredElement> withSd = raw4;
            withSd.push_back(make_vert_el(61, TaskbarElementKind::ShowDesktop, 1436.0f, 4.0f));
            elements = withSd;
            req.showDesktopHandle = 61;
            CompactDockEvalResult evalSd1{};
            ctrl.evaluate_and_apply(req, journal, evalSd1);
            CHECK(evalSd1.active && !evalSd1.inFallback);
            CHECK(evalSd1.appliedAppsOffsetPx == evalB.appliedAppsOffsetPx);
            CHECK(evalSd1.appliedTrayOffsetPx == evalB.appliedTrayOffsetPx);
            elements = withSd;
            CompactDockEvalResult evalSd2{};
            ctrl.evaluate_and_apply(req, journal, evalSd2);
            CHECK(!evalSd2.transformsWritten);
            CHECK(evalSd2.appliedTrayOffsetPx == evalSd1.appliedTrayOffsetPx);

            // ShowDesktop trailing parity & single-handle guard: outer ShowDesktop at trailing edge [1436..1440]
            // extends t1 to 1440 cleanly without pulling t0 upward or perturbing evalB offsets!
            std::vector<MeasuredElement> trailingSd{
                make_vert_el(11, TaskbarElementKind::StartButton, 0.0f, 55.0f),
                make_vert_el(12, TaskbarElementKind::AppButton, 55.0f, 44.0f),
                make_vert_el(60, TaskbarElementKind::TrayArea, 1248.0f, 188.0f),
                make_vert_el(61, TaskbarElementKind::ShowDesktop, 1436.0f, 4.0f),
                make_vert_el(62, TaskbarElementKind::ShowDesktop, 1432.0f, 4.0f)
            };
            elements = trailingSd;
            req.showDesktopHandle = 61;
            CompactDockEvalResult evalSdTrailing{};
            ctrl.evaluate_and_apply(req, journal, evalSdTrailing);
            CHECK(evalSdTrailing.active && !evalSdTrailing.inFallback);
            CHECK(evalSdTrailing.appliedAppsOffsetPx == evalB.appliedAppsOffsetPx);
            CHECK(evalSdTrailing.appliedTrayOffsetPx == evalB.appliedTrayOffsetPx);
            CHECK(std::fabs(elements[3].y - (1436.0f + static_cast<float>(evalSdTrailing.appliedTrayOffsetPx))) <= 0.5f);

            DestroyWindow(dummyHwnd);
        }
    }

    // 8. Left 48 DIP Islands TrayChevron capClear (4 px) preservation: Apps <-> Tray gap must stay >= 8 px
    {
        HWND dummyHwnd = CreateWindowExW(
            0, L"STATIC", L"RoundlyIslandsTrayGapTest",
            0, 0, 0, 48, 1440, HWND_MESSAGE, nullptr, nullptr, nullptr);
        CHECK(dummyHwnd != nullptr);
        if (dummyHwnd) {
            RoundlyConfigSnapshot cfg = make_default_config();
            cfg.baseLayout.mode = static_cast<uint32_t>(LayoutMode::Islands);
            cfg.baseLayout.islandGap = 8.0f;
            cfg.baseLayout.outerMarginEnds = 8.0f;
            cfg.baseLayout.trayArea.shape = static_cast<uint32_t>(ElementShapeKind::Squircle);
            cfg.baseLayout.trayArea.padding = 0.0f;

            LayoutCalcInput planIn{};
            planIn.edge = TaskbarEdge::Left;
            planIn.dpi = 96u;
            planIn.widthPx = 48u;
            planIn.heightPx = 1440u;
            planIn.layout = cfg.baseLayout;
            const ChromeFitPlan plan = RgnCalculator::compute_chrome_fit_plan(planIn);

            XamlTreeIndex tree;
            auto add_node = [&](uint64_t h, uint64_t parent, const wchar_t* type, const wchar_t* name) {
                XamlNodeInfo n{};
                n.handle = h;
                n.parentHandle = parent;
                n.type = type;
                n.name = name;
                n.visible = true;
                tree.upsert(n);
            };
            add_node(1001, 0, L"Taskbar.TaskbarFrame", L"TaskbarFrame");
            add_node(50, 1001, L"Microsoft.UI.Xaml.Controls.ItemsRepeater", L"TaskbarFrameRepeater");
            add_node(11, 50, L"Taskbar.ExperienceToggleButton", L"LaunchListButton");
            add_node(12, 50, L"Taskbar.TaskListButton", L"TaskListButton");
            add_node(13, 50, L"Taskbar.TaskListButton", L"TaskListButton");
            add_node(60, 1001, L"SystemTray.SystemTrayFrame", L"SystemTrayFrame");
            add_node(61, 60, L"SystemTray.ChevronIconView", L"");
            add_node(62, 60, L"SystemTray.OmniButton", L"ControlCenterButton");
            add_node(63, 60, L"SystemTray.OmniButton", L"NotificationCenterButton");

            auto make_el = [&](uint64_t handle, TaskbarElementKind kind, float y, float h, float cyOff, float ch) {
                MeasuredElement el{};
                el.handle = handle;
                el.kind = kind;
                el.visible = true;
                el.x = 0.0f; el.y = y; el.w = 48.0f; el.h = h;
                el.chrome = { 5.0f, y + cyOff, 38.0f, ch };
                el.content = { 12.0f, y + h * 0.5f - 10.0f, 24.0f, 20.0f };
                return el;
            };

            MeasuredElement chevron = make_el(61, TaskbarElementKind::TrayChevron, 1260.0f, 28.0f, 0.0f, 28.0f);
            const auto chevSpan = RgnCalculator::compute_protected_main_span(chevron, cfg.baseLayout, plan, true);
            CHECK(std::fabs(chevSpan.first - 1256.0f) <= 0.1f); // 1260 - ceil(4 * 1.0) capClear

            std::vector<MeasuredElement> elements{
                make_el(11, TaskbarElementKind::StartButton, 0.0f, 55.0f, 8.0f, 38.0f),
                make_el(12, TaskbarElementKind::AppButton, 55.0f, 44.0f, 6.0f, 32.0f),
                make_el(13, TaskbarElementKind::AppButton, 99.0f, 44.0f, 6.0f, 32.0f),
                chevron,
                make_el(62, TaskbarElementKind::TrayArea, 1288.0f, 84.0f, 4.0f, 76.0f),
                make_el(63, TaskbarElementKind::Clock, 1372.0f, 64.0f, 4.0f, 56.0f)
            };

            PropertyRollbackJournal journal;
            CompactDockController ctrl;
            CompactDockRootRequest req{};
            req.rootH = 1001;
            req.tbHwnd = dummyHwnd;
            req.hasConfirmedHwndBinding = true;
            req.monitorKey = 1;
            req.edge = TaskbarEdge::Left;
            req.dpi = 96;
            req.dpiScale = 1.0f;
            req.windowMainPx = 1440.0f;
            req.windowCrossPx = 48.0f;
            req.compactRequested = true;
            req.configRevision = cfg.revision;
            req.config = &cfg;
            req.fitPlan = &plan;
            req.repeaterHandle = 50;
            req.trayFrameHandle = 60;
            req.treeIndex = &tree;
            req.inRepeaterHandles = { 11, 12, 13 };
            req.elements = &elements;

            CompactDockEvalResult eval{};
            ctrl.evaluate_and_apply(req, journal, eval);
            CHECK(eval.active && !eval.inFallback);

            LayoutCalcInput frameIn = planIn;
            frameIn.compactDockActive = eval.active;
            frameIn.elements = elements;
            const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(frameIn);
            CHECK(frame.shapeCount == 3u);
            if (frame.shapeCount >= 3u) {
                const float gap01 = frame.shapes[1].y - (frame.shapes[0].y + frame.shapes[0].h);
                const float gap12 = frame.shapes[2].y - (frame.shapes[1].y + frame.shapes[1].h);
                CHECK(gap01 >= 8.0f);
                CHECK(gap12 >= 8.0f);
            }

            DestroyWindow(dummyHwnd);
        }
    }
}

void test_tap_geometry_and_isolation() {
    std::printf("--- test_tap_geometry_and_isolation (RunningIndicator math, TrayChevron, Clock chord, Docked Compact HRGN, Foreign root) ---\n");

    // 1. RunningIndicator Margin formula across all 4 edges & DPIs + [7,10) vs icon [12,36) -> +4 px offset
    {
        auto eval_pip_margin = [](int originPx, int dFittedChrome, int dVisualBand, int iconDistPx, int pipThickPx, float dpiScale, int pipFromEdgePx, int& outMarginPx, int& outFinalThickPx, bool& outRollback) {
            const int ideal = dFittedChrome + pipFromEdgePx;
            const int minBandInsetPx = static_cast<int>(std::ceil(1.5f * dpiScale));
            const int lower = dVisualBand + minBandInsetPx;
            const int iconClearPx = static_cast<int>(std::ceil(roundly::kPipIconClearanceDips * dpiScale));
            const int upper = iconDistPx - iconClearPx - pipThickPx;

            outFinalThickPx = pipThickPx;
            outRollback = false;
            int target = ideal;
            if (lower > upper) {
                const int relaxedLower = dVisualBand;
                if (relaxedLower <= upper) {
                    target = std::clamp(ideal, relaxedLower, upper);
                } else {
                    const int minThickPx = (std::max)(1, static_cast<int>(std::lround(2.0f * dpiScale)));
                    const int upperThin = iconDistPx - iconClearPx - minThickPx;
                    if (relaxedLower <= upperThin) {
                        outFinalThickPx = (std::min)(pipThickPx, (std::max)(minThickPx, iconDistPx - iconClearPx - relaxedLower));
                        const int adjUpper = iconDistPx - iconClearPx - outFinalThickPx;
                        target = std::clamp(ideal, relaxedLower, adjUpper);
                    } else {
                        outRollback = true;
                        target = originPx;
                    }
                }
            } else {
                target = std::clamp(ideal, lower, upper);
            }
            outMarginPx = (std::max)(0, target - originPx);
        };

        // Scenario: [7, 10) vs icon [12, 36) with originPx=3 -> +4 px margin offset keeping 2 px clearance to icon edge 12
        int marginPx = 0, thickPx = 0;
        bool rollback = false;
        eval_pip_margin(/*originPx*/ 3, /*dFittedChrome*/ 8, /*dVisualBand*/ 5, /*iconDistPx*/ 12, /*pipThickPx*/ 3, 1.0f, /*pipFromEdgePx*/ 1, marginPx, thickPx, rollback);
        CHECK(!rollback && thickPx == 3);
        CHECK(marginPx == 4); // origin 3 + 4 = 7 -> pip spans [7, 10), gap to icon 12 is 2 px!

        // Priority test when lower > upper: relaxes lower inset toward band edge first, then shrinks pip thickness before rollback
        eval_pip_margin(/*originPx*/ 3, /*dFittedChrome*/ 8, /*dVisualBand*/ 6, /*iconDistPx*/ 11, /*pipThickPx*/ 3, 1.0f, 1, marginPx, thickPx, rollback);
        // lower=8 > upper=6 -> relaxedLower=6 <= upper=6 -> clamped target=6 without shrinking thickness
        CHECK(!rollback && thickPx == 3 && marginPx == 3);

        eval_pip_margin(/*originPx*/ 3, /*dFittedChrome*/ 8, /*dVisualBand*/ 6, /*iconDistPx*/ 10, /*pipThickPx*/ 3, 1.0f, 1, marginPx, thickPx, rollback);
        // relaxedLower=6 > upper=5, but minThick=2 gives upperThin=6 -> shrinks pip thickness to 2 and places at 6!
        CHECK(!rollback && thickPx == 2 && marginPx == 3);

        eval_pip_margin(/*originPx*/ 3, /*dFittedChrome*/ 8, /*dVisualBand*/ 6, /*iconDistPx*/ 8, /*pipThickPx*/ 3, 1.0f, 1, marginPx, thickPx, rollback);
        // Impossible without colliding into icon: must trigger rollback instead of overlapping!
        CHECK(rollback);

        // Circle chord clamp check via compute_circle_pip_max_len_px across DPIs
        for (uint32_t dpi : { 96u, 144u, 192u }) {
            const float s = static_cast<float>(dpi) / 96.0f;
            const int circlePx = static_cast<int>(std::lround(38.0f * s));
            const int thick = (std::max)(1, static_cast<int>(std::lround(3.0f * s)));
            const int maxLen = roundly::compute_circle_pip_max_len_px(circlePx, static_cast<int>(std::lround(3.0f * s)), thick, static_cast<int>(std::lround(16.0f * s)), s);
            CHECK(maxLen >= thick * 2 && maxLen <= circlePx - 6);
        }

        // #41 regression: VSM ScaleTransform (renderedMain=32 vs rawMain=16) + off-center deltaCenter=3.0 px
        // inside a 38x38 Linux Circle (actualFromCircle=2 px) must clamp MaxHeight so scaled bounds pass pip_circle!
        {
            const int circlePx = 38;
            const int actualFromCircle = 2; // x=7 inside circle left=5
            const int pipThickPx = 3;
            const int pipLenPx = 16;
            const float dpiScale = 1.0f;
            const float deltaCenter = 3.0f; // e.g. [708..724] center 716 vs circle center 713
            const float scaleFactor = 2.0f; // VSM ScaleY=2 active focus

            const int chordMaxPx = roundly::compute_circle_pip_max_len_px(
                circlePx, actualFromCircle, pipThickPx, pipLenPx, dpiScale);
            const float rOuter = static_cast<float>(circlePx) * 0.5f;
            const float dxOuter = (std::max)(0.0f, rOuter - static_cast<float>(actualFromCircle));
            const float halfChordOuter = (rOuter > dxOuter) ? std::sqrt(rOuter * rOuter - dxOuter * dxOuter) : 0.0f;
            const int safeSpan = (std::max)(4, static_cast<int>(std::floor(2.0f * (std::max)(2.0f, halfChordOuter - deltaCenter))));
            const int targetLenPx = (std::min)(chordMaxPx, safeSpan);
            const double maxMainDips = (std::max)(
                2.0,
                (static_cast<double>(targetLenPx) / dpiScale) / static_cast<double>(scaleFactor));

            const float clampedScaledPx = static_cast<float>(maxMainDips * scaleFactor);
            CHECK(targetLenPx < pipLenPx);
            CHECK(maxMainDips < 6.0);
            // Worst-case outer corner shifted by +deltaCenter stays within rCircle = rOuter + 1.0f!
            const float worstDy = clampedScaledPx * 0.5f + deltaCenter;
            const float worstDx = rOuter - static_cast<float>(actualFromCircle);
            const float rCheck = rOuter + 1.0f;
            CHECK(worstDx * worstDx + worstDy * worstDy <= rCheck * rCheck);
        }

        // #41 regression: compute_unified_cross_bounds anchors on outer slot rather than transient inner chrome box
        {
            LayoutCalcInput in{};
            in.edge = TaskbarEdge::Left;
            in.dpi = 96;
            in.widthPx = 48;
            in.heightPx = 1440;
            in.layout = make_default_layout(LayoutMode::Islands); // band=38

            MeasuredElement st{};
            st.kind = TaskbarElementKind::StartButton;
            st.visible = true;
            st.x = 0.0f; st.y = 520.0f; st.w = 48.0f; st.h = 55.0f;
            st.chrome = { 8.0f, 524.0f, 32.0f, 47.0f }; // transiently narrowed Border#BackgroundElement!
            st.content = { 12.0f, 535.5f, 24.0f, 24.0f };

            MeasuredElement app{};
            app.kind = TaskbarElementKind::AppButton;
            app.visible = true;
            app.x = 0.0f; app.y = 580.0f; app.w = 48.0f; app.h = 44.0f;
            app.chrome = { 5.0f, 583.0f, 38.0f, 38.0f };
            app.content = { 12.0f, 590.0f, 24.0f, 24.0f };
            in.elements = { st, app };

            const RoundlyLayoutFrame lf = RgnCalculator::compute_layout_frame(in);
            CHECK(lf.shapeCount == 2);
            CHECK(std::fabs(lf.shapes[0].x - 5.0f) <= 0.5f);
            CHECK(std::fabs(lf.shapes[1].x - 5.0f) <= 0.5f);
        }
    }

    // 2. TrayChevron 24 DIP dome & >= 7 DIP margin + Clock chord guard + working islandGap
    {
        for (uint32_t dpi : { 96u, 144u, 192u }) {
            const float s = static_cast<float>(dpi) / 96.0f;
            const RoundlyConfigSnapshot islandsCfg = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
            const ChromeFitPlan plan = compute_chrome_fit(islandsCfg.baseLayout, dpi, static_cast<int>(std::lround(48.0f * s)), 24.0f * s, 18.0f * s);
            CHECK(plan.chevronChromePx >= static_cast<int>(std::floor(kTrayChevronDiameterDips * s)));
            CHECK(plan.chevronChromePx <= plan.chromePx);

            // Wide cap around narrow 18px TrayChevron inside Pill vs Islands
            LayoutCalcInput in{};
            in.edge = TaskbarEdge::Bottom;
            in.dpi = dpi;
            in.widthPx = static_cast<uint32_t>(std::lround(1400.0f * s));
            in.heightPx = static_cast<uint32_t>(std::lround(48.0f * s));
            const float hPx = static_cast<float>(in.heightPx);
            in.layout = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill).baseLayout;
            MeasuredElement chev{};
            chev.kind = TaskbarElementKind::TrayChevron;
            chev.visible = true;
            chev.x = 1200.0f * s; chev.y = 0.0f; chev.w = 18.0f * s; chev.h = hPx;
            chev.content = { chev.x + 3.0f * s, 18.0f * s, 12.0f * s, 12.0f * s };
            MeasuredElement clk{};
            clk.kind = TaskbarElementKind::Clock;
            clk.visible = true;
            clk.isText = true;
            clk.x = 1240.0f * s; clk.y = 0.0f; clk.w = 110.0f * s; clk.h = hPx;
            clk.content = { clk.x + 8.0f * s, 10.0f * s, 94.0f * s, 28.0f * s };
            in.elements = { chev, clk };

            const RoundlyLayoutFrame pillFrame = RgnCalculator::compute_layout_frame(in);
            CHECK(pillFrame.shapeCount == 1);
            // Total end padding left of chevron + right of clock protects both 24 DIP dome and clock chord!
            CHECK(pillFrame.shapes[0].x <= chev.x - 7.0f * s);
            CHECK(pillFrame.shapes[0].x + pillFrame.shapes[0].w >= clk.content.x + clk.content.w + 2.0f * s);

            // Clock chord guard when text height exceeds straight inner span
            CHECK(pillFrame.shapes[0].w > (clk.x + clk.w - chev.x));
        }

        // Working islandGap: respects tray padding clearance & horizontal Clock split threshold
        auto build_gap_frame = [](float gapDips) {
            LayoutCalcInput in{};
            in.edge = TaskbarEdge::Bottom;
            in.dpi = 96;
            in.widthPx = 1200;
            in.heightPx = 48;
            in.layout = make_material_config(MaterialId::Acrylic, LayoutMode::Islands).baseLayout;
            in.layout.capsuleCornerRadius = 8.0f;
            in.layout.squircleExp = 4.4f;
            in.layout.islandGap = gapDips;
            in.layout.trayArea.padding = 12.0f;
            MeasuredElement st{}; st.kind = TaskbarElementKind::StartButton; st.x = 200; st.y = 0; st.w = 48; st.h = 48; st.content = { 212, 12, 24, 24 };
            MeasuredElement ap{}; ap.kind = TaskbarElementKind::AppButton;   ap.x = 970; ap.y = 0; ap.w = 40; ap.h = 48; ap.content = { 978, 12, 24, 24 };
            MeasuredElement tr{}; tr.kind = TaskbarElementKind::TrayArea;    tr.x = 1026; tr.y = 0; tr.w = 60; tr.h = 48; tr.content = { 1030, 14, 52, 20 };
            MeasuredElement ck{}; ck.kind = TaskbarElementKind::Clock;       ck.x = 1104; ck.y = 0; ck.w = 72; ck.h = 48; ck.content = { 1110, 14, 60, 20 }; ck.isText = true;
            in.elements = { st, ap, tr, ck };
            return RgnCalculator::compute_layout_frame(in);
        };
        const RoundlyLayoutFrame gapNarrow = build_gap_frame(6.0f);
        const RoundlyLayoutFrame gapWide = build_gap_frame(24.0f);
        CHECK(gapNarrow.shapeCount == 4 && gapWide.shapeCount == 3);
        const float actualAppTrayGapWide = gapWide.shapes[2].x - (gapWide.shapes[1].x + gapWide.shapes[1].w);
        const float actualAppTrayGapNarrow = gapNarrow.shapes[2].x - (gapNarrow.shapes[1].x + gapNarrow.shapes[1].w);
        CHECK(actualAppTrayGapWide >= actualAppTrayGapNarrow);
    }

    // 3. Docked && compactDockActive click-through HRGN
    {
        LayoutCalcInput cdDocked{};
        cdDocked.edge = TaskbarEdge::Bottom;
        cdDocked.dpi = 96;
        cdDocked.widthPx = 1920;
        cdDocked.heightPx = 48;
        cdDocked.layout = make_default_layout(LayoutMode::Docked);
        cdDocked.layout.clickThroughBetweenIslands = 1;
        cdDocked.compactDockActive = true;
        MeasuredElement st{}; st.kind = TaskbarElementKind::StartButton; st.x = 760; st.y = 0; st.w = 48; st.h = 48; st.content = { 772, 12, 24, 24 };
        MeasuredElement tr{}; tr.kind = TaskbarElementKind::TrayArea;    tr.x = 1060; tr.y = 0; tr.w = 100; tr.h = 48; tr.content = { 1070, 14, 80, 20 };
        cdDocked.elements = { st, tr };

        const RoundlyLayoutFrame lf = RgnCalculator::compute_layout_frame(cdDocked);
        const RgnResult rgnCompact = RgnCalculator::compute_window_rgn(cdDocked, lf);
        CHECK(rgnCompact.useCustomRgn && rgnCompact.hrgn != nullptr);
        CHECK(!RgnCalculator::hit_test(rgnCompact, 100, 24, 1920, 48)); // empty left bar click-through!
        CHECK(RgnCalculator::hit_test(rgnCompact, 784, 24, 1920, 48));  // start area solid!

        cdDocked.compactDockActive = false;
        const RgnResult rgnFull = RgnCalculator::compute_window_rgn(cdDocked, lf);
        CHECK(!rgnFull.useCustomRgn && rgnFull.hrgn == nullptr);
    }

    // 4. Synthetic XAML tree isolation: matching BackgroundControl / ScreenEdgeStroke / OverflowBackgroundBorder
    //    under a foreign root must yield 0 matches / 0 mutations in taskbar root!
    {
        XamlTreeIndex tree;
        // Taskbar root = 100
        tree.upsert({ 100, 0, L"Taskbar.TaskbarFrame", L"TaskbarFrame", L"", L"", true });
        tree.upsert({ 101, 100, L"Border", L"BackgroundControl", L"", L"", true });
        tree.upsert({ 102, 100, L"Rectangle", L"ScreenEdgeStroke", L"", L"", true });
        tree.upsert({ 103, 100, L"Border", L"OverflowBackgroundBorder", L"", L"", true });

        // Foreign popup / unrelated XAML root = 900 with identical x:Name controls!
        tree.upsert({ 900, 0, L"Windows.UI.Xaml.Controls.PopupRoot", L"ForeignRoot", L"", L"", true });
        tree.upsert({ 901, 900, L"Border", L"BackgroundControl", L"", L"", true });
        tree.upsert({ 902, 900, L"Rectangle", L"ScreenEdgeStroke", L"", L"", true });
        tree.upsert({ 903, 900, L"Border", L"OverflowBackgroundBorder", L"", L"", true });

        std::vector<uint64_t> tbMatches;
        for (const auto& [h, info] : tree.nodes()) {
            if (tree.root_handle(h) == 100 &&
                (info.name == L"BackgroundControl" || info.name == L"ScreenEdgeStroke" || info.name == L"OverflowBackgroundBorder")) {
                tbMatches.push_back(h);
            }
            if (tree.root_handle(h) == 900) {
                CHECK(h >= 900);
            }
        }
        CHECK(tbMatches.size() == 3);
        for (uint64_t h : tbMatches) {
            CHECK(h < 200);
        }

        // Confirm SelectorEngine classifies BackgroundControl & ScreenEdgeStroke under root 100 while root_handle isolates root 900
        CHECK(SelectorEngine::classify_node(*tree.find(101), tree) == TaskbarNodeRole::BackgroundControl);
        CHECK(SelectorEngine::classify_node(*tree.find(102), tree) == TaskbarNodeRole::ScreenEdgeStroke);
        CHECK(SelectorEngine::classify_node(*tree.find(902), tree) == TaskbarNodeRole::Unknown);
        CHECK(tree.root_handle(901) == 900 && tree.root_handle(902) == 900 && tree.root_handle(903) == 900);
        CHECK(tree.root_handle(901) != tree.root_handle(100));

        // Verify PropertyRollbackJournal operating on root 100 never mutates or clears foreign root nodes 901..903
        class IsolationBackend final : public IPropertyRollbackBackend {
        public:
            std::unordered_map<uint64_t, PropertyValue> props;
            bool read_local_value(uint64_t h, const std::wstring&, PropertyValue& out) noexcept override {
                out = props.count(h) ? props[h] : PropertyValue::unset();
                return true;
            }
            bool set_value(uint64_t h, const std::wstring&, const PropertyValue& v) noexcept override {
                props[h] = v;
                return true;
            }
            bool clear_value(uint64_t h, const std::wstring&) noexcept override {
                props.erase(h);
                return true;
            }
            bool get_child_visual(uint64_t, std::any& out) noexcept override { out.reset(); return true; }
            bool set_child_visual(uint64_t, const std::any&) noexcept override { return true; }
        };
        IsolationBackend iso;
        iso.props[901] = PropertyValue::from(1.0);
        iso.props[902] = PropertyValue::from(1.0);
        iso.props[903] = PropertyValue::from(1.0);
        PropertyRollbackJournal j(&iso);
        for (uint64_t h : tbMatches) {
            CHECK(j.set_property(h, L"Opacity", PropertyValue::from(0.0)));
        }
        CHECK(j.rollback_all().failedOps == 0);
        CHECK(std::any_cast<double>(iso.props[901].payload) == 1.0);
        CHECK(std::any_cast<double>(iso.props[902].payload) == 1.0);
        CHECK(std::any_cast<double>(iso.props[903].payload) == 1.0);

        // Verify out-of-order XAML descendant discovery & role reclassification
        {
            XamlTreeIndex ooTree;
            ooTree.upsert({ 423043560, 418419768, L"Windows.UI.Xaml.Controls.Border",    L"BackgroundElement", L"", L"", true });
            ooTree.upsert({ 423043561, 418419768, L"Windows.UI.Xaml.Controls.Border",    L"",                  L"", L"", true });
            ooTree.upsert({ 423043562, 418419768, L"Windows.UI.Xaml.Shapes.Rectangle", L"RunningIndicator",  L"", L"", true });
            ooTree.upsert({ 418419768, 420699992, L"Windows.UI.Xaml.Controls.Grid",      L"IconPanel",         L"", L"", true });

            // Before ancestor TaskListButton arrives, roles requiring TaskListButton ancestor stay Unknown
            CHECK(SelectorEngine::classify_node(*ooTree.find(423043560), ooTree) == TaskbarNodeRole::Unknown);
            CHECK(SelectorEngine::classify_node(*ooTree.find(423043561), ooTree) == TaskbarNodeRole::Unknown);
            CHECK(SelectorEngine::classify_node(*ooTree.find(423043562), ooTree) == TaskbarNodeRole::Unknown);

            // Parent button arrives out-of-order
            ooTree.upsert({ 420699992, 287403784, L"Taskbar.TaskListButton", L"TaskListButton", L"Appid: TestApp", L"TestApp", true });
            const std::vector<uint64_t> desc = ooTree.descendant_handles(420699992);
            CHECK(desc.size() == 4);
            CHECK(std::find(desc.begin(), desc.end(), 420699992) == desc.end());
            CHECK(std::find(desc.begin(), desc.end(), 423043560) != desc.end());
            CHECK(std::find(desc.begin(), desc.end(), 423043561) != desc.end());
            CHECK(std::find(desc.begin(), desc.end(), 423043562) != desc.end());

            CHECK(SelectorEngine::classify_node(*ooTree.find(423043560), ooTree) == TaskbarNodeRole::AppButtonBackground);
            CHECK(SelectorEngine::classify_node(*ooTree.find(423043561), ooTree) == TaskbarNodeRole::AppButtonBackground);
            CHECK(SelectorEngine::classify_node(*ooTree.find(423043562), ooTree) == TaskbarNodeRole::RunningIndicator);

            // Cycle safety in descendant_handles
            ooTree.upsert({ 910, 911, L"Windows.UI.Xaml.Controls.Grid", L"", L"", L"", true });
            ooTree.upsert({ 911, 910, L"Windows.UI.Xaml.Controls.Grid", L"", L"", L"", true });
            const std::vector<uint64_t> cycDesc = ooTree.descendant_handles(910);
            CHECK(cycDesc.size() == 1 && cycDesc[0] == 911);
        }

        // Verify PropertyRollbackJournal tracks & cleanly rolls back bit-63 tagged synthetic handles
        {
            IsolationBackend synBackend;
            const uint64_t synthH1 = (1ULL << 63) | 0x12345678ULL;
            const uint64_t synthH2 = (1ULL << 63) | 0x12345690ULL;
            synBackend.props[synthH1] = PropertyValue::from(2.0); // original BorderThickness

            PropertyRollbackJournal sj(&synBackend);
            CHECK(sj.set_property(synthH1, L"Border.BorderThickness", PropertyValue::from(0.0)));
            CHECK(sj.has_element(synthH1));
            CHECK(sj.has_property(synthH1, L"Border.BorderThickness"));
            CHECK(std::any_cast<double>(synBackend.props[synthH1].payload) == 0.0);

            CHECK(sj.set_property(synthH2, L"FrameworkElement.Width", PropertyValue::from(38.0)));
            sj.forget_element(synthH2);
            CHECK(!sj.has_element(synthH2));
            CHECK(std::any_cast<double>(synBackend.props[synthH2].payload) == 38.0);

            CHECK(sj.rollback_all().failedOps == 0);
            CHECK(!sj.has_element(synthH1));
            CHECK(std::any_cast<double>(synBackend.props[synthH1].payload) == 2.0);
        }
    }
}

void test_wave2_material_first() {
    std::printf("--- test_wave2_material_first (Clock split, Schema v4 compact dock, T1 Mica/Acrylic/Blur/Liquid, T2 hide) ---\n");

    // 1. should_split_clock_island invariance across ALL 5 primary materials + layout contract
    {
        for (MaterialId matId : kPrimaryMaterials) {
            RoundlyConfigSnapshot cfg = make_material_config(matId, LayoutMode::Islands);
            CHECK(!roundly::should_split_clock_island(cfg.baseLayout, TaskbarEdge::Bottom)); // default 10/3.8 stays unified

            LayoutCalcInput in{};
            in.edge = TaskbarEdge::Bottom;
            in.dpi = 96;
            in.widthPx = 1920;
            in.heightPx = 48;
            in.layout = cfg.baseLayout;

            cfg.baseLayout.capsuleCornerRadius = 7.0f;
            cfg.baseLayout.squircleExp = 4.5f;
            CHECK(roundly::should_split_clock_island(cfg.baseLayout, TaskbarEdge::Bottom));
            CHECK(roundly::should_split_clock_island(cfg.baseLayout, TaskbarEdge::Top));
            CHECK(!roundly::should_split_clock_island(cfg.baseLayout, TaskbarEdge::Left));
            CHECK(!roundly::should_split_clock_island(cfg.baseLayout, TaskbarEdge::Right));

            MeasuredElement s{ TaskbarElementKind::StartButton, 700, 0, 48, 48, true, false, false, { 704, 4, 40, 40 }, { 712, 12, 24, 24 }, false, 1 };
            MeasuredElement a{ TaskbarElementKind::AppButton,   748, 0, 48, 48, true, false, false, { 752, 4, 40, 40 }, { 760, 12, 24, 24 }, false, 2 };
            MeasuredElement t{ TaskbarElementKind::TrayIcon,    1740, 0, 32, 48, true, false, false, { 1742, 4, 28, 40 }, { 1748, 16, 16, 16 }, false, 3 };
            MeasuredElement c{ TaskbarElementKind::Clock,       1800, 0, 96, 48, true, false, false, { 1804, 4, 88, 40 }, { 1812, 10, 80, 28 }, true, 4 };
            in.elements = { s, a, t, c };

            const RoundlyLayoutFrame frameUnified = RgnCalculator::compute_layout_frame(in);
            CHECK(frameUnified.shapeCount == 3u);

            in.layout.capsuleCornerRadius = 7.0f;
            in.layout.squircleExp = 4.5f;
            const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
            CHECK(frame.shapeCount == 4u);
            bool foundSplitClock = false;
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                if (frame.shapes[i].groupId == 4u) {
                    foundSplitClock = true;
                }
            }
            CHECK(foundSplitClock);
        }
    }

    // 2. 2-arg resolve_compact_dock_enabled across Schema v4 x 5 materials x 4 shapes
    {
        for (MaterialId matId : kPrimaryMaterials) {
            const uint32_t autoCode = encode_preset_schema4(matId, 35u, CompactDockPref::ThemeDefault, true);
            const uint32_t onCode   = encode_preset_schema4(matId, 35u, CompactDockPref::ExplicitOn, false);
            const uint32_t offCode  = encode_preset_schema4(matId, 35u, CompactDockPref::ExplicitOff, true);

            CHECK(resolve_compact_dock_enabled(autoCode, LayoutMode::Islands));
            CHECK(resolve_compact_dock_enabled(autoCode, LayoutMode::IndividualElements));
            CHECK(!resolve_compact_dock_enabled(autoCode, LayoutMode::ChromebookPill));
            CHECK(!resolve_compact_dock_enabled(autoCode, LayoutMode::Docked));

            CHECK(resolve_compact_dock_enabled(onCode, LayoutMode::Docked));
            CHECK(resolve_compact_dock_enabled(onCode, LayoutMode::ChromebookPill));
            CHECK(!resolve_compact_dock_enabled(offCode, LayoutMode::Islands));
            CHECK(!resolve_compact_dock_enabled(offCode, LayoutMode::IndividualElements));
        }
    }

    // 3. PersistentGlassVisualTree graphs across Mica, MicaAlt, Acrylic (shared once-per-compositor noise),
    // Blur, Liquid T1, T2 external hide, and HighContrast/TransparencyOff/Disabled states.
    {
        winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
        if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
            DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
            HRESULT hrDqc = CreateDispatcherQueueController(
                dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
            CHECK(SUCCEEDED(hrDqc) && dqc != nullptr);
        }

        winrt::Windows::UI::Composition::Compositor compositor;
        PersistentGlassVisualTree treeA;
        PersistentGlassVisualTree treeB;
        CHECK(treeA.ensure_initialized(compositor));
        CHECK(treeB.ensure_initialized(compositor));
        CHECK(treeA.noise_surface_ready());
        CHECK(treeB.noise_surface_ready());
        CHECK(treeA.backdrop_brush_ready());
        CHECK(treeA.acrylic_effect_ready());
        CHECK(treeA.blur_effect_ready());
        if ((treeA.capabilities_mask() & kT1CapBlurredWallpaper) != 0u) {
            CHECK(treeA.mica_effect_ready());
        }
        // Static tiled noise surface must be created ONCE per Compositor and shared across trees!
        CHECK(treeA.noise_creation_count() == treeB.noise_creation_count());
        CHECK(treeA.noise_visual() != nullptr);

        const std::vector<SquircleRect> clips = {
            { 12.0f, 6.0f, 160.0f, 36.0f, 10.0f, 3.8f },
            { 400.0f, 6.0f, 120.0f, 36.0f, 10.0f, 3.8f }
        };

        auto make_vp = [&](MaterialKind mk) {
            VisualUpdateParams vp{};
            vp.widthDips = 1200.0f;
            vp.heightDips = 48.0f;
            vp.dpiScale = 1.5f;
            vp.materialKind = mk;
            vp.tintColor = winrt::Windows::UI::Color{ 204, 32, 32, 32 };
            vp.tintOpacity = 0.80f;
            vp.luminosityOpacity = 1.00f;
            vp.noiseOpacity = 0.0f;
            vp.strokeColor = winrt::Windows::UI::Color{ 20, 255, 255, 255 };
            vp.strokeOpacity = 0.08f;
            vp.specularIntensity = 0.45f;
            vp.fresnel = 0.85f;
            vp.clipEnabled = true;
            vp.clipRects = clips;
            vp.animationsEnabled = true;
            vp.hoverEligible = false;
            vp.hasResolvedAppearance = true;
            return vp;
        };

        // 3a. Mica & Mica Alt: BlurredWallpaperBackdrop active when supported, zero noise, zero body/hover glare, 1 phys px rim
        for (MaterialKind micaKind : { MaterialKind::MicaEmulated, MaterialKind::MicaAltEmulated }) {
            VisualUpdateParams vp = make_vp(micaKind);
            vp.hoverEligible = true; // even if caller sets hoverEligible, tree suppresses glare for Mica
            if (micaKind == MaterialKind::MicaAltEmulated) {
                vp.tintOpacity = 0.55f;
                vp.luminosityOpacity = 0.88f;
            }
            treeA.update(vp);
            CHECK(treeA.backdrop_visual().IsVisible());
            CHECK(!treeA.noise_visual().IsVisible());
            CHECK(!treeA.body_visual().IsVisible());
            CHECK(treeA.rim_visual().IsVisible());
            CHECK(!treeA.is_hovered());
            CHECK(treeA.last_applied_blur_std_dev() == 0.0f);
            CHECK(treeA.native_mica_attempted());
            if ((treeA.capabilities_mask() & kT1CapBlurredWallpaper) != 0u) {
                CHECK(treeA.mica_effect_ready());
                CHECK(treeA.native_mica_active());
                CHECK(!treeA.tint_visual().IsVisible());
            }
        }

        // 3b. WinUI 3 Acrylic: Backdrop + GaussianBlur(22 default / clamp(blur*1.4,16,24)) + LinearTransfer + Composite(Tint) + static 2% noise
        {
            VisualUpdateParams vp = make_vp(MaterialKind::Acrylic);
            vp.tintColor = winrt::Windows::UI::Color{ 38, 44, 44, 44 };
            vp.tintOpacity = 0.15f;
            vp.luminosityOpacity = 0.96f;
            vp.noiseOpacity = 0.02f;
            vp.strokeOpacity = 0.12f;
            vp.minBackgroundY = 0.0f;
            vp.maxBackgroundY = 0.165f;
            treeA.update(vp);
            CHECK(treeA.acrylic_effect_ready());
            CHECK(std::fabs(treeA.last_applied_blur_std_dev() - 22.0f) < 0.01f);
            CHECK(treeA.backdrop_visual().IsVisible());
            CHECK(!treeA.tint_visual().IsVisible());
            CHECK(treeA.noise_visual().IsVisible());
            CHECK(std::fabs(treeA.noise_visual().Opacity() - 0.02f) < 0.002f);
            CHECK(treeA.noise_visual().ImplicitAnimations() == nullptr);
            CHECK(!treeA.body_visual().IsVisible());
            CHECK(treeA.rim_visual().IsVisible());
            CHECK(!treeA.native_mica_active());

            vp.blurDips = 16.0f;
            treeA.update(vp);
            CHECK(std::fabs(treeA.last_applied_blur_std_dev() - 22.4f) < 0.01f);
        }

        // 3c. WinUI 3 Blur: Backdrop + GaussianBlur(11 default / clamp(blur*0.9,8,12)) + LinearTransfer + Composite(Tint), zero noise, zero body glare
        {
            VisualUpdateParams vp = make_vp(MaterialKind::WindowsBlur);
            vp.tintColor = winrt::Windows::UI::Color{ 46, 32, 36, 42 };
            vp.tintOpacity = 0.18f;
            vp.luminosityOpacity = 0.0f;
            vp.noiseOpacity = 0.0f;
            vp.strokeOpacity = 0.10f;
            vp.minBackgroundY = 0.0f;
            vp.maxBackgroundY = 0.165f;
            treeA.update(vp);
            CHECK(treeA.blur_effect_ready());
            CHECK(std::fabs(treeA.last_applied_blur_std_dev() - 11.0f) < 0.01f);
            CHECK(treeA.backdrop_visual().IsVisible());
            CHECK(!treeA.tint_visual().IsVisible());
            CHECK(!treeA.noise_visual().IsVisible());
            CHECK(!treeA.body_visual().IsVisible());
            CHECK(treeA.rim_visual().IsVisible());
            CHECK(!treeA.native_mica_active());
        }

        // 3d. Liquid Glass T1 (light mode with adaptive stroke): GaussianBlur(clamp(blur*1.4, 2, 16)) + Lin + Composite(Tint) + local per-endcap + inner arc, zero noise
        {
            VisualUpdateParams vp = make_vp(MaterialKind::LiquidGlassIos26);
            vp.tintColor = winrt::Windows::UI::Color{ 46, 229, 239, 247 };
            vp.tintOpacity = 0.18f;
            vp.luminosityOpacity = 0.25f;
            vp.noiseOpacity = 0.0f;
            vp.blurDips = 4.5f;
            vp.strokeColor = winrt::Windows::UI::Color{ 76, 82, 92, 108 };
            vp.strokeOpacity = 0.30f;
            vp.appearanceFlags = kAppearanceLight | kAppearanceAdaptive;
            vp.minBackgroundY = 0.195f;
            vp.maxBackgroundY = 1.0f;
            treeA.update(vp);
            CHECK(treeA.acrylic_effect_ready());
            CHECK(std::fabs(treeA.last_applied_blur_std_dev() - 6.3f) < 0.05f);
            CHECK(treeA.backdrop_visual().IsVisible());
            CHECK(!treeA.tint_visual().IsVisible());
            CHECK(!treeA.noise_visual().IsVisible());
            CHECK(treeA.body_visual().IsVisible());
            CHECK(treeA.body_shape_count() == clips.size() * 3u);
            CHECK(treeA.rim_visual().IsVisible());
            CHECK(treeA.rim_shape_count() == clips.size() * 5u);
        }

        // 3e. T2 external surface must strictly hide ALL T1 backdrop/noise/tint/body/rim/shadow while keeping clip
        {
            winrt::Windows::UI::Composition::ICompositionSurface dummyExtSurf{ nullptr };
            winrt::Windows::UI::Composition::CompositionGraphicsDevice testGfxDev{ nullptr };
            if (auto compInterop = compositor.try_as<ABI::Windows::UI::Composition::ICompositorInterop>()) {
                HMODULE hD3d = GetModuleHandleW(L"d3d11.dll");
                if (!hD3d) hD3d = LoadLibraryW(L"d3d11.dll");
                auto pCreateDev = hD3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(hD3d, "D3D11CreateDevice")) : nullptr;
                if (pCreateDev) {
                    winrt::com_ptr<ID3D11Device> d3dDev;
                    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
                    if (FAILED(pCreateDev(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3dDev.put(), &fl, nullptr))) {
                        pCreateDev(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, d3dDev.put(), &fl, nullptr);
                    }
                    if (d3dDev) {
                        auto dxgi = d3dDev.try_as<IDXGIDevice>();
                        winrt::com_ptr<ID2D1Device> d2dDev;
                        if (dxgi && SUCCEEDED(D2D1CreateDevice(dxgi.get(), nullptr, d2dDev.put()))) {
                            winrt::com_ptr<ABI::Windows::UI::Composition::ICompositionGraphicsDevice> abiGfx;
                            if (SUCCEEDED(compInterop->CreateGraphicsDevice(d2dDev.get(), abiGfx.put())) && abiGfx) {
                                testGfxDev = abiGfx.as<winrt::Windows::UI::Composition::CompositionGraphicsDevice>();
                                auto drawSurf = testGfxDev.CreateDrawingSurface(
                                    winrt::Windows::Foundation::Size{ 64.0f, 16.0f },
                                    winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                                    winrt::Windows::Graphics::DirectX::DirectXAlphaMode::Premultiplied);
                                dummyExtSurf = drawSurf.try_as<winrt::Windows::UI::Composition::ICompositionSurface>();
                            }
                        }
                    }
                }
            }
            CHECK(dummyExtSurf != nullptr);
            if (dummyExtSurf) {
                VisualUpdateParams vp = make_vp(MaterialKind::LiquidGlassIos26);
                vp.useExternalSurface = true;
                vp.externalSurface = dummyExtSurf;
                treeA.update(vp);
                CHECK(treeA.external_visual().IsVisible());
                CHECK(!treeA.backdrop_visual().IsVisible());
                CHECK(!treeA.noise_visual().IsVisible());
                CHECK(!treeA.tint_visual().IsVisible());
                CHECK(!treeA.body_visual().IsVisible());
                CHECK(!treeA.rim_visual().IsVisible());
                CHECK(!treeA.shadow_visual().IsVisible());
                CHECK(treeA.glass_visual().Clip() != nullptr);
                CHECK(!treeA.native_mica_active());
            }
        }

        // 3f. Opaque HighContrast & Disabled states must turn off backdrop/noise cleanly
        {
            VisualUpdateParams vp = make_vp(MaterialKind::Acrylic);
            vp.noiseOpacity = 0.02f;
            vp.appearanceFlags = kAppearanceHighContrast;
            vp.tintOpacity = 1.0f;
            treeA.update(vp);
            CHECK(!treeA.backdrop_visual().IsVisible());
            CHECK(!treeA.noise_visual().IsVisible());
            CHECK(treeA.tint_visual().IsVisible());
            CHECK(treeA.rim_visual().IsVisible());

            vp.appearanceFlags = kAppearanceDisabled;
            treeA.update(vp);
            CHECK(!treeA.external_visual().IsVisible());
            CHECK(!treeA.backdrop_visual().IsVisible());
            CHECK(!treeA.noise_visual().IsVisible());
            CHECK(!treeA.tint_visual().IsVisible());
            CHECK(!treeA.rim_visual().IsVisible());
        }

        // 3g. Wave 3B.1 e1_lin_anim contrast clamping (minBackgroundY / maxBackgroundY) & T1 Liquid Orbs vs Capsules
        {
            auto eval_bg_luma = [](float bg, float yInt, float slope, winrt::Windows::UI::Color t, float op) {
                const float lin = std::clamp(yInt + slope * bg, 0.0f, 1.0f);
                const float a = static_cast<float>(std::lround(std::clamp(op, 0.0f, 1.0f) * 255.0f)) / 255.0f;
                auto to_lin = [](float c) {
                    c = std::clamp(c, 0.0f, 1.0f);
                    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
                };
                const float cR = (t.R / 255.0f) * a + lin * (1.0f - a);
                const float cG = (t.G / 255.0f) * a + lin * (1.0f - a);
                const float cB = (t.B / 255.0f) * a + lin * (1.0f - a);
                return 0.2126f * to_lin(cR) + 0.7152f * to_lin(cG) + 0.0722f * to_lin(cB);
            };
            auto eval_bg_gray255 = [](float bg, float yInt, float slope, uint8_t t8, float op) {
                const float lin = std::clamp(yInt + slope * bg, 0.0f, 1.0f);
                const float a = static_cast<float>(std::lround(std::clamp(op, 0.0f, 1.0f) * 255.0f)) / 255.0f;
                return ((t8 / 255.0f) * a + lin * (1.0f - a)) * 255.0f;
            };

            // Dark Mica & MicaAlt black-point separation and #FFF <= 0.165 contrast ceiling
            VisualUpdateParams vpMica = make_vp(MaterialKind::MicaEmulated);
            vpMica.tintColor = winrt::Windows::UI::Color{ 204, 32, 32, 32 };
            vpMica.tintOpacity = 0.80f;
            vpMica.minBackgroundY = 0.0f;
            vpMica.maxBackgroundY = 0.165f;
            treeA.update(vpMica);
            const float micaBlack = eval_bg_gray255(0.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), 32, 0.80f);
            const float micaWhiteY = eval_bg_luma(1.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), vpMica.tintColor, 0.80f);
            CHECK(micaBlack >= 28.0f && micaBlack <= 36.0f);
            CHECK(micaWhiteY <= 0.1655f);

            VisualUpdateParams vpMicaAlt = make_vp(MaterialKind::MicaAltEmulated);
            vpMicaAlt.tintColor = winrt::Windows::UI::Color{ 140, 10, 10, 10 };
            vpMicaAlt.tintOpacity = 0.55f;
            vpMicaAlt.minBackgroundY = 0.0f;
            vpMicaAlt.maxBackgroundY = 0.165f;
            treeA.update(vpMicaAlt);
            const float micaAltBlack = eval_bg_gray255(0.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), 10, 0.55f);
            const float micaAltWhiteY = eval_bg_luma(1.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), vpMicaAlt.tintColor, 0.55f);
            CHECK(micaAltBlack >= 17.0f && micaAltBlack <= 25.0f);
            CHECK(micaAltBlack < micaBlack - 4.0f);
            CHECK(micaAltWhiteY <= 0.1655f);

            // Dark Acrylic black/white bounds + custom bright tint maxBackgroundY clamp forwarding
            VisualUpdateParams vpAcr = make_vp(MaterialKind::Acrylic);
            vpAcr.tintColor = winrt::Windows::UI::Color{ 38, 44, 44, 44 };
            vpAcr.tintOpacity = 0.15f;
            vpAcr.noiseOpacity = 0.02f;
            vpAcr.minBackgroundY = 0.0f;
            vpAcr.maxBackgroundY = 0.165f;
            treeA.update(vpAcr);
            const float acrBlack = eval_bg_gray255(0.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), 44, 0.15f);
            const float acrWhiteY = eval_bg_luma(1.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), vpAcr.tintColor, 0.15f);
            CHECK(acrBlack >= 34.0f && acrBlack <= 48.0f);
            CHECK(acrWhiteY <= 0.151f); // 0.165 - 0.015 noise headroom

            vpAcr.tintColor = winrt::Windows::UI::Color{ 64, 180, 180, 180 };
            vpAcr.tintOpacity = 0.25f;
            vpAcr.noiseOpacity = 0.0f;
            vpAcr.maxBackgroundY = 0.080f;
            treeA.update(vpAcr);
            const float clampedWhiteY = eval_bg_luma(1.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), vpAcr.tintColor, 0.25f);
            CHECK(clampedWhiteY <= 0.081f);

            // Light Liquid 0% minBackgroundY clamp forwarding
            VisualUpdateParams vpLight = make_vp(MaterialKind::LiquidGlassIos26);
            vpLight.appearanceFlags = kAppearanceLight;
            vpLight.tintColor = winrt::Windows::UI::Color{ 20, 229, 239, 247 };
            vpLight.tintOpacity = 0.08f;
            vpLight.blurDips = 1.2f;
            vpLight.minBackgroundY = 0.195f;
            vpLight.maxBackgroundY = 1.0f;
            treeA.update(vpLight);
            const float lightBlackY1 = eval_bg_luma(0.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), vpLight.tintColor, 0.08f);
            CHECK(lightBlackY1 >= 0.1945f);

            vpLight.minBackgroundY = 0.300f;
            treeA.update(vpLight);
            const float lightBlackY2 = eval_bg_luma(0.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), vpLight.tintColor, 0.08f);
            CHECK(lightBlackY2 >= 0.2995f);

            // T1 Liquid Orbs vs Elongated Capsules shape structures (local endcaps + opposite inner arc)
            VisualUpdateParams vpOrb = make_vp(MaterialKind::LiquidGlassIos26);
            vpOrb.clipRects = { { 10.0f, 5.0f, 38.0f, 38.0f, 19.0f, 2.0f } };
            vpOrb.blurDips = 2.0f;
            vpOrb.tintOpacity = 0.12f;
            vpOrb.minBackgroundY = 0.0f;
            vpOrb.maxBackgroundY = 0.165f;
            treeA.update(vpOrb);
            CHECK(treeA.body_shape_count() == 2u);
            CHECK(treeA.rim_shape_count() == 3u); // outer 1px + twin-pole rim (0.80 secondary) + inner opposite arc

            VisualUpdateParams vpCap = vpOrb;
            vpCap.clipRects = { { 10.0f, 4.0f, 420.0f, 40.0f, 20.0f, 3.8f } };
            treeA.update(vpCap);
            CHECK(treeA.body_shape_count() == 3u); // damped volume + pri endcap + sec endcap radial spotlights
            CHECK(treeA.rim_shape_count() == 5u);  // outer 1px + baseline + pri endcap + sec endcap + inner opposite arc
        }

        treeA.reset();
        treeB.reset();
    }
}

void test_fitcheck_settle_window() {
    std::printf("--- test_fitcheck_settle_window (Wave 4.0/4.1B n=5 & content slide-in settle) ---\n");

    FitSettleState st{};
    FitSettleDecision dec{};

    // (a) Initial n=4 baseline settles after >= 3 matching ticks AND >= kFitSettleMinElapsedMs (600 ms)
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 4u, true, 100ull, "c3:5,631,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh && dec.refreshDelayMs == kFitSettleRefreshDelayMs);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 4u, false, 160ull, "c3:5,631,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 4u, false, 220ull, "c3:5,631,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh); // 3 stable ticks, but elapsed 120 < 600 ms
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 4u, false, 520ull, "c3:5,631,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh); // 420 < 600 ms
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 4u, false, 700ull, "c3:5,631,38,38" });
    CHECK(dec.readyForFitcheck && !dec.needRefresh);

    // (b) n=4 -> n=5 chrome spawn (same configRev & mode, shapeCount changes 4 -> 5):
    // Early tick holding -7 must NOT fire premature viol=1;
    // once entrance animation completes and settles at [5,678] for >= 3 ticks & >= 600 ms, FITCHECK runs clean.
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, true, 1000ull, "c3:-7,678,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh && dec.refreshDelayMs == 60u);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, false, 1062ull, "c3:-7,678,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, false, 1122ull, "c3:-7,678,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, false, 1200ull, "c3:1,678,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, false, 1260ull, "c3:5,678,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, false, 1320ull, "c3:5,678,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, false, 1600ull, "c3:5,678,38,38" });
    CHECK(dec.readyForFitcheck && !dec.needRefresh);
    CHECK(st.lastBoxSig == "c3:5,678,38,38");

    // Repeated steady tick remains immediate without extra timer churn
    dec = evaluate_fitcheck_settle(st, FitSettleInput{ 1u, 3u, 5u, false, 5000ull, "c3:5,678,38,38" });
    CHECK(dec.readyForFitcheck && !dec.needRefresh);

    // (b2) Islands (m=2) TaskListButton spawn: me.chrome sits fixed at x=5 while me.content slides
    // from x=-2 -> 4 -> 10 -> 12 across >400 ms, plus content-only elements without chrome are still tracked.
    auto make_m2_sig = [](float contentX) {
        std::vector<MeasuredElement> elems;
        MeasuredElement btn{};
        btn.kind = TaskbarElementKind::AppButton;
        btn.chrome = Box{ 5.0f, 678.0f, 38.0f, 38.0f };
        btn.content = Box{ contentX, 684.0f, 24.0f, 24.0f };
        elems.push_back(btn);

        MeasuredElement clk{};
        clk.kind = TaskbarElementKind::Clock;
        clk.content = Box{ 8.0f, 1360.0f, 32.0f, 28.0f };
        elems.push_back(clk);

        MeasuredElement sd{};
        sd.kind = TaskbarElementKind::ShowDesktop;
        sd.chrome = Box{ 0.0f, 1430.0f, 48.0f, 10.0f };
        sd.content = Box{ 0.0f, 1430.0f, 48.0f, 10.0f };
        elems.push_back(sd);

        std::string sig;
        append_fit_elements_sig(sig, elems, TaskbarElementKind::ShowDesktop);
        return sig;
    };
    const std::string sigInit = make_m2_sig(-2.0f);
    const std::string sigMid1 = make_m2_sig(4.0f);
    const std::string sigMid2 = make_m2_sig(10.0f);
    const std::string sigFinal = make_m2_sig(12.0f);
    CHECK(sigInit != sigFinal);
    CHECK(sigInit.find("n8:8,1360,32,28;") != std::string::npos);
    CHECK(sigInit.find("1430") == std::string::npos);

    FitSettleState stContent{};
    dec = evaluate_fitcheck_settle(stContent, FitSettleInput{ 4u, 2u, 3u, true, 2000ull, sigInit });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    for (int step = 1; step <= 7; ++step) {
        dec = evaluate_fitcheck_settle(
            stContent, FitSettleInput{ 4u, 2u, 3u, false, 2000ull + static_cast<uint64_t>(step * 60), sigInit });
        CHECK(!dec.readyForFitcheck && dec.needRefresh); // Holds through +420 ms past the 394-403 ms window
    }
    dec = evaluate_fitcheck_settle(stContent, FitSettleInput{ 4u, 2u, 3u, false, 2480ull, sigMid1 });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(stContent, FitSettleInput{ 4u, 2u, 3u, false, 2540ull, sigMid2 });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    dec = evaluate_fitcheck_settle(stContent, FitSettleInput{ 4u, 2u, 3u, false, 2600ull, sigFinal });
    CHECK(!dec.readyForFitcheck && dec.needRefresh); // stableTicks=1
    dec = evaluate_fitcheck_settle(stContent, FitSettleInput{ 4u, 2u, 3u, false, 2660ull, sigFinal });
    CHECK(!dec.readyForFitcheck && dec.needRefresh); // stableTicks=2
    dec = evaluate_fitcheck_settle(stContent, FitSettleInput{ 4u, 2u, 3u, false, 2720ull, sigFinal });
    CHECK(dec.readyForFitcheck && !dec.needRefresh);  // stableTicks=3 & elapsed=720 >= 600
    CHECK(stContent.lastBoxSig == sigFinal);

    // (c1) Genuine static misalignment still triggers readyForFitcheck = true after bounded settle
    FitSettleState stBad{};
    dec = evaluate_fitcheck_settle(stBad, FitSettleInput{ 2u, 3u, 5u, false, 2000ull, "c3:-7,678,38,38" });
    CHECK(!dec.readyForFitcheck);
    for (int step = 1; step <= 9; ++step) {
        dec = evaluate_fitcheck_settle(
            stBad, FitSettleInput{ 2u, 3u, 5u, false, 2000ull + static_cast<uint64_t>(step * 60), "c3:-7,678,38,38" });
        CHECK(!dec.readyForFitcheck && dec.needRefresh);
    }
    dec = evaluate_fitcheck_settle(stBad, FitSettleInput{ 2u, 3u, 5u, false, 2600ull, "c3:-7,678,38,38" });
    CHECK(dec.readyForFitcheck && !dec.needRefresh);

    // (c2) Genuine oscillating misalignment exhausts max retries and still forces FITCHECK evaluation
    FitSettleState stJitter{};
    dec = evaluate_fitcheck_settle(stJitter, FitSettleInput{ 3u, 3u, 5u, false, 3000ull, "c3:-7,678,38,38" });
    CHECK(!dec.readyForFitcheck && dec.needRefresh);
    for (int r = 0; r < static_cast<int>(kFitSettleMaxRetries); ++r) {
        const std::string sig = (r % 2 == 0) ? "c3:-6,678,38,38" : "c3:-7,678,38,38";
        dec = evaluate_fitcheck_settle(
            stJitter, FitSettleInput{ 3u, 3u, 5u, false, 3060ull + static_cast<uint64_t>(r * 60), sig });
        CHECK(!dec.readyForFitcheck && dec.needRefresh);
    }
    dec = evaluate_fitcheck_settle(stJitter, FitSettleInput{ 3u, 3u, 5u, false, 4000ull, "c3:-6,678,38,38" });
    CHECK(dec.readyForFitcheck && !dec.needRefresh);
}

void test_fix4_appearance_epoch_cache() {
    std::printf("--- test_fix4_appearance_epoch_cache ---\n");
    auto makePayload = [](uint32_t monitorKey, uint64_t epoch, uint64_t serial) {
        RoundlyMonitorAppearancePayload p{};
        p.version = kAppearancePayloadVersion;
        p.sizeBytes = sizeof(RoundlyMonitorAppearancePayload);
        p.daemonEpoch = epoch;
        p.serial = serial;
        p.configRevision = 1u;
        p.analysis.version = kAppearancePayloadVersion;
        p.analysis.sizeBytes = sizeof(RoundlyWallpaperAnalysisPayload);
        p.analysis.monitorKey = monitorKey;
        return p;
    };

    // T13: new epoch for monitor A must not leave stale monitor B payload from old epoch.
    TapAppearanceEpochCache cache;
    CHECK(cache.offer(makePayload(1001u, 1000ull, 1ull)) == TapAppearanceEpochCache::OfferResult::AcceptedNewEpoch);
    CHECK(cache.offer(makePayload(1002u, 1000ull, 2ull)) == TapAppearanceEpochCache::OfferResult::Accepted);
    CHECK(cache.payload_count() == 2u);
    CHECK(cache.find(1001u) != nullptr && cache.find(1001u)->serial == 1ull);
    CHECK(cache.find(1002u) != nullptr && cache.find(1002u)->serial == 2ull);
    // New daemon epoch arrives only for monitor A: old B payload must be dropped atomically.
    CHECK(cache.offer(makePayload(1001u, 2000ull, 1ull)) == TapAppearanceEpochCache::OfferResult::AcceptedNewEpoch);
    CHECK(cache.max_daemon_epoch() == 2000ull);
    CHECK(cache.payload_count() == 1u);
    CHECK(cache.find(1001u) != nullptr && cache.find(1001u)->daemonEpoch == 2000ull);
    CHECK(cache.find(1002u) == nullptr);
    CHECK(cache.watermark_count() == 1u);
    // Stale old-epoch payload rejected after new epoch.
    CHECK(cache.offer(makePayload(1002u, 1000ull, 99ull)) == TapAppearanceEpochCache::OfferResult::Rejected);

    // T14: Reset within same epoch clears payloads but keeps serial watermark protection.
    TapAppearanceEpochCache resetCache;
    CHECK(resetCache.offer(makePayload(2001u, 3000ull, 5ull)) == TapAppearanceEpochCache::OfferResult::AcceptedNewEpoch);
    CHECK(resetCache.offer(makePayload(2002u, 3000ull, 6ull)) == TapAppearanceEpochCache::OfferResult::Accepted);
    resetCache.clear_payloads_keep_watermarks();
    CHECK(resetCache.payload_count() == 0u);
    CHECK(resetCache.watermark_count() == 2u);
    CHECK(resetCache.max_daemon_epoch() == 3000ull);
    // Replayed stale serial after Reset is still rejected.
    CHECK(resetCache.offer(makePayload(2001u, 3000ull, 5ull)) == TapAppearanceEpochCache::OfferResult::Rejected);
    CHECK(resetCache.offer(makePayload(2002u, 3000ull, 6ull)) == TapAppearanceEpochCache::OfferResult::Rejected);
    // New serial after Reset accepted in same epoch.
    CHECK(resetCache.offer(makePayload(2001u, 3000ull, 7ull)) == TapAppearanceEpochCache::OfferResult::Accepted);
    CHECK(resetCache.find(2001u) != nullptr && resetCache.find(2001u)->serial == 7ull);
    // Full session teardown clears watermarks so a fresh attach starts clean.
    resetCache.clear_all();
    CHECK(resetCache.payload_count() == 0u);
    CHECK(resetCache.watermark_count() == 0u);
    CHECK(resetCache.max_daemon_epoch() == 0ull);
    CHECK(resetCache.offer(makePayload(2001u, 3000ull, 1ull)) == TapAppearanceEpochCache::OfferResult::AcceptedNewEpoch);
}

void test_fix7_tapdump_identifier_privacy() {
    std::printf("--- test_fix7_tapdump_identifier_privacy ---\n");
    const std::wstring privateName = L"C:\\Users\\SecretDevUser\\Documents\\contract.docx";
    const std::wstring cyrillic = L"Личный документ";
    const std::wstring spaced = L"Quarterly report final";
    const std::string nameId = roundly::tap::debug_identifier(privateName);
    CHECK(nameId.rfind("id=", 0) == 0 && nameId.size() == 19);
    CHECK(nameId.find("SecretDevUser") == std::string::npos);
    CHECK(nameId.find("contract") == std::string::npos);
    CHECK(nameId.find('\\') == std::string::npos);
    CHECK(nameId == roundly::tap::debug_identifier(privateName));
    CHECK(nameId != roundly::tap::debug_identifier(cyrillic));
    CHECK(roundly::tap::debug_identifier(cyrillic).find('?') == std::string::npos);
    CHECK(roundly::tap::debug_identifier(spaced).find("Quarterly") == std::string::npos);
    CHECK(roundly::tap::debug_identifier(L"") == "<empty>");
}

// =============================================================================
// v1.2 stream A (anim-sync): trace, geometry store, reveal/removal,
// compensation, first-frame check, HRGN guard, FITCHECK extension
// =============================================================================
void test_anim_sync_contracts() {
    std::printf("--- test_anim_sync_contracts (trace privacy, instance identity, reveal/removal, compensation, HRGN guard) ---\n");

    // 1. Transition trace contract: fixed-size ring, privacy, local flags, IDs
    {
        static_assert(sizeof(roundly::TransitionTraceEvent) == 32, "trace event size");
        roundly::transition_trace().clear();
        CHECK(roundly::transition_trace().size() == 0);
        CHECK(roundly::transition_trace().dropped() == 0);

        const uint64_t id1 = roundly::next_transition_id();
        const uint64_t id2 = roundly::next_transition_id();
        CHECK(id2 == id1 + 1ull);

        for (int i = 0; i < static_cast<int>(roundly::kTransitionTraceCapacity) + 44; ++i) {
            roundly::transition_trace().record(
                roundly::TransitionStage::SolverTarget,
                1000u + static_cast<uint32_t>(i % 7),
                static_cast<uint32_t>(i),
                id1,
                100000ull + static_cast<uint64_t>(i),
                static_cast<float>(i),
                roundly::kTraceFlagLocal);
        }
        CHECK(roundly::transition_trace().size() == roundly::kTransitionTraceCapacity);
        CHECK(roundly::transition_trace().dropped() == 44ull);

        std::array<roundly::TransitionTraceEvent, roundly::kTransitionTraceCapacity> snap{};
        const size_t n = roundly::transition_trace().snapshot(snap.data(), snap.size());
        CHECK(n == roundly::kTransitionTraceCapacity);
        CHECK(snap[0].value == 44.0f); // oldest surviving event after overwrite
        CHECK(snap[n - 1].value == 299.0f);
        CHECK(snap[0].qpc < snap[n - 1].qpc);

        const std::string formatted = roundly::transition_trace().format_all();
        CHECK(formatted.find("stage=solver") != std::string::npos);
        CHECK(formatted.find("mon=") != std::string::npos);
        CHECK(formatted.find("tid=") != std::string::npos);
        CHECK(formatted.find("qpc=") != std::string::npos);
        // Privacy: no HWND/pointer hex, no window/app text, no wide strings.
        CHECK(formatted.find("0x") == std::string::npos);
        CHECK(formatted.find("hwnd") == std::string::npos);
        CHECK(formatted.find("HWND") == std::string::npos);
        CHECK(formatted.find("title") == std::string::npos);
        CHECK(formatted.find("Explorer") == std::string::npos);

        CHECK(roundly::transition_stage_is_local(roundly::TransitionStage::SolverTarget));
        CHECK(roundly::transition_stage_is_local(roundly::TransitionStage::HrgnApplied));
        CHECK(!roundly::transition_stage_is_local(roundly::TransitionStage::RenderPresent));
        CHECK(std::string(roundly::transition_stage_name(roundly::TransitionStage::RemoveFade)) == "remove_fade");
        CHECK(std::string(roundly::transition_stage_name(roundly::TransitionStage::Count)) == "unknown");

        const std::string tail = roundly::transition_trace().format_tail(4);
        size_t lines = 0;
        for (char c : tail) if (c == '\n') ++lines;
        CHECK(lines == 4u);

        // Thread-safe bounded recording
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([t, id2]() {
                for (int i = 0; i < 50; ++i) {
                    roundly::transition_trace().record(
                        roundly::TransitionStage::LocalXamlMutation,
                        static_cast<uint32_t>(t), static_cast<uint32_t>(i), id2,
                        static_cast<uint64_t>(i), 0.0f, roundly::kTraceFlagLocal);
                }
            });
        }
        for (auto& th : threads) th.join();
        CHECK(roundly::transition_trace().size() == roundly::kTransitionTraceCapacity);
        CHECK(roundly::transition_trace().dropped() == 44ull + 200ull);
        roundly::transition_trace().clear();
        CHECK(roundly::transition_trace().size() == 0 && roundly::transition_trace().dropped() == 0);
    }

    // 2. GeometryStore: previous/current/target, handle reuse, removal outline, root/HWND isolation
    {
        auto make_el = [](uint64_t h, uint32_t role, uint64_t fp, float x) {
            anim_sync::ElementFrameInput fi{};
            fi.handle = h;
            fi.role = role;
            fi.fingerprint = fp;
            fi.measured = anim_sync::RectF{ x, 4.0f, 44.0f, 40.0f };
            fi.chrome = fi.measured;
            fi.content = anim_sync::RectF{ x + 10.0f, 12.0f, 24.0f, 24.0f };
            fi.visible = true;
            fi.validContentBox = true;
            fi.glyphVisible = true;
            return fi;
        };
        anim_sync::GeometryStore gs;
        const auto el11 = make_el(11, 1, 0x1111ull, 620.0f);
        const auto el12 = make_el(12, 3, 0x2222ull, 672.0f);
        gs.update_root(100, 0xAAA, 1, { el11, el12 }, 0);
        const auto* r11 = gs.find(100, 11);
        CHECK(r11 != nullptr && r11->token != 0 && r11->instanceGeneration == 0);
        CHECK(r11 && !r11->hasPrevious && r11->newInstance && r11->target.x == 620.0f);
        const uint64_t token11 = r11 ? r11->token : 0;
        const uint64_t token12 = gs.find(100, 12) ? gs.find(100, 12)->token : 0;
        CHECK(token11 != token12); // per-instance token, not groupId

        // Same instance moved 620 -> 622: previous/current/target recorded, token stable
        auto el11b = el11; el11b.measured.x = 622.0f;
        gs.update_root(100, 0xAAA, 2, { el11b, el12 }, 100);
        r11 = gs.find(100, 11);
        CHECK(r11 && r11->token == token11 && r11->instanceGeneration == 0);
        CHECK(r11 && r11->hasPrevious && !r11->newInstance);
        CHECK(r11 && r11->previous.x == 620.0f && r11->current.x == 622.0f && r11->target.x == 622.0f);

        // Handle reuse with different XAML identity (recycled TaskListButton): new instance, no stale previous
        auto el11Recycled = make_el(11, 3, 0x9999ull, 500.0f);
        gs.update_root(100, 0xAAA, 3, { el11Recycled, el12 }, 200);
        r11 = gs.find(100, 11);
        CHECK(r11 && r11->token != token11 && r11->instanceGeneration == 1);
        CHECK(r11 && !r11->hasPrevious && r11->previous.w == 0.0f && r11->target.x == 500.0f);
        CHECK(gs.recycle_count() >= 1ull);

        // Role change on same handle also invalidates instance
        const uint64_t tokenRecycled = r11 ? r11->token : 0;
        auto el11Role = make_el(11, 1, 0x9999ull, 510.0f);
        gs.update_root(100, 0xAAA, 4, { el11Role, el12 }, 250);
        r11 = gs.find(100, 11);
        CHECK(r11 && r11->token != tokenRecycled && r11->instanceGeneration == 2);

        // Absence -> numeric removal outline for 90 ms only, no hit-test data
        const uint64_t tokenBeforeRemove = r11 ? r11->token : 0;
        gs.update_root(100, 0xAAA, 5, { el12 }, 300);
        CHECK(gs.find(100, 11) != nullptr);
        auto outlines = gs.removal_outlines(300);
        CHECK(outlines.size() == 1u);
        if (!outlines.empty()) {
            CHECK(outlines[0].token == tokenBeforeRemove);
            CHECK(outlines[0].opacity == 1.0f && outlines[0].remainingMs == anim_sync::kRemovalOutlineMs);
        }
        outlines = gs.removal_outlines(345);
        CHECK(outlines.size() == 1u);
        if (!outlines.empty()) {
            CHECK(std::fabs(outlines[0].opacity - 0.5f) <= 0.02f);
            CHECK(outlines[0].remainingMs == 45ull);
        }
        outlines = gs.removal_outlines(391);
        CHECK(outlines.empty());
        gs.prune(391);
        CHECK(gs.find(100, 11) == nullptr); // pruned after outline window

        // Reappearing same handle after removal is a fresh instance
        gs.update_root(100, 0xAAA, 6, { el11Role, el12 }, 500);
        r11 = gs.find(100, 11);
        CHECK(r11 && r11->token != tokenBeforeRemove && r11->newInstance && !r11->hasPrevious);

        // Explicit XAML Remove marks removal before next layout pass
        gs.note_removed(11, 600);
        CHECK(gs.find(100, 11) && gs.find(100, 11)->removing && !gs.find(100, 11)->present);
        outlines = gs.removal_outlines(620);
        CHECK(outlines.size() == 1u);

        // HWND/root rebind invalidates the root record set
        const uint64_t token12Before = gs.find(100, 12) ? gs.find(100, 12)->token : 0;
        gs.update_root(100, 0xBBB, 7, { el12 }, 700);
        CHECK(gs.find(100, 12) && gs.find(100, 12)->token != token12Before);
        CHECK(gs.find(100, 11) == nullptr);

        // Detach / root removal
        gs.invalidate_root(100);
        CHECK(gs.size() == 0);

        // 423 -> 425 -> 427 -> 423 repetition: token stable, target follows, no drift
        float xs[4] = { 423.0f, 425.0f, 427.0f, 423.0f };
        uint64_t seqToken = 0;
        uint64_t t = 1000;
        for (int i = 0; i < 4; ++i) {
            auto e = make_el(21, 3, 0x3333ull, xs[i]);
            gs.update_root(200, 0xCCC, static_cast<uint32_t>(i + 1), { e }, t + static_cast<uint64_t>(i) * 60);
            const auto* rec = gs.find(200, 21);
            CHECK(rec != nullptr);
            if (i == 0) seqToken = rec->token;
            CHECK(rec && rec->token == seqToken && rec->instanceGeneration == 0);
            CHECK(rec && rec->target.x == xs[i]);
        }
        const auto* finalRec = gs.find(200, 21);
        CHECK(finalRec && finalRec->previous.x == 427.0f && finalRec->target.x == 423.0f);
        gs.invalidate_all();
        CHECK(gs.size() == 0);

        // Bound: never grows past kMaxGeometryRecords
        std::vector<anim_sync::ElementFrameInput> many;
        many.reserve(600);
        for (uint64_t h = 1; h <= 600; ++h) many.push_back(make_el(h, 3, h, 10.0f + static_cast<float>(h)));
        gs.update_root(300, 0xDDD, 1, many, 0);
        CHECK(gs.size() <= anim_sync::kMaxGeometryRecords);
        gs.invalidate_all();
    }

    // 3. RevealTracker: reserve immediately, reveal on content-box+glyph, neutral timeout, removal outline
    {
        anim_sync::RevealInput in{};
        anim_sync::RevealTracker rt;
        in.isNew = true;
        in.nowMs = 1000;
        in.validContentBox = false;
        in.glyph = anim_sync::GlyphVisibility::Unknown;
        auto d = rt.evaluate(in);
        CHECK(d.reserveSpace && d.mode == anim_sync::BackingMode::Hidden && !d.hitTestActive);

        // Valid content-box, unknown glyph -> neutral common backing <= 120 ms
        in.nowMs = 1010;
        in.validContentBox = true;
        d = rt.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::NeutralCommon && d.opacity == 1.0f && !d.hitTestActive);
        in.nowMs = 1120; // 110 ms after neutral start
        d = rt.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::NeutralCommon && !d.timedOut);
        in.nowMs = 1131; // > 120 ms -> safe static view, no empty active circle
        d = rt.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden && d.timedOut && !d.hitTestActive);

        // Glyph hidden never activates a backing
        anim_sync::RevealTracker rtHidden;
        in = {};
        in.isNew = true;
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Hidden;
        in.nowMs = 2000;
        d = rtHidden.evaluate(in);
        CHECK(d.reserveSpace && d.mode == anim_sync::BackingMode::Hidden && !d.hitTestActive);

        // Visible glyph + valid content-box -> 160 ms fade 0.94 -> 1
        anim_sync::RevealTracker rt2;
        in = {};
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Visible;
        in.nowMs = 3000;
        d = rt2.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Element && d.hitTestActive);
        CHECK(d.opacity == 0.0f && std::fabs(d.scale - 0.94f) <= 1e-4f);
        in.nowMs = 3080;
        d = rt2.evaluate(in);
        const float expectedMid = 1.0f - (1.0f - 0.5f) * (1.0f - 0.5f) * (1.0f - 0.5f);
        CHECK(std::fabs(d.opacity - expectedMid) <= 0.01f);
        CHECK(std::fabs(d.scale - (0.94f + 0.06f * expectedMid)) <= 0.01f);
        in.nowMs = 3160;
        d = rt2.evaluate(in);
        CHECK(std::fabs(d.opacity - 1.0f) <= 1e-4f && std::fabs(d.scale - 1.0f) <= 1e-4f);

        // Suppressed animation (DPI change, reorder, wake, initial bind): static, no replay
        anim_sync::RevealTracker rt3;
        in = {};
        in.isNew = true;
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Unknown;
        in.animationSuppressed = true;
        in.nowMs = 4000;
        d = rt3.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden && !d.hitTestActive);
        in.glyph = anim_sync::GlyphVisibility::Visible;
        d = rt3.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Element && d.opacity == 1.0f && d.scale == 1.0f && d.hitTestActive);
        in.validContentBox = false;
        d = rt3.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden && !d.hitTestActive);

        // Stagger: 20 ms per new element capped at 72 ms
        anim_sync::RevealTracker rt4;
        in = {};
        in.isNew = true;
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Visible;
        in.staggerIndex = 5; // 100 -> capped at 72 ms
        in.nowMs = 5000;
        d = rt4.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden);
        in.nowMs = 5071;
        d = rt4.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden);
        in.nowMs = 5072;
        d = rt4.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Element);
        in.nowMs = 5232;
        d = rt4.evaluate(in);
        CHECK(std::fabs(d.opacity - 1.0f) <= 1e-4f);

        // Removal: numeric outline 90 ms, no hit-test, then hidden
        anim_sync::RevealTracker rt5;
        in = {};
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Visible;
        in.nowMs = 6000;
        d = rt5.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Element && d.hitTestActive);
        in.removing = true;
        in.nowMs = 6100;
        d = rt5.evaluate(in);
        CHECK(!d.reserveSpace && !d.hitTestActive && d.mode == anim_sync::BackingMode::RemovalOutline);
        CHECK(std::fabs(d.opacity - 1.0f) <= 1e-4f);
        in.nowMs = 6145;
        d = rt5.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::RemovalOutline && std::fabs(d.opacity - 0.5f) <= 0.02f);
        in.nowMs = 6191;
        d = rt5.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden && d.timedOut && !d.hitTestActive);
    }

    // 4. First-frame entry check (supplements FITCHECK)
    {
        anim_sync::FirstFrameInput ff{};
        ff.structuralTransition = true;
        ff.emptyActiveCircle = true;
        ff.glyphVisible = false;
        ff.neutralCommonBacking = false;
        auto dec = anim_sync::evaluate_first_frame_entry(ff);
        CHECK(dec.checkRequired && !dec.passed && dec.emptyActiveCircleViolation);

        ff.neutralCommonBacking = true;
        ff.glyphUnknown = true;
        dec = anim_sync::evaluate_first_frame_entry(ff);
        CHECK(dec.passed && !dec.emptyActiveCircleViolation && dec.neutralFallbackUsed);

        ff.glyphVisible = true;
        ff.emptyActiveCircle = false;
        dec = anim_sync::evaluate_first_frame_entry(ff);
        CHECK(dec.passed && !dec.neutralFallbackUsed);

        ff.structuralTransition = false;
        ff.emptyActiveCircle = true;
        dec = anim_sync::evaluate_first_frame_entry(ff);
        CHECK(!dec.checkRequired && dec.passed);

        // A hidden glyph on one token is not masked by a visible neighbor.
        ff = {};
        ff.structuralTransition = true;
        ff.glyphVisible = true;
        ff.emptyActiveCircleViolation = true;
        dec = anim_sync::evaluate_first_frame_entry(ff);
        CHECK(!dec.passed && dec.emptyActiveCircleViolation);
    }

    // 5. CompensationTracker: 190 ms decay, retarget continuity, safety cancels, bounds clamp
    {
        const anim_sync::RectF bounds{ 0.0f, 0.0f, 1920.0f, 48.0f };
        const anim_sync::RectF from{ 620.0f, 0.0f, 48.0f, 48.0f };
        const anim_sync::RectF to{ 640.0f, 0.0f, 48.0f, 48.0f };
        anim_sync::CompensationTracker ct;
        CHECK(ct.duration_ms() == anim_sync::kCompensationDurationMs);
        ct.retarget(from, to, 1000);
        auto s = ct.sample(bounds, true, false, false, false, 1000);
        CHECK(s.active && std::fabs(s.offsetX - (-20.0f)) <= 1e-3f && s.progress == 0.0f);
        s = ct.sample(bounds, true, false, false, false, 1095);
        CHECK(s.active && std::fabs(s.progress - 0.875f) <= 0.01f);
        CHECK(std::fabs(s.offsetX - (-2.5f)) <= 0.05f);
        s = ct.sample(bounds, true, false, false, false, 1190);
        CHECK(!s.active && s.offsetX == 0.0f && s.progress == 1.0f);

        // Retarget mid-flight continues from the current visual position (no jump)
        ct.retarget(from, to, 2000);
        const auto before = ct.sample(bounds, true, false, false, false, 2050);
        const anim_sync::RectF to2{ 660.0f, 0.0f, 48.0f, 48.0f };
        ct.retarget(to, to2, 2050);
        const auto after = ct.sample(bounds, true, false, false, false, 2050);
        CHECK(before.active && after.active);
        CHECK(std::fabs((to.x + before.offsetX) - (to2.x + after.offsetX)) <= 0.01f); // same visual x
        const auto end = ct.sample(bounds, true, false, false, false, 2240);
        CHECK(!end.active && end.offsetX == 0.0f);

        // Repeated 423 -> 425 -> 427 -> 423 targets: continuous, bounded, ends at 423 with zero offset
        anim_sync::CompensationTracker seq;
        float xs[4] = { 423.0f, 425.0f, 427.0f, 423.0f };
        float prevTargetX = xs[0];
        uint64_t now = 3000;
        seq.retarget(anim_sync::RectF{ xs[0], 0.0f, 48.0f, 48.0f }, anim_sync::RectF{ xs[0], 0.0f, 48.0f, 48.0f }, now);
        auto cur = seq.sample(bounds, true, false, false, false, now);
        CHECK(cur.offsetX == 0.0f);
        float lastVisual = xs[0] + cur.offsetX;
        for (int i = 1; i < 4; ++i) {
            now += 40;
            const auto pre = seq.sample(bounds, true, false, false, false, now);
            const float preVisual = prevTargetX + pre.offsetX;
            seq.retarget(anim_sync::RectF{ prevTargetX, 0.0f, 48.0f, 48.0f }, anim_sync::RectF{ xs[i], 0.0f, 48.0f, 48.0f }, now);
            const auto post = seq.sample(bounds, true, false, false, false, now);
            const float postVisual = xs[i] + post.offsetX;
            CHECK(std::fabs(postVisual - preVisual) <= 0.01f);
            CHECK(std::fabs(post.offsetX) <= 32.0f);
            lastVisual = postVisual;
            (void)lastVisual;
            prevTargetX = xs[i];
        }
        const auto settled = seq.sample(bounds, true, false, false, false, now + 300);
        CHECK(!settled.active && settled.offsetX == 0.0f);
        CHECK(prevTargetX == 423.0f);

        // Safety cancels: image/input mismatch, foreign transform, drag, reduced motion
        anim_sync::CompensationTracker c1;
        c1.retarget(from, to, 4000);
        CHECK(!c1.sample(bounds, false, false, false, false, 4050).active);
        c1.retarget(from, to, 4000);
        CHECK(!c1.sample(bounds, true, true, false, false, 4050).active);
        c1.retarget(from, to, 4000);
        CHECK(!c1.sample(bounds, true, false, true, false, 4050).active);
        c1.retarget(from, to, 4000);
        CHECK(!c1.sample(bounds, true, false, false, true, 4050).active);

        // Bounds clamp: compensated visual never leaves interactive bounds
        anim_sync::CompensationTracker c2;
        const anim_sync::RectF narrow{ 0.0f, 0.0f, 650.0f, 48.0f };
        const anim_sync::RectF farFrom{ 680.0f, 0.0f, 48.0f, 48.0f };
        const anim_sync::RectF target{ 620.0f, 0.0f, 48.0f, 48.0f };
        c2.retarget(farFrom, target, 5000);
        auto cs = c2.sample(narrow, true, false, false, false, 5000);
        CHECK(cs.active && cs.clamped);
        CHECK(target.x + cs.offsetX >= narrow.x - 0.01f);
        CHECK(target.x + cs.offsetX + target.w <= narrow.x + narrow.w + 0.01f);

        // Target larger than bounds cancels compensation
        anim_sync::CompensationTracker c3;
        c3.retarget(from, anim_sync::RectF{ 0.0f, 0.0f, 700.0f, 48.0f }, 6000);
        CHECK(!c3.sample(narrow, true, false, false, false, 6050).active);
    }

    // 6. FITCHECK extension: first-frame violation reported after settle, legacy calls unchanged
    {
        FitSettleState st{};
        FitSettleInput in{};
        in.configRev = 7u; in.mode = 3u; in.shapeCount = 5u;
        in.mutatingState = true; in.nowTickMs = 100ull; in.boxSig = "c3:5,678,38,38";
        in.sampleFirstFrame = true; in.firstFrameOk = false;
        auto dec = evaluate_fitcheck_settle(st, in);
        CHECK(!dec.readyForFitcheck && dec.needRefresh);
        in.mutatingState = false;
        for (int step = 1; step <= 10; ++step) {
            in.nowTickMs = 100ull + static_cast<uint64_t>(step) * 60ull;
            dec = evaluate_fitcheck_settle(st, in);
        }
        CHECK(dec.readyForFitcheck && dec.firstFrameViolation);

        FitSettleState st2{};
        FitSettleInput in2{};
        in2.configRev = 8u; in2.mode = 3u; in2.shapeCount = 5u;
        in2.mutatingState = true; in2.nowTickMs = 100ull; in2.boxSig = "c3:5,678,38,38";
        in2.sampleFirstFrame = true; in2.firstFrameOk = true;
        dec = evaluate_fitcheck_settle(st2, in2);
        in2.mutatingState = false;
        for (int step = 1; step <= 10; ++step) {
            in2.nowTickMs = 100ull + static_cast<uint64_t>(step) * 60ull;
            dec = evaluate_fitcheck_settle(st2, in2);
        }
        CHECK(dec.readyForFitcheck && !dec.firstFrameViolation);
    }

    // 6b. FIX-6: measured fit input, indicator limits and drag ownership
    {
        LayoutCalcInput empty{};
        empty.edge = TaskbarEdge::Bottom;
        empty.dpi = 96u;
        empty.widthPx = 1920u;
        empty.heightPx = 48u;
        empty.layout = make_default_layout(LayoutMode::Islands);
        LayoutCalcInput measured = empty;
        MeasuredElement app{};
        app.handle = 12;
        app.kind = TaskbarElementKind::AppButton;
        app.visible = true;
        app.x = 600.0f; app.y = 4.0f; app.w = 40.0f; app.h = 40.0f;
        app.content = { 600.0f, 4.0f, 40.0f, 40.0f };
        MeasuredElement clock{};
        clock.handle = 60;
        clock.kind = TaskbarElementKind::Clock;
        clock.visible = true;
        clock.isText = true;
        clock.x = 1600.0f; clock.y = 4.0f; clock.w = 120.0f; clock.h = 40.0f;
        clock.content = { 1608.0f, 6.0f, 104.0f, 36.0f };
        measured.elements = { app, clock };
        const ChromeFitPlan emptyPlan = RgnCalculator::compute_chrome_fit_plan(empty);
        const ChromeFitPlan measuredPlan = RgnCalculator::compute_chrome_fit_plan(measured);
        CHECK(measuredPlan.sysChromePx > emptyPlan.sysChromePx);
        const RoundlyLayoutFrame measuredFrame = RgnCalculator::compute_layout_frame(measured);
        CHECK(measuredFrame.shapeCount > 0);

        anim_sync::RunningIndicatorLimitState nativeAuto{ 3, -1.0, -1.0 };
        CHECK(anim_sync::resolve_running_indicator_thickness(nativeAuto, false, 2) == 3);
        CHECK(anim_sync::resolve_running_indicator_thickness(nativeAuto, true, 2) == 2);
        nativeAuto.appliedMainDips = 10.0;
        CHECK(std::isnan(anim_sync::resolve_running_indicator_main_limit(nativeAuto, 10.0, 18.0)));
        anim_sync::RunningIndicatorLimitState nativeExplicit{ 3, 16.0, 10.0 };
        CHECK(anim_sync::resolve_running_indicator_main_limit(nativeExplicit, 10.0, 18.0) == 16.0);
        CHECK(anim_sync::resolve_running_indicator_main_limit(nativeExplicit, 10.0, 8.0) == 8.0);

        CHECK(anim_sync::compact_drag_freeze_allowed(true, true, true, false, false, false, false, false));
        CHECK(!anim_sync::compact_drag_freeze_allowed(true, true, true, false, false, false, true, false));
        CHECK(!anim_sync::compact_drag_freeze_allowed(true, true, true, false, false, false, false, true));
        CHECK(anim_sync::make_transition_id(0x1111ull, 7ull) != anim_sync::make_transition_id(0x2222ull, 7ull));
        CHECK(anim_sync::make_transition_id(0x1111ull, 7ull) != anim_sync::make_transition_id(0x1111ull, 8ull));
    }

    // 7. HRGN guard: generated region stays inside allowed bounds; expansion into gaps is rejected
    {
        HWND dummyHwnd = CreateWindowExW(
            0, L"STATIC", L"RoundlyAnimSyncRgnTest",
            0, 0, 0, 48, 1440, HWND_MESSAGE, nullptr, nullptr, nullptr);
        CHECK(dummyHwnd != nullptr);
        RoundlyConfigSnapshot cfg = make_default_config();
        cfg.baseLayout.mode = static_cast<uint32_t>(LayoutMode::Islands);
        cfg.baseLayout.islandGap = 8.0f;
        cfg.baseLayout.outerMarginEnds = 8.0f;
        cfg.baseLayout.clickThroughBetweenIslands = 1u;
        cfg.baseLayout.clickThroughBetweenIcons = 0u;
        cfg.baseLayout.fittsEdgeExtend = 1u;
        LayoutCalcInput in{};
        in.edge = TaskbarEdge::Left;
        in.dpi = 96u;
        in.widthPx = 48u;
        in.heightPx = 1440u;
        in.layout = cfg.baseLayout;
        auto mk = [](uint64_t handle, TaskbarElementKind kind, float y, float h) {
            MeasuredElement el{};
            el.handle = handle;
            el.kind = kind;
            el.visible = true;
            el.x = 0.0f; el.y = y; el.w = 48.0f; el.h = h;
            el.chrome = { 5.0f, y + 5.0f, 38.0f, (std::max)(8.0f, h - 10.0f) };
            el.content = { 12.0f, y + h * 0.5f - 12.0f, 24.0f, 24.0f };
            return el;
        };
        in.elements = {
            mk(11, TaskbarElementKind::StartButton, 600.0f, 55.0f),
            mk(12, TaskbarElementKind::AppButton, 655.0f, 44.0f),
            mk(60, TaskbarElementKind::TrayArea, 1248.0f, 192.0f)
        };
        const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
        CHECK(frame.shapeCount >= 2u);
        RgnResult rgn = RgnCalculator::compute_window_rgn(in, frame);
        CHECK(rgn.useCustomRgn && !rgn.rgnRects.empty());
        CHECK(RgnCalculator::rgn_within_allowed_bounds(rgn, in, frame));

        if (frame.shapeCount >= 2u) {
            const auto& a = frame.shapes[0];
            const auto& b = frame.shapes[1];
            const int gapStart = static_cast<int>(std::floor(a.y + a.h));
            const int gapEnd = static_cast<int>(std::ceil(b.y));
            RgnResult gapOnly;
            gapOnly.useCustomRgn = true;
            gapOnly.rgnRects.push_back(RECT{ 0, gapStart, 48, gapEnd });
            CHECK(!RgnCalculator::rgn_within_allowed_bounds(gapOnly, in, frame));
        }

        // Region rectangle spanning an empty gap between islands must be rejected
        RgnResult bad;
        bad.useCustomRgn = true;
        bad.rgnRects = rgn.rgnRects;
        bad.rgnRects.push_back(RECT{ 0, 200, 48, 240 });
        CHECK(!RgnCalculator::rgn_within_allowed_bounds(bad, in, frame));

        // Region extending beyond window bounds must be rejected
        RgnResult badOut;
        badOut.useCustomRgn = true;
        badOut.rgnRects = rgn.rgnRects;
        badOut.rgnRects.push_back(RECT{ 0, 1430, 48, 1450 });
        CHECK(!RgnCalculator::rgn_within_allowed_bounds(badOut, in, frame));

        // No false rejection across all 4 edges, 4 modes, click-through variants and Fitts toggle
        const TaskbarEdge allEdges[4] = { TaskbarEdge::Bottom, TaskbarEdge::Top, TaskbarEdge::Left, TaskbarEdge::Right };
        for (TaskbarEdge e : allEdges) {
            const bool vert = RgnCalculator::is_vertical_edge(e);
            for (uint32_t modeVal = 0; modeVal <= 3; ++modeVal) {
                for (uint32_t ctMask = 1; ctMask <= 2; ++ctMask) {
                    for (uint32_t fittsVal = 0; fittsVal <= 1; ++fittsVal) {
                        LayoutCalcInput li{};
                        li.edge = e;
                        li.dpi = 96u;
                        li.widthPx = vert ? 48u : 1920u;
                        li.heightPx = vert ? 1440u : 48u;
                        li.layout = cfg.baseLayout;
                        li.layout.mode = modeVal;
                        li.layout.clickThroughBetweenIslands = (ctMask & 1u) ? 1u : 0u;
                        li.layout.clickThroughBetweenIcons = (ctMask & 2u) ? 1u : 0u;
                        li.layout.fittsEdgeExtend = fittsVal;
                        if (vert) {
                            li.elements = {
                                mk(11, TaskbarElementKind::StartButton, 600.0f, 55.0f),
                                mk(12, TaskbarElementKind::AppButton, 655.0f, 44.0f),
                                mk(60, TaskbarElementKind::TrayArea, 1248.0f, 192.0f)
                            };
                        } else {
                            auto mkh = [](uint64_t handle, TaskbarElementKind kind, float x, float w) {
                                MeasuredElement el{};
                                el.handle = handle;
                                el.kind = kind;
                                el.visible = true;
                                el.x = x; el.y = 0.0f; el.w = w; el.h = 48.0f;
                                el.chrome = { x + 5.0f, 5.0f, (std::max)(8.0f, w - 10.0f), 38.0f };
                                el.content = { x + w * 0.5f - 12.0f, 12.0f, 24.0f, 24.0f };
                                return el;
                            };
                            li.elements = {
                                mkh(11, TaskbarElementKind::StartButton, 600.0f, 55.0f),
                                mkh(12, TaskbarElementKind::AppButton, 655.0f, 44.0f),
                                mkh(60, TaskbarElementKind::TrayArea, 1640.0f, 192.0f)
                            };
                        }
                        const RoundlyLayoutFrame lf2 = RgnCalculator::compute_layout_frame(li);
                        RgnResult rg2 = RgnCalculator::compute_window_rgn(li, lf2);
                        if (rg2.useCustomRgn && !rg2.rgnRects.empty()) {
                            CHECK(RgnCalculator::rgn_within_allowed_bounds(rg2, li, lf2));
                        }
                    }
                }
            }
        }

        if (dummyHwnd) DestroyWindow(dummyHwnd);
    }
}

// =============================================================================
// v1.2 FIX-8: VD08, VD09, VD11 composition tree motion regressions
// =============================================================================
void test_v12_motion_adapter() {
    std::printf("--- v1.2 D TAP motion adapter (plan build, epoch/gen, caps fallback, T1 visual) ---\n");
    // Role mapping for all TaskbarElementKind values.
    CHECK(motion_role_for_element_kind(TaskbarElementKind::StartButton) == static_cast<uint32_t>(MotionRole::StartButton));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::SearchOrSystem) == static_cast<uint32_t>(MotionRole::SearchButton));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::AppButton) == static_cast<uint32_t>(MotionRole::AppButton));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::Widgets) == static_cast<uint32_t>(MotionRole::AppButton));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::ShowDesktop) == static_cast<uint32_t>(MotionRole::AppButton));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::TrayArea) == static_cast<uint32_t>(MotionRole::SystemTray));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::NotificationArea) == static_cast<uint32_t>(MotionRole::SystemTray));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::TrayIcon) == static_cast<uint32_t>(MotionRole::SystemTray));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::InputIndicator) == static_cast<uint32_t>(MotionRole::SystemTray));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::TrayChevron) == static_cast<uint32_t>(MotionRole::SystemTray));
    CHECK(motion_role_for_element_kind(TaskbarElementKind::Clock) == static_cast<uint32_t>(MotionRole::Clock));

    // Plan record building: Move, Appear (0.94 scale), Remove, invalid entries skipped, 64 cap.
    {
        std::vector<TapMotionElement> els;
        TapMotionElement move{};
        move.token = 1u;
        move.role = static_cast<uint32_t>(MotionRole::AppButton);
        move.from = anim_sync::RectF{ 10.0f, 4.0f, 40.0f, 40.0f };
        move.to = anim_sync::RectF{ 50.0f, 4.0f, 40.0f, 40.0f };
        move.hasFrom = true;
        move.action = MotionAction::Move;
        move.cornerRadius = 12.0f;
        move.squircleExp = 4.2f;
        els.push_back(move);
        TapMotionElement appear{};
        appear.token = 2u;
        appear.role = static_cast<uint32_t>(MotionRole::StartButton);
        appear.to = anim_sync::RectF{ 100.0f, 0.0f, 40.0f, 40.0f };
        appear.hasFrom = false;
        appear.action = MotionAction::Appear;
        appear.cornerRadius = 20.0f;
        appear.squircleExp = 2.0f;
        els.push_back(appear);
        TapMotionElement remove{};
        remove.token = 3u;
        remove.role = static_cast<uint32_t>(MotionRole::SystemTray);
        remove.to = anim_sync::RectF{ 200.0f, 0.0f, 20.0f, 40.0f };
        remove.from = remove.to;
        remove.hasFrom = false;
        remove.action = MotionAction::Remove;
        els.push_back(remove);
        TapMotionElement bad{};
        bad.token = 0u;
        bad.role = static_cast<uint32_t>(MotionRole::AppButton);
        bad.to = anim_sync::RectF{ 0.0f, 0.0f, 10.0f, 10.0f };
        els.push_back(bad);
        TapMotionElement badRole{};
        badRole.token = 4u;
        badRole.role = 0u;
        badRole.to = anim_sync::RectF{ 0.0f, 0.0f, 10.0f, 10.0f };
        els.push_back(badRole);
        TapMotionElement badRect{};
        badRect.token = 5u;
        badRect.role = static_cast<uint32_t>(MotionRole::AppButton);
        badRect.to = anim_sync::RectF{ 0.0f, 0.0f, 0.0f, 0.0f };
        els.push_back(badRect);

        const auto recs = build_tap_motion_plan_records(els);
        CHECK(recs.size() == 3u);
        CHECK(recs[0].token == 1u && recs[0].action == static_cast<uint32_t>(MotionAction::Move));
        CHECK(std::fabs(recs[0].from.x - 10.0f) < 1e-4f && std::fabs(recs[0].to.x - 50.0f) < 1e-4f);
        CHECK(std::fabs(recs[0].from.cornerRadius - 12.0f) < 1e-4f && std::fabs(recs[0].from.squircleExp - 4.2f) < 1e-4f);
        CHECK(recs[1].token == 2u && recs[1].action == static_cast<uint32_t>(MotionAction::Appear));
        // Appear starts at 0.94 scale around center: width 37.6, x shifted by 1.2
        CHECK(std::fabs(recs[1].from.w - 37.6f) < 1e-3f && std::fabs(recs[1].from.x - 101.2f) < 1e-3f);
        CHECK(recs[2].token == 3u && recs[2].action == static_cast<uint32_t>(MotionAction::Remove));
        for (const auto& r : recs) {
            CHECK(is_valid_motion_plan_record(r));
        }

        std::vector<TapMotionElement> many;
        for (uint32_t i = 0; i < 80u; ++i) {
            TapMotionElement e{};
            e.token = 100u + i;
            e.role = static_cast<uint32_t>(MotionRole::AppButton);
            e.to = anim_sync::RectF{ static_cast<float>(i * 10u), 0.0f, 10.0f, 10.0f };
            e.action = MotionAction::Appear;
            many.push_back(e);
        }
        CHECK(build_tap_motion_plan_records(many).size() == kMotionMaxPlanRecords);
    }

    // Epoch/generation/transition ordering and duplicate suppression.
    {
        TapMotionPlanState state(3u);
        CHECK(state.epoch() == 3u);
        const std::vector<RoundlyMotionPlanRecord> recs = build_tap_motion_plan_records({ [] {
            TapMotionElement e{};
            e.token = 7u;
            e.role = static_cast<uint32_t>(MotionRole::AppButton);
            e.to = anim_sync::RectF{ 0.0f, 0.0f, 48.0f, 48.0f };
            e.action = MotionAction::Appear;
            return e;
        }() });
        CHECK(recs.size() == 1u);
        RoundlyMotionPlanHeader h1{};
        std::vector<RoundlyMotionPlanRecord> out;
        CHECK(state.build_plan(1001u, 50u, 160u, 1000u, recs, h1, out));
        CHECK(h1.epoch == 3u && h1.generation == 1u && h1.transitionId == 50u && h1.durationMs == 160u);
        CHECK(out.size() == 1u && is_valid_motion_plan(h1, out.data(), motion_plan_wire_size(h1.count)));
        // Duplicate transition id rejected, no generation bump.
        RoundlyMotionPlanHeader hDup{};
        CHECK(!state.build_plan(1001u, 50u, 160u, 1000u, recs, hDup, out));
        CHECK(state.generation_for(1001u) == 1u);
        // New transition same records accepted with next generation.
        RoundlyMotionPlanHeader h2{};
        CHECK(state.build_plan(1001u, 51u, 140u, 2000u, recs, h2, out));
        CHECK(h2.generation == 2u && h2.transitionId == 51u && h2.durationMs == 140u);
        // Invalid inputs rejected.
        RoundlyMotionPlanHeader hBad{};
        CHECK(!state.build_plan(0u, 52u, 160u, 0u, recs, hBad, out));
        CHECK(!state.build_plan(1001u, 0u, 160u, 0u, recs, hBad, out));
        CHECK(!state.build_plan(1001u, 52u, 160u, 0u, {}, hBad, out));
        // New epoch resets generation and allows previously used transition id.
        state.new_epoch();
        CHECK(state.epoch() == 4u && state.generation_for(1001u) == 0u);
        RoundlyMotionPlanHeader h3{};
        CHECK(state.build_plan(1001u, 50u, 160u, 3000u, recs, h3, out));
        CHECK(h3.epoch == 4u && h3.generation == 1u);
        state.reset(9u);
        CHECK(state.epoch() == 9u && state.generation_for(1001u) == 0u);
    }

    // Capability channel: failure disables until reconnect, never retries per frame.
    {
        TapMotionChannel ch;
        CHECK(!ch.can_send_plan());
        CHECK(ch.begin_negotiation());
        CHECK(ch.negotiation_pending());
        CHECK(!ch.begin_negotiation()); // no parallel negotiation
        RoundlyMotionCapsPayload caps{ kMotionCapsVersion,
            kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface };
        ch.on_caps_response(true, true, caps);
        CHECK(ch.enabled() && ch.can_send_plan() && ch.can_send_pointer() && ch.can_send_surface());
        CHECK(!ch.begin_negotiation()); // already enabled
        ch.on_send_failure();
        CHECK(!ch.enabled() && ch.failed());
        CHECK(!ch.can_send_plan() && !ch.can_send_pointer() && !ch.can_send_surface());
        CHECK(ch.can_retry() && ch.attempts() == 1u);
        for (int i = 0; i < 3; ++i) {
            CHECK(ch.begin_negotiation());
            ch.on_caps_response(false, false, {});
        }
        CHECK(ch.attempts() == TapMotionChannel::kMaxNegotiationAttempts);
        CHECK(!ch.can_retry() && !ch.begin_negotiation()); // bounded retries exhausted until reconnect
        ch.reset_for_reconnect();
        CHECK(!ch.failed() && !ch.enabled());
        CHECK(ch.begin_negotiation());
        RoundlyMotionCapsPayload partial{ kMotionCapsVersion, kMotionCapsFlagPlan };
        ch.on_caps_response(true, true, partial);
        CHECK(ch.can_send_plan() && !ch.can_send_pointer() && !ch.can_send_surface());
        ch.reset_for_reconnect();
        CHECK(ch.begin_negotiation());
        RoundlyMotionCapsPayload badVersion{ 2u, kMotionCapsFlagPlan };
        ch.on_caps_response(true, true, badVersion);
        CHECK(ch.failed() && !ch.enabled());
        ch.reset_for_reconnect();
        CHECK(ch.begin_negotiation());
        ch.on_caps_response(false, false, {});
        CHECK(ch.failed() && !ch.enabled());
        ch.reset_for_reconnect();
        CHECK(ch.begin_negotiation());
        RoundlyMotionCapsPayload zeroFlags{ kMotionCapsVersion, 0u };
        ch.on_caps_response(true, true, zeroFlags);
        CHECK(ch.failed() && !ch.enabled());
    }

    // T1 visual mapping: background move maps offset/scale; non-background move stays neutral;
    // appear/remove drive opacity; completed sample returns neutral.
    {
        MotionSample sample{};
        sample.count = 1u;
        sample.progress = 0.5f;
        sample.active = true;
        sample.shapes[0].role = static_cast<uint32_t>(MotionRole::Background);
        sample.shapes[0].action = static_cast<uint32_t>(MotionAction::Move);
        sample.shapes[0].shape = RoundlyShapeRect{ 5.0f, 0.0f, 100.0f, 40.0f, 0.0f, 2.0f, 0, 0 };
        sample.shapes[0].to = RoundlyShapeRect{ 0.0f, 0.0f, 100.0f, 40.0f, 0.0f, 2.0f, 0, 0 };
        TapVisualMotion vm = motion_sample_to_t1_visual(sample);
        CHECK(std::fabs(vm.offsetX - 5.0f) < 1e-4f && std::fabs(vm.scale - 1.0f) < 1e-4f && std::fabs(vm.opacity - 1.0f) < 1e-4f);

        sample.shapes[0].role = static_cast<uint32_t>(MotionRole::AppButton);
        vm = motion_sample_to_t1_visual(sample);
        CHECK(std::fabs(vm.offsetX) < 1e-5f && std::fabs(vm.scale - 1.0f) < 1e-5f && std::fabs(vm.opacity - 1.0f) < 1e-5f);

        sample.shapes[0].role = static_cast<uint32_t>(MotionRole::Background);
        sample.shapes[0].action = static_cast<uint32_t>(MotionAction::Appear);
        sample.shapes[0].shape = sample.shapes[0].to;
        sample.progress = 0.5f;
        vm = motion_sample_to_t1_visual(sample);
        CHECK(vm.opacity > 0.5f && vm.opacity <= 1.0f && vm.scale >= 0.94f && vm.scale <= 1.0f);

        sample.shapes[0].action = static_cast<uint32_t>(MotionAction::Remove);
        sample.progress = 0.5f;
        vm = motion_sample_to_t1_visual(sample);
        CHECK(vm.opacity > 0.0f && vm.opacity < 1.0f);

        sample.progress = 1.0f;
        vm = motion_sample_to_t1_visual(sample);
        CHECK(vm.opacity == 1.0f && vm.scale == 1.0f && vm.offsetX == 0.0f);
    }
}

void test_v12_motion_composition_tree() {
    std::printf("--- v1.2 FIX-8 composition tree motion (VD08/VD09/VD11) ---\n");

    winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
    if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
        DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
        HRESULT hrDqc = CreateDispatcherQueueController(
            dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
        CHECK(SUCCEEDED(hrDqc) && dqc != nullptr);
    }

    winrt::Windows::UI::Composition::Compositor compositor;
    PersistentGlassVisualTree tree;
    CHECK(tree.ensure_initialized(compositor));

    const auto nearf = [](float a, float b) { return std::fabs(a - b) <= 0.01f; };
    const std::vector<SquircleRect> clipA = { { 12.0f, 6.0f, 160.0f, 36.0f, 10.0f, 3.8f } };
    const std::vector<SquircleRect> clipB = { { 16.0f, 6.0f, 160.0f, 36.0f, 10.0f, 3.8f } };

    VisualUpdateParams vp{};
    vp.widthDips = 1200.0f;
    vp.heightDips = 48.0f;
    vp.dpiScale = 1.0f;
    vp.materialKind = MaterialKind::LiquidGlassIos26;
    vp.tintColor = winrt::Windows::UI::Color{ 90, 200, 220, 255 };
    vp.tintOpacity = 0.2f;
    vp.specularIntensity = 0.6f;
    vp.strokeOpacity = 0.08f;
    vp.hasResolvedAppearance = true;
    vp.clipEnabled = true;
    vp.clipRects = clipA;
    vp.animationsEnabled = true;
    vp.hoverEligible = true;
    vp.motionOffsetX = 12.0f;
    vp.motionOffsetY = -8.0f;
    vp.motionScale = 0.94f;
    vp.motionOpacity = 0.4f;
    tree.update(vp);

    auto glass = tree.glass_visual();
    auto shadow = tree.shadow_visual();
    auto rim = tree.rim_visual();
    CHECK(glass != nullptr && shadow != nullptr && rim != nullptr);
    const auto go = glass.Offset();
    const auto so = shadow.Offset();
    const auto ro = rim.Offset();
    const auto gs = glass.Scale();
    const auto ss = shadow.Scale();
    const auto rs = rim.Scale();
    const auto gc = glass.CenterPoint();
    const auto sc = shadow.CenterPoint();
    const auto rc = rim.CenterPoint();
    // VD11: shadow, glass and rim share the same transform on intermediate frames.
    CHECK(nearf(go.x, 12.0f) && nearf(go.y, -8.0f));
    CHECK(nearf(so.x, go.x) && nearf(so.y, go.y));
    CHECK(nearf(ro.x, go.x) && nearf(ro.y, go.y));
    CHECK(nearf(gs.x, 0.94f) && nearf(ss.x, gs.x) && nearf(rs.x, gs.x));
    CHECK(nearf(gc.x, 600.0f) && nearf(sc.x, gc.x) && nearf(rc.x, gc.x));
    CHECK(nearf(glass.Opacity(), 0.4f) && nearf(shadow.Opacity(), 0.4f) && nearf(rim.Opacity(), 0.4f));

    // VD09: clip transition uses the dedicated content layer and keeps motionOpacity intact.
    const uint32_t clipBefore = tree.clip_transition_count();
    VisualUpdateParams vpClip = vp;
    vpClip.clipRects = clipB;
    vpClip.motionClipTransition = true;
    tree.update(vpClip);
    CHECK(tree.clip_transition_count() == clipBefore + 1u);
    CHECK(tree.content_visual() != nullptr);
    CHECK(nearf(tree.glass_visual().Opacity(), 0.4f));

    // VD08: High Contrast forbids motion -> neutral own-layer values and interaction reset.
    auto ptrProps = compositor.CreatePropertySet();
    ptrProps.InsertVector3(L"Position", winrt::Windows::Foundation::Numerics::float3{ 160.0f, 24.0f, 0.0f });
    tree.set_hover_active(true, ptrProps, 0.8f, true);
    CHECK(tree.is_hovered());

    VisualUpdateParams vpHc = vpClip;
    vpHc.appearanceFlags = kAppearanceHighContrast;
    vpHc.motionOffsetX = 20.0f;
    vpHc.motionOffsetY = 10.0f;
    vpHc.motionScale = 0.9f;
    vpHc.motionOpacity = 0.3f;
    tree.update(vpHc);
    CHECK(!tree.is_hovered());
    CHECK(tree.highlight_visual().Opacity() == 0.0f);
    CHECK(nearf(tree.glass_visual().Offset().x, 0.0f) && nearf(tree.glass_visual().Offset().y, 0.0f));
    CHECK(nearf(tree.glass_visual().Scale().x, 1.0f));
    CHECK(nearf(tree.glass_visual().Opacity(), 1.0f));
    CHECK(nearf(tree.shadow_visual().Offset().x, 0.0f) && nearf(tree.shadow_visual().Opacity(), 1.0f));
    CHECK(nearf(tree.rim_visual().Offset().x, 0.0f) && nearf(tree.rim_visual().Opacity(), 1.0f));
    CHECK(nearf(tree.content_visual().Opacity(), 1.0f));

    // Battery Saver separately resets motion to neutral.
    VisualUpdateParams vpSaver = vpClip;
    vpSaver.appearanceFlags = kAppearanceSaver;
    vpSaver.motionOffsetX = 5.0f;
    vpSaver.motionScale = 0.9f;
    vpSaver.motionOpacity = 0.5f;
    tree.update(vpSaver);
    CHECK(nearf(tree.glass_visual().Offset().x, 0.0f));
    CHECK(nearf(tree.glass_visual().Scale().x, 1.0f));
    CHECK(nearf(tree.glass_visual().Opacity(), 1.0f));

    // Reduced Motion separately resets motion and suppresses clip transition.
    VisualUpdateParams vpRed = vpClip;
    vpRed.animationsEnabled = false;
    vpRed.motionOffsetX = 5.0f;
    vpRed.motionScale = 0.9f;
    vpRed.motionOpacity = 0.5f;
    vpRed.motionClipTransition = true;
    const uint32_t clipBeforeRed = tree.clip_transition_count();
    tree.update(vpRed);
    CHECK(tree.clip_transition_count() == clipBeforeRed);
    CHECK(nearf(tree.glass_visual().Offset().x, 0.0f));
    CHECK(nearf(tree.glass_visual().Scale().x, 1.0f));
    CHECK(nearf(tree.glass_visual().Opacity(), 1.0f));

    // After cancellation the same motionOpacity target 0.4 can be applied again (cache reset).
    VisualUpdateParams vpBack = vpClip;
    vpBack.motionClipTransition = false;
    tree.update(vpBack);
    CHECK(nearf(tree.glass_visual().Offset().x, 12.0f));
    CHECK(nearf(tree.glass_visual().Opacity(), 0.4f));

    tree.reset();
}

void test_fix_live2_tap_config_gate() {
    std::printf("--- test_fix_live2_tap_config_gate ---\n");
    RoundlyRoleHealthPayload healthy{};
    healthy.observationOnly = 1u;
    healthy.stylingAllowed = 1u;
    healthy.foundRoleMask = kCriticalRoleMask;
    healthy.criticalRoleMask = kCriticalRoleMask;
    CHECK(decide_tap_config_apply(1u, healthy) == TapConfigApplyAction::Apply);
    CHECK(decide_tap_config_apply(0u, healthy) == TapConfigApplyAction::ResetDisabled);
    RoundlyRoleHealthPayload blocked{};
    blocked.observationOnly = 1u;
    blocked.stylingAllowed = 0u;
    CHECK(decide_tap_config_apply(1u, blocked) == TapConfigApplyAction::HoldObservation);

    // After attach and SetConfig(enabled=1) on a healthy tree, styling applies (no reset/flush path).
    RoundlyConfigSnapshot cfg = make_default_config();
    cfg.enabled = 1u;
    CHECK(cfg.enabled != 0u);
    const RoundlySelectorProfile profile = SelectorEngine::make_builtin_default_profile();
    std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>> roles;
    roles[TaskbarNodeRole::TaskbarFrame].insert(1);
    roles[TaskbarNodeRole::BackgroundControl].insert(2);
    roles[TaskbarNodeRole::BackgroundFill].insert(3);
    roles[TaskbarNodeRole::ItemsRepeater].insert(4);
    const RoundlyRoleHealthPayload computed = SelectorEngine::compute_role_health(roles, 4, profile);
    CHECK((computed.foundRoleMask & kCriticalRoleMask) == kCriticalRoleMask);
    CHECK(decide_tap_config_apply(cfg.enabled, computed) == TapConfigApplyAction::Apply);

    // Regression: a fresh TAP with default disabled config would hit reset/flush.
    RoundlyConfigSnapshot fresh{};
    CHECK(fresh.enabled == 0u);
    CHECK(decide_tap_config_apply(fresh.enabled, computed) == TapConfigApplyAction::ResetDisabled);
}


} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc >= 4 && std::wstring(argv[1]) == L"--tap-ipc-helper") {
        const std::wstring pipeName = argv[2];
        const DWORD explorerPid = static_cast<DWORD>(wcstoul(argv[3], nullptr, 10));
        return run_tap_ipc_helper(pipeName, explorerPid);
    }

    winrt::init_apartment(winrt::apartment_type::single_threaded);

    test_fix7_tapdump_identifier_privacy();

    test_selector_engine_build_26300();
    test_rgn_calculator_all_4_edges();
    test_property_rollback();
    test_fix3_synthetic_rollback_contract();
    test_squircle_geometry_source();
    test_tap_dll_com_exports();
    test_m3_multimonitor_root_isolation();
    test_m4_persistent_composition_tree();
    test_geometry_invariants();
    test_f1_f12_live_tapdump_contract();
    test_compact_dock_solver_and_controller();
    test_tap_geometry_and_isolation();
    test_wave2_material_first();
    test_fitcheck_settle_window();
    test_fix4_appearance_epoch_cache();
    test_anim_sync_contracts();

    test_fix_live2_tap_config_gate();
    test_v12_motion_adapter();
    test_v12_motion_composition_tree();

    std::printf("\nroundly_tap_tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}