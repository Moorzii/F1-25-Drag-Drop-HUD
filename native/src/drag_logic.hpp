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
#include <iterator>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dd {

inline constexpr float kUnitsW = 19.2f, kUnitsH = 10.8f;
inline constexpr float kHalfW = kUnitsW / 2, kHalfH = kUnitsH / 2;
inline constexpr float kScaleMin = 0.5f, kScaleMax = 2.0f;
inline constexpr float kCycleRadiusPx = 3.0f;
inline constexpr size_t kUndoSteps = 50;
inline constexpr float kMaxPickArea = 0.5f; // of the frame
inline constexpr float kOnscreenTol = 0.02f;  // HUD units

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
            if (r.w * r.h > kMaxPickArea * f.w * f.h)
                continue; // a full-screen element (e.g. an overlay's canvas) would swallow every click
            if (inside(r, mx, my))
                hits.push_back({r.w * r.h, w.key});
        }
        std::stable_sort(hits.begin(), hits.end(), [](auto &a, auto &b) { return a.first < b.first; });
        std::vector<uint32_t> stack;
        for (auto &h : hits)
            stack.push_back(h.second);
        if (stack.empty())
            return 0;
        bool same_spot = have_last && std::fabs(mx - lx) <= kCycleRadiusPx && std::fabs(my - ly) <= kCycleRadiusPx &&
                    stack == last_stack;
        if (click) {
            idx = same_spot ? (idx + 1) % stack.size() : 0;
            have_last = true;
            lx = mx;
            ly = my;
            last_stack = stack;
            return stack[idx];
        }
        return same_spot && idx < stack.size() ? stack[idx] : stack[0];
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


// Resize from the centre. The game scales each widget around its own anchor (a corner, an edge or the middle), so a
// scale change also moves the widget's centre. Anchor fx/fy say how much of a size change lands on the min side
// (1 = the max edge stays put, 0 = the min edge stays put, 0.5 = the middle stays put).
struct Anchor {
    float fx = 0.5f, fy = 0.5f;
};

// The position change that cancels the centre shift of a scale change ds, for a widget whose size at scale 1 is w0 x h0.
inline void centre_comp(Anchor a, float w0, float h0, float ds, float &dx, float &dy)
{
    dx = -(0.5f - a.fx) * ds * w0;
    dy = -(0.5f - a.fy) * ds * h0;
}

inline float snap_anchor(float f) { return f < 0.25f ? 0.0f : f > 0.75f ? 1.0f : 0.5f; }

// Learns a widget's anchor from its first scale change: waits until the game has laid out the new size and the box
// has stayed the same for 3 frames (the editor animates), then compares it with the box from before the change.
struct AnchorLearn {
    uint32_t key = 0;
    float b0[4] = {};
    float last[4] = {};
    int same = 0;

    bool active() const { return key != 0; }
    void start(uint32_t k, const float box[4])
    {
        if (key == k)
            return;
        key = k;
        std::copy(box, box + 4, b0);
        std::copy(box, box + 4, last);
        same = 0;
    }
    void stop() { key = 0; }
    bool feed(uint32_t k, const float box[4], Anchor &out)
    {
        if (!key || k != key)
            return false;
        bool unchanged = true;
        for (int i = 0; i < 4; i++)
            unchanged = unchanged && std::fabs(box[i] - last[i]) < 1e-4f;
        if (!unchanged) {
            std::copy(box, box + 4, last);
            same = 0;
            return false;
        }
        float dw = (box[2] - box[0]) - (b0[2] - b0[0]), dh = (box[3] - box[1]) - (b0[3] - b0[1]);
        if (++same < 2 || std::fabs(dw) < 1e-3f || std::fabs(dh) < 1e-3f)
            return false;
        out.fx = snap_anchor(-(box[0] - b0[0]) / dw);
        out.fy = snap_anchor(-(box[1] - b0[1]) / dh);
        key = 0;
        return true;
    }
};

// The values to put back on Esc: every widget touched since the edit started, saved the first time it's touched.
struct CancelItem {
    uint32_t key;
    float x, y, scale;
    uint8_t on;
};
struct CancelSet {
    std::vector<CancelItem> items;
    bool wants(uint32_t key) const
    {
        for (const CancelItem &i : items)
            if (i.key == key)
                return false;
        return true;
    }
    void add(const CancelItem &i)
    {
        if (wants(i.key))
            items.push_back(i);
    }
    void clear() { items.clear(); }
};

// Whether to hold input focus this frame. Focus is the only way to get the wheel, but it also keeps Enter/Esc from
// the game. We hold it only while the mouse is moving or the wheel is turning over a widget, and give it back once
// the mouse rests (moved_ms since the last mouse move, wheel_ms since the last wheel notch).
inline constexpr int kFocusMoveMs = 500, kFocusWheelMs = 600;
inline bool want_focus(bool hover, bool dragging, bool edit_open, bool holdoff, int moved_ms, int wheel_ms)
{
    if (dragging)
        return true;
    if (!hover)
        return false;
    bool wheel = wheel_ms < kFocusWheelMs, moving = moved_ms < kFocusMoveMs;
    if (edit_open)
        return moving || wheel;
    return wheel || (moving && !holdoff); // a resting mouse never keeps Esc from the game
}

// The shift that brings a box back inside the frame (the game refuses to save a layout with an element off-screen).
// Returns false when it is already inside, give or take kOnscreenTol.
inline bool onscreen_shift(const float box[4], float &sx, float &sy)
{
    auto shift = [](float lo, float hi, float half) {
        if (hi - lo >= 2 * half)
            return -half - lo;
        if (lo < -half - kOnscreenTol)
            return -half - lo;
        if (hi > half + kOnscreenTol)
            return half - hi;
        return 0.0f;
    };
    sx = shift(box[0], box[2], kHalfW);
    sy = shift(box[1], box[3], kHalfH);
    if (std::fabs(sx) <= kOnscreenTol)
        sx = 0;
    if (std::fabs(sy) <= kOnscreenTol)
        sy = 0;
    return sx != 0 || sy != 0;
}

// ---- copying a layout to the other sessions ----
// The game keeps one HUD layout per session type. A widget's key in a layout is djb2(layout name + widget name)
// (Swofty core: hud/slots.rs element_key), e.g. "race" + "dial_f1" = 647083312.
inline constexpr const char *kSessions[] = {"race", "qualifying", "practice", "time_trial", "elimination"};
inline constexpr size_t kMaxNameLen = 64;

inline uint32_t djb2(std::string_view s, uint32_t h = 5381)
{
    for (unsigned char c : s)
        h = h * 33 + c;
    return h;
}

inline uint32_t element_key(std::string_view layout, std::string_view name) { return djb2(name, djb2(layout)); }

// Which session a layout is, from widgets every layout has. -1 when none matches.
inline int layout_prefix(const std::vector<uint32_t> &keys)
{
    for (int i = 0; i < int(std::size(kSessions)); i++)
        for (const char *n : {"dial_f1", "minimap"})
            if (std::find(keys.begin(), keys.end(), element_key(kSessions[i], n)) != keys.end())
                return i;
    return -1;
}

// Pairs the same widget across two layouts without knowing its name. djb2(prefix + name) is
// djb2(prefix) * 33^len(name) + f(name), so key - djb2(prefix) * 33^len is the same in both layouts for the same
// widget. Tries every name length up to kMaxNameLen; a wrong match would need a 32-bit collision.
inline std::vector<std::pair<uint32_t, uint32_t>> pair_layouts(const std::vector<uint32_t> &src, uint32_t src_prefix,
                                                               const std::vector<uint32_t> &dst, uint32_t dst_prefix)
{
    std::vector<std::pair<uint32_t, uint32_t>> out;
    std::vector<bool> done(src.size());
    uint32_t p = 1;
    for (size_t len = 1; len <= kMaxNameLen; len++) {
        p *= 33;
        std::unordered_map<uint32_t, uint32_t> inner;
        for (uint32_t k : dst)
            inner.emplace(k - dst_prefix * p, k);
        for (size_t i = 0; i < src.size(); i++) {
            if (done[i])
                continue;
            auto it = inner.find(src[i] - src_prefix * p);
            if (it != inner.end()) {
                out.push_back({src[i], it->second});
                done[i] = true;
            }
        }
    }
    return out;
}

} // namespace dd
