#include <Windows.h>

#include "roundly_types.h"
#include "roundly_ipc.h"
#include "roundly_appearance.h"
#include "roundly_preset_codec.h"
#include "roundly_presets.h"
#include "roundly_render_api.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using namespace roundly;

int g_checks = 0;
int g_failures = 0;

void check_impl(bool cond, const char* expr, int line, const char* msg = nullptr) {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        if (msg) {
            std::fprintf(stderr, "FAIL [line %d]: %s (%s)\n", line, msg, expr);
        } else {
            std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        }
    }
}

#define CHECK(cond) check_impl((cond), #cond, __LINE__)
#define CHECK_MSG(cond, msg) check_impl((cond), #cond, __LINE__, (msg))

bool near_eq(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

// ---- Compile-time contract checks: all 19 packed structs + key offsets + IPC 1..20 ----

static_assert(kProtocolVersion == 1u);
static_assert(sizeof(GlassMaterialParams) == 76);
static_assert(sizeof(ElementStyleParams) == 24);
static_assert(sizeof(LayoutGeometryParams) == 144);
static_assert(sizeof(StateRuleOverride) == 224);
static_assert(sizeof(RoundlyConfigSnapshot) == 1804);
static_assert(sizeof(RoundlyShapeRect) == 32);
static_assert(sizeof(RoundlyLayoutFrame) == 2084);
static_assert(sizeof(RoundlyStatusSnapshot) == 144);

static_assert(sizeof(RoundlyIpcHeader) == 16);
static_assert(sizeof(RoundlySurfaceTransferPayload) == 24);
static_assert(sizeof(RoundlyTapHelloPayload) == 40);
static_assert(sizeof(RoundlySelectorRule) == 360);
static_assert(sizeof(RoundlySelectorProfile) == 11644);
static_assert(sizeof(RoundlyRoleHealthPayload) == 56);
static_assert(sizeof(RoundlySurfaceRequestPayload) == 16);

static_assert(sizeof(RoundlyMonitorQueryPayload) == 12);
static_assert(sizeof(RoundlyWallpaperAnalysisPayload) == 72);
static_assert(offsetof(RoundlyWallpaperAnalysisPayload, workerEpoch) == 16);
static_assert(offsetof(RoundlyWallpaperAnalysisPayload, dominantL) == 40);
static_assert(sizeof(RoundlyMonitorAppearancePayload) == 244);
static_assert(offsetof(RoundlyMonitorAppearancePayload, analysis) == 48);
static_assert(offsetof(RoundlyMonitorAppearancePayload, material) == 120);
static_assert(offsetof(RoundlyMonitorAppearancePayload, tintR) == 196);
static_assert(offsetof(RoundlyMonitorAppearancePayload, maxBackgroundY) == 240);
static_assert(sizeof(RoundlyWallpaperAnalysisChangedPayload) == 32);

static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::GetWallpaperAnalysis) == 17u);
static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::SetMonitorAppearance) == 18u);
static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::WallpaperAnalysisChanged) == 19u);
static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::GetMonitorAppearance) == 20u);
static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::TransferSurfaceV2) == 29u);
static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::GetPresentedSurface) == 30u);
static_assert(static_cast<uint32_t>(RoundlyIpcMsgType::PresentedSurface) == 31u);
static_assert(sizeof(SurfaceKey) == 20u);
static_assert(offsetof(SurfaceKey, workerEpoch) == 0u);
static_assert(offsetof(SurfaceKey, monitorKey) == 8u);
static_assert(offsetof(SurfaceKey, surfaceGeneration) == 12u);
static_assert(sizeof(RoundlySurfaceTransferV2Payload) == 60u);
static_assert(offsetof(RoundlySurfaceTransferV2Payload, key) == 8u);
static_assert(offsetof(RoundlySurfaceTransferV2Payload, transferSerial) == 32u);
static_assert(offsetof(RoundlySurfaceTransferV2Payload, surfaceHandleValue) == 40u);
static_assert(sizeof(RoundlyPresentedSurfacePayload) == 64u);
static_assert(offsetof(RoundlyPresentedSurfacePayload, key) == 8u);
static_assert(offsetof(RoundlyPresentedSurfacePayload, presentCount) == 32u);
static_assert(offsetof(RoundlyPresentedSurfacePayload, layoutSignature) == 40u);
static_assert(offsetof(RoundlyPresentedSurfacePayload, backdropSource) == 60u);

std::string read_text_file(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::filesystem::path find_fixture_file(const char* relPath) {
#ifdef ROUNDLY_SOURCE_DIR
    {
        const std::filesystem::path candidate = std::filesystem::path(ROUNDLY_SOURCE_DIR) / relPath;
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
    }
#endif
    std::filesystem::path cur = std::filesystem::current_path();
    for (int depth = 0; depth < 6; ++depth) {
        const std::filesystem::path candidate = cur / relPath;
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
        if (!cur.has_parent_path()) {
            break;
        }
        cur = cur.parent_path();
    }
    return {};
}

uint32_t parse_hex_u32(const std::string& hexStr) {
    return static_cast<uint32_t>(std::strtoul(hexStr.c_str(), nullptr, 16));
}

bool extract_json_string_after(const std::string& text, size_t startPos, const char* key, std::string& out) {
    const std::string pat = std::string("\"") + key + "\"";
    const size_t kpos = text.find(pat, startPos);
    if (kpos == std::string::npos) return false;
    const size_t colon = text.find(':', kpos + pat.size());
    if (colon == std::string::npos) return false;
    const size_t q1 = text.find('"', colon + 1);
    if (q1 == std::string::npos) return false;
    const size_t q2 = text.find('"', q1 + 1);
    if (q2 == std::string::npos) return false;
    out = text.substr(q1 + 1, q2 - q1 - 1);
    return true;
}

bool extract_json_number_after(const std::string& text, size_t startPos, const char* key, double& out) {
    const std::string pat = std::string("\"") + key + "\"";
    const size_t kpos = text.find(pat, startPos);
    if (kpos == std::string::npos) return false;
    const size_t colon = text.find(':', kpos + pat.size());
    if (colon == std::string::npos) return false;
    size_t pos = colon + 1;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
    char* endPtr = nullptr;
    out = std::strtod(text.c_str() + pos, &endPtr);
    return endPtr != (text.c_str() + pos);
}

bool extract_json_bool_after(const std::string& text, size_t startPos, const char* key, bool& out) {
    const std::string pat = std::string("\"") + key + "\"";
    const size_t kpos = text.find(pat, startPos);
    if (kpos == std::string::npos) return false;
    const size_t colon = text.find(':', kpos + pat.size());
    if (colon == std::string::npos) return false;
    size_t pos = colon + 1;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
    if (text.compare(pos, 4, "true") == 0) {
        out = true;
        return true;
    }
    if (text.compare(pos, 5, "false") == 0) {
        out = false;
        return true;
    }
    return false;
}

bool extract_json_vec2_after(const std::string& text, size_t startPos, const char* key, float& outX, float& outY) {
    const std::string pat = std::string("\"") + key + "\"";
    const size_t kpos = text.find(pat, startPos);
    if (kpos == std::string::npos) return false;
    const size_t bracket = text.find('[', kpos + pat.size());
    if (bracket == std::string::npos) return false;
    const char* begin = text.c_str() + bracket + 1;
    char* endPtr = nullptr;
    const double x = std::strtod(begin, &endPtr);
    if (endPtr == begin) return false;
    const size_t comma = text.find(',', static_cast<size_t>(endPtr - text.c_str()));
    if (comma == std::string::npos) return false;
    const char* begin2 = text.c_str() + comma + 1;
    const double y = std::strtod(begin2, &endPtr);
    if (endPtr == begin2) return false;
    outX = static_cast<float>(x);
    outY = static_cast<float>(y);
    return true;
}

bool extract_json_vec3_after(const std::string& text, size_t startPos, const char* key, float& outX, float& outY, float& outZ) {
    const std::string pat = std::string("\"") + key + "\"";
    const size_t kpos = text.find(pat, startPos);
    if (kpos == std::string::npos) return false;
    const size_t bracket = text.find('[', kpos + pat.size());
    if (bracket == std::string::npos) return false;
    const char* p = text.c_str() + bracket + 1;
    char* endPtr = nullptr;
    double vals[3] = {0.0, 0.0, 0.0};
    for (int i = 0; i < 3; ++i) {
        vals[i] = std::strtod(p, &endPtr);
        if (endPtr == p) return false;
        p = endPtr;
        if (i < 2) {
            while (*p && *p != ',') ++p;
            if (*p == ',') ++p;
        }
    }
    outX = static_cast<float>(vals[0]);
    outY = static_cast<float>(vals[1]);
    outZ = static_cast<float>(vals[2]);
    return true;
}

std::vector<std::string> json_array_objects_after(const std::string& text, const char* arrayKey) {
    std::vector<std::string> out;
    const std::string pat = std::string("\"") + arrayKey + "\"";
    const size_t kpos = text.find(pat);
    if (kpos == std::string::npos) return out;
    const size_t bracket = text.find('[', kpos + pat.size());
    if (bracket == std::string::npos) return out;
    int depth = 0;
    bool inStr = false;
    bool esc = false;
    size_t objStart = std::string::npos;
    for (size_t i = bracket + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (inStr) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; continue; }
        if (c == '{') {
            if (depth == 0) objStart = i;
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0 && objStart != std::string::npos) {
                out.push_back(text.substr(objStart, i - objStart + 1));
                objStart = std::string::npos;
            }
        } else if (c == ']' && depth == 0) {
            break;
        }
    }
    return out;
}

std::string json_object_for_id(const std::string& text, const std::string& id) {
    const std::string pat = "\"id\": \"" + id + "\"";
    const size_t idPos = text.find(pat);
    if (idPos == std::string::npos) return {};
    const size_t open = text.rfind('{', idPos);
    if (open == std::string::npos) return {};
    int depth = 0;
    bool inStr = false;
    bool esc = false;
    for (size_t i = open; i < text.size(); ++i) {
        const char c = text[i];
        if (inStr) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; continue; }
        if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0) {
                return text.substr(open, i - open + 1);
            }
        }
    }
    return {};
}

std::vector<uint8_t> make_solid_bgra(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255u) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    for (size_t i = 0; i < buf.size(); i += 4u) {
        buf[i + 0] = b;
        buf[i + 1] = g;
        buf[i + 2] = r;
        buf[i + 3] = a;
    }
    return buf;
}

void test_ipc_contracts() {
    RoundlyMonitorQueryPayload q{};
    q.version = kAppearancePayloadVersion;
    q.sizeBytes = sizeof(RoundlyMonitorQueryPayload);
    q.monitorKey = 128u;
    CHECK(sizeof(q) == 12u);

    RoundlyWallpaperAnalysisPayload a{};
    a.version = kAppearancePayloadVersion;
    a.sizeBytes = sizeof(RoundlyWallpaperAnalysisPayload);
    a.monitorKey = 64u;
    a.flags = kAnalysisValid | kAnalysisHasHue | kAnalysisHasStrip | kAnalysisHasLuma;
    a.workerEpoch = 0x01DB4F2A11223344ull;
    a.generation = 0x0000000089ABCDEFull;
    a.colorSource = static_cast<uint32_t>(WallpaperColorSource::StaticWallpaper);
    a.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
    a.dominantL = 0.62f;
    a.dominantA = -0.05f;
    a.dominantB = -0.11f;
    a.confidence = 0.85f;
    a.stripLumaP10 = 0.12f;
    a.stripLumaP50 = 0.34f;
    a.stripLumaP90 = 0.78f;
    a.startupGpuMs = 1.25f;

    CHECK(is_valid_wallpaper_analysis_payload(a));

    std::array<uint8_t, sizeof(RoundlyWallpaperAnalysisPayload)> rawAnalysis{};
    std::memcpy(rawAnalysis.data(), &a, sizeof(a));
    uint64_t readEpoch = 0;
    uint64_t readGen = 0;
    std::memcpy(&readEpoch, rawAnalysis.data() + 16, sizeof(readEpoch));
    std::memcpy(&readGen, rawAnalysis.data() + 24, sizeof(readGen));
    CHECK(readEpoch == 0x01DB4F2A11223344ull);
    CHECK(readGen == 0x0000000089ABCDEFull);

    // Negative validator checks
    {
        auto bad = a;
        bad.version = 2u;
        CHECK(!is_valid_wallpaper_analysis_payload(bad));
        bad = a;
        bad.sizeBytes = 68u;
        CHECK(!is_valid_wallpaper_analysis_payload(bad));
        bad = a;
        bad.dominantL = std::numeric_limits<float>::quiet_NaN();
        CHECK(!is_valid_wallpaper_analysis_payload(bad));
        bad = a;
        bad.stripLumaP10 = 0.50f;
        bad.stripLumaP50 = 0.30f;
        CHECK(!is_valid_wallpaper_analysis_payload(bad));
        bad = a;
        bad.stripLumaP90 = std::numeric_limits<float>::infinity();
        CHECK(!is_valid_wallpaper_analysis_payload(bad));
    }

    RoundlyMonitorAppearancePayload app{};
    app.version = kAppearancePayloadVersion;
    app.sizeBytes = sizeof(RoundlyMonitorAppearancePayload);
    app.daemonEpoch = 0x01DB4F2B55667788ull;
    app.serial = 0xFEDCBA9876543210ull;
    app.configRevision = 42u;
    app.activeState = static_cast<uint32_t>(DynamicStateId::VisibleWindow);
    app.effectiveTier = static_cast<uint32_t>(RenderTier::T3_LiveExact);
    app.flags = kAppearanceAdaptive | kAppearanceTintApplied | kAppearanceSurfaceReady;
    app.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
    app.phase = static_cast<uint32_t>(AppearancePhase::ApplyTap);
    app.analysis = a;
    app.material = make_material(MaterialId::LiquidGlass, 35u);
    app.tintR = 0.18f;
    app.tintG = 0.25f;
    app.tintB = 0.32f;
    app.tintOpacity = 0.14f;
    app.luminosityOpacity = 0.24f;
    app.noiseOpacity = 0.0f;
    app.strokeR = 1.0f;
    app.strokeG = 1.0f;
    app.strokeB = 1.0f;
    app.strokeOpacity = 0.22f;
    app.minBackgroundY = 0.0f;
    app.maxBackgroundY = 0.183f;

    CHECK(is_valid_monitor_appearance_payload(app));

    {
        auto lumaApp = app;
        lumaApp.flags |= kAppearanceLumaAdapted | kAppearanceLumaLightBg | kAppearanceLumaDarkBg;
        CHECK(is_valid_monitor_appearance_payload(lumaApp));
    }

    std::array<uint8_t, sizeof(RoundlyMonitorAppearancePayload)> rawApp{};
    std::memcpy(rawApp.data(), &app, sizeof(app));
    uint64_t readDaemonEpoch = 0;
    uint64_t readSerial = 0;
    uint64_t readNestedEpoch = 0;
    float readMaxY = 0.0f;
    std::memcpy(&readDaemonEpoch, rawApp.data() + 8, sizeof(readDaemonEpoch));
    std::memcpy(&readSerial, rawApp.data() + 16, sizeof(readSerial));
    std::memcpy(&readNestedEpoch, rawApp.data() + 48 + 16, sizeof(readNestedEpoch));
    std::memcpy(&readMaxY, rawApp.data() + 240, sizeof(readMaxY));
    CHECK(readDaemonEpoch == 0x01DB4F2B55667788ull);
    CHECK(readSerial == 0xFEDCBA9876543210ull);
    CHECK(readNestedEpoch == 0x01DB4F2A11223344ull);
    CHECK(near_eq(readMaxY, 0.183f));

    {
        auto badApp = app;
        badApp.tintR = std::numeric_limits<float>::quiet_NaN();
        CHECK(!is_valid_monitor_appearance_payload(badApp));
        badApp = app;
        badApp.analysis.stripLumaP50 = 0.90f;
        badApp.analysis.stripLumaP90 = 0.80f;
        CHECK(!is_valid_monitor_appearance_payload(badApp));
    }

    RoundlyWallpaperAnalysisChangedPayload ch{};
    ch.version = kAppearancePayloadVersion;
    ch.sizeBytes = sizeof(ch);
    ch.monitorKey = 64u;
    ch.changeFlags = kWallpaperImageChanged | kWallpaperLayoutChanged;
    ch.workerEpoch = 0x1122334455667788ull;
    ch.generation = 99ull;
    std::array<uint8_t, sizeof(ch)> rawChanged{};
    std::memcpy(rawChanged.data(), &ch, sizeof(ch));
    uint64_t chEpoch = 0;
    uint64_t chGen = 0;
    std::memcpy(&chEpoch, rawChanged.data() + 16, sizeof(chEpoch));
    std::memcpy(&chGen, rawChanged.data() + 24, sizeof(chGen));
    CHECK(chEpoch == 0x1122334455667788ull);
    CHECK(chGen == 99ull);
}

void test_schema4_codec_and_sweep(const std::string& migrationJson) {
    CHECK(kPrimaryMaterials.size() == 5u);
    CHECK(kPrimaryMaterials[0] == MaterialId::LiquidGlass);
    CHECK(kPrimaryMaterials[1] == MaterialId::Mica);
    CHECK(kPrimaryMaterials[2] == MaterialId::MicaAlt);
    CHECK(kPrimaryMaterials[3] == MaterialId::Acrylic);
    CHECK(kPrimaryMaterials[4] == MaterialId::Blur);

    // Invalid IDs vs valid IDs
    for (uint32_t id = 0u; id < 20u; ++id) {
        const bool expected = (id == 0u || id == 5u || id == 6u || id == 7u || id == 8u || id == 9u || id == 10u);
        CHECK(is_valid_material_id(id) == expected);
    }

    // Golden vectors from spec & fixture JSON (bits 16..17 are retired/inert and always 0 on encode)
    const std::array<uint32_t, 7> goldenCodes = {
        0x04000000u,
        0x04043200u,
        0x04043200u,
        0x04000008u,
        0x04040009u,
        0x04000007u,
        0x0400FF06u
    };
    CHECK(encode_preset_schema4(MaterialId::LiquidGlass, 0u, CompactDockPref::ThemeDefault, false) == goldenCodes[0]);
    CHECK(encode_preset_schema4(MaterialId::LiquidGlass, 50u, CompactDockPref::ThemeDefault, true) == goldenCodes[1]);
    CHECK(encode_preset_schema4(MaterialId::LiquidGlass, 50u, CompactDockPref::ExplicitOn, true) == goldenCodes[2]);
    CHECK(encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ThemeDefault, false) == goldenCodes[3]);
    CHECK(encode_preset_schema4(MaterialId::MicaAlt, 0u, CompactDockPref::ThemeDefault, true) == goldenCodes[4]);
    CHECK(encode_preset_schema4(MaterialId::Blur, 0u, CompactDockPref::ExplicitOff, false) == goldenCodes[5]);
    CHECK(encode_preset_schema4(MaterialId::Acrylic, kVariantCustom, CompactDockPref::ThemeDefault, false) == goldenCodes[6]);

    // Legacy non-zero compact bits (16..17) still decode cleanly without error.
    {
        const DecodedMaterialCode legacyOn = decode_material_code(0x04063200u);
        CHECK(legacyOn.valid && !legacyOn.isFutureSchema && legacyOn.materialId == MaterialId::LiquidGlass &&
              legacyOn.variant == 50u && legacyOn.compactPref == CompactDockPref::ExplicitOn &&
              legacyOn.adaptiveWallpaperColor == true);
        const DecodedMaterialCode legacyOff = decode_material_code(0x04010007u);
        CHECK(legacyOff.valid && !legacyOff.isFutureSchema && legacyOff.materialId == MaterialId::Blur &&
              legacyOff.variant == 0u && legacyOff.compactPref == CompactDockPref::ExplicitOff &&
              legacyOff.adaptiveWallpaperColor == false);
    }

    // Check fixture JSON schema4Vectors parity
    CHECK(!migrationJson.empty());
    size_t searchPos = migrationJson.find("\"schema4Vectors\"");
    CHECK(searchPos != std::string::npos);
    for (size_t i = 0; i < goldenCodes.size(); ++i) {
        std::string codeHex;
        double matId = -1.0, var = -1.0, cp = -1.0;
        bool adapt = false;
        CHECK(extract_json_string_after(migrationJson, searchPos, "codeHex", codeHex));
        CHECK(extract_json_number_after(migrationJson, searchPos, "materialId", matId));
        CHECK(extract_json_number_after(migrationJson, searchPos, "variant", var));
        CHECK(extract_json_number_after(migrationJson, searchPos, "compactPref", cp));
        CHECK(extract_json_bool_after(migrationJson, searchPos, "adaptiveWallpaperColor", adapt));

        const uint32_t parsedCode = parse_hex_u32(codeHex);
        CHECK(parsedCode == goldenCodes[i]);
        const DecodedMaterialCode dec = decode_material_code(parsedCode);
        CHECK(dec.valid && !dec.isFutureSchema);
        CHECK(static_cast<uint32_t>(dec.materialId) == static_cast<uint32_t>(matId));
        CHECK(dec.variant == static_cast<uint32_t>(var));
        CHECK(static_cast<uint32_t>(dec.compactPref) == static_cast<uint32_t>(cp));
        CHECK(dec.adaptiveWallpaperColor == adapt);

        searchPos = migrationJson.find("adaptiveWallpaperColor", searchPos) + 20;
    }

    // Cartesian sweep: 7 materials x 5 variants x 4 compactPrefs x 2 adaptives x 4 modes
    const std::array<MaterialId, 7> mats = {
        MaterialId::LiquidGlass, MaterialId::Clear, MaterialId::Acrylic,
        MaterialId::Blur, MaterialId::Mica, MaterialId::MicaAlt, MaterialId::Solid
    };
    const std::array<uint32_t, 5> variants = { 0u, 35u, 50u, 100u, kVariantCustom };
    const std::array<CompactDockPref, 4> prefs = {
        CompactDockPref::ThemeDefault, CompactDockPref::ExplicitOff,
        CompactDockPref::ExplicitOn, CompactDockPref::Reserved
    };
    const std::array<LayoutMode, 4> modes = {
        LayoutMode::Docked, LayoutMode::ChromebookPill,
        LayoutMode::Islands, LayoutMode::IndividualElements
    };

    for (MaterialId mat : mats) {
        for (uint32_t var : variants) {
            for (CompactDockPref pref : prefs) {
                for (bool adapt : { false, true }) {
                    const uint32_t code = encode_preset_schema4(mat, var, pref, adapt);
                    CHECK((code & kPresetReservedMask) == 0u);
                    CHECK((code & kPresetCompactPrefMask) == 0u);
                    CHECK(preset_schema(code) == kPresetSchemaV4);
                    const DecodedMaterialCode d = decode_material_code(code);
                    CHECK(d.schema == kPresetSchemaV4);
                    CHECK(d.valid);
                    CHECK(!d.isFutureSchema);
                    CHECK(d.materialId == mat);
                    CHECK(d.variant == var);
                    CHECK(d.compactPref == CompactDockPref::ThemeDefault);
                    CHECK(d.adaptiveWallpaperColor == adapt);

                    const uint32_t toggledAdapt = with_adaptive_wallpaper_color(code, !adapt);
                    CHECK((toggledAdapt & kPresetCompactPrefMask) == 0u);
                    CHECK(decode_material_code(toggledAdapt).adaptiveWallpaperColor == !adapt);
                    CHECK(decode_material_code(toggledAdapt).compactPref == CompactDockPref::ThemeDefault);

                    const uint32_t flippedCompact = with_compact_pref(code, CompactDockPref::ExplicitOff);
                    CHECK((flippedCompact & kPresetCompactPrefMask) == 0u);
                    CHECK(decode_material_code(flippedCompact).compactPref == CompactDockPref::ThemeDefault);
                    CHECK(decode_material_code(flippedCompact).adaptiveWallpaperColor == adapt);

                    for (LayoutMode mode : modes) {
                        // R13 Wave 1B: resolve_compact_dock_enabled is inert — always false.
                        CHECK(!resolve_compact_dock_enabled(code, mode));
                    }
                }
            }
        }
    }

    // MotionProfile (Calm Mode) bits 19..20: all 3 valid values, reserved 3 -> Fluid,
    // future schema preservation, and round-trip across every material/variant/compactPref/adaptive.
    {
        const std::array<MotionProfile, 3> motionProfiles = {
            MotionProfile::Fluid, MotionProfile::Calm, MotionProfile::Instant
        };
        const uint32_t expectedBits[3] = { 0x00000000u, 0x00080000u, 0x00100000u };
        for (size_t pi = 0; pi < motionProfiles.size(); ++pi) {
            const MotionProfile prof = motionProfiles[pi];
            CHECK((static_cast<uint32_t>(prof) << kPresetMotionProfileShift) == expectedBits[pi]);
            for (MaterialId mat : mats) {
                for (uint32_t var : variants) {
                    for (CompactDockPref pref : prefs) {
                        for (bool adapt : { false, true }) {
                            const uint32_t code = encode_preset_schema4(mat, var, pref, adapt, prof);
                            CHECK((code & kPresetReservedMask) == 0u);
                            CHECK((code & kPresetCompactPrefMask) == 0u);
                            CHECK((code & kPresetMotionProfileMask) == expectedBits[pi]);
                            CHECK(preset_schema(code) == kPresetSchemaV4);
                            const DecodedMaterialCode d = decode_material_code(code);
                            CHECK(d.valid && !d.isFutureSchema);
                            CHECK(d.materialId == mat);
                            CHECK(d.variant == var);
                            CHECK(d.adaptiveWallpaperColor == adapt);
                            CHECK(d.compactPref == CompactDockPref::ThemeDefault);
                            CHECK(d.motionProfile == prof);
                            CHECK(preset_motion_profile(code) == prof);
                            CHECK(decode_material_code(with_adaptive_wallpaper_color(code, !adapt)).motionProfile == prof);
                            CHECK(decode_material_code(with_compact_pref(code, CompactDockPref::ExplicitOff)).motionProfile == prof);
                            CHECK(decode_material_code(with_material(code, MaterialId::Mica, 0u)).motionProfile == prof);
                            const MotionProfile nextProf = motionProfiles[(pi + 1u) % motionProfiles.size()];
                            CHECK(decode_material_code(with_motion_profile(code, nextProf)).motionProfile == nextProf);
                        }
                    }
                }
            }
        }
        // Reserved raw value 3 sanitizes to Fluid.
        const uint32_t reservedMotion = 0x04000000u | (3u << kPresetMotionProfileShift);
        CHECK(decode_material_code(reservedMotion).motionProfile == MotionProfile::Fluid);
        CHECK(sanitize_motion_profile(3u) == MotionProfile::Fluid);
        CHECK(with_motion_profile(0x04000000u, static_cast<MotionProfile>(3u)) == 0x04000000u);
        // Legacy / v1..v3 always decode to Fluid even when bits 19..20 are set.
        for (uint32_t schema : { kPresetSchemaV1, kPresetSchemaV2, kPresetSchemaV3 }) {
            const uint32_t legacy = (schema << kPresetSchemaShift) | (1u << kPresetMotionProfileShift);
            CHECK(decode_material_code(legacy).motionProfile == MotionProfile::Fluid);
        }
        // Future schema preserves bits and with_motion_profile is a no-op.
        const uint32_t futureMotion = 0x05000000u | (2u << kPresetMotionProfileShift);
        CHECK(decode_material_code(futureMotion).isFutureSchema);
        CHECK(decode_material_code(futureMotion).motionProfile == MotionProfile::Instant);
        CHECK(with_motion_profile(futureMotion, MotionProfile::Calm) == futureMotion);
        CHECK(with_adaptive_wallpaper_color(futureMotion, true) == futureMotion);
        CHECK(with_material(futureMotion, MaterialId::Mica, 0u) == futureMotion);
        CHECK(with_compact_pref_v4(futureMotion, CompactDockPref::ExplicitOn) == futureMotion);
    }

    // Clamp >100 (except 0xFF) for LiquidGlass
    CHECK(decode_material_code(encode_preset_schema4(MaterialId::LiquidGlass, 150u)).variant == 100u);
    // Future schema untouched
    CHECK(with_compact_pref(0x05020008u, CompactDockPref::ExplicitOff) == 0x05020008u);

    // ApplyPreset validation across Legacy (0), Schema 1..3, Schema 4, and Future (>=5)
    for (uint32_t raw = 0u; raw <= 10u; ++raw) {
        CHECK(is_valid_apply_preset_code(raw) == (raw <= 7u));
    }
    for (uint32_t s12 : { kPresetSchemaV1, kPresetSchemaV2 }) {
        for (uint32_t low = 0u; low <= 12u; ++low) {
            const uint32_t code = (s12 << kPresetSchemaShift) | low;
            const bool expected = (low <= 6u) && (low != kReservedRemovedAeroThemeId);
            CHECK(is_valid_apply_preset_code(code) == expected);
        }
    }
    for (uint32_t low = 0u; low <= 12u; ++low) {
        const uint32_t v3Code = (kPresetSchemaV3 << kPresetSchemaShift) | low;
        CHECK(is_valid_apply_preset_code(v3Code) == (low == 0u || (low >= 2u && low <= 6u)));
        const uint32_t v4Code = (kPresetSchemaV4 << kPresetSchemaShift) | low;
        CHECK(is_valid_apply_preset_code(v4Code) == is_valid_material_id(low));
        const uint32_t v5Code = (5u << kPresetSchemaShift) | low;
        CHECK(!is_valid_apply_preset_code(v5Code));
    }

    // Legacy preset default layout mapping for ApplyPreset callers
    CHECK(legacy_preset_default_layout(0u) == LayoutMode::Islands);
    CHECK(legacy_preset_default_layout(1u) == LayoutMode::Islands);
    CHECK(legacy_preset_default_layout(2u) == LayoutMode::Islands);
    CHECK(legacy_preset_default_layout(3u) == LayoutMode::ChromebookPill);
    CHECK(legacy_preset_default_layout(4u) == LayoutMode::Islands);
    CHECK(legacy_preset_default_layout(5u) == LayoutMode::IndividualElements);
    CHECK(legacy_preset_default_layout(6u) == LayoutMode::Docked);
    CHECK(legacy_preset_default_layout(7u) == LayoutMode::Islands);
    for (uint32_t s : { kPresetSchemaV1, kPresetSchemaV2, kPresetSchemaV3 }) {
        const uint32_t base = s << kPresetSchemaShift;
        CHECK(legacy_preset_default_layout(base | 0u) == LayoutMode::Islands);
        CHECK(legacy_preset_default_layout(base | 2u) == LayoutMode::ChromebookPill);
        CHECK(legacy_preset_default_layout(base | 3u) == LayoutMode::Islands);
        CHECK(legacy_preset_default_layout(base | 4u) == LayoutMode::IndividualElements);
        CHECK(legacy_preset_default_layout(base | 5u) == LayoutMode::Docked);
        CHECK(legacy_preset_default_layout(base | 6u) == LayoutMode::Islands);
    }
    CHECK(legacy_preset_default_layout(0x04000008u) == LayoutMode::Islands);
}

void test_frost_curve_and_presets(const std::string& appearanceJson) {
    CHECK(!appearanceJson.empty());
    size_t pos = appearanceJson.find("\"frostCurve\"");
    CHECK(pos != std::string::npos);

    for (int idx = 0; idx < 3; ++idx) {
        double level = 0, mk = 0, blur = 0, refr = 0, op = 0, disp = 0, sat = 0;
        CHECK(extract_json_number_after(appearanceJson, pos, "level", level));
        CHECK(extract_json_number_after(appearanceJson, pos, "materialKind", mk));
        CHECK(extract_json_number_after(appearanceJson, pos, "blur", blur));
        CHECK(extract_json_number_after(appearanceJson, pos, "refraction", refr));
        CHECK(extract_json_number_after(appearanceJson, pos, "tintOpacity", op));
        CHECK(extract_json_number_after(appearanceJson, pos, "dispersion", disp));
        CHECK(extract_json_number_after(appearanceJson, pos, "saturation", sat));

        const GlassMaterialParams m = make_liquid_glass_material(static_cast<uint8_t>(level));
        CHECK(m.material == static_cast<uint32_t>(mk));
        CHECK(near_eq(m.blur, static_cast<float>(blur), 1e-3f));
        CHECK(near_eq(m.refraction, static_cast<float>(refr), 1e-3f));
        CHECK(near_eq(m.tintOpacity, static_cast<float>(op), 1e-3f));
        CHECK(near_eq(m.dispersion, static_cast<float>(disp), 1e-3f));
        CHECK(near_eq(m.saturation, static_cast<float>(sat), 1e-3f));
        CHECK(near_eq(m.tintR, 0x22 / 255.0f));
        CHECK(near_eq(m.tintG, 0x30 / 255.0f));
        CHECK(near_eq(m.tintB, 0x3D / 255.0f));

        pos = appearanceJson.find("saturation", pos) + 10;
    }

    // Strict monotonicity and smooth transition across 49 -> 50 -> 51 (zero step jump!)
    GlassMaterialParams prev = make_liquid_glass_material(0u);
    CHECK(prev.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos26));
    for (uint8_t level = 1u; level <= 100u; ++level) {
        const GlassMaterialParams cur = make_liquid_glass_material(level);
        CHECK(cur.blur > prev.blur);
        CHECK(cur.tintOpacity > prev.tintOpacity);
        CHECK(cur.refraction < prev.refraction);
        CHECK(cur.dispersion < prev.dispersion);
        CHECK(cur.saturation < prev.saturation);
        CHECK(cur.material == static_cast<uint32_t>(
            level >= 50u ? MaterialKind::LiquidGlassIos27 : MaterialKind::LiquidGlassIos26));
        prev = cur;
    }

    const GlassMaterialParams f49 = make_liquid_glass_material(49u);
    const GlassMaterialParams f50 = make_liquid_glass_material(50u);
    const GlassMaterialParams f51 = make_liquid_glass_material(51u);
    CHECK(std::fabs((f50.blur - f49.blur) - (f51.blur - f50.blur)) < 0.01f);
    CHECK(std::fabs((f50.tintOpacity - f49.tintOpacity) - (f51.tintOpacity - f50.tintOpacity)) < 0.002f);
    CHECK(std::fabs((f50.refraction - f49.refraction) - (f51.refraction - f50.refraction)) < 0.002f);

    // make_default_config & material/layout orthogonality
    RoundlyConfigSnapshot defCfg = make_default_config();
    CHECK(defCfg.activePresetIndex == 0x04001C00u);
    CHECK(decode_material_code(defCfg.activePresetIndex).variant == 28u);
    CHECK(near_eq(defCfg.baseMaterial.blur, make_liquid_glass_material(28u).blur));
    CHECK(defCfg.baseLayout.mode == static_cast<uint32_t>(LayoutMode::Islands));
    CHECK(!resolve_compact_dock_enabled(defCfg.activePresetIndex, LayoutMode::Islands));
    CHECK(!decode_material_code(defCfg.activePresetIndex).adaptiveWallpaperColor);

    // Parity checks for make_material_clear (lightDir), make_material_acrylic, frost default 28u, and MotionProfile
    {
        const GlassMaterialParams clr = make_material_clear();
        CHECK(clr.material == static_cast<uint32_t>(MaterialKind::Clear));
        CHECK(clr.preferredTier == static_cast<uint32_t>(RenderTier::T0_Static));
        CHECK(near_eq(clr.lightDirX, -0.52f) && near_eq(clr.lightDirY, -0.85f));
        const GlassMaterialParams acr = make_material_acrylic();
        CHECK(acr.material == static_cast<uint32_t>(MaterialKind::Acrylic));
        CHECK(acr.preferredTier == static_cast<uint32_t>(RenderTier::Auto));
        CHECK(near_eq(acr.blur, 22.0f) && near_eq(acr.saturation, 1.18f) && near_eq(acr.tintOpacity, 0.22f));
        CHECK(kDefaultLiquidFrostVariant == 28u);
        const RoundlyConfigSnapshot calmCfg = make_material_config(
            MaterialId::Mica, LayoutMode::Islands, kVariantDefault,
            CompactDockPref::ExplicitOn, true, MotionProfile::Calm);
        CHECK((calmCfg.activePresetIndex & kPresetCompactPrefMask) == 0u);
        CHECK(preset_motion_profile(calmCfg.activePresetIndex) == MotionProfile::Calm);
    }

    RoundlyConfigSnapshot ortho = defCfg;
    ortho.activePresetIndex = with_adaptive_wallpaper_color(
        with_motion_profile(ortho.activePresetIndex, MotionProfile::Calm), true);
    ortho.baseLayout.sizeMode = static_cast<uint32_t>(TaskbarSizeMode::Custom);
    ortho.baseLayout.customThicknessPx = 56.0f;
    ortho.baseLayout.clickThroughBetweenIcons = 1u;
    ortho.baseLayout.fittsEdgeExtend = 0u;
    ortho.states[static_cast<size_t>(DynamicStateId::StartOpen)].enabled = 1u;
    ortho.states[static_cast<size_t>(DynamicStateId::StartOpen)].material.tintR = 0.77f;

    apply_material_selection(ortho, MaterialId::MicaAlt, 0u);
    CHECK(decode_material_code(ortho.activePresetIndex).materialId == MaterialId::MicaAlt);
    CHECK(decode_material_code(ortho.activePresetIndex).compactPref == CompactDockPref::ThemeDefault);
    CHECK(decode_material_code(ortho.activePresetIndex).motionProfile == MotionProfile::Calm);
    CHECK(decode_material_code(ortho.activePresetIndex).adaptiveWallpaperColor == true);
    CHECK(ortho.baseLayout.mode == static_cast<uint32_t>(LayoutMode::Islands));
    CHECK(near_eq(ortho.baseLayout.customThicknessPx, 56.0f));
    CHECK(ortho.baseLayout.clickThroughBetweenIcons == 1u);
    CHECK(near_eq(ortho.states[static_cast<size_t>(DynamicStateId::StartOpen)].material.tintR, 0.77f));

    apply_layout_selection(ortho, LayoutMode::ChromebookPill);
    CHECK(ortho.baseLayout.mode == static_cast<uint32_t>(LayoutMode::ChromebookPill));
    CHECK(ortho.baseMaterial.material == static_cast<uint32_t>(MaterialKind::MicaAltEmulated));
    CHECK(decode_material_code(ortho.activePresetIndex).adaptiveWallpaperColor == true);
    CHECK(ortho.baseLayout.sizeMode == static_cast<uint32_t>(TaskbarSizeMode::Custom));
    CHECK(near_eq(ortho.baseLayout.customThicknessPx, 56.0f));
    CHECK(ortho.baseLayout.clickThroughBetweenIcons == 1u);
    CHECK(ortho.baseLayout.fittsEdgeExtend == 0u);
    CHECK(ortho.baseLayout.styleTrayOverflow == 0u);
    CHECK(near_eq(ortho.states[static_cast<size_t>(DynamicStateId::StartOpen)].material.tintR, 0.77f));
}

void test_migration(const std::string& migrationJson) {
    auto assert_idempotent = [](RoundlyConfigSnapshot& cfg) {
        CHECK(!migrate_config_snapshot(cfg));
    };

    // 1. Legacy 0 -> Liquid 0%
    {
        RoundlyConfigSnapshot c = make_default_config();
        c.activePresetIndex = 0u;
        c.baseMaterial = detail::make_legacy0_ios26();
        c.baseLayout = detail::make_legacy0_layout(LayoutMode::Islands);
        c.baseLayout.capsuleCornerRadius = 15.0f;
        CHECK(migrate_config_snapshot(c));
        CHECK(c.activePresetIndex == 0x04000000u);
        CHECK(near_eq(c.baseLayout.capsuleCornerRadius, 15.0f));
        assert_idempotent(c);
    }

    // 2. Legacy 1 -> Liquid 100%
    {
        RoundlyConfigSnapshot c = make_default_config();
        c.activePresetIndex = 1u;
        c.baseMaterial = detail::make_legacy0_ios27();
        c.baseLayout = detail::make_legacy0_layout(LayoutMode::Islands);
        CHECK(migrate_config_snapshot(c));
        CHECK(c.activePresetIndex == 0x04006400u);
        assert_idempotent(c);
    }

    // 3. Legacy ID 2 -> Acrylic, legacy reflection bit cleared, Docked + compact preserved as ExplicitOn
    {
        RoundlyConfigSnapshot c = make_default_config();
        c.activePresetIndex = 2u;
        c.baseMaterial = detail::make_legacy0_id2();
        c.baseLayout = make_default_layout(LayoutMode::Docked);
        c.baseLayout.styleTrayOverflow = 1u;
        c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 0u;
        c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material = detail::make_legacy0_id2();
        c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material.aeroReflections = 0x3u;
        c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout.styleTrayOverflow = 1u;
        CHECK(migrate_config_snapshot(c));
        CHECK(c.activePresetIndex == 0x04000006u); // compact bits normalized to ThemeDefault
        CHECK(c.baseMaterial.material == static_cast<uint32_t>(MaterialKind::Acrylic));
        CHECK((c.baseMaterial.aeroReflections & 1u) == 0u);
        CHECK(c.baseLayout.mode == static_cast<uint32_t>(LayoutMode::Docked));
        CHECK(c.baseLayout.styleTrayOverflow == 0u);
        CHECK(c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled == 0u);
        CHECK(c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material.material ==
              static_cast<uint32_t>(MaterialKind::Acrylic));
        CHECK(c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material.aeroReflections == 0x2u);
        CHECK(c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].layout.styleTrayOverflow == 0u);
        assert_idempotent(c);
    }

    // 4. Schema 1 ID 1 (0x01000001) & Schema 2 ID 5 Clear (0x02000005)
    {
        RoundlyConfigSnapshot s1 = make_default_config();
        s1.activePresetIndex = 0x01000001u;
        s1.baseMaterial = detail::make_v1001_id1();
        s1.baseLayout = detail::make_v1001_layout(LayoutMode::Docked);
        CHECK(migrate_config_snapshot(s1));
        CHECK(s1.activePresetIndex == 0x04000006u); // compact bits normalized to ThemeDefault
        CHECK(s1.baseMaterial.material == static_cast<uint32_t>(MaterialKind::Acrylic));
        assert_idempotent(s1);

        RoundlyConfigSnapshot s2 = make_default_config();
        s2.activePresetIndex = 0x02000005u;
        s2.baseMaterial = detail::make_v1001_clear(false);
        s2.baseLayout = detail::make_v1001_layout(LayoutMode::Docked);
        CHECK(migrate_config_snapshot(s2));
        CHECK(s2.activePresetIndex == 0x04000005u);
        CHECK(s2.baseMaterial.material == static_cast<uint32_t>(MaterialKind::Clear));
        assert_idempotent(s2);
    }

    // 5. v3 Liquid Glass Frost 50% -> upgrades to Wave 1 #26313B and blur 4.5, keeps variant 50
    {
        RoundlyConfigSnapshot c = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 50u);
        c.activePresetIndex = 0x03003200u;
        // Simulate saved pre-Wave-1 v3 Liquid Glass material parameters:
        c.baseMaterial = detail::make_v3_liquid_glass_material(50u);
        CHECK(migrate_config_snapshot(c));
        CHECK(c.activePresetIndex == 0x04003200u);
        CHECK(near_eq(c.baseMaterial.blur, 4.5f));
        CHECK(near_eq(c.baseMaterial.tintR, 0x22 / 255.0f));
        CHECK(near_eq(c.baseMaterial.tintG, 0x30 / 255.0f));
        CHECK(near_eq(c.baseMaterial.tintB, 0x3D / 255.0f));
        assert_idempotent(c);
    }

    // 6. All 12 factory swatches stripped -> Acrylic variant 0; custom RGB preserved -> variant 0xFF
    for (uint32_t sw = 0u; sw < static_cast<uint32_t>(detail::kLegacyFactorySwatches.size()); ++sw) {
        RoundlyConfigSnapshot c = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
        c.activePresetIndex = 0x03000003u | (sw << 8);
        c.baseMaterial = detail::make_v3_id3_material();
        const auto& swatch = detail::kLegacyFactorySwatches[sw];
        c.baseMaterial.tintR = swatch.r;
        c.baseMaterial.tintG = swatch.g;
        c.baseMaterial.tintB = swatch.b;
        c.baseMaterial.tintOpacity = swatch.isLight ? 0.84f : 0.82f;
        c.baseLayout.capsuleCornerRadius = 7.0f;
        CHECK(migrate_config_snapshot(c));
        CHECK(c.activePresetIndex == 0x04000006u);
        CHECK(near_eq(c.baseMaterial.tintR, 0x2A / 255.0f));
        CHECK(near_eq(c.baseMaterial.blur, 22.0f));
        CHECK(near_eq(c.baseLayout.capsuleCornerRadius, 7.0f));
        assert_idempotent(c);
    }
    {
        RoundlyConfigSnapshot custom = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
        custom.activePresetIndex = 0x03000303u;
        custom.baseMaterial = detail::make_v3_id3_material();
        custom.baseMaterial.tintR = 0xB4 / 255.0f;
        custom.baseMaterial.tintG = 0x3C / 255.0f;
        custom.baseMaterial.tintB = 0x5A / 255.0f;
        custom.baseMaterial.tintOpacity = 0.55f;
        custom.baseLayout.capsuleCornerRadius = 11.0f;
        CHECK(migrate_config_snapshot(custom));
        CHECK(custom.activePresetIndex == 0x0400FF06u);
        CHECK(near_eq(custom.baseMaterial.tintR, 0xB4 / 255.0f));
        CHECK(near_eq(custom.baseMaterial.tintOpacity, 0.55f));
        CHECK(near_eq(custom.baseLayout.capsuleCornerRadius, 11.0f));
        assert_idempotent(custom);
    }

    // 7. v3 ID 4 (IndividualElements) -> preserves sentinel radius 999
    {
        RoundlyConfigSnapshot circles = make_material_config(MaterialId::LiquidGlass, LayoutMode::IndividualElements);
        circles.activePresetIndex = 0x03000004u;
        circles.baseMaterial = detail::make_v3_id4_material();
        CHECK(migrate_config_snapshot(circles));
        CHECK(circles.activePresetIndex == 0x04000000u);
        CHECK(circles.baseLayout.mode == static_cast<uint32_t>(LayoutMode::IndividualElements));
        CHECK(near_eq(circles.baseLayout.capsuleCornerRadius, 999.0f));
        assert_idempotent(circles);
    }

    // 8. v3 ID 6 (ChromebookPill) -> compact bits normalized to 0, layout untouched
    {
        RoundlyConfigSnapshot pillAcrylic = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill);
        pillAcrylic.activePresetIndex = 0x03000006u;
        pillAcrylic.baseMaterial = detail::make_v3_acrylic();
        pillAcrylic.baseLayout.capsuleCornerRadius = 9.0f;
        pillAcrylic.baseLayout.squircleExp = 3.2f;
        pillAcrylic.baseLayout.islandGap = 12.0f;
        CHECK(migrate_config_snapshot(pillAcrylic));
        CHECK(pillAcrylic.activePresetIndex == 0x04000006u); // compact bits normalized to ThemeDefault
        CHECK(!resolve_compact_dock_enabled(pillAcrylic.activePresetIndex, LayoutMode::ChromebookPill));
        CHECK(near_eq(pillAcrylic.baseLayout.capsuleCornerRadius, 9.0f));
        assert_idempotent(pillAcrylic);
    }

    // 9. Manual MaterialKind honored (MicaEmulated, MicaAltEmulated, WindowsBlur, Solid, Clear)
    {
        const std::array<std::pair<MaterialKind, MaterialId>, 5> manualKinds = {{
            { MaterialKind::MicaEmulated, MaterialId::Mica },
            { MaterialKind::MicaAltEmulated, MaterialId::MicaAlt },
            { MaterialKind::WindowsBlur, MaterialId::Blur },
            { MaterialKind::Solid, MaterialId::Solid },
            { MaterialKind::Clear, MaterialId::Clear }
        }};
        for (const auto& kv : manualKinds) {
            RoundlyConfigSnapshot c = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
            c.activePresetIndex = 0x03000006u;
            c.baseMaterial = make_material(kv.second);
            c.baseMaterial.material = static_cast<uint32_t>(kv.first);
            CHECK(migrate_config_snapshot(c));
            CHECK(decode_material_code(c.activePresetIndex).materialId == kv.second);
            assert_idempotent(c);
        }
    }

    // 9b. R14-W4 (Opus B2): unmodified v1.3 Schema v4 factory configs upgrade cleanly to the
    // R14-W4 recipes (no false customOverride), preserving preferredTier and enabled.
    {
        // Legacy v1.3 recipes match the documented pre-R14-W4 factory values.
        const GlassMaterialParams legLiquid = detail::make_legacy_v4_r13_material(
            MaterialId::LiquidGlass, 35u, static_cast<uint32_t>(RenderTier::T2_BakedExact));
        CHECK(near_eq(legLiquid.tintR, 0x26 / 255.0f));
        CHECK(near_eq(legLiquid.tintG, 0x31 / 255.0f));
        CHECK(near_eq(legLiquid.tintB, 0x3B / 255.0f));
        CHECK(near_eq(legLiquid.blur, detail::eval_quad(1.2f, 4.5f, 10.0f, 0.35f), 1e-4f));
        CHECK(near_eq(legLiquid.rimDarkening, detail::lerpf(0.045f, 0.14f, 0.35f), 1e-4f));
        const GlassMaterialParams legMica = detail::make_legacy_v4_r13_material(
            MaterialId::Mica, 0u, static_cast<uint32_t>(RenderTier::Auto));
        CHECK(near_eq(legMica.tintR, 0x20 / 255.0f) && near_eq(legMica.tintOpacity, 0.80f) &&
              near_eq(legMica.saturation, 1.00f));
        const GlassMaterialParams legMicaAlt = detail::make_legacy_v4_r13_material(
            MaterialId::MicaAlt, 0u, static_cast<uint32_t>(RenderTier::Auto));
        CHECK(near_eq(legMicaAlt.tintR, 0x12 / 255.0f) && near_eq(legMicaAlt.tintOpacity, 0.55f) &&
              near_eq(legMicaAlt.saturation, 1.00f));
        const GlassMaterialParams legAcrylic = detail::make_legacy_v4_r13_material(
            MaterialId::Acrylic, 0u, static_cast<uint32_t>(RenderTier::Auto));
        CHECK(near_eq(legAcrylic.tintR, 0x2C / 255.0f) && near_eq(legAcrylic.tintOpacity, 0.15f) &&
              near_eq(legAcrylic.blur, 16.0f) && near_eq(legAcrylic.saturation, 1.06f));
        const GlassMaterialParams legBlur = detail::make_legacy_v4_r13_material(
            MaterialId::Blur, 0u, static_cast<uint32_t>(RenderTier::Auto));
        CHECK(near_eq(legBlur.tintR, 0x20 / 255.0f) && near_eq(legBlur.tintG, 0x24 / 255.0f) &&
              near_eq(legBlur.tintB, 0x2A / 255.0f) && near_eq(legBlur.tintOpacity, 0.18f) &&
              near_eq(legBlur.blur, 14.0f) && near_eq(legBlur.saturation, 1.04f));
        const GlassMaterialParams legSolid = detail::make_legacy_v4_r13_material(
            MaterialId::Solid, 0u, static_cast<uint32_t>(RenderTier::Auto));
        CHECK(near_eq(legSolid.tintR, 0x20 / 255.0f) && near_eq(legSolid.tintOpacity, 0.92f));

        struct LegacyV4Case {
            MaterialId id;
            uint32_t variant;
            uint32_t tier;
        };
        const LegacyV4Case cases[] = {
            { MaterialId::LiquidGlass, 35u, static_cast<uint32_t>(RenderTier::T2_BakedExact) },
            { MaterialId::Mica, 0u, static_cast<uint32_t>(RenderTier::T1_CompositionLive) },
            { MaterialId::MicaAlt, 0u, static_cast<uint32_t>(RenderTier::Auto) },
            { MaterialId::Acrylic, 0u, static_cast<uint32_t>(RenderTier::T2_BakedExact) },
            { MaterialId::Blur, 0u, static_cast<uint32_t>(RenderTier::Auto) },
            { MaterialId::Solid, 0u, static_cast<uint32_t>(RenderTier::T0_Static) }
        };
        for (const LegacyV4Case& tc : cases) {
            RoundlyConfigSnapshot c = make_material_config(tc.id, LayoutMode::Islands, tc.variant);
            c.activePresetIndex = encode_preset_schema4(
                tc.id, tc.variant, CompactDockPref::ThemeDefault, false);
            c.baseMaterial = detail::make_legacy_v4_r13_material(tc.id, tc.variant, tc.tier);
            c.baseMaterial.preferredTier = tc.tier;
            // Max state starts as an untouched legacy copy with its own preferredTier.
            c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled = 1u;
            c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material =
                detail::make_legacy_v4_r13_material(tc.id, tc.variant, static_cast<uint32_t>(RenderTier::Auto));
            c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material.preferredTier =
                static_cast<uint32_t>(RenderTier::Auto);
            const GlassMaterialParams legacyCopy = c.baseMaterial;

            CHECK(migrate_config_snapshot(c));
            const GlassMaterialParams expected = make_material(tc.id, tc.variant, tc.tier);
            CHECK(detail::material_optical_approx_eq(c.baseMaterial, expected, true, true, false));
            CHECK(c.baseMaterial.preferredTier == tc.tier);
            CHECK(decode_material_code(c.activePresetIndex).materialId == tc.id);
            CHECK(decode_material_code(c.activePresetIndex).variant == tc.variant);
            CHECK(c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].enabled == 1u);
            const GlassMaterialParams expState = make_material(
                tc.id, tc.variant, static_cast<uint32_t>(RenderTier::Auto));
            CHECK(detail::material_optical_approx_eq(
                c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material,
                expState, true, true, false));
            CHECK(c.states[static_cast<size_t>(DynamicStateId::MaximizedWindow)].material.preferredTier ==
                  static_cast<uint32_t>(RenderTier::Auto));
            CHECK(!detail::material_optical_approx_eq(c.baseMaterial, legacyCopy, true, true, false));
            assert_idempotent(c);
        }

        // Genuinely customized v1.3 configs must remain untouched.
        {
            RoundlyConfigSnapshot custom = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 35u);
            custom.activePresetIndex = encode_preset_schema4(
                MaterialId::LiquidGlass, 35u, CompactDockPref::ThemeDefault, false);
            custom.baseMaterial = detail::make_legacy_v4_r13_material(
                MaterialId::LiquidGlass, 35u, static_cast<uint32_t>(RenderTier::Auto));
            custom.baseMaterial.tintR = 0xFF / 255.0f;
            custom.baseMaterial.tintG = 0x40 / 255.0f;
            custom.baseMaterial.tintB = 0x80 / 255.0f;
            const GlassMaterialParams beforeCustom = custom.baseMaterial;
            (void)migrate_config_snapshot(custom);
            CHECK(detail::material_optical_approx_eq(custom.baseMaterial, beforeCustom, true, true, false));
            CHECK(near_eq(custom.baseMaterial.tintR, 0xFF / 255.0f));
            CHECK(near_eq(custom.baseMaterial.tintG, 0x40 / 255.0f));
            CHECK(near_eq(custom.baseMaterial.tintB, 0x80 / 255.0f));
            CHECK(decode_material_code(custom.activePresetIndex).variant == 35u);
            assert_idempotent(custom);

            RoundlyConfigSnapshot customMica = make_material_config(MaterialId::Mica, LayoutMode::Islands, 0u);
            customMica.activePresetIndex = encode_preset_schema4(
                MaterialId::Mica, 0u, CompactDockPref::ThemeDefault, false);
            customMica.baseMaterial = detail::make_legacy_v4_r13_material(
                MaterialId::Mica, 0u, static_cast<uint32_t>(RenderTier::Auto));
            customMica.baseMaterial.tintR = 0xFF / 255.0f;
            customMica.baseMaterial.tintG = 0x40 / 255.0f;
            customMica.baseMaterial.tintB = 0x80 / 255.0f;
            const GlassMaterialParams beforeMica = customMica.baseMaterial;
            (void)migrate_config_snapshot(customMica);
            CHECK(detail::material_optical_approx_eq(customMica.baseMaterial, beforeMica, true, true, false));
            CHECK(near_eq(customMica.baseMaterial.tintR, 0xFF / 255.0f));
            assert_idempotent(customMica);
        }
    }

    // 10. Future schema > 4 completely untouched
    {
        RoundlyConfigSnapshot fut = make_default_config();
        fut.activePresetIndex = 0x05000000u;
        fut.baseLayout.styleTrayOverflow = 1u;
        const RoundlyConfigSnapshot copy = fut;
        CHECK(!migrate_config_snapshot(fut));
        CHECK(detail::config_exact_eq(fut, copy));
    }

    // Verify migrationCases listed in migration_fixtures.json
    size_t mPos = migrationJson.find("\"migrationCases\"");
    CHECK(mPos != std::string::npos);
    int checkedJsonCases = 0;
    while (true) {
        const size_t namePos = migrationJson.find("\"name\"", mPos);
        if (namePos == std::string::npos) break;
        std::string name, inHex, outHex;
        double expMat = 0, expVar = 0, expCp = 0;
        bool expAdapt = false, expChanged = false;
        if (!extract_json_string_after(migrationJson, namePos, "name", name) ||
            !extract_json_string_after(migrationJson, namePos, "inputCodeHex", inHex) ||
            !extract_json_string_after(migrationJson, namePos, "expectedCodeHex", outHex) ||
            !extract_json_number_after(migrationJson, namePos, "expectedMaterialId", expMat) ||
            !extract_json_number_after(migrationJson, namePos, "expectedVariant", expVar) ||
            !extract_json_number_after(migrationJson, namePos, "expectedCompactPref", expCp) ||
            !extract_json_bool_after(migrationJson, namePos, "expectedAdaptive", expAdapt) ||
            !extract_json_bool_after(migrationJson, namePos, "expectedChanged", expChanged)) {
            break;
        }
        (void)expCp; // R13 Wave 1B: compactPref is always normalized to ThemeDefault after migration
        const uint32_t inCode = parse_hex_u32(inHex);
        const uint32_t outCode = parse_hex_u32(outHex);

        RoundlyConfigSnapshot cfg = make_default_config();
        if (name == "legacy_0_ios26") {
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_legacy0_ios26();
            cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::Islands);
        } else if (name == "legacy_1_ios27") {
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_legacy0_ios27();
            cfg.baseLayout = detail::make_legacy0_layout(LayoutMode::Islands);
        } else if (name == "legacy_2_aero7_docked") {
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_legacy0_id2();
            cfg.baseLayout = make_default_layout(LayoutMode::Docked);
        } else if (name == "v1_aero7_to_acrylic") {
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v1001_id1();
            cfg.baseLayout = detail::make_v1001_layout(LayoutMode::Docked);
        } else if (name == "v2_clear_minimal") {
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v1001_clear(false);
            cfg.baseLayout = detail::make_v1001_layout(LayoutMode::Docked);
        } else if (name == "v3_liquid_0") {
            cfg = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 0u);
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v3_liquid_glass_material(0u);
        } else if (name == "v3_liquid_50") {
            cfg = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands, 50u);
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v3_liquid_glass_material(50u);
        } else if (name == "v3_pill_acrylic") {
            cfg = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill);
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v3_id2_material();
        } else if (name == "v3_islands_swatch_stripped") {
            cfg = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v3_id3_material();
            const auto& sw = detail::kLegacyFactorySwatches[3];
            cfg.baseMaterial.tintR = sw.r;
            cfg.baseMaterial.tintG = sw.g;
            cfg.baseMaterial.tintB = sw.b;
            cfg.baseMaterial.tintOpacity = sw.isLight ? 0.84f : 0.82f;
        } else if (name == "v3_islands_custom_rgb_preserved") {
            cfg = make_material_config(MaterialId::Acrylic, LayoutMode::Islands);
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v3_id3_material();
            cfg.baseMaterial.tintR = 0xB4 / 255.0f;
            cfg.baseMaterial.tintG = 0x3C / 255.0f;
            cfg.baseMaterial.tintB = 0x5A / 255.0f;
            cfg.baseMaterial.tintOpacity = 0.55f;
        } else if (name == "v3_circles_liquid_radius999") {
            cfg = make_material_config(MaterialId::LiquidGlass, LayoutMode::IndividualElements);
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v3_id4_material();
        } else if (name == "v3_fluent_pill_compact_preserved") {
            cfg = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill);
            cfg.activePresetIndex = inCode;
            cfg.baseMaterial = detail::make_v3_acrylic();
        } else if (name == "future_schema_5_untouched") {
            cfg.activePresetIndex = inCode;
        }

        const bool changed = migrate_config_snapshot(cfg);
        CHECK_MSG(changed == expChanged, name.c_str());
        CHECK_MSG(cfg.activePresetIndex == outCode, name.c_str());
        const DecodedMaterialCode dec = decode_material_code(cfg.activePresetIndex);
        CHECK(static_cast<uint32_t>(dec.materialId) == static_cast<uint32_t>(expMat));
        CHECK(dec.variant == static_cast<uint32_t>(expVar));
        CHECK(static_cast<uint32_t>(dec.compactPref) == static_cast<uint32_t>(expCp));
        CHECK(dec.adaptiveWallpaperColor == expAdapt);
        assert_idempotent(cfg);

        ++checkedJsonCases;
        mPos = namePos + 6;
    }
    CHECK(checkedJsonCases == 13);
}

void test_appearance_contracts(const std::string& appearanceJson) {
    // 1. OKLab roundtrip across full sRGB grid
    float maxErr = 0.0f;
    for (int ri = 0; ri <= 255; ri += 51) {
        for (int gi = 0; gi <= 255; gi += 51) {
            for (int bi = 0; bi <= 255; bi += 51) {
                const SrgbColor src{ ri / 255.0f, gi / 255.0f, bi / 255.0f };
                const OklabColor lab = srgb_to_oklab(src);
                const SrgbColor back = oklab_to_srgb(lab);
                maxErr = (std::max)(maxErr, std::fabs(src.r - back.r));
                maxErr = (std::max)(maxErr, std::fabs(src.g - back.g));
                maxErr = (std::max)(maxErr, std::fabs(src.b - back.b));
            }
        }
    }
    CHECK(maxErr < 1e-4f);

    const SrgbColor mapped = gamut_map_oklch({ 0.72f, 0.35f, 2.5f });
    CHECK(mapped.r >= 0.0f && mapped.r <= 1.0f);
    CHECK(mapped.g >= 0.0f && mapped.g <= 1.0f);
    CHECK(mapped.b >= 0.0f && mapped.b <= 1.0f);

    // 2. Empty inputs & strip fallback
    {
        const WallpaperAnalysis empty = analyze_wallpaper({}, {});
        CHECK(empty.flags == 0u);

        const auto sky = make_solid_bgra(32u, 32u, 74u, 144u, 226u);
        const WallpaperAnalysis monOnly = analyze_wallpaper({ sky.data(), 32u, 32u, 32u * 4u }, {});
        CHECK((monOnly.flags & kAnalysisValid) != 0u);
        CHECK((monOnly.flags & kAnalysisHasHue) != 0u);
        CHECK((monOnly.flags & kAnalysisHasStrip) == 0u);
    }

    // 3. Color extraction fixtures from appearance_fixtures.json
    size_t cPos = appearanceJson.find("\"colorExtraction\"");
    CHECK(cPos != std::string::npos);
    int colorCases = 0;
    for (int i = 0; i < 8; ++i) {
        std::string name;
        double r = 0, g = 0, b = 0, minConf = 0;
        bool expectHue = false;
        CHECK(extract_json_string_after(appearanceJson, cPos, "name", name));
        CHECK(extract_json_number_after(appearanceJson, cPos, "r", r));
        CHECK(extract_json_number_after(appearanceJson, cPos, "g", g));
        CHECK(extract_json_number_after(appearanceJson, cPos, "b", b));
        CHECK(extract_json_bool_after(appearanceJson, cPos, "expectHue", expectHue));
        CHECK(extract_json_number_after(appearanceJson, cPos, "minConfidence", minConf));

        const uint8_t rb = static_cast<uint8_t>(r);
        const uint8_t gb = static_cast<uint8_t>(g);
        const uint8_t bb = static_cast<uint8_t>(b);
        const auto mon = make_solid_bgra(64u, 36u, rb, gb, bb);
        const auto strip = make_solid_bgra(64u, 8u, rb, gb, bb);
        const WallpaperAnalysis res = analyze_wallpaper(
            { mon.data(), 64u, 36u, 64u * 4u },
            { strip.data(), 64u, 8u, 64u * 4u });

        CHECK_MSG((res.flags & kAnalysisValid) != 0u, name.c_str());
        CHECK_MSG((res.flags & kAnalysisHasStrip) != 0u, name.c_str());
        CHECK_MSG((res.flags & kAnalysisHasLuma) != 0u, name.c_str());
        CHECK_MSG(res.stripLumaP10 <= res.stripLumaP50 && res.stripLumaP50 <= res.stripLumaP90, name.c_str());
        CHECK_MSG(((res.flags & kAnalysisHasHue) != 0u) == expectHue, name.c_str());
        if (expectHue) {
            CHECK_MSG(res.confidence >= static_cast<float>(minConf), name.c_str());
            const OklabColor ref = srgb_to_oklab({ rb / 255.0f, gb / 255.0f, bb / 255.0f });
            CHECK_MSG(near_eq(res.dominantOklab.L, ref.L, 0.02f), name.c_str());
            CHECK_MSG(near_eq(res.dominantOklab.a, ref.a, 0.02f), name.c_str());
            CHECK_MSG(near_eq(res.dominantOklab.b, ref.b, 0.02f), name.c_str());
        } else {
            CHECK_MSG(res.confidence == 0.0f, name.c_str());
            if (rb == 0u && gb == 0u && bb == 0u) {
                CHECK(near_eq(res.dominantOklab.L, 0.0f, 1e-5f));
            }
        }
        ++colorCases;
        cPos = appearanceJson.find("minConfidence", cPos) + 12;
    }
    CHECK(colorCases == 8);

    // 3b. Pale-tint secondary bucket coherence & spatial coverage gates + Light Liquid Glass stroke/tint
    {
        // Conflicting pale checkerboard (warm pale pink L=0.975,C=0.011 vs cool pale cyan L=0.968,C=0.012) -> coherence < 0.75 -> reject hue
        std::vector<uint8_t> conflictMon(64u * 64u * 4u, 255u);
        for (size_t px = 0; px < 64u * 64u; ++px) {
            const bool warm = ((px % 2u) == 0u);
            conflictMon[px * 4u + 0u] = warm ? 244u : 248u; // B
            conflictMon[px * 4u + 1u] = warm ? 244u : 248u; // G
            conflictMon[px * 4u + 2u] = warm ? 254u : 237u; // R
        }
        const WallpaperAnalysis conflictRes = analyze_wallpaper(
            { conflictMon.data(), 64u, 64u, 64u * 4u }, {});
        CHECK((conflictRes.flags & kAnalysisValid) != 0u);
        CHECK((conflictRes.flags & kAnalysisHasHue) == 0u);
        CHECK(conflictRes.confidence == 0.0f);

        // Low spatial coverage (10% pale sage L=0.959,C=0.0146 + 90% neutral white) -> < 15% -> reject hue
        std::vector<uint8_t> lowCovMon = make_solid_bgra(100u, 10u, 255u, 255u, 255u);
        for (size_t px = 0; px < 100u; ++px) {
            lowCovMon[px * 4u + 0u] = 235u; // B
            lowCovMon[px * 4u + 1u] = 244u; // G
            lowCovMon[px * 4u + 2u] = 236u; // R
        }
        const WallpaperAnalysis lowCovRes = analyze_wallpaper(
            { lowCovMon.data(), 100u, 10u, 100u * 4u }, {});
        CHECK((lowCovRes.flags & kAnalysisHasHue) == 0u);

        // >= 15% coherent pale sage (25% pale sage L=0.959,C=0.0146 + 75% white) -> accepted hue
        std::vector<uint8_t> okCovMon = make_solid_bgra(100u, 10u, 255u, 255u, 255u);
        for (size_t px = 0; px < 250u; ++px) {
            okCovMon[px * 4u + 0u] = 235u;
            okCovMon[px * 4u + 1u] = 244u;
            okCovMon[px * 4u + 2u] = 236u;
        }
        const WallpaperAnalysis okCovRes = analyze_wallpaper(
            { okCovMon.data(), 100u, 10u, 100u * 4u }, {});
        CHECK((okCovRes.flags & kAnalysisHasHue) != 0u);
        CHECK(okCovRes.confidence > 0.5f);

        // Solid pale sage (#ECF4EB, L=0.959, C=0.0146) -> Light Liquid Glass gets clamped chroma & matching tinted L~0.38 stroke
        const auto paleSage = make_solid_bgra(32u, 32u, 236u, 244u, 235u);
        const WallpaperAnalysis paleRes = analyze_wallpaper(
            { paleSage.data(), 32u, 32u, 32u * 4u },
            { paleSage.data(), 32u, 8u, 32u * 4u });
        CHECK((paleRes.flags & kAnalysisHasHue) != 0u);
        const GlassMaterialParams lightLiquid = make_material(MaterialId::LiquidGlass, 35u);
        AppearanceContext lightAdaptCtx{};
        lightAdaptCtx.systemLight = true;
        lightAdaptCtx.transparencyEnabled = true;
        lightAdaptCtx.adaptiveWallpaperColor = true;
        const ResolvedMaterialAppearance paleLightLiq =
            resolve_material_appearance(lightLiquid, paleRes, lightAdaptCtx);
        CHECK((paleLightLiq.flags & kAppearanceTintApplied) != 0u);
        const OklchColor paleTintLch = oklab_to_oklch(srgb_to_oklab(paleLightLiq.tint));
        CHECK(paleTintLch.C >= 0.016f && paleTintLch.C <= 0.052f);
        const OklchColor paleStrokeLch = oklab_to_oklch(srgb_to_oklab(paleLightLiq.stroke));
        CHECK(paleStrokeLch.L >= 0.35f && paleStrokeLch.L <= 0.42f);
        CHECK(paleStrokeLch.C >= 0.015f && paleStrokeLch.C <= 0.056f);
        const OklchColor srcPaleLch = oklab_to_oklch(paleRes.dominantOklab);
        const float hueDiff = std::fabs(std::atan2(
            std::sin(paleStrokeLch.h - srcPaleLch.h),
            std::cos(paleStrokeLch.h - srcPaleLch.h)));
        CHECK(hueDiff < 0.25f);

        // Neutral #000 / #808080 / #FFF on Light Liquid Glass -> strictly neutral stroke & tint
        for (uint8_t nByte : { static_cast<uint8_t>(0u), static_cast<uint8_t>(128u), static_cast<uint8_t>(255u) }) {
            const auto nImg = make_solid_bgra(32u, 32u, nByte, nByte, nByte);
            const WallpaperAnalysis nAn = analyze_wallpaper(
                { nImg.data(), 32u, 32u, 32u * 4u },
                { nImg.data(), 32u, 8u, 32u * 4u });
            CHECK((nAn.flags & kAnalysisHasHue) == 0u);
            const ResolvedMaterialAppearance nOut = resolve_material_appearance(lightLiquid, nAn, lightAdaptCtx);
            CHECK(oklab_to_oklch(srgb_to_oklab(nOut.tint)).C <= 0.002f);
            CHECK(oklab_to_oklch(srgb_to_oklab(nOut.stroke)).C <= 0.002f);
        }
    }

    // 4. Recipes parity, neutral chroma <= 0.008, adaptive floor, contrast bounds, immutability
    const auto grayImg = make_solid_bgra(32u, 32u, 128u, 128u, 128u);
    const WallpaperAnalysis neutralAnalysis = analyze_wallpaper(
        { grayImg.data(), 32u, 32u, 32u * 4u },
        { grayImg.data(), 32u, 32u, 32u * 4u });

    const auto blueImg = make_solid_bgra(32u, 32u, 74u, 144u, 226u);
    const WallpaperAnalysis blueAnalysis = analyze_wallpaper(
        { blueImg.data(), 32u, 32u, 32u * 4u },
        { blueImg.data(), 32u, 32u, 32u * 4u });

    size_t rPos = appearanceJson.find("\"recipes\"");
    CHECK(rPos != std::string::npos);
    for (int i = 0; i < 10; ++i) {
        double mk = 0, op = 0, lum = 0, noise = 0;
        bool light = false;
        std::string hex;
        CHECK(extract_json_number_after(appearanceJson, rPos, "materialKind", mk));
        CHECK(extract_json_bool_after(appearanceJson, rPos, "light", light));
        CHECK(extract_json_string_after(appearanceJson, rPos, "hex", hex));
        CHECK(extract_json_number_after(appearanceJson, rPos, "tintOpacity", op));
        CHECK(extract_json_number_after(appearanceJson, rPos, "luminosityOpacity", lum));
        CHECK(extract_json_number_after(appearanceJson, rPos, "noiseOpacity", noise));

        const MaterialId mid = material_id_from_kind(static_cast<MaterialKind>(static_cast<uint32_t>(mk)));
        const GlassMaterialParams mat = make_material(mid, 0u);
        const GlassMaterialParams matBefore = mat;

        AppearanceContext ctx{};
        ctx.systemLight = light;
        ctx.transparencyEnabled = true;
        ctx.adaptiveWallpaperColor = false;

        const ResolvedMaterialAppearance out = resolve_material_appearance(mat, neutralAnalysis, ctx);
        CHECK(std::memcmp(&mat, &matBefore, sizeof(mat)) == 0);
        const uint32_t rgbVal = parse_hex_u32(hex.substr(1));
        CHECK(near_eq(out.tint.r, ((rgbVal >> 16) & 0xFFu) / 255.0f, 1e-3f));
        CHECK(near_eq(out.tint.g, ((rgbVal >> 8) & 0xFFu) / 255.0f, 1e-3f));
        CHECK(near_eq(out.tint.b, (rgbVal & 0xFFu) / 255.0f, 1e-3f));
        CHECK(near_eq(out.tintOpacity, static_cast<float>(op), 1e-3f));
        CHECK(near_eq(out.luminosityOpacity, static_cast<float>(lum), 1e-3f));
        CHECK(near_eq(out.noiseOpacity, static_cast<float>(noise), 1e-3f));
        CHECK(near_eq(out.minBackgroundY, light ? 0.238f : 0.0f));
        CHECK(near_eq(out.maxBackgroundY, !light ? kDarkTextCorridorMaxBackgroundY : 1.0f));
        CHECK(near_eq(kDarkIconZoneMaxBackgroundY, 0.30f));
        CHECK(near_eq(kDarkTextCorridorMaxBackgroundY, 0.175f));

        // Adaptive + neutral must keep chroma <= 0.008 OKLCH
        AppearanceContext adaptCtx = ctx;
        adaptCtx.adaptiveWallpaperColor = true;
        const ResolvedMaterialAppearance adaptNeutral = resolve_material_appearance(mat, neutralAnalysis, adaptCtx);
        CHECK((adaptNeutral.flags & kAppearanceTintApplied) == 0u);
        CHECK(oklab_to_oklch(srgb_to_oklab(adaptNeutral.tint)).C <= 0.008f);

        // Adaptive + chromatic blue applies tint
        const ResolvedMaterialAppearance adaptBlue = resolve_material_appearance(mat, blueAnalysis, adaptCtx);
        CHECK((adaptBlue.flags & kAppearanceTintApplied) != 0u);
        if (mid == MaterialId::Acrylic && light) {
            CHECK(adaptBlue.tintOpacity >= 0.08f);
        }
        if (mid == MaterialId::LiquidGlass && light) {
            const OklchColor strokeLch = oklab_to_oklch(srgb_to_oklab(adaptBlue.stroke));
            CHECK(strokeLch.L >= 0.35f && strokeLch.L <= 0.42f);
            CHECK(strokeLch.C <= 0.055f + 1e-3f);
            CHECK(adaptBlue.strokeOpacity >= 0.26f && adaptBlue.strokeOpacity <= 0.34f);
        }

        rPos = appearanceJson.find("noiseOpacity", rPos) + 10;
    }

    // Split contrast ceiling fixture parity (Dark payload/text ceiling 0.175 vs icon zone 0.30).
    {
        size_t cbPos = appearanceJson.find("\"contrastBounds\"");
        CHECK(cbPos != std::string::npos);
        double darkMax = 0, darkTextMax = 0, darkIconMax = 0, darkMin = 0, lightMax = 0, lightMin = 0;
        CHECK(extract_json_number_after(appearanceJson, cbPos, "darkMaxBackgroundY", darkMax));
        CHECK(extract_json_number_after(appearanceJson, cbPos, "darkTextCorridorMaxBackgroundY", darkTextMax));
        CHECK(extract_json_number_after(appearanceJson, cbPos, "darkIconZoneMaxBackgroundY", darkIconMax));
        CHECK(extract_json_number_after(appearanceJson, cbPos, "darkMinBackgroundY", darkMin));
        CHECK(extract_json_number_after(appearanceJson, cbPos, "lightMaxBackgroundY", lightMax));
        CHECK(extract_json_number_after(appearanceJson, cbPos, "lightMinBackgroundY", lightMin));
        CHECK(near_eq(static_cast<float>(darkMax), kDarkTextCorridorMaxBackgroundY));
        CHECK(near_eq(static_cast<float>(darkTextMax), kDarkTextCorridorMaxBackgroundY));
        CHECK(near_eq(static_cast<float>(darkIconMax), kDarkIconZoneMaxBackgroundY));
        CHECK(near_eq(static_cast<float>(darkMin), 0.0f));
        CHECK(near_eq(static_cast<float>(lightMax), 1.0f));
        CHECK(near_eq(static_cast<float>(lightMin), 0.238f));
    }

    // Dark MicaAlt (#1B2028) vs Dark Mica (#2B303A) depth separation on #000000
    {
        const auto blackImg = make_solid_bgra(32u, 32u, 0u, 0u, 0u);
        const WallpaperAnalysis blackAn = analyze_wallpaper(
            { blackImg.data(), 32u, 32u, 32u * 4u },
            { blackImg.data(), 32u, 8u, 32u * 4u });
        const GlassMaterialParams micaMat = make_material(MaterialId::Mica, 0u);
        const GlassMaterialParams micaAltMat = make_material(MaterialId::MicaAlt, 0u);
        CHECK(near_eq(micaMat.saturation, 1.42f));
        CHECK(near_eq(micaAltMat.saturation, 1.48f));
        CHECK(near_eq(micaAltMat.tintR, 0x1B / 255.0f));
        CHECK(near_eq(micaAltMat.tintG, 0x20 / 255.0f));
        CHECK(near_eq(micaAltMat.tintB, 0x28 / 255.0f));

        AppearanceContext darkOff{};
        darkOff.systemLight = false;
        darkOff.transparencyEnabled = true;
        darkOff.adaptiveWallpaperColor = false;
        const ResolvedMaterialAppearance micaOff = resolve_material_appearance(micaMat, blackAn, darkOff);
        const ResolvedMaterialAppearance altOff = resolve_material_appearance(micaAltMat, blackAn, darkOff);
        CHECK(near_eq(altOff.tint.r, 0x1B / 255.0f));
        CHECK(near_eq(altOff.tint.g, 0x20 / 255.0f));
        CHECK(near_eq(altOff.tint.b, 0x28 / 255.0f));
        CHECK(near_eq(altOff.luminosityOpacity, 0.68f));
        CHECK(near_eq(altOff.tintOpacity, 0.44f));
        CHECK(near_eq(micaOff.luminosityOpacity, 0.72f));
        CHECK(near_eq(micaOff.tintOpacity, 0.56f));
        CHECK(near_eq(altOff.maxBackgroundY, kDarkTextCorridorMaxBackgroundY));
        CHECK(near_eq(micaOff.maxBackgroundY, kDarkTextCorridorMaxBackgroundY));

        // Base tint, linear tint-over-#000000 composite, and Adaptive neutral composite all >= 5 8-bit levels deeper
        const float micaBase8 = micaOff.tint.r * 255.0f;
        const float altBase8 = altOff.tint.r * 255.0f;
        CHECK(micaBase8 - altBase8 >= 5.0f);

        const float micaOverBlack8 = linear_to_srgb(srgb_to_linear(micaOff.tint.r) * micaOff.tintOpacity) * 255.0f;
        const float altOverBlack8 = linear_to_srgb(srgb_to_linear(altOff.tint.r) * altOff.tintOpacity) * 255.0f;
        CHECK(micaOverBlack8 - altOverBlack8 >= 5.0f);

        AppearanceContext darkOn = darkOff;
        darkOn.adaptiveWallpaperColor = true;
        const ResolvedMaterialAppearance micaOn = resolve_material_appearance(micaMat, blackAn, darkOn);
        const ResolvedMaterialAppearance altOn = resolve_material_appearance(micaAltMat, blackAn, darkOn);
        CHECK(micaOn.tint.r * 255.0f - altOn.tint.r * 255.0f >= 5.0f);
    }

    // High contrast & transparency off
    {
        const GlassMaterialParams mica = make_material(MaterialId::Mica);
        AppearanceContext hc{};
        hc.highContrast = true;
        hc.transparencyEnabled = true;
        const ResolvedMaterialAppearance hcRes = resolve_material_appearance(mica, blueAnalysis, hc);
        CHECK((hcRes.flags & kAppearanceHighContrast) != 0u);
        CHECK(near_eq(hcRes.tintOpacity, 1.0f));

        AppearanceContext noTransp{};
        noTransp.transparencyEnabled = false;
        const ResolvedMaterialAppearance ntRes = resolve_material_appearance(mica, blueAnalysis, noTransp);
        CHECK((ntRes.flags & kAppearanceTransparencyOff) != 0u);
        CHECK(near_eq(ntRes.tintOpacity, 1.0f));
        CHECK(near_eq(ntRes.luminosityOpacity, 1.0f));
    }

    // 5. Clock split invariance across all 5 primary materials
    for (MaterialId mat : kPrimaryMaterials) {
        RoundlyConfigSnapshot c = make_material_config(mat, LayoutMode::Islands);
        c.baseLayout.capsuleCornerRadius = 7.0f;
        c.baseLayout.squircleExp = 4.5f;
        CHECK(should_split_clock_island(c.baseLayout, TaskbarEdge::Bottom));
        CHECK(should_split_clock_island(c.baseLayout, TaskbarEdge::Top));
        CHECK(!should_split_clock_island(c.baseLayout, TaskbarEdge::Left));
        CHECK(!should_split_clock_island(c.baseLayout, TaskbarEdge::Right));

        c.baseLayout.capsuleCornerRadius = 10.0f;
        c.baseLayout.squircleExp = 3.8f;
        CHECK(!should_split_clock_island(c.baseLayout, TaskbarEdge::Bottom));

        RoundlyConfigSnapshot pill = make_material_config(mat, LayoutMode::ChromebookPill);
        pill.baseLayout.capsuleCornerRadius = 7.0f;
        pill.baseLayout.squircleExp = 4.5f;
        CHECK(!should_split_clock_island(pill.baseLayout, TaskbarEdge::Bottom));
    }

    // 6. compute_liquid_lens_shift_dip exact golden values from appearance_fixtures.json
    const std::array<const char*, 2> groups = { "orb38", "capsule48" };
    for (const char* grpName : groups) {
        size_t gPos = appearanceJson.find(grpName);
        CHECK(gPos != std::string::npos);
        double minDim = 0, strength = 0, ior = 0;
        bool isOrb = false;
        CHECK(extract_json_number_after(appearanceJson, gPos, "minDimDip", minDim));
        CHECK(extract_json_bool_after(appearanceJson, gPos, "isOrb", isOrb));
        CHECK(extract_json_number_after(appearanceJson, gPos, "opticalStrength", strength));
        CHECK(extract_json_number_after(appearanceJson, gPos, "refractionIndex", ior));
        size_t sPos = appearanceJson.find("\"samples\"", gPos);
        CHECK(sPos != std::string::npos);
        for (int sIdx = 0; sIdx < 5; ++sIdx) {
            double dist = 0, expShift = 0;
            CHECK(extract_json_number_after(appearanceJson, sPos, "edgeDistDip", dist));
            CHECK(extract_json_number_after(appearanceJson, sPos, "expectedShift", expShift));
            const float actual = compute_liquid_lens_shift_dip(
                static_cast<float>(dist),
                static_cast<float>(minDim),
                isOrb,
                static_cast<float>(strength),
                static_cast<float>(ior));
            CHECK(near_eq(actual, static_cast<float>(expShift), 0.002f));
            sPos = appearanceJson.find("expectedShift", sPos) + 12;
        }
    }

    // 7. Monotonicity & subpixel back-fold check across [0..w] for 0.15/0.85 lens curve (w = 0.18/0.20, 6.0..9.5)
    for (int g = 0; g < 2; ++g) {
        const float minDim = (g == 0) ? 38.0f : 48.0f;
        const bool isOrb = (g == 0);
        const float w = std::clamp(minDim * (isOrb ? 0.18f : 0.20f), 6.0f, 9.5f);

        // Strictly monotonic (zero back-fold) across all of [0..w] for strengths <= 0.90 (including default Frost 35% & 50%)
        for (float st : { 0.32f, 0.72f, 0.82f, 0.90f }) {
            float prevSampleDist = -1.0f;
            for (int step = 0; step <= 400; ++step) {
                const float e = w * (static_cast<float>(step) / 400.0f);
                const float sh = compute_liquid_lens_shift_dip(e, minDim, isOrb, st, 1.48f);
                CHECK(sh <= 0.0f);
                const float sampleDist = e + std::fabs(sh);
                CHECK(sampleDist > prevSampleDist);
                prevSampleDist = sampleDist;
            }
        }

        // At max strength 1.00, check subpixel back-fold bound (<= 0.025 DIP) and strict monotonicity from 0.15*w..w
        float maxSoFar = -1.0f;
        float maxBackfold = 0.0f;
        float prevOuter = -1.0f;
        for (int step = 0; step <= 1000; ++step) {
            const float e = w * (static_cast<float>(step) / 1000.0f);
            const float sh = compute_liquid_lens_shift_dip(e, minDim, isOrb, 1.0f, 1.48f);
            CHECK(sh <= 0.0f);
            const float sd = e + std::fabs(sh);
            if (sd < maxSoFar) {
                maxBackfold = (std::max)(maxBackfold, maxSoFar - sd);
            } else {
                maxSoFar = sd;
            }
            if (e >= 0.15f * w) {
                CHECK(sd > prevOuter);
                prevOuter = sd;
            }
        }
        CHECK(maxBackfold <= 0.025f);
    }
}

void test_glass_optics_contracts() {
    // v1.2 glass-optics (C1-C4): pure optics ranges, normalization, luma adaptation and motion contract.
    // ABI/snapshot layout is untouched (verified by the static_asserts above).

    // C1: broad dome amplitude at Frost 35% is 0.3-0.8 DIP and weakens toward 100%.
    const GlassMaterialParams f0 = make_liquid_glass_material(0u);
    const GlassMaterialParams f35 = make_liquid_glass_material(35u);
    const GlassMaterialParams f50 = make_liquid_glass_material(50u);
    const GlassMaterialParams f100 = make_liquid_glass_material(100u);
    const float dome0 = compute_liquid_dome_amplitude_dip(f0.refraction, f0.blur, f0.tintOpacity);
    const float dome35 = compute_liquid_dome_amplitude_dip(f35.refraction, f35.blur, f35.tintOpacity);
    const float dome50 = compute_liquid_dome_amplitude_dip(f50.refraction, f50.blur, f50.tintOpacity);
    const float dome100 = compute_liquid_dome_amplitude_dip(f100.refraction, f100.blur, f100.tintOpacity);
    CHECK(dome35 >= 0.30f && dome35 <= 0.80f);
    CHECK(dome100 < dome35 && dome100 < 0.25f);
    CHECK(dome50 > dome100);
    CHECK(dome0 > dome35);
    CHECK(near_eq(liquid_dome_profile(0.0f), 0.0f, 1e-5f));
    CHECK(near_eq(liquid_dome_profile(1.0f), 0.0f, 1e-5f));
    CHECK(near_eq(liquid_dome_profile(0.5773502f), kLiquidDomeProfileMax, 2e-3f));
    CHECK(near_eq(compute_liquid_dome_shift_dip(0.0f, dome35), 0.0f, 1e-5f));
    CHECK(near_eq(compute_liquid_dome_shift_dip(1.0f, dome35), 0.0f, 1e-5f));
    CHECK(compute_liquid_dome_shift_dip(0.5773502f, dome35) > 0.30f);
    CHECK(compute_liquid_dome_press_scale(0.0f) == 1.0f);
    CHECK(compute_liquid_dome_press_scale(1.0f) < 0.5f && compute_liquid_dome_press_scale(1.0f) > 0.3f);

    // C2: normalized deviations and energy ranges.
    CHECK(near_eq(normalize_liquid_edge_scale(10.0f), 1.0f, 1e-5f));
    CHECK(near_eq(normalize_liquid_edge_scale(8.0f), 0.85f, 1e-5f));
    CHECK(near_eq(normalize_liquid_edge_scale(12.0f), 1.15f, 1e-5f));
    CHECK(near_eq(normalize_liquid_edge_scale(0.0f), 0.85f, 1e-5f));
    CHECK(near_eq(normalize_liquid_edge_scale(99.0f), 1.15f, 1e-5f));
    CHECK(near_eq(normalize_liquid_specular_exponent(19.0f), 19.0f, 1e-5f));
    CHECK(near_eq(normalize_liquid_specular_exponent(14.0f), 14.0f, 1e-5f));
    CHECK(near_eq(normalize_liquid_specular_exponent(24.0f), 24.0f, 1e-5f));
    CHECK(near_eq(normalize_liquid_specular_exponent(0.0f), 14.0f, 1e-5f));
    CHECK(near_eq(normalize_liquid_specular_exponent(100.0f), 24.0f, 1e-5f));
    CHECK(kLiquidLineEnergyScale >= 0.60f && kLiquidLineEnergyScale <= 0.75f);
    CHECK(kLiquidSoftLightMinDip >= 2.0f && kLiquidSoftLightMaxDip <= 4.0f);
    CHECK(kLiquidInnerShadowMin >= 0.03f && kLiquidInnerShadowMax <= 0.06f);

    // C3: strip luma P10/P50/P90 adaptation (Liquid only; other materials stay unchanged).
    auto make_luma_analysis = [](uint32_t flags, float p10, float p50, float p90) {
        WallpaperAnalysis a{};
        a.flags = flags;
        a.stripLumaP10 = p10;
        a.stripLumaP50 = p50;
        a.stripLumaP90 = p90;
        return a;
    };
    const WallpaperAnalysis noLuma = make_luma_analysis(kAnalysisValid, 0.0f, 0.0f, 0.0f);
    const WallpaperAnalysis darkLuma = make_luma_analysis(kAnalysisValid | kAnalysisHasStrip | kAnalysisHasLuma, 0.0f, 0.05f, 0.10f);
    const WallpaperAnalysis lightLuma = make_luma_analysis(kAnalysisValid | kAnalysisHasStrip | kAnalysisHasLuma, 0.75f, 0.90f, 1.00f);
    const WallpaperAnalysis gradientLuma = make_luma_analysis(kAnalysisValid | kAnalysisHasStrip | kAnalysisHasLuma, 0.20f, 0.45f, 0.70f);
    const WallpaperAnalysis blackSolid = make_luma_analysis(kAnalysisValid | kAnalysisHasStrip | kAnalysisHasLuma, 0.0f, 0.0f, 0.0f);

    const LiquidLumaAdaptation aNone = compute_liquid_luma_adaptation(noLuma);
    CHECK(!aNone.valid);
    CHECK(near_eq(aNone.reflectionGain, 1.0f));
    CHECK(near_eq(aNone.shadowGain, 1.0f));
    CHECK(near_eq(aNone.noiseOpacity, 0.0f));

    const LiquidLumaAdaptation aDark = compute_liquid_luma_adaptation(darkLuma);
    const LiquidLumaAdaptation aLight = compute_liquid_luma_adaptation(lightLuma);
    const LiquidLumaAdaptation aGrad = compute_liquid_luma_adaptation(gradientLuma);
    CHECK(aDark.valid && aLight.valid && aGrad.valid);
    CHECK(aLight.lightBackground && !aLight.darkBackground);
    CHECK(aDark.darkBackground && !aDark.lightBackground);
    CHECK(aLight.reflectionGain < aDark.reflectionGain);
    CHECK(aLight.shadowGain > aDark.shadowGain);
    CHECK(aGrad.noiseOpacity > 0.0f && aGrad.noiseOpacity <= (1.0f / 255.0f) + 1e-6f);
    CHECK(aGrad.noiseOpacity * 0.5f <= 0.5f / 255.0f + 1e-6f);
    CHECK(compute_liquid_luma_adaptation(blackSolid).noiseOpacity == 0.0f);
    // Paired with AppearanceResolverLumaVectors in SettingsProductTests.cs.
    CHECK(near_eq(aDark.reflectionGain, 1.14605624f, 1e-5f));
    CHECK(near_eq(aDark.shadowGain, 0.75f, 1e-5f));
    CHECK(near_eq(aLight.reflectionGain, 0.59414540f, 1e-5f));
    CHECK(near_eq(aLight.shadowGain, 1.35f, 1e-5f));
    CHECK(near_eq(aGrad.reflectionGain, 0.7965f, 1e-5f));
    CHECK(near_eq(aGrad.shadowGain, 1.05f, 1e-5f));

    AppearanceContext ctxLight{};
    ctxLight.systemLight = true;
    ctxLight.transparencyEnabled = true;
    AppearanceContext ctxDark = ctxLight;
    ctxDark.systemLight = false;
    const ResolvedMaterialAppearance rNoLuma = resolve_material_appearance(f35, noLuma, ctxLight);
    const ResolvedMaterialAppearance rLight = resolve_material_appearance(f35, lightLuma, ctxLight);
    const ResolvedMaterialAppearance rDark = resolve_material_appearance(f35, darkLuma, ctxDark);
    CHECK((rNoLuma.flags & kAppearanceLumaAdapted) == 0u);
    CHECK((rLight.flags & kAppearanceLumaAdapted) != 0u && (rLight.flags & kAppearanceLumaLightBg) != 0u);
    CHECK((rDark.flags & kAppearanceLumaAdapted) != 0u && (rDark.flags & kAppearanceLumaDarkBg) != 0u);
    CHECK(rLight.strokeOpacity < rDark.strokeOpacity);
    CHECK(near_eq(rNoLuma.minBackgroundY, 0.238f, 1e-5f));
    CHECK(near_eq(rNoLuma.maxBackgroundY, 1.0f, 1e-5f));
    const ResolvedMaterialAppearance rGrad = resolve_material_appearance(f35, gradientLuma, ctxLight);
    CHECK(rGrad.noiseOpacity > 0.0f && rGrad.noiseOpacity <= (1.0f / 255.0f) + 1e-6f);

    // Other materials must not get Liquid luma adaptation flags or altered strokeOpacity.
    const MaterialId otherMats[] = { MaterialId::Mica, MaterialId::MicaAlt, MaterialId::Acrylic, MaterialId::Blur, MaterialId::Solid, MaterialId::Clear };
    for (MaterialId mid : otherMats) {
        const GlassMaterialParams m = make_material(mid, 0u);
        const ResolvedMaterialAppearance base = resolve_material_appearance(m, noLuma, ctxLight);
        const ResolvedMaterialAppearance withLuma = resolve_material_appearance(m, lightLuma, ctxLight);
        CHECK((withLuma.flags & (kAppearanceLumaAdapted | kAppearanceLumaLightBg | kAppearanceLumaDarkBg)) == 0u);
        CHECK(near_eq(base.strokeOpacity, withLuma.strokeOpacity, 1e-5f));
        CHECK(near_eq(base.noiseOpacity, withLuma.noiseOpacity, 1e-5f));
        CHECK(near_eq(base.tintOpacity, withLuma.tintOpacity, 1e-5f));
    }

    // C4: bevel-only dispersion cap and motionOptics default contract.
    CHECK(near_eq(compute_liquid_dispersion_px(0.55f, 1.0f), kLiquidDispersionMaxPx, 1e-5f));
    CHECK(near_eq(compute_liquid_dispersion_px(0.55f, 0.30f), 0.0f, 1e-5f));
    CHECK(compute_liquid_dispersion_px(0.55f, 0.70f) > 0.0f);
    const float disp35 = compute_liquid_dispersion_px(f35.dispersion, 1.0f);
    CHECK(disp35 >= 0.25f && disp35 <= 0.45f);
    const LiquidMotionOptics mExternal = compute_liquid_motion_optics(1.0f, 0.0f, true);
    CHECK(near_eq(mExternal.hover, 1.0f) && near_eq(mExternal.press, 0.0f) &&
          near_eq(mExternal.parallaxDip, 0.8f) && mExternal.shaderGlintEnabled == 0.0f);
    const LiquidMotionOptics mHover = compute_liquid_motion_optics(1.0f, 0.0f, false);
    CHECK(near_eq(mHover.hover, 1.0f) && mHover.parallaxDip >= 0.4f && mHover.parallaxDip <= 0.8f && near_eq(mHover.shaderGlintEnabled, 1.0f));
    CHECK(near_eq(mHover.hover, mExternal.hover) && near_eq(mHover.press, mExternal.press) &&
          near_eq(mHover.parallaxDip, mExternal.parallaxDip));
    const LiquidMotionOptics mHalf = compute_liquid_motion_optics(0.5f, 0.6f, false);
    CHECK(mHalf.parallaxDip >= 0.4f && mHalf.parallaxDip <= 0.8f && near_eq(mHalf.press, 0.6f));
    const LiquidMotionOptics mIdle = compute_liquid_motion_optics(0.0f, 0.0f, false);
    CHECK(near_eq(mIdle.parallaxDip, 0.0f));
    const LiquidMotionOptics mExternalContinuous = compute_liquid_motion_optics(0.37f, 0.62f, true);
    const LiquidMotionOptics mShaderContinuous = compute_liquid_motion_optics(0.37f, 0.62f, false);
    CHECK(near_eq(mExternalContinuous.hover, 0.37f) && near_eq(mExternalContinuous.press, 0.62f));
    CHECK(near_eq(mExternalContinuous.parallaxDip, mShaderContinuous.parallaxDip));
    CHECK(near_eq(mExternalContinuous.shaderGlintEnabled, 0.0f) && near_eq(mShaderContinuous.shaderGlintEnabled, 1.0f));
    const LiquidMotionOptics toggled = set_liquid_external_glint_active(mShaderContinuous, true);
    CHECK(near_eq(toggled.hover, mShaderContinuous.hover) && near_eq(toggled.press, mShaderContinuous.press) &&
          near_eq(toggled.parallaxDip, mShaderContinuous.parallaxDip) && near_eq(toggled.shaderGlintEnabled, 0.0f));
    const LiquidMotionOptics resetOptics = reset_liquid_motion_optics();
    CHECK(resetOptics.hover == 0.0f && resetOptics.press == 0.0f && resetOptics.parallaxDip == 0.0f &&
          resetOptics.shaderGlintEnabled == 0.0f);

    // Old/custom configs: render-boundary normalization clamps to preset ranges without mutating IDs.
    const GlassMaterialParams legacy = normalize_liquid_render_optics(detail::make_legacy0_ios26());
    CHECK(near_eq(legacy.edgeWidth, 12.0f));
    CHECK(near_eq(legacy.specularSharpness, 14.0f));
    CHECK(near_eq(legacy.dispersion, 0.55f));
    CHECK(legacy.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos26));
    const GlassMaterialParams acrylicNorm = normalize_liquid_render_optics(make_material(MaterialId::Acrylic, 0u));
    CHECK(near_eq(acrylicNorm.edgeWidth, make_material(MaterialId::Acrylic, 0u).edgeWidth));
    CHECK(near_eq(f35.edgeWidth, make_material(MaterialId::LiquidGlass, 35u).edgeWidth));
    CHECK(near_eq(f35.specularSharpness, make_material(MaterialId::LiquidGlass, 35u).specularSharpness));
    CHECK(near_eq(f0.dispersion, 0.55f));

    const uint8_t frostLevels[] = { 0u, 49u, 50u, 51u, 100u };
    for (uint8_t level : frostLevels) {
        const GlassMaterialParams preset = make_liquid_glass_material(level);
        CHECK(compute_liquid_frost_level(preset.blur, preset.tintOpacity) == level);
    }

    GlassMaterialParams manual = make_material_acrylic();
    manual.tintOpacity = 0.0f;
    AppearanceContext adaptiveCtx{};
    adaptiveCtx.customOverride = true;
    adaptiveCtx.adaptiveWallpaperColor = true;
    const ResolvedMaterialAppearance manualAdaptive = resolve_material_appearance(manual, lightLuma, adaptiveCtx);
    CHECK(near_eq(manualAdaptive.tintOpacity, 0.0f, 1e-6f));
    CHECK((manualAdaptive.flags & kAppearanceAdaptive) != 0u);
}

void test_liquid_optics_and_parity(const std::string& profilesJson) {
    using namespace liquid_optics;
    CHECK_MSG(!profilesJson.empty(), "Liquid profiles fixture loaded");
    const GlassMaterialParams f35 = make_liquid_glass_material(35u);
    WallpaperAnalysis noLuma{};
    WallpaperAnalysis lightLuma{};
    lightLuma.flags = kAnalysisValid | kAnalysisHasStrip | kAnalysisHasLuma;
    lightLuma.stripLumaP10 = 0.75f;
    lightLuma.stripLumaP50 = 0.90f;
    lightLuma.stripLumaP90 = 1.00f;

    // 1. Frost curve: all 101 levels C++ presets vs independent fixture + inverse + clamp.
    const std::vector<std::string> curve = json_array_objects_after(profilesJson, "frostCurve");
    CHECK(curve.size() == 101u);
    for (size_t i = 0; i < curve.size() && i < 101u; ++i) {
        const std::string& e = curve[i];
        double lvl = -1.0, mk = -1.0, refr = 0.0, ew = 0.0, disp = 0.0, blur = 0.0, satv = 0.0;
        double tint = 0.0, rim = 0.0, spec = 0.0, sharp = 0.0, fres = 0.0;
        CHECK(extract_json_number_after(e, 0, "level", lvl));
        CHECK(extract_json_number_after(e, 0, "materialKind", mk));
        CHECK(extract_json_number_after(e, 0, "refraction", refr));
        CHECK(extract_json_number_after(e, 0, "edgeWidth", ew));
        CHECK(extract_json_number_after(e, 0, "dispersion", disp));
        CHECK(extract_json_number_after(e, 0, "blur", blur));
        CHECK(extract_json_number_after(e, 0, "saturation", satv));
        CHECK(extract_json_number_after(e, 0, "tintOpacity", tint));
        CHECK(extract_json_number_after(e, 0, "rimDarkening", rim));
        CHECK(extract_json_number_after(e, 0, "specularIntensity", spec));
        CHECK(extract_json_number_after(e, 0, "specularSharpness", sharp));
        CHECK(extract_json_number_after(e, 0, "fresnel", fres));
        CHECK(static_cast<int>(lvl) == static_cast<int>(i));
        const GlassMaterialParams m = make_liquid_glass_material(static_cast<uint8_t>(i));
        CHECK(m.material == static_cast<uint32_t>(mk));
        CHECK(near_eq(m.refraction, static_cast<float>(refr), 3e-4f));
        CHECK(near_eq(m.edgeWidth, static_cast<float>(ew), 3e-4f));
        CHECK(near_eq(m.dispersion, static_cast<float>(disp), 3e-4f));
        CHECK(near_eq(m.blur, static_cast<float>(blur), 3e-4f));
        CHECK(near_eq(m.saturation, static_cast<float>(satv), 3e-4f));
        CHECK(near_eq(m.tintOpacity, static_cast<float>(tint), 3e-4f));
        CHECK(near_eq(m.rimDarkening, 0.025f + (0.08f - 0.025f) * (static_cast<float>(i) / 100.0f), 3e-4f));
        CHECK(rim >= 0.044999 && rim <= 0.140001);
        CHECK(near_eq(m.specularIntensity, static_cast<float>(spec), 3e-4f));
        CHECK(near_eq(m.specularSharpness, static_cast<float>(sharp), 3e-4f));
        CHECK(near_eq(m.fresnel, static_cast<float>(fres), 3e-4f));
        CHECK(m.preferredTier == static_cast<uint32_t>(RenderTier::Auto));
        CHECK(compute_liquid_frost_level(m.blur, m.tintOpacity) == i);
        // Every Frost level produces finite, bounded optics at the edge (q=0.9).
        StraightSideInput si{};
        si.edgeWidth = m.edgeWidth;
        si.refraction = m.refraction;
        si.dispersion = m.dispersion;
        si.blur = m.blur;
        si.q = 0.9f;
        const LensSample s = evaluate_straight_side(si);
        CHECK(std::isfinite(s.deltaLengthDip) && s.deltaLengthDip >= 0.0f && s.deltaLengthDip <= 0.42f * 19.0f + 1e-3f);
        CHECK(std::isfinite(s.splitPx) && s.splitPx >= 0.0f && s.splitPx <= kSplitMaxPx + 1e-4f);
        CHECK(std::isfinite(s.blurPx) && s.blurPx >= 0.0f && s.blurPx <= kBlurMaxPx + 1e-4f);
    }
    const GlassMaterialParams over = make_liquid_glass_material(255u);
    CHECK(over.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos27));
    CHECK(near_eq(over.blur, 10.0f) && near_eq(over.refraction, 0.32f));
    const GlassMaterialParams f49 = make_liquid_glass_material(49u);
    const GlassMaterialParams f50 = make_liquid_glass_material(50u);
    const GlassMaterialParams f51 = make_liquid_glass_material(51u);
    CHECK(f49.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos26));
    CHECK(f50.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos27));
    CHECK(f51.material == static_cast<uint32_t>(MaterialKind::LiquidGlassIos27));
    CHECK(std::fabs(f50.blur - f49.blur) < 0.2f && std::fabs(f51.blur - f50.blur) < 0.2f);
    CHECK(std::fabs(f50.tintOpacity - f49.tintOpacity) < 0.02f);

    // 2. Reference profiles vs TASKS-v1.3.md 3.3 table and independent fixture.
    const std::vector<std::string> frosts = json_array_objects_after(profilesJson, "frosts");
    CHECK(frosts.size() == 4u);
    const double tableW[4] = { 11.49, 10.63, 10.26, 9.03 };
    const double tableT[4] = { 9.31, 8.72, 8.41, 7.40 };
    const double tableDelta[4][4] = {
        { 0.636075, 1.827199, 3.883837, 5.244983 },
        { 0.486283, 1.396904, 2.969215, 4.009818 },
        { 0.413000, 1.186390, 2.521754, 3.405538 },
        { 0.084170, 0.241787, 0.513935, 0.694051 }
    };
    const double tableSplit[4] = { 0.85, 0.576084, 0.463010, 0.00 };
    const double tableBlurC[4] = { 0.74, 2.03, 2.92, 10.00 };
    const double tableBlurE[4] = { 0.25, 0.69, 1.12, 7.40 };
    for (size_t i = 0; i < frosts.size() && i < 4u; ++i) {
        const std::string& e = frosts[i];
        double lvl = -1.0, mk = -1.0, refr = 0.0, ew = 0.0, disp = 0.0, blur = 0.0;
        double wDip = 0.0, tDip = 0.0, q25 = 0.0, q50 = 0.0, q75 = 0.0, q90 = 0.0;
        double split = 0.0, blurC = 0.0, blurE = 0.0, u90 = 0.0, ff = 0.0, ice = 0.0;
        CHECK(extract_json_number_after(e, 0, "level", lvl));
        CHECK(extract_json_number_after(e, 0, "materialKind", mk));
        CHECK(extract_json_number_after(e, 0, "refraction", refr));
        CHECK(extract_json_number_after(e, 0, "edgeWidth", ew));
        CHECK(extract_json_number_after(e, 0, "dispersion", disp));
        CHECK(extract_json_number_after(e, 0, "blur", blur));
        CHECK(extract_json_number_after(e, 0, "wDip", wDip));
        CHECK(extract_json_number_after(e, 0, "tDip", tDip));
        CHECK(extract_json_number_after(e, 0, "q25", q25));
        CHECK(extract_json_number_after(e, 0, "q50", q50));
        CHECK(extract_json_number_after(e, 0, "q75", q75));
        CHECK(extract_json_number_after(e, 0, "q90", q90));
        CHECK(extract_json_number_after(e, 0, "splitPxAtQ90", split));
        CHECK(extract_json_number_after(e, 0, "blurCenterPx", blurC));
        CHECK(extract_json_number_after(e, 0, "blurEdgePx", blurE));
        CHECK(extract_json_number_after(e, 0, "uAtQ90", u90));
        CHECK(extract_json_number_after(e, 0, "frostF", ff));
        CHECK(extract_json_number_after(e, 0, "ice", ice));
        CHECK(near_eq(static_cast<float>(wDip), static_cast<float>(tableW[i]), 0.006f));
        CHECK(near_eq(static_cast<float>(tDip), static_cast<float>(tableT[i]), 0.006f));
        const float qs[4] = { 0.25f, 0.50f, 0.75f, 0.90f };
        const double deltas[4] = { q25, q50, q75, q90 };
        for (size_t k = 0; k < 4u; ++k) {
            CHECK(near_eq(static_cast<float>(deltas[k]), static_cast<float>(tableDelta[i][k]), 0.006f));
        }
        CHECK(near_eq(static_cast<float>(split), static_cast<float>(tableSplit[i]), 0.006f));
        CHECK(near_eq(static_cast<float>(blurC), static_cast<float>(tableBlurC[i]), 0.006f));
        CHECK(near_eq(static_cast<float>(blurE), static_cast<float>(tableBlurE[i]), 0.006f));
        const GlassMaterialParams m = make_liquid_glass_material(static_cast<uint8_t>(lvl));
        CHECK(m.material == static_cast<uint32_t>(mk));
        CHECK(near_eq(m.refraction, static_cast<float>(refr), 3e-4f));
        CHECK(near_eq(m.edgeWidth, static_cast<float>(ew), 3e-4f));
        CHECK(near_eq(m.dispersion, static_cast<float>(disp), 3e-4f));
        CHECK(near_eq(m.blur, static_cast<float>(blur), 3e-4f));
        for (size_t k = 0; k < 4u; ++k) {
            StraightSideInput si{};
            si.radiusDip = 19.0f;
            si.q = qs[k];
            si.dpi = 1.0f;
            si.edgeWidth = m.edgeWidth;
            si.refraction = m.refraction;
            si.dispersion = m.dispersion;
            si.blur = m.blur;
            const LensSample s = evaluate_straight_side(si);
            CHECK(near_eq(s.deltaLengthDip, static_cast<float>(deltas[k]), 1e-3f));
            if (k == 3u) {
                CHECK(near_eq(s.bevelWidthDip, static_cast<float>(wDip), 1e-3f));
                CHECK(near_eq(s.pathDip, static_cast<float>(tDip), 1e-3f));
                CHECK(near_eq(s.splitPx, static_cast<float>(split), 1e-3f));
                CHECK(near_eq(s.u, static_cast<float>(u90), 1e-3f));
                CHECK(near_eq(s.frostF, static_cast<float>(ff), 1e-3f));
                CHECK(near_eq(s.ice, static_cast<float>(ice), 1e-3f));
            }
        }
        StraightSideInput siCenter{};
        siCenter.edgeWidth = m.edgeWidth; siCenter.refraction = m.refraction;
        siCenter.dispersion = m.dispersion; siCenter.blur = m.blur; siCenter.q = 0.0f;
        CHECK(near_eq(evaluate_straight_side(siCenter).blurPx, static_cast<float>(blurC), 1e-3f));
        siCenter.q = 1.0f;
        CHECK(near_eq(evaluate_straight_side(siCenter).blurPx, static_cast<float>(blurE), 1e-3f));
    }

    // 3. 480 sections (10 radii x 4 dpi x 3 e x 2 H x 2 P), 1001 q samples each.
    const StraightSideMonotonicityResult monoCurrent = evaluate_straight_side_monotonicity(kPathBevelFactor);
    const StraightSideMonotonicityResult monoLegacy = evaluate_straight_side_monotonicity(kPathBevelFactorLegacy);
    CHECK(monoCurrent.sectionsEvaluated == 480u && monoCurrent.samplesPerSection == 1001u);
    CHECK(monoLegacy.sectionsEvaluated == 480u && monoLegacy.samplesPerSection == 1001u);
    CHECK(near_eq(monoCurrent.maxDerivative, 0.659239f, 2e-4f));
    CHECK(near_eq(monoLegacy.maxDerivative, 0.687455f, 2e-4f));
    CHECK(monoCurrent.maxDerivative < monoLegacy.maxDerivative);
    CHECK(near_eq(monoCurrent.argRadiusDip, 8.0f) && near_eq(monoCurrent.argEdgeScale, 1.0f));
    CHECK(near_eq(monoCurrent.argDpi, 1.25f) && near_eq(monoCurrent.argQ, 0.597f));
    CHECK(monoCurrent.argChannel == 2u);
    const size_t monoPos = profilesJson.find("\"monotonicity480\"");
    CHECK(monoPos != std::string::npos);
    double fixSections = 0.0, fixCurrent = 0.0, fixLegacy = 0.0;
    CHECK(extract_json_number_after(profilesJson, monoPos, "sectionsEvaluated", fixSections));
    CHECK(static_cast<int>(fixSections) == 480);
    CHECK(extract_json_number_after(profilesJson, monoPos, "maxDerivative", fixCurrent));
    const size_t firstMaxPos = profilesJson.find("\"maxDerivative\"", monoPos);
    const size_t secondMaxPos = profilesJson.find("\"maxDerivative\"", firstMaxPos + 1u);
    CHECK(firstMaxPos != std::string::npos && secondMaxPos != std::string::npos);
    CHECK(extract_json_number_after(profilesJson, secondMaxPos, "maxDerivative", fixLegacy));
    CHECK(near_eq(monoCurrent.maxDerivative, static_cast<float>(fixCurrent), 2e-4f));
    CHECK(near_eq(monoLegacy.maxDerivative, static_cast<float>(fixLegacy), 2e-4f));

    // 4. Optics sample vectors (21): fixture vs CPU reference + control examples.
    const std::vector<std::string> samples = json_array_objects_after(profilesJson, "opticsSamples");
    CHECK(samples.size() == 21u);
    float splitFrost35Q90 = 0.0f;
    float blurFrost35Q90 = 0.0f;
    float deltaFrost35Q90X = 0.0f;
    for (const std::string& sampleText : samples) {
        std::string id;
        CHECK(extract_json_string_after(sampleText, 0, "id", id));
        const size_t expectedPos = sampleText.find("\"expected\"");
        CHECK(expectedPos != std::string::npos);
        const std::string inPart = sampleText.substr(0, expectedPos);
        const std::string expPart = sampleText.substr(expectedPos);
        auto numIn = [&](const char* key, float fallback) -> float {
            double v = 0.0;
            return extract_json_number_after(inPart, 0, key, v) ? static_cast<float>(v) : fallback;
        };
        auto boolIn = [&](const char* key, bool fallback) -> bool {
            bool v = false;
            return extract_json_bool_after(inPart, 0, key, v) ? v : fallback;
        };
        StraightSideInput si{};
        si.radiusDip = numIn("radiusDip", 19.0f);
        si.q = numIn("q", 0.0f);
        si.dpi = numIn("dpi", 1.0f);
        si.edgeWidth = numIn("edgeWidth", 10.0f);
        si.refraction = numIn("refraction", 1.0f);
        si.dispersion = numIn("dispersion", 0.55f);
        si.blur = numIn("blur", 1.2f);
        si.hover = numIn("hover", 0.0f);
        si.press = numIn("press", 0.0f);
        si.presence = numIn("presence", 1.0f);
        si.parallaxDipX = numIn("parallaxDipX", 0.0f);
        si.parallaxDipY = numIn("parallaxDipY", 0.0f);
        si.hasBlurSrv = boolIn("hasBlurSrv", true);
        si.allowRgb = boolIn("allowRgb", true);
        si.bothSourcesHavePyramid = boolIn("bothSourcesHavePyramid", true);
        si.crossfadeActive = boolIn("crossfadeActive", false);
        const LensSample s = evaluate_straight_side(si);

        double expDeltaLen = 0.0, expSplit = 0.0, expBlur = 0.0, expRawV = 0.0, expV = 0.0;
        double expPath = 0.0, expBevel = 0.0, expU = 0.0, expF = 0.0, expIce = 0.0;
        float expDeltaX = 0.0f, expDeltaY = 0.0f, expRX = 0.0f, expRY = 0.0f, expBX = 0.0f, expBY = 0.0f;
        float expUVX = 0.0f, expUVY = 0.0f;
        bool expRgb = false;
        CHECK(extract_json_number_after(expPart, 0, "deltaLengthDip", expDeltaLen));
        CHECK(extract_json_number_after(expPart, 0, "splitPx", expSplit));
        CHECK(extract_json_number_after(expPart, 0, "blurPx", expBlur));
        CHECK(extract_json_number_after(expPart, 0, "rawVLength", expRawV));
        CHECK(extract_json_number_after(expPart, 0, "vLength", expV));
        CHECK(extract_json_number_after(expPart, 0, "pathDip", expPath));
        CHECK(extract_json_number_after(expPart, 0, "bevelWidthDip", expBevel));
        CHECK(extract_json_number_after(expPart, 0, "u", expU));
        CHECK(extract_json_number_after(expPart, 0, "frostF", expF));
        CHECK(extract_json_number_after(expPart, 0, "ice", expIce));
        CHECK(extract_json_vec2_after(expPart, 0, "deltaDip", expDeltaX, expDeltaY));
        CHECK(extract_json_vec2_after(expPart, 0, "rSampleShiftDip", expRX, expRY));
        CHECK(extract_json_vec2_after(expPart, 0, "bSampleShiftDip", expBX, expBY));
        CHECK(extract_json_vec2_after(expPart, 0, "uvShiftDip", expUVX, expUVY));
        CHECK(extract_json_bool_after(expPart, 0, "rgbEnabled", expRgb));
        CHECK(near_eq(s.deltaLengthDip, static_cast<float>(expDeltaLen), 1e-3f));
        CHECK(near_eq(s.splitPx, static_cast<float>(expSplit), 1e-3f));
        CHECK(near_eq(s.blurPx, static_cast<float>(expBlur), 1e-3f));
        CHECK(near_eq(s.rawVLength, static_cast<float>(expRawV), 1e-3f));
        CHECK(near_eq(s.vLength, static_cast<float>(expV), 1e-3f));
        CHECK(near_eq(s.pathDip, static_cast<float>(expPath), 1e-3f));
        CHECK(near_eq(s.bevelWidthDip, static_cast<float>(expBevel), 1e-3f));
        CHECK(near_eq(s.u, static_cast<float>(expU), 1e-3f));
        CHECK(near_eq(s.frostF, static_cast<float>(expF), 1e-3f));
        CHECK(near_eq(s.ice, static_cast<float>(expIce), 1e-3f));
        CHECK(near_eq(s.deltaDip.x, expDeltaX, 1e-3f) && near_eq(s.deltaDip.y, expDeltaY, 1e-3f));
        CHECK(near_eq(s.rSampleShiftDip.x, expRX, 1e-3f) && near_eq(s.rSampleShiftDip.y, expRY, 1e-3f));
        CHECK(near_eq(s.bSampleShiftDip.x, expBX, 1e-3f) && near_eq(s.bSampleShiftDip.y, expBY, 1e-3f));
        CHECK(near_eq(s.uvShiftDip.x, expUVX, 1e-3f) && near_eq(s.uvShiftDip.y, expUVY, 1e-3f));
        CHECK(s.rgbEnabled == expRgb);

        if (id == "frost35_q90") {
            splitFrost35Q90 = s.splitPx;
            blurFrost35Q90 = s.blurPx;
            deltaFrost35Q90X = s.deltaDip.x;
            // Right side: delta is inward (-x); B deviates further toward center than R.
            CHECK(s.deltaDip.x < 0.0f);
            CHECK(s.splitPx > 0.0f);
            CHECK(s.bSampleShiftDip.x < s.deltaDip.x);
            CHECK(s.rSampleShiftDip.x > s.deltaDip.x);
            CHECK(std::fabs(s.bSampleShiftDip.x) > std::fabs(s.rSampleShiftDip.x));
        } else if (id == "frost35_left_q90") {
            // Left side mirrored: delta is +x; B still further toward center (+x).
            CHECK(s.deltaDip.x > 0.0f);
            CHECK(s.bSampleShiftDip.x > s.deltaDip.x);
            CHECK(s.rSampleShiftDip.x < s.deltaDip.x);
        } else if (id == "frost35_g0") {
            CHECK(near_eq(s.deltaLengthDip, 0.0f, 1e-5f));
            CHECK(near_eq(s.uvShiftDip.x, 0.0f, 1e-5f) && near_eq(s.uvShiftDip.y, 0.0f, 1e-5f));
            CHECK(near_eq(s.parallaxDip.x, 0.0f, 1e-5f));
            CHECK(near_eq(s.splitPx, 0.0f, 1e-5f));
            CHECK(s.blurPx > 0.5f); // focus remains allowed when g=0
        } else if (id == "frost35_no_blur_srv" || id == "frost35_no_allow_rgb" ||
                   id == "frost35_crossfade_missing_prev") {
            CHECK(near_eq(s.splitPx, 0.0f, 1e-5f));
            CHECK(near_eq(s.rSampleShiftDip.x, s.uvShiftDip.x, 1e-5f) &&
                  near_eq(s.bSampleShiftDip.x, s.uvShiftDip.x, 1e-5f));
        } else if (id == "frost35_crossfade_ok") {
            CHECK(near_eq(s.splitPx, splitFrost35Q90, 1e-4f));
        } else if (id == "frost100_q90") {
            CHECK(near_eq(s.splitPx, 0.0f, 1e-5f));
        } else if (id == "frost35_q0_center") {
            CHECK(near_eq(s.deltaLengthDip, 0.0f, 1e-5f));
            CHECK(near_eq(s.splitPx, 0.0f, 1e-5f));
            CHECK(s.blurPx > 0.0f);
        } else if (id == "frost35_parallax") {
            CHECK(near_eq(s.uvShiftDip.x, s.deltaDip.x + 0.6f, 1e-4f));
        } else if (id == "frost35_seam_eps_pos" || id == "frost35_seam_eps_neg") {
            CHECK(near_eq(s.splitPx, 0.0f, 1e-5f));
            CHECK(std::isfinite(s.deltaLengthDip));
        }
    }
    // Seam at q=0: zero displacement at center, smooth odd symmetry across it.
    {
        StraightSideInput c{};
        c.edgeWidth = f35.edgeWidth; c.refraction = f35.refraction;
        c.dispersion = f35.dispersion; c.blur = f35.blur;
        c.q = 0.0f;
        const LensSample center = evaluate_straight_side(c);
        CHECK(near_eq(center.deltaLengthDip, 0.0f, 1e-6f));
        CHECK(near_eq(center.splitPx, 0.0f, 1e-6f));
        CHECK(center.u == 0.0f);
        c.q = 0.0001f;
        const LensSample pos = evaluate_straight_side(c);
        c.q = -0.0001f;
        const LensSample neg = evaluate_straight_side(c);
        CHECK(pos.deltaDip.x < 0.0f && neg.deltaDip.x > 0.0f);
        CHECK(near_eq(pos.deltaDip.x + neg.deltaDip.x, 0.0f, 1e-6f));
        CHECK(near_eq(pos.deltaLengthDip, neg.deltaLengthDip, 1e-6f));
        CHECK(pos.deltaLengthDip < 0.01f);
        CHECK(near_eq(pos.blurPx, center.blurPx, 1e-4f));
    }

    // 5. Geometry samples: endcap saturation, own cap center, smooth-min h seam.
    const std::vector<std::string> geo = json_array_objects_after(profilesJson, "geometrySamples");
    CHECK(geo.size() == 5u);
    Shape capsule{};
    capsule.kind = ShapeKind::Capsule;
    capsule.centerX = 100.0f; capsule.centerY = 19.0f;
    capsule.widthPx = 200.0f; capsule.heightPx = 38.0f;
    capsule.cornerRadiusPx = 19.0f; capsule.squircleExp = 2.0f;
    capsule.groupId = 0.0f; capsule.flags = kShapeFlagIsland;
    capsule.presence = 1.0f;
    const float capsulePts[3][2] = { { 190.0f, 19.0f }, { 190.0f, 28.0f }, { 200.5f, 19.0f } };
    const char* capsuleIds[3] = { "capsule_endcap_axis", "capsule_endcap_corner", "capsule_outside_aa" };
    for (int i = 0; i < 3; ++i) {
        const SceneHit hit = evaluate_scene(&capsule, 1u, capsulePts[i][0], capsulePts[i][1], 0.0f);
        CHECK(hit.valid);
        LensInput li = lens_input_from_scene(hit, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f);
        const LensSample s = evaluate_lens(li);
        const std::string obj = json_object_for_id(profilesJson, capsuleIds[i]);
        CHECK(!obj.empty());
        const size_t lensPos = obj.find("\"lens\"");
        CHECK(lensPos != std::string::npos);
        double fixD = 0.0, fixH = 0.0, fixGW = 0.0, fixRawV = 0.0, fixV = 0.0, fixDelta = 0.0;
        CHECK(extract_json_number_after(obj, 0, "dPx", fixD));
        CHECK(extract_json_number_after(obj, 0, "h", fixH));
        CHECK(extract_json_number_after(obj, 0, "gradWeight", fixGW));
        CHECK(extract_json_number_after(obj, lensPos, "rawVLength", fixRawV));
        CHECK(extract_json_number_after(obj, lensPos, "vLength", fixV));
        CHECK(extract_json_number_after(obj, lensPos, "deltaLengthDip", fixDelta));
        CHECK(near_eq(hit.dPx, static_cast<float>(fixD), 1e-3f));
        CHECK(near_eq(hit.h, static_cast<float>(fixH), 1e-3f));
        CHECK(near_eq(hit.gradWeight, static_cast<float>(fixGW), 1e-3f));
        CHECK(near_eq(s.rawVLength, static_cast<float>(fixRawV), 1e-3f));
        CHECK(near_eq(s.vLength, static_cast<float>(fixV), 1e-3f));
        CHECK(near_eq(s.deltaLengthDip, static_cast<float>(fixDelta), 1e-3f));
        CHECK(s.vLength <= 1.0f + 1e-4f);
        CHECK(s.deltaLengthDip <= kDeltaCapRadiusFactor * s.radiusDip + 1e-3f);
        if (i == 0) {
            // Endcap has its own center: v.x=(190-(100+81))/19=9/19, not 90/19.
            CHECK(near_eq(hit.localUvX, 0.95f, 1e-4f));
            CHECK(near_eq(s.v.x, 9.0f / 19.0f, 1e-3f));
            CHECK(near_eq(s.v.y, 0.0f, 1e-4f));
        }
    }
    // Rectangular end with r<R attenuates longitudinal v by S(0,1,r/R); capsule keeps full.
    {
        Shape rect = capsule;
        rect.kind = ShapeKind::RoundedRect;
        rect.cornerRadiusPx = 4.0f;
        const SceneHit hitRect = evaluate_scene(&rect, 1u, 190.0f, 19.0f, 0.0f);
        LensInput li = lens_input_from_scene(hitRect, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f);
        const LensSample sRect = evaluate_lens(li);
        const SceneHit hitCap = evaluate_scene(&capsule, 1u, 190.0f, 19.0f, 0.0f);
        LensInput liCap = lens_input_from_scene(hitCap, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f);
        const LensSample sCap = evaluate_lens(liCap);
        const float atten = appearance_detail::smoothstep01(0.0f, 1.0f, 4.0f / 19.0f);
        CHECK(sRect.rawVLength < sCap.rawVLength);
        CHECK(near_eq(sRect.rawVLength, sCap.rawVLength * atten, 2e-3f));
    }
    // Small radius corner attenuates bevel/path inside corner zone only; straight side unchanged.
    {
        Shape rounded{};
        rounded.kind = ShapeKind::RoundedRect;
        rounded.centerX = 24.0f; rounded.centerY = 24.0f;
        rounded.widthPx = 48.0f; rounded.heightPx = 48.0f;
        rounded.cornerRadiusPx = 4.0f; rounded.squircleExp = 2.0f;
        rounded.presence = 1.0f;
        const SceneHit cornerHit = evaluate_scene(&rounded, 1u, 46.0f, 46.0f, 0.0f);
        LensInput li = lens_input_from_scene(cornerHit, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f);
        const LensSample corner = evaluate_lens(li);
        CHECK(corner.cornerAttenuation < 0.999f && corner.cornerAttenuation > 0.0f);
        CHECK(corner.effectivePathDip < corner.pathDip);
        const SceneHit sideHit = evaluate_scene(&rounded, 1u, 24.0f, 46.0f, 0.0f);
        LensInput liSide = lens_input_from_scene(sideHit, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f);
        const LensSample side = evaluate_lens(liSide);
        CHECK(near_eq(side.cornerAttenuation, 1.0f, 1e-4f));
        CHECK(near_eq(side.effectivePathDip, side.pathDip, 1e-4f));
        // Equal sides: axis never switches abruptly; symmetric points stay symmetric.
        const SceneHit symX = evaluate_scene(&rounded, 1u, 44.0f, 24.0f, 0.0f);
        const SceneHit symY = evaluate_scene(&rounded, 1u, 24.0f, 44.0f, 0.0f);
        const LensSample lsX = evaluate_lens(lens_input_from_scene(symX, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f));
        const LensSample lsY = evaluate_lens(lens_input_from_scene(symY, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f));
        CHECK(near_eq(lsX.rawVLength, lsY.rawVLength, 1e-4f));
        CHECK(near_eq(lsX.cornerAttenuation, lsY.cornerAttenuation, 1e-4f));
        CHECK(near_eq(lsX.deltaLengthDip, lsY.deltaLengthDip, 1e-4f));
        Shape nearSquare = rounded;
        nearSquare.widthPx = 48.02f;
        const SceneHit nearHit = evaluate_scene(&nearSquare, 1u, 44.0f, 24.0f, 0.0f);
        const LensSample lsNear = evaluate_lens(lens_input_from_scene(nearHit, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f));
        CHECK(near_eq(lsNear.rawVLength, lsX.rawVLength, 0.01f));
        CHECK(near_eq(lsNear.cornerAttenuation, lsX.cornerAttenuation, 0.01f));
    }
    // Squircle corner: raw |v|>1 saturates via capLength to 1, delta capped at 0.42R.
    {
        Shape sq = capsule;
        sq.kind = ShapeKind::Superellipse;
        sq.squircleExp = 8.0f;
        const SceneHit hit = evaluate_scene(&sq, 1u, 197.0f, 35.0f, 0.0f);
        LensInput li = lens_input_from_scene(hit, f35.edgeWidth, f35.refraction, f35.dispersion, f35.blur, 1.0f);
        const LensSample s = evaluate_lens(li);
        CHECK(s.rawVLength > 1.05f);
        CHECK(near_eq(s.vLength, 1.0f, 1e-4f));
        CHECK(s.deltaLengthDip <= kDeltaCapRadiusFactor * s.radiusDip + 1e-3f);
        const std::string obj = json_object_for_id(profilesJson, "squircle_corner_saturation");
        CHECK(!obj.empty());
        const size_t lensPos = obj.find("\"lens\"");
        double fixRawV = 0.0, fixV = 0.0, fixDelta = 0.0;
        CHECK(extract_json_number_after(obj, lensPos, "rawVLength", fixRawV));
        CHECK(extract_json_number_after(obj, lensPos, "vLength", fixV));
        CHECK(extract_json_number_after(obj, lensPos, "deltaLengthDip", fixDelta));
        CHECK(near_eq(s.rawVLength, static_cast<float>(fixRawV), 2e-3f));
        CHECK(near_eq(s.vLength, static_cast<float>(fixV), 1e-3f));
        CHECK(near_eq(s.deltaLengthDip, static_cast<float>(fixDelta), 2e-3f));
    }
    // Smooth-min seam: h continuous, fields blended with the same h, opposite gradients damped.
    {
        Shape left = capsule;
        left.kind = ShapeKind::RoundedRect;
        left.centerX = 100.0f; left.centerY = 100.0f;
        left.widthPx = 48.0f; left.heightPx = 48.0f;
        left.cornerRadiusPx = 12.0f; left.squircleExp = 2.0f;
        left.groupId = 0.0f; left.flags = kShapeFlagIsland;
        left.hover = 0.0f; left.press = 0.0f; left.presence = 1.0f;
        Shape right = left;
        right.centerX = 148.0f;
        right.hover = 1.0f; right.press = 0.5f; right.presence = 0.75f;
        Shape pair[2] = { left, right };
        const SceneHit seam = evaluate_scene(pair, 2u, 124.0f, 100.0f, 12.0f);
        CHECK(seam.valid);
        CHECK(near_eq(seam.h, 0.5f, 1e-4f));
        CHECK(near_eq(seam.dPx, -3.0f, 1e-3f));
        CHECK(seam.gradWeight < 0.05f); // opposite normals cancel smoothly
        CHECK(std::isfinite(seam.grad.x) && std::isfinite(seam.grad.y));
        CHECK(near_eq(seam.localUvX, 0.5f, 1e-4f));
        CHECK(near_eq(seam.rectSizePxX, 48.0f, 1e-4f) && near_eq(seam.minSidePx, 48.0f, 1e-4f));
        CHECK(near_eq(seam.hover, 0.5f, 1e-4f));
        CHECK(near_eq(seam.press, 0.25f, 1e-4f));
        CHECK(near_eq(seam.presence, 0.875f, 1e-4f));
        CHECK(near_eq(seam.blendActivity, 0.25f, 1e-4f));
        const std::string obj = json_object_for_id(profilesJson, "smin_seam_opposite_gradients");
        CHECK(!obj.empty());
        const size_t hitPos = obj.find("\"hit\"");
        CHECK(hitPos != std::string::npos);
        double fixD = 0.0, fixH = 0.0, fixGW = 0.0, fixHover = 0.0, fixPress = 0.0, fixPres = 0.0;
        CHECK(extract_json_number_after(obj, hitPos, "dPx", fixD));
        CHECK(extract_json_number_after(obj, hitPos, "h", fixH));
        CHECK(extract_json_number_after(obj, hitPos, "gradWeight", fixGW));
        CHECK(extract_json_number_after(obj, hitPos, "hover", fixHover));
        CHECK(extract_json_number_after(obj, hitPos, "press", fixPress));
        CHECK(extract_json_number_after(obj, hitPos, "presence", fixPres));
        CHECK(near_eq(seam.dPx, static_cast<float>(fixD), 1e-3f));
        CHECK(near_eq(seam.h, static_cast<float>(fixH), 1e-3f));
        CHECK(near_eq(seam.gradWeight, static_cast<float>(fixGW), 1e-3f));
        CHECK(near_eq(seam.hover, static_cast<float>(fixHover), 1e-3f));
        CHECK(near_eq(seam.press, static_cast<float>(fixPress), 1e-3f));
        CHECK(near_eq(seam.presence, static_cast<float>(fixPres), 1e-3f));

        float prevH = -1.0f;
        float prevUvX = 0.0f;
        for (int step = 0; step <= 120; ++step) {
            const float px = 109.0f + static_cast<float>(step) * 0.25f;
            const SceneHit h = evaluate_scene(pair, 2u, px, 100.0f, 12.0f);
            CHECK(std::isfinite(h.h) && h.h >= -1e-5f && h.h <= 1.0f + 1e-5f);
            CHECK(std::isfinite(h.localUvX) && std::isfinite(h.minSidePx));
            if (step > 0) {
                CHECK(std::fabs(h.h - prevH) < 0.06f); // no h jump at ownership seam
                CHECK(std::fabs(h.localUvX - prevUvX) < 0.08f);
            }
            prevH = h.h;
            prevUvX = h.localUvX;
        }
        // Different groups: no smooth-min.
        Shape otherGroup = right;
        otherGroup.groupId = 1.0f;
        Shape groups[2] = { left, otherGroup };
        const SceneHit gHit = evaluate_scene(groups, 2u, 124.0f, 100.0f, 12.0f);
        CHECK(near_eq(gHit.dPx, 0.0f, 1e-4f));
        CHECK(gHit.h == 1.0f);
        CHECK(near_eq(gHit.blendActivity, 0.0f, 1e-6f));
        // Element flag: no smooth-min inside a group either.
        Shape elem = right;
        elem.flags = kShapeFlagIsland | kShapeFlagElement;
        Shape elements[2] = { left, elem };
        const SceneHit eHit = evaluate_scene(elements, 2u, 124.0f, 100.0f, 12.0f);
        CHECK(near_eq(eHit.dPx, 0.0f, 1e-4f));
        CHECK(eHit.h == 1.0f || eHit.h == 0.0f);
        CHECK(near_eq(eHit.blendActivity, 0.0f, 1e-6f));
    }
    // Smooth-min blend damping: bevel slope scales by (1 - 2 * clamp(blendActivity, 0, 0.25)).
    {
        LensInput li{};
        li.dPx = -4.0f;
        li.gradX = 1.0f;
        li.gradY = 0.0f;
        li.gradWeight = 1.0f;
        li.localUvX = 0.5f;
        li.localUvY = 0.5f;
        li.rectSizePxX = 48.0f;
        li.rectSizePxY = 48.0f;
        li.minSidePx = 48.0f;
        li.cornerRadiusPx = 12.0f;
        li.edgeWidth = 10.0f;
        li.refraction = 1.0f;
        li.dispersion = 0.55f;
        li.blur = 1.2f;
        li.dpiScale = 1.0f;
        li.presence = 1.0f;
        const LensSample base = evaluate_lens(li);
        CHECK(base.slope.x > 0.0f);
        li.blendActivity = 0.25f;
        const LensSample damped = evaluate_lens(li);
        CHECK(near_eq(damped.slope.x, 0.5f * base.slope.x, 1e-4f));
        li.blendActivity = 0.9f; // clamps to 0.25 -> same damping floor
        const LensSample clamped = evaluate_lens(li);
        CHECK(near_eq(clamped.slope.x, 0.5f * base.slope.x, 1e-4f));
    }

    // 6. External glint helper vectors (continuous x/y/z, only w changes) + reset.
    const std::vector<std::string> glints = json_array_objects_after(profilesJson, "glintVectors");
    CHECK(glints.size() == 10u);
    for (const std::string& gText : glints) {
        std::string id;
        CHECK(extract_json_string_after(gText, 0, "id", id));
        const size_t inputPos = gText.find("\"input\"");
        CHECK(inputPos != std::string::npos);
        const size_t bracket = gText.find('[', inputPos);
        CHECK(bracket != std::string::npos);
        const char* p = gText.c_str() + bracket + 1;
        char* endPtr = nullptr;
        const float hIn = static_cast<float>(std::strtod(p, &endPtr));
        CHECK(endPtr != p);
        p = endPtr;
        while (*p && *p != ',') ++p;
        if (*p == ',') ++p;
        const float pIn = static_cast<float>(std::strtod(p, &endPtr));
        CHECK(endPtr != p);
        p = endPtr;
        while (*p && *p != ',') ++p;
        if (*p == ',') ++p;
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') ++p;
        const bool ext = (gText.compare(static_cast<size_t>(p - gText.c_str()), 4, "true") == 0);
        const LiquidMotionOptics o = compute_liquid_motion_optics(hIn, pIn, ext);
        double eh = 0.0, ep = 0.0, epar = 0.0, eg = 0.0;
        const size_t expPos = gText.find("\"expected\"");
        CHECK(extract_json_number_after(gText, expPos, "hover", eh));
        CHECK(extract_json_number_after(gText, expPos, "press", ep));
        CHECK(extract_json_number_after(gText, expPos, "parallaxDip", epar));
        CHECK(extract_json_number_after(gText, expPos, "shaderGlintEnabled", eg));
        CHECK(near_eq(o.hover, static_cast<float>(eh), 1e-4f));
        CHECK(near_eq(o.press, static_cast<float>(ep), 1e-4f));
        CHECK(near_eq(o.parallaxDip, static_cast<float>(epar), 1e-4f));
        CHECK(near_eq(o.shaderGlintEnabled, static_cast<float>(eg), 1e-4f));
    }
    {
        const LiquidMotionOptics nanOptics = compute_liquid_motion_optics(
            std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(),
            true);
        CHECK(nanOptics.hover == 0.0f && nanOptics.press == 0.0f && nanOptics.parallaxDip == 0.0f);
        CHECK(nanOptics.shaderGlintEnabled == 0.0f);
        const LiquidMotionOptics keep = set_liquid_external_glint_active(
            compute_liquid_motion_optics(0.37f, 0.62f, false), true);
        CHECK(near_eq(keep.hover, 0.37f) && near_eq(keep.press, 0.62f));
        CHECK(near_eq(keep.shaderGlintEnabled, 0.0f));
        const LiquidMotionOptics zero = reset_liquid_motion_optics();
        CHECK(zero.hover == 0.0f && zero.press == 0.0f && zero.parallaxDip == 0.0f && zero.shaderGlintEnabled == 0.0f);
    }

    // 7. Luma vectors vs fixture (C3 preserved, C# paired).
    const std::vector<std::string> lumas = json_array_objects_after(profilesJson, "lumaVectors");
    CHECK(lumas.size() == 4u);
    AppearanceContext ctxDark{};
    ctxDark.systemLight = false;
    ctxDark.transparencyEnabled = true;
    AppearanceContext ctxLight = ctxDark;
    ctxLight.systemLight = true;
    for (const std::string& lText : lumas) {
        double p10 = 0.0, p50 = 0.0, p90 = 0.0, rg = 0.0, sg = 0.0, noise = 0.0;
        bool lightBg = false, darkBg = false;
        CHECK(extract_json_number_after(lText, 0, "p10", p10));
        CHECK(extract_json_number_after(lText, 0, "p50", p50));
        CHECK(extract_json_number_after(lText, 0, "p90", p90));
        const size_t expPos = lText.find("\"expected\"");
        CHECK(extract_json_number_after(lText, expPos, "reflectionGain", rg));
        CHECK(extract_json_number_after(lText, expPos, "shadowGain", sg));
        CHECK(extract_json_number_after(lText, expPos, "noiseOpacity", noise));
        CHECK(extract_json_bool_after(lText, expPos, "lightBackground", lightBg));
        CHECK(extract_json_bool_after(lText, expPos, "darkBackground", darkBg));
        WallpaperAnalysis a{};
        a.flags = kAnalysisValid | kAnalysisHasStrip | kAnalysisHasLuma;
        a.stripLumaP10 = static_cast<float>(p10);
        a.stripLumaP50 = static_cast<float>(p50);
        a.stripLumaP90 = static_cast<float>(p90);
        const LiquidLumaAdaptation la = compute_liquid_luma_adaptation(a);
        CHECK(la.valid);
        CHECK(la.lightBackground == lightBg && la.darkBackground == darkBg);
        CHECK(near_eq(la.reflectionGain, static_cast<float>(rg), 3e-4f));
        CHECK(near_eq(la.shadowGain, static_cast<float>(sg), 3e-4f));
        CHECK(near_eq(la.noiseOpacity, static_cast<float>(noise), 3e-4f));
        const ResolvedMaterialAppearance rDark = resolve_material_appearance(f35, a, ctxDark);
        const ResolvedMaterialAppearance rLight = resolve_material_appearance(f35, a, ctxLight);
        const float frostT35 = std::clamp((f35.blur - 1.2f) / 8.8f, 0.0f, 1.0f);
        const float baseDarkStroke = 0.28f + (0.18f - 0.28f) * frostT35;
        const float baseLightStroke = 0.26f + (0.34f - 0.26f) * frostT35;
        const float expectedDarkStroke = std::clamp(baseDarkStroke * la.reflectionGain, 0.0f, 1.0f);
        const float expectedLightStroke = std::clamp(baseLightStroke * la.reflectionGain, 0.0f, 1.0f);
        CHECK(near_eq(rDark.strokeOpacity, expectedDarkStroke, 5e-4f));
        CHECK(near_eq(rLight.strokeOpacity, expectedLightStroke, 5e-4f));
        CHECK(near_eq(rDark.maxBackgroundY, kDarkTextCorridorMaxBackgroundY, 5e-4f));
        CHECK(near_eq(rLight.maxBackgroundY, 1.0f, 5e-4f));
        CHECK((rDark.flags & kAppearanceLumaAdapted) != 0u);
        CHECK((rLight.flags & kAppearanceLumaAdapted) != 0u);
    }

    // 8. Resolver vectors vs fixture: manual tintOpacity, custom, transparency, high contrast, disabled.
    const std::vector<std::string> resolvers = json_array_objects_after(profilesJson, "resolverVectors");
    CHECK(resolvers.size() == 17u);
    for (const std::string& rText : resolvers) {
        double lvl = 0.0;
        bool systemLight = false, adaptive = false, custom = false, transparency = true;
        bool highContrast = false, effectsDisabled = false;
        CHECK(extract_json_number_after(rText, 0, "level", lvl));
        CHECK(extract_json_bool_after(rText, 0, "systemLight", systemLight));
        CHECK(extract_json_bool_after(rText, 0, "adaptive", adaptive));
        CHECK(extract_json_bool_after(rText, 0, "customOverride", custom));
        CHECK(extract_json_bool_after(rText, 0, "transparency", transparency));
        if (rText.find("\"highContrast\"") != std::string::npos) {
            CHECK(extract_json_bool_after(rText, 0, "highContrast", highContrast));
        }
        if (rText.find("\"effectsDisabled\"") != std::string::npos) {
            CHECK(extract_json_bool_after(rText, 0, "effectsDisabled", effectsDisabled));
        }
        GlassMaterialParams m = make_liquid_glass_material(static_cast<uint8_t>(lvl));
        float manualR = 0.0f, manualG = 0.0f, manualB = 0.0f;
        if (extract_json_vec3_after(rText, 0, "manualTint", manualR, manualG, manualB)) {
            m.tintR = manualR; m.tintG = manualG; m.tintB = manualB;
        }
        double manualOp = 0.0;
        if (extract_json_number_after(rText, 0, "manualTintOpacity", manualOp)) {
            m.tintOpacity = static_cast<float>(manualOp);
        }
        WallpaperAnalysis a{};
        const size_t analysisPos = rText.find("\"analysis\"");
        const bool hasAnalysis = analysisPos != std::string::npos &&
            rText.compare(analysisPos + 12u, 4u, "null") != 0;
        if (hasAnalysis) {
            double flags = 0.0, p10 = 0.0, p50 = 0.0, p90 = 0.0;
            CHECK(extract_json_number_after(rText, analysisPos, "flags", flags));
            CHECK(extract_json_number_after(rText, analysisPos, "p10", p10));
            CHECK(extract_json_number_after(rText, analysisPos, "p50", p50));
            CHECK(extract_json_number_after(rText, analysisPos, "p90", p90));
            a.flags = static_cast<uint32_t>(flags);
            a.stripLumaP10 = static_cast<float>(p10);
            a.stripLumaP50 = static_cast<float>(p50);
            a.stripLumaP90 = static_cast<float>(p90);
        }
        AppearanceContext ctx{};
        ctx.systemLight = systemLight;
        ctx.adaptiveWallpaperColor = adaptive;
        ctx.customOverride = custom;
        ctx.transparencyEnabled = transparency;
        ctx.highContrast = highContrast;
        ctx.effectsDisabled = effectsDisabled;
        const ResolvedMaterialAppearance res = resolve_material_appearance(m, a, ctx);
        const size_t expPos = rText.find("\"expected\"");
        CHECK(expPos != std::string::npos);
        double tintOp = 0.0, noiseOp = 0.0, minY = 0.0, flagsOut = 0.0;
        CHECK(extract_json_number_after(rText, expPos, "tintOpacity", tintOp));
        CHECK(extract_json_number_after(rText, expPos, "noiseOpacity", noiseOp));
        CHECK(extract_json_number_after(rText, expPos, "minBackgroundY", minY));
        CHECK(extract_json_number_after(rText, expPos, "flags", flagsOut));

        // Unchanged fields stay fixture-exact.
        CHECK(near_eq(res.tintOpacity, static_cast<float>(tintOp), 4e-4f));
        CHECK(near_eq(res.noiseOpacity, static_cast<float>(noiseOp), 4e-4f));
        CHECK(near_eq(res.minBackgroundY, static_cast<float>(minY), 4e-4f));
        CHECK(res.flags == static_cast<uint32_t>(flagsOut));

        // Updated Liquid Glass recipe: tint/stroke/luminosity/ceiling from the contract formula.
        const float frostT = std::clamp((m.blur - 1.2f) / 8.8f, 0.0f, 1.0f);
        const bool hasHue = (a.flags & kAnalysisHasHue) != 0u;
        const float targetL = systemLight ? 0.88f : 0.34f;
        SrgbColor expTint = systemLight
            ? SrgbColor{ 0xEB / 255.0f, 0xF3 / 255.0f, 0xFA / 255.0f }
            : SrgbColor{ 0x22 / 255.0f, 0x30 / 255.0f, 0x3D / 255.0f };
        SrgbColor expStroke = systemLight
            ? gamut_map_oklch({ 0.38f, 0.0f, 0.0f })
            : SrgbColor{ 1.0f, 1.0f, 1.0f };
        float expLum = 0.06f + (0.42f - 0.06f) * frostT;
        float expStrokeOp = systemLight
            ? (0.26f + (0.34f - 0.26f) * frostT)
            : (0.28f + (0.18f - 0.28f) * frostT);
        const float expMaxY = systemLight ? 1.0f : kDarkTextCorridorMaxBackgroundY;

        if (highContrast) {
            expTint = systemLight ? SrgbColor{ 1.0f, 1.0f, 1.0f } : SrgbColor{ 0.0f, 0.0f, 0.0f };
            expStroke = systemLight ? SrgbColor{ 0.0f, 0.0f, 0.0f } : SrgbColor{ 1.0f, 1.0f, 1.0f };
            expLum = 1.0f;
            expStrokeOp = 1.0f;
        } else if (effectsDisabled) {
            expTint = { 0.0f, 0.0f, 0.0f };
            expStroke = { 0.0f, 0.0f, 0.0f };
            expLum = 0.0f;
            expStrokeOp = 0.0f;
        } else {
            if (custom && !adaptive) {
                expTint = { manualR, manualG, manualB };
            }
            if (adaptive && !hasHue) {
                expTint = gamut_map_oklch({ targetL, 0.0f, 0.0f });
            }
            if (!transparency) {
                expLum = 1.0f;
            } else {
                const LiquidLumaAdaptation luma = compute_liquid_luma_adaptation(a);
                if (luma.valid) {
                    expStrokeOp = std::clamp(expStrokeOp * luma.reflectionGain, 0.0f, 1.0f);
                }
            }
        }
        CHECK(near_eq(res.tint.r, expTint.r, 4e-4f) && near_eq(res.tint.g, expTint.g, 4e-4f) &&
              near_eq(res.tint.b, expTint.b, 4e-4f));
        CHECK(near_eq(res.stroke.r, expStroke.r, 4e-4f) && near_eq(res.stroke.g, expStroke.g, 4e-4f) &&
              near_eq(res.stroke.b, expStroke.b, 4e-4f));
        CHECK(near_eq(res.luminosityOpacity, expLum, 4e-4f));
        CHECK(near_eq(res.strokeOpacity, expStrokeOp, 4e-4f));
        CHECK(near_eq(res.maxBackgroundY, expMaxY, 4e-4f));
    }

    // 9. Normalization boundary vectors + non-finite fallback.
    const std::vector<std::string> norms = json_array_objects_after(profilesJson, "normalizationVectors");
    CHECK(norms.size() == 11u);
    for (const std::string& nText : norms) {
        double matKind = 0.0, ew = 0.0, sharp = 0.0, disp = 0.0;
        CHECK(extract_json_number_after(nText, 0, "material", matKind));
        const size_t inPos = nText.find("\"input\"");
        const size_t expPos = nText.find("\"expected\"");
        CHECK(extract_json_number_after(nText, inPos, "edgeWidth", ew));
        CHECK(extract_json_number_after(nText, inPos, "specularSharpness", sharp));
        CHECK(extract_json_number_after(nText, inPos, "dispersion", disp));
        double expEw = 0.0, expSharp = 0.0, expDisp = 0.0;
        CHECK(extract_json_number_after(nText, expPos, "edgeWidth", expEw));
        CHECK(extract_json_number_after(nText, expPos, "specularSharpness", expSharp));
        CHECK(extract_json_number_after(nText, expPos, "dispersion", expDisp));
        GlassMaterialParams m{};
        m.material = static_cast<uint32_t>(matKind);
        m.edgeWidth = static_cast<float>(ew);
        m.specularSharpness = static_cast<float>(sharp);
        m.dispersion = static_cast<float>(disp);
        const GlassMaterialParams n = normalize_liquid_render_optics(m);
        CHECK(near_eq(n.edgeWidth, static_cast<float>(expEw), 1e-4f));
        CHECK(near_eq(n.specularSharpness, static_cast<float>(expSharp), 1e-4f));
        CHECK(near_eq(n.dispersion, static_cast<float>(expDisp), 1e-4f));
    }
    {
        GlassMaterialParams bad = make_liquid_glass_material(35u);
        bad.edgeWidth = std::numeric_limits<float>::quiet_NaN();
        bad.specularSharpness = std::numeric_limits<float>::infinity();
        bad.dispersion = -std::numeric_limits<float>::infinity();
        const GlassMaterialParams fixed = normalize_liquid_render_optics(bad);
        CHECK(near_eq(fixed.edgeWidth, 10.0f) && near_eq(fixed.specularSharpness, 19.0f) && near_eq(fixed.dispersion, 0.0f));
    }

    // 10. Manual Liquid settings and luma resilience (non-finite analysis fields are sanitized).
    {
        GlassMaterialParams manual = make_liquid_glass_material(35u);
        manual.tintOpacity = 0.0f;
        AppearanceContext customCtx{};
        customCtx.customOverride = true;
        customCtx.adaptiveWallpaperColor = true;
        const ResolvedMaterialAppearance rManual = resolve_material_appearance(manual, noLuma, customCtx);
        CHECK(near_eq(rManual.tintOpacity, 0.0f, 1e-6f));
        CHECK((rManual.flags & kAppearanceAdaptive) != 0u);
        manual.tintOpacity = 0.21f;
        customCtx.adaptiveWallpaperColor = false;
        const ResolvedMaterialAppearance rManual2 = resolve_material_appearance(manual, noLuma, customCtx);
        CHECK(near_eq(rManual2.tintOpacity, 0.21f, 1e-6f));
        WallpaperAnalysis nanAnalysis{};
        nanAnalysis.flags = kAnalysisValid | kAnalysisHasStrip | kAnalysisHasLuma;
        nanAnalysis.stripLumaP10 = std::numeric_limits<float>::quiet_NaN();
        nanAnalysis.stripLumaP50 = std::numeric_limits<float>::quiet_NaN();
        nanAnalysis.stripLumaP90 = std::numeric_limits<float>::quiet_NaN();
        const LiquidLumaAdaptation nanLuma = compute_liquid_luma_adaptation(nanAnalysis);
        CHECK(nanLuma.valid && std::isfinite(nanLuma.reflectionGain) && std::isfinite(nanLuma.shadowGain));
        const ResolvedMaterialAppearance nanResolved = resolve_material_appearance(f35, nanAnalysis, ctxDark);
        CHECK(std::isfinite(nanResolved.strokeOpacity) && std::isfinite(nanResolved.noiseOpacity));
        GlassMaterialParams nanBlur = f35;
        nanBlur.blur = std::numeric_limits<float>::quiet_NaN();
        const ResolvedMaterialAppearance nanBlurResolved = resolve_material_appearance(nanBlur, noLuma, ctxDark);
        CHECK(std::isfinite(nanBlurResolved.tintOpacity) && std::isfinite(nanBlurResolved.luminosityOpacity));
    }
}

void test_liquid_v2_contracts() {
    using namespace liquid_optics;

    // 1. Text corridor flag bit 6 is reserved and disjoint from existing bits 0..5.
    CHECK(kShapeFlagTextCorridor == 64u);
    CHECK((kShapeFlagTextCorridor & (kShapeFlagIsland | kShapeFlagElement | kShapeFlagNoBleed)) == 0u);

    // 2. Linear-RGB appearance interpolation helper.
    {
        ResolvedMaterialAppearance from{};
        from.tint = { 0.0f, 0.0f, 0.0f };
        from.stroke = { 0.0f, 0.0f, 0.0f };
        from.tintOpacity = 0.0f;
        from.luminosityOpacity = 0.0f;
        from.noiseOpacity = 0.0f;
        from.strokeOpacity = 0.0f;
        from.minBackgroundY = 0.0f;
        from.maxBackgroundY = 0.0f;
        from.flags = 0u;
        ResolvedMaterialAppearance to{};
        to.tint = { 1.0f, 1.0f, 1.0f };
        to.stroke = { 1.0f, 0.0f, 0.5f };
        to.tintOpacity = 0.8f;
        to.luminosityOpacity = 0.4f;
        to.noiseOpacity = 0.2f;
        to.strokeOpacity = 0.6f;
        to.minBackgroundY = 0.238f;
        to.maxBackgroundY = 1.0f;
        to.flags = kAppearanceLight;

        const ResolvedMaterialAppearance start = lerp_resolved_appearance_linear(from, to, 0.0f);
        const ResolvedMaterialAppearance end = lerp_resolved_appearance_linear(from, to, 1.0f);
        CHECK(same_resolved_appearance(start, from));
        CHECK(same_resolved_appearance(end, to));
        CHECK(end.flags == to.flags);

        const ResolvedMaterialAppearance mid = lerp_resolved_appearance_linear(from, to, 0.5f);
        // Midpoint of black->white in linear RGB is 0.5 linear => sRGB ~0.735357, not 0.5 sRGB.
        CHECK(near_eq(mid.tint.r, 0.735357f, 2e-4f));
        CHECK(near_eq(mid.tint.g, 0.735357f, 2e-4f));
        CHECK(near_eq(mid.tint.b, 0.735357f, 2e-4f));
        CHECK(near_eq(mid.stroke.r, 0.735357f, 2e-4f));
        CHECK(near_eq(mid.stroke.b, linear_to_srgb(0.5f * srgb_to_linear(0.5f)), 2e-4f));
        CHECK(near_eq(mid.tintOpacity, 0.4f, 1e-5f));
        CHECK(near_eq(mid.luminosityOpacity, 0.2f, 1e-5f));
        CHECK(near_eq(mid.noiseOpacity, 0.1f, 1e-5f));
        CHECK(near_eq(mid.strokeOpacity, 0.3f, 1e-5f));
        CHECK(near_eq(mid.minBackgroundY, 0.119f, 1e-5f));
        CHECK(near_eq(mid.maxBackgroundY, 0.5f, 1e-5f));
        CHECK(mid.flags == from.flags); // flags switch only at t >= 1
        CHECK(near_eq(mid.tint.r, linear_to_srgb(0.5f), 2e-4f));

        const ResolvedMaterialAppearance q1 = lerp_resolved_appearance_linear(from, to, 0.25f);
        CHECK(near_eq(q1.tintOpacity, 0.2f, 1e-5f));
        CHECK(q1.flags == from.flags);
        const ResolvedMaterialAppearance clamped = lerp_resolved_appearance_linear(from, to, 2.0f);
        CHECK(same_resolved_appearance(clamped, to));
        const ResolvedMaterialAppearance nanT = lerp_resolved_appearance_linear(
            from, to, std::numeric_limits<float>::quiet_NaN());
        CHECK(same_resolved_appearance(nanT, to));
        // Verify channelwise linear interpolation (no gamma-space mixing) for mid-gray.
        const float srgbMid = linear_to_srgb(0.5f * (srgb_to_linear(0.2f) + srgb_to_linear(0.8f)));
        SrgbColor cFrom{ 0.2f, 0.2f, 0.2f };
        SrgbColor cTo{ 0.8f, 0.8f, 0.8f };
        const SrgbColor cMid = lerp_srgb_linear(cFrom, cTo, 0.5f);
        CHECK(near_eq(cMid.r, srgbMid, 1e-4f));
    }

    // 3. C2 meniscus-dome continuity across z = w and z = wDeep, center at rest, monotonicity.
    {
        const float R = 19.0f;
        StraightSideInput base{};
        base.radiusDip = R;
        base.dpi = 1.0f;
        base.edgeWidth = 12.0f;
        base.refraction = 1.0f;
        base.dispersion = 0.55f;
        base.blur = 1.2f;
        auto deltaAtZ = [&](float z) {
            StraightSideInput s = base;
            s.q = 1.0f - z / R;
            return evaluate_straight_side(s).deltaLengthDip;
        };
        const float w = kBevelWidthFactor * R * (1.0f + kBevelWidthEdgeGain); // old z == w seam
        const float wDeep = std::min(24.0f, 0.92f * R);
        const float eps = 0.002f;
        for (float seam : { w, wDeep }) {
            const float d0 = deltaAtZ(seam - eps);
            const float d1 = deltaAtZ(seam);
            const float d2 = deltaAtZ(seam + eps);
            const float slopeL = (d1 - d0) / eps;
            const float slopeR = (d2 - d1) / eps;
            CHECK(std::fabs(d2 - d0) < 0.01f);          // no displacement jump
            CHECK(std::fabs(slopeR - slopeL) < 1e-3f);  // no derivative jump
            CHECK(std::isfinite(d1) && d1 >= 0.0f);
        }
        // Flat-free interior: displacement strictly positive between center and rim for a large side.
        const float dMid = deltaAtZ(0.5f * R);
        CHECK(dMid > 0.2f);
        // Center at rest: straight-side center and circle center have <= 0.05 DIP displacement.
        StraightSideInput centerSide = base;
        centerSide.q = 0.0f;
        CHECK(evaluate_straight_side(centerSide).deltaLengthDip <= 0.05f);
        Shape circle{};
        circle.kind = ShapeKind::Circle;
        circle.centerX = 48.0f; circle.centerY = 48.0f;
        circle.widthPx = 38.0f; circle.heightPx = 38.0f;
        circle.cornerRadiusPx = 19.0f; circle.squircleExp = 2.0f;
        circle.presence = 1.0f;
        const SceneHit ch = evaluate_scene(&circle, 1u, 48.0f, 48.0f, 0.0f);
        CHECK(ch.valid);
        const LensSample cs = evaluate_lens(lens_input_from_scene(ch, 12.0f, 1.0f, 0.55f, 1.2f, 1.0f));
        CHECK(cs.deltaLengthDip <= 0.05f);
        // Straight-side delta is non-decreasing from center to edge.
        float prev = -1.0f;
        for (int i = 0; i <= 200; ++i) {
            StraightSideInput s = base;
            s.q = static_cast<float>(i) * 0.005f;
            const float cur = evaluate_straight_side(s).deltaLengthDip;
            CHECK(cur >= prev - 1e-5f);
            prev = cur;
        }
    }

    // 4. Contrast floor/ceiling sanity for the raised Light minBackgroundY.
    {
        auto contrast = [](float y1, float y2) noexcept {
            const float hi = (std::max)(y1, y2);
            const float lo = (std::min)(y1, y2);
            return (hi + 0.05f) / (lo + 0.05f);
        };
        const float inkDark = relative_luminance({ 0x1A / 255.0f, 0x1A / 255.0f, 0x1A / 255.0f });
        const float inkBlack = 0.0f;
        const float inkWhite = 1.0f;
        const float lightFloor = 0.238f;
        const float darkTextCeiling = kDarkTextCorridorMaxBackgroundY;
        const float darkIconCeiling = kDarkIconZoneMaxBackgroundY;
        CHECK(contrast(lightFloor, inkDark) >= 4.5f);
        CHECK(contrast(lightFloor, inkBlack) >= 5.7f);
        CHECK(contrast(darkTextCeiling, inkWhite) >= 4.5f);
        CHECK(darkIconCeiling > darkTextCeiling);
        CHECK(near_eq(darkTextCeiling, 0.175f));
        CHECK(near_eq(darkIconCeiling, 0.30f));
        CHECK(contrast(darkIconCeiling, inkWhite) >= 2.999f); // WCAG 1.4.11 >= 3.0:1 for UI glyphs
        std::printf("[INFO] LiquidV2 contrast: lightFloor/darkInk=%.3f lightFloor/black=%.3f darkTextCeiling/white=%.3f darkIconCeiling/white=%.3f\n",
            contrast(lightFloor, inkDark), contrast(lightFloor, inkBlack),
            contrast(darkTextCeiling, inkWhite), contrast(darkIconCeiling, inkWhite));
    }
}

void test_render_api_types() {
    // Compile-time check that all 4 preview C-API extensions match exact pointer types without linking RoundlyRender.dll.
    using SetMonitorFn = HRESULT(__stdcall*)(RoundlyPreviewHandle, uint32_t);
    using SetDpiFn = HRESULT(__stdcall*)(RoundlyPreviewHandle, uint32_t);
    using SetAppearanceFn = HRESULT(__stdcall*)(RoundlyPreviewHandle, const roundly::RoundlyMonitorAppearancePayload*);
    using ReloadBackdropFn = HRESULT(__stdcall*)(RoundlyPreviewHandle);
    static_assert(std::is_same_v<decltype(&RoundlyPreview_SetMonitor), SetMonitorFn>);
    static_assert(std::is_same_v<decltype(&RoundlyPreview_SetDpi), SetDpiFn>);
    static_assert(std::is_same_v<decltype(&RoundlyPreview_SetAppearance), SetAppearanceFn>);
    static_assert(std::is_same_v<decltype(&RoundlyPreview_ReloadBackdrop), ReloadBackdropFn>);
    using RenderMaterialSwatchesFn = HRESULT(__stdcall*)(
        uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
        const RoundlyMaterialSwatchRequest*, uint32_t, uint8_t*, uint32_t);
    static_assert(std::is_same_v<decltype(&RoundlyPreview_RenderMaterialSwatches), RenderMaterialSwatchesFn>);
    static_assert(sizeof(RoundlyMaterialSwatchRequest) == 16u);
    CHECK(sizeof(RoundlyMonitorAppearancePayload) == 244u);
}

void test_surface_v2_ipc_contracts() {
    // Verify SurfaceKey and additive Surface v2 wire payloads without touching 19/19 base ABI structs.
    CHECK(sizeof(RoundlyConfigSnapshot) == 1804u);
    CHECK(sizeof(RoundlyLayoutFrame) == 2084u);
    CHECK(sizeof(RoundlyStatusSnapshot) == 144u);
    CHECK(sizeof(RoundlySurfaceTransferPayload) == 24u);
    CHECK(sizeof(SurfaceKey) == 20u);
    CHECK(sizeof(RoundlySurfaceTransferV2Payload) == 60u);
    CHECK(sizeof(RoundlyPresentedSurfacePayload) == 64u);

    SurfaceKey key{ 0x01DB5A0011223344ull, 0x111DA629u, 3ull };
    CHECK(is_valid_surface_key(key));
    CHECK(surface_keys_equal(key, SurfaceKey{ 0x01DB5A0011223344ull, 0x111DA629u, 3ull }));
    CHECK(!is_valid_surface_key(SurfaceKey{ 0ull, 0x111DA629u, 1ull }));
    CHECK(!is_valid_surface_key(SurfaceKey{ 1ull, 0u, 1ull }));
    CHECK(!is_valid_surface_key(SurfaceKey{ 1ull, 0x111DA629u, 0ull }));

    RoundlySurfaceTransferV2Payload xfer{};
    xfer.version = kSurfaceV2PayloadVersion;
    xfer.sizeBytes = sizeof(xfer);
    xfer.key = key;
    xfer.flags = 0u;
    xfer.transferSerial = 7ull;
    xfer.surfaceHandleValue = 0x1234ull;
    xfer.targetPid = 4321u;
    xfer.widthPx = 2880u;
    xfer.heightPx = 96u;
    CHECK(is_valid_surface_transfer_v2_payload(xfer));
    {
        auto bad = xfer;
        bad.version = 1u;
        CHECK(!is_valid_surface_transfer_v2_payload(bad));
        bad = xfer;
        bad.transferSerial = 0ull;
        CHECK(!is_valid_surface_transfer_v2_payload(bad));
        bad = xfer;
        bad.surfaceHandleValue = 0ull;
        CHECK(!is_valid_surface_transfer_v2_payload(bad));
        bad = xfer;
        bad.targetPid = 0u;
        CHECK(!is_valid_surface_transfer_v2_payload(bad));
        bad = xfer;
        bad.widthPx = 0u;
        CHECK(!is_valid_surface_transfer_v2_payload(bad));
    }

    RoundlyLayoutFrame frame{};
    frame.protocolVersion = kProtocolVersion;
    frame.monitorIndex = key.monitorKey;
    frame.edge = static_cast<uint32_t>(TaskbarEdge::Bottom);
    frame.dpi = 192u;
    frame.widthPx = 2880u;
    frame.heightPx = 96u;
    frame.cursorX = 100.0f;
    frame.cursorY = 20.0f;
    frame.shapeCount = 1u;
    frame.shapes[0] = RoundlyShapeRect{ 16.0f, 8.0f, 240.0f, 80.0f, 20.0f, 3.0f, 1u, 1u };
    const uint64_t sig1 = compute_layout_frame_surface_signature(frame);
    CHECK(sig1 != 0ull);
    frame.cursorX = 850.0f;
    CHECK(compute_layout_frame_surface_signature(frame) == sig1);
    frame.shapes[0].w = 244.0f;
    CHECK(compute_layout_frame_surface_signature(frame) != sig1);

    RoundlyPresentedSurfacePayload pres{};
    pres.version = kSurfaceV2PayloadVersion;
    pres.sizeBytes = sizeof(pres);
    pres.key = key;
    pres.flags = kPresentedSurfaceAllFlags;
    pres.presentCount = 2ull;
    pres.layoutSignature = sig1;
    pres.widthPx = 2880u;
    pres.heightPx = 96u;
    pres.configRevision = 5u;
    pres.backdropSource = static_cast<uint32_t>(PresentedBackdropSource::Wallpaper);
    CHECK(is_valid_presented_surface_payload(pres));
    CHECK(are_surface_v2_records_compatible(key, 2880u, 96u, pres, 2880u, 96u));
    CHECK(!are_surface_v2_records_compatible(key, 1920u, 96u, pres, 2880u, 96u));
    CHECK(!are_surface_v2_records_compatible(SurfaceKey{ key.workerEpoch, key.monitorKey, 2ull }, 2880u, 96u, pres));

    // Stale generation and stale presentCount detection
    {
        auto olderGen = pres;
        olderGen.key.surfaceGeneration = 2ull;
        CHECK(is_presented_surface_stale(pres, olderGen));
        CHECK(!is_presented_surface_stale(olderGen, pres));

        auto olderPresent = pres;
        olderPresent.presentCount = 1ull;
        CHECK(is_presented_surface_stale(pres, olderPresent));

        auto badSource = pres;
        badSource.backdropSource = static_cast<uint32_t>(PresentedBackdropSource::None);
        CHECK(!is_valid_presented_surface_payload(badSource));

        auto missingBackdropFlag = pres;
        missingBackdropFlag.flags = kPresentedSurfaceFlagValid | kPresentedSurfaceFlagHasGeometry;
        CHECK(!is_valid_presented_surface_payload(missingBackdropFlag));
    }

    CHECK(ipc_role_allowed_for_message(IpcPeerRole::Render, RoundlyIpcMsgType::PresentedSurface));
    CHECK(!ipc_role_allowed_for_message(IpcPeerRole::Settings, RoundlyIpcMsgType::PresentedSurface));
}

void test_ga1c_ipc_hardening_and_invalidation_contracts() {
    std::printf("--- GA-1C IPC hardening & Surface v2 invalidation contracts ---\n");

    // Packed struct sizes remain strictly backward-compatible.
    CHECK(sizeof(RoundlySurfaceTransferV2Payload) == 60u);
    CHECK(sizeof(RoundlyPresentedSurfacePayload) == 64u);

    // Explicit invalidation flag is additive and never mistaken for a display-ready surface.
    const RoundlyPresentedSurfacePayload inv =
        make_invalidated_presented_surface_payload(777ull, 0x12345678u, 2ull, 0ull);
    CHECK(is_presented_surface_invalidated(inv));
    CHECK(is_valid_presented_surface_wire_payload(inv));
    CHECK(!is_valid_presented_surface_payload(inv));

    // Invalidated payload requires non-zero workerEpoch and monitorKey.
    {
        auto badEpoch = inv;
        badEpoch.key.workerEpoch = 0ull;
        CHECK(!is_presented_surface_invalidated(badEpoch));
        CHECK(!is_valid_presented_surface_wire_payload(badEpoch));

        auto badMon = inv;
        badMon.key.monitorKey = 0u;
        CHECK(!is_presented_surface_invalidated(badMon));
        CHECK(!is_valid_presented_surface_wire_payload(badMon));
    }

    // Separate change flag for surface invalidation.
    CHECK(kWallpaperSurfaceInvalidated != 0u);
    CHECK((kWallpaperSurfaceInvalidated & kWallpaperSurfacePresented) == 0u);
    CHECK((kWallpaperSurfaceInvalidated & kWallpaperMonitorRemoved) == 0u);

    // Win32 SQOS client flags block token impersonation.
    CHECK((kIpcClientCreateFileFlags & FILE_FLAG_OVERLAPPED) != 0u);
    CHECK((kIpcClientCreateFileFlags & SECURITY_SQOS_PRESENT) != 0u);
    CHECK((kIpcClientCreateFileFlags & SECURITY_IDENTIFICATION) != 0u);

    // CurrentUserSecurityAttributes includes Mandatory Integrity Label S:(ML;;NW;;;ME).
    {
        CurrentUserSecurityAttributes sec;
        CHECK(sec.init());
        CHECK(sec.sd != nullptr);
        LPWSTR labelSddl = nullptr;
        const BOOL ok = ConvertSecurityDescriptorToStringSecurityDescriptorW(
            sec.sd,
            SDDL_REVISION_1,
            LABEL_SECURITY_INFORMATION,
            &labelSddl,
            nullptr);
        CHECK(ok != FALSE && labelSddl != nullptr);
        if (labelSddl) {
            const std::wstring s(labelSddl);
            CHECK(s.find(L"ML;;NW;;;ME") != std::wstring::npos);
            LocalFree(labelSddl);
        }
    }

    // ipc_flush_pipe_bounded never spawns threads and rejects invalid handle / signaled stop.
    {
        CHECK(!ipc_flush_pipe_bounded(nullptr, nullptr, 100));
        CHECK(!ipc_flush_pipe_bounded(INVALID_HANDLE_VALUE, nullptr, 100));
        HANDLE stopEvt = CreateEventW(nullptr, TRUE, TRUE, nullptr);
        CHECK(stopEvt != nullptr);
        if (stopEvt) {
            CHECK(!ipc_flush_pipe_bounded(stopEvt, stopEvt, 100));
            CloseHandle(stopEvt);
        }
    }
}

} // namespace

int main() {
    const std::filesystem::path migPath = find_fixture_file("tests/fixtures/material_first/migration_fixtures.json");
    const std::filesystem::path appPath = find_fixture_file("tests/fixtures/material_first/appearance_fixtures.json");
    const std::filesystem::path liquidProfilesPath = find_fixture_file("tests/fixtures/liquid/profiles.json");
    const std::filesystem::path liquidReadmePath = find_fixture_file("tests/fixtures/liquid/README.md");
    CHECK_MSG(!migPath.empty(), "Locate migration_fixtures.json");
    CHECK_MSG(!appPath.empty(), "Locate appearance_fixtures.json");
    CHECK_MSG(!liquidProfilesPath.empty(), "Locate liquid profiles.json");
    CHECK_MSG(!liquidReadmePath.empty(), "Locate liquid README.md");

    const std::string migrationJson = read_text_file(migPath);
    const std::string appearanceJson = read_text_file(appPath);
    const std::string liquidProfilesJson = read_text_file(liquidProfilesPath);

    test_ipc_contracts();
    test_schema4_codec_and_sweep(migrationJson);
    test_frost_curve_and_presets(appearanceJson);
    test_migration(migrationJson);
    test_appearance_contracts(appearanceJson);
    test_glass_optics_contracts();
    test_liquid_optics_and_parity(liquidProfilesJson);
    test_liquid_v2_contracts();
    test_render_api_types();
    test_surface_v2_ipc_contracts();
    test_ga1c_ipc_hardening_and_invalidation_contracts();

    std::printf("roundly_contracts_tests: checks=%d failures=%d\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
