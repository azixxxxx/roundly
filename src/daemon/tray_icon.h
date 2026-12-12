#pragma once

#include <Windows.h>
#include <cstdint>
#include <functional>
#include <string>

namespace roundly::daemon {

inline constexpr UINT kTrayCallbackMessage = WM_APP + 100;

struct TrayCallbacks {
    std::function<void()> onOpenSettings;
    std::function<void(uint32_t presetIndex)> onSelectPreset;
    std::function<void()> onToggleEnabled;
    std::function<void()> onResetTaskbar;
    std::function<void()> onExitSafeMode;
    std::function<void()> onExit;
};

struct TrayMenuState {
    bool enabled = true;
    bool safeMode = false;
    uint32_t activePresetIndex = 0;
    std::wstring statusTooltip = L"Roundly";
};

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
    TrayIcon() = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool create(HWND hostHwnd, TrayCallbacks callbacks, const TrayMenuState& initialState = {});
    void destroy();

    // Update tooltip and cached menu state.
    void update_state(const TrayMenuState& state);

    // Re-add icon after Explorer restarts (TaskbarCreated).
    void on_taskbar_created();

    // Call from host WndProc. Returns true if message was handled.
    bool handle_window_message(UINT msg, WPARAM wParam, LPARAM lParam);

private:
    enum CommandId : UINT {
        kCmdOpenSettings = 1001,
        kCmdPresetBase   = 1100, // kCmdPresetBase + themeId for themeId in {0, 2, 3, 4, 5, 6}
        kCmdToggleEnable = 1201,
        kCmdResetTaskbar = 1202,
        kCmdExitSafeMode = 1203,
        kCmdExit         = 1299
    };

    bool add_notify_icon();
    void show_context_menu();
    void dispatch_command(UINT cmdId);
    static HICON create_roundly_icon();

    HWND hostHwnd_ = nullptr;
    HICON icon_ = nullptr;
    bool ownsIcon_ = false;
    bool added_ = false;
    ULONGLONG lastOpenSettingsTickMs_ = 0;
    TrayCallbacks callbacks_{};
    TrayMenuState state_{};
};

} // namespace roundly::daemon
