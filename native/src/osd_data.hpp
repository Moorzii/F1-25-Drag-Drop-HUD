#pragma once
// The game's HUD customisation data, as the OSD customisation screen edits it. Game-free: every access goes
// through a Mem policy (readable, writable, translate, store), so the host tests walk a fake heap and the addon
// checks each address before touching it.
//
// Layout from Swofty's core (native/src/core/hud/slots_logic.hpp) and our own read of
// Game_HudCustomisation_ApplyData (binding agree, SwoftyLauncher PR #1680).
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace osd {

// Controller (ApplyData's self)
inline constexpr uintptr_t kCtrlData = 0x68, kCEditor = 0x8a, kCFilter = 0x90, kCLayout = 0x94;
inline constexpr uintptr_t kCBoxes = 0x130, kCBoxesInfo = 0x138;
// Data
inline constexpr uintptr_t kLayouts = 0x2e0, kLayoutsEnd = 0x2e8;
inline constexpr uintptr_t kMapEntries = 0x658, kMapInfo = 0x660, kEntry = 0x24;
inline constexpr uintptr_t kEX = 0x8, kEY = 0xc, kEOn = 0x10, kEOpacity = 0x14, kEScale = 0x18;
inline constexpr uintptr_t kListeners = 0x6c8, kListenersEnd = 0x6d0, kListener = 0x10;
// Layout and filter
inline constexpr uintptr_t kLCount = 0x10, kLKeys = 0x18, kLFilters = 0x28, kLFiltersEnd = 0x30, kFilter = 0x28;
inline constexpr uintptr_t kFKeys = 0x10, kFKeysEnd = 0x18;
// Selection box record
inline constexpr uintptr_t kBMin = 0x10, kBMax = 0x20, kBValid = 0x34;

inline constexpr size_t kMaxControllers = 64, kMaxKeys = 4096, kMaxEntries = 1u << 16, kMaxFilters = 16;

struct Widget {
    uint32_t key = 0;
    float x = 0, y = 0, opacity = 1, scale = 1;
    bool on = true;
    bool has_box = false;
    float box[4] = {}; // min x, min y, max x, max y in HUD units (origin at the centre, y up)
};

template <class Mem> struct Data {
    const Mem &m;

    template <class T> bool get(uintptr_t a, T &out) const
    {
        if (!a || !m.readable(a, sizeof(T)))
            return false;
        std::memcpy(&out, reinterpret_cast<const void *>(m.translate(a)), sizeof(T));
        return true;
    }

    template <class T> bool put(uintptr_t a, const T &v) const
    {
        if (!a || !m.writable(a, sizeof(T)))
            return false;
        m.store(m.translate(a), &v, sizeof(T));
        return true;
    }

    uintptr_t ptr(uintptr_t a) const
    {
        uintptr_t v = 0;
        return get(a, v) ? v : 0;
    }

    uintptr_t editor_ctrl(uintptr_t data) const
    {
        uintptr_t b = ptr(data + kListeners), e = ptr(data + kListenersEnd);
        if (!b || e <= b || (e - b) / kListener > kMaxControllers)
            return 0;
        for (uintptr_t at = b; at < e; at += kListener) {
            uintptr_t c = ptr(at + 8);
            uint8_t mode = 0;
            if (c && get(c + kCEditor, mode) && mode)
                return c;
        }
        return 0;
    }

    int32_t layout_index(uintptr_t ctrl) const
    {
        int32_t v = -1;
        return get(ctrl + kCLayout, v) ? v : -1;
    }

    int32_t filter_index(uintptr_t ctrl) const
    {
        int32_t v = -1;
        return get(ctrl + kCFilter, v) ? v : -1;
    }

    // The keys ApplyData walks: the current filter's list when the layout has filters, else the layout's own.
    std::vector<uint32_t> layout_keys(uintptr_t data, uintptr_t ctrl) const
    {
        std::vector<uint32_t> out;
        if (!ctrl)
            return out;
        int32_t li = layout_index(ctrl);
        uintptr_t list = ptr(data + kLayouts), end = ptr(data + kLayoutsEnd);
        if (li < 0 || !list || end <= list || size_t(li) >= (end - list) / 8)
            return out;
        uintptr_t l = ptr(list + size_t(li) * 8);
        if (!l)
            return out;
        // As ApplyData: the filter's keys when the layout has a filter list and the index is inside it, else the
        // layout's own key list.
        uintptr_t fb = ptr(l + kLFilters), fe = ptr(l + kLFiltersEnd);
        int32_t fi = filter_index(ctrl);
        if (fb && fe > fb && (fe - fb) % kFilter == 0 && (fe - fb) / kFilter <= kMaxFilters && fi >= 0 &&
            size_t(fi) < (fe - fb) / kFilter) {
            uintptr_t kb = ptr(fb + size_t(fi) * kFilter + kFKeys), ke = ptr(fb + size_t(fi) * kFilter + kFKeysEnd);
            if (!kb || ke < kb || (ke - kb) % 4 || (ke - kb) / 4 > kMaxKeys)
                return out;
            for (uintptr_t k = kb; k < ke; k += 4) {
                uint32_t v = 0;
                if (!get(k, v))
                    return {};
                out.push_back(v);
            }
            return out;
        }
        uint32_t count = 0;
        uintptr_t keys = ptr(l + kLKeys);
        if (!get(l + kLCount, count) || count > kMaxKeys || (count && !keys))
            return out;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t v = 0;
            if (!get(keys + i * 4, v))
                return {};
            out.push_back(v);
        }
        return out;
    }

    uintptr_t entry_at(uintptr_t data, uint32_t key) const
    {
        uintptr_t entries = ptr(data + kMapEntries), info = ptr(data + kMapInfo);
        if (!entries || info <= entries || (info - entries) % kEntry || (info - entries) / kEntry > kMaxEntries)
            return 0;
        size_t n = (info - entries) / kEntry;
        for (size_t i = 0; i < n; i++) {
            uint8_t used = 0;
            uint32_t k = 0;
            uintptr_t at = entries + i * kEntry;
            if (get(info + i, used) && used && get(at, k) && k == key)
                return at;
        }
        return 0;
    }

    bool read(uintptr_t data, uintptr_t ctrl, uint32_t key, Widget &w) const
    {
        uintptr_t at = entry_at(data, key);
        uint8_t on = 1;
        Widget r;
        if (!at || !get(at, r.key) || !get(at + kEX, r.x) || !get(at + kEY, r.y) || !get(at + kEOn, on) ||
            !get(at + kEOpacity, r.opacity) || !get(at + kEScale, r.scale))
            return false;
        r.on = on != 0;
        read_box(ctrl, r);
        w = r;
        return true;
    }

    // Writes nothing unless the whole entry is writable and what is there looks like a placement (finite
    // position inside a generous bound, scale in 0..4): a map that isn't laid out as we think stays untouched.
    bool write(uintptr_t data, uint32_t key, float x, float y, float scale, bool on) const
    {
        uintptr_t at = entry_at(data, key);
        if (!at || !m.writable(at, kEntry))
            return false;
        float ox = 0, oy = 0, os = 0;
        if (!get(at + kEX, ox) || !get(at + kEY, oy) || !get(at + kEScale, os) || !std::isfinite(ox) ||
            !std::isfinite(oy) || std::fabs(ox) > 100 || std::fabs(oy) > 100 || !(os > 0 && os <= 4))
            return false;
        uint8_t b = on ? 1 : 0;
        return put(at + kEX, x) && put(at + kEY, y) && put(at + kEScale, scale) && put(at + kEOn, b);
    }

    // write() for a widget of the current layout only: a move queued before the player switched layout or
    // filter must not land on a widget that is no longer on screen.
    bool write_in(uintptr_t data, const std::vector<uint32_t> &layout, uint32_t key, float x, float y, float scale,
                  bool on) const
    {
        for (uint32_t k : layout)
            if (k == key)
                return write(data, key, x, y, scale, on);
        return false;
    }

    void read_box(uintptr_t ctrl, Widget &w) const
    {
        w.has_box = false;
        if (!ctrl)
            return;
        uintptr_t entries = ptr(ctrl + kCBoxes), info = ptr(ctrl + kCBoxesInfo);
        if (!entries || info <= entries || (info - entries) % 8 || (info - entries) / 8 > kMaxEntries)
            return;
        size_t n = (info - entries) / 8;
        for (size_t i = 0; i < n; i++) {
            uint8_t used = 0;
            if (!get(info + i, used) || !used)
                continue;
            uintptr_t rec = ptr(entries + i * 8);
            uint32_t k = 0;
            if (!rec || !get(rec, k) || k != w.key)
                continue;
            uint8_t valid = 0;
            float mn[2] = {}, mx[2] = {};
            if (get(rec + kBValid, valid) && valid && get(rec + kBMin, mn) && get(rec + kBMax, mx) && mx[0] > mn[0] &&
                mx[1] > mn[1]) {
                w.has_box = true;
                w.box[0] = mn[0];
                w.box[1] = mn[1];
                w.box[2] = mx[0];
                w.box[3] = mx[1];
            }
            return;
        }
    }
};

} // namespace osd
