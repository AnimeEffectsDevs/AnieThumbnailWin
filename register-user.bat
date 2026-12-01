@echo off
setlocal
set "CLSID={D9D580C7-BAE4-47F2-85CC-FFC3DF900F84}"
set "THUMBHANDLER={e357fccd-a995-4576-b01f-234630154e96}"

rem Prefer the build output, then a DLL copied next to this script.
set "DLL=%~dp0build\Release\AnieThumbnail.dll"
if not exist "%DLL%" set "DLL=%~dp0AnieThumbnail.dll"
if not exist "%DLL%" (
    echo AnieThumbnail.dll not found.
    echo Build it first: cmake --build build --config Release
    exit /b 1
)

for %%I in ("%DLL%") do set "DLL=%%~fI"

reg add "HKCU\Software\Classes\CLSID\%CLSID%" /ve /t REG_SZ /d "AnimeEffects .anie Thumbnail Provider" /f >nul || goto :fail
reg add "HKCU\Software\Classes\CLSID\%CLSID%\InprocServer32" /ve /t REG_SZ /d "%DLL%" /f >nul || goto :fail
reg add "HKCU\Software\Classes\CLSID\%CLSID%\InprocServer32" /v ThreadingModel /t REG_SZ /d "Apartment" /f >nul || goto :fail
reg add "HKCU\Software\Classes\.anie\ShellEx\%THUMBHANDLER%" /ve /t REG_SZ /d "%CLSID%" /f >nul || goto :fail

echo Registered per-user thumbnail handler:
echo   %DLL%
echo.
echo Restart Explorer (or sign out and back in) if existing thumbnails stay cached.
exit /b 0

:fail
echo Registration failed.
exit /b 1
