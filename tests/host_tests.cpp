// Host tests for the game-free headers. Run in the cloud:
//   clang++ -std=c++23 -Wall -Wextra -Inative/src tests/host_tests.cpp -o /tmp/ht && /tmp/ht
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
#define NEAR(a, b) CHECK(std::fabs(double(a) - double(b)) < 1e-4)

// ---- fake heap: real host buffers; only registered ranges are readable/writable ----
struct FakeHeap {
    std::vector<std::unique_ptr<std::vector<uint8_t>>> blocks;
    uintptr_t alloc(size_t n)
    {
        blocks.push_back(std::make_unique<std::vector<uint8_t>>(n, 0));
        return reinterpret_cast<uintptr_t>(blocks.back()->data());
    }
    bool readable(uintptr_t a, size_t n) const
    {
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
