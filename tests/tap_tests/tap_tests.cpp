#include <Unknwn.h>
#include <Windows.h>
#include <DispatcherQueue.h>
#include <d2d1_1.h>
#include <ocidl.h>
#include <oleauto.h>
#include <xamlom.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.h>
#include <windows.graphics.interop.h>

#include "roundly_ipc.h"
#include "roundly_presets.h"
#include "roundly_types.h"

#include "property_rollback.h"
#include "rgn_calculator.h"
#include "selector_engine.h"
#include "squircle_geometry.h"
#include "tap_clsid.h"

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
        CHECK(frame.shapeCount == 4); // Start, Apps, Tray, NotificationArea

        // Verify 4 islands are non-overlapping and separated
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
        CHECK(rgn.rgnRects.size() == 4);

        // Hit inside each island center
        for (uint32_t i = 0; i < frame.shapeCount; ++i) {
            int cx = static_cast<int>(frame.shapes[i].x + frame.shapes[i].w * 0.5f);
            int cy = static_cast<int>(frame.shapes[i].y + frame.shapes[i].h * 0.5f);
            CHECK(RgnCalculator::hit_test(rgn, cx, cy, in.widthPx, in.heightPx));
        }

        // Click-through in gap between Start and Apps, Apps and Tray, Tray and Notif
        if (vertical) {
            CHECK(!RgnCalculator::hit_test(rgn, 24, 114, in.widthPx, in.heightPx));
            CHECK(!RgnCalculator::hit_test(rgn, 24, 460, in.widthPx, in.heightPx));
            CHECK(!RgnCalculator::hit_test(rgn, 24, 760, in.widthPx, in.heightPx));
        } else {
            CHECK(!RgnCalculator::hit_test(rgn, 400, 24, in.widthPx, in.heightPx));
            CHECK(!RgnCalculator::hit_test(rgn, 1250, 24, in.widthPx, in.heightPx));
            CHECK(!RgnCalculator::hit_test(rgn, 1765, 24, in.widthPx, in.heightPx));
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
        CHECK(frame.shapeCount == 6);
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
    CHECK(stats2.clearedValues == 0 && stats2.restoredValues == 0 && stats2.restoredVisuals == 0 && stats2.failedOps == 0);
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

            winrt::com_ptr<IXamlDiagnostics> mockDiag;
            mockDiag.attach(new MockXamlDiagnostics(mockDaemonPipe + L"|pid=" + std::to_wstring(GetCurrentProcessId())));
            CHECK(site->SetSite(mockDiag.get()) == S_OK);

            // Helper to send a raw request to kTapPipeName
            auto tap_req = [](uint32_t version, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize,
                              RoundlyIpcHeader& outHdr, std::vector<uint8_t>& outPayload) -> bool {
                HANDLE hp = INVALID_HANDLE_VALUE;
                for (int i = 0; i < 40; ++i) {
                    hp = CreateFileW(kTapPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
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

            // 5c. D6 Version-agnostic Detach (hdr.version = 999) must reply Ack and shut down kTapPipeName
            {
                RoundlyIpcHeader respH{};
                std::vector<uint8_t> respP;
                CHECK(tap_req(999u, RoundlyIpcMsgType::Detach, nullptr, 0, respH, respP));
                CHECK(respH.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack));

                bool pipeClosed = false;
                for (int w = 0; w < 20; ++w) {
                    if (!WaitNamedPipeW(kTapPipeName, 50) && GetLastError() == ERROR_FILE_NOT_FOUND) {
                        pipeClosed = true;
                        break;
                    }
                    Sleep(25);
                }
                CHECK(pipeClosed);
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

        // After releasing all COM references, DllCanUnloadNow must return S_OK
        CHECK(pCanUnloadNow() == S_OK);
    }

    FreeLibrary(mod);
}

} // namespace

int wmain() {
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    test_selector_engine_build_26300();
    test_rgn_calculator_all_4_edges();
    test_property_rollback();
    test_squircle_geometry_source();
    test_tap_dll_com_exports();

    std::printf("\nroundly_tap_tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
