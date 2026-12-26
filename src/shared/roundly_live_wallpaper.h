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

inline bool is_known_live_wallpaper_proc_name(const std::wstring& lowerExe) {
    if (lowerExe.empty()) return false;
    if (lowerExe.find(L"roundly") != std::wstring::npos ||
        lowerExe == L"explorer.exe" ||
        lowerExe == L"dwm.exe") {
        return false;
    }
    static constexpr std::array<const wchar_t*, 10> kExactExes = {
        L"wallpaper32.exe",
        L"wallpaper64.exe",
        L"webwallpaper32.exe",
        L"lively.exe",
        L"livelywpf.exe",
        L"sucrose.livewallpapers.exe",
        L"rainwallpaper.exe",
        L"deskscapes.exe",
        L"mlwapp.exe",
        L"mpv.exe"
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

inline bool covers_significant_rect_area(HWND hwnd, const RECT& refRect) {
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    const LONG rw = rc.right - rc.left;
    const LONG rh = rc.bottom - rc.top;
    if (rw < 320 || rh < 200) return false;

    RECT inter{};
    if (!IntersectRect(&inter, &rc, &refRect)) return false;
    const double interArea = static_cast<double>(std::max<LONG>(0, inter.right - inter.left)) *
                             static_cast<double>(std::max<LONG>(0, inter.bottom - inter.top));
    const double monArea = static_cast<double>(std::max<LONG>(1, refRect.right - refRect.left)) *
                           static_cast<double>(std::max<LONG>(1, refRect.bottom - refRect.top));
    return interArea >= 0.50 * monArea;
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

    return covers_significant_rect_area(hwnd, mi.rcMonitor);
}

inline bool is_live_wallpaper_child_window(
    HWND hwnd,
    std::wstring& outTag,
    const RECT* targetRect = nullptr) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || is_window_cloaked(hwnd)) {
        return false;
    }

    const std::wstring cls = query_window_class_w(hwnd);
    const std::wstring clsLower = to_lower_ascii_w(cls);
    if (is_shell_desktop_builtin_class(clsLower)) {
        return false;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const std::wstring proc = query_process_basename_w(pid);
    if (proc == L"explorer.exe" || proc == L"dwm.exe" || proc.find(L"roundly") != std::wstring::npos) {
        return false;
    }

    const bool matchesTarget = (!targetRect) || covers_significant_monitor_area(hwnd, targetRect);
    if (!matchesTarget) {
        return false;
    }

    if (clsLower.find(L"wpevideowallpaper") != std::wstring::npos ||
        clsLower.find(L"wallpaperengine") != std::wstring::npos ||
        clsLower.find(L"lively") != std::wstring::npos ||
        clsLower.find(L"videowallpaper") != std::wstring::npos ||
        clsLower.find(L"rainwallpaper") != std::wstring::npos) {
        outTag = cls;
        return true;
    }

    const std::wstring titleLower = to_lower_ascii_w(query_window_title_w(hwnd));
    if (titleLower.find(L"lively") != std::wstring::npos ||
        titleLower.find(L"wallpaper engine") != std::wstring::npos ||
        titleLower.find(L"wpengine") != std::wstring::npos) {
        outTag = cls.empty() ? L"LiveTitle" : cls;
        return true;
    }

    if (is_known_live_wallpaper_proc_name(proc)) {
        outTag = proc;
        return true;
    }

    // Universal rule: any visible, non-cloaked third-party window hosted inside
    // Progman/WorkerW that covers >= 50% of the monitor is a live wallpaper surface
    // (covers RastraDisplayHost, Wallpaper Engine, Lively, custom DComp/WebView engines).
    if (IsWindowVisible(hwnd) &&
        !is_window_cloaked(hwnd) &&
        covers_significant_monitor_area(hwnd, targetRect)) {
        outTag = cls.empty() ? (proc.empty() ? L"LiveChild" : proc) : cls;
        return true;
    }
    return false;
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
    if (proc == L"explorer.exe" || proc == L"dwm.exe" || proc.find(L"roundly") != std::wstring::npos) {
        return TRUE;
    }

    const RECT* targetRect = ctx->hasTargetRect ? &ctx->targetRect : nullptr;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    const std::wstring clsLower = to_lower_ascii_w(cls);
    const bool knownClass =
        clsLower.find(L"wpevideowallpaper") != std::wstring::npos ||
        clsLower.find(L"wallpaperengine") != std::wstring::npos ||
        clsLower.find(L"lively") != std::wstring::npos ||
        clsLower.find(L"videowallpaper") != std::wstring::npos;
    const bool knownProc = is_known_live_wallpaper_proc_name(proc);

    if ((knownClass || knownProc) &&
        ((style & WS_CAPTION) == 0 || knownClass) &&
        covers_significant_monitor_area(hwnd, targetRect)) {
        ctx->found = true;
        ctx->matchedHwnd = hwnd;
        ctx->tag = knownClass ? cls : (L"Raised:" + proc);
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
