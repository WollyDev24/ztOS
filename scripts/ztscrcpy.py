#!/usr/bin/env python3
"""ztscrcpy — fast scrcpy-like viewer & input bridge for ztOS (ztMETRO).

Connects over an SSH-tunneled Unix socket to $XDG_RUNTIME_DIR/ztmetro-mirror.sock
on the phone, receiving GPU-downscaled TurboJPEG frames and sending touch,
navigation, and keyboard events directly into ztMETRO.
"""
import argparse
import atexit
import os
import pty
import select
import signal
import socket
import struct
import sys
import threading
import time

from PySide6.QtCore import QRectF, Qt, QTimer, Signal, QObject
from PySide6.QtGui import QColor, QGuiApplication, QImage, QPainter
from PySide6.QtWidgets import QApplication, QWidget

MIRROR_MAGIC = 0x5A544D31
PKT_CONFIG = 0x01
PKT_TOUCH = 0x02
PKT_NAV = 0x03
PKT_KEY = 0x04
PKT_TEXT = 0x05

# Linux evdev keycodes (from <linux/input-event-codes.h>)
QT_TO_EVDEV = {
    Qt.Key_Escape: 1,
    Qt.Key_Backspace: 14,
    Qt.Key_Tab: 15,
    Qt.Key_Backtab: 15,
    Qt.Key_Return: 28,
    Qt.Key_Enter: 96,
    Qt.Key_Space: 57,
    Qt.Key_Home: 102,
    Qt.Key_Up: 103,
    Qt.Key_PageUp: 104,
    Qt.Key_Left: 105,
    Qt.Key_Right: 106,
    Qt.Key_End: 107,
    Qt.Key_Down: 108,
    Qt.Key_PageDown: 109,
    Qt.Key_Insert: 110,
    Qt.Key_Delete: 111,
    Qt.Key_F1: 59,
    Qt.Key_F2: 60,
    Qt.Key_F3: 61,
    Qt.Key_F4: 62,
    Qt.Key_F5: 63,
    Qt.Key_F6: 64,
    Qt.Key_F7: 65,
    Qt.Key_F8: 66,
    Qt.Key_F9: 67,
    Qt.Key_F10: 68,
    Qt.Key_F11: 87,
    Qt.Key_F12: 88,
    Qt.Key_Minus: 12,
    Qt.Key_Equal: 13,
    Qt.Key_BracketLeft: 26,
    Qt.Key_BracketRight: 27,
    Qt.Key_Semicolon: 39,
    Qt.Key_Apostrophe: 40,
    Qt.Key_QuoteLeft: 41,
    Qt.Key_Backslash: 43,
    Qt.Key_Comma: 51,
    Qt.Key_Period: 52,
    Qt.Key_Slash: 53,
}

# Letter & digit evdev codes for Ctrl/Alt shortcuts
_ALPHA_EVDEV = {
    "a": 30, "b": 48, "c": 46, "d": 32, "e": 18, "f": 33, "g": 34, "h": 35,
    "i": 23, "j": 36, "k": 37, "l": 38, "m": 50, "n": 49, "o": 24, "p": 25,
    "q": 16, "r": 19, "s": 31, "t": 20, "u": 22, "v": 47, "w": 17, "x": 45,
    "y": 21, "z": 44,
    "1": 2, "2": 3, "3": 4, "4": 5, "5": 6, "6": 7, "7": 8, "8": 9, "9": 10, "0": 11,
}


def qt_key_to_evdev(key: int) -> int:
    if key in QT_TO_EVDEV:
        return QT_TO_EVDEV[key]
    if Qt.Key_A <= key <= Qt.Key_Z:
        return _ALPHA_EVDEV[chr(ord("a") + (key - Qt.Key_A))]
    if Qt.Key_0 <= key <= Qt.Key_9:
        return _ALPHA_EVDEV[chr(ord("0") + (key - Qt.Key_0))]
    return 0


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("stream closed")
        buf.extend(chunk)
    return bytes(buf)


class SshTunnel:
    """Maintains an ssh -L localhost:PORT:/run/user/1000/ztmetro-mirror.sock tunnel."""

    def __init__(self, user: str, password: str, host: str, remote_sock: str):
        self.user = user
        self.password = password
        self.host = host
        self.remote_sock = remote_sock
        self.pid = -1
        self.pty_fd = -1
        self.local_port = 0
        self._logs = bytearray()
        self._stop = False

    def start(self) -> int:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            probe.bind(("127.0.0.1", 0))
            self.local_port = probe.getsockname()[1]

        argv = [
            "ssh",
            "-o", "StrictHostKeyChecking=no",
            "-o", "UserKnownHostsFile=/dev/null",
            "-o", "PreferredAuthentications=password,keyboard-interactive",
            "-o", "PubkeyAuthentication=no",
            "-o", "ExitOnForwardFailure=yes",
            "-o", "ConnectTimeout=10",
            "-o", "ServerAliveInterval=15",
            "-N",
            "-L", f"127.0.0.1:{self.local_port}:{self.remote_sock}",
            f"{self.user}@{self.host}",
        ]
        pid, fd = pty.fork()
        if pid == 0:
            os.execvp("ssh", argv)
        self.pid = pid
        self.pty_fd = fd

        t = threading.Thread(target=self._drain_pty, daemon=True)
        t.start()

        deadline = time.monotonic() + 12.0
        while time.monotonic() < deadline:
            wpid, status = os.waitpid(self.pid, os.WNOHANG)
            if wpid != 0:
                msg = self._logs.decode("utf-8", "replace").strip()
                raise RuntimeError(f"ssh tunnel exited ({os.waitstatus_to_exitcode(status)}): {msg}")
            try:
                with socket.create_connection(("127.0.0.1", self.local_port), timeout=0.5):
                    return self.local_port
            except OSError:
                time.sleep(0.08)
        raise TimeoutError(f"timed out waiting for SSH tunnel to {self.user}@{self.host}")

    def _drain_pty(self):
        sent_pw = False
        while not self._stop:
            try:
                r, _, _ = select.select([self.pty_fd], [], [], 0.2)
            except (OSError, ValueError):
                break
            if not r:
                continue
            try:
                chunk = os.read(self.pty_fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            self._logs.extend(chunk)
            if len(self._logs) > 8192:
                del self._logs[: len(self._logs) - 4096]
            if not sent_pw and b"assword" in self._logs:
                sent_pw = True
                try:
                    os.write(self.pty_fd, self.password.encode() + b"\n")
                except OSError:
                    break

    def close(self):
        self._stop = True
        if self.pty_fd >= 0:
            try:
                os.close(self.pty_fd)
            except OSError:
                pass
            self.pty_fd = -1
        if self.pid > 0:
            try:
                os.kill(self.pid, signal.SIGTERM)
            except OSError:
                pass
            try:
                os.waitpid(self.pid, os.WNOHANG)
            except OSError:
                pass
            self.pid = -1


class FrameBus(QObject):
    frame_ready = Signal()
    disconnected = Signal(str)


class MirrorWindow(QWidget):
    def __init__(self, args, tunnel: SshTunnel):
        super().__init__()
        self.args = args
        self.tunnel = tunnel
        self.bus = FrameBus()
        self.bus.frame_ready.connect(self._on_frame)
        self.bus.disconnected.connect(self._on_disconnect)

        self._lock = threading.Lock()
        self._pending_img: QImage | None = None
        self._img: QImage | None = None
        self._phone_w = 0
        self._phone_h = 0
        self._sized = False

        self._sock: socket.socket | None = None
        self._send_lock = threading.Lock()
        self._stop = False
        self._dragging = False
        self._wheel_active = False
        self._pressed_keys: dict[int, tuple[int, int]] = {}

        self._fps_frames = 0
        self._fps_value = 0

        self.setFocusPolicy(Qt.StrongFocus)
        self.setWindowTitle(f"ztscrcpy — {args.host}")
        self.resize(420, 860)

        self._fps_timer = QTimer(self)
        self._fps_timer.timeout.connect(self._update_title)
        self._fps_timer.start(1000)

        self._rx_thread = threading.Thread(target=self._recv_loop, daemon=True)
        self._rx_thread.start()

    def _send_packet(self, payload: bytes):
        if self.args.view_only and payload and payload[0] != PKT_CONFIG:
            return
        sock = self._sock
        if not sock:
            return
        with self._send_lock:
            try:
                sock.sendall(payload)
            except OSError:
                pass

    def _recv_loop(self):
        err_msg = ""
        for attempt in range(25):
            if self._stop:
                return
            try:
                sock = socket.create_connection(("127.0.0.1", self.tunnel.local_port), timeout=5.0)
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self._sock = sock
                sock.sendall(struct.pack("!BHBB", PKT_CONFIG, self.args.max_size, self.args.quality, self.args.max_fps))
                sock.settimeout(None)
                while not self._stop:
                    hdr = recv_exact(sock, 16)
                    magic, w, h, _flags, jpeg_len = struct.unpack("!IHHII", hdr)
                    if magic != MIRROR_MAGIC or jpeg_len == 0 or jpeg_len > 16_000_000:
                        raise ValueError(f"invalid mirror header magic=0x{magic:x} len={jpeg_len}")
                    jpeg = recv_exact(sock, jpeg_len)
                    img = QImage.fromData(jpeg, "JPG")
                    if img.isNull():
                        continue
                    with self._lock:
                        self._pending_img = img
                        self._phone_w = w
                        self._phone_h = h
                        self._fps_frames += 1
                    self.bus.frame_ready.emit()
                return
            except EOFError:
                # Tunnel may have accepted before remote ztmetro-mirror.sock was ready
                if self._sock:
                    try:
                        self._sock.close()
                    except OSError:
                        pass
                    self._sock = None
                if attempt < 8 and self._phone_w == 0:
                    time.sleep(0.25)
                    continue
                err_msg = "connection closed by phone"
                break
            except Exception as e:
                err_msg = str(e)
                break
        if not self._stop:
            self.bus.disconnected.emit(err_msg)

    def _on_frame(self):
        with self._lock:
            img = self._pending_img
            self._pending_img = None
            w, h = self._phone_w, self._phone_h
        if img is None:
            return
        self._img = img
        if not self._sized and w > 0 and h > 0:
            self._sized = True
            screen = QGuiApplication.primaryScreen()
            avail = screen.availableGeometry() if screen else None
            max_h = int(avail.height() * 0.84) if avail else 860
            target_h = min(max_h, max(640, h))
            target_w = max(240, int(round(target_h * w / h)))
            self.resize(target_w, target_h)
            self._update_title()
        self.update()

    def _update_title(self):
        with self._lock:
            self._fps_value = self._fps_frames
            self._fps_frames = 0
            w, h = self._phone_w, self._phone_h
        vo = " [view-only]" if self.args.view_only else ""
        if w > 0:
            self.setWindowTitle(f"ztscrcpy — {self.args.host} ({w}×{h} @ {self._fps_value} fps){vo}")
        else:
            self.setWindowTitle(f"ztscrcpy — {self.args.host} (connecting...){vo}")

    def _on_disconnect(self, reason: str):
        self.setWindowTitle(f"ztscrcpy — disconnected ({reason})")

    def _image_rect(self) -> QRectF:
        if self._img is None or self._img.isNull():
            return QRectF(0, 0, self.width(), self.height())
        ww, wh = self.width(), self.height()
        iw, ih = self._img.width(), self._img.height()
        scale = min(ww / iw, wh / ih)
        dw, dh = iw * scale, ih * scale
        return QRectF((ww - dw) / 2.0, (wh - dh) / 2.0, dw, dh)

    def _map_norm(self, pos) -> tuple[int, int]:
        r = self._image_rect()
        u = (pos.x() - r.x()) / max(1.0, r.width())
        v = (pos.y() - r.y()) / max(1.0, r.height())
        u = 0.0 if u < 0.0 else 1.0 if u > 1.0 else u
        v = 0.0 if v < 0.0 else 1.0 if v > 1.0 else v
        return int(round(u * 65535)), int(round(v * 65535))

    def paintEvent(self, event):
        painter = QPainter(self)
        painter.fillRect(self.rect(), QColor(17, 17, 17))
        if self._img is not None and not self._img.isNull():
            painter.setRenderHint(QPainter.SmoothPixmapTransform, True)
            painter.drawImage(self._image_rect(), self._img)

    def mousePressEvent(self, event):
        if event.button() == Qt.LeftButton:
            self._dragging = True
            nx, ny = self._map_norm(event.position())
            self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 0, nx, ny))
        elif event.button() == Qt.RightButton:
            self._send_packet(struct.pack("!BB", PKT_NAV, 0))  # Back
        elif event.button() == Qt.MiddleButton:
            self._send_packet(struct.pack("!BB", PKT_NAV, 1))  # Start / Home

    def mouseMoveEvent(self, event):
        if self._dragging and (event.buttons() & Qt.LeftButton):
            nx, ny = self._map_norm(event.position())
            self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 1, nx, ny))

    def mouseReleaseEvent(self, event):
        if event.button() == Qt.LeftButton and self._dragging:
            self._dragging = False
            nx, ny = self._map_norm(event.position())
            self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 2, nx, ny))

    def wheelEvent(self, event):
        if self._dragging or self._wheel_active or self.args.view_only:
            return
        dy = event.angleDelta().y()
        if dy == 0:
            return
        nx, ny = self._map_norm(event.position())
        step = int(65535 * 0.045) * (1 if dy > 0 else -1)
        self._wheel_active = True
        self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 0, nx, ny))

        def step1():
            if not self._dragging:
                y1 = max(0, min(65535, ny + step))
                self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 1, nx, y1))

        def step2():
            if not self._dragging:
                y2 = max(0, min(65535, ny + step * 2))
                self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 1, nx, y2))

        def step3():
            y3 = max(0, min(65535, ny + step * 3))
            if not self._dragging:
                self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 1, nx, y3))
                self._send_packet(struct.pack("!BBHH", PKT_TOUCH, 2, nx, y3))
            self._wheel_active = False

        QTimer.singleShot(12, step1)
        QTimer.singleShot(24, step2)
        QTimer.singleShot(36, step3)

    def keyPressEvent(self, event):
        key = event.key()
        mods_qt = event.modifiers()
        ctrl = bool(mods_qt & Qt.ControlModifier)
        alt = bool(mods_qt & Qt.AltModifier)
        shift = bool(mods_qt & Qt.ShiftModifier)

        # Handy scrcpy-like navigation shortcuts
        if ctrl and not alt:
            if key == Qt.Key_P:
                self._send_packet(struct.pack("!BB", PKT_NAV, 3))  # Power toggle
                return
            if key == Qt.Key_Up:
                self._send_packet(struct.pack("!BB", PKT_NAV, 5))  # Volume +
                return
            if key == Qt.Key_Down:
                self._send_packet(struct.pack("!BB", PKT_NAV, 6))  # Volume -
                return
        if alt and not ctrl:
            if key == Qt.Key_B:
                self._send_packet(struct.pack("!BB", PKT_NAV, 0))  # Back
                return
            if key == Qt.Key_H:
                self._send_packet(struct.pack("!BB", PKT_NAV, 1))  # Start / Home
                return
            if key == Qt.Key_S:
                self._send_packet(struct.pack("!BB", PKT_NAV, 7))  # App Switcher
                return

        if key == Qt.Key_Back:
            self._send_packet(struct.pack("!BB", PKT_NAV, 0))
            return
        if key == Qt.Key_HomePage:
            self._send_packet(struct.pack("!BB", PKT_NAV, 1))
            return

        mod_bits = (1 if shift else 0) | (2 if ctrl else 0) | (4 if alt else 0)
        evdev = qt_key_to_evdev(key)
        special = key in (
            Qt.Key_Escape, Qt.Key_Backspace, Qt.Key_Tab, Qt.Key_Backtab,
            Qt.Key_Return, Qt.Key_Enter, Qt.Key_Home, Qt.Key_End,
            Qt.Key_Left, Qt.Key_Right, Qt.Key_Up, Qt.Key_Down,
            Qt.Key_PageUp, Qt.Key_PageDown, Qt.Key_Insert, Qt.Key_Delete,
        ) or (Qt.Key_F1 <= key <= Qt.Key_F12)

        if (special or ctrl or alt) and evdev:
            self._pressed_keys[key] = (evdev, mod_bits)
            self._send_packet(struct.pack("!BBIB", PKT_KEY, 1, evdev, mod_bits))
            return

        text = event.text()
        if text and (ord(text[0]) >= 0x20 or text in ("\r", "\n", "\t")):
            data = text.encode("utf-8")[:256]
            self._send_packet(struct.pack("!BH", PKT_TEXT, len(data)) + data)

    def keyReleaseEvent(self, event):
        if event.isAutoRepeat():
            return
        info = self._pressed_keys.pop(event.key(), None)
        if info:
            evdev, mod_bits = info
            self._send_packet(struct.pack("!BBIB", PKT_KEY, 0, evdev, mod_bits))

    def closeEvent(self, event):
        self._stop = True
        if self._sock:
            try:
                self._sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        self.tunnel.close()
        super().closeEvent(event)


def parse_args():
    p = argparse.ArgumentParser(description="Mirror & control ztOS (scrcpy-like).")
    p.add_argument("target", nargs="?", default="172.16.42.1", help="[user@]host (default: 172.16.42.1)")
    p.add_argument("-m", "--max-size", type=int, default=960, help="Max width/height in pixels (default: 960)")
    p.add_argument("-q", "--quality", type=int, default=80, help="JPEG quality 20..95 (default: 80)")
    p.add_argument("--max-fps", type=int, default=60, help="Frame rate cap 1..60 (default: 60)")
    p.add_argument("--view-only", action="store_true", help="Disable remote input")
    p.add_argument("--socket", default="/run/user/1000/ztmetro-mirror.sock", help="Remote Unix socket path")
    args = p.parse_args()
    if "@" in args.target:
        args.user, args.host = args.target.split("@", 1)
    else:
        args.user = os.environ.get("ZT_USER", "ztos")
        args.host = args.target
    args.password = os.environ.get("ZT_PW", "ztos")
    return args


def main():
    args = parse_args()
    tunnel = SshTunnel(args.user, args.password, args.host, args.socket)
    atexit.register(tunnel.close)
    try:
        tunnel.start()
    except Exception as e:
        print(f"ztscrcpy: {e}", file=sys.stderr)
        sys.exit(1)

    app = QApplication(sys.argv[:1])
    win = MirrorWindow(args, tunnel)
    win.show()
    rc = app.exec()
    tunnel.close()
    sys.exit(rc)


if __name__ == "__main__":
    main()
