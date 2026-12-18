#!/bin/bash
# Build ztOS's boot image for the Samsung Galaxy S8 (dreamlte, SM-G950F) or
# Galaxy S8+ (dream2lte, SM-G955F): mainline Linux at dream2lte-mainline's
# base commit with its patches, its initramfs (mounts USERDATA by GPT name and
# switches to /sbin/init), ztOS's config additions (kernel/ztos.fragment),
# wrapped in its boot shim and packed as a Samsung boot image.
#
#   devices/samsung-dream/kernel/build-boot.sh [--device dreamlte|dream2lte] [--dev-recovery] [--lz4]
#     --device         target device: dreamlte (S8) or dream2lte (S8+, default)
#     --dev-recovery   every reset or panic of the new kernel lands in TWRP
#                      (RECOVERY) instead of boot-looping: use for bring-up
#     --lz4            carry the Image LZ4-compressed (needs lz4; ~15 s slower
#                      to boot); chosen by itself when the Image would not fit
#
# Environment:
#   BUSYBOX       a static aarch64 busybox for the initramfs (required)
#   D2L_SRC       dream2lte-mainline checkout
#                 (default: third_party/dream2lte-mainline)
#   STOCK_BOOT    a boot image of this phone's Samsung kernel (stock or TWRP),
#                 for the DTBH S-Boot insists on (default:
#                 stock/<device>/BOOT.img). Without it, everything but the
#                 boot image is built.
#   CROSS_COMPILE aarch64 cross toolchain prefix (default aarch64-linux-gnu-)
#
# Output: build/<device>/{modules,kfw} for the device layer (layer.sh), and
# out/ztos-<device>-boot.img (+ .sha256). Nothing is flashed.
set -euo pipefail
COMMON=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ROOT=$(cd "$COMMON/../.." && pwd)
D2L=${D2L_SRC:-$ROOT/third_party/dream2lte-mainline}
# the dream2lte-mainline commit this layer was written against
D2L_COMMIT=01355fe5e10c2be963154aeddc28d20fef0e9e12
CROSS=${CROSS_COMPILE:-aarch64-linux-gnu-}
GSI_JSON=$ROOT/ial/gsi.json

DEVICE=dream2lte
DEV_RECOVERY=0 LZ4=
while [ $# -gt 0 ]; do
	case "$1" in
	--device)
		[ $# -ge 2 ] || { echo "--device requires dreamlte or dream2lte" >&2; exit 2; }
		DEVICE=$2; shift ;;
	--dev-recovery) DEV_RECOVERY=1 ;;
	--lz4) LZ4=1 ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
	shift
done

case "$DEVICE" in
dreamlte|dream2lte) ;;
*) echo "unknown --device '$DEVICE' (expected dreamlte or dream2lte)" >&2; exit 2 ;;
esac

B=$ROOT/build/$DEVICE
STOCK_BOOT=${STOCK_BOOT:-$ROOT/stock/$DEVICE/BOOT.img}
OUT=$ROOT/out/ztos-$DEVICE-boot.img
DTB_NAME=exynos8895-$DEVICE.dtb

die() { echo "build-boot: $*" >&2; exit 1; }
say() { echo "build-boot: $*"; }

# ---- inputs -------------------------------------------------------------------
[ -d "$D2L/patches" ] || die "no dream2lte-mainline at $D2L:
  git clone https://github.com/proshiv85-byte/dream2lte-mainline $D2L
  git -C $D2L checkout $D2L_COMMIT"
have=$(git -C "$D2L" rev-parse HEAD 2>/dev/null || echo unknown)
if [ "$have" != "$D2L_COMMIT" ]; then
	[ "${D2L_ALLOW_UNPINNED:-0}" = 1 ] ||
		die "$D2L is at $have, this layer expects $D2L_COMMIT (D2L_ALLOW_UNPINNED=1 to try anyway)"
	say "WARNING: dream2lte-mainline at $have, not the tested $D2L_COMMIT"
fi
[ -n "${BUSYBOX:-}" ] && [ -f "$BUSYBOX" ] || die "set BUSYBOX to a static aarch64 busybox"
for tool in "${CROSS}gcc" git make python3 fdtput bc flex bison; do
	command -v "$tool" > /dev/null || die "missing $tool"
done
BASE=$(cat "$D2L/patches/BASE")

# ---- the kernel tree: mainline at BASE plus the patches -------------------------
# a stamp of what the tree was made from, so a changed patch set is noticed
# ztOS's own fixes (kernel/patches) go on top of dream2lte-mainline's
ZPATCHES=$(ls "$COMMON"/kernel/patches/*.patch 2>/dev/null || true)
stamp=$( { echo "$DEVICE"; echo "$BASE"; cat "$D2L"/patches/*.patch $ZPATCHES; } | sha256sum | cut -d' ' -f1)
SRC=$B/linux
if [ -d "$SRC/.git" ]; then
	[ "$(cat "$B/linux.stamp" 2>/dev/null)" = "$stamp" ] ||
		die "$SRC was made from other patches: remove it (rm -rf $SRC $B/linux.stamp) to start again"
else
	say "fetching mainline $BASE (shallow) and applying $(ls "$D2L"/patches/*.patch | wc -l) + $(echo $ZPATCHES | wc -w) (ztOS) patches"
	mkdir -p "$B"
	rm -rf "$SRC"
	git init -q "$SRC"
	git -C "$SRC" fetch -q --depth 1 https://github.com/torvalds/linux.git "$BASE"
	git -C "$SRC" checkout -q -b "$DEVICE" FETCH_HEAD
	git -C "$SRC" -c user.name=ztos-build -c user.email=ztos-build@localhost \
		am -q "$D2L"/patches/*.patch $ZPATCHES
	if [ "$DEVICE" = dreamlte ]; then
		# Derive exynos8895-dreamlte.dts from the patched dream2lte DTS:
		# identical Exynos 8895 board except model, compatible, 3000 mAh battery,
		# sound card name, and Samsung S6SY761 touchscreen at 0x48 (instead of STMFTS8 at 0x49).
		DTS_DIR=$SRC/arch/arm64/boot/dts/exynos
		python3 - "$DTS_DIR/exynos8895-dream2lte.dts" "$DTS_DIR/exynos8895-dreamlte.dts" <<'PY'
import re, sys
src, dst = sys.argv[1], sys.argv[2]
text = open(src).read()
text = text.replace('Samsung Galaxy S8+', 'Samsung Galaxy S8')
text = text.replace('dream2lte/SM-G955F', 'dreamlte/SM-G950F')
text = text.replace('SM-G955F', 'SM-G950F')
text = text.replace('"samsung,dream2lte"', '"samsung,dreamlte"')
text = text.replace('charge-full-design-microamp-hours = <3500000>;',
                    'charge-full-design-microamp-hours = <3000000>;')
text = text.replace('model = "dream2lte";', 'model = "dreamlte";')
assert '&hsi2c_23 {\n\tstatus = "okay";\n' in text, 'hsi2c_23 block not found in exynos8895-dream2lte.dts'
text = text.replace('&hsi2c_23 {\n\tstatus = "okay";\n',
                    '&hsi2c_23 {\n\tclock-frequency = <400000>;\n\tstatus = "okay";\n', 1)
s6sy = """\ttouchscreen@48 {
\t\tcompatible = "samsung,s6sy761";
\t\treg = <0x48>;

\t\tinterrupt-parent = <&gpa1>;
\t\tinterrupts = <0 IRQ_TYPE_LEVEL_LOW>;

\t\tpinctrl-0 = <&ts_int>;
\t\tpinctrl-names = "default";

\t\tavdd-supply = <&tsp_avdd>;
\t\tvdd-supply = <&tsp_io>;
\t};"""
text, n = re.subn(r'\ttouchscreen@49 \{.*?\n\t\};', s6sy, text, count=1, flags=re.S)
assert n == 1, 'touchscreen@49 block not found in exynos8895-dream2lte.dts'
old_avdd = """\t\t\ttsp_avdd: LDO35 {
\t\t\t\tregulator-name = "tsp_avdd";
\t\t\t\tregulator-min-microvolt = <3300000>;
\t\t\t\tregulator-max-microvolt = <3300000>;
\t\t\t};"""
new_avdd = """\t\t\ttsp_avdd: LDO35 {
\t\t\t\tregulator-name = "tsp_avdd";
\t\t\t\tregulator-min-microvolt = <3000000>;
\t\t\t\tregulator-max-microvolt = <3000000>;
\t\t\t};"""
assert old_avdd in text, 'tsp_avdd LDO35 block not found in exynos8895-dream2lte.dts'
text = text.replace(old_avdd, new_avdd, 1)
comp_regs = """\t\tregulators {
\t\t\ts2mpb02_buck1: buck1 {
\t\t\t\tregulator-name = "s2mpb02_buck1";
\t\t\t\tregulator-min-microvolt = <1300000>;
\t\t\t\tregulator-max-microvolt = <1300000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\ts2mpb02_bb: bb {
\t\t\t\tregulator-name = "s2mpb02_bb";
\t\t\t\tregulator-min-microvolt = <3100000>;
\t\t\t\tregulator-max-microvolt = <3100000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\tcomp_core_08: buck2 {
\t\t\t\tregulator-name = "vddd_core_0p8_comp";
\t\t\t\tregulator-min-microvolt = <800000>;
\t\t\t\tregulator-max-microvolt = <800000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\tcomp_noret: ldo1 {
\t\t\t\tregulator-name = "vddd_noret_0p9_comp";
\t\t\t\tregulator-min-microvolt = <950000>;
\t\t\t\tregulator-max-microvolt = <950000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\tcomp_core_10: ldo2 {
\t\t\t\tregulator-name = "vddd_core_1p0_comp";
\t\t\t\tregulator-min-microvolt = <1000000>;
\t\t\t\tregulator-max-microvolt = <1000000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\tcomp_ret: ldo4 {
\t\t\t\tregulator-name = "vddd_ret_1p0_comp";
\t\t\t\tregulator-min-microvolt = <1050000>;
\t\t\t\tregulator-max-microvolt = <1050000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\tvt_vddd: ldo5 {"""
assert '\t\tregulators {\n\t\t\tvt_vddd: ldo5 {' in text
text = text.replace('\t\tregulators {\n\t\t\tvt_vddd: ldo5 {', comp_regs, 1)
ldo789 = """\t\t\tvt_vddio: ldo6 {
\t\t\t\tregulator-name = "vddio_1p8_vt";
\t\t\t\tregulator-min-microvolt = <1800000>;
\t\t\t\tregulator-max-microvolt = <1800000>;
\t\t\t};

\t\t\tcam_vddio: ldo7 {
\t\t\t\tregulator-name = "vddio_1p8_cam";
\t\t\t\tregulator-min-microvolt = <1800000>;
\t\t\t\tregulator-max-microvolt = <1800000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\tcomp_vddio: ldo8 {
\t\t\t\tregulator-name = "vddio_1p8_comp";
\t\t\t\tregulator-min-microvolt = <1800000>;
\t\t\t\tregulator-max-microvolt = <1800000>;
\t\t\t\tregulator-always-on;
\t\t\t};

\t\t\tcomp_vdda: ldo9 {
\t\t\t\tregulator-name = "vdda_1p8_comp";
\t\t\t\tregulator-min-microvolt = <1800000>;
\t\t\t\tregulator-max-microvolt = <1800000>;
\t\t\t\tregulator-always-on;
\t\t\t};"""
old_ldo6 = """\t\t\tvt_vddio: ldo6 {
\t\t\t\tregulator-name = "vddio_1p8_vt";
\t\t\t\tregulator-min-microvolt = <1800000>;
\t\t\t\tregulator-max-microvolt = <1800000>;
\t\t\t};"""
assert old_ldo6 in text
text = text.replace(old_ldo6, ldo789, 1)
assert '\t\treset-gpios = <&gpc0 3 GPIO_ACTIVE_LOW>;' in text
text = text.replace('\t\treset-gpios = <&gpc0 3 GPIO_ACTIVE_LOW>;',
                    '\t\treset-gpios = <&gpc0 3 GPIO_ACTIVE_LOW>;\n\t\tcomp-reset-gpios = <&gpc1 1 GPIO_ACTIVE_LOW>;', 1)
assert '\t\tcompatible = "samsung,s2mpb02";\n\t\treg = <0x59>;' in text
text = text.replace('\t\tcompatible = "samsung,s2mpb02";\n\t\treg = <0x59>;',
                    '\t\tcompatible = "samsung,s2mpb02";\n\t\treg = <0x59>;\n\t\ttorch-gpios = <&gpc0 2 GPIO_ACTIVE_HIGH>;\n\t\tflash-gpios = <&gpc0 1 GPIO_ACTIVE_HIGH>;', 1)
open(dst, 'w').write(text)
PY
		if ! grep -q "exynos8895-dreamlte.dtb" "$DTS_DIR/Makefile"; then
			echo 'dtb-$(CONFIG_ARCH_EXYNOS) += exynos8895-dreamlte.dtb' >> "$DTS_DIR/Makefile"
		fi
	fi
	echo "$stamp" > "$B/linux.stamp"
fi

# ---- the initramfs: dream2lte-mainline's, with its helpers built here ----------
T=$B/initramfs
mkdir -p "$T"
${CROSS}gcc -Os -static -nostdlib -fno-stack-protector -o "$T/rbt" "$D2L/tools/rbt.c"
${CROSS}gcc -O2 -static -o "$T/devmem" "$D2L/tools/devmem.c"
${CROSS}gcc -O2 -static -Wall -o "$T/chgmode" "$D2L/tools/chgmode.c"
install -m755 "$D2L/initramfs/boot/init" "$T/init"
cat > "$T/list.txt" <<EOF
dir /bin 755 0 0
dir /dev 755 0 0
dir /proc 755 0 0
dir /sys 755 0 0
dir /tmp 755 0 0
dir /mnt 755 0 0
nod /dev/console 600 0 0 c 5 1
nod /dev/kmsg 644 0 0 c 1 11
file /bin/busybox $(realpath "$BUSYBOX") 755 0 0
file /bin/rbt $T/rbt 755 0 0
file /bin/devmem $T/devmem 755 0 0
file /bin/chgmode $T/chgmode 755 0 0
file /init $T/init 755 0 0
EOF

# kfw: finds the CPU frequency plugin in a Samsung kernel (ztos-d2l-firmware)
${CROSS}gcc -O2 -static -Wall -o "$B/kfw" "$D2L/tools/twrp/kfw.c"

# ---- configure: defconfig + dream2lte + ztOS ----------------------------------
K=$B/out
M=(make -C "$SRC" O="$K" ARCH=arm64 CROSS_COMPILE="$CROSS" LOCALVERSION= -j"$(nproc)")
mkdir -p "$K"
cat > "$B/local.fragment" <<EOF
CONFIG_LOCALVERSION="-ztos-$DEVICE"
# CONFIG_LOCALVERSION_AUTO is not set
CONFIG_INITRAMFS_SOURCE="$T/list.txt"
EOF
"${M[@]}" defconfig > /dev/null
"$SRC/scripts/kconfig/merge_config.sh" -m -O "$K" "$K/.config" \
	"$D2L/config/dream2lte.fragment" "$COMMON/kernel/ztos.fragment" "$B/local.fragment" > /dev/null
"${M[@]}" olddefconfig > /dev/null

# the GSI's kernel contract: hard options must be built in, soft ones are noted
python3 -I - "$GSI_JSON" "$K/.config" <<'PY'
import json, sys
contract = json.load(open(sys.argv[1]))['kernel_contract']
config = {}
for line in open(sys.argv[2]):
    if line.startswith('CONFIG_') and '=' in line:
        key, _, value = line.strip().partition('=')
        config[key[len('CONFIG_'):]] = value
hard = [o for o in contract['hard'] if config.get(o) != 'y']
soft = [o for o in contract['soft'] if config.get(o) not in ('y', 'm')]
for o in soft:
    print(f'build-boot: note: kernel contract (soft): CONFIG_{o} is off')
if hard:
    sys.exit('build-boot: kernel contract (hard) not met: ' + ', '.join('CONFIG_' + o for o in hard))
PY

# ---- build ----------------------------------------------------------------------
say "building the kernel, its modules and the device tree ($DTB_NAME)"
"${M[@]}" Image modules "exynos/$DTB_NAME"
rm -rf "$B/modules"
"${M[@]}" INSTALL_MOD_PATH="$B/modules" INSTALL_MOD_STRIP=1 modules_install > /dev/null
KVER=$(cat "$K/include/config/kernel.release")
say "kernel $KVER, modules in $B/modules/lib/modules/$KVER"

# ---- the boot image -----------------------------------------------------------
if [ ! -f "$STOCK_BOOT" ]; then
	say "no $STOCK_BOOT: modules and kfw are built (enough for the device layer)," \
		"but not the boot image. Back up BOOT from TWRP and set STOCK_BOOT."
	exit 0
fi
python3 -I "$D2L/tools/extract-dtbh.py" "$STOCK_BOOT" "$B/dt-4.4.img" > /dev/null

IMAGE=$K/arch/arm64/boot/Image
DTB=$K/arch/arm64/boot/dts/exynos/$DTB_NAME
# BOOT is 40 MiB; leave room for the shim, the DTB and the DTBH
if [ -z "$LZ4" ] && [ "$(stat -c %s "$IMAGE")" -gt $((38 * 1024 * 1024)) ]; then
	say "the Image is over 38 MiB: carrying it LZ4-compressed"
	LZ4=1
fi
[ -z "$LZ4" ] || command -v lz4 > /dev/null || die "missing lz4"
# the shim is built in a copy, so nothing is written into the dream2lte-mainline checkout
rm -rf "$B/shim"
cp -a "$D2L/shim" "$B/shim"
make -C "$B/shim" CROSS_COMPILE="$CROSS" IMAGE="$IMAGE" DTB="$DTB" \
	DEV_RECOVERY="$DEV_RECOVERY" LZ4="${LZ4:-0}" > /dev/null
mkdir -p "$(dirname "$OUT")"
python3 -I "$D2L/tools/mkbootimg.py" --kernel "$B/shim/shim.bin" --dt "$B/dt-4.4.img" -o "$OUT"
sha256sum "$OUT" | cut -d' ' -f1 > "$OUT.sha256"
say "$OUT ($KVER, dev-recovery=$DEV_RECOVERY, lz4=${LZ4:-0}); not flashed"
