#!/bin/sh
# Save what the Galaxy S8/S8+'s display shows right now as a PNG.
#
#   scripts/s8p-grab.sh [output.png] [host_or_user@host, default ztos@172.16.42.1]
#
# Saves to ~/Pictures/ztos-YYYYMMDD-HHMMSS.png by default when output.png is omitted.
# Captures via grim on ztMETRO's Wayland display (base64-encoded so ssh-pw.py's
# PTY does not corrupt PNG bytes), falling back to ffmpeg kmsgrab on card1.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEFAULT_DIR="${HOME}/Pictures"
[ -d "$DEFAULT_DIR" ] || DEFAULT_DIR="$HOME"
OUT=${1:-"$DEFAULT_DIR/ztos-$(date +%Y%m%d-%H%M%S).png"}
mkdir -p "$(dirname "$OUT")"
TARGET=${2:-172.16.42.1}
case "$TARGET" in
	*@*) USER=${TARGET%%@*}; HOST=${TARGET#*@} ;;
	*)   USER=${ZT_USER:-ztos}; HOST=$TARGET ;;
esac
PW=${ZT_PW:-ztos}

python3 "$ROOT/scripts/ssh-pw.py" "$USER" "$PW" "$HOST" '
	set -e
	if command -v grim >/dev/null 2>&1 && [ -S /run/user/1000/wayland-0 ]; then
		WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/run/user/1000 grim - | base64 -w0
	else
		echo "'"$PW"'" | sudo -S ffmpeg -hide_banner -loglevel error -y -device /dev/dri/card1 -f kmsgrab -i - \
			-frames:v 1 -vf "hwdownload,format=bgr0" -f image2 -c:v png - | base64 -w0
	fi
	echo ""
' | tr -d '\r\n' | base64 -d > "$OUT"
echo "$OUT"
