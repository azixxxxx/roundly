#include "tray_icon.h"
#include "resource.h"
#include "roundly_preset_codec.h"

#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <vector>

namespace roundly::daemon {

namespace {

constexpr UINT kTrayIconUid = 0x524E4459u; // "RNDY"

struct TrayPresetEntry {
    uint32_t themeId;
    UINT resourceId;
    const wchar_t* fallback;
};

constexpr std::array<TrayPresetEntry, roundly::kThemeCount> kTrayPresets{{
    { 0u, IDS_PRESET_0, L"Liquid Glass" },
    { 2u, IDS_PRESET_2, L"ChromeOS Pill" },
    { 3u, IDS_PRESET_3, L"Linux Islands" },
    { 4u, IDS_PRESET_4, L"Linux Floating Circles" },
    { 5u, IDS_PRESET_5, L"Clear Minimal" },
    { 6u, IDS_PRESET_6, L"Fluent Acrylic" }
}};

static_assert(kTrayPresets[0].themeId == roundly::kOrderedThemeIds[0], "Tray preset 0 mismatch");
static_assert(kTrayPresets[1].themeId == roundly::kOrderedThemeIds[1], "Tray preset 1 mismatch");
static_assert(kTrayPresets[2].themeId == roundly::kOrderedThemeIds[2], "Tray preset 2 mismatch");
static_assert(kTrayPresets[3].themeId == roundly::kOrderedThemeIds[3], "Tray preset 3 mismatch");
static_assert(kTrayPresets[4].themeId == roundly::kOrderedThemeIds[4], "Tray preset 4 mismatch");
static_assert(kTrayPresets[5].themeId == roundly::kOrderedThemeIds[5], "Tray preset 5 mismatch");

bool try_read_string_resource(HMODULE hMod, UINT stringId, LANGID langId, std::wstring& out) {
    if (!hMod) {
        hMod = GetModuleHandleW(nullptr);
    }
    if (!hMod) return false;

    const UINT blockId = (stringId / 16u) + 1u;
    HRSRC hRes = FindResourceExW(hMod, RT_STRING, MAKEINTRESOURCEW(blockId), langId);
    if (!hRes) return false;

    HGLOBAL hMem = LoadResource(hMod, hRes);
    if (!hMem) return false;

    const DWORD byteSize = SizeofResource(hMod, hRes);
    const wchar_t* ptr = static_cast<const wchar_t*>(LockResource(hMem));
    if (!ptr || byteSize < sizeof(wchar_t)) return false;

    const wchar_t* end = ptr + (byteSize / sizeof(wchar_t));
    const UINT indexInBlock = stringId & 15u;
    for (UINT i = 0; i < 16u && ptr < end; ++i) {
        const WORD len = static_cast<WORD>(*ptr++);
        if (ptr + len > end) break;
        if (i == indexInBlock) {
            if (len > 0) {
                out.assign(ptr, len);
                return true;
            }
            return false;
        }
        ptr += len;
    }
    return false;
}

bool file_exists_tray(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring find_settings_executable(const std::wstring& exeDir) {
    std::wstring dir = exeDir;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }

    const std::wstring candidates[] = {
        dir + L"\\Roundly.Settings.exe",
        dir + L"\\..\\Roundly.Settings.exe",
        dir + L"\\..\\..\\src\\settings\\bin\\x64\\Release\\net10.0-windows10.0.26100.0\\win-x64\\Roundly.Settings.exe",
        dir + L"\\..\\..\\src\\settings\\bin\\x64\\Release\\net10.0-windows10.0.26100.0\\Roundly.Settings.exe",
        dir + L"\\..\\..\\..\\src\\settings\\bin\\x64\\Release\\net10.0-windows10.0.26100.0\\win-x64\\Roundly.Settings.exe",
        dir + L"\\..\\..\\..\\src\\settings\\bin\\x64\\Release\\net10.0-windows10.0.26100.0\\Roundly.Settings.exe"
    };

    for (const auto& path : candidates) {
        if (file_exists_tray(path)) {
            return path;
        }
    }
    return {};
}

bool is_settings_process_window(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return false;
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return false;
    wchar_t path[MAX_PATH * 2]{};
    DWORD len = static_cast<DWORD>(std::size(path));
    bool match = false;
    if (QueryFullProcessImageNameW(hProc, 0, path, &len) && len > 0) {
        std::wstring full(path, len);
        const auto pos = full.find_last_of(L"\\/");
        std::wstring base = (pos == std::wstring::npos) ? full : full.substr(pos + 1);
        for (wchar_t& ch : base) {
            ch = static_cast<wchar_t>(std::towlower(ch));
        }
        match = (base == L"roundly.settings.exe");
    }
    CloseHandle(hProc);
    return match;
}

bool try_activate_existing_settings_window() {
    if (HWND msgHwnd = FindWindowExW(HWND_MESSAGE, nullptr, L"RoundlySettingsSingleInstanceMsgWnd", nullptr)) {
        if (IsWindow(msgHwnd)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(msgHwnd, &pid);
            if (pid != 0) {
                AllowSetForegroundWindow(pid);
            }
            const UINT activateMsg = RegisterWindowMessageW(L"Roundly.Settings.Activate.v1");
            if (activateMsg != 0 && PostMessageW(msgHwnd, activateMsg, 0, 0) != FALSE) {
                return true;
            }
        }
    }

    static constexpr const wchar_t* kSettingsTitles[] = {
        L"Roundly Settings",
        L"\u041D\u0430\u0441\u0442\u0440\u043E\u0439\u043A\u0438 Roundly"
    };
    for (const wchar_t* title : kSettingsTitles) {
        HWND existing = FindWindowW(L"WinUIDesktopWin32WindowClass", title);
        if (!existing || !is_settings_process_window(existing)) {
            HWND byTitle = FindWindowW(nullptr, title);
            existing = (byTitle && is_settings_process_window(byTitle)) ? byTitle : nullptr;
        }
        if (existing) {
            DWORD pid = 0;
            GetWindowThreadProcessId(existing, &pid);
            if (pid != 0) {
                AllowSetForegroundWindow(pid);
            }
            if (IsIconic(existing)) {
                ShowWindow(existing, SW_RESTORE);
            } else {
                ShowWindow(existing, SW_SHOW);
            }
            SetForegroundWindow(existing);
            return true;
        }
    }
    return false;
}

} // namespace

bool launch_settings_app(const std::wstring& exeDir) {
    if (try_activate_existing_settings_window()) {
        return true;
    }

    std::wstring settingsPath = find_settings_executable(exeDir);
    if (settingsPath.empty()) {
        return false;
    }

    auto sep = settingsPath.find_last_of(L"\\/");
    std::wstring workDir = (sep != std::wstring::npos) ? settingsPath.substr(0, sep) : exeDir;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_DEFAULT;
    sei.lpVerb = L"open";
    sei.lpFile = settingsPath.c_str();
    sei.lpDirectory = workDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

TrayIcon::~TrayIcon() {
    destroy();
}

HICON TrayIcon::create_roundly_icon() {
    constexpr int kSize = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = kSize;
    bi.bV5Height = -kSize; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !bits) {
        if (hColor) DeleteObject(hColor);
        return nullptr;
    }

    auto* pixels = static_cast<uint32_t*>(bits);
    const float cx = (kSize - 1) * 0.5f;
    const float cy = (kSize - 1) * 0.5f;
    const float radius = 13.0f;

    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            // Superellipse (squircle) glass badge
            float dx = std::fabs((x - cx) / radius);
            float dy = std::fabs((y - cy) / radius);
            float d = std::pow(std::pow(dx, 4.0f) + std::pow(dy, 4.0f), 0.25f);
            uint8_t a = 0;
            uint8_t r = 0, g = 0, b = 0;
            if (d <= 1.05f) {
                float cov = (d <= 0.92f) ? 1.0f : std::fmax(0.0f, (1.05f - d) / 0.13f);
                float t = static_cast<float>(y) / static_cast<float>(kSize);
                // Cool glass gradient: sky cyan to deep cobalt with bright top rim
                float rf = 64.0f + (1.0f - t) * 70.0f;
                float gf = 165.0f + (1.0f - t) * 60.0f;
                float bf = 250.0f;
                if (d > 0.78f && d <= 0.96f) {
                    // Subtle specular rim highlight
                    rf = std::fmin(255.0f, rf + 70.0f);
                    gf = std::fmin(255.0f, gf + 70.0f);
                    bf = 255.0f;
                }
                a = static_cast<uint8_t>(cov * 255.0f);
                r = static_cast<uint8_t>(rf * cov);
                g = static_cast<uint8_t>(gf * cov);
                b = static_cast<uint8_t>(bf * cov);
            }
            pixels[y * kSize + x] =
                (static_cast<uint32_t>(a) << 24) |
                (static_cast<uint32_t>(r) << 16) |
                (static_cast<uint32_t>(g) << 8)  |
                static_cast<uint32_t>(b);
        }
    }

    HBITMAP hMask = CreateBitmap(kSize, kSize, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = hColor;
    ii.hbmMask = hMask;
    HICON hIcon = CreateIconIndirect(&ii);

    DeleteObject(hColor);
    if (hMask) DeleteObject(hMask);
    return hIcon;
}

bool TrayIcon::create(HWND hostHwnd, TrayCallbacks callbacks, const TrayMenuState& initialState) {
    destroy();
    if (!hostHwnd || !IsWindow(hostHwnd)) return false;

    hostHwnd_ = hostHwnd;
    callbacks_ = std::move(callbacks);
    state_ = initialState;

    icon_ = create_roundly_icon();
    if (icon_) {
        ownsIcon_ = true;
    } else {
        icon_ = LoadIconW(nullptr, IDI_APPLICATION);
        ownsIcon_ = false;
    }

    return add_notify_icon();
}

void TrayIcon::destroy() {
    if (added_ && hostHwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hostHwnd_;
        nid.uID = kTrayIconUid;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        added_ = false;
    }
    if (icon_ && ownsIcon_) {
        DestroyIcon(icon_);
    }
    icon_ = nullptr;
    ownsIcon_ = false;
    hostHwnd_ = nullptr;
}

bool TrayIcon::add_notify_icon() {
    if (!hostHwnd_) return false;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hostHwnd_;
    nid.uID = kTrayIconUid;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayCallbackMessage;
    nid.hIcon = icon_;
    wcsncpy_s(nid.szTip, state_.statusTooltip.c_str(), _TRUNCATE);

    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        added_ = true;
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
        return true;
    }
    return false;
}

void TrayIcon::update_state(const TrayMenuState& state) {
    state_ = state;
    if (!added_ || !hostHwnd_) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hostHwnd_;
    nid.uID = kTrayIconUid;
    nid.uFlags = NIF_TIP;
    wcsncpy_s(nid.szTip, state_.statusTooltip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::on_taskbar_created() {
    added_ = false;
    add_notify_icon();
}

bool TrayIcon::handle_window_message(UINT msg, WPARAM /*wParam*/, LPARAM lParam) {
    if (msg == kTrayCallbackMessage) {
        const UINT ev = LOWORD(lParam);
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            show_context_menu();
            return true;
        }
        if (ev == WM_LBUTTONDBLCLK || ev == NIN_SELECT || ev == NIN_KEYSELECT) {
            const ULONGLONG nowMs = GetTickCount64();
            if (lastOpenSettingsTickMs_ == 0 || (nowMs - lastOpenSettingsTickMs_) >= 500ULL) {
                lastOpenSettingsTickMs_ = nowMs;
                if (callbacks_.onOpenSettings) {
                    callbacks_.onOpenSettings();
                }
            }
            return true;
        }
        return true;
    }
    return false;
}

void TrayIcon::show_context_menu() {
    if (!hostHwnd_) return;

    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    const std::wstring openText = load_daemon_string(IDS_MENU_OPEN_SETTINGS, L"Open Settings");
    AppendMenuW(hMenu, MF_STRING, kCmdOpenSettings, openText.c_str());
    SetMenuDefaultItem(hMenu, kCmdOpenSettings, FALSE);

    const uint32_t activeThemeId = roundly::preset_theme(state_.activePresetIndex);
    HMENU hPresets = CreatePopupMenu();
    if (hPresets) {
        for (const auto& entry : kTrayPresets) {
            UINT flags = MF_STRING;
            if (activeThemeId == entry.themeId) {
                flags |= MF_CHECKED;
            }
            const std::wstring presetLabel = load_daemon_string(entry.resourceId, entry.fallback);
            AppendMenuW(hPresets, flags, static_cast<UINT>(kCmdPresetBase + entry.themeId), presetLabel.c_str());
        }
        const std::wstring presetsMenuText = load_daemon_string(IDS_MENU_QUICK_PRESETS, L"Quick Presets");
        AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hPresets), presetsMenuText.c_str());
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    const std::wstring toggleText = state_.enabled
        ? load_daemon_string(IDS_MENU_PAUSE, L"Pause")
        : load_daemon_string(IDS_MENU_ENABLE, L"Enable");
    AppendMenuW(hMenu, MF_STRING, kCmdToggleEnable, toggleText.c_str());
    const std::wstring resetText = load_daemon_string(IDS_MENU_RESET_TASKBAR, L"Reset Appearance");
    AppendMenuW(hMenu, MF_STRING, kCmdResetTaskbar, resetText.c_str());

    if (state_.safeMode) {
        const std::wstring exitSafeText = load_daemon_string(IDS_MENU_EXIT_SAFE_MODE, L"Exit Safe Mode");
        AppendMenuW(hMenu, MF_STRING, kCmdExitSafeMode, exitSafeText.c_str());
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    const std::wstring exitText = load_daemon_string(IDS_MENU_EXIT, L"Exit");
    AppendMenuW(hMenu, MF_STRING, kCmdExit, exitText.c_str());

    POINT pt{};
    GetCursorPos(&pt);

    SetForegroundWindow(hostHwnd_);
    UINT cmd = TrackPopupMenuEx(
        hMenu,
        TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
        pt.x,
        pt.y,
        hostHwnd_,
        nullptr);
    PostMessageW(hostHwnd_, WM_NULL, 0, 0);

    DestroyMenu(hMenu);

    if (cmd != 0) {
        dispatch_command(cmd);
    }
}

void TrayIcon::dispatch_command(UINT cmdId) {
    if (cmdId == kCmdOpenSettings) {
        if (callbacks_.onOpenSettings) callbacks_.onOpenSettings();
        return;
    }
    for (const auto& entry : kTrayPresets) {
        if (cmdId == kCmdPresetBase + entry.themeId) {
            if (callbacks_.onSelectPreset) {
                callbacks_.onSelectPreset(roundly::encode_preset_schema3(entry.themeId));
            }
            return;
        }
    }
    if (cmdId == kCmdToggleEnable) {
        if (callbacks_.onToggleEnabled) callbacks_.onToggleEnabled();
    } else if (cmdId == kCmdResetTaskbar) {
        if (callbacks_.onResetTaskbar) callbacks_.onResetTaskbar();
    } else if (cmdId == kCmdExitSafeMode) {
        if (callbacks_.onExitSafeMode) callbacks_.onExitSafeMode();
    } else if (cmdId == kCmdExit) {
        if (callbacks_.onExit) callbacks_.onExit();
    }
}

std::wstring load_daemon_string_for_lang(
    HMODULE moduleHandle,
    UINT stringId,
    LANGID langId,
    const wchar_t* fallback) {
    std::wstring value;
    if (try_read_string_resource(moduleHandle, stringId, langId, value)) {
        return value;
    }
    const LANGID enUs = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    if (langId != enUs && try_read_string_resource(moduleHandle, stringId, enUs, value)) {
        return value;
    }
    return fallback ? std::wstring(fallback) : std::wstring();
}

std::wstring load_daemon_string(UINT stringId, const wchar_t* fallback) {
    const LANGID uiLang = GetThreadUILanguage();
    const LANGID preferredLang =
        (PRIMARYLANGID(uiLang) == LANG_RUSSIAN)
            ? MAKELANGID(LANG_RUSSIAN, SUBLANG_RUSSIAN_RUSSIA)
            : MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    return load_daemon_string_for_lang(nullptr, stringId, preferredLang, fallback);
}

} // namespace roundly::daemon
