#!/bin/sh
# Instala o Slinky Wallpaper (edição Linux) para o usuário atual:
# binário em ~/.local/bin, config em ~/.config/slinky-wallpaper/clock.ini,
# atalho + autostart em ~/.config/autostart/slinky-wallpaper.desktop.
#
#   ./install.sh             -> instala, registra autostart e inicia
#   ./install.sh --no-start  -> instala e registra, sem iniciar agora
set -eu

NO_START=0
for arg in "$@"; do
  case "$arg" in
    --no-start) NO_START=1 ;;
    -h|--help)
      echo "Uso: $0 [--no-start]"
      exit 0
      ;;
    *) echo "Argumento desconhecido: $arg" >&2; exit 2 ;;
  esac
done

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
src_exe="$here/SlinkyWallpaper"
if [ ! -x "$src_exe" ]; then
  echo "SlinkyWallpaper não encontrado. Rode 'make' primeiro." >&2
  exit 1
fi

BIN_DIR="${XDG_BIN_HOME:-$HOME/.local/bin}"
DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}"
CONF_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/slinky-wallpaper"
AUTOSTART_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/autostart"
ICON_DIR="$DATA_DIR/icons/hicolor/scalable/apps"
APPS_DIR="$DATA_DIR/applications"

installed="$BIN_DIR/SlinkyWallpaper"
installed_conf="$CONF_DIR/clock.ini"

# Encerra a instância em execução (se existir) antes de substituir o binário.
if [ -x "$installed" ]; then
  "$installed" --quit >/dev/null 2>&1 || true
elif [ -x "$src_exe" ]; then
  "$src_exe" --quit >/dev/null 2>&1 || true
fi

mkdir -p "$BIN_DIR" "$CONF_DIR" "$AUTOSTART_DIR" "$ICON_DIR" "$APPS_DIR"
cp "$src_exe" "$installed"
chmod 0755 "$installed"

# Não sobrescreve uma configuração já editada.
if [ -f "$here/clock.ini" ] && [ ! -f "$installed_conf" ]; then
  cp "$here/clock.ini" "$installed_conf"
fi

if [ -f "$here/assets/logo.svg" ]; then
  cp "$here/assets/logo.svg" "$ICON_DIR/slinky-wallpaper.svg"
fi

# Quote para desktop entry (Exec aceita aspas duplas).
exec_line=$installed
case "$exec_line" in
  *" "*) exec_line="\"$installed\"" ;;
esac

desktop_tmp="$APPS_DIR/slinky-wallpaper.desktop"
cat > "$desktop_tmp" <<EOF
[Desktop Entry]
Type=Application
Name=Slinky Wallpaper
Comment=Hora e data no desktop
Exec=$exec_line
Icon=slinky-wallpaper
Terminal=false
Categories=Utility;
StartupNotify=false
X-GNOME-Autostart-enabled=true
EOF
chmod 0644 "$desktop_tmp"

# Autostart: cópia do mesmo .desktop.
cp "$desktop_tmp" "$AUTOSTART_DIR/slinky-wallpaper.desktop"
chmod 0644 "$AUTOSTART_DIR/slinky-wallpaper.desktop"

echo "Instalado em: $installed"
echo "Configuração: $installed_conf"
echo "Autostart: $AUTOSTART_DIR/slinky-wallpaper.desktop"

if [ "$NO_START" -eq 0 ]; then
  if [ -n "${DISPLAY:-}" ] || [ -n "${WAYLAND_DISPLAY:-}" ]; then
    "$installed" >/dev/null 2>&1 &
    app_pid=$!
    sleep 1
    if kill -0 "$app_pid" 2>/dev/null; then
      echo "Slinky Wallpaper iniciado (PID $app_pid)."
    else
      echo "AVISO: processo não subiu (verifique DISPLAY e dependências)."
    fi
  else
    echo "Sem sessão gráfica (DISPLAY/WAYLAND_DISPLAY vazios); não iniciado."
  fi
fi
