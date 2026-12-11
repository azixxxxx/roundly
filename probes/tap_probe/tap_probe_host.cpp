#include <Windows.h>
#include <objbase.h>
#include <xamlom.h>

#include "probe_log.h"

#include <sstream>
#include <string>
#include <vector>

using namespace roundly_probe;

// {7F3A9B2C-4E11-4D8A-9C35-1A2B3C4D5E6F}
static constexpr CLSID CLSID_RoundlyTapProbe =
    { 0x7f3a9b2c, 0x4e11, 0x4d8a, { 0x9c, 0x35, 0x1a, 0x2b, 0x3c, 0x4d, 0x5e, 0x6f } };

using PFN_InitializeXamlDiagnosticsEx = HRESULT(WINAPI*)(
    LPCWSTR endPointName,
    DWORD pid,
    LPCWSTR wszDllXamlDiagnostics,
    LPCWSTR wszTAPDllName,
    CLSID tapClsid,
    LPCWSTR wszInitializationData);

namespace {

std::wstring get_exe_dir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    auto pos = s.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : s.substr(0, pos);
}

DWORD get_taskbar_pid() {
    HWND hwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!hwnd) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return pid;
}

} // namespace

int wmain() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    std::wstring exeDir = get_exe_dir();
    std::wstring reportPath = exeDir + L"\\tap_probe_report.json";
    std::wstring hostReportPath = exeDir + L"\\tap_probe_host_report.json";
    std::wstring eventName = L"Local\\RoundlyTapProbeDone";

    DWORD explorerPidBefore = get_taskbar_pid();

    // Stage RoundlyTapProbe.dll with a unique filename so explorer never locks our build output
    std::wstring srcDll = exeDir + L"\\RoundlyTapProbe.dll";
    std::wstring stageDir = exeDir + L"\\stage";
    CreateDirectoryW(stageDir.c_str(), nullptr);
    wchar_t stagedName[128]{};
    swprintf_s(stagedName, L"RoundlyTapProbe_%llu.dll", GetTickCount64());
    std::wstring stagedDll = stageDir + L"\\" + stagedName;
    BOOL copyOk = CopyFileW(srcDll.c_str(), stagedDll.c_str(), FALSE);

    // Fallback config file in %TEMP%
    std::wstring initData = reportPath + L"|" + eventName;
    wchar_t tmp[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tmp) > 0) {
        std::wstring cfgPath = std::wstring(tmp) + L"roundly_tap_probe_cfg.txt";
        write_text_file_utf8(cfgPath, wide_to_utf8(initData));
    }

    UniqueHandle hDone(CreateEventW(nullptr, TRUE, FALSE, eventName.c_str()));

    HMODULE hWux = LoadLibraryW(L"Windows.UI.Xaml.dll");
    auto pIxde = hWux
        ? reinterpret_cast<PFN_InitializeXamlDiagnosticsEx>(GetProcAddress(hWux, "InitializeXamlDiagnosticsEx"))
        : nullptr;

    struct Attempt {
        std::wstring conn;
        HRESULT hr;
    };
    std::vector<Attempt> attempts;
    std::wstring selectedConn;
    HRESULT finalHr = E_FAIL;
    DWORD waitResult = WAIT_FAILED;

    if (explorerPidBefore != 0 && copyOk && pIxde) {
        for (int i = 1; i <= 64; ++i) {
            wchar_t connBuf[64]{};
            swprintf_s(connBuf, L"VisualDiagConnection%d", i);
            HRESULT hr = pIxde(
                connBuf,
                explorerPidBefore,
                L"",
                stagedDll.c_str(),
                CLSID_RoundlyTapProbe,
                initData.c_str());
            attempts.push_back({ connBuf, hr });
            if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
                selectedConn = connBuf;
                finalHr = hr;
                break;
            }
        }
        if (SUCCEEDED(finalHr) && hDone.valid()) {
            waitResult = WaitForSingleObject(hDone.get(), 10000);
        }
    }

    DWORD explorerPidAfter = get_taskbar_pid();

    std::ostringstream json;
    json << "{\n";
    json << "  \"explorer_pid_before\": " << explorerPidBefore << ",\n";
    json << "  \"explorer_pid_after\": " << explorerPidAfter << ",\n";
    json << "  \"explorer_pid_unchanged\": " << ((explorerPidBefore != 0 && explorerPidBefore == explorerPidAfter) ? "true" : "false") << ",\n";
    json << "  \"staged_dll\": " << json_escape(stagedDll) << ",\n";
    json << "  \"dll_copied\": " << (copyOk ? "true" : "false") << ",\n";
    json << "  \"ixde_resolved\": " << (pIxde ? "true" : "false") << ",\n";
    json << "  \"selected_connection\": " << json_escape(selectedConn) << ",\n";
    json << "  \"initialize_hr\": " << json_escape(hr_hex(finalHr)) << ",\n";
    json << "  \"wait_result\": " << waitResult << ",\n";
    json << "  \"attempts_count\": " << attempts.size() << ",\n";
    json << "  \"attempts\": [\n";
    for (size_t i = 0; i < attempts.size(); ++i) {
        if (i > 0) json << ",\n";
        json << "    {\"connection\": " << json_escape(attempts[i].conn)
             << ", \"hr\": " << json_escape(hr_hex(attempts[i].hr)) << "}";
    }
    json << "\n  ]\n";
    json << "}\n";

    write_text_file_utf8(hostReportPath, json.str());
    wprintf(L"tap_probe_host finished. Explorer PID: %lu -> %lu, IXDE HR: 0x%08X, Wait: %lu\n",
        explorerPidBefore, explorerPidAfter, static_cast<unsigned int>(finalHr), waitResult);

    if (hWux) FreeLibrary(hWux);
    CoUninitialize();
    return 0;
}
