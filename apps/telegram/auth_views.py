# SPDX-License-Identifier: GPL-2.0-or-later
"""Metro authentication screens and QR code renderer for ztOS Telegram."""
from __future__ import annotations

import ctypes
import shutil
import subprocess
from typing import Optional

from PySide6.QtCore import Qt, QTimer
from PySide6.QtGui import QColor, QImage, QPixmap
from PySide6.QtWidgets import QLabel

import ztos
from state import TelegramState
from theme import ThemeManager


class _QRCodeStruct(ctypes.Structure):
    _fields_ = [
        ("version", ctypes.c_int),
        ("width", ctypes.c_int),
        ("data", ctypes.POINTER(ctypes.c_ubyte)),
    ]


def render_qr_image(text: str, size_px: int = 224) -> Optional[QImage]:
    """Render a crisp high-contrast black-on-white QR code QImage via qrencode."""
    if not text:
        return None

    qrencode = shutil.which("qrencode")
    if qrencode:
        try:
            proc = subprocess.run(
                [qrencode, "-t", "PNG", "-s", "8", "-m", "2", "-l", "M", "-o", "-", text],
                capture_output=True,
                timeout=5,
            )
            if proc.returncode == 0 and proc.stdout:
                img = QImage()
                if img.loadFromData(proc.stdout):
                    return img.scaled(size_px, size_px, Qt.KeepAspectRatio, Qt.FastTransformation)
        except Exception:
            pass

    # Fallback: direct libqrencode.so ctypes binding
    for libname in ("libqrencode.so.4", "libqrencode.so"):
        try:
            lib = ctypes.CDLL(libname)
            lib.QRcode_encodeString.restype = ctypes.POINTER(_QRCodeStruct)
            lib.QRcode_encodeString.argtypes = [
                ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            ]
            lib.QRcode_free.restype = None
            lib.QRcode_free.argtypes = [ctypes.POINTER(_QRCodeStruct)]

            qr_ptr = lib.QRcode_encodeString(text.encode("utf-8"), 0, 1, 2, 1)
            if not qr_ptr:
                continue
            try:
                w = int(qr_ptr.contents.width)
                if w <= 0:
                    continue
                margin = 2
                total = w + margin * 2
                img = QImage(total, total, QImage.Format_RGB32)
                img.fill(QColor("#ffffff"))
                black = QColor("#000000").rgb()
                data = qr_ptr.contents.data
                for y in range(w):
                    row_off = y * w
                    for x in range(w):
                        if data[row_off + x] & 1:
                            img.setPixel(x + margin, y + margin, black)
                return img.scaled(size_px, size_px, Qt.KeepAspectRatio, Qt.FastTransformation)
            finally:
                lib.QRcode_free(qr_ptr)
        except Exception:
            continue
    return None


class ApiConfigPage(ztos.Page):
    """Setup page for Telegram api_id and api_hash (stored locally with 0600 perms)."""

    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager):
        super().__init__("api credentials")
        self.app_ref = app
        self.state = state
        self.theme = theme

        self.text(
            "Enter your Telegram api_id and api_hash from my.telegram.org. "
            "They are saved locally on this device and never hardcoded in the app.",
            size=14,
        )
        cur_id, cur_hash, _ = state.credentials_ready()
        self._id_box = self.textbox("api_id", text=str(cur_id) if cur_id > 0 else "", placeholder="1234567")
        self._hash_box = self.textbox(
            "api_hash",
            text=cur_hash,
            password=True,
            placeholder="32-character hex hash",
            on_submit=lambda _: self._save(),
        )
        btn = self.button("save & connect", self._save)
        btn.setProperty("accent", True)
        self._err = self.text("", size=13)

    def _save(self):
        raw_id = self._id_box.text().strip()
        raw_hash = self._hash_box.text().strip()
        try:
            api_id = int(raw_id)
        except ValueError:
            api_id = 0
        if api_id <= 0 or len(raw_hash) < 8:
            self._err.setText("Enter a valid numeric api_id and api_hash.")
            self._err.setStyleSheet(f"color: {self.theme.accent_hex};")
            return
        ztos.haptic("click")
        self.state.save_credentials(api_id, raw_hash)
        self.state.start_engine()
        self.app_ref.pop()


class PhoneLoginPage(ztos.Page):
    """Step-by-step Metro Phone Number -> SMS/App Code -> optional 2FA Password flow."""

    def __init__(self, state: TelegramState, theme: ThemeManager):
        super().__init__("phone sign in")
        self.state = state
        self.theme = theme

        self._hint_lbl = self.text("Enter your phone number with country code.", size=14)

        self._phone_box = self.textbox(
            "Phone number",
            placeholder="+1 555 123 4567",
            on_submit=lambda _: self._submit(),
        )
        self._code_box = self.textbox(
            "Verification code",
            placeholder="5-digit code",
            on_submit=lambda _: self._submit(),
        )
        self._pass_box = self.textbox(
            "2FA cloud password",
            password=True,
            placeholder="password",
            on_submit=lambda _: self._submit(),
        )

        self._btn = self.button("continue", self._submit)
        self._btn.setProperty("accent", True)
        self._err = self.text("", size=13)

        self.state.auth_state_changed.connect(self._on_auth_state)
        self.state.error_occurred.connect(self._show_error)
        self._sync_fields(self.state.auth_state, self.state.auth_payload)

    def back(self) -> bool:
        try:
            self.state.auth_state_changed.disconnect(self._on_auth_state)
            self.state.error_occurred.disconnect(self._show_error)
        except Exception:
            pass
        QTimer.singleShot(500, self.deleteLater)
        return False

    def _on_auth_state(self, st: str, payload: dict):
        self.busy(False)
        self._sync_fields(st, payload)

    def _sync_fields(self, st: str, payload: dict):
        self._err.setText("")
        if st == "wait_code":
            self._phone_box.hide()
            self._code_box.show()
            self._pass_box.hide()
            self._hint_lbl.setText("Enter the login code sent to your Telegram app or SMS.")
            self._btn.setText("verify code")
        elif st == "wait_password":
            self._phone_box.hide()
            self._code_box.hide()
            self._pass_box.show()
            hint = str((payload or {}).get("password_hint") or "").strip()
            msg = "Enter your two-step verification password."
            if hint:
                msg += f" Hint: {hint}"
            self._hint_lbl.setText(msg)
            self._btn.setText("unlock account")
        else:
            self._phone_box.show()
            self._code_box.hide()
            self._pass_box.hide()
            self._hint_lbl.setText("Enter your phone number with country code.")
            self._btn.setText("send code")

    def _submit(self):
        st = self.state.auth_state
        ztos.haptic("tap")
        if st == "wait_code":
            self.busy(True)
            self.state.submit_auth_code(self._code_box.text(), self._on_cb)
        elif st == "wait_password":
            self.busy(True)
            self.state.submit_auth_password(self._pass_box.text(), self._on_cb)
        else:
            if not self.state.tdlib.is_running:
                if not self.state.start_engine():
                    self._show_error("Configure API credentials and libtdjson first.")
                    return
            self.busy(True)
            self.state.submit_phone_number(self._phone_box.text(), self._on_cb)

    def _on_cb(self, err: Optional[str]):
        self.busy(False)
        if err:
            self._show_error(err)

    def _show_error(self, msg: str):
        self._err.setText(msg)
        self._err.setStyleSheet(f"color: {self.theme.accent_hex};")


class QrLoginPage(ztos.Page):
    """High-contrast Metro QR code login using TDLib requestQrCodeAuthentication."""

    def __init__(self, state: TelegramState, theme: ThemeManager):
        super().__init__("scan qr code")
        self.state = state
        self.theme = theme

        self._status = self.text("Requesting QR login token from Telegram...", size=14)

        self._qr_box = QLabel("loading qr...")
        self._qr_box.setFixedSize(236, 236)
        self._qr_box.setAlignment(Qt.AlignCenter)
        self._qr_box.setStyleSheet("background: #ffffff; color: #000000; border: 6px solid #ffffff; border-radius: 0px;")
        self.add(self._qr_box)
        self.space(12)

        self._pass_box = self.textbox(
            "2FA cloud password",
            password=True,
            placeholder="password",
            on_submit=lambda _: self._submit_2fa(),
        )
        self._pass_box.hide()

        self._btn_action = self.button("refresh qr code", self._action)
        self._btn_action.setProperty("accent", True)
        self.text("Open Telegram on another device -> Settings -> Devices -> Link Desktop Device.", size=13)
        self._err = self.text("", size=13)

        self.state.auth_state_changed.connect(self._on_auth_state)
        self.state.error_occurred.connect(self._show_error)

    def shown(self):
        if self.state.auth_state == "wait_qr" and self.state.auth_payload.get("link"):
            self._render_link(self.state.auth_payload["link"])
        elif self.state.tdlib.is_running:
            self.busy(True)
            self.state.request_qr_login(self._on_cb)
        else:
            if self.state.start_engine():
                self.busy(True)
                self.state.request_qr_login(self._on_cb)
            else:
                self._status.setText("API credentials or libtdjson not configured.")

    def back(self) -> bool:
        try:
            self.state.auth_state_changed.disconnect(self._on_auth_state)
            self.state.error_occurred.disconnect(self._show_error)
        except Exception:
            pass
        QTimer.singleShot(500, self.deleteLater)
        return False

    def _on_cb(self, err: Optional[str]):
        self.busy(False)
        if err:
            self._show_error(err)

    def _on_auth_state(self, st: str, payload: dict):
        self.busy(False)
        if st == "wait_qr":
            self._pass_box.hide()
            self._qr_box.show()
            self._btn_action.setText("refresh qr code")
            link = str((payload or {}).get("link") or "")
            if link:
                self._render_link(link)
        elif st == "wait_password":
            self._qr_box.hide()
            self._pass_box.show()
            hint = str((payload or {}).get("password_hint") or "").strip()
            msg = "QR scanned! Enter your 2FA cloud password."
            if hint:
                msg += f" Hint: {hint}"
            self._status.setText(msg)
            self._btn_action.setText("unlock account")

    def _render_link(self, link: str):
        img = render_qr_image(link, 224)
        if img is not None and not img.isNull():
            self._qr_box.setPixmap(QPixmap.fromImage(img))
            self._status.setText("Scan with Telegram on another device.")
        else:
            self._qr_box.setText("qrencode missing")
            self._status.setText(f"QR URI ready (install qrencode): {link}")

    def _action(self):
        ztos.haptic("tap")
        if self.state.auth_state == "wait_password":
            self._submit_2fa()
            return
        self.busy(True)
        self.state.request_qr_login(self._on_cb)

    def _submit_2fa(self):
        self.busy(True)
        self.state.submit_auth_password(self._pass_box.text(), self._on_cb)

    def _show_error(self, msg: str):
        self._err.setText(msg)
        self._err.setStyleSheet(f"color: {self.theme.accent_hex};")


class LoginPage(ztos.Page):
    """Flat Metro sign-in hub: Phone Number, QR Code, API Setup, or Demo Mode."""

    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager):
        super().__init__("sign in")
        self.app_ref = app
        self.state = state
        self.theme = theme

        self._status_lbl = self.text("", size=13)

        self.section("TELEGRAM SIGN IN")
        self.entry(
            "phone number",
            "sign in with SMS/Telegram code and optional 2FA password",
            on_tap=lambda: self.app_ref.push(PhoneLoginPage(self.state, self.theme)),
        )
        self.entry(
            "scan qr code",
            "instant login from another logged-in Telegram device",
            on_tap=lambda: self.app_ref.push(QrLoginPage(self.state, self.theme)),
        )

        self.space(8)
        self.section("CONFIGURATION")
        self._api_entry = self.entry(
            "api credentials",
            self._api_detail(),
            on_tap=lambda: self.app_ref.push(ApiConfigPage(self.app_ref, self.state, self.theme)),
        )

        self.space(8)
        self.section("EXPLORE OFFLINE")
        self.entry(
            "preview demo mode",
            "try all 4 Metro tabs, live accent sync & virtualized chat offline",
            on_tap=self._enter_demo,
        )

        self.state.auth_state_changed.connect(self._sync_status)
        self.theme.changed.connect(self._sync_status)
        self._sync_status()

    def back(self) -> bool:
        try:
            self.state.auth_state_changed.disconnect(self._sync_status)
            self.theme.changed.disconnect(self._sync_status)
        except Exception:
            pass
        return False

    def shown(self):
        self._api_entry.set_detail(self._api_detail())
        self._sync_status()

    def _api_detail(self) -> str:
        api_id, api_hash, _ = self.state.credentials_ready()
        if api_id > 0 and api_hash:
            return f"configured (api_id {api_id})"
        return "not set — tap to enter api_id & api_hash"

    def _sync_status(self, *_args):
        self._api_entry.set_detail(self._api_detail())
        st = self.state.auth_state
        if st == "need_api_credentials":
            msg = "Set TELEGRAM_API_ID / TELEGRAM_API_HASH or configure api credentials below."
        elif st == "missing_tdjson":
            msg = "libtdjson.so not found — install tdlib or use preview demo mode."
        elif st in ("starting", "wait_tdlib_parameters"):
            msg = "Connecting to TDLib engine..."
        elif st == "wait_phone_number":
            msg = "TDLib ready — choose Phone Number or QR Code."
        else:
            msg = ""
        self._status_lbl.setText(msg)
        self._status_lbl.setStyleSheet(f"color: {self.theme.fg_dim};")

    def _enter_demo(self):
        ztos.haptic("tap")
        self.state.enter_demo_mode()
