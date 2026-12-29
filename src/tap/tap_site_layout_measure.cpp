#include "tap_site_internal.h"

namespace roundly::tap::detail {

void RoundlyTapSite::dump_visual_tree_snapshot_once(
    HWND tbHwnd,
    const wux::FrameworkElement& taskbarFrame,
    const wux::FrameworkElement& bgControl,
    float dpiScale,
    const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
    const std::unordered_map<uint64_t, wux::DependencyObject>& liveSnap) noexcept {
    try {
        // P2-1: [TAPDUMP] tree dumps are Debug-level diagnostics; skip unless opted in.
        if (!tap_debug_log_enabled()) {
            return;
        }
        if (!isPrimaryWindow(tbHwnd) || m_loggedVisualDump.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        const wux::UIElement refEl = bgControl
            ? bgControl.try_as<wux::UIElement>()
            : taskbarFrame.try_as<wux::UIElement>();
        auto frameEl = taskbarFrame.try_as<wux::UIElement>();

        auto narrow = [](const std::wstring& ws) -> std::string {
            if (ws.empty()) return "";
            std::string out;
            out.reserve(ws.size());
            for (wchar_t ch : ws) {
                out.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?');
            }
            return out;
        };

        auto fmt_box = [&](const wux::FrameworkElement& fe, const wux::UIElement& ref) -> std::string {
            if (!fe || !ref) return "null";
            try {
                auto xf = fe.TransformToVisual(ref);
                wf::Rect r = xf.TransformBounds(wf::Rect{
                    0.0f, 0.0f,
                    static_cast<float>(fe.ActualWidth()),
                    static_cast<float>(fe.ActualHeight()) });
                char buf[96]{};
                snprintf(buf, sizeof(buf), "[%.1f,%.1f %.1fx%.1f]",
                    r.X * dpiScale, r.Y * dpiScale, r.Width * dpiScale, r.Height * dpiScale);
                return std::string(buf);
            } catch (...) {
                return "xfErr";
            }
        };

        auto fmt_fe_props = [&](const wux::FrameworkElement& fe) -> std::string {
            if (!fe) return "";
            try {
                auto vis = (fe.Visibility() == wux::Visibility::Visible) ? "V" : "C";
                double op = fe.Opacity();
                double w = fe.Width();
                double h = fe.Height();
                double aw = fe.ActualWidth();
                double ah = fe.ActualHeight();
                auto m = fe.Margin();
                int ha = static_cast<int>(fe.HorizontalAlignment());
                int va = static_cast<int>(fe.VerticalAlignment());
                std::string nameId = roundly::tap::debug_identifier(std::wstring(fe.Name()));
                std::string aidId = roundly::tap::debug_identifier(
                    std::wstring(wux::Automation::AutomationProperties::GetAutomationId(fe)));
                char buf[256]{};
                snprintf(buf, sizeof(buf),
                    "vis=%s op=%.2f aw=%.1f ah=%.1f W=%.1f H=%.1f M=(%.1f,%.1f,%.1f,%.1f) A=(%d,%d) name=%s aid=%s",
                    vis, op, aw, ah, std::isnan(w) ? -1.0 : w, std::isnan(h) ? -1.0 : h,
                    m.Left, m.Top, m.Right, m.Bottom, ha, va, nameId.c_str(), aidId.c_str());
                return std::string(buf);
            } catch (...) {
                return "propErr";
            }
        };

        RECT wr{}, cr{};
        if (tbHwnd) {
            GetWindowRect(tbHwnd, &wr);
            GetClientRect(tbHwnd, &cr);
        }
        char hdr[256]{};
        snprintf(hdr, sizeof(hdr),
            "[TAPDUMP] hwnd=%p win=%ldx%ld cli=%ldx%ld dpi=%.2f frameBg=%s bgFrame=%s",
            tbHwnd, wr.right - wr.left, wr.bottom - wr.top, cr.right, cr.bottom, dpiScale,
            fmt_box(taskbarFrame, refEl).c_str(), fmt_box(bgControl, frameEl).c_str());
        queue_tap_log(hdr);

        auto dump_subtree = [&](const char* tag, const wux::DependencyObject& rootObj, int maxDepth, int& budget) {
            auto rec = [&](auto& self, const wux::DependencyObject& cur, int depth) -> void {
                if (!cur || depth > maxDepth || budget <= 0) return;
                --budget;
                std::string typeStr = narrow(std::wstring(winrt::get_class_name(cur)));
                auto fe = cur.try_as<wux::FrameworkElement>();
                std::string line = "[TAPDUMP] ";
                line += tag;
                line += std::string(depth * 2, ' ');
                line += typeStr;
                if (fe) {
                    line += " bg=" + fmt_box(fe, refEl) + " " + fmt_fe_props(fe);
                }
                queue_tap_log(line);
                const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                for (int i = 0; i < cc && budget > 0; ++i) {
                    self(self, wux::Media::VisualTreeHelper::GetChild(cur, i), depth + 1);
                }
            };
            rec(rec, rootObj, 0);
        };

        auto dump_role = [&](const char* rname, TaskbarNodeRole role, bool subtree, int maxDepth, int maxItems) {
            auto rit = rolesMap.find(role);
            if (rit == rolesMap.end()) {
                queue_tap_log(std::string("[TAPDUMP] role ") + rname + ": <none>");
                return;
            }
            int dumped = 0;
            for (uint64_t h : rit->second) {
                auto oit = liveSnap.find(h);
                if (oit == liveSnap.end() || !oit->second) continue;
                auto fe = oit->second.try_as<wux::FrameworkElement>();
                queue_tap_log(std::string("[TAPDUMP] role ") + rname + " h=" + std::to_string(h) +
                    " bg=" + fmt_box(fe, refEl) + " fr=" + fmt_box(fe, frameEl) + " " + fmt_fe_props(fe));
                if (subtree && dumped < maxItems) {
                    int budget = 24;
                    dump_subtree(rname, oit->second, maxDepth, budget);
                }
                ++dumped;
            }
        };

        dump_role("StartButton", TaskbarNodeRole::StartButton, true, 3, 2);
        dump_role("SearchOrSystem", TaskbarNodeRole::SearchOrSystemButton, false, 0, 0);
        dump_role("Widgets", TaskbarNodeRole::WidgetsButton, false, 0, 0);
        dump_role("AppButton", TaskbarNodeRole::AppButton, true, 2, 1);
        dump_role("SystemTrayFrame", TaskbarNodeRole::SystemTrayFrame, true, 4, 1);
        dump_role("TrayChevron", TaskbarNodeRole::TrayChevronButton, true, 2, 1);
        dump_role("TrayIcon", TaskbarNodeRole::TrayIcon, true, 2, 4);
        dump_role("ControlCenter", TaskbarNodeRole::ControlCenterButton, true, 2, 1);
        dump_role("NotificationCenter", TaskbarNodeRole::NotificationCenterButton, true, 3, 1);
        dump_role("ShowDesktop", TaskbarNodeRole::ShowDesktopButton, false, 0, 0);
        if (auto bgFillIt = rolesMap.find(TaskbarNodeRole::BackgroundFill);
            bgFillIt != rolesMap.end()) {
            for (uint64_t h : bgFillIt->second) {
                auto oit = liveSnap.find(h);
                if (oit == liveSnap.end() || !oit->second) continue;
                std::string elemType = narrow(std::wstring(winrt::get_class_name(oit->second)));
                std::string brushType = "<none>";
                if (auto shape = oit->second.try_as<wux::Shapes::Shape>()) {
                    auto fill = shape.Fill();
                    brushType = fill ? narrow(std::wstring(winrt::get_class_name(fill))) : "<null>";
                } else if (auto border = oit->second.try_as<wux::Controls::Border>()) {
                    auto bg = border.Background();
                    brushType = bg ? narrow(std::wstring(winrt::get_class_name(bg))) : "<null>";
                } else if (auto panel = oit->second.try_as<wux::Controls::Panel>()) {
                    auto bg = panel.Background();
                    brushType = bg ? narrow(std::wstring(winrt::get_class_name(bg))) : "<null>";
                }
                queue_tap_log("[TAPDUMP] BackgroundFill h=" + std::to_string(h) +
                    " type=" + elemType + " fill=" + brushType);
            }
        } else {
            queue_tap_log("[TAPDUMP] BackgroundFill: <none>");
        }
    } catch (...) {
        queue_tap_log("[TAPDUMP] exception during snapshot");
    }
}

void RoundlyTapSite::apply_root_size_and_suppress_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    const auto& rolesMap = *ctx.rolesMap;
    wchar_t tbCls[64]{};
    GetClassNameW(ctx.tbHwnd, tbCls, 64);
    ctx.isPrimary = (wcscmp(tbCls, L"Shell_TrayWnd") == 0);

    ctx.monitorKey = 0u;
    ctx.hasMonitorRect = false;
    ctx.autoHideTucked = false;
    ctx.dpiScaleMismatch = false;
    {
        HMONITOR hMon = MonitorFromWindow(ctx.tbHwnd, MONITOR_DEFAULTTONULL);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        RECT winRc{};
        if (hMon && GetMonitorInfoW(hMon, &mi) && GetWindowRect(ctx.tbHwnd, &winRc) &&
            tap_window_rect_intersects_monitor(winRc, mi.rcMonitor)) {
            ctx.monitorKey = compute_monitor_rect_key(mi.rcMonitor);
            ctx.monitorRect = mi.rcMonitor;
            ctx.winRect = winRc;
            ctx.hasMonitorRect = true;
        }
    }
    if (ctx.monitorKey == 0u) {
        return;
    }

    ctx.edge = detect_taskbar_edge(ctx.tbHwnd);
    ctx.vertical = RgnCalculator::is_vertical_edge(ctx.edge);
    ctx.dpi = GetDpiForWindow(ctx.tbHwnd);
    ctx.dpiScale = static_cast<float>(ctx.dpi > 0 ? ctx.dpi : 96u) / 96.0f;
    ctx.autoHideTucked = ctx.hasMonitorRect &&
        tap_is_autohide_taskbar_tucked(pass.autoHideActive, ctx.edge, ctx.winRect, ctx.monitorRect);

    // GA-09 MM-04: subscribe to XamlRoot.Changed and verify XAML Island RasterizationScale
    // matches GetDpiForWindow/96 before mutating layout/HRGN/surface on mixed-DPI transitions.
    try {
        if (auto xr = ctx.taskbarFrame.XamlRoot()) {
            ensure_xaml_root_subscription_ui(ctx.rootH, ctx.taskbarFrame);
            const double rasterScale = xr.RasterizationScale();
            if (tap_xaml_dpi_scale_mismatched(rasterScale, ctx.dpiScale)) {
                ctx.dpiScaleMismatch = true;
                return;
            }
        }
    } catch (...) {
    }

    ctx.optApp.reset();
    {
        std::lock_guard<std::mutex> alock(m_appearanceMutex);
        const RoundlyMonitorAppearancePayload* cached = m_appearanceCache.find(ctx.monitorKey);
        if (cached == nullptr && ctx.isPrimary) {
            cached = m_appearanceCache.find(0u);
        }
        if (cached != nullptr) {
            const auto& cand = *cached;
            bool suppressedRemoved = false;
            auto remIt = m_removedAppearanceWatermarkByMonitor.find(ctx.monitorKey);
            if (remIt != m_removedAppearanceWatermarkByMonitor.end()) {
                if (cand.daemonEpoch < remIt->second.first ||
                    (cand.daemonEpoch == remIt->second.first && cand.serial <= remIt->second.second)) {
                    suppressedRemoved = true;
                } else {
                    m_removedAppearanceWatermarkByMonitor.erase(remIt);
                }
            }
            if (!suppressedRemoved &&
                (cand.configRevision == 0u || pass.cfg.revision == 0u || cand.configRevision >= pass.cfg.revision)) {
                ctx.optApp = cand;
            }
        }
    }
    ctx.rootEffectsDisabled = (pass.cfg.enabled == 0) ||
        (ctx.optApp.has_value() && ((ctx.optApp->flags & kAppearanceDisabled) != 0u));
    ctx.suppressNativeChrome = !ctx.rootEffectsDisabled;

    RECT winRc = ctx.winRect;
    ctx.winW = static_cast<uint32_t>(std::lround(ctx.taskbarFrame.ActualWidth() * ctx.dpiScale));
    ctx.winH = static_cast<uint32_t>(std::lround(ctx.taskbarFrame.ActualHeight() * ctx.dpiScale));
    if (ctx.hasMonitorRect || GetWindowRect(ctx.tbHwnd, &winRc)) {
        ctx.winW = static_cast<uint32_t>(std::max<LONG>(0, winRc.right - winRc.left));
        ctx.winH = static_cast<uint32_t>(std::max<LONG>(0, winRc.bottom - winRc.top));
    }

    // 1. Apply TaskbarSizeMode safely bounded within available HWND space, cleaning up on edge/mode change
    const float availCrossDips = (ctx.vertical ? static_cast<float>(ctx.winW) : static_cast<float>(ctx.winH)) / ctx.dpiScale;
    float targetThicknessDips = RgnCalculator::compute_taskbar_thickness_dips(pass.sizeMode, pass.cfg.baseLayout.customThicknessPx);
    if (availCrossDips > 20.0f) {
        targetThicknessDips = std::clamp(targetThicknessDips, 28.0f, std::min(96.0f, availCrossDips));
    }
    const std::wstring& thicknessProp = ctx.vertical ? kPropWidth : kPropHeight;
    const std::wstring& otherThicknessProp = ctx.vertical ? kPropHeight : kPropWidth;
    if (m_rollback.has_property(ctx.frameHandle, otherThicknessProp)) {
        m_rollback.rollback_element(ctx.frameHandle);
        m_pipOriginByHandle.clear();
    }
    if (pass.sizeMode != TaskbarSizeMode::Standard) {
        m_rollback.set_property(ctx.frameHandle, thicknessProp, PropertyValue::from(winrt::box_value(static_cast<double>(targetThicknessDips))));
    } else if (m_rollback.has_property(ctx.frameHandle, thicknessProp)) {
        m_rollback.rollback_element(ctx.frameHandle);
    }

    // 2. Suppress native solid/stroke fills ONLY inside this owning TaskbarFrame
    auto hide_or_restore_role = [&](TaskbarNodeRole role, bool hide) {
        for (const auto& [h, fe] : pass.get_role_elements(rolesMap, role)) {
            (void)fe;
            if (!ctx.belongs_to_taskbar_frame(h)) continue;
            if (hide) {
                m_rollback.set_property(h, kPropOpacity, PropertyValue::from(winrt::box_value(0.0)));
            } else if (m_rollback.has_property(h, kPropOpacity)) {
                m_rollback.rollback_element(h);
            }
        }
    };
    hide_or_restore_role(TaskbarNodeRole::BackgroundFill, ctx.suppressNativeChrome);
    hide_or_restore_role(TaskbarNodeRole::BackgroundStroke, ctx.suppressNativeChrome);
    hide_or_restore_role(TaskbarNodeRole::ScreenEdgeStroke, ctx.suppressNativeChrome);

    ctx.bgHandle = 0;
    ctx.bgControl = nullptr;
    for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::BackgroundControl)) {
        if (ctx.belongs_to_taskbar_frame(h)) {
            ctx.bgHandle = h;
            ctx.bgControl = fe;
            break;
        }
    }

    dump_visual_tree_snapshot_once(ctx.tbHwnd, ctx.taskbarFrame, ctx.bgControl, ctx.dpiScale, rolesMap, pass.liveSnap);

    // Measure BackgroundControl origin and size inside tbHwnd (relevant when TaskbarSizeMode != Standard)
    ctx.bgOriginX = 0.0f;
    ctx.bgOriginY = 0.0f;
    ctx.bgWidthPx = static_cast<float>(ctx.winW);
    ctx.bgHeightPx = static_cast<float>(ctx.winH);
    if (ctx.bgControl) {
        try {
            const double bgAw = ctx.bgControl.ActualWidth();
            const double bgAh = ctx.bgControl.ActualHeight();
            if (bgAw > 4.0 && bgAh > 4.0) {
                ctx.bgWidthPx = static_cast<float>(bgAw) * ctx.dpiScale;
                ctx.bgHeightPx = static_cast<float>(bgAh) * ctx.dpiScale;

                wux::FrameworkElement topHostFe = ctx.taskbarFrame;
                wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(ctx.taskbarFrame);
                for (int d = 0; cur && d < 6; ++d) {
                    if (auto pfe = cur.try_as<wux::FrameworkElement>()) {
                        if (pfe.ActualWidth() >= 8.0 && pfe.ActualHeight() >= 8.0) {
                            topHostFe = pfe;
                        }
                    }
                    cur = wux::Media::VisualTreeHelper::GetParent(cur);
                }
                if (topHostFe) {
                    auto xfBg = ctx.bgControl.TransformToVisual(topHostFe);
                    const wf::Rect rBg = xfBg.TransformBounds(wf::Rect{
                        0.0f, 0.0f, static_cast<float>(bgAw), static_cast<float>(bgAh) });
                    ctx.bgOriginX = std::clamp(rBg.X * ctx.dpiScale, 0.0f, std::max(0.0f, static_cast<float>(ctx.winW) - ctx.bgWidthPx));
                    ctx.bgOriginY = std::clamp(rBg.Y * ctx.dpiScale, 0.0f, std::max(0.0f, static_cast<float>(ctx.winH) - ctx.bgHeightPx));
                }
            }
        } catch (...) {
        }
    }

    const TapBackgroundGeometry resolvedBg = tap_background_geometry_for_mode(
        pass.mode, ctx.winW, ctx.winH, ctx.bgWidthPx, ctx.bgHeightPx, ctx.bgOriginX, ctx.bgOriginY);
    ctx.bgWidthPx = resolvedBg.widthPx;
    ctx.bgHeightPx = resolvedBg.heightPx;
    ctx.bgOriginX = resolvedBg.originX;
    ctx.bgOriginY = resolvedBg.originY;
}

void RoundlyTapSite::measure_root_elements_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    const auto& rolesMap = *ctx.rolesMap;
    // 3. Measure live XAML elements relative to BackgroundControl / TaskbarFrame in tbHwnd px
    POINT pt{};
    ctx.hasCursor = (GetCursorPos(&pt) != FALSE);
    if (ctx.hasCursor) {
        ScreenToClient(ctx.tbHwnd, &pt);
    }
    ctx.cursorWinX = ctx.hasCursor ? static_cast<float>(pt.x) : -1.0f;
    ctx.cursorWinY = ctx.hasCursor ? static_cast<float>(pt.y) : -1.0f;

    ctx.refEl = ctx.bgControl
        ? ctx.bgControl.try_as<wux::UIElement>()
        : ctx.taskbarFrame.try_as<wux::UIElement>();
    ctx.frameObj = ctx.taskbarFrame.try_as<wux::DependencyObject>();
    auto offset_box = [](Box b, float dx, float dy) noexcept -> Box {
        if (!b.valid()) return b;
        b.x += dx;
        b.y += dy;
        return b;
    };

    auto wstring_icontains_ascii = [](const std::wstring& hay, const wchar_t* needle) noexcept -> bool {
        if (!needle || !*needle) return false;
        size_t nlen = 0;
        while (needle[nlen] != L'\0') ++nlen;
        if (hay.size() < nlen) return false;
        auto to_low = [](wchar_t ch) noexcept -> wchar_t {
            return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + 32) : ch;
        };
        for (size_t i = 0; i + nlen <= hay.size(); ++i) {
            bool ok = true;
            for (size_t j = 0; j < nlen; ++j) {
                if (to_low(hay[i + j]) != to_low(needle[j])) {
                    ok = false;
                    break;
                }
            }
            if (ok) return true;
        }
        return false;
    };

    ctx.isRtl = false;
    if (!ctx.vertical) {
        try {
            ctx.isRtl = (ctx.taskbarFrame.FlowDirection() == wux::FlowDirection::RightToLeft);
        } catch (...) {
        }
    }

    ctx.repeaterHandle = 0;
    ctx.repeaterEl = nullptr;
    uint64_t fallbackRepeaterHandle = 0;
    wux::FrameworkElement fallbackRepeaterEl{ nullptr };

    ctx.trayFrameHandle = 0;
    ctx.trayFrameEl = pass.first_role_element(rolesMap, TaskbarNodeRole::SystemTrayFrame, &ctx.trayFrameHandle);
    if (ctx.trayFrameHandle != 0 && !ctx.belongs_to_taskbar_frame(ctx.trayFrameHandle)) {
        ctx.trayFrameHandle = 0;
        ctx.trayFrameEl = nullptr;
    }

    ctx.showDesktopHandle = 0;
    ctx.showDesktopEl = nullptr;
    {
        const auto sdCandidates = pass.get_role_elements(rolesMap, TaskbarNodeRole::ShowDesktopButton);
        std::unordered_set<uint64_t> sdHandleSet;
        sdHandleSet.reserve(sdCandidates.size());
        for (const auto& [h, fe] : sdCandidates) {
            (void)fe;
            if (ctx.belongs_to_taskbar_frame(h)) {
                sdHandleSet.insert(h);
            }
        }
        auto has_sd_ancestor = [&](uint64_t h) -> bool {
            for (uint64_t anc : pass.treeSnap.ancestor_handles(h, false)) {
                if (sdHandleSet.count(anc)) return true;
            }
            return false;
        };
        // Prefer outermost Grid#ShowDesktopStack over nested IconStack[AutomationId=ShowDesktop]
        for (const auto& [h, nodeInfo] : pass.treeSnap.nodes()) {
            if (h == 0 || !ctx.belongs_to_taskbar_frame(h) || nodeInfo.name != L"ShowDesktopStack") continue;
            if (auto oit = pass.liveSnap.find(h); oit != pass.liveSnap.end() && oit->second) {
                if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                    if (ctx.is_effectively_visible(fe)) {
                        ctx.showDesktopHandle = h;
                        ctx.showDesktopEl = fe;
                        break;
                    }
                }
            }
        }
        if (!ctx.showDesktopEl) {
            for (const auto& [h, fe] : sdCandidates) {
                if (!ctx.belongs_to_taskbar_frame(h) || has_sd_ancestor(h)) continue;
                if (ctx.is_effectively_visible(fe)) {
                    ctx.showDesktopHandle = h;
                    ctx.showDesktopEl = fe;
                    break;
                }
            }
        }
    }

    ctx.clockHandle = 0;
    ctx.clockEl = nullptr;
    for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::NotificationCenterButton)) {
        if (ctx.belongs_to_taskbar_frame(h) && ctx.is_effectively_visible(fe)) {
            ctx.clockHandle = h;
            ctx.clockEl = fe;
            break;
        }
    }

    ctx.hasNativeOverflow = false;
    for (const auto& [h, nodeInfo] : pass.treeSnap.nodes()) {
        if (h == 0 || !ctx.belongs_to_taskbar_frame(h)) continue;
        if (nodeInfo.name == L"TaskbarFrameRepeater") {
            if (auto oit = pass.liveSnap.find(h); oit != pass.liveSnap.end() && oit->second) {
                if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                    ctx.repeaterHandle = h;
                    ctx.repeaterEl = fe;
                }
            }
        } else if (!fallbackRepeaterEl &&
                   nodeInfo.type.find(L"ItemsRepeater") != std::wstring::npos) {
            if (auto oit = pass.liveSnap.find(h); oit != pass.liveSnap.end() && oit->second) {
                if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                    fallbackRepeaterHandle = h;
                    fallbackRepeaterEl = fe;
                }
            }
        }

        if (!ctx.hasNativeOverflow &&
            (wstring_icontains_ascii(nodeInfo.name, L"Overflow") ||
             wstring_icontains_ascii(nodeInfo.type, L"Overflow"))) {
            const bool insideTrayOrFlyout =
                (nodeInfo.name == L"OverflowRootGrid" ||
                 nodeInfo.type.find(L"NotificationAreaOverflow") != std::wstring::npos ||
                 nodeInfo.type.find(L"TrayChevron") != std::wstring::npos ||
                 (ctx.trayFrameHandle != 0 && is_descendant_of(pass.treeSnap, h, ctx.trayFrameHandle)));
            if (!insideTrayOrFlyout) {
                if (auto oit = pass.liveSnap.find(h); oit != pass.liveSnap.end() && oit->second) {
                    if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                        if (ctx.is_effectively_visible(fe) && fe.ActualWidth() > 1.0 && fe.ActualHeight() > 1.0) {
                            ctx.hasNativeOverflow = true;
                        }
                    }
                }
            }
        }
    }
    if (!ctx.repeaterEl && fallbackRepeaterEl) {
        ctx.repeaterHandle = fallbackRepeaterHandle;
        ctx.repeaterEl = fallbackRepeaterEl;
    }

    ctx.winElements.clear();
    ctx.startGroupElements.clear();
    ctx.appGroupElements.clear();
    ctx.inRepeaterHandles.clear();
    ctx.glyphProbeByHandle.clear();
    ctx.slotDirectionByHandle.clear();
    ctx.hasUnarrangedElement = false;

    std::unordered_set<uint64_t> measuredHandles;
    auto is_ancestor_already_seen = [&](uint64_t h) -> bool {
        for (uint64_t anc : pass.treeSnap.ancestor_handles(h, false)) {
            if (measuredHandles.count(anc)) return true;
        }
        return false;
    };

    auto append_measured = [&](TaskbarNodeRole role, TaskbarElementKind kind, bool isText) {
        for (const auto& [h, fe] : pass.get_role_elements(rolesMap, role)) {
            try {
                if (!ctx.belongs_to_taskbar_frame(h)) continue;
                if (measuredHandles.count(h)) continue;
                if (kind == TaskbarElementKind::TrayIcon) {
                    const auto obj = fe.try_as<wux::DependencyObject>();
                    if (obj && (has_ancestor_by_name(obj, L"ControlCenterButton") ||
                                has_ancestor_by_name(obj, L"NotificationCenterButton") ||
                                has_ancestor_by_name(obj, L"OverflowRootGrid") ||
                                has_ancestor_by_name(obj, L"ShowDesktopStack"))) {
                        continue;
                    }
                }
                if (kind == TaskbarElementKind::ShowDesktop &&
                    (ctx.showDesktopHandle == 0 || h != ctx.showDesktopHandle)) {
                    continue;
                }
                if (kind == TaskbarElementKind::StartButton ||
                    kind == TaskbarElementKind::SearchOrSystem ||
                    kind == TaskbarElementKind::AppButton) {
                    if (is_ancestor_already_seen(h)) continue;
                }
                if (!ctx.is_effectively_visible(fe)) continue;
                if (fe.ActualWidth() <= 0.5 || fe.ActualHeight() <= 0.5) {
                    ctx.hasUnarrangedElement = true;
                    continue;
                }
                const Box outer = offset_box(ctx.measure_box_in_ref(fe), ctx.bgOriginX, ctx.bgOriginY);
                if (!outer.valid()) {
                    ctx.hasUnarrangedElement = true;
                    continue;
                }
                // Reject off-screen recycled virtualized ItemsRepeater slots (e.g. [-20096, -20088])
                if (outer.x + outer.w <= 0.5f || outer.x >= static_cast<float>(ctx.winW) - 0.5f ||
                    outer.y + outer.h <= 0.5f || outer.y >= static_cast<float>(ctx.winH) - 0.5f) {
                    continue;
                }

                MeasuredElement me{};
                me.kind = kind;
                me.x = outer.x;
                me.y = outer.y;
                me.w = outer.w;
                me.h = outer.h;
                me.visible = true;
                bool treatAsText = isText;
                if (!treatAsText && kind == TaskbarElementKind::TrayIcon) {
                    if (const auto obj = fe.try_as<wux::DependencyObject>()) {
                        treatAsText = has_ancestor_by_name(obj, L"NonActivatableStack");
                    }
                }
                me.isText = treatAsText;
                me.handle = h;
                if (const auto obj = fe.try_as<wux::DependencyObject>()) {
                    me.chrome = offset_box(ctx.find_descendant_chrome(obj), ctx.bgOriginX, ctx.bgOriginY);
                    wux::FrameworkElement contentFe{ nullptr };
                    const Box rawContent = ctx.find_descendant_content_with_element(obj, treatAsText, contentFe);
                    me.content = offset_box(rawContent, ctx.bgOriginX, ctx.bgOriginY);
                    // On vertical taskbars (e.g. Windhawk taskbar-vertical), SystemTray Clock /
                    // InputIndicator TextBlocks can report an asymmetric left-shifted X in
                    // TransformToVisual (e.g. x=8, w=57) while the parent button & chrome border
                    // are centered on the taskbar (center=48) and the rendered glyphs appear
                    // centered inside the chrome. Re-anchor the measured glyph width onto the
                    // centered chrome axis so a 57px Clock does not falsely blow up the column
                    // to 88px and override Airy / Balanced / Compact density presets.
                    if (ctx.vertical && treatAsText && me.content.valid() && me.chrome.valid()) {
                        const float barMid = static_cast<float>(ctx.winW) * 0.5f;
                        const float chromeMid = me.chrome.x + me.chrome.w * 0.5f;
                        const float contentMid = me.content.x + me.content.w * 0.5f;
                        if (std::fabs(chromeMid - barMid) <= 2.0f * ctx.dpiScale &&
                            me.content.w <= me.w - 4.0f * ctx.dpiScale &&
                            std::fabs(contentMid - chromeMid) > 3.0f * ctx.dpiScale) {
                            me.content.x = chromeMid - me.content.w * 0.5f;
                        }
                    }
                    anim_sync::CompositorGlyphProbe probe{};
                    anim_sync::SlotGlyphGeometry slotGeom{};
                    slotGeom.outerBox = anim_sync::RectF{ outer.x, outer.y, outer.w, outer.h };
                    slotGeom.contentBox = anim_sync::RectF{ me.content.x, me.content.y, me.content.w, me.content.h };
                    slotGeom.isVerticalEdge = ctx.vertical;
                    slotGeom.dpiScale = ctx.dpiScale;
                    slotGeom.taskbarCrossMaxPx = ctx.vertical
                        ? static_cast<float>(ctx.winW)
                        : static_cast<float>(ctx.winH);
                    const bool isIconSlotKind =
                        kind == TaskbarElementKind::AppButton ||
                        kind == TaskbarElementKind::StartButton ||
                        kind == TaskbarElementKind::Widgets ||
                        kind == TaskbarElementKind::TrayChevron ||
                        kind == TaskbarElementKind::TrayIcon;
                    const bool isSquareishSlot =
                        outer.w <= outer.h * 1.6f && outer.h <= outer.w * 1.6f;
                    slotGeom.checkEdgeClip = isIconSlotKind && !treatAsText;
                    slotGeom.checkCenterDisplacement = isIconSlotKind && !treatAsText && isSquareishSlot;
                    if (contentFe) {
                        try {
                            const auto vis = wux::Hosting::ElementCompositionPreview::GetElementVisual(contentFe);
                            if (vis) {
                                probe.hasVisual = true;
                                probe.visualIsVisible = vis.IsVisible();
                                probe.visualOpacity = vis.Opacity();
                                const auto off = vis.Offset();
                                probe.offsetXPx = off.x * ctx.dpiScale;
                                probe.offsetYPx = off.y * ctx.dpiScale;
                                const auto sc = vis.Scale();
                                probe.scaleX = sc.x;
                                probe.scaleY = sc.y;
                            }
                        } catch (...) {
                            probe = anim_sync::CompositorGlyphProbe{};
                        }
                        // Read-only probe of up to 2 ancestor Visuals between contentFe and fe
                        // (NEVER mutate SetIsTranslationEnabled). Check Offset only on full-slot
                        // internal wrappers strictly inside fe so ItemsRepeater slot Offset and
                        // centered small Icon wrappers never false-positive.
                        try {
                            const void* feId = com_identity(obj);
                            const double feAw = fe.ActualWidth();
                            const double feAh = fe.ActualHeight();
                            wux::DependencyObject curParent = wux::Media::VisualTreeHelper::GetParent(contentFe);
                            for (int level = 0; curParent && level < 2; ++level) {
                                const void* curId = com_identity(curParent);
                                const bool isButtonRoot = (feId != nullptr && curId == feId);
                                if (auto pfe = curParent.try_as<wux::FrameworkElement>()) {
                                    if (const auto pvis = wux::Hosting::ElementCompositionPreview::GetElementVisual(pfe)) {
                                        slotGeom.hasParentVisual = true;
                                        if (!pvis.IsVisible()) {
                                            slotGeom.parentVisualIsVisible = false;
                                        }
                                        const float pop = pvis.Opacity();
                                        if (!std::isfinite(pop) || pop < slotGeom.parentVisualOpacity) {
                                            slotGeom.parentVisualOpacity = pop;
                                        }
                                        if (!isButtonRoot && feAw > 4.0 && feAh > 4.0 &&
                                            pfe.ActualWidth() >= feAw * 0.85 &&
                                            pfe.ActualHeight() >= feAh * 0.85) {
                                            const auto poff = pvis.Offset();
                                            slotGeom.checkParentOffset = true;
                                            if (!std::isfinite(poff.x) || std::fabs(poff.x) > std::fabs(slotGeom.parentOffsetXDip)) {
                                                slotGeom.parentOffsetXDip = poff.x;
                                            }
                                            if (!std::isfinite(poff.y) || std::fabs(poff.y) > std::fabs(slotGeom.parentOffsetYDip)) {
                                                slotGeom.parentOffsetYDip = poff.y;
                                            }
                                        }
                                    }
                                }
                                if (isButtonRoot) break;
                                curParent = wux::Media::VisualTreeHelper::GetParent(curParent);
                            }
                        } catch (...) {
                        }
                    }
                    ctx.glyphProbeByHandle[h] = anim_sync::evaluate_slot_glyph_visibility(probe, slotGeom);
                }
                ctx.winElements.push_back(me);
                measuredHandles.insert(h);
                if (ctx.repeaterHandle != 0 && is_descendant_of(pass.treeSnap, h, ctx.repeaterHandle)) {
                    ctx.inRepeaterHandles.insert(h);
                    if (kind == TaskbarElementKind::StartButton ||
                        kind == TaskbarElementKind::SearchOrSystem) {
                        ctx.startGroupElements.emplace_back(h, fe);
                    } else if (kind == TaskbarElementKind::AppButton ||
                               kind == TaskbarElementKind::Widgets) {
                        ctx.appGroupElements.emplace_back(h, fe);
                    }
                }
            } catch (...) {
            }
        }
    };

    append_measured(TaskbarNodeRole::WidgetsButton, TaskbarElementKind::Widgets, false);
    append_measured(TaskbarNodeRole::StartButton, TaskbarElementKind::StartButton, false);
    append_measured(TaskbarNodeRole::SearchOrSystemButton, TaskbarElementKind::SearchOrSystem, false);
    append_measured(TaskbarNodeRole::AppButton, TaskbarElementKind::AppButton, false);
    append_measured(TaskbarNodeRole::TrayChevronButton, TaskbarElementKind::TrayChevron, false);
    append_measured(TaskbarNodeRole::InputIndicator, TaskbarElementKind::InputIndicator, true);
    append_measured(TaskbarNodeRole::ControlCenterButton, TaskbarElementKind::TrayArea, false);
    append_measured(TaskbarNodeRole::NotificationCenterButton, TaskbarElementKind::Clock, true);
    append_measured(TaskbarNodeRole::TrayIcon, TaskbarElementKind::TrayIcon, false);
    append_measured(TaskbarNodeRole::ShowDesktopButton, TaskbarElementKind::ShowDesktop, false);
    // P0-C2: Directional 0ms slot gate. Track per-slot previous main-axis extent so
    // appearing / growing / stable slots are structurally included at t = 0 ms even when
    // contentBox is mid-slide, and apply the 0.92x collapse threshold ONLY when shrinking.
    {
        const bool circlesMode = pass.mode == LayoutMode::IndividualElements &&
            static_cast<ElementShapeKind>(pass.cfg.baseLayout.appButtons.shape) == ElementShapeKind::Circle;
        std::vector<float> appMainExtents;
        for (const auto& me : ctx.winElements) {
            if (me.kind == TaskbarElementKind::AppButton) {
                appMainExtents.push_back(ctx.vertical ? me.h : me.w);
            }
        }
        const float medianAppMainExtent = anim_sync::compute_peer_app_median_extent(appMainExtents);
        for (const auto& me : ctx.winElements) {
            if (me.handle == 0) continue;
            const auto rawIt = ctx.glyphProbeByHandle.find(me.handle);
            const anim_sync::GlyphVisibility rawGv = (rawIt != ctx.glyphProbeByHandle.end())
                ? rawIt->second : anim_sync::GlyphVisibility::Unknown;
            const auto prevIt = m_slotPresenceByHandle.find(me.handle);
            anim_sync::DirectionalSlotGateInput gin{};
            gin.baseVisible = me.visible;
            gin.outerBox = anim_sync::RectF{ me.x, me.y, me.w, me.h };
            gin.contentBox = anim_sync::RectF{ me.content.x, me.content.y, me.content.w, me.content.h };
            gin.isAppButton = (me.kind == TaskbarElementKind::AppButton);
            gin.circlesMode = circlesMode;
            gin.isVerticalEdge = ctx.vertical;
            gin.dpiScale = ctx.dpiScale;
            gin.peerAppMedianExtentPx = medianAppMainExtent;
            gin.rawGlyph = rawGv;
            if (prevIt != m_slotPresenceByHandle.end()) {
                gin.previous = prevIt->second;
            }
            const anim_sync::DirectionalSlotGateResult gres = anim_sync::evaluate_directional_slot_gate(gin);
            ctx.glyphProbeByHandle[me.handle] = gres.effectiveGlyph;
            ctx.slotDirectionByHandle[me.handle] = gres.direction;
            m_slotPresenceByHandle[me.handle] = gres.nextHistory;
        }
    }
    if (ctx.showDesktopHandle != 0 && !measuredHandles.count(ctx.showDesktopHandle) && ctx.showDesktopEl &&
        ctx.showDesktopEl.ActualWidth() > 0.5 && ctx.showDesktopEl.ActualHeight() > 0.5) {
        const Box sdOuter = offset_box(ctx.measure_box_in_ref(ctx.showDesktopEl), ctx.bgOriginX, ctx.bgOriginY);
        if (sdOuter.valid() &&
            sdOuter.x + sdOuter.w > 0.5f && sdOuter.x < static_cast<float>(ctx.winW) - 0.5f &&
            sdOuter.y + sdOuter.h > 0.5f && sdOuter.y < static_cast<float>(ctx.winH) - 0.5f) {
            MeasuredElement sdMe{};
            sdMe.kind = TaskbarElementKind::ShowDesktop;
            sdMe.x = sdOuter.x;
            sdMe.y = sdOuter.y;
            sdMe.w = sdOuter.w;
            sdMe.h = sdOuter.h;
            sdMe.visible = true;
            sdMe.handle = ctx.showDesktopHandle;
            ctx.winElements.push_back(sdMe);
            measuredHandles.insert(ctx.showDesktopHandle);
        }
    }

    bool hasTrayMeasured = false;
    for (const auto& e : ctx.winElements) {
        if (e.kind == TaskbarElementKind::TrayArea ||
            e.kind == TaskbarElementKind::TrayChevron ||
            e.kind == TaskbarElementKind::InputIndicator ||
            e.kind == TaskbarElementKind::TrayIcon ||
            e.kind == TaskbarElementKind::Clock ||
            e.kind == TaskbarElementKind::NotificationArea) {
            hasTrayMeasured = true;
            break;
        }
    }
    if (!hasTrayMeasured) {
        append_measured(TaskbarNodeRole::SystemTrayFrame, TaskbarElementKind::TrayArea, false);
    }
}

void RoundlyTapSite::solve_root_layout_and_anim_sync_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    ctx.bgCalcInput.monitorIndex = ctx.monitorKey;
    ctx.bgCalcInput.edge = ctx.edge;
    ctx.bgCalcInput.dpi = ctx.dpi > 0 ? ctx.dpi : 96u;
    ctx.bgCalcInput.widthPx = static_cast<uint32_t>((std::max)(1.0f, std::round(ctx.bgWidthPx)));
    ctx.bgCalcInput.heightPx = static_cast<uint32_t>((std::max)(1.0f, std::round(ctx.bgHeightPx)));
    ctx.bgCalcInput.autoHideActive = pass.autoHideActive;
    ctx.bgCalcInput.shadowExpandPx = roundly::kVisualBleedDips;
    ctx.bgCalcInput.layout = pass.cfg.baseLayout;
    if (ctx.hasCursor) {
        ctx.bgCalcInput.cursorX = ctx.cursorWinX - ctx.bgOriginX;
        ctx.bgCalcInput.cursorY = ctx.cursorWinY - ctx.bgOriginY;
    }
    // Fit and solver must consume the same native measurements. Populate
    // the plan input before computing chrome sizes, then replace it with
    // post-solver coordinates below without appending duplicates.
    ctx.bgCalcInput.elements.reserve(ctx.winElements.size());
    for (MeasuredElement me : ctx.winElements) {
        me.x -= ctx.bgOriginX;
        me.y -= ctx.bgOriginY;
        if (me.chrome.valid()) {
            me.chrome.x -= ctx.bgOriginX;
            me.chrome.y -= ctx.bgOriginY;
        }
        if (me.content.valid()) {
            me.content.x -= ctx.bgOriginX;
            me.content.y -= ctx.bgOriginY;
        }
        ctx.bgCalcInput.elements.push_back(me);
    }

    ctx.fitPlan = RgnCalculator::compute_chrome_fit_plan(ctx.bgCalcInput);

    // Resolve effective motion profile for compositor motion planning.
    const bool appHighContrast = ctx.optApp.has_value() &&
        ((ctx.optApp->flags & kAppearanceHighContrast) != 0u);
    ctx.motionProfile = resolve_effective_motion_profile(
        pass.cfg.activePresetIndex, pass.animEnabled, pass.batterySaverActive, appHighContrast);

    // Stream A (anim-sync): stable target, previous/current/target geometry
    // per root/HWND/instance/generation, reveal decisions and local trace.
    const uint64_t animNowMs = static_cast<uint64_t>(GetTickCount64());
    uint64_t animPrevTid = 0;
    {
        auto tidIt = m_animTransitionIdByMonitor.find(ctx.monitorKey);
        if (tidIt != m_animTransitionIdByMonitor.end()) animPrevTid = tidIt->second;
    }
    ctx.animTid = ensure_anim_transition_id(
        ctx.monitorKey, pass.configRev, static_cast<uint32_t>(pass.mode), pass.treeGen, ctx.bgCalcInput.dpi);
    ctx.animNewTransition = (animPrevTid == 0ull) || (animPrevTid != ctx.animTid);
    roundly::transition_trace().record(
        roundly::TransitionStage::SolverTarget,
        ctx.monitorKey, static_cast<uint32_t>(pass.treeGen), ctx.animTid, tap_qpc_now(),
        0.0f, roundly::kTraceFlagLocal);

    std::vector<anim_sync::ElementFrameInput> animInputs;
    animInputs.reserve(ctx.winElements.size());
    for (const auto& me : ctx.winElements) {
        anim_sync::ElementFrameInput fi{};
        fi.handle = me.handle;
        fi.role = static_cast<uint32_t>(me.kind);
        if (const auto* ni = pass.treeSnap.find(me.handle)) {
            fi.fingerprint = anim_sync::hash_node_identity(ni->type, ni->name, ni->automationId);
        }
        fi.measured = anim_sync::RectF{ me.x, me.y, me.w, me.h };
        fi.chrome = anim_sync::RectF{ me.chrome.x, me.chrome.y, me.chrome.w, me.chrome.h };
        fi.content = anim_sync::RectF{ me.content.x, me.content.y, me.content.w, me.content.h };
        fi.visible = me.visible;
        fi.validContentBox = me.content.valid();
        const auto gvIt = ctx.glyphProbeByHandle.find(me.handle);
        const anim_sync::GlyphVisibility gv = (gvIt != ctx.glyphProbeByHandle.end())
            ? gvIt->second : anim_sync::GlyphVisibility::Unknown;
        fi.glyphVisible = fi.validContentBox && gv == anim_sync::GlyphVisibility::Visible;
        fi.glyphUnknown = !fi.validContentBox || gv == anim_sync::GlyphVisibility::Unknown;
        animInputs.push_back(fi);
    }
    const uint64_t animHwndToken = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ctx.tbHwnd));
    m_animGeometry.update_root(ctx.rootH, animHwndToken, static_cast<uint32_t>(pass.treeGen), animInputs, animNowMs);

    bool animEmptyActiveCircle = false;
    bool animEmptyActiveCircleViolation = false;
    bool animNeutralBacking = false;
    bool animAnyGlyphVisible = false;
    bool animAnyGlyphUnknown = false;
    bool animAnyValidContent = false;
    uint32_t animNewSeen = 0;
    bool animNeedFastRefresh = false;
    const bool circlesMode = pass.mode == LayoutMode::IndividualElements &&
        static_cast<ElementShapeKind>(pass.cfg.baseLayout.appButtons.shape) == ElementShapeKind::Circle;
    std::unordered_set<uint64_t> animLiveTokens;
    animLiveTokens.reserve(animInputs.size());
    ctx.animReadyTokens.reserve(animInputs.size());
    for (const auto& fi : animInputs) {
        const auto* rec = m_animGeometry.find(ctx.rootH, fi.handle);
        if (!rec) continue;
        animLiveTokens.insert(rec->token);
        animAnyValidContent = animAnyValidContent || fi.validContentBox;
        animAnyGlyphVisible = animAnyGlyphVisible || fi.glyphVisible;
        animAnyGlyphUnknown = animAnyGlyphUnknown || fi.glyphUnknown;
        auto& tracker = m_animRevealByToken[rec->token];
        anim_sync::RevealInput rin{};
        rin.isNew = rec->newInstance;
        rin.validContentBox = fi.validContentBox;
        rin.glyph = fi.glyphVisible ? anim_sync::GlyphVisibility::Visible
            : (fi.glyphUnknown ? anim_sync::GlyphVisibility::Unknown : anim_sync::GlyphVisibility::Hidden);
        rin.glyphAlreadyVisible = fi.glyphVisible && !rec->newInstance;
        rin.animationSuppressed = ctx.motionProfile == MotionProfile::Instant;
        rin.removing = false;
        // Circles: hold presence = 0 (no neutral/empty orb) until the glyph is visible.
        rin.requireGlyphBeforeReveal = circlesMode && fi.role == static_cast<uint32_t>(TaskbarElementKind::AppButton);
        rin.staggerIndex = animNewSeen;
        rin.nowMs = animNowMs;
        const auto rdec = tracker.evaluate(rin);
        const auto dirIt = ctx.slotDirectionByHandle.find(fi.handle);
        const bool slotNotShrinking = (dirIt == ctx.slotDirectionByHandle.end()) ||
            (dirIt->second != anim_sync::SlotMotionDirection::Shrinking);
        const bool structuralReady0ms = !circlesMode && fi.visible && fi.measured.valid() && slotNotShrinking;
        if (rdec.glyphReady || structuralReady0ms) ctx.animReadyTokens.insert(rec->token);
        if (rec->newInstance && animNewSeen < 64u) ++animNewSeen;
        if (rdec.mode == anim_sync::BackingMode::NeutralCommon) animNeutralBacking = true;
        // Fast 8 ms refresh while a newly opened element is still waiting for its
        // first visible compositor glyph frame (bounded).
        if (rdec.mode == anim_sync::BackingMode::NeutralCommon || tracker.pending(animNowMs)) {
            animNeedFastRefresh = true;
        }
        if (rdec.hitTestActive && !fi.glyphVisible) {
            animEmptyActiveCircle = true;
            animEmptyActiveCircleViolation = true;
        }
    }
    if (animNeedFastRefresh) {
        schedule_layout_refresh(8);
    }
    for (auto itR = m_animRevealByToken.begin(); itR != m_animRevealByToken.end();) {
        if (animLiveTokens.find(itR->first) == animLiveTokens.end()) {
            itR = m_animRevealByToken.erase(itR);
        } else {
            ++itR;
        }
    }
    // Shift measured coordinates into BackgroundControl-local frame for layout & T1/T2.
    // Strictly separate structural visibility (Islands/ChromebookPill/Docked) from
    // decorative orb glyph visibility (Circles) so live arranged apps are never dropped.
    ctx.bgCalcInput.elements.clear();
    ctx.bgCalcInput.elements.reserve(ctx.winElements.size());
    for (MeasuredElement me : ctx.winElements) {
        const auto probe = ctx.glyphProbeByHandle.find(me.handle);
        const anim_sync::GlyphVisibility gv =
            probe != ctx.glyphProbeByHandle.end() ? probe->second : anim_sync::GlyphVisibility::Unknown;
        me.visible = anim_sync::element_visible_for_layout(
            me.visible,
            me.w > 0.5f && me.h > 0.5f,
            me.content.valid(),
            me.kind == TaskbarElementKind::AppButton,
            circlesMode,
            gv);
        me.x -= ctx.bgOriginX;
        me.y -= ctx.bgOriginY;
        if (me.chrome.valid()) {
            me.chrome.x -= ctx.bgOriginX;
            me.chrome.y -= ctx.bgOriginY;
        }
        if (me.content.valid()) {
            me.content.x -= ctx.bgOriginX;
            me.content.y -= ctx.bgOriginY;
        }
        ctx.bgCalcInput.elements.push_back(me);
    }

    ctx.layoutFrame = RgnCalculator::compute_layout_frame(ctx.bgCalcInput);
    if (RgnCalculator::rgn_ensure_covers_required_elements(ctx.bgCalcInput, ctx.layoutFrame)) {
        queue_motion_log("[LAYOUT] mon=" + std::to_string(ctx.monitorKey) +
            " rgn_failopen_recovered=1 frame=" + format_layout_frame_diag(ctx.layoutFrame),
            ctx.monitorKey);
    }
    bool animDockedContinuityViolation = false;
    if (pass.mode == LayoutMode::Docked) {
        std::vector<anim_sync::RectF> dockedRects;
        dockedRects.reserve(ctx.layoutFrame.shapeCount);
        for (uint32_t i = 0; i < ctx.layoutFrame.shapeCount; ++i) {
            const auto& s = ctx.layoutFrame.shapes[i];
            dockedRects.push_back(anim_sync::RectF{ s.x, s.y, s.w, s.h });
        }
        animDockedContinuityViolation = !anim_sync::docked_layout_continuous(
            dockedRects.data(), dockedRects.size(),
            static_cast<float>(ctx.layoutFrame.widthPx),
            static_cast<float>(ctx.layoutFrame.heightPx));
        if (animDockedContinuityViolation) {
            queue_tap_log("[FITCHECK] mon=" + std::to_string(ctx.monitorKey) +
                " m=Docked n=" + std::to_string(ctx.layoutFrame.shapeCount) +
                " viol=1 ff=1 diag=docked_continuity");
        }
    }
    if (pass.mode == LayoutMode::Docked && ctx.animNewTransition) {
        char dockedDiag[224]{};
        std::snprintf(dockedDiag, sizeof(dockedDiag),
            "[DOCKED] mon=%u win=%ux%u bg=%.0fx%.0f dpi=%.2f frame=%ux%u shapes=%u origin=%.0f,%.0f",
            ctx.monitorKey, ctx.winW, ctx.winH, ctx.bgWidthPx, ctx.bgHeightPx, ctx.dpiScale,
            ctx.layoutFrame.widthPx, ctx.layoutFrame.heightPx, ctx.layoutFrame.shapeCount,
            ctx.bgOriginX, ctx.bgOriginY);
        queue_tap_log(dockedDiag);
    }
    anim_sync::FirstFrameInput ffin{};
    ffin.structuralTransition = ctx.animNewTransition;
    ffin.validContentBox = animAnyValidContent;
    ffin.glyphVisible = animAnyGlyphVisible;
    ffin.glyphUnknown = animAnyGlyphUnknown;
    ffin.neutralCommonBacking = animNeutralBacking;
    ffin.emptyActiveCircle = animEmptyActiveCircle;
    ffin.emptyActiveCircleViolation = animEmptyActiveCircleViolation;
    ffin.dockedContinuityViolation = animDockedContinuityViolation;
    auto animFirstFrame = anim_sync::evaluate_first_frame_entry(ffin);
    const GlassMaterialParams& effMaterial = ctx.optApp ? ctx.optApp->material : pass.cfg.baseMaterial;
    ctx.prefTier = static_cast<RenderTier>(effMaterial.preferredTier);
    ctx.appReqTier = ctx.optApp ? static_cast<RenderTier>(ctx.optApp->effectiveTier) : ctx.prefTier;
    ctx.externalTierRequested = !ctx.rootEffectsDisabled &&
        (ctx.optApp.has_value()
            ? (ctx.appReqTier == RenderTier::T2_BakedExact ||
               ctx.appReqTier == RenderTier::T3_LiveExact ||
               (ctx.appReqTier == RenderTier::Auto &&
                (ctx.prefTier == RenderTier::Auto ||
                 ctx.prefTier == RenderTier::T2_BakedExact ||
                 ctx.prefTier == RenderTier::T3_LiveExact)))
            : (ctx.prefTier == RenderTier::Auto ||
               ctx.prefTier == RenderTier::T2_BakedExact ||
               ctx.prefTier == RenderTier::T3_LiveExact));
    bool surfaceV2Tracked = false;
    {
        std::lock_guard<std::mutex> lock(m_surfaceMutex);
        surfaceV2Tracked = m_surfaceV2Tracker.has_monitor(ctx.monitorKey);
    }
    ctx.prepareSurface = ctx.externalTierRequested && !surfaceV2Tracked &&
        get_bound_surface_for_monitor(ctx.monitorKey, ctx.isPrimary) != nullptr;
    const auto lastValidIt = m_lastValidLayoutByMonitor.find(ctx.monitorKey);
    const RoundlyLayoutFrame* fallbackFrame = lastValidIt == m_lastValidLayoutByMonitor.end()
        ? nullptr : &lastValidIt->second;
    const bool unchangedFromCommitted =
        fallbackFrame != nullptr && tap_layout_frames_equal(ctx.layoutFrame, *fallbackFrame);
    bool externalSettled = false;
    {
        std::lock_guard<std::mutex> mlock(m_motionMutex);
        auto swIt = m_sourceSwitchByMonitor.find(ctx.monitorKey);
        if (swIt != m_sourceSwitchByMonitor.end() &&
            swIt->second.source.phase == SourceSwitchPhase::Settled) {
            externalSettled = true;
        }
    }
    auto& layoutCommitGate = m_layoutCommitGates[ctx.monitorKey];
    const auto& prevTrans = layoutCommitGate.transition_state();
    const uint32_t curLayoutMode = static_cast<uint32_t>(pass.mode);
    const bool transitionBypass = prevTrans.changed_from(
        pass.configRev, curLayoutMode);
    if (ctx.prepareSurface && !surfaceV2Tracked && !unchangedFromCommitted && !transitionBypass) {
        const auto coverageReadyElements = build_ready_motion_elements(
            ctx.rootH, ctx.bgCalcInput.elements, ctx.animReadyTokens);
        const auto coverageSnapshot = make_tap_layout_snapshot(
            ctx.layoutFrame, coverageReadyElements, ctx.monitorKey, pass.mode == LayoutMode::Docked);
        std::optional<TapLayoutSnapshot> previousCoverageSnap;
        {
            std::lock_guard<std::mutex> mlock(m_motionMutex);
            const auto previousCoverageIt = m_lastMotionLayoutByMonitor.find(ctx.monitorKey);
            if (previousCoverageIt != m_lastMotionLayoutByMonitor.end()) {
                previousCoverageSnap = previousCoverageIt->second;
            }
        }
        const TapLayoutSnapshot* previousCoverage = previousCoverageSnap
            ? &(*previousCoverageSnap) : nullptr;
        // Cold start / not yet settled external surface uses static geometry; once T2 is
        // settled the morph plan is validated at its final settled coverage only.
        const auto coverageRecords = build_tap_layout_motion_records(
            previousCoverage, coverageSnapshot, ctx.monitorKey, !externalSettled);
        const bool tokenlessShapes = tap_layout_snapshot_has_tokenless_shape(coverageSnapshot);
        const auto protectedBoxes = tap_collect_protected_boxes(ctx.bgCalcInput.elements, &ctx.layoutFrame);
        const bool coverageOk = !tokenlessShapes &&
            tap_motion_plan_covers_protected_boxes(
                coverageRecords, kMotionAppearDurationMs, ctx.layoutFrame,
                protectedBoxes, anim_sync::fitcheck_tolerance_px(1.5f, ctx.dpiScale),
                externalSettled);
        if (!coverageOk) {
            animFirstFrame.passed = false;
            std::string coverageDiag = "protected_span_outside_actual_plan";
            const float coverageTol = anim_sync::fitcheck_tolerance_px(1.5f, ctx.dpiScale);
            for (const auto& box : protectedBoxes) {
                const auto* sh = tap_best_shape_for_protected_box(
                    ctx.layoutFrame.shapes,
                    (std::min)(ctx.layoutFrame.shapeCount, static_cast<uint32_t>(kMaxShapes)), box);
                if (sh == nullptr) {
                    char buf[160]{};
                    std::snprintf(buf, sizeof(buf), " box=[%.0f,%.0f %.0fx%.0f] shape=none",
                        box.x, box.y, box.w, box.h);
                    coverageDiag += buf;
                    break;
                }
                if (!anim_sync::fitcheck_box_within_shape(
                        box, anim_sync::RectF{ sh->x, sh->y, sh->w, sh->h },
                        coverageTol, 1.0f)) {
                    char buf[192]{};
                    std::snprintf(buf, sizeof(buf), " box=[%.0f,%.0f %.0fx%.0f] shape=[%.0f,%.0f %.0fx%.0f]",
                        box.x, box.y, box.w, box.h, sh->x, sh->y, sh->w, sh->h);
                    coverageDiag += buf;
                    break;
                }
            }
            queue_motion_log("[FITCHECK] mon=" + std::to_string(ctx.monitorKey) +
                " cov=1 token0=" + std::to_string(tokenlessShapes ? 1 : 0) +
                " rec=" + std::to_string(coverageRecords.size()) +
                " boxes=" + std::to_string(protectedBoxes.size()) +
                " shapes=" + std::to_string(coverageSnapshot.shapes.size()) +
                " diag=" + coverageDiag, ctx.monitorKey);
        }
    }
    ctx.animFirstFrameOk = animFirstFrame.passed;
    TapLayoutCommitInput commitInput{};
    commitInput.hasUnarrangedElement = ctx.hasUnarrangedElement;
    commitInput.animFirstFrameOk = ctx.animFirstFrameOk;
    commitInput.allVisibleBoxesValid = tap_visible_elements_have_valid_boxes(ctx.bgCalcInput.elements);
    commitInput.forceImmediateCommit = transitionBypass;
    ctx.layoutCommit = layoutCommitGate.observe(
        ctx.layoutFrame, commitInput, fallbackFrame);
    if (!ctx.layoutCommit.accepted) {
        queue_motion_log("[LAYOUT] mon=" + std::to_string(ctx.monitorKey) +
            " commit=0 reason=" + (ctx.layoutCommit.rejectReason != nullptr
                ? ctx.layoutCommit.rejectReason : "unknown") +
            " rejects=" + std::to_string(ctx.layoutCommit.consecutiveRejects) +
            " stop=" + std::to_string(ctx.layoutCommit.stopRefresh ? 1 : 0) +
            " fallback=" + std::to_string(ctx.layoutCommit.usedFallback ? 1 : 0) +
            " unarr=" + std::to_string(ctx.hasUnarrangedElement ? 1 : 0) +
            " ff=" + std::to_string(ctx.animFirstFrameOk ? 1 : 0) +
            " frame=" + format_layout_frame_diag(ctx.layoutFrame), ctx.monitorKey);
        if (ctx.layoutCommit.usedFallback && fallbackFrame != nullptr) {
            queue_motion_log("[LAYOUT] mon=" + std::to_string(ctx.monitorKey) +
                " fallback_frame=" + format_layout_frame_diag(*fallbackFrame), ctx.monitorKey);
        }
        if (!ctx.layoutCommit.stopRefresh) {
            schedule_layout_refresh(ctx.layoutCommit.refreshDelayMs);
        }
    } else {
        layoutCommitGate.transition_state().update(
            pass.configRev, curLayoutMode);
        if (ctx.layoutCommit.changed || transitionBypass) {
            m_lastValidLayoutByMonitor[ctx.monitorKey] = ctx.layoutCommit.committedFrame;
            queue_motion_log("[LAYOUT] mon=" + std::to_string(ctx.monitorKey) +
                " commit=1 bypass=" + std::to_string(transitionBypass ? 1 : 0) +
                " lastvalid=" + std::to_string(ctx.layoutCommit.appliedToLastValidGeometry ? 1 : 0) +
                " frame=" + format_layout_frame_diag(ctx.layoutCommit.committedFrame), ctx.monitorKey);
        }
        if (ctx.layoutCommit.refreshDelayMs > 0u) {
            // Style transition applied to last valid geometry: fetch the real frame.
            schedule_layout_refresh(ctx.layoutCommit.refreshDelayMs);
        }
        roundly::transition_trace().record(
            roundly::TransitionStage::GeometryCommitted,
            ctx.monitorKey, static_cast<uint32_t>(pass.treeGen), ctx.animTid, tap_qpc_now(),
            static_cast<float>(ctx.layoutCommit.committedFrame.shapeCount), roundly::kTraceFlagLocal);
        const bool staticAppearance =
            ctx.motionProfile == MotionProfile::Instant ||
            effMaterial.material == static_cast<uint32_t>(MaterialKind::Solid) ||
            effMaterial.material == static_cast<uint32_t>(MaterialKind::Clear) ||
            (ctx.optApp.has_value() &&
             ctx.optApp->effectiveTier == static_cast<uint32_t>(RenderTier::T0_Static));
        maybe_emit_motion_plan(
            ctx.monitorKey, ctx.rootH, ctx.animTid, ctx.animNewTransition,
            ctx.layoutCommit.committedFrame, ctx.bgCalcInput.elements, ctx.animReadyTokens,
            pass.mode == LayoutMode::Docked,
            ctx.externalTierRequested, surfaceV2Tracked ? false : ctx.prepareSurface,
            ctx.motionProfile, staticAppearance);
    }
    ctx.layoutFrame = ctx.layoutCommit.committedFrame;
    if (ctx.layoutCommit.accepted && pass.mode != LayoutMode::Docked) {
        const auto boxes = tap_collect_protected_boxes(ctx.bgCalcInput.elements, &ctx.layoutFrame);
        const auto interaction = tap_build_interaction_region(ctx.layoutFrame, boxes);
        const bool changed = layoutCommitGate.update_interaction_frame(interaction);
        ctx.layoutCommit.changed |= changed;
        if (!tap_layout_frames_equal(ctx.layoutFrame, interaction, 0.0f)) {
            // Use the ordinary guarded HRGN path with a private hit-test frame.
            // Its HWND dedup cache skips the subsequent unchanged apply. Restore
            // visual geometry before any backdrop or outbound layout consumes it.
            ctx.layoutFrame = interaction;
            apply_root_hrgn_ui(ctx);
            ctx.layoutFrame = ctx.layoutCommit.committedFrame;
            ctx.layoutCommit.changed = false;
        }
    }
}

void RoundlyTapSite::queue_root_layout_frame_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    // 8. Queue updated RoundlyLayoutFrame per monitorKey if changed
    if (ctx.layoutCommit.accepted) {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            auto lastIt = m_lastSentLayoutsByMonitor.find(ctx.layoutFrame.monitorIndex);
            if (lastIt == m_lastSentLayoutsByMonitor.end() ||
                std::memcmp(&lastIt->second, &ctx.layoutFrame, sizeof(RoundlyLayoutFrame)) != 0) {
                bool replaced = false;
                for (auto& queued : m_pendingLayoutFrames) {
                    if (queued.monitorIndex == ctx.layoutFrame.monitorIndex) {
                        queued = ctx.layoutFrame;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    if (m_pendingLayoutFrames.size() >= 16) m_pendingLayoutFrames.pop_front();
                    m_pendingLayoutFrames.push_back(ctx.layoutFrame);
                }
                m_retryLayoutsByMonitor.erase(ctx.layoutFrame.monitorIndex);
                m_traceMetaByMonitor[ctx.layoutFrame.monitorIndex] = TraceMeta{ ctx.animTid, static_cast<uint32_t>(pass.treeGen) };
                changed = true;
            }
        }
        if (changed) {
            roundly::transition_trace().record(
                roundly::TransitionStage::LayoutQueued,
                ctx.monitorKey, static_cast<uint32_t>(pass.treeGen), ctx.animTid, tap_qpc_now(),
                static_cast<float>(ctx.layoutFrame.shapeCount), roundly::kTraceFlagLocal);
            if (m_sendEvent) SetEvent(m_sendEvent);
        }
    }
}

} // namespace roundly::tap::detail
