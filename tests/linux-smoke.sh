#!/bin/sh
# Smoke tests do Slinky Wallpaper (Linux). Não precisa de servidor X:
# --dump e --render são headless (Cairo image surface + Pango/Fontconfig).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
bin=${1:-"$here/../SlinkyWallpaper"}

if [ ! -x "$bin" ]; then
  echo "Binário não encontrado/executável: $bin" >&2
  exit 1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/clock.ini" <<'EOF'
accent = #ff8000
use24h = 0
showseconds = 1
trim = 0
EOF

SLINKY_WALLPAPER_CONFIG="$tmp/clock.ini" "$bin" --dump "$tmp/dump.txt"
grep -q "accent=1.000 0.502 0.000" "$tmp/dump.txt"
grep -q "use24h=0" "$tmp/dump.txt"
grep -q "showSeconds=1" "$tmp/dump.txt"
grep -q "time=" "$tmp/dump.txt"
grep -q "date=" "$tmp/dump.txt"

SLINKY_WALLPAPER_CONFIG="$tmp/clock.ini" "$bin" --render "$tmp/frame.bmp" 320 180
[ -s "$tmp/frame.bmp" ]
[ "$(head -c 2 "$tmp/frame.bmp")" = "BM" ]
size=$(wc -c < "$tmp/frame.bmp" | tr -d ' ')
expected=$((54 + 320 * 180 * 4))
if [ "$size" -ne "$expected" ]; then
  echo "Tamanho BMP inesperado: $size (esperado $expected)" >&2
  exit 1
fi

# Segundos desligados: HH:MM (sem segundos).
cat > "$tmp/clock2.ini" <<'EOF'
accent = 0.23 0.51 0.96
use24h = 1
showseconds = 0
EOF
SLINKY_WALLPAPER_CONFIG="$tmp/clock2.ini" "$bin" --dump "$tmp/dump2.txt"
grep -q "accent=0.230 0.510 0.960" "$tmp/dump2.txt"
grep -q "use24h=1" "$tmp/dump2.txt"
grep -q "showSeconds=0" "$tmp/dump2.txt"
tr -d '\r' < "$tmp/dump2.txt" | grep -Eq "time=[0-9]{2}:[0-9]{2}$"

# --quit sem instância em execução deve retornar != 0.
if XDG_RUNTIME_DIR="$tmp" "$bin" --quit >/dev/null 2>&1; then
  echo "--quit deveria falhar sem instância rodando" >&2
  exit 1
fi

echo "Smoke tests OK"
