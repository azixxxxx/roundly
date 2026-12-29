#include "tap_site_internal.h"

namespace roundly::tap::detail {


void RoundlyTapSite::apply_element_corner_radius(
    const std::vector<std::pair<uint64_t, wux::FrameworkElement>>& elements,
    const ElementStyleParams& style) noexcept {
    try {
        const auto shape = static_cast<ElementShapeKind>(style.shape);
        for (const auto& [h, fe] : elements) {
            const double minDim = std::min(fe.ActualWidth(), fe.ActualHeight());
            double radius = style.cornerRadius;
            if (shape == ElementShapeKind::Circle || shape == ElementShapeKind::Capsule) {
                radius = minDim > 0.0 ? minDim * 0.5 : style.cornerRadius;
            } else if (shape == ElementShapeKind::Square) {
                radius = 0.0;
            }
            wux::CornerRadius cr{ radius, radius, radius, radius };
            if (fe.try_as<wux::Controls::Border>()) {
                m_rollback.set_property(h, kPropBorderCornerRadius, PropertyValue::from(winrt::box_value(cr)));
            } else if (fe.try_as<wux::Controls::Control>()) {
                m_rollback.set_property(h, kPropControlCornerRadius, PropertyValue::from(winrt::box_value(cr)));
            }
        }
    } catch (...) {
    }
}

void RoundlyTapSite::apply_overflow_styling(const RoundlyConfigSnapshot&, bool) noexcept {
    // Overflow background replacement & custom visual attachment remain permanently disabled
    // for Windows 11 system flyout safety; unwind ONLY previously tracked journal entries if present.
    try {
        for (const auto& [h, fe] : get_all_elements(TaskbarNodeRole::OverflowBackgroundBorder)) {
            (void)fe;
            cleanup_persistent_tree_for_handle(h);
            if (m_rollback.has_element(h)) {
                m_rollback.rollback_element(h);
            }
        }
    } catch (...) {
    }
}

void RoundlyTapSite::apply_root_chrome_fit_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    const auto& rolesMap = *ctx.rolesMap;
    // 6. Native chrome fitting & 4-edge physical-pixel RunningIndicator Margin isolated to this TaskbarInstance
    const wux::Thickness zeroThickness{ 0.0, 0.0, 0.0, 0.0 };

    std::unordered_map<const void*, float> mainByComId;
    mainByComId.reserve(ctx.bgCalcInput.elements.size());
    ctx.comIdToElemIndex.reserve(ctx.bgCalcInput.elements.size());
    ctx.bgElemByHandle.reserve(ctx.bgCalcInput.elements.size());
    for (size_t ei = 0; ei < ctx.bgCalcInput.elements.size(); ++ei) {
        const auto& me = ctx.bgCalcInput.elements[ei];
        if (me.handle == 0) continue;
        ctx.bgElemByHandle[me.handle] = ei;
        auto itObj = pass.liveSnap.find(me.handle);
        if (itObj != pass.liveSnap.end() && itObj->second) {
            if (const void* id = com_identity(itObj->second)) {
                mainByComId[id] = ctx.vertical ? me.h : me.w;
                ctx.comIdToElemIndex[id] = ei;
            }
        }
    }

    std::unordered_set<const void*> seenAppChromeIds;
    std::unordered_set<const void*> seenTrayChromeIds;
    std::unordered_set<const void*> seenPipIds;

    for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::AppButtonBackground)) {
        if (!ctx.belongs_to_taskbar_frame(h) || !fe) continue;
        if (const void* cid = com_identity(fe)) {
            if (seenAppChromeIds.insert(cid).second) {
                ctx.appChromeTargets.emplace_back(h, fe);
            }
        }
    }
    for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::TrayButtonBackground)) {
        if (!ctx.belongs_to_taskbar_frame(h) || !fe) continue;
        if (const void* cid = com_identity(fe)) {
            if (seenTrayChromeIds.insert(cid).second) {
                ctx.trayChromeTargets.emplace_back(h, fe);
            }
        }
    }
    for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::RunningIndicator)) {
        if (!ctx.belongs_to_taskbar_frame(h) || !fe) continue;
        if (const void* cid = com_identity(fe)) {
            if (seenPipIds.insert(cid).second) {
                ctx.runningIndicatorTargets.push_back(RunningIndicatorTarget{ h, fe, static_cast<size_t>(-1) });
            }
        }
    }

    auto scan_live_button_descendants = [&](TaskbarNodeRole btnRole) {
        for (const auto& [btnH, btnFe] : pass.get_role_elements(rolesMap, btnRole)) {
            if (!ctx.belongs_to_taskbar_frame(btnH) || !ctx.is_effectively_visible(btnFe)) continue;
            size_t ownerIdx = static_cast<size_t>(-1);
            if (auto itBg = ctx.bgElemByHandle.find(btnH); itBg != ctx.bgElemByHandle.end()) {
                ownerIdx = itBg->second;
            } else if (const void* bcid = com_identity(btnFe)) {
                if (auto itCid = ctx.comIdToElemIndex.find(bcid); itCid != ctx.comIdToElemIndex.end()) {
                    ownerIdx = itCid->second;
                }
            }
            try {
                std::deque<std::pair<wux::DependencyObject, int>> q;
                if (auto rootObj = btnFe.try_as<wux::DependencyObject>()) {
                    q.emplace_back(rootObj, 0);
                }
                while (!q.empty()) {
                    auto [cur, depth] = q.front();
                    q.pop_front();
                    if (!cur || depth > 6) continue;
                    if (depth > 0) {
                        if (auto b = cur.try_as<wux::Controls::Border>()) {
                            const auto bName = b.Name();
                            bool matchBg = (bName == L"BackgroundElement");
                            if (!matchBg && bName.empty()) {
                                if (auto pObj = wux::Media::VisualTreeHelper::GetParent(cur)) {
                                    if (auto pGrid = pObj.try_as<wux::Controls::Grid>()) {
                                        matchBg = (pGrid.Name() == L"IconPanel");
                                    }
                                }
                            }
                            if (matchBg) {
                                if (const void* cid = com_identity(cur)) {
                                    if (seenAppChromeIds.insert(cid).second) {
                                        const uint64_t ch = resolve_or_register_live_handle(cur, pass.comIdToRealHandle, pass.seenSyntheticThisPass);
                                        if (ch != 0) {
                                            ctx.appChromeTargets.emplace_back(ch, b.as<wux::FrameworkElement>());
                                        }
                                    }
                                }
                            }
                        } else if (auto cfe = cur.try_as<wux::FrameworkElement>()) {
                            if (cfe.Name() == L"RunningIndicator") {
                                if (const void* cid = com_identity(cur)) {
                                    if (seenPipIds.insert(cid).second) {
                                        const uint64_t ph = resolve_or_register_live_handle(cur, pass.comIdToRealHandle, pass.seenSyntheticThisPass);
                                        if (ph != 0) {
                                            ctx.runningIndicatorTargets.push_back(RunningIndicatorTarget{ ph, cfe, ownerIdx });
                                        }
                                    }
                                }
                            }
                        }
                    }
                    const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                    for (int ci = 0; ci < cc; ++ci) {
                        q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, ci), depth + 1);
                    }
                }
            } catch (...) {
            }
        }
    };
    scan_live_button_descendants(TaskbarNodeRole::AppButton);
    scan_live_button_descendants(TaskbarNodeRole::StartButton);
    scan_live_button_descendants(TaskbarNodeRole::SearchOrSystemButton);

    auto scan_live_tray_descendants = [&](TaskbarNodeRole trayRole) {
        for (const auto& [th, tFe] : pass.get_role_elements(rolesMap, trayRole)) {
            if (!ctx.belongs_to_taskbar_frame(th) || !ctx.is_effectively_visible(tFe)) continue;
            try {
                std::deque<std::pair<wux::DependencyObject, int>> q;
                if (auto rootObj = tFe.try_as<wux::DependencyObject>()) {
                    q.emplace_back(rootObj, 0);
                }
                while (!q.empty()) {
                    auto [cur, depth] = q.front();
                    q.pop_front();
                    if (!cur || depth > 6) continue;
                    if (depth > 0) {
                        if (auto b = cur.try_as<wux::Controls::Border>()) {
                            if (b.Name() == L"BackgroundBorder") {
                                if (const void* cid = com_identity(cur)) {
                                    if (seenTrayChromeIds.insert(cid).second) {
                                        const uint64_t ch = resolve_or_register_live_handle(cur, pass.comIdToRealHandle, pass.seenSyntheticThisPass);
                                        if (ch != 0) {
                                            ctx.trayChromeTargets.emplace_back(ch, b.as<wux::FrameworkElement>());
                                        }
                                    }
                                }
                            }
                        }
                    }
                    const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                    for (int ci = 0; ci < cc; ++ci) {
                        q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, ci), depth + 1);
                    }
                }
            } catch (...) {
            }
        }
    };
    scan_live_tray_descendants(TaskbarNodeRole::SystemTrayFrame);
    scan_live_tray_descendants(TaskbarNodeRole::ControlCenterButton);
    scan_live_tray_descendants(TaskbarNodeRole::NotificationCenterButton);
    scan_live_tray_descendants(TaskbarNodeRole::TrayChevronButton);

    auto find_ancestor_outer_main_dips = [&](const wux::DependencyObject& start, bool checkTrayRoles) -> double {
        try {
            wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(start);
            for (int depth = 0; cur && depth < 6; ++depth) {
                if (const void* id = com_identity(cur)) {
                    if (auto it = mainByComId.find(id); it != mainByComId.end()) {
                        return static_cast<double>(it->second) / ctx.dpiScale;
                    }
                }
                if (checkTrayRoles) {
                    if (auto cfe = cur.try_as<wux::FrameworkElement>()) {
                        const auto nm = cfe.Name();
                        if (nm == L"NotificationCenterButton" || nm == L"ControlCenterButton") {
                            const double d = ctx.vertical ? cfe.ActualHeight() : cfe.ActualWidth();
                            if (d > 4.0) return d;
                        }
                    }
                }
                cur = wux::Media::VisualTreeHelper::GetParent(cur);
            }
        } catch (...) {
        }
        return 0.0;
    };

    const bool isCircleApps = (pass.mode == LayoutMode::IndividualElements) &&
        (static_cast<ElementShapeKind>(pass.cfg.baseLayout.appButtons.shape) == ElementShapeKind::Circle);

    if (pass.mode != LayoutMode::Docked) {
        const double bandDips = static_cast<double>(ctx.fitPlan.bandPx) / ctx.dpiScale;
        const double chromeDips = static_cast<double>(ctx.fitPlan.chromePx) / ctx.dpiScale;
        const double sysChromeDips = static_cast<double>(ctx.fitPlan.sysChromePx) / ctx.dpiScale;
        const double chevDips = static_cast<double>(ctx.fitPlan.chevronChromePx) / ctx.dpiScale;
        const double circleDips = static_cast<double>(ctx.fitPlan.circlePx) / ctx.dpiScale;
        const double chromeRadiusDips = static_cast<double>(ctx.fitPlan.chromeRadiusPx) / ctx.dpiScale;
        const double trayMainInsetDips = static_cast<double>(ctx.fitPlan.trayMainInsetPx) / ctx.dpiScale;
        const double chromeInsetDips = static_cast<double>(ctx.fitPlan.insetPx) / ctx.dpiScale;
        const std::wstring& chromeCrossProp = ctx.vertical ? kPropWidth : kPropHeight;
        const std::wstring& chromeMainProp = ctx.vertical ? kPropHeight : kPropWidth;
        const wf::IInspectable centerH = winrt::box_value(wux::HorizontalAlignment::Center);
        const wf::IInspectable centerV = winrt::box_value(wux::VerticalAlignment::Center);

        auto set_dim_prop_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe, const std::wstring& prop, double val) {
            double curVal = -1.0;
            try {
                curVal = (prop == kPropWidth) ? fe.Width() : fe.Height();
            } catch (...) {
                curVal = -1.0;
            }
            if (!m_rollback.has_property(h, prop) || !std::isfinite(curVal) || std::fabs(curVal - val) > 0.05) {
                ctx.anyLayoutPropWritten = true;
                m_rollback.set_property(h, prop, PropertyValue::from(winrt::box_value(val)));
            }
        };

        auto set_zero_margin_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe) {
            bool marginWasNonZero = false;
            try {
                const auto curM = fe.Margin();
                marginWasNonZero =
                    std::fabs(curM.Left) > 0.05 ||
                    std::fabs(curM.Top) > 0.05 ||
                    std::fabs(curM.Right) > 0.05 ||
                    std::fabs(curM.Bottom) > 0.05;
            } catch (...) {
                marginWasNonZero = true;
            }
            if (marginWasNonZero) {
                ctx.anyLayoutPropWritten = true;
            }
            if (marginWasNonZero || !m_rollback.has_property(h, kPropMargin)) {
                m_rollback.set_property(h, kPropMargin, PropertyValue::from(winrt::box_value(zeroThickness)));
            }
        };

        auto set_center_align_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe) {
            bool diffH = true;
            bool diffV = true;
            try {
                diffH = (fe.HorizontalAlignment() != wux::HorizontalAlignment::Center);
                diffV = (fe.VerticalAlignment() != wux::VerticalAlignment::Center);
            } catch (...) {
            }
            if (diffH || diffV || !m_rollback.has_property(h, kPropHAlign) || !m_rollback.has_property(h, kPropVAlign)) {
                if (diffH || diffV) {
                    ctx.anyLayoutPropWritten = true;
                }
                m_rollback.set_property(h, kPropHAlign, PropertyValue::from(centerH));
                m_rollback.set_property(h, kPropVAlign, PropertyValue::from(centerV));
            }
        };

        auto set_corner_radius_if_changed = [&](uint64_t h, const wux::FrameworkElement& fe, const wux::CornerRadius& cr) {
            bool diff = true;
            try {
                if (auto b = fe.try_as<wux::Controls::Border>()) {
                    const auto curCr = b.CornerRadius();
                    diff =
                        std::fabs(curCr.TopLeft - cr.TopLeft) > 0.05 ||
                        std::fabs(curCr.TopRight - cr.TopRight) > 0.05 ||
                        std::fabs(curCr.BottomRight - cr.BottomRight) > 0.05 ||
                        std::fabs(curCr.BottomLeft - cr.BottomLeft) > 0.05;
                }
            } catch (...) {
                diff = true;
            }
            if (diff || !m_rollback.has_property(h, kPropBorderCornerRadius)) {
                if (diff) {
                    ctx.anyLayoutPropWritten = true;
                }
                m_rollback.set_property(h, kPropBorderCornerRadius, PropertyValue::from(winrt::box_value(cr)));
            }
        };

        auto fit_app_chrome = [&](uint64_t h, const wux::FrameworkElement& fe, const ElementStyleParams& st, bool isStartChild) {
            // Do not resize tiny badge/accessory Borders that happen to have empty names
            if (fe.Name().empty()) {
                const double aw = fe.ActualWidth();
                const double ah = fe.ActualHeight();
                if ((aw > 0.5 && aw < 28.0) || (ah > 0.5 && ah < 28.0)) {
                    return;
                }
            }

            const auto shape = static_cast<ElementShapeKind>(st.shape);
            bool btDiff = !m_rollback.has_property(h, kPropBorderThickness);
            if (!btDiff) {
                if (auto b = fe.try_as<wux::Controls::Border>()) {
                    const auto bt = b.BorderThickness();
                    if (bt.Left > 0.01 || bt.Top > 0.01 || bt.Right > 0.01 || bt.Bottom > 0.01) {
                        btDiff = true;
                    }
                }
            }
            if (btDiff) {
                ctx.anyLayoutPropWritten = true;
                m_rollback.set_property(h, kPropBorderThickness, PropertyValue::from(winrt::box_value(zeroThickness)));
            }
            set_zero_margin_if_changed(h, fe);

            if (pass.mode == LayoutMode::IndividualElements && shape == ElementShapeKind::Circle) {
                const double circleR = circleDips * 0.5;
                wux::CornerRadius cr{ circleR, circleR, circleR, circleR };
                set_dim_prop_if_changed(h, fe, kPropWidth, circleDips);
                set_dim_prop_if_changed(h, fe, kPropHeight, circleDips);
                set_center_align_if_changed(h, fe);
                set_corner_radius_if_changed(h, fe, cr);
                return;
            }

            const auto obj = fe.try_as<wux::DependencyObject>();
            const double slotMainDips = (!isStartChild && obj) ? find_ancestor_outer_main_dips(obj, false) : 0.0;
            const double mainDips = (!isStartChild && slotMainDips > bandDips + 24.0)
                ? (std::max)(chromeDips, slotMainDips - 2.0 * chromeInsetDips)
                : chromeDips;
            const double r = (shape == ElementShapeKind::Square && pass.mode == LayoutMode::IndividualElements)
                ? 0.0
                : (std::min)({ chromeRadiusDips, chromeDips * 0.5, mainDips * 0.5 });
            wux::CornerRadius cr{ r, r, r, r };
            set_dim_prop_if_changed(h, fe, chromeCrossProp, chromeDips);
            set_dim_prop_if_changed(h, fe, chromeMainProp, mainDips);
            set_center_align_if_changed(h, fe);
            set_corner_radius_if_changed(h, fe, cr);
        };

        auto fit_tray_chrome = [&](uint64_t h, const wux::FrameworkElement& fe, const ElementStyleParams& st, bool isChevronChild) {
            const auto shape = static_cast<ElementShapeKind>(st.shape);
            bool btDiff = !m_rollback.has_property(h, kPropBorderThickness);
            if (!btDiff) {
                if (auto b = fe.try_as<wux::Controls::Border>()) {
                    const auto bt = b.BorderThickness();
                    if (bt.Left > 0.01 || bt.Top > 0.01 || bt.Right > 0.01 || bt.Bottom > 0.01) {
                        btDiff = true;
                    }
                }
            }
            if (btDiff) {
                ctx.anyLayoutPropWritten = true;
                m_rollback.set_property(h, kPropBorderThickness, PropertyValue::from(winrt::box_value(zeroThickness)));
            }
            set_zero_margin_if_changed(h, fe);

            if (isChevronChild && chevDips > 4.0) {
                const double chevR = (shape == ElementShapeKind::Square && pass.mode == LayoutMode::IndividualElements)
                    ? 0.0
                    : (chevDips * 0.5);
                wux::CornerRadius cr{ chevR, chevR, chevR, chevR };
                set_dim_prop_if_changed(h, fe, kPropWidth, chevDips);
                set_dim_prop_if_changed(h, fe, kPropHeight, chevDips);
                set_center_align_if_changed(h, fe);
                set_corner_radius_if_changed(h, fe, cr);
                return;
            }

            const auto obj = fe.try_as<wux::DependencyObject>();
            const double slotMainDips = obj ? find_ancestor_outer_main_dips(obj, true) : 0.0;
            const double trayMainDips = (slotMainDips > 2.0 * trayMainInsetDips + 4.0)
                ? (std::max)(8.0, slotMainDips - 2.0 * trayMainInsetDips)
                : 0.0;
            const double rBase = (shape == ElementShapeKind::Square && pass.mode == LayoutMode::IndividualElements)
                ? 0.0
                : chromeRadiusDips;
            const double r = (trayMainDips > 0.0)
                ? (std::min)({ rBase, sysChromeDips * 0.5, trayMainDips * 0.5 })
                : (std::min)(rBase, sysChromeDips * 0.5);
            wux::CornerRadius cr{ r, r, r, r };
            set_dim_prop_if_changed(h, fe, chromeCrossProp, sysChromeDips);
            if (trayMainDips > 0.0) {
                set_dim_prop_if_changed(h, fe, chromeMainProp, trayMainDips);
            }
            set_center_align_if_changed(h, fe);
            set_corner_radius_if_changed(h, fe, cr);
        };

        for (const auto& [h, fe] : ctx.appChromeTargets) {
            const auto obj = fe.try_as<wux::DependencyObject>();
            const bool isStartChild = obj && has_ancestor_by_name(obj, L"LaunchListButton");
            fit_app_chrome(h, fe, isStartChild ? pass.cfg.baseLayout.startButton : pass.cfg.baseLayout.appButtons, isStartChild);
        }
        for (const auto& [h, fe] : ctx.trayChromeTargets) {
            const auto obj = fe.try_as<wux::DependencyObject>();
            const bool isClockChild = obj && has_ancestor_by_name(obj, L"NotificationCenterButton");
            bool isChevronChild = false;
            if (!is_synthetic_handle(h)) {
                for (uint64_t anc : pass.treeSnap.ancestor_handles(h, false)) {
                    const auto* ni = pass.treeSnap.find(anc);
                    if (ni && (ni->type.find(L"ChevronIconView") != std::wstring::npos)) {
                        isChevronChild = true;
                        break;
                    }
                }
            }
            if (!isChevronChild && obj) {
                try {
                    wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(obj);
                    for (int depth = 0; cur && depth < 6; ++depth) {
                        const std::wstring clsName = std::wstring(winrt::get_class_name(cur));
                        if (clsName.find(L"ChevronIconView") != std::wstring::npos) {
                            isChevronChild = true;
                            break;
                        }
                        cur = wux::Media::VisualTreeHelper::GetParent(cur);
                    }
                } catch (...) {
                }
            }
            fit_tray_chrome(h, fe, isClockChild ? pass.cfg.baseLayout.notificationArea : pass.cfg.baseLayout.trayArea, isChevronChild);
        }

        const int pipFromEdgePx = isCircleApps ? ctx.fitPlan.pipFromCirclePx : ctx.fitPlan.pipFromChromePx;
        const int fittedButtonPx = isCircleApps ? ctx.fitPlan.circlePx : ctx.fitPlan.chromePx;
        const uint32_t safeDpi = ctx.bgCalcInput.dpi;
        const std::wstring& pipMaxMainProp = ctx.vertical ? kPropMaxHeight : kPropMaxWidth;
        const std::wstring& pipMaxCrossProp = ctx.vertical ? kPropMaxWidth : kPropMaxHeight;
        const std::wstring& pipMainProp = ctx.vertical ? kPropHeight : kPropWidth;
        const std::wstring& pipThickProp = ctx.vertical ? kPropWidth : kPropHeight;
        const float bgCrossPx = ctx.vertical ? ctx.bgWidthPx : ctx.bgHeightPx;
        const float bandCrossStart = (bgCrossPx - static_cast<float>(ctx.fitPlan.bandPx)) * 0.5f;
        const float bandCrossEnd = (bgCrossPx + static_cast<float>(ctx.fitPlan.bandPx)) * 0.5f;
        bool anyPipImpossibleOverlap = false;

        for (const auto& pipTarget : ctx.runningIndicatorTargets) {
            const uint64_t h = pipTarget.handle;
            const wux::FrameworkElement& fe = pipTarget.fe;

            wux::DependencyObject pObj{ nullptr };
            wux::FrameworkElement pFe{ nullptr };
            try {
                pObj = wux::Media::VisualTreeHelper::GetParent(fe);
                if (pObj) pFe = pObj.try_as<wux::FrameworkElement>();
            } catch (...) {
            }
            const void* parentId = pObj ? com_identity(pObj) : nullptr;
            const Box parentBox = pFe ? ctx.measure_box_in_ref(pFe) : Box{};

            auto edge_dist = [&](const Box& box) noexcept -> float {
                switch (ctx.edge) {
                    case TaskbarEdge::Left:   return box.x - parentBox.x;
                    case TaskbarEdge::Right:  return (parentBox.x + parentBox.w) - (box.x + box.w);
                    case TaskbarEdge::Top:    return box.y - parentBox.y;
                    case TaskbarEdge::Bottom:
                    default:                  return (parentBox.y + parentBox.h) - (box.y + box.h);
                }
            };

            // Invalidate origin cache on edge, DPI, or parent COM identity change
            if (auto itOrigin = m_pipOriginByHandle.find(h); itOrigin != m_pipOriginByHandle.end()) {
                if (itOrigin->second.edge != ctx.edge ||
                    itOrigin->second.dpi != safeDpi ||
                    itOrigin->second.parentComId != parentId) {
                    m_pipOriginByHandle.erase(itOrigin);
                    if (m_rollback.has_element(h)) {
                        m_rollback.rollback_element(h);
                        schedule_layout_refresh(20);
                        continue;
                    }
                }
            }

            // Clear stale MaxWidth/MaxHeight or thickness overrides when mode/edge changed
            if ((!isCircleApps && (m_rollback.has_property(h, kPropMaxWidth) || m_rollback.has_property(h, kPropMaxHeight))) ||
                m_rollback.has_property(h, pipMaxCrossProp)) {
                m_rollback.rollback_element(h);
                m_pipOriginByHandle.erase(h);
                schedule_layout_refresh(20);
                continue;
            }

            if (!parentBox.valid() || !ctx.is_effectively_visible(fe)) {
                continue;
            }

            // Capture native origin BEFORE first Margin write (never cache 0 on invalid measurement)
            auto itOrigin = m_pipOriginByHandle.find(h);
            if (itOrigin == m_pipOriginByHandle.end()) {
                if (m_rollback.has_property(h, kPropMargin)) {
                    m_rollback.rollback_element(h);
                    schedule_layout_refresh(20);
                    continue;
                }
                const Box curPip = ctx.measure_box_in_ref(fe);
                if (!curPip.valid()) {
                    continue;
                }
                const auto curM = fe.Margin();
                double nativeMarginDip = 0.0;
                switch (ctx.edge) {
                    case TaskbarEdge::Left:   nativeMarginDip = curM.Left; break;
                    case TaskbarEdge::Right:  nativeMarginDip = curM.Right; break;
                    case TaskbarEdge::Top:    nativeMarginDip = curM.Top; break;
                    case TaskbarEdge::Bottom:
                    default:                  nativeMarginDip = curM.Bottom; break;
                }
                const int originPx = static_cast<int>(std::lround(
                    edge_dist(curPip) - static_cast<float>(nativeMarginDip) * ctx.dpiScale));
                double nativeMainDips = -1.0;
                try {
                    const double measuredMain = (pipMainProp == kPropHeight) ? fe.Height() : fe.Width();
                    if (std::isfinite(measuredMain) && measuredMain > 0.5) nativeMainDips = measuredMain;
                } catch (...) {
                }
                const int nativeThickPx = (std::max)(1, static_cast<int>(std::lround(ctx.vertical ? curPip.w : curPip.h)));
                itOrigin = m_pipOriginByHandle.emplace(
                    h, PipOriginEntry{ originPx, nativeThickPx, nativeMainDips, -1.0, ctx.edge, safeDpi, parentId, curM }).first;
            }

            const int originPx = itOrigin->second.originPx;
            const wux::Thickness baseMargin = itOrigin->second.nativeMargin;
            const Box curPip = ctx.measure_box_in_ref(fe);
            const int pipThickPx = (std::max)(1, itOrigin->second.nativeThickPx);

            // Locate owning TaskListButton entry (for chrome & actual Icon without badge)
            const MeasuredElement* ownerMe = (pipTarget.ownerElemIndex < ctx.bgCalcInput.elements.size())
                ? &ctx.bgCalcInput.elements[pipTarget.ownerElemIndex]
                : nullptr;
            Box iconBox{};
            if (!is_synthetic_handle(h)) {
                for (uint64_t anc : pass.treeSnap.ancestor_handles(h, false)) {
                    if (!ownerMe) {
                        auto itEl = ctx.bgElemByHandle.find(anc);
                        if (itEl != ctx.bgElemByHandle.end()) {
                            ownerMe = &ctx.bgCalcInput.elements[itEl->second];
                        }
                    }
                    const auto* ni = pass.treeSnap.find(anc);
                    if (ni && ni->type.find(L"TaskListButton") != std::wstring::npos) {
                        auto itBtn = pass.liveSnap.find(anc);
                        if (itBtn != pass.liveSnap.end() && itBtn->second) {
                            iconBox = ctx.find_descendant_content(itBtn->second, false);
                        }
                        break;
                    }
                }
            }
            if (!ownerMe || !iconBox.valid()) {
                try {
                    wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(fe);
                    for (int depth = 0; cur && depth < 6; ++depth) {
                        if (!ownerMe) {
                            if (const void* cid = com_identity(cur)) {
                                if (auto itCid = ctx.comIdToElemIndex.find(cid); itCid != ctx.comIdToElemIndex.end()) {
                                    ownerMe = &ctx.bgCalcInput.elements[itCid->second];
                                }
                            }
                        }
                        if (!iconBox.valid()) {
                            const std::wstring clsName = std::wstring(winrt::get_class_name(cur));
                            bool isBtn = (clsName.find(L"TaskListButton") != std::wstring::npos);
                            if (!isBtn) {
                                if (auto cfe = cur.try_as<wux::FrameworkElement>()) {
                                    isBtn = (cfe.Name() == L"TaskListButton");
                                }
                            }
                            if (isBtn) {
                                iconBox = ctx.find_descendant_content(cur, false);
                            }
                        }
                        if (ownerMe && iconBox.valid()) break;
                        cur = wux::Media::VisualTreeHelper::GetParent(cur);
                    }
                } catch (...) {
                }
            }
            if (!iconBox.valid() && pObj) {
                iconBox = ctx.find_descendant_content(pObj, false);
            }

            const float parentCrossPx = ctx.vertical ? parentBox.w : parentBox.h;
            const float btnCrossCenter = ownerMe
                ? (ctx.vertical ? (ownerMe->x + ownerMe->w * 0.5f) : (ownerMe->y + ownerMe->h * 0.5f))
                : (bgCrossPx * 0.5f);
            float effBandCrossStart = bandCrossStart;
            float effBandCrossEnd = bandCrossEnd;
            if (!isCircleApps && pass.mode != LayoutMode::Docked &&
                ctx.layoutCommit.accepted && ctx.layoutFrame.shapeCount > 0u) {
                const Box& refBox = (ownerMe && ownerMe->w > 0.5f && ownerMe->h > 0.5f)
                    ? Box{ ownerMe->x, ownerMe->y, ownerMe->w, ownerMe->h }
                    : parentBox;
                const float rcx = refBox.x + refBox.w * 0.5f;
                const float rcy = refBox.y + refBox.h * 0.5f;
                const RoundlyShapeRect* bestShape = nullptr;
                float bestDist2 = 1e30f;
                const float tolPx = anim_sync::fitcheck_tolerance_px(4.0f, ctx.dpiScale);
                for (uint32_t si = 0u; si < ctx.layoutFrame.shapeCount; ++si) {
                    const auto& s = ctx.layoutFrame.shapes[si];
                    if (rcx >= s.x - tolPx && rcx <= s.x + s.w + tolPx &&
                        rcy >= s.y - tolPx && rcy <= s.y + s.h + tolPx) {
                        const float scx = s.x + s.w * 0.5f;
                        const float scy = s.y + s.h * 0.5f;
                        const float d2 = (rcx - scx) * (rcx - scx) + (rcy - scy) * (rcy - scy);
                        if (d2 < bestDist2) {
                            bestDist2 = d2;
                            bestShape = &s;
                        }
                    }
                }
                if (bestShape) {
                    effBandCrossStart = ctx.vertical ? bestShape->x : bestShape->y;
                    effBandCrossEnd = ctx.vertical ? (bestShape->x + bestShape->w) : (bestShape->y + bestShape->h);
                }
            }
            const float fittedChromeStart = btnCrossCenter - static_cast<float>(fittedButtonPx) * 0.5f;
            const float fittedChromeEnd = btnCrossCenter + static_cast<float>(fittedButtonPx) * 0.5f;
            float dFittedChrome = (parentCrossPx - static_cast<float>(fittedButtonPx)) * 0.5f;
            float dVisualBand = (parentCrossPx - static_cast<float>(ctx.fitPlan.bandPx)) * 0.5f;
            switch (ctx.edge) {
                case TaskbarEdge::Left:
                    dFittedChrome = fittedChromeStart - parentBox.x;
                    dVisualBand = effBandCrossStart - parentBox.x;
                    break;
                case TaskbarEdge::Right:
                    dFittedChrome = (parentBox.x + parentBox.w) - fittedChromeEnd;
                    dVisualBand = (parentBox.x + parentBox.w) - effBandCrossEnd;
                    break;
                case TaskbarEdge::Top:
                    dFittedChrome = fittedChromeStart - parentBox.y;
                    dVisualBand = effBandCrossStart - parentBox.y;
                    break;
                case TaskbarEdge::Bottom:
                    dFittedChrome = (parentBox.y + parentBox.h) - fittedChromeEnd;
                    dVisualBand = (parentBox.y + parentBox.h) - effBandCrossEnd;
                    break;
            }

            const float shapeEdgePx = isCircleApps ? dFittedChrome : dVisualBand;
            const int ideal = static_cast<int>(std::lround(shapeEdgePx)) + pipFromEdgePx;
            const int minBandInsetPx = static_cast<int>(std::ceil(1.5f * ctx.dpiScale));
            const int lower = static_cast<int>(std::floor(dVisualBand)) + minBandInsetPx;

            // P0-C3 + P2-2: Validate live iconBox from TransformToVisual before computing
            // the corridor. If the icon is mid-slide (edge_dist < 0, cross-axis displaced,
            // or outside the owning button's outerBox), freeze the current RunningIndicator
            // instead of rolling back and wiping m_pipOriginByHandle.
            bool hasSettledIcon = false;
            float iconEdgeDistPx = 0.0f;
            if (iconBox.valid()) {
                iconEdgeDistPx = edge_dist(iconBox);
                const anim_sync::RectF iconRect{ iconBox.x, iconBox.y, iconBox.w, iconBox.h };
                const anim_sync::RectF outerRect = ownerMe
                    ? anim_sync::RectF{ ownerMe->x, ownerMe->y, ownerMe->w, ownerMe->h }
                    : anim_sync::RectF{ parentBox.x, parentBox.y, parentBox.w, parentBox.h };
                if (!anim_sync::is_icon_box_in_button_corridor(
                        iconRect, outerRect, iconEdgeDistPx, ctx.dpiScale, ctx.vertical)) {
                    continue;
                }
                hasSettledIcon = true;
            }

            const anim_sync::RunningIndicatorPlacement placement =
                anim_sync::resolve_running_indicator_corridor(
                    ideal, lower, shapeEdgePx, iconEdgeDistPx, pipThickPx, ctx.dpiScale, hasSettledIcon);
            const int finalThickPx = placement.thickPx;
            const bool applyReducedThick = placement.reducedThick;
            int target = placement.targetPx;
            const bool impossibleOverlap = placement.impossibleOverlap;

            if (impossibleOverlap) {
                anyPipImpossibleOverlap = true;
                if (m_rollback.has_element(h)) {
                    m_rollback.rollback_element(h);
                }
                m_pipOriginByHandle.erase(h);
                if (m_loggedPipOverlapHandles.insert(h).second) {
                    queue_tap_log("[PIP] Rolled back RunningIndicator h=" + std::to_string(h) +
                        " due to corridor < 3px (" +
                        std::to_string(static_cast<int>(std::floor(iconEdgeDistPx - shapeEdgePx))) + "px)");
                }
                continue;
            }
            m_loggedPipOverlapHandles.erase(h);

            const int marginPx = (std::max)(0, target - originPx);
            const double edgeMarginDips = static_cast<double>(marginPx) / ctx.dpiScale;
            wux::Thickness pipMargin = baseMargin;
            switch (ctx.edge) {
                case TaskbarEdge::Left:   pipMargin.Left = edgeMarginDips; break;
                case TaskbarEdge::Right:  pipMargin.Right = edgeMarginDips; break;
                case TaskbarEdge::Top:    pipMargin.Top = edgeMarginDips; break;
                case TaskbarEdge::Bottom: pipMargin.Bottom = edgeMarginDips; break;
            }
            bool marginDiff = true;
            try {
                const auto curM = fe.Margin();
                marginDiff =
                    (std::fabs(curM.Left - pipMargin.Left) > 0.05) ||
                    (std::fabs(curM.Top - pipMargin.Top) > 0.05) ||
                    (std::fabs(curM.Right - pipMargin.Right) > 0.05) ||
                    (std::fabs(curM.Bottom - pipMargin.Bottom) > 0.05) ||
                    !m_rollback.has_property(h, kPropMargin);
            } catch (...) {
                marginDiff = true;
            }
            if (marginDiff) {
                ctx.anyLayoutPropWritten = true;
                m_rollback.set_property(h, kPropMargin, PropertyValue::from(winrt::box_value(pipMargin)));
            }

            if (applyReducedThick) {
                const double thickDips = static_cast<double>(finalThickPx) / ctx.dpiScale;
                double curThick = -1.0;
                try {
                    curThick = (pipThickProp == kPropWidth) ? fe.Width() : fe.Height();
                } catch (...) {
                }
                if (!m_rollback.has_property(h, pipThickProp) || !std::isfinite(curThick) || std::fabs(curThick - thickDips) > 0.05) {
                    ctx.anyLayoutPropWritten = true;
                    m_rollback.set_property(
                        h, pipThickProp,
                        PropertyValue::from(winrt::box_value(thickDips)));
                }
            } else if (m_rollback.has_property(h, pipThickProp)) {
                // Space became available again: release our thickness cap without
                // clearing the stable MaxWidth/MaxHeight limit (rollback_element would
                // wipe it and cause per-frame re-write jitter). Restore native thickness.
                const double nativeThickDips =
                    static_cast<double>(itOrigin->second.nativeThickPx) / ctx.dpiScale;
                double curThick = -1.0;
                try {
                    curThick = (pipThickProp == kPropWidth) ? fe.Width() : fe.Height();
                } catch (...) {
                }
                if (!std::isfinite(curThick) || std::fabs(curThick - nativeThickDips) > 0.05) {
                    ctx.anyLayoutPropWritten = true;
                    m_rollback.set_property(
                        h, pipThickProp,
                        PropertyValue::from(winrt::box_value(nativeThickDips)));
                }
            }

            if (isCircleApps) {
                // Capture native VSM scale and the safe chord once per full geometry key
                // (circlePx, target, deltaCenter, scaleFactor, dpi, edge).
                // Re-reading fitted bounds after writing MaxWidth feeds back into layout.
                auto& limit = m_animGeometry.indicator_limit(ctx.rootH, h);
                const bool owned = m_rollback.has_property(h, pipMaxMainProp);
                const int circlePx = ctx.fitPlan.circlePx;
                const Box chromeBox = (ownerMe && ownerMe->chrome.valid()) ? ownerMe->chrome : Box{};
                float deltaCenter = 0.0f;
                float scaleFactor = 1.0f;
                if (curPip.valid()) {
                    const Box& refCenterBox = chromeBox.valid() ? chromeBox : parentBox;
                    const float pipCenterMain = ctx.vertical ? (curPip.y + curPip.h * 0.5f) : (curPip.x + curPip.w * 0.5f);
                    const float refCenterMain = ctx.vertical ? (refCenterBox.y + refCenterBox.h * 0.5f) : (refCenterBox.x + refCenterBox.w * 0.5f);
                    deltaCenter = std::fabs(pipCenterMain - refCenterMain);
                    const float rawMainPx = static_cast<float>(ctx.vertical ? fe.ActualHeight() : fe.ActualWidth()) * ctx.dpiScale;
                    const float renderedMainPx = ctx.vertical ? curPip.h : curPip.w;
                    if (rawMainPx > 0.5f && renderedMainPx > rawMainPx * 1.05f) {
                        scaleFactor = renderedMainPx / rawMainPx;
                    }
                }
                const anim_sync::RunningIndicatorLimitKey limitKey =
                    anim_sync::make_running_indicator_limit_key(
                        circlePx, target, deltaCenter, scaleFactor, safeDpi, static_cast<uint32_t>(ctx.edge));
                double maxMainDips = owned
                    ? anim_sync::resolve_running_indicator_max_main(limit, limitKey, -1.0) : -1.0;
                if (maxMainDips <= 0.0) {
                    // P2-2: clamp to the real circle chord at the pill's outer edge (target),
                    // keeping >= 2 px safety margin inside the circle arc at both ends.
                    const int fromCirclePx = (std::max)(0, target - static_cast<int>(std::lround(dFittedChrome)));
                    int targetLenPx = anim_sync::compute_circle_pip_chord_len_px(
                        ctx.fitPlan.circlePx, fromCirclePx, finalThickPx, ctx.fitPlan.pipLenPx, 2.0f);
                    if (deltaCenter > 0.5f) {
                        const float rOuter = static_cast<float>(ctx.fitPlan.circlePx) * 0.5f;
                        const float rTarget = (std::max)(2.0f, rOuter - 2.0f);
                        const float dxOuter = (std::max)(0.0f, rOuter - static_cast<float>(fromCirclePx));
                        const float halfChordOuter = (rTarget > dxOuter) ? std::sqrt(rTarget * rTarget - dxOuter * dxOuter) : 0.0f;
                        const int safeSpan = (std::max)(4, static_cast<int>(std::floor(2.0f * (std::max)(2.0f, halfChordOuter - deltaCenter))));
                        targetLenPx = (std::min)(targetLenPx, safeSpan);
                    }
                    maxMainDips = anim_sync::running_indicator_max_main_from_chord(
                        targetLenPx, ctx.dpiScale * scaleFactor);
                    const double current = (pipMaxMainProp == kPropMaxHeight) ? fe.MaxHeight() : fe.MaxWidth();
                    const bool write = !owned || anim_sync::running_indicator_max_main_needs_write(current, maxMainDips);
                    if (write && !m_rollback.set_property(
                            h, pipMaxMainProp, PropertyValue::from(winrt::box_value(maxMainDips)))) {
                        continue;
                    }
                    if (write) ctx.anyLayoutPropWritten = true;
                    limit.appliedCirclePx = circlePx;
                    limit.appliedKey = limitKey;
                    limit.hasAppliedKey = true;
                    limit.appliedMaxMainDips = maxMainDips;
                }
                double curExplicitMain = -1.0;
                double curActualMain = 0.0;
                try {
                    curExplicitMain = (pipMainProp == kPropHeight) ? fe.Height() : fe.Width();
                    curActualMain = (pipMainProp == kPropHeight) ? fe.ActualHeight() : fe.ActualWidth();
                } catch (...) {
                }
                if ((std::isfinite(curActualMain) && curActualMain > maxMainDips + 0.05) ||
                    (std::isfinite(curExplicitMain) && curExplicitMain > maxMainDips + 0.05) ||
                    m_rollback.has_property(h, pipMainProp)) {
                    const double targetExplicitDips = anim_sync::resolve_running_indicator_main_limit(
                        anim_sync::RunningIndicatorLimitState{
                            0, itOrigin->second.nativeMainDips, itOrigin->second.appliedMainDips },
                        curExplicitMain, maxMainDips, curActualMain);
                    if (!anim_sync::dip_values_equal(curExplicitMain, targetExplicitDips)) {
                        ctx.anyLayoutPropWritten = true;
                        if (m_rollback.set_property(
                                h, pipMainProp,
                                PropertyValue::from(winrt::box_value(targetExplicitDips)))) {
                            itOrigin->second.appliedMainDips = std::isnan(targetExplicitDips)
                                ? -1.0 : targetExplicitDips;
                        }
                    }
                }
            }
        }
        {
            FitSettleState& retrySt = m_fitSettleByMonitor[ctx.monitorKey];
            if (anyPipImpossibleOverlap) {
                if (retrySt.pipRetryCount < 4) {
                    ++retrySt.pipRetryCount;
                    schedule_layout_refresh(60);
                }
            } else {
                retrySt.pipRetryCount = 0;
            }
            if (ctx.hasUnarrangedElement) {
                if (retrySt.unarrangedRetryCount < 6) {
                    ++retrySt.unarrangedRetryCount;
                    schedule_layout_refresh(40);
                }
            } else {
                retrySt.unarrangedRetryCount = 0;
            }
        }
        if (pass.mode == LayoutMode::Docked && ctx.anyLayoutPropWritten) {
            schedule_layout_refresh(24);
        }
    } else {
        for (const auto& [h, fe] : ctx.appChromeTargets) {
            (void)fe;
            if (m_rollback.has_element(h)) m_rollback.rollback_element(h);
        }
        for (const auto& [h, fe] : ctx.trayChromeTargets) {
            (void)fe;
            if (m_rollback.has_element(h)) m_rollback.rollback_element(h);
        }
        for (const auto& pipTarget : ctx.runningIndicatorTargets) {
            if (m_rollback.has_element(pipTarget.handle)) m_rollback.rollback_element(pipTarget.handle);
            m_pipOriginByHandle.erase(pipTarget.handle);
            m_loggedPipOverlapHandles.erase(pipTarget.handle);
        }
        apply_element_corner_radius(ctx.appChromeTargets, pass.cfg.baseLayout.appButtons);
        apply_element_corner_radius(pass.get_role_elements(rolesMap, TaskbarNodeRole::StartButton), pass.cfg.baseLayout.startButton);
        apply_element_corner_radius(pass.get_role_elements(rolesMap, TaskbarNodeRole::ControlCenterButton), pass.cfg.baseLayout.trayArea);
        apply_element_corner_radius(pass.get_role_elements(rolesMap, TaskbarNodeRole::NotificationCenterButton), pass.cfg.baseLayout.notificationArea);
    }

    // Suppress opaque native BackgroundElement fill in ALL 4 modes (including Docked) so
    // active apps never show a muddy native circle or sharp square on top of Roundly glass.
    for (const auto& [h, fe] : ctx.appChromeTargets) {
        (void)fe;
        try {
            double curOpacity = 1.0;
            if (auto ui = fe.try_as<wux::UIElement>()) {
                curOpacity = ui.Opacity();
            }
            const bool trackedOpacity = m_rollback.has_property(h, kPropOpacity);
            if (native_background_fill_needs_sanitize(pass.mode, trackedOpacity, curOpacity)) {
                ctx.anyLayoutPropWritten = true;
                m_rollback.set_property(
                    h, kPropOpacity,
                    PropertyValue::from(winrt::box_value(kNativeBackgroundFillOpacity)));
            }
        } catch (...) {
        }
    }
}

void RoundlyTapSite::run_root_fitcheck_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    // [FITCHECK] lightweight geometry, VSM border, real 2 DIP clearance & circle containment check
    // Emit only once XAML Arrange & implicit transitions have settled after property writes.
    if (ctx.layoutCommit.accepted && pass.mode != LayoutMode::Docked) {
        std::string boxSig;
        boxSig.reserve(1024);
        append_fit_elements_sig(boxSig, ctx.bgCalcInput.elements, TaskbarElementKind::ShowDesktop);
        for (const auto& pipTarget : ctx.runningIndicatorTargets) {
            const auto& fe = pipTarget.fe;
            if (!ctx.is_effectively_visible(fe)) continue;
            const Box pb = ctx.measure_box_in_ref(fe);
            if (!pb.valid()) continue;
            char sbuf[48]{};
            std::snprintf(sbuf, sizeof(sbuf), "p:%ld,%ld,%ld,%ld;",
                std::lround(pb.x), std::lround(pb.y),
                std::lround(pb.w), std::lround(pb.h));
            boxSig += sbuf;
        }
        FitSettleState& fitSettle = m_fitSettleByMonitor[ctx.monitorKey];
        FitSettleInput settleIn{};
        settleIn.configRev = pass.configRev;
        settleIn.mode = static_cast<uint32_t>(pass.mode);
        settleIn.shapeCount = ctx.layoutFrame.shapeCount;
        settleIn.mutatingState = ctx.anyLayoutPropWritten;
        settleIn.nowTickMs = static_cast<uint64_t>(GetTickCount64());
        settleIn.boxSig = std::move(boxSig);
        settleIn.sampleFirstFrame = ctx.animNewTransition;
        settleIn.firstFrameOk = ctx.animFirstFrameOk;
        const FitSettleDecision settleDec = evaluate_fitcheck_settle(fitSettle, settleIn);
        if (settleDec.needRefresh) {
            schedule_layout_refresh((std::max)(static_cast<DWORD>(settleDec.refreshDelayMs), static_cast<DWORD>(200u)));
        }
        const bool readyForFitcheck = settleDec.readyForFitcheck;
        if (readyForFitcheck) {
        int viol = 0;
        int vsmBorderOverride = 0;
        std::string firstViolDiag;
        auto record_viol = [&](const char* what, int kind, const Box& b, const Box& refB) {
            ++viol;
            if (firstViolDiag.empty()) {
                char buf[160]{};
                std::snprintf(
                    buf, sizeof(buf),
                    "%s(k=%d box=[%.0f,%.0f %.0fx%.0f] ref=[%.0f,%.0f %.0fx%.0f])",
                    what, kind, b.x, b.y, b.w, b.h, refB.x, refB.y, refB.w, refB.h);
                firstViolDiag = buf;
            }
        };
        auto check_border_vsm = [&](const std::vector<std::pair<uint64_t, wux::FrameworkElement>>& list) {
            for (const auto& [h, fe] : list) {
                (void)h;
                if (auto b = fe.try_as<wux::Controls::Border>()) {
                    const auto bt = b.BorderThickness();
                    if (bt.Left > 0.01 || bt.Top > 0.01 || bt.Right > 0.01 || bt.Bottom > 0.01) {
                        ++vsmBorderOverride;
                    }
                }
            }
        };
        check_border_vsm(ctx.appChromeTargets);
        check_border_vsm(ctx.trayChromeTargets);

        auto find_shape_for_box = [&](const Box& b) -> const RoundlyShapeRect* {
            const float cx = b.x + b.w * 0.5f;
            const float cy = b.y + b.h * 0.5f;
            const RoundlyShapeRect* best = nullptr;
            float bestDist = 1e30f;
            for (uint32_t si = 0; si < ctx.layoutFrame.shapeCount; ++si) {
                const auto& s = ctx.layoutFrame.shapes[si];
                const float scx = s.x + s.w * 0.5f;
                const float scy = s.y + s.h * 0.5f;
                const float d2 = (cx - scx) * (cx - scx) + (cy - scy) * (cy - scy);
                const float searchTolPx = anim_sync::fitcheck_tolerance_px(4.0f, ctx.dpiScale);
                if (cx >= s.x - searchTolPx && cx <= s.x + s.w + searchTolPx &&
                    cy >= s.y - searchTolPx && cy <= s.y + s.h + searchTolPx) {
                    if (d2 < bestDist) {
                        bestDist = d2;
                        best = &s;
                    }
                }
            }
            return best;
        };

        for (const auto& me : ctx.bgCalcInput.elements) {
            if (me.kind == TaskbarElementKind::ShowDesktop) {
                continue;
            }
            // P2-2: filter DWM close-animation frames (off-screen box or icon content
            // displaced > 3 DIP from its settled slot) so FITCHECK stays viol=0.
            if (me.x < 0.0f || me.y < 0.0f) {
                continue;
            }
            const anim_sync::RectF outerR{ me.x, me.y, me.w, me.h };
            if (!outerR.valid()) {
                continue;
            }
            const bool chromeSettled = !me.chrome.valid() ||
                anim_sync::fitcheck_box_settled(
                    anim_sync::RectF{ me.chrome.x, me.chrome.y, me.chrome.w, me.chrome.h },
                    outerR, ctx.dpiScale);
            const bool contentSettled = !me.content.valid() ||
                anim_sync::fitcheck_box_settled(
                    anim_sync::RectF{ me.content.x, me.content.y, me.content.w, me.content.h },
                    outerR, ctx.dpiScale);
            if (me.chrome.valid() && chromeSettled) {
                if (const auto* sh = find_shape_for_box(me.chrome)) {
                    if (!anim_sync::fitcheck_box_within_shape(
                            anim_sync::RectF{ me.chrome.x, me.chrome.y, me.chrome.w, me.chrome.h },
                            anim_sync::RectF{ sh->x, sh->y, sh->w, sh->h },
                            1.5f, ctx.dpiScale)) {
                        record_viol("ch", static_cast<int>(me.kind), me.chrome, Box{ sh->x, sh->y, sh->w, sh->h });
                    }
                }
            }
            if (me.content.valid() && contentSettled) {
                if (const auto* sh = find_shape_for_box(me.content)) {
                    if (!anim_sync::fitcheck_box_within_shape(
                            anim_sync::RectF{ me.content.x, me.content.y, me.content.w, me.content.h },
                            anim_sync::RectF{ sh->x, sh->y, sh->w, sh->h },
                            1.0f, ctx.dpiScale)) {
                        record_viol("cnt", static_cast<int>(me.kind), me.content, Box{ sh->x, sh->y, sh->w, sh->h });
                    }
                }
            }
        }

        const float minPipClearPx = roundly::kPipIconClearanceDips * ctx.dpiScale;
        for (const auto& pipTarget : ctx.runningIndicatorTargets) {
            const uint64_t h = pipTarget.handle;
            const auto& fe = pipTarget.fe;
            if (!ctx.is_effectively_visible(fe)) continue;
            const Box pb = ctx.measure_box_in_ref(fe);
            if (!pb.valid()) continue;
            if (pb.x < 0.0f || pb.y < 0.0f) continue;

            // Resolve owning button first so sliding-out / off-screen buttons skip all
            // FITCHECK checks (pip, pip_circle, pip_clr) during DWM close animations.
            const MeasuredElement* pipBtnMe = (pipTarget.ownerElemIndex < ctx.bgCalcInput.elements.size())
                ? &ctx.bgCalcInput.elements[pipTarget.ownerElemIndex]
                : nullptr;
            if (!pipBtnMe && !is_synthetic_handle(h)) {
                for (uint64_t anc : pass.treeSnap.ancestor_handles(h, false)) {
                    auto itEl = ctx.bgElemByHandle.find(anc);
                    if (itEl != ctx.bgElemByHandle.end()) {
                        pipBtnMe = &ctx.bgCalcInput.elements[itEl->second];
                        break;
                    }
                }
            }
            if (!pipBtnMe) {
                try {
                    wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(fe);
                    for (int depth = 0; cur && depth < 6; ++depth) {
                        if (const void* cid = com_identity(cur)) {
                            if (auto itCid = ctx.comIdToElemIndex.find(cid); itCid != ctx.comIdToElemIndex.end()) {
                                pipBtnMe = &ctx.bgCalcInput.elements[itCid->second];
                                break;
                            }
                        }
                        cur = wux::Media::VisualTreeHelper::GetParent(cur);
                    }
                } catch (...) {
                }
            }
            if (pipBtnMe) {
                if (pipBtnMe->x < 0.0f || pipBtnMe->y < 0.0f) continue;
                if (pipBtnMe->content.valid()) {
                    const anim_sync::RectF btnOuter{
                        pipBtnMe->x, pipBtnMe->y, pipBtnMe->w, pipBtnMe->h };
                    if (!anim_sync::fitcheck_box_settled(
                            anim_sync::RectF{ pipBtnMe->content.x, pipBtnMe->content.y, pipBtnMe->content.w, pipBtnMe->content.h },
                            btnOuter, ctx.dpiScale)) {
                        continue;
                    }
                }
            }

            const RoundlyShapeRect* pipShape = find_shape_for_box(pb);
            if (pipShape) {
                const RoundlyShapeRect& sh = *pipShape;
                const Box sb{ sh.x, sh.y, sh.w, sh.h };
                const float tolPx = anim_sync::fitcheck_tolerance_px(1.0f, ctx.dpiScale);
                if (!anim_sync::fitcheck_box_within_shape(
                        anim_sync::RectF{ pb.x, pb.y, pb.w, pb.h },
                        anim_sync::RectF{ sh.x, sh.y, sh.w, sh.h },
                        1.0f, ctx.dpiScale)) {
                    record_viol("pip", -1, pb, sb);
                } else if (sh.squircleExp <= 2.01f &&
                           std::fabs(sh.w - sh.h) <= anim_sync::fitcheck_tolerance_px(2.0f, ctx.dpiScale) &&
                           std::fabs(sh.cornerRadius - (std::min)(sh.w, sh.h) * 0.5f) <= anim_sync::fitcheck_tolerance_px(2.0f, ctx.dpiScale)) {
                    const float cx = sh.x + sh.w * 0.5f;
                    const float cy = sh.y + sh.h * 0.5f;
                    const float rCircle = (std::min)(sh.w, sh.h) * 0.5f + tolPx;
                    const float corners[4][2] = {
                        { pb.x, pb.y },
                        { pb.x + pb.w, pb.y },
                        { pb.x, pb.y + pb.h },
                        { pb.x + pb.w, pb.y + pb.h }
                    };
                    for (const auto& c : corners) {
                        const float dx = c[0] - cx;
                        const float dy = c[1] - cy;
                        if (dx * dx + dy * dy > rCircle * rCircle) {
                            record_viol("pip_circle", -1, pb, sb);
                            break;
                        }
                    }
                }
            }

            // Verify balanced icon clearance without badge overlap. Tight corridors accept
            // >= max(1, round(1 DIP)) while still flagging real overlaps and glass overhang.
            if (pipBtnMe && pipBtnMe->content.valid()) {
                float clr = minPipClearPx;
                float overhangPx = 1e9f;
                float corridorPx = 1e9f;
                const float shapeStartCross = pipShape ? (ctx.vertical ? pipShape->x : pipShape->y) : 0.0f;
                const float shapeEndCross = pipShape
                    ? (ctx.vertical ? (pipShape->x + pipShape->w) : (pipShape->y + pipShape->h))
                    : (ctx.vertical ? ctx.bgWidthPx : ctx.bgHeightPx);
                switch (ctx.edge) {
                    case TaskbarEdge::Left:
                        clr = pipBtnMe->content.x - (pb.x + pb.w);
                        overhangPx = pb.x - shapeStartCross;
                        corridorPx = pipBtnMe->content.x - shapeStartCross;
                        break;
                    case TaskbarEdge::Right:
                        clr = pb.x - (pipBtnMe->content.x + pipBtnMe->content.w);
                        overhangPx = shapeEndCross - (pb.x + pb.w);
                        corridorPx = shapeEndCross - (pipBtnMe->content.x + pipBtnMe->content.w);
                        break;
                    case TaskbarEdge::Top:
                        clr = pipBtnMe->content.y - (pb.y + pb.h);
                        overhangPx = pb.y - shapeStartCross;
                        corridorPx = pipBtnMe->content.y - shapeStartCross;
                        break;
                    case TaskbarEdge::Bottom:
                    default:
                        clr = pb.y - (pipBtnMe->content.y + pipBtnMe->content.h);
                        overhangPx = shapeEndCross - (pb.y + pb.h);
                        corridorPx = shapeEndCross - (pipBtnMe->content.y + pipBtnMe->content.h);
                        break;
                }
                const float tightClearPx = (std::max)(1.0f, std::round(1.0f * ctx.dpiScale));
                const float idealGapPx = std::ceil(1.5f * ctx.dpiScale);
                const bool tightCorridor = corridorPx <
                    static_cast<float>(ctx.fitPlan.pipThickPx) + 2.0f * idealGapPx;
                const float requiredClearPx = tightCorridor ? tightClearPx : minPipClearPx;
                const float clearTol = tightCorridor ? 0.25f : 1.0f;
                if (clr <= 0.0f || overhangPx < 1.0f || clr < requiredClearPx - clearTol) {
                    record_viol("pip_clr", static_cast<int>(std::lround(clr)), pb, pipBtnMe->content);
                }
            }
        }

        std::string fitKey =
            "m=" + std::to_string(static_cast<uint32_t>(pass.mode)) +
            " n=" + std::to_string(ctx.layoutFrame.shapeCount) +
            " band=" + std::to_string(ctx.fitPlan.bandPx) +
            " ch=" + std::to_string(ctx.fitPlan.chromePx) +
            " cir=" + std::to_string(ctx.fitPlan.circlePx) +
            " mg=" + std::to_string(ctx.fitPlan.marginPx) +
            " viol=" + std::to_string(viol) +
            " vsm=" + std::to_string(vsmBorderOverride) +
            " ff=" + std::to_string(settleDec.firstFrameViolation ? 1 : 0);
        auto itFit = m_lastFitcheckByMonitor.find(ctx.monitorKey);
        if (itFit == m_lastFitcheckByMonitor.end() || itFit->second != fitKey) {
            m_lastFitcheckByMonitor[ctx.monitorKey] = fitKey;
            std::string line = "[FITCHECK] mon=" + std::to_string(ctx.monitorKey) + " " + fitKey;
            if (!firstViolDiag.empty()) {
                line += " diag=" + firstViolDiag;
            }
            queue_tap_log(line);
        }
        }
    } else if (ctx.layoutCommit.accepted) {
        m_lastFitcheckByMonitor.erase(ctx.monitorKey);
        m_fitSettleByMonitor.erase(ctx.monitorKey);
    }
}

} // namespace roundly::tap::detail
