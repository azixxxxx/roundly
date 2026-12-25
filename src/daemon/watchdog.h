#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace roundly::daemon {

inline constexpr int64_t kCrashWindowSeconds = 60;
inline constexpr size_t kSafeModeCrashThreshold = 2;

struct ConflictInfo {
    bool detected = false;
    std::string conflictName;   // Human-readable name, fits RoundlyStatusSnapshot::conflictName
    std::string matchedModule;  // Matched module filename/path (UTF-8)
};

struct StagedDllResult {
    bool ok = false;
    std::wstring stagedPath;
    DWORD win32Error = 0;
};

struct TapInjectionPathResult {
    bool ok = false;
    bool wasStaged = false;
    std::wstring dllPath;
    DWORD win32Error = 0;
};

// Returns true if the current process runs inside an MSIX package (optionally returning its install folder).
bool is_packaged_process(std::wstring* outPackagePath = nullptr);

// Default Roundly local app data directory: %LOCALAPPDATA%\Roundly
std::wstring default_roundly_data_dir();

// Default versioned TAP staging directory: %LOCALAPPDATA%\Roundly\stage
std::wstring default_stage_dir();

// Ensure a directory tree exists recursively.
bool ensure_directory_exists(const std::wstring& dirPath);

// Current Unix epoch timestamp in seconds.
int64_t current_unix_seconds() noexcept;

enum class CrashAttribution {
    Unknown = 0,
    ConfirmedRoundlyTap = 1,
    ConfirmedNonRoundly = 2
};

struct EventLogCrashCheck {
    bool querySucceeded = false;
    bool foundExplorerCrash = false;
    bool roundlyTapFaulted = false;
    std::string faultingModule;
};

// Pure conflict detector over a list of loaded module paths/names.
// Detects: ExplorerTAP.dll (TranslucentTB), windhawk, taskbar-styler, ExplorerPatcher, StartAllBack.
ConflictInfo detect_conflict_in_module_list(const std::vector<std::wstring>& modulePaths);

// Parses a rendered Windows Application Event Log XML record (Event ID 1000).
// Returns true if it represents an explorer.exe crash (matching expectedExplorerPid if non-zero)
// and writes the UTF-8 faulting module name into outFaultingModule.
bool parse_explorer_crash_event_xml(
    std::wstring_view eventXml,
    DWORD expectedExplorerPid,
    std::string& outFaultingModule);

// Returns true iff the rendered XML is an Event 1000 crash for explorer.exe
// (matching expectedExplorerPid if non-zero) whose faulting module matches RoundlyTAP*.
bool is_roundly_tap_crash_event_xml(
    std::wstring_view eventXml,
    DWORD expectedExplorerPid = 0,
    std::string* outFaultingModule = nullptr);

// Queries the Windows Application Event Log (Event ID 1000) via wevtapi.dll for recent explorer.exe crashes.
// Pages through reverse-chronological batches until the lookback boundary or a confirmed RoundlyTAP fault.
EventLogCrashCheck check_application_log_for_tap_crash(
    DWORD explorerPid,
    int64_t lookbackSeconds = 120);

// D07: pure page scanner used by check_application_log_for_tap_crash so pagination and time
// boundaries are testable without touching the live event log.
class CrashEventXmlScanner {
public:
    CrashEventXmlScanner(DWORD expectedExplorerPid, int64_t nowUnix, int64_t lookbackSeconds) noexcept;

    // Processes one rendered event XML. Returns false when scanning must stop
    // (lookback boundary reached or confirmed RoundlyTAP fault found).
    bool process(std::wstring_view eventXml, EventLogCrashCheck& result);

private:
    DWORD expectedExplorerPid_ = 0;
    int64_t nowUnix_ = 0;
    int64_t lookbackSeconds_ = 0;
};

// Live read-only scan of modules loaded in the specified explorer.exe PID.
ConflictInfo detect_explorer_conflicts(DWORD explorerPid);

// Stage a TAP DLL with a versioned unique filename in stageDir so explorer.exe never locks the original file.
StagedDllResult stage_tap_dll(
    const std::wstring& sourceDllPath,
    const std::wstring& stageDir,
    const std::wstring& versionTag = L"1.0.0",
    uint64_t uniqueNonce = 0);

// Resolves the TAP DLL path for InitializeXamlDiagnosticsEx:
// - When packaged (MSIX), returns exeDir\RoundlyTAP.dll directly so explorer.exe never hits AppData virtualization.
// - When unpackaged, copies into versioned stageDir so local rebuilds never contend with explorer.exe locks.
TapInjectionPathResult resolve_tap_injection_path(
    const std::wstring& exeDir,
    bool isPackaged,
    const std::wstring& stageDir,
    const std::wstring& versionTag = L"1.0.0");

// Best-effort cleanup of old unlocked staged DLLs, keeping keepPath and up to maxKeep newest files.
size_t cleanup_old_staged_dlls(
    const std::wstring& stageDir,
    const std::wstring& keepPath,
    size_t maxKeep = 2);

class Watchdog {
public:
    explicit Watchdog(std::wstring stateDir = default_roundly_data_dir());

    const std::wstring& state_dir() const noexcept { return stateDir_; }
    std::wstring marker_path() const;
    std::wstring crash_history_path() const;
    std::wstring safe_mode_flag_path() const;

    // Load persisted Safe Mode state and crash history; if a stale injection marker
    // is still present on startup, records a crash at nowSec.
    // Returns true when persisted recovery state was initialized successfully.
    // Query active Safe Mode via is_safe_mode().
    bool initialize(int64_t nowSec = current_unix_seconds());

    // Called right before calling InitializeXamlDiagnosticsEx.
    // Persists an injection marker on disk.
    bool mark_injection_started(DWORD explorerPid, int64_t nowSec = current_unix_seconds());

    // Called when TAP sends TapHeartbeat confirming Explorer survived injection.
    // Removes the injection marker from disk.
    bool clear_injection_marker();

    // True if injection marker currently exists on disk.
    bool has_injection_marker() const;

    // Called when explorer.exe terminates unexpectedly.
    // Uses Application Event Log attribution when known; falls back to active injection marker when Unknown.
    // Returns true if Safe Mode became (or already is) active.
    bool on_explorer_exited(
        int64_t nowSec = current_unix_seconds(),
        CrashAttribution attribution = CrashAttribution::Unknown);

    // Directly record an injection crash at nowSec (used internally and in tests).
    // Returns true if Safe Mode is active after recording.
    bool record_crash(int64_t nowSec = current_unix_seconds());

    // True if Safe Mode is currently active.
    bool is_safe_mode() const noexcept { return safeModeActive_; }

    // Exit Safe Mode, remove safe_mode.flag, injection marker, and clear crash history.
    bool reset_safe_mode();

    // Number of recent crashes within the sliding 60-second window.
    size_t recent_crash_count(int64_t nowSec = current_unix_seconds()) const;

    void set_read_only(bool readOnly) noexcept { readOnly_ = readOnly; }
    bool is_read_only() const noexcept { return readOnly_; }

private:
    void load_state();
    bool save_crash_history() const;
    bool write_safe_mode_flag() const;
    void prune_old_crashes(int64_t nowSec);

    std::wstring stateDir_;
    bool readOnly_ = false;
    bool inMemoryMarkerActive_ = false;
    bool safeModeActive_ = false;
    std::vector<int64_t> crashTimestamps_;
};

} // namespace roundly::daemon
