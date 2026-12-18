#pragma once

#include "roundly_ipc.h"
#include "roundly_types.h"

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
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

private:
    void server_loop();
    void handle_client(HANDLE pipe);

    std::wstring pipeName_;
    DaemonIpcHandlers handlers_;
    CurrentUserSecurityAttributes secAttrs_;
    HANDLE stopEvent_ = nullptr;
    HANDLE readyEvent_ = nullptr;
    std::atomic<bool> running_{ false };
    std::atomic<bool> startSucceeded_{ false };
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

} // namespace roundly::daemon
