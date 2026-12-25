#include "tray_icon.h"
#include "resource.h"
#include "roundly_preset_codec.h"
#include "roundly_types.h"

#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <vector>

namespace roundly::daemon {

namespace {

constexpr UINT kTrayIconUid = 0x524E4459u; // "RNDY"

struct TrayMaterialEntry {
    roundly::MaterialId materialId;
    UINT resourceId;
    const wchar_t* fallback;
};

constexpr std::array<TrayMaterialEntry, 5> kTrayMaterials{{
    { roundly::MaterialId::LiquidGlass, IDS_MATERIAL_LIQUID_GLASS, L"Liquid Glass" },
    { roundly::MaterialId::Mica,        IDS_MATERIAL_MICA,         L"Mica" },
    { roundly::MaterialId::MicaAlt,     IDS_MATERIAL_MICA_ALT,     L"Mica Alt" },
    { roundly::MaterialId::Acrylic,     IDS_MATERIAL_ACRYLIC,      L"WinUI 3 Acrylic" },
    { roundly::MaterialId::Blur,        IDS_MATERIAL_BLUR,         L"WinUI 3 Blur" }
}};

static_assert(kTrayMaterials[0].materialId == roundly::kPrimaryMaterials[0], "Tray material 0 mismatch");
static_assert(kTrayMaterials[1].materialId == roundly::kPrimaryMaterials[1], "Tray material 1 mismatch");
static_assert(kTrayMaterials[2].materialId == roundly::kPrimaryMaterials[2], "Tray material 2 mismatch");
static_assert(kTrayMaterials[3].materialId == roundly::kPrimaryMaterials[3], "Tray material 3 mismatch");
static_assert(kTrayMaterials[4].materialId == roundly::kPrimaryMaterials[4], "Tray material 4 mismatch");

struct TrayShapeEntry {
    roundly::LayoutMode mode;
    UINT resourceId;
    const wchar_t* fallback;
};

constexpr std::array<TrayShapeEntry, 4> kTrayShapes{{
    { roundly::LayoutMode::Islands,            IDS_SHAPE_ISLANDS,    L"Islands" },
    { roundly::LayoutMode::ChromebookPill,     IDS_SHAPE_CAPSULE,    L"Capsule" },
    { roundly::LayoutMode::IndividualElements, IDS_SHAPE_CIRCLES,    L"Circles" },
    { roundly::LayoutMode::Docked,             IDS_SHAPE_FULL_WIDTH, L"Full Width" }
}};

std::wstring load_string_auto(HMODULE moduleHandle, UINT stringId, const wchar_t* fallback) {
    const LANGID uiLang = GetThreadUILanguage();
    const LANGID preferredLang =
        (PRIMARYLANGID(uiLang) == LANG_RUSSIAN)
            ? MAKELANGID(LANG_RUSSIAN, SUBLANG_RUSSIAN_RUSSIA)
            : MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    return load_daemon_string_for_lang(moduleHandle, stringId, preferredLang, fallback);
}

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

// R13: safe dynamic uxtheme loader for modern Windows 11 Dark/Light menus.
struct UxthemeThemeApis {
    using SetPreferredAppModeFn = PreferredAppMode(WINAPI*)(PreferredAppMode);
    using FlushMenuThemesFn = void(WINAPI*)();
    using AllowDarkModeForWindowFn = BOOL(WINAPI*)(HWND, BOOL);

    HMODULE module = nullptr;
    SetPreferredAppModeFn setPreferredAppMode = nullptr;
    FlushMenuThemesFn flushMenuThemes = nullptr;
    AllowDarkModeForWindowFn allowDarkModeForWindow = nullptr;

    bool valid() const noexcept {
        return setPreferredAppMode != nullptr &&
               flushMenuThemes != nullptr &&
               allowDarkModeForWindow != nullptr;
    }
};

DWORD query_os_build_number_for_theme() noexcept {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
            0,
            KEY_READ,
            &hKey) != ERROR_SUCCESS) {
        return 0;
    }
    wchar_t buf[32]{};
    DWORD type = 0;
    DWORD size = sizeof(buf);
    DWORD build = 0;
    if (RegQueryValueExW(
            hKey,
            L"CurrentBuildNumber",
            nullptr,
            &type,
            reinterpret_cast<LPBYTE>(buf),
            &size) == ERROR_SUCCESS) {
        build = static_cast<DWORD>(_wtoi(buf));
    }
    RegCloseKey(hKey);
    return build;
}

const UxthemeThemeApis& get_uxtheme_theme_apis() noexcept {
    static const UxthemeThemeApis apis = []() {
        UxthemeThemeApis out{};
        if (query_os_build_number_for_theme() < 18362u) {
            return out;
        }
        HMODULE mod = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) {
            return out;
        }
        auto byOrdinal = [mod](int ordinal) -> FARPROC {
            return GetProcAddress(mod, reinterpret_cast<LPCSTR>(static_cast<uintptr_t>(ordinal)));
        };
        out.setPreferredAppMode = reinterpret_cast<UxthemeThemeApis::SetPreferredAppModeFn>(byOrdinal(135));
        out.flushMenuThemes = reinterpret_cast<UxthemeThemeApis::FlushMenuThemesFn>(byOrdinal(136));
        out.allowDarkModeForWindow = reinterpret_cast<UxthemeThemeApis::AllowDarkModeForWindowFn>(byOrdinal(133));
        if (!out.setPreferredAppMode || !out.flushMenuThemes || !out.allowDarkModeForWindow) {
            out.setPreferredAppMode = nullptr;
            out.flushMenuThemes = nullptr;
            out.allowDarkModeForWindow = nullptr;
            FreeLibrary(mod);
            return out;
        }
        out.module = mod;
        return out;
    }();
    return apis;
}

} // namespace

PreferredAppMode resolve_tray_menu_app_mode(bool systemUsesLightTheme, bool highContrast) noexcept {
    (void)systemUsesLightTheme;
    if (highContrast) {
        return PreferredAppMode::Default;
    }
    return PreferredAppMode::AllowDark;
}

bool apply_tray_menu_theme(HWND hostHwnd, bool systemUsesLightTheme, bool highContrast) noexcept {
    const UxthemeThemeApis& apis = get_uxtheme_theme_apis();
    if (!apis.valid()) {
        return false;
    }
    const PreferredAppMode mode = resolve_tray_menu_app_mode(systemUsesLightTheme, highContrast);
    (void)apis.setPreferredAppMode(mode);
    const BOOL dark = (!systemUsesLightTheme && !highContrast) ? TRUE : FALSE;
    if (hostHwnd && IsWindow(hostHwnd)) {
        (void)apis.allowDarkModeForWindow(hostHwnd, dark);
        DWORD darkFlag = dark ? 1u : 0u;
        (void)DwmSetWindowAttribute(hostHwnd, 20u, &darkFlag, sizeof(darkFlag));
    }
    apis.flushMenuThemes();
    return true;
}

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
    configure_menu(std::move(callbacks), initialState);
    apply_tray_menu_theme(hostHwnd_, state_.systemUsesLightTheme, state_.highContrast);
    themeFlagsInitialized_ = true;
    lastSystemUsesLightTheme_ = state_.systemUsesLightTheme;
    lastHighContrast_ = state_.highContrast;

    icon_ = create_roundly_icon();
    if (icon_) {
        ownsIcon_ = true;
    } else {
        icon_ = LoadIconW(nullptr, IDI_APPLICATION);
        ownsIcon_ = false;
    }

    return add_notify_icon();
}

void TrayIcon::configure_menu(TrayCallbacks callbacks, const TrayMenuState& state) {
    callbacks_ = std::move(callbacks);
    state_ = state;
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
    if (!themeFlagsInitialized_ ||
        lastSystemUsesLightTheme_ != state_.systemUsesLightTheme ||
        lastHighContrast_ != state_.highContrast) {
        if (hostHwnd_ && IsWindow(hostHwnd_)) {
            apply_tray_menu_theme(hostHwnd_, state_.systemUsesLightTheme, state_.highContrast);
        }
        themeFlagsInitialized_ = true;
        lastSystemUsesLightTheme_ = state_.systemUsesLightTheme;
        lastHighContrast_ = state_.highContrast;
    }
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

HMENU TrayIcon::build_context_menu(HMODULE resourceModule) const {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return nullptr;

    const std::wstring openText = load_string_auto(resourceModule, IDS_MENU_OPEN_SETTINGS, L"Open Settings");
    AppendMenuW(hMenu, MF_STRING, kCmdOpenSettings, openText.c_str());
    SetMenuDefaultItem(hMenu, kCmdOpenSettings, FALSE);

    const roundly::DecodedMaterialCode decoded = roundly::decode_material_code(state_.activePresetIndex);
    const auto activeLayoutMode = static_cast<roundly::LayoutMode>(state_.layoutMode);

    HMENU hMaterial = CreatePopupMenu();
    if (hMaterial) {
        for (const auto& entry : kTrayMaterials) {
            UINT flags = MF_STRING;
            if (decoded.materialId == entry.materialId) {
                flags |= MF_CHECKED;
            }
            const std::wstring label = load_string_auto(resourceModule, entry.resourceId, entry.fallback);
            AppendMenuW(hMaterial, flags, kCmdMaterialBase + static_cast<UINT>(entry.materialId), label.c_str());
        }
        const std::wstring materialMenuText = load_string_auto(resourceModule, IDS_MENU_MATERIAL, L"Material");
        AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hMaterial), materialMenuText.c_str());
    }

    HMENU hShape = CreatePopupMenu();
    if (hShape) {
        for (const auto& entry : kTrayShapes) {
            UINT flags = MF_STRING;
            if (state_.layoutMode == static_cast<uint32_t>(entry.mode)) {
                flags |= MF_CHECKED;
            }
            const std::wstring label = load_string_auto(resourceModule, entry.resourceId, entry.fallback);
            AppendMenuW(hShape, flags, kCmdLayoutBase + static_cast<UINT>(entry.mode), label.c_str());
        }
        const std::wstring shapeMenuText = load_string_auto(resourceModule, IDS_MENU_SHAPE, L"Taskbar Shape");
        AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hShape), shapeMenuText.c_str());
    }

    HMENU hCompact = CreatePopupMenu();
    if (hCompact) {
        const bool resolvedCompact = roundly::resolve_compact_dock_enabled(state_.activePresetIndex, activeLayoutMode);
        const std::wstring onLabel = load_string_auto(resourceModule, IDS_COMPACT_ON, L"On");
        const std::wstring offLabel = load_string_auto(resourceModule, IDS_COMPACT_OFF, L"Off");
        const std::wstring autoLabel = load_string_auto(resourceModule, IDS_COMPACT_AUTO, L"Auto")
            + L" (" + (resolvedCompact ? onLabel : offLabel) + L")";

        AppendMenuW(
            hCompact,
            MF_STRING | (decoded.compactPref == roundly::CompactDockPref::ThemeDefault ? MF_CHECKED : 0u),
            kCmdCompactAuto,
            autoLabel.c_str());
        AppendMenuW(
            hCompact,
            MF_STRING | (decoded.compactPref == roundly::CompactDockPref::ExplicitOn ? MF_CHECKED : 0u),
            kCmdCompactOn,
            onLabel.c_str());
        AppendMenuW(
            hCompact,
            MF_STRING | (decoded.compactPref == roundly::CompactDockPref::ExplicitOff ? MF_CHECKED : 0u),
            kCmdCompactOff,
            offLabel.c_str());

        const std::wstring compactMenuText = load_string_auto(resourceModule, IDS_MENU_COMPACT_DOCK, L"Compact Dock");
        AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hCompact), compactMenuText.c_str());
    }

    const std::wstring adaptiveText = load_string_auto(resourceModule, IDS_MENU_ADAPTIVE_COLOR, L"Adapt color to wallpaper");
    AppendMenuW(
        hMenu,
        MF_STRING | (decoded.adaptiveWallpaperColor ? MF_CHECKED : 0u),
        kCmdToggleAdaptiveColor,
        adaptiveText.c_str());

    const std::wstring motionText = state_.motionActive
        ? load_string_auto(resourceModule, IDS_MENU_MOTION_ACTIVE, L"Motion: Active")
        : load_string_auto(resourceModule, IDS_MENU_MOTION_STATIC, L"Motion: Static");
    AppendMenuW(
        hMenu,
        MF_STRING | MF_DISABLED | MF_GRAYED,
        kCmdMotionIndicator,
        motionText.c_str());

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    const std::wstring toggleText = state_.enabled
        ? load_string_auto(resourceModule, IDS_MENU_PAUSE, L"Pause")
        : load_string_auto(resourceModule, IDS_MENU_ENABLE, L"Enable");
    AppendMenuW(hMenu, MF_STRING, kCmdToggleEnable, toggleText.c_str());
    const std::wstring resetText = load_string_auto(resourceModule, IDS_MENU_RESET_TASKBAR, L"Reset Appearance");
    AppendMenuW(hMenu, MF_STRING, kCmdResetTaskbar, resetText.c_str());

    if (state_.safeMode) {
        const std::wstring exitSafeText = load_string_auto(resourceModule, IDS_MENU_EXIT_SAFE_MODE, L"Exit Safe Mode");
        AppendMenuW(hMenu, MF_STRING, kCmdExitSafeMode, exitSafeText.c_str());
    }

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    const std::wstring exitText = load_string_auto(resourceModule, IDS_MENU_EXIT, L"Exit");
    AppendMenuW(hMenu, MF_STRING, kCmdExit, exitText.c_str());

    return hMenu;
}

void TrayIcon::show_context_menu() {
    if (!hostHwnd_) return;

    HMENU hMenu = build_context_menu();
    if (!hMenu) return;

    POINT pt{};
    GetCursorPos(&pt);

    SetForegroundWindow(hostHwnd_);
    // Apply theme right before tracking so Dark Mode menus never flash white.
    apply_tray_menu_theme(hostHwnd_, state_.systemUsesLightTheme, state_.highContrast);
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
    for (const auto& entry : kTrayMaterials) {
        if (cmdId == kCmdMaterialBase + static_cast<UINT>(entry.materialId)) {
            if (callbacks_.onSelectMaterial) {
                callbacks_.onSelectMaterial(static_cast<uint32_t>(entry.materialId));
            }
            return;
        }
    }
    for (const auto& entry : kTrayShapes) {
        if (cmdId == kCmdLayoutBase + static_cast<UINT>(entry.mode)) {
            if (callbacks_.onSelectLayoutMode) {
                callbacks_.onSelectLayoutMode(static_cast<uint32_t>(entry.mode));
            }
            return;
        }
    }
    if (cmdId == kCmdCompactAuto) {
        if (callbacks_.onSelectCompactPref) {
            callbacks_.onSelectCompactPref(static_cast<uint32_t>(roundly::CompactDockPref::ThemeDefault));
        }
        return;
    }
    if (cmdId == kCmdCompactOn) {
        if (callbacks_.onSelectCompactPref) {
            callbacks_.onSelectCompactPref(static_cast<uint32_t>(roundly::CompactDockPref::ExplicitOn));
        }
        return;
    }
    if (cmdId == kCmdCompactOff) {
        if (callbacks_.onSelectCompactPref) {
            callbacks_.onSelectCompactPref(static_cast<uint32_t>(roundly::CompactDockPref::ExplicitOff));
        }
        return;
    }
    if (cmdId == kCmdToggleAdaptiveColor) {
        if (callbacks_.onToggleAdaptiveColor) {
            const bool currentlyAdaptive = roundly::decode_material_code(state_.activePresetIndex).adaptiveWallpaperColor;
            callbacks_.onToggleAdaptiveColor(!currentlyAdaptive);
        }
        return;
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
    return load_string_auto(nullptr, stringId, fallback);
}

} // namespace roundly::daemon
