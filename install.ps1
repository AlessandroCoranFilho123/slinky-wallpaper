#requires -Version 5.1
# Instala/ativa o horizon-clock como wallpaper e (opcionalmente) desativa o
# autostart do frame-rust, que passaria a concorrer com ele.
#
#   .\install.ps1                 -> registra autostart e inicia o relógio
#   .\install.ps1 -DisableFrameRust -> também remove o autostart do frame-rust
#   .\install.ps1 -NoStart        -> só registra, não inicia agora
param(
    [switch]$DisableFrameRust,
    [switch]$NoStart
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$exe  = Join-Path $here 'horizon-clock.exe'
if (-not (Test-Path $exe)) { throw "horizon-clock.exe não encontrado. Rode .\build.ps1 primeiro." }

$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
New-ItemProperty $run -Name 'horizon-clock' -Value ('"' + $exe + '"') -PropertyType String -Force | Out-Null
"Autostart registrado: horizon-clock -> $exe"

if ($DisableFrameRust) {
    $cfg = "$env:APPDATA\frame-rust\settings.json"
    if (Test-Path $cfg) {
        $json = Get-Content $cfg -Raw | ConvertFrom-Json
        if ($json.start_with_windows) {
            $json.start_with_windows = $false
            $json | ConvertTo-Json -Depth 12 | Set-Content $cfg -Encoding UTF8
            "frame-rust: start_with_windows = false"
        }
    }
    if ((Get-ItemProperty $run -ErrorAction SilentlyContinue).'frame-rust') {
        Remove-ItemProperty $run -Name 'frame-rust'
        "frame-rust: entrada de autostart removida (HKCU\...\Run)"
    }
    $approved = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'
    if ((Get-ItemProperty $approved -Name 'frame-rust' -ErrorAction SilentlyContinue)) {
        Remove-ItemProperty $approved -Name 'frame-rust'
    }
}

if (-not $NoStart) {
    if (Get-Process horizon-clock -ErrorAction SilentlyContinue) {
        & $exe --quit | Out-Null
        Start-Sleep -Milliseconds 600
    }
    Start-Process -FilePath $exe
    Start-Sleep -Seconds 1
    $p = Get-Process horizon-clock -ErrorAction SilentlyContinue
    if ($p) { "horizon-clock em execução (PID $($p.Id))" } else { "AVISO: processo não subiu" }
}
