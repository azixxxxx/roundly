#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace roundly::tap {

using roundly::TaskbarNodeRole;

inline constexpr uint32_t kMinSupportedWin11Build = 26100u;

inline constexpr uint32_t kPrimaryCriticalRoleMask =
    kCriticalRoleMask |
    kRoleBitStartButton |
    kRoleBitSystemTrayFrame;

struct TapBuildProfileDecision {
    bool supported = false;
    bool observationOnly = true;
    bool stylingAllowed = false;
    RoundlySelectorProfile profile{};
};

struct XamlNodeInfo {
    uint64_t handle = 0;
    uint64_t parentHandle = 0;
    std::wstring type;
    std::wstring name;
    std::wstring automationId;
    std::wstring automationName;
    bool visible = true;
};

enum class CombinatorKind : uint8_t {
    None = 0,       // First segment in selector
    Child = 1,      // '>' direct logical child (skipping transparent wrappers)
    Descendant = 2  // whitespace / '>>' any ancestor
};

enum class AttrMatchKind : uint8_t {
    None = 0,
    Exact = 1,
    Prefix = 2
};

struct SelectorSegment {
    CombinatorKind combinatorFromPrev = CombinatorKind::None;
    std::wstring typePattern;          // Empty or "*" matches any type; matches full or short type name
    std::wstring namePattern;          // Exact x:Name match if non-empty
    AttrMatchKind automationIdMatch = AttrMatchKind::None;
    std::wstring automationIdValue;
};

struct ParsedSelector {
    std::vector<SelectorSegment> segments;
    bool valid = false;
};

struct CompiledSelectorRule {
    TaskbarNodeRole role = TaskbarNodeRole::Unknown;
    uint32_t flags = 0u;
    std::wstring typePattern;
    std::wstring namePattern;
    std::wstring automationId;
    std::wstring ancestorType;
    std::wstring ancestorName;
    bool hasType = false;
    bool hasName = false;
    bool hasAuto = false;
    bool hasAnc = false;
};

struct CompiledSelectorProfile {
    std::vector<CompiledSelectorRule> rules;
};

class XamlTreeIndex {
public:
    void upsert(XamlNodeInfo node);
    void remove(uint64_t handle);
    void clear();

    const XamlNodeInfo* find(uint64_t handle) const;
    size_t size() const noexcept { return m_nodes.size(); }

    // Returns parent handle skipping transparent wrappers when skipWrappers is true.
    uint64_t logical_parent(uint64_t handle, bool skipWrappers = true) const;

    // Returns the top-most ancestor handle in the index (stopping cleanly on missing parent or cycle).
    uint64_t root_handle(uint64_t handle) const;

    // Collects handles from immediate parent upward (nearest first).
    std::vector<uint64_t> ancestor_handles(uint64_t handle, bool skipWrappers = false) const;

    // Collects all indexed descendant handles under rootHandle (cycle-guarded, excludes rootHandle).
    std::vector<uint64_t> descendant_handles(uint64_t rootHandle) const;

    const std::unordered_map<uint64_t, XamlNodeInfo>& nodes() const noexcept { return m_nodes; }

private:
    std::unordered_map<uint64_t, XamlNodeInfo> m_nodes;
    std::unordered_map<uint64_t, std::unordered_set<uint64_t>> m_childrenByParent;
};

class SelectorEngine {
public:
    // Wrappers inserted by XAML Island hosts that should be skipped for '>' child matching.
    static bool is_transparent_wrapper(std::wstring_view type);

    // Extracts the short class name after the final '.' (e.g., "Windows.UI.Xaml.Controls.Grid" -> "Grid").
    static std::wstring_view short_type_name(std::wstring_view fullType);

    // Matches either full type name or short class name (or "*").
    static bool type_matches(std::wstring_view actualType, std::wstring_view pattern);

    // Parses selector syntax:
    //   Segment := [Type][#Name][[AutomationId=Val] | [AutomationId^=Prefix]]
    //   Chain   := Segment ( ('>' | '>>' | whitespace) Segment )*
    static ParsedSelector parse(std::wstring_view selector);

    static bool matches_segment(const XamlNodeInfo& node, const SelectorSegment& segment);
    static bool matches(const XamlNodeInfo& node, const XamlTreeIndex& tree, const ParsedSelector& selector);
    static bool matches(const XamlNodeInfo& node, const XamlTreeIndex& tree, std::wstring_view selector);

    // Classifies a XAML visual tree node using the built-in Windows 11 profile.
    static TaskbarNodeRole classify_node(const XamlNodeInfo& node, const XamlTreeIndex& tree);

    // Maps TaskbarNodeRole to kRoleBit* mask used by RoundlyRoleHealthPayload.
    static uint32_t role_to_health_bit(TaskbarNodeRole role) noexcept;

    // Built-in fallback Windows 11 selector profile (used until daemon pushes SetSelectorProfile).
    static RoundlySelectorProfile make_builtin_default_profile() noexcept;

    // Queries the real OS build number via RtlGetVersion (0 on failure).
    static uint32_t query_current_os_build() noexcept;

    static constexpr bool is_build_supported(uint32_t buildNumber) noexcept {
        return buildNumber >= kMinSupportedWin11Build;
    }

    // Selects a profile for buildNumber with a hard refusal (< 26100) even when profiles is empty.
    static TapBuildProfileDecision select_profile_for_build(
        const std::vector<RoundlySelectorProfile>& profiles,
        uint32_t buildNumber) noexcept;

    // Precompiles UTF-8 selector profile rules into std::wstring once when loading a profile
    // so hot-path node classification performs zero MultiByteToWideChar conversions.
    static CompiledSelectorProfile compile_profile(const RoundlySelectorProfile& profile);

    // Classifies a XAML node using a precompiled selector profile.
    static TaskbarNodeRole classify_node_with_compiled_profile(
        const XamlNodeInfo& node,
        const XamlTreeIndex& tree,
        const CompiledSelectorProfile& compiled);

    // Classifies a XAML node using an explicit selector profile received from the daemon.
    static TaskbarNodeRole classify_node_with_profile(
        const XamlNodeInfo& node,
        const XamlTreeIndex& tree,
        const RoundlySelectorProfile& profile);

    // Computes role coverage and whether styling is permitted under profile flags.
    static RoundlyRoleHealthPayload compute_role_health(
        const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& roleHandles,
        size_t totalNodes,
        const RoundlySelectorProfile& profile) noexcept;

    // Primary/secondary-aware overload: primary taskbar additionally requires StartButton and
    // SystemTrayFrame, while secondary taskbars legitimately omit them.
    static RoundlyRoleHealthPayload compute_role_health(
        const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& roleHandles,
        size_t totalNodes,
        const RoundlySelectorProfile& profile,
        bool isSecondary) noexcept;

    using RootRoleMap = std::unordered_map<uint64_t, std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>>;

    // Groups classified handles by their XAML island root handle (fixes D2/D3 multi-monitor isolation).
    static RootRoleMap group_roles_by_root(
        const XamlTreeIndex& tree,
        const std::unordered_map<uint64_t, TaskbarNodeRole>& handleRoles);
};

} // namespace roundly::tap
