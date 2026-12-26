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

} // namespace roundly::tap
