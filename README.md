# ztOS for the Galaxy S8 & S8+

**BETA-1.3** — the ztOS GSI (0.2.3) with ztOSIAL, and the Samsung Galaxy S8
(SM-G950F / `dreamlte`) & S8+ (SM-G955F / `dream2lte`) device layers. What changed in each release:
[CHANGELOG.md](CHANGELOG.md).

> **This is a fork of [homecharlygit/ztOS](https://github.com/homecharlygit/ztOS)
> (itself a fork of [Zerone Laboratories' ztOS](https://github.com/Zerone-Laboratories/ztOS))
> maintained by [WollyDev24](https://github.com/WollyDev24/ztOS) with Samsung Galaxy S8 (`dreamlte`) support.**
> The device layers are in [devices/samsung-dreamlte](devices/samsung-dreamlte/README.md),
> [devices/samsung-dream2lte](devices/samsung-dream2lte/README.md), and [devices/samsung-dream](devices/samsung-dream/).
> Credits:
> - ztOS, ztMETRO, ztOSIAL, the GSI and the installer:
>   [Zerone Laboratories](https://github.com/Zerone-Laboratories/ztOS)
> - the S8/S8+ mainline kernel, drivers, boot shim and hardware notes that the
>   port is built on: [proshiv85-byte/dream2lte-mainline](https://github.com/proshiv85-byte/dream2lte-mainline)
> - the S8+ port (device layer, audio fix, vibration motor and LED driver):
>   [homecharlygit](https://github.com/homecharlygit), with Claude (Anthropic)
> - Galaxy S8 (`dreamlte`) bring-up, front camera/torch/Wi-Fi fixes, TWRP `.zip` packaging, `ztgallery` & `ztyoutube`:
>   [WollyDev24](https://github.com/WollyDev24)

ztOS is a phone operating system: the **ztMETRO** shell (Windows Phone 8.1's
look and motion) on Arch Linux ARM and mainline Linux, with its own apps, an
updater and an SDK for apps in Python and Qt. The ztMETRO Shell and its
components are written in C, and accelerated with OpenGL. This fork runs it
on the Galaxy S8+ (Exynos 8895), in QEMU, and on a Fujitsu ARROWS Tab.

> This ROM is in Beta. Open an issue in this repository if you have any problems with it.

>Your warranty is now void. I am not responsible for bricked devices, dead SD cards, thermonuclear war, or you getting fired because the alarm app failed. Please do some research if you have any concerns about features included in this ROM before flashing it! YOU are choosing to make these modifications, and if you point the finger at me for messing up your device, I will laugh at you.

**To install it on the S8 / S8+:** build the boot image (`devices/samsung-dreamlte/kernel/build-boot.sh --dev-recovery`)
and the system (`installer/ztos build --target dreamlte` or `dream2lte`), which
shrinks `root.img` to content size and packages `build/ztos/<target>/ztos-<target>.zip`
for **Install Zip** or `adb sideload` in TWRP (manual steps: [devices/samsung-dream2lte/README.md](devices/samsung-dream2lte/README.md),
short version: `installer/ztos guide`). Waydroid is optional and installed on demand
via `sudo ztos-waydroid-install`. To try ztOS on a computer: `installer/ztos install --target qemu` (see [installer/README.md](installer/README.md)).

**Jump to:** [Screenshots](#screenshots) · [Status: what works](#status) · [**Known quirks**](#known-quirks) (read before flashing) · [What is where](#what-is-where) · [The SDK](sdk/README.md) · [License](#license)

## Repositories

Since BETA-1 ztOS is a generic system image (GSI) plus one device layer per
phone, meeting at ztOSIAL, the Zerone Technologies Operating System Interface Abstraction Layer ([design/ztOSIAL.md](design/ztOSIAL.md)). Upstream
keeps each part in its own repository; this fork keeps everything in one
tree, and `scripts/split/split.py` cuts it into them.

| Repository | What it holds |
|---|---|
| [ztos-core](https://github.com/Zerone-Laboratories/ztos-core) | ztMETRO, the apps, the SDK, Android support and the system files in the GSI |
| [ztos-ial](https://github.com/Zerone-Laboratories/ztos-ial) | ztOSIAL: the interfaces, `ztos-iald`, the CLI, the C and Python clients, the porting guide (LGPL-2.1-or-later) |
| [ztos-build](https://github.com/Zerone-Laboratories/ztos-build) | the installer and `ztos build --target gsi` |
| [ztos-devices](https://github.com/Zerone-Laboratories/ztos-devices) | ztConflo's registry of phones |
| [ztconflo](https://github.com/Zerone-Laboratories/ztconflo) | builds ztOS for other phones, from the GSI (`--gsi`) |
| `devices/samsung-dream`, `samsung-dreamlte`, `samsung-dream2lte` (this fork) | the Galaxy S8 & S8+ device layers: shared Exynos 8895 kernel patches and build, firmware copy, ztOSIAL manifest |

## Screenshots

From the Galaxy S8+ (SM-G955F) running this fork, taken on the phone with
`scripts/s8p-grab.sh`:

<table>
<tr>
<td align="center"><img src="docs/screenshots/dream2lte/start.png" width="180"><br><b>Start</b></td>
<td align="center"><img src="docs/screenshots/dream2lte/app-list.png" width="180"><br><b>App list</b></td>
<td align="center"><img src="docs/screenshots/dream2lte/about.png" width="180"><br><b>About</b></td>
<td align="center"><img src="docs/screenshots/dream2lte/bluetooth.png" width="180"><br><b>Bluetooth</b></td>
<td align="center"><img src="docs/screenshots/dream2lte/action-center.png" width="180"><br><b>Action center</b></td>
</tr>
</table>

## What is where

| | |
|---|---|
| `ial/` | ztOSIAL: the hardware interfaces between the GSI and a phone ([ial/README.md](ial/README.md)) |
| `devices/` | device layers: `samsung-dream` (shared Exynos 8895 base), `samsung-dreamlte` (S8), `samsung-dream2lte` (S8+), `fujitsu-arrows-tab` and `qemu-virt` |
| `devices/samsung-dream/kernel/` | the S8/S8+ boot image: mainline with dream2lte-mainline's patches and ztOS's own (`patches/`), built by `build-boot.sh` |
| `installer/` | `ztos`, the installer: builds ztOS, installs it in QEMU or on a PC, builds the S8/S8+ TWRP `.zip` |
| `os/` | what makes the system ztOS: its packages, files (identity, session, updater, default tiles, fonts) and apps (Welcome, Updates) |
| `ztmetro/` | the shell, its toolkit (ZrnMetroCore), the apps written with it (Settings, ZrnDevTest, Phone, Messaging, People, Gallery) and the system daemons |
| `apps/` | standalone apps (Music preinstalled; Discord, Telegram, YouTube, and KDE Connect downloadable on demand via App Store or `ztos-apps`) |
| `sdk/` | the ztOS SDK: apps in Python and Qt ([sdk/README.md](sdk/README.md)) |
| `android/`, `prebuilts/` | Android app support (Waydroid, ATL) and the ztOS Android runtime; the wallpapers and sounds |
| `rootfs/` | every phone's system files (USB link, first boot, fallbacks) |
| `scripts/` | helpers: `s8p-grab.sh` (screenshots), `s8p-mirror.sh` (screen mirroring & remote control via `wayvnc`), `ztmetro-push.sh`, `ztmetro-render.sh`, `pacman-proxy.py`, `split/` |
| `stock/` | the phone's stock images and its EFS backups: never modified, never committed |
| `build/`, `out/` | build inputs and outputs (not in the repository) |

## Development shell (Nix)

On Arch Linux, `nix develop` gives you the toolchain, the ztMETRO libraries,
QEMU, and the image tools without installing them with `pacman`:

```sh
nix develop
./installer/ztos install --target qemu
```

The shell provides `qemu-system-aarch64`, `qemu-user`, `qemu-img`, and the
aarch64 UEFI firmware through `ZTOS_EDK2`, so the emulator works without Arch's
`edk2-aarch64`. It also carries wlroots 0.20, Wayland, GTK, Python, and the
kernel build tools. The first `nix develop` downloads about 2 GB; on x86-64 it
also builds the aarch64 UEFI firmware once.

Two things stay host configuration, because a shell cannot set them:

- on x86-64 hosts, aarch64 binaries need binfmt: `qemu-user-static-binfmt` on
  Arch Linux, or `boot.binfmt.emulatedSystems = [ "aarch64-linux" ];` on NixOS;
- the build runs in a user namespace, so your account needs a subordinate ID
  range in `/etc/subuid` and `/etc/subgid`.

The shell is provided for `x86_64-linux` and `aarch64-linux`. It is the
development environment for the Arch Linux ARM port, not the NixOS image
builder.

## ztOS's parts

| Name | What it is |
|---|---|
| ztMETRO | the shell: Start, the app list, the action centre, the keyboard, the lock screen |
| ztOSCOR-U (`ztoscoru`) | starts and watches every piece of hardware support a device lists in `/etc/ztoscoru/components`, and reports what fails |
| ztOSCoreNetworking | the modem, calls, messages and mobile data, and Wi-Fi joining (the modem is not ported to the S8+ yet) |
| zrnperfd | power: profiles, dynamic boost, caps when idle or with the screen off |
| ztos-update | the updater, with the Updates app |

---

## Status

Samsung Galaxy S8+ (SM-G955F, `dream2lte`, Exynos 8895), mainline Linux 7.3
with [dream2lte-mainline](https://github.com/proshiv85-byte/dream2lte-mainline)'s
patches. Tested on the phone on 2026-12-03.

**Works**: tried, and does what it should. **Partial**: some of it works; the
notes say what. **Not started**: nothing yet.

### Hardware

| Category | Feature | Status | Notes |
|---|---|---|---|
| Boot | Booting from internal storage (UFS) | Works | ztOS's kernel in BOOT, the root in USERDATA; TWRP stays in RECOVERY |
| Display | Panel 1440x2960, brightness | Works | |
| Input | Touchscreen, power and volume keys | Works | |
| Input | Vibration | Works | MAX77865 motor on the SoC's PWM, ztOS's own driver (patch 0002) |
| Input | Notification light | Works | MAX77865 RGB LED, `red/green/blue:status` |
| 3D | GPU | Works | Mali-G71 MC20 through Panfrost + Mesa |
| CPU | All 8 cores, frequency scaling | Works | zrnperfd caps the clusters when idle and lifts them on touch |
| Power | Battery and charger, s2idle | Works | MAX77865 charger, max17042 gauge |
| Network | Wi-Fi | Works | BCM4361; firmware copied from the phone's VENDOR at first boot |
| Network | Bluetooth | Works | The real address is read from EFS (read-only) at boot |
| Network | USB networking to a computer | Works | 172.16.42.1 (the computer gets 172.16.42.2), plus a serial console |
| Audio | Speaker, headphones | Works | ABOX through PipeWire, S16LE; the UAIF start race is fixed (patch 0001) |
| Audio | Earpiece, microphones | Not started | |
| Modem | SIM, data, SMS, calls | Not started | Needs `cbd` on a copy of EFS, never the real one |
| Sensors | Light, motion | Not started | |
| Camera | Cameras | Partial | Front camera (`s5k3h1`) and torch (`white:torch`) work on `dreamlte`; rear (`S5K2L2`) not ported yet |
| Other | NFC, fingerprint, GPS | Not started | Fingerprint uses TrustZone (Kinibi) secure-mode |

### Software

| Category | Feature | Status | Notes |
|---|---|---|---|
| Shell | ztMETRO: Start, tiles, app list, search, lock screen | Works | Windows Phone 8.1's look and motion |
| Shell | App switcher, action centre, notifications | Works | |
| Shell | Haptics | Works | |
| Apps | Settings, ZrnDevTest, Gallery, the app list; on-demand Discord, Telegram, YouTube, KDE Connect | Works | Native Metro apps; chip names come from the device manifest (`ztOSIAL Device1.Soc, .Gpu`); optional apps install via `ztstore` / `ztos-apps` |
| System | Installer (`installer/ztos`) | Works | Builds shrunk `root.img` and TWRP-flashable `ztos-<target>.zip` for S8/S8+; QEMU builds, installs and boots |
| SDK | ztOS SDK (apps in Python and Qt) | Works | |
| Emulator | ztOS in QEMU | Partial | Boots and runs; slow, because the phone is fully emulated |

## Known quirks

**1. Keep TWRP in RECOVERY.** `ztos-d2l-firmware` finds the CPU frequency
plugin inside the Samsung kernel there, and it is the way back if a kernel
does not start. Back up BOOT, RECOVERY and EFS before flashing anything.

**2. Never write EFS.** It holds the IMEI and the radio calibration. ztOS only
reads it (the Bluetooth address), mounted read-only with `noload`.

**3. The first start reboots once**, after copying the phone's firmware.

**4. Audio is pinned to S16LE.** The card offers S32, but it screeches; see
the device README.

**5. Do not `rmmod` a driver module to try a new build: reboot instead.**

**6. The emulator is slow, and its screen is black for the first minutes.** The
whole phone is emulated on your computer's CPU. It draws with software OpenGL by
default; `ztos emulator --gl` uses your GPU, but some drivers (NVIDIA, on laptops
with two GPUs) make QEMU stop with `eglMakeCurrent failed: EGL_BAD_ACCESS`.

## ztMETRO

`ztmetro/` is our own compositor and shell: one C file on wlroots 0.20, in the
manner of Windows Phone 8.1. Start, the status bar, the nav bar and the
on-screen keyboard are drawn by the compositor itself; one app at a time fills
the space between the bars.

    scripts/ztmetro-push.sh --start     # copy to the phone, build there, switch to it
    zboot-session ztmetro               # on the phone, as root

| Gesture | Does |
|---|---|
| tap a tile | launch the app, or return to it if it is running |
| drag on Start | scroll the tiles |
| nav bar: back | Escape to the app; long press: the next running app |
| nav bar: Start (the Arch logo) | back to Start; the app keeps running |
| nav bar: search | show or hide the keyboard, until search exists |
| left edge, swipe right | close the app |

**Rendering** is its own OpenGL ES 2 quad renderer on the context wlroots
creates: every tile, bar, key sheet and app surface is a textured quad with a
4x4 model matrix under one perspective projection, drawn straight into the
output's swapchain buffer. Frames are rendered only while something is damaged
or animating (0 % CPU idle, about 90 MB). On top of it: tiles lean toward the
finger, Start swings away round the left edge on launch (staggered, the tapped
tile last) and the app swings in, the reverse on the way back, and the
keyboard slides.

**Keyboard**: Windows Phone layout, an Esc / Tab / Ctrl / Alt / arrows row for
terminals (by `app_id`), a symbols page. Keys are real key presses from a
virtual `wlr_keyboard`, so terminals work; `text-input-v3` shows and hides it
for apps that ask.

**Action centre**: pulled down from the status bar, it covers everything above
the nav bar: the status row with the charge and the date under it, eight quick
actions four across (each its own quad, leaning under the finger like a tile),
CLEAR ALL and COLLAPSE, the notifications, and a bar in the accent colour to
push it back up by. Its contents do not travel: they sit at the top and the
bar comes down under the finger uncovering them, while what is behind goes
dim. It is only redrawn when a toggle changes. Wi-Fi and airplane mode go through `nmcli`; rotation lock,
flashlight, location and brightness only keep their state, as the kernel has
nothing behind them yet, and there is no notification service.

**Motion** is timed off a 30 fps recording of a Lumia (`build/ref-video/`).
Start leaves in 340 ms, the tiles furthest from the top left first and the
tapped one alone at the end, each easing in and out, then 80 ms of black. ztMETRO's own apps (`app_id` starting
`zt`) are told when the tile was tapped (`ZTMETRO_LAUNCH_MS`) and bring their
own entrance; anything else swings in whole.

**Apps wider than the screen**: Firefox will not go narrower than about 450
points. A window that comes out wider than the 360 it was asked for is drawn
smaller to fit, asked to be taller by as much, and touches are mapped back.

**ZrnMetroCore** (`ztmetro/core/`): the window, frame clock, scrolling, page
turns, loading dots and widgets that ztMETRO's own apps share. An app gives it
a function that draws a page (`zmc_header`, `zmc_entry`, `zmc_switch`,
`zmc_slider`, `zmc_field`, `zmc_choice`) and callbacks for taps, sliders, back
and "this page has arrived"; `zmc_watch_fd` and `zmc_every` put its own file
descriptors and one timer in the main loop, `zmc_busy` runs the dots. The
header file opens with a whole app in a dozen lines. `ztsettings` and
`zrndevtest` are built on it.

**ZrnDevTest** (`ztmetro/devtest/`, tile `</>`): system state, the readings
the kernel exposes refreshed each second while that page is open, the systemd
journal, kernel log and shell log as they are written, and a list of what
hardware this kernel drives and what it does not.

**zrnperfd** (`ztmetro/perfd/`, `zrnperfd.service`): a minimal take on the
laptop's daemon. Root, asleep in `read()` on `/run/zrnperfd.ctl`; lines
`profile powersave|balanced|performance`, `deepsleep on|off`,
`screen off|on`. State in `/run/zrnperfd.status`. Set from Settings >
performance; the shell tells it when the screen goes off and on. Screen off
holds both clusters and the GPU at their lowest operating points.

**Settings**: Wi-Fi is asked of NetworkManager in the background with the
loading dots running; new pages *performance* and *developer tests* (demo
tiles on Start, slow motion x5, show touches, lock screen on or off: config
keys `demo_tiles`, `slow_motion`, `show_touches`, `lock`).

**Sound**: on the S8+, the ABOX card through PipeWire (see the device
README). Volume keys drop a banner with the level out of 30 and set the
PipeWire sink's volume (`wpctl`).

**Idle and ambient light**: the shell provides `ext-idle-notify-v1` and
starts `hypridle` if installed (`~/.config/hypr/hypridle.conf`), which runs
`~/AutoBrightnessLinux` (third_party/AutoBrightnessLinux, with a ztMETRO
backend added in `core/ztmetro_backend.py`) on idle and on resume. That
program now sets brightness and colour temperature through the control pipe
(`brightness N`, `tone KELVIN`; the shell multiplies every pixel, as there is
no gamma table). With no light sensor yet on the S8+ it
stays off; `python main.py --set-tone 4000` works by hand.

**App switcher**: hold the Start button (which now reads ZRN). The open apps become a row of cards
at 0.6 size, the one in front in the middle and older ones to its left. Swipe
along the row, tap a card to bring it forward, throw one up off the screen to
close it and end its process; any nav button leaves. Cards carry the app's `app_id`.

**Wi-Fi glyph**: bands light by signal (-60, -72, -82 dBm), read with `iw`
when the status row is drawn anyway; nothing polls.

**Fonts**: Segoe WP is used when installed (drop the TTFs in
`/usr/local/share/fonts/` on the phone and run `fc-cache`), Selawik otherwise.
It is Microsoft's and is not shipped or fetched here.

**Lock screen**: shown at start and whenever the screen comes back on: the
status row, the time, the day and the date. Push it up a fifth of the screen to
unlock; a tap makes it hop. There is no PIN.

**Key popups**: a letter or symbol key under the finger is drawn again, larger
and in the accent colour, just above itself.

**Power**: the battery glyph carries a plug while any supply other than the
battery is online; the kernel's power-supply uevents trigger the redraw. The
screen sleeps after `timeout` seconds without input (60 by default, 0 for
never) and the power key sleeps and wakes it.

**Checking the look without touching the screen**: `ztmetro --render DIR` and
`ztsettings --render PAGE FILE` draw into PNGs with no display at all.

**Settings app**: `ztmetro/settings/ztsettings.c`, a plain Wayland client
(wl_shm, cairo, pango, touch; no toolkit) in the look of the phone's settings
hub. Going into an entry, the rows turn away round the left edge top to bottom
30 ms apart, the tapped one last; the screen is black for 80 ms; the new page's
rows turn in the same way (half resolution while it moves, about 750 ms in
all). Going back, both pages turn from the bottom up. The title stays put and
the list scrolls under it from a cached drawing: it coasts when let go, pulls
past either end at 0.4 of the finger and springs back. Sliders follow the
finger. The hub's rows arrive like that at launch and leave like that on close. It writes `~/.config/ztmetro/config` and sends the
compositor SIGHUP, which re-reads it and redraws on the spot. Back (Escape)
goes up a page, and quits from the first one. Not built yet: entering a
password for a new network, date and time, sound.
`/etc/polkit-1/rules.d/50-zboot-nm.rules` (set on the phone by hand) lets the
wheel group manage networks without a password prompt.

**Config**: tiles in `~/.config/ztmetro/tiles` (`size | colour | label | icon |
command`), or whichever of a built-in list is installed; `accent`, `haptics`,
`columns` (medium tiles across Start: 2, 3 or 4; default 3) and `scale` in
`~/.config/ztmetro/config`. Font: Selawik, installed by hand
under `/usr/local/share/fonts/selawik`. The log of the current run is
`~/.local/state/ztmetro.log`.

**Testing without a finger**: `$XDG_RUNTIME_DIR/ztmetro.ctl` takes `tap X Y`,
`down ID X Y`, `move ID X Y`, `up ID` and `state`, in points, through the same
code path as the touchscreen.

### ztOSCOR-U

`ztmetro/coru/` (`ztoscoru`): the one place that knows every piece of
hardware support the device brings. At boot it loads the modules that have no
service of their own (on the S8+, `max77865-pmic`: the vibration motor and
the notification LED) behind a mark (a load that stops the kernel is not tried
again), starts any listed unit that is not running, and then watches them all.
Anything that does not start, stops, or is restarted is sent to ztMETRO as a
notification (a banner, kept in the action centre). The list is
`/etc/ztoscoru/components`, written by the device layer.

### Haptics

On the S8+, `max77865-pmic` drives the motor as a rumble input device
(`max77865-haptic`), which ztOSIAL's Haptics1 uses. ztMETRO plays four pulses
(tick, tap, click, heavy) for six kinds of touch (system, nav bar, tiles and
lists, sliding and snapping, inside apps, keyboard); Settings > haptics has
the master switch, strength and a switch per kind (`haptics`,
`haptic_strength`, `haptic_nav|tiles|slide|apps|keys` in the config). Apps ask
through ZrnMetroCore's `zmc_haptic()`, which writes `haptic KIND [GROUP]` to
the shell's pipe.

## ztOS SDK

Third-party apps in Python and Qt: [sdk/README.md](sdk/README.md). `ztos-sdk new NAME`
makes one, `ztos-sdk run` tries it on the laptop, and `ztos-sdk deploy` builds a single
aarch64 binary (a launcher with the app zipped onto it), installs it in the user's
home and opens it in the shell. The phone needs `pyside6 qt6-wayland qt6-svg`
(`ztos-sdk doctor --fix`).

## pacman without Wi-Fi

The USB link reaches the build host and nothing else. Rather than NAT (which
needs root on the host), run `scripts/pacman-proxy.py` there and use
`http_proxy=http://172.16.42.2:<port> pacman ...` on the phone.
The proxy is GET-only and refuses anything that is not an Arch Linux ARM mirror.

## License

* **ztOS Userspace & Applications** (`ztmetro/`, `os/`, `sdk/`, installer, and system daemons): Licensed under the [GNU General Public License v3.0 or later](LICENSE) (**GPL-3.0-or-later**).
* **Linux Kernel Patches & Device Trees** (`devices/samsung-dream2lte/kernel/patches/`, `third_party/`): Licensed under the [GNU General Public License v2.0 only](https://www.gnu.org/licenses/old-licenses/gpl-2.0.html) (**GPL-2.0-only**), conforming to upstream Linux kernel licensing terms.
