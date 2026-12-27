#include "selector_engine.h"

#include <Windows.h>
#include <algorithm>
#include <cstring>
#include <cwctype>

namespace roundly::tap {

namespace {

constexpr size_t kMaxTreeDepth = 256;

std::wstring utf8_field_to_wide(const char* src, size_t maxBytes) {
    if (!src || maxBytes == 0) return {};
    size_t len = strnlen(src, maxBytes);
    if (len == 0) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, src, static_cast<int>(len), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, src, static_cast<int>(len), out.data(), needed);
    return out;
}

template <size_t N>
void copy_rule_cstr(char (&dst)[N], const char* src) noexcept {
    std::memset(dst, 0, N);
    if (!src) return;
    size_t len = std::strlen(src);
    if (len >= N) len = N - 1;
    std::memcpy(dst, src, len);
    dst[len] = '\0';
}

void add_builtin_rule(
    RoundlySelectorProfile& profile,
    TaskbarNodeRole role,
    uint32_t flags,
    const char* typePattern,
    const char* namePattern,
    const char* automationId,
    const char* ancestorType,
    const char* ancestorName) noexcept {
    if (profile.ruleCount >= kMaxProfileSelectorRules) return;
    RoundlySelectorRule& rule = profile.rules[profile.ruleCount++];
    std::memset(&rule, 0, sizeof(rule));
    rule.role = static_cast<uint32_t>(role);
    rule.flags = flags;
    copy_rule_cstr(rule.typePattern, typePattern);
    copy_rule_cstr(rule.namePattern, namePattern);
    copy_rule_cstr(rule.automationId, automationId);
    copy_rule_cstr(rule.ancestorType, ancestorType);
    copy_rule_cstr(rule.ancestorName, ancestorName);
}

std::wstring_view trim_view(std::wstring_view sv) {
    while (!sv.empty() && std::iswspace(sv.front())) sv.remove_prefix(1);
    while (!sv.empty() && std::iswspace(sv.back())) sv.remove_suffix(1);
    return sv;
}

std::wstring strip_quotes(std::wstring_view sv) {
    sv = trim_view(sv);
    if (sv.size() >= 2 &&
        ((sv.front() == L'"' && sv.back() == L'"') ||
         (sv.front() == L'\'' && sv.back() == L'\''))) {
        sv.remove_prefix(1);
        sv.remove_suffix(1);
    }
    return std::wstring(sv);
}

bool starts_with(std::wstring_view text, std::wstring_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool parse_segment_token(std::wstring_view token, CombinatorKind comb, SelectorSegment& out) {
    token = trim_view(token);
    if (token.empty()) return false;

    out = SelectorSegment{};
    out.combinatorFromPrev = comb;

    // Extract optional bracket attribute predicate: [AutomationId=...] or [AutomationId^=...]
    size_t bracketOpen = token.find(L'[');
    std::wstring_view head = token;
    if (bracketOpen != std::wstring_view::npos) {
        size_t bracketClose = token.rfind(L']');
        if (bracketClose == std::wstring_view::npos || bracketClose <= bracketOpen) {
            return false;
        }
        head = trim_view(token.substr(0, bracketOpen));
        std::wstring_view pred = trim_view(token.substr(bracketOpen + 1, bracketClose - bracketOpen - 1));

        size_t opPos = pred.find(L"^=");
        bool isPrefix = true;
        size_t opLen = 2;
        if (opPos == std::wstring_view::npos) {
            opPos = pred.find(L'=');
            isPrefix = false;
            opLen = 1;
        }
        if (opPos == std::wstring_view::npos) {
            return false;
        }

        std::wstring_view key = trim_view(pred.substr(0, opPos));
        std::wstring_view rawVal = pred.substr(opPos + opLen);
        if (key != L"AutomationId" && key != L"auto_id") {
            return false;
        }
        out.automationIdMatch = isPrefix ? AttrMatchKind::Prefix : AttrMatchKind::Exact;
        out.automationIdValue = strip_quotes(rawVal);
        // Preserve intentional trailing space in unquoted prefix like [AutomationId^=Appid: ]
        if (!rawVal.empty() && rawVal.front() != L'"' && rawVal.front() != L'\'') {
            // Trim only leading whitespace after '='; keep trailing space if user explicitly wrote "Appid: "
            while (!rawVal.empty() && rawVal.front() == L'\t') rawVal.remove_prefix(1);
            out.automationIdValue = std::wstring(rawVal);
        }
    }

    // Parse optional Type#Name in head
    size_t hashPos = head.find(L'#');
    if (hashPos != std::wstring_view::npos) {
        out.typePattern = std::wstring(trim_view(head.substr(0, hashPos)));
        out.namePattern = std::wstring(trim_view(head.substr(hashPos + 1)));
        if (out.namePattern.empty()) return false;
    } else {
        out.typePattern = std::wstring(head);
    }

    // Segment must constrain at least one of type, name, or AutomationId (or be '*')
    if (out.typePattern.empty() && out.namePattern.empty() &&
        out.automationIdMatch == AttrMatchKind::None) {
        return false;
    }
    return true;
}

bool match_recursive(
    const XamlNodeInfo& node,
    const XamlTreeIndex& tree,
    const std::vector<SelectorSegment>& segments,
    size_t segIndex,
    size_t depth) {
    if (depth > kMaxTreeDepth) return false;
    if (!SelectorEngine::matches_segment(node, segments[segIndex])) {
        return false;
    }
    if (segIndex == 0) {
        return true;
    }

    const CombinatorKind comb = segments[segIndex].combinatorFromPrev;
    if (comb == CombinatorKind::Child) {
        uint64_t parentHandle = tree.logical_parent(node.handle, true);
        if (parentHandle == 0) return false;
        const XamlNodeInfo* parentNode = tree.find(parentHandle);
        if (!parentNode) return false;
        return match_recursive(*parentNode, tree, segments, segIndex - 1, depth + 1);
    }

    // Descendant combinator: walk all ancestors
    uint64_t cur = node.parentHandle;
    size_t steps = 0;
    while (cur != 0 && steps < kMaxTreeDepth) {
        const XamlNodeInfo* anc = tree.find(cur);
        if (!anc) break;
        if (match_recursive(*anc, tree, segments, segIndex - 1, depth + 1)) {
            return true;
        }
        if (anc->parentHandle == cur) break;
        cur = anc->parentHandle;
        ++steps;
    }
    return false;
}

bool has_ancestor_matching(const XamlNodeInfo& node, const XamlTreeIndex& tree, std::wstring_view typePattern, std::wstring_view namePattern = L"") {
    uint64_t cur = node.parentHandle;
    size_t steps = 0;
    while (cur != 0 && steps < kMaxTreeDepth) {
        const XamlNodeInfo* anc = tree.find(cur);
        if (!anc) break;
        bool typeOk = typePattern.empty() || SelectorEngine::type_matches(anc->type, typePattern);
        bool nameOk = namePattern.empty() || anc->name == namePattern;
        if (typeOk && nameOk) return true;
        if (anc->parentHandle == cur) break;
        cur = anc->parentHandle;
        ++steps;
    }
    return false;
}

bool matches_selector_rule(const XamlNodeInfo& node, const XamlTreeIndex& tree, const RoundlySelectorRule& rule) {
    const std::wstring typePat = utf8_field_to_wide(rule.typePattern, sizeof(rule.typePattern));
    const std::wstring namePat = utf8_field_to_wide(rule.namePattern, sizeof(rule.namePattern));
    const std::wstring autoId  = utf8_field_to_wide(rule.automationId, sizeof(rule.automationId));
    const std::wstring ancType = utf8_field_to_wide(rule.ancestorType, sizeof(rule.ancestorType));
    const std::wstring ancName = utf8_field_to_wide(rule.ancestorName, sizeof(rule.ancestorName));

    const bool hasType = !typePat.empty();
    const bool hasName = !namePat.empty();
    const bool hasAuto = !autoId.empty();
    const bool hasAnc  = !ancType.empty() || !ancName.empty();
    if (!hasType && !hasName && !hasAuto && !hasAnc) {
        return false;
    }

    const bool typeOk = hasType && SelectorEngine::type_matches(node.type, typePat);
    const bool nameOk = hasName && (node.name == namePat);
    const bool autoPrefix = (rule.flags & kSelectorRuleFlagAutoIdPrefix) != 0;
    const bool autoOk = hasAuto && (autoPrefix ? starts_with(node.automationId, autoId) : (node.automationId == autoId));

    if ((rule.flags & kSelectorRuleFlagAutoIdOrAncestor) != 0) {
        if (hasType && !typeOk) return false;
        if (hasName && !nameOk) return false;
        const bool ancOk = hasAnc && has_ancestor_matching(node, tree, ancType, ancName);
        return (hasAuto && autoOk) || (hasAnc && ancOk);
    }

    if ((rule.flags & kSelectorRuleFlagTypeOrName) != 0) {
        const bool identityOk = (hasType && typeOk) || (hasName && nameOk) || (hasAuto && autoOk);
        if (!identityOk) return false;
        if (hasAnc && !has_ancestor_matching(node, tree, ancType, ancName)) return false;
        return true;
    }

    if ((rule.flags & kSelectorRuleFlagNameOrAutoId) != 0) {
        if (hasType && !typeOk) return false;
        const bool idOk = (hasName && nameOk) || (hasAuto && autoOk);
        if (!idOk) return false;
        if (hasAnc && !has_ancestor_matching(node, tree, ancType, ancName)) return false;
        return true;
    }

    // Strict logical AND across all specified fields
    if (hasType && !typeOk) return false;
    if (hasName && !nameOk) return false;
    if (hasAuto && !autoOk) return false;
    if (hasAnc && !has_ancestor_matching(node, tree, ancType, ancName)) return false;
    return true;
}

} // namespace

void XamlTreeIndex::upsert(XamlNodeInfo node) {
    m_nodes[node.handle] = std::move(node);
}

void XamlTreeIndex::remove(uint64_t handle) {
    m_nodes.erase(handle);
}

void XamlTreeIndex::clear() {
    m_nodes.clear();
}

const XamlNodeInfo* XamlTreeIndex::find(uint64_t handle) const {
    auto it = m_nodes.find(handle);
    return (it != m_nodes.end()) ? &it->second : nullptr;
}

uint64_t XamlTreeIndex::logical_parent(uint64_t handle, bool skipWrappers) const {
    const XamlNodeInfo* node = find(handle);
    if (!node) return 0;

    uint64_t cur = node->parentHandle;
    size_t steps = 0;
    while (cur != 0 && steps < kMaxTreeDepth) {
        const XamlNodeInfo* parent = find(cur);
        if (!parent) return 0;
        if (!skipWrappers || !SelectorEngine::is_transparent_wrapper(parent->type)) {
            return parent->handle;
        }
        if (parent->parentHandle == cur) return 0;
        cur = parent->parentHandle;
        ++steps;
    }
    return 0;
}

uint64_t XamlTreeIndex::root_handle(uint64_t handle) const {
    const XamlNodeInfo* node = find(handle);
    if (!node) return 0;

    uint64_t cur = node->handle;
    size_t steps = 0;
    while (steps < kMaxTreeDepth) {
        const XamlNodeInfo* curNode = find(cur);
        if (!curNode) break;
        if (curNode->parentHandle == 0 || curNode->parentHandle == cur) {
            return curNode->handle;
        }
        const XamlNodeInfo* parentNode = find(curNode->parentHandle);
        if (!parentNode) {
            return curNode->handle;
        }
        cur = parentNode->handle;
        ++steps;
    }
    return cur;
}

std::vector<uint64_t> XamlTreeIndex::ancestor_handles(uint64_t handle, bool skipWrappers) const {
    std::vector<uint64_t> out;
    const XamlNodeInfo* node = find(handle);
    if (!node) return out;

    uint64_t cur = node->parentHandle;
    size_t steps = 0;
    while (cur != 0 && steps < kMaxTreeDepth) {
        const XamlNodeInfo* parent = find(cur);
        if (!parent) break;
        if (!skipWrappers || !SelectorEngine::is_transparent_wrapper(parent->type)) {
            out.push_back(parent->handle);
        }
        if (parent->parentHandle == cur) break;
        cur = parent->parentHandle;
        ++steps;
    }
    return out;
}

std::vector<uint64_t> XamlTreeIndex::descendant_handles(uint64_t rootHandle) const {
    std::vector<uint64_t> out;
    if (rootHandle == 0 || m_nodes.empty()) return out;

    for (const auto& [h, node] : m_nodes) {
        if (h == 0 || h == rootHandle) continue;
        std::unordered_set<uint64_t> visited;
        uint64_t cur = node.parentHandle;
        size_t steps = 0;
        while (cur != 0 && steps < kMaxTreeDepth) {
            if (cur == rootHandle) {
                out.push_back(h);
                break;
            }
            if (!visited.insert(cur).second) break;
            const XamlNodeInfo* anc = find(cur);
            if (!anc || anc->parentHandle == cur) break;
            cur = anc->parentHandle;
            ++steps;
        }
    }
    return out;
}

bool SelectorEngine::is_transparent_wrapper(std::wstring_view type) {
    std::wstring_view shortName = short_type_name(type);
    return shortName == L"RootScrollViewer" || shortName == L"ScrollContentPresenter";
}

std::wstring_view SelectorEngine::short_type_name(std::wstring_view fullType) {
    size_t dot = fullType.rfind(L'.');
    if (dot == std::wstring_view::npos) return fullType;
    return fullType.substr(dot + 1);
}

bool SelectorEngine::type_matches(std::wstring_view actualType, std::wstring_view pattern) {
    if (pattern.empty() || pattern == L"*") return true;
    if (actualType == pattern) return true;
    // If pattern has no namespace dot, match against short class name.
    if (pattern.find(L'.') == std::wstring_view::npos) {
        return short_type_name(actualType) == pattern;
    }
    return false;
}

ParsedSelector SelectorEngine::parse(std::wstring_view selector) {
    ParsedSelector result{};
    selector = trim_view(selector);
    if (selector.empty()) return result;

    size_t pos = 0;
    const size_t n = selector.size();
    CombinatorKind nextComb = CombinatorKind::None;

    while (pos < n) {
        while (pos < n && std::iswspace(selector[pos])) ++pos;
        if (pos >= n) break;

        if (!result.segments.empty()) {
            if (selector[pos] == L'>') {
                if (pos + 1 < n && selector[pos + 1] == L'>') {
                    nextComb = CombinatorKind::Descendant;
                    pos += 2;
                } else {
                    nextComb = CombinatorKind::Child;
                    pos += 1;
                }
                while (pos < n && std::iswspace(selector[pos])) ++pos;
                if (pos >= n) return ParsedSelector{}; // Trailing combinator
            } else if (nextComb == CombinatorKind::None) {
                nextComb = CombinatorKind::Descendant;
            }
        }

        // Read one segment token, keeping [...] intact even if it contains spaces or '>'
        size_t start = pos;
        int bracketDepth = 0;
        while (pos < n) {
            wchar_t ch = selector[pos];
            if (ch == L'[') {
                ++bracketDepth;
            } else if (ch == L']') {
                if (bracketDepth > 0) --bracketDepth;
            } else if (bracketDepth == 0 && (std::iswspace(ch) || ch == L'>')) {
                break;
            }
            ++pos;
        }
        if (bracketDepth != 0) return ParsedSelector{};

        std::wstring_view token = selector.substr(start, pos - start);
        SelectorSegment seg{};
        if (!parse_segment_token(token, nextComb, seg)) {
            return ParsedSelector{};
        }
        result.segments.push_back(std::move(seg));
        nextComb = CombinatorKind::None;
    }

    result.valid = !result.segments.empty();
    return result;
}

bool SelectorEngine::matches_segment(const XamlNodeInfo& node, const SelectorSegment& segment) {
    if (!segment.typePattern.empty() && !type_matches(node.type, segment.typePattern)) {
        return false;
    }
    if (!segment.namePattern.empty() && node.name != segment.namePattern) {
        return false;
    }
    if (segment.automationIdMatch == AttrMatchKind::Exact) {
        if (node.automationId != segment.automationIdValue) return false;
    } else if (segment.automationIdMatch == AttrMatchKind::Prefix) {
        if (!starts_with(node.automationId, segment.automationIdValue)) return false;
    }
    return true;
}

bool SelectorEngine::matches(const XamlNodeInfo& node, const XamlTreeIndex& tree, const ParsedSelector& selector) {
    if (!selector.valid || selector.segments.empty()) return false;
    return match_recursive(node, tree, selector.segments, selector.segments.size() - 1, 0);
}

bool SelectorEngine::matches(const XamlNodeInfo& node, const XamlTreeIndex& tree, std::wstring_view selector) {
    ParsedSelector parsed = parse(selector);
    if (!parsed.valid) return false;
    return matches(node, tree, parsed);
}

uint32_t SelectorEngine::role_to_health_bit(TaskbarNodeRole role) noexcept {
    switch (role) {
        case TaskbarNodeRole::TaskbarFrame:             return kRoleBitTaskbarFrame;
        case TaskbarNodeRole::BackgroundControl:        return kRoleBitBackgroundControl;
        case TaskbarNodeRole::BackgroundFill:           return kRoleBitBackgroundFill;
        case TaskbarNodeRole::ItemsRepeater:            return kRoleBitItemsRepeater;
        case TaskbarNodeRole::RootGrid:                 return kRoleBitRootGrid;
        case TaskbarNodeRole::BackgroundStroke:         return kRoleBitBackgroundStroke;
        case TaskbarNodeRole::ScreenEdgeStroke:         return kRoleBitScreenEdgeStroke;
        case TaskbarNodeRole::Gripper:                  return kRoleBitGripper;
        case TaskbarNodeRole::StartButton:              return kRoleBitStartButton;
        case TaskbarNodeRole::SearchOrSystemButton:     return kRoleBitSearchButton;
        case TaskbarNodeRole::AppButton:                return kRoleBitAppButton;
        case TaskbarNodeRole::SystemTrayFrame:          return kRoleBitSystemTrayFrame;
        case TaskbarNodeRole::ControlCenterButton:      return kRoleBitControlCenter;
        case TaskbarNodeRole::NotificationCenterButton: return kRoleBitNotificationCenter;
        case TaskbarNodeRole::TrayChevronButton:        return kRoleBitTrayChevron;
        case TaskbarNodeRole::OverflowRoot:             return kRoleBitOverflowRoot;
        case TaskbarNodeRole::OverflowBackgroundBorder: return kRoleBitOverflowBorder;
        default:                                        return 0u;
    }
}

RoundlySelectorProfile SelectorEngine::make_builtin_default_profile() noexcept {
    RoundlySelectorProfile profile{};
    profile.protocolVersion = kProtocolVersion;
    profile.minBuild = 26100;
    profile.maxBuild = 29999;
    profile.flags = kProfileFlagAllowStyleOnHealthy;
    profile.criticalRoleMask = kCriticalRoleMask;
    profile.maxDiagConnection = 64;
    copy_rule_cstr(profile.profileId, "win11-builtin");
    copy_rule_cstr(profile.displayName, "Windows 11 Built-in Profile");

    add_builtin_rule(profile, TaskbarNodeRole::OverflowRoot, 0, "SystemTray.NotificationAreaOverflow", "", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::OverflowBackgroundBorder, 0, "Border", "OverflowFlyoutBackgroundBorder", "", "SystemTray.NotificationAreaOverflow", "");
    add_builtin_rule(profile, TaskbarNodeRole::TaskbarFrame, kSelectorRuleFlagTypeOrName, "Taskbar.TaskbarFrame", "TaskbarFrame", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::RootGrid, 0, "Grid", "RootGrid", "", "Taskbar.TaskbarFrame", "");
    add_builtin_rule(profile, TaskbarNodeRole::BackgroundControl, kSelectorRuleFlagTypeOrName, "Taskbar.TaskbarBackground", "BackgroundControl", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::BackgroundFill, 0, "Rectangle", "BackgroundFill", "", "Taskbar.TaskbarBackground", "");
    add_builtin_rule(profile, TaskbarNodeRole::BackgroundStroke, 0, "Rectangle", "BackgroundStroke", "", "Taskbar.TaskbarBackground", "");
    add_builtin_rule(profile, TaskbarNodeRole::ScreenEdgeStroke, 0, "Rectangle", "ScreenEdgeStroke", "", "Taskbar.TaskbarFrame", "");
    add_builtin_rule(profile, TaskbarNodeRole::Gripper, kSelectorRuleFlagTypeOrName, "Taskbar.Gripper", "GripperControl", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::ItemsRepeater, 0, "ItemsRepeater", "TaskbarFrameRepeater", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::StartButton, 0, "", "", "StartButton", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::StartButton, 0, "Taskbar.ExperienceToggleButton", "LaunchListButton", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::WidgetsButton, kSelectorRuleFlagTypeOrName, "Taskbar.AugmentedEntryPointButton", "", "WidgetsButton", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::SearchOrSystemButton, kSelectorRuleFlagTypeOrName, "Taskbar.SearchBoxButton", "", "SearchButton", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::SearchOrSystemButton, 0, "", "", "TaskViewButton", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::SearchOrSystemButton, 0, "", "", "ChatButton", "", "");
    add_builtin_rule(
        profile,
        TaskbarNodeRole::AppButton,
        kSelectorRuleFlagAutoIdPrefix | kSelectorRuleFlagAutoIdOrAncestor,
        "Taskbar.TaskListButton",
        "",
        "Appid:",
        "ItemsRepeater",
        "TaskbarFrameRepeater");
    add_builtin_rule(profile, TaskbarNodeRole::AppButtonBackground, 0, "Border", "BackgroundElement", "", "Taskbar.TaskListButton", "");
    add_builtin_rule(profile, TaskbarNodeRole::AppButtonBackground, 0, "Border", "BackgroundElement", "", "Taskbar.ExperienceToggleButton", "");
    add_builtin_rule(profile, TaskbarNodeRole::SystemTrayExtension, 0, "Taskbar.TaskbarExtensionElement", "", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::SystemTrayFrame, 0, "SystemTray.SystemTrayFrame", "", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::ControlCenterButton, kSelectorRuleFlagNameOrAutoId, "", "ControlCenterButton", "ControlCenterButton", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::NotificationCenterButton, kSelectorRuleFlagNameOrAutoId, "", "NotificationCenterButton", "NotificationCenterButton", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::TrayChevronButton, 0, "SystemTray.ChevronIconView", "", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::ShowDesktopButton, kSelectorRuleFlagNameOrAutoId, "", "ShowDesktopStack", "ShowDesktop", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::TrayButtonBackground, 0, "Border", "BackgroundBorder", "", "SystemTray.SystemTrayFrame", "");
    add_builtin_rule(profile, TaskbarNodeRole::RunningIndicator, 0, "Rectangle", "RunningIndicator", "", "Taskbar.TaskListButton", "");
    add_builtin_rule(profile, TaskbarNodeRole::InputIndicator, 0, "SystemTray.IconView", "", "", "SystemTray.Stack", "NonActivatableStack");
    add_builtin_rule(profile, TaskbarNodeRole::TextContent, 0, "SystemTray.DateTimeIconContent", "", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::TrayIcon, 0, "SystemTray.IconView", "", "", "", "");
    add_builtin_rule(profile, TaskbarNodeRole::TrayIcon, 0, "SystemTray.NotifyIconView", "", "", "", "");

    return profile;
}

TaskbarNodeRole SelectorEngine::classify_node_with_profile(
    const XamlNodeInfo& node,
    const XamlTreeIndex& tree,
    const RoundlySelectorProfile& profile) {
    const uint32_t count = std::min(profile.ruleCount, kMaxProfileSelectorRules);
    for (uint32_t i = 0; i < count; ++i) {
        const RoundlySelectorRule& rule = profile.rules[i];
        if (matches_selector_rule(node, tree, rule)) {
            return static_cast<TaskbarNodeRole>(rule.role);
        }
    }
    // UAC / attention flash uses an unnamed Border directly under Taskbar.TaskListButton > Grid#IconPanel.
    if (node.name.empty() && SelectorEngine::type_matches(node.type, L"Border")) {
        if (const XamlNodeInfo* p = tree.find(node.parentHandle)) {
            if (p->name == L"IconPanel" &&
                SelectorEngine::type_matches(p->type, L"Grid") &&
                has_ancestor_matching(node, tree, L"Taskbar.TaskListButton", L"")) {
                return TaskbarNodeRole::AppButtonBackground;
            }
        }
    }
    return TaskbarNodeRole::Unknown;
}

uint32_t SelectorEngine::query_current_os_build() noexcept {
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return 0u;
    auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
    if (!fn) return 0u;
    OSVERSIONINFOW osvi{};
    osvi.dwOSVersionInfoSize = sizeof(osvi);
    if (fn(&osvi) != 0) return 0u;
    return static_cast<uint32_t>(osvi.dwBuildNumber);
}

TapBuildProfileDecision SelectorEngine::select_profile_for_build(
    const std::vector<RoundlySelectorProfile>& profiles,
    uint32_t buildNumber) noexcept {
    TapBuildProfileDecision decision{};
    if (buildNumber < kMinSupportedWin11Build) {
        decision.supported = false;
        decision.observationOnly = true;
        decision.stylingAllowed = false;
        decision.profile = make_builtin_default_profile();
        decision.profile.minBuild = buildNumber;
        decision.profile.maxBuild = buildNumber;
        decision.profile.flags = kProfileFlagObservationOnly;
        copy_rule_cstr(decision.profile.profileId, "unsupported-legacy");
        copy_rule_cstr(decision.profile.displayName, "Unsupported Windows Build");
        return decision;
    }

    const RoundlySelectorProfile* best = nullptr;
    uint32_t bestSpan = UINT32_MAX;
    for (const auto& p : profiles) {
        if (p.minBuild == 0u || p.maxBuild < p.minBuild || p.maxBuild < kMinSupportedWin11Build) {
            continue;
        }
        if (buildNumber >= p.minBuild && buildNumber <= p.maxBuild) {
            const uint32_t span = p.maxBuild - p.minBuild;
            if (!best || span < bestSpan) {
                best = &p;
                bestSpan = span;
            }
        }
    }

    if (best) {
        decision.supported = true;
        decision.profile = *best;
        decision.observationOnly = (best->flags & kProfileFlagObservationOnly) != 0u;
        decision.stylingAllowed = !decision.observationOnly ||
            ((best->flags & kProfileFlagAllowStyleOnHealthy) != 0u);
        return decision;
    }

    decision.supported = true;
    decision.observationOnly = true;
    decision.stylingAllowed = false;
    decision.profile = make_builtin_default_profile();
    decision.profile.minBuild = buildNumber;
    decision.profile.maxBuild = buildNumber;
    decision.profile.flags = kProfileFlagObservationOnly | kProfileFlagAllowStyleOnHealthy;
    copy_rule_cstr(decision.profile.profileId, "win11-unknown-observe");
    copy_rule_cstr(decision.profile.displayName, "Windows 11 Unknown Build (Observe)");
    return decision;
}

RoundlyRoleHealthPayload SelectorEngine::compute_role_health(
    const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& roleHandles,
    size_t totalNodes,
    const RoundlySelectorProfile& profile) noexcept {
    RoundlyRoleHealthPayload payload{};
    payload.protocolVersion = kProtocolVersion;
    payload.criticalRoleMask = profile.criticalRoleMask ? profile.criticalRoleMask : kCriticalRoleMask;
    payload.totalNodesSeen = static_cast<uint32_t>(totalNodes);

    uint32_t foundMask = 0u;
    for (const auto& [role, handles] : roleHandles) {
        if (!handles.empty()) {
            foundMask |= role_to_health_bit(role);
        }
    }
    payload.foundRoleMask = foundMask;

    // Hard-block builds below Windows 11 24H2 (26100) regardless of profile flags.
    const bool buildBlocked =
        (profile.maxBuild != 0u && profile.maxBuild < kMinSupportedWin11Build) ||
        (profile.minBuild != 0u && profile.minBuild < kMinSupportedWin11Build &&
         profile.maxBuild < kMinSupportedWin11Build);

    const bool allCritical = (foundMask & payload.criticalRoleMask) == payload.criticalRoleMask;
    const bool observe = (profile.flags & kProfileFlagObservationOnly) != 0;
    const bool allowOnHealthy = (profile.flags & kProfileFlagAllowStyleOnHealthy) != 0;
    const bool blockedByObserve = observe && !allowOnHealthy;

    payload.observationOnly = (observe || buildBlocked) ? 1u : 0u;
    // Enforce critical role health on ALL builds (including 26100..29999), not only observationOnly.
    payload.stylingAllowed = (!buildBlocked && !blockedByObserve && allCritical) ? 1u : 0u;

    copy_rule_cstr(payload.profileId, profile.profileId);
    return payload;
}

RoundlyRoleHealthPayload SelectorEngine::compute_role_health(
    const std::unordered_map<TaskbarNodeRole, std::unordered_set<uint64_t>>& roleHandles,
    size_t totalNodes,
    const RoundlySelectorProfile& profile,
    bool isSecondary) noexcept {
    RoundlySelectorProfile effective = profile;
    const uint32_t baseMask = effective.criticalRoleMask ? effective.criticalRoleMask : kCriticalRoleMask;
    effective.criticalRoleMask = isSecondary
        ? baseMask
        : (baseMask | kRoleBitStartButton | kRoleBitSystemTrayFrame);
    return compute_role_health(roleHandles, totalNodes, effective);
}

SelectorEngine::RootRoleMap SelectorEngine::group_roles_by_root(
    const XamlTreeIndex& tree,
    const std::unordered_map<uint64_t, TaskbarNodeRole>& handleRoles) {
    RootRoleMap grouped;
    for (const auto& [handle, role] : handleRoles) {
        if (role == TaskbarNodeRole::Unknown) continue;
        const uint64_t root = tree.root_handle(handle);
        if (root == 0) continue;
        grouped[root][role].insert(handle);
    }
    return grouped;
}

TaskbarNodeRole SelectorEngine::classify_node(const XamlNodeInfo& node, const XamlTreeIndex& tree) {
    static const RoundlySelectorProfile kDefaultProfile = make_builtin_default_profile();
    return classify_node_with_profile(node, tree, kDefaultProfile);
}

} // namespace roundly::tap
