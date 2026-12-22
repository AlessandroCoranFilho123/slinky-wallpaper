# Slinky Wallpaper

Wallpapers nativos, leves e sem navegador para o desktop do Windows.

<p align="center">
  <a href="https://slinky-wallpaper-site.vercel.app/"><img src="https://img.shields.io/badge/SITE-4f7dff?style=for-the-badge&amp;labelColor=090d14" alt="Site do Slinky Wallpaper"></a>
</p>

## O relógio Horizon Clock

![Horizon Clock no segundo monitor, sem apps abertos](assets/screenshot.png)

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
| CPU em regime | 0,03-0,05 s por minuto -> < 0,1% de um núcleo |
| Working set | ~0,2-1,3 MB conforme páginas residentes (após trim: ~220 KB) |
| Working set privado | ~100 KB |
| Commit privado | ~1,7 MB |
| Executável | ~64 KB (com ícone embutido) |

Medido com `Get-Process CPU/WorkingSet64` e
`Win32_PerfFormattedData_PerfProc_Process`. O commit privado é maior que o
working set porque inclui páginas não residentes; o uso real de RAM é o working
set. Consumo de energia não foi medido.

## Build

Requer MinGW-w64. O `setup.ps1` baixa a versão fixada do WinLibs em
`%LOCALAPPDATA%\mingw64`, com verificação SHA256 — sem winget e sem admin:

```powershell
git clone https://github.com/AlessandroCoranFilho123/slinky-wallpaper.git
cd slinky-wallpaper
.\setup.ps1
.\build.ps1
```

O `setup.ps1` valida o zip por SHA256, extrai para uma pasta temporária e só
substitui a instalação após conferir `gcc.exe` e `windres.exe`. Se a extração
falhar (antivírus ou espaço em disco), apague `%TEMP%\winlibs-mingw64.zip` e
rode de novo.

Gera `SlinkyWallpaper.exe` na raiz do projeto, com o ícone de `assets/app.ico`
embutido via `windres` (`src/app.rc`).

## Instalar / desinstalar

```powershell
.\install.ps1     # copia para %LOCALAPPDATA%\SlinkyWallpaper, registra autostart e inicia
.\uninstall.ps1   # remove autostart e encerra
```

Depois de instalado, o projeto pode ser movido ou apagado: o Windows inicia o
`SlinkyWallpaper.exe` a partir de `%LOCALAPPDATA%\SlinkyWallpaper`. Para
atualizar, rode `build.ps1` e `install.ps1` de novo. O `clock.ini` já existente
na pasta instalada é preservado; apague-o antes de reinstalar se quiser voltar
ao padrão.

O `uninstall.ps1` mantém os arquivos instalados por padrão. Use
`.\uninstall.ps1 -RemoveFiles` para apagar também `%LOCALAPPDATA%\SlinkyWallpaper`.

## Configuração (`clock.ini`)

```ini
accent = 0.23 0.51 0.96   ; "r g b" 0..1 ou #rrggbb
use24h = 1               ; 0 = 12h com AM/PM
showseconds = 0          ; 1 = HH:MM:SS
trim = 1                 ; trim do working set após cada pintura
```

## Diagnóstico

```powershell
.\SlinkyWallpaper.exe --dump "$env:TEMP\clock.txt"          # texto e data formatados
.\SlinkyWallpaper.exe --render "$env:TEMP\c.bmp" 1600 900   # frame do wallpaper
.\SlinkyWallpaper.exe --debug-dup-monitors                  # simula um 2o monitor
.\SlinkyWallpaper.exe --log "$env:TEMP\clock.log"           # log de ticks/pintura
.\SlinkyWallpaper.exe --quit                               # encerra a instância
```

## Estrutura

```
assets/app.ico          ícone embutido no executável
assets/logo.svg         logo do projeto
assets/logo-monochrome.svg  relógio monocromático (currentColor)
assets/social-preview.png  imagem social 1280x640 (OG e preview do GitHub)
assets/screenshot.png   Horizon Clock no segundo monitor
src/app.rc              recurso do ícone
src/clock_wallpaper.c   aplicativo completo (Win32/GDI)
clock.ini               configuração do wallpaper
setup.ps1               baixa/instala MinGW-w64 em %LOCALAPPDATA% (SHA256)
build.ps1               compila com MinGW-w64
site/                   landing page do projeto (Slinky Wallpaper)
install.ps1             instala em %LOCALAPPDATA%, autostart + início
uninstall.ps1           remove autostart + encerra
LICENSE                 licença MIT
```

## Limitações

- Só Windows (Win32).
- Um processo por sessão; uma janela por monitor (até 8).
- Se outro wallpaper ou player for aberto por cima, ele cobre este.

## Licença

MIT - veja [LICENSE](LICENSE).
