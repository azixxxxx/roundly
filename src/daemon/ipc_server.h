#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace roundly::daemon {

struct DaemonIpcHandlers {
    std::function<RoundlyConfigSnapshot()> onGetConfig;
    std::function<bool(const RoundlyConfigSnapshot&)> onSetConfig;
    std::function<RoundlyStatusSnapshot()> onGetStatus;
    std::function<bool()> onResetTaskbar;
    std::function<bool(uint32_t presetIndex)> onApplyPreset;
    std::function<bool(const RoundlyLayoutFrame&)> onLayoutUpdate;
    std::function<bool(const RoundlySurfaceTransferPayload&)> onTransferSurfaceHandle;
    std::function<bool(uint32_t explorerPid)> onTapHeartbeat;
    std::function<bool()> onExitSafeMode;
    std::function<void(const std::string&)> onLogBatch;
    std::function<bool(const RoundlyRoleHealthPayload&)> onRoleHealth;
    std::function<bool(const RoundlyMonitorAppearancePayload&)> onSetMonitorAppearance;
    std::function<bool(const RoundlyWallpaperAnalysisChangedPayload&)> onWallpaperAnalysisChanged;
    std::function<bool(const RoundlyMonitorQueryPayload& query, RoundlyMonitorAppearancePayload& outAppearance, std::string& outError)> onGetMonitorAppearance;
    // Optional role/identity gate invoked before any state change; production daemon sets this.
    std::function<bool(DWORD clientPid, uint32_t msgType)> authorizeClient;
    std::function<bool(const RoundlyMotionPlanHeader&, const std::vector<RoundlyMotionPlanRecord>&)> onMotionPlan;
    std::function<bool(const RoundlyMotionPointerPayload&)> onMotionPointer;
    std::function<bool(const RoundlySurfaceStatePayload&)> onSurfaceState;
};

class DaemonIpcServer {
public:
    DaemonIpcServer() = default;
    ~DaemonIpcServer();

    DaemonIpcServer(const DaemonIpcServer&) = delete;
    DaemonIpcServer& operator=(const DaemonIpcServer&) = delete;

    bool start(const std::wstring& pipeName, DaemonIpcHandlers handlers);
    void stop();

    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    const std::wstring& pipe_name() const noexcept { return pipeName_; }
    // F2/P1-1C: Win32 error code from the failed first CreateNamedPipeW (0 on success).
    DWORD last_start_error() const noexcept { return lastStartError_.load(std::memory_order_acquire); }

private:
    void server_loop();
    void handle_client(HANDLE pipe, HANDLE nextConnectEvent);

    std::wstring pipeName_;
    DaemonIpcHandlers handlers_;
    CurrentUserSecurityAttributes secAttrs_;
    HANDLE stopEvent_ = nullptr;
    HANDLE readyEvent_ = nullptr;
    std::atomic<bool> running_{ false };
    std::atomic<bool> startSucceeded_{ false };
    std::atomic<DWORD> lastStartError_{ 0 };
    std::thread worker_;
};

// Synchronous client helper using roundly_ipc.h framing with a single overall deadline.
bool ipc_client_request(
    const std::wstring& pipeName,
    RoundlyIpcMsgType type,
    const void* payload,
    uint32_t payloadSize,
    RoundlyIpcHeader& outHdr,
    std::vector<uint8_t>& outPayload,
    DWORD waitTimeoutMs = 1500,
    IpcExpectedServer expectedServer = IpcExpectedServer::Any,
    DWORD expectedServerPid = 0,
    HANDLE stopEvent = nullptr);

struct IpcClientPoolStats {
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t reconnects = 0;
    size_t activeConnections = 0;
};

// R13: bounded persistent client pipe pool (daemon -> render / tap outbound IPC).
// Reuses healthy connections via PeekNamedPipe health check, transparently
// reconnects once on a broken pipe, and preserves full SDDL + server identity
// verification on every new connection.
class IpcClientPool {
public:
    static constexpr size_t kMaxPooledPipes = 8;
    static constexpr size_t kMaxHandlesPerPipe = 1;
    static constexpr uint64_t kIdleTtlMs = 30000;

    IpcClientPool() = default;
    ~IpcClientPool();

    IpcClientPool(const IpcClientPool&) = delete;
    IpcClientPool& operator=(const IpcClientPool&) = delete;

    bool request(
        const std::wstring& pipeName,
        RoundlyIpcMsgType type,
        const void* payload,
        uint32_t payloadSize,
        RoundlyIpcHeader& outHdr,
        std::vector<uint8_t>& outPayload,
        DWORD waitTimeoutMs = 1500,
        IpcExpectedServer expectedServer = IpcExpectedServer::Any,
        DWORD expectedServerPid = 0,
        HANDLE stopEvent = nullptr);

    void invalidate(const std::wstring& pipeName);
    void clear();
    IpcClientPoolStats stats();

private:
    struct PooledPipe {
        std::wstring pipeName;
        IpcExpectedServer expectedServer = IpcExpectedServer::Any;
        DWORD expectedServerPid = 0;
        HANDLE pipe = nullptr;
        HANDLE ioEvent = nullptr;
        DWORD verifiedServerPid = 0;
        ULONGLONG lastUsedTickMs = 0;
        uint64_t clearEpoch = 0;
        uint64_t pipeEpoch = 0;
    };

    void close_pipe(PooledPipe& slot) noexcept;
    void prune_expired_locked(ULONGLONG now) noexcept;
    uint64_t current_pipe_epoch_locked(const std::wstring& pipeName) const;
    void return_to_pool(PooledPipe& slot) noexcept;
    std::shared_ptr<std::timed_mutex> get_pipe_lock(const std::wstring& pipeName);

    mutable std::mutex mutex_;
    std::vector<PooledPipe> slots_;
    std::unordered_map<std::wstring, uint64_t> invalidateEpochs_;
    std::unordered_map<std::wstring, std::shared_ptr<std::timed_mutex>> pipeLocks_;
    uint64_t clearEpoch_ = 0;
    IpcClientPoolStats stats_{};
};

} // namespace roundly::daemon
