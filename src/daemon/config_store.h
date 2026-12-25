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
    Error
};

class ConfigStore {
public:
    explicit ConfigStore(std::wstring configPath = default_config_path());

    const std::wstring& path() const noexcept { return configPath_; }

    // Detailed load status. Missing returns default config without touching disk.
    // Error leaves any existing file untouched (byte-for-byte).
    ConfigLoadStatus load_status(RoundlyConfigSnapshot& outCfg) const;

    // Load config from disk. Returns true for Loaded/Migrated/FutureSchema, false for Missing/Error.
    // On failure, initializes outCfg with default preset 0.
    bool load(RoundlyConfigSnapshot& outCfg) const;

    // Atomically write config to disk (temp file -> FlushFileBuffers -> MoveFileExW REPLACE_EXISTING | WRITE_THROUGH).
    // When read-only (e.g. --try safe preview mode) returns true immediately without touching disk.
    bool save(const RoundlyConfigSnapshot& cfg) const;

    void set_read_only(bool readOnly) noexcept { readOnly_ = readOnly; }
    bool is_read_only() const noexcept { return readOnly_; }

private:
    std::wstring configPath_;
    bool readOnly_ = false;
};

} // namespace roundly::daemon
