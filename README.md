# Drag & Drop HUD

A Swofty Launcher addon for F1 25. Use your mouse in the game's HUD customisation screen (OSD Customization in the pause menu or settings): grab a widget and drag it where you want it, scroll to resize it, right-click to hide it. No more nudging things around one d-pad press at a time.

- **Drag** a widget to move it. It snaps to the screen edges and centre, with a yellow guide line; hold **Shift** to place it freely.
- **Scroll** over a widget to resize it. It grows and shrinks from its centre.
- **Right-click** a widget to hide or show it. Hidden widgets get a grey dashed outline.
- **Ctrl+Z** undoes your last mouse change.
- **Enter** confirms and **Esc** cancels, as with the d-pad: everything goes through the game's own Confirm, Cancel and "save changes?" prompt, and is saved in the game's own HUD file. Rest the mouse for a moment before pressing them.
- Click the same spot again to reach a widget hidden under a bigger one.

Works with addon widgets that live in the HUD customisation too, such as Teammate Tracker's card.

Offline only: it changes nothing outside the HUD customisation screen and touches no saves or settings beyond the HUD layout you confirm. Tested on the Steam copy of F1 25 (1.0.145). Needs Swofty Launcher 1.10.93 or newer.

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
