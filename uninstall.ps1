#requires -Version 5.1
# Remove o autostart e encerra o Slinky Wallpaper.
#
#   .\uninstall.ps1              -> remove autostart e encerra
#   .\uninstall.ps1 -RemoveFiles -> também apaga %LOCALAPPDATA%\SlinkyWallpaper
param(
    [switch]$RemoveFiles
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$installDir   = Join-Path $env:LOCALAPPDATA 'SlinkyWallpaper'
$installedExe = Join-Path $installDir 'SlinkyWallpaper.exe'
$run          = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$approved     = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'

# Remove o autostart atual e o do nome antigo (horizon-clock), se existirem.
foreach ($name in @('SlinkyWallpaper', 'horizon-clock')) {
    foreach ($key in @($run, $approved)) {
        if ($null -ne (Get-ItemProperty -Path $key -Name $name -ErrorAction SilentlyContinue)) {
            Remove-ItemProperty -Path $key -Name $name
            "Autostart removido: $name"
        }
    }
}

$quitExe = if (Test-Path $installedExe) { $installedExe } else { Join-Path $here 'SlinkyWallpaper.exe' }
$any = $false
foreach ($proc in @('SlinkyWallpaper', 'horizon-clock')) {
    if (-not (Get-Process $proc -ErrorAction SilentlyContinue)) { continue }
    $any = $true
    if ($proc -eq 'SlinkyWallpaper' -and (Test-Path $quitExe)) {
        & $quitExe --quit | Out-Null
        Start-Sleep -Milliseconds 500
    }
    if (Get-Process $proc -ErrorAction SilentlyContinue) {
        Stop-Process -Name $proc -Force
        "Processo $proc encerrado à força."
    } else {
        "Processo $proc encerrado."
    }
}
if (-not $any) { "Processo não está em execução." }

if ($RemoveFiles) {
    if (Test-Path $installDir) {
        Remove-Item $installDir -Recurse -Force
        "Arquivos removidos: $installDir"
    }
} elseif (Test-Path $installDir) {
    "Arquivos mantidos em $installDir (use -RemoveFiles para apagar)."
}
