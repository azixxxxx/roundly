#include "tap_site_internal.h"

namespace roundly::tap::detail {


void RoundlyTapSite::queue_applied_appearance_if_changed(const RoundlyMonitorAppearancePayload& payload) noexcept {
    try {
        const uint32_t monKey = payload.analysis.monitorKey;
        bool shouldWake = false;
        {
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            auto it = m_lastQueuedAppliedByMonitor.find(monKey);
            if (it != m_lastQueuedAppliedByMonitor.end() &&
                it->second.daemonEpoch == payload.daemonEpoch &&
                it->second.serial == payload.serial &&
                it->second.tier == payload.effectiveTier &&
                it->second.flags == payload.flags &&
                it->second.reason == payload.fallbackReason) {
                return;
            }
            m_lastQueuedAppliedByMonitor[monKey] = SentAppliedKey{
                payload.daemonEpoch,
                payload.serial,
                payload.effectiveTier,
                payload.flags,
                payload.fallbackReason
            };
            m_retryAppliedsByMonitor.erase(monKey);
            bool replaced = false;
            for (auto& queued : m_pendingAppliedAppearances) {
                if (queued.analysis.monitorKey == monKey) {
                    queued = payload;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                if (m_pendingAppliedAppearances.size() >= 16) {
                    m_pendingAppliedAppearances.pop_front();
                }
                m_pendingAppliedAppearances.push_back(payload);
            }
            shouldWake = true;
        }
        if (shouldWake && m_sendEvent) {
            SetEvent(m_sendEvent);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::queue_tap_log(const std::string& line) noexcept {
    try {
        {
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            if (m_logQueue.size() >= 256) {
                m_logQueue.pop_front();
            }
            m_logQueue.push_back(line);
        }
        if (m_sendEvent) SetEvent(m_sendEvent);
    } catch (...) {
    }
}

bool tap_debug_log_enabled() noexcept {
    static const bool enabled = []() noexcept {
        wchar_t buf[16]{};
        const DWORD n = GetEnvironmentVariableW(L"ROUNDLY_TAP_DEBUG_LOG", buf, 16);
        if (n == 0u || n >= 16u) return false;
        return buf[0] == L'1' || buf[0] == L't' || buf[0] == L'T' ||
               buf[0] == L'y' || buf[0] == L'Y';
    }();
    return enabled;
}

void RoundlyTapSite::queue_tap_log_debug(const std::string& line) noexcept {
    if (tap_debug_log_enabled()) {
        queue_tap_log(line);
    }
}

void RoundlyTapSite::queue_motion_log(const std::string& line, uint32_t monitorKey) noexcept {
    if (m_motionLogLimiter.allow(monitorKey, GetTickCount64())) {
        queue_tap_log(line);
    }
}

bool RoundlyTapSite::motion_plan_enabled() noexcept {
    std::lock_guard<std::mutex> lock(m_outboundMutex);
    return m_motionChannel.can_send_plan();
}

bool RoundlyTapSite::motion_surface_enabled() noexcept {
    std::lock_guard<std::mutex> lock(m_outboundMutex);
    return m_motionChannel.can_send_surface();
}

void RoundlyTapSite::queue_motion_plan(const RoundlyMotionPlanHeader& header,
                       const std::vector<RoundlyMotionPlanRecord>& records,
                       bool prepareSurface) noexcept {
    try {
        std::vector<uint8_t> bytes = motion_encode_plan(
            header, records.empty() ? nullptr : records.data());
        if (bytes.empty()) return;
        std::lock_guard<std::mutex> lock(m_outboundMutex);
        if (!m_motionChannel.can_send_plan()) return;
        PendingMotionPlan pending{};
        pending.header = header;
        pending.records = records;
        pending.bytes = std::move(bytes);
        pending.prepareSurface = prepareSurface;
        m_pendingMotionPlans[header.monitorKey] = std::move(pending);
        m_retryMotionPlans.erase(header.monitorKey);
        m_surfaceStateQueue.erase_prepare_except(header.monitorKey, header.transitionId);
        if (m_sendEvent) SetEvent(m_sendEvent);
    } catch (...) {
    }
}

void RoundlyTapSite::queue_surface_state(const RoundlySurfaceStatePayload& st) noexcept {
    try {
        if (!is_valid_surface_state(st)) return;
        std::lock_guard<std::mutex> lock(m_outboundMutex);
        if (!m_motionChannel.can_send_surface()) return;
        m_surfaceStateQueue.queue(st);
        if (m_surfaceDrainMode.load(std::memory_order_acquire) && m_surfaceDrainEvent) {
            ResetEvent(m_surfaceDrainEvent);
        }
        if (m_sendEvent) SetEvent(m_sendEvent);
    } catch (...) {
    }
}

bool RoundlyTapSite::daemon_process_available() noexcept {
    try {
        std::lock_guard<std::mutex> lock(m_daemonMutex);
        if (m_daemonPid == 0u) return false;
        if (m_daemonHandle && WaitForSingleObject(m_daemonHandle, 0u) == WAIT_OBJECT_0) return false;
        return true;
    } catch (...) {
        return false;
    }
}

void RoundlyTapSite::signal_surface_drain_if_idle_locked() noexcept {
    if (m_surfaceDrainMode.load(std::memory_order_acquire) &&
        m_surfaceStateQueue.pending_empty() && m_surfaceStateQueue.retry_empty() &&
        m_surfaceStatesInFlight == 0u && m_surfaceDrainEvent) {
        SetEvent(m_surfaceDrainEvent);
    }
}

void RoundlyTapSite::begin_surface_state_drain() noexcept {
    if (!m_surfaceDrainEvent) return;
    ResetEvent(m_surfaceDrainEvent);
    try {
        {
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            m_surfaceDrainMode.store(true, std::memory_order_release);
            m_pendingMotionPlans.clear();
            m_retryMotionPlans.clear();
            m_motionRetryAfterTick = 0u;
            m_surfaceStateQueue.erase_all_prepares();
            m_surfaceStateQueue.promote_retries();
            signal_surface_drain_if_idle_locked();
        }
        if (m_sendEvent) SetEvent(m_sendEvent);
    } catch (...) {
    }
}

void RoundlyTapSite::wait_surface_state_drain(DWORD timeoutMs) noexcept {
    if (m_surfaceDrainEvent) WaitForSingleObject(m_surfaceDrainEvent, timeoutMs);
}

void RoundlyTapSite::release_finished_motion_plans() noexcept {
    try {
        const uint64_t nowQpc = tap_qpc_now();
        std::vector<uint32_t> finished;
        bool anyActive = false;
        bool sourceActive = false;
        auto monitor_needs_ui_tick = [&](uint32_t mon) noexcept {
            bool foundSlot = false;
            for (const auto& [h, slot] : m_persistentTrees) {
                (void)h;
                if (slot.monitorKey != mon) continue;
                foundSlot = true;
                if (slot.tree.blend_active() ||
                    slot.tree.source_switch_phase() == SourceSwitchPhase::Preparing ||
                    !slot.tree.external_visible()) {
                    return true;
                }
            }
            return !foundSlot;
        };
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            for (auto& [mon, smp] : m_motionSamplers) {
                if (!smp.has_plan()) continue;
                if (smp.active(nowQpc)) {
                    if (monitor_needs_ui_tick(mon)) {
                        anyActive = true;
                    }
                } else {
                    finished.push_back(mon);
                }
            }
            for (auto& [mon, sw] : m_sourceSwitchByMonitor) {
                if (source_switch_sample(sw.source, nowQpc, tap_qpc_frequency()).active &&
                    monitor_needs_ui_tick(mon)) {
                    anyActive = true;
                    sourceActive = true;
                }
            }
        }
        for (uint32_t mon : finished) {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            auto it = m_motionSamplers.find(mon);
            if (it != m_motionSamplers.end() && it->second.has_plan() && !it->second.active(nowQpc)) {
                it->second.clear();
            }
        }
        if (sourceActive) {
            schedule_layout_refresh(16);
        } else if (anyActive) {
            schedule_layout_refresh(8);
        }
    } catch (...) {
    }
}

void RoundlyTapSite::clear_local_motion_state() noexcept {
    std::lock_guard<std::mutex> lock(m_motionMutex);
    m_motionSamplers.clear();
    m_sourceSwitchByMonitor.clear();
    m_readySurfaceByMonitor.clear();
    m_surfaceStateByTransitionId.clear();
    m_activeSurfaceStateByMonitor.clear();
    m_lastMotionLayoutByMonitor.clear();
    m_staticSurfacePlanGate.reset();
}

void RoundlyTapSite::release_all_motion_and_clear(bool resetEpoch) noexcept {
    std::vector<RoundlySurfaceStatePayload> toRelease;
    {
        std::lock_guard<std::mutex> lock(m_motionMutex);
        for (const auto& [tid, state] : m_surfaceStateByTransitionId) {
            (void)tid;
            RoundlySurfaceStatePayload released = state;
            released.state = static_cast<uint32_t>(SurfaceStateKind::Released);
            toRelease.push_back(released);
        }
        m_readySurfaceByMonitor.clear();
        m_activeSurfaceStateByMonitor.clear();
        m_surfaceStateByTransitionId.clear();
        m_motionSamplers.clear();
        m_sourceSwitchByMonitor.clear();
        m_lastMotionLayoutByMonitor.clear();
    }
    for (const auto& st : toRelease) {
        queue_surface_state(st);
    }
    m_lastMotionSigByMonitor.clear();
    m_staticSurfacePlanGate.reset();
    if (resetEpoch) {
        std::lock_guard<std::mutex> lock(m_motionMutex);
        m_motionPlanState.new_epoch();
    }
}

void RoundlyTapSite::queue_pointer_event(uint32_t monitorKey, MotionPointerPhase phase, float xPx, float yPx) noexcept {
    try {
        if (monitorKey == 0u) return;
        uint32_t epoch = 1u;
        uint32_t generation = 1u;
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            epoch = m_motionPlanState.epoch();
            const uint32_t gen = m_motionPlanState.generation_for(monitorKey);
            generation = (gen == 0u) ? 1u : gen;
        }
        RoundlyMotionPointerPayload p{};
        p.monitorKey = monitorKey;
        p.epoch = epoch;
        p.generation = generation;
        p.phase = static_cast<uint32_t>(phase);
        p.xPx = xPx;
        p.yPx = yPx;
        p.qpc = tap_qpc_now();
        if (!is_valid_motion_pointer(p)) return;
        bool wake = false;
        {
            std::lock_guard<std::mutex> lock(m_outboundMutex);
            if (!m_motionChannel.can_send_pointer()) return;
            wake = m_pointerMailbox.post(p);
            if (wake) m_pointerMonitors.insert(monitorKey);
        }
        if (wake && m_sendEvent) SetEvent(m_sendEvent);
    } catch (...) {
    }
}

bool RoundlyTapSite::surface_handoff_pending(uint32_t monitorKey) noexcept {
    bool hasBoundSurface = false;
    {
        std::lock_guard<std::mutex> lock(m_surfaceMutex);
        if (m_pendingSurfacesByMonitor.find(monitorKey) != m_pendingSurfacesByMonitor.end()) {
            return true;
        }
        auto bound = m_boundSurfacesByMonitor.find(monitorKey);
        hasBoundSurface = (bound != m_boundSurfacesByMonitor.end() && bound->second);
    }
    std::lock_guard<std::mutex> lock(m_motionMutex);
    auto source = m_sourceSwitchByMonitor.find(monitorKey);
    if (source != m_sourceSwitchByMonitor.end() &&
        source->second.source.phase == SourceSwitchPhase::Preparing &&
        source->second.source.generation == m_motionPlanState.generation_for(monitorKey)) {
        return true;
    }
    if (hasBoundSurface) return false;
    auto ready = m_readySurfaceByMonitor.find(monitorKey);
    if (ready == m_readySurfaceByMonitor.end() || source == m_sourceSwitchByMonitor.end()) {
        return false;
    }
    const auto& st = ready->second.state;
    const auto& sw = source->second.source;
    const auto bindingIt = m_surfaceBindingByMonitor.find(monitorKey);
    const bool bindingReady = bindingIt != m_surfaceBindingByMonitor.end() &&
        tap_ready_binding_usable(bindingIt->second, ready->second,
            m_motionPlanState.epoch(), sw.phase == SourceSwitchPhase::Failed);
    return bindingReady && st.transitionId == sw.transitionId && st.epoch == sw.epoch &&
        st.generation == sw.generation &&
        st.generation == m_motionPlanState.generation_for(monitorKey) &&
        (sw.phase == SourceSwitchPhase::Ready ||
         sw.phase == SourceSwitchPhase::Blending ||
         sw.phase == SourceSwitchPhase::Settled);
}

std::vector<TapMotionElement> RoundlyTapSite::build_ready_motion_elements(
    uint64_t rootH,
    const std::vector<MeasuredElement>& elements,
    const std::unordered_set<uint64_t>& readyTokens) {
    std::vector<TapMotionElement> readyElements;
    readyElements.reserve(elements.size());
    for (const auto& me : elements) {
        if (me.handle == 0) continue;
        const auto* rec = m_animGeometry.find(rootH, me.handle);
        if (!rec || !rec->present || readyTokens.find(rec->token) == readyTokens.end()) continue;
        const uint32_t role = motion_role_for_element_kind(me.kind);
        if (role == 0u || role >= static_cast<uint32_t>(MotionRole::Count)) continue;
        const anim_sync::RectF to{ me.x, me.y, me.w, me.h };
        if (!motion_rect_valid_for_plan(to)) continue;
        TapMotionElement element{};
        element.token = rec->token;
        element.role = role;
        element.to = to;
        readyElements.push_back(element);
    }
    return readyElements;
}

bool RoundlyTapSite::clear_departed_external_source_ui(uint32_t monitorKey) noexcept {
    try {
        for (const auto& [handle, slot] : m_persistentTrees) {
            (void)handle;
            if (slot.monitorKey != monitorKey) continue;
            if (slot.tree.active_source() == T1SourceKind::External ||
                slot.tree.external_visible() || slot.tree.blend_active() ||
                slot.tree.source_switch_active()) {
                return false;
            }
        }
        std::lock_guard<std::mutex> lock(m_motionMutex);
        m_readySurfaceByMonitor.erase(monitorKey);
        auto sourceIt = m_sourceSwitchByMonitor.find(monitorKey);
        if (sourceIt != m_sourceSwitchByMonitor.end()) {
            sourceIt->second.depart_to_t1();
        }
        return true;
    } catch (...) {
        return false;
    }
}

void RoundlyTapSite::maybe_emit_motion_plan(
    uint32_t monitorKey,
    uint64_t rootH,
    uint64_t animTid,
    bool animNewTransition,
    const RoundlyLayoutFrame& layoutFrame,
    const std::vector<MeasuredElement>& elements,
    const std::unordered_set<uint64_t>& readyTokens,
    bool docked,
    bool surfaceRequested,
    bool prepareSurface,
    MotionProfile motionProfile,
    bool staticAppearance) noexcept {
    try {
        // P2-3: T0_Static (Solid/Clear) and Instant profiles never accept animated
        // MotionPlans; clear any pending/retry plans instead of causing reject storms.
        if (motionProfile == MotionProfile::Instant || staticAppearance) {
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                m_pendingMotionPlans.erase(monitorKey);
                m_retryMotionPlans.erase(monitorKey);
            }
            m_lastMotionSigByMonitor.erase(monitorKey);
            {
                std::lock_guard<std::mutex> lock(m_motionMutex);
                m_motionSamplers.erase(monitorKey);
            }
            return;
        }
        if (m_motionPlanResync.exchange(false, std::memory_order_acq_rel)) {
            m_lastMotionSigByMonitor.clear();
            m_lastMotionLayoutByMonitor.clear();
        }
        const bool sendPlan = motion_plan_enabled();
        if (!sendPlan) {
            bool requestRetry = false;
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                if (m_motionChannel.can_retry(GetTickCount64())) {
                    m_needMotionCaps = true;
                    requestRetry = true;
                }
            }
            if (requestRetry && m_sendEvent) SetEvent(m_sendEvent);
            // Local T1 motion must work even when the daemon has no motion
            // channel. Never arm a legacy surface handoff in this case.
            prepareSurface = false;
        }
        if (!surfaceRequested) {
            clear_departed_external_source_ui(monitorKey);
        }
        if (prepareSurface && surface_handoff_pending(monitorKey)) {
            return;
        }
        const std::vector<TapMotionElement> readyElements = build_ready_motion_elements(
            rootH, elements, readyTokens);
        const TapLayoutSnapshot current = make_tap_layout_snapshot(
            layoutFrame, readyElements, monitorKey, docked);
        auto previousIt = m_lastMotionLayoutByMonitor.find(monitorKey);
        const TapLayoutSnapshot* previous = (previousIt == m_lastMotionLayoutByMonitor.end())
            ? nullptr : &previousIt->second;
        if (!tap_should_emit_layout_motion_plan(previous, current, animNewTransition)) {
            return;
        }
        // Cold-start readiness (first plan or external surface not yet settled) keeps
        // static geometry. Once T2 is settled the plan morphs smoothly on GPU.
        bool externalSettled = !prepareSurface;
        if (prepareSurface) {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            const auto swIt = m_sourceSwitchByMonitor.find(monitorKey);
            externalSettled = swIt != m_sourceSwitchByMonitor.end() &&
                swIt->second.source.phase == SourceSwitchPhase::Settled;
        }
        const bool staticExternalGeometry = (previous == nullptr) || !externalSettled;
        const std::vector<RoundlyMotionPlanRecord> records = build_tap_layout_motion_records(
            previous, current, monitorKey, staticExternalGeometry);
        m_lastMotionLayoutByMonitor[monitorKey] = current;
        if (records.empty()) {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            m_motionSamplers.erase(monitorKey);
            m_lastMotionSigByMonitor.erase(monitorKey);
            return;
        }
        const uint64_t sig = motion_plan_records_signature(records);
        auto lastSigIt = m_lastMotionSigByMonitor.find(monitorKey);
        const bool sigChanged = (lastSigIt == m_lastMotionSigByMonitor.end()) || (lastSigIt->second != sig);
        // P2-3: skip a no-op MotionPlan (all from == to, no appear/remove) when a settled
        // plan for the same geometry was already sent.
        const bool staticNoop = motion_plan_records_are_static_noop(records);
        if (staticNoop && !sigChanged) return;
        if (!animNewTransition && !sigChanged) return;
        uint64_t transitionId = animNewTransition ? animTid : 0ull;
        uint64_t lastTid = 0ull;
        uint64_t lastStartQpc = 0ull;
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            lastTid = m_motionPlanState.last_transition_for(monitorKey);
            lastStartQpc = m_motionPlanState.last_start_qpc_for(monitorKey);
        }
        if (transitionId == 0ull || transitionId == lastTid) {
            transitionId = next_anim_transition_id();
        }
        const uint64_t startQpc = tap_qpc_now();
        const uint64_t qpcHz = tap_qpc_frequency();
        uint32_t planDurationMs = kFluidIslandMs;
        if (motionProfile == MotionProfile::Instant) {
            planDurationMs = kMotionPlanDurationMinMs;
        } else if (motionProfile == MotionProfile::Calm) {
            planDurationMs = motion_calm_plan_duration_ms(lastStartQpc, startQpc, qpcHz);
        }
        RoundlyMotionPlanHeader header{};
        std::vector<RoundlyMotionPlanRecord> built;
        bool builtOk = false;
        uint64_t planDeadlineQpc = 0u;
        const uint32_t planFlags = motion_profile_plan_flags(motionProfile);
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            builtOk = m_motionPlanState.build_plan(
                monitorKey, transitionId, planDurationMs, startQpc, records, header, built,
                planFlags);
            if (builtOk) {
                auto& sampler = m_motionSamplers[monitorKey];
                sampler.submit_native(header, built.data(), startQpc, qpcHz);
                planDeadlineQpc = sampler.next_deadline_qpc();
                if (prepareSurface) {
                    const auto bindingIt = m_surfaceBindingByMonitor.find(monitorKey);
                    const uint64_t serial = bindingIt != m_surfaceBindingByMonitor.end()
                        ? bindingIt->second.serial() : 0u;
                    auto activeIt = m_activeSurfaceStateByMonitor.find(monitorKey);
                    auto readyIt = m_readySurfaceByMonitor.find(monitorKey);
                    if (readyIt != m_readySurfaceByMonitor.end()) {
                        const bool sameEpochAndBinding =
                            readyIt->second.state.epoch == header.epoch &&
                            readyIt->second.bindingSerial == serial;
                        const bool matchesActive =
                            activeIt != m_activeSurfaceStateByMonitor.end() &&
                            activeIt->second.transitionId == readyIt->second.state.transitionId;
                        if (!sameEpochAndBinding && !matchesActive) {
                            m_readySurfaceByMonitor.erase(readyIt);
                        }
                    }
                    m_sourceSwitchByMonitor[monitorKey].begin_external(
                        monitorKey, header.epoch, header.generation, header.transitionId,
                        startQpc, serial);
                } else {
                    m_sourceSwitchByMonitor.erase(monitorKey);
                    if (!surfaceRequested) {
                        m_readySurfaceByMonitor.erase(monitorKey);
                    }
                }
            }
        }
        if (!builtOk) return;
        m_lastMotionSigByMonitor[monitorKey] = sig;
        if (sendPlan) queue_motion_plan(header, built, prepareSurface);
        uint32_t refreshDelayMs = planDurationMs + 48u;
        if (planDeadlineQpc > startQpc) {
            const uint64_t deltaMs = (planDeadlineQpc - startQpc) * 1000ull / (qpcHz != 0u ? qpcHz : 1ull);
            refreshDelayMs = static_cast<uint32_t>((std::min)(deltaMs + 16ull, 600ull));
            if (refreshDelayMs < 8u) refreshDelayMs = 8u;
        } else {
            refreshDelayMs = 8u;
        }
        schedule_layout_refresh(refreshDelayMs);
    } catch (...) {
    }
}

void RoundlyTapSite::maybe_emit_static_surface_plan(
    uint32_t monitorKey,
    const RoundlyLayoutFrame& layoutFrame) noexcept {
    try {
        if (!motion_plan_enabled() || !motion_surface_enabled() ||
            monitorKey == 0u || layoutFrame.shapeCount == 0u) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            const auto it = m_sourceSwitchByMonitor.find(monitorKey);
            if (it != m_sourceSwitchByMonitor.end() && it->second.blocks_static_plan()) {
                return;
            }
        }
        const auto records = build_tap_static_surface_records(layoutFrame, monitorKey);
        if (records.empty()) return;
        const uint64_t layoutSignature = motion_plan_records_signature(records);
        const uint64_t transitionId = next_anim_transition_id();
        const uint64_t startQpc = tap_qpc_now();
        RoundlyMotionPlanHeader header{};
        std::vector<RoundlyMotionPlanRecord> built;
        {
            std::lock_guard<std::mutex> lock(m_motionMutex);
            const auto it = m_sourceSwitchByMonitor.find(monitorKey);
            if (it != m_sourceSwitchByMonitor.end() && it->second.blocks_static_plan()) {
                return;
            }
            auto ready = m_readySurfaceByMonitor.find(monitorKey);
            const bool readyPending = ready != m_readySurfaceByMonitor.end() &&
                ready->second.state.generation == m_motionPlanState.generation_for(monitorKey);
            if (!m_staticSurfacePlanGate.should_attempt(
                    monitorKey, layoutSignature, GetTickCount64(), readyPending)) {
                return;
            }
            if (!m_motionPlanState.build_plan(
                    monitorKey, transitionId, kTapStaticSurfacePlanDurationMs,
                    startQpc, records, header, built)) {
                return;
            }
            m_motionSamplers[monitorKey].submit_native(
                header, built.data(), startQpc, tap_qpc_frequency());
            const auto bindingIt = m_surfaceBindingByMonitor.find(monitorKey);
            const uint64_t serial = bindingIt != m_surfaceBindingByMonitor.end()
                ? bindingIt->second.serial() : 0u;
            m_sourceSwitchByMonitor[monitorKey].begin_external(
                monitorKey, header.epoch, header.generation, header.transitionId,
                startQpc, serial);
        }
        queue_motion_plan(header, built, true);
        queue_motion_log("[MOTION] Static surface plan mon=" + std::to_string(monitorKey) +
            " epoch=" + std::to_string(header.epoch) +
            " gen=" + std::to_string(header.generation) +
            " tid=" + std::to_string(header.transitionId) +
            " shapes=" + std::to_string(header.count), monitorKey);
        schedule_layout_refresh(kTapStaticSurfacePlanDurationMs +
            roundly::kMotionSourcePrepareTimeoutMs + 48u);
    } catch (...) {
    }
}

bool RoundlyTapSite::queue_role_health_if_changed_locked(RoundlyRoleHealthPayload& outHealth, bool forceQueue) noexcept {
    try {
        outHealth = SelectorEngine::compute_role_health(m_roleHandles, m_treeIndex.size(), m_selectorProfile);
        std::lock_guard<std::mutex> olock(m_outboundMutex);
        const bool changed = forceQueue ||
            !m_hasReportedRoleHealth ||
            outHealth.foundRoleMask != m_lastReportedRoleMask ||
            outHealth.observationOnly != m_lastReportedObservationOnly ||
            outHealth.stylingAllowed != m_lastReportedStylingAllowed ||
            std::strncmp(outHealth.profileId, m_lastReportedProfileId, sizeof(outHealth.profileId)) != 0;
        if (!changed) {
            return false;
        }
        m_pendingRoleHealth = outHealth;
        m_hasPendingRoleHealth = true;
        m_hasReportedRoleHealth = true;
        m_lastReportedRoleMask = outHealth.foundRoleMask;
        m_lastReportedObservationOnly = outHealth.observationOnly;
        m_lastReportedStylingAllowed = outHealth.stylingAllowed;
        std::memcpy(m_lastReportedProfileId, outHealth.profileId, sizeof(m_lastReportedProfileId));
        return true;
    } catch (...) {
        return false;
    }
}

uint64_t RoundlyTapSite::ensure_anim_transition_id(
    uint32_t monitorKey, uint32_t configRev, uint32_t mode, uint64_t treeGen, uint32_t dpi) noexcept {
    try {
        const AnimTransitionKey key{ configRev, mode, dpi, treeGen };
        auto it = m_animTransitionKeyByMonitor.find(monitorKey);
        const bool changed = (it == m_animTransitionKeyByMonitor.end()) ||
            it->second.rev != key.rev || it->second.mode != key.mode ||
            it->second.dpi != key.dpi || it->second.treeGen != key.treeGen;
        if (changed) {
            m_animTransitionKeyByMonitor[monitorKey] = key;
            m_animTransitionIdByMonitor[monitorKey] = next_anim_transition_id();
        }
        return m_animTransitionIdByMonitor[monitorKey];
    } catch (...) {
        return 0;
    }
}

void RoundlyTapSite::flush_transition_trace_log() noexcept {
    try {
        // P2-1: [TRACE] ring flushes are Debug-level diagnostics; keep Info logs clean.
        if (!tap_debug_log_enabled()) {
            return;
        }
        const std::string tail = roundly::transition_trace().format_tail(64);
        size_t pos = 0;
        while (pos < tail.size()) {
            const size_t nl = tail.find('\n', pos);
            const size_t end = (nl == std::string::npos) ? tail.size() : nl;
            if (end > pos) {
                queue_tap_log(tail.substr(pos, end - pos));
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
    } catch (...) {
    }
}

void RoundlyTapSite::reset_anim_sync_state() noexcept {
    try {
        m_animGeometry.invalidate_all();
        m_slotPresenceByHandle.clear();
        m_animRevealByToken.clear();
        m_animTransitionKeyByMonitor.clear();
        m_animTransitionIdByMonitor.clear();
        m_layoutCommitGates.clear();
        m_lastValidLayoutByMonitor.clear();
        {
            std::lock_guard<std::mutex> olock(m_outboundMutex);
            m_traceMetaByMonitor.clear();
        }
    } catch (...) {
    }
}

void RoundlyTapSite::update_local_pointer_phase(
    PersistentTreeSlot& slot,
    MotionPointerPhase phase,
    float xPx,
    float yPx) noexcept {
    try {
        if (!slot.hoverEligible || slot.tree.external_visible()) return;
        const uint64_t nowQpc = tap_qpc_now();
        const bool handled = tap_update_local_pointer_phase(
            slot.localPointerState,
            slot.hoverEligible,
            slot.lastAnimEnabled,
            phase,
            xPx,
            yPx,
            nowQpc,
            tap_qpc_frequency(),
            slot.localTargets.data(),
            slot.localTargets.size());
        if (handled) schedule_layout_refresh(8);
    } catch (...) {
    }
}

} // namespace roundly::tap::detail
