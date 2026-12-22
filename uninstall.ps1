#requires -Version 5.1
# Remove o autostart e para o horizon-clock. O frame-rust não é tocado aqui;
# para voltar a usá-lo, reative o autostart pela interface dele (Settings).
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$exe  = Join-Path $here 'horizon-clock.exe'

$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
if ((Get-ItemProperty $run -ErrorAction SilentlyContinue).'horizon-clock') {
    Remove-ItemProperty $run -Name 'horizon-clock'
    "Autostart removido (HKCU\...\Run\horizon-clock)"
}
if (Test-Path $exe) {
    & $exe --quit | Out-Null
    Start-Sleep -Milliseconds 500
}
if (Get-Process horizon-clock -ErrorAction SilentlyContinue) {
    Stop-Process -Name horizon-clock -Force
    "Processo encerrado à força."
} else {
    "Processo não está em execução."
}
