@echo off
setlocal EnableExtensions DisableDelayedExpansion

set "NO_PAUSE=0"
for %%A in (%*) do (
    if /I "%%~A"=="--no-pause" set "NO_PAUSE=1"
)

set "INSTALL_DIR=%LOCALAPPDATA%\RedRT"
set "REG_KEY=HKCU\SOFTWARE\Khronos\Vulkan\ImplicitLayers"
set "MANIFEST_TARGET=%INSTALL_DIR%\VK_LAYER_REDRT_unlock.json"
set "HAD_ERROR=0"

echo [RedRT] Uninstalling user-level Vulkan implicit layer...

if not "%LOCALAPPDATA%"=="" (
    reg.exe delete "%REG_KEY%" /v "%MANIFEST_TARGET%" /f /reg:64 >nul 2>&1
)

for /f "delims=" %%L in ('reg.exe query "%REG_KEY%" /reg:64 2^>nul ^| findstr /I /L "VK_LAYER_REDRT_unlock.json"') do (
    call :remove_stale_reg_entry "VK_LAYER_REDRT_unlock.json" "%%L"
)
for /f "delims=" %%L in ('reg.exe query "%REG_KEY%" /reg:64 2^>nul ^| findstr /I /L "VK_LAYER_RDNA4_rt_unlock.json"') do (
    call :remove_stale_reg_entry "VK_LAYER_RDNA4_rt_unlock.json" "%%L"
)

if not "%LOCALAPPDATA%"=="" (
    if exist "%INSTALL_DIR%" (
        for %%F in (redrt_layer.dll redrt_dx12_probe.asi VK_LAYER_REDRT_unlock.json LICENSE NOTICE compat.json redrt_triage.py) do (
            if exist "%INSTALL_DIR%\%%F" del /q "%INSTALL_DIR%\%%F"
            if exist "%INSTALL_DIR%\%%F" (
                echo [WARN] Could not remove "%INSTALL_DIR%\%%F".
                set "HAD_ERROR=1"
            )
        )
        echo   Preserved profiles, diagnostic configuration, and logs in %INSTALL_DIR%.
    ) else (
        echo   Directory not present: %INSTALL_DIR%
    )
)

reg.exe query "%REG_KEY%" /reg:64 2>nul | findstr /I /L /C:"VK_LAYER_REDRT_unlock.json" /C:"VK_LAYER_RDNA4_rt_unlock.json" >nul
if not errorlevel 1 (
    echo [ERROR] A RedRT registry entry still remains in %REG_KEY%.
    set "HAD_ERROR=1"
)

if "%HAD_ERROR%"=="1" (
    echo [ERROR] Uninstall completed with warnings or errors.
    if "%NO_PAUSE%"=="0" pause
    exit /b 1
)

echo.
echo [OK] RedRT uninstalled cleanly from %REG_KEY%.
if "%NO_PAUSE%"=="0" pause
exit /b 0

:remove_stale_reg_entry
set "TARGET_JSON=%~1"
set "RAW_LINE=%~2"
for /f "tokens=* delims= " %%T in ("%RAW_LINE%") do set "TRIMMED=%%T"
setlocal EnableDelayedExpansion
call set "SUFFIX=%%TRIMMED:*!TARGET_JSON!=%%"
if "!SUFFIX!"=="!TRIMMED!" (
    endlocal
    goto :eof
)
if "!SUFFIX!"=="" (
    set "VAL_NAME=!TRIMMED!"
) else (
    echo(!SUFFIX!| findstr /R /C:"^ *REG_" >nul
    if errorlevel 1 (
        endlocal
        goto :eof
    )
    call set "VAL_NAME=%%TRIMMED:!SUFFIX!=%%"
)
echo   Removing registry entry: !VAL_NAME!
reg.exe delete "%REG_KEY%" /v "!VAL_NAME!" /f /reg:64 >nul 2>&1
endlocal
goto :eof
