# SPDX-License-Identifier: GPL-2.0-or-later
"""Discord Gateway WebSocket v10 client (pure Python stdlib + TLS).

Implements:
- RFC 6455 TLS WebSocket framing on a background thread (zero external deps)
- Hello (op 10) & jittered Heartbeat loop (op 1) with Heartbeat ACK (op 11)
- Identify (op 2) & Resume (op 6) with exponential backoff reconnects
- Lazy guild subscriptions (op 14) so only viewed channels stream high-volume updates
- Real-time dispatch events bridged to Qt signals on the UI thread
"""
from __future__ import annotations

import base64
import hashlib
import json
import os
import random
import select
import socket
import ssl
import struct
import threading
import time
import urllib.parse
from typing import Dict, Optional

from PySide6.QtCore import QObject, Signal

GATEWAY_URL = "wss://gateway.discord.gg/?v=10&encoding=json"
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

# Non-resumable / fatal close codes
FATAL_CLOSE_CODES = {4004, 4010, 4011, 4012, 4013, 4014}

# Only dispatch events the client actually consumes (avoids waking UI thread on ignored events)
HANDLED_EVENTS = {
    "READY",
    "READY_SUPPLEMENTAL",
    "MESSAGE_CREATE",
    "MESSAGE_UPDATE",
    "MESSAGE_DELETE",
    "MESSAGE_POLL_VOTE_ADD",
    "MESSAGE_POLL_VOTE_REMOVE",
    "PRESENCE_UPDATE",
    "TYPING_START",
    "GUILD_CREATE",
    "GUILD_MEMBER_UPDATE",
    "GUILD_ROLE_CREATE",
    "GUILD_ROLE_UPDATE",
    "GUILD_ROLE_DELETE",
    "CHANNEL_CREATE",
}


class _RawWebSocket:
    """Minimal, fast RFC 6455 TLS WebSocket client using stdlib socket + ssl."""

    def __init__(self, url: str, timeout: float = 15.0, extra_headers: Optional[Dict[str, str]] = None):
        self.url = url
        self.timeout = timeout
        self.extra_headers = extra_headers or {}
        self._sock: Optional[ssl.SSLSocket] = None
        self._send_lock = threading.Lock()
        self._closed = False

    def connect(self):
        parsed = urllib.parse.urlparse(self.url)
        host = parsed.hostname or "gateway.discord.gg"
        port = parsed.port or (443 if parsed.scheme == "wss" else 80)
        path = parsed.path or "/"
        if parsed.query:
            path = f"{path}?{parsed.query}"

        raw = socket.create_connection((host, port), timeout=self.timeout)
        raw.settimeout(self.timeout)
        if parsed.scheme == "wss":
            ctx = ssl.create_default_context()
            self._sock = ctx.wrap_socket(raw, server_hostname=host)
        else:
            self._sock = raw

        key = base64.b64encode(os.urandom(16)).decode("ascii")
        extra = "".join(f"{k}: {v}\r\n" for k, v in self.extra_headers.items())
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n"
            f"User-Agent: ztOS-Discord/1.0\r\n"
            f"{extra}\r\n"
        )
        self._sock.sendall(req.encode("ascii"))

        header_buf = b""
        while b"\r\n\r\n" not in header_buf:
            chunk = self._sock.recv(4096)
            if not chunk:
                raise ConnectionError("WebSocket handshake closed")
            header_buf += chunk
            if len(header_buf) > 32768:
                raise ConnectionError("WebSocket handshake header too large")

        head, self._leftover = header_buf.split(b"\r\n\r\n", 1)
        lines = head.decode("latin1").split("\r\n")
        if not lines or "101" not in lines[0]:
            raise ConnectionError(f"WebSocket upgrade failed: {lines[0] if lines else 'empty'}")

        expected = base64.b64encode(hashlib.sha1((key + WS_GUID).encode("ascii")).digest()).decode("ascii")
        hdrs = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                hdrs[k.strip().lower()] = v.strip()
        if hdrs.get("sec-websocket-accept") != expected:
            raise ConnectionError("Invalid Sec-WebSocket-Accept")

    def _recv_exact(self, n: int) -> bytes:
        buf = bytearray()
        if self._leftover:
            take = min(n, len(self._leftover))
            buf.extend(self._leftover[:take])
            self._leftover = self._leftover[take:]
        while len(buf) < n:
            if self._sock is None:
                raise ConnectionError("Socket closed")
            chunk = self._sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("EOF")
            buf.extend(chunk)
        return bytes(buf)

    def poll_readable(self, timeout: float = 0.2) -> bool:
        if self._leftover:
            return True
        if self._sock is None or self._closed:
            return False
        if hasattr(self._sock, "pending") and self._sock.pending() > 0:
            return True
        r, _, _ = select.select([self._sock], [], [], timeout)
        return bool(r)

    def recv_frame(self) -> tuple[int, bytes]:
        """Read a complete (potentially fragmented) WebSocket message."""
        fragments = bytearray()
        msg_opcode = None
        while True:
            b1, b2 = self._recv_exact(2)
            fin = (b1 & 0x80) != 0
            opcode = b1 & 0x0F
            masked = (b2 & 0x80) != 0
            length = b2 & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._recv_exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._recv_exact(8))[0]
            mask_key = self._recv_exact(4) if masked else b""
            payload = self._recv_exact(length) if length else b""
            if masked:
                payload = bytes(b ^ mask_key[i % 4] for i, b in enumerate(payload))

            if opcode == 0x9:  # ping -> pong immediately
                self.send_frame(0xA, payload)
                continue
            if opcode == 0xA:  # pong
                continue
            if opcode == 0x8:  # close
                return 0x8, payload

            if opcode != 0x0:
                msg_opcode = opcode
            fragments.extend(payload)
            if fin:
                return msg_opcode or 0x1, bytes(fragments)

    def send_frame(self, opcode: int, data: bytes = b""):
        if self._closed or self._sock is None:
            return
        mask_key = os.urandom(4)
        length = len(data)
        header = bytearray([0x80 | (opcode & 0x0F)])
        if length < 126:
            header.append(0x80 | length)
        elif length < 65536:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", length))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", length))
        header.extend(mask_key)
        masked = bytes(b ^ mask_key[i % 4] for i, b in enumerate(data))
        with self._send_lock:
            if self._sock is not None and not self._closed:
                self._sock.sendall(bytes(header) + masked)

    def send_json(self, obj: dict):
        self.send_frame(0x1, json.dumps(obj, separators=(",", ":")).encode("utf-8"))

    def close(self, code: int = 1000):
        if self._closed:
            return
        self._closed = True
        try:
            self.send_frame(0x8, struct.pack("!H", code))
        except Exception:
            pass
        try:
            if self._sock is not None:
                self._sock.close()
        except Exception:
            pass
        self._sock = None


class DiscordGateway(QObject):
    """Discord WebSocket v10 Gateway state machine running off the UI thread."""

    state_changed = Signal(str)        # disconnected | connecting | connected | resuming | auth_failed
    event_received = Signal(str, dict) # (event_name, data)

    def __init__(self, parent: Optional[QObject] = None):
        super().__init__(parent)
        self._token: str = ""
        self._running = False
        self._thread: Optional[threading.Thread] = None
        self._ws: Optional[_RawWebSocket] = None
        self._seq: Optional[int] = None
        self._session_id: Optional[str] = None
        self._resume_url: Optional[str] = None
        self._status: str = "online"
        self._custom_status: str = ""
        self._subscribed_guild: Optional[str] = None
        self._subscribed_channel: Optional[str] = None

    def start(self, token: str, status: str = "online", custom_status: str = ""):
        self.stop()
        self._token = token.strip()
        self._status = status or "online"
        self._custom_status = custom_status or ""
        if not self._token:
            return
        self._running = True
        self._thread = threading.Thread(target=self._run_loop, name="discord-gateway", daemon=True)
        self._thread.start()

    def stop(self):
        self._running = False
        ws = self._ws
        self._ws = None
        if ws is not None:
            ws.close(1000)
        self._seq = None
        self._session_id = None
        self._resume_url = None
        self.state_changed.emit("disconnected")

    def subscribe_channel(self, guild_id: str, channel_id: str):
        """Lazy guild subscription (op 14) for active channel only."""
        self._subscribed_guild = guild_id
        self._subscribed_channel = channel_id
        ws = self._ws
        if ws is None or not guild_id or not channel_id:
            return
        try:
            ws.send_json({
                "op": 14,
                "d": {
                    "guild_id": guild_id,
                    "typing": True,
                    "activities": True,
                    "threads": False,
                    "channels": {channel_id: [[0, 99]]},
                },
            })
        except Exception:
            pass

    def update_presence(self, status: str, custom_status: str = ""):
        """Send Gateway op 3 presence update."""
        self._status = status
        self._custom_status = custom_status
        ws = self._ws
        if ws is None:
            return
        activities = []
        if custom_status:
            activities.append({
                "name": "Custom Status",
                "type": 4,
                "state": custom_status,
            })
        try:
            ws.send_json({
                "op": 3,
                "d": {
                    "since": int(time.time() * 1000) if status == "idle" else None,
                    "activities": activities,
                    "status": status,
                    "afk": status == "idle",
                },
            })
        except Exception:
            pass

    def _run_loop(self):
        backoff = 1.0
        while self._running:
            can_resume = bool(self._session_id and self._seq is not None)
            url = (self._resume_url + "/?v=10&encoding=json") if (can_resume and self._resume_url) else GATEWAY_URL
            self.state_changed.emit("resuming" if can_resume else "connecting")
            ws = _RawWebSocket(url)
            self._ws = ws
            try:
                ws.connect()
                backoff = 1.0
                close_code = self._session_loop(ws, can_resume)
                if close_code in FATAL_CLOSE_CODES:
                    self._running = False
                    self.state_changed.emit("auth_failed")
                    return
            except Exception:
                pass
            finally:
                ws.close()
                if self._ws is ws:
                    self._ws = None

            if not self._running:
                break
            self.state_changed.emit("disconnected")
            sleep_for = min(30.0, backoff) * random.uniform(0.8, 1.2)
            end = time.monotonic() + sleep_for
            while self._running and time.monotonic() < end:
                time.sleep(0.2)
            backoff = min(30.0, backoff * 2.0)

    def _session_loop(self, ws: _RawWebSocket, try_resume: bool) -> int:
        heartbeat_interval = 41.25
        next_hb = float("inf")
        ack_received = True
        identified = False

        while self._running:
            now = time.monotonic()
            if now >= next_hb:
                if not ack_received:
                    return 4000  # zombie connection -> reconnect & resume
                ack_received = False
                ws.send_json({"op": 1, "d": self._seq})
                next_hb = now + heartbeat_interval

            if not ws.poll_readable(timeout=0.25):
                continue

            opcode, payload = ws.recv_frame()
            if opcode == 0x8:  # Close frame
                code = struct.unpack("!H", payload[:2])[0] if len(payload) >= 2 else 1000
                if code in (1000, 1001, 4007, 4009):
                    self._session_id = None
                    self._seq = None
                return code
            if opcode != 0x1:
                continue

            try:
                pkt = json.loads(payload.decode("utf-8"))
            except Exception:
                continue

            op = pkt.get("op")
            s = pkt.get("s")
            t = pkt.get("t")
            d = pkt.get("d")

            if s is not None:
                self._seq = s

            if op == 10:  # Hello
                hb_ms = (d or {}).get("heartbeat_interval", 41250)
                heartbeat_interval = max(5.0, hb_ms / 1000.0)
                # Jittered first heartbeat per Discord spec
                next_hb = time.monotonic() + heartbeat_interval * random.uniform(0.1, 0.9)
                ack_received = True
                if try_resume and self._session_id and self._seq is not None:
                    ws.send_json({
                        "op": 6,
                        "d": {
                            "token": self._token,
                            "session_id": self._session_id,
                            "seq": self._seq,
                        },
                    })
                else:
                    self._send_identify(ws)
                identified = True

            elif op == 1:  # Immediate heartbeat requested
                ws.send_json({"op": 1, "d": self._seq})
                next_hb = time.monotonic() + heartbeat_interval

            elif op == 11:  # Heartbeat ACK
                ack_received = True

            elif op == 7:  # Reconnect
                return 4000

            elif op == 9:  # Invalid session
                resumable = bool(d)
                if not resumable:
                    self._session_id = None
                    self._seq = None
                    self._resume_url = None
                time.sleep(random.uniform(1.0, 3.0))
                return 4009

            elif op == 0 and t:  # Dispatch
                if t == "READY" and isinstance(d, dict):
                    self._session_id = d.get("session_id")
                    self._resume_url = d.get("resume_gateway_url")
                    self.state_changed.emit("connected")
                    if self._subscribed_guild and self._subscribed_channel:
                        self.subscribe_channel(self._subscribed_guild, self._subscribed_channel)
                elif t == "RESUMED":
                    self.state_changed.emit("connected")
                if t in HANDLED_EVENTS:
                    self.event_received.emit(t, d if isinstance(d, dict) else {})

            if not identified and time.monotonic() > next_hb:
                return 4000

        return 1000

    def _send_identify(self, ws: _RawWebSocket):
        activities = []
        if self._custom_status:
            activities.append({"name": "Custom Status", "type": 4, "state": self._custom_status})
        ws.send_json({
            "op": 2,
            "d": {
                "token": self._token,
                "capabilities": 16381,
                "properties": {
                    "os": "Linux",
                    "browser": "ztOS Discord",
                    "device": "ztOS",
                },
                "presence": {
                    "status": self._status,
                    "since": 0,
                    "activities": activities,
                    "afk": False,
                },
                "compress": False,
            },
        })
