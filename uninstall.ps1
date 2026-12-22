#requires -Version 5.1
# Remove o autostart e encerra o horizon-clock. O frame-rust não é tocado aqui;
# para voltar a usá-lo, reative o autostart pela interface dele (Settings).
#
#   .\uninstall.ps1              -> remove autostart e encerra
#   .\uninstall.ps1 -RemoveFiles -> também apaga %LOCALAPPDATA%\SlinkyWallpaper
param(
    [switch]$RemoveFiles
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$installDir   = Join-Path $env:LOCALAPPDATA 'SlinkyWallpaper'
$installedExe = Join-Path $installDir 'horizon-clock.exe'
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'

if ($null -ne (Get-ItemProperty -Path $run -Name 'horizon-clock' -ErrorAction SilentlyContinue)) {
    Remove-ItemProperty -Path $run -Name 'horizon-clock'
    "Autostart removido (HKCU\...\Run\horizon-clock)"
}
$approved = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'
if ($null -ne (Get-ItemProperty -Path $approved -Name 'horizon-clock' -ErrorAction SilentlyContinue)) {
    Remove-ItemProperty -Path $approved -Name 'horizon-clock'
}

$quitExe = if (Test-Path $installedExe) { $installedExe } else { Join-Path $here 'horizon-clock.exe' }
if (Get-Process horizon-clock -ErrorAction SilentlyContinue) {
    if (Test-Path $quitExe) {
        & $quitExe --quit | Out-Null
        Start-Sleep -Milliseconds 500
    }
    if (Get-Process horizon-clock -ErrorAction SilentlyContinue) {
        Stop-Process -Name horizon-clock -Force
        "Processo encerrado à força."
    } else {
        "Processo encerrado."
    }
} else {
    "Processo não está em execução."
}

if ($RemoveFiles) {
    if (Test-Path $installDir) {
        Remove-Item $installDir -Recurse -Force
        "Arquivos removidos: $installDir"
    }
} elseif (Test-Path $installDir) {
    "Arquivos mantidos em $installDir (use -RemoveFiles para apagar)."
}
