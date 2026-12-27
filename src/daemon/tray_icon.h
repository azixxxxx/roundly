#pragma once

#include <Windows.h>
#include <cstdint>
#include <functional>
#include <string>

namespace roundly::daemon {

inline constexpr UINT kTrayCallbackMessage = WM_APP + 100;

struct TrayMenuState;

struct TrayCallbacks {
    std::function<void()> onOpenSettings;
    std::function<void(uint32_t materialId)> onSelectMaterial;
    std::function<void(uint32_t layoutMode)> onSelectLayoutMode;
    std::function<void(bool adaptiveEnabled)> onToggleAdaptiveColor;
    std::function<void()> onToggleEnabled;
    std::function<void()> onResetTaskbar;
    std::function<void()> onExitSafeMode;
    std::function<void()> onExit;
    std::function<void(uint32_t motionProfile)> onSelectMotionProfile{};
    std::function<TrayMenuState()> onQueryMenuState{};
};

struct TrayMenuState {
    bool enabled = true;
    bool safeMode = false;
    uint32_t activePresetIndex = 0;
    uint32_t layoutMode = 2; // LayoutMode::Islands
    std::wstring statusTooltip = L"Roundly";
    bool systemUsesLightTheme = false;
    bool highContrast = false;
    bool motionActive = false;
    bool tryMode = false;
    bool liveWallpaperActive = false;
};

// Windows 11 undocumented uxtheme preferred app mode (ordinal 135).
enum class PreferredAppMode : int {
    Default = 0,
    AllowDark = 1,
    ForceDark = 2,
    ForceLight = 3,
    Max = 4
};

// Honors Windows 11 Dark/Light automatically; High Contrast disables dark forcing.
PreferredAppMode resolve_tray_menu_app_mode(bool systemUsesLightTheme, bool highContrast) noexcept;

// Safe dynamic uxtheme.dll theme application (Win10 1903+ / Win11); returns false gracefully.
bool apply_tray_menu_theme(HWND hostHwnd, bool systemUsesLightTheme, bool highContrast) noexcept;

// Load a localized string from a Win32 STRINGTABLE resource for an explicit LANGID.
std::wstring load_daemon_string_for_lang(
    HMODULE moduleHandle,
    UINT stringId,
    LANGID langId,
    const wchar_t* fallback = L"");

// Load a localized string matching the active user UI language (en-US / ru-RU), falling back to en-US and fallback.
std::wstring load_daemon_string(UINT stringId, const wchar_t* fallback = L"");

// Launch Roundly.Settings.exe on demand (searches exeDir and common sibling build/package paths).
bool launch_settings_app(const std::wstring& exeDir);

class TrayIcon {
public:
    enum CommandId : UINT {
        kCmdOpenSettings           = 1001,
        kCmdMaterialBase           = 1100, // kCmdMaterialBase + static_cast<uint32_t>(MaterialId)
        kCmdLayoutBase             = 1120, // kCmdLayoutBase + static_cast<uint32_t>(LayoutMode)
        kCmdMotionBase             = 1140, // kCmdMotionBase + static_cast<uint32_t>(MotionProfile)
        kCmdToggleAdaptiveColor    = 1150,
        kCmdToggleEnable           = 1201,
        kCmdResetTaskbar           = 1202,
        kCmdExitSafeMode           = 1203,
        kCmdMotionIndicator        = 1204,
        kCmdLiveWallpaperIndicator = 1205,
        kCmdExit                   = 1299
    };

    TrayIcon() = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool create(HWND hostHwnd, TrayCallbacks callbacks, const TrayMenuState& initialState = {});
    void destroy();

    // Configure callbacks and menu state without registering a Shell_NotifyIcon (useful for tests).
    void configure_menu(TrayCallbacks callbacks, const TrayMenuState& state);

    // Update tooltip and cached menu state.
    void update_state(const TrayMenuState& state);

    // Re-add icon after Explorer restarts (TaskbarCreated).
    void on_taskbar_created();

    // Call from host WndProc. Returns true if message was handled.
    bool handle_window_message(UINT msg, WPARAM wParam, LPARAM lParam);

    // Build localized context menu matching state_. Caller must call DestroyMenu().
    HMENU build_context_menu(HMODULE resourceModule = nullptr) const;
    void dispatch_command(UINT cmdId);

private:
    bool add_notify_icon();
    void show_context_menu();
    static HICON create_roundly_icon();

    HWND hostHwnd_ = nullptr;
    HICON icon_ = nullptr;
    bool ownsIcon_ = false;
    bool added_ = false;
    ULONGLONG lastOpenSettingsTickMs_ = 0;
    bool themeFlagsInitialized_ = false;
    bool lastSystemUsesLightTheme_ = false;
    bool lastHighContrast_ = false;
    TrayCallbacks callbacks_{};
    TrayMenuState state_{};
};

} // namespace roundly::daemon
