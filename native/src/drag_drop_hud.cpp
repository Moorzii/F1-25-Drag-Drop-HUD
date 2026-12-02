// Drag & Drop HUD: mouse controls for F1 25's OSD customisation screen.
//
//   Left drag      move a widget (snaps to the screen edges and centre; hold Shift to place freely)
//   Wheel          resize the widget under the cursor, from its centre
//   Right click    hide / show the widget under the cursor
//   Ctrl+Z         undo the last mouse change
//   Enter / Esc    the game's own Confirm / Cancel (rest the mouse first)
//
// Every mouse change goes through the game's own edit flow, so Confirm, Cancel and the save prompt on leaving
// work exactly as with the d-pad. On the first change of an edit we do what a d-pad nudge does: select the widget
// (+0x8c), set the edit flag (+0x9b) and raise started_editing_element through Vm_Raise_NodeEvent_WithArgPairs.
// The position map is written directly, to the widget and the keys the game links to it, then ApplyData redraws.
//
// Bindings: Game_HudCustomisation_ApplyData (wrap + call) and Vm_Raise_NodeEvent_WithArgPairs (call). Nothing else.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <swofty/events.hpp>
#include <swofty/hud_slot.hpp>
#include <swofty/mem.hpp>
#include <swofty/mixin.hpp>
#include <swofty/overlay.hpp>

#include "drag_logic.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

SWOFTY_SETTING(bool, snap, true);

namespace {

namespace ov = swofty::overlay;
namespace hs = swofty::hud_slot;
using clk = std::chrono::steady_clock;

#ifdef DD_TEST_BUILD
constexpr const char *kTag = "[drag-drop-hud] hp4";
#else
constexpr const char *kTag = "[drag-drop-hud]";
#endif

// The HUD customisation data (the object hud_customisation.xml loads into).
constexpr uintptr_t kCtrlData = 0x68;                      // controller -> data
constexpr uintptr_t kMapEntries = 0x658, kMapInfo = 0x660; // data+0x640 map: 0x24-byte entries, one info byte each
constexpr uintptr_t kEntry = 0x24;
constexpr uintptr_t kEX = 0x8, kEY = 0xc, kEOn = 0x10, kEOpacity = 0x14, kEScale = 0x18;
constexpr uintptr_t kListeners = 0x6c8, kListenersEnd = 0x6d0, kListener = 0x10;
constexpr uintptr_t kLayouts = 0x2e0, kLayoutsEnd = 0x2e8;
constexpr uintptr_t kElemList = 0x2b8, kElemRec = 0xf0; // the element list ApplyData walks (records at +0x8..+0x10)
constexpr uintptr_t kLinkEntries = 0x6f8, kLinkInfo = 0x700, kLinkEntry = 0x28; // data+0x6e0 link map
// The controller (ApplyData's self).
constexpr uintptr_t kCEditor = 0x8a, kCSelection = 0x8c, kCFilter = 0x90, kCLayout = 0x94, kCEditing = 0x9b;
constexpr uintptr_t kCBoxes = 0x130, kCBoxesInfo = 0x138;
// A layout and its filters.
constexpr uintptr_t kLCount = 0x10, kLKeys = 0x18, kLFilters = 0x28, kLFiltersEnd = 0x30, kFilter = 0x28;
constexpr uintptr_t kFKeys = 0x10, kFKeysEnd = 0x18;
// A selection box record.
constexpr uintptr_t kBMin = 0x10, kBMax = 0x20, kBValid = 0x34;
constexpr size_t kMaxCount = 4096;

constexpr uint32_t kStartedEditing = 0x55fb17a8; // started_editing_element
constexpr uint32_t kVkEsc = VK_ESCAPE, kVkZ = 'Z', kVkC = 'C';
constexpr float kWheelStep = 0.05f;   // scale per wheel notch
constexpr int kWheelBurstMs = 800;    // wheel notches closer than this are one undo step
constexpr float kNearPx = 200;        // other widgets within this distance of the cursor get a faint outline

// Colours (RGBA).
constexpr uint32_t kHot = 0xffd200ffu, kNear = 0xffffff40u, kHidden = 0x8c90a8b0u, kGuide = 0xffd200a0u;
constexpr uint32_t kCursorFill = 0xffffffffu, kCursorEdge = 0x14161fffu;

// ---- memory ---------------------------------------------------------------------------------------------------

template <class T> bool rd(uintptr_t a, T &out)
{
    if (!a || !swofty::mem::readable(a, sizeof(T)))
        return false;
    std::memcpy(&out, reinterpret_cast<const void *>(a), sizeof(T));
    return true;
}

// readable() also accepts read-only pages, so writes check the page really is writable.
bool writable(uintptr_t a, size_t n)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (!a || !VirtualQuery(reinterpret_cast<const void *>(a), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT)
        return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))
        return false;
    DWORD w = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & w))
        return false;
    return a + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize || writable(a + n - 1, 1);
}

template <class T> bool wr(uintptr_t a, const T &v)
{
    if (!writable(a, sizeof(T)))
        return false;
    std::memcpy(reinterpret_cast<void *>(a), &v, sizeof(T));
    return true;
}

uintptr_t ptr(uintptr_t a)
{
    uintptr_t v = 0;
    return rd(a, v) ? v : 0;
}

// ---- state --------------------------------------------------------------------------------------------------

struct Elem {
    uint32_t key = 0;
    float x = 0, y = 0, opacity = 1, scale = 1;
    bool on = true;
    bool has_box = false;
    float box[4] = {}; // min x, min y, max x, max y in HUD units (origin at the centre, y up)
};

using ApplyFn = void (*)(void *self, uint32_t flags);
ApplyFn g_orig_apply = nullptr; // set by the mixin chain
ApplyFn g_apply = nullptr;      // the binding's own address, for calling it ourselves
using RaiseFn = void (*)(void *el, uint32_t *event_id, void *k1, void *v1, void *k2, void *v2);
RaiseFn g_raise = nullptr;

std::atomic<uintptr_t> g_data{0};

// Flow thread -> paint: the current layout's widgets.
std::mutex g_mu;
std::vector<Elem> g_snapshot;
bool g_snap_editor = false;

// Paint -> flow thread: queued changes.
struct Action {
    enum Kind { move, scale, toggle, restore, cancel, copy_all } kind = move;
    uint32_t key = 0;
    float x = 0, y = 0;   // move / restore: the new position
    float dscale = 0;     // scale
    float s = 1;          // restore: the scale
    bool on = true;       // restore: shown or hidden
};
std::mutex g_act_mu;
std::vector<Action> g_actions;
std::atomic<bool> g_edit_pending{false};
std::atomic<int> g_copy_result{0};  // flow -> paint: sessions the last copy went to (-1: refused), shown as a banner
std::atomic<int> g_copy_serial{0}; // the game's edit was started by us and is still open (paint reads it)

void queue(const Action &a)
{
    std::lock_guard<std::mutex> lk(g_act_mu);
    if (a.kind == Action::move)
        for (Action &q : g_actions)
            if (q.kind == Action::move && q.key == a.key) {
                q = a; // a drag only needs its latest position
                return;
            }
    g_actions.push_back(a);
}

// ---- the binding --------------------------------------------------------------------------------------------

void hook_apply(void *self, uint32_t flags)
{
    uintptr_t d = ptr(reinterpret_cast<uintptr_t>(self) + kCtrlData);
    if (d)
        g_data.store(d);
    g_orig_apply(self, flags);
}

// ---- reading the data ---------------------------------------------------------------------------------------

uintptr_t editor_ctrl(uintptr_t d)
{
    uintptr_t b = ptr(d + kListeners), e = ptr(d + kListenersEnd);
    if (!b || e <= b || (e - b) / kListener > 64)
        return 0;
    for (uintptr_t at = b; at < e; at += kListener) {
        uintptr_t c = ptr(at + 8);
        uint8_t mode = 0;
        if (c && rd(c + kCEditor, mode) && mode)
            return c;
    }
    return 0;
}

// The keys ApplyData walks for this controller: the current filter's list when the layout has filters, else
// the layout's own list.
std::vector<uint32_t> layout_keys(uintptr_t d, uintptr_t c)
{
    std::vector<uint32_t> out;
    int32_t layout = -1, filter = -1;
    uintptr_t list = ptr(d + kLayouts), end = ptr(d + kLayoutsEnd);
    if (!rd(c + kCLayout, layout) || layout < 0 || !list || end <= list || size_t(layout) >= (end - list) / 8)
        return out;
    uintptr_t l = ptr(list + size_t(layout) * 8);
    if (!l)
        return out;
    uintptr_t fb = ptr(l + kLFilters), fe = ptr(l + kLFiltersEnd);
    if (fb) {
        if (!rd(c + kCFilter, filter) || filter < 0 || fe <= fb || size_t(filter) >= (fe - fb) / kFilter)
            return out;
        uintptr_t f = fb + size_t(filter) * kFilter;
        uintptr_t kb = ptr(f + kFKeys), ke = ptr(f + kFKeysEnd);
        for (uintptr_t k = kb; kb && k < ke && out.size() < kMaxCount; k += 4) {
            uint32_t v = 0;
            if (rd(k, v))
                out.push_back(v);
        }
        return out;
    }
    uint32_t count = 0;
    uintptr_t keys = ptr(l + kLKeys);
    if (!rd(l + kLCount, count) || count > kMaxCount)
        return out;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t v = 0;
        if (rd(keys + i * 4, v))
            out.push_back(v);
    }
    return out;
}

// Every key of one layout: its own list plus every filter's list.
std::vector<uint32_t> layout_all_keys(uintptr_t l)
{
    std::vector<uint32_t> out;
    uint32_t count = 0;
    uintptr_t keys = ptr(l + kLKeys);
    if (keys && rd(l + kLCount, count) && count <= kMaxCount)
        for (uint32_t i = 0; i < count; i++) {
            uint32_t v = 0;
            if (rd(keys + i * 4, v))
                out.push_back(v);
        }
    uintptr_t fb = ptr(l + kLFilters), fe = ptr(l + kLFiltersEnd);
    if (fb && fe > fb && (fe - fb) / kFilter <= 64)
        for (uintptr_t f = fb; f < fe; f += kFilter) {
            uintptr_t kb = ptr(f + kFKeys), ke = ptr(f + kFKeysEnd);
            for (uintptr_t k = kb; kb && k < ke && out.size() < kMaxCount; k += 4) {
                uint32_t v = 0;
                if (rd(k, v) && std::find(out.begin(), out.end(), v) == out.end())
                    out.push_back(v);
            }
        }
    return out;
}

std::vector<uintptr_t> all_layouts(uintptr_t d)
{
    std::vector<uintptr_t> out;
    uintptr_t list = ptr(d + kLayouts), end = ptr(d + kLayoutsEnd);
    if (!list || end <= list || (end - list) / 8 > 32)
        return out;
    for (uintptr_t at = list; at < end; at += 8)
        out.push_back(ptr(at));
    return out;
}

// Per-frame indexes of the game's hash tables: each table is read in one go (one readable() check per array instead
// of one per field), then looked up by key. Addresses only; values are read when used, so writes and ApplyData
// within the frame are seen.
template <class T> bool rd_array(uintptr_t a, size_t n, std::vector<T> &out)
{
    out.clear();
    if (!a || !n || n > (1u << 16) || !swofty::mem::readable(a, n * sizeof(T)))
        return false;
    out.resize(n);
    std::memcpy(out.data(), reinterpret_cast<const void *>(a), n * sizeof(T));
    return true;
}

struct Index {
    uintptr_t d = 0, c = 0;
    std::unordered_map<uint32_t, uintptr_t> entry; // key -> map entry
    std::unordered_map<uint32_t, uintptr_t> box;   // key -> selection box record
    std::unordered_map<uint32_t, uintptr_t> link;  // key -> link map entry
};
Index g_ix;

// Indexes a table of `stride`-byte slots at entries..info with one used byte per slot at info. With deref, slots are
// pointers to records whose key is at +0; otherwise the key is at the slot's start.
void index_table(uintptr_t entries, uintptr_t info, size_t stride, bool deref, std::unordered_map<uint32_t, uintptr_t> &out)
{
    out.clear();
    if (!entries || info <= entries || (info - entries) % stride)
        return;
    size_t n = (info - entries) / stride;
    std::vector<uint8_t> used, raw;
    if (!rd_array(info, n, used) || !rd_array(entries, n * stride, raw))
        return;
    for (size_t i = 0; i < n; i++) {
        if (!used[i])
            continue;
        uintptr_t at = entries + i * stride;
        if (deref) {
            uintptr_t rec = 0;
            std::memcpy(&rec, raw.data() + i * stride, 8);
            uint32_t k = 0;
            if (rec && rd(rec, k))
                out.emplace(k, rec);
        } else {
            uint32_t k = 0;
            std::memcpy(&k, raw.data() + i * stride, 4);
            out.emplace(k, at);
        }
    }
}

void build_index(uintptr_t d, uintptr_t c)
{
    g_ix.d = d;
    g_ix.c = c;
    index_table(ptr(d + kMapEntries), ptr(d + kMapInfo), kEntry, false, g_ix.entry);
    index_table(ptr(c + kCBoxes), ptr(c + kCBoxesInfo), 8, true, g_ix.box);
    index_table(ptr(d + kLinkEntries), ptr(d + kLinkInfo), kLinkEntry, false, g_ix.link);
}

uintptr_t entry_at(uintptr_t d, uint32_t key)
{
    if (g_ix.d != d)
        return 0;
    auto it = g_ix.entry.find(key);
    return it == g_ix.entry.end() ? 0 : it->second;
}

bool read_elem(uintptr_t at, Elem &e)
{
    uint8_t on = 1;
    if (!rd(at, e.key) || !rd(at + kEX, e.x) || !rd(at + kEY, e.y) || !rd(at + kEOn, on) ||
        !rd(at + kEOpacity, e.opacity) || !rd(at + kEScale, e.scale))
        return false;
    if (!std::isfinite(e.x) || !std::isfinite(e.y) || !std::isfinite(e.scale))
        return false;
    e.on = on != 0;
    return true;
}

void read_box(uintptr_t c, Elem &e)
{
    if (g_ix.c != c)
        return;
    auto it = g_ix.box.find(e.key);
    if (it == g_ix.box.end())
        return;
    uint8_t rec[0x38];
    if (!rd(it->second, rec))
        return;
    float mn[2], mx[2];
    std::memcpy(mn, rec + kBMin, sizeof mn);
    std::memcpy(mx, rec + kBMax, sizeof mx);
    if (rec[kBValid] && mx[0] > mn[0] && mx[1] > mn[1]) {
        e.has_box = true;
        e.box[0] = mn[0];
        e.box[1] = mn[1];
        e.box[2] = mx[0];
        e.box[3] = mx[1];
    }
}

// The child keys the game links to `key` (0x28-byte entries: key, vector of u32 at +0x10..+0x18), e.g. the dial's
// other variants. The game moves them all together; so do we.
std::vector<uint32_t> linked_keys(uintptr_t d, uint32_t key)
{
    std::vector<uint32_t> out;
    if (g_ix.d != d)
        return out;
    auto it = g_ix.link.find(key);
    if (it == g_ix.link.end())
        return out;
    uintptr_t vb = ptr(it->second + 0x10), ve = ptr(it->second + 0x18);
    if (!vb || ve < vb || (ve - vb) % 4 || (ve - vb) / 4 > 64)
        return out;
    rd_array(vb, (ve - vb) / 4, out);
    return out;
}

// The widget's index in the game's element list: what the game's selection (+0x8c) holds.
int32_t element_index(uintptr_t d, uint32_t key)
{
    uintptr_t b = ptr(d + kElemList + 8), e = ptr(d + kElemList + 0x10);
    if (!b || e <= b || (e - b) % kElemRec || (e - b) / kElemRec > 400)
        return -1;
    for (size_t i = 0; i < (e - b) / kElemRec; i++) {
        uint32_t k = 0;
        if (rd(b + i * kElemRec, k) && k == key)
            return int32_t(i);
    }
    return -1;
}

// ---- flow thread: the game's edit, changes -------------------------------------------------------------------

bool g_our_edit = false;   // the game's current element edit was started by us
uint32_t g_edit_key = 0;   // the widget the game's selection points at during our edit
dd::CancelSet g_edit_snap; // values from before our edit, for every widget touched (and its linked keys)

void snapshot_for_cancel(uintptr_t d, uint32_t key)
{
    std::vector<uint32_t> all = linked_keys(d, key);
    all.insert(all.begin(), key);
    for (uint32_t k : all) {
        uintptr_t at = entry_at(d, k);
        Elem e;
        if (at && read_elem(at, e))
            g_edit_snap.add({k, e.x, e.y, e.scale, uint8_t(e.on ? 1 : 0)});
    }
}

void restore_cancel(uintptr_t d, uintptr_t c)
{
    for (const dd::CancelItem &s : g_edit_snap.items) {
        uintptr_t at = entry_at(d, s.key);
        if (!at)
            continue;
        wr(at + kEX, s.x);
        wr(at + kEY, s.y);
        wr(at + kEScale, s.scale);
        wr(at + kEOn, s.on);
    }
    g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
    swofty::log("%s Esc: %zu change(s) put back", kTag, g_edit_snap.items.size());
    g_edit_snap.clear();
}

// What the game does on the first nudge of an edit, so Confirm/Cancel and the save prompt follow. During our open
// edit, a different widget just moves the game's selection to it.
void start_game_edit(uintptr_t d, uintptr_t c, uint32_t key)
{
    uint8_t editing = 0;
    if (!g_raise || !rd(c + kCEditing, editing))
        return;
    int32_t idx = element_index(d, key);
    if (editing) {
        if (g_our_edit && key != g_edit_key) {
            if (idx >= 0)
                wr(c + kCSelection, idx);
            g_edit_key = key;
        }
        return;
    }
    if (idx >= 0)
        wr(c + kCSelection, idx);
    uint8_t one = 1;
    if (!wr(c + kCEditing, one))
        return;
    uint32_t ev = kStartedEditing;
    g_raise(reinterpret_cast<void *>(c), &ev, nullptr, nullptr, nullptr, nullptr);
    g_our_edit = true;
    g_edit_pending = true;
    g_edit_key = key;
}

// Resize from the centre: the game scales each widget around its own anchor. The first resize of a widget learns
// that anchor once its box has settled; later resizes move the widget in the same write as the scale.
struct AnchorInfo {
    dd::Anchor a;
    float w0, h0; // box size at scale 1, HUD units
};
std::unordered_map<uint32_t, AnchorInfo> g_anchor;
dd::AnchorLearn g_learn;
float g_learn_s0 = 1;
clk::time_point g_learn_until;

// Moves a linked key's entry by the same change the main key got (as the game's own visitor does).
void apply_linked(uintptr_t d, uint32_t key, float dx, float dy, float dscale, bool on)
{
    for (uint32_t k : linked_keys(d, key)) {
        uintptr_t at = entry_at(d, k);
        Elem e;
        if (!at || !read_elem(at, e))
            continue;
        float x = e.x + dx, y = e.y + dy, sc = dd::clamp_scale(e.scale + dscale);
        uint8_t o = on ? 1 : 0;
        wr(at + kEX, x);
        wr(at + kEY, y);
        wr(at + kEScale, sc);
        wr(at + kEOn, o);
    }
}

void apply_action(uintptr_t d, uintptr_t c, const std::vector<uint32_t> &keys, const Action &a)
{
    uint8_t editing = 0;
    if (rd(c + kCEditing, editing) && editing && !g_our_edit) {
        static int warned = 0;
        if (warned++ < 3)
            swofty::log("%s the game's own edit is open: confirm or cancel it first", kTag);
        return;
    }
    if (std::find(keys.begin(), keys.end(), a.key) == keys.end())
        return; // the layout or filter changed under us
    uintptr_t at = entry_at(d, a.key);
    Elem before;
    if (!at || !read_elem(at, before))
        return;
    read_box(c, before);
    if (!g_our_edit)
        g_edit_snap.clear();
    if (g_edit_snap.wants(a.key))
        snapshot_for_cancel(d, a.key);

    Elem after = before;
    switch (a.kind) {
    case Action::move:
        after.x = a.x;
        after.y = a.y;
        if (g_learn.active())
            g_learn.stop();
        break;
    case Action::scale: {
        after.scale = dd::clamp_scale(before.scale + a.dscale);
        auto it = g_anchor.find(a.key);
        if (it != g_anchor.end()) {
            float dx = 0, dy = 0;
            dd::centre_comp(it->second.a, it->second.w0, it->second.h0, after.scale - before.scale, dx, dy);
            after.x += dx;
            after.y += dy;
        } else if (before.has_box && before.scale > 0 && (!g_learn.active() || g_learn.key != a.key)) {
            g_learn.start(a.key, before.box);
            g_learn_s0 = before.scale;
            g_learn_until = clk::now() + std::chrono::milliseconds(2000);
        }
        break;
    }
    case Action::toggle:
        after.on = !before.on;
        break;
    case Action::restore:
        after.x = a.x;
        after.y = a.y;
        after.scale = dd::clamp_scale(a.s);
        after.on = a.on;
        if (g_learn.active())
            g_learn.stop();
        break;
    case Action::cancel:
    case Action::copy_all:
        return;
    }
    uint8_t on = after.on ? 1 : 0;
    if (!wr(at + kEX, after.x) || !wr(at + kEY, after.y) || !wr(at + kEScale, after.scale) || !wr(at + kEOn, on)) {
        swofty::log("%s could not write widget %u", kTag, a.key);
        return;
    }
    apply_linked(d, a.key, after.x - before.x, after.y - before.y, after.scale - before.scale, after.on);
    start_game_edit(d, c, a.key);
    g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
}

// Copies the current layout (positions, sizes, shown/hidden) to every other session's layout, pairing widgets by
// their key hash. Goes into our open edit, so Enter keeps it (and the save prompt writes it) and Esc puts it back.
void copy_to_all(uintptr_t d, uintptr_t c, const std::vector<uint32_t> &keys, uint32_t focus_key)
{
    uint8_t editing = 0;
    if (rd(c + kCEditing, editing) && editing && !g_our_edit) {
        g_copy_result = -1;
        g_copy_serial++;
        swofty::log("%s copy refused: the game's own edit is open", kTag);
        return;
    }
    int32_t cur = -1;
    std::vector<uintptr_t> ls = all_layouts(d);
    if (!rd(c + kCLayout, cur) || cur < 0 || size_t(cur) >= ls.size() || !ls[cur])
        return;
    int src = dd::layout_prefix(layout_all_keys(ls[cur]));
    if (src < 0 || keys.empty()) {
        g_copy_result = -1;
        g_copy_serial++;
        swofty::log("%s copy: couldn't tell which session this layout is", kTag);
        return;
    }
    if (!g_our_edit)
        g_edit_snap.clear();
    int sessions = 0;
    for (size_t li = 0; li < ls.size(); li++) {
        if (int32_t(li) == cur || !ls[li])
            continue;
        std::vector<uint32_t> lk = layout_all_keys(ls[li]);
        int dst = dd::layout_prefix(lk);
        if (dst < 0 || dst == src)
            continue;
        auto pairs = dd::pair_layouts(keys, dd::djb2(dd::kSessions[src]), lk, dd::djb2(dd::kSessions[dst]));
        int n = 0;
        for (auto [sk, tk] : pairs) {
            uintptr_t sa = entry_at(d, sk), ta = entry_at(d, tk);
            Elem es, et;
            if (!sa || !ta || !read_elem(sa, es) || !read_elem(ta, et))
                continue;
            if (g_edit_snap.wants(tk))
                snapshot_for_cancel(d, tk);
            uint8_t on = es.on ? 1 : 0;
            if (!wr(ta + kEX, es.x) || !wr(ta + kEY, es.y) || !wr(ta + kEScale, es.scale) || !wr(ta + kEOn, on))
                continue;
            apply_linked(d, tk, es.x - et.x, es.y - et.y, es.scale - et.scale, es.on);
            n++;
        }
        swofty::log("%s copy: %s -> %s, %d of %zu widget(s) (%zu paired)", kTag, dd::kSessions[src], dd::kSessions[dst],
                    n, keys.size(), pairs.size());
        if (n)
            sessions++;
    }
    if (sessions) {
        uint32_t k = focus_key && std::find(keys.begin(), keys.end(), focus_key) != keys.end() ? focus_key : keys.front();
        if (g_edit_snap.wants(k))
            snapshot_for_cancel(d, k);
        start_game_edit(d, c, k);
        g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
    }
    g_copy_result = sessions;
    g_copy_serial++;
}

// A widget's first resize: once its box has settled, learn its anchor and put the centre back in one step.
void learn_step(uintptr_t d, uintptr_t c)
{
    if (!g_learn.active())
        return;
    if (clk::now() > g_learn_until) {
        g_learn.stop();
        return;
    }
    uintptr_t at = entry_at(d, g_learn.key);
    Elem e;
    e.key = g_learn.key;
    dd::Anchor an;
    float b0w = g_learn.b0[2] - g_learn.b0[0], b0h = g_learn.b0[3] - g_learn.b0[1];
    if (!at || !read_elem(at, e))
        return;
    read_box(c, e);
    if (!e.has_box || !g_learn.feed(e.key, e.box, an))
        return;
    AnchorInfo info{an, b0w / g_learn_s0, b0h / g_learn_s0};
    g_anchor[e.key] = info;
    float dx = 0, dy = 0;
    dd::centre_comp(an, info.w0, info.h0, e.scale - g_learn_s0, dx, dy);
    float x = e.x + dx, y = e.y + dy;
    if (wr(at + kEX, x) && wr(at + kEY, y)) {
        apply_linked(d, e.key, dx, dy, 0, e.on);
        g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
    }
}

// Re-applies every non-editor controller listening to the data (the race HUD), so saved changes show at once.
void reapply_race(uintptr_t d)
{
    uintptr_t b = ptr(d + kListeners), e = ptr(d + kListenersEnd);
    if (!b || e <= b || (e - b) / kListener > 64)
        return;
    for (uintptr_t at = b; at < e; at += kListener) {
        uintptr_t c = ptr(at + 8);
        uint8_t mode = 1;
        if (c && rd(c + kCEditor, mode) && !mode)
            g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
    }
}

bool g_was_open = false;

// Off-screen guard: the game won't save a layout with an element off-screen, and addon elements don't always move
// 1:1 with the position we write. Once a touched widget has been left alone and its box has settled, a box past the
// frame edge is moved back inside.
struct Settle {
    float box[4] = {};
    int same = 0;
    int fixes = 0;
};
std::unordered_map<uint32_t, clk::time_point> g_last_act;
std::unordered_map<uint32_t, Settle> g_settle;

void keep_onscreen(uintptr_t d, uintptr_t c, const Elem &e)
{
    if (!g_our_edit || g_edit_snap.wants(e.key) || !e.has_box)
        return;
    auto la = g_last_act.find(e.key);
    if (la != g_last_act.end() && clk::now() - la->second < std::chrono::milliseconds(300))
        return;
    Settle &st = g_settle[e.key];
    if (std::memcmp(st.box, e.box, sizeof st.box) != 0) {
        std::memcpy(st.box, e.box, sizeof st.box);
        st.same = 0;
        return;
    }
    float sx = 0, sy = 0;
    if (++st.same < 3 || st.fixes >= 6 || !dd::onscreen_shift(e.box, sx, sy))
        return;
    uintptr_t at = entry_at(d, e.key);
    float x = e.x + sx, y = e.y + sy;
    if (!at || !wr(at + kEX, x) || !wr(at + kEY, y))
        return;
    apply_linked(d, e.key, sx, sy, 0, e.on);
    g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
    st.fixes++;
    st.same = 0;
    swofty::log("%s widget %u was off-screen: moved back by %.2f, %.2f", kTag, e.key, sx, sy);
}

void frame(double, void *)
{
    bool open = hs::editor_open();
    uintptr_t d = g_data.load();
    if (open != g_was_open) {
        g_was_open = open;
        g_our_edit = false;
        g_edit_pending = false;
        g_edit_key = 0;
        g_edit_snap.clear();
        g_learn.stop();
        g_settle.clear();
        g_last_act.clear();
        if (!open && d)
            reapply_race(d);
        {
            std::lock_guard<std::mutex> lk(g_act_mu);
            g_actions.clear();
        }
        std::lock_guard<std::mutex> lk(g_mu);
        g_snapshot.clear();
        g_snap_editor = false;
    }
    if (!open || !d)
        return;
    uintptr_t c = editor_ctrl(d);
    if (!c)
        return;
    std::vector<uint32_t> keys = layout_keys(d, c);
    build_index(d, c);
#ifdef DD_TEST_BUILD
    static uintptr_t dumped = 0;
    if (dumped != c) {
        dumped = c;
        std::vector<uintptr_t> ls = all_layouts(d);
        int32_t cur = -1;
        rd(c + kCLayout, cur);
        for (size_t i = 0; i < ls.size(); i++) {
            std::vector<uint32_t> lk = layout_all_keys(ls[i]);
            int pf = dd::layout_prefix(lk);
            size_t mapped = 0;
            for (uint32_t k : lk)
                mapped += entry_at(d, k) != 0;
            swofty::log("%s layout %zu%s: %s, %zu key(s), %zu in the map", kTag, i, int32_t(i) == cur ? " (current)" : "",
                        pf >= 0 ? dd::kSessions[pf] : "unknown", lk.size(), mapped);
        }
    }
#endif

    std::vector<Action> acts;
    {
        std::lock_guard<std::mutex> lk(g_act_mu);
        acts.swap(g_actions);
    }
    for (const Action &a : acts) {
        if (a.kind == Action::copy_all) {
            copy_to_all(d, c, keys, a.key);
            continue;
        }
        if (a.kind == Action::cancel) {
            g_learn.stop();
            if (!g_edit_snap.items.empty())
                restore_cancel(d, c);
            continue;
        }
        apply_action(d, c, keys, a);
        g_last_act[a.key] = clk::now();
    }
    uint8_t ed = 0;
    if (g_our_edit && rd(c + kCEditing, ed) && !ed) { // the player confirmed or cancelled in the game
        g_our_edit = false;
        g_edit_pending = false;
        g_edit_key = 0;
        g_edit_snap.clear();
        g_learn.stop();
        g_settle.clear();
    }
    learn_step(d, c);

    std::vector<Elem> snap;
    for (uint32_t k : keys) {
        uintptr_t at = entry_at(d, k);
        Elem e;
        if (!at || !read_elem(at, e))
            continue;
        read_box(c, e);
        keep_onscreen(d, c, e);
        snap.push_back(e);
    }
    std::lock_guard<std::mutex> lk(g_mu);
    g_snapshot = std::move(snap);
    g_snap_editor = true;
}

// ---- paint: input and drawing ------------------------------------------------------------------------------------

struct DragState {
    uint32_t key = 0;
    float mx = 0, my = 0;  // mouse at the press, framebuffer pixels
    float ex = 0, ey = 0;  // the widget at the press, HUD units
    float box[4] = {};     // its box at the press
    bool has_box = false;
};
DragState g_drag;
bool g_focus = false;
bool g_aside = false;   // after Esc with no edit open: the game's popup has the mouse until the next click or Esc
bool g_holdoff = false; // after a drag: no hover focus until the mouse moves
float g_hx = 0, g_hy = 0;
clk::time_point g_move_t, g_wheel_t;
float g_lmx = -1, g_lmy = -1;
uint32_t g_wheel_key = 0;
dd::Undo g_undo;
dd::Picker g_picker;

osd::Widget as_widget(const Elem &e)
{
    osd::Widget w;
    w.key = e.key;
    w.x = e.x;
    w.y = e.y;
    w.opacity = e.opacity;
    w.scale = e.scale;
    w.on = e.on;
    w.has_box = e.has_box;
    std::copy(e.box, e.box + 4, w.box);
    return w;
}

void draw_cursor(SwoftyPaint *p, float x, float y, float u)
{
    const float shape[] = {0, 0, 0, 17, 4.5f, 13, 7.5f, 19.5f, 10.5f, 18.2f, 7.6f, 11.8f, 13, 11.8f};
    float pts[14];
    for (int i = 0; i < 7; i++) {
        pts[2 * i] = x + shape[2 * i] * u * 1.3f;
        pts[2 * i + 1] = y + shape[2 * i + 1] * u * 1.3f;
    }
    ov::polygon_concave(p, pts, 7, kCursorFill);
    ov::polyline(p, pts, 7, 1.5f * u, kCursorEdge, true);
}

// The hovered widget: a bold outline with corner brackets, like the addon's icon.
void draw_hot(SwoftyPaint *p, const dd::Rect &r, float u)
{
    float t = 3 * u, l = std::min({18 * u, r.w / 3, r.h / 3}), o = 4 * u;
    ov::rect_outline(p, r.x, r.y, r.w, r.h, t, kHot);
    float x0 = r.x - o, y0 = r.y - o, x1 = r.x + r.w + o, y1 = r.y + r.h + o;
    ov::line(p, x0, y0, x0 + l, y0, t, kHot);
    ov::line(p, x0, y0, x0, y0 + l, t, kHot);
    ov::line(p, x1, y0, x1 - l, y0, t, kHot);
    ov::line(p, x1, y0, x1, y0 + l, t, kHot);
    ov::line(p, x0, y1, x0 + l, y1, t, kHot);
    ov::line(p, x0, y1, x0, y1 - l, t, kHot);
    ov::line(p, x1, y1, x1 - l, y1, t, kHot);
    ov::line(p, x1, y1, x1, y1 - l, t, kHot);
}

void dashed_rect(SwoftyPaint *p, const dd::Rect &r, float u)
{
    float dash = 6 * u, gap = 4 * u, t = 1.5f * u;
    auto seg = [&](float x0, float y0, float x1, float y1) {
        float len = std::hypot(x1 - x0, y1 - y0);
        if (len <= 0)
            return;
        float ux = (x1 - x0) / len, uy = (y1 - y0) / len;
        for (float s = 0; s < len; s += dash + gap) {
            float e = std::min(s + dash, len);
            ov::line(p, x0 + ux * s, y0 + uy * s, x0 + ux * e, y0 + uy * e, t, kHidden);
        }
    };
    seg(r.x, r.y, r.x + r.w, r.y);
    seg(r.x + r.w, r.y, r.x + r.w, r.y + r.h);
    seg(r.x + r.w, r.y + r.h, r.x, r.y + r.h);
    seg(r.x, r.y + r.h, r.x, r.y);
}

float dist_to(const dd::Rect &r, float x, float y)
{
    float dx = std::max({r.x - x, 0.0f, x - (r.x + r.w)}), dy = std::max({r.y - y, 0.0f, y - (r.y + r.h)});
    return std::hypot(dx, dy);
}

void drop_focus()
{
    if (g_focus) {
        ov::focus(false);
        g_focus = false;
    }
}

void paint(SwoftyPaint *p, void *)
{
    std::vector<Elem> snap;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_snap_editor)
            snap = g_snapshot;
    }
    if (snap.empty()) {
        drop_focus();
        g_drag = {};
        g_aside = false;
        g_undo.clear();
        return;
    }
    float fb_w = 0, fb_h = 0;
    ov::size(p, &fb_w, &fb_h);
    if (fb_w <= 0 || fb_h <= 0 || !ov::v3())
        return;
    dd::Frame fr{fb_w, fb_h};
    float u = fb_h / 1080.0f;
    ov::Input in = ov::input(p);
    auto now = clk::now();
    bool pending = g_edit_pending.load();

    // Esc: with our edit open it is the game's Cancel, and we put back what the mouse changed. With no edit open it
    // opens the game's leave prompt, which gets the mouse until the next click or Esc.
    if (in.key_pressed(kVkEsc) && !g_drag.key && !g_focus) {
        if (pending) {
            queue({Action::cancel});
            g_undo.clear();
        } else {
            g_aside = !g_aside;
        }
    } else if (g_aside && in.clicked(ov::mouse::left)) {
        g_aside = false;
        drop_focus();
        return;
    }
    if (g_aside) {
        drop_focus();
        draw_cursor(p, in.x, in.y, u);
        return;
    }

    // The layout or filter changed mid-drag (F9/F2): drop the drag.
    if (g_drag.key && std::none_of(snap.begin(), snap.end(), [](const Elem &e) { return e.key == g_drag.key; }))
        g_drag = {};

    std::vector<osd::Widget> ws;
    ws.reserve(snap.size());
    for (const Elem &e : snap)
        ws.push_back(as_widget(e));
    bool click = in.clicked(ov::mouse::left) && !g_drag.key;
    uint32_t hover = g_drag.key ? g_drag.key : g_picker.pick(ws, in.x, in.y, fr, click);

    if (std::fabs(in.x - g_lmx) > 1 || std::fabs(in.y - g_lmy) > 1) {
        g_move_t = now;
        g_lmx = in.x;
        g_lmy = in.y;
    }
    if (g_holdoff && (std::fabs(in.x - g_hx) > 8 || std::fabs(in.y - g_hy) > 8))
        g_holdoff = false;
    auto ms = [&](clk::time_point t) {
        return int(std::min<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - t).count(), 100000));
    };

    // Wheel: resize the widget under the cursor. Notches close together are one undo step.
    if (hover && in.wheel != 0 && !g_drag.key) {
        if (hover != g_wheel_key || ms(g_wheel_t) > kWheelBurstMs)
            for (const osd::Widget &w : ws)
                if (w.key == hover)
                    g_undo.push(w);
        g_wheel_key = hover;
        g_wheel_t = now;
        Action a{Action::scale, hover};
        a.dscale = kWheelStep * float(in.wheel);
        queue(a);
    }

    bool want = dd::want_focus(hover != 0, g_drag.key != 0, pending, g_holdoff, ms(g_move_t), ms(g_wheel_t));
    if (want != g_focus) {
        ov::Result r = ov::focus(want);
        g_focus = want && r == ov::Result::ok;
    }

    // Left press: start a drag. Right press: hide or show. Ctrl+Z: undo.
    if (click && hover) {
        for (const osd::Widget &w : ws)
            if (w.key == hover) {
                g_drag = {hover, in.x, in.y, w.x, w.y, {w.box[0], w.box[1], w.box[2], w.box[3]}, w.has_box};
                g_undo.push(w);
                swofty::log("%s drag start %u at %.2f, %.2f (box %.2f %.2f %.2f %.2f)", kTag, hover, w.x, w.y,
                            w.box[0], w.box[1], w.box[2], w.box[3]);
            }
    }
    if (in.clicked(ov::mouse::right) && hover && !g_drag.key && g_focus) {
        for (const osd::Widget &w : ws)
            if (w.key == hover) {
                g_undo.push(w);
                swofty::log("%s %s %u", kTag, w.on ? "hide" : "show", hover);
            }
        queue({Action::toggle, hover});
    }
    if (in.key_pressed(kVkC) && in.key_down(VK_CONTROL) && !g_drag.key) {
        queue({Action::copy_all, hover});
        g_undo.clear(); // Esc is the way back from a copy
    }
    if (in.key_pressed(kVkZ) && in.key_down(VK_CONTROL) && !g_drag.key) {
        std::vector<uint32_t> keys;
        for (const osd::Widget &w : ws)
            keys.push_back(w.key);
        osd::Widget w;
        if (g_undo.pop(keys, w)) {
            Action a{Action::restore, w.key, w.x, w.y};
            a.s = w.scale;
            a.on = w.on;
            queue(a);
            swofty::log("%s undo %u", kTag, w.key);
        }
    }

    // Dragging: the press box plus the mouse delta, snapped (unless Shift or the setting says no), kept on screen.
    bool snapped_x = false, snapped_y = false;
    float guide_x = 0, guide_y = 0;
    if (g_drag.key) {
        float dx = 0, dy = 0;
        dd::px_to_units(in.x - g_drag.mx, in.y - g_drag.my, fr, dx, dy);
        if (g_drag.has_box && ::snap.get() && !in.key_down(VK_SHIFT)) {
            dd::Snap s;
            dx = s.snap_x(g_drag.box[0], g_drag.box[2], dx, snapped_x, guide_x);
            dy = s.snap_y(g_drag.box[1], g_drag.box[3], dy, snapped_y, guide_y);
        }
        osd::Widget w;
        w.key = g_drag.key;
        w.x = g_drag.ex + dx;
        w.y = g_drag.ey + dy;
        w.has_box = g_drag.has_box;
        for (int i = 0; i < 4; i++)
            w.box[i] = g_drag.box[i] + (i % 2 ? dy : dx);
        dd::clamp_inside(w);
        queue({Action::move, w.key, w.x, w.y});
        if (!in.held(ov::mouse::left)) {
            swofty::log("%s drag end %u at %.2f, %.2f", kTag, w.key, w.x, w.y);
            g_drag = {};
            g_holdoff = true;
            g_hx = in.x;
            g_hy = in.y;
        }
    }

    // Drawing.
    for (const osd::Widget &w : ws) {
        if (!w.has_box)
            continue;
        dd::Rect r = dd::to_px(w.box, fr);
        if (w.key == hover)
            draw_hot(p, r, u);
        else if (!w.on)
            dashed_rect(p, r, u);
        else if (dist_to(r, in.x, in.y) < kNearPx * u)
            ov::rect_outline(p, r.x, r.y, r.w, r.h, 1 * u, kNear);
    }
    if (snapped_x) {
        float gx = (guide_x + dd::kHalfW) * fb_w / dd::kUnitsW;
        ov::line(p, gx, 0, gx, fb_h, 1 * u, kGuide);
    }
    if (snapped_y) {
        float gy = (dd::kHalfH - guide_y) * fb_h / dd::kUnitsH;
        ov::line(p, 0, gy, fb_w, gy, 1 * u, kGuide);
    }
    // Banner after a copy: what happened and how to keep it.
    static int seen = 0;
    static clk::time_point banner_until;
    static int banner_n = 0;
    if (int sn = g_copy_serial.load(); sn != seen) {
        seen = sn;
        banner_n = g_copy_result.load();
        banner_until = now + std::chrono::milliseconds(4000);
    }
    if (now < banner_until) {
        char msg[128];
        if (banner_n > 0)
            std::snprintf(msg, sizeof msg, "Layout copied to %d other session%s. Enter keeps it, Esc undoes it.", banner_n,
                          banner_n == 1 ? "" : "s");
        else
            std::snprintf(msg, sizeof msg, "%s", banner_n < 0 ? "Confirm or cancel the current edit first."
                                                              : "Nothing to copy: no other session layouts found.");
        float fs = 26 * u, tw = 0, th = 0, by = 90 * u;
        ov::measure(p, fs, msg, &tw, &th);
        if (tw <= 0)
            tw = float(std::strlen(msg)) * fs * 0.5f;
        float bx = (fb_w - tw) / 2 - 24 * u;
        ov::rect(p, bx, by, tw + 48 * u, fs + 28 * u, 0x14161fe8u);
        ov::rect(p, bx, by, 6 * u, fs + 28 * u, kHot);
        ov::text(p, bx + 24 * u, by + 14 * u, fs, 0xffffffffu, msg);
    }
#ifdef DD_TEST_BUILD
    ov::text(p, 24 * u, 24 * u, 18 * u, 0xffffffc0u, "Drag & Drop HUD hp4 (test build)");
#endif
    if (!g_focus && in.x > 0 && in.y > 0) // the core draws its own cursor while we hold focus
        draw_cursor(p, in.x, in.y, u);
}

// ---- init ---------------------------------------------------------------------------------------------------

bool init_plugin()
{
    if (!swofty::api || !swofty::api->resolve)
        return true;
    uintptr_t apply = swofty::api->resolve("Game_HudCustomisation_ApplyData");
    uintptr_t raise = swofty::api->resolve("Vm_Raise_NodeEvent_WithArgPairs");
    if (!apply || !raise) {
        swofty::log("%s this Swofty Launcher is too old (needs 1.10.93 or newer): Drag & Drop HUD stays off", kTag);
        return true;
    }
    g_apply = reinterpret_cast<ApplyFn>(apply);
    g_raise = reinterpret_cast<RaiseFn>(raise);
    swofty::detail::append(swofty::detail::mixins,
                           new swofty::detail::node{{"Game_HudCustomisation_ApplyData", SWOFTY_MIXIN_WRAP, 0,
                                                     reinterpret_cast<void *>(&hook_apply),
                                                     reinterpret_cast<void **>(&g_orig_apply)},
                                                    nullptr});
    return true;
}

} // namespace

SWOFTY_ON_LOAD
{
    if (!g_apply)
        return;
    bool tick = swofty::events::on_frame(frame) == swofty::events::Result::ok;
    bool drawn = ov::on_paint(paint) == ov::Result::ok;
    swofty::log("%s loaded (%s%s)", kTag, tick ? "flow tick ok" : "NO flow tick", drawn ? ", overlay ok" : ", NO overlay");
}

SWOFTY_ADDON(init_plugin)
