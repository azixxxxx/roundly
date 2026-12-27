#include "ipc_server.h"

#include <cstring>

namespace roundly::daemon {

namespace {

bool read_exact_ov(
    HANDLE pipe,
    void* dst,
    uint32_t bytes,
    HANDLE stopEvent,
    HANDLE ioEvent,
    ULONGLONG deadline,
    HANDLE yieldEvent = nullptr) {
    auto* out = static_cast<uint8_t*>(dst);
    uint32_t total = 0;
    while (total < bytes) {
        if (yieldEvent && total == 0 && WaitForSingleObject(yieldEvent, 0) == WAIT_OBJECT_0) {
            DWORD avail = 0;
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
                return false;
            }
        }
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD rd = 0;
        BOOL ok = ReadFile(pipe, out + total, bytes - total, &rd, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            if (yieldEvent && total == 0) {
                const ULONGLONG now = GetTickCount64();
                if (deadline <= now) {
                    CancelIoEx(pipe, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                    return false;
                }
                const ULONGLONG rem = deadline - now;
                const DWORD waitMs = (rem > 0xFFFFFFFFull) ? INFINITE : static_cast<DWORD>(rem);
                HANDLE waits[3] = { ioEvent, stopEvent, yieldEvent };
                const DWORD waitCount = stopEvent ? 3u : 2u;
                if (!stopEvent) waits[1] = yieldEvent;
                const DWORD w = WaitForMultipleObjects(waitCount, waits, FALSE, waitMs);
                if (w == WAIT_OBJECT_0) {
                    if (!GetOverlappedResult(pipe, &ov, &rd, FALSE)) {
                        return false;
                    }
                } else {
                    CancelIoEx(pipe, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                    return false;
                }
            } else if (!ipc_wait_overlapped_io(pipe, ov, deadline, stopEvent, rd)) {
                return false;
            }
        }
        if (rd == 0) return false;
        total += rd;
    }
    return true;
}

bool write_exact_ov(
    HANDLE pipe,
    const void* src,
    uint32_t bytes,
    HANDLE stopEvent,
    HANDLE ioEvent,
    ULONGLONG deadline) {
    const auto* in = static_cast<const uint8_t*>(src);
    uint32_t total = 0;
    while (total < bytes) {
        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;
        DWORD wr = 0;
        BOOL ok = WriteFile(pipe, in + total, bytes - total, &wr, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                return false;
            }
            if (!ipc_wait_overlapped_io(pipe, ov, deadline, stopEvent, wr)) {
                return false;
            }
        }
        if (wr == 0) return false;
        total += wr;
    }
    return true;
}

bool recv_msg_ov(
    HANDLE pipe,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    HANDLE stopEvent,
    HANDLE ioEvent,
    ULONGLONG deadline,
    HANDLE yieldEvent = nullptr) {
    if (!read_exact_ov(pipe, &outHdr, sizeof(outHdr), stopEvent, ioEvent, deadline, yieldEvent)) return false;
    const bool allowAnyVersion = is_version_agnostic_control_msg(outHdr.type);
    if (outHdr.magic != kIpcMagic ||
        (!allowAnyVersion && outHdr.version != kProtocolVersion) ||
        outHdr.payloadSize > kMaxIpcPayloadBytes) {
        return false;
    }
    try {
        outPayload.resize(outHdr.payloadSize);
    } catch (...) {
        return false;
    }
    if (outHdr.payloadSize > 0 &&
        !read_exact_ov(pipe, outPayload.data(), outHdr.payloadSize, stopEvent, ioEvent, deadline)) {
        return false;
    }
    return true;
}

bool send_msg_ov(
    HANDLE pipe,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    HANDLE stopEvent,
    HANDLE ioEvent,
    ULONGLONG deadline) {
    if (payloadSize > kMaxIpcPayloadBytes) return false;
    if (payloadSize > 0 && !payload) return false;
    RoundlyIpcHeader hdr{ kIpcMagic, kProtocolVersion, static_cast<uint32_t>(type), payloadSize };
    if (!write_exact_ov(pipe, &hdr, sizeof(hdr), stopEvent, ioEvent, deadline)) return false;
    if (payloadSize > 0 && !write_exact_ov(pipe, payload, payloadSize, stopEvent, ioEvent, deadline)) return false;
    return true;
}

struct ScopedKernelHandle {
    HANDLE h = nullptr;
    explicit ScopedKernelHandle(HANDLE value = nullptr) noexcept : h(value) {}
    ~ScopedKernelHandle() {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    ScopedKernelHandle(const ScopedKernelHandle&) = delete;
    ScopedKernelHandle& operator=(const ScopedKernelHandle&) = delete;
    HANDLE get() const noexcept { return h; }
};

bool do_ipc_roundtrip(
    HANDLE pipe,
    HANDLE ioEvent,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    ULONGLONG deadline,
    HANDLE stopEvent) noexcept {
    outPayload.clear();
    return ipc_send_message_overlapped(pipe, type, payload, payloadSize, ioEvent, deadline, stopEvent) &&
           ipc_recv_message_overlapped(pipe, outHdr, outPayload, ioEvent, deadline, stopEvent);
}

// Zero-spin named pipe connect with server identity verification.
// Transient pipe states use WaitNamedPipeW (BUSY) or a kernel wait with
// progressive 4/8/16/32 ms backoff (no Sleep/spin polling), aborting on stopEvent.
bool connect_pipe_verified(
    const std::wstring& pipeName,
    IpcExpectedServer expectedServer,
    DWORD expectedServerPid,
    ULONGLONG deadline,
    HANDLE stopEvent,
    HANDLE& outPipe,
    DWORD& outServerPid) noexcept {
    outPipe = INVALID_HANDLE_VALUE;
    outServerPid = 0;

    ScopedKernelHandle waitEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!waitEvent.get()) return false;

    uint32_t backoffMs = 4u;
    while (true) {
        if (stopEvent && WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
            return false;
        }
        HANDLE pipe = CreateFileW(
            pipeName.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            kIpcClientCreateFileFlags,
            nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            if (!ipc_verify_server_identity(pipe, expectedServer, expectedServerPid)) {
                CloseHandle(pipe);
                return false;
            }
            DWORD serverPid = 0;
            ipc_get_named_pipe_server_pid(pipe, serverPid);
            outPipe = pipe;
            outServerPid = serverPid;
            return true;
        }
        const DWORD err = GetLastError();
        const bool transientPipeError =
            err == ERROR_PIPE_BUSY ||
            err == ERROR_PIPE_NOT_CONNECTED ||
            err == ERROR_FILE_NOT_FOUND ||
            err == ERROR_NO_DATA;
        if (!transientPipeError) {
            return false;
        }
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            return false;
        }
        if (err == ERROR_PIPE_BUSY) {
            DWORD rem = static_cast<DWORD>((deadline - now > 100ull) ? 100ull : (deadline - now));
            if (WaitNamedPipeW(pipeName.c_str(), rem)) {
                backoffMs = 4u;
                continue;
            }
            const DWORD waitErr = GetLastError();
            if (waitErr != ERROR_FILE_NOT_FOUND && waitErr != ERROR_SEM_TIMEOUT) {
                return false;
            }
            now = GetTickCount64();
            if (now >= deadline) {
                return false;
            }
        }
        // Progressive kernel wait (never Sleep/spin).
        DWORD waitMs = backoffMs;
        const ULONGLONG remaining = deadline - now;
        if (static_cast<ULONGLONG>(waitMs) > remaining) {
            waitMs = static_cast<DWORD>(remaining);
        }
        bool stop = false;
        if (stopEvent) {
            HANDLE waits[2] = { waitEvent.get(), stopEvent };
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, waitMs);
            stop = (w == WAIT_OBJECT_0 + 1);
        } else {
            WaitForSingleObject(waitEvent.get(), waitMs);
        }
        if (stop) {
            return false;
        }
        backoffMs = (backoffMs < 32u) ? (backoffMs * 2u) : 32u;
    }
}

} // namespace

DaemonIpcServer::~DaemonIpcServer() {
    stop();
}

bool DaemonIpcServer::start(const std::wstring& pipeName, DaemonIpcHandlers handlers) {
    stop();

    if (pipeName.empty()) return false;
    if (!secAttrs_.init()) return false;

    pipeName_ = pipeName;
    handlers_ = std::move(handlers);

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    readyEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_ || !readyEvent_) {
        stop();
        return false;
    }

    startSucceeded_.store(false, std::memory_order_release);
    lastStartError_.store(0, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    worker_ = std::thread(&DaemonIpcServer::server_loop, this);
    WaitForSingleObject(readyEvent_, 5000);

    if (!startSucceeded_.load(std::memory_order_acquire)) {
        stop();
        return false;
    }
    return true;
}

void DaemonIpcServer::stop() {
    running_.store(false, std::memory_order_release);
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (readyEvent_) {
        CloseHandle(readyEvent_);
        readyEvent_ = nullptr;
    }
    secAttrs_.reset();
}

void DaemonIpcServer::server_loop() {
    struct ServerListenSlot {
        HANDLE pipe = INVALID_HANDLE_VALUE;
        HANDLE connectEvent = nullptr;
        std::unique_ptr<OVERLAPPED> ov;
        bool immediate = false;
        bool pendingConnect = false;

        ~ServerListenSlot() { close_safe(); }

        void swap_with(ServerListenSlot& other) noexcept {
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

    // F2/P1-1C: when daemon restarts within <500ms, the old pipe instance may still be
    // closing in explorer.exe (RoundlyTAP.dll client handle), causing CreateNamedPipeW
    // with FILE_FLAG_FIRST_PIPE_INSTANCE to fail with ERROR_ACCESS_DENIED. Retry up to
    // 30 times x 50ms (1500ms total), aborting immediately if stopEvent_ is signaled.
    auto create_pipe_instance = [&](bool firstInstance) -> HANDLE {
        const DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
            (firstInstance ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0u);
        HANDLE pipe = CreateNamedPipeW(
            pipeName_.c_str(),
            openMode,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            65536,
            65536,
            0,
            &secAttrs_.sa);
        if (pipe != INVALID_HANDLE_VALUE || !firstInstance) {
            return pipe;
        }
        // First-instance creation failed; retry on transient errors while a previous
        // daemon instance's pipe handle is still draining in the client process.
        DWORD lastErr = GetLastError();
        for (uint32_t attempt = 0; attempt < 30u; ++attempt) {
            if (lastErr != ERROR_ACCESS_DENIED && lastErr != ERROR_PIPE_BUSY) {
                break;
            }
            if (stopEvent_ && WaitForSingleObject(stopEvent_, 50) == WAIT_OBJECT_0) {
                lastStartError_.store(lastErr, std::memory_order_release);
                return INVALID_HANDLE_VALUE;
            }
            pipe = CreateNamedPipeW(
                pipeName_.c_str(),
                openMode,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                PIPE_UNLIMITED_INSTANCES,
                65536,
                65536,
                0,
                &secAttrs_.sa);
            if (pipe != INVALID_HANDLE_VALUE) {
                return pipe;
            }
            lastErr = GetLastError();
        }
        lastStartError_.store(lastErr, std::memory_order_release);
        return INVALID_HANDLE_VALUE;
    };

    auto arm_slot = [&](ServerListenSlot& slot, bool firstInstance) -> bool {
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

        HANDLE p = create_pipe_instance(firstInstance);
        if (p == INVALID_HANDLE_VALUE) {
            return false;
        }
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

    ServerListenSlot curSlot;
    ServerListenSlot nextSlot;
    if (!arm_slot(curSlot, true)) {
        // F2/P1-1C: lastStartError_ was already set by create_pipe_instance when
        // all retries were exhausted. If it is still 0, capture the current error.
        if (lastStartError_.load(std::memory_order_acquire) == 0u) {
            lastStartError_.store(GetLastError(), std::memory_order_release);
        }
        SetEvent(readyEvent_);
        return;
    }

    startSucceeded_.store(true, std::memory_order_release);
    SetEvent(readyEvent_);

    while (running_.load(std::memory_order_acquire)) {
        if (curSlot.pipe == INVALID_HANDLE_VALUE) {
            if (!arm_slot(curSlot, false)) {
                if (WaitForSingleObject(stopEvent_, 100) == WAIT_OBJECT_0) break;
                continue;
            }
        }

        BOOL connected = curSlot.immediate ? TRUE : FALSE;
        if (!connected && curSlot.pendingConnect) {
            HANDLE waits[2] = { stopEvent_, curSlot.connectEvent };
            DWORD waitRes = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (waitRes == WAIT_OBJECT_0) {
                CancelIoEx(curSlot.pipe, curSlot.ov.get());
                DWORD transferred = 0;
                GetOverlappedResult(curSlot.pipe, curSlot.ov.get(), &transferred, TRUE);
                curSlot.pendingConnect = false;
                break;
            }
            DWORD transferred = 0;
            connected = GetOverlappedResult(curSlot.pipe, curSlot.ov.get(), &transferred, FALSE);
            curSlot.pendingConnect = false;
        }

        if (connected) {
            // Pre-arm the next listening instance BEFORE servicing the current client so
            // the pipe never drops to 0 instances and waiting peers signal nextSlot.connectEvent.
            arm_slot(nextSlot, false);
            handle_client(curSlot.pipe, nextSlot.connectEvent);
            ipc_flush_pipe_bounded(curSlot.pipe, stopEvent_, kIpcFlushTimeoutMs);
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
}

void DaemonIpcServer::handle_client(HANDLE pipe, HANDLE nextConnectEvent) {
    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) return;
    ScopedKernelHandle ioGuard(ioEvent);

    DWORD clientPid = 0;
    const bool sameUserAndSession = ipc_verify_client_same_user_and_session(pipe, &clientPid);

    // Serve persistent connections (e.g. TAP outbound pipe) across bursts while yielding
    // immediately between messages whenever another peer connects on nextConnectEvent.
    uint32_t handledCount = 0u;
    while (running_.load(std::memory_order_acquire)) {
        const ULONGLONG recvDeadline = GetTickCount64() +
            (handledCount == 0u ? kIpcServerClientTimeoutMs : 250u);
        RoundlyIpcHeader reqHdr{};
        std::vector<uint8_t> reqPayload;
        HANDLE yieldEvt = (handledCount > 0u) ? nextConnectEvent : nullptr;
        if (!recv_msg_ov(pipe, reqHdr, reqPayload, stopEvent_, ioEvent, recvDeadline, yieldEvt)) {
            break;
        }
        const ULONGLONG deadline = GetTickCount64() + kIpcServerClientTimeoutMs;
        bool authorized = sameUserAndSession;
        if (authorized && handlers_.authorizeClient) {
            authorized = handlers_.authorizeClient(clientPid, reqHdr.type);
        }
        if (!authorized) {
            send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
            break;
        }
        ++handledCount;
        bool sendOk = false;
        const auto msgType = static_cast<RoundlyIpcMsgType>(reqHdr.type);
        switch (msgType) {
            case RoundlyIpcMsgType::Ping: {
                sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::GetConfig: {
                if (handlers_.onGetConfig) {
                    RoundlyConfigSnapshot cfg = handlers_.onGetConfig();
                    sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &cfg, sizeof(cfg), stopEvent_, ioEvent, deadline);
                } else {
                    sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                }
                break;
            }
            case RoundlyIpcMsgType::SetConfig: {
                bool ok = false;
                if (handlers_.onSetConfig && reqPayload.size() == sizeof(RoundlyConfigSnapshot)) {
                    RoundlyConfigSnapshot cfg{};
                    std::memcpy(&cfg, reqPayload.data(), sizeof(cfg));
                    if (cfg.protocolVersion == kProtocolVersion) {
                        ok = handlers_.onSetConfig(cfg);
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::GetStatus: {
                if (handlers_.onGetStatus) {
                    RoundlyStatusSnapshot st = handlers_.onGetStatus();
                    sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &st, sizeof(st), stopEvent_, ioEvent, deadline);
                } else {
                    sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                }
                break;
            }
            case RoundlyIpcMsgType::ResetTaskbar: {
                bool ok = handlers_.onResetTaskbar ? handlers_.onResetTaskbar() : false;
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::ApplyPreset: {
                bool ok = false;
                if (handlers_.onApplyPreset && reqPayload.size() == sizeof(uint32_t)) {
                    uint32_t presetIdx = 0;
                    std::memcpy(&presetIdx, reqPayload.data(), sizeof(uint32_t));
                    ok = handlers_.onApplyPreset(presetIdx);
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::LayoutUpdate: {
                bool ok = false;
                if (handlers_.onLayoutUpdate && reqPayload.size() == sizeof(RoundlyLayoutFrame)) {
                    RoundlyLayoutFrame frame{};
                    std::memcpy(&frame, reqPayload.data(), sizeof(frame));
                    if (frame.protocolVersion == kProtocolVersion && is_valid_layout_frame_shapes(frame)) {
                        ok = handlers_.onLayoutUpdate(frame);
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::TransferSurfaceHandle: {
                bool ok = false;
                if (handlers_.onTransferSurfaceHandle && reqPayload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                    RoundlySurfaceTransferPayload payload{};
                    std::memcpy(&payload, reqPayload.data(), sizeof(payload));
                    ok = handlers_.onTransferSurfaceHandle(payload);
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::TapHeartbeat: {
                uint32_t explorerPid = 0;
                if (reqPayload.size() >= sizeof(uint32_t)) {
                    std::memcpy(&explorerPid, reqPayload.data(), sizeof(uint32_t));
                }
                bool ok = handlers_.onTapHeartbeat ? handlers_.onTapHeartbeat(explorerPid) : false;
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::ExitSafeMode: {
                bool ok = handlers_.onExitSafeMode ? handlers_.onExitSafeMode() : false;
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::LogBatch: {
                bool ok = false;
                if (handlers_.onLogBatch && reqPayload.size() <= kMaxLogBatchPayloadBytes) {
                    std::string batch(
                        reinterpret_cast<const char*>(reqPayload.data()),
                        reqPayload.size());
                    handlers_.onLogBatch(batch);
                    ok = true;
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::RoleHealth: {
                bool ok = false;
                if (handlers_.onRoleHealth && reqPayload.size() == sizeof(RoundlyRoleHealthPayload)) {
                    RoundlyRoleHealthPayload health{};
                    std::memcpy(&health, reqPayload.data(), sizeof(health));
                    if (is_valid_role_health_payload(health)) {
                        ok = handlers_.onRoleHealth(health);
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::SetMonitorAppearance: {
                bool ok = false;
                if (handlers_.onSetMonitorAppearance && reqPayload.size() == sizeof(RoundlyMonitorAppearancePayload)) {
                    RoundlyMonitorAppearancePayload appearance{};
                    std::memcpy(&appearance, reqPayload.data(), sizeof(appearance));
                    if (is_valid_monitor_appearance_payload(appearance)) {
                        ok = handlers_.onSetMonitorAppearance(appearance);
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::WallpaperAnalysisChanged: {
                bool ok = false;
                if (handlers_.onWallpaperAnalysisChanged && reqPayload.size() == sizeof(RoundlyWallpaperAnalysisChangedPayload)) {
                    RoundlyWallpaperAnalysisChangedPayload changed{};
                    std::memcpy(&changed, reqPayload.data(), sizeof(changed));
                    if (changed.version == kAppearancePayloadVersion &&
                        changed.sizeBytes == sizeof(RoundlyWallpaperAnalysisChangedPayload)) {
                        ok = handlers_.onWallpaperAnalysisChanged(changed);
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::MotionCaps: {
                bool ok = true;
                if (!reqPayload.empty()) {
                    if (reqPayload.size() == sizeof(RoundlyMotionCapsPayload)) {
                        RoundlyMotionCapsPayload peerCaps{};
                        std::memcpy(&peerCaps, reqPayload.data(), sizeof(peerCaps));
                        ok = is_valid_motion_caps_payload(peerCaps);
                    } else {
                        ok = false;
                    }
                }
                if (ok) {
                    RoundlyMotionCapsPayload caps{};
                    caps.version = kMotionCapsVersion;
                    caps.flags = kMotionCapsFlagPlan | kMotionCapsFlagPointer | kMotionCapsFlagSurface;
                    sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &caps, sizeof(caps), stopEvent_, ioEvent, deadline);
                } else {
                    sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                }
                break;
            }
            case RoundlyIpcMsgType::MotionPlan: {
                bool ok = false;
                if (handlers_.onMotionPlan &&
                    reqPayload.size() >= sizeof(RoundlyMotionPlanHeader) &&
                    reqPayload.size() <= kMaxIpcPayloadBytes) {
                    RoundlyMotionPlanHeader header{};
                    std::memcpy(&header, reqPayload.data(), sizeof(header));
                    if (header.count <= kMotionMaxPlanRecords) {
                        const uint32_t expected = motion_plan_wire_size(header.count);
                        if (expected != 0u && reqPayload.size() == expected &&
                            is_valid_motion_plan_header(header)) {
                            std::vector<RoundlyMotionPlanRecord> records(header.count);
                            bool recordsOk = true;
                            if (header.count > 0u) {
                                std::memcpy(
                                    records.data(),
                                    reqPayload.data() + sizeof(header),
                                    static_cast<size_t>(header.count) * sizeof(RoundlyMotionPlanRecord));
                                for (const auto& r : records) {
                                    if (!is_valid_motion_plan_record(r)) {
                                        recordsOk = false;
                                        break;
                                    }
                                }
                            }
                            if (recordsOk) {
                                ok = handlers_.onMotionPlan(header, records);
                            }
                        }
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::MotionPointer: {
                bool ok = false;
                if (handlers_.onMotionPointer && reqPayload.size() == sizeof(RoundlyMotionPointerPayload)) {
                    RoundlyMotionPointerPayload pointer{};
                    std::memcpy(&pointer, reqPayload.data(), sizeof(pointer));
                    if (is_valid_motion_pointer(pointer)) {
                        ok = handlers_.onMotionPointer(pointer);
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::SurfaceState: {
                bool ok = false;
                if (handlers_.onSurfaceState && reqPayload.size() == sizeof(RoundlySurfaceStatePayload)) {
                    RoundlySurfaceStatePayload state{};
                    std::memcpy(&state, reqPayload.data(), sizeof(state));
                    if (is_valid_surface_state(state)) {
                        ok = handlers_.onSurfaceState(state);
                    }
                }
                sendOk = send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::GetMonitorAppearance: {
                RoundlyMonitorAppearancePayload resp{};
                std::string errCode = "INVALID_REQUEST";
                bool ok = false;
                if (handlers_.onGetMonitorAppearance && reqPayload.size() == sizeof(RoundlyMonitorQueryPayload)) {
                    RoundlyMonitorQueryPayload query{};
                    std::memcpy(&query, reqPayload.data(), sizeof(query));
                    if (query.version == kAppearancePayloadVersion &&
                        query.sizeBytes == sizeof(RoundlyMonitorQueryPayload)) {
                        errCode.clear();
                        ok = handlers_.onGetMonitorAppearance(query, resp, errCode);
                        if (!ok && errCode.empty()) {
                            errCode = "MONITOR_NOT_FOUND";
                        }
                    }
                }
                if (ok) {
                    sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &resp, sizeof(resp), stopEvent_, ioEvent, deadline);
                } else {
                    sendOk = send_msg_ov(
                        pipe,
                        RoundlyIpcMsgType::Error,
                        errCode.empty() ? nullptr : errCode.data(),
                        static_cast<uint32_t>(errCode.size()),
                        stopEvent_,
                        ioEvent,
                        deadline);
                }
                break;
            }
            default: {
                sendOk = send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
        }
        if (!sendOk) {
            break;
        }
    }
}

bool ipc_client_request(
    const std::wstring& pipeName,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    DWORD waitTimeoutMs,
    IpcExpectedServer expectedServer,
    DWORD expectedServerPid,
    HANDLE stopEvent) {
    const ULONGLONG deadline = GetTickCount64() + waitTimeoutMs;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD verifiedServerPid = 0;
    if (!connect_pipe_verified(
            pipeName,
            expectedServer,
            expectedServerPid,
            deadline,
            stopEvent,
            pipe,
            verifiedServerPid)) {
        return false;
    }
    (void)verifiedServerPid;
    ScopedKernelHandle pipeGuard(pipe);

    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) {
        return false;
    }
    ScopedKernelHandle ioGuard(ioEvent);

    return do_ipc_roundtrip(pipe, ioEvent, type, payload, payloadSize, outHdr, outPayload, deadline, stopEvent);
}

IpcClientPool::~IpcClientPool() {
    clear();
}

void IpcClientPool::close_pipe(PooledPipe& slot) noexcept {
    if (slot.pipe && slot.pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(slot.pipe);
    }
    if (slot.ioEvent) {
        CloseHandle(slot.ioEvent);
    }
    slot.pipe = nullptr;
    slot.ioEvent = nullptr;
    slot.verifiedServerPid = 0;
}

void IpcClientPool::prune_expired_locked(ULONGLONG now) noexcept {
    for (auto it = slots_.begin(); it != slots_.end();) {
        const ULONGLONG last = it->lastUsedTickMs;
        const bool expired = (now >= last) && ((now - last) > kIdleTtlMs);
        if (expired) {
            close_pipe(*it);
            it = slots_.erase(it);
        } else {
            ++it;
        }
    }
}

uint64_t IpcClientPool::current_pipe_epoch_locked(const std::wstring& pipeName) const {
    auto it = invalidateEpochs_.find(pipeName);
    return (it == invalidateEpochs_.end()) ? 0ull : it->second;
}

void IpcClientPool::return_to_pool(PooledPipe& slot) noexcept {
    if (!slot.pipe || !slot.ioEvent) {
        close_pipe(slot);
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (slot.clearEpoch != clearEpoch_ || slot.pipeEpoch != current_pipe_epoch_locked(slot.pipeName)) {
        close_pipe(slot);
        return;
    }
    const ULONGLONG now = GetTickCount64();
    prune_expired_locked(now);
    size_t total = 0;
    size_t perPipe = 0;
    for (const auto& s : slots_) {
        ++total;
        if (s.pipeName == slot.pipeName) {
            ++perPipe;
        }
    }
    if (total >= kMaxPooledPipes || perPipe >= kMaxHandlesPerPipe) {
        close_pipe(slot);
        return;
    }
    slot.lastUsedTickMs = now;
    slots_.push_back(slot);
    slot.pipe = nullptr;
    slot.ioEvent = nullptr;
}

void IpcClientPool::invalidate(const std::wstring& pipeName) {
    std::lock_guard<std::mutex> lock(mutex_);
    invalidateEpochs_[pipeName] = current_pipe_epoch_locked(pipeName) + 1ull;
    for (auto it = slots_.begin(); it != slots_.end();) {
        if (it->pipeName == pipeName) {
            close_pipe(*it);
            it = slots_.erase(it);
        } else {
            ++it;
        }
    }
}

void IpcClientPool::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++clearEpoch_;
    for (auto& slot : slots_) {
        close_pipe(slot);
    }
    slots_.clear();
}

IpcClientPoolStats IpcClientPool::stats() {
    std::lock_guard<std::mutex> lock(mutex_);
    prune_expired_locked(GetTickCount64());
    IpcClientPoolStats out = stats_;
    out.activeConnections = slots_.size();
    return out;
}

std::shared_ptr<std::timed_mutex> IpcClientPool::get_pipe_lock(const std::wstring& pipeName) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& mtx = pipeLocks_[pipeName];
    if (!mtx) {
        mtx = std::make_shared<std::timed_mutex>();
    }
    return mtx;
}

bool IpcClientPool::request(
    const std::wstring& pipeName,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    DWORD waitTimeoutMs,
    IpcExpectedServer expectedServer,
    DWORD expectedServerPid,
    HANDLE stopEvent) {
    // Enforce 1 serialized persistent connection per pipe name with bounded lock wait
    // so short-budget motion requests (50/150 ms) never stall unboundedly behind slower
    // analysis/surface calls.
    const ULONGLONG deadline = GetTickCount64() + waitTimeoutMs;
    outPayload.clear();

    std::shared_ptr<std::timed_mutex> pipeLock = get_pipe_lock(pipeName);
    std::unique_lock<std::timed_mutex> pipeGuard(*pipeLock, std::defer_lock);
    if (!pipeGuard.try_lock_for(std::chrono::milliseconds(waitTimeoutMs))) {
        return false;
    }
    if (GetTickCount64() >= deadline) {
        return false;
    }

    PooledPipe borrowed{};
    bool haveBorrowed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const ULONGLONG now = GetTickCount64();
        prune_expired_locked(now);
        for (auto it = slots_.begin(); it != slots_.end(); ++it) {
            if (it->pipeName == pipeName &&
                it->expectedServer == expectedServer &&
                it->expectedServerPid == expectedServerPid) {
                borrowed = *it;
                slots_.erase(it);
                haveBorrowed = true;
                break;
            }
        }
    }

    if (haveBorrowed) {
        DWORD avail = 0;
        const BOOL peekOk = PeekNamedPipe(borrowed.pipe, nullptr, 0, nullptr, &avail, nullptr);
        if (!peekOk || avail != 0) {
            close_pipe(borrowed);
            haveBorrowed = false;
            std::lock_guard<std::mutex> lock(mutex_);
            ++stats_.reconnects;
        } else {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++stats_.hits;
            }
            if (do_ipc_roundtrip(
                    borrowed.pipe,
                    borrowed.ioEvent,
                    type,
                    payload,
                    payloadSize,
                    outHdr,
                    outPayload,
                    deadline,
                    stopEvent)) {
                return_to_pool(borrowed);
                return true;
            }
            // Live handle raced with server disconnect: close and reconnect once.
            close_pipe(borrowed);
            haveBorrowed = false;
            outPayload.clear();
            std::lock_guard<std::mutex> lock(mutex_);
            ++stats_.reconnects;
        }
    }

    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) {
        return false;
    }
    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD verifiedPid = 0;
    if (!connect_pipe_verified(
            pipeName,
            expectedServer,
            expectedServerPid,
            deadline,
            stopEvent,
            pipe,
            verifiedPid)) {
        return false;
    }
    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) {
        CloseHandle(pipe);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++stats_.misses;
    }
    PooledPipe fresh{};
    fresh.pipeName = pipeName;
    fresh.expectedServer = expectedServer;
    fresh.expectedServerPid = expectedServerPid;
    fresh.pipe = pipe;
    fresh.ioEvent = ioEvent;
    fresh.verifiedServerPid = verifiedPid;
    fresh.lastUsedTickMs = GetTickCount64();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fresh.clearEpoch = clearEpoch_;
        fresh.pipeEpoch = current_pipe_epoch_locked(pipeName);
    }
    if (!do_ipc_roundtrip(
            fresh.pipe,
            fresh.ioEvent,
            type,
            payload,
            payloadSize,
            outHdr,
            outPayload,
            deadline,
            stopEvent)) {
        close_pipe(fresh);
        return false;
    }
    return_to_pool(fresh);
    return true;
}

} // namespace roundly::daemon
