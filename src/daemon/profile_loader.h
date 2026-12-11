#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace roundly::daemon {

struct OsBuildVersion {
    uint32_t build = 0;
    uint32_t ubr = 0;
};

OsBuildVersion parse_os_build_string(std::string_view text);

struct Win11ProfileEntry {
    std::string id;
    std::string displayName;
    uint32_t minBuild = 0;
    uint32_t maxBuild = 0;
    std::optional<uint32_t> minUbr;
    std::optional<uint32_t> maxUbr;
    uint32_t maxDiagConnection = 64;
    RoundlySelectorProfile wireProfile{};
};

struct Win11ProfileDatabase {
    uint32_t schemaVersion = 0;
    std::vector<Win11ProfileEntry> profiles;
};

bool load_profiles_from_json(std::string_view jsonText, Win11ProfileDatabase& outDb);
bool load_profiles_from_file(const std::wstring& path, Win11ProfileDatabase& outDb);
std::wstring resolve_profiles_json_path(const std::wstring& exeDir);

struct ProfileSelectionResult {
    bool matchedExactProfile = false;
    bool supported = false;
    bool observationOnly = false;
    std::string selectedProfileId;
    std::string reason;
    RoundlySelectorProfile wireProfile{};
};

ProfileSelectionResult select_profile_for_build(
    const Win11ProfileDatabase& db,
    uint32_t buildNumber,
    uint32_t ubr = 0);

RoundlySelectorProfile make_default_observation_profile();

} // namespace roundly::daemon
