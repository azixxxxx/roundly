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

class ConfigStore {
public:
    explicit ConfigStore(std::wstring configPath = default_config_path());

    const std::wstring& path() const noexcept { return configPath_; }

    // Load config from disk. If missing or malformed, initializes outCfg with default preset 0 and returns false.
    bool load(RoundlyConfigSnapshot& outCfg) const;

    // Atomically write config to disk (temp file -> FlushFileBuffers -> MoveFileExW REPLACE_EXISTING | WRITE_THROUGH).
    bool save(const RoundlyConfigSnapshot& cfg) const;

private:
    std::wstring configPath_;
};

} // namespace roundly::daemon
