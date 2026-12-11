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
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <windows.graphics.interop.h>

#include "roundly_ipc.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "roundly_visual_constants.h"
#include "squircle_sdf.h"

#include "composition_tree.h"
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
    CHECK(tree.body_shape_count() == dedupVp.clipRects.size() * 2u);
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

    tree.reset();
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
        in.layout = make_preset_config(0).baseLayout; // Islands (iOS 26)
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
        indIn.layout = make_preset_config(5).baseLayout; // IndividualElements (Circles)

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
            ei.layout = make_preset_config(0).baseLayout;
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
    std::printf("--- test_f1_f12_live_tapdump_contract (F1-F12 across presets x DPI x edges) ---\n");

    const uint32_t presets[] = { 0u, 1u, 3u, 4u, 5u, 7u };
    const uint32_t dpis[] = { 96u, 144u, 192u };
    const TaskbarEdge edges[] = { TaskbarEdge::Left, TaskbarEdge::Top, TaskbarEdge::Right, TaskbarEdge::Bottom };

    for (uint32_t presetIdx : presets) {
        const RoundlyConfigSnapshot cfg = make_preset_config(presetIdx);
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
                    // F3: Single pill capsule with full semicircle end radius and >= 3 DIP chrome inset
                    CHECK(frame.shapeCount == 1);
                    CHECK(std::fabs(frame.shapes[0].cornerRadius - static_cast<float>(plan.pillRadiusPx)) <= 1.0f);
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

} // namespace

int wmain() {
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    test_selector_engine_build_26300();
    test_rgn_calculator_all_4_edges();
    test_property_rollback();
    test_squircle_geometry_source();
    test_tap_dll_com_exports();
    test_m3_multimonitor_root_isolation();
    test_m4_persistent_composition_tree();
    test_geometry_invariants();
    test_f1_f12_live_tapdump_contract();

    std::printf("\nroundly_tap_tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
