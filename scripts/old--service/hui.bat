@echo off
setlocal enabledelayedexpansion
chcp 65001 >nul

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"

set "DEST=%ROOT%\NON-REQ-IMGS"
set "MANIFEST=%DEST%\manifest.txt"

if not exist "%DEST%" mkdir "%DEST%"

> "%MANIFEST%" echo # Manifest: source ^| destination
>>"%MANIFEST%" echo # Generated: %DATE% %TIME%
>>"%MANIFEST%" echo # Root: %ROOT%
>>"%MANIFEST%" echo.

set /a COUNT=0
set /a SKIPPED=0

for /r "%ROOT%" %%F in (*.ico *.bmp) do (
    set "SRC=%%~fF"
    set "REL=!SRC:%ROOT%\=!"

    echo !REL! | findstr /i /b "NON-REQ-IMGS\\" >nul
    if errorlevel 1 (
        set "DST=%DEST%\!REL!"
        for %%D in ("!DST!") do set "DSTDIR=%%~dpD"
        if not exist "!DSTDIR!" mkdir "!DSTDIR!"

        copy /y "!SRC!" "!DST!" >nul
        if not errorlevel 1 (
            >>"%MANIFEST%" echo !SRC!^|!DST!
            set /a COUNT+=1
        ) else (
            >>"%MANIFEST%" echo # FAILED: !SRC!
        )
    ) else (
        set /a SKIPPED+=1
    )
)

echo.
echo done.
echo copy %COUNT%
echo skip %SKIPPED%

endlocal
pause