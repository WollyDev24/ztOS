# SPDX-License-Identifier: GPL-2.0-or-later
"""Two-tier LRU + disk cache and background media fetcher for ztOS Discord.

All HTTP downloads, disk reads/writes, and QImage decoding execute strictly off
the UI thread so scrolling stays at 60fps on ARM mobile hardware.
"""
from __future__ import annotations

import hashlib
import os
import shutil
import ssl
import threading
import urllib.parse
import urllib.request
from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor
from typing import Optional, Set

from PySide6.QtCore import QObject, Qt, Signal
from PySide6.QtGui import QImage

import ztos

USER_AGENT = "ztOS-Discord/1.0 (+https://ztos.zerone)"


def cache_root() -> str:
    app_id = ztos.manifest().get("id", "com.zerone.discord")
    path = os.path.expanduser(f"~/.local/share/ztos/data/{app_id}/cache")
    os.makedirs(path, exist_ok=True)
    return path


def cdn_resize_url(url: str, max_w: int, max_h: int = 0) -> str:
    """Append Discord CDN width/height resize parameters when applicable."""
    if not url:
        return url
    parsed = urllib.parse.urlparse(url)
    host = (parsed.hostname or "").lower()
    if not any(h in host for h in ("discordapp.net", "discordapp.com", "discord.com")):
        return url
    qs = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)
    qs["width"] = [str(max(16, int(max_w)))]
    if max_h > 0:
        qs["height"] = [str(max(16, int(max_h)))]
    new_query = urllib.parse.urlencode(qs, doseq=True)
    return urllib.parse.urlunparse(parsed._replace(query=new_query))


class LRUMemoryCache:
    """Thread-safe bounded in-memory LRU cache keyed by string."""

    def __init__(self, max_bytes: int = 10 * 1024 * 1024, max_items: int = 120):
        self._lock = threading.Lock()
        self._data: OrderedDict[str, tuple[QImage, int]] = OrderedDict()
        self._bytes = 0
        self._max_bytes = max_bytes
        self._max_items = max_items

    def get(self, key: str) -> Optional[QImage]:
        with self._lock:
            entry = self._data.get(key)
            if entry is None:
                return None
            self._data.move_to_end(key)
            return entry[0]

    def put(self, key: str, img: QImage):
        size = img.sizeInBytes() if not img.isNull() else 0
        if size <= 0 or size > self._max_bytes // 2:
            return
        with self._lock:
            old = self._data.pop(key, None)
            if old is not None:
                self._bytes -= old[1]
            self._data[key] = (img, size)
            self._bytes += size
            while (self._bytes > self._max_bytes or len(self._data) > self._max_items) and self._data:
                _, (_, dropped) = self._data.popitem(last=False)
                self._bytes -= dropped

    def clear(self):
        with self._lock:
            self._data.clear()
            self._bytes = 0


class MediaCache(QObject):
    """Two-tier LRU + disk cache with background thread-pool image/file fetching."""

    image_ready = Signal(str, QImage)
    file_ready = Signal(str, str)
    fetch_failed = Signal(str, str)

    def __init__(self, max_workers: int = 4, parent: Optional[QObject] = None):
        super().__init__(parent)
        self.root = cache_root()
        self.mem = LRUMemoryCache()
        self._pool = ThreadPoolExecutor(max_workers=max_workers, thread_name_prefix="discord-media")
        self._inflight_lock = threading.Lock()
        self._inflight: Set[str] = set()
        self._ssl_ctx = ssl.create_default_context()

    def _disk_path(self, key: str, ext: str = ".bin") -> str:
        digest = hashlib.sha256(key.encode("utf-8")).hexdigest()
        sub = os.path.join(self.root, digest[:2])
        os.makedirs(sub, exist_ok=True)
        return os.path.join(sub, digest + ext)

    def get_image_sync(self, url: str) -> Optional[QImage]:
        """Fast memory-only check (safe to call from paintEvent)."""
        return self.mem.get(url)

    def request_image(self, url: str, target_w: int = 0, target_h: int = 0) -> Optional[QImage]:
        """Return cached QImage immediately if in RAM, else fetch & decode off-thread."""
        if not url:
            return None
        cached = self.mem.get(url)
        if cached is not None:
            return cached
        with self._inflight_lock:
            if url in self._inflight:
                return None
            self._inflight.add(url)
        self._pool.submit(self._load_image_worker, url, target_w, target_h)
        return None

    def request_file(self, url: str, ext: str = ".bin") -> Optional[str]:
        """Return local disk path if already cached, else download off-thread."""
        if not url:
            return None
        path = self._disk_path(url, ext)
        if os.path.isfile(path) and os.path.getsize(path) > 0:
            return path
        with self._inflight_lock:
            if url in self._inflight:
                return None
            self._inflight.add(url)
        self._pool.submit(self._download_file_worker, url, path)
        return None

    def _download_bytes(self, url: str, timeout: float = 12.0) -> bytes:
        req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
        with urllib.request.urlopen(req, timeout=timeout, context=self._ssl_ctx) as resp:
            return resp.read(25 * 1024 * 1024)  # 25 MB safety cap

    def _load_image_worker(self, url: str, target_w: int, target_h: int):
        try:
            path = self._disk_path(url, ".img")
            if os.path.isfile(path) and os.path.getsize(path) > 0:
                with open(path, "rb") as f:
                    raw = f.read()
            else:
                fetch_url = cdn_resize_url(url, target_w, target_h) if target_w > 0 else url
                raw = self._download_bytes(fetch_url)
                tmp = path + ".tmp"
                with open(tmp, "wb") as f:
                    f.write(raw)
                os.replace(tmp, path)

            img = QImage()
            if not img.loadFromData(raw):
                self.fetch_failed.emit(url, "decode failed")
                return
            if target_w > 0 and img.width() > target_w:
                img = img.scaledToWidth(target_w, Qt.SmoothTransformation)
            if target_h > 0 and img.height() > target_h:
                img = img.scaledToHeight(target_h, Qt.SmoothTransformation)
            self.mem.put(url, img)
            self.image_ready.emit(url, img)
        except Exception as e:
            self.fetch_failed.emit(url, str(e))
        finally:
            with self._inflight_lock:
                self._inflight.discard(url)

    def _download_file_worker(self, url: str, path: str):
        try:
            raw = self._download_bytes(url, timeout=25.0)
            tmp = path + ".tmp"
            with open(tmp, "wb") as f:
                f.write(raw)
            os.replace(tmp, path)
            self.file_ready.emit(url, path)
        except Exception as e:
            self.fetch_failed.emit(url, str(e))
        finally:
            with self._inflight_lock:
                self._inflight.discard(url)

    def cache_size_bytes(self) -> int:
        total = 0
        for dirpath, _dirs, files in os.walk(self.root):
            for name in files:
                try:
                    total += os.path.getsize(os.path.join(dirpath, name))
                except OSError:
                    pass
        return total

    def clear_all(self) -> int:
        freed = self.cache_size_bytes()
        self.mem.clear()
        try:
            shutil.rmtree(self.root, ignore_errors=True)
            os.makedirs(self.root, exist_ok=True)
        except OSError:
            pass
        return freed

    def shutdown(self):
        self._pool.shutdown(wait=False, cancel_futures=True)
