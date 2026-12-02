// Host tests for the game-free headers. Run in the cloud:
//   clang++ -std=c++23 -Wall -Wextra -Inative/src tests/host_tests.cpp -o /tmp/ht && /tmp/ht
#include "drag_logic.hpp"
#include "osd_data.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_fail = 0, g_run = 0;
std::vector<std::pair<const char *, std::function<void()>>> &registry()
{
    static std::vector<std::pair<const char *, std::function<void()>>> r;
    return r;
}
struct Reg {
    Reg(const char *n, std::function<void()> f) { registry().push_back({n, f}); }
};
#define TEST(name)                                                                                                     \
    void name();                                                                                                       \
    Reg reg_##name(#name, name);                                                                                       \
    void name()
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                              \
            g_fail++;                                                                                                  \
        }                                                                                                              \
    } while (0)
#define NEAR(a, b) CHECK(std::fabs(double(a) - double(b)) < 1e-4 * std::fmax(1.0, std::fabs(double(b))))

// ---- fake heap: real host buffers; only registered ranges are readable/writable ----
struct FakeHeap {
    std::vector<std::unique_ptr<std::vector<uint8_t>>> blocks;
    uintptr_t alloc(size_t n)
    {
        blocks.push_back(std::make_unique<std::vector<uint8_t>>(n, 0));
        return reinterpret_cast<uintptr_t>(blocks.back()->data());
    }
    mutable int low_reads = 0; // reads near address 0: a null base pointer was followed
    bool readable(uintptr_t a, size_t n) const
    {
        if (a < 0x10000)
            low_reads++;
        for (auto &b : blocks) {
            uintptr_t lo = reinterpret_cast<uintptr_t>(b->data());
            if (a >= lo && a + n <= lo + b->size())
                return true;
        }
        return false;
    }
    bool writable(uintptr_t a, size_t n) const { return readable(a, n); }
    uintptr_t translate(uintptr_t a) const { return a; }
    void store(uintptr_t a, const void *src, size_t n) const { std::memcpy(reinterpret_cast<void *>(a), src, n); }
    template <class T> void put(uintptr_t a, T v) { std::memcpy(reinterpret_cast<void *>(a), &v, sizeof v); }
};

struct Fixture {
    FakeHeap h;
    uintptr_t data = 0, editor = 0, other = 0;
    Fixture()
    {
        data = h.alloc(0x700);
        // map: entries 11, 22, 33 (0x24 each), then one 'used' byte each right after them (the end of the
        // entries is the info pointer, as the core reads it)
        uintptr_t entries = 0, info = 0;
        uintptr_t block = h.alloc(3 * 0x24 + 3);
        entries = block;
        info = block + 3 * 0x24;
        h.put(data + 0x658, entries);
        h.put(data + 0x660, info);
        uint32_t keys[3] = {11, 22, 33};
        for (int i = 0; i < 3; i++) {
            uintptr_t e = entries + i * 0x24;
            h.put(e, keys[i]);
            h.put(e + 0x8, float(i));
            h.put(e + 0xc, float(-i));
            h.put<uint8_t>(e + 0x10, 1);
            h.put(e + 0x14, 1.0f);
            h.put(e + 0x18, 1.0f);
            h.put<uint8_t>(info + i, 1);
        }
        uintptr_t e22 = entries + 0x24;
        h.put(e22 + 0x8, 1.5f);
        h.put(e22 + 0xc, -2.0f);
        h.put(e22 + 0x18, 1.25f);

        // layouts: [0] plain list {33}, [1] with one filter {11, 22}
        uintptr_t list = h.alloc(16);
        uintptr_t l0 = h.alloc(0x40), l1 = h.alloc(0x40);
        uintptr_t k0 = h.alloc(4);
        h.put<uint32_t>(k0, 33);
        h.put<uint32_t>(l0 + 0x10, 1);
        h.put(l0 + 0x18, k0);
        uintptr_t filters = h.alloc(0x28), fk = h.alloc(8);
        h.put<uint32_t>(fk, 11);
        h.put<uint32_t>(fk + 4, 22);
        h.put(filters + 0x10, fk);
        h.put(filters + 0x18, fk + 8);
        h.put(l1 + 0x28, filters);
        h.put(l1 + 0x30, filters + 0x28);
        h.put(list, l0);
        h.put(list + 8, l1);
        h.put(data + 0x2e0, list);
        h.put(data + 0x2e8, list + 16);

        // controllers: one race controller, one editor controller, both listeners of the data
        other = h.alloc(0x140);
        editor = h.alloc(0x140);
        h.put<uint8_t>(editor + 0x8a, 1);
        h.put<int32_t>(editor + 0x90, 0);
        h.put<int32_t>(editor + 0x94, 1);
        uintptr_t lst = h.alloc(0x20);
        h.put(lst + 8, other);
        h.put(lst + 0x18, editor);
        h.put(data + 0x6c8, lst);
        h.put(data + 0x6d0, lst + 0x20);

        // editor selection boxes: one record for key 22
        uintptr_t rec = h.alloc(0x40);
        h.put<uint32_t>(rec, 22);
        h.put(rec + 0x10, -1.0f);
        h.put(rec + 0x14, -1.0f);
        h.put(rec + 0x20, 2.0f);
        h.put(rec + 0x24, 0.5f);
        h.put<uint8_t>(rec + 0x34, 1);
        uintptr_t boxes = h.alloc(8 + 1);
        h.put(boxes, rec);
        h.put<uint8_t>(boxes + 8, 1);
        h.put(editor + 0x130, boxes);
        h.put(editor + 0x138, boxes + 8);
    }
};

// ---- Task 1 ----

TEST(editor_ctrl_finds_editor)
{
    Fixture f;
    osd::Data<FakeHeap> d{f.h};
    CHECK(d.editor_ctrl(f.data) == f.editor);
}

TEST(layout_keys_uses_filter)
{
    Fixture f;
    osd::Data<FakeHeap> d{f.h};
    auto k = d.layout_keys(f.data, f.editor);
    CHECK((k == std::vector<uint32_t>{11, 22}));
    CHECK(d.layout_index(f.editor) == 1);
    CHECK(d.filter_index(f.editor) == 0);
}

TEST(layout_keys_plain_layout)
{
    Fixture f;
    f.h.put<int32_t>(f.editor + 0x94, 0);
    osd::Data<FakeHeap> d{f.h};
    CHECK((d.layout_keys(f.data, f.editor) == std::vector<uint32_t>{33}));
}

TEST(read_widget_fields)
{
    Fixture f;
    osd::Data<FakeHeap> d{f.h};
    osd::Widget w;
    CHECK(d.read(f.data, f.editor, 22, w));
    CHECK(w.key == 22);
    NEAR(w.x, 1.5);
    NEAR(w.y, -2);
    NEAR(w.scale, 1.25);
    CHECK(w.on);
    CHECK(w.has_box);
    NEAR(w.box[0], -1);
    NEAR(w.box[1], -1);
    NEAR(w.box[2], 2);
    NEAR(w.box[3], 0.5);
}

TEST(write_then_read)
{
    Fixture f;
    osd::Data<FakeHeap> d{f.h};
    CHECK(d.write(f.data, 22, 3, 4, 0.75f, false));
    osd::Widget w;
    CHECK(d.read(f.data, f.editor, 22, w));
    NEAR(w.x, 3);
    NEAR(w.y, 4);
    NEAR(w.scale, 0.75);
    CHECK(!w.on);
}

TEST(missing_key_fails)
{
    Fixture f;
    osd::Data<FakeHeap> d{f.h};
    osd::Widget w;
    CHECK(!d.read(f.data, f.editor, 99, w));
    CHECK(!d.write(f.data, 99, 0, 0, 1, true));
}

TEST(unreadable_pointer_fails_safely)
{
    Fixture f;
    f.h.put<uintptr_t>(f.data + 0x658, 0x1234);
    f.h.put<uintptr_t>(f.data + 0x2e0, 0);
    osd::Data<FakeHeap> d{f.h};
    osd::Widget w;
    CHECK(!d.read(f.data, f.editor, 22, w));
    CHECK(!d.write(f.data, 22, 0, 0, 1, true));
    CHECK(d.layout_keys(f.data, f.editor).empty());
    CHECK(d.editor_ctrl(0) == 0);
}

// ---- Task 2 ----

osd::Widget box_widget(uint32_t key, float x0, float y0, float x1, float y1)
{
    osd::Widget w;
    w.key = key;
    w.x = (x0 + x1) / 2;
    w.y = (y0 + y1) / 2;
    w.has_box = true;
    w.box[0] = x0;
    w.box[1] = y0;
    w.box[2] = x1;
    w.box[3] = y1;
    return w;
}

TEST(px_units_round_trip_1080p)
{
    float b[4] = {-9.6f, -5.4f, 9.6f, 5.4f};
    dd::Rect r = dd::to_px(b, {1920, 1080});
    NEAR(r.x, 0);
    NEAR(r.y, 0);
    NEAR(r.w, 1920);
    NEAR(r.h, 1080);
}

TEST(px_units_round_trip_ultrawide)
{
    float b[4] = {-9.6f, -5.4f, 9.6f, 5.4f};
    dd::Rect r = dd::to_px(b, {3440, 1440});
    NEAR(r.x, 0);
    NEAR(r.y, 0);
    NEAR(r.w, 3440);
    NEAR(r.h, 1440);
    float dx = 0, dy = 0;
    dd::px_to_units(344, -144, {3440, 1440}, dx, dy);
    NEAR(dx, 1.92);
    NEAR(dy, 1.08);
}

TEST(pick_smallest_under_cursor)
{
    std::vector<osd::Widget> ws = {box_widget(1, -4, -4, 4, 4), box_widget(2, -1, -1, 1, 1)};
    dd::Picker p;
    dd::Frame f{1920, 1080};
    CHECK(p.pick(ws, 960, 540, f, false) == 2); // the centre of the frame: inside both
    CHECK(p.pick(ws, 10, 10, f, false) == 0);   // the top-left corner: inside neither
}

TEST(cycle_wraps_through_stack)
{
    std::vector<osd::Widget> ws = {box_widget(3, -6, -3, 6, 3), box_widget(1, -1, -1, 1, 1),
                                   box_widget(2, -3, -2, 3, 2)};
    dd::Picker p;
    dd::Frame f{1920, 1080};
    CHECK(p.pick(ws, 960, 540, f, true) == 1);
    CHECK(p.pick(ws, 961, 540, f, true) == 2);
    CHECK(p.pick(ws, 960, 541, f, true) == 3);
    CHECK(p.pick(ws, 960, 540, f, true) == 1);
    CHECK(p.pick(ws, 960, 540, f, false) == 1); // hovering in place keeps the cycled pick
}

TEST(snap_to_left_edge)
{
    dd::Snap s;
    bool snapped = false;
    float guide = 0;
    float dx = s.snap_x(-9.5f, -5.0f, -0.05f, snapped, guide);
    CHECK(snapped);
    NEAR(guide, -9.6);
    NEAR(-9.5f + dx, -9.6);
}

TEST(snap_to_vertical_centre)
{
    dd::Snap s;
    bool snapped = false;
    float guide = 1;
    float dy = s.snap_y(-1.1f, 0.9f, 0.05f, snapped, guide); // the centre lands at -0.05
    CHECK(snapped);
    NEAR(guide, 0);
    NEAR((-1.1f + 0.9f) / 2 + dy, 0);
}

TEST(no_snap_far_from_guides)
{
    dd::Snap s;
    bool snapped = true;
    float guide = 0;
    float dx = s.snap_x(-3.0f, -1.0f, 0.1f, snapped, guide);
    CHECK(!snapped);
    NEAR(dx, 0.1);
}

TEST(clamp_keeps_box_inside_frame)
{
    osd::Widget w = box_widget(1, -12, -1, -10, 1);
    dd::clamp_inside(w);
    NEAR(w.box[0], -9.6);
    NEAR(w.box[2], -7.6);
    NEAR(w.x, -8.6);
    osd::Widget t = box_widget(2, -1, 4, 1, 6); // over the top
    dd::clamp_inside(t);
    NEAR(t.box[3], 5.4);
    NEAR(t.y, 4.4);
}

TEST(clamp_scale_limits)
{
    NEAR(dd::clamp_scale(0.3f), 0.5);
    NEAR(dd::clamp_scale(2.4f), 2.0);
    NEAR(dd::clamp_scale(1.1f), 1.1);
}

TEST(undo_lifo_and_cap)
{
    dd::Undo u;
    std::vector<uint32_t> layout;
    for (uint32_t i = 1; i <= 60; i++) {
        osd::Widget w;
        w.key = 1;
        w.x = float(i);
        u.push(w);
        layout = {1};
    }
    osd::Widget out;
    CHECK(u.pop(layout, out));
    NEAR(out.x, 60);
    int pops = 1;
    while (u.pop(layout, out))
        pops++;
    CHECK(pops == 50);
}

TEST(undo_skips_keys_not_in_layout)
{
    dd::Undo u;
    osd::Widget a, b;
    a.key = 1;
    b.key = 2;
    u.push(a);
    u.push(b);
    osd::Widget out;
    CHECK(u.pop({1}, out));
    CHECK(out.key == 1);
    CHECK(!u.pop({1}, out));
}

TEST(drag_cancels_when_key_leaves_layout)
{
    dd::Drag d{7, 100, 100, 0, 0};
    CHECK(d.active());
    d.cancel_if_missing({7, 8});
    CHECK(d.active());
    d.cancel_if_missing({1, 2});
    CHECK(!d.active());
}

// ---- final review fixes ----

TEST(write_refuses_key_not_in_layout)
{
    Fixture f;
    osd::Data<FakeHeap> d{f.h};
    CHECK(!d.write_in(f.data, {11, 22}, 33, 5, 5, 1, true)); // 33 is in the map but not in this layout
    osd::Widget w;
    CHECK(d.read(f.data, f.editor, 33, w));
    NEAR(w.x, 2);
    CHECK(d.write_in(f.data, {11, 22}, 22, 5, 5, 1, true));
}

TEST(null_ctrl_reads_nothing_near_zero)
{
    Fixture f;
    osd::Data<FakeHeap> d{f.h};
    CHECK(d.layout_keys(f.data, 0).empty());
    osd::Widget w;
    CHECK(d.read(f.data, 0, 22, w));
    CHECK(!w.has_box);
    CHECK(f.h.low_reads == 0);
}

TEST(filter_out_of_range_uses_layout_keys)
{
    Fixture f; // as ApplyData: a filter index past the list falls back to the layout's own key list
    uintptr_t list = 0;
    std::memcpy(&list, reinterpret_cast<void *>(f.data + 0x2e0), 8);
    uintptr_t l1 = 0;
    std::memcpy(&l1, reinterpret_cast<void *>(list + 8), 8);
    uintptr_t k = f.h.alloc(4);
    f.h.put<uint32_t>(k, 22);
    f.h.put<uint32_t>(l1 + 0x10, 1);
    f.h.put(l1 + 0x18, k);
    f.h.put<int32_t>(f.editor + 0x90, 5);
    osd::Data<FakeHeap> d{f.h};
    CHECK((d.layout_keys(f.data, f.editor) == std::vector<uint32_t>{22}));
    uintptr_t fb = 0;
    std::memcpy(&fb, reinterpret_cast<void *>(l1 + 0x28), 8);
    f.h.put(l1 + 0x30, fb); // an emptied filter list (begin == end)
    f.h.put<int32_t>(f.editor + 0x90, 0);
    CHECK((d.layout_keys(f.data, f.editor) == std::vector<uint32_t>{22}));
}

TEST(write_refuses_insane_entry)
{
    Fixture f; // a map that isn't laid out as we think: write nothing at all
    osd::Data<FakeHeap> d{f.h};
    uintptr_t entries = 0;
    std::memcpy(&entries, reinterpret_cast<void *>(f.data + 0x658), 8);
    f.h.put(entries + 0x24 + 0x18, 1e9f); // key 22's scale
    CHECK(!d.write(f.data, 22, 7, 7, 1, true));
    float x = 0;
    std::memcpy(&x, reinterpret_cast<void *>(entries + 0x24 + 0x8), 4);
    NEAR(x, 1.5);
    f.h.put(entries + 0x24 + 0x18, 1.0f);
    f.h.put(entries + 0x24 + 0x8, std::nanf(""));
    CHECK(!d.write(f.data, 22, 7, 7, 1, true));
}


TEST(anchor_learned_from_settled_box_right_top)
{
    // From the log: scale 1.0 -> 0.95 moved min, max stayed (the game scales around the top-right corner).
    float b0[4] = {4.72f, 1.27f, 8.66f, 3.05f};
    float b1[4] = {4.91f, 1.36f, 8.66f, 3.05f};
    dd::AnchorLearn L;
    L.start(77, b0);
    dd::Anchor a;
    CHECK(!L.feed(77, b0, a)); // the game hasn't laid out the new size yet
    CHECK(!L.feed(77, b0, a));
    CHECK(!L.feed(77, b0, a));
    CHECK(!L.feed(77, b1, a)); // new size seen once: may still be animating
    CHECK(!L.feed(77, b1, a));
    CHECK(L.feed(77, b1, a)); // unchanged for 3 frames: settled
    NEAR(a.fx, 1);
    NEAR(a.fy, 1);
    CHECK(!L.active());
}

TEST(anchor_snaps_to_centre_and_ignores_other_widgets)
{
    float b0[4] = {-2, 0, 2, 1};
    float b1[4] = {-1.9f, 0.02f, 1.9f, 0.97f}; // shrank around the middle in x, near the top in y
    dd::AnchorLearn L;
    L.start(5, b0);
    dd::Anchor a;
    CHECK(!L.feed(6, b1, a));
    L.feed(5, b1, a);
    L.feed(5, b1, a);
    CHECK(L.feed(5, b1, a));
    NEAR(a.fx, 0.5f);
    NEAR(a.fy, 0.5f); // 0.02 / 0.05 = 0.4 -> nearest of 0, 0.5, 1
}

TEST(centre_compensation_keeps_centre)
{
    // Right/top anchored, base 3.94 x 1.78, shrink by 0.05: move left 0.0985 and down 0.0445.
    float dx = 0, dy = 0;
    dd::centre_comp({1, 1}, 3.94f, 1.78f, -0.05f, dx, dy);
    NEAR(dx, -0.0985f);
    NEAR(dy, -0.0445f);
    dd::centre_comp({0.5f, 0}, 4, 2, 0.1f, dx, dy); // centre anchored x: nothing; bottom anchored y grows up
    NEAR(dx, 0);
    NEAR(dy, -0.1f);
}

TEST(cancel_set_adds_each_widget_once)
{
    dd::CancelSet cs;
    CHECK(cs.wants(10));
    cs.add({10, 1, 2, 1, 1});
    CHECK(!cs.wants(10));
    CHECK(cs.wants(11));
    cs.add({11, 3, 4, 1, 1});
    cs.add({10, 9, 9, 1, 1}); // already saved: first values kept
    CHECK(cs.items.size() == 2);
    NEAR(cs.items[0].x, 1);
    cs.clear();
    CHECK(cs.wants(10));
}

TEST(focus_during_edit_follows_mouse_motion_so_wheel_works_after_a_drag)
{
    // No edit: same rule, so a resting mouse never keeps Esc from the game (the leave prompt must always open);
    // just after a drag (holdoff) only the wheel takes it.
    CHECK(dd::want_focus(true, false, false, false, 100, 9999));
    CHECK(!dd::want_focus(true, false, false, false, 9999, 9999));
    CHECK(!dd::want_focus(true, false, false, true, 0, 9999));
    CHECK(dd::want_focus(true, false, false, true, 0, 100));
    CHECK(dd::want_focus(false, true, true, false, 9999, 9999));
    CHECK(!dd::want_focus(false, false, true, false, 0, 0));
    // Edit open, cursor on a widget: focus while the mouse is moving or the wheel is turning, so the wheel arrives
    // right after a drag; let go once the mouse rests so Enter/Esc reach the game.
    CHECK(dd::want_focus(true, false, true, true, 100, 9999));
    CHECK(dd::want_focus(true, false, true, false, 9999, 300));
    CHECK(!dd::want_focus(true, false, true, false, 700, 9999));
}

TEST(onscreen_shift_brings_box_back_inside)
{
    float sx = 0, sy = 0;
    float in_box[4] = {-2, -1, 2, 1};
    CHECK(!dd::onscreen_shift(in_box, sx, sy));
    float left[4] = {-12, -1, -9, 1}; // 2.4 past the left edge
    CHECK(dd::onscreen_shift(left, sx, sy));
    NEAR(sx, 2.4f);
    NEAR(sy, 0);
    float low[4] = {0, -6, 2, -5}; // 0.6 below the bottom
    CHECK(dd::onscreen_shift(low, sx, sy));
    NEAR(sx, 0);
    NEAR(sy, 0.6f);
    float edge[4] = {-9.61f, 0, -8, 1}; // within the tolerance: leave it
    CHECK(!dd::onscreen_shift(edge, sx, sy));
}

TEST(picker_skips_boxes_covering_most_of_the_screen)
{
    std::vector<osd::Widget> ws(2);
    ws[0].key = 1;
    ws[0].has_box = true;
    float full[4] = {-9.6f, -5.4f, 9.6f, 5.4f};
    std::copy(full, full + 4, ws[0].box);
    ws[1].key = 2;
    ws[1].has_box = true;
    float small[4] = {-1, -1, 1, 1};
    std::copy(small, small + 4, ws[1].box);
    dd::Picker p;
    dd::Frame f{1920, 1080};
    CHECK(p.pick(ws, 100, 100, f, false) == 0); // only the full-screen box is there: nothing to grab
    CHECK(p.pick(ws, 960, 540, f, false) == 2);
}

TEST(element_key_matches_swofty)
{
    CHECK(dd::element_key("qualifying", "minimap") == 1516591561u);
}

TEST(layouts_pair_up_by_hash_without_names)
{
    const char *names[] = {"minimap", "dial_f1", "leaderboard", "mirror", "x", "a_much_longer_widget_name_here"};
    std::vector<uint32_t> race, quali;
    for (const char *n : names) {
        race.push_back(dd::element_key("race", n));
        quali.push_back(dd::element_key("qualifying", n));
    }
    race.push_back(dd::element_key("race", "race_only_widget"));
    std::reverse(quali.begin(), quali.end()); // order must not matter
    auto pairs = dd::pair_layouts(race, dd::djb2("race"), quali, dd::djb2("qualifying"));
    CHECK(pairs.size() == 6);
    for (auto [s, t] : pairs)
        for (const char *n : names)
            if (s == dd::element_key("race", n))
                CHECK(t == dd::element_key("qualifying", n));
}

TEST(layout_prefix_found_from_known_widgets)
{
    std::vector<uint32_t> keys = {dd::element_key("time_trial", "minimap"), 12345};
    CHECK(dd::layout_prefix(keys) == 3);
    std::vector<uint32_t> none = {1, 2, 3};
    CHECK(dd::layout_prefix(none) == -1);
}

} // namespace

int main()
{
    for (auto &[name, fn] : registry()) {
        int before = g_fail;
        fn();
        g_run++;
        std::printf("%s %s\n", g_fail == before ? "ok  " : "FAIL", name);
    }
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("all tests passed (%d)\n", g_run);
    return 0;
}
