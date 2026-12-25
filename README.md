# Slinky Wallpaper

Wallpapers nativos, leves e sem navegador para o desktop do Windows e do Linux (X11/XWayland).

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

## Edições e releases

O mesmo repositório entrega duas versões do app, com o mesmo visual e o mesmo
`clock.ini`:

- **Windows (`SlinkyWallpaper-Windows-x64.zip`)**: Win32/GDI nativo em C,
  compilado com MinGW-w64 (`src/clock_wallpaper.c`).
- **Linux (`SlinkyWallpaper-Linux-x64.tar.gz`)**: X11/XWayland nativo em C com
  Cairo + Pango (`src/clock_wallpaper_linux.c`), dependências do sistema
  mínimas (libX11, libXext, libXrandr, Cairo, Pango).

Cada tag `v*` dispara `.github/workflows/release.yml`, que compila e testa as
duas edições e anexa os dois artefatos na release do GitHub.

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

## Build (Windows)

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

## Build (Linux)

Requer `gcc`/`clang`, `make`, `pkg-config` e os headers de desenvolvimento:

- Debian/Ubuntu: `sudo apt install build-essential pkg-config libx11-dev libxext-dev libxrandr-dev libcairo2-dev libpango1.0-dev fonts-dejavu-core`
- Fedora: `sudo dnf install gcc make pkgconf-pkg-config libX11-devel libXext-devel libXrandr-devel cairo-devel pango-devel dejavu-sans-fonts`
- Arch: `sudo pacman -S base-devel pkgconf libx11 libxext libxrandr cairo pango ttf-dejavu`

```sh
git clone https://github.com/AlessandroCoranFilho123/slinky-wallpaper.git
cd slinky-wallpaper
make
make test        # testes headless de config, --dump e --render (sem X)
./SlinkyWallpaper
```

Gera o binário `SlinkyWallpaper` na raiz. No Linux o app usa uma janela
`_NET_WM_WINDOW_TYPE_DESKTOP` (EWMH) com forma de entrada vazia (cliques passam
direto para o desktop) e acompanha monitores via XRandR.

## Instalar / desinstalar

### Windows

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

### Linux

```sh
./install.sh              # instala em ~/.local/bin, copia config/ícone/autostart e inicia
./install.sh --no-start   # instala e registra autostart sem iniciar agora
./uninstall.sh            # remove autostart/atalho/ícone e encerra
./uninstall.sh --remove-files  # também apaga binário e ~/.config/slinky-wallpaper
```

Caminhos XDG usados no Linux:

- binário: `~/.local/bin/SlinkyWallpaper`
- configuração: `~/.config/slinky-wallpaper/clock.ini` (lida na inicialização;
  `$SLINKY_WALLPAPER_CONFIG` sobrescreve o caminho)
- autostart: `~/.config/autostart/slinky-wallpaper.desktop`
- atalho/ícone: `~/.local/share/applications/slinky-wallpaper.desktop` e
  `~/.local/share/icons/hicolor/scalable/apps/slinky-wallpaper.svg`

Se o `clock.ini` não existir nos caminhos acima, o app usa o `clock.ini` ao lado
do executável (útil ao rodar direto do repositório). As chaves são as mesmas do
Windows; `trim` é aceita por paridade e ignorada no Linux (o kernel gerencia
páginas). A chave opcional `font` permite escolher a família de fonte.

## Configuração (`clock.ini`)

```ini
accent = 0.23 0.51 0.96   ; "r g b" 0..1 ou #rrggbb
use24h = 1               ; 0 = 12h com AM/PM
showseconds = 0          ; 1 = HH:MM:SS
trim = 1                 ; trim do working set após cada pintura
```

## Diagnóstico

### Windows

```powershell
.\SlinkyWallpaper.exe --dump "$env:TEMP\clock.txt"          # texto e data formatados
.\SlinkyWallpaper.exe --render "$env:TEMP\c.bmp" 1600 900   # frame do wallpaper
.\SlinkyWallpaper.exe --debug-dup-monitors                  # simula um 2o monitor
.\SlinkyWallpaper.exe --log "$env:TEMP\clock.log"           # log de ticks/pintura
.\SlinkyWallpaper.exe --quit                               # encerra a instância
```

### Linux

```sh
./SlinkyWallpaper --dump /tmp/clock.txt          # texto e data formatados (headless)
./SlinkyWallpaper --render /tmp/c.bmp 1600 900   # frame do wallpaper (headless)
./SlinkyWallpaper --debug-dup-monitors           # simula um 2o monitor
./SlinkyWallpaper --log /tmp/clock.log           # log de ticks/pintura
./SlinkyWallpaper --quit                         # encerra a instância (SIGTERM via pid)
./SlinkyWallpaper --log /tmp/clock.log &         # rodar em primeiro plano com log
```

No Linux, `SLINKY_WALLPAPER_DPI` (ex.: `144`) força a escala quando o
`Xft.dpi` não está disponível (por exemplo em ambientes Wayland/XWayland
fracionários). `localedef`/idioma do sistema (`LANG=pt_BR.UTF-8`) define o
formato da data; a fonte segue `Segoe UI` → `Inter` → `Noto Sans` →
`DejaVu Sans` → demais fontes disponíveis.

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
src/clock_wallpaper_linux.c  app da edição Linux (X11/XWayland, Cairo/Pango)
Makefile                build Linux (gcc/clang + pkg-config)
install.sh              instala no Linux (XDG: ~/.local/bin, ~/.config, autostart)
uninstall.sh            desinstala no Linux (--remove-files apaga tudo)
tests/linux-smoke.sh    testes headless da edição Linux
.github/workflows/      CI (Linux + Windows) e release com dois artefatos
install.ps1             instala em %LOCALAPPDATA%, autostart + início
uninstall.ps1           remove autostart + encerra
LICENSE                 licença MIT
```

## Limitações

- **Windows**: Win32/GDI, um processo por sessão; uma janela por monitor
  (até 8); se outro wallpaper ou player for aberto por cima, ele cobre este.
- **Linux**: sessões com servidor X11. Em sessões Wayland o app roda via
  **XWayland** (padrão na maioria das distros), mas o suporte a janelas de
  desktop atrás dos ícones varia por compositor: funciona melhor em X11 e
  KDE/XFCE/MATE/Cinnamon; GNOME Wayland/Shell pode não manter a janela atrás
  dos ícones. Não há suporte nativo a Wayland puro (wlr-layer-shell) nesta
  versão.
- A fonte `Segoe UI` é proprietária do Windows; no Linux o app usa a primeira
  fonte livre disponível da lista, então o desenho não é pixel-idêntico ao
  Windows.
- As métricas de CPU/RAM da tabela acima foram medidas no Windows; no Linux o
  consumo ainda precisa ser remedido em cada ambiente.

## Licença

MIT - veja [LICENSE](LICENSE).
