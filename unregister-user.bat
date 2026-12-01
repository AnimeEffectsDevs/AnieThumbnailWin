@echo off
setlocal
set "CLSID={D9D580C7-BAE4-47F2-85CC-FFC3DF900F84}"
set "THUMBHANDLER={e357fccd-a995-4576-b01f-234630154e96}"

reg delete "HKCU\Software\Classes\CLSID\%CLSID%" /f >nul 2>&1
reg delete "HKCU\Software\Classes\.anie\ShellEx\%THUMBHANDLER%" /f >nul 2>&1

echo Removed the per-user AnimeEffects .anie thumbnail handler.
echo Restart Explorer to drop cached thumbnails.
exit /b 0
