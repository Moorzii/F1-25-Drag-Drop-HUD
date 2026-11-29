# Drag & Drop HUD Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A Swofty addon that lets the player move, resize and hide HUD widgets with the mouse in F1 25's OSD customisation screen.

**Architecture:** Two header-only, game-free cores that can be tested on the host: `osd_data.hpp` (reading and writing the game's HUD customisation data through a `Mem` policy, the same pattern as Swofty's `slots_logic.hpp`) and `drag_logic.hpp` (coordinates, picking, snapping, undo). These sit under a thin addon file that wraps `Game_HudCustomisation_ApplyData`, runs the data work on the flow thread and does input and drawing in the overlay paint callback. hp1 (already written) proves the move; this plan builds hp2 and then v1.0.0. **Gate:** start Task 3 only after hp1 has passed in game (ApplyData redraws, Save keeps, leaving without saving reverts). If hp1 fails, stop and go back to the design's approach 2.

**Tech Stack:** C++23. zig `c++ -target x86_64-windows-gnu` on Brad's PC for the DLL. clang++ in the cloud for the host tests (game-free headers only). Swofty SDK headers (`swofty/mixin.hpp`, `events.hpp`, `overlay.hpp`, `hud_slot.hpp`, `mem.hpp`).

**Spec:** `docs/2026-11-29-drag-drop-hud-design.md`

## Global Constraints

- Name `Drag & Drop HUD`, id `moorzii.drag-drop-hud`, author `Moorzii`, licence MIT.
- Description: `Use your mouse in OSD customisation: drag any HUD element to move it, scroll to resize it, right-click to hide it.`
- Game bindings come only through `api->resolve`, with every mixin registration guarded. No pattern scans and no hard-coded addresses. Every read and write is checked with `swofty::mem::readable` first.
- Drawing goes only through `swofty/overlay.hpp`.
- Log lines start with `[drag-drop-hud] <version tag>`. Test builds use tags `hp2`, `hp3`… and the release uses `v1.0.0`.
- Scale is clamped to 0.5–2.0. Each wheel notch changes it by 0.05.
- Colours: hover and drag `0xFFD200FF`, near-cursor outlines faint white `0xFFFFFF40`, hidden widgets a dashed grey `0x8C90A8B0`.
- Mouse focus is held only while the cursor is on a widget or dragging, and is given back the moment the editor closes.
- Commit and push only when Brad asks. Never force-push.

## Review Focus

1. **The editor closes, or the layout or filter changes (F9/F2), mid-drag or mid-hover.** The drag cancels with no write to a key that is no longer in the layout, and focus goes back. → test in Task 2 (`drag_cancels_when_key_leaves_layout`) plus the in-game check in Task 3.
2. **Dragging past the screen edge.** The widget's box stays inside the 19.2 × 10.8 frame, so nothing gets lost off-screen. → `clamp_keeps_box_inside_frame` in Task 2.
3. **Non-16:9 screens (ultrawide 3440×1440, 16:10).** Hover and drag line up with the widgets. Use the same pixel mapping as `hud_slot::place()`, then confirm in game. → `px_units_round_trip_ultrawide` in Task 2 plus a Task 3 check item.
4. **Overlapping widgets.** Repeated clicks without moving go through every widget under the cursor, then wrap round. → `cycle_wraps_through_stack` in Task 2.
5. **Undo after the layout changed.** Ctrl+Z skips steps whose key is no longer in the current layout, and clears the stack when the editor closes. → `undo_skips_keys_not_in_layout` in Task 2.

---

## File structure

```
C:\F1ModDev\HudDrag\
  swofty.json                 manifest (name, id, description, snap option)
  icon.png  LICENSE  README.md
  BUILD_TEST.bat  BUILD_RELEASE.bat
  native/include/             Swofty SDK headers (already copied)
  native/src/osd_data.hpp     game data reader and writer, Mem policy (Task 1)
  native/src/drag_logic.hpp   coordinates, picking, snapping, clamping, undo (Task 2)
  native/src/drag_drop_hud.cpp addon: binding, flow tick, paint, input, drawing (Task 3)
  native/src/hud_drag_hp1.cpp the probe (kept until hp2 replaces it in BUILD_TEST.bat)
  tests/host_tests.cpp        host tests for the two headers (cloud: clang++)
  docs/…                      design and plan
```

---

### Task 1: `osd_data.hpp`, reading and writing the customisation data

**Files:**
- Create: `native/src/osd_data.hpp`
- Test: `tests/host_tests.cpp` (fake heap, the same pattern as the launcher's `native/test/hud_slots_test.cpp`)

**Interfaces:**
- Produces (namespace `osd`):
  - `struct Widget { uint32_t key; float x, y, opacity, scale; bool on; bool has_box; float box[4]; };` (box = min x, min y, max x, max y in HUD units)
  - `template <class Mem> struct Data { const Mem &m; ... };` with:
    - `uintptr_t editor_ctrl(uintptr_t data) const`
    - `std::vector<uint32_t> layout_keys(uintptr_t data, uintptr_t ctrl) const` (the filter's keys if the layout has filters, otherwise the layout's own keys, as in hp1)
    - `bool read(uintptr_t data, uintptr_t ctrl, uint32_t key, Widget &out) const`
    - `bool write(uintptr_t data, uint32_t key, float x, float y, float scale, bool on) const` (Mem needs `writable(a, n)` and `store(a, bytes, n)`)
    - `int32_t layout_index(uintptr_t ctrl) const`, `int32_t filter_index(uintptr_t ctrl) const`
  - Offset constants exactly as in hp1 (`kCtrlData 0x68`, map `0x658/0x660`, entry `0x24`, fields `+8 +0xc +0x10 +0x14 +0x18`, listeners `0x6c8/0x6d0`, layouts `0x2e0/0x2e8`, ctrl `0x8a 0x90 0x94 0x130 0x138`, box `0x10 0x20 0x34`).
- [ ] **Step 1: Write the failing tests.** Use `FakeHeap` (a map of fake addresses to byte buffers, with `readable`/`writable`/`translate`/`store`). Build one data object holding a two-layout list; layout 1 has one filter (keys 11, 22) and the map has entries 11, 22 and 33. Add an editor controller (`+0x8a`=1, layout=1, filter=0) and a non-editor controller, and a box for key 22.
  - `editor_ctrl_finds_editor`: returns the editor controller, not the other one
  - `layout_keys_uses_filter`: `== {11, 22}`
  - `read_widget_fields`: key 22 reads x=1.5, y=-2, scale=1.25, on=true, box `{-1,-1,2,0.5}`
  - `write_then_read`: `write(d,22,3,4,0.75,false)` then `read` gives x=3, y=4, scale=0.75, on=false
  - `missing_key_fails`: `read(d,c,99,…)==false` and `write(d,99,…)==false`
  - `unreadable_pointer_fails_safely`: a null or bogus map pointer returns false with no crash
- [ ] **Step 2: Run** `clang++ -std=c++23 -Wall -Wextra -Inative/src tests/host_tests.cpp -o /tmp/ht && /tmp/ht`. Expected: the build fails because `osd_data.hpp` doesn't exist yet.
- [ ] **Step 3: Implement `osd_data.hpp`.** Port hp1's `editor_ctrl`, `layout_keys`, `entry_at`, `read_elem`, `read_box` and the write onto `Mem`. Size checks: a list over 64 controllers or 4096 keys is treated as broken and returns empty.
- [ ] **Step 4: Run the same command.** Expected: `all tests passed`.
- [ ] **Step 5: Commit** `feat: game data reader and writer for OSD customisation`.

### Task 2: `drag_logic.hpp`, coordinates, picking, snapping, clamping, undo

**Files:**
- Create: `native/src/drag_logic.hpp`
- Test: `tests/host_tests.cpp` (append)

**Interfaces:**
- Consumes: `osd::Widget`
- Produces (namespace `dd`):
  - `struct Frame { float w, h; };` with `Rect to_px(const float box[4], Frame f)` and `void px_to_units(float dx_px, float dy_px, Frame f, float &dx, float &dy)`. Use `hud_slot::place()`'s mapping: `sx = w / 19.2`, `sy = h / 10.8`, y flipped.
  - `struct Picker { uint32_t pick(const std::vector<osd::Widget>&, float mx, float my, Frame f, bool click); }`. Smallest area under the cursor first. A click within 3 px of the last click moves to the next widget in the area-sorted stack and wraps round. Hidden widgets can be picked.
  - `struct Snap { float threshold_units = 0.15f; }` with `float snap_x(float box_x0, float box_x1, float dx, bool &snapped, float &guide)` and the same for y. Guides are the frame edges (±9.6, ±5.4) and the centre (0). Shift is handled by the caller not calling it.
  - `void clamp_inside(osd::Widget &w)` moves x and y so the box stays inside ±9.6 × ±5.4.
  - `float clamp_scale(float s)` returns a value in [0.5, 2.0].
  - `struct Undo { void push(const osd::Widget &before); bool pop(const std::vector<uint32_t> &layout, osd::Widget &out); void clear(); }`, capped at 50 steps.
  - `struct Drag { uint32_t key; float mx, my, ex, ey; bool active() const; void cancel_if_missing(const std::vector<uint32_t>&); }`
- [ ] **Step 1: Write the failing tests:**
  - `px_units_round_trip_1080p`: box `{-9.6,-5.4,9.6,5.4}` at 1920×1080 gives `{0,0,1920,1080}`
  - `px_units_round_trip_ultrawide`: the same box at 3440×1440 gives `{0,0,3440,1440}`; `px_to_units(344,-144,…)` gives dx=1.92, dy=1.08
  - `pick_smallest_under_cursor`: a big box and a small box inside it → the small one; outside both → 0
  - `cycle_wraps_through_stack`: three nested boxes, four clicks without moving → small, middle, big, small
  - `snap_to_left_edge`: box x0=-9.5, dx=-0.05 → snapped, guide -9.6, result puts x0 at -9.6
  - `no_snap_far_from_guides`: x0=-3 → not snapped, dx unchanged
  - `clamp_keeps_box_inside_frame`: a box dragged to x0=-12 ends with x0=-9.6
  - `clamp_scale_limits`: 0.3→0.5, 2.4→2.0, 1.1→1.1
  - `undo_lifo_and_cap`: push 60, pop 50, then the 51st pop is false
  - `undo_skips_keys_not_in_layout`: push keys 1 and 2; layout {1}; pop → key 1
  - `drag_cancels_when_key_leaves_layout`: an active drag on key 7 with layout {1,2} → `active()==false`
- [ ] **Step 2: Run** the Task 1 command. Expected: the new tests fail to compile.
- [ ] **Step 3: Implement `drag_logic.hpp`.**
- [ ] **Step 4: Run.** Expected: `all tests passed`.
- [ ] **Step 5: Commit** `feat: drag, pick, snap and undo logic`.

### Task 3: the addon (hp2 test build)

**Files:**
- Create: `native/src/drag_drop_hud.cpp`
- Modify: `swofty.json` (the real name, id, description, `icon`, `"launcher": ">=<release with #1680>"`, and the option `{"id":"snap","type":"toggle","label":"Snap to edges","description":"Line elements up with the screen edges and centre while you drag. Hold Shift to place freely.","default":true,"binds":"native"}`), `BUILD_TEST.bat` (builds `drag_drop_hud.cpp` with `-DDD_TEST_BUILD`, installs to `%LOCALAPPDATA%\Swofty\addons\moorzii.drag-drop-hud`, and copies `icon.png`)

**Interfaces:**
- Consumes: `osd::Data<SwoftyMem>`, `osd::Widget`, and from `dd`: `Picker`, `Snap`, `clamp_inside`, `clamp_scale`, `Undo`, `Drag`, `to_px`, `px_to_units`
- Produces: nothing for later tasks except the log lines in the check list below

- [ ] **Step 1: Wiring.** Define `struct SwoftyMem` in `drag_drop_hud.cpp` (`readable` via `swofty::mem::readable`; `writable` must check the page is really writable — VirtualQuery state MEM_COMMIT and protect PAGE_READWRITE/WRITECOPY/EXECUTE_READWRITE/EXECUTE_WRITECOPY, no GUARD — because `readable` also accepts read-only pages; `translate` = identity, `store` = memcpy). Queued actions write with `Data::write_in(data, current_layout_keys, …)`, never plain `write`; a drag's new box is the press box plus the delta, not the game's last box. Register the guarded wrap on `Game_HudCustomisation_ApplyData` as in hp1. It captures `data` and calls through. Use hp1's flow-tick / paint split: paint queues actions (drags merged per key), and the flow tick runs them with `Data::write` then `ApplyData(ctrl, 0xffffffff)`, snapshots the widgets, and logs a change only once per drag (start and end) and per wheel, right-click and undo. `SWOFTY_SETTING(bool, snap, true)`.
- [ ] **Step 2: Input.** Focus model as in hp1. Left press over a widget starts a `Drag` and pushes the `Undo` state. Moving calls `px_to_units` → `Snap` (unless Shift is held or the snap setting is off) → `clamp_inside`. Release ends the drag. Wheel → `clamp_scale(scale + 0.05 * notches)`. Right press toggles `on`. Ctrl+Z → `Undo::pop`. When the editor closes: cancel the drag, clear `Undo`, give back focus.
- [ ] **Step 3: Drawing.** Hovered or dragged widget: a 3 px outline in `0xFFD200FF` with corner brackets like the icon. Other widgets within 200 px of the cursor: a 1 px outline in `0xFFFFFF40`. Hidden widgets: a dashed outline in `0x8C90A8B0`. While snapping, a 1 px guide line in `0xFFD200A0` across the frame. A cursor arrow (white fill, dark outline, 22 px tall at 1080p, scaled by `ov` UI scale) is drawn only while we don't hold focus. Test builds also show a top-left line with the version tag.
- [ ] **Step 4: Syntax check** in the cloud: `clang++ -std=c++23 -fsyntax-only -Wall -Wextra -D_WIN32 -fms-extensions -fdeclspec -I<stubs> -Inative/include native/src/drag_drop_hud.cpp`. Expected: no diagnostics from `native/src/` (the libstdc++ `record.hpp` assertion is known and fine).
- [ ] **Step 5: Brad builds and tests** (`BUILD_TEST.bat`, with Halo or Broadcast Overlay off), and Claude checks each item from `loader.log`:
  - drag the dial: it follows the cursor live; `drag start` and `drag end` are logged with the positions
  - Back and save → the new position is in `hud_customisation.xml`. Leave without saving → it reverts
  - wheel and right-click behave as in the spec; Ctrl+Z restores
  - two overlapping widgets: clicking again goes through both
  - F9/F2 mid-drag: the drag cancels and nothing gets written to the wrong widget
  - Esc and Enter work with the mouse off the widgets
  - cursor: does ours look like the core's? (screenshot)
  - ultrawide or windowed: the outlines sit on the widgets
- [ ] **Step 6: Commit** `feat: Drag & Drop HUD hp2`.

### Task 4: widget name tag (only if names read reliably)

**Files:** Modify `native/src/osd_data.hpp`, `drag_drop_hud.cpp`, `tests/host_tests.cpp`

**Interfaces:** Produces `bool osd::Data::name(uintptr_t ctrl_or_data, uint32_t key, std::string &out) const`

- [ ] **Step 1: Check first.** Add an hp3 log line that dumps, for each widget key, the C string at element `+0x10` from the element vector. Find the element vector by reading the data object's element-set pointers, not by calling its virtual function. If no readable path exists without calling game code, **drop this task** and record why in the design doc.
- [ ] **Step 2:** If names are readable, write the test `name_reads_element_string`, implement `name()`, turn names like `dial_f1` into a label with a small table (`minimap`→"Minimap", fall back to the raw name), and draw the tag 8 px under the cursor in 14 px text.
- [ ] **Step 3: Commit** `feat: name tag on hover`.

### Task 5: release v1.0.0

**Files:** Create `README.md`, `LICENSE` (MIT, Moorzii 2026), `BUILD_RELEASE.bat`, `release/release-notes-v1.0.0.md`. Modify the version tags in `drag_drop_hud.cpp` to `v1.0.0`, and `swofty.json` `version` to `1.0.0`.

- [ ] **Step 1:** Remove the test-build overlay text (behind `DD_TEST_BUILD`), and confirm a build without the binding logs the "update the launcher" line and does nothing else.
- [ ] **Step 2:** Brad runs `BUILD_RELEASE.bat`. The zip `release/DragDropHUD-v1.0.0.zip` holds README.md, swofty.json, LICENSE, icon.png and `native/drag_drop_hud.dll`.
- [ ] **Step 3:** Draft the Addon Browser and OverTake text (the Global Constraints description, plus a 3-line control list) and the preview screenshot (under 5 MB).
- [ ] **Step 4:** When Brad asks: create the GitHub repo `Moorzii/F1-25-Drag-Drop-HUD`, push, and Brad tags the release in the GitHub UI.
