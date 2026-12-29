#include "tap_site_internal.h"

namespace roundly::tap::detail {

const std::wstring kPropOpacity             = L"UIElement.Opacity";
const std::wstring kPropWidth               = L"FrameworkElement.Width";
const std::wstring kPropHeight              = L"FrameworkElement.Height";
const std::wstring kPropMaxWidth            = L"FrameworkElement.MaxWidth";
const std::wstring kPropMaxHeight           = L"FrameworkElement.MaxHeight";
const std::wstring kPropMargin              = L"FrameworkElement.Margin";
const std::wstring kPropHAlign              = L"FrameworkElement.HorizontalAlignment";
const std::wstring kPropVAlign              = L"FrameworkElement.VerticalAlignment";
const std::wstring kPropBorderCornerRadius  = L"Border.CornerRadius";
const std::wstring kPropControlCornerRadius = L"Control.CornerRadius";
const std::wstring kPropBorderThickness     = L"Border.BorderThickness";

std::atomic<long> g_dllRefCount{ 0 };

std::string format_shape_rect_diag(const RoundlyShapeRect& rect) noexcept {
    char buffer[96]{};
    std::snprintf(buffer, sizeof(buffer), "[%.1f,%.1f %.1fx%.1f]",
        rect.x, rect.y, rect.w, rect.h);
    return buffer;
}

std::string format_layout_frame_diag(const RoundlyLayoutFrame& frame) noexcept {
    std::string out = "n=" + std::to_string(frame.shapeCount);
    const uint32_t count = (std::min)(frame.shapeCount, static_cast<uint32_t>(kMaxShapes));
    for (uint32_t i = 0; i < count; ++i) {
        out += " ";
        out += format_shape_rect_diag(frame.shapes[i]);
    }
    return out;
}

std::string format_motion_plan_diag(
    const RoundlyMotionPlanHeader& header,
    const RoundlyMotionPlanRecord* records) noexcept {
    std::string out;
    if (records == nullptr) return out;
    for (uint32_t i = 0; i < header.count && i < kMotionMaxPlanRecords; ++i) {
        if (i != 0u) out += ";";
        out += std::to_string(records[i].token) + ":" +
            format_shape_rect_diag(records[i].from) + "->" +
            format_shape_rect_diag(records[i].to);
    }
    return out;
}

std::string format_rgn_rects_diag(const std::vector<RECT>& rects) noexcept {
    std::string out;
    for (size_t i = 0; i < rects.size(); ++i) {
        if (i != 0u) out += ";";
        char buffer[64]{};
        std::snprintf(buffer, sizeof(buffer), "[%ld,%ld %ldx%ld]",
            rects[i].left, rects[i].top,
            rects[i].right - rects[i].left, rects[i].bottom - rects[i].top);
        out += buffer;
    }
    return out;
}

uint64_t next_anim_transition_id() noexcept {
    static const uint64_t sessionKey = []() -> uint64_t {
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
            return ((static_cast<uint64_t>(creation.dwHighDateTime) << 32u) |
                static_cast<uint64_t>(creation.dwLowDateTime)) ^ static_cast<uint64_t>(GetCurrentProcessId());
        }
        return static_cast<uint64_t>(GetCurrentProcessId()) ^ tap_qpc_now();
    }();
    static std::atomic<uint64_t> sequence{ 1ull };
    return anim_sync::make_transition_id(sessionKey, sequence.fetch_add(1ull, std::memory_order_relaxed));
}

uint64_t make_synthetic_handle(const void* comId) noexcept {
    return kSyntheticHandleBit | static_cast<uint64_t>(reinterpret_cast<uintptr_t>(comId));
}

bool is_synthetic_handle(uint64_t h) noexcept {
    return (h & kSyntheticHandleBit) != 0;
}

bool query_system_uses_light_theme() noexcept {
    DWORD val = 0;
    DWORD cb = sizeof(val);
    const LONG rc = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"SystemUsesLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &val,
        &cb);
    return (rc == ERROR_SUCCESS) && (val != 0);
}

const void* com_identity(const wux::DependencyObject& obj) noexcept {
    if (!obj) return nullptr;
    try {
        return winrt::get_abi(obj.as<winrt::Windows::Foundation::IUnknown>());
    } catch (...) {
        return winrt::get_abi(obj);
    }
}

uint8_t float_to_byte(float v) noexcept {
    float c = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(c * 255.0f));
}

TaskbarEdge detect_taskbar_edge(HWND hwnd) noexcept {
    if (!hwnd) return TaskbarEdge::Bottom;

    RECT rc{};
    const bool haveRect = GetWindowRect(hwnd, &rc) != FALSE;
    if (haveRect) {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi) && tap_window_rect_intersects_monitor(rc, mi.rcMonitor)) {
            const LONG w = rc.right - rc.left;
            const LONG h = rc.bottom - rc.top;
            if (h > w) {
                const LONG distLeft = std::abs(rc.left - mi.rcMonitor.left);
                const LONG distRight = std::abs(mi.rcMonitor.right - rc.right);
                return (distLeft <= distRight) ? TaskbarEdge::Left : TaskbarEdge::Right;
            }
            const LONG distTop = std::abs(rc.top - mi.rcMonitor.top);
            const LONG distBottom = std::abs(mi.rcMonitor.bottom - rc.bottom);
            return (distTop <= distBottom) ? TaskbarEdge::Top : TaskbarEdge::Bottom;
        }
    }

    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"Shell_TrayWnd") == 0) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.hWnd = hwnd;
        if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
            switch (abd.uEdge) {
                case ABE_LEFT:   return TaskbarEdge::Left;
                case ABE_TOP:    return TaskbarEdge::Top;
                case ABE_RIGHT:  return TaskbarEdge::Right;
                case ABE_BOTTOM: return TaskbarEdge::Bottom;
                default: break;
            }
        }
    }

    if (haveRect) {
        return ((rc.bottom - rc.top) > (rc.right - rc.left)) ? TaskbarEdge::Left : TaskbarEdge::Bottom;
    }
    return TaskbarEdge::Bottom;
}

bool detect_auto_hide_active() noexcept {
    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    UINT_PTR state = SHAppBarMessage(ABM_GETSTATE, &abd);
    return (state & ABS_AUTOHIDE) != 0;
}

bool is_valid_taskbar_hwnd_for_current_process(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return false;
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, 64) <= 0) return false;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

std::vector<HWND> enumerate_process_taskbars() noexcept {
    struct EnumCtx {
        DWORD pid;
        std::vector<HWND> hwnds;
    } ctx{ GetCurrentProcessId(), {} };

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<EnumCtx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != c->pid) return TRUE;
        wchar_t cls[64]{};
        if (GetClassNameW(hwnd, cls, 64) > 0) {
            if (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
                c->hwnds.push_back(hwnd);
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    return ctx.hwnds;
}

bool has_ancestor_by_name(const wux::DependencyObject& start, const wchar_t* targetName) {
    try {
        wux::DependencyObject cur = wux::Media::VisualTreeHelper::GetParent(start);
        for (int depth = 0; cur && depth < 10; ++depth) {
            if (auto fe = cur.try_as<wux::FrameworkElement>()) {
                if (fe.Name() == targetName) return true;
            }
            cur = wux::Media::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {
    }
    return false;
}

bool is_descendant_of(const XamlTreeIndex& treeSnap, uint64_t h, uint64_t ancHandle) {
    if (h == 0 || ancHandle == 0) return false;
    if (h == ancHandle) return true;
    for (uint64_t anc : treeSnap.ancestor_handles(h, false)) {
        if (anc == ancHandle) return true;
    }
    return false;
}

std::vector<std::pair<uint64_t, wux::FrameworkElement>> TapApplyPassContext::get_role_elements(
    const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
    TaskbarNodeRole role) {
    std::vector<std::pair<uint64_t, wux::FrameworkElement>> out;
    auto rit = rolesMap.find(role);
    if (rit == rolesMap.end()) return out;
    for (uint64_t h : rit->second) {
        auto oit = liveSnap.find(h);
        if (oit != liveSnap.end() && oit->second) {
            if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                out.emplace_back(h, fe);
            }
        }
    }
    return out;
}

wux::FrameworkElement TapApplyPassContext::first_role_element(
    const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& rolesMap,
    TaskbarNodeRole role,
    uint64_t* outHandle) {
    auto list = get_role_elements(rolesMap, role);
    if (list.empty()) return nullptr;
    if (outHandle) *outHandle = list.front().first;
    return list.front().second;
}

bool TapRootApplyContext::belongs_to_taskbar_frame(uint64_t h) {
    if (h == 0 || frameHandle == 0) return false;
    if (h == frameHandle) return true;
    for (uint64_t anc : pass->treeSnap.ancestor_handles(h, false)) {
        if (anc == frameHandle) return true;
    }
    return false;
}

bool TapRootApplyContext::is_effectively_visible(const wux::FrameworkElement& fe) {
    if (!fe) {
        return false;
    }
    try {
        if (fe.Visibility() != wux::Visibility::Visible || fe.Opacity() <= 0.01) {
            return false;
        }
        wux::DependencyObject cur = fe.try_as<wux::DependencyObject>();
        for (int depth = 0; cur && depth < 16; ++depth) {
            if (frameObj && cur == frameObj) {
                break;
            }
            if (auto curUi = cur.try_as<wux::UIElement>()) {
                if (curUi.Visibility() != wux::Visibility::Visible || curUi.Opacity() <= 0.01) {
                    return false;
                }
            }
            cur = wux::Media::VisualTreeHelper::GetParent(cur);
        }
        return true;
    } catch (...) {
        // Fail-open (P0-A2): a transient COM exception on a shared ancestor must
        // never drop every app button on the taskbar or clip them via SetWindowRgn.
        return true;
    }
}

Box TapRootApplyContext::measure_box_in_ref(const wux::FrameworkElement& fe) {
    Box b{};
    try {
        if (!fe || !refEl) return b;
        const double aw = fe.ActualWidth();
        const double ah = fe.ActualHeight();
        if (aw <= 0.5 || ah <= 0.5) return b;
        auto xf = fe.TransformToVisual(refEl);
        const wf::Rect r = xf.TransformBounds(wf::Rect{
            0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah) });
        b.x = r.X * dpiScale;
        b.y = r.Y * dpiScale;
        b.w = r.Width * dpiScale;
        b.h = r.Height * dpiScale;
    } catch (...) {
    }
    return b;
}

Box TapRootApplyContext::find_descendant_chrome(const wux::DependencyObject& rootObj) {
    try {
        std::deque<std::pair<wux::DependencyObject, int>> q;
        q.emplace_back(rootObj, 0);
        while (!q.empty()) {
            auto [cur, depth] = q.front();
            q.pop_front();
            if (!cur || depth > 6) continue;
            if (depth > 0) {
                if (auto border = cur.try_as<wux::Controls::Border>()) {
                    const auto nm = border.Name();
                    if ((nm == L"BackgroundElement" || nm == L"BackgroundBorder") &&
                        border.Visibility() == wux::Visibility::Visible) {
                        Box cb = measure_box_in_ref(border);
                        if (cb.valid()) return cb;
                    }
                }
            }
            const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
            for (int i = 0; i < cc; ++i) {
                q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, i), depth + 1);
            }
        }
    } catch (...) {
    }
    return Box{};
}

Box TapRootApplyContext::find_descendant_content_with_element(
    const wux::DependencyObject& rootObj,
    bool preferText,
    wux::FrameworkElement& outElement) {
    Box best{};
    bool hasBest = false;
    Box fallbackIcon{};
    bool hasFallbackIcon = false;
    wux::FrameworkElement bestElement{ nullptr };
    wux::FrameworkElement fallbackElement{ nullptr };
    auto union_box = [&](const Box& b, const wux::FrameworkElement& fe) {
        if (!b.valid()) return;
        if (!hasBest) {
            best = b;
            hasBest = true;
            bestElement = fe;
        } else {
            const float x0 = (std::min)(best.x, b.x);
            const float y0 = (std::min)(best.y, b.y);
            const float x1 = (std::max)(best.x + best.w, b.x + b.w);
            const float y1 = (std::max)(best.y + best.h, b.y + b.h);
            best = Box{ x0, y0, x1 - x0, y1 - y0 };
        }
    };
    auto measure_content_box = [&](const wux::FrameworkElement& fe) -> Box {
        Box b = measure_box_in_ref(fe);
        if (!b.valid() || !vertical) {
            return b;
        }
        // On vertical taskbars, SystemTray TextBlocks / Icons often arrange with
        // HorizontalAlignment::Stretch across the full 48 DIP slot even when the
        // rendered glyphs ("22:06", "РУС", icons) are much narrower. Tighten to
        // the real glyph/intrinsic width (read-only, never mutating layout) so
        // Airy / Balanced / Compact density presets genuinely control column width.
        try {
            if (auto tb = fe.try_as<wux::Controls::TextBlock>()) {
                const float origCenterX = b.x + b.w * 0.5f;
                const bool boxCenteredOnBar =
                    bgWidthPx > 1.0f &&
                    std::fabs(origCenterX - bgWidthPx * 0.5f) <= 4.0f * dpiScale;
                bool tightenedByCharRect = false;
                try {
                    const auto sPtr = tb.ContentStart();
                    const auto ePtr = tb.ContentEnd();
                    if (sPtr && ePtr) {
                        const wf::Rect sr = sPtr.GetCharacterRect(wux::Documents::LogicalDirection::Forward);
                        const wf::Rect er = ePtr.GetCharacterRect(wux::Documents::LogicalDirection::Backward);
                        if (std::isfinite(sr.X) && std::isfinite(sr.Width) &&
                            std::isfinite(er.X) && std::isfinite(er.Width) &&
                            std::isfinite(sr.Y) && std::isfinite(er.Y) &&
                            std::fabs(sr.Y - er.Y) < 4.0f) {
                            const float x0 = (std::min)(sr.X, er.X);
                            const float x1 = (std::max)(sr.X + sr.Width, er.X + er.Width);
                            const float glyphW = (x1 - x0) * dpiScale;
                            if (glyphW > 2.0f && glyphW < b.w - 1.0f) {
                                // If GetCharacterRect returned line-local 0-based bounds on a
                                // taskbar-centered TextBlock, preserve its visual center on the bar.
                                if (x0 <= 0.5f && boxCenteredOnBar) {
                                    b.x = origCenterX - glyphW * 0.5f;
                                } else {
                                    b.x += x0 * dpiScale;
                                }
                                b.w = glyphW;
                                tightenedByCharRect = true;
                            }
                        }
                    }
                } catch (...) {
                }
                if (!tightenedByCharRect) {
                    const float desiredW = static_cast<float>(tb.DesiredSize().Width) * dpiScale;
                    if (std::isfinite(desiredW) && desiredW > 2.0f && desiredW < b.w - 1.0f) {
                        const float extra = b.w - desiredW;
                        const auto align = tb.TextAlignment();
                        if (align == wux::TextAlignment::Center || boxCenteredOnBar) {
                            b.x += extra * 0.5f;
                        } else if (align == wux::TextAlignment::Right) {
                            b.x += extra;
                        }
                        b.w = desiredW;
                    }
                }
            } else if (fe.HorizontalAlignment() == wux::HorizontalAlignment::Stretch) {
                const float desiredW = static_cast<float>(fe.DesiredSize().Width) * dpiScale;
                if (std::isfinite(desiredW) && desiredW > 2.0f && desiredW < b.w - 1.0f) {
                    b.x += (b.w - desiredW) * 0.5f;
                    b.w = desiredW;
                }
            }
        } catch (...) {
        }
        return b;
    };
    try {
        std::deque<std::pair<wux::DependencyObject, int>> q;
        q.emplace_back(rootObj, 0);
        while (!q.empty()) {
            auto [cur, depth] = q.front();
            q.pop_front();
            if (!cur || depth > 16) continue;
            if (depth > 0) {
                if (auto fe = cur.try_as<wux::FrameworkElement>()) {
                    if (fe.Visibility() != wux::Visibility::Visible || fe.Opacity() <= 0.01) {
                        continue;
                    }
                    const auto nm = fe.Name();
                    if (nm == L"BadgeIcon" || nm == L"BadgeTextBlock") {
                        continue;
                    }
                    if (preferText) {
                        if (cur.try_as<wux::Controls::TextBlock>()) {
                            union_box(measure_content_box(fe), fe);
                        }
                    } else {
                        if (nm == L"Icon" || nm == L"AnimatedIcon") {
                            Box ib = measure_content_box(fe);
                            if (ib.valid()) {
                                outElement = fe;
                                return ib;
                            }
                        }
                        if (!hasFallbackIcon &&
                            (cur.try_as<wux::Controls::FontIcon>() ||
                             cur.try_as<wux::Controls::Image>())) {
                            Box ib = measure_content_box(fe);
                            if (ib.valid()) {
                                fallbackIcon = ib;
                                fallbackElement = fe;
                                hasFallbackIcon = true;
                            }
                        }
                    }
                }
            }
            const int cc = wux::Media::VisualTreeHelper::GetChildrenCount(cur);
            for (int i = 0; i < cc; ++i) {
                q.emplace_back(wux::Media::VisualTreeHelper::GetChild(cur, i), depth + 1);
            }
        }
    } catch (...) {
    }
    if (!preferText && !hasBest && hasFallbackIcon) {
        outElement = fallbackElement;
        return fallbackIcon;
    }
    outElement = hasBest ? bestElement : wux::FrameworkElement{ nullptr };
    return best;
}

Box TapRootApplyContext::find_descendant_content(const wux::DependencyObject& rootObj, bool preferText) {
    wux::FrameworkElement ignored{ nullptr };
    return find_descendant_content_with_element(rootObj, preferText, ignored);
}

uint64_t RoundlyTapSite::resolve_or_register_live_handle(
    const wux::DependencyObject& depObj,
    const std::unordered_map<const void*, uint64_t>& comIdToRealHandle,
    std::unordered_set<uint64_t>& seenSyntheticThisPass) noexcept {
    if (!depObj) return 0;
    const void* comId = com_identity(depObj);
    if (!comId) return 0;
    if (auto itReal = comIdToRealHandle.find(comId); itReal != comIdToRealHandle.end()) {
        const uint64_t maybeSynth = make_synthetic_handle(comId);
        bool hasSynth = false;
        {
            std::lock_guard<std::mutex> lock(m_syntheticMutex);
            hasSynth = m_syntheticObjects.find(maybeSynth) != m_syntheticObjects.end();
        }
        if (hasSynth) {
            if (!rollback_synthetic_handle(maybeSynth)) return 0;
            m_pipOriginByHandle.erase(maybeSynth);
            m_loggedPipOverlapHandles.erase(maybeSynth);
            m_xamlBackend.unregister_element(maybeSynth);
            m_syntheticObjects.erase(maybeSynth);
        }
        return itReal->second;
    }
    const uint64_t synthH = make_synthetic_handle(comId);
    {
        std::lock_guard<std::mutex> lock(m_syntheticMutex);
        auto itSyn = m_syntheticObjects.find(synthH);
        if (itSyn == m_syntheticObjects.end() || com_identity(itSyn->second) != comId) {
            m_syntheticObjects.insert_or_assign(synthH, depObj);
            m_xamlBackend.register_element(synthH, depObj);
        }
    }
    seenSyntheticThisPass.insert(synthH);
    return synthH;
}


std::wstring RoundlyTapSite::make_active_mutex_name(DWORD pid) noexcept {
    try {
        return L"Local\\RoundlyTAP.Active." + std::to_wstring(pid);
    } catch (...) {
        return L"Local\\RoundlyTAP.Active";
    }
}

bool RoundlyTapSite::acquire_singleton_mutex() noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_singletonMutex);
        if (m_activeMutex != nullptr) {
            return true;
        }
        const std::wstring mutexName = make_active_mutex_name(GetCurrentProcessId());
        SetLastError(ERROR_SUCCESS);
        HANDLE h = CreateMutexW(nullptr, FALSE, mutexName.c_str());
        const DWORD createErr = GetLastError();
        if (!h) {
            return false;
        }
        if (createErr == ERROR_ALREADY_EXISTS) {
            CloseHandle(h);
            return false;
        }
        const DWORD waitRes = WaitForSingleObject(h, 0u);
        if (waitRes != WAIT_OBJECT_0 && waitRes != WAIT_ABANDONED) {
            CloseHandle(h);
            return false;
        }
        m_activeMutex = h;
        m_activeMutexOwnerTid = GetCurrentThreadId();
        return true;
    } catch (...) {
        return false;
    }
}

void RoundlyTapSite::release_singleton_mutex() noexcept {
    try {
        HANDLE h = nullptr;
        DWORD ownerTid = 0u;
        {
            std::lock_guard<std::mutex> lock(m_singletonMutex);
            h = m_activeMutex;
            ownerTid = m_activeMutexOwnerTid;
            m_activeMutex = nullptr;
            m_activeMutexOwnerTid = 0u;
        }
        if (h) {
            if (ownerTid == GetCurrentThreadId()) {
                ReleaseMutex(h);
            }
            CloseHandle(h);
        }
    } catch (...) {
    }
}

RoundlyTapSite::RoundlyTapSite()
    : m_rollback(&m_xamlBackend) {
    g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
    m_config = make_default_config();
    m_config.enabled = 0; // Stay passive until daemon sends active config
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_sendEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_surfaceDrainEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

RoundlyTapSite::~RoundlyTapSite() noexcept {
    try {
        if (m_xamlRootCallbackOwner) {
            m_xamlRootCallbackOwner->store(nullptr, std::memory_order_release);
        }
        shutdown_internal();
        // Guarantee no std::thread remains joinable so std::terminate can never fire in explorer.exe.
        auto ensure_thread_stopped = [](std::thread& t) noexcept {
            try {
                if (!t.joinable()) return;
                if (t.get_id() != std::this_thread::get_id()) {
                    t.join();
                } else {
                    t.detach();
                }
            } catch (...) {
                try {
                    if (t.joinable()) t.detach();
                } catch (...) {
                }
            }
        };
        if (m_stopEvent) SetEvent(m_stopEvent);
        if (m_sendEvent) SetEvent(m_sendEvent);
        ensure_thread_stopped(m_inboundServerThread);
        ensure_thread_stopped(m_outboundThread);
        release_singleton_mutex();
        if (m_stopEvent) {
            CloseHandle(m_stopEvent);
            m_stopEvent = nullptr;
        }
        if (m_sendEvent) {
            CloseHandle(m_sendEvent);
            m_sendEvent = nullptr;
        }
        if (m_surfaceDrainEvent) {
            CloseHandle(m_surfaceDrainEvent);
            m_surfaceDrainEvent = nullptr;
        }
    } catch (...) {
    }
    g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
}

HRESULT STDMETHODCALLTYPE RoundlyTapSite::QueryInterface(REFIID riid, void** ppv) noexcept {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) {
        *ppv = static_cast<IObjectWithSite*>(this);
    } else if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2)) {
        *ppv = static_cast<IVisualTreeServiceCallback2*>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

ULONG STDMETHODCALLTYPE RoundlyTapSite::AddRef() noexcept {
    return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
}

ULONG STDMETHODCALLTYPE RoundlyTapSite::Release() noexcept {
    long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (count == 0) {
        const DWORD uiTid = m_uiThreadId.load(std::memory_order_acquire);
        if (!m_stoodDown.load(std::memory_order_acquire) &&
            uiTid != 0 && uiTid != GetCurrentThreadId() &&
            !m_finalReleaseQueued.exchange(true, std::memory_order_acq_rel)) {
            // Keep a temporary reference alive while dispatching so a failed
            // dispatch_to_ui cannot trigger recursive deletion inside selfRef.
            m_refCount.store(1, std::memory_order_release);
            const bool queued = dispatch_to_ui([this]() noexcept {
                shutdown_internal();
            }, true);
            if (!queued) {
                shutdown_internal();
            }
            if (m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1 == 0) {
                delete this;
            }
            return 0;
        }
        delete this;
        return 0;
    }
    return static_cast<ULONG>(count);
}

HRESULT STDMETHODCALLTYPE RoundlyTapSite::SetSite(IUnknown* pUnkSite) noexcept {
    try {
        if (!pUnkSite) {
            if (m_stoodDown.load(std::memory_order_acquire)) {
                m_shutdownDone.store(true, std::memory_order_release);
                return S_OK;
            }
            shutdown_internal();
            return S_OK;
        }

        // Per-process singleton mutex: if another TAP instance is already active in
        // this explorer.exe process, stand down cleanly as a no-op without mutating
        // XAML, SetWindowRgn, or tearing down the active instance.
        if (!acquire_singleton_mutex()) {
            m_stoodDown.store(true, std::memory_order_release);
            return S_OK;
        }
        m_stoodDown.store(false, std::memory_order_release);

        m_uiThreadId.store(GetCurrentThreadId(), std::memory_order_release);

        // Stop any previous session first. After Detach the worker threads are joinable
        // but finished; a reused COM site must not keep stale callbacks, timers, tree,
        // motion or pending surface state across re-attach.
        clear_daemon_watcher();
        if (m_stopEvent) SetEvent(m_stopEvent);
        if (m_sendEvent) SetEvent(m_sendEvent);
        {
            std::lock_guard<std::mutex> tlock(m_timerMutex);
            m_stopping.store(true, std::memory_order_release);
        }
        cleanup_timer();
        if (m_inboundServerThread.joinable()) {
            if (m_inboundServerThread.get_id() != std::this_thread::get_id()) {
                m_inboundServerThread.join();
            } else {
                m_inboundServerThread.detach();
            }
        }
        if (m_outboundThread.joinable()) {
            if (m_outboundThread.get_id() != std::this_thread::get_id()) {
                m_outboundThread.join();
            } else {
                m_outboundThread.detach();
            }
        }

        winrt::com_ptr<IVisualTreeService3> oldVts;
        {
            std::lock_guard<std::mutex> lock(m_comMutex);
            oldVts = std::move(m_vts);
            m_vts = nullptr;
            m_diag = nullptr;
            m_site = nullptr;
            m_coreDisp = nullptr;
            m_dq = nullptr;
        }
        if (oldVts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
            oldVts->UnadviseVisualTreeChange(this);
        }

        // Reset all lifecycle flags and per-session state BEFORE AdviseVisualTreeChange:
        // XAML delivers the initial visual-tree snapshot synchronously from Advise, and
        // OnVisualTreeChange rejects Add events while stopping/unadvised.
        // Keep the per-process singleton mutex held across same-instance re-attach.
        perform_ui_teardown_on_current_thread(false, false);
        {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            m_treeIndex.clear();
            m_rootToHwnd.clear();
            m_roleHandles.clear();
            m_handleRole.clear();
            m_liveObjects.clear();
            m_profileDepartedHandles.clear();
            ++m_treeGeneration;
        }
        {
            std::lock_guard<std::mutex> olock(m_outboundMutex);
            m_sendHeartbeat = true;
            m_motionChannel.reset_for_reconnect();
            m_needMotionCaps = true;
            m_pointerMailbox.reset();
            m_pointerMonitors.clear();
            m_pendingMotionPlans.clear();
            m_retryMotionPlans.clear();
            m_surfaceStateQueue.clear();
            m_surfaceDrainMode.store(false, std::memory_order_release);
            m_surfaceStatesInFlight = 0u;
            if (m_retryMotionPlans.empty()) m_motionRetryAfterTick = 0u;
            m_pendingLayoutFrames.clear();
            m_lastSentLayoutsByMonitor.clear();
            m_retryLayoutsByMonitor.clear();
            m_retryAppliedsByMonitor.clear();
            m_traceMetaByMonitor.clear();
            m_pendingRoleHealth = RoundlyRoleHealthPayload{};
            m_hasPendingRoleHealth = false;
            m_hasReportedRoleHealth = false;
            m_lastReportedRoleMask = 0;
            m_lastReportedObservationOnly = 0;
            m_lastReportedStylingAllowed = 0;
            std::memset(m_lastReportedProfileId, 0, sizeof(m_lastReportedProfileId));
            m_logQueue.clear();
        }
        {
            std::lock_guard<std::mutex> mlock(m_motionMutex);
            m_motionSamplers.clear();
            m_sourceSwitchByMonitor.clear();
            m_readySurfaceByMonitor.clear();
            m_surfaceBindingByMonitor.clear();
            m_surfaceStateByTransitionId.clear();
            m_activeSurfaceStateByMonitor.clear();
            m_lastMotionLayoutByMonitor.clear();
            m_motionPlanState.new_epoch();
        }
        m_staticSurfacePlanGate.reset();
        m_motionLogLimiter.reset();
        m_lastMotionSigByMonitor.clear();
        m_motionPlanResync.store(false, std::memory_order_release);
        m_needResyncLiveObjects.store(false, std::memory_order_release);
        m_needRefreshWallpaperBrush.store(false, std::memory_order_release);
        m_loggedObserveHold.store(false, std::memory_order_release);
        if (m_stopEvent) ResetEvent(m_stopEvent);
        if (m_sendEvent) ResetEvent(m_sendEvent);
        m_shutdownDone.store(false, std::memory_order_release);
        m_finalReleaseQueued.store(false, std::memory_order_release);
        m_detachInProgress.store(false, std::memory_order_release);
        m_unadvised.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> tlock(m_timerMutex);
            m_stopping.store(false, std::memory_order_release);
        }

        DWORD parsedDaemonPid = 0;
        {
            std::lock_guard<std::mutex> lock(m_comMutex);
            m_site.copy_from(pUnkSite);
            pUnkSite->QueryInterface(IID_PPV_ARGS(m_diag.put()));
            pUnkSite->QueryInterface(IID_PPV_ARGS(m_vts.put()));

            m_daemonPipeName = roundly::kDaemonPipeName;
            m_tapPipeName = roundly::kTapPipeName;
            if (m_diag) {
                BSTR bInit = nullptr;
                if (SUCCEEDED(m_diag->GetInitializationData(&bInit)) && bInit) {
                    std::wstring initStr(bInit, SysStringLen(bInit));
                    SysFreeString(bInit);
                    if (!initStr.empty()) {
                        const size_t sep = initStr.find(L'|');
                        const std::wstring firstPart = (sep == std::wstring::npos) ? initStr : initStr.substr(0, sep);
                        if (firstPart.rfind(L"\\\\.\\pipe\\", 0) == 0) {
                            m_daemonPipeName = firstPart;
                        }
                        const size_t pidPos = initStr.find(L"|pid=");
                        if (pidPos != std::wstring::npos) {
                            unsigned long pval = wcstoul(initStr.c_str() + pidPos + 5, nullptr, 10);
                            if (pval > 0) {
                                parsedDaemonPid = static_cast<DWORD>(pval);
                            }
                        }
                        const size_t tapPipePos = initStr.find(L"|tappipe=");
                        if (tapPipePos != std::wstring::npos) {
                            const size_t valStart = tapPipePos + 9;
                            const size_t valEnd = initStr.find(L'|', valStart);
                            const std::wstring tapPipeVal = (valEnd == std::wstring::npos)
                                ? initStr.substr(valStart)
                                : initStr.substr(valStart, valEnd - valStart);
                            if (tapPipeVal.rfind(L"\\\\.\\pipe\\", 0) == 0) {
                                m_tapPipeName = tapPipeVal;
                            }
                        }
                    }
                }

                winrt::com_ptr<IInspectable> dispInsp;
                if (SUCCEEDED(m_diag->GetDispatcher(dispInsp.put())) && dispInsp) {
                    wf::IInspectable rtDisp{ nullptr };
                    winrt::attach_abi(rtDisp, dispInsp.detach());
                    m_coreDisp = rtDisp.try_as<winrt::Windows::UI::Core::CoreDispatcher>();
                }
                try {
                    m_dq = winrt::Windows::System::DispatcherQueue::GetForCurrentThread();
                } catch (...) {
                }
            }
        }

        register_xaml_properties();
        m_needSubclassScan.store(true, std::memory_order_release);
        install_taskbar_subclasses();

        if (m_vts) {
            m_vts->AdviseVisualTreeChange(this);
        }
        if (m_sendEvent) SetEvent(m_sendEvent);
        start_daemon_watcher(parsedDaemonPid);
        queue_tap_log(std::string("RoundlyTAP SetSite attached (ver=") + ROUNDLY_VERSION_STR + ")");

        if (!m_inboundServerThread.joinable()) {
            m_inboundServerThread = std::thread([this]() { inbound_server_main(); });
        }
        if (!m_outboundThread.joinable()) {
            m_outboundThread = std::thread([this]() { outbound_client_main(); });
        }

        return S_OK;
    } catch (...) {
        return S_OK;
    }
}

HRESULT STDMETHODCALLTYPE RoundlyTapSite::GetSite(REFIID riid, void** ppvSite) noexcept {
    try {
        if (!ppvSite) return E_POINTER;
        *ppvSite = nullptr;
        std::lock_guard<std::mutex> lock(m_comMutex);
        if (!m_site) return E_FAIL;
        return m_site->QueryInterface(riid, ppvSite);
    } catch (...) {
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE RoundlyTapSite::OnVisualTreeChange(
    ParentChildRelation relation,
    VisualElement element,
    VisualMutationType mutationType) noexcept {
    try {
        if (m_stoodDown.load(std::memory_order_acquire) ||
            m_stopping.load(std::memory_order_acquire) ||
            m_unadvised.load(std::memory_order_acquire)) {
            return S_OK;
        }

        if (element.Handle == 0) {
            return S_OK;
        }

        if (mutationType == Add) {
            XamlNodeInfo info{};
            info.handle = static_cast<uint64_t>(element.Handle);
            info.parentHandle = static_cast<uint64_t>(relation.Parent);
            if (element.Type) info.type.assign(element.Type, SysStringLen(element.Type));
            if (element.Name) info.name.assign(element.Name, SysStringLen(element.Name));

            auto diag = local_diag();
            winrt::com_ptr<IInspectable> inspAbi;
            wux::DependencyObject depObj{ nullptr };
            HWND detectedRootHwnd = nullptr;
            if (diag && SUCCEEDED(diag->GetIInspectableFromHandle(element.Handle, inspAbi.put())) && inspAbi) {
                try {
                    if (auto xamlSourceNative = inspAbi.try_as<IDesktopWindowXamlSourceNative>()) {
                        HWND islandHwnd = nullptr;
                        if (SUCCEEDED(xamlSourceNative->get_WindowHandle(&islandHwnd)) && islandHwnd) {
                            HWND topTaskbar = GetAncestor(islandHwnd, GA_ROOT);
                            if (topTaskbar) {
                                detectedRootHwnd = topTaskbar;
                            }
                        }
                    }
                    wf::IInspectable insp{ nullptr };
                    winrt::attach_abi(insp, inspAbi.detach());
                    depObj = insp.try_as<wux::DependencyObject>();
                    if (auto fe = insp.try_as<wux::FrameworkElement>()) {
                        info.visible = (fe.Visibility() == wux::Visibility::Visible);
                        info.automationId = wux::Automation::AutomationProperties::GetAutomationId(fe).c_str();
                        info.automationName = wux::Automation::AutomationProperties::GetName(fe).c_str();
                    }
                } catch (...) {
                }
            }

            TaskbarNodeRole role = TaskbarNodeRole::Unknown;
            uint64_t nodeRootH = 0;
            bool signalHealth = false;
            bool anyDescRoleTracked = false;
            std::vector<uint64_t> needResolveHandles;
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                m_treeIndex.upsert(info);
                nodeRootH = m_treeIndex.root_handle(info.handle);
                if (detectedRootHwnd && nodeRootH != 0 &&
                    is_valid_taskbar_hwnd_for_current_process(detectedRootHwnd)) {
                    m_rootToHwnd[nodeRootH] = detectedRootHwnd;
                }
                role = SelectorEngine::classify_node_with_profile(info, m_treeIndex, m_selectorProfile);
                if (auto prevIt = m_handleRole.find(info.handle); prevIt != m_handleRole.end()) {
                    if (prevIt->second != role) {
                        if (auto oldRoleIt = m_roleHandles.find(prevIt->second); oldRoleIt != m_roleHandles.end()) {
                            oldRoleIt->second.erase(info.handle);
                            if (oldRoleIt->second.empty()) {
                                m_roleHandles.erase(oldRoleIt);
                            }
                        }
                        if (role == TaskbarNodeRole::Unknown) {
                            m_handleRole.erase(prevIt);
                        }
                    }
                }
                if (role != TaskbarNodeRole::Unknown) {
                    m_roleHandles[role].insert(info.handle);
                    m_handleRole[info.handle] = role;
                }

                // Re-classify indexed descendants that may have arrived before their ancestor links
                for (uint64_t dh : m_treeIndex.descendant_handles(info.handle)) {
                    const XamlNodeInfo* dNode = m_treeIndex.find(dh);
                    if (!dNode) continue;
                    const TaskbarNodeRole newRole = SelectorEngine::classify_node_with_profile(*dNode, m_treeIndex, m_selectorProfile);
                    auto oldIt = m_handleRole.find(dh);
                    const TaskbarNodeRole oldRole = (oldIt != m_handleRole.end()) ? oldIt->second : TaskbarNodeRole::Unknown;
                    if (newRole != oldRole) {
                        if (oldRole != TaskbarNodeRole::Unknown) {
                            auto rIt = m_roleHandles.find(oldRole);
                            if (rIt != m_roleHandles.end()) {
                                rIt->second.erase(dh);
                                if (rIt->second.empty()) {
                                    m_roleHandles.erase(rIt);
                                }
                            }
                            m_handleRole.erase(oldIt);
                        }
                        if (newRole != TaskbarNodeRole::Unknown) {
                            m_roleHandles[newRole].insert(dh);
                            m_handleRole[dh] = newRole;
                            anyDescRoleTracked = true;
                            if (m_liveObjects.find(dh) == m_liveObjects.end()) {
                                needResolveHandles.push_back(dh);
                            }
                        }
                    }
                }

                RoundlyRoleHealthPayload dummyHealth{};
                signalHealth = queue_role_health_if_changed_locked(dummyHealth, false);
            }

            if (!needResolveHandles.empty()) {
                auto descendantDiag = local_diag();
                if (descendantDiag) {
                    std::vector<std::pair<uint64_t, wux::DependencyObject>> resolvedDesc;
                    resolvedDesc.reserve(needResolveHandles.size());
                    for (uint64_t dh : needResolveHandles) {
                        winrt::com_ptr<IInspectable> dInspAbi;
                        if (SUCCEEDED(descendantDiag->GetIInspectableFromHandle(dh, dInspAbi.put())) && dInspAbi) {
                            try {
                                wf::IInspectable dInsp{ nullptr };
                                winrt::attach_abi(dInsp, dInspAbi.detach());
                                if (auto dDepObj = dInsp.try_as<wux::DependencyObject>()) {
                                    resolvedDesc.emplace_back(dh, std::move(dDepObj));
                                }
                            } catch (...) {
                            }
                        }
                    }
                    if (!resolvedDesc.empty()) {
                        std::lock_guard<std::mutex> lock(m_treeMutex);
                        for (auto& [dh, dDepObj] : resolvedDesc) {
                            if (m_handleRole.find(dh) != m_handleRole.end()) {
                                m_xamlBackend.register_element(dh, dDepObj);
                                m_liveObjects.insert_or_assign(dh, std::move(dDepObj));
                            }
                        }
                    }
                }
            }

            if (signalHealth && m_sendEvent) {
                SetEvent(m_sendEvent);
            }

            if (depObj && role != TaskbarNodeRole::Unknown) {
                m_xamlBackend.register_element(info.handle, depObj);
                std::lock_guard<std::mutex> lock(m_treeMutex);
                m_liveObjects.insert_or_assign(info.handle, depObj);
            }

            if (role != TaskbarNodeRole::Unknown || anyDescRoleTracked) {
                uint64_t genAfter = 0;
                bool triggerPollBurst =
                    (role == TaskbarNodeRole::AppButton ||
                     role == TaskbarNodeRole::StartButton ||
                     role == TaskbarNodeRole::WidgetsButton);
                {
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    ++m_treeGeneration;
                    genAfter = m_treeGeneration;
                    if (!triggerPollBurst) {
                        if (const XamlNodeInfo* parentInfo = m_treeIndex.find(info.parentHandle)) {
                            if (parentInfo->name == L"TaskbarFrameRepeater" ||
                                parentInfo->type.find(L"ItemsRepeater") != std::wstring::npos) {
                                triggerPollBurst = true;
                            }
                        }
                    }
                }
                if (triggerPollBurst) {
                    std::lock_guard<std::mutex> tlock(m_timerMutex);
                    m_transitionPollBurst.trigger(static_cast<uint64_t>(GetTickCount64()));
                }
                roundly::transition_trace().record(
                    roundly::TransitionStage::LocalXamlMutation,
                    0u, static_cast<uint32_t>(genAfter), 0ull, tap_qpc_now(),
                    1.0f, roundly::kTraceFlagLocal);
                schedule_layout_refresh(4);
            }
        } else if (mutationType == Remove) {
            const uint64_t h = static_cast<uint64_t>(element.Handle);
            revoke_xaml_root_subscription_ui(h);
            cleanup_persistent_tree_for_handle(h);
            m_animGeometry.note_removed(h, static_cast<uint64_t>(GetTickCount64()));
            m_slotPresenceByHandle.erase(h);
            m_pipOriginByHandle.erase(h);
            m_loggedPipOverlapHandles.erase(h);
            m_rollback.forget_element(h);
            m_xamlBackend.unregister_element(h);

            bool wasTracked = false;
            bool triggerPollBurst = false;
            bool signalHealth = false;
            HWND removedRootHwnd = nullptr;
            uint64_t genAfterRemove = 0;
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                if (const XamlNodeInfo* nodeBefore = m_treeIndex.find(h)) {
                    if (const XamlNodeInfo* parentInfo = m_treeIndex.find(nodeBefore->parentHandle)) {
                        if (parentInfo->name == L"TaskbarFrameRepeater" ||
                            parentInfo->type.find(L"ItemsRepeater") != std::wstring::npos) {
                            triggerPollBurst = true;
                        }
                    }
                }
                m_treeIndex.remove(h);
                auto rhit = m_rootToHwnd.find(h);
                if (rhit != m_rootToHwnd.end()) {
                    removedRootHwnd = rhit->second;
                    m_rootToHwnd.erase(rhit);
                }
                m_liveObjects.erase(h);
                m_profileDepartedHandles.erase(h);
                auto it = m_handleRole.find(h);
                if (it != m_handleRole.end()) {
                    wasTracked = true;
                    if (it->second == TaskbarNodeRole::AppButton ||
                        it->second == TaskbarNodeRole::StartButton ||
                        it->second == TaskbarNodeRole::WidgetsButton) {
                        triggerPollBurst = true;
                    }
                    ++m_treeGeneration;
                    genAfterRemove = m_treeGeneration;
                    auto rit = m_roleHandles.find(it->second);
                    if (rit != m_roleHandles.end()) {
                        rit->second.erase(h);
                        if (rit->second.empty()) {
                            m_roleHandles.erase(rit);
                        }
                    }
                    m_handleRole.erase(it);
                } else {
                    // Defensive cleanup: remove any stale entry from role buckets even if m_handleRole missed it.
                    for (auto rit = m_roleHandles.begin(); rit != m_roleHandles.end();) {
                        if (rit->second.erase(h) > 0u) {
                            wasTracked = true;
                            if (rit->first == TaskbarNodeRole::AppButton ||
                                rit->first == TaskbarNodeRole::StartButton ||
                                rit->first == TaskbarNodeRole::WidgetsButton) {
                                triggerPollBurst = true;
                            }
                        }
                        if (rit->second.empty()) {
                            rit = m_roleHandles.erase(rit);
                        } else {
                            ++rit;
                        }
                    }
                    if (wasTracked) {
                        ++m_treeGeneration;
                        genAfterRemove = m_treeGeneration;
                    }
                }
                RoundlyRoleHealthPayload dummyHealth{};
                signalHealth = queue_role_health_if_changed_locked(dummyHealth, false);
            }
            roundly::transition_trace().record(
                roundly::TransitionStage::LocalXamlMutation,
                0u, static_cast<uint32_t>(genAfterRemove), 0ull, tap_qpc_now(),
                -1.0f, roundly::kTraceFlagLocal);
            roundly::transition_trace().record(
                roundly::TransitionStage::RemoveFade,
                0u, static_cast<uint32_t>(genAfterRemove), 0ull, tap_qpc_now(),
                static_cast<float>(anim_sync::kRemovalOutlineMs), roundly::kTraceFlagLocal);
            if (removedRootHwnd != nullptr) {
                m_animGeometry.invalidate_root(h);
                m_hrgnEnvelope.clear(removedRootHwnd);
                m_rgnDedup.restore_hwnd(removedRootHwnd);
                m_dockedRegionGuard.forget(removedRootHwnd);
                m_lastHrgnKeyByHwnd.erase(removedRootHwnd);
                auto mkit = m_rootToMonitorKey.find(h);
                if (mkit != m_rootToMonitorKey.end()) {
                    const uint32_t removedMonKey = mkit->second;
                    m_rootToMonitorKey.erase(mkit);
                    bool stillOwned = false;
                    for (const auto& [otherRoot, otherMon] : m_rootToMonitorKey) {
                        (void)otherRoot;
                        if (otherMon == removedMonKey) {
                            stillOwned = true;
                            break;
                        }
                    }
                    if (!stillOwned && removedMonKey != 0u) {
                        cleanup_removed_monitor_state_ui(removedMonKey);
                    }
                }
            }
            if (signalHealth && m_sendEvent) {
                SetEvent(m_sendEvent);
            }

            if (wasTracked) {
                if (triggerPollBurst) {
                    std::lock_guard<std::mutex> tlock(m_timerMutex);
                    m_transitionPollBurst.trigger(static_cast<uint64_t>(GetTickCount64()));
                }
                schedule_layout_refresh(4);
            }
        }

        return S_OK;
    } catch (...) {
        return S_OK;
    }
}

HRESULT STDMETHODCALLTYPE RoundlyTapSite::OnElementStateChanged(
    InstanceHandle,
    VisualElementState,
    LPCWSTR) noexcept {
    return S_OK;
}

LRESULT CALLBACK RoundlyTapSite::taskbar_subclass_proc(
    HWND hwnd,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam,
    UINT_PTR uIdSubclass,
    DWORD_PTR dwRefData) noexcept {
    try {
        auto* self = reinterpret_cast<RoundlyTapSite*>(dwRefData);
        if (uMsg == WM_NCDESTROY) {
            RemoveWindowSubclass(hwnd, taskbar_subclass_proc, uIdSubclass);
            if (self) {
                {
                    std::lock_guard<std::mutex> lock(self->m_subclassMutex);
                    self->m_subclassedHwnds.erase(hwnd);
                }
                self->m_needSubclassScan.store(true, std::memory_order_release);
            }
            return DefSubclassProc(hwnd, uMsg, wParam, lParam);
        }

        if (self && !self->m_stopping.load(std::memory_order_acquire)) {
            if (uMsg == WM_DPICHANGED || uMsg == WM_DISPLAYCHANGE) {
                if (uMsg == WM_DISPLAYCHANGE) {
                    self->m_needSubclassScan.store(true, std::memory_order_release);
                }
                self->schedule_layout_refresh(20);
                self->schedule_settle_refresh(kTapDpiDisplaySettleDelayMs);
            } else if (uMsg == WM_WINDOWPOSCHANGED) {
                self->schedule_layout_refresh(20);
            } else if (uMsg == WM_THEMECHANGED ||
                       uMsg == WM_SETTINGCHANGE ||
                       (uMsg == WM_POWERBROADCAST &&
                        (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND))) {
                self->m_needRefreshWallpaperBrush.store(true, std::memory_order_release);
                self->schedule_layout_refresh(120);
            }
        }
    } catch (...) {
    }
    return DefSubclassProc(hwnd, uMsg, wParam, lParam);
}

void RoundlyTapSite::register_xaml_properties() noexcept {
    try {
        m_xamlBackend.register_property(kPropOpacity, wux::UIElement::OpacityProperty());
        m_xamlBackend.register_property(kPropWidth, wux::FrameworkElement::WidthProperty());
        m_xamlBackend.register_property(kPropHeight, wux::FrameworkElement::HeightProperty());
        m_xamlBackend.register_property(kPropMaxWidth, wux::FrameworkElement::MaxWidthProperty());
        m_xamlBackend.register_property(kPropMaxHeight, wux::FrameworkElement::MaxHeightProperty());
        m_xamlBackend.register_property(kPropMargin, wux::FrameworkElement::MarginProperty());
        m_xamlBackend.register_property(kPropHAlign, wux::FrameworkElement::HorizontalAlignmentProperty());
        m_xamlBackend.register_property(kPropVAlign, wux::FrameworkElement::VerticalAlignmentProperty());
        m_xamlBackend.register_property(kPropBorderCornerRadius, wux::Controls::Border::CornerRadiusProperty());
        m_xamlBackend.register_property(kPropControlCornerRadius, wux::Controls::Control::CornerRadiusProperty());
        m_xamlBackend.register_property(kPropBorderThickness, wux::Controls::Border::BorderThicknessProperty());
    } catch (...) {
    }
}

void RoundlyTapSite::install_taskbar_subclasses() noexcept {
    try {
        const DWORD curTid = GetCurrentThreadId();
        auto hwnds = enumerate_process_taskbars();
        std::lock_guard<std::mutex> lock(m_subclassMutex);
        for (HWND hwnd : hwnds) {
            if (GetWindowThreadProcessId(hwnd, nullptr) != curTid) continue;
            if (m_subclassedHwnds.find(hwnd) != m_subclassedHwnds.end()) continue;
            if (SetWindowSubclass(hwnd, taskbar_subclass_proc, kTaskbarSubclassId, reinterpret_cast<DWORD_PTR>(this))) {
                m_subclassedHwnds.insert(hwnd);
            }
        }
        m_needSubclassScan.store(false, std::memory_order_release);
    } catch (...) {
    }
}

void RoundlyTapSite::ensure_taskbar_subclassed(HWND hwnd) noexcept {
    try {
        if (!hwnd || !IsWindow(hwnd)) return;
        const DWORD curTid = GetCurrentThreadId();
        if (GetWindowThreadProcessId(hwnd, nullptr) != curTid) return;
        std::lock_guard<std::mutex> lock(m_subclassMutex);
        if (m_subclassedHwnds.find(hwnd) != m_subclassedHwnds.end()) return;
        if (SetWindowSubclass(hwnd, taskbar_subclass_proc, kTaskbarSubclassId, reinterpret_cast<DWORD_PTR>(this))) {
            m_subclassedHwnds.insert(hwnd);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::ensure_xaml_root_subscription_ui(
    uint64_t rootH,
    const wux::FrameworkElement& taskbarFrame) noexcept {
    try {
        if (rootH == 0u || !taskbarFrame) return;
        auto xr = taskbarFrame.XamlRoot();
        if (!xr) return;
        auto& sub = m_xamlRootSubsByRoot[rootH];
        if (sub.subscribed) {
            if (auto existing = sub.xamlRoot.get(); existing && existing == xr) {
                return;
            }
            sub.revoke();
        }
        sub.xamlRoot = winrt::make_weak(xr);
        auto owner = m_xamlRootCallbackOwner;
        sub.token = xr.Changed([owner](wux::XamlRoot const&, wux::XamlRootChangedEventArgs const&) {
            if (!owner) return;
            RoundlyTapSite* self = owner->load(std::memory_order_acquire);
            if (self && !self->m_stopping.load(std::memory_order_acquire)) {
                self->schedule_layout_refresh(kTapDpiRescaleRetryMs);
                self->schedule_settle_refresh(kTapDpiDisplaySettleDelayMs);
            }
        });
        sub.subscribed = true;
    } catch (...) {
    }
}

void RoundlyTapSite::revoke_xaml_root_subscription_ui(uint64_t rootH) noexcept {
    try {
        auto it = m_xamlRootSubsByRoot.find(rootH);
        if (it != m_xamlRootSubsByRoot.end()) {
            it->second.revoke();
            m_xamlRootSubsByRoot.erase(it);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::revoke_all_xaml_root_subscriptions_ui() noexcept {
    try {
        for (auto& [rootH, sub] : m_xamlRootSubsByRoot) {
            (void)rootH;
            sub.revoke();
        }
        m_xamlRootSubsByRoot.clear();
    } catch (...) {
    }
}

void RoundlyTapSite::cleanup_removed_monitor_state_ui(uint32_t monitorKey) noexcept {
    try {
        if (monitorKey == 0u) return;
        {
            std::lock_guard<std::mutex> slock(m_surfaceMutex);
            auto pit = m_pendingSurfacesByMonitor.find(monitorKey);
            if (pit != m_pendingSurfacesByMonitor.end()) {
                if (pit->second) CloseHandle(pit->second);
                m_pendingSurfacesByMonitor.erase(pit);
            }
            m_pendingSurfaceBindingSerialByMonitor.erase(monitorKey);
            m_boundSurfacesByMonitor.erase(monitorKey);
            m_lastAcceptedSurfaceHandleByMonitor.erase(monitorKey);
        }
        {
            std::lock_guard<std::mutex> alock(m_appearanceMutex);
            if (const auto* cached = m_appearanceCache.find(monitorKey)) {
                m_removedAppearanceWatermarkByMonitor[monitorKey] = { cached->daemonEpoch, cached->serial };
            }
        }
        {
            std::lock_guard<std::mutex> olock(m_outboundMutex);
            m_lastSentLayoutsByMonitor.erase(monitorKey);
            m_retryLayoutsByMonitor.erase(monitorKey);
            m_lastQueuedAppliedByMonitor.erase(monitorKey);
            m_retryAppliedsByMonitor.erase(monitorKey);
            m_traceMetaByMonitor.erase(monitorKey);
            m_pendingMotionPlans.erase(monitorKey);
            m_retryMotionPlans.erase(monitorKey);
            m_pointerMonitors.erase(monitorKey);
            for (auto it = m_pendingLayoutFrames.begin(); it != m_pendingLayoutFrames.end();) {
                if (it->monitorIndex == monitorKey) it = m_pendingLayoutFrames.erase(it);
                else ++it;
            }
            for (auto it = m_pendingAppliedAppearances.begin(); it != m_pendingAppliedAppearances.end();) {
                if (it->analysis.monitorKey == monitorKey) it = m_pendingAppliedAppearances.erase(it);
                else ++it;
            }
        }
        {
            std::lock_guard<std::mutex> mlock(m_motionMutex);
            m_motionSamplers.erase(monitorKey);
            m_sourceSwitchByMonitor.erase(monitorKey);
            m_surfaceBindingByMonitor.erase(monitorKey);
            m_readySurfaceByMonitor.erase(monitorKey);
            m_activeSurfaceStateByMonitor.erase(monitorKey);
            m_lastMotionLayoutByMonitor.erase(monitorKey);
        }
        m_staticSurfacePlanGate.reset(monitorKey);
        m_lastMotionSigByMonitor.erase(monitorKey);
        m_layoutCommitGates.erase(monitorKey);
        m_lastValidLayoutByMonitor.erase(monitorKey);
        m_fitSettleByMonitor.erase(monitorKey);
        m_lastFitcheckByMonitor.erase(monitorKey);
        m_lastStateLogByMonitor.erase(monitorKey);
        m_animTransitionKeyByMonitor.erase(monitorKey);
        m_animTransitionIdByMonitor.erase(monitorKey);
    } catch (...) {
    }
}

void RoundlyTapSite::remove_all_subclasses_and_restore_rgn() noexcept {
    try {
        const DWORD curTid = GetCurrentThreadId();
        std::vector<HWND> hwnds;
        {
            std::lock_guard<std::mutex> lock(m_subclassMutex);
            hwnds.assign(m_subclassedHwnds.begin(), m_subclassedHwnds.end());
            m_subclassedHwnds.clear();
        }
        m_needSubclassScan.store(true, std::memory_order_release);
        for (HWND hwnd : hwnds) {
            if (IsWindow(hwnd)) {
                if (GetWindowThreadProcessId(hwnd, nullptr) == curTid) {
                    RemoveWindowSubclass(hwnd, taskbar_subclass_proc, kTaskbarSubclassId);
                }
            }
        }
        m_hrgnEnvelope.clear_all();
        m_rgnDedup.restore_all();
        m_dockedRegionGuard.reset();
    } catch (...) {
    }
}

void RoundlyTapSite::restore_all_window_rgns() noexcept {
    try {
        m_hrgnEnvelope.clear_all();
        m_rgnDedup.restore_all();
        m_dockedRegionGuard.reset();
    } catch (...) {
    }
}

void RoundlyTapSite::cleanup_timer() noexcept {
    try {
        PTP_TIMER t = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_timerMutex);
            m_stopping.store(true, std::memory_order_release);
            m_refreshSchedule.clear();
            m_transitionPollBurst.stop();
            t = m_timer;
            m_timer = nullptr;
        }
        if (t) {
            SetThreadpoolTimer(t, nullptr, 0, 0);
            if (m_timerThreadId.load(std::memory_order_acquire) != GetCurrentThreadId()) {
                WaitForThreadpoolTimerCallbacks(t, TRUE);
            }
            CloseThreadpoolTimer(t);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::schedule_layout_refresh(DWORD delayMs) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_timerMutex);
        if (m_stopping.load(std::memory_order_acquire)) return;
        const ULONGLONG nowTick = GetTickCount64();
        if (m_timer && !m_refreshSchedule.request_refresh(nowTick, delayMs)) {
            // Preserve an earlier armed refresh so slow motion-plan deadlines
            // cannot postpone an urgent 8 ms NeutralCommon or 4 ms structural tick.
            return;
        }
        if (!m_timer) {
            m_refreshSchedule.request_refresh(nowTick, delayMs);
            m_timer = CreateThreadpoolTimer(debounce_timer_cb, this, nullptr);
        }
        if (m_timer) {
            ULARGE_INTEGER ul{};
            ul.QuadPart = static_cast<ULONGLONG>(-static_cast<LONGLONG>(delayMs) * 10000LL);
            FILETIME ft{ ul.LowPart, ul.HighPart };
            SetThreadpoolTimer(m_timer, &ft, 0, 0);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::schedule_settle_refresh(DWORD settleDelayMs) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_timerMutex);
        if (m_stopping.load(std::memory_order_acquire)) return;
        const ULONGLONG nowTick = GetTickCount64();
        const bool armNow = m_refreshSchedule.request_settle(nowTick, settleDelayMs);
        if (!m_timer) {
            m_timer = CreateThreadpoolTimer(debounce_timer_cb, this, nullptr);
        }
        if (m_timer && armNow) {
            ULARGE_INTEGER ul{};
            ul.QuadPart = static_cast<ULONGLONG>(-static_cast<LONGLONG>(settleDelayMs) * 10000LL);
            FILETIME ft{ ul.LowPart, ul.HighPart };
            SetThreadpoolTimer(m_timer, &ft, 0, 0);
        }
    } catch (...) {
    }
}

void CALLBACK RoundlyTapSite::debounce_timer_cb(PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_TIMER) noexcept {
    auto* self = static_cast<RoundlyTapSite*>(ctx);
    if (!self) return;
    self->m_timerThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    uint32_t pendingSettleMs = 0u;
    {
        std::lock_guard<std::mutex> lock(self->m_timerMutex);
        pendingSettleMs = self->m_refreshSchedule.on_timer_fired(GetTickCount64());
    }
    if (!self->m_stopping.load(std::memory_order_acquire)) {
        if (pendingSettleMs > 0u) {
            self->schedule_layout_refresh(pendingSettleMs);
        }
        self->dispatch_to_ui([self]() {
            self->apply_current_config_on_ui_thread();
        });
    }
    self->m_timerThreadId.store(0, std::memory_order_release);
}

winrt::com_ptr<IXamlDiagnostics> RoundlyTapSite::local_diag() noexcept {
    std::lock_guard<std::mutex> lock(m_comMutex);
    winrt::com_ptr<IXamlDiagnostics> local;
    local.copy_from(m_diag.get());
    return local;
}

bool RoundlyTapSite::rollback_synthetic_handle(uint64_t handle) noexcept {
    wux::DependencyObject object{ nullptr };
    {
        std::lock_guard<std::mutex> lock(m_syntheticMutex);
        auto it = m_syntheticObjects.find(handle);
        if (it == m_syntheticObjects.end()) return true;
        object = it->second;
    }
    if (!object) return false;
    const RollbackStats stats = m_rollback.rollback_element(handle);
    if (stats.failedOps != 0) return false;
    m_xamlBackend.unregister_element(handle);
    std::lock_guard<std::mutex> lock(m_syntheticMutex);
    m_syntheticObjects.erase(handle);
    return true;
}

void RoundlyTapSite::perform_ui_teardown_on_current_thread(
    bool drainSurfaceStates,
    bool releaseSingleton) noexcept {
    flush_transition_trace_log();
    revoke_all_xaml_root_subscriptions_ui();
    m_rootToMonitorKey.clear();
    m_lastHrgnKeyByHwnd.clear();
    // Detach/reset must drop every tree's surface reference before Released is
    // queued. Otherwise the sender can free a surface while a tree still uses it.
    cleanup_all_persistent_trees();
    release_all_motion_and_clear(true);
    const DWORD uiTid = m_uiThreadId.load(std::memory_order_acquire);
    const bool onExplorerUiThread = (uiTid != 0u && uiTid == GetCurrentThreadId());
    const DWORD drainWaitMs = tap_surface_drain_wait_ms_for_thread(
        drainSurfaceStates, daemon_process_available(), onExplorerUiThread);
    if (drainWaitMs != 0u) {
        begin_surface_state_drain();
        wait_surface_state_drain(drainWaitMs);
    }
    reset_anim_sync_state();
    remove_all_subclasses_and_restore_rgn();
    m_rollback.rollback_all();
    {
        std::lock_guard<std::mutex> lock(m_syntheticMutex);
        m_syntheticObjects.clear();
    }
    m_pipOriginByHandle.clear();
    m_loggedPipOverlapHandles.clear();
    m_loggedUnconfirmedRoots.clear();
    m_lastStateLogByMonitor.clear();
    m_fitSettleByMonitor.clear();
    m_lastFitcheckByMonitor.clear();
    m_staticSurfacePlanGate.reset();
    m_motionLogLimiter.reset();
    {
        std::lock_guard<std::mutex> alock(m_appearanceMutex);
        m_appearanceCache.clear_all();
        m_removedAppearanceWatermarkByMonitor.clear();
    }
    {
        std::lock_guard<std::mutex> olock(m_outboundMutex);
        m_pendingAppliedAppearances.clear();
        m_lastQueuedAppliedByMonitor.clear();
        m_retryAppliedsByMonitor.clear();
        m_retryLayoutsByMonitor.clear();
        m_pendingLayoutFrames.clear();
        m_lastSentLayoutsByMonitor.clear();
        m_surfaceStateQueue.clear();
        m_pendingMotionPlans.clear();
        m_retryMotionPlans.clear();
        m_motionRetryAfterTick = 0u;
        m_traceMetaByMonitor.clear();
        m_pointerMailbox.reset();
        m_pointerMonitors.clear();
    }
    m_xamlBackend.clear_elements();
    {
        std::lock_guard<std::mutex> lock(m_treeMutex);
        m_treeIndex.clear();
        m_rootToHwnd.clear();
        m_roleHandles.clear();
        m_handleRole.clear();
        m_liveObjects.clear();
        m_profileDepartedHandles.clear();
        ++m_treeGeneration;
    }
    close_external_surface_handle();
    if (releaseSingleton) {
        release_singleton_mutex();
    }
}

void CALLBACK RoundlyTapSite::daemon_exit_wait_cb(PVOID lpParameter, BOOLEAN /*timerOrWaitFired*/) noexcept {
    auto* self = static_cast<RoundlyTapSite*>(lpParameter);
    if (!self || self->m_stopping.load(std::memory_order_acquire) ||
        self->m_detachInProgress.load(std::memory_order_acquire)) {
        return;
    }
    const uint64_t expectedGen = self->m_daemonWatcherGen.load(std::memory_order_acquire);
    self->dispatch_to_ui([self, expectedGen]() {
        // Ignore stale exit callbacks if a new daemon already reattached via Hello.
        if (self->m_stopping.load(std::memory_order_acquire) ||
            self->m_detachInProgress.load(std::memory_order_acquire) ||
            self->m_daemonWatcherGen.load(std::memory_order_acquire) != expectedGen) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(self->m_configMutex);
            self->m_config.enabled = 0;
        }
        self->queue_tap_log("Daemon process terminated unexpectedly; reverting taskbar visual state");
        self->apply_reset_on_ui_thread();
    });
}

void RoundlyTapSite::clear_daemon_watcher() noexcept {
    HANDLE waitHandle = nullptr;
    HANDLE procHandle = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_daemonMutex);
        m_daemonWatcherGen.fetch_add(1u, std::memory_order_acq_rel);
        waitHandle = m_daemonWait;
        m_daemonWait = nullptr;
        procHandle = m_daemonHandle;
        m_daemonHandle = nullptr;
        m_daemonPid = 0;
    }
    if (waitHandle) {
        UnregisterWaitEx(waitHandle, INVALID_HANDLE_VALUE);
    }
    if (procHandle) {
        CloseHandle(procHandle);
    }
}

void RoundlyTapSite::start_daemon_watcher(DWORD daemonPid) noexcept {
    clear_daemon_watcher();
    if (daemonPid == 0) return;

    HANDLE hProc = OpenProcess(SYNCHRONIZE, FALSE, daemonPid);
    if (!hProc) {
        // Keep the new daemon authorized even if its process handle cannot be opened.
        std::lock_guard<std::mutex> lock(m_daemonMutex);
        m_daemonPid = daemonPid;
        return;
    }

    HANDLE hWait = nullptr;
    if (!RegisterWaitForSingleObject(
            &hWait,
            hProc,
            &RoundlyTapSite::daemon_exit_wait_cb,
            this,
            INFINITE,
            WT_EXECUTEONLYONCE)) {
        CloseHandle(hProc);
        std::lock_guard<std::mutex> lock(m_daemonMutex);
        m_daemonPid = daemonPid;
        return;
    }

    std::lock_guard<std::mutex> lock(m_daemonMutex);
    m_daemonPid = daemonPid;
    m_daemonHandle = hProc;
    m_daemonWait = hWait;
}

void RoundlyTapSite::shutdown_internal() noexcept {
    try {
        if (m_stoodDown.load(std::memory_order_acquire)) {
            m_shutdownDone.store(true, std::memory_order_release);
            return;
        }
        if (m_shutdownDone.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        clear_daemon_watcher();
        cleanup_timer();
        if (m_stopEvent) SetEvent(m_stopEvent);
        if (m_sendEvent) SetEvent(m_sendEvent);

        if (m_inboundServerThread.joinable()) {
            if (m_inboundServerThread.get_id() != std::this_thread::get_id()) {
                m_inboundServerThread.join();
            } else {
                m_inboundServerThread.detach();
            }
        }
        if (m_outboundThread.joinable()) {
            if (m_outboundThread.get_id() != std::this_thread::get_id()) {
                m_outboundThread.join();
            } else {
                m_outboundThread.detach();
            }
        }

        const DWORD uiTid = m_uiThreadId.load(std::memory_order_acquire);
        if (uiTid == 0 || uiTid == GetCurrentThreadId()) {
            perform_ui_teardown_on_current_thread();
        } else {
            auto doneEvt = std::shared_ptr<void>(
                CreateEventW(nullptr, TRUE, FALSE, nullptr),
                [](HANDLE h) noexcept { if (h) CloseHandle(h); });
            const bool queued = dispatch_to_ui([this, doneEvt]() {
                perform_ui_teardown_on_current_thread();
                if (doneEvt) SetEvent(doneEvt.get());
            }, true);
            if (queued && doneEvt) {
                WaitForSingleObject(doneEvt.get(), 500);
            }
        }

        {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            m_treeIndex.clear();
            m_rootToHwnd.clear();
            m_roleHandles.clear();
            m_handleRole.clear();
            m_liveObjects.clear();
        }
        {
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            m_pendingLayoutFrames.clear();
            m_lastSentLayoutsByMonitor.clear();
            m_retryLayoutsByMonitor.clear();
            m_retryAppliedsByMonitor.clear();
        }

        winrt::com_ptr<IVisualTreeService3> localVts;
        {
            std::lock_guard<std::mutex> lock(m_comMutex);
            localVts = std::move(m_vts);
            m_vts = nullptr;
            m_diag = nullptr;
            m_site = nullptr;
            m_coreDisp = nullptr;
            m_dq = nullptr;
        }
        if (localVts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
            localVts->UnadviseVisualTreeChange(this);
        }
        release_singleton_mutex();
    } catch (...) {
        release_singleton_mutex();
    }
}

wux::FrameworkElement RoundlyTapSite::get_first_element(TaskbarNodeRole role, uint64_t* outHandle) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_treeMutex);
        auto it = m_roleHandles.find(role);
        if (it == m_roleHandles.end() || it->second.empty()) return nullptr;
        for (uint64_t h : it->second) {
            auto oit = m_liveObjects.find(h);
            if (oit != m_liveObjects.end() && oit->second) {
                if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                    if (outHandle) *outHandle = h;
                    return fe;
                }
            }
        }
    } catch (...) {
    }
    return nullptr;
}

std::vector<std::pair<uint64_t, wux::FrameworkElement>> RoundlyTapSite::get_all_elements(TaskbarNodeRole role) noexcept {
    std::vector<std::pair<uint64_t, wux::FrameworkElement>> out;
    try {
        std::lock_guard<std::mutex> lock(m_treeMutex);
        auto it = m_roleHandles.find(role);
        if (it == m_roleHandles.end()) return out;
        for (uint64_t h : it->second) {
            auto oit = m_liveObjects.find(h);
            if (oit != m_liveObjects.end() && oit->second) {
                if (auto fe = oit->second.try_as<wux::FrameworkElement>()) {
                    out.emplace_back(h, fe);
                }
            }
        }
    } catch (...) {
    }
    return out;
}

void RoundlyTapSite::apply_reset_on_ui_thread() noexcept {
    try {
        flush_transition_trace_log();
        revoke_all_xaml_root_subscriptions_ui();
        m_rootToMonitorKey.clear();
        {
            std::lock_guard<std::mutex> tlock(m_timerMutex);
            m_transitionPollBurst.stop();
        }
        m_hrgnEnvelope.clear_all();
        m_lastHrgnKeyByHwnd.clear();
        // Same ordering as Detach: reset drops the tree's surface reference first,
        // then Released becomes eligible for the normal outbound sender.
        cleanup_all_persistent_trees();
        release_all_motion_and_clear(true);
        close_external_surface_handle();
        reset_anim_sync_state();
        m_rollback.rollback_all();
        for (const auto& [sh, obj] : m_syntheticObjects) {
            (void)obj;
            m_xamlBackend.unregister_element(sh);
        }
        m_syntheticObjects.clear();
        m_pipOriginByHandle.clear();
        m_loggedPipOverlapHandles.clear();
        m_loggedUnconfirmedRoots.clear();
        m_lastStateLogByMonitor.clear();
        m_fitSettleByMonitor.clear();
        {
            // T14: Reset stays inside the current daemon epoch session boundary.
            // Payloads are dropped, but serial watermarks are kept so replayed stale commands stay rejected
            // until a newer daemon epoch (or full TAP teardown) begins.
            std::lock_guard<std::mutex> alock(m_appearanceMutex);
            m_appearanceCache.clear_payloads_keep_watermarks();
            m_removedAppearanceWatermarkByMonitor.clear();
        }
        m_loggedVisualDump.store(false, std::memory_order_release);
        m_loggedT1Caps.store(false, std::memory_order_release);
        m_loggedObserveHold.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> olock(m_outboundMutex);
            m_pendingAppliedAppearances.clear();
            m_lastQueuedAppliedByMonitor.clear();
            m_retryAppliedsByMonitor.clear();
            m_pendingLayoutFrames.clear();
            m_lastSentLayoutsByMonitor.clear();
            m_retryLayoutsByMonitor.clear();
        }
        restore_all_window_rgns();
    } catch (...) {
    }
}

bool RoundlyTapSite::isPrimaryWindow(HWND hwnd) noexcept {
    if (!hwnd) return true;
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, 64);
    return wcscmp(cls, L"Shell_TrayWnd") == 0;
}

void RoundlyTapSite::apply_current_config_on_ui_thread() noexcept {
    try {
        if (m_stoodDown.load(std::memory_order_acquire) ||
            m_stopping.load(std::memory_order_acquire)) {
            return;
        }

        const uint32_t osBuild = SelectorEngine::query_current_os_build();
        if (osBuild != 0u && !SelectorEngine::is_build_supported(osBuild)) {
            apply_reset_on_ui_thread();
            return;
        }

        TapApplyPassContext pass{};
        {
            std::lock_guard<std::mutex> lock(m_configMutex);
            pass.cfg = m_config;
            pass.configRev = m_configRevision;
        }

        if (decide_tap_config_apply(pass.cfg.enabled, RoundlyRoleHealthPayload{}) ==
            TapConfigApplyAction::ResetDisabled) {
            apply_reset_on_ui_thread();
            return;
        }

        release_finished_motion_plans();

        {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            for (uint64_t h : m_profileDepartedHandles) {
                m_rollback.rollback_element(h);
            }
            m_profileDepartedHandles.clear();
        }

        RoundlyRoleHealthPayload health{};
        {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            health = SelectorEngine::compute_role_health(m_roleHandles, m_treeIndex.size(), m_selectorProfile);
        }
        if (decide_tap_config_apply(pass.cfg.enabled, health) == TapConfigApplyAction::HoldObservation ||
            health.stylingAllowed == 0u) {
            apply_reset_on_ui_thread();
            if (!m_loggedObserveHold.exchange(true, std::memory_order_acq_rel)) {
                queue_tap_log(std::string("RoleHealth gate holding style on profile ") +
                    ipc_fixed_string(health.profileId) + " (foundMask=" + std::to_string(health.foundRoleMask) +
                    ", criticalMask=" + std::to_string(health.criticalRoleMask) +
                    ", obs=" + std::to_string(health.observationOnly) + ")");
            }
            return;
        }
        m_loggedObserveHold.store(false, std::memory_order_release);
        // GA-13 P1-3: skip redundant EnumWindows subclass scans when taskbar windows are
        // already subclassed; newly discovered root HWNDs are subclassed directly below.
        {
            bool needScan = m_needSubclassScan.load(std::memory_order_acquire);
            if (!needScan) {
                std::lock_guard<std::mutex> slock(m_subclassMutex);
                needScan = m_subclassedHwnds.empty();
            }
            if (needScan) {
                install_taskbar_subclasses();
            }
        }

        auto diag = local_diag();
        if (m_needResyncLiveObjects.exchange(false, std::memory_order_acq_rel) && diag) {
            std::vector<uint64_t> missingHandles;
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                for (const auto& [h, r] : m_handleRole) {
                    (void)r;
                    if (m_liveObjects.find(h) == m_liveObjects.end()) {
                        missingHandles.push_back(h);
                    }
                }
            }
            if (!missingHandles.empty()) {
                std::vector<std::pair<uint64_t, wux::DependencyObject>> resolvedMissing;
                resolvedMissing.reserve(missingHandles.size());
                for (uint64_t mh : missingHandles) {
                    winrt::com_ptr<IInspectable> mInspAbi;
                    if (SUCCEEDED(diag->GetIInspectableFromHandle(mh, mInspAbi.put())) && mInspAbi) {
                        try {
                            wf::IInspectable mInsp{ nullptr };
                            winrt::attach_abi(mInsp, mInspAbi.detach());
                            if (auto mDep = mInsp.try_as<wux::DependencyObject>()) {
                                resolvedMissing.emplace_back(mh, std::move(mDep));
                            }
                        } catch (...) {
                        }
                    }
                }
                if (!resolvedMissing.empty()) {
                    std::lock_guard<std::mutex> lock(m_treeMutex);
                    for (auto& [mh, mDep] : resolvedMissing) {
                        if (m_handleRole.find(mh) != m_handleRole.end()) {
                            m_xamlBackend.register_element(mh, mDep);
                            m_liveObjects.insert_or_assign(mh, std::move(mDep));
                        }
                    }
                }
            }
        }

        // Snapshot tree grouping by XAML island root (isolates primary & all secondary monitors - fixes D2 & D3)
        std::unordered_map<uint64_t, HWND> rootHwndSnap;
        {
            std::lock_guard<std::mutex> lock(m_treeMutex);
            pass.rootRoles = SelectorEngine::group_roles_by_root(m_treeIndex, m_handleRole);
            rootHwndSnap = m_rootToHwnd;
            pass.liveSnap = m_liveObjects;
            pass.treeSnap = m_treeIndex;
            pass.treeGen = m_treeGeneration;
        }

        std::vector<uint64_t> taskbarRoots;
        for (const auto& [rootH, rolesMap] : pass.rootRoles) {
            if (rolesMap.find(TaskbarNodeRole::TaskbarFrame) != rolesMap.end()) {
                taskbarRoots.push_back(rootH);
            }
        }

        // Resolve confirmed root -> HWND bindings from IDesktopWindowXamlSourceNative only (PID + class checked)
        std::unordered_map<uint64_t, HWND> confirmedHwndByRoot;
        std::unordered_map<HWND, uint32_t> confirmedHwndRefCount;
        for (uint64_t rootH : taskbarRoots) {
            HWND hFound = nullptr;
            if (auto it = rootHwndSnap.find(rootH); it != rootHwndSnap.end()) {
                hFound = it->second;
            }
            if (!is_valid_taskbar_hwnd_for_current_process(hFound)) {
                hFound = nullptr;
                winrt::com_ptr<IInspectable> rootInsp;
                if (diag && SUCCEEDED(diag->GetIInspectableFromHandle(rootH, rootInsp.put())) && rootInsp) {
                    if (auto xamlSourceNative = rootInsp.try_as<IDesktopWindowXamlSourceNative>()) {
                        HWND islandHwnd = nullptr;
                        if (SUCCEEDED(xamlSourceNative->get_WindowHandle(&islandHwnd)) && islandHwnd) {
                            HWND topTaskbar = GetAncestor(islandHwnd, GA_ROOT);
                            if (is_valid_taskbar_hwnd_for_current_process(topTaskbar)) {
                                hFound = topTaskbar;
                                std::lock_guard<std::mutex> lock(m_treeMutex);
                                m_rootToHwnd[rootH] = topTaskbar;
                            }
                        }
                    }
                }
            }
            if (is_valid_taskbar_hwnd_for_current_process(hFound)) {
                confirmedHwndByRoot[rootH] = hFound;
                ++confirmedHwndRefCount[hFound];
            }
        }

        std::sort(taskbarRoots.begin(), taskbarRoots.end(), [&](uint64_t a, uint64_t b) {
            HWND ha = nullptr, hb = nullptr;
            if (auto it = confirmedHwndByRoot.find(a); it != confirmedHwndByRoot.end()) ha = it->second;
            if (auto it = confirmedHwndByRoot.find(b); it != confirmedHwndByRoot.end()) hb = it->second;
            wchar_t ca[64]{}, cb[64]{};
            if (ha) GetClassNameW(ha, ca, 64);
            if (hb) GetClassNameW(hb, cb, 64);
            const bool pa = (wcscmp(ca, L"Shell_TrayWnd") == 0);
            const bool pb = (wcscmp(cb, L"Shell_TrayWnd") == 0);
            if (pa != pb) return pa > pb;
            return a < b;
        });


        pass.sizeMode = static_cast<TaskbarSizeMode>(pass.cfg.baseLayout.sizeMode);
        pass.mode = static_cast<LayoutMode>(pass.cfg.baseLayout.mode);
        pass.autoHideActive = detect_auto_hide_active();
        pass.batterySaverActive = query_battery_saver_active();
        pass.animEnabled = should_enable_implicit_animations(
            query_system_animations_enabled(),
            pass.batterySaverActive);

        if (m_needRefreshWallpaperBrush.exchange(false, std::memory_order_acq_rel)) {
            for (auto& [treeH, treeSlot] : m_persistentTrees) {
                (void)treeH;
                treeSlot.tree.refresh_wallpaper_brush_on_resume();
            }
        }

        pass.comIdToRealHandle.reserve(pass.liveSnap.size());
        for (const auto& [lh, lObj] : pass.liveSnap) {
            if (!lObj) continue;
            if (const void* cid = com_identity(lObj)) {
                pass.comIdToRealHandle.emplace(cid, lh);
            }
        }

        bool anyConfirmedRoot = false;
        std::unordered_set<uint32_t> claimedMonitorKeys;
        std::unordered_set<uint64_t> activeRootsThisPass;

        for (uint64_t rootH : taskbarRoots) {
            const auto& rolesMap = pass.rootRoles[rootH];
            uint64_t frameHandle = 0;
            auto taskbarFrame = pass.first_role_element(rolesMap, TaskbarNodeRole::TaskbarFrame, &frameHandle);
            if (!taskbarFrame) continue;

            HWND tbHwnd = nullptr;
            if (auto hit = confirmedHwndByRoot.find(rootH); hit != confirmedHwndByRoot.end()) {
                tbHwnd = hit->second;
            }
            const bool hasConfirmedHwndBinding =
                is_valid_taskbar_hwnd_for_current_process(tbHwnd) &&
                (confirmedHwndRefCount[tbHwnd] == 1u);
            if (!hasConfirmedHwndBinding) {
                revoke_xaml_root_subscription_ui(rootH);
                m_animGeometry.invalidate_root(rootH);
                for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::BackgroundControl)) {
                    (void)fe;
                    cleanup_persistent_tree_for_handle(h);
                    m_rollback.rollback_element(h);
                }
                for (TaskbarNodeRole role : { TaskbarNodeRole::BackgroundFill, TaskbarNodeRole::BackgroundStroke, TaskbarNodeRole::ScreenEdgeStroke }) {
                    for (const auto& [h, fe] : pass.get_role_elements(rolesMap, role)) {
                        (void)fe;
                        if (m_rollback.has_property(h, kPropOpacity)) {
                            m_rollback.rollback_element(h);
                        }
                    }
                }
                if (tbHwnd) {
                    m_hrgnEnvelope.clear(tbHwnd);
                    m_rgnDedup.restore_hwnd(tbHwnd);
                }
                if (m_loggedUnconfirmedRoots.insert(rootH).second) {
                    queue_tap_log("Skipping unconfirmed/ambiguous root->HWND binding for root=" + std::to_string(rootH));
                }
                continue;
            }
            m_loggedUnconfirmedRoots.erase(rootH);
            ensure_taskbar_subclassed(tbHwnd);
            const bool isSecondaryRoot = !isPrimaryWindow(tbHwnd);
            RoundlyRoleHealthPayload rootHealth{};
            {
                std::lock_guard<std::mutex> lock(m_treeMutex);
                rootHealth = SelectorEngine::compute_role_health(
                    rolesMap, pass.treeSnap.size(), m_selectorProfile, isSecondaryRoot);
            }
            if (rootHealth.stylingAllowed == 0u) {
                revoke_xaml_root_subscription_ui(rootH);
                m_animGeometry.invalidate_root(rootH);
                for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::BackgroundControl)) {
                    (void)fe;
                    cleanup_persistent_tree_for_handle(h);
                    m_rollback.rollback_element(h);
                }
                for (TaskbarNodeRole role : { TaskbarNodeRole::BackgroundFill, TaskbarNodeRole::BackgroundStroke, TaskbarNodeRole::ScreenEdgeStroke }) {
                    for (const auto& [h, fe] : pass.get_role_elements(rolesMap, role)) {
                        (void)fe;
                        if (m_rollback.has_property(h, kPropOpacity)) {
                            m_rollback.rollback_element(h);
                        }
                    }
                }
                if (tbHwnd) {
                    m_hrgnEnvelope.clear(tbHwnd);
                    m_rgnDedup.restore_hwnd(tbHwnd);
                }
                continue;
            }

            // GA-09 MM-03: verify monitorKey using MONITOR_DEFAULTTONULL + rect intersection,
            // reject offscreen/dying roots (monitorKey == 0), and prevent duplicate monitorKey
            // collision (taskbarRoots is sorted with Shell_TrayWnd first so primary always wins).
            uint32_t preMonKey = 0u;
            {
                HMONITOR hMon = MonitorFromWindow(tbHwnd, MONITOR_DEFAULTTONULL);
                MONITORINFOEXW mi{};
                mi.cbSize = sizeof(mi);
                RECT wr{};
                if (hMon && GetMonitorInfoW(hMon, &mi) && GetWindowRect(tbHwnd, &wr) &&
                    tap_window_rect_intersects_monitor(wr, mi.rcMonitor)) {
                    preMonKey = compute_monitor_rect_key(mi.rcMonitor);
                }
            }
            if (preMonKey == 0u || !claimedMonitorKeys.insert(preMonKey).second) {
                revoke_xaml_root_subscription_ui(rootH);
                m_animGeometry.invalidate_root(rootH);
                for (const auto& [h, fe] : pass.get_role_elements(rolesMap, TaskbarNodeRole::BackgroundControl)) {
                    (void)fe;
                    cleanup_persistent_tree_for_handle(h);
                    m_rollback.rollback_element(h);
                }
                if (tbHwnd) {
                    m_hrgnEnvelope.clear(tbHwnd);
                    m_rgnDedup.restore_hwnd(tbHwnd);
                    m_lastHrgnKeyByHwnd.erase(tbHwnd);
                }
                if (m_loggedUnconfirmedRoots.insert(rootH).second) {
                    queue_tap_log("Skipping offscreen or duplicate monitorKey=" +
                        std::to_string(preMonKey) + " for root=" + std::to_string(rootH));
                }
                continue;
            }

            anyConfirmedRoot = true;
            activeRootsThisPass.insert(rootH);
            m_rootToMonitorKey[rootH] = preMonKey;

            TapRootApplyContext ctx{};
            ctx.pass = &pass;
            ctx.rootH = rootH;
            ctx.rolesMap = &rolesMap;
            ctx.frameHandle = frameHandle;
            ctx.taskbarFrame = taskbarFrame;
            ctx.tbHwnd = tbHwnd;
            ctx.hasConfirmedHwndBinding = hasConfirmedHwndBinding;

            apply_root_size_and_suppress_ui(ctx);
            if (ctx.monitorKey == 0u) {
                continue;
            }
            if (ctx.dpiScaleMismatch) {
                schedule_layout_refresh(kTapDpiRescaleRetryMs);
                continue;
            }
            measure_root_elements_ui(ctx);
            solve_root_layout_and_anim_sync_ui(ctx);
            apply_root_hrgn_ui(ctx);
            apply_root_surface_backdrop_ui(ctx);
            apply_root_chrome_fit_ui(ctx);
            run_root_fitcheck_ui(ctx);
            queue_root_layout_frame_ui(ctx);
        }

        // Clean up any departed root / removed monitor state left from previous passes.
        for (auto it = m_rootToMonitorKey.begin(); it != m_rootToMonitorKey.end();) {
            if (activeRootsThisPass.find(it->first) == activeRootsThisPass.end()) {
                const uint64_t departedRoot = it->first;
                const uint32_t departedMon = it->second;
                revoke_xaml_root_subscription_ui(departedRoot);
                it = m_rootToMonitorKey.erase(it);
                if (departedMon != 0u && claimedMonitorKeys.find(departedMon) == claimedMonitorKeys.end()) {
                    cleanup_removed_monitor_state_ui(departedMon);
                }
            } else {
                ++it;
            }
        }

        if (!m_syntheticObjects.empty()) {
            std::vector<uint64_t> staleSynth;
            {
                std::lock_guard<std::mutex> lock(m_syntheticMutex);
                for (const auto& [sh, obj] : m_syntheticObjects) {
                    (void)obj;
                    if (pass.seenSyntheticThisPass.find(sh) == pass.seenSyntheticThisPass.end()) {
                        staleSynth.push_back(sh);
                    }
                }
            }
            for (uint64_t sh : staleSynth) {
                if (!rollback_synthetic_handle(sh)) continue;
                m_pipOriginByHandle.erase(sh);
                m_loggedPipOverlapHandles.erase(sh);
            }
        }

        // 7. SystemTray.NotificationAreaOverflow flyout styling
        apply_overflow_styling(pass.cfg, pass.animEnabled);

        // Bounded 8 ms transition poll burst (P0-C2): keep polling during fast
        // AppButton/ItemsRepeater enter/exit animations up to hard caps (<= 260 ms / 32 ticks),
        // then stop cleanly to 0.000% idle CPU.
        uint32_t burstDelayMs = 0u;
        {
            std::lock_guard<std::mutex> tlock(m_timerMutex);
            if (!anyConfirmedRoot || pass.mode == LayoutMode::Docked) {
                m_transitionPollBurst.stop();
            } else {
                burstDelayMs = m_transitionPollBurst.consume_tick(static_cast<uint64_t>(GetTickCount64()));
            }
        }
        if (burstDelayMs > 0u) {
            schedule_layout_refresh(burstDelayMs);
        }
    } catch (...) {
    }
}

} // namespace roundly::tap::detail

// tap_tests.cpp includes tap_site.cpp with `#define private public` to exercise the real
// site implementation in-process. Pull the split translation units into that TU only.
#ifdef private
using namespace roundly::tap::detail;
#include "tap_site_layout_measure.cpp"
#include "tap_site_surface_sync.cpp"
#include "tap_site_motion_plan.cpp"
#include "tap_site_chrome_fit.cpp"
#include "tap_site_ipc.cpp"
#endif

namespace {
class RoundlyTapClassFactory final : public IClassFactory {
public:
    RoundlyTapClassFactory() { roundly::tap::detail::g_dllRefCount.fetch_add(1, std::memory_order_relaxed); }
    ~RoundlyTapClassFactory() { roundly::tap::detail::g_dllRefCount.fetch_sub(1, std::memory_order_relaxed); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (count == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) noexcept override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        try {
            auto* obj = new roundly::tap::detail::RoundlyTapSite();
            HRESULT hr = obj->QueryInterface(riid, ppv);
            obj->Release();
            return hr;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) noexcept override {
        if (fLock) roundly::tap::detail::g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        else roundly::tap::detail::g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    std::atomic<long> m_refCount{ 1 };
};
} // namespace

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid != roundly::tap::CLSID_RoundlyTap) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    try {
        auto* factory = new RoundlyTapClassFactory();
        HRESULT hr = factory->QueryInterface(riid, ppv);
        factory->Release();
        return hr;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}

STDAPI DllCanUnloadNow() {
    return (roundly::tap::detail::g_dllRefCount.load(std::memory_order_acquire) == 0) ? S_OK : S_FALSE;
}
