#include <Unknwn.h>
#include <Windows.h>
#include <olectl.h>
#include <ocidl.h>
#include <xamlom.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>

#include <windows.ui.composition.interop.h>

#include "probe_log.h"

#include <atomic>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace wuc = winrt::Windows::UI::Composition;
namespace wux = winrt::Windows::UI::Xaml;
using namespace roundly_probe;

// {7F3A9B2C-4E11-4D8A-9C35-1A2B3C4D5E6F}
static constexpr CLSID CLSID_RoundlyTapProbe =
    { 0x7f3a9b2c, 0x4e11, 0x4d8a, { 0x9c, 0x35, 0x1a, 0x2b, 0x3c, 0x4d, 0x5e, 0x6f } };

static std::atomic<long> g_dllRefCount{ 0 };

namespace {

struct NodeRecord {
    InstanceHandle handle = 0;
    InstanceHandle parent = 0;
    uint32_t childIndex = 0;
    uint32_t numChildren = 0;
    std::wstring type;
    std::wstring name;
    std::wstring automationId;
    std::wstring automationName;
    double actualWidth = -1.0;
    double actualHeight = -1.0;
    std::wstring visibility;
    std::wstring cornerRadius;
    std::wstring margin;
};

struct CompCapabilityReport {
    bool probed = false;
    std::wstring probedElement;
    HRESULT hrGetElementVisual = E_PENDING;
    HRESULT hrHostBackdropBrush = E_PENDING;
    HRESULT hrVisualSurface = E_PENDING;
    HRESULT hrShapeVisual = E_PENDING;
    HRESULT hrMaskBrush = E_PENDING;
    HRESULT hrHostBackdropInMaskBrush = E_PENDING;
    HRESULT hrRoundedRectGeo = E_PENDING;
    HRESULT hrGeometricClip = E_PENDING;
    bool hasCompositorInterop = false;
};

std::wstring thickness_to_str(const wux::Thickness& t) {
    wchar_t buf[96]{};
    swprintf_s(buf, L"%.1f,%.1f,%.1f,%.1f", t.Left, t.Top, t.Right, t.Bottom);
    return buf;
}

std::wstring corner_to_str(const wux::CornerRadius& c) {
    wchar_t buf[96]{};
    swprintf_s(buf, L"%.1f,%.1f,%.1f,%.1f", c.TopLeft, c.TopRight, c.BottomRight, c.BottomLeft);
    return buf;
}

void read_fallback_config(std::wstring& outPath, std::wstring& outEvent) {
    wchar_t tmp[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n >= MAX_PATH) return;
    std::wstring cfgPath = std::wstring(tmp) + L"roundly_tap_probe_cfg.txt";
    HANDLE f = CreateFileW(cfgPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char buf[2048]{};
    DWORD rd = 0;
    BOOL ok = ReadFile(f, buf, sizeof(buf) - 1, &rd, nullptr);
    CloseHandle(f);
    if (!ok || rd == 0) return;
    std::string raw(buf, rd);
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n')) raw.pop_back();
    std::wstring w = utf8_to_wide(raw);
    auto sep = w.find(L'|');
    if (sep != std::wstring::npos) {
        outPath = w.substr(0, sep);
        outEvent = w.substr(sep + 1);
    }
}

class RoundlyTapSite final : public IObjectWithSite, public IVisualTreeServiceCallback2 {
public:
    RoundlyTapSite() {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
    }

    ~RoundlyTapSite() {
        cleanup_timer();
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IObjectWithSite)) {
            *ppv = static_cast<IObjectWithSite*>(this);
        } else if (riid == __uuidof(IVisualTreeServiceCallback) || riid == __uuidof(IVisualTreeServiceCallback2)) {
            *ppv = static_cast<IVisualTreeServiceCallback2*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (count == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(count);
    }

    // IObjectWithSite — NEVER block, NEVER throw
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) noexcept override {
        try {
            if (!pUnkSite) {
                m_stopping.store(true, std::memory_order_release);
                finalize_and_write();
                std::lock_guard<std::mutex> lock(m_comMutex);
                if (m_vts && !m_unadvised.exchange(true, std::memory_order_acq_rel)) {
                    m_vts->UnadviseVisualTreeChange(this);
                }
                m_vts = nullptr;
                m_diag = nullptr;
                m_site = nullptr;
                m_coreDisp = nullptr;
                m_dq = nullptr;
                return S_OK;
            }

            {
                std::lock_guard<std::mutex> lock(m_comMutex);
                m_site.copy_from(pUnkSite);
                pUnkSite->QueryInterface(IID_PPV_ARGS(m_diag.put()));
                pUnkSite->QueryInterface(IID_PPV_ARGS(m_vts.put()));

                if (m_diag) {
                    BSTR bInit = nullptr;
                    if (SUCCEEDED(m_diag->GetInitializationData(&bInit)) && bInit) {
                        std::wstring initStr(bInit, SysStringLen(bInit));
                        SysFreeString(bInit);
                        auto sep = initStr.find(L'|');
                        if (sep != std::wstring::npos) {
                            m_outputPath = initStr.substr(0, sep);
                            m_eventName = initStr.substr(sep + 1);
                        }
                    }

                    winrt::com_ptr<IInspectable> dispInsp;
                    if (SUCCEEDED(m_diag->GetDispatcher(dispInsp.put())) && dispInsp) {
                        winrt::Windows::Foundation::IInspectable rtDisp{ nullptr };
                        winrt::attach_abi(rtDisp, dispInsp.detach());
                        m_coreDisp = rtDisp.try_as<winrt::Windows::UI::Core::CoreDispatcher>();
                    }
                    try {
                        m_dq = winrt::Windows::System::DispatcherQueue::GetForCurrentThread();
                    } catch (...) {
                    }
                }

                if (m_outputPath.empty() || m_eventName.empty()) {
                    read_fallback_config(m_outputPath, m_eventName);
                }
            }

            m_startTick.store(GetTickCount64(), std::memory_order_release);
            schedule_debounce_timer(1500);

            if (m_vts) {
                m_hrAdvise = m_vts->AdviseVisualTreeChange(this);
            } else {
                m_hrAdvise = E_NOINTERFACE;
            }
            return S_OK;
        } catch (...) {
            return S_OK;
        }
    }

    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppvSite) noexcept override {
        try {
            if (!ppvSite) return E_POINTER;
            *ppvSite = nullptr;
            std::lock_guard<std::mutex> lock(m_comMutex);
            if (!m_site) return E_FAIL;
            return m_site->QueryInterface(riid, ppvSite);
        } catch (...) {
            return E_FAIL;
        }
    }

    // IVisualTreeServiceCallback — 100% READ-ONLY
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(
        ParentChildRelation relation,
        VisualElement element,
        VisualMutationType mutationType) noexcept override {
        try {
            if (m_stopping.load(std::memory_order_acquire) || m_written.load(std::memory_order_acquire)) {
                return S_OK;
            }

            if (mutationType == Add) {
                NodeRecord rec{};
                rec.handle = element.Handle;
                rec.parent = relation.Parent;
                rec.childIndex = relation.ChildIndex;
                rec.numChildren = element.NumChildren;
                if (element.Type) rec.type.assign(element.Type, SysStringLen(element.Type));
                if (element.Name) rec.name.assign(element.Name, SysStringLen(element.Name));

                winrt::com_ptr<IInspectable> inspAbi;
                if (m_diag && SUCCEEDED(m_diag->GetIInspectableFromHandle(element.Handle, inspAbi.put())) && inspAbi) {
                    try {
                        winrt::Windows::Foundation::IInspectable insp{ nullptr };
                        winrt::attach_abi(insp, inspAbi.detach());
                        if (auto fe = insp.try_as<wux::FrameworkElement>()) {
                            rec.actualWidth = fe.ActualWidth();
                            rec.actualHeight = fe.ActualHeight();
                            rec.margin = thickness_to_str(fe.Margin());
                            rec.visibility = (fe.Visibility() == wux::Visibility::Visible) ? L"Visible" : L"Collapsed";
                            rec.automationId = wux::Automation::AutomationProperties::GetAutomationId(fe).c_str();
                            rec.automationName = wux::Automation::AutomationProperties::GetName(fe).c_str();

                            if (auto border = fe.try_as<wux::Controls::Border>()) {
                                rec.cornerRadius = corner_to_str(border.CornerRadius());
                            } else if (auto ctrl = fe.try_as<wux::Controls::Control>()) {
                                rec.cornerRadius = corner_to_str(ctrl.CornerRadius());
                            }

                            bool isTaskbarTarget = (rec.type.find(L"TaskbarFrame") != std::wstring::npos ||
                                                    rec.name == L"TaskbarFrame");
                            if (!m_compReport.probed && (isTaskbarTarget || (rec.actualWidth > 0 && rec.actualHeight > 0))) {
                                probe_composition_readonly(fe, rec.type + L"#" + rec.name);
                            }
                        }
                    } catch (...) {
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(m_dataMutex);
                    if (m_nodes.size() < 1500) {
                        m_nodes.push_back(std::move(rec));
                    }
                    ++m_totalAddEvents;
                }
            } else if (mutationType == Remove) {
                std::lock_guard<std::mutex> lock(m_dataMutex);
                ++m_totalRemoveEvents;
            }

            uint64_t elapsed = GetTickCount64() - m_startTick.load(std::memory_order_acquire);
            if (elapsed < 3500) {
                schedule_debounce_timer(1500);
            }
            return S_OK;
        } catch (...) {
            return S_OK;
        }
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(
        InstanceHandle,
        VisualElementState,
        LPCWSTR) noexcept override {
        return S_OK;
    }

private:
    void probe_composition_readonly(const wux::FrameworkElement& fe, const std::wstring& label) {
        m_compReport.probed = true;
        m_compReport.probedElement = label;
        try {
            auto vis = wux::Hosting::ElementCompositionPreview::GetElementVisual(fe);
            m_compReport.hrGetElementVisual = S_OK;
            auto comp = vis.Compositor();
            m_compReport.hasCompositorInterop = (comp.try_as<ABI::Windows::UI::Composition::ICompositorInterop>() != nullptr);

            try {
                auto hb = comp.CreateHostBackdropBrush();
                m_compReport.hrHostBackdropBrush = hb ? S_OK : E_FAIL;
                try {
                    auto mb = comp.CreateMaskBrush();
                    mb.Source(hb);
                    m_compReport.hrHostBackdropInMaskBrush = S_OK;
                } catch (const winrt::hresult_error& e) {
                    m_compReport.hrHostBackdropInMaskBrush = e.code();
                }
            } catch (const winrt::hresult_error& e) {
                m_compReport.hrHostBackdropBrush = e.code();
            }

            try {
                auto vs = comp.CreateVisualSurface();
                m_compReport.hrVisualSurface = vs ? S_OK : E_FAIL;
            } catch (const winrt::hresult_error& e) {
                m_compReport.hrVisualSurface = e.code();
            }

            try {
                auto sv = comp.CreateShapeVisual();
                m_compReport.hrShapeVisual = sv ? S_OK : E_FAIL;
            } catch (const winrt::hresult_error& e) {
                m_compReport.hrShapeVisual = e.code();
            }

            try {
                auto mb = comp.CreateMaskBrush();
                m_compReport.hrMaskBrush = mb ? S_OK : E_FAIL;
            } catch (const winrt::hresult_error& e) {
                m_compReport.hrMaskBrush = e.code();
            }

            try {
                auto rg = comp.CreateRoundedRectangleGeometry();
                m_compReport.hrRoundedRectGeo = rg ? S_OK : E_FAIL;
                if (rg) {
                    auto gc = comp.CreateGeometricClip(rg);
                    m_compReport.hrGeometricClip = gc ? S_OK : E_FAIL;
                }
            } catch (const winrt::hresult_error& e) {
                if (m_compReport.hrRoundedRectGeo == E_PENDING) m_compReport.hrRoundedRectGeo = e.code();
                else m_compReport.hrGeometricClip = e.code();
            }
        } catch (const winrt::hresult_error& e) {
            m_compReport.hrGetElementVisual = e.code();
        } catch (...) {
            m_compReport.hrGetElementVisual = E_FAIL;
        }
    }

    void schedule_debounce_timer(DWORD delayMs) {
        std::lock_guard<std::mutex> lock(m_timerMutex);
        if (m_stopping.load(std::memory_order_acquire) || m_written.load(std::memory_order_acquire)) return;
        if (!m_timer) {
            m_timer = CreateThreadpoolTimer(timer_cb, this, nullptr);
        }
        if (m_timer) {
            ULARGE_INTEGER ul{};
            ul.QuadPart = static_cast<ULONGLONG>(-static_cast<LONGLONG>(delayMs) * 10000LL);
            FILETIME ft{ ul.LowPart, ul.HighPart };
            SetThreadpoolTimer(m_timer, &ft, 0, 100);
        }
    }

    void cleanup_timer() {
        PTP_TIMER t = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_timerMutex);
            t = m_timer;
            m_timer = nullptr;
        }
        if (t) {
            SetThreadpoolTimer(t, nullptr, 0, 0);
            if (m_timerThreadId.load(std::memory_order_acquire) != GetCurrentThreadId()) {
                WaitForThreadpoolTimerCallbacks(t, TRUE);
            }
            CloseThreadpoolTimer(t);
        }
    }

    static void CALLBACK timer_cb(PTP_CALLBACK_INSTANCE, PVOID ctx, PTP_TIMER) {
        auto* self = static_cast<RoundlyTapSite*>(ctx);
        if (!self) return;
        self->m_timerThreadId.store(GetCurrentThreadId(), std::memory_order_release);
        try {
            self->AddRef();
            bool dispatched = false;
            auto onUi = [self]() {
                try {
                    self->finalize_and_write();
                    std::lock_guard<std::mutex> lock(self->m_comMutex);
                    if (self->m_vts && !self->m_unadvised.exchange(true, std::memory_order_acq_rel)) {
                        self->m_vts->UnadviseVisualTreeChange(self);
                    }
                } catch (...) {}
                self->Release();
            };

            if (self->m_coreDisp) {
                try {
                    self->m_coreDisp.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Normal, onUi);
                    dispatched = true;
                } catch (...) {}
            } else if (self->m_dq) {
                try {
                    dispatched = self->m_dq.TryEnqueue(onUi);
                } catch (...) {}
            }
            if (!dispatched) {
                self->finalize_and_write();
                self->Release();
            }
        } catch (...) {
        }
    }

    void finalize_and_write() {
        if (m_written.exchange(true, std::memory_order_acq_rel)) return;

        std::vector<NodeRecord> nodesCopy;
        uint64_t adds = 0, removes = 0;
        {
            std::lock_guard<std::mutex> lock(m_dataMutex);
            nodesCopy = m_nodes;
            adds = m_totalAddEvents;
            removes = m_totalRemoveEvents;
        }

        std::ostringstream json;
        json << "{\n";
        json << "  \"hr_advise_visual_tree_change\": " << json_escape(hr_hex(m_hrAdvise)) << ",\n";
        json << "  \"total_add_events\": " << adds << ",\n";
        json << "  \"total_remove_events\": " << removes << ",\n";
        json << "  \"captured_nodes\": " << nodesCopy.size() << ",\n";
        json << "  \"composition_probe\": {\n";
        json << "    \"probed\": " << (m_compReport.probed ? "true" : "false") << ",\n";
        json << "    \"element\": " << json_escape(m_compReport.probedElement) << ",\n";
        json << "    \"hr_get_element_visual\": " << json_escape(hr_hex(m_compReport.hrGetElementVisual)) << ",\n";
        json << "    \"has_compositor_interop\": " << (m_compReport.hasCompositorInterop ? "true" : "false") << ",\n";
        json << "    \"hr_host_backdrop_brush\": " << json_escape(hr_hex(m_compReport.hrHostBackdropBrush)) << ",\n";
        json << "    \"hr_host_backdrop_in_mask_brush\": " << json_escape(hr_hex(m_compReport.hrHostBackdropInMaskBrush)) << ",\n";
        json << "    \"hr_visual_surface\": " << json_escape(hr_hex(m_compReport.hrVisualSurface)) << ",\n";
        json << "    \"hr_shape_visual\": " << json_escape(hr_hex(m_compReport.hrShapeVisual)) << ",\n";
        json << "    \"hr_mask_brush\": " << json_escape(hr_hex(m_compReport.hrMaskBrush)) << ",\n";
        json << "    \"hr_rounded_rect_geo\": " << json_escape(hr_hex(m_compReport.hrRoundedRectGeo)) << ",\n";
        json << "    \"hr_geometric_clip\": " << json_escape(hr_hex(m_compReport.hrGeometricClip)) << "\n";
        json << "  },\n";
        json << "  \"nodes\": [\n";
        for (size_t i = 0; i < nodesCopy.size(); ++i) {
            const auto& n = nodesCopy[i];
            if (i > 0) json << ",\n";
            json << "    {"
                 << "\"handle\": " << n.handle << ", "
                 << "\"parent\": " << n.parent << ", "
                 << "\"idx\": " << n.childIndex << ", "
                 << "\"children\": " << n.numChildren << ", "
                 << "\"type\": " << json_escape(n.type) << ", "
                 << "\"name\": " << json_escape(n.name) << ", "
                 << "\"auto_id\": " << json_escape(n.automationId) << ", "
                 << "\"auto_name\": " << json_escape(n.automationName) << ", "
                 << "\"w\": " << n.actualWidth << ", "
                 << "\"h\": " << n.actualHeight << ", "
                 << "\"vis\": " << json_escape(n.visibility) << ", "
                 << "\"corner\": " << json_escape(n.cornerRadius) << ", "
                 << "\"margin\": " << json_escape(n.margin)
                 << "}";
        }
        json << "\n  ]\n";
        json << "}\n";

        if (!m_outputPath.empty()) {
            write_text_file_utf8(m_outputPath, json.str());
        }
        if (!m_eventName.empty()) {
            HANDLE evt = OpenEventW(EVENT_MODIFY_STATE, FALSE, m_eventName.c_str());
            if (evt) {
                SetEvent(evt);
                CloseHandle(evt);
            }
        }
    }

    std::atomic<long> m_refCount{ 1 };
    std::atomic<bool> m_stopping{ false };
    std::atomic<bool> m_written{ false };
    std::atomic<bool> m_unadvised{ false };
    std::atomic<uint64_t> m_startTick{ 0 };

    std::mutex m_comMutex;
    winrt::com_ptr<IUnknown> m_site;
    winrt::com_ptr<IXamlDiagnostics> m_diag;
    winrt::com_ptr<IVisualTreeService3> m_vts;
    winrt::Windows::UI::Core::CoreDispatcher m_coreDisp{ nullptr };
    winrt::Windows::System::DispatcherQueue m_dq{ nullptr };
    HRESULT m_hrAdvise = E_PENDING;
    std::wstring m_outputPath;
    std::wstring m_eventName;

    std::mutex m_timerMutex;
    PTP_TIMER m_timer = nullptr;
    std::atomic<DWORD> m_timerThreadId{ 0 };

    std::mutex m_dataMutex;
    std::vector<NodeRecord> m_nodes;
    uint64_t m_totalAddEvents = 0;
    uint64_t m_totalRemoveEvents = 0;
    CompCapabilityReport m_compReport{};
};

class RoundlyTapClassFactory final : public IClassFactory {
public:
    RoundlyTapClassFactory() { g_dllRefCount.fetch_add(1, std::memory_order_relaxed); }
    ~RoundlyTapClassFactory() { g_dllRefCount.fetch_sub(1, std::memory_order_relaxed); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        long count = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (count == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(count);
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) noexcept override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;
        try {
            auto* obj = new RoundlyTapSite();
            HRESULT hr = obj->QueryInterface(riid, ppv);
            obj->Release();
            return hr;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) noexcept override {
        if (fLock) g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        else g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    std::atomic<long> m_refCount{ 1 };
};

} // namespace

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid != CLSID_RoundlyTapProbe) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    try {
        auto* factory = new RoundlyTapClassFactory();
        HRESULT hr = factory->QueryInterface(riid, ppv);
        factory->Release();
        return hr;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}

STDAPI DllCanUnloadNow() {
    return (g_dllRefCount.load(std::memory_order_acquire) == 0) ? S_OK : S_FALSE;
}
