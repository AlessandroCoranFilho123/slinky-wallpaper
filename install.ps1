#requires -Version 5.1
# Instala o Slinky Wallpaper em %LOCALAPPDATA%\SlinkyWallpaper, registra o
# autostart no Windows e inicia o wallpaper.
#
#   .\install.ps1          -> instala, registra autostart e inicia
#   .\install.ps1 -NoStart -> instala e registra, sem iniciar agora
param(
    [switch]$NoStart
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$exe  = Join-Path $here 'SlinkyWallpaper.exe'
if (-not (Test-Path $exe)) { throw "SlinkyWallpaper.exe não encontrado. Rode .\build.ps1 primeiro." }

$installDir   = Join-Path $env:LOCALAPPDATA 'SlinkyWallpaper'
$installedExe = Join-Path $installDir 'SlinkyWallpaper.exe'
$installedIni = Join-Path $installDir 'clock.ini'
$run          = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$approved     = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'

# Migração do nome antigo (horizon-clock): processo, autostart e executável.
if (Get-Process horizon-clock -ErrorAction SilentlyContinue) {
    Stop-Process -Name horizon-clock -Force
    Start-Sleep -Milliseconds 300
}
foreach ($key in @($run, $approved)) {
    if ($null -ne (Get-ItemProperty -Path $key -Name 'horizon-clock' -ErrorAction SilentlyContinue)) {
        Remove-ItemProperty -Path $key -Name 'horizon-clock'
    }
}
$legacyExe = Join-Path $installDir 'horizon-clock.exe'
if (Test-Path $legacyExe) { Remove-Item $legacyExe -Force }

# Encerra a instância atual antes de substituir o executável.
if (Get-Process SlinkyWallpaper -ErrorAction SilentlyContinue) {
    & $exe --quit | Out-Null
    Start-Sleep -Milliseconds 800
    if (Get-Process SlinkyWallpaper -ErrorAction SilentlyContinue) {
        Stop-Process -Name SlinkyWallpaper -Force
        Start-Sleep -Milliseconds 300
    }
}

New-Item -ItemType Directory -Path $installDir -Force | Out-Null
Copy-Item $exe $installedExe -Force
$sourceIni = Join-Path $here 'clock.ini'
# Não sobrescreve uma configuração já editada na pasta instalada.
if ((Test-Path $sourceIni) -and -not (Test-Path $installedIni)) {
    Copy-Item $sourceIni $installedIni
}
"Instalado em: $installDir"

New-ItemProperty $run -Name 'SlinkyWallpaper' -Value ('"' + $installedExe + '"') -PropertyType String -Force | Out-Null
"Autostart registrado: SlinkyWallpaper -> $installedExe"

if (-not $NoStart) {
    Start-Process -FilePath $installedExe -WorkingDirectory $installDir
    Start-Sleep -Seconds 1
    $p = Get-Process SlinkyWallpaper -ErrorAction SilentlyContinue
    if ($p) { "SlinkyWallpaper em execução (PID $($p.Id))" } else { "AVISO: processo não subiu" }
}
