# Drag & Drop HUD

> **This addon is obsolete.** Swofty Launcher now has a built-in **HUD Editor** that does everything Drag & Drop HUD did and more: mouse dragging and resizing, a toolbox to add and remove widgets, layers, and tabs for every session. Please use that instead. Drag & Drop HUD is unlisted from the Addon Browser and won't get more updates; if you have it installed, turn it off or remove it in the launcher's Addons page so it doesn't clash with the built-in editor. Thanks to everyone who tried it!

A Swofty Launcher addon for F1 25.

**Set up your HUD with the mouse.** No more nudging widgets around one d-pad press at a time: grab them, drag them, done.

| Do this | To |
|---|---|
| **Drag** a widget | Move it. It snaps to the screen edges and centre; hold **Shift** to place it freely |
| **Scroll** over a widget | Resize it, from its centre |
| **Right-click** a widget | Hide it or show it again |
| **Ctrl+Z** | Undo your last change |
| **Enter / Esc** | The game's own Confirm / Cancel |

### Works with the game, not around it
Everything goes through F1 25's own HUD customisation. Confirm, Cancel and the "save changes?" prompt work as normal, and your layout is saved where the game keeps it. The d-pad still works alongside the mouse.

### Handy touches
- The widget under your cursor gets a bold yellow outline, so you always know what you're grabbing.
- A widget tucked under a bigger one? Click the same spot again to reach it.
- Drop something off the edge of the screen and it slides back on, so the game never blocks your save.
- Works with addon widgets in HUD customisation too, such as Teammate Tracker's card.

### How to use
Open **Settings → OSD Customization** (or OSD Customisation from the pause menu) and use your mouse. Rest the mouse for a moment before pressing Enter or Esc.

Offline only: it changes nothing outside the HUD customisation screen. Tested on the Steam copy of F1 25 (1.0.145). Needs Swofty Launcher 1.10.93 or newer.

## Settings

- **Snap to edges** (on): line widgets up with the screen edges and centre while you drag. Hold Shift to place freely either way.

## Changelog

- **1.0.0**: first release. Drag to move (with snapping), scroll to resize from the centre, right-click to hide or show, Ctrl+Z to undo; Confirm, Cancel and saving through the game's own HUD editor.

## Building

Copy the Swofty SDK headers (`packages/sdk/include` from https://github.com/Swofty-Developments/swoftylauncher) into `native/include`, then:

```
zig c++ -target x86_64-windows-gnu -std=c++23 -O2 -Wall -Wextra -Inative/include -shared -s -o native/drag_drop_hud.dll native/src/drag_drop_hud.cpp
```

Add `-DDD_TEST_BUILD` for a test build (a version label on screen and log tags). The mouse logic is tested on any machine with clang: `clang++ -std=c++23 -Inative/src tests/host_tests.cpp -o host_tests && ./host_tests`.

## Licence

MIT. Uses only Swofty Launcher bindings (`Game_HudCustomisation_ApplyData`, `Vm_Raise_NodeEvent_WithArgPairs`); no pattern scanning, no hard-coded addresses.
