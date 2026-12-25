#pragma once

#include "roundly_ipc.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
#include <unordered_set>
#include <vector>

// D3 v1.3 composition_tree regression cases.
// Included by tests/tap_tests/tap_tests.cpp inside its anonymous namespace where CHECK,
// roundly/tap using-declarations and WinRT headers are already active.
// Also compiled standalone by the isolated D3 harness with the same prelude.

namespace d3_cases {

namespace wuc = winrt::Windows::UI::Composition;
namespace wf = winrt::Windows::Foundation;
namespace wfn = winrt::Windows::Foundation::Numerics;
namespace wgx = winrt::Windows::Graphics::DirectX;

inline bool d3_near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

inline wuc::ICompositionSurface d3_make_dummy_surface(const wuc::Compositor& compositor) {
    wuc::ICompositionSurface result{ nullptr };
    auto compInterop = compositor.try_as<ABI::Windows::UI::Composition::ICompositorInterop>();
    if (!compInterop) return result;
    HMODULE hD3d = GetModuleHandleW(L"d3d11.dll");
    if (!hD3d) hD3d = LoadLibraryW(L"d3d11.dll");
    auto pCreateDev = hD3d
        ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(hD3d, "D3D11CreateDevice"))
        : nullptr;
    if (!pCreateDev) return result;
    winrt::com_ptr<ID3D11Device> d3dDev;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(pCreateDev(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, d3dDev.put(), &fl, nullptr))) {
        pCreateDev(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, d3dDev.put(), &fl, nullptr);
    }
    if (!d3dDev) return result;
    auto dxgi = d3dDev.try_as<IDXGIDevice>();
    winrt::com_ptr<ID2D1Device> d2dDev;
    if (!dxgi || FAILED(D2D1CreateDevice(dxgi.get(), nullptr, d2dDev.put()))) return result;
    winrt::com_ptr<ABI::Windows::UI::Composition::ICompositionGraphicsDevice> abiGfx;
    if (FAILED(compInterop->CreateGraphicsDevice(d2dDev.get(), abiGfx.put())) || !abiGfx) return result;
    auto gfx = abiGfx.as<wuc::CompositionGraphicsDevice>();
    auto surf = gfx.CreateDrawingSurface(wf::Size{ 64.0f, 16.0f },
        wgx::DirectXPixelFormat::B8G8R8A8UIntNormalized, wgx::DirectXAlphaMode::Premultiplied);
    return surf.try_as<wuc::ICompositionSurface>();
}

inline VisualUpdateParams d3_make_base_params() {
    VisualUpdateParams vp{};
    vp.widthDips = 1200.0f;
    vp.heightDips = 48.0f;
    vp.dpiScale = 1.0f;
    vp.materialKind = MaterialKind::LiquidGlassIos26;
    vp.tintColor = winrt::Windows::UI::Color{ 46, 229, 239, 247 };
    vp.tintOpacity = 0.18f;
    vp.luminosityOpacity = 0.25f;
    vp.noiseOpacity = 0.0f;
    vp.blurDips = 3.279f;
    vp.specularIntensity = 0.5f;
    vp.fresnel = 0.86f;
    vp.rimDarkening = 0.078f;
    vp.lightDirX = -0.52f;
    vp.lightDirY = -0.85f;
    vp.strokeColor = winrt::Windows::UI::Color{ 76, 82, 92, 108 };
    vp.strokeOpacity = 0.30f;
    vp.appearanceFlags = kAppearanceLight | kAppearanceAdaptive;
    vp.hasResolvedAppearance = true;
    vp.minBackgroundY = 0.238f;
    vp.maxBackgroundY = 1.0f;
    vp.clipEnabled = true;
    vp.clipRects = {
        { 10.0f, 5.0f, 38.0f, 38.0f, 19.0f, 2.0f },
        { 60.0f, 6.0f, 160.0f, 36.0f, 18.0f, 3.8f }
    };
    vp.animationsEnabled = true;
    vp.hoverEligible = true;
    return vp;
}

inline bool d3_brush_alpha(const wuc::CompositionBrush& brush, float& firstAlpha, float& lastAlpha) {
    if (auto lg = brush.try_as<wuc::CompositionLinearGradientBrush>()) {
        auto stops = lg.ColorStops();
        if (stops.Size() == 0) return false;
        firstAlpha = static_cast<float>(stops.GetAt(0).Color().A) / 255.0f;
        lastAlpha = static_cast<float>(stops.GetAt(stops.Size() - 1).Color().A) / 255.0f;
        return true;
    }
    if (auto rg = brush.try_as<wuc::CompositionRadialGradientBrush>()) {
        auto stops = rg.ColorStops();
        if (stops.Size() == 0) return false;
        firstAlpha = static_cast<float>(stops.GetAt(0).Color().A) / 255.0f;
        lastAlpha = static_cast<float>(stops.GetAt(stops.Size() - 1).Color().A) / 255.0f;
        return true;
    }
    return false;
}

inline bool d3_color_brush_byte(const wuc::CompositionBrush& brush, uint8_t& alphaByte) {
    if (auto color = brush.try_as<wuc::CompositionColorBrush>()) {
        alphaByte = color.Color().A;
        return true;
    }
    return false;
}

inline void run_composition_motion_cases() {
    std::printf("--- v1.3 D3 composition_tree (T1 layers, press/hover, source handoff, cancel) ---\n");

    // Protocol regression: T2 -> T1 -> T2 on the same layout must re-arm the
    // static plan, and Failed for active settled T2 must not remain Settled.
    {
        TapSourceSwitchState source;
        CHECK(source.begin_external(1001u, 7u, 3u, 100u, 1000u, 11u));
        CHECK(source.target == T1SourceKind::External && source.bindingSerial == 11u);
        CHECK(source.blocks_static_plan());
        CHECK(source_switch_on_ready(source.source, 7u, 3u, 100u, true, 1010u, 1000u));
        CHECK(source_switch_sample(source.source, 1160u, 1000u).progress == 1.0f);
        CHECK(source.source.phase == SourceSwitchPhase::Settled);
        source.target = T1SourceKind::InProcess;
        CHECK(!source.blocks_static_plan());
        source.target = T1SourceKind::External;
        CHECK(source.blocks_static_plan());

        source.depart_to_t1();
        CHECK(source.source.phase == SourceSwitchPhase::Idle);
        CHECK(source.target == T1SourceKind::InProcess && source.bindingSerial == 0u);
        CHECK(!source.blocks_static_plan());
        CHECK(source.begin_external(1001u, 7u, 3u, 101u, 1200u, 11u));
        CHECK(source.blocks_static_plan());

        source.source.phase = SourceSwitchPhase::Settled;
        CHECK(source.fail(101u));
        CHECK(source.source.phase == SourceSwitchPhase::Failed);
        CHECK(!source.blocks_static_plan());
        CHECK(source.begin_external(1001u, 7u, 3u, 102u, 1400u, 11u));
        CHECK(source.source.phase == SourceSwitchPhase::Preparing);

        CHECK(tap_external_ready_sync_action(false, T1SourceKind::InProcess, 0u, 102u,
            SourceSwitchPhase::Idle) == TapExternalReadySyncAction::BeginExternal);
        CHECK(tap_external_ready_sync_action(true, T1SourceKind::External, 102u, 102u,
            SourceSwitchPhase::Preparing) == TapExternalReadySyncAction::NotifyReady);
        CHECK(tap_external_ready_sync_action(true, T1SourceKind::External, 102u, 102u,
            SourceSwitchPhase::Blending) == TapExternalReadySyncAction::None);
        CHECK(tap_external_ready_sync_action(true, T1SourceKind::InProcess, 102u, 102u,
            SourceSwitchPhase::Blending) == TapExternalReadySyncAction::BeginExternal);
        CHECK(tap_external_ready_sync_action(true, T1SourceKind::External, 101u, 102u,
            SourceSwitchPhase::Blending) == TapExternalReadySyncAction::BeginExternal);
    }

    // Two Released records for one monitor survive pending and retry promotion.
    {
        TapSurfaceStateQueue queue;
        RoundlySurfaceStatePayload releasedA{};
        releasedA.monitorKey = 1001u;
        releasedA.epoch = 7u;
        releasedA.generation = 3u;
        releasedA.transitionId = 201u;
        releasedA.state = static_cast<uint32_t>(SurfaceStateKind::Released);
        RoundlySurfaceStatePayload releasedB = releasedA;
        releasedB.transitionId = 202u;
        queue.queue(releasedA);
        queue.queue(releasedB);
        auto pending = queue.drain_pending();
        CHECK(pending.size() == 2u);
        CHECK((pending[0].payload.transitionId == 201u && pending[1].payload.transitionId == 202u) ||
              (pending[0].payload.transitionId == 202u && pending[1].payload.transitionId == 201u));

        queue.retry(TapSurfaceStateQueue::PendingState{ releasedA, 1u }, 2u);
        queue.retry(TapSurfaceStateQueue::PendingState{ releasedB, 1u }, 2u);
        CHECK(!queue.retry_empty());
        queue.promote_retries();
        pending = queue.drain_pending();
        CHECK(pending.size() == 2u);
        CHECK(pending[0].rejectAttempts == 2u && pending[1].rejectAttempts == 2u);

        // R13-07C: if another motion message fails after the sender extracted a
        // local packet, every not-yet-attempted Released record is restored.
        TapSurfaceStateQueue restored;
        restored.queue(releasedA);
        restored.queue(releasedB);
        auto local = restored.drain_pending();
        CHECK(local.size() == 2u);
        restored.restore_released(local, 1u);
        CHECK(restored.pending_size() == 1u && restored.retry_empty());
        auto remaining = restored.drain_pending();
        CHECK(remaining.size() == 1u &&
            remaining[0].payload.transitionId == local[1].payload.transitionId);
    }

    // A new plan only supersedes Prepare records from its own monitor. Pending and
    // retry Prepare on another monitor, plus every Released, must survive.
    {
        TapSurfaceStateQueue queue;
        const auto makeState = [](uint32_t monitorKey, uint64_t transitionId, SurfaceStateKind kind) {
            RoundlySurfaceStatePayload state{};
            state.monitorKey = monitorKey;
            state.epoch = 7u;
            state.generation = 3u;
            state.transitionId = transitionId;
            state.state = static_cast<uint32_t>(kind);
            return state;
        };
        const auto prepareA = makeState(1001u, 10u, SurfaceStateKind::Prepare);
        const auto releasedA = makeState(1001u, 9u, SurfaceStateKind::Released);
        const auto prepareB = makeState(2002u, 20u, SurfaceStateKind::Prepare);
        const auto stalePrepareB = makeState(2002u, 21u, SurfaceStateKind::Prepare);
        queue.queue(prepareA);
        queue.queue(releasedA);
        queue.queue(prepareB);
        queue.queue(stalePrepareB);

        const auto retryPrepareA = makeState(1001u, 11u, SurfaceStateKind::Prepare);
        const auto retryReleasedA = makeState(1001u, 12u, SurfaceStateKind::Released);
        const auto staleRetryPrepareB = makeState(2002u, 22u, SurfaceStateKind::Prepare);
        queue.retry(TapSurfaceStateQueue::PendingState{ retryPrepareA, 1u }, 2u);
        queue.retry(TapSurfaceStateQueue::PendingState{ retryReleasedA, 1u }, 2u);
        queue.retry(TapSurfaceStateQueue::PendingState{ staleRetryPrepareB, 1u }, 2u);

        queue.erase_prepare_except(2002u, 20u);
        CHECK(queue.pending_size() == 3u);
        CHECK(queue.retry_size() == 2u);
        queue.promote_retries();
        auto pending = queue.drain_pending();
        CHECK(pending.size() == 5u);
        std::unordered_set<uint64_t> ids;
        size_t releasedCount = 0u;
        for (const auto& entry : pending) {
            ids.insert(entry.payload.transitionId);
            if (entry.payload.state == static_cast<uint32_t>(SurfaceStateKind::Released)) {
                ++releasedCount;
            }
        }
        CHECK(ids.contains(9u) && ids.contains(10u) && ids.contains(11u));
        CHECK(ids.contains(12u) && ids.contains(20u));
        CHECK(!ids.contains(21u) && !ids.contains(22u));
        CHECK(releasedCount == 2u);
        CHECK(queue.pending_empty() && queue.retry_empty());
    }

    // Detach drain is bounded and skipped entirely when the daemon is unavailable.
    {
        CHECK(tap_surface_drain_wait_ms(true, true) == 750u);
        CHECK(tap_surface_drain_wait_ms(true, false) == 0u);
        CHECK(tap_surface_drain_wait_ms(false, true) == 0u);
        CHECK(kTapSurfaceDrainTimeoutMs >= 500u && kTapSurfaceDrainTimeoutMs <= 1000u);
    }

    // A delayed sender still drains both Released records before the bounded wait
    // returns. Prepare is removed from the drain without taking Released with it.
    {
        TapSurfaceStateQueue queue;
        RoundlySurfaceStatePayload releasedA{};
        releasedA.monitorKey = 1001u;
        releasedA.epoch = 7u;
        releasedA.generation = 3u;
        releasedA.transitionId = 301u;
        releasedA.state = static_cast<uint32_t>(SurfaceStateKind::Released);
        RoundlySurfaceStatePayload releasedB = releasedA;
        releasedB.transitionId = 302u;
        RoundlySurfaceStatePayload prepare{};
        prepare.monitorKey = 1001u;
        prepare.epoch = 7u;
        prepare.generation = 4u;
        prepare.transitionId = 303u;
        prepare.state = static_cast<uint32_t>(SurfaceStateKind::Prepare);
        queue.queue(releasedA);
        queue.queue(releasedB);
        queue.queue(prepare);
        queue.erase_all_prepares();
        CHECK(queue.pending_size() == 2u);

        HANDLE senderStart = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE senderDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(senderStart != nullptr && senderDone != nullptr);
        std::atomic<uint32_t> sentMask{ 0u };
        std::thread sender([&]() {
            if (senderStart) WaitForSingleObject(senderStart, 1000u);
            Sleep(120u);
            auto pending = queue.drain_pending();
            for (const auto& entry : pending) {
                if (entry.payload.transitionId == 301u) sentMask.fetch_or(1u, std::memory_order_relaxed);
                if (entry.payload.transitionId == 302u) sentMask.fetch_or(2u, std::memory_order_relaxed);
            }
            if (senderDone) SetEvent(senderDone);
        });
        if (senderStart) SetEvent(senderStart);
        const ULONGLONG started = GetTickCount64();
        const DWORD waitResult = senderDone ? WaitForSingleObject(senderDone, 1000u) : WAIT_FAILED;
        const ULONGLONG elapsed = GetTickCount64() - started;
        CHECK(waitResult == WAIT_OBJECT_0);
        CHECK(elapsed >= 80u && elapsed < 1000u);
        CHECK(sentMask.load(std::memory_order_relaxed) == 3u);
        sender.join();
        CHECK(queue.pending_empty() && queue.retry_empty());
        if (senderStart) CloseHandle(senderStart);
        if (senderDone) CloseHandle(senderDone);
    }

    // 1. Pure helpers: linear premultiplied blend vs forbidden independent source-over dip.
    {
        for (float t : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }) {
            const T1PremultipliedBlendSample b = t1_blend_premultiplied(1.0f, 1.0f, t);
            CHECK(d3_near(b.oldWeight + b.newWeight, 1.0f, 1e-5f));
            CHECK(d3_near(b.totalAlpha, 1.0f, 1e-5f));
            CHECK(d3_near(b.oldWeight, 1.0f - t, 1e-5f));
            CHECK(d3_near(b.newWeight, t, 1e-5f));
        }
        CHECK(d3_near(t1_source_over_independent_alpha(1.0f, 1.0f, 0.5f), 0.75f, 1e-5f));
        CHECK(d3_near(t1_source_over_independent_alpha(1.0f, 1.0f, 0.25f), 0.8125f, 1e-5f));
        CHECK(t1_source_over_independent_alpha(1.0f, 1.0f, 0.5f) < 1.0f);

        const T1PremultipliedColor oldC{ 0.8f, 0.2f, 0.1f, 1.0f };
        const T1PremultipliedColor newC{ 0.1f, 0.7f, 0.9f, 1.0f };
        const T1PremultipliedColor lin = t1_blend_premultiplied_rgba(oldC, newC, 0.5f);
        CHECK(d3_near(lin.r, 0.45f, 1e-5f) && d3_near(lin.g, 0.45f, 1e-5f) && d3_near(lin.b, 0.5f, 1e-5f));
        CHECK(d3_near(lin.a, 1.0f, 1e-5f));
        const T1PremultipliedColor so = t1_source_over_independent_rgba(oldC, newC, 0.5f);
        CHECK(d3_near(so.a, 0.75f, 1e-5f));
        CHECK(so.a < lin.a - 0.2f);

        // Hover/press targets: amplitude +20% hover, brightness x0.8 press, glow up to 0.06, cap 0.08.
        const float base = t1_interaction_highlight_opacity(0.5f, 0.0f, 0.0f);
        const float hover = t1_interaction_highlight_opacity(0.5f, 1.0f, 0.0f);
        const float press = t1_interaction_highlight_opacity(0.5f, 1.0f, 1.0f);
        CHECK(d3_near(base, 0.06f, 1e-4f));
        CHECK(d3_near(hover, 0.072f, 1e-4f));
        CHECK(press <= kT1HoverMaxOpacity + 1e-5f);
        CHECK(press >= hover);
        CHECK(d3_near(t1_hover_body_gain(0.0f, 0.0f), 1.0f, 1e-5f));
        CHECK(d3_near(t1_hover_body_gain(1.0f, 0.0f), 1.05f, 1e-5f));
        CHECK(d3_near(t1_hover_body_gain(1.0f, 1.0f), 1.04f, 1e-5f));

        // Presence coverage and Remove -> Appear reversal never re-applies 0.94 twice.
        CHECK(d3_near(t1_presence_coverage(0.0f, false), 0.0f, 1e-5f));
        CHECK(d3_near(t1_presence_coverage(0.075f, false), 0.5f, 1e-4f));
        CHECK(d3_near(t1_presence_coverage(0.15f, false), 1.0f, 1e-5f));
        CHECK(d3_near(t1_presence_coverage(0.01f, true), 1.0f, 1e-5f));
        CHECK(d3_near(t1_presence_scale(true, 0.0f, kT1PresenceScaleFrom), kT1PresenceScaleFrom, 1e-5f));
        CHECK(d3_near(t1_presence_scale(true, 1.0f, kT1PresenceScaleFrom), 1.0f, 1e-5f));
        const float removingMid = t1_presence_scale(false, 0.5f, 1.0f);
        CHECK(d3_near(removingMid, 0.97f, 1e-4f));
        const float relaunchAtMid = t1_presence_scale(true, 0.0f, removingMid);
        CHECK(d3_near(relaunchAtMid, removingMid, 1e-5f)); // no jump back to 0.94
        CHECK(relaunchAtMid > kT1PresenceScaleFrom);
        CHECK(d3_near(t1_presence_scale(true, 1.0f, removingMid), 1.0f, 1e-5f));
        CHECK(d3_near(t1_presence_scale(false, 1.0f, 1.0f), kT1RemoveScaleTo, 1e-5f));
        CHECK(d3_near(t1_local_scale_from_presence(0.0f), kT1RemoveScaleTo, 1e-5f));
        CHECK(d3_near(t1_local_scale_from_presence(0.5f), 0.97f, 1e-4f));

        const SquircleRect baseRect{ 10.0f, 5.0f, 38.0f, 38.0f, 19.0f, 2.0f };
        const SquircleRect scaled = t1_local_shape_rect(baseRect, 0.94f);
        CHECK(d3_near(scaled.x + scaled.w * 0.5f, 29.0f, 1e-3f));
        CHECK(d3_near(scaled.y + scaled.h * 0.5f, 24.0f, 1e-3f));
        CHECK(d3_near(scaled.w, 38.0f * 0.94f, 1e-3f));
        CHECK(d3_near(scaled.cornerRadius, 19.0f * 0.94f, 1e-3f));
        CHECK(d3_near(t1_local_shape_rect(baseRect, 0.1f).w, 19.0f, 1e-3f));
        CHECK(d3_near(t1_local_shape_rect(baseRect, 9.0f).w, 57.0f, 1e-3f));
        std::vector<T1LocalShapeState> lsA(2), lsB(2);
        lsA[0].presence = 0.5f; lsB[0].presence = 0.501f;
        CHECK(t1_local_shape_states_approx_equal(lsA, lsB));
        lsB[1].hasGlyph = true;
        CHECK(!t1_local_shape_states_approx_equal(lsA, lsB));
    }

    winrt::Windows::System::DispatcherQueueController dqc{ nullptr };
    if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
        DispatcherQueueOptions dqOpt{ sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
        HRESULT hrDqc = CreateDispatcherQueueController(
            dqOpt, reinterpret_cast<PDISPATCHERQUEUECONTROLLER*>(winrt::put_abi(dqc)));
        CHECK(SUCCEEDED(hrDqc) && dqc != nullptr);
    }

    wuc::Compositor compositor;
    const wuc::ICompositionSurface surfA = d3_make_dummy_surface(compositor);
    const wuc::ICompositionSurface surfB = d3_make_dummy_surface(compositor);
    CHECK(surfA != nullptr && surfB != nullptr);

    PersistentGlassVisualTree tree;
    CHECK(tree.ensure_initialized(compositor));
    CHECK(tree.creation_count() == 1);
    CHECK((tree.capabilities_mask() & kT1CapInnerShadow) != 0u);
    CHECK((tree.capabilities_mask() & kT1CapArithmeticBlend) != 0u);
    CHECK((tree.capabilities_mask() & kT1CapLocalShapeStates) != 0u);
    CHECK(tree.arithmetic_blend_available());

    void* const rootAbi = winrt::get_abi(tree.root_visual());
    void* const glassAbi = winrt::get_abi(tree.glass_visual());
    void* const contentAbi = winrt::get_abi(tree.content_visual());
    void* const externalAbi = winrt::get_abi(tree.external_visual());
    void* const backdropAbi = winrt::get_abi(tree.backdrop_visual());
    void* const tintAbi = winrt::get_abi(tree.tint_visual());
    void* const highlightAbi = winrt::get_abi(tree.highlight_visual());
    void* const bodyAbi = winrt::get_abi(tree.body_visual());
    void* const innerAbi = winrt::get_abi(tree.inner_shadow_visual());
    void* const rimAbi = winrt::get_abi(tree.rim_visual());
    CHECK(rootAbi && glassAbi && contentAbi && externalAbi && backdropAbi && tintAbi &&
          highlightAbi && bodyAbi && innerAbi && rimAbi);

    VisualUpdateParams base = d3_make_base_params();

    // 2. T1 clip + local gradients + inner shadow + single shared backdrop + no seams + DPI.
    {
        tree.update(base);
        CHECK(tree.content_child_count() == 7u);
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.body_visual().IsVisible());
        CHECK(tree.inner_shadow_visual().IsVisible());
        CHECK(tree.rim_visual().IsVisible());
        CHECK(tree.inner_shadow_shape_count() == 2u);
        CHECK(tree.body_shape_count() == 5u);
        CHECK(tree.rim_shape_count() == 8u);
        CHECK(tree.last_clip_rect_count() == 2u);
        CHECK(tree.last_clip_rects()[0].w == 38.0f && tree.last_clip_rects()[1].x == 60.0f);
        CHECK(tree.glass_visual().Clip() != nullptr);
        CHECK(tree.glass_visual().Clip().try_as<wuc::CompositionGeometricClip>() != nullptr);
        CHECK(tree.shadow_visual().Shadow() != nullptr);
        auto dropShadow = tree.shadow_visual().Shadow().try_as<wuc::DropShadow>();
        CHECK(dropShadow != nullptr);
        if (dropShadow) {
            auto mask = dropShadow.Mask();
            CHECK(mask != nullptr);
            CHECK(mask.try_as<wuc::CompositionBackdropBrush>() == nullptr);
        }
        CHECK(d3_near(tree.last_resolved_light_x(), 0.52f / std::hypot(0.52f, 0.85f), 1e-3f));
        CHECK(d3_near(tree.last_resolved_light_y(), 0.85f / std::hypot(0.52f, 0.85f), 1e-3f));
        CHECK(d3_near(tree.last_rim_stroke_dips(), 1.0f, 1e-4f));
        CHECK(tree.glint_owner() == T1GlintOwner::Wuc);

        // Single shared backdrop effect sprite inside the one clipped glass container (no seams/tiles).
        CHECK(tree.backdrop_visual().Brush() != nullptr);
        CHECK(tree.backdrop_visual().Brush().try_as<wuc::CompositionEffectBrush>() != nullptr);
        CHECK(tree.content_child_count() == 7u);

        // Inner shadow gradient starts transparent on the lit side and darkens on the shadow side.
        auto innerShapes = tree.inner_shadow_visual().Shapes();
        CHECK(innerShapes.Size() == 2u);
        auto innerShape = innerShapes.GetAt(0).try_as<wuc::CompositionSpriteShape>();
        CHECK(innerShape != nullptr);
        auto innerGrad = innerShape.StrokeBrush().try_as<wuc::CompositionLinearGradientBrush>();
        CHECK(innerGrad != nullptr);
        CHECK(innerGrad.StartPoint().x < innerGrad.EndPoint().x);
        CHECK(innerGrad.StartPoint().y < innerGrad.EndPoint().y);
        float innerFirst = 0.0f, innerLast = 0.0f;
        CHECK(d3_brush_alpha(innerShape.StrokeBrush(), innerFirst, innerLast));
        CHECK(d3_near(innerFirst, 0.0f, 1e-4f));
        CHECK(innerLast > 0.01f && innerLast <= 0.10f);

        // Flip light direction: arc/shadow gradients flip with the same L.
        VisualUpdateParams flipped = base;
        flipped.lightDirX = 0.52f;
        flipped.lightDirY = 0.85f;
        tree.update(flipped);
        CHECK(tree.last_resolved_light_x() < 0.0f && tree.last_resolved_light_y() < 0.0f);
        auto innerShapesFlip = tree.inner_shadow_visual().Shapes();
        auto innerFlip = innerShapesFlip.GetAt(0).try_as<wuc::CompositionSpriteShape>();
        CHECK(innerFlip != nullptr);
        auto innerGradFlip = innerFlip.StrokeBrush().try_as<wuc::CompositionLinearGradientBrush>();
        CHECK(innerGradFlip != nullptr);
        CHECK(innerGradFlip.StartPoint().x > innerGradFlip.EndPoint().x);
        CHECK(innerGradFlip.StartPoint().y > innerGradFlip.EndPoint().y);

        // Frost dependency: stronger frost increases inner shadow darkness (0.04 -> 0.08).
        VisualUpdateParams lowFrost = base;
        lowFrost.blurDips = 1.2f;
        tree.update(lowFrost);
        float lowFirst = 0.0f, lowLast = 0.0f;
        CHECK(d3_brush_alpha(tree.inner_shadow_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>().StrokeBrush(), lowFirst, lowLast));
        VisualUpdateParams highFrost = base;
        highFrost.blurDips = 10.0f;
        tree.update(highFrost);
        float highFirst = 0.0f, highLast = 0.0f;
        CHECK(d3_brush_alpha(tree.inner_shadow_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>().StrokeBrush(), highFirst, highLast));
        CHECK(highLast > lowLast + 0.01f);

        // Another DPI (150%): 1 physical px hairline = 1/dpi DIP, DIP clip/gradient geometry unchanged.
        VisualUpdateParams at150 = base;
        at150.dpiScale = 1.5f;
        tree.update(at150);
        CHECK(d3_near(tree.last_rim_stroke_dips(), 1.0f / 1.5f, 1e-4f));
        CHECK(d3_near(tree.last_clip_rects()[0].x, 10.0f, 1e-4f));
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f, 1e-4f));
        auto inner150 = tree.inner_shadow_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>();
        auto innerGrad150 = inner150.StrokeBrush().try_as<wuc::CompositionLinearGradientBrush>();
        CHECK(innerGrad150 != nullptr);
        CHECK(d3_near(innerGrad150.StartPoint().x, 10.0f, 1e-3f));
        CHECK(d3_near(innerGrad150.StartPoint().y, 5.0f, 1e-3f));
        CHECK(d3_near(innerGrad150.EndPoint().x, 48.0f, 1e-3f));
        CHECK(d3_near(innerGrad150.EndPoint().y, 43.0f, 1e-3f));

        // Local per-shape states: scale/clip local, global dominant motion ignored, no clip fade conflict.
        VisualUpdateParams local = base;
        local.useLocalShapeStates = true;
        local.localShapeStates.resize(2);
        local.localShapeStates[0].presence = 0.5f;
        local.localShapeStates[0].scale = 0.98f; // mid Remove -> repeated launch keeps visible geometry
        local.localShapeStates[0].hover = 1.0f;
        local.localShapeStates[0].press = 1.0f;
        local.localShapeStates[1] = T1LocalShapeState{};
        local.motionOffsetX = 40.0f;
        local.motionOffsetY = 12.0f;
        local.motionScale = 0.8f;
        local.motionOpacity = 0.5f;
        local.motionClipTransition = true;
        const uint32_t clipTransitionsBefore = tree.clip_transition_count();
        tree.update(local);
        CHECK(tree.clip_transition_count() == clipTransitionsBefore);
        CHECK(d3_near(tree.content_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.glass_visual().Offset().x, 0.0f, 1e-4f));
        CHECK(d3_near(tree.glass_visual().Offset().y, 0.0f, 1e-4f));
        CHECK(d3_near(tree.glass_visual().Scale().x, 1.0f, 1e-4f));
        CHECK(d3_near(tree.glass_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f * 0.98f, 1e-3f));
        CHECK(d3_near(tree.last_clip_rects()[0].x + tree.last_clip_rects()[0].w * 0.5f, 29.0f, 1e-3f));
        float localInnerFirst = 0.0f, localInnerLast = 0.0f;
        CHECK(d3_brush_alpha(tree.inner_shadow_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>().StrokeBrush(),
            localInnerFirst, localInnerLast));
        CHECK(localInnerLast < innerLast); // presence 0.5 coverage + press brightness modulation

        // Repeated launch during Remove: scale continues from 0.98 -> 0.99, never jumps to 0.94.
        local.localShapeStates[0].scale = 0.99f;
        local.localShapeStates[0].presence = 1.0f;
        local.localShapeStates[0].hasGlyph = true;
        tree.update(local);
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f * 0.99f, 1e-3f));
        CHECK(tree.last_clip_rects()[0].w > 38.0f * 0.94f + 0.5f);
    }

    // 2b. R13-05: local presence/interaction changes only the addressed shape.
    {
        tree.update(base);
        auto baseBody = tree.body_visual().Shapes();
        float baseFirst = 0.0f;
        float baseLast = 0.0f;
        CHECK(d3_brush_alpha(baseBody.GetAt(0).try_as<wuc::CompositionSpriteShape>().FillBrush(),
            baseFirst, baseLast));
        float baseNeighborFirst = 0.0f;
        float baseNeighborLast = 0.0f;
        CHECK(d3_brush_alpha(baseBody.GetAt(2).try_as<wuc::CompositionSpriteShape>().FillBrush(),
            baseNeighborFirst, baseNeighborLast));

        VisualUpdateParams local = base;
        local.useLocalShapeStates = true;
        local.localShapeStates.resize(2u);
        local.localShapeStates[0].presence = 0.0f;
        local.localShapeStates[0].scale = kT1PresenceScaleFrom;
        local.localShapeStates[1] = T1LocalShapeState{};
        tree.update(local);
        CHECK(tree.local_shape_states_active());
        CHECK(tree.last_local_shape_states().size() == 2u);
        CHECK(d3_near(tree.last_local_shape_states()[0].presence, 0.0f, 1e-5f));
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f * kT1PresenceScaleFrom, 1e-3f));
        CHECK(d3_near(tree.last_clip_rects()[1].x, 60.0f, 1e-4f));
        CHECK(d3_near(tree.last_clip_rects()[1].w, 160.0f, 1e-4f));
        CHECK(d3_near(tree.body_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.rim_visual().Opacity(), 1.0f, 1e-4f));
        auto hiddenBody = tree.body_visual().Shapes();
        float hiddenFirst = 0.0f;
        float hiddenLast = 0.0f;
        CHECK(d3_brush_alpha(hiddenBody.GetAt(0).try_as<wuc::CompositionSpriteShape>().FillBrush(),
            hiddenFirst, hiddenLast));
        CHECK(hiddenFirst == 0.0f);
        float hiddenNeighborFirst = 0.0f;
        float hiddenNeighborLast = 0.0f;
        CHECK(d3_brush_alpha(hiddenBody.GetAt(2).try_as<wuc::CompositionSpriteShape>().FillBrush(),
            hiddenNeighborFirst, hiddenNeighborLast));
        CHECK(d3_near(hiddenNeighborFirst, baseNeighborFirst, 1e-4f));
        CHECK(tree.inner_shadow_shape_count() == 1u);

        // 50% presence has full coverage after the 0.15 edge; hover is local, press lowers it.
        local.localShapeStates[0].presence = 0.5f;
        local.localShapeStates[0].scale = 0.98f;
        local.localShapeStates[0].hover = 1.0f;
        tree.update(local);
        auto hoverBody = tree.body_visual().Shapes();
        float hoverFirst = 0.0f;
        float hoverLast = 0.0f;
        CHECK(d3_brush_alpha(hoverBody.GetAt(0).try_as<wuc::CompositionSpriteShape>().FillBrush(),
            hoverFirst, hoverLast));
        CHECK(hoverFirst > baseFirst);
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f * 0.98f, 1e-3f));
        CHECK(d3_near(tree.last_clip_rects()[1].w, 160.0f, 1e-4f));
        local.localShapeStates[0].press = 1.0f;
        tree.update(local);
        auto pressBody = tree.body_visual().Shapes();
        float pressFirst = 0.0f;
        float pressLast = 0.0f;
        CHECK(d3_brush_alpha(pressBody.GetAt(0).try_as<wuc::CompositionSpriteShape>().FillBrush(),
            pressFirst, pressLast));
        CHECK(pressFirst < hoverFirst);
        float pressNeighborFirst = 0.0f;
        float pressNeighborLast = 0.0f;
        CHECK(d3_brush_alpha(pressBody.GetAt(2).try_as<wuc::CompositionSpriteShape>().FillBrush(),
            pressNeighborFirst, pressNeighborLast));
        CHECK(d3_near(pressNeighborFirst, baseNeighborFirst, 1e-4f));

        // The radial highlight may use global interaction state, but it must not apply
        // a second hover/press gain to the whole body or rim when local states own them.
        auto ptrProps = compositor.CreatePropertySet();
        ptrProps.InsertVector3(L"Position", wfn::float3{ 29.0f, 24.0f, 0.0f });
        tree.set_hover_active(true, ptrProps, 0.5f, true);
        tree.set_press_active(true, true);
        CHECK(d3_near(tree.body_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.rim_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.body_slope_gain(), 1.0f, 1e-4f));
        tree.reset_interaction(false);

        // Remove -> Appear continues 0.98 -> 0.99 without moving the neighbor.
        local.localShapeStates[0].presence = 1.0f;
        local.localShapeStates[0].scale = 0.99f;
        local.localShapeStates[0].hasGlyph = true;
        tree.update(local);
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f * 0.99f, 1e-3f));
        CHECK(d3_near(tree.last_clip_rects()[1].x, 60.0f, 1e-4f));
        CHECK(d3_near(tree.last_clip_rects()[1].w, 160.0f, 1e-4f));

        // Reduced Motion commits the static endpoint and clears local interaction.
        VisualUpdateParams localRm = local;
        localRm.animationsEnabled = false;
        localRm.localShapeStates[0].presence = 0.0f;
        localRm.localShapeStates[0].scale = 0.5f;
        localRm.localShapeStates[0].hover = 1.0f;
        localRm.localShapeStates[0].press = 1.0f;
        tree.update(localRm);
        CHECK(tree.local_shape_states_active());
        CHECK(tree.last_local_shape_states().size() == 2u);
        CHECK(d3_near(tree.last_local_shape_states()[0].presence, 1.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].scale, 1.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].hover, 0.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].press, 0.0f, 1e-5f));
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f, 1e-3f));

        VisualUpdateParams localHc = local;
        localHc.appearanceFlags = kAppearanceHighContrast;
        tree.update(localHc);
        CHECK(!tree.body_visual().IsVisible());
        CHECK(tree.last_local_shape_states().size() == 2u);
        CHECK(d3_near(tree.last_local_shape_states()[0].scale, 1.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].hover, 0.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].press, 0.0f, 1e-5f));

        VisualUpdateParams localSaver = local;
        localSaver.appearanceFlags = kAppearanceSaver | kAppearanceLight;
        tree.update(localSaver);
        CHECK(!tree.body_visual().IsVisible() && !tree.inner_shadow_visual().IsVisible());
        CHECK(tree.last_local_shape_states().size() == 2u);
        CHECK(d3_near(tree.last_local_shape_states()[0].presence, 1.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].scale, 1.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].hover, 0.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].press, 0.0f, 1e-5f));

        tree.update(base);
        CHECK(!tree.local_shape_states_active());
        CHECK(tree.last_local_shape_states().empty());
    }

    // 2b-2. R13-07A: an active Remove contour is a real T1 visual entry, then
    // disappears from clip, body, rim, inner shadow and local state at 90 ms.
    {
        tree.update(base);
        CHECK(tree.last_clip_rect_count() == 2u);
        CHECK(tree.body_shape_count() == 5u);
        CHECK(tree.rim_shape_count() == 8u);
        CHECK(tree.inner_shadow_shape_count() == 2u);

        VisualUpdateParams removing = base;
        removing.useLocalShapeStates = true;
        removing.localShapeStates.resize(2u);
        removing.localShapeStates[0] = T1LocalShapeState{};
        removing.localShapeStates[1].presence = 0.5f;
        removing.localShapeStates[1].scale = 0.98f;
        tree.update(removing, 2045u);
        CHECK(tree.local_shape_states_active());
        CHECK(tree.last_clip_rect_count() == 2u);
        CHECK(tree.last_local_shape_states().size() == 2u);
        CHECK(d3_near(tree.last_local_shape_states()[0].presence, 1.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[0].scale, 1.0f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[1].presence, 0.5f, 1e-5f));
        CHECK(d3_near(tree.last_local_shape_states()[1].scale, 0.98f, 1e-4f));
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f, 1e-3f));
        CHECK(d3_near(tree.last_clip_rects()[1].w, 160.0f * 0.98f, 1e-3f));

        VisualUpdateParams cleared = base;
        cleared.clipRects = { base.clipRects[0] };
        cleared.useLocalShapeStates = true;
        cleared.localShapeStates.resize(1u);
        cleared.localShapeStates[0] = T1LocalShapeState{};
        tree.update(cleared, 2090u);
        CHECK(tree.last_clip_rect_count() == 1u);
        CHECK(tree.last_local_shape_states().size() == 1u);
        CHECK(tree.body_shape_count() == 2u);
        CHECK(tree.rim_shape_count() == 3u);
        CHECK(tree.inner_shadow_shape_count() == 1u);
        CHECK(d3_near(tree.last_clip_rects()[0].w, 38.0f, 1e-3f));
    }

    // 2c. R13-05B: the TAP phase driver must not sample between Down and Up.
    // A click completed before the next frame keeps its press impulse; a real
    // observed hold still releases without the fast-click impulse.
    {
        tree.update(base);
        VisualUpdateParams fast = base;
        fast.clipRects = { base.clipRects[0] };
        fast.useLocalShapeStates = true;
        fast.localShapeStates.resize(1u);

        std::vector<TapLayoutShape> fastShapes(1u);
        fastShapes[0].token = 101u;
        fastShapes[0].role = static_cast<uint32_t>(MotionRole::StartButton);
        fastShapes[0].shape = RoundlyShapeRect{
            10.0f, 5.0f, 38.0f, 38.0f, 19.0f, 2.0f, 1u, kShapeFlagElement
        };
        MotionLocalTarget target{};
        target.token = fastShapes[0].token;
        target.role = fastShapes[0].role;
        target.groupId = fastShapes[0].shape.groupId;
        target.action = static_cast<uint32_t>(MotionAction::Move);
        target.ready = true;
        target.visible = true;
        target.presence = 1.0f;
        target.rect = fastShapes[0].shape;

        MotionLocalPointerState pointer;
        CHECK(tap_update_local_pointer_phase(
            pointer, true, true, MotionPointerPhase::Down, 29.0f, 24.0f,
            1000u, 1000u, &target, 1u));
        CHECK(tap_update_local_pointer_phase(
            pointer, true, true, MotionPointerPhase::Up, 29.0f, 24.0f,
            1001u, 1000u, &target, 1u));

        // This is the frame update: the first sample after Up observes no hold.
        MotionLocalSample impulse = pointer.sample(1002u, &target, 1u);
        CHECK(impulse.impulse);
        CHECK(impulse.pressToken == 101u);
        CHECK(impulse.press > 0.03f);
        const MotionSample noMotion{};
        fast.localShapeStates = motion_sample_to_t1_local_states(
            noMotion, fastShapes, fast.clipRects, {}, impulse);
        tree.update(fast, 1002u);
        CHECK(tree.last_local_shape_states().size() == 1u);
        CHECK(tree.last_local_shape_states()[0].press > 0.03f);

        // Leave still produces the normal hover-exit segment after the click.
        CHECK(tap_update_local_pointer_phase(
            pointer, true, true, MotionPointerPhase::Leave, 0.0f, 0.0f,
            1003u, 1000u, &target, 1u));
        MotionLocalSample leaving = pointer.sample(1004u, &target, 1u);
        CHECK(leaving.hoverLeavingToken == 101u);
        CHECK(leaving.hoverLeaving > 0.0f);
        fast.localShapeStates = motion_sample_to_t1_local_states(
            noMotion, fastShapes, fast.clipRects, {}, leaving);
        tree.update(fast, 1004u);
        CHECK(tree.last_local_shape_states()[0].hover > 0.0f);
        MotionLocalSample settled = pointer.sample(1200u, &target, 1u);
        CHECK(settled.hoverLeavingToken == 0u);
        CHECK(settled.pressToken == 0u);

        pointer.reset();
        CHECK(tap_update_local_pointer_phase(
            pointer, true, true, MotionPointerPhase::Down, 29.0f, 24.0f,
            2000u, 1000u, &target, 1u));
        MotionLocalSample held = pointer.sample(2070u, &target, 1u);
        CHECK(held.pressToken == 101u && held.press > 0.99f);
        CHECK(tap_update_local_pointer_phase(
            pointer, true, true, MotionPointerPhase::Up, 29.0f, 24.0f,
            2080u, 1000u, &target, 1u));
        MotionLocalSample released = pointer.sample(2081u, &target, 1u);
        CHECK(!released.impulse);
        CHECK(released.pressToken == 101u && released.press > 0.97f);
    }

    // 2d. R13-05B: ColorBrush rims obey local presence/hover/press without
    // mutating a brush shared by neighboring shapes.
    {
        auto rim_color_byte = [](const wuc::CompositionShape& shape, uint8_t& alphaByte) {
            if (auto sprite = shape.try_as<wuc::CompositionSpriteShape>()) {
                return d3_color_brush_byte(sprite.StrokeBrush(), alphaByte);
            }
            return false;
        };
        auto expected_byte = [](uint8_t nominal, float gain) {
            return static_cast<uint8_t>(std::lround(static_cast<float>(nominal) * gain));
        };

        VisualUpdateParams liquid = base;
        liquid.clipRects = { base.clipRects[0] };
        tree.update(liquid);
        CHECK(tree.rim_shape_count() == 3u);
        uint8_t nominalOuter = 0u;
        CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), nominalOuter));
        CHECK(nominalOuter > 0u);

        VisualUpdateParams local = liquid;
        local.useLocalShapeStates = true;
        local.localShapeStates.resize(1u);
        local.localShapeStates[0].presence = 0.0f;
        local.localShapeStates[0].scale = kT1PresenceScaleFrom;
        tree.update(local);
        uint8_t outerByte = 0u;
        CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), outerByte));
        CHECK(outerByte == 0u);

        local.localShapeStates[0].presence = 0.5f;
        local.localShapeStates[0].scale = 0.98f;
        local.localShapeStates[0].hover = 1.0f;
        tree.update(local);
        CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), outerByte));
        CHECK(outerByte == expected_byte(nominalOuter, 1.25f));

        local.localShapeStates[0].press = 1.0f;
        tree.update(local);
        CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), outerByte));
        CHECK(outerByte == expected_byte(nominalOuter, 1.0f));

        local.localShapeStates[0].presence = 1.0f;
        local.localShapeStates[0].hover = 0.0f;
        local.localShapeStates[0].press = 0.0f;
        tree.update(local);
        CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), outerByte));
        CHECK(outerByte == nominalOuter);

        for (MaterialKind material : { MaterialKind::Acrylic, MaterialKind::WindowsBlur }) {
            VisualUpdateParams flat = base;
            flat.materialKind = material;
            tree.update(flat);
            CHECK(tree.rim_shape_count() == 2u);
            uint8_t nominalFirst = 0u;
            uint8_t nominalSecond = 0u;
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), nominalFirst));
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(1), nominalSecond));
            CHECK(nominalFirst > 0u && nominalFirst == nominalSecond);

            VisualUpdateParams flatLocal = flat;
            flatLocal.useLocalShapeStates = true;
            flatLocal.localShapeStates.resize(2u);
            flatLocal.localShapeStates[0].presence = 0.0f;
            flatLocal.localShapeStates[0].scale = kT1PresenceScaleFrom;
            tree.update(flatLocal);
            uint8_t firstByte = 0u;
            uint8_t secondByte = 0u;
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), firstByte));
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(1), secondByte));
            CHECK(firstByte == 0u && secondByte == nominalSecond);

            flatLocal.localShapeStates[0].presence = 0.5f;
            flatLocal.localShapeStates[0].scale = 0.98f;
            flatLocal.localShapeStates[0].hover = 1.0f;
            tree.update(flatLocal);
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), firstByte));
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(1), secondByte));
            CHECK(firstByte == expected_byte(nominalFirst, 1.25f));
            CHECK(secondByte == nominalSecond);

            flatLocal.localShapeStates[0].press = 1.0f;
            tree.update(flatLocal);
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), firstByte));
            CHECK(firstByte == expected_byte(nominalFirst, 1.0f));

            flatLocal.localShapeStates[0].presence = 1.0f;
            flatLocal.localShapeStates[0].hover = 0.0f;
            flatLocal.localShapeStates[0].press = 0.0f;
            tree.update(flatLocal);
            CHECK(rim_color_byte(tree.rim_visual().Shapes().GetAt(0), firstByte));
            CHECK(firstByte == nominalFirst);
        }
    }

    // 2e. R13-06B: Docked T1 has no geometric clip, but its single rim still obeys
    // the same local presence/hover/press state as clipped materials.
    {
        VisualUpdateParams docked = base;
        docked.isDocked = true;
        docked.clipEnabled = false;
        docked.clipRects = { { 0.0f, 0.0f, 1200.0f, 48.0f, 0.0f, 2.0f } };
        tree.update(docked);
        CHECK(tree.rim_shape_count() == 1u);
        uint8_t nominal = 0u;
        CHECK(d3_color_brush_byte(
            tree.rim_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>().StrokeBrush(), nominal));
        CHECK(nominal > 0u);

        VisualUpdateParams dockedLocal = docked;
        dockedLocal.useLocalShapeStates = true;
        dockedLocal.localShapeStates.resize(1u);
        dockedLocal.localShapeStates[0].presence = 0.0f;
        tree.update(dockedLocal);
        uint8_t alpha = 0u;
        CHECK(d3_color_brush_byte(
            tree.rim_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>().StrokeBrush(), alpha));
        CHECK(alpha == 0u);

        dockedLocal.localShapeStates[0].presence = 0.5f;
        dockedLocal.localShapeStates[0].hover = 1.0f;
        tree.update(dockedLocal);
        CHECK(d3_color_brush_byte(
            tree.rim_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>().StrokeBrush(), alpha));
        CHECK(alpha == static_cast<uint8_t>(std::lround(static_cast<float>(nominal) * 1.25f)));

        dockedLocal.localShapeStates[0].press = 1.0f;
        tree.update(dockedLocal);
        CHECK(d3_color_brush_byte(
            tree.rim_visual().Shapes().GetAt(0).try_as<wuc::CompositionSpriteShape>().StrokeBrush(), alpha));
        CHECK(alpha == nominal);
    }

    // 3. Hover/press curves, single radial highlight, cancel events, DPI pointer.
    {
        tree.update(base);
        auto ptrProps = compositor.CreatePropertySet();
        ptrProps.InsertVector3(L"Position", wfn::float3{ 29.0f, 24.0f, 0.0f });
        tree.set_hover_active(true, ptrProps, 0.5f, true);
        CHECK(tree.is_hovered() && !tree.is_pressed());
        CHECK(tree.highlight_visual().IsVisible());
        CHECK(tree.highlight_visual().Opacity() > 0.0f);
        CHECK(d3_near(tree.highlight_scale(), kMotionHoverScaleTarget, 1e-4f));
        CHECK(tree.last_highlight_spring());
        CHECK(tree.last_highlight_duration_ms() == kCalmHoverDurationMs);
        CHECK(d3_near(tree.hover_weight(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.press_weight(), 0.0f, 1e-4f));
        CHECK(d3_near(tree.body_slope_gain(), 1.05f, 1e-4f));
        CHECK(d3_near(tree.highlight_opacity_target(), t1_interaction_highlight_opacity(0.5f, 1.0f, 0.0f), 1e-4f));
        CHECK(tree.glint_owner() == T1GlintOwner::Wuc);

        tree.set_press_active(true, true);
        CHECK(tree.is_pressed());
        CHECK(d3_near(tree.reflection_gain(), kMotionPressReflectionGain, 1e-4f));
        CHECK(d3_near(tree.highlight_scale(), kMotionPressScale, 1e-4f));
        CHECK(!tree.last_highlight_spring());
        CHECK(tree.last_highlight_duration_ms() == kCalmPressDownDurationMs);
        CHECK(d3_near(tree.highlight_glow_radius_dips(), kT1PressGlowRadiusDips, 1e-4f));
        CHECK(d3_near(tree.press_weight(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.body_slope_gain(), 1.04f, 1e-4f));
        CHECK(d3_near(tree.highlight_opacity_target(),
            t1_interaction_highlight_opacity(0.5f, 1.0f, 1.0f), 1e-4f));
        auto hlBrush = tree.highlight_visual().Brush().try_as<wuc::CompositionRadialGradientBrush>();
        CHECK(hlBrush != nullptr);
        CHECK(d3_near(hlBrush.EllipseRadius().x, 26.0f / 48.0f, 1e-3f));

        tree.set_press_active(false, true);
        CHECK(!tree.is_pressed());
        CHECK(d3_near(tree.reflection_gain(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.highlight_scale(), kMotionHoverScaleTarget, 1e-4f));
        CHECK(tree.last_highlight_spring());
        CHECK(tree.last_highlight_duration_ms() == kCalmPressUpDurationMs);
        CHECK(d3_near(tree.highlight_glow_radius_dips(), 0.0f, 1e-4f));
        CHECK(d3_near(tree.press_weight(), 0.0f, 1e-4f));

        tree.set_hover_active(false, ptrProps, 0.0f, true);
        CHECK(!tree.is_hovered());
        CHECK(!tree.last_highlight_spring());
        CHECK(tree.last_highlight_duration_ms() == kT1HoverExitDurationMs);
        CHECK(d3_near(tree.hover_weight(), 0.0f, 1e-4f));

        // Cancel events (Cancel/CaptureLost/Leave/removal) reset immediately, no residual at (0,0).
        tree.set_hover_active(true, ptrProps, 0.5f, true);
        tree.set_press_active(true, true);
        tree.reset_interaction(true);
        CHECK(!tree.is_hovered() && !tree.is_pressed());
        CHECK(d3_near(tree.highlight_visual().Opacity(), 0.0f, 1e-5f));
        CHECK(!tree.highlight_visual().IsVisible());
        CHECK(d3_near(tree.highlight_visual().Scale().x, 1.0f, 1e-4f));
        CHECK(d3_near(tree.highlight_visual().Offset().x, 0.0f, 1e-4f));
        CHECK(d3_near(tree.highlight_visual().Offset().y, 0.0f, 1e-4f));
        CHECK(d3_near(tree.hover_weight(), 0.0f, 1e-4f));
        CHECK(d3_near(tree.press_weight(), 0.0f, 1e-4f));
        CHECK(d3_near(tree.body_slope_gain(), 1.0f, 1e-4f));

        // Reduced Motion suppresses hover/press; press without hover never shows a sprite.
        tree.set_hover_active(true, ptrProps, 0.5f, false);
        CHECK(!tree.is_hovered());
        CHECK(d3_near(tree.highlight_visual().Opacity(), 0.0f, 1e-5f));
        CHECK(!tree.highlight_visual().IsVisible());
        tree.set_press_active(true, true);
        CHECK(tree.is_pressed());
        CHECK(!tree.highlight_visual().IsVisible());
        tree.set_press_active(false, true);
        CHECK(!tree.is_pressed());

        // 150% DPI handled child click: DIP pointer target keeps the same local highlight size.
        VisualUpdateParams dpi150 = base;
        dpi150.dpiScale = 1.5f;
        tree.update(dpi150);
        auto ptr150 = compositor.CreatePropertySet();
        ptr150.InsertVector3(L"Position", wfn::float3{ 29.0f, 24.0f, 0.0f });
        tree.set_hover_active(true, ptr150, 0.5f, true);
        CHECK(tree.is_hovered());
        CHECK(tree.highlight_visual().IsVisible());
        CHECK(d3_near(tree.highlight_visual().Size().x, 96.0f, 1e-3f));
        tree.reset_interaction(false);
        CHECK(!tree.is_hovered());
        CHECK(!tree.highlight_visual().IsVisible());
    }

    // 4. Ready-gated source handoff: hidden T2 before Ready, 150 ms linear blend, single glint,
    //    stale/failed/timeout/device-lost, release semantics, rapid A->B->C.
    {
        tree.update(base);
        const uint64_t t0 = 1'000'000ull; // QPC 10 MHz default
        const uint64_t ms = 10'000ull;
        CHECK(tree.glint_owner() == T1GlintOwner::Wuc);

        // A bound handle without its own Ready is only a pending brush source.
        VisualUpdateParams vpPending = base;
        vpPending.useExternalSurface = false;
        vpPending.externalSurfacePending = true;
        vpPending.externalSurface = surfA;
        vpPending.nowQpc = t0 - ms;
        tree.update(vpPending);
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(tree.active_source() == T1SourceKind::InProcess);

        // Preparing: T2 surface passed to update stays hidden until Ready.
        CHECK(tree.begin_source_switch(1001u, 7u, 3u, 100u, t0, T1SourceKind::External, 150u));
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Preparing);
        CHECK(tree.active_source() == T1SourceKind::InProcess);
        CHECK(tree.glint_owner() == T1GlintOwner::None);
        VisualUpdateParams vpExt = base;
        vpExt.useExternalSurface = true;
        vpExt.externalSurface = surfA;
        vpExt.nowQpc = t0 + ms;
        tree.update(vpExt);
        CHECK(!tree.external_visual().IsVisible());
        CHECK(!tree.external_visible());
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(tree.body_visual().IsVisible());
        CHECK(tree.glint_owner() == T1GlintOwner::None);

        // Stale identity Ready is rejected; current Preparing stays intact.
        CHECK(!tree.notify_source_ready(7u, 4u, 100u, t0 + 2u * ms, true));
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Preparing);
        CHECK(tree.rejected_ready_count() == 1u);
        CHECK(!tree.external_visual().IsVisible());

        // Valid Ready -> Ready phase, blend starts at t=0.
        const uint64_t readyT = t0 + 5u * ms;
        CHECK(tree.notify_source_ready(7u, 3u, 100u, readyT, true));
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Ready);
        CHECK(tree.blend_active());
        const uint32_t clipCountBeforeBlend = tree.clip_update_count();
        vpExt.nowQpc = readyT;
        tree.update(vpExt);
        CHECK(tree.blend_active());
        CHECK(tree.source_blend_mode() == T1SourceBlendMode::ArithmeticComposite);
        CHECK(d3_near(tree.blend_progress(), 0.0f, 1e-4f));
        CHECK(d3_near(tree.blend_old_weight(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.blend_new_weight(), 0.0f, 1e-4f));
        CHECK(!tree.external_visual().IsVisible()); // both sources inside the shared clipped blend brush
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(tree.backdrop_visual().Brush().try_as<wuc::CompositionEffectBrush>() != nullptr);
        CHECK(tree.glint_owner() == T1GlintOwner::None);
        CHECK(tree.clip_update_count() == clipCountBeforeBlend);
        CHECK(tree.glass_visual().Clip() != nullptr);
        CHECK(tree.last_clip_rect_count() == 2u);

        // 25% blend: linear weights sum to 1, T1 own layers fade with old weight, no alpha dip.
        vpExt.nowQpc = readyT + (150u * ms) / 4u;
        tree.update(vpExt);
        CHECK(tree.blend_active());
        CHECK(d3_near(tree.blend_progress(), 0.25f, 1e-3f));
        CHECK(d3_near(tree.blend_old_weight(), 0.75f, 1e-3f));
        CHECK(d3_near(tree.blend_new_weight(), 0.25f, 1e-3f));
        CHECK(d3_near(tree.blend_old_weight() + tree.blend_new_weight(), 1.0f, 1e-5f));
        CHECK(d3_near(tree.body_visual().Opacity(), 0.75f, 1e-3f));
        CHECK(tree.clip_update_count() == clipCountBeforeBlend);
        CHECK(tree.glint_owner() == T1GlintOwner::None);

        // 50% blend: linear weights sum to 1, T1 own layers fade with old weight, no alpha dip.
        vpExt.nowQpc = readyT + 75u * ms;
        tree.update(vpExt);
        CHECK(tree.blend_active());
        CHECK(d3_near(tree.blend_progress(), 0.5f, 1e-3f));
        CHECK(d3_near(tree.blend_old_weight(), 0.5f, 1e-3f));
        CHECK(d3_near(tree.blend_new_weight(), 0.5f, 1e-3f));
        CHECK(d3_near(tree.blend_old_weight() + tree.blend_new_weight(), 1.0f, 1e-5f));
        CHECK(d3_near(tree.body_visual().Opacity(), 0.5f, 1e-3f));
        CHECK(d3_near(tree.rim_visual().Opacity(), 0.5f, 1e-3f));
        CHECK(d3_near(t1_source_over_independent_alpha(1.0f, 1.0f, tree.blend_progress()), 0.75f, 1e-3f));
        CHECK(tree.clip_update_count() == clipCountBeforeBlend);
        CHECK(tree.glint_owner() == T1GlintOwner::None);

        // 75% blend: the shared clip and the single dynamic-glint owner stay unchanged.
        vpExt.nowQpc = readyT + (150u * ms) * 3u / 4u;
        tree.update(vpExt);
        CHECK(tree.blend_active());
        CHECK(d3_near(tree.blend_progress(), 0.75f, 1e-3f));
        CHECK(d3_near(tree.blend_old_weight(), 0.25f, 1e-3f));
        CHECK(d3_near(tree.blend_new_weight(), 0.75f, 1e-3f));
        CHECK(d3_near(tree.body_visual().Opacity(), 0.25f, 1e-3f));
        CHECK(tree.clip_update_count() == clipCountBeforeBlend);
        CHECK(tree.glint_owner() == T1GlintOwner::None);

        // Settle to external: T1 hidden, shader owns the single glint.
        vpExt.nowQpc = readyT + 150u * ms;
        tree.update(vpExt);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Settled);
        CHECK(!tree.blend_active());
        CHECK(tree.active_source() == T1SourceKind::External);
        CHECK(tree.external_visible());
        CHECK(tree.external_visual().IsVisible());
        CHECK(tree.glass_visual().Clip() == nullptr); // R13-06: shader silhouette is not clipped by target C
        CHECK(!tree.backdrop_visual().IsVisible());
        CHECK(!tree.body_visual().IsVisible());
        CHECK(!tree.rim_visual().IsVisible());
        CHECK(tree.glint_owner() == T1GlintOwner::Shader);
        CHECK(tree.pending_release_transition_id() == 0u);
        CHECK(tree.active_external_transition_id() == 100u);

        // A target clip update cannot slice the external sprite while its plan is active.
        vpExt.clipRects = { { 30.0f, 12.0f, 80.0f, 24.0f, 12.0f, 3.8f } };
        tree.update(vpExt);
        CHECK(tree.external_visible() && tree.external_visual().IsVisible());
        CHECK(tree.glass_visual().Clip() == nullptr);

        // Late Ready after settle rejected.
        CHECK(!tree.notify_source_ready(7u, 3u, 100u, readyT + 200u * ms, true));
        CHECK(tree.rejected_ready_count() == 2u);

        // Closing a different plan does not destroy the active surface identity.
        tree.notify_surface_released(999u);
        CHECK(tree.external_visible());
        CHECK(tree.external_visual().IsVisible());
        CHECK(tree.active_external_transition_id() == 100u);

        // Return T2 -> T1: external stays visible during Preparing, then 150 ms linear blend.
        const uint64_t t1Start = readyT + 300u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 3u, 101u, t1Start, T1SourceKind::InProcess, 150u));
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Preparing);
        CHECK(tree.active_source() == T1SourceKind::External);
        CHECK(tree.glint_owner() == T1GlintOwner::None);
        VisualUpdateParams vpT1 = base;
        vpT1.nowQpc = t1Start + ms;
        tree.update(vpT1); // TAP already dropped useExternalSurface
        CHECK(tree.external_visual().IsVisible());
        CHECK(tree.active_source() == T1SourceKind::External);
        CHECK(tree.glint_owner() == T1GlintOwner::None);

        CHECK(tree.notify_source_ready(7u, 3u, 101u, t1Start + 2u * ms, true));
        vpT1.nowQpc = t1Start + 2u * ms;
        tree.update(vpT1);
        CHECK(tree.blend_active());
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.backdrop_visual().Brush().try_as<wuc::CompositionEffectBrush>() != nullptr);
        vpT1.nowQpc = t1Start + 77u * ms;
        tree.update(vpT1);
        CHECK(d3_near(tree.blend_progress(), 0.5f, 1e-3f));
        CHECK(d3_near(tree.body_visual().Opacity(), 0.5f, 1e-3f));
        vpT1.nowQpc = t1Start + 152u * ms;
        tree.update(vpT1);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Settled);
        CHECK(tree.active_source() == T1SourceKind::InProcess);
        CHECK(!tree.external_visible());
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(tree.body_visual().IsVisible());
        CHECK(tree.rim_visual().IsVisible());
        CHECK(tree.shadow_visual().IsVisible());
        CHECK(tree.glass_visual().Clip() != nullptr); // T1 keeps its local geometric clip
        CHECK(tree.glint_owner() == T1GlintOwner::Wuc);
        CHECK(tree.pending_release_transition_id() == 100u);
        CHECK(tree.take_pending_release_transition_id() == 100u);
        CHECK(tree.pending_release_transition_id() == 0u);
        tree.notify_surface_released(100u);

        // Failed switch keeps T1 and rejects late Ready.
        const uint64_t failT = t1Start + 400u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 4u, 200u, failT, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_failed(200u));
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Failed);
        CHECK(tree.source_fallback_reason() == T1SourceFallbackReason::Failed);
        CHECK(tree.active_source() == T1SourceKind::InProcess);
        CHECK(!tree.notify_source_ready(7u, 4u, 200u, failT + 10u * ms, true));
        CHECK(tree.rejected_ready_count() == 3u);
        VisualUpdateParams vpExtB = base;
        vpExtB.useExternalSurface = true;
        vpExtB.externalSurface = surfB;
        vpExtB.nowQpc = failT + 20u * ms;
        tree.update(vpExtB);
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(tree.body_visual().IsVisible());
        CHECK(tree.glint_owner() == T1GlintOwner::Wuc);

        // Timeout 500 ms keeps T1 and rejects late Ready.
        const uint64_t toT = failT + 100u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 5u, 300u, toT, T1SourceKind::External, 150u));
        vpExtB.nowQpc = toT + 500u * ms;
        tree.update(vpExtB);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Failed);
        CHECK(tree.source_fallback_reason() == T1SourceFallbackReason::Timeout);
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(!tree.notify_source_ready(7u, 5u, 300u, toT + 501u * ms, true));
        CHECK(tree.rejected_ready_count() == 4u);

        // Device loss during blend returns to T1 and restores the tree.
        const uint64_t dlT = toT + 700u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 6u, 400u, dlT, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 6u, 400u, dlT + 10u * ms, true));
        vpExtB.nowQpc = dlT + 85u * ms;
        tree.update(vpExtB);
        CHECK(tree.blend_active());
        CHECK(tree.notify_device_lost(400u));
        CHECK(!tree.blend_active());
        CHECK(tree.active_source() == T1SourceKind::InProcess);
        CHECK(tree.source_fallback_reason() == T1SourceFallbackReason::DeviceLost);
        CHECK(!tree.external_visual().IsVisible());
        VisualUpdateParams vpAfterLoss = base;
        vpAfterLoss.nowQpc = dlT + 90u * ms;
        tree.update(vpAfterLoss);
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(tree.body_visual().IsVisible());
        CHECK(tree.glint_owner() == T1GlintOwner::Wuc);

        // Rapid A -> B -> C external retarget: rollback keeps A visible, releases B and A.
        const uint64_t rT = dlT + 1000u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 7u, 600u, rT, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 7u, 600u, rT + 10u * ms, true));
        vpExtB.externalSurface = surfA;
        vpExtB.nowQpc = rT + 160u * ms;
        tree.update(vpExtB);
        CHECK(tree.active_source() == T1SourceKind::External && tree.external_visible());
        CHECK(tree.active_external_transition_id() == 600u);
        const uint64_t rT2 = rT + 200u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 8u, 601u, rT2, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 8u, 601u, rT2 + 10u * ms, true));
        vpExtB.externalSurface = surfB;
        vpExtB.nowQpc = rT2 + 85u * ms;
        tree.update(vpExtB);
        CHECK(tree.blend_active());
        const uint64_t rT3 = rT2 + 100u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 9u, 602u, rT3, T1SourceKind::External, 150u));
        CHECK(tree.active_source() == T1SourceKind::External); // rolled back to A (600)
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Preparing);
        CHECK(tree.pending_release_transition_id() == 601u);
        vpExtB.externalSurface = surfB;
        vpExtB.nowQpc = rT3 + 10u * ms;
        tree.update(vpExtB);
        CHECK(tree.external_visual().IsVisible()); // old external A still visible while C prepares
        CHECK(tree.active_external_transition_id() == 600u);
        CHECK(tree.notify_source_ready(7u, 9u, 602u, rT3 + 20u * ms, true));
        vpExtB.nowQpc = rT3 + 95u * ms;
        tree.update(vpExtB);
        CHECK(tree.blend_active());
        vpExtB.nowQpc = rT3 + 170u * ms;
        tree.update(vpExtB);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Settled);
        CHECK(tree.active_external_transition_id() == 602u);
        CHECK(tree.external_visible());
        CHECK(tree.glint_owner() == T1GlintOwner::Shader);
        uint64_t rel1 = tree.take_pending_release_transition_id();
        uint64_t rel2 = tree.take_pending_release_transition_id();
        CHECK((rel1 == 601u && rel2 == 600u) || (rel1 == 600u && rel2 == 601u));
        tree.notify_surface_released(rel1);
        tree.notify_surface_released(rel2);

        // Device loss on settled external returns to T1 and queues external release.
        CHECK(tree.notify_device_lost(602u));
        CHECK(tree.active_source() == T1SourceKind::InProcess);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Failed);
        CHECK(!tree.external_visible());
        CHECK(tree.pending_release_transition_id() == 602u);
        vpExtB.externalSurface = surfA;
        vpExtB.nowQpc = rT3 + 180u * ms;
        tree.update(vpExtB);
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.backdrop_visual().IsVisible());
        tree.notify_surface_released(602u);

        // Released for the visible surface is authoritative and cannot be reused later.
        const uint64_t relT = rT3 + 300u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 11u, 603u, relT, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 11u, 603u, relT + 10u * ms, true));
        vpExtB.externalSurface = surfA;
        vpExtB.nowQpc = relT + 160u * ms;
        tree.update(vpExtB);
        CHECK(tree.active_external_transition_id() == 603u && tree.external_visible());
        tree.notify_surface_released(603u);
        CHECK(tree.active_source() == T1SourceKind::InProcess);
        CHECK(!tree.external_visible() && !tree.external_visual().IsVisible());
        CHECK(tree.pending_release_transition_id() == 0u);
        CHECK(!tree.notify_source_ready(7u, 11u, 603u, relT + 170u * ms, true));
        vpExtB.nowQpc = relT + 180u * ms;
        tree.update(vpExtB);
        CHECK(tree.backdrop_visual().IsVisible() && tree.body_visual().IsVisible());
        CHECK(!tree.external_visual().IsVisible());

        // Policy reset mid-blend: High Contrast cancels the switch to safe opaque T0.
        const uint64_t pT = rT3 + 500u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 10u, 700u, pT, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 10u, 700u, pT + 10u * ms, true));
        vpExtB.externalSurface = surfA;
        vpExtB.nowQpc = pT + 85u * ms;
        tree.update(vpExtB);
        CHECK(tree.blend_active());
        VisualUpdateParams vpHc = base;
        vpHc.appearanceFlags = kAppearanceHighContrast;
        vpHc.nowQpc = pT + 90u * ms;
        tree.update(vpHc);
        CHECK(tree.source_fallback_reason() == T1SourceFallbackReason::PolicyRestricted);
        CHECK(tree.active_source() == T1SourceKind::InProcess);
        CHECK(!tree.external_visible());
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.tint_visual().IsVisible());
        CHECK(!tree.backdrop_visual().IsVisible());
        CHECK(tree.glint_owner() == T1GlintOwner::None);
        CHECK(!tree.is_hovered() && !tree.is_pressed());

        // Battery Saver extinguishes decorative layers and external.
        VisualUpdateParams vpSaver = base;
        vpSaver.appearanceFlags = kAppearanceSaver | kAppearanceLight;
        vpSaver.nowQpc = pT + 100u * ms;
        tree.update(vpSaver);
        CHECK(!tree.body_visual().IsVisible());
        CHECK(!tree.inner_shadow_visual().IsVisible());
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.glint_owner() == T1GlintOwner::None);

        // Disabled / Transparency off safe resets.
        VisualUpdateParams vpTrans = base;
        vpTrans.appearanceFlags = kAppearanceTransparencyOff;
        tree.update(vpTrans);
        CHECK(tree.tint_visual().IsVisible());
        CHECK(!tree.backdrop_visual().IsVisible());
        CHECK(!tree.external_visual().IsVisible());
        VisualUpdateParams vpDis = base;
        vpDis.appearanceFlags = kAppearanceDisabled;
        tree.update(vpDis);
        CHECK(!tree.body_visual().IsVisible());
        CHECK(!tree.rim_visual().IsVisible());
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.glint_owner() == T1GlintOwner::None);
    }

    // Reduced Motion commits both directions immediately; same-surface generations do not blink.
    {
        const uint64_t ms = 10'000ull;
        const uint64_t rmT = 5'000'000'000ull;
        VisualUpdateParams vpRm = base;
        vpRm.animationsEnabled = false;
        vpRm.nowQpc = rmT;
        tree.update(vpRm);
        CHECK(tree.begin_source_switch(1001u, 7u, 12u, 800u, rmT, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 12u, 800u, rmT + ms, true));
        VisualUpdateParams vpRmExt = base;
        vpRmExt.useExternalSurface = true;
        vpRmExt.externalSurface = surfA;
        vpRmExt.animationsEnabled = false;
        vpRmExt.nowQpc = rmT + ms;
        tree.update(vpRmExt);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Settled);
        CHECK(tree.active_source() == T1SourceKind::External && tree.external_visible());
        CHECK(!tree.blend_active() && tree.glint_owner() == T1GlintOwner::None);
        CHECK(tree.accept_external_generation(7u, 13u, 801u, surfA, rmT + 2u * ms));
        CHECK(tree.active_external_transition_id() == 801u && tree.external_visible());
        CHECK(!tree.blend_active());
        CHECK(tree.begin_source_switch(1001u, 7u, 13u, 802u, rmT + 3u * ms,
            T1SourceKind::InProcess, 150u));
        CHECK(tree.notify_source_ready(7u, 13u, 802u, rmT + 3u * ms, true));
        vpRm.nowQpc = rmT + 3u * ms;
        tree.update(vpRm);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Settled);
        CHECK(tree.active_source() == T1SourceKind::InProcess && !tree.external_visible());
        CHECK(tree.pending_release_transition_id() == 801u);
        tree.notify_surface_released(801u);
    }

    // 6. A new external Ready during T2->T1 blend must retarget, not freeze at 50/50.
    {
        const uint64_t ms = 10'000ull;
        const uint64_t t = 6'000'000'000ull;
        VisualUpdateParams vp = base;
        vp.nowQpc = t;
        tree.update(vp);
        CHECK(tree.begin_source_switch(1001u, 7u, 20u, 900u, t, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 20u, 900u, t + ms, true));
        vp.useExternalSurface = true;
        vp.externalSurface = surfA;
        vp.nowQpc = t + ms;
        tree.update(vp);
        vp.nowQpc = t + 160u * ms;
        tree.update(vp);
        CHECK(tree.active_external_transition_id() == 900u && tree.external_visible());

        const uint64_t back = t + 200u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 20u, 901u, back, T1SourceKind::InProcess, 150u));
        CHECK(tree.notify_source_ready(7u, 20u, 901u, back + ms, true));
        VisualUpdateParams vpT1 = base;
        vpT1.nowQpc = back + ms;
        tree.update(vpT1);
        vpT1.nowQpc = back + 76u * ms;
        tree.update(vpT1);
        CHECK(tree.blend_active() && d3_near(tree.blend_progress(), 0.5f, 1e-3f));
        CHECK(!tree.accept_external_generation(7u, 21u, 902u, surfA, vpT1.nowQpc));
        CHECK(tree.blend_active());

        const uint64_t retarget = back + 80u * ms;
        CHECK(tree.begin_source_switch(1001u, 7u, 21u, 902u, retarget, T1SourceKind::External, 150u));
        CHECK(tree.notify_source_ready(7u, 21u, 902u, retarget + ms, true));
        vpT1.useExternalSurface = true;
        vpT1.externalSurface = surfA;
        vpT1.nowQpc = retarget + ms;
        tree.update(vpT1);
        CHECK(tree.blend_active());
        vpT1.nowQpc = retarget + 160u * ms;
        tree.update(vpT1);
        CHECK(tree.source_switch_phase() == SourceSwitchPhase::Settled);
        CHECK(tree.active_external_transition_id() == 902u && tree.external_visible());
        CHECK(!tree.blend_active() && tree.glint_owner() == T1GlintOwner::Shader);
        CHECK(tree.pending_release_transition_id() == 900u);
        tree.notify_surface_released(900u);
    }

    // 7. Blend uses the material's actual T1 effect brush. Tint-only materials
    //    fall back atomically, and Acrylic noise keeps its T1 weight during blend.
    {
        const uint64_t ms = 10'000ull;
        auto runBrushCase = [&](MaterialKind material, bool effectExpected,
                                uint32_t generation, uint64_t tid, uint64_t start,
                                bool expectNoise) {
            VisualUpdateParams vp = base;
            vp.materialKind = material;
            vp.noiseOpacity = 0.05f;
            vp.nowQpc = start;
            tree.update(vp);
            const auto actualT1 = tree.last_in_process_backdrop_brush();
            CHECK((actualT1 != nullptr) == effectExpected);
            CHECK(tree.begin_source_switch(1001u, 7u, generation, tid, start,
                T1SourceKind::External, 150u));
            CHECK(tree.notify_source_ready(7u, generation, tid, start + ms, true));
            vp.useExternalSurface = true;
            vp.externalSurface = surfA;
            vp.nowQpc = start + ms;
            tree.update(vp);
            if (effectExpected) {
                CHECK(tree.source_blend_mode() == T1SourceBlendMode::ArithmeticComposite);
                CHECK(winrt::get_abi(tree.last_blend_old_brush()) == winrt::get_abi(actualT1));
                if (expectNoise) {
                    CHECK(tree.noise_visual().IsVisible());
                    vp.nowQpc = start + ms + 75u * ms;
                    tree.update(vp);
                    CHECK(d3_near(tree.blend_progress(), 0.5f, 1e-3f));
                    CHECK(tree.noise_visual().IsVisible());
                    CHECK(d3_near(tree.noise_visual().Opacity(), 0.025f, 1e-4f));
                }
            } else {
                CHECK(tree.source_blend_mode() == T1SourceBlendMode::AtomicFallback);
                CHECK(tree.source_fallback_reason() == T1SourceFallbackReason::EffectGraphUnavailable);
                CHECK(!tree.blend_active());
            }
            const uint64_t activeTid = tree.active_external_transition_id();
            if (activeTid != 0u) {
                CHECK(tree.notify_device_lost(activeTid));
                tree.notify_surface_released(activeTid);
            }
            VisualUpdateParams restore = base;
            restore.nowQpc = start + 300u * ms;
            tree.update(restore);
        };

        runBrushCase(MaterialKind::WindowsBlur, true, 22u, 910u, 6'500'000'000ull, false);
        runBrushCase(MaterialKind::MicaEmulated, true, 23u, 911u, 6'600'000'000ull, false);
        runBrushCase(MaterialKind::Acrylic, true, 24u, 912u, 6'700'000'000ull, true);
        runBrushCase(MaterialKind::Solid, false, 25u, 913u, 6'800'000'000ull, false);
        runBrushCase(MaterialKind::Clear, false, 26u, 914u, 6'900'000'000ull, false);
    }

    // 8. Restore original persistent tree and static base state after all transitions/cancels.
    {
        VisualUpdateParams finalVp = base;
        finalVp.nowQpc = 5'000'000'000ull;
        tree.update(finalVp);
        CHECK(tree.creation_count() == 1);
        CHECK(winrt::get_abi(tree.root_visual()) == rootAbi);
        CHECK(winrt::get_abi(tree.glass_visual()) == glassAbi);
        CHECK(winrt::get_abi(tree.content_visual()) == contentAbi);
        CHECK(winrt::get_abi(tree.external_visual()) == externalAbi);
        CHECK(winrt::get_abi(tree.backdrop_visual()) == backdropAbi);
        CHECK(winrt::get_abi(tree.tint_visual()) == tintAbi);
        CHECK(winrt::get_abi(tree.highlight_visual()) == highlightAbi);
        CHECK(winrt::get_abi(tree.body_visual()) == bodyAbi);
        CHECK(winrt::get_abi(tree.inner_shadow_visual()) == innerAbi);
        CHECK(winrt::get_abi(tree.rim_visual()) == rimAbi);
        CHECK(!tree.external_visual().IsVisible());
        CHECK(tree.backdrop_visual().IsVisible());
        CHECK(tree.body_visual().IsVisible());
        CHECK(tree.inner_shadow_visual().IsVisible());
        CHECK(tree.rim_visual().IsVisible());
        CHECK(tree.shadow_visual().IsVisible());
        CHECK(!tree.is_hovered() && !tree.is_pressed());
        CHECK(!tree.highlight_visual().IsVisible());
        CHECK(d3_near(tree.highlight_visual().Opacity(), 0.0f, 1e-5f));
        CHECK(d3_near(tree.glass_visual().Offset().x, 0.0f, 1e-4f));
        CHECK(d3_near(tree.glass_visual().Scale().x, 1.0f, 1e-4f));
        CHECK(d3_near(tree.glass_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.rim_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(d3_near(tree.shadow_visual().Opacity(), 1.0f, 1e-4f));
        CHECK(tree.glass_visual().Clip() != nullptr);
        CHECK(tree.last_clip_rect_count() == 2u);
        CHECK(tree.glint_owner() == T1GlintOwner::Wuc);
        CHECK(!tree.blend_active());

        tree.reset();
        CHECK(tree.root_visual() == nullptr);
        CHECK(tree.capabilities_mask() == 0u);
        CHECK(tree.glint_owner() == T1GlintOwner::None);
        CHECK(tree.creation_count() == 1u);
    }

    // Reset/Detach cleanup order: drop the active external source, capture Released,
    // and only then reset the tree. This mirrors cleanup_all_persistent_trees().
    {
        CHECK(tree.ensure_initialized(compositor));
        const uint64_t ms = 10'000ull;
        const uint64_t cleanupT = 8'000'000'000ull;
        VisualUpdateParams vpCleanup = base;
        vpCleanup.nowQpc = cleanupT;
        tree.update(vpCleanup);
        CHECK(tree.begin_source_switch(1001u, 7u, 14u, 900u,
            cleanupT, T1SourceKind::External, 150u));
        vpCleanup.useExternalSurface = true;
        vpCleanup.externalSurface = surfA;
        tree.update(vpCleanup);
        CHECK(tree.notify_source_ready(7u, 14u, 900u, cleanupT + ms, true));
        vpCleanup.nowQpc = cleanupT + 160u * ms;
        tree.update(vpCleanup);
        CHECK(tree.active_external_transition_id() == 900u);
        CHECK(tree.external_visible());
        CHECK(tree.notify_source_failed(900u));
        CHECK(!tree.external_visible());
        CHECK(tree.take_pending_release_transition_id() == 900u);
        tree.reset();
        CHECK(tree.pending_release_transition_id() == 0u);
        CHECK(tree.active_external_transition_id() == 0u);
    }

    // R13 Calm: in-place geometry updates during active animation ticks (zero
    // Shapes().Clear() rebuilds) and smooth hover-enter opacity fade.
    {
        CHECK(tree.ensure_initialized(compositor));
        VisualUpdateParams vp = d3_make_base_params();
        tree.update(vp);
        const uint32_t fullBefore = tree.geometry_full_rebuild_count();
        const uint32_t inplaceBefore = tree.geometry_inplace_update_count();
        CHECK(tree.body_shape_count() == 5u && tree.rim_shape_count() == 8u);
        for (int frame = 1; frame <= 4; ++frame) {
            VisualUpdateParams anim = vp;
            anim.useLocalShapeStates = true;
            anim.localShapeStates.resize(2u);
            const float scale = 1.0f - 0.015f * static_cast<float>(frame);
            anim.localShapeStates[0].presence = 1.0f - 0.1f * static_cast<float>(frame);
            anim.localShapeStates[0].scale = scale;
            anim.localShapeStates[0].hasGlyph = true;
            anim.localShapeStates[1].presence = 1.0f;
            anim.localShapeStates[1].scale = 1.0f;
            anim.localShapeStates[1].hasGlyph = true;
            anim.clipRects[0].w = 38.0f * scale;
            anim.clipRects[0].h = 38.0f * scale;
            anim.clipRects[0].cornerRadius = 19.0f * scale;
            anim.clipRects[0].x = 29.0f - anim.clipRects[0].w * 0.5f;
            anim.clipRects[0].y = 24.0f - anim.clipRects[0].h * 0.5f;
            tree.update(anim, 1'000'000ull + static_cast<uint64_t>(frame) * 8'333ull);
            CHECK(tree.body_shape_count() == 5u);
            CHECK(tree.rim_shape_count() == 8u);
            CHECK(tree.inner_shadow_shape_count() == 2u);
        }
        CHECK(tree.geometry_full_rebuild_count() == fullBefore);
        CHECK(tree.geometry_inplace_update_count() == inplaceBefore + 4u);

        // Hover enter animates opacity 0 -> target over kCalmHoverDurationMs while
        // the synchronous base Opacity stays at the target (> 0).
        auto ptr = compositor.CreatePropertySet();
        ptr.InsertVector3(L"Position", wfn::float3{ 29.0f, 24.0f, 0.0f });
        tree.set_hover_active(true, ptr, 0.5f, true);
        CHECK(tree.is_hovered());
        CHECK(tree.highlight_visual().IsVisible());
        CHECK(tree.highlight_visual().Opacity() > 0.0f);
        CHECK(d3_near(tree.highlight_opacity_target(),
            t1_interaction_highlight_opacity(0.5f, 1.0f, 0.0f), 1e-4f));
        tree.set_hover_active(false, ptr, 0.0f, true);
        CHECK(!tree.is_hovered());
        tree.reset();
    }
}

} // namespace d3_cases

void run_composition_motion_cases() {
    d3_cases::run_composition_motion_cases();
}
