@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem ============================================================
rem  ESP32 MultiDrop - build + flash
rem  Usage:
rem    flash.bat            build, wait for BOOT/download port, flash
rem    flash.bat COM7       build, flash on COM7
rem ============================================================

rem Alternate launchers pass their PlatformIO environment as argument 2.
set "FLASH_ENV=esp32-s3-geek-airdrop"
if /i "%~2"=="esp32-s3-geek" set "FLASH_ENV=esp32-s3-geek"
if /i "%~2"=="esp32-s3-geek-wifi-only" set "FLASH_ENV=esp32-s3-geek-wifi-only"
if /i "%~2"=="esp32-s3-geek-usb-network" set "FLASH_ENV=esp32-s3-geek-usb-network"
if /i "%~2"=="esp32-s3-geek-airdrop" set "FLASH_ENV=esp32-s3-geek-airdrop"

rem --- locate PlatformIO ---
rem Prefer the standalone PlatformIO install: the pio from a conda/PATH
rem environment can have a broken SCons (No module named SCons.Tool.FortranCommon).
set "PIO="
if /i "%FLASH_ENV%"=="esp32-s3-geek-airdrop" if exist "%USERPROFILE%\.platformio\airdrop-penv\Scripts\pio.exe" (
    set "PIO=%USERPROFILE%\.platformio\airdrop-penv\Scripts\pio.exe"
    set "PLATFORMIO_CORE_DIR=%USERPROFILE%\.platformio\airdrop-core"
    set "PLATFORMIO_BUILD_DIR=%~dp0.pio\airdrop-build"
)
if not defined PIO if exist "%USERPROFILE%\.platformio\penv\Scripts\pio.exe" (
    set "PIO=%USERPROFILE%\.platformio\penv\Scripts\pio.exe"
) else (
    where pio >nul 2>nul
    if not errorlevel 1 set "PIO=pio"
)
if not defined PIO (
    echo [ERROR] PlatformIO not found. Install it or add pio to PATH.
    exit /b 1
)

echo ============================================
echo  ESP32 MultiDrop  -  build + flash
echo ============================================
echo.

echo [1/2] Building %FLASH_ENV%...
"%PIO%" run -e "%FLASH_ENV%"
if errorlevel 1 (
    echo.
    echo [ERROR] Build failed.
    exit /b 1
)

rem --- port: explicit argument, or auto-detect the ROM download port ---
rem Detect the ROM USB Serial/JTAG port, including composite Windows drivers.
set "PORT="
if not "%~1"=="" set "PORT=%~1"
if defined PORT goto flash

echo.
echo [2/2] Waiting for the ESP32 download port...
echo       Unplug the board, hold BOOT, plug it back in, then release BOOT.
echo       (Ctrl+C to abort)
echo.

:wait
for /f "usebackq delims=" %%P in (`powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\find-download-port.ps1"`) do set "PORT=%%P"
if defined PORT goto flash
timeout /t 1 /nobreak >nul
goto wait

:flash
echo.
echo       Flashing on %PORT% ...
"%PIO%" run -e "%FLASH_ENV%" -t upload --upload-port "%PORT%"
if errorlevel 1 (
    echo.
    echo [ERROR] Upload failed. Make sure the board is in download mode
    echo         ^(unplug, hold BOOT, plug back in, release BOOT^).
    exit /b 1
)

echo.
echo [OK] Firmware flashed.
echo      Release BOOT, unplug and replug normally to start the app.
echo.
echo      Serial log:  "%PIO%" device monitor --baud 115200
exit /b 0
