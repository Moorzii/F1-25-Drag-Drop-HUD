# Drag & Drop HUD: design

Approved by Brad (Moorzii) on 29 Nov 2026. Swofty Launcher addon for F1 25 (Steam 1.0.145), id `moorzii.drag-drop-hud`.

## Intent

In the game's OSD (HUD) customisation screen, use the mouse instead of nudging widgets with the d-pad or keys. It should be simple and intuitive, with a name and icon that say what it does.

Browser description: *"Use your mouse in OSD customisation: drag any HUD element to move it, scroll to resize it, right-click to hide it."*

## Goals

- Hover a widget to highlight it. Drag to move it, scroll to resize it, right-click to hide or show it.
- The game shows every change at once and saves it through its own Back and save. Leaving without saving undoes it.
- It works with stock widgets and with addon widgets (hud.slot entries, other addons' HUD elements).

## Non-goals (v1)

- Anything outside OSD customisation: other menus, and anything in races.
- Layout presets, import and export, multi-select, alignment to other widgets.

## Anti-goals

- Breaking the game's own controls. Esc, Enter, the F-keys and the gamepad must keep working.
- Saving anything itself, or any save that bypasses the game's.
- Anything that touches online play or anti-cheat. Custom hooks, pattern scans or hard-coded addresses.

## Constraints

- Launcher bindings only (`api->resolve`), with every registration guarded. Memory is checked before every read and write.
- Drawing goes through the Swofty overlay (OSD system) and should look native.
- Needs the `Game_HudCustomisation_ApplyData` export (PR Swofty-Developments/SwoftyLauncher#1680). Without it, the addon logs that and stays off.
- Mouse focus may only be held while the cursor is on a widget or dragging. Holding it longer blocks Esc and the other keys from the game.

## Approaches

1. **Picked: write the HUD data map, then call `ApplyData`.** We write the widget's x, y, scale and on/off into the map at `data+0x640`, then call `Game_HudCustomisation_ApplyData(ctrl, -1)` so the game redraws. Save and cancel are the game's own, because the map is the editor's working copy (`+0x5e8` is the snapshot that Cancel restores). This needs only the one binding.
2. Per-widget `Hud_HudCust_Apply_ElementData`. It's cheaper per move, but needs element pointers and a second binding PR. **Fallback** if hp1 shows that ApplyData doesn't redraw.
3. A core HUD editor API from Swofty. It's the cleanest option and would survive game patches, but depends on the devs. Last resort.

## Behaviour (decided)

| Input | Does |
|---|---|
| Hover | Thin yellow highlight on the widget under the cursor. Where widgets overlap, the smallest box under the cursor wins. A small name tag shows if the game's widget names can be read reliably. |
| Click again on the same spot without moving | Picks the next widget underneath |
| Left-drag | Moves the widget. It snaps lightly to the screen edges and centre lines, with a guide line while snapping. Shift turns snapping off. |
| Wheel | Resizes from the widget's centre, 5% per notch, clamped to 0.5–2.0 |
| Right-click | Hides or shows the widget. A hidden widget stays as a faint dashed outline. |
| Ctrl+Z | Undoes the last mouse change (several steps, within this visit to the screen) |

- Focus is taken while the cursor is on a widget or dragging, and given back otherwise. Esc, Enter and the editor's keys work whenever the mouse is off the widgets.
- The cursor: our own, drawn while we don't hold focus. While we hold focus, the core draws its cursor. hp2 checks whether the two match.
- Setting: **Snap to edges** (toggle, default on).

## Look

- Highlight colours: yellow `#FFD200` when hovered or dragged, a faint white outline on the other widgets while the cursor is near, a dashed grey outline for hidden widgets.
- Icon: `art/icon.png` (512 px), made by `art/make_icon.py`. A HUD panel in Teammate Tracker's navy-to-red style, with yellow selection corners, dragged from a dashed ghost outline by a mouse cursor, on the same dark background as Brad's other icons.

## Known data (from hp1 and the core's `slots_logic.hpp`)

- Controller: ApplyData's `self`. `+0x68` data, `+0x8a` editor byte, `+0x90` filter, `+0x94` layout, `+0x130` selection boxes (HUD units, origin at the centre, y up, frame 19.2 × 10.8).
- Data: `+0x2e0` layouts, `+0x640` map (0x24-byte entries: key, x `+8`, y `+0xc`, on `+0x10`, opacity `+0x14`, scale `+0x18`), `+0x6c8` listeners (the editor controller has `+0x8a` = 1).
- Key: `djb2(layout + name)`, for example `djb2("race" + "dial_f1")`.

## Left to the builder

- Snap distance, guide line style, name tag text and position.
- Making our cursor and the core's look the same, once hp2 shows how they look.
- Whether "click again picks the next one down" needs a timer, or should just require no movement.

## Order

hp1 (keys and drag, proves the move) → hp2 (full mouse behaviour and look) → v1.0.0 release (README, icon, browser and OverTake text).
