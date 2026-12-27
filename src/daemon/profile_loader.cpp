#include "profile_loader.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <variant>

namespace roundly::daemon {

namespace {

struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue, std::less<>>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data;

    bool is_object() const noexcept { return std::holds_alternative<JsonObject>(data); }
    bool is_array() const noexcept { return std::holds_alternative<JsonArray>(data); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(data); }
    bool is_number() const noexcept { return std::holds_alternative<double>(data); }

    const JsonObject* as_object() const noexcept { return std::get_if<JsonObject>(&data); }
    const JsonArray* as_array() const noexcept { return std::get_if<JsonArray>(&data); }
    const std::string* as_string() const noexcept { return std::get_if<std::string>(&data); }
    std::optional<double> as_number() const noexcept {
        if (const auto* d = std::get_if<double>(&data)) return *d;
        return std::nullopt;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == src_.size();
    }

private:
    static constexpr int kMaxDepth = 32;

    void skip_ws() {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth) return false;
        skip_ws();
        if (pos_ >= src_.size()) return false;
        char c = src_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out.data = std::move(s);
            return true;
        }
        if (c == 't') {
            if (src_.substr(pos_, 4) != "true") return false;
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (c == 'f') {
            if (src_.substr(pos_, 5) != "false") return false;
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (c == 'n') {
            if (src_.substr(pos_, 4) != "null") return false;
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            double v = 0.0;
            const char* begin = src_.data() + pos_;
            const char* end = src_.data() + src_.size();
            auto [ptr, ec] = std::from_chars(begin, end, v);
            if (ec != std::errc() || ptr == begin) return false;
            pos_ = static_cast<size_t>(ptr - src_.data());
            out.data = v;
            return true;
        }
        return false;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) return false;
                        uint32_t cp = 0;
                        auto [ptr, ec] = std::from_chars(src_.data() + pos_, src_.data() + pos_ + 4, cp, 16);
                        if (ec != std::errc() || ptr != src_.data() + pos_ + 4) return false;
                        pos_ += 4;
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_array(JsonValue& out, int depth) {
        if (pos_ >= src_.size() || src_[pos_] != '[') return false;
        ++pos_;
        JsonArray arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parse_value(elem, depth)) return false;
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
    }

    bool parse_object(JsonValue& out, int depth) {
        if (pos_ >= src_.size() || src_[pos_] != '{') return false;
        ++pos_;
        JsonObject obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }
        while (true) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return false;
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            obj.insert_or_assign(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
    }

    std::string_view src_;
    size_t pos_ = 0;
};

template <size_t N>
void copy_cstr(char (&dst)[N], std::string_view src) noexcept {
    std::memset(dst, 0, N);
    if (src.empty() || N <= 1) return;
    const size_t n = std::min(src.size(), N - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

const JsonValue* get_field(const JsonObject* obj, std::string_view key) {
    if (!obj) return nullptr;
    auto it = obj->find(key);
    return (it != obj->end()) ? &it->second : nullptr;
}

std::string get_string_field(const JsonObject* obj, std::string_view key, std::string_view fallback = {}) {
    const JsonValue* v = get_field(obj, key);
    if (v) {
        if (const auto* s = v->as_string()) {
            return *s;
        }
    }
    return std::string(fallback);
}

std::optional<uint32_t> get_u32_field(const JsonObject* obj, std::string_view key) {
    const JsonValue* v = get_field(obj, key);
    if (!v) return std::nullopt;
    auto num = v->as_number();
    if (!num.has_value() || !std::isfinite(*num) || std::floor(*num) != *num ||
        *num < 0.0 || *num > static_cast<double>(std::numeric_limits<uint32_t>::max())) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(*num);
}

const JsonObject* get_object_field(const JsonObject* obj, std::string_view key) {
    const JsonValue* v = get_field(obj, key);
    return v ? v->as_object() : nullptr;
}

bool validate_selector_fields(const JsonObject* selectors) {
    if (!selectors || selectors->empty()) return false;
    bool recognized = false;
    for (const auto& [name, value] : *selectors) {
        if (name == "systemTrayStacks") {
            const auto* stacks = value.as_array();
            if (!stacks) return false;
            for (const auto& item : *stacks) {
                if (!item.as_string() || item.as_string()->empty()) return false;
            }
            recognized = true;
            continue;
        }
        const auto* object = value.as_object();
        if (!object) return false;
        if (name == "xamlHost" || name == "trayOverflow" || name == "taskbarFrame" ||
            name == "rootGrid" || name == "backgroundControl" || name == "backgroundFill" ||
            name == "backgroundStroke" || name == "screenEdgeStroke" || name == "gripperControl" ||
            name == "itemsRepeater" || name == "startButton" || name == "searchButton" ||
            name == "taskListButton" || name == "systemTrayFrame" || name == "controlCenterButton" ||
            name == "notificationCenterButton" || name == "chevronIconView") {
            recognized = true;
        }
        for (const auto& [field, fieldValue] : *object) {
            const auto* text = fieldValue.as_string();
            if (!text || text->empty()) return false;
            size_t limit = 96;
            if (field == "name" || field == "panelName" || field == "gridName" ||
                field == "backgroundElement" || field == "backgroundBorder" ||
                field == "runningIndicator" || field == "iconElement" ||
                field == "uacFlashBorder" || field == "automationId" ||
                field == "itemAutomationId") {
                limit = 64;
            }
            if (text->size() >= limit) return false;
            (void)field;
        }
    }
    return recognized;
}

bool validate_optional_capabilities(const JsonObject* entry) {
    if (get_field(entry, "compositionCapabilities") && !get_object_field(entry, "compositionCapabilities")) {
        return false;
    }
    if (const auto* caps = get_object_field(entry, "compositionCapabilities")) {
        for (const auto& [name, value] : *caps) {
            (void)name;
            if (!std::holds_alternative<bool>(value.data)) return false;
        }
    }
    return true;
}

std::string normalize_xaml_type(std::string_view typeName) {
    constexpr std::string_view kShortPrefixes[] = {
        "Windows.UI.Xaml.Controls.",
        "Windows.UI.Xaml.Shapes.",
        "Microsoft.UI.Xaml.Controls.",
        "Microsoft.UI.Xaml.Shapes."
    };
    for (std::string_view prefix : kShortPrefixes) {
        if (typeName.size() > prefix.size() && typeName.substr(0, prefix.size()) == prefix) {
            return std::string(typeName.substr(prefix.size()));
        }
    }
    return std::string(typeName);
}

void push_rule(
    RoundlySelectorProfile& profile,
    TaskbarNodeRole role,
    uint32_t flags,
    std::string_view typePattern,
    std::string_view namePattern,
    std::string_view automationId,
    std::string_view ancestorType,
    std::string_view ancestorName) {
    if (profile.ruleCount >= kMaxProfileSelectorRules) {
        return;
    }
    RoundlySelectorRule& rule = profile.rules[profile.ruleCount++];
    std::memset(&rule, 0, sizeof(rule));
    rule.role = static_cast<uint32_t>(role);
    rule.flags = flags;
    copy_cstr(rule.typePattern, normalize_xaml_type(typePattern));
    copy_cstr(rule.namePattern, namePattern);
    copy_cstr(rule.automationId, automationId);
    copy_cstr(rule.ancestorType, normalize_xaml_type(ancestorType));
    copy_cstr(rule.ancestorName, ancestorName);
}

void populate_rules_from_selectors(const JsonObject* selectors, RoundlySelectorProfile& profile) {
    profile.ruleCount = 0;
    std::memset(profile.rules, 0, sizeof(profile.rules));

    const JsonObject* trayOverflow   = get_object_field(selectors, "trayOverflow");
    const JsonObject* taskbarFrame   = get_object_field(selectors, "taskbarFrame");
    const JsonObject* rootGrid       = get_object_field(selectors, "rootGrid");
    const JsonObject* bgControl      = get_object_field(selectors, "backgroundControl");
    const JsonObject* bgFill         = get_object_field(selectors, "backgroundFill");
    const JsonObject* bgStroke       = get_object_field(selectors, "backgroundStroke");
    const JsonObject* edgeStroke     = get_object_field(selectors, "screenEdgeStroke");
    const JsonObject* gripper        = get_object_field(selectors, "gripperControl");
    const JsonObject* repeater       = get_object_field(selectors, "itemsRepeater");
    const JsonObject* startBtn       = get_object_field(selectors, "startButton");
    const JsonObject* searchBtn      = get_object_field(selectors, "searchButton");
    const JsonObject* taskListBtn    = get_object_field(selectors, "taskListButton");
    const JsonObject* sysTrayFrame   = get_object_field(selectors, "systemTrayFrame");
    const JsonObject* ctrlCenter     = get_object_field(selectors, "controlCenterButton");
    const JsonObject* notifCenter    = get_object_field(selectors, "notificationCenterButton");
    const JsonObject* chevronView    = get_object_field(selectors, "chevronIconView");

    const std::string overflowType = get_string_field(trayOverflow, "type", "SystemTray.NotificationAreaOverflow");
    const std::string overflowBg = get_string_field(trayOverflow, "backgroundBorder", "OverflowFlyoutBackgroundBorder");
    const std::string overflowItemType = get_string_field(trayOverflow, "itemType", "SystemTray.NotifyIconView");

    const std::string tfType = get_string_field(taskbarFrame, "type", "Taskbar.TaskbarFrame");
    const std::string tfName = get_string_field(taskbarFrame, "name", "TaskbarFrame");
    const std::string rgType = get_string_field(rootGrid, "type", "Grid");
    const std::string rgName = get_string_field(rootGrid, "name", "RootGrid");

    const std::string bgType = get_string_field(bgControl, "type", "Taskbar.TaskbarBackground");
    const std::string bgName = get_string_field(bgControl, "name", "BackgroundControl");
    const std::string fillType = get_string_field(bgFill, "type", "Rectangle");
    const std::string fillName = get_string_field(bgFill, "name", "BackgroundFill");
    const std::string strokeType = get_string_field(bgStroke, "type", "Rectangle");
    const std::string strokeName = get_string_field(bgStroke, "name", "BackgroundStroke");
    const std::string edgeType = get_string_field(edgeStroke, "type", "Rectangle");
    const std::string edgeName = get_string_field(edgeStroke, "name", "ScreenEdgeStroke");

    const std::string gripType = get_string_field(gripper, "type", "Taskbar.Gripper");
    const std::string gripName = get_string_field(gripper, "name", "GripperControl");

    const std::string repType = get_string_field(repeater, "type", "ItemsRepeater");
    const std::string repName = get_string_field(repeater, "name", "TaskbarFrameRepeater");

    const std::string startType = get_string_field(startBtn, "type", "Taskbar.ExperienceToggleButton");
    const std::string startName = get_string_field(startBtn, "name", "LaunchListButton");
    const std::string startAutoId = get_string_field(startBtn, "automationId", "StartButton");
    const std::string startBgEl = get_string_field(startBtn, "backgroundElement", "BackgroundElement");

    const std::string searchType = get_string_field(searchBtn, "type", "Taskbar.SearchBoxButton");
    const std::string searchAutoId = get_string_field(searchBtn, "automationId", "SearchButton");

    const std::string appBtnType = get_string_field(taskListBtn, "type", "Taskbar.TaskListButton");
    const std::string appBgEl = get_string_field(taskListBtn, "backgroundElement", "BackgroundElement");

    const std::string trayExtType = get_string_field(sysTrayFrame, "extensionType", "Taskbar.TaskbarExtensionElement");
    const std::string trayFrameType = get_string_field(sysTrayFrame, "type", "SystemTray.SystemTrayFrame");

    const std::string ccName = get_string_field(ctrlCenter, "name", "ControlCenterButton");
    const std::string ccAutoId = get_string_field(ctrlCenter, "automationId", "ControlCenterButton");

    const std::string ncName = get_string_field(notifCenter, "name", "NotificationCenterButton");
    const std::string ncAutoId = get_string_field(notifCenter, "automationId", "NotificationCenterButton");

    const std::string chevType = get_string_field(chevronView, "type", "SystemTray.ChevronIconView");

    std::string showDesktopStackName = "ShowDesktopStack";
    if (const JsonValue* stacksVal = get_field(selectors, "systemTrayStacks")) {
        if (const JsonArray* stacks = stacksVal->as_array()) {
            for (const auto& item : *stacks) {
                if (const auto* s = item.as_string()) {
                    if (*s == "ShowDesktopStack") {
                        showDesktopStackName = *s;
                        break;
                    }
                }
            }
        }
    }

    // 1..2: Overflow flyout root and background
    push_rule(profile, TaskbarNodeRole::OverflowRoot, 0, overflowType, "", "", "", "");
    push_rule(profile, TaskbarNodeRole::OverflowBackgroundBorder, 0, "Border", overflowBg, "", overflowType, "");

    // 3..10: Core TaskbarFrame visual tree
    push_rule(profile, TaskbarNodeRole::TaskbarFrame, kSelectorRuleFlagTypeOrName, tfType, tfName, "", "", "");
    push_rule(profile, TaskbarNodeRole::RootGrid, 0, rgType, rgName, "", tfType, "");
    push_rule(profile, TaskbarNodeRole::BackgroundControl, kSelectorRuleFlagTypeOrName, bgType, bgName, "", "", "");
    push_rule(profile, TaskbarNodeRole::BackgroundFill, 0, fillType, fillName, "", bgType, "");
    push_rule(profile, TaskbarNodeRole::BackgroundStroke, 0, strokeType, strokeName, "", bgType, "");
    push_rule(profile, TaskbarNodeRole::ScreenEdgeStroke, 0, edgeType, edgeName, "", tfType, "");
    push_rule(profile, TaskbarNodeRole::Gripper, kSelectorRuleFlagTypeOrName, gripType, gripName, "", "", "");
    push_rule(profile, TaskbarNodeRole::ItemsRepeater, 0, repType, repName, "", "", "");

    // 11..19: Taskbar repeater buttons
    push_rule(profile, TaskbarNodeRole::StartButton, 0, "", "", startAutoId, "", "");
    push_rule(profile, TaskbarNodeRole::StartButton, 0, startType, startName, "", "", "");
    push_rule(profile, TaskbarNodeRole::WidgetsButton, kSelectorRuleFlagTypeOrName, "Taskbar.AugmentedEntryPointButton", "", "WidgetsButton", "", "");
    push_rule(profile, TaskbarNodeRole::SearchOrSystemButton, kSelectorRuleFlagTypeOrName, searchType, "", searchAutoId, "", "");
    push_rule(profile, TaskbarNodeRole::SearchOrSystemButton, 0, "", "", "TaskViewButton", "", "");
    push_rule(profile, TaskbarNodeRole::SearchOrSystemButton, 0, "", "", "ChatButton", "", "");
    push_rule(
        profile,
        TaskbarNodeRole::AppButton,
        kSelectorRuleFlagAutoIdPrefix | kSelectorRuleFlagAutoIdOrAncestor,
        appBtnType,
        "",
        "Appid:",
        repType,
        repName);
    push_rule(profile, TaskbarNodeRole::AppButtonBackground, 0, "Border", appBgEl, "", appBtnType, "");
    push_rule(profile, TaskbarNodeRole::AppButtonBackground, 0, "Border", startBgEl, "", startType, "");

    // 20..27: System tray subtree
    push_rule(profile, TaskbarNodeRole::SystemTrayExtension, 0, trayExtType, "", "", "", "");
    push_rule(profile, TaskbarNodeRole::SystemTrayFrame, 0, trayFrameType, "", "", "", "");
    push_rule(profile, TaskbarNodeRole::ControlCenterButton, kSelectorRuleFlagNameOrAutoId, "", ccName, ccAutoId, "", "");
    push_rule(profile, TaskbarNodeRole::NotificationCenterButton, kSelectorRuleFlagNameOrAutoId, "", ncName, ncAutoId, "", "");
    push_rule(profile, TaskbarNodeRole::TrayChevronButton, 0, chevType, "", "", "", "");
    push_rule(profile, TaskbarNodeRole::ShowDesktopButton, kSelectorRuleFlagNameOrAutoId, "", showDesktopStackName, "ShowDesktop", "", "");
    push_rule(profile, TaskbarNodeRole::TrayButtonBackground, 0, "Border", "BackgroundBorder", "", trayFrameType, "");
    push_rule(profile, TaskbarNodeRole::RunningIndicator, 0, "Rectangle", "RunningIndicator", "", appBtnType, "");
    push_rule(profile, TaskbarNodeRole::InputIndicator, 0, "SystemTray.IconView", "", "", "SystemTray.Stack", "NonActivatableStack");
    push_rule(profile, TaskbarNodeRole::TextContent, 0, "SystemTray.DateTimeIconContent", "", "", "", "");
    push_rule(profile, TaskbarNodeRole::TrayIcon, 0, "SystemTray.IconView", "", "", "", "");
    push_rule(profile, TaskbarNodeRole::TrayIcon, 0, overflowItemType, "", "", "", "");
}

bool read_utf8_file(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD total = 0;
    while (total < out.size()) {
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + total, static_cast<DWORD>(out.size() - total), &rd, nullptr) || rd == 0) {
            break;
        }
        total += rd;
    }
    CloseHandle(h);
    out.resize(total);
    return !out.empty();
}

bool file_exists(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

} // namespace

OsBuildVersion parse_os_build_string(std::string_view text) {
    OsBuildVersion res{};
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    if (text.empty()) return res;

    // Extract contiguous dot-separated unsigned integers from start
    std::vector<uint32_t> parts;
    size_t pos = 0;
    while (pos < text.size() && parts.size() < 4) {
        if (!std::isdigit(static_cast<unsigned char>(text[pos]))) break;
        uint32_t val = 0;
        auto [ptr, ec] = std::from_chars(text.data() + pos, text.data() + text.size(), val);
        if (ec != std::errc() || ptr == text.data() + pos) break;
        parts.push_back(val);
        pos = static_cast<size_t>(ptr - text.data());
        if (pos < text.size() && text[pos] == '.') {
            ++pos;
        } else {
            break;
        }
    }

    if (parts.size() == 1) {
        res.build = parts[0];
    } else if (parts.size() == 2) {
        res.build = parts[0];
        res.ubr = parts[1];
    } else if (parts.size() >= 3) {
        res.build = parts[2];
        if (parts.size() >= 4) {
            res.ubr = parts[3];
        }
    }
    return res;
}

RoundlySelectorProfile make_default_observation_profile() {
    RoundlySelectorProfile p{};
    p.protocolVersion = kProtocolVersion;
    p.minBuild = 26100;
    p.maxBuild = 29999;
    p.flags = kProfileFlagObservationOnly | kProfileFlagAllowStyleOnHealthy;
    p.criticalRoleMask = kCriticalRoleMask;
    p.maxDiagConnection = 64;
    copy_cstr(p.profileId, "win11-builtin-observe");
    copy_cstr(p.displayName, "Windows 11 Built-in Observation Profile");
    populate_rules_from_selectors(nullptr, p);
    return p;
}

bool load_profiles_from_json(std::string_view jsonText, Win11ProfileDatabase& outDb) {
    outDb = Win11ProfileDatabase{};
    Win11ProfileDatabase candidate;

    JsonValue rootVal;
    JsonParser parser(jsonText);
    if (!parser.parse(rootVal)) {
        return false;
    }

    const JsonObject* root = rootVal.as_object();
    if (!root) return false;

    const auto schemaVersion = get_u32_field(root, "schemaVersion");
    if (!schemaVersion.has_value() || *schemaVersion != 1u) {
        return false;
    }
    candidate.schemaVersion = *schemaVersion;
    const JsonValue* profilesVal = get_field(root, "profiles");
    const JsonArray* profilesArr = profilesVal ? profilesVal->as_array() : nullptr;
    if (!profilesArr || profilesArr->empty() || profilesArr->size() > 64u) {
        return false;
    }

    std::set<std::string> profileIds;
    for (const JsonValue& entryVal : *profilesArr) {
        const JsonObject* obj = entryVal.as_object();
        if (!obj) return false;

        Win11ProfileEntry entry{};
        const auto* idValue = get_field(obj, "id");
        const auto* displayValue = get_field(obj, "displayName");
        if (!idValue || !idValue->as_string() || (displayValue && !displayValue->as_string())) {
            return false;
        }
        entry.id = *idValue->as_string();
        entry.displayName = displayValue ? *displayValue->as_string() : entry.id;
        auto minB = get_u32_field(obj, "minBuild");
        auto maxB = get_u32_field(obj, "maxBuild");
        if (entry.id.empty() || entry.id.size() >= sizeof(RoundlySelectorProfile{}.profileId) ||
            entry.displayName.empty() || entry.displayName.size() >= sizeof(RoundlySelectorProfile{}.displayName) ||
            !profileIds.insert(entry.id).second ||
            !minB.has_value() || !maxB.has_value() || *minB == 0u || *minB > *maxB) {
            return false;
        }
        entry.minBuild = *minB;
        entry.maxBuild = *maxB;
        entry.minUbr = get_u32_field(obj, "minUbr");
        entry.maxUbr = get_u32_field(obj, "maxUbr");
        if ((get_field(obj, "minUbr") && !entry.minUbr.has_value()) ||
            (get_field(obj, "maxUbr") && !entry.maxUbr.has_value()) ||
            (entry.minUbr && entry.maxUbr && *entry.minUbr > *entry.maxUbr) ||
            !validate_optional_capabilities(obj)) {
            return false;
        }

        const JsonObject* xamlDiag = get_object_field(obj, "xamlDiagnostics");
        if (get_field(obj, "xamlDiagnostics") && !xamlDiag) return false;
        if (get_field(xamlDiag, "maxConnectionIndex") && !get_u32_field(xamlDiag, "maxConnectionIndex").has_value()) {
            return false;
        }
        entry.maxDiagConnection = get_u32_field(xamlDiag, "maxConnectionIndex").value_or(64);
        if (entry.maxDiagConnection == 0 || entry.maxDiagConnection > 64) {
            return false;
        }

        const JsonObject* selectors = get_object_field(obj, "selectors");
        if (!validate_selector_fields(selectors)) {
            return false;
        }

        RoundlySelectorProfile& wp = entry.wireProfile;
        std::memset(&wp, 0, sizeof(wp));
        wp.protocolVersion = kProtocolVersion;
        wp.minBuild = entry.minBuild;
        wp.maxBuild = entry.maxBuild;
        wp.flags = kProfileFlagAllowStyleOnHealthy;
        wp.criticalRoleMask = kCriticalRoleMask;
        wp.maxDiagConnection = entry.maxDiagConnection;
        copy_cstr(wp.profileId, entry.id);
        copy_cstr(wp.displayName, entry.displayName);
        populate_rules_from_selectors(selectors, wp);

        if (wp.ruleCount == 0) {
            continue;
        }
        candidate.profiles.push_back(std::move(entry));
    }

    outDb = std::move(candidate);
    return !outDb.profiles.empty();
}

bool load_profiles_from_file(const std::wstring& path, Win11ProfileDatabase& outDb) {
    std::string json;
    if (!read_utf8_file(path, json)) {
        return false;
    }
    return load_profiles_from_json(json, outDb);
}

std::wstring resolve_profiles_json_path(const std::wstring& exeDir) {
    std::wstring base = exeDir;
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) {
        base.pop_back();
    }
    if (base.empty()) {
        base = L".";
    }

    const wchar_t* suffixes[] = {
        L"\\profiles\\win11_profiles.json",
        L"\\..\\profiles\\win11_profiles.json",
        L"\\..\\..\\profiles\\win11_profiles.json",
        L"\\..\\..\\..\\profiles\\win11_profiles.json",
        L"\\..\\..\\..\\..\\profiles\\win11_profiles.json"
    };
    for (const wchar_t* suffix : suffixes) {
        std::wstring candidate = base + suffix;
        if (file_exists(candidate)) {
            return candidate;
        }
    }
    return {};
}

ProfileSelectionResult select_profile_for_build(
    const Win11ProfileDatabase& db,
    uint32_t buildNumber,
    uint32_t ubr) {
    ProfileSelectionResult res{};

    constexpr uint32_t kMinSupportedWin11Build = 26100u;
    if (db.profiles.empty()) {
        res.matchedExactProfile = false;
        res.supported = false;
        res.observationOnly = true;
        res.wireProfile = make_default_observation_profile();
        if (buildNumber < kMinSupportedWin11Build) {
            res.selectedProfileId = "unsupported-legacy";
            res.wireProfile.minBuild = buildNumber;
            res.wireProfile.maxBuild = buildNumber;
            res.wireProfile.flags = kProfileFlagObservationOnly; // Never apply styling on <26100
            copy_cstr(res.wireProfile.profileId, res.selectedProfileId);
            copy_cstr(res.wireProfile.displayName, "Unsupported Windows Build");
            res.reason = "Build " + std::to_string(buildNumber) +
                         " is below minimum supported build " + std::to_string(kMinSupportedWin11Build);
        } else {
            res.selectedProfileId = res.wireProfile.profileId;
            res.reason = "No profiles loaded; using built-in observation profile";
        }
        return res;
    }

    uint32_t globalMinBuild = std::numeric_limits<uint32_t>::max();
    const Win11ProfileEntry* latestProfile = &db.profiles.front();
    const Win11ProfileEntry* bestMatched = nullptr;
    int bestSpecificity = -1;
    uint32_t bestSpan = std::numeric_limits<uint32_t>::max();

    for (const auto& entry : db.profiles) {
        globalMinBuild = std::min(globalMinBuild, entry.minBuild);
        if (entry.maxBuild > latestProfile->maxBuild ||
            (entry.maxBuild == latestProfile->maxBuild && entry.id < latestProfile->id)) {
            latestProfile = &entry;
        }

        if (buildNumber >= entry.minBuild && buildNumber <= entry.maxBuild) {
            if (entry.minUbr.has_value() && ubr < *entry.minUbr) continue;
            if (entry.maxUbr.has_value() && ubr > *entry.maxUbr) continue;

            const int specificity = (entry.minUbr.has_value() ? 1 : 0) + (entry.maxUbr.has_value() ? 1 : 0);
            const uint32_t span = entry.maxBuild - entry.minBuild;
            if (!bestMatched ||
                specificity > bestSpecificity ||
                (specificity == bestSpecificity && span < bestSpan) ||
                (specificity == bestSpecificity && span == bestSpan && entry.id < bestMatched->id)) {
                bestMatched = &entry;
                bestSpecificity = specificity;
                bestSpan = span;
            }
        }
    }

    if (bestMatched) {
        res.matchedExactProfile = true;
        res.supported = true;
        res.observationOnly = false;
        res.selectedProfileId = bestMatched->id;
        res.wireProfile = bestMatched->wireProfile;
        res.wireProfile.flags = kProfileFlagAllowStyleOnHealthy;
        res.reason = "Matched build profile " + bestMatched->id;
        return res;
    }

    if (buildNumber < globalMinBuild) {
        const Win11ProfileEntry* legacyBase = &db.profiles.front();
        for (const auto& entry : db.profiles) {
            if (entry.minBuild < legacyBase->minBuild ||
                (entry.minBuild == legacyBase->minBuild && entry.id < legacyBase->id)) {
                legacyBase = &entry;
            }
        }
        res.matchedExactProfile = false;
        res.supported = false;
        res.observationOnly = true;
        res.selectedProfileId = "unsupported-legacy";
        res.wireProfile = legacyBase->wireProfile;
        res.wireProfile.minBuild = buildNumber;
        res.wireProfile.maxBuild = buildNumber;
        res.wireProfile.flags = kProfileFlagObservationOnly; // Never apply styling on <26100
        copy_cstr(res.wireProfile.profileId, res.selectedProfileId);
        copy_cstr(res.wireProfile.displayName, "Unsupported Windows Build");
        res.reason = "Build " + std::to_string(buildNumber) + " is below minimum supported build " + std::to_string(globalMinBuild);
        return res;
    }

    // Newer unknown build (> maxBuild) or gap between profiles:
    // clone rules from closest lower profile (or latest known profile) into observation mode.
    const Win11ProfileEntry* baseProfile = nullptr;
    for (const auto& entry : db.profiles) {
        if (entry.maxBuild <= buildNumber) {
            if (!baseProfile || entry.maxBuild > baseProfile->maxBuild ||
                (entry.maxBuild == baseProfile->maxBuild && entry.id < baseProfile->id)) {
                baseProfile = &entry;
            }
        }
    }
    if (!baseProfile) {
        baseProfile = latestProfile;
    }

    res.matchedExactProfile = false;
    res.supported = true;
    res.observationOnly = true;
    res.selectedProfileId = "win11-unknown-observe";
    res.wireProfile = baseProfile->wireProfile;
    res.wireProfile.minBuild = buildNumber;
    res.wireProfile.maxBuild = buildNumber;
    res.wireProfile.flags = kProfileFlagObservationOnly | kProfileFlagAllowStyleOnHealthy;
    copy_cstr(res.wireProfile.profileId, res.selectedProfileId);
    copy_cstr(res.wireProfile.displayName, "Windows 11 Unknown Build (Observe)");
    res.reason = "Unknown build " + std::to_string(buildNumber) +
                 "; observing XAML roles based on " + baseProfile->id;
    return res;
}

} // namespace roundly::daemon
