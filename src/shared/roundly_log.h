#pragma once

#include <Windows.h>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace roundly::log {

enum class LogLevel : uint8_t {
    Debug = 0,
    Info  = 1,
    Warn  = 2,
    Error = 3
};

// Pure canonical data directory resolver (testable without mutating process env/package state).
// Falls back to absolute tempDir\Roundly (or system Temp\Roundly), never relative ".".
std::wstring resolve_data_dir_from_inputs(
    const std::wstring& localAppData,
    const std::wstring& tempDir,
    const std::wstring& packageFamilyName,
    bool packageRootExists);

// Resolves physical writable Roundly data directory:
// - Packaged MSIX: %LOCALAPPDATA%\Packages\<PFN>\LocalCache\Local\Roundly
// - Unpackaged:    %LOCALAPPDATA%\Roundly (fallback: absolute %TEMP%\Roundly, never ".")
std::wstring resolve_data_dir();

// Non-blocking rotating file logger (ring queue + background writer thread).
// Intended for out-of-process services (roundlyd.exe, roundly_render.exe); never link into RoundlyTAP.dll.
class FileLogger {
public:
    static constexpr size_t kMaxQueuedLines = 1024;
    static constexpr size_t kMaxLineBytes = 16u * 1024u;
    static constexpr uint32_t kDefaultFlushTimeoutMs = 200u;
    static constexpr size_t kDefaultMaxFileBytes = 1024u * 1024u;
    static constexpr size_t kDefaultMaxFiles = 5;

    FileLogger() = default;
    ~FileLogger() { stop(); }

    FileLogger(const FileLogger&) = delete;
    FileLogger& operator=(const FileLogger&) = delete;

    bool start(
        const std::wstring& dir,
        const std::wstring& fileBaseName,
        size_t maxFileBytes = kDefaultMaxFileBytes,
        size_t maxFiles = kDefaultMaxFiles);

    void stop();

    void log(LogLevel level, const char* component, const std::string& utf8Msg);
    void log_raw_batch(const char* component, const std::string& utf8MultiLine);
    bool flush(uint32_t timeoutMs = kDefaultFlushTimeoutMs);

    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    uint64_t dropped_lines() const noexcept { return droppedLines_.load(std::memory_order_relaxed); }
    std::wstring current_log_path() const;

private:
    void enqueue_line(std::string&& line);
    void writer_main();
    void rotate_if_needed(size_t nextBytes);
    bool open_active_file();
    bool truncate_active_file();
    void close_active_file();

protected:
    // Isolated I/O seams let offline tests exercise short writes, hangs, and disk failures.
    virtual bool write_bytes(const char* data, DWORD size, DWORD& written) noexcept;
    virtual bool flush_bytes() noexcept;

    std::wstring dir_;
    std::wstring baseName_;
    size_t maxFileBytes_ = kDefaultMaxFileBytes;
    size_t maxFiles_ = kDefaultMaxFiles;

    HANDLE fileHandle_ = INVALID_HANDLE_VALUE;
    size_t currentBytes_ = 0;

    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::condition_variable flushCv_;
    std::deque<std::string> queue_;
    uint64_t queuedSeq_ = 0;
    uint64_t processedSeq_ = 0;
    uint64_t writtenSeq_ = 0;
    uint64_t failedSeq_ = 0;
    std::atomic<uint64_t> droppedLines_{ 0 };

    std::atomic<bool> stop_{ false };
    std::atomic<bool> running_{ false };
    std::thread worker_;
};

FileLogger& global_logger();

// Installs process crash handlers (SetUnhandledExceptionFilter, terminate, purecall, invalid_parameter),
// preloads dbghelp.dll / caches MiniDumpWriteDump, and prunes old dumps per component (keeping latest 5).
// Never call inside RoundlyTAP.dll.
void install_crash_handlers(const std::wstring& dumpDir, const std::wstring& componentName);

// Returns true if dbghelp.dll and MiniDumpWriteDump were preloaded by install_crash_handlers().
bool is_minidump_preloaded() noexcept;

// Prunes old minidumps matching <componentName>_*.dmp in dumpDir, keeping the latest maxKeep files.
// Returns the number of deleted dump files.
size_t prune_old_dumps_for_component(
    const std::wstring& dumpDir,
    const std::wstring& componentName,
    size_t maxKeep = 5);

} // namespace roundly::log
