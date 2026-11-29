#pragma once
// Game-free logic for Drag & Drop HUD: HUD units <-> pixels, picking among overlapping widgets, snapping,
// keeping widgets on screen, the scale limits, undo and the drag state.
//
// HUD units: the frame is 19.2 by 10.8, origin at the centre, y up. The pixel mapping matches
// swofty::hud_slot::place(): each axis is stretched to the framebuffer.
#include "osd_data.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>

namespace dd {

inline constexpr float kUnitsW = 19.2f, kUnitsH = 10.8f;
inline constexpr float kHalfW = kUnitsW / 2, kHalfH = kUnitsH / 2;
inline constexpr float kScaleMin = 0.5f, kScaleMax = 2.0f;
inline constexpr float kCycleRadiusPx = 3.0f;
inline constexpr size_t kUndoSteps = 50;

struct Frame {
    float w = 0, h = 0;
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0; // pixels from the top-left
};

inline Rect to_px(const float box[4], Frame f)
{
    float sx = f.w / kUnitsW, sy = f.h / kUnitsH;
    return {(box[0] + kHalfW) * sx, (kHalfH - box[3]) * sy, (box[2] - box[0]) * sx, (box[3] - box[1]) * sy};
}

inline void px_to_units(float dx_px, float dy_px, Frame f, float &dx, float &dy)
{
    dx = f.w > 0 ? dx_px * kUnitsW / f.w : 0;
    dy = f.h > 0 ? -dy_px * kUnitsH / f.h : 0;
}

inline bool inside(const Rect &r, float x, float y) { return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h; }

// The widget under the cursor: the smallest box first. Clicking again within kCycleRadiusPx of the last click
// steps to the next widget in that stack (smallest to largest, then round again). Hovering in place keeps it.
struct Picker {
    bool have_last = false;
    float lx = 0, ly = 0;
    size_t idx = 0;
    std::vector<uint32_t> last_stack;

    uint32_t pick(const std::vector<osd::Widget> &ws, float mx, float my, Frame f, bool click)
    {
        std::vector<std::pair<float, uint32_t>> hits;
        for (const osd::Widget &w : ws) {
            if (!w.has_box)
                continue;
            Rect r = to_px(w.box, f);
            if (inside(r, mx, my))
                hits.push_back({r.w * r.h, w.key});
        }
        std::stable_sort(hits.begin(), hits.end(), [](auto &a, auto &b) { return a.first < b.first; });
        std::vector<uint32_t> stack;
        for (auto &h : hits)
            stack.push_back(h.second);
        if (stack.empty())
            return 0;
        bool near = have_last && std::fabs(mx - lx) <= kCycleRadiusPx && std::fabs(my - ly) <= kCycleRadiusPx &&
                    stack == last_stack;
        if (click) {
            idx = near ? (idx + 1) % stack.size() : 0;
            have_last = true;
            lx = mx;
            ly = my;
            last_stack = stack;
            return stack[idx];
        }
        return near && idx < stack.size() ? stack[idx] : stack[0];
    }
};

// Snapping a moving box to the frame edges and centre lines. Returns the adjusted delta.
struct Snap {
    float threshold_units = 0.15f;

    float snap_axis(float a0, float a1, float d, float half, bool &snapped, float &guide) const
    {
        struct Cand {
            float edge, line;
        } cands[3] = {{a0 + d, -half}, {a1 + d, half}, {(a0 + a1) / 2 + d, 0.0f}};
        snapped = false;
        float best = threshold_units, out = d;
        for (const Cand &c : cands) {
            float dist = std::fabs(c.edge - c.line);
            if (dist < best) {
                best = dist;
                out = d + (c.line - c.edge);
                guide = c.line;
                snapped = true;
            }
        }
        return out;
    }

    float snap_x(float box_x0, float box_x1, float dx, bool &snapped, float &guide) const
    {
        return snap_axis(box_x0, box_x1, dx, kHalfW, snapped, guide);
    }

    float snap_y(float box_y0, float box_y1, float dy, bool &snapped, float &guide) const
    {
        return snap_axis(box_y0, box_y1, dy, kHalfH, snapped, guide);
    }
};

// Moves the widget (position and box together) so its box stays inside the frame.
inline void clamp_inside(osd::Widget &w)
{
    if (!w.has_box)
        return;
    auto shift = [](float lo, float hi, float half) {
        if (hi - lo >= 2 * half || lo < -half)
            return -half - lo;
        if (hi > half)
            return half - hi;
        return 0.0f;
    };
    float sx = shift(w.box[0], w.box[2], kHalfW), sy = shift(w.box[1], w.box[3], kHalfH);
    w.x += sx;
    w.y += sy;
    w.box[0] += sx;
    w.box[2] += sx;
    w.box[1] += sy;
    w.box[3] += sy;
}

inline float clamp_scale(float s) { return std::clamp(s, kScaleMin, kScaleMax); }

// Undo of the player's mouse changes in this visit to the screen. A step whose widget is not in the current
// layout is dropped.
struct Undo {
    std::deque<osd::Widget> steps;

    void push(const osd::Widget &before)
    {
        steps.push_back(before);
        while (steps.size() > kUndoSteps)
            steps.pop_front();
    }

    bool pop(const std::vector<uint32_t> &layout, osd::Widget &out)
    {
        while (!steps.empty()) {
            osd::Widget w = steps.back();
            steps.pop_back();
            if (std::find(layout.begin(), layout.end(), w.key) != layout.end()) {
                out = w;
                return true;
            }
        }
        return false;
    }

    void clear() { steps.clear(); }
};

struct Drag {
    uint32_t key = 0;
    float mx = 0, my = 0; // mouse at the press, pixels
    float ex = 0, ey = 0; // widget position at the press, HUD units

    bool active() const { return key != 0; }

    void cancel_if_missing(const std::vector<uint32_t> &layout)
    {
        if (key && std::find(layout.begin(), layout.end(), key) == layout.end())
            *this = Drag{};
    }
};

} // namespace dd
