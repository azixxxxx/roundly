#include "dock_polish.h"
#include "dock_polish_ownership.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace {

using namespace roundly;
using namespace roundly::tap;

int g_failed = 0;
int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            ++g_failed;                                                                  \
            std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);                \
        }                                                                                \
    } while (0)

bool approx(float a, float b, float eps = 1e-4f) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) <= eps;
}

bool is_default(const DockPolishOutput& o) {
    return o.scale == 1.0f && o.offsetDip == 0.0f && o.delayMs == 0u && o.bounceDip == 0.0f &&
           !o.hoverApplied && !o.bounceActive && !o.bounceStarted;
}

DockPolishElement make_btn(
    uint64_t token,
    float center,
    float width = 36.0f,
    DockPolishRole role = DockPolishRole::AppButton,
    bool verified = true) {
    DockPolishElement e{};
    e.token = token;
    e.role = role;
    e.startDip = center - width * 0.5f;
    e.endDip = center + width * 0.5f;
    e.identityVerified = verified;
    return e;
}

DockPolishInput make_scene() {
    DockPolishInput in{};
    in.settings.enabled = true;
    in.edge = TaskbarEdge::Bottom;
    in.minGapDip = 0.0f;
    in.pitchDip = 40.0f;
    in.hoverActive = true;
    in.hoveredToken = 3;
    in.targetToken = 3;
    in.buttons = {
        make_btn(1, 100.0f),
        make_btn(2, 140.0f),
        make_btn(3, 180.0f),
        make_btn(4, 220.0f),
        make_btn(5, 260.0f),
    };
    return in;
}

DockPolishOutput eval_target(const DockPolishInput& in, uint64_t token) {
    DockPolishInput per = in;
    per.targetToken = token;
    return EvaluateDock(per);
}

void check_no_overlap(const DockPolishInput& in, const std::vector<DockPolishOutput>& out,
                      float minGap, float eps = 1e-3f) {
    std::vector<size_t> order(in.buttons.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const float ca = (in.buttons[a].startDip + in.buttons[a].endDip) * 0.5f;
        const float cb = (in.buttons[b].startDip + in.buttons[b].endDip) * 0.5f;
        return ca < cb;
    });
    for (size_t k = 1; k < order.size(); ++k) {
        const auto& a = in.buttons[order[k - 1]];
        const auto& b = in.buttons[order[k]];
        const float ac = (a.startDip + a.endDip) * 0.5f;
        const float bc = (b.startDip + b.endDip) * 0.5f;
        const float ah = (a.endDip - a.startDip) * 0.5f;
        const float bh = (b.endDip - b.startDip) * 0.5f;
        const float aRight = ac + ah * out[order[k - 1]].scale + out[order[k - 1]].offsetDip;
        const float bLeft = bc - bh * out[order[k]].scale + out[order[k]].offsetDip;
        CHECK(bLeft - aRight >= minGap - eps);
    }
}

// =============================================================================
// 1. Off by default, hover limits, weight radius, suppression and protected roles
// =============================================================================
void test_default_off_and_hover_limits() {
    std::printf("--- test_default_off_and_hover_limits ---\n");
    const DockPolishOutput def{};
    CHECK(approx(def.scale, 1.0f));
    CHECK(def.offsetDip == 0.0f);
    CHECK(def.delayMs == 0u);
    CHECK(def.bounceDip == 0.0f);
    CHECK(is_default(dock_polish_default_output()));

    // Off by default: no hover, stagger or bounce for any button.
    DockPolishInput off = make_scene();
    off.settings.enabled = false;
    off.settings.enhanced = true;
    off.buttons[2].isNewButton = true;
    off.buttons[2].newButtonRank = 2;
    off.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
    off.launch.launchId = 1;
    off.launch.targetToken = 3;
    off.launch.elapsedMs = 125.0;
    off.launch.allowBounce = true;
    for (const auto& b : off.buttons) {
        CHECK(is_default(eval_target(off, b.token)));
    }
    for (const auto& o : evaluate_dock_all(off)) {
        CHECK(is_default(o));
    }

    // Gaussian weight radius: exactly two pitch steps included, beyond excluded.
    const float w0 = gaussian_weight(0.0f, 40.0f);
    const float w1 = gaussian_weight(40.0f, 40.0f);
    const float w2 = gaussian_weight(80.0f, 40.0f);
    CHECK(approx(w0, 1.0f, 1e-6f));
    CHECK(approx(w1, static_cast<float>(std::exp(-0.5)), 1e-6f));
    CHECK(approx(w2, static_cast<float>(std::exp(-2.0)), 1e-6f));
    CHECK(approx(gaussian_weight(-40.0f, 40.0f), w1, 1e-6f));
    CHECK(gaussian_weight(80.01f, 40.0f) == 0.0f);
    CHECK(gaussian_weight(120.0f, 40.0f) == 0.0f);
    CHECK(gaussian_weight(10.0f, 0.0f) == 0.0f);
    CHECK(gaussian_weight(10.0f, -5.0f) == 0.0f);
    CHECK(gaussian_weight(std::numeric_limits<float>::quiet_NaN(), 40.0f) == 0.0f);
    CHECK(gaussian_weight(10.0f, std::numeric_limits<float>::infinity()) == 0.0f);

    // Normal hover: max 1.06 on hovered, additive Gaussian scaling without multiplication.
    DockPolishInput in = make_scene();
    in.buttons.push_back(make_btn(6, 340.0f)); // 160 DIP away, beyond two steps
    const DockPolishOutput center = eval_target(in, 3);
    CHECK(center.hoverApplied);
    CHECK(approx(center.scale, kDockPolishNormalMaxScale, 1e-6f));
    CHECK(center.offsetDip == 0.0f);
    CHECK(approx(center.weight, 1.0f, 1e-6f));

    const DockPolishOutput n1 = eval_target(in, 2);
    const float expectedN1 = 1.0f + (kDockPolishNormalMaxScale - 1.0f) * w1;
    CHECK(n1.hoverApplied);
    CHECK(approx(n1.scale, expectedN1, 1e-5f));
    CHECK(approx(n1.weight, w1, 1e-5f));
    CHECK(n1.offsetDip > 0.0f && n1.offsetDip <= kDockPolishMaxNeighborShiftDip + 1e-4f);

    const DockPolishOutput n2 = eval_target(in, 1);
    const float expectedN2 = 1.0f + (kDockPolishNormalMaxScale - 1.0f) * w2;
    CHECK(n2.hoverApplied);
    CHECK(approx(n2.scale, expectedN2, 1e-5f));
    CHECK(n2.offsetDip > 0.0f && n2.offsetDip <= kDockPolishMaxNeighborShiftDip + 1e-4f);

    const DockPolishOutput right1 = eval_target(in, 4);
    const DockPolishOutput right2 = eval_target(in, 5);
    CHECK(approx(right1.scale, expectedN1, 1e-5f));
    CHECK(right1.offsetDip < 0.0f && right1.offsetDip >= -kDockPolishMaxNeighborShiftDip - 1e-4f);
    CHECK(approx(right2.scale, expectedN2, 1e-5f));
    CHECK(right2.offsetDip < 0.0f && right2.offsetDip >= -kDockPolishMaxNeighborShiftDip - 1e-4f);

    const DockPolishOutput farBtn = eval_target(in, 6);
    CHECK(!farBtn.hoverApplied);
    CHECK(approx(farBtn.scale, 1.0f));
    CHECK(farBtn.offsetDip == 0.0f);
    CHECK(farBtn.weight == 0.0f);

    for (const auto& o : evaluate_dock_all(in)) {
        CHECK(o.scale >= 1.0f && o.scale <= kDockPolishNormalMaxScale + 1e-5f);
        CHECK(std::fabs(o.offsetDip) <= kDockPolishMaxNeighborShiftDip + 1e-4f);
    }

    // Enhanced hover: separate option, max 1.08, never multiplied above 1.08.
    in.settings.enhanced = true;
    const DockPolishOutput enhCenter = eval_target(in, 3);
    CHECK(approx(enhCenter.scale, kDockPolishEnhancedMaxScale, 1e-6f));
    const float enhN1 = 1.0f + (kDockPolishEnhancedMaxScale - 1.0f) * w1;
    CHECK(approx(eval_target(in, 2).scale, enhN1, 1e-5f));
    for (const auto& o : evaluate_dock_all(in)) {
        CHECK(o.scale >= 1.0f && o.scale <= kDockPolishEnhancedMaxScale + 1e-5f);
    }
    in.settings.enhanced = false;

    // Protected roles never receive hover, shift or bounce; protected hover disables hover.
    const DockPolishRole protectedRoles[] = {
        DockPolishRole::Start, DockPolishRole::Search, DockPolishRole::TaskbarFrame,
        DockPolishRole::Clock, DockPolishRole::SystemTray, DockPolishRole::RunningIndicator,
        DockPolishRole::Badge, DockPolishRole::Other,
    };
    for (DockPolishRole role : protectedRoles) {
        DockPolishInput p = make_scene();
        p.buttons[2].role = role; // target 3 protected
        CHECK(is_default(eval_target(p, 3)));
        p = make_scene();
        p.buttons[2].role = role; // hovered 3 protected
        for (const auto& b : p.buttons) {
            const auto o = eval_target(p, b.token);
            CHECK(approx(o.scale, 1.0f));
            CHECK(o.offsetDip == 0.0f);
            CHECK(!o.hoverApplied);
        }
        p = make_scene();
        p.buttons[2].role = role;
        p.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
        p.launch.launchId = 4;
        p.launch.targetToken = 3;
        p.launch.elapsedMs = 125.0;
        p.launch.allowBounce = true;
        CHECK(is_default(eval_target(p, 3)));
    }

    // Unverified identity and foreign RenderTransform disable effects.
    DockPolishInput unverified = make_scene();
    unverified.buttons[2].identityVerified = false;
    CHECK(approx(eval_target(unverified, 3).scale, 1.0f));
    CHECK(!eval_target(unverified, 3).hoverApplied);
    CHECK(is_default(eval_target(unverified, 2))); // hovered unverified disables cluster

    DockPolishInput foreign = make_scene();
    foreign.buttons[2].foreignTransform = true;
    CHECK(approx(eval_target(foreign, 3).scale, 1.0f));
    CHECK(is_default(eval_target(foreign, 2)));

    DockPolishInput foreignTarget = make_scene();
    foreignTarget.buttons[3].foreignTransform = true;
    CHECK(is_default(eval_target(foreignTarget, 4)));
    CHECK(eval_target(foreignTarget, 3).hoverApplied); // hovered still works

    // Every suppression flag zeroes all effects, including new-button delay and bounce.
    const DockPolishSuppress suppressions[] = {
        DockPolishSuppress::SystemMotionOff,
        DockPolishSuppress::HighContrast,
        DockPolishSuppress::BatterySaver,
        DockPolishSuppress::FullscreenOcclusion,
        DockPolishSuppress::Drag,
        DockPolishSuppress::Overflow,
        DockPolishSuppress::TightSpace,
        DockPolishSuppress::Touch,
        DockPolishSuppress::KeyboardNav,
        DockPolishSuppress::ForeignTransform,
        DockPolishSuppress::UnknownProfile,
        DockPolishSuppress::PrimaryBinding,
        DockPolishSuppress::Reorder,
        DockPolishSuppress::DpiChanged,
        DockPolishSuppress::WakeFromSleep,
    };
    for (DockPolishSuppress s : suppressions) {
        DockPolishInput p = make_scene();
        p.suppress = s;
        p.buttons[2].isNewButton = true;
        p.buttons[2].newButtonRank = 3;
        p.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
        p.launch.launchId = 5;
        p.launch.targetToken = 3;
        p.launch.elapsedMs = 125.0;
        p.launch.allowBounce = true;
        CHECK(is_default(eval_target(p, 3)));
        CHECK(is_default(eval_target(p, 2)));
        CHECK(has_dock_polish_suppress(s | DockPolishSuppress::Touch, s));
        CHECK(((s | DockPolishSuppress::Touch) & DockPolishSuppress::Touch) ==
              DockPolishSuppress::Touch);
    }
}

// =============================================================================
// 2. Neighbor shift bounds, free space and invalid geometry
// =============================================================================
void test_neighbor_shift_and_free_space() {
    std::printf("--- test_neighbor_shift_and_free_space ---\n");
    const float w1 = static_cast<float>(std::exp(-0.5));
    const float scale1 = 1.0f + (kDockPolishNormalMaxScale - 1.0f) * w1;

    // 4 DIP gaps: desired shift fits and no interval overlap occurs.
    DockPolishInput in = make_scene();
    auto out = evaluate_dock_all(in);
    check_no_overlap(in, out, 0.0f);
    const float desired1 = kDockPolishMaxNeighborShiftDip * w1;
    CHECK(approx(out[1].offsetDip, desired1, 1e-4f)); // token 2 at 140 shifts +x
    CHECK(approx(out[3].offsetDip, -desired1, 1e-4f)); // token 4 at 220 shifts -x

    // Tight gap 2 DIP: neighbor 2 cannot use full 2 DIP and clamps to free space.
    DockPolishInput tight = make_scene();
    tight.buttons = {
        make_btn(1, 100.0f, 38.0f), make_btn(2, 140.0f, 38.0f), make_btn(3, 180.0f, 38.0f),
        make_btn(4, 220.0f, 38.0f), make_btn(5, 260.0f, 38.0f),
    };
    tight.pitchDip = 40.0f;
    tight.minGapDip = 0.0f;
    const auto tightOut = evaluate_dock_all(tight);
    check_no_overlap(tight, tightOut, 0.0f);
    const float hoveredLeft = 180.0f - 19.0f * kDockPolishNormalMaxScale;
    const float neighbor2Right = 140.0f + 19.0f * scale1;
    const float freeFor2 = hoveredLeft - neighbor2Right;
    CHECK(freeFor2 > 0.0f && freeFor2 < desired1);
    CHECK(approx(tightOut[1].offsetDip, freeFor2, 1e-4f));
    CHECK(tightOut[1].offsetDip >= 0.0f &&
          tightOut[1].offsetDip <= kDockPolishMaxNeighborShiftDip + 1e-4f);

    // Tight gap 0: negative free space clamps to zero shift, scale remains bounded.
    DockPolishInput zeroGap = make_scene();
    zeroGap.buttons = {
        make_btn(1, 100.0f, 38.0f), make_btn(2, 138.0f, 38.0f), make_btn(3, 176.0f, 38.0f),
        make_btn(4, 214.0f, 38.0f), make_btn(5, 252.0f, 38.0f),
    };
    zeroGap.pitchDip = 38.0f;
    const auto zeroOut = evaluate_dock_all(zeroGap);
    CHECK(zeroOut[1].offsetDip == 0.0f);
    CHECK(zeroOut[3].offsetDip == 0.0f);
    CHECK(approx(zeroOut[2].scale, kDockPolishNormalMaxScale, 1e-5f));

    // minGap reduces available space; large minGap yields zero shift.
    DockPolishInput gap = tight;
    gap.minGapDip = 0.1f;
    const float clamped = (std::max)(0.0f, freeFor2 - 0.1f);
    CHECK(approx(eval_target(gap, 2).offsetDip, clamped, 1e-4f));
    gap.minGapDip = 1.0f;
    CHECK(eval_target(gap, 2).offsetDip == 0.0f);

    // Panel bounds: magnified hovered button must stay inside the panel.
    DockPolishInput panel = make_scene();
    panel.hasPanelBounds = true;
    panel.panelStartDip = 10.0f;
    panel.panelEndDip = 350.0f;
    CHECK(eval_target(panel, 3).hoverApplied);
    panel.panelEndDip = 190.0f; // 180 + 18*1.06 = 199.08 > 190
    CHECK(!eval_target(panel, 3).hoverApplied);
    CHECK(approx(eval_target(panel, 3).scale, 1.0f));
    panel.panelEndDip = 350.0f;
    panel.panelStartDip = 170.0f; // 180 - 19.08 = 160.92 < 170
    CHECK(!eval_target(panel, 3).hoverApplied);

    // Invalid geometry and ambiguous tokens return default hover output.
    DockPolishInput bad = make_scene();
    bad.pitchDip = 0.0f;
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.pitchDip = std::numeric_limits<float>::quiet_NaN();
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.minGapDip = -1.0f;
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.hasPanelBounds = true;
    bad.panelStartDip = 100.0f;
    bad.panelEndDip = 100.0f;
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.buttons[1].token = 3; // duplicate token
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.buttons[1].startDip = std::numeric_limits<float>::quiet_NaN();
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.buttons[1].endDip = bad.buttons[1].startDip;
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.buttons[1].token = 0;
    CHECK(!eval_target(bad, 3).hoverApplied);
    bad = make_scene();
    bad.targetToken = 0;
    CHECK(is_default(EvaluateDock(bad)));
    bad = make_scene();
    bad.targetToken = 999;
    CHECK(is_default(EvaluateDock(bad)));
}

// =============================================================================
// 3. Stagger delay, caps, exclusions and RTL reading order
// =============================================================================
void test_stagger_and_rtl_order() {
    std::printf("--- test_stagger_and_rtl_order ---\n");
    DockPolishSettings s{};
    s.enabled = true;
    CHECK(evaluate_stagger_delay(s, true, 0, DockPolishSuppress::None) == 0u);
    CHECK(evaluate_stagger_delay(s, true, 1, DockPolishSuppress::None) == 20u);
    CHECK(evaluate_stagger_delay(s, true, 2, DockPolishSuppress::None) == 40u);
    CHECK(evaluate_stagger_delay(s, true, 3, DockPolishSuppress::None) == 60u);
    CHECK(evaluate_stagger_delay(s, true, 4, DockPolishSuppress::None) == 72u);
    CHECK(evaluate_stagger_delay(s, true, 100, DockPolishSuppress::None) == 72u);
    CHECK(evaluate_stagger_delay(s, true, -1, DockPolishSuppress::None) == 0u);
    CHECK(evaluate_stagger_delay(s, false, 2, DockPolishSuppress::None) == 0u);

    s.enabled = false;
    CHECK(evaluate_stagger_delay(s, true, 2, DockPolishSuppress::None) == 0u);
    s.enabled = true;
    const DockPolishSuppress excluded[] = {
        DockPolishSuppress::PrimaryBinding, DockPolishSuppress::Reorder,
        DockPolishSuppress::DpiChanged, DockPolishSuppress::WakeFromSleep,
        DockPolishSuppress::Touch, DockPolishSuppress::KeyboardNav,
        DockPolishSuppress::Drag, DockPolishSuppress::Overflow,
        DockPolishSuppress::TightSpace, DockPolishSuppress::SystemMotionOff,
        DockPolishSuppress::HighContrast, DockPolishSuppress::BatterySaver,
        DockPolishSuppress::FullscreenOcclusion, DockPolishSuppress::ForeignTransform,
        DockPolishSuppress::UnknownProfile,
    };
    for (DockPolishSuppress e : excluded) {
        CHECK(evaluate_stagger_delay(s, true, 3, e) == 0u);
    }

    // Per-button step clamps into [18, 24]; total caps at 72 ms.
    s.staggerPerButtonMs = 1u;
    CHECK(evaluate_stagger_delay(s, true, 1, DockPolishSuppress::None) == 18u);
    CHECK(evaluate_stagger_delay(s, true, 4, DockPolishSuppress::None) == 72u);
    s.staggerPerButtonMs = 100u;
    CHECK(evaluate_stagger_delay(s, true, 1, DockPolishSuppress::None) == 24u);
    CHECK(evaluate_stagger_delay(s, true, 2, DockPolishSuppress::None) == 48u);
    CHECK(evaluate_stagger_delay(s, true, 3, DockPolishSuppress::None) == 72u);
    for (uint32_t per = 0u; per <= 100u; ++per) {
        s.staggerPerButtonMs = per;
        uint32_t clampedPer = per;
        if (clampedPer < kDockPolishMinStaggerMs) clampedPer = kDockPolishMinStaggerMs;
        if (clampedPer > kDockPolishMaxStaggerMs) clampedPer = kDockPolishMaxStaggerMs;
        for (int32_t rank = 0; rank <= 20; ++rank) {
            const uint32_t d = evaluate_stagger_delay(s, true, rank, DockPolishSuppress::None);
            CHECK(d <= kDockPolishMaxTotalStaggerMs);
            const uint64_t expectedRaw =
                static_cast<uint64_t>(static_cast<uint32_t>(rank)) * clampedPer;
            const uint32_t expected = static_cast<uint32_t>(
                (std::min)(expectedRaw, static_cast<uint64_t>(kDockPolishMaxTotalStaggerMs)));
            CHECK(d == expected);
        }
    }
    s.staggerPerButtonMs = kDockPolishDefaultStaggerMs;

    // RTL assigns reading-order ranks from right to left.
    std::vector<DockPolishElement> buttons = {
        make_btn(1, 100.0f), make_btn(2, 140.0f), make_btn(3, 180.0f),
    };
    for (auto& b : buttons) b.isNewButton = true;
    const auto ltr = assign_stagger_ranks(buttons, false);
    const auto rtl = assign_stagger_ranks(buttons, true);
    CHECK(ltr.size() == 3u && rtl.size() == 3u);
    CHECK(ltr[0].first == 1u && ltr[0].second == 0);
    CHECK(ltr[1].first == 2u && ltr[1].second == 1);
    CHECK(ltr[2].first == 3u && ltr[2].second == 2);
    CHECK(rtl[0].first == 3u && rtl[0].second == 0);
    CHECK(rtl[1].first == 2u && rtl[1].second == 1);
    CHECK(rtl[2].first == 1u && rtl[2].second == 2);

    std::vector<DockPolishElement> rtlButtons = buttons;
    apply_stagger_ranks(rtlButtons, true);
    DockPolishInput in = make_scene();
    in.isRtl = true;
    in.hoverActive = false;
    in.buttons = rtlButtons;
    CHECK(eval_target(in, 3).delayMs == 0u);
    CHECK(eval_target(in, 2).delayMs == 20u);
    CHECK(eval_target(in, 1).delayMs == 40u);

    // Delay works without hover and stays zero for existing buttons.
    DockPolishInput plain = make_scene();
    plain.hoverActive = false;
    plain.buttons[3].isNewButton = true;
    plain.buttons[3].newButtonRank = 2;
    const auto o = eval_target(plain, 4);
    CHECK(o.delayMs == 40u);
    CHECK(approx(o.scale, 1.0f));
    CHECK(o.offsetDip == 0.0f);
    CHECK(eval_target(plain, 3).delayMs == 0u);
}

// =============================================================================
// 4. Launch bounce evidence, envelope, clamps, RTL sign and edges
// =============================================================================
void test_bounce_evidence_and_envelope() {
    std::printf("--- test_bounce_evidence_and_envelope ---\n");
    DockPolishInput in = make_scene();
    in.hoverActive = false;
    in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
    in.launch.launchId = 7;
    in.launch.targetToken = 3;
    in.launch.elapsedMs = 125.0;
    in.launch.allowBounce = true;

    in.edge = TaskbarEdge::Left;
    CHECK(approx(eval_target(in, 3).bounceDip, 2.5f, 1e-3f));
    CHECK(eval_target(in, 3).bounceActive);
    in.edge = TaskbarEdge::Right;
    CHECK(approx(eval_target(in, 3).bounceDip, -2.5f, 1e-3f));
    in.edge = TaskbarEdge::Top;
    CHECK(approx(eval_target(in, 3).bounceDip, 2.5f, 1e-3f));
    in.edge = TaskbarEdge::Bottom;
    CHECK(approx(eval_target(in, 3).bounceDip, -2.5f, 1e-3f));
    in.isRtl = true;
    CHECK(approx(eval_target(in, 3).bounceDip, -2.5f, 1e-3f)); // RTL does not flip inward
    in.isRtl = false;

    // Envelope: zero at start/end, active inside, zero after duration.
    in.edge = TaskbarEdge::Left;
    in.launch.elapsedMs = 0.0;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    CHECK(eval_target(in, 3).bounceActive);
    in.launch.elapsedMs = 249.9;
    CHECK(eval_target(in, 3).bounceDip > 0.0f && eval_target(in, 3).bounceDip < 0.1f);
    in.launch.elapsedMs = 250.0;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    CHECK(!eval_target(in, 3).bounceActive);
    in.launch.elapsedMs = 300.0;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    in.launch.elapsedMs = -1.0;
    CHECK(eval_target(in, 3).bounceDip == 0.0f && !eval_target(in, 3).bounceActive);
    in.launch.elapsedMs = std::numeric_limits<double>::quiet_NaN();
    CHECK(eval_target(in, 3).bounceDip == 0.0f && !eval_target(in, 3).bounceActive);

    // Amplitude clamp [2, 3] DIP.
    in.launch.elapsedMs = 125.0;
    in.settings.bounceAmplitudeDip = 10.0f;
    CHECK(approx(eval_target(in, 3).bounceDip, kDockPolishMaxBounceDip, 1e-4f));
    in.settings.bounceAmplitudeDip = 0.0f;
    CHECK(approx(eval_target(in, 3).bounceDip, kDockPolishMinBounceDip, 1e-4f));
    in.settings.bounceAmplitudeDip = std::numeric_limits<float>::quiet_NaN();
    CHECK(approx(eval_target(in, 3).bounceDip, 2.5f, 1e-4f));
    in.settings.bounceAmplitudeDip = 2.5f;

    // Duration clamp [220, 280] ms.
    in.settings.bounceDurationMs = 1u;
    in.launch.elapsedMs = 219.9;
    CHECK(eval_target(in, 3).bounceDip > 0.0f);
    in.launch.elapsedMs = 220.0;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    in.settings.bounceDurationMs = 10000u;
    in.launch.elapsedMs = 279.9;
    CHECK(eval_target(in, 3).bounceDip > 0.0f);
    in.launch.elapsedMs = 280.0;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    in.settings.bounceDurationMs = 250u;
    in.launch.elapsedMs = 125.0;

    // Insufficient evidence kinds never bounce even with allowBounce granted.
    const DockPolishLaunchKind insufficient[] = {
        DockPolishLaunchKind::None,
        DockPolishLaunchKind::PointerPressed,
        DockPolishLaunchKind::PinnedWindowRestore,
        DockPolishLaunchKind::RepeaterMutation,
        DockPolishLaunchKind::TouchPress,
        DockPolishLaunchKind::KeyboardInvoke,
    };
    for (DockPolishLaunchKind kind : insufficient) {
        in.launch.kind = kind;
        const auto o = eval_target(in, 3);
        CHECK(o.bounceDip == 0.0f);
        CHECK(!o.bounceActive);
    }

    // Confirmed launch still requires allowBounce, matching token, nonzero id and valid edge.
    in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
    in.launch.allowBounce = false;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    in.launch.allowBounce = true;
    in.launch.targetToken = 4;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    in.launch.targetToken = 3;
    in.launch.launchId = 0;
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    in.launch.launchId = 7;
    in.edge = static_cast<TaskbarEdge>(99u);
    CHECK(eval_target(in, 3).bounceDip == 0.0f);
    in.edge = TaskbarEdge::Left;

    // Suppression zeroes bounce.
    const DockPolishSuppress suppressions[] = {
        DockPolishSuppress::SystemMotionOff, DockPolishSuppress::HighContrast,
        DockPolishSuppress::BatterySaver, DockPolishSuppress::FullscreenOcclusion,
        DockPolishSuppress::Drag, DockPolishSuppress::Overflow, DockPolishSuppress::TightSpace,
        DockPolishSuppress::Touch, DockPolishSuppress::KeyboardNav,
        DockPolishSuppress::ForeignTransform, DockPolishSuppress::UnknownProfile,
        DockPolishSuppress::PrimaryBinding, DockPolishSuppress::Reorder,
        DockPolishSuppress::DpiChanged, DockPolishSuppress::WakeFromSleep,
    };
    for (DockPolishSuppress s : suppressions) {
        DockPolishInput p = in;
        p.suppress = s;
        CHECK(is_default(eval_target(p, 3)));
    }
}

// =============================================================================
// 5. Controller one-shot bounce, reorder/touch/restore negatives, clock safety
// =============================================================================
void test_controller_one_shot_and_suppression() {
    std::printf("--- test_controller_one_shot_and_suppression ---\n");
    DockPolishController ctrl;

    auto launch_in = [](uint64_t id, uint64_t target, DockPolishLaunchKind kind,
                        bool allow) {
        DockPolishInput in = make_scene();
        in.hoverActive = false;
        in.targetToken = target;
        in.edge = TaskbarEdge::Left;
        in.launch.kind = kind;
        in.launch.launchId = id;
        in.launch.targetToken = target;
        in.launch.allowBounce = allow;
        return in;
    };

    DockPolishInput in = launch_in(10, 3, DockPolishLaunchKind::ConfirmedShellLaunch, true);
    DockPolishOutput o = ctrl.evaluate(in, 1000.0);
    CHECK(o.bounceStarted);
    CHECK(o.bounceActive);
    CHECK(o.bounceDip == 0.0f);
    CHECK(ctrl.bounce_active());
    CHECK(ctrl.last_started_launch_id() == 10u);

    o = ctrl.evaluate(in, 1000.0); // same launch id, same frame
    CHECK(!o.bounceStarted);
    CHECK(o.bounceActive);
    CHECK(o.bounceDip == 0.0f);

    o = ctrl.evaluate(in, 1125.0); // same launch id, mid bounce
    CHECK(!o.bounceStarted);
    CHECK(o.bounceActive);
    CHECK(approx(o.bounceDip, 2.5f, 1e-3f));

    o = ctrl.evaluate(in, 1250.0); // completed
    CHECK(!o.bounceStarted);
    CHECK(!o.bounceActive);
    CHECK(o.bounceDip == 0.0f);
    CHECK(!ctrl.bounce_active());

    o = ctrl.evaluate(in, 1260.0); // replay of completed id never restarts
    CHECK(!o.bounceStarted);
    CHECK(o.bounceDip == 0.0f);

    in = launch_in(11, 3, DockPolishLaunchKind::ConfirmedShellLaunch, true);
    o = ctrl.evaluate(in, 2000.0);
    CHECK(o.bounceStarted && o.bounceActive);

    // Reorder suppression cancels active bounce and consumes the launch id.
    DockPolishInput suppressed = in;
    suppressed.suppress = DockPolishSuppress::Reorder;
    o = ctrl.evaluate(suppressed, 2050.0);
    CHECK(is_default(o));
    CHECK(!ctrl.bounce_active());
    o = ctrl.evaluate(in, 2060.0);
    CHECK(!o.bounceStarted);
    CHECK(o.bounceDip == 0.0f);

    // Disabled switch during a launch consumes it; enabling later does not replay it.
    DockPolishInput off = launch_in(12, 3, DockPolishLaunchKind::ConfirmedShellLaunch, true);
    off.settings.enabled = false;
    CHECK(is_default(ctrl.evaluate(off, 3000.0)));
    off.settings.enabled = true;
    o = ctrl.evaluate(off, 3100.0);
    CHECK(!o.bounceStarted);
    CHECK(o.bounceDip == 0.0f);

    // Negative evidence kinds never start a bounce, even with allowBounce.
    const DockPolishLaunchKind negativeKinds[] = {
        DockPolishLaunchKind::PointerPressed,
        DockPolishLaunchKind::PinnedWindowRestore,
        DockPolishLaunchKind::RepeaterMutation,
        DockPolishLaunchKind::TouchPress,
        DockPolishLaunchKind::KeyboardInvoke,
    };
    uint64_t negId = 13;
    for (DockPolishLaunchKind kind : negativeKinds) {
        DockPolishInput neg = launch_in(negId++, 3, kind, true);
        const double t = 4000.0 + static_cast<double>(negId) * 10.0;
        o = ctrl.evaluate(neg, t);
        CHECK(!o.bounceStarted);
        CHECK(o.bounceDip == 0.0f);
        o = ctrl.evaluate(neg, t + 125.0);
        CHECK(!o.bounceStarted);
        CHECK(o.bounceDip == 0.0f);
    }

    // Launch targeting another button does not leak into this target's bounce.
    DockPolishInput other = launch_in(20, 4, DockPolishLaunchKind::ConfirmedShellLaunch, true);
    other.targetToken = 3; // evaluating button 3 while launch targets button 4
    o = ctrl.evaluate(other, 4500.0);
    CHECK(!o.bounceStarted);
    CHECK(o.bounceDip == 0.0f);

    // Clock moving backwards cancels the active bounce without restarting it.
    in = launch_in(21, 3, DockPolishLaunchKind::ConfirmedShellLaunch, true);
    o = ctrl.evaluate(in, 5000.0);
    CHECK(o.bounceStarted);
    o = ctrl.evaluate(in, 4999.0);
    CHECK(!o.bounceStarted);
    CHECK(o.bounceDip == 0.0f);
    CHECK(!ctrl.bounce_active());
    o = ctrl.evaluate(in, 5100.0);
    CHECK(!o.bounceStarted);
    CHECK(o.bounceDip == 0.0f);

    // Older launch id is ignored; non-finite time disables and cancels.
    DockPolishInput stale = launch_in(5, 3, DockPolishLaunchKind::ConfirmedShellLaunch, true);
    CHECK(!ctrl.evaluate(stale, 5200.0).bounceStarted);
    in = launch_in(22, 3, DockPolishLaunchKind::ConfirmedShellLaunch, true);
    CHECK(ctrl.evaluate(in, 6000.0).bounceStarted);
    o = ctrl.evaluate(in, std::numeric_limits<double>::quiet_NaN());
    CHECK(is_default(o));
    CHECK(!ctrl.bounce_active());
}

// =============================================================================
// 6. Thirty positive synthetic launches = 30 single reactions; negatives = 0
// =============================================================================
void test_thirty_positive_thirty_negative() {
    std::printf("--- test_thirty_positive_thirty_negative ---\n");
    DockPolishController ctrl;
    int positiveStarted = 0;
    for (int i = 0; i < 30; ++i) {
        DockPolishInput in = make_scene();
        in.settings.enhanced = (i % 2 == 0);
        in.isRtl = (i % 3 == 0);
        in.edge = static_cast<TaskbarEdge>(i % 4);
        in.hoverActive = false;
        const uint64_t target = 1u + static_cast<uint64_t>(i % 5);
        const uint64_t id = 100u + static_cast<uint64_t>(i);
        in.targetToken = target;
        in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
        in.launch.launchId = id;
        in.launch.targetToken = target;
        in.launch.allowBounce = true;
        const double t = 10000.0 + static_cast<double>(i) * 1000.0;

        DockPolishOutput o = ctrl.evaluate(in, t);
        CHECK(o.bounceStarted);
        CHECK(o.bounceActive);
        if (o.bounceStarted) {
            ++positiveStarted;
        }
        // Repeated evaluation of the same launch must not create a second reaction.
        o = ctrl.evaluate(in, t);
        CHECK(!o.bounceStarted);
        CHECK(o.bounceActive);
        // Mid-bounce sample: magnitude in [2, 3] DIP, sign follows inward edge.
        o = ctrl.evaluate(in, t + 125.0);
        CHECK(!o.bounceStarted);
        CHECK(o.bounceActive);
        CHECK(std::fabs(o.bounceDip) >= kDockPolishMinBounceDip - 1e-3f);
        CHECK(std::fabs(o.bounceDip) <= kDockPolishMaxBounceDip + 1e-3f);
        const float sign = dock_polish_inward_sign(in.edge);
        CHECK(o.bounceDip * sign > 0.0f);
        // Completed within default 250 ms.
        o = ctrl.evaluate(in, t + 250.0);
        CHECK(!o.bounceStarted);
        CHECK(!o.bounceActive);
        CHECK(o.bounceDip == 0.0f);
    }
    CHECK(positiveStarted == 30);

    int negativeStarted = 0;
    int negativeNonZeroBounce = 0;
    for (int i = 0; i < 30; ++i) {
        DockPolishInput in = make_scene();
        const uint64_t id = 1000u + static_cast<uint64_t>(i);
        const double t = 100000.0 + static_cast<double>(i) * 1000.0;
        const int variant = i % 10;
        if (variant <= 4) {
            const DockPolishLaunchKind kinds[] = {
                DockPolishLaunchKind::PointerPressed,
                DockPolishLaunchKind::PinnedWindowRestore,
                DockPolishLaunchKind::RepeaterMutation,
                DockPolishLaunchKind::TouchPress,
                DockPolishLaunchKind::KeyboardInvoke,
            };
            in.launch.kind = kinds[variant];
            in.launch.allowBounce = true;
        } else if (variant == 5) {
            in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
            in.launch.allowBounce = true;
            in.suppress = DockPolishSuppress::Reorder;
        } else if (variant == 6) {
            in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
            in.launch.allowBounce = true;
            in.suppress = DockPolishSuppress::Touch;
        } else if (variant == 7) {
            in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
            in.launch.allowBounce = true;
            in.suppress = DockPolishSuppress::KeyboardNav;
        } else if (variant == 8) {
            in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
            in.launch.allowBounce = true;
            in.settings.enabled = false;
        } else {
            in.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
            in.launch.allowBounce = true;
            in.buttons[2].role = DockPolishRole::Clock;
        }
        in.targetToken = 3;
        in.launch.launchId = id;
        in.launch.targetToken = 3;
        in.hoverActive = false;

        for (double dt : { 0.0, 125.0, 250.0 }) {
            const DockPolishOutput o = ctrl.evaluate(in, t + dt);
            if (o.bounceStarted) {
                ++negativeStarted;
            }
            if (o.bounceDip != 0.0f) {
                ++negativeNonZeroBounce;
            }
            CHECK(!o.bounceStarted);
            CHECK(o.bounceDip == 0.0f);
        }
    }
    CHECK(negativeStarted == 0);
    CHECK(negativeNonZeroBounce == 0);

    // Thirty evaluations with the switch off produce zero effects.
    int offEffects = 0;
    for (int i = 0; i < 30; ++i) {
        DockPolishInput in = make_scene();
        in.settings.enabled = false;
        in.buttons[2].isNewButton = true;
        in.buttons[2].newButtonRank = 2;
        in.targetToken = 1u + static_cast<uint64_t>(i % 5);
        const DockPolishOutput o = EvaluateDock(in);
        if (!is_default(o)) {
            ++offEffects;
        }
    }
    CHECK(offEffects == 0);
}

// =============================================================================
// 7. RTL shift parity, focus/keyboard suppression and static no-write behavior
// =============================================================================
void test_rtl_focus_and_protected() {
    std::printf("--- test_rtl_focus_and_protected ---\n");
    DockPolishInput ltr = make_scene();
    DockPolishInput rtl = ltr;
    rtl.isRtl = true;
    for (uint64_t token = 1; token <= 5; ++token) {
        const auto a = eval_target(ltr, token);
        const auto b = eval_target(rtl, token);
        CHECK(approx(a.scale, b.scale, 1e-6f));
        CHECK(approx(a.offsetDip, b.offsetDip, 1e-6f));
    }
    // Physical shift remains toward the hovered center in both directions.
    CHECK(eval_target(rtl, 2).offsetDip > 0.0f);
    CHECK(eval_target(rtl, 4).offsetDip < 0.0f);

    // Keyboard navigation suppression keeps static focus untouched: no proposals at all.
    DockPolishController ctrl;
    DockPolishInput focus = make_scene();
    focus.suppress = DockPolishSuppress::KeyboardNav;
    focus.buttons[2].isNewButton = true;
    focus.buttons[2].newButtonRank = 2;
    focus.launch.kind = DockPolishLaunchKind::ConfirmedShellLaunch;
    focus.launch.launchId = 77;
    focus.launch.targetToken = 3;
    focus.launch.allowBounce = true;
    for (int i = 0; i < 30; ++i) {
        const DockPolishOutput o = ctrl.evaluate(focus, 1000.0 + static_cast<double>(i) * 10.0);
        CHECK(is_default(o));
    }
    CHECK(ctrl.last_seen_launch_id() == 77u);
    CHECK(!ctrl.bounce_active());

    // Lifting keyboard suppression does not replay the consumed launch; hover still works.
    focus.suppress = DockPolishSuppress::None;
    const DockPolishOutput after = ctrl.evaluate(focus, 2000.0);
    CHECK(!after.bounceStarted);
    CHECK(after.bounceDip == 0.0f);
    CHECK(after.hoverApplied);
    CHECK(approx(after.scale, kDockPolishNormalMaxScale, 1e-5f));

    // All outputs remain finite across the synthetic matrix.
    for (int i = 0; i < 100; ++i) {
        DockPolishInput in = make_scene();
        in.settings.enhanced = (i % 2 == 0);
        in.isRtl = (i % 3 == 0);
        in.edge = static_cast<TaskbarEdge>(i % 4);
        in.buttons[2].isNewButton = true;
        in.buttons[2].newButtonRank = i % 5;
        in.hoveredToken = 1u + static_cast<uint64_t>(i % 5);
        for (const auto& b : in.buttons) {
            const auto o = eval_target(in, b.token);
            CHECK(std::isfinite(o.scale));
            CHECK(std::isfinite(o.offsetDip));
            CHECK(std::isfinite(o.bounceDip));
            CHECK(o.scale >= 1.0f && o.scale <= kDockPolishEnhancedMaxScale + 1e-5f);
            CHECK(std::fabs(o.offsetDip) <= kDockPolishMaxNeighborShiftDip + 1e-4f);
            CHECK(o.delayMs <= kDockPolishMaxTotalStaggerMs);
        }
    }
}

// =============================================================================
// 8. Ownership journal and rollback via A's journal only while still owned
// =============================================================================
struct MockPropertyPort final : IDockPolishPropertyPort {
    struct Slot {
        float current = 0.0f;
        float original = 0.0f;
        bool captured = false;
    };
    struct Op {
        char kind; // 'W' direct write, 'J' restore through A's journal
        uint64_t handle;
        DockPolishProperty property;
        float value;
    };

    std::map<std::pair<uint64_t, uint32_t>, Slot> slots;
    std::vector<Op> ops;
    bool failRead = false;
    bool failWrite = false;
    bool failRestore = false;
    int readCount = 0;
    int writeCount = 0;
    int restoreCount = 0;

    static float default_value(DockPolishProperty p) {
        return (p == DockPolishProperty::Scale) ? 1.0f : 0.0f;
    }

    Slot& ensure(uint64_t handle, DockPolishProperty p) {
        const auto key = std::make_pair(handle, static_cast<uint32_t>(p));
        auto it = slots.find(key);
        if (it == slots.end()) {
            Slot s{};
            s.current = default_value(p);
            s.original = default_value(p);
            it = slots.emplace(key, s).first;
        }
        return it->second;
    }

    void set_initial(uint64_t handle, DockPolishProperty p, float value) {
        Slot& s = ensure(handle, p);
        s.current = value;
        s.original = value;
        s.captured = false;
    }

    void external_set(uint64_t handle, DockPolishProperty p, float value) {
        Slot& s = ensure(handle, p);
        s.current = value;
    }

    float value(uint64_t handle, DockPolishProperty p) {
        return ensure(handle, p).current;
    }

    bool read_value(uint64_t handle, DockPolishProperty p, float& outValue) noexcept override {
        ++readCount;
        if (failRead) {
            return false;
        }
        outValue = ensure(handle, p).current;
        return true;
    }

    bool write_value(uint64_t handle, DockPolishProperty p, float value) noexcept override {
        ++writeCount;
        if (failWrite) {
            return false;
        }
        Slot& s = ensure(handle, p);
        if (!s.captured) {
            s.original = s.current;
            s.captured = true;
        }
        s.current = value;
        ops.push_back(Op{ 'W', handle, p, value });
        return true;
    }

    bool restore_via_roundly_journal(
        uint64_t handle, DockPolishProperty p) noexcept override {
        ++restoreCount;
        if (failRestore) {
            return false;
        }
        Slot& s = ensure(handle, p);
        s.current = s.original;
        s.captured = false;
        ops.push_back(Op{ 'J', handle, p, s.original });
        return true;
    }

    int restore_ops_count() const {
        int n = 0;
        for (const auto& op : ops) {
            if (op.kind == 'J') {
                ++n;
            }
        }
        return n;
    }
};

void test_ownership_journal_rollback() {
    std::printf("--- test_ownership_journal_rollback ---\n");
    {
        MockPropertyPort port;
        port.set_initial(10, DockPolishProperty::Scale, 1.0f);
        port.set_initial(10, DockPolishProperty::OffsetDip, 0.0f);
        port.set_initial(10, DockPolishProperty::BounceDip, 0.0f);
        DockPolishOwnershipJournal journal;
        CHECK(journal.apply(port, 10, DockPolishProperty::Scale, 1.06f));
        CHECK(journal.apply(port, 10, DockPolishProperty::OffsetDip, 1.2f));
        CHECK(journal.apply(port, 10, DockPolishProperty::BounceDip, 2.5f));
        CHECK(journal.tracked_count() == 3u);
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.06f));
        CHECK(approx(port.value(10, DockPolishProperty::OffsetDip), 1.2f));
        CHECK(approx(port.value(10, DockPolishProperty::BounceDip), 2.5f));

        const int writesBefore = port.writeCount;
        const auto batch = journal.rollback_all(port);
        CHECK(batch.restored == 3u);
        CHECK(batch.foreignSkipped == 0u);
        CHECK(journal.tracked_count() == 0u);
        CHECK(port.writeCount == writesBefore); // rollback never writes directly
        CHECK(port.restoreCount == 3);
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.0f));
        CHECK(approx(port.value(10, DockPolishProperty::OffsetDip), 0.0f));
        CHECK(approx(port.value(10, DockPolishProperty::BounceDip), 0.0f));
        // LIFO restore order: BounceDip, OffsetDip, Scale.
        std::vector<DockPolishProperty> restoredOrder;
        for (const auto& op : port.ops) {
            if (op.kind == 'J') {
                restoredOrder.push_back(op.property);
            }
        }
        CHECK(restoredOrder.size() == 3u);
        CHECK(restoredOrder[0] == DockPolishProperty::BounceDip);
        CHECK(restoredOrder[1] == DockPolishProperty::OffsetDip);
        CHECK(restoredOrder[2] == DockPolishProperty::Scale);
        CHECK(journal.stats().restored == 3u);
    }

    {
        // Ownership lost between apply and rollback: foreign transform is preserved.
        MockPropertyPort port;
        port.set_initial(10, DockPolishProperty::Scale, 1.0f);
        DockPolishOwnershipJournal journal;
        CHECK(journal.apply(port, 10, DockPolishProperty::Scale, 1.06f));
        port.external_set(10, DockPolishProperty::Scale, 1.15f);
        const int writesBefore = port.writeCount;
        const auto batch = journal.rollback_all(port);
        CHECK(batch.restored == 0u);
        CHECK(batch.foreignSkipped == 1u);
        CHECK(port.restoreCount == 0);
        CHECK(port.writeCount == writesBefore);
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.15f));
        CHECK(journal.tracked_count() == 0u);
        CHECK(journal.stats().foreignSkipped == 1u);

        // A later apply refuses to overwrite the foreign value and drops ownership.
        CHECK(!journal.apply(port, 10, DockPolishProperty::Scale, 1.08f));
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.15f));
        CHECK(port.writeCount == writesBefore);
        CHECK(journal.stats().refusedForeign == 1u);
        CHECK(journal.tracked_count() == 0u);
    }

    {
        // Partial rollback: one property substituted, others restored through journal.
        MockPropertyPort port;
        port.set_initial(10, DockPolishProperty::Scale, 1.0f);
        port.set_initial(10, DockPolishProperty::OffsetDip, 0.0f);
        port.set_initial(11, DockPolishProperty::Scale, 1.0f);
        DockPolishOwnershipJournal journal;
        CHECK(journal.apply(port, 10, DockPolishProperty::Scale, 1.06f));
        CHECK(journal.apply(port, 10, DockPolishProperty::OffsetDip, 0.8f));
        CHECK(journal.apply(port, 11, DockPolishProperty::Scale, 1.08f));
        port.external_set(10, DockPolishProperty::OffsetDip, 0.25f);
        const auto batch = journal.rollback_all(port);
        CHECK(batch.restored == 2u);
        CHECK(batch.foreignSkipped == 1u);
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.0f));
        CHECK(approx(port.value(11, DockPolishProperty::Scale), 1.0f));
        CHECK(approx(port.value(10, DockPolishProperty::OffsetDip), 0.25f));
        CHECK(journal.tracked_count() == 0u);
    }

    {
        // Restore failure keeps the entry tracked; retry succeeds.
        MockPropertyPort port;
        port.set_initial(10, DockPolishProperty::Scale, 1.0f);
        DockPolishOwnershipJournal journal;
        CHECK(journal.apply(port, 10, DockPolishProperty::Scale, 1.06f));
        port.failRestore = true;
        auto batch = journal.rollback_all(port);
        CHECK(batch.restoreFailed == 1u);
        CHECK(journal.tracked_count() == 1u);
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.06f));
        port.failRestore = false;
        batch = journal.rollback_all(port);
        CHECK(batch.restored == 1u);
        CHECK(journal.tracked_count() == 0u);
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.0f));

        // Read failure during rollback drops the entry without writing.
        CHECK(journal.apply(port, 10, DockPolishProperty::Scale, 1.06f));
        port.failRead = true;
        const int writesBefore = port.writeCount;
        const DockPolishRollbackResult r =
            journal.rollback_one(port, 10, DockPolishProperty::Scale);
        CHECK(r == DockPolishRollbackResult::ReadFailed);
        CHECK(port.writeCount == writesBefore);
        CHECK(journal.tracked_count() == 0u);
        CHECK(approx(port.value(10, DockPolishProperty::Scale), 1.06f));
        port.failRead = false;
    }

    {
        // Dead element: forget_element drops tracking without any port call.
        MockPropertyPort port;
        port.set_initial(20, DockPolishProperty::Scale, 1.0f);
        DockPolishOwnershipJournal journal;
        CHECK(journal.apply(port, 20, DockPolishProperty::Scale, 1.06f));
        const int readsBefore = port.readCount;
        const int restoresBefore = port.restoreCount;
        journal.forget_element(20);
        CHECK(journal.tracked_count() == 0u);
        CHECK(journal.stats().forgotten == 1u);
        CHECK(port.readCount == readsBefore);
        CHECK(port.restoreCount == restoresBefore);
        CHECK(approx(port.value(20, DockPolishProperty::Scale), 1.06f));

        // Epsilon tolerance: tiny drift is still considered owned.
        port.set_initial(21, DockPolishProperty::Scale, 1.0f);
        CHECK(journal.apply(port, 21, DockPolishProperty::Scale, 1.06f));
        port.external_set(21, DockPolishProperty::Scale, 1.06005f);
        const auto r = journal.rollback_one(
            port, 21, DockPolishProperty::Scale, DockPolishOwnershipJournal::kDefaultEpsilon);
        CHECK(r == DockPolishRollbackResult::Restored);
        CHECK(approx(port.value(21, DockPolishProperty::Scale), 1.0f));
        CHECK(journal.rollback_one(port, 21, DockPolishProperty::Scale) ==
              DockPolishRollbackResult::NotOwned);
    }

    {
        // Full switch-off cycle: outputs applied then rolled back to originals.
        MockPropertyPort port;
        port.set_initial(3, DockPolishProperty::Scale, 1.0f);
        port.set_initial(3, DockPolishProperty::OffsetDip, 0.0f);
        port.set_initial(3, DockPolishProperty::BounceDip, 0.0f);
        DockPolishOwnershipJournal journal;
        DockPolishInput in = make_scene();
        const DockPolishOutput center = eval_target(in, 3);
        const DockPolishOutput neighbor = eval_target(in, 2);
        CHECK(journal.apply(port, 3, DockPolishProperty::Scale, center.scale));
        CHECK(journal.apply(port, 3, DockPolishProperty::OffsetDip, neighbor.offsetDip));
        CHECK(journal.apply(port, 3, DockPolishProperty::BounceDip, 2.5f));
        in.settings.enabled = false;
        for (const auto& b : in.buttons) {
            CHECK(is_default(eval_target(in, b.token)));
        }
        const auto batch = journal.rollback_all(port);
        CHECK(batch.restored == 3u);
        CHECK(approx(port.value(3, DockPolishProperty::Scale), 1.0f));
        CHECK(approx(port.value(3, DockPolishProperty::OffsetDip), 0.0f));
        CHECK(approx(port.value(3, DockPolishProperty::BounceDip), 0.0f));
        CHECK(journal.tracked_count() == 0u);
        CHECK(port.restore_ops_count() == 3);
    }
}

} // namespace

int main() {
    test_default_off_and_hover_limits();
    test_neighbor_shift_and_free_space();
    test_stagger_and_rtl_order();
    test_bounce_evidence_and_envelope();
    test_controller_one_shot_and_suppression();
    test_thirty_positive_thirty_negative();
    test_rtl_focus_and_protected();
    test_ownership_journal_rollback();

    std::printf("\nroundly_dock_polish_tests: %d checks, %d failed\n", g_checks, g_failed);
    return (g_failed == 0) ? 0 : 1;
}
