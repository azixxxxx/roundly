#include "tray_icon.h"
#include "resource.h"

#include <shellapi.h>

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace roundly::daemon {

namespace {

constexpr UINT kTrayIconUid = 0x524E4459u; // "RNDY"

constexpr std::array<UINT, 8> kPresetResourceIds = {
    IDS_PRESET_0,
    IDS_PRESET_1,
    IDS_PRESET_2,
    IDS_PRESET_3,
    IDS_PRESET_4,
    IDS_PRESET_5,
    IDS_PRESET_6,
    IDS_PRESET_7
};

constexpr std::array<const wchar_t*, 8> kPresetFallbacks = {
    L"iOS 26 Liquid Glass",
    L"iOS 27 Liquid Glass",
    L"Windows 7 Aero Glass",
    L"ChromeOS Pill",
    L"Linux Islands",
    L"Linux Floating Circles",
    L"Clear Minimal",
    L"Fluent Acrylic"
};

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

} // namespace

bool launch_settings_app(const std::wstring& exeDir) {
    std::wstring settingsPath = find_settings_executable(exeDir);
    if (settingsPath.empty()) {
        return false;
    }

    auto sep = settingsPath.find_last_of(L"\\/");
    std::wstring workDir = (sep != std::wstring::npos) ? settingsPath.substr(0, sep) : exeDir;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC;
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
        if (ev == WM_LBUTTONDBLCLK || ev == NIN_SELECT) {
            if (callbacks_.onOpenSettings) {
                callbacks_.onOpenSettings();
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

    HMENU hPresets = CreatePopupMenu();
    if (hPresets) {
        for (size_t i = 0; i < kPresetResourceIds.size(); ++i) {
            UINT flags = MF_STRING;
            if (state_.activePresetIndex == static_cast<uint32_t>(i)) {
                flags |= MF_CHECKED;
            }
            const std::wstring presetLabel = load_daemon_string(kPresetResourceIds[i], kPresetFallbacks[i]);
            AppendMenuW(hPresets, flags, static_cast<UINT>(kCmdPresetBase + i), presetLabel.c_str());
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
    } else if (cmdId >= kCmdPresetBase && cmdId < kCmdPresetBase + kPresetResourceIds.size()) {
        if (callbacks_.onSelectPreset) {
            callbacks_.onSelectPreset(static_cast<uint32_t>(cmdId - kCmdPresetBase));
        }
    } else if (cmdId == kCmdToggleEnable) {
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
