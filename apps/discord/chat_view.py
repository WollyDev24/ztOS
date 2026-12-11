# SPDX-License-Identifier: GPL-2.0-or-later
"""Virtualized Metro Channel & DM Chat View for ztOS Discord.

Renders only visible messages in the viewport with cached item heights, drives
scroll physics directly from ztos._Finger (overscroll + coasting), and manages
inline image/GIF/video previews with viewport-aware GIF pause/resume.
"""
from __future__ import annotations

import math
import re
import time
from typing import Dict, List, Optional, Tuple

from PySide6.QtCore import QPoint, QPointF, QRect, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import (
    QColor,
    QFontMetricsF,
    QGuiApplication,
    QImage,
    QPainter,
    QPen,
    QPolygonF,
    QTextOption,
)
from PySide6.QtWidgets import (
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

import ztos
from discord_api import avatar_url
from media_views import (
    InlineGifController,
    LightboxPage,
    MediaItem,
    VideoPlayerPage,
    extract_media_items,
    format_bytes,
    format_duration,
)
from state import DiscordState, format_message_time, snowflake_ts
from theme import ThemeManager

URL_RE = re.compile(r"(https?://[^\s<>]+)")
CUSTOM_EMOJI_RE = re.compile(r"<(a?):([a-zA-Z0-9_~]+):(\d+)>")
USER_MENTION_RE = re.compile(r"<@!?(\d+)>")


def _emoji_url(emoji_id: str, size: int = 48) -> str:
    return f"https://cdn.discordapp.com/emojis/{emoji_id}.webp?size={size}"


def _format_mentions(content: str, msg: dict, users_map: dict) -> str:
    """Replace <@id> user mentions with @display_name."""
    if "<@" not in content:
        return content
    by_id = {str(u.get("id")): u for u in (msg.get("mentions") or []) if isinstance(u, dict)}

    def repl(m):
        uid = m.group(1)
        u = by_id.get(uid) or users_map.get(uid)
        if u:
            return "@" + (u.get("global_name") or u.get("username") or uid)
        return m.group(0)

    return USER_MENTION_RE.sub(repl, content)


def _is_jumbo_emoji_only(content: str) -> bool:
    """True if message contains only 1-6 custom emojis and whitespace."""
    if not content:
        return False
    matches = list(CUSTOM_EMOJI_RE.finditer(content))
    if not (1 <= len(matches) <= 6):
        return False
    stripped = CUSTOM_EMOJI_RE.sub("", content).strip()
    return stripped == ""


def _layout_rich_lines(content: str, font, max_w: float) -> Tuple[List[List[tuple]], int]:
    """Word-wrap text containing inline <:name:id> custom emojis.

    Returns (lines, total_height) where each line is a list of tokens:
      ("text", str, width) | ("emoji", name, emoji_id, size)
    """
    fm = QFontMetricsF(font)
    line_h = max(20, int(math.ceil(fm.height())) + 2)
    emoji_sz = 18

    if _is_jumbo_emoji_only(content):
        jumbo = 36
        emojis = [("emoji", m.group(2), m.group(3), jumbo) for m in CUSTOM_EMOJI_RE.finditer(content)]
        return [emojis], jumbo + 4

    lines: List[List[tuple]] = []
    for para in content.split("\n"):
        if not para:
            lines.append([])
            continue
        # Tokenize paragraph into words/spaces and custom emojis
        raw_tokens: List[tuple] = []
        pos = 0
        for m in CUSTOM_EMOJI_RE.finditer(para):
            if m.start() > pos:
                seg = para[pos:m.start()]
                for piece in re.findall(r"\S+|\s+", seg):
                    raw_tokens.append(("text", piece, fm.horizontalAdvance(piece)))
            raw_tokens.append(("emoji", m.group(2), m.group(3), emoji_sz))
            pos = m.end()
        if pos < len(para):
            for piece in re.findall(r"\S+|\s+", para[pos:]):
                raw_tokens.append(("text", piece, fm.horizontalAdvance(piece)))

        cur_line: List[tuple] = []
        cur_w = 0.0
        for tok in raw_tokens:
            tw = (tok[3] + 2) if tok[0] == "emoji" else tok[2]
            if cur_line and cur_w + tw > max_w:
                lines.append(cur_line)
                cur_line = []
                cur_w = 0.0
                if tok[0] == "text" and tok[1].isspace():
                    continue
            # Merge adjacent text tokens on the same line for faster drawText
            if tok[0] == "text" and cur_line and cur_line[-1][0] == "text":
                prev = cur_line[-1]
                cur_line[-1] = ("text", prev[1] + tok[1], prev[2] + tok[2])
            else:
                cur_line.append(tok)
            cur_w += tw
        if cur_line:
            lines.append(cur_line)

    total_h = max(line_h, len(lines) * line_h)
    return lines, total_h


def _initials(name: str) -> str:
    parts = [p for p in (name or "?").split() if p]
    if not parts:
        return "?"
    if len(parts) == 1:
        return parts[0][:2].upper()
    return (parts[0][0] + parts[1][0]).upper()


class VirtualMessageList(QWidget):
    """Virtualized message canvas: paints only visible messages with cached heights."""

    media_tapped = Signal(object)            # MediaItem
    message_held = Signal(dict, QPoint)      # (msg, global_pos)
    load_older_requested = Signal()

    def __init__(self, state: DiscordState, theme: ThemeManager, channel_id: str, parent=None):
        super().__init__(parent)
        self.state = state
        self.theme = theme
        self.channel_id = channel_id

        self._messages: List[dict] = []
        self._heights: Dict[Tuple, int] = {}
        self._offsets: List[int] = []        # y-start of each message
        self._total_h: int = 0
        self._scroll: float = 0.0
        self._stick_bottom: bool = True
        self._loading_older: bool = False

        # Hit regions computed for visible items during paintEvent
        self._media_hits: List[Tuple[QRectF, MediaItem, str]] = []  # (rect, item, msg_id)
        self._msg_hits: List[Tuple[QRectF, dict]] = []
        self._manual_loaded: set[str] = set()  # URLs tapped when auto_load_media is False
        self._gif_overlays: Dict[str, InlineGifController] = {}

        # Long-press detection (500ms)
        self._press_pos: Optional[QPointF] = None
        self._press_global: Optional[QPoint] = None
        self._hold_timer = QTimer(self, singleShot=True, interval=ztos.HOLD_MS)
        self._hold_timer.timeout.connect(self._on_hold)
        self._held_fired = False

        self.setAttribute(Qt.WA_OpaquePaintEvent, True)
        self._repaint_timer = QTimer(self, singleShot=True, interval=50)
        self._repaint_timer.timeout.connect(self.update)
        self.state.media.image_ready.connect(self._on_image_ready)
        self.theme.changed.connect(self._on_theme_changed)

    def _on_theme_changed(self):
        self.update()

    def _on_image_ready(self, _url: str, _img: QImage):
        if not self._repaint_timer.isActive():
            self._repaint_timer.start()

    def set_messages(self, messages: List[dict], preserve_scroll: bool = False):
        old_total = self._total_h
        was_at_bottom = self._stick_bottom or (self.max_scroll() - self._scroll < 32)
        self._messages = list(messages)
        self._recompute_layout()
        if preserve_scroll and not was_at_bottom:
            delta = self._total_h - old_total
            self._scroll = max(0.0, self._scroll + delta)
        elif was_at_bottom:
            self._scroll = self.max_scroll()
            self._stick_bottom = True
        else:
            self._scroll = min(self._scroll, self.max_scroll())
        self._sync_gif_overlays()
        self.update()

    def max_scroll(self) -> float:
        return max(0.0, float(self._total_h - self.height()))

    def scroll_value(self) -> float:
        return self._scroll

    def set_scroll(self, y: float):
        self._scroll = y
        self._stick_bottom = (self.max_scroll() - y) < 18.0
        if y < -28.0 and not self._loading_older and self._messages:
            self._loading_older = True
            self.load_older_requested.emit()
        self._sync_gif_overlays()
        self.update()

    def set_loading_older_done(self):
        self._loading_older = False
        self.update()

    def resizeEvent(self, ev):
        super().resizeEvent(ev)
        self._heights.clear()
        self._recompute_layout()
        if self._stick_bottom:
            self._scroll = self.max_scroll()
        else:
            self._scroll = min(self._scroll, self.max_scroll())
        self._sync_gif_overlays()

    def _has_reply(self, msg: dict) -> bool:
        return bool(msg.get("referenced_message") or msg.get("message_reference") or msg.get("type") == 19)

    def _msg_unix_ts(self, msg: dict) -> float:
        ts = snowflake_ts(msg.get("id"))
        if ts > 0:
            return ts
        iso = msg.get("timestamp") or ""
        if iso:
            try:
                from datetime import datetime
                return datetime.fromisoformat(iso.replace("Z", "+00:00")).timestamp()
            except Exception:
                pass
        return 0.0

    def _is_grouped(self, idx: int) -> bool:
        """True if message `idx` continues the previous message from the same author within 5 min."""
        if idx <= 0 or idx >= len(self._messages):
            return False
        cur = self._messages[idx]
        if self._has_reply(cur):
            return False
        prev = self._messages[idx - 1]
        a1 = (prev.get("author") or {}).get("id")
        a2 = (cur.get("author") or {}).get("id")
        if not a1 or a1 != a2:
            return False
        dt = self._msg_unix_ts(cur) - self._msg_unix_ts(prev)
        return 0.0 <= dt <= 300.0

    def _measure_message(self, idx: int, width: int) -> int:
        msg = self._messages[idx]
        grouped = self._is_grouped(idx)
        raw_content = msg.get("content") or ""
        content = _format_mentions(raw_content, msg, self.state.users)
        media = extract_media_items(msg)
        has_reply = self._has_reply(msg)
        key = (msg.get("id"), width, hash(content), len(media), bool(msg.get("edited_timestamp")), has_reply, grouped)
        cached = self._heights.get(key)
        if cached is not None:
            return cached

        text_w = max(80, width - 70)
        h = 3 if grouped else (30 + (22 if has_reply else 0))
        if content:
            f = ztos._font(ztos.FONT_REGULAR, 14)
            if CUSTOM_EMOJI_RE.search(content):
                _, bh = _layout_rich_lines(content, f, text_w)
                h += bh + 4
            else:
                fm = QFontMetricsF(f)
                rect = fm.boundingRect(QRectF(0, 0, text_w, 10000), Qt.TextWordWrap, content)
                h += int(math.ceil(rect.height())) + 4
        for item in media:
            mw, mh = self._media_box_size(item, text_w)
            h += mh + 8
        if grouped:
            h = max(h + 4, 24)
        else:
            h = max(h + 10, 56 + (22 if has_reply else 0))
        self._heights[key] = h
        return h

    def _media_box_size(self, item: MediaItem, max_w: int) -> Tuple[int, int]:
        max_w = min(max_w, 268)
        if item.kind == "video":
            return max_w, 132
        if item.width > 0 and item.height > 0:
            ratio = item.height / float(item.width)
            w = min(max_w, item.width)
            h = max(72, min(210, int(w * ratio)))
            return w, h
        return max_w, 148

    def _recompute_layout(self):
        w = max(200, self.width())
        y = 32  # top load-more banner space
        offsets = []
        for idx in range(len(self._messages)):
            offsets.append(y)
            y += self._measure_message(idx, w)
        self._offsets = offsets
        self._total_h = y + 12

    def _visible_range(self) -> Tuple[int, int]:
        """Binary search for first & last message index intersecting viewport."""
        n = len(self._messages)
        if n == 0:
            return 0, 0
        top = self._scroll
        bot = self._scroll + self.height()
        lo, hi = 0, n - 1
        first = n
        while lo <= hi:
            mid = (lo + hi) // 2
            y0 = self._offsets[mid]
            y1 = self._offsets[mid + 1] if mid + 1 < n else self._total_h
            if y1 >= top:
                first = mid
                hi = mid - 1
            else:
                lo = mid + 1
        last = first
        while last < n and self._offsets[last] <= bot:
            last += 1
        return first, last

    def _sync_gif_overlays(self):
        """Auto-play GIFs in viewport and pause/hide GIFs scrolled off-screen."""
        if not self.state.auto_play_gifs or not self.state.auto_load_media:
            for ctrl in self._gif_overlays.values():
                ctrl.set_in_viewport(False)
                ctrl.hide()
            return

        first, last = self._visible_range()
        w = max(200, self.width())
        text_w = max(80, w - 70)
        active_keys = set()

        for idx in range(first, last):
            msg = self._messages[idx]
            media = extract_media_items(msg)
            if not any(m.kind == "gif" for m in media):
                continue
            grouped = self._is_grouped(idx)
            y = self._offsets[idx] - self._scroll + (3 if grouped else (30 + (22 if self._has_reply(msg) else 0)))
            content = _format_mentions(msg.get("content") or "", msg, self.state.users)
            if content:
                f = ztos._font(ztos.FONT_REGULAR, 14)
                if CUSTOM_EMOJI_RE.search(content):
                    _, bh = _layout_rich_lines(content, f, text_w)
                    y += bh + 4
                else:
                    fm = QFontMetricsF(f)
                    rect = fm.boundingRect(QRectF(0, 0, text_w, 10000), Qt.TextWordWrap, content)
                    y += int(math.ceil(rect.height())) + 4
            for mi, item in enumerate(media):
                mw, mh = self._media_box_size(item, text_w)
                if item.kind == "gif":
                    key = f"{msg.get('id')}:{mi}"
                    in_view = (y + mh > 0) and (y < self.height())
                    if in_view:
                        active_keys.add(key)
                        ctrl = self._gif_overlays.get(key)
                        if ctrl is None:
                            ctrl = InlineGifController(item, self.state.media, self)
                            ctrl.clicked.connect(lambda it=item: self.media_tapped.emit(it))
                            self._gif_overlays[key] = ctrl
                        ctrl.setGeometry(56, int(round(y)), mw, mh)
                        ctrl.show()
                        ctrl.set_in_viewport(True)
                y += mh + 8

        for key, ctrl in list(self._gif_overlays.items()):
            if key not in active_keys:
                ctrl.set_in_viewport(False)
                ctrl.hide()

    def pause_all_gifs(self):
        for ctrl in self._gif_overlays.values():
            ctrl.set_in_viewport(False)
            ctrl.hide()

    def cleanup(self):
        """Disconnect long-lived signals and free GIF overlays & height caches."""
        self._hold_timer.stop()
        self._repaint_timer.stop()
        for ctrl in self._gif_overlays.values():
            ctrl.set_in_viewport(False)
            ctrl.deleteLater()
        self._gif_overlays.clear()
        self._heights.clear()
        self._messages.clear()
        try:
            self.state.media.image_ready.disconnect(self._on_image_ready)
        except Exception:
            pass
        try:
            self.theme.changed.disconnect(self._on_theme_changed)
        except Exception:
            pass

    def paintEvent(self, ev):
        p = QPainter(self)
        p.setRenderHint(QPainter.TextAntialiasing, True)
        bg = QColor(self.theme.bg)
        p.fillRect(self.rect(), bg)

        self._media_hits.clear()
        self._msg_hits.clear()

        w = self.width()
        text_w = max(80, w - 70)
        me_id = self.state.current_user.get("id")
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        surface = QColor(self.theme.surface)
        divider = QColor(self.theme.divider)

        # Top history hint
        top_y = -self._scroll
        if top_y > -32:
            p.setPen(fg_dim)
            p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
            hint = "loading earlier..." if self._loading_older else "pull down for earlier messages"
            p.drawText(QRectF(16, top_y + 6, w - 32, 20), Qt.AlignCenter, hint)

        if not self._messages:
            p.setPen(fg_dim)
            p.setFont(ztos._font(ztos.FONT_REGULAR, 15))
            p.drawText(self.rect(), Qt.AlignCenter, "no messages yet")
            p.end()
            return

        first, last = self._visible_range()
        f_author = ztos._font(ztos.FONT_SEMIBOLD, 14)
        f_time = ztos._font(ztos.FONT_REGULAR, 11)
        f_body = ztos._font(ztos.FONT_REGULAR, 14)
        f_meta = ztos._font(ztos.FONT_SEMIBOLD, 11)

        for idx in range(first, last):
            msg = self._messages[idx]
            grouped = self._is_grouped(idx)
            next_grouped = self._is_grouped(idx + 1)
            y0 = self._offsets[idx] - self._scroll
            h = self._measure_message(idx, w)
            row_rect = QRectF(0, y0, w, h)
            self._msg_hits.append((row_rect, msg))

            author = msg.get("author") or {}
            is_me = bool(me_id and author.get("id") == me_id)
            mentioned = any(u.get("id") == me_id for u in (msg.get("mentions") or [])) or bool(msg.get("mention_everyone"))

            # Mention background highlight or current-user sharp accent edge
            if mentioned and not is_me:
                c = QColor(accent)
                c.setAlpha(38)
                p.fillRect(row_rect, c)
                p.fillRect(QRectF(0, y0, 3, h), accent)
            elif is_me:
                top_pad = 0 if grouped else 6
                bot_pad = 0 if next_grouped else 6
                p.fillRect(QRectF(0, y0 + top_pad, 3, max(2, h - top_pad - bot_pad)), accent)

            if grouped:
                cy = y0 + 3
            else:
                # Reply preview bar (when message is a reply)
                reply_offset = 0
                if self._has_reply(msg):
                    reply_offset = 22
                    ref = msg.get("referenced_message")
                    p.setPen(QPen(fg_dim, 1))
                    p.drawLine(QPointF(30, y0 + 26), QPointF(30, y0 + 13))
                    p.drawLine(QPointF(30, y0 + 13), QPointF(50, y0 + 13))
                    if isinstance(ref, dict):
                        ref_author = ref.get("author") or {}
                        ref_name = ref_author.get("global_name") or ref_author.get("username") or "unknown"
                        ref_txt = _format_mentions(ref.get("content") or "", ref, self.state.users).replace("\n", " ").strip()
                        ref_txt = CUSTOM_EMOJI_RE.sub(lambda m: f":{m.group(2)}:", ref_txt)
                        if not ref_txt:
                            ref_txt = "[attachment]" if ref.get("attachments") else "[embed]"
                        f_ref = ztos._font(ztos.FONT_SEMIBOLD, 11)
                        p.setFont(f_ref)
                        p.setPen(accent)
                        rn_w = min(110.0, QFontMetricsF(f_ref).horizontalAdvance(ref_name) + 6)
                        p.drawText(QRectF(56, y0 + 4, rn_w, 18), Qt.AlignVCenter | Qt.AlignLeft, ref_name)
                        p.setFont(f_time)
                        p.setPen(fg_dim)
                        elided = QFontMetricsF(f_time).elidedText(ref_txt, Qt.ElideRight, max(20.0, text_w - rn_w - 4))
                        p.drawText(QRectF(56 + rn_w + 4, y0 + 4, max(20.0, text_w - rn_w - 4), 18),
                                   Qt.AlignVCenter | Qt.AlignLeft, elided)
                    else:
                        p.setFont(f_time)
                        p.setPen(fg_dim)
                        p.drawText(QRectF(56, y0 + 4, text_w, 18), Qt.AlignVCenter | Qt.AlignLeft,
                                   "original message was deleted")

                by = y0 + reply_offset

                # Sharp 0px Metro square avatar (32x32)
                av_rect = QRectF(14, by + 8, 32, 32)
                av_u = avatar_url(author, 64) if author.get("avatar") else ""
                av_img = self.state.media.request_image(av_u, 64, 64) if av_u else None
                if av_img is not None and not av_img.isNull():
                    p.drawImage(av_rect, av_img)
                else:
                    p.fillRect(av_rect, accent if is_me else surface)
                    p.setPen(QColor("#ffffff") if is_me else fg)
                    p.setFont(f_meta)
                    name = author.get("global_name") or author.get("username") or "?"
                    p.drawText(av_rect, Qt.AlignCenter, _initials(name))

                # Author name + timestamp
                name = author.get("global_name") or author.get("username") or "unknown"
                p.setFont(f_author)
                p.setPen(accent if is_me else fg)
                name_fm = QFontMetricsF(f_author)
                name_w = min(float(text_w - 64), name_fm.horizontalAdvance(name) + 4)
                p.drawText(QRectF(56, by + 6, name_w, 20), Qt.AlignVCenter | Qt.AlignLeft, name)

                ts = format_message_time(msg.get("timestamp") or "")
                if msg.get("edited_timestamp"):
                    ts = f"{ts} (edited)" if ts else "(edited)"
                p.setFont(f_time)
                p.setPen(fg_dim)
                p.drawText(QRectF(56 + name_w + 6, by + 8, max(20, text_w - name_w - 6), 18),
                           Qt.AlignVCenter | Qt.AlignLeft, ts)

                cy = by + 28
            content = _format_mentions(msg.get("content") or "", msg, self.state.users)
            if content:
                p.setFont(f_body)
                has_link = bool(URL_RE.search(content))
                text_pen = accent if has_link and content.strip().startswith("http") else fg
                if CUSTOM_EMOJI_RE.search(content):
                    lines, bh = _layout_rich_lines(content, f_body, text_w)
                    fm_body = QFontMetricsF(f_body)
                    line_h = max(20, int(math.ceil(fm_body.height())) + 2)
                    ly = cy
                    for line in lines:
                        lx = 56.0
                        row_h_here = (line[0][3] + 4) if (len(line) > 0 and line[0][0] == "emoji" and line[0][3] >= 32) else line_h
                        for tok in line:
                            if tok[0] == "text":
                                p.setPen(text_pen)
                                p.setFont(f_body)
                                p.drawText(QRectF(lx, ly, tok[2] + 4, row_h_here), Qt.AlignVCenter | Qt.AlignLeft, tok[1])
                                lx += tok[2]
                            else:
                                _, ename, eid, esz = tok
                                eu = _emoji_url(eid, 64 if esz >= 32 else 48)
                                eimg = self.state.media.request_image(eu, esz * 2, esz * 2)
                                ey = ly + (row_h_here - esz) / 2.0
                                erect = QRectF(lx, ey, esz, esz)
                                if eimg is not None and not eimg.isNull():
                                    p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                                    p.drawImage(erect, eimg)
                                else:
                                    p.setPen(fg_dim)
                                    p.setFont(f_time)
                                    p.drawText(erect, Qt.AlignCenter, f":{ename[:3]}:")
                                lx += esz + 2
                        ly += row_h_here
                    cy += bh + 6
                else:
                    p.setPen(text_pen)
                    opt = QTextOption(Qt.AlignLeft | Qt.AlignTop)
                    opt.setWrapMode(QTextOption.WrapAtWordBoundaryOrAnywhere)
                    fm = QFontMetricsF(f_body)
                    bh = int(math.ceil(fm.boundingRect(QRectF(0, 0, text_w, 10000), Qt.TextWordWrap, content).height()))
                    p.drawText(QRectF(56, cy, text_w, bh + 4), content, opt)
                    cy += bh + 6

            # Inline media (images, GIFs, videos)
            for item in extract_media_items(msg):
                mw, mh = self._media_box_size(item, text_w)
                mrect = QRectF(56, cy, mw, mh)
                self._media_hits.append((mrect, item, str(msg.get("id", ""))))
                self._paint_media_card(p, mrect, item, surface, divider, accent, fg, fg_dim, f_meta)
                cy += mh + 8

            # Subtle 1px structural divider only at the end of a message group
            if not next_grouped:
                p.setPen(QPen(divider, 1))
                p.drawLine(QPointF(56, y0 + h - 1), QPointF(w - 14, y0 + h - 1))

        p.end()

    def _paint_media_card(self, p: QPainter, rect: QRectF, item: MediaItem,
                          surface: QColor, divider: QColor, accent: QColor,
                          fg: QColor, fg_dim: QColor, f_meta):
        p.fillRect(rect, surface)
        allow_load = self.state.auto_load_media or (item.url in self._manual_loaded)

        if allow_load and item.thumb_url:
            img = self.state.media.request_image(item.thumb_url, int(rect.width() * 2), int(rect.height() * 2))
            if img is not None and not img.isNull():
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(rect, img)
        else:
            p.setPen(fg_dim)
            p.setFont(f_meta)
            label = f"tap to load {item.kind}"
            if item.size_bytes:
                label += f" ({format_bytes(item.size_bytes)})"
            p.drawText(rect, Qt.AlignCenter, label)

        # Sharp 1px border (0px radius)
        p.setPen(QPen(divider, 1))
        p.setBrush(Qt.NoBrush)
        p.drawRect(rect)

        if item.kind == "gif":
            # Crisp Metro GIF badge in top-left
            badge = QRectF(rect.x() + 6, rect.y() + 6, 36, 20)
            p.fillRect(badge, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(f_meta)
            p.drawText(badge, Qt.AlignCenter, "GIF")
        elif item.kind == "video":
            # Centered sharp Metro play button + bottom metadata bar
            cx, cy = rect.center().x(), rect.center().y() - 6
            btn = QRectF(cx - 22, cy - 22, 44, 44)
            p.fillRect(btn, accent)
            tri = QPolygonF([
                QPointF(cx - 6, cy - 10),
                QPointF(cx - 6, cy + 10),
                QPointF(cx + 11, cy),
            ])
            p.setPen(Qt.NoPen)
            p.setBrush(QColor("#ffffff"))
            p.drawPolygon(tri)

            bar = QRectF(rect.x(), rect.bottom() - 24, rect.width(), 24)
            p.fillRect(bar, QColor(0, 0, 0, 175))
            meta_parts = [item.filename or "video"]
            if item.duration_s > 0:
                meta_parts.append(format_duration(item.duration_s))
            if item.size_bytes > 0:
                meta_parts.append(format_bytes(item.size_bytes))
            p.setPen(QColor("#ffffff"))
            p.setFont(f_meta)
            p.drawText(bar.adjusted(8, 0, -8, 0), Qt.AlignVCenter | Qt.AlignLeft, "  ·  ".join(meta_parts))

    def cancel_press(self):
        """Cancel any pending tap/long-press when ztos._Finger takes over a scroll drag."""
        self._hold_timer.stop()
        self._press_pos = None
        self._press_global = None
        self._held_fired = False

    # ---- Tap & Hold handling ----

    def mousePressEvent(self, ev):
        if ev.button() == Qt.LeftButton:
            self._press_pos = ev.position()
            self._press_global = ev.globalPosition().toPoint()
            self._held_fired = False
            self._hold_timer.start()
        super().mousePressEvent(ev)

    def mouseMoveEvent(self, ev):
        if self._press_pos is not None:
            d = ev.position() - self._press_pos
            if abs(d.x()) > ztos.SLOP or abs(d.y()) > ztos.SLOP:
                self._hold_timer.stop()
        super().mouseMoveEvent(ev)

    def mouseReleaseEvent(self, ev):
        self._hold_timer.stop()
        if ev.button() == Qt.LeftButton and not self._held_fired and self._press_pos is not None:
            pos = ev.position()
            d = pos - self._press_pos
            if abs(d.x()) <= ztos.SLOP and abs(d.y()) <= ztos.SLOP:
                for rect, item, _mid in self._media_hits:
                    if rect.contains(pos):
                        if not self.state.auto_load_media and item.url not in self._manual_loaded:
                            self._manual_loaded.add(item.url)
                            self.update()
                        else:
                            ztos.haptic("tap")
                            self.media_tapped.emit(item)
                        self._press_pos = None
                        return
        self._press_pos = None
        super().mouseReleaseEvent(ev)

    def _on_hold(self):
        if self._press_pos is None or self._press_global is None:
            return
        for rect, msg in self._msg_hits:
            if rect.contains(self._press_pos):
                self._held_fired = True
                ztos.haptic("heavy")
                self.message_held.emit(msg, self._press_global)
                return


class PinnedMessagesPage(ztos.Page):
    """Metro page listing pinned messages for a channel."""

    def __init__(self, state: DiscordState, channel_id: str, channel_title: str):
        super().__init__(f"pins · {channel_title}")
        self.state = state
        self.channel_id = channel_id
        self._loaded = False

    def shown(self):
        if self._loaded:
            return
        self._loaded = True
        self.busy(True)

        def done(pins, err):
            self.busy(False)
            self.clear()
            if err is not None:
                self.text(f"Could not load pinned messages: {err}")
                return
            if not pins:
                self.text("No pinned messages in this channel.")
                return
            for m in pins:
                author = m.get("author") or {}
                who = author.get("global_name") or author.get("username") or "unknown"
                ts = format_message_time(m.get("timestamp") or "")
                body = (m.get("content") or "[attachment]").strip()
                self.entry(f"{who} · {ts}", body)

        self.state.fetch_pinned(self.channel_id, done)


class ChatPage(ztos.Page):
    """Virtualized Channel or DM Chat View integrated natively with ztos.Page."""

    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager,
                 channel_id: str, title: str, subtitle: str = "", guild_id: Optional[str] = None):
        super().__init__(title, scroll=False, header=False)
        self.app_ref = app
        self.state = state
        self.theme = theme
        self.channel_id = channel_id
        self.guild_id = guild_id
        self._reply_to: Optional[dict] = None
        self._editing_msg: Optional[dict] = None
        self._last_typing_sent: float = 0.0

        # Scroll physics state driven by ztos._Finger
        self._v_vel = 0.0
        self._v_last = 0.0
        self._v_ticker = ztos._Ticker(self, self._v_fling_step)

        # Build custom flat layout directly on self.layout()
        root_layout = self.layout()
        # Hide unused default viewport
        self.viewport.hide()

        # Compact flat Metro chat header
        self._hdr = QWidget()
        self._hdr.setFixedHeight(62)
        hdr_l = QHBoxLayout(self._hdr)
        hdr_l.setContentsMargins(16, 8, 12, 6)
        hdr_l.setSpacing(8)

        title_col = QVBoxLayout()
        title_col.setContentsMargins(0, 0, 0, 0)
        title_col.setSpacing(0)
        self._caps_lbl = QLabel((subtitle or ztos._caps()).upper())
        self._caps_lbl.setFont(ztos._font(ztos.FONT_SEMIBOLD, 11))
        self._title_lbl = QLabel(title)
        self._title_lbl.setFont(ztos._font(ztos.FONT_SEMILIGHT, 26))
        title_col.addWidget(self._caps_lbl)
        title_col.addWidget(self._title_lbl)
        hdr_l.addLayout(title_col, 1)

        self._btn_pins = QPushButton("pins")
        self._btn_pins.setFixedHeight(32)
        self._btn_pins.clicked.connect(self._open_pins)
        hdr_l.addWidget(self._btn_pins)
        root_layout.addWidget(self._hdr)

        # 1px structural divider
        self._div_top = QWidget()
        self._div_top.setFixedHeight(1)
        root_layout.addWidget(self._div_top)

        # Virtualized message list
        self.msg_list = VirtualMessageList(state, theme, channel_id, self)
        self.msg_list.media_tapped.connect(self._open_media)
        self.msg_list.message_held.connect(self._on_message_held)
        self.msg_list.load_older_requested.connect(self._load_older)
        root_layout.addWidget(self.msg_list, 1)

        # Typing indicator
        self._typing_lbl = QLabel("")
        self._typing_lbl.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        self._typing_lbl.setContentsMargins(16, 2, 16, 2)
        self._typing_lbl.hide()
        root_layout.addWidget(self._typing_lbl)

        # Reply / Edit banner
        self._ctx_bar = QWidget()
        ctx_l = QHBoxLayout(self._ctx_bar)
        ctx_l.setContentsMargins(14, 4, 10, 4)
        self._ctx_lbl = QLabel("")
        self._ctx_lbl.setFont(ztos._font(ztos.FONT_SEMIBOLD, 12))
        ctx_l.addWidget(self._ctx_lbl, 1)
        btn_cancel_ctx = QPushButton("x")
        btn_cancel_ctx.setFixedSize(28, 24)
        btn_cancel_ctx.clicked.connect(self._clear_context)
        ctx_l.addWidget(btn_cancel_ctx)
        self._ctx_bar.hide()
        root_layout.addWidget(self._ctx_bar)

        # Bottom message composer (sharp 0px Metro)
        self._composer = QWidget()
        comp_l = QHBoxLayout(self._composer)
        comp_l.setContentsMargins(10, 8, 10, 10)
        comp_l.setSpacing(8)
        self._input = QLineEdit()
        self._input.setPlaceholderText(f"message {title}...")
        self._input.setFixedHeight(38)
        self._input.returnPressed.connect(self._send)
        self._input.textChanged.connect(self._on_typing)
        comp_l.addWidget(self._input, 1)

        self._btn_send = QPushButton("send")
        self._btn_send.setProperty("accent", True)
        self._btn_send.setFixedHeight(38)
        self._btn_send.clicked.connect(self._send)
        comp_l.addWidget(self._btn_send)
        root_layout.addWidget(self._composer)

        # Signals
        self.state.messages_updated.connect(self._on_messages_updated)
        self.state.typing_updated.connect(self._on_typing_updated)
        self.theme.changed.connect(self._apply_theme)
        self._apply_theme()

    def _apply_theme(self):
        self._caps_lbl.setStyleSheet(f"color: {self.theme.accent_hex};")
        self._title_lbl.setStyleSheet(f"color: {self.theme.fg};")
        self._div_top.setStyleSheet(f"background: {self.theme.divider};")
        self._typing_lbl.setStyleSheet(f"color: {self.theme.accent_hex};")
        self._ctx_bar.setStyleSheet(f"background: {self.theme.surface};")
        self._ctx_lbl.setStyleSheet(f"color: {self.theme.accent_hex};")
        self._composer.setStyleSheet(f"background: {self.theme.bg_alt}; border-top: 1px solid {self.theme.divider};")

    def shown(self):
        self.state.open_channel(self.channel_id, self.guild_id)
        msgs = self.state.messages.get(self.channel_id, [])
        self.msg_list.set_messages(msgs)

    def back(self) -> bool:
        self._stop()
        self.msg_list.cleanup()
        self.state.close_channel(self.channel_id)
        ztos.osk(False)
        try:
            self.state.messages_updated.disconnect(self._on_messages_updated)
            self.state.typing_updated.disconnect(self._on_typing_updated)
            self.theme.changed.disconnect(self._apply_theme)
        except Exception:
            pass
        QTimer.singleShot(500, self.deleteLater)
        return False

    # ---- Virtualized scroll hooks for ztos._Finger ----

    def _max(self) -> float:
        return self.msg_list.max_scroll()

    def _raw_scroll(self) -> float:
        s, top = self.msg_list.scroll_value(), self._max()
        return s / 0.4 if s < 0 else top + (s - top) / 0.4 if s > top else s

    def _drag_to(self, raw: float):
        self.msg_list.cancel_press()
        top = self._max()
        s = raw * 0.4 if raw < 0 else top + (raw - top) * 0.4 if raw > top else raw
        self.msg_list.set_scroll(s)

    def _fling(self, v: float):
        self.msg_list.cancel_press()
        self._v_vel = v
        self._v_last = ztos._now()
        self._v_ticker.start()

    def _flinging(self) -> bool:
        return self._v_ticker.active()

    def _stop(self):
        self._v_ticker.stop()
        self._v_vel = 0.0

    def _gl_begin(self):
        pass

    def _gl_end(self):
        pass

    def _v_fling_step(self, now: float) -> bool:
        dt = min(50.0, now - self._v_last)
        self._v_last = now
        top = self._max()
        s = self.msg_list.scroll_value() + self._v_vel * dt
        bound = 0.0 if s < 0 else top if s > top else s
        going = True
        if bound != s:
            self._v_vel *= math.exp(-dt / 35.0)
            s += (bound - s) * (1 - math.exp(-dt / 110.0))
            if abs(self._v_vel) < 0.05 and abs(bound - s) < 0.5:
                s, going = bound, False
        else:
            self._v_vel *= math.exp(-dt / 350.0)
            going = abs(self._v_vel) >= 0.02
        self.msg_list.set_scroll(s)
        return going

    # ---- Actions ----

    def _on_messages_updated(self, cid: str):
        if cid == self.channel_id:
            self.msg_list.set_messages(self.state.messages.get(cid, []))

    def _on_typing_updated(self, cid: str):
        if cid != self.channel_id:
            return
        txt = self.state.typing_text(cid)
        if txt:
            self._typing_lbl.setText(txt)
            self._typing_lbl.show()
        else:
            self._typing_lbl.hide()

    def _load_older(self):
        msgs = self.state.messages.get(self.channel_id, [])
        if not msgs:
            self.msg_list.set_loading_older_done()
            return
        oldest_id = msgs[0].get("id")
        self.busy(True)

        def done(_added: int):
            self.busy(False)
            self.msg_list.set_messages(self.state.messages.get(self.channel_id, []), preserve_scroll=True)
            self.msg_list.set_loading_older_done()

        self.state.fetch_messages(self.channel_id, before=oldest_id, on_complete=done)

    def _on_typing(self, text: str):
        now = time.monotonic()
        if text.strip() and now - self._last_typing_sent > 6.0:
            self._last_typing_sent = now
            self.state.trigger_typing(self.channel_id)

    def _send(self):
        text = self._input.text().strip()
        if not text:
            return
        ztos.haptic("tick")
        if self._editing_msg is not None:
            self.state.edit_message(self.channel_id, self._editing_msg["id"], text)
        else:
            reply_id = self._reply_to["id"] if self._reply_to else None
            self.state.send_message(self.channel_id, text, reply_to=reply_id)
        self._input.clear()
        self._clear_context()

    def _clear_context(self):
        self._reply_to = None
        self._editing_msg = None
        self._ctx_bar.hide()

    def _on_message_held(self, msg: dict, _pos: QPoint):
        me_id = self.state.current_user.get("id")
        author = msg.get("author") or {}
        is_me = bool(me_id and author.get("id") == me_id)

        def do_reply():
            self._editing_msg = None
            self._reply_to = msg
            who = author.get("global_name") or author.get("username") or "message"
            self._ctx_lbl.setText(f"replying to {who}")
            self._ctx_bar.show()
            self._input.setFocus()

        def do_copy():
            cb = QGuiApplication.clipboard()
            if cb is not None:
                cb.setText(msg.get("content") or "")

        items = [("reply", do_reply), ("copy text", do_copy)]
        if is_me:
            def do_edit():
                self._reply_to = None
                self._editing_msg = msg
                self._ctx_lbl.setText("editing message")
                self._ctx_bar.show()
                self._input.setText(msg.get("content") or "")
                self._input.setFocus()

            def do_delete():
                ztos.message(
                    "Delete message?",
                    "This message will be permanently removed.",
                    ["delete", "cancel"],
                    lambda idx: self.state.delete_message(self.channel_id, msg["id"]) if idx == 0 else None,
                )

            items.append(("edit", do_edit))
            items.append(("delete", do_delete))

        ztos.menu(self._hdr, items)

    def _open_pins(self):
        ztos.haptic("tap")
        self.app_ref.push(PinnedMessagesPage(self.state, self.channel_id, self._title_lbl.text()))

    def _open_media(self, item: MediaItem):
        self.msg_list.pause_all_gifs()
        if item.kind == "video" or (item.kind == "gif" and item.is_mp4_gif):
            page = VideoPlayerPage(item, self.theme, loop=(item.kind == "gif"), on_close=self.app_ref.pop)
            self.app_ref.push(page)
        else:
            page = LightboxPage(item, self.state.media, self.theme, on_close=self.app_ref.pop)
            self.app_ref.push(page)
