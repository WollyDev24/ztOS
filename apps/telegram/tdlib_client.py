# SPDX-License-Identifier: GPL-2.0-or-later
"""TDLib ctypes binding and background worker thread for ztOS Telegram.

Supports both modern TDLib 1.8+ global client API (td_create_client_id /
td_send / td_receive / td_execute) and legacy client API (td_json_client_*),
running the receive loop on a dedicated worker thread so UI stays at 60fps.
"""
from __future__ import annotations

import base64
import ctypes
import ctypes.util
import json
import os
import secrets
import stat
import threading
import time
import uuid
from collections import deque
from typing import Any, Callable, Dict, List, Optional, Tuple

from PySide6.QtCore import QObject, Qt, QTimer, Signal

import ztos

USER_CONFIG_PATH = os.path.expanduser("~/.config/ztos/telegram.json")


def app_data_root() -> str:
    app_id = ztos.manifest().get("id", "com.zerone.telegram")
    path = os.path.expanduser(f"~/.local/share/ztos/data/{app_id}")
    os.makedirs(path, exist_ok=True)
    return path


def tdlib_dirs(data_root: Optional[str] = None) -> Tuple[str, str]:
    root = data_root or app_data_root()
    db_dir = os.path.join(root, "tdlib", "db")
    files_dir = os.path.join(root, "tdlib", "files")
    os.makedirs(db_dir, exist_ok=True)
    os.makedirs(files_dir, exist_ok=True)
    return db_dir, files_dir


def load_or_create_db_key(data_root: Optional[str] = None) -> str:
    """Return a persistent base64-encoded 32-byte key for TDLib local DB encryption."""
    root = data_root or app_data_root()
    key_path = os.path.join(root, ".dbkey")
    try:
        if os.path.isfile(key_path):
            with open(key_path, "r", encoding="utf-8") as f:
                val = f.read().strip()
                if val:
                    return val
    except OSError:
        pass

    key_b64 = base64.b64encode(secrets.token_bytes(32)).decode("ascii")
    tmp = key_path + ".tmp"
    try:
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(key_b64 + "\n")
        os.chmod(tmp, 0o600)
        os.replace(tmp, key_path)
    except OSError:
        pass
    return key_b64


def _read_json_file(path: str) -> dict:
    try:
        if os.path.isfile(path):
            with open(path, "r", encoding="utf-8") as f:
                data = json.load(f)
                return data if isinstance(data, dict) else {}
    except Exception:
        pass
    return {}


def _read_bundled_credentials() -> dict:
    """Load optional build-time credentials bundled inside the app archive."""
    try:
        raw = ztos.resource("credentials.json")
        data = json.loads(raw.decode("utf-8"))
        return data if isinstance(data, dict) else {}
    except Exception:
        return {}


def load_api_credentials(store: Optional[ztos.Store] = None) -> Tuple[int, str, str]:
    """Load (api_id, api_hash, tdjson_path_hint) from env, config files, store, or bundle."""
    api_id = 0
    api_hash = ""
    tdjson_hint = os.environ.get("ZTOS_TDJSON_PATH", "").strip() or os.environ.get("TDJSON_PATH", "").strip()

    # 1. Environment variables (build-time or launch-time)
    for id_var, hash_var in (
        ("TELEGRAM_API_ID", "TELEGRAM_API_HASH"),
        ("ZTOS_TELEGRAM_API_ID", "ZTOS_TELEGRAM_API_HASH"),
    ):
        raw_id = os.environ.get(id_var, "").strip()
        raw_hash = os.environ.get(hash_var, "").strip()
        if raw_id and raw_hash:
            try:
                api_id = int(raw_id)
                api_hash = raw_hash
                if api_id > 0:
                    return api_id, api_hash, tdjson_hint
            except ValueError:
                pass

    # 2. Local config files (never shipped in repo)
    app_dir = os.path.dirname(os.path.abspath(__file__))
    candidates = [
        USER_CONFIG_PATH,
        os.path.join(app_data_root(), "config.json"),
        os.path.join(app_dir, "config.json"),
    ]
    for cfg_path in candidates:
        data = _read_json_file(cfg_path)
        if not tdjson_hint and isinstance(data.get("tdjson_path"), str):
            tdjson_hint = data["tdjson_path"].strip()
        try:
            cid = int(data.get("api_id") or 0)
        except (TypeError, ValueError):
            cid = 0
        chash = str(data.get("api_hash") or "").strip()
        if cid > 0 and chash:
            return cid, chash, tdjson_hint

    # 3. User-configured values persisted in app store
    if store is not None:
        try:
            sid = int(store.get("api_id") or 0)
        except (TypeError, ValueError):
            sid = 0
        shash = str(store.get("api_hash") or "").strip()
        if sid > 0 and shash:
            return sid, shash, tdjson_hint

    # 4. Build-time bundled credentials (gitignored apps/telegram/credentials.json)
    bundled = _read_bundled_credentials()
    if not tdjson_hint and isinstance(bundled.get("tdjson_path"), str):
        tdjson_hint = bundled["tdjson_path"].strip()
    try:
        bid = int(bundled.get("api_id") or 0)
    except (TypeError, ValueError):
        bid = 0
    bhash = str(bundled.get("api_hash") or "").strip()
    if bid > 0 and bhash:
        return bid, bhash, tdjson_hint

    return 0, "", tdjson_hint


def save_api_credentials(api_id: int, api_hash: str, path: str = USER_CONFIG_PATH) -> None:
    """Persist user-supplied Telegram API credentials locally with 0600 permissions."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    existing = _read_json_file(path)
    existing["api_id"] = int(api_id)
    existing["api_hash"] = str(api_hash).strip()
    tmp = path + ".tmp"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        json.dump(existing, f, indent=2)
        f.write("\n")
    os.chmod(tmp, stat.S_IRUSR | stat.S_IWUSR)
    os.replace(tmp, path)


def find_tdjson_library(hint: str = "") -> Optional[str]:
    """Locate libtdjson shared library across bundle, standard Linux & ztOS paths."""
    candidates = []
    for env_key in ("ZTOS_TDJSON_PATH", "TDJSON_PATH"):
        val = os.environ.get(env_key, "").strip()
        if val:
            candidates.append(val)
    if hint:
        candidates.append(hint)

    app_bin = os.environ.get("ZTOS_APP_BINARY", "").strip()
    if app_bin:
        candidates.append(os.path.join(os.path.dirname(os.path.realpath(app_bin)), "libtdjson.so"))
    app_root = os.environ.get("ZTOS_APP_ROOT", "").split("!", 1)[0].strip()
    if app_root:
        candidates.append(os.path.join(os.path.dirname(os.path.realpath(app_root)), "libtdjson.so"))

    found = ctypes.util.find_library("tdjson")
    if found:
        candidates.append(found)

    candidates.extend([
        "/usr/lib/libtdjson.so",
        "/usr/lib/libtdjson.so.1.8",
        "/usr/local/lib/libtdjson.so",
        "/usr/local/lib/libtdjson.so.1.8",
        "/usr/lib/aarch64-linux-gnu/libtdjson.so",
        "/usr/lib/x86_64-linux-gnu/libtdjson.so",
        os.path.expanduser("~/.local/lib/libtdjson.so"),
        "libtdjson.so",
        "libtdjson.so.1.8",
    ])

    for cand in candidates:
        if not cand:
            continue
        if os.path.sep in cand and not os.path.exists(cand):
            continue
        try:
            ctypes.CDLL(cand)
            return cand
        except OSError:
            continue
    return None


class TdJsonBinding:
    """Thin ctypes wrapper supporting modern (1.8+) and legacy libtdjson ABIs."""

    def __init__(self, lib_or_path):
        if isinstance(lib_or_path, str):
            self._lib = ctypes.CDLL(lib_or_path)
        else:
            self._lib = lib_or_path

        self._modern = hasattr(self._lib, "td_create_client_id") and hasattr(self._lib, "td_receive")
        if self._modern:
            self._lib.td_create_client_id.restype = ctypes.c_int
            self._lib.td_create_client_id.argtypes = []

            self._lib.td_send.restype = None
            self._lib.td_send.argtypes = [ctypes.c_int, ctypes.c_char_p]

            self._lib.td_receive.restype = ctypes.c_char_p
            self._lib.td_receive.argtypes = [ctypes.c_double]

            self._lib.td_execute.restype = ctypes.c_char_p
            self._lib.td_execute.argtypes = [ctypes.c_char_p]

            self.client_id = int(self._lib.td_create_client_id())
        else:
            self._lib.td_json_client_create.restype = ctypes.c_void_p
            self._lib.td_json_client_create.argtypes = []

            self._lib.td_json_client_send.restype = None
            self._lib.td_json_client_send.argtypes = [ctypes.c_void_p, ctypes.c_char_p]

            self._lib.td_json_client_receive.restype = ctypes.c_char_p
            self._lib.td_json_client_receive.argtypes = [ctypes.c_void_p, ctypes.c_double]

            self._lib.td_json_client_execute.restype = ctypes.c_char_p
            self._lib.td_json_client_execute.argtypes = [ctypes.c_void_p, ctypes.c_char_p]

            self._lib.td_json_client_destroy.restype = None
            self._lib.td_json_client_destroy.argtypes = [ctypes.c_void_p]

            self.client = ctypes.c_void_p(self._lib.td_json_client_create())
            self.client_id = 1

        # Keep TDLib log noise minimal on mobile flash
        self.execute({"@type": "setLogVerbosityLevel", "new_verbosity_level": 1})

    def send(self, query: Dict[str, Any]) -> None:
        raw = json.dumps(query, separators=(",", ":")).encode("utf-8")
        if self._modern:
            self._lib.td_send(self.client_id, raw)
        else:
            self._lib.td_json_client_send(self.client, raw)

    def receive(self, timeout: float = 1.0) -> Optional[Dict[str, Any]]:
        if self._modern:
            res = self._lib.td_receive(ctypes.c_double(timeout))
        else:
            res = self._lib.td_json_client_receive(self.client, ctypes.c_double(timeout))
        if not res:
            return None
        try:
            return json.loads(res.decode("utf-8"))
        except Exception:
            return None

    def execute(self, query: Dict[str, Any]) -> Optional[Dict[str, Any]]:
        raw = json.dumps(query, separators=(",", ":")).encode("utf-8")
        if self._modern:
            res = self._lib.td_execute(raw)
        else:
            res = self._lib.td_json_client_execute(self.client, raw)
        if not res:
            return None
        try:
            return json.loads(res.decode("utf-8"))
        except Exception:
            return None

    def destroy(self) -> None:
        if not self._modern and getattr(self, "client", None):
            try:
                self._lib.td_json_client_destroy(self.client)
            except Exception:
                pass
            self.client = None


class TdlibWorker(QObject):
    """Owns the TDLib client and dispatches updates/responses in time-budgeted batches."""

    events_batch_received = Signal(list)
    update_received = Signal(dict)
    response_received = Signal(str, dict)
    worker_error = Signal(str)
    _wakeup = Signal()

    _DRAIN_MAX_EVENTS = 64
    _DRAIN_BUDGET_S = 0.008

    def __init__(
        self,
        data_root: Optional[str] = None,
        binding_factory: Optional[Callable[[], TdJsonBinding]] = None,
        parent: Optional[QObject] = None,
    ):
        super().__init__(parent)
        self.data_root = data_root or app_data_root()
        self.db_dir, self.files_dir = tdlib_dirs(self.data_root)
        self._binding_factory = binding_factory
        self._binding: Optional[TdJsonBinding] = None
        self._running = False
        self._thread: Optional[threading.Thread] = None
        self._send_lock = threading.Lock()
        self._cb_lock = threading.Lock()
        self._callbacks: Dict[str, Callable[[Dict[str, Any]], None]] = {}
        self._pending_lock = threading.Lock()
        self._pending: deque = deque()
        self._wakeup_pending = False
        self._drain_timer = QTimer(self)
        self._drain_timer.setSingleShot(True)
        self._drain_timer.setInterval(8)
        self._drain_timer.timeout.connect(self._drain_pending)
        self._wakeup.connect(self._drain_pending, Qt.QueuedConnection)
        self.response_received.connect(self._dispatch_callback)

    @property
    def is_running(self) -> bool:
        return self._running and self._binding is not None

    def start(self, tdjson_hint: str = "") -> bool:
        if self._running:
            return True
        try:
            if self._binding_factory is not None:
                self._binding = self._binding_factory()
            else:
                lib_path = find_tdjson_library(tdjson_hint)
                if not lib_path:
                    self.worker_error.emit("libtdjson.so not found on this system")
                    return False
                self._binding = TdJsonBinding(lib_path)
        except Exception as e:
            self.worker_error.emit(f"Failed to initialize TDLib: {e}")
            self._binding = None
            return False

        self._running = True
        self._thread = threading.Thread(target=self._loop, name="tdlib-recv", daemon=True)
        self._thread.start()
        return True

    def stop(self) -> None:
        if not self._running and self._binding is None:
            return
        self._running = False
        self._drain_timer.stop()
        binding = self._binding
        if binding is not None:
            try:
                with self._send_lock:
                    binding.send({"@type": "close"})
            except Exception:
                pass
        if self._thread is not None and self._thread.is_alive():
            self._thread.join(timeout=1.5)
        self._thread = None
        if binding is not None:
            binding.destroy()
        self._binding = None
        with self._pending_lock:
            self._pending.clear()
            self._wakeup_pending = False
        with self._cb_lock:
            self._callbacks.clear()

    def send(
        self,
        request: Dict[str, Any],
        callback: Optional[Callable[[Dict[str, Any]], None]] = None,
    ) -> str:
        req = dict(request)
        req_id = str(req.get("@extra") or uuid.uuid4().hex)
        req["@extra"] = req_id
        if callback is not None:
            with self._cb_lock:
                self._callbacks[req_id] = callback

        binding = self._binding
        if binding is None:
            if callback is not None:
                with self._cb_lock:
                    self._callbacks.pop(req_id, None)
            return req_id

        with self._send_lock:
            binding.send(req)
        return req_id

    def db_encryption_key(self) -> str:
        return load_or_create_db_key(self.data_root)

    def _dispatch_callback(self, req_id: str, event: dict) -> None:
        with self._cb_lock:
            cb = self._callbacks.pop(req_id, None)
        if cb is not None:
            cb(event)

    def _drain_pending(self) -> None:
        deadline = time.monotonic() + self._DRAIN_BUDGET_S
        batch: List[Dict[str, Any]] = []
        has_more = False
        with self._pending_lock:
            self._wakeup_pending = False
            while self._pending and len(batch) < self._DRAIN_MAX_EVENTS:
                batch.append(self._pending.popleft())
                if time.monotonic() >= deadline:
                    break
            has_more = bool(self._pending)

        if batch:
            updates: List[Dict[str, Any]] = []
            for event in batch:
                extra = event.get("@extra")
                if extra is not None:
                    self._dispatch_callback(str(extra), event)
                else:
                    updates.append(event)
            if updates:
                self.events_batch_received.emit(updates)

        if has_more and self._running:
            self._drain_timer.start()

    def _loop(self) -> None:
        while self._running and self._binding is not None:
            try:
                event = self._binding.receive(0.5)
            except Exception as e:
                if self._running:
                    self.worker_error.emit(f"TDLib receive error: {e}")
                break
            if not event:
                continue
            should_wake = False
            with self._pending_lock:
                self._pending.append(event)
                if not self._wakeup_pending:
                    self._wakeup_pending = True
                    should_wake = True
            if should_wake:
                self._wakeup.emit()
