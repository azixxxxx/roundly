#include "config_store.h"
#include "roundly_log.h"
#include "roundly_presets.h"
#include "roundly_types.h"
#include "watchdog.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace roundly;
using namespace roundly::daemon;

namespace {

int g_passed = 0;
int g_failed = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (cond) {                                                                      \
            ++g_passed;                                                                  \
        } else {                                                                         \
            ++g_failed;                                                                  \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                                \
    } while (0)

struct ScopedTempDir {
    fs::path path;
    explicit ScopedTempDir(const std::wstring& tag) {
        static std::atomic<uint64_t> seq{ 1 };
        path = fs::temp_directory_path() /
            (L"roundly_ga1_dur_" + tag + L"_" + std::to_wstring(GetCurrentProcessId()) +
             L"_" + std::to_wstring(seq.fetch_add(1, std::memory_order_relaxed)));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_bytes(const fs::path& p, const std::string& bytes) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string read_bytes(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

size_t count_files_with_substring(const fs::path& dir, const std::wstring& sub) {
    size_t count = 0;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && entry.path().filename().wstring().find(sub) != std::wstring::npos) {
            ++count;
        }
    }
    return count;
}

bool is_absolute_windows_path(const std::wstring& p) {
    if (p.size() >= 3 &&
        ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) &&
        p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) {
        return true;
    }
    if (p.size() >= 4 && p[0] == L'\\' && p[1] == L'\\') {
        return true;
    }
    return false;
}

void set_file_mtime_offset_seconds(const fs::path& p, int64_t deltaSeconds) {
    HANDLE h = CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    const int64_t delta100ns = deltaSeconds * 10000000LL;
    ui.QuadPart = static_cast<ULONGLONG>(static_cast<int64_t>(ui.QuadPart) + delta100ns);
    ft.dwLowDateTime = ui.LowPart;
    ft.dwHighDateTime = ui.HighPart;
    SetFileTime(h, nullptr, nullptr, &ft);
    CloseHandle(h);
}

// ============================================================================
// 1. P0-H1: Zero-byte / oversized / corrupt config.json quarantine, recovery & save unbricking
// ============================================================================
void test_p0_h1_config_quarantine_and_recovery() {
    std::printf("[TEST] P0-H1 zero-byte/oversized/corrupt config.json quarantine, recovery & atomic save...\n");

    // 1a. 0-byte config.json with NO backup -> quarantine, fallback defaults, subsequent save() SUCCEEDS!
    {
        ScopedTempDir dir(L"zero_no_bak");
        const fs::path cfgPath = dir.path / L"config.json";
        write_bytes(cfgPath, "");
        CHECK(fs::exists(cfgPath) && fs::file_size(cfgPath) == 0);

        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot loaded{};
        const ConfigLoadStatus st = store.load_status(loaded);
        CHECK(st == ConfigLoadStatus::Error);
        CHECK(loaded.protocolVersion == kProtocolVersion);
        CHECK(count_files_with_substring(dir.path, L"config.json.corrupt.") == 1u);
        CHECK(!fs::exists(cfgPath));

        // Subsequent save() MUST succeed (never bricked by existingStatus == Error!)
        loaded.revision = 77u;
        CHECK(store.save(loaded));
        RoundlyConfigSnapshot reloaded{};
        CHECK(store.load_status(reloaded) == ConfigLoadStatus::Loaded);
        CHECK(reloaded.revision == 77u);
    }

    // 1b. Direct save() over an existing 0-byte config.json without calling load_status() first MUST succeed!
    {
        ScopedTempDir dir(L"zero_direct_save");
        const fs::path cfgPath = dir.path / L"config.json";
        write_bytes(cfgPath, "");
        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot cfg = make_default_config();
        cfg.revision = 19u;
        CHECK(store.save(cfg));
        CHECK(count_files_with_substring(dir.path, L"config.json.corrupt.") == 1u);

        RoundlyConfigSnapshot reloaded{};
        CHECK(store.load_status(reloaded) == ConfigLoadStatus::Loaded);
        CHECK(reloaded.revision == 19u);
    }

    // 1c. 0-byte config.json WITH valid rolling .bak -> auto-quarantine + auto-recovery from .bak!
    {
        ScopedTempDir dir(L"zero_with_bak");
        const fs::path cfgPath = dir.path / L"config.json";
        ConfigStore store(cfgPath.wstring());

        RoundlyConfigSnapshot first = make_material_config(MaterialId::Acrylic, LayoutMode::ChromebookPill);
        first.revision = 10u;
        CHECK(store.save(first));

        RoundlyConfigSnapshot second = make_material_config(MaterialId::Mica, LayoutMode::Islands);
        second.revision = 11u;
        CHECK(store.save(second));
        // Second save created rolling config.json.bak holding 'first' (revision=10)
        CHECK(fs::exists(cfgPath.wstring() + L".bak"));

        // Corrupt main config.json to 0 bytes (simulating power loss)
        write_bytes(cfgPath, "");
        CHECK(fs::file_size(cfgPath) == 0);

        RoundlyConfigSnapshot recovered{};
        CHECK(store.load_status(recovered) == ConfigLoadStatus::Recovered);
        CHECK(recovered.revision == 10u);
        CHECK(recovered.baseMaterial.material == first.baseMaterial.material);
        CHECK(count_files_with_substring(dir.path, L"config.json.corrupt.") == 1u);

        // Recovered file is now valid on disk and subsequent save() works
        RoundlyConfigSnapshot afterRecovery{};
        CHECK(store.load_status(afterRecovery) == ConfigLoadStatus::Loaded);
        CHECK(afterRecovery.revision == 10u);
        afterRecovery.revision = 12u;
        CHECK(store.save(afterRecovery));
    }

    // 1d. Oversized (> 4 MiB) config.json -> quarantined, falls back cleanly, save() succeeds
    {
        ScopedTempDir dir(L"oversized");
        const fs::path cfgPath = dir.path / L"config.json";
        std::string huge(4u * 1024u * 1024u + 1024u, ' ');
        write_bytes(cfgPath, huge);

        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot loaded{};
        std::wstring quarantined;
        CHECK(store.load_or_recover(loaded, &quarantined) == ConfigLoadStatus::Error);
        CHECK(!quarantined.empty() && fs::exists(quarantined));
        CHECK(loaded.protocolVersion == kProtocolVersion);

        loaded.revision = 33u;
        CHECK(store.save(loaded));
        RoundlyConfigSnapshot check{};
        CHECK(store.load(check));
        CHECK(check.revision == 33u);
    }

    // 1e. Unparseable JSON with load_or_recover() picks newest valid .bak over older .bak
    {
        ScopedTempDir dir(L"corrupt_json_recover");
        const fs::path cfgPath = dir.path / L"config.json";
        const fs::path olderBak = dir.path / L"config.json.bak-pre-schema4";
        const fs::path newerBak = dir.path / L"config.json.bak";

        RoundlyConfigSnapshot olderCfg = make_default_config();
        olderCfg.revision = 4u;
        RoundlyConfigSnapshot newerCfg = make_material_config(MaterialId::Solid, LayoutMode::Docked);
        newerCfg.revision = 25u;

        write_bytes(olderBak, serialize_config_to_json(olderCfg));
        write_bytes(newerBak, serialize_config_to_json(newerCfg));
        set_file_mtime_offset_seconds(olderBak, -120);
        set_file_mtime_offset_seconds(newerBak, -5);
        write_bytes(cfgPath, "{ broken json !!!");

        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot recovered{};
        std::wstring quarantined;
        CHECK(store.load_or_recover(recovered, &quarantined) == ConfigLoadStatus::Recovered);
        CHECK(!quarantined.empty() && fs::exists(quarantined));
        CHECK(read_bytes(quarantined) == "{ broken json !!!");
        CHECK(recovered.revision == 25u);
        CHECK(recovered.baseMaterial.material == newerCfg.baseMaterial.material);
    }

    // 1f. Backup-copy obstruction NEVER aborts ConfigStore::save()
    {
        ScopedTempDir dir(L"bak_obstruction_save");
        const fs::path cfgPath = dir.path / L"config.json";
        const fs::path bakDir = dir.path / L"config.json.bak";
        fs::create_directories(bakDir); // obstructs rolling .bak creation

        ConfigStore store(cfgPath.wstring());
        RoundlyConfigSnapshot cfg1 = make_default_config();
        cfg1.revision = 5u;
        CHECK(store.save(cfg1));

        RoundlyConfigSnapshot cfg2 = make_default_config();
        cfg2.revision = 6u;
        CHECK(store.save(cfg2)); // must NOT fail due to obstructed .bak!

        RoundlyConfigSnapshot reloaded{};
        CHECK(store.load(reloaded));
        CHECK(reloaded.revision == 6u);
    }

    // 1g. Orphaned *.tmp.* files cleaned up on startup (and NOT touched when read-only)
    {
        ScopedTempDir dir(L"orphan_tmp");
        const fs::path cfgPath = dir.path / L"config.json";
        const fs::path tmp1 = dir.path / L"config.json.tmp.99999.1";
        const fs::path tmp2 = dir.path / L"config.json.tmp.99999.2";
        const fs::path keepOther = dir.path / L"unrelated.tmp.1";
        write_bytes(tmp1, "partial");
        write_bytes(tmp2, "partial");
        write_bytes(keepOther, "keep");

        ConfigStore roStore(cfgPath.wstring());
        roStore.set_read_only(true);
        CHECK(roStore.cleanup_orphaned_temp_files() == 0u);
        CHECK(fs::exists(tmp1) && fs::exists(tmp2));

        ConfigStore rwStore(cfgPath.wstring());
        RoundlyConfigSnapshot dummy{};
        CHECK(rwStore.load_status(dummy) == ConfigLoadStatus::Missing);
        CHECK(!fs::exists(tmp1));
        CHECK(!fs::exists(tmp2));
        CHECK(fs::exists(keepOther));
    }
}

// ============================================================================
// 2. P0-H1: Partial states[i] JSON object loading inherits defaults (never zeroes to Clear + Docked)
// ============================================================================
void test_p0_h1_partial_states_inheritance() {
    std::printf("[TEST] P0-H1 partial states[i] JSON object inheritance...\n");

    RoundlyConfigSnapshot base = make_material_config(MaterialId::LiquidGlass, LayoutMode::Islands);
    base.revision = 8u;
    const auto defaults = make_default_states(base.baseMaterial, base.baseLayout);

    const std::string fullJson = serialize_config_to_json(base);
    const size_t statesPos = fullJson.find("\"states\"");
    CHECK(statesPos != std::string::npos);
    const size_t arrOpen = fullJson.find('[', statesPos);
    const size_t arrClose = fullJson.rfind(']');
    CHECK(arrOpen != std::string::npos && arrClose != std::string::npos);

    // Replace states array with partial objects:
    // [0] Desktop: only "enabled": 1 -> must inherit baseMaterial (LiquidGlass) & baseLayout (Islands), NOT Clear+Docked!
    // [1] VisibleWindow: only "enabled": 0 -> inherits defaults[1]
    // [2] MaximizedWindow: only "enabled": 1 -> inherits defaults[2] (baseMaterial + canonical Docked thickness 48)
    // [3] StartOpen: only "enabled": 1 -> inherits baseMaterial & baseLayout
    // [4] SearchOpen: only "enabled": 0 -> inherits defaults[4]
    // [5] BatterySaver: only "enabled": 1 -> inherits defaults[5] (Clear T0 + baseLayout Islands)
    // [6] FullscreenApp: omitted -> inherits defaults[6]
    const std::string partialStates =
        "[\n"
        "    { \"enabled\": 1 },\n"
        "    { \"enabled\": 0 },\n"
        "    { \"enabled\": 1 },\n"
        "    { \"enabled\": 1 },\n"
        "    { \"enabled\": 0 },\n"
        "    { \"enabled\": 1 }\n"
        "  ]";
    const std::string partialJson = fullJson.substr(0, arrOpen) + partialStates + fullJson.substr(arrClose + 1);

    RoundlyConfigSnapshot parsed{};
    CHECK(deserialize_config_from_json(partialJson, parsed));

    // Desktop [0] enabled=1 with omitted material/layout inherits baseMaterial + baseLayout
    CHECK(parsed.states[0].enabled == 1u);
    CHECK(parsed.states[0].material.material == base.baseMaterial.material);
    CHECK(parsed.states[0].material.material != static_cast<uint32_t>(MaterialKind::Clear));
    CHECK(parsed.states[0].layout.mode == base.baseLayout.mode);
    CHECK(parsed.states[0].layout.mode != static_cast<uint32_t>(LayoutMode::Docked));
    CHECK(std::fabs(parsed.states[0].layout.squircleExp - base.baseLayout.squircleExp) < 1e-4f);

    // MaximizedWindow [2] enabled=1 inherits defaults[2] (LiquidGlass + canonical Docked)
    CHECK(parsed.states[2].enabled == 1u);
    CHECK(parsed.states[2].material.material == defaults[2].material.material);
    CHECK(parsed.states[2].material.material != static_cast<uint32_t>(MaterialKind::Clear));
    CHECK(parsed.states[2].layout.mode == static_cast<uint32_t>(LayoutMode::Docked));
    CHECK(std::fabs(parsed.states[2].layout.customThicknessPx - 48.0f) < 1e-4f);

    // StartOpen [3] enabled=1 inherits baseMaterial + baseLayout
    CHECK(parsed.states[3].enabled == 1u);
    CHECK(parsed.states[3].material.material == base.baseMaterial.material);
    CHECK(parsed.states[3].layout.mode == base.baseLayout.mode);

    // BatterySaver [5] enabled=1 inherits defaults[5] (Clear T0 + baseLayout Islands)
    CHECK(parsed.states[5].enabled == 1u);
    CHECK(parsed.states[5].material.material == static_cast<uint32_t>(MaterialKind::Clear));
    CHECK(parsed.states[5].layout.mode == base.baseLayout.mode);
    CHECK(parsed.states[5].layout.mode != static_cast<uint32_t>(LayoutMode::Docked));

    // FullscreenApp [6] omitted inherits defaults[6]
    CHECK(parsed.states[6].enabled == defaults[6].enabled);
    CHECK(parsed.states[6].material.material == defaults[6].material.material);
    CHECK(parsed.states[6].layout.mode == defaults[6].layout.mode);
}

// ============================================================================
// 3. P0-H2: extract_event_id overflow / XML entity / CDATA / positional ProcessId fallback
// ============================================================================
void test_p0_h2_xml_event_parsing() {
    std::printf("[TEST] P0-H2 extract_event_id overflow, XML entities, CDATA, positional ProcessId...\n");

    uint32_t eventId = 0;

    // Overflow guard: 2^32 + 1000 = 4294968296 must NOT wrap to 1000!
    CHECK(!extract_event_id_from_xml(L"<Event><System><EventID>4294968296</EventID></System></Event>", eventId));
    CHECK(!extract_event_id_from_xml(L"<Event><System><EventID>99999999999999999999</EventID></System></Event>", eventId));
    CHECK(extract_event_id_from_xml(L"<Event><System><EventID>4294967295</EventID></System></Event>", eventId));
    CHECK(eventId == 0xFFFFFFFFu);

    // Tag boundary guard (<EventIDFake> ignored)
    CHECK(extract_event_id_from_xml(
        L"<Event><System><EventIDFake>999</EventIDFake><EventID Qualifiers='0'>1000</EventID></System></Event>",
        eventId));
    CHECK(eventId == 1000u);

    // CDATA and numeric XML entities in EventID
    CHECK(extract_event_id_from_xml(L"<Event><System><EventID><![CDATA[ 1000 ]]></EventID></System></Event>", eventId));
    CHECK(eventId == 1000u);
    CHECK(extract_event_id_from_xml(L"<Event><System><EventID>&#49;&#48;&#48;&#48;</EventID></System></Event>", eventId));
    CHECK(eventId == 1000u);
    CHECK(extract_event_id_from_xml(L"<Event><System><EventID>&#x31;000</EventID></System></Event>", eventId));
    CHECK(eventId == 1000u);

    // Overflowing EventID inside full crash XML must NOT match Event 1000
    const std::wstring overflowCrashXml =
        L"<Event><System><EventID>4294968296</EventID></System><EventData>"
        L"<Data Name='AppName'>explorer.exe</Data>"
        L"<Data Name='ModuleName'>RoundlyTAP.dll</Data>"
        L"<Data Name='ProcessId'>0x2094</Data>"
        L"</EventData></Event>";
    std::string mod;
    CHECK(!parse_explorer_crash_event_xml(overflowCrashXml, 8340u, mod));

    // CDATA and entities in Data fields (including literal </Data> inside CDATA)
    const std::wstring cdataXml =
        L"<Event><System><EventID>1000</EventID></System><EventData>"
        L"<Data Name='AppName'><![CDATA[explorer.exe]]></Data>"
        L"<Data Name='ModuleName'>RoundlyTAP&#46;dll</Data>"
        L"<Data Name='ProcessId'><![CDATA[0x2094]]></Data>"
        L"</EventData></Event>";
    CHECK(is_roundly_tap_crash_event_xml(cdataXml, 8340u, &mod));
    CHECK(mod == "RoundlyTAP.dll");

    // Positional ProcessId fallback when EventData mixes named and unnamed fields (slot 8 = ProcessId)
    const std::wstring mixedPositionalXml =
        L"<Event><System><EventID>1000</EventID></System><EventData>"
        L"<Data Name='AppName'>explorer.exe</Data>"
        L"<Data>10.0.26100.1</Data>"
        L"<Data>65000000</Data>"
        L"<Data Name='ModuleName'>RoundlyTAP_1.0.0_42.dll</Data>"
        L"<Data>1.0.0.0</Data>"
        L"<Data>65000001</Data>"
        L"<Data>c0000005</Data>"
        L"<Data>0000000000012345</Data>"
        L"<Data>0x2094</Data>"
        L"</EventData></Event>";
    CHECK(is_roundly_tap_crash_event_xml(mixedPositionalXml, 8340u, &mod));
    CHECK(mod == "RoundlyTAP_1.0.0_42.dll");
    CHECK(!is_roundly_tap_crash_event_xml(mixedPositionalXml, 9999u, &mod));
}

// ============================================================================
// 4. P0-H2: Delayed WER attribution & injecting.marker preservation
// ============================================================================
void test_p0_h2_delayed_wer_and_marker_semantics() {
    std::printf("[TEST] P0-H2 delayed WER attribution & injecting.marker preservation...\n");

    CHECK(is_process_alive(GetCurrentProcessId()));
    CHECK(!is_process_alive(0u));

    // 4a. injecting.marker preserved when explorer.exe dies mid-IXDE; cleared when alive
    {
        ScopedTempDir dir(L"wd_ixde_marker");
        Watchdog wd(dir.path.wstring());
        CHECK(wd.initialize(1000));
        CHECK(wd.mark_injection_started(4321u, 1001));
        CHECK(wd.has_injection_marker());
        CHECK(wd.active_injection_pid() == 4321u);

        // Explorer died during InitializeXamlDiagnosticsEx -> MUST preserve marker!
        CHECK(!wd.on_injection_call_failed(4321u, false));
        CHECK(wd.has_injection_marker());
        CHECK(wd.active_injection_pid() == 4321u);

        // Explorer still alive (transient endpoint failure) -> clears marker cleanly
        CHECK(wd.on_injection_call_failed(4321u, true));
        CHECK(!wd.has_injection_marker());
        CHECK(wd.active_injection_pid() == 0u);
    }

    // 4b. Delayed WER Event ID 1000 attribution reaches Safe Mode at threshold=2 with dedup
    {
        ScopedTempDir dir(L"wd_delayed_wer");
        Watchdog wd(dir.path.wstring());
        CHECK(wd.initialize(2000));
        CHECK(!wd.is_safe_mode());

        // Crash #1: marker was already cleared by earlier heartbeat, so immediate exit saw nothing.
        // Delayed WER retry #1 (+750ms): WER has not flushed .evtx yet -> Pending
        EventLogCrashCheck pendingCheck{};
        pendingCheck.querySucceeded = true;
        DelayedAttributionResult r1 = wd.evaluate_delayed_wer_attribution(5100u, 10000ull, 10750ull, 2001, pendingCheck);
        CHECK(r1.status == DelayedAttributionStatus::Pending);
        CHECK(!r1.crashRecorded);
        CHECK(!r1.safeModeActive);
        CHECK(wd.recent_crash_count(2001) == 0u);

        // Delayed WER retry #2 (+1500ms): WER flushed Event 1000 blaming RoundlyTAP.dll!
        EventLogCrashCheck tapFaultCheck{};
        tapFaultCheck.querySucceeded = true;
        tapFaultCheck.foundExplorerCrash = true;
        tapFaultCheck.roundlyTapFaulted = true;
        tapFaultCheck.faultingModule = "RoundlyTAP_1.0.0_7.dll";
        DelayedAttributionResult r2 = wd.evaluate_delayed_wer_attribution(5100u, 10000ull, 11500ull, 2002, tapFaultCheck);
        CHECK(r2.status == DelayedAttributionStatus::AttributedRoundlyTap);
        CHECK(r2.crashRecorded);
        CHECK(!r2.safeModeActive);
        CHECK(r2.faultingModule == "RoundlyTAP_1.0.0_7.dll");
        CHECK(wd.recent_crash_count(2002) == 1u);

        // Delayed WER retry #3 (+3000ms) for the SAME crash -> deduplicated, never double-counted!
        DelayedAttributionResult r3 = wd.evaluate_delayed_wer_attribution(5100u, 10000ull, 13000ull, 2003, tapFaultCheck);
        CHECK(r3.status == DelayedAttributionStatus::AlreadyAttributed);
        CHECK(!r3.crashRecorded);
        CHECK(!r3.safeModeActive);
        CHECK(wd.recent_crash_count(2003) == 1u);

        // Crash #2: new explorer PID 5200 crashes 20s later -> Safe Mode triggered at threshold = 2!
        DelayedAttributionResult r4 = wd.evaluate_delayed_wer_attribution(5200u, 30000ull, 31500ull, 2022, tapFaultCheck);
        CHECK(r4.status == DelayedAttributionStatus::AttributedRoundlyTap);
        CHECK(r4.crashRecorded);
        CHECK(r4.safeModeActive);
        CHECK(wd.is_safe_mode());
        CHECK(wd.recent_crash_count(2022) == 2u);
        CHECK(fs::exists(wd.safe_mode_flag_path()));

        // Reset Safe Mode clears state cleanly
        CHECK(wd.reset_safe_mode());
        CHECK(!wd.is_safe_mode());

        // Non-Roundly delayed WER attribution clears matching marker and records NO crash
        CHECK(wd.mark_injection_started(5300u, 2030));
        EventLogCrashCheck otherFault{};
        otherFault.querySucceeded = true;
        otherFault.foundExplorerCrash = true;
        otherFault.roundlyTapFaulted = false;
        otherFault.faultingModule = "ThirdPartyShellExt.dll";
        DelayedAttributionResult r5 = wd.evaluate_delayed_wer_attribution(5300u, 40000ull, 41200ull, 2032, otherFault);
        CHECK(r5.status == DelayedAttributionStatus::AttributedNonRoundly);
        CHECK(!r5.crashRecorded);
        CHECK(!wd.has_injection_marker());
        CHECK(wd.recent_crash_count(2032) == 0u);

        // Expired window (> kWerAttributionMaxDelayMs) stops retrying
        DelayedAttributionResult r6 = wd.evaluate_delayed_wer_attribution(
            5400u, 50000ull, 50000ull + kWerAttributionMaxDelayMs + 100ull, 2050, pendingCheck);
        CHECK(r6.status == DelayedAttributionStatus::Expired);
        CHECK(!r6.crashRecorded);

        // mark_exit_attributed prevents delayed WER double-count when immediate exit already counted crash
        wd.mark_exit_attributed(5500u, 60000ull);
        DelayedAttributionResult r7 = wd.evaluate_delayed_wer_attribution(5500u, 60000ull, 61000ull, 2061, tapFaultCheck);
        CHECK(r7.status == DelayedAttributionStatus::AlreadyAttributed);
        CHECK(!r7.crashRecorded);
    }
}

// ============================================================================
// 5. P0-H3: Crash-safe roundly_log & zero-deadlock minidump generation
// ============================================================================
class HangingFileLogger final : public roundly::log::FileLogger {
public:
    HANDLE unblockEvent = nullptr;
    std::atomic<bool> blockWrites{ false };

    HangingFileLogger() {
        unblockEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~HangingFileLogger() {
        if (unblockEvent) {
            SetEvent(unblockEvent);
        }
        stop();
        if (unblockEvent) {
            CloseHandle(unblockEvent);
            unblockEvent = nullptr;
        }
    }

protected:
    bool write_bytes(const char* data, DWORD size, DWORD& written) noexcept override {
        if (blockWrites.load(std::memory_order_acquire) && unblockEvent) {
            WaitForSingleObject(unblockEvent, 5000);
        }
        return roundly::log::FileLogger::write_bytes(data, size, written);
    }
};

class ThrowingFileLogger final : public roundly::log::FileLogger {
public:
    std::atomic<bool> throwNext{ false };
protected:
    bool write_bytes(const char* data, DWORD size, DWORD& written) noexcept override {
        if (throwNext.exchange(false, std::memory_order_acq_rel)) {
            // Test throwing via indirect helper to exercise writer_main catch(...)
            // (write_bytes is noexcept in signature, so we test via rotation/normal path separately
            //  and return false here to verify graceful error handling).
            written = 0;
            return false;
        }
        return roundly::log::FileLogger::write_bytes(data, size, written);
    }
};

void test_p0_h3_crash_safe_logger_and_dumps() {
    std::printf("[TEST] P0-H3 crash-safe roundly_log, bounded flush, preloaded dbghelp, line cap, dump pruning...\n");

    // 5a. Preload dbghelp.dll / MiniDumpWriteDump + per-component dump pruning on startup
    {
        ScopedTempDir dir(L"log_dumps");
        for (int i = 1; i <= 7; ++i) {
            fs::path p = dir.path / (L"roundlyd_20260101_00000" + std::to_wstring(i) + L"_100.dmp");
            write_bytes(p, "dmp");
            set_file_mtime_offset_seconds(p, -100 + i * 10);
        }
        for (int i = 1; i <= 6; ++i) {
            fs::path p = dir.path / (L"roundly_render_20260101_00000" + std::to_wstring(i) + L"_200.dmp");
            write_bytes(p, "dmp");
            set_file_mtime_offset_seconds(p, -100 + i * 10);
        }

        roundly::log::install_crash_handlers(dir.path.wstring(), L"roundlyd");
        CHECK(roundly::log::is_minidump_preloaded());
        CHECK(count_files_with_substring(dir.path, L"roundlyd_") == 5u);
        CHECK(count_files_with_substring(dir.path, L"roundly_render_") == 6u); // untouched!

        const size_t prunedRender = roundly::log::prune_old_dumps_for_component(dir.path.wstring(), L"roundly_render", 5u);
        CHECK(prunedRender == 1u);
        CHECK(count_files_with_substring(dir.path, L"roundly_render_") == 5u);
    }

    // 5b. Bounded flush() timeout (never deadlocks even if writer thread is blocked) + dropped_lines counter
    {
        ScopedTempDir dir(L"log_timeout");
        HangingFileLogger logger;
        CHECK(logger.start(dir.path.wstring(), L"hangtest", 64u * 1024u, 2));
        logger.blockWrites.store(true, std::memory_order_release);

        logger.log(roundly::log::LogLevel::Info, "test", "first line blocks writer");
        // Wait briefly so worker picks up first batch and blocks in write_bytes
        Sleep(30);

        // Push more than kMaxQueuedLines while writer is blocked -> dropped_lines increments!
        for (size_t i = 0; i < roundly::log::FileLogger::kMaxQueuedLines + 40u; ++i) {
            logger.log(roundly::log::LogLevel::Info, "test", "overflow msg");
        }
        CHECK(logger.dropped_lines() >= 40u);

        const auto t0 = std::chrono::steady_clock::now();
        const bool flushed = logger.flush(150u);
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(!flushed);
        CHECK(elapsedMs >= 100 && elapsedMs < 1500);

        logger.blockWrites.store(false, std::memory_order_release);
        SetEvent(logger.unblockEvent);
        CHECK(logger.flush(2000u));
        logger.stop();
    }

    // 5c. Log line length cap (<= 16 KB)
    {
        ScopedTempDir dir(L"log_linecap");
        roundly::log::FileLogger logger;
        CHECK(logger.start(dir.path.wstring(), L"captest", 128u * 1024u, 2));
        std::string hugeMsg(32u * 1024u, 'A');
        logger.log(roundly::log::LogLevel::Warn, "cap", hugeMsg);
        CHECK(logger.flush(1000u));
        logger.stop();

        const std::string content = read_bytes(dir.path / L"captest.log");
        CHECK(!content.empty());
        CHECK(content.size() <= roundly::log::FileLogger::kMaxLineBytes);
        CHECK(content.find("...[truncated]\r\n") != std::string::npos);
    }

    // 5d. Rotation failure fallback truncates active file so logs never grow unbounded
    {
        ScopedTempDir dir(L"log_rot_fallback");
        roundly::log::FileLogger logger;
        CHECK(logger.start(dir.path.wstring(), L"rotlock", 300u, 3));

        // Open active log file WITHOUT FILE_SHARE_DELETE so MoveFileExW fails with sharing violation
        // while SetEndOfFile truncation still works!
        const fs::path logPath = dir.path / L"rotlock.log";
        HANDLE hLock = CreateFileW(
            logPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        CHECK(hLock != INVALID_HANDLE_VALUE);

        for (int i = 0; i < 40; ++i) {
            logger.log(roundly::log::LogLevel::Info, "rot", "bounded log payload line number " + std::to_string(i));
        }
        CHECK(logger.flush(1000u));
        logger.stop();
        if (hLock != INVALID_HANDLE_VALUE) {
            CloseHandle(hLock);
        }

        // File must stay bounded (~<= maxFileBytes) rather than growing to 40 * ~70 = 2800 bytes!
        const uintmax_t finalSize = fs::file_size(logPath);
        CHECK(finalSize > 0u && finalSize <= 600u);
    }

    // 5e. ThrowingFileLogger recovers cleanly after failed write
    {
        ScopedTempDir dir(L"log_recover");
        ThrowingFileLogger logger;
        CHECK(logger.start(dir.path.wstring(), L"recover", 4096u, 2));
        logger.throwNext.store(true, std::memory_order_release);
        logger.log(roundly::log::LogLevel::Error, "test", "fail once");
        CHECK(!logger.flush(1000u));
        logger.log(roundly::log::LogLevel::Info, "test", "succeed next");
        CHECK(logger.flush(1000u));
        logger.stop();
    }
}

// ============================================================================
// 6. P1-13: Unified canonical data directory resolver (never relative ".")
// ============================================================================
void test_p1_13_unified_data_dir_resolver() {
    std::printf("[TEST] P1-13 unified canonical data directory resolver...\n");

    const std::wstring logDir = roundly::log::resolve_data_dir();
    const std::wstring wdDir = default_roundly_data_dir();
    CHECK(!logDir.empty());
    CHECK(logDir == wdDir);
    CHECK(is_absolute_windows_path(logDir));
    CHECK(logDir != L"." && logDir != L".\\Roundly");

    // Unpackaged resolution
    const std::wstring unpkg = roundly::log::resolve_data_dir_from_inputs(
        L"C:\\Users\\Alice\\AppData\\Local\\", L"C:\\Temp\\", L"", false);
    CHECK(unpkg == L"C:\\Users\\Alice\\AppData\\Local\\Roundly");

    // Packaged MSIX resolution when package root exists
    const std::wstring msix = roundly::log::resolve_data_dir_from_inputs(
        L"C:\\Users\\Alice\\AppData\\Local", L"C:\\Temp", L"Roundly.App_1234567890abc", true);
    CHECK(msix == L"C:\\Users\\Alice\\AppData\\Local\\Packages\\Roundly.App_1234567890abc\\LocalCache\\Local\\Roundly");

    // Packaged MSIX fallback if package root directory does not exist
    const std::wstring msixNoRoot = roundly::log::resolve_data_dir_from_inputs(
        L"C:\\Users\\Alice\\AppData\\Local", L"C:\\Temp", L"Roundly.App_1234567890abc", false);
    CHECK(msixNoRoot == L"C:\\Users\\Alice\\AppData\\Local\\Roundly");

    // Fallback to absolute tempDir when LOCALAPPDATA is unavailable
    const std::wstring tempFallback = roundly::log::resolve_data_dir_from_inputs(
        L"", L"C:\\Users\\Alice\\AppData\\Local\\Temp\\", L"", false);
    CHECK(tempFallback == L"C:\\Users\\Alice\\AppData\\Local\\Temp\\Roundly");
    CHECK(is_absolute_windows_path(tempFallback));

    // Fallback when both LOCALAPPDATA and tempDir inputs are empty -> still absolute, never "."
    const std::wstring sysFallback = roundly::log::resolve_data_dir_from_inputs(L"", L"", L"", false);
    CHECK(is_absolute_windows_path(sysFallback));
    CHECK(sysFallback.find(L"\\Roundly") != std::wstring::npos);
}

} // namespace

int main() {
    test_p0_h1_config_quarantine_and_recovery();
    test_p0_h1_partial_states_inheritance();
    test_p0_h2_xml_event_parsing();
    test_p0_h2_delayed_wer_and_marker_semantics();
    test_p0_h3_crash_safe_logger_and_dumps();
    test_p1_13_unified_data_dir_resolver();

    std::printf("GA-1B Durability Tests: %d passed, %d failed\n", g_passed, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
