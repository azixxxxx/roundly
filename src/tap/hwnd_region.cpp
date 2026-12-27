#include "hwnd_region.h"

#include <algorithm>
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

HRGN HrgnTransitionEnvelope::clone_hrgn(HRGN src) noexcept {
    if (!src) return nullptr;
    HRGN copy = CreateRectRgn(0, 0, 0, 0);
    if (!copy) return nullptr;
    if (CombineRgn(copy, src, nullptr, RGN_COPY) == ERROR) {
        DeleteObject(copy);
        return nullptr;
    }
    return copy;
}

bool HrgnTransitionEnvelope::hrgn_has_difference(HRGN a, HRGN b) noexcept {
    if (!a) return false;
    if (!b) return true;
    HRGN diff = CreateRectRgn(0, 0, 0, 0);
    if (!diff) return false;
    const int kind = CombineRgn(diff, a, b, RGN_DIFF);
    DeleteObject(diff);
    return kind != NULLREGION && kind != ERROR;
}

void HrgnTransitionEnvelope::extract_rects(HRGN h, std::vector<RECT>& out) noexcept {
    out.clear();
    if (!h) return;
    const DWORD bytes = GetRegionData(h, 0, nullptr);
    if (bytes < sizeof(RGNDATAHEADER)) return;
    try {
        std::vector<uint8_t> buf(bytes);
        auto* data = reinterpret_cast<RGNDATA*>(buf.data());
        if (GetRegionData(h, bytes, data) != bytes) return;
        const DWORD count = data->rdh.nCount;
        const auto* rects = reinterpret_cast<const RECT*>(data->Buffer);
        out.reserve(count);
        for (DWORD i = 0; i < count; ++i) {
            out.push_back(rects[i]);
        }
    } catch (...) {
        out.clear();
    }
}

void HrgnTransitionEnvelope::destroy_entry(Entry& e) noexcept {
    if (e.lastSettledHrgn) {
        DeleteObject(e.lastSettledHrgn);
        e.lastSettledHrgn = nullptr;
    }
    if (e.activeEnvelopeHrgn) {
        DeleteObject(e.activeEnvelopeHrgn);
        e.activeEnvelopeHrgn = nullptr;
    }
    e.expireMs = 0ull;
    e.holding = false;
}

HrgnTransitionEnvelope::Decision HrgnTransitionEnvelope::resolve(
    HWND hwnd,
    RgnResult& rgn,
    LayoutMode mode,
    uint32_t winW,
    uint32_t winH,
    bool autoHideActive,
    bool animationsEnabled,
    uint32_t motionDurationMs,
    uint64_t nowMs) noexcept {
    Decision dec{};
    if (!hwnd) return dec;

    if (mode == LayoutMode::Docked || autoHideActive || !rgn.useCustomRgn || !rgn.hrgn) {
        clear(hwnd);
        return dec;
    }

    auto& entry = m_entries[hwnd];
    const bool geometryContextChanged =
        (entry.lastSettledHrgn != nullptr || entry.activeEnvelopeHrgn != nullptr) &&
        (entry.mode != mode || entry.winW != winW || entry.winH != winH);
    if (geometryContextChanged) {
        destroy_entry(entry);
    }

    entry.mode = mode;
    entry.winW = winW;
    entry.winH = winH;

    if (!animationsEnabled || motionDurationMs == 0u) {
        if (entry.activeEnvelopeHrgn) {
            DeleteObject(entry.activeEnvelopeHrgn);
            entry.activeEnvelopeHrgn = nullptr;
        }
        entry.holding = false;
        entry.expireMs = 0ull;
        if (entry.lastSettledHrgn) {
            DeleteObject(entry.lastSettledHrgn);
        }
        entry.lastSettledHrgn = clone_hrgn(rgn.hrgn);
        return dec;
    }

    const bool sameSettled = entry.lastSettledHrgn != nullptr &&
        EqualRgn(entry.lastSettledHrgn, rgn.hrgn) != FALSE;

    if (sameSettled) {
        if (!entry.holding || !entry.activeEnvelopeHrgn) {
            entry.holding = false;
            entry.expireMs = 0ull;
            return dec;
        }
        if (nowMs >= entry.expireMs) {
            // Fail-closed tighten: release envelope and apply the settled `to` region.
            DeleteObject(entry.activeEnvelopeHrgn);
            entry.activeEnvelopeHrgn = nullptr;
            entry.holding = false;
            entry.expireMs = 0ull;
            return dec;
        }
        HRGN heldCopy = clone_hrgn(entry.activeEnvelopeHrgn);
        if (heldCopy) {
            DeleteObject(rgn.hrgn);
            rgn.hrgn = heldCopy;
            extract_rects(heldCopy, rgn.rgnRects);
            dec.holdingEnvelope = true;
            dec.needsTightenTimer = true;
            const uint64_t rem = entry.expireMs - nowMs;
            dec.tightenDelayMs = static_cast<uint32_t>(std::min<uint64_t>(
                std::max<uint64_t>(1ull, rem), static_cast<uint64_t>(kMaxHoldDurationMs)));
        }
        return dec;
    }

    HRGN prevHrgn = (entry.holding && entry.activeEnvelopeHrgn)
        ? entry.activeEnvelopeHrgn
        : entry.lastSettledHrgn;

    if (prevHrgn != nullptr && hrgn_has_difference(prevHrgn, rgn.hrgn)) {
        HRGN unionRgn = CreateRectRgn(0, 0, 0, 0);
        if (unionRgn && CombineRgn(unionRgn, prevHrgn, rgn.hrgn, RGN_OR) != ERROR) {
            HRGN newSettledCopy = clone_hrgn(rgn.hrgn);
            HRGN newEnvelopeCopy = clone_hrgn(unionRgn);
            if (newSettledCopy && newEnvelopeCopy) {
                if (entry.lastSettledHrgn) DeleteObject(entry.lastSettledHrgn);
                if (entry.activeEnvelopeHrgn) DeleteObject(entry.activeEnvelopeHrgn);
                entry.lastSettledHrgn = newSettledCopy;
                entry.activeEnvelopeHrgn = newEnvelopeCopy;

                const uint32_t rawHold = (motionDurationMs > kMaxHoldDurationMs)
                    ? kMaxHoldDurationMs
                    : (std::min)(kMaxHoldDurationMs, motionDurationMs + kDefaultPaddingMs);
                const uint32_t holdMs = std::clamp(rawHold, 1u, kMaxHoldDurationMs);
                entry.expireMs = nowMs + static_cast<uint64_t>(holdMs);
                entry.holding = true;

                DeleteObject(rgn.hrgn);
                rgn.hrgn = unionRgn;
                extract_rects(unionRgn, rgn.rgnRects);

                dec.holdingEnvelope = true;
                dec.needsTightenTimer = true;
                dec.tightenDelayMs = holdMs;
                return dec;
            }
            if (newSettledCopy) DeleteObject(newSettledCopy);
            if (newEnvelopeCopy) DeleteObject(newEnvelopeCopy);
        }
        if (unionRgn) DeleteObject(unionRgn);
    }

    // Expanding / non-shrinking transition or first settled frame: no envelope needed.
    if (entry.activeEnvelopeHrgn) {
        DeleteObject(entry.activeEnvelopeHrgn);
        entry.activeEnvelopeHrgn = nullptr;
    }
    entry.holding = false;
    entry.expireMs = 0ull;
    if (entry.lastSettledHrgn) {
        DeleteObject(entry.lastSettledHrgn);
    }
    entry.lastSettledHrgn = clone_hrgn(rgn.hrgn);
    return dec;
}

bool HrgnTransitionEnvelope::is_holding(HWND hwnd) const noexcept {
    auto it = m_entries.find(hwnd);
    return it != m_entries.end() && it->second.holding && it->second.activeEnvelopeHrgn != nullptr;
}

bool HrgnTransitionEnvelope::is_tighten_due(HWND hwnd, uint64_t nowMs) const noexcept {
    auto it = m_entries.find(hwnd);
    if (it == m_entries.end() || !it->second.holding) return false;
    return nowMs >= it->second.expireMs;
}

uint32_t HrgnTransitionEnvelope::remaining_ms(HWND hwnd, uint64_t nowMs) const noexcept {
    auto it = m_entries.find(hwnd);
    if (it == m_entries.end() || !it->second.holding) return 0u;
    if (nowMs >= it->second.expireMs) return 0u;
    const uint64_t rem = it->second.expireMs - nowMs;
    return static_cast<uint32_t>(std::min<uint64_t>(
        std::max<uint64_t>(1ull, rem), static_cast<uint64_t>(kMaxHoldDurationMs)));
}

void HrgnTransitionEnvelope::clear(HWND hwnd) noexcept {
    auto it = m_entries.find(hwnd);
    if (it == m_entries.end()) return;
    destroy_entry(it->second);
    m_entries.erase(it);
}

void HrgnTransitionEnvelope::clear_all() noexcept {
    for (auto& [hwnd, entry] : m_entries) {
        (void)hwnd;
        destroy_entry(entry);
    }
    m_entries.clear();
}

} // namespace roundly::tap
