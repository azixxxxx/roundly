#!/usr/bin/env python3
"""Motion gate analyzer for Roundly taskbar animation captures.

Pure Python 3 + Pillow (PIL). No numpy dependency.

Visual detection signals (shared contract with synthetic fixtures and live captures):

  1. emptyCellFrames
     A "glass cell" is a rounded-rect ring/contour of bright, low-saturation
     pixels (the translucent glass pill behind a taskbar button) whose bounding
     box is sized like a button cell and whose interior luminance is elevated
     relative to the taskbar background.  A glass cell is EMPTY when its
     interior core contains no foreground "icon" pixels (pixels whose channel
     spread max(r,g,b)-min(r,g,b) exceeds iconSaturationThreshold, i.e. no
     chroma/variance from an actual icon glyph).  Each frame containing at
     least one empty glass cell increments emptyCellFrames.  Threshold: == 0.

  2. maxIconGlassDriftPx
     In every frame each detected icon centroid is paired with its nearest
     glass-cell centroid.  The per-frame offset vector (icon - glass) is
     compared against the baseline offset (median across frames).  Additionally
     the cross-frame displacement delta |delta_icon - delta_glass| is tracked
     between consecutive frames.  A synchronized shift of BOTH glass and icon
     yields ~0 px drift; a relative jump (icon moves but glass does not, or
     vice versa) is measured at its true pixel magnitude.  Threshold: <= 1.0.

  3. flyingDetachedCells
     Connected components of non-background pixels whose bounding box lies
     outside the dock band vertical envelope (dockBand.yMin..dockBand.yMax)
     and is not the popup panel are counted as flying/detached cells.
     Threshold: == 0.

  4. guillotineFrames (maxGuillotineFrames = 0)
     Detects abrupt horizontal or vertical razor-flat truncation of a glass
     island or button cell edge (sharp contrast drop directly from foreground
     interior to background across a straight edge with missing glass stroke,
     while perpendicular/opposite edges retain their glass border stroke).
     Threshold: == 0.

  5. maxNakedIconMs (maxNakedIconMs <= 33.0)
     Detects any icon inside the dock band whose centroid lies outside all
     detected glass cell/island bounding boxes for more than 2 consecutive
     60 Hz frames (> 33 ms).  Threshold: <= 33.0 ms.

  6. slotDropToZero / minGlassIslands (minRequiredIslands >= 1)
     Fails if closing or transitioning an app causes ALL app buttons or the
     Apps island to vanish (glass count or icon count drops to 0 or below
     minRequiredIslands when >= 1 app remains open).

  7. Scenario validity (INVALID_SCENARIO)
     For OpenApp / CloseApp scenarios, if zero icon/button slot additions or
     removals are detected AND zero significant frame-to-frame motion delta
     occurs (e.g. a pre-opened window capture), the analyzer fails with
     verdict "INVALID_SCENARIO" and exit code 3 instead of false PASS.

  8. frameIntervalP95Ms / droppedFrameRatio
     Computed from metadata.json frames[].timestampMs.  expectedIntervalMs =
     1000.0 / targetFps.  An interval > expected * 1.5 counts as dropped.
     Enforced only when --enforce-timing is passed.

analysisHints in metadata.json (all optional, sensible defaults shown):
  backgroundColor       [r,g,b]     auto-detected as most common color
  backgroundTolerance   int         24
  glassBorderMinLum     int         140   (min luminance for glass ring pixels)
  glassBorderMaxSat     int         40    (max channel spread for glass ring)
  iconSaturationThreshold int       40    (min channel spread for icon pixels)
  dockBand              {yMin,yMax} auto-detected from glass cell positions
  popupMinLum           int         120   (min luminance for popup panel)
  popupMinArea          int         2000  (min pixel area for popup panel)
  minMotionDeltaPx      float       2.0   (min centroid motion for OpenApp/CloseApp)
  minDockPixelDeltaRatio float      0.004 (min dock-band changed-pixel ratio)
  minRequiredIslands    int         1     (min glass islands required when >= 1 app open)

Exit codes: 0 = PASS, 1 = FAIL (gate threshold violated), 2 = invalid input, 3 = INVALID_SCENARIO.
"""

import argparse
import json
import math
import os
import sys
from collections import deque

try:
    from PIL import Image
except ImportError:
    sys.stderr.write("ERROR: Pillow (PIL) is required. Install with: pip install Pillow\n")
    sys.exit(2)

SCHEMA_VERSION = "1.1"

DEFAULTS = {
    "backgroundTolerance": 24,
    "glassBorderMinLum": 140,
    "glassBorderMaxSat": 40,
    "iconSaturationThreshold": 40,
    "popupMinLum": 120,
    "popupMinArea": 2000,
    "maxPairDistance": 80,
    "minMotionDeltaPx": 2.0,
    "minDockPixelDeltaRatio": 0.004,
}


# ---------------------------------------------------------------------------
# Pixel helpers
# ---------------------------------------------------------------------------

def _lum(r, g, b):
    return 0.2126 * r + 0.7152 * g + 0.0722 * b


def _sat(r, g, b):
    return max(r, g, b) - min(r, g, b)


def _color_dist(a, b):
    return abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])


def load_frame_rgb(path):
    """Load a PNG and return (width, height, bytes) of RGB pixel data."""
    img = Image.open(path).convert("RGB")
    w, h = img.size
    return w, h, img.tobytes()


def detect_background(w, h, data, hints):
    """Return (r,g,b) background color: from hints or most common color."""
    if "backgroundColor" in hints:
        c = hints["backgroundColor"]
        return (int(c[0]), int(c[1]), int(c[2]))
    counts = {}
    step = 3 * 7  # sample every 7th pixel for speed
    for i in range(0, len(data) - 2, step):
        key = (data[i], data[i + 1], data[i + 2])
        counts[key] = counts.get(key, 0) + 1
    if not counts:
        return (0, 0, 0)
    return max(counts.items(), key=lambda kv: kv[1])[0]


# ---------------------------------------------------------------------------
# Connected components (BFS on a boolean mask)
# ---------------------------------------------------------------------------

def connected_components(mask, w, h):
    """mask: bytearray of 0/1 per pixel. Returns list of dicts with
    pixels (list of (x,y)), bbox (x0,y0,x1,y1), area, centroid (cx,cy)."""
    visited = bytearray(w * h)
    components = []
    for y in range(h):
        row = y * w
        for x in range(w):
            idx = row + x
            if not mask[idx] or visited[idx]:
                continue
            queue = deque([(x, y)])
            visited[idx] = 1
            pixels = []
            min_x = max_x = x
            min_y = max_y = y
            sum_x = 0
            sum_y = 0
            while queue:
                cx, cy = queue.popleft()
                pixels.append((cx, cy))
                sum_x += cx
                sum_y += cy
                if cx < min_x: min_x = cx
                if cx > max_x: max_x = cx
                if cy < min_y: min_y = cy
                if cy > max_y: max_y = cy
                for nx, ny in ((cx - 1, cy), (cx + 1, cy), (cx, cy - 1), (cx, cy + 1)):
                    if 0 <= nx < w and 0 <= ny < h:
                        nidx = ny * w + nx
                        if mask[nidx] and not visited[nidx]:
                            visited[nidx] = 1
                            queue.append((nx, ny))
            area = len(pixels)
            components.append({
                "pixels": pixels,
                "bbox": (min_x, min_y, max_x, max_y),
                "area": area,
                "centroid": (sum_x / area, sum_y / area),
            })
    return components


# ---------------------------------------------------------------------------
# Guillotine cut detection
# ---------------------------------------------------------------------------

def _edge_glass_coverage(glass_mask, w, h, side, bbox):
    """Measure fraction of the central span along one side of bbox that has
    glass border pixels within a 3 px band inward from the boundary."""
    x0, y0, x1, y1 = bbox
    cw = x1 - x0 + 1
    ch = y1 - y0 + 1
    if cw < 10 or ch < 10:
        return 0.0

    # Sample the middle 60% of the edge to avoid corner curvature and 3px perpendicular stubs.
    if side in ("left", "right"):
        pad = max(3, int(round(ch * 0.20)))
        ys = range(y0 + pad, max(y0 + pad + 1, y1 - pad + 1))
        xs = range(x0, min(w, x0 + 3)) if side == "left" else range(max(0, x1 - 2), x1 + 1)
        hits = 0
        total = 0
        for py in ys:
            if py < 0 or py >= h:
                continue
            total += 1
            row = py * w
            if any(glass_mask[row + px] for px in xs):
                hits += 1
        return hits / float(total) if total > 0 else 0.0
    else:
        pad = max(3, int(round(cw * 0.20)))
        xs = range(x0 + pad, max(x0 + pad + 1, x1 - pad + 1))
        ys = range(y0, min(h, y0 + 3)) if side == "top" else range(max(0, y1 - 2), y1 + 1)
        hits = 0
        total = 0
        for px in xs:
            if px < 0 or px >= w:
                continue
            total += 1
            if any(glass_mask[py * w + px] for py in ys):
                hits += 1
        return hits / float(total) if total > 0 else 0.0


def detect_guillotine_cuts(fg_comps, glass_islands, fg_mask, glass_mask, w, h, data, bg, bg_tol, dock_band):
    """Detect abrupt horizontal or vertical razor-flat truncation of a glass
    island/cell edge (missing glass stroke + razor-flat foreground edge + sharp
    contrast drop to background, while at least two other sides retain stroke)."""
    cuts = []
    if not glass_islands:
        return cuts

    # Inspect both foreground island envelopes overlapping glass and the glass components themselves.
    candidates = []
    seen_bboxes = set()
    for comp in fg_comps:
        bbox = comp["bbox"]
        x0, y0, x1, y1 = bbox
        cw = x1 - x0 + 1
        ch = y1 - y0 + 1
        if cw < 14 or ch < 14 or ch > 160:
            continue
        if dock_band:
            cy = comp["centroid"][1]
            if cy < dock_band["yMin"] - 6 or cy > dock_band["yMax"] + 6:
                continue
        overlaps_glass = False
        for gi in glass_islands:
            gx0, gy0, gx1, gy1 = gi["bbox"]
            if not (x1 < gx0 or x0 > gx1 or y1 < gy0 or y0 > gy1):
                overlaps_glass = True
                break
        if overlaps_glass and bbox not in seen_bboxes:
            seen_bboxes.add(bbox)
            candidates.append(("fg", comp))

    for gi in glass_islands:
        bbox = gi["bbox"]
        if bbox not in seen_bboxes:
            seen_bboxes.add(bbox)
            candidates.append(("glass", gi))

    for kind, comp in candidates:
        x0, y0, x1, y1 = comp["bbox"]
        cw = x1 - x0 + 1
        ch = y1 - y0 + 1
        if cw < 14 or ch < 14:
            continue

        cov = {
            "left": _edge_glass_coverage(glass_mask, w, h, "left", comp["bbox"]),
            "right": _edge_glass_coverage(glass_mask, w, h, "right", comp["bbox"]),
            "top": _edge_glass_coverage(glass_mask, w, h, "top", comp["bbox"]),
            "bottom": _edge_glass_coverage(glass_mask, w, h, "bottom", comp["bbox"]),
        }
        intact_sides = [s for s, c in cov.items() if c >= 0.45]
        if len(intact_sides) < 2:
            continue

        for side in ("left", "right", "top", "bottom"):
            if cov[side] >= 0.20:
                continue
            # Require perpendicular edge(s) + sharp 90-degree corner fill to distinguish true HRGN
            # guillotine cuts from normal rounded pills whose directional shadow rim is dark.
            if side in ("left", "right"):
                if max(cov["top"], cov["bottom"]) < 0.45:
                    continue
                pad = max(3, int(round(ch * 0.20)))
                ys = list(range(y0 + pad, max(y0 + pad + 1, y1 - pad + 1)))
                if len(ys) < 6:
                    continue
                edge_x = x0 if side == "left" else x1
                out_x = edge_x - 1 if side == "left" else edge_x + 1
                in_x = edge_x + 1 if side == "left" else edge_x - 1
                if kind == "fg" and 0 <= out_x < w and 0 <= in_x < w:
                    fg_edge_hits = 0
                    bg_out_hits = 0
                    sharp_drop_hits = 0
                    for py in ys:
                        row = py * w
                        if fg_mask[row + edge_x]:
                            fg_edge_hits += 1
                        if not fg_mask[row + out_x]:
                            bg_out_hits += 1
                        oi = (row + in_x) * 3
                        oo = (row + out_x) * 3
                        c_in = (data[oi], data[oi + 1], data[oi + 2])
                        c_out = (data[oo], data[oo + 1], data[oo + 2])
                        if _color_dist(c_in, c_out) >= max(16, bg_tol):
                            sharp_drop_hits += 1
                    corner_top_sharp = fg_mask[y0 * w + edge_x] or fg_mask[min(h - 1, y0 + 1) * w + edge_x]
                    corner_bot_sharp = fg_mask[y1 * w + edge_x] or fg_mask[max(0, y1 - 1) * w + edge_x]
                    n_s = float(len(ys))
                    if (corner_top_sharp and corner_bot_sharp and
                            fg_edge_hits / n_s >= 0.75 and
                            bg_out_hits / n_s >= 0.75 and
                            sharp_drop_hits / n_s >= 0.65):
                        cuts.append({
                            "side": side,
                            "bbox": list(comp["bbox"]),
                            "edgeGlassCoverage": round(cov[side], 3),
                            "flatness": round(fg_edge_hits / n_s, 3),
                            "contrastDropRatio": round(sharp_drop_hits / n_s, 3),
                        })
                        break
                elif kind == "glass":
                    # Open C-shaped glass ring where top & bottom bars end abruptly at the exact same x
                    top_end = any(glass_mask[py * w + edge_x] for py in range(y0, min(h, y0 + 4)))
                    bot_end = any(glass_mask[py * w + edge_x] for py in range(max(0, y1 - 3), y1 + 1))
                    if top_end and bot_end:
                        cuts.append({
                            "side": side,
                            "bbox": list(comp["bbox"]),
                            "edgeGlassCoverage": round(cov[side], 3),
                            "flatness": 1.0,
                            "contrastDropRatio": 1.0,
                        })
                        break
            else:
                if cov["left"] < 0.45 or cov["right"] < 0.45:
                    continue
                pad = max(3, int(round(cw * 0.20)))
                xs = list(range(x0 + pad, max(x0 + pad + 1, x1 - pad + 1)))
                if len(xs) < 6:
                    continue
                edge_y = y0 if side == "top" else y1
                out_y = edge_y - 1 if side == "top" else edge_y + 1
                in_y = edge_y + 1 if side == "top" else edge_y - 1
                if kind == "fg" and 0 <= out_y < h and 0 <= in_y < h:
                    fg_edge_hits = 0
                    bg_out_hits = 0
                    sharp_drop_hits = 0
                    for px in xs:
                        if fg_mask[edge_y * w + px]:
                            fg_edge_hits += 1
                        if not fg_mask[out_y * w + px]:
                            bg_out_hits += 1
                        oi = (in_y * w + px) * 3
                        oo = (out_y * w + px) * 3
                        c_in = (data[oi], data[oi + 1], data[oi + 2])
                        c_out = (data[oo], data[oo + 1], data[oo + 2])
                        if _color_dist(c_in, c_out) >= max(16, bg_tol):
                            sharp_drop_hits += 1
                    corner_left_sharp = fg_mask[edge_y * w + x0] or fg_mask[edge_y * w + min(w - 1, x0 + 1)]
                    corner_right_sharp = fg_mask[edge_y * w + x1] or fg_mask[edge_y * w + max(0, x1 - 1)]
                    n_s = float(len(xs))
                    if (corner_left_sharp and corner_right_sharp and
                            fg_edge_hits / n_s >= 0.75 and
                            bg_out_hits / n_s >= 0.75 and
                            sharp_drop_hits / n_s >= 0.65):
                        cuts.append({
                            "side": side,
                            "bbox": list(comp["bbox"]),
                            "edgeGlassCoverage": round(cov[side], 3),
                            "flatness": round(fg_edge_hits / n_s, 3),
                            "contrastDropRatio": round(sharp_drop_hits / n_s, 3),
                        })
                        break
                elif kind == "glass":
                    left_end = any(glass_mask[edge_y * w + px] for px in range(x0, min(w, x0 + 4)))
                    right_end = any(glass_mask[edge_y * w + px] for px in range(max(0, x1 - 3), x1 + 1))
                    if left_end and right_end:
                        cuts.append({
                            "side": side,
                            "bbox": list(comp["bbox"]),
                            "edgeGlassCoverage": round(cov[side], 3),
                            "flatness": 1.0,
                            "contrastDropRatio": 1.0,
                        })
                        break
    return cuts


# ---------------------------------------------------------------------------
# Frame analysis
# ---------------------------------------------------------------------------

def analyze_frame(w, h, data, bg, hints, dock_band):
    """Analyze one frame. Returns dict with glass_cells, glass_islands, icons,
    popup, strays, guillotine_cuts, naked_icons."""
    bg_tol = hints.get("backgroundTolerance", DEFAULTS["backgroundTolerance"])
    glass_min_lum = hints.get("glassBorderMinLum", DEFAULTS["glassBorderMinLum"])
    glass_max_sat = hints.get("glassBorderMaxSat", DEFAULTS["glassBorderMaxSat"])
    icon_sat = hints.get("iconSaturationThreshold", DEFAULTS["iconSaturationThreshold"])
    popup_min_lum = hints.get("popupMinLum", DEFAULTS["popupMinLum"])
    popup_min_area = hints.get("popupMinArea", DEFAULTS["popupMinArea"])

    n = w * h
    fg_mask = bytearray(n)       # non-background pixels
    glass_mask = bytearray(n)    # bright low-sat ring pixels
    icon_mask = bytearray(n)     # high-saturation pixels
    bright_mask = bytearray(n)   # bright pixels (popup candidates)

    for i in range(n):
        o = i * 3
        r = data[o]
        g = data[o + 1]
        b = data[o + 2]
        if _color_dist((r, g, b), bg) > bg_tol:
            fg_mask[i] = 1
        s = _sat(r, g, b)
        lum = _lum(r, g, b)
        if s >= icon_sat:
            icon_mask[i] = 1
        if lum >= glass_min_lum and s <= glass_max_sat:
            glass_mask[i] = 1
        if lum >= popup_min_lum:
            bright_mask[i] = 1

    glass_comps = connected_components(glass_mask, w, h)
    icon_comps = connected_components(icon_mask, w, h)
    fg_comps = connected_components(fg_mask, w, h)
    bright_comps = connected_components(bright_mask, w, h)

    # --- Classify glass cells (single-button sized) and glass islands (including wide pills)
    glass_cells = []
    glass_islands = []
    for comp in glass_comps:
        x0, y0, x1, y1 = comp["bbox"]
        cw = x1 - x0 + 1
        ch = y1 - y0 + 1
        if cw < 12 or ch < 12 or ch > 140:
            continue
        # Ring check: interior should NOT be uniformly glass-colored
        interior_glass = 0
        interior_total = 0
        for py in range(y0 + 2, y1 - 1):
            for px in range(x0 + 2, x1 - 1):
                interior_total += 1
                if glass_mask[py * w + px]:
                    interior_glass += 1
        if interior_total > 0 and interior_glass / interior_total > 0.85:
            continue  # solid block, not a ring
        glass_islands.append(comp)
        if cw <= 120 and ch <= 120 and cw <= ch * 3 and ch <= cw * 3:
            glass_cells.append(comp)

    # --- Classify icons: saturated components of icon-like size
    icons = []
    for comp in icon_comps:
        x0, y0, x1, y1 = comp["bbox"]
        cw = x1 - x0 + 1
        ch = y1 - y0 + 1
        if comp["area"] < 9:
            continue
        if cw > 80 or ch > 80:
            continue
        icons.append(comp)

    # --- Detect dock band if not provided
    if dock_band is None and glass_islands:
        ys = []
        for gc in glass_islands:
            ys.append(gc["bbox"][1])
            ys.append(gc["bbox"][3])
        y_min = min(ys) - 10
        y_max = max(ys) + 10
        dock_band = {"yMin": max(0, y_min), "yMax": min(h - 1, y_max)}

    # --- Detect popup: large bright rectangular component above dock band
    popup = None
    for comp in bright_comps:
        x0, y0, x1, y1 = comp["bbox"]
        cw = x1 - x0 + 1
        ch = y1 - y0 + 1
        if comp["area"] < popup_min_area:
            continue
        if cw < 40 or ch < 30:
            continue
        fill = comp["area"] / float(cw * ch)
        if fill < 0.7:
            continue
        if dock_band and y1 < dock_band["yMin"]:
            popup = comp
            break
        if not dock_band:
            popup = comp
            break

    # --- Find flying detached cells: foreground components outside dock band
    strays = []
    for comp in fg_comps:
        x0, y0, x1, y1 = comp["bbox"]
        if comp["area"] < 9:
            continue
        if popup is not None and comp is popup:
            continue
        if popup is not None:
            px0, py0, px1, py1 = popup["bbox"]
            if not (x1 < px0 or x0 > px1 or y1 < py0 or y0 > py1):
                continue
        if dock_band:
            cy = comp["centroid"][1]
            if cy < dock_band["yMin"] or cy > dock_band["yMax"]:
                overlaps_glass = False
                for gc in glass_islands:
                    gx0, gy0, gx1, gy1 = gc["bbox"]
                    if not (x1 < gx0 or x0 > gx1 or y1 < gy0 or y0 > gy1):
                        overlaps_glass = True
                        break
                if not overlaps_glass:
                    strays.append(comp)

    # --- Detect guillotine cuts on glass islands/cells
    guillotine_cuts = detect_guillotine_cuts(
        fg_comps, glass_islands, fg_mask, glass_mask, w, h, data, bg, bg_tol, dock_band
    )

    # --- Detect naked icons: dock-band icons whose centroid is outside all glass bounds
    # When glass_islands is empty (dark materials like Mica/Solid or Docked 1px top line),
    # fall back to dock-band fg_comps containers so dark/Docked panels do not false-positive.
    naked_icons = []
    naked_margin = 2.0
    backdrop_boxes = glass_islands
    if not backdrop_boxes:
        backdrop_boxes = [
            c for c in fg_comps
            if (c["bbox"][2] - c["bbox"][0] + 1) >= 16 and (c["bbox"][3] - c["bbox"][1] + 1) >= 16
        ]
    for icon in icons:
        icx, icy = icon["centroid"]
        if dock_band and (icy < dock_band["yMin"] or icy > dock_band["yMax"]):
            continue
        inside_glass = False
        for gi in backdrop_boxes:
            gx0, gy0, gx1, gy1 = gi["bbox"]
            if (gx0 - naked_margin) <= icx <= (gx1 + naked_margin) and (gy0 - naked_margin) <= icy <= (gy1 + naked_margin):
                inside_glass = True
                break
        if not inside_glass:
            naked_icons.append(icon)

    return {
        "glass_cells": glass_cells,
        "glass_islands": glass_islands,
        "icons": icons,
        "popup": popup,
        "strays": strays,
        "guillotine_cuts": guillotine_cuts,
        "naked_icons": naked_icons,
        "dock_band": dock_band,
    }


def match_icons_to_glass(icons, glass_cells, max_dist):
    """Pair each glass cell with its composite icon centroid.

    Multi-component icons (e.g. 4-square Start logo) inside a single cell are
    merged into one area-weighted centroid per glass cell so sub-component
    offsets do not trigger false drift. Each icon component is assigned to its
    nearest glass cell within max_dist.
    """
    buckets = {}
    for icon in icons:
        icx, icy = icon["centroid"]
        best_gi = None
        best_dist = float("inf")
        for gi, gc in enumerate(glass_cells):
            gcx, gcy = gc["centroid"]
            d = math.hypot(icx - gcx, icy - gcy)
            if d < best_dist and d <= max_dist:
                best_dist = d
                best_gi = gi
        if best_gi is not None:
            buckets.setdefault(best_gi, []).append(icon)

    pairs = []
    for gi, grp in sorted(buckets.items()):
        gc = glass_cells[gi]
        gcx, gcy = gc["centroid"]
        total_area = sum(float(ic["area"]) for ic in grp)
        if total_area <= 0.0:
            continue
        icx = sum(ic["centroid"][0] * float(ic["area"]) for ic in grp) / total_area
        icy = sum(ic["centroid"][1] * float(ic["area"]) for ic in grp) / total_area
        dist = math.hypot(icx - gcx, icy - gcy)
        pairs.append({
            "glass": gc,
            "glass_index": gi,
            "offset_x": icx - gcx,
            "offset_y": icy - gcy,
            "distance": dist,
            "icon_centroid": (icx, icy),
            "glass_centroid": (gcx, gcy),
        })
    return pairs


def _median(vals):
    s = sorted(vals)
    n = len(s)
    mid = n // 2
    if n % 2 == 1:
        return s[mid]
    return (s[mid - 1] + s[mid]) / 2.0


def is_glass_cell_empty(glass_comp, icon_comps, w, data, bg, hints):
    """Check if a glass cell interior has neither chroma nor monochrome glyph pixels."""
    x0, y0, x1, y1 = glass_comp["bbox"]
    icon_sat = hints.get("iconSaturationThreshold", DEFAULTS["iconSaturationThreshold"])
    mono_contrast = hints.get("iconMonoContrastThreshold", 55.0)
    ix0 = x0 + 3
    iy0 = y0 + 3
    ix1 = x1 - 3
    iy1 = y1 - 3
    if ix1 <= ix0 or iy1 <= iy0:
        ix0, iy0, ix1, iy1 = x0, y0, x1, y1

    lums = []
    sat_hits = 0
    for py in range(max(0, iy0), min(iy1 + 1, glass_comp["bbox"][3] + 1)):
        for px in range(max(0, ix0), min(ix1 + 1, glass_comp["bbox"][2] + 1)):
            o = (py * w + px) * 3
            r = data[o]
            g = data[o + 1]
            b = data[o + 2]
            lums.append(_lum(r, g, b))
            if _sat(r, g, b) >= icon_sat:
                sat_hits += 1
    total = len(lums)
    if total == 0:
        return True
    if (sat_hits / float(total)) >= 0.005:
        return False

    med_lum = _median(lums)
    mono_hits = sum(1 for lv in lums if abs(lv - med_lum) >= mono_contrast)
    return (mono_hits / float(total)) < 0.03


# ---------------------------------------------------------------------------
# Timing analysis
# ---------------------------------------------------------------------------

def analyze_timing(frames, target_fps):
    """Compute frameIntervalP95Ms and droppedFrameRatio from timestamps."""
    expected = 1000.0 / target_fps if target_fps > 0 else 0.0
    timestamps = []
    for f in sorted(frames, key=lambda x: x.get("index", 0)):
        ts = f.get("timestampMs")
        if ts is not None:
            timestamps.append(float(ts))
    if len(timestamps) < 2:
        return {"frameIntervalP95Ms": 0.0, "droppedFrameRatio": 0.0,
                "expectedIntervalMs": expected, "intervalCount": 0}
    intervals = []
    for i in range(1, len(timestamps)):
        intervals.append(timestamps[i] - timestamps[i - 1])
    intervals_sorted = sorted(intervals)
    p95_idx = int(math.ceil(0.95 * len(intervals_sorted))) - 1
    p95_idx = max(0, min(p95_idx, len(intervals_sorted) - 1))
    p95 = intervals_sorted[p95_idx]
    dropped = sum(1 for iv in intervals if iv > expected * 1.5)
    ratio = dropped / float(len(intervals)) if intervals else 0.0
    return {
        "frameIntervalP95Ms": round(p95, 3),
        "droppedFrameRatio": round(ratio, 4),
        "expectedIntervalMs": round(expected, 3),
        "intervalCount": len(intervals),
    }


def _dock_pixel_delta_ratio(w, h, prev_data, cur_data, dock_band, diff_tol):
    """Fraction of pixels inside dock_band differing by more than diff_tol (L1)."""
    if prev_data is None or len(prev_data) != len(cur_data):
        return 0.0
    y0 = max(0, int(dock_band["yMin"])) if dock_band else 0
    y1 = min(h - 1, int(dock_band["yMax"])) if dock_band else (h - 1)
    if y1 < y0 or w <= 0:
        return 0.0
    changed = 0
    total = (y1 - y0 + 1) * w
    for y in range(y0, y1 + 1):
        row_start = y * w * 3
        row_end = row_start + w * 3
        for o in range(row_start, row_end, 3):
            diff = (
                abs(cur_data[o] - prev_data[o])
                + abs(cur_data[o + 1] - prev_data[o + 1])
                + abs(cur_data[o + 2] - prev_data[o + 2])
            )
            if diff > diff_tol:
                changed += 1
    return changed / float(total) if total > 0 else 0.0


def _compute_max_naked_icon_latency(frame_results, expected_interval_ms):
    """Compute max consecutive naked-icon streak duration (ms) and frame count.

    Uses timestamp span (ts[end] - ts[start]) for multi-frame runs so that at
    60 Hz (16.667 ms/frame), <= 2 consecutive frames stay <= 33 ms while
    >= 3 consecutive frames (> 2 frames) exceed 33 ms (33.333 ms).
    """
    max_streak_frames = 0
    max_streak_ms = 0.0
    run_start_idx = None
    run_len = 0

    for i, fr in enumerate(frame_results):
        if fr["naked_icon_count"] > 0:
            if run_start_idx is None:
                run_start_idx = i
                run_len = 1
            else:
                run_len += 1
            if run_len > max_streak_frames:
                max_streak_frames = run_len
            ts_start = frame_results[run_start_idx]["timestamp_ms"]
            ts_end = fr["timestamp_ms"]
            if run_len == 1:
                dur_ms = expected_interval_ms
            elif ts_start is not None and ts_end is not None and ts_end >= ts_start:
                dur_ms = ts_end - ts_start
            else:
                dur_ms = (run_len - 1) * expected_interval_ms
            if dur_ms > max_streak_ms:
                max_streak_ms = dur_ms
        else:
            run_start_idx = None
            run_len = 0

    return max_streak_frames, round(max_streak_ms, 3)


# ---------------------------------------------------------------------------
# Main analysis
# ---------------------------------------------------------------------------

def analyze(input_dir, scenario_arg, thresholds, enforce_timing):
    meta_path = os.path.join(input_dir, "metadata.json")
    if not os.path.isfile(meta_path):
        return {"error": "missing metadata.json", "exitCode": 2}
    try:
        with open(meta_path, "r", encoding="utf-8") as f:
            meta = json.load(f)
    except (json.JSONDecodeError, OSError) as e:
        return {"error": "malformed metadata.json: %s" % e, "exitCode": 2}

    frames_meta = meta.get("frames", [])
    if not frames_meta:
        return {"error": "metadata.json has no frames", "exitCode": 2}

    scenario = scenario_arg
    if scenario == "Auto":
        scenario = meta.get("scenario", "OpenApp")

    hints = meta.get("analysisHints", {})
    target_fps = meta.get("targetFps", 120)
    expected_interval_ms = 1000.0 / target_fps if target_fps > 0 else 16.667
    dock_band = hints.get("dockBand")
    if dock_band is None and meta.get("taskbarRect") and meta.get("captureRect"):
        tb = meta["taskbarRect"]
        cr = meta["captureRect"]
        tb_y0 = int(tb["y"]) - int(cr["y"])
        tb_y1 = tb_y0 + int(tb["h"])
        if tb_y1 > 0 and tb_y0 < int(cr["h"]):
            dock_band = {
                "yMin": max(0, tb_y0 - 10),
                "yMax": min(int(cr["h"]) - 1, tb_y1 + 10),
            }

    sorted_frames_meta = sorted(frames_meta, key=lambda x: x.get("index", 0))

    # Load and analyze each frame
    frame_results = []
    dock_band_detected = dock_band
    all_pairs_per_frame = []
    prev_frame_data = None
    prev_frame_dims = None
    max_dock_pixel_delta_ratio = 0.0
    diff_tol = max(int(hints.get("backgroundTolerance", DEFAULTS["backgroundTolerance"])), 12)

    for seq_idx, fm in enumerate(sorted_frames_meta):
        fname = fm.get("file", "")
        fpath = os.path.join(input_dir, fname)
        if not os.path.isfile(fpath):
            return {"error": "missing frame file: %s" % fname, "exitCode": 2}
        try:
            w, h, data = load_frame_rgb(fpath)
        except Exception as e:
            return {"error": "cannot load frame %s: %s" % (fname, e), "exitCode": 2}

        bg = detect_background(w, h, data, hints)
        result = analyze_frame(w, h, data, bg, hints, dock_band_detected)
        if dock_band_detected is None and result["dock_band"] is not None:
            dock_band_detected = result["dock_band"]

        if prev_frame_data is not None and prev_frame_dims == (w, h):
            delta_ratio = _dock_pixel_delta_ratio(w, h, prev_frame_data, data, dock_band_detected, diff_tol)
            if delta_ratio > max_dock_pixel_delta_ratio:
                max_dock_pixel_delta_ratio = delta_ratio
        prev_frame_data = data
        prev_frame_dims = (w, h)

        # Check for empty glass cells
        empty_cells = 0
        for gc in result["glass_cells"]:
            if is_glass_cell_empty(gc, result["icons"], w, data, bg, hints):
                empty_cells += 1

        # Match icons to glass cells
        max_pair = hints.get("maxPairDistance", DEFAULTS["maxPairDistance"])
        pairs = match_icons_to_glass(result["icons"], result["glass_cells"], max_pair)

        ts_val = fm.get("timestampMs")
        ts_ms = float(ts_val) if ts_val is not None else seq_idx * expected_interval_ms

        frame_results.append({
            "index": fm.get("index", seq_idx),
            "file": fname,
            "timestamp_ms": ts_ms,
            "empty_cells": empty_cells,
            "glass_count": len(result["glass_cells"]),
            "island_count": len(result["glass_islands"]),
            "icon_count": len(result["icons"]),
            "stray_count": len(result["strays"]),
            "guillotine_cuts": result["guillotine_cuts"],
            "naked_icon_count": len(result["naked_icons"]),
            "has_popup": result["popup"] is not None,
            "popup_bbox": result["popup"]["bbox"] if result["popup"] else None,
            "pairs": pairs,
            "strays": result["strays"],
        })
        all_pairs_per_frame.append(pairs)

    # --- Metric 1: emptyCellFrames
    empty_cell_frames = sum(1 for fr in frame_results if fr["empty_cells"] > 0)

    # --- Metric 2: maxIconGlassDriftPx + motion tracking
    max_drift = 0.0
    max_cell_motion_px = 0.0
    next_track_id = 0
    tracks = {}
    max_track_dist = hints.get("maxTrackDistance", 48.0)

    for pairs in all_pairs_per_frame:
        used_tracks = set()
        for p in pairs:
            gcx, gcy = p["glass_centroid"]
            icx, icy = p["icon_centroid"]
            best_tid = None
            best_d = float("inf")
            for tid, tr in tracks.items():
                if tid in used_tracks:
                    continue
                d = math.hypot(gcx - tr["last_gc"][0], gcy - tr["last_gc"][1])
                if d < best_d and d <= max_track_dist:
                    best_d = d
                    best_tid = tid
            if best_tid is None:
                best_tid = next_track_id
                next_track_id += 1
                tracks[best_tid] = {
                    "first_gc": (gcx, gcy),
                    "last_gc": (gcx, gcy),
                    "last_ic": (icx, icy),
                    "offsets": [],
                }
            else:
                tr = tracks[best_tid]
                glass_dx = gcx - tr["last_gc"][0]
                glass_dy = gcy - tr["last_gc"][1]
                icon_dx = icx - tr["last_ic"][0]
                icon_dy = icy - tr["last_ic"][1]
                step_motion = max(math.hypot(glass_dx, glass_dy), math.hypot(icon_dx, icon_dy))
                span_motion = math.hypot(gcx - tr["first_gc"][0], gcy - tr["first_gc"][1])
                if step_motion > max_cell_motion_px:
                    max_cell_motion_px = step_motion
                if span_motion > max_cell_motion_px:
                    max_cell_motion_px = span_motion
                rel = math.hypot(icon_dx - glass_dx, icon_dy - glass_dy)
                if rel > max_drift:
                    max_drift = rel
                tr["last_gc"] = (gcx, gcy)
                tr["last_ic"] = (icx, icy)
            used_tracks.add(best_tid)
            tracks[best_tid]["offsets"].append((p["offset_x"], p["offset_y"]))

    for tr in tracks.values():
        offsets = tr["offsets"]
        if len(offsets) < 2:
            continue
        base_ox = _median([o[0] for o in offsets])
        base_oy = _median([o[1] for o in offsets])
        for ox, oy in offsets:
            drift = math.hypot(ox - base_ox, oy - base_oy)
            if drift > max_drift:
                max_drift = drift

    # --- Metric 3: flyingDetachedCells
    flying_detached = sum(fr["stray_count"] for fr in frame_results)

    # --- Metric 4: guillotineFrames
    guillotine_frames = sum(1 for fr in frame_results if len(fr["guillotine_cuts"]) > 0)

    # --- Metric 5: naked-icon latency (maxNakedIconMs / maxNakedIconFrames)
    max_naked_frames, max_naked_ms = _compute_max_naked_icon_latency(frame_results, expected_interval_ms)

    # --- Metric 6: slot additions/removals & zero-vanished-apps guard
    glass_counts = [fr["glass_count"] for fr in frame_results]
    island_counts = [fr["island_count"] for fr in frame_results]
    icon_counts = [fr["icon_count"] for fr in frame_results]
    pair_counts = [len(fr["pairs"]) for fr in frame_results]
    slot_delta = max(
        max(glass_counts) - min(glass_counts),
        max(island_counts) - min(island_counts),
        max(icon_counts) - min(icon_counts),
        max(pair_counts) - min(pair_counts),
    )

    max_islands = max(island_counts) if island_counts else 0
    min_islands = min(island_counts) if island_counts else 0
    max_icons = max(icon_counts) if icon_counts else 0
    min_icons = min(icon_counts) if icon_counts else 0

    min_required_islands = int(hints.get("minRequiredIslands", thresholds["minRequiredIslands"]))
    def _has_nonmonotonic_zero_dip(counts):
        seen_pos = False
        seen_zero_after_pos = False
        for c in counts:
            if c > 0:
                if seen_zero_after_pos:
                    return True
                seen_pos = True
            elif seen_pos:
                seen_zero_after_pos = True
        return False

    islands_vanished_with_icons = any(
        ic == 0 and icn > 0 for ic, icn in zip(island_counts, icon_counts)
    )
    slot_drop_to_zero = (
        _has_nonmonotonic_zero_dip(island_counts)
        or _has_nonmonotonic_zero_dip(icon_counts)
        or (max_islands > 0 and islands_vanished_with_icons)
        or (scenario == "CloseApp" and min_required_islands > 0 and max_islands > 0 and min_islands == 0)
    )

    # --- Metric 7: timing
    timing = analyze_timing(frames_meta, target_fps)

    # --- Evaluate thresholds
    failures = []
    if empty_cell_frames > thresholds["maxEmptyCellFrames"]:
        failures.append(
            "emptyCellFrames=%d exceeds max %d" % (empty_cell_frames, thresholds["maxEmptyCellFrames"]))
    if max_drift > thresholds["maxIconGlassDriftPx"]:
        failures.append(
            "maxIconGlassDriftPx=%.2f exceeds max %.2f" % (max_drift, thresholds["maxIconGlassDriftPx"]))
    if flying_detached > thresholds["maxFlyingDetachedCells"]:
        failures.append(
            "flyingDetachedCells=%d exceeds max %d" % (flying_detached, thresholds["maxFlyingDetachedCells"]))
    if guillotine_frames > thresholds["maxGuillotineFrames"]:
        failures.append(
            "guillotineFrames=%d exceeds max %d" % (guillotine_frames, thresholds["maxGuillotineFrames"]))
    if max_naked_ms > thresholds["maxNakedIconMs"]:
        failures.append(
            "maxNakedIconMs=%.2f exceeds max %.2f (maxNakedIconFrames=%d)" % (
                max_naked_ms, thresholds["maxNakedIconMs"], max_naked_frames))
    if slot_drop_to_zero:
        failures.append(
            "slotDropToZero=True: all app buttons or glass islands vanished mid-sequence "
            "(minGlassIslands=%d, minIcons=%d)" % (min_islands, min_icons))
    elif min_required_islands > 0 and max_islands > 0 and min_islands < min_required_islands:
        failures.append(
            "minGlassIslands=%d fell below minRequiredIslands=%d" % (min_islands, min_required_islands))

    if enforce_timing:
        if timing["frameIntervalP95Ms"] > thresholds["maxFrameIntervalP95Ms"]:
            failures.append(
                "frameIntervalP95Ms=%.2f exceeds max %.2f" % (
                    timing["frameIntervalP95Ms"], thresholds["maxFrameIntervalP95Ms"]))
        if timing["droppedFrameRatio"] > thresholds["maxDroppedFrameRatio"]:
            failures.append(
                "droppedFrameRatio=%.4f exceeds max %.4f" % (
                    timing["droppedFrameRatio"], thresholds["maxDroppedFrameRatio"]))

    min_motion_px = float(hints.get("minMotionDeltaPx", DEFAULTS["minMotionDeltaPx"]))
    min_pixel_delta = float(hints.get("minDockPixelDeltaRatio", DEFAULTS["minDockPixelDeltaRatio"]))
    invalid_scenario = (
        len(failures) == 0
        and scenario in ("OpenApp", "CloseApp")
        and slot_delta == 0
        and max_cell_motion_px < min_motion_px
        and max_dock_pixel_delta_ratio < min_pixel_delta
    )
    if invalid_scenario:
        failures.append(
            "INVALID_SCENARIO: %s detected zero slot additions/removals and zero significant motion delta "
            "(slotDelta=%d, maxCellMotionPx=%.2f, maxDockPixelDeltaRatio=%.5f)" % (
                scenario, slot_delta, max_cell_motion_px, max_dock_pixel_delta_ratio
            )
        )

    if invalid_scenario:
        verdict = "INVALID_SCENARIO"
        passed = False
        exit_code = 3
    elif failures:
        verdict = "FAIL"
        passed = False
        exit_code = 1
    else:
        verdict = "PASS"
        passed = True
        exit_code = 0

    # Build per-frame summary (only offending frames + compact summary)
    per_frame = []
    for fr in frame_results:
        entry = {"index": fr["index"], "file": fr["file"]}
        if fr["empty_cells"] > 0:
            entry["emptyCells"] = fr["empty_cells"]
        if fr["stray_count"] > 0:
            entry["strayCells"] = fr["stray_count"]
        if fr["guillotine_cuts"]:
            entry["guillotineCuts"] = fr["guillotine_cuts"]
        if fr["naked_icon_count"] > 0:
            entry["nakedIcons"] = fr["naked_icon_count"]
        if fr["has_popup"]:
            entry["popup"] = True
        if fr["pairs"]:
            entry["pairs"] = len(fr["pairs"])
        if len(entry) > 2:
            per_frame.append(entry)

    report = {
        "schemaVersion": SCHEMA_VERSION,
        "scenario": scenario,
        "verdict": verdict,
        "passed": passed,
        "exitCode": exit_code,
        "frameCount": len(frame_results),
        "metrics": {
            "emptyCellFrames": empty_cell_frames,
            "maxIconGlassDriftPx": round(max_drift, 3),
            "flyingDetachedCells": flying_detached,
            "guillotineFrames": guillotine_frames,
            "maxNakedIconFrames": max_naked_frames,
            "maxNakedIconMs": max_naked_ms,
            "minGlassIslands": min_islands,
            "minIcons": min_icons,
            "slotDropToZero": slot_drop_to_zero,
            "slotDelta": slot_delta,
            "maxCellMotionPx": round(max_cell_motion_px, 3),
            "maxDockPixelDeltaRatio": round(max_dock_pixel_delta_ratio, 5),
            "frameIntervalP95Ms": timing["frameIntervalP95Ms"],
            "droppedFrameRatio": timing["droppedFrameRatio"],
            "expectedIntervalMs": timing["expectedIntervalMs"],
        },
        "thresholds": dict(thresholds, minRequiredIslands=min_required_islands),
        "failures": failures,
        "perFrame": per_frame,
    }
    return report


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description="Roundly motion gate analyzer")
    parser.add_argument("--input", required=True, help="Directory with metadata.json and PNG frames")
    parser.add_argument("--scenario", default="Auto",
                        choices=["OpenApp", "CloseApp", "Hover", "Auto"])
    parser.add_argument("--out", default="", help="Optional path to write JSON report")
    parser.add_argument("--max-empty-cell-frames", type=int, default=0)
    parser.add_argument("--max-icon-glass-drift-px", type=float, default=1.0)
    parser.add_argument("--max-flying-detached-cells", type=int, default=0)
    parser.add_argument("--max-guillotine-frames", type=int, default=0)
    parser.add_argument("--max-naked-icon-ms", type=float, default=33.0)
    parser.add_argument("--min-required-islands", type=int, default=1)
    parser.add_argument("--max-frame-interval-p95-ms", type=float, default=12.0)
    parser.add_argument("--max-dropped-frame-ratio", type=float, default=0.10)
    parser.add_argument("--enforce-timing", action="store_true",
                        help="Enforce timing thresholds (default: informational only)")
    args = parser.parse_args()

    if not os.path.isdir(args.input):
        sys.stderr.write("ERROR: input directory not found: %s\n" % args.input)
        sys.exit(2)

    thresholds = {
        "maxEmptyCellFrames": args.max_empty_cell_frames,
        "maxIconGlassDriftPx": args.max_icon_glass_drift_px,
        "maxFlyingDetachedCells": args.max_flying_detached_cells,
        "maxGuillotineFrames": args.max_guillotine_frames,
        "maxNakedIconMs": args.max_naked_icon_ms,
        "minRequiredIslands": args.min_required_islands,
        "maxFrameIntervalP95Ms": args.max_frame_interval_p95_ms,
        "maxDroppedFrameRatio": args.max_dropped_frame_ratio,
    }

    report = analyze(args.input, args.scenario, thresholds, args.enforce_timing)

    if "error" in report:
        sys.stderr.write("ERROR: %s\n" % report["error"])
        sys.exit(report.get("exitCode", 2))

    out_json = json.dumps(report, indent=2)
    sys.stdout.write(out_json + "\n")

    if args.out:
        try:
            with open(args.out, "w", encoding="utf-8") as f:
                f.write(out_json + "\n")
        except OSError as e:
            sys.stderr.write("WARNING: cannot write --out file: %s\n" % e)

    sys.exit(report["exitCode"])


if __name__ == "__main__":
    main()
