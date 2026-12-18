# SPDX-License-Identifier: GPL-2.0-or-later
"""Bounded in-memory LRU image cache and TDLib file download manager.

All disk reads and QImage decodes run on a small background thread pool so
scrolling stays smooth on mobile ARM hardware.
"""
from __future__ import annotations

import base64
import os
import shutil
import threading
from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor
from typing import Dict, Optional, Set, Tuple

from PySide6.QtCore import QObject, Qt, Signal
from PySide6.QtGui import QImage

from tdlib_client import TdlibWorker, tdlib_dirs


class LRUMemoryCache:
    """Thread-safe bounded in-memory LRU cache of decoded QImages."""

    def __init__(self, max_bytes: int = 10 * 1024 * 1024, max_items: int = 150):
        self._lock = threading.Lock()
        self._data: OrderedDict[str, Tuple[QImage, int]] = OrderedDict()
        self._bytes = 0
        self._max_bytes = max_bytes
        self._max_items = max_items

    @property
    def current_bytes(self) -> int:
        with self._lock:
            return self._bytes

    def __len__(self) -> int:
        with self._lock:
            return len(self._data)

    def get(self, key: str) -> Optional[QImage]:
        with self._lock:
            entry = self._data.get(key)
            if entry is None:
                return None
            self._data.move_to_end(key)
            return entry[0]

    def put(self, key: str, img: QImage) -> None:
        size = img.sizeInBytes() if (img is not None and not img.isNull()) else 0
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

    def clear(self) -> None:
        with self._lock:
            self._data.clear()
            self._bytes = 0


class TelegramMediaManager(QObject):
    """Coordinates TDLib file downloads with off-thread QImage decoding & LRU caching."""

    image_ready = Signal(str, QImage)    # (cache_key, image)
    file_ready = Signal(int, str)        # (file_id, local_path)
    file_progress_changed = Signal(int)  # (file_id)

    def __init__(
        self,
        tdlib: Optional[TdlibWorker] = None,
        files_dir: Optional[str] = None,
        max_workers: int = 2,
        parent: Optional[QObject] = None,
    ):
        super().__init__(parent)
        self.tdlib = tdlib
        if files_dir:
            self.files_dir = files_dir
            os.makedirs(self.files_dir, exist_ok=True)
        elif tdlib is not None:
            self.files_dir = tdlib.files_dir
        else:
            _, self.files_dir = tdlib_dirs()

        self.mem = LRUMemoryCache()
        self._pool = ThreadPoolExecutor(max_workers=max_workers, thread_name_prefix="tg-media")
        self._lock = threading.Lock()
        self._inflight_decode: Set[str] = set()
        self._downloading: Set[int] = set()
        self._files: Dict[int, dict] = {}
        self._pending_image_targets: Dict[int, Tuple[int, int]] = {}

    def set_tdlib(self, tdlib: Optional[TdlibWorker]) -> None:
        self.tdlib = tdlib
        if tdlib is not None:
            self.files_dir = tdlib.files_dir

    def get_image_sync(self, key: str) -> Optional[QImage]:
        return self.mem.get(key) if key else None

    def put_demo_image(self, key: str, img: QImage) -> None:
        if key and img is not None and not img.isNull():
            self.mem.put(key, img)

    def decode_minithumbnail(self, key: str, b64_or_bytes) -> Optional[QImage]:
        """Decode TDLib JPEG minithumbnail into LRU cache for instant placeholder painting."""
        if not key or not b64_or_bytes:
            return None
        cache_key = f"mini:{key}"
        cached = self.mem.get(cache_key)
        if cached is not None:
            return cached
        try:
            raw = base64.b64decode(b64_or_bytes) if isinstance(b64_or_bytes, str) else bytes(b64_or_bytes)
            img = QImage()
            if img.loadFromData(raw):
                self.mem.put(cache_key, img)
                return img
        except Exception:
            pass
        return None

    def _latest_file(self, file_obj: Optional[dict]) -> Optional[dict]:
        if not isinstance(file_obj, dict):
            return None
        fid = int(file_obj.get("id") or 0)
        if fid <= 0:
            return None
        with self._lock:
            stored = self._files.get(fid)
            if stored is None:
                self._files[fid] = dict(file_obj)
                return file_obj
            # Prefer whichever has more recent local info
            loc_new = file_obj.get("local") or {}
            loc_old = stored.get("local") or {}
            if loc_new.get("is_downloading_completed") or not loc_old.get("path"):
                merged = dict(stored)
                merged.update(file_obj)
                self._files[fid] = merged
                return merged
            return stored

    def file_progress(self, file_id: int) -> Tuple[int, int, bool]:
        with self._lock:
            f = self._files.get(int(file_id))
        if not f:
            return 0, 0, False
        loc = f.get("local") or {}
        expected = int(f.get("expected_size") or f.get("size") or 0)
        downloaded = int(loc.get("downloaded_size") or 0)
        done = bool(loc.get("is_downloading_completed") and loc.get("path"))
        return downloaded, expected, done

    def local_path_for(self, file_obj: Optional[dict]) -> str:
        f = self._latest_file(file_obj)
        if not f:
            return ""
        loc = f.get("local") or {}
        path = str(loc.get("path") or "")
        if loc.get("is_downloading_completed") and path and os.path.isfile(path):
            return path
        return ""

    def request_file_image(
        self,
        file_obj: Optional[dict],
        target_w: int = 0,
        target_h: int = 0,
        auto_download: bool = True,
        priority: int = 16,
    ) -> Optional[QImage]:
        """Return cached QImage or schedule off-thread decode / TDLib download."""
        f = self._latest_file(file_obj)
        if not f:
            return None
        fid = int(f.get("id") or 0)
        if fid <= 0:
            return None
        key = f"file:{fid}"
        cached = self.mem.get(key)
        if cached is not None:
            return cached

        loc = f.get("local") or {}
        path = str(loc.get("path") or "")
        if loc.get("is_downloading_completed") and path and os.path.isfile(path):
            self._schedule_decode(key, path, target_w, target_h)
            return None

        if auto_download:
            with self._lock:
                self._pending_image_targets[fid] = (target_w, target_h)
            self.request_file_download(f, priority=priority)
        return None

    def request_local_image(self, path: str, target_w: int = 0, target_h: int = 0) -> Optional[QImage]:
        """Decode an arbitrary local image file off-thread into the LRU cache."""
        if not path or not os.path.isfile(path):
            return None
        key = f"path:{path}"
        cached = self.mem.get(key)
        if cached is not None:
            return cached
        self._schedule_decode(key, path, target_w, target_h)
        return None

    def request_file_download(self, file_obj: Optional[dict], priority: int = 16) -> Optional[str]:
        """Return local path if already downloaded, else request download via TDLib."""
        f = self._latest_file(file_obj)
        if not f:
            return None
        fid = int(f.get("id") or 0)
        if fid <= 0:
            return None
        loc = f.get("local") or {}
        path = str(loc.get("path") or "")
        if loc.get("is_downloading_completed") and path and os.path.isfile(path):
            return path

        with self._lock:
            if fid in self._downloading:
                return None
            self._downloading.add(fid)

        if self.tdlib is not None and self.tdlib.is_running:
            self.tdlib.send({
                "@type": "downloadFile",
                "file_id": fid,
                "priority": max(1, min(32, int(priority))),
                "offset": 0,
                "limit": 0,
                "synchronous": False,
            })
        return None

    def on_update_file(self, file_obj: dict) -> None:
        if not isinstance(file_obj, dict):
            return
        fid = int(file_obj.get("id") or 0)
        if fid <= 0:
            return
        with self._lock:
            self._files[fid] = dict(file_obj)
            loc = file_obj.get("local") or {}
            path = str(loc.get("path") or "")
            completed = bool(loc.get("is_downloading_completed") and path and os.path.isfile(path))
            if completed or not loc.get("is_downloading_active"):
                self._downloading.discard(fid)
            pending_target = self._pending_image_targets.pop(fid, None) if completed else None

        self.file_progress_changed.emit(fid)
        if completed:
            self.file_ready.emit(fid, path)
            if pending_target is not None:
                self._schedule_decode(f"file:{fid}", path, pending_target[0], pending_target[1])

    def _schedule_decode(self, key: str, path: str, target_w: int, target_h: int) -> None:
        with self._lock:
            if key in self._inflight_decode:
                return
            self._inflight_decode.add(key)
        self._pool.submit(self._decode_worker, key, path, target_w, target_h)

    def _decode_worker(self, key: str, path: str, target_w: int, target_h: int) -> None:
        try:
            img = QImage(path)
            if img.isNull():
                return
            if target_w > 0 and img.width() > target_w:
                img = img.scaledToWidth(target_w, Qt.SmoothTransformation)
            if target_h > 0 and img.height() > target_h:
                img = img.scaledToHeight(target_h, Qt.SmoothTransformation)
            self.mem.put(key, img)
            self.image_ready.emit(key, img)
        except Exception:
            pass
        finally:
            with self._lock:
                self._inflight_decode.discard(key)

    def cache_size_bytes(self) -> int:
        total = 0
        if not os.path.isdir(self.files_dir):
            return 0
        for dirpath, _dirs, files in os.walk(self.files_dir):
            for name in files:
                try:
                    total += os.path.getsize(os.path.join(dirpath, name))
                except OSError:
                    pass
        return total

    def clear_all(self, tdlib_worker: Optional[TdlibWorker] = None) -> int:
        freed = self.cache_size_bytes()
        self.mem.clear()
        with self._lock:
            self._pending_image_targets.clear()
            self._downloading.clear()
            self._files.clear()

        worker = tdlib_worker or self.tdlib
        if worker is not None and worker.is_running:
            worker.send({
                "@type": "optimizeStorage",
                "size": 0,
                "ttl": 0,
                "count": 0,
                "immunity_delay": 0,
                "file_types": [],
                "chat_ids": [],
                "exclude_chat_ids": [],
                "return_deleted_file_statistics": False,
                "chat_limit": 100,
            })

        # Also clean local cached media directories (preserving tdlib/db)
        if os.path.isdir(self.files_dir):
            for entry in os.listdir(self.files_dir):
                full = os.path.join(self.files_dir, entry)
                try:
                    if os.path.isdir(full):
                        shutil.rmtree(full, ignore_errors=True)
                    else:
                        os.remove(full)
                except OSError:
                    pass
        os.makedirs(self.files_dir, exist_ok=True)
        return freed

    def trim_memory(self) -> None:
        self.mem.clear()

    def shutdown(self) -> None:
        self._pool.shutdown(wait=False, cancel_futures=True)
