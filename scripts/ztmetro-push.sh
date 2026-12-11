#!/bin/bash
# Copy ztmetro/ to the phone, build it there, and install it.
#
#   scripts/ztmetro-push.sh [--shell-only] [--start]
#
# --shell-only builds and installs only the ztmetro compositor binary.
# --start      also restarts/switches the session to ztmetro.
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
# over USB by default; over Wi-Fi: PHONE=192.168.8.102 HOST=192.168.8.100 scripts/ztmetro-push.sh
USER=${ZT_USER:-ztos}
PW=${ZT_PW:-ztos}
PHONE=${PHONE:-172.16.42.1}
HOST=${HOST:-172.16.42.2}
PORT=${PORT:-5581}

SHELL_ONLY=0
START=0
for arg in "$@"; do
	case "$arg" in
		--shell-only) SHELL_ONLY=1 ;;
		--start)      START=1 ;;
		-h|--help)    sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
		*)            echo "usage: scripts/ztmetro-push.sh [--shell-only] [--start]" >&2; exit 2 ;;
	esac
done

if [ "$SHELL_ONLY" -eq 1 ]; then
	BUILD_TARGET=ztmetro
	INSTALL_CMD="echo '$PW' | sudo -S install -Dm755 /home/$USER/ztmetro/ztmetro /usr/local/bin/ztmetro"
else
	BUILD_TARGET=""
	INSTALL_CMD="echo '$PW' | sudo -S make -s -C /home/$USER/ztmetro install"
fi

tar cf "$ROOT/build/ztm.tar" -C "$ROOT/ztmetro" --exclude=ref .
timeout 25 socat -u "OPEN:$ROOT/build/ztm.tar" "TCP-LISTEN:$PORT,bind=$HOST,reuseaddr" &
SOCAT_PID=$!
trap 'kill "$SOCAT_PID" 2>/dev/null || true' EXIT
sleep 1

timeout 240 "$ROOT/scripts/ssh-pw.py" "$USER" "$PW" "$PHONE" \
	"mkdir -p ~/ztmetro && cd ~/ztmetro && cat < /dev/tcp/$HOST/$PORT | tar xf - 2>/dev/null && \
	if ! make $BUILD_TARGET >/tmp/ztm-build.log 2>&1; then tail -n 40 /tmp/ztm-build.log >&2; exit 1; fi; \
	grep -E 'error|warning: |Error' /tmp/ztm-build.log | head -40 || true; ls -l ztmetro"
wait "$SOCAT_PID" || true

timeout 60 "$ROOT/scripts/ssh-pw.py" "$USER" "$PW" "$PHONE" \
	"$INSTALL_CMD && ls -l /usr/local/bin/ztmetro" | tail -1

if [ "$START" -eq 1 ]; then
	timeout 40 "$ROOT/scripts/ssh-pw.py" "$USER" "$PW" "$PHONE" \
		"echo '$PW' | sudo -S zboot-session ztmetro | tail -1"
fi
