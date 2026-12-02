@echo off
rem Builds Drag & Drop HUD from native\src\drag_drop_hud.cpp (the release source), installs it into Swofty and makes the release zip.
setlocal
set "ZIG=%LOCALAPPDATA%\Microsoft\WinGet\Packages\zig.zig_Microsoft.Winget.Source_8wekyb3d8bbwe\zig-x86_64-windows-0.17.1\zig.exe"
set "ROOT=C:\F1ModDev\DragDropHUD"
set "DEST=%LOCALAPPDATA%\Swofty\addons\moorzii.drag-drop-hud"
set "VER=1.0.0"
set "STAGE=%ROOT%\release\stage"
if not exist "%ZIG%" ( echo Could not find zig.exe at %ZIG% & pause & exit /b 1 )
cd /d "%ROOT%\native"
echo Building Drag ^& Drop HUD %VER%... (takes about a minute)
"%ZIG%" c++ -target x86_64-windows-gnu -std=c++23 -O2 -Wall -Wextra -Iinclude -shared -s -o drag_drop_hud.dll src/drag_drop_hud.cpp
if errorlevel 1 ( echo. & echo BUILD FAILED - tell Claude & pause & exit /b 1 )
if not exist "%DEST%\native" mkdir "%DEST%\native"
copy /y drag_drop_hud.dll "%DEST%\native\drag_drop_hud.dll" >nul
if errorlevel 1 ( echo. & echo COPY FAILED - is the game still running? Close it and try again. & pause & exit /b 1 )
for %%F in (swofty.json README.md LICENSE icon.png) do (
  copy /y "%ROOT%\%%F" "%DEST%\%%F" >nul
  if errorlevel 1 ( echo. & echo COPY FAILED: %%F - tell Claude & pause & exit /b 1 )
)
if not exist "%STAGE%\native" mkdir "%STAGE%\native"
copy /y drag_drop_hud.dll "%STAGE%\native\drag_drop_hud.dll" >nul
for %%F in (swofty.json README.md LICENSE icon.png) do copy /y "%ROOT%\%%F" "%STAGE%\%%F" >nul
powershell -NoProfile -Command "Compress-Archive -Path '%STAGE%\*' -DestinationPath '%ROOT%\release\DragDropHUD-v%VER%.zip' -Force"
if errorlevel 1 ( echo. & echo ZIP FAILED - tell Claude & pause & exit /b 1 )
echo.
echo Done. Drag ^& Drop HUD %VER% is installed, and the zip is in release\DragDropHUD-v%VER%.zip
echo Turn it off and on in the launcher so it picks up the new version, then launch the game.
pause
