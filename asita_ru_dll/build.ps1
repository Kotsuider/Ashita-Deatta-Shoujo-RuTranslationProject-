$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $env:PATH = 'C:\msys64\mingw32\bin;' + $env:PATH
    & g++.exe -O2 -Wall -Wextra -Wno-cast-function-type -shared -s `
        -finput-charset=UTF-8 -fexec-charset=UTF-8 `
        -static-libgcc -static-libstdc++ `
        -o ..\asita_ru.dll asita_ru.cpp `
        '-Wl,--whole-archive' 'C:\msys64\mingw32\lib\libwinpthread.a' '-Wl,--no-whole-archive' `
        -lgdi32 -luser32 -lcomctl32
    if ($LASTEXITCODE) { throw 'DLL compilation failed' }
    & (Join-Path $PSScriptRoot '..\Обновить_Манифест.bat')
    if ($LASTEXITCODE -ne 0) { throw 'Manifest generation failed' }
    Write-Host "[OK] Built $((Resolve-Path ..\asita_ru.dll).Path)"
} finally { Pop-Location }
