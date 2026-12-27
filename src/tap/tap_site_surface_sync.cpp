#include "tap_site_internal.h"

namespace roundly::tap::detail {


void RoundlyTapSite::close_external_surface_handle() noexcept {
    std::lock_guard<std::mutex> lock(m_surfaceMutex);
    for (auto& [monKey, handle] : m_pendingSurfacesByMonitor) {
        (void)monKey;
        if (handle) {
            CloseHandle(handle);
        }
    }
    m_pendingSurfacesByMonitor.clear();
    m_pendingSurfaceBindingSerialByMonitor.clear();
    m_boundSurfacesByMonitor.clear();
    m_lastAcceptedSurfaceHandleByMonitor.clear();
    m_surfaceV2Tracker.reset();
    {
        std::lock_guard<std::mutex> motionLock(m_motionMutex);
        m_surfaceBindingByMonitor.clear();
        m_readySurfaceByMonitor.clear();
        m_sourceSwitchByMonitor.clear();
        m_surfaceStateByTransitionId.clear();
        m_activeSurfaceStateByMonitor.clear();
    }
}

void RoundlyTapSite::bind_pending_external_surfaces(
    const wuc::Compositor& compositor,
    uint32_t targetMonitorKey,
    bool isPrimaryTaskbar) noexcept {
    try {
        struct ScopedSurfaceHandle {
            HANDLE h = nullptr;
            ScopedSurfaceHandle() noexcept = default;
            explicit ScopedSurfaceHandle(HANDLE handle) noexcept : h(handle) {}
            ~ScopedSurfaceHandle() noexcept { reset(); }
            ScopedSurfaceHandle(const ScopedSurfaceHandle&) = delete;
            ScopedSurfaceHandle& operator=(const ScopedSurfaceHandle&) = delete;
            ScopedSurfaceHandle(ScopedSurfaceHandle&& other) noexcept : h(other.h) { other.h = nullptr; }
            ScopedSurfaceHandle& operator=(ScopedSurfaceHandle&& other) noexcept {
                if (this != &other) {
                    reset();
                    h = other.h;
                    other.h = nullptr;
                }
                return *this;
            }
            void reset(HANDLE next = nullptr) noexcept {
                if (h && h != INVALID_HANDLE_VALUE) {
                    CloseHandle(h);
                }
                h = next;
            }
        };
        struct PendingBind {
            uint32_t monitorKey = 0u;
            ScopedSurfaceHandle handle;
            uint64_t bindingSerial = 0u;
            bool isV2 = false;
            SurfaceKey v2Key{};
            uint64_t v2TransferSerial = 0ull;
            uint32_t v2WidthPx = 0u;
            uint32_t v2HeightPx = 0u;
        };
        std::vector<PendingBind> toBind;
        {
            std::lock_guard<std::mutex> lock(m_surfaceMutex);
            if (m_pendingSurfacesByMonitor.empty()) return;
            toBind.reserve(m_pendingSurfacesByMonitor.size());
            for (auto it = m_pendingSurfacesByMonitor.begin(); it != m_pendingSurfacesByMonitor.end();) {
                const uint32_t monKey = it->first;
                const bool matchesRoot =
                    (targetMonitorKey == 0u) ||
                    (monKey == targetMonitorKey) ||
                    (isPrimaryTaskbar && monKey == 0u);
                if (!matchesRoot) {
                    ++it;
                    continue;
                }
                PendingBind item{};
                item.monitorKey = monKey;
                item.handle.reset(it->second);
                it->second = nullptr;
                const auto serialIt = m_pendingSurfaceBindingSerialByMonitor.find(monKey);
                item.bindingSerial = serialIt != m_pendingSurfaceBindingSerialByMonitor.end()
                    ? serialIt->second : 0u;
                SurfaceKey v2Key{};
                uint64_t v2Serial = 0ull;
                uint64_t v2Handle = 0ull;
                uint32_t v2W = 0u;
                uint32_t v2H = 0u;
                if (m_surfaceV2Tracker.pending_transfer(
                        monKey, &v2Key, &v2Serial, &v2Handle, &v2W, &v2H) &&
                    v2Handle == reinterpret_cast<uint64_t>(item.handle.h)) {
                    item.isV2 = true;
                    item.v2Key = v2Key;
                    item.v2TransferSerial = v2Serial;
                    item.v2WidthPx = v2W;
                    item.v2HeightPx = v2H;
                }
                toBind.push_back(std::move(item));
                m_pendingSurfaceBindingSerialByMonitor.erase(monKey);
                it = m_pendingSurfacesByMonitor.erase(it);
            }
        }

        auto interop = compositor.try_as<ABI::Windows::UI::Composition::ICompositorInterop>();
        for (auto& item : toBind) {
            HANDLE hToBind = item.handle.h;
            if (!hToBind) continue;
            bool bound = false;
            if (interop) {
                wuc::ICompositionSurface surf{ nullptr };
                HRESULT hr = interop->CreateCompositionSurfaceForHandle(
                    hToBind,
                    reinterpret_cast<ABI::Windows::UI::Composition::ICompositionSurface**>(winrt::put_abi(surf)));
                if (SUCCEEDED(hr) && surf) {
                    if (item.isV2) {
                        bool accepted = false;
                        {
                            std::lock_guard<std::mutex> lock(m_surfaceMutex);
                            accepted = m_surfaceV2Tracker.mark_bound(
                                item.monitorKey, item.v2Key, item.v2TransferSerial,
                                reinterpret_cast<uint64_t>(hToBind),
                                item.v2WidthPx, item.v2HeightPx);
                            if (accepted) {
                                m_boundSurfacesByMonitor.insert_or_assign(item.monitorKey, surf);
                                m_lastAcceptedSurfaceHandleByMonitor.erase(item.monitorKey);
                            }
                        }
                        bound = accepted;
                        if (bound) {
                            queue_motion_log("[MOTION] SurfaceV2 bound mon=" +
                                std::to_string(item.monitorKey), item.monitorKey);
                        } else {
                            queue_motion_log("[MOTION] SurfaceV2 bind dropped mon=" +
                                std::to_string(item.monitorKey), item.monitorKey);
                        }
                    } else {
                        {
                            std::lock_guard<std::mutex> lock(m_surfaceMutex);
                            m_boundSurfacesByMonitor.insert_or_assign(item.monitorKey, surf);
                        }
                        {
                            std::lock_guard<std::mutex> lock(m_motionMutex);
                            auto& binding = m_surfaceBindingByMonitor[item.monitorKey];
                            bound = binding.bind(item.bindingSerial);
                            if (!bound) m_readySurfaceByMonitor.erase(item.monitorKey);
                        }
                        if (bound) {
                            queue_motion_log("[MOTION] Surface bound mon=" +
                                std::to_string(item.monitorKey), item.monitorKey);
                        }
                    }
                } else {
                    char hrBuf[16]{};
                    std::snprintf(hrBuf, sizeof(hrBuf), "%08X", static_cast<unsigned>(hr));
                    queue_motion_log("[MOTION] Surface bind failed mon=" +
                        std::to_string(item.monitorKey) + " hr=0x" + hrBuf, item.monitorKey);
                }
            }
            if (!bound) {
                if (item.isV2) {
                    std::lock_guard<std::mutex> lock(m_surfaceMutex);
                    m_surfaceV2Tracker.mark_bind_failed(
                        item.monitorKey, item.v2Key, item.v2TransferSerial);
                } else {
                    std::lock_guard<std::mutex> lock(m_surfaceMutex);
                    m_boundSurfacesByMonitor.erase(item.monitorKey);
                    std::lock_guard<std::mutex> mlock(m_motionMutex);
                    auto bindingIt = m_surfaceBindingByMonitor.find(item.monitorKey);
                    if (bindingIt != m_surfaceBindingByMonitor.end()) bindingIt->second.invalidate();
                    m_readySurfaceByMonitor.erase(item.monitorKey);
                }
            }
            item.handle.reset();
        }
    } catch (...) {
    }
}

wuc::ICompositionSurface RoundlyTapSite::get_bound_surface_for_monitor(uint32_t monitorKey, bool isPrimaryTaskbar) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_surfaceMutex);
        auto it = m_boundSurfacesByMonitor.find(monitorKey);
        if (it != m_boundSurfacesByMonitor.end() && it->second) {
            return it->second;
        }
        if (isPrimaryTaskbar) {
            auto legacyIt = m_boundSurfacesByMonitor.find(0u);
            if (legacyIt != m_boundSurfacesByMonitor.end() && legacyIt->second) {
                return legacyIt->second;
            }
        }
    } catch (...) {
    }
    return nullptr;
}

std::optional<TapReadyBinding> RoundlyTapSite::get_usable_ready_surface_ui(
    uint32_t monitorKey, bool externalRequested) noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_motionMutex);
        if (!externalRequested) return std::nullopt;
        auto readyIt = m_readySurfaceByMonitor.find(monitorKey);
        auto bindingIt = m_surfaceBindingByMonitor.find(monitorKey);
        auto sourceIt = m_sourceSwitchByMonitor.find(monitorKey);
        if (sourceIt != m_sourceSwitchByMonitor.end()) {
            sourceIt->second.expire_failed_if_due(
                GetTickCount64(), tap_qpc_now(), tap_qpc_frequency());
        }
        if (readyIt == m_readySurfaceByMonitor.end() ||
            bindingIt == m_surfaceBindingByMonitor.end() ||
            (sourceIt != m_sourceSwitchByMonitor.end() &&
             sourceIt->second.target == T1SourceKind::InProcess)) {
            return std::nullopt;
        }
        const bool failed = sourceIt != m_sourceSwitchByMonitor.end() &&
            sourceIt->second.source.phase == SourceSwitchPhase::Failed;
        const bool epochMatches = sourceIt == m_sourceSwitchByMonitor.end() ||
            sourceIt->second.source.epoch == m_motionPlanState.epoch();
        if (!epochMatches || !tap_ready_binding_usable(bindingIt->second, readyIt->second,
                m_motionPlanState.epoch(), failed)) {
            return std::nullopt;
        }
        return readyIt->second;
    } catch (...) {
        return std::nullopt;
    }
}

void RoundlyTapSite::queue_surface_release_ui(uint32_t monitorKey, uint64_t transitionId) noexcept {
    if (transitionId == 0u) return;
    std::optional<RoundlySurfaceStatePayload> state;
    {
        std::lock_guard<std::mutex> lock(m_motionMutex);
        auto it = m_surfaceStateByTransitionId.find(transitionId);
        if (it == m_surfaceStateByTransitionId.end()) return;
        state = it->second;
        if (state->monitorKey != monitorKey) return;
        m_surfaceStateByTransitionId.erase(it);
        auto readyIt = m_readySurfaceByMonitor.find(monitorKey);
        if (readyIt != m_readySurfaceByMonitor.end() &&
            readyIt->second.state.transitionId == transitionId) {
            m_readySurfaceByMonitor.erase(readyIt);
        }
    }
    state->state = static_cast<uint32_t>(SurfaceStateKind::Released);
    queue_surface_state(*state);
}

void RoundlyTapSite::release_completed_tree_surfaces_ui(uint32_t monitorKey) noexcept {
    std::unordered_set<uint64_t> queued;
    for (auto& [handle, slot] : m_persistentTrees) {
        (void)handle;
        if (slot.monitorKey != monitorKey) continue;
        while (const uint64_t tid = slot.tree.take_pending_release_transition_id()) {
            if (queued.insert(tid).second) queue_surface_release_ui(monitorKey, tid);
            slot.tree.notify_surface_released(tid);
        }
    }
}

bool RoundlyTapSite::query_surface_v2_readiness_ui(
    uint32_t monitorKey, uint32_t widthPx, uint32_t heightPx, bool* outTracked) noexcept {
    bool tracked = false;
    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(m_surfaceMutex);
        tracked = m_surfaceV2Tracker.has_monitor(monitorKey);
        if (tracked) {
            ready = m_surfaceV2Tracker.is_ready_for_display(monitorKey, widthPx, heightPx);
        }
    }
    if (outTracked) *outTracked = tracked;
    return ready;
}

void RoundlyTapSite::sync_persistent_tree_source_ui(
    PersistentTreeSlot& slot,
    uint32_t monitorKey,
    bool externalRequested,
    const wuc::ICompositionSurface& externalSurface,
    uint64_t nowQpc,
    bool surfaceV2Ready) noexcept {
    try {
        bool surfaceV2Tracked = false;
        {
            std::lock_guard<std::mutex> lock(m_surfaceMutex);
            surfaceV2Tracked = m_surfaceV2Tracker.has_monitor(monitorKey);
        }
        if (surfaceV2Tracked) {
            // Surface v2 owns readiness: bound key + presented key + dimensions.
            // Never gate display on MotionCaps, MotionPlan, SourceSwitch or Ready.
            {
                std::lock_guard<std::mutex> lock(m_motionMutex);
                m_readySurfaceByMonitor.erase(monitorKey);
                m_sourceSwitchByMonitor.erase(monitorKey);
            }
            const bool externalAvailable = externalRequested && externalSurface != nullptr;
            const bool showExternal = surfaceV2Ready && externalAvailable;
            auto force_tree_source_immediate = [&](T1SourceKind target) {
                SurfaceKey key{};
                bool hasKey = false;
                {
                    std::lock_guard<std::mutex> lock(m_surfaceMutex);
                    hasKey = m_surfaceV2Tracker.bound_key(monitorKey, key);
                }
                uint32_t epoch = hasKey
                    ? static_cast<uint32_t>(key.workerEpoch & 0xFFFFFFFFull) : 1u;
                if (epoch == 0u && hasKey) {
                    epoch = static_cast<uint32_t>((key.workerEpoch >> 32u) & 0xFFFFFFFFull);
                }
                if (epoch == 0u) epoch = 1u;
                uint32_t generation = hasKey
                    ? static_cast<uint32_t>(key.surfaceGeneration & 0xFFFFFFFFull) : 1u;
                if (generation == 0u && hasKey) {
                    generation = static_cast<uint32_t>(
                        (key.surfaceGeneration >> 32u) & 0xFFFFFFFFull);
                }
                if (generation == 0u) generation = 1u;
                const uint64_t tid = next_anim_transition_id();
                const uint64_t qpcHz = tap_qpc_frequency();
                const uint64_t blendTicks =
                    motion_ms_to_qpc(kMotionSourceBlendMinMs, qpcHz) + 1u;
                const uint64_t beginQpc = (nowQpc > blendTicks) ? (nowQpc - blendTicks) : 0u;
                if (slot.tree.begin_source_switch(monitorKey, epoch, generation, tid,
                        beginQpc, target, kMotionSourceBlendMinMs)) {
                    slot.tree.notify_source_ready(epoch, generation, tid, beginQpc, true);
                }
            };
            if (showExternal) {
                if (slot.tree.source_switch_active() ||
                    slot.tree.source_switch_phase() == SourceSwitchPhase::Failed) {
                    force_tree_source_immediate(T1SourceKind::External);
                }
            } else {
                if (slot.tree.active_source() == T1SourceKind::External ||
                    slot.tree.external_visible() ||
                    slot.tree.source_switch_active() ||
                    slot.tree.blend_active()) {
                    force_tree_source_immediate(T1SourceKind::InProcess);
                }
            }
            return;
        }
        if (!externalRequested) {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            m_readySurfaceByMonitor.erase(monitorKey);
            auto sourceIt = m_sourceSwitchByMonitor.find(monitorKey);
            if (sourceIt != m_sourceSwitchByMonitor.end()) {
                sourceIt->second.target = T1SourceKind::InProcess;
            }
        }
        std::optional<TapSourceSwitchState> source;
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            auto sourceIt = m_sourceSwitchByMonitor.find(monitorKey);
            if (sourceIt != m_sourceSwitchByMonitor.end()) {
                sourceIt->second.expire_failed_if_due(
                    GetTickCount64(), tap_qpc_now(), tap_qpc_frequency());
                source = sourceIt->second;
            }
        }
        const auto ready = get_usable_ready_surface_ui(monitorKey, externalRequested);
        const bool externalAvailable = externalRequested && externalSurface != nullptr;
        const bool treeSwitching = slot.tree.source_switch_active();
        if (externalAvailable && ready) {
            const auto& state = ready->state;
            const bool settledExternal = slot.tree.active_source() == T1SourceKind::External &&
                slot.tree.external_visible() && !treeSwitching && !slot.tree.blend_active();
            if (settledExternal) {
                if (slot.tree.active_external_transition_id() != state.transitionId) {
                    const uint64_t previousTid = slot.tree.active_external_transition_id();
                    if (!slot.tree.accept_external_generation(state.epoch, state.generation,
                            state.transitionId, externalSurface, nowQpc)) {
                        const uint64_t beginQpc = source ? source->source.prepareStartQpc : nowQpc;
                        if (slot.tree.begin_source_switch(monitorKey, state.epoch, state.generation,
                                state.transitionId, beginQpc, T1SourceKind::External)) {
                            slot.tree.notify_source_ready(state.epoch, state.generation,
                                state.transitionId, source ? source->source.readyQpc : nowQpc, true);
                        }
                    } else {
                        {
                            std::lock_guard<std::mutex> lock(m_motionMutex);
                            auto swIt = m_sourceSwitchByMonitor.find(monitorKey);
                            if (swIt != m_sourceSwitchByMonitor.end() &&
                                swIt->second.target == T1SourceKind::External &&
                                swIt->second.source.transitionId == state.transitionId) {
                                swIt->second.source.phase = SourceSwitchPhase::Settled;
                            }
                        }
                        if (previousTid != 0u && previousTid != state.transitionId) {
                            queue_surface_release_ui(monitorKey, previousTid);
                        }
                    }
                }
            } else {
                const auto action = tap_external_ready_sync_action(
                    treeSwitching, slot.tree.pending_source(),
                    slot.tree.source_switch_transition_id(), state.transitionId,
                    slot.tree.source_switch_phase());
                if (action == TapExternalReadySyncAction::NotifyReady) {
                    slot.tree.notify_source_ready(state.epoch, state.generation,
                        state.transitionId, source ? source->source.readyQpc : nowQpc, true);
                } else if (action == TapExternalReadySyncAction::BeginExternal) {
                    const uint64_t beginQpc = source ? source->source.prepareStartQpc : nowQpc;
                    if (slot.tree.begin_source_switch(monitorKey, state.epoch, state.generation,
                            state.transitionId, beginQpc, T1SourceKind::External)) {
                        slot.tree.notify_source_ready(state.epoch, state.generation,
                            state.transitionId, source ? source->source.readyQpc : nowQpc, true);
                    }
                }
            }
        } else if (externalAvailable && source && source->target == T1SourceKind::External &&
                   source->source.phase != SourceSwitchPhase::Failed &&
                   source->source.phase != SourceSwitchPhase::Idle &&
                   source->source.phase != SourceSwitchPhase::Settled) {
            bool keepExistingExternal = false;
            if (slot.tree.active_source() == T1SourceKind::External && slot.tree.external_visible()) {
                uint64_t currentSerial = 0u;
                uint32_t currentEpoch = 0u;
                {
                    std::lock_guard<std::mutex> lock(m_motionMutex);
                    const auto bindingIt = m_surfaceBindingByMonitor.find(monitorKey);
                    if (bindingIt != m_surfaceBindingByMonitor.end()) {
                        currentSerial = bindingIt->second.serial();
                    }
                    currentEpoch = m_motionPlanState.epoch();
                }
                keepExistingExternal =
                    (source->source.phase == SourceSwitchPhase::Preparing) &&
                    (currentSerial != 0u && currentSerial == source->bindingSerial) &&
                    (source->source.epoch == currentEpoch);
                if (!keepExistingExternal) {
                    slot.tree.notify_source_failed(slot.tree.active_external_transition_id());
                }
            }
            if (!keepExistingExternal &&
                (!treeSwitching || slot.tree.pending_source() != T1SourceKind::External ||
                 slot.tree.source_switch_transition_id() != source->source.transitionId)) {
                slot.tree.begin_source_switch(monitorKey, source->source.epoch, source->source.generation,
                    source->source.transitionId, source->source.prepareStartQpc, T1SourceKind::External);
            }
        } else if (externalAvailable && source && source->source.phase == SourceSwitchPhase::Failed) {
            slot.tree.notify_source_failed(source->source.transitionId);
        } else if (externalAvailable && slot.tree.active_source() == T1SourceKind::External &&
                   slot.tree.external_visible()) {
            // No usable Ready for the current binding: never keep showing the old handle.
            slot.tree.notify_source_failed(slot.tree.active_external_transition_id());
        } else if (!externalAvailable) {
            if (slot.tree.active_source() == T1SourceKind::External ||
                (treeSwitching && slot.tree.pending_source() == T1SourceKind::External)) {
                if (!treeSwitching || slot.tree.pending_source() != T1SourceKind::InProcess) {
                    uint32_t epoch = 1u;
                    uint32_t generation = 1u;
                    {
                        std::lock_guard<std::mutex> lock(m_motionMutex);
                        epoch = m_motionPlanState.epoch();
                        const uint32_t current = m_motionPlanState.generation_for(monitorKey);
                        generation = current != 0u ? current : 1u;
                    }
                    const uint64_t tid = next_anim_transition_id();
                    if (slot.tree.begin_source_switch(monitorKey, epoch, generation, tid, nowQpc,
                            T1SourceKind::InProcess)) {
                        slot.tree.notify_source_ready(epoch, generation, tid, nowQpc, true);
                    }
                }
            } else if (source && source->target == T1SourceKind::External &&
                       (source->source.phase == SourceSwitchPhase::Preparing ||
                        source->source.phase == SourceSwitchPhase::Ready ||
                        source->source.phase == SourceSwitchPhase::Blending)) {
                slot.tree.notify_source_failed(source->source.transitionId);
            }
        }
        if (!externalRequested) {
            clear_departed_external_source_ui(monitorKey);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::update_active_surface_state_ui(uint32_t monitorKey) noexcept {
    try {
        std::optional<RoundlySurfaceStatePayload> active;
        for (const auto& [handle, slot] : m_persistentTrees) {
            (void)handle;
            if (slot.monitorKey != monitorKey) continue;
            const uint64_t tid = slot.tree.active_external_transition_id();
            if (tid == 0u) continue;
            std::lock_guard<std::mutex> lock(m_motionMutex);
            auto it = m_surfaceStateByTransitionId.find(tid);
            if (it != m_surfaceStateByTransitionId.end()) active = it->second;
        }
        std::lock_guard<std::mutex> lock(m_motionMutex);
        if (active) m_activeSurfaceStateByMonitor[monitorKey] = *active;
        else m_activeSurfaceStateByMonitor.erase(monitorKey);
    } catch (...) {
    }
}

void RoundlyTapSite::cleanup_persistent_tree_for_handle(uint64_t h) noexcept {
    try {
        auto it = m_persistentTrees.find(h);
        if (it != m_persistentTrees.end()) {
            const uint32_t monitorKey = it->second.monitorKey;
            std::vector<uint64_t> releaseIds;
            if (monitorKey != 0u) {
                queue_pointer_event(monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
            }
            if (const uint64_t activeTid = it->second.tree.active_external_transition_id()) {
                it->second.tree.notify_source_failed(activeTid);
            }
            while (const uint64_t tid = it->second.tree.take_pending_release_transition_id()) {
                releaseIds.push_back(tid);
            }
            it->second.tree.reset_interaction(false);
            it->second.detach_hover_events();
            it->second.tree.reset();
            m_persistentTrees.erase(it);
            for (uint64_t tid : releaseIds) {
                bool stillInUse = false;
                for (const auto& [otherHandle, other] : m_persistentTrees) {
                    (void)otherHandle;
                    if (other.monitorKey == monitorKey &&
                        other.tree.active_external_transition_id() == tid) {
                        stillInUse = true;
                        break;
                    }
                }
                if (!stillInUse) queue_surface_release_ui(monitorKey, tid);
            }
        }
        for (auto& [k, slot] : m_persistentTrees) {
            (void)k;
            if (slot.hoverHostHandle == h) {
                if (slot.monitorKey != 0u) {
                    queue_pointer_event(slot.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                }
                slot.tree.reset_interaction(false);
                slot.tree.set_hover_active(false, nullptr, 0.0f, false);
                slot.detach_hover_events();
                slot.hoverHostHandle = 0;
                slot.isHovered = false;
                slot.hoverEligible = false;
            }
        }
    } catch (...) {
    }
}

void RoundlyTapSite::cleanup_all_persistent_trees() noexcept {
    try {
        std::vector<std::pair<uint32_t, uint64_t>> releases;
        std::unordered_set<uint64_t> seenReleaseIds;
        for (auto& [k, slot] : m_persistentTrees) {
            (void)k;
            if (slot.monitorKey != 0u) {
                queue_pointer_event(slot.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
            }
            if (const uint64_t activeTid = slot.tree.active_external_transition_id()) {
                slot.tree.notify_source_failed(activeTid);
            }
            while (const uint64_t tid = slot.tree.take_pending_release_transition_id()) {
                if (seenReleaseIds.insert(tid).second) releases.emplace_back(slot.monitorKey, tid);
            }
            slot.tree.reset_interaction(false);
            slot.detach_hover_events();
            slot.tree.reset();
        }
        m_persistentTrees.clear();
        // Queue only after every tree has dropped its brush/surface reference.
        for (const auto& [monitorKey, tid] : releases) {
            queue_surface_release_ui(monitorKey, tid);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::apply_root_hrgn_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    // 4. Apply HRGN click-through region in tbHwnd coordinates with EqualRgn deduplication,
    //    GA-10 Auto-Hide tucked full-region restore, and HrgnTransitionEnvelope (P0-C1).
    if (!ctx.tbHwnd || !IsWindow(ctx.tbHwnd)) {
        return;
    }

    const LastAppliedHrgnKey hrgnKey{
        static_cast<uint32_t>(pass.mode),
        ctx.winW,
        ctx.winH,
        pass.autoHideActive,
        ctx.autoHideTucked,
        ctx.edge,
        ctx.dpiScale,
        pass.cfg.baseLayout.clickThroughBetweenIslands,
        pass.cfg.baseLayout.clickThroughBetweenIcons,
        pass.cfg.baseLayout.fittsEdgeExtend
    };

    // P0-G1 (GA-10 AH-1): whenever Auto-Hide is active AND the taskbar is tucked/hidden
    // (<= 4px inside monitor edge), restore full window region (nullptr) and cancel any
    // pending HrgnTransitionEnvelope immediately so Windows' 2px reveal strip always works.
    if (ctx.autoHideTucked) {
        const auto prevHrgnIt = m_lastHrgnKeyByHwnd.find(ctx.tbHwnd);
        const bool needRestore =
            m_hrgnEnvelope.is_holding(ctx.tbHwnd) ||
            prevHrgnIt == m_lastHrgnKeyByHwnd.end() ||
            prevHrgnIt->second != hrgnKey;
        if (needRestore) {
            bool restored = false;
            tap_apply_autohide_tucked_rgn(
                m_rgnDedup, m_hrgnEnvelope, m_dockedRegionGuard, ctx.tbHwnd, true, &restored);
            if (restored) {
                m_lastHrgnKeyByHwnd[ctx.tbHwnd] = hrgnKey;
                queue_motion_log("[LAYOUT] mon=" + std::to_string(ctx.monitorKey) +
                    " autohide_tucked=1 hrgn=full", ctx.monitorKey);
            } else {
                schedule_layout_refresh(20);
            }
        }
        return;
    }

    if (ctx.layoutCommit.accepted) {
        const uint64_t hrgnNowMs = static_cast<uint64_t>(GetTickCount64());
        const bool envelopeHolding = m_hrgnEnvelope.is_holding(ctx.tbHwnd);
        const bool envelopeTightenDue = envelopeHolding && m_hrgnEnvelope.is_tighten_due(ctx.tbHwnd, hrgnNowMs);
        const bool envelopeForceClear = envelopeHolding && (pass.mode == LayoutMode::Docked || pass.autoHideActive);
        const auto prevHrgnIt = m_lastHrgnKeyByHwnd.find(ctx.tbHwnd);
        const bool needHrgnRecompute =
            ctx.layoutCommit.changed ||
            envelopeTightenDue ||
            envelopeForceClear ||
            !m_rgnDedup.has_applied(ctx.tbHwnd) ||
            prevHrgnIt == m_lastHrgnKeyByHwnd.end() ||
            prevHrgnIt->second != hrgnKey;
        if (!needHrgnRecompute && envelopeHolding) {
            const uint32_t remMs = m_hrgnEnvelope.remaining_ms(ctx.tbHwnd, hrgnNowMs);
            if (remMs > 0u) {
                schedule_layout_refresh(remMs);
            }
        }
        if (needHrgnRecompute) {
            bool rgnApplied = false;
            bool rgnDidChange = false;
            size_t selectedRgnRects = 0u;
            std::string rgnDiag;
            uint8_t rgnTraceFlags = roundly::kTraceFlagLocal;
            if (pass.mode == LayoutMode::Docked) {
                m_hrgnEnvelope.clear(ctx.tbHwnd);
                rgnApplied = m_dockedRegionGuard.apply(m_rgnDedup, ctx.tbHwnd, true);
                rgnDidChange = rgnApplied && (prevHrgnIt == m_lastHrgnKeyByHwnd.end() || prevHrgnIt->second.mode != hrgnKey.mode);
            } else {
                m_dockedRegionGuard.apply(m_rgnDedup, ctx.tbHwnd, false);
                LayoutCalcInput winCalcInput = ctx.bgCalcInput;
                winCalcInput.widthPx = (std::max)(1u, ctx.winW);
                winCalcInput.heightPx = (std::max)(1u, ctx.winH);
                if (ctx.hasCursor) {
                    winCalcInput.cursorX = ctx.cursorWinX;
                    winCalcInput.cursorY = ctx.cursorWinY;
                }
                winCalcInput.elements = ctx.winElements;

                RoundlyLayoutFrame winLayoutFrame = ctx.layoutFrame;
                winLayoutFrame.widthPx = winCalcInput.widthPx;
                winLayoutFrame.heightPx = winCalcInput.heightPx;
                for (uint32_t i = 0; i < winLayoutFrame.shapeCount; ++i) {
                    winLayoutFrame.shapes[i].x += ctx.bgOriginX;
                    winLayoutFrame.shapes[i].y += ctx.bgOriginY;
                }

                RgnResult rgn = RgnCalculator::compute_window_rgn(winCalcInput, winLayoutFrame);
                // Stream A HRGN guard: never accept a region that expands past
                // allowed visual bounds (compensation must not widen hit areas).
                const bool rgnAllowed = RgnCalculator::rgn_within_allowed_bounds(rgn, winCalcInput, winLayoutFrame);
                RgnResult fallbackRgn;
                if (!rgnAllowed) {
                    // Fail closed with a region made only from committed shapes.
                    // This keeps the new picture and hit-test paired even when the
                    // normal bleed/Fitts candidate is rejected.
                    fallbackRgn.useCustomRgn = true;
                    fallbackRgn.hrgn = CreateRectRgn(0, 0, 0, 0);
                    auto add_safe_rect = [&](const RECT& rawRc) {
                        RECT rc{
                            std::clamp<LONG>(rawRc.left, 0, static_cast<LONG>(ctx.winW)),
                            std::clamp<LONG>(rawRc.top, 0, static_cast<LONG>(ctx.winH)),
                            std::clamp<LONG>(rawRc.right, 0, static_cast<LONG>(ctx.winW)),
                            std::clamp<LONG>(rawRc.bottom, 0, static_cast<LONG>(ctx.winH))
                        };
                        if (rc.right <= rc.left || rc.bottom <= rc.top || !fallbackRgn.hrgn) return;
                        if (HRGN piece = CreateRectRgn(rc.left, rc.top, rc.right, rc.bottom)) {
                            CombineRgn(fallbackRgn.hrgn, fallbackRgn.hrgn, piece, RGN_OR);
                            DeleteObject(piece);
                            fallbackRgn.rgnRects.push_back(rc);
                        }
                    };
                    for (uint32_t i = 0; i < winLayoutFrame.shapeCount; ++i) {
                        const auto& s = winLayoutFrame.shapes[i];
                        add_safe_rect(RECT{
                            static_cast<int>(std::floor(s.x)), static_cast<int>(std::floor(s.y)),
                            static_cast<int>(std::ceil(s.x + s.w)), static_cast<int>(std::ceil(s.y + s.h))
                        });
                    }
                    for (const auto& el : winCalcInput.elements) {
                        if (el.kind == TaskbarElementKind::ShowDesktop && el.visible && el.w > 0.5f && el.h > 0.5f) {
                            add_safe_rect(RECT{
                                static_cast<int>(std::floor(el.x)), static_cast<int>(std::floor(el.y)),
                                static_cast<int>(std::ceil(el.x + el.w)), static_cast<int>(std::ceil(el.y + el.h))
                            });
                        }
                    }
                    if (!m_loggedRgnGuard.exchange(true, std::memory_order_acq_rel)) {
                        queue_tap_log("[ANIM] HRGN guard rejected candidate; applied shape-only fallback");
                    }
                }
                RgnResult& selectedRgn = rgnAllowed ? rgn : fallbackRgn;
                const bool envelopeAnimAllowed = pass.animEnabled && !pass.batterySaverActive &&
                    ctx.motionProfile != MotionProfile::Instant;
                const uint32_t envelopeMotionMs =
                    (ctx.motionProfile == MotionProfile::Calm) ? kCalmAppearDurationMs : kFluidIslandMs;
                const HrgnTransitionEnvelope::Decision envDec = m_hrgnEnvelope.resolve(
                    ctx.tbHwnd,
                    selectedRgn,
                    pass.mode,
                    ctx.winW,
                    ctx.winH,
                    pass.autoHideActive,
                    envelopeAnimAllowed,
                    envelopeMotionMs,
                    hrgnNowMs);
                if (envDec.needsTightenTimer && envDec.tightenDelayMs > 0u) {
                    schedule_layout_refresh(envDec.tightenDelayMs);
                }
                selectedRgnRects = selectedRgn.rgnRects.size();
                rgnDiag = format_rgn_rects_diag(selectedRgn.rgnRects);
                rgnApplied = m_rgnDedup.apply_rgn(ctx.tbHwnd, selectedRgn, &rgnDidChange);
                if (!rgnAllowed) rgnTraceFlags |= kTraceFlagHrgnRejected;
            }
            if (!rgnApplied) {
                rgnTraceFlags |= kTraceFlagHrgnApplyFailed;
                schedule_layout_refresh(20);
            } else {
                m_lastHrgnKeyByHwnd[ctx.tbHwnd] = hrgnKey;
            }
            if (rgnDidChange || !rgnApplied) {
                roundly::transition_trace().record(
                    roundly::TransitionStage::HrgnApplied,
                    ctx.monitorKey, static_cast<uint32_t>(pass.treeGen), ctx.animTid, tap_qpc_now(),
                    static_cast<float>(rgnApplied ? selectedRgnRects : 0u), rgnTraceFlags);
                queue_motion_log("[LAYOUT] mon=" + std::to_string(ctx.monitorKey) +
                    " hrgn=" + std::to_string(rgnApplied ? 1 : 0) +
                    " rects=" + rgnDiag, ctx.monitorKey);
            }
        }
    }
}

void RoundlyTapSite::apply_root_surface_backdrop_ui(TapRootApplyContext& ctx) {
    TapApplyPassContext& pass = *ctx.pass;
    ctx.extSurface = nullptr;
    ctx.useExternalSurface = false;
    ctx.nativeMicaActive = false;
    const GlassMaterialParams& effMaterial = ctx.optApp ? ctx.optApp->material : pass.cfg.baseMaterial;
    // 5. Bind pending external surfaces FIRST, then attach Composition backdrop visual
    if (ctx.layoutCommit.accepted && ctx.bgControl) {
        auto elemVis = wux::Hosting::ElementCompositionPreview::GetElementVisual(ctx.bgControl);
        auto compositor = elemVis.Compositor();
        bind_pending_external_surfaces(compositor, ctx.monitorKey, ctx.isPrimary);

        ctx.extSurface = get_bound_surface_for_monitor(ctx.monitorKey, ctx.isPrimary);
        if (ctx.rootEffectsDisabled) {
            ctx.useExternalSurface = false;
        } else if (ctx.optApp.has_value()) {
            if (ctx.appReqTier == RenderTier::T0_Static || ctx.appReqTier == RenderTier::T1_CompositionLive) {
                ctx.useExternalSurface = false;
            } else if (ctx.appReqTier == RenderTier::T2_BakedExact || ctx.appReqTier == RenderTier::T3_LiveExact) {
                ctx.useExternalSurface = (ctx.extSurface != nullptr);
            } else {
                ctx.useExternalSurface = (ctx.extSurface != nullptr) &&
                    (ctx.prefTier == RenderTier::Auto || ctx.prefTier == RenderTier::T2_BakedExact || ctx.prefTier == RenderTier::T3_LiveExact);
            }
        } else {
            ctx.useExternalSurface = (ctx.extSurface != nullptr) &&
                (ctx.prefTier == RenderTier::Auto || ctx.prefTier == RenderTier::T2_BakedExact || ctx.prefTier == RenderTier::T3_LiveExact);
        }

        const bool externalRequested = ctx.useExternalSurface;
        bool surfaceV2Tracked = false;
        bool surfaceV2Ready = false;
        if (externalRequested && ctx.extSurface != nullptr) {
            surfaceV2Ready = query_surface_v2_readiness_ui(
                ctx.monitorKey, ctx.layoutFrame.widthPx, ctx.layoutFrame.heightPx,
                &surfaceV2Tracked);
            if (surfaceV2Tracked) {
                // Surface v2 readiness is 100% independent of MotionCaps/MotionPlan.
                ctx.useExternalSurface = surfaceV2Ready;
            } else {
                std::optional<TapReadyBinding> readySurface =
                    get_usable_ready_surface_ui(ctx.monitorKey, externalRequested);
                if (!readySurface.has_value()) {
                    ctx.useExternalSurface = false;
                    maybe_emit_static_surface_plan(ctx.monitorKey, ctx.layoutFrame);
                }
            }
        }

        const float widthDips = ctx.bgWidthPx / ctx.dpiScale;
        const float heightDips = ctx.bgHeightPx / ctx.dpiScale;

        std::vector<SquircleRect> clipRects;
        clipRects.reserve(ctx.layoutFrame.shapeCount);
        bool anyCanBleed = false;
        for (uint32_t i = 0; i < ctx.layoutFrame.shapeCount; ++i) {
            const auto& s = ctx.layoutFrame.shapes[i];
            if ((s.flags & roundly::kShapeFlagNoBleed) == 0u) {
                anyCanBleed = true;
            }
            clipRects.push_back(SquircleRect{
                s.x / ctx.dpiScale,
                s.y / ctx.dpiScale,
                s.w / ctx.dpiScale,
                s.h / ctx.dpiScale,
                s.cornerRadius / ctx.dpiScale,
                s.squircleExp
            });
        }

        const auto matKind = static_cast<MaterialKind>(effMaterial.material);
        const bool isSolid = (matKind == MaterialKind::Solid);
        const bool isMica = (matKind == MaterialKind::MicaEmulated || matKind == MaterialKind::MicaAltEmulated);

        PersistentTreeSlot& slot = m_persistentTrees[ctx.bgHandle];
        if (slot.tree.ensure_initialized(compositor)) {
            if (!slot.childVisualAttached) {
                slot.childVisualAttached = m_rollback.set_child_visual(
                    ctx.bgHandle, std::any(wuc::Visual(slot.tree.root_visual())));
            }

            VisualUpdateParams vp{};
            vp.widthDips = widthDips;
            vp.heightDips = heightDips;
            vp.dpiScale = ctx.dpiScale;
            vp.useExternalSurface = ctx.useExternalSurface;
            vp.externalSurface = ctx.extSurface;
            vp.materialKind = matKind;
            if (ctx.optApp.has_value()) {
                vp.tintColor = winrt::Windows::UI::Color{
                    float_to_byte(ctx.optApp->tintOpacity),
                    float_to_byte(ctx.optApp->tintR),
                    float_to_byte(ctx.optApp->tintG),
                    float_to_byte(ctx.optApp->tintB)
                };
                vp.tintOpacity = ctx.optApp->tintOpacity;
                vp.luminosityOpacity = ctx.optApp->luminosityOpacity;
                vp.noiseOpacity = ctx.optApp->noiseOpacity;
                vp.strokeColor = winrt::Windows::UI::Color{
                    float_to_byte(ctx.optApp->strokeOpacity),
                    float_to_byte(ctx.optApp->strokeR),
                    float_to_byte(ctx.optApp->strokeG),
                    float_to_byte(ctx.optApp->strokeB)
                };
                vp.strokeOpacity = ctx.optApp->strokeOpacity;
                vp.appearanceFlags = ctx.optApp->flags;
                const bool isLight = ((ctx.optApp->flags & kAppearanceLight) != 0u);
                float minBgY = std::isfinite(ctx.optApp->minBackgroundY)
                    ? std::clamp(ctx.optApp->minBackgroundY, 0.0f, 1.0f)
                    : (isLight ? 0.238f : 0.0f);
                float maxBgY = std::isfinite(ctx.optApp->maxBackgroundY)
                    ? std::clamp(ctx.optApp->maxBackgroundY, 0.0f, 1.0f)
                    : (isLight ? 1.0f : 0.165f);
                if (minBgY > maxBgY) {
                    minBgY = isLight ? 0.238f : 0.0f;
                    maxBgY = isLight ? 1.0f : 0.165f;
                }
                vp.minBackgroundY = minBgY;
                vp.maxBackgroundY = maxBgY;
                vp.hasResolvedAppearance = true;
            } else {
                const bool sysLight = query_system_uses_light_theme();
                const float tintAlpha = (isSolid && effMaterial.tintOpacity <= 0.0f)
                    ? 1.0f : effMaterial.tintOpacity;
                vp.tintColor = winrt::Windows::UI::Color{
                    float_to_byte(tintAlpha),
                    float_to_byte(effMaterial.tintR),
                    float_to_byte(effMaterial.tintG),
                    float_to_byte(effMaterial.tintB)
                };
                vp.tintOpacity = effMaterial.tintOpacity;
                vp.luminosityOpacity = -1.0f;
                vp.noiseOpacity = -1.0f;
                vp.strokeOpacity = -1.0f;
                vp.appearanceFlags = (ctx.rootEffectsDisabled ? kAppearanceDisabled : 0u) |
                    (sysLight ? kAppearanceLight : 0u);
                vp.minBackgroundY = sysLight ? 0.238f : 0.0f;
                vp.maxBackgroundY = sysLight ? 1.0f : 0.165f;
                vp.hasResolvedAppearance = false;
            }
            if (ctx.rootEffectsDisabled) {
                vp.appearanceFlags |= kAppearanceDisabled;
            }
            const bool isOpaqueFlag = ((vp.appearanceFlags & (kAppearanceHighContrast | kAppearanceTransparencyOff | kAppearanceDisabled)) != 0u);
            const bool instantProfile = (ctx.motionProfile == MotionProfile::Instant);
            const bool calmProfile = (ctx.motionProfile == MotionProfile::Calm);
            const bool hoverEligible = !ctx.useExternalSurface &&
                !isOpaqueFlag &&
                matKind != MaterialKind::Clear &&
                !isSolid &&
                !isMica &&
                effMaterial.specularIntensity > 0.01f &&
                !pass.batterySaverActive;

            if (slot.monitorKey != ctx.monitorKey) {
                slot.localPointerState.reset();
                slot.localTargets.clear();
            }
            slot.lastSpecular = effMaterial.specularIntensity;
            slot.lastAnimEnabled = pass.animEnabled;
            slot.hoverEligible = hoverEligible;
            slot.monitorKey = ctx.monitorKey;
            slot.dpiScale = ctx.dpiScale;
            slot.bgOriginX = ctx.bgOriginX;
            slot.bgOriginY = ctx.bgOriginY;

            vp.rimDarkening = effMaterial.rimDarkening;
            vp.specularIntensity = effMaterial.specularIntensity;
            vp.fresnel = effMaterial.fresnel;
            vp.lightDirX = effMaterial.lightDirX;
            vp.lightDirY = effMaterial.lightDirY;
            vp.isDocked = (pass.mode == LayoutMode::Docked);
            vp.blurDips = effMaterial.blur;
            vp.animationsEnabled = pass.animEnabled && !instantProfile;
            vp.hoverEligible = hoverEligible;
            vp.motionClipTransition = false;

            const uint64_t frameNowQpc = tap_qpc_now();
            MotionSample motionSample{};
            bool hasMotionSample = false;
            bool tapMotionActive = false;
            {
                std::lock_guard<std::mutex> mlock(m_motionMutex);
                auto smpIt = m_motionSamplers.find(ctx.monitorKey);
                if (smpIt != m_motionSamplers.end() && smpIt->second.has_plan()) {
                    motionSample = smpIt->second.sample(frameNowQpc);
                    hasMotionSample = true;
                    tapMotionActive = smpIt->second.active(frameNowQpc);
                }
            }

            const std::vector<TapMotionElement> localReadyElements = build_ready_motion_elements(
                ctx.rootH, ctx.bgCalcInput.elements, ctx.animReadyTokens);
            const TapLayoutSnapshot localLayout = make_tap_layout_snapshot(
                ctx.layoutFrame, localReadyElements, ctx.monitorKey, pass.mode == LayoutMode::Docked);
            std::vector<TapLayoutShape> visualLayoutShapes = localLayout.shapes;
            const bool keepT1RemovalOutlines = !ctx.useExternalSurface && pass.animEnabled &&
                !pass.batterySaverActive && !isOpaqueFlag && !instantProfile;
            if (keepT1RemovalOutlines) {
                visualLayoutShapes = tap_t1_visual_shapes_with_removals(localLayout, motionSample);
            }
            if (visualLayoutShapes.size() != clipRects.size()) {
                clipRects.clear();
                clipRects.reserve(visualLayoutShapes.size());
                anyCanBleed = false;
                for (const auto& shape : visualLayoutShapes) {
                    if ((shape.shape.flags & roundly::kShapeFlagNoBleed) == 0u) {
                        anyCanBleed = true;
                    }
                    clipRects.push_back(SquircleRect{
                        shape.shape.x / ctx.dpiScale,
                        shape.shape.y / ctx.dpiScale,
                        shape.shape.w / ctx.dpiScale,
                        shape.shape.h / ctx.dpiScale,
                        shape.shape.cornerRadius / ctx.dpiScale,
                        shape.shape.squircleExp
                    });
                }
            }
            vp.clipEnabled = (!clipRects.empty() && pass.mode != LayoutMode::Docked);
            vp.disableShadow = !anyCanBleed;
            vp.clipRects = std::move(clipRects);
            slot.localTargets.clear();
            slot.localTargets.reserve(localLayout.shapes.size());
            for (const auto& shape : localLayout.shapes) {
                const bool ready = shape.token != 0u &&
                    (tap_layout_token_is_group(shape.token) ||
                     ctx.animReadyTokens.find(shape.token) != ctx.animReadyTokens.end());
                MotionLocalTarget target = tap_local_target_for_shape(
                    shape, motionSample, ready);
                if (motion_hit_shape_is_target(target)) {
                    slot.localTargets.push_back(target);
                }
            }
            const bool localInteractionAllowed = !ctx.useExternalSurface && hoverEligible &&
                pass.animEnabled && !pass.batterySaverActive && !isOpaqueFlag && !instantProfile;
            slot.localPointerState.set_qpc_frequency(tap_qpc_frequency());
            slot.localPointerState.set_motion_allowed(localInteractionAllowed, frameNowQpc);
            MotionLocalSample localInteraction{};
            bool localInteractionActive = false;
            if (localInteractionAllowed) {
                localInteraction = slot.localPointerState.sample(frameNowQpc,
                    slot.localTargets.data(), slot.localTargets.size());
                localInteractionActive = localInteraction.active;
            }

            if (!ctx.useExternalSurface) {
                const bool localApplied = apply_motion_sample_to_t1_local_states(
                    vp, motionSample, visualLayoutShapes, ctx.animReadyTokens, localInteraction);
                if (!localApplied) {
                    const TapVisualMotion tapVm = hasMotionSample
                        ? motion_sample_to_t1_visual(motionSample)
                        : TapVisualMotion{};
                    vp.motionOffsetX = tapVm.offsetX;
                    vp.motionOffsetY = tapVm.offsetY;
                    vp.motionScale = tapVm.scale;
                    vp.motionOpacity = tapVm.opacity;
                    vp.motionClipTransition = tapMotionActive && !calmProfile && !instantProfile;
                }
                // Calm profile uses brisk refined critically-damped springs (~110 ms / 55 ms
                // rapid tracking, zero bounce) from MotionSampler without decorative scale bounce.
                // Instant forces a 0 ms immediate snap.
                if (calmProfile) {
                    vp.motionClipTransition = false;
                }
                if (instantProfile) {
                    vp.motionOffsetX = 0.0f;
                    vp.motionOffsetY = 0.0f;
                    vp.motionScale = 1.0f;
                    vp.motionOpacity = 1.0f;
                    vp.motionClipTransition = false;
                }
            }
            if (!pass.animEnabled || pass.batterySaverActive || isOpaqueFlag || instantProfile) {
                slot.tree.reset_interaction(pass.animEnabled && !instantProfile);
            }

            vp.externalSurfacePending = externalRequested && ctx.extSurface != nullptr && !ctx.useExternalSurface;
            sync_persistent_tree_source_ui(slot, ctx.monitorKey, externalRequested,
                ctx.extSurface, frameNowQpc, surfaceV2Ready);
            vp.nowQpc = frameNowQpc;
            slot.tree.update(vp, frameNowQpc);
            if (!externalRequested) clear_departed_external_source_ui(ctx.monitorKey);
            release_completed_tree_surfaces_ui(ctx.monitorKey);
            update_active_surface_state_ui(ctx.monitorKey);
            if (slot.tree.blend_active()) {
                schedule_layout_refresh(8);
            } else if (slot.tree.source_switch_phase() == SourceSwitchPhase::Preparing) {
                schedule_layout_refresh(16);
            }
            if ((tapMotionActive || localInteractionActive) && !ctx.useExternalSurface) {
                schedule_layout_refresh(8);
            }
            ctx.nativeMicaActive = slot.tree.native_mica_active();
            if (!m_loggedT1Caps.exchange(true, std::memory_order_acq_rel)) {
                queue_tap_log("T1 capabilities mask=" + std::to_string(slot.tree.capabilities_mask()));
            }

            if (ctx.optApp.has_value()) {
                RoundlyMonitorAppearancePayload applied = *ctx.optApp;
                applied.version = kAppearancePayloadVersion;
                applied.sizeBytes = sizeof(RoundlyMonitorAppearancePayload);
                applied.phase = static_cast<uint32_t>(AppearancePhase::Applied);
                applied.analysis.monitorKey = (ctx.optApp->analysis.monitorKey != 0u) ? ctx.optApp->analysis.monitorKey : ctx.monitorKey;
                applied.flags |= kAppearanceApplied;
                applied.flags &= ~(kAppearanceNativeMica | kAppearanceSurfaceReady);
                if (ctx.useExternalSurface) {
                    applied.flags |= kAppearanceSurfaceReady;
                }
                if (isOpaqueFlag || matKind == MaterialKind::Clear || isSolid) {
                    applied.effectiveTier = static_cast<uint32_t>(RenderTier::T0_Static);
                } else if (ctx.useExternalSurface) {
                    applied.effectiveTier = (ctx.appReqTier == RenderTier::T3_LiveExact)
                        ? static_cast<uint32_t>(RenderTier::T3_LiveExact)
                        : static_cast<uint32_t>(RenderTier::T2_BakedExact);
                    applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
                } else {
                    applied.effectiveTier = static_cast<uint32_t>(RenderTier::T1_CompositionLive);
                    if (isMica) {
                        if (ctx.nativeMicaActive) {
                            applied.flags |= kAppearanceNativeMica;
                            applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
                        } else {
                            applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::WallpaperBrushUnavailable);
                        }
                    } else if (ctx.appReqTier == RenderTier::T2_BakedExact || ctx.appReqTier == RenderTier::T3_LiveExact) {
                        // A transition waiting for Ready is not a lost surface: reporting
                        // SurfaceUnavailable here makes the daemon drop surfaceTransferred and
                        // churn handles on every layout change. Only report a truly missing or
                        // failed surface so the daemon can run its bounded transfer retry.
                        bool switchFailed = false;
                        {
                            std::lock_guard<std::mutex> mlock(m_motionMutex);
                            const auto swIt = m_sourceSwitchByMonitor.find(ctx.monitorKey);
                            if (swIt != m_sourceSwitchByMonitor.end()) {
                                swIt->second.expire_failed_if_due(
                                    GetTickCount64(), tap_qpc_now(), tap_qpc_frequency());
                                if (swIt->second.source.phase == SourceSwitchPhase::Failed) {
                                    switchFailed = true;
                                }
                            }
                        }
                        if (ctx.extSurface == nullptr || switchFailed) {
                            applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::SurfaceUnavailable);
                        } else {
                            applied.fallbackReason = static_cast<uint32_t>(AppearanceFallbackReason::None);
                        }
                    }
                }
                queue_applied_appearance_if_changed(applied);
            }

            // Attach compositor-side hover ExpressionAnimation handlers once per TaskbarFrame
            if (slot.hoverHostHandle != ctx.frameHandle) {
                slot.detach_hover_events();
            }
            if (!slot.enteredHandler) {
                wux::UIElement hostUi = ctx.taskbarFrame.try_as<wux::UIElement>();
                if (hostUi) {
                    slot.hoverHost = winrt::make_weak(hostUi);
                    slot.hoverHostHandle = ctx.frameHandle;
                    try {
                        slot.pointerPropSet = wux::Hosting::ElementCompositionPreview::GetPointerPositionPropertySet(hostUi);
                        slot.usingFallbackPointer = (slot.pointerPropSet == nullptr);
                    } catch (...) {
                        slot.pointerPropSet = nullptr;
                        slot.usingFallbackPointer = true;
                    }
                    if (!slot.pointerPropSet) {
                        slot.pointerPropSet = compositor.CreatePropertySet();
                        slot.pointerPropSet.InsertVector3(L"Position", wfn::float3{ 0.0f, 0.0f, 0.0f });
                        slot.usingFallbackPointer = true;
                    }

                    struct PointerSample {
                        uint32_t id = 0u;
                        bool primary = false;
                        bool right = false;
                        bool middle = false;
                        float xPx = 0.0f;
                        float yPx = 0.0f;
                        float xDip = 0.0f;
                        float yDip = 0.0f;
                    };
                    auto read_pointer = [hostUi](const PersistentTreeSlot& st,
                        const wux::Input::PointerRoutedEventArgs& args, PointerSample& out) {
                        try {
                            const auto point = args.GetCurrentPoint(hostUi);
                            const auto position = point.Position();
                            const auto properties = point.Properties();
                            out.id = point.PointerId();
                            out.primary = properties.IsPrimary();
                            out.right = properties.IsRightButtonPressed();
                            out.middle = properties.IsMiddleButtonPressed();
                            return tap_pointer_to_background_px(
                                static_cast<float>(position.X), static_cast<float>(position.Y),
                                st.bgOriginX, st.bgOriginY, st.dpiScale, out.xPx, out.yPx) &&
                                tap_pointer_to_background_dip(
                                static_cast<float>(position.X), static_cast<float>(position.Y),
                                st.bgOriginX, st.bgOriginY, st.dpiScale, out.xDip, out.yDip);
                        } catch (...) {
                            return false;
                        }
                    };
                    auto update_fallback = [](PersistentTreeSlot& st, const PointerSample& pointer) {
                        if (st.usingFallbackPointer && st.pointerPropSet) {
                            st.pointerPropSet.InsertVector3(L"Position",
                                wfn::float3{ pointer.xDip, pointer.yDip, 0.0f });
                        }
                    };
                    auto cancel_pointer = [this, bgHandle = ctx.bgHandle](PersistentTreeSlot& st) {
                        st.pointerState.on_cancel();
                        update_local_pointer_phase(st, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                        st.isHovered = false;
                        st.tree.reset_interaction(st.lastAnimEnabled);
                        st.tree.set_hover_active(false, st.pointerPropSet, 0.0f, st.lastAnimEnabled);
                        queue_pointer_event(st.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                    };

                    slot.enteredHandler = wux::Input::PointerEventHandler(
                        [this, bgHandle = ctx.bgHandle, read_pointer, update_fallback, cancel_pointer](
                            wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const& args) {
                            if (m_stopping.load(std::memory_order_acquire)) return;
                            auto it = m_persistentTrees.find(bgHandle);
                            if (it == m_persistentTrees.end()) return;
                            PersistentTreeSlot& s = it->second;
                            PointerSample pointer{};
                            if (!read_pointer(s, args, pointer)) {
                                cancel_pointer(s);
                                return;
                            }
                            if (!s.pointerState.on_enter(pointer.id, pointer.primary)) return;
                            update_local_pointer_phase(s, MotionPointerPhase::Move, pointer.xPx, pointer.yPx);
                            s.isHovered = true;
                            update_fallback(s, pointer);
                            if (s.hoverEligible) {
                                s.tree.set_hover_active(true, s.pointerPropSet, s.lastSpecular, s.lastAnimEnabled);
                            }
                            queue_pointer_event(s.monitorKey, MotionPointerPhase::Move, pointer.xPx, pointer.yPx);
                        });
                    hostUi.AddHandler(wux::UIElement::PointerEnteredEvent(),
                        winrt::box_value(slot.enteredHandler), true);

                    slot.exitedHandler = wux::Input::PointerEventHandler(
                        [this, bgHandle = ctx.bgHandle](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                            if (m_stopping.load(std::memory_order_acquire)) return;
                            auto it = m_persistentTrees.find(bgHandle);
                            if (it == m_persistentTrees.end()) return;
                            PersistentTreeSlot& s = it->second;
                            s.pointerState.on_leave();
                            update_local_pointer_phase(s, MotionPointerPhase::Leave, 0.0f, 0.0f);
                            s.isHovered = false;
                            s.tree.set_press_active(false, s.lastAnimEnabled);
                            s.tree.set_hover_active(false, s.pointerPropSet, 0.0f, s.lastAnimEnabled);
                            queue_pointer_event(s.monitorKey, MotionPointerPhase::Leave, 0.0f, 0.0f);
                        });
                    hostUi.AddHandler(wux::UIElement::PointerExitedEvent(),
                        winrt::box_value(slot.exitedHandler), true);

                    slot.canceledHandler = wux::Input::PointerEventHandler(
                        [this, bgHandle = ctx.bgHandle](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                            if (m_stopping.load(std::memory_order_acquire)) return;
                            auto it = m_persistentTrees.find(bgHandle);
                            if (it == m_persistentTrees.end()) return;
                            PersistentTreeSlot& s = it->second;
                            s.pointerState.on_cancel();
                            update_local_pointer_phase(s, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                            s.isHovered = false;
                            s.tree.reset_interaction(s.lastAnimEnabled);
                            queue_pointer_event(s.monitorKey, MotionPointerPhase::Cancel, 0.0f, 0.0f);
                        });
                    hostUi.AddHandler(wux::UIElement::PointerCanceledEvent(),
                        winrt::box_value(slot.canceledHandler), true);

                    slot.pressedHandler = wux::Input::PointerEventHandler(
                        [this, bgHandle = ctx.bgHandle, read_pointer, cancel_pointer](
                            wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const& args) {
                            if (m_stopping.load(std::memory_order_acquire)) return;
                            auto it = m_persistentTrees.find(bgHandle);
                            if (it == m_persistentTrees.end()) return;
                            PersistentTreeSlot& s = it->second;
                            PointerSample pointer{};
                            if (!read_pointer(s, args, pointer)) {
                                cancel_pointer(s);
                                return;
                            }
                            if (!s.pointerState.on_press(pointer.id, pointer.primary,
                                    pointer.right, pointer.middle)) {
                                return;
                            }
                            update_local_pointer_phase(s, MotionPointerPhase::Down, pointer.xPx, pointer.yPx);
                            s.isHovered = true;
                            if (s.hoverEligible) {
                                s.tree.set_press_active(true, s.lastAnimEnabled);
                            }
                            queue_pointer_event(s.monitorKey, MotionPointerPhase::Down, pointer.xPx, pointer.yPx);
                        });
                    hostUi.AddHandler(wux::UIElement::PointerPressedEvent(),
                        winrt::box_value(slot.pressedHandler), true);

                    slot.releasedHandler = wux::Input::PointerEventHandler(
                        [this, bgHandle = ctx.bgHandle, read_pointer, cancel_pointer](
                            wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const& args) {
                            if (m_stopping.load(std::memory_order_acquire)) return;
                            auto it = m_persistentTrees.find(bgHandle);
                            if (it == m_persistentTrees.end()) return;
                            PersistentTreeSlot& s = it->second;
                            PointerSample pointer{};
                            if (!read_pointer(s, args, pointer)) {
                                cancel_pointer(s);
                                return;
                            }
                            if (!s.pointerState.on_release(pointer.id)) return;
                            update_local_pointer_phase(s, MotionPointerPhase::Up, pointer.xPx, pointer.yPx);
                            s.tree.set_press_active(false, s.lastAnimEnabled);
                            queue_pointer_event(s.monitorKey, MotionPointerPhase::Up, pointer.xPx, pointer.yPx);
                        });
                    hostUi.AddHandler(wux::UIElement::PointerReleasedEvent(),
                        winrt::box_value(slot.releasedHandler), true);

                    slot.captureLostHandler = wux::Input::PointerEventHandler(
                        [this, bgHandle = ctx.bgHandle](wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const&) {
                            if (m_stopping.load(std::memory_order_acquire)) return;
                            auto it = m_persistentTrees.find(bgHandle);
                            if (it == m_persistentTrees.end()) return;
                            PersistentTreeSlot& s = it->second;
                            if (s.pointerState.active_pointer_id() == 0u) return;
                            s.pointerState.on_capture_lost();
                            update_local_pointer_phase(s, MotionPointerPhase::CaptureLost, 0.0f, 0.0f);
                            s.isHovered = false;
                            s.tree.reset_interaction(s.lastAnimEnabled);
                            queue_pointer_event(s.monitorKey, MotionPointerPhase::CaptureLost, 0.0f, 0.0f);
                        });
                    hostUi.AddHandler(wux::UIElement::PointerCaptureLostEvent(),
                        winrt::box_value(slot.captureLostHandler), true);

                    slot.movedHandler = wux::Input::PointerEventHandler(
                        [this, bgHandle = ctx.bgHandle, read_pointer, update_fallback, cancel_pointer](
                            wf::IInspectable const&, wux::Input::PointerRoutedEventArgs const& args) {
                            if (m_stopping.load(std::memory_order_acquire)) return;
                            auto it = m_persistentTrees.find(bgHandle);
                            if (it == m_persistentTrees.end()) return;
                            PersistentTreeSlot& s = it->second;
                            PointerSample pointer{};
                            if (!read_pointer(s, args, pointer)) {
                                cancel_pointer(s);
                                return;
                            }
                            if (!s.pointerState.on_move(pointer.id, pointer.primary)) return;
                            update_local_pointer_phase(s, MotionPointerPhase::Move, pointer.xPx, pointer.yPx);
                            s.isHovered = true;
                            update_fallback(s, pointer);
                            queue_pointer_event(s.monitorKey, MotionPointerPhase::Move, pointer.xPx, pointer.yPx);
                        });
                    hostUi.AddHandler(wux::UIElement::PointerMovedEvent(),
                        winrt::box_value(slot.movedHandler), true);
                }
            }
        }
    }

    // Log active render tier / external surface on state transitions
    if (ctx.layoutCommit.accepted) {
        const RenderTier effectiveShowTier = ctx.optApp ? ctx.appReqTier : ctx.prefTier;
        const char* tierName = "T1";
        if (ctx.rootEffectsDisabled) tierName = "Disabled";
        else if (effectiveShowTier == RenderTier::T0_Static) tierName = "T0_Static";
        else if (ctx.useExternalSurface) tierName = "T2_Ext";
        else if (ctx.nativeMicaActive) tierName = "T1_Mica";
        else if (effectiveShowTier == RenderTier::T2_BakedExact) tierName = "T2->T1";
        else if (effectiveShowTier == RenderTier::T3_LiveExact) tierName = "T3->T1";

        const std::string stateKey =
            "m=" + std::to_string(static_cast<uint32_t>(pass.mode)) +
            " tier=" + tierName +
            " hasExt=" + std::to_string(ctx.extSurface ? 1 : 0) +
            " useExt=" + std::to_string(ctx.useExternalSurface ? 1 : 0) +
            " mica=" + std::to_string(ctx.nativeMicaActive ? 1 : 0);
        auto itSt = m_lastStateLogByMonitor.find(ctx.monitorKey);
        if (itSt == m_lastStateLogByMonitor.end() || itSt->second != stateKey) {
            m_lastStateLogByMonitor[ctx.monitorKey] = stateKey;
            queue_tap_log("[STATE] mon=" + std::to_string(ctx.monitorKey) + " " + stateKey);
        }
    }
}

} // namespace roundly::tap::detail
