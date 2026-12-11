#!/bin/sh
# Mirror and control a ztOS phone's screen on this machine (scrcpy-like).
#
#   scripts/s8p-mirror.sh [options] [[user@]host]
#
# Options:
#   -m, --max-size N  Max stream dimension in px (default: 960; native mode)
#   -q, --quality N   JPEG quality 20..95 (default: 80; native mode)
#   --max-fps N       Frame rate cap (default: 60 native, 30 --vnc)
#   --view-only       Disable remote mouse/keyboard input
#   --vnc             Use wayvnc + VNC viewer instead of native ztscrcpy
#   --port PORT       TCP port for --vnc mode (default: 5900)
#   --no-viewer       In --vnc mode, start wayvnc and leave it running
#   --install         In --vnc mode, install wayvnc via pacman first
#   -h, --help        Show this help and exit
#
# Defaults: user=ztos (or $ZT_USER), password=ztos (or $ZT_PW), host=172.16.42.1.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
MAX_SIZE=960
QUALITY=80
FPS=""
PORT=5900
VIEW_ONLY=0
NO_VIEWER=0
INSTALL=0
USE_VNC=0
TARGET=""

usage() {
	sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		-m|--max-size)
			[ "$#" -ge 2 ] || { echo "s8p-mirror.sh: $1 requires an argument" >&2; exit 2; }
			MAX_SIZE=$2
			shift 2
			;;
		-q|--quality)
			[ "$#" -ge 2 ] || { echo "s8p-mirror.sh: $1 requires an argument" >&2; exit 2; }
			QUALITY=$2
			shift 2
			;;
		--port)
			[ "$#" -ge 2 ] || { echo "s8p-mirror.sh: --port requires an argument" >&2; exit 2; }
			PORT=$2
			shift 2
			;;
		--max-fps)
			[ "$#" -ge 2 ] || { echo "s8p-mirror.sh: --max-fps requires an argument" >&2; exit 2; }
			FPS=$2
			shift 2
			;;
		--view-only)
			VIEW_ONLY=1
			shift
			;;
		--vnc)
			USE_VNC=1
			shift
			;;
		--no-viewer)
			NO_VIEWER=1
			shift
			;;
		--install)
			INSTALL=1
			shift
			;;
		-h|--help)
			usage
			exit 0
			;;
		-*)
			echo "s8p-mirror.sh: unknown option: $1" >&2
			usage >&2
			exit 2
			;;
		*)
			if [ -n "$TARGET" ]; then
				echo "s8p-mirror.sh: unexpected argument: $1" >&2
				exit 2
			fi
			TARGET=$1
			shift
			;;
	esac
done

TARGET=${TARGET:-172.16.42.1}

if [ "$USE_VNC" -eq 0 ]; then
	FPS=${FPS:-60}
	set -- -m "$MAX_SIZE" -q "$QUALITY" --max-fps "$FPS"
	[ "$VIEW_ONLY" -eq 1 ] && set -- "$@" --view-only
	exec python3 "$ROOT/scripts/ztscrcpy.py" "$@" "$TARGET"
fi

FPS=${FPS:-30}
case "$TARGET" in
	*@*) USER=${TARGET%%@*}; HOST=${TARGET#*@} ;;
	*)   USER=${ZT_USER:-ztos}; HOST=$TARGET ;;
esac
PW=${ZT_PW:-ztos}

case "$HOST" in
	[0-9]*.[0-9]*.[0-9]*.[0-9]*) BIND=$HOST ;;
	*) BIND=0.0.0.0 ;;
esac

EXTRA_ARGS=""
if [ "$VIEW_ONLY" -eq 1 ]; then
	EXTRA_ARGS="--disable-input"
fi

# Start wayvnc detached on the phone so ssh-pw.py (120s timeout) returns at once.
python3 "$ROOT/scripts/ssh-pw.py" "$USER" "$PW" "$HOST" '
	set -eu
	if ! command -v wayvnc >/dev/null 2>&1; then
		if [ "'"$INSTALL"'" -eq 1 ]; then
			if ! echo "'"$PW"'" | sudo -S pacman -S --needed --noconfirm wayvnc; then
				echo "pacman failed. Over USB without Wi-Fi, start scripts/pacman-proxy.py on the host and set http_proxy." >&2
				exit 1
			fi
		else
			echo "wayvnc is not installed on the phone." >&2
			echo "Run: scripts/s8p-mirror.sh --vnc --install (or on the phone: sudo pacman -S wayvnc)" >&2
			echo "Over USB without Wi-Fi, run scripts/pacman-proxy.py on the host first." >&2
			exit 1
		fi
	fi

	RT=""
	for d in "/run/user/$(id -u)" "/run/user/1000"; do
		if [ -S "$d/wayland-0" ]; then
			RT=$d
			break
		fi
	done
	if [ -z "$RT" ]; then
		echo "No Wayland display found at /run/user/$(id -u)/wayland-0 or /run/user/1000/wayland-0" >&2
		exit 1
	fi

	if [ -p "$RT/ztmetro.ctl" ]; then
		printf "screen on\n" > "$RT/ztmetro.ctl" || true
	fi

	if [ -f /tmp/ztos-wayvnc.pid ]; then
		old=$(cat /tmp/ztos-wayvnc.pid 2>/dev/null || true)
		[ -n "$old" ] && kill "$old" 2>/dev/null || true
		rm -f /tmp/ztos-wayvnc.pid
	fi

	WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR="$RT" \
		nohup wayvnc --max-fps="'"$FPS"'" '"$EXTRA_ARGS"' "'"$BIND"'" "'"$PORT"'" \
		>/tmp/ztos-wayvnc.log 2>&1 </dev/null &
	pid=$!
	echo "$pid" > /tmp/ztos-wayvnc.pid

	i=0
	while [ "$i" -lt 30 ]; do
		if ! kill -0 "$pid" 2>/dev/null; then
			echo "wayvnc exited early:" >&2
			cat /tmp/ztos-wayvnc.log >&2 || true
			rm -f /tmp/ztos-wayvnc.pid
			exit 1
		fi
		if command -v ss >/dev/null 2>&1; then
			if ss -ltn 2>/dev/null | grep -q ":'"$PORT"' "; then
				break
			fi
		elif [ "$i" -ge 5 ]; then
			break
		fi
		sleep 0.1
		i=$((i + 1))
	done
'

if [ "$NO_VIEWER" -eq 1 ]; then
	echo "wayvnc running on $HOST:$PORT (pid in /tmp/ztos-wayvnc.pid on phone)."
	echo "Stop it with: scripts/ssh-pw.py $USER '***' $HOST 'kill \$(cat /tmp/ztos-wayvnc.pid) && rm -f /tmp/ztos-wayvnc.pid'"
	exit 0
fi

cleanup() {
	python3 "$ROOT/scripts/ssh-pw.py" "$USER" "$PW" "$HOST" \
		'if [ -f /tmp/ztos-wayvnc.pid ]; then kill "$(cat /tmp/ztos-wayvnc.pid)" 2>/dev/null || true; rm -f /tmp/ztos-wayvnc.pid; fi' \
		>/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

launch_viewer() {
	viewer=$1
	base=$(basename "$viewer")
	case "$base" in
		vncviewer)
			if [ "$VIEW_ONLY" -eq 1 ]; then
				"$viewer" -RemoteResize=0 -ViewOnly "$HOST::$PORT"
			else
				"$viewer" -RemoteResize=0 "$HOST::$PORT"
			fi
			;;
		wlvncc)
			"$viewer" "$HOST" "$PORT"
			;;
		gvncviewer)
			"$viewer" "$HOST:$PORT"
			;;
		remmina)
			"$viewer" -c "vnc://$HOST:$PORT"
			;;
		krdc)
			"$viewer" "vnc://$HOST:$PORT"
			;;
		*)
			"$viewer" "$HOST:$PORT"
			;;
	esac
}

if [ -n "${VNCVIEWER:-}" ]; then
	launch_viewer "$VNCVIEWER"
	exit 0
fi

for cmd in vncviewer wlvncc gvncviewer remmina krdc; do
	if command -v "$cmd" >/dev/null 2>&1; then
		launch_viewer "$cmd"
		exit 0
	fi
done

echo "No VNC viewer found (checked vncviewer, wlvncc, gvncviewer, remmina, krdc)."
echo "wayvnc is listening on $HOST:$PORT — connect with any VNC viewer, then press Enter (or Ctrl-C) to stop."
IFS= read -r _ || true
