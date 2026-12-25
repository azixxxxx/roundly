#pragma once

// S2 worker interaction regression cases. Pure CPU only: no D3D, Explorer, or IPC.
// The render test runner owns the CHECK macro; this header returns the failure count
// and prints each failed case so the same cases can run from a standalone harness.

#include "motion_scheduler.h"
#include "roundly_appearance.h"
#include "roundly_presets.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>

namespace roundly::render::worker_motion_cases {

inline unsigned run_worker_motion_cases() {
    unsigned failures = 0u;
    const auto expect = [&failures](bool ok, const char* name) {
        if (!ok) {
            std::fprintf(stderr, "[worker-motion] FAIL: %s\n", name);
            ++failures;
        }
    };
    const auto near_eq = [](float a, float b, float eps = 1e-4f) {
        return std::fabs(a - b) <= eps;
    };
    constexpr uint64_t hz = 10000000ull;
    constexpr uint64_t t0 = 1000000ull;
    const auto ms = [hz](uint64_t value) { return roundly::motion_ms_to_qpc(static_cast<uint32_t>(value), hz); };
    const auto pointer = [](uint32_t phase, float x, float y, uint64_t qpc,
                            uint32_t epoch = 1u, uint32_t generation = 1u) {
        roundly::RoundlyMotionPointerPayload p{};
        p.monitorKey = 1001u;
        p.epoch = epoch;
        p.generation = generation;
        p.phase = phase;
        p.xPx = x;
        p.yPx = y;
        p.qpc = qpc;
        return p;
    };

    // Exact display cadence: no fixed 8 ms and no accumulated rounding.
    expect(roundly::worker_frame_period_qpc(hz, 60u) == 166667ull,
        "60 Hz frame period is derived from QPC frequency");
    expect(roundly::worker_frame_period_qpc(hz, 120u) == 83333ull,
        "120 Hz frame period is derived from QPC frequency");
    expect(roundly::worker_frame_period_qpc(hz, 143u) == 69930ull,
        "143 Hz frame period is derived from QPC frequency");
    expect(roundly::worker_next_frame_deadline(t0 + ms(100), t0, true, hz, 120u) == t0 + ms(100) + 83333ull,
        "overdue frame skips missed ticks instead of catching up");
    expect(roundly::worker_next_frame_deadline(t0, t0 + 83333ull, true, hz, 120u) == t0 + 83333ull,
        "future frame deadline is preserved");

    // Hit-test uses the rendered rounded/superellipse contour, not the strip rectangle.
    roundly::RoundlyShapeRect circle{ 4.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, 0u };
    roundly::RoundlyShapeRect neighbor{ 60.0f, 4.0f, 40.0f, 40.0f, 20.0f, 2.0f, 2u, 0u };
    roundly::RoundlyShapeRect shapes[] = { circle, neighbor };
    expect(roundly::worker_hit_test(shapes, 2u, 24.0f, 24.0f) == 0u,
        "circle center hits its own contour");
    expect(roundly::worker_hit_test(shapes, 2u, 80.0f, 24.0f) == 1u,
        "neighbor circle hits its own contour");
    expect(roundly::worker_hit_test(shapes, 2u, 52.0f, 24.0f) == roundly::kWorkerInvalidShape,
        "gap between circles is not a target");
    expect(roundly::worker_hit_test(shapes, 2u, 4.5f, 4.5f) == roundly::kWorkerInvalidShape,
        "rounded corner outside the SDF is not a target");
    roundly::RoundlyShapeRect square{ 0.0f, 0.0f, 40.0f, 40.0f, 8.0f, 4.0f, 2u, 0u };
    expect(roundly::worker_hit_test(&square, 1u, 1.0f, 1.0f) == roundly::kWorkerInvalidShape,
        "superellipse corner follows exponent instead of bounding box");

    // Move -> Down -> Move -> Up -> Leave without another LayoutUpdate.
    {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        expect(state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz).applied, "initial Move is applied to a static layout");
        expect(state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, t0 + ms(10)),
            shapes, 2u, t0 + ms(10), hz).applied, "Down is applied without a plan");
        expect(state.down_target() == 0u && state.pressed_target() == 0u, "Down fixes the visible target");
        expect(state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 80.0f, 24.0f, t0 + ms(20)),
            shapes, 2u, t0 + ms(20), hz).applied, "Move while held is applied");
        expect(state.down_target() == 0u && state.pressed_target() == roundly::kWorkerInvalidShape,
            "leaving the pressed target clears press without transferring it");
        expect(state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, 24.0f, t0 + ms(30)),
            shapes, 2u, t0 + ms(30), hz).applied, "return before Up is applied");
        expect(state.pressed_target() == 0u, "return restores press only on the original target");
        expect(state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Up), 24.0f, 24.0f, t0 + ms(40)),
            shapes, 2u, t0 + ms(40), hz).applied, "Up is applied");
        expect(state.pressed_target() == roundly::kWorkerInvalidShape && state.hovered_target() == 0u,
            "Up clears press and recomputes hover");
        expect(state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Leave), 24.0f, 24.0f, t0 + ms(50)),
            shapes, 2u, t0 + ms(50), hz).applied, "Leave is applied");
        expect(!state.valid() && state.next_deadline_qpc() != 0u &&
                   roundly::worker_pointer_cursor_visible(state),
            "Leave keeps the last cursor position only for the bounded fade-out");
        state.update(t0 + ms(300), hz, 120u);
        expect(!state.valid() && near_eq(state.hover(), 0.0f) && near_eq(state.press(), 0.0f),
            "Leave settles to the static frame");
        expect(!roundly::worker_pointer_cursor_visible(state),
            "settled Leave clears the cursor position");
        expect(!state.active(t0 + ms(300)) && state.next_deadline_qpc() == 0u,
            "stationary hover does not keep a deadline");
    }

    // Static layouts must carry per-shape hover/press weights. Global motionOptics alone
    // multiplies zero packedFlags bytes and produces no visible shader response.
    {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        roundly::WorkerShapePointerWeights weights[2]{};
        const auto refreshWeights = [&](const roundly::RoundlyShapeRect* renderShapes, uint32_t count) {
            roundly::worker_pointer_weights_for_shapes(state, renderShapes, count, weights, 2u);
        };
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        state.update(t0 + ms(200), hz, 120u);
        refreshWeights(shapes, 2u);
        expect(near_eq(state.hover(), 1.0f) && near_eq(weights[0].hover, 1.0f) && near_eq(weights[1].hover, 0.0f),
            "static hover writes a non-zero weight only to the hovered shape");

        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, t0 + ms(210)),
            shapes, 2u, t0 + ms(210), hz);
        state.update(t0 + ms(280), hz, 120u);
        refreshWeights(shapes, 2u);
        expect(near_eq(weights[0].press, 1.0f) && near_eq(weights[1].press, 0.0f),
            "static Down writes press weight to the fixed target");

        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 80.0f, 24.0f, t0 + ms(290)),
            shapes, 2u, t0 + ms(290), hz);
        state.update(t0 + ms(340), hz, 120u);
        refreshWeights(shapes, 2u);
        expect(state.pressed_target() == roundly::kWorkerInvalidShape && weights[0].press > 0.0f &&
                   weights[1].press == 0.0f,
            "Move outside the held target fades press on the original shape without transferring it");

        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Up), 80.0f, 24.0f, t0 + ms(350)),
            shapes, 2u, t0 + ms(350), hz);
        state.update(t0 + ms(360), hz, 120u);
        refreshWeights(shapes, 2u);
        expect(state.press_target() == 0u && weights[0].press > 0.0f && weights[1].hover > 0.0f,
            "Up keeps the short release on the original shape while hover moves to the new target");

        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Leave), 0.0f, 0.0f, t0 + ms(370)),
            shapes, 2u, t0 + ms(370), hz);
        state.update(t0 + ms(600), hz, 120u);
        refreshWeights(shapes, 2u);
        expect(near_eq(weights[0].hover, 0.0f) && near_eq(weights[0].press, 0.0f) &&
                   near_eq(weights[1].hover, 0.0f) && near_eq(weights[1].press, 0.0f),
            "Leave settles every static shape weight back to zero");

        roundly::RoundlyShapeRect reversed[] = { neighbor, circle };
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, 24.0f, t0 + ms(610)),
            shapes, 2u, t0 + ms(610), hz);
        state.update(t0 + ms(810), hz, 120u);
        refreshWeights(reversed, 2u);
        expect(near_eq(weights[1].hover, 1.0f) && near_eq(weights[0].hover, 0.0f),
            "motion render order remaps pointer targets by geometry");
    }

    // A fast click remains visible after Up through the per-shape press weight.
    {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Up), 24.0f, 24.0f, t0 + ms(5)),
            shapes, 2u, t0 + ms(5), hz);
        state.update(t0 + ms(5), hz, 120u);
        roundly::WorkerShapePointerWeights weights[2]{};
        roundly::worker_pointer_weights_for_shapes(state, shapes, 2u, weights, 2u);
        expect(state.impulse_active() && weights[0].press >= roundly::MotionLocalPointerState::kMinImpulse,
            "fast Down -> Up keeps a visible per-shape press impulse");
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Cancel), 0.0f, 0.0f, t0 + ms(6)),
            shapes, 2u, t0 + ms(6), hz);
        state.update(t0 + ms(6), hz, 120u);
        roundly::worker_pointer_weights_for_shapes(state, shapes, 2u, weights, 2u);
        expect(near_eq(weights[0].press, 0.0f) && !roundly::worker_pointer_cursor_visible(state),
            "Cancel clears the per-shape press impulse and cursor immediately");
    }

    // Glint ownership changes only w; hover, press and parallax remain continuous.
    {
        const auto optics = roundly::compute_liquid_motion_optics(0.63f, 0.27f, true);
        expect(near_eq(optics.hover, 0.63f) && near_eq(optics.press, 0.27f) &&
                   optics.parallaxDip >= 0.4f && optics.parallaxDip <= 0.8f && near_eq(optics.shaderGlintEnabled, 0.0f),
            "external WUC ownership preserves continuous hover/press/parallax");
        const auto shaderOwned = roundly::set_liquid_external_glint_active(optics, false);
        expect(near_eq(shaderOwned.hover, optics.hover) && near_eq(shaderOwned.press, optics.press) &&
                   near_eq(shaderOwned.parallaxDip, optics.parallaxDip) && near_eq(shaderOwned.shaderGlintEnabled, 1.0f),
            "shader ownership changes only the glint permission");
    }

    // Per-monitor state is isolated: input on one pipeline cannot clear another monitor's hold.
    {
        roundly::WorkerPointerState left;
        roundly::WorkerPointerState right;
        left.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        right.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        left.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        right.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 80.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        left.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Leave), 24.0f, 24.0f, t0 + 1u),
            shapes, 2u, t0 + 1u, hz);
        expect(left.down_target() == roundly::kWorkerInvalidShape && right.down_target() == roundly::kWorkerInvalidShape,
            "monitor pipelines keep independent pointer state");
        expect(right.valid() && right.hovered_target() == 1u,
            "Leave on one monitor does not clear another monitor's hover");
    }

    // Fast Down -> Up before any Present remains one short visible impulse.
    {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        const auto up = state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Up), 24.0f, 24.0f, t0 + ms(5)),
            shapes, 2u, t0 + ms(5), hz);
        expect(up.impulse && state.impulse_active(), "Down -> Up before Present creates one impulse");
        expect(state.press() >= roundly::MotionLocalPointerState::kMinImpulse && state.press() < 0.2f,
            "impulse is visible immediately");
        expect(state.next_deadline_qpc() == t0 + ms(5) + ms(roundly::kMotionPressReleaseDurationMs),
            "impulse has a bounded deadline");
        state.update(t0 + ms(75), hz, 120u);
        expect(state.impulse_active(), "impulse remains visible through its short release");
        state.update(t0 + ms(300), hz, 120u);
        expect(!state.impulse_active() && state.pressed_target() == roundly::kWorkerInvalidShape,
            "impulse releases without becoming a held press");
        expect(near_eq(state.press(), 0.0f) && !state.active(t0 + ms(300)),
            "impulse settles back to idle");
    }

    // Cancel and CaptureLost cancel an unrendered impulse immediately.
    for (uint32_t phase : { static_cast<uint32_t>(roundly::MotionPointerPhase::Cancel),
                            static_cast<uint32_t>(roundly::MotionPointerPhase::CaptureLost) }) {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Up), 24.0f, 24.0f, t0 + ms(2)),
            shapes, 2u, t0 + ms(2), hz);
        state.apply(pointer(phase, 24.0f, 24.0f, t0 + ms(3)), shapes, 2u, t0 + ms(3), hz);
        expect(!state.impulse_active() && near_eq(state.press(), 0.0f),
            phase == static_cast<uint32_t>(roundly::MotionPointerPhase::Cancel)
                ? "Cancel cancels the impulse" : "CaptureLost cancels the impulse");
    }

    // A future pointer generation is stored but cannot mutate the old surface.
    {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        const auto future = state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 80.0f, 24.0f, t0 + ms(10), 1u, 2u),
            shapes, 2u, t0 + ms(10), hz);
        expect(future.accepted && !future.applied && state.down_target() == roundly::kWorkerInvalidShape,
            "future generation does not change the old surface");
        expect(state.confirm_generation(1u, 2u, shapes, 2u, t0 + ms(15), hz), "new plan confirms the pending generation");
        expect(state.down_target() == 1u, "confirmed generation applies the stored pointer");
        const auto staleUp = state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Up), 80.0f, 24.0f, t0 + ms(20), 1u, 1u),
            shapes, 2u, t0 + ms(20), hz);
        expect(!staleUp.accepted && state.down_target() == 1u,
            "old Up after a new generation is rejected");
    }

    // Removing the pressed target clears the hold on the next shape update.
    {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, t0),
            shapes, 2u, t0, hz);
        roundly::RoundlyShapeRect onlyNeighbor = neighbor;
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, 24.0f, t0 + ms(10)),
            &onlyNeighbor, 1u, t0 + ms(10), hz);
        expect(state.down_target() == roundly::kWorkerInvalidShape && state.pressed_target() == roundly::kWorkerInvalidShape,
            "target removal cancels press");
    }

    // Overflow-style drain: many Moves around barriers must not lose Down or Up.
    {
        roundly::WorkerPointerState state;
        state.confirm_generation(1u, 1u, shapes, 2u, t0, hz);
        uint64_t qpc = t0;
        for (uint32_t i = 0; i < 40u; ++i) {
            state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f + static_cast<float>(i % 3), 24.0f, qpc++),
                shapes, 2u, qpc, hz);
        }
        state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, 24.0f, qpc++),
            shapes, 2u, qpc, hz);
        for (uint32_t i = 0; i < 40u; ++i) {
            state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, 24.0f, qpc++),
                shapes, 2u, qpc, hz);
        }
        const auto up = state.apply(pointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Up), 24.0f, 24.0f, qpc++),
            shapes, 2u, qpc, hz);
        expect(up.impulse && state.impulse_active(),
            "bounded FIFO drain preserves Down -> Up under overflow pressure");
    }

    // Producer-side counterexample from the pair brief: overflow at Down must yield Cancel -> Down,
    // and evicting a wake must re-arm without losing the pending FIFO.
    {
        constexpr uint32_t key = 1001u;
        roundly::MotionPointerMailbox mailbox;
        const auto phaseEvent = [&pointer, key](uint32_t phase, uint64_t qpc) {
            auto value = pointer(phase, 24.0f, 24.0f, qpc);
            value.monitorKey = key;
            return value;
        };
        for (uint32_t i = 0u; i < 33u; ++i) {
            mailbox.post(phaseEvent(i % 2u == 0u
                ? static_cast<uint32_t>(roundly::MotionPointerPhase::Down)
                : static_cast<uint32_t>(roundly::MotionPointerPhase::Up), t0 + i));
        }
        expect(mailbox.pending_count(key) == 2u && mailbox.dropped_count(key) == 1u,
            "FIFO overflow under Down keeps only guaranteed Cancel and Down");
        std::array<roundly::RoundlyMotionPointerPayload, 8u> batch{};
        expect(mailbox.take_batch(key, batch.data(), static_cast<uint32_t>(batch.size())) == 2u,
            "overflow drain returns Cancel and Down");
        expect(batch[0].phase == static_cast<uint32_t>(roundly::MotionPointerPhase::Cancel) &&
               batch[1].phase == static_cast<uint32_t>(roundly::MotionPointerPhase::Down),
            "Cancel precedes the new Down after overflow");
        expect(!mailbox.awaiting_down(key), "new Down releases the overflow await gate");

        roundly::MotionPointerMailbox wake;
        wake.post(phaseEvent(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), t0 + 100u));
        expect(wake.rearm_wake(key) && wake.pending_count(key) == 1u,
            "evicted wake re-arms without losing pending pointer phases");
    }

    // Deadline aggregation includes pointer, style, source and crossfade work without a plan.
    {
        roundly::WorkerDeadlineSet deadlines;
        expect(deadlines.nearest() == 0u, "empty deadline set is idle");
        deadlines.pointer = t0 + ms(20);
        deadlines.style = t0 + ms(40);
        deadlines.crossfade = t0 + ms(10);
        deadlines.source = t0 + ms(30);
        expect(deadlines.nearest() == t0 + ms(10), "nearest deadline wins across all sources");
        expect(roundly::motion_scheduler_timeout_ms(t0, deadlines.nearest(), true, hz) == 10u,
            "worker can wait without a motion plan");
        deadlines.clear();
        expect(deadlines.nearest() == 0u, "deadline clear returns INFINITE idle");
    }

    // Exactly one dynamic glint owner; handoff suppresses both dynamic sources.
    {
        roundly::WorkerGlintOwner owner;
        owner.update(false, false, false);
        expect(owner.external_active() && !owner.shader_enabled() && !owner.suppressed(),
            "T1 owns the external glint");
        owner.update(true, false, false);
        expect(owner.external_active() && !owner.shader_enabled() && owner.suppressed(),
            "T2 preparing suppresses dynamic glint before ownership changes");
        owner.update(true, true, true);
        expect(!owner.external_active() && !owner.shader_enabled() && owner.suppressed(),
            "ready blend allows static light but no dynamic glint");
        owner.update(true, true, false);
        expect(!owner.external_active() && owner.shader_enabled() && !owner.suppressed(),
            "settled T2 owns the shader glint");
    }

    // A settled plan must stay armed across the deferred final Present. Clearing the
    // sampler before that Present used to drop a pending Ready after a short v1.2 plan.
    {
        roundly::WorkerMotionFinalFrame finalFrame;
        roundly::MotionSampler sampler;
        roundly::RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 1u;
        header.durationMs = 160u;
        header.count = 1u;
        header.transitionId = 91u;
        header.startQpc = t0;
        roundly::RoundlyMotionPlanRecord record{};
        record.token = 1u;
        record.role = static_cast<uint32_t>(roundly::MotionRole::AppButton);
        record.action = static_cast<uint32_t>(roundly::MotionAction::Move);
        record.from = circle;
        record.to = circle;
        expect(sampler.submit(header, &record, t0, hz), "short readiness plan submits");
        const uint64_t settledQpc = t0 + ms(160);
        expect(!sampler.active(settledQpc), "short readiness plan is settled at its endpoint");
        expect(finalFrame.needed(false, sampler.has_plan(), settledQpc),
            "settled plan requests its final layout frame");
        finalFrame.arm();
        expect(finalFrame.needed(false, sampler.has_plan(), 0u),
            "final frame stays armed after the motion deadline is cleared");
        expect(finalFrame.consume_after_present(), "successful final Present consumes the armed frame");
        expect(!finalFrame.pending() && !finalFrame.needed(false, sampler.has_plan(), 0u),
            "settled plan is no longer armed after Present");
        expect(!finalFrame.consume_after_present(), "duplicate Present cannot consume the final frame twice");
    }

    // First readiness is a property of the presented frame, not of RenderFrame success alone.
    {
        const auto readySnapshot = [](uint64_t layoutRevision = 1u, uint32_t widthPx = 640u) {
            roundly::WorkerReadyFrameSnapshot snapshot{};
            snapshot.surfaceIdentity = 0x1234u;
            snapshot.layoutRevision = layoutRevision;
            snapshot.sourceGeneration = 2u;
            snapshot.wallpaperGeneration = 2u;
            snapshot.widthPx = widthPx;
            snapshot.heightPx = 48u;
            snapshot.shapeCount = 1u;
            snapshot.layoutGeometryValid = true;
            snapshot.prepPending = false;
            snapshot.hasBackdrop = true;
            snapshot.hasBlurredBackdrop = true;
            snapshot.source = roundly::WorkerFrameSource::Wallpaper;
            return snapshot;
        };

        roundly::WorkerSurfaceLifecycle delayed;
        delayed.begin(1u, 1u, 77u, t0, hz);
        expect(delayed.prepare(t0 + ms(10), hz), "matching Prepare arms first-frame readiness");
        expect(delayed.ready_deadline_qpc() == t0 + ms(510),
            "Prepare starts its own 500 ms readiness budget");
        auto pendingSnapshot = readySnapshot();
        pendingSnapshot.prepPending = true;
        expect(delayed.complete_first_frame(t0 + ms(199), hz,
                   pendingSnapshot.valid(), true) == roundly::WorkerSurfaceLifecycle::FirstFrameResult::Waiting &&
                   delayed.pending_ready(), "200 ms cold prep cannot emit Ready before the backdrop is ready");
        expect(delayed.complete_first_frame(t0 + ms(200), hz,
                   readySnapshot().valid(), true) == roundly::WorkerSurfaceLifecycle::FirstFrameResult::Ready,
            "200 ms cold prep emits Ready on the first valid presented frame");
        expect(delayed.active_transition_id() == 77u, "ready cold-start surface becomes active");

        roundly::WorkerSurfaceLifecycle timeout;
        timeout.begin(1u, 1u, 91u, t0, hz);
        timeout.prepare(t0 + ms(10), hz);
        expect(timeout.complete_first_frame(t0 + ms(600), hz,
                   readySnapshot().valid(), true) == roundly::WorkerSurfaceLifecycle::FirstFrameResult::Failed,
            "600 ms cold prep fails at the 500 ms Prepare deadline");
        expect(timeout.failed() && timeout.active_transition_id() == 0u,
            "timed-out surface never becomes active");

        roundly::WorkerSurfaceLifecycle noLayout;
        noLayout.begin(1u, 1u, 92u, t0, hz);
        noLayout.prepare(t0 + ms(10), hz);
        auto noLayoutSnapshot = readySnapshot();
        noLayoutSnapshot.layoutGeometryValid = false;
        expect(!noLayoutSnapshot.valid() && noLayout.complete_first_frame(t0 + ms(20), hz,
                   noLayoutSnapshot.valid(), true) == roundly::WorkerSurfaceLifecycle::FirstFrameResult::Waiting,
            "missing layout keeps Ready pending");
        expect(noLayout.complete_first_frame(t0 + ms(510), hz,
                   noLayoutSnapshot.valid(), true) == roundly::WorkerSurfaceLifecycle::FirstFrameResult::Failed,
            "missing layout fails at the Prepare deadline without Ready");

        roundly::WorkerSurfaceLifecycle resized;
        resized.begin(1u, 1u, 93u, t0, hz);
        resized.prepare(t0 + ms(10), hz);
        const auto oldGeometry = readySnapshot(1u, 640u);
        const auto newGeometry = readySnapshot(2u, 800u);
        expect(oldGeometry.valid() && newGeometry.valid() && !oldGeometry.same_identity(newGeometry),
            "resize changes the first-frame identity");
        expect(resized.complete_first_frame(t0 + ms(20), hz,
                   oldGeometry.same_identity(newGeometry) && newGeometry.valid(), true) ==
                   roundly::WorkerSurfaceLifecycle::FirstFrameResult::Waiting,
            "old geometry cannot complete Ready after resize");
        expect(resized.complete_first_frame(t0 + ms(30), hz,
                   newGeometry.same_identity(newGeometry) && newGeometry.valid(), true) ==
                   roundly::WorkerSurfaceLifecycle::FirstFrameResult::Ready,
            "current geometry completes Ready after resize");

        roundly::WorkerSurfaceLifecycle presentFailure;
        presentFailure.begin(1u, 1u, 94u, t0, hz);
        presentFailure.prepare(t0 + ms(10), hz);
        expect(presentFailure.complete_first_frame(t0 + ms(20), hz, true, false) ==
                   roundly::WorkerSurfaceLifecycle::FirstFrameResult::Failed &&
               presentFailure.active_transition_id() == 0u,
            "failed Present fails readiness without activating the surface");

        auto transparentSnapshot = readySnapshot();
        transparentSnapshot.source = roundly::WorkerFrameSource::Transparent;
        auto syntheticSnapshot = readySnapshot();
        syntheticSnapshot.source = roundly::WorkerFrameSource::SyntheticFallback;
        auto noBlurSnapshot = readySnapshot();
        noBlurSnapshot.hasBlurredBackdrop = false;
        auto wgcSnapshot = readySnapshot();
        wgcSnapshot.source = roundly::WorkerFrameSource::WgcWindow;
        wgcSnapshot.hasBlurredBackdrop = false;
        wgcSnapshot.hasLiveBackdrop = false;
        auto liveWgcSnapshot = wgcSnapshot;
        liveWgcSnapshot.hasLiveBackdrop = true;
        expect(!transparentSnapshot.valid() && !syntheticSnapshot.valid() && !noBlurSnapshot.valid(),
            "transparent, synthetic and incomplete pyramid sources are not Ready");
        expect(!wgcSnapshot.valid() && liveWgcSnapshot.valid(),
            "WGC Ready requires a verified live backdrop, not only a WGC source label");

        roundly::WorkerSurfaceLifecycle latePrepare;
        latePrepare.begin(1u, 1u, 95u, t0, hz);
        expect(latePrepare.prepare(t0 + ms(600), hz),
            "Prepare later than the MotionPlan timeout still starts its own readiness budget");
        expect(latePrepare.ready_deadline_qpc() == t0 + ms(1100),
            "late Prepare moves the 500 ms deadline to its own arrival time");

        roundly::WorkerSurfaceLifecycle noPrepare;
        noPrepare.begin(1u, 1u, 76u, t0, hz);
        expect(noPrepare.next_deadline_qpc() == t0 + ms(roundly::kWorkerSourceReadyTimeoutMs),
            "prepare timeout is scheduled even before SurfaceState Prepare");
        expect(noPrepare.failed() && noPrepare.active_transition_id() == 0u,
            "missing Prepare fails without activating a surface");

        roundly::WorkerSurfaceLifecycle surface;
        surface.begin(1u, 1u, 78u, t0, hz);
        surface.prepare(t0 + ms(10), hz);
        expect(surface.complete_first_frame(t0 + ms(20), hz), "first successful Present emits Ready");
        expect(!surface.complete_first_frame(t0 + ms(30), hz), "duplicate first frame does not emit Ready twice");
        expect(!surface.prepare(t0 + ms(25), hz), "duplicate Prepare after Ready does not re-arm readiness");
        expect(surface.ready_sent() && !surface.pending_ready(), "duplicate Prepare keeps the single Ready terminal");
        expect(surface.active_transition_id() == 78u, "active surface identity survives plan close");
        expect(!surface.release(79u), "stale Released cannot remove the active surface");
        expect(surface.active_transition_id() == 78u, "stale Released leaves identity intact");
        expect(surface.release(78u), "matching Released clears active identity");
        expect(surface.active_transition_id() == 0u, "Released clears only the matching surface");

        // Same-source settled generation updates skip the 150 ms blend while cold-start
        // and source-change transitions keep their full blend phase.
        roundly::WorkerSurfaceLifecycle sameSource;
        sameSource.begin(1u, 1u, 101u, t0, hz);
        sameSource.prepare(t0 + ms(10), hz);
        expect(sameSource.complete_first_frame(t0 + ms(20), hz, true, true, true) ==
                   roundly::WorkerSurfaceLifecycle::FirstFrameResult::Ready,
            "initial Idle -> Ready completes with skipBlendIfSameSource requested");
        expect(sameSource.phase() == roundly::SourceSwitchPhase::Ready &&
                   sameSource.next_deadline_qpc() != 0u,
            "initial Idle -> Ready still runs the 150 ms blend");
        sameSource.sample(t0 + ms(200), hz);
        expect(sameSource.phase() == roundly::SourceSwitchPhase::Settled,
            "initial handoff settles after its 150 ms blend");

        sameSource.begin(1u, 2u, 102u, t0 + ms(210), hz);
        sameSource.prepare(t0 + ms(215), hz);
        expect(sameSource.complete_first_frame(t0 + ms(220), hz, true, true, true) ==
                   roundly::WorkerSurfaceLifecycle::FirstFrameResult::Ready,
            "same-source settled update emits Ready");
        expect(sameSource.phase() == roundly::SourceSwitchPhase::Settled &&
                   sameSource.next_deadline_qpc() == 0u &&
                   sameSource.active_transition_id() == 102u,
            "same-source settled update transitions directly to Settled without blending");

        sameSource.begin(1u, 3u, 103u, t0 + ms(230), hz);
        sameSource.prepare(t0 + ms(235), hz);
        expect(sameSource.complete_first_frame(t0 + ms(240), hz, true, true, false) ==
                   roundly::WorkerSurfaceLifecycle::FirstFrameResult::Ready,
            "source-change update emits Ready");
        expect(sameSource.phase() == roundly::SourceSwitchPhase::Ready &&
                   sameSource.next_deadline_qpc() != 0u,
            "source-change update still runs the 150 ms blend");
    }

    // A static no-op plan is the protocol barrier for first T2 readiness. It preserves
    // every real contour and still confirms pointer generation for hover/press.
    {
        roundly::MotionSampler sampler;
        roundly::RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 2u;
        header.durationMs = 50u;
        header.count = 2u;
        header.transitionId = 80u;
        header.startQpc = t0;
        roundly::RoundlyMotionPlanRecord records[2]{};
        records[0].token = 0x4000000000000001ull;
        records[0].role = static_cast<uint32_t>(roundly::MotionRole::AppButton);
        records[0].action = static_cast<uint32_t>(roundly::MotionAction::Move);
        records[0].from = circle;
        records[0].to = circle;
        records[1].token = 0x4000000000000002ull;
        records[1].role = static_cast<uint32_t>(roundly::MotionRole::Background);
        records[1].action = static_cast<uint32_t>(roundly::MotionAction::Move);
        records[1].from = neighbor;
        records[1].to = neighbor;
        expect(sampler.submit(header, records, t0, hz), "static surface plan submits");
        expect(sampler.has_plan() && sampler.active(t0), "static plan is active for its short barrier");
        expect(!sampler.active(t0 + ms(50)), "static plan settles without geometry change");

        roundly::WorkerPointerState staticPointerState;
        roundly::RoundlyShapeRect staticShapes[2]{ circle, records[1].from };
        const auto staticPointer = [](uint32_t phase, float x, uint64_t qpc) {
            roundly::RoundlyMotionPointerPayload p{};
            p.monitorKey = 1001u;
            p.epoch = 1u;
            p.generation = 2u;
            p.phase = phase;
            p.xPx = x;
            p.yPx = 24.0f;
            p.qpc = qpc;
            return p;
        };
        expect(staticPointerState.confirm_generation(1u, 2u, staticShapes, 2u, t0, hz),
            "static plan confirms pointer generation");
        expect(staticPointerState.apply(staticPointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Move), 24.0f, t0),
            staticShapes, 2u, t0, hz).applied, "T2 static layout accepts hover pointer");
        expect(staticPointerState.apply(staticPointer(static_cast<uint32_t>(roundly::MotionPointerPhase::Down), 24.0f, t0 + ms(1)),
            staticShapes, 2u, t0 + ms(1), hz).applied, "T2 static layout accepts press pointer");
        staticPointerState.update(t0 + ms(200), hz, 120u);
        roundly::WorkerShapePointerWeights weights[2]{};
        roundly::worker_pointer_weights_for_shapes(staticPointerState, staticShapes, 2u, weights, 2u);
        expect(weights[0].hover > 0.0f && weights[0].press > 0.0f,
            "hover and press remain visible on static T2 contours");

        roundly::WorkerSurfaceLifecycle surface;
        expect(surface.begin(1u, 2u, 80u, t0, hz), "static surface switch begins");
        expect(surface.prepare(t0 + ms(1), hz), "static surface Prepare arms readiness");
        expect(surface.complete_first_frame(t0 + ms(2), hz), "static first frame emits Ready");
        expect(surface.active_transition_id() == 80u, "static Ready keeps surface identity");
    }

    // R13-06B: a static worker plan must not inherit an intermediate prior silhouette.
    // The default submit path is covered for both exact-token and unique-role carry-over.
    {
        roundly::MotionSampler sampler;
        roundly::RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 1u;
        header.durationMs = 160u;
        header.count = 1u;
        header.transitionId = 81u;
        header.startQpc = t0;
        roundly::RoundlyMotionPlanRecord prior{};
        prior.token = 1u;
        prior.role = static_cast<uint32_t>(roundly::MotionRole::AppButton);
        prior.action = static_cast<uint32_t>(roundly::MotionAction::Move);
        prior.from = circle;
        prior.to = circle;
        prior.to.y += 80.0f;
        expect(sampler.submit(header, &prior, t0, hz), "prior dynamic worker plan submits");
        const auto intermediate = sampler.sample(t0 + ms(80));
        expect(intermediate.shapes[0].shape.y > prior.from.y &&
                   intermediate.shapes[0].shape.y < prior.to.y,
            "prior worker plan has an intermediate silhouette");

        header.generation = 2u;
        header.transitionId = 82u;
        header.startQpc = t0 + ms(80);
        roundly::RoundlyMotionPlanRecord staticToken = prior;
        staticToken.from = prior.to;
        staticToken.to = prior.to;
        expect(sampler.submit(header, &staticToken, header.startQpc, hz),
            "static worker plan submits with default preferCommittedFrom=false");
        for (uint32_t offset : { 0u, 80u, 160u }) {
            const auto sample = sampler.sample(header.startQpc + ms(offset));
            expect(roundly::motion_shape_rect_equal(sample.shapes[0].shape, staticToken.to),
                "static worker plan keeps target silhouette with exact-token prior");
        }

        header.generation = 3u;
        header.transitionId = 83u;
        header.startQpc += ms(1);
        roundly::RoundlyMotionPlanRecord staticRole = staticToken;
        staticRole.token = 999u;
        staticRole.from.y += 44.0f;
        staticRole.to.y += 44.0f;
        expect(sampler.submit(header, &staticRole, header.startQpc, hz),
            "static worker plan submits with role-fallback prior");
        for (uint32_t offset : { 0u, 80u, 160u }) {
            const auto sample = sampler.sample(header.startQpc + ms(offset));
            expect(roundly::motion_shape_rect_equal(sample.shapes[0].shape, staticRole.to),
                "static worker plan keeps target silhouette with unique-role prior");
        }
    }

    // R13-06C: a static record inside a mixed plan must not defeat the same-target
    // early return. Repeating the target keeps the original moving-record clock.
    {
        roundly::MotionSampler sampler;
        roundly::RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 1u;
        header.durationMs = 160u;
        header.count = 2u;
        header.transitionId = 84u;
        header.startQpc = t0;
        roundly::RoundlyMotionPlanRecord records[2]{};
        records[0].token = 1u;
        records[0].role = static_cast<uint32_t>(roundly::MotionRole::AppButton);
        records[0].action = static_cast<uint32_t>(roundly::MotionAction::Move);
        records[0].from = circle;
        records[0].to = circle;
        records[0].to.y += 120.0f;
        records[1].token = 2u;
        records[1].role = static_cast<uint32_t>(roundly::MotionRole::SystemTray);
        records[1].action = static_cast<uint32_t>(roundly::MotionAction::Dissolve);
        records[1].from = neighbor;
        records[1].to = neighbor;
        expect(sampler.submit(header, records, t0, hz), "mixed worker plan submits");
        const auto midpoint = sampler.sample(t0 + ms(80));
        expect(midpoint.shapes[0].shape.y > records[0].from.y &&
                   midpoint.shapes[0].shape.y < records[0].to.y,
            "mixed worker plan has a moving record");

        header.generation = 2u;
        header.transitionId = 85u;
        header.startQpc = t0 + ms(80);
        expect(sampler.submit(header, records, header.startQpc, hz),
            "mixed worker plan repeats with a new transition id");
        const auto repeated = sampler.sample(t0 + ms(160));
        expect(near_eq(repeated.shapes[0].shape.y, records[0].to.y),
            "mixed same-target repeat keeps the original moving-record clock");
        expect(roundly::motion_shape_rect_equal(repeated.shapes[1].shape, neighbor),
            "mixed same-target repeat keeps the static record static");
        expect(repeated.transitionId == 85u, "mixed same-target repeat updates transition identity");
    }

    // Liquid style interpolation keeps enum/tier discrete and mixes continuous fields.
    {
        roundly::GlassMaterialParams from = roundly::make_material_ios26();
        roundly::GlassMaterialParams to = roundly::make_material_ios27();
        from.blur = 2.0f;
        to.blur = 6.0f;
        from.tintR = 0.0f;
        to.tintR = 1.0f;
        roundly::WorkerStyleTransition style;
        style.begin(from, to, t0, 160u, hz);
        const auto mid = style.sample(t0 + ms(80), hz);
        expect(mid.material == to.material && mid.preferredTier == to.preferredTier,
            "style enum and tier stay discrete");
        expect(near_eq(mid.blur, 4.0f), "Liquid blur interpolates over 160 ms");
        expect(mid.tintR > 0.72f && mid.tintR < 0.75f, "tint mixes in linear RGB");
        const auto end = style.sample(t0 + ms(160), hz);
        expect(near_eq(end.blur, to.blur) && near_eq(end.tintR, to.tintR), "style endpoint is exact");
        expect(!style.active(t0 + ms(160)), "settled style has no deadline");
        expect(style.needs_final_frame(t0 + ms(160)), "settled style requests one exact final frame");
        style.clear();

        roundly::GlassMaterialParams acrylic = roundly::make_material_acrylic();
        roundly::WorkerStyleTransition atomic;
        atomic.begin(acrylic, to, t0, 160u, hz);
        expect(!atomic.active(t0), "different material model uses atomic fallback");
        expect(near_eq(atomic.sample(t0, hz).blur, to.blur), "atomic fallback applies target style");
    }

    // Motion samples preserve real group/flags; Remove is rendered but not hit-tested.
    {
        roundly::MotionSampler sampler;
        roundly::RoundlyMotionPlanHeader header{};
        header.monitorKey = 1001u;
        header.epoch = 1u;
        header.generation = 1u;
        header.durationMs = 160u;
        header.count = 2u;
        header.transitionId = 90u;
        header.startQpc = t0;
        roundly::RoundlyMotionPlanRecord records[2]{};
        records[0].token = 1u;
        records[0].role = static_cast<uint32_t>(roundly::MotionRole::AppButton);
        records[0].action = static_cast<uint32_t>(roundly::MotionAction::Move);
        records[0].from = circle;
        records[0].to = circle;
        records[0].to.groupId = 7u;
        records[0].to.flags = (1u << 1) | (1u << 5);
        records[1].token = 2u;
        records[1].role = static_cast<uint32_t>(roundly::MotionRole::SystemTray);
        records[1].action = static_cast<uint32_t>(roundly::MotionAction::Remove);
        records[1].from = neighbor;
        records[1].to = neighbor;
        records[1].to.groupId = 9u;
        records[1].to.flags = 1u << 3;
        expect(sampler.submit(header, records, t0, hz), "motion sample submits");
        const auto sample = sampler.sample(t0 + ms(80));
        roundly::RoundlyShapeRect renderShapes[roundly::kMotionMaxPlanRecords]{};
        roundly::RoundlyShapeRect hitShapes[roundly::kMotionMaxPlanRecords]{};
        expect(roundly::worker_motion_render_shapes(sample, renderShapes, roundly::kMotionMaxPlanRecords) == 2u,
            "motion render sample keeps the removing contour until final layout");
        expect(renderShapes[0].groupId == 7u && renderShapes[0].flags == records[0].to.flags,
            "motion render sample preserves group and flags");
        expect(roundly::worker_motion_hit_shapes(sample, hitShapes, roundly::kMotionMaxPlanRecords) == 1u,
            "Remove is excluded from hit-test immediately");
        const auto finalSample = sampler.sample(t0 + ms(160));
        roundly::RoundlyShapeRect finalShapes[roundly::kMotionMaxPlanRecords]{};
        roundly::worker_motion_render_shapes(finalSample, finalShapes, roundly::kMotionMaxPlanRecords);
        expect(near_eq(finalShapes[0].x, records[0].to.x) && near_eq(finalShapes[0].w, records[0].to.w) &&
               finalShapes[0].groupId == records[0].to.groupId && finalShapes[0].flags == records[0].to.flags,
            "final motion sample matches clean target layout data");
    }

    if (failures == 0u) {
        std::printf("[worker-motion] PASS: worker interaction cases\n");
    }
    return failures;
}

} // namespace roundly::render::worker_motion_cases
