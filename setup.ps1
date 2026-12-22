#requires -Version 5.1
# Instala a toolchain de build (MinGW-w64 / WinLibs) em %LOCALAPPDATA%\mingw64.
# Versão fixada e verificada por SHA256: não usa winget e não exige admin.
#
#   .\setup.ps1          -> baixa e instala (se gcc já existe, não faz nada)
#   .\setup.ps1 -Force   -> reinstala por cima
param(
    [switch]$Force
)
$ErrorActionPreference = 'Stop'

$zipName = 'winlibs-x86_64-posix-seh-gcc-16.2.0-mingw-w64ucrt-14.0.0-r3.zip'
$release = '16.2.0posix-23.1.3-14.0.0-ucrt-r3'
$url     = "https://github.com/brechtsanders/winlibs_mingw/releases/download/$release/$zipName"
# Hash publicado no manifest oficial do winget (winget-pkgs) para este zip.
$sha256  = '3C69305081E4A647144339A936244FCF7D3D9E558319E1AD7BE2CD2886D4B6A1'
$dest    = Join-Path $env:LOCALAPPDATA 'mingw64'
$gcc     = Join-Path $dest 'bin\gcc.exe'
$zip     = Join-Path $env:TEMP 'winlibs-mingw64.zip'

if ((Test-Path $gcc) -and -not $Force) {
    "MinGW-w64 já instalado: $gcc"
    & $gcc --version | Select-Object -First 1
    return
}

if (-not (Test-Path $zip)) {
    "Baixando $url"
    curl.exe -L --fail --retry 3 --output $zip $url
    if ($LASTEXITCODE -ne 0) { throw "Download falhou (curl exit $LASTEXITCODE)." }
}

$actual = (Get-FileHash $zip -Algorithm SHA256).Hash
if ($actual -ne $sha256) {
    Remove-Item $zip -Force
    throw "SHA256 não confere.`n  esperado: $sha256`n  obtido:   $actual`nO zip foi descartado; nada foi instalado."
}
"Zip verificado (SHA256 OK)."

$tmp = Join-Path $env:TEMP 'winlibs-extract'
Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Path $tmp | Out-Null
if (Get-Command tar.exe -ErrorAction SilentlyContinue) {
    tar.exe -xf $zip -C $tmp
    if ($LASTEXITCODE -ne 0) { throw "tar falhou (exit $LASTEXITCODE)." }
} else {
    Expand-Archive -Path $zip -DestinationPath $tmp
}
$src = Join-Path $tmp 'mingw64'
if (-not (Test-Path (Join-Path $src 'bin\gcc.exe'))) { throw 'mingw64\bin\gcc.exe não encontrado no zip.' }

if (Test-Path $dest) { Remove-Item $dest -Recurse -Force }
New-Item -ItemType Directory -Path $dest -Force | Out-Null
Copy-Item (Join-Path $src '*') $dest -Recurse -Force
Remove-Item $tmp -Recurse -Force

& $gcc --version | Select-Object -First 1
"MinGW-w64 instalado em: $dest"
"Rode .\build.ps1 para compilar."
