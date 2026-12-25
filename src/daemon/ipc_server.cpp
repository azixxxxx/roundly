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
    ULONGLONG deadline) {
    auto* out = static_cast<uint8_t*>(dst);
    uint32_t total = 0;
    while (total < bytes) {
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
            if (!ipc_wait_overlapped_io(pipe, ov, deadline, stopEvent, rd)) {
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
    ULONGLONG deadline) {
    if (!read_exact_ov(pipe, &outHdr, sizeof(outHdr), stopEvent, ioEvent, deadline)) return false;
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
            FILE_FLAG_OVERLAPPED,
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
    HANDLE connectEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!connectEvent) {
        SetEvent(readyEvent_);
        return;
    }

    auto create_pipe_instance = [&]() -> HANDLE {
        return CreateNamedPipeW(
            pipeName_.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            65536,
            65536,
            0,
            &secAttrs_.sa);
    };

    HANDLE pipe = create_pipe_instance();
    if (pipe == INVALID_HANDLE_VALUE) {
        CloseHandle(connectEvent);
        SetEvent(readyEvent_);
        return;
    }

    startSucceeded_.store(true, std::memory_order_release);
    SetEvent(readyEvent_);

    while (running_.load(std::memory_order_acquire)) {
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = create_pipe_instance();
            if (pipe == INVALID_HANDLE_VALUE) {
                if (WaitForSingleObject(stopEvent_, 100) == WAIT_OBJECT_0) break;
                continue;
            }
        }

        ResetEvent(connectEvent);
        OVERLAPPED ov{};
        ov.hEvent = connectEvent;

        BOOL connected = ConnectNamedPipe(pipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = { stopEvent_, connectEvent };
                DWORD waitRes = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (waitRes == WAIT_OBJECT_0) {
                    CancelIoEx(pipe, &ov);
                    break;
                }
                DWORD transferred = 0;
                connected = GetOverlappedResult(pipe, &ov, &transferred, FALSE);
            }
        }

        if (connected) {
            // Create the next listening instance BEFORE servicing/closing the current one
            // so the pipe name never drops to 0 instances (preventing ERROR_FILE_NOT_FOUND races).
            HANDLE nextPipe = create_pipe_instance();
            handle_client(pipe);
            ipc_flush_pipe_bounded(pipe, stopEvent_, kIpcFlushTimeoutMs);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            pipe = nextPipe;
        } else {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
    }

    if (pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe);
    }
    CloseHandle(connectEvent);
}

void DaemonIpcServer::handle_client(HANDLE pipe) {
    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) return;

    const ULONGLONG deadline = GetTickCount64() + kIpcServerClientTimeoutMs;
    RoundlyIpcHeader reqHdr{};
    std::vector<uint8_t> reqPayload;
    if (recv_msg_ov(pipe, reqHdr, reqPayload, stopEvent_, ioEvent, deadline)) {
        DWORD clientPid = 0;
        const bool sameUserAndSession = ipc_verify_client_same_user_and_session(pipe, &clientPid);
        bool authorized = sameUserAndSession;
        if (authorized && handlers_.authorizeClient) {
            authorized = handlers_.authorizeClient(clientPid, reqHdr.type);
        }
        if (!authorized) {
            send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
            CloseHandle(ioEvent);
            return;
        }
        const auto msgType = static_cast<RoundlyIpcMsgType>(reqHdr.type);
        switch (msgType) {
            case RoundlyIpcMsgType::Ping: {
                send_msg_ov(pipe, RoundlyIpcMsgType::Ack, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::GetConfig: {
                if (handlers_.onGetConfig) {
                    RoundlyConfigSnapshot cfg = handlers_.onGetConfig();
                    send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &cfg, sizeof(cfg), stopEvent_, ioEvent, deadline);
                } else {
                    send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::GetStatus: {
                if (handlers_.onGetStatus) {
                    RoundlyStatusSnapshot st = handlers_.onGetStatus();
                    send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &st, sizeof(st), stopEvent_, ioEvent, deadline);
                } else {
                    send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                }
                break;
            }
            case RoundlyIpcMsgType::ResetTaskbar: {
                bool ok = handlers_.onResetTaskbar ? handlers_.onResetTaskbar() : false;
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::ApplyPreset: {
                bool ok = false;
                if (handlers_.onApplyPreset && reqPayload.size() == sizeof(uint32_t)) {
                    uint32_t presetIdx = 0;
                    std::memcpy(&presetIdx, reqPayload.data(), sizeof(uint32_t));
                    ok = handlers_.onApplyPreset(presetIdx);
                }
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::TransferSurfaceHandle: {
                bool ok = false;
                if (handlers_.onTransferSurfaceHandle && reqPayload.size() == sizeof(RoundlySurfaceTransferPayload)) {
                    RoundlySurfaceTransferPayload payload{};
                    std::memcpy(&payload, reqPayload.data(), sizeof(payload));
                    ok = handlers_.onTransferSurfaceHandle(payload);
                }
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::TapHeartbeat: {
                uint32_t explorerPid = 0;
                if (reqPayload.size() >= sizeof(uint32_t)) {
                    std::memcpy(&explorerPid, reqPayload.data(), sizeof(uint32_t));
                }
                bool ok = handlers_.onTapHeartbeat ? handlers_.onTapHeartbeat(explorerPid) : false;
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
            case RoundlyIpcMsgType::ExitSafeMode: {
                bool ok = handlers_.onExitSafeMode ? handlers_.onExitSafeMode() : false;
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                    send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &caps, sizeof(caps), stopEvent_, ioEvent, deadline);
                } else {
                    send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                send_msg_ov(pipe, ok ? RoundlyIpcMsgType::Ack : RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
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
                    send_msg_ov(pipe, RoundlyIpcMsgType::Ack, &resp, sizeof(resp), stopEvent_, ioEvent, deadline);
                } else {
                    send_msg_ov(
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
                send_msg_ov(pipe, RoundlyIpcMsgType::Error, nullptr, 0, stopEvent_, ioEvent, deadline);
                break;
            }
        }
    }

    CloseHandle(ioEvent);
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
    const ULONGLONG deadline = GetTickCount64() + waitTimeoutMs;
    outPayload.clear();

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
