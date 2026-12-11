#include "rgn_calculator.h"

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

AxisSpan to_axis(float x, float y, float w, float h, bool vertical) {
    if (vertical) {
        return { y, y + h, x, x + w };
    }
    return { x, x + w, y, y + h };
}

void from_axis(const AxisSpan& span, bool vertical, float& outX, float& outY, float& outW, float& outH) {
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

const ElementStyleParams& style_for_kind(const LayoutGeometryParams& layout, TaskbarElementKind kind) {
    switch (kind) {
        case TaskbarElementKind::StartButton:
        case TaskbarElementKind::SearchOrSystem:
            return layout.startButton;
        case TaskbarElementKind::AppButton:
            return layout.appButtons;
        case TaskbarElementKind::TrayArea:
        case TaskbarElementKind::Widgets:
            return layout.trayArea;
        case TaskbarElementKind::NotificationArea:
            return layout.notificationArea;
        default:
            return layout.appButtons;
    }
}

const ElementStyleParams& style_for_group(const LayoutGeometryParams& layout, uint32_t groupId) {
    switch (groupId) {
        case 1: return layout.startButton;
        case 2: return layout.appButtons;
        case 3: return layout.trayArea;
        case 4: return layout.notificationArea;
        case 0:
        default:
            return layout.trayArea;
    }
}

void resolve_shape_rounding(
    const ElementStyleParams& style,
    const LayoutGeometryParams& layout,
    float w,
    float h,
    bool isIsland,
    float& outRadius,
    float& outExp) {
    const float halfMin = std::min(w, h) * 0.5f;
    if (isIsland) {
        outRadius = std::clamp(layout.capsuleCornerRadius, 0.0f, halfMin);
        outExp = std::clamp(layout.squircleExp, 2.0f, 16.0f);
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
            outExp = std::clamp(style.squircleExp > 0.0f ? style.squircleExp : 2.0f, 2.0f, 16.0f);
            break;
        case ElementShapeKind::Squircle:
            outRadius = std::clamp(style.cornerRadius, 0.0f, halfMin);
            outExp = std::clamp(style.squircleExp > 0.0f ? style.squircleExp : layout.squircleExp, 2.0f, 16.0f);
            break;
        case ElementShapeKind::Default:
        default:
            outRadius = std::clamp(layout.capsuleCornerRadius, 0.0f, halfMin);
            outExp = std::clamp(layout.squircleExp, 2.0f, 16.0f);
            break;
    }
}

void compute_cross_bounds(
    float crossSize,
    float outerMarginEdge,
    float& outCrossStart,
    float& outCrossEnd) {
    const float maxInset = std::max(0.0f, (crossSize - 16.0f) * 0.5f);
    const float inset = std::clamp(outerMarginEdge, 0.0f, maxInset);
    outCrossStart = inset;
    outCrossEnd = std::max(inset + 1.0f, crossSize - inset);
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
    bool vertical,
    float mainSize,
    float crossSize) {
    const float dpiScale = static_cast<float>(input.dpi > 0 ? input.dpi : 96u) / 96.0f;
    const float marginEdge = input.layout.outerMarginEdge * dpiScale;
    const float marginEnds = input.layout.outerMarginEnds * dpiScale;
    const float islandGap = std::max(0.0f, input.layout.islandGap * dpiScale);

    float crossStart = 0.0f;
    float crossEnd = crossSize;
    compute_cross_bounds(crossSize, marginEdge, crossStart, crossEnd);

    struct GroupAcc {
        float minMain = std::numeric_limits<float>::max();
        float maxMain = std::numeric_limits<float>::lowest();
        bool hovered = false;
        bool active = false;
        bool hasAny = false;
    };
    std::map<uint32_t, GroupAcc> groups;

    for (const auto& el : input.elements) {
        if (!el.visible || el.w <= 0.0f || el.h <= 0.0f) continue;
        AxisSpan sp = to_axis(el.x, el.y, el.w, el.h, vertical);
        uint32_t gid = RgnCalculator::element_group_id(el.kind);
        auto& g = groups[gid];
        g.minMain = std::min(g.minMain, sp.mainStart);
        g.maxMain = std::max(g.maxMain, sp.mainEnd);
        g.hovered = g.hovered || el.hovered;
        g.active = g.active || el.active;
        g.hasAny = true;
    }

    const float clampLo = std::clamp(marginEnds, 0.0f, std::max(0.0f, mainSize * 0.45f));
    const float clampHi = std::max(clampLo + 1.0f, mainSize - clampLo);

    std::vector<IslandBox> islands;
    islands.reserve(groups.size());
    for (const auto& [gid, acc] : groups) {
        if (!acc.hasAny) continue;
        const auto& st = style_for_group(input.layout, gid);
        const float pad = std::max(0.0f, st.padding * dpiScale);
        float s = std::clamp(acc.minMain - pad, clampLo, clampHi - 1.0f);
        float e = std::clamp(acc.maxMain + pad, s + 1.0f, clampHi);
        IslandBox box{};
        box.groupId = gid;
        box.mainStart = s;
        box.mainEnd = e;
        box.crossStart = crossStart;
        box.crossEnd = crossEnd;
        box.flags = kShapeFlagIsland;
        if (acc.hovered) box.flags |= kShapeFlagHovered;
        if (acc.active) box.flags |= kShapeFlagActive;
        islands.push_back(box);
    }

    // Fallback when no elements were reported yet: synthesize a single centered pill
    if (islands.empty() && mainSize > 0.0f && crossSize > 0.0f) {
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

    // Enforce islandGap between adjacent islands along main axis
    if (islandGap > 0.0f && islands.size() >= 2) {
        for (size_t i = 0; i + 1 < islands.size(); ++i) {
            auto& left = islands[i];
            auto& right = islands[i + 1];
            const float currentGap = right.mainStart - left.mainEnd;
            if (currentGap < islandGap) {
                const float mid = (left.mainEnd + right.mainStart) * 0.5f;
                const float halfGap = islandGap * 0.5f;
                const float minLen = 8.0f;
                float newLeftEnd = std::max(left.mainStart + minLen, mid - halfGap);
                float newRightStart = std::min(right.mainEnd - minLen, mid + halfGap);
                if (newLeftEnd < newRightStart) {
                    left.mainEnd = newLeftEnd;
                    right.mainStart = newRightStart;
                }
            }
        }
    }

    return islands;
}

std::vector<RoundlyShapeRect> build_element_shapes(
    const LayoutCalcInput& input,
    bool vertical,
    float mainSize,
    float crossSize) {
    const float dpiScale = static_cast<float>(input.dpi > 0 ? input.dpi : 96u) / 96.0f;
    const float marginEdge = input.layout.outerMarginEdge * dpiScale;
    const float marginEnds = input.layout.outerMarginEnds * dpiScale;

    float crossStart = 0.0f;
    float crossEnd = crossSize;
    compute_cross_bounds(crossSize, marginEdge, crossStart, crossEnd);

    const float clampLo = std::clamp(marginEnds, 0.0f, std::max(0.0f, mainSize * 0.45f));
    const float clampHi = std::max(clampLo + 1.0f, mainSize - clampLo);

    std::vector<RoundlyShapeRect> shapes;
    shapes.reserve(std::min<size_t>(input.elements.size(), kMaxShapes));

    for (const auto& el : input.elements) {
        if (shapes.size() >= kMaxShapes) break;
        if (!el.visible || el.w <= 0.0f || el.h <= 0.0f) continue;

        const auto& st = style_for_kind(input.layout, el.kind);
        const float inset = std::max(0.0f, st.margin * dpiScale);

        AxisSpan sp = to_axis(el.x, el.y, el.w, el.h, vertical);
        const float maxMainInset = std::max(0.0f, (sp.mainEnd - sp.mainStart - 8.0f) * 0.5f);
        const float mi = std::min(inset, maxMainInset);
        sp.mainStart = std::clamp(sp.mainStart + mi, clampLo, clampHi - 1.0f);
        sp.mainEnd = std::clamp(sp.mainEnd - mi, sp.mainStart + 1.0f, clampHi);

        // Clamp cross axis inside safe floating cross bounds
        sp.crossStart = std::clamp(std::max(sp.crossStart, crossStart), 0.0f, crossSize - 1.0f);
        sp.crossEnd = std::clamp(std::min(sp.crossEnd, crossEnd), sp.crossStart + 1.0f, crossSize);

        // If the element is configured as Circle, keep it square centered inside its slot
        if (static_cast<ElementShapeKind>(st.shape) == ElementShapeKind::Circle) {
            float mLen = sp.mainEnd - sp.mainStart;
            float cLen = sp.crossEnd - sp.crossStart;
            float d = std::min(mLen, cLen);
            float mMid = (sp.mainStart + sp.mainEnd) * 0.5f;
            float cMid = (sp.crossStart + sp.crossEnd) * 0.5f;
            sp.mainStart = mMid - d * 0.5f;
            sp.mainEnd = mMid + d * 0.5f;
            sp.crossStart = cMid - d * 0.5f;
            sp.crossEnd = cMid + d * 0.5f;
        }

        RoundlyShapeRect r{};
        from_axis(sp, vertical, r.x, r.y, r.w, r.h);
        resolve_shape_rounding(st, input.layout, r.w, r.h, false, r.cornerRadius, r.squircleExp);
        r.groupId = RgnCalculator::element_group_id(el.kind);
        r.flags = kShapeFlagElement;
        if (el.hovered) r.flags |= kShapeFlagHovered;
        if (el.active) r.flags |= kShapeFlagActive;
        shapes.push_back(r);
    }

    return shapes;
}

HRGN make_shape_region(
    const RECT& rc,
    int cornerRadiusPx,
    TaskbarEdge edge,
    bool fittsEdgeExtend,
    int winW,
    int winH) {
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return nullptr;

    const int r = std::clamp(cornerRadiusPx, 0, std::min(w, h) / 2);
    // Win32 CreateRoundRectRgn excludes x2/y2 and historically draws 1px inside right/bottom;
    // adding +1 to right/bottom aligns GDI round rect with CreateRectRgn [left, right) bounds.
    HRGN baseRgn = (r > 0)
        ? CreateRoundRectRgn(rc.left, rc.top, rc.right + 1, rc.bottom + 1, r * 2, r * 2)
        : CreateRectRgn(rc.left, rc.top, rc.right, rc.bottom);
    if (!baseRgn) return nullptr;

    // Clip to window rect so +1 never leaks outside [0, winW) x [0, winH)
    HRGN winClip = CreateRectRgn(0, 0, winW, winH);
    if (winClip) {
        CombineRgn(baseRgn, baseRgn, winClip, RGN_AND);
        DeleteObject(winClip);
    }

    if (!fittsEdgeExtend) {
        return baseRgn;
    }

    // Fitts's Law: union a solid rectangular strip from the midpoint of the shape all the way
    // to the touched screen edge, so even the screen-edge corners are 100% hit-testable.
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

    if (edgeStrip.right > edgeStrip.left && edgeStrip.bottom > edgeStrip.top) {
        HRGN stripRgn = CreateRectRgn(edgeStrip.left, edgeStrip.top, edgeStrip.right, edgeStrip.bottom);
        if (stripRgn) {
            CombineRgn(baseRgn, baseRgn, stripRgn, RGN_OR);
            DeleteObject(stripRgn);
        }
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
        case TaskbarElementKind::TrayArea:         return 3;
        case TaskbarElementKind::NotificationArea: return 4;
        default:                                   return 2;
    }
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
    const float dpiScale = static_cast<float>(frame.dpi) / 96.0f;
    const auto mode = static_cast<LayoutMode>(input.layout.mode);

    auto append_shape = [&](const RoundlyShapeRect& s) {
        if (frame.shapeCount < kMaxShapes && s.w > 0.0f && s.h > 0.0f) {
            frame.shapes[frame.shapeCount++] = s;
        }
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
        const float marginEdge = input.layout.outerMarginEdge * dpiScale;
        const float marginEnds = input.layout.outerMarginEnds * dpiScale;

        float crossStart = 0.0f;
        float crossEnd = crossSize;
        compute_cross_bounds(crossSize, marginEdge, crossStart, crossEnd);

        const float clampLo = std::clamp(marginEnds, 0.0f, std::max(0.0f, mainSize * 0.45f));
        const float clampHi = std::max(clampLo + 1.0f, mainSize - clampLo);

        float minMain = std::numeric_limits<float>::max();
        float maxMain = std::numeric_limits<float>::lowest();
        bool hasAny = false;
        for (const auto& el : input.elements) {
            if (!el.visible || el.w <= 0.0f || el.h <= 0.0f) continue;
            AxisSpan sp = to_axis(el.x, el.y, el.w, el.h, vertical);
            minMain = std::min(minMain, sp.mainStart);
            maxMain = std::max(maxMain, sp.mainEnd);
            hasAny = true;
        }

        AxisSpan pill{};
        if (hasAny) {
            const float pad = 4.0f * dpiScale;
            pill.mainStart = std::clamp(minMain - pad, clampLo, clampHi - 1.0f);
            pill.mainEnd = std::clamp(maxMain + pad, pill.mainStart + 1.0f, clampHi);
        } else {
            pill.mainStart = clampLo;
            pill.mainEnd = clampHi;
        }
        pill.crossStart = crossStart;
        pill.crossEnd = crossEnd;

        RoundlyShapeRect s{};
        from_axis(pill, vertical, s.x, s.y, s.w, s.h);
        s.cornerRadius = std::clamp(input.layout.capsuleCornerRadius * dpiScale, 0.0f, std::min(s.w, s.h) * 0.5f);
        s.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
        s.groupId = 0;
        s.flags = kShapeFlagIsland;
        append_shape(s);
        return frame;
    }

    if (mode == LayoutMode::Islands) {
        auto islands = build_islands(input, vertical, mainSize, crossSize);
        for (const auto& isl : islands) {
            RoundlyShapeRect s{};
            AxisSpan sp{ isl.mainStart, isl.mainEnd, isl.crossStart, isl.crossEnd };
            from_axis(sp, vertical, s.x, s.y, s.w, s.h);
            const float scaledRadius = input.layout.capsuleCornerRadius * dpiScale;
            s.cornerRadius = std::clamp(scaledRadius, 0.0f, std::min(s.w, s.h) * 0.5f);
            s.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
            s.groupId = isl.groupId;
            s.flags = isl.flags;
            append_shape(s);
        }

        // Also append individual element shapes if showOwnBackdrop is requested for any role
        const bool wantElementShapes =
            input.layout.startButton.showOwnBackdrop != 0 ||
            input.layout.appButtons.showOwnBackdrop != 0 ||
            input.layout.trayArea.showOwnBackdrop != 0 ||
            input.layout.notificationArea.showOwnBackdrop != 0;
        if (wantElementShapes && frame.shapeCount < kMaxShapes) {
            auto elems = build_element_shapes(input, vertical, mainSize, crossSize);
            for (const auto& elShape : elems) {
                const auto& st = style_for_group(input.layout, elShape.groupId);
                if (st.showOwnBackdrop != 0) {
                    append_shape(elShape);
                }
            }
        }
        return frame;
    }

    // LayoutMode::IndividualElements
    auto elems = build_element_shapes(input, vertical, mainSize, crossSize);
    for (const auto& elShape : elems) {
        append_shape(elShape);
    }
    if (frame.shapeCount == 0) {
        // Empty element list fallback: single pill
        auto islands = build_islands(input, vertical, mainSize, crossSize);
        for (const auto& isl : islands) {
            RoundlyShapeRect s{};
            AxisSpan sp{ isl.mainStart, isl.mainEnd, isl.crossStart, isl.crossEnd };
            from_axis(sp, vertical, s.x, s.y, s.w, s.h);
            s.cornerRadius = std::clamp(input.layout.capsuleCornerRadius * dpiScale, 0.0f, std::min(s.w, s.h) * 0.5f);
            s.squircleExp = std::clamp(input.layout.squircleExp, 2.0f, 16.0f);
            s.groupId = isl.groupId;
            s.flags = isl.flags;
            append_shape(s);
        }
    }

    return frame;
}

RgnResult RgnCalculator::compute_window_rgn(const LayoutCalcInput& input, const RoundlyLayoutFrame& frame) {
    RgnResult result{};

    if (input.widthPx == 0 || input.heightPx == 0) {
        return result;
    }

    // Auto-hide active: never restrict the window region so edge hover triggers unhiding cleanly.
    if (input.autoHideActive) {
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

    // Select source shapes for the HRGN
    std::vector<RoundlyShapeRect> targetShapes;
    if (clickThroughIcons) {
        if (mode == LayoutMode::IndividualElements && frame.shapeCount > 0) {
            for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                targetShapes.push_back(frame.shapes[i]);
            }
        } else {
            targetShapes = build_element_shapes(input, vertical, mainSize, crossSize);
            if (targetShapes.empty()) {
                for (uint32_t i = 0; i < frame.shapeCount; ++i) {
                    targetShapes.push_back(frame.shapes[i]);
                }
            }
        }
    } else {
        // clickThroughIslands == true, clickThroughIcons == false
        if (mode == LayoutMode::IndividualElements) {
            // Merge individual elements back into island-level regions so only inter-island gaps are click-through
            auto islands = build_islands(input, vertical, mainSize, crossSize);
            for (const auto& isl : islands) {
                RoundlyShapeRect s{};
                AxisSpan sp{ isl.mainStart, isl.mainEnd, isl.crossStart, isl.crossEnd };
                from_axis(sp, vertical, s.x, s.y, s.w, s.h);
                s.cornerRadius = std::clamp(input.layout.capsuleCornerRadius * dpiScale, 0.0f, std::min(s.w, s.h) * 0.5f);
                s.squircleExp = input.layout.squircleExp;
                s.groupId = isl.groupId;
                s.flags = isl.flags;
                targetShapes.push_back(s);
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

    // Sort along main axis so we can cap shadow expansion without sealing click-through gaps
    std::sort(targetShapes.begin(), targetShapes.end(), [vertical](const RoundlyShapeRect& a, const RoundlyShapeRect& b) {
        return vertical ? (a.y < b.y) : (a.x < b.x);
    });

    const int winW = static_cast<int>(input.widthPx);
    const int winH = static_cast<int>(input.heightPx);
    const float shadowPx = std::max(0.0f, input.shadowExpandPx * dpiScale);
    const bool fitts = (input.layout.fittsEdgeExtend != 0);

    HRGN combined = CreateRectRgn(0, 0, 0, 0);
    if (!combined) {
        return result;
    }

    for (size_t i = 0; i < targetShapes.size(); ++i) {
        const auto& s = targetShapes[i];
        AxisSpan sp = to_axis(s.x, s.y, s.w, s.h, vertical);

        // Compute available gaps to previous and next shapes so shadow expansion never seals a gap
        float expandPrev = shadowPx;
        if (i > 0) {
            AxisSpan prev = to_axis(targetShapes[i - 1].x, targetShapes[i - 1].y, targetShapes[i - 1].w, targetShapes[i - 1].h, vertical);
            float gap = sp.mainStart - prev.mainEnd;
            if (gap <= 2.0f) {
                expandPrev = 0.0f;
            } else {
                expandPrev = std::min(shadowPx, std::floor((gap - 2.0f) * 0.5f));
            }
        }

        float expandNext = shadowPx;
        if (i + 1 < targetShapes.size()) {
            AxisSpan next = to_axis(targetShapes[i + 1].x, targetShapes[i + 1].y, targetShapes[i + 1].w, targetShapes[i + 1].h, vertical);
            float gap = next.mainStart - sp.mainEnd;
            if (gap <= 2.0f) {
                expandNext = 0.0f;
            } else {
                expandNext = std::min(shadowPx, std::floor((gap - 2.0f) * 0.5f));
            }
        }

        AxisSpan expanded = sp;
        expanded.mainStart = std::max(0.0f, sp.mainStart - expandPrev);
        expanded.mainEnd = std::min(mainSize, sp.mainEnd + expandNext);

        // Cross-axis shadow expansion:
        // When fitts == false, do NOT expand into the screen-edge outerMarginEdge gap beyond half of it
        // so tests and users disabling Fitts's Law preserve click-through at the outer screen edge.
        float expandCrossLo = shadowPx;
        float expandCrossHi = shadowPx;
        if (!fitts) {
            if (input.edge == TaskbarEdge::Top || input.edge == TaskbarEdge::Left) {
                expandCrossLo = std::min(shadowPx, std::max(0.0f, std::floor(sp.crossStart * 0.4f)));
            } else {
                float gapEdge = crossSize - sp.crossEnd;
                expandCrossHi = std::min(shadowPx, std::max(0.0f, std::floor(gapEdge * 0.4f)));
            }
        } else {
            // Fitts's Law extends fully to the touched screen edge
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

        int radPx = static_cast<int>(std::lround(s.cornerRadius));
        HRGN piece = make_shape_region(rc, radPx, input.edge, fitts, winW, winH);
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

    result.useCustomRgn = true;
    result.hrgn = combined;
    return result;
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
