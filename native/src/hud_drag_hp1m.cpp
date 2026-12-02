// HUD Drag probe build hp1m: hp1l plus resizing right after a drag. The wheel only reaches us while we hold focus,
// and during an open edit we used to drop focus after a drag (so Enter/Esc reach the game). Now, with an edit open,
// focus is held over a widget while the mouse moves or the wheel turns, and given back once the mouse rests.
// hp1l: hp1k with the resize centring worked out instead of chased. The first wheel notch on a
// widget learns which corner/edge the game scales it around (once its box has settled); after that every notch moves
// the widget in the same write as the scale, so the centre stays put with no wobble. Nothing runs after Esc or a drag.
// hp1k: hp1j plus (1) grabbing a second widget while an edit is open moves the game's
// selection to it and Esc puts back every widget touched, (2) the wheel resizes from the widget's centre and works
// during an open edit.
// hp1j: hp1i with the element list read where the game keeps it (the data vfunc[1] getter is
// `lea rax,[rcx+0x2b8]`, so the records are data+0x2c0..+0x2c8), Esc handled before the edit-finished check, and no
// hover focus while an edit is open. Earlier: hp1i: hp1h plus (1) the game's selection set from its own element list (0xf0-byte records,
// key first; found by checking the data object's pointer fields, logged) and (2) our own Cancel: Esc during our edit
// restores the widget and its linked keys from a snapshot taken when the edit started.
// Earlier: hp1h: a mouse edit goes through the game's own edit flow. On the first change of a drag it
// does what a d-pad nudge does: sets +0x9b, selects the widget (+0x8c), raises started_editing_element (0x55fb17a8)
// through Vm_Raise_NodeEvent_WithArgPairs, so Confirm/Cancel, changes_made and the save prompt follow. After a drag
// it drops focus until the mouse moves, so Enter/Esc reach the game. When the editor closes it re-applies the race
// HUD controllers. Earlier: hp1g: hp1f with the link map at the right place (data+0x6f8 entries, +0x700 control bytes,
// read from Hud_Visit_MapEntryWithLinkedKeys on steam-26566308) and without the +0x99 write (the UI keeps its own
// changes_made, so a raw write does nothing). Earlier: hp1f, mouse changes go where the game's d-pad edits go.
//  - A widget is stored under several keys (the data's link map at +0x6f0: key -> child keys, e.g. the dial's
//    other variants). The game moves all of them; hp1f applies the same change to every linked key.
//  - After a mouse change it sets controller +0x99, the "changes pending" flag the game sets on Confirm (bound
//    to the screen as property 0x8a4f7574 with a plain getter/setter), so Back shows the save warning.
//  - While the game's own element edit is in progress (+0x9b = 1) mouse edits are refused.
#include <swofty/events.hpp>
#include <swofty/hud_slot.hpp>
#include <swofty/mem.hpp>
#include <swofty/mixin.hpp>
#include <swofty/overlay.hpp>

#include "drag_logic.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

namespace ov = swofty::overlay;
namespace hs = swofty::hud_slot;

constexpr const char *kTag = "[hud-drag] hp1m";

// The HUD customisation data (the object hud_customisation.xml loads into).
constexpr uintptr_t kCtrlData = 0x68;                      // controller -> data
constexpr uintptr_t kMapEntries = 0x658, kMapInfo = 0x660; // data+0x640 map: 0x24-byte entries, one info byte each
constexpr uintptr_t kEntry = 0x24;
constexpr uintptr_t kEX = 0x8, kEY = 0xc, kEOn = 0x10, kEOpacity = 0x14, kEScale = 0x18;
constexpr uintptr_t kListeners = 0x6c8, kListenersEnd = 0x6d0, kListener = 0x10;
constexpr uintptr_t kLayouts = 0x2e0, kLayoutsEnd = 0x2e8;
// The controller (ApplyData's self).
constexpr uintptr_t kCEditor = 0x8a, kCFilter = 0x90, kCLayout = 0x94;
constexpr uintptr_t kCBoxes = 0x130, kCBoxesInfo = 0x138;
// A layout and its filters.
constexpr uintptr_t kLCount = 0x10, kLKeys = 0x18, kLFilters = 0x28, kLFiltersEnd = 0x30, kFilter = 0x28;
constexpr uintptr_t kFKeys = 0x10, kFKeysEnd = 0x18;
// A selection box record.
constexpr uintptr_t kBMin = 0x10, kBMax = 0x20, kBValid = 0x34;
constexpr size_t kMaxCount = 4096;
constexpr float kUnitsW = 19.2f, kUnitsH = 10.8f; // the HUD frame in HUD units, origin at the centre, y up

constexpr uint32_t kVkEsc = 0x1B;
constexpr uint32_t kChangedEvent = 0x55fb17a8;
constexpr uintptr_t kCEditing = 0x9b, kCSelection = 0x8c;
constexpr uintptr_t kLinkEntries = 0x6f8, kLinkInfo = 0x700, kLinkEntry = 0x28; // data+0x6e0 link map (mul +0x6f0)
constexpr uint32_t kVkH = 'H', kVkI = 'I', kVkJ = 'J', kVkK = 'K', kVkL = 'L', kVkO = 'O', kVkU = 'U';
constexpr float kStep = 0.25f;       // HUD units per press (1/76 of the frame width)
constexpr float kScaleStep = 0.1f;
constexpr float kWheelStep = 0.05f; // scale per wheel notch

template <class T> bool rd(uintptr_t a, T &out)
{
    if (!a || !swofty::mem::readable(a, sizeof(T)))
        return false;
    std::memcpy(&out, reinterpret_cast<const void *>(a), sizeof(T));
    return true;
}

template <class T> bool wr(uintptr_t a, const T &v)
{
    if (!a || !swofty::mem::readable(a, sizeof(T)))
        return false;
    std::memcpy(reinterpret_cast<void *>(a), &v, sizeof(T));
    return true;
}

uintptr_t ptr(uintptr_t a)
{
    uintptr_t v = 0;
    return rd(a, v) ? v : 0;
}

uint32_t djb2(const std::string &s)
{
    uint32_t h = 5381;
    for (unsigned char c : s)
        h = h * 33 + c;
    return h;
}

struct Elem {
    uint32_t key = 0;
    float x = 0, y = 0, opacity = 1, scale = 1;
    bool on = true;
    bool has_box = false;
    float box[4] = {}; // min x, min y, max x, max y in HUD units
};

using ApplyFn = void (*)(void *self, uint32_t flags);
ApplyFn g_orig_apply = nullptr; // set by the mixin chain
ApplyFn g_apply = nullptr;      // the binding's own address, for calling it ourselves
using RaiseFn = void (*)(void *el, uint32_t *event_id, void *k1, void *v1, void *k2, void *v2);
RaiseFn g_raise = nullptr;      // Vm_Raise_NodeEvent_WithArgPairs
bool g_our_edit = false; // flow thread: the current game edit was started by us
std::atomic<bool> g_edit_pending{false}; // mirror of g_our_edit for the paint thread

std::atomic<uintptr_t> g_data{0};
std::atomic<int> g_apply_calls{0};

// Flow thread -> paint: the current layout's widgets.
std::mutex g_mu;
std::vector<Elem> g_snapshot;
bool g_snap_editor = false;

// Paint -> flow thread: one queued key action.
struct Action {
    uint32_t key = 0; // 0: the dial
    float dx = 0, dy = 0, dscale = 0;
    bool toggle = false;
    bool absolute = false; // a mouse drag: put the widget at (ax, ay)
    bool cancel = false;   // Esc during our edit: restore the snapshot
    float ax = 0, ay = 0;
};
std::mutex g_act_mu;
std::vector<Action> g_actions;
std::atomic<uint32_t> g_hover{0};

// ---- the binding --------------------------------------------------------------------------------------------

void hook_apply(void *self, uint32_t flags)
{
    uintptr_t s = reinterpret_cast<uintptr_t>(self);
    uintptr_t d = ptr(s + kCtrlData);
    uint8_t editor = 0;
    rd(s + kCEditor, editor);
    int n = ++g_apply_calls;
    if (d && g_data.exchange(d) != d)
        swofty::log("%s ApplyData: controller %p, data %p (editor=%u, flags=%d) - data captured", kTag, self,
                    reinterpret_cast<void *>(d), unsigned(editor), int(flags));
    else if (n <= 40)
        swofty::log("%s ApplyData call %d: controller %p (editor=%u, flags=%d)", kTag, n, self, unsigned(editor),
                    int(flags));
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
std::vector<uint32_t> layout_keys(uintptr_t d, uintptr_t c, int32_t &layout, int32_t &filter)
{
    std::vector<uint32_t> out;
    layout = -1;
    filter = -1;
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

uintptr_t entry_at(uintptr_t d, uint32_t key)
{
    uintptr_t entries = ptr(d + kMapEntries), info = ptr(d + kMapInfo);
    if (!entries || info <= entries || (info - entries) % kEntry)
        return 0;
    size_t n = (info - entries) / kEntry;
    if (n > (1u << 16))
        return 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t used = 0;
        uint32_t k = 0;
        uintptr_t at = entries + i * kEntry;
        if (rd(info + i, used) && used && rd(at, k) && k == key)
            return at;
    }
    return 0;
}

bool read_elem(uintptr_t at, Elem &e)
{
    uint8_t on = 1;
    if (!rd(at, e.key) || !rd(at + kEX, e.x) || !rd(at + kEY, e.y) || !rd(at + kEOn, on) ||
        !rd(at + kEOpacity, e.opacity) || !rd(at + kEScale, e.scale))
        return false;
    e.on = on != 0;
    return true;
}

void read_box(uintptr_t c, Elem &e)
{
    uintptr_t entries = ptr(c + kCBoxes), info = ptr(c + kCBoxesInfo);
    if (!entries || info <= entries || (info - entries) % 8 || (info - entries) / 8 > (1u << 16))
        return;
    size_t n = (info - entries) / 8;
    for (size_t i = 0; i < n; i++) {
        uint8_t used = 0;
        if (!rd(info + i, used) || !used)
            continue;
        uintptr_t rec = ptr(entries + i * 8);
        uint32_t k = 0;
        if (!rec || !rd(rec, k) || k != e.key)
            continue;
        uint8_t valid = 0;
        float mn[2] = {}, mx[2] = {};
        if (rd(rec + kBValid, valid) && valid && rd(rec + kBMin, mn) && rd(rec + kBMax, mx) && mx[0] > mn[0] &&
            mx[1] > mn[1]) {
            e.has_box = true;
            e.box[0] = mn[0];
            e.box[1] = mn[1];
            e.box[2] = mx[0];
            e.box[3] = mx[1];
        }
        return;
    }
}

uint32_t dial_key(const std::vector<uint32_t> &keys)
{
    for (const char *l : {"race", "qualifying", "practice", "time_trial", "elimination"}) {
        uint32_t k = djb2(std::string(l) + "dial_f1");
        for (uint32_t v : keys)
            if (v == k)
                return k;
    }
    return 0;
}

// ---- flow thread: snapshot, change log, key actions ------------------------------------------------------------

bool g_was_open = false;
int32_t g_last_layout = -2, g_last_filter = -2;
std::unordered_map<uint32_t, Elem> g_prev;

void log_elem(const char *what, const Elem &e)
{
    swofty::log("%s %s key=%u x=%.3f y=%.3f scale=%.3f opacity=%.3f on=%d box=%s[%.2f %.2f %.2f %.2f]", kTag, what,
                e.key, e.x, e.y, e.scale, e.opacity, int(e.on), e.has_box ? "" : "none", e.box[0], e.box[1], e.box[2],
                e.box[3]);
}

// The child keys the game links to `key` (data+0x6f0 map, 0x28-byte entries: key, vector of u32 at +0x10..+0x18).
std::vector<uint32_t> linked_keys(uintptr_t d, uint32_t key)
{
    std::vector<uint32_t> out;
    uintptr_t entries = ptr(d + kLinkEntries), info = ptr(d + kLinkInfo);
    if (!entries || info <= entries || (info - entries) % kLinkEntry || (info - entries) / kLinkEntry > (1u << 16))
        return out;
    size_t n = (info - entries) / kLinkEntry;
    for (size_t i = 0; i < n; i++) {
        uint8_t used = 0;
        uint32_t k = 0;
        uintptr_t at = entries + i * kLinkEntry;
        if (!rd(info + i, used) || !used || !rd(at, k) || k != key)
            continue;
        uintptr_t vb = ptr(at + 0x10), ve = ptr(at + 0x18);
        if (!vb || ve < vb || (ve - vb) % 4 || (ve - vb) / 4 > 64)
            return out;
        for (uintptr_t v = vb; v < ve; v += 4) {
            uint32_t id = 0;
            if (rd(v, id))
                out.push_back(id);
        }
        return out;
    }
    return out;
}

// The game's element list (ApplyData walks it: data vfunc +0x8 -> obj, elements obj+0x8..+0x10, 0xf0 each, key at +0).
// We may not call the virtual, so we look for the object among the data's pointer fields: the one whose list
// records start with keys of the current layout. Found once per editor visit and logged.
uintptr_t g_elem_obj = 0;
bool g_elem_searched = false;

uintptr_t find_element_list(uintptr_t d, const std::vector<uint32_t> &keys)
{
    uintptr_t o = d + 0x2b8; // the getter's result: an object embedded in the data
    uintptr_t b = ptr(o + 8), e = ptr(o + 0x10);
    if (!b || e <= b || (e - b) % 0xf0 || (e - b) / 0xf0 > 400) {
        swofty::log("%s element list at data+0x2b8 not readable - selection left alone", kTag);
        return 0;
    }
    size_t n = (e - b) / 0xf0, hits = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t k = 0;
        if (rd(b + i * 0xf0, k))
            for (uint32_t lk : keys)
                if (lk == k) {
                    hits++;
                    break;
                }
    }
    swofty::log("%s element list at data+0x2b8: %zu records, %zu of %zu layout keys found", kTag, n, hits, keys.size());
    return hits ? o : 0;
}

int32_t element_index(uint32_t key)
{
    if (!g_elem_obj)
        return -1;
    uintptr_t b = ptr(g_elem_obj + 8), e = ptr(g_elem_obj + 0x10);
    if (!b || e <= b || (e - b) % 0xf0)
        return -1;
    for (size_t i = 0; i < (e - b) / 0xf0; i++) {
        uint32_t k = 0;
        if (rd(b + i * 0xf0, k) && k == key)
            return int32_t(i);
    }
    return -1;
}

struct Snap1 {
    uint32_t key;
    float x, y, scale;
    uint8_t on;
};
dd::CancelSet g_edit_snap; // values before our edit: every widget touched since it started, plus linked keys
uint32_t g_edit_key = 0;  // the widget the game's selection points at during our edit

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
    swofty::log("%s Esc: our edit cancelled, %zu entr(ies) restored", kTag, g_edit_snap.items.size());
    g_edit_snap.clear();
}

// What the game does on the first nudge of an edit: +0x9b = 1, then raise started_editing_element on the controller.
// Also points the game's selection (+0x8c, an index into the current layout's key list) at our widget so Confirm
// and Cancel act on it.
void start_game_edit(uintptr_t c, const std::vector<uint32_t> &keys, uint32_t key)
{
    uint8_t editing = 0;
    if (!g_raise || !rd(c + kCEditing, editing))
        return;
    (void)keys;
    if (editing) {
        // Our edit is already open: a different widget just moves the game's selection (the green box) to it.
        // Confirm then keeps everything (we write the map directly), Esc puts back every widget touched.
        if (g_our_edit && key != g_edit_key) {
            int32_t idx = element_index(key), was = -1;
            rd(c + kCSelection, was);
            if (idx >= 0)
                wr(c + kCSelection, idx);
            swofty::log("%s selection switched to key=%u during our edit (%d -> %d)", kTag, key, int(was), int(idx));
            g_edit_key = key;
        }
        return;
    }
    int32_t idx = element_index(key);
    int32_t sel_before = -1;
    rd(c + kCSelection, sel_before);
    if (idx >= 0)
        wr(c + kCSelection, idx);
    uint8_t one = 1;
    wr(c + kCEditing, one);
    uint32_t ev = kChangedEvent;
    g_raise(reinterpret_cast<void *>(c), &ev, nullptr, nullptr, nullptr, nullptr);
    g_our_edit = true;
    g_edit_pending = true;
    g_edit_key = key;
    swofty::log("%s game edit started for key=%u (selection %d -> %d, started_editing_element raised)", kTag, key,
                int(sel_before), int(idx));
}

struct AnchorInfo {
    dd::Anchor a;
    float w0, h0; // box size at scale 1, HUD units
};
std::unordered_map<uint32_t, AnchorInfo> g_anchor; // flow thread: learned per widget for this session
dd::AnchorLearn g_learn;
float g_learn_s0 = 1;
std::chrono::steady_clock::time_point g_learn_until;

void stop_learning(const char *why)
{
    if (g_learn.active())
        swofty::log("%s resize: anchor learning for key=%u stopped (%s)", kTag, g_learn.key, why);
    g_learn.stop();
}

// Moves a linked key's entry by the same change the main key got (as the game's visitor does).
void apply_linked(uintptr_t d, uint32_t key, float dx, float dy, float dscale, bool on)
{
    for (uint32_t k : linked_keys(d, key)) {
        uintptr_t at = entry_at(d, k);
        Elem e;
        if (!at || !read_elem(at, e))
            continue;
        float x = e.x + dx, y = e.y + dy, sc = e.scale + dscale;
        if (sc < 0.5f)
            sc = 0.5f;
        if (sc > 2.0f)
            sc = 2.0f;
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
        if (warned++ < 5)
            swofty::log("%s mouse edit refused: the game's own element edit is in progress (confirm or cancel it)", kTag);
        return;
    }
    uint32_t key = a.key ? a.key : dial_key(keys);
    uintptr_t at = key ? entry_at(d, key) : 0;
    if (!g_our_edit)
        g_edit_snap.clear();
    if (at && g_edit_snap.wants(key))
        snapshot_for_cancel(d, key);
    Elem before;
    if (!at || !read_elem(at, before)) {
        swofty::log("%s key action: no widget (key=%u)", kTag, key);
        return;
    }
    read_box(c, before);
    Elem after = before;
    if (a.absolute) {
        after.x = a.ax;
        after.y = a.ay;
    }
    after.x += a.dx;
    after.y += a.dy;
    if (a.absolute && g_learn.active())
        stop_learning("drag");
    if (a.dscale != 0) {
        after.scale += a.dscale;
        if (after.scale < 0.5f)
            after.scale = 0.5f;
        if (after.scale > 2.0f)
            after.scale = 2.0f;
        auto it = g_anchor.find(key);
        if (it != g_anchor.end()) {
            float dx = 0, dy = 0;
            dd::centre_comp(it->second.a, it->second.w0, it->second.h0, after.scale - before.scale, dx, dy);
            after.x += dx;
            after.y += dy;
        } else if (before.has_box && before.scale > 0 && (!g_learn.active() || g_learn.key != key)) {
            g_learn.start(key, before.box);
            g_learn_s0 = before.scale;
            g_learn_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        }
    }
    if (a.toggle)
        after.on = !after.on;
    uint8_t on = after.on ? 1 : 0;
    if (!wr(at + kEX, after.x) || !wr(at + kEY, after.y) || !wr(at + kEScale, after.scale) || !wr(at + kEOn, on)) {
        swofty::log("%s key action: write failed (key=%u)", kTag, key);
        return;
    }
    apply_linked(d, key, after.x - before.x, after.y - before.y, after.scale - before.scale, after.on);
    start_game_edit(c, keys, key);
    if (!a.absolute)
        log_elem("BEFORE", before);
    g_apply(reinterpret_cast<void *>(c), 0xffffffffu);

    Elem now;
    if (read_elem(at, now)) {
        read_box(c, now);
        if (!a.absolute)
            log_elem("AFTER ApplyData", now);
    }
    g_prev[key] = now; // the change log below shouldn't report our own write again
}

// Logs every byte that changes in the editor controller's flag area and the data's tail, to find the flag the
// game sets when the layout has unsaved changes (the confirm prompt on leaving depends on it).
uint8_t g_ctrl_bytes[0x60], g_data_bytes[0x40];
bool g_have_bytes = false;
uintptr_t g_bytes_ctrl = 0;

void watch_flags(uintptr_t d, uintptr_t c)
{
    uint8_t cb[sizeof g_ctrl_bytes], db[sizeof g_data_bytes];
    if (!rd(c + 0x80, cb) || !rd(d + 0x680, db))
        return;
    if (g_have_bytes && g_bytes_ctrl == c) {
        for (size_t i = 0; i < sizeof cb; i++)
            if (cb[i] != g_ctrl_bytes[i])
                swofty::log("%s FLAG controller+0x%zx %u -> %u", kTag, 0x80 + i, unsigned(g_ctrl_bytes[i]), unsigned(cb[i]));
        for (size_t i = 0; i < sizeof db; i++)
            if (db[i] != g_data_bytes[i])
                swofty::log("%s FLAG data+0x%zx %u -> %u", kTag, 0x680 + i, unsigned(g_data_bytes[i]), unsigned(db[i]));
    } else {
        char hex[3 * sizeof cb + 1] = {};
        for (size_t i = 0; i < sizeof cb; i++)
            std::snprintf(hex + 3 * i, 4, "%02x ", cb[i]);
        swofty::log("%s controller bytes +0x80..+0xdf: %s", kTag, hex);
    }
    std::memcpy(g_ctrl_bytes, cb, sizeof cb);
    std::memcpy(g_data_bytes, db, sizeof db);
    g_have_bytes = true;
    g_bytes_ctrl = c;
}

// Reads the controller node's components (+0x30..+0x38) and each one's event entry list (component-0x18..-0x10,
// entry +0x28 = event id, entry +0x10..+0x18 = targets), the layout Vm_Raise_NodeEvent_WithArgPairs walks.
void scan_events(uintptr_t c)
{
    uintptr_t b = ptr(c + 0x30), e = ptr(c + 0x38);
    if (!b || e <= b || (e - b) / 8 > 64) {
        swofty::log("%s events: controller has no component list", kTag);
        return;
    }
    int found = 0;
    for (uintptr_t at = b; at < e; at += 8) {
        uintptr_t comp = ptr(at);
        if (!comp || comp < 0x18)
            continue;
        uintptr_t lb = ptr(comp - 0x18), le = ptr(comp - 0x10);
        if (!lb || le <= lb || (le - lb) % 8 || (le - lb) / 8 > 512)
            continue;
        size_t n = (le - lb) / 8;
        char ids[200] = {};
        size_t used = 0;
        for (size_t i = 0; i < n; i++) {
            uintptr_t en = ptr(lb + i * 8);
            uint32_t id = 0;
            if (!en || !rd(en + 0x28, id))
                continue;
            if (used < sizeof ids - 12)
                used += std::snprintf(ids + used, sizeof ids - used, "%08x ", id);
            if (id == kChangedEvent) {
                uintptr_t tb = ptr(en + 0x10), te = ptr(en + 0x18);
                size_t targets = (tb && te >= tb) ? (te - tb) / 8 : 0;
                swofty::log("%s events: FOUND 0x%08x in component %zu entry %zu, %zu target(s) - PR 2 will work", kTag,
                            kChangedEvent, size_t((at - b) / 8), i, targets);
                found++;
            }
        }
        swofty::log("%s events: component %zu has %zu entr(ies): %s", kTag, size_t((at - b) / 8), n, ids);
    }
    if (!found)
        swofty::log("%s events: 0x%08x NOT found on the controller - PR 2 alone would not raise it", kTag, kChangedEvent);
}

bool g_scanned = false;

// Re-applies every non-editor controller listening to the data (the race HUD), so saved moves show at once.
void reapply_race(uintptr_t d)
{
    uintptr_t b = ptr(d + 0x6c8), e = ptr(d + 0x6d0);
    if (!b || e <= b || (e - b) / 0x10 > 64)
        return;
    int n = 0;
    for (uintptr_t at = b; at < e; at += 0x10) {
        uintptr_t c = ptr(at + 8);
        uint8_t mode = 1;
        if (c && rd(c + 0x8a, mode) && !mode) {
            g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
            n++;
        }
    }
    swofty::log("%s race HUD re-applied (%d controller(s))", kTag, n);
}

void frame(double, void *)
{
    bool open = hs::editor_open();
    uintptr_t d = g_data.load();
    if (open != g_was_open) {
        swofty::log("%s editor %s (data %s)", kTag, open ? "opened" : "closed", d ? "captured" : "NOT captured yet");
        g_our_edit = false;
        g_edit_pending = false;
        if (!open && d)
            reapply_race(d);
        g_was_open = open;
        g_prev.clear();
        g_last_layout = g_last_filter = -2;
        g_have_bytes = false;
        g_scanned = false;
        g_elem_searched = false;
        g_elem_obj = 0;
        g_edit_snap.clear();
        g_edit_key = 0;
        g_learn.stop();
        if (!open) {
            std::lock_guard<std::mutex> lk(g_mu);
            g_snapshot.clear();
            g_snap_editor = false;
        }
    }
    if (!open || !d)
        return;
    uintptr_t c = editor_ctrl(d);
    if (!c)
        return;
    int32_t layout = -1, filter = -1;
    std::vector<uint32_t> keys = layout_keys(d, c, layout, filter);
    if (!g_scanned) {
        g_scanned = true;
        scan_events(c);
    }
    if (!g_elem_searched) {
        g_elem_searched = true;
        g_elem_obj = find_element_list(d, keys);
    }

    std::vector<Action> acts;
    {
        std::lock_guard<std::mutex> lk(g_act_mu);
        acts.swap(g_actions);
    }
    for (const Action &a : acts) {
        if (a.cancel) {
            stop_learning("Esc");
            if (!g_edit_snap.items.empty())
                restore_cancel(d, c);
            continue;
        }
        apply_action(d, c, keys, a);
    }
    {
        uint8_t ed = 0;
        if (g_our_edit && rd(c + kCEditing, ed) && !ed) {
            g_our_edit = false;
            g_edit_pending = false;
            g_edit_snap.clear();
            g_edit_key = 0;
            stop_learning("edit finished");
            swofty::log("%s game edit finished (confirmed or cancelled)", kTag);
        }
    }
    // First resize of a widget: once its box has settled, learn its anchor and put the centre back in one step.
    if (g_learn.active()) {
        if (std::chrono::steady_clock::now() > g_learn_until) {
            stop_learning("box never settled");
        } else if (uintptr_t at = entry_at(d, g_learn.key)) {
            Elem e;
            e.key = g_learn.key;
            dd::Anchor an;
            float b0w = g_learn.b0[2] - g_learn.b0[0], b0h = g_learn.b0[3] - g_learn.b0[1];
            if (read_elem(at, e) && (read_box(c, e), e.has_box) && g_learn.feed(e.key, e.box, an)) {
                AnchorInfo info{an, b0w / g_learn_s0, b0h / g_learn_s0};
                g_anchor[e.key] = info;
                float dx = 0, dy = 0;
                dd::centre_comp(an, info.w0, info.h0, e.scale - g_learn_s0, dx, dy);
                float x = e.x + dx, y = e.y + dy;
                if (wr(at + kEX, x) && wr(at + kEY, y)) {
                    apply_linked(d, e.key, dx, dy, 0, e.on);
                    g_apply(reinterpret_cast<void *>(c), 0xffffffffu);
                }
                swofty::log("%s resize: key=%u anchor fx=%.1f fy=%.1f size %.2fx%.2f, centre put back by %.3f,%.3f",
                            kTag, e.key, an.fx, an.fy, info.w0, info.h0, dx, dy);
            }
        }
    }
    watch_flags(d, c);

    std::vector<Elem> snap;
    for (uint32_t k : keys) {
        uintptr_t at = entry_at(d, k);
        Elem e;
        if (!at || !read_elem(at, e))
            continue;
        read_box(c, e);
        snap.push_back(e);
    }

    bool dump = layout != g_last_layout || filter != g_last_filter;
    if (dump) {
        swofty::log("%s editor controller %p, layout %d, filter %d: %zu widget key(s), %zu found in the map, dial key %u",
                    kTag, reinterpret_cast<void *>(c), int(layout), int(filter), keys.size(), snap.size(),
                    dial_key(keys));
        for (const Elem &e : snap) {
            log_elem("widget", e);
            std::vector<uint32_t> ln = linked_keys(d, e.key);
            if (!ln.empty()) {
                char buf[256] = {};
                size_t u = 0;
                for (uint32_t k : ln)
                    if (u < sizeof buf - 12)
                        u += std::snprintf(buf + u, sizeof buf - u, "%u ", k);
                swofty::log("%s   linked to key=%u: %s", kTag, e.key, buf);
            }
        }
        g_last_layout = layout;
        g_last_filter = filter;
        g_prev.clear();
        for (const Elem &e : snap)
            g_prev[e.key] = e;
    } else {
        for (const Elem &e : snap) {
            auto it = g_prev.find(e.key);
            if (it == g_prev.end())
                continue;
            const Elem &p = it->second;
            bool moved = p.x != e.x || p.y != e.y || p.scale != e.scale || p.on != e.on || p.opacity != e.opacity;
            bool boxed = p.has_box != e.has_box || std::memcmp(p.box, e.box, sizeof e.box) != 0;
            if (moved || boxed)
                log_elem(moved ? "CHANGED (map)" : "CHANGED (box only)", e);
            it->second = e;
        }
    }

    std::lock_guard<std::mutex> lk(g_mu);
    g_snapshot = std::move(snap);
    g_snap_editor = true;
}

// ---- paint: outlines, hover, keys ------------------------------------------------------------------------------

void to_px(const float b[4], float fb_w, float fb_h, float &x, float &y, float &w, float &h)
{
    float sx = fb_w / kUnitsW, sy = fb_h / kUnitsH;
    x = (b[0] + kUnitsW / 2) * sx;
    y = (kUnitsH / 2 - b[3]) * sy;
    w = (b[2] - b[0]) * sx;
    h = (b[3] - b[1]) * sy;
}

struct Drag {
    uint32_t key = 0;
    float mx = 0, my = 0; // mouse at the press, framebuffer pixels
    float ex = 0, ey = 0; // the widget at the press, HUD units
};
Drag g_drag;
bool g_focus = false;
bool g_aside = false;
bool g_holdoff = false; // after a drag: no focus until the mouse moves, so Enter/Esc reach the game
float g_hx = 0, g_hy = 0;
std::chrono::steady_clock::time_point g_move_t; // last time the mouse moved
float g_lmx = -1, g_lmy = -1;
std::chrono::steady_clock::time_point g_wheel_t; // last wheel notch on a widget: hold focus briefly after it // after Esc: let the game's popup have the mouse until the next click or Esc

void paint(SwoftyPaint *p, void *)
{
    std::vector<Elem> snap;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        snap = g_snapshot;
        if (!g_snap_editor) {
            snap.clear();
        }
    }
    if (snap.empty()) {
        if (g_focus) {
            ov::focus(false);
            g_focus = false;
            swofty::log("%s focus given back (editor closed)", kTag);
        }
        g_drag = {};
        g_aside = false;
        return;
    }
    float fb_w = 0, fb_h = 0;
    ov::size(p, &fb_w, &fb_h);
    if (fb_w <= 0 || fb_h <= 0)
        return;
    ov::Input in = ov::v3() ? ov::input(p) : ov::Input{};
    if (in.key_pressed(kVkEsc) && g_focus) {
        swofty::log("%s Esc while the mouse was on a widget: the game didn't get it (focus held)", kTag);
    } else if (in.key_pressed(kVkEsc) && !g_drag.key && g_edit_pending.load()) {
        Action x;
        x.cancel = true;
        std::lock_guard<std::mutex> lk(g_act_mu);
        g_actions.push_back(x);
        return;
    } else if (in.key_pressed(kVkEsc) && !g_drag.key) {
        g_aside = !g_aside;
        swofty::log("%s Esc: probe %s", kTag, g_aside ? "steps aside for the game's popup" : "back");
    } else if (g_aside && in.clicked(ov::mouse::left)) {
        swofty::log("%s click at %.0f,%.0f went to the game (popup); probe back", kTag, in.x, in.y);
        g_aside = false;
        if (g_focus) {
            ov::focus(false);
            g_focus = false;
        }
        return;
    }
    if (g_aside) {
        if (g_focus) {
            ov::focus(false);
            g_focus = false;
        }
        float u = fb_h / 1080.0f;
        const float shape[] = {0, 0, 0, 17, 4.5f, 13, 7.5f, 19.5f, 10.5f, 18.2f, 7.6f, 11.8f, 13, 11.8f};
        float pts[14];
        for (int i = 0; i < 7; i++) {
            pts[2 * i] = in.x + shape[2 * i] * u * 1.3f;
            pts[2 * i + 1] = in.y + shape[2 * i + 1] * u * 1.3f;
        }
        ov::polygon_concave(p, pts, 7, 0xffffffffu);
        ov::polyline(p, pts, 7, 1.5f * u, 0x14161fffu, true);
        return;
    }

    // Hover: the smallest box under the cursor, so a small widget on top of a big one is reachable.
    uint32_t hover = 0;
    float best = 0;
    for (const Elem &e : snap) {
        if (!e.has_box)
            continue;
        float x, y, w, h;
        to_px(e.box, fb_w, fb_h, x, y, w, h);
        if (in.x >= x && in.x <= x + w && in.y >= y && in.y <= y + h && (!hover || w * h < best)) {
            hover = e.key;
            best = w * h;
        }
    }
    if (hover != g_hover.exchange(hover) && hover)
        swofty::log("%s mouse over key=%u", kTag, hover);

    for (const Elem &e : snap) {
        if (!e.has_box)
            continue;
        float x, y, w, h;
        to_px(e.box, fb_w, fb_h, x, y, w, h);
        bool hot = e.key == hover;
        ov::rect_outline(p, x, y, w, h, hot ? 3.0f : 1.0f, hot ? 0xffd200ffu : (e.on ? 0x00e5ff90u : 0xff406090u));
    }
    char line[160];
    std::snprintf(line, sizeof line,
                  "HUD Drag probe hp1m: %zu widgets  |  drag to move, wheel to resize  |  J/L I/K move  U/O scale  H hide",
                  snap.size());
    ov::text(p, 24, 24, 20, 0xffffffffu, line);

    // Mouse. Focus is held only while the cursor is on a widget or dragging, so the click and the wheel don't also
    // reach the game, and Esc/Enter still work everywhere else.
    if (ov::v3()) {
        if (g_holdoff && (std::fabs(in.x - g_hx) > 8 || std::fabs(in.y - g_hy) > 8))
            g_holdoff = false;
        auto now = std::chrono::steady_clock::now();
        if (std::fabs(in.x - g_lmx) > 1 || std::fabs(in.y - g_lmy) > 1) {
            g_move_t = now;
            g_lmx = in.x;
            g_lmy = in.y;
        }
        if (hover && in.wheel != 0) {
            Action w;
            w.key = hover;
            w.dscale = kWheelStep * float(in.wheel);
            {
                std::lock_guard<std::mutex> lk(g_act_mu);
                g_actions.push_back(w);
            }
            static int logged = 0;
            if (logged++ < 200)
                swofty::log("%s wheel %d on key=%u (focus %s)", kTag, int(in.wheel), hover, g_focus ? "held" : "not held");
            g_wheel_t = now;
        }
        // During an open edit we only hold focus for a moment after the wheel, so Enter/Esc still reach the game.
        auto ms = [&](std::chrono::steady_clock::time_point t) {
            return int(std::min<long long>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - t).count(), 100000));
        };
        bool want = dd::want_focus(hover != 0, g_drag.key != 0, g_edit_pending.load(), g_holdoff, ms(g_move_t),
                                   ms(g_wheel_t));
        if (want != g_focus) {
            ov::Result fr = ov::focus(want);
            g_focus = want && fr == ov::Result::ok;
            swofty::log("%s focus %s (%d)", kTag, want ? "taken" : "given back", int(fr));
        }
        if (in.clicked(ov::mouse::left) && hover && !g_drag.key) {
            for (const Elem &e : snap)
                if (e.key == hover) {
                    g_drag = {hover, in.x, in.y, e.x, e.y};
                    swofty::log("%s drag start key=%u at x=%.3f y=%.3f", kTag, hover, e.x, e.y);
                }
        }
        if (g_drag.key) {
            Action d;
            d.key = g_drag.key;
            d.absolute = true;
            d.ax = g_drag.ex + (in.x - g_drag.mx) * kUnitsW / fb_w;
            d.ay = g_drag.ey - (in.y - g_drag.my) * kUnitsH / fb_h;
            {
                std::lock_guard<std::mutex> lk(g_act_mu);
                bool merged = false;
                for (Action &q : g_actions)
                    if (q.absolute && q.key == d.key) {
                        q = d;
                        merged = true;
                    }
                if (!merged)
                    g_actions.push_back(d);
            }
            if (!in.held(ov::mouse::left)) {
                swofty::log("%s drag end key=%u at x=%.3f y=%.3f (Enter confirms, Esc cancels)", kTag, g_drag.key, d.ax, d.ay);
                g_drag = {};
                g_holdoff = true;
                g_hx = in.x;
                g_hy = in.y;
            }
        }
    }

    // Our own cursor while we don't hold focus (the core draws its own while we do).
    if (!g_focus && in.x > 0 && in.y > 0) {
        float u = fb_h / 1080.0f, x = in.x, y = in.y;
        const float shape[] = {0, 0, 0, 17, 4.5f, 13, 7.5f, 19.5f, 10.5f, 18.2f, 7.6f, 11.8f, 13, 11.8f};
        float pts[14];
        for (int i = 0; i < 7; i++) {
            pts[2 * i] = x + shape[2 * i] * u * 1.3f;
            pts[2 * i + 1] = y + shape[2 * i + 1] * u * 1.3f;
        }
        ov::polygon_concave(p, pts, 7, 0xffffffffu);
        ov::polyline(p, pts, 7, 1.5f * u, 0x14161fffu, true);
    }

    Action a;
    a.key = hover;
    bool any = true;
    if (in.key_pressed(kVkJ))
        a.dx = -kStep;
    else if (in.key_pressed(kVkL))
        a.dx = kStep;
    else if (in.key_pressed(kVkI))
        a.dy = kStep;
    else if (in.key_pressed(kVkK))
        a.dy = -kStep;
    else if (in.key_pressed(kVkU))
        a.dscale = -kScaleStep;
    else if (in.key_pressed(kVkO))
        a.dscale = kScaleStep;
    else if (in.key_pressed(kVkH))
        a.toggle = true;
    else
        any = false;
    if (any) {
        std::lock_guard<std::mutex> lk(g_act_mu);
        g_actions.push_back(a);
    }
}

// ---- init ---------------------------------------------------------------------------------------------------

bool init_plugin()
{
    if (!swofty::api || !swofty::api->resolve)
        return true;
    uintptr_t at = swofty::api->resolve("Game_HudCustomisation_ApplyData");
    if (!at) {
        swofty::log("%s Game_HudCustomisation_ApplyData is not in this Swofty Launcher yet: the probe stays off", kTag);
        return true;
    }
    g_apply = reinterpret_cast<ApplyFn>(at);
    g_raise = reinterpret_cast<RaiseFn>(swofty::api->resolve("Vm_Raise_NodeEvent_WithArgPairs"));
    if (!g_raise)
        swofty::log("%s Vm_Raise_NodeEvent_WithArgPairs is not in this launcher: mouse edits won't start the game's edit", kTag);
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
    swofty::events::Result r = swofty::events::on_frame(frame);
    if (r != swofty::events::Result::ok)
        swofty::log("%s no flow tick: the probe can't run", kTag);
    ov::Result pr = ov::on_paint(paint);
    swofty::log("%s loaded! overlay v3=%d v6=%d, paint %s. Open Settings > OSD customisation.", kTag, int(ov::v3()),
                int(ov::v6()), pr == ov::Result::ok ? "ok" : "unavailable");
}

SWOFTY_ADDON(init_plugin)
