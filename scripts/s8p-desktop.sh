#!/bin/sh
# Launch and view a ztOS Desktop Mode session (KDE Plasma or LXQt) over USB-C.
#
#   scripts/s8p-desktop.sh [options] [[user@]host]
#
# Options:
#   --env kde|lxqt|ztmetro  Desktop environment (default: phone config, usually kde)
#   -r, --res WxH       Display resolution (e.g. 1920x1080)
#   --scale S           Display scale (e.g. 1.0, 1.25, 1.5)
#   --fps N             Frame rate cap (e.g. 30, 60)
#   --install [ENV]     Install desktop packages via polkit before starting
#   --restart           Force restarting an already-running desktop session
#   --dynamic-resize    Ask phone to resize on viewer window drag (slower)
#   -f, --fullscreen    Start viewer in fullscreen mode
#   --stop              Stop any running desktop session on the phone and exit
#   --no-viewer         Start the session on the phone and print tunnel command
#   --keep-running      Do not stop the phone desktop session when viewer exits
#   --ssh-tunnel        Force SSH tunnel instead of direct USB-C stream
#   --viewer CMD        Force a specific RDP/VNC viewer binary
#   -h, --help          Show this help and exit
#
# Defaults: user=ztos (or $ZT_USER), password=ztos (or $ZT_PW), host=172.16.42.1.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
ASKPASS="$ROOT/sdk/bin/ztos-askpass"
[ -x "$ASKPASS" ] || { echo "s8p-desktop.sh: missing askpass helper: $ASKPASS" >&2; exit 1; }

ENV_NAME=""
RES=""
SCALE=""
FPS=""
DO_INSTALL=0
INSTALL_ENV=""
DO_RESTART=0
DYNAMIC_RESIZE=0
FULLSCREEN=0
DO_STOP=0
NO_VIEWER=0
KEEP_RUNNING=0
FORCE_TUNNEL=0
VIEWER_CMD=""
TARGET=""

usage() {
	sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'
}

while [ "$#" -gt 0 ]; do
	case "$1" in
		--env)
			[ "$#" -ge 2 ] || { echo "s8p-desktop.sh: --env requires kde, lxqt, or ztmetro" >&2; exit 2; }
			ENV_NAME=$2
			shift 2
			;;
		-r|--res)
			[ "$#" -ge 2 ] || { echo "s8p-desktop.sh: $1 requires WxH" >&2; exit 2; }
			RES=$2
			shift 2
			;;
		--scale)
			[ "$#" -ge 2 ] || { echo "s8p-desktop.sh: --scale requires a number" >&2; exit 2; }
			SCALE=$2
			shift 2
			;;
		--fps)
			[ "$#" -ge 2 ] || { echo "s8p-desktop.sh: --fps requires a number" >&2; exit 2; }
			FPS=$2
			shift 2
			;;
		--install)
			DO_INSTALL=1
			if [ "$#" -ge 2 ] && { [ "$2" = "kde" ] || [ "$2" = "lxqt" ] || [ "$2" = "ztmetro" ]; }; then
				INSTALL_ENV=$2
				shift 2
			else
				shift
			fi
			;;
		--restart)
			DO_RESTART=1
			shift
			;;
		--dynamic-resize)
			DYNAMIC_RESIZE=1
			shift
			;;
		-f|--fullscreen)
			FULLSCREEN=1
			shift
			;;
		--stop)
			DO_STOP=1
			shift
			;;
		--no-viewer)
			NO_VIEWER=1
			shift
			;;
		--keep-running)
			KEEP_RUNNING=1
			shift
			;;
		--ssh-tunnel)
			FORCE_TUNNEL=1
			shift
			;;
		--viewer)
			[ "$#" -ge 2 ] || { echo "s8p-desktop.sh: --viewer requires a command" >&2; exit 2; }
			VIEWER_CMD=$2
			shift 2
			;;
		-h|--help)
			usage
			exit 0
			;;
		-*)
			echo "s8p-desktop.sh: unknown option: $1" >&2
			usage >&2
			exit 2
			;;
		*)
			if [ -n "$TARGET" ]; then
				echo "s8p-desktop.sh: unexpected argument: $1" >&2
				exit 2
			fi
			TARGET=$1
			shift
			;;
	esac
done

TARGET=${TARGET:-${PHONE:-172.16.42.1}}
case "$TARGET" in
	*@*) USER=${TARGET%%@*}; HOST=${TARGET#*@} ;;
	*)   USER=${ZT_USER:-ztos}; HOST=$TARGET ;;
esac
PW=${ZT_PW:-ztos}

ssh_run() {
	ZTOS_PASSWORD="$PW" SSH_ASKPASS="$ASKPASS" SSH_ASKPASS_REQUIRE=force DISPLAY="${DISPLAY:-:0}" \
		setsid -w ssh \
		-o StrictHostKeyChecking=no \
		-o UserKnownHostsFile=/dev/null \
		-o LogLevel=ERROR \
		-o PreferredAuthentications=password,keyboard-interactive \
		-o PubkeyAuthentication=no \
		-o ConnectTimeout=10 \
		-o NumberOfPasswordPrompts=1 \
		"$USER@$HOST" "$@"
}

if [ "$DO_STOP" -eq 1 ]; then
	ssh_run "ztos-desktop stop"
	exit 0
fi

if [ "$DO_INSTALL" -eq 1 ]; then
	TARGET_INSTALL=${INSTALL_ENV:-${ENV_NAME:-kde}}
	echo "Installing $TARGET_INSTALL on $HOST (follow progress in the Desktop app or below)..."
	ssh_run "systemctl start --no-block ztos-desktop-install@$TARGET_INSTALL.service"
	sleep 1
	last=""
	while :; do
		st=$(ssh_run "cat /run/ztos-desktop/pkg-status 2>/dev/null || echo idle")
		if [ "$st" != "$last" ]; then
			echo "  $st"
			last=$st
		fi
		case "$st" in
			"done install $TARGET_INSTALL") break ;;
			failed\ *)
				echo "s8p-desktop.sh: install failed ($st). Check /var/log/ztos-desktop-install.log on the phone." >&2
				exit 1
				;;
		esac
		sleep 1
	done
fi

USE_DIRECT=0
if [ "$FORCE_TUNNEL" -eq 0 ]; then
	case "$HOST" in
		172.16.42.*) USE_DIRECT=1 ;;
	esac
fi
if [ "$USE_DIRECT" -eq 1 ]; then
	START_ARGS="--json --bind $HOST"
else
	START_ARGS="--json --bind 127.0.0.1"
fi
[ "$DO_RESTART" -eq 0 ] && START_ARGS="$START_ARGS --reuse"
[ -n "$ENV_NAME" ] && START_ARGS="$START_ARGS --env $ENV_NAME"
if [ -n "$RES" ]; then
	W=${RES%x*}
	H=${RES#*x}
	if [ -z "$W" ] || [ -z "$H" ] || [ "$W" = "$RES" ]; then
		echo "s8p-desktop.sh: invalid --res '$RES' (expected WxH, e.g. 1920x1080)" >&2
		exit 2
	fi
	START_ARGS="$START_ARGS --width $W --height $H"
fi
[ -n "$SCALE" ] && START_ARGS="$START_ARGS --scale $SCALE"
[ -n "$FPS" ] && START_ARGS="$START_ARGS --fps $FPS"

echo "Starting Desktop Mode on $HOST..."
START_JSON=$(ssh_run "ztos-desktop start $START_ARGS" || true)
eval "$(python3 - "$START_JSON" <<'PY'
import json, shlex, sys
raw = sys.argv[1].strip()
try:
    d = json.loads(raw)
except Exception:
    print("START_OK=0")
    print(f"START_ERR={shlex.quote(raw or 'failed to start ztos-desktop')}")
    sys.exit(0)
if not d.get("running"):
    print("START_OK=0")
    print(f"START_ERR={shlex.quote(d.get('error', 'failed to start'))}")
    print(f"START_LOG={shlex.quote(d.get('log_tail', ''))}")
    sys.exit(0)
print("START_OK=1")
for k, var in (
    ("env", "DESK_ENV"),
    ("protocol", "DESK_PROTO"),
    ("codec", "DESK_CODEC"),
    ("port", "REMOTE_PORT"),
    ("bind", "DESK_BIND"),
    ("user", "RDP_USER"),
    ("password", "RDP_PW"),
    ("width", "DESK_W"),
    ("height", "DESK_H"),
):
    print(f"{var}={shlex.quote(str(d.get(k, '')))}")
PY
)"

if [ "${START_OK:-0}" != "1" ]; then
	echo "s8p-desktop.sh: $START_ERR" >&2
	[ -n "${START_LOG:-}" ] && printf '%s\n' "$START_LOG" >&2
	exit 1
fi

if [ "$NO_VIEWER" -eq 1 ]; then
	echo "Desktop running: env=$DESK_ENV protocol=$DESK_PROTO addr=${DESK_BIND:-$HOST}:$REMOTE_PORT (${DESK_W}x${DESK_H})"
	if [ "${DESK_BIND:-127.0.0.1}" = "127.0.0.1" ]; then
		echo "Forward with: ssh -N -L $REMOTE_PORT:127.0.0.1:$REMOTE_PORT $USER@$HOST"
	fi
	echo "Stop with:    scripts/s8p-desktop.sh --stop $USER@$HOST"
	exit 0
fi

TUNNEL_LOG=""
TUNNEL_PID=""

cleanup() {
	if [ -n "$TUNNEL_PID" ]; then
		kill "$TUNNEL_PID" 2>/dev/null || true
	fi
	[ -n "$TUNNEL_LOG" ] && rm -f "$TUNNEL_LOG"
	if [ "$KEEP_RUNNING" -eq 0 ]; then
		ssh_run "ztos-desktop stop" >/dev/null 2>&1 || true
	fi
}
trap cleanup EXIT INT TERM

CONNECT_HOST=""
CONNECT_PORT=""
if [ "$USE_DIRECT" -eq 1 ] && [ "${DESK_BIND:-}" = "$HOST" ] && \
   python3 -c "import socket; s=socket.create_connection(('$HOST', $REMOTE_PORT), 1.0); s.close()" 2>/dev/null; then
	CONNECT_HOST="$HOST"
	CONNECT_PORT="$REMOTE_PORT"
	echo "Connected directly over USB-C ($CONNECT_HOST:$CONNECT_PORT)"
else
	LOCAL_PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()')
	TUNNEL_LOG=$(mktemp /tmp/ztos-desktop-tunnel.XXXXXX)
	ZTOS_PASSWORD="$PW" SSH_ASKPASS="$ASKPASS" SSH_ASKPASS_REQUIRE=force DISPLAY="${DISPLAY:-:0}" \
		setsid ssh \
		-o StrictHostKeyChecking=no \
		-o UserKnownHostsFile=/dev/null \
		-o LogLevel=ERROR \
		-o PreferredAuthentications=password,keyboard-interactive \
		-o PubkeyAuthentication=no \
		-o ExitOnForwardFailure=yes \
		-o ConnectTimeout=10 \
		-o ServerAliveInterval=15 \
		-o Ciphers=aes128-gcm@openssh.com,chacha20-poly1305@openssh.com \
		-N \
		-L "127.0.0.1:$LOCAL_PORT:${DESK_BIND:-127.0.0.1}:$REMOTE_PORT" \
		"$USER@$HOST" >"$TUNNEL_LOG" 2>&1 </dev/null &
	TUNNEL_PID=$!

	i=0
	while [ "$i" -lt 60 ]; do
		if ! kill -0 "$TUNNEL_PID" 2>/dev/null; then
			echo "s8p-desktop.sh: SSH tunnel failed:" >&2
			cat "$TUNNEL_LOG" >&2 || true
			exit 1
		fi
		if python3 -c "import socket; s=socket.create_connection(('127.0.0.1', $LOCAL_PORT), 0.2); s.close()" 2>/dev/null; then
			break
		fi
		sleep 0.1
		i=$((i + 1))
	done
	CONNECT_HOST="127.0.0.1"
	CONNECT_PORT="$LOCAL_PORT"
fi

launch_rdp() {
	cmd=$1
	base=$(basename "$cmd")
	case "$base" in
		sdl-freerdp3|xfreerdp3|xfreerdp|wlfreerdp3)
			if [ "${DESK_CODEC:-progressive}" = "h264" ]; then
				GFX_ARG="/gfx:AVC420"
			else
				GFX_ARG="/gfx:progressive:on"
			fi
			if [ "$DYNAMIC_RESIZE" -eq 1 ]; then
				RESIZE_ARG="/dynamic-resolution"
			else
				RESIZE_ARG="/smart-sizing"
			fi
			FS_ARG=""
			[ "$FULLSCREEN" -eq 1 ] && FS_ARG="/f"
			"$cmd" \
				"/v:$CONNECT_HOST:$CONNECT_PORT" \
				"/u:$RDP_USER" \
				"/p:$RDP_PW" \
				"/cert:ignore" \
				"/network:lan" \
				"$GFX_ARG" \
				"/compression-level:0" \
				"$RESIZE_ARG" \
				$FS_ARG \
				"+clipboard" \
				"/size:${DESK_W}x${DESK_H}" \
				"/t:ztOS Desktop (KDE)"
			;;
		remmina)
			"$cmd" -c "rdp://$RDP_USER@$CONNECT_HOST:$CONNECT_PORT"
			;;
		krdc)
			"$cmd" "rdp://$RDP_USER@$CONNECT_HOST:$CONNECT_PORT"
			;;
		*)
			"$cmd" "$CONNECT_HOST:$CONNECT_PORT"
			;;
	esac
}

launch_vnc() {
	cmd=$1
	base=$(basename "$cmd")
	case "$base" in
		vncviewer)
			FS_ARG=""
			[ "$FULLSCREEN" -eq 1 ] && FS_ARG="-FullScreen"
			RESIZE_ARG="-RemoteResize=1"
			[ "${DESK_ENV:-}" = "ztmetro" ] && RESIZE_ARG="-RemoteResize=0"
			"$cmd" "$RESIZE_ARG" -AutoSelect=0 -FullColor=1 -PreferredEncoding Tight -CompressLevel 0 -NoJPEG $FS_ARG "$CONNECT_HOST::$CONNECT_PORT"
			;;
		wlvncc)
			"$cmd" "$CONNECT_HOST" "$CONNECT_PORT"
			;;
		gvncviewer)
			"$cmd" "$CONNECT_HOST:$CONNECT_PORT"
			;;
		remmina)
			"$cmd" -c "vnc://$CONNECT_HOST:$CONNECT_PORT"
			;;
		krdc)
			"$cmd" "vnc://$CONNECT_HOST:$CONNECT_PORT"
			;;
		*)
			"$cmd" "$CONNECT_HOST:$CONNECT_PORT"
			;;
	esac
}

if [ "$DESK_PROTO" = "rdp" ]; then
	if [ -n "$VIEWER_CMD" ]; then
		launch_rdp "$VIEWER_CMD"
		exit 0
	fi
	for cmd in sdl-freerdp3 xfreerdp3 xfreerdp wlfreerdp3 remmina krdc; do
		if command -v "$cmd" >/dev/null 2>&1; then
			launch_rdp "$cmd"
			exit 0
		fi
	done
	echo "No RDP viewer found (checked sdl-freerdp3, xfreerdp3, xfreerdp, wlfreerdp3, remmina, krdc)."
	echo "Connect to $CONNECT_HOST:$CONNECT_PORT (user=$RDP_USER), then press Enter to stop."
	IFS= read -r _ || true
else
	if [ -n "$VIEWER_CMD" ]; then
		launch_vnc "$VIEWER_CMD"
		exit 0
	fi
	for cmd in vncviewer wlvncc gvncviewer remmina krdc; do
		if command -v "$cmd" >/dev/null 2>&1; then
			launch_vnc "$cmd"
			exit 0
		fi
	done
	echo "No VNC viewer found (checked vncviewer, wlvncc, gvncviewer, remmina, krdc)."
	echo "Connect to $CONNECT_HOST:$CONNECT_PORT, then press Enter to stop."
	IFS= read -r _ || true
fi
