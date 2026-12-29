#include "rgn_calculator.h"
#include "roundly_appearance.h"
#include "roundly_chrome_fit.h"
#include "roundly_visual_constants.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace roundly::tap {

namespace {

struct AxisSpan {
    float mainStart = 0.0f;
    float mainEnd = 0.0f;
    float crossStart = 0.0f;
    float crossEnd = 0.0f;
};

AxisSpan to_axis(float x, float y, float w, float h, bool vertical) noexcept {
    if (vertical) {
        return { y, y + h, x, x + w };
    }
    return { x, x + w, y, y + h };
}

AxisSpan to_axis(const Box& b, bool vertical) noexcept {
    return to_axis(b.x, b.y, b.w, b.h, vertical);
}

void from_axis(const AxisSpan& span, bool vertical, float& outX, float& outY, float& outW, float& outH) noexcept {
    if (vertical) {
        outX = span.crossStart;
        outY = span.mainStart;
        outW = std::max(0.0f, span.crossEnd - span.crossStart);
        outH = std::max(0.0f, span.mainEnd - span.mainStart);
    } else {
        outX = span.mainStart;
        outY = span.crossStart;
        outW = std::max(0.0f, span.mainEnd - span.mainStart);
        outH = std::max(0.0f, span.crossEnd - span.crossStart);
    }
}

Box visual_box_of(const MeasuredElement& el) noexcept {
    if (el.chrome.valid()) {
        return el.chrome;
    }
    return Box{ el.x, el.y, el.w, el.h };
}

Box outer_box_of(const MeasuredElement& el) noexcept {
    if (el.w > 0.5f && el.h > 0.5f) {
        return Box{ el.x, el.y, el.w, el.h };
    }
    return visual_box_of(el);
}

bool is_system_tray_kind(TaskbarElementKind kind) noexcept {
    switch (kind) {
        case TaskbarElementKind::TrayArea:
        case TaskbarElementKind::TrayIcon:
        case TaskbarElementKind::InputIndicator:
        case TaskbarElementKind::NotificationArea:
        case TaskbarElementKind::Clock:
        case TaskbarElementKind::TrayChevron:
            return true;
        default:
            return false;
    }
}

bool is_required_coverage_kind(TaskbarElementKind kind) noexcept {
    return kind == TaskbarElementKind::StartButton ||
           kind == TaskbarElementKind::AppButton ||
           is_system_tray_kind(kind);
}

bool shape_covers_element(const RoundlyShapeRect& s, const Box& vb, const Box& content) noexcept {
    if (s.w <= 0.5f || s.h <= 0.5f || !vb.valid()) {
        return false;
    }
    const float cx = vb.x + vb.w * 0.5f;
    const float cy = vb.y + vb.h * 0.5f;
    constexpr float kTol = 1.0f;
    if (cx < s.x - kTol || cx > s.x + s.w + kTol ||
        cy < s.y - kTol || cy > s.y + s.h + kTol) {
        return false;
    }
    const float ovX = std::min(vb.x + vb.w, s.x + s.w) - std::max(vb.x, s.x);
    const float ovY = std::min(vb.y + vb.h, s.y + s.h) - std::max(vb.y, s.y);
    const float minW = std::min(vb.w, s.w);
    const float minH = std::min(vb.h, s.h);
    if (ovX < minW * 0.5f - kTol || ovY < minH * 0.5f - kTol) {
        return false;
    }
    if (content.valid()) {
        const float ccx = content.x + content.w * 0.5f;
        const float ccy = content.y + content.h * 0.5f;
        if (ccx < s.x - kTol || ccx > s.x + s.w + kTol ||
            ccy < s.y - kTol || ccy > s.y + s.h + kTol) {
            return false;
        }
    }
    return true;
}

bool is_element_on_screen(
    const MeasuredElement& el,
    bool vertical,
    float mainSize,
    float crossSize) noexcept {
    if (!el.visible || el.w <= 0.5f || el.h <= 0.5f) {
        return false;
    }
    if (el.kind == TaskbarElementKind::ShowDesktop) {
        return false;
    }
    const Box vb = visual_box_of(el);
    if (!vb.valid()) {
        return false;
    }
    const AxisSpan sp = to_axis(vb, vertical);
    if (sp.mainEnd <= 0.5f || sp.mainStart >= mainSize - 0.5f ||
        sp.crossEnd <= 0.5f || sp.crossStart >= crossSize - 0.5f) {
        return false;
    }
    return true;
}

const ElementStyleParams& style_for_kind(const LayoutGeometryParams& layout, TaskbarElementKind kind) noexcept {
    switch (kind) {
        case TaskbarElementKind::StartButton:
        case TaskbarElementKind::SearchOrSystem:
            return layout.startButton;
        case TaskbarElementKind::AppButton:
            return layout.appButtons;
        case TaskbarElementKind::TrayArea:
        case TaskbarElementKind::TrayIcon:
        case TaskbarElementKind::TrayChevron:
        case TaskbarElementKind::InputIndicator:
        case TaskbarElementKind::Widgets:
            return layout.trayArea;
        case TaskbarElementKind::NotificationArea:
        case TaskbarElementKind::Clock:
            return layout.notificationArea;
        default:
            return layout.appButtons;
    }
}

const ElementStyleParams& style_for_group(const LayoutGeometryParams& layout, uint32_t groupId) noexcept {
    switch (groupId) {
        case 1: return layout.startButton;
        case 2: return layout.appButtons;
        case 4: return layout.notificationArea;
        case 3:
        case 0:
        default:
            return layout.trayArea;
    }
}

ChromeFitPlan compute_plan_for_input(const LayoutCalcInput& input, bool vertical, float mainSize, float crossSize) {
    const float dpiScale = static_cast<float>(input.dpi > 0 ? input.dpi : 96u) / 96.0f;
    std::vector<float> iconDims;
    float maxTextCross = 0.0f;
    const float halfCross = crossSize * 0.5f;

    for (const auto& el : input.elements) {
        if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;
        if (el.isText || el.kind == TaskbarElementKind::Clock) {
            if (el.content.valid()) {
                const AxisSpan cb = to_axis(el.content, vertical);
                const float widthCross = cb.crossEnd - cb.crossStart;
                const float farCross = std::max(
                    std::fabs(halfCross - cb.crossStart),
                    std::fabs(cb.crossEnd - halfCross));
                const float asymSpan = std::min(crossSize, 2.0f * farCross);
                maxTextCross = std::max(maxTextCross, std::max(widthCross, asymSpan));
            }
        } else if (!is_system_tray_kind(el.kind) && el.content.valid()) {
            const float d = std::max(el.content.w, el.content.h);
            if (d >= 12.0f) {
                iconDims.push_back(d);
            }
        }
    }

    float medianIcon = 24.0f * dpiScale;
    if (!iconDims.empty()) {
        std::sort(iconDims.begin(), iconDims.end());
        medianIcon = iconDims[iconDims.size() / 2];
    }
    return compute_chrome_fit(input.layout, input.dpi, static_cast<int>(std::lround(crossSize)), medianIcon, maxTextCross);
}

void expand_cross_bounds_for_element(
    const MeasuredElement& el,
    const ChromeFitPlan& plan,
    bool vertical,
    float crossSize,
    float& ioCrossStart,
    float& ioCrossEnd) noexcept {
    // Only SystemTray / Clock / text elements need cross-axis expansion (e.g. wide time/date
    // labels on vertical taskbars). Icon buttons (Start/Apps/Widgets) already anchor the
    // unified band and slide along the cross-axis during Win11 open/close animations; letting
    // a sliding icon widen cross bounds inflates halfBand and can collapse the Start-Apps gap.
    if (!is_system_tray_kind(el.kind) && !el.isText) {
        return;
    }
    const float padPx = 2.0f * plan.scale;
    auto include_box = [&](const Box& b, float pad) noexcept {
        if (!b.valid()) return;
        const AxisSpan sp = to_axis(b, vertical);
        if (sp.crossEnd <= 0.5f || sp.crossStart >= crossSize - 0.5f) return;
        const float lo = std::clamp(std::floor(sp.crossStart - pad), 0.0f, crossSize);
        const float hi = std::clamp(std::ceil(sp.crossEnd + pad), 0.0f, crossSize);
        if (hi > lo) {
            ioCrossStart = std::min(ioCrossStart, lo);
            ioCrossEnd = std::max(ioCrossEnd, hi);
        }
    };
    include_box(el.content, padPx);
    // Protect fitted off-center tray/clock chrome without letting unfitted 40-DIP native
    // borders override the planned ChromebookPill / Islands band thickness before chrome_fit runs.
    if ((is_system_tray_kind(el.kind) || el.isText) && el.chrome.valid()) {
        const AxisSpan chSp = to_axis(el.chrome, vertical);
        if ((chSp.crossEnd - chSp.crossStart) <= static_cast<float>(plan.bandPx) + 0.5f) {
            include_box(el.chrome, 0.0f);
        }
    }
    // P1-3: Symmetrize the expanded tray/clock cross bounds around the taskbar cross
    // center (clamped to [2 DIP, crossSize - 2 DIP]) so an asymmetric vertical Tray
    // (e.g. [8..80], center 44) becomes centered at 48 px with equal side breathing room.
    const float center = crossSize * 0.5f;
    const float halfSpan = std::max(center - ioCrossStart, ioCrossEnd - center);
    ioCrossStart = std::max(padPx, center - halfSpan);
    ioCrossEnd = std::min(crossSize - padPx, center + halfSpan);
}

void compute_unified_cross_bounds(
    const LayoutCalcInput& input,
    const ChromeFitPlan& plan,
    bool vertical,
    float mainSize,
    float crossSize,
    float& outCrossStart,
    float& outCrossEnd) {
    const float bandPx = static_cast<float>(plan.bandPx);
    std::vector<float> centers;
    centers.reserve(input.elements.size());
    for (const auto& el : input.elements) {
        if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;
        // Anchor unified band center on the outer slot box rather than inner Border#chrome so
        // mid-transition Width/Height changes on BackgroundElement cannot pull band X/Y off-center.
        const AxisSpan sp = to_axis(el.x, el.y, el.w, el.h, vertical);
        centers.push_back((sp.crossStart + sp.crossEnd) * 0.5f);
    }

    float center = crossSize * 0.5f;
    if (!centers.empty()) {
        std::sort(centers.begin(), centers.end());
        const size_t n = centers.size();
        center = (n % 2 == 1) ? centers[n / 2] : (centers[n / 2 - 1] + centers[n / 2]) * 0.5f;
    }

    const float lo = std::clamp(std::round(center - bandPx * 0.5f), 0.0f, std::max(0.0f, crossSize - bandPx));
    outCrossStart = lo;
    outCrossEnd = std::min(crossSize, lo + bandPx);
    if (outCrossEnd <= outCrossStart) {
        outCrossStart = static_cast<float>(plan.marginPx);
        outCrossEnd = std::min(crossSize, outCrossStart + bandPx);
    }
}

void resolve_shape_rounding(
    const ElementStyleParams& style,
    const LayoutGeometryParams& layout,
    const ChromeFitPlan& plan,
    float w,
    float h,
    float dpiScale,
    bool isIsland,
    bool forceCapsule,
    float& outRadius,
    float& outExp) noexcept {
    const float halfMin = std::min(w, h) * 0.5f;
    if (isIsland) {
        outRadius = std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, halfMin);
        outExp = std::clamp(layout.squircleExp, 2.0f, 16.0f);
        return;
    }
    if (forceCapsule) {
        outRadius = halfMin;
        outExp = 2.0f;
        return;
    }

    const auto shape = static_cast<ElementShapeKind>(style.shape);
    switch (shape) {
        case ElementShapeKind::Circle:
            outRadius = halfMin;
            outExp = 2.0f;
            break;
        case ElementShapeKind::Square:
            outRadius = 0.0f;
            outExp = 2.0f;
            break;
        case ElementShapeKind::Capsule:
            outRadius = halfMin;
            outExp = 2.0f;
            break;
        case ElementShapeKind::Squircle:
            outRadius = std::clamp(style.cornerRadius * dpiScale, 0.0f, halfMin);
            outExp = std::clamp(style.squircleExp > 0.0f ? style.squircleExp : layout.squircleExp, 2.0f, 16.0f);
            break;
        case ElementShapeKind::Default:
        default:
            outRadius = std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, halfMin);
            outExp = std::clamp(layout.squircleExp, 2.0f, 16.0f);
            break;
    }
}

// Protected outer bounds guarantee every native chrome slot and text/icon chord fits inside the island/pill.
// Uses actual asymmetric farCross distance from the pill's cross-axis center so off-center
// Clock/SystemTray content on vertical taskbars is never clipped by rounded corners.
std::pair<float, float> protected_main_span(
    const MeasuredElement& el,
    const LayoutGeometryParams& layout,
    const ChromeFitPlan& plan,
    bool vertical,
    float pillCrossCenter = -1.0f,
    float pillCrossHalfBand = -1.0f) noexcept {
    const AxisSpan vb = to_axis(visual_box_of(el), vertical);
    const auto mode = static_cast<LayoutMode>(layout.mode);
    const float halfBand = (pillCrossHalfBand > 0.0f)
        ? pillCrossHalfBand
        : (static_cast<float>(plan.bandPx) * 0.5f);

    auto compute_chord_margin = [&](const AxisSpan& cSpan, bool fullStadium) noexcept -> float {
        const float halfContentCross = (cSpan.crossEnd - cSpan.crossStart) * 0.5f;
        const float farCross = (pillCrossCenter >= 0.0f)
            ? std::max(halfContentCross,
                  std::max(std::fabs(pillCrossCenter - cSpan.crossStart),
                           std::fabs(cSpan.crossEnd - pillCrossCenter)))
            : halfContentCross;
        const float effHalfBand = std::max(halfBand, farCross);
        const float rChord = fullStadium
            ? effHalfBand
            : std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, effHalfBand);
        const float straightHalfCross = std::max(0.0f, effHalfBand - rChord);
        const float dy = std::clamp(farCross - straightHalfCross, 0.0f, rChord);
        float chordPad = 0.0f;
        if (dy > 0.0f && rChord > 0.0f) {
            chordPad = rChord - std::sqrt(std::max(0.0f, rChord * rChord - dy * dy));
        }
        return std::ceil(chordPad + 2.0f * plan.scale);
    };

    if (!is_system_tray_kind(el.kind)) {
        const float center = std::round((vb.mainStart + vb.mainEnd) * 0.5f);
        float lo = std::min(vb.mainStart, center - halfBand);
        float hi = std::max(vb.mainEnd, center + halfBand);
        if (mode == LayoutMode::ChromebookPill && el.content.valid()) {
            const AxisSpan cSpan = to_axis(el.content, vertical);
            const float margin = compute_chord_margin(cSpan, false);
            lo = std::min(lo, cSpan.mainStart - margin);
            hi = std::max(hi, cSpan.mainEnd + margin);
        }
        return { lo, hi };
    }

    const AxisSpan slot = to_axis(outer_box_of(el), vertical);
    float lo = std::min(slot.mainStart, vb.mainStart);
    float hi = std::max(slot.mainEnd, vb.mainEnd);

    const bool isPillFullStadium =
        (mode == LayoutMode::ChromebookPill) &&
        (static_cast<float>(plan.islandRadiusPx) >= halfBand - 0.5f);
    const bool isRoundedTrayEnd =
        isPillFullStadium ||
        (mode == LayoutMode::IndividualElements) ||
        (static_cast<ElementShapeKind>(style_for_kind(layout, el.kind).shape) == ElementShapeKind::Capsule);

    if (el.kind == TaskbarElementKind::TrayChevron) {
        const float slotCenter = std::round((slot.mainStart + slot.mainEnd) * 0.5f);
        if (isRoundedTrayEnd) {
            lo = std::min(lo, slotCenter - halfBand);
            hi = std::max(hi, slotCenter + halfBand);
        } else {
            const float capClear = std::ceil(4.0f * plan.scale);
            lo = std::min(lo, slot.mainStart - capClear);
            hi = std::max(hi, slot.mainEnd + capClear);
        }
    }

    if (el.content.valid()) {
        const AxisSpan cSpan = to_axis(el.content, vertical);
        const float margin = compute_chord_margin(cSpan, isRoundedTrayEnd);
        lo = std::min(lo, cSpan.mainStart - margin);
        hi = std::max(hi, cSpan.mainEnd + margin);
    }
    return { lo, hi };
}

struct IslandBox {
    uint32_t groupId = 0;
    float mainStart = 0.0f;
    float mainEnd = 0.0f;
    float crossStart = 0.0f;
    float crossEnd = 0.0f;
    uint32_t flags = kShapeFlagIsland;
};

std::vector<IslandBox> build_islands(
    const LayoutCalcInput& input,
    const ChromeFitPlan& plan,
    bool vertical,
    float mainSize,
    float crossSize) {
    float crossStart = 0.0f;
    float crossEnd = crossSize;
    compute_unified_cross_bounds(input, plan, vertical, mainSize, crossSize, crossStart, crossEnd);

    const float rawGapDips =
        (std::isfinite(input.layout.islandGap) && input.layout.islandGap >= 0.0f)
            ? input.layout.islandGap
            : kMinIslandGapDips;
    const float requestedGapPx = rawGapDips * plan.scale;
    const float minGap = kMinIslandGapDips * plan.scale;
    const bool splitClockIsland = roundly::should_split_clock_island(input.layout, input.edge);

    struct GroupAcc {
        float minMain = std::numeric_limits<float>::max();
        float maxMain = std::numeric_limits<float>::lowest();
        float minCross = 0.0f;
        float maxCross = 0.0f;
        bool hovered = false;
        bool active = false;
        bool textCorridor = false;
        bool hasAny = false;
    };
    std::map<uint32_t, GroupAcc> groups;

    // Pass 1: resolve actual cross-axis bounds [minCross, maxCross] per island group so
    // off-center Clock / SystemTray content is never clipped under tight or Airy margins.
    for (const auto& el : input.elements) {
        if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;
        uint32_t gid = RgnCalculator::element_group_id(el.kind);
        if (splitClockIsland && el.kind == TaskbarElementKind::Clock) {
            gid = 4u; // Split Clock into candidate separate island horizontally when Islands contract allows
        }
        auto& g = groups[gid];
        if (!g.hasAny) {
            g.minCross = crossStart;
            g.maxCross = crossEnd;
            g.hasAny = true;
        }
        expand_cross_bounds_for_element(el, plan, vertical, crossSize, g.minCross, g.maxCross);
    }

    // On vertical edges, align all Islands (Start, Apps, Tray) to one unified column
    // width so the upper icon islands and lower SystemTray share identical left/right
    // glass edges instead of stepping narrower -> wider.
    if (vertical && groups.size() >= 2) {
        float colMinCross = crossSize;
        float colMaxCross = 0.0f;
        for (const auto& [gid, acc] : groups) {
            (void)gid;
            if (!acc.hasAny) continue;
            colMinCross = std::min(colMinCross, acc.minCross);
            colMaxCross = std::max(colMaxCross, acc.maxCross);
        }
        if (colMaxCross > colMinCross) {
            for (auto& [gid, acc] : groups) {
                (void)gid;
                if (!acc.hasAny) continue;
                acc.minCross = colMinCross;
                acc.maxCross = colMaxCross;
            }
        }
    }

    // Pass 2: compute main-axis spans using each island's real cross-axis center & half-band.
    // On vertical edges, cap non-tray main-axis half-band at the chrome band half-width so
    // unifying Start/Apps to a wider Tray column never inflates their vertical span or
    // collapses the Start <-> Apps island gap.
    for (const auto& el : input.elements) {
        if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;
        uint32_t gid = RgnCalculator::element_group_id(el.kind);
        if (splitClockIsland && el.kind == TaskbarElementKind::Clock) {
            gid = 4u;
        }
        auto& g = groups[gid];
        const float groupCrossCenter = (g.minCross + g.maxCross) * 0.5f;
        const float groupHalfBand = (g.maxCross - g.minCross) * 0.5f;
        const float mainHalfBand = (vertical && gid != 3u && gid != 4u)
            ? std::min(groupHalfBand, static_cast<float>(plan.bandPx) * 0.5f)
            : groupHalfBand;
        const auto [pLo, pHi] = protected_main_span(
            el, input.layout, plan, vertical, groupCrossCenter, mainHalfBand);
        g.minMain = std::min(g.minMain, pLo);
        g.maxMain = std::max(g.maxMain, pHi);
        g.hovered = g.hovered || el.hovered;
        g.active = g.active || el.active;
        g.textCorridor = g.textCorridor || is_system_tray_kind(el.kind);
    }

    std::vector<IslandBox> islands;
    islands.reserve(groups.size());
    for (const auto& [gid, acc] : groups) {
        if (!acc.hasAny) continue;
        float s = std::clamp(acc.minMain, 0.0f, std::max(0.0f, mainSize - 1.0f));
        float e = std::clamp(acc.maxMain, s + 1.0f, mainSize);

        IslandBox box{};
        box.groupId = gid;
        box.mainStart = s;
        box.mainEnd = e;
        box.crossStart = std::clamp(acc.minCross, 0.0f, std::max(0.0f, crossSize - 1.0f));
        box.crossEnd = std::clamp(acc.maxCross, box.crossStart + 1.0f, crossSize);
        box.flags = kShapeFlagIsland;
        if (acc.hovered) box.flags |= kShapeFlagHovered;
        if (acc.active) box.flags |= kShapeFlagActive;
        if (acc.textCorridor) box.flags |= kShapeFlagTextCorridor;
        islands.push_back(box);
    }

    if (islands.empty() && mainSize > 0.0f && crossSize > 0.0f) {
        const float clampLo = std::clamp(input.layout.outerMarginEnds * plan.scale, 0.0f, mainSize * 0.45f);
        const float clampHi = std::max(clampLo + 1.0f, mainSize - clampLo);
        IslandBox box{};
        box.groupId = 2;
        box.mainStart = clampLo;
        box.mainEnd = clampHi;
        box.crossStart = crossStart;
        box.crossEnd = crossEnd;
        box.flags = kShapeFlagIsland;
        islands.push_back(box);
    }

    std::sort(islands.begin(), islands.end(), [](const IslandBox& a, const IslandBox& b) {
        if (a.mainStart != b.mainStart) return a.mainStart < b.mainStart;
        return a.groupId < b.groupId;
    });

    // Apply optional tray padding only when it does not intrude into requested islandGap
    const float desiredGap = std::max(minGap, requestedGapPx);
    const float trayPad = std::max(0.0f, (input.layout.trayArea.padding - 2.0f) * plan.scale);
    if (trayPad > 0.01f) {
        for (size_t i = 0; i < islands.size(); ++i) {
            if (islands[i].groupId != 3u) continue;
            float leftRoom = islands[i].mainStart;
            if (i > 0) {
                leftRoom = std::max(0.0f, islands[i].mainStart - islands[i - 1].mainEnd - desiredGap);
            }
            float rightRoom = std::max(0.0f, mainSize - islands[i].mainEnd);
            if (i + 1 < islands.size()) {
                rightRoom = std::max(0.0f, islands[i + 1].mainStart - islands[i].mainEnd - desiredGap);
            }
            const float padL = std::min(trayPad, leftRoom);
            const float padR = std::min(trayPad, rightRoom);
            islands[i].mainStart = std::max(0.0f, islands[i].mainStart - padL);
            islands[i].mainEnd = std::min(mainSize, islands[i].mainEnd + padR);
        }
    }

    // Protected boxes are never trimmed; merge adjacent islands when separation is too tight.
    // For horizontal Linux Islands Clock split (gid 4), require enough space (~85% of requested islandGap).
    if (islands.size() >= 2) {
        std::vector<IslandBox> merged;
        merged.reserve(islands.size());
        merged.push_back(islands[0]);
        for (size_t i = 1; i < islands.size(); ++i) {
            IslandBox& prev = merged.back();
            const IslandBox& cur = islands[i];
            const bool isClockPair = (prev.groupId == 3u && cur.groupId == 4u) || (prev.groupId == 4u && cur.groupId == 3u);
            const bool isStartAppsPair =
                (prev.groupId == 1u && cur.groupId == 2u) || (prev.groupId == 2u && cur.groupId == 1u);
            const float pairThreshold = isClockPair
                ? std::max(minGap, requestedGapPx * 0.85f)
                : (isStartAppsPair
                    ? std::max(minGap, requestedGapPx * 0.70f)
                    : minGap);
            if ((cur.mainStart - prev.mainEnd) < pairThreshold) {
                prev.mainEnd = std::max(prev.mainEnd, cur.mainEnd);
                prev.crossStart = std::min(prev.crossStart, cur.crossStart);
                prev.crossEnd = std::max(prev.crossEnd, cur.crossEnd);
                prev.flags |= (cur.flags & (kShapeFlagHovered | kShapeFlagActive | kShapeFlagTextCorridor));
                if (isClockPair) {
                    prev.groupId = 3u;
                }
            } else {
                merged.push_back(cur);
            }
        }
        islands = std::move(merged);
    }

    return islands;
}

std::vector<RoundlyShapeRect> build_element_shapes(
    const LayoutCalcInput& input,
    const ChromeFitPlan& plan,
    bool vertical,
    float mainSize,
    float crossSize) {
    float crossStart = 0.0f;
    float crossEnd = crossSize;
    compute_unified_cross_bounds(input, plan, vertical, mainSize, crossSize, crossStart, crossEnd);
    const float crossCenter = (crossStart + crossEnd) * 0.5f;

    std::vector<RoundlyShapeRect> shapes;
    shapes.reserve(input.elements.size() + 1);

    bool hasTray = false;
    AxisSpan trayUnion{};
    trayUnion.crossStart = crossStart;
    trayUnion.crossEnd = crossEnd;
    bool trayHovered = false;
    bool trayActive = false;

    for (const auto& el : input.elements) {
        if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;
        if (is_system_tray_kind(el.kind)) {
            expand_cross_bounds_for_element(el, plan, vertical, crossSize, trayUnion.crossStart, trayUnion.crossEnd);
        }
    }
    const float trayCrossCenter = (trayUnion.crossStart + trayUnion.crossEnd) * 0.5f;
    const float trayHalfBand = (trayUnion.crossEnd - trayUnion.crossStart) * 0.5f;

    for (const auto& el : input.elements) {
        if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;

        if (is_system_tray_kind(el.kind)) {
            const auto [pLo, pHi] = protected_main_span(
                el, input.layout, plan, vertical, trayCrossCenter, trayHalfBand);
            if (!hasTray) {
                trayUnion.mainStart = pLo;
                trayUnion.mainEnd = pHi;
                hasTray = true;
            } else {
                trayUnion.mainStart = std::min(trayUnion.mainStart, pLo);
                trayUnion.mainEnd = std::max(trayUnion.mainEnd, pHi);
            }
            trayHovered = trayHovered || el.hovered;
            trayActive = trayActive || el.active;
            continue;
        }

        const auto& st = style_for_kind(input.layout, el.kind);
        const auto kindShape = static_cast<ElementShapeKind>(st.shape);
        const Box vb = visual_box_of(el);
        const AxisSpan vbSpan = to_axis(vb, vertical);
        const float centerMain = std::round((vbSpan.mainStart + vbSpan.mainEnd) * 0.5f);

        const float diam = static_cast<float>(plan.bandPx);
        const float vbMain = vbSpan.mainEnd - vbSpan.mainStart;
        const bool isWideCapsule = !el.isText &&
            (vbMain > diam * 1.35f) &&
            (el.kind == TaskbarElementKind::Widgets || kindShape != ElementShapeKind::Circle);
        const float len = (el.isText || isWideCapsule) ? std::max(diam, vbMain) : diam;
        AxisSpan sp{};
        sp.mainStart = std::clamp(centerMain - len * 0.5f, 0.0f, std::max(0.0f, mainSize - len));
        sp.mainEnd = std::min(mainSize, sp.mainStart + len);
        // Align circle/element cross-axis center to the measured slot center, clamped safely
        // inside the taskbar cross band with a >= 4 px edge margin. Native vertical taskbars
        // offset icons/BackgroundElement inside the slot; anchoring on the measured box keeps
        // glass circles centered on icons and keeps protected boxes inside the actual plan.
        const float measuredCrossCenter = vb.valid()
            ? ((vbSpan.crossStart + vbSpan.crossEnd) * 0.5f)
            : crossCenter;
        float shapeCrossStart = std::round(measuredCrossCenter - diam * 0.5f);
        constexpr float kCrossEdgeMarginPx = 4.0f;
        const float maxCrossStart = crossSize - diam - kCrossEdgeMarginPx;
        if (maxCrossStart >= kCrossEdgeMarginPx) {
            shapeCrossStart = std::clamp(shapeCrossStart, kCrossEdgeMarginPx, maxCrossStart);
        } else {
            shapeCrossStart = std::clamp(shapeCrossStart, 0.0f, std::max(0.0f, crossSize - diam));
        }
        sp.crossStart = shapeCrossStart;
        sp.crossEnd = sp.crossStart + diam;

        RoundlyShapeRect r{};
        from_axis(sp, vertical, r.x, r.y, r.w, r.h);
        if (isWideCapsule) {
            r.cornerRadius = diam * 0.5f;
            r.squircleExp = 2.0f;
        } else if (kindShape == ElementShapeKind::Circle) {
            r.w = diam;
            r.h = diam;
            r.cornerRadius = diam * 0.5f;
            r.squircleExp = 2.0f;
        } else {
            resolve_shape_rounding(st, input.layout, plan, r.w, r.h, plan.scale, false, el.isText, r.cornerRadius, r.squircleExp);
        }
        r.groupId = RgnCalculator::element_group_id(el.kind);
        r.flags = kShapeFlagElement;
        if (is_system_tray_kind(el.kind)) r.flags |= kShapeFlagTextCorridor;
        if (el.hovered) r.flags |= kShapeFlagHovered;
        if (el.active) r.flags |= kShapeFlagActive;
        shapes.push_back(r);
    }

    if (hasTray) {
        AxisSpan sysSpan{};
        sysSpan.mainStart = std::clamp(trayUnion.mainStart, 0.0f, std::max(0.0f, mainSize - 1.0f));
        sysSpan.mainEnd = std::clamp(trayUnion.mainEnd, sysSpan.mainStart + 1.0f, mainSize);
        sysSpan.crossStart = std::clamp(trayUnion.crossStart, 0.0f, std::max(0.0f, crossSize - 1.0f));
        sysSpan.crossEnd = std::clamp(trayUnion.crossEnd, sysSpan.crossStart + 1.0f, crossSize);

        RoundlyShapeRect r{};
        from_axis(sysSpan, vertical, r.x, r.y, r.w, r.h);
        resolve_shape_rounding(
            input.layout.trayArea, input.layout, plan, r.w, r.h, plan.scale, false, true, r.cornerRadius, r.squircleExp);
        r.groupId = 3;
        r.flags = kShapeFlagElement | kShapeFlagIsland | kShapeFlagTextCorridor;
        if (trayHovered) r.flags |= kShapeFlagHovered;
        if (trayActive) r.flags |= kShapeFlagActive;
        shapes.push_back(r);
    }

    std::sort(shapes.begin(), shapes.end(), [vertical](const RoundlyShapeRect& a, const RoundlyShapeRect& b) {
        return vertical ? (a.y < b.y) : (a.x < b.x);
    });

    // Separate overlapping non-merged neighbor shapes symmetrically only without shrinking below protected center.
    if (shapes.size() >= 2) {
        const float minGap = std::max(2.0f, 1.0f * plan.scale);
        for (size_t i = 0; i + 1 < shapes.size(); ++i) {
            AxisSpan sa = to_axis(shapes[i].x, shapes[i].y, shapes[i].w, shapes[i].h, vertical);
            AxisSpan sb = to_axis(shapes[i + 1].x, shapes[i + 1].y, shapes[i + 1].w, shapes[i + 1].h, vertical);
            if ((sb.mainStart - sa.mainEnd) < minGap) {
                const float mid = std::round((sa.mainEnd + sb.mainStart) * 0.5f);
                const float halfG = std::ceil(minGap * 0.5f);
                const float newAEnd = mid - halfG;
                const float newBStart = mid + halfG;
                if (newAEnd > sa.mainStart + 8.0f && newBStart < sb.mainEnd - 8.0f) {
                    const auto adjust_shape_span = [&](RoundlyShapeRect& s, float nStart, float nEnd) {
                        const bool isCir = (std::fabs(s.w - s.h) <= 1.0f) && (s.cornerRadius >= std::min(s.w, s.h) * 0.48f);
                        AxisSpan ax = to_axis(s.x, s.y, s.w, s.h, vertical);
                        ax.mainStart = nStart;
                        ax.mainEnd = nEnd;
                        if (isCir) {
                            const float newDiam = std::max(8.0f, nEnd - nStart);
                            const float cc = (ax.crossStart + ax.crossEnd) * 0.5f;
                            ax.crossStart = std::round(cc - newDiam * 0.5f);
                            ax.crossEnd = ax.crossStart + newDiam;
                            ax.mainEnd = ax.mainStart + newDiam;
                        }
                        from_axis(ax, vertical, s.x, s.y, s.w, s.h);
                        s.cornerRadius = isCir
                            ? (std::min(s.w, s.h) * 0.5f)
                            : std::min(s.cornerRadius, std::min(s.w, s.h) * 0.5f);
                    };
                    adjust_shape_span(shapes[i], sa.mainStart, newAEnd);
                    adjust_shape_span(shapes[i + 1], newBStart, sb.mainEnd);
                }
            }
        }
    }

    // Enforce kMaxShapes (64) cap by merging adjacent AppButtons first (never dropping Tray or last buttons)
    while (shapes.size() > kMaxShapes) {
        size_t mergeIdx = shapes.size();
        float bestGap = std::numeric_limits<float>::max();
        auto find_pair = [&](bool appsOnly, bool excludeTray) {
            mergeIdx = shapes.size();
            bestGap = std::numeric_limits<float>::max();
            for (size_t i = 0; i + 1 < shapes.size(); ++i) {
                if (appsOnly && (shapes[i].groupId != 2u || shapes[i + 1].groupId != 2u)) continue;
                if (excludeTray && (shapes[i].groupId == 3u || shapes[i + 1].groupId == 3u)) continue;
                const AxisSpan sa = to_axis(shapes[i].x, shapes[i].y, shapes[i].w, shapes[i].h, vertical);
                const AxisSpan sb = to_axis(shapes[i + 1].x, shapes[i + 1].y, shapes[i + 1].w, shapes[i + 1].h, vertical);
                const float g = sb.mainStart - sa.mainEnd;
                if (g < bestGap) {
                    bestGap = g;
                    mergeIdx = i;
                }
            }
        };
        find_pair(true, true);
        if (mergeIdx >= shapes.size()) find_pair(false, true);
        if (mergeIdx >= shapes.size()) find_pair(false, false);
        if (mergeIdx >= shapes.size()) break;

        RoundlyShapeRect& dst = shapes[mergeIdx];
        const RoundlyShapeRect& src = shapes[mergeIdx + 1];
        const float x0 = std::min(dst.x, src.x);
        const float y0 = std::min(dst.y, src.y);
        const float x1 = std::max(dst.x + dst.w, src.x + src.w);
        const float y1 = std::max(dst.y + dst.h, src.y + src.h);
        dst.x = x0;
        dst.y = y0;
        dst.w = x1 - x0;
        dst.h = y1 - y0;
        dst.cornerRadius = std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, std::min(dst.w, dst.h) * 0.5f);
        dst.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
        dst.flags = (dst.flags | src.flags | kShapeFlagIsland);
        shapes.erase(shapes.begin() + static_cast<ptrdiff_t>(mergeIdx + 1));
    }

    return shapes;
}

void mark_tight_neighbor_bleed_flags(
    RoundlyLayoutFrame& frame,
    bool vertical,
    float dpiScale,
    bool enforcePerShapeNoBleed = true) noexcept {
    if (!enforcePerShapeNoBleed || frame.shapeCount < 2) {
        return;
    }

    const float guard = std::ceil(kVisualBleedDips * dpiScale);
    const float minClickPx = std::ceil(kMinClickThroughDips * dpiScale);
    const float bleedThreshold = 2.0f * guard + minClickPx;

    std::vector<uint32_t> order;
    order.reserve(frame.shapeCount);
    for (uint32_t i = 0; i < frame.shapeCount; ++i) {
        order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        return vertical
            ? (frame.shapes[a].y < frame.shapes[b].y)
            : (frame.shapes[a].x < frame.shapes[b].x);
    });

    for (size_t i = 0; i + 1 < order.size(); ++i) {
        RoundlyShapeRect& a = frame.shapes[order[i]];
        RoundlyShapeRect& b = frame.shapes[order[i + 1]];
        const AxisSpan sa = to_axis(a.x, a.y, a.w, a.h, vertical);
        const AxisSpan sb = to_axis(b.x, b.y, b.w, b.h, vertical);
        const float gap = sb.mainStart - sa.mainEnd;
        if (gap < bleedThreshold) {
            a.flags |= kShapeFlagNoBleed;
            b.flags |= kShapeFlagNoBleed;
        }
    }
}

HRGN make_rectangular_guard_region(
    const RECT& rc,
    TaskbarEdge edge,
    bool fittsEdgeExtend,
    int winW,
    int winH) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return nullptr;

    HRGN baseRgn = CreateRectRgn(rc.left, rc.top, rc.right, rc.bottom);
    if (!baseRgn) return nullptr;

    if (!fittsEdgeExtend) {
        return baseRgn;
    }

    RECT edgeStrip = rc;
    switch (edge) {
        case TaskbarEdge::Bottom:
            edgeStrip.top = (rc.top + rc.bottom) / 2;
            edgeStrip.bottom = winH;
            break;
        case TaskbarEdge::Top:
            edgeStrip.top = 0;
            edgeStrip.bottom = (rc.top + rc.bottom + 1) / 2;
            break;
        case TaskbarEdge::Left:
            edgeStrip.left = 0;
            edgeStrip.right = (rc.left + rc.right + 1) / 2;
            break;
        case TaskbarEdge::Right:
            edgeStrip.left = (rc.left + rc.right) / 2;
            edgeStrip.right = winW;
            break;
    }

    if (HRGN edgeRgn = CreateRectRgn(edgeStrip.left, edgeStrip.top, edgeStrip.right, edgeStrip.bottom)) {
        CombineRgn(baseRgn, baseRgn, edgeRgn, RGN_OR);
        DeleteObject(edgeRgn);
    }
    return baseRgn;
}

} // namespace

float RgnCalculator::compute_taskbar_thickness_dips(TaskbarSizeMode mode, float customThicknessPx) noexcept {
    switch (mode) {
        case TaskbarSizeMode::Compact:  return 36.0f;
        case TaskbarSizeMode::Standard: return 48.0f;
        case TaskbarSizeMode::Spacious: return 60.0f;
        case TaskbarSizeMode::Custom:   return std::clamp(customThicknessPx, 28.0f, 96.0f);
        default:                        return 48.0f;
    }
}

uint32_t RgnCalculator::element_group_id(TaskbarElementKind kind) noexcept {
    switch (kind) {
        case TaskbarElementKind::Widgets:          return 0;
        case TaskbarElementKind::StartButton:
        case TaskbarElementKind::SearchOrSystem:   return 1;
        case TaskbarElementKind::AppButton:        return 2;
        case TaskbarElementKind::TrayArea:
        case TaskbarElementKind::TrayIcon:
        case TaskbarElementKind::InputIndicator:
        case TaskbarElementKind::NotificationArea:
        case TaskbarElementKind::Clock:
        case TaskbarElementKind::TrayChevron:      return 3;
        case TaskbarElementKind::ShowDesktop:      return 4;
        default:                                   return 2;
    }
}

const ElementStyleParams& RgnCalculator::style_for_kind(
    const LayoutGeometryParams& layout,
    TaskbarElementKind kind) noexcept {
    return roundly::tap::style_for_kind(layout, kind);
}

const ElementStyleParams& RgnCalculator::style_for_group(
    const LayoutGeometryParams& layout,
    uint32_t groupId) noexcept {
    return roundly::tap::style_for_group(layout, groupId);
}

std::pair<float, float> RgnCalculator::compute_protected_main_span(
    const MeasuredElement& el,
    const LayoutGeometryParams& layout,
    const ChromeFitPlan& plan,
    bool vertical,
    float pillCrossCenter,
    float pillCrossHalfBand) noexcept {
    return protected_main_span(el, layout, plan, vertical, pillCrossCenter, pillCrossHalfBand);
}

RoundlyLayoutFrame RgnCalculator::compute_layout_frame(const LayoutCalcInput& input) {
    RoundlyLayoutFrame frame{};
    frame.protocolVersion = kProtocolVersion;
    frame.monitorIndex = input.monitorIndex;
    frame.edge = static_cast<uint32_t>(input.edge);
    frame.dpi = input.dpi > 0 ? input.dpi : 96u;
    frame.widthPx = input.widthPx;
    frame.heightPx = input.heightPx;
    frame.cursorX = input.cursorX;
    frame.cursorY = input.cursorY;
    frame.shapeCount = 0;

    if (input.widthPx == 0 || input.heightPx == 0) {
        return frame;
    }

    const bool vertical = is_vertical_edge(input.edge);
    const float mainSize = static_cast<float>(vertical ? input.heightPx : input.widthPx);
    const float crossSize = static_cast<float>(vertical ? input.widthPx : input.heightPx);
    const ChromeFitPlan plan = compute_plan_for_input(input, vertical, mainSize, crossSize);
    const auto mode = static_cast<LayoutMode>(input.layout.mode);

    auto append_shape = [&](const RoundlyShapeRect& raw) {
        if (frame.shapeCount >= kMaxShapes || raw.w <= 0.5f || raw.h <= 0.5f) {
            return;
        }
        RoundlyShapeRect s = raw;
        s.x = std::round(s.x);
        s.y = std::round(s.y);
        s.w = std::max(1.0f, std::round(s.w));
        s.h = std::max(1.0f, std::round(s.h));
        s.cornerRadius = std::clamp(std::round(s.cornerRadius), 0.0f, std::min(s.w, s.h) * 0.5f);
        frame.shapes[frame.shapeCount++] = s;
    };

    if (mode == LayoutMode::Docked) {
        RoundlyShapeRect full{};
        full.x = 0.0f;
        full.y = 0.0f;
        full.w = static_cast<float>(input.widthPx);
        full.h = static_cast<float>(input.heightPx);
        full.cornerRadius = 0.0f;
        full.squircleExp = 2.0f;
        full.groupId = 0;
        full.flags = kShapeFlagIsland;
        append_shape(full);
        return frame;
    }

    if (mode == LayoutMode::ChromebookPill) {
        float crossStart = 0.0f;
        float crossEnd = crossSize;
        compute_unified_cross_bounds(input, plan, vertical, mainSize, crossSize, crossStart, crossEnd);

        float pillCrossStart = crossStart;
        float pillCrossEnd = crossEnd;
        for (const auto& el : input.elements) {
            if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;
            expand_cross_bounds_for_element(el, plan, vertical, crossSize, pillCrossStart, pillCrossEnd);
        }
        const float pillCrossCenter = (pillCrossStart + pillCrossEnd) * 0.5f;
        const float pillHalfBand = (pillCrossEnd - pillCrossStart) * 0.5f;

        float minMain = std::numeric_limits<float>::max();
        float maxMain = std::numeric_limits<float>::lowest();
        bool hasAny = false;
        float topClusterEnd = std::numeric_limits<float>::lowest();
        float trayClusterStart = std::numeric_limits<float>::max();
        bool hasTopCluster = false;
        bool hasTrayCluster = false;
        for (const auto& el : input.elements) {
            if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;
            const auto [pLo, pHi] = protected_main_span(
                el, input.layout, plan, vertical, pillCrossCenter, pillHalfBand);
            minMain = std::min(minMain, pLo);
            maxMain = std::max(maxMain, pHi);
            hasAny = true;
            if (is_system_tray_kind(el.kind)) {
                trayClusterStart = std::min(trayClusterStart, pLo);
                hasTrayCluster = true;
            } else {
                topClusterEnd = std::max(topClusterEnd, pHi);
                hasTopCluster = true;
            }
        }

        // Vertical taskbars put apps at the top and the tray at the bottom. A single capsule
        // across a large empty desktop gap (> 3x band thickness) becomes an empty pipe, so
        // decompose into clean Islands capsules instead.
        if (vertical && hasTopCluster && hasTrayCluster &&
            (trayClusterStart - topClusterEnd) > 3.0f * static_cast<float>(plan.bandPx)) {
            auto islands = build_islands(input, plan, vertical, mainSize, crossSize);
            for (const auto& isl : islands) {
                RoundlyShapeRect s{};
                AxisSpan sp{ isl.mainStart, isl.mainEnd, isl.crossStart, isl.crossEnd };
                from_axis(sp, vertical, s.x, s.y, s.w, s.h);
                s.cornerRadius = std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, std::min(s.w, s.h) * 0.5f);
                s.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
                s.groupId = isl.groupId;
                s.flags = isl.flags;
                append_shape(s);
            }
            rgn_ensure_covers_required_elements(input, frame);
            return frame;
        }

        AxisSpan pill{};
        if (hasAny) {
            pill.mainStart = std::clamp(minMain, 0.0f, std::max(0.0f, mainSize - 1.0f));
            pill.mainEnd = std::clamp(maxMain, pill.mainStart + 1.0f, mainSize);
        } else {
            const float clampLo = std::clamp(input.layout.outerMarginEnds * plan.scale, 0.0f, mainSize * 0.45f);
            pill.mainStart = clampLo;
            pill.mainEnd = std::max(clampLo + 1.0f, mainSize - clampLo);
        }
        pill.crossStart = std::clamp(pillCrossStart, 0.0f, std::max(0.0f, crossSize - 1.0f));
        pill.crossEnd = std::clamp(pillCrossEnd, pill.crossStart + 1.0f, crossSize);

        RoundlyShapeRect s{};
        from_axis(pill, vertical, s.x, s.y, s.w, s.h);
        const float halfThick = std::min(s.w, s.h) * 0.5f;
        const float requestedR = (std::isfinite(input.layout.capsuleCornerRadius) && input.layout.capsuleCornerRadius > 0.0f)
            ? (input.layout.capsuleCornerRadius * plan.scale)
            : 0.0f;
        if (requestedR < halfThick - 0.5f) {
            s.cornerRadius = std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, halfThick);
            s.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
        } else {
            s.cornerRadius = halfThick;
            s.squircleExp = 2.0f;
        }
        s.groupId = 0;
        s.flags = kShapeFlagIsland;
        append_shape(s);
        rgn_ensure_covers_required_elements(input, frame);
        return frame;
    }

    if (mode == LayoutMode::Islands) {
        auto islands = build_islands(input, plan, vertical, mainSize, crossSize);
        for (const auto& isl : islands) {
            RoundlyShapeRect s{};
            AxisSpan sp{ isl.mainStart, isl.mainEnd, isl.crossStart, isl.crossEnd };
            from_axis(sp, vertical, s.x, s.y, s.w, s.h);
            s.cornerRadius = std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, std::min(s.w, s.h) * 0.5f);
            s.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
            s.groupId = isl.groupId;
            s.flags = isl.flags;
            append_shape(s);
        }

        const bool wantElementShapes =
            input.layout.startButton.showOwnBackdrop != 0 ||
            input.layout.appButtons.showOwnBackdrop != 0 ||
            input.layout.trayArea.showOwnBackdrop != 0 ||
            input.layout.notificationArea.showOwnBackdrop != 0;
        if (wantElementShapes && frame.shapeCount < kMaxShapes) {
            auto elems = build_element_shapes(input, plan, vertical, mainSize, crossSize);
            for (const auto& elShape : elems) {
                const auto& st = style_for_group(input.layout, elShape.groupId);
                if (st.showOwnBackdrop != 0) {
                    append_shape(elShape);
                }
            }
        }
        rgn_ensure_covers_required_elements(input, frame);
        mark_tight_neighbor_bleed_flags(frame, vertical, plan.scale, input.layout.clickThroughBetweenIcons != 0);
        return frame;
    }

    // LayoutMode::IndividualElements
    auto elems = build_element_shapes(input, plan, vertical, mainSize, crossSize);
    for (const auto& elShape : elems) {
        append_shape(elShape);
    }
    if (frame.shapeCount == 0) {
        auto islands = build_islands(input, plan, vertical, mainSize, crossSize);
        for (const auto& isl : islands) {
            RoundlyShapeRect s{};
            AxisSpan sp{ isl.mainStart, isl.mainEnd, isl.crossStart, isl.crossEnd };
            from_axis(sp, vertical, s.x, s.y, s.w, s.h);
            s.cornerRadius = std::clamp(static_cast<float>(plan.islandRadiusPx), 0.0f, std::min(s.w, s.h) * 0.5f);
            s.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
            s.groupId = isl.groupId;
            s.flags = isl.flags;
            append_shape(s);
        }
    }

    rgn_ensure_covers_required_elements(input, frame);
    mark_tight_neighbor_bleed_flags(frame, vertical, plan.scale, input.layout.clickThroughBetweenIcons != 0);
    return frame;
}

bool RgnCalculator::rgn_ensure_covers_required_elements(
    const LayoutCalcInput& input,
    RoundlyLayoutFrame& frame) noexcept {
    try {
        if (input.widthPx == 0 || input.heightPx == 0) {
            return false;
        }
        const bool vertical = is_vertical_edge(input.edge);
        const float mainSize = static_cast<float>(vertical ? input.heightPx : input.widthPx);
        const float crossSize = static_cast<float>(vertical ? input.widthPx : input.heightPx);
        const float winW = static_cast<float>(input.widthPx);
        const float winH = static_cast<float>(input.heightPx);

        if (frame.shapeCount > kMaxShapes) {
            frame.shapeCount = kMaxShapes;
        }

        bool modified = false;
        bool planReady = false;
        ChromeFitPlan plan{};
        float bandCrossStart = 0.0f;
        float bandCrossEnd = crossSize;

        auto ensure_plan = [&]() {
            if (!planReady) {
                plan = compute_plan_for_input(input, vertical, mainSize, crossSize);
                compute_unified_cross_bounds(input, plan, vertical, mainSize, crossSize, bandCrossStart, bandCrossEnd);
                planReady = true;
            }
        };

        for (const auto& el : input.elements) {
            if (!is_required_coverage_kind(el.kind)) continue;
            if (!is_element_on_screen(el, vertical, mainSize, crossSize)) continue;

            const Box rawVb = visual_box_of(el);
            const float x0 = std::clamp(rawVb.x, 0.0f, winW);
            const float y0 = std::clamp(rawVb.y, 0.0f, winH);
            const float x1 = std::clamp(rawVb.x + rawVb.w, 0.0f, winW);
            const float y1 = std::clamp(rawVb.y + rawVb.h, 0.0f, winH);
            if (x1 - x0 <= 0.5f || y1 - y0 <= 0.5f) continue;

            const Box clampedVb{ x0, y0, x1 - x0, y1 - y0 };
            Box clampedContent{};
            if ((is_system_tray_kind(el.kind) || el.isText) && el.content.valid()) {
                const float cx0 = std::clamp(el.content.x, 0.0f, winW);
                const float cy0 = std::clamp(el.content.y, 0.0f, winH);
                const float cx1 = std::clamp(el.content.x + el.content.w, 0.0f, winW);
                const float cy1 = std::clamp(el.content.y + el.content.h, 0.0f, winH);
                if (cx1 - cx0 > 0.5f && cy1 - cy0 > 0.5f) {
                    clampedContent = Box{ cx0, cy0, cx1 - cx0, cy1 - cy0 };
                }
            }

            bool covered = false;
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                if (shape_covers_element(frame.shapes[i], clampedVb, clampedContent)) {
                    covered = true;
                    break;
                }
            }
            if (covered) continue;

            ensure_plan();
            const auto [pLo, pHi] = protected_main_span(el, input.layout, plan, vertical);
            const AxisSpan vbSpan = to_axis(clampedVb, vertical);
            AxisSpan prot{};
            prot.mainStart = std::clamp(std::min(pLo, vbSpan.mainStart), 0.0f, std::max(0.0f, mainSize - 1.0f));
            prot.mainEnd = std::clamp(std::max(pHi, vbSpan.mainEnd), prot.mainStart + 1.0f, mainSize);
            const float vbCrossCenter = (vbSpan.crossStart + vbSpan.crossEnd) * 0.5f;
            prot.crossStart = std::clamp(std::min(bandCrossStart, vbCrossCenter - 1.0f), 0.0f, std::max(0.0f, crossSize - 1.0f));
            prot.crossEnd = std::clamp(std::max(bandCrossEnd, vbCrossCenter + 1.0f), prot.crossStart + 1.0f, crossSize);
            if (clampedContent.valid()) {
                const AxisSpan cSpan = to_axis(clampedContent, vertical);
                prot.crossStart = std::min(prot.crossStart, cSpan.crossStart);
                prot.crossEnd = std::max(prot.crossEnd, cSpan.crossEnd);
            }

            RoundlyShapeRect recover{};
            from_axis(prot, vertical, recover.x, recover.y, recover.w, recover.h);
            recover.x = std::round(recover.x);
            recover.y = std::round(recover.y);
            recover.w = std::max(1.0f, std::round(recover.w));
            recover.h = std::max(1.0f, std::round(recover.h));
            recover.cornerRadius = std::clamp(
                std::round(static_cast<float>(plan.islandRadiusPx)),
                0.0f, std::min(recover.w, recover.h) * 0.5f);
            recover.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
            recover.groupId = element_group_id(el.kind);
            recover.flags = kShapeFlagIsland | kShapeFlagElement;
            if (is_system_tray_kind(el.kind)) {
                recover.flags |= kShapeFlagTextCorridor;
            }
            if (el.hovered) recover.flags |= kShapeFlagHovered;
            if (el.active) recover.flags |= kShapeFlagActive;

            if (frame.shapeCount < kMaxShapes) {
                frame.shapes[frame.shapeCount++] = recover;
            } else if (frame.shapeCount > 0) {
                uint32_t bestIdx = 0u;
                float bestExtra = std::numeric_limits<float>::max();
                for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                    const auto& s = frame.shapes[i];
                    const float ux0 = std::min(s.x, recover.x);
                    const float uy0 = std::min(s.y, recover.y);
                    const float ux1 = std::max(s.x + s.w, recover.x + recover.w);
                    const float uy1 = std::max(s.y + s.h, recover.y + recover.h);
                    const float extra = (ux1 - ux0) * (uy1 - uy0) - s.w * s.h;
                    if (extra < bestExtra) {
                        bestExtra = extra;
                        bestIdx = i;
                    }
                }
                auto& dst = frame.shapes[bestIdx];
                const float ux0 = std::min(dst.x, recover.x);
                const float uy0 = std::min(dst.y, recover.y);
                const float ux1 = std::max(dst.x + dst.w, recover.x + recover.w);
                const float uy1 = std::max(dst.y + dst.h, recover.y + recover.h);
                dst.x = ux0;
                dst.y = uy0;
                dst.w = std::max(1.0f, ux1 - ux0);
                dst.h = std::max(1.0f, uy1 - uy0);
                dst.cornerRadius = std::clamp(dst.cornerRadius, 0.0f, std::min(dst.w, dst.h) * 0.5f);
                dst.flags |= (recover.flags & (kShapeFlagIsland | kShapeFlagHovered | kShapeFlagActive | kShapeFlagTextCorridor));
            }
            modified = true;
        }

        if (modified && frame.shapeCount >= 2u) {
            std::sort(frame.shapes, frame.shapes + frame.shapeCount,
                [vertical](const RoundlyShapeRect& a, const RoundlyShapeRect& b) {
                    return vertical ? (a.y < b.y) : (a.x < b.x);
                });
        }
        return modified;
    } catch (...) {
        return false;
    }
}

RgnResult RgnCalculator::compute_window_rgn(const LayoutCalcInput& input, const RoundlyLayoutFrame& frame) {
    RgnResult result{};

    if (input.widthPx == 0 || input.heightPx == 0 || input.autoHideActive) {
        return result;
    }

    const auto mode = static_cast<LayoutMode>(input.layout.mode);
    if (mode == LayoutMode::Docked) {
        return result;
    }

    const bool clickThroughIslands = (input.layout.clickThroughBetweenIslands != 0);
    const bool clickThroughIcons = (input.layout.clickThroughBetweenIcons != 0);
    if (!clickThroughIslands && !clickThroughIcons) {
        return result;
    }

    const bool vertical = is_vertical_edge(input.edge);
    const float mainSize = static_cast<float>(vertical ? input.heightPx : input.widthPx);
    const float crossSize = static_cast<float>(vertical ? input.widthPx : input.heightPx);
    const float dpiScale = static_cast<float>(frame.dpi > 0 ? frame.dpi : 96u) / 96.0f;

    std::vector<RoundlyShapeRect> targetShapes;
    if (clickThroughIcons) {
        if (mode == LayoutMode::IndividualElements && frame.shapeCount > 0) {
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                targetShapes.push_back(frame.shapes[i]);
            }
        } else {
            const ChromeFitPlan plan = compute_plan_for_input(input, vertical, mainSize, crossSize);
            targetShapes = build_element_shapes(input, plan, vertical, mainSize, crossSize);
            if (targetShapes.empty()) {
                for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                    targetShapes.push_back(frame.shapes[i]);
                }
            }
        }
    } else {
        if (mode == LayoutMode::IndividualElements && frame.shapeCount > 0) {
            std::map<uint32_t, RoundlyShapeRect> grouped;
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                const auto& sh = frame.shapes[i];
                auto it = grouped.find(sh.groupId);
                if (it == grouped.end()) {
                    grouped.emplace(sh.groupId, sh);
                } else {
                    auto& dst = it->second;
                    const float x0 = std::min(dst.x, sh.x);
                    const float y0 = std::min(dst.y, sh.y);
                    const float x1 = std::max(dst.x + dst.w, sh.x + sh.w);
                    const float y1 = std::max(dst.y + dst.h, sh.y + sh.h);
                    dst.x = x0;
                    dst.y = y0;
                    dst.w = x1 - x0;
                    dst.h = y1 - y0;
                }
            }
            for (const auto& [gid, grpShape] : grouped) {
                (void)gid;
                targetShapes.push_back(grpShape);
            }
        } else {
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                if ((frame.shapes[i].flags & kShapeFlagIsland) != 0) {
                    targetShapes.push_back(frame.shapes[i]);
                }
            }
            if (targetShapes.empty()) {
                for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                    targetShapes.push_back(frame.shapes[i]);
                }
            }
        }
    }

    if (targetShapes.empty()) {
        return result;
    }

    std::sort(targetShapes.begin(), targetShapes.end(), [vertical](const RoundlyShapeRect& a, const RoundlyShapeRect& b) {
        return vertical ? (a.y < b.y) : (a.x < b.x);
    });

    const int winW = static_cast<int>(input.widthPx);
    const int winH = static_cast<int>(input.heightPx);
    const float bleedDips = std::max(input.shadowExpandPx, kVisualBleedDips);
    const float guard = std::ceil(bleedDips * dpiScale);
    const float minClickPx = std::ceil(kMinClickThroughDips * dpiScale);
    // Keep inter-island click-through gaps open: never let visual bleed eat the gap below
    // 3 DIP (6 px at 200%) or the live-soak L5 floor of 6 physical pixels.
    const float minGapPx = std::max(minClickPx, std::max(6.0f, std::ceil(3.0f * dpiScale)));
    const bool fitts = (input.layout.fittsEdgeExtend != 0);

    // Merge adjacent islands/shapes only when gap drops below minClickPx (or < 2*guard + minClickPx for grouped Circles)
    if (!clickThroughIcons && targetShapes.size() >= 2) {
        std::vector<RoundlyShapeRect> merged;
        merged.reserve(targetShapes.size());
        merged.push_back(targetShapes[0]);
        const float mergeThreshold = (mode == LayoutMode::IndividualElements)
            ? (2.0f * guard + minClickPx)
            : minClickPx;
        for (size_t i = 1; i < targetShapes.size(); ++i) {
            RoundlyShapeRect& prev = merged.back();
            const RoundlyShapeRect& cur = targetShapes[i];
            const AxisSpan spPrev = to_axis(prev.x, prev.y, prev.w, prev.h, vertical);
            const AxisSpan spCur = to_axis(cur.x, cur.y, cur.w, cur.h, vertical);
            if ((spCur.mainStart - spPrev.mainEnd) < mergeThreshold) {
                const float x0 = std::min(prev.x, cur.x);
                const float y0 = std::min(prev.y, cur.y);
                const float x1 = std::max(prev.x + prev.w, cur.x + cur.w);
                const float y1 = std::max(prev.y + prev.h, cur.y + cur.h);
                prev.x = x0;
                prev.y = y0;
                prev.w = x1 - x0;
                prev.h = y1 - y0;
            } else {
                merged.push_back(cur);
            }
        }
        targetShapes = std::move(merged);
    }

    HRGN combined = CreateRectRgn(0, 0, 0, 0);
    if (!combined) {
        return result;
    }

    for (size_t i = 0; i < targetShapes.size(); ++i) {
        const auto& s = targetShapes[i];
        AxisSpan sp = to_axis(s.x, s.y, s.w, s.h, vertical);

        float expandPrev = guard;
        if (i > 0) {
            AxisSpan prev = to_axis(targetShapes[i - 1].x, targetShapes[i - 1].y, targetShapes[i - 1].w, targetShapes[i - 1].h, vertical);
            float gap = sp.mainStart - prev.mainEnd;
            if (gap <= minGapPx) {
                expandPrev = 0.0f;
            } else {
                expandPrev = std::min(guard, std::floor((gap - minGapPx) * 0.5f));
            }
        }

        float expandNext = guard;
        if (i + 1 < targetShapes.size()) {
            AxisSpan next = to_axis(targetShapes[i + 1].x, targetShapes[i + 1].y, targetShapes[i + 1].w, targetShapes[i + 1].h, vertical);
            float gap = next.mainStart - sp.mainEnd;
            if (gap <= minGapPx) {
                expandNext = 0.0f;
            } else {
                expandNext = std::min(guard, std::floor((gap - minGapPx) * 0.5f));
            }
        }

        AxisSpan expanded = sp;
        expanded.mainStart = std::max(0.0f, sp.mainStart - expandPrev);
        expanded.mainEnd = std::min(mainSize, sp.mainEnd + expandNext);

        float expandCrossLo = guard;
        float expandCrossHi = guard;
        if (!fitts) {
            if (input.edge == TaskbarEdge::Top || input.edge == TaskbarEdge::Left) {
                expandCrossLo = std::min(guard, std::max(0.0f, std::floor(sp.crossStart * 0.4f)));
            } else {
                float gapEdge = crossSize - sp.crossEnd;
                expandCrossHi = std::min(guard, std::max(0.0f, std::floor(gapEdge * 0.4f)));
            }
        } else {
            if (input.edge == TaskbarEdge::Top || input.edge == TaskbarEdge::Left) {
                expanded.crossStart = 0.0f;
                expandCrossLo = 0.0f;
            } else {
                expanded.crossEnd = crossSize;
                expandCrossHi = 0.0f;
            }
        }

        expanded.crossStart = std::max(0.0f, expanded.crossStart - expandCrossLo);
        expanded.crossEnd = std::min(crossSize, expanded.crossEnd + expandCrossHi);

        float rx = 0.0f, ry = 0.0f, rw = 0.0f, rh = 0.0f;
        from_axis(expanded, vertical, rx, ry, rw, rh);

        RECT rc{};
        rc.left = std::clamp(static_cast<int>(std::floor(rx)), 0, winW);
        rc.top = std::clamp(static_cast<int>(std::floor(ry)), 0, winH);
        rc.right = std::clamp(static_cast<int>(std::ceil(rx + rw)), 0, winW);
        rc.bottom = std::clamp(static_cast<int>(std::ceil(ry + rh)), 0, winH);

        if (rc.right <= rc.left || rc.bottom <= rc.top) continue;

        HRGN piece = make_rectangular_guard_region(rc, input.edge, fitts, winW, winH);
        if (piece) {
            CombineRgn(combined, combined, piece, RGN_OR);
            DeleteObject(piece);
            result.rgnRects.push_back(rc);
        }
    }

    if (result.rgnRects.empty()) {
        DeleteObject(combined);
        return result;
    }

    // Union RTL-safe post-solver ShowDesktop sliver ONLY when visible at its active position
    for (const auto& el : input.elements) {
        if (el.kind != TaskbarElementKind::ShowDesktop || !el.visible || el.w <= 0.5f || el.h <= 0.5f) {
            continue;
        }
        RECT sdRc{};
        sdRc.left = std::clamp(static_cast<int>(std::floor(el.x)), 0, winW);
        sdRc.top = std::clamp(static_cast<int>(std::floor(el.y)), 0, winH);
        sdRc.right = std::clamp(static_cast<int>(std::ceil(el.x + el.w)), 0, winW);
        sdRc.bottom = std::clamp(static_cast<int>(std::ceil(el.y + el.h)), 0, winH);
        if (sdRc.right > sdRc.left && sdRc.bottom > sdRc.top) {
            if (HRGN sdPiece = make_rectangular_guard_region(sdRc, input.edge, fitts, winW, winH)) {
                CombineRgn(combined, combined, sdPiece, RGN_OR);
                DeleteObject(sdPiece);
            }
        }
    }

    result.useCustomRgn = true;
    result.hrgn = combined;
    return result;
}

ChromeFitPlan RgnCalculator::compute_chrome_fit_plan(const LayoutCalcInput& input) {
    const bool vertical = is_vertical_edge(input.edge);
    const float mainSize = static_cast<float>(vertical ? input.heightPx : input.widthPx);
    const float crossSize = static_cast<float>(vertical ? input.widthPx : input.heightPx);
    return compute_plan_for_input(input, vertical, mainSize, crossSize);
}

bool RgnCalculator::rgn_within_allowed_bounds(
    const RgnResult& rgn,
    const LayoutCalcInput& input,
    const RoundlyLayoutFrame& frame) noexcept {
    if (!rgn.useCustomRgn || rgn.rgnRects.empty()) {
        return true;
    }
    if (input.widthPx == 0 || input.heightPx == 0) {
        return false;
    }
    const int winW = static_cast<int>(input.widthPx);
    const int winH = static_cast<int>(input.heightPx);
    const float dpiScale = static_cast<float>(frame.dpi > 0 ? frame.dpi : (input.dpi > 0 ? input.dpi : 96u)) / 96.0f;
    const float bleedDips = std::max(input.shadowExpandPx, kVisualBleedDips);
    const float guard = std::ceil(bleedDips * dpiScale);
    const bool fitts = (input.layout.fittsEdgeExtend != 0);

    HRGN allowed = CreateRectRgn(0, 0, 0, 0);
    if (!allowed) {
        return false;
    }
    auto add_allowed_rect = [&](const RECT& rawRc) noexcept {
        RECT rc = rawRc;
        rc.left = std::clamp(static_cast<int>(rc.left), 0, winW);
        rc.top = std::clamp(static_cast<int>(rc.top), 0, winH);
        rc.right = std::clamp(static_cast<int>(rc.right), 0, winW);
        rc.bottom = std::clamp(static_cast<int>(rc.bottom), 0, winH);
        if (rc.right <= rc.left || rc.bottom <= rc.top) {
            return;
        }
        if (HRGN piece = make_rectangular_guard_region(rc, input.edge, fitts, winW, winH)) {
            CombineRgn(allowed, allowed, piece, RGN_OR);
            DeleteObject(piece);
        }
    };

    for (uint32_t i = 0; i < frame.shapeCount; ++i) {
        const auto& s = frame.shapes[i];
        RECT rc{};
        rc.left = static_cast<int>(std::floor(s.x - guard));
        rc.top = static_cast<int>(std::floor(s.y - guard));
        rc.right = static_cast<int>(std::ceil(s.x + s.w + guard));
        rc.bottom = static_cast<int>(std::ceil(s.y + s.h + guard));
        add_allowed_rect(rc);
    }

    // Protected click-through cores are checked against the candidate below.
    // Partial bleed is allowed; covering an entire core is not.
    const bool vertical = is_vertical_edge(input.edge);
    std::vector<AxisSpan> spans;
    spans.reserve(frame.shapeCount);
    for (uint32_t i = 0; i < frame.shapeCount; ++i) {
        const auto& s = frame.shapes[i];
        spans.push_back(to_axis(s.x, s.y, s.w, s.h, vertical));
    }
    std::sort(spans.begin(), spans.end(), [](const AxisSpan& a, const AxisSpan& b) {
        return a.mainStart < b.mainStart;
    });
    const float minClickPx = std::ceil(kMinClickThroughDips * dpiScale);
    const bool protectShapeGaps = !(static_cast<LayoutMode>(input.layout.mode) == LayoutMode::IndividualElements &&
        input.layout.clickThroughBetweenIcons == 0u);
    for (const auto& el : input.elements) {
        if (el.kind != TaskbarElementKind::ShowDesktop || !el.visible || el.w <= 0.5f || el.h <= 0.5f) {
            continue;
        }
        RECT sdRc{};
        sdRc.left = static_cast<int>(std::floor(el.x));
        sdRc.top = static_cast<int>(std::floor(el.y));
        sdRc.right = static_cast<int>(std::ceil(el.x + el.w));
        sdRc.bottom = static_cast<int>(std::ceil(el.y + el.h));
        add_allowed_rect(sdRc);
    }

    bool ok = true;
    if (protectShapeGaps) {
        for (size_t i = 1; i < spans.size() && ok; ++i) {
            const float gap = spans[i].mainStart - spans[i - 1].mainEnd;
            if (gap <= 0.0f) continue;
            const float margin = (std::max)(0.0f, (gap - minClickPx) * 0.5f);
            int coreStart = static_cast<int>(std::ceil(spans[i - 1].mainEnd + margin));
            int coreEnd = static_cast<int>(std::floor(spans[i].mainStart - margin));
            if (coreEnd <= coreStart && gap < 2.0f * minClickPx) {
                coreStart = static_cast<int>(std::floor(spans[i - 1].mainEnd));
                coreEnd = static_cast<int>(std::ceil(spans[i].mainStart));
            }
            RECT gapRc = vertical
                ? RECT{ 0, coreStart, winW, coreEnd }
                : RECT{ coreStart, 0, coreEnd, winH };
            gapRc.left = std::clamp<LONG>(gapRc.left, 0, winW);
            gapRc.top = std::clamp<LONG>(gapRc.top, 0, winH);
            gapRc.right = std::clamp<LONG>(gapRc.right, 0, winW);
            gapRc.bottom = std::clamp<LONG>(gapRc.bottom, 0, winH);
            if (gapRc.right <= gapRc.left || gapRc.bottom <= gapRc.top) continue;
            HRGN core = CreateRectRgn(gapRc.left, gapRc.top, gapRc.right, gapRc.bottom);
            HRGN uncovered = core ? CreateRectRgn(0, 0, 0, 0) : nullptr;
            if (!core || !uncovered) {
                if (core) DeleteObject(core);
                if (uncovered) DeleteObject(uncovered);
                ok = false;
                break;
            }
            CombineRgn(uncovered, core, nullptr, RGN_COPY);
            for (const RECT& rc : rgn.rgnRects) {
                if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
                if (HRGN piece = CreateRectRgn(rc.left, rc.top, rc.right, rc.bottom)) {
                    CombineRgn(piece, piece, core, RGN_AND);
                    CombineRgn(uncovered, uncovered, piece, RGN_DIFF);
                    DeleteObject(piece);
                }
            }
            RECT uncoveredBox{};
            const int uncoveredType = GetRgnBox(uncovered, &uncoveredBox);
            DeleteObject(uncovered);
            DeleteObject(core);
            if (uncoveredType == NULLREGION || uncoveredType == ERROR) ok = false;
        }
    }
    for (const RECT& rc : rgn.rgnRects) {
        if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
        HRGN piece = CreateRectRgn(rc.left, rc.top, rc.right, rc.bottom);
        if (!piece) {
            ok = false;
            break;
        }
        CombineRgn(piece, piece, allowed, RGN_DIFF);
        RECT diffBox{};
        const int diffType = GetRgnBox(piece, &diffBox);
        DeleteObject(piece);
        if (diffType != NULLREGION && diffType != ERROR) {
            ok = false;
            break;
        }
    }
    DeleteObject(allowed);
    return ok;
}

bool RgnCalculator::hit_test(const RgnResult& rgn, int x, int y, uint32_t widthPx, uint32_t heightPx) noexcept {
    if (x < 0 || y < 0 || x >= static_cast<int>(widthPx) || y >= static_cast<int>(heightPx)) {
        return false;
    }
    if (!rgn.useCustomRgn || !rgn.hrgn) {
        return true;
    }
    return PtInRegion(rgn.hrgn, x, y) != FALSE;
}

} // namespace roundly::tap
