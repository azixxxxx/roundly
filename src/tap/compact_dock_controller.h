#pragma once

#include <Unknwn.h>
#include <Windows.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#include "compact_dock_solver.h"
#include "property_rollback.h"
#include "rgn_calculator.h"
#include "roundly_types.h"
#include "selector_engine.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace roundly::tap {

inline constexpr const wchar_t* kPropRenderTransform = L"UIElement.RenderTransform";

struct CompactDockRootRequest {
    uint64_t rootH = 0;
    HWND tbHwnd = nullptr;
    bool hasConfirmedHwndBinding = false;
    uint32_t monitorKey = 0;
    TaskbarEdge edge = TaskbarEdge::Bottom;
    uint32_t dpi = 96;
    float dpiScale = 1.0f;
    float windowMainPx = 0.0f;
    float windowCrossPx = 0.0f;
    float bgOriginMainPx = 0.0f;
    bool isRtl = false;
    bool autoHideActive = false;
    bool hasNativeOverflow = false;
    bool compactRequested = false;
    bool hasUnarrangedElement = false;
    uint64_t treeGeneration = 0;
    uint32_t configRevision = 0;

    const RoundlyConfigSnapshot* config = nullptr;
    const ChromeFitPlan* fitPlan = nullptr;

    winrt::Windows::UI::Xaml::FrameworkElement taskbarFrame{ nullptr };
    winrt::Windows::UI::Xaml::FrameworkElement bgControl{ nullptr };

    uint64_t repeaterHandle = 0;
    winrt::Windows::UI::Xaml::FrameworkElement repeaterEl{ nullptr };

    uint64_t trayFrameHandle = 0;
    winrt::Windows::UI::Xaml::FrameworkElement trayFrameEl{ nullptr };

    uint64_t showDesktopHandle = 0;
    winrt::Windows::UI::Xaml::FrameworkElement showDesktopEl{ nullptr };

    uint64_t clockHandle = 0;
    winrt::Windows::UI::Xaml::FrameworkElement clockEl{ nullptr };

    const XamlTreeIndex* treeIndex = nullptr;
    std::vector<MeasuredElement>* elements = nullptr; // Input: raw measured px; Output: post-solver px
    std::vector<std::pair<uint64_t, winrt::Windows::UI::Xaml::FrameworkElement>> startGroupElements;
    std::vector<std::pair<uint64_t, winrt::Windows::UI::Xaml::FrameworkElement>> appGroupElements;
    std::unordered_set<uint64_t> inRepeaterHandles;
    std::function<void(DWORD delayMs)> scheduleRefresh;
};

struct CompactDockEvalResult {
    bool active = false;
    bool inFallback = false;
    CompactDockFallbackReason fallbackReason = CompactDockFallbackReason::None;
    bool transformsWritten = false;
    bool needStabilizationCheck = false;
    bool showDesktopCounterShifted = false;
    int32_t appliedAppsOffsetPx = 0;
    int32_t appliedTrayOffsetPx = 0;
    int32_t appliedStartRelOffsetPx = 0;
    int32_t appliedShowDesktopOffsetPx = 0;
    int32_t appliedClockRelOffsetPx = 0;
    std::string diagNote;
};

// Manages per-HWND HRGN preservation and EqualRgn deduplication so identical SetWindowRgn calls
// do not spam WM_WINDOWPOSCHANGED messages.
class HwndRgnDeduplicator {
public:
    HwndRgnDeduplicator() = default;
    ~HwndRgnDeduplicator() { reset_all(); }

    HwndRgnDeduplicator(const HwndRgnDeduplicator&) = delete;
    HwndRgnDeduplicator& operator=(const HwndRgnDeduplicator&) = delete;

    // Applies `rgn` to `hwnd` only when different from last applied region; captures original HRGN on first touch.
    bool apply_rgn(HWND hwnd, RgnResult& rgn) noexcept;

    // Restores the original HRGN (or nullptr) for a single HWND and releases cached handles.
    void restore_hwnd(HWND hwnd) noexcept;

    // Restores original HRGNs for all touched HWNDs.
    void restore_all() noexcept;

    void reset_all() noexcept { restore_all(); }

private:
    struct Entry {
        bool hasSavedOriginal = false;
        bool origWasCustom = false;
        HRGN origHrgn = nullptr;

        bool lastWasCustom = false;
        HRGN lastAppliedHrgn = nullptr;
    };

    std::unordered_map<HWND, Entry> m_entries;
};

// Coordinates per-XAML-root Compact Dock measurement, safety checks, RenderTransform application,
// stabilization limits, drag-and-drop freeze, and isolated PropertyRollback unwinding.
class CompactDockController {
public:
    CompactDockController() = default;
    ~CompactDockController() = default;

    CompactDockController(const CompactDockController&) = delete;
    CompactDockController& operator=(const CompactDockController&) = delete;

    void evaluate_and_apply(
        const CompactDockRootRequest& req,
        PropertyRollbackJournal& rollback,
        CompactDockEvalResult& outResult) noexcept;

    void notify_structural_change(uint64_t rootH) noexcept;
    void on_element_removed(uint64_t elementHandle) noexcept;
    void on_root_removed(uint64_t rootH, PropertyRollbackJournal& rollback) noexcept;
    void reset_root(uint64_t rootH, PropertyRollbackJournal& rollback) noexcept;
    void reset_all(PropertyRollbackJournal& rollback) noexcept;

    bool has_active_root(uint64_t rootH) const noexcept;

private:
    struct RootContext {
        uint64_t rootH = 0;
        HWND tbHwnd = nullptr;
        uint32_t monitorKey = 0;
        TaskbarEdge edge = TaskbarEdge::Bottom;
        uint32_t dpi = 96;
        uint64_t generation = 0;
        uint32_t lastConfigRev = 0;

        uint64_t repeaterHandle = 0;
        uint64_t trayTargetHandle = 0;
        uint64_t showDesktopHandle = 0;
        uint64_t clockHandle = 0;
        std::vector<uint64_t> startHandles;
        std::vector<uint64_t> appHandles;

        winrt::Windows::UI::Xaml::Media::TranslateTransform trayTx{ nullptr };
        winrt::Windows::UI::Xaml::Media::TranslateTransform showDesktopTx{ nullptr };
        winrt::Windows::UI::Xaml::Media::TranslateTransform clockTx{ nullptr };
        std::unordered_map<uint64_t, winrt::Windows::UI::Xaml::Media::TranslateTransform> startTxs;
        std::unordered_map<uint64_t, winrt::Windows::UI::Xaml::Media::TranslateTransform> appTxs;

        int32_t appliedAppsPx = 0;
        int32_t appliedTrayPx = 0;
        int32_t appliedStartRelPx = 0;
        int32_t appliedShowDesktopPx = 0;
        int32_t appliedClockRelPx = 0;

        uint64_t lastInputHash = 0;
        bool hasLastHash = false;
        CompactDockSolution lastSolution{};

        bool inFallback = false;
        uint32_t agreeingFrames = 0;
        bool hasFallbackCandidate = false;
        float candA0 = 0.0f;
        float candA1 = 0.0f;
        float candT0 = 0.0f;
        float candT1 = 0.0f;

        uint32_t stabilizationChecksRemaining = 2;
        bool isApplying = false;
        bool pointerDragActive = false;
        bool showDesktopCounterShifted = false;
        std::string diagNote;

        // Event wiring per root
        winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> watchedRepeater;
        winrt::event_token repeaterSizeToken{};
        winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> watchedTray;
        winrt::event_token traySizeToken{};
        winrt::weak_ref<winrt::Windows::UI::Xaml::FrameworkElement> watchedFrame;
        winrt::event_token oneShotLayoutToken{};
        bool layoutHookArmed = false;

        winrt::weak_ref<winrt::Windows::UI::Xaml::UIElement> pointerHost;
        winrt::Windows::Foundation::IInspectable pressedHandler{ nullptr };
        winrt::Windows::Foundation::IInspectable releasedHandler{ nullptr };
        winrt::Windows::Foundation::IInspectable captureLostHandler{ nullptr };
        bool pointerHooksArmed = false;

        void detach_events() noexcept;
        void clear_transforms() noexcept;
    };

    void ensure_root_events(RootContext& ctx, const CompactDockRootRequest& req) noexcept;
    void rollback_context_safely(
        RootContext& ctx,
        PropertyRollbackJournal& rollback,
        const std::unordered_set<uint64_t>& postApplyForeignHandles) noexcept;

    std::unordered_map<uint64_t, RootContext> m_contexts;
};

} // namespace roundly::tap
