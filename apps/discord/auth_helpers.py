# SPDX-License-Identifier: GPL-2.0-or-later
"""Easy mobile login helpers for ztOS Discord:

1. QR Code Login (Discord Remote Auth v2 over WebSocket + RSA-OAEP-SHA256)
2. Local PC/Browser Web Login (tiny local HTTP form with 4-digit pairing PIN)
3. Email + Password Login (with TOTP 2FA support)
"""
from __future__ import annotations

import base64
import hashlib
import html
import json
import os
import random
import shutil
import socket
import ssl
import subprocess
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, HTTPServer
from typing import List, Optional

from PySide6.QtCore import QObject, Signal

from gateway import _RawWebSocket

REMOTE_AUTH_WS = "wss://remote-auth-gateway.discord.gg/?v=2"
REMOTE_AUTH_LOGIN_URL = "https://discord.com/api/v9/users/@me/remote-auth/login"
AUTH_LOGIN_URL = "https://discord.com/api/v9/auth/login"
AUTH_TOTP_URL = "https://discord.com/api/v9/auth/mfa/totp"
UA = "Mozilla/5.0 (Linux; ztOS) AppleWebKit/537.36 (KHTML, like Gecko) ztOS-Discord/1.0"


def render_qr_png(text: str) -> bytes:
    """Render a crisp sharp QR code PNG using qrencode (installed on ztOS)."""
    qrencode = shutil.which("qrencode")
    if not qrencode:
        return b""
    proc = subprocess.run(
        [qrencode, "-t", "PNG", "-s", "8", "-m", "2", "-l", "M", "-o", "-", text],
        capture_output=True,
        timeout=5,
    )
    return proc.stdout if proc.returncode == 0 else b""


class RemoteAuthQR(QObject):
    """Discord Remote Auth v2 QR code login session running off the UI thread."""

    qr_ready = Signal(str, bytes)     # (qr_url, png_bytes)
    scanned = Signal(str)             # username
    token_received = Signal(str)      # discord token
    status_changed = Signal(str)      # human-readable status
    failed = Signal(str)              # error message

    def __init__(self, parent: Optional[QObject] = None):
        super().__init__(parent)
        self._running = False
        self._ws: Optional[_RawWebSocket] = None
        self._thread: Optional[threading.Thread] = None

    def start(self):
        self.stop()
        self._running = True
        self._thread = threading.Thread(target=self._run, name="discord-qr-auth", daemon=True)
        self._thread.start()

    def stop(self):
        self._running = False
        ws = self._ws
        self._ws = None
        if ws is not None:
            ws.close()

    def _run(self):
        try:
            from cryptography.hazmat.primitives import hashes, serialization
            from cryptography.hazmat.primitives.asymmetric import padding, rsa
        except Exception as e:
            self.failed.emit(f"QR login requires python-cryptography: {e}")
            return

        self.status_changed.emit("generating secure key...")
        private_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        pub_der = private_key.public_key().public_bytes(
            encoding=serialization.Encoding.DER,
            format=serialization.PublicFormat.SubjectPublicKeyInfo,
        )
        encoded_pub = base64.b64encode(pub_der).decode("ascii")

        def decrypt_oaep(b64_data: str) -> bytes:
            raw = base64.b64decode(b64_data)
            return private_key.decrypt(
                raw,
                padding.OAEP(
                    mgf=padding.MGF1(algorithm=hashes.SHA256()),
                    algorithm=hashes.SHA256(),
                    label=None,
                ),
            )

        ws = _RawWebSocket(REMOTE_AUTH_WS, extra_headers={"Origin": "https://discord.com"})
        self._ws = ws
        try:
            self.status_changed.emit("connecting to Discord...")
            ws.connect()
            hb_interval = 41.25
            next_hb = float("inf")

            while self._running:
                now = time.monotonic()
                if now >= next_hb:
                    ws.send_json({"op": "heartbeat"})
                    next_hb = now + hb_interval

                if not ws.poll_readable(timeout=0.25):
                    continue
                opcode, payload = ws.recv_frame()
                if opcode == 0x8:
                    if self._running:
                        self.failed.emit("QR code expired — tap refresh to try again.")
                    return
                if opcode != 0x1:
                    continue

                pkt = json.loads(payload.decode("utf-8"))
                op = pkt.get("op")

                if op == "hello":
                    hb_interval = max(5.0, (pkt.get("heartbeat_interval") or 41250) / 1000.0)
                    next_hb = time.monotonic() + hb_interval
                    ws.send_json({"op": "init", "encoded_public_key": encoded_pub})

                elif op == "nonce_proof":
                    nonce = decrypt_oaep(pkt["encrypted_nonce"])
                    digest = hashlib.sha256(nonce).digest()
                    proof = base64.urlsafe_b64encode(digest).decode("ascii").rstrip("=")
                    ws.send_json({"op": "nonce_proof", "proof": proof})

                elif op == "pending_remote_init":
                    fp = pkt.get("fingerprint", "")
                    url = f"https://discord.com/ra/{fp}"
                    png = render_qr_png(url)
                    self.status_changed.emit("scan with the Discord app on another device")
                    self.qr_ready.emit(url, png)

                elif op == "pending_ticket":
                    username = "your account"
                    try:
                        user_str = decrypt_oaep(pkt["encrypted_user_payload"]).decode("utf-8")
                        parts = user_str.split(":")
                        if len(parts) >= 4:
                            username = parts[3]
                    except Exception:
                        pass
                    self.status_changed.emit(f"scanned by {username} — tap 'Yes, log me in'")
                    self.scanned.emit(username)

                elif op == "pending_login":
                    ticket = pkt.get("ticket", "")
                    self.status_changed.emit("completing sign in...")
                    token = self._exchange_ticket(ticket, decrypt_oaep)
                    self._running = False
                    self.token_received.emit(token)
                    return

                elif op == "cancel":
                    self.failed.emit("Login cancelled on the other device.")
                    return

        except Exception as e:
            if self._running:
                self.failed.emit(f"QR login error: {e}")
        finally:
            ws.close()
            if self._ws is ws:
                self._ws = None

    def _exchange_ticket(self, ticket: str, decrypt_oaep) -> str:
        ctx = ssl.create_default_context()
        body = json.dumps({"ticket": ticket}).encode("utf-8")
        req = urllib.request.Request(
            REMOTE_AUTH_LOGIN_URL,
            data=body,
            headers={
                "Content-Type": "application/json",
                "User-Agent": UA,
                "Origin": "https://discord.com",
            },
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=15.0, context=ctx) as resp:
            data = json.loads(resp.read().decode("utf-8"))
        enc = data.get("encrypted_token", "")
        if not enc:
            raise RuntimeError("No encrypted token returned by Discord")
        return decrypt_oaep(enc).decode("utf-8")


# ---- Local PC/Browser Web Paste Server --------------------------------------

def local_ip_addresses() -> List[str]:
    """Return reachable local IPv4 addresses (USB 172.16.42.1 + Wi-Fi LAN IP)."""
    ips: List[str] = []
    try:
        out = subprocess.check_output(["ip", "-4", "-o", "addr", "show"], text=True, timeout=3)
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 4:
                ip = parts[3].split("/")[0]
                if not ip.startswith("127.") and ip not in ips:
                    ips.append(ip)
    except Exception:
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.connect(("8.8.8.8", 80))
            ip = s.getsockname()[0]
            s.close()
            if ip and not ip.startswith("127."):
                ips.append(ip)
        except Exception:
            pass
    return ips or ["172.16.42.1"]


class LocalWebLoginServer(QObject):
    """Spins up a tiny local HTTP page on the phone so you can paste the token from a PC browser."""

    token_received = Signal(str)

    def __init__(self, port: int = 8765, parent: Optional[QObject] = None):
        super().__init__(parent)
        self.port = port
        self.pin = f"{random.randint(1000, 9999)}"
        self._server: Optional[HTTPServer] = None
        self._thread: Optional[threading.Thread] = None

    def start(self) -> List[str]:
        self.stop()
        self.pin = f"{random.randint(1000, 9999)}"
        parent_obj = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, format, *args):
                pass

            def _send_html(self, body: str, status: int = 200):
                raw = body.encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

            def do_GET(self):
                self._send_html(self._render_page(""))

            def do_POST(self):
                length = int(self.headers.get("Content-Length") or 0)
                raw = self.rfile.read(min(length, 16384)).decode("utf-8", errors="replace")
                form = urllib.parse.parse_qs(raw)
                pin = (form.get("pin", [""])[0]).strip()
                token = (form.get("token", [""])[0]).strip().strip('"').strip("'")
                if pin != parent_obj.pin:
                    self._send_html(self._render_page("Wrong 4-digit PIN. Check your phone screen."), 403)
                    return
                if not token:
                    self._send_html(self._render_page("Please paste your Discord token."), 400)
                    return
                self._send_html(
                    "<!doctype html><html><body style='background:#000;color:#fff;font-family:sans-serif;padding:40px'>"
                    "<h1 style='font-weight:300'>signed in</h1>"
                    "<p style='color:#999'>Your ztOS phone is now logging into Discord. You can close this tab.</p>"
                    "</body></html>"
                )
                parent_obj.token_received.emit(token)
                threading.Thread(target=parent_obj.stop, daemon=True).start()

            def _render_page(self, error: str) -> str:
                err_html = f"<p style='color:#fa6800'>{html.escape(error)}</p>" if error else ""
                return f"""<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ztOS Discord Sign In</title>
<style>
  body {{ background:#000; color:#fff; font-family:Segoe UI,sans-serif; max-width:440px; margin:48px auto; padding:0 20px; }}
  h1 {{ font-weight:300; font-size:36px; margin:0 0 8px; }}
  p {{ color:#999; font-size:14px; line-height:1.5; }}
  label {{ display:block; margin:18px 0 6px; font-size:12px; text-transform:uppercase; color:#aaa; letter-spacing:1px; }}
  input {{ width:100%; box-sizing:border-box; background:#1a1a1a; color:#fff; border:2px solid #444; padding:10px; font-size:16px; border-radius:0; }}
  input:focus {{ border-color:#1ba1e2; outline:none; }}
  button {{ margin-top:20px; background:#1ba1e2; color:#fff; border:none; padding:12px 24px; font-size:16px; cursor:pointer; border-radius:0; }}
</style></head>
<body>
  <div style="font-size:11px;letter-spacing:1px;color:#1ba1e2;font-weight:600">ZTOS DISCORD</div>
  <h1>sign in on phone</h1>
  <p>Enter the 4-digit PIN shown on your ztOS phone and paste your Discord token below.</p>
  {err_html}
  <form method="POST">
    <label>4-digit PIN from phone</label>
    <input name="pin" inputmode="numeric" maxlength="6" autocomplete="off" required>
    <label>Discord token</label>
    <input name="token" type="password" autocomplete="off" required>
    <button type="submit">send to phone</button>
  </form>
</body></html>"""

        HTTPServer.allow_reuse_address = True
        self._server = HTTPServer(("0.0.0.0", self.port), Handler)
        self._thread = threading.Thread(target=self._server.serve_forever, name="discord-web-login", daemon=True)
        self._thread.start()
        return [f"http://{ip}:{self.port}" for ip in local_ip_addresses()]

    def stop(self):
        srv = self._server
        self._server = None
        if srv is not None:
            try:
                srv.shutdown()
                srv.server_close()
            except Exception:
                pass


# ---- Email + Password (+ 2FA TOTP) Login ------------------------------------

def email_password_login(login: str, password: str) -> dict:
    """Call Discord POST /api/v9/auth/login. Returns dict with token, mfa+ticket, or error."""
    ctx = ssl.create_default_context()
    body = json.dumps({"login": login.strip(), "password": password, "undelete": False}).encode("utf-8")
    req = urllib.request.Request(
        AUTH_LOGIN_URL,
        data=body,
        headers={"Content-Type": "application/json", "User-Agent": UA},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=15.0, context=ctx) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            data = json.loads(raw)
        except Exception:
            data = {}
        if "captcha_key" in data:
            return {"error": "Discord asked for a CAPTCHA on password login. Use QR Code or Sign in from PC instead."}
        msg = data.get("message") or f"Login failed (HTTP {e.code})"
        return {"error": msg}
    except Exception as e:
        return {"error": str(e)}


def submit_totp(ticket: str, code: str) -> dict:
    """Complete 2FA login via POST /api/v9/auth/mfa/totp."""
    ctx = ssl.create_default_context()
    body = json.dumps({"code": code.strip(), "ticket": ticket}).encode("utf-8")
    req = urllib.request.Request(
        AUTH_TOTP_URL,
        data=body,
        headers={"Content-Type": "application/json", "User-Agent": UA},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=15.0, context=ctx) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            data = json.loads(raw)
        except Exception:
            data = {}
        return {"error": data.get("message") or f"2FA failed (HTTP {e.code})"}
    except Exception as e:
        return {"error": str(e)}
