#pragma once

#include "roundly_ipc.h"

#include <cstdint>
#include <unordered_map>

namespace roundly::tap {

struct AppearanceWatermark {
    uint64_t daemonEpoch = 0;
    uint64_t serial = 0;
};

// T13/T14: per-monitor appearance payload cache coupled with the daemon epoch/serial watermark.
// - A newer daemon epoch replaces payloads and watermarks atomically (no stale mix across monitors).
// - Reset within the same epoch clears payloads but keeps watermarks, so replayed stale serials stay rejected
//   until a new daemon epoch or a full TAP session teardown.
class TapAppearanceEpochCache {
public:
    enum class OfferResult : uint32_t {
        Rejected = 0,
        Accepted = 1,
        AcceptedNewEpoch = 2
    };

    OfferResult offer(const RoundlyMonitorAppearancePayload& incoming) noexcept {
        if (incoming.daemonEpoch == 0ull || incoming.serial == 0ull) {
            return OfferResult::Rejected;
        }
        const uint32_t monitorKey = incoming.analysis.monitorKey;
        if (incoming.daemonEpoch > maxDaemonEpoch_) {
            maxDaemonEpoch_ = incoming.daemonEpoch;
            watermarks_.clear();
            payloads_.clear();
            watermarks_[monitorKey] = AppearanceWatermark{ incoming.daemonEpoch, incoming.serial };
            payloads_[monitorKey] = incoming;
            return OfferResult::AcceptedNewEpoch;
        }
        if (incoming.daemonEpoch == maxDaemonEpoch_) {
            auto wit = watermarks_.find(monitorKey);
            if (wit == watermarks_.end() || incoming.serial > wit->second.serial) {
                watermarks_[monitorKey] = AppearanceWatermark{ incoming.daemonEpoch, incoming.serial };
                payloads_[monitorKey] = incoming;
                return OfferResult::Accepted;
            }
        }
        return OfferResult::Rejected;
    }

    void clear_payloads_keep_watermarks() noexcept {
        payloads_.clear();
    }

    void clear_all() noexcept {
        payloads_.clear();
        watermarks_.clear();
        maxDaemonEpoch_ = 0;
    }

    const RoundlyMonitorAppearancePayload* find(uint32_t monitorKey) const noexcept {
        auto it = payloads_.find(monitorKey);
        return (it != payloads_.end()) ? &it->second : nullptr;
    }

    size_t payload_count() const noexcept { return payloads_.size(); }
    size_t watermark_count() const noexcept { return watermarks_.size(); }
    uint64_t max_daemon_epoch() const noexcept { return maxDaemonEpoch_; }

private:
    uint64_t maxDaemonEpoch_ = 0;
    std::unordered_map<uint32_t, AppearanceWatermark> watermarks_;
    std::unordered_map<uint32_t, RoundlyMonitorAppearancePayload> payloads_;
};

} // namespace roundly::tap
