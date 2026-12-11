# ztRecovery — Custom Metro Recovery for ztOS

A standalone, device-agnostic C11 custom recovery built on top of a device's TWRP kernel/ramdisk base, designed specifically for ztOS with Windows Phone 8.1 / ztMETRO UI, motion, and Linux/Android OS management.

## Architecture

- **`recovery/src/backend_fbdev.c`**: Linux framebuffer (`/dev/graphics/fb0` or `/dev/fb0`) & `evdev` touch/key input backend for ARM64 devices. Supports arbitrary RGB channel offsets, 32bpp/16bpp, double-buffering (`FBIOPAN_DISPLAY`), MT Protocol A/B, sub-25ms ghost-touch filtering, and vibrator haptics.
- **`recovery/src/backend_sdl.c`**: Desktop SDL2 simulator (`ztrecovery-sim`) with mouse-as-touch, keyboard shortcuts, and `--headless` PNG screenshot export.
- **`recovery/src/gfx.c`**: 32-bit ARGB software renderer with clip-rect stack, DPI-independent logical points (`scale = fb_w / 360.0`), `stb_truetype` font atlas (Selawik + DejaVu Sans Mono) with 1024-entry LRU cache, and procedural crisp Metro vector icons.
- **`recovery/src/metro.c`**: WP8.1 / ztMETRO physics and widgets — horizontal 4-tab Pivot hub with spring snap, row-by-row Turnstile page transitions (`128ms` out / `180ms` in, `33ms` stagger), 3D-feel press tilt/sink (`90ms` in / `200ms` out), inertial scroll + overscroll rubber-banding, 5-dot progress bar, swipe-to-confirm bar, and QWERTY/shell On-Screen Keyboard. Automatically syncs accent color and dark/light theme from `/data/home/<user>/.config/ztmetro/config`.
- **`recovery/src/fstab.c`**: Parses `/etc/twrp.flags` and `/etc/recovery.fstab` plus `/dev/block/*/by-name/*`. Hard-locks `EFS` / `sec_efs` as `PART_PROTECTED_RO` so no flash, wipe, format, or restore can ever write EFS.
- **`recovery/src/ops.c`**: Background worker for flashing Android ROM `.zip`s & ztOS installer `.zip`s (`META-INF/com/google/android/update-binary`, `OUTFD` pinned to fd `5`), raw `.img` flashing with SHA-256 readback verify, ADB sideload (`minadbd`), wipes/formatting, and safe backups/restores.
- **`recovery/src/os_mgr.c`**: Probes installed OS (`ztOS`, `Android`, `Linux`), kernel type, and Exynos 8895 `exynos8895_acpm_dvfs.fw` compatibility; manages named Boot/OS slots under `<storage>/ztRecovery/slots/`.
- **`recovery/src/rescue.c`**: `pstore`/`ramoops`/`dmesg` crash log viewer & exporter, `e2fsck` repair, interactive shell + `USERDATA` `chroot` terminal, USB gadget mode (`ADB`, `MTP+ADB`, `RNDIS`), reboot targets, and one-tap **Classic TWRP Fallback** (`twrp-recovery`).
- **`recovery/tools/ztrecovery-pack.py`**: Pure-Python TWRP repacker that preserves the device kernel, DTBH/DT, `init` scripts, `adbd`, `minadbd`, and `SEANDROIDENFORCE` trailer while swapping `/system/bin/recovery` for `ztrecovery` (keeping original TWRP at `/system/bin/twrp-recovery`) and compressing the ramdisk with kernel-compatible XZ CRC32.

## Building & Running

```sh
# Desktop simulator (interactive window)
make -C recovery sim
./recovery/build/ztrecovery-sim

# Unit tests
make -C recovery test

# Static ARM64 recovery binary
make -C recovery arm64

# Repack stock/dreamlte/RECOVERY.img -> out/ztrecovery-dreamlte.img (+ verify)
make -C recovery pack-dreamlte
```

### Simulator Controls
- **Left mouse drag/click**: Touch swipe / tap / hold
- **Mouse wheel**: Scroll vertically
- **`Esc` / `Backspace`**: Back
- **`Up` / `Down`**: Volume Up / Volume Down
- **`P`**: Power key
- **`F12`**: Save PNG screenshot to `/tmp/ztrecovery-shot.png`

### Headless Screenshot Mode
```sh
./recovery/build/ztrecovery-sim --headless --screenshot /tmp/shot.png --tab 0 --page main
```
`--tab` accepts `0..3` (`install`, `os`, `manage`, `rescue`); `--page` accepts `main`, `files`, `flash_confirm`, `console`, `wipe`, `backup`, `restore`, `logs`, `terminal`, `reboot`, `slot_save`.

## Flashing & Safety Notes
- **Never write EFS**: `EFS` holds the device IMEI and radio calibration. `ztrecovery` enforces read-only protection on `EFS` in both `fstab.c` and `ops.c` (only read-only backup is allowed).
- **Keep Samsung 4.4 recovery kernel**: On Galaxy S8/S8+ (`dreamlte`/`dream2lte`), `ztos-d2l-firmware` extracts `exynos8895_acpm_dvfs.fw` from the Samsung kernel inside `RECOVERY`. Repacking via `ztrecovery-pack.py` preserves that kernel byte-for-byte.
- **Classic TWRP Fallback**: Available anytime under `rescue -> reboot & fallback -> launch classic twrp`.
