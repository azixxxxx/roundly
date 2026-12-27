#include "roundly_log.h"

#include <ShlObj.h>
#include <DbgHelp.h>
#include <crtdbg.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <vector>

namespace roundly::log {

namespace {

bool ensure_dir_recursive(const std::wstring& dirPath) {
    if (dirPath.empty()) return false;
    DWORD attrs = GetFileAttributesW(dirPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return true;
    }

    std::wstring cur;
    cur.reserve(dirPath.size());
    for (size_t i = 0; i < dirPath.size(); ++i) {
        wchar_t ch = dirPath[i];
        cur.push_back(ch);
        if (ch == L'\\' || ch == L'/' || i + 1 == dirPath.size()) {
            if (cur.size() <= 3 && cur.find(L':') != std::wstring::npos) {
                continue;
            }
            if (!cur.empty() && (cur.back() == L'\\' || cur.back() == L'/')) {
                if (cur.size() == 1 || (cur.size() == 2 && cur[0] == L'\\')) continue;
            }
            DWORD a = GetFileAttributesW(cur.c_str());
            if (a == INVALID_FILE_ATTRIBUTES) {
                if (!CreateDirectoryW(cur.c_str(), nullptr)) {
                    DWORD err = GetLastError();
                    if (err != ERROR_ALREADY_EXISTS) {
                        return false;
                    }
                }
            }
        }
    }
    attrs = GetFileAttributesW(dirPath.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

void strip_trailing_separators(std::wstring& path) {
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    if (path.size() == 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) {
        // Keep drive root like C:\ as C: only if appending \Roundly -> C:\Roundly
        path.pop_back();
    }
}

std::wstring query_local_appdata_dir() {
    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) && raw) {
        out = raw;
        CoTaskMemFree(raw);
    }
    if (out.empty()) {
        wchar_t buf[MAX_PATH * 2]{};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
        if (n > 0 && n < std::size(buf)) {
            out.assign(buf, n);
        }
    }
    strip_trailing_separators(out);
    return out;
}

std::wstring query_absolute_temp_dir() {
    wchar_t tmp[MAX_PATH * 2]{};
    DWORD n = GetTempPathW(static_cast<DWORD>(std::size(tmp)), tmp);
    std::wstring out;
    if (n > 0 && n < std::size(tmp)) {
        out.assign(tmp, n);
    }
    if (out.empty()) {
        wchar_t winDir[MAX_PATH]{};
        UINT wn = GetWindowsDirectoryW(winDir, static_cast<UINT>(std::size(winDir)));
        if (wn > 0 && wn < std::size(winDir)) {
            out.assign(winDir, wn);
            strip_trailing_separators(out);
            out += L"\\Temp";
        } else {
            out = L"C:\\Windows\\Temp";
        }
    }
    strip_trailing_separators(out);
    return out;
}

const char* level_tag(LogLevel lvl) noexcept {
    switch (lvl) {
        case LogLevel::Debug: return "DBG";
        case LogLevel::Info:  return "INF";
        case LogLevel::Warn:  return "WRN";
        case LogLevel::Error: return "ERR";
        default:              return "INF";
    }
}

std::string format_timestamp_prefix() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[40]{};
    std::snprintf(
        buf,
        sizeof(buf),
        "%04u-%02u-%02u %02u:%02u:%02u.%03u",
        st.wYear,
        st.wMonth,
        st.wDay,
        st.wHour,
        st.wMinute,
        st.wSecond,
        st.wMilliseconds);
    return std::string(buf);
}

std::string sanitize_single_line(std::string s) {
    for (char& ch : s) {
        if (ch == '\r' || ch == '\n') ch = ' ';
    }
    return s;
}

using PFN_MiniDumpWriteDump = BOOL(WINAPI*)(
    HANDLE hProcess,
    DWORD ProcessId,
    HANDLE hFile,
    MINIDUMP_TYPE DumpType,
    PMINIDUMP_EXCEPTION_INFORMATION ExceptionParam,
    PMINIDUMP_USER_STREAM_INFORMATION UserStreamParam,
    PMINIDUMP_CALLBACK_INFORMATION CallbackParam);

using PFN_GetCurrentPackageFamilyName = LONG(WINAPI*)(UINT32* packageFamilyNameLength, PWSTR packageFamilyName);

wchar_t g_dumpDirBuf[MAX_PATH * 2]{};
wchar_t g_dumpComponentBuf[128]{};
std::atomic<bool> g_dumpInProgress{ false };
std::atomic<HMODULE> g_dbgHelpModule{ nullptr };
std::atomic<PFN_MiniDumpWriteDump> g_miniDumpWriteDump{ nullptr };

std::wstring sanitize_component_prefix(const std::wstring& componentName) {
    std::wstring out;
    out.reserve(componentName.size());
    for (wchar_t c : componentName) {
        if ((c >= L'0' && c <= L'9') ||
            (c >= L'a' && c <= L'z') ||
            (c >= L'A' && c <= L'Z') ||
            c == L'_' || c == L'-' || c == L'.') {
            out.push_back(c);
        }
    }
    return out.empty() ? L"roundly" : out;
}

void write_minidump_internal(EXCEPTION_POINTERS* ep) noexcept {
    if (g_dumpInProgress.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    auto pDump = g_miniDumpWriteDump.load(std::memory_order_acquire);
    if (pDump != nullptr && g_dumpDirBuf[0] != L'\0') {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t fullPath[MAX_PATH * 2 + 160]{};
        const wchar_t* comp = (g_dumpComponentBuf[0] != L'\0') ? g_dumpComponentBuf : L"roundly";
        const int written = swprintf_s(
            fullPath,
            L"%ls\\%ls_%04u%02u%02u_%02u%02u%02u_%lu.dmp",
            g_dumpDirBuf,
            comp,
            st.wYear,
            st.wMonth,
            st.wDay,
            st.wHour,
            st.wMinute,
            st.wSecond,
            GetCurrentProcessId());
        if (written > 0) {
            HANDLE hFile = CreateFileW(
                fullPath,
                GENERIC_WRITE,
                0,
                nullptr,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
            if (hFile != INVALID_HANDLE_VALUE) {
                MINIDUMP_EXCEPTION_INFORMATION mei{};
                mei.ThreadId = GetCurrentThreadId();
                mei.ExceptionPointers = ep;
                mei.ClientPointers = FALSE;
                const auto dumpType = static_cast<MINIDUMP_TYPE>(
                    MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
                pDump(
                    GetCurrentProcess(),
                    GetCurrentProcessId(),
                    hFile,
                    dumpType,
                    ep ? &mei : nullptr,
                    nullptr,
                    nullptr);
                CloseHandle(hFile);
            }
        }
    }
    g_dumpInProgress.store(false, std::memory_order_release);
}

LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* ep) {
    // P0-H3: write minidump FIRST before touching logger locks or flushing.
    write_minidump_internal(ep);
    global_logger().log(LogLevel::Error, "crash", "Unhandled structured exception captured; minidump written");
    (void)global_logger().flush(FileLogger::kDefaultFlushTimeoutMs);
    return EXCEPTION_EXECUTE_HANDLER;
}

void write_synthetic_dump_and_abort(DWORD code, const char* reason) {
    // P0-H3: capture context and write minidump FIRST before touching logger.
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = code;
    rec.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
    EXCEPTION_POINTERS ep{ &rec, &ctx };
    write_minidump_internal(&ep);

    global_logger().log(LogLevel::Error, "crash", reason ? reason : "Fatal CRT error");
    (void)global_logger().flush(FileLogger::kDefaultFlushTimeoutMs);
    std::abort();
}

void roundly_terminate_handler() {
    write_synthetic_dump_and_abort(0xE0524E44u, "std::terminate invoked");
}

void roundly_purecall_handler() {
    write_synthetic_dump_and_abort(0xE0524E45u, "_purecall invoked");
}

void roundly_invalid_param_handler(
    const wchar_t* /*expr*/,
    const wchar_t* /*func*/,
    const wchar_t* /*file*/,
    unsigned int /*line*/,
    uintptr_t /*reserved*/) {
    write_synthetic_dump_and_abort(0xE0524E46u, "CRT invalid parameter invoked");
}

} // namespace

std::wstring resolve_data_dir_from_inputs(
    const std::wstring& localAppData,
    const std::wstring& tempDir,
    const std::wstring& packageFamilyName,
    bool packageRootExists) {
    std::wstring base = localAppData;
    strip_trailing_separators(base);
    if (base.empty()) {
        base = tempDir;
        strip_trailing_separators(base);
    }
    if (base.empty()) {
        base = query_absolute_temp_dir();
    }
    if (!packageFamilyName.empty() && packageRootExists) {
        return base + L"\\Packages\\" + packageFamilyName + L"\\LocalCache\\Local\\Roundly";
    }
    return base + L"\\Roundly";
}

std::wstring resolve_data_dir() {
    const std::wstring localAppData = query_local_appdata_dir();
    const std::wstring tempDir = localAppData.empty() ? query_absolute_temp_dir() : std::wstring{};

    std::wstring family;
    bool packageRootExists = false;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32) {
        auto pGetFamily = reinterpret_cast<PFN_GetCurrentPackageFamilyName>(
            GetProcAddress(k32, "GetCurrentPackageFamilyName"));
        if (pGetFamily) {
            UINT32 len = 0;
            LONG rc = pGetFamily(&len, nullptr);
            if (rc == ERROR_INSUFFICIENT_BUFFER && len > 0) {
                family.assign(len, L'\0');
                rc = pGetFamily(&len, family.data());
                if (rc == ERROR_SUCCESS && len > 0) {
                    if (!family.empty() && family.back() == L'\0') {
                        family.pop_back();
                    }
                    const std::wstring effectiveBase = localAppData.empty() ? tempDir : localAppData;
                    if (!effectiveBase.empty()) {
                        const std::wstring packagedRoot = effectiveBase + L"\\Packages\\" + family;
                        const DWORD rootAttrs = GetFileAttributesW(packagedRoot.c_str());
                        packageRootExists =
                            (rootAttrs != INVALID_FILE_ATTRIBUTES) &&
                            ((rootAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
                    }
                } else {
                    family.clear();
                }
            }
        }
    }
    return resolve_data_dir_from_inputs(localAppData, tempDir, family, packageRootExists);
}

bool FileLogger::start(
    const std::wstring& dir,
    const std::wstring& fileBaseName,
    size_t maxFileBytes,
    size_t maxFiles) {
    stop();

    if (dir.empty() || fileBaseName.empty()) return false;
    if (!ensure_dir_recursive(dir)) return false;

    dir_ = dir;
    baseName_ = fileBaseName;
    maxFileBytes_ = (maxFileBytes >= 256) ? maxFileBytes : 256;
    maxFiles_ = (maxFiles >= 1) ? maxFiles : 1;

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.clear();
        queuedSeq_ = 0;
        processedSeq_ = 0;
        writtenSeq_ = 0;
        failedSeq_ = 0;
    }
    droppedLines_.store(0, std::memory_order_relaxed);

    if (!open_active_file()) {
        return false;
    }

    stop_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    worker_ = std::thread([this]() { writer_main(); });
    return true;
}

void FileLogger::stop() {
    if (running_.load(std::memory_order_acquire)) {
        (void)flush(kDefaultFlushTimeoutMs);
    }
    stop_.store(true, std::memory_order_release);
    queueCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false, std::memory_order_release);
    close_active_file();
}

std::wstring FileLogger::current_log_path() const {
    if (dir_.empty() || baseName_.empty()) return {};
    return dir_ + L"\\" + baseName_ + L".log";
}

void FileLogger::log(LogLevel level, const char* component, const std::string& utf8Msg) {
    if (!running_.load(std::memory_order_acquire)) return;

    const char* comp = (component && *component) ? component : "core";
    std::string line = format_timestamp_prefix();
    line += " [";
    line += level_tag(level);
    line += "] [";
    line += comp;
    line += "] ";

    static constexpr char kTruncatedSuffix[] = "...[truncated]";
    constexpr size_t kCrlfBytes = 2u;
    const size_t maxPayload = (kMaxLineBytes > line.size() + kCrlfBytes)
        ? (kMaxLineBytes - line.size() - kCrlfBytes)
        : 0u;

    if (utf8Msg.size() > maxPayload) {
        constexpr size_t kSuffixLen = sizeof(kTruncatedSuffix) - 1u;
        const size_t keepLen = (maxPayload > kSuffixLen) ? (maxPayload - kSuffixLen) : 0u;
        line += sanitize_single_line(utf8Msg.substr(0, keepLen));
        if (maxPayload >= kSuffixLen) {
            line += kTruncatedSuffix;
        }
    } else {
        line += sanitize_single_line(utf8Msg);
    }
    line += "\r\n";

    enqueue_line(std::move(line));
}

void FileLogger::log_raw_batch(const char* component, const std::string& utf8MultiLine) {
    if (!running_.load(std::memory_order_acquire) || utf8MultiLine.empty()) return;

    size_t pos = 0;
    while (pos < utf8MultiLine.size()) {
        size_t end = utf8MultiLine.find('\n', pos);
        if (end == std::string::npos) end = utf8MultiLine.size();
        std::string item = utf8MultiLine.substr(pos, end - pos);
        if (!item.empty() && item.back() == '\r') {
            item.pop_back();
        }
        if (!item.empty()) {
            log(LogLevel::Info, component, item);
        }
        pos = end + 1;
    }
}

bool FileLogger::flush(uint32_t timeoutMs) {
    if (!running_.load(std::memory_order_acquire)) return false;
    std::unique_lock<std::mutex> lock(queueMutex_);
    const uint64_t target = queuedSeq_;
    if (target == 0) return true;
    queueCv_.notify_all();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    const bool completed = flushCv_.wait_until(lock, deadline, [this, target]() {
        return stop_.load(std::memory_order_acquire) || writtenSeq_ >= target || failedSeq_ >= target;
    });
    if (!completed) {
        return false;
    }
    return !stop_.load(std::memory_order_acquire) && writtenSeq_ >= target;
}

void FileLogger::enqueue_line(std::string&& line) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (queue_.size() >= kMaxQueuedLines) {
            queue_.pop_front();
            droppedLines_.fetch_add(1, std::memory_order_relaxed);
        }
        queue_.push_back(std::move(line));
        ++queuedSeq_;
    }
    queueCv_.notify_one();
}

bool FileLogger::open_active_file() {
    close_active_file();
    std::wstring path = current_log_path();
    fileHandle_ = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (fileHandle_ == INVALID_HANDLE_VALUE) {
        currentBytes_ = 0;
        return false;
    }
    LARGE_INTEGER sz{};
    if (GetFileSizeEx(fileHandle_, &sz) && sz.QuadPart >= 0) {
        currentBytes_ = static_cast<size_t>(sz.QuadPart);
    } else {
        currentBytes_ = 0;
    }
    SetFilePointer(fileHandle_, 0, nullptr, FILE_END);
    return true;
}

bool FileLogger::truncate_active_file() {
    if (fileHandle_ == INVALID_HANDLE_VALUE) {
        if (!open_active_file()) {
            return false;
        }
    }
    LARGE_INTEGER zero{};
    if (SetFilePointerEx(fileHandle_, zero, nullptr, FILE_BEGIN) && SetEndOfFile(fileHandle_)) {
        currentBytes_ = 0;
        return true;
    }
    return false;
}

void FileLogger::close_active_file() {
    if (fileHandle_ != INVALID_HANDLE_VALUE) {
        (void)flush_bytes();
        CloseHandle(fileHandle_);
        fileHandle_ = INVALID_HANDLE_VALUE;
    }
}

bool FileLogger::write_bytes(const char* data, DWORD size, DWORD& written) noexcept {
    return WriteFile(fileHandle_, data, size, &written, nullptr) != FALSE;
}

bool FileLogger::flush_bytes() noexcept {
    return FlushFileBuffers(fileHandle_) != FALSE;
}

void FileLogger::rotate_if_needed(size_t nextBytes) {
    if (fileHandle_ == INVALID_HANDLE_VALUE) {
        open_active_file();
    }
    if (currentBytes_ == 0 || (currentBytes_ + nextBytes) <= maxFileBytes_) {
        return;
    }

    close_active_file();

    const std::wstring activePath = current_log_path();
    if (maxFiles_ <= 1) {
        if (!DeleteFileW(activePath.c_str())) {
            (void)truncate_active_file();
            return;
        }
        open_active_file();
        return;
    }

    // Remove oldest (maxFiles_ - 1) and shift .(i-1) -> .i
    const std::wstring oldest = activePath + L"." + std::to_wstring(maxFiles_ - 1);
    DeleteFileW(oldest.c_str());

    for (size_t i = maxFiles_ - 1; i >= 2; --i) {
        const std::wstring src = activePath + L"." + std::to_wstring(i - 1);
        const std::wstring dst = activePath + L"." + std::to_wstring(i);
        if (GetFileAttributesW(src.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                DeleteFileW(dst.c_str());
                (void)MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        }
    }

    const std::wstring firstArchive = activePath + L".1";
    if (!MoveFileExW(activePath.c_str(), firstArchive.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        // P0-H3: rotation failed (e.g., locked by reader/AV); truncate in place so logs stay bounded.
        (void)truncate_active_file();
        return;
    }

    open_active_file();
}

void FileLogger::writer_main() {
    try {
        while (true) {
            std::deque<std::string> batch;
            uint64_t batchEndSeq = 0;
            {
                std::unique_lock<std::mutex> lock(queueMutex_);
                queueCv_.wait(lock, [this]() {
                    return stop_.load(std::memory_order_acquire) || !queue_.empty();
                });
                if (queue_.empty() && stop_.load(std::memory_order_acquire)) {
                    flushCv_.notify_all();
                    break;
                }
                batch.swap(queue_);
                batchEndSeq = queuedSeq_;
            }

            bool batchFailed = false;
            try {
                for (const std::string& line : batch) {
                    rotate_if_needed(line.size());
                    if (fileHandle_ != INVALID_HANDLE_VALUE) {
                        DWORD written = 0;
                        if (write_bytes(line.data(), static_cast<DWORD>(line.size()), written) && written == line.size()) {
                            currentBytes_ += written;
                        } else {
                            batchFailed = true;
                        }
                    } else {
                        batchFailed = true;
                    }
                }
                if (fileHandle_ != INVALID_HANDLE_VALUE && !flush_bytes()) {
                    batchFailed = true;
                }
            } catch (...) {
                batchFailed = true;
            }

            {
                std::lock_guard<std::mutex> lock(queueMutex_);
                processedSeq_ = batchEndSeq;
                if (batchFailed) {
                    failedSeq_ = (std::max)(failedSeq_, batchEndSeq);
                } else {
                    writtenSeq_ = (std::max)(writtenSeq_, batchEndSeq);
                }
            }
            flushCv_.notify_all();
        }
    } catch (...) {
        std::lock_guard<std::mutex> lock(queueMutex_);
        failedSeq_ = (std::max)(failedSeq_, queuedSeq_);
        flushCv_.notify_all();
    }
}

FileLogger& global_logger() {
    static FileLogger instance;
    return instance;
}

bool is_minidump_preloaded() noexcept {
    return g_miniDumpWriteDump.load(std::memory_order_acquire) != nullptr;
}

size_t prune_old_dumps_for_component(
    const std::wstring& dumpDir,
    const std::wstring& componentName,
    size_t maxKeep) {
    if (dumpDir.empty() || maxKeep == 0) return 0;

    std::wstring dir = dumpDir;
    strip_trailing_separators(dir);
    const std::wstring comp = sanitize_component_prefix(componentName);
    const std::wstring pattern = dir + L"\\" + comp + L"_*.dmp";

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return 0;

    struct DumpEntry {
        std::wstring path;
        std::wstring fileName;
        FILETIME ft{};
    };
    std::vector<DumpEntry> entries;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            entries.push_back({ dir + L"\\" + fd.cFileName, fd.cFileName, fd.ftLastWriteTime });
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (entries.size() <= maxKeep) return 0;
    std::sort(entries.begin(), entries.end(), [](const DumpEntry& a, const DumpEntry& b) {
        const LONG cmp = CompareFileTime(&a.ft, &b.ft);
        if (cmp != 0) return cmp > 0;
        return a.fileName > b.fileName;
    });

    size_t deleted = 0;
    for (size_t i = maxKeep; i < entries.size(); ++i) {
        if (DeleteFileW(entries[i].path.c_str())) {
            ++deleted;
        }
    }
    return deleted;
}

void install_crash_handlers(const std::wstring& dumpDir, const std::wstring& componentName) {
    std::wstring normalizedDir = dumpDir;
    strip_trailing_separators(normalizedDir);
    const std::wstring comp = sanitize_component_prefix(componentName);

    wcsncpy_s(g_dumpDirBuf, normalizedDir.c_str(), _TRUNCATE);
    wcsncpy_s(g_dumpComponentBuf, comp.c_str(), _TRUNCATE);

    if (!normalizedDir.empty()) {
        ensure_dir_recursive(normalizedDir);
        (void)prune_old_dumps_for_component(normalizedDir, comp, 5);
    }

    // P0-H3: preload dbghelp.dll and cache MiniDumpWriteDump at startup (never inside crash handler).
    if (g_miniDumpWriteDump.load(std::memory_order_acquire) == nullptr) {
        HMODULE hDbg = g_dbgHelpModule.load(std::memory_order_acquire);
        if (!hDbg) {
            hDbg = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!hDbg) {
                hDbg = LoadLibraryW(L"dbghelp.dll");
            }
            if (hDbg) {
                HMODULE expected = nullptr;
                if (!g_dbgHelpModule.compare_exchange_strong(expected, hDbg, std::memory_order_acq_rel)) {
                    FreeLibrary(hDbg);
                    hDbg = expected;
                }
            }
        }
        if (hDbg) {
            auto pDump = reinterpret_cast<PFN_MiniDumpWriteDump>(
                GetProcAddress(hDbg, "MiniDumpWriteDump"));
            if (pDump) {
                g_miniDumpWriteDump.store(pDump, std::memory_order_release);
            }
        }
    }

    SetUnhandledExceptionFilter(&unhandled_exception_filter);
    std::set_terminate(&roundly_terminate_handler);
    _set_purecall_handler(&roundly_purecall_handler);
    _set_invalid_parameter_handler(&roundly_invalid_param_handler);
}

} // namespace roundly::log
