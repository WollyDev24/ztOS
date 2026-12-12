#!/usr/bin/env bash
# Screen and visible-window freeze policy for the Waydroid payload.
set -euo pipefail
. /usr/lib/ztos/user.sh
config=$ZTOS_HOME/.config/ztos/android.conf
keep_awake=
if [[ -r $config ]]; then
	keep_awake=$(sed -n 's/^[[:space:]]*keep_awake[[:space:]]*=[[:space:]]*//p' "$config" | tail -n 1)
fi
keep_awake_active() {
	[[ -n $keep_awake ]] || return 1
	python3 - "$keep_awake" "$ZTOS_HOME" <<'PY'
import json, pathlib, sys
packages = {item.strip() for item in sys.argv[1].split(',') if item.strip()}
try:
    apps = json.loads(pathlib.Path(sys.argv[2], '.local/share/ztos/android/applications.json').read_text())
except (OSError, ValueError):
    sys.exit(1)
sys.exit(0 if any(apps.get(package+'@waydroid', apps.get(package, {})).get('runtime', 'atl') == 'waydroid' for package in packages) else 1)
PY
}
launch_in_progress() {
	local marker=${XDG_RUNTIME_DIR:-$ZTOS_RUNTIME_DIR}/ztos-waydroid-launching pid=
	if [[ -r $marker ]]; then
		read -r pid < "$marker" || true
		if [[ $pid =~ ^[0-9]+$ ]] && kill -0 "$pid" 2>/dev/null; then return 0; fi
		rm -f "$marker"
	fi
	return 1
}
# zrn-pushd thaws Android to hand an app a push message, and holds off the
# freeze until the app has fetched it (the file holds the epoch it ends at);
# it runs `sync` itself when the hold is over.
push_hold_active() {
	local hold=$runtime/ztos-waydroid-push-hold until=
	[[ -r $hold ]] || return 1
	read -r until < "$hold" || true
	if [[ $until =~ ^[0-9]+$ ]] && (( until > $(date +%s) )); then return 0; fi
	rm -f "$hold"
	return 1
}
waydroid_running() {
	[[ -e /sys/fs/cgroup/lxc.payload.waydroid/cgroup.freeze ]]
}
runtime=${XDG_RUNTIME_DIR:-$ZTOS_RUNTIME_DIR}
policy="$runtime/ztos-waydroid-power-state"
last_active="$runtime/ztos-waydroid-last-active"
idle_halt_sec=45
if [[ -r $config ]]; then
	cfg_halt=$(sed -n 's/^[[:space:]]*idle_halt_sec[[:space:]]*=[[:space:]]*//p' "$config" | tail -n 1)
	if [[ $cfg_halt =~ ^[0-9]+$ ]]; then idle_halt_sec=$cfg_halt; fi
fi
case ${1:-} in
    active|idle|screen-off)
        printf '%s\n' "$1" > "$policy.$$"
        mv -f "$policy.$$" "$policy"
        if [[ $1 == active ]] || [[ ! -e $last_active ]]; then
            date +%s > "$last_active"
        fi
        ;;
    sync)
        [[ -r $policy ]] || exit 0
        if [[ $(cat "$policy" 2>/dev/null) == active ]] || [[ ! -e $last_active ]]; then
            date +%s > "$last_active"
        fi
        ;;
    screen-on) exit 0 ;;
    cleanup)
        (( idle_halt_sec > 0 )) || exit 0
        systemctl is-active --quiet waydroid-container.service || exit 0
        launch_in_progress && { date +%s > "$last_active"; exit 0; }
        push_hold_active && { date +%s > "$last_active"; exit 0; }
        keep_awake_active && exit 0
        state=$(cat "$policy" 2>/dev/null || echo idle)
        if [[ $state == active ]]; then
            date +%s > "$last_active"
            exit 0
        fi
        now=$(date +%s)
        last=$(cat "$last_active" 2>/dev/null || echo "$now")
        if ! [[ $last =~ ^[0-9]+$ ]]; then last=$now; fi
        if (( now - last >= idle_halt_sec )); then
            echo "ztos-waydroid-power: halting idle Waydroid after $((now - last))s"
            XDG_RUNTIME_DIR=$ZTOS_RUNTIME_DIR systemctl --user -M "$ZTOS_USER@" stop ztos-waydroid-session.service 2>/dev/null || true
            systemctl stop waydroid-container.service 2>/dev/null || true
            rm -f "$last_active"
        fi
        exit 0
        ;;
    *) exit 2 ;;
esac
# One finite worker at a time; stale children read current compositor policy.
exec 8>"$runtime/ztos-waydroid-power.lock"
flock -w 30 8
for ((pass=0; pass<3; pass++)); do
    state=$(cat "$policy")
    case $state in
        # Android's display is on while one of its windows is in front, and
        # asleep otherwise, before any freeze: a hidden app is stopped, not
        # left resumed (see ztos-waydroid-recover display).
        active)
            sudo -n /usr/local/libexec/ztos-waydroid-recover unfreeze
            sudo -n /usr/local/libexec/ztos-waydroid-recover display on
            ;;
        idle)
            waydroid_running || exit 0
            launch_in_progress && exit 0
            sudo -n /usr/local/libexec/ztos-waydroid-recover display off
            push_hold_active && exit 0
            if ! keep_awake_active; then sudo -n /usr/local/libexec/ztos-waydroid-recover freeze; fi
            ;;
        screen-off)
            waydroid_running || exit 0
            sudo -n /usr/local/libexec/ztos-waydroid-recover display off
            push_hold_active && exit 0
            if ! keep_awake_active; then sudo -n /usr/local/libexec/ztos-waydroid-recover freeze; fi
            ;;
        *) exit 2 ;;
    esac
    [[ $(cat "$policy") == "$state" ]] && exit 0
done
