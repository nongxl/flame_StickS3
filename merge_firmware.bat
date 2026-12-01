@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

echo ========================================================
echo   Flame StickS3 (ESP32-S3) M5Burner Firmware Merger
echo ========================================================

set "ENV_NAME=m5stack-sticks3"
set "BUILD_DIR=.pio\build\%ENV_NAME%"
set "OUT_BIN=%~1"
if "%OUT_BIN%"=="" set "OUT_BIN=flame-factory.bin"

set "BOOTLOADER=%BUILD_DIR%\bootloader.bin"
set "PARTITIONS=%BUILD_DIR%\partitions.bin"
set "FIRMWARE=%BUILD_DIR%\firmware.bin"
set "BOOT_APP0=%USERPROFILE%\.platformio\packages\framework-arduinoespressif32\tools\partitions\boot_app0.bin"

if not exist "%BOOT_APP0%" (
    for /r "%USERPROFILE%\.platformio\packages" %%F in (boot_app0.bin) do (
        if exist "%%F" (
            set "BOOT_APP0=%%F"
            goto found_boot_app0
        )
    )
)
:found_boot_app0

set "MISSING=0"
if not exist "%BOOTLOADER%" (
    echo [ERROR] Missing file: %BOOTLOADER%
    set "MISSING=1"
)
if not exist "%PARTITIONS%" (
    echo [ERROR] Missing file: %PARTITIONS%
    set "MISSING=1"
)
if not exist "%BOOT_APP0%" (
    echo [ERROR] Missing file: %BOOT_APP0%
    set "MISSING=1"
)
if not exist "%FIRMWARE%" (
    echo [ERROR] Missing file: %FIRMWARE%
    set "MISSING=1"
)
if "%MISSING%"=="1" (
    echo.
    echo Please build the project in PlatformIO first, then run this script again.
    exit /b 1
)

set "ESPTOOL_CMD="
where esptool >nul 2>nul
if %errorlevel%==0 (
    set "ESPTOOL_CMD=esptool"
    goto found_esptool
)
if exist "%USERPROFILE%\.platformio\penv\Scripts\esptool.exe" (
    set "ESPTOOL_CMD="%USERPROFILE%\.platformio\penv\Scripts\esptool.exe""
    goto found_esptool
)
if exist "%USERPROFILE%\.platformio\penv\Scripts\python.exe" if exist "%USERPROFILE%\.platformio\packages\tool-esptoolpy\esptool.py" (
    set "ESPTOOL_CMD="%USERPROFILE%\.platformio\penv\Scripts\python.exe" "%USERPROFILE%\.platformio\packages\tool-esptoolpy\esptool.py""
    goto found_esptool
)
python -m esptool version >nul 2>nul
if %errorlevel%==0 (
    set "ESPTOOL_CMD=python -m esptool"
    goto found_esptool
)

echo [ERROR] esptool not found. Please install PlatformIO or run: pip install esptool
exit /b 1

:found_esptool
echo [INFO] Tool   : %ESPTOOL_CMD%
echo [INFO] Output : %OUT_BIN%
echo [INFO] Layout : 0x0000 bootloader / 0x8000 partitions / 0xE000 boot_app0 / 0x10000 firmware
echo.

%ESPTOOL_CMD% --chip esp32s3 merge-bin ^
    -o "%OUT_BIN%" ^
    --flash-mode dio ^
    --flash-freq 80m ^
    --flash-size 8MB ^
    0x0000 "%BOOTLOADER%" ^
    0x8000 "%PARTITIONS%" ^
    0xe000 "%BOOT_APP0%" ^
    0x10000 "%FIRMWARE%"

if errorlevel 1 (
    echo.
    echo [FAILED] Firmware merge failed. Check esptool output above.
    exit /b 1
)

for %%A in ("%OUT_BIN%") do set "BIN_SIZE=%%~zA"
echo.
echo ========================================================
echo   [SUCCESS] Created: %OUT_BIN% (!BIN_SIZE! bytes)
echo   M5Burner Flash Offset: 0x0000
echo ========================================================
endlocal
exit /b 0
