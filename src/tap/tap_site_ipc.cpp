#include "tap_site_internal.h"

namespace roundly::tap::detail {

namespace {

bool ov_wait_io(HANDLE h, OVERLAPPED& ov, HANDLE stopEvent, DWORD& outBytes, DWORD timeoutMs = INFINITE, ULONGLONG deadline = 0) noexcept {
    if (deadline == 0) {
        const ULONGLONG now = GetTickCount64();
        deadline = (timeoutMs == INFINITE) ? (now + 5000ull) : (now + timeoutMs);
    }
    return ipc_wait_overlapped_io(h, ov, deadline, stopEvent, outBytes);
}

bool ov_read_exact(HANDLE h, void* dst, uint32_t bytes, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0, HANDLE yieldEvent = nullptr) noexcept {
    if (deadline == 0) deadline = GetTickCount64() + 5000ull;
    auto* out = static_cast<uint8_t*>(dst);
    uint32_t total = 0;
    while (total < bytes) {
        if (yieldEvent && total == 0 && WaitForSingleObject(yieldEvent, 0) == WAIT_OBJECT_0) {
            DWORD avail = 0;
            if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
                return false;
            }
        }
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD rd = 0;
        BOOL ok = ReadFile(h, out + total, bytes - total, &rd, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            if (yieldEvent && total == 0) {
                const ULONGLONG now = GetTickCount64();
                if (deadline <= now) {
                    CancelIoEx(h, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(h, &ov, &dummy, TRUE);
                    return false;
                }
                const ULONGLONG rem = deadline - now;
                const DWORD waitMs = (rem > 0xFFFFFFFFull) ? INFINITE : static_cast<DWORD>(rem);
                HANDLE waits[3] = { ioEvent, stopEvent, yieldEvent };
                const DWORD count = stopEvent ? 3u : 2u;
                if (!stopEvent) waits[1] = yieldEvent;
                const DWORD w = WaitForMultipleObjects(count, waits, FALSE, waitMs);
                if (w == WAIT_OBJECT_0) {
                    if (!GetOverlappedResult(h, &ov, &rd, FALSE)) return false;
                } else {
                    CancelIoEx(h, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(h, &ov, &dummy, TRUE);
                    return false;
                }
            } else if (!ov_wait_io(h, ov, stopEvent, rd, 5000, deadline)) {
                return false;
            }
        }
        if (rd == 0) return false;
        total += rd;
    }
    return true;
}

bool ov_write_exact(HANDLE h, const void* src, uint32_t bytes, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0) noexcept {
    if (deadline == 0) deadline = GetTickCount64() + 5000ull;
    const auto* in = static_cast<const uint8_t*>(src);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD wr = 0;
        BOOL ok = WriteFile(h, in + total, bytes - total, &wr, &ov);
        if (!ok) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            if (!ov_wait_io(h, ov, stopEvent, wr, 5000, deadline)) return false;
        }
        if (wr == 0) return false;
        total += wr;
    }
    return true;
}

bool ov_recv_msg(HANDLE h, RoundlyIpcHeader& hdr, std::vector<uint8_t>& payload, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0, HANDLE yieldEvent = nullptr) noexcept {
    if (deadline == 0) deadline = GetTickCount64() + 5000ull;
    if (!ov_read_exact(h, &hdr, sizeof(hdr), stopEvent, ioEvent, deadline, yieldEvent)) return false;
    const bool allowAnyVersion = is_version_agnostic_control_msg(hdr.type);
    if (hdr.magic != kIpcMagic ||
        (!allowAnyVersion && hdr.version != kProtocolVersion) ||
        hdr.payloadSize > kMaxIpcPayloadBytes) {
        return false;
    }
    try {
        payload.resize(hdr.payloadSize);
    } catch (...) {
        return false;
    }
    if (hdr.payloadSize > 0 && !ov_read_exact(h, payload.data(), hdr.payloadSize, stopEvent, ioEvent, deadline)) {
        return false;
    }
    return true;
}

bool ov_send_msg(HANDLE h, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize, HANDLE stopEvent, HANDLE ioEvent, ULONGLONG deadline = 0) noexcept {
    if (payloadSize > kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    RoundlyIpcHeader hdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    if (!ov_write_exact(h, &hdr, sizeof(hdr), stopEvent, ioEvent, deadline)) return false;
    if (payloadSize > 0 && !ov_write_exact(h, payload, payloadSize, stopEvent, ioEvent, deadline)) return false;
    return true;
}

// Persistent outbound pipe handle owned by outbound_client_main() for its lifetime.
// Eliminates per-message CreateFileW / CreateEventW / CloseHandle overhead on high-rate
// MotionPointer / LayoutUpdate traffic and reconnects automatically on broken pipe.
struct TapPersistentDaemonPipe {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE ioEvent = nullptr;
    std::wstring pipeName;
    DWORD verifiedServerPid = 0;

    ~TapPersistentDaemonPipe() noexcept { close(); }

    void close() noexcept {
        if (pipe != INVALID_HANDLE_VALUE && pipe != nullptr) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        if (ioEvent) {
            CloseHandle(ioEvent);
            ioEvent = nullptr;
        }
        pipeName.clear();
        verifiedServerPid = 0;
    }

    bool is_healthy_for(const std::wstring& targetPipe, DWORD expectedPid) noexcept {
        if (pipe == INVALID_HANDLE_VALUE || pipe == nullptr || !ioEvent) return false;
        if (verifiedServerPid != expectedPid || pipeName != targetPipe) return false;
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr) || avail != 0) {
            return false;
        }
        return true;
    }
};

thread_local TapPersistentDaemonPipe* g_tlsOutboundDaemonPipe = nullptr;

struct ScopedTlsDaemonPipe {
    TapPersistentDaemonPipe pipe;
    TapPersistentDaemonPipe* prev = nullptr;
    ScopedTlsDaemonPipe() noexcept {
        prev = g_tlsOutboundDaemonPipe;
        g_tlsOutboundDaemonPipe = &pipe;
    }
    ~ScopedTlsDaemonPipe() noexcept {
        pipe.close();
        g_tlsOutboundDaemonPipe = prev;
    }
    ScopedTlsDaemonPipe(const ScopedTlsDaemonPipe&) = delete;
    ScopedTlsDaemonPipe& operator=(const ScopedTlsDaemonPipe&) = delete;
};

struct MonitorPlanGenWatermark {
    uint32_t epoch = 0u;
    uint32_t maxQueuedGen = 0u;
    uint32_t maxAckedGen = 0u;

    void note_queued(uint32_t ep, uint32_t gen) noexcept {
        if (ep > epoch) {
            epoch = ep;
            maxQueuedGen = gen;
            maxAckedGen = 0u;
        } else if (ep == epoch && gen > maxQueuedGen) {
            maxQueuedGen = gen;
        }
    }

    void note_acked(uint32_t ep, uint32_t gen) noexcept {
        if (ep > epoch) {
            epoch = ep;
            maxQueuedGen = gen;
            maxAckedGen = gen;
        } else if (ep == epoch) {
            if (gen > maxAckedGen) maxAckedGen = gen;
            if (gen > maxQueuedGen) maxQueuedGen = gen;
        }
    }

    bool is_stale_for_retry(uint32_t ep, uint32_t gen) const noexcept {
        if (epoch == 0u) return false;
        if (ep < epoch) return true;
        if (ep > epoch) return false;
        return gen <= maxAckedGen || gen < maxQueuedGen;
    }
};

} // namespace


void RoundlyTapSite::inbound_server_main() noexcept {
    try {
        CurrentUserSecurityAttributes secAttrs;
        if (!secAttrs.init()) return;

        HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ioEvent) return;

        std::wstring tapPipeName;
        {
            std::lock_guard<std::mutex> lock(m_comMutex);
            tapPipeName = m_tapPipeName.empty() ? std::wstring(roundly::kTapPipeName) : m_tapPipeName;
        }

        struct TapListenSlot {
            HANDLE pipe = INVALID_HANDLE_VALUE;
            HANDLE connectEvent = nullptr;
            std::unique_ptr<OVERLAPPED> ov;
            bool immediate = false;
            bool pendingConnect = false;

            ~TapListenSlot() noexcept { close_safe(); }

            void swap_with(TapListenSlot& other) noexcept {
                std::swap(pipe, other.pipe);
                std::swap(connectEvent, other.connectEvent);
                std::swap(ov, other.ov);
                std::swap(immediate, other.immediate);
                std::swap(pendingConnect, other.pendingConnect);
            }

            void close_safe() noexcept {
                if (pipe != INVALID_HANDLE_VALUE) {
                    if (pendingConnect && ov) {
                        CancelIoEx(pipe, ov.get());
                        DWORD dummy = 0;
                        GetOverlappedResult(pipe, ov.get(), &dummy, TRUE);
                    }
                    CloseHandle(pipe);
                    pipe = INVALID_HANDLE_VALUE;
                }
                ov.reset();
                immediate = false;
                pendingConnect = false;
                if (connectEvent) {
                    CloseHandle(connectEvent);
                    connectEvent = nullptr;
                }
            }
        };

        auto make_pipe = [&](bool firstInstance) -> HANDLE {
            const DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                (firstInstance ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0u);
            return CreateNamedPipeW(
                tapPipeName.c_str(),
                openMode,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                PIPE_UNLIMITED_INSTANCES,
                65536,
                65536,
                0,
                &secAttrs.sa);
        };

        auto arm_slot = [&](TapListenSlot& slot, bool firstInstance) -> bool {
            if (slot.pipe != INVALID_HANDLE_VALUE) {
                if (slot.pendingConnect && slot.ov) {
                    CancelIoEx(slot.pipe, slot.ov.get());
                    DWORD dummy = 0;
                    GetOverlappedResult(slot.pipe, slot.ov.get(), &dummy, TRUE);
                }
                CloseHandle(slot.pipe);
                slot.pipe = INVALID_HANDLE_VALUE;
            }
            slot.ov.reset();
            slot.immediate = false;
            slot.pendingConnect = false;
            if (!slot.connectEvent) {
                slot.connectEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                if (!slot.connectEvent) return false;
            }
            ResetEvent(slot.connectEvent);

            HANDLE p = make_pipe(firstInstance);
            if (p == INVALID_HANDLE_VALUE) return false;
            auto ovPtr = std::make_unique<OVERLAPPED>();
            ovPtr->hEvent = slot.connectEvent;
            slot.pipe = p;
            slot.ov = std::move(ovPtr);

            if (ConnectNamedPipe(slot.pipe, slot.ov.get())) {
                slot.immediate = true;
                SetEvent(slot.connectEvent);
                return true;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                slot.immediate = true;
                SetEvent(slot.connectEvent);
                return true;
            }
            if (err == ERROR_IO_PENDING) {
                slot.pendingConnect = true;
                return true;
            }
            CloseHandle(slot.pipe);
            slot.pipe = INVALID_HANDLE_VALUE;
            slot.ov.reset();
            return false;
        };

        TapListenSlot curSlot;
        TapListenSlot nextSlot;
        bool initialArmed = false;
        for (int retry = 0; retry < 20 && !m_stopping.load(std::memory_order_acquire); ++retry) {
            if (arm_slot(curSlot, true)) {
                initialArmed = true;
                break;
            }
            const DWORD armErr = GetLastError();
            if (armErr != ERROR_ACCESS_DENIED && armErr != ERROR_PIPE_BUSY) {
                break;
            }
            if (WaitForSingleObject(m_stopEvent, 100) == WAIT_OBJECT_0) {
                break;
            }
        }
        if (!initialArmed) {
            CloseHandle(ioEvent);
            return;
        }

        while (!m_stopping.load(std::memory_order_acquire)) {
            if (curSlot.pipe == INVALID_HANDLE_VALUE) {
                if (!arm_slot(curSlot, false)) {
                    if (WaitForSingleObject(m_stopEvent, 200) == WAIT_OBJECT_0) break;
                    continue;
                }
            }

            BOOL connected = curSlot.immediate ? TRUE : FALSE;
            if (!connected && curSlot.pendingConnect) {
                HANDLE waits[2] = { m_stopEvent, curSlot.connectEvent };
                DWORD wres = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wres == WAIT_OBJECT_0) {
                    CancelIoEx(curSlot.pipe, curSlot.ov.get());
                    DWORD dummy = 0;
                    GetOverlappedResult(curSlot.pipe, curSlot.ov.get(), &dummy, TRUE);
                    curSlot.pendingConnect = false;
                    break;
                }
                DWORD dummy = 0;
                connected = GetOverlappedResult(curSlot.pipe, curSlot.ov.get(), &dummy, FALSE);
                curSlot.pendingConnect = false;
            }

            if (connected) {
                // Pre-arm next listening instance before servicing current client.
                arm_slot(nextSlot, false);
                DWORD clientPid = 0;
                const bool clientOk = ipc_verify_client_same_user_and_session(curSlot.pipe, &clientPid);
                if (!clientOk) {
                    ov_send_msg(curSlot.pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent, GetTickCount64() + 500ull);
                } else {
                    uint32_t handledCount = 0u;
                    while (!m_stopping.load(std::memory_order_acquire)) {
                        RoundlyIpcHeader hdr{};
                        std::vector<uint8_t> payload;
                        const ULONGLONG recvDeadline = GetTickCount64() + (handledCount == 0u ? 3000ull : 1000ull);
                        HANDLE yieldEvt = (handledCount > 0u) ? nextSlot.connectEvent : nullptr;
                        if (!ov_recv_msg(curSlot.pipe, hdr, payload, m_stopEvent, ioEvent, recvDeadline, yieldEvt)) {
                            break;
                        }
                        ++handledCount;
                        handle_ipc_message(curSlot.pipe, hdr, payload, ioEvent, clientPid);
                        if (hdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Detach)) {
                            break;
                        }
                    }
                }
                ipc_flush_pipe_bounded(curSlot.pipe, m_stopEvent, kIpcFlushTimeoutMs);
                CloseHandle(curSlot.pipe);
                curSlot.pipe = INVALID_HANDLE_VALUE;
                curSlot.ov.reset();
                curSlot.immediate = false;
                curSlot.pendingConnect = false;
                curSlot.swap_with(nextSlot);
            } else {
                CloseHandle(curSlot.pipe);
                curSlot.pipe = INVALID_HANDLE_VALUE;
                curSlot.ov.reset();
                curSlot.immediate = false;
                curSlot.pendingConnect = false;
            }
        }

        curSlot.close_safe();
        nextSlot.close_safe();
        CloseHandle(ioEvent);
    } catch (...) {
    }
}

RoundlyTapSite::TapSendOutcome RoundlyTapSite::send_one_daemon_request(const std::wstring& pipeName, RoundlyIpcMsgType type, const void* payload, uint32_t payloadSize, std::vector<uint8_t>* outError, std::vector<uint8_t>* outPayload) noexcept {
    DWORD expectedDaemonPid = 0;
    {
        std::lock_guard<std::mutex> lock(m_daemonMutex);
        expectedDaemonPid = m_daemonPid;
    }
    if (expectedDaemonPid == 0) {
        if (g_tlsOutboundDaemonPipe) g_tlsOutboundDaemonPipe->close();
        return TapSendOutcome::TransportError;
    }
    const ULONGLONG deadline = GetTickCount64() + 300ull;

    auto open_verified = [&](HANDLE& outPipe, HANDLE& outEvent) noexcept -> bool {
        outPipe = INVALID_HANDLE_VALUE;
        outEvent = nullptr;
        while (true) {
            if (m_stopping.load(std::memory_order_acquire)) return false;
            if (m_stopEvent && WaitForSingleObject(m_stopEvent, 0) == WAIT_OBJECT_0) {
                return false;
            }
            HANDLE p = CreateFileW(
                pipeName.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0,
                nullptr,
                OPEN_EXISTING,
                kIpcClientCreateFileFlags,
                nullptr);
            if (p != INVALID_HANDLE_VALUE) {
                DWORD serverPid = 0;
                if (!ipc_get_named_pipe_server_pid(p, serverPid) ||
                    serverPid != expectedDaemonPid ||
                    !ipc_process_same_user_and_session(serverPid)) {
                    CloseHandle(p);
                    return false;
                }
                HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                if (!ev) {
                    CloseHandle(p);
                    return false;
                }
                outPipe = p;
                outEvent = ev;
                return true;
            }
            const DWORD err = GetLastError();
            if (err != ERROR_PIPE_BUSY) return false;
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            DWORD rem = static_cast<DWORD>(deadline - now);
            if (rem > 100u) rem = 100u;
            WaitNamedPipeW(pipeName.c_str(), rem);
        }
    };

    auto try_roundtrip = [&](HANDLE p, HANDLE ev, RoundlyIpcHeader& respHdr, std::vector<uint8_t>& respPayload) noexcept -> bool {
        respPayload.clear();
        const bool sent = ipc_send_message_overlapped(p, type, payload, payloadSize, ev, deadline, m_stopEvent);
        return sent && ipc_recv_message_overlapped(p, respHdr, respPayload, ev, deadline, m_stopEvent);
    };

    RoundlyIpcHeader respHdr{};
    std::vector<uint8_t> respPayload;
    bool received = false;

    if (TapPersistentDaemonPipe* persistent = g_tlsOutboundDaemonPipe) {
        // Fast path: reuse persistent outbound pipe handle when healthy.
        if (persistent->is_healthy_for(pipeName, expectedDaemonPid)) {
            received = try_roundtrip(persistent->pipe, persistent->ioEvent, respHdr, respPayload);
            if (!received) {
                persistent->close();
            }
        } else if (persistent->pipe != INVALID_HANDLE_VALUE) {
            persistent->close();
        }
        // Reconnect once automatically if not connected or previous persistent handle broke.
        if (!received && GetTickCount64() < deadline) {
            HANDLE p = INVALID_HANDLE_VALUE;
            HANDLE ev = nullptr;
            if (open_verified(p, ev)) {
                persistent->pipe = p;
                persistent->ioEvent = ev;
                persistent->pipeName = pipeName;
                persistent->verifiedServerPid = expectedDaemonPid;
                received = try_roundtrip(persistent->pipe, persistent->ioEvent, respHdr, respPayload);
                if (!received) {
                    persistent->close();
                }
            }
        }
    } else {
        HANDLE p = INVALID_HANDLE_VALUE;
        HANDLE ev = nullptr;
        if (open_verified(p, ev)) {
            received = try_roundtrip(p, ev, respHdr, respPayload);
            CloseHandle(ev);
            CloseHandle(p);
        }
    }

    if (!received) {
        return TapSendOutcome::TransportError;
    }
    if (respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Ack)) {
        if (outPayload) *outPayload = std::move(respPayload);
        return TapSendOutcome::Ack;
    }
    if (respHdr.type == static_cast<uint32_t>(RoundlyIpcMsgType::Error)) {
        if (outError) *outError = std::move(respPayload);
        return TapSendOutcome::Rejected;
    }
    return TapSendOutcome::Rejected;
}

void RoundlyTapSite::outbound_client_main() noexcept {
    try {
        ScopedTlsDaemonPipe persistentPipeScope;
        std::unordered_map<uint32_t, MonitorPlanGenWatermark> planGenByMonitor;
        HANDLE waitHandles[2] = { m_stopEvent, m_sendEvent };
        while (!m_stopping.load(std::memory_order_acquire)) {
            std::wstring pipeName;
            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                pipeName = m_daemonPipeName;
            }
            DWORD daemonPid = 0;
            {
                std::lock_guard<std::mutex> lock(m_daemonMutex);
                daemonPid = m_daemonPid;
            }

            bool negotiateCaps = false;
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                if (m_needMotionCaps && !m_surfaceDrainMode.load(std::memory_order_acquire)) {
                    if (daemonPid == 0) {
                        // Daemon PID not known yet; keep request pending without per-frame retries.
                    } else if (m_motionChannel.begin_negotiation(GetTickCount64())) {
                        negotiateCaps = true;
                        m_needMotionCaps = false;
                    } else {
                        m_needMotionCaps = false;
                    }
                }
            }
            if (negotiateCaps) {
                queue_motion_log("[MOTION] Caps request daemonPid=" + std::to_string(daemonPid));
                std::vector<uint8_t> capsPayload;
                const TapSendOutcome outcome = send_one_daemon_request(
                    pipeName, RoundlyIpcMsgType::MotionCaps, nullptr, 0, nullptr, &capsPayload);
                RoundlyMotionCapsPayload caps{};
                bool validCaps = false;
                if (outcome == TapSendOutcome::Ack && capsPayload.size() == sizeof(caps)) {
                    std::memcpy(&caps, capsPayload.data(), sizeof(caps));
                    validCaps = is_valid_motion_caps_payload(caps);
                }
                bool failed = false;
                uint32_t capsAttempts = 0u;
                bool capsEnabled = false;
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    m_motionChannel.on_caps_response(
                        outcome != TapSendOutcome::TransportError, validCaps, caps,
                        GetTickCount64());
                    failed = !m_motionChannel.enabled();
                    capsAttempts = m_motionChannel.attempts();
                    capsEnabled = m_motionChannel.enabled();
                    m_motionPlanResync.store(true, std::memory_order_release);
                    if (failed) {
                        m_pendingMotionPlans.clear();
                        m_retryMotionPlans.clear();
                        planGenByMonitor.clear();
                        m_surfaceStateQueue.clear();
                        m_motionRetryAfterTick = 0u;
                        m_pointerMailbox.reset();
                        m_pointerMonitors.clear();
                    }
                }
                if (failed) {
                    clear_local_motion_state();
                }
                queue_motion_log("[MOTION] Caps response outcome=" +
                    std::string(outcome == TapSendOutcome::Ack ? "ack" :
                        outcome == TapSendOutcome::Rejected ? "rejected" : "transport") +
                    " flags=" + std::to_string(caps.flags) +
                    " attempts=" + std::to_string(capsAttempts) +
                    " enabled=" + std::to_string(capsEnabled ? 1 : 0));
            }

            if (m_surfaceDrainMode.load(std::memory_order_acquire)) {
                std::vector<PendingSurfaceState> releases;
                bool transportFailed = false;
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    m_surfaceStateQueue.erase_all_prepares();
                    m_surfaceStateQueue.promote_retries();
                    releases = m_surfaceStateQueue.drain_pending();
                    m_surfaceStatesInFlight += releases.size();
                }
                for (const auto& pendingState : releases) {
                    const auto& st = pendingState.payload;
                    if (st.state != static_cast<uint32_t>(SurfaceStateKind::Released)) continue;
                    const auto outcome = send_one_daemon_request(
                        pipeName, RoundlyIpcMsgType::SurfaceState, &st, sizeof(st));
                    if (outcome == TapSendOutcome::TransportError) {
                        transportFailed = true;
                        break;
                    }
                    // Rejected Released is benign: the daemon already retired it.
                }
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    m_surfaceStatesInFlight = releases.size() > m_surfaceStatesInFlight
                        ? 0u : m_surfaceStatesInFlight - releases.size();
                    if (transportFailed) m_surfaceStateQueue.clear();
                    signal_surface_drain_if_idle_locked();
                }
                if (transportFailed) {
                    // The daemon disappeared during Detach. Do not spin or wait for
                    // an unavailable process; the UI-side bounded wait will finish.
                    const HANDLE waits[2] = { m_stopEvent, m_sendEvent };
                    WaitForMultipleObjects(2, waits, FALSE, 50u);
                } else if (WaitForSingleObject(m_surfaceDrainEvent, 0u) == WAIT_OBJECT_0) {
                    const HANDLE waits[2] = { m_stopEvent, m_sendEvent };
                    WaitForMultipleObjects(2, waits, FALSE, 25u);
                } else {
                    const HANDLE waits[3] = { m_stopEvent, m_surfaceDrainEvent, m_sendEvent };
                    WaitForMultipleObjects(3, waits, FALSE, INFINITE);
                }
                continue;
            }

            bool sendHb = false;
            std::vector<RoundlyLayoutFrame> toSendLayouts;
            std::vector<RoundlyMonitorAppearancePayload> toSendApplied;
            std::optional<RoundlyRoleHealthPayload> toSendHealth;
            std::vector<std::string> logChunks;
            std::vector<PendingMotionPlan> toSendPlans;
            std::vector<PendingSurfaceState> toSendSurfaceStates;
            std::vector<RoundlyMotionPointerPayload> toSendPointers;
            bool rearmPointerWake = false;
            DWORD waitTimeoutMs = INFINITE;
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                const ULONGLONG now = GetTickCount64();
                if (m_retryMotionPlans.empty() && m_surfaceStateQueue.retry_empty()) {
                    m_motionRetryAfterTick = 0u;
                } else if (now >= m_motionRetryAfterTick) {
                    for (auto& [mon, plan] : m_retryMotionPlans) {
                        // Never promote a stale retry (gen <= maxAckedGen or gen < maxQueuedGen)
                        // and never overwrite a newer entry already in m_pendingMotionPlans.
                        const auto wmIt = planGenByMonitor.find(mon);
                        if (wmIt != planGenByMonitor.end() &&
                            wmIt->second.is_stale_for_retry(plan.header.epoch, plan.header.generation)) {
                            continue;
                        }
                        auto pit = m_pendingMotionPlans.find(mon);
                        if (pit != m_pendingMotionPlans.end()) {
                            const auto& newer = pit->second.header;
                            if (newer.epoch > plan.header.epoch ||
                                (newer.epoch == plan.header.epoch &&
                                 newer.generation >= plan.header.generation)) {
                                continue;
                            }
                        }
                        m_pendingMotionPlans[mon] = std::move(plan);
                    }
                    m_retryMotionPlans.clear();
                    m_surfaceStateQueue.promote_retries();
                    m_motionRetryAfterTick = 0u;
                } else {
                    const ULONGLONG remaining = m_motionRetryAfterTick - now;
                    DWORD motionWait = remaining > 800ull ? 800u : static_cast<DWORD>(remaining);
                    if (motionWait < 1u) motionWait = 1u;
                    if (motionWait < waitTimeoutMs) waitTimeoutMs = motionWait;
                }
                if (!m_retryLayoutsByMonitor.empty() || !m_retryAppliedsByMonitor.empty()) {
                    if (now >= m_outboundRetryAfterTick) {
                        for (const auto& [mon, frame] : m_retryLayoutsByMonitor) {
                            bool hasPending = false;
                            for (const auto& queued : m_pendingLayoutFrames) {
                                if (queued.monitorIndex == mon) {
                                    hasPending = true;
                                    break;
                                }
                            }
                            if (!hasPending) m_pendingLayoutFrames.push_back(frame);
                        }
                        m_retryLayoutsByMonitor.clear();
                        for (const auto& [mon, ap] : m_retryAppliedsByMonitor) {
                            bool hasPending = false;
                            for (const auto& queued : m_pendingAppliedAppearances) {
                                if (queued.analysis.monitorKey == mon) {
                                    hasPending = true;
                                    break;
                                }
                            }
                            if (!hasPending) m_pendingAppliedAppearances.push_back(ap);
                        }
                        m_retryAppliedsByMonitor.clear();
                    } else {
                        const ULONGLONG remaining = m_outboundRetryAfterTick - now;
                        waitTimeoutMs = (remaining > 250ull) ? 250u : static_cast<DWORD>(remaining);
                        if (waitTimeoutMs < 10u) waitTimeoutMs = 10u;
                    }
                }
                if (m_sendHeartbeat) {
                    sendHb = true;
                    m_sendHeartbeat = false;
                }
                while (!m_pendingLayoutFrames.empty()) {
                    toSendLayouts.push_back(m_pendingLayoutFrames.front());
                    m_pendingLayoutFrames.pop_front();
                }
                while (!m_pendingAppliedAppearances.empty()) {
                    toSendApplied.push_back(m_pendingAppliedAppearances.front());
                    m_pendingAppliedAppearances.pop_front();
                }
                if (m_hasPendingRoleHealth) {
                    toSendHealth = m_pendingRoleHealth;
                    m_hasPendingRoleHealth = false;
                }
                if (m_motionChannel.can_send_plan()) {
                    for (auto& [mon, plan] : m_pendingMotionPlans) {
                        planGenByMonitor[mon].note_queued(plan.header.epoch, plan.header.generation);
                        toSendPlans.push_back(std::move(plan));
                    }
                }
                m_pendingMotionPlans.clear();
                if (m_motionChannel.can_send_surface()) {
                    toSendSurfaceStates = m_surfaceStateQueue.drain_pending();
                    m_surfaceStatesInFlight += toSendSurfaceStates.size();
                }
                if (m_motionChannel.can_send_pointer()) {
                    for (auto it = m_pointerMonitors.begin(); it != m_pointerMonitors.end();) {
                        RoundlyMotionPointerPayload batch[TapPointerFifo::kDrainBatch]{};
                        const size_t count = m_pointerMailbox.take_batch(
                            *it, batch, TapPointerFifo::kDrainBatch);
                        for (size_t i = 0; i < count; ++i) toSendPointers.push_back(batch[i]);
                        if (m_pointerMailbox.has_pending(*it)) {
                            rearmPointerWake = true;
                            ++it;
                        } else {
                            it = m_pointerMonitors.erase(it);
                        }
                    }
                } else {
                    m_pointerMailbox.reset();
                    m_pointerMonitors.clear();
                }
                if (!m_logQueue.empty()) {
                    std::string cur;
                    for (const auto& entry : m_logQueue) {
                        if (!cur.empty() && cur.size() + 1 + entry.size() > 16384u) {
                            logChunks.push_back(std::move(cur));
                            cur.clear();
                        }
                        if (!cur.empty()) cur.push_back('\n');
                        cur += entry;
                    }
                    if (!cur.empty()) {
                        logChunks.push_back(std::move(cur));
                    }
                    m_logQueue.clear();
                }
            }
            if (rearmPointerWake && m_sendEvent) SetEvent(m_sendEvent);

            if (!sendHb && toSendLayouts.empty() && toSendApplied.empty() && !toSendHealth.has_value() &&
                logChunks.empty() && toSendPlans.empty() && toSendSurfaceStates.empty() && toSendPointers.empty()) {
                DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, waitTimeoutMs);
                if (wr == WAIT_OBJECT_0) break;
                continue;
            }

            if (sendHb && !m_surfaceDrainMode.load(std::memory_order_acquire)) {
                uint32_t pid = GetCurrentProcessId();
                send_one_daemon_request(pipeName, RoundlyIpcMsgType::TapHeartbeat, &pid, sizeof(pid));
            }
            if (toSendHealth.has_value() && !m_surfaceDrainMode.load(std::memory_order_acquire)) {
                send_one_daemon_request(pipeName, RoundlyIpcMsgType::RoleHealth, &(*toSendHealth), sizeof(RoundlyRoleHealthPayload));
            }
            for (const auto& ap : toSendApplied) {
                if (m_surfaceDrainMode.load(std::memory_order_acquire)) break;
                const auto outcome = send_one_daemon_request(pipeName, RoundlyIpcMsgType::SetMonitorAppearance, &ap, sizeof(RoundlyMonitorAppearancePayload));
                if (outcome == TapSendOutcome::TransportError) {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    m_retryAppliedsByMonitor[ap.analysis.monitorKey] = ap;
                    m_outboundRetryAfterTick = GetTickCount64() + 250ull;
                }
            }
            for (const auto& frame : toSendLayouts) {
                if (m_surfaceDrainMode.load(std::memory_order_acquire)) break;
                const auto outcome = send_one_daemon_request(pipeName, RoundlyIpcMsgType::LayoutUpdate, &frame, sizeof(RoundlyLayoutFrame));
                if (outcome == TapSendOutcome::Ack) {
                    TraceMeta tm{};
                    bool hasMeta = false;
                    {
                        std::lock_guard<std::mutex> lock(m_outboundMutex);
                        m_lastSentLayoutsByMonitor[frame.monitorIndex] = frame;
                        auto mit = m_traceMetaByMonitor.find(frame.monitorIndex);
                        if (mit != m_traceMetaByMonitor.end()) {
                            tm = mit->second;
                            hasMeta = true;
                        }
                    }
                    if (hasMeta) {
                        roundly::transition_trace().record(
                            roundly::TransitionStage::LayoutSent,
                            frame.monitorIndex, tm.generation, tm.transitionId, tap_qpc_now(),
                            static_cast<float>(frame.shapeCount), roundly::kTraceFlagLocal);
                    }
                } else if (outcome == TapSendOutcome::TransportError) {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    m_retryLayoutsByMonitor[frame.monitorIndex] = frame;
                    m_outboundRetryAfterTick = GetTickCount64() + 250ull;
                }
            }

            bool motionProtocolFailed = false;
            bool motionTransportFailed = false;
            const auto motionOutcomeName = [](TapSendOutcome outcome) {
                if (outcome == TapSendOutcome::Ack) return "ack";
                if (outcome == TapSendOutcome::Rejected) return "rejected";
                return "transport";
            };
            for (const auto& plan : toSendPlans) {
                if (motionProtocolFailed || motionTransportFailed ||
                    m_surfaceDrainMode.load(std::memory_order_acquire)) {
                    break;
                }
                const auto outcome = send_one_daemon_request(
                    pipeName,
                    RoundlyIpcMsgType::MotionPlan,
                    plan.bytes.data(),
                    static_cast<uint32_t>(plan.bytes.size()));
                queue_motion_log("[MOTION] Plan send mon=" + std::to_string(plan.header.monitorKey) +
                    " epoch=" + std::to_string(plan.header.epoch) +
                    " gen=" + std::to_string(plan.header.generation) +
                    " tid=" + std::to_string(plan.header.transitionId) +
                    " outcome=" + motionOutcomeName(outcome) +
                    " reject=" + std::to_string(plan.rejectAttempts) +
                    " geometry=" + format_motion_plan_diag(plan.header, plan.records.data()),
                    plan.header.monitorKey);
                if (outcome == TapSendOutcome::Rejected) {
                    const uint32_t mon = plan.header.monitorKey;
                    const uint32_t attempts = plan.rejectAttempts + 1u;
                    bool dropStale = planGenByMonitor[mon].is_stale_for_retry(
                        plan.header.epoch, plan.header.generation);
                    if (!dropStale && tap_motion_retry_allowed(attempts)) {
                        PendingMotionPlan retry = plan;
                        retry.rejectAttempts = attempts;
                        const ULONGLONG retryAt = GetTickCount64() +
                            tap_motion_reject_retry_delay_ms(plan.rejectAttempts);
                        {
                            std::lock_guard<std::mutex> lock(m_outboundMutex);
                            // Check if a newer plan was already queued by the UI thread.
                            auto pit = m_pendingMotionPlans.find(mon);
                            if (pit != m_pendingMotionPlans.end()) {
                                const auto& pHdr = pit->second.header;
                                planGenByMonitor[mon].note_queued(pHdr.epoch, pHdr.generation);
                                if (pHdr.epoch > retry.header.epoch ||
                                    (pHdr.epoch == retry.header.epoch &&
                                     pHdr.generation >= retry.header.generation)) {
                                    dropStale = true;
                                }
                            }
                            if (!dropStale) {
                                auto rit = m_retryMotionPlans.find(mon);
                                const bool hasNewerRetry = rit != m_retryMotionPlans.end() &&
                                    (rit->second.header.epoch > retry.header.epoch ||
                                     (rit->second.header.epoch == retry.header.epoch &&
                                      rit->second.header.generation > retry.header.generation));
                                if (!hasNewerRetry) {
                                    m_retryMotionPlans[mon] = std::move(retry);
                                    if (m_motionRetryAfterTick == 0u || retryAt < m_motionRetryAfterTick) {
                                        m_motionRetryAfterTick = retryAt;
                                    }
                                }
                            }
                        }
                        continue;
                    }
                    if (dropStale) {
                        continue;
                    }
                    // A rejected plan is local to that plan. It must not disable
                    // the channel or prevent pending Released records from sending.
                    motionProtocolFailed = true;
                    break;
                }
                if (outcome != TapSendOutcome::Ack) {
                    motionTransportFailed = true;
                    break;
                }
                planGenByMonitor[plan.header.monitorKey].note_acked(
                    plan.header.epoch, plan.header.generation);
                if (plan.prepareSurface && motion_surface_enabled()) {
                    RoundlySurfaceStatePayload prepare{};
                    prepare.monitorKey = plan.header.monitorKey;
                    prepare.epoch = plan.header.epoch;
                    prepare.generation = plan.header.generation;
                    prepare.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
                    prepare.transitionId = plan.header.transitionId;
                    const auto prepOutcome = send_one_daemon_request(
                        pipeName, RoundlyIpcMsgType::SurfaceState, &prepare, sizeof(prepare));
                    queue_motion_log("[MOTION] Prepare send mon=" + std::to_string(prepare.monitorKey) +
                        " tid=" + std::to_string(prepare.transitionId) +
                        " outcome=" + motionOutcomeName(prepOutcome), prepare.monitorKey);
                    if (prepOutcome == TapSendOutcome::Rejected) {
                        const ULONGLONG retryAt = GetTickCount64() +
                            tap_motion_reject_retry_delay_ms(0u);
                        {
                            std::lock_guard<std::mutex> lock(m_outboundMutex);
                            m_surfaceStateQueue.retry(PendingSurfaceState{ prepare, 1u }, 1u);
                            if (m_motionRetryAfterTick == 0u || retryAt < m_motionRetryAfterTick) {
                                m_motionRetryAfterTick = retryAt;
                            }
                        }
                    } else if (prepOutcome != TapSendOutcome::Ack) {
                        motionTransportFailed = true;
                        break;
                    }
                }
            }
            size_t nextSurfaceToRestore = 0u;
            for (; nextSurfaceToRestore < toSendSurfaceStates.size(); ++nextSurfaceToRestore) {
                if (motionTransportFailed) break;
                const auto& pendingState = toSendSurfaceStates[nextSurfaceToRestore];
                const auto& st = pendingState.payload;
                if (m_surfaceDrainMode.load(std::memory_order_acquire) &&
                    st.state != static_cast<uint32_t>(SurfaceStateKind::Released)) {
                    continue;
                }
                const auto outcome = send_one_daemon_request(
                    pipeName, RoundlyIpcMsgType::SurfaceState, &st, sizeof(st));
                if (outcome == TapSendOutcome::Rejected &&
                    st.state != static_cast<uint32_t>(SurfaceStateKind::Released)) {
                    const uint32_t attempts = pendingState.rejectAttempts + 1u;
                    if (tap_motion_retry_allowed(attempts)) {
                        const ULONGLONG retryAt = GetTickCount64() +
                            tap_motion_reject_retry_delay_ms(pendingState.rejectAttempts);
                        {
                            std::lock_guard<std::mutex> lock(m_outboundMutex);
                            m_surfaceStateQueue.retry(pendingState, attempts);
                            if (m_motionRetryAfterTick == 0u || retryAt < m_motionRetryAfterTick) {
                                m_motionRetryAfterTick = retryAt;
                            }
                        }
                        continue;
                    }
                    motionProtocolFailed = true;
                    continue;
                }
                if (outcome == TapSendOutcome::TransportError) {
                    motionTransportFailed = true;
                    break;
                }
                // Rejected Released for an already-finished transition is benign.
            }
            {
                std::lock_guard<std::mutex> lock(m_outboundMutex);
                m_surfaceStatesInFlight = toSendSurfaceStates.size() > m_surfaceStatesInFlight
                    ? 0u : m_surfaceStatesInFlight - toSendSurfaceStates.size();
                if (!motionTransportFailed) signal_surface_drain_if_idle_locked();
            }
            for (const auto& ptr : toSendPointers) {
                if (motionTransportFailed || m_surfaceDrainMode.load(std::memory_order_acquire)) break;
                const auto outcome = send_one_daemon_request(
                    pipeName, RoundlyIpcMsgType::MotionPointer, &ptr, sizeof(ptr));
                if (outcome == TapSendOutcome::Rejected) {
                    // StalePress and other per-pointer protocol rejections are
                    // expected during layout changes; the transport remains usable.
                    queue_motion_log("[MOTION] Pointer send outcome=rejected");
                    continue;
                }
                if (outcome != TapSendOutcome::Ack) {
                    motionTransportFailed = true;
                    break;
                }
            }
            if (motionTransportFailed) {
                {
                    std::lock_guard<std::mutex> lock(m_outboundMutex);
                    m_motionChannel.on_send_failure(GetTickCount64());
                    m_motionPlanResync.store(true, std::memory_order_release);
                    m_pendingMotionPlans.clear();
                    m_retryMotionPlans.clear();
                    planGenByMonitor.clear();
                    m_motionRetryAfterTick = 0u;
                    m_pointerMailbox.reset();
                    m_pointerMonitors.clear();
                    if (m_surfaceDrainMode.load(std::memory_order_acquire)) {
                        m_surfaceStateQueue.clear();
                        if (m_surfaceDrainEvent) SetEvent(m_surfaceDrainEvent);
                    } else {
                        m_surfaceStateQueue.restore_released(
                            toSendSurfaceStates, nextSurfaceToRestore);
                    }
                    signal_surface_drain_if_idle_locked();
                }
                clear_local_motion_state();
            } else if (motionProtocolFailed) {
                // Keep the negotiated channel and every Released record. A later
                // UI refresh may rebuild the rejected plan with a fresh generation.
                m_motionPlanResync.store(true, std::memory_order_release);
            }

            for (const auto& logBatch : logChunks) {
                if (m_surfaceDrainMode.load(std::memory_order_acquire)) break;
                if (!logBatch.empty() && logBatch.size() <= kMaxLogBatchPayloadBytes) {
                    send_one_daemon_request(
                        pipeName,
                        RoundlyIpcMsgType::LogBatch,
                        logBatch.data(),
                        static_cast<uint32_t>(logBatch.size()));
                }
            }
        }
    } catch (...) {
    }
}

bool RoundlyTapSite::is_authorized_daemon_pid(DWORD clientPid) noexcept {
    DWORD expectedDaemon = 0;
    {
        std::lock_guard<std::mutex> lock(m_daemonMutex);
        expectedDaemon = m_daemonPid;
    }
    return expectedDaemon != 0 && clientPid != 0 && clientPid == expectedDaemon;
}

bool RoundlyTapSite::is_authorized_detach_client(DWORD clientPid) noexcept {
    DWORD expectedDaemon = 0;
    {
        std::lock_guard<std::mutex> lock(m_daemonMutex);
        expectedDaemon = m_daemonPid;
    }
    return ipc_detach_client_allowed(clientPid, expectedDaemon);
}

void RoundlyTapSite::handle_ipc_message(HANDLE pipe, const RoundlyIpcHeader& hdr, const std::vector<uint8_t>& payload, HANDLE ioEvent, DWORD clientPid) noexcept {
    try {
        const auto msgType = static_cast<RoundlyIpcMsgType>(hdr.type);
        switch (msgType) {
            case RoundlyIpcMsgType::MotionCaps: {
                bool ok = is_authorized_daemon_pid(clientPid);
                if (ok && !payload.empty()) {
                    if (payload.size() == sizeof(RoundlyMotionCapsPayload)) {
                        RoundlyMotionCapsPayload peerCaps{};
                        std::memcpy(&peerCaps, payload.data(), sizeof(peerCaps));
                        ok = is_valid_motion_caps_payload(peerCaps);
                    } else {
                        ok = false;
                    }
                }
                if (ok) {
                    RoundlyMotionCapsPayload caps{};
                    caps.version = kMotionCapsVersion;
                    caps.flags = kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface;
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, &caps, sizeof(caps), m_stopEvent, ioEvent);
                } else {
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                }
                break;
            }

            case RoundlyIpcMsgType::SurfaceState: {
                bool ok = false;
                bool refreshAfterSurfaceState = false;
                bool notifyTreeFailed = false;
                bool notifyTreeReleased = false;
                uint32_t surfaceEventMonitor = 0u;
                uint64_t surfaceEventTransition = 0u;
                if (is_authorized_daemon_pid(clientPid) &&
                    payload.size() == sizeof(RoundlySurfaceStatePayload)) {
                    RoundlySurfaceStatePayload st{};
                    std::memcpy(&st, payload.data(), sizeof(st));
                    if (is_valid_surface_state(st)) {
                        const auto kind = static_cast<SurfaceStateKind>(st.state);
                        ok = true;
                        if (kind == SurfaceStateKind::Ready) {
                            bool acceptedReady = false;
                            const uint64_t readyQpc = tap_qpc_now();
                            {
                                std::lock_guard<std::mutex> lock(m_motionMutex);
                                auto sit = m_sourceSwitchByMonitor.find(st.monitorKey);
                                auto bindingIt = m_surfaceBindingByMonitor.find(st.monitorKey);
                                TapReadyBinding ready{};
                                if (sit != m_sourceSwitchByMonitor.end() &&
                                    bindingIt != m_surfaceBindingByMonitor.end() &&
                                    sit->second.bindingSerial != 0u &&
                                    tap_accept_surface_ready(bindingIt->second, ready,
                                        sit->second.source, sit->second.bindingSerial, st,
                                        readyQpc, tap_qpc_frequency())) {
                                    m_readySurfaceByMonitor[st.monitorKey] = ready;
                                    m_surfaceStateByTransitionId[st.transitionId] = st;
                                    m_staticSurfacePlanGate.note_ready(st.monitorKey);
                                    acceptedReady = true;
                                }
                            }
                            roundly::transition_trace().record(
                                roundly::TransitionStage::SurfaceReady,
                                st.monitorKey, st.generation, st.transitionId, readyQpc,
                                acceptedReady ? 1.0f : 0.0f, roundly::kTraceFlagLocal);
                            queue_motion_log("[MOTION] Ready recv mon=" + std::to_string(st.monitorKey) +
                                " epoch=" + std::to_string(st.epoch) +
                                " gen=" + std::to_string(st.generation) +
                                " tid=" + std::to_string(st.transitionId) +
                                " accepted=" + std::to_string(acceptedReady ? 1 : 0), st.monitorKey);
                            refreshAfterSurfaceState = acceptedReady;
                        } else if (kind == SurfaceStateKind::Failed) {
                            bool matched = false;
                            {
                                std::lock_guard<std::mutex> lock(m_motionMutex);
                                auto sit = m_sourceSwitchByMonitor.find(st.monitorKey);
                                if (sit != m_sourceSwitchByMonitor.end() &&
                                    sit->second.source.transitionId == st.transitionId &&
                                    sit->second.source.epoch == st.epoch &&
                                    sit->second.source.generation == st.generation) {
                                    matched = sit->second.fail(st.transitionId, GetTickCount64(), tap_qpc_now());
                                }
                                auto rit = m_readySurfaceByMonitor.find(st.monitorKey);
                                if (rit != m_readySurfaceByMonitor.end() &&
                                    tap_ready_matches_state(rit->second, st)) {
                                    m_readySurfaceByMonitor.erase(rit);
                                    matched = true;
                                }
                                auto ait = m_activeSurfaceStateByMonitor.find(st.monitorKey);
                                if (ait != m_activeSurfaceStateByMonitor.end() &&
                                    ait->second.transitionId == st.transitionId &&
                                    ait->second.epoch == st.epoch &&
                                    ait->second.generation == st.generation) {
                                    m_activeSurfaceStateByMonitor.erase(ait);
                                    matched = true;
                                }
                                if (matched) m_motionSamplers.erase(st.monitorKey);
                            }
                            refreshAfterSurfaceState = matched;
                            notifyTreeFailed = matched;
                            surfaceEventMonitor = st.monitorKey;
                            surfaceEventTransition = st.transitionId;
                            queue_motion_log("[MOTION] Failed recv mon=" + std::to_string(st.monitorKey) +
                                " tid=" + std::to_string(st.transitionId) +
                                " matched=" + std::to_string(matched ? 1 : 0), st.monitorKey);
                        } else if (kind == SurfaceStateKind::Released) {
                            bool matched = false;
                            {
                                std::lock_guard<std::mutex> lock(m_motionMutex);
                                auto rit = m_readySurfaceByMonitor.find(st.monitorKey);
                                if (rit != m_readySurfaceByMonitor.end() &&
                                    tap_ready_matches_state(rit->second, st)) {
                                    m_readySurfaceByMonitor.erase(rit);
                                    matched = true;
                                }
                                auto ait = m_activeSurfaceStateByMonitor.find(st.monitorKey);
                                if (ait != m_activeSurfaceStateByMonitor.end() &&
                                    ait->second.transitionId == st.transitionId &&
                                    ait->second.epoch == st.epoch &&
                                    ait->second.generation == st.generation) {
                                    m_activeSurfaceStateByMonitor.erase(ait);
                                    matched = true;
                                }
                                auto sit = m_sourceSwitchByMonitor.find(st.monitorKey);
                                if (sit != m_sourceSwitchByMonitor.end() &&
                                    sit->second.source.transitionId == st.transitionId &&
                                    sit->second.source.epoch == st.epoch &&
                                    sit->second.source.generation == st.generation) {
                                    m_sourceSwitchByMonitor.erase(sit);
                                    auto smp = m_motionSamplers.find(st.monitorKey);
                                    if (smp != m_motionSamplers.end()) smp->second.clear();
                                    matched = true;
                                }
                                m_surfaceStateByTransitionId.erase(st.transitionId);
                            }
                            m_staticSurfacePlanGate.reset(st.monitorKey);
                            refreshAfterSurfaceState = true;
                            notifyTreeReleased = true;
                            surfaceEventMonitor = st.monitorKey;
                            surfaceEventTransition = st.transitionId;
                        }
                    }
                }
                ov_send_msg(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error,
                    nullptr, 0, m_stopEvent, ioEvent);
                if (refreshAfterSurfaceState) {
                    dispatch_to_ui([this, notifyTreeFailed, notifyTreeReleased,
                        surfaceEventMonitor, surfaceEventTransition]() {
                        for (auto& [handle, slot] : m_persistentTrees) {
                            (void)handle;
                            if (slot.monitorKey != surfaceEventMonitor) continue;
                            if (notifyTreeFailed) slot.tree.notify_source_failed(surfaceEventTransition);
                            if (notifyTreeReleased) slot.tree.notify_surface_released(surfaceEventTransition);
                        }
                        apply_current_config_on_ui_thread();
                    });
                }
                break;
            }

            case RoundlyIpcMsgType::Ping:
                ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                break;

            case RoundlyIpcMsgType::Hello: {
                // FIX-LIVE-2: a restarted daemon (new roundlyd.exe PID) reattaches to a live TAP
                // via Hello. Rebind the authorized daemon PID and watcher only for a same-user
                // roundlyd.exe process; the visual tree/session stays intact.
                if (ipc_hello_can_rebind_daemon(clientPid)) {
                    DWORD currentDaemonPid = 0;
                    {
                        std::lock_guard<std::mutex> lock(m_daemonMutex);
                        currentDaemonPid = m_daemonPid;
                    }
                    if (currentDaemonPid != clientPid) {
                        start_daemon_watcher(clientPid);
                        {
                            std::lock_guard<std::mutex> olock(m_outboundMutex);
                            m_pendingLayoutFrames.clear();
                            m_lastSentLayoutsByMonitor.clear();
                            m_retryLayoutsByMonitor.clear();
                            m_pendingAppliedAppearances.clear();
                            m_lastQueuedAppliedByMonitor.clear();
                            m_retryAppliedsByMonitor.clear();
                            m_outboundRetryAfterTick = 0;
                        }
                        m_motionPlanResync.store(true, std::memory_order_release);
                        queue_tap_log("Hello reattached daemon pid=" + std::to_string(clientPid));
                        schedule_layout_refresh(20);
                    }
                }
                RoundlyTapHelloPayload hello{};
                hello.protocolVersion = kProtocolVersion;
                hello.tapPid = GetCurrentProcessId();
                strncpy_s(hello.tapVersion, sizeof(hello.tapVersion), ROUNDLY_VERSION_STR, _TRUNCATE);
                ov_send_msg(pipe, RoundlyIpcMsgType::Hello, &hello, sizeof(hello), m_stopEvent, ioEvent);
                break;
            }

            case RoundlyIpcMsgType::Detach: {
                if (!is_authorized_detach_client(clientPid)) {
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;
                }
                {
                    std::lock_guard<std::mutex> lock(m_configMutex);
                    m_config.enabled = 0;
                }
                m_detachInProgress.store(true, std::memory_order_release);
                auto uiDone = std::shared_ptr<void>(
                    CreateEventW(nullptr, TRUE, FALSE, nullptr),
                    [](HANDLE h) noexcept { if (h) CloseHandle(h); });
                const bool queued = dispatch_to_ui([this, uiDone]() {
                    // The daemon is still authorized here. If it is alive, teardown
                    // drains Released after all trees drop their surface references.
                    perform_ui_teardown_on_current_thread(true);
                    winrt::com_ptr<IVisualTreeService3> localVts;
                    {
                        std::lock_guard<std::mutex> lock(m_comMutex);
                        localVts = std::move(m_vts);
                        m_vts = nullptr;
                        m_diag = nullptr;
                        m_site = nullptr;
                    }
                    if (localVts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
                        localVts->UnadviseVisualTreeChange(this);
                    }
                    if (uiDone) SetEvent(uiDone.get());
                }, true);
                bool detached = false;
                if (queued && uiDone && m_stopEvent) {
                    const HANDLE waits[2] = { uiDone.get(), m_stopEvent };
                    const DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 5000);
                    detached = wr == WAIT_OBJECT_0;
                }
                clear_daemon_watcher();
                m_detachInProgress.store(false, std::memory_order_release);
                if (!detached) {
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                {
                    std::lock_guard<std::mutex> tlock(m_timerMutex);
                    m_stopping.store(true, std::memory_order_release);
                }
                if (m_stopEvent) SetEvent(m_stopEvent);
                if (m_sendEvent) SetEvent(m_sendEvent);
                break;
            }

            case RoundlyIpcMsgType::SetConfig:
                if (is_authorized_daemon_pid(clientPid) &&
                    payload.size() == sizeof(RoundlyConfigSnapshot)) {
                    RoundlyConfigSnapshot incoming{};
                    std::memcpy(&incoming, payload.data(), sizeof(incoming));
                    if (incoming.protocolVersion == kProtocolVersion) {
                        migrate_config_snapshot(incoming);
                        if (validate_config_snapshot(incoming)) {
                            {
                                std::lock_guard<std::mutex> lock(m_configMutex);
                                m_config = incoming;
                                ++m_configRevision;
                            }
                            dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;

            case RoundlyIpcMsgType::ApplyPreset:
                if (is_authorized_daemon_pid(clientPid) && payload.size() == sizeof(uint32_t)) {
                    uint32_t idx = 0;
                    std::memcpy(&idx, payload.data(), sizeof(idx));
                    if (is_valid_apply_preset_code(idx)) {
                        const uint32_t schema = preset_schema(idx);
                        const DecodedMaterialCode dm = decode_material_code(idx);
                        {
                            std::lock_guard<std::mutex> lock(m_configMutex);
                            LayoutMode targetMode = LayoutMode::Islands;
                            if (schema >= kPresetSchemaV4) {
                                if (m_config.protocolVersion == kProtocolVersion && m_config.enabled != 0u) {
                                    targetMode = static_cast<LayoutMode>(m_config.baseLayout.mode);
                                }
                            } else {
                                targetMode = legacy_preset_default_layout(idx);
                            }
                            m_config = make_material_config(dm.materialId, targetMode, dm.variant, dm.compactPref, dm.adaptiveWallpaperColor);
                            ++m_configRevision;
                        }
                        {
                            std::lock_guard<std::mutex> alock(m_appearanceMutex);
                            m_appearanceCache.clear_payloads_keep_watermarks();
                        }
                        dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                        ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                        return;
                    }
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;

            case RoundlyIpcMsgType::SetMonitorAppearance:
                if (payload.size() == sizeof(RoundlyMonitorAppearancePayload)) {
                    RoundlyMonitorAppearancePayload incoming{};
                    std::memcpy(&incoming, payload.data(), sizeof(incoming));

                    const bool callerAuthorized = is_authorized_daemon_pid(clientPid);

                    if (callerAuthorized &&
                        is_valid_monitor_appearance_payload(incoming) &&
                        incoming.phase == static_cast<uint32_t>(AppearancePhase::ApplyTap) &&
                        incoming.daemonEpoch != 0ull &&
                        incoming.serial != 0ull) {
                        bool accepted = false;
                        {
                            std::lock_guard<std::mutex> alock(m_appearanceMutex);
                            accepted = (m_appearanceCache.offer(incoming) !=
                                        TapAppearanceEpochCache::OfferResult::Rejected);
                        }
                        if (accepted) {
                            dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;

            case RoundlyIpcMsgType::ResetTaskbar:
                if (!is_authorized_daemon_pid(clientPid)) {
                    ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    break;
                }
                {
                    std::lock_guard<std::mutex> lock(m_configMutex);
                    m_config.enabled = 0;
                    ++m_configRevision;
                }
                dispatch_to_ui([this]() { apply_reset_on_ui_thread(); });
                ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                break;

            case RoundlyIpcMsgType::TransferSurfaceHandle:
                if (is_authorized_daemon_pid(clientPid) &&
                    payload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                    RoundlySurfaceTransferPayload stp{};
                    std::memcpy(&stp, payload.data(), sizeof(stp));
                    HANDLE candidate = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(stp.surfaceHandleValue));
                    const bool sizeOk = stp.surfaceHandleValue != 0 &&
                        stp.reserved == GetCurrentProcessId() &&
                        (stp.widthPx == 0 || stp.widthPx <= kMaxLayoutDimensionPx) &&
                        (stp.heightPx == 0 || stp.heightPx <= kMaxLayoutDimensionPx);
                    // Only an unclosed pending handle proves an exact retry. A previously
                    // accepted value is NOT identity: bind_pending_external_surfaces closes
                    // the Win32 HANDLE, and Windows may reuse that numeric value for a new surface.
                    bool samePending = false;
                    if (sizeOk) {
                        std::lock_guard<std::mutex> lock(m_surfaceMutex);
                        auto pendingIt = m_pendingSurfacesByMonitor.find(stp.monitorIndex);
                        if (pendingIt != m_pendingSurfacesByMonitor.end() && pendingIt->second == candidate) {
                            samePending = true;
                        }
                    }
                    DWORD handleFlags = 0;
                    const bool handleValid = samePending ||
                        (sizeOk && GetHandleInformation(candidate, &handleFlags) != FALSE);
                    if (sizeOk && handleValid) {
                        queue_motion_log("[MOTION] Surface transfer recv mon=" + std::to_string(stp.monitorIndex),
                            stp.monitorIndex);
                        if (samePending) {
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                        {
                            std::lock_guard<std::mutex> lock(m_surfaceMutex);
                            auto it = m_pendingSurfacesByMonitor.find(stp.monitorIndex);
                            if (it != m_pendingSurfacesByMonitor.end() && it->second) {
                                CloseHandle(it->second);
                            }
                            m_pendingSurfacesByMonitor.insert_or_assign(stp.monitorIndex, candidate);
                            m_lastAcceptedSurfaceHandleByMonitor[stp.monitorIndex] = stp.surfaceHandleValue;
                            uint64_t bindingSerial = 0u;
                            {
                                std::lock_guard<std::mutex> mlock(m_motionMutex);
                                auto& binding = m_surfaceBindingByMonitor[stp.monitorIndex];
                                bindingSerial = binding.begin_transfer(stp.surfaceHandleValue);
                                m_readySurfaceByMonitor.erase(stp.monitorIndex);
                                auto expectedIt = m_sourceSwitchByMonitor.find(stp.monitorIndex);
                                if (expectedIt != m_sourceSwitchByMonitor.end() &&
                                    expectedIt->second.bindingSerial != bindingSerial) {
                                    m_sourceSwitchByMonitor.erase(expectedIt);
                                }
                            }
                            m_pendingSurfaceBindingSerialByMonitor[stp.monitorIndex] = bindingSerial;
                        }
                        m_staticSurfacePlanGate.note_new_surface(stp.monitorIndex);
                        dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                        ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                        return;
                    }
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;

            case RoundlyIpcMsgType::TransferSurfaceV2: {
                bool ok = false;
                bool stateChanged = false;
                RoundlySurfaceTransferV2Payload stp{};
                TapSurfaceV2TransferResult res{};
                if (is_authorized_daemon_pid(clientPid) &&
                    payload.size() == sizeof(RoundlySurfaceTransferV2Payload)) {
                    std::memcpy(&stp, payload.data(), sizeof(stp));
                    if (is_valid_surface_transfer_v2_payload(stp) &&
                        stp.targetPid == GetCurrentProcessId()) {
                        HANDLE candidate = reinterpret_cast<HANDLE>(
                            static_cast<uintptr_t>(stp.surfaceHandleValue));
                        const uint32_t monKey = stp.key.monitorKey;
                        std::lock_guard<std::mutex> lock(m_surfaceMutex);
                        bool liveBoundSurface = false;
                        auto boundIt = m_boundSurfacesByMonitor.find(monKey);
                        if (boundIt != m_boundSurfacesByMonitor.end() && boundIt->second) {
                            liveBoundSurface = true;
                        }
                        res = m_surfaceV2Tracker.on_transfer_v2(stp, liveBoundSurface);
                        if (res.epochChanged) {
                            for (auto& [mon, handle] : m_pendingSurfacesByMonitor) {
                                (void)mon;
                                if (handle &&
                                    reinterpret_cast<uint64_t>(handle) != stp.surfaceHandleValue) {
                                    CloseHandle(handle);
                                }
                            }
                            m_pendingSurfacesByMonitor.clear();
                            m_pendingSurfaceBindingSerialByMonitor.clear();
                            m_boundSurfacesByMonitor.clear();
                            m_lastAcceptedSurfaceHandleByMonitor.clear();
                            std::lock_guard<std::mutex> mlock(m_motionMutex);
                            m_surfaceBindingByMonitor.clear();
                            m_readySurfaceByMonitor.clear();
                            m_sourceSwitchByMonitor.clear();
                        }
                        switch (res.disposition) {
                            case TapSurfaceV2TransferDisposition::AcceptedPending: {
                                auto pit = m_pendingSurfacesByMonitor.find(monKey);
                                const uint64_t existingValue = (pit != m_pendingSurfacesByMonitor.end())
                                    ? reinterpret_cast<uint64_t>(pit->second) : 0ull;
                                bool closedExisting = false;
                                if (res.closePreviousPending && res.previousPendingHandleValue != 0ull &&
                                    res.previousPendingHandleValue != stp.surfaceHandleValue &&
                                    existingValue == res.previousPendingHandleValue) {
                                    if (pit->second) CloseHandle(pit->second);
                                    m_pendingSurfacesByMonitor.erase(pit);
                                    m_pendingSurfaceBindingSerialByMonitor.erase(monKey);
                                    closedExisting = true;
                                }
                                if (!closedExisting && existingValue != 0ull &&
                                    existingValue != stp.surfaceHandleValue) {
                                    auto it2 = m_pendingSurfacesByMonitor.find(monKey);
                                    if (it2 != m_pendingSurfacesByMonitor.end()) {
                                        if (it2->second) CloseHandle(it2->second);
                                        m_pendingSurfacesByMonitor.erase(it2);
                                    }
                                    m_pendingSurfaceBindingSerialByMonitor.erase(monKey);
                                }
                                m_pendingSurfacesByMonitor.insert_or_assign(monKey, candidate);
                                m_pendingSurfaceBindingSerialByMonitor.erase(monKey);
                                m_lastAcceptedSurfaceHandleByMonitor.erase(monKey);
                                ok = true;
                                stateChanged = true;
                                break;
                            }
                            case TapSurfaceV2TransferDisposition::DuplicateSameSerial:
                            case TapSurfaceV2TransferDisposition::AlreadyReleased:
                                ok = true;
                                break;
                            case TapSurfaceV2TransferDisposition::RedundantNewHandle: {
                                ok = true;
                                uint64_t pendingValue = 0ull;
                                auto pit = m_pendingSurfacesByMonitor.find(monKey);
                                if (pit != m_pendingSurfacesByMonitor.end()) {
                                    pendingValue = reinterpret_cast<uint64_t>(pit->second);
                                }
                                if (res.closeCandidate &&
                                    reinterpret_cast<uint64_t>(candidate) != pendingValue) {
                                    CloseHandle(candidate);
                                }
                                break;
                            }
                            default:
                                ok = false;
                                break;
                        }
                    }
                }
                if (ok) {
                    const uint32_t monKey = stp.key.monitorKey;
                    queue_motion_log("[MOTION] SurfaceV2 transfer recv mon=" + std::to_string(monKey) +
                        " gen=" + std::to_string(stp.key.surfaceGeneration) +
                        " serial=" + std::to_string(stp.transferSerial) +
                        " disp=" + std::to_string(static_cast<uint32_t>(res.disposition)), monKey);
                    m_staticSurfacePlanGate.note_new_surface(monKey);
                    if (stateChanged) {
                        dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                    }
                    ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                    return;
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;
            }

            case RoundlyIpcMsgType::PresentedSurface: {
                bool ok = false;
                bool stateChanged = false;
                bool invalidated = false;
                RoundlyPresentedSurfacePayload ps{};
                if (is_authorized_daemon_pid(clientPid) &&
                    payload.size() == sizeof(RoundlyPresentedSurfacePayload)) {
                    std::memcpy(&ps, payload.data(), sizeof(ps));
                    if (is_presented_surface_invalidated(ps)) {
                        bool epochChanged = false;
                        {
                            std::lock_guard<std::mutex> lock(m_surfaceMutex);
                            if (m_surfaceV2Tracker.on_invalidated(ps, &epochChanged)) {
                                ok = true;
                                invalidated = true;
                                stateChanged = true;
                                if (epochChanged) {
                                    for (auto& [mon, handle] : m_pendingSurfacesByMonitor) {
                                        (void)mon;
                                        if (handle) CloseHandle(handle);
                                    }
                                    m_pendingSurfacesByMonitor.clear();
                                    m_pendingSurfaceBindingSerialByMonitor.clear();
                                    m_boundSurfacesByMonitor.clear();
                                    m_lastAcceptedSurfaceHandleByMonitor.clear();
                                } else {
                                    m_boundSurfacesByMonitor.erase(ps.key.monitorKey);
                                    if (ps.key.surfaceGeneration == 0ull) {
                                        auto pit = m_pendingSurfacesByMonitor.find(ps.key.monitorKey);
                                        if (pit != m_pendingSurfacesByMonitor.end()) {
                                            if (pit->second) CloseHandle(pit->second);
                                            m_pendingSurfacesByMonitor.erase(pit);
                                            m_pendingSurfaceBindingSerialByMonitor.erase(ps.key.monitorKey);
                                        }
                                    }
                                }
                                std::lock_guard<std::mutex> mlock(m_motionMutex);
                                m_readySurfaceByMonitor.erase(ps.key.monitorKey);
                                m_sourceSwitchByMonitor.erase(ps.key.monitorKey);
                            }
                        }
                        if (ok) {
                            const uint32_t monKey = ps.key.monitorKey;
                            queue_motion_log("[MOTION] PresentedSurface invalidated mon=" + std::to_string(monKey) +
                                " epoch=" + std::to_string(ps.key.workerEpoch) +
                                " gen=" + std::to_string(ps.key.surfaceGeneration), monKey);
                            dispatch_to_ui([this, monKey]() {
                                for (auto& [handle, slot] : m_persistentTrees) {
                                    (void)handle;
                                    if (slot.monitorKey != monKey) continue;
                                    const uint64_t activeTid = slot.tree.active_external_transition_id();
                                    if (activeTid != 0u) {
                                        slot.tree.notify_source_failed(activeTid);
                                    } else {
                                        slot.tree.notify_surface_released(0u);
                                    }
                                }
                                apply_current_config_on_ui_thread();
                            });
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    } else if (is_valid_presented_surface_payload(ps)) {
                        (void)invalidated;
                        bool epochChanged = false;
                        {
                            std::lock_guard<std::mutex> lock(m_surfaceMutex);
                            const TapSurfaceV2PresentResult pr =
                                m_surfaceV2Tracker.on_presented(ps, &epochChanged);
                            if (pr == TapSurfaceV2PresentResult::Accepted) {
                                ok = true;
                                stateChanged = true;
                            } else if (pr == TapSurfaceV2PresentResult::Duplicate) {
                                ok = true;
                            }
                            if (epochChanged) {
                                for (auto& [mon, handle] : m_pendingSurfacesByMonitor) {
                                    (void)mon;
                                    if (handle) CloseHandle(handle);
                                }
                                m_pendingSurfacesByMonitor.clear();
                                m_pendingSurfaceBindingSerialByMonitor.clear();
                                m_boundSurfacesByMonitor.clear();
                                m_lastAcceptedSurfaceHandleByMonitor.clear();
                                std::lock_guard<std::mutex> mlock(m_motionMutex);
                                m_surfaceBindingByMonitor.clear();
                                m_readySurfaceByMonitor.clear();
                                m_sourceSwitchByMonitor.clear();
                            }
                        }
                        if (ok) {
                            const uint32_t monKey = ps.key.monitorKey;
                            if (stateChanged) {
                                queue_motion_log("[MOTION] PresentedSurface recv mon=" + std::to_string(monKey) +
                                    " gen=" + std::to_string(ps.key.surfaceGeneration) +
                                    " present=" + std::to_string(ps.presentCount), monKey);
                            } else {
                                // P2-1: duplicate PresentedSurface frames are Debug-level only.
                                queue_tap_log_debug("[MOTION] PresentedSurface duplicate mon=" + std::to_string(monKey) +
                                    " gen=" + std::to_string(ps.key.surfaceGeneration) +
                                    " present=" + std::to_string(ps.presentCount));
                            }
                            if (stateChanged) {
                                dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                            }
                            ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                            return;
                        }
                    }
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;
            }

            case RoundlyIpcMsgType::TransferSurfaceCancel:
                if (is_authorized_daemon_pid(clientPid) &&
                    payload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                    RoundlySurfaceTransferPayload stp{};
                    std::memcpy(&stp, payload.data(), sizeof(stp));
                    bool ownedAndReleased = false;
                    bool unbindBoundSurface = false;
                    bool matchedPending = false;
                    bool matchedV2 = false;
                    {
                        std::lock_guard<std::mutex> lock(m_surfaceMutex);
                        auto it = m_pendingSurfacesByMonitor.find(stp.monitorIndex);
                        if (it != m_pendingSurfacesByMonitor.end() &&
                            reinterpret_cast<uint64_t>(it->second) == stp.surfaceHandleValue) {
                            if (it->second) CloseHandle(it->second);
                            m_pendingSurfacesByMonitor.erase(it);
                            m_pendingSurfaceBindingSerialByMonitor.erase(stp.monitorIndex);
                            m_lastAcceptedSurfaceHandleByMonitor.erase(stp.monitorIndex);
                            matchedPending = true;
                            ownedAndReleased = true;
                            if (!m_surfaceV2Tracker.has_monitor(stp.monitorIndex)) {
                                unbindBoundSurface = true;
                            }
                        } else {
                            auto acceptedIt = m_lastAcceptedSurfaceHandleByMonitor.find(stp.monitorIndex);
                            if (acceptedIt != m_lastAcceptedSurfaceHandleByMonitor.end() &&
                                acceptedIt->second == stp.surfaceHandleValue) {
                                m_lastAcceptedSurfaceHandleByMonitor.erase(acceptedIt);
                                ownedAndReleased = true;
                                unbindBoundSurface = true;
                            }
                        }
                        if (m_surfaceV2Tracker.has_monitor(stp.monitorIndex)) {
                            const TapSurfaceV2CancelResult v2Cancel =
                                m_surfaceV2Tracker.on_cancel(stp.monitorIndex, stp.surfaceHandleValue);
                            if (v2Cancel.owned) {
                                ownedAndReleased = true;
                                matchedV2 = true;
                                if (v2Cancel.unbindActiveSurface) {
                                    unbindBoundSurface = true;
                                }
                                if (v2Cancel.closePendingHandle && v2Cancel.pendingHandleValue != 0ull) {
                                    auto pit = m_pendingSurfacesByMonitor.find(stp.monitorIndex);
                                    if (pit != m_pendingSurfacesByMonitor.end() &&
                                        reinterpret_cast<uint64_t>(pit->second) ==
                                            v2Cancel.pendingHandleValue) {
                                        if (pit->second) CloseHandle(pit->second);
                                        m_pendingSurfacesByMonitor.erase(pit);
                                        m_pendingSurfaceBindingSerialByMonitor.erase(stp.monitorIndex);
                                    }
                                }
                            }
                        }
                        if (unbindBoundSurface) m_boundSurfacesByMonitor.erase(stp.monitorIndex);
                    }
                    if (matchedPending || ownedAndReleased) {
                        if (!matchedV2 || unbindBoundSurface || matchedPending) {
                            std::lock_guard<std::mutex> lock(m_motionMutex);
                            auto bindingIt = m_surfaceBindingByMonitor.find(stp.monitorIndex);
                            if (bindingIt != m_surfaceBindingByMonitor.end() &&
                                (bindingIt->second.handle_value() == stp.surfaceHandleValue ||
                                 bindingIt->second.pending() || unbindBoundSurface)) {
                                bindingIt->second.invalidate();
                            }
                            m_readySurfaceByMonitor.erase(stp.monitorIndex);
                            m_sourceSwitchByMonitor.erase(stp.monitorIndex);
                        }
                        ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                        dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                    } else {
                        ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                    }
                    break;
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;

            case RoundlyIpcMsgType::SetSelectorProfile:
                if (is_authorized_daemon_pid(clientPid) &&
                    payload.size() == sizeof(RoundlySelectorProfile)) {
                    RoundlySelectorProfile incoming{};
                    std::memcpy(&incoming, payload.data(), sizeof(incoming));
                    if (is_valid_selector_profile_payload(incoming)) {
                        bool signalHealth = false;
                        RoundlyRoleHealthPayload newHealth{};
                        {
                            std::lock_guard<std::mutex> lock(m_treeMutex);
                            m_selectorProfile = incoming;
                            std::unordered_set<uint64_t> departed;
                            for (const auto& [h, oldRole] : m_handleRole) {
                                (void)oldRole;
                                departed.insert(h);
                            }
                            m_roleHandles.clear();
                            m_handleRole.clear();
                            for (const auto& [h, nodeInfo] : m_treeIndex.nodes()) {
                                TaskbarNodeRole r = SelectorEngine::classify_node_with_profile(nodeInfo, m_treeIndex, m_selectorProfile);
                                if (r != TaskbarNodeRole::Unknown) {
                                    departed.erase(h);
                                    m_roleHandles[r].insert(h);
                                    m_handleRole[h] = r;
                                }
                            }
                            m_profileDepartedHandles.swap(departed);
                            signalHealth = queue_role_health_if_changed_locked(newHealth, true);
                        }
                        if (signalHealth && m_sendEvent) {
                            SetEvent(m_sendEvent);
                        }
                        m_loggedObserveHold.store(false, std::memory_order_release);
                        m_needResyncLiveObjects.store(true, std::memory_order_release);
                        queue_tap_log(std::string("Applied selector profile ") + ipc_fixed_string(incoming.profileId) +
                            " (rules=" + std::to_string(incoming.ruleCount) +
                            ", observe=" + std::to_string(newHealth.observationOnly) +
                            ", allowStyle=" + std::to_string(newHealth.stylingAllowed) + ")");
                        dispatch_to_ui([this]() { apply_current_config_on_ui_thread(); });
                        ov_send_msg(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, m_stopEvent, ioEvent);
                        return;
                    }
                }
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;

            default:
                ov_send_msg(pipe, RoundlyIpcMsgType::Error, nullptr, 0, m_stopEvent, ioEvent);
                break;
        }
    } catch (...) {
    }
}

} // namespace roundly::tap::detail
