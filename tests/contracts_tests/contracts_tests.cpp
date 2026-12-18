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

    // Golden vectors from spec & fixture JSON
    const std::array<uint32_t, 7> goldenCodes = {
        0x04000000u,
        0x04043200u,
        0x04063200u,
        0x04000008u,
        0x04040009u,
        0x04010007u,
        0x0400FF06u
    };
    CHECK(encode_preset_schema4(MaterialId::LiquidGlass, 0u, CompactDockPref::ThemeDefault, false) == goldenCodes[0]);
    CHECK(encode_preset_schema4(MaterialId::LiquidGlass, 50u, CompactDockPref::ThemeDefault, true) == goldenCodes[1]);
    CHECK(encode_preset_schema4(MaterialId::LiquidGlass, 50u, CompactDockPref::ExplicitOn, true) == goldenCodes[2]);
    CHECK(encode_preset_schema4(MaterialId::Mica, 0u, CompactDockPref::ThemeDefault, false) == goldenCodes[3]);
    CHECK(encode_preset_schema4(MaterialId::MicaAlt, 0u, CompactDockPref::ThemeDefault, true) == goldenCodes[4]);
    CHECK(encode_preset_schema4(MaterialId::Blur, 0u, CompactDockPref::ExplicitOff, false) == goldenCodes[5]);
    CHECK(encode_preset_schema4(MaterialId::Acrylic, kVariantCustom, CompactDockPref::ThemeDefault, false) == goldenCodes[6]);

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
                    CHECK(preset_schema(code) == kPresetSchemaV4);
                    const DecodedMaterialCode d = decode_material_code(code);
                    CHECK(d.schema == kPresetSchemaV4);
                    CHECK(d.valid);
                    CHECK(!d.isFutureSchema);
                    CHECK(d.materialId == mat);
                    CHECK(d.variant == var);
                    const CompactDockPref expectedPref = (pref == CompactDockPref::Reserved)
                        ? CompactDockPref::ThemeDefault
                        : pref;
                    CHECK(d.compactPref == expectedPref);
                    CHECK(d.adaptiveWallpaperColor == adapt);

                    const uint32_t toggledAdapt = with_adaptive_wallpaper_color(code, !adapt);
                    CHECK(decode_material_code(toggledAdapt).adaptiveWallpaperColor == !adapt);
                    CHECK(decode_material_code(toggledAdapt).compactPref == expectedPref);

                    const uint32_t flippedCompact = with_compact_pref(code, CompactDockPref::ExplicitOff);
                    CHECK(decode_material_code(flippedCompact).compactPref == CompactDockPref::ExplicitOff);
                    CHECK(decode_material_code(flippedCompact).adaptiveWallpaperColor == adapt);

                    for (LayoutMode mode : modes) {
                        const bool resolved = resolve_compact_dock_enabled(code, mode);
                        if (expectedPref == CompactDockPref::ExplicitOff) {
                            CHECK(!resolved);
                        } else if (expectedPref == CompactDockPref::ExplicitOn) {
                            CHECK(resolved);
                        } else {
                            CHECK(resolved == default_compact_for_layout(mode));
                        }
                    }
                }
            }
        }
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
        CHECK(near_eq(m.tintR, 0x26 / 255.0f));
        CHECK(near_eq(m.tintG, 0x31 / 255.0f));
        CHECK(near_eq(m.tintB, 0x3B / 255.0f));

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
    CHECK(defCfg.activePresetIndex == 0x04002300u);
    CHECK(defCfg.baseLayout.mode == static_cast<uint32_t>(LayoutMode::Islands));
    CHECK(resolve_compact_dock_enabled(defCfg.activePresetIndex, LayoutMode::Islands));
    CHECK(!decode_material_code(defCfg.activePresetIndex).adaptiveWallpaperColor);

    RoundlyConfigSnapshot ortho = defCfg;
    ortho.activePresetIndex = with_adaptive_wallpaper_color(
        with_compact_pref_v4(ortho.activePresetIndex, CompactDockPref::ExplicitOff), true);
    ortho.baseLayout.sizeMode = static_cast<uint32_t>(TaskbarSizeMode::Custom);
    ortho.baseLayout.customThicknessPx = 56.0f;
    ortho.baseLayout.clickThroughBetweenIcons = 1u;
    ortho.baseLayout.fittsEdgeExtend = 0u;
    ortho.states[static_cast<size_t>(DynamicStateId::StartOpen)].enabled = 1u;
    ortho.states[static_cast<size_t>(DynamicStateId::StartOpen)].material.tintR = 0.77f;

    apply_material_selection(ortho, MaterialId::MicaAlt, 0u);
    CHECK(decode_material_code(ortho.activePresetIndex).materialId == MaterialId::MicaAlt);
    CHECK(decode_material_code(ortho.activePresetIndex).compactPref == CompactDockPref::ExplicitOff);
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
        CHECK(c.activePresetIndex == 0x04020006u);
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
        CHECK(s1.activePresetIndex == 0x04020006u);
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
        CHECK(near_eq(c.baseMaterial.tintR, 0x26 / 255.0f));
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
        CHECK(near_eq(c.baseMaterial.tintR, 0x2C / 255.0f));
        CHECK(near_eq(c.baseMaterial.blur, 16.0f));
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

    // 8. v3 ID 6 (ChromebookPill compact ON) -> ExplicitOn preserved, layout untouched
    {
        RoundlyConfigSnapshot pillAcrylic = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill);
        pillAcrylic.activePresetIndex = 0x03000006u;
        pillAcrylic.baseMaterial = make_material_acrylic();
        pillAcrylic.baseLayout.capsuleCornerRadius = 9.0f;
        pillAcrylic.baseLayout.squircleExp = 3.2f;
        pillAcrylic.baseLayout.islandGap = 12.0f;
        CHECK(migrate_config_snapshot(pillAcrylic));
        CHECK(pillAcrylic.activePresetIndex == 0x04020006u);
        CHECK(resolve_compact_dock_enabled(pillAcrylic.activePresetIndex, LayoutMode::ChromebookPill));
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
            cfg.baseMaterial = make_material_acrylic();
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
        CHECK(near_eq(out.minBackgroundY, light ? 0.195f : 0.0f));
        CHECK(near_eq(out.maxBackgroundY, !light ? 0.165f : 1.0f));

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

    // Dark MicaAlt OFF (#121212) vs Dark Mica (#202020) depth separation on #000000
    {
        const auto blackImg = make_solid_bgra(32u, 32u, 0u, 0u, 0u);
        const WallpaperAnalysis blackAn = analyze_wallpaper(
            { blackImg.data(), 32u, 32u, 32u * 4u },
            { blackImg.data(), 32u, 8u, 32u * 4u });
        const GlassMaterialParams micaMat = make_material(MaterialId::Mica, 0u);
        const GlassMaterialParams micaAltMat = make_material(MaterialId::MicaAlt, 0u);
        CHECK(near_eq(micaAltMat.tintR, 0x12 / 255.0f));
        CHECK(near_eq(micaAltMat.tintG, 0x12 / 255.0f));
        CHECK(near_eq(micaAltMat.tintB, 0x12 / 255.0f));

        AppearanceContext darkOff{};
        darkOff.systemLight = false;
        darkOff.transparencyEnabled = true;
        darkOff.adaptiveWallpaperColor = false;
        const ResolvedMaterialAppearance micaOff = resolve_material_appearance(micaMat, blackAn, darkOff);
        const ResolvedMaterialAppearance altOff = resolve_material_appearance(micaAltMat, blackAn, darkOff);
        CHECK(near_eq(altOff.tint.r, 0x12 / 255.0f));
        CHECK(near_eq(altOff.tint.g, 0x12 / 255.0f));
        CHECK(near_eq(altOff.tint.b, 0x12 / 255.0f));
        CHECK(near_eq(altOff.luminosityOpacity, 0.96f));
        CHECK(near_eq(altOff.tintOpacity, 0.55f));
        CHECK(near_eq(altOff.maxBackgroundY, 0.165f));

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
    CHECK(near_eq(rNoLuma.minBackgroundY, 0.195f, 1e-5f));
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
    CHECK(mExternal.hover == 0.0f && mExternal.press == 0.0f && mExternal.parallaxDip == 0.0f && mExternal.shaderGlintEnabled == 0.0f);
    const LiquidMotionOptics mHover = compute_liquid_motion_optics(1.0f, 0.0f, false);
    CHECK(near_eq(mHover.hover, 1.0f) && mHover.parallaxDip >= 0.4f && mHover.parallaxDip <= 0.8f && near_eq(mHover.shaderGlintEnabled, 1.0f));
    const LiquidMotionOptics mHalf = compute_liquid_motion_optics(0.5f, 0.6f, false);
    CHECK(mHalf.parallaxDip >= 0.4f && mHalf.parallaxDip <= 0.8f && near_eq(mHalf.press, 0.6f));
    const LiquidMotionOptics mIdle = compute_liquid_motion_optics(0.0f, 0.0f, false);
    CHECK(near_eq(mIdle.parallaxDip, 0.0f));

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
    CHECK(sizeof(RoundlyMonitorAppearancePayload) == 244u);
}

} // namespace

int main() {
    const std::filesystem::path migPath = find_fixture_file("tests/fixtures/material_first/migration_fixtures.json");
    const std::filesystem::path appPath = find_fixture_file("tests/fixtures/material_first/appearance_fixtures.json");
    CHECK_MSG(!migPath.empty(), "Locate migration_fixtures.json");
    CHECK_MSG(!appPath.empty(), "Locate appearance_fixtures.json");

    const std::string migrationJson = read_text_file(migPath);
    const std::string appearanceJson = read_text_file(appPath);

    test_ipc_contracts();
    test_schema4_codec_and_sweep(migrationJson);
    test_frost_curve_and_presets(appearanceJson);
    test_migration(migrationJson);
    test_appearance_contracts(appearanceJson);
    test_glass_optics_contracts();
    test_render_api_types();

    std::printf("roundly_contracts_tests: checks=%d failures=%d\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
