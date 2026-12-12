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

inline bool is_live_wallpaper_child_window(HWND hwnd, std::wstring& outTag) {
    if (!hwnd || !IsWindow(hwnd)) return false;

    const std::wstring cls = query_window_class_w(hwnd);
    const std::wstring clsLower = to_lower_ascii_w(cls);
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

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const std::wstring proc = query_process_basename_w(pid);
    if (is_known_live_wallpaper_proc_name(proc)) {
        outTag = proc;
        return true;
    }

    if (IsWindowVisible(hwnd) &&
        (clsLower == L"chrome_widgetwin_1" ||
         clsLower == L"chrome_renderwidgethosthwnd" ||
         clsLower == L"sdl_app" ||
         clsLower == L"mpv" ||
         clsLower == L"qt5qwindowicon" ||
         clsLower == L"qt6qwindowicon")) {
        if (proc != L"explorer.exe" && proc.find(L"roundly") == std::wstring::npos) {
            outTag = cls;
            return true;
        }
    }
    return false;
}

inline bool covers_significant_monitor_area(HWND hwnd) {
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

    RECT inter{};
    if (!IntersectRect(&inter, &rc, &mi.rcMonitor)) return false;
    const double interArea = static_cast<double>(std::max<LONG>(0, inter.right - inter.left)) *
                             static_cast<double>(std::max<LONG>(0, inter.bottom - inter.top));
    const double monArea = static_cast<double>(std::max<LONG>(1, mi.rcMonitor.right - mi.rcMonitor.left)) *
                           static_cast<double>(std::max<LONG>(1, mi.rcMonitor.bottom - mi.rcMonitor.top));
    return interArea >= 0.50 * monArea;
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
    std::wstring tag;
    HWND shellTrayWnd = nullptr;
};

inline BOOL CALLBACK enum_children_live_wp_proc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<LiveWallpaperEnumCtx*>(lp);
    if (!ctx) return FALSE;
    if (is_live_wallpaper_child_window(hwnd, ctx->tag)) {
        ctx->found = true;
        return FALSE;
    }
    return TRUE;
}

inline bool is_window_cloaked(HWND hwnd) {
    DWORD cloaked = 0;
    const HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return SUCCEEDED(hr) && cloaked != 0;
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
    if (proc == L"explorer.exe" || proc.find(L"roundly") != std::wstring::npos) {
        return TRUE;
    }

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
        covers_significant_monitor_area(hwnd)) {
        ctx->found = true;
        ctx->tag = knownClass ? cls : (L"Raised:" + proc);
        return FALSE;
    }
    return TRUE;
}

} // namespace detail

inline bool detect_live_wallpaper_host(
    bool emptyStaticWallpaperHint = false,
    std::wstring* outTag = nullptr) noexcept {
    try {
        detail::LiveWallpaperEnumCtx ctx{};
        ctx.shellTrayWnd = FindWindowW(L"Shell_TrayWnd", nullptr);

        // Layer 1: Classic Progman & top-level WorkerW child windows
        if (HWND progman = FindWindowW(L"Progman", nullptr)) {
            EnumChildWindows(progman, detail::enum_children_live_wp_proc, reinterpret_cast<LPARAM>(&ctx));
        }

        // Layer 1 + Layer 2: Top-level WorkerW children and 24H2+ RaisedDesktop surfaces
        if (!ctx.found) {
            EnumWindows(detail::enum_top_live_wp_proc, reinterpret_cast<LPARAM>(&ctx));
        }

        // Layer 3: Empty static desktop wallpaper + known live wallpaper engine process
        if (!ctx.found && (emptyStaticWallpaperHint || detail::is_desktop_wallpaper_registry_empty())) {
            if (detail::has_live_wallpaper_process_running(ctx.tag)) {
                ctx.found = true;
            }
        }

        if (ctx.found && outTag) {
            *outTag = ctx.tag;
        }
        return ctx.found;
    } catch (...) {
        return false;
    }
}

} // namespace roundly
