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

  4. Scenario validity (INVALID_SCENARIO)
     For OpenApp / CloseApp scenarios, if zero icon/button slot additions or
     removals are detected AND zero significant frame-to-frame motion delta
     occurs (e.g. a pre-opened window capture), the analyzer fails with
     verdict "INVALID_SCENARIO" and exit code 3 instead of false PASS.

  5. frameIntervalP95Ms / droppedFrameRatio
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

SCHEMA_VERSION = "1.0"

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
            # BFS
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
# Frame analysis
# ---------------------------------------------------------------------------

def analyze_frame(w, h, data, bg, hints, dock_band):
    """Analyze one frame. Returns dict with glass_cells, icons, popup, strays."""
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

    # --- Classify glass cells: ring-like components of reasonable button size
    glass_cells = []
    for comp in glass_comps:
        x0, y0, x1, y1 = comp["bbox"]
        cw = x1 - x0 + 1
        ch = y1 - y0 + 1
        # Button-cell sized: between 12 and 120 px per side, roughly square-ish
        if cw < 12 or ch < 12 or cw > 120 or ch > 120:
            continue
        if cw > ch * 3 or ch > cw * 3:
            continue
        # Ring check: interior should NOT be uniformly glass-colored
        # (a solid bright block is a popup, not a glass ring)
        interior_glass = 0
        interior_total = 0
        for py in range(y0 + 2, y1 - 1):
            for px in range(x0 + 2, x1 - 1):
                interior_total += 1
                if glass_mask[py * w + px]:
                    interior_glass += 1
        if interior_total > 0 and interior_glass / interior_total > 0.85:
            continue  # solid block, not a ring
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
    if dock_band is None and glass_cells:
        ys = []
        for gc in glass_cells:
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
        # Must be a filled rectangle (high fill ratio)
        fill = comp["area"] / float(cw * ch)
        if fill < 0.7:
            continue
        # Above the dock band
        if dock_band and y1 < dock_band["yMin"]:
            popup = comp
            break
        if not dock_band:
            popup = comp
            break

    # --- Find flying detached cells: foreground components outside dock band
    #     that are not the popup and not part of the normal dock row.
    strays = []
    for comp in fg_comps:
        x0, y0, x1, y1 = comp["bbox"]
        if comp["area"] < 9:
            continue
        # Skip the popup panel itself
        if popup is not None and comp is popup:
            continue
        # Check overlap with popup bbox
        if popup is not None:
            px0, py0, px1, py1 = popup["bbox"]
            if not (x1 < px0 or x0 > px1 or y1 < py0 or y0 > py1):
                continue
        if dock_band:
            cy = comp["centroid"][1]
            if cy < dock_band["yMin"] or cy > dock_band["yMax"]:
                # Outside dock band vertically
                # But check: is this component overlapping any glass cell?
                overlaps_glass = False
                for gc in glass_cells:
                    gx0, gy0, gx1, gy1 = gc["bbox"]
                    if not (x1 < gx0 or x0 > gx1 or y1 < gy0 or y0 > gy1):
                        overlaps_glass = True
                        break
                if not overlaps_glass:
                    strays.append(comp)

    return {
        "glass_cells": glass_cells,
        "icons": icons,
        "popup": popup,
        "strays": strays,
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
    # Shrink bbox to interior (exclude ring border)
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

    # Monochrome glyph check (e.g. white/dark Search, Task View, Terminal icons):
    # compare interior pixel luminance against the median interior fill.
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
    # p95: index at 95th percentile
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

    # Load and analyze each frame
    frame_results = []
    dock_band_detected = dock_band
    all_pairs_per_frame = []
    prev_frame_data = None
    prev_frame_dims = None
    max_dock_pixel_delta_ratio = 0.0
    diff_tol = max(int(hints.get("backgroundTolerance", DEFAULTS["backgroundTolerance"])), 12)

    for fm in sorted(frames_meta, key=lambda x: x.get("index", 0)):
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

        frame_results.append({
            "index": fm.get("index", 0),
            "file": fname,
            "empty_cells": empty_cells,
            "glass_count": len(result["glass_cells"]),
            "icon_count": len(result["icons"]),
            "stray_count": len(result["strays"]),
            "has_popup": result["popup"] is not None,
            "popup_bbox": result["popup"]["bbox"] if result["popup"] else None,
            "pairs": pairs,
            "strays": result["strays"],
        })
        all_pairs_per_frame.append(pairs)

    # --- Metric 1: emptyCellFrames
    empty_cell_frames = sum(1 for fr in frame_results if fr["empty_cells"] > 0)

    # --- Metric 2: maxIconGlassDriftPx + motion tracking
    # Track glass cells across consecutive frames by nearest centroid (not scanline
    # index), and compute median baseline offset per track so distinct static icons
    # with natural slight color asymmetries do not produce false drift.
    max_drift = 0.0
    max_cell_motion_px = 0.0
    next_track_id = 0
    tracks = {}       # track_id -> {"first_gc": (x,y), "last_gc": (x,y), "last_ic": (x,y), "offsets": [(ox,oy), ...]}
    max_track_dist = hints.get("maxTrackDistance", 48.0)

    for pairs in all_pairs_per_frame:
        used_tracks = set()
        new_active = []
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
            new_active.append(best_tid)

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

    # --- Metric 4: slot additions/removals for OpenApp/CloseApp scenario validity
    glass_counts = [fr["glass_count"] for fr in frame_results]
    icon_counts = [fr["icon_count"] for fr in frame_results]
    pair_counts = [len(fr["pairs"]) for fr in frame_results]
    slot_delta = max(
        max(glass_counts) - min(glass_counts),
        max(icon_counts) - min(icon_counts),
        max(pair_counts) - min(pair_counts),
    )

    # --- Metric 5: timing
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
        if fr["has_popup"]:
            entry["popup"] = True
        # Include drift info for frames with notable pair offsets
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
            "slotDelta": slot_delta,
            "maxCellMotionPx": round(max_cell_motion_px, 3),
            "maxDockPixelDeltaRatio": round(max_dock_pixel_delta_ratio, 5),
            "frameIntervalP95Ms": timing["frameIntervalP95Ms"],
            "droppedFrameRatio": timing["droppedFrameRatio"],
            "expectedIntervalMs": timing["expectedIntervalMs"],
        },
        "thresholds": thresholds,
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
