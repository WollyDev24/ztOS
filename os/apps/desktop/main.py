"""Desktop: download, configure, and control ztOS Desktop Mode (KDE Plasma & LXQt)."""
import json
import os
import subprocess
import threading

import ztos
from PySide6.QtCore import QObject, QTimer, Signal
from PySide6.QtWidgets import QApplication

app = ztos.App()
PKG_STATUS = "/run/ztos-desktop/pkg-status"
INSTALL_LOG = "/var/log/ztos-desktop-install.log"
SESSION_LOG = os.path.expanduser("~/.local/state/ztos-desktop.log")
ENV_LABELS = {
    "kde": "KDE Plasma",
    "lxqt": "LXQt (Light)",
    "ztmetro": "ztMETRO Desktop",
}


def env_label(key: str) -> str:
    return ENV_LABELS.get(key, key)


def read_text(path: str, tail_lines: int = 0) -> str:
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        if tail_lines > 0:
            lines = text.splitlines()
            return "\n".join(lines[-tail_lines:])
        return text.strip()
    except OSError:
        return ""


def run_cli(*args: str) -> tuple[int, str, str]:
    try:
        res = subprocess.run(["ztos-desktop", *args], capture_output=True, text=True, timeout=40)
        return res.returncode, res.stdout.strip(), res.stderr.strip()
    except (OSError, subprocess.TimeoutExpired) as exc:
        return 1, "", str(exc)


def start_unit(unit: str) -> bool:
    try:
        subprocess.Popen(["systemctl", "start", "--no-block", unit])
        return True
    except OSError:
        return False


class _Bus(QObject):
    status_ready = Signal(dict)
    action_done = Signal(bool, str)


class LogPage(ztos.Page):
    def __init__(self):
        super().__init__("logs")
        self.entry("refresh", "reload log files", self.refresh)
        self.section("SESSION LOG")
        self.session_lbl = self.text("", size=12, color=ztos.GREY)
        self.section("INSTALL LOG")
        self.install_lbl = self.text("", size=12, color=ztos.GREY)

    def shown(self):
        self.refresh()

    def refresh(self):
        sess = read_text(SESSION_LOG, tail_lines=35)
        inst = read_text(INSTALL_LOG, tail_lines=35)
        self.session_lbl.setText(sess or "No desktop session log yet.")
        self.install_lbl.setText(inst or "No package install log yet.")


class DesktopPage(ztos.Page):
    def __init__(self, controller):
        super().__init__("desktop")
        self.ctrl = controller
        self.state_lbl = self.text("Checking desktop status...", size=17)
        self.progress = self.add(ztos.ProgressBar(0, caption=""))
        self.progress.hide()

        self.section("ENVIRONMENTS")
        self.kde_entry = self.entry("KDE Plasma", "Checking...", lambda: self.on_env_tap("kde"))
        self.lxqt_entry = self.entry("LXQt (Light)", "Checking...", lambda: self.on_env_tap("lxqt"))
        self.ztmetro_entry = self.entry("ztMETRO Desktop", "Checking...", lambda: self.on_env_tap("ztmetro"))

        self.section("SESSION")
        self.session_entry = self.entry("Start desktop", "Not running", self.on_session_tap)
        self.hint_lbl = self.text("USB-C: connect to 172.16.42.1 and run scripts/s8p-desktop.sh on your PC.",
                                  size=13, color=ztos.GREY)

    def shown(self):
        self.ctrl.refresh_async()

    def on_env_tap(self, env_name: str):
        st = self.ctrl.last_status
        pkg_state = (st.get("pkg") or {}).get("state", "idle")
        if pkg_state in ("downloading", "installing", "removing"):
            ztos.message("Busy", "A package operation is already running.", ["ok"])
            return
        installed = bool((st.get("installed") or {}).get(env_name))
        is_default = (st.get("config") or {}).get("default_env") == env_name
        label = env_label(env_name)
        if not installed:
            if env_name == "kde":
                desc = "Full KDE Plasma 6 Wayland desktop streamed over VNC/KRdp (~500–800 MB RAM)."
            elif env_name == "lxqt":
                desc = "Lightweight LXQt + labwc Wayland desktop streamed over VNC (~150–250 MB RAM)."
            else:
                desc = "Built-in ztMETRO Desktop Mode streamed over VNC (installs labwc + wayvnc only)."
            ztos.message(
                f"Install {label}?",
                f"{desc}\n\nDownloads packages from Arch Linux ARM repositories.",
                ["install", "cancel"],
                lambda idx: idx == 0 and self.ctrl.trigger_pkg("install", env_name),
            )
            return

        if env_name == "ztmetro":
            if is_default:
                ztos.message(
                    label,
                    "ztMETRO Desktop is built in and set as the default desktop.",
                    ["ok"],
                )
            else:
                ztos.message(
                    label,
                    "ztMETRO Desktop is built in.",
                    ["set default", "cancel"],
                    lambda idx: idx == 0 and self.ctrl.set_config("default_env", "ztmetro"),
                )
            return

        if is_default:
            ztos.message(
                label,
                f"{label} is installed and set as the default desktop.",
                ["remove", "cancel"],
                lambda idx: idx == 0 and self._confirm_remove(env_name, label),
            )
        else:
            ztos.message(
                label,
                f"{label} is installed.",
                ["set default", "remove", "cancel"],
                lambda idx: (
                    self.ctrl.set_config("default_env", env_name)
                    if idx == 0
                    else (self._confirm_remove(env_name, label) if idx == 1 else None)
                ),
            )

    def _confirm_remove(self, env_name: str, label: str):
        ztos.message(
            f"Remove {label}?",
            f"Uninstall {label} packages from ztOS?",
            ["remove", "cancel"],
            lambda idx: idx == 0 and self.ctrl.trigger_pkg("remove", env_name),
        )

    def on_session_tap(self):
        if self.ctrl.session_busy:
            return
        st = self.ctrl.last_status
        if st.get("running"):
            self.ctrl.stop_session()
            return
        default_env = (st.get("config") or {}).get("default_env", "kde")
        installed = st.get("installed") or {}
        if not installed.get(default_env):
            alt = next((k for k in ("kde", "lxqt", "ztmetro") if k != default_env and installed.get(k)), None)
            if alt:
                self.ctrl.start_session(alt)
            else:
                ztos.message("No desktop installed", "Install a desktop environment or VNC streamer first.", ["ok"])
            return
        self.ctrl.start_session(default_env)

    def apply_status(self, st: dict):
        installed = st.get("installed") or {}
        cfg = st.get("config") or {}
        default_env = cfg.get("default_env", "kde")
        sess = st.get("session")
        running = bool(st.get("running") and sess)
        pkg = st.get("pkg") or {}
        pkg_state = pkg.get("state", "idle")
        pkg_env = pkg.get("env", "")

        working = pkg_state in ("downloading", "installing", "removing") or self.ctrl.session_busy
        self.busy(working)

        if pkg_state in ("downloading", "installing", "removing"):
            target_label = env_label(pkg_env) if pkg_env else "Desktop"
            self.progress.show()
            if pkg_state == "downloading":
                self.progress.set_value(None)
                self.state_lbl.setText(f"Downloading {target_label}...")
            else:
                k = int(pkg.get("k") or 0)
                total = max(1, int(pkg.get("total") or 1))
                detail = pkg.get("detail") or ""
                verb = "Removing" if pkg_state == "removing" else "Installing"
                self.progress.set_value(100 * k / total if k > 0 else None)
                self.state_lbl.setText(f"{verb} {target_label} ({k}/{total}): {detail}")
        else:
            self.progress.hide()
            if self.ctrl.session_busy:
                self.state_lbl.setText("Updating desktop session...")
            elif running:
                elbl = env_label(sess["env"])
                proto = sess.get("protocol", "").upper()
                self.state_lbl.setText(
                    f"{elbl} running · {sess['width']}x{sess['height']} ({proto}:{sess['port']})"
                )
            elif any(installed.get(k) for k in ("kde", "lxqt", "ztmetro")):
                ready_key = default_env if installed.get(default_env) else next(
                    (k for k in ("kde", "lxqt", "ztmetro") if installed.get(k)), "kde"
                )
                self.state_lbl.setText(f"Ready to start {env_label(ready_key)} over USB-C.")
            else:
                self.state_lbl.setText("No desktop environment installed yet.")

        for env_key, entry, rec in (
            ("kde", self.kde_entry, "Not installed · Recommended"),
            ("lxqt", self.lxqt_entry, "Not installed · Lightweight"),
        ):
            if installed.get(env_key):
                suffix = " · Default" if default_env == env_key else ""
                entry.set_detail(f"Installed{suffix} (tap to manage)")
            else:
                entry.set_detail(rec)

        if installed.get("ztmetro"):
            if default_env == "ztmetro":
                self.ztmetro_entry.set_detail("Built-in · Default")
            else:
                self.ztmetro_entry.set_detail("Built-in (tap to set default)")
        else:
            self.ztmetro_entry.set_detail("Needs VNC streamer (tap to install)")

        if running:
            self.session_entry.set_title("Stop desktop")
            proto = sess.get("protocol", "").upper()
            self.session_entry.set_detail(
                f"Active: {sess['env']} on {sess['bind']}:{sess['port']} ({proto})"
            )
        else:
            self.session_entry.set_title("Start desktop")
            res = f"{cfg.get('width', '1280')}x{cfg.get('height', '720')} @ {cfg.get('fps', '60')} fps"
            self.session_entry.set_detail(f"Default: {default_env} · {res}")


class ConfigPage(ztos.Page):
    def __init__(self, controller):
        super().__init__("config")
        self.ctrl = controller
        self._syncing = False

        self.section("ENVIRONMENT")
        self.env_entry = self.entry("Default desktop", "KDE Plasma", self.pick_env)

        self.section("DISPLAY")
        self.res_entry = self.entry("Resolution", "1280x720", self.pick_resolution)
        self.scale_entry = self.entry("Display scale", "100%", self.pick_scale)
        self.fps_entry = self.entry("Frame rate", "60 fps", self.pick_fps)
        self.transport_entry = self.entry("KDE transport", "Direct VNC (Fast, Low RAM)", self.pick_transport)
        self.quality_entry = self.entry("RDP stream quality", "Balanced (60)", self.pick_quality)
        self.gpu_toggle = self.toggle("Hardware acceleration", on=True, on_change=self.on_gpu_change)
        self.awake_toggle = self.toggle("Keep screen awake", on=False, on_change=self.on_awake_change)

        self.section("PERFORMANCE & RAM")
        self.low_ram_toggle = self.toggle("Low-RAM & fast mode", on=True, on_change=self.on_low_ram_change)
        self.boost_toggle = self.toggle("Performance boost", on=True, on_change=self.on_boost_change)
        self.xwayland_toggle = self.toggle("XWayland (X11 apps)", on=False, on_change=self.on_xwayland_change)

        self.section("SECURITY (KDE RDP)")
        self.pw_box = self.textbox(
            "RDP password", text="ztos", password=True,
            on_submit=lambda txt: self.save_password(),
            placeholder="Password for KRdp",
        )
        self.pw_btn = self.entry("Save RDP password", "Updates ~/.config/ztos-desktop/config", self.save_password)

        self.section("DIAGNOSTICS")
        self.entry("View logs", "Install and session logs", lambda: app.push(LogPage()))

    def shown(self):
        self.apply_status(self.ctrl.last_status)

    def pick_env(self):
        ztos.menu(self.env_entry, [
            ("KDE Plasma", lambda: self.ctrl.set_config("default_env", "kde")),
            ("LXQt (Light)", lambda: self.ctrl.set_config("default_env", "lxqt")),
            ("ztMETRO Desktop", lambda: self.ctrl.set_config("default_env", "ztmetro")),
        ])

    def pick_resolution(self):
        options = [(1280, 720), (1600, 900), (1920, 1080), (2560, 1440)]
        ztos.menu(
            self.res_entry,
            [(f"{w}x{h}", lambda w=w, h=h: self.ctrl.set_resolution(w, h)) for w, h in options],
        )

    def pick_scale(self):
        options = [("100%", "1.0"), ("125%", "1.25"), ("150%", "1.5"), ("200%", "2.0")]
        ztos.menu(
            self.scale_entry,
            [(lbl, lambda s=val: self.ctrl.set_config("scale", s)) for lbl, val in options],
        )

    def pick_fps(self):
        ztos.menu(self.fps_entry, [
            ("30 fps", lambda: self.ctrl.set_config("fps", "30")),
            ("60 fps", lambda: self.ctrl.set_config("fps", "60")),
        ])

    def pick_transport(self):
        ztos.menu(self.transport_entry, [
            ("Direct VNC (Fast, Low RAM)", lambda: self.ctrl.set_config("kde_transport", "vnc")),
            ("KRdp H.264 (RDP)", lambda: self.ctrl.set_config("kde_transport", "rdp")),
        ])

    def pick_quality(self):
        ztos.menu(self.quality_entry, [
            ("Low (45)", lambda: self.ctrl.set_config("rdp_quality", "45")),
            ("Balanced (60)", lambda: self.ctrl.set_config("rdp_quality", "60")),
            ("High (80)", lambda: self.ctrl.set_config("rdp_quality", "80")),
        ])

    def on_gpu_change(self, on: bool):
        if not self._syncing:
            self.ctrl.set_config("gpu_accel", "on" if on else "off")

    def on_awake_change(self, on: bool):
        if not self._syncing:
            self.ctrl.set_config("keep_awake", "on" if on else "off")

    def on_low_ram_change(self, on: bool):
        if not self._syncing:
            self.ctrl.set_config("low_ram", "on" if on else "off")

    def on_boost_change(self, on: bool):
        if not self._syncing:
            self.ctrl.set_config("perf_boost", "on" if on else "off")

    def on_xwayland_change(self, on: bool):
        if not self._syncing:
            self.ctrl.set_config("xwayland", "on" if on else "off")

    def save_password(self):
        pw = self.pw_box.text().strip()
        if not pw:
            ztos.message("Invalid password", "RDP password cannot be empty.", ["ok"])
            return
        self.ctrl.set_config("rdp_password", pw)
        ztos.notify("Desktop", "RDP password updated.")

    def apply_status(self, st: dict):
        cfg = st.get("config") or {}
        if not cfg:
            return
        self._syncing = True
        try:
            env = cfg.get("default_env", "kde")
            self.env_entry.set_detail(env_label(env))
            self.res_entry.set_detail(f"{cfg.get('width', '1280')}x{cfg.get('height', '720')}")
            try:
                pct = int(round(float(cfg.get("scale", "1.0")) * 100))
            except ValueError:
                pct = 100
            self.scale_entry.set_detail(f"{pct}%")
            self.fps_entry.set_detail(f"{cfg.get('fps', '60')} fps")
            tr = cfg.get("kde_transport", "vnc")
            self.transport_entry.set_detail("Direct VNC (Fast, Low RAM)" if tr == "vnc" else "KRdp H.264 (RDP)")
            q = cfg.get("rdp_quality", "60")
            q_lbl = {"45": "Low (45)", "60": "Balanced (60)", "80": "High (80)"}.get(q, f"Custom ({q})")
            self.quality_entry.set_detail(q_lbl)
            self.gpu_toggle.set_on(cfg.get("gpu_accel", "on") == "on", user=False)
            self.awake_toggle.set_on(cfg.get("keep_awake", "off") == "on", user=False)
            self.low_ram_toggle.set_on(cfg.get("low_ram", "on") == "on", user=False)
            self.boost_toggle.set_on(cfg.get("perf_boost", "on") == "on", user=False)
            self.xwayland_toggle.set_on(cfg.get("xwayland", "off") == "on", user=False)
            pw = cfg.get("rdp_password", "")
            if pw and not self.pw_box.field.hasFocus() and self.pw_box.text() != pw:
                self.pw_box.set_text(pw)
        finally:
            self._syncing = False


class DesktopController:
    def __init__(self):
        self.bus = _Bus()
        self.bus.status_ready.connect(self._on_status)
        self.bus.action_done.connect(self._on_action_done)
        self.last_status: dict = {}
        self.session_busy = False
        self._last_action = ""
        self._last_pkg_raw = ""
        self._refreshing = False

        self.desktop_page = DesktopPage(self)
        self.config_page = ConfigPage(self)
        self.pivot = ztos.Pivot([self.desktop_page, self.config_page])
        self.pivot.turned.connect(lambda _idx: self.refresh_async())

        self.timer = QTimer(self.pivot, interval=700)
        self.timer.timeout.connect(self._poll_pkg)
        self.timer.start()

    def _poll_pkg(self):
        raw = read_text(PKG_STATUS) or "idle"
        if raw != self._last_pkg_raw or raw.startswith(("downloading", "installing", "removing")):
            self._last_pkg_raw = raw
            self.refresh_async()

    def refresh_async(self):
        if self._refreshing:
            return
        self._refreshing = True

        def work():
            rc, out, _err = run_cli("status", "--json")
            data = {}
            if rc == 0 and out:
                try:
                    data = json.loads(out)
                except json.JSONDecodeError:
                    data = {}
            self.bus.status_ready.emit(data)

        threading.Thread(target=work, daemon=True).start()

    def _on_status(self, data: dict):
        self._refreshing = False
        if not data:
            return
        self.last_status = data
        self._last_pkg_raw = (data.get("pkg") or {}).get("raw", "")
        self.desktop_page.apply_status(data)
        self.config_page.apply_status(data)

    def trigger_pkg(self, action: str, env_name: str):
        unit = f"ztos-desktop-{action}@{env_name}.service"
        if start_unit(unit):
            self.desktop_page.busy(True)
            QTimer.singleShot(250, self.refresh_async)
        else:
            ztos.message("Failed", f"Could not start {unit}.", ["ok"])

    def set_config(self, key: str, value: str):
        rc, _out, err = run_cli("config", "set", key, value)
        if rc != 0:
            ztos.message("Config error", err or f"Could not set {key}.", ["ok"])
        self.refresh_async()

    def set_resolution(self, width: int, height: int):
        run_cli("config", "set", "width", str(width))
        run_cli("config", "set", "height", str(height))
        self.refresh_async()

    def start_session(self, env_name: str):
        self._last_action = "start"
        self.session_busy = True
        self.desktop_page.apply_status(self.last_status)

        def work():
            rc, out, err = run_cli("start", "--env", env_name, "--json")
            msg = ""
            if rc != 0:
                try:
                    msg = json.loads(out).get("error", "") if out else ""
                except json.JSONDecodeError:
                    msg = ""
                msg = msg or err or "Desktop session failed to start."
            self.bus.action_done.emit(rc == 0, msg)

        threading.Thread(target=work, daemon=True).start()

    def stop_session(self):
        self._last_action = "stop"
        self.session_busy = True
        self.desktop_page.apply_status(self.last_status)

        def work():
            rc, _out, err = run_cli("stop")
            self.bus.action_done.emit(rc == 0, err)

        threading.Thread(target=work, daemon=True).start()

    def _on_action_done(self, ok: bool, msg: str):
        self.session_busy = False
        if not ok and msg:
            ztos.message("Desktop error", msg, ["ok"])
        self.refresh_async()
        if ok and self._last_action == "start":
            qapp = QApplication.instance()
            if qapp is not None:
                QTimer.singleShot(150, qapp.quit)


ctrl = DesktopController()
app.run(ctrl.pivot)
