@echo off
rem Builds the HUD Drag probe (hp1e) and installs it into Swofty. The first time, turn "HUD Drag (probe)" on in the launcher's Addons page afterwards.
setlocal
set "ZIG=%LOCALAPPDATA%\Microsoft\WinGet\Packages\zig.zig_Microsoft.Winget.Source_8wekyb3d8bbwe\zig-x86_64-windows-0.17.1\zig.exe"
set "ROOT=C:\F1ModDev\HudDrag"
set "DEST=%LOCALAPPDATA%\Swofty\addons\moorzii.hud-drag"
if not exist "%ZIG%" ( echo Could not find zig.exe at %ZIG% & pause & exit /b 1 )
cd /d "%ROOT%\native"
echo Building the HUD Drag probe (hp1e)... (takes about a minute)
"%ZIG%" c++ -target x86_64-windows-gnu -std=c++23 -O2 -Wall -Wextra -Iinclude -shared -s -o hud_drag_test.dll src/hud_drag_hp1e.cpp
if errorlevel 1 ( echo. & echo BUILD FAILED - tell Claude & pause & exit /b 1 )
if not exist "%DEST%\native" mkdir "%DEST%\native"
copy /y hud_drag_test.dll "%DEST%\native\hud_drag.dll" >nul
if errorlevel 1 ( echo. & echo COPY FAILED - is the game still running? Close it and try again. & pause & exit /b 1 )
copy /y "%ROOT%\swofty.json" "%DEST%\swofty.json" >nul
echo.
echo Done. The HUD Drag probe (hp1e) is installed.
pause
