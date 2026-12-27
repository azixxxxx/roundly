#include "watchdog.h"
#include "roundly_log.h"

#include <Psapi.h>
#include <ShlObj.h>
#include <Shlwapi.h>
#include <TlHelp32.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <sstream>
#include <string_view>
#include <winevt.h>

namespace roundly::daemon {

namespace {

std::atomic<uint64_t> g_stageCounter{ 1 };

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

bool ends_with_ci(std::wstring_view text, std::wstring_view suffix) {
    if (text.size() < suffix.size()) return false;
    std::wstring_view tail = text.substr(text.size() - suffix.size());
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::towlower(tail[i]) != std::towlower(suffix[i])) return false;
    }
    return true;
}

std::wstring normalize_slashes_lower(std::wstring_view s) {
    std::wstring out(s);
    for (wchar_t& c : out) {
        if (c == L'/') c = L'\\';
        c = static_cast<wchar_t>(std::towlower(c));
    }
    while (!out.empty() && out.back() == L'\\') {
        out.pop_back();
    }
    return out;
}

std::wstring get_windows_dir_lower() {
    wchar_t buf[MAX_PATH]{};
    UINT len = GetWindowsDirectoryW(buf, static_cast<UINT>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) {
        return L"c:\\windows";
    }
    return normalize_slashes_lower(std::wstring_view(buf, len));
}

std::wstring_view trim_wview(std::wstring_view sv) {
    while (!sv.empty() && std::iswspace(sv.front())) sv.remove_prefix(1);
    while (!sv.empty() && std::iswspace(sv.back())) sv.remove_suffix(1);
    return sv;
}

std::wstring to_lower_copy(const std::wstring& s) {
    std::wstring out = s;
    std::transform(out.begin(), out.end(), out.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

std::wstring get_basename_lower(const std::wstring& path) {
    auto pos = path.find_last_of(L"\\/");
    std::wstring base = (pos == std::wstring::npos) ? path : path.substr(pos + 1);
    return to_lower_copy(base);
}

std::wstring sanitize_tag(const std::wstring& tag) {
    std::wstring out;
    out.reserve(tag.size());
    for (wchar_t c : tag) {
        if ((c >= L'0' && c <= L'9') ||
            (c >= L'a' && c <= L'z') ||
            (c >= L'A' && c <= L'Z') ||
            c == L'.' || c == L'-' || c == L'_') {
            out.push_back(c);
        }
    }
    return out.empty() ? L"1.0.0" : out;
}

bool is_transient_move_error_wd(DWORD err, const std::wstring& targetPath) noexcept {
    if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) {
        return true;
    }
    if (err == ERROR_ACCESS_DENIED) {
        const DWORD attrs = GetFileAttributesW(targetPath.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES &&
            ((attrs & FILE_ATTRIBUTE_READONLY) != 0 || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)) {
            return false;
        }
        return true;
    }
    return false;
}

bool write_small_file_atomic(const std::wstring& path, const std::string& content) {
    auto sep = path.find_last_of(L"\\/");
    if (sep != std::wstring::npos) {
        ensure_directory_exists(path.substr(0, sep));
    }

    static std::atomic<uint64_t> tmpSeq{ 1 };
    wchar_t tmpSuffix[64]{};
    swprintf_s(tmpSuffix, L".tmp.%lu.%llu", GetCurrentProcessId(), tmpSeq.fetch_add(1, std::memory_order_relaxed));
    std::wstring tmpPath = path + tmpSuffix;

    HANDLE h = CreateFileW(
        tmpPath.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD written = 0;
    BOOL ok = TRUE;
    if (!content.empty()) {
        ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
        if (written != content.size()) ok = FALSE;
    }
    if (ok) {
        if (!FlushFileBuffers(h)) {
            ok = FALSE;
        }
    }
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    constexpr int kMaxAttempts = 5;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        if (MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return true;
        }
        const DWORD err = GetLastError();
        if (attempt + 1 >= kMaxAttempts || !is_transient_move_error_wd(err, path)) {
            break;
        }
        Sleep(static_cast<DWORD>(10 + attempt * 5));
    }
    DeleteFileW(tmpPath.c_str());
    return false;
}

bool read_small_file(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(sz.QuadPart));
    DWORD totalRead = 0;
    while (totalRead < out.size()) {
        DWORD rd = 0;
        if (!ReadFile(h, out.data() + totalRead, static_cast<DWORD>(out.size() - totalRead), &rd, nullptr) || rd == 0) {
            break;
        }
        totalRead += rd;
    }
    CloseHandle(h);
    out.resize(totalRead);
    return true;
}

bool file_exists(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// D03: delete a file and confirm it is gone on disk. Missing path counts as success;
// an occupied non-file path (e.g. directory) or access denial counts as failure.
bool delete_file_verified(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    if (DeleteFileW(path.c_str()) == FALSE) {
        const DWORD err = GetLastError();
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            return false;
        }
    }
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

} // namespace

std::wstring default_roundly_data_dir() {
    // P1-13: single canonical resolver shared across logger, watchdog, and config_store.
    return roundly::log::resolve_data_dir();
}

std::wstring default_stage_dir() {
    return default_roundly_data_dir() + L"\\stage";
}

bool ensure_directory_exists(const std::wstring& dirPath) {
    if (dirPath.empty()) return false;
    DWORD attrs = GetFileAttributesW(dirPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return true;
    }
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        return false; // path exists but is not a directory
    }

    int res = SHCreateDirectoryExW(nullptr, dirPath.c_str(), nullptr);
    if (res == ERROR_SUCCESS || res == ERROR_ALREADY_EXISTS) {
        attrs = GetFileAttributesW(dirPath.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    // Fallback manual recursive creation (handles relative or unusual paths)
    std::wstring current;
    current.reserve(dirPath.size());
    for (size_t i = 0; i < dirPath.size(); ++i) {
        wchar_t c = dirPath[i];
        current.push_back(c);
        if ((c == L'\\' || c == L'/') && current.size() > 3) {
            CreateDirectoryW(current.c_str(), nullptr);
        }
    }
    if (CreateDirectoryW(dirPath.c_str(), nullptr)) {
        return true;
    }
    DWORD err = GetLastError();
    return err == ERROR_ALREADY_EXISTS;
}

int64_t current_unix_seconds() noexcept {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

ConflictInfo detect_conflict_in_module_list(const std::vector<std::wstring>& modulePaths) {
    ConflictInfo info{};
    for (const auto& modPath : modulePaths) {
        const std::wstring fullLower = to_lower_copy(modPath);
        const std::wstring baseLower = get_basename_lower(modPath);

        // TranslucentTB XAML TAP DLL
        if (baseLower == L"explorertap.dll" ||
            fullLower.find(L"explorertap.dll") != std::wstring::npos ||
            fullLower.find(L"translucenttb") != std::wstring::npos) {
            info.detected = true;
            info.conflictName = "TranslucentTB (ExplorerTAP.dll)";
            info.matchedModule = wide_to_utf8(modPath);
            return info;
        }

        // Windhawk Windows 11 Taskbar Styler mod
        if (fullLower.find(L"taskbar-styler") != std::wstring::npos ||
            fullLower.find(L"taskbar_styler") != std::wstring::npos) {
            info.detected = true;
            info.conflictName = "Windhawk Taskbar Styler";
            info.matchedModule = wide_to_utf8(modPath);
            return info;
        }

        // Windhawk core / mod loader
        if (baseLower.find(L"windhawk") != std::wstring::npos ||
            fullLower.find(L"\\windhawk\\") != std::wstring::npos ||
            fullLower.find(L"/windhawk/") != std::wstring::npos) {
            info.detected = true;
            info.conflictName = "Windhawk";
            info.matchedModule = wide_to_utf8(modPath);
            return info;
        }

        // StartAllBack (StartAllBackX64.dll / StartAllBack64.dll / StartAllBack32.dll)
        if (baseLower.find(L"startallback") != std::wstring::npos ||
            fullLower.find(L"\\startallback\\") != std::wstring::npos ||
            fullLower.find(L"/startallback/") != std::wstring::npos) {
            info.detected = true;
            info.conflictName = "StartAllBack";
            info.matchedModule = wide_to_utf8(modPath);
            return info;
        }

        // ExplorerPatcher (ep_taskbar*, ep_dwm*, ep_gui*, ep_weather*, %WINDIR%\dxgi.dll)
        const bool isEpModule =
            baseLower.rfind(L"ep_taskbar", 0) == 0 ||
            baseLower.rfind(L"ep_dwm", 0) == 0 ||
            baseLower.rfind(L"ep_gui", 0) == 0 ||
            baseLower.rfind(L"ep_weather", 0) == 0 ||
            baseLower.find(L"explorerpatcher") != std::wstring::npos ||
            fullLower.find(L"\\explorerpatcher\\") != std::wstring::npos ||
            fullLower.find(L"/explorerpatcher/") != std::wstring::npos;

        bool isRootWindowsDxgi = false;
        if (baseLower == L"dxgi.dll") {
            const std::wstring fullNorm = normalize_slashes_lower(modPath);
            const std::wstring winDxgi = get_windows_dir_lower() + L"\\dxgi.dll";
            const bool isSysFolder =
                fullNorm.find(L"\\system32\\") != std::wstring::npos ||
                fullNorm.find(L"\\syswow64\\") != std::wstring::npos ||
                fullNorm.find(L"\\winsxs\\") != std::wstring::npos;
            if (!isSysFolder &&
                (fullNorm == winDxgi || ends_with_ci(fullNorm, L"\\windows\\dxgi.dll"))) {
                isRootWindowsDxgi = true;
            }
        }

        if (isEpModule || isRootWindowsDxgi) {
            info.detected = true;
            info.conflictName = "ExplorerPatcher";
            info.matchedModule = wide_to_utf8(modPath);
            return info;
        }
    }
    return info;
}

namespace {

struct XmlDataEntry {
    std::wstring nameLower;
    std::wstring value;
};

size_t find_ci(std::wstring_view haystack, std::wstring_view needle, size_t start = 0) {
    if (needle.empty() || haystack.size() < needle.size() || start > haystack.size() - needle.size()) {
        return std::wstring_view::npos;
    }
    for (size_t i = start; i <= haystack.size() - needle.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (std::towlower(haystack[i + j]) != std::towlower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return i;
    }
    return std::wstring_view::npos;
}

std::wstring decode_xml_entities(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'&') {
            if (text.substr(i, 4) == L"&lt;") { out.push_back(L'<'); i += 3; continue; }
            if (text.substr(i, 4) == L"&gt;") { out.push_back(L'>'); i += 3; continue; }
            if (text.substr(i, 5) == L"&amp;") { out.push_back(L'&'); i += 4; continue; }
            if (text.substr(i, 6) == L"&quot;") { out.push_back(L'"'); i += 5; continue; }
            if (text.substr(i, 6) == L"&apos;") { out.push_back(L'\''); i += 5; continue; }
            if (i + 3 < text.size() && text[i + 1] == L'#') {
                const size_t semi = text.find(L';', i + 2);
                if (semi != std::wstring_view::npos && semi - i <= 10u) {
                    const bool isHex = (text[i + 2] == L'x' || text[i + 2] == L'X');
                    const size_t numStart = isHex ? (i + 3) : (i + 2);
                    if (numStart < semi) {
                        uint64_t codePoint = 0;
                        bool valid = true;
                        for (size_t k = numStart; k < semi; ++k) {
                            const wchar_t ch = text[k];
                            uint32_t digit = 0;
                            if (ch >= L'0' && ch <= L'9') {
                                digit = static_cast<uint32_t>(ch - L'0');
                            } else if (isHex && ch >= L'a' && ch <= L'f') {
                                digit = 10u + static_cast<uint32_t>(ch - L'a');
                            } else if (isHex && ch >= L'A' && ch <= L'F') {
                                digit = 10u + static_cast<uint32_t>(ch - L'A');
                            } else {
                                valid = false;
                                break;
                            }
                            codePoint = codePoint * (isHex ? 16ull : 10ull) + digit;
                            if (codePoint > 0x10FFFFull) {
                                valid = false;
                                break;
                            }
                        }
                        if (valid && codePoint > 0 && codePoint <= 0xFFFFull) {
                            out.push_back(static_cast<wchar_t>(codePoint));
                            i = semi;
                            continue;
                        }
                    }
                }
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

std::wstring decode_xml_content_with_cdata(std::wstring_view content) {
    constexpr std::wstring_view kCdataOpen = L"<![CDATA[";
    constexpr std::wstring_view kCdataClose = L"]]>";

    std::wstring out;
    out.reserve(content.size());
    size_t pos = 0;
    while (pos < content.size()) {
        const size_t cdataStart = content.find(kCdataOpen, pos);
        if (cdataStart == std::wstring_view::npos) {
            out += decode_xml_entities(content.substr(pos));
            break;
        }
        if (cdataStart > pos) {
            out += decode_xml_entities(content.substr(pos, cdataStart - pos));
        }
        const size_t payloadStart = cdataStart + kCdataOpen.size();
        const size_t cdataEnd = content.find(kCdataClose, payloadStart);
        if (cdataEnd == std::wstring_view::npos) {
            out += decode_xml_entities(content.substr(cdataStart));
            break;
        }
        out.append(content.data() + payloadStart, cdataEnd - payloadStart);
        pos = cdataEnd + kCdataClose.size();
    }
    return out;
}

size_t find_closing_tag_skipping_cdata(
    std::wstring_view xml,
    std::wstring_view closeTag,
    size_t startPos) {
    constexpr std::wstring_view kCdataOpen = L"<![CDATA[";
    constexpr std::wstring_view kCdataClose = L"]]>";

    size_t pos = startPos;
    while (pos < xml.size()) {
        const size_t closePos = find_ci(xml, closeTag, pos);
        if (closePos == std::wstring_view::npos) {
            return std::wstring_view::npos;
        }
        const size_t cdataStart = xml.find(kCdataOpen, pos);
        if (cdataStart == std::wstring_view::npos || cdataStart > closePos) {
            return closePos;
        }
        const size_t cdataEnd = xml.find(kCdataClose, cdataStart + kCdataOpen.size());
        if (cdataEnd == std::wstring_view::npos) {
            return closePos;
        }
        pos = cdataEnd + kCdataClose.size();
    }
    return std::wstring_view::npos;
}

std::wstring extract_attr_ci(std::wstring_view tagAttrs, std::wstring_view attrName) {
    size_t pos = find_ci(tagAttrs, attrName);
    while (pos != std::wstring_view::npos) {
        const bool boundaryBefore = (pos == 0 || std::iswspace(tagAttrs[pos - 1]));
        size_t after = pos + attrName.size();
        while (after < tagAttrs.size() && std::iswspace(tagAttrs[after])) ++after;
        if (boundaryBefore && after < tagAttrs.size() && tagAttrs[after] == L'=') {
            ++after;
            while (after < tagAttrs.size() && std::iswspace(tagAttrs[after])) ++after;
            if (after < tagAttrs.size() && (tagAttrs[after] == L'\'' || tagAttrs[after] == L'"')) {
                wchar_t quote = tagAttrs[after++];
                size_t close = tagAttrs.find(quote, after);
                if (close != std::wstring_view::npos) {
                    return decode_xml_entities(tagAttrs.substr(after, close - after));
                }
            }
        }
        pos = find_ci(tagAttrs, attrName, pos + 1);
    }
    return {};
}

bool extract_event_id(std::wstring_view xml, uint32_t& outEventId) {
    size_t pos = 0;
    while (pos < xml.size()) {
        const size_t open = find_ci(xml, L"<EventID", pos);
        if (open == std::wstring_view::npos) return false;
        const size_t afterTag = open + 8;
        if (afterTag < xml.size() &&
            !std::iswspace(xml[afterTag]) &&
            xml[afterTag] != L'>' &&
            xml[afterTag] != L'/') {
            pos = afterTag;
            continue;
        }
        const size_t gt = xml.find(L'>', afterTag);
        if (gt == std::wstring_view::npos) return false;
        if (gt > open && xml[gt - 1] == L'/') {
            pos = gt + 1;
            continue;
        }
        const size_t close = find_closing_tag_skipping_cdata(xml, L"</EventID>", gt + 1);
        if (close == std::wstring_view::npos) return false;
        const std::wstring decoded = decode_xml_content_with_cdata(xml.substr(gt + 1, close - (gt + 1)));
        const std::wstring_view body = trim_wview(decoded);
        if (body.empty()) return false;
        uint64_t id = 0;
        for (wchar_t c : body) {
            if (c < L'0' || c > L'9') return false;
            id = id * 10ull + static_cast<uint64_t>(c - L'0');
            if (id > 0xFFFFFFFFull) return false;
        }
        outEventId = static_cast<uint32_t>(id);
        return true;
    }
    return false;
}

std::vector<XmlDataEntry> extract_event_data(std::wstring_view xml) {
    std::vector<XmlDataEntry> entries;
    size_t pos = 0;
    while (pos < xml.size()) {
        size_t open = find_ci(xml, L"<Data", pos);
        if (open == std::wstring_view::npos) break;
        const size_t afterTag = open + 5;
        if (afterTag < xml.size() &&
            !std::iswspace(xml[afterTag]) &&
            xml[afterTag] != L'>' &&
            xml[afterTag] != L'/') {
            pos = afterTag;
            continue;
        }
        size_t gt = xml.find(L'>', afterTag);
        if (gt == std::wstring_view::npos) break;
        if (gt > open && xml[gt - 1] == L'/') {
            XmlDataEntry entry{};
            entry.nameLower = to_lower_copy(extract_attr_ci(xml.substr(afterTag, gt - 1 - afterTag), L"Name"));
            entries.push_back(std::move(entry));
            pos = gt + 1;
            continue;
        }
        size_t close = find_closing_tag_skipping_cdata(xml, L"</Data>", gt + 1);
        if (close == std::wstring_view::npos) break;
        XmlDataEntry entry{};
        entry.nameLower = to_lower_copy(extract_attr_ci(xml.substr(afterTag, gt - afterTag), L"Name"));
        const std::wstring decoded = decode_xml_content_with_cdata(xml.substr(gt + 1, close - (gt + 1)));
        entry.value = std::wstring(trim_wview(decoded));
        entries.push_back(std::move(entry));
        pos = close + 7;
    }
    return entries;
}

bool parse_pid_string(std::wstring_view text, DWORD expectedPid) {
    text = trim_wview(text);
    if (text.empty()) return false;

    std::string ascii;
    ascii.reserve(text.size());
    bool hasHexLetter = false;
    for (wchar_t c : text) {
        if (c > 0x7F) return false;
        char ch = static_cast<char>(c);
        if ((ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) hasHexLetter = true;
        ascii.push_back(ch);
    }

    if (ascii.size() > 2 && ascii[0] == '0' && (ascii[1] == 'x' || ascii[1] == 'X')) {
        uint32_t hexVal = 0;
        auto [ptr, ec] = std::from_chars(ascii.data() + 2, ascii.data() + ascii.size(), hexVal, 16);
        return ec == std::errc() && ptr == ascii.data() + ascii.size() && hexVal == expectedPid;
    }

    if (!hasHexLetter) {
        uint32_t decVal = 0;
        auto [ptrDec, ecDec] = std::from_chars(ascii.data(), ascii.data() + ascii.size(), decVal, 10);
        if (ecDec == std::errc() && ptrDec == ascii.data() + ascii.size() && decVal == expectedPid) {
            return true;
        }
    }

    uint32_t hexVal = 0;
    auto [ptrHex, ecHex] = std::from_chars(ascii.data(), ascii.data() + ascii.size(), hexVal, 16);
    return ecHex == std::errc() && ptrHex == ascii.data() + ascii.size() && hexVal == expectedPid;
}

bool parse_event_system_time_unix(std::wstring_view xml, int64_t& outUnixSec) {
    size_t open = find_ci(xml, L"<TimeCreated");
    if (open == std::wstring_view::npos) return false;
    size_t gt = xml.find(L'>', open);
    if (gt == std::wstring_view::npos) return false;
    std::wstring sysTimeStr = extract_attr_ci(xml.substr(open, gt - open), L"SystemTime");
    if (sysTimeStr.size() < 19) return false;

    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    if (swscanf_s(sysTimeStr.c_str(), L"%4d-%2d-%2dT%2d:%2d:%2d", &yr, &mo, &dy, &hr, &mn, &sc) != 6) {
        return false;
    }

    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(yr);
    st.wMonth = static_cast<WORD>(mo);
    st.wDay = static_cast<WORD>(dy);
    st.wHour = static_cast<WORD>(hr);
    st.wMinute = static_cast<WORD>(mn);
    st.wSecond = static_cast<WORD>(sc);

    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft)) return false;
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    // Windows FILETIME epoch (1601) to Unix epoch (1970) delta in 100-ns intervals
    constexpr ULONGLONG kEpochDiff = 116444736000000000ULL;
    if (ui.QuadPart < kEpochDiff) return false;
    outUnixSec = static_cast<int64_t>((ui.QuadPart - kEpochDiff) / 10000000ULL);
    return true;
}

} // namespace

bool is_process_alive(DWORD pid) noexcept {
    if (pid == 0) return false;
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) {
        return false;
    }
    DWORD exitCode = 0;
    const BOOL ok = GetExitCodeProcess(hProc, &exitCode);
    CloseHandle(hProc);
    return ok != FALSE && exitCode == STILL_ACTIVE;
}

bool extract_event_id_from_xml(std::wstring_view eventXml, uint32_t& outEventId) {
    return extract_event_id(eventXml, outEventId);
}

bool parse_explorer_crash_event_xml(
    std::wstring_view eventXml,
    DWORD expectedExplorerPid,
    std::string& outFaultingModule) {
    outFaultingModule.clear();
    uint32_t eventId = 0;
    if (!extract_event_id(eventXml, eventId) || eventId != 1000u) {
        return false;
    }

    std::vector<XmlDataEntry> data = extract_event_data(eventXml);
    if (data.empty()) return false;

    std::wstring appName;
    std::wstring moduleName;
    std::wstring pidStr;
    bool hasNamedFields = false;
    for (const auto& entry : data) {
        if (!entry.nameLower.empty()) {
            hasNamedFields = true;
            if (entry.nameLower == L"appname") appName = entry.value;
            else if (entry.nameLower == L"modulename") moduleName = entry.value;
            else if (entry.nameLower == L"processid" ||
                     entry.nameLower == L"pid" ||
                     entry.nameLower == L"faultingprocessid") {
                pidStr = entry.value;
            }
        }
    }

    if (!hasNamedFields) {
        appName = data[0].value;
        if (data.size() > 3) moduleName = data[3].value;
        if (data.size() > 8) pidStr = data[8].value;
    } else {
        if (appName.empty()) appName = data[0].value;
        if (moduleName.empty() && data.size() > 3) moduleName = data[3].value;
        // P0-H2: positional ProcessId fallback when EventData mixes named and unnamed fields
        // or uses generic positional Data names at index 8 (standard Event 1000 ProcessId slot).
        if (pidStr.empty() && data.size() > 8 &&
            (data[8].nameLower.empty() || data[8].nameLower == L"data" || data[8].nameLower == L"param9")) {
            pidStr = data[8].value;
        }
    }

    if (get_basename_lower(appName) != L"explorer.exe") {
        return false;
    }
    if (expectedExplorerPid != 0) {
        if (pidStr.empty()) {
            // D07: without a matching PID in the record, attribution is not precise.
            return false;
        }
        if (!parse_pid_string(pidStr, expectedExplorerPid)) {
            return false;
        }
    }
    if (moduleName.empty()) {
        return false;
    }

    outFaultingModule = wide_to_utf8(moduleName);
    return true;
}

bool is_roundly_tap_crash_event_xml(
    std::wstring_view eventXml,
    DWORD expectedExplorerPid,
    std::string* outFaultingModule) {
    std::string moduleUtf8;
    if (!parse_explorer_crash_event_xml(eventXml, expectedExplorerPid, moduleUtf8)) {
        if (outFaultingModule) outFaultingModule->clear();
        return false;
    }
    if (outFaultingModule) {
        *outFaultingModule = moduleUtf8;
    }

    std::string lowerMod = moduleUtf8;
    for (char& c : lowerMod) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return lowerMod.find("roundlytap") != std::string::npos;
}

CrashEventXmlScanner::CrashEventXmlScanner(
    DWORD expectedExplorerPid,
    int64_t nowUnix,
    int64_t lookbackSeconds) noexcept
    : expectedExplorerPid_(expectedExplorerPid),
      nowUnix_(nowUnix),
      lookbackSeconds_(lookbackSeconds) {}

bool CrashEventXmlScanner::process(std::wstring_view eventXml, EventLogCrashCheck& result) {
    int64_t evtUnix = 0;
    if (lookbackSeconds_ > 0 && parse_event_system_time_unix(eventXml, evtUnix)) {
        if (evtUnix < nowUnix_ - lookbackSeconds_) {
            return false;
        }
    }

    std::string faultMod;
    if (parse_explorer_crash_event_xml(eventXml, expectedExplorerPid_, faultMod)) {
        result.foundExplorerCrash = true;
        if (result.faultingModule.empty()) {
            result.faultingModule = faultMod;
        }
        if (is_roundly_tap_crash_event_xml(eventXml, expectedExplorerPid_, &faultMod)) {
            result.roundlyTapFaulted = true;
            result.faultingModule = faultMod;
            return false;
        }
    }
    return true;
}

EventLogCrashCheck check_application_log_for_tap_crash(
    DWORD explorerPid,
    int64_t lookbackSeconds) {
    EventLogCrashCheck result{};

    HMODULE hWevt = LoadLibraryW(L"wevtapi.dll");
    if (!hWevt) {
        return result;
    }

    using PFN_EvtQuery = EVT_HANDLE(WINAPI*)(EVT_HANDLE, LPCWSTR, LPCWSTR, DWORD);
    using PFN_EvtNext = BOOL(WINAPI*)(EVT_HANDLE, DWORD, PEVT_HANDLE, DWORD, DWORD, PDWORD);
    using PFN_EvtRender = BOOL(WINAPI*)(EVT_HANDLE, EVT_HANDLE, DWORD, DWORD, PVOID, PDWORD, PDWORD);
    using PFN_EvtClose = BOOL(WINAPI*)(EVT_HANDLE);

    auto pEvtQuery = reinterpret_cast<PFN_EvtQuery>(GetProcAddress(hWevt, "EvtQuery"));
    auto pEvtNext = reinterpret_cast<PFN_EvtNext>(GetProcAddress(hWevt, "EvtNext"));
    auto pEvtRender = reinterpret_cast<PFN_EvtRender>(GetProcAddress(hWevt, "EvtRender"));
    auto pEvtClose = reinterpret_cast<PFN_EvtClose>(GetProcAddress(hWevt, "EvtClose"));

    if (!pEvtQuery || !pEvtNext || !pEvtRender || !pEvtClose) {
        FreeLibrary(hWevt);
        return result;
    }

    EVT_HANDLE hQuery = pEvtQuery(
        nullptr,
        L"Application",
        L"*[System[(EventID=1000)]]",
        EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!hQuery) {
        FreeLibrary(hWevt);
        return result;
    }

    result.querySucceeded = true;
    const int64_t nowUnix = current_unix_seconds();
    CrashEventXmlScanner scanner(explorerPid, nowUnix, lookbackSeconds);

    constexpr int kMaxPages = 64;
    bool stop = false;
    std::vector<wchar_t> xmlBuf(8192);
    for (int page = 0; page < kMaxPages && !stop; ++page) {
        EVT_HANDLE events[16]{};
        DWORD returned = 0;
        if (!pEvtNext(hQuery, 16, events, 500, 0, &returned) || returned == 0) {
            break;
        }
        for (DWORD i = 0; i < returned; ++i) {
            if (stop) {
                pEvtClose(events[i]);
                continue;
            }
            DWORD bufUsed = 0;
            DWORD propCount = 0;
            BOOL rendered = pEvtRender(
                nullptr,
                events[i],
                EvtRenderEventXml,
                static_cast<DWORD>(xmlBuf.size() * sizeof(wchar_t)),
                xmlBuf.data(),
                &bufUsed,
                &propCount);
            if (!rendered && GetLastError() == ERROR_INSUFFICIENT_BUFFER && bufUsed > 0 && bufUsed <= 262144u) {
                xmlBuf.resize((bufUsed / sizeof(wchar_t)) + 2);
                rendered = pEvtRender(
                    nullptr,
                    events[i],
                    EvtRenderEventXml,
                    static_cast<DWORD>(xmlBuf.size() * sizeof(wchar_t)),
                    xmlBuf.data(),
                    &bufUsed,
                    &propCount);
            }

            if (rendered && bufUsed >= sizeof(wchar_t)) {
                size_t wcharLen = (bufUsed / sizeof(wchar_t));
                if (wcharLen > 0 && xmlBuf[wcharLen - 1] == L'\0') --wcharLen;
                std::wstring_view xmlView(xmlBuf.data(), wcharLen);
                if (!scanner.process(xmlView, result)) {
                    stop = true;
                }
            }
            pEvtClose(events[i]);
        }
    }

    pEvtClose(hQuery);
    FreeLibrary(hWevt);
    return result;
}

ConflictInfo detect_explorer_conflicts(DWORD explorerPid) {
    if (explorerPid == 0) return {};

    std::vector<std::wstring> modules;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, explorerPid);
    if (hProc) {
        std::vector<HMODULE> hMods(1024);
        DWORD needed = 0;
        if (EnumProcessModulesEx(hProc, hMods.data(), static_cast<DWORD>(hMods.size() * sizeof(HMODULE)), &needed, LIST_MODULES_ALL)) {
            const size_t count = needed / sizeof(HMODULE);
            if (count > hMods.size()) {
                hMods.resize(count);
                EnumProcessModulesEx(hProc, hMods.data(), static_cast<DWORD>(hMods.size() * sizeof(HMODULE)), &needed, LIST_MODULES_ALL);
            }
            const size_t actualCount = std::min(hMods.size(), static_cast<size_t>(needed / sizeof(HMODULE)));
            modules.reserve(actualCount);
            wchar_t pathBuf[MAX_PATH * 2]{};
            for (size_t i = 0; i < actualCount; ++i) {
                DWORD len = GetModuleFileNameExW(hProc, hMods[i], pathBuf, static_cast<DWORD>(std::size(pathBuf)));
                if (len > 0) {
                    modules.emplace_back(pathBuf, len);
                }
            }
        }
        CloseHandle(hProc);
    }

    // Fallback to Toolhelp snapshot if EnumProcessModulesEx returned nothing
    if (modules.empty()) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, explorerPid);
        if (snap != INVALID_HANDLE_VALUE) {
            MODULEENTRY32W me{};
            me.dwSize = sizeof(me);
            if (Module32FirstW(snap, &me)) {
                do {
                    if (me.szExePath[0] != L'\0') {
                        modules.emplace_back(me.szExePath);
                    } else if (me.szModule[0] != L'\0') {
                        modules.emplace_back(me.szModule);
                    }
                } while (Module32NextW(snap, &me));
            }
            CloseHandle(snap);
        }
    }

    return detect_conflict_in_module_list(modules);
}

StagedDllResult stage_tap_dll(
    const std::wstring& sourceDllPath,
    const std::wstring& stageDir,
    const std::wstring& versionTag,
    uint64_t uniqueNonce) {
    StagedDllResult res{};
    if (sourceDllPath.empty() || stageDir.empty()) {
        res.win32Error = ERROR_INVALID_PARAMETER;
        return res;
    }

    if (!file_exists(sourceDllPath)) {
        res.win32Error = ERROR_FILE_NOT_FOUND;
        return res;
    }

    if (!ensure_directory_exists(stageDir)) {
        res.win32Error = GetLastError();
        return res;
    }

    std::wstring cleanTag = sanitize_tag(versionTag);
    uint64_t nonce = uniqueNonce;
    if (nonce == 0) {
        nonce = (GetTickCount64() << 16) ^ g_stageCounter.fetch_add(1, std::memory_order_relaxed);
    }

    std::wstring dir = stageDir;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }

    wchar_t fileName[256]{};
    swprintf_s(fileName, L"RoundlyTAP_%ls_%llu.dll", cleanTag.c_str(), static_cast<unsigned long long>(nonce));
    std::wstring dstPath = dir + L"\\" + fileName;

    if (!CopyFileW(sourceDllPath.c_str(), dstPath.c_str(), FALSE)) {
        res.win32Error = GetLastError();
        return res;
    }

    res.ok = true;
    res.stagedPath = std::move(dstPath);
    res.win32Error = ERROR_SUCCESS;
    return res;
}

bool is_packaged_process(std::wstring* outPackagePath) {
    if (outPackagePath) outPackagePath->clear();
    using PFN_GetCurrentPackagePath = LONG(WINAPI*)(UINT32* pathLength, PWSTR path);
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return false;

    auto pGetPkgPath = reinterpret_cast<PFN_GetCurrentPackagePath>(
        GetProcAddress(k32, "GetCurrentPackagePath"));
    if (!pGetPkgPath) return false;

    UINT32 len = 0;
    LONG rc = pGetPkgPath(&len, nullptr);
    if (rc != ERROR_INSUFFICIENT_BUFFER || len == 0) {
        return false;
    }

    std::wstring buf(len, L'\0');
    rc = pGetPkgPath(&len, buf.data());
    if (rc != ERROR_SUCCESS) {
        return false;
    }
    if (!buf.empty() && buf.back() == L'\0') {
        buf.pop_back();
    }
    if (outPackagePath) {
        *outPackagePath = std::move(buf);
    }
    return true;
}

TapInjectionPathResult resolve_tap_injection_path(
    const std::wstring& exeDir,
    bool isPackaged,
    const std::wstring& stageDir,
    const std::wstring& versionTag) {
    TapInjectionPathResult out{};
    if (exeDir.empty()) {
        out.win32Error = ERROR_INVALID_PARAMETER;
        return out;
    }

    std::wstring dir = exeDir;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }

    const std::wstring srcDll = dir + L"\\RoundlyTAP.dll";
    if (!file_exists(srcDll)) {
        out.win32Error = ERROR_FILE_NOT_FOUND;
        return out;
    }

    if (isPackaged) {
        out.ok = true;
        out.wasStaged = false;
        out.dllPath = srcDll;
        out.win32Error = ERROR_SUCCESS;
        return out;
    }

    StagedDllResult staged = stage_tap_dll(srcDll, stageDir, versionTag);
    if (!staged.ok) {
        out.win32Error = staged.win32Error;
        return out;
    }

    cleanup_old_staged_dlls(stageDir, staged.stagedPath, 2);
    out.ok = true;
    out.wasStaged = true;
    out.dllPath = std::move(staged.stagedPath);
    out.win32Error = ERROR_SUCCESS;
    return out;
}

size_t cleanup_old_staged_dlls(
    const std::wstring& stageDir,
    const std::wstring& keepPath,
    size_t maxKeep) {
    if (stageDir.empty()) return 0;

    std::wstring dir = stageDir;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }

    struct Entry {
        std::wstring fullPath;
        uint64_t writeTime = 0;
    };
    std::vector<Entry> candidates;

    const std::wstring keepLower = to_lower_copy(keepPath);
    WIN32_FIND_DATAW fd{};
    std::wstring pattern = dir + L"\\RoundlyTAP_*.dll";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return 0;
    }

    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (!keepLower.empty() && to_lower_copy(full) == keepLower) {
            continue;
        }
        ULARGE_INTEGER ui{};
        ui.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        ui.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        candidates.push_back({ std::move(full), ui.QuadPart });
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    // Sort newest first
    std::sort(candidates.begin(), candidates.end(), [](const Entry& a, const Entry& b) {
        return a.writeTime > b.writeTime;
    });

    size_t keepRemaining = (!keepPath.empty() && maxKeep > 0) ? (maxKeep - 1) : maxKeep;
    size_t removed = 0;
    for (size_t i = keepRemaining; i < candidates.size(); ++i) {
        // Ignore deletion errors (files locked by explorer.exe will be skipped safely)
        if (DeleteFileW(candidates[i].fullPath.c_str())) {
            ++removed;
        }
    }
    return removed;
}

Watchdog::Watchdog(std::wstring stateDir) : stateDir_(std::move(stateDir)) {
    while (!stateDir_.empty() && (stateDir_.back() == L'\\' || stateDir_.back() == L'/')) {
        stateDir_.pop_back();
    }
}

std::wstring Watchdog::marker_path() const {
    return stateDir_ + L"\\injecting.marker";
}

std::wstring Watchdog::crash_history_path() const {
    return stateDir_ + L"\\crash_history.txt";
}

std::wstring Watchdog::safe_mode_flag_path() const {
    return stateDir_ + L"\\safe_mode.flag";
}

bool Watchdog::initialize(int64_t nowSec) {
    if (readOnly_) {
        safeModeActive_ = false;
        inMemoryMarkerActive_ = false;
        crashTimestamps_.clear();
        return true;
    }
    // D03: if persisted recovery state cannot be prepared, report initialization failure
    // and conservatively keep Safe Mode active instead of pretending the state is healthy.
    if (!ensure_directory_exists(stateDir_)) {
        safeModeActive_ = true;
        return false;
    }
    load_state();
    prune_old_crashes(nowSec);

    // If a marker was left behind from a previous run (crash before heartbeat arrived),
    // treat it as a crash event.
    if (has_injection_marker()) {
        record_crash(nowSec);
    }
    return true;
}

bool Watchdog::mark_injection_started(DWORD explorerPid, int64_t nowSec) {
    if (readOnly_) {
        inMemoryMarkerActive_ = true;
        inMemoryMarkerPid_ = explorerPid;
        return true;
    }
    ensure_directory_exists(stateDir_);
    std::ostringstream oss;
    oss << "pid=" << explorerPid << "\nts=" << nowSec << "\n";
    if (!write_small_file_atomic(marker_path(), oss.str())) {
        return false;
    }
    inMemoryMarkerPid_ = explorerPid;
    return true;
}

bool Watchdog::clear_injection_marker() {
    if (readOnly_) {
        inMemoryMarkerActive_ = false;
        inMemoryMarkerPid_ = 0;
        return true;
    }
    if (!has_injection_marker()) {
        inMemoryMarkerPid_ = 0;
        return true;
    }
    if (!delete_file_verified(marker_path())) {
        return false;
    }
    inMemoryMarkerPid_ = 0;
    return true;
}

bool Watchdog::has_injection_marker() const {
    if (readOnly_) {
        return inMemoryMarkerActive_;
    }
    return file_exists(marker_path());
}

DWORD Watchdog::active_injection_pid() const {
    if (readOnly_) {
        return inMemoryMarkerActive_ ? inMemoryMarkerPid_ : 0u;
    }
    if (!file_exists(marker_path())) {
        return 0u;
    }
    std::string raw;
    if (read_small_file(marker_path(), raw)) {
        std::istringstream iss(raw);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.rfind("pid=", 0) == 0) {
                uint32_t parsedPid = 0;
                const char* start = line.data() + 4;
                const char* end = line.data() + line.size();
                while (end > start && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) --end;
                auto [ptr, ec] = std::from_chars(start, end, parsedPid, 10);
                if (ec == std::errc() && ptr == end) {
                    return static_cast<DWORD>(parsedPid);
                }
            }
        }
    }
    return inMemoryMarkerPid_;
}

bool Watchdog::on_injection_call_failed(DWORD explorerPid, bool explorerProcessAlive) {
    if (!explorerProcessAlive) {
        // P0-H2: explorer.exe died during InitializeXamlDiagnosticsEx; preserve injecting.marker
        // so on_explorer_exited / startup recovery / delayed WER attribution catches the crash.
        return false;
    }
    const DWORD markerPid = active_injection_pid();
    if (explorerPid != 0 && markerPid != 0 && markerPid != explorerPid) {
        return false;
    }
    return clear_injection_marker();
}

bool Watchdog::on_injection_call_failed(DWORD explorerPid) {
    return on_injection_call_failed(explorerPid, is_process_alive(explorerPid));
}

bool Watchdog::on_explorer_exited(int64_t nowSec, CrashAttribution attribution) {
    if (attribution == CrashAttribution::ConfirmedRoundlyTap) {
        return record_crash(nowSec);
    }
    if (attribution == CrashAttribution::ConfirmedNonRoundly) {
        clear_injection_marker();
        return safeModeActive_;
    }
    if (has_injection_marker()) {
        return record_crash(nowSec);
    }
    return safeModeActive_;
}

bool Watchdog::is_exit_attributed(DWORD exitedPid, uint64_t exitTickMs) const noexcept {
    for (const auto& entry : attributedExits_) {
        if (entry.pid == exitedPid && entry.exitTickMs == exitTickMs) {
            return true;
        }
    }
    return false;
}

void Watchdog::mark_exit_attributed(DWORD exitedPid, uint64_t exitTickMs) {
    if (exitedPid == 0 || is_exit_attributed(exitedPid, exitTickMs)) {
        return;
    }
    constexpr size_t kMaxTrackedExits = 32;
    if (attributedExits_.size() >= kMaxTrackedExits) {
        attributedExits_.erase(attributedExits_.begin());
    }
    attributedExits_.push_back({ exitedPid, exitTickMs });
}

DelayedAttributionResult Watchdog::evaluate_delayed_wer_attribution(
    DWORD exitedPid,
    uint64_t exitTickMs,
    uint64_t nowTickMs,
    int64_t nowUnixSec,
    const EventLogCrashCheck& crashCheck) {
    DelayedAttributionResult out{};
    out.safeModeActive = safeModeActive_;

    if (exitedPid == 0) {
        out.status = DelayedAttributionStatus::Expired;
        return out;
    }
    if (is_exit_attributed(exitedPid, exitTickMs)) {
        out.status = DelayedAttributionStatus::AlreadyAttributed;
        return out;
    }

    if (crashCheck.roundlyTapFaulted) {
        mark_exit_attributed(exitedPid, exitTickMs);
        out.safeModeActive = record_crash(nowUnixSec);
        out.crashRecorded = true;
        out.faultingModule = crashCheck.faultingModule;
        out.status = DelayedAttributionStatus::AttributedRoundlyTap;
        return out;
    }

    if (crashCheck.foundExplorerCrash) {
        mark_exit_attributed(exitedPid, exitTickMs);
        if (active_injection_pid() == exitedPid) {
            (void)clear_injection_marker();
        }
        out.faultingModule = crashCheck.faultingModule;
        out.status = DelayedAttributionStatus::AttributedNonRoundly;
        out.safeModeActive = safeModeActive_;
        return out;
    }

    const uint64_t elapsedMs = (nowTickMs >= exitTickMs) ? (nowTickMs - exitTickMs) : 0ull;
    if (elapsedMs > kWerAttributionMaxDelayMs) {
        out.status = DelayedAttributionStatus::Expired;
        return out;
    }

    out.status = DelayedAttributionStatus::Pending;
    return out;
}

DelayedAttributionResult Watchdog::recheck_explorer_crash_attribution(
    DWORD exitedPid,
    uint64_t exitTickMs,
    uint64_t nowTickMs,
    int64_t nowUnixSec) {
    if (exitedPid == 0 || is_exit_attributed(exitedPid, exitTickMs)) {
        return evaluate_delayed_wer_attribution(exitedPid, exitTickMs, nowTickMs, nowUnixSec, EventLogCrashCheck{});
    }
    const uint64_t elapsedSec = (nowTickMs >= exitTickMs) ? ((nowTickMs - exitTickMs) / 1000ull) : 0ull;
    const int64_t lookbackSec = (std::max)(kCrashWindowSeconds, static_cast<int64_t>(elapsedSec) + 30);
    const EventLogCrashCheck check = check_application_log_for_tap_crash(exitedPid, lookbackSec);
    return evaluate_delayed_wer_attribution(exitedPid, exitTickMs, nowTickMs, nowUnixSec, check);
}

bool Watchdog::record_crash(int64_t nowSec) {
    clear_injection_marker();
    prune_old_crashes(nowSec);
    crashTimestamps_.push_back(nowSec);
    save_crash_history();

    if (crashTimestamps_.size() >= kSafeModeCrashThreshold) {
        // D03: stay in Safe Mode even when the flag cannot be persisted (conservative in-memory state).
        safeModeActive_ = true;
        write_safe_mode_flag();
    }
    return safeModeActive_;
}

bool Watchdog::reset_safe_mode() {
    if (readOnly_) {
        safeModeActive_ = false;
        inMemoryMarkerActive_ = false;
        inMemoryMarkerPid_ = 0;
        crashTimestamps_.clear();
        attributedExits_.clear();
        return true;
    }
    // D03: confirm on-disk deletion before leaving Safe Mode; uncertainty keeps Safe Mode active.
    if (!delete_file_verified(safe_mode_flag_path())) {
        return false;
    }
    if (!delete_file_verified(marker_path())) {
        return false;
    }
    if (!delete_file_verified(crash_history_path())) {
        return false;
    }
    if (GetFileAttributesW(safe_mode_flag_path().c_str()) != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(marker_path().c_str()) != INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(crash_history_path().c_str()) != INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    safeModeActive_ = false;
    inMemoryMarkerPid_ = 0;
    crashTimestamps_.clear();
    attributedExits_.clear();
    return true;
}

size_t Watchdog::recent_crash_count(int64_t nowSec) const {
    size_t count = 0;
    for (int64_t ts : crashTimestamps_) {
        if (nowSec - ts >= 0 && nowSec - ts <= kCrashWindowSeconds) {
            ++count;
        }
    }
    return count;
}

void Watchdog::load_state() {
    safeModeActive_ = file_exists(safe_mode_flag_path());
    crashTimestamps_.clear();

    std::string raw;
    if (read_small_file(crash_history_path(), raw)) {
        std::istringstream iss(raw);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.empty()) continue;
            try {
                int64_t ts = std::stoll(line);
                if (ts > 0) {
                    crashTimestamps_.push_back(ts);
                }
            } catch (...) {
                // Skip malformed lines
            }
        }
    }
}

bool Watchdog::save_crash_history() const {
    if (readOnly_) return true;
    std::ostringstream oss;
    for (int64_t ts : crashTimestamps_) {
        oss << ts << "\n";
    }
    return write_small_file_atomic(crash_history_path(), oss.str());
}

bool Watchdog::write_safe_mode_flag() const {
    if (readOnly_) return true;
    return write_small_file_atomic(safe_mode_flag_path(), "safe_mode=1\n");
}

void Watchdog::prune_old_crashes(int64_t nowSec) {
    auto it = std::remove_if(crashTimestamps_.begin(), crashTimestamps_.end(), [nowSec](int64_t ts) {
        return (nowSec - ts) > kCrashWindowSeconds || ts > (nowSec + 300);
    });
    crashTimestamps_.erase(it, crashTimestamps_.end());
}

} // namespace roundly::daemon
