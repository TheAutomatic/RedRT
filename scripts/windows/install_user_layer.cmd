@echo off
setlocal EnableExtensions DisableDelayedExpansion

set "NO_PAUSE=0"
for %%A in (%*) do (
    if /I "%%~A"=="--no-pause" set "NO_PAUSE=1"
)

set "SCRIPT_DIR=%~dp0"
set "INSTALL_DIR=%LOCALAPPDATA%\RedRT"
set "PROFILES_DST=%INSTALL_DIR%\profiles"
set "REG_KEY=HKCU\SOFTWARE\Khronos\Vulkan\ImplicitLayers"
set "MANIFEST_TARGET=%INSTALL_DIR%\VK_LAYER_REDRT_unlock.json"

set "SRC_DLL="
if exist "%SCRIPT_DIR%redrt_layer.dll" (
    set "SRC_DLL=%SCRIPT_DIR%redrt_layer.dll"
) else if exist "%SCRIPT_DIR%..\..\build\win64\redrt_layer.dll" (
    set "SRC_DLL=%SCRIPT_DIR%..\..\build\win64\redrt_layer.dll"
)

set "SRC_JSON="
if exist "%SCRIPT_DIR%VK_LAYER_REDRT_unlock_autostart.json" (
    set "SRC_JSON=%SCRIPT_DIR%VK_LAYER_REDRT_unlock_autostart.json"
) else if exist "%SCRIPT_DIR%..\..\manifests\VK_LAYER_REDRT_unlock_autostart.json" (
    set "SRC_JSON=%SCRIPT_DIR%..\..\manifests\VK_LAYER_REDRT_unlock_autostart.json"
)

set "SRC_PROFILES_DIR="
if exist "%SCRIPT_DIR%profiles\*.toml" (
    set "SRC_PROFILES_DIR=%SCRIPT_DIR%profiles"
) else if exist "%SCRIPT_DIR%..\..\profiles\*.toml" (
    set "SRC_PROFILES_DIR=%SCRIPT_DIR%..\..\profiles"
)

set "SRC_DX12_PROBE="
if exist "%SCRIPT_DIR%redrt_dx12_probe.asi" (
    set "SRC_DX12_PROBE=%SCRIPT_DIR%redrt_dx12_probe.asi"
) else if exist "%SCRIPT_DIR%..\..\build\win64\redrt_dx12_probe.asi" (
    set "SRC_DX12_PROBE=%SCRIPT_DIR%..\..\build\win64\redrt_dx12_probe.asi"
)

if "%LOCALAPPDATA%"=="" (
    echo [ERROR] LOCALAPPDATA environment variable is not set.
    goto :fail
)
if "%SRC_DLL%"=="" (
    echo [ERROR] Could not locate redrt_layer.dll next to script or in ..\..\build\win64\.
    goto :fail
)
if "%SRC_JSON%"=="" (
    echo [ERROR] Could not locate VK_LAYER_REDRT_unlock_autostart.json next to script or in ..\..\manifests\.
    goto :fail
)
if "%SRC_PROFILES_DIR%"=="" (
    echo [ERROR] Could not locate profiles directory with *.toml files.
    goto :fail
)

echo [RedRT] Installing user-level Vulkan implicit layer...
echo   Source DLL      : %SRC_DLL%
echo   Source Manifest : %SRC_JSON%
echo   Source Profiles : %SRC_PROFILES_DIR%
echo   Install Dir     : %INSTALL_DIR%

if not exist "%INSTALL_DIR%" mkdir "%INSTALL_DIR%"
if errorlevel 1 (
    echo [ERROR] Failed to create directory: %INSTALL_DIR%
    goto :fail
)
if not exist "%PROFILES_DST%" mkdir "%PROFILES_DST%"
if errorlevel 1 (
    echo [ERROR] Failed to create directory: %PROFILES_DST%
    goto :fail
)

copy /Y "%SRC_DLL%" "%INSTALL_DIR%\redrt_layer.dll" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy redrt_layer.dll - ensure no game is using it.
    goto :fail
)

copy /Y "%SRC_JSON%" "%MANIFEST_TARGET%" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy manifest to %MANIFEST_TARGET%.
    goto :fail
)

if not "%SRC_DX12_PROBE%"=="" (
    copy /Y "%SRC_DX12_PROBE%" "%INSTALL_DIR%\redrt_dx12_probe.asi" >nul
    if errorlevel 1 (
        echo [WARN] Failed to copy redrt_dx12_probe.asi to %INSTALL_DIR% ^(non-fatal^).
    )
)

for %%F in (LICENSE NOTICE) do (
    if exist "%SCRIPT_DIR%%%F" (
        copy /Y "%SCRIPT_DIR%%%F" "%INSTALL_DIR%\%%F" >nul
    ) else if exist "%SCRIPT_DIR%..\..\%%F" (
        copy /Y "%SCRIPT_DIR%..\..\%%F" "%INSTALL_DIR%\%%F" >nul
    )
)
if exist "%SCRIPT_DIR%compat.json" (
    copy /Y "%SCRIPT_DIR%compat.json" "%INSTALL_DIR%\compat.json" >nul
) else if exist "%SCRIPT_DIR%..\..\manifests\compat.json" (
    copy /Y "%SCRIPT_DIR%..\..\manifests\compat.json" "%INSTALL_DIR%\compat.json" >nul
)
if exist "%SCRIPT_DIR%redrt_triage.py" (
    copy /Y "%SCRIPT_DIR%redrt_triage.py" "%INSTALL_DIR%\redrt_triage.py" >nul
) else if exist "%SCRIPT_DIR%..\redrt_triage.py" (
    copy /Y "%SCRIPT_DIR%..\redrt_triage.py" "%INSTALL_DIR%\redrt_triage.py" >nul
)

set "COPIED_PROFILES=0"
set "COPY_ERR=0"
for %%F in ("%SRC_PROFILES_DIR%\*.toml") do call :copy_profile_if_non_example "%%~fF" "%%~nxF"
if "%COPY_ERR%"=="1" (
    echo [ERROR] Failed while copying profile files to %PROFILES_DST%.
    goto :fail
)
if "%COPIED_PROFILES%"=="0" (
    echo [ERROR] No non-example *.toml profiles were found in %SRC_PROFILES_DIR%.
    goto :fail
)

reg.exe add "%REG_KEY%" /v "%MANIFEST_TARGET%" /t REG_DWORD /d 0 /f /reg:64 >nul
if errorlevel 1 (
    echo [ERROR] Failed to register implicit layer under %REG_KEY% 64-bit view.
    goto :fail
)

reg.exe query "%REG_KEY%" /v "%MANIFEST_TARGET%" /reg:64 >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Registry verification failed for %MANIFEST_TARGET%.
    goto :fail
)

echo.
echo [OK] RedRT installed and enabled for current Windows user.
echo   Registry : %REG_KEY%
echo   Value    : %MANIFEST_TARGET% = 0x0 [REG_DWORD, 64-bit]
echo   Profiles : %COPIED_PROFILES% file[s] copied into %PROFILES_DST%
if exist "%INSTALL_DIR%\redrt_dx12_probe.asi" (
    echo   DX12Probe: %INSTALL_DIR%\redrt_dx12_probe.asi
)
echo.
echo Notes:
echo   - No per-game environment variables are needed; unmatched processes
echo     remain in safe passthrough with zero overhead.
echo   - Kill switch: set REDRT_DISABLE=1 to bypass at Vulkan Loader level.
echo   - Uninstall  : run uninstall_user_layer.cmd
goto :done_ok

:copy_profile_if_non_example
set "P_SRC=%~1"
set "P_NAME=%~2"
if /I "%P_NAME:~-13%"==".example.toml" goto :eof
copy /Y "%P_SRC%" "%PROFILES_DST%\%P_NAME%" >nul
if errorlevel 1 (
    set "COPY_ERR=1"
    exit /b 1
)
set /a COPIED_PROFILES+=1
goto :eof

:done_ok
if "%NO_PAUSE%"=="0" pause
exit /b 0

:fail
if "%NO_PAUSE%"=="0" pause
exit /b 1
