#pragma once

#include "dock_polish_types.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace roundly::tap {

// Numeric visual properties E may propose to D/A. E never writes XAML or
// Composition directly; the owner applies values through its own layer and
// restores originals through A's PropertyRollbackJournal.
enum class DockPolishProperty : uint32_t {
    Scale = 0,
    OffsetDip = 1,
    BounceDip = 2
};

class IDockPolishPropertyPort {
public:
    virtual ~IDockPolishPropertyPort() = default;

    // Reads the current value of the property from the live element/visual.
    virtual bool read_value(
        uint64_t elementHandle,
        DockPolishProperty property,
        float& outValue) noexcept = 0;

    // Applies a value owned by Roundly. The implementation is expected to
    // capture the original through A's journal on first touch.
    virtual bool write_value(
        uint64_t elementHandle,
        DockPolishProperty property,
        float value) noexcept = 0;

    // Restores the captured original through A's PropertyRollbackJournal.
    virtual bool restore_via_roundly_journal(
        uint64_t elementHandle,
        DockPolishProperty property) noexcept = 0;
};

enum class DockPolishRollbackResult : uint32_t {
    Restored = 0,
    ForeignSkipped = 1,
    ReadFailed = 2,
    RestoreFailed = 3,
    NotOwned = 4
};

struct DockPolishOwnershipStats {
    uint32_t applied = 0;
    uint32_t refusedForeign = 0;
    uint32_t writeFailed = 0;
    uint32_t restored = 0;
    uint32_t foreignSkipped = 0;
    uint32_t readFailed = 0;
    uint32_t restoreFailed = 0;
    uint32_t forgotten = 0;
};

// Tracks the last value Roundly wrote per (elementHandle, property). A write
// is refused if another writer changed the property since Roundly last set it.
// Rollback restores through A's journal only while the current value still
// equals the value Roundly owns; a substituted value is never overwritten.
class DockPolishOwnershipJournal {
public:
    static constexpr float kDefaultEpsilon = 1e-4f;

    bool apply(
        IDockPolishPropertyPort& port,
        uint64_t elementHandle,
        DockPolishProperty property,
        float value,
        float epsilon = kDefaultEpsilon) noexcept {
        if (!std::isfinite(value) || !std::isfinite(epsilon) || epsilon < 0.0f) {
            ++stats_.writeFailed;
            return false;
        }
        if (is_lost(elementHandle, property)) {
            ++stats_.refusedForeign;
            return false;
        }
        if (Entry* existing = find(elementHandle, property)) {
            float current = 0.0f;
            if (!port.read_value(elementHandle, property, current)) {
                erase_key(elementHandle, property);
                mark_lost(elementHandle, property);
                ++stats_.readFailed;
                return false;
            }
            if (!approximately_equal(current, existing->ownedValue, epsilon)) {
                erase_key(elementHandle, property);
                mark_lost(elementHandle, property);
                ++stats_.refusedForeign;
                return false;
            }
            if (!port.write_value(elementHandle, property, value)) {
                ++stats_.writeFailed;
                return false;
            }
            existing->ownedValue = value;
            ++stats_.applied;
            return true;
        }
        if (!port.write_value(elementHandle, property, value)) {
            ++stats_.writeFailed;
            return false;
        }
        entries_.push_back(Entry{ elementHandle, property, value });
        ++stats_.applied;
        return true;
    }

    DockPolishRollbackResult rollback_one(
        IDockPolishPropertyPort& port,
        uint64_t elementHandle,
        DockPolishProperty property,
        float epsilon = kDefaultEpsilon) noexcept {
        if (!std::isfinite(epsilon) || epsilon < 0.0f) {
            epsilon = kDefaultEpsilon;
        }
        Entry* existing = find(elementHandle, property);
        if (!existing) {
            return DockPolishRollbackResult::NotOwned;
        }
        const float owned = existing->ownedValue;
        float current = 0.0f;
        if (!port.read_value(elementHandle, property, current)) {
            erase_key(elementHandle, property);
            mark_lost(elementHandle, property);
            ++stats_.readFailed;
            return DockPolishRollbackResult::ReadFailed;
        }
        if (!approximately_equal(current, owned, epsilon)) {
            erase_key(elementHandle, property);
            mark_lost(elementHandle, property);
            ++stats_.foreignSkipped;
            return DockPolishRollbackResult::ForeignSkipped;
        }
        if (!port.restore_via_roundly_journal(elementHandle, property)) {
            ++stats_.restoreFailed;
            return DockPolishRollbackResult::RestoreFailed;
        }
        erase_key(elementHandle, property);
        ++stats_.restored;
        return DockPolishRollbackResult::Restored;
    }

    // LIFO rollback of every tracked property. Entries whose restore fails stay
    // tracked for a later retry; foreign entries are dropped without writing.
    DockPolishOwnershipStats rollback_all(
        IDockPolishPropertyPort& port,
        float epsilon = kDefaultEpsilon) noexcept {
        if (!std::isfinite(epsilon) || epsilon < 0.0f) {
            epsilon = kDefaultEpsilon;
        }
        DockPolishOwnershipStats batch{};
        for (size_t i = entries_.size(); i > 0; --i) {
            const Entry entry = entries_[i - 1];
            float current = 0.0f;
            if (!port.read_value(entry.elementHandle, entry.property, current)) {
                erase_at(i - 1);
                mark_lost(entry.elementHandle, entry.property);
                ++batch.readFailed;
                ++stats_.readFailed;
                continue;
            }
            if (!approximately_equal(current, entry.ownedValue, epsilon)) {
                erase_at(i - 1);
                mark_lost(entry.elementHandle, entry.property);
                ++batch.foreignSkipped;
                ++stats_.foreignSkipped;
                continue;
            }
            if (!port.restore_via_roundly_journal(entry.elementHandle, entry.property)) {
                ++batch.restoreFailed;
                ++stats_.restoreFailed;
                continue;
            }
            erase_at(i - 1);
            ++batch.restored;
            ++stats_.restored;
        }
        return batch;
    }

    // Drops tracked entries for a dead/removed element without touching the port.
    void forget_element(uint64_t elementHandle) noexcept {
        for (size_t i = entries_.size(); i > 0; --i) {
            if (entries_[i - 1].elementHandle == elementHandle) {
                erase_at(i - 1);
                ++stats_.forgotten;
            }
        }
        for (size_t i = lost_.size(); i > 0; --i) {
            if (lost_[i - 1].first == elementHandle) {
                lost_.erase(lost_.begin() + static_cast<std::ptrdiff_t>(i - 1));
            }
        }
    }

    void forget_property(uint64_t elementHandle, DockPolishProperty property) noexcept {
        for (size_t i = entries_.size(); i > 0; --i) {
            if (entries_[i - 1].elementHandle == elementHandle &&
                entries_[i - 1].property == property) {
                erase_at(i - 1);
                ++stats_.forgotten;
            }
        }
        erase_lost(elementHandle, property);
    }

    // Explicitly allows Roundly to take ownership again after a detected loss.
    void clear_lost(uint64_t elementHandle, DockPolishProperty property) noexcept {
        erase_lost(elementHandle, property);
    }

    void clear_all_lost() noexcept { lost_.clear(); }

    void clear() noexcept {
        entries_.clear();
        lost_.clear();
    }
    void reset_stats() noexcept { stats_ = DockPolishOwnershipStats{}; }

    bool owns(uint64_t elementHandle, DockPolishProperty property) const noexcept {
        return find_const(elementHandle, property) != nullptr;
    }

    bool ownership_lost(uint64_t elementHandle, DockPolishProperty property) const noexcept {
        return is_lost(elementHandle, property);
    }

    bool owned_value(
        uint64_t elementHandle,
        DockPolishProperty property,
        float& outValue) const noexcept {
        const Entry* entry = find_const(elementHandle, property);
        if (!entry) {
            return false;
        }
        outValue = entry->ownedValue;
        return true;
    }

    size_t tracked_count() const noexcept { return entries_.size(); }
    const DockPolishOwnershipStats& stats() const noexcept { return stats_; }

private:
    struct Entry {
        uint64_t elementHandle = 0;
        DockPolishProperty property = DockPolishProperty::Scale;
        float ownedValue = 0.0f;
    };

    static bool approximately_equal(float a, float b, float epsilon) noexcept {
        if (!std::isfinite(a) || !std::isfinite(b)) {
            return false;
        }
        return std::fabs(a - b) <= epsilon;
    }

    Entry* find(uint64_t elementHandle, DockPolishProperty property) noexcept {
        for (auto& entry : entries_) {
            if (entry.elementHandle == elementHandle && entry.property == property) {
                return &entry;
            }
        }
        return nullptr;
    }

    const Entry* find_const(uint64_t elementHandle, DockPolishProperty property) const noexcept {
        for (const auto& entry : entries_) {
            if (entry.elementHandle == elementHandle && entry.property == property) {
                return &entry;
            }
        }
        return nullptr;
    }

    void erase_key(uint64_t elementHandle, DockPolishProperty property) noexcept {
        for (size_t i = 0; i < entries_.size(); ++i) {
            if (entries_[i].elementHandle == elementHandle &&
                entries_[i].property == property) {
                erase_at(i);
                return;
            }
        }
    }

    void erase_at(size_t index) noexcept {
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(index));
    }

    bool is_lost(uint64_t elementHandle, DockPolishProperty property) const noexcept {
        for (const auto& key : lost_) {
            if (key.first == elementHandle && key.second == property) {
                return true;
            }
        }
        return false;
    }

    void mark_lost(uint64_t elementHandle, DockPolishProperty property) noexcept {
        if (!is_lost(elementHandle, property)) {
            lost_.emplace_back(elementHandle, property);
        }
    }

    void erase_lost(uint64_t elementHandle, DockPolishProperty property) noexcept {
        for (size_t i = lost_.size(); i > 0; --i) {
            if (lost_[i - 1].first == elementHandle && lost_[i - 1].second == property) {
                lost_.erase(lost_.begin() + static_cast<std::ptrdiff_t>(i - 1));
            }
        }
    }

    std::vector<Entry> entries_;
    std::vector<std::pair<uint64_t, DockPolishProperty>> lost_;
    DockPolishOwnershipStats stats_{};
};

} // namespace roundly::tap
