#pragma once

#include "roundly_types.h"

#include <string>

namespace roundly::daemon {

// Default config path: %LOCALAPPDATA%\Roundly\config.json
std::wstring default_config_path();

// Serialize RoundlyConfigSnapshot to UTF-8 JSON (locale-independent).
std::string serialize_config_to_json(const RoundlyConfigSnapshot& cfg);

// Parse UTF-8 JSON into RoundlyConfigSnapshot.
// On failure, returns false and populates outCfg with default preset 0.
bool deserialize_config_from_json(const std::string& jsonText, RoundlyConfigSnapshot& outCfg);

// Outcome of loading config.json. Missing, corrupt/unreadable, and migration
// failures are distinct so callers never overwrite an existing file with defaults.
enum class ConfigLoadStatus {
    Loaded,
    Migrated,
    FutureSchema,
    Missing,
    Error,
    Recovered
};

class ConfigStore {
public:
    explicit ConfigStore(std::wstring configPath = default_config_path());

    const std::wstring& path() const noexcept { return configPath_; }

    // Detailed load status. Missing returns default config without touching disk.
    // 0-byte or oversized (> 4 MiB) files are quarantined and recovered from the
    // latest valid .bak file when writable; non-empty unparseable JSON returns Error
    // without mutating disk (use load_or_recover() to quarantine unparseable JSON too).
    ConfigLoadStatus load_status(RoundlyConfigSnapshot& outCfg) const;

    // Startup recovery load: cleans orphaned temp files, quarantines 0-byte, > 4 MiB,
    // or unparseable JSON files to <path>.corrupt.<timestamp>, attempts automatic
    // recovery from the latest valid .bak* file, or falls back cleanly to defaults.
    ConfigLoadStatus load_or_recover(
        RoundlyConfigSnapshot& outCfg,
        std::wstring* outQuarantinedPath = nullptr) const;

    // Load config from disk. Returns true for Loaded/Migrated/FutureSchema/Recovered,
    // false for Missing/Error. On failure, initializes outCfg with default preset 0.
    bool load(RoundlyConfigSnapshot& outCfg) const;

    // Atomically write config to disk (temp file -> FlushFileBuffers -> MoveFileExW
    // REPLACE_EXISTING | WRITE_THROUGH with transient retry). Never permanently blocked
    // by a prior 0-byte, oversized, or corrupt config.json on disk.
    // When read-only (e.g. --try safe preview mode) returns true immediately without touching disk.
    bool save(const RoundlyConfigSnapshot& cfg) const;

    // Best-effort cleanup of orphaned <filename>.tmp.* files left by interrupted writes.
    // Returns the number of orphaned temp files removed.
    size_t cleanup_orphaned_temp_files() const;

    void set_read_only(bool readOnly) noexcept { readOnly_ = readOnly; }
    bool is_read_only() const noexcept { return readOnly_; }

private:
    std::wstring configPath_;
    bool readOnly_ = false;
};

} // namespace roundly::daemon
