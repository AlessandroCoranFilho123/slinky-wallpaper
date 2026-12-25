#!/bin/sh
# Remove autostart, atalho e encerra o Slinky Wallpaper (edição Linux).
#
#   ./uninstall.sh                 -> remove autostart/atalho e encerra
#   ./uninstall.sh --remove-files  -> também apaga binário, ícone e config
set -eu

REMOVE_FILES=0
for arg in "$@"; do
  case "$arg" in
    --remove-files|-RemoveFiles) REMOVE_FILES=1 ;;
    -h|--help)
      echo "Uso: $0 [--remove-files]"
      exit 0
      ;;
    *) echo "Argumento desconhecido: $arg" >&2; exit 2 ;;
  esac
done

BIN_DIR="${XDG_BIN_HOME:-$HOME/.local/bin}"
DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}"
CONF_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/slinky-wallpaper"
AUTOSTART_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/autostart"

installed="$BIN_DIR/SlinkyWallpaper"

# Encerra a instância em execução.
if [ -x "$installed" ]; then
  "$installed" --quit >/dev/null 2>&1 || true
fi
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ -x "$here/SlinkyWallpaper" ]; then
  "$here/SlinkyWallpaper" --quit >/dev/null 2>&1 || true
fi

rm -f "$AUTOSTART_DIR/slinky-wallpaper.desktop"
rm -f "$DATA_DIR/applications/slinky-wallpaper.desktop"
rm -f "$DATA_DIR/icons/hicolor/scalable/apps/slinky-wallpaper.svg"

if [ "$REMOVE_FILES" -eq 1 ]; then
  rm -f "$installed"
  rm -rf "$CONF_DIR"
  echo "Arquivos removidos: $installed e $CONF_DIR"
else
  [ -f "$installed" ] && echo "Binário mantido em $installed (use --remove-files para apagar)."
  [ -d "$CONF_DIR" ] && echo "Configuração mantida em $CONF_DIR."
fi

echo "Desinstalação concluída."
