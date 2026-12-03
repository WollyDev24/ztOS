# The Galaxy S8+ (SM-G955F, dream2lte) device layer, run by the installer
# inside the build namespace after the GSI part, with $R (the root), $DEVSRC
# (this folder: vendor/, overlay/, kernel/, packages.txt), $DEVROOT (the
# device repository; ztOSMobile itself before the split), step and ch (run in
# the root). Everything here is the S8+'s own: the GSI carries none of it.
#
# The kernel is mainline 7.3/7.4 with the dream2lte-mainline patches, built by
# kernel/build-boot.sh into $DEVROOT/build/dream2lte (the boot image is
# flashed on its own; this layer installs its modules). No Samsung firmware
# goes into the image: ztos-d2l-firmware copies it from the phone at first
# boot. Tested on an SM-G955F (2026-12-03).
D=$DEVSRC
K=$DEVROOT/build/dream2lte

step "adding the Galaxy S8+ device layer"
if ! ls -d "$K"/modules/lib/modules/*/ > /dev/null 2>&1 || [ ! -x "$K/kfw" ]; then
	echo "no dream2lte kernel build in $K:" \
		"run devices/samsung-dream2lte/kernel/build-boot.sh first" >&2
	exit 1
fi

# ztOSIAL: the manifest (every backend is a GSI one: no vendor module yet)
install -d "$R/vendor/ztos"
cp -a "$D/vendor/ztos/." "$R/vendor/ztos/"
install -m644 "$D/README.md" "$R/vendor/ztos/README-dream2lte.md"
chown -R 0:0 "$R/vendor"

cp -a "$D/overlay/." "$R/"                   # fstab, firmware copy, Bluetooth address, audio route
if [ -f "$R/etc/fstab" ]; then
	sed -i 's/\([[:space:]]\)default\([,[:space:]]\)/\1defaults\2/g' "$R/etc/fstab"
fi
chmod 755 "$R"/usr/local/sbin/ztos-d2l-*

# kfw finds the CPU frequency plugin inside a Samsung kernel (ztos-d2l-firmware)
install -Dm755 "$K/kfw" "$R/usr/local/libexec/ztos-d2l/kfw"

# the kernel's modules, for the version(s) build-boot.sh made
for moddir in "$K"/modules/lib/modules/*/; do
	kver=$(basename "$moddir")
	rm -rf "$R/usr/lib/modules/$kver"
	install -d "$R/usr/lib/modules"
	cp -a "$moddir" "$R/usr/lib/modules/$kver"
	rm -f "$R/usr/lib/modules/$kver/build" "$R/usr/lib/modules/$kver/source"
	ch depmod -a "$kver" > /dev/null 2>&1 || true
done
chown -R 0:0 "$R/usr/lib/modules"

# ztOSCOR-U: the GSI's list is the S9's (zrn-led/-haptic/-hotplug, Cirrus
# audio, the sensor hub, its modem start). Here: the MAX77865 PMIC driver
# (vibration motor and notification LED, built with the kernel), no hotplug
# module (the kernel powers idle cores down), no sensor hub driver, sound
# from the ABOX card through PipeWire. The modem start is left out until it
# is ported (cbd must get a copy of EFS, not the real one).
install -d "$R/etc/ztoscoru"
cat > "$R/etc/ztoscoru/components" <<'COMP'
# ztOSCOR-U on the Galaxy S8+ (dream2lte). kind|id|argument|title
module|max77865_pmic|max77865-pmic|Vibration motor and notification light
unit|ztoscorenetworking.service||ztOSCoreNetworking: calls, messages, data
unit|zrnperfd.service||Performance
session|ztapps||App list
COMP

# zboot-firstboot and zboot-usb-gadget are every phone's (rootfs/overlay):
# grow the root to USERDATA, make the user; NCM + serial on 172.16.42.1.
DEVICE_UNITS="zboot-firstboot zboot-usb-gadget ztos-d2l-firmware ztos-d2l-btaddr ztos-d2l-audio bluetooth"
# zrnperfd is not ours to turn off: ztoscoru starts it on demand. On this
# phone it runs on the manifest's Perf1 topology (both clusters, the
# exynos8895_tmu zones, the G71's devfreq, no hotplug), capping the clusters
# when idle or screen-off and lifting the caps on touch; schedutil and
# panfrost's simple_ondemand scale the clocks under those caps.
