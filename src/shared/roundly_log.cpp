#include "roundly_log.h"

#include <ShlObj.h>
#include <DbgHelp.h>
#include <crtdbg.h>
#include <algorithm>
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
    if (out.empty()) out = L".";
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

std::wstring g_dumpDir;
std::wstring g_dumpComponent;
std::atomic<bool> g_dumpInProgress{ false };

void prune_old_dumps(const std::wstring& dumpDir, size_t maxKeep) {
    if (dumpDir.empty() || maxKeep == 0) return;
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((dumpDir + L"\\*.dmp").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    struct DumpEntry {
        std::wstring path;
        FILETIME ft{};
    };
    std::vector<DumpEntry> entries;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            entries.push_back({ dumpDir + L"\\" + fd.cFileName, fd.ftLastWriteTime });
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (entries.size() <= maxKeep) return;
    std::sort(entries.begin(), entries.end(), [](const DumpEntry& a, const DumpEntry& b) {
        return CompareFileTime(&a.ft, &b.ft) > 0;
    });
    for (size_t i = maxKeep; i < entries.size(); ++i) {
        DeleteFileW(entries[i].path.c_str());
    }
}

void write_minidump_internal(EXCEPTION_POINTERS* ep) noexcept {
    if (g_dumpInProgress.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (!g_dumpDir.empty()) {
        ensure_dir_recursive(g_dumpDir);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t fname[128]{};
        swprintf_s(
            fname,
            L"%ls_%04u%02u%02u_%02u%02u%02u_%lu.dmp",
            g_dumpComponent.empty() ? L"roundly" : g_dumpComponent.c_str(),
            st.wYear,
            st.wMonth,
            st.wDay,
            st.wHour,
            st.wMinute,
            st.wSecond,
            GetCurrentProcessId());
        std::wstring fullPath = g_dumpDir + L"\\" + fname;

        HMODULE hDbg = LoadLibraryW(L"dbghelp.dll");
        if (hDbg) {
            auto pDump = reinterpret_cast<PFN_MiniDumpWriteDump>(
                GetProcAddress(hDbg, "MiniDumpWriteDump"));
            if (pDump) {
                HANDLE hFile = CreateFileW(
                    fullPath.c_str(),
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
            FreeLibrary(hDbg);
        }
        prune_old_dumps(g_dumpDir, 5);
    }
    g_dumpInProgress.store(false, std::memory_order_release);
}

LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* ep) {
    global_logger().log(LogLevel::Error, "crash", "Unhandled structured exception captured; writing minidump");
    global_logger().flush();
    write_minidump_internal(ep);
    return EXCEPTION_EXECUTE_HANDLER;
}

void write_synthetic_dump_and_abort(DWORD code, const char* reason) {
    global_logger().log(LogLevel::Error, "crash", reason ? reason : "Fatal CRT error");
    global_logger().flush();

    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    EXCEPTION_RECORD rec{};
    rec.ExceptionCode = code;
    rec.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
    EXCEPTION_POINTERS ep{ &rec, &ctx };
    write_minidump_internal(&ep);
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

std::wstring resolve_data_dir() {
    std::wstring base = query_local_appdata_dir();
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32) {
        auto pGetFamily = reinterpret_cast<PFN_GetCurrentPackageFamilyName>(
            GetProcAddress(k32, "GetCurrentPackageFamilyName"));
        if (pGetFamily) {
            UINT32 len = 0;
            LONG rc = pGetFamily(&len, nullptr);
            if (rc == ERROR_INSUFFICIENT_BUFFER && len > 0) {
                std::wstring family(len, L'\0');
                rc = pGetFamily(&len, family.data());
                if (rc == ERROR_SUCCESS && len > 0) {
                    if (!family.empty() && family.back() == L'\0') {
                        family.pop_back();
                    }
                    std::wstring packagedRoot = base + L"\\Packages\\" + family;
                    DWORD rootAttrs = GetFileAttributesW(packagedRoot.c_str());
                    if (rootAttrs != INVALID_FILE_ATTRIBUTES && (rootAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                        return packagedRoot + L"\\LocalCache\\Local\\Roundly";
                    }
                }
            }
        }
    }
    return base + L"\\Roundly";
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
        flush();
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
    line += sanitize_single_line(utf8Msg);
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

bool FileLogger::flush() {
    if (!running_.load(std::memory_order_acquire)) return false;
    std::unique_lock<std::mutex> lock(queueMutex_);
    const uint64_t target = queuedSeq_;
    if (target == 0) return true;
    queueCv_.notify_all();
    flushCv_.wait(lock, [this, target]() {
        return stop_.load(std::memory_order_acquire) || writtenSeq_ >= target || failedSeq_ >= target;
    });
    return !stop_.load(std::memory_order_acquire) && writtenSeq_ >= target;
}

void FileLogger::enqueue_line(std::string&& line) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (queue_.size() >= kMaxQueuedLines) {
            queue_.pop_front();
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

    if (maxFiles_ <= 1) {
        DeleteFileW(current_log_path().c_str());
        open_active_file();
        return;
    }

    // Remove oldest (maxFiles_ - 1) and shift .(i-1) -> .i
    std::wstring oldest = current_log_path() + L"." + std::to_wstring(maxFiles_ - 1);
    DeleteFileW(oldest.c_str());

    for (size_t i = maxFiles_ - 1; i >= 2; --i) {
        std::wstring src = current_log_path() + L"." + std::to_wstring(i - 1);
        std::wstring dst = current_log_path() + L"." + std::to_wstring(i);
        MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    std::wstring firstArchive = current_log_path() + L".1";
    MoveFileExW(current_log_path().c_str(), firstArchive.c_str(), MOVEFILE_REPLACE_EXISTING);

    open_active_file();
}

void FileLogger::writer_main() {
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
}

FileLogger& global_logger() {
    static FileLogger instance;
    return instance;
}

void install_crash_handlers(const std::wstring& dumpDir, const std::wstring& componentName) {
    g_dumpDir = dumpDir;
    g_dumpComponent = componentName;
    if (!g_dumpDir.empty()) {
        ensure_dir_recursive(g_dumpDir);
    }
    SetUnhandledExceptionFilter(&unhandled_exception_filter);
    std::set_terminate(&roundly_terminate_handler);
    _set_purecall_handler(&roundly_purecall_handler);
    _set_invalid_parameter_handler(&roundly_invalid_param_handler);
}

} // namespace roundly::log
