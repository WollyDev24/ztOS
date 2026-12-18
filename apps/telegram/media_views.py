# SPDX-License-Identifier: GPL-2.0-or-later
"""Image, Video, Animation (GIF/MP4), and Sticker media pipeline for ztOS Telegram.

- Images: TDLib minithumbnail first -> progressive full photo download when
  visible; minimalist full-screen Metro lightbox with pinch/wheel zoom,
  double-tap zoom, drag pan, and back-button dismissal.
- GIFs / Animations: lightweight MPEG4/MP4 animation files looped smoothly
  inline when visible in the viewport; paused automatically when off-screen.
- Videos: sharp 0px Metro preview frame with duration and file-size metadata,
  plus native playback with seek bar, play/pause, and mute toggle.
- Stickers: static .webp stickers rendered borderless inline; static/first-frame
  previews for animated .tgs/.webm stickers to keep ARM CPU/RAM usage low.
"""
from __future__ import annotations

import os
import subprocess
from dataclasses import dataclass
from typing import Optional, Tuple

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
from cache import TelegramMediaManager
from theme import ThemeManager

try:
    from PySide6.QtMultimedia import QAudioOutput, QMediaPlayer
    from PySide6.QtMultimediaWidgets import QVideoWidget
    HAS_MULTIMEDIA = True
except Exception:
    HAS_MULTIMEDIA = False


@dataclass
class MediaItem:
    kind: str  # "photo" | "animation" | "video" | "sticker"
    file_obj: Optional[dict] = None
    thumb_file_obj: Optional[dict] = None
    minithumb_b64: str = ""
    width: int = 0
    height: int = 0
    duration_s: float = 0.0
    size_bytes: int = 0
    caption: str = ""
    filename: str = ""
    is_animated_sticker: bool = False
    sticker_emoji: str = ""
    mime_type: str = ""
    demo_image_key: str = ""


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
    h, m = divmod(m, 60)
    if h > 0:
        return f"{h}:{m:02d}:{s:02d}"
    return f"{m}:{s:02d}"


def _pick_photo_sizes(sizes: list) -> Tuple[Optional[dict], Optional[dict]]:
    """Return (inline_preview_size, full_size) from TDLib photo.sizes list."""
    if not sizes:
        return None, None
    sorted_s = sorted(sizes, key=lambda s: int(s.get("width") or 0) * int(s.get("height") or 0))
    full = sorted_s[-1]
    inline = full
    for s in sorted_s:
        if int(s.get("width") or 0) >= 320:
            inline = s
            break
    return inline, full


def extract_media_item(msg: dict) -> Optional[MediaItem]:
    """Extract normalized MediaItem from a TDLib message dict, if any."""
    content = msg.get("content") or {}
    ctype = content.get("@type") or ""
    cap_obj = content.get("caption") or {}
    caption = str(cap_obj.get("text") or "")

    if ctype == "messagePhoto":
        photo = content.get("photo") or {}
        sizes = photo.get("sizes") or []
        inline, full = _pick_photo_sizes(sizes)
        mini = (photo.get("minithumbnail") or {}).get("data") or ""
        target = full or inline or {}
        inline_file = (inline or {}).get("photo")
        full_file = (full or {}).get("photo")
        fsize = int((full_file or {}).get("expected_size") or (full_file or {}).get("size") or 0)
        return MediaItem(
            kind="photo",
            file_obj=full_file,
            thumb_file_obj=inline_file,
            minithumb_b64=str(mini),
            width=int(target.get("width") or 0),
            height=int(target.get("height") or 0),
            size_bytes=fsize,
            caption=caption,
            filename="photo.jpg",
            demo_image_key=str(msg.get("_demo_image_key") or ""),
        )

    if ctype == "messageAnimation":
        anim = content.get("animation") or {}
        thumb = anim.get("thumbnail") or {}
        mini = (anim.get("minithumbnail") or {}).get("data") or ""
        f_obj = anim.get("animation") or {}
        fsize = int(f_obj.get("expected_size") or f_obj.get("size") or 0)
        return MediaItem(
            kind="animation",
            file_obj=f_obj,
            thumb_file_obj=thumb.get("file"),
            minithumb_b64=str(mini),
            width=int(anim.get("width") or thumb.get("width") or 0),
            height=int(anim.get("height") or thumb.get("height") or 0),
            duration_s=float(anim.get("duration") or 0.0),
            size_bytes=fsize,
            caption=caption,
            filename=str(anim.get("file_name") or "animation.mp4"),
            mime_type=str(anim.get("mime_type") or "video/mp4"),
            demo_image_key=str(msg.get("_demo_image_key") or ""),
        )

    if ctype == "messageVideo":
        vid = content.get("video") or {}
        thumb = vid.get("thumbnail") or {}
        mini = (vid.get("minithumbnail") or {}).get("data") or ""
        f_obj = vid.get("video") or {}
        fsize = int(f_obj.get("expected_size") or f_obj.get("size") or 0)
        return MediaItem(
            kind="video",
            file_obj=f_obj,
            thumb_file_obj=thumb.get("file"),
            minithumb_b64=str(mini),
            width=int(vid.get("width") or thumb.get("width") or 0),
            height=int(vid.get("height") or thumb.get("height") or 0),
            duration_s=float(vid.get("duration") or 0.0),
            size_bytes=fsize,
            caption=caption,
            filename=str(vid.get("file_name") or "video.mp4"),
            mime_type=str(vid.get("mime_type") or "video/mp4"),
            demo_image_key=str(msg.get("_demo_image_key") or ""),
        )

    if ctype == "messageSticker":
        st = content.get("sticker") or {}
        fmt = (st.get("format") or {}).get("@type") or ""
        is_anim = fmt in ("stickerFormatTgs", "stickerFormatWebm") or bool(st.get("is_animated")) or bool(st.get("is_video"))
        thumb = st.get("thumbnail") or {}
        thumb_fmt = (thumb.get("format") or {}).get("@type") or ""
        thumb_file = thumb.get("file") if thumb_fmt not in ("thumbnailFormatTgs", "thumbnailFormatWebm") else None
        f_obj = None if is_anim else st.get("sticker")
        return MediaItem(
            kind="sticker",
            file_obj=f_obj,
            thumb_file_obj=thumb_file,
            minithumb_b64="",
            width=int(st.get("width") or 160),
            height=int(st.get("height") or 160),
            is_animated_sticker=is_anim,
            sticker_emoji=str(st.get("emoji") or ""),
            filename="sticker.webp" if not is_anim else "sticker",
            demo_image_key=str(msg.get("_demo_image_key") or ""),
        )

    return None


class LightboxPage(QWidget):
    """Minimalist full-screen Metro image viewer with pinch/wheel zoom & pan.

    Subclasses QWidget directly (not ztos.Page) so ztos._Finger remains passive
    and touch/mouse drags pan the zoomed image smoothly.
    """

    def __init__(
        self,
        item: MediaItem,
        media: TelegramMediaManager,
        theme: ThemeManager,
        on_close=None,
        parent=None,
    ):
        super().__init__(parent)
        self.item = item
        self.media = media
        self.theme = theme
        self.on_close = on_close
        self._image: Optional[QImage] = None
        self._zoom: float = 1.0
        self._pan = QPointF(0.0, 0.0)
        self._dragging = False
        self._last_pos = QPointF(0.0, 0.0)

        self.setAttribute(Qt.WA_OpaquePaintEvent, True)
        self.grabGesture(Qt.PinchGesture)

        self.media.image_ready.connect(self._on_image_ready)

        # Load best available image progressively: demo -> full -> thumb -> minithumbnail
        if item.demo_image_key:
            img = self.media.get_image_sync(item.demo_image_key)
            if img is not None:
                self._image = img
        if self._image is None and item.file_obj:
            img = self.media.request_file_image(item.file_obj, auto_download=True, priority=32)
            if img is not None:
                self._image = img
        if self._image is None and item.thumb_file_obj:
            img = self.media.request_file_image(item.thumb_file_obj, auto_download=True, priority=24)
            if img is not None:
                self._image = img
        if self._image is None and item.minithumb_b64:
            img = self.media.decode_minithumbnail(
                f"lb:{item.file_obj.get('id') if item.file_obj else id(item)}",
                item.minithumb_b64,
            )
            if img is not None:
                self._image = img

    def shown(self):
        self.update()

    def back(self) -> bool:
        try:
            self.media.image_ready.disconnect(self._on_image_ready)
        except Exception:
            pass
        self._image = None
        if self.on_close:
            self.on_close()
            self.deleteLater()
            return True
        return False

    def _on_image_ready(self, key: str, img: QImage):
        full_id = (self.item.file_obj or {}).get("id")
        thumb_id = (self.item.thumb_file_obj or {}).get("id")
        if (full_id and key == f"file:{full_id}") or (
            self._image is None and thumb_id and key == f"file:{thumb_id}"
        ):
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
            scale = min((w - 16) / max(1.0, iw), (h - 76) / max(1.0, ih)) * self._zoom
            dw, dh = iw * scale, ih * scale
            cx = (w - dw) / 2.0 + self._pan.x()
            cy = (h - dh) / 2.0 + self._pan.y()
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(QRectF(cx, cy, dw, dh), self._image)
        else:
            p.setPen(QColor("#999999"))
            p.setFont(ztos._font(ztos.FONT_REGULAR, 15))
            p.drawText(self.rect(), Qt.AlignCenter, "downloading photo...")

        # Flat Metro top bar
        p.fillRect(QRectF(0, 0, w, 44), QColor(0, 0, 0, 190))
        p.setPen(QColor("#ffffff"))
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 13))
        title = self.item.caption or self.item.filename or "photo"
        p.drawText(QRectF(14, 0, w - 70, 44), Qt.AlignVCenter | Qt.AlignLeft, title.replace("\n", " "))

        # Sharp Metro close 'x'
        p.setPen(QPen(self.theme.accent, 2))
        x0, y0 = w - 34, 14
        p.drawLine(QPointF(x0, y0), QPointF(x0 + 14, y0 + 14))
        p.drawLine(QPointF(x0 + 14, y0), QPointF(x0, y0 + 14))

        p.setPen(QColor("#888888"))
        p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        hint = f"{int(self._zoom * 100)}%  ·  double-tap to zoom  ·  back to close"
        p.drawText(QRectF(0, h - 28, w, 24), Qt.AlignCenter, hint)
        p.end()


def _is_offscreen_platform() -> bool:
    return os.environ.get("QT_QPA_PLATFORM", "").lower() == "offscreen"


class InlineAnimationController(QWidget):
    """Viewport-aware inline MPEG4/GIF animation widget: loops when visible, pauses off-screen."""

    clicked = Signal()

    def __init__(self, item: MediaItem, media: TelegramMediaManager, theme: ThemeManager, parent=None):
        super().__init__(parent)
        self.item = item
        self.media = media
        self.theme = theme
        self._in_viewport = False
        self._movie: Optional[QMovie] = None
        self._player = None
        self._video: Optional[QWidget] = None
        self._lbl: Optional[QLabel] = None
        self._bound_path: str = ""

        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)

        self._lbl = QLabel(self)
        self._lbl.setAlignment(Qt.AlignCenter)
        self._lbl.setScaledContents(True)
        layout.addWidget(self._lbl)

        self.media.file_ready.connect(self._on_file_ready)
        local = self.media.request_file_download(item.file_obj, priority=12) if item.file_obj else ""
        if local:
            self._bind_path(local)
        else:
            self._show_placeholder()

    def _show_placeholder(self):
        if self._lbl is None:
            return
        self._lbl.setText("GIF")
        self._lbl.setFont(ztos._font(ztos.FONT_SEMIBOLD, 13))
        self._lbl.setStyleSheet(
            f"background: {self.theme.surface}; color: {self.theme.accent_hex}; "
            f"border: 1px solid {self.theme.divider};"
        )

    def _on_file_ready(self, fid: int, path: str):
        if self.item.file_obj and int(self.item.file_obj.get("id") or 0) == fid:
            self._bind_path(path)

    def _bind_path(self, path: str):
        if not path or path == self._bound_path or not os.path.isfile(path):
            return
        self._bound_path = path
        low = path.lower()
        is_gif = low.endswith(".gif") or self.item.mime_type == "image/gif"
        if not is_gif and HAS_MULTIMEDIA and not _is_offscreen_platform():
            if self._lbl is not None:
                self._lbl.hide()
            if self._video is None:
                self._video = QVideoWidget(self)
                self.layout().addWidget(self._video)
                self._player = QMediaPlayer(self)
                audio = QAudioOutput(self)
                audio.setMuted(True)
                self._player.setAudioOutput(audio)
                self._player.setVideoOutput(self._video)
                self._player.setLoops(QMediaPlayer.Infinite)
            self._player.setSource(QUrl.fromLocalFile(path))
            if self._in_viewport:
                self._player.play()
        elif is_gif:
            self._movie = QMovie(path, parent=self)
            self._movie.setCacheMode(QMovie.CacheNone)
            if self._lbl is not None:
                self._lbl.setMovie(self._movie)
                self._lbl.show()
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

    def cleanup(self):
        self.set_in_viewport(False)
        if self._player is not None:
            self._player.stop()
        if self._movie is not None:
            self._movie.stop()
        try:
            self.media.file_ready.disconnect(self._on_file_ready)
        except Exception:
            pass

    def mouseReleaseEvent(self, ev):
        if ev.button() == Qt.LeftButton:
            self.clicked.emit()


class VideoPlayerPage(QWidget):
    """Native Metro video / MP4 animation player with flat transport controls."""

    def __init__(
        self,
        item: MediaItem,
        media: TelegramMediaManager,
        theme: ThemeManager,
        loop: bool = False,
        on_close=None,
        parent=None,
    ):
        super().__init__(parent)
        self.item = item
        self.media = media
        self.theme = theme
        self.loop = loop
        self.on_close = on_close
        self._muted = loop
        self._player = None
        self._audio = None
        self._mpv_proc: Optional[subprocess.Popen] = None
        self._local_path: str = ""

        self.setObjectName("ztosPage")
        self.setAttribute(Qt.WA_StyledBackground, True)

        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)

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

        self._status_lbl = QLabel("")
        self._status_lbl.setAlignment(Qt.AlignCenter)
        self._status_lbl.setWordWrap(True)
        self._status_lbl.setFont(ztos._font(ztos.FONT_REGULAR, 14))

        use_multimedia = HAS_MULTIMEDIA and not _is_offscreen_platform()
        if use_multimedia:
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
        else:
            self._video = None
            self._status_lbl.setText("Video playback ready — tap play to open in mpv.")
            layout.addWidget(self._status_lbl, 1)

        ctrl = QWidget()
        ctrl_l = QVBoxLayout(ctrl)
        ctrl_l.setContentsMargins(16, 8, 16, 12)
        ctrl_l.setSpacing(8)

        self._seek = ztos.SeekBar(0.0, max(1.0, item.duration_s), on_seek=self._on_seek)
        ctrl_l.addWidget(self._seek)

        row = QHBoxLayout()
        row.setSpacing(10)
        self._btn_play = QPushButton("play" if not use_multimedia else "pause")
        self._btn_play.setProperty("accent", True)
        self._btn_play.clicked.connect(self._toggle_play)
        row.addWidget(self._btn_play)

        self._btn_mute = QPushButton("unmute" if self._muted else "mute")
        self._btn_mute.clicked.connect(self._toggle_mute)
        row.addWidget(self._btn_mute)

        row.addStretch(1)
        self._time_lbl = QLabel(f"0:00 / {format_duration(item.duration_s) or '0:00'}")
        self._time_lbl.setFont(ztos._font(ztos.FONT_REGULAR, 13))
        row.addWidget(self._time_lbl)
        ctrl_l.addLayout(row)
        layout.addWidget(ctrl)

        self.media.file_ready.connect(self._on_file_ready)
        self.media.file_progress_changed.connect(self._on_file_progress)

    def shown(self):
        if self.item.file_obj:
            path = self.media.request_file_download(self.item.file_obj, priority=32)
            if path:
                self._start_file(path)
            else:
                self._status_lbl.setText("downloading video...")
        else:
            self._status_lbl.setText("Preview unavailable in offline demo mode.")

    def _on_file_progress(self, fid: int):
        if self.item.file_obj and int(self.item.file_obj.get("id") or 0) == fid:
            dl, exp, done = self.media.file_progress(fid)
            if not done and exp > 0:
                pct = int((dl * 100) / exp)
                self._status_lbl.setText(f"downloading video... {pct}% ({format_bytes(dl)} / {format_bytes(exp)})")

    def _on_file_ready(self, fid: int, path: str):
        if self.item.file_obj and int(self.item.file_obj.get("id") or 0) == fid:
            self._start_file(path)

    def _start_file(self, path: str):
        self._local_path = path
        if self._player is not None:
            self._player.setSource(QUrl.fromLocalFile(path))
            self._player.play()
        else:
            self._status_lbl.setText(f"Downloaded {os.path.basename(path)} — tap play for mpv.")

    def back(self) -> bool:
        self._stop()
        try:
            self.media.file_ready.disconnect(self._on_file_ready)
            self.media.file_progress_changed.disconnect(self._on_file_progress)
        except Exception:
            pass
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
        elif self._local_path:
            try:
                self._mpv_proc = subprocess.Popen(["mpv", "--no-terminal", self._local_path])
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
        self._time_lbl.setText(
            f"{format_duration(ms / 1000.0) or '0:00'} / {format_duration(dur / 1000.0) or '0:00'}"
        )

    def _on_dur(self, ms: int):
        self._seek.set_duration(max(1.0, ms / 1000.0))

    def _on_state(self, state):
        if HAS_MULTIMEDIA:
            self._btn_play.setText("pause" if state == QMediaPlayer.PlayingState else "play")
