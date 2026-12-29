#include <Unknwn.h>
#include <Windows.h>
#include <CommCtrl.h>
#include <DispatcherQueue.h>
#include <dcomp.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi.h>
#include <ocidl.h>
#include <oleauto.h>
#include <shellapi.h>
#include <olectl.h>
#include <xamlom.h>
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Input.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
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
#include "composition_tree.h"
#include "fitcheck_settle.h"
#include "hwnd_region.h"
#include "motion_adapter.h"
#include "motion_scheduler.h"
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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using namespace roundly;
using namespace roundly::tap;
namespace wux = winrt::Windows::UI::Xaml;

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

#if __has_include("composition_motion_cases.h")
#include "composition_motion_cases.h"
#define ROUNDLY_TAP_HAS_D3_MOTION_HOOK 1
#endif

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

// The outbound regression needs the real RoundlyTapSite sender, not a model of it.
// Compile the site into the test translation unit and expose only its private state
// to this test file; production headers and the DLL remain unchanged.
} // namespace

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dcomp.lib")
#define private public
#include "tap_site.cpp"
#undef private

namespace {

using namespace roundly;
using namespace roundly::tap;
namespace wux = winrt::Windows::UI::Xaml;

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
        // Large empty vertical desktop gap decomposes the pill into top app + bottom tray capsules.
        CHECK(fVPill.shapeCount >= 2);
        CHECK(fVPill.shapes[0].y <= 4.0f);
        CHECK(fVPill.shapes[fVPill.shapeCount - 1].y + fVPill.shapes[fVPill.shapeCount - 1].h >= 1796.0f);
        for (uint32_t i = 0; i < fVPill.shapeCount; ++i) {
            CHECK(fVPill.shapes[i].h < 1700.0f); // no full-height empty pipe
        }
        RgnResult rVPill = RgnCalculator::compute_window_rgn(vPill, fVPill);
        CHECK(rVPill.useCustomRgn);
        CHECK(RgnCalculator::hit_test(rVPill, 48, 12, vPill.widthPx, vPill.heightPx));
        CHECK(RgnCalculator::hit_test(rVPill, 48, 1790, vPill.widthPx, vPill.heightPx));
        CHECK(!RgnCalculator::hit_test(rVPill, 48, 900, vPill.widthPx, vPill.heightPx));

        LayoutCalcInput vIslands = vPill;
        vIslands.layout = make_default_layout(LayoutMode::Islands);
        vIslands.layout.outerMarginEnds = 12.0f; // 24px @ 192 DPI
        RoundlyLayoutFrame fVIslands = RgnCalculator::compute_layout_frame(vIslands);
        CHECK(fVIslands.shapeCount == 3);
        CHECK(fVIslands.shapes[0].y <= 4.0f);
        CHECK(fVIslands.shapes[2].y + fVIslands.shapes[2].h >= 1796.0f);
    }

    // Vertical Islands column width unification at 200% DPI (96x1800, Left/Right):
    // When Tray expands wider (88px) than Start/Apps chrome (64px), all 3 vertical
    // islands MUST share identical left edge and width while keeping Start separated from Apps.
    for (TaskbarEdge vEdge : { TaskbarEdge::Left, TaskbarEdge::Right }) {
        LayoutCalcInput vCol{};
        vCol.edge = vEdge;
        vCol.dpi = 192;
        vCol.widthPx = 96;
        vCol.heightPx = 1800;
        vCol.layout = make_default_layout(LayoutMode::Islands);
        vCol.layout.outerMarginEdge = 8.0f; // 64px chrome band vs 88px expanded Tray
        vCol.layout.islandGap = 10.0f;
        MeasuredElement startEl{ TaskbarElementKind::StartButton, 16.0f, 33.0f, 64.0f, 64.0f, true, false, false };
        MeasuredElement app1El{ TaskbarElementKind::AppButton, 16.0f, 122.0f, 64.0f, 64.0f, true, false, false };
        MeasuredElement app2El{ TaskbarElementKind::AppButton, 16.0f, 206.0f, 64.0f, 64.0f, true, false, false };
        MeasuredElement trayEl{ TaskbarElementKind::Clock, 6.0f, 1640.0f, 84.0f, 96.0f, true, false, false };
        trayEl.isText = true;
        trayEl.content = { 8.0f, 1648.0f, 80.0f, 80.0f };
        vCol.elements = { startEl, app1El, app2El, trayEl };

        RoundlyLayoutFrame fCol = RgnCalculator::compute_layout_frame(vCol);
        CHECK(fCol.shapeCount == 3);
        if (fCol.shapeCount == 3) {
            // Start, Apps, and Tray share exact unified column x & width (>= 84px)
            CHECK(fCol.shapes[0].w >= 84.0f);
            CHECK(std::fabs(fCol.shapes[0].x - fCol.shapes[2].x) < 0.5f);
            CHECK(std::fabs(fCol.shapes[0].w - fCol.shapes[2].w) < 0.5f);
            CHECK(std::fabs(fCol.shapes[1].x - fCol.shapes[2].x) < 0.5f);
            CHECK(std::fabs(fCol.shapes[1].w - fCol.shapes[2].w) < 0.5f);
            // Start and Apps remain cleanly separated along the vertical axis
            CHECK(fCol.shapes[1].y - (fCol.shapes[0].y + fCol.shapes[0].h) >= 16.0f);
        }

        // Density presets (Airy ~66px / Balanced 76px / Compact 84px) MUST genuinely resize
        // all 3 unified vertical islands when Tray glyphs fit inside the band (57px centered Clock).
        const float margins[3] = { 8.0f, 5.0f, 3.0f };
        const float gaps[3] = { 12.0f, 8.0f, 6.0f };
        const float expectedWidths[3] = { 66.0f, 76.0f, 80.0f };
        for (int di = 0; di < 3; ++di) {
            LayoutCalcInput vDen = vCol;
            vDen.layout.outerMarginEdge = margins[di];
            vDen.layout.islandGap = gaps[di];
            vDen.elements[0].y = 23.0f; // real Win11 vertical Start slot center ~55px
            vDen.elements[3].content = { 19.5f, 1658.0f, 57.0f, 118.0f };
            RoundlyLayoutFrame fDen = RgnCalculator::compute_layout_frame(vDen);
            CHECK(fDen.shapeCount == 3);
            if (fDen.shapeCount == 3) {
                CHECK(std::fabs(fDen.shapes[0].w - expectedWidths[di]) < 1.0f);
                CHECK(std::fabs(fDen.shapes[1].w - expectedWidths[di]) < 1.0f);
                CHECK(std::fabs(fDen.shapes[2].w - expectedWidths[di]) < 1.0f);
                CHECK(std::fabs(fDen.shapes[0].x - fDen.shapes[2].x) < 0.5f);
            }
        }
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

    // FIX-3 T04: rollback must preserve a later external edit.
    MockPropertyBackend foreign;
    PropertyRollbackJournal foreignJournal(&foreign);
    CHECK(foreignJournal.set_property(71, L"Opacity", PropertyValue::from(0.2)));
    foreign.values[MockPropertyBackend::key(71, L"Opacity")] = PropertyValue::from(0.8);
    CHECK(foreignJournal.set_property(71, L"Margin", PropertyValue::from(4.0)));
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

// R13-07C: exercise the real outbound_client_main with a local mock daemon.
// The cases cover protocol rejection during Detach/reset, a Released packet
// already extracted locally, exhausted Prepare retries and a missing endpoint.
void test_v13_outbound_released_survival() {
    std::printf("--- v1.3 outbound Released survival ---\n");
    enum class Case {
        DetachAck,
        DetachRejected,
        ResetAck,
        ResetRejected,
        Normal,
        PrepareExhausted,
        LocalPlanRejected,
        MissingEndpointDetach,
        MissingEndpointReset
    };
    const Case cases[] = {
        Case::DetachAck, Case::DetachRejected,
        Case::ResetAck, Case::ResetRejected,
        Case::Normal, Case::PrepareExhausted, Case::LocalPlanRejected,
        Case::MissingEndpointDetach, Case::MissingEndpointReset
    };
    for (size_t caseIndex = 0; caseIndex < sizeof(cases) / sizeof(cases[0]); ++caseIndex) {
        const Case testCase = cases[caseIndex];
        const bool missingEndpoint = testCase == Case::MissingEndpointDetach ||
            testCase == Case::MissingEndpointReset;
        auto site = std::make_unique<RoundlyTapSite>();
        site->m_daemonPipeName = L"\\\\.\\pipe\\RoundlyTapOutboundR13C_" +
            std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(caseIndex) + L"_" +
            std::to_wstring(GetTickCount64());
        site->m_daemonPid = GetCurrentProcessId();
        site->m_motionChannel.on_caps_response(true, true,
            RoundlyMotionCapsPayload{ kMotionCapsVersion, kMotionCapsKnownFlags });

        const auto makeReleased = [](uint64_t transitionId) {
            RoundlySurfaceStatePayload state{};
            state.monitorKey = 1001u;
            state.epoch = 1u;
            state.generation = 1u;
            state.transitionId = transitionId;
            state.state = static_cast<uint32_t>(SurfaceStateKind::Released);
            return state;
        };
        const auto seedReadyMap = [&]() {
            for (uint64_t transitionId : { 301ull, 302ull }) {
                RoundlySurfaceStatePayload state = makeReleased(transitionId);
                state.state = static_cast<uint32_t>(SurfaceStateKind::Ready);
                site->m_surfaceStateByTransitionId[transitionId] = state;
            }
        };
        const auto seedReleasedQueue = [&]() {
            site->m_surfaceStateQueue.queue(makeReleased(301ull));
            site->m_surfaceStateQueue.queue(makeReleased(302ull));
        };

        HANDLE pipe = INVALID_HANDLE_VALUE;
        HANDLE pointerSeen = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE bothReleased = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::atomic<bool> stopServer{ false };
        std::atomic<uint32_t> releasedMask{ 0u };
        std::atomic<uint32_t> prepareRejects{ 0u };
        std::atomic<uint32_t> planRejects{ 0u };
        std::thread server;
        if (!missingEndpoint) {
            pipe = CreateNamedPipeW(site->m_daemonPipeName.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1, 8192, 8192, 100, nullptr);
            CHECK(pipe != INVALID_HANDLE_VALUE);
            server = std::thread([&]() {
                while (!stopServer.load(std::memory_order_acquire)) {
                    if (!ConnectNamedPipe(pipe, nullptr) &&
                        GetLastError() != ERROR_PIPE_CONNECTED) {
                        break;
                    }
                    if (stopServer.load(std::memory_order_acquire)) break;
                    RoundlyIpcHeader header{};
                    std::vector<uint8_t> payload;
                    if (!ipc_recv_message(pipe, header, payload)) break;
                    RoundlyIpcMsgType response = RoundlyIpcMsgType::Ack;
                    if (header.type == static_cast<uint32_t>(RoundlyIpcMsgType::MotionPointer)) {
                        if (pointerSeen) SetEvent(pointerSeen);
                        Sleep(120u);
                        if (testCase == Case::DetachRejected || testCase == Case::ResetRejected) {
                            response = RoundlyIpcMsgType::Error;
                        }
                    } else if (header.type == static_cast<uint32_t>(RoundlyIpcMsgType::MotionPlan)) {
                        if (testCase == Case::LocalPlanRejected) {
                            planRejects.fetch_add(1u, std::memory_order_relaxed);
                            response = RoundlyIpcMsgType::Error;
                        }
                    } else if (header.type == static_cast<uint32_t>(RoundlyIpcMsgType::SurfaceState) &&
                               payload.size() == sizeof(RoundlySurfaceStatePayload)) {
                        RoundlySurfaceStatePayload state{};
                        std::memcpy(&state, payload.data(), sizeof(state));
                        if (state.state == static_cast<uint32_t>(SurfaceStateKind::Prepare)) {
                            prepareRejects.fetch_add(1u, std::memory_order_relaxed);
                            response = RoundlyIpcMsgType::Error;
                        } else if (state.state == static_cast<uint32_t>(SurfaceStateKind::Released)) {
                            if (state.transitionId == 301ull) releasedMask.fetch_or(1u, std::memory_order_relaxed);
                            if (state.transitionId == 302ull) releasedMask.fetch_or(2u, std::memory_order_relaxed);
                            if (releasedMask.load(std::memory_order_relaxed) == 3u && bothReleased) {
                                SetEvent(bothReleased);
                            }
                        }
                    }
                    ipc_send_message(pipe, response, nullptr, 0);
                    FlushFileBuffers(pipe);
                    DisconnectNamedPipe(pipe);
                }
            });
        }

        if (testCase == Case::PrepareExhausted) {
            RoundlySurfaceStatePayload prepare{};
            prepare.monitorKey = 1001u;
            prepare.epoch = 1u;
            prepare.generation = 1u;
            prepare.transitionId = 303ull;
            prepare.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
            site->m_surfaceStateQueue.retry(TapSurfaceStateQueue::PendingState{ prepare, 7u }, 7u);
            site->m_motionRetryAfterTick = 0u;
            seedReleasedQueue();
        } else if (testCase == Case::LocalPlanRejected) {
            RoundlyMotionPlanHeader header{};
            header.monitorKey = 1001u;
            header.epoch = 1u;
            header.generation = 1u;
            header.durationMs = 160u;
            header.count = 1u;
            header.transitionId = 401ull;
            header.startQpc = tap_qpc_now();
            RoundlyMotionPlanRecord record{};
            record.token = 501ull;
            record.role = static_cast<uint32_t>(MotionRole::AppButton);
            record.action = static_cast<uint32_t>(MotionAction::Move);
            record.from = RoundlyShapeRect{ 10.0f, 6.0f, 36.0f, 36.0f, 18.0f, 2.0f, 2u, kShapeFlagElement };
            record.to = record.from;
            RoundlyTapSite::PendingMotionPlan plan{};
            plan.header = header;
            plan.records = { record };
            plan.bytes = motion_encode_plan(header, &record);
            plan.rejectAttempts = 7u;
            site->m_pendingMotionPlans[1001u] = std::move(plan);
            seedReleasedQueue();
        } else if (testCase == Case::Normal || testCase == Case::MissingEndpointReset) {
            seedReleasedQueue();
        } else {
            seedReadyMap();
        }

        site->m_outboundThread = std::thread([&]() { site->outbound_client_main(); });
        if (testCase == Case::DetachAck || testCase == Case::DetachRejected ||
            testCase == Case::ResetAck || testCase == Case::ResetRejected) {
            site->queue_pointer_event(1001u, MotionPointerPhase::Up, 0.0f, 0.0f);
            CHECK(pointerSeen && WaitForSingleObject(pointerSeen, 1000u) == WAIT_OBJECT_0);
        }

        ULONGLONG elapsed = 0u;
        if (testCase == Case::DetachAck || testCase == Case::DetachRejected) {
            const ULONGLONG started = GetTickCount64();
            site->m_detachInProgress.store(true, std::memory_order_release);
            site->perform_ui_teardown_on_current_thread(true);
            elapsed = GetTickCount64() - started;
            CHECK(elapsed < 750u);
            CHECK(site->m_surfaceDrainEvent &&
                WaitForSingleObject(site->m_surfaceDrainEvent, 0u) == WAIT_OBJECT_0);
        } else if (testCase == Case::ResetAck || testCase == Case::ResetRejected) {
            site->apply_reset_on_ui_thread();
        } else if (testCase == Case::MissingEndpointDetach) {
            const ULONGLONG started = GetTickCount64();
            site->m_detachInProgress.store(true, std::memory_order_release);
            site->perform_ui_teardown_on_current_thread(true);
            elapsed = GetTickCount64() - started;
            CHECK(elapsed < 500u);
            CHECK(site->m_surfaceDrainEvent &&
                WaitForSingleObject(site->m_surfaceDrainEvent, 0u) == WAIT_OBJECT_0);
        }

        if (testCase == Case::MissingEndpointReset) {
            const ULONGLONG started = GetTickCount64();
            while (!site->m_motionChannel.failed() && GetTickCount64() - started < 500u) Sleep(5u);
            elapsed = GetTickCount64() - started;
            CHECK(site->m_motionChannel.failed());
            CHECK(elapsed < 500u);
            CHECK(site->m_surfaceStateQueue.pending_size() == 2u);
        } else if (testCase != Case::MissingEndpointDetach) {
            CHECK(bothReleased && WaitForSingleObject(bothReleased, 1000u) == WAIT_OBJECT_0);
            CHECK(releasedMask.load(std::memory_order_relaxed) == 3u);
        }

        if (testCase == Case::PrepareExhausted) {
            const ULONGLONG prepareStarted = GetTickCount64();
            while (prepareRejects.load(std::memory_order_relaxed) == 0u &&
                   GetTickCount64() - prepareStarted < 500u) {
                Sleep(5u);
            }
            CHECK(prepareRejects.load(std::memory_order_relaxed) == 1u);
            CHECK(site->m_motionChannel.enabled());
        }
        if (testCase == Case::LocalPlanRejected) {
            CHECK(planRejects.load(std::memory_order_relaxed) == 1u);
            CHECK(site->m_motionChannel.enabled());
        }
        if (testCase == Case::DetachRejected || testCase == Case::ResetRejected) {
            CHECK(site->m_motionChannel.enabled());
        }

        site->m_stopping.store(true, std::memory_order_release);
        if (site->m_stopEvent) SetEvent(site->m_stopEvent);
        if (site->m_sendEvent) SetEvent(site->m_sendEvent);
        if (site->m_outboundThread.joinable()) site->m_outboundThread.join();
        site->m_shutdownDone.store(true, std::memory_order_release);
        stopServer.store(true, std::memory_order_release);
        if (server.joinable()) {
            CancelSynchronousIo(server.native_handle());
            HANDLE wake = CreateFileW(site->m_daemonPipeName.c_str(),
                GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (wake != INVALID_HANDLE_VALUE) CloseHandle(wake);
            server.join();
        }
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        if (pointerSeen) CloseHandle(pointerSeen);
        if (bothReleased) CloseHandle(bothReleased);
    }
}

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
                const ULONGLONG detachStarted = GetTickCount64();
                CHECK(tap_req(999u, RoundlyIpcMsgType::Detach, nullptr, 0, respH, respP));
                const ULONGLONG detachElapsed = GetTickCount64() - detachStarted;
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                CHECK(detachElapsed < 2000u);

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

                    const std::wstring pendingSurfName =
                        L"Local\\RoundlyTapPendingSurf_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                        std::to_wstring(GetTickCount64());
                    HANDLE pendingSurf = CreateEventW(nullptr, TRUE, FALSE, pendingSurfName.c_str());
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
                        // Named-object check avoids handle-value reuse races: once the
                        // transferred event handle is closed, the kernel object is gone.
                        HANDLE reopened = OpenEventW(EVENT_MODIFY_STATE, FALSE, pendingSurfName.c_str());
                        const DWORD reopenErr = GetLastError();
                        if (reopened) CloseHandle(reopened);
                        CHECK(reopened == nullptr);
                        CHECK(reopenErr == ERROR_FILE_NOT_FOUND);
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

        // Detach with a live authorized PID but no daemon endpoint must keep the
        // autonomous rollback bounded; it must not wait for an unavailable server.
        {
            winrt::com_ptr<IClassFactory> missingFactory;
            CHECK(SUCCEEDED(pGetClassObject(CLSID_RoundlyTap, IID_IClassFactory,
                reinterpret_cast<void**>(missingFactory.put()))));
            winrt::com_ptr<IObjectWithSite> missingSite;
            CHECK(missingFactory && SUCCEEDED(missingFactory->CreateInstance(nullptr,
                __uuidof(IObjectWithSite), reinterpret_cast<void**>(missingSite.put()))));
            if (missingSite) {
                const std::wstring missingTapPipe =
                    L"\\\\.\\pipe\\RoundlyTapMissingDaemonIpc_" + std::to_wstring(GetCurrentProcessId());
                winrt::com_ptr<IXamlDiagnostics> missingDiag;
                missingDiag.attach(new MockXamlDiagnostics(
                    L"\\\\.\\pipe\\RoundlyTapMissingDaemonEndpoint_" + std::to_wstring(GetCurrentProcessId()) +
                    L"|pid=" + std::to_wstring(GetCurrentProcessId()) + L"|tappipe=" + missingTapPipe));
                CHECK(missingSite->SetSite(missingDiag.get()) == S_OK);
                bool missingReady = false;
                for (int attempt = 0; attempt < 40; ++attempt) {
                    if (WaitNamedPipeW(missingTapPipe.c_str(), 50u)) {
                        missingReady = true;
                        break;
                    }
                    Sleep(25u);
                }
                CHECK(missingReady);
                RoundlyIpcHeader missingHdr{};
                std::vector<uint8_t> missingPayload;
                const ULONGLONG missingStarted = GetTickCount64();
                CHECK(tap_ipc_test_exchange(missingTapPipe, RoundlyIpcMsgType::Detach,
                    nullptr, 0, missingHdr, missingPayload));
                const ULONGLONG missingElapsed = GetTickCount64() - missingStarted;
                CHECK(missingHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                CHECK(missingElapsed < 500u);
                CHECK(missingSite->SetSite(nullptr) == S_OK);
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
                    // F3: Explicit capsuleCornerRadius (< half thickness) honors 9 DIP rounded-rect; 999 gets 50% stadium radius.
                    // Vertical taskbars with a large empty gap decompose into top app + bottom tray capsules.
                    if (vertical) {
                        CHECK(frame.shapeCount >= 2);
                        for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                            CHECK(frame.shapes[i].h < mainLen - 3.0f * static_cast<float>(plan.bandPx));
                        }
                    } else {
                        CHECK(frame.shapeCount == 1);
                    }
                    for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                        if (cfg.baseLayout.capsuleCornerRadius < static_cast<float>(plan.pillRadiusPx) / s) {
                            const float expR = static_cast<float>(std::lround(cfg.baseLayout.capsuleCornerRadius * s));
                            CHECK(std::fabs(frame.shapes[i].cornerRadius - expR) <= 1.0f);
                            CHECK(frame.shapes[i].cornerRadius < static_cast<float>(plan.pillRadiusPx));
                        } else {
                            CHECK(std::fabs(frame.shapes[i].cornerRadius - static_cast<float>(plan.pillRadiusPx)) <= 1.0f);
                        }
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
                if (mode == LayoutMode::Docked) {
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

void test_hwnd_region_and_docked_guard() {
    std::printf("--- test_hwnd_region_and_docked_guard (Circles -> Docked -> Islands -> Reset) ---\n");
    HWND hwnd = CreateWindowExW(
        0, L"STATIC", L"RoundlyDockedRegionTest",
        0, 0, 0, 96, 1800, HWND_MESSAGE, nullptr, nullptr, nullptr);
    CHECK(hwnd != nullptr);
    if (!hwnd) return;

    HwndRgnDeduplicator dedup;
    TapDockedRegionGuard guard;

    // A pre-existing custom region must survive Roundly apply/unapply.
    HRGN original = CreateRectRgn(10, 10, 30, 30);
    CHECK(original && SetWindowRgn(hwnd, original, TRUE));
    {
        RgnResult customApplied;
        customApplied.useCustomRgn = true;
        customApplied.hrgn = CreateRectRgn(0, 0, 100, 20);
        bool changed = false;
        CHECK(dedup.apply_rgn(hwnd, customApplied, &changed) && changed);
        CHECK(dedup.has_applied(hwnd));

        // Identical HRGN is deduplicated without touching the window region.
        RgnResult same;
        same.useCustomRgn = true;
        same.hrgn = CreateRectRgn(0, 0, 100, 20);
        bool sameChanged = true;
        CHECK(dedup.apply_rgn(hwnd, same, &sameChanged) && !sameChanged && same.hrgn == nullptr);

        // A full-window result restores the saved original region.
        RgnResult fullWindow;
        bool restoredChanged = false;
        CHECK(dedup.apply_rgn(hwnd, fullWindow, &restoredChanged) && restoredChanged);
        HRGN probe = CreateRectRgn(0, 0, 0, 0);
        RECT box{};
        CHECK(GetWindowRgn(hwnd, probe) == SIMPLEREGION);
        CHECK(GetRgnBox(probe, &box) != NULLREGION);
        CHECK(box.left == 10 && box.top == 10 && box.right == 30 && box.bottom == 30);
        DeleteObject(probe);
    }
    dedup.restore_hwnd(hwnd);
    CHECK(!dedup.has_applied(hwnd));
    SetWindowRgn(hwnd, nullptr, TRUE);

    // Circles -> Docked -> Islands -> Reset transitions on a 200% DPI left taskbar.
    LayoutCalcInput in{};
    in.edge = TaskbarEdge::Left;
    in.dpi = 192u;
    in.widthPx = 96u;
    in.heightPx = 1800u;
    in.shadowExpandPx = kVisualBleedDips;
    in.layout = make_default_layout(LayoutMode::IndividualElements);
    in.layout.clickThroughBetweenIslands = 1u;
    in.layout.clickThroughBetweenIcons = 1u;
    auto push_el = [&](TaskbarElementKind kind, float y, float h, uint64_t handle) {
        MeasuredElement el{};
        el.kind = kind;
        el.handle = handle;
        el.visible = true;
        el.x = 0.0f; el.y = y; el.w = 96.0f; el.h = h;
        el.chrome = { 15.0f, y + 8.0f, 76.0f, 76.0f };
        el.content = { 29.0f, y + 22.0f, 48.0f, 48.0f };
        in.elements.push_back(el);
    };
    push_el(TaskbarElementKind::StartButton, 24.0f, 88.0f, 11u);
    push_el(TaskbarElementKind::AppButton, 120.0f, 88.0f, 12u);
    push_el(TaskbarElementKind::AppButton, 208.0f, 88.0f, 13u);
    push_el(TaskbarElementKind::TrayArea, 1660.0f, 110.0f, 20u);

    // 1) Circles: custom click-through HRGN applied and deduplicated.
    const RoundlyLayoutFrame circlesFrame = RgnCalculator::compute_layout_frame(in);
    {
        RgnResult circlesRgn = RgnCalculator::compute_window_rgn(in, circlesFrame);
        CHECK(circlesRgn.useCustomRgn && circlesRgn.hrgn != nullptr);
        bool changed = false;
        CHECK(dedup.apply_rgn(hwnd, circlesRgn, &changed) && changed);
        CHECK(dedup.has_applied(hwnd));
        HRGN probe = CreateRectRgn(0, 0, 0, 0);
        RECT box{};
        CHECK(GetWindowRgn(hwnd, probe) != 0);
        CHECK(GetRgnBox(probe, &box) != NULLREGION);
        DeleteObject(probe);

        RgnResult circlesAgain = RgnCalculator::compute_window_rgn(in, circlesFrame);
        bool changedAgain = true;
        CHECK(dedup.apply_rgn(hwnd, circlesAgain, &changedAgain) && !changedAgain);
    }

    // 2) Docked: guard clears the region and forgets stale dedup state; Docked frame is full-window.
    CHECK(guard.apply(dedup, hwnd, true));
    {
        HRGN probe = CreateRectRgn(0, 0, 1, 1);
        CHECK(GetWindowRgn(hwnd, probe) == 0);
        DeleteObject(probe);

        LayoutCalcInput docked = in;
        docked.layout = make_default_layout(LayoutMode::Docked);
        docked.layout.clickThroughBetweenIslands = 1u;
        const RoundlyLayoutFrame dockedFrame = RgnCalculator::compute_layout_frame(docked);
        CHECK(dockedFrame.shapeCount == 1u);
        CHECK(dockedFrame.shapes[0].x == 0.0f && dockedFrame.shapes[0].y == 0.0f);
        CHECK(dockedFrame.shapes[0].w == 96.0f && dockedFrame.shapes[0].h == 1800.0f);
        RgnResult dockedRgn = RgnCalculator::compute_window_rgn(docked, dockedFrame);
        CHECK(!dockedRgn.useCustomRgn && dockedRgn.hrgn == nullptr);
        CHECK(dedup.apply_rgn(hwnd, dockedRgn));
        probe = CreateRectRgn(0, 0, 1, 1);
        CHECK(GetWindowRgn(hwnd, probe) == 0);
        DeleteObject(probe);
    }

    // 3) Islands: leaving Docked applies a fresh click-through HRGN (never dedups stale state).
    CHECK(guard.apply(dedup, hwnd, false));
    {
        LayoutCalcInput islands = in;
        islands.layout = make_default_layout(LayoutMode::Islands);
        islands.layout.clickThroughBetweenIslands = 1u;
        islands.layout.clickThroughBetweenIcons = 0u;
        const RoundlyLayoutFrame islandsFrame = RgnCalculator::compute_layout_frame(islands);
        CHECK(islandsFrame.shapeCount >= 2u);
        RgnResult islandsRgn = RgnCalculator::compute_window_rgn(islands, islandsFrame);
        CHECK(islandsRgn.useCustomRgn && islandsRgn.hrgn != nullptr);
        bool changed = false;
        CHECK(dedup.apply_rgn(hwnd, islandsRgn, &changed) && changed);
        HRGN probe = CreateRectRgn(0, 0, 1, 1);
        CHECK(GetWindowRgn(hwnd, probe) != 0);
        DeleteObject(probe);
    }

    // 4) Reset: guard.reset() + dedup.restore_all() leaves no custom region behind.
    guard.reset();
    dedup.restore_all();
    CHECK(!dedup.has_applied(hwnd));
    {
        HRGN probe = CreateRectRgn(0, 0, 1, 1);
        CHECK(GetWindowRgn(hwnd, probe) == 0);
        DeleteObject(probe);
    }
    DestroyWindow(hwnd);
}

void test_vertical_circles_centered_alignment() {
    std::printf("--- test_vertical_circles_centered_alignment (200%% DPI left taskbar, no 5px shift) ---\n");
    LayoutCalcInput in{};
    in.edge = TaskbarEdge::Left;
    in.dpi = 192u;
    in.widthPx = 96u;
    in.heightPx = 1800u;
    in.shadowExpandPx = kVisualBleedDips;
    in.layout = make_default_layout(LayoutMode::IndividualElements);
    in.layout.clickThroughBetweenIcons = 1u;
    in.layout.clickThroughBetweenIslands = 1u;
    auto make_button = [](TaskbarElementKind kind, float y, float h, uint64_t handle, float chromeX) {
        MeasuredElement el{};
        el.kind = kind;
        el.handle = handle;
        el.visible = true;
        el.x = 0.0f; el.y = y; el.w = 96.0f; el.h = h;
        // Live 200% DPI measurement: native BackgroundElement sits at x=15..91 while the outer slot is 0..96.
        el.chrome = { chromeX, y + 8.0f, 76.0f, 76.0f };
        el.content = { chromeX + 14.0f, y + 22.0f, 48.0f, 48.0f };
        return el;
    };
    in.elements.push_back(make_button(TaskbarElementKind::StartButton, 24.0f, 88.0f, 11u, 15.0f));
    in.elements.push_back(make_button(TaskbarElementKind::AppButton, 120.0f, 88.0f, 12u, 15.0f));
    in.elements.push_back(make_button(TaskbarElementKind::AppButton, 208.0f, 88.0f, 13u, 15.0f));
    MeasuredElement tray{};
    tray.kind = TaskbarElementKind::TrayArea;
    tray.handle = 20u;
    tray.visible = true;
    tray.x = 0.0f; tray.y = 1660.0f; tray.w = 96.0f; tray.h = 110.0f;
    tray.chrome = { 10.0f, 1670.0f, 76.0f, 88.0f };
    tray.content = { 24.0f, 1690.0f, 48.0f, 48.0f };
    in.elements.push_back(tray);

    const ChromeFitPlan plan = RgnCalculator::compute_chrome_fit_plan(in);
    CHECK(plan.bandPx == 76);
    const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
    CHECK(frame.shapeCount == 4u); // Start + 2 Apps circles + unified System capsule
    for (uint32_t i = 0; i < 3u && i < frame.shapeCount; ++i) {
        const auto& s = frame.shapes[i];
        CHECK(std::fabs(s.w - 76.0f) <= 0.5f && std::fabs(s.h - 76.0f) <= 0.5f);
        // Circle aligned to measured chrome slot center x=53 -> [15, 91], not legacy [10, 86].
        CHECK(std::fabs(s.x - 15.0f) <= 0.5f);
        CHECK(s.x + s.w >= 91.0f - 0.5f);
    }

    // Protected boxes (native chrome + content) must fit inside the actual plan: no
    // protected_span_outside_actual_plan coverage failure.
    const auto protectedBoxes = tap_collect_protected_boxes(in.elements, &frame);
    CHECK(!protectedBoxes.empty());
    for (const auto& box : protectedBoxes) {
        const auto* sh = tap_best_shape_for_protected_box(
            frame.shapes, frame.shapeCount, box);
        CHECK(sh != nullptr);
        if (sh != nullptr) {
            CHECK(anim_sync::fitcheck_box_within_shape(
                box, anim_sync::RectF{ sh->x, sh->y, sh->w, sh->h },
                anim_sync::fitcheck_tolerance_px(1.5f, 2.0f), 1.0f));
        }
    }

    // Cross-axis clamp keeps the circle inside the taskbar band with a >= 4 px edge margin.
    {
        LayoutCalcInput rightEdge = in;
        rightEdge.elements.clear();
        rightEdge.elements.push_back(make_button(TaskbarElementKind::AppButton, 120.0f, 88.0f, 12u, 90.0f));
        const RoundlyLayoutFrame fRight = RgnCalculator::compute_layout_frame(rightEdge);
        CHECK(fRight.shapeCount == 1u);
        if (fRight.shapeCount == 1u) {
            CHECK(std::fabs(fRight.shapes[0].x - 16.0f) <= 0.5f); // 96 - 76 - 4 px margin
            CHECK(fRight.shapes[0].x + fRight.shapes[0].w <= 96.0f - 4.0f + 0.5f);
        }
        LayoutCalcInput leftEdge = in;
        leftEdge.elements.clear();
        leftEdge.elements.push_back(make_button(TaskbarElementKind::AppButton, 120.0f, 88.0f, 12u, -20.0f));
        const RoundlyLayoutFrame fLeft = RgnCalculator::compute_layout_frame(leftEdge);
        CHECK(fLeft.shapeCount == 1u);
        if (fLeft.shapeCount == 1u) {
            CHECK(std::fabs(fLeft.shapes[0].x - 4.0f) <= 0.5f);
        }
    }
}

void test_vertical_pill_gap_decomposition() {
    std::printf("--- test_vertical_pill_gap_decomposition (no full-height empty pipe) ---\n");
    LayoutCalcInput in{};
    in.edge = TaskbarEdge::Left;
    in.dpi = 192u;
    in.widthPx = 96u;
    in.heightPx = 1800u;
    in.shadowExpandPx = kVisualBleedDips;
    in.layout = make_default_layout(LayoutMode::ChromebookPill);
    in.layout.clickThroughBetweenIslands = 1u;
    in.layout.clickThroughBetweenIcons = 0u;
    auto make_el = [](TaskbarElementKind kind, float y, float h, uint64_t handle) {
        MeasuredElement el{};
        el.kind = kind;
        el.handle = handle;
        el.visible = true;
        el.x = 0.0f; el.y = y; el.w = 96.0f; el.h = h;
        el.chrome = { 10.0f, y + 4.0f, 76.0f, h - 8.0f };
        el.content = { 24.0f, y + h * 0.5f - 24.0f, 48.0f, 48.0f };
        return el;
    };
    in.elements = {
        make_el(TaskbarElementKind::StartButton, 8.0f, 88.0f, 11u),
        make_el(TaskbarElementKind::AppButton, 100.0f, 88.0f, 12u),
        make_el(TaskbarElementKind::AppButton, 188.0f, 88.0f, 13u),
        make_el(TaskbarElementKind::TrayArea, 1680.0f, 104.0f, 20u)
    };
    const ChromeFitPlan plan = RgnCalculator::compute_chrome_fit_plan(in);
    const float band = static_cast<float>(plan.bandPx);
    const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
    CHECK(frame.shapeCount >= 2u);
    for (uint32_t i = 0; i < frame.shapeCount; ++i) {
        CHECK(frame.shapes[i].h < 1800.0f - 3.0f * band); // no full-height empty pipe
    }
    bool coveredAtMiddle = false;
    for (uint32_t i = 0; i < frame.shapeCount; ++i) {
        const auto& s = frame.shapes[i];
        if (900.0f >= s.y && 900.0f <= s.y + s.h) coveredAtMiddle = true;
    }
    CHECK(!coveredAtMiddle);
    const RgnResult rgn = RgnCalculator::compute_window_rgn(in, frame);
    CHECK(rgn.useCustomRgn && rgn.hrgn != nullptr);
    CHECK(!RgnCalculator::hit_test(rgn, 48, 900, in.widthPx, in.heightPx));
    CHECK(RgnCalculator::hit_test(rgn, 48, 40, in.widthPx, in.heightPx));
    CHECK(RgnCalculator::hit_test(rgn, 48, 1720, in.widthPx, in.heightPx));

    // Small gap (< 3x band) keeps a single vertical capsule.
    {
        LayoutCalcInput nearIn = in;
        nearIn.elements.clear();
        nearIn.elements.push_back(make_el(TaskbarElementKind::StartButton, 8.0f, 88.0f, 11u));
        nearIn.elements.push_back(make_el(TaskbarElementKind::TrayArea, 220.0f, 104.0f, 20u));
        const RoundlyLayoutFrame nearFrame = RgnCalculator::compute_layout_frame(nearIn);
        CHECK(nearFrame.shapeCount == 1u);
    }

    // Horizontal ChromebookPill remains a single full-width capsule.
    {
        LayoutCalcInput horiz{};
        horiz.edge = TaskbarEdge::Bottom;
        horiz.dpi = 96u;
        horiz.widthPx = 1920u;
        horiz.heightPx = 48u;
        horiz.layout = make_default_layout(LayoutMode::ChromebookPill);
        MeasuredElement st{}; st.kind = TaskbarElementKind::StartButton; st.visible = true;
        st.x = 600.0f; st.y = 0.0f; st.w = 48.0f; st.h = 48.0f; st.content = { 612, 12, 24, 24 };
        MeasuredElement tr{}; tr.kind = TaskbarElementKind::TrayArea; tr.visible = true;
        tr.x = 1200.0f; tr.y = 0.0f; tr.w = 80.0f; tr.h = 48.0f; tr.content = { 1210, 14, 60, 20 };
        horiz.elements = { st, tr };
        const RoundlyLayoutFrame hFrame = RgnCalculator::compute_layout_frame(horiz);
        CHECK(hFrame.shapeCount == 1u);
    }
}

void test_islands_start_apps_tight_gap_merge() {
    std::printf("--- test_islands_start_apps_tight_gap_merge ---\n");
    auto build = [](float appGapPx) {
        LayoutCalcInput in{};
        in.edge = TaskbarEdge::Bottom;
        in.dpi = 96u;
        in.widthPx = 1200u;
        in.heightPx = 48u;
        in.shadowExpandPx = kVisualBleedDips;
        in.layout = make_default_layout(LayoutMode::Islands);
        in.layout.islandGap = 12.0f;
        in.layout.clickThroughBetweenIslands = 1u;
        in.layout.clickThroughBetweenIcons = 0u;
        MeasuredElement st{};
        st.kind = TaskbarElementKind::StartButton;
        st.visible = true;
        st.x = 100.0f; st.y = 0.0f; st.w = 48.0f; st.h = 48.0f;
        st.content = { 112.0f, 12.0f, 24.0f, 24.0f };
        MeasuredElement ap{};
        ap.kind = TaskbarElementKind::AppButton;
        ap.visible = true;
        ap.x = 148.0f + appGapPx; ap.y = 0.0f; ap.w = 44.0f; ap.h = 48.0f;
        ap.content = { ap.x + 10.0f, 12.0f, 24.0f, 24.0f };
        MeasuredElement tr{};
        tr.kind = TaskbarElementKind::TrayArea;
        tr.visible = true;
        tr.x = 600.0f; tr.y = 0.0f; tr.w = 120.0f; tr.h = 48.0f;
        tr.content = { 610.0f, 12.0f, 24.0f, 24.0f };
        in.elements = { st, ap, tr };
        return in;
    };
    // Native gap 6 px < max(minGap=4, 12*0.85=10.2) -> Start and Apps merge into one clean island.
    {
        LayoutCalcInput tight = build(6.0f);
        const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(tight);
        CHECK(frame.shapeCount == 2u);
        if (frame.shapeCount >= 2u) {
            CHECK(frame.shapes[0].x <= 100.0f + 0.5f);
            CHECK(frame.shapes[0].x + frame.shapes[0].w >= 198.0f - 0.5f);
            CHECK(frame.shapes[1].x >= 600.0f - 0.5f);
            const float gap = frame.shapes[1].x - (frame.shapes[0].x + frame.shapes[0].w);
            CHECK(gap >= 10.0f); // no pinched 4-DIP slit between Start and Apps
        }
    }
    // Gap 30 px >= threshold -> Start and Apps stay separate islands.
    {
        LayoutCalcInput wide = build(30.0f);
        const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(wide);
        CHECK(frame.shapeCount == 3u);
        if (frame.shapeCount >= 3u) {
            CHECK(frame.shapes[1].x - (frame.shapes[0].x + frame.shapes[0].w) >= 4.0f - 0.5f);
        }
    }
    // Live regression: vertical left-edge 200% DPI close animation where an AppButton's icon
    // slides off the left edge (content.x = 6 or -20) must NOT widen Apps cross-bounds,
    // must NOT transiently merge Start+Apps, and must NOT emit phantom recovery shapes.
    for (float slidingContentX : { 6.0f, -20.0f }) {
        LayoutCalcInput v{};
        v.edge = TaskbarEdge::Left;
        v.dpi = 192u;
        v.widthPx = 96u;
        v.heightPx = 1800u;
        v.shadowExpandPx = kVisualBleedDips;
        v.layout = make_default_layout(LayoutMode::Islands);
        v.layout.outerMarginEdge = 8.0f;
        v.layout.islandGap = 12.0f;
        MeasuredElement st{};
        st.kind = TaskbarElementKind::StartButton;
        st.visible = true;
        st.x = 0.0f; st.y = 0.0f; st.w = 96.0f; st.h = 110.0f;
        st.chrome = { 16.0f, 33.0f, 64.0f, 64.0f };
        st.content = { 24.0f, 41.0f, 48.0f, 48.0f };
        MeasuredElement app1{};
        app1.kind = TaskbarElementKind::AppButton;
        app1.visible = true;
        app1.x = 0.0f; app1.y = 110.0f; app1.w = 96.0f; app1.h = 88.0f;
        app1.chrome = { 16.0f, 122.0f, 64.0f, 64.0f };
        app1.content = { 24.0f, 130.0f, 48.0f, 48.0f };
        MeasuredElement app2{};
        app2.kind = TaskbarElementKind::AppButton;
        app2.visible = true;
        app2.x = 0.0f; app2.y = 198.0f; app2.w = 96.0f; app2.h = 88.0f;
        app2.chrome = { 16.0f, 210.0f, 64.0f, 64.0f };
        app2.content = { slidingContentX, 218.0f, 48.0f, 48.0f };
        MeasuredElement tr{};
        tr.kind = TaskbarElementKind::Clock;
        tr.visible = true;
        tr.isText = true;
        tr.x = 0.0f; tr.y = 1600.0f; tr.w = 96.0f; tr.h = 120.0f;
        tr.content = { 8.0f, 1620.0f, 72.0f, 80.0f };
        v.elements = { st, app1, app2, tr };
        const RoundlyLayoutFrame vf = RgnCalculator::compute_layout_frame(v);
        CHECK(vf.shapeCount == 3u);
        if (vf.shapeCount == 3u) {
            CHECK(vf.shapes[0].groupId == 1u);
            CHECK(vf.shapes[1].groupId == 2u);
            // Vertical Islands unify column width to the widest island (Tray), and sliding
            // app2.content must never widen Apps beyond the unified column or merge Start+Apps.
            CHECK(std::fabs(vf.shapes[0].x - vf.shapes[2].x) < 0.5f);
            CHECK(std::fabs(vf.shapes[1].x - vf.shapes[2].x) < 0.5f);
            CHECK(std::fabs(vf.shapes[1].w - vf.shapes[2].w) < 0.5f);
            CHECK(vf.shapes[1].y >= 121.0f);
            CHECK(vf.shapes[1].y - (vf.shapes[0].y + vf.shapes[0].h) >= 24.0f);
        }
        // When Tray fits within the 64px chrome band, sliding app2.content must NOT widen Apps at all.
        tr.content = { 24.0f, 1620.0f, 48.0f, 80.0f };
        v.elements = { st, app1, app2, tr };
        const RoundlyLayoutFrame vfNarrow = RgnCalculator::compute_layout_frame(v);
        CHECK(vfNarrow.shapeCount == 3u);
        if (vfNarrow.shapeCount == 3u) {
            CHECK(vfNarrow.shapes[1].x >= 15.0f && vfNarrow.shapes[1].w <= 65.0f);
        }
    }
}

void test_native_background_fill_sanitized_all_modes() {
    std::printf("--- test_native_background_fill_sanitized_all_modes ---\n");
    const LayoutMode modes[4] = {
        LayoutMode::Docked, LayoutMode::Islands,
        LayoutMode::ChromebookPill, LayoutMode::IndividualElements
    };
    for (LayoutMode mode : modes) {
        // Untracked opacity or any visible native opacity must be sanitized in every mode,
        // including Docked (no skip around BackgroundElement suppression).
        CHECK(native_background_fill_needs_sanitize(mode, false, 1.0));
        CHECK(native_background_fill_needs_sanitize(mode, true, 1.0));
        CHECK(native_background_fill_needs_sanitize(mode, true, 0.5));
        CHECK(native_background_fill_needs_sanitize(
            mode, true, std::numeric_limits<double>::quiet_NaN()));
        // Already sanitized (journal-owned at 0 opacity) is idempotent.
        CHECK(!native_background_fill_needs_sanitize(mode, true, kNativeBackgroundFillOpacity));
        double zeroOpacity = kNativeBackgroundFillOpacity;
        CHECK(zeroOpacity == 0.0);
    }
}

void test_tap_geometry_and_isolation() {
    std::printf("--- test_tap_geometry_and_isolation (RunningIndicator math, TrayChevron, Clock chord, Docked full-window HRGN, Foreign root) ---\n");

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

    // 3. Docked click-through HRGN: Docked always keeps the full window clickable (no custom HRGN)
    {
        LayoutCalcInput docked{};
        docked.edge = TaskbarEdge::Bottom;
        docked.dpi = 96;
        docked.widthPx = 1920;
        docked.heightPx = 48;
        docked.layout = make_default_layout(LayoutMode::Docked);
        docked.layout.clickThroughBetweenIslands = 1;
        docked.layout.clickThroughBetweenIcons = 1;
        MeasuredElement st{}; st.kind = TaskbarElementKind::StartButton; st.x = 760; st.y = 0; st.w = 48; st.h = 48; st.content = { 772, 12, 24, 24 };
        MeasuredElement tr{}; tr.kind = TaskbarElementKind::TrayArea;    tr.x = 1060; tr.y = 0; tr.w = 100; tr.h = 48; tr.content = { 1070, 14, 80, 20 };
        docked.elements = { st, tr };

        const RoundlyLayoutFrame lf = RgnCalculator::compute_layout_frame(docked);
        CHECK(lf.shapeCount == 1u);
        CHECK(lf.shapes[0].w == 1920.0f && lf.shapes[0].h == 48.0f);
        const RgnResult rgnFull = RgnCalculator::compute_window_rgn(docked, lf);
        CHECK(!rgnFull.useCustomRgn && rgnFull.hrgn == nullptr);
        CHECK(RgnCalculator::hit_test(rgnFull, 100, 24, 1920, 48));
        CHECK(RgnCalculator::hit_test(rgnFull, 784, 24, 1920, 48));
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
    std::printf("--- test_wave2_material_first (Clock split, Schema v4 codec, T1 Mica/Acrylic/Blur/Liquid, T2 hide) ---\n");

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

    // 2. R13: Compact Dock is inert; resolve_compact_dock_enabled is always false across codecs/shapes.
    {
        for (MaterialId matId : kPrimaryMaterials) {
            const uint32_t autoCode = encode_preset_schema4(matId, 35u, CompactDockPref::ThemeDefault, true);
            const uint32_t onCode   = encode_preset_schema4(matId, 35u, CompactDockPref::ExplicitOn, false);
            const uint32_t offCode  = encode_preset_schema4(matId, 35u, CompactDockPref::ExplicitOff, true);

            const LayoutMode modes[4] = {
                LayoutMode::Islands, LayoutMode::IndividualElements,
                LayoutMode::ChromebookPill, LayoutMode::Docked
            };
            for (LayoutMode mode : modes) {
                CHECK(!resolve_compact_dock_enabled(autoCode, mode));
                CHECK(!resolve_compact_dock_enabled(onCode, mode));
                CHECK(!resolve_compact_dock_enabled(offCode, mode));
            }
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
            vp.minBackgroundY = 0.238f;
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
                CHECK(treeA.glass_visual().Clip() == nullptr); // external silhouette owns the shape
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
            vpLight.minBackgroundY = 0.238f;
            vpLight.maxBackgroundY = 1.0f;
            treeA.update(vpLight);
            const float lightBlackY1 = eval_bg_luma(0.0f, treeA.last_applied_lin_y_intercept(), treeA.last_applied_lin_slope(), vpLight.tintColor, 0.08f);
            CHECK(lightBlackY1 >= 0.2375f);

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
        outlines = gs.removal_outlines(330);
        CHECK(outlines.size() == 1u);
        if (!outlines.empty()) {
            CHECK(std::fabs(outlines[0].opacity - 0.125f) <= 0.02f);
            CHECK(outlines[0].remainingMs == 30ull);
        }
        outlines = gs.removal_outlines(361);
        CHECK(outlines.empty());
        gs.prune(361);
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

        // Hidden compositor glyph on a newly opened element holds NeutralCommon (no
        // active empty circle) during native entrance, then times out to safe Hidden.
        anim_sync::RevealTracker rtHidden;
        in = {};
        in.isNew = true;
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Hidden;
        in.nowMs = 2000;
        d = rtHidden.evaluate(in);
        CHECK(d.reserveSpace && d.mode == anim_sync::BackingMode::NeutralCommon &&
              !d.hitTestActive && !d.glyphReady);
        in.nowMs = 2121;
        d = rtHidden.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden && d.timedOut && !d.hitTestActive);

        // Visible glyph + valid content-box -> 100 ms fade 0.94 -> 1
        anim_sync::RevealTracker rt2;
        in = {};
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Visible;
        in.nowMs = 3000;
        d = rt2.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Element && d.hitTestActive);
        CHECK(d.opacity == 0.0f && std::fabs(d.scale - 0.94f) <= 1e-4f);
        in.nowMs = 3050;
        d = rt2.evaluate(in);
        const float expectedMid = 1.0f - (1.0f - 0.5f) * (1.0f - 0.5f) * (1.0f - 0.5f);
        CHECK(std::fabs(d.opacity - expectedMid) <= 0.01f);
        CHECK(std::fabs(d.scale - (0.94f + 0.06f * expectedMid)) <= 0.01f);
        in.nowMs = 3100;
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

        // Removal: numeric outline 60 ms, scale 1.00 -> 0.94, no hit-test, then hidden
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
        CHECK(std::fabs(d.scale - 1.0f) <= 1e-4f);
        in.nowMs = 6130;
        d = rt5.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::RemovalOutline && std::fabs(d.opacity - 0.125f) <= 0.02f);
        CHECK(std::fabs(d.scale - (1.0f - 0.06f * anim_sync::ease_out_cubic(0.5f))) <= 1e-4f);
        in.nowMs = 6161;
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

    // FITCHECK keeps DIP-authored tolerances at every DPI. The live Clock case
    // [8,1179 57x118] inside [10,871 76x443] is exactly a 1 DIP left inset at 200%.
    {
        CHECK(anim_sync::fitcheck_tolerance_px(1.0f, 1.0f) == 1.0f);
        CHECK(anim_sync::fitcheck_tolerance_px(1.0f, 1.5f) == 1.5f);
        CHECK(anim_sync::fitcheck_tolerance_px(1.0f, 2.0f) == 2.0f);
        const anim_sync::RectF clock200{ 8.0f, 1179.0f, 57.0f, 118.0f };
        const anim_sync::RectF system200{ 10.0f, 871.0f, 76.0f, 443.0f };
        CHECK(anim_sync::fitcheck_box_within_shape(clock200, system200, 1.0f, 2.0f));
        const anim_sync::RectF clock100{ 4.0f, 589.5f, 28.5f, 59.0f };
        const anim_sync::RectF system100{ 5.0f, 435.5f, 38.0f, 221.5f };
        CHECK(anim_sync::fitcheck_box_within_shape(clock100, system100, 1.0f, 1.0f));
        const anim_sync::RectF outside200{ 7.0f, 1179.0f, 57.0f, 118.0f };
        CHECK(!anim_sync::fitcheck_box_within_shape(outside200, system200, 1.0f, 2.0f));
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

        // R14-W3 indicator anti-jitter: max main limit derives from chord only and is
        // written once per circlePx change, never from measured post-write feedback.
        const double maxAt48 = anim_sync::running_indicator_max_main_from_chord(16, 2.0f);
        CHECK(maxAt48 == 8.0);
        CHECK(anim_sync::running_indicator_max_main_from_chord(8, 2.0f) == 4.0);
        CHECK(!anim_sync::running_indicator_max_main_needs_write(maxAt48, 8.0));
        CHECK(anim_sync::running_indicator_max_main_needs_write(maxAt48, 4.0));
        CHECK(anim_sync::running_indicator_max_main_needs_write(-1.0, 8.0));
        const anim_sync::RunningIndicatorLimitState maxState{ 3, -1.0, -1.0, 48, 8.0 };
        CHECK(anim_sync::resolve_running_indicator_max_main(maxState, 48, 4.0) == 8.0);
        CHECK(anim_sync::resolve_running_indicator_max_main(maxState, 40, 6.0) == 6.0);
        anim_sync::GeometryStore geometry;
        unsigned writes = 0u;
        for (int tick = 0; tick < 120; ++tick) {
            auto& cache = geometry.indicator_limit(1, 42);
            const int diameter = tick < 60 ? 48 : 40;
            const double measuredLimit = (tick % 2 ? 7.0 : 8.0) * diameter / 48.0;
            const double desired = anim_sync::resolve_running_indicator_max_main(cache, diameter, measuredLimit);
            if (anim_sync::running_indicator_max_main_needs_write(cache.appliedMaxMainDips, desired)) {
                ++writes;
                cache.appliedCirclePx = diameter;
                cache.appliedMaxMainDips = desired;
            }
        }
        CHECK(writes == 2u);
        CHECK(geometry.indicator_limit(2, 42).appliedCirclePx == 0);
        geometry.invalidate_root(1);
        CHECK(geometry.indicator_limit(1, 42).appliedCirclePx == 0);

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
        for (size_t i = 1; i < rgn.rgnRects.size(); ++i) {
            const int gap = rgn.rgnRects[i].top - rgn.rgnRects[i - 1].bottom;
            if (gap > 0) CHECK(gap >= 6);
        }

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

    // Transient daemon NoCaps rejections back off without disabling the channel.
    {
        CHECK(kTapMotionRejectMaxAttempts == 8u);
        CHECK(tap_motion_retry_allowed(0u) && tap_motion_retry_allowed(7u));
        CHECK(!tap_motion_retry_allowed(8u));
        CHECK(tap_motion_reject_retry_delay_ms(0u) == 50u);
        CHECK(tap_motion_reject_retry_delay_ms(1u) == 100u);
        CHECK(tap_motion_reject_retry_delay_ms(2u) == 200u);
        CHECK(tap_motion_reject_retry_delay_ms(3u) == 400u);
        CHECK(tap_motion_reject_retry_delay_ms(4u) == 800u);
        CHECK(tap_motion_reject_retry_delay_ms(7u) == 800u);
    }

    // Static surface readiness is one-shot per layout; retries are bounded and backed off.
    {
        TapStaticSurfacePlanGate gate;
        CHECK(gate.should_attempt(1001u, 77u, 1000u, false));
        CHECK(!gate.should_attempt(1001u, 77u, 1100u, false));
        CHECK(!gate.should_attempt(1001u, 77u, 1499u, false));
        CHECK(gate.should_attempt(1001u, 77u, 1500u, false));
        gate.note_ready(1001u);
        CHECK(!gate.should_attempt(1001u, 77u, 10000u, true)); // Ready pending handoff
        CHECK(gate.should_attempt(1001u, 77u, 10000u, false)); // lost Ready re-arms on same layout
        CHECK(!gate.should_attempt(1001u, 77u, 10100u, false)); // backoff applies after re-arm
        CHECK(gate.should_attempt(1001u, 78u, 10000u, false));
        gate.reset(1001u);
        CHECK(gate.should_attempt(1001u, 78u, 10001u, false));

        TapStaticSurfacePlanGate bounded;
        for (uint32_t i = 0u; i < kTapStaticSurfacePlanRetryMaxAttempts; ++i) {
            CHECK(bounded.should_attempt(1002u, 90u, 1000u + i * kTapStaticSurfacePlanRetryDelayMs, false));
        }
        CHECK(!bounded.should_attempt(1002u, 90u, 10000u, false));
        CHECK(bounded.should_attempt(1002u, 91u, 10000u, false));
    }

    // Ready is scoped to one surface binding and one Prepare. Released/reset/handle
    // replacement must force a fresh Ready even when monitorKey and epoch stay equal.
    {
        TapSurfaceBindingState binding;
        TapReadyBinding ready{};
        SourceSwitchState source{};
        RoundlySurfaceStatePayload readyA{};
        readyA.monitorKey = 1001u;
        readyA.epoch = 7u;
        readyA.generation = 3u;
        readyA.transitionId = 100u;
        readyA.state = static_cast<uint32_t>(SurfaceStateKind::Ready);

        const uint64_t serialA = binding.begin_transfer(0xAAAu);
        CHECK(serialA != 0u && binding.pending() && !binding.valid());
        CHECK(binding.bind(serialA));
        CHECK(source_switch_begin(source, 1001u, 7u, 3u, 100u, 1000u, 150u));
        CHECK(tap_accept_surface_ready(binding, ready, source, serialA, readyA, 1010u, 1000u));
        CHECK(tap_ready_binding_usable(binding, ready, 7u, false));

        // A new generation on the same bound surface may keep the old Ready visible.
        CHECK(source_switch_begin(source, 1001u, 7u, 4u, 101u, 1100u, 150u));
        CHECK(tap_ready_binding_usable(binding, ready, 7u, false));
        RoundlySurfaceStatePayload readyB = readyA;
        readyB.generation = 4u;
        readyB.transitionId = 101u;
        CHECK(tap_accept_surface_ready(binding, ready, source, serialA, readyB, 1110u, 1000u));
        CHECK(ready.bindingSerial == serialA && ready.state.transitionId == 101u);

        // T2 -> T1 -> T2: Released invalidates Ready; the old Ready cannot arm a new switch.
        ready = {};
        source = {};
        CHECK(!tap_accept_surface_ready(binding, ready, source, serialA, readyB, 1200u, 1000u));
        CHECK(source_switch_begin(source, 1001u, 7u, 5u, 102u, 1300u, 150u));
        CHECK(!tap_accept_surface_ready(binding, ready, source, serialA, readyB, 1310u, 1000u));
        RoundlySurfaceStatePayload readyC = readyB;
        readyC.generation = 5u;
        readyC.transitionId = 102u;
        CHECK(tap_accept_surface_ready(binding, ready, source, serialA, readyC, 1320u, 1000u));

        // Handle replacement before Ready invalidates both the binding and the old Prepare.
        const uint64_t serialB = binding.begin_transfer(0xBBBu);
        CHECK(serialB != serialA && !binding.valid());
        ready = {};
        source = {};
        CHECK(!tap_accept_surface_ready(binding, ready, source, serialA, readyC, 1400u, 1000u));
        CHECK(source_switch_begin(source, 1001u, 7u, 6u, 103u, 1500u, 150u));
        CHECK(!tap_accept_surface_ready(binding, ready, source, serialA, readyC, 1510u, 1000u));
        CHECK(binding.bind(serialB));
        RoundlySurfaceStatePayload readyD = readyC;
        readyD.generation = 6u;
        readyD.transitionId = 103u;
        CHECK(!tap_accept_surface_ready(binding, ready, source, serialA, readyD, 1520u, 1000u));
        CHECK(tap_accept_surface_ready(binding, ready, source, serialB, readyD, 1530u, 1000u));
        CHECK(tap_ready_binding_usable(binding, ready, 7u, false));

        // Reset/late Ready and Failed are never usable.
        source = {};
        CHECK(!tap_accept_surface_ready(binding, ready, source, serialB, readyD, 1600u, 1000u));
        CHECK(!tap_ready_binding_usable(binding, ready, 8u, false));
        CHECK(!tap_ready_binding_usable(binding, ready, 7u, true));
        binding.invalidate();
        CHECK(!tap_ready_binding_usable(binding, ready, 7u, false));
    }

    // Motion diagnostics cannot rotate the log during a protocol loop.
    {
        TapMotionLogLimiter limiter;
        for (uint32_t i = 0; i < TapMotionLogLimiter::kMaxLinesPerWindow; ++i) {
            CHECK(limiter.allow(1001u, 1000u));
        }
        CHECK(!limiter.allow(1001u, 1100u));
        CHECK(limiter.allow(1002u, 1100u));
        CHECK(limiter.allow(1001u, 1000u + TapMotionLogLimiter::kWindowMs));
        limiter.reset();
        CHECK(limiter.allow(1001u, 1100u));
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

void test_v13_motion_adapter() {
    std::printf("--- v1.3 S3 motion adapter (routed input, FIFO, contours, glyphs, handoff) ---\n");

    auto pointer = [](MotionPointerPhase phase, float x, uint32_t monitorKey = 1001u,
                      uint32_t epoch = 7u, uint32_t generation = 3u, uint64_t qpc = 100u) {
        RoundlyMotionPointerPayload p{};
        p.monitorKey = monitorKey;
        p.epoch = epoch;
        p.generation = generation;
        p.phase = static_cast<uint32_t>(phase);
        p.xPx = x;
        p.yPx = 12.0f;
        p.qpc = qpc;
        return p;
    };

    // FIFO preserves barriers and coalesces only adjacent Move records.
    {
        TapPointerFifo fifo;
        CHECK(fifo.post(pointer(MotionPointerPhase::Move, 1.0f)));
        CHECK(!fifo.post(pointer(MotionPointerPhase::Move, 2.0f)));
        CHECK(!fifo.post(pointer(MotionPointerPhase::Down, 3.0f)));
        CHECK(!fifo.post(pointer(MotionPointerPhase::Move, 4.0f)));
        CHECK(!fifo.post(pointer(MotionPointerPhase::Up, 5.0f)));
        CHECK(!fifo.post(pointer(MotionPointerPhase::Leave, 0.0f)));
        RoundlyMotionPointerPayload batch[8]{};
        const size_t count = fifo.take_batch(1001u, batch, 8u);
        CHECK(count == 5u);
        CHECK(count > 0u && batch[0].phase == static_cast<uint32_t>(MotionPointerPhase::Move) && batch[0].xPx == 2.0f);
        CHECK(count > 1u && batch[1].phase == static_cast<uint32_t>(MotionPointerPhase::Down));
        CHECK(count > 2u && batch[2].phase == static_cast<uint32_t>(MotionPointerPhase::Move));
        CHECK(count > 3u && batch[3].phase == static_cast<uint32_t>(MotionPointerPhase::Up));
        CHECK(count > 4u && batch[4].phase == static_cast<uint32_t>(MotionPointerPhase::Leave));
        CHECK(!fifo.has_pending(1001u) && fifo.wake_count() == 1u);
    }

    // A wake drains at most eight records and rearms while work remains.
    {
        TapPointerFifo fifo;
        for (uint32_t i = 0; i < 20u; ++i) {
            fifo.post(pointer(static_cast<MotionPointerPhase>((i % 2u) + 2u),
                static_cast<float>(i), 1001u, 7u, 3u, 100u + i));
        }
        RoundlyMotionPointerPayload batch[8]{};
        CHECK(fifo.take_batch(1001u, batch, 8u) == 8u);
        CHECK(fifo.pending_count(1001u) == 12u && fifo.has_pending(1001u));
        CHECK(fifo.rearm_wake(1001u));
        CHECK(fifo.take_batch(1001u, batch, 8u) == 8u);
        CHECK(fifo.pending_count(1001u) == 4u);
        CHECK(fifo.take_batch(1001u, batch, 8u) == 4u);
        CHECK(!fifo.has_pending(1001u));
    }

    // Overflow first removes an intermediate Move; otherwise it emits Cancel and waits for Down.
    {
        TapPointerFifo fifo;
        fifo.post(pointer(MotionPointerPhase::Down, 0.0f));
        fifo.post(pointer(MotionPointerPhase::Move, 1.0f));
        for (uint32_t i = 0; i < 29u; ++i) fifo.post(pointer(MotionPointerPhase::Up, 2.0f));
        fifo.post(pointer(MotionPointerPhase::Leave, 0.0f));
        CHECK(fifo.pending_count(1001u) == TapPointerFifo::kCapacityPerMonitor);
        fifo.post(pointer(MotionPointerPhase::Down, 3.0f));
        CHECK(fifo.pending_count(1001u) == TapPointerFifo::kCapacityPerMonitor);
        CHECK(fifo.dropped_count(1001u) == 1u && fifo.overflow_count() == 0u);
        RoundlyMotionPointerPayload out{};
        CHECK(fifo.take_batch(1001u, &out, 1u) == 1u &&
            out.phase == static_cast<uint32_t>(MotionPointerPhase::Down));

        TapPointerFifo hardOverflow;
        for (uint32_t i = 0; i < TapPointerFifo::kCapacityPerMonitor; ++i) {
            hardOverflow.post(pointer(MotionPointerPhase::Up, static_cast<float>(i)));
        }
        hardOverflow.post(pointer(MotionPointerPhase::Move, 99.0f));
        CHECK(hardOverflow.waiting_for_down(1001u) && hardOverflow.overflow_count() == 1u);
        hardOverflow.post(pointer(MotionPointerPhase::Up, 100.0f));
        CHECK(hardOverflow.pending_count(1001u) == 1u);
        hardOverflow.post(pointer(MotionPointerPhase::Down, 101.0f));
        RoundlyMotionPointerPayload batch[2]{};
        CHECK(hardOverflow.take_batch(1001u, batch, 2u) == 2u);
        CHECK(batch[0].phase == static_cast<uint32_t>(MotionPointerPhase::Cancel));
        CHECK(batch[1].phase == static_cast<uint32_t>(MotionPointerPhase::Down));
        CHECK(!hardOverflow.waiting_for_down(1001u));
    }

    // Monitor queues are independent.
    {
        TapPointerFifo fifo;
        fifo.post(pointer(MotionPointerPhase::Down, 1.0f, 1001u));
        fifo.post(pointer(MotionPointerPhase::Down, 2.0f, 1002u));
        RoundlyMotionPointerPayload out{};
        CHECK(fifo.take_batch(1002u, &out, 1u) == 1u && out.monitorKey == 1002u);
        CHECK(fifo.has_pending(1001u) && !fifo.has_pending(1002u));
    }

    // Coordinates are physical pixels relative to the real background; (0,0) is valid.
    {
        float x = -1.0f;
        float y = -1.0f;
        CHECK(tap_pointer_to_background_px(10.0f, 20.0f, 3.0f, 4.0f, 1.5f, x, y));
        CHECK(x == 12.0f && y == 26.0f);
        CHECK(tap_pointer_to_background_px(0.0f, 0.0f, 3.0f, 4.0f, 1.5f, x, y));
        CHECK(x == -3.0f && y == -4.0f);
        CHECK(!tap_pointer_to_background_px(std::numeric_limits<float>::quiet_NaN(), 0.0f,
            0.0f, 0.0f, 1.0f, x, y));
        CHECK(tap_pointer_to_background_dip(10.0f, 20.0f, 3.0f, 4.0f, 1.5f, x, y));
        CHECK(x == 8.0f && std::fabs(y - (26.0f / 1.5f)) < 1e-4f);
    }

    // Pointer identity: right click is ignored, Move does not clear press, terminal phases do.
    {
        TapPointerState state;
        CHECK(!state.on_enter(4u, false));
        CHECK(state.on_enter(4u, true));
        CHECK(!state.on_press(4u, true, true, false));
        CHECK(state.on_press(4u, true, false, false));
        CHECK(state.on_move(4u, true) && state.pressed());
        CHECK(!state.on_move(5u, true) && state.pressed());
        CHECK(!state.on_release(5u) && state.pressed());
        CHECK(state.on_release(4u) && !state.pressed());
        CHECK(state.on_press(4u, true, false, false));
        CHECK(state.on_leave() && !state.pressed() && !state.hovered());
        CHECK(state.on_press(4u, true, false, false));
        CHECK(state.on_capture_lost() && !state.pressed());
    }

    auto makeFrame = [](uint32_t count, float offset) {
        RoundlyLayoutFrame frame{};
        frame.protocolVersion = kProtocolVersion;
        frame.monitorIndex = 1001u;
        frame.dpi = 96u;
        frame.widthPx = 1920u;
        frame.heightPx = 48u;
        frame.shapeCount = count;
        for (uint32_t i = 0; i < count && i < kMaxShapes; ++i) {
            auto& s = frame.shapes[i];
            s.x = offset + static_cast<float>(i) * 50.0f;
            s.y = 4.0f;
            s.w = 40.0f;
            s.h = 40.0f;
            s.cornerRadius = 12.0f;
            s.squircleExp = 4.0f;
            s.groupId = 2u;
            s.flags = kShapeFlagElement | roundly::kShapeFlagNoBleed;
        }
        return frame;
    };
    auto readyFor = [](const RoundlyLayoutFrame& frame, uint64_t tokenBase) {
        std::vector<TapMotionElement> ready;
        for (uint32_t i = 0; i < frame.shapeCount && i < kMaxShapes; ++i) {
            const auto& s = frame.shapes[i];
            TapMotionElement e{};
            e.token = tokenBase + i;
            e.role = static_cast<uint32_t>(MotionRole::AppButton);
            e.to = anim_sync::RectF{ s.x, s.y, s.w, s.h };
            ready.push_back(e);
        }
        return ready;
    };

    // Real layout contours keep groupId/flags/order and stable tokens.
    {
        RoundlyLayoutFrame frameA = makeFrame(2u, 10.0f);
        auto readyA = readyFor(frameA, 100u);
        const TapLayoutSnapshot snapA = make_tap_layout_snapshot(frameA, readyA, 1001u, false);
        CHECK(snapA.shapes.size() == 2u && snapA.shapes[0].token == 100u && snapA.shapes[1].token == 101u);
        auto recordsA = build_tap_layout_motion_records(nullptr, snapA, 1001u);
        CHECK(recordsA.size() == 2u &&
            recordsA[0].action == static_cast<uint32_t>(MotionAction::Appear) &&
            recordsA[1].action == static_cast<uint32_t>(MotionAction::Appear));
        CHECK(recordsA[0].to.groupId == 2u && recordsA[0].to.flags == (kShapeFlagElement | roundly::kShapeFlagNoBleed));

        RoundlyLayoutFrame frameB = makeFrame(2u, 20.0f);
        auto readyB = readyFor(frameB, 100u);
        const TapLayoutSnapshot snapB = make_tap_layout_snapshot(frameB, readyB, 1001u, false);
        auto recordsB = build_tap_layout_motion_records(&snapA, snapB, 1001u);
        CHECK(recordsB.size() == 2u && recordsB[0].token == 100u && recordsB[1].token == 101u);
        CHECK(recordsB[0].action == static_cast<uint32_t>(MotionAction::Move));
        CHECK(recordsB[0].from.x == 10.0f && recordsB[0].to.x == 20.0f);
        CHECK(recordsB[0].from.flags == recordsB[0].to.flags);
    }

    // Static T2 readiness uses the real layout with identical from/to contours. It must
    // not depend on glyph readiness or replace the multi-island geometry with one union box.
    {
        RoundlyLayoutFrame frame = makeFrame(3u, 10.0f);
        const auto records = build_tap_static_surface_records(frame, 1001u);
        CHECK(records.size() == frame.shapeCount);
        for (uint32_t i = 0; i < records.size(); ++i) {
            CHECK(records[i].token != 0u);
            CHECK(records[i].action == static_cast<uint32_t>(MotionAction::Move));
            CHECK(motion_shape_rect_equal(records[i].from, records[i].to));
            CHECK(records[i].to.groupId == frame.shapes[i].groupId);
            CHECK(records[i].to.flags == frame.shapes[i].flags);
            CHECK(records[i].to.x == frame.shapes[i].x && records[i].to.w == frame.shapes[i].w);
            if (i > 0u) CHECK(records[i - 1u].token != records[i].token);
        }
        TapMotionPlanState state(7u);
        RoundlyMotionPlanHeader header{};
        std::vector<RoundlyMotionPlanRecord> built;
        CHECK(state.build_plan(1001u, 7001u, kTapStaticSurfacePlanDurationMs,
            1000u, records, header, built));
        CHECK(header.generation == 1u && header.count == records.size());
        CHECK(is_valid_motion_plan(header, built.data(), motion_plan_wire_size(header.count)));
        CHECK(build_tap_static_surface_records(frame, 0u).empty());
    }

    // No ready glyph means no active contour and no phantom record.
    {
        RoundlyLayoutFrame frame = makeFrame(1u, 10.0f);
        const TapLayoutSnapshot snap = make_tap_layout_snapshot(frame, {}, 1001u, false);
        CHECK(snap.shapes.size() == 1u && snap.shapes[0].token == 0u);
        CHECK(build_tap_layout_motion_records(nullptr, snap, 1001u).empty());
    }

    // Docked remains one continuous Background contour through a move.
    {
        RoundlyLayoutFrame docked{};
        docked.protocolVersion = kProtocolVersion;
        docked.monitorIndex = 1001u;
        docked.widthPx = 1920u;
        docked.heightPx = 48u;
        docked.shapeCount = 1u;
        docked.shapes[0] = RoundlyShapeRect{ 0.0f, 0.0f, 1920.0f, 48.0f, 0.0f, 2.0f, 0u, kShapeFlagIsland };
        const TapLayoutSnapshot snap = make_tap_layout_snapshot(docked, {}, 1001u, true);
        auto records = build_tap_layout_motion_records(nullptr, snap, 1001u);
        CHECK(records.size() == 1u && records[0].role == static_cast<uint32_t>(MotionRole::Background));
        CHECK(records[0].to.w == 1920.0f && records[0].to.h == 48.0f);
        const anim_sync::RectF fullDocked{ 0.0f, 0.0f, 1920.0f, 48.0f };
        const anim_sync::RectF splitDocked{ 0.0f, 0.0f, 960.0f, 48.0f };
        CHECK(anim_sync::docked_layout_continuous(&fullDocked, 1u, 1920.0f, 48.0f));
        CHECK(!anim_sync::docked_layout_continuous(&splitDocked, 1u, 1920.0f, 48.0f));
    }

    // Docked layout uses HWND dimensions on every edge/DPI even if the last
    // BackgroundControl Arrange pass still reports a stale half/80% size.
    {
        const TaskbarEdge edges[4] = {
            TaskbarEdge::Left, TaskbarEdge::Top, TaskbarEdge::Right, TaskbarEdge::Bottom
        };
        const uint32_t dpis[2] = { 96u, 192u };
        for (TaskbarEdge edge : edges) {
            for (uint32_t dpi : dpis) {
                const uint32_t scale = dpi / 96u;
                const bool vertical = RgnCalculator::is_vertical_edge(edge);
                const uint32_t winW = vertical ? 48u * scale : 1440u * scale;
                const uint32_t winH = vertical ? 1440u * scale : 48u * scale;
                const TapBackgroundGeometry resolved = tap_background_geometry_for_mode(
                    LayoutMode::Docked, winW, winH,
                    static_cast<float>(winW) * 0.5f,
                    static_cast<float>(winH) * 0.8f,
                    12.0f, 34.0f);
                CHECK(resolved.widthPx == static_cast<float>(winW));
                CHECK(resolved.heightPx == static_cast<float>(winH));
                CHECK(resolved.originX == 0.0f && resolved.originY == 0.0f);

                LayoutCalcInput in{};
                in.edge = edge;
                in.dpi = dpi;
                in.widthPx = static_cast<uint32_t>(resolved.widthPx);
                in.heightPx = static_cast<uint32_t>(resolved.heightPx);
                in.layout = make_default_layout(LayoutMode::Docked);
                const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
                CHECK(frame.shapeCount == 1u);
                CHECK(frame.shapes[0].x == 0.0f && frame.shapes[0].y == 0.0f);
                CHECK(frame.shapes[0].w == static_cast<float>(winW));
                CHECK(frame.shapes[0].h == static_cast<float>(winH));
                const RgnResult rgn = RgnCalculator::compute_window_rgn(in, frame);
                CHECK(!rgn.useCustomRgn);
            }
        }
    }

    // Regression: v1.2 dedup restored a saved 48x1440 HRGN after Circles/Islands.
    // Docked must clear it, and leaving Docked must not dedup against that stale HRGN.
    {
        const LayoutMode modes[2] = { LayoutMode::IndividualElements, LayoutMode::Islands };
        for (LayoutMode mode : modes) {
            HWND hwnd = CreateWindowExW(
                0, L"STATIC", L"RoundlyDockedRegionTest",
                0, 0, 0, 96, 1800, HWND_MESSAGE, nullptr, nullptr, nullptr);
            CHECK(hwnd != nullptr);
            if (!hwnd) continue;

            HwndRgnDeduplicator dedup;
            TapDockedRegionGuard guard;
            HRGN original = CreateRectRgn(0, 0, 48, 1440);
            CHECK(original != nullptr);
            if (original) {
                CHECK(SetWindowRgn(hwnd, original, TRUE) != 0);
            }

            LayoutCalcInput in = make_edge_input(TaskbarEdge::Left, mode);
            in.dpi = 192u;
            in.widthPx = 96u;
            in.heightPx = 1800u;
            in.shadowExpandPx *= 2.0f;
            for (MeasuredElement& el : in.elements) {
                el.x *= 2.0f; el.y *= 2.0f; el.w *= 2.0f; el.h *= 2.0f;
                el.chrome.x *= 2.0f; el.chrome.y *= 2.0f;
                el.chrome.w *= 2.0f; el.chrome.h *= 2.0f;
                el.content.x *= 2.0f; el.content.y *= 2.0f;
                el.content.w *= 2.0f; el.content.h *= 2.0f;
            }
            const RoundlyLayoutFrame floatingFrame = RgnCalculator::compute_layout_frame(in);
            RgnResult floating = RgnCalculator::compute_window_rgn(in, floatingFrame);
            CHECK(floating.useCustomRgn && floating.hrgn != nullptr);
            if (mode == LayoutMode::Islands) {
                for (size_t i = 1; i < floating.rgnRects.size(); ++i) {
                    const int gap = floating.rgnRects[i].top - floating.rgnRects[i - 1].bottom;
                    if (gap > 0) CHECK(gap >= 6);
                }
            }
            CHECK(dedup.apply_rgn(hwnd, floating));

            // Reproduce the v1.2 regression before applying the Docked guard:
            // an empty Docked result restores the saved partial original region.
            RgnResult legacyDocked;
            CHECK(dedup.apply_rgn(hwnd, legacyDocked));
            HRGN probe = CreateRectRgn(0, 0, 1, 1);
            RECT legacyBox{};
            CHECK(probe != nullptr);
            if (probe) {
                CHECK(GetWindowRgn(hwnd, probe) == SIMPLEREGION);
                CHECK(GetRgnBox(probe, &legacyBox) != NULLREGION);
                CHECK(legacyBox.left == 0 && legacyBox.top == 0 &&
                    legacyBox.right == 48 && legacyBox.bottom == 1440);
                DeleteObject(probe);
            }

            CHECK(guard.apply(dedup, hwnd, true));
            probe = CreateRectRgn(0, 0, 1, 1);
            CHECK(probe != nullptr);
            if (probe) {
                CHECK(GetWindowRgn(hwnd, probe) == 0);
                DeleteObject(probe);
            }

            CHECK(guard.apply(dedup, hwnd, false));
            RgnResult floatingAgain = RgnCalculator::compute_window_rgn(in, floatingFrame);
            CHECK(dedup.apply_rgn(hwnd, floatingAgain));
            probe = CreateRectRgn(0, 0, 1, 1);
            CHECK(probe != nullptr);
            if (probe) {
                CHECK(GetWindowRgn(hwnd, probe) != 0);
                DeleteObject(probe);
            }
            CHECK(guard.apply(dedup, hwnd, true));
            probe = CreateRectRgn(0, 0, 1, 1);
            if (probe) {
                CHECK(GetWindowRgn(hwnd, probe) == 0);
                DeleteObject(probe);
            }
            guard.reset();
            dedup.restore_hwnd(hwnd);
            DestroyWindow(hwnd);
        }
    }

    // More than 64 real contours falls back to one whole-scene dissolve, never truncation.
    // Use island (non-element) contours so departing removals are counted too.
    {
        RoundlyLayoutFrame frameA = makeFrame(kMaxShapes, 0.0f);
        RoundlyLayoutFrame frameB = makeFrame(kMaxShapes, 5000.0f);
        for (uint32_t i = 0; i < kMaxShapes; ++i) {
            frameA.shapes[i].flags = kShapeFlagIsland;
            frameB.shapes[i].flags = kShapeFlagIsland;
            frameB.shapes[i].groupId = 3u;
        }
        auto readyA = readyFor(frameA, 1000u);
        auto readyB = readyFor(frameB, 2000u);
        const TapLayoutSnapshot snapA = make_tap_layout_snapshot(frameA, readyA, 1001u, false);
        const TapLayoutSnapshot snapB = make_tap_layout_snapshot(frameB, readyB, 1001u, false);
        auto records = build_tap_layout_motion_records(&snapA, snapB, 1001u);
        CHECK(records.size() == 1u && records[0].role == static_cast<uint32_t>(MotionRole::Background));
        CHECK(records[0].action == static_cast<uint32_t>(MotionAction::Dissolve));
    }

    // Glyph readiness is immediate for coverage, while reveal opacity may still animate.
    {
        anim_sync::RevealTracker tracker;
        anim_sync::RevealInput in{};
        in.isNew = true;
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Visible;
        in.glyphAlreadyVisible = true;
        in.staggerIndex = 5u;
        in.nowMs = 1000u;
        auto decision = tracker.evaluate(in);
        CHECK(decision.mode == anim_sync::BackingMode::Element && decision.glyphReady);
        CHECK(decision.coverage == 1.0f && decision.opacity == 0.0f);
        in.nowMs = 1080u;
        decision = tracker.evaluate(in);
        CHECK(decision.opacity > 0.8f && decision.coverage == 1.0f);
        in.removing = true;
        in.nowMs = 1100u;
        decision = tracker.evaluate(in);
        CHECK(decision.mode == anim_sync::BackingMode::RemovalOutline && !decision.hitTestActive);
        in.removing = false;
        in.nowMs = 1120u;
        decision = tracker.evaluate(in);
        CHECK(decision.mode == anim_sync::BackingMode::Element && decision.coverage == 1.0f);
        CHECK(decision.opacity >= 0.8f && decision.scale > 0.99f);
    }

    // Failed plus late Ready during press keeps alpha=1 and WUC owns the only glint.
    {
        SourceSwitchState source{};
        CHECK(source_switch_begin(source, 1001u, 7u, 3u, 99u, 1000u, 150u));
        CHECK(source_switch_on_failed(source, 99u));
        CHECK(!source_switch_on_ready(source, 7u, 3u, 99u, true, 1010u));
        auto failed = sample_tap_handoff(source, true, true, true, 1.0f, 1.0f, 1010u, 1000u);
        CHECK(!failed.externalVisible && failed.pressActive);
        CHECK(failed.oldAlpha == 1.0f && failed.newAlpha == 0.0f && failed.totalAlpha == 1.0f);
        CHECK(failed.highlightSource == HighlightSource::Wuc);

        CHECK(source_switch_begin(source, 1001u, 7u, 4u, 100u, 1100u, 150u));
        CHECK(source_switch_on_ready(source, 7u, 4u, 100u, true, 1110u));
        auto blending = sample_tap_handoff(source, false, true, true, 1.0f, 1.0f, 1185u, 1000u);
        CHECK(blending.externalVisible && blending.pressActive);
        CHECK(std::fabs(blending.oldAlpha - 0.5f) < 1e-4f);
        CHECK(std::fabs(blending.newAlpha - 0.5f) < 1e-4f);
        CHECK(std::fabs(blending.totalAlpha - 1.0f) < 1e-4f);
        CHECK(blending.highlightSource == HighlightSource::None);
        auto settled = sample_tap_handoff(source, false, true, true, 1.0f, 1.0f, 1270u, 1000u);
        CHECK(settled.highlightSource == HighlightSource::Shader);
    }

    // Local T1 states follow clipRects order, preserve neighbors and carry pointer weights by token.
    {
        std::vector<TapLayoutShape> shapes(3u);
        shapes[0].token = 101u;
        shapes[0].role = static_cast<uint32_t>(MotionRole::StartButton);
        shapes[0].shape = RoundlyShapeRect{ 10.0f, 5.0f, 38.0f, 38.0f, 19.0f, 2.0f, 1u, kShapeFlagElement };
        shapes[1].token = 102u;
        shapes[1].role = static_cast<uint32_t>(MotionRole::AppButton);
        shapes[1].shape = RoundlyShapeRect{ 60.0f, 6.0f, 160.0f, 36.0f, 18.0f, 3.8f, 2u, kShapeFlagElement };
        shapes[2].token = 103u;
        shapes[2].role = static_cast<uint32_t>(MotionRole::AppButton);
        shapes[2].shape = RoundlyShapeRect{ 240.0f, 6.0f, 160.0f, 36.0f, 18.0f, 3.8f, 2u, kShapeFlagElement };
        const std::vector<SquircleRect> clipRects = {
            { 10.0f, 5.0f, 38.0f, 38.0f, 19.0f, 2.0f },
            { 60.0f, 6.0f, 160.0f, 36.0f, 18.0f, 3.8f },
            { 240.0f, 6.0f, 160.0f, 36.0f, 18.0f, 3.8f }
        };
        std::unordered_set<uint64_t> glyphReady{ 101u, 102u };

        MotionSample sample{};
        sample.count = 3u;
        sample.progress = 0.5f;
        sample.active = true;
        sample.shapes[0].token = 101u;
        sample.shapes[0].role = static_cast<uint32_t>(MotionRole::StartButton);
        sample.shapes[0].action = static_cast<uint32_t>(MotionAction::Appear);
        sample.shapes[0].from = RoundlyShapeRect{ 11.14f, 5.94f, 35.72f, 35.72f, 17.86f, 2.0f, 1u, kShapeFlagElement };
        sample.shapes[0].to = shapes[0].shape;
        sample.shapes[0].shape = sample.shapes[0].from;
        sample.shapes[0].progress = 0.0f;
        sample.shapes[0].presence = 0.0f;
        sample.shapes[0].fromPresence = 0.0f;
        sample.shapes[1].token = 102u;
        sample.shapes[1].role = static_cast<uint32_t>(MotionRole::AppButton);
        sample.shapes[1].action = static_cast<uint32_t>(MotionAction::Remove);
        sample.shapes[1].from = shapes[1].shape;
        sample.shapes[1].to = shapes[1].shape;
        sample.shapes[1].shape = shapes[1].shape;
        sample.shapes[1].progress = 0.5f;
        sample.shapes[1].presence = 0.5f;
        sample.shapes[1].fromPresence = 1.0f;
        sample.shapes[2].token = 103u;
        sample.shapes[2].role = static_cast<uint32_t>(MotionRole::AppButton);
        sample.shapes[2].action = static_cast<uint32_t>(MotionAction::Move);
        sample.shapes[2].from = shapes[2].shape;
        sample.shapes[2].to = shapes[2].shape;
        sample.shapes[2].shape = shapes[2].shape;
        sample.shapes[2].progress = 0.5f;
        sample.shapes[2].presence = 1.0f;
        sample.shapes[2].fromPresence = 1.0f;

        auto states = motion_sample_to_t1_local_states(sample, shapes, clipRects, glyphReady);
        CHECK(states.size() == 3u);
        CHECK(states.size() == 3u && states[0].hasGlyph && !states[2].hasGlyph);
        CHECK(states.size() == 3u && std::fabs(states[0].presence) < 1e-5f);
        CHECK(states.size() == 3u && std::fabs(states[0].scale - kT1PresenceScaleFrom) < 1e-5f);
        CHECK(states.size() == 3u && std::fabs(states[1].presence - 0.5f) < 1e-5f);
        CHECK(states.size() == 3u && std::fabs(states[1].scale - 0.97f) < 1e-5f);
        CHECK(states.size() == 3u && states[2].presence == 1.0f && states[2].scale == 1.0f);

        for (float p : { 0.0f, 0.5f, 1.0f }) {
            sample.shapes[0].progress = p;
            sample.shapes[0].presence = motion_action_presence(
                static_cast<uint32_t>(MotionAction::Appear), p);
            sample.shapes[0].shape = motion_interpolate_shape(
                sample.shapes[0].from, sample.shapes[0].to, motion_ease_out_cubic(p));
            sample.shapes[1].progress = p;
            sample.shapes[1].presence = motion_action_presence(
                static_cast<uint32_t>(MotionAction::Remove), p);
            states = motion_sample_to_t1_local_states(sample, shapes, clipRects, glyphReady);
            CHECK(states.size() == 3u);
            CHECK(std::fabs(states[0].presence - sample.shapes[0].presence) < 1e-5f);
            CHECK(std::fabs(states[0].scale - t1_presence_scale(true, p, kT1PresenceScaleFrom)) < 1e-5f);
            CHECK(std::fabs(states[1].presence - sample.shapes[1].presence) < 1e-5f);
            CHECK(std::fabs(states[1].scale - t1_presence_scale(false, p, 1.0f)) < 1e-5f);
            CHECK(states[2].presence == 1.0f && states[2].scale == 1.0f);
        }

        // Stagger is per record: a delayed Appear stays at zero while a later record advances.
        sample.shapes[0].progress = 0.0f;
        sample.shapes[0].presence = 0.0f;
        sample.shapes[0].shape = sample.shapes[0].from;
        sample.shapes[1].progress = 0.0f;
        sample.shapes[1].presence = 1.0f;
        sample.shapes[2].action = static_cast<uint32_t>(MotionAction::Appear);
        sample.shapes[2].from = RoundlyShapeRect{ 244.8f, 7.08f, 150.4f, 33.84f, 16.92f, 3.8f, 2u, kShapeFlagElement };
        sample.shapes[2].shape = motion_interpolate_shape(
            sample.shapes[2].from, sample.shapes[2].to, motion_ease_out_cubic(0.5f));
        sample.shapes[2].progress = 0.5f;
        sample.shapes[2].presence = motion_action_presence(
            static_cast<uint32_t>(MotionAction::Appear), 0.5f);
        sample.shapes[2].fromPresence = 0.0f;
        states = motion_sample_to_t1_local_states(sample, shapes, clipRects, glyphReady);
        CHECK(states.size() == 3u && states[2].presence == 0.0f);
        glyphReady.insert(103u);
        states = motion_sample_to_t1_local_states(sample, shapes, clipRects, glyphReady);
        CHECK(states.size() == 3u && states[0].presence == 0.0f);
        CHECK(states.size() == 3u && std::fabs(states[2].presence - 0.875f) < 1e-5f);
        CHECK(states.size() == 3u && states[1].presence == 1.0f && states[1].scale == 1.0f);

        MotionLocalSample interaction{};
        interaction.hoverToken = 102u;
        interaction.hover = 0.4f;
        interaction.pressToken = 102u;
        interaction.press = 0.7f;
        states = motion_sample_to_t1_local_states(sample, shapes, clipRects, glyphReady, interaction);
        CHECK(states.size() == 3u);
        CHECK(std::fabs(states[0].hover) < 1e-5f && std::fabs(states[0].press) < 1e-5f);
        CHECK(std::fabs(states[1].hover - 0.4f) < 1e-5f && std::fabs(states[1].press - 0.7f) < 1e-5f);
        CHECK(std::fabs(states[2].hover) < 1e-5f && std::fabs(states[2].press) < 1e-5f);

        // Physical hold stays on the original token while hover moves to the neighbor.
        MotionLocalTarget targets[2]{};
        targets[0].token = 101u;
        targets[0].role = shapes[0].role;
        targets[0].rect = shapes[0].shape;
        targets[1].token = 102u;
        targets[1].role = shapes[1].role;
        targets[1].rect = shapes[1].shape;
        MotionLocalPointerState localPointer;
        localPointer.set_qpc_frequency(1000u);
        CHECK(localPointer.on_phase(MotionPointerPhase::Down, 29.0f, 24.0f, 1000u, targets, 2u));
        MotionLocalSample held = localPointer.sample(1070u, targets, 2u);
        CHECK(held.pressToken == 101u && std::fabs(held.press - 1.0f) < 1e-4f);
        CHECK(localPointer.on_phase(MotionPointerPhase::Move, 140.0f, 24.0f, 1080u, targets, 2u));
        MotionLocalSample moved = localPointer.sample(1090u, targets, 2u);
        CHECK(moved.hoverToken == 102u && moved.pressToken == 101u);
        states = motion_sample_to_t1_local_states(sample, shapes, clipRects, glyphReady, moved);
        CHECK(states.size() == 3u && states[0].press > 0.3f);
        CHECK(states.size() == 3u && std::fabs(states[1].press) < 1e-5f);
        CHECK(states.size() == 3u && states[1].hover > 0.0f);
        CHECK(localPointer.on_phase(MotionPointerPhase::Up, 140.0f, 24.0f, 1090u, targets, 2u));
        MotionLocalSample released = localPointer.sample(1160u, targets, 2u);
        CHECK(released.pressToken == 101u);
        states = motion_sample_to_t1_local_states(sample, shapes, clipRects, glyphReady, released);
        CHECK(states.size() == 3u && std::fabs(states[1].press) < 1e-5f);

        // A unique role carries identity across a synthetic readiness token.
        MotionSample roleFallback = sample;
        roleFallback.count = 1u;
        roleFallback.shapes[0] = sample.shapes[0];
        roleFallback.shapes[0].token = 999u;
        states = motion_sample_to_t1_local_states(roleFallback, shapes, clipRects, glyphReady);
        CHECK(states.size() == 3u && std::fabs(states[0].presence - roleFallback.shapes[0].presence) < 1e-5f);

        // Tokenless shapes may use role fallback only when the sampled contour
        // actually overlaps them; a unique role alone must not animate a neighbor.
        std::vector<TapLayoutShape> tokenlessShapes = shapes;
        tokenlessShapes[0].token = 0u;
        states = motion_sample_to_t1_local_states(roleFallback, tokenlessShapes, clipRects, glyphReady);
        CHECK(states.size() == 3u && std::fabs(states[0].presence - roleFallback.shapes[0].presence) < 1e-5f);
        roleFallback.shapes[0].to.x += 1000.0f;
        states = motion_sample_to_t1_local_states(roleFallback, tokenlessShapes, clipRects, glyphReady);
        CHECK(states.size() == 3u && states[0].presence == 1.0f && states[0].scale == 1.0f);

        // Appearing/removing shapes are excluded from local hit-testing until
        // they have visible presence, matching the worker target gate.
        MotionLocalTarget appearingTarget = tap_local_target_for_shape(shapes[0], roleFallback, true);
        CHECK(!motion_hit_shape_is_target(appearingTarget));
        CHECK(motion_select_target_token(&appearingTarget, 1u, 29.0f, 24.0f) == 0u);
        roleFallback.shapes[0].action = static_cast<uint32_t>(MotionAction::Remove);
        roleFallback.shapes[0].presence = 0.5f;
        // A different token leaving the same role cannot disable a surviving neighbor.
        CHECK(motion_hit_shape_is_target(tap_local_target_for_shape(shapes[0], roleFallback, true)));
        roleFallback.shapes[0].token = shapes[0].token;
        appearingTarget = tap_local_target_for_shape(shapes[0], roleFallback, true);
        CHECK(!motion_hit_shape_is_target(appearingTarget));
        roleFallback.shapes[0].action = static_cast<uint32_t>(MotionAction::Appear);
        appearingTarget = tap_local_target_for_shape(shapes[0], roleFallback, true);
        CHECK(motion_hit_shape_is_target(appearingTarget));
        CHECK(motion_select_target_token(&appearingTarget, 1u, 29.0f, 24.0f) == 101u);

        VisualUpdateParams vpLocal{};
        vpLocal.clipRects = clipRects;
        vpLocal.motionOffsetX = 12.0f;
        vpLocal.motionOffsetY = -8.0f;
        vpLocal.motionScale = 0.8f;
        vpLocal.motionOpacity = 0.4f;
        vpLocal.motionClipTransition = true;
        CHECK(apply_motion_sample_to_t1_local_states(
            vpLocal, sample, shapes, glyphReady, interaction));
        CHECK(vpLocal.useLocalShapeStates && vpLocal.localShapeStates.size() == clipRects.size());
        CHECK(vpLocal.motionOffsetX == 0.0f && vpLocal.motionOffsetY == 0.0f);
        CHECK(vpLocal.motionScale == 1.0f && vpLocal.motionOpacity == 1.0f);
        CHECK(!vpLocal.motionClipTransition);
        VisualUpdateParams vpMismatch = vpLocal;
        vpMismatch.clipRects.pop_back();
        CHECK(!apply_motion_sample_to_t1_local_states(
            vpMismatch, sample, shapes, glyphReady, interaction));

        // Remove -> Appear continues from presence 0.5 and scale 0.98, never from 0.94.
        std::vector<TapLayoutShape> reversalShapes(1u);
        reversalShapes[0].token = 201u;
        reversalShapes[0].role = static_cast<uint32_t>(MotionRole::StartButton);
        reversalShapes[0].shape = shapes[0].shape;
        const std::vector<SquircleRect> reversalClip{ clipRects[0] };
        const std::unordered_set<uint64_t> reversalGlyph{ 201u };
        RoundlyMotionPlanRecord removeRecord{};
        removeRecord.token = 201u;
        removeRecord.role = static_cast<uint32_t>(MotionRole::StartButton);
        removeRecord.action = static_cast<uint32_t>(MotionAction::Remove);
        removeRecord.from = shapes[0].shape;
        removeRecord.to = shapes[0].shape;
        RoundlyMotionPlanRecord appearRecord = removeRecord;
        appearRecord.action = static_cast<uint32_t>(MotionAction::Appear);
        RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 7u;
        header.generation = 1u;
        header.durationMs = kMotionRemoveDurationMs;
        header.count = 1u;
        header.transitionId = 1u;
        header.startQpc = 1000u;
        MotionSampler sampler;
        CHECK(sampler.submit(header, &removeRecord, 1000u, 1000u));
        const MotionSample removing = sampler.sample(1045u);
        auto removingStates = motion_sample_to_t1_local_states(
            removing, reversalShapes, reversalClip, reversalGlyph);
        CHECK(removingStates.size() == 1u && std::fabs(removingStates[0].presence - 0.5f) < 1e-5f);
        CHECK(removingStates.size() == 1u && std::fabs(removingStates[0].scale - 0.97f) < 1e-5f);
        header.generation = 2u;
        header.transitionId = 2u;
        header.durationMs = kMotionAppearDurationMs;
        header.startQpc = 1045u;
        CHECK(sampler.submit(header, &appearRecord, 1045u, 1000u));
        const MotionSample relaunch = sampler.sample(1045u);
        auto relaunchStates = motion_sample_to_t1_local_states(
            relaunch, reversalShapes, reversalClip, reversalGlyph);
        CHECK(relaunchStates.size() == 1u && std::fabs(relaunchStates[0].presence - 0.5f) < 1e-5f);
        CHECK(relaunchStates.size() == 1u && std::fabs(relaunchStates[0].scale - 0.97f) < 1e-4f);
        CHECK(relaunchStates.size() == 1u && relaunchStates[0].scale > kT1PresenceScaleFrom + 0.02f);

        // R13-06B: TAP uses preferCommittedFrom=true and its Appear record carries the
        // decorative 0.94 from-shape. Carried presence must still restart at 0.98.
        MotionSampler committedSampler;
        header.generation = 1u;
        header.transitionId = 11u;
        header.durationMs = kMotionRemoveDurationMs;
        header.startQpc = 1000u;
        CHECK(committedSampler.submit(header, &removeRecord, 1000u, 1000u, true));
        CHECK(std::fabs(committedSampler.sample(1045u).shapes[0].presence - 0.5f) < 1e-5f);
        header.generation = 2u;
        header.transitionId = 12u;
        header.durationMs = kMotionAppearDurationMs;
        header.startQpc = 1045u;
        RoundlyMotionPlanRecord decorativeAppear = appearRecord;
        decorativeAppear.from = decorativeAppear.to;
        decorativeAppear.from.x += decorativeAppear.from.w * 0.03f;
        decorativeAppear.from.y += decorativeAppear.from.h * 0.03f;
        decorativeAppear.from.w *= 0.94f;
        decorativeAppear.from.h *= 0.94f;
        CHECK(committedSampler.submit(header, &decorativeAppear, 1045u, 1000u, true));
        auto committedRelaunchStates = motion_sample_to_t1_local_states(
            committedSampler.sample(1045u), reversalShapes, reversalClip, reversalGlyph);
        CHECK(committedRelaunchStates.size() == 1u);
        CHECK(std::fabs(committedRelaunchStates[0].presence - 0.5f) < 1e-5f);
        CHECK(std::fabs(committedRelaunchStates[0].scale - 0.97f) < 1e-4f);

        // R13-07C: a unique live neighbor (Move) must not donate presence to a new
        // token Appear; only an active Remove of the same role can reverse.
        {
            RoundlyMotionPlanRecord moveRecord{};
            moveRecord.token = 301u;
            moveRecord.role = static_cast<uint32_t>(MotionRole::AppButton);
            moveRecord.action = static_cast<uint32_t>(MotionAction::Move);
            moveRecord.from = shapes[0].shape;
            moveRecord.to = shapes[0].shape;
            RoundlyMotionPlanRecord newAppear{};
            newAppear.token = 302u;
            newAppear.role = static_cast<uint32_t>(MotionRole::AppButton);
            newAppear.action = static_cast<uint32_t>(MotionAction::Appear);
            newAppear.to = shapes[0].shape;
            newAppear.from = newAppear.to;
            newAppear.from.x += newAppear.from.w * 0.03f;
            newAppear.from.y += newAppear.from.h * 0.03f;
            newAppear.from.w *= 0.94f;
            newAppear.from.h *= 0.94f;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 1001u;
            h.epoch = 7u;
            h.generation = 1u;
            h.durationMs = 160u;
            h.count = 1u;
            h.transitionId = 21u;
            h.startQpc = 1000u;
            MotionSampler uniqueSampler;
            CHECK(uniqueSampler.submit(h, &moveRecord, 1000u, 1000u, true));
            CHECK(std::fabs(uniqueSampler.sample(1050u).shapes[0].presence - 1.0f) < 1e-5f);
            h.generation = 2u;
            h.transitionId = 22u;
            h.durationMs = kMotionAppearDurationMs;
            h.startQpc = 1050u;
            CHECK(uniqueSampler.submit(h, &newAppear, 1050u, 1000u, true));
            std::vector<TapLayoutShape> uniqueShapes(1u);
            uniqueShapes[0].token = 302u;
            uniqueShapes[0].role = static_cast<uint32_t>(MotionRole::AppButton);
            uniqueShapes[0].shape = shapes[0].shape;
            const std::vector<SquircleRect> uniqueClip{ clipRects[0] };
            const std::unordered_set<uint64_t> uniqueGlyph{ 302u };
            auto uniqueStates = motion_sample_to_t1_local_states(
                uniqueSampler.sample(1050u), uniqueShapes, uniqueClip, uniqueGlyph);
            CHECK(uniqueStates.size() == 1u && std::fabs(uniqueStates[0].presence) < 1e-5f);
            CHECK(uniqueStates.size() == 1u && std::fabs(uniqueStates[0].scale - kT1PresenceScaleFrom) < 1e-4f);

            // Same single role, but the prior is an active Remove: reversal carries 0.5.
            RoundlyMotionPlanRecord removeSingle{};
            removeSingle.token = 401u;
            removeSingle.role = static_cast<uint32_t>(MotionRole::AppButton);
            removeSingle.action = static_cast<uint32_t>(MotionAction::Remove);
            removeSingle.from = shapes[0].shape;
            removeSingle.to = shapes[0].shape;
            RoundlyMotionPlanRecord returnSingle = newAppear;
            returnSingle.token = 402u;
            RoundlyMotionPlanHeader rh{};
            rh.monitorKey = 1001u;
            rh.epoch = 7u;
            rh.generation = 1u;
            rh.durationMs = kMotionRemoveDurationMs;
            rh.count = 1u;
            rh.transitionId = 31u;
            rh.startQpc = 2000u;
            MotionSampler singleRemoveSampler;
            CHECK(singleRemoveSampler.submit(rh, &removeSingle, 2000u, 1000u, true));
            CHECK(std::fabs(singleRemoveSampler.sample(2045u).shapes[0].presence - 0.5f) < 1e-5f);
            rh.generation = 2u;
            rh.transitionId = 32u;
            rh.durationMs = kMotionAppearDurationMs;
            rh.startQpc = 2045u;
            CHECK(singleRemoveSampler.submit(rh, &returnSingle, 2045u, 1000u, true));
            uniqueShapes[0].token = 402u;
            const std::unordered_set<uint64_t> returnGlyph{ 402u };
            auto returnStates = motion_sample_to_t1_local_states(
                singleRemoveSampler.sample(2045u), uniqueShapes, uniqueClip, returnGlyph);
            CHECK(returnStates.size() == 1u && std::fabs(returnStates[0].presence - 0.5f) < 1e-5f);
            CHECK(returnStates.size() == 1u && std::fabs(returnStates[0].scale - 0.97f) < 1e-4f);
        }

        // R14-W3: individual element removals are dropped. A closing Circles orb
        // disappears synchronously with glyph loss; no lingering Remove contour and
        // no empty orb in T1. Island/background removals remain.
        auto snapshotWithTokens = [&](const RoundlyLayoutFrame& frame, uint64_t tokenA, uint64_t tokenB) {
            auto ready = readyFor(frame, tokenA);
            if (frame.shapeCount > 1u) ready[1].token = tokenB;
            return make_tap_layout_snapshot(frame, ready, 1001u, false);
        };
        auto clipsFor = [](const std::vector<TapLayoutShape>& shapes) {
            std::vector<SquircleRect> clips;
            clips.reserve(shapes.size());
            for (const auto& shape : shapes) {
                clips.push_back(SquircleRect{
                    shape.shape.x, shape.shape.y, shape.shape.w, shape.shape.h,
                    shape.shape.cornerRadius, shape.shape.squircleExp
                });
            }
            return clips;
        };
        auto submitPlan = [](TapMotionPlanState& planState, MotionSampler& planSampler,
                             uint64_t transitionId, uint64_t startQpc,
                             const std::vector<RoundlyMotionPlanRecord>& records,
                             uint32_t durationMs = kMotionAppearDurationMs) {
            RoundlyMotionPlanHeader planHeader{};
            std::vector<RoundlyMotionPlanRecord> builtRecords;
            CHECK(planState.build_plan(1001u, transitionId, durationMs,
                startQpc, records, planHeader, builtRecords));
            CHECK(planSampler.submit(planHeader, builtRecords.data(), startQpc, 1000u, true, true));
        };

        const RoundlyLayoutFrame frameAB = makeFrame(2u, 10.0f);
        const RoundlyLayoutFrame frameA = makeFrame(1u, 10.0f);
        const TapLayoutSnapshot snapshotAB = snapshotWithTokens(frameAB, 101u, 102u);
        const TapLayoutSnapshot snapshotA = snapshotWithTokens(frameA, 101u, 102u);
        const auto initialRecords = build_tap_layout_motion_records(nullptr, snapshotAB, 1001u);
        const auto removalRecords = build_tap_layout_motion_records(&snapshotAB, snapshotA, 1001u);
        CHECK(initialRecords.size() == 2u);
        // B is an individual element: no Remove record is emitted, only A keeps moving.
        CHECK(removalRecords.size() == 1u);
        CHECK(removalRecords[0].token == 101u &&
            removalRecords[0].action == static_cast<uint32_t>(MotionAction::Move));
        for (const auto& rec : removalRecords) {
            CHECK(rec.token != 102u);
        }

        // T1 never resurrects a synthetic element Remove contour either.
        MotionSample syntheticElementRemove{};
        syntheticElementRemove.count = 1u;
        syntheticElementRemove.active = true;
        syntheticElementRemove.progress = 0.5f;
        syntheticElementRemove.shapes[0].token = 102u;
        syntheticElementRemove.shapes[0].role = static_cast<uint32_t>(MotionRole::AppButton);
        syntheticElementRemove.shapes[0].action = static_cast<uint32_t>(MotionAction::Remove);
        syntheticElementRemove.shapes[0].from = frameAB.shapes[1];
        syntheticElementRemove.shapes[0].to = frameAB.shapes[1];
        syntheticElementRemove.shapes[0].shape = frameAB.shapes[1];
        syntheticElementRemove.shapes[0].progress = 0.5f;
        syntheticElementRemove.shapes[0].presence = 0.5f;
        const auto visualAfterElementRemove = tap_t1_visual_shapes_with_removals(snapshotA, syntheticElementRemove);
        CHECK(visualAfterElementRemove.size() == 1u && visualAfterElementRemove[0].token == 101u);

        // Committed geometry + hit-test/HRGN only see A immediately (no close linger).
        VisualUpdateParams closingVp{};
        closingVp.clipRects = clipsFor(visualAfterElementRemove);
        CHECK(apply_motion_sample_to_t1_local_states(closingVp, syntheticElementRemove, visualAfterElementRemove, { 101u }));
        CHECK(closingVp.useLocalShapeStates && closingVp.localShapeStates.size() == 1u);
        std::vector<MotionLocalTarget> closingTargets;
        for (const auto& shape : snapshotA.shapes) {
            MotionLocalTarget target = tap_local_target_for_shape(shape, syntheticElementRemove, true);
            if (motion_hit_shape_is_target(target)) closingTargets.push_back(target);
        }
        CHECK(closingTargets.size() == 1u && closingTargets[0].token == 101u);
        CHECK(motion_select_target_token(closingTargets.data(), closingTargets.size(), 80.0f, 24.0f) == 0u);

        LayoutCalcInput removalRgnInput = make_edge_input(TaskbarEdge::Bottom, LayoutMode::IndividualElements);
        removalRgnInput.shadowExpandPx = 0.0f;
        removalRgnInput.layout.fittsEdgeExtend = 0u;
        removalRgnInput.elements = {
            { TaskbarElementKind::AppButton, 10.0f, 4.0f, 40.0f, 40.0f, true, false, false }
        };
        RgnResult removalRgn = RgnCalculator::compute_window_rgn(removalRgnInput, snapshotA.frame);
        CHECK(RgnCalculator::hit_test(removalRgn, 30, 24, removalRgnInput.widthPx, removalRgnInput.heightPx));
        CHECK(!RgnCalculator::hit_test(removalRgn, 80, 24, removalRgnInput.widthPx, removalRgnInput.heightPx));

        // Interaction safety: conservative protected region is built from committed
        // geometry + protected boxes, independent of intermediate fade/morph samples.
        {
            const std::vector<anim_sync::RectF> protectedBoxes{
                { 16.0f, 10.0f, 28.0f, 28.0f },
                { 66.0f, 10.0f, 28.0f, 28.0f }
            };
            const auto region = tap_build_interaction_region(snapshotA.frame, protectedBoxes);
            LayoutCalcInput input{};
            input.widthPx = region.widthPx;
            input.heightPx = region.heightPx;
            input.layout.mode = static_cast<uint32_t>(LayoutMode::IndividualElements);
            input.layout.clickThroughBetweenIcons = 1u;
            auto hit = RgnCalculator::compute_window_rgn(input, region);
            CHECK(hit.hrgn && PtInRegion(hit.hrgn, 30, 24) && PtInRegion(hit.hrgn, 80, 24));
            CHECK(RgnCalculator::rgn_within_allowed_bounds(hit, input, region));
            CHECK(snapshotA.frame.shapeCount == 1u);
            const auto shrink = tap_build_interaction_region(snapshotA.frame, { protectedBoxes.front() });
            auto nextHit = RgnCalculator::compute_window_rgn(input, shrink);
            CHECK(nextHit.hrgn && !PtInRegion(nextHit.hrgn, 80, 24));
            TapLayoutCommitGate gate;
            CHECK(gate.update_interaction_frame(region));
            CHECK(!gate.update_interaction_frame(region));
            CHECK(gate.update_interaction_frame(shrink));
            const std::vector<anim_sync::RectF> offWindow{ { 5000.0f, 5000.0f, 20.0f, 20.0f } };
            CHECK(tap_build_interaction_region(snapshotA.frame, offWindow).shapeCount == 1u);
        }

        // Returning B (new token) from committed A: Appear record, no donor carry.
        {
            const TapLayoutSnapshot snapshotReturn = snapshotWithTokens(frameAB, 101u, 103u);
            const auto returnRecords = build_tap_layout_motion_records(&snapshotA, snapshotReturn, 1001u);
            CHECK(returnRecords.size() == 2u);
            CHECK(returnRecords[1].token == 103u &&
                returnRecords[1].action == static_cast<uint32_t>(MotionAction::Appear));
            TapMotionPlanState returnPlanState(7u);
            MotionSampler returnSampler;
            submitPlan(returnPlanState, returnSampler, 1u, 1000u, initialRecords);
            submitPlan(returnPlanState, returnSampler, 2u, 2045u, returnRecords);
            const MotionSample returned = returnSampler.sample(2045u);
            const auto visualReturn = tap_t1_visual_shapes_with_removals(snapshotReturn, returned);
            CHECK(visualReturn.size() == 2u && visualReturn[1].token == 103u);
            // App Open without confirmed glyph: presence stays 0 (no empty orb).
            VisualUpdateParams noGlyphVp{};
            noGlyphVp.clipRects = clipsFor(visualReturn);
            CHECK(apply_motion_sample_to_t1_local_states(noGlyphVp, returned, visualReturn, { 101u }));
            CHECK(noGlyphVp.localShapeStates.size() == 2u);
            if (noGlyphVp.localShapeStates.size() == 2u) {
                CHECK(noGlyphVp.localShapeStates[0].presence == 1.0f);
                CHECK(std::fabs(noGlyphVp.localShapeStates[1].presence) < 1e-5f);
                CHECK(std::fabs(noGlyphVp.localShapeStates[1].scale - kT1PresenceScaleFrom) < 1e-4f);
            }
            // Once the glyph is visible, reveal progresses normally (no bounce overshoot).
            VisualUpdateParams readyVp{};
            readyVp.clipRects = clipsFor(visualReturn);
            CHECK(apply_motion_sample_to_t1_local_states(readyVp, returned, visualReturn, { 101u, 103u }));
            CHECK(readyVp.localShapeStates.size() == 2u);
            if (readyVp.localShapeStates.size() == 2u) {
                CHECK(readyVp.localShapeStates[1].presence >= 0.0f && readyVp.localShapeStates[1].presence <= 1.0f);
                CHECK(readyVp.localShapeStates[1].scale >= kT1PresenceScaleFrom - 1e-4f &&
                      readyVp.localShapeStates[1].scale <= 1.0f + 1e-4f);
            }
        }

        // Island/background removals still emit Remove and stay in T1 until their
        // fast endpoint; element filtering must not drop them.
        {
            TapLayoutSnapshot islandPrev{};
            islandPrev.frame.monitorIndex = 1001u;
            islandPrev.frame.shapeCount = 1u;
            TapLayoutShape islandShape{};
            islandShape.token = 501u;
            islandShape.role = static_cast<uint32_t>(MotionRole::AppButton);
            islandShape.shape = RoundlyShapeRect{ 10.0f, 4.0f, 100.0f, 40.0f, 18.0f, 3.8f, 2u, kShapeFlagIsland };
            islandPrev.shapes = { islandShape };
            TapLayoutSnapshot emptyCur{};
            emptyCur.frame.monitorIndex = 1001u;
            emptyCur.frame.shapeCount = 0u;
            const auto islandRemoval = build_tap_layout_motion_records(&islandPrev, emptyCur, 1001u);
            CHECK(islandRemoval.size() == 1u && islandRemoval[0].token == 501u &&
                islandRemoval[0].action == static_cast<uint32_t>(MotionAction::Remove));
            MotionSample islandSample{};
            islandSample.count = 1u;
            islandSample.active = true;
            islandSample.progress = 0.5f;
            islandSample.shapes[0].token = 501u;
            islandSample.shapes[0].role = static_cast<uint32_t>(MotionRole::AppButton);
            islandSample.shapes[0].action = static_cast<uint32_t>(MotionAction::Remove);
            islandSample.shapes[0].from = islandShape.shape;
            islandSample.shapes[0].to = islandShape.shape;
            islandSample.shapes[0].shape = islandShape.shape;
            islandSample.shapes[0].progress = 0.5f;
            islandSample.shapes[0].presence = 0.5f;
            const auto islandVisual = tap_t1_visual_shapes_with_removals(emptyCur, islandSample);
            CHECK(islandVisual.size() == 1u && islandVisual[0].token == 501u);
        }

        // R14-W3 Circles open/close timing: reveal ~100 ms, close <= 65 ms steep falloff,
        // and requireGlyphBeforeReveal never shows a neutral/empty backing.
        {
            static_assert(anim_sync::kRevealDurationMs == kNativeRevealMs);
            static_assert(anim_sync::kRemovalOutlineMs <= 65ull);
            anim_sync::RevealTracker tracker;
            anim_sync::RevealInput in{};
            in.isNew = true;
            in.validContentBox = true;
            in.requireGlyphBeforeReveal = true;
            in.glyph = anim_sync::GlyphVisibility::Hidden;
            in.nowMs = 1000u;
            auto d = tracker.evaluate(in);
            CHECK(d.mode == anim_sync::BackingMode::Hidden && !d.hitTestActive && !d.glyphReady);
            CHECK(d.opacity == 0.0f && d.coverage == 0.0f && tracker.pending(1000u));
            in.isNew = false;
            in.glyph = anim_sync::GlyphVisibility::Unknown;
            in.nowMs = 1100u;
            d = tracker.evaluate(in);
            CHECK(d.mode == anim_sync::BackingMode::Hidden && !d.hitTestActive && !d.glyphReady);
            in.glyph = anim_sync::GlyphVisibility::Visible;
            in.nowMs = 1120u;
            d = tracker.evaluate(in);
            CHECK(d.mode == anim_sync::BackingMode::Element && d.hitTestActive && d.glyphReady);
            in.nowMs = 1220u; // full 100 ms reveal, zero overshoot
            d = tracker.evaluate(in);
            CHECK(d.opacity == 1.0f && d.scale == 1.0f && d.coverage == 1.0f);
            in.removing = true;
            in.nowMs = 1230u;
            d = tracker.evaluate(in);
            CHECK(d.mode == anim_sync::BackingMode::Hidden && !d.hitTestActive && d.opacity == 0.0f);
            for (++in.nowMs; in.nowMs < 1300u; ++in.nowMs) {
                d = tracker.evaluate(in);
                CHECK(d.opacity == 0.0f && !d.hitTestActive && !d.glyphReady);
            }

            // Timeout with glyph still Unknown never reveals an empty circle.
            anim_sync::RevealTracker timeoutTracker;
            anim_sync::RevealInput tin{};
            tin.isNew = true;
            tin.validContentBox = true;
            tin.requireGlyphBeforeReveal = true;
            tin.glyph = anim_sync::GlyphVisibility::Unknown;
            tin.nowMs = 2000u;
            auto td = timeoutTracker.evaluate(tin);
            CHECK(td.mode == anim_sync::BackingMode::Hidden && !td.hitTestActive);
            tin.isNew = false;
            tin.nowMs = 2121u;
            td = timeoutTracker.evaluate(tin);
            CHECK(td.mode == anim_sync::BackingMode::Hidden && td.timedOut && !td.hitTestActive);
            CHECK(!timeoutTracker.pending(2121u));
        }
    }

    // Run the same per-button filter as TAP, followed by the real solver and
    // gate. A missing slot must never appear in the published geometry.
    {
        auto input = make_edge_input(TaskbarEdge::Bottom, LayoutMode::IndividualElements);
        input.monitorIndex = 1001u;
        input.layout.appButtons.shape = static_cast<uint32_t>(ElementShapeKind::Circle);
        input.elements = { input.elements[1], input.elements[2] };
        TapLayoutCommitGate gate;
        unsigned emptyCells = 0;
        for (int tick = 0; tick < 40; ++tick) {
            auto& old = input.elements[0];
            old.x = 700.0f + tick;
            old.content = { old.x + 10, 12, 24, 24 };
            auto& app = input.elements[1];
            app.x = old.x + 60;
            app.w = tick < 3 ? 0.0f : 44.0f;
            app.content = { app.x + 10, 12, 24, 24 };
            const bool ready = tick >= 10 && tick < 25;
            const auto glyph = ready || tick < 3 ? anim_sync::GlyphVisibility::Visible :
                (tick < 10 ? anim_sync::GlyphVisibility::Unknown : anim_sync::GlyphVisibility::Hidden);
            app.visible = true;
            app.visible = tap_element_ready_for_layout(app, true, glyph);
            TapLayoutCommitInput flags{};
            flags.hasUnarrangedElement = tick < 3;
            const auto frame = RgnCalculator::compute_layout_frame(input);
            const auto result = gate.observe(frame, flags);
            CHECK(result.accepted && result.changed && result.refreshDelayMs == 0u);
            CHECK(result.committedFrame.shapeCount == (ready ? 2u : 1u));
            if (!ready && result.committedFrame.shapeCount > 1u) ++emptyCells;
        }
        CHECK(emptyCells == 0u);
    }

    // R14-W3: TapLayoutCommitGate geometry-only gate. Valid native frames commit
    // immediately (0-frame pass-through) even after invalid geometry, resize/DPI
    // change, unarranged omissions or solver flags. No reject storm.
    {
        auto makeSizedFrame = [](uint32_t count, float offset, uint32_t width) {
            RoundlyLayoutFrame frame{};
            frame.protocolVersion = kProtocolVersion;
            frame.monitorIndex = 1001u;
            frame.dpi = 96u;
            frame.widthPx = width;
            frame.heightPx = 48u;
            frame.shapeCount = count;
            for (uint32_t i = 0; i < count && i < kMaxShapes; ++i) {
                frame.shapes[i] = RoundlyShapeRect{
                    offset + static_cast<float>(i) * 50.0f, 4.0f, 40.0f, 40.0f, 12.0f, 4.0f, 2u, kShapeFlagElement };
            }
            return frame;
        };
        TapLayoutCommitGate gate;
        TapLayoutCommitInput unarranged{};
        unarranged.hasUnarrangedElement = true;
        // Unarranged newcomer omitted: neighbors commit on frame 1, no 2-frame freeze.
        for (float offset : { 438.0f, 601.0f, 655.0f, 709.0f, 438.0f }) {
            const auto decision = gate.observe(makeFrame(3u, offset), unarranged);
            CHECK(decision.accepted && decision.changed && decision.hasCommitted);
            CHECK(decision.refreshDelayMs == 0u);
            CHECK(decision.omittedUnarranged == 1u);
            CHECK(tap_layout_frames_equal(decision.committedFrame, makeFrame(3u, offset)));
        }
        // Solver/coverage flags never block a valid geometry frame.
        TapLayoutCommitInput softFlags{};
        softFlags.needStabilizationCheck = true;
        softFlags.animFirstFrameOk = false;
        const auto soft = gate.observe(makeFrame(3u, 520.0f), softFlags);
        CHECK(soft.accepted && soft.changed && soft.refreshDelayMs == 0u);
        // Missing child chrome in a visible box is not a geometry reject.
        TapLayoutCommitInput noChrome{};
        noChrome.allVisibleBoxesValid = false;
        const auto chromeFrame = gate.observe(makeFrame(3u, 560.0f), noChrome);
        CHECK(chromeFrame.accepted && chromeFrame.changed && chromeFrame.geometryValid);
        // Resize/DPI change commits immediately too (no two-frame agreement).
        const RoundlyLayoutFrame resized = makeSizedFrame(3u, 600.0f, 2560u);
        const auto resizedDecision = gate.observe(resized, softFlags);
        CHECK(resizedDecision.accepted && resizedDecision.changed && resizedDecision.refreshDelayMs == 0u);
        // Invalid geometry is the only hard reject; the next valid frame passes immediately.
        RoundlyLayoutFrame nanFrame = resized;
        nanFrame.shapes[0].x = std::numeric_limits<float>::quiet_NaN();
        const auto nanReject = gate.observe(nanFrame, softFlags, &resized);
        CHECK(!nanReject.accepted && !nanReject.geometryValid && nanReject.hasCommitted);
        CHECK(tap_layout_frames_equal(nanReject.committedFrame, resized));
        const RoundlyLayoutFrame recovered = makeSizedFrame(3u, 640.0f, 2560u);
        const auto immediate = gate.observe(recovered, softFlags, &resized);
        CHECK(immediate.accepted && immediate.changed && immediate.refreshDelayMs == 0u);
        CHECK(tap_layout_frames_equal(immediate.committedFrame, recovered));
        RoundlyLayoutFrame outside = recovered;
        outside.shapes[0].x = static_cast<float>(outside.widthPx);
        CHECK(!gate.observe(outside, softFlags).accepted);
        RoundlyLayoutFrame badDpi = recovered;
        badDpi.dpi = 8u;
        CHECK(!gate.observe(badDpi, softFlags, &recovered).accepted);
        RoundlyLayoutFrame badMonitor = recovered;
        badMonitor.monitorIndex = 0u;
        CHECK(!gate.observe(badMonitor, softFlags, &recovered).accepted);
        RoundlyLayoutFrame badCursor = recovered;
        badCursor.cursorX = std::numeric_limits<float>::quiet_NaN();
        CHECK(!gate.observe(badCursor, softFlags, &recovered).accepted);
        RoundlyLayoutFrame badEdge = recovered;
        badEdge.edge = 99u;
        CHECK(!gate.observe(badEdge, softFlags, &recovered).accepted);

        // Bounded invalid geometry budget keeps the last valid frame and stops refresh.
        TapLayoutCommitGate bounded;
        const RoundlyLayoutFrame base = makeFrame(3u, 438.0f);
        CHECK(bounded.observe(base, softFlags).accepted);
        for (uint32_t i = 0; i < TapLayoutCommitGate::kMaxConsecutiveRejects; ++i) {
            const auto r = bounded.observe(nanFrame, softFlags, &base);
            CHECK(!r.accepted && r.hasCommitted);
            CHECK(tap_layout_frames_equal(r.committedFrame, base));
            if (i + 1u < TapLayoutCommitGate::kMaxConsecutiveRejects) {
                CHECK(!r.stopRefresh && r.refreshDelayMs == 24u);
            } else {
                CHECK(r.stopRefresh && r.usedFallback && r.refreshDelayMs == 0u);
            }
        }
        const auto cp = bounded.checkpoint();
        CHECK(cp.hasCommitted && cp.refreshStopped);
        const auto afterStop = bounded.observe(makeFrame(3u, 700.0f), softFlags, &base);
        CHECK(afterStop.accepted && afterStop.changed && !afterStop.stopRefresh);
        TapLayoutCommitGate restored;
        restored.restore(cp);
        CHECK(restored.observe(base, softFlags).accepted);

        // Style transition: valid geometry commits immediately; invalid geometry applies
        // the new style to the last valid geometry (never passes raw invalid data).
        TapLayoutCommitGate styleGate;
        const RoundlyLayoutFrame styleBase = makeFrame(3u, 438.0f);
        CHECK(styleGate.observe(styleBase, softFlags).accepted);
        TapLayoutCommitInput style{};
        style.forceImmediateCommit = true;
        const auto styleFallback = styleGate.observe(nanFrame, style, &styleBase);
        CHECK(styleFallback.accepted && styleFallback.appliedToLastValidGeometry && styleFallback.usedFallback);
        CHECK(!styleFallback.geometryValid);
        CHECK(styleFallback.refreshDelayMs == TapLayoutCommitGate::kGeometryRetryDelayMs);
        CHECK(tap_layout_frames_equal(styleFallback.committedFrame, styleBase));
        const RoundlyLayoutFrame styled = makeFrame(3u, 500.0f);
        const auto styleValid = styleGate.observe(styled, style, &styleBase);
        CHECK(styleValid.accepted && styleValid.changed && styleValid.geometryValid);
        CHECK(styleValid.refreshDelayMs == 0u && !styleValid.appliedToLastValidGeometry);
        CHECK(tap_layout_frames_equal(styleValid.committedFrame, styled));

        // The committed target is the only source for the single post-stabilization plan.
        auto readyOld = readyFor(styleBase, 100u);
        auto readyNext = readyFor(styled, 100u);
        const auto oldSnapshot = make_tap_layout_snapshot(styleBase, readyOld, 1001u, false);
        const auto nextSnapshot = make_tap_layout_snapshot(styled, readyNext, 1001u, false);
        const auto records = build_tap_layout_motion_records(&oldSnapshot, nextSnapshot, 1001u, true);
        CHECK(records.size() == styled.shapeCount);
        for (const auto& record : records) {
            CHECK(motion_shape_rect_equal(record.from, record.to));
        }
        CHECK(tap_layout_snapshots_equal(nextSnapshot, nextSnapshot));
        CHECK(tap_should_emit_layout_motion_plan(&oldSnapshot, nextSnapshot, false));
        CHECK(!tap_should_emit_layout_motion_plan(&nextSnapshot, nextSnapshot, false));
    }

    // R13-06: 44 px compact recenter is safe only with static external geometry.
    {
        auto makeVerticalFrame = [](float appsY, float systemY) {
            RoundlyLayoutFrame frame{};
            frame.protocolVersion = kProtocolVersion;
            frame.monitorIndex = 1001u;
            frame.edge = static_cast<uint32_t>(TaskbarEdge::Left);
            frame.dpi = 96u;
            frame.widthPx = 96u;
            frame.heightPx = 1800u;
            frame.shapeCount = 3u;
            frame.shapes[0] = RoundlyShapeRect{ 10.0f, 462.0f, 76.0f, 76.0f, 38.0f, 4.0f, 1u, kShapeFlagIsland };
            frame.shapes[1] = RoundlyShapeRect{ 10.0f, appsY, 76.0f, 340.0f, 18.0f, 3.8f, 2u, kShapeFlagIsland };
            frame.shapes[2] = RoundlyShapeRect{ 10.0f, systemY, 76.0f, 440.0f, 18.0f, 3.8f, 3u, kShapeFlagIsland };
            return frame;
        };
        auto readyForVertical = [](const RoundlyLayoutFrame& frame) {
            std::vector<TapMotionElement> ready;
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                const auto& shape = frame.shapes[i];
                TapMotionElement element{};
                element.token = 300u + i;
                element.role = tap_motion_role_for_group(shape.groupId);
                element.to = anim_sync::RectF{ shape.x, shape.y, shape.w, shape.h };
                ready.push_back(element);
            }
            return ready;
        };

        const auto frameF = makeVerticalFrame(510.0f, 960.0f);
        const auto frameC = makeVerticalFrame(554.0f, 916.0f);
        const auto snapshotF = make_tap_layout_snapshot(frameF, readyForVertical(frameF), 1001u, false);
        const auto snapshotC = make_tap_layout_snapshot(frameC, readyForVertical(frameC), 1001u, false);
        const auto morphRecords = build_tap_layout_motion_records(&snapshotF, snapshotC, 1001u);
        const auto staticRecords = build_tap_layout_motion_records(&snapshotF, snapshotC, 1001u, true);
        const std::vector<anim_sync::RectF> protectedBoxes{
            { 24.0f, 478.0f, 45.0f, 45.0f },
            { 15.0f, 569.0f, 50.0f, 47.0f },
            { 20.0f, 652.0f, 45.0f, 49.0f },
            { 20.0f, 744.0f, 45.0f, 47.0f },
            { 18.0f, 824.0f, 49.0f, 63.0f },
            { 20.0f, 941.0f, 45.0f, 21.0f }
        };
        CHECK(!tap_motion_plan_covers_protected_boxes(morphRecords, 160u, frameC, protectedBoxes));
        CHECK(tap_motion_plan_covers_protected_boxes(staticRecords, 160u, frameC, protectedBoxes));
        for (const auto& record : staticRecords) {
            CHECK(motion_shape_rect_equal(record.from, record.to));
        }

        // R13-07F: visible elements parked far offscreen (XAML recycle pool) are not
        // part of the taskbar layout and must not fail protected-span coverage.
        {
            MeasuredElement realEl{};
            realEl.kind = TaskbarElementKind::AppButton;
            realEl.visible = true;
            realEl.content = Box{ 24.0f, 478.0f, 45.0f, 45.0f };
            MeasuredElement ghostEl{};
            ghostEl.kind = TaskbarElementKind::AppButton;
            ghostEl.visible = true;
            ghostEl.content = Box{ -20080.0f, -20080.0f, 48.0f, 48.0f };
            ghostEl.chrome = Box{ -20096.0f, -20088.0f, 96.0f, 88.0f };
            MeasuredElement slidingEl{};
            slidingEl.kind = TaskbarElementKind::AppButton;
            slidingEl.visible = true;
            slidingEl.content = Box{ -14.0f, 859.0f, 76.0f, 76.0f }; // Win11 native slide-in
            MeasuredElement showDesktop{};
            showDesktop.kind = TaskbarElementKind::ShowDesktop;
            showDesktop.visible = true;
            showDesktop.x = 0.0f;
            showDesktop.y = 1792.0f;
            showDesktop.w = 96.0f;
            showDesktop.h = 8.0f;
            MeasuredElement gapEl{};
            gapEl.kind = TaskbarElementKind::AppButton;
            gapEl.visible = true;
            gapEl.content = Box{ 20.0f, 540.0f, 40.0f, 10.0f }; // on-window, between islands
            const std::vector<MeasuredElement> coverageElements{ realEl, ghostEl, slidingEl, showDesktop, gapEl };
            const auto filteredBoxes = tap_collect_protected_boxes(coverageElements, &frameC);
            CHECK(filteredBoxes.size() == 2u);
            if (filteredBoxes.size() == 2u) {
                CHECK(std::fabs(filteredBoxes[0].x - 24.0f) < 1e-4f &&
                      std::fabs(filteredBoxes[0].y - 478.0f) < 1e-4f);
                CHECK(std::fabs(filteredBoxes[1].x - 20.0f) < 1e-4f &&
                      std::fabs(filteredBoxes[1].y - 540.0f) < 1e-4f);
            }
            CHECK(tap_collect_protected_boxes(coverageElements, nullptr).size() == 5u);
        }

        // R13-06B: coverage must use the actual token-bearing plan. A tokenless island
        // is absent from that plan even though synthetic static records would cover it.
        auto readyMissingSystem = readyForVertical(frameC);
        readyMissingSystem.pop_back();
        const auto missingSnapshot = make_tap_layout_snapshot(
            frameC, readyMissingSystem, 1001u, false);
        const auto actualMissingRecords = build_tap_layout_motion_records(
            nullptr, missingSnapshot, 1001u, true);
        CHECK(tap_layout_snapshot_has_tokenless_shape(missingSnapshot));
        CHECK(actualMissingRecords.size() + 1u == frameC.shapeCount);
        CHECK(!tap_motion_plan_covers_protected_boxes(
            actualMissingRecords, kMotionAppearDurationMs, frameC, protectedBoxes));

        RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 1u;
        header.durationMs = 160u;
        header.count = static_cast<uint32_t>(staticRecords.size());
        header.transitionId = 1u;
        header.startQpc = 1000u;
        MotionSampler sampler;
        CHECK(sampler.submit(header, staticRecords.data(), 1000u, 1000u, true));
        for (uint32_t ms = 0; ms <= 160u; ++ms) {
            const auto sample = sampler.sample(1000u + ms);
            CHECK(tap_motion_sample_covers_protected_boxes(sample, frameC, protectedBoxes));
        }
    }

    // R13-06: a new TAP generation starts from the committed target, not a 3 ms sample.
    {
        RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 1u;
        header.durationMs = 160u;
        header.count = 1u;
        header.transitionId = 1u;
        header.startQpc = 1000u;
        RoundlyMotionPlanRecord first{};
        first.token = 501u;
        first.role = static_cast<uint32_t>(MotionRole::AppButton);
        first.action = static_cast<uint32_t>(MotionAction::Move);
        first.from = RoundlyShapeRect{ 10.0f, 10.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        first.to = RoundlyShapeRect{ 10.0f, 110.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        MotionSampler sampler;
        CHECK(sampler.submit(header, &first, 1000u, 1000u, true));
        const MotionSample intermediate = sampler.sample(1003u);
        CHECK(intermediate.shapes[0].shape.y > first.from.y && intermediate.shapes[0].shape.y < first.to.y);

        header.generation = 2u;
        header.transitionId = 2u;
        header.startQpc = 1003u;
        RoundlyMotionPlanRecord second = first;
        second.from = first.to;
        second.to = RoundlyShapeRect{ 10.0f, 210.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
        CHECK(sampler.submit(header, &second, 1003u, 1000u, true));
        const MotionSample retargeted = sampler.sample(1003u);
        CHECK(retargeted.shapes[0].from.y == first.to.y);
        CHECK(retargeted.shapes[0].shape.y == first.to.y);
        CHECK(retargeted.shapes[0].shape.y != intermediate.shapes[0].shape.y);
    }

    // R13-06C: an all-static TAP plan is still a barrier when every record has
    // from == to. It must snap an in-flight prior plan to the committed silhouette.
    {
        RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 1u;
        header.durationMs = 160u;
        header.count = 2u;
        header.transitionId = 21u;
        header.startQpc = 1000u;
        RoundlyMotionPlanRecord priorRecords[2]{};
        for (uint32_t i = 0; i < 2u; ++i) {
            priorRecords[i].token = 601u + i;
            priorRecords[i].role = i == 0u
                ? static_cast<uint32_t>(MotionRole::AppButton)
                : static_cast<uint32_t>(MotionRole::SystemTray);
            priorRecords[i].action = static_cast<uint32_t>(MotionAction::Move);
            priorRecords[i].from = RoundlyShapeRect{
                10.0f, 10.0f + static_cast<float>(i) * 300.0f, 48.0f, 48.0f, 24.0f, 4.0f, 2u, 0u };
            priorRecords[i].to = priorRecords[i].from;
            priorRecords[i].to.y += 100.0f;
        }
        MotionSampler sampler;
        CHECK(sampler.submit(header, priorRecords, 1000u, 1000u, true));
        const auto intermediate = sampler.sample(1003u);
        CHECK(intermediate.shapes[0].shape.y > priorRecords[0].from.y &&
              intermediate.shapes[0].shape.y < priorRecords[0].to.y);

        RoundlyMotionPlanRecord staticRecords[2]{};
        for (uint32_t i = 0; i < 2u; ++i) {
            staticRecords[i] = priorRecords[i];
            staticRecords[i].from = priorRecords[i].to;
            staticRecords[i].to = priorRecords[i].to;
        }
        header.generation = 2u;
        header.transitionId = 22u;
        header.startQpc = 1003u;
        CHECK(sampler.submit(header, staticRecords, 1003u, 1000u, true));
        for (uint32_t offset : { 0u, 80u, 160u }) {
            const auto sample = sampler.sample(1003u + offset);
            for (uint32_t i = 0; i < 2u; ++i) {
                CHECK(motion_shape_rect_equal(sample.shapes[i].shape, staticRecords[i].to));
            }
        }
    }

    // First-frame FITCHECK still reports Docked continuity and empty active circles.
    {
        anim_sync::FirstFrameInput in{};
        in.structuralTransition = true;
        in.dockedContinuityViolation = true;
        auto decision = anim_sync::evaluate_first_frame_entry(in);
        CHECK(decision.checkRequired && !decision.passed && decision.emptyActiveCircleViolation);
        in = {};
        in.structuralTransition = true;
        in.glyphVisible = true;
        decision = anim_sync::evaluate_first_frame_entry(in);
        CHECK(decision.passed);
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

void test_r13_calm_physics_and_clean_motion() {
    std::printf("--- test_r13_calm_physics_and_clean_motion ---\n");

    // 1. Analytical SpringDamper: critical zero-overshoot, underdamped 0.94 unclamped,
    // overdamped, mid-flight retarget velocity continuity, exact settle thresholds.
    {
        SpringDamper s;
        s.configure(kCalmAppearPeriodMs, kCalmSpringDampingCritical);
        s.reset(0.0f, 100.0f);
        CHECK(s.active);
        float prev = 0.0f;
        for (int ms = 1; ms <= 900; ++ms) {
            const SpringDamperSample smp = s.sample_at(static_cast<float>(ms) / 1000.0f);
            CHECK(smp.value <= 100.0f + 1e-4f); // critically damped: zero overshoot
            CHECK(smp.value >= prev - 1e-4f);
            prev = smp.value;
        }
        const float settle = s.settle_time_sec();
        CHECK(settle > 0.10f && settle < 0.50f);
        CHECK(s.settled_at(settle + 0.001f));
        CHECK(std::fabs(s.sample_at(settle + 0.001f).value - 100.0f) <= 0.051f);
        CHECK(std::fabs(s.sample_at(settle + 0.001f).velocity) <= 0.51f);
        // advance() snaps cleanly and returns active=false at settle.
        CHECK(!s.advance(settle + 0.01f));
        CHECK(!s.active);
        CHECK(s.value == 100.0f && s.velocity == 0.0f);

        // Lightly underdamped hover (zeta = 0.94, unclamped): overshoots slightly.
        SpringDamper hover;
        hover.configure(kCalmHoverPeriodMs, kCalmHoverDamping);
        hover.reset(0.0f, 1.0f);
        float peak = 0.0f;
        for (int ms = 0; ms <= 600; ++ms) {
            peak = (std::max)(peak, hover.sample_at(static_cast<float>(ms) / 1000.0f).value);
        }
        CHECK(peak > 1.00005f); // unclamped underdamped response
        CHECK(peak < 1.03f);
        CHECK(hover.settled_at(0.8f));
        CHECK(std::fabs(hover.sample_at(0.8f).value - 1.0f) <= 0.051f);

        // Overdamped: no overshoot, slower settle.
        SpringDamper over;
        over.configure(175.0f, 1.6f);
        over.reset(0.0f, 10.0f);
        for (int ms = 1; ms <= 900; ++ms) {
            const SpringDamperSample smp = over.sample_at(static_cast<float>(ms) / 1000.0f);
            CHECK(smp.value <= 10.0f + 1e-4f && smp.value >= -1e-4f);
        }

        // Mid-flight retarget preserves BOTH position and velocity (no reset to 0).
        SpringDamper r;
        r.configure(kCalmMorphPeriodMs, kCalmSpringDampingCritical);
        r.reset(0.0f, 100.0f);
        const float tMid = 0.06f;
        const SpringDamperSample before = r.sample_at(tMid);
        const float vBefore = before.velocity;
        CHECK(vBefore > 10.0f);
        r.value = before.value;
        r.velocity = before.velocity;
        r.retarget(200.0f);
        const SpringDamperSample justAfter = r.sample_at(0.0f);
        CHECK(std::fabs(justAfter.value - before.value) <= 1e-4f);
        CHECK(std::fabs(justAfter.velocity - vBefore) <= 1e-3f);
        const SpringDamperSample after = r.sample_at(0.002f);
        CHECK(after.value > before.value); // keeps moving toward the new target
        CHECK(after.velocity > 0.0f);
        r.advance(0.002f);
        CHECK(std::fabs(r.value - after.value) <= 1e-3f);

        // nowSec overload evaluates the anchor at nowSec before retargeting.
        SpringDamper r2;
        r2.configure(kCalmMorphPeriodMs, kCalmSpringDampingCritical);
        r2.reset(0.0f, 100.0f);
        const SpringDamperSample at60 = r2.sample_at(0.06f);
        r2.retarget(200.0f, 0.06f);
        CHECK(std::fabs(r2.value - at60.value) <= 1e-4f);
        CHECK(std::fabs(r2.velocity - at60.velocity) <= 1e-3f);
        CHECK(std::fabs(r2.sample_at(0.0f).value - at60.value) <= 1e-4f);

        // 2D critically damped pointer filter: snap, glide, retarget continuity, settle.
        SpringDamper2D f;
        f.configure(kCalmPointerResponseMs, kCalmSpringDampingCritical);
        f.snap(24.0f, 24.0f);
        CHECK(!f.active());
        f.reset(24.0f, 24.0f, 80.0f, 24.0f);
        CHECK(f.active());
        const float midX = f.sample_at(0.030f).x;
        CHECK(midX > 24.0f && midX < 80.0f);
        const float vxMid = f.sample_at(0.030f).vx;
        CHECK(vxMid > 0.0f);
        f.x.value = midX;
        f.x.velocity = vxMid;
        f.x.retarget(140.0f);
        CHECK(std::fabs(f.x.sample_at(0.0f).value - midX) <= 1e-4f);
        CHECK(std::fabs(f.x.sample_at(0.0f).velocity - vxMid) <= 1e-3f);
        CHECK(f.settle_time_sec() > 0.05f && f.settle_time_sec() < 1.0f);
    }

    // 2. MotionProfile bitfield decoding and auto-Instant constraints.
    {
        CHECK(decode_motion_profile(0u) == MotionProfile::Fluid);
        CHECK(decode_motion_profile(1u << 19) == MotionProfile::Calm);
        CHECK(decode_motion_profile(2u << 19) == MotionProfile::Instant);
        CHECK(decode_motion_profile(3u << 19) == MotionProfile::Fluid); // reserved maps to Fluid
        CHECK(resolve_effective_motion_profile(0u, true, false, false) == MotionProfile::Fluid);
        CHECK(resolve_effective_motion_profile(1u << 19, true, false, false) == MotionProfile::Calm);
        CHECK(resolve_effective_motion_profile(2u << 19, true, false, false) == MotionProfile::Instant);
        CHECK(resolve_effective_motion_profile(1u << 19, false, false, false) == MotionProfile::Instant);
        CHECK(resolve_effective_motion_profile(1u << 19, true, true, false) == MotionProfile::Instant);
        CHECK(resolve_effective_motion_profile(2u << 19, true, false, true) == MotionProfile::Instant);
        CHECK((motion_profile_plan_flags(MotionProfile::Fluid) & kMotionPlanFlagCalmSpring) != 0u);
        CHECK((motion_profile_plan_flags(MotionProfile::Calm) & kMotionPlanFlagProfileCalm) != 0u);
        CHECK((motion_profile_plan_flags(MotionProfile::Instant) & kMotionPlanFlagProfileInstant) != 0u);
        CHECK((motion_profile_plan_flags(MotionProfile::Calm) & kMotionPlanFlagProfileInstant) == 0u);
        CHECK((motion_profile_plan_flags(MotionProfile::Instant) & ~kMotionPlanKnownFlags) == 0u);

        MotionStateTransitionPolicy calm = calm_motion_state_transition_policy(
            DynamicStateId::Desktop, DynamicStateId::MaximizedWindow, true,
            true, false, false, false, true, MotionProfile::Fluid);
        CHECK(calm.motionAllowed && calm.durationMs == kCalmMaximizedDurationMs);
        MotionStateTransitionPolicy instant = calm_motion_state_transition_policy(
            DynamicStateId::Desktop, DynamicStateId::MaximizedWindow, true,
            true, false, false, false, true, MotionProfile::Instant);
        CHECK(!instant.motionAllowed && instant.durationMs == 0u);
        MotionStateTransitionPolicy calmFade = calm_motion_state_transition_policy(
            DynamicStateId::Desktop, DynamicStateId::VisibleWindow, true,
            true, false, false, false, true, MotionProfile::Calm);
        CHECK(calmFade.durationMs == kCalmFadeOnlyDurationMs);
    }

    // 3. CompositorGlyphProbe + RevealTracker: zero empty glass circles.
    {
        anim_sync::RectF slot{ 10.0f, 5.0f, 38.0f, 38.0f };
        anim_sync::CompositorGlyphProbe probe{};
        CHECK(anim_sync::evaluate_compositor_glyph_visibility(probe, slot) ==
              anim_sync::GlyphVisibility::Unknown); // headless fallback
        probe.hasVisual = true;
        CHECK(anim_sync::evaluate_compositor_glyph_visibility(probe, slot) ==
              anim_sync::GlyphVisibility::Visible);
        probe.visualOpacity = 0.04f;
        CHECK(anim_sync::evaluate_compositor_glyph_visibility(probe, slot) ==
              anim_sync::GlyphVisibility::Hidden);
        probe.visualOpacity = 0.5f;
        probe.visualIsVisible = false;
        CHECK(anim_sync::evaluate_compositor_glyph_visibility(probe, slot) ==
              anim_sync::GlyphVisibility::Hidden);
        probe.visualIsVisible = true;
        probe.scaleX = 0.02f;
        CHECK(anim_sync::evaluate_compositor_glyph_visibility(probe, slot) ==
              anim_sync::GlyphVisibility::Hidden);
        probe.scaleX = 1.0f;
        probe.offsetXPx = -80.0f; // parked/sliding off-slot
        CHECK(anim_sync::evaluate_compositor_glyph_visibility(probe, slot) ==
              anim_sync::GlyphVisibility::Hidden);
        probe.offsetXPx = 0.0f;
        probe.offsetYPx = 0.0f;
        CHECK(anim_sync::evaluate_compositor_glyph_visibility(probe, slot) ==
              anim_sync::GlyphVisibility::Visible);

        anim_sync::RevealTracker tracker;
        anim_sync::RevealInput in{};
        in.isNew = true;
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Hidden; // compositor opacity <= 0.05 during entrance
        in.nowMs = 1000;
        auto d = tracker.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::NeutralCommon);
        CHECK(!d.hitTestActive && !d.glyphReady);
        CHECK(tracker.pending(1000));
        in.nowMs = 1008; // fast 8 ms refresh still held
        d = tracker.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::NeutralCommon && !d.hitTestActive && !d.glyphReady);
        in.nowMs = 1016; // first visible compositor frame transitions immediately to Element
        in.glyph = anim_sync::GlyphVisibility::Visible;
        d = tracker.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Element && d.hitTestActive && d.glyphReady);
        CHECK(!tracker.pending(1016));

        anim_sync::RevealTracker timeoutTracker;
        in = {};
        in.isNew = true;
        in.validContentBox = true;
        in.glyph = anim_sync::GlyphVisibility::Hidden;
        in.nowMs = 2000;
        d = timeoutTracker.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::NeutralCommon && !d.hitTestActive);
        in.nowMs = 2121; // bounded <= 150 ms
        d = timeoutTracker.evaluate(in);
        CHECK(d.mode == anim_sync::BackingMode::Hidden && d.timedOut && !d.hitTestActive);
        CHECK(!timeoutTracker.pending(2121));
    }

    // 4. Calm MotionSampler: Appear/Remove springs, retarget velocity continuity,
    // Calm fade-only profile, Instant snap, and StartButton overlap suppression.
    {
        const uint64_t hz = 1000ull; // 1 tick == 1 ms
        const uint64_t t0 = 1000ull;
        const RoundlyShapeRect full{ 10.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
        const RoundlyShapeRect scaled = motion_shape_scaled_about_center(full, 0.94f);

        // Appear: presence 0 -> 1 and scale 0.94 -> 1.00, zero overshoot.
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 1001u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = kCalmAppearDurationMs; h.count = 1u; h.transitionId = 1u;
            h.flags = motion_profile_plan_flags(MotionProfile::Fluid);
            h.startQpc = t0;
            RoundlyMotionPlanRecord r{};
            r.token = 1u;
            r.role = static_cast<uint32_t>(MotionRole::AppButton);
            r.action = static_cast<uint32_t>(MotionAction::Appear);
            r.from = scaled;
            r.to = full;
            CHECK(sm.submit(h, &r, t0, hz));
            float prevPresence = 0.0f;
            for (uint64_t ms = 0; ms <= 500; ms += 5) {
                const MotionSample s = sm.sample(t0 + ms);
                CHECK(s.shapes[0].presence >= -1e-4f && s.shapes[0].presence <= 1.0f + 1e-4f);
                CHECK(s.shapes[0].shape.w <= full.w + 1e-3f);
                CHECK(s.shapes[0].shape.w >= scaled.w - 1e-3f);
                CHECK(s.shapes[0].presence >= prevPresence - 1e-4f);
                prevPresence = s.shapes[0].presence;
            }
            const MotionSample mid = sm.sample(t0 + 44);
            CHECK(mid.shapes[0].presence > 0.2f && mid.shapes[0].presence < 0.95f);
            CHECK(sm.active(t0 + 40));
            CHECK(sm.active(t0 + kCalmAppearDurationMs));
            CHECK(!sm.active(t0 + 600));
            CHECK(sm.next_deadline_qpc() > t0 + kCalmAppearDurationMs);
            CHECK(sm.next_deadline_qpc() < t0 + 600u);
            const MotionSample done = sm.sample(t0 + 600);
            CHECK(done.shapes[0].presence == 1.0f && motion_shape_rect_equal(done.shapes[0].shape, full));
        }

        // Remove: anchored at last slot center, scale 1.00 -> 0.94, presence 1 -> 0 over 90 ms.
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 1001u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = kCalmRemoveDurationMs; h.count = 1u; h.transitionId = 2u;
            h.flags = motion_profile_plan_flags(MotionProfile::Fluid);
            h.startQpc = t0;
            RoundlyMotionPlanRecord r{};
            r.token = 2u;
            r.role = static_cast<uint32_t>(MotionRole::AppButton);
            r.action = static_cast<uint32_t>(MotionAction::Remove);
            r.from = full;
            r.to = scaled;
            CHECK(sm.submit(h, &r, t0, hz));
            const MotionSample mid = sm.sample(t0 + 45);
            CHECK(mid.shapes[0].presence > 0.05f && mid.shapes[0].presence < 0.5f);
            CHECK(mid.shapes[0].shape.w > scaled.w && mid.shapes[0].shape.w < full.w);
            CHECK(std::fabs((mid.shapes[0].shape.x + mid.shapes[0].shape.w * 0.5f) - 30.0f) <= 0.05f);
            const MotionSample done = sm.sample(t0 + 600);
            CHECK(done.shapes[0].presence == 0.0f);
            CHECK(std::fabs(done.shapes[0].shape.w - scaled.w) <= 1e-3f);
            CHECK(std::fabs((done.shapes[0].shape.x + done.shapes[0].shape.w * 0.5f) - 30.0f) <= 0.05f);
            CHECK(!sm.active(t0 + 600));
            CHECK(sm.next_deadline_qpc() > t0 + kCalmRemoveDurationMs && sm.next_deadline_qpc() < t0 + 600u);
        }

        // Mid-flight retarget preserves position AND velocity continuity.
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 1001u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = kCalmAppearDurationMs; h.count = 1u; h.transitionId = 3u;
            h.flags = motion_profile_plan_flags(MotionProfile::Fluid);
            h.startQpc = t0;
            RoundlyMotionPlanRecord r{};
            r.token = 3u;
            r.role = static_cast<uint32_t>(MotionRole::AppButton);
            r.action = static_cast<uint32_t>(MotionAction::Move);
            r.from = RoundlyShapeRect{ 0.0f, 0.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            r.to = RoundlyShapeRect{ 100.0f, 0.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            CHECK(sm.submit(h, &r, t0, hz));
            const float xMid = sm.sample(t0 + 40).shapes[0].shape.x;
            const float xBefore = sm.sample(t0 + 39).shapes[0].shape.x;
            const float xAfter = sm.sample(t0 + 41).shapes[0].shape.x;
            const float vBefore = (xAfter - xBefore) * 500.0f;
            CHECK(xMid > 0.5f && xMid < 100.0f);
            CHECK(vBefore > 10.0f);
            h.generation = 2u;
            h.transitionId = 4u;
            h.startQpc = t0 + 40u;
            r.from = r.to;
            r.to = RoundlyShapeRect{ 200.0f, 0.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            CHECK(sm.submit(h, &r, t0 + 40u, hz, false, false));
            const MotionSample retarget = sm.sample(t0 + 40u);
            CHECK(std::fabs(retarget.shapes[0].shape.x - xMid) <= 0.01f);
            const float xNext = sm.sample(t0 + 41u).shapes[0].shape.x;
            CHECK(xNext - retarget.shapes[0].shape.x > 0.5f); // velocity preserved, no reset to 0
        }

        // Calm profile: no spatial shift/scale, only a subtle ~110 ms presence fade.
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 1001u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = kCalmFadeOnlyDurationMs; h.count = 1u; h.transitionId = 5u;
            h.flags = motion_profile_plan_flags(MotionProfile::Calm);
            h.startQpc = t0;
            RoundlyMotionPlanRecord r{};
            r.token = 4u;
            r.role = static_cast<uint32_t>(MotionRole::AppButton);
            r.action = static_cast<uint32_t>(MotionAction::Appear);
            r.from = scaled;
            r.to = full;
            CHECK(sm.submit(h, &r, t0, hz));
            const MotionSample mid = sm.sample(t0 + 55);
            CHECK(motion_shape_rect_equal(mid.shapes[0].shape, full)); // static geometry
            CHECK(mid.shapes[0].presence > 0.05f && mid.shapes[0].presence < 0.99f);
            const MotionSample done = sm.sample(t0 + 400);
            CHECK(done.shapes[0].presence == 1.0f && !sm.active(t0 + 400));
        }

        // Instant profile: 0 ms immediate snap, active=false.
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 1001u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = 1u; h.count = 1u; h.transitionId = 6u;
            h.flags = motion_profile_plan_flags(MotionProfile::Instant);
            h.startQpc = t0;
            RoundlyMotionPlanRecord r{};
            r.token = 5u;
            r.role = static_cast<uint32_t>(MotionRole::AppButton);
            r.action = static_cast<uint32_t>(MotionAction::Appear);
            r.from = scaled;
            r.to = full;
            CHECK(sm.submit(h, &r, t0, hz));
            const MotionSample s = sm.sample(t0);
            CHECK(!sm.active(t0));
            CHECK(s.shapes[0].presence == 1.0f);
            CHECK(motion_shape_rect_equal(s.shapes[0].shape, full));
            CHECK(sm.next_deadline_qpc() == t0);
        }

        // Retained departing contour overlapping a present StartButton is suppressed.
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 1001u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = kCalmRemoveDurationMs; h.count = 2u; h.transitionId = 7u;
            h.flags = motion_profile_plan_flags(MotionProfile::Fluid);
            h.startQpc = t0;
            RoundlyMotionPlanRecord rem[2]{};
            rem[0].token = 20u;
            rem[0].role = static_cast<uint32_t>(MotionRole::AppButton);
            rem[0].action = static_cast<uint32_t>(MotionAction::Remove);
            rem[0].from = RoundlyShapeRect{ 10.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            rem[0].to = motion_shape_scaled_about_center(rem[0].from, 0.94f);
            rem[1] = rem[0];
            rem[1].token = 22u;
            rem[1].from.x = 300.0f;
            rem[1].to = motion_shape_scaled_about_center(rem[1].from, 0.94f);
            CHECK(sm.submit(h, rem, t0, hz));
            RoundlyMotionPlanHeader h2 = h;
            h2.generation = 2u;
            h2.transitionId = 8u;
            h2.startQpc = t0 + 20u;
            h2.count = 2u;
            RoundlyMotionPlanRecord cur[2]{};
            cur[0].token = 21u;
            cur[0].role = static_cast<uint32_t>(MotionRole::StartButton);
            cur[0].action = static_cast<uint32_t>(MotionAction::Move);
            cur[0].from = RoundlyShapeRect{ 20.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 1u, kShapeFlagElement };
            cur[0].to = cur[0].from;
            cur[1].token = 23u;
            cur[1].role = static_cast<uint32_t>(MotionRole::AppButton);
            cur[1].action = static_cast<uint32_t>(MotionAction::Move);
            cur[1].from = RoundlyShapeRect{ 400.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            cur[1].to = cur[1].from;
            CHECK(sm.submit(h2, cur, t0 + 20u, hz, true, true));
            const MotionSample s = sm.sample(t0 + 20u);
            bool sawStart = false, sawOverlapRemoval = false, sawFarRemoval = false;
            for (uint32_t i = 0; i < s.count; ++i) {
                if (s.shapes[i].token == 21u) sawStart = true;
                if (s.shapes[i].token == 20u) sawOverlapRemoval = true;
                if (s.shapes[i].token == 22u) sawFarRemoval = true;
            }
            CHECK(sawStart);
            CHECK(!sawOverlapRemoval); // departing contour overlapping StartButton suppressed
            CHECK(sawFarRemoval);      // non-overlapping removal still present
        }
    }

    // 5. Clean exit contours: element removals are dropped synchronously; island
    // removals stay anchored at the last valid slot center and guard StartButton.
    {
        TapLayoutSnapshot prev{};
        prev.frame.monitorIndex = 1001u;
        prev.frame.shapeCount = 4u;
        TapLayoutShape startShape{};
        startShape.token = 1u;
        startShape.role = static_cast<uint32_t>(MotionRole::StartButton);
        startShape.shape = RoundlyShapeRect{ 10.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 1u, kShapeFlagElement };
        TapLayoutShape overlapApp{};
        overlapApp.token = 2u;
        overlapApp.role = static_cast<uint32_t>(MotionRole::AppButton);
        overlapApp.shape = RoundlyShapeRect{ 20.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
        TapLayoutShape farApp{};
        farApp.token = 3u;
        farApp.role = static_cast<uint32_t>(MotionRole::AppButton);
        farApp.shape = RoundlyShapeRect{ 200.0f, 4.0f, 40.0f, 40.0f, 16.0f, 2.0f, 2u, kShapeFlagElement };
        TapLayoutShape farIsland{};
        farIsland.token = 4u;
        farIsland.role = static_cast<uint32_t>(MotionRole::AppButton);
        farIsland.shape = RoundlyShapeRect{ 300.0f, 4.0f, 100.0f, 40.0f, 16.0f, 3.8f, 2u, kShapeFlagIsland };
        prev.shapes = { startShape, overlapApp, farApp, farIsland };

        TapLayoutSnapshot cur{};
        cur.frame.monitorIndex = 1001u;
        cur.frame.shapeCount = 1u;
        cur.shapes = { startShape };

        const auto records = build_tap_layout_motion_records(&prev, cur, 1001u);
        // start Move + farIsland Remove; both individual element apps are dropped.
        CHECK(records.size() == 2u);
        const RoundlyMotionPlanRecord* removal = nullptr;
        for (const auto& rec : records) {
            CHECK(rec.token != 2u && rec.token != 3u);
            if (rec.token == 4u) removal = &rec;
        }
        CHECK(removal != nullptr);
        if (removal != nullptr) {
            CHECK(removal->action == static_cast<uint32_t>(MotionAction::Remove));
            CHECK(motion_shape_rect_equal(removal->from, farIsland.shape));
            CHECK(std::fabs(removal->to.w - 100.0f * 0.94f) <= 1e-3f);
            CHECK(std::fabs((removal->to.x + removal->to.w * 0.5f) - 350.0f) <= 0.05f);
            CHECK(removal->to.flags == kShapeFlagIsland);
        }

        // T1 visual list also filters an element removal overlapping StartButton.
        MotionSample sample{};
        sample.count = 1u;
        sample.shapes[0].token = 2u;
        sample.shapes[0].role = static_cast<uint32_t>(MotionRole::AppButton);
        sample.shapes[0].action = static_cast<uint32_t>(MotionAction::Remove);
        sample.shapes[0].shape = overlapApp.shape;
        sample.shapes[0].to = overlapApp.shape;
        sample.shapes[0].progress = 0.5f;
        sample.shapes[0].presence = 0.5f;
        const auto visual = tap_t1_visual_shapes_with_removals(cur, sample);
        CHECK(visual.size() == 1u && visual[0].token == 1u);
    }

    // 6. TapLayoutCommitGate: 0-frame pass-through for valid native frames, including
    // after invalid geometry and resize/DPI change; unarranged omissions never stall.
    {
        auto makeFrame = [](uint32_t count, float offset, uint32_t width = 1920u) {
            RoundlyLayoutFrame frame{};
            frame.protocolVersion = kProtocolVersion;
            frame.monitorIndex = 1001u;
            frame.dpi = 96u;
            frame.widthPx = width;
            frame.heightPx = 48u;
            frame.shapeCount = count;
            for (uint32_t i = 0; i < count && i < kMaxShapes; ++i) {
                frame.shapes[i] = RoundlyShapeRect{
                    offset + static_cast<float>(i) * 50.0f, 4.0f, 40.0f, 40.0f, 12.0f, 4.0f, 2u, kShapeFlagElement };
            }
            return frame;
        };
        TapLayoutCommitInput valid{};
        TapLayoutCommitGate gate;
        const auto cleanA = gate.observe(makeFrame(2u, 10.0f), valid);
        CHECK(cleanA.accepted && cleanA.changed);
        const auto cleanB = gate.observe(makeFrame(2u, 60.0f), valid);
        CHECK(cleanB.accepted && cleanB.changed);

        TapLayoutCommitInput unarranged{};
        unarranged.hasUnarrangedElement = true;
        const auto omitted = gate.observe(makeFrame(2u, 200.0f), unarranged);
        CHECK(omitted.accepted && omitted.changed && omitted.omittedUnarranged == 1u);

        const auto cp = gate.checkpoint();
        CHECK(cp.hasCommitted && cp.consecutiveRejects == 0u);
        TapLayoutCommitGate restored;
        restored.restore(cp);
        const auto restoredNext = restored.observe(makeFrame(2u, 320.0f), valid);
        CHECK(restoredNext.accepted && restoredNext.changed);

        TapLayoutCommitGate jitter;
        CHECK(jitter.observe(makeFrame(2u, 10.0f), valid).accepted);
        TapLayoutCommitInput resizeInput{};
        resizeInput.resizeJitter = true;
        const auto j1 = jitter.observe(makeFrame(2u, 20.0f), resizeInput);
        CHECK(j1.accepted && j1.changed && j1.refreshDelayMs == 0u);
        const auto j2 = jitter.observe(makeFrame(2u, 30.0f), resizeInput);
        CHECK(j2.accepted && j2.changed);

        TapLayoutCommitGate dimsGate;
        CHECK(dimsGate.observe(makeFrame(2u, 10.0f, 1920u), valid).accepted);
        const auto d1 = dimsGate.observe(makeFrame(2u, 10.0f, 2560u), valid);
        CHECK(d1.accepted && d1.changed && d1.refreshDelayMs == 0u);
    }

    // 7. T2 geometry morphing + Circles <-> Islands droplet coalescing/splitting.
    {
        TapLayoutSnapshot circles{};
        circles.frame.monitorIndex = 1001u;
        circles.frame.shapeCount = 2u;
        circles.shapes.resize(2u);
        for (size_t i = 0; i < 2u; ++i) {
            circles.shapes[i].token = 100u + i;
            circles.shapes[i].role = static_cast<uint32_t>(MotionRole::AppButton);
            circles.shapes[i].shape = RoundlyShapeRect{
                10.0f + static_cast<float>(i) * 50.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
        }
        TapLayoutSnapshot island{};
        island.frame.monitorIndex = 1001u;
        island.frame.shapeCount = 1u;
        island.shapes.resize(1u);
        island.shapes[0].token = tap_layout_group_token(1001u, 2u);
        island.shapes[0].role = static_cast<uint32_t>(MotionRole::AppButton);
        island.shapes[0].shape = RoundlyShapeRect{ 10.0f, 4.0f, 100.0f, 40.0f, 18.0f, 3.8f, 2u, kShapeFlagIsland };

        const auto coalesce = build_tap_layout_motion_records(&circles, island, 1001u);
        CHECK(coalesce.size() == 2u); // N app contours survive coalescing
        float covered = 0.0f;
        for (const auto& rec : coalesce) {
            CHECK(rec.action == static_cast<uint32_t>(MotionAction::Morph));
            CHECK(rec.to.groupId == 2u);
            CHECK((rec.to.flags & kShapeFlagElement) == 0u); // GPU sminBlend coalesces droplets
            CHECK((rec.from.flags & kShapeFlagElement) != 0u);
            CHECK(rec.from.w == 40.0f && rec.to.w > 1.0f);
            covered += rec.to.w;
        }
        CHECK(std::fabs(covered - 100.0f) <= 1.0f);

        const auto split = build_tap_layout_motion_records(&island, circles, 1001u);
        CHECK(split.size() == 2u);
        for (const auto& rec : split) {
            CHECK(rec.action == static_cast<uint32_t>(MotionAction::Morph));
            CHECK((rec.to.flags & kShapeFlagElement) != 0u);
            CHECK(rec.from.groupId == 2u);
            CHECK(rec.from.x >= 9.5f && rec.from.x + rec.from.w <= 110.5f);
            CHECK(rec.from.w == 50.0f);
        }

        // R14-W3 records contract: Circles elements are direct-follow (kShapeFlagElement
        // on both endpoints, no element Remove); island boundaries and coalesce/split
        // are island morphs.
        for (const auto& rec : coalesce) {
            CHECK(tap_motion_record_is_island_morph(rec));
            CHECK(!tap_motion_record_is_direct_follow(rec));
        }
        for (const auto& rec : split) {
            CHECK(tap_motion_record_is_island_morph(rec));
            CHECK(!tap_motion_record_is_direct_follow(rec));
        }

        // Settled T2 morph: from != to (not the stale static external geometry override).
        TapLayoutSnapshot moved = circles;
        moved.shapes[0].shape.x += 24.0f;
        const auto morph = build_tap_layout_motion_records(&circles, moved, 1001u, false);
        CHECK(morph.size() == 2u && morph[0].from.x != morph[0].to.x);
        CHECK(morph[0].action == static_cast<uint32_t>(MotionAction::Move));
        CHECK(tap_motion_record_is_direct_follow(morph[0]));
        CHECK(!tap_motion_record_is_island_morph(morph[0]));
        CHECK((morph[0].to.flags & kShapeFlagElement) != 0u);
        const auto staticMorph = build_tap_layout_motion_records(&circles, moved, 1001u, true);
        CHECK(staticMorph.size() == 2u && motion_shape_rect_equal(staticMorph[0].from, staticMorph[0].to));
        CHECK(tap_motion_record_is_direct_follow(staticMorph[0]));

        // Island boundary resize between two Islands frames is an island morph.
        TapLayoutSnapshot islandResized = island;
        islandResized.shapes[0].shape.w = 140.0f;
        const auto islandMorph = build_tap_layout_motion_records(&island, islandResized, 1001u);
        CHECK(islandMorph.size() == 1u);
        CHECK(islandMorph[0].action == static_cast<uint32_t>(MotionAction::Morph));
        CHECK(tap_motion_record_is_island_morph(islandMorph[0]));
        CHECK(!tap_motion_record_is_direct_follow(islandMorph[0]));
        CHECK(islandMorph[0].from.w == 100.0f && islandMorph[0].to.w == 140.0f);
    }

    // 8. 2D critically damped pointer filter in WorkerPointerState.
    {
        constexpr uint64_t hz = 10000000ull;
        const uint64_t t0 = 1000000ull;
        const auto ms = [hz](uint64_t v) { return roundly::motion_ms_to_qpc(static_cast<uint32_t>(v), hz); };
        RoundlyShapeRect shapes[2] = {
            RoundlyShapeRect{ 4.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, 0u },
            RoundlyShapeRect{ 260.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, 0u }
        };
        const auto ptr = [](uint32_t phase, float x, float y, uint64_t qpc) {
            RoundlyMotionPointerPayload p{};
            p.monitorKey = 1001u; p.epoch = 1u; p.generation = 1u;
            p.phase = phase; p.xPx = x; p.yPx = y; p.qpc = qpc;
            return p;
        };
        WorkerPointerState st;
        st.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Move), 24.0f, 24.0f, t0), shapes, 2u, t0, hz);
        CHECK(st.x() == 24.0f && st.y() == 24.0f && st.raw_x() == 24.0f); // snap, no jump from (0,0)
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Move), 280.0f, 24.0f, t0 + ms(1)), shapes, 2u, t0 + ms(1), hz);
        CHECK(st.raw_x() == 280.0f);
        CHECK(st.x() == 24.0f); // retarget is continuous, no jump from (0,0) or to target
        st.update(t0 + ms(30), hz, 120u);
        const float x30 = st.x();
        CHECK(x30 > 24.0f && x30 < 280.0f);
        CHECK(st.next_deadline_qpc() != 0u);
        st.update(t0 + ms(60), hz, 120u);
        CHECK(st.x() > x30);
        // Mid-flight retarget continuity: no position jump at retarget time.
        const float xAtRetarget = st.x();
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Move), 120.0f, 24.0f, t0 + ms(60)), shapes, 2u, t0 + ms(60), hz);
        CHECK(std::fabs(st.x() - xAtRetarget) <= 0.05f);
        // Settles to the final target and releases the deadline (~90 ms after stop).
        st.update(t0 + ms(600), hz, 120u);
        CHECK(std::fabs(st.x() - 120.0f) <= 0.05f);
        CHECK(!st.active(t0 + ms(600)));
        CHECK(st.next_deadline_qpc() == 0u);
        // Cancel / CaptureLost reset the filter immediately.
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Move), 24.0f, 24.0f, t0 + ms(601)), shapes, 2u, t0 + ms(601), hz);
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Move), 280.0f, 24.0f, t0 + ms(602)), shapes, 2u, t0 + ms(602), hz);
        CHECK(st.next_deadline_qpc() != 0u);
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Cancel), 280.0f, 24.0f, t0 + ms(603)), shapes, 2u, t0 + ms(603), hz);
        CHECK(!worker_pointer_cursor_visible(st));
        CHECK(st.next_deadline_qpc() == 0u);
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Down), 24.0f, 24.0f, t0 + ms(610)), shapes, 2u, t0 + ms(610), hz);
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Up), 24.0f, 24.0f, t0 + ms(612)), shapes, 2u, t0 + ms(612), hz);
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::Move), 280.0f, 24.0f, t0 + ms(613)), shapes, 2u, t0 + ms(613), hz);
        st.apply(ptr(static_cast<uint32_t>(MotionPointerPhase::CaptureLost), 280.0f, 24.0f, t0 + ms(614)), shapes, 2u, t0 + ms(614), hz);
        CHECK(!worker_pointer_cursor_visible(st));
        CHECK(st.next_deadline_qpc() == 0u);
    }

    // 9. PropertyRollbackJournal LIFO reset of CompositionVisual.Translation.
    {
        struct TranslationBackend final : public IPropertyRollbackBackend {
            std::unordered_map<std::wstring, PropertyValue> values;
            std::vector<std::wstring> ops;
            static std::wstring key(uint64_t h, const std::wstring& p) {
                return std::to_wstring(h) + L"|" + p;
            }
            bool read_local_value(uint64_t h, const std::wstring& p, PropertyValue& out) noexcept override {
                auto it = values.find(key(h, p));
                out = (it == values.end()) ? PropertyValue::unset() : it->second;
                return true;
            }
            bool set_value(uint64_t h, const std::wstring& p, const PropertyValue& v) noexcept override {
                ops.push_back(L"set:" + p);
                values[key(h, p)] = v;
                return true;
            }
            bool clear_value(uint64_t h, const std::wstring& p) noexcept override {
                ops.push_back(L"clear:" + p);
                values.erase(key(h, p));
                return true;
            }
            bool get_child_visual(uint64_t, std::any& out) noexcept override {
                out = std::any(std::string{});
                return true;
            }
            bool set_child_visual(uint64_t, const std::any&) noexcept override { return true; }
        };
        TranslationBackend backend;
        PropertyRollbackJournal journal(&backend);
        CHECK(journal.set_property(10u, kPropVisualTranslation,
            PropertyValue::from(std::wstring(L"translation"))));
        CHECK(journal.set_property(10u, L"UIElement.Opacity", PropertyValue::from(0.5)));
        backend.ops.clear();
        const RollbackStats stats = journal.rollback_all();
        CHECK(stats.clearedValues == 2u);
        CHECK(backend.ops.size() == 2u);
        if (backend.ops.size() == 2u) {
            // LIFO: Opacity (written last) is cleared before Translation.
            CHECK(backend.ops[0] == std::wstring(L"clear:UIElement.Opacity"));
            CHECK(backend.ops[1] == std::wstring(L"clear:") + kPropVisualTranslation);
        }
        CHECK(journal.tracked_property_count() == 0u);

        CHECK(journal.set_property(11u, kPropVisualTranslation,
            PropertyValue::from(std::wstring(L"translation"))));
        backend.ops.clear();
        const RollbackStats elemStats = journal.rollback_element(11u);
        CHECK(elemStats.clearedValues == 1u);
        CHECK(backend.ops.size() == 1u &&
              backend.ops[0] == std::wstring(L"clear:") + kPropVisualTranslation);
    }

    // 10. Text corridor flags (bit 6) and anchor accuracy <= 4 px.
    {
        auto makeElements = [](float startShift, float appsShift, float trayShift) {
            std::vector<MeasuredElement> els;
            auto add = [&](TaskbarElementKind kind, float x, float y, float w, float h, bool isText) {
                MeasuredElement me{};
                me.kind = kind;
                me.x = x; me.y = y; me.w = w; me.h = h;
                me.visible = true;
                me.isText = isText;
                me.chrome = Box{ x + 2.0f, y + 2.0f, w - 4.0f, h - 4.0f };
                me.content = Box{ x + 6.0f, y + 6.0f, w - 12.0f, h - 12.0f };
                els.push_back(me);
            };
            add(TaskbarElementKind::StartButton, 100.0f + startShift, 4.0f, 40.0f, 40.0f, false);
            add(TaskbarElementKind::AppButton, 150.0f + appsShift, 4.0f, 40.0f, 40.0f, false);
            add(TaskbarElementKind::AppButton, 196.0f + appsShift, 4.0f, 40.0f, 40.0f, false);
            add(TaskbarElementKind::TrayChevron, 620.0f + trayShift, 8.0f, 32.0f, 32.0f, false);
            add(TaskbarElementKind::InputIndicator, 660.0f + trayShift, 8.0f, 32.0f, 32.0f, true);
            add(TaskbarElementKind::Clock, 700.0f + trayShift, 8.0f, 80.0f, 32.0f, true);
            return els;
        };
        for (LayoutMode mode : { LayoutMode::IndividualElements, LayoutMode::Islands }) {
            LayoutCalcInput in{};
            in.monitorIndex = 1001u;
            in.edge = TaskbarEdge::Bottom;
            in.dpi = 96u;
            in.widthPx = 1920u;
            in.heightPx = 48u;
            in.layout = make_default_layout(mode);
            in.shadowExpandPx = 0.0f;
            in.elements = makeElements(44.0f, 44.0f, -32.0f);
            const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
            CHECK(frame.shapeCount > 0u);
            bool sawCorridor = false;
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                const auto& s = frame.shapes[i];
                if (s.groupId == 3u || s.groupId == 4u) {
                    CHECK((s.flags & roundly::tap::kShapeFlagTextCorridor) != 0u);
                    sawCorridor = true;
                }
            }
            CHECK(sawCorridor);
            // Every Start/Apps/SystemTray element anchor lies inside its group shape (+-4 px).
            for (const auto& el : in.elements) {
                const uint32_t gid = RgnCalculator::element_group_id(el.kind);
                if (gid > 3u) continue;
                const float cx = el.x + el.w * 0.5f;
                const float cy = el.y + el.h * 0.5f;
                bool contained = false;
                for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                    const auto& s = frame.shapes[i];
                    if (s.groupId != gid && !(gid == 3u && s.groupId == 4u)) continue;
                    if (cx >= s.x - 4.0f && cx <= s.x + s.w + 4.0f &&
                        cy >= s.y - 4.0f && cy <= s.y + s.h + 4.0f) {
                        contained = true;
                        break;
                    }
                }
                CHECK(contained);
            }
            // MotionPlan records preserve the text corridor bit.
            std::vector<TapMotionElement> ready;
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                TapMotionElement e{};
                e.token = 500u + i;
                e.role = tap_motion_role_for_group(frame.shapes[i].groupId);
                e.to = anim_sync::RectF{ frame.shapes[i].x, frame.shapes[i].y, frame.shapes[i].w, frame.shapes[i].h };
                e.toShape = frame.shapes[i];
                e.hasToShape = true;
                ready.push_back(e);
            }
            const TapLayoutSnapshot snap = make_tap_layout_snapshot(frame, ready, 1001u, false);
            const auto planRecords = build_tap_layout_motion_records(nullptr, snap, 1001u);
            bool planHasCorridor = false;
            for (const auto& rec : planRecords) {
                if ((rec.to.flags & roundly::tap::kShapeFlagTextCorridor) != 0u) planHasCorridor = true;
            }
            CHECK(planHasCorridor);
        }
    }

    // 11. Adversarial safety regressions (P1-1 64KB stack, P1-2 Calm->Legacy reset,
    //     P1-4 multi-frame Hidden + staggered NeutralCommon, P2 Leave snap & skipHandles Translation).
    {
        // P1-1: 64 KB stack reserve thread runs 64-shape Calm submit, Legacy submit & coverage check without overflow.
        struct StackTestCtx {
            bool ok = false;
        } stackCtx{};
        HANDLE hThread = CreateThread(
            nullptr,
            65536u,
            [](LPVOID param) -> DWORD {
                auto* ctx = static_cast<StackTestCtx*>(param);
                auto sampler = std::make_unique<MotionSampler>();
                RoundlyMotionPlanHeader ph{};
                ph.monitorKey = 1001u;
                ph.epoch = 1u;
                ph.generation = 1u;
                ph.durationMs = kCalmAppearDurationMs;
                ph.count = kMotionMaxPlanRecords;
                ph.flags = kMotionPlanFlagCalmSpring;
                ph.transitionId = 1001u;
                ph.startQpc = 1000000u;
                std::vector<RoundlyMotionPlanRecord> recs(kMotionMaxPlanRecords);
                for (uint32_t i = 0u; i < kMotionMaxPlanRecords; ++i) {
                    recs[i].token = 1u + i;
                    recs[i].role = static_cast<uint32_t>(MotionRole::AppButton);
                    recs[i].action = static_cast<uint32_t>(MotionAction::Move);
                    recs[i].from = RoundlyShapeRect{ static_cast<float>(i * 20u), 4.0f, 18.0f, 40.0f, 9.0f, 2.0f, 2u, kShapeFlagElement };
                    recs[i].to = RoundlyShapeRect{ static_cast<float>(i * 20u) + 8.0f, 4.0f, 18.0f, 40.0f, 9.0f, 2.0f, 2u, kShapeFlagElement };
                }
                const bool calmOk = sampler->submit(ph, recs.data(), ph.startQpc, 10000000ull, false, true);
                ph.generation = 2u;
                ph.transitionId = 1002u;
                ph.flags = 0u;
                ph.startQpc += motion_ms_to_qpc(20u);
                const bool legacyOk = sampler->submit(ph, recs.data(), ph.startQpc, 10000000ull, false, true);
                RoundlyLayoutFrame lf{};
                lf.monitorIndex = 1001u;
                lf.widthPx = 1920u;
                lf.heightPx = 48u;
                lf.shapeCount = 1u;
                lf.shapes[0] = recs[0].to;
                std::vector<anim_sync::RectF> boxes{ anim_sync::RectF{ recs[0].to.x + 2.0f, recs[0].to.y + 2.0f, recs[0].to.w - 4.0f, recs[0].to.h - 4.0f } };
                std::vector<RoundlyMotionPlanRecord> oneRec{ recs[0] };
                const bool covOk = tap_motion_plan_covers_protected_boxes(oneRec, 160u, lf, boxes, 1.5f, true);
                ctx->ok = calmOk && legacyOk && covOk;
                return 0u;
            },
            &stackCtx,
            STACK_SIZE_PARAM_IS_A_RESERVATION,
            nullptr);
        CHECK(hThread != nullptr);
        if (hThread != nullptr) {
            CHECK(WaitForSingleObject(hThread, 10000u) == WAIT_OBJECT_0);
            CloseHandle(hThread);
        }
        CHECK(stackCtx.ok);
        static_assert(sizeof(MotionSampler) < 24576u, "MotionSampler must stay compact for Explorer UI stack");

        // P1-2: Calm plan followed by Legacy static plan (flags == 0) must reset calmMode_ cleanly.
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader ph{};
            ph.monitorKey = 1001u;
            ph.epoch = 1u;
            ph.generation = 1u;
            ph.durationMs = kCalmAppearDurationMs;
            ph.count = 1u;
            ph.flags = kMotionPlanFlagCalmSpring;
            ph.transitionId = 5001u;
            ph.startQpc = 1000000u;
            RoundlyMotionPlanRecord recCalm{};
            recCalm.token = 1u;
            recCalm.role = static_cast<uint32_t>(MotionRole::AppButton);
            recCalm.action = static_cast<uint32_t>(MotionAction::Move);
            recCalm.from = RoundlyShapeRect{ 100.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            recCalm.to = RoundlyShapeRect{ 180.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            CHECK(sm.submit(ph, &recCalm, ph.startQpc, 10000000ull, false, true));

            RoundlyMotionPlanHeader phLegacy = ph;
            phLegacy.generation = 2u;
            phLegacy.transitionId = 5002u;
            phLegacy.flags = 0u;
            phLegacy.durationMs = 50u;
            phLegacy.startQpc = ph.startQpc + motion_ms_to_qpc(20u);
            RoundlyMotionPlanRecord recLegacy{};
            recLegacy.token = 7u;
            recLegacy.role = static_cast<uint32_t>(MotionRole::AppButton);
            recLegacy.action = static_cast<uint32_t>(MotionAction::Move);
            recLegacy.from = RoundlyShapeRect{ 500.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            recLegacy.to = recLegacy.from;
            CHECK(sm.submit(phLegacy, &recLegacy, phLegacy.startQpc, 10000000ull, true, true));
            const MotionSample s = sm.sample(phLegacy.startQpc);
            CHECK(s.count == 1u && s.shapes[0].token == 7u && std::fabs(s.shapes[0].shape.x - 500.0f) < 1e-3f);
        }

        // P1-4: New element with Hidden glyph stays in NeutralCommon across frame 2+ (isNew=false) and stagger.
        {
            anim_sync::RevealTracker rt;
            anim_sync::RevealInput in{};
            in.isNew = true;
            in.validContentBox = true;
            in.glyph = anim_sync::GlyphVisibility::Hidden;
            in.nowMs = 1000ull;
            auto d0 = rt.evaluate(in);
            CHECK(d0.mode == anim_sync::BackingMode::NeutralCommon && !d0.hitTestActive && rt.pending(1000ull));
            in.isNew = false; // frame 2 at +8 ms (GeometryStore cleared newInstance)
            in.nowMs = 1008ull;
            auto d1 = rt.evaluate(in);
            CHECK(d1.mode == anim_sync::BackingMode::NeutralCommon && !d1.hitTestActive && rt.pending(1008ull));
            in.glyph = anim_sync::GlyphVisibility::Visible;
            in.nowMs = 1024ull;
            auto d2 = rt.evaluate(in);
            CHECK(d2.mode == anim_sync::BackingMode::Element && d2.glyphReady && !rt.pending(1024ull));

            // Staggered new element (staggerIndex=2 -> 40ms delay) enters NeutralCommon after stagger and times out cleanly.
            anim_sync::RevealTracker rtStag;
            anim_sync::RevealInput sin{};
            sin.isNew = true;
            sin.validContentBox = true;
            sin.glyph = anim_sync::GlyphVisibility::Hidden;
            sin.staggerIndex = 2u;
            sin.nowMs = 2000ull;
            auto sd0 = rtStag.evaluate(sin);
            CHECK(sd0.mode == anim_sync::BackingMode::Hidden && rtStag.pending(2000ull));
            sin.isNew = false;
            sin.nowMs = 2048ull;
            auto sd1 = rtStag.evaluate(sin);
            CHECK(sd1.mode == anim_sync::BackingMode::NeutralCommon && rtStag.pending(2048ull));
            sin.nowMs = 2200ull;
            auto sd2 = rtStag.evaluate(sin);
            CHECK(sd2.mode == anim_sync::BackingMode::Hidden && sd2.timedOut && !rtStag.pending(2200ull));
        }

        // P2: WorkerPointerState snaps to new entry coordinate after Leave instead of flying from exit point.
        {
            const uint64_t hz = 10000000ull;
            const uint64_t t0 = 5000000ull;
            RoundlyShapeRect s0{ 10.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            RoundlyShapeRect s1{ 400.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            RoundlyShapeRect shapes[2]{ s0, s1 };
            WorkerPointerState wp;
            wp.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
            auto mk = [](MotionPointerPhase ph, float x, float y, uint64_t qpc) {
                RoundlyMotionPointerPayload p{};
                p.monitorKey = 1001u; p.epoch = 1u; p.generation = 1u;
                p.phase = static_cast<uint32_t>(ph); p.xPx = x; p.yPx = y; p.qpc = qpc;
                return p;
            };
            wp.apply(mk(MotionPointerPhase::Move, 20.0f, 20.0f, t0), shapes, 2u, t0, hz);
            wp.apply(mk(MotionPointerPhase::Leave, 20.0f, 20.0f, t0 + motion_ms_to_qpc(10u, hz)), shapes, 2u, t0 + motion_ms_to_qpc(10u, hz), hz);
            wp.apply(mk(MotionPointerPhase::Move, 420.0f, 20.0f, t0 + motion_ms_to_qpc(20u, hz)), shapes, 2u, t0 + motion_ms_to_qpc(20u, hz), hz);
            CHECK(std::fabs(wp.x() - 420.0f) < 1e-3f);
        }
    }

    // 12. Live desktop bug regressions:
    //     - Bug 1: off-center / edge-clipped / shrunk Chrome icon hides empty glass circle.
    //     - Bug 2: configRevision / LayoutMode toggle bypasses commit=0 freeze.
    //     - Bug 3: tightened Calm durations + 55 ms live tracking window <= 80 ms.
    {
        // Bug 1 (Screenshot 1 repro: left vertical taskbar, 200% DPI, 96px wide).
        {
            anim_sync::CompositorGlyphProbe restingProbe{};
            restingProbe.hasVisual = true;
            restingProbe.visualIsVisible = true;
            restingProbe.visualOpacity = 1.0f;
            restingProbe.scaleX = 1.0f;
            restingProbe.scaleY = 1.0f;

            // Settled Win11 200% DPI button: outer [0,560 96x88], content [15,569 50x47] (center delta = 8px <= 12px).
            // Wait: 569+23.5=592.5 vs 560+44=604 -> delta Y = 11.5px <= 12px (6 DIP * 2.0).
            anim_sync::SlotGlyphGeometry settled{};
            settled.outerBox = anim_sync::RectF{ 0.0f, 560.0f, 96.0f, 88.0f };
            settled.contentBox = anim_sync::RectF{ 15.0f, 569.0f, 50.0f, 47.0f };
            settled.isVerticalEdge = true;
            settled.dpiScale = 2.0f;
            settled.taskbarCrossMaxPx = 96.0f;
            settled.medianAppMainExtentPx = 88.0f;
            settled.checkMainAxisExtent = true;
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, settled) ==
                  anim_sync::GlyphVisibility::Visible);

            // Sliding off left edge: local Visual.Offset/Opacity still resting, content clipped x < 1.
            anim_sync::SlotGlyphGeometry clipped = settled;
            clipped.contentBox = anim_sync::RectF{ -14.0f, 580.0f, 48.0f, 48.0f };
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, clipped) ==
                  anim_sync::GlyphVisibility::Hidden);

            // Center displaced off-slot (> 6 DIP * 2.0 = 12px) even while still inside taskbar edge.
            anim_sync::SlotGlyphGeometry displaced = settled;
            displaced.contentBox = anim_sync::RectF{ 4.0f, 580.0f, 48.0f, 48.0f }; // cx=28 vs outer cx=48 (20px > 12px)
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, displaced) ==
                  anim_sync::GlyphVisibility::Hidden);

            // Button main-axis extent shrunk below 0.92 * median (80.96 px at 88).
            anim_sync::SlotGlyphGeometry nearCollapse = settled;
            nearCollapse.outerBox = anim_sync::RectF{ 0.0f, 560.0f, 96.0f, 82.0f };
            nearCollapse.contentBox = anim_sync::RectF{ 22.0f, 570.0f, 50.0f, 47.0f };
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, nearCollapse) ==
                  anim_sync::GlyphVisibility::Visible); // 82 >= 0.92 * 88
            nearCollapse.outerBox.h = 80.0f;
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, nearCollapse) ==
                  anim_sync::GlyphVisibility::Hidden); // 80 < 0.92 * 88
            anim_sync::SlotGlyphGeometry shrunk = settled;
            shrunk.outerBox = anim_sync::RectF{ 0.0f, 560.0f, 96.0f, 60.0f };
            shrunk.contentBox = anim_sync::RectF{ 24.0f, 566.0f, 48.0f, 48.0f };
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, shrunk) ==
                  anim_sync::GlyphVisibility::Hidden);

            // Ancestor visual opacity < 0.15f hides glyph.
            anim_sync::SlotGlyphGeometry fadedParent = settled;
            fadedParent.hasParentVisual = true;
            fadedParent.parentVisualOpacity = 0.12f;
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, fadedParent) ==
                  anim_sync::GlyphVisibility::Hidden);

            // Full-slot ancestor visual offset > 6 DIP hides glyph.
            anim_sync::SlotGlyphGeometry shiftedParent = settled;
            shiftedParent.hasParentVisual = true;
            shiftedParent.parentVisualOpacity = 1.0f;
            shiftedParent.checkParentOffset = true;
            shiftedParent.parentOffsetXDip = -10.0f;
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, shiftedParent) ==
                  anim_sync::GlyphVisibility::Hidden);

            // Horizontal taskbar top edge clip (y < 1.0f).
            anim_sync::SlotGlyphGeometry horizClip{};
            horizClip.outerBox = anim_sync::RectF{ 500.0f, 0.0f, 44.0f, 48.0f };
            horizClip.contentBox = anim_sync::RectF{ 510.0f, 0.5f, 24.0f, 24.0f };
            horizClip.isVerticalEdge = false;
            horizClip.dpiScale = 1.0f;
            horizClip.taskbarCrossMaxPx = 48.0f;
            CHECK(anim_sync::evaluate_slot_glyph_visibility(restingProbe, horizClip) ==
                  anim_sync::GlyphVisibility::Hidden);
        }

        // Bug 2 (Screenshot 4 repro): theme/shape toggle never passes invalid geometry.
        {
            auto makePosFrame = [](float y0) {
                RoundlyLayoutFrame frame{};
                frame.protocolVersion = kProtocolVersion;
                frame.monitorIndex = 1001u;
                frame.dpi = 96u;
                frame.widthPx = 96u;
                frame.heightPx = 2000u;
                frame.shapeCount = 2u;
                frame.shapes[0] = RoundlyShapeRect{ 10.0f, y0, 76.0f, 76.0f, 38.0f, 2.0f, 1u, kShapeFlagElement };
                frame.shapes[1] = RoundlyShapeRect{ 10.0f, y0 + 1400.0f, 76.0f, 76.0f, 38.0f, 2.0f, 3u, kShapeFlagElement };
                return frame;
            };
            TapLayoutCommitGate gate;
            const RoundlyLayoutFrame frozenFrame = makePosFrame(500.0f);
            const RoundlyLayoutFrame expandedFrame = makePosFrame(0.0f);
            TapLayoutCommitInput valid{};
            CHECK(gate.observe(frozenFrame, valid).accepted);
            gate.transition_state().update(1u, static_cast<uint32_t>(LayoutMode::IndividualElements));

            // Valid geometry on a style toggle commits immediately (0-frame pass-through).
            const auto styleOk = gate.observe(expandedFrame, valid, &frozenFrame);
            CHECK(styleOk.accepted && styleOk.changed && styleOk.geometryValid);
            CHECK(tap_layout_frames_equal(styleOk.committedFrame, expandedFrame));

            // Invalid geometry on a style toggle applies the new style to last valid geometry.
            RoundlyLayoutFrame invalidFrame = expandedFrame;
            invalidFrame.shapes[0].w = -4.0f;
            TapLayoutCommitInput style{};
            style.forceImmediateCommit = true;
            const auto styleFallback = gate.observe(invalidFrame, style, &expandedFrame);
            CHECK(styleFallback.accepted && styleFallback.appliedToLastValidGeometry && styleFallback.usedFallback);
            CHECK(!styleFallback.geometryValid);
            CHECK(styleFallback.refreshDelayMs == TapLayoutCommitGate::kGeometryRetryDelayMs);
            CHECK(tap_layout_frames_equal(styleFallback.committedFrame, expandedFrame));

            // Coverage/animFirstFrame failure alone never freezes valid geometry.
            TapLayoutCommitInput badCoverage{};
            badCoverage.animFirstFrameOk = false;
            const auto coverageOk = gate.observe(makePosFrame(0.0f), badCoverage, &expandedFrame);
            CHECK(coverageOk.accepted && coverageOk.geometryValid);
            gate.transition_state().update(1u, static_cast<uint32_t>(LayoutMode::IndividualElements));

            CHECK(gate.transition_state().changed_from(
                1u, static_cast<uint32_t>(LayoutMode::Islands)));
            CHECK(gate.transition_state().changed_from(
                2u, static_cast<uint32_t>(LayoutMode::IndividualElements)));
            CHECK(gate.transition_state().changed_from(
                1u, static_cast<uint32_t>(LayoutMode::Islands)));
            CHECK(!gate.transition_state().changed_from(
                1u, static_cast<uint32_t>(LayoutMode::IndividualElements)));
        }

        // Bug 3: tightened Calm Physics durations + 55 ms live tracking duration.
        {
            static_assert(kCalmAppearDurationMs == 110u && kCalmAppearPeriodMs == 110.0f);
            static_assert(kCalmRemoveDurationMs == 90u && kCalmRemovePeriodMs == 90.0f);
            static_assert(kCalmMorphDurationMs == 140u && kCalmMorphPeriodMs == 140.0f);
            constexpr uint64_t hz = 1000ull;
            CHECK(motion_calm_plan_duration_ms(0ull, 1000ull, hz) == 110u);
            CHECK(motion_calm_plan_duration_ms(1000ull, 1050ull, hz) == 55u);
            CHECK(motion_calm_plan_duration_ms(1000ull, 1080ull, hz) == 55u);
            CHECK(motion_calm_plan_duration_ms(1000ull, 1081ull, hz) == 110u);

            TapMotionPlanState ps(1u);
            RoundlyMotionPlanRecord rec{};
            rec.token = 99u;
            rec.role = static_cast<uint32_t>(MotionRole::AppButton);
            rec.action = static_cast<uint32_t>(MotionAction::Move);
            rec.from = RoundlyShapeRect{ 0.0f, 487.0f, 76.0f, 76.0f, 38.0f, 2.0f, 2u, kShapeFlagElement };
            rec.to = RoundlyShapeRect{ 0.0f, 568.0f, 76.0f, 76.0f, 38.0f, 2.0f, 2u, kShapeFlagElement };
            RoundlyMotionPlanHeader ph1{};
            std::vector<RoundlyMotionPlanRecord> out1;
            CHECK(ps.build_plan(1001u, 1u, motion_calm_plan_duration_ms(0ull, 1000ull, hz),
                1000ull, { rec }, ph1, out1, motion_profile_plan_flags(MotionProfile::Fluid)));
            CHECK(ph1.durationMs == 110u);
            CHECK(ps.last_start_qpc_for(1001u) == 1000ull);

            const uint32_t trackDur = motion_calm_plan_duration_ms(ps.last_start_qpc_for(1001u), 1032ull, hz);
            CHECK(trackDur == 55u);
            RoundlyMotionPlanHeader ph2{};
            std::vector<RoundlyMotionPlanRecord> out2;
            CHECK(ps.build_plan(1001u, 2u, trackDur, 1032ull, { rec }, ph2, out2,
                motion_profile_plan_flags(MotionProfile::Fluid)));
            CHECK(ph2.durationMs == 55u);

            // MotionSampler honors the 55 ms tracking duration on Calm Move springs.
            MotionSampler sm;
            CHECK(sm.submit(ph2, out2.data(), 1032ull, hz));
            const MotionSample fastMid = sm.sample(1032ull + 30ull);
            CHECK(fastMid.shapes[0].durationMs == 55u);
            CHECK(fastMid.shapes[0].shape.y > 545.0f); // >> 70% settled in 30 ms vs sluggish 175 ms spring
        }
    }
}


RoundlySurfaceTransferV2Payload make_v2_transfer_payload(
    uint64_t epoch, uint32_t mon, uint64_t gen, uint64_t serial, uint64_t handle,
    uint32_t w, uint32_t h) {
    RoundlySurfaceTransferV2Payload p{};
    p.version = kSurfaceV2PayloadVersion;
    p.sizeBytes = sizeof(RoundlySurfaceTransferV2Payload);
    p.key.workerEpoch = epoch;
    p.key.monitorKey = mon;
    p.key.surfaceGeneration = gen;
    p.flags = kSurfaceTransferV2AllFlags;
    p.transferSerial = serial;
    p.surfaceHandleValue = handle;
    p.targetPid = GetCurrentProcessId();
    p.widthPx = w;
    p.heightPx = h;
    return p;
}

RoundlyPresentedSurfacePayload make_v2_presented_payload(
    uint64_t epoch, uint32_t mon, uint64_t gen, uint64_t presentCount,
    uint32_t w, uint32_t h, uint32_t configRev = 1u) {
    RoundlyPresentedSurfacePayload p{};
    p.version = kSurfaceV2PayloadVersion;
    p.sizeBytes = sizeof(RoundlyPresentedSurfacePayload);
    p.key.workerEpoch = epoch;
    p.key.monitorKey = mon;
    p.key.surfaceGeneration = gen;
    p.flags = kPresentedSurfaceAllFlags;
    p.presentCount = presentCount;
    p.layoutSignature = 0x9E3779B97F4A7C15ull ^
        (gen * 1315423911ull) ^ (static_cast<uint64_t>(w) << 16u) ^ static_cast<uint64_t>(h);
    p.widthPx = w;
    p.heightPx = h;
    p.configRevision = configRev;
    p.backdropSource = static_cast<uint32_t>(PresentedBackdropSource::Wallpaper);
    return p;
}

HANDLE create_dcomp_surface_handle_for_test() {
    HANDLE h = nullptr;
    const HRESULT hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, nullptr, &h);
    return SUCCEEDED(hr) ? h : nullptr;
}

struct OneShotTapPipe {
    HANDLE server = INVALID_HANDLE_VALUE;
    HANDLE client = INVALID_HANDLE_VALUE;
    std::wstring name;

    bool open() {
        static std::atomic<uint64_t> counter{ 0ull };
        name = L"\\\\.\\pipe\\RoundlyTapV2Test_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
            std::to_wstring(GetTickCount64()) + L"_" +
            std::to_wstring(counter.fetch_add(1ull, std::memory_order_relaxed));
        server = CreateNamedPipeW(name.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, 8192, 8192, 0, nullptr);
        if (server == INVALID_HANDLE_VALUE) return false;
        client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, 0, nullptr);
        if (client == INVALID_HANDLE_VALUE) {
            close();
            return false;
        }
        if (!ConnectNamedPipe(server, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
            close();
            return false;
        }
        return true;
    }

    void close() {
        if (server != INVALID_HANDLE_VALUE) {
            CloseHandle(server);
            server = INVALID_HANDLE_VALUE;
        }
        if (client != INVALID_HANDLE_VALUE) {
            CloseHandle(client);
            client = INVALID_HANDLE_VALUE;
        }
    }

    ~OneShotTapPipe() { close(); }
};

bool send_site_ipc_message(
    RoundlyTapSite& site,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    DWORD clientPid) {
    OneShotTapPipe pipe;
    if (!pipe.open()) return false;
    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) return false;
    RoundlyIpcHeader hdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    std::vector<uint8_t> payloadVec(payloadSize);
    if (payloadSize > 0 && payload != nullptr) {
        std::memcpy(payloadVec.data(), payload, payloadSize);
    }
    site.handle_ipc_message(pipe.server, hdr, payloadVec, ioEvent, clientPid);
    const bool ok = ipc_recv_message(pipe.client, outHdr, outPayload);
    CloseHandle(ioEvent);
    return ok;
}

VisualUpdateParams make_v2_tree_update_params(
    float widthDips,
    float heightDips,
    bool useExternalSurface,
    const winrt::Windows::UI::Composition::ICompositionSurface& surface,
    bool externalPending,
    bool animationsEnabled) {
    VisualUpdateParams vp{};
    vp.widthDips = widthDips;
    vp.heightDips = heightDips;
    vp.dpiScale = 1.0f;
    vp.useExternalSurface = useExternalSurface;
    vp.externalSurfacePending = externalPending;
    vp.externalSurface = surface;
    vp.materialKind = MaterialKind::LiquidGlassIos26;
    vp.tintColor = winrt::Windows::UI::Color{ 90, 200, 220, 255 };
    vp.tintOpacity = 0.2f;
    vp.specularIntensity = 0.6f;
    vp.strokeOpacity = 0.08f;
    vp.hasResolvedAppearance = true;
    vp.isDocked = true;
    vp.animationsEnabled = animationsEnabled;
    return vp;
}

void test_v13_surface_v2_tracker() {
    std::printf("--- v1.3 Surface v2 tracker (arrival order, stale, handle reuse, epoch, cancel) ---\n");
    const uint32_t mon = 1001u;

    // Order A: TransferSurfaceV2 -> PresentedSurface, with duplicate/redundant/cancel checks.
    {
        TapSurfaceV2Tracker tracker;
        CHECK(!tracker.has_monitor(mon));
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));
        const auto tr = make_v2_transfer_payload(100ull, mon, 1ull, 1ull, 0x100ull, 1920u, 48u);
        CHECK(is_valid_surface_transfer_v2_payload(tr));
        const auto res = tracker.on_transfer_v2(tr, false);
        CHECK(res.disposition == TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(res.stateChanged && res.epochChanged);
        CHECK(tracker.has_monitor(mon));
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));
        CHECK(tracker.mark_bound(mon, tr.key, tr.transferSerial,
            tr.surfaceHandleValue, tr.widthPx, tr.heightPx));
        // Scenario 7: bound handle without a valid Present stays on T1.
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));
        const auto pr = make_v2_presented_payload(100ull, mon, 1ull, 1ull, 1920u, 48u);
        CHECK(is_valid_presented_surface_payload(pr));
        CHECK(tracker.on_presented(pr) == TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.is_ready_for_display(mon, 1920u, 48u));
        CHECK(tracker.is_ready_for_display(mon, 0u, 0u));
        CHECK(!tracker.is_ready_for_display(mon, 2560u, 48u));
        CHECK(tracker.on_presented(pr) == TapSurfaceV2PresentResult::Duplicate);

        // Exact duplicate transfer serial is idempotent and never closes the candidate handle again.
        const auto dup = tracker.on_transfer_v2(tr, true);
        CHECK(dup.disposition == TapSurfaceV2TransferDisposition::DuplicateSameSerial);
        CHECK(!dup.closeCandidate && !dup.closePreviousPending);

        // Redundant new serial for the same bound key/dims with a live surface closes only the new handle.
        const auto redundant = make_v2_transfer_payload(100ull, mon, 1ull, 2ull, 0x101ull, 1920u, 48u);
        const auto rres = tracker.on_transfer_v2(redundant, true);
        CHECK(rres.disposition == TapSurfaceV2TransferDisposition::RedundantNewHandle);
        CHECK(rres.closeCandidate && !rres.stateChanged);
        CHECK(tracker.is_ready_for_display(mon, 1920u, 48u));

        // Cancel releases the owned bound surface once.
        const auto cancel = tracker.on_cancel(mon, 0x100ull);
        CHECK(cancel.owned && !cancel.closePendingHandle);
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));
        CHECK(tracker.has_monitor(mon));
        CHECK(!tracker.on_cancel(mon, 0x100ull).owned);
    }

    // Order B: PresentedSurface -> TransferSurfaceV2.
    {
        TapSurfaceV2Tracker tracker;
        const auto pr = make_v2_presented_payload(200ull, mon, 1ull, 1ull, 1920u, 48u);
        CHECK(tracker.on_presented(pr) == TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.has_monitor(mon));
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));
        const auto tr = make_v2_transfer_payload(200ull, mon, 1ull, 1ull, 0x200ull, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(tr, false).disposition ==
            TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, tr.key, tr.transferSerial,
            tr.surfaceHandleValue, tr.widthPx, tr.heightPx));
        CHECK(tracker.is_ready_for_display(mon, 1920u, 48u));
    }

    // Scenario 5: resize advances generation 1 -> 2; late PresentedSurface(gen=1) is stale.
    {
        TapSurfaceV2Tracker tracker;
        const auto t1 = make_v2_transfer_payload(300ull, mon, 1ull, 1ull, 0x300ull, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(t1, false).disposition ==
            TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, t1.key, t1.transferSerial,
            t1.surfaceHandleValue, t1.widthPx, t1.heightPx));
        CHECK(tracker.on_presented(make_v2_presented_payload(300ull, mon, 1ull, 1ull, 1920u, 48u)) ==
            TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.is_ready_for_display(mon, 1920u, 48u));

        const auto t2 = make_v2_transfer_payload(300ull, mon, 2ull, 2ull, 0x301ull, 2560u, 48u);
        CHECK(tracker.on_transfer_v2(t2, true).disposition ==
            TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, t2.key, t2.transferSerial,
            t2.surfaceHandleValue, t2.widthPx, t2.heightPx));
        CHECK(!tracker.is_ready_for_display(mon, 2560u, 48u));
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));
        CHECK(tracker.on_presented(make_v2_presented_payload(300ull, mon, 1ull, 2ull, 1920u, 48u)) ==
            TapSurfaceV2PresentResult::RejectedStale);
        CHECK(!tracker.is_ready_for_display(mon, 2560u, 48u));
        CHECK(tracker.on_presented(make_v2_presented_payload(300ull, mon, 2ull, 1ull, 2560u, 48u)) ==
            TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.is_ready_for_display(mon, 2560u, 48u));
        CHECK(tracker.on_presented(make_v2_presented_payload(300ull, mon, 2ull, 2ull, 2560u, 48u)) ==
            TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.on_presented(make_v2_presented_payload(300ull, mon, 2ull, 1ull, 2560u, 48u)) ==
            TapSurfaceV2PresentResult::RejectedStale);
        const auto oldTransfer = make_v2_transfer_payload(300ull, mon, 1ull, 9ull, 0x399ull, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(oldTransfer, true).disposition ==
            TapSurfaceV2TransferDisposition::RejectedStale);
    }

    // Scenario 6: Windows reuses the numeric HANDLE value after CloseHandle.
    {
        TapSurfaceV2Tracker tracker;
        const uint64_t reusedHandle = 0x7FF0ull;
        const auto t1 = make_v2_transfer_payload(400ull, mon, 1ull, 1ull, reusedHandle, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(t1, false).disposition ==
            TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, t1.key, t1.transferSerial,
            t1.surfaceHandleValue, t1.widthPx, t1.heightPx));
        CHECK(tracker.on_presented(make_v2_presented_payload(400ull, mon, 1ull, 1ull, 1920u, 48u)) ==
            TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.is_ready_for_display(mon, 1920u, 48u));

        const auto t2 = make_v2_transfer_payload(400ull, mon, 2ull, 2ull, reusedHandle, 2560u, 48u);
        const auto res2 = tracker.on_transfer_v2(t2, true);
        CHECK(res2.disposition == TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, t2.key, t2.transferSerial,
            t2.surfaceHandleValue, t2.widthPx, t2.heightPx));
        CHECK(tracker.on_presented(make_v2_presented_payload(400ull, mon, 2ull, 1ull, 2560u, 48u)) ==
            TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.is_ready_for_display(mon, 2560u, 48u));

        // Same numeric HANDLE with a new workerEpoch is accepted as a new epoch.
        const auto t3 = make_v2_transfer_payload(401ull, mon, 1ull, 1ull, reusedHandle, 1920u, 48u);
        const auto res3 = tracker.on_transfer_v2(t3, true);
        CHECK(res3.disposition == TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(res3.epochChanged);
        CHECK(tracker.mark_bound(mon, t3.key, t3.transferSerial,
            t3.surfaceHandleValue, t3.widthPx, t3.heightPx));
        CHECK(tracker.on_presented(make_v2_presented_payload(401ull, mon, 1ull, 1ull, 1920u, 48u)) ==
            TapSurfaceV2PresentResult::Accepted);
        CHECK(tracker.is_ready_for_display(mon, 1920u, 48u));

        // Late messages from the retired epoch are rejected.
        CHECK(tracker.on_presented(make_v2_presented_payload(400ull, mon, 2ull, 9ull, 2560u, 48u)) ==
            TapSurfaceV2PresentResult::RejectedStale);
        const auto lateT = make_v2_transfer_payload(400ull, mon, 3ull, 3ull, 0x999ull, 2560u, 48u);
        CHECK(tracker.on_transfer_v2(lateT, true).disposition ==
            TapSurfaceV2TransferDisposition::RejectedStale);
    }

    // Retired workerEpoch ring is bounded.
    {
        TapSurfaceV2Tracker tracker;
        const uint32_t m2 = 1002u;
        for (uint64_t e = 1ull; e <= 20ull; ++e) {
            const auto t = make_v2_transfer_payload(1000ull + e, m2, 1ull, e, 0x1000ull + e, 1920u, 48u);
            CHECK(tracker.on_transfer_v2(t, false).disposition ==
                TapSurfaceV2TransferDisposition::AcceptedPending);
        }
        CHECK(tracker.active_worker_epoch() == 1020ull);
        const volatile size_t retiredCap = TapSurfaceV2Tracker::kRetiredEpochCapacity;
        CHECK(retiredCap == 16u);
        const auto recentRetired = make_v2_transfer_payload(1005ull, m2, 1ull, 98ull, 0x2001ull, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(recentRetired, false).disposition ==
            TapSurfaceV2TransferDisposition::RejectedStale);
        const auto evictedOld = make_v2_transfer_payload(1001ull, m2, 1ull, 99ull, 0x2000ull, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(evictedOld, false).disposition ==
            TapSurfaceV2TransferDisposition::RejectedStale);
    }

    // Cancel of a pending transfer closes only the owned pending handle once.
    {
        TapSurfaceV2Tracker tracker;
        const auto t = make_v2_transfer_payload(500ull, mon, 1ull, 1ull, 0x500ull, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(t, false).disposition ==
            TapSurfaceV2TransferDisposition::AcceptedPending);
        const auto c = tracker.on_cancel(mon, 0x500ull);
        CHECK(c.owned && c.closePendingHandle && c.pendingHandleValue == 0x500ull);
        CHECK(!tracker.on_cancel(mon, 0x500ull).owned);
        CHECK(tracker.has_monitor(mon));
        CHECK(!tracker.is_ready_for_display(mon, 1920u, 48u));
    }

    // mark_bind_failed keeps the consumed transferSerial in acceptedTransfers so a lost-Ack
    // retry of the already-closed handle hits DuplicateSameSerial (never double-closing),
    // while a fresh recovery transfer with transferSerial + 1 is accepted cleanly.
    {
        TapSurfaceV2Tracker tracker;
        const auto t1 = make_v2_transfer_payload(600ull, mon, 1ull, 1ull, 0x600ull, 1920u, 48u);
        CHECK(tracker.on_transfer_v2(t1, false).disposition ==
            TapSurfaceV2TransferDisposition::AcceptedPending);
        tracker.mark_bind_failed(mon, t1.key, t1.transferSerial);
        CHECK(!tracker.pending_transfer(mon));
        const auto retrySameSerial = tracker.on_transfer_v2(t1, false);
        CHECK(retrySameSerial.disposition == TapSurfaceV2TransferDisposition::DuplicateSameSerial);
        CHECK(!retrySameSerial.closeCandidate && !retrySameSerial.closePreviousPending);
        CHECK(!tracker.pending_transfer(mon));

        // Cancel after bind failure still confirms single ownership release (owned=true once)
        // so Daemon never runs DUPLICATE_CLOSE_SOURCE on a handle TAP already closed.
        const auto cancelAfterFail = tracker.on_cancel(mon, 0x600ull);
        CHECK(cancelAfterFail.owned && !cancelAfterFail.closePendingHandle &&
              !cancelAfterFail.unbindActiveSurface);
        CHECK(!tracker.on_cancel(mon, 0x600ull).owned);

        const auto t2 = make_v2_transfer_payload(600ull, mon, 1ull, 2ull, 0x601ull, 1920u, 48u);
        const auto retryNewSerial = tracker.on_transfer_v2(t2, false);
        CHECK(retryNewSerial.disposition == TapSurfaceV2TransferDisposition::AcceptedPending);
        CHECK(tracker.mark_bound(mon, t2.key, t2.transferSerial,
            t2.surfaceHandleValue, t2.widthPx, t2.heightPx));
    }
}

void test_v13_surface_v2_ttl_recovery() {
    std::printf("--- v1.3 TTL self-healing (MotionChannel, StaticSurfacePlanGate, SourceSwitch) ---\n");
    {
        TapMotionChannel ch;
        CHECK(ch.can_retry(1000u));
        CHECK(ch.begin_negotiation(1000u));
        const RoundlyMotionCapsPayload bad{};
        for (uint32_t i = 0u; i < TapMotionChannel::kMaxNegotiationAttempts; ++i) {
            if (i > 0u) CHECK(ch.begin_negotiation(1100u + i * 10u));
            ch.on_caps_response(false, false, bad, 1200u + i * 10u);
        }
        CHECK(ch.attempts() == TapMotionChannel::kMaxNegotiationAttempts);
        CHECK(ch.failed());
        const uint64_t lastFailure =
            1200u + (TapMotionChannel::kMaxNegotiationAttempts - 1u) * 10u;
        CHECK(!ch.can_retry(lastFailure + TapMotionChannel::kFailureCooldownMs - 1u));
        CHECK(!ch.begin_negotiation(lastFailure + TapMotionChannel::kFailureCooldownMs - 1u));
        CHECK(ch.can_retry(lastFailure + TapMotionChannel::kFailureCooldownMs));
        CHECK(ch.attempts() == 0u && !ch.failed());
        CHECK(ch.begin_negotiation(lastFailure + TapMotionChannel::kFailureCooldownMs));
        const RoundlyMotionCapsPayload good{ kMotionCapsVersion, kMotionCapsFlagPlan };
        ch.on_caps_response(true, true, good, lastFailure + 3000u);
        CHECK(ch.enabled() && ch.can_send_plan());
    }
    {
        TapMotionChannel ch;
        CHECK(ch.begin_negotiation(100u));
        const RoundlyMotionCapsPayload good{ kMotionCapsVersion, kMotionCapsKnownFlags };
        ch.on_caps_response(true, true, good, 110u);
        CHECK(ch.enabled());
        for (uint32_t i = 0u; i < TapMotionChannel::kMaxNegotiationAttempts; ++i) {
            ch.on_send_failure(500u + i * 5u);
        }
        CHECK(ch.attempts() == TapMotionChannel::kMaxNegotiationAttempts);
        const uint64_t lastFailure =
            500u + (TapMotionChannel::kMaxNegotiationAttempts - 1u) * 5u;
        CHECK(!ch.begin_negotiation(lastFailure + TapMotionChannel::kFailureCooldownMs - 1u));
        CHECK(ch.begin_negotiation(lastFailure + TapMotionChannel::kFailureCooldownMs));
    }
    {
        TapStaticSurfacePlanGate gate;
        const uint32_t mon = 1002u;
        for (uint32_t i = 0u; i < kTapStaticSurfacePlanRetryMaxAttempts; ++i) {
            CHECK(gate.should_attempt(mon, 90u,
                1000u + i * kTapStaticSurfacePlanRetryDelayMs, false));
        }
        const volatile uint64_t exhaustedAt =
            1000u + (kTapStaticSurfacePlanRetryMaxAttempts - 1u) * kTapStaticSurfacePlanRetryDelayMs;
        CHECK(exhaustedAt == 4500u);
        CHECK(!gate.should_attempt(mon, 90u, exhaustedAt + 100u, false));
        CHECK(!gate.should_attempt(mon, 90u,
            exhaustedAt + TapStaticSurfacePlanGate::kLockoutTtlMs - 1u, false));
        CHECK(gate.should_attempt(mon, 90u,
            exhaustedAt + TapStaticSurfacePlanGate::kLockoutTtlMs, false));
        CHECK(!gate.should_attempt(mon, 90u,
            exhaustedAt + TapStaticSurfacePlanGate::kLockoutTtlMs + 100u, false));

        TapStaticSurfacePlanGate gateNewSurface;
        for (uint32_t i = 0u; i < kTapStaticSurfacePlanRetryMaxAttempts; ++i) {
            CHECK(gateNewSurface.should_attempt(mon, 91u,
                1000u + i * kTapStaticSurfacePlanRetryDelayMs, false));
        }
        CHECK(!gateNewSurface.should_attempt(mon, 91u, 10000u, false));
        gateNewSurface.note_new_surface(mon);
        CHECK(gateNewSurface.should_attempt(mon, 91u, 10000u, false));
    }
    {
        TapSourceSwitchState sw;
        CHECK(sw.begin_external(1001u, 7u, 3u, 100u, 1000u, 5u));
        CHECK(sw.active());
        CHECK(sw.fail(100u, 4500u, 9000u));
        CHECK(sw.source.phase == SourceSwitchPhase::Failed);
        CHECK(sw.failedAtMs == 4500u && sw.failedAtQpc == 9000u);
        CHECK(!sw.expire_failed_if_due(4500u + TapSourceSwitchState::kFailedTtlMs - 1u, 0u));
        CHECK(sw.source.phase == SourceSwitchPhase::Failed);
        CHECK(sw.expire_failed_if_due(4500u + TapSourceSwitchState::kFailedTtlMs, 0u));
        CHECK(sw.source.phase == SourceSwitchPhase::Idle);
        CHECK(sw.target == T1SourceKind::InProcess);
        CHECK(!sw.expire_failed_if_due(1000000u, 0u));

        TapSourceSwitchState swQpc;
        CHECK(swQpc.begin_external(1001u, 7u, 3u, 101u, 1000u, 5u));
        CHECK(swQpc.fail(101u, 0u, 9000u));
        const uint64_t hz = 1000u;
        const uint64_t ttlTicks = motion_ms_to_qpc(TapSourceSwitchState::kFailedTtlMs, hz);
        CHECK(!swQpc.expire_failed_if_due(0u, 9000u + ttlTicks - 1u, hz));
        CHECK(swQpc.expire_failed_if_due(0u, 9000u + ttlTicks, hz));
        CHECK(swQpc.source.phase == SourceSwitchPhase::Idle);
    }
}

void test_v13_surface_v2_site_delivery() {
    std::printf("--- v1.3 Surface v2 TAP delivery (invariant, scenarios 5/6/7, cancel) ---\n");
    winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
    if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
        DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
        HRESULT hrDqc = CreateDispatcherQueueController(
            dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
        CHECK(SUCCEEDED(hrDqc) && dqc != nullptr);
    }
    winrt::Windows::UI::Composition::Compositor compositor;
    const uint32_t mon = 1001u;
    const uint32_t mon2 = compute_monitor_rect_key(RECT{ 0, 0, 2560, 1440 });

    // Core invariant (TAP side): MotionCaps=0, MotionPlan=0, both arrival orders,
    // with Animations Off and On, plus recovery from an armed/failed motion switch.
    for (int variant = 0; variant < 4; ++variant) {
        const int order = variant % 2;
        const bool animationsEnabled = (variant >= 2);
        auto site = std::make_unique<RoundlyTapSite>();
        site->m_daemonPid = GetCurrentProcessId();
        CHECK(!site->m_motionChannel.enabled());
        CHECK(!site->m_motionChannel.can_send_plan());
        HANDLE hSurf = create_dcomp_surface_handle_for_test();
        CHECK(hSurf != nullptr);
        if (!hSurf) continue;
        const uint64_t epoch = 700ull + static_cast<uint64_t>(variant);
        const auto transfer = make_v2_transfer_payload(epoch, mon, 1ull, 1ull,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hSurf)), 1920u, 48u);
        const auto presented = make_v2_presented_payload(epoch, mon, 1ull, 1ull, 1920u, 48u);
        RoundlyIpcHeader respH{};
        std::vector<uint8_t> respP;
        RoundlyTapSite::PersistentTreeSlot slot;
        CHECK(slot.tree.ensure_initialized(compositor));
        slot.monitorKey = mon;

        if (order == 0) {
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                &transfer, sizeof(transfer), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            site->bind_pending_external_surfaces(compositor);
            CHECK(site->get_bound_surface_for_monitor(mon, true) != nullptr);
            bool tracked = false;
            CHECK(!site->query_surface_v2_readiness_ui(mon, 1920u, 48u, &tracked));
            CHECK(tracked);
            auto surf = site->get_bound_surface_for_monitor(mon, true);
            uint64_t now = tap_qpc_now();
            site->sync_persistent_tree_source_ui(slot, mon, true, surf, now, false);
            VisualUpdateParams vpWait = make_v2_tree_update_params(1920.0f, 48.0f,
                false, surf, true, animationsEnabled);
            slot.tree.update(vpWait, now);
            CHECK(slot.tree.active_source() == T1SourceKind::InProcess);
            CHECK(!slot.tree.external_visible());

            // Arm an old motion source switch that is still Preparing.
            const uint64_t oldTid = next_anim_transition_id();
            CHECK(slot.tree.begin_source_switch(mon, 1u, 1u, oldTid, tap_qpc_now(),
                T1SourceKind::External));
            CHECK(slot.tree.source_switch_active());

            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
                &presented, sizeof(presented), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            bool tracked2 = false;
            const bool useExt = site->query_surface_v2_readiness_ui(mon, 1920u, 48u, &tracked2);
            CHECK(useExt && tracked2);
            now = tap_qpc_now();
            site->sync_persistent_tree_source_ui(slot, mon, true, surf, now, useExt);
            VisualUpdateParams vpExt = make_v2_tree_update_params(1920.0f, 48.0f,
                useExt, surf, !useExt, animationsEnabled);
            slot.tree.update(vpExt, now);
            CHECK(slot.tree.active_source() == T1SourceKind::External);
            CHECK(slot.tree.external_visible());
        } else {
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
                &presented, sizeof(presented), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            bool tracked = false;
            CHECK(!site->query_surface_v2_readiness_ui(mon, 1920u, 48u, &tracked));
            CHECK(tracked);
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                &transfer, sizeof(transfer), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            site->bind_pending_external_surfaces(compositor);
            CHECK(site->get_bound_surface_for_monitor(mon, true) != nullptr);
            bool tracked2 = false;
            const bool useExt = site->query_surface_v2_readiness_ui(mon, 1920u, 48u, &tracked2);
            CHECK(useExt && tracked2);
            auto surf = site->get_bound_surface_for_monitor(mon, true);
            // A previously failed motion switch tombstone must not block Surface v2.
            const uint64_t oldTid = next_anim_transition_id();
            CHECK(slot.tree.begin_source_switch(mon, 1u, 1u, oldTid, tap_qpc_now(),
                T1SourceKind::External));
            CHECK(slot.tree.notify_source_failed(oldTid));
            CHECK(slot.tree.source_switch_phase() == SourceSwitchPhase::Failed);
            const uint64_t now = tap_qpc_now();
            site->sync_persistent_tree_source_ui(slot, mon, true, surf, now, true);
            VisualUpdateParams vpExt = make_v2_tree_update_params(1920.0f, 48.0f,
                true, surf, false, animationsEnabled);
            slot.tree.update(vpExt, now);
            CHECK(slot.tree.active_source() == T1SourceKind::External);
            CHECK(slot.tree.external_visible());
        }
        site->close_external_surface_handle();
    }

    // Scenarios 5/6/7 plus v2 cancel through the real RoundlyTapSite IPC handler.
    {
        auto site = std::make_unique<RoundlyTapSite>();
        site->m_daemonPid = GetCurrentProcessId();
        RoundlyIpcHeader respH{};
        std::vector<uint8_t> respP;
        RoundlyTapSite::PersistentTreeSlot slot;
        CHECK(slot.tree.ensure_initialized(compositor));
        slot.monitorKey = mon2;
        bool tracked = false;

        HANDLE h1 = create_dcomp_surface_handle_for_test();
        CHECK(h1 != nullptr);
        if (h1) {
            const uint64_t h1Value = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(h1));
            const auto t1 = make_v2_transfer_payload(900ull, mon2, 1ull, 1ull, h1Value, 1920u, 48u);
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                &t1, sizeof(t1), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                &t1, sizeof(t1), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            DWORD hFlags = 0;
            CHECK(GetHandleInformation(reinterpret_cast<HANDLE>(h1Value), &hFlags) != FALSE);

            site->bind_pending_external_surfaces(compositor);
            CHECK(site->get_bound_surface_for_monitor(mon2, true) != nullptr);
            CHECK(GetHandleInformation(reinterpret_cast<HANDLE>(h1Value), &hFlags) == FALSE);
            CHECK(!site->query_surface_v2_readiness_ui(mon2, 1920u, 48u, &tracked));
            CHECK(tracked);

            auto surf1 = site->get_bound_surface_for_monitor(mon2, true);
            uint64_t now = tap_qpc_now();
            site->sync_persistent_tree_source_ui(slot, mon2, true, surf1, now, false);
            VisualUpdateParams vpWait = make_v2_tree_update_params(1920.0f, 48.0f,
                false, surf1, true, false);
            slot.tree.update(vpWait, now);
            CHECK(!slot.tree.external_visible());

            const auto p1 = make_v2_presented_payload(900ull, mon2, 1ull, 1ull, 1920u, 48u);
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
                &p1, sizeof(p1), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(site->query_surface_v2_readiness_ui(mon2, 1920u, 48u, &tracked));
            now = tap_qpc_now();
            site->sync_persistent_tree_source_ui(slot, mon2, true, surf1, now, true);
            VisualUpdateParams vpExt = make_v2_tree_update_params(1920.0f, 48.0f,
                true, surf1, false, false);
            slot.tree.update(vpExt, now);
            CHECK(slot.tree.external_visible());

            // Redundant new serial for the same bound key closes only the newly duplicated handle.
            HANDLE hRed = create_dcomp_surface_handle_for_test();
            CHECK(hRed != nullptr);
            if (hRed) {
                const uint64_t hRedValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hRed));
                const auto tRed = make_v2_transfer_payload(900ull, mon2, 1ull, 2ull,
                    hRedValue, 1920u, 48u);
                CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                    &tRed, sizeof(tRed), respH, respP, GetCurrentProcessId()));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                DWORD redFlags = 0;
                CHECK(GetHandleInformation(reinterpret_cast<HANDLE>(hRedValue), &redFlags) == FALSE);
                CHECK(site->query_surface_v2_readiness_ui(mon2, 1920u, 48u, &tracked));
            }

            // Scenario 5: resize gen 1 -> 2; late PresentedSurface(gen=1) is rejected.
            HANDLE h2 = create_dcomp_surface_handle_for_test();
            CHECK(h2 != nullptr);
            if (h2) {
                const uint64_t h2Value = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(h2));
                const auto t2 = make_v2_transfer_payload(900ull, mon2, 2ull, 3ull,
                    h2Value, 2560u, 48u);
                CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                    &t2, sizeof(t2), respH, respP, GetCurrentProcessId()));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                site->bind_pending_external_surfaces(compositor);
                CHECK(site->get_bound_surface_for_monitor(mon2, true) != nullptr);
                CHECK(!site->query_surface_v2_readiness_ui(mon2, 2560u, 48u, &tracked));
                CHECK(!site->query_surface_v2_readiness_ui(mon2, 1920u, 48u, &tracked));

                auto surf2 = site->get_bound_surface_for_monitor(mon2, true);
                now = tap_qpc_now();
                site->sync_persistent_tree_source_ui(slot, mon2, true, surf2, now, false);
                VisualUpdateParams vpT1 = make_v2_tree_update_params(2560.0f, 48.0f,
                    false, surf2, true, false);
                slot.tree.update(vpT1, now);
                CHECK(!slot.tree.external_visible());
                CHECK(slot.tree.active_source() == T1SourceKind::InProcess);

                const auto lateP1 = make_v2_presented_payload(900ull, mon2, 1ull, 2ull, 1920u, 48u);
                CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
                    &lateP1, sizeof(lateP1), respH, respP, GetCurrentProcessId()));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
                CHECK(!site->query_surface_v2_readiness_ui(mon2, 2560u, 48u, &tracked));

                const auto p2 = make_v2_presented_payload(900ull, mon2, 2ull, 1ull, 2560u, 48u);
                CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
                    &p2, sizeof(p2), respH, respP, GetCurrentProcessId()));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                CHECK(site->query_surface_v2_readiness_ui(mon2, 2560u, 48u, &tracked));
                now = tap_qpc_now();
                site->sync_persistent_tree_source_ui(slot, mon2, true, surf2, now, true);
                VisualUpdateParams vpExt2 = make_v2_tree_update_params(2560.0f, 48.0f,
                    true, surf2, false, false);
                slot.tree.update(vpExt2, now);
                CHECK(slot.tree.external_visible());

                RoundlySurfaceTransferPayload cancel{};
                cancel.surfaceHandleValue = h2Value;
                cancel.monitorIndex = mon2;
                cancel.widthPx = 2560u;
                cancel.heightPx = 48u;
                cancel.reserved = GetCurrentProcessId();
                CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceCancel,
                    &cancel, sizeof(cancel), respH, respP, GetCurrentProcessId()));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                CHECK(!site->query_surface_v2_readiness_ui(mon2, 2560u, 48u, &tracked));
                CHECK(tracked);
                CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceCancel,
                    &cancel, sizeof(cancel), respH, respP, GetCurrentProcessId()));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

                now = tap_qpc_now();
                winrt::Windows::UI::Composition::ICompositionSurface nullSurface{ nullptr };
                site->sync_persistent_tree_source_ui(slot, mon2, true, nullSurface, now, false);
                VisualUpdateParams vpAfterCancel = make_v2_tree_update_params(2560.0f, 48.0f,
                    false, nullSurface, false, false);
                slot.tree.update(vpAfterCancel, now);
                CHECK(!slot.tree.external_visible());
                CHECK(slot.tree.active_source() == T1SourceKind::InProcess);
            }
        }
        site->close_external_surface_handle();
    }

    // Real IPC handler: reused numeric HANDLE value with a new key/serial is never dropped as duplicate.
    {
        auto site = std::make_unique<RoundlyTapSite>();
        site->m_daemonPid = GetCurrentProcessId();
        const uint64_t reusedHandleValue = 0x000000000000A5A5ull;
        const auto t1 = make_v2_transfer_payload(950ull, mon2, 1ull, 1ull,
            reusedHandleValue, 1920u, 48u);
        {
            std::lock_guard<std::mutex> lock(site->m_surfaceMutex);
            const auto r1 = site->m_surfaceV2Tracker.on_transfer_v2(t1, false);
            CHECK(r1.disposition == TapSurfaceV2TransferDisposition::AcceptedPending);
            CHECK(site->m_surfaceV2Tracker.mark_bound(mon2, t1.key, t1.transferSerial,
                t1.surfaceHandleValue, t1.widthPx, t1.heightPx));
        }
        for (uint32_t i = 0u; i < kTapStaticSurfacePlanRetryMaxAttempts; ++i) {
            CHECK(site->m_staticSurfacePlanGate.should_attempt(mon2, 12345ull,
                1000u + i * kTapStaticSurfacePlanRetryDelayMs, false));
        }
        CHECK(!site->m_staticSurfacePlanGate.should_attempt(mon2, 12345ull, 10000u, false));

        const auto t2 = make_v2_transfer_payload(950ull, mon2, 2ull, 2ull,
            reusedHandleValue, 2560u, 48u);
        RoundlyIpcHeader respH{};
        std::vector<uint8_t> respP;
        CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
            &t2, sizeof(t2), respH, respP, GetCurrentProcessId()));
        CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
        {
            std::lock_guard<std::mutex> lock(site->m_surfaceMutex);
            SurfaceKey pendingKey{};
            uint64_t pendingSerial = 0ull;
            uint64_t pendingHandle = 0ull;
            CHECK(site->m_surfaceV2Tracker.pending_transfer(
                mon2, &pendingKey, &pendingSerial, &pendingHandle));
            CHECK(pendingSerial == 2ull && pendingHandle == reusedHandleValue);
            CHECK(pendingKey.surfaceGeneration == 2ull);
        }
        // Accepted v2 transfer resets the static-plan gate immediately (no lockout across surfaces).
        CHECK(site->m_staticSurfacePlanGate.should_attempt(mon2, 12345ull, 10000u, false));

        // Unauthorized daemon PID and malformed payloads are rejected.
        RoundlyIpcHeader errH{};
        std::vector<uint8_t> errP;
        CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
            &t2, sizeof(t2), errH, errP, GetCurrentProcessId() + 1u));
        CHECK(errH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
        auto badTransfer = t2;
        badTransfer.version = 1u;
        CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
            &badTransfer, sizeof(badTransfer), errH, errP, GetCurrentProcessId()));
        CHECK(errH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
        auto badPresented = make_v2_presented_payload(950ull, mon2, 2ull, 1ull, 2560u, 48u);
        badPresented.flags = kPresentedSurfaceFlagValid;
        CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
            &badPresented, sizeof(badPresented), errH, errP, GetCurrentProcessId()));
        CHECK(errH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));
        CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
            &badPresented, sizeof(badPresented), errH, errP, GetCurrentProcessId() + 1u));
        CHECK(errH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error));

        {
            std::lock_guard<std::mutex> lock(site->m_surfaceMutex);
            // Remove the synthetic handle value so teardown never closes a reused numeric value.
            site->m_pendingSurfacesByMonitor.erase(mon2);
            site->m_pendingSurfaceBindingSerialByMonitor.erase(mon2);
            site->m_surfaceV2Tracker.reset();
        }
    }

    // Scenario 2: MotionCaps dropped / refused 5 times in a row -> Surface v2 still activates T2 (useExt=1).
    // Plus Scenario 6 (v1 fallback): closed bound v1 HANDLE does not cause false-duplicate drop on next transfer.
    {
        auto site = std::make_unique<RoundlyTapSite>();
        site->m_daemonPid = GetCurrentProcessId();
        const RoundlyMotionCapsPayload emptyCaps{};
        for (uint32_t i = 0u; i < 5u; ++i) {
            (void)site->m_motionChannel.begin_negotiation(1000u + i * 20u);
            site->m_motionChannel.on_caps_response(false, false, emptyCaps, 1010u + i * 20u);
        }
        CHECK(site->m_motionChannel.failed());
        CHECK(!site->m_motionChannel.enabled());
        CHECK(!site->m_motionChannel.can_send_plan());
        CHECK(!site->m_motionChannel.can_send_surface());

        HANDLE hV2 = create_dcomp_surface_handle_for_test();
        CHECK(hV2 != nullptr);
        if (hV2) {
            RoundlyIpcHeader respH{};
            std::vector<uint8_t> respP;
            const auto tr = make_v2_transfer_payload(980ull, mon2, 1ull, 1ull,
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hV2)), 2560u, 48u);
            const auto pr = make_v2_presented_payload(980ull, mon2, 1ull, 1ull, 2560u, 48u);
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                &tr, sizeof(tr), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::PresentedSurface,
                &pr, sizeof(pr), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

            site->bind_pending_external_surfaces(compositor);
            auto surf = site->get_bound_surface_for_monitor(mon2, true);
            CHECK(surf != nullptr);
            bool tracked = false;
            const bool useExt = site->query_surface_v2_readiness_ui(mon2, 2560u, 48u, &tracked);
            CHECK(tracked && useExt);

            RoundlyTapSite::PersistentTreeSlot slot;
            CHECK(slot.tree.ensure_initialized(compositor));
            slot.monitorKey = mon2;
            const uint64_t now = tap_qpc_now();
            site->sync_persistent_tree_source_ui(slot, mon2, true, surf, now, useExt);
            VisualUpdateParams vpExt = make_v2_tree_update_params(2560.0f, 48.0f,
                useExt, surf, false, false);
            slot.tree.update(vpExt, now);
            CHECK(slot.tree.active_source() == T1SourceKind::External);
            CHECK(slot.tree.external_visible());
        }
        site->close_external_surface_handle();

        // v1 TransferSurfaceHandle: after bind_pending_external_surfaces closes the Win32 HANDLE,
        // a newly created surface (even if Windows reuses the numeric HANDLE slot) is accepted as a new binding.
        HANDLE hv1a = create_dcomp_surface_handle_for_test();
        CHECK(hv1a != nullptr);
        if (hv1a) {
            RoundlyIpcHeader respH{};
            std::vector<uint8_t> respP;
            RoundlySurfaceTransferPayload v1a{};
            v1a.surfaceHandleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hv1a));
            v1a.widthPx = 1920u;
            v1a.heightPx = 48u;
            v1a.monitorIndex = mon;
            v1a.reserved = GetCurrentProcessId();
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceHandle,
                &v1a, sizeof(v1a), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            site->bind_pending_external_surfaces(compositor);
            uint64_t serialA = 0u;
            {
                std::lock_guard<std::mutex> mlock(site->m_motionMutex);
                serialA = site->m_surfaceBindingByMonitor[mon].serial();
            }
            CHECK(serialA == 1u);

            HANDLE hv1b = create_dcomp_surface_handle_for_test();
            CHECK(hv1b != nullptr);
            if (hv1b) {
                RoundlySurfaceTransferPayload v1b = v1a;
                v1b.surfaceHandleValue = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hv1b));
                CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceHandle,
                    &v1b, sizeof(v1b), respH, respP, GetCurrentProcessId()));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
                site->bind_pending_external_surfaces(compositor);
                uint64_t serialB = 0u;
                {
                    std::lock_guard<std::mutex> mlock(site->m_motionMutex);
                    serialB = site->m_surfaceBindingByMonitor[mon].serial();
                }
                CHECK(serialB == 2u);
            }
        }
        site->close_external_surface_handle();
    }
}

void test_ga1_tap_safety_p0_fixes() {
    std::printf("--- test_ga1_tap_safety_p0_fixes ---\n");

    // 1. P0-A1: Closing down to 1 single AppButton at 200% DPI vertical taskbar
    //    must keep the app structurally visible and covered by shape + HRGN.
    {
        // Regression guard: sole remaining AppButton (88 px) is smaller than StartButton (96 px; 88 < 0.92 * 96).
        // Peer median helper must return 0.0f for < 2 apps instead of falling back to StartButton.
        CHECK(anim_sync::compute_peer_app_median_extent({}) == 0.0f);
        CHECK(anim_sync::compute_peer_app_median_extent({ 88.0f }) == 0.0f);
        CHECK(std::fabs(anim_sync::compute_peer_app_median_extent({ 88.0f, 88.0f }) - 88.0f) < 0.01f);

        // Structural visibility vs decorative glyph visibility:
        // In structural modes (Islands / ChromebookPill / Docked), a live arranged AppButton
        // with a valid outer box is NEVER dropped even if decorative glyph probe reports Hidden/Unknown.
        CHECK(anim_sync::element_visible_for_layout(
            true, true, true, true, false, anim_sync::GlyphVisibility::Hidden));
        CHECK(anim_sync::element_visible_for_layout(
            true, true, false, true, false, anim_sync::GlyphVisibility::Unknown));
        // In Circles mode (decorative orb), AppButton still requires confirmed Visible glyph.
        CHECK(!anim_sync::element_visible_for_layout(
            true, true, true, true, true, anim_sync::GlyphVisibility::Hidden));
        CHECK(!anim_sync::element_visible_for_layout(
            true, true, true, true, true, anim_sync::GlyphVisibility::Unknown));
        CHECK(anim_sync::element_visible_for_layout(
            true, true, true, true, true, anim_sync::GlyphVisibility::Visible));

        // End-to-end vertical 200% DPI taskbar (Left, 96x2160) with Start (96px),
        // sole remaining AppButton (88px), and Tray at bottom.
        LayoutCalcInput v200{};
        v200.monitorIndex = 1001u;
        v200.edge = TaskbarEdge::Left;
        v200.dpi = 192u;
        v200.widthPx = 96u;
        v200.heightPx = 2160u;
        v200.layout = make_default_layout(LayoutMode::Islands);
        v200.layout.clickThroughBetweenIslands = 1u;
        v200.layout.clickThroughBetweenIcons = 0u;
        v200.layout.fittsEdgeExtend = 1u;
        v200.elements = {
            { TaskbarElementKind::StartButton, 4.0f,   24.0f, 88.0f,  96.0f, true, false, false, Box{ 4.0f,   24.0f, 88.0f,  96.0f }, Box{ 24.0f,   48.0f, 48.0f, 48.0f } },
            { TaskbarElementKind::AppButton,   4.0f,  260.0f, 88.0f,  88.0f, true, false, true,  Box{ 4.0f,  260.0f, 88.0f,  88.0f }, Box{ 24.0f,  280.0f, 48.0f, 48.0f } },
            { TaskbarElementKind::TrayArea,    4.0f, 1880.0f, 88.0f, 240.0f, true, false, false, Box{ 4.0f, 1880.0f, 88.0f, 240.0f }, Box{ 20.0f, 1900.0f, 56.0f, 200.0f } },
        };
        // Apply the exact structural filter TAP uses for Islands mode (circlesMode = false).
        for (auto& el : v200.elements) {
            const auto gv = (el.kind == TaskbarElementKind::AppButton)
                ? anim_sync::GlyphVisibility::Hidden
                : anim_sync::GlyphVisibility::Visible;
            el.visible = anim_sync::element_visible_for_layout(
                el.visible, el.w > 0.5f && el.h > 0.5f, el.content.valid(),
                el.kind == TaskbarElementKind::AppButton, false, gv);
        }
        const RoundlyLayoutFrame vFrame = RgnCalculator::compute_layout_frame(v200);
        CHECK(vFrame.shapeCount == 3u); // Start + sole App + Tray (never collapsed to n=2)
        const RgnResult vRgn = RgnCalculator::compute_window_rgn(v200, vFrame);
        CHECK(vRgn.useCustomRgn && vRgn.hrgn != nullptr);
        CHECK(RgnCalculator::hit_test(vRgn, 48, 72, v200.widthPx, v200.heightPx));   // Start
        CHECK(RgnCalculator::hit_test(vRgn, 48, 304, v200.widthPx, v200.heightPx));  // Sole AppButton!
        CHECK(RgnCalculator::hit_test(vRgn, 48, 2000, v200.widthPx, v200.heightPx)); // Tray
        CHECK(!RgnCalculator::hit_test(vRgn, 48, 1000, v200.widthPx, v200.heightPx)); // Empty desktop gap stays click-through
    }

    // 2. P0-A2: Fail-open coverage invariant rgn_ensure_covers_required_elements
    //    recovers an uncovered AppButton so SetWindowRgn never clips live apps.
    {
        LayoutCalcInput in = make_edge_input(TaskbarEdge::Bottom, LayoutMode::Islands);
        // Simulate a corrupted candidate frame that only kept Start (shape 0) and Tray (shape 2), dropping Apps!
        RoundlyLayoutFrame full = RgnCalculator::compute_layout_frame(in);
        CHECK(full.shapeCount == 3u);
        RoundlyLayoutFrame defective = full;
        defective.shapes[1] = full.shapes[2];
        defective.shapeCount = 2u;

        // Before recovery, AppButton at x=794 is NOT hit-tested.
        const RgnResult brokenRgn = RgnCalculator::compute_window_rgn(in, defective);
        CHECK(!RgnCalculator::hit_test(brokenRgn, 794, 24, in.widthPx, in.heightPx));

        // Fail-open recovery restores coverage for all uncovered AppButtons.
        CHECK(RgnCalculator::rgn_ensure_covers_required_elements(in, defective));
        CHECK(defective.shapeCount >= 3u);
        // Calling a second time is an idempotent no-op.
        CHECK(!RgnCalculator::rgn_ensure_covers_required_elements(in, defective));

        const RgnResult recoveredRgn = RgnCalculator::compute_window_rgn(in, defective);
        CHECK(recoveredRgn.useCustomRgn && recoveredRgn.hrgn != nullptr);
        CHECK(RgnCalculator::hit_test(recoveredRgn, 44, 24, in.widthPx, in.heightPx));   // Start
        CHECK(RgnCalculator::hit_test(recoveredRgn, 742, 24, in.widthPx, in.heightPx));  // App 0
        CHECK(RgnCalculator::hit_test(recoveredRgn, 794, 24, in.widthPx, in.heightPx));  // App 1
        CHECK(RgnCalculator::hit_test(recoveredRgn, 846, 24, in.widthPx, in.heightPx));  // App 2
        CHECK(RgnCalculator::hit_test(recoveredRgn, 1700, 24, in.widthPx, in.heightPx)); // Tray
        CHECK(!RgnCalculator::hit_test(recoveredRgn, 400, 24, in.widthPx, in.heightPx)); // Gap stays click-through

        // At kMaxShapes cap, recovery expands an existing shape instead of exceeding kMaxShapes.
        RoundlyLayoutFrame capped = full;
        capped.shapeCount = kMaxShapes;
        for (uint32_t i = 0; i < kMaxShapes; ++i) {
            capped.shapes[i] = RoundlyShapeRect{ 20.0f + static_cast<float>(i) * 4.0f, 6.0f, 3.0f, 36.0f, 1.0f, 2.0f, 1u, kShapeFlagIsland };
        }
        CHECK(RgnCalculator::rgn_ensure_covers_required_elements(in, capped));
        CHECK(capped.shapeCount == kMaxShapes);
        CHECK(!RgnCalculator::rgn_ensure_covers_required_elements(in, capped));
    }

    // 3. P0-D1: XamlPropertyRollbackBackend::values_equal compares boxed WinRT value types
    //    by value (not COM pointer identity) so scalar/struct/enum DPs restore cleanly.
    {
        XamlPropertyRollbackBackend backend;
        auto box_pv = [](auto v) {
            return PropertyValue::from(winrt::box_value(v));
        };

        // Distinctly boxed Doubles (including NaN for Auto Width/Height)
        const PropertyValue d1 = box_pv(0.5);
        const PropertyValue d2 = box_pv(0.5);
        const PropertyValue d3 = box_pv(0.75);
        CHECK(winrt::get_abi(std::any_cast<winrt::Windows::Foundation::IInspectable>(d1.payload)) !=
              winrt::get_abi(std::any_cast<winrt::Windows::Foundation::IInspectable>(d2.payload)));
        CHECK(backend.values_equal(d1, d2));
        CHECK(!backend.values_equal(d1, d3));
        CHECK(backend.values_equal(box_pv(std::numeric_limits<double>::quiet_NaN()),
                                   box_pv(std::numeric_limits<double>::quiet_NaN())));

        // Single, Boolean, Int32, UInt32, Int64, UInt64, String
        CHECK(backend.values_equal(box_pv(1.25f), box_pv(1.25f)));
        CHECK(!backend.values_equal(box_pv(1.25f), box_pv(2.5f)));
        CHECK(backend.values_equal(box_pv(true), box_pv(true)));
        CHECK(!backend.values_equal(box_pv(true), box_pv(false)));
        CHECK(backend.values_equal(box_pv(int32_t{ -42 }), box_pv(int32_t{ -42 })));
        CHECK(!backend.values_equal(box_pv(int32_t{ -42 }), box_pv(int32_t{ 42 })));
        CHECK(backend.values_equal(box_pv(uint32_t{ 77u }), box_pv(uint32_t{ 77u })));
        CHECK(backend.values_equal(box_pv(int64_t{ -9000000000LL }), box_pv(int64_t{ -9000000000LL })));
        CHECK(backend.values_equal(box_pv(uint64_t{ 1234567890123ULL }), box_pv(uint64_t{ 1234567890123ULL })));
        CHECK(backend.values_equal(box_pv(winrt::hstring(L"TaskbarFrame")), box_pv(winrt::hstring(L"TaskbarFrame"))));
        CHECK(!backend.values_equal(box_pv(winrt::hstring(L"TaskbarFrame")), box_pv(winrt::hstring(L"Other"))));

        // Common XAML structs & enums: Thickness, CornerRadius, Visibility, Color, Alignment, float3
        CHECK(backend.values_equal(box_pv(wux::Thickness{ 1.0, 2.0, 3.0, 4.0 }),
                                   box_pv(wux::Thickness{ 1.0, 2.0, 3.0, 4.0 })));
        CHECK(!backend.values_equal(box_pv(wux::Thickness{ 1.0, 2.0, 3.0, 4.0 }),
                                    box_pv(wux::Thickness{ 1.0, 2.0, 3.0, 5.0 })));
        CHECK(backend.values_equal(box_pv(wux::CornerRadius{ 8.0, 8.0, 8.0, 8.0 }),
                                   box_pv(wux::CornerRadius{ 8.0, 8.0, 8.0, 8.0 })));
        CHECK(!backend.values_equal(box_pv(wux::CornerRadius{ 8.0, 8.0, 8.0, 8.0 }),
                                    box_pv(wux::CornerRadius{ 4.0, 8.0, 8.0, 8.0 })));
        CHECK(backend.values_equal(box_pv(wux::Visibility::Collapsed),
                                   box_pv(wux::Visibility::Collapsed)));
        CHECK(!backend.values_equal(box_pv(wux::Visibility::Visible),
                                    box_pv(wux::Visibility::Collapsed)));
        CHECK(backend.values_equal(box_pv(winrt::Windows::UI::Color{ 255, 10, 20, 30 }),
                                   box_pv(winrt::Windows::UI::Color{ 255, 10, 20, 30 })));
        CHECK(!backend.values_equal(box_pv(winrt::Windows::UI::Color{ 255, 10, 20, 30 }),
                                    box_pv(winrt::Windows::UI::Color{ 128, 10, 20, 30 })));
        CHECK(backend.values_equal(box_pv(wux::HorizontalAlignment::Center),
                                   box_pv(wux::HorizontalAlignment::Center)));
        CHECK(backend.values_equal(box_pv(wux::VerticalAlignment::Stretch),
                                   box_pv(wux::VerticalAlignment::Stretch)));
        CHECK(backend.values_equal(box_pv(winrt::Windows::Foundation::Numerics::float3{ 1.0f, 2.0f, 0.0f }),
                                   box_pv(winrt::Windows::Foundation::Numerics::float3{ 1.0f, 2.0f, 0.0f })));

        // Type mismatch must return false
        CHECK(!backend.values_equal(box_pv(1.0), box_pv(1.0f)));
        CHECK(!backend.values_equal(box_pv(wux::Visibility::Visible), box_pv(int32_t{ 0 })));

        // Rollback journal integration: simulate XAML ReadLocalValue returning a fresh boxed copy
        // on rollback (different COM ABI pointer, equal value) and verify properties restore!
        class BoxedCopyBackend final : public IPropertyRollbackBackend {
        public:
            XamlPropertyRollbackBackend xamlEq;
            std::unordered_map<std::wstring, PropertyValue> vals;
            bool read_local_value(uint64_t h, const std::wstring& p, PropertyValue& out) noexcept override {
                auto it = vals.find(std::to_wstring(h) + L"|" + p);
                if (it == vals.end()) {
                    out = PropertyValue::unset();
                    return true;
                }
                // Re-box Double/Thickness/Visibility to simulate fresh WinRT ABI pointer from ReadLocalValue.
                const auto* insp = std::any_cast<winrt::Windows::Foundation::IInspectable>(&it->second.payload);
                if (insp && *insp) {
                    if (auto pv = insp->try_as<winrt::Windows::Foundation::IPropertyValue>()) {
                        if (pv.Type() == winrt::Windows::Foundation::PropertyType::Double) {
                            out = PropertyValue::from(winrt::box_value(pv.GetDouble()));
                            return true;
                        }
                    }
                    if (auto tr = insp->try_as<winrt::Windows::Foundation::IReference<wux::Thickness>>()) {
                        out = PropertyValue::from(winrt::box_value(tr.Value()));
                        return true;
                    }
                    if (auto vr = insp->try_as<winrt::Windows::Foundation::IReference<wux::Visibility>>()) {
                        out = PropertyValue::from(winrt::box_value(vr.Value()));
                        return true;
                    }
                }
                out = it->second;
                return true;
            }
            bool set_value(uint64_t h, const std::wstring& p, const PropertyValue& v) noexcept override {
                vals[std::to_wstring(h) + L"|" + p] = v;
                return true;
            }
            bool clear_value(uint64_t h, const std::wstring& p) noexcept override {
                vals.erase(std::to_wstring(h) + L"|" + p);
                return true;
            }
            bool get_child_visual(uint64_t, std::any& out) noexcept override { out = std::any{}; return true; }
            bool set_child_visual(uint64_t, const std::any&) noexcept override { return true; }
            bool values_equal(const PropertyValue& a, const PropertyValue& b) const noexcept override {
                return xamlEq.values_equal(a, b);
            }
        } boxedBackend;

        PropertyRollbackJournal boxedJournal(&boxedBackend);
        boxedBackend.vals[L"101|Opacity"] = box_pv(1.0);
        boxedBackend.vals[L"101|Margin"] = box_pv(wux::Thickness{ 2.0, 2.0, 2.0, 2.0 });
        boxedBackend.vals[L"101|Visibility"] = box_pv(wux::Visibility::Visible);
        CHECK(boxedJournal.set_property(101, L"Opacity", box_pv(0.0)));
        CHECK(boxedJournal.set_property(101, L"Margin", box_pv(wux::Thickness{ 0.0, 0.0, 0.0, 0.0 })));
        CHECK(boxedJournal.set_property(101, L"Visibility", box_pv(wux::Visibility::Collapsed)));
        const RollbackStats rstats = boxedJournal.rollback_all();
        CHECK(rstats.restoredValues == 3u && rstats.failedOps == 0u);
        CHECK(boxedBackend.xamlEq.values_equal(boxedBackend.vals[L"101|Opacity"], box_pv(1.0)));
        CHECK(boxedBackend.xamlEq.values_equal(boxedBackend.vals[L"101|Margin"], box_pv(wux::Thickness{ 2.0, 2.0, 2.0, 2.0 })));
        CHECK(boxedBackend.xamlEq.values_equal(boxedBackend.vals[L"101|Visibility"], box_pv(wux::Visibility::Visible)));
    }

    // 4. P0-D2: Per-process singleton mutex Local\RoundlyTAP.Active.<pid> prevents second
    //    instance activation, plus OnVisualTreeChange null-diag / Remove cleanup safety.
    {
        const std::wstring expectedMutexName =
            L"Local\\RoundlyTAP.Active." + std::to_wstring(GetCurrentProcessId());
        CHECK(RoundlyTapSite::make_active_mutex_name(GetCurrentProcessId()) == expectedMutexName);

        // 4a. Pre-held external mutex blocks SetSite cleanly (stands down as no-op).
        HANDLE extMutex = CreateMutexW(nullptr, FALSE, expectedMutexName.c_str());
        CHECK(extMutex != nullptr);
        if (extMutex) {
            winrt::com_ptr<RoundlyTapSite> blockedSite;
            blockedSite.attach(new RoundlyTapSite());
            const std::wstring blockedPipe =
                L"\\\\.\\pipe\\RoundlyTapSingletonBlocked_" + std::to_wstring(GetCurrentProcessId());
            winrt::com_ptr<IXamlDiagnostics> blockedDiag;
            blockedDiag.attach(new MockXamlDiagnostics(
                L"\\\\.\\pipe\\RoundlyTapSingletonDaemon_" + std::to_wstring(GetCurrentProcessId()) +
                L"|pid=" + std::to_wstring(GetCurrentProcessId()) + L"|tappipe=" + blockedPipe));
            CHECK(blockedSite->SetSite(blockedDiag.get()) == S_OK);
            CHECK(blockedSite->m_stoodDown.load(std::memory_order_acquire));
            CHECK(blockedSite->m_activeMutex == nullptr);
            CHECK(!blockedSite->m_inboundServerThread.joinable());
            CHECK(!blockedSite->m_outboundThread.joinable());
            CHECK(blockedSite->SetSite(nullptr) == S_OK);
            CloseHandle(extMutex);
        }

        // 4b. Active siteA holds the mutex; rival siteB stands down without disturbing siteA.
        winrt::com_ptr<RoundlyTapSite> siteA;
        siteA.attach(new RoundlyTapSite());
        winrt::com_ptr<RoundlyTapSite> siteB;
        siteB.attach(new RoundlyTapSite());

        const std::wstring pipeA =
            L"\\\\.\\pipe\\RoundlyTapSingletonA_" + std::to_wstring(GetCurrentProcessId());
        const std::wstring pipeB =
            L"\\\\.\\pipe\\RoundlyTapSingletonB_" + std::to_wstring(GetCurrentProcessId());
        winrt::com_ptr<IXamlDiagnostics> diagA;
        diagA.attach(new MockXamlDiagnostics(
            L"\\\\.\\pipe\\RoundlyTapSingletonDaemonA_" + std::to_wstring(GetCurrentProcessId()) +
            L"|pid=" + std::to_wstring(GetCurrentProcessId()) + L"|tappipe=" + pipeA));
        winrt::com_ptr<IXamlDiagnostics> diagB;
        diagB.attach(new MockXamlDiagnostics(
            L"\\\\.\\pipe\\RoundlyTapSingletonDaemonB_" + std::to_wstring(GetCurrentProcessId()) +
            L"|pid=" + std::to_wstring(GetCurrentProcessId()) + L"|tappipe=" + pipeB));

        CHECK(siteA->SetSite(diagA.get()) == S_OK);
        CHECK(!siteA->m_stoodDown.load(std::memory_order_acquire));
        CHECK(siteA->m_activeMutex != nullptr);

        // Rival siteB must stand down without starting IPC threads or touching siteA.
        CHECK(siteB->SetSite(diagB.get()) == S_OK);
        CHECK(siteB->m_stoodDown.load(std::memory_order_acquire));
        CHECK(siteB->m_activeMutex == nullptr);
        CHECK(!siteB->m_inboundServerThread.joinable());
        CHECK(!siteB->m_outboundThread.joinable());

        // Rival OnVisualTreeChange is ignored while stood down.
        {
            ParentChildRelation rel{ 0, 5555, 0u };
            VisualElement ve{};
            ve.Handle = 5555;
            ve.Type = SysAllocString(L"Taskbar.TaskbarFrame");
            ve.Name = SysAllocString(L"TaskbarFrame");
            CHECK(siteB->OnVisualTreeChange(rel, ve, Add) == S_OK);
            SysFreeString(ve.Type);
            SysFreeString(ve.Name);
            std::lock_guard<std::mutex> tlock(siteB->m_treeMutex);
            CHECK(siteB->m_treeIndex.size() == 0u);
        }

        // Rival SetSite(nullptr) must NOT release siteA's singleton mutex.
        CHECK(siteB->SetSite(nullptr) == S_OK);
        CHECK(siteA->m_activeMutex != nullptr);

        // OnVisualTreeChange audit on active siteA:
        // - handle == 0 is safely ignored
        // - descendant re-classification with null m_diag does not crash
        // - Remove cleans stale m_roleHandles and m_handleRole buckets
        {
            VisualElement zeroEl{};
            zeroEl.Handle = 0;
            CHECK(siteA->OnVisualTreeChange(ParentChildRelation{ 0, 0, 0u }, zeroEl, Add) == S_OK);

            // Clear m_diag temporarily and trigger descendant re-classification
            winrt::com_ptr<IXamlDiagnostics> savedDiag;
            {
                std::lock_guard<std::mutex> lock(siteA->m_comMutex);
                savedDiag = std::move(siteA->m_diag);
                siteA->m_diag = nullptr;
            }
            // Insert child before parent, then add parent -> triggers needResolveHandles with null diag
            VisualElement childEl{};
            childEl.Handle = 9102;
            childEl.Type = SysAllocString(L"Windows.UI.Xaml.Shapes.Rectangle");
            childEl.Name = SysAllocString(L"BackgroundFill");
            CHECK(siteA->OnVisualTreeChange(ParentChildRelation{ 9101, 9102, 0u }, childEl, Add) == S_OK);
            VisualElement parentEl{};
            parentEl.Handle = 9101;
            parentEl.Type = SysAllocString(L"Taskbar.TaskbarBackground");
            parentEl.Name = SysAllocString(L"BackgroundControl");
            CHECK(siteA->OnVisualTreeChange(ParentChildRelation{ 0, 9101, 0u }, parentEl, Add) == S_OK);
            {
                std::lock_guard<std::mutex> lock(siteA->m_treeMutex);
                CHECK(siteA->m_handleRole.count(9102) == 1u);
                CHECK(siteA->m_handleRole[9102] == TaskbarNodeRole::BackgroundFill);
            }
            CHECK(siteA->OnVisualTreeChange(ParentChildRelation{ 9101, 9102, 0u }, childEl, Remove) == S_OK);
            {
                std::lock_guard<std::mutex> lock(siteA->m_treeMutex);
                CHECK(siteA->m_handleRole.count(9102) == 0u);
                CHECK(siteA->m_roleHandles.find(TaskbarNodeRole::BackgroundFill) == siteA->m_roleHandles.end());
            }
            SysFreeString(childEl.Type);
            SysFreeString(childEl.Name);
            SysFreeString(parentEl.Type);
            SysFreeString(parentEl.Name);
            {
                std::lock_guard<std::mutex> lock(siteA->m_comMutex);
                siteA->m_diag = std::move(savedDiag);
            }
        }

        // Shutdown siteA releases the singleton mutex so a subsequent instance can attach.
        CHECK(siteA->SetSite(nullptr) == S_OK);
        CHECK(siteA->m_activeMutex == nullptr);

        winrt::com_ptr<RoundlyTapSite> siteC;
        siteC.attach(new RoundlyTapSite());
        CHECK(siteC->SetSite(diagB.get()) == S_OK);
        CHECK(!siteC->m_stoodDown.load(std::memory_order_acquire));
        CHECK(siteC->m_activeMutex != nullptr);
        // Off-UI-thread Release without SetSite(nullptr) must cleanly shut down without std::terminate.
        std::thread offUiRelease([raw = siteC.detach()]() {
            raw->Release();
        });
        offUiRelease.join();
    }

    // 5. P0-D3: buildNumber < 26100 blocked even with empty profile DB, and
    //    critical RoleHealth failure gates styling on 26100..29999 (primary & secondary).
    {
        // Hard block < 26100 even when profile list is completely empty
        const std::vector<RoundlySelectorProfile> emptyDb;
        const TapBuildProfileDecision legacy22631 = SelectorEngine::select_profile_for_build(emptyDb, 22631u);
        CHECK(!legacy22631.supported);
        CHECK(legacy22631.observationOnly);
        CHECK(!legacy22631.stylingAllowed);

        const TapBuildProfileDecision legacy22000 = SelectorEngine::select_profile_for_build(emptyDb, 22000u);
        CHECK(!legacy22000.supported);
        CHECK(!legacy22000.stylingAllowed);

        std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>> fullPrimaryRoles;
        fullPrimaryRoles[TaskbarNodeRole::TaskbarFrame].insert(1);
        fullPrimaryRoles[TaskbarNodeRole::BackgroundControl].insert(2);
        fullPrimaryRoles[TaskbarNodeRole::BackgroundFill].insert(3);
        fullPrimaryRoles[TaskbarNodeRole::ItemsRepeater].insert(4);
        fullPrimaryRoles[TaskbarNodeRole::StartButton].insert(5);
        fullPrimaryRoles[TaskbarNodeRole::SystemTrayFrame].insert(6);

        // Even with every role present, a < 26100 profile must NEVER allow styling!
        const RoundlyRoleHealthPayload legacyHealth =
            SelectorEngine::compute_role_health(fullPrimaryRoles, 20, legacy22631.profile);
        CHECK(legacyHealth.stylingAllowed == 0u);
        CHECK(legacyHealth.observationOnly == 1u);

        // Matched Win11 26100 profile (non-observationOnly: flags = kProfileFlagAllowStyleOnHealthy)
        RoundlySelectorProfile prof26100 = SelectorEngine::make_builtin_default_profile();
        prof26100.minBuild = 26100u;
        prof26100.maxBuild = 26199u;
        prof26100.flags = kProfileFlagAllowStyleOnHealthy;
        const TapBuildProfileDecision ok26100 = SelectorEngine::select_profile_for_build({ prof26100 }, 26100u);
        CHECK(ok26100.supported);
        CHECK(!ok26100.observationOnly);
        CHECK(ok26100.stylingAllowed);

        // Missing TaskbarFrame on 26100 MUST gate styling (stylingAllowed = 0) even when observationOnly == 0!
        auto missingFrame = fullPrimaryRoles;
        missingFrame.erase(TaskbarNodeRole::TaskbarFrame);
        const RoundlyRoleHealthPayload hMissingFrame =
            SelectorEngine::compute_role_health(missingFrame, 15, prof26100);
        CHECK(hMissingFrame.observationOnly == 0u);
        CHECK(hMissingFrame.stylingAllowed == 0u);

        // Primary taskbar missing StartButton or SystemTrayFrame on 26100 MUST gate styling!
        auto missingStart = fullPrimaryRoles;
        missingStart.erase(TaskbarNodeRole::StartButton);
        const RoundlyRoleHealthPayload hPrimaryMissingStart =
            SelectorEngine::compute_role_health(missingStart, 15, prof26100, false);
        CHECK(hPrimaryMissingStart.stylingAllowed == 0u);

        auto missingTray = fullPrimaryRoles;
        missingTray.erase(TaskbarNodeRole::SystemTrayFrame);
        const RoundlyRoleHealthPayload hPrimaryMissingTray =
            SelectorEngine::compute_role_health(missingTray, 15, prof26100, false);
        CHECK(hPrimaryMissingTray.stylingAllowed == 0u);

        // Primary taskbar with all critical + Start + SystemTray is allowed!
        const RoundlyRoleHealthPayload hPrimaryHealthy =
            SelectorEngine::compute_role_health(fullPrimaryRoles, 20, prof26100, false);
        CHECK(hPrimaryHealthy.stylingAllowed == 1u);

        // Secondary taskbar legitimately omits StartButton and SystemTrayFrame -> allowed!
        std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>> secondaryRoles;
        secondaryRoles[TaskbarNodeRole::TaskbarFrame].insert(11);
        secondaryRoles[TaskbarNodeRole::BackgroundControl].insert(12);
        secondaryRoles[TaskbarNodeRole::BackgroundFill].insert(13);
        secondaryRoles[TaskbarNodeRole::ItemsRepeater].insert(14);
        const RoundlyRoleHealthPayload hSecondaryHealthy =
            SelectorEngine::compute_role_health(secondaryRoles, 10, prof26100, true);
        CHECK(hSecondaryHealthy.stylingAllowed == 1u);

        // Secondary taskbar missing TaskbarFrame -> still gated!
        secondaryRoles.erase(TaskbarNodeRole::TaskbarFrame);
        const RoundlyRoleHealthPayload hSecondaryBroken =
            SelectorEngine::compute_role_health(secondaryRoles, 9, prof26100, true);
        CHECK(hSecondaryBroken.stylingAllowed == 0u);
    }
}

void test_ga2_motion_geometry_p0_fixes() {
    std::printf("--- test_ga2_motion_geometry_p0_fixes (P0-C1..C4 + P0-A3) ---\n");

    // 1. P0-C1: HrgnTransitionEnvelope holds (from U to) during close and tightens cleanly after settle.
    {
        HWND dummyHwnd = CreateWindowExW(
            0, L"STATIC", L"RoundlyGa2HrgnEnvelopeTest",
            0, 0, 0, 96, 2160, HWND_MESSAGE, nullptr, nullptr, nullptr);
        CHECK(dummyHwnd != nullptr);

        auto make_v_input = [](bool includeSecondApp) {
            LayoutCalcInput in{};
            in.monitorIndex = 2001u;
            in.edge = TaskbarEdge::Left;
            in.dpi = 192u;
            in.widthPx = 96u;
            in.heightPx = 2160u;
            in.layout = make_default_layout(LayoutMode::Islands);
            in.layout.clickThroughBetweenIslands = 1u;
            in.layout.clickThroughBetweenIcons = 0u;
            in.layout.fittsEdgeExtend = 1u;
            in.elements = {
                { TaskbarElementKind::StartButton, 4.0f,   24.0f, 88.0f,  96.0f, true, false, false, Box{ 4.0f,   24.0f, 88.0f,  96.0f }, Box{ 24.0f,   48.0f, 48.0f, 48.0f } },
                { TaskbarElementKind::AppButton,   4.0f,  200.0f, 88.0f,  88.0f, true, false, true,  Box{ 4.0f,  200.0f, 88.0f,  88.0f }, Box{ 24.0f,  220.0f, 48.0f, 48.0f } },
                { TaskbarElementKind::TrayArea,    4.0f, 1880.0f, 88.0f, 240.0f, true, false, false, Box{ 4.0f, 1880.0f, 88.0f, 240.0f }, Box{ 20.0f, 1900.0f, 56.0f, 200.0f } },
            };
            if (includeSecondApp) {
                in.elements.push_back(
                    { TaskbarElementKind::AppButton, 4.0f, 296.0f, 88.0f, 88.0f, true, false, false, Box{ 4.0f, 296.0f, 88.0f, 88.0f }, Box{ 24.0f, 316.0f, 48.0f, 48.0f } });
            }
            return in;
        };

        HrgnTransitionEnvelope env;
        const LayoutCalcInput in2 = make_v_input(true);
        const RoundlyLayoutFrame frame2 = RgnCalculator::compute_layout_frame(in2);
        RgnResult rgn2 = RgnCalculator::compute_window_rgn(in2, frame2);
        CHECK(RgnCalculator::hit_test(rgn2, 48, 340, in2.widthPx, in2.heightPx));

        // Initial settled 2-app state: no hold needed.
        const auto d0 = env.resolve(dummyHwnd, rgn2, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, 1000ull);
        CHECK(!d0.holdingEnvelope && !d0.needsTightenTimer && d0.tightenDelayMs == 0u);
        CHECK(!env.is_holding(dummyHwnd));

        // Close 2nd app: settled `to` shrinks, so envelope MUST hold (from U to) on frame 0 (0 guillotine cut!).
        const LayoutCalcInput in1 = make_v_input(false);
        const RoundlyLayoutFrame frame1 = RgnCalculator::compute_layout_frame(in1);
        RgnResult rgn1 = RgnCalculator::compute_window_rgn(in1, frame1);
        CHECK(!RgnCalculator::hit_test(rgn1, 48, 340, in1.widthPx, in1.heightPx)); // raw `to` would cut at y=340

        const auto dClose = env.resolve(dummyHwnd, rgn1, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, 1010ull);
        CHECK(dClose.holdingEnvelope);
        CHECK(dClose.needsTightenTimer);
        CHECK(dClose.tightenDelayMs > 0u && dClose.tightenDelayMs <= HrgnTransitionEnvelope::kMaxHoldDurationMs);
        CHECK(env.is_holding(dummyHwnd));
        CHECK(!env.is_tighten_due(dummyHwnd, 1050ull));
        // Union envelope covers BOTH remaining app (y=244) AND closing app (y=340) during animation!
        CHECK(RgnCalculator::hit_test(rgn1, 48, 244, in1.widthPx, in1.heightPx));
        CHECK(RgnCalculator::hit_test(rgn1, 48, 340, in1.widthPx, in1.heightPx));
        CHECK(!RgnCalculator::hit_test(rgn1, 48, 1000, in1.widthPx, in1.heightPx)); // empty desktop stays click-through

        // Mid-animation tick (+50ms): still holding union envelope.
        RgnResult rgnMid = RgnCalculator::compute_window_rgn(in1, frame1);
        const auto dMid = env.resolve(dummyHwnd, rgnMid, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, 1060ull);
        CHECK(dMid.holdingEnvelope && dMid.needsTightenTimer);
        CHECK(RgnCalculator::hit_test(rgnMid, 48, 340, in1.widthPx, in1.heightPx));

        // After settle timeout (<= 220ms): tightens cleanly to settled `to`, zero lingering timer!
        const uint64_t settleMs = 1010ull + dClose.tightenDelayMs;
        CHECK(env.is_tighten_due(dummyHwnd, settleMs));
        RgnResult rgnSettled = RgnCalculator::compute_window_rgn(in1, frame1);
        const auto dSettle = env.resolve(dummyHwnd, rgnSettled, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, settleMs);
        CHECK(!dSettle.holdingEnvelope && !dSettle.needsTightenTimer && dSettle.tightenDelayMs == 0u);
        CHECK(!env.is_holding(dummyHwnd));
        CHECK(RgnCalculator::hit_test(rgnSettled, 48, 244, in1.widthPx, in1.heightPx));
        CHECK(!RgnCalculator::hit_test(rgnSettled, 48, 340, in1.widthPx, in1.heightPx)); // tightened cleanly!

        // Immediate clear on Docked, Auto-Hide, or layout mode change!
        RgnResult rgnReopen = RgnCalculator::compute_window_rgn(in2, frame2);
        const auto dOpen = env.resolve(dummyHwnd, rgnReopen, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, 2000ull);
        CHECK(!dOpen.holdingEnvelope); // expanding never holds an envelope
        RgnResult rgnClose2 = RgnCalculator::compute_window_rgn(in1, frame1);
        const auto dClose2 = env.resolve(dummyHwnd, rgnClose2, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, 2010ull);
        CHECK(dClose2.holdingEnvelope && env.is_holding(dummyHwnd));

        RgnResult rgnAutoHide{};
        const auto dAuto = env.resolve(dummyHwnd, rgnAutoHide, LayoutMode::Islands, 96u, 2160u, true, true, kFluidIslandMs, 2020ull);
        CHECK(!dAuto.holdingEnvelope && !dAuto.needsTightenTimer && !env.is_holding(dummyHwnd));

        // Re-arm and verify Docked / mode change clears immediately.
        RgnResult rgn2b = RgnCalculator::compute_window_rgn(in2, frame2);
        env.resolve(dummyHwnd, rgn2b, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, 3000ull);
        RgnResult rgn1b = RgnCalculator::compute_window_rgn(in1, frame1);
        CHECK(env.resolve(dummyHwnd, rgn1b, LayoutMode::Islands, 96u, 2160u, false, true, kFluidIslandMs, 3010ull).holdingEnvelope);
        RgnResult rgnDocked{};
        env.resolve(dummyHwnd, rgnDocked, LayoutMode::Docked, 96u, 2160u, false, true, kFluidIslandMs, 3020ull);
        CHECK(!env.is_holding(dummyHwnd));

        env.clear_all();
        if (dummyHwnd) DestroyWindow(dummyHwnd);
    }

    // 2. P0-C2: Directional 0ms slot gate + Bounded 8ms Transition Poll Burst.
    {
        // Newly opening AppButton on left taskbar with contentBox.x = -50 px (sliding in).
        anim_sync::CompositorGlyphProbe restingProbe{};
        restingProbe.hasVisual = true;
        anim_sync::SlotGlyphGeometry slidingGeom{};
        slidingGeom.outerBox = { 4.0f, 360.0f, 88.0f, 88.0f };
        slidingGeom.contentBox = { -50.0f, 380.0f, 48.0f, 48.0f };
        slidingGeom.isVerticalEdge = true;
        slidingGeom.dpiScale = 2.0f;
        slidingGeom.taskbarCrossMaxPx = 96.0f;
        const auto rawGlyph = anim_sync::evaluate_slot_glyph_visibility(restingProbe, slidingGeom);
        CHECK(rawGlyph == anim_sync::GlyphVisibility::Hidden);

        // Directional gate in Islands: Appearing -> immediately structurally visible at t = 0 ms!
        anim_sync::DirectionalSlotGateInput openIn{};
        openIn.baseVisible = true;
        openIn.outerBox = slidingGeom.outerBox;
        openIn.contentBox = slidingGeom.contentBox;
        openIn.isAppButton = true;
        openIn.circlesMode = false;
        openIn.isVerticalEdge = true;
        openIn.dpiScale = 2.0f;
        openIn.peerAppMedianExtentPx = 88.0f;
        openIn.rawGlyph = rawGlyph;
        openIn.previous = anim_sync::SlotPresenceHistory{}; // brand-new slot

        const auto openRes = anim_sync::evaluate_directional_slot_gate(openIn);
        CHECK(openRes.direction == anim_sync::SlotMotionDirection::Appearing);
        CHECK(openRes.structuralVisible);
        CHECK(openRes.decorativeVisible); // Islands structural mode: visible at t = 0 ms!
        CHECK(!openRes.collapsing);

        // Growing slot below 0.92 * median (40px -> 72px) is NOT collapsing!
        anim_sync::DirectionalSlotGateInput growIn = openIn;
        growIn.outerBox = { 4.0f, 360.0f, 88.0f, 72.0f };
        growIn.rawGlyph = anim_sync::GlyphVisibility::Visible;
        growIn.circlesMode = true;
        growIn.previous = { 40.0f, true };
        const auto growRes = anim_sync::evaluate_directional_slot_gate(growIn);
        CHECK(growRes.direction == anim_sync::SlotMotionDirection::Growing);
        CHECK(!growRes.collapsing);
        CHECK(growRes.decorativeVisible);

        // Shrinking slot below 0.92 * median (88px -> 72px) IS collapsing -> hides decorative Circles orb!
        anim_sync::DirectionalSlotGateInput shrinkIn = growIn;
        shrinkIn.previous = { 88.0f, true };
        const auto shrinkRes = anim_sync::evaluate_directional_slot_gate(shrinkIn);
        CHECK(shrinkRes.direction == anim_sync::SlotMotionDirection::Shrinking);
        CHECK(shrinkRes.collapsing);
        CHECK(shrinkRes.effectiveGlyph == anim_sync::GlyphVisibility::Hidden);
        CHECK(shrinkRes.structuralVisible);  // GA-1A fail-open structural invariant intact
        CHECK(!shrinkRes.decorativeVisible); // Circles decorative orb drops on collapse

        // End-to-end Islands frame at t = 0 ms includes newly opened app with contentBox.x = -50!
        LayoutCalcInput islandOpen{};
        islandOpen.monitorIndex = 2002u;
        islandOpen.edge = TaskbarEdge::Left;
        islandOpen.dpi = 192u;
        islandOpen.widthPx = 96u;
        islandOpen.heightPx = 2160u;
        islandOpen.layout = make_default_layout(LayoutMode::Islands);
        islandOpen.elements = {
            { TaskbarElementKind::StartButton, 4.0f,   24.0f, 88.0f,  96.0f, true, false, false, Box{ 4.0f,   24.0f, 88.0f,  96.0f }, Box{ 24.0f,   48.0f, 48.0f, 48.0f } },
            { TaskbarElementKind::AppButton,   4.0f,  260.0f, 88.0f,  88.0f, true, false, false, Box{ 4.0f,  260.0f, 88.0f,  88.0f }, Box{ 24.0f,  280.0f, 48.0f, 48.0f } },
            { TaskbarElementKind::AppButton,   4.0f,  356.0f, 88.0f,  88.0f, openRes.structuralVisible, false, true, Box{ 4.0f, 356.0f, 88.0f, 88.0f }, Box{ -50.0f, 376.0f, 48.0f, 48.0f } },
            { TaskbarElementKind::TrayArea,    4.0f, 1880.0f, 88.0f, 240.0f, true, false, false, Box{ 4.0f, 1880.0f, 88.0f, 240.0f }, Box{ 20.0f, 1900.0f, 56.0f, 200.0f } },
        };
        const RoundlyLayoutFrame openFrame = RgnCalculator::compute_layout_frame(islandOpen);
        CHECK(openFrame.shapeCount == 3u);
        // Apps island (shape 1) MUST already cover y = 356..444 at t = 0 ms!
        CHECK(openFrame.shapes[1].y <= 261.0f && (openFrame.shapes[1].y + openFrame.shapes[1].h) >= 443.0f);

        // Bounded 8 ms TransitionPollBurst: yields 8 ms ticks and strictly terminates <= 32 ticks / <= 260 ms.
        anim_sync::TransitionPollBurst burst;
        CHECK(!burst.active() && burst.consume_tick(1000ull) == 0u);
        burst.trigger(1000ull);
        CHECK(burst.active());
        uint32_t tickCount = 0u;
        uint64_t nowMs = 1000ull;
        while (true) {
            const uint32_t delay = burst.consume_tick(nowMs);
            if (delay == 0u) break;
            CHECK(delay <= anim_sync::TransitionPollBurst::kTickIntervalMs);
            ++tickCount;
            nowMs += delay;
            CHECK(tickCount <= anim_sync::TransitionPollBurst::kMaxTicks);
        }
        CHECK(tickCount > 0u && tickCount <= anim_sync::TransitionPollBurst::kMaxTicks);
        CHECK((nowMs - 1000ull) <= anim_sync::TransitionPollBurst::kMaxDurationMs);
        CHECK(!burst.active());
        CHECK(burst.consume_tick(nowMs + 8ull) == 0u); // 0.000% idle CPU after burst stops
    }

    // 3. P0-C3: RunningIndicator corridor freeze + zero NaN 60Hz oscillation + full cache key.
    {
        // Corridor freeze: mid-exit iconBox (edge_dist < 0 or outside outerBox) fails validation -> FREEZE!
        const anim_sync::RectF outer{ 4.0f, 200.0f, 88.0f, 88.0f };
        const anim_sync::RectF settledIcon{ 24.0f, 220.0f, 48.0f, 48.0f };
        const anim_sync::RectF slidingOutIcon{ -40.0f, 220.0f, 48.0f, 48.0f };
        const anim_sync::RectF outsideOuterIcon{ 4.0f, 120.0f, 48.0f, 48.0f };
        CHECK(anim_sync::is_icon_box_in_button_corridor(settledIcon, outer, 20.0f, 2.0f));
        CHECK(!anim_sync::is_icon_box_in_button_corridor(slidingOutIcon, outer, -44.0f, 2.0f));
        CHECK(!anim_sync::is_icon_box_in_button_corridor(outsideOuterIcon, outer, 0.0f, 2.0f));

        // Zero NaN <-> maxDips 60Hz oscillation over 10 consecutive ticks on native Auto (NaN) indicator!
        double curExplicit = std::numeric_limits<double>::quiet_NaN();
        double appliedMain = -1.0;
        const double maxDips = 10.0;
        uint32_t writes = 0u;
        for (int tick = 0; tick < 10; ++tick) {
            const double curActual = std::isnan(curExplicit) ? 16.0 : curExplicit;
            const double next = anim_sync::resolve_running_indicator_main_limit(
                anim_sync::RunningIndicatorLimitState{ 3, -1.0, appliedMain },
                curExplicit, maxDips, curActual);
            if (!anim_sync::dip_values_equal(curExplicit, next)) {
                ++writes;
                curExplicit = next;
                appliedMain = std::isnan(next) ? -1.0 : next;
            }
        }
        CHECK(writes == 1u); // Exactly 1 write on tick 0; 0 writes on ticks 1..9!
        CHECK(anim_sync::dip_values_equal(curExplicit, maxDips));

        // When maxDips relaxes above actual (18.0 > 16.0), releases cleanly to NaN and stays at 0 writes!
        uint32_t relaxWrites = 0u;
        for (int tick = 0; tick < 10; ++tick) {
            const double curActual = std::isnan(curExplicit) ? 16.0 : curExplicit;
            const double next = anim_sync::resolve_running_indicator_main_limit(
                anim_sync::RunningIndicatorLimitState{ 3, -1.0, appliedMain },
                curExplicit, 18.0, curActual);
            if (!anim_sync::dip_values_equal(curExplicit, next)) {
                ++relaxWrites;
                curExplicit = next;
                appliedMain = std::isnan(next) ? -1.0 : next;
            }
        }
        CHECK(relaxWrites == 1u);
        CHECK(std::isnan(curExplicit));

        // Full RunningIndicatorLimitKey cache invalidates on circlePx, target, deltaCenter, scaleFactor, dpi, edge.
        anim_sync::RunningIndicatorLimitState limState{};
        const auto baseKey = anim_sync::make_running_indicator_limit_key(48, 4, 0.0f, 1.0f, 192u, static_cast<uint32_t>(TaskbarEdge::Left));
        limState.appliedCirclePx = 48;
        limState.appliedKey = baseKey;
        limState.hasAppliedKey = true;
        limState.appliedMaxMainDips = 9.0;
        // Same key -> cache hit (0 steady-state writes over 10 ticks).
        for (int tick = 0; tick < 10; ++tick) {
            CHECK(anim_sync::resolve_running_indicator_max_main(limState, baseKey, -1.0) == 9.0);
        }
        // Any changed dimension invalidates cache (-1.0 -> recompute):
        CHECK(anim_sync::resolve_running_indicator_max_main(limState,
            anim_sync::make_running_indicator_limit_key(44, 4, 0.0f, 1.0f, 192u, static_cast<uint32_t>(TaskbarEdge::Left)), -1.0) < 0.0);
        CHECK(anim_sync::resolve_running_indicator_max_main(limState,
            anim_sync::make_running_indicator_limit_key(48, 6, 0.0f, 1.0f, 192u, static_cast<uint32_t>(TaskbarEdge::Left)), -1.0) < 0.0);
        CHECK(anim_sync::resolve_running_indicator_max_main(limState,
            anim_sync::make_running_indicator_limit_key(48, 4, 2.0f, 1.0f, 192u, static_cast<uint32_t>(TaskbarEdge::Left)), -1.0) < 0.0);
        CHECK(anim_sync::resolve_running_indicator_max_main(limState,
            anim_sync::make_running_indicator_limit_key(48, 4, 0.0f, 1.25f, 192u, static_cast<uint32_t>(TaskbarEdge::Left)), -1.0) < 0.0);
        CHECK(anim_sync::resolve_running_indicator_max_main(limState,
            anim_sync::make_running_indicator_limit_key(48, 4, 0.0f, 1.0f, 144u, static_cast<uint32_t>(TaskbarEdge::Left)), -1.0) < 0.0);
        CHECK(anim_sync::resolve_running_indicator_max_main(limState,
            anim_sync::make_running_indicator_limit_key(48, 4, 0.0f, 1.0f, 192u, static_cast<uint32_t>(TaskbarEdge::Bottom)), -1.0) < 0.0);
    }

    // 4. P0-A3: Cross-axis Clock protection (FITCHECK viol=0 on all 4 edges 100%-250% DPI Airy) + TrayChevron/group 4 mappings.
    {
        // Mapping consistency fixes (GA-08):
        LayoutGeometryParams mappingLayout = make_default_layout(LayoutMode::Islands);
        CHECK(&RgnCalculator::style_for_kind(mappingLayout, TaskbarElementKind::TrayChevron) == &mappingLayout.trayArea);
        CHECK(&RgnCalculator::style_for_group(mappingLayout, 4u) == &mappingLayout.notificationArea);
        CHECK(&RgnCalculator::style_for_group(mappingLayout, 3u) == &mappingLayout.trayArea);

        // Asymmetric Clock chord test: farCross = 40 vs halfContentCross = 28.5 on vertical 96px bar.
        LayoutCalcInput asymIn{};
        asymIn.monitorIndex = 2003u;
        asymIn.edge = TaskbarEdge::Left;
        asymIn.dpi = 192u;
        asymIn.widthPx = 96u;
        asymIn.heightPx = 2160u;
        asymIn.layout = make_default_layout(LayoutMode::Islands);
        asymIn.layout.outerMarginEdge = 8.0f; // Airy margin -> bandPx = 64 ([16..80])!
        asymIn.layout.capsuleCornerRadius = 16.0f;
        MeasuredElement asymClock{};
        asymClock.kind = TaskbarElementKind::Clock;
        asymClock.isText = true;
        asymClock.visible = true;
        asymClock.x = 6.0f;  asymClock.y = 2010.0f; asymClock.w = 84.0f; asymClock.h = 92.0f;
        asymClock.chrome  = Box{ 8.0f,  2012.0f, 80.0f, 88.0f };
        asymClock.content = Box{ 31.0f, 2020.0f, 57.0f, 72.0f }; // [31..88] -> farCross = 40 from 48, exceeds Airy band [16..80]!
        asymIn.elements = {
            { TaskbarElementKind::StartButton, 8.0f,   24.0f, 80.0f,  88.0f, true, false, false, Box{ 16.0f,   28.0f, 64.0f,  80.0f }, Box{ 24.0f,   44.0f, 48.0f, 48.0f } },
            { TaskbarElementKind::AppButton,   8.0f,  200.0f, 80.0f,  88.0f, true, false, true,  Box{ 16.0f,  204.0f, 64.0f,  80.0f }, Box{ 24.0f,  220.0f, 48.0f, 48.0f } },
            asymClock,
        };
        const ChromeFitPlan asymPlan = RgnCalculator::compute_chrome_fit_plan(asymIn);
        const auto [symLo, symHi] = RgnCalculator::compute_protected_main_span(asymClock, asymIn.layout, asymPlan, true);
        const auto [asymLo, asymHi] = RgnCalculator::compute_protected_main_span(asymClock, asymIn.layout, asymPlan, true, 48.0f, 40.0f);
        CHECK((asymHi - asymLo) > (symHi - symLo)); // Asymmetric farCross=40 requires wider chord guard than symmetric 28.5!

        // FITCHECK viol=0 across all 4 edges at 100%, 150%, 200%, 250% DPI with Airy margin!
        const TaskbarEdge allEdges[4] = { TaskbarEdge::Left, TaskbarEdge::Right, TaskbarEdge::Top, TaskbarEdge::Bottom };
        const uint32_t allDpis[4] = { 96u, 144u, 192u, 240u };
        const LayoutMode allModes[3] = { LayoutMode::Islands, LayoutMode::ChromebookPill, LayoutMode::IndividualElements };
        for (TaskbarEdge edge : allEdges) {
            const bool vert = RgnCalculator::is_vertical_edge(edge);
            for (uint32_t dpi : allDpis) {
                const float s = static_cast<float>(dpi) / 96.0f;
                const uint32_t crossPx = static_cast<uint32_t>(std::lround(48.0f * s));
                const uint32_t mainPx = static_cast<uint32_t>(std::lround(1080.0f * s));
                for (LayoutMode mode : allModes) {
                    LayoutCalcInput in{};
                    in.monitorIndex = 2010u;
                    in.edge = edge;
                    in.dpi = dpi;
                    in.widthPx = vert ? crossPx : mainPx;
                    in.heightPx = vert ? mainPx : crossPx;
                    in.layout = make_default_layout(mode);
                    in.layout.outerMarginEdge = 8.0f; // Airy margin
                    in.layout.capsuleCornerRadius = 16.0f;

                    auto make_el = [&](TaskbarElementKind kind, bool isText, float mainStart, float mainLen,
                                       float cStart, float cLen, float chStart, float chLen) {
                        MeasuredElement e{};
                        e.kind = kind;
                        e.isText = isText;
                        e.visible = true;
                        if (vert) {
                            e.x = 0.0f; e.y = mainStart; e.w = static_cast<float>(crossPx); e.h = mainLen;
                            e.chrome  = Box{ chStart, mainStart + 2.0f * s, chLen, mainLen - 4.0f * s };
                            e.content = Box{ cStart,  mainStart + 4.0f * s, cLen,  mainLen - 8.0f * s };
                        } else {
                            e.x = mainStart; e.y = 0.0f; e.w = mainLen; e.h = static_cast<float>(crossPx);
                            e.chrome  = Box{ mainStart + 2.0f * s, chStart, mainLen - 4.0f * s, chLen };
                            e.content = Box{ mainStart + 4.0f * s, cStart,  mainLen - 8.0f * s, cLen };
                        }
                        return e;
                    };

                    in.elements = {
                        make_el(TaskbarElementKind::StartButton, false,  16.0f * s, 44.0f * s, 12.0f * s, 24.0f * s, 8.0f * s, 32.0f * s),
                        make_el(TaskbarElementKind::AppButton,   false, 120.0f * s, 44.0f * s, 12.0f * s, 24.0f * s, 8.0f * s, 32.0f * s),
                        make_el(TaskbarElementKind::TrayChevron, false, 900.0f * s, 32.0f * s, 14.0f * s, 20.0f * s, 10.0f * s, 28.0f * s),
                        // Asymmetric Clock sticking past Airy band ([15.5*s .. 44*s] -> farCross = 20*s vs 14.25*s)
                        // with fitted tray chrome (width 30*s <= Airy band 32*s, shifted off-center [12*s .. 42*s]).
                        make_el(TaskbarElementKind::Clock,       true,  960.0f * s, 64.0f * s, 15.5f * s, 28.5f * s, 12.0f * s, 30.0f * s),
                    };

                    const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
                    CHECK(frame.shapeCount > 0u);
                    // Verify Clock content & chrome are inside their covering shape with FITCHECK viol == 0!
                    const MeasuredElement& clk = in.elements.back();
                    bool clockCovered = false;
                    for (uint32_t si = 0; si < frame.shapeCount; ++si) {
                        const auto& sh = frame.shapes[si];
                        const anim_sync::RectF sr{ sh.x, sh.y, sh.w, sh.h };
                        if (anim_sync::fitcheck_box_within_shape(
                                anim_sync::RectF{ clk.content.x, clk.content.y, clk.content.w, clk.content.h },
                                sr, 1.0f, s) &&
                            anim_sync::fitcheck_box_within_shape(
                                anim_sync::RectF{ clk.chrome.x, clk.chrome.y, clk.chrome.w, clk.chrome.h },
                                sr, 1.5f, s)) {
                            clockCovered = true;
                            break;
                        }
                    }
                    CHECK(clockCovered);
                }
            }
        }
    }

    // 5. P0-C4: MotionSampler Remove restoration, zero reversal overshoot, 3 distinct profiles, T1 implicit disable.
    {
        const uint64_t hz = 1000ull;
        const uint64_t t0 = 5000ull;

        // 5a. submit_native preserves Remove records and element deltas (no snap on close!).
        {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 2020u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = kFluidIslandMs; h.count = 2u; h.transitionId = 101u;
            h.flags = motion_profile_plan_flags(MotionProfile::Fluid);
            h.startQpc = t0;
            RoundlyMotionPlanRecord recs[2]{};
            recs[0].token = 1u;
            recs[0].role = static_cast<uint32_t>(MotionRole::AppButton);
            recs[0].action = static_cast<uint32_t>(MotionAction::Move);
            recs[0].from = { 10.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            recs[0].to   = { 50.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            recs[1].token = 2u;
            recs[1].role = static_cast<uint32_t>(MotionRole::AppButton);
            recs[1].action = static_cast<uint32_t>(MotionAction::Remove);
            recs[1].from = { 100.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, kShapeFlagElement };
            recs[1].to   = motion_shape_scaled_about_center(recs[1].from, 0.94f);
            CHECK(sm.submit_native(h, recs, t0, hz));
            const MotionSample mid = sm.sample(t0 + 25ull);
            CHECK(mid.count == 2u);
            CHECK(mid.shapes[0].shape.x > 12.0f && mid.shapes[0].shape.x < 48.0f); // element delta preserved!
            CHECK(mid.shapes[1].action == static_cast<uint32_t>(MotionAction::Remove));
            CHECK(mid.shapes[1].presence > 0.05f && mid.shapes[1].presence < 0.95f); // Remove smoothly animates out!
            const MotionSample done = sm.sample(t0 + 250ull);
            CHECK(done.shapes[1].presence <= 0.001f);
        }

        // 5b. Rapid open -> close reversal has <= 0.5 px overshoot (fixes +16.6 px bulge!).
        for (MotionProfile prof : { MotionProfile::Fluid, MotionProfile::Calm }) {
            MotionSampler sm;
            RoundlyMotionPlanHeader h{};
            h.monitorKey = 2021u; h.epoch = 1u; h.generation = 1u;
            h.durationMs = (prof == MotionProfile::Calm) ? kCalmIslandMs : kFluidIslandMs;
            h.count = 1u; h.transitionId = 201u;
            h.flags = motion_profile_plan_flags(prof);
            h.startQpc = t0;
            RoundlyMotionPlanRecord r{};
            r.token = 99u;
            r.role = static_cast<uint32_t>(MotionRole::Background);
            r.action = static_cast<uint32_t>(MotionAction::Morph);
            r.from = { 10.0f, 4.0f, 200.0f, 48.0f, 24.0f, 2.0f, 2u, kShapeFlagIsland };
            r.to   = { 10.0f, 4.0f, 340.0f, 48.0f, 24.0f, 2.0f, 2u, kShapeFlagIsland };
            CHECK(sm.submit_native(h, &r, t0, hz));

            // Sample at peak expansion velocity (+20ms), then immediately reverse back to w = 200!
            const float turnaroundW = sm.sample(t0 + 20ull).shapes[0].shape.w;
            CHECK(turnaroundW > 220.0f && turnaroundW < 330.0f);
            h.generation = 2u;
            h.transitionId = 202u;
            h.startQpc = t0 + 20ull;
            r.from = r.to;
            r.to = { 10.0f, 4.0f, 200.0f, 48.0f, 24.0f, 2.0f, 2u, kShapeFlagIsland };
            CHECK(sm.submit_native(h, &r, t0 + 20ull, hz));

            float maxOvershootPx = 0.0f;
            float minUndershootPx = 0.0f;
            for (uint64_t dt = 0; dt <= 300; ++dt) {
                const float w = sm.sample(t0 + 20ull + dt).shapes[0].shape.w;
                if (w > turnaroundW) maxOvershootPx = (std::max)(maxOvershootPx, w - turnaroundW);
                if (w < 200.0f) minUndershootPx = (std::max)(minUndershootPx, 200.0f - w);
            }
            CHECK(maxOvershootPx <= 0.5f);
            CHECK(minUndershootPx <= 0.5f);
        }

        // 5c. Fluid vs Calm vs Instant produce 3 genuinely distinct trajectories in submit_native!
        {
            auto run_profile = [&](MotionProfile prof, uint64_t sampleOffsetMs, bool& outActive) -> float {
                MotionSampler sm;
                RoundlyMotionPlanHeader h{};
                h.monitorKey = 2022u; h.epoch = 1u; h.generation = 1u;
                h.durationMs = kFluidIslandMs; h.count = 1u; h.transitionId = 301u;
                h.flags = motion_profile_plan_flags(prof);
                h.startQpc = t0;
                RoundlyMotionPlanRecord r{};
                r.token = 77u;
                r.role = static_cast<uint32_t>(MotionRole::Background);
                r.action = static_cast<uint32_t>(MotionAction::Morph);
                r.from = { 10.0f, 4.0f, 100.0f, 48.0f, 24.0f, 2.0f, 2u, kShapeFlagIsland };
                r.to   = { 10.0f, 4.0f, 300.0f, 48.0f, 24.0f, 2.0f, 2u, kShapeFlagIsland };
                CHECK(sm.submit_native(h, &r, t0, hz));
                outActive = sm.active(t0 + sampleOffsetMs);
                return sm.sample(t0 + sampleOffsetMs).shapes[0].shape.w;
            };
            bool activeFluid = false, activeCalm = false, activeInstant = false;
            const float wFluid = run_profile(MotionProfile::Fluid, 40ull, activeFluid);
            const float wCalm = run_profile(MotionProfile::Calm, 40ull, activeCalm);
            const float wInstant = run_profile(MotionProfile::Instant, 0ull, activeInstant);
            CHECK(!activeInstant && std::fabs(wInstant - 300.0f) < 0.01f); // Instant: 0ms snap
            CHECK(activeCalm && activeFluid);
            CHECK(wFluid > 110.0f && wFluid < 280.0f);
            CHECK(wCalm > wFluid + 15.0f && wCalm < 299.0f); // Calm (~110ms) noticeably brisker than Fluid (~165ms)!
        }

        // 5d. GA-02 P1-4: PersistentGlassVisualTree disables 200ms implicit animations when
        // frame-by-frame motion sampling drives T1 local shape states.
        {
            auto dqCtrl = winrt::Windows::System::DispatcherQueueController::CreateOnDedicatedThread();
            auto dq = dqCtrl.DispatcherQueue();
            HANDLE doneEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            bool okStaticImplicit = false;
            bool okFrameDrivenDisabled = false;
            dq.TryEnqueue([&]() {
                try {
                    wuc::Compositor comp;
                    PersistentGlassVisualTree tree;
                    if (tree.ensure_initialized(comp)) {
                        VisualUpdateParams vp{};
                        vp.widthDips = 400.0f;
                        vp.heightDips = 48.0f;
                        vp.dpiScale = 1.0f;
                        vp.animationsEnabled = true;
                        vp.clipEnabled = true;
                        vp.clipRects = { SquircleRect{ 10.0f, 4.0f, 200.0f, 40.0f, 20.0f, 2.0f } };
                        vp.useLocalShapeStates = false;
                        tree.update(vp, 1000ull);
                        okStaticImplicit = (tree.root_visual().ImplicitAnimations() != nullptr);

                        // Enable frame-driven local shape states -> 200ms implicit animations MUST detach!
                        vp.useLocalShapeStates = true;
                        vp.localShapeStates = { T1LocalShapeState{ 0.6f, 0.97f, 0.0f, 0.0f, true } };
                        tree.update(vp, 1016ull);
                        okFrameDrivenDisabled = (tree.root_visual().ImplicitAnimations() == nullptr);
                        tree.reset();
                    }
                } catch (...) {
                }
                SetEvent(doneEvt);
            });
            WaitForSingleObject(doneEvt, 5000);
            CloseHandle(doneEvt);
            dqCtrl.ShutdownQueueAsync().get();
            CHECK(okStaticImplicit);
            CHECK(okFrameDrivenDisabled);
        }
    }
}

void test_ga3b_autohide_multimon_dpi_and_perf() {
    std::printf("[TEST] GA-3B: Auto-Hide 2px strip, mixed-DPI gating, multimon isolation, O(N) XamlTreeIndex & precompiled SelectorEngine...\n");

    // 1. Extended LastAppliedHrgnKey invalidation on every attribute even when mode/winW/winH are unchanged.
    {
        LastAppliedHrgnKey base{};
        base.mode = static_cast<uint32_t>(LayoutMode::Islands);
        base.winW = 1920u;
        base.winH = 48u;
        base.autoHideActive = false;
        base.autoHideTucked = false;
        base.edge = TaskbarEdge::Bottom;
        base.dpiScale = 1.0f;
        base.clickThroughBetweenIslands = 1u;
        base.clickThroughBetweenIcons = 0u;
        base.fittsEdgeExtend = 1u;

        LastAppliedHrgnKey same = base;
        CHECK(same == base);

        LastAppliedHrgnKey diffAutoHide = base;
        diffAutoHide.autoHideActive = true;
        CHECK(diffAutoHide != base);

        LastAppliedHrgnKey diffTucked = base;
        diffTucked.autoHideTucked = true;
        CHECK(diffTucked != base);

        LastAppliedHrgnKey diffEdge = base;
        diffEdge.edge = TaskbarEdge::Top;
        CHECK(diffEdge != base);

        LastAppliedHrgnKey diffDpi = base;
        diffDpi.dpiScale = 1.5f;
        CHECK(diffDpi != base);

        LastAppliedHrgnKey diffIcons = base;
        diffIcons.clickThroughBetweenIcons = 1u;
        CHECK(diffIcons != base);

        LastAppliedHrgnKey diffFitts = base;
        diffFitts.fittsEdgeExtend = 0u;
        CHECK(diffFitts != base);
    }

    // 2. Auto-Hide tucked detection on all 4 edges + full HRGN restore & envelope cancellation.
    {
        const RECT mon{ 0, 0, 1920, 1080 };
        // Bottom edge
        CHECK(!tap_is_autohide_taskbar_tucked(false, TaskbarEdge::Bottom, RECT{ 0, 1078, 1920, 1126 }, mon));
        CHECK(!tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Bottom, RECT{ 0, 1032, 1920, 1080 }, mon));
        CHECK(tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Bottom, RECT{ 0, 1078, 1920, 1126 }, mon));
        CHECK(tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Bottom, RECT{ 0, 1076, 1920, 1080 }, mon));
        // Top edge
        CHECK(!tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Top, RECT{ 0, 0, 1920, 48 }, mon));
        CHECK(tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Top, RECT{ 0, -46, 1920, 2 }, mon));
        // Left edge
        CHECK(!tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Left, RECT{ 0, 0, 48, 1080 }, mon));
        CHECK(tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Left, RECT{ -46, 0, 2, 1080 }, mon));
        // Right edge
        CHECK(!tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Right, RECT{ 1872, 0, 1920, 1080 }, mon));
        CHECK(tap_is_autohide_taskbar_tucked(true, TaskbarEdge::Right, RECT{ 1918, 0, 1966, 1080 }, mon));

        // Real Win32 window test: apply floating custom HRGN + active shrink envelope,
        // then tuck Auto-Hide -> restores full HRGN (nullptr -> GetWindowRgn == ERROR) & clears envelope!
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        const std::wstring cls = L"RoundlyGA3BAutoHideTest_" + std::to_wstring(GetTickCount64());
        wc.lpszClassName = cls.c_str();
        ATOM atom = RegisterClassExW(&wc);
        HWND hwnd = CreateWindowExW(0, cls.c_str(), L"", WS_POPUP, 0, 0, 400, 48, nullptr, nullptr, wc.hInstance, nullptr);
        CHECK(hwnd != nullptr);
        if (hwnd) {
            HwndRgnDeduplicator dedup;
            HrgnTransitionEnvelope env;
            TapDockedRegionGuard guard;

            // Step 1: large floating region -> smaller floating region arms envelope hold.
            RgnResult bigRgn;
            bigRgn.useCustomRgn = true;
            bigRgn.hrgn = CreateRectRgn(10, 4, 380, 44);
            bigRgn.rgnRects.push_back(RECT{ 10, 4, 380, 44 });
            env.resolve(hwnd, bigRgn, LayoutMode::Islands, 400u, 48u, false, true, 165u, 1000ull);
            CHECK(dedup.apply_rgn(hwnd, bigRgn));

            RgnResult smallRgn;
            smallRgn.useCustomRgn = true;
            smallRgn.hrgn = CreateRectRgn(100, 4, 240, 44);
            smallRgn.rgnRects.push_back(RECT{ 100, 4, 240, 44 });
            const auto dec = env.resolve(hwnd, smallRgn, LayoutMode::Islands, 400u, 48u, false, true, 165u, 1020ull);
            CHECK(dec.holdingEnvelope && env.is_holding(hwnd));
            CHECK(dedup.apply_rgn(hwnd, smallRgn));

            HRGN checkBefore = CreateRectRgn(0, 0, 0, 0);
            CHECK(GetWindowRgn(hwnd, checkBefore) != ERROR);
            DeleteObject(checkBefore);

            // Step 2: taskbar tucks in Auto-Hide -> restores nullptr HRGN and cancels envelope!
            bool applied = false;
            CHECK(tap_apply_autohide_tucked_rgn(dedup, env, guard, hwnd, true, &applied));
            CHECK(applied);
            CHECK(!env.is_holding(hwnd));
            HRGN checkAfter = CreateRectRgn(0, 0, 0, 0);
            CHECK(GetWindowRgn(hwnd, checkAfter) == ERROR); // nullptr full window region restored
            DeleteObject(checkAfter);

            // Step 3: untuck restores floating mode cleanly.
            CHECK(guard.apply(dedup, hwnd, false));
            RgnResult revealedRgn;
            revealedRgn.useCustomRgn = true;
            revealedRgn.hrgn = CreateRectRgn(50, 4, 350, 44);
            revealedRgn.rgnRects.push_back(RECT{ 50, 4, 350, 44 });
            CHECK(dedup.apply_rgn(hwnd, revealedRgn));
            HRGN checkRevealed = CreateRectRgn(0, 0, 0, 0);
            CHECK(GetWindowRgn(hwnd, checkRevealed) != ERROR);
            DeleteObject(checkRevealed);

            dedup.restore_all();
            DestroyWindow(hwnd);
        }
        if (atom != 0) UnregisterClassW(cls.c_str(), wc.hInstance);
    }

    // 3. Mixed-DPI mismatch deferral + settle refresh schedule survives active 8 ms burst tick.
    {
        CHECK(tap_xaml_dpi_scale_mismatched(1.0, 1.5f));
        CHECK(tap_xaml_dpi_scale_mismatched(1.25, 2.0f));
        CHECK(tap_xaml_dpi_scale_mismatched(1.5, 2.5f));
        CHECK(!tap_xaml_dpi_scale_mismatched(1.0, 1.0f));
        CHECK(!tap_xaml_dpi_scale_mismatched(1.25, 1.25f));
        CHECK(!tap_xaml_dpi_scale_mismatched(1.5, 1.5f));
        CHECK(!tap_xaml_dpi_scale_mismatched(2.0, 2.0f));
        CHECK(!tap_xaml_dpi_scale_mismatched(2.5, 2.5f));
        CHECK(!tap_xaml_dpi_scale_mismatched(1.505, 1.5f));

        TapRefreshScheduleState sched;
        // 8 ms burst tick armed at t=1000 -> due at 1008.
        CHECK(sched.request_refresh(1000ull, 8u));
        // WM_DPICHANGED arrives at t=1002 and requests 60 ms settle (due at 1062).
        // Must NOT postpone the 8 ms burst tick (returns false), but remembers settleDueTick=1062!
        CHECK(!sched.request_settle(1002ull, kTapDpiDisplaySettleDelayMs));
        // Burst tick fires at t=1008 -> reports 54 ms remaining for guaranteed settle pass!
        const uint32_t rem = sched.on_timer_fired(1008ull);
        CHECK(rem == 54u);
        CHECK(sched.request_refresh(1008ull, rem));
        // Settle tick fires at t=1062 -> settle complete (returns 0).
        CHECK(sched.on_timer_fired(1062ull) == 0u);
    }

    // 4. Duplicate monitorKey prioritizes Shell_TrayWnd + offscreen rect rejection.
    {
        const RECT primaryMon{ 0, 0, 1920, 1080 };
        const RECT validBar{ 0, 1032, 1920, 1080 };
        const RECT dyingOffscreenBar{ -32000, -32000, -30080, -31952 };
        const RECT unpluggedMon2Bar{ 1920, 1032, 3840, 1080 };
        CHECK(tap_window_rect_intersects_monitor(validBar, primaryMon));
        CHECK(!tap_window_rect_intersects_monitor(dyingOffscreenBar, primaryMon));
        CHECK(!tap_window_rect_intersects_monitor(unpluggedMon2Bar, primaryMon));

        const uint32_t monPrimary = 0x11111111u;
        const uint32_t monSecondary = 0x22222222u;
        const std::vector<TapRootMonitorCandidate> cands = {
            { 10u, monPrimary, false },    // dying secondary colliding with primary's monitorKey
            { 20u, monPrimary, true },     // real Shell_TrayWnd (primary) -> MUST win!
            { 30u, 0u, false },            // offscreen root with monitorKey == 0 -> dropped!
            { 40u, monSecondary, false },  // valid secondary monitor
            { 50u, monSecondary, false }   // duplicate secondary -> lower rootHandle (40) wins
        };
        const auto winners = tap_select_unique_monitor_roots(cands);
        CHECK(winners.size() == 2u);
        CHECK(winners[0] == 20u); // Shell_TrayWnd first
        CHECK(winners[1] == 40u); // deterministic secondary winner
    }

    // 5. bind_pending_external_surfaces filters strictly by monitorKey + Reset/removal cleanup + UI drain cap.
    {
        CHECK(tap_surface_drain_wait_ms(true, true) == 750u);
        CHECK(tap_surface_drain_wait_ms_for_thread(true, true, true) == kTapUiThreadDrainCapMs);
        CHECK(tap_surface_drain_wait_ms_for_thread(true, true, false) == 750u);
        CHECK(tap_surface_drain_wait_ms_for_thread(false, true, true) == 0u);

        winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
        if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
            DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
            HRESULT hrDqc = CreateDispatcherQueueController(
                dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
            CHECK(SUCCEEDED(hrDqc) && dqc != nullptr);
        }
        wuc::Compositor comp;
        auto site = std::make_unique<RoundlyTapSite>();
        site->m_daemonPid = GetCurrentProcessId();
        const uint32_t monA = 0xAAAA0001u;
        const uint32_t monB = 0xBBBB0002u;

        HANDLE hSurfA = create_dcomp_surface_handle_for_test();
        HANDLE hSurfB = create_dcomp_surface_handle_for_test();
        CHECK(hSurfA != nullptr);
        CHECK(hSurfB != nullptr);
        if (hSurfA && hSurfB) {
            const auto tA = make_v2_transfer_payload(801ull, monA, 1ull, 1ull,
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hSurfA)), 1920u, 48u);
            const auto tB = make_v2_transfer_payload(801ull, monB, 1ull, 2ull,
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hSurfB)), 2560u, 48u);
            RoundlyIpcHeader respH{};
            std::vector<uint8_t> respP;
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                &tA, sizeof(tA), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));
            CHECK(send_site_ipc_message(*site, RoundlyIpcMsgType::TransferSurfaceV2,
                &tB, sizeof(tB), respH, respP, GetCurrentProcessId()));
            CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

            // Bind ONLY monA -> monA binds cleanly while monB MUST stay pending and unbound!
            site->bind_pending_external_surfaces(comp, monA, false);
            CHECK(site->get_bound_surface_for_monitor(monA, false) != nullptr);
            CHECK(site->get_bound_surface_for_monitor(monB, false) == nullptr);
            {
                std::lock_guard<std::mutex> slock(site->m_surfaceMutex);
                CHECK(site->m_pendingSurfacesByMonitor.find(monA) == site->m_pendingSurfacesByMonitor.end());
                CHECK(site->m_pendingSurfacesByMonitor.find(monB) != site->m_pendingSurfacesByMonitor.end());
            }

            // Now bind monB -> monB binds cleanly and pending map is drained.
            site->bind_pending_external_surfaces(comp, monB, false);
            CHECK(site->get_bound_surface_for_monitor(monB, false) != nullptr);
            {
                std::lock_guard<std::mutex> slock(site->m_surfaceMutex);
                CHECK(site->m_pendingSurfacesByMonitor.empty());
            }
        }

        // Test cleanup_removed_monitor_state_ui + apply_reset_on_ui_thread cleanup.
        {
            std::lock_guard<std::mutex> olock(site->m_outboundMutex);
            RoundlyLayoutFrame lfA{}; lfA.monitorIndex = monA;
            RoundlyLayoutFrame lfB{}; lfB.monitorIndex = monB;
            site->m_lastSentLayoutsByMonitor[monA] = lfA;
            site->m_lastSentLayoutsByMonitor[monB] = lfB;
        }
        {
            std::lock_guard<std::mutex> alock(site->m_appearanceMutex);
            RoundlyMonitorAppearancePayload apA{};
            apA.version = kAppearancePayloadVersion;
            apA.sizeBytes = sizeof(apA);
            apA.daemonEpoch = 10u;
            apA.serial = 5u;
            apA.analysis.monitorKey = monA;
            site->m_appearanceCache.offer(apA);
            RoundlyMonitorAppearancePayload apB = apA;
            apB.serial = 6u;
            apB.analysis.monitorKey = monB;
            site->m_appearanceCache.offer(apB);
        }
        site->cleanup_removed_monitor_state_ui(monB);
        {
            std::lock_guard<std::mutex> olock(site->m_outboundMutex);
            std::lock_guard<std::mutex> slock(site->m_surfaceMutex);
            CHECK(site->m_lastSentLayoutsByMonitor.count(monA) == 1u);
            CHECK(site->m_lastSentLayoutsByMonitor.count(monB) == 0u);
            CHECK(site->m_boundSurfacesByMonitor.count(monA) == 1u);
            CHECK(site->m_boundSurfacesByMonitor.count(monB) == 0u);
        }
        site->apply_reset_on_ui_thread();
        {
            std::lock_guard<std::mutex> olock(site->m_outboundMutex);
            std::lock_guard<std::mutex> slock(site->m_surfaceMutex);
            std::lock_guard<std::mutex> alock(site->m_appearanceMutex);
            CHECK(site->m_lastSentLayoutsByMonitor.empty());
            CHECK(site->m_boundSurfacesByMonitor.empty());
            CHECK(site->m_appearanceCache.payload_count() == 0u);
        }
    }

    // 6. XamlTreeIndex O(N) reverse-index descendant_handles parity + precompiled SelectorEngine parity.
    {
        XamlTreeIndex tree;
        // Build a 300-node multi-root tree with deep chain, reparenting, removal, and cycle.
        tree.upsert(XamlNodeInfo{ 1u, 0u, L"Taskbar.TaskbarFrame", L"TaskbarFrame", L"", L"", true });
        tree.upsert(XamlNodeInfo{ 2u, 1u, L"Grid", L"RootGrid", L"", L"", true });
        tree.upsert(XamlNodeInfo{ 3u, 2u, L"ItemsRepeater", L"TaskbarFrameRepeater", L"", L"", true });
        for (uint64_t i = 10u; i < 210u; ++i) {
            tree.upsert(XamlNodeInfo{ i, 3u, L"Taskbar.TaskListButton", L"", L"Appid:TestApp" + std::to_wstring(i), L"", true });
        }
        // Second unrelated root
        tree.upsert(XamlNodeInfo{ 1000u, 0u, L"SystemTray.SystemTrayFrame", L"", L"", L"", true });
        tree.upsert(XamlNodeInfo{ 1001u, 1000u, L"Border", L"BackgroundBorder", L"", L"", true });

        auto descRoot1 = tree.descendant_handles(1u);
        CHECK(descRoot1.size() == 202u); // 2, 3, and 10..209
        auto descRoot2 = tree.descendant_handles(1000u);
        CHECK(descRoot2.size() == 1u && descRoot2[0] == 1001u);

        // Reparent node 10 from 3 -> 1000 and verify both subtrees update cleanly.
        tree.upsert(XamlNodeInfo{ 10u, 1000u, L"Taskbar.TaskListButton", L"", L"Appid:Moved", L"", true });
        CHECK(tree.descendant_handles(1u).size() == 201u);
        CHECK(tree.descendant_handles(1000u).size() == 2u);

        // Remove intermediate node 3 -> its children are detached from root 1 until 3 is re-added.
        tree.remove(3u);
        CHECK(tree.descendant_handles(1u).size() == 1u); // only node 2
        tree.upsert(XamlNodeInfo{ 3u, 2u, L"ItemsRepeater", L"TaskbarFrameRepeater", L"", L"", true });
        CHECK(tree.descendant_handles(1u).size() == 201u); // all 199 children reconnected!

        // Cycle safety: 500 -> 501 -> 500 must terminate cleanly without infinite loop.
        tree.upsert(XamlNodeInfo{ 500u, 501u, L"Grid", L"", L"", L"", true });
        tree.upsert(XamlNodeInfo{ 501u, 500u, L"Grid", L"", L"", L"", true });
        auto cyc = tree.descendant_handles(500u);
        CHECK(cyc.size() == 1u && cyc[0] == 501u);

        // Precompiled SelectorEngine exact parity with classify_node_with_profile.
        const RoundlySelectorProfile rawProfile = SelectorEngine::make_builtin_default_profile();
        const CompiledSelectorProfile compiled = SelectorEngine::compile_profile(rawProfile);
        CHECK(compiled.rules.size() == rawProfile.ruleCount);
        for (const auto& [h, node] : tree.nodes()) {
            (void)h;
            const TaskbarNodeRole r1 = SelectorEngine::classify_node_with_profile(node, tree, rawProfile);
            const TaskbarNodeRole r2 = SelectorEngine::classify_node_with_compiled_profile(node, tree, compiled);
            const TaskbarNodeRole r3 = SelectorEngine::classify_node(node, tree);
            CHECK(r1 == r2);
            CHECK(r2 == r3);
        }
        CHECK(SelectorEngine::classify_node_with_compiled_profile(*tree.find(1u), tree, compiled) == TaskbarNodeRole::TaskbarFrame);
        CHECK(SelectorEngine::classify_node_with_compiled_profile(*tree.find(2u), tree, compiled) == TaskbarNodeRole::RootGrid);
        CHECK(SelectorEngine::classify_node_with_compiled_profile(*tree.find(3u), tree, compiled) == TaskbarNodeRole::ItemsRepeater);
        CHECK(SelectorEngine::classify_node_with_compiled_profile(*tree.find(11u), tree, compiled) == TaskbarNodeRole::AppButton);
        CHECK(SelectorEngine::classify_node_with_compiled_profile(*tree.find(1001u), tree, compiled) == TaskbarNodeRole::TrayButtonBackground);
    }
}

void test_track_f1_pip_corridor_and_layout_hygiene() {
    std::printf("--- test_track_f1_pip_corridor_and_layout_hygiene (P0-P2 Track F1) ---\n");

    // 1. P0 RunningIndicator corridor centering: 200% DPI vertical taskbar tight 4 DIP corridor
    //    (glass edge 16 px, icon edge 24 px, native 6 px) -> thinned 4 px centered at [18..22],
    //    strictly inside glass edge and before icon, ZERO rollback.
    {
        const float dpi = 2.0f;
        const auto pl = anim_sync::resolve_running_indicator_corridor(
            /*ideal*/ 17, /*lower*/ 19, /*shapeEdge*/ 16.0f, /*iconEdge*/ 24.0f,
            /*nativeThick*/ 6, dpi, /*hasIcon*/ true);
        CHECK(!pl.impossibleOverlap);
        CHECK(pl.reducedThick);
        CHECK(pl.thickPx >= 3 && pl.thickPx <= 4);
        CHECK(pl.thickPx == 4);
        CHECK(pl.targetPx == 18);
        CHECK(pl.targetPx >= 16 + 2);                  // strictly inside glass rim
        CHECK(pl.targetPx + pl.thickPx <= 24 - 2);     // clean gap before icon

        // Same corridor geometry across all 4 shapes/edges uses the identical edge-relative
        // helper: Islands/Capsule (band edge 16) and Circles (fitted circle edge 16).
        for (int edge = 0; edge < 4; ++edge) {
            const auto e = anim_sync::resolve_running_indicator_corridor(
                17, 19, 16.0f, 24.0f, 6, dpi, true);
            CHECK(!e.impossibleOverlap && e.thickPx == 4 && e.targetPx == 18);
        }

        // Rollback ONLY when corridor < 3 px; 3 px corridor still places without rollback.
        const auto tooTight = anim_sync::resolve_running_indicator_corridor(
            17, 19, 16.0f, 18.5f, 6, dpi, true);
        CHECK(tooTight.impossibleOverlap);
        const auto corridor3 = anim_sync::resolve_running_indicator_corridor(
            17, 19, 16.0f, 19.5f, 6, dpi, true);
        CHECK(!corridor3.impossibleOverlap);

        // 100% DPI tight corridor (8..12 px, native 3 px): thins to 2 px and centers at 9 px.
        const auto p100 = anim_sync::resolve_running_indicator_corridor(
            10, 11, 8.0f, 12.0f, 3, 1.0f, true);
        CHECK(!p100.impossibleOverlap);
        CHECK(p100.reducedThick && p100.thickPx == 2 && p100.targetPx == 9);
        CHECK(p100.targetPx >= 8 + 1 && p100.targetPx + p100.thickPx <= 12 - 1);

        // Wide Docked corridor keeps native thickness near ideal, clamped inside corridor.
        const auto wide = anim_sync::resolve_running_indicator_corridor(
            /*ideal*/ 7, /*lower*/ 3, /*shapeEdge*/ 0.0f, /*iconEdge*/ 24.0f,
            /*nativeThick*/ 6, dpi, true);
        CHECK(!wide.impossibleOverlap && !wide.reducedThick && wide.thickPx == 6);
        CHECK(wide.targetPx >= 3 && wide.targetPx <= 24 - 3 - 6);

        // No settled icon -> legacy ideal/lower placement with native thickness.
        const auto noIcon = anim_sync::resolve_running_indicator_corridor(
            17, 19, 16.0f, 0.0f, 6, dpi, false);
        CHECK(!noIcon.impossibleOverlap && noIcon.thickPx == 6 && noIcon.targetPx == 19);
    }

    // 1b. P2-2 Circles chord MaxHeight clamp: 64 px circle, pill outer edge 2 px inside rim.
    //     Active 32 px pill must be clamped so all corners stay inside the circle arc.
    {
        const int circlePx = 64;
        const int fromCircle = 2;
        const int thick = 4;
        const int maxLen = anim_sync::compute_circle_pip_chord_len_px(
            circlePx, fromCircle, thick, 32, 2.0f);
        CHECK(maxLen < 32);
        CHECK(maxLen >= 4);
        CHECK(maxLen == 18);
        const float r = static_cast<float>(circlePx) * 0.5f;
        const float dx = r - static_cast<float>(fromCircle);
        const float half = static_cast<float>(maxLen) * 0.5f;
        const float cornerRadius = std::sqrt(dx * dx + half * half);
        CHECK(cornerRadius <= r); // strictly inside actual circle -> FITCHECK pip_circle passes
        // Short requested pill is preserved when it already fits.
        CHECK(anim_sync::compute_circle_pip_chord_len_px(circlePx, fromCircle, thick, 8, 2.0f) == 8);
        // Deeper placement (fromCircle 3) allows a longer chord.
        const int deeper = anim_sync::compute_circle_pip_chord_len_px(circlePx, 3, 3, 32, 2.0f);
        CHECK(deeper > maxLen && deeper <= 32);
        // 100% DPI 38 px circle chord remains valid.
        const int linuxMax = anim_sync::compute_circle_pip_chord_len_px(38, 2, 3, 16, 2.0f);
        CHECK(linuxMax >= 4 && linuxMax <= 16);
    }

    // 1c. Icon corridor validation freezes on cross-axis displacement > 3 DIP.
    {
        const anim_sync::RectF outer{ 4.0f, 200.0f, 88.0f, 88.0f };
        const anim_sync::RectF settledIcon{ 24.0f, 220.0f, 48.0f, 48.0f };
        const anim_sync::RectF crossShifted{ 4.0f, 220.0f, 48.0f, 48.0f }; // vertical cross x center 28 vs 48
        CHECK(anim_sync::is_icon_box_in_button_corridor(settledIcon, outer, 20.0f, 2.0f, true));
        CHECK(!anim_sync::is_icon_box_in_button_corridor(crossShifted, outer, 20.0f, 2.0f, true));
        // Horizontal edge: same icon is centered on cross-axis Y -> passes.
        CHECK(anim_sync::is_icon_box_in_button_corridor(settledIcon, outer, 20.0f, 2.0f, false));
    }

    // 2. P1-3 Vertical Balanced Islands 200% DPI 96x1800 (outerMarginEdge=5, islandGap=8):
    //    Start/Apps 13 px gap stays n=3 separate islands; asymmetric vertical Tray [8..80]
    //    is symmetrized around 48 px ([8..88], width 80, >= 4 px edge margins).
    {
        LayoutCalcInput in{};
        in.monitorIndex = 3001u;
        in.edge = TaskbarEdge::Left;
        in.dpi = 192u;
        in.widthPx = 96u;
        in.heightPx = 1800u;
        in.shadowExpandPx = kVisualBleedDips;
        in.layout = make_default_layout(LayoutMode::Islands); // outerMarginEdge=5, islandGap=8
        MeasuredElement st{};
        st.kind = TaskbarElementKind::StartButton;
        st.visible = true;
        st.x = 0.0f; st.y = 0.0f; st.w = 96.0f; st.h = 110.0f;
        st.chrome = { 0.0f, 0.0f, 96.0f, 110.0f };
        st.content = { 24.0f, 41.0f, 48.0f, 48.0f };
        MeasuredElement app{};
        app.kind = TaskbarElementKind::AppButton;
        app.visible = true;
        app.x = 0.0f; app.y = 123.0f; app.w = 96.0f; app.h = 88.0f; // 13.0 px slot gap
        app.chrome = { 0.0f, 123.0f, 96.0f, 88.0f };
        app.content = { 24.0f, 143.0f, 48.0f, 48.0f };
        MeasuredElement tray{};
        tray.kind = TaskbarElementKind::TrayArea;
        tray.visible = true;
        tray.x = 8.0f; tray.y = 1352.0f; tray.w = 72.0f; tray.h = 448.0f; // [8..80], center 44
        tray.chrome = { 8.0f, 1352.0f, 72.0f, 448.0f };
        tray.content = { 27.12f, 1370.0f, 40.0f, 400.0f };
        in.elements = { st, app, tray };
        const RoundlyLayoutFrame frame = RgnCalculator::compute_layout_frame(in);
        CHECK(frame.shapeCount == 3u);
        if (frame.shapeCount == 3u) {
            CHECK(frame.shapes[0].groupId == 1u);
            CHECK(frame.shapes[1].groupId == 2u);
            CHECK(frame.shapes[2].groupId == 3u);
            const float startAppGap = frame.shapes[1].y - (frame.shapes[0].y + frame.shapes[0].h);
            CHECK(startAppGap >= 10.0f); // 13 px native gap is NOT force-merged
            const RoundlyShapeRect& trayShape = frame.shapes[2];
            const float crossCenter = trayShape.x + trayShape.w * 0.5f;
            CHECK(std::fabs(crossCenter - 48.0f) <= 0.5f);
            CHECK(trayShape.w >= 80.0f - 0.5f);
            CHECK(trayShape.x >= 4.0f - 0.5f);                    // >= 2 DIP edge clamp
            CHECK(trayShape.x + trayShape.w <= 96.0f - 4.0f + 0.5f);
            // Equal breathing room around the asymmetric [8..80] tray box -> [8..88].
            CHECK(trayShape.x <= 8.0f + 0.5f);
            CHECK(trayShape.x + trayShape.w >= 80.0f - 0.5f);
            // Right margin past 27.12 content edge is >= 4 px and symmetric with the left.
            CHECK((trayShape.x + trayShape.w) - 27.12f >= 4.0f);
            CHECK(trayShape.x <= tray.content.x - 4.0f + 0.5f);
        }
    }

    // 3. P2-3 MotionPlan suppression: no-op From == To records and T0_Static/Instant clearing.
    {
        RoundlyMotionPlanRecord rec{};
        rec.token = 1u;
        rec.role = static_cast<uint32_t>(MotionRole::AppButton);
        rec.action = static_cast<uint32_t>(MotionAction::Move);
        rec.from = RoundlyShapeRect{ 10.0f, 6.0f, 36.0f, 36.0f, 18.0f, 2.0f, 2u, kShapeFlagElement };
        rec.to = rec.from;
        CHECK(motion_plan_records_are_static_noop({ rec }));
        rec.to.x = 10.1f; // delta < 0.25 px
        rec.to.cornerRadius = 18.2f;
        CHECK(motion_plan_records_are_static_noop({ rec }));
        rec.to.x = 14.0f; // real delta
        CHECK(!motion_plan_records_are_static_noop({ rec }));
        rec.to = rec.from;
        rec.action = static_cast<uint32_t>(MotionAction::Appear);
        CHECK(!motion_plan_records_are_static_noop({ rec }));
        rec.action = static_cast<uint32_t>(MotionAction::Remove);
        CHECK(!motion_plan_records_are_static_noop({ rec }));

        // Instant / T0_Static appearance clears pending and retry MotionPlans for the monitor.
        auto site = std::make_unique<RoundlyTapSite>();
        RoundlyMotionPlanHeader ph{};
        ph.monitorKey = 77u; ph.epoch = 1u; ph.generation = 1u;
        ph.durationMs = 160u; ph.count = 1u; ph.transitionId = 9u;
        RoundlyTapSite::PendingMotionPlan plan{};
        plan.header = ph;
        plan.records = { rec };
        RoundlyLayoutFrame lf{};
        site->m_pendingMotionPlans[77u] = plan;
        site->m_retryMotionPlans[77u] = plan;
        site->maybe_emit_motion_plan(
            77u, 0ull, 0ull, false, lf, {}, {}, false, false, false,
            MotionProfile::Instant, false);
        CHECK(site->m_pendingMotionPlans.count(77u) == 0u);
        CHECK(site->m_retryMotionPlans.count(77u) == 0u);
        site->m_pendingMotionPlans[77u] = plan;
        site->m_retryMotionPlans[77u] = plan;
        site->maybe_emit_motion_plan(
            77u, 0ull, 0ull, false, lf, {}, {}, false, false, false,
            MotionProfile::Fluid, true); // T0_Static / Solid appearance
        CHECK(site->m_pendingMotionPlans.count(77u) == 0u);
        CHECK(site->m_retryMotionPlans.count(77u) == 0u);
    }

    // 4. P2-4 Circles close: shrinking AppButton whose icon slides > 3.5 DIP off the
    //    cross-axis hides the decorative orb immediately while keeping structuralVisible.
    {
        anim_sync::DirectionalSlotGateInput in{};
        in.baseVisible = true;
        in.outerBox = anim_sync::RectF{ 0.0f, 400.0f, 96.0f, 88.0f };
        in.contentBox = anim_sync::RectF{ 24.0f, 418.0f, 48.0f, 48.0f };
        in.isAppButton = true;
        in.circlesMode = true;
        in.isVerticalEdge = true;
        in.dpiScale = 2.0f;
        in.peerAppMedianExtentPx = 88.0f;
        in.rawGlyph = anim_sync::GlyphVisibility::Visible;
        in.previous = anim_sync::SlotPresenceHistory{ 88.0f, true };
        const auto stable = anim_sync::evaluate_directional_slot_gate(in);
        CHECK(stable.direction == anim_sync::SlotMotionDirection::Stable);
        CHECK(stable.effectiveGlyph == anim_sync::GlyphVisibility::Visible);
        CHECK(stable.decorativeVisible);

        in.outerBox = anim_sync::RectF{ 0.0f, 400.0f, 96.0f, 84.0f }; // shrinking 88 -> 84 (not < 0.92x)
        in.contentBox = anim_sync::RectF{ 14.0f, 418.0f, 48.0f, 48.0f }; // cross center 38 vs 48 = 10 px > 7
        const auto sliding = anim_sync::evaluate_directional_slot_gate(in);
        CHECK(sliding.direction == anim_sync::SlotMotionDirection::Shrinking);
        CHECK(!sliding.collapsing); // above 0.92 * 88 = 80.96
        CHECK(sliding.effectiveGlyph == anim_sync::GlyphVisibility::Hidden);
        CHECK(!sliding.decorativeVisible);
        CHECK(sliding.structuralVisible); // GA-1A fail-open invariant intact
        // Horizontal taskbar: cross-axis is Y (content y center 10+24=34 vs outer 48 = 14 px shift).
        anim_sync::DirectionalSlotGateInput horiz = in;
        horiz.isVerticalEdge = false;
        horiz.outerBox = anim_sync::RectF{ 400.0f, 0.0f, 84.0f, 96.0f };
        horiz.contentBox = anim_sync::RectF{ 418.0f, 10.0f, 48.0f, 48.0f };
        const auto horizRes = anim_sync::evaluate_directional_slot_gate(horiz);
        CHECK(horizRes.direction == anim_sync::SlotMotionDirection::Shrinking);
        CHECK(horizRes.effectiveGlyph == anim_sync::GlyphVisibility::Hidden);
    }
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
    test_hwnd_region_and_docked_guard();
    test_vertical_circles_centered_alignment();
    test_vertical_pill_gap_decomposition();
    test_islands_start_apps_tight_gap_merge();
    test_native_background_fill_sanitized_all_modes();
    test_tap_geometry_and_isolation();
    test_wave2_material_first();
    test_fitcheck_settle_window();
    test_fix4_appearance_epoch_cache();
    test_anim_sync_contracts();

    test_fix_live2_tap_config_gate();
    test_r13_calm_physics_and_clean_motion();
    test_v12_motion_adapter();
    test_v13_motion_adapter();
    test_v13_outbound_released_survival();
    test_v13_surface_v2_tracker();
    test_v13_surface_v2_ttl_recovery();
    test_v13_surface_v2_site_delivery();
    test_v12_motion_composition_tree();
    test_ga1_tap_safety_p0_fixes();
    test_ga2_motion_geometry_p0_fixes();
    test_ga3b_autohide_multimon_dpi_and_perf();
    test_track_f1_pip_corridor_and_layout_hygiene();
#if defined(ROUNDLY_TAP_HAS_D3_MOTION_HOOK)
    run_composition_motion_cases();
#endif

    std::printf("\nroundly_tap_tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}