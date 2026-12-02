@echo off
rem Builds the Drag & Drop HUD test build (hp3) and installs it into Swofty.
rem Before the first run: turn "HUD Drag (probe)" OFF in the launcher's Addons page (two copies would fight).
rem After the first run: turn "Drag & Drop HUD" ON in the launcher's Addons page.
setlocal
set "ZIG=%LOCALAPPDATA%\Microsoft\WinGet\Packages\zig.zig_Microsoft.Winget.Source_8wekyb3d8bbwe\zig-x86_64-windows-0.17.1\zig.exe"
set "ROOT=C:\F1ModDev\DragDropHUD"
set "DEST=%LOCALAPPDATA%\Swofty\addons\moorzii.drag-drop-hud"
if not exist "%ZIG%" ( echo Could not find zig.exe at %ZIG% & pause & exit /b 1 )
cd /d "%ROOT%\native"
echo Building Drag ^& Drop HUD (hp3 test build)... (takes about a minute)
"%ZIG%" c++ -target x86_64-windows-gnu -std=c++23 -O2 -Wall -Wextra -DDD_TEST_BUILD -Iinclude -shared -s -o drag_drop_hud_test.dll src/drag_drop_hud.cpp
if errorlevel 1 ( echo. & echo BUILD FAILED - tell Claude & pause & exit /b 1 )
if not exist "%DEST%\native" mkdir "%DEST%\native"
copy /y drag_drop_hud_test.dll "%DEST%\native\drag_drop_hud.dll" >nul
if errorlevel 1 ( echo. & echo COPY FAILED - is the game still running? Close it and try again. & pause & exit /b 1 )
copy /y "%ROOT%\swofty.json" "%DEST%\swofty.json" >nul
copy /y "%ROOT%\icon.png" "%DEST%\icon.png" >nul
echo.
echo Done. Drag ^& Drop HUD (hp3) is installed.
echo If this is the first time: turn HUD Drag (probe) OFF and Drag ^& Drop HUD ON in the launcher's Addons page.
pause
