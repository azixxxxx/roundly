#pragma once

#include <Windows.h>

#include "rgn_calculator.h"

#include <unordered_map>

namespace roundly::tap {

// Manages per-HWND HRGN preservation and EqualRgn deduplication so identical SetWindowRgn calls
// do not spam WM_WINDOWPOSCHANGED messages.
class HwndRgnDeduplicator {
public:
    HwndRgnDeduplicator() = default;
    ~HwndRgnDeduplicator() { reset_all(); }

    HwndRgnDeduplicator(const HwndRgnDeduplicator&) = delete;
    HwndRgnDeduplicator& operator=(const HwndRgnDeduplicator&) = delete;

    // Applies `rgn` to `hwnd` only when different from last applied region; captures original HRGN on first touch.
    bool apply_rgn(HWND hwnd, RgnResult& rgn, bool* outDidChange = nullptr) noexcept;

    // Returns true if this deduplicator currently tracks an applied region for `hwnd`.
    bool has_applied(HWND hwnd) const noexcept;

    // Restores the original HRGN (or nullptr) for a single HWND and releases cached handles.
    void restore_hwnd(HWND hwnd) noexcept;

    // Restores original HRGNs for all touched HWNDs.
    void restore_all() noexcept;

    void reset_all() noexcept { restore_all(); }

private:
    struct Entry {
        bool hasSavedOriginal = false;
        bool origWasCustom = false;
        HRGN origHrgn = nullptr;

        bool lastWasCustom = false;
        HRGN lastAppliedHrgn = nullptr;
    };

    std::unordered_map<HWND, Entry> m_entries;
};

// Holds the HRGN union envelope (from U to) during floating layout shrink/remove
// transitions so SetWindowRgn never guillotine-cuts a closing glass pill/circle before
// the GPU/T1 spring settles, then tightens fail-closed via a bounded one-shot timer.
class HrgnTransitionEnvelope {
public:
    static constexpr uint32_t kDefaultPaddingMs = 35u;
    static constexpr uint32_t kMaxHoldDurationMs = 220u;

    struct Decision {
        bool holdingEnvelope = false;
        bool needsTightenTimer = false;
        uint32_t tightenDelayMs = 0u;
    };

    HrgnTransitionEnvelope() = default;
    ~HrgnTransitionEnvelope() { clear_all(); }

    HrgnTransitionEnvelope(const HrgnTransitionEnvelope&) = delete;
    HrgnTransitionEnvelope& operator=(const HrgnTransitionEnvelope&) = delete;

    Decision resolve(
        HWND hwnd,
        RgnResult& rgn,
        LayoutMode mode,
        uint32_t winW,
        uint32_t winH,
        bool autoHideActive,
        bool animationsEnabled,
        uint32_t motionDurationMs,
        uint64_t nowMs) noexcept;

    bool is_holding(HWND hwnd) const noexcept;
    bool is_tighten_due(HWND hwnd, uint64_t nowMs) const noexcept;
    uint32_t remaining_ms(HWND hwnd, uint64_t nowMs) const noexcept;

    void clear(HWND hwnd) noexcept;
    void clear_all() noexcept;

private:
    struct Entry {
        LayoutMode mode = LayoutMode::Docked;
        uint32_t winW = 0u;
        uint32_t winH = 0u;
        HRGN lastSettledHrgn = nullptr;
        HRGN activeEnvelopeHrgn = nullptr;
        uint64_t expireMs = 0ull;
        bool holding = false;
    };

    static HRGN clone_hrgn(HRGN src) noexcept;
    static bool hrgn_has_difference(HRGN a, HRGN b) noexcept;
    static void extract_rects(HRGN h, std::vector<RECT>& out) noexcept;
    static void destroy_entry(Entry& e) noexcept;

    std::unordered_map<HWND, Entry> m_entries;
};

} // namespace roundly::tap
