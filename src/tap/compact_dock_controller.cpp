#include "compact_dock_controller.h"
#include "anim_sync.h"
#include "roundly_appearance.h"
#include "roundly_preset_codec.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.UI.Xaml.Controls.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace roundly::tap {

namespace wf = winrt::Windows::Foundation;
namespace wux = winrt::Windows::UI::Xaml;

namespace {

bool is_non_identity_transform(const wux::Media::Transform& xf) noexcept {
    if (!xf) return false;
    try {
        if (auto tt = xf.try_as<wux::Media::TranslateTransform>()) {
            return std::fabs(tt.X()) > 0.05 || std::fabs(tt.Y()) > 0.05;
        }
        if (auto mt = xf.try_as<wux::Media::MatrixTransform>()) {
            const auto m = mt.Matrix();
            return std::fabs(m.M11 - 1.0) > 1e-3 || std::fabs(m.M22 - 1.0) > 1e-3 ||
                   std::fabs(m.M12) > 1e-3 || std::fabs(m.M21) > 1e-3 ||
                   std::fabs(m.OffsetX) > 0.05 || std::fabs(m.OffsetY) > 0.05;
        }
        return true;
    } catch (...) {
        return true;
    }
}

template <typename T>
const void* com_identity(const T& obj) noexcept {
    if (!obj) return nullptr;
    try {
        if (auto unk = obj.template try_as<winrt::Windows::Foundation::IUnknown>()) {
            return winrt::get_abi(unk);
        }
        return winrt::get_abi(obj);
    } catch (...) {
        return winrt::get_abi(obj);
    }
}

bool inspect_transform_slot(
    const wux::FrameworkElement& el,
    const wux::Media::TranslateTransform& expectedTx,
    bool weApplied,
    bool vertical,
    float dpiScale,
    int32_t& outCurPx,
    bool& outForeignConflict,
    bool& outClobbered) noexcept {
    outCurPx = 0;
    outForeignConflict = false;
    outClobbered = false;
    if (!el) return false;

    try {
        const wf::IInspectable curLocal = el.ReadLocalValue(wux::UIElement::RenderTransformProperty());
        const wf::IInspectable unset = wux::DependencyProperty::UnsetValue();
        const bool isUnset = (!curLocal || com_identity(curLocal) == com_identity(unset) || curLocal == unset);
        const wux::Media::Transform curXf = el.RenderTransform();

        if (weApplied && expectedTx) {
            if (curXf && com_identity(curXf) == com_identity(expectedTx)) {
                const double valDips = vertical ? expectedTx.Y() : expectedTx.X();
                outCurPx = static_cast<int32_t>(std::lround(valDips * dpiScale));
                return true;
            }
            outClobbered = true;
            outForeignConflict = (!isUnset || is_non_identity_transform(curXf));
            return false;
        }

        outForeignConflict = (!isUnset || is_non_identity_transform(curXf));
        return !outForeignConflict;
    } catch (...) {
        outForeignConflict = true;
        return false;
    }
}

bool is_descendant_in_index(
    const XamlTreeIndex* tree,
    uint64_t ancestorHandle,
    uint64_t nodeHandle) noexcept {
    if (!tree || ancestorHandle == 0 || nodeHandle == 0) return false;
    if (ancestorHandle == nodeHandle) return true;
    const auto ancestors = tree->ancestor_handles(nodeHandle, false);
    for (uint64_t h : ancestors) {
        if (h == ancestorHandle) return true;
    }
    return false;
}

bool has_restrictive_clip(const wux::UIElement& el, float windowMainPx, bool vertical, float dpiScale) noexcept {
    if (!el) return false;
    try {
        const auto clip = el.Clip();
        if (!clip) return false;
        const wf::Rect bounds = clip.Bounds();
        const float clipMain = (vertical ? bounds.Height : bounds.Width) * dpiScale;
        return clipMain < windowMainPx - 2.0f;
    } catch (...) {
        return true;
    }
}

bool has_ancestor_restrictive_clip(
    const wux::DependencyObject& start,
    const wux::DependencyObject& stopBefore,
    float windowMainPx,
    bool vertical,
    float dpiScale) noexcept {
    if (!start) return false;
    try {
        const void* stopId = com_identity(stopBefore);
        wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(start);
        for (int depth = 0; cur && depth < 12; ++depth) {
            if (stopId && com_identity(cur) == stopId) {
                break;
            }
            if (auto uie = cur.try_as<wux::UIElement>()) {
                if (has_restrictive_clip(uie, windowMainPx, vertical, dpiScale)) {
                    return true;
                }
            }
            cur = wux::Media::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {
        return true;
    }
    return false;
}

uint64_t find_handle_for_object(
    const wux::DependencyObject& obj,
    const XamlTreeIndex* tree,
    uint64_t childHint) noexcept {
    if (!obj || !tree) return 0;
    const std::wstring targetType(winrt::get_class_name(obj));
    const auto fe = obj.try_as<wux::FrameworkElement>();
    const std::wstring targetName = fe ? std::wstring(fe.Name()) : std::wstring();

    if (const XamlNodeInfo* childNode = tree->find(childHint)) {
        if (childNode->parentHandle != 0) {
            if (const XamlNodeInfo* p = tree->find(childNode->parentHandle)) {
                if (SelectorEngine::type_matches(p->type, targetType) &&
                    (targetName.empty() || p->name == targetName)) {
                    return p->handle;
                }
            }
        }
    }
    return 0;
}

bool has_any_native_pointer_capture(
    const wux::FrameworkElement& frameEl,
    const wux::FrameworkElement& repeaterEl,
    const wux::FrameworkElement& trayEl) noexcept {
    auto check_el = [](const wux::FrameworkElement& fe) -> bool {
        if (!fe) return false;
        try {
            auto caps = fe.PointerCaptures();
            return caps && caps.Size() > 0;
        } catch (...) {
            return false;
        }
    };
    return check_el(frameEl) || check_el(repeaterEl) || check_el(trayEl);
}

bool is_lbutton_down_in_window(HWND hwnd) noexcept {
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) return false;
    if (!hwnd || !IsWindow(hwnd)) return false;
    POINT pt{};
    RECT rc{};
    if (!GetCursorPos(&pt) || !GetWindowRect(hwnd, &rc)) return false;
    return PtInRect(&rc, pt) != FALSE;
}

void fnv1a_mix_bytes(uint64_t& h, const void* data, size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ull;
    }
}

template <typename T>
void fnv1a_mix(uint64_t& h, const T& v) noexcept {
    fnv1a_mix_bytes(h, &v, sizeof(T));
}

void fnv1a_mix_qfloat(uint64_t& h, float v) noexcept {
    const int32_t q = static_cast<int32_t>(std::lround(v));
    fnv1a_mix(h, q);
}

bool apply_translate_transform(
    uint64_t rootH,
    uint64_t handle,
    const wux::FrameworkElement& el,
    wux::Media::TranslateTransform& txSlot,
    double dxDips,
    double dyDips,
    PropertyRollbackJournal& rollback) noexcept {
    if (!el || handle == 0) return false;
    try {
        if (!txSlot) {
            txSlot = wux::Media::TranslateTransform();
        }
        txSlot.X(dxDips);
        txSlot.Y(dyDips);

        const wux::Media::Transform cur = el.RenderTransform();
        if (cur && com_identity(cur) == com_identity(txSlot)) {
            return true;
        }
        return rollback.set_compact_property(
            rootH,
            handle,
            kPropRenderTransform,
            PropertyValue::from(txSlot.as<wf::IInspectable>()));
    } catch (...) {
        return false;
    }
}

void shift_box_main(Box& b, float delta, bool vertical) noexcept {
    if (!b.valid()) return;
    if (vertical) b.y += delta;
    else b.x += delta;
}

void shift_element_main(MeasuredElement& me, float delta, bool vertical) noexcept {
    if (std::fabs(delta) < 1e-4f) return;
    if (vertical) me.y += delta;
    else me.x += delta;
    shift_box_main(me.chrome, delta, vertical);
    shift_box_main(me.content, delta, vertical);
}

void main_span_of(const MeasuredElement& me, bool vertical, float& out0, float& out1) noexcept {
    out0 = vertical ? me.y : me.x;
    out1 = vertical ? (me.y + me.h) : (me.x + me.w);
}

} // namespace

// =============================================================================
// HwndRgnDeduplicator
// =============================================================================

bool HwndRgnDeduplicator::apply_rgn(HWND hwnd, RgnResult& rgn) noexcept {
    if (!hwnd || !IsWindow(hwnd)) return false;
    const HANDLE ownerToken = reinterpret_cast<HANDLE>(this);
    const wchar_t* ownerProp = L"Roundly.HwndRgnOwner";

    auto found = m_entries.find(hwnd);
    if (found != m_entries.end() && GetPropW(hwnd, ownerProp) != ownerToken) {
        // The HWND was destroyed and its numeric handle reused. The old entry
        // belongs to another window lifetime and must never be restored here.
        m_entries.erase(found);
    }

    auto& entry = m_entries[hwnd];
    if (!entry.hasSavedOriginal) {
        HRGN orig = CreateRectRgn(0, 0, 0, 0);
        if (!orig) return false;
        const int rgnType = GetWindowRgn(hwnd, orig);
        if (rgnType == 0) {
            DeleteObject(orig);
            entry.origWasCustom = false;
            entry.origHrgn = nullptr;
        } else {
            entry.origWasCustom = true;
            entry.origHrgn = orig;
        }
        if (!SetPropW(hwnd, ownerProp, ownerToken)) {
            if (entry.origHrgn) DeleteObject(entry.origHrgn);
            m_entries.erase(hwnd);
            return false;
        }
        entry.hasSavedOriginal = true;
        entry.lastWasCustom = entry.origWasCustom;
        if (entry.origWasCustom && entry.origHrgn) {
            HRGN copy = CreateRectRgn(0, 0, 0, 0);
            if (copy && CombineRgn(copy, entry.origHrgn, nullptr, RGN_COPY) != ERROR) {
                entry.lastAppliedHrgn = copy;
            } else if (copy) {
                DeleteObject(copy);
            }
        }
    }

    const bool wantCustom = rgn.useCustomRgn && (rgn.hrgn != nullptr);
    if (!wantCustom) {
        if (!entry.lastWasCustom && !entry.lastAppliedHrgn) {
            return true; // Deduplicated: already full/unclipped window region
        }
        if (entry.lastAppliedHrgn) {
            DeleteObject(entry.lastAppliedHrgn);
            entry.lastAppliedHrgn = nullptr;
        }
        if (entry.origWasCustom && entry.origHrgn) {
            HRGN restored = CreateRectRgn(0, 0, 0, 0);
            HRGN copy = CreateRectRgn(0, 0, 0, 0);
            if (!restored || !copy || CombineRgn(restored, entry.origHrgn, nullptr, RGN_COPY) == ERROR ||
                CombineRgn(copy, entry.origHrgn, nullptr, RGN_COPY) == ERROR) {
                if (restored) DeleteObject(restored);
                if (copy) DeleteObject(copy);
                return false;
            }
            if (!SetWindowRgn(hwnd, restored, TRUE)) {
                DeleteObject(restored);
                DeleteObject(copy);
                return false;
            }
            entry.lastAppliedHrgn = copy;
            entry.lastWasCustom = true;
            return true;
        }
        entry.lastWasCustom = false;
        return SetWindowRgn(hwnd, nullptr, TRUE) != 0;
    }

    HRGN candidate = rgn.hrgn;
    if (entry.lastWasCustom && entry.lastAppliedHrgn && EqualRgn(candidate, entry.lastAppliedHrgn) != FALSE) {
        rgn.reset();
        return true; // Deduplicated: identical HRGN
    }

    HRGN copy = CreateRectRgn(0, 0, 0, 0);
    if (copy) {
        if (CombineRgn(copy, candidate, nullptr, RGN_COPY) == ERROR) {
            DeleteObject(copy);
            copy = nullptr;
        }
    }

    HRGN owned = rgn.release_hrgn();
    if (!SetWindowRgn(hwnd, owned, TRUE)) {
        DeleteObject(owned);
        if (copy) DeleteObject(copy);
        return false;
    }

    if (entry.lastAppliedHrgn) {
        DeleteObject(entry.lastAppliedHrgn);
    }
    entry.lastAppliedHrgn = copy;
    entry.lastWasCustom = true;
    return true;
}

void HwndRgnDeduplicator::restore_hwnd(HWND hwnd) noexcept {
    auto it = m_entries.find(hwnd);
    if (it == m_entries.end()) return;
    Entry& entry = it->second;
    const wchar_t* ownerProp = L"Roundly.HwndRgnOwner";
    const bool ownsWindow = GetPropW(hwnd, ownerProp) == reinterpret_cast<HANDLE>(this);

    if (ownsWindow && hwnd && IsWindow(hwnd)) {
        if (entry.origWasCustom && entry.origHrgn) {
            HRGN copy = CreateRectRgn(0, 0, 0, 0);
            if (copy && CombineRgn(copy, entry.origHrgn, nullptr, RGN_COPY) != ERROR) {
                if (!SetWindowRgn(hwnd, copy, TRUE)) {
                    DeleteObject(copy);
                }
            } else {
                if (copy) DeleteObject(copy);
                SetWindowRgn(hwnd, nullptr, TRUE);
            }
        } else if (entry.lastWasCustom || entry.lastAppliedHrgn) {
            SetWindowRgn(hwnd, nullptr, TRUE);
        }
    }
    if (ownsWindow) RemovePropW(hwnd, ownerProp);

    if (entry.origHrgn) {
        DeleteObject(entry.origHrgn);
        entry.origHrgn = nullptr;
    }
    if (entry.lastAppliedHrgn) {
        DeleteObject(entry.lastAppliedHrgn);
        entry.lastAppliedHrgn = nullptr;
    }
    m_entries.erase(it);
}

void HwndRgnDeduplicator::restore_all() noexcept {
    std::vector<HWND> hwnds;
    hwnds.reserve(m_entries.size());
    for (const auto& [h, _] : m_entries) {
        hwnds.push_back(h);
    }
    for (HWND h : hwnds) {
        restore_hwnd(h);
    }
}

// =============================================================================
// CompactDockController::RootContext
// =============================================================================

void CompactDockController::RootContext::detach_events() noexcept {
    try {
        if (auto rep = watchedRepeater.get()) {
            if (repeaterSizeToken.value != 0) rep.SizeChanged(repeaterSizeToken);
        }
    } catch (...) {
    }
    repeaterSizeToken = {};
    watchedRepeater = nullptr;

    try {
        if (auto tr = watchedTray.get()) {
            if (traySizeToken.value != 0) tr.SizeChanged(traySizeToken);
        }
    } catch (...) {
    }
    traySizeToken = {};
    watchedTray = nullptr;

    try {
        if (auto fr = watchedFrame.get()) {
            if (oneShotLayoutToken.value != 0) fr.LayoutUpdated(oneShotLayoutToken);
        }
    } catch (...) {
    }
    oneShotLayoutToken = {};
    watchedFrame = nullptr;
    layoutHookArmed = false;

    try {
        if (auto host = pointerHost.get()) {
            if (pressedHandler) host.RemoveHandler(wux::UIElement::PointerPressedEvent(), pressedHandler);
            if (releasedHandler) {
                host.RemoveHandler(wux::UIElement::PointerReleasedEvent(), releasedHandler);
                host.RemoveHandler(wux::UIElement::PointerCanceledEvent(), releasedHandler);
                host.RemoveHandler(wux::UIElement::PointerExitedEvent(), releasedHandler);
            }
            if (captureLostHandler) host.RemoveHandler(wux::UIElement::PointerCaptureLostEvent(), captureLostHandler);
        }
    } catch (...) {
    }
    pressedHandler = nullptr;
    releasedHandler = nullptr;
    captureLostHandler = nullptr;
    pointerHost = nullptr;
    pointerHooksArmed = false;
    pointerDragActive = false;
}

void CompactDockController::RootContext::clear_transforms() noexcept {
    trayTx = nullptr;
    showDesktopTx = nullptr;
    clockTx = nullptr;
    startTxs.clear();
    appTxs.clear();
    appliedAppsPx = 0;
    appliedTrayPx = 0;
    appliedStartRelPx = 0;
    appliedShowDesktopPx = 0;
    appliedClockRelPx = 0;
    showDesktopCounterShifted = false;
}

// =============================================================================
// CompactDockController
// =============================================================================

void CompactDockController::ensure_root_events(RootContext& ctx, const CompactDockRootRequest& req) noexcept {
    try {
        if (req.repeaterEl) {
            auto curRep = ctx.watchedRepeater.get();
            if (!curRep || com_identity(curRep) != com_identity(req.repeaterEl)) {
                if (curRep && ctx.repeaterSizeToken.value != 0) {
                    curRep.SizeChanged(ctx.repeaterSizeToken);
                }
                ctx.watchedRepeater = winrt::make_weak(req.repeaterEl);
                const uint64_t rh = req.rootH;
                auto sched = req.scheduleRefresh;
                ctx.repeaterSizeToken = req.repeaterEl.SizeChanged(wux::SizeChangedEventHandler(
                    [this, rh, sched](wf::IInspectable const&, wux::SizeChangedEventArgs const&) {
                        notify_structural_change(rh);
                        if (sched) sched(20);
                    }));
            }
        }

        if (req.trayFrameEl) {
            auto curTray = ctx.watchedTray.get();
            if (!curTray || com_identity(curTray) != com_identity(req.trayFrameEl)) {
                if (curTray && ctx.traySizeToken.value != 0) {
                    curTray.SizeChanged(ctx.traySizeToken);
                }
                ctx.watchedTray = winrt::make_weak(req.trayFrameEl);
                const uint64_t rh = req.rootH;
                auto sched = req.scheduleRefresh;
                ctx.traySizeToken = req.trayFrameEl.SizeChanged(wux::SizeChangedEventHandler(
                    [this, rh, sched](wf::IInspectable const&, wux::SizeChangedEventArgs const&) {
                        notify_structural_change(rh);
                        if (sched) sched(20);
                    }));
            }
        }

        if (req.taskbarFrame) {
            auto hostUi = req.taskbarFrame.try_as<wux::UIElement>();
            auto curHost = ctx.pointerHost.get();
            if (hostUi && (!curHost || com_identity(curHost) != com_identity(hostUi))) {
                if (curHost) {
                    if (ctx.pressedHandler) curHost.RemoveHandler(wux::UIElement::PointerPressedEvent(), ctx.pressedHandler);
                    if (ctx.releasedHandler) {
                        curHost.RemoveHandler(wux::UIElement::PointerReleasedEvent(), ctx.releasedHandler);
                        curHost.RemoveHandler(wux::UIElement::PointerCanceledEvent(), ctx.releasedHandler);
                        curHost.RemoveHandler(wux::UIElement::PointerExitedEvent(), ctx.releasedHandler);
                    }
                    if (ctx.captureLostHandler) curHost.RemoveHandler(wux::UIElement::PointerCaptureLostEvent(), ctx.captureLostHandler);
                }
                ctx.pointerHost = winrt::make_weak(hostUi);
                const uint64_t rh = req.rootH;
                auto sched = req.scheduleRefresh;
                ctx.pressedHandler = winrt::box_value(wux::Input::PointerEventHandler(
                    [this, rh](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                        auto it = m_contexts.find(rh);
                        if (it != m_contexts.end()) {
                            it->second.pointerDragActive = true;
                        }
                    }));
                ctx.releasedHandler = winrt::box_value(wux::Input::PointerEventHandler(
                    [this, rh, sched](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                        auto it = m_contexts.find(rh);
                        if (it != m_contexts.end() && it->second.pointerDragActive) {
                            it->second.pointerDragActive = false;
                            if (sched) sched(35);
                        }
                    }));
                ctx.captureLostHandler = winrt::box_value(wux::Input::PointerEventHandler(
                    [this, rh, sched](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                        auto it = m_contexts.find(rh);
                        if (it != m_contexts.end() && it->second.pointerDragActive) {
                            it->second.pointerDragActive = false;
                            if (sched) sched(35);
                        }
                    }));
                hostUi.AddHandler(wux::UIElement::PointerPressedEvent(), ctx.pressedHandler, true);
                hostUi.AddHandler(wux::UIElement::PointerReleasedEvent(), ctx.releasedHandler, true);
                hostUi.AddHandler(wux::UIElement::PointerCanceledEvent(), ctx.releasedHandler, true);
                hostUi.AddHandler(wux::UIElement::PointerExitedEvent(), ctx.releasedHandler, true);
                hostUi.AddHandler(wux::UIElement::PointerCaptureLostEvent(), ctx.captureLostHandler, true);
                ctx.pointerHooksArmed = true;
            }
        }
    } catch (...) {
    }
}

void CompactDockController::rollback_context_safely(
    RootContext& ctx,
    PropertyRollbackJournal& rollback,
    const std::unordered_set<uint64_t>& postApplyForeignHandles) noexcept {
    rollback.rollback_compact_root(
        ctx.rootH,
        postApplyForeignHandles.empty() ? nullptr : &postApplyForeignHandles);
    ctx.clear_transforms();
}

void CompactDockController::evaluate_and_apply(
    const CompactDockRootRequest& req,
    PropertyRollbackJournal& rollback,
    CompactDockEvalResult& outResult) noexcept {
    outResult = CompactDockEvalResult{};
    if (req.rootH == 0 || !req.elements) return;

    auto& ctx = m_contexts[req.rootH];
    if (ctx.isApplying) {
        return;
    }
    ctx.rootH = req.rootH;

    // Reset stabilization budget when external structure, monitor, edge, DPI, or config revision changes
    if (ctx.generation != req.treeGeneration ||
        ctx.edge != req.edge ||
        ctx.dpi != req.dpi ||
        ctx.tbHwnd != req.tbHwnd ||
        ctx.lastConfigRev != req.configRevision) {
        ctx.stabilizationChecksRemaining = 2;
        ctx.generation = req.treeGeneration;
        ctx.edge = req.edge;
        ctx.dpi = req.dpi;
        ctx.tbHwnd = req.tbHwnd;
        ctx.monitorKey = req.monitorKey;
        ctx.lastConfigRev = req.configRevision;
        ctx.hasLastHash = false;
        ctx.hasFallbackCandidate = false;
    }

    const bool vertical = RgnCalculator::is_vertical_edge(req.edge);
    const float dpiScale = (std::isfinite(req.dpiScale) && req.dpiScale > 0.0f) ? req.dpiScale : 1.0f;
    ctx.diagNote.clear();

    // 1. Inspect currently attached transforms before touching anything.
    // NOTE: TaskbarFrameRepeater is NEVER transformed because SystemTrayFrame lives inside it
    // structurally on Win11 26300 while DWM composites tray pixels independently; transforming
    // individual Start/Search/App buttons avoids all repeater vs tray compositor desync.
    std::unordered_set<uint64_t> postApplyForeignHandles;

    // Candidate tray move target: start at SystemTrayFrame; promote to tray-only ancestor if clipped
    uint64_t trayMoveHandle = req.trayFrameHandle;
    wux::FrameworkElement trayMoveEl = req.trayFrameEl;
    const wux::DependencyObject bgStopObj = req.bgControl
        ? req.bgControl.try_as<wux::DependencyObject>()
        : (req.taskbarFrame ? req.taskbarFrame.try_as<wux::DependencyObject>() : nullptr);

    if (trayMoveEl && req.trayFrameHandle != 0) {
        try {
            const void* repeaterId = com_identity(req.repeaterEl);
            const void* bgStopId = com_identity(bgStopObj);
            wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(trayMoveEl);
            uint64_t curH = req.trayFrameHandle;
            for (int step = 0; cur && step < 3; ++step) {
                if (repeaterId && com_identity(cur) == repeaterId) break;
                if (bgStopId && com_identity(cur) == bgStopId) break;

                auto curFe = cur.try_as<wux::FrameworkElement>();
                if (!curFe) break;
                const std::wstring cls(winrt::get_class_name(cur));
                const bool isTrayWrapper =
                    SelectorEngine::type_matches(cls, L"ContentPresenter") ||
                    SelectorEngine::type_matches(cls, L"Taskbar.TaskbarExtensionElement");
                if (!isTrayWrapper) break;

                const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
                if (cc != 1) break;

                const uint64_t ancH = find_handle_for_object(cur, req.treeIndex, curH);
                if (ancH == 0) break;

                if (has_restrictive_clip(curFe, req.windowMainPx, vertical, dpiScale)) {
                    trayMoveEl = curFe;
                    trayMoveHandle = ancH;
                    const std::wstring_view shortCls = SelectorEngine::short_type_name(cls);
                    std::string narrowCls;
                    narrowCls.reserve(shortCls.size());
                    for (wchar_t ch : shortCls) {
                        narrowCls.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '?');
                    }
                    ctx.diagNote = "Tray promoted to " + narrowCls;
                }
                curH = ancH;
                cur = wux::Media::VisualTreeHelper::GetParent(cur);
            }
        } catch (...) {
        }
    }

    int32_t curTrayTotal = 0;
    bool trayForeign = false, trayClobbered = false;
    if (trayMoveEl) {
        const bool hadTrayTx = (ctx.trayTx != nullptr && ctx.trayTargetHandle == trayMoveHandle);
        inspect_transform_slot(
            trayMoveEl, ctx.trayTx, hadTrayTx,
            vertical, dpiScale, curTrayTotal, trayForeign, trayClobbered);
        if (hadTrayTx && trayForeign && trayMoveHandle != 0) {
            postApplyForeignHandles.insert(trayMoveHandle);
        }
    }

    std::unordered_map<uint64_t, int32_t> curStartPxByHandle;
    std::vector<uint64_t> startGroupHandles;
    std::unordered_set<uint64_t> activeStartSet;
    startGroupHandles.reserve(req.startGroupElements.size());
    bool startForeign = false, startClobbered = false;
    for (const auto& [sh, sfe] : req.startGroupElements) {
        if (sh == 0 || !sfe) continue;
        startGroupHandles.push_back(sh);
        activeStartSet.insert(sh);
        auto itTx = ctx.startTxs.find(sh);
        const bool hadTx = (itTx != ctx.startTxs.end() && itTx->second != nullptr);
        int32_t px = 0;
        bool fgn = false, clob = false;
        inspect_transform_slot(
            sfe, hadTx ? itTx->second : nullptr, hadTx,
            vertical, dpiScale, px, fgn, clob);
        curStartPxByHandle[sh] = px;
        if (hadTx && fgn) {
            postApplyForeignHandles.insert(sh);
        }
        if (fgn) startForeign = true;
        if (clob) startClobbered = true;
    }

    std::unordered_map<uint64_t, int32_t> curAppPxByHandle;
    std::vector<uint64_t> appGroupHandles;
    std::unordered_set<uint64_t> activeAppSet;
    appGroupHandles.reserve(req.appGroupElements.size());
    bool appsForeign = false, appsClobbered = false;
    for (const auto& [ah, afe] : req.appGroupElements) {
        if (ah == 0 || !afe) continue;
        appGroupHandles.push_back(ah);
        activeAppSet.insert(ah);
        auto itTx = ctx.appTxs.find(ah);
        const bool hadTx = (itTx != ctx.appTxs.end() && itTx->second != nullptr);
        int32_t px = 0;
        bool fgn = false, clob = false;
        inspect_transform_slot(
            afe, hadTx ? itTx->second : nullptr, hadTx,
            vertical, dpiScale, px, fgn, clob);
        curAppPxByHandle[ah] = px;
        if (hadTx && fgn) {
            postApplyForeignHandles.insert(ah);
        }
        if (fgn) appsForeign = true;
        if (clob) appsClobbered = true;
    }

    int32_t curShowDesktopRelPx = 0;
    bool sdForeign = false, sdClobbered = false;
    if (req.showDesktopEl) {
        const bool hadSdTx = (ctx.showDesktopTx != nullptr && ctx.showDesktopHandle == req.showDesktopHandle);
        inspect_transform_slot(
            req.showDesktopEl, ctx.showDesktopTx, hadSdTx,
            vertical, dpiScale, curShowDesktopRelPx, sdForeign, sdClobbered);
        if (hadSdTx && sdForeign && req.showDesktopHandle != 0) {
            postApplyForeignHandles.insert(req.showDesktopHandle);
        }
    }

    int32_t curClockRelPx = 0;
    bool clkForeign = false, clkClobbered = false;
    if (req.clockEl) {
        const bool hadClkTx = (ctx.clockTx != nullptr && ctx.clockHandle == req.clockHandle);
        inspect_transform_slot(
            req.clockEl, ctx.clockTx, hadClkTx,
            vertical, dpiScale, curClockRelPx, clkForeign, clkClobbered);
        if (hadClkTx && clkForeign && req.clockHandle != 0) {
            postApplyForeignHandles.insert(req.clockHandle);
        }
    }

    const int32_t curShowDesktopTotal = curTrayTotal + curShowDesktopRelPx;
    const int32_t curClockTotal = curTrayTotal + curClockRelPx;

    auto current_shift_for = [&](const MeasuredElement& me) -> float {
        if (me.kind == TaskbarElementKind::StartButton || me.kind == TaskbarElementKind::SearchOrSystem) {
            auto it = curStartPxByHandle.find(me.handle);
            return (it != curStartPxByHandle.end()) ? static_cast<float>(it->second) : 0.0f;
        }
        if (me.kind == TaskbarElementKind::AppButton || me.kind == TaskbarElementKind::Widgets) {
            auto it = curAppPxByHandle.find(me.handle);
            return (it != curAppPxByHandle.end()) ? static_cast<float>(it->second) : 0.0f;
        }
        if (me.kind == TaskbarElementKind::ShowDesktop) {
            return (req.showDesktopHandle != 0 && me.handle == req.showDesktopHandle)
                ? static_cast<float>(curShowDesktopTotal)
                : static_cast<float>(curTrayTotal);
        }
        if (me.kind == TaskbarElementKind::Clock) {
            return static_cast<float>(curClockTotal);
        }
        return static_cast<float>(curTrayTotal);
    };

    // Unshift all measured elements back to natural coordinates, and filter recycled/off-screen slots
    std::vector<MeasuredElement> natElements;
    natElements.reserve(req.elements->size());
    for (MeasuredElement me : *req.elements) {
        const float curShift = current_shift_for(me);
        shift_element_main(me, -curShift, vertical);
        float m0 = 0.0f, m1 = 0.0f;
        main_span_of(me, vertical, m0, m1);
        if (m1 <= 0.5f || m0 >= req.windowMainPx - 0.5f) {
            continue;
        }
        natElements.push_back(me);
    }
    *req.elements = natElements;

    // 2. If Compact Dock is disabled for this config/preset, unwind ONLY Compact Dock properties cleanly
    if (!req.compactRequested || !req.config || req.config->enabled == 0) {
        ctx.detach_events();
        rollback_context_safely(ctx, rollback, postApplyForeignHandles);
        ctx.inFallback = false;
        ctx.agreeingFrames = 0;
        ctx.hasFallbackCandidate = false;
        ctx.hasLastHash = false;
        outResult.active = false;
        outResult.fallbackReason = CompactDockFallbackReason::Disabled;
        return;
    }

    ensure_root_events(ctx, req);

    // 3. Drag-and-drop / pointer capture freeze: never jump geometry mid-drag
    const bool pointerHeld = ctx.pointerDragActive ||
        has_any_native_pointer_capture(req.taskbarFrame, req.repeaterEl, req.trayFrameEl) ||
        is_lbutton_down_in_window(req.tbHwnd);
    if (anim_sync::compact_drag_freeze_allowed(
            pointerHeld, ctx.hasLastHash, ctx.lastSolution.active,
            appsClobbered, startClobbered, trayClobbered, sdClobbered, clkClobbered)) {
        const int32_t keepAppsTotal = ctx.appliedAppsPx;
        const int32_t keepStartTotal = ctx.appliedAppsPx + ctx.appliedStartRelPx;
        const int32_t keepTrayTotal = ctx.appliedTrayPx;
        const int32_t keepSdTotal = keepTrayTotal + ctx.appliedShowDesktopPx;
        const int32_t keepClkTotal = keepTrayTotal + ctx.appliedClockRelPx;

        for (auto& me : *req.elements) {
            float delta = 0.0f;
            if (me.kind == TaskbarElementKind::StartButton || me.kind == TaskbarElementKind::SearchOrSystem) {
                delta = req.inRepeaterHandles.count(me.handle) ? static_cast<float>(keepStartTotal) : 0.0f;
            } else if (me.kind == TaskbarElementKind::AppButton || me.kind == TaskbarElementKind::Widgets) {
                delta = req.inRepeaterHandles.count(me.handle) ? static_cast<float>(keepAppsTotal) : 0.0f;
            } else if (me.kind == TaskbarElementKind::ShowDesktop) {
                delta = (req.showDesktopHandle != 0 && me.handle == req.showDesktopHandle)
                    ? static_cast<float>(keepSdTotal)
                    : static_cast<float>(keepTrayTotal);
            } else if (me.kind == TaskbarElementKind::Clock) {
                delta = static_cast<float>(keepClkTotal);
            } else {
                delta = static_cast<float>(keepTrayTotal);
            }
            shift_element_main(me, delta, vertical);
        }

        outResult.active = true;
        outResult.appliedAppsOffsetPx = keepAppsTotal;
        outResult.appliedTrayOffsetPx = keepTrayTotal;
        outResult.appliedStartRelOffsetPx = ctx.appliedStartRelPx;
        outResult.appliedShowDesktopOffsetPx = ctx.appliedShowDesktopPx;
        outResult.appliedClockRelOffsetPx = ctx.appliedClockRelPx;
        outResult.showDesktopCounterShifted = ctx.showDesktopCounterShifted;
        outResult.diagNote = "DragFreeze";
        return;
    }

    // 4. Compute natural group bounds [a0, a1] and [t0, t1] + Widgets + Start/Apps protected bounds
    bool hasApps = false;
    bool hasStartGroup = false;
    bool hasAppButtons = false;
    float a0 = 0.0f, a1 = 0.0f;
    float startProtMin = 0.0f, startProtMax = 0.0f;
    float appsProtMin = 0.0f, appsProtMax = 0.0f;

    bool hasTrayChildren = false;
    float t0 = 0.0f, t1 = 0.0f;
    bool hasTrayVis = false;
    float trayVisMin = 0.0f, trayVisMax = 0.0f;
    bool hasClockGroup = false;
    float clkProtMin = 0.0f, clkProtMax = 0.0f;
    float trayProtMin = 0.0f, trayProtMax = 0.0f;
    bool hasTrayNonClock = false;

    bool hasWidgets = false;
    float w0 = 0.0f, w1 = 0.0f;
    bool hasShowDesktop = false;
    float sd0 = 0.0f, sd1 = 0.0f;

    const float halfBand = req.fitPlan ? (static_cast<float>(req.fitPlan->bandPx) * 0.5f) : (19.0f * dpiScale);
    auto accum_span = [](bool& has, float& mn, float& mx, float s0, float s1) {
        if (!has) {
            mn = s0;
            mx = s1;
            has = true;
        } else {
            mn = (std::min)(mn, s0);
            mx = (std::max)(mx, s1);
        }
    };

    for (const auto& me : *req.elements) {
        float m0 = 0.0f, m1 = 0.0f;
        main_span_of(me, vertical, m0, m1);

        if (me.kind == TaskbarElementKind::Widgets && !req.inRepeaterHandles.count(me.handle)) {
            accum_span(hasWidgets, w0, w1, m0, m1);
            continue;
        }

        if (me.kind == TaskbarElementKind::StartButton ||
            me.kind == TaskbarElementKind::SearchOrSystem ||
            me.kind == TaskbarElementKind::AppButton ||
            (me.kind == TaskbarElementKind::Widgets && req.inRepeaterHandles.count(me.handle))) {
            accum_span(hasApps, a0, a1, m0, m1);

            float p0 = 0.0f, p1 = 0.0f;
            if (req.fitPlan && req.config) {
                const auto span = RgnCalculator::compute_protected_main_span(
                    me, req.config->baseLayout, *req.fitPlan, vertical);
                p0 = span.first;
                p1 = span.second;
                accum_span(hasApps, a0, a1, p0, p1);
            } else {
                const Box vb = me.chrome.valid() ? me.chrome : Box{ me.x, me.y, me.w, me.h };
                const float vc = vertical ? (vb.y + vb.h * 0.5f) : (vb.x + vb.w * 0.5f);
                p0 = (std::min)(vertical ? vb.y : vb.x, std::round(vc) - halfBand);
                p1 = (std::max)(vertical ? (vb.y + vb.h) : (vb.x + vb.w), std::round(vc) + halfBand);
            }

            if (me.kind == TaskbarElementKind::AppButton) {
                accum_span(hasAppButtons, appsProtMin, appsProtMax, p0, p1);
            } else if (me.kind == TaskbarElementKind::StartButton || me.kind == TaskbarElementKind::SearchOrSystem) {
                accum_span(hasStartGroup, startProtMin, startProtMax, p0, p1);
            }
            continue;
        }

        if (me.kind == TaskbarElementKind::ShowDesktop) {
            accum_span(hasShowDesktop, sd0, sd1, m0, m1);
            accum_span(hasTrayChildren, t0, t1, m0, m1);
            continue;
        }

        accum_span(hasTrayChildren, t0, t1, m0, m1);
        float tp0 = m0, tp1 = m1;
        if (req.fitPlan && req.config) {
            const auto span = RgnCalculator::compute_protected_main_span(
                me, req.config->baseLayout, *req.fitPlan, vertical);
            tp0 = span.first;
            tp1 = span.second;
            accum_span(hasTrayVis, trayVisMin, trayVisMax, tp0, tp1);
        }
        if (me.kind == TaskbarElementKind::Clock) {
            accum_span(hasClockGroup, clkProtMin, clkProtMax, tp0, tp1);
        } else {
            accum_span(hasTrayNonClock, trayProtMin, trayProtMax, tp0, tp1);
        }
    }

    // Prefer SystemTrayFrame outer bounds for [t0, t1] (including visible ShowDesktop)
    const wux::UIElement refUiEl = req.bgControl
        ? req.bgControl.try_as<wux::UIElement>()
        : (req.taskbarFrame ? req.taskbarFrame.try_as<wux::UIElement>() : nullptr);
    if (req.trayFrameEl && refUiEl) {
        try {
            const double aw = req.trayFrameEl.ActualWidth();
            const double ah = req.trayFrameEl.ActualHeight();
            if (aw > 0.5 && ah > 0.5 && req.trayFrameEl.Visibility() == wux::Visibility::Visible) {
                auto xf = req.trayFrameEl.TransformToVisual(refUiEl);
                const wf::Rect r = xf.TransformBounds(wf::Rect{
                    0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah) });
                const float rawT0 = req.bgOriginMainPx + (vertical ? r.Y : r.X) * dpiScale - static_cast<float>(curTrayTotal);
                const float rawT1 = rawT0 + (vertical ? r.Height : r.Width) * dpiScale;
                if (rawT1 > rawT0 + 0.5f && rawT1 > 0.5f && rawT0 < req.windowMainPx - 0.5f) {
                    t0 = rawT0;
                    t1 = rawT1;
                    hasTrayChildren = true;
                    if (hasShowDesktop && sd1 > sd0 + 0.5f) {
                        if (!req.isRtl || vertical) {
                            if (sd0 >= rawT0 - 4.0f) {
                                t1 = (std::max)(t1, sd1);
                            }
                        } else {
                            if (sd1 <= rawT1 + 4.0f) {
                                t0 = (std::min)(t0, sd0);
                            }
                        }
                    }
                }
            }
        } catch (...) {
        }
    }
    if (hasTrayVis) {
        accum_span(hasTrayChildren, t0, t1, trayVisMin, trayVisMax);
    }

    // 5. Ancestor clips, foreign transforms, and safety flags
    const bool invalidHwnd = !req.hasConfirmedHwndBinding || !req.tbHwnd || !IsWindow(req.tbHwnd);
    const bool mainForeign = appsForeign || startForeign || trayForeign;
    bool mainClipBlocked =
        (req.repeaterEl && (has_restrictive_clip(req.repeaterEl, req.windowMainPx, vertical, dpiScale) ||
                            has_ancestor_restrictive_clip(req.repeaterEl, bgStopObj, req.windowMainPx, vertical, dpiScale))) ||
        (trayMoveEl && has_ancestor_restrictive_clip(trayMoveEl, bgStopObj, req.windowMainPx, vertical, dpiScale));
    if (!mainClipBlocked) {
        for (const auto& [ah, afe] : req.appGroupElements) {
            (void)ah;
            if (afe && has_restrictive_clip(afe, req.windowMainPx, vertical, dpiScale)) {
                mainClipBlocked = true;
                break;
            }
        }
    }
    if (!mainClipBlocked) {
        for (const auto& [sh, sfe] : req.startGroupElements) {
            (void)sh;
            if (sfe && has_restrictive_clip(sfe, req.windowMainPx, vertical, dpiScale)) {
                mainClipBlocked = true;
                break;
            }
        }
    }

    if (invalidHwnd || mainForeign || mainClipBlocked) {
        rollback_context_safely(ctx, rollback, postApplyForeignHandles);
        ctx.inFallback = true;
        ctx.agreeingFrames = 0;
        outResult.active = false;
        outResult.inFallback = true;
        outResult.fallbackReason = invalidHwnd
            ? CompactDockFallbackReason::AmbiguousHwnd
            : (mainForeign ? CompactDockFallbackReason::ForeignTransform : CompactDockFallbackReason::UnsafeClip);
        outResult.diagNote = compact_fallback_reason_name(outResult.fallbackReason);
        return;
    }

    const bool canShiftStartSafely = !startForeign && !req.startGroupElements.empty();

    bool canCounterShiftShowDesktop = false;
    if (hasShowDesktop && req.showDesktopEl && !sdForeign && trayMoveEl) {
        const bool sdAncClipped =
            has_restrictive_clip(trayMoveEl, req.windowMainPx, vertical, dpiScale) ||
            has_restrictive_clip(req.showDesktopEl, req.windowMainPx, vertical, dpiScale) ||
            has_ancestor_restrictive_clip(req.showDesktopEl, trayMoveEl.try_as<wux::DependencyObject>(), req.windowMainPx, vertical, dpiScale);
        canCounterShiftShowDesktop = !sdAncClipped;
        if (!canCounterShiftShowDesktop) {
            ctx.diagNote = "ShowDesktop kept at moved tray end (clip)";
        }
    }

    const bool splitClockIsland = roundly::should_split_clock_island(req.config->baseLayout, req.edge);
    const bool clockAtTrailingEnd = hasClockGroup && hasTrayNonClock &&
        (!req.isRtl ? (clkProtMin >= trayProtMax - 2.0f) : (clkProtMax <= trayProtMin + 2.0f)) &&
        (!hasShowDesktop || canCounterShiftShowDesktop ||
         (!req.isRtl ? (sd0 >= clkProtMax - 2.0f) : (sd1 <= clkProtMin + 2.0f)));
    const bool canShiftClockSafely =
        splitClockIsland && !vertical && req.clockEl != nullptr && !clkForeign && clockAtTrailingEnd &&
        (!trayMoveEl || !has_restrictive_clip(trayMoveEl, req.windowMainPx, vertical, dpiScale));

    // 6. Hysteresis agreement tracking when recovering from fallback
    uint32_t agreeingForSolver = ctx.agreeingFrames;
    const float candidateFreeApprox = req.windowMainPx -
        ((hasApps ? (a1 - a0) : 0.0f) + (hasTrayChildren ? (req.config->baseLayout.islandGap * dpiScale + (t1 - t0)) : 0.0f) +
         2.0f * req.config->baseLayout.outerMarginEnds * dpiScale) -
        (hasWidgets ? (w1 - w0) : 0.0f);
    if (ctx.inFallback) {
        if (!req.autoHideActive && !req.hasNativeOverflow && candidateFreeApprox >= 16.0f * dpiScale) {
            const bool agreesPrev = ctx.hasFallbackCandidate &&
                std::fabs(ctx.candA0 - a0) <= 2.0f &&
                std::fabs(ctx.candA1 - a1) <= 2.0f &&
                std::fabs(ctx.candT0 - t0) <= 2.0f &&
                std::fabs(ctx.candT1 - t1) <= 2.0f;
            if (agreesPrev) {
                agreeingForSolver = (std::min)(ctx.agreeingFrames + 1u, 2u);
            } else {
                agreeingForSolver = 1u;
            }
            ctx.hasFallbackCandidate = true;
            ctx.candA0 = a0;
            ctx.candA1 = a1;
            ctx.candT0 = t0;
            ctx.candT1 = t1;
        } else {
            agreeingForSolver = 0u;
            ctx.hasFallbackCandidate = false;
        }
    }

    // 7. Solve pure Compact Dock geometry
    CompactDockInput solverIn{};
    solverIn.windowMainPx = req.windowMainPx;
    solverIn.appsStartPx = a0;
    solverIn.appsEndPx = a1;
    solverIn.hasApps = hasApps;
    solverIn.trayStartPx = t0;
    solverIn.trayEndPx = t1;
    solverIn.hasTray = hasTrayChildren;
    solverIn.gapPx = (std::max)(0.0f, req.config->baseLayout.islandGap) * dpiScale;
    solverIn.endMarginPx = (std::max)(0.0f, req.config->baseLayout.outerMarginEnds) * dpiScale;
    solverIn.dpiScale = dpiScale;
    solverIn.isRtl = req.isRtl;
    solverIn.widgetsReservedSpanPx = hasWidgets ? (std::max)(0.0f, w1 - w0) : 0.0f;
    solverIn.hasWidgets = hasWidgets;
    solverIn.widgetsStartPx = w0;
    solverIn.widgetsEndPx = w1;
    solverIn.autoHideActive = req.autoHideActive;
    solverIn.hasNativeOverflow = req.hasNativeOverflow;
    solverIn.wasInFallback = ctx.inFallback;
    solverIn.agreeingFramesSinceFallback = agreeingForSolver;

    solverIn.isIslandsMode = (req.config->baseLayout.mode == static_cast<uint32_t>(LayoutMode::Islands));
    solverIn.hasStartGroup = hasStartGroup;
    solverIn.hasAppButtons = hasAppButtons;
    solverIn.canShiftStartSafely = canShiftStartSafely;
    solverIn.startProtectedEndPx = (!req.isRtl || vertical) ? startProtMax : startProtMin;
    solverIn.appsProtectedStartPx = (!req.isRtl || vertical) ? appsProtMin : appsProtMax;

    solverIn.allowClockSplit = splitClockIsland && !vertical;
    solverIn.hasClockGroup = hasClockGroup && hasTrayNonClock;
    solverIn.canShiftClockSafely = canShiftClockSafely;
    solverIn.trayGroupProtectedEndPx = !req.isRtl ? trayProtMax : trayProtMin;
    solverIn.clockProtectedStartPx = !req.isRtl ? clkProtMin : clkProtMax;

    const CompactDockSolution sol = CompactDockSolver::solve(solverIn);

    const bool sdCounterShiftActive = sol.active && hasShowDesktop && canCounterShiftShowDesktop;
    const int32_t targetAppsTotal = sol.active ? sol.appliedAppsOffsetPx : 0;
    const int32_t targetStartRel = sol.active ? sol.appliedStartRelOffsetPx : 0;
    const int32_t targetStartTotal = targetAppsTotal + targetStartRel;
    const int32_t targetTrayTotal = (sol.active && hasTrayChildren) ? sol.appliedTrayOffsetPx : 0;
    const int32_t targetSdRel = sdCounterShiftActive ? (-targetTrayTotal) : 0;
    const int32_t targetClkRel = sol.active ? sol.appliedClockRelOffsetPx : 0;

    // 8. Input + output hash deduplication (0 redundant writes across identical frames)
    uint64_t h = 14695981039346656037ull;
    fnv1a_mix(h, req.rootH);
    fnv1a_mix(h, req.tbHwnd);
    fnv1a_mix(h, req.edge);
    fnv1a_mix(h, req.dpi);
    fnv1a_mix_qfloat(h, req.windowMainPx);
    fnv1a_mix(h, req.isRtl);
    fnv1a_mix(h, req.repeaterHandle);
    fnv1a_mix(h, trayMoveHandle);
    fnv1a_mix(h, req.showDesktopHandle);
    fnv1a_mix(h, req.clockHandle);
    for (uint64_t sh : startGroupHandles) fnv1a_mix(h, sh);
    for (uint64_t ah : appGroupHandles) fnv1a_mix(h, ah);
    fnv1a_mix(h, hasApps);
    fnv1a_mix(h, hasTrayChildren);
    fnv1a_mix(h, hasWidgets);
    fnv1a_mix(h, hasShowDesktop);
    fnv1a_mix(h, sdCounterShiftActive);
    fnv1a_mix_qfloat(h, a0);
    fnv1a_mix_qfloat(h, a1);
    fnv1a_mix_qfloat(h, t0);
    fnv1a_mix_qfloat(h, t1);
    fnv1a_mix_qfloat(h, w0);
    fnv1a_mix_qfloat(h, w1);
    fnv1a_mix_qfloat(h, solverIn.gapPx);
    fnv1a_mix_qfloat(h, solverIn.endMarginPx);
    fnv1a_mix(h, sol.active);
    fnv1a_mix(h, sol.inFallback);
    fnv1a_mix(h, targetAppsTotal);
    fnv1a_mix(h, targetTrayTotal);
    fnv1a_mix(h, targetStartRel);
    fnv1a_mix(h, targetSdRel);
    fnv1a_mix(h, targetClkRel);

    bool anyStartOrAppMissingTx = false;
    bool staleButtonTxPresent = false;
    if (sol.active) {
        for (uint64_t sh : startGroupHandles) {
            if (targetStartTotal != 0 && (!ctx.startTxs.count(sh) || curStartPxByHandle[sh] != targetStartTotal)) {
                anyStartOrAppMissingTx = true;
                break;
            }
        }
        if (!anyStartOrAppMissingTx) {
            for (uint64_t ah : appGroupHandles) {
                if (targetAppsTotal != 0 && (!ctx.appTxs.count(ah) || curAppPxByHandle[ah] != targetAppsTotal)) {
                    anyStartOrAppMissingTx = true;
                    break;
                }
            }
        }
    }
    for (const auto& [sh, stx] : ctx.startTxs) {
        (void)stx;
        if (!activeStartSet.count(sh)) {
            staleButtonTxPresent = true;
            break;
        }
    }
    if (!staleButtonTxPresent) {
        for (const auto& [ah, atx] : ctx.appTxs) {
            (void)atx;
            if (!activeAppSet.count(ah)) {
                staleButtonTxPresent = true;
                break;
            }
        }
    }
    const bool trayTargetChanged = (ctx.trayTargetHandle != 0 && ctx.trayTargetHandle != trayMoveHandle);

    const bool anyClobbered = appsClobbered || trayClobbered || startClobbered || sdClobbered || clkClobbered ||
        anyStartOrAppMissingTx || staleButtonTxPresent || trayTargetChanged;
    const bool alreadyApplied = ctx.hasLastHash && (h == ctx.lastInputHash) && !anyClobbered &&
        (ctx.inFallback == sol.inFallback) &&
        (ctx.appliedAppsPx == targetAppsTotal) &&
        (ctx.appliedTrayPx == targetTrayTotal) &&
        (ctx.appliedStartRelPx == targetStartRel) &&
        (ctx.appliedShowDesktopPx == targetSdRel) &&
        (ctx.appliedClockRelPx == targetClkRel);

    if (!alreadyApplied) {
        ctx.isApplying = true;
        bool batchOk = true;

        if (!sol.active || sol.inFallback) {
            rollback_context_safely(ctx, rollback, postApplyForeignHandles);
        } else {
            // Unwind any stale recycled/closed button handles before applying active batch
            for (auto it = ctx.startTxs.begin(); it != ctx.startTxs.end();) {
                if (!activeStartSet.count(it->first)) {
                    if (!postApplyForeignHandles.count(it->first)) {
                        rollback.rollback_compact_element(it->first);
                    }
                    it = ctx.startTxs.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto it = ctx.appTxs.begin(); it != ctx.appTxs.end();) {
                if (!activeAppSet.count(it->first)) {
                    if (!postApplyForeignHandles.count(it->first)) {
                        rollback.rollback_compact_element(it->first);
                    }
                    it = ctx.appTxs.erase(it);
                } else {
                    ++it;
                }
            }
            if (trayTargetChanged && !postApplyForeignHandles.count(ctx.trayTargetHandle)) {
                rollback.rollback_compact_element(ctx.trayTargetHandle);
                ctx.trayTx = nullptr;
            }

            // Prepare & apply batch atomically on individual Start/App buttons + SystemTrayFrame;
            // compensating rollback on any failure.
            for (const auto& [sh, sfe] : req.startGroupElements) {
                if (sh == 0 || !sfe) continue;
                if (targetStartTotal != 0 || ctx.startTxs.count(sh)) {
                    const double dx = vertical ? 0.0 : (static_cast<double>(targetStartTotal) / dpiScale);
                    const double dy = vertical ? (static_cast<double>(targetStartTotal) / dpiScale) : 0.0;
                    batchOk = batchOk && apply_translate_transform(
                        req.rootH, sh, sfe, ctx.startTxs[sh], dx, dy, rollback);
                    if (!batchOk) break;
                }
            }
            if (batchOk) {
                for (const auto& [ah, afe] : req.appGroupElements) {
                    if (ah == 0 || !afe) continue;
                    if (targetAppsTotal != 0 || ctx.appTxs.count(ah)) {
                        const double dx = vertical ? 0.0 : (static_cast<double>(targetAppsTotal) / dpiScale);
                        const double dy = vertical ? (static_cast<double>(targetAppsTotal) / dpiScale) : 0.0;
                        batchOk = batchOk && apply_translate_transform(
                            req.rootH, ah, afe, ctx.appTxs[ah], dx, dy, rollback);
                        if (!batchOk) break;
                    }
                }
            }
            if (batchOk && trayMoveEl && trayMoveHandle != 0) {
                if (targetTrayTotal != 0 || ctx.trayTx) {
                    const double dx = vertical ? 0.0 : (static_cast<double>(targetTrayTotal) / dpiScale);
                    const double dy = vertical ? (static_cast<double>(targetTrayTotal) / dpiScale) : 0.0;
                    batchOk = batchOk && apply_translate_transform(
                        req.rootH, trayMoveHandle, trayMoveEl, ctx.trayTx, dx, dy, rollback);
                }
            }
            if (batchOk && req.showDesktopEl && req.showDesktopHandle != 0) {
                if (targetSdRel != 0 || ctx.showDesktopTx) {
                    const double dx = vertical ? 0.0 : (static_cast<double>(targetSdRel) / dpiScale);
                    const double dy = vertical ? (static_cast<double>(targetSdRel) / dpiScale) : 0.0;
                    batchOk = batchOk && apply_translate_transform(
                        req.rootH, req.showDesktopHandle, req.showDesktopEl, ctx.showDesktopTx, dx, dy, rollback);
                }
            }
            if (batchOk && req.clockEl && req.clockHandle != 0) {
                if (targetClkRel != 0 || ctx.clockTx) {
                    const double dx = vertical ? 0.0 : (static_cast<double>(targetClkRel) / dpiScale);
                    const double dy = vertical ? (static_cast<double>(targetClkRel) / dpiScale) : 0.0;
                    batchOk = batchOk && apply_translate_transform(
                        req.rootH, req.clockHandle, req.clockEl, ctx.clockTx, dx, dy, rollback);
                }
            }

            if (!batchOk) {
                rollback_context_safely(ctx, rollback, postApplyForeignHandles);
            } else {
                outResult.transformsWritten = true;
            }
        }
        ctx.isApplying = false;

        if (!batchOk) {
            ctx.inFallback = true;
            ctx.agreeingFrames = 0;
            ctx.hasLastHash = false;
            outResult.active = false;
            outResult.inFallback = true;
            outResult.fallbackReason = CompactDockFallbackReason::InvalidGeometry;
            outResult.diagNote = "TransformWriteFailedRollback";
            return;
        }

        ctx.repeaterHandle = req.repeaterHandle;
        ctx.trayTargetHandle = trayMoveHandle;
        ctx.showDesktopHandle = req.showDesktopHandle;
        ctx.clockHandle = req.clockHandle;
        ctx.startHandles = std::move(startGroupHandles);
        ctx.appHandles = std::move(appGroupHandles);

        ctx.appliedAppsPx = targetAppsTotal;
        ctx.appliedTrayPx = targetTrayTotal;
        ctx.appliedStartRelPx = targetStartRel;
        ctx.appliedShowDesktopPx = targetSdRel;
        ctx.appliedClockRelPx = targetClkRel;
        ctx.showDesktopCounterShifted = sdCounterShiftActive;

        ctx.lastInputHash = h;
        ctx.hasLastHash = true;
        ctx.lastSolution = sol;
    }

    ctx.inFallback = sol.inFallback;
    ctx.agreeingFrames = sol.nextAgreeingFramesSinceFallback;

    // 9. Feed exact post-solver coordinates as SINGLE source of truth into req.elements
    const int32_t postAppsTotal = sol.active ? targetAppsTotal : 0;
    const int32_t postStartTotal = sol.active ? (targetAppsTotal + targetStartRel) : 0;
    const int32_t postTrayTotal = sol.active ? targetTrayTotal : 0;
    const int32_t postSdTotal = sol.active ? (targetTrayTotal + targetSdRel) : 0;
    const int32_t postClkTotal = sol.active ? (targetTrayTotal + targetClkRel) : 0;

    for (auto& me : *req.elements) {
        float delta = 0.0f;
        if (me.kind == TaskbarElementKind::StartButton || me.kind == TaskbarElementKind::SearchOrSystem) {
            delta = req.inRepeaterHandles.count(me.handle) ? static_cast<float>(postStartTotal) : 0.0f;
        } else if (me.kind == TaskbarElementKind::AppButton || me.kind == TaskbarElementKind::Widgets) {
            delta = req.inRepeaterHandles.count(me.handle) ? static_cast<float>(postAppsTotal) : 0.0f;
        } else if (me.kind == TaskbarElementKind::ShowDesktop) {
            delta = (req.showDesktopHandle != 0 && me.handle == req.showDesktopHandle)
                ? static_cast<float>(postSdTotal)
                : static_cast<float>(postTrayTotal);
        } else if (me.kind == TaskbarElementKind::Clock) {
            delta = static_cast<float>(postClkTotal);
        } else {
            delta = static_cast<float>(postTrayTotal);
        }
        shift_element_main(me, delta, vertical);
    }

    // 10. Bounded stabilization checks (max 2, one-shot LayoutUpdated only if unarranged elements exist)
    const bool waitingSecondAgree =
        ctx.inFallback && (sol.fallbackReason == CompactDockFallbackReason::HysteresisWaiting) &&
        (ctx.agreeingFrames == 1u);
    if ((req.hasUnarrangedElement || waitingSecondAgree) && ctx.stabilizationChecksRemaining > 0) {
        --ctx.stabilizationChecksRemaining;
        outResult.needStabilizationCheck = true;
        if (req.hasUnarrangedElement && req.taskbarFrame && !ctx.layoutHookArmed) {
            try {
                ctx.watchedFrame = winrt::make_weak(req.taskbarFrame);
                const uint64_t rh = req.rootH;
                auto sched = req.scheduleRefresh;
                ctx.layoutHookArmed = true;
                ctx.oneShotLayoutToken = req.taskbarFrame.LayoutUpdated(
                    [this, rh, sched](wf::IInspectable const&, wf::IInspectable const&) {
                        auto it = m_contexts.find(rh);
                        if (it != m_contexts.end()) {
                            if (auto fr = it->second.watchedFrame.get()) {
                                if (it->second.oneShotLayoutToken.value != 0) {
                                    fr.LayoutUpdated(it->second.oneShotLayoutToken);
                                }
                            }
                            it->second.oneShotLayoutToken = {};
                            it->second.layoutHookArmed = false;
                        }
                        if (sched) sched(16);
                    });
            } catch (...) {
                ctx.layoutHookArmed = false;
            }
        }
    }

    outResult.active = sol.active;
    outResult.inFallback = sol.inFallback;
    outResult.fallbackReason = sol.fallbackReason;
    outResult.showDesktopCounterShifted = sdCounterShiftActive;
    outResult.appliedAppsOffsetPx = postAppsTotal;
    outResult.appliedTrayOffsetPx = postTrayTotal;
    outResult.appliedStartRelOffsetPx = sol.active ? targetStartRel : 0;
    outResult.appliedShowDesktopOffsetPx = sol.active ? targetSdRel : 0;
    outResult.appliedClockRelOffsetPx = sol.active ? targetClkRel : 0;
    if (sol.startShiftBlocked) {
        outResult.diagNote = "StartRelShiftBlocked";
    } else if (!ctx.diagNote.empty()) {
        outResult.diagNote = ctx.diagNote;
    } else {
        outResult.diagNote = compact_fallback_reason_name(sol.fallbackReason);
    }
}

void CompactDockController::notify_structural_change(uint64_t rootH) noexcept {
    auto it = m_contexts.find(rootH);
    if (it != m_contexts.end()) {
        it->second.stabilizationChecksRemaining = 2;
        it->second.hasLastHash = false;
    }
}

void CompactDockController::on_element_removed(uint64_t elementHandle) noexcept {
    if (elementHandle == 0) return;
    for (auto& [rh, ctx] : m_contexts) {
        (void)rh;
        if (ctx.repeaterHandle == elementHandle) {
            ctx.repeaterHandle = 0;
            ctx.appliedAppsPx = 0;
            ctx.hasLastHash = false;
        }
        if (ctx.appTxs.erase(elementHandle) > 0) {
            ctx.hasLastHash = false;
        }
        if (ctx.trayTargetHandle == elementHandle) {
            ctx.trayTargetHandle = 0;
            ctx.trayTx = nullptr;
            ctx.appliedTrayPx = 0;
            ctx.hasLastHash = false;
        }
        if (ctx.showDesktopHandle == elementHandle) {
            ctx.showDesktopHandle = 0;
            ctx.showDesktopTx = nullptr;
            ctx.appliedShowDesktopPx = 0;
            ctx.hasLastHash = false;
        }
        if (ctx.clockHandle == elementHandle) {
            ctx.clockHandle = 0;
            ctx.clockTx = nullptr;
            ctx.appliedClockRelPx = 0;
            ctx.hasLastHash = false;
        }
        if (ctx.startTxs.erase(elementHandle) > 0) {
            ctx.appliedStartRelPx = 0;
            ctx.hasLastHash = false;
        }
    }
}

void CompactDockController::on_root_removed(uint64_t rootH, PropertyRollbackJournal& rollback) noexcept {
    auto it = m_contexts.find(rootH);
    if (it != m_contexts.end()) {
        it->second.detach_events();
        it->second.clear_transforms();
        m_contexts.erase(it);
    }
    rollback.forget_compact_root(rootH);
}

void CompactDockController::reset_root(uint64_t rootH, PropertyRollbackJournal& rollback) noexcept {
    auto it = m_contexts.find(rootH);
    if (it != m_contexts.end()) {
        it->second.detach_events();
        it->second.clear_transforms();
        m_contexts.erase(it);
    }
    rollback.rollback_compact_root(rootH);
}

void CompactDockController::reset_all(PropertyRollbackJournal& rollback) noexcept {
    for (auto& [rh, ctx] : m_contexts) {
        (void)rh;
        ctx.detach_events();
        ctx.clear_transforms();
    }
    m_contexts.clear();
    rollback.rollback_compact_all();
}

bool CompactDockController::has_active_root(uint64_t rootH) const noexcept {
    auto it = m_contexts.find(rootH);
    return it != m_contexts.end() && it->second.lastSolution.active && !it->second.inFallback;
}

} // namespace roundly::tap
