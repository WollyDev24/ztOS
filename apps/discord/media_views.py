# SPDX-License-Identifier: GPL-2.0-or-later
"""Image, GIF/GIFV, and Video media pipeline for ztOS Discord.

- Images: resized Discord CDN thumbnails inline + full-screen Metro lightbox
  with pinch/wheel zoom, drag pan, double-tap zoom, and back-button dismissal.
- GIFs: prefers lightweight MP4/WebM streams (proxy_url / video variants) over
  raw GIF frames; auto-loops while visible in viewport and pauses off-screen.
- Videos: sharp 0px Metro preview card with duration/file-size metadata and
  native playback with play/pause, seek bar, and mute toggle.
"""
from __future__ import annotations

import os
import subprocess
from dataclasses import dataclass
from typing import List, Optional

from PySide6.QtCore import QEvent, QPointF, QRectF, Qt, QUrl, Signal
from PySide6.QtGui import QColor, QImage, QMovie, QPainter, QPen
from PySide6.QtWidgets import (
    QHBoxLayout,
    QLabel,
    QPushButton,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

import ztos
from cache import MediaCache
from theme import ThemeManager

try:
    from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
    from PySide6.QtMultimediaWidgets import QVideoWidget
    HAS_MULTIMEDIA = True
except Exception:
    HAS_MULTIMEDIA = False


@dataclass
class MediaItem:
    kind: str               # "image" | "gif" | "video"
    url: str                # full media URL (or MP4/WebM stream for gifv/video)
    thumb_url: str = ""     # static preview image URL
    filename: str = ""
    width: int = 0
    height: int = 0
    size_bytes: int = 0
    duration_s: float = 0.0
    is_mp4_gif: bool = False


def format_bytes(n: int) -> str:
    if n <= 0:
        return ""
    if n < 1024:
        return f"{n} B"
    if n < 1024 * 1024:
        return f"{n / 1024:.1f} KB"
    return f"{n / (1024 * 1024):.1f} MB"


def format_duration(sec: float) -> str:
    if sec <= 0:
        return ""
    s = int(round(sec))
    m, s = divmod(s, 60)
    return f"{m}:{s:02d}"


def extract_media_items(msg: dict) -> List[MediaItem]:
    """Extract normalized image, gif, and video items from a Discord message."""
    items: List[MediaItem] = []

    for att in msg.get("attachments") or []:
        url = att.get("proxy_url") or att.get("url") or ""
        if not url:
            continue
        fname = (att.get("filename") or "").lower()
        ctype = (att.get("content_type") or "").lower()
        w = int(att.get("width") or 0)
        h = int(att.get("height") or 0)
        size = int(att.get("size") or 0)
        dur = float(att.get("duration_secs") or 0.0)

        if ctype.startswith("video/") or fname.endswith((".mp4", ".webm", ".mov")):
            items.append(MediaItem(
                kind="video",
                url=att.get("url") or url,
                thumb_url=att.get("proxy_url") or "",
                filename=att.get("filename") or "video",
                width=w, height=h, size_bytes=size, duration_s=dur,
            ))
        elif ctype == "image/gif" or fname.endswith(".gif"):
            items.append(MediaItem(
                kind="gif",
                url=url,
                thumb_url=url,
                filename=att.get("filename") or "animation.gif",
                width=w, height=h, size_bytes=size, is_mp4_gif=False,
            ))
        elif ctype.startswith("image/") or fname.endswith((".png", ".jpg", ".jpeg", ".webp")):
            items.append(MediaItem(
                kind="image",
                url=att.get("url") or url,
                thumb_url=url,
                filename=att.get("filename") or "image",
                width=w, height=h, size_bytes=size,
            ))

    for emb in msg.get("embeds") or []:
        etype = (emb.get("type") or "").lower()
        vid = emb.get("video") or {}
        img = emb.get("image") or {}
        thumb = emb.get("thumbnail") or {}

        if etype == "gifv" or (vid.get("proxy_url") and ("tenor" in (emb.get("url") or "") or "giphy" in (emb.get("url") or ""))):
            # Prefer lightweight MP4/WebM proxy_url over raw animated GIF
            stream = vid.get("proxy_url") or vid.get("url") or ""
            preview = thumb.get("proxy_url") or thumb.get("url") or img.get("proxy_url") or ""
            if stream:
                items.append(MediaItem(
                    kind="gif",
                    url=stream,
                    thumb_url=preview,
                    filename=emb.get("title") or "GIF",
                    width=int(vid.get("width") or thumb.get("width") or 0),
                    height=int(vid.get("height") or thumb.get("height") or 0),
                    is_mp4_gif=True,
                ))
        elif etype == "video" and (vid.get("proxy_url") or vid.get("url")):
            items.append(MediaItem(
                kind="video",
                url=vid.get("proxy_url") or vid.get("url"),
                thumb_url=thumb.get("proxy_url") or thumb.get("url") or "",
                filename=emb.get("title") or "Video",
                width=int(vid.get("width") or 0),
                height=int(vid.get("height") or 0),
            ))
        elif img.get("proxy_url") or img.get("url"):
            u = img.get("proxy_url") or img.get("url")
            is_gif = ".gif" in u.lower()
            items.append(MediaItem(
                kind="gif" if is_gif else "image",
                url=img.get("url") or u,
                thumb_url=u,
                filename=emb.get("title") or "Image",
                width=int(img.get("width") or 0),
                height=int(img.get("height") or 0),
                is_mp4_gif=False,
            ))

    return items


class LightboxPage(QWidget):
    """Minimalist full-screen Metro image viewer with pinch/wheel zoom and pan.

    Subclasses QWidget directly (not ztos.Page) so ztos._Finger stays passive
    and raw touch/mouse drags pan the zoomed image smoothly.
    """

    def __init__(self, item: MediaItem, cache: MediaCache, theme: ThemeManager,
                 on_close=None, parent=None):
        super().__init__(parent)
        self.item = item
        self.cache = cache
        self.theme = theme
        self.on_close = on_close
        self._image: Optional[QImage] = None
        self._zoom: float = 1.0
        self._pan = QPointF(0.0, 0.0)
        self._dragging = False
        self._last_pos = QPointF(0.0, 0.0)

        self.setAttribute(Qt.WA_OpaquePaintEvent, True)
        self.grabGesture(Qt.PinchGesture)

        self.cache.image_ready.connect(self._on_image_ready)
        img = self.cache.request_image(item.url) or self.cache.get_image_sync(item.thumb_url)
        if img is not None:
            self._image = img

    def shown(self):
        self.update()

    def back(self) -> bool:
        try:
            self.cache.image_ready.disconnect(self._on_image_ready)
        except Exception:
            pass
        self._image = None
        if self.on_close:
            self.on_close()
            self.deleteLater()
            return True
        return False

    def _on_image_ready(self, url: str, img: QImage):
        if url in (self.item.url, self.item.thumb_url):
            self._image = img
            self.update()

    def event(self, ev):
        if ev.type() == QEvent.Gesture:
            pinch = ev.gesture(Qt.PinchGesture)
            if pinch is not None:
                self._zoom = max(1.0, min(6.0, self._zoom * pinch.scaleFactor()))
                if self._zoom <= 1.01:
                    self._zoom = 1.0
                    self._pan = QPointF(0.0, 0.0)
                self.update()
                return True
        return super().event(ev)

    def wheelEvent(self, ev):
        delta = ev.angleDelta().y()
        factor = 1.15 if delta > 0 else 1.0 / 1.15
        self._zoom = max(1.0, min(6.0, self._zoom * factor))
        if self._zoom <= 1.01:
            self._zoom = 1.0
            self._pan = QPointF(0.0, 0.0)
        self.update()

    def mousePressEvent(self, ev):
        if ev.button() == Qt.LeftButton:
            # Top-right close hit box (sharp Metro 'x')
            if ev.position().y() < 44 and ev.position().x() > self.width() - 56:
                self.back()
                return
            self._dragging = True
            self._last_pos = ev.position()

    def mouseMoveEvent(self, ev):
        if self._dragging and self._zoom > 1.0:
            delta = ev.position() - self._last_pos
            self._last_pos = ev.position()
            self._pan += delta
            self.update()

    def mouseReleaseEvent(self, ev):
        self._dragging = False

    def mouseDoubleClickEvent(self, ev):
        if self._zoom > 1.05:
            self._zoom = 1.0
            self._pan = QPointF(0.0, 0.0)
        else:
            self._zoom = 2.4
        self.update()

    def paintEvent(self, ev):
        p = QPainter(self)
        p.fillRect(self.rect(), QColor("#000000"))

        w, h = float(self.width()), float(self.height())
        if self._image is not None and not self._image.isNull():
            iw, ih = float(self._image.width()), float(self._image.height())
            scale = min((w - 16) / max(1.0, iw), (h - 72) / max(1.0, ih)) * self._zoom
            dw, dh = iw * scale, ih * scale
            cx = (w - dw) / 2.0 + self._pan.x()
            cy = (h - dh) / 2.0 + self._pan.y()
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(QRectF(cx, cy, dw, dh), self._image)
        else:
            p.setPen(QColor("#999999"))
            p.setFont(ztos._font(ztos.FONT_REGULAR, 15))
            p.drawText(self.rect(), Qt.AlignCenter, "loading image...")

        # Minimalist flat Metro top bar
        p.fillRect(QRectF(0, 0, w, 44), QColor(0, 0, 0, 180))
        p.setPen(QColor("#ffffff"))
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 13))
        title = self.item.filename or "image"
        p.drawText(QRectF(14, 0, w - 70, 44), Qt.AlignVCenter | Qt.AlignLeft, title)

        # Sharp Metro close button
        p.setPen(QPen(self.theme.accent, 2))
        x0, y0 = w - 34, 14
        p.drawLine(QPointF(x0, y0), QPointF(x0 + 14, y0 + 14))
        p.drawLine(QPointF(x0 + 14, y0), QPointF(x0, y0 + 14))

        # Subtle bottom hint
        p.setPen(QColor("#888888"))
        p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        hint = f"{int(self._zoom * 100)}%  ·  double-tap to zoom  ·  back to close"
        p.drawText(QRectF(0, h - 28, w, 24), Qt.AlignCenter, hint)
        p.end()


class VideoPlayerPage(QWidget):
    """Native Metro video / MP4-GIF player with flat transport controls."""

    def __init__(self, item: MediaItem, theme: ThemeManager,
                 loop: bool = False, on_close=None, parent=None):
        super().__init__(parent)
        self.item = item
        self.theme = theme
        self.loop = loop
        self.on_close = on_close
        self._muted = loop
        self._player = None
        self._audio = None
        self._mpv_proc: Optional[subprocess.Popen] = None

        self.setObjectName("ztosPage")
        self.setAttribute(Qt.WA_StyledBackground, True)

        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)

        # Flat header
        top = QWidget()
        top.setFixedHeight(44)
        top_l = QHBoxLayout(top)
        top_l.setContentsMargins(14, 0, 10, 0)
        self._title_lbl = QLabel(item.filename or "video")
        self._title_lbl.setFont(ztos._font(ztos.FONT_SEMIBOLD, 14))
        top_l.addWidget(self._title_lbl, 1)
        btn_close = QPushButton("close")
        btn_close.setFixedHeight(30)
        btn_close.clicked.connect(self.back)
        top_l.addWidget(btn_close)
        layout.addWidget(top)

        if HAS_MULTIMEDIA:
            self._video = QVideoWidget()
            self._video.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)
            layout.addWidget(self._video, 1)

            self._player = QMediaPlayer(self)
            self._audio = QAudioOutput(self)
            self._audio.setMuted(self._muted)
            self._player.setAudioOutput(self._audio)
            self._player.setVideoOutput(self._video)
            if loop:
                self._player.setLoops(QMediaPlayer.Infinite)
            self._player.positionChanged.connect(self._on_pos)
            self._player.durationChanged.connect(self._on_dur)
            self._player.playbackStateChanged.connect(self._on_state)
            self._player.setSource(QUrl(item.url))
        else:
            fallback = QLabel("QtMultimedia unavailable — tap Play to open in mpv.")
            fallback.setAlignment(Qt.AlignCenter)
            fallback.setWordWrap(True)
            layout.addWidget(fallback, 1)

        # Transport bar (flat 0px Metro)
        ctrl = QWidget()
        ctrl_l = QVBoxLayout(ctrl)
        ctrl_l.setContentsMargins(16, 8, 16, 12)
        ctrl_l.setSpacing(8)

        self._seek = ztos.SeekBar(0.0, max(1.0, item.duration_s), on_seek=self._on_seek)
        ctrl_l.addWidget(self._seek)

        row = QHBoxLayout()
        row.setSpacing(10)
        self._btn_play = QPushButton("pause" if HAS_MULTIMEDIA else "play in mpv")
        self._btn_play.setProperty("accent", True)
        self._btn_play.clicked.connect(self._toggle_play)
        row.addWidget(self._btn_play)

        self._btn_mute = QPushButton("unmute" if self._muted else "mute")
        self._btn_mute.clicked.connect(self._toggle_mute)
        row.addWidget(self._btn_mute)

        row.addStretch(1)
        self._time_lbl = QLabel("0:00 / 0:00")
        self._time_lbl.setFont(ztos._font(ztos.FONT_REGULAR, 13))
        row.addWidget(self._time_lbl)
        ctrl_l.addLayout(row)
        layout.addWidget(ctrl)

    def shown(self):
        if self._player is not None:
            self._player.play()

    def back(self) -> bool:
        self._stop()
        if self.on_close:
            self.on_close()
            self.deleteLater()
            return True
        return False

    def _stop(self):
        if self._player is not None:
            self._player.stop()
        if self._mpv_proc is not None and self._mpv_proc.poll() is None:
            self._mpv_proc.terminate()
            self._mpv_proc = None

    def _toggle_play(self):
        if self._player is not None:
            if self._player.playbackState() == QMediaPlayer.PlayingState:
                self._player.pause()
            else:
                self._player.play()
        else:
            try:
                self._mpv_proc = subprocess.Popen(["mpv", "--no-terminal", self.item.url])
            except Exception:
                pass

    def _toggle_mute(self):
        self._muted = not self._muted
        if self._audio is not None:
            self._audio.setMuted(self._muted)
        self._btn_mute.setText("unmute" if self._muted else "mute")

    def _on_seek(self, sec: float):
        if self._player is not None:
            self._player.setPosition(int(sec * 1000))

    def _on_pos(self, ms: int):
        dur = self._player.duration() if self._player else 0
        self._seek.set_position(ms / 1000.0)
        self._time_lbl.setText(f"{format_duration(ms / 1000.0) or '0:00'} / {format_duration(dur / 1000.0) or '0:00'}")

    def _on_dur(self, ms: int):
        self._seek.set_duration(max(1.0, ms / 1000.0))

    def _on_state(self, state):
        if HAS_MULTIMEDIA:
            self._btn_play.setText("pause" if state == QMediaPlayer.PlayingState else "play")


class InlineGifController(QWidget):
    """Viewport-aware animated GIF/GIFV widget: loops when visible, pauses off-screen."""

    clicked = Signal()

    def __init__(self, item: MediaItem, cache: MediaCache, parent=None):
        super().__init__(parent)
        self.item = item
        self.cache = cache
        self._in_viewport = False
        self._movie: Optional[QMovie] = None
        self._player = None
        self._video: Optional[QWidget] = None

        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)

        if item.is_mp4_gif and HAS_MULTIMEDIA:
            self._video = QVideoWidget(self)
            layout.addWidget(self._video)
            self._player = QMediaPlayer(self)
            audio = QAudioOutput(self)
            audio.setMuted(True)
            self._player.setAudioOutput(audio)
            self._player.setVideoOutput(self._video)
            self._player.setLoops(QMediaPlayer.Infinite)
            self._player.setSource(QUrl(item.url))
        else:
            self._lbl = QLabel(self)
            self._lbl.setAlignment(Qt.AlignCenter)
            self._lbl.setScaledContents(True)
            layout.addWidget(self._lbl)
            local = self.cache.request_file(item.url, ".gif")
            if local:
                self._bind_movie(local)
            else:
                self.cache.file_ready.connect(self._on_file_ready)

    def _on_file_ready(self, url: str, path: str):
        if url == self.item.url:
            self._bind_movie(path)

    def _bind_movie(self, path: str):
        self._movie = QMovie(path, parent=self)
        self._movie.setCacheMode(QMovie.CacheNone)  # low RAM on mobile ARM
        self._lbl.setMovie(self._movie)
        if self._in_viewport:
            self._movie.start()

    def set_in_viewport(self, visible: bool):
        if self._in_viewport == visible:
            return
        self._in_viewport = visible
        if self._player is not None:
            if visible:
                self._player.play()
            else:
                self._player.pause()
        elif self._movie is not None:
            if visible:
                self._movie.start()
            else:
                self._movie.setPaused(True)

    def mouseReleaseEvent(self, ev):
        if ev.button() == Qt.LeftButton:
            self.clicked.emit()
