@echo off
setlocal
cd /d "%~dp0"

set "GFX_DIR=%~1"
if "%GFX_DIR%"=="" (
    if exist "..\patch_graphics" (
        set "GFX_DIR=..\patch_graphics"
    ) else if exist "patch_graphics" (
        set "GFX_DIR=patch_graphics"
    ) else (
        echo [ERROR] Put edited PNG/graphics files into ..\patch_graphics ^(preserving paths from data.pak^)
        echo         or pass a folder path: build_graphics.bat ^<folder^>
        pause
        exit /b 1
    )
)

echo === Packing scripts + graphics -^> ..\update.pak ===
if exist "textdata_rebuilt" (
    python -X utf8 pack_update_pak.py pack textdata_rebuilt ..\update.pak --merge "%GFX_DIR%"
) else (
    python -X utf8 pack_update_pak.py pack "%GFX_DIR%" ..\update.pak
)
if errorlevel 1 (
    echo [ERROR] Failed to pack ..\update.pak!
    if "%~1"=="" pause
    exit /b 1
)

chcp 65001 >nul
call "%~dp0..\Обновить_Манифест.bat"
if errorlevel 1 exit /b 1
echo === Done! ..\update.pak is ready ===
if "%~1"=="" pause
exit /b 0
