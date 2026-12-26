#include "popup_anchor.h"

#include "roundly_log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <limits>
#include <string>
#include <vector>

namespace roundly::daemon {

namespace {

constexpr int64_t kMinL = static_cast<int64_t>(std::numeric_limits<LONG>::min());
constexpr int64_t kMaxL = static_cast<int64_t>(std::numeric_limits<LONG>::max());

int64_t clamp_long_range(int64_t v) noexcept {
    if (v < kMinL) return kMinL;
    if (v > kMaxL) return kMaxL;
    return v;
}

LONG to_long(int64_t v) noexcept {
    return static_cast<LONG>(clamp_long_range(v));
}

std::wstring to_lower_ascii_wide(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        out.push_back(static_cast<wchar_t>(std::towlower(ch)));
    }
    return out;
}

bool equals_icase(const std::wstring& a, const wchar_t* b) noexcept {
    if (!b) return false;
    return _wcsicmp(a.c_str(), b) == 0;
}

bool is_vertical_edge(TaskbarEdge edge) noexcept {
    return edge == TaskbarEdge::Left || edge == TaskbarEdge::Right;
}

void union_rect(RECT& dst, bool& has, const RECT& r) noexcept {
    if (!has) {
        dst = r;
        has = true;
        return;
    }
    dst.left = (std::min)(dst.left, r.left);
    dst.top = (std::min)(dst.top, r.top);
    dst.right = (std::max)(dst.right, r.right);
    dst.bottom = (std::max)(dst.bottom, r.bottom);
}

RECT make_rect(int64_t l, int64_t t, int64_t r, int64_t b) noexcept {
    RECT out{};
    out.left = to_long(l);
    out.top = to_long(t);
    out.right = to_long(r);
    out.bottom = to_long(b);
    return out;
}

RECT compute_taskbar_rect(
    const RECT& monitor,
    const RECT& work,
    TaskbarEdge edge,
    uint32_t frameWidthPx,
    uint32_t frameHeightPx) noexcept {
    const int64_t mLeft = monitor.left;
    const int64_t mTop = monitor.top;
    const int64_t mRight = monitor.right;
    const int64_t mBottom = monitor.bottom;
    const int64_t wLeft = work.left;
    const int64_t wTop = work.top;
    const int64_t wRight = work.right;
    const int64_t wBottom = work.bottom;
    const int64_t fw = static_cast<int64_t>(frameWidthPx);
    const int64_t fh = static_cast<int64_t>(frameHeightPx);

    switch (edge) {
        case TaskbarEdge::Top: {
            int64_t bottom = wTop;
            if (bottom <= mTop && fh > 0) {
                bottom = (std::min)(mBottom, mTop + fh);
            }
            return make_rect(mLeft, mTop, mRight, (std::max)(mTop, bottom));
        }
        case TaskbarEdge::Left: {
            int64_t right = wLeft;
            if (right <= mLeft && fw > 0) {
                right = (std::min)(mRight, mLeft + fw);
            }
            return make_rect(mLeft, mTop, (std::max)(mLeft, right), mBottom);
        }
        case TaskbarEdge::Right: {
            int64_t left = wRight;
            if (left >= mRight && fw > 0) {
                left = (std::max)(mLeft, mRight - fw);
            }
            return make_rect((std::min)(mRight, left), mTop, mRight, mBottom);
        }
        case TaskbarEdge::Bottom:
        default: {
            int64_t top = wBottom;
            if (top >= mBottom && fh > 0) {
                top = (std::max)(mTop, mBottom - fh);
            }
            return make_rect(mLeft, (std::min)(mBottom, top), mRight, mBottom);
        }
    }
}

TaskbarEdge sanitize_edge(uint32_t raw) noexcept {
    if (raw <= static_cast<uint32_t>(TaskbarEdge::Bottom)) {
        return static_cast<TaskbarEdge>(raw);
    }
    return TaskbarEdge::Bottom;
}

int64_t main_axis_center_distance(const RECT& r, const RECT& work, bool horizontal) noexcept {
    if (horizontal) {
        const int64_t c = (static_cast<int64_t>(r.left) + static_cast<int64_t>(r.right)) / 2;
        const int64_t wc = (static_cast<int64_t>(work.left) + static_cast<int64_t>(work.right)) / 2;
        return c >= wc ? (c - wc) : (wc - c);
    }
    const int64_t c = (static_cast<int64_t>(r.top) + static_cast<int64_t>(r.bottom)) / 2;
    const int64_t wc = (static_cast<int64_t>(work.top) + static_cast<int64_t>(work.bottom)) / 2;
    return c >= wc ? (c - wc) : (wc - c);
}

int64_t main_axis_distance_to_point(const RECT& r, POINT pt, bool horizontal) noexcept {
    if (horizontal) {
        const int64_t x = pt.x;
        if (x < r.left) return static_cast<int64_t>(r.left) - x;
        if (x > r.right) return x - static_cast<int64_t>(r.right);
        return 0;
    }
    const int64_t y = pt.y;
    if (y < r.top) return static_cast<int64_t>(r.top) - y;
    if (y > r.bottom) return y - static_cast<int64_t>(r.bottom);
    return 0;
}

bool query_process_basename(DWORD pid, std::wstring& outBasename) {
    outBasename.clear();
    if (pid == 0) return false;
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = static_cast<DWORD>(std::size(buf));
    bool ok = false;
    if (QueryFullProcessImageNameW(hProc, 0, buf, &len) && len > 0) {
        std::wstring full(buf, len);
        const size_t pos = full.find_last_of(L"\\/");
        outBasename = (pos == std::wstring::npos) ? full : full.substr(pos + 1);
        outBasename = to_lower_ascii_wide(outBasename);
        ok = true;
    }
    CloseHandle(hProc);
    return ok;
}

} // namespace

PopupKind classify_taskbar_popup_window(
    const std::wstring& className,
    const std::wstring& processBasename) noexcept {
    const std::wstring proc = to_lower_ascii_wide(processBasename);
    if (equals_icase(className, L"Windows.UI.Core.CoreWindow")) {
        if (proc == L"startmenuexperiencehost.exe") {
            return PopupKind::StartMenu;
        }
        if (proc == L"shellexperiencehost.exe") {
            return PopupKind::TaskbarPopup;
        }
        return PopupKind::None;
    }
    if (equals_icase(className, L"XamlExplorerHostIslandWindow")) {
        if (proc == L"explorer.exe") {
            return PopupKind::TaskbarPopup;
        }
        return PopupKind::None;
    }
    return PopupKind::None;
}

MonitorDockSnapshot extract_monitor_dock_snapshot(
    const RoundlyLayoutFrame& frame,
    const RECT& monitorRect,
    const RECT& workArea,
    bool compactDockActive) noexcept {
    MonitorDockSnapshot snap{};
    snap.monitorKey = roundly::compute_monitor_rect_key(monitorRect);
    snap.edge = sanitize_edge(frame.edge);
    snap.dpi = (frame.dpi > 0) ? frame.dpi : 96u;
    snap.rcMonitor = monitorRect;
    snap.rcWork = workArea;
    snap.compactDockActive = compactDockActive;
    snap.taskbarRect = compute_taskbar_rect(monitorRect, workArea, snap.edge, frame.widthPx, frame.heightPx);

    const int64_t tbLeft = snap.taskbarRect.left;
    const int64_t tbTop = snap.taskbarRect.top;
    const uint32_t count = (std::min)(frame.shapeCount, roundly::kMaxShapes);

    RECT allShapes{};
    bool hasAllShapes = false;
    RECT startAppsUnion{};
    bool hasStartApps = false;

    for (uint32_t i = 0; i < count; ++i) {
        const RoundlyShapeRect& s = frame.shapes[i];
        const double fx = static_cast<double>(s.x);
        const double fy = static_cast<double>(s.y);
        const double fw = static_cast<double>(s.w);
        const double fh = static_cast<double>(s.h);
        if (!std::isfinite(fx) || !std::isfinite(fy) || !std::isfinite(fw) || !std::isfinite(fh) ||
            fw <= 0.0 || fh <= 0.0) {
            continue;
        }
        const int64_t l = tbLeft + static_cast<int64_t>(std::llround(fx));
        const int64_t t = tbTop + static_cast<int64_t>(std::llround(fy));
        const int64_t r = l + static_cast<int64_t>(std::llround(fw));
        const int64_t b = t + static_cast<int64_t>(std::llround(fh));
        const RECT sr = make_rect(l, t, r, b);

        union_rect(allShapes, hasAllShapes, sr);

        switch (s.groupId) {
            case 1u:
                union_rect(snap.startIslandRect, snap.hasStartIsland, sr);
                union_rect(startAppsUnion, hasStartApps, sr);
                break;
            case 2u:
                union_rect(snap.appsIslandRect, snap.hasAppsIsland, sr);
                union_rect(startAppsUnion, hasStartApps, sr);
                break;
            case 3u:
            case 4u:
                union_rect(snap.trayIslandRect, snap.hasTrayIsland, sr);
                break;
            default:
                break;
        }
    }

    if (hasStartApps) {
        snap.dockUnionRect = startAppsUnion;
        snap.hasDockUnion = true;
    } else if (hasAllShapes) {
        snap.dockUnionRect = allShapes;
        snap.hasDockUnion = true;
    }

    if (std::isfinite(frame.cursorX) && std::isfinite(frame.cursorY) &&
        frame.cursorX >= 0.0f && frame.cursorY >= 0.0f) {
        snap.lastCursorScreenPt.x = to_long(tbLeft + static_cast<int64_t>(std::llround(static_cast<double>(frame.cursorX))));
        snap.lastCursorScreenPt.y = to_long(tbTop + static_cast<int64_t>(std::llround(static_cast<double>(frame.cursorY))));
        snap.hasCursorPt = true;
    }

    return snap;
}

RECT select_popup_anchor_rect(const MonitorDockSnapshot& snap, bool isStartMenu, POINT cursorPt) noexcept {
    const bool horizontal = !is_vertical_edge(snap.edge);

    if (isStartMenu) {
        if (snap.hasStartIsland && snap.hasAppsIsland) {
            RECT combined{};
            bool hasCombined = false;
            union_rect(combined, hasCombined, snap.startIslandRect);
            union_rect(combined, hasCombined, snap.appsIslandRect);
            if (hasCombined) {
                const int64_t workMain = horizontal
                    ? (static_cast<int64_t>(snap.rcWork.right) - static_cast<int64_t>(snap.rcWork.left))
                    : (static_cast<int64_t>(snap.rcWork.bottom) - static_cast<int64_t>(snap.rcWork.top));
                const int64_t threshold = (std::max<int64_t>(0, workMain) * 15) / 100;
                if (main_axis_center_distance(combined, snap.rcWork, horizontal) <= threshold) {
                    return combined;
                }
            }
        }
        if (snap.hasStartIsland) return snap.startIslandRect;
        if (snap.hasDockUnion) return snap.dockUnionRect;
        return snap.taskbarRect;
    }

    const RECT* best = nullptr;
    int64_t bestDist = std::numeric_limits<int64_t>::max();
    auto consider = [&](const RECT& r, bool has) {
        if (!has) return;
        const int64_t d = main_axis_distance_to_point(r, cursorPt, horizontal);
        if (!best || d < bestDist) {
            best = &r;
            bestDist = d;
        }
    };
    consider(snap.startIslandRect, snap.hasStartIsland);
    consider(snap.appsIslandRect, snap.hasAppsIsland);
    consider(snap.trayIslandRect, snap.hasTrayIsland);
    if (best) return *best;
    if (snap.hasDockUnion) return snap.dockUnionRect;
    return snap.taskbarRect;
}

RECT compute_anchored_popup_rect(
    const RECT& popupRect,
    const RECT& anchorRect,
    const RECT& workArea,
    TaskbarEdge edge,
    bool isStartMenu,
    POINT cursorPt) noexcept {
    const int64_t popupW = (std::max<int64_t>)(0, static_cast<int64_t>(popupRect.right) - static_cast<int64_t>(popupRect.left));
    const int64_t popupH = (std::max<int64_t>)(0, static_cast<int64_t>(popupRect.bottom) - static_cast<int64_t>(popupRect.top));
    if (popupW <= 0 || popupH <= 0) {
        return popupRect;
    }
    const int64_t gap = isStartMenu ? 12 : 6;

    int64_t anchorL = anchorRect.left;
    int64_t anchorR = anchorRect.right;
    if (anchorL > anchorR) std::swap(anchorL, anchorR);
    int64_t anchorT = anchorRect.top;
    int64_t anchorB = anchorRect.bottom;
    if (anchorT > anchorB) std::swap(anchorT, anchorB);

    int64_t workL = workArea.left;
    int64_t workR = workArea.right;
    if (workL > workR) std::swap(workL, workR);
    int64_t workT = workArea.top;
    int64_t workB = workArea.bottom;
    if (workT > workB) std::swap(workT, workB);
    const int64_t workW = workR - workL;
    const int64_t workH = workB - workT;

    int64_t left = popupRect.left;
    int64_t top = popupRect.top;
    const bool horizontal = !is_vertical_edge(edge);

    switch (edge) {
        case TaskbarEdge::Bottom:
            top = (std::min<int64_t>)(anchorT, workB) - gap - popupH;
            break;
        case TaskbarEdge::Top:
            top = (std::max<int64_t>)(anchorB, workT) + gap;
            break;
        case TaskbarEdge::Left:
            left = (std::max<int64_t>)(anchorR, workL) + gap;
            break;
        case TaskbarEdge::Right:
            left = (std::min<int64_t>)(anchorL, workR) - gap - popupW;
            break;
    }

    if (horizontal) {
        if (isStartMenu) {
            if (anchorL - workL <= workW / 6) {
                left = anchorL;
            } else {
                const int64_t center = (anchorL + anchorR) / 2;
                left = center - popupW / 2;
            }
        } else {
            const int64_t ref = std::clamp<int64_t>(
                static_cast<int64_t>(cursorPt.x),
                anchorL,
                anchorR);
            left = ref - popupW / 2;
        }
    } else {
        if (isStartMenu) {
            if (anchorT - workT <= workH / 6) {
                top = anchorT;
            } else {
                const int64_t center = (anchorT + anchorB) / 2;
                top = center - popupH / 2;
            }
        } else {
            const int64_t ref = std::clamp<int64_t>(
                static_cast<int64_t>(cursorPt.y),
                anchorT,
                anchorB);
            top = ref - popupH / 2;
        }
    }

    const int64_t maxLeft = (std::max<int64_t>)(workL, workR - popupW);
    left = std::clamp<int64_t>(left, workL, maxLeft);
    const int64_t maxTop = (std::max<int64_t>)(workT, workB - popupH);
    top = std::clamp<int64_t>(top, workT, maxTop);

    RECT out{};
    out.left = to_long(left);
    out.top = to_long(top);
    out.right = to_long(left + popupW);
    out.bottom = to_long(top + popupH);
    return out;
}

PopupAnchorDecision evaluate_popup_reposition(
    const RECT& popupRect,
    const RECT& anchorRect,
    const RECT& workArea,
    TaskbarEdge edge,
    bool isStartMenu,
    POINT cursorPt,
    bool compactDockActive) noexcept {
    PopupAnchorDecision decision{};
    if (!compactDockActive) {
        decision.shouldReposition = false;
        decision.targetRect = popupRect;
        return decision;
    }

    decision.targetRect = compute_anchored_popup_rect(popupRect, anchorRect, workArea, edge, isStartMenu, cursorPt);
    const int64_t dx = static_cast<int64_t>(decision.targetRect.left) - static_cast<int64_t>(popupRect.left);
    const int64_t dy = static_cast<int64_t>(decision.targetRect.top) - static_cast<int64_t>(popupRect.top);
    const int64_t adx = dx >= 0 ? dx : -dx;
    const int64_t ady = dy >= 0 ? dy : -dy;
    decision.deltaX = static_cast<int32_t>(std::clamp<int64_t>(dx, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
    decision.deltaY = static_cast<int32_t>(std::clamp<int64_t>(dy, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
    decision.shouldReposition =
        (adx > static_cast<int64_t>(kPopupDeviationThresholdPx)) ||
        (ady > static_cast<int64_t>(kPopupDeviationThresholdPx));
    return decision;
}

void CompactPopupAnchor::set_compact_dock_active(bool active) noexcept {
    compactDockActive_.store(active, std::memory_order_release);
}

bool CompactPopupAnchor::compact_dock_active() const noexcept {
    return compactDockActive_.load(std::memory_order_acquire);
}

void CompactPopupAnchor::update_layout_frame(
    const RoundlyLayoutFrame& frame,
    const RECT& monitorRect,
    const RECT& workArea,
    bool compactDockActive) {
    const MonitorDockSnapshot snap = extract_monitor_dock_snapshot(frame, monitorRect, workArea, compactDockActive);
    if (snap.monitorKey == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (snapshots_.size() >= 32u && snapshots_.find(snap.monitorKey) == snapshots_.end()) {
        snapshots_.clear();
    }
    snapshots_[snap.monitorKey] = snap;
}

void CompactPopupAnchor::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshots_.clear();
    recentApplied_.clear();
}

void CompactPopupAnchor::handle_popup_win_event(DWORD event, HWND hwnd, LONG idObject, LONG idChild) {
    if (!compactDockActive_.load(std::memory_order_acquire)) {
        return;
    }
    if (event != EVENT_OBJECT_SHOW && event != EVENT_SYSTEM_FOREGROUND) {
        return;
    }
    if (!hwnd) {
        return;
    }
    if (event == EVENT_OBJECT_SHOW) {
        if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) {
            return;
        }
    }

    // Class check FIRST: avoids OpenProcess cost for unrelated windows.
    wchar_t classBuf[128]{};
    const int classLen = GetClassNameW(hwnd, classBuf, static_cast<int>(std::size(classBuf)));
    if (classLen <= 0) {
        return;
    }
    const std::wstring className(classBuf, static_cast<size_t>(classLen));
    if (!equals_icase(className, L"Windows.UI.Core.CoreWindow") &&
        !equals_icase(className, L"XamlExplorerHostIslandWindow")) {
        return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    std::wstring processBasename;
    if (!query_process_basename(pid, processBasename)) {
        return;
    }
    const PopupKind kind = classify_taskbar_popup_window(className, processBasename);
    if (kind == PopupKind::None) {
        return;
    }
    const bool isStartMenu = (kind == PopupKind::StartMenu);

    RECT popupRect{};
    if (!GetWindowRect(hwnd, &popupRect)) {
        return;
    }
    // Skip un-laid-out / tiny popup frames (e.g. frame 0 of EVENT_OBJECT_SHOW):
    // moving them before XAML computes its real bounds leaves a blank top band.
    const int64_t popupW = static_cast<int64_t>(popupRect.right) - static_cast<int64_t>(popupRect.left);
    const int64_t popupH = static_cast<int64_t>(popupRect.bottom) - static_cast<int64_t>(popupRect.top);
    if (popupW < 100 || popupH < 60) {
        return;
    }

    POINT cursorPt{};
    GetCursorPos(&cursorPt);

    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!hMon) {
        return;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) {
        return;
    }
    const uint32_t monitorKey = roundly::compute_monitor_rect_key(mi.rcMonitor);
    const bool compactActive = compactDockActive_.load(std::memory_order_acquire);
    if (!compactActive) {
        return;
    }

    MonitorDockSnapshot snap{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = snapshots_.find(monitorKey);
        if (it == snapshots_.end()) {
            return;
        }
        it->second.lastCursorScreenPt = cursorPt;
        it->second.hasCursorPt = true;
        snap = it->second;
    }

    const RECT anchorRect = select_popup_anchor_rect(snap, isStartMenu, cursorPt);
    const PopupAnchorDecision decision = evaluate_popup_reposition(
        popupRect,
        anchorRect,
        snap.rcWork,
        snap.edge,
        isStartMenu,
        cursorPt,
        compactActive);
    if (!decision.shouldReposition) {
        return;
    }

    const ULONGLONG now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = recentApplied_.find(hwnd);
        if (it != recentApplied_.end()) {
            const bool sameTarget =
                it->second.target.left == decision.targetRect.left &&
                it->second.target.top == decision.targetRect.top;
            if (sameTarget && now >= it->second.tickMs && (now - it->second.tickMs) < 100ull) {
                return;
            }
        }
        if (recentApplied_.size() >= 16u && it == recentApplied_.end()) {
            recentApplied_.clear();
        }
        recentApplied_[hwnd] = AppliedPopupEntry{ decision.targetRect, now };
    }

    // Async cross-thread move avoids blocking the WinEvent callback on XAML's UI thread;
    // the gentle invalidate below makes the JumpList/content repaint its full client area.
    SetWindowPos(
        hwnd,
        nullptr,
        decision.targetRect.left,
        decision.targetRect.top,
        0,
        0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);

    std::string clsAscii;
    clsAscii.reserve(className.size());
    for (wchar_t ch : className) {
        clsAscii.push_back(static_cast<char>(ch & 0x7F));
    }
    char logMsg[256]{};
    std::snprintf(
        logMsg,
        sizeof(logMsg),
        "[POPUP] anchor class=%s pos=%ld,%ld->%ld,%ld edge=%u",
        clsAscii.c_str(),
        popupRect.left,
        popupRect.top,
        decision.targetRect.left,
        decision.targetRect.top,
        static_cast<unsigned>(snap.edge));
    roundly::log::global_logger().log(roundly::log::LogLevel::Info, "daemon", logMsg);
}

} // namespace roundly::daemon
