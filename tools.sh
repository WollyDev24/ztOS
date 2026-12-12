#!/usr/bin/env bash
# ztOS helper CLI & interactive menu for building, releasing, and pushing to phone.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEFAULT_TARGET="${ZT_TARGET:-dreamlte}"

usage() {
	cat <<'EOF'
Usage: ./tools.sh [command] [args...]

Run with no arguments for an interactive menu.

Release & Image:
  build [target] [--fresh]       Build ztOS image/zip (default: dreamlte)
  kernel [target] [args...]      Build kernel boot.img (default: dreamlte)
  upload [target] [subdir]       Upload TWRP zip + boot.img to SourceForge
  release [target] [--fresh]     Build image + upload to SourceForge
  version [new]                  Show or set VERSION

On-Demand Apps:
  apps-build [args...]           Build aarch64 app bundles on connected phone
  apps-publish [args...]         Upload out/apps bundles to GitHub Releases
  apps-release                   Build apps on phone + publish to GitHub

Phone Dev:
  push [args...]                 Build & push ztMETRO to phone (e.g. --shell-only --start)
  push-store                     Build & install ztstore + ztos-apps on phone
  mirror [args...]               Mirror phone screen (scripts/s8p-mirror.sh)

Environment overrides:
  ZT_TARGET (dreamlte)  ZT_USER (ztos)  ZT_PW (ztos)  PHONE (172.16.42.1)
EOF
}

is_target() {
	case "${1:-}" in
		dreamlte|dream2lte|qemu|fujitsu-tablet|gsi) return 0 ;;
		*) return 1 ;;
	esac
}

cmd_build() {
	local target="$DEFAULT_TARGET"
	local fresh=0
	local extra=()
	for arg in "$@"; do
		if [ "$arg" = "--fresh" ]; then
			fresh=1
		elif is_target "$arg"; then
			target="$arg"
		else
			extra+=("$arg")
		fi
	done

	if [ "$fresh" -eq 1 ]; then
		"$ROOT/installer/ztos" build --target "$target" --fresh "${extra[@]}"
	else
		rm -f "$ROOT/build/ztos/$target/root.img"
		"$ROOT/installer/ztos" build --target "$target" "${extra[@]}"
	fi
}

cmd_kernel() {
	local target="$DEFAULT_TARGET"
	if [ $# -gt 0 ] && is_target "$1"; then
		target="$1"
		shift
	fi
	"$ROOT/devices/samsung-dream/kernel/build-boot.sh" --device "$target" "$@"
}

cmd_upload() {
	local sf="$ROOT/upload-sf.sh"
	[ -x "$sf" ] || { echo "Missing or non-executable: $sf" >&2; exit 1; }
	local target="$DEFAULT_TARGET"
	if [ $# -gt 0 ] && is_target "$1"; then
		target="$1"
		shift
	fi
	"$sf" "$target" "$@"
}

cmd_release() {
	cmd_build "$@"
	local target="$DEFAULT_TARGET"
	for arg in "$@"; do
		if is_target "$arg"; then
			target="$arg"
		fi
	done
	cmd_upload "$target"
}

cmd_apps_build() {
	"$ROOT/scripts/package-apps.py" build --arch aarch64 --mode phone --out "$ROOT/out/apps" "$@"
}

cmd_apps_publish() {
	"$ROOT/scripts/package-apps.py" publish --dir "$ROOT/out/apps" "$@"
}

cmd_apps_release() {
	cmd_apps_build
	cmd_apps_publish
}

cmd_push() {
	"$ROOT/scripts/ztmetro-push.sh" "$@"
}

cmd_push_store() {
	local user="${ZT_USER:-ztos}"
	local pw="${ZT_PW:-ztos}"
	local phone="${PHONE:-172.16.42.1}"
	local askpass="$ROOT/sdk/bin/ztos-askpass"
	[ -x "$askpass" ] || { echo "Missing askpass helper: $askpass" >&2; exit 1; }

	local ssh_opts=(
		-o StrictHostKeyChecking=no
		-o UserKnownHostsFile=/dev/null
		-o LogLevel=ERROR
		-o ConnectTimeout=10
		-o NumberOfPasswordPrompts=1
	)

	echo "Uploading & building ztstore on $user@$phone..."
	tar -C "$ROOT/ztmetro" \
		--exclude='*.o' --exclude='*.png' --exclude='store/ztstore' \
		-czf - Makefile VERSION core retro store | \
		ZTOS_PASSWORD="$pw" SSH_ASKPASS="$askpass" SSH_ASKPASS_REQUIRE=force DISPLAY="${DISPLAY:-:0}" \
		setsid -w ssh "${ssh_opts[@]}" "$user@$phone" \
		"set -e; rm -rf ~/ztmetro-store-build; mkdir -p ~/ztmetro-store-build; tar -xz -C ~/ztmetro-store-build; cd ~/ztmetro-store-build; make -j\"\$(nproc)\" store/ztstore; echo $(printf '%q' "$pw") | sudo -S install -Dm755 store/ztstore /usr/local/bin/ztstore; cd ~; rm -rf ~/ztmetro-store-build"

	echo "Installing ztos-apps on $user@$phone..."
	ZTOS_PASSWORD="$pw" SSH_ASKPASS="$askpass" SSH_ASKPASS_REQUIRE=force DISPLAY="${DISPLAY:-:0}" \
		setsid -w ssh "${ssh_opts[@]}" "$user@$phone" \
		"set -e; cat > /tmp/ztos-apps.new; echo $(printf '%q' "$pw") | sudo -S install -Dm755 /tmp/ztos-apps.new /usr/local/bin/ztos-apps; rm -f /tmp/ztos-apps.new" \
		< "$ROOT/os/overlay/usr/local/bin/ztos-apps"

	echo "Done: /usr/local/bin/ztstore and /usr/local/bin/ztos-apps updated on $phone."
}

cmd_mirror() {
	"$ROOT/scripts/s8p-mirror.sh" "$@"
}

cmd_version() {
	local vf="$ROOT/VERSION"
	if [ $# -eq 0 ]; then
		cat "$vf"
	else
		printf '%s\n' "$1" > "$vf"
		echo "VERSION set to $(cat "$vf")"
	fi
}

interactive_menu() {
	local ver
	ver="$(tr -d ' \n' < "$ROOT/VERSION")"
	echo "ztOS tools (VERSION: $ver, default target: $DEFAULT_TARGET)"
	echo "  1) Build image (reuse rootfs)"
	echo "  2) Build image (fresh)"
	echo "  3) Build kernel boot.img"
	echo "  4) Upload existing image to SourceForge"
	echo "  5) Full release (build + upload)"
	echo "  6) Build & publish on-demand apps"
	echo "  7) Push ztMETRO to phone"
	echo "  8) Push ztstore + ztos-apps to phone"
	echo "  9) Mirror phone screen"
	echo " 10) Show / edit VERSION"
	echo "  0) Exit"
	printf "\nChoose [0-10]: "
	read -r choice

	case "$choice" in
		1)
			printf "Target [%s]: " "$DEFAULT_TARGET"; read -r t
			cmd_build "${t:-$DEFAULT_TARGET}"
			;;
		2)
			printf "Target [%s]: " "$DEFAULT_TARGET"; read -r t
			cmd_build "${t:-$DEFAULT_TARGET}" --fresh
			;;
		3)
			printf "Target [%s]: " "$DEFAULT_TARGET"; read -r t
			cmd_kernel "${t:-$DEFAULT_TARGET}"
			;;
		4)
			printf "Target [%s]: " "$DEFAULT_TARGET"; read -r t
			cmd_upload "${t:-$DEFAULT_TARGET}"
			;;
		5)
			printf "Target [%s]: " "$DEFAULT_TARGET"; read -r t
			printf "Fresh build? [y/N]: "; read -r fr
			if [[ "$fr" =~ ^[Yy]$ ]]; then
				cmd_release "${t:-$DEFAULT_TARGET}" --fresh
			else
				cmd_release "${t:-$DEFAULT_TARGET}"
			fi
			;;
		6)
			cmd_apps_release
			;;
		7)
			printf "Flags [--shell-only --start]: "; read -r flags
			# shellcheck disable=SC2086
			cmd_push $flags
			;;
		8)
			cmd_push_store
			;;
		9)
			cmd_mirror
			;;
		10)
			echo "Current VERSION: $ver"
			printf "New VERSION (leave empty to keep): "; read -r nv
			[ -n "$nv" ] && cmd_version "$nv"
			;;
		0|"")
			exit 0
			;;
		*)
			echo "Invalid choice: $choice" >&2
			exit 2
			;;
	esac
}

if [ $# -eq 0 ]; then
	interactive_menu
	exit 0
fi

cmd="$1"
shift
case "$cmd" in
	build)        cmd_build "$@" ;;
	kernel)       cmd_kernel "$@" ;;
	upload)       cmd_upload "$@" ;;
	release)      cmd_release "$@" ;;
	apps-build)   cmd_apps_build "$@" ;;
	apps-publish) cmd_apps_publish "$@" ;;
	apps-release) cmd_apps_release "$@" ;;
	push)         cmd_push "$@" ;;
	push-store)   cmd_push_store "$@" ;;
	mirror)       cmd_mirror "$@" ;;
	version)      cmd_version "$@" ;;
	help|-h|--help) usage ;;
	*)
		echo "Unknown command: $cmd" >&2
		usage >&2
		exit 2
		;;
esac
