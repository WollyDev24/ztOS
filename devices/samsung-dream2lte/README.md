# ztOS device layer: Samsung Galaxy S8+ (SM-G955F, dream2lte)

**Status: boots and runs ztOS on an SM-G955F** (tested 2026-12-03): display,
touch, ztMETRO, speaker and headphones, WiFi, Bluetooth, vibration, the
notification LED, charging and battery, CPU and GPU scaling, s2idle. Not yet:
the modem, calls, sensors (see the end). Keep TWRP in RECOVERY and a backup of
BOOT and EFS before trying it.

Only the Exynos SM-G955F (and probably G955FD/N, untested). The US SM-G955U is
a Snapdragon 835 phone and cannot use any of this.

<table>
<tr>
<td align="center"><img src="../../docs/screenshots/dream2lte/start.png" width="180"><br><b>Start</b></td>
<td align="center"><img src="../../docs/screenshots/dream2lte/app-list.png" width="180"><br><b>App list</b></td>
<td align="center"><img src="../../docs/screenshots/dream2lte/about.png" width="180"><br><b>About</b></td>
<td align="center"><img src="../../docs/screenshots/dream2lte/bluetooth.png" width="180"><br><b>Bluetooth</b></td>
<td align="center"><img src="../../docs/screenshots/dream2lte/action-center.png" width="180"><br><b>Action center</b></td>
</tr>
</table>

Screenshots: `scripts/s8p-grab.sh shot.png` over the USB link (ffmpeg's
kmsgrab on the phone, so it is exactly what the display shows).

## Where the hardware support comes from

The kernel is **mainline Linux at the base of
[dream2lte-mainline](https://github.com/proshiv85-byte/dream2lte-mainline)**
(7.3 / the start of the 7.4 merge window, `patches/BASE`) with its ~60 patches,
pinned to commit `01355fe5e10c2be963154aeddc28d20fef0e9e12`. That project
reports on its own ARMtix (Artix) system: CPUs with frequency scaling and core
idle, Mali-G71 (panfrost), display and brightness, touch, UFS, WiFi and
Bluetooth (BCM4361), USB device and host, charging, fuel gauge, RTC, microSD,
MFC video decoding, headphone and loudspeaker playback, s2idle, LTE data, and
the front camera. Missing there: deep sleep, earpiece and microphones, calls
and SMS, the rear camera, vibration, the notification LED, sensors, NFC.

This layer adds what ztOS needs on top: the ztOSIAL manifest, the boot flow
into ztOS's root, firmware handling, and ztOS's kernel config.

## What is in this folder

| File | What it does |
|---|---|
| `vendor/ztos/manifest.toml` | ztOSIAL: generic backends for Power1, Perf1, Display1, Sleep1 (all required by the GSI), Accel1, AudioDevice1, Haptics1, Lights1; `none` for what this kernel cannot drive |
| `layer.sh` | run by the installer: manifest, overlay, kernel modules, `kfw`; enables the units below |
| `packages.txt` | bluez, bluez-utils |
| `kernel/build-boot.sh` | fetches mainline at BASE, applies dream2lte-mainline's patches and then ztOS's (`kernel/patches/`), merges `kernel/ztos.fragment`, checks the GSI's kernel contract, builds the Image, modules and DTB, and packs `out/ztos-dream2lte-boot.img` with dream2lte-mainline's boot shim |
| `kernel/ztos.fragment` | the GSI's kernel contract (cgroups, PSI, namespaces, binderfs, zram...) and module version `-ztos-dream2lte` |
| `overlay/etc/fstab` | root by label `ztos-root` |
| `ztos-d2l-firmware` (+ .service) | first boot: copies WiFi, Bluetooth, audio DSP and MFC firmware from VENDOR, and the CPU frequency plugin out of the Samsung kernel in RECOVERY/BOOT; reboots once if it copied anything |
| `ztos-d2l-btaddr` (+ .service) | sets the BCM4361's real address from EFS before bluetoothd |
| `ztos-d2l-audio` (+ .service) | sets the output route (`Speaker`, or `OUTPUT=Headphones` in `/etc/ztos/d2l-audio.conf`) |
| `kernel/patches/0001-…abox-start-the-UAIFs-before-….patch` | the ABOX started its DMA before the I2S port (UAIF) that paces it was running; the DMA then free-ran and a stream drained dozens of times too fast (a shriek). The UAIFs now start in prepare, 5 ms before the trigger |
| `overlay/etc/wireplumber/…/51-ztos-d2l-alsa.conf` | PipeWire plays to the card in S16LE on period interrupts (2 x 2048 frames): in S32 and with timer scheduling the speaker screeched |
| `kernel/patches/0002-Input-add-a-Maxim-MAX77865-….patch` | the vibration motor (PWM1, a force-feedback input device) and the RGB notification LED (`red/green/blue:status`) of the MAX77865 PMIC at I2C 0x66, plus the SoC PWM block and the board nodes |
| `/etc/ztoscoru/components` (written by `layer.sh`) | ztOSCOR-U's list for this phone: the MAX77865 driver, ztOSCoreNetworking, zrnperfd, the app list; none of the S9's modules (`zrn-led`, `zrn-haptic`, `zrn-hotplug`), Cirrus audio or sensor hub |

The GSI's own `zboot-firstboot` (grows the root into USERDATA, keeping
Samsung's crypto footer clear, and makes the user) and `zboot-usb-gadget`
(NCM network at 172.16.42.1 and a serial console over USB) are enabled too.

## Building

```sh
git clone https://github.com/proshiv85-byte/dream2lte-mainline third_party/dream2lte-mainline
git -C third_party/dream2lte-mainline checkout 01355fe5e10c2be963154aeddc28d20fef0e9e12

# a boot image of this phone's Samsung kernel, for the DTBH S-Boot needs
# (from TWRP: adb pull /dev/block/platform/11120000.ufs/by-name/BOOT stock/dream2lte/BOOT.img)

BUSYBOX=/path/to/static/aarch64/busybox \
    devices/samsung-dream2lte/kernel/build-boot.sh --dev-recovery
./installer/ztos build --target dream2lte
```

Needs an `aarch64-linux-gnu-` toolchain, `fdtput` (dtc), `bc`, `flex`,
`bison`, `git`, python3, and `lz4` if the Image is over 38 MiB. The first run
fetches mainline (shallow) into `build/dream2lte/linux`.

`--dev-recovery` makes every reset or panic of the new kernel land in TWRP
instead of boot-looping: use it until the phone boots ztOS reliably.

`ztos install --target dream2lte` prints the flashing steps and stops: the
installer never writes to a phone. `ztos guide` prints them too.

## Installing by hand (untested)

From TWRP, with the phone on USB. This **erases internal storage**.
Some TWRP builds have no `/dev/block/by-name/`; the links are always under
`/dev/block/platform/11120000.ufs/by-name/` (`P` below). USERDATA is `sda27`
on most units and `sda28` on some: go by name, never by number.

```sh
P=/dev/block/platform/11120000.ufs/by-name

# 0. back up BOOT, RECOVERY and EFS first (keep them off the phone)
for p in BOOT RECOVERY EFS; do adb pull $P/$p stock/dream2lte/$p.img; done

# 1. the root filesystem into USERDATA (TWRP must not have /data mounted)
adb shell umount /data
adb exec-in "dd of=$P/USERDATA bs=4M" < build/ztos/dream2lte/root.img
adb shell "head -c $(stat -c %s build/ztos/dream2lte/root.img) $P/USERDATA | sha256sum"
sha256sum build/ztos/dream2lte/root.img          # the two must match

# 2. the kernel into BOOT
adb exec-in "dd of=$P/BOOT bs=1M" < out/ztos-dream2lte-boot.img
adb shell "head -c $(stat -c %s out/ztos-dream2lte-boot.img) $P/BOOT | sha256sum"
cat out/ztos-dream2lte-boot.img.sha256           # the two must match
```

To go back: `adb exec-in "dd of=$P/BOOT bs=1M" < stock/dream2lte/BOOT.img`.

Keep TWRP in RECOVERY: once ztOS's kernel is in BOOT, TWRP's kernel is where
`ztos-d2l-firmware` finds the CPU frequency plugin.

Then reboot to system. The first boot copies the firmware and reboots once;
after that, `ssh` to 172.16.42.1 over USB.

## Not done yet

| Area | State |
|---|---|
| Modem (Modem1) | not started by ztOSCOR-U (the S9's start script mounts EFS read-write; cbd must get a copy). The kernel gives LTE data with Samsung's `cbd` from VENDOR; ztOSCoreNetworking speaks the S9's IPC; a dream2lte backend (AT on `/dev/umts_router`, rmnet0) is to be written |
| Calls (CallAudio1) | no earpiece, microphones or CP voice path in the kernel |
| Sensors (Sensors1) | behind Samsung's sensor hub MCU; no mainline driver |
| Mesa on the G71 | panfrost's `fwidth()` is wrong on the G71 (dream2lte-mainline `tools/mesa-g71`); ztMETRO may draw antialiased edges wrongly until that fix is packaged |
| Flashing | manual only; no `scripts/flash*` for the S8+ |
| Settings > system | the processor and graphics lines show the S9's chip (Exynos 9810, Mali-G72): ztMETRO has them written in |
| Audio formats | the card offers S32 but it screeches (amp BCLK ratio, untested path); PipeWire is pinned to S16LE. Fix the driver or drop S32 from it |

## Credits

- **ztOS** (ztMETRO, ztOSIAL, the GSI, the installer, the Galaxy S9 port):
  [Zerone Laboratories](https://github.com/Zerone-Laboratories/ztOS).
- **dream2lte-mainline**: the S8+'s mainline kernel patches, device tree,
  S-Boot shim, initramfs, `kfw` and the hardware notes this layer is built on,
  by [proshiv85-byte](https://github.com/proshiv85-byte/dream2lte-mainline).
- **The S8+ port**: this device layer, the ABOX start fix (kernel patch 0001),
  the MAX77865 vibration motor and LED driver (0002), PipeWire settings and
  first-boot firmware copy, by [homecharlygit](https://github.com/homecharlygit),
  written with Claude (Anthropic).
- Linux, Arch Linux ARM, PipeWire, BlueZ and the rest of the free software
  ztOS runs on, under their own licences.
