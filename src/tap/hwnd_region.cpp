#include "hwnd_region.h"

#include <vector>

namespace roundly::tap {

bool HwndRgnDeduplicator::has_applied(HWND hwnd) const noexcept {
    if (!hwnd || !IsWindow(hwnd)) return false;
    auto it = m_entries.find(hwnd);
    if (it == m_entries.end() || !it->second.hasSavedOriginal) return false;
    return GetPropW(hwnd, L"Roundly.HwndRgnOwner") == reinterpret_cast<HANDLE>(const_cast<HwndRgnDeduplicator*>(this));
}

bool HwndRgnDeduplicator::apply_rgn(HWND hwnd, RgnResult& rgn, bool* outDidChange) noexcept {
    if (outDidChange) *outDidChange = false;
    if (!hwnd || !IsWindow(hwnd)) return false;
    const HANDLE ownerToken = reinterpret_cast<HANDLE>(this);
    const wchar_t* ownerProp = L"Roundly.HwndRgnOwner";

    auto found = m_entries.find(hwnd);
    if (found != m_entries.end() && GetPropW(hwnd, ownerProp) != ownerToken) {
        // The HWND was destroyed and its numeric handle reused. The old entry
        // belongs to another window lifetime and must never be restored here.
        m_entries.erase(found);
    }

    auto& entry = m_entries[hwnd];
    if (!entry.hasSavedOriginal) {
        HRGN orig = CreateRectRgn(0, 0, 0, 0);
        if (!orig) return false;
        const int rgnType = GetWindowRgn(hwnd, orig);
        if (rgnType == 0) {
            DeleteObject(orig);
            entry.origWasCustom = false;
            entry.origHrgn = nullptr;
        } else {
            entry.origWasCustom = true;
            entry.origHrgn = orig;
        }
        if (!SetPropW(hwnd, ownerProp, ownerToken)) {
            if (entry.origHrgn) DeleteObject(entry.origHrgn);
            m_entries.erase(hwnd);
            return false;
        }
        entry.hasSavedOriginal = true;
        entry.lastWasCustom = entry.origWasCustom;
        if (entry.origWasCustom && entry.origHrgn) {
            HRGN copy = CreateRectRgn(0, 0, 0, 0);
            if (copy && CombineRgn(copy, entry.origHrgn, nullptr, RGN_COPY) != ERROR) {
                entry.lastAppliedHrgn = copy;
            } else if (copy) {
                DeleteObject(copy);
            }
        }
    }

    const bool wantCustom = rgn.useCustomRgn && (rgn.hrgn != nullptr);
    if (!wantCustom) {
        if (!entry.lastWasCustom && !entry.lastAppliedHrgn) {
            return true; // Deduplicated: already full/unclipped window region
        }
        if (entry.lastAppliedHrgn) {
            DeleteObject(entry.lastAppliedHrgn);
            entry.lastAppliedHrgn = nullptr;
        }
        if (entry.origWasCustom && entry.origHrgn) {
            HRGN restored = CreateRectRgn(0, 0, 0, 0);
            HRGN copy = CreateRectRgn(0, 0, 0, 0);
            if (!restored || !copy || CombineRgn(restored, entry.origHrgn, nullptr, RGN_COPY) == ERROR ||
                CombineRgn(copy, entry.origHrgn, nullptr, RGN_COPY) == ERROR) {
                if (restored) DeleteObject(restored);
                if (copy) DeleteObject(copy);
                return false;
            }
            if (!SetWindowRgn(hwnd, restored, TRUE)) {
                DeleteObject(restored);
                DeleteObject(copy);
                return false;
            }
            entry.lastAppliedHrgn = copy;
            entry.lastWasCustom = true;
            if (outDidChange) *outDidChange = true;
            return true;
        }
        entry.lastWasCustom = false;
        const bool ok = SetWindowRgn(hwnd, nullptr, TRUE) != 0;
        if (ok && outDidChange) *outDidChange = true;
        return ok;
    }

    HRGN candidate = rgn.hrgn;
    if (entry.lastWasCustom && entry.lastAppliedHrgn && EqualRgn(candidate, entry.lastAppliedHrgn) != FALSE) {
        rgn.reset();
        return true; // Deduplicated: identical HRGN
    }

    HRGN copy = CreateRectRgn(0, 0, 0, 0);
    if (copy) {
        if (CombineRgn(copy, candidate, nullptr, RGN_COPY) == ERROR) {
            DeleteObject(copy);
            copy = nullptr;
        }
    }

    HRGN owned = rgn.release_hrgn();
    if (!SetWindowRgn(hwnd, owned, TRUE)) {
        DeleteObject(owned);
        if (copy) DeleteObject(copy);
        return false;
    }

    if (entry.lastAppliedHrgn) {
        DeleteObject(entry.lastAppliedHrgn);
    }
    entry.lastAppliedHrgn = copy;
    entry.lastWasCustom = true;
    if (outDidChange) *outDidChange = true;
    return true;
}

void HwndRgnDeduplicator::restore_hwnd(HWND hwnd) noexcept {
    auto it = m_entries.find(hwnd);
    if (it == m_entries.end()) return;
    Entry& entry = it->second;
    const wchar_t* ownerProp = L"Roundly.HwndRgnOwner";
    const bool ownsWindow = GetPropW(hwnd, ownerProp) == reinterpret_cast<HANDLE>(this);

    if (ownsWindow && hwnd && IsWindow(hwnd)) {
        if (entry.origWasCustom && entry.origHrgn) {
            HRGN copy = CreateRectRgn(0, 0, 0, 0);
            if (copy && CombineRgn(copy, entry.origHrgn, nullptr, RGN_COPY) != ERROR) {
                if (!SetWindowRgn(hwnd, copy, TRUE)) {
                    DeleteObject(copy);
                }
            } else {
                if (copy) DeleteObject(copy);
                SetWindowRgn(hwnd, nullptr, TRUE);
            }
        } else if (entry.lastWasCustom || entry.lastAppliedHrgn) {
            SetWindowRgn(hwnd, nullptr, TRUE);
        }
    }
    if (ownsWindow) RemovePropW(hwnd, ownerProp);

    if (entry.origHrgn) {
        DeleteObject(entry.origHrgn);
        entry.origHrgn = nullptr;
    }
    if (entry.lastAppliedHrgn) {
        DeleteObject(entry.lastAppliedHrgn);
        entry.lastAppliedHrgn = nullptr;
    }
    m_entries.erase(it);
}

void HwndRgnDeduplicator::restore_all() noexcept {
    std::vector<HWND> hwnds;
    hwnds.reserve(m_entries.size());
    for (const auto& [h, _] : m_entries) {
        hwnds.push_back(h);
    }
    for (HWND h : hwnds) {
        restore_hwnd(h);
    }
}

} // namespace roundly::tap
