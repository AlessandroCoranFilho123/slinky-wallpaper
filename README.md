# SlinkyWallpaper

![Logo do SlinkyWallpaper](assets/logo.svg)

Wallpapers nativos, leves e sem navegador para o desktop do Windows.

O primeiro wallpaper do projeto é o **Horizon Clock** - uma releitura nativa do
relógio "Minimalist Glass Clock" (`reference/index.html`): hora, data e um glow
radial suave, desenhados com Win32/GDI e encaixados atrás dos ícones do desktop.

## Horizon Clock

![não há imagem versionada: gere com `.\horizon-clock.exe --render out.bmp 1600 900`]

- Hora: `Segoe UI Light`, `clamp(64px, 11vw, 148px)`, letter-spacing 0.06em, `#f8fafc`.
- Data: `clamp(14px, 1.6vw, 22px)`, letter-spacing 0.24em, maiúsculas,
  `rgba(226,232,240,.68)` composto sobre o fundo, data longa localizada
  (pt-BR: `SEGUNDA-FEIRA, 21 DE DEZEMBRO`).
- Glow: círculo 54vmax (`border-radius: 50%`), `radial-gradient` até o canto,
  `blur(90px)`, `opacity: .22`, desenhado em resolução nativa.
- Fundo: `#090d14`.

## Como funciona

- Janela por monitor, reparentada no `WorkerW` irmão atrás do `SHELLDLL_DefView`
  (Windows 10/11 clássico) ou no `Progman` atrás do `SHELLDLL_DefView`
  (Windows 11 24H2+, "Raised Desktop"), com `WS_CHILD`, sem ativação e
  mouse-transparente.
- Um timer acorda na virada exata do minuto (ou do segundo, com
  `showseconds = 1`); só repinta quando o texto exibido muda.
- Glow em scanlines de resolução real: tabela radial de 1 byte por pixel de raio
  (~1 KB) + um buffer de uma linha. Nada de bitmap full-screen.
- DPI por monitor, re-embed automático em reinício do Explorer
  (`TaskbarCreated`), troca de resolução/DPI, mudança de fuso e retomada de
  suspensão.
- Prioridade `BELOW_NORMAL` + EcoQoS + trim do working set após cada pintura.

## Resultados medidos

Máquina de teste: Windows 10 Pro 19045, Ryzen 7 5700X, 2 monitores
(1600x900 + 1366x768).

| Métrica | Valor |
|---|---|
| Processos | 1 |
| CPU em regime | 0,03-0,05 s por minuto -> < 0,1% de um núcleo (2 medições: 0,045% e 0,072%) |
| Working set | ~0,2-1,3 MB conforme páginas residentes (após trim: ~220 KB) |
| Working set privado | ~100 KB |
| Commit privado | ~1,7 MB |
| Executável | ~41 KB |

Medido com `Get-Process CPU/WorkingSet64` e
`Win32_PerfFormattedData_PerfProc_Process`. O commit privado é maior que o
working set porque inclui páginas não residentes; o uso real de RAM é o working
set.

Para comparação, o mesmo wallpaper rodando via frame-rust + WebView2 usava
~180 MB em 6 processos de navegador, além do app.

## Build

Requer MinGW-w64 (ex.: `winget install BrechtSanders.WinLibs.POSIX.UCRT`).

```powershell
.\build.ps1
```

Gera `horizon-clock.exe` na raiz do projeto.

## Instalar / desinstalar

```powershell
.\install.ps1     # copia para %LOCALAPPDATA%\SlinkyWallpaper, registra autostart e inicia
.\uninstall.ps1   # remove autostart e encerra
```

O `install.ps1` também desativa o autostart do frame-rust (entrada em
`HKCU\...\Run` e `start_with_windows` em `%APPDATA%\frame-rust\settings.json`),
para os dois wallpapers não disputarem o mesmo espaço no logon.

Depois de instalado, o projeto pode ser movido ou apagado: o Windows inicia o
`horizon-clock.exe` a partir de `%LOCALAPPDATA%\SlinkyWallpaper`. Para
atualizar, rode `build.ps1` e `install.ps1` de novo. O `clock.ini` já existente
na pasta instalada é preservado; apague-o antes de reinstalar se quiser voltar
ao padrão.

O `uninstall.ps1` mantém os arquivos instalados por padrão. Use
`.\uninstall.ps1 -RemoveFiles` para apagar também `%LOCALAPPDATA%\SlinkyWallpaper`.

## Configuração (`clock.ini`)

Mesmas propriedades do `reference/project.json`:

```ini
accent = 0.23 0.51 0.96   ; "r g b" 0..1 ou #rrggbb (schemecolor)
use24h = 1               ; 0 = 12h com AM/PM
showseconds = 0          ; 1 = HH:MM:SS
trim = 1                 ; trim do working set após cada pintura
```

## Diagnóstico

```powershell
.\horizon-clock.exe --dump "$env:TEMP\clock.txt"          # texto e data formatados
.\horizon-clock.exe --render "$env:TEMP\c.bmp" 1600 900   # frame do wallpaper
.\horizon-clock.exe --debug-dup-monitors                  # simula um 2o monitor
.\horizon-clock.exe --log "$env:TEMP\clock.log"           # log de ticks/pintura
.\horizon-clock.exe --quit                               # encerra a instância
```

## Estrutura

```
assets/logo.svg         logo do projeto
src/clock_wallpaper.c   aplicativo completo (Win32/GDI)
clock.ini               configuração do wallpaper
build.ps1               compila com MinGW-w64
install.ps1             instala em %LOCALAPPDATA%, autostart + início
uninstall.ps1           remove autostart + encerra
reference/              cópia local do wallpaper original (HTML/CSS/JS), não versionada
```

## Limitações

- Só Windows (Win32).
- Um processo por sessão; uma janela por monitor (até 8).
- Se outro wallpaper/player (ex.: frame-rust) for aberto por cima, ele cobre
  este.
- `reference/` fica fora do git (conteúdo de terceiros usado só para comparação).
