#!/usr/bin/env python3
"""Comprehensive end-to-end test suite for ztconnectd, ztconnect, and ztnotifyd."""

import datetime
import hashlib
import json
import os
import select
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import NameOID
import dbus

ROOT = Path(__file__).resolve().parents[3]
APP_DIR = ROOT / "apps" / "kdeconnect"
ZTCONNECTD = APP_DIR / "ztconnectd"
ZTCONNECT = APP_DIR / "ztconnect"
ZTNOTIFYD = ROOT / "ztmetro" / "notifyd" / "ztnotifyd"


def wait_until(pred, timeout=8.0, step=0.05, msg="condition timed out"):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        val = pred()
        if val:
            return val
        time.sleep(step)
    raise AssertionError(msg)


def generate_self_signed_cert(device_id: str, dir_path: Path):
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    now = datetime.datetime.now(datetime.timezone.utc)
    name = x509.Name([
        x509.NameAttribute(NameOID.ORGANIZATION_NAME, "ztOS-Test"),
        x509.NameAttribute(NameOID.COMMON_NAME, device_id),
    ])
    cert = (
        x509.CertificateBuilder()
        .subject_name(name)
        .issuer_name(name)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=3650))
        .sign(key, hashes.SHA256())
    )
    cert_path = dir_path / f"{device_id}.crt"
    key_path = dir_path / f"{device_id}.key"
    cert_path.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    key_path.write_bytes(
        key.private_bytes(
            serialization.Encoding.PEM,
            serialization.PrivateFormat.TraditionalOpenSSL,
            serialization.NoEncryption(),
        )
    )
    return cert, cert_path, key_path


def compute_expected_verification_key(cert_a: x509.Certificate, cert_b: x509.Certificate, ts: int) -> str:
    da = cert_a.public_key().public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo
    )
    db = cert_b.public_key().public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo
    )
    if da < db:
        da, db = db, da
    h = hashlib.sha256()
    h.update(da)
    h.update(db)
    h.update(str(ts).encode("ascii"))
    return h.hexdigest()[:8].upper()


class IpcClient:
    def __init__(self, sock_path: Path):
        self.sock_path = sock_path
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(str(sock_path))
        self.sock.setblocking(False)
        self.buf = b""
        self.state = {}
        self.toasts = []
        self._lock = threading.Lock()
        self._stop = False
        self._thread = threading.Thread(target=self._reader, daemon=True)
        self._thread.start()

    def _reader(self):
        while not self._stop:
            r, _, _ = select.select([self.sock], [], [], 0.1)
            if not r:
                continue
            try:
                data = self.sock.recv(65536)
            except OSError:
                break
            if not data:
                break
            self.buf += data
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                if not line:
                    continue
                obj = json.loads(line.decode("utf-8"))
                with self._lock:
                    if obj.get("event") == "state":
                        self.state = obj["state"]
                    elif obj.get("event") == "toast":
                        self.toasts.append(obj)

    def send(self, obj: dict):
        raw = (json.dumps(obj) + "\n").encode("utf-8")
        self.sock.sendall(raw)

    def get_state(self) -> dict:
        with self._lock:
            return json.loads(json.dumps(self.state))

    def get_toasts(self) -> list:
        with self._lock:
            return list(self.toasts)

    def find_device(self, dev_id: str):
        st = self.get_state()
        for d in st.get("devices", []):
            if d["id"] == dev_id:
                return d
        return None

    def close(self):
        self._stop = True
        try:
            self.sock.close()
        except OSError:
            pass
        self._thread.join(timeout=1.0)


class DaemonProc:
    def __init__(self, workdir: Path, name: str, port: int, no_dbus=True, env=None):
        self.workdir = workdir
        self.config_dir = workdir / f"{name}_cfg"
        self.download_dir = workdir / f"{name}_dl"
        self.socket_path = workdir / f"{name}.sock"
        self.download_dir.mkdir(parents=True, exist_ok=True)
        cmd = [
            str(ZTCONNECTD),
            "--config-dir", str(self.config_dir),
            "--download-dir", str(self.download_dir),
            "--socket", str(self.socket_path),
            "--port", str(port),
            "--name", name,
        ]
        if no_dbus:
            cmd.append("--no-dbus")
        self.proc = subprocess.Popen(
            cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env
        )
        wait_until(lambda: self.socket_path.exists(), timeout=5.0, msg=f"{name} socket missing")
        self.ipc = IpcClient(self.socket_path)
        wait_until(lambda: bool(self.ipc.get_state().get("device_id")), timeout=5.0, msg=f"{name} state empty")

    @property
    def device_id(self) -> str:
        return self.ipc.get_state()["device_id"]

    @property
    def cert_path(self) -> Path:
        return self.config_dir / "cert.pem"

    def close(self):
        if self.ipc:
            self.ipc.close()
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()


class MockKdeConnectPeer:
    """Minimal KDE Connect v8 Python peer implementing inverted control TLS & normal payload TLS."""

    def __init__(self, workdir: Path, device_id: str, name: str, peer_cert_path: Path):
        self.workdir = workdir
        self.device_id = device_id
        self.name = name
        self.cert, self.cert_path, self.key_path = generate_self_signed_cert(device_id, workdir)
        self.peer_cert_path = peer_cert_path
        self.ssock = None
        self.packets = []
        self._lock = threading.Lock()
        self._stop = False
        self._thread = None

    def _make_ssl_ctx(self, server_side: bool) -> ssl.SSLContext:
        purpose = ssl.Purpose.CLIENT_AUTH if server_side else ssl.Purpose.SERVER_AUTH
        ctx = ssl.create_default_context(purpose)
        ctx.check_hostname = False
        ctx.load_cert_chain(certfile=str(self.cert_path), keyfile=str(self.key_path))
        ctx.load_verify_locations(cafile=str(self.peer_cert_path))
        ctx.verify_mode = ssl.CERT_REQUIRED
        return ctx

    def connect(self, host: str, port: int):
        raw = socket.create_connection((host, port), timeout=5.0)
        conn_pkt = {
            "id": int(time.time() * 1000),
            "type": "kdeconnect.identity",
            "body": {
                "deviceId": self.device_id,
                "deviceName": self.name,
                "protocolVersion": 8,
            },
        }
        raw.sendall((json.dumps(conn_pkt) + "\n").encode("utf-8"))
        # Outgoing TCP client -> TLS server in KDE Connect
        ctx = self._make_ssl_ctx(server_side=True)
        self.ssock = ctx.wrap_socket(raw, server_side=True)
        ident_pkt = {
            "id": int(time.time() * 1000),
            "type": "kdeconnect.identity",
            "body": {
                "deviceId": self.device_id,
                "deviceName": self.name,
                "deviceType": "laptop",
                "protocolVersion": 8,
                "incomingCapabilities": [
                    "kdeconnect.ping", "kdeconnect.battery", "kdeconnect.battery.request",
                    "kdeconnect.share.request", "kdeconnect.mpris", "kdeconnect.mpris.request",
                    "kdeconnect.notification", "kdeconnect.notification.request",
                ],
                "outgoingCapabilities": [
                    "kdeconnect.ping", "kdeconnect.battery", "kdeconnect.battery.request",
                    "kdeconnect.share.request", "kdeconnect.mpris", "kdeconnect.mpris.request",
                    "kdeconnect.notification", "kdeconnect.notification.request",
                ],
            },
        }
        self.ssock.sendall((json.dumps(ident_pkt) + "\n").encode("utf-8"))
        # Read peer's encrypted identity packet
        self.ssock.settimeout(5.0)
        buf = b""
        while b"\n" not in buf:
            chunk = self.ssock.recv(4096)
            assert chunk, "peer closed before sending encrypted identity"
            buf += chunk
        line, rest = buf.split(b"\n", 1)
        peer_ident = json.loads(line.decode("utf-8"))
        assert peer_ident["type"] == "kdeconnect.identity"

        self.ssock.settimeout(0.2)
        self._thread = threading.Thread(target=self._reader, args=(rest,), daemon=True)
        self._thread.start()

    def _reader(self, initial: bytes):
        buf = initial
        while not self._stop:
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                if line:
                    with self._lock:
                        self.packets.append(json.loads(line.decode("utf-8")))
            try:
                chunk = self.ssock.recv(65536)
                if not chunk:
                    break
                buf += chunk
            except socket.timeout:
                continue
            except OSError:
                break

    def send_packet(self, ptype: str, body: dict, payload_size=None, payload_port=None):
        pkt = {
            "id": int(time.time() * 1000),
            "type": ptype,
            "body": body,
        }
        if payload_size is not None and payload_port is not None:
            pkt["payloadSize"] = payload_size
            pkt["payloadTransferInfo"] = {"port": payload_port}
        self.ssock.sendall((json.dumps(pkt) + "\n").encode("utf-8"))

    def send_file_payload(self, filename: str, data: bytes):
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.bind(("127.0.0.1", 0))
        srv.listen(2)
        srv.settimeout(5.0)
        port = srv.getsockname()[1]

        def _serve():
            conn, _ = srv.accept()
            ctx = self._make_ssl_ctx(server_side=True)
            sconn = ctx.wrap_socket(conn, server_side=True)
            sconn.sendall(data)
            sconn.unwrap()
            sconn.close()
            srv.close()

        t = threading.Thread(target=_serve, daemon=True)
        t.start()
        self.send_packet(
            "kdeconnect.share.request",
            {"filename": filename, "numberOfFiles": 1, "totalPayloadSize": len(data)},
            payload_size=len(data),
            payload_port=port,
        )
        t.join(timeout=5.0)

    def get_packets(self, ptype=None):
        with self._lock:
            if ptype is None:
                return list(self.packets)
            return [p for p in self.packets if p.get("type") == ptype]

    def clear_packets(self):
        with self._lock:
            self.packets.clear()

    def close(self):
        self._stop = True
        if self.ssock:
            try:
                self.ssock.close()
            except OSError:
                pass
        if self._thread:
            self._thread.join(timeout=1.0)


def test_pairing_persistence_and_file_transfer(tmp: Path):
    print("[1/5] Testing v8 discovery, pairing verification key, persistence, ping & file transfer...")
    a = DaemonProc(tmp, "PhoneA", 1720)
    b = DaemonProc(tmp, "LaptopB", 1721)
    try:
        a.ipc.send({"cmd": "add_host", "host": "127.0.0.1:1721"})
        wait_until(
            lambda: (a.ipc.find_device(b.device_id) or {}).get("reachable")
            and (b.ipc.find_device(a.device_id) or {}).get("reachable"),
            timeout=8.0,
            msg="Daemons did not discover and connect to each other",
        )

        # Pair from A -> B
        a.ipc.send({"cmd": "pair", "device_id": b.device_id})
        wait_until(
            lambda: (a.ipc.find_device(b.device_id) or {}).get("pair_state") == "requested"
            and (b.ipc.find_device(a.device_id) or {}).get("pair_state") == "requested_by_peer",
            timeout=5.0,
            msg="Pairing state did not transition to requested/requested_by_peer",
        )
        key_a = a.ipc.find_device(b.device_id)["verification_key"]
        key_b = b.ipc.find_device(a.device_id)["verification_key"]
        assert len(key_a) == 8 and key_a == key_b, f"Key mismatch: {key_a} != {key_b}"

        # Independently verify verification_key matches upstream PairingHandler formula
        cert_a = x509.load_pem_x509_certificate(a.cert_path.read_bytes())
        cert_b = x509.load_pem_x509_certificate(b.cert_path.read_bytes())
        # Check that some epoch second within +/- 3s produces the exact verification_key
        now_s = int(time.time())
        expected_keys = {compute_expected_verification_key(cert_a, cert_b, now_s + dt) for dt in range(-5, 6)}
        assert key_a in expected_keys, f"verification_key {key_a} did not match SHA256 formula"

        # Accept pairing on B
        b.ipc.send({"cmd": "accept_pair", "device_id": a.device_id})
        wait_until(
            lambda: (a.ipc.find_device(b.device_id) or {}).get("paired")
            and (b.ipc.find_device(a.device_id) or {}).get("paired"),
            timeout=5.0,
            msg="Pairing acceptance did not complete",
        )

        # Ping A -> B
        a.ipc.send({"cmd": "ping", "device_id": b.device_id, "message": "Hello from ztOS"})
        wait_until(
            lambda: any("Hello from ztOS" in t.get("body", "") for t in b.ipc.get_toasts()),
            timeout=5.0,
            msg="Ping was not received by B",
        )

        # Send 256 KB binary file A -> B over TLS payload channel
        payload = os.urandom(256 * 1024 + 137)
        src_file = tmp / "sample_upload.bin"
        src_file.write_bytes(payload)
        a.ipc.send({"cmd": "share_file", "device_id": b.device_id, "path": str(src_file)})
        dst_file = b.download_dir / "sample_upload.bin"
        wait_until(
            lambda: dst_file.exists() and dst_file.stat().st_size == len(payload),
            timeout=10.0,
            msg="Uploaded file did not arrive completely at B",
        )
        assert hashlib.sha256(dst_file.read_bytes()).digest() == hashlib.sha256(payload).digest()

        # Verify persistence across daemon restarts
        a_id, b_id = a.device_id, b.device_id
        a.close()
        b.close()
        a = DaemonProc(tmp, "PhoneA", 1720)
        b = DaemonProc(tmp, "LaptopB", 1721)
        a.ipc.send({"cmd": "refresh"})
        wait_until(
            lambda: (a.ipc.find_device(b_id) or {}).get("paired")
            and (a.ipc.find_device(b_id) or {}).get("reachable")
            and (b.ipc.find_device(a_id) or {}).get("paired"),
            timeout=8.0,
            msg="Paired state did not persist and reconnect across restart",
        )

        # Unpair
        a.ipc.send({"cmd": "unpair", "device_id": b_id})
        wait_until(
            lambda: not (a.ipc.find_device(b_id) or {}).get("paired")
            and not (b.ipc.find_device(a_id) or {}).get("paired"),
            timeout=5.0,
            msg="Unpair did not propagate",
        )
    finally:
        a.close()
        b.close()


def test_security_battery_mpris_and_file_sanitization(tmp: Path):
    print("[2/5] Testing unpaired packet rejection, cert pinning, battery, MPRIS & file path sanitization...")
    a = DaemonProc(tmp, "PhoneSec", 1722)
    mock_id = "mocklaptop0123456789abcdef012345"
    mock = MockKdeConnectPeer(tmp, mock_id, "MockLaptop", a.cert_path)
    try:
        mock.connect("127.0.0.1", 1722)
        wait_until(lambda: (a.ipc.find_device(mock_id) or {}).get("reachable"), timeout=5.0)

        # Unpaired peer must NOT be able to inject ping or share
        mock.send_packet("kdeconnect.ping", {"message": "EvilUnpaired"})
        mock.send_packet("kdeconnect.share.request", {"filename": "unpaired.txt"}, payload_size=0, payload_port=0)
        time.sleep(0.3)
        assert not any("EvilUnpaired" in t.get("body", "") for t in a.ipc.get_toasts())
        assert not (a.download_dir / "unpaired.txt").exists()

        # Pair mock <-> A
        ts = int(time.time())
        mock.send_packet("kdeconnect.pair", {"pair": True, "timestamp": ts})
        wait_until(lambda: (a.ipc.find_device(mock_id) or {}).get("pair_state") == "requested_by_peer")
        a.ipc.send({"cmd": "accept_pair", "device_id": mock_id})
        wait_until(lambda: (a.ipc.find_device(mock_id) or {}).get("paired"))

        # Check A sent battery & requests on connect
        wait_until(
            lambda: len(mock.get_packets("kdeconnect.battery")) >= 1
            and len(mock.get_packets("kdeconnect.mpris.request")) >= 1,
            timeout=5.0,
        )

        # Battery update from mock -> A
        mock.send_packet("kdeconnect.battery", {"currentCharge": 73, "isCharging": True, "thresholdEvent": 0})
        wait_until(
            lambda: (a.ipc.find_device(mock_id) or {}).get("battery_charge") == 73
            and (a.ipc.find_device(mock_id) or {}).get("battery_charging") is True,
            timeout=5.0,
        )

        # MPRIS playerList + metadata + remote control commands
        mock.clear_packets()
        mock.send_packet("kdeconnect.mpris", {"playerList": ["Spotify", "VLC"]})
        wait_until(
            lambda: (a.ipc.find_device(mock_id) or {}).get("players") == ["Spotify", "VLC"],
            timeout=5.0,
        )
        mock.send_packet("kdeconnect.mpris", {
            "player": "Spotify",
            "title": "Harder Better Faster",
            "artist": "Daft Punk",
            "album": "Discovery",
            "isPlaying": True,
            "volume": 65,
            "canPlay": True,
            "canPause": True,
            "canGoNext": True,
            "canGoPrevious": True,
        })
        wait_until(
            lambda: (a.ipc.find_device(mock_id) or {}).get("mpris", {}).get("title") == "Harder Better Faster",
            timeout=5.0,
        )
        mock.clear_packets()
        a.ipc.send({"cmd": "mpris_cmd", "device_id": mock_id, "player": "Spotify", "action": "Next"})
        a.ipc.send({"cmd": "mpris_cmd", "device_id": mock_id, "player": "Spotify", "action": "setVolume", "volume": 42})
        wait_until(
            lambda: any(p["body"].get("action") == "Next" for p in mock.get_packets("kdeconnect.mpris.request"))
            and any(p["body"].get("setVolume") == 42 for p in mock.get_packets("kdeconnect.mpris.request")),
            timeout=5.0,
        )

        # Path traversal sanitization + duplicate filename deduplication
        mock.send_file_payload("../../evil.txt", b"safe content")
        wait_until(lambda: (a.download_dir / "evil.txt").exists(), timeout=5.0)
        assert not (tmp / "evil.txt").exists(), "Path traversal escaped download_dir!"
        assert (a.download_dir / "evil.txt").read_bytes() == b"safe content"

        mock.send_file_payload("dup.txt", b"first")
        wait_until(lambda: (a.download_dir / "dup.txt").exists(), timeout=5.0)
        mock.send_file_payload("dup.txt", b"second")
        wait_until(lambda: (a.download_dir / "dup (1).txt").exists(), timeout=5.0)
        assert (a.download_dir / "dup (1).txt").read_bytes() == b"second"

        # Certificate pinning check: imposter using same deviceId but different key MUST be rejected
        mock.close()
        imposter_dir = tmp / "imposter"
        imposter_dir.mkdir(exist_ok=True)
        imposter = MockKdeConnectPeer(imposter_dir, mock_id, "Imposter", a.cert_path)
        rejected = False
        try:
            imposter.connect("127.0.0.1", 1722)
            # Even if TCP/TLS handshake succeeds before post-handshake pin check, socket closes immediately
            imposter.send_packet("kdeconnect.ping", {"message": "ImposterPing"})
            time.sleep(0.3)
        except Exception:
            rejected = True
        assert rejected or not any("ImposterPing" in t.get("body", "") for t in a.ipc.get_toasts())
        imposter.close()
    finally:
        mock.close()
        a.close()


def test_notifications_with_ztnotifyd_and_dbus(tmp: Path):
    print("[3/5] Testing selected-app notification forwarding + close sync + anti-loop with real dbus-daemon & ztnotifyd...")
    assert ZTNOTIFYD.exists(), "ztnotifyd binary missing"

    rt_dir = tmp / "rt"
    rt_dir.mkdir(parents=True, exist_ok=True)
    ctl_path = rt_dir / "ztmetro.ctl"
    os.mkfifo(ctl_path, 0o600)
    # Keep a read+write handle open on FIFO so ztnotifyd writes never get ENXIO
    ctl_rd = os.open(ctl_path, os.O_RDONLY | os.O_NONBLOCK)
    ctl_wr_keep = os.open(ctl_path, os.O_WRONLY | os.O_NONBLOCK)

    dbus_proc = subprocess.Popen(
        ["dbus-daemon", "--session", "--nofork", "--nopidfile", "--address=unix:tmpdir=" + str(tmp), "--print-address"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    bus_addr = dbus_proc.stdout.readline().strip()
    assert bus_addr.startswith("unix:"), f"Bad dbus address: {bus_addr}"

    env = os.environ.copy()
    env["DBUS_SESSION_BUS_ADDRESS"] = bus_addr
    env["XDG_RUNTIME_DIR"] = str(rt_dir)

    notifyd_proc = subprocess.Popen([str(ZTNOTIFYD)], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    # Wait until org.freedesktop.Notifications appears on the private session bus
    bus = dbus.bus.BusConnection(bus_addr)
    wait_until(
        lambda: bus.name_has_owner("org.freedesktop.Notifications"),
        timeout=5.0,
        msg="ztnotifyd failed to claim org.freedesktop.Notifications",
    )

    a = DaemonProc(tmp, "PhoneNotif", 1724, no_dbus=False, env=env)
    mock_id = "mocknotif0123456789abcdef0123456"
    mock = MockKdeConnectPeer(tmp, mock_id, "NotifLaptop", a.cert_path)
    try:
        mock.connect("127.0.0.1", 1724)
        wait_until(lambda: (a.ipc.find_device(mock_id) or {}).get("reachable"), timeout=5.0)
        mock.send_packet("kdeconnect.pair", {"pair": True, "timestamp": int(time.time())})
        wait_until(lambda: (a.ipc.find_device(mock_id) or {}).get("pair_state") == "requested_by_peer")
        a.ipc.send({"cmd": "accept_pair", "device_id": mock_id})
        wait_until(lambda: (a.ipc.find_device(mock_id) or {}).get("paired"))
        mock.clear_packets()

        notif_iface = dbus.Interface(
            bus.get_object("org.freedesktop.Notifications", "/org/freedesktop/Notifications"),
            "org.freedesktop.Notifications",
        )

        # 1. Notification from unselected app ("Slack") must NOT be forwarded, but must appear in notify_apps
        notif_iface.Notify("Slack", 0, "", "Secret Msg", "Unselected body", [], {"desktop-entry": "slack"}, -1)
        wait_until(
            lambda: any(x["id"] == "slack" for x in a.ipc.get_state().get("notify_apps", [])),
            timeout=5.0,
            msg="Slack did not appear in notify_apps list",
        )
        time.sleep(0.3)
        assert len(mock.get_packets("kdeconnect.notification")) == 0, "Unselected app notification was forwarded!"

        # 2. Enable "slack" and send notification -> MUST be forwarded
        a.ipc.send({"cmd": "set_notify_app", "app": "slack", "enabled": True})
        wait_until(
            lambda: any(x["id"] == "slack" and x["enabled"] for x in a.ipc.get_state().get("notify_apps", [])),
            timeout=5.0,
        )
        nid = int(notif_iface.Notify("Slack", 0, "", "Build Green", "All tests pass", [], {"desktop-entry": "slack"}, -1))
        wait_until(lambda: len(mock.get_packets("kdeconnect.notification")) >= 1, timeout=5.0)
        pkt = mock.get_packets("kdeconnect.notification")[-1]
        assert pkt["body"]["appName"] == "Slack"
        assert pkt["body"]["title"] == "Build Green"
        assert pkt["body"]["text"] == "All tests pass"
        remote_nid = pkt["body"]["id"]

        # 3. Dismiss notification -> isCancel: true forwarded
        mock.clear_packets()
        notif_iface.CloseNotification(dbus.UInt32(nid))
        wait_until(
            lambda: any(p["body"].get("isCancel") is True and p["body"].get("id") == remote_nid
                        for p in mock.get_packets("kdeconnect.notification")),
            timeout=5.0,
            msg="Notification dismissal was not forwarded",
        )

        # 4. Incoming laptop notification -> displayed on ztmetro.ctl via ztnotifyd AND NOT echoed back!
        mock.clear_packets()
        mock.send_packet("kdeconnect.notification", {
            "id": "laptop-mail-1",
            "appName": "Thunderbird",
            "title": "New Email",
            "text": "Meeting at 3pm",
            "ticker": "New Email: Meeting at 3pm",
        })

        def read_ctl():
            try:
                return os.read(ctl_rd, 65536).decode("utf-8", errors="replace")
            except BlockingIOError:
                return ""

        ctl_log = ""

        def got_thunderbird():
            nonlocal ctl_log
            ctl_log += read_ctl()
            return "Thunderbird" in ctl_log and "New Email" in ctl_log

        wait_until(got_thunderbird, timeout=5.0, msg=f"Incoming laptop notification did not reach ztmetro.ctl: {ctl_log!r}")
        time.sleep(0.3)
        assert len(mock.get_packets("kdeconnect.notification")) == 0, "Echo loop detected on incoming notification!"
    finally:
        mock.close()
        a.close()
        notifyd_proc.terminate()
        notifyd_proc.wait(timeout=3.0)
        dbus_proc.terminate()
        dbus_proc.wait(timeout=3.0)
        os.close(ctl_rd)
        os.close(ctl_wr_keep)


def test_headless_ui_render(tmp: Path):
    print("[4/5] Testing headless ZrnMetroCore PNG rendering for all 6 UI pages...")
    pages = ["devices", "media", "notifications", "device", "files", "add_host"]
    for p in pages:
        out = tmp / f"ui_{p}.png"
        res = subprocess.run([str(ZTCONNECT), "--render-png", p, str(out)], capture_output=True, text=True)
        assert res.returncode == 0, f"--render-png {p} failed: {res.stderr}"
        data = out.read_bytes()
        assert data.startswith(b"\x89PNG\r\n\x1a\n") and len(data) > 5000, f"Invalid PNG for {p}"


def main():
    print("[0/5] Running ztConnect verification suite...")
    with tempfile.TemporaryDirectory(prefix="ztconnect-test-") as td:
        tmp = Path(td)
        test_pairing_persistence_and_file_transfer(tmp)
        test_security_battery_mpris_and_file_sanitization(tmp)
        test_notifications_with_ztnotifyd_and_dbus(tmp)
        test_headless_ui_render(tmp)
    print("[5/5] ALL TESTS PASSED!")


if __name__ == "__main__":
    main()
