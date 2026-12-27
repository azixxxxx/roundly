#pragma once

// Roundly v1.2 stream A (anim-sync): pure offline-testable building blocks for
// stable target geometry, reveal/removal lifecycle, bounded compensation and
// first-frame verification. Zero WinRT/Windows dependencies so tests can drive
// synthetic Explorer-like sequences without a live desktop.
//
// Ownership: stream A (v1.2/anim-sync). Visual application (Composition/WUC)
// stays in stream D; TAP consumes these decisions and exposes records for D.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace roundly::tap::anim_sync {

// Proposal v1.2 §2 timing envelope (milliseconds), R14-W3 native-first close:
// Appear reveal is a clean ~100 ms ease-out with zero overshoot; element close is
// synchronous with glyph loss and never lingers longer than 65 ms.
inline constexpr uint64_t kRevealDurationMs       = 100ull; // clean ~100 ms reveal
inline constexpr uint64_t kNeutralBackingMaxMs    = 120ull; // 100..150
inline constexpr uint64_t kRemovalOutlineMs       = 60ull;  // fast close <= 65 ms
inline constexpr float    kT1RemoveScaleTo        = 0.94f;
inline constexpr float    kT1RemoveScaleDelta     = 1.0f - kT1RemoveScaleTo;
inline constexpr uint64_t kCompensationDurationMs = 190ull; // 160..220
inline constexpr uint64_t kStaggerStepMs          = 20ull;  // 18..24
inline constexpr uint64_t kStaggerMaxMs           = 72ull;
inline constexpr float    kRevealStartScale       = 0.94f;
inline constexpr uint32_t kMaxGeometryRecords     = 512u;
// Slot collapse / glyph-loss ratio: ext < 0.92 * median closes synchronously.
inline constexpr float    kSlotCollapseExtentRatio = 0.92f;

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool valid() const noexcept {
        return std::isfinite(x) && std::isfinite(y) &&
               std::isfinite(w) && std::isfinite(h) &&
               w > 0.5f && h > 0.5f;
    }
};

inline bool rects_near(const RectF& a, const RectF& b, float tol = 0.5f) noexcept {
    return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol &&
           std::fabs(a.w - b.w) <= tol && std::fabs(a.h - b.h) <= tol;
}

inline float clamp01(float v) noexcept {
    return std::clamp(v, 0.0f, 1.0f);
}

inline float ease_out_cubic(float p) noexcept {
    const float u = 1.0f - clamp01(p);
    return 1.0f - u * u * u;
}

// Steep rim alpha falloff for the synchronous fast-close window (<= 65 ms).
inline float removal_outline_opacity(float p) noexcept {
    const float u = 1.0f - clamp01(p);
    return u * u * u;
}

// FNV-1a identity fingerprint for a XAML node (type/name/automationId). Used
// only internally to detect handle reuse; never logged or transmitted.
inline uint64_t hash_node_identity(
    std::wstring_view type,
    std::wstring_view name,
    std::wstring_view automationId) noexcept {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](std::wstring_view s) noexcept {
        for (wchar_t c : s) {
            const uint16_t lo = static_cast<uint16_t>(c & 0xFFFFu);
            const uint16_t hi = static_cast<uint16_t>((static_cast<uint32_t>(c) >> 16) & 0xFFFFu);
            h ^= static_cast<uint64_t>(lo);
            h *= 1099511628211ull;
            h ^= static_cast<uint64_t>(hi);
            h *= 1099511628211ull;
        }
        h ^= 0xFFull;
        h *= 1099511628211ull;
    };
    mix(type);
    mix(name);
    mix(automationId);
    return h;
}

// ============================================================================
// 1. Reveal / removal lifecycle (appearance sync)
// ============================================================================

enum class GlyphVisibility : uint8_t {
    Unknown = 0, // no reliable glyph signal yet -> neutral common backing
    Visible = 1, // first visible native glyph observed
    Hidden = 2   // glyph known absent/off-screen
};

// Pure snapshot of the WinRT compositor visual state for a content element.
// Headless mocks have no visual -> Unknown (safe fallback, never an active empty circle).
struct CompositorGlyphProbe {
    bool hasVisual = false;
    bool visualIsVisible = true;
    float visualOpacity = 1.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    float offsetXPx = 0.0f; // local visual offset relative to the arranged slot, in px
    float offsetYPx = 0.0f;
};

inline GlyphVisibility evaluate_compositor_glyph_visibility(
    const CompositorGlyphProbe& probe,
    const RectF& slotRect) noexcept {
    if (!probe.hasVisual) {
        return GlyphVisibility::Unknown;
    }
    if (!std::isfinite(probe.visualOpacity) || !std::isfinite(probe.scaleX) ||
        !std::isfinite(probe.scaleY) || !std::isfinite(probe.offsetXPx) ||
        !std::isfinite(probe.offsetYPx)) {
        return GlyphVisibility::Hidden;
    }
    if (!probe.visualIsVisible) {
        return GlyphVisibility::Hidden;
    }
    if (!(probe.visualOpacity > 0.05f)) {
        return GlyphVisibility::Hidden;
    }
    if (!(probe.scaleX > 0.05f && probe.scaleY > 0.05f)) {
        return GlyphVisibility::Hidden;
    }
    if (!slotRect.valid()) {
        return GlyphVisibility::Hidden;
    }
    const float tol = std::max(4.0f, std::min(slotRect.w, slotRect.h) * 0.5f);
    if (probe.offsetXPx < -tol || probe.offsetXPx > slotRect.w + tol ||
        probe.offsetYPx < -tol || probe.offsetYPx > slotRect.h + tol) {
        return GlyphVisibility::Hidden;
    }
    return GlyphVisibility::Visible;
}

// Geometric + parent-visual slot readiness input for catching icons that Explorer
// animates via TransformToVisual or a parent Visual while the icon element's own
// local Visual.Offset/Opacity still read resting values.
struct SlotGlyphGeometry {
    RectF outerBox{};
    RectF contentBox{};
    bool isVerticalEdge = false;
    float dpiScale = 1.0f;
    float medianAppMainExtentPx = 0.0f;
    float taskbarCrossMaxPx = 0.0f;
    bool checkCenterDisplacement = true;
    bool checkEdgeClip = true;
    bool checkMainAxisExtent = false;
    bool hasParentVisual = false;
    bool parentVisualIsVisible = true;
    float parentVisualOpacity = 1.0f;
    float parentOffsetXDip = 0.0f;
    float parentOffsetYDip = 0.0f;
    bool checkParentOffset = false;
};

inline GlyphVisibility evaluate_slot_glyph_visibility(
    const CompositorGlyphProbe& probe,
    const SlotGlyphGeometry& geom) noexcept {
    const GlyphVisibility base = evaluate_compositor_glyph_visibility(probe, geom.contentBox);
    if (base == GlyphVisibility::Hidden) {
        return GlyphVisibility::Hidden;
    }
    if (geom.hasParentVisual) {
        if (!std::isfinite(geom.parentVisualOpacity) ||
            !geom.parentVisualIsVisible ||
            geom.parentVisualOpacity < 0.15f) {
            return GlyphVisibility::Hidden;
        }
        if (geom.checkParentOffset &&
            (!std::isfinite(geom.parentOffsetXDip) ||
             !std::isfinite(geom.parentOffsetYDip) ||
             std::fabs(geom.parentOffsetXDip) > 6.0f ||
             std::fabs(geom.parentOffsetYDip) > 6.0f)) {
            return GlyphVisibility::Hidden;
        }
    }
    if (!geom.outerBox.valid()) {
        return GlyphVisibility::Hidden;
    }
    const float safeDpi = (std::isfinite(geom.dpiScale) && geom.dpiScale >= 0.5f)
        ? geom.dpiScale : 1.0f;
    if (geom.checkMainAxisExtent && geom.medianAppMainExtentPx > 16.0f * safeDpi) {
        const float mainExtent = geom.isVerticalEdge ? geom.outerBox.h : geom.outerBox.w;
        // Slot collapse is synchronous with close: below 0.92 * median the icon is
        // already shrinking away and must not keep an empty glass circle alive.
        if (mainExtent < kSlotCollapseExtentRatio * geom.medianAppMainExtentPx) {
            return GlyphVisibility::Hidden;
        }
    }
    if (geom.contentBox.valid()) {
        if (geom.checkEdgeClip) {
            if (geom.isVerticalEdge) {
                if (geom.contentBox.x < 1.0f) {
                    return GlyphVisibility::Hidden;
                }
                if (geom.taskbarCrossMaxPx > 1.0f &&
                    geom.contentBox.x + geom.contentBox.w > geom.taskbarCrossMaxPx - 1.0f) {
                    return GlyphVisibility::Hidden;
                }
            } else {
                if (geom.contentBox.y < 1.0f) {
                    return GlyphVisibility::Hidden;
                }
                if (geom.taskbarCrossMaxPx > 1.0f &&
                    geom.contentBox.y + geom.contentBox.h > geom.taskbarCrossMaxPx - 1.0f) {
                    return GlyphVisibility::Hidden;
                }
            }
        }
        if (geom.checkCenterDisplacement) {
            const float outerCx = geom.outerBox.x + geom.outerBox.w * 0.5f;
            const float outerCy = geom.outerBox.y + geom.outerBox.h * 0.5f;
            const float contentCx = geom.contentBox.x + geom.contentBox.w * 0.5f;
            const float contentCy = geom.contentBox.y + geom.contentBox.h * 0.5f;
            const float dispTolPx = 6.0f * safeDpi;
            if (std::fabs(contentCx - outerCx) > dispTolPx ||
                std::fabs(contentCy - outerCy) > dispTolPx) {
                return GlyphVisibility::Hidden;
            }
        }
    }
    return base;
}

// Computes the median main-axis extent across peer AppButtons.
// Returns 0.0f when fewer than 2 AppButtons exist so a sole open app is never
// compared against StartButton (which can be larger on vertical/high-DPI taskbars).
inline float compute_peer_app_median_extent(const std::vector<float>& appMainExtents) noexcept {
    if (appMainExtents.size() < 2u) {
        return 0.0f;
    }
    std::vector<float> sorted = appMainExtents;
    std::sort(sorted.begin(), sorted.end());
    const size_t mid = sorted.size() / 2u;
    return (sorted.size() % 2u == 1u)
        ? sorted[mid]
        : 0.5f * (sorted[mid - 1u] + sorted[mid]);
}

// Separates structural layout visibility (Islands / ChromebookPill / Docked) from
// decorative glyph visibility (IndividualElements / Circles orbs).
// A live arranged element with a valid non-zero outer box must never be dropped
// from structural layout or clipped away by SetWindowRgn.
inline bool element_visible_for_layout(
    bool baseVisible,
    bool validOuterBox,
    bool validContentBox,
    bool isAppButton,
    bool circlesMode,
    GlyphVisibility glyph) noexcept {
    if (!baseVisible || !validOuterBox) {
        return false;
    }
    if (circlesMode && isAppButton) {
        return validContentBox && glyph == GlyphVisibility::Visible;
    }
    return true;
}

// P0-C2: Directional 0ms slot gate. Tracks per-slot previous main-axis extent so
// newly opening / growing / stable slots are structurally included at t = 0 ms
// even while their inner contentBox is sliding in from off-edge (e.g. x = -50 px).
// The 0.92x shrink collapse threshold applies ONLY when a slot is genuinely shrinking.
enum class SlotMotionDirection : uint8_t {
    Appearing = 0,
    Growing   = 1,
    Stable    = 2,
    Shrinking = 3
};

struct SlotPresenceHistory {
    float lastMainExtentPx = 0.0f;
    bool wasPresent = false;
};

struct DirectionalSlotGateInput {
    bool baseVisible = true;
    RectF outerBox{};
    RectF contentBox{};
    bool isAppButton = false;
    bool circlesMode = false;
    bool isVerticalEdge = false;
    float dpiScale = 1.0f;
    float peerAppMedianExtentPx = 0.0f;
    GlyphVisibility rawGlyph = GlyphVisibility::Unknown;
    SlotPresenceHistory previous{};
};

struct DirectionalSlotGateResult {
    SlotMotionDirection direction = SlotMotionDirection::Appearing;
    bool structuralVisible = false;
    bool decorativeVisible = false;
    bool collapsing = false;
    GlyphVisibility effectiveGlyph = GlyphVisibility::Unknown;
    SlotPresenceHistory nextHistory{};
};

inline DirectionalSlotGateResult evaluate_directional_slot_gate(
    const DirectionalSlotGateInput& in) noexcept {
    DirectionalSlotGateResult out{};
    const bool validOuter = in.outerBox.valid();
    const float curMainExtent = validOuter
        ? (in.isVerticalEdge ? in.outerBox.h : in.outerBox.w)
        : 0.0f;

    if (!in.previous.wasPresent || in.previous.lastMainExtentPx <= 0.5f) {
        out.direction = SlotMotionDirection::Appearing;
    } else if (curMainExtent > in.previous.lastMainExtentPx + 0.5f) {
        out.direction = SlotMotionDirection::Growing;
    } else if (curMainExtent < in.previous.lastMainExtentPx - 0.5f) {
        out.direction = SlotMotionDirection::Shrinking;
    } else {
        out.direction = SlotMotionDirection::Stable;
    }

    const float safeDpi = (std::isfinite(in.dpiScale) && in.dpiScale >= 0.5f)
        ? in.dpiScale : 1.0f;
    out.collapsing =
        in.isAppButton &&
        validOuter &&
        out.direction == SlotMotionDirection::Shrinking &&
        in.peerAppMedianExtentPx > 16.0f * safeDpi &&
        curMainExtent < kSlotCollapseExtentRatio * in.peerAppMedianExtentPx;

    out.effectiveGlyph = out.collapsing ? GlyphVisibility::Hidden : in.rawGlyph;
    // P2-4: Circles close: Win11 slides the exiting icon off-center along the cross-axis
    // while the slot is still only partially shrunk. Hide the decorative orb immediately so
    // no empty glass circle lingers 3-4 frames (66-82 ms) after the icon starts leaving.
    // Structural visibility stays fail-open for the last remaining settled app.
    if (in.circlesMode && in.isAppButton &&
        out.effectiveGlyph != GlyphVisibility::Hidden &&
        out.direction == SlotMotionDirection::Shrinking &&
        validOuter && in.contentBox.valid()) {
        const float outerCrossC = in.isVerticalEdge
            ? (in.outerBox.x + in.outerBox.w * 0.5f)
            : (in.outerBox.y + in.outerBox.h * 0.5f);
        const float contentCrossC = in.isVerticalEdge
            ? (in.contentBox.x + in.contentBox.w * 0.5f)
            : (in.contentBox.y + in.contentBox.h * 0.5f);
        if (std::fabs(contentCrossC - outerCrossC) > 3.5f * safeDpi) {
            out.effectiveGlyph = GlyphVisibility::Hidden;
        }
    }

    if (!in.baseVisible || !validOuter) {
        out.structuralVisible = false;
        out.decorativeVisible = false;
        out.nextHistory = SlotPresenceHistory{};
        return out;
    }

    // Fail-open structural invariant (GA-1A + P0-C2): any live arranged button
    // with a valid outerBox is immediately included at t = 0 ms in Islands and
    // ChromebookPill regardless of whether its inner contentBox is mid-slide.
    out.structuralVisible = true;
    if (in.circlesMode && in.isAppButton) {
        out.decorativeVisible =
            !out.collapsing &&
            in.contentBox.valid() &&
            out.effectiveGlyph == GlyphVisibility::Visible;
    } else {
        out.decorativeVisible = true;
    }

    out.nextHistory.wasPresent = true;
    out.nextHistory.lastMainExtentPx = curMainExtent;
    return out;
}

// Bounded 8 ms transition poll burst triggered on AppButton / ItemsRepeater visual
// tree add/remove mutations so fast native icon slide-in/out transitions are captured
// within 8-16 ms and strictly stop to 0.000% idle CPU after hard caps.
class TransitionPollBurst {
public:
    static constexpr uint32_t kTickIntervalMs = 8u;
    static constexpr uint32_t kMaxDurationMs  = 260u;
    static constexpr uint32_t kMaxTicks       = 32u;

    void trigger(uint64_t nowMs) noexcept {
        active_ = true;
        startMs_ = nowMs;
        ticksRemaining_ = kMaxTicks;
    }

    uint32_t consume_tick(uint64_t nowMs) noexcept {
        if (!active_) return 0u;
        const uint64_t elapsed = (nowMs >= startMs_) ? (nowMs - startMs_) : 0ull;
        if (ticksRemaining_ == 0u || elapsed >= kMaxDurationMs) {
            stop();
            return 0u;
        }
        --ticksRemaining_;
        if (ticksRemaining_ == 0u) {
            stop();
            return 0u;
        }
        const uint64_t remainingMs = kMaxDurationMs - elapsed;
        return static_cast<uint32_t>(std::min<uint64_t>(kTickIntervalMs, remainingMs));
    }

    void stop() noexcept {
        active_ = false;
        ticksRemaining_ = 0u;
    }

    bool active() const noexcept { return active_; }
    uint32_t ticks_remaining() const noexcept { return ticksRemaining_; }

private:
    bool active_ = false;
    uint64_t startMs_ = 0ull;
    uint32_t ticksRemaining_ = 0u;
};

enum class BackingMode : uint8_t {
    Hidden = 0,         // space reserved, no active circle/backing
    NeutralCommon = 1,  // neutral shared backing while glyph signal unknown
    Element = 2,        // own backing fading/scaling in with the glyph
    RemovalOutline = 3  // numeric-only fading outline, no hit-test
};

struct RevealInput {
    bool isNew = false;
    bool validContentBox = false;
    GlyphVisibility glyph = GlyphVisibility::Unknown;
    bool glyphAlreadyVisible = false;
    bool animationSuppressed = false; // initial bind, DPI change, reorder, wake
    bool removing = false;
    // Circles mode: hold presence = 0 (no neutral/empty backing) until the native
    // glyph is confirmed visible, so an opening orb never waits empty off-screen.
    bool requireGlyphBeforeReveal = false;
    uint32_t staggerIndex = 0;
    uint64_t nowMs = 0;
};

struct RevealDecision {
    bool reserveSpace = false;
    BackingMode mode = BackingMode::Hidden;
    bool hitTestActive = false;
    bool timedOut = false;
    float opacity = 0.0f;
    float coverage = 0.0f;
    float scale = 1.0f;
    bool glyphReady = false;
};

class RevealTracker {
public:
    RevealDecision evaluate(const RevealInput& in) noexcept {
        RevealDecision out{};
        if (!m_seen) {
            m_seen = true;
            m_firstSeenMs = in.nowMs;
            m_startedAsNew = in.isNew && !in.glyphAlreadyVisible;
            m_staggerMs = m_startedAsNew
                ? std::min<uint64_t>(kStaggerMaxMs, static_cast<uint64_t>(in.staggerIndex) * kStaggerStepMs)
                : 0ull;
        }

        if (in.removing) {
            if (in.requireGlyphBeforeReveal) {
                m_removing = true;
                m_revealStarted = false;
                return out;
            }
            if (!m_removing) {
                m_removing = true;
                m_removeStartMs = in.nowMs;
                m_resumeFromRemoval = true;
            }
            out.reserveSpace = false;
            out.hitTestActive = false;
            const uint64_t elapsed = (in.nowMs >= m_removeStartMs) ? (in.nowMs - m_removeStartMs) : 0ull;
            if (elapsed <= kRemovalOutlineMs) {
                const float p = clamp01(static_cast<float>(elapsed) / static_cast<float>(kRemovalOutlineMs));
                out.mode = BackingMode::RemovalOutline;
                out.opacity = removal_outline_opacity(p);
                out.coverage = out.opacity;
                out.scale = 1.0f - kT1RemoveScaleDelta * ease_out_cubic(p);
            } else {
                out.mode = BackingMode::Hidden;
                out.opacity = 0.0f;
                out.coverage = 0.0f;
                out.timedOut = true;
            }
            return out;
        }
        m_removing = false;

        // Reserve space immediately for every present element.
        out.reserveSpace = true;

        if (in.animationSuppressed) {
            // No animation replay on DPI change, reorder, resume or initial bind.
            // A valid box alone is not a glyph signal: Hidden must stay inactive.
            if (in.validContentBox && in.glyph == GlyphVisibility::Visible) {
                out.mode = BackingMode::Element;
                out.opacity = 1.0f;
                out.coverage = 1.0f;
                out.scale = 1.0f;
                out.hitTestActive = true;
                out.glyphReady = true;
                m_lastOpacity = out.opacity;
                m_lastScale = out.scale;
            } else {
                out.mode = BackingMode::Hidden;
                out.opacity = 0.0f;
                out.coverage = 0.0f;
                out.hitTestActive = false;
            }
            m_resumeFromRemoval = false;
            return out;
        }

        const uint64_t stagger = m_startedAsNew ? m_staggerMs : 0ull;
        const uint64_t elapsedSinceFirst = (in.nowMs >= m_firstSeenMs) ? (in.nowMs - m_firstSeenMs) : 0ull;
        const bool delayPassed = elapsedSinceFirst >= stagger;
        if (in.requireGlyphBeforeReveal &&
            (!in.validContentBox || in.glyph != GlyphVisibility::Visible || !delayPassed)) {
            m_revealStarted = false;
            m_hiddenTerminal = elapsedSinceFirst > kNeutralBackingMaxMs + stagger;
            out.timedOut = m_hiddenTerminal;
            return out;
        }
        const bool newElementHiddenGrace = m_startedAsNew && !m_revealStarted && in.validContentBox;
        if (in.glyph == GlyphVisibility::Hidden && !newElementHiddenGrace) {
            m_revealStarted = false;
            m_hiddenTerminal = true;
            return out;
        }

        if (in.validContentBox && in.glyph == GlyphVisibility::Visible && delayPassed) {
            m_hiddenTerminal = false;
            if (!m_revealStarted) {
                m_revealStarted = true;
                m_revealStartMs = in.nowMs;
                m_neutralStarted = false;
            }
            const uint64_t elapsed = (in.nowMs >= m_revealStartMs) ? (in.nowMs - m_revealStartMs) : 0ull;
            const float p = clamp01(static_cast<float>(elapsed) / static_cast<float>(kRevealDurationMs));
            float eased = ease_out_cubic(p);
            float revealScale = kRevealStartScale + (1.0f - kRevealStartScale) * eased;
            if (m_resumeFromRemoval) {
                eased = std::max(eased, m_lastOpacity);
                revealScale = std::max(revealScale, m_lastScale);
                m_resumeFromRemoval = false;
            }
            out.mode = BackingMode::Element;
            out.opacity = clamp01(eased);
            out.coverage = 1.0f;
            out.scale = revealScale;
            out.hitTestActive = true;
            out.glyphReady = true;
            m_lastOpacity = out.opacity;
            m_lastScale = out.scale;
            return out;
        }

        // Glyph signal unknown (or native entrance still compositing the glyph):
        // hold a neutral common backing for at most kNeutralBackingMaxMs, then fall
        // back to a safe static view with no empty active circle.
        m_revealStarted = false;
        if (in.validContentBox && delayPassed) {
            m_hiddenTerminal = false;
            if (!m_neutralStarted) {
                m_neutralStarted = true;
                m_neutralStartMs = in.nowMs;
            }
            const uint64_t neutralElapsed = (in.nowMs >= m_neutralStartMs) ? (in.nowMs - m_neutralStartMs) : 0ull;
            if (neutralElapsed <= kNeutralBackingMaxMs) {
                out.mode = BackingMode::NeutralCommon;
                out.opacity = 1.0f;
                out.coverage = 1.0f;
                out.scale = 1.0f;
                out.hitTestActive = false;
                out.glyphReady = false;
                return out;
            }
            out.mode = BackingMode::Hidden;
            out.opacity = 0.0f;
            out.hitTestActive = false;
            out.timedOut = true;
            m_hiddenTerminal = true;
            return out;
        }

        out.mode = BackingMode::Hidden;
        out.opacity = 0.0f;
        out.hitTestActive = false;
        if (m_seen && (in.nowMs >= m_firstSeenMs) &&
            (in.nowMs - m_firstSeenMs) > (kNeutralBackingMaxMs + kStaggerMaxMs)) {
            out.timedOut = true;
            m_hiddenTerminal = true;
        }
        return out;
    }

    // True while the element still needs fast (8 ms) TAP refresh ticks to observe
    // the first visible compositor glyph frame. Bounded by the neutral backing window.
    bool pending(uint64_t nowMs) const noexcept {
        if (!m_seen || m_removing || m_revealStarted || m_hiddenTerminal) return false;
        const uint64_t elapsed = (nowMs >= m_firstSeenMs) ? (nowMs - m_firstSeenMs) : 0ull;
        return elapsed <= (kNeutralBackingMaxMs + kStaggerMaxMs);
    }

    // True once the glyph-ready reveal has started (or the element settled hidden).
    bool reveal_started() const noexcept { return m_revealStarted; }
    bool awaiting_glyph(uint64_t nowMs) const noexcept { return pending(nowMs); }

    void reset() noexcept { *this = RevealTracker{}; }

private:
    bool m_seen = false;
    uint64_t m_firstSeenMs = 0;
    bool m_startedAsNew = false;
    uint64_t m_staggerMs = 0;
    bool m_neutralStarted = false;
    uint64_t m_neutralStartMs = 0;
    bool m_revealStarted = false;
    uint64_t m_revealStartMs = 0;
    bool m_removing = false;
    bool m_resumeFromRemoval = false;
    bool m_hiddenTerminal = false;
    uint64_t m_removeStartMs = 0;
    float m_lastOpacity = 0.0f;
    float m_lastScale = 1.0f;
};

// First-frame entry verification (supplements FITCHECK after settle).
struct FirstFrameInput {
    bool structuralTransition = false;
    bool validContentBox = false;
    bool glyphVisible = false;
    bool glyphUnknown = false;
    bool neutralCommonBacking = false;
    bool emptyActiveCircle = false; // active hit-test backing without glyph
    bool emptyActiveCircleViolation = false; // per-token violation, never masked by a visible neighbor
    bool dockedContinuityViolation = false;
};

struct FirstFrameDecision {
    bool checkRequired = false;
    bool passed = true;
    bool emptyActiveCircleViolation = false;
    bool neutralFallbackUsed = false;
};

inline bool docked_layout_continuous(
    const RectF* rects,
    size_t count,
    float widthPx,
    float heightPx,
    float tolerancePx = 0.5f) noexcept {
    if (rects == nullptr || count != 1u || !std::isfinite(widthPx) || !std::isfinite(heightPx) ||
        widthPx <= 0.0f || heightPx <= 0.0f) {
        return false;
    }
    const RectF& r = rects[0];
    return r.valid() && std::fabs(r.x) <= tolerancePx && std::fabs(r.y) <= tolerancePx &&
        std::fabs(r.w - widthPx) <= tolerancePx && std::fabs(r.h - heightPx) <= tolerancePx;
}

// FITCHECK thresholds are authored in DIPs. Convert them at the comparison site so
// 100%, 150% and 200% DPI keep the same geometric contract instead of turning a
// 1 DIP native inset into a false violation at 200%.
inline float fitcheck_tolerance_px(float toleranceDips, float dpiScale) noexcept {
    if (!std::isfinite(toleranceDips) || !std::isfinite(dpiScale)) return 0.0f;
    return std::max(0.0f, toleranceDips) * std::clamp(dpiScale, 0.5f, 8.0f);
}

inline bool fitcheck_box_within_shape(
    const RectF& box,
    const RectF& shape,
    float toleranceDips,
    float dpiScale) noexcept {
    if (!box.valid() || !shape.valid()) return false;
    const float tolerancePx = fitcheck_tolerance_px(toleranceDips, dpiScale);
    return box.x >= shape.x - tolerancePx &&
           box.y >= shape.y - tolerancePx &&
           box.x + box.w <= shape.x + shape.w + tolerancePx &&
           box.y + box.h <= shape.y + shape.h + tolerancePx;
}

inline FirstFrameDecision evaluate_first_frame_entry(const FirstFrameInput& in) noexcept {
    FirstFrameDecision out{};
    out.checkRequired = in.structuralTransition;
    if (!in.structuralTransition) {
        return out;
    }
    out.neutralFallbackUsed = !in.glyphVisible && in.glyphUnknown && in.neutralCommonBacking;
    out.emptyActiveCircleViolation = in.emptyActiveCircleViolation ||
        (in.emptyActiveCircle && !in.glyphVisible && !in.neutralCommonBacking) ||
        in.dockedContinuityViolation;
    out.passed = !out.emptyActiveCircleViolation;
    return out;
}

// ============================================================================
// 2. Bounded compensation tracker (retarget continues from current position)
// ============================================================================

struct MotionSample {
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float progress = 1.0f;
    bool active = false;
    bool clamped = false;
};

class CompensationTracker {
public:
    // Retargets from `fromRect` (natural previous position, without own
    // compensation) to `toRect`. If a transition is already active, its
    // current offset is carried over so repeated events never jump or accumulate.
    void retarget(const RectF& fromRect, const RectF& toRect, uint64_t nowMs) noexcept {
        if (!fromRect.valid() || !toRect.valid()) {
            cancel();
            return;
        }
        float carryX = 0.0f;
        float carryY = 0.0f;
        if (m_active) {
            const uint64_t elapsed = (nowMs >= m_startMs) ? (nowMs - m_startMs) : 0ull;
            const float p = clamp01(static_cast<float>(elapsed) / static_cast<float>(m_durationMs));
            const float factor = 1.0f - ease_out_cubic(p);
            carryX = m_startOffX * factor;
            carryY = m_startOffY * factor;
        }
        m_target = toRect;
        m_startOffX = (fromRect.x + carryX) - toRect.x;
        m_startOffY = (fromRect.y + carryY) - toRect.y;
        m_startMs = nowMs;
        m_durationMs = kCompensationDurationMs;
        m_active = true;
    }

    MotionSample sample(const RectF& interactiveBounds, bool imageMatchesInputArea,
                        bool foreignTransform, bool dragging, bool reducedMotion,
                        uint64_t nowMs) noexcept {
        MotionSample out{};
        if (!m_active) {
            return out;
        }
        if (!imageMatchesInputArea || foreignTransform || dragging || reducedMotion ||
            !interactiveBounds.valid() || !m_target.valid()) {
            cancel();
            return out;
        }
        const uint64_t elapsed = (nowMs >= m_startMs) ? (nowMs - m_startMs) : 0ull;
        if (elapsed >= m_durationMs) {
            cancel();
            return out;
        }
        const float p = static_cast<float>(elapsed) / static_cast<float>(m_durationMs);
        const float eased = ease_out_cubic(p);
        const float factor = 1.0f - eased;
        float ox = m_startOffX * factor;
        float oy = m_startOffY * factor;

        // Clamp compensated visual position inside the interactive area. If the
        // target itself is wider/taller than bounds, cancel compensation.
        const float minX = interactiveBounds.x - m_target.x;
        const float maxX = interactiveBounds.x + interactiveBounds.w - (m_target.x + m_target.w);
        const float minY = interactiveBounds.y - m_target.y;
        const float maxY = interactiveBounds.y + interactiveBounds.h - (m_target.y + m_target.h);
        if (minX > maxX + 0.001f || minY > maxY + 0.001f) {
            cancel();
            return out;
        }
        const float cx = std::clamp(ox, minX, maxX);
        const float cy = std::clamp(oy, minY, maxY);
        out.clamped = (std::fabs(cx - ox) > 0.001f) || (std::fabs(cy - oy) > 0.001f);
        out.offsetX = cx;
        out.offsetY = cy;
        out.progress = eased;
        out.active = true;
        return out;
    }

    void cancel() noexcept {
        m_active = false;
        m_startOffX = 0.0f;
        m_startOffY = 0.0f;
    }

    bool active() const noexcept { return m_active; }
    uint64_t duration_ms() const noexcept { return m_durationMs; }

private:
    bool m_active = false;
    RectF m_target{};
    uint64_t m_startMs = 0;
    uint64_t m_durationMs = kCompensationDurationMs;
    float m_startOffX = 0.0f;
    float m_startOffY = 0.0f;
};

// ============================================================================
// 3. Geometry store: previous/current/target per root/HWND/instance/generation
// ============================================================================

struct ElementFrameInput {
    uint64_t handle = 0;
    uint32_t role = 0;        // TaskbarElementKind
    uint64_t fingerprint = 0; // stable XAML identity hash (internal only)
    RectF measured{};         // natural post-solver box, no own compensation
    RectF chrome{};
    RectF content{};
    bool visible = true;
    bool validContentBox = false;
    bool glyphVisible = false;
    bool glyphUnknown = false;
};

struct RunningIndicatorLimitKey {
    int circlePx = 0;
    int targetPx = 0;
    int deltaCenterQuarterPx = 0;
    int scaleFactorMilli = 1000;
    uint32_t dpi = 96u;
    uint32_t edge = 0u;

    bool operator==(const RunningIndicatorLimitKey& o) const noexcept {
        return circlePx == o.circlePx &&
               targetPx == o.targetPx &&
               deltaCenterQuarterPx == o.deltaCenterQuarterPx &&
               scaleFactorMilli == o.scaleFactorMilli &&
               dpi == o.dpi &&
               edge == o.edge;
    }
    bool operator!=(const RunningIndicatorLimitKey& o) const noexcept {
        return !(*this == o);
    }
};

struct RunningIndicatorLimitState {
    int nativeThickPx = 0;
    double nativeMainDips = -1.0; // -1 means native Auto (NaN)
    double appliedMainDips = -1.0;
    int appliedCirclePx = 0;      // circlePx that last wrote MaxWidth/MaxHeight
    double appliedMaxMainDips = -1.0;
    bool hasAppliedKey = false;
    RunningIndicatorLimitKey appliedKey{};
};

// Validates whether a live TransformToVisual iconBox is settled inside its owning
// button's corridor. During native slide-in/out animations, iconBox moves off-edge
// (edgeDistPx < 0 or outside outerBox); the RunningIndicator must freeze its current
// corridor offset instead of rolling back or erasing m_pipOriginByHandle.
inline bool is_icon_box_in_button_corridor(
    const RectF& iconBox,
    const RectF& outerBox,
    float edgeDistPx,
    float dpiScale = 1.0f,
    bool verticalEdge = false) noexcept {
    if (!iconBox.valid() || !std::isfinite(edgeDistPx)) {
        return false;
    }
    if (edgeDistPx < 0.0f) {
        return false;
    }
    if (!outerBox.valid()) {
        return true;
    }
    const float safeDpi = (std::isfinite(dpiScale) && dpiScale >= 0.5f) ? dpiScale : 1.0f;
    const float tolPx = std::max(2.0f, 2.0f * safeDpi);
    if (iconBox.x < outerBox.x - tolPx ||
        iconBox.y < outerBox.y - tolPx ||
        iconBox.x + iconBox.w > outerBox.x + outerBox.w + tolPx ||
        iconBox.y + iconBox.h > outerBox.y + outerBox.h + tolPx) {
        return false;
    }
    // Freeze when the icon is displaced along the cross-axis (mid-slide during Win11
    // open/close animations) so the RunningIndicator never chases a moving icon.
    const float outerCrossC = verticalEdge
        ? (outerBox.x + outerBox.w * 0.5f)
        : (outerBox.y + outerBox.h * 0.5f);
    const float iconCrossC = verticalEdge
        ? (iconBox.x + iconBox.w * 0.5f)
        : (iconBox.y + iconBox.h * 0.5f);
    if (std::fabs(iconCrossC - outerCrossC) > 3.0f * safeDpi) {
        return false;
    }
    return true;
}

// P2-2: Balanced RunningIndicator corridor placement. The pill must stay strictly
// inside the glass edge (shapeEdgePx) and before the icon edge (iconEdgeDistPx).
// Wide corridors keep native thickness near ideal; tight corridors (e.g. 4 DIP at
// 200% DPI) thin the pill smoothly and center it in the corridor instead of rolling back.
struct RunningIndicatorPlacement {
    int targetPx = 0;
    int thickPx = 0;
    bool reducedThick = false;
    bool impossibleOverlap = false;
};

inline RunningIndicatorPlacement resolve_running_indicator_corridor(
    int idealPx,
    int lowerPx,
    float shapeEdgePx,
    float iconEdgeDistPx,
    int nativeThickPx,
    float dpiScale,
    bool hasIcon) noexcept {
    RunningIndicatorPlacement out{};
    const float safeDpi = (std::isfinite(dpiScale) && dpiScale >= 0.5f) ? dpiScale : 1.0f;
    const int nativeThick = (std::max)(1, nativeThickPx);
    out.thickPx = nativeThick;
    out.targetPx = hasIcon ? idealPx : (std::max)(idealPx, lowerPx);
    if (!hasIcon) {
        return out;
    }
    if (!std::isfinite(shapeEdgePx) || !std::isfinite(iconEdgeDistPx)) {
        out.impossibleOverlap = true;
        return out;
    }
    const float corridorPx = iconEdgeDistPx - shapeEdgePx;
    if (corridorPx < 3.0f) {
        out.impossibleOverlap = true;
        return out;
    }
    const float idealGapPx = std::ceil(1.5f * safeDpi);
    const int minThickPx = (std::max)(2, static_cast<int>(std::lround(1.5f * safeDpi)));
    const int minGapPx = (std::max)(1, static_cast<int>(std::lround(1.0f * safeDpi)));
    if (corridorPx >= static_cast<float>(nativeThick) + 2.0f * idealGapPx) {
        const float lo = shapeEdgePx + idealGapPx;
        const float hi = iconEdgeDistPx - idealGapPx - static_cast<float>(nativeThick);
        const float clamped = std::clamp(
            static_cast<float>(idealPx), lo, (std::max)(lo, hi));
        out.targetPx = static_cast<int>(std::lround(clamped));
        out.thickPx = nativeThick;
        out.reducedThick = false;
        return out;
    }
    const int availThick = static_cast<int>(std::floor(corridorPx)) - 2 * minGapPx;
    out.thickPx = std::clamp(availThick, minThickPx, nativeThick);
    out.reducedThick = (out.thickPx != nativeThick);
    int target = static_cast<int>(std::lround(
        shapeEdgePx + (corridorPx - static_cast<float>(out.thickPx)) * 0.5f));
    const int safeLo = static_cast<int>(std::ceil(shapeEdgePx + 1.0f));
    const int safeHi = static_cast<int>(std::floor(
        iconEdgeDistPx - static_cast<float>(out.thickPx) - 1.0f));
    if (safeLo <= safeHi) {
        target = std::clamp(target, safeLo, safeHi);
    }
    out.targetPx = target;
    return out;
}

// P2-2 Circles: clamp pill main-axis length to the actual circle chord at the pill's
// outer edge (fromCirclePx inside the rim), leaving a >= safetyPx margin at each end
// so FITCHECK pip_circle corners always stay inside the circle arc.
inline int compute_circle_pip_chord_len_px(
    int circlePx,
    int fromCirclePx,
    int thickPx,
    int requestedLenPx,
    float safetyPx = 2.0f) noexcept {
    const int safeCircle = (std::max)(8, circlePx);
    const float r = static_cast<float>(safeCircle) * 0.5f;
    const float fromEdge = std::clamp(static_cast<float>(fromCirclePx), 0.0f, r);
    const float dx = r - fromEdge;
    const float margin = (std::isfinite(safetyPx) && safetyPx > 0.0f) ? safetyPx : 2.0f;
    const float halfChord = (dx < r)
        ? std::sqrt((std::max)(0.0f, r * r - dx * dx))
        : 0.0f;
    const int usable = static_cast<int>(std::floor(
        2.0f * (std::max)(0.0f, halfChord - margin)));
    const int hi = (std::max)(4, (std::min)(requestedLenPx, (std::max)(4, safeCircle - 6)));
    const int lo = (std::min)(hi, (std::max)(4, thickPx));
    return std::clamp(usable, lo, hi);
}

// P2-2 FITCHECK: filter DWM close-animation frames where a button box or its icon
// content is off-screen (x/y < 0) or displaced > 3 DIP from the settled slot center.
inline bool fitcheck_box_settled(
    const RectF& box,
    const RectF& outerBox,
    float dpiScale) noexcept {
    if (!box.valid()) {
        return true;
    }
    if (box.x < 0.0f || box.y < 0.0f) {
        return false;
    }
    if (!outerBox.valid()) {
        return true;
    }
    const float safeDpi = (std::isfinite(dpiScale) && dpiScale >= 0.5f) ? dpiScale : 1.0f;
    const float ox = outerBox.x + outerBox.w * 0.5f;
    const float oy = outerBox.y + outerBox.h * 0.5f;
    const float bx = box.x + box.w * 0.5f;
    const float by = box.y + box.h * 0.5f;
    const float tolPx = 3.0f * safeDpi;
    return std::fabs(bx - ox) <= tolPx && std::fabs(by - oy) <= tolPx;
}

struct GeometryRecord {
    uint64_t token = 0;               // unique instance token
    uint64_t rootH = 0;
    uint64_t hwndToken = 0;           // opaque, never logged
    uint64_t handle = 0;
    uint32_t role = 0;
    uint64_t fingerprint = 0;
    uint32_t generation = 0;
    uint32_t instanceGeneration = 0;  // increments on recycle/reappearance
    RectF previous{};
    RectF current{};
    RectF target{};
    bool hasPrevious = false;
    bool present = true;
    bool removing = false;
    uint64_t removeStartMs = 0;
    bool newInstance = false;         // created/recycled during last update_root
};

struct RemovedOutline {
    uint64_t token = 0;
    uint64_t rootH = 0;
    RectF rect{};
    float opacity = 0.0f;
    uint64_t remainingMs = 0;
};

class GeometryStore {
public:
    void update_root(
        uint64_t rootH,
        uint64_t hwndToken,
        uint32_t generation,
        const std::vector<ElementFrameInput>& elements,
        uint64_t nowMs) noexcept {
        // HWND/root rebind invalidates the whole root first.
        if (m_rootHwnd.find(rootH) != m_rootHwnd.end() && m_rootHwnd[rootH] != hwndToken && hwndToken != 0) {
            invalidate_root(rootH);
        }
        m_rootHwnd[rootH] = hwndToken;

        std::unordered_set<Key, KeyHash> seen;
        seen.reserve(elements.size());
        uint32_t newIndex = 0;
        for (const auto& el : elements) {
            if (el.handle == 0) continue;
            Key key{ rootH, el.handle };
            seen.insert(key);
            auto it = m_records.find(key);
            const bool identityChanged = [&]() -> bool {
                if (it == m_records.end()) return true;
                const auto& rec = it->second;
                if (rec.role != el.role) return true;
                if (rec.fingerprint != 0 && el.fingerprint != 0 && rec.fingerprint != el.fingerprint) return true;
                if (rec.hwndToken != hwndToken) return true;
                return false;
            }();
            const bool wasGone = (it != m_records.end()) && (!it->second.present || it->second.removing);
            if (it == m_records.end() || identityChanged || wasGone) {
                GeometryRecord rec{};
                if (it != m_records.end()) {
                    // Preserve token continuity for same instance only; recycle/removal resets record.
                    ++m_recycleCount;
                    rec.instanceGeneration = it->second.instanceGeneration + 1u;
                    byTokenErase(it->second.token);
                    m_records.erase(it);
                } else {
                    rec.instanceGeneration = 0u;
                }
                rec.token = m_nextToken++;
                rec.rootH = rootH;
                rec.hwndToken = hwndToken;
                rec.handle = el.handle;
                rec.role = el.role;
                rec.fingerprint = el.fingerprint;
                rec.generation = generation;
                rec.current = el.measured;
                rec.target = el.measured;
                rec.previous = RectF{};
                rec.hasPrevious = false;
                rec.present = true;
                rec.removing = false;
                rec.removeStartMs = 0;
                rec.newInstance = true;
                m_records.emplace(key, rec);
                m_byToken[rec.token] = key;
                ++newIndex;
            } else {
                auto& rec = it->second;
                rec.newInstance = false;
                rec.role = el.role;
                if (el.fingerprint != 0) rec.fingerprint = el.fingerprint;
                rec.generation = generation;
                rec.hwndToken = hwndToken;
                rec.present = true;
                rec.removing = false;
                rec.removeStartMs = 0;
                if (!rects_near(rec.target, el.measured, 0.05f)) {
                    rec.previous = rec.target;
                    rec.hasPrevious = true;
                }
                rec.current = el.measured;
                rec.target = el.measured;
            }
        }

        // Elements absent from this root snapshot start the removal outline window.
        for (auto& [key, rec] : m_records) {
            if (key.rootH != rootH) continue;
            if (seen.find(key) != seen.end()) continue;
            if (rec.present || !rec.removing) {
                rec.present = false;
                if (!rec.removing) {
                    rec.removing = true;
                    rec.removeStartMs = nowMs;
                }
            }
        }

        prune(nowMs);
        enforce_bound();
    }

    void note_removed(uint64_t handle, uint64_t nowMs) noexcept {
        for (auto& [key, rec] : m_records) {
            (void)key;
            if (rec.handle != handle) continue;
            rec.present = false;
            if (!rec.removing) {
                rec.removing = true;
                rec.removeStartMs = nowMs;
            }
        }
    }

    void prune(uint64_t nowMs) noexcept {
        for (auto it = m_records.begin(); it != m_records.end();) {
            auto& rec = it->second;
            if (rec.removing && !rec.present) {
                const uint64_t elapsed = (nowMs >= rec.removeStartMs) ? (nowMs - rec.removeStartMs) : 0ull;
                if (elapsed > kRemovalOutlineMs) {
                    byTokenErase(rec.token);
                    it = m_records.erase(it);
                    continue;
                }
            }
            ++it;
        }
    }

    void invalidate_root(uint64_t rootH) noexcept {
        for (auto it = m_records.begin(); it != m_records.end();) {
            if (it->second.rootH == rootH) {
                byTokenErase(it->second.token);
                it = m_records.erase(it);
            } else {
                ++it;
            }
        }
        m_rootHwnd.erase(rootH);
        for (auto it = m_indicatorLimits.begin(); it != m_indicatorLimits.end();) {
            if (it->first.rootH == rootH) it = m_indicatorLimits.erase(it);
            else ++it;
        }
    }

    void invalidate_all() noexcept {
        m_records.clear();
        m_byToken.clear();
        m_rootHwnd.clear();
        m_indicatorLimits.clear();
    }

    // A native indicator can precede discovery of its parent button.
    RunningIndicatorLimitState& indicator_limit(uint64_t rootH, uint64_t handle) {
        const Key key{ rootH, handle };
        if (m_indicatorLimits.size() >= kMaxGeometryRecords && !m_indicatorLimits.count(key)) {
            m_indicatorLimits.erase(m_indicatorLimits.begin());
        }
        return m_indicatorLimits[key];
    }

    const GeometryRecord* find(uint64_t rootH, uint64_t handle) const noexcept {
        auto it = m_records.find(Key{ rootH, handle });
        return (it == m_records.end()) ? nullptr : &it->second;
    }

    const GeometryRecord* find_by_token(uint64_t token) const noexcept {
        auto it = m_byToken.find(token);
        if (it == m_byToken.end()) return nullptr;
        auto rit = m_records.find(it->second);
        return (rit == m_records.end()) ? nullptr : &rit->second;
    }

    std::vector<RemovedOutline> removal_outlines(uint64_t nowMs) const {
        std::vector<RemovedOutline> out;
        for (const auto& [key, rec] : m_records) {
            (void)key;
            if (!rec.removing || rec.present) continue;
            const uint64_t elapsed = (nowMs >= rec.removeStartMs) ? (nowMs - rec.removeStartMs) : 0ull;
            if (elapsed > kRemovalOutlineMs) continue;
            RemovedOutline o{};
            o.token = rec.token;
            o.rootH = rec.rootH;
            o.rect = rec.target;
            o.opacity = removal_outline_opacity(
                static_cast<float>(elapsed) / static_cast<float>(kRemovalOutlineMs));
            o.remainingMs = kRemovalOutlineMs - elapsed;
            out.push_back(o);
        }
        return out;
    }

    size_t size() const noexcept { return m_records.size(); }
    uint64_t recycle_count() const noexcept { return m_recycleCount; }

private:
    struct Key {
        uint64_t rootH = 0;
        uint64_t handle = 0;
        bool operator==(const Key& o) const noexcept { return rootH == o.rootH && handle == o.handle; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const noexcept {
            const uint64_t h = k.rootH * 0x9E3779B97F4A7C15ull ^ (k.handle + 0x9E3779B97F4A7C15ull + (k.rootH << 6) + (k.rootH >> 2));
            return static_cast<size_t>(h);
        }
    };

    void byTokenErase(uint64_t token) noexcept { m_byToken.erase(token); }

    void enforce_bound() noexcept {
        if (m_records.size() <= kMaxGeometryRecords) return;
        // Drop non-present records first (oldest removal start first).
        std::vector<std::pair<uint64_t, Key>> candidates;
        candidates.reserve(m_records.size());
        for (const auto& [key, rec] : m_records) {
            if (!rec.present || rec.removing) {
                candidates.emplace_back(rec.removeStartMs, key);
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [t, key] : candidates) {
            (void)t;
            if (m_records.size() <= kMaxGeometryRecords) break;
            auto it = m_records.find(key);
            if (it != m_records.end()) {
                byTokenErase(it->second.token);
                m_records.erase(it);
            }
        }
        if (m_records.size() <= kMaxGeometryRecords) return;
        // Still over bound with all-present records: drop oldest instance tokens first.
        std::vector<std::pair<uint64_t, Key>> byToken;
        byToken.reserve(m_records.size());
        for (const auto& [key, rec] : m_records) {
            byToken.emplace_back(rec.token, key);
        }
        std::sort(byToken.begin(), byToken.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [tok, key] : byToken) {
            if (m_records.size() <= kMaxGeometryRecords) break;
            auto it = m_records.find(key);
            if (it != m_records.end()) {
                m_byToken.erase(tok);
                m_records.erase(it);
            }
        }
    }

    std::unordered_map<Key, GeometryRecord, KeyHash> m_records;
    std::unordered_map<Key, RunningIndicatorLimitState, KeyHash> m_indicatorLimits;
    std::unordered_map<uint64_t, Key> m_byToken;
    std::unordered_map<uint64_t, uint64_t> m_rootHwnd;
    uint64_t m_nextToken = 1ull;
    uint64_t m_recycleCount = 0ull;
};

inline bool dip_values_equal(double a, double b, double eps = 0.05) noexcept {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    return std::fabs(a - b) <= eps;
}

inline int resolve_running_indicator_thickness(
    const RunningIndicatorLimitState& state,
    bool reduce,
    int reducedPx) noexcept {
    if (!reduce) return (std::max)(1, state.nativeThickPx);
    return std::clamp(reducedPx, 1, (std::max)(1, state.nativeThickPx));
}

inline double resolve_running_indicator_main_limit(
    const RunningIndicatorLimitState& state,
    double currentExplicitDips,
    double maxDips,
    double currentActualDips = -1.0) noexcept {
    if (!std::isfinite(maxDips) || maxDips <= 0.0) {
        return currentExplicitDips;
    }
    const bool owned = std::isfinite(state.appliedMainDips) && state.appliedMainDips > 0.0 &&
        dip_values_equal(currentExplicitDips, state.appliedMainDips);
    if (owned) {
        if (state.nativeMainDips < 0.0) {
            // Native Auto (NaN): release back to NaN ONLY when maxDips relaxed above
            // the previously applied cap. In steady-state (or tighter caps), keep
            // maxDips so consecutive frames never oscillate Auto(NaN) <-> maxDips.
            if (maxDips > state.appliedMainDips + 0.05) {
                return std::numeric_limits<double>::quiet_NaN();
            }
            return maxDips;
        }
        return (std::min)(state.nativeMainDips, maxDips);
    }
    if (std::isnan(currentExplicitDips)) {
        if (std::isfinite(currentActualDips) && currentActualDips > 0.0 &&
            currentActualDips <= maxDips + 0.05) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        return maxDips;
    }
    if (std::isfinite(currentExplicitDips) && currentExplicitDips > 0.5 && currentExplicitDips < maxDips - 0.05) {
        return currentExplicitDips;
    }
    return maxDips;
}

inline RunningIndicatorLimitKey make_running_indicator_limit_key(
    int circlePx,
    int targetPx,
    float deltaCenterPx,
    float scaleFactor,
    uint32_t dpi,
    uint32_t edge) noexcept {
    RunningIndicatorLimitKey key{};
    key.circlePx = circlePx;
    key.targetPx = targetPx;
    key.deltaCenterQuarterPx = std::isfinite(deltaCenterPx)
        ? static_cast<int>(std::lround(deltaCenterPx * 4.0f)) : 0;
    key.scaleFactorMilli = (std::isfinite(scaleFactor) && scaleFactor > 0.0f)
        ? static_cast<int>(std::lround(scaleFactor * 1000.0f)) : 1000;
    key.dpi = dpi;
    key.edge = edge;
    return key;
}

// Convert the safe chord to the native XAML property units.
inline double running_indicator_max_main_from_chord(int chordMaxPx, float dpiScale) noexcept {
    const float s = (std::isfinite(dpiScale) && dpiScale >= 0.5f) ? dpiScale : 1.0f;
    return (std::max)(2.0, static_cast<double>(chordMaxPx) / static_cast<double>(s));
}

inline bool running_indicator_max_main_needs_write(
    double currentMaxDips,
    double desiredDips) noexcept {
    if (!std::isfinite(desiredDips) || desiredDips <= 0.0) return false;
    return !std::isfinite(currentMaxDips) ||
        std::fabs(currentMaxDips - desiredDips) > 0.05;
}

// Stable per-circlePx limit: once written for a given circlePx, subsequent frames
// with the same circlePx reuse the applied limit instead of re-writing.
inline double resolve_running_indicator_max_main(
    const RunningIndicatorLimitState& state,
    int circlePx,
    double desiredDips) noexcept {
    if (state.appliedCirclePx == circlePx && state.appliedMaxMainDips > 0.0) {
        return state.appliedMaxMainDips;
    }
    return desiredDips;
}

// Full-key cache lookup including circlePx, target, deltaCenter, scaleFactor, dpi, edge.
inline double resolve_running_indicator_max_main(
    const RunningIndicatorLimitState& state,
    const RunningIndicatorLimitKey& key,
    double desiredDips) noexcept {
    if (state.hasAppliedKey && state.appliedKey == key && state.appliedMaxMainDips > 0.0) {
        return state.appliedMaxMainDips;
    }
    return desiredDips;
}

inline uint64_t make_transition_id(uint64_t sessionKey, uint64_t sequence) noexcept {
    uint64_t z = sessionKey + 0x9e3779b97f4a7c15ull * (sequence + 1ull);
    z = (z ^ (z >> 30ull)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27ull)) * 0x94d049bb133111ebull;
    z ^= z >> 31ull;
    return z == 0ull ? 1ull : z;
}

} // namespace roundly::tap::anim_sync
