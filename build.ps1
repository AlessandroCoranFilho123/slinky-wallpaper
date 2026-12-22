#requires -Version 5.1
# Builds SlinkyWallpaper.exe with MinGW-w64 gcc.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$src  = Join-Path $here 'src\clock_wallpaper.c'
$rc   = Join-Path $here 'src\app.rc'
$res  = Join-Path $env:TEMP 'slinkywallpaper-app.res'
$out  = Join-Path $here 'SlinkyWallpaper.exe'

function Find-Gcc {
    $cmd = Get-Command gcc.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $roots = @(
        "$env:LOCALAPPDATA\mingw64\bin",
        "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin",
        'C:\msys64\mingw64\bin',
        'C:\mingw64\bin'
    )
    foreach ($r in $roots) {
        $candidate = Join-Path $r 'gcc.exe'
        if (Test-Path $candidate) { return $candidate }
    }
    $winget = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Filter 'gcc.exe' -Recurse -ErrorAction SilentlyContinue |
              Select-Object -First 1
    if ($winget) { return $winget.FullName }
    throw 'gcc.exe (MinGW-w64) not found. Run .\setup.ps1 to install it (or: winget install BrechtSanders.WinLibs.POSIX.UCRT)'
}

$gcc = Find-Gcc

# Compila o ícone (src/app.rc -> app.ico) para um .res temporário.
$windres = Join-Path (Split-Path $gcc) 'windres.exe'
if (-not (Test-Path $windres)) {
    $cmd = Get-Command windres.exe -ErrorAction SilentlyContinue
    if (-not $cmd) { throw 'windres.exe not found (MinGW-w64 binutils).' }
    $windres = $cmd.Source
}
& $windres --include-dir (Join-Path $here 'assets') -i $rc -O coff -o $res
if ($LASTEXITCODE -ne 0) { throw "windres failed with exit code $LASTEXITCODE" }

$argsList = @(
    '-mwindows', '-Os', '-s', '-std=c11',
    '-DUNICODE', '-D_UNICODE',
    '-ffunction-sections', '-fdata-sections',
    '-Wl,--gc-sections', '-Wl,--nxcompat', '-Wl,--dynamicbase',
    '-static-libgcc',
    '-Wall', '-Wextra',
    '-o', $out, $src, $res,
    '-lmsimg32', '-lgdi32', '-luser32', '-lshell32', '-lkernel32'
)
& $gcc @argsList
if ($LASTEXITCODE -ne 0) { throw "gcc failed with exit code $LASTEXITCODE" }
$fi = Get-Item $out
"Built {0} ({1:N0} bytes)" -f $fi.FullName, $fi.Length
