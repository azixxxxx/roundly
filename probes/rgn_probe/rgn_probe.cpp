#include <Unknwn.h>
#include <Windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <DispatcherQueue.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>

#include <windows.ui.composition.interop.h>

#include "probe_log.h"

#include <sstream>
#include <string>
#include <vector>

namespace wuc = winrt::Windows::UI::Composition;
namespace wucd = winrt::Windows::UI::Composition::Desktop;
using namespace roundly_probe;

namespace {

struct TaskbarInfo {
    HWND hwnd = nullptr;
    std::wstring className;
    RECT rect{};
    RECT extendedFrame{};
    UINT dpi = 96;
    LONG_PTR exStyle = 0;
    LONG_PTR style = 0;
    int rgnType = 0;
    RECT rgnBox{};
    BOOL visible = FALSE;
};

std::wstring get_exe_dir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    auto pos = s.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : s.substr(0, pos);
}

BOOL CALLBACK enum_taskbar_proc(HWND hwnd, LPARAM lp) {
    auto* list = reinterpret_cast<std::vector<TaskbarInfo>*>(lp);
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, 128);
    if (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
        TaskbarInfo info{};
        info.hwnd = hwnd;
        info.className = cls;
        GetWindowRect(hwnd, &info.rect);
        DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &info.extendedFrame, sizeof(info.extendedFrame));
        info.dpi = GetDpiForWindow(hwnd);
        info.exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        info.style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        info.visible = IsWindowVisible(hwnd);
        HRGN rgn = CreateRectRgn(0, 0, 0, 0);
        info.rgnType = GetWindowRgn(hwnd, rgn);
        if (info.rgnType != ERROR) {
            GetRgnBox(rgn, &info.rgnBox);
        }
        DeleteObject(rgn);
        list->push_back(info);
    }
    return TRUE;
}

LRESULT CALLBACK solid_blue_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(25, 115, 210));
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void pump_ms(DWORD ms) {
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < ms) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
}

} // namespace

int wmain() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
    winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
    CreateDispatcherQueueController(dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
    wuc::Compositor compositor;
    auto compDesktopInterop = compositor.as<ABI::Windows::UI::Composition::Desktop::ICompositorDesktopInterop>();

    std::vector<TaskbarInfo> taskbars;
    EnumWindows(enum_taskbar_proc, reinterpret_cast<LPARAM>(&taskbars));

    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    UINT_PTR gotPos = SHAppBarMessage(ABM_GETTASKBARPOS, &abd);
    UINT_PTR abState = SHAppBarMessage(ABM_GETSTATE, &abd);

    // Replica island window + SetWindowRgn click-through test
    WNDCLASSEXW wc{ sizeof(WNDCLASSEXW), 0, solid_blue_wnd_proc, 0, 0, GetModuleHandleW(nullptr), nullptr, nullptr, nullptr, nullptr, L"RoundlyRgnProbeWnd", nullptr };
    RegisterClassExW(&wc);

    HWND catchWnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        L"RoundlyRgnProbeWnd", L"CatchWnd", WS_POPUP,
        300, 280, 420, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);

    HWND islandWnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        L"RoundlyRgnProbeWnd", L"IslandWnd", WS_POPUP,
        300, 300, 420, 72, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);

    ShowWindow(catchWnd, SW_SHOWNOACTIVATE);
    ShowWindow(islandWnd, SW_SHOWNOACTIVATE);
    SetWindowPos(islandWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(catchWnd, islandWnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    UpdateWindow(catchWnd);

    BOOL useHb = TRUE;
    HRESULT hrDwmHb = DwmSetWindowAttribute(islandWnd, DWMWA_USE_HOSTBACKDROPBRUSH, &useHb, sizeof(useHb));

    wucd::DesktopWindowTarget target{ nullptr };
    HRESULT hrTarget = compDesktopInterop->CreateDesktopWindowTarget(
        islandWnd, FALSE, reinterpret_cast<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget**>(winrt::put_abi(target)));
    if (SUCCEEDED(hrTarget)) {
        auto root = compositor.CreateContainerVisual();
        root.Size({ 420.0f, 72.0f });

        auto make_island = [&](float x, float y, float w, float h) {
            auto sp = compositor.CreateSpriteVisual();
            sp.Offset({ x, y, 0.0f });
            sp.Size({ w, h });
            sp.Brush(compositor.CreateHostBackdropBrush());
            auto sh = compositor.CreateDropShadow();
            sh.BlurRadius(10.0f);
            sh.Offset({ 0.0f, 2.0f, 0.0f });
            sh.Color(winrt::Windows::UI::Color{ 140, 0, 0, 0 });
            sp.Shadow(sh);
            root.Children().InsertAtTop(sp);
        };
        // Island 1: [16..166] (global x: 316..466)
        // Gap:      [166..226] (60px wide, global x: 466..526)
        // Island 2: [226..406] (global x: 526..706)
        make_island(16.0f, 8.0f, 150.0f, 52.0f);
        make_island(226.0f, 8.0f, 180.0f, 52.0f);
        target.Root(root);
    }

    // Apply HRGN with shadow margin + Fitts' edge extension to bottom of window (72)
    HRGN r1 = CreateRoundRectRgn(6, 2, 176, 72, 24, 24);
    HRGN r2 = CreateRoundRectRgn(216, 2, 416, 72, 24, 24);
    HRGN combined = CreateRectRgn(0, 0, 0, 0);
    int rgnCombineCode = CombineRgn(combined, r1, r2, RGN_OR);
    int setRgnOk = SetWindowRgn(islandWnd, combined, TRUE); // OS owns combined if non-zero
    DeleteObject(r1);
    DeleteObject(r2);
    if (!setRgnOk) DeleteObject(combined);

    pump_ms(300);

    HRGN readBackRgn = CreateRectRgn(0, 0, 0, 0);
    int readBackType = GetWindowRgn(islandWnd, readBackRgn);
    DeleteObject(readBackRgn);

    HWND hitIsland1 = WindowFromPoint(POINT{ 390, 334 });
    HWND hitGap     = WindowFromPoint(POINT{ 496, 334 });
    HWND hitIsland2 = WindowFromPoint(POINT{ 610, 334 });

    bool island1Ok = (hitIsland1 == islandWnd);
    bool gapClickThroughOk = (hitGap == catchWnd);
    bool island2Ok = (hitIsland2 == islandWnd);

    DestroyWindow(islandWnd);
    DestroyWindow(catchWnd);

    std::ostringstream json;
    json << "{\n";
    json << "  \"appbar_gettaskbarpos_ok\": " << (gotPos ? "true" : "false") << ",\n";
    json << "  \"appbar_edge\": " << abd.uEdge << ",\n";
    json << "  \"appbar_rect\": [" << abd.rc.left << "," << abd.rc.top << "," << abd.rc.right << "," << abd.rc.bottom << "],\n";
    json << "  \"appbar_state\": " << abState << ",\n";
    json << "  \"taskbars\": [\n";
    for (size_t i = 0; i < taskbars.size(); ++i) {
        const auto& tb = taskbars[i];
        if (i > 0) json << ",\n";
        json << "    {"
             << "\"hwnd\": " << reinterpret_cast<uintptr_t>(tb.hwnd) << ", "
             << "\"class\": " << json_escape(tb.className) << ", "
             << "\"visible\": " << (tb.visible ? "true" : "false") << ", "
             << "\"dpi\": " << tb.dpi << ", "
             << "\"rect\": [" << tb.rect.left << "," << tb.rect.top << "," << tb.rect.right << "," << tb.rect.bottom << "], "
             << "\"extended_frame\": [" << tb.extendedFrame.left << "," << tb.extendedFrame.top << "," << tb.extendedFrame.right << "," << tb.extendedFrame.bottom << "], "
             << "\"ex_style\": " << tb.exStyle << ", "
             << "\"style\": " << tb.style << ", "
             << "\"rgn_type\": " << tb.rgnType << ", "
             << "\"rgn_box\": [" << tb.rgnBox.left << "," << tb.rgnBox.top << "," << tb.rgnBox.right << "," << tb.rgnBox.bottom << "]"
             << "}";
    }
    json << "\n  ],\n";
    json << "  \"replica_rgn_test\": {\n";
    json << "    \"hr_dwm_use_host_backdrop\": " << json_escape(hr_hex(hrDwmHb)) << ",\n";
    json << "    \"hr_target\": " << json_escape(hr_hex(hrTarget)) << ",\n";
    json << "    \"combine_rgn_code\": " << rgnCombineCode << ",\n";
    json << "    \"set_window_rgn_ok\": " << (setRgnOk != 0 ? "true" : "false") << ",\n";
    json << "    \"readback_rgn_type\": " << readBackType << ",\n";
    json << "    \"hit_island1_ok\": " << (island1Ok ? "true" : "false") << ",\n";
    json << "    \"hit_gap_clickthrough_ok\": " << (gapClickThroughOk ? "true" : "false") << ",\n";
    json << "    \"hit_island2_ok\": " << (island2Ok ? "true" : "false") << "\n";
    json << "  }\n";
    json << "}\n";

    std::wstring outPath = get_exe_dir() + L"\\rgn_probe_report.json";
    write_text_file_utf8(outPath, json.str());
    wprintf(L"rgn_probe completed. Report: %s\n", outPath.c_str());
    return 0;
}
