#include "config_store.h"

#include "roundly_presets.h"
#include "watchdog.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

namespace roundly::daemon {

namespace {

std::string format_float(float v) {
    if (!std::isfinite(v)) v = 0.0f;
    char buf[64]{};
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v);
    if (ec == std::errc()) {
        return std::string(buf, ptr);
    }
    return "0";
}

std::string format_u32(uint32_t v) {
    char buf[32]{};
    auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v);
    if (ec == std::errc()) {
        return std::string(buf, ptr);
    }
    return "0";
}

void write_indent(std::ostringstream& os, int indent) {
    for (int i = 0; i < indent; ++i) os.put(' ');
}

void write_material_json(std::ostringstream& os, const GlassMaterialParams& m, int indent) {
    os << "{\n";
    auto field_u = [&](const char* name, uint32_t val, bool comma = true) {
        write_indent(os, indent + 2);
        os << '"' << name << "\": " << format_u32(val) << (comma ? ",\n" : "\n");
    };
    auto field_f = [&](const char* name, float val, bool comma = true) {
        write_indent(os, indent + 2);
        os << '"' << name << "\": " << format_float(val) << (comma ? ",\n" : "\n");
    };

    field_u("material", m.material);
    field_u("preferredTier", m.preferredTier);
    field_f("refraction", m.refraction);
    field_f("edgeWidth", m.edgeWidth);
    field_f("dispersion", m.dispersion);
    field_f("blur", m.blur);
    field_f("saturation", m.saturation);
    field_f("smoothK", m.smoothK);
    field_f("tintR", m.tintR);
    field_f("tintG", m.tintG);
    field_f("tintB", m.tintB);
    field_f("tintOpacity", m.tintOpacity);
    field_f("rimDarkening", m.rimDarkening);
    field_f("specularIntensity", m.specularIntensity);
    field_f("specularSharpness", m.specularSharpness);
    field_f("fresnel", m.fresnel);
    field_f("lightDirX", m.lightDirX);
    field_f("lightDirY", m.lightDirY);
    field_u("aeroReflections", m.aeroReflections, false);

    write_indent(os, indent);
    os << "}";
}

void write_element_style_json(std::ostringstream& os, const ElementStyleParams& e, int indent) {
    os << "{\n";
    auto field_u = [&](const char* name, uint32_t val, bool comma = true) {
        write_indent(os, indent + 2);
        os << '"' << name << "\": " << format_u32(val) << (comma ? ",\n" : "\n");
    };
    auto field_f = [&](const char* name, float val, bool comma = true) {
        write_indent(os, indent + 2);
        os << '"' << name << "\": " << format_float(val) << (comma ? ",\n" : "\n");
    };

    field_u("shape", e.shape);
    field_f("cornerRadius", e.cornerRadius);
    field_f("squircleExp", e.squircleExp);
    field_f("padding", e.padding);
    field_f("margin", e.margin);
    field_u("showOwnBackdrop", e.showOwnBackdrop, false);

    write_indent(os, indent);
    os << "}";
}

void write_layout_json(std::ostringstream& os, const LayoutGeometryParams& l, int indent) {
    os << "{\n";
    auto field_u = [&](const char* name, uint32_t val, bool comma = true) {
        write_indent(os, indent + 2);
        os << '"' << name << "\": " << format_u32(val) << (comma ? ",\n" : "\n");
    };
    auto field_f = [&](const char* name, float val, bool comma = true) {
        write_indent(os, indent + 2);
        os << '"' << name << "\": " << format_float(val) << (comma ? ",\n" : "\n");
    };

    field_u("mode", l.mode);
    field_u("sizeMode", l.sizeMode);
    field_f("customThicknessPx", l.customThicknessPx);
    field_f("outerMarginEdge", l.outerMarginEdge);
    field_f("outerMarginEnds", l.outerMarginEnds);
    field_f("islandGap", l.islandGap);
    field_f("capsuleCornerRadius", l.capsuleCornerRadius);
    field_f("squircleExp", l.squircleExp);
    field_u("clickThroughBetweenIslands", l.clickThroughBetweenIslands);
    field_u("clickThroughBetweenIcons", l.clickThroughBetweenIcons);
    field_u("fittsEdgeExtend", l.fittsEdgeExtend);
    field_u("styleTrayOverflow", l.styleTrayOverflow);

    write_indent(os, indent + 2);
    os << "\"startButton\": ";
    write_element_style_json(os, l.startButton, indent + 2);
    os << ",\n";

    write_indent(os, indent + 2);
    os << "\"appButtons\": ";
    write_element_style_json(os, l.appButtons, indent + 2);
    os << ",\n";

    write_indent(os, indent + 2);
    os << "\"trayArea\": ";
    write_element_style_json(os, l.trayArea, indent + 2);
    os << ",\n";

    write_indent(os, indent + 2);
    os << "\"notificationArea\": ";
    write_element_style_json(os, l.notificationArea, indent + 2);
    os << "\n";

    write_indent(os, indent);
    os << "}";
}

// Minimal strict JSON DOM parser (RFC 8259)
struct JsonValue;
using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data{ nullptr };

    bool is_object() const { return std::holds_alternative<JsonObject>(data); }
    bool is_array() const { return std::holds_alternative<JsonArray>(data); }
    bool is_number() const { return std::holds_alternative<double>(data); }
    bool is_bool() const { return std::holds_alternative<bool>(data); }

    const JsonObject& as_object() const { return std::get<JsonObject>(data); }
    const JsonArray& as_array() const { return std::get<JsonArray>(data); }
    double as_number() const { return std::get<double>(data); }
    bool as_bool() const { return std::get<bool>(data); }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& input) : src_(input) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == src_.size();
    }

private:
    static constexpr int kMaxDepth = 64;

    void skip_ws() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool consume(char expected) {
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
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
            if (src_.compare(pos_, 4, "true") == 0) {
                pos_ += 4;
                out.data = true;
                return true;
            }
            return false;
        }
        if (c == 'f') {
            if (src_.compare(pos_, 5, "false") == 0) {
                pos_ += 5;
                out.data = false;
                return true;
            }
            return false;
        }
        if (c == 'n') {
            if (src_.compare(pos_, 4, "null") == 0) {
                pos_ += 4;
                out.data = nullptr;
                return true;
            }
            return false;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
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
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                char esc = src_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > src_.size()) return false;
                        uint32_t code = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = src_[pos_++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= static_cast<uint32_t>(10 + (h - 'a'));
                            else if (h >= 'A' && h <= 'F') code |= static_cast<uint32_t>(10 + (h - 'A'));
                            else return false;
                        }
                        if (code <= 0x7F) {
                            out.push_back(static_cast<char>(code));
                        } else if (code <= 0x7FF) {
                            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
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

    bool parse_number(JsonValue& out) {
        size_t start = pos_;
        if (pos_ < src_.size() && src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) return false;
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            return false;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }

        double val = 0.0;
        auto [ptr, ec] = std::from_chars(src_.data() + start, src_.data() + pos_, val);
        if (ec != std::errc() || ptr != src_.data() + pos_ || !std::isfinite(val)) {
            return false;
        }
        out.data = val;
        return true;
    }

    bool parse_array(JsonValue& out, int depth) {
        if (!consume('[')) return false;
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
        if (!consume('{')) return false;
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
            if (!consume(':')) return false;
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            obj[std::move(key)] = std::move(val);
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

    const std::string& src_;
    size_t pos_ = 0;
};

bool read_u32(const JsonObject& obj, const char* key, uint32_t& dst) {
    auto it = obj.find(key);
    if (it == obj.end()) return false;
    if (it->second.is_number()) {
        double v = it->second.as_number();
        if (v < 0.0 || v > 4294967295.0 || std::floor(v) != v) return false;
        dst = static_cast<uint32_t>(v);
        return true;
    }
    if (it->second.is_bool()) {
        dst = it->second.as_bool() ? 1u : 0u;
        return true;
    }
    return false;
}

bool read_f32(const JsonObject& obj, const char* key, float& dst) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->second.is_number()) return false;
    double v = it->second.as_number();
    if (!std::isfinite(v)) return false;
    const float f = static_cast<float>(v);
    if (!std::isfinite(f)) return false;
    dst = f;
    return true;
}

bool parse_material(const JsonValue& v, GlassMaterialParams& m) {
    if (!v.is_object()) return false;
    const auto& o = v.as_object();
    if (!read_u32(o, "material", m.material)) return false;
    if (!read_u32(o, "preferredTier", m.preferredTier)) return false;
    if (!read_f32(o, "refraction", m.refraction)) return false;
    if (!read_f32(o, "edgeWidth", m.edgeWidth)) return false;
    if (!read_f32(o, "dispersion", m.dispersion)) return false;
    if (!read_f32(o, "blur", m.blur)) return false;
    if (!read_f32(o, "saturation", m.saturation)) return false;
    if (!read_f32(o, "smoothK", m.smoothK)) return false;
    if (!read_f32(o, "tintR", m.tintR)) return false;
    if (!read_f32(o, "tintG", m.tintG)) return false;
    if (!read_f32(o, "tintB", m.tintB)) return false;
    if (!read_f32(o, "tintOpacity", m.tintOpacity)) return false;
    if (!read_f32(o, "rimDarkening", m.rimDarkening)) return false;
    if (!read_f32(o, "specularIntensity", m.specularIntensity)) return false;
    if (!read_f32(o, "specularSharpness", m.specularSharpness)) return false;
    if (!read_f32(o, "fresnel", m.fresnel)) return false;
    if (!read_f32(o, "lightDirX", m.lightDirX)) return false;
    if (!read_f32(o, "lightDirY", m.lightDirY)) return false;
    if (!read_u32(o, "aeroReflections", m.aeroReflections)) return false;
    return true;
}

bool parse_element_style(const JsonValue& v, ElementStyleParams& e) {
    if (!v.is_object()) return false;
    const auto& o = v.as_object();
    if (!read_u32(o, "shape", e.shape)) return false;
    if (!read_f32(o, "cornerRadius", e.cornerRadius)) return false;
    if (!read_f32(o, "squircleExp", e.squircleExp)) return false;
    if (!read_f32(o, "padding", e.padding)) return false;
    if (!read_f32(o, "margin", e.margin)) return false;
    if (!read_u32(o, "showOwnBackdrop", e.showOwnBackdrop)) return false;
    return true;
}

bool parse_layout(const JsonValue& v, LayoutGeometryParams& l) {
    if (!v.is_object()) return false;
    const auto& o = v.as_object();
    if (!read_u32(o, "mode", l.mode)) return false;
    if (!read_u32(o, "sizeMode", l.sizeMode)) return false;
    if (!read_f32(o, "customThicknessPx", l.customThicknessPx)) return false;
    if (!read_f32(o, "outerMarginEdge", l.outerMarginEdge)) return false;
    if (!read_f32(o, "outerMarginEnds", l.outerMarginEnds)) return false;
    if (!read_f32(o, "islandGap", l.islandGap)) return false;
    if (!read_f32(o, "capsuleCornerRadius", l.capsuleCornerRadius)) return false;
    if (!read_f32(o, "squircleExp", l.squircleExp)) return false;
    if (!read_u32(o, "clickThroughBetweenIslands", l.clickThroughBetweenIslands)) return false;
    if (!read_u32(o, "clickThroughBetweenIcons", l.clickThroughBetweenIcons)) return false;
    if (!read_u32(o, "fittsEdgeExtend", l.fittsEdgeExtend)) return false;
    if (!read_u32(o, "styleTrayOverflow", l.styleTrayOverflow)) return false;

    auto itStart = o.find("startButton");
    auto itApps = o.find("appButtons");
    auto itTray = o.find("trayArea");
    auto itNotif = o.find("notificationArea");
    if (itStart == o.end() || itApps == o.end() || itTray == o.end() || itNotif == o.end()) return false;
    if (!parse_element_style(itStart->second, l.startButton)) return false;
    if (!parse_element_style(itApps->second, l.appButtons)) return false;
    if (!parse_element_style(itTray->second, l.trayArea)) return false;
    if (!parse_element_style(itNotif->second, l.notificationArea)) return false;
    return true;
}

bool is_transient_move_error(DWORD err, const std::wstring& targetPath) noexcept {
    if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) {
        return true;
    }
    if (err == ERROR_ACCESS_DENIED) {
        const DWORD attrs = GetFileAttributesW(targetPath.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES &&
            ((attrs & FILE_ATTRIBUTE_READONLY) != 0 || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)) {
            return false;
        }
        return true;
    }
    return false;
}

bool move_file_with_retry(
    const std::wstring& srcPath,
    const std::wstring& dstPath,
    DWORD moveFlags,
    DWORD* outLastError = nullptr) noexcept {
    constexpr int kMaxAttempts = 5;
    DWORD lastErr = ERROR_SUCCESS;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        if (MoveFileExW(srcPath.c_str(), dstPath.c_str(), moveFlags)) {
            if (outLastError) *outLastError = ERROR_SUCCESS;
            return true;
        }
        lastErr = GetLastError();
        if (attempt + 1 >= kMaxAttempts || !is_transient_move_error(lastErr, dstPath)) {
            break;
        }
        Sleep(static_cast<DWORD>(10 + attempt * 5));
    }
    if (outLastError) *outLastError = lastErr;
    return false;
}

bool write_file_atomic(
    const std::wstring& targetPath,
    const std::string& content,
    bool replaceExisting,
    bool* outAlreadyExists = nullptr) {
    if (outAlreadyExists) {
        *outAlreadyExists = false;
    }
    if (targetPath.empty()) return false;

    auto sep = targetPath.find_last_of(L"\\/");
    if (sep != std::wstring::npos) {
        if (!ensure_directory_exists(targetPath.substr(0, sep))) {
            return false;
        }
    }

    static std::atomic<uint64_t> tmpSeq{ 1 };
    wchar_t tmpSuffix[64]{};
    swprintf_s(tmpSuffix, L".tmp.%lu.%llu", GetCurrentProcessId(), tmpSeq.fetch_add(1, std::memory_order_relaxed));
    std::wstring tmpPath = targetPath + tmpSuffix;

    HANDLE h = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD totalWritten = 0;
    BOOL ok = TRUE;
    while (totalWritten < content.size()) {
        DWORD wr = 0;
        if (!WriteFile(h, content.data() + totalWritten, static_cast<DWORD>(content.size() - totalWritten), &wr, nullptr) || wr == 0) {
            ok = FALSE;
            break;
        }
        totalWritten += wr;
    }
    if (ok) {
        if (!FlushFileBuffers(h)) {
            ok = FALSE;
        }
    }
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    const DWORD moveFlags = MOVEFILE_WRITE_THROUGH | (replaceExisting ? MOVEFILE_REPLACE_EXISTING : 0u);
    DWORD moveErr = ERROR_SUCCESS;
    if (!move_file_with_retry(tmpPath, targetPath, moveFlags, &moveErr)) {
        DeleteFileW(tmpPath.c_str());
        if (!replaceExisting && (moveErr == ERROR_ALREADY_EXISTS || moveErr == ERROR_FILE_EXISTS)) {
            if (outAlreadyExists) {
                *outAlreadyExists = true;
            }
            return true;
        }
        return false;
    }
    return true;
}

bool deserialize_raw_config_from_json(const std::string& jsonText, RoundlyConfigSnapshot& outCfg) {
    outCfg = make_default_config();

    JsonValue root;
    JsonParser parser(jsonText);
    if (!parser.parse(root) || !root.is_object()) {
        return false;
    }

    const auto& obj = root.as_object();
    uint32_t proto = 0;
    if (!read_u32(obj, "protocolVersion", proto) || proto != kProtocolVersion) {
        return false;
    }

    RoundlyConfigSnapshot parsed{};
    parsed.protocolVersion = proto;
    parsed.revision = 1;
    parsed.enabled = 1;
    parsed.activePresetIndex = 0;

    if (!read_u32(obj, "revision", parsed.revision)) return false;
    if (!read_u32(obj, "enabled", parsed.enabled)) return false;
    if (!read_u32(obj, "activePresetIndex", parsed.activePresetIndex)) return false;

    auto itMat = obj.find("baseMaterial");
    auto itLay = obj.find("baseLayout");
    if (itMat == obj.end() || itLay == obj.end()) {
        return false;
    }
    if (!parse_material(itMat->second, parsed.baseMaterial) ||
        !parse_layout(itLay->second, parsed.baseLayout)) {
        return false;
    }

    // Seed all state slots with canonical defaults for the loaded base BEFORE parsing
    // partial state entries so omitted material/layout fields inherit defaults (K05 / P0-H1).
    const auto defaults = make_default_states(parsed.baseMaterial, parsed.baseLayout);
    for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
        parsed.states[i] = defaults[i];
    }

    if (auto itStates = obj.find("states"); itStates != obj.end()) {
        if (!itStates->second.is_array()) {
            return false;
        }
        const auto& arr = itStates->second.as_array();
        const size_t parsedStates = (arr.size() < static_cast<size_t>(DynamicStateId::Count))
            ? arr.size()
            : static_cast<size_t>(DynamicStateId::Count);
        for (size_t i = 0; i < parsedStates; ++i) {
            if (!arr[i].is_object()) return false;
            const auto& so = arr[i].as_object();
            if (!read_u32(so, "enabled", parsed.states[i].enabled)) return false;
            const bool isCanonicalSpecialSlot =
                (i == static_cast<size_t>(DynamicStateId::MaximizedWindow)) ||
                (i == static_cast<size_t>(DynamicStateId::BatterySaver));
            if (auto mIt = so.find("material"); mIt != so.end()) {
                if (!parse_material(mIt->second, parsed.states[i].material)) return false;
            } else if (parsed.states[i].enabled != 0u && !isCanonicalSpecialSlot) {
                parsed.states[i].material = parsed.baseMaterial;
            }
            if (auto lIt = so.find("layout"); lIt != so.end()) {
                if (!parse_layout(lIt->second, parsed.states[i].layout)) return false;
            } else if (parsed.states[i].enabled != 0u && !isCanonicalSpecialSlot) {
                parsed.states[i].layout = parsed.baseLayout;
            }
        }
    }

    if (!validate_config_snapshot(parsed)) {
        return false;
    }

    outCfg = parsed;
    return true;
}

enum class FileReadStatus { Ok, Missing, EmptyOrOversized, Error };

constexpr LONGLONG kMaxConfigFileBytes = 4LL * 1024LL * 1024LL;

FileReadStatus read_raw_file_bytes_ex(const std::wstring& path, std::string& outRaw) {
    outRaw.clear();
    if (path.empty()) return FileReadStatus::Missing;

    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return FileReadStatus::Missing;
        }
        return FileReadStatus::Error;
    }

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz)) {
        CloseHandle(h);
        return FileReadStatus::Error;
    }
    if (sz.QuadPart <= 0 || sz.QuadPart > kMaxConfigFileBytes) {
        CloseHandle(h);
        return FileReadStatus::EmptyOrOversized;
    }

    std::string raw(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD totalRead = 0;
    while (totalRead < raw.size()) {
        DWORD rd = 0;
        if (!ReadFile(h, raw.data() + totalRead, static_cast<DWORD>(raw.size() - totalRead), &rd, nullptr) || rd == 0) {
            break;
        }
        totalRead += rd;
    }
    CloseHandle(h);
    if (totalRead != raw.size()) {
        return FileReadStatus::Error;
    }
    outRaw = std::move(raw);
    return FileReadStatus::Ok;
}

std::wstring make_corrupt_quarantine_path(const std::wstring& configPath) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    static std::atomic<uint64_t> qSeq{ 1 };
    wchar_t suffix[64]{};
    swprintf_s(
        suffix,
        L".corrupt.%04u%02u%02u_%02u%02u%02u_%llu",
        st.wYear,
        st.wMonth,
        st.wDay,
        st.wHour,
        st.wMinute,
        st.wSecond,
        static_cast<unsigned long long>(qSeq.fetch_add(1, std::memory_order_relaxed)));
    return configPath + suffix;
}

bool quarantine_existing_config_file(const std::wstring& configPath, std::wstring* outQuarantinedPath = nullptr) {
    if (outQuarantinedPath) {
        outQuarantinedPath->clear();
    }
    if (configPath.empty()) return false;
    const DWORD attrs = GetFileAttributesW(configPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    std::wstring dst = make_corrupt_quarantine_path(configPath);
    if (!move_file_with_retry(configPath, dst, MOVEFILE_WRITE_THROUGH)) {
        return false;
    }
    if (outQuarantinedPath) {
        *outQuarantinedPath = std::move(dst);
    }
    return true;
}

bool ensure_backup_with_suffix(const std::wstring& configPath, const wchar_t* suffix, const std::string& raw) {
    if (configPath.empty()) return false;
    const std::wstring backupPath = configPath + suffix;
    const DWORD attrs = GetFileAttributesW(backupPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return false;
        }
        return true;
    }
    return write_file_atomic(backupPath, raw, false);
}

bool ensure_backup_pre_schema4(const std::wstring& configPath, const std::string& raw) {
    return ensure_backup_with_suffix(configPath, L".bak-pre-schema4", raw);
}

void write_rolling_backup_best_effort(const std::wstring& configPath, const std::string& raw) {
    if (configPath.empty() || raw.empty()) return;
    const std::wstring bakPath = configPath + L".bak";
    const DWORD attrs = GetFileAttributesW(bakPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return;
    }
    (void)write_file_atomic(bakPath, raw, true);
}

bool try_recover_from_latest_backup(
    const std::wstring& configPath,
    bool readOnly,
    RoundlyConfigSnapshot& outCfg) {
    if (configPath.empty()) return false;
    const size_t sep = configPath.find_last_of(L"\\/");
    const std::wstring dir = (sep == std::wstring::npos) ? L"." : configPath.substr(0, sep);
    const std::wstring baseName = (sep == std::wstring::npos) ? configPath : configPath.substr(sep + 1);
    if (baseName.empty()) return false;

    struct BackupCandidate {
        std::wstring fullPath;
        FILETIME ft{};
        int priority = 0; // higher preferred on identical timestamp
    };

    std::vector<BackupCandidate> candidates;
    const std::wstring pattern = dir + L"\\" + baseName + L".bak*";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return false;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        const std::wstring fname = fd.cFileName;
        int prio = 1;
        if (fname == baseName + L".bak") {
            prio = 3;
        } else if (fname == baseName + L".bak-pre-schema4") {
            prio = 2;
        }
        candidates.push_back({ dir + L"\\" + fname, fd.ftLastWriteTime, prio });
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    std::sort(candidates.begin(), candidates.end(), [](const BackupCandidate& a, const BackupCandidate& b) {
        const LONG cmp = CompareFileTime(&a.ft, &b.ft);
        if (cmp != 0) return cmp > 0;
        if (a.priority != b.priority) return a.priority > b.priority;
        return a.fullPath > b.fullPath;
    });

    for (const auto& cand : candidates) {
        std::string raw;
        if (read_raw_file_bytes_ex(cand.fullPath, raw) != FileReadStatus::Ok) {
            continue;
        }
        RoundlyConfigSnapshot parsed{};
        if (!deserialize_raw_config_from_json(raw, parsed)) {
            continue;
        }
        if (preset_schema(parsed.activePresetIndex) <= kPresetSchemaV4) {
            migrate_config_snapshot(parsed);
        }
        if (!readOnly && preset_schema(parsed.activePresetIndex) <= kPresetSchemaV4) {
            (void)write_file_atomic(configPath, serialize_config_to_json(parsed), true);
        }
        outCfg = parsed;
        return true;
    }
    return false;
}

} // namespace

std::wstring default_config_path() {
    return default_roundly_data_dir() + L"\\config.json";
}

std::string serialize_config_to_json(const RoundlyConfigSnapshot& cfg) {
    std::ostringstream os;
    os << "{\n";
    os << "  \"protocolVersion\": " << format_u32(cfg.protocolVersion) << ",\n";
    os << "  \"revision\": " << format_u32(cfg.revision) << ",\n";
    os << "  \"enabled\": " << format_u32(cfg.enabled) << ",\n";
    os << "  \"activePresetIndex\": " << format_u32(cfg.activePresetIndex) << ",\n";

    os << "  \"baseMaterial\": ";
    write_material_json(os, cfg.baseMaterial, 2);
    os << ",\n";

    os << "  \"baseLayout\": ";
    write_layout_json(os, cfg.baseLayout, 2);
    os << ",\n";

    os << "  \"states\": [\n";
    for (size_t i = 0; i < static_cast<size_t>(DynamicStateId::Count); ++i) {
        os << "    {\n";
        os << "      \"enabled\": " << format_u32(cfg.states[i].enabled) << ",\n";
        os << "      \"material\": ";
        write_material_json(os, cfg.states[i].material, 6);
        os << ",\n";
        os << "      \"layout\": ";
        write_layout_json(os, cfg.states[i].layout, 6);
        os << "\n";
        os << "    }" << (i + 1 < static_cast<size_t>(DynamicStateId::Count) ? ",\n" : "\n");
    }
    os << "  ]\n";
    os << "}\n";
    return os.str();
}

bool deserialize_config_from_json(const std::string& jsonText, RoundlyConfigSnapshot& outCfg) {
    if (!deserialize_raw_config_from_json(jsonText, outCfg)) {
        return false;
    }
    if (preset_schema(outCfg.activePresetIndex) <= kPresetSchemaV4) {
        migrate_config_snapshot(outCfg);
    }
    return true;
}

ConfigStore::ConfigStore(std::wstring configPath) : configPath_(std::move(configPath)) {}

size_t ConfigStore::cleanup_orphaned_temp_files() const {
    if (readOnly_ || configPath_.empty()) return 0;

    const size_t sep = configPath_.find_last_of(L"\\/");
    const std::wstring dir = (sep == std::wstring::npos) ? L"." : configPath_.substr(0, sep);
    const std::wstring baseName = (sep == std::wstring::npos) ? configPath_ : configPath_.substr(sep + 1);
    if (baseName.empty()) return 0;

    const std::wstring pattern = dir + L"\\" + baseName + L".tmp.*";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return 0;
    }

    size_t removed = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        const std::wstring fullPath = dir + L"\\" + fd.cFileName;
        if (DeleteFileW(fullPath.c_str())) {
            ++removed;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return removed;
}

ConfigLoadStatus ConfigStore::load_status(RoundlyConfigSnapshot& outCfg) const {
    outCfg = make_default_config();
    if (!readOnly_) {
        (void)cleanup_orphaned_temp_files();
    }

    std::string raw;
    switch (read_raw_file_bytes_ex(configPath_, raw)) {
        case FileReadStatus::Missing:
            return ConfigLoadStatus::Missing;
        case FileReadStatus::EmptyOrOversized:
            if (!readOnly_) {
                (void)quarantine_existing_config_file(configPath_);
                if (try_recover_from_latest_backup(configPath_, readOnly_, outCfg)) {
                    return ConfigLoadStatus::Recovered;
                }
            }
            return ConfigLoadStatus::Error;
        case FileReadStatus::Error:
            return ConfigLoadStatus::Error;
        case FileReadStatus::Ok:
            break;
    }

    RoundlyConfigSnapshot parsed{};
    if (!deserialize_raw_config_from_json(raw, parsed)) {
        return ConfigLoadStatus::Error;
    }

    const uint32_t preSchema = preset_schema(parsed.activePresetIndex);
    if (preSchema > kPresetSchemaV4) {
        outCfg = parsed;
        return ConfigLoadStatus::FutureSchema;
    }

    RoundlyConfigSnapshot migrated = parsed;
    if (migrate_config_snapshot(migrated)) {
        if (preSchema < kPresetSchemaV4) {
            if (!ensure_backup_pre_schema4(configPath_, raw)) {
                return ConfigLoadStatus::Error;
            }
        }
        if (!save(migrated)) {
            return ConfigLoadStatus::Error;
        }
        outCfg = migrated;
        return ConfigLoadStatus::Migrated;
    }

    outCfg = migrated;
    return ConfigLoadStatus::Loaded;
}

ConfigLoadStatus ConfigStore::load_or_recover(
    RoundlyConfigSnapshot& outCfg,
    std::wstring* outQuarantinedPath) const {
    if (outQuarantinedPath) {
        outQuarantinedPath->clear();
    }
    outCfg = make_default_config();
    if (!readOnly_) {
        (void)cleanup_orphaned_temp_files();
    }

    std::string raw;
    const FileReadStatus readSt = read_raw_file_bytes_ex(configPath_, raw);
    if (readSt == FileReadStatus::Missing) {
        return ConfigLoadStatus::Missing;
    }
    if (readSt == FileReadStatus::EmptyOrOversized) {
        if (!readOnly_) {
            (void)quarantine_existing_config_file(configPath_, outQuarantinedPath);
            if (try_recover_from_latest_backup(configPath_, readOnly_, outCfg)) {
                return ConfigLoadStatus::Recovered;
            }
        }
        return ConfigLoadStatus::Error;
    }
    if (readSt == FileReadStatus::Error) {
        return ConfigLoadStatus::Error;
    }

    RoundlyConfigSnapshot parsed{};
    if (!deserialize_raw_config_from_json(raw, parsed)) {
        if (!readOnly_) {
            (void)quarantine_existing_config_file(configPath_, outQuarantinedPath);
            if (try_recover_from_latest_backup(configPath_, readOnly_, outCfg)) {
                return ConfigLoadStatus::Recovered;
            }
        }
        return ConfigLoadStatus::Error;
    }

    const uint32_t preSchema = preset_schema(parsed.activePresetIndex);
    if (preSchema > kPresetSchemaV4) {
        outCfg = parsed;
        return ConfigLoadStatus::FutureSchema;
    }

    RoundlyConfigSnapshot migrated = parsed;
    if (migrate_config_snapshot(migrated)) {
        if (preSchema < kPresetSchemaV4) {
            if (!ensure_backup_pre_schema4(configPath_, raw)) {
                return ConfigLoadStatus::Error;
            }
        }
        if (!save(migrated)) {
            return ConfigLoadStatus::Error;
        }
        outCfg = migrated;
        return ConfigLoadStatus::Migrated;
    }

    outCfg = migrated;
    return ConfigLoadStatus::Loaded;
}

bool ConfigStore::load(RoundlyConfigSnapshot& outCfg) const {
    const ConfigLoadStatus status = load_status(outCfg);
    return status == ConfigLoadStatus::Loaded ||
           status == ConfigLoadStatus::Migrated ||
           status == ConfigLoadStatus::FutureSchema ||
           status == ConfigLoadStatus::Recovered;
}

bool ConfigStore::save(const RoundlyConfigSnapshot& cfg) const {
    if (readOnly_) return true;
    if (configPath_.empty()) return false;
    if (!validate_config_snapshot(cfg)) return false;

    std::string existingRaw;
    const FileReadStatus existingStatus = read_raw_file_bytes_ex(configPath_, existingRaw);
    if (existingStatus == FileReadStatus::Ok) {
        RoundlyConfigSnapshot diskCfg{};
        if (deserialize_raw_config_from_json(existingRaw, diskCfg)) {
            const uint32_t diskSchema = preset_schema(diskCfg.activePresetIndex);
            if (diskSchema > kPresetSchemaV4) {
                return false;
            }
            if (diskSchema < kPresetSchemaV4 && preset_schema(cfg.activePresetIndex) >= kPresetSchemaV4) {
                // Best-effort pre-schema4 backup: never let a backup failure abort save().
                (void)ensure_backup_pre_schema4(configPath_, existingRaw);
            } else {
                // Keep a rolling .bak of the last valid config for automatic recovery.
                write_rolling_backup_best_effort(configPath_, existingRaw);
            }
        } else {
            // Best-effort preserve corrupt/unparseable bytes before replacing; never block save().
            (void)quarantine_existing_config_file(configPath_);
        }
    } else if (existingStatus == FileReadStatus::EmptyOrOversized || existingStatus == FileReadStatus::Error) {
        // P0-H1: never let a 0-byte, oversized, or unreadable existing file permanently block save().
        (void)quarantine_existing_config_file(configPath_);
    }

    std::string content = serialize_config_to_json(cfg);
    return write_file_atomic(configPath_, content, true);
}

} // namespace roundly::daemon
