# SPDX-License-Identifier: GPL-2.0-or-later
"""Where ztOS goes: the QEMU emulator, a PC, or (by hand) a Galaxy S8+ (dream2lte)."""
from __future__ import annotations

import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

from .build import EDK2, ROOT, WORK, Fail, say


# --- QEMU ----------------------------------------------------------------------

QEMU_SCREEN = (540, 1110)       # a phone's shape; ztMETRO draws it at 1.5 px a point
EGL_HEADLESS = Path("/usr/lib/qemu/ui-egl-headless.so").exists()


def qemu_command(disk: Path, headless: bool = False, monitor: Path | None = None, gl: bool = False) -> list:
    """The emulated phone: the "virt" machine, a virtio GPU, a pointer it takes
    as a finger, a keyboard, and the network (ssh to it on localhost:2222).

    By default nothing of the host's graphics is used: ztMETRO draws with
    software OpenGL in the guest (slower, but it works on any computer). With
    gl=True the guest gets virgl, drawn by the host's GPU through QEMU's GTK
    window; some drivers (NVIDIA on laptops with two GPUs, in particular) make
    QEMU stop with "eglMakeCurrent failed: EGL_BAD_ACCESS"."""
    if not (EDK2 / "QEMU_EFI.fd").exists():
        raise Fail("no UEFI firmware for aarch64: sudo pacman -S edk2-aarch64")
    if shutil.which("qemu-system-aarch64") is None:
        raise Fail("no QEMU: sudo pacman -S qemu-system-aarch64")
    w, h = QEMU_SCREEN
    cmd = ["qemu-system-aarch64", "-name", "ztOS", "-M", "virt", "-cpu", "max", "-smp", "4", "-m", "4G",
           "-bios", str(EDK2 / "QEMU_EFI.fd"),
           "-drive", f"file={disk},if=none,id=disk,format=raw,cache=unsafe",
           "-device", "virtio-blk-pci,drive=disk",
           "-device", f"{'virtio-gpu-gl-pci' if gl and not headless else 'virtio-gpu-pci'},xres={w},yres={h}",
           "-device", "virtio-tablet-pci", "-device", "virtio-keyboard-pci",
           "-netdev", "user,id=net,hostfwd=tcp:127.0.0.1:2222-:22",
           "-device", "virtio-net-pci,netdev=net",
           "-device", "virtio-rng-pci",
           "-audiodev", "none,id=snd"]
    if headless:
        cmd += ["-display", "none", "-vnc", "127.0.0.1:5"]
    else:
        cmd += ["-display", "gtk,gl=on,zoom-to-fit=off" if gl else "gtk,gl=off,zoom-to-fit=off"]
    if monitor is not None:
        cmd += ["-monitor", f"unix:{monitor},server,nowait"]
    cmd += ["-serial", f"file:{WORK / 'qemu' / 'console.log'}"]
    return cmd


def run_qemu(headless: bool = False, wait: bool = True, gl: bool = False) -> subprocess.Popen:
    disk = WORK / "qemu" / "ztos-qemu.img"
    if not disk.exists():
        raise Fail("there is no ztOS disk for QEMU yet: ztos install --target qemu (or ztos build --target qemu)")
    monitor = WORK / "qemu" / "monitor.sock"
    monitor.unlink(missing_ok=True)
    cmd = qemu_command(disk, headless, monitor, gl)
    say("starting the ztOS emulator" + (" (headless: vnc 127.0.0.1:5905)" if headless else ""))
    say("it boots slowly (the whole phone is emulated): the screen stays black for a few minutes, "
        "then ztMETRO's Start appears")
    say("the mouse is your finger: click to tap, drag to swipe; Escape is the phone's back")
    say("ssh into it: ssh -p 2222 <user>@localhost   (its console: build/ztos/qemu/console.log)")
    proc = subprocess.Popen(cmd)
    if wait:
        proc.wait()
    return proc


def screenshot(path: Path) -> bool:
    """A picture of the emulator's screen (through QEMU's monitor)."""
    import socket
    monitor = WORK / "qemu" / "monitor.sock"
    if not monitor.exists():
        return False
    ppm = path.with_suffix(".ppm")
    with socket.socket(socket.AF_UNIX) as s:
        s.connect(str(monitor))
        s.sendall(f"screendump {ppm}\n".encode())
        time.sleep(1.5)
    if ppm.exists() and shutil.which("magick"):
        subprocess.run(["magick", str(ppm), str(path)], check=False)
        ppm.unlink()
    return path.exists() or ppm.exists()


# --- the Galaxy S8 / S8+ --------------------------------------------------------

def phone_guide(target: str = "dream2lte") -> str:
    label = "Samsung Galaxy S8 (SM-G950F, \"dreamlte\")" if target == "dreamlte" else "Samsung Galaxy S8+ (SM-G955F, \"dream2lte\")"
    return f"""
Installing ztOS on a {label}
{'=' * (19 + len(label))}

The installer builds the phone's system; writing it to the phone is done by
hand, from TWRP, because a wrong partition here costs the phone its identity.
Everything on the phone's user data partition is ERASED. Never write EFS.

  1. Build the kernel and boot image (see devices/samsung-{target}/README.md):
       devices/samsung-{target}/kernel/build-boot.sh --dev-recovery
  2. Build the system:
       installer/ztos build --target {target}
  3. Start TWRP (Volume Up + Bixby + Power), plug the phone in, and back up
     BOOT, RECOVERY and EFS to this computer.
  4. Flash build/ztos/{target}/ztos-{target}.zip in TWRP (Install Zip or
     `adb sideload build/ztos/{target}/ztos-{target}.zip`).
     (Manual `dd` commands are still in devices/samsung-dream2lte/README.md.)
  5. Reboot to system. The first start copies the firmware and reboots once;
     then ssh to 172.16.42.1 over USB.

The exact commands are in devices/samsung-dream2lte/README.md
("Installing by hand").
"""


PHONE_GUIDE = phone_guide("dream2lte")


# --- a PC: a btrfs subvolume next to the system already there ---------------------


def install_pc(s, tarball: Path) -> None:
    """A PC target's root goes into btrfs subvolumes (@ztos, @ztos-home) next
    to the installed system, with its own systemd-boot entry; nothing is
    repartitioned and the default entry is left alone. The device layer's
    install-subvolume.sh does it, as root, on the PC itself."""
    from .build import ROOT, DEVICES
    script = ROOT / "devices" / DEVICES[s.target] / "install-subvolume.sh"
    print(f"""
ztOS for {s.target} is built: {tarball}
Put it on the PC (copy the tarball there if this is another computer), then, on it:
  sudo sh {script.relative_to(ROOT)} {tarball.name}
It makes the subvolumes, adds the boot entry ztos.conf, and leaves the default
entry as it was. Try ztOS once with:  sudo bootctl set-oneshot ztos.conf && sudo reboot
""")
