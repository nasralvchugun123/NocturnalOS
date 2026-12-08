@echo off
setlocal
title NocturnalOS - USB xHCI Test

set "QEMU=C:\Program Files\qemu\qemu-system-x86_64.exe"
set "ISO=bootcd.iso"
set "OVMF_CODE=C:\Program Files\qemu\share\edk2-x86_64-code.fd"

if not exist "%QEMU%" (
    echo [ERROR] QEMU not found: "%QEMU%"
    pause
    exit /b 1
)

if not exist "%ISO%" (
    echo [ERROR] ISO not found: "%ISO%"
    pause
    exit /b 1
)

if not exist "%OVMF_CODE%" (
    echo [ERROR] OVMF firmware not found: "%OVMF_CODE%"
    pause
    exit /b 1
)

set "CDBOOT=0"
set "NVMEBOOT=1"
if /i "%~1"=="disk" set "CDBOOT=1"
if /i "%~1"=="disk" set "NVMEBOOT=0"

set "ACCEL=-accel whpx -cpu qemu64,-svm"
if /i "%~1"=="tcg" set "ACCEL=-accel tcg,thread=multi -cpu max"
if /i "%~2"=="tcg" set "ACCEL=-accel tcg,thread=multi -cpu max"

"%QEMU%" ^
    -machine q35 ^
    %ACCEL% ^
    -smp 2 ^
    -m 4096 ^
    -drive if=pflash,format=raw,readonly=on,file="%OVMF_CODE%" ^
    -drive file="%ISO%",media=cdrom,if=none,id=cd0 ^
    -device ide-cd,drive=cd0,bootindex=%CDBOOT% ^
    -serial stdio ^
    -monitor none ^
    -no-reboot ^
    -device qemu-xhci,id=xhci ^
    -device usb-kbd,bus=xhci.0 ^
    -device usb-mouse,bus=xhci.0 

echo.
echo QEMU exited with code %errorlevel%.
pause