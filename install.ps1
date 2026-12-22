#requires -Version 5.1
# Instala o Horizon Clock em %LOCALAPPDATA%\SlinkyWallpaper, registra o
# autostart no Windows e inicia o wallpaper.
#
#   .\install.ps1          -> instala, registra autostart e inicia
#   .\install.ps1 -NoStart -> instala e registra, sem iniciar agora
param(
    [switch]$NoStart
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$exe  = Join-Path $here 'horizon-clock.exe'
if (-not (Test-Path $exe)) { throw "horizon-clock.exe não encontrado. Rode .\build.ps1 primeiro." }

$installDir   = Join-Path $env:LOCALAPPDATA 'SlinkyWallpaper'
$installedExe = Join-Path $installDir 'horizon-clock.exe'
$installedIni = Join-Path $installDir 'clock.ini'

# Encerra a instância atual antes de substituir o executável.
if (Get-Process horizon-clock -ErrorAction SilentlyContinue) {
    & $exe --quit | Out-Null
    Start-Sleep -Milliseconds 800
    if (Get-Process horizon-clock -ErrorAction SilentlyContinue) {
        Stop-Process -Name horizon-clock -Force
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

$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
New-ItemProperty $run -Name 'horizon-clock' -Value ('"' + $installedExe + '"') -PropertyType String -Force | Out-Null
"Autostart registrado: horizon-clock -> $installedExe"

if (-not $NoStart) {
    Start-Process -FilePath $installedExe -WorkingDirectory $installDir
    Start-Sleep -Seconds 1
    $p = Get-Process horizon-clock -ErrorAction SilentlyContinue
    if ($p) { "horizon-clock em execução (PID $($p.Id))" } else { "AVISO: processo não subiu" }
}
