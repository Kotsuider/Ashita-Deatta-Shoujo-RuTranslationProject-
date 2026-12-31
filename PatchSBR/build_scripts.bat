@echo off
setlocal
cd /d "%~dp0"

set "MD_DIR=MD_TR"
if not exist "%MD_DIR%" (
    if exist "..\MD_TR" (
        set "MD_DIR=..\MD_TR"
    )
)

if not exist "%MD_DIR%" (
    echo [ERROR] MD_TR folder not found!
    if "%~1"=="" pause
    exit /b 1
)

if not exist "textdata_txt" (
    echo [ERROR] textdata_txt folder not found! Unpack scripts first.
    if "%~1"=="" pause
    exit /b 1
)

echo === [1/3] Importing translations: %MD_DIR% + textdata_txt -^> textdata_translated ===
python -X utf8 mts_md_tool.py insert "%MD_DIR%" textdata_txt textdata_translated --mode asita
if errorlevel 1 (
    echo [ERROR] Markdown translation import failed!
    if "%~1"=="" pause
    exit /b 1
)

echo.
echo === [2/3] Converting scripts: textdata_translated -^> textdata_rebuilt (CP932 CRLF) ===
python -X utf8 mts_md_tool.py compile textdata_translated textdata_rebuilt --encoding cp932 --raw-dir textdata_unpacked
if errorlevel 1 (
    echo [ERROR] Script compile failed!
    if "%~1"=="" pause
    exit /b 1
)

echo.
echo === [3/3] Packing scripts + graphics -^> ..\update.pak ===
echo [NOTE] asita.exe itself only reads data.pak (update.pak requires a loader hook or merge into data.pak).
python -X utf8 pack_update_pak.py pack textdata_rebuilt ..\update.pak --merge ..\patch_graphics
if errorlevel 1 (
    echo [ERROR] Failed to pack ..\update.pak!
    if "%~1"=="" pause
    exit /b 1
)

echo.
chcp 65001 >nul
call "%~dp0..\Обновить_Манифест.bat"
if errorlevel 1 exit /b 1
echo === Build complete! ..\update.pak is ready ===
if "%~1"=="" pause
exit /b 0
