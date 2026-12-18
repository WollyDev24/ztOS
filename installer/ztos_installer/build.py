# SPDX-License-Identifier: GPL-2.0-or-later
"""Building ztOS: an Arch Linux ARM system made into ztOS, then a disk.

Everything runs unprivileged. The system is put together inside a user
namespace (`unshare --map-auto --map-root-user`): there, files can belong to
root and the other system users, and an aarch64 chroot runs through the
host's qemu-user binfmt handler. The disk images are made in the same
namespace (mke2fs -d, mtools), so nothing is ever mounted for real.
"""
from __future__ import annotations

import hashlib
import os
import platform
import re
import shlex
import shutil
import subprocess
import sys
import time
import zipfile
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]          # the repository
OS = ROOT / "os"
WORK = ROOT / "build" / "ztos"
# The base system each architecture starts from: Arch Linux ARM's root
# tarball for the phones, Arch Linux's bootstrap tarball for PCs (its files
# sit under root.x86_64/).
TARBALLS = {
    "aarch64": (ROOT / "build" / "alarm.tar.gz",
                "http://os.archlinuxarm.org/os/ArchLinuxARM-aarch64-latest.tar.gz"),
    "x86_64": (ROOT / "build" / "archlinux-bootstrap-x86_64.tar.zst",
               "https://geo.mirror.pkgbuild.com/iso/latest/archlinux-bootstrap-x86_64.tar.zst"),
}
TARBALL, TARBALL_URL = TARBALLS["aarch64"]
SDK = ROOT / "sdk"
PKGCACHE = ROOT / "build" / "pkg-cache"
# Arch's edk2-aarch64 package; the Nix development shell exports ZTOS_EDK2
# with the same QEMU_EFI.fd from nixpkgs.
EDK2 = Path(os.environ.get("ZTOS_EDK2", "/usr/share/edk2/aarch64"))


class Fail(Exception):
    pass


@dataclass
class Settings:
    target: str = "qemu"            # qemu | dreamlte | dream2lte | fujitsu-tablet | gsi (the generic system alone, as a tarball)
    user: str = "ztos"
    password: str = "ztos"
    hostname: str = "ztos"
    timezone: str = "UTC"
    size_gb: int = 10               # the root filesystem
    fresh: bool = False             # start from the tarball again
    arch: str = ""                  # the GSI's: aarch64 (default) or x86_64; a device's is its own

    @property
    def machine(self) -> str:
        """The architecture: a property of the device (ARCHES), aarch64 unless named."""
        return ARCHES.get(self.target) or self.arch or "aarch64"

    @property
    def tarball(self) -> Path:
        return TARBALLS[self.machine][0]

    @property
    def dir(self) -> Path:
        return WORK / self.target


# the zrn-sdk an image carries; a change here is a change to what apps run on
ZRN_SDK_COMMIT = "93341760775f0f4fea048b895e11402ae952e487"


def say(*words):
    print("ztos:", *words, flush=True)


# a target's device layer (devices/<dir>/: manifest, layer.sh, packages.txt);
# the GSI has none (design/ztOSIAL.md)
DEVICES = {"dreamlte": "samsung-dreamlte", "dream2lte": "samsung-dream2lte",
           "qemu": "qemu-virt", "fujitsu-tablet": "fujitsu-arrows-tab"}
# each device's architecture (aarch64 when not named here)
ARCHES = {"fujitsu-tablet": "x86_64"}
# targets whose system is handed over as a tarball of the root (a PC's
# subvolume) rather than an ext4 image
TAR_TARGETS = ("gsi", "fujitsu-tablet")


def gsi_name(arch: str = "aarch64") -> str:
    return f"ztos-gsi-{gsi_version()}-{arch}.tar.zst"


def gsi_version() -> str:
    """0.2.0 for "0.2.0-BETA-1": the GSI's version is the release without its stage."""
    return (ROOT / "VERSION").read_text().split()[0].split("-")[0]


def packages(target: str) -> list:
    names = []
    paths = [OS / "packages" / "common"]
    if target in DEVICES:
        paths.append(ROOT / "devices" / DEVICES[target] / "packages.txt")
    for path in paths:
        if path.exists():
            for line in path.read_text().splitlines():
                line = line.split("#", 1)[0].strip()
                if line:
                    names.append(line)
    return names


def check_host(arch: str = "aarch64"):
    """What building needs on this computer."""
    missing = []
    for tool in ("unshare", "newuidmap", "bsdtar", "mkfs.fat", "mcopy", "mmd", "sfdisk", "python3", "xz"):
        if shutil.which(tool) is None:
            missing.append(tool)
    if not Path("/usr/bin/mke2fs").exists() and not Path("/usr/sbin/mke2fs").exists():
        missing.append("mke2fs (e2fsprogs)")
    host = {"arm64": "aarch64", "amd64": "x86_64"}.get(platform.machine(), platform.machine())
    if host != arch and not Path(f"/proc/sys/fs/binfmt_misc/qemu-{arch}").exists():
        missing.append(f"qemu-user-static + qemu-user-static-binfmt (to run {arch} programs)")
    user = os.environ.get("USER", "")
    subuid = Path("/etc/subuid").read_text() if Path("/etc/subuid").exists() else ""
    if os.geteuid() != 0 and not re.search(rf"^{re.escape(user)}:", subuid, re.M):
        missing.append(f"a /etc/subuid range for {user} (usermod --add-subuids 100000-165535 {user})")
    if missing:
        raise Fail("this computer is missing what building ztOS needs:\n  " + "\n  ".join(missing) +
                   "\nOn Arch Linux: sudo pacman -S --needed util-linux libarchive dosfstools mtools e2fsprogs "
                   "qemu-user-static qemu-user-static-binfmt")


def fetch_tarball(arch: str = "aarch64"):
    TARBALL, TARBALL_URL = TARBALLS[arch]
    if TARBALL.exists() and TARBALL.stat().st_size > 100_000_000:
        return
    say(f"downloading {'Arch Linux ARM' if arch == 'aarch64' else 'Arch Linux'} ({TARBALL_URL})")
    TARBALL.parent.mkdir(parents=True, exist_ok=True)
    tmp = TARBALL.with_suffix(".part")
    subprocess.run(["curl", "-L", "--fail", "-o", str(tmp), TARBALL_URL], check=True)
    tmp.replace(TARBALL)


def build_apps(stage: Path, arch: str = "aarch64"):
    """Build the selected default system apps for the system's architecture."""
    out = stage / "apps"
    # A reused staging directory must not keep apps removed from the defaults.
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(SDK))
    from ztos_sdk import cli as sdk
    projects = (OS / "apps" / "welcome", OS / "apps" / "updates", OS / "apps" / "desktop", ROOT / "apps" / "music")
    for project in projects:
        p = sdk.find_project(str(project))
        python = "%d.%d" % sys.version_info[:2]
        binary = sdk.build(p, arch, python=python)
        shutil.copy2(binary, out / p.id)
        shutil.copy2(project / p.icon, out / f"{p.id}.svg")
        (out / f"{p.id}.desktop").write_text("\n".join([
            "[Desktop Entry]", "Type=Application", f"Name={p.name}",
            f"Comment={p.manifest['description'] or p.name}",
            f"Exec=/usr/local/lib/ztos/apps/{p.id}",
            f"Icon=/usr/local/share/icons/hicolor/scalable/apps/{p.id}.svg",
            "Terminal=false", f"StartupWMClass=ztos.{p.id}", "Categories=System;", "",
        ]))


# The work inside the namespace, as root there. Each "step" line is what the
# installer shows; everything else goes to the log.
STAGE = r'''
set -eu
step() { echo "STEP $*"; }
R=$ROOTFS
umask 022
# Files from the source tree belong to whoever checked it out. cp -a would
# carry that owner into the root, and onto every directory an overlay shares
# with it (/, /usr, /etc, /etc/systemd/system...): sshd then refuses keys
# ("bad ownership or modes for directory /usr"). Under a user namespace the
# checkout's owner is root there, so only a build run as real root showed it;
# copies into the root keep modes and times, never the owner.
cpin() { cp -a --no-preserve=ownership "$@"; }
# Everything outside /home and /var must be root's: a directory another user
# owns is a way into root's files. Checked before the root is packed.
check_root_owned() {
	bad=$(find "$R" -xdev \( -path "$R/home" -o -path "$R/var" -o -path "$R/run" -o -path "$R/tmp" \
		-o -path "$R/proc" -o -path "$R/sys" -o -path "$R/dev" \
		-o -path "$R/recovery/theme" -o -path "$R/media/0/TWRP" \) -prune -o -type d ! -uid 0 -print | head -20)
	if [ -n "$bad" ]; then
		echo "these directories are not root's (outside /home and /var):" >&2
		printf '%s\n' "$bad" | sed "s|^$R|  |" >&2
		exit 1
	fi
}

# A run stopped half way through the unpack leaves etc/arch-release without
# the rest (no var/lib/pacman): only a mark written after the whole tarball
# counts as unpacked.
if [ "$FRESH" = 1 ] || [ ! -e "$R/.ztos-unpacked" ]; then
	rm -rf "$R"; mkdir -p "$R"
	if [ "$ARCH" = aarch64 ]; then
		step "unpacking Arch Linux ARM"
		bsdtar -xpf "$TARBALL" -C "$R" --no-xattrs --no-acls --no-fflags
	else
		step "unpacking Arch Linux ($ARCH)"
		bsdtar -xpf "$TARBALL" -C "$R" --no-xattrs --no-acls --no-fflags --strip-components 1
		# the bootstrap tarball has every mirror commented out: this computer's
		# own (an Arch Linux host's are near it), else a few worldwide ones
		if [ "$(uname -m)" = "$ARCH" ] && grep -q '^Server' /etc/pacman.d/mirrorlist 2>/dev/null; then
			grep '^Server' /etc/pacman.d/mirrorlist > "$R/etc/pacman.d/mirrorlist"
		else
		printf 'Server = %s/$repo/os/$arch\n' https://geo.mirror.pkgbuild.com https://mirror.rackspace.com/archlinux \
			https://mirrors.kernel.org/archlinux https://mirror.pkgbuild.com > "$R/etc/pacman.d/mirrorlist"
		fi
		# a slow mirror is waited for, not dropped half way through a signature
		sed -i 's/^#\?DisableDownloadTimeout/DisableDownloadTimeout/' "$R/etc/pacman.conf"
		grep -q '^DisableDownloadTimeout' "$R/etc/pacman.conf" || sed -i '/^\[options\]/a DisableDownloadTimeout' "$R/etc/pacman.conf"
		sed -i 's/^#\?ParallelDownloads.*/ParallelDownloads = 5/' "$R/etc/pacman.conf"
	fi
	touch "$R/.ztos-unpacked"
fi

mount --bind "$R" "$R"
mount --rbind /dev "$R/dev"
mount -t proc proc "$R/proc"
mount -t tmpfs tmpfs "$R/tmp"
mkdir -p "$PKGCACHE" "$R/var/cache/pacman/pkg"
mount --bind "$PKGCACHE" "$R/var/cache/pacman/pkg"
rm -f "$R/etc/resolv.conf"; cp -L /etc/resolv.conf "$R/etc/resolv.conf"
ch() { chroot "$R" /usr/bin/env -i PATH=/usr/local/sbin:/usr/local/bin:/usr/bin HOME=/root LANG=C.UTF-8 "$@"; }
P="pacman --disable-sandbox --noconfirm"

if [ "$TARGET" = dream2lte ] || [ "$TARGET" = dreamlte ]; then
	# the kernel is ztOS's own boot image there, never a package
	sed -i 's/^#\?IgnorePkg *=.*/IgnorePkg   = linux-aarch64 linux-aarch64-headers/' "$R/etc/pacman.conf"
fi

step "setting up package signing keys"
KEYRING=archlinuxarm; [ "$ARCH" = aarch64 ] || KEYRING=archlinux
ch sh -c "pacman-key --init && pacman-key --populate $KEYRING" > /dev/null

step "updating the base system"
ch $P -Syu

step "installing ztOS's packages (this is the long part)"
ch $P -S --needed $PACKAGES

# Ship the tested ARM64 runtime: OS installs do not compile ART or ATL.
ATL_PACKAGES="$SRC/prebuilts/ztOSAndroidRuntimeV1/packages"
if [ ! -f "$ATL_PACKAGES/SHA256SUMS" ]; then
    ATL_PACKAGES="$SRC/build/atl/packages"
fi
if [ "$ARCH" != aarch64 ]; then
    echo "ztOSAndroidRuntimeV1 is ARM64 only: none on $ARCH (Waydroid is the Android runtime here)"
elif [ -f "$ATL_PACKAGES/SHA256SUMS" ]; then
    step "installing ztOSAndroidRuntimeV1 (prebuilt ARM64 runtime)"
    mkdir -p "$R/var/tmp/ztos-atl-packages"
    cpin "$ATL_PACKAGES/." "$R/var/tmp/ztos-atl-packages/"
    cp "$SRC/android/atl/install-runtime.sh" "$R/var/tmp/ztos-atl-install.sh"
    ch bash /var/tmp/ztos-atl-install.sh /var/tmp/ztos-atl-packages
    mkdir -p "$R/usr/local/share/ztos/android-runtime"
    rm -rf "$R/usr/local/share/ztos/android-runtime/packages"
    mv "$R/var/tmp/ztos-atl-packages" "$R/usr/local/share/ztos/android-runtime/packages"
    mv "$R/var/tmp/ztos-atl-install.sh" "$R/usr/local/share/ztos/android-runtime/install-runtime.sh"
    chown -R 0:0 "$R/usr/local/share/ztos/android-runtime"
else
    echo "Missing ztOSAndroidRuntimeV1; restore prebuilts/ztOSAndroidRuntimeV1 or build android/atl first" >&2
    exit 1
fi

step "removing the other desktops (ztMETRO is the only shell)"
for p in sddm gdm lightdm hyprland plasma-workspace kwin phosh phoc gnome-shell weston sway; do
	ch pacman -Qq "$p" > /dev/null 2>&1 && ch $P -Rns "$p" || true
done

# before ztMETRO: the shell links libztos-ial
step "installing ztOSIAL (the hardware interfaces)"
rm -rf "$R/usr/src/ztos-ial"; mkdir -p "$R/usr/src"
cpin "$SRC/ial" "$R/usr/src/ztos-ial"
sed -i "s/\"version\": \"[^\"]*\"/\"version\": \"$GSIVERSION\"/" "$R/usr/src/ztos-ial/gsi.json"
ch sh -c 'cd /usr/src/ztos-ial && make clean >/dev/null 2>&1; make && make install PREFIX=/usr'
rm -rf "$R/usr/src/ztos-ial"

# zrn-sdk, at a pinned commit: git checks the object name, so this is that tree.
# ztOS apps (.zexec) need libzrnui and zrn-exec from it.
step "installing zrn-sdk (what ztOS apps run on)"
rm -rf "$R/usr/src/zrn-sdk"; mkdir -p "$R/usr/src/zrn-sdk"
ch sh -c "cd /usr/src/zrn-sdk && git init -q && git fetch -q --depth 1 https://github.com/Zerone-Laboratories/zrn-sdk $ZRNSDK && git checkout -q --detach FETCH_HEAD && [ \"\$(git rev-parse HEAD)\" = $ZRNSDK ] && make install PREFIX=/usr"
rm -rf "$R/usr/src/zrn-sdk"

step "building ztMETRO and its apps"
rm -rf "$R/usr/src/ztmetro"; mkdir -p "$R/usr/src"
cpin "$SRC/ztmetro" "$R/usr/src/ztmetro"
rm -rf "$R/usr/src/ztmetro/ref"
ch sh -c 'cd /usr/src/ztmetro && make clean >/dev/null 2>&1; make -j"$(nproc)" && make install'
ch sh -c 'cd /usr/src/ztmetro && make install-browser'
ch sh -c 'cd /usr/src/ztmetro && make clean >/dev/null 2>&1' || true

# push messages for Android apps in both runtimes (the sudoers rule comes
# from the user templates in the rootfs overlay)
step "building zrn-pushd (push for Android apps)"
rm -rf "$R/usr/src/zrn-pushd"; mkdir -p "$R/usr/src"
cpin "$SRC/android/push" "$R/usr/src/zrn-pushd"
ch sh -c 'cd /usr/src/zrn-pushd && make clean >/dev/null 2>&1; make && make install'
install -Dm644 "$SRC/android/push/README.md" "$R/usr/local/share/doc/zrn-pushd/README.md"
ch systemctl --global enable zrn-pushd.service
rm -rf "$R/usr/src/zrn-pushd"

step "adding ztOS's files"
cpin "$SRC/os/overlay/." "$R/"
cpin "$SRC/rootfs/overlay/." "$R/"         # every phone's: USB link, session, memory and fs recovery
# os-release from VERSION, so About and `cat /etc/os-release` say this release
ZTOSVERSION=$(tr -d ' \n' < "$SRC/VERSION")
sed -i -e "s/^PRETTY_NAME=.*/PRETTY_NAME=\"ztOS $ZTOSVERSION\"/" \
	-e "s/^VERSION=.*/VERSION=\"$ZTOSVERSION\"/" -e "s/^VERSION_ID=.*/VERSION_ID=\"$ZTOSVERSION\"/" \
	-e "s/^BUILD_ID=.*/BUILD_ID=\"${ZTOSVERSION#*-}\"/" "$R/etc/os-release"
# the wallpapers and ringtones: scripts/pack-media.sh
if [ -f "$SRC/prebuilts/ztos-media/ztos-media.tar.xz.partaa" ]; then
	cat "$SRC"/prebuilts/ztos-media/ztos-media.tar.xz.part* | tar -C "$R" --no-same-owner -xJf -
else
	echo "WARNING: no prebuilts/ztos-media: this image has no wallpapers or ringtones (run scripts/pack-media.sh)" >&2
fi
ch update-desktop-database /usr/share/applications

rm -rf "$R/usr/local/share/ztos/twrp-theme"
cpin "$SRC/os/twrp-theme" "$R/usr/local/share/ztos/twrp-theme"
install -d "$R/usr/local/share/ztos/twrp-theme/fonts"
for f in selawk.ttf selawkl.ttf selawksb.ttf; do
	[ -f "$SRC/os/fonts/selawik/$f" ] && install -Dm644 "$SRC/os/fonts/selawik/$f" "$R/usr/local/share/ztos/twrp-theme/fonts/$f"
done
ch /usr/local/bin/ztos-twrp-theme-sync >/dev/null
ch chown -R 1000:1000 /recovery/theme /media/0/TWRP

step "adding Android (Waydroid and the recipe for its image)"
W=$R/usr/share/ztos-waydroid
rm -rf "$W"; install -d "$W"
for f in install.sh strip-image.sh patch-vendor.sh patch-composer.py patch-init-wake-alarm.py prune-missing-services.py waydroid.cfg network.py recover.sh \
		audio-recover.py launch.sh power.sh ztos-waydroid-boot README.md \
		ztos-waydroid-network.service ztos-waydroid-session.service ztos-waydroid-boot.service \
		ztos-waydroid-audio-reconnect.service ztos-waydroid-idle-halt.service ztos-waydroid-idle-halt.timer; do
	[ -e "$SRC/android/waydroid/$f" ] && cpin "$SRC/android/waydroid/$f" "$W/"
done
install -Dm755 "$SRC/android/waydroid/ztos-waydroid-images" "$R/usr/lib/ztos/ztos-waydroid-images"
install -Dm755 "$SRC/android/waydroid/ztos-waydroid-install" "$R/usr/local/bin/ztos-waydroid-install"
install -Dm644 "$SRC/android/waydroid/ztos-waydroid-images.service" \
	"$R/usr/lib/systemd/system/ztos-waydroid-images.service"

DEVICE_UNITS=
if [ "$TARGET" != gsi ]; then
	. "$DEVSRC/layer.sh"
fi
install -d "$R/usr/local/share/fonts/selawik"
install -m644 "$SRC"/os/fonts/selawik/*.ttf "$R/usr/local/share/fonts/selawik/"
ch fc-cache -f > /dev/null 2>&1 || true

step "installing the ztOS SDK"
rm -rf "$R/usr/local/lib/ztos-sdk"; mkdir -p "$R/usr/local/lib"
cpin "$SRC/sdk" "$R/usr/local/lib/ztos-sdk"
ln -sf ../lib/ztos-sdk/bin/ztos-sdk "$R/usr/local/bin/ztos-sdk"
S=$R/etc/skel/.local/share/ztos
install -Dm644 "$SRC/sdk/runtime/zygote.py" "$S/zygote.py"
install -d "$S/lib/ztos"
install -m644 "$SRC"/sdk/runtime/ztos/*.py "$S/lib/ztos/"
ch python3 -m compileall -q /etc/skel/.local/share/ztos/lib > /dev/null || true

step "installing ztOS's apps (Welcome, Updates, Desktop, Music)"
install -d "$R/usr/local/lib/ztos/apps" "$R/usr/local/share/applications" "$R/usr/local/share/icons/hicolor/scalable/apps"
for f in "$STAGEDIR"/apps/*.desktop; do
	id=$(basename "$f" .desktop)
	install -m755 "$STAGEDIR/apps/$id" "$R/usr/local/lib/ztos/apps/$id"
	install -m644 "$f" "$R/usr/local/share/applications/$id.desktop"
	install -m644 "$STAGEDIR/apps/$id.svg" "$R/usr/local/share/icons/hicolor/scalable/apps/$id.svg"
done

if [ "$TARGET" != gsi ]; then	# the GSI has no user: its device layer's installer makes one
step "making your account"
if [ "$USERNAME" != alarm ] && ch id alarm > /dev/null 2>&1; then
	ch userdel -r alarm > /dev/null 2>&1 || ch userdel alarm
fi
if ! ch id "$USERNAME" > /dev/null 2>&1; then
	ch useradd -m -u 1000 -G wheel,video,audio,input -s /bin/bash "$USERNAME"
fi
printf '%s:%s\n' "$USERNAME" "$PASSWORD" | ch chpasswd
ch passwd -l root > /dev/null
install -Dm440 /dev/stdin "$R/etc/sudoers.d/10-wheel" <<'SUDO'
%wheel ALL=(ALL:ALL) ALL
SUDO
if [ -d "$R/etc/sudoers.d" ]; then
	chmod 440 "$R"/etc/sudoers.d/* 2>/dev/null || true
	if [ "$USERNAME" != alarm ] && [ -f "$R/etc/sudoers.d/99-ztos-alarm" ]; then
		sed -i "s/^alarm /$USERNAME /" "$R/etc/sudoers.d/99-ztos-alarm"
	fi
fi
# The one place the system learns who its user is (user.sh, ztos_user.py and
# ztos-user.h read it). ztos-user-dropins then writes what cannot read it:
# greetd's config, sudoers, polkit, the user manager's drop-in.
install -Dm644 /dev/stdin "$R/etc/ztos/user.conf" <<USERCONF
ZTOS_USER=$USERNAME
ZTOS_UID=$(ch id -u "$USERNAME")
ZTOS_GID=$(ch id -g "$USERNAME")
ZTOS_HOME=$(ch getent passwd "$USERNAME" | cut -d: -f6)
USERCONF
ch /usr/local/sbin/ztos-user-dropins > /dev/null
fi

step "time, language and name"
echo "$HOSTNAME" > "$R/etc/hostname"
ln -sf "/usr/share/zoneinfo/$TIMEZONE" "$R/etc/localtime"
sed -i 's/^#\(en_US.UTF-8 UTF-8\)/\1/' "$R/etc/locale.gen"
ch locale-gen > /dev/null
echo LANG=en_US.UTF-8 > "$R/etc/locale.conf"
: > "$R/etc/machine-id"

step "turning on ztOS's services"
# (systemd-resolved: names; NetworkManager hands it each network's DNS)
# (systemd-pstore: the kernel log of a crash or hang is kept in /var/lib/systemd/pstore)
# (zrnperfd: the CPU and GPU clocks from ztOSIAL's Perf1; without it the
# GPU rests at its lowest step and ztMETRO lags)
for u in greetd NetworkManager systemd-resolved sshd systemd-pstore ztos-pstore-keep ztoscoru ztos-update-check.timer \
		ztos-iald zrnperfd; do
	ch systemctl enable "$u" > /dev/null 2>&1
done
for u in systemd-networkd getty@tty1; do
	ch systemctl disable "$u" > /dev/null 2>&1 || true
done
for u in $DEVICE_UNITS; do
	ch systemctl enable "$u" > /dev/null 2>&1 || echo "(no $u)"
done
# the GSI's services a device has no use for (a PC has no phone clocks)
for u in ${DEVICE_OFF:-}; do
	ch systemctl disable "$u" > /dev/null 2>&1 || true
done

step "tidying up"
rm -f "$R/etc/resolv.conf"; ln -sf /run/systemd/resolve/stub-resolv.conf "$R/etc/resolv.conf"
rm -rf "$R/tmp/"* "$R/var/log/pacman.log"
install -d "$R/etc/ztos"
echo ztos > "$R/etc/ztos/built"
date -u +%Y-%m-%dT%H:%MZ >> "$R/etc/ztos/built"

if [ "$OUTPUT" = tar ]; then
	if [ "$TARGET" = gsi ]; then
		# the kernel and its modules are each phone's (its device layer): not the GSI's
		for k in linux-aarch64 linux; do
			if ch pacman -Qq $k > /dev/null 2>&1; then
				ch pacman --noconfirm -Rdd $k > /dev/null
			fi
		done
		rm -f "$R/etc/ztos/user.conf"
		step "packing the GSI"
	else
		step "packing the system (a tarball of its root)"
	fi
	umount -l "$R/var/cache/pacman/pkg" 2>/dev/null || true
	umount -l "$R/tmp" "$R/proc" 2>/dev/null || true
	umount -lR "$R/dev" 2>/dev/null || true
	umount -l "$R" 2>/dev/null || true
	check_root_owned
	rm -f "$GSITAR"
	bsdtar --zstd -cpf "$GSITAR" -C "$R" .
	echo STAGE-OK
	exit 0
fi

step "writing the system image"
# Re-arm first boot even when building from a previously used root tree.
# The image filesystem is smaller than the phone's USERDATA partition.
if [ "$TARGET" = dream2lte ] || [ "$TARGET" = dreamlte ]; then
	touch "$R/etc/zboot-firstboot"
fi
umount -l "$R/var/cache/pacman/pkg" 2>/dev/null || true
umount -l "$R/tmp" "$R/proc" 2>/dev/null || true
umount -lR "$R/dev" 2>/dev/null || true
umount -l "$R" 2>/dev/null || true
check_root_owned
rm -f "$ROOTIMG"
"$MKE2FS" -q -t ext4 -L "$LABEL" -m 1 -O ^orphan_file -d "$R" "$ROOTIMG" "${SIZE}G"
if [ "$TARGET" = dream2lte ] || [ "$TARGET" = dreamlte ]; then
	"$E2FSCK" -fy "$ROOTIMG" > /dev/null 2>&1 || true
	"$RESIZE2FS" -M "$ROOTIMG" > /dev/null
fi
echo STAGE-OK
'''


def run_stage(s: Settings, log: Path) -> None:
    """The system, built in the namespace; its steps shown as they go."""
    s.dir.mkdir(parents=True, exist_ok=True)
    stage_dir = s.dir / "stage"
    build_apps(stage_dir, s.machine)
    mke2fs = "/usr/bin/mke2fs" if Path("/usr/bin/mke2fs").exists() else "/usr/sbin/mke2fs"
    e2fsck = "/usr/bin/e2fsck" if Path("/usr/bin/e2fsck").exists() else "/usr/sbin/e2fsck"
    resize2fs = "/usr/bin/resize2fs" if Path("/usr/bin/resize2fs").exists() else "/usr/sbin/resize2fs"
    env = {
        "ROOTFS": str(s.dir / "root"), "SRC": str(ROOT), "STAGEDIR": str(stage_dir),
        "TARGET": s.target, "ARCH": s.machine, "TARBALL": str(s.tarball),
        "OUTPUT": "tar" if s.target in TAR_TARGETS else "ext4", "PACKAGES": " ".join(packages(s.target)), "USERNAME": s.user,
        "PASSWORD": s.password, "HOSTNAME": s.hostname, "TIMEZONE": s.timezone, "FRESH": "1" if s.fresh else "0",
        "ROOTIMG": str(s.dir / "root.img"), "SIZE": str(s.size_gb), "MKE2FS": mke2fs,
        "E2FSCK": e2fsck, "RESIZE2FS": resize2fs,
        "LABEL": "ztos-root",
        "PKGCACHE": str(PKGCACHE),
        "DEVDIR": DEVICES.get(s.target, ""), "GSIVERSION": gsi_version(), "ZRNSDK": ZRN_SDK_COMMIT,
        # the device layer: devices/<dir> here; after the repository split, a
        # checkout of the device's own repository (ZTOS_DEVICE=<path>)
        "DEVSRC": os.environ.get("ZTOS_DEVICE") or str(ROOT / "devices" / DEVICES.get(s.target, "none")),
        "DEVROOT": os.environ.get("ZTOS_DEVICE") or str(ROOT),
        "GSITAR": str(output(s)),
        "PATH": os.environ.get("PATH", "/usr/bin"),
    }
    script = s.dir / "stage.sh"
    script.write_text(STAGE)
    started = time.monotonic()
    total_pkgs = 0
    pkg_idx = 0
    in_progress = False
    with open(log, "w") as out:
        unshare_cmd = ["unshare", "--mount", "--fork", "--pid"] if os.geteuid() == 0 else [
            "unshare", "--map-auto", "--map-root-user", "--mount", "--fork", "--pid"
        ]
        proc = subprocess.Popen([*unshare_cmd, "sh", str(script)], env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, bufsize=1)
        ok = False
        for line in proc.stdout:
            out.write(line)
            out.flush()
            if line.startswith("STEP "):
                if in_progress:
                    print()
                    in_progress = False
                minutes = (time.monotonic() - started) / 60
                say(f"[{minutes:4.1f} min] {line[5:].strip()}")
                total_pkgs = 0
                pkg_idx = 0
            elif line.strip() == "STAGE-OK":
                ok = True
            else:
                m = re.search(r"Packages \((\d+)\)", line)
                if m:
                    total_pkgs = int(m.group(1))
                    pkg_idx = 0
                elif line.startswith("installing "):
                    pkg_name = line[11:].rstrip(".\n")
                    pkg_idx += 1
                    pct = int((pkg_idx / total_pkgs) * 100) if total_pkgs > 0 else 0
                    bar_len = 16
                    filled = int(bar_len * pct / 100)
                    bar = "█" * filled + "░" * (bar_len - filled)
                    minutes = (time.monotonic() - started) / 60
                    status = f"[{bar}] {pct:3d}% ({pkg_idx}/{total_pkgs}) installing {pkg_name}"
                    print(f"\rztos: [{minutes:4.1f} min] {status[:60]:<60}", end="", flush=True)
                    in_progress = True
                elif " downloading...\n" in line:
                    dl_name = line.split()[0] if line.split() else ""
                    minutes = (time.monotonic() - started) / 60
                    status = f"downloading {dl_name}"
                    print(f"\rztos: [{minutes:4.1f} min] {status[:60]:<60}", end="", flush=True)
                    in_progress = True
                elif (line.startswith("cc ") or line.startswith("gcc ") or line.startswith("CC ") or
                      line.startswith("GEN ") or " -o " in line):
                    words = line.split()
                    target = words[-1] if words else ""
                    minutes = (time.monotonic() - started) / 60
                    status = f"compiling {target}"
                    print(f"\rztos: [{minutes:4.1f} min] {status[:60]:<60}", end="", flush=True)
                    in_progress = True
        if in_progress:
            print()
        proc.wait()
    if proc.returncode != 0 or not ok:
        tail = "".join(log.read_text().splitlines(True)[-25:])
        raise Fail(f"building the system failed (the whole log: {log}):\n{tail}")


def make_qemu_disk(s: Settings) -> Path:
    """A GPT disk, as a PC or a phone has: an EFI system partition with
    systemd-boot and the kernel, and the ztOS root."""
    rootimg, esp = s.dir / "root.img", s.dir / "esp.img"
    boot = s.dir / "stage" / "boot"
    kernel, initrd, boot_efi = boot / "Image", boot / "initramfs.img", boot / "BOOTAA64.EFI"
    for need in (kernel, initrd, boot_efi):
        if not need.exists():
            raise Fail(f"the build left no {need.name} (see the log)")
    say("writing the boot partition (systemd-boot)")
    esp.unlink(missing_ok=True)
    subprocess.run(["truncate", "-s", "256M", str(esp)], check=True)
    subprocess.run(["mkfs.fat", "-F", "32", "-n", "ZTOS-ESP", str(esp)], check=True, stdout=subprocess.DEVNULL)
    m = ["-i", str(esp)]
    for d in ("::/EFI", "::/EFI/BOOT", "::/loader", "::/loader/entries", "::/ztos"):
        subprocess.run(["mmd", *m, d], check=True)
    loader = s.dir / "loader.conf"
    loader.write_text("default ztos.conf\ntimeout 0\nconsole-mode keep\n")
    entry = s.dir / "ztos.conf"
    entry.write_text("title ztOS\nlinux /ztos/Image\ninitrd /ztos/initramfs.img\n"
                     "options root=PARTLABEL=ztos-root rw quiet loglevel=3 console=ttyAMA0 console=tty1\n")
    for src, dst in ((boot_efi, "::/EFI/BOOT/BOOTAA64.EFI"), (loader, "::/loader/loader.conf"),
                     (entry, "::/loader/entries/ztos.conf"), (kernel, "::/ztos/Image"),
                     (initrd, "::/ztos/initramfs.img")):
        subprocess.run(["mcopy", *m, str(src), dst], check=True)
    say("putting the disk together")
    disk = s.dir / "ztos-qemu.img"
    mib = 1024 * 1024
    esp_size, root_size = esp.stat().st_size, rootimg.stat().st_size
    total = mib + esp_size + root_size + mib
    disk.unlink(missing_ok=True)
    subprocess.run(["truncate", "-s", str(total), str(disk)], check=True)
    layout = (f"label: gpt\n"
              f"start=2048, size={esp_size // 512}, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name=ztos-esp\n"
              f"start={2048 + esp_size // 512}, size={root_size // 512}, "
              f"type=B921B045-1DF0-41C3-AF44-4C6F280D3FAE, name=ztos-root\n")
    subprocess.run(["sfdisk", "-q", str(disk)], input=layout, text=True, check=True)
    subprocess.run(["dd", f"if={esp}", f"of={disk}", "bs=1M", f"seek=1", "conv=notrunc,sparse", "status=none"],
                   check=True)
    subprocess.run(["dd", f"if={rootimg}", f"of={disk}", "bs=1M", f"seek={1 + esp_size // mib}",
                    "conv=notrunc,sparse", "status=none"], check=True)
    esp.unlink()
    return disk


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(4 * 1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def make_twrp_zip(s: Settings) -> Path:
    """Package root.img (gzip-chunked) and optional boot.img into a TWRP flashable zip."""
    rootimg = s.dir / "root.img"
    bootimg = ROOT / "out" / f"ztos-{s.target}-boot.img"
    zip_path = s.dir / f"ztos-{s.target}.zip"

    say(f"packaging TWRP flashable zip ({zip_path.name})")
    root_size = rootimg.stat().st_size
    root_sha = _sha256_file(rootimg)

    has_boot = bootimg.exists()
    boot_size = bootimg.stat().st_size if has_boot else 0
    boot_sha = _sha256_file(bootimg) if has_boot else ""

    gz_tmp = s.dir / "root.img.gz"
    gz_tmp.unlink(missing_ok=True)
    with gz_tmp.open("wb") as out_f:
        subprocess.run(["gzip", "-6", "-c", str(rootimg)], stdout=out_f, check=True)

    update_tar = s.dir / "update.tar.gz"
    update_tar.unlink(missing_ok=True)
    upd_stage = s.dir / "_upd_stage"
    if upd_stage.exists():
        shutil.rmtree(upd_stage)
    upd_paths = [
        "usr/local",
        "usr/share/ztos-waydroid",
        "usr/lib/modules",
        "etc/systemd/system",
        "etc/udev/rules.d",
        "etc/umtprd",
        "etc/polkit-1",
    ]
    for rel in upd_paths:
        dst = upd_stage / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(
            ["debugfs", "-R", f"rdump /{rel} {dst.parent}", str(rootimg)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    for p in list(upd_stage.rglob("*")):
        if p.is_symlink() and os.readlink(p).startswith("/"):
            p.unlink()
    has_update_tar = any(upd_stage.rglob("*"))
    if has_update_tar:
        subprocess.run(["tar", "-czf", str(update_tar), "-C", str(upd_stage), "."], check=True)
    shutil.rmtree(upd_stage, ignore_errors=True)

    chunk_max = 1024 * 1024 * 1024  # 1 GiB chunks avoid BusyBox unzip 2G/4G Zip64 limits
    part_names = []
    zip_path.unlink(missing_ok=True)
    try:
        with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_STORED, allowZip64=True) as zf:
            with gz_tmp.open("rb") as gz_f:
                idx = 0
                while True:
                    chunk_path = s.dir / f"root.img.gz.{idx:02d}"
                    remaining = chunk_max
                    wrote = 0
                    with chunk_path.open("wb") as cf:
                        while remaining > 0:
                            buf = gz_f.read(min(4 * 1024 * 1024, remaining))
                            if not buf:
                                break
                            cf.write(buf)
                            wrote += len(buf)
                            remaining -= len(buf)
                    if wrote == 0:
                        chunk_path.unlink(missing_ok=True)
                        break
                    name = chunk_path.name
                    part_names.append(name)
                    zf.write(chunk_path, arcname=name)
                    chunk_path.unlink(missing_ok=True)
                    idx += 1

            if has_update_tar:
                zf.write(update_tar, arcname="update.tar.gz")
            if has_boot:
                zf.write(bootimg, arcname="boot.img")

            parts_str = " ".join(part_names)
            boot_block = ""
            if has_boot:
                boot_block = f'''
[ -e "$P/BOOT" ] || abort "BOOT partition not found under $P"
ui "Flashing kernel to BOOT..."
unzip -p "$ZIP" boot.img | dd of="$P/BOOT" bs=1048576 || abort "Failed writing BOOT"
sync
ui "Verifying BOOT..."
ACTUAL_BOOT=$(head -c {boot_size} "$P/BOOT" | sha256sum | cut -d' ' -f1)
[ "$ACTUAL_BOOT" = "{boot_sha}" ] || abort "BOOT checksum mismatch ($ACTUAL_BOOT)"
'''
            else:
                boot_block = f'''
ui "Note: boot.img not bundled; flash out/ztos-{s.target}-boot.img separately if needed."
'''

            updater = f'''#!/sbin/sh
OUTFD="$2"
ZIP="$3"

ui() {{
    printf 'ui_print %s\\nui_print\\n' "$1" > "/proc/self/fd/$OUTFD"
}}
abort() {{
    ui "ERROR: $1"
    exit 1
}}

ui "========================================"
ui "  ztOS for {s.target} ({gsi_version()})"
ui "========================================"

P="/dev/block/platform/11120000.ufs/by-name"
[ -d "$P" ] || P="/dev/block/by-name"
[ -e "$P/USERDATA" ] || abort "USERDATA partition not found under $P"

ui "Unmounting /data..."
umount /data 2>/dev/null || true
umount /sdcard 2>/dev/null || true

MODE="clean"
ALREADY_MOUNTED=0
MNT="/tmp/ztos-mnt"
mkdir -p "$MNT"
if grep -q " /data " /proc/mounts 2>/dev/null; then
    ALREADY_MOUNTED=1
    MNT="/data"
fi
if [ "$ALREADY_MOUNTED" = 1 ] || mount -o ro "$P/USERDATA" "$MNT" 2>/dev/null; then
    if [ -x "$MNT/usr/local/bin/ztmetro" ] && unzip -l "$ZIP" update.tar.gz >/dev/null 2>&1; then
        ui "----------------------------------------"
        ui "Existing ztOS installation detected!"
        ui "  VOL UP (or wait 10s) = Update (Keep Data)"
        if [ "$ALREADY_MOUNTED" = 0 ]; then
            ui "  VOL DOWN             = Clean Install (WIPE)"
        fi
        ui "----------------------------------------"
        CHOICE="update"
        if [ "$ALREADY_MOUNTED" = 0 ] && command -v getevent >/dev/null 2>&1; then
            KEY=$(timeout 10 sh -c 'getevent -l 2>/dev/null | while read -r line; do case "$line" in *KEY_VOLUMEUP*DOWN*) echo update; break ;; *KEY_VOLUMEDOWN*DOWN*) echo clean; break ;; esac; done' || true)
            [ -n "$KEY" ] && CHOICE="$KEY"
        fi
        MODE="$CHOICE"
    elif [ "$ALREADY_MOUNTED" = 1 ]; then
        abort "USERDATA (/data) is busy; move zip to SD/OTG or use adb sideload for clean install."
    fi
    [ "$ALREADY_MOUNTED" = 0 ] && umount "$MNT" 2>/dev/null || true
fi

if [ "$MODE" = "update" ]; then
    ui "Updating ztOS in-place (preserving user data)..."
    if [ "$ALREADY_MOUNTED" = 0 ]; then
        e2fsck -pf "$P/USERDATA" 2>/dev/null || true
        mount -o rw "$P/USERDATA" "$MNT" || abort "Failed mounting USERDATA for update"
    fi
    unzip -p "$ZIP" update.tar.gz | tar -xz -C "$MNT" || {{ [ "$ALREADY_MOUNTED" = 0 ] && umount "$MNT" 2>/dev/null || true; abort "Failed extracting update.tar.gz"; }}
    sync
    [ "$ALREADY_MOUNTED" = 0 ] && {{ umount "$MNT" || abort "Failed unmounting USERDATA"; }}
else
    ui "Clean install: flashing root filesystem to USERDATA..."
    (
        for part in {parts_str}; do
            unzip -p "$ZIP" "$part" || exit 1
        done
    ) | gzip -dc | dd of="$P/USERDATA" bs=4194304 || abort "Failed writing USERDATA"
    sync

    ui "Verifying USERDATA..."
    ACTUAL_ROOT=$(head -c {root_size} "$P/USERDATA" | sha256sum | cut -d' ' -f1)
    [ "$ACTUAL_ROOT" = "{root_sha}" ] || abort "USERDATA checksum mismatch ($ACTUAL_ROOT)"
fi
{boot_block}
ui "Done! Reboot to system."
exit 0
'''
            zi = zipfile.ZipInfo("META-INF/com/google/android/update-binary")
            zi.external_attr = 0o755 << 16
            zf.writestr(zi, updater)
            zf.writestr("META-INF/com/google/android/updater-script", "#dummy\n")
    finally:
        gz_tmp.unlink(missing_ok=True)
        update_tar.unlink(missing_ok=True)
    return zip_path


def output(s: Settings) -> Path:
    """What a build leaves: the GSI or a PC's root as a tarball, else root.img."""
    if s.target == "gsi":
        return s.dir / gsi_name(s.machine)
    if s.target in TAR_TARGETS:
        return s.dir / f"ztos-{s.target}-{gsi_version()}-{s.machine}.tar.zst"
    return s.dir / "root.img"


def build(s: Settings) -> Path:
    check_host(s.machine)
    fetch_tarball(s.machine)
    log = s.dir / "build.log"
    rootimg = output(s)
    if rootimg.exists() and not s.fresh:
        say(f"using existing system image: {rootimg}")
    else:
        say(f"building ztOS for {s.target} (log: {log})")
        run_stage(s, log)
    if s.target in TAR_TARGETS:
        tarball = rootimg
        digest = subprocess.run(["sha256sum", tarball.name], cwd=s.dir, check=True,
                                capture_output=True, text=True).stdout
        (s.dir / (tarball.name + ".sha256")).write_text(digest)
        say(f"ready: {tarball} ({tarball.stat().st_size // (1024 ** 2)} MB)" +
            (", the GSI for ztConflo (--gsi)" if s.target == "gsi" else
             ": installer/ztos install --target fujitsu-tablet puts it in a btrfs subvolume"))
        return tarball
    if s.target == "qemu":
        disk = make_qemu_disk(s)
        (s.dir / "root.img").unlink(missing_ok=True)
        say(f"ready: {disk} ({disk.stat().st_size // (1024 ** 3)} GB)")
        return disk
    image = s.dir / "root.img"
    if s.target in ("dreamlte", "dream2lte"):
        twrp_zip = make_twrp_zip(s)
        say(f"ready: {twrp_zip} ({twrp_zip.stat().st_size // (1024 ** 2)} MB, flash in TWRP or adb sideload)")
        return twrp_zip
    say(f"ready: {image} (the root filesystem, for USERDATA)")
    return image
