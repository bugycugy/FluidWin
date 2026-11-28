# Compila sia FluidWin.exe (copia di laboratorio) sia LaboratorioVetro.exe (banco di prova autonomo).
param([string]$msys = 'C:\msys64')
$bin = Join-Path $msys 'ucrt64\bin'
if (-not (Test-Path "$bin\g++.exe")) { Write-Error "g++ non trovato in ${bin}"; exit 1 }
$env:Path = "$bin;$env:Path"
Set-Location $PSScriptRoot
& "$bin\windres.exe" icona.rc -O coff -o icona.o
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& "$bin\g++.exe" -O2 -std=gnu++20 -Wall -Wextra -municode -mwindows laboratorio_vetro.cpp icona.o -o LaboratorioVetro.exe `
    -ld3d11 -ldxgi -ld3dcompiler -ld2d1 -ldwrite -ldwmapi -lwindowscodecs -lshcore -luser32 -lgdi32 -lole32 -luuid -static
if ($LASTEXITCODE) { exit $LASTEXITCODE }
"LaboratorioVetro.exe pronto"
