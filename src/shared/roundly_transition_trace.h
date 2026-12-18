#pragma once

// Roundly v1.2 stream A (anim-sync): cross-process transition trace contract.
//
// Trace(stage, monitorKey, generation, transitionId, qpc) carries ONLY opaque
// numeric identifiers and a stage enum. It must never contain HWND values,
// window/app titles, automation names, XAML pointers or any other user text.
//
// Stages owned by stream A are marked with kTraceFlagLocal until stream D
// routes the trace through IPC (messages 21..24, gated by MotionCaps). Local
// events live in a fixed-size lock-protected ring so logging stays bounded and
// allocation-free on the steady path.

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>

namespace roundly {

enum class TransitionStage : uint8_t {
    LocalXamlMutation = 0, // TAP: XAML tree Add/Remove/state mutation (local)
    LocalLayoutRequest = 1, // TAP: layout refresh scheduled (local)
    SolverTarget = 2,       // TAP: CompactDockSolver target applied (local)
    GeometryCommitted = 3,  // TAP: post-solver geometry committed (local)
    HrgnApplied = 4,        // TAP: window HRGN applied/deduplicated (local)
    LayoutQueued = 5,       // TAP: RoundlyLayoutFrame queued (local)
    LayoutSent = 6,         // TAP: LayoutUpdate acknowledged by daemon (local)
    LayoutReceived = 7,     // daemon/render: layout accepted (D/B wire-up)
    RenderPrepare = 8,      // render: surface/transition prepared (B/D)
    RenderPresent = 9,      // render: first/next frame presented (B/D)
    SurfaceReady = 10,      // render: surface Ready for transition (B/D)
    PointerPhase = 11,      // input: pointer phase sample (D)
    RemoveFade = 12,        // TAP: numeric removal outline window (local)
    Count = 13
};

inline constexpr uint8_t kTraceFlagLocal = 1u << 0;
inline constexpr size_t kTransitionTraceCapacity = 256u;

struct TransitionTraceEvent {
    uint64_t qpc = 0;          // QueryPerformanceCounter ticks
    uint64_t transitionId = 0; // opaque, unique per monitor transition
    uint32_t monitorKey = 0;   // compute_monitor_rect_key hash (not a handle)
    uint32_t generation = 0;   // TAP tree generation
    uint8_t stage = 0;         // TransitionStage
    uint8_t flags = 0;         // kTraceFlag*
    uint16_t reserved = 0;     // always 0 on the wire/log
    float value = 0.0f;        // stage-specific scalar (offset px, count, ms)
};
static_assert(sizeof(TransitionTraceEvent) == 32, "TransitionTraceEvent must stay 32 bytes");

inline const char* transition_stage_name(TransitionStage stage) noexcept {
    switch (stage) {
        case TransitionStage::LocalXamlMutation: return "xaml_mut";
        case TransitionStage::LocalLayoutRequest: return "layout_req";
        case TransitionStage::SolverTarget: return "solver";
        case TransitionStage::GeometryCommitted: return "geom";
        case TransitionStage::HrgnApplied: return "hrgn";
        case TransitionStage::LayoutQueued: return "layout_q";
        case TransitionStage::LayoutSent: return "layout_sent";
        case TransitionStage::LayoutReceived: return "layout_recv";
        case TransitionStage::RenderPrepare: return "render_prep";
        case TransitionStage::RenderPresent: return "present";
        case TransitionStage::SurfaceReady: return "surface_ready";
        case TransitionStage::PointerPhase: return "pointer";
        case TransitionStage::RemoveFade: return "remove_fade";
        default: return "unknown";
    }
}

inline bool transition_stage_is_local(TransitionStage stage) noexcept {
    switch (stage) {
        case TransitionStage::LocalXamlMutation:
        case TransitionStage::LocalLayoutRequest:
        case TransitionStage::SolverTarget:
        case TransitionStage::GeometryCommitted:
        case TransitionStage::HrgnApplied:
        case TransitionStage::LayoutQueued:
        case TransitionStage::LayoutSent:
        case TransitionStage::RemoveFade:
            return true;
        default:
            return false;
    }
}

// Compact deterministic text line: only stage token + decimal/hex-free numbers.
inline std::string format_transition_event(const TransitionTraceEvent& ev) {
    char buf[192]{};
    const TransitionStage st = static_cast<TransitionStage>(ev.stage);
    std::snprintf(
        buf, sizeof(buf),
        "[TRACE] stage=%s mon=%u gen=%u tid=%llu qpc=%llu v=%.3f f=%u",
        transition_stage_name(st),
        static_cast<unsigned>(ev.monitorKey),
        static_cast<unsigned>(ev.generation),
        static_cast<unsigned long long>(ev.transitionId),
        static_cast<unsigned long long>(ev.qpc),
        static_cast<double>(ev.value),
        static_cast<unsigned>(ev.flags));
    return std::string(buf);
}

class TransitionTraceRing {
public:
    static constexpr size_t kCapacity = kTransitionTraceCapacity;

    void record(
        TransitionStage stage,
        uint32_t monitorKey,
        uint32_t generation,
        uint64_t transitionId,
        uint64_t qpc,
        float value = 0.0f,
        uint8_t flags = kTraceFlagLocal) noexcept {
        TransitionTraceEvent ev{};
        ev.qpc = qpc;
        ev.transitionId = transitionId;
        ev.monitorKey = monitorKey;
        ev.generation = generation;
        ev.stage = static_cast<uint8_t>(stage);
        ev.flags = flags;
        ev.reserved = 0;
        ev.value = value;
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_count == kCapacity) {
            // Overwrite oldest event, keep chronological order.
            m_events[m_head] = ev;
            m_head = (m_head + 1u) % kCapacity;
            ++m_dropped;
            return;
        }
        m_events[(m_head + m_count) % kCapacity] = ev;
        ++m_count;
    }

    // Copies events oldest -> newest, returns copied count.
    size_t snapshot(TransitionTraceEvent* out, size_t maxEvents) const noexcept {
        if (!out || maxEvents == 0) return 0;
        std::lock_guard<std::mutex> lock(m_mutex);
        const size_t n = (m_count < maxEvents) ? m_count : maxEvents;
        // If more events than maxEvents, return the newest slice.
        const size_t skip = m_count - n;
        for (size_t i = 0; i < n; ++i) {
            out[i] = m_events[(m_head + skip + i) % kCapacity];
        }
        return n;
    }

    std::string format_all() const {
        std::array<TransitionTraceEvent, kCapacity> copy{};
        const size_t n = snapshot(copy.data(), copy.size());
        std::string out;
        out.reserve(n * 96u);
        for (size_t i = 0; i < n; ++i) {
            out += format_transition_event(copy[i]);
            out.push_back('\n');
        }
        return out;
    }

    std::string format_tail(size_t maxLines) const {
        std::array<TransitionTraceEvent, kCapacity> copy{};
        const size_t n = snapshot(copy.data(), copy.size());
        const size_t start = (n > maxLines) ? (n - maxLines) : 0u;
        std::string out;
        out.reserve((n - start) * 96u);
        for (size_t i = start; i < n; ++i) {
            out += format_transition_event(copy[i]);
            out.push_back('\n');
        }
        return out;
    }

    void clear() noexcept {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_head = 0;
        m_count = 0;
        m_dropped = 0;
    }

    uint64_t dropped() const noexcept {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_dropped;
    }

    size_t size() const noexcept {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_count;
    }

private:
    mutable std::mutex m_mutex;
    std::array<TransitionTraceEvent, kCapacity> m_events{};
    size_t m_head = 0;
    size_t m_count = 0;
    uint64_t m_dropped = 0;
};

inline TransitionTraceRing& transition_trace() noexcept {
    static TransitionTraceRing ring;
    return ring;
}

inline std::atomic<uint64_t>& transition_id_counter() noexcept {
    static std::atomic<uint64_t> counter{ 1ull };
    return counter;
}

inline uint64_t next_transition_id() noexcept {
    return transition_id_counter().fetch_add(1ull, std::memory_order_relaxed);
}

} // namespace roundly
