#pragma once

#include <Windows.h>
#include <Psapi.h>
#include <TlHelp32.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <string>

#pragma comment(lib, "dwmapi.lib")

namespace roundly {

namespace detail {

inline std::wstring to_lower_ascii_w(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

inline std::wstring query_process_basename_w(DWORD pid) {
    if (pid == 0) return {};
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};

    wchar_t path[MAX_PATH]{};
    DWORD len = static_cast<DWORD>(std::size(path));
    std::wstring name;
    if (QueryFullProcessImageNameW(hProc, 0, path, &len) && len > 0) {
        std::wstring full(path, len);
        const size_t pos = full.find_last_of(L"\\/");
        name = (pos == std::wstring::npos) ? full : full.substr(pos + 1);
    }
    CloseHandle(hProc);
    return to_lower_ascii_w(std::move(name));
}

inline std::wstring query_window_class_w(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return {};
    wchar_t cls[256]{};
    const int n = GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    return (n > 0) ? std::wstring(cls, static_cast<size_t>(n)) : std::wstring();
}

inline std::wstring query_window_title_w(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return {};
    wchar_t title[256]{};
    const int n = GetWindowTextW(hwnd, title, static_cast<int>(std::size(title)));
    return (n > 0) ? std::wstring(title, static_cast<size_t>(n)) : std::wstring();
}

inline bool is_denied_desktop_overlay_process(const std::wstring& exeName) {
    if (exeName.empty()) return false;
    const std::wstring lowerExe = to_lower_ascii_w(exeName);
    if (lowerExe.find(L"roundly") != std::wstring::npos ||
        lowerExe.find(L"rainmeter") != std::wstring::npos ||
        lowerExe.find(L"fences") != std::wstring::npos) {
        return true;
    }
    static constexpr std::array<const wchar_t*, 17> kDeniedExes = {
        L"explorer.exe",
        L"dwm.exe",
        L"mpv.exe",
        L"rainmeter.exe",
        L"fences.exe",
        L"fencesmenu64.exe",
        L"sdtray.exe",
        L"desktopok.exe",
        L"translucenttb.exe",
        L"windhawk.exe",
        L"startallback.exe",
        L"explorerpatcher.exe",
        L"powertoys.exe",
        L"widgets.exe",
        L"widgetservice.exe",
        L"overwolf.exe",
        L"rtss.exe"
    };
    for (const wchar_t* denied : kDeniedExes) {
        if (lowerExe == denied) return true;
    }
    return false;
}

inline bool is_known_live_wallpaper_proc_name(const std::wstring& lowerExe) {
    if (lowerExe.empty() || is_denied_desktop_overlay_process(lowerExe)) {
        return false;
    }
    static constexpr std::array<const wchar_t*, 9> kExactExes = {
        L"wallpaper32.exe",
        L"wallpaper64.exe",
        L"webwallpaper32.exe",
        L"lively.exe",
        L"livelywpf.exe",
        L"sucrose.livewallpapers.exe",
        L"rainwallpaper.exe",
        L"deskscapes.exe",
        L"mlwapp.exe"
    };
    for (const wchar_t* ex : kExactExes) {
        if (lowerExe == ex) return true;
    }
    return lowerExe.find(L"webwallpaper") != std::wstring::npos ||
           lowerExe.find(L"lively") != std::wstring::npos;
}

inline bool is_window_cloaked(HWND hwnd) {
    DWORD cloaked = 0;
    const HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
}

inline bool is_shell_desktop_builtin_class(const std::wstring& clsLower) {
    if (clsLower.empty()) return false;
    return clsLower == L"shelldll_defview" ||
           clsLower == L"syslistview32" ||
           clsLower == L"sysheader32" ||
           clsLower == L"workerw" ||
           clsLower == L"progman" ||
           clsLower == L"folderview" ||
           clsLower == L"directuihwnd" ||
           clsLower == L"tooltips_class32";
}

inline bool is_denied_desktop_overlay_class(const std::wstring& className) {
    if (className.empty()) return false;
    const std::wstring clsLower = to_lower_ascii_w(className);
    if (is_shell_desktop_builtin_class(clsLower)) {
        return true;
    }
    return clsLower.find(L"rainmeter") != std::wstring::npos ||
           clsLower.find(L"fences") != std::wstring::npos ||
           clsLower == L"mpv" ||
           clsLower.find(L"translucenttb") != std::wstring::npos ||
           clsLower.find(L"desktopok") != std::wstring::npos;
}

inline bool is_denied_desktop_overlay_window(
    const std::wstring& procExe,
    const std::wstring& windowClass,
    const std::wstring& windowTitle = {}) {
    if (is_denied_desktop_overlay_process(procExe) ||
        is_denied_desktop_overlay_class(windowClass)) {
        return true;
    }
    if (!windowTitle.empty()) {
        const std::wstring titleLower = to_lower_ascii_w(windowTitle);
        if (titleLower == L"fences" ||
            titleLower.find(L"stardock fences") != std::wstring::npos ||
            titleLower.find(L"rainmeter") != std::wstring::npos) {
            return true;
        }
    }
    return false;
}

inline bool rect_covers_significant_area(const RECT& candidateRect, const RECT& refRect) noexcept {
    const LONG rw = candidateRect.right - candidateRect.left;
    const LONG rh = candidateRect.bottom - candidateRect.top;
    if (rw < 320 || rh < 200) return false;
    if (refRect.right <= refRect.left || refRect.bottom <= refRect.top) return false;

    RECT inter{};
    if (!IntersectRect(&inter, &candidateRect, &refRect)) return false;
    const double interArea = static_cast<double>(std::max<LONG>(0, inter.right - inter.left)) *
                             static_cast<double>(std::max<LONG>(0, inter.bottom - inter.top));
    const double monArea = static_cast<double>(std::max<LONG>(1, refRect.right - refRect.left)) *
                           static_cast<double>(std::max<LONG>(1, refRect.bottom - refRect.top));
    return interArea >= 0.50 * monArea;
}

inline bool covers_significant_rect_area(HWND hwnd, const RECT& refRect) {
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    return rect_covers_significant_area(rc, refRect);
}

inline bool covers_significant_monitor_area(HWND hwnd, const RECT* targetRect = nullptr) {
    if (targetRect && targetRect->right > targetRect->left && targetRect->bottom > targetRect->top) {
        return covers_significant_rect_area(hwnd, *targetRect);
    }
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    const LONG rw = rc.right - rc.left;
    const LONG rh = rc.bottom - rc.top;
    if (rw < 320 || rh < 200) return false;

    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    if (!hMon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return false;

    return rect_covers_significant_area(rc, mi.rcMonitor);
}

inline bool classify_live_wallpaper_candidate_impl(
    const std::wstring& procExe,
    const std::wstring& windowClass,
    const std::wstring& windowTitle,
    bool isDesktopChild,
    bool coversMonitor,
    bool hasCaption,
    std::wstring* outTag) {
    if (!coversMonitor) {
        return false;
    }

    const std::wstring procLower = to_lower_ascii_w(procExe);
    const std::wstring clsLower = to_lower_ascii_w(windowClass);
    if (is_denied_desktop_overlay_window(procLower, windowClass, windowTitle)) {
        return false;
    }

    const bool knownClass =
        clsLower.find(L"wpevideowallpaper") != std::wstring::npos ||
        clsLower.find(L"wallpaperengine") != std::wstring::npos ||
        clsLower.find(L"lively") != std::wstring::npos ||
        clsLower.find(L"videowallpaper") != std::wstring::npos ||
        clsLower.find(L"rainwallpaper") != std::wstring::npos;
    if (knownClass) {
        if (outTag) *outTag = windowClass;
        return true;
    }

    const bool knownProc = is_known_live_wallpaper_proc_name(procLower);
    if (isDesktopChild) {
        const std::wstring titleLower = to_lower_ascii_w(windowTitle);
        if (titleLower.find(L"lively") != std::wstring::npos ||
            titleLower.find(L"wallpaper engine") != std::wstring::npos ||
            titleLower.find(L"wpengine") != std::wstring::npos) {
            if (outTag) *outTag = windowClass.empty() ? L"LiveTitle" : windowClass;
            return true;
        }
        if (knownProc) {
            if (outTag) *outTag = procLower;
            return true;
        }
        // Universal rule: any visible, non-cloaked, non-denied third-party window hosted inside
        // Progman/WorkerW that covers >= 50% of the monitor is a live wallpaper surface
        // (covers RastraDisplayHost, Wallpaper Engine, Lively, custom DComp/WebView engines).
        if (outTag) *outTag = windowClass.empty() ? (procLower.empty() ? L"LiveChild" : procLower) : windowClass;
        return true;
    }

    if (knownProc && !hasCaption) {
        if (outTag) *outTag = L"Raised:" + procLower;
        return true;
    }
    return false;
}

inline bool is_live_wallpaper_child_window(
    HWND hwnd,
    std::wstring& outTag,
    const RECT* targetRect = nullptr) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || is_window_cloaked(hwnd)) {
        return false;
    }

    const std::wstring cls = query_window_class_w(hwnd);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const std::wstring proc = query_process_basename_w(pid);
    const std::wstring title = query_window_title_w(hwnd);

    const bool coversMonitor = covers_significant_monitor_area(hwnd, targetRect);
    return classify_live_wallpaper_candidate_impl(
        proc,
        cls,
        title,
        /*isDesktopChild=*/true,
        coversMonitor,
        /*hasCaption=*/false,
        &outTag);
}

inline bool is_desktop_wallpaper_registry_empty() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Control Panel\\Desktop",
            0,
            KEY_QUERY_VALUE,
            &hKey) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[512]{};
    DWORD bytes = sizeof(buf);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(
        hKey,
        L"WallPaper",
        nullptr,
        &type,
        reinterpret_cast<LPBYTE>(buf),
        &bytes);
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return false;
    }
    return buf[0] == L'\0';
}

inline bool has_live_wallpaper_process_running(std::wstring& outProc) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            const std::wstring exeLower = to_lower_ascii_w(pe.szExeFile);
            if (is_known_live_wallpaper_proc_name(exeLower)) {
                outProc = exeLower;
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

struct LiveWallpaperEnumCtx {
    bool found = false;
    HWND matchedHwnd = nullptr;
    std::wstring tag;
    HWND shellTrayWnd = nullptr;
    bool hasTargetRect = false;
    RECT targetRect{};
};

inline BOOL CALLBACK enum_children_live_wp_proc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<LiveWallpaperEnumCtx*>(lp);
    if (!ctx) return FALSE;
    const RECT* targetRect = ctx->hasTargetRect ? &ctx->targetRect : nullptr;
    if (is_live_wallpaper_child_window(hwnd, ctx->tag, targetRect)) {
        ctx->found = true;
        ctx->matchedHwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

inline BOOL CALLBACK enum_top_live_wp_proc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<LiveWallpaperEnumCtx*>(lp);
    if (!ctx) return FALSE;

    const std::wstring cls = query_window_class_w(hwnd);
    if (cls == L"WorkerW" || cls == L"Progman") {
        EnumChildWindows(hwnd, enum_children_live_wp_proc, lp);
        if (ctx->found) return FALSE;
        return TRUE;
    }

    // Layer 2: Win11 24H2/26H2 RaisedDesktop top-level surfaces (non-Explorer) covering >= 50% monitor
    if (!IsWindowVisible(hwnd) || is_window_cloaked(hwnd)) {
        return TRUE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const std::wstring proc = query_process_basename_w(pid);
    const std::wstring title = query_window_title_w(hwnd);

    const RECT* targetRect = ctx->hasTargetRect ? &ctx->targetRect : nullptr;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const bool hasCaption = (style & WS_CAPTION) != 0;
    const bool coversMonitor = covers_significant_monitor_area(hwnd, targetRect);
    if (classify_live_wallpaper_candidate_impl(
            proc,
            cls,
            title,
            /*isDesktopChild=*/false,
            coversMonitor,
            hasCaption,
            &ctx->tag)) {
        ctx->found = true;
        ctx->matchedHwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

inline bool find_live_wallpaper_impl(
    const RECT* targetRect,
    bool allowProcessFallback,
    bool emptyStaticWallpaperHint,
    HWND* outHwnd,
    std::wstring* outTag) noexcept {
    try {
        LiveWallpaperEnumCtx ctx{};
        ctx.shellTrayWnd = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (targetRect && targetRect->right > targetRect->left && targetRect->bottom > targetRect->top) {
            ctx.hasTargetRect = true;
            ctx.targetRect = *targetRect;
        }

        // Layer 1: Classic Progman & top-level WorkerW child windows
        if (HWND progman = FindWindowW(L"Progman", nullptr)) {
            EnumChildWindows(progman, enum_children_live_wp_proc, reinterpret_cast<LPARAM>(&ctx));
        }

        // Layer 1 + Layer 2: Top-level WorkerW children and 24H2+ RaisedDesktop surfaces
        if (!ctx.found) {
            EnumWindows(enum_top_live_wp_proc, reinterpret_cast<LPARAM>(&ctx));
        }

        // Layer 3: Empty static desktop wallpaper + known live wallpaper engine process
        if (!ctx.found && allowProcessFallback &&
            (emptyStaticWallpaperHint || is_desktop_wallpaper_registry_empty())) {
            if (has_live_wallpaper_process_running(ctx.tag)) {
                ctx.found = true;
            }
        }

        if (ctx.found) {
            if (outHwnd) *outHwnd = ctx.matchedHwnd;
            if (outTag) *outTag = ctx.tag;
        }
        return ctx.found;
    } catch (...) {
        return false;
    }
}

} // namespace detail

inline bool is_denied_live_wallpaper_overlay(
    const std::wstring& procExe,
    const std::wstring& windowClass,
    const std::wstring& windowTitle = {}) {
    return detail::is_denied_desktop_overlay_window(procExe, windowClass, windowTitle);
}

inline bool live_wallpaper_rect_covers_monitor(
    const RECT& candidateRect,
    const RECT& monitorRect) noexcept {
    return detail::rect_covers_significant_area(candidateRect, monitorRect);
}

inline bool classify_live_wallpaper_candidate(
    const std::wstring& procExe,
    const std::wstring& windowClass,
    const std::wstring& windowTitle,
    bool isDesktopChild,
    const RECT& candidateRect,
    const RECT& monitorRect,
    bool hasCaption = false,
    std::wstring* outTag = nullptr) {
    const bool covers = detail::rect_covers_significant_area(candidateRect, monitorRect);
    return detail::classify_live_wallpaper_candidate_impl(
        procExe,
        windowClass,
        windowTitle,
        isDesktopChild,
        covers,
        hasCaption,
        outTag);
}

inline bool detect_live_wallpaper_host(
    bool emptyStaticWallpaperHint = false,
    std::wstring* outTag = nullptr) noexcept {
    return detail::find_live_wallpaper_impl(
        nullptr,
        /*allowProcessFallback=*/true,
        emptyStaticWallpaperHint,
        nullptr,
        outTag);
}

inline HWND find_live_wallpaper_hwnd_for_rect(
    const RECT& monitorRect,
    std::wstring* outTag = nullptr) noexcept {
    HWND matched = nullptr;
    if (detail::find_live_wallpaper_impl(
            &monitorRect,
            /*allowProcessFallback=*/false,
            /*emptyStaticWallpaperHint=*/false,
            &matched,
            outTag)) {
        return matched;
    }
    return nullptr;
}

inline HWND find_live_wallpaper_hwnd(
    HMONITOR hMon,
    std::wstring* outTag = nullptr) noexcept {
    if (hMon) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            return find_live_wallpaper_hwnd_for_rect(mi.rcMonitor, outTag);
        }
    }
    HWND matched = nullptr;
    if (detail::find_live_wallpaper_impl(
            nullptr,
            /*allowProcessFallback=*/false,
            /*emptyStaticWallpaperHint=*/false,
            &matched,
            outTag)) {
        return matched;
    }
    return nullptr;
}

} // namespace roundly
