# SPDX-License-Identifier: GPL-2.0-or-later
"""Virtualized Metro Chat View and Forward Picker for ztOS Telegram.

Renders only visible messages in the viewport with cached item heights, drives
scroll physics directly from ztos._Finger, supports TDLib formattedText
entities, replies, forwards, inline photo/GIF/video/sticker rendering, and
smooth 60fps scrolling on mobile ARM hardware.
"""
from __future__ import annotations

import math
import re
import time
from typing import Dict, List, Optional, Tuple

from PySide6.QtCore import QEvent, QPoint, QPointF, QRectF, Qt, QTimer, Signal
from PySide6.QtGui import (
    QColor,
    QFontMetricsF,
    QGuiApplication,
    QImage,
    QPainter,
    QPen,
    QPolygonF,
)
from PySide6.QtWidgets import (
    QHBoxLayout,
    QLabel,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

import ztos
from media_views import (
    InlineAnimationController,
    LightboxPage,
    MediaItem,
    VideoPlayerPage,
    extract_media_item,
    format_bytes,
    format_duration,
)
from state import (
    TelegramState,
    chat_kind,
    format_message_time,
    message_preview_text,
    message_text_obj,
    user_display_name,
)
from theme import ThemeManager

FONT_MONO = ["DejaVu Sans Mono", "Liberation Mono", "monospace"]
URL_OR_MENTION_RE = re.compile(r"(?P<url>https?://[^\s<>]+)|(?P<mention>@[a-zA-Z0-9_]{3,})")


def initials(name: str) -> str:
    parts = [p for p in (name or "?").split() if p]
    if not parts:
        return "?"
    if len(parts) == 1:
        return parts[0][:2].upper()
    return (parts[0][0] + parts[1][0]).upper()


def _styled_font(
    base_size: float,
    bold: bool = False,
    italic: bool = False,
    underline: bool = False,
    strike: bool = False,
    mono: bool = False,
):
    fam = FONT_MONO if mono else (ztos.FONT_SEMIBOLD if bold else ztos.FONT_REGULAR)
    f = ztos._font(fam, base_size)
    if bold:
        f.setBold(True)
    if italic:
        f.setItalic(True)
    if underline:
        f.setUnderline(True)
    if strike:
        f.setStrikeOut(True)
    return f


def _utf16_to_py_offsets(text: str) -> List[int]:
    """Map UTF-16 code unit index -> Python str index for accurate TDLib entities."""
    mapping = [0]
    for i, ch in enumerate(text):
        units = 2 if ord(ch) > 0xFFFF else 1
        mapping.append(i + 1)
        if units == 2:
            mapping.append(i + 1)
    return mapping


def _layout_formatted_text(text_obj: dict, msg_id: int, max_w: float) -> Tuple[List[dict], int]:
    """Lay out TDLib formattedText (or plain text with URL/@mention detection) into wrapped lines."""
    text = str((text_obj or {}).get("text") or "")
    if not text:
        return [], 0

    entities = list((text_obj or {}).get("entities") or [])
    u16_map = _utf16_to_py_offsets(text)
    max_u16 = len(u16_map) - 1

    # Build character-level style tags from TDLib entities
    char_styles: List[dict] = [{} for _ in range(len(text))]
    spoiler_ranges: List[Tuple[int, int]] = []
    for ent in entities:
        etype = ((ent.get("type") or {}).get("@type") or "")
        off = max(0, min(max_u16, int(ent.get("offset") or 0)))
        length = max(0, int(ent.get("length") or 0))
        end_u16 = min(max_u16, off + length)
        s_idx = u16_map[off]
        e_idx = u16_map[end_u16]
        if e_idx <= s_idx:
            continue
        if etype == "textEntityTypeSpoiler":
            spoiler_ranges.append((s_idx, e_idx))
        for i in range(s_idx, e_idx):
            st = char_styles[i]
            if etype == "textEntityTypeBold":
                st["bold"] = True
            elif etype == "textEntityTypeItalic":
                st["italic"] = True
            elif etype == "textEntityTypeUnderline":
                st["underline"] = True
            elif etype == "textEntityTypeStrikethrough":
                st["strike"] = True
            elif etype in ("textEntityTypeCode", "textEntityTypePre", "textEntityTypePreCode"):
                st["mono"] = True
                if etype != "textEntityTypeCode":
                    st["codeblock"] = True
            elif etype in ("textEntityTypeUrl", "textEntityTypeTextUrl", "textEntityTypeEmailAddress"):
                st["url"] = True
                st["underline"] = True
            elif etype in ("textEntityTypeMention", "textEntityTypeHashtag", "textEntityTypeBotCommand", "textEntityTypeCashtag"):
                st["mention"] = True
            elif etype == "textEntityTypeSpoiler":
                st["spoiler"] = True

    # Fallback regex detection when TDLib hasn't populated entities (e.g. optimistic/demo text)
    if not entities:
        for m in URL_OR_MENTION_RE.finditer(text):
            key = "url" if m.lastgroup == "url" else "mention"
            for i in range(m.start(), m.end()):
                char_styles[i][key] = True
                if key == "url":
                    char_styles[i]["underline"] = True

    visual_lines: List[dict] = []
    total_h = 0
    spoiler_idx = 0
    pos = 0
    for raw_line in text.split("\n"):
        line_len = len(raw_line)
        line_end = pos + line_len
        if line_len == 0:
            visual_lines.append({"h": 12, "codeblock": False, "tokens": []})
            total_h += 12
            pos += 1
            continue

        is_cb = all(char_styles[i].get("codeblock") for i in range(pos, line_end))
        base_size = 12.5 if is_cb else 14.0
        base_fm = QFontMetricsF(_styled_font(base_size, mono=is_cb))
        line_h = max(18 if is_cb else 20, int(math.ceil(base_fm.height())) + 3)
        avail = max(40.0, max_w - (14.0 if is_cb else 0.0))

        # Group contiguous characters sharing identical style into runs
        runs: List[Tuple[str, dict]] = []
        r_start = pos
        for i in range(pos + 1, line_end + 1):
            if i == line_end or char_styles[i] != char_styles[r_start]:
                runs.append((text[r_start:i], char_styles[r_start]))
                r_start = i

        raw_tokens: List[tuple] = []
        for r_text, st in runs:
            if st.get("spoiler"):
                fm = QFontMetricsF(_styled_font(base_size))
                skey = f"{msg_id}:sp:{spoiler_idx}"
                spoiler_idx += 1
                raw_tokens.append(("spoiler", r_text, fm.horizontalAdvance(r_text) + 6.0, skey, st))
                continue
            f = _styled_font(
                base_size,
                bold=st.get("bold", False),
                italic=st.get("italic", False),
                underline=st.get("underline", False),
                strike=st.get("strike", False),
                mono=st.get("mono", False),
            )
            fm = QFontMetricsF(f)
            if st.get("mono") and not is_cb:
                raw_tokens.append(("code", r_text, fm.horizontalAdvance(r_text) + 8.0, st))
                continue
            for piece in re.findall(r"\S+|\s+", r_text):
                pw = fm.horizontalAdvance(piece)
                if pw > avail and len(piece) > 8:
                    # Break very long URLs/tokens safely across lines
                    chunk = piece
                    while chunk:
                        cut = len(chunk)
                        while cut > 1 and fm.horizontalAdvance(chunk[:cut]) > avail:
                            cut = max(1, cut - 4)
                        sub = chunk[:cut]
                        raw_tokens.append(("text", sub, fm.horizontalAdvance(sub), st))
                        chunk = chunk[cut:]
                else:
                    raw_tokens.append(("text", piece, pw, st))

        cur: List[tuple] = []
        cur_w = 0.0
        for tok in raw_tokens:
            tw = tok[2]
            if cur and cur_w + tw > avail:
                visual_lines.append({"h": line_h, "codeblock": is_cb, "tokens": cur})
                total_h += line_h
                cur = []
                cur_w = 0.0
                if tok[0] == "text" and tok[1].isspace():
                    continue
            if tok[0] == "text" and cur and cur[-1][0] == "text" and cur[-1][3] == tok[3]:
                prev = cur[-1]
                cur[-1] = ("text", prev[1] + tok[1], prev[2] + tok[2], prev[3])
            else:
                cur.append(tok)
            cur_w += tw
        if cur:
            visual_lines.append({"h": line_h, "codeblock": is_cb, "tokens": cur})
            total_h += line_h

        pos = line_end + 1

    return visual_lines, max(20, total_h)


class VirtualMessageList(QWidget):
    """Virtualized message canvas: paints only visible messages with cached heights."""

    media_tapped = Signal(object)       # MediaItem
    message_held = Signal(dict, QPoint) # (msg, global_pos)
    load_older_requested = Signal()

    def __init__(self, state: TelegramState, theme: ThemeManager, chat_id: int, parent=None):
        super().__init__(parent)
        self.state = state
        self.theme = theme
        self.chat_id = chat_id

        self._messages: List[dict] = []
        self._msg_by_id: Dict[int, dict] = {}
        self._heights: Dict[Tuple, int] = {}
        self._rich_cache: Dict[Tuple, Tuple[List[dict], int]] = {}
        self._offsets: List[int] = []
        self._total_h: int = 0
        self._scroll: float = 0.0
        self._stick_bottom: bool = True
        self._loading_older: bool = False

        self._media_hits: List[Tuple[QRectF, MediaItem, int]] = []
        self._spoiler_hits: List[Tuple[QRectF, str]] = []
        self._msg_hits: List[Tuple[QRectF, dict]] = []
        self._manual_loaded: set[int] = set()
        self._revealed_spoilers: set[str] = set()
        self._anim_overlays: Dict[str, InlineAnimationController] = {}

        self._press_pos: Optional[QPointF] = None
        self._press_global: Optional[QPoint] = None
        self._hold_timer = QTimer(self, singleShot=True, interval=ztos.HOLD_MS)
        self._hold_timer.timeout.connect(self._on_hold)
        self._held_fired = False

        self.setAttribute(Qt.WA_OpaquePaintEvent, True)
        self._repaint_timer = QTimer(self, singleShot=True, interval=50)
        self._repaint_timer.timeout.connect(self.update)
        self.state.media.image_ready.connect(self._on_media_ready)
        self.state.media.file_progress_changed.connect(self._on_file_prog)
        self.theme.changed.connect(self.update)

    def _on_media_ready(self, _key: str, _img: QImage):
        if not self._repaint_timer.isActive():
            self._repaint_timer.start()

    def _on_file_prog(self, _fid: int):
        if not self._repaint_timer.isActive():
            self._repaint_timer.start()

    def set_messages(self, messages: List[dict], preserve_scroll: bool = False):
        old_total = self._total_h
        was_at_bottom = self._stick_bottom or (self.max_scroll() - self._scroll < 32)
        self._messages = list(messages)
        self._msg_by_id = {int(m.get("id") or 0): m for m in self._messages if m.get("id")}
        self._recompute_layout()
        if preserve_scroll and not was_at_bottom:
            delta = self._total_h - old_total
            self._scroll = max(0.0, self._scroll + delta)
        elif was_at_bottom:
            self._scroll = self.max_scroll()
            self._stick_bottom = True
        else:
            self._scroll = min(self._scroll, self.max_scroll())
        self._sync_anim_overlays()
        self.update()

    def max_scroll(self) -> float:
        return max(0.0, float(self._total_h - self.height()))

    def scroll_value(self) -> float:
        return self._scroll

    def cancel_press(self):
        """Cancel any pending tap or long-press hold (e.g. when scroll drag starts)."""
        self._hold_timer.stop()
        self._press_pos = None
        self._press_global = None
        self._held_fired = False

    def set_scroll(self, y: float):
        if abs(y - self._scroll) > 0.5:
            self.cancel_press()
        self._scroll = y
        self._stick_bottom = (self.max_scroll() - y) < 18.0
        if y < -28.0 and not self._loading_older and self._messages:
            self._loading_older = True
            self.load_older_requested.emit()
        self._sync_anim_overlays()
        self.update()

    def set_loading_older_done(self):
        self._loading_older = False
        self.update()

    def resizeEvent(self, ev):
        super().resizeEvent(ev)
        self._heights.clear()
        self._rich_cache.clear()
        self._recompute_layout()
        if self._stick_bottom:
            self._scroll = self.max_scroll()
        else:
            self._scroll = min(self._scroll, self.max_scroll())
        self._sync_anim_overlays()

    def _has_reply(self, msg: dict) -> bool:
        return bool(msg.get("reply_to") or msg.get("reply_to_message_id"))

    def _has_forward(self, msg: dict) -> bool:
        return bool(msg.get("forward_info"))

    def _sender_key(self, msg: dict) -> str:
        sid = msg.get("sender_id") or {}
        if sid.get("@type") == "messageSenderUser":
            return f"u:{sid.get('user_id', 0)}"
        if sid.get("@type") == "messageSenderChat":
            return f"c:{sid.get('chat_id', 0)}"
        return "me" if msg.get("is_outgoing") else ""

    def _is_grouped(self, idx: int) -> bool:
        if idx <= 0 or idx >= len(self._messages):
            return False
        cur = self._messages[idx]
        if self._has_reply(cur) or self._has_forward(cur):
            return False
        prev = self._messages[idx - 1]
        s1 = self._sender_key(prev)
        s2 = self._sender_key(cur)
        if not s1 or s1 != s2:
            return False
        dt = int(cur.get("date") or 0) - int(prev.get("date") or 0)
        return 0 <= dt <= 300

    def _get_rich_layout(self, msg: dict, text_w: int) -> Tuple[List[dict], int]:
        tobj = message_text_obj(msg)
        txt = str(tobj.get("text") or "")
        if not txt:
            return [], 0
        key = (int(msg.get("id") or 0), text_w, hash(txt), len(tobj.get("entities") or []))
        cached = self._rich_cache.get(key)
        if cached is not None:
            return cached
        res = _layout_formatted_text(tobj, int(msg.get("id") or 0), float(text_w))
        if len(self._rich_cache) > 250:
            self._rich_cache.clear()
        self._rich_cache[key] = res
        return res

    def _media_box_size(self, item: MediaItem, max_w: int) -> Tuple[int, int]:
        if item.kind == "sticker":
            return 136, 136
        max_w = min(max_w, 268)
        if item.kind == "video":
            return max_w, 138
        if item.width > 0 and item.height > 0:
            ratio = item.height / float(item.width)
            w = min(max_w, item.width)
            h = max(72, min(210, int(w * ratio)))
            return w, h
        return max_w, 148

    def _show_avatar_column(self) -> bool:
        chat = self.state.chats.get(self.chat_id)
        return chat_kind(chat) != "dm"

    def _measure_message(self, idx: int, width: int) -> int:
        msg = self._messages[idx]
        grouped = self._is_grouped(idx)
        tobj = message_text_obj(msg)
        txt = str(tobj.get("text") or "")
        item = extract_media_item(msg)
        has_reply = self._has_reply(msg)
        has_fwd = self._has_forward(msg)
        show_av = self._show_avatar_column()
        key = (
            int(msg.get("id") or 0),
            width,
            hash(txt),
            item.kind if item else "",
            bool(msg.get("edit_date")),
            has_reply,
            has_fwd,
            grouped,
            show_av,
        )
        cached = self._heights.get(key)
        if cached is not None:
            return cached

        left_pad = 54 if show_av else 22
        text_w = max(80, width - left_pad - 14)
        h = 3 if grouped else (26 + (22 if has_reply else 0) + (18 if has_fwd else 0))
        if item is not None:
            _, mh = self._media_box_size(item, text_w)
            h += mh + 6
        if txt:
            _, bh = self._get_rich_layout(msg, text_w)
            h += bh + 4
        if not txt and item is None:
            h += 22
        if grouped:
            h = max(h + 4, 24)
        else:
            min_h = (48 if show_av else 40) + (22 if has_reply else 0) + (18 if has_fwd else 0)
            h = max(h + 10, min_h)
        self._heights[key] = h
        return h

    def _recompute_layout(self):
        w = max(200, self.width())
        y = 32
        offsets = []
        for idx in range(len(self._messages)):
            offsets.append(y)
            y += self._measure_message(idx, w)
        self._offsets = offsets
        self._total_h = y + 12

    def _visible_range(self) -> Tuple[int, int]:
        n = len(self._messages)
        if n == 0:
            return 0, 0
        top = self._scroll
        bot = self._scroll + self.height()
        lo, hi = 0, n - 1
        first = n
        while lo <= hi:
            mid = (lo + hi) // 2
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

    def _sync_anim_overlays(self):
        """Auto-play MPEG4/GIF animations in viewport and pause off-screen."""
        if not self.state.auto_play_gifs:
            for ctrl in self._anim_overlays.values():
                ctrl.set_in_viewport(False)
                ctrl.hide()
            return

        first, last = self._visible_range()
        w = max(200, self.width())
        show_av = self._show_avatar_column()
        left_pad = 54 if show_av else 22
        text_w = max(80, w - left_pad - 14)
        active_keys = set()

        for idx in range(first, last):
            msg = self._messages[idx]
            item = extract_media_item(msg)
            if item is None or item.kind != "animation":
                continue
            grouped = self._is_grouped(idx)
            y = self._offsets[idx] - self._scroll + (
                3 if grouped else (26 + (22 if self._has_reply(msg) else 0) + (18 if self._has_forward(msg) else 0))
            )
            mw, mh = self._media_box_size(item, text_w)
            key = str(msg.get("id") or idx)
            in_view = (y + mh > 0) and (y < self.height())
            if in_view:
                active_keys.add(key)
                ctrl = self._anim_overlays.get(key)
                if ctrl is None:
                    ctrl = InlineAnimationController(item, self.state.media, self.theme, self)
                    ctrl.clicked.connect(lambda it=item: self.media_tapped.emit(it))
                    self._anim_overlays[key] = ctrl
                ctrl.setGeometry(left_pad, int(round(y)), mw, mh)
                ctrl.show()
                ctrl.set_in_viewport(True)

        for key, ctrl in list(self._anim_overlays.items()):
            if key not in active_keys:
                ctrl.set_in_viewport(False)
                ctrl.hide()

    def pause_all_animations(self):
        for ctrl in self._anim_overlays.values():
            ctrl.set_in_viewport(False)
            ctrl.hide()

    def cleanup(self):
        self._hold_timer.stop()
        self._repaint_timer.stop()
        for ctrl in self._anim_overlays.values():
            ctrl.cleanup()
            ctrl.deleteLater()
        self._anim_overlays.clear()
        self._heights.clear()
        self._rich_cache.clear()
        self._messages.clear()
        self._msg_by_id.clear()
        try:
            self.state.media.image_ready.disconnect(self._on_media_ready)
            self.state.media.file_progress_changed.disconnect(self._on_file_prog)
            self.theme.changed.disconnect(self.update)
        except Exception:
            pass

    def paintEvent(self, ev):
        p = QPainter(self)
        p.setRenderHint(QPainter.TextAntialiasing, True)
        bg = QColor(self.theme.bg)
        p.fillRect(self.rect(), bg)

        self._media_hits.clear()
        self._spoiler_hits.clear()
        self._msg_hits.clear()

        w = self.width()
        show_av = self._show_avatar_column()
        left_pad = 54 if show_av else 22
        text_w = max(80, w - left_pad - 14)

        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        surface = QColor(self.theme.surface)
        divider = QColor(self.theme.divider)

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
        chat = self.state.chats.get(self.chat_id) or {}
        last_read_out = int(chat.get("last_read_outbox_message_id") or 0)

        f_author = ztos._font(ztos.FONT_SEMIBOLD, 14)
        f_time = ztos._font(ztos.FONT_REGULAR, 11)
        f_meta = ztos._font(ztos.FONT_SEMIBOLD, 11)

        for idx in range(first, last):
            msg = self._messages[idx]
            mid = int(msg.get("id") or 0)
            grouped = self._is_grouped(idx)
            next_grouped = self._is_grouped(idx + 1)
            y0 = self._offsets[idx] - self._scroll
            h = self._measure_message(idx, w)
            row_rect = QRectF(0, y0, w, h)
            self._msg_hits.append((row_rect, msg))

            is_out = bool(msg.get("is_outgoing"))
            if is_out:
                top_pad = 0 if grouped else 4
                bot_pad = 0 if next_grouped else 4
                p.fillRect(QRectF(0, y0 + top_pad, w, max(2, h - top_pad - bot_pad)), self.theme.outgoing_bg)
                p.fillRect(QRectF(0, y0 + top_pad, 3, max(2, h - top_pad - bot_pad)), accent)

            if grouped:
                cy = y0 + 3
            else:
                by = y0
                if self._has_forward(msg):
                    fwd = msg.get("forward_info") or {}
                    origin_lbl = str(fwd.get("origin_label") or "Forwarded message")
                    origin = fwd.get("origin") or {}
                    otype = origin.get("@type") or ""
                    if otype == "messageOriginUser":
                        origin_lbl = user_display_name(self.state.users.get(int(origin.get("sender_user_id") or 0)))
                    elif otype == "messageOriginHiddenUser":
                        origin_lbl = str(origin.get("sender_name") or origin_lbl)
                    elif otype == "messageOriginChat":
                        oc = self.state.chats.get(int(origin.get("sender_chat_id") or 0))
                        if oc:
                            origin_lbl = str(oc.get("title") or origin_lbl)
                    p.setFont(f_time)
                    p.setPen(accent)
                    p.drawText(QRectF(left_pad, by + 3, text_w, 16), Qt.AlignVCenter | Qt.AlignLeft, f"forwarded from {origin_lbl}")
                    by += 18

                if self._has_reply(msg):
                    r_obj = msg.get("reply_to") or {}
                    ref_id = int(r_obj.get("message_id") or msg.get("reply_to_message_id") or 0)
                    ref = self._msg_by_id.get(ref_id)
                    p.fillRect(QRectF(left_pad, by + 4, 2, 16), accent)
                    if ref is not None:
                        r_name = self.state.sender_name(ref) or "Message"
                        r_txt = message_preview_text(ref)
                        p.setFont(f_meta)
                        p.setPen(accent)
                        rn_w = min(110.0, QFontMetricsF(f_meta).horizontalAdvance(r_name) + 6)
                        p.drawText(QRectF(left_pad + 6, by + 3, rn_w, 18), Qt.AlignVCenter | Qt.AlignLeft, r_name)
                        p.setFont(f_time)
                        p.setPen(fg_dim)
                        elided = QFontMetricsF(f_time).elidedText(r_txt, Qt.ElideRight, max(20.0, text_w - rn_w - 10))
                        p.drawText(QRectF(left_pad + 6 + rn_w + 4, by + 3, max(20.0, text_w - rn_w - 10), 18), Qt.AlignVCenter | Qt.AlignLeft, elided)
                    else:
                        p.setFont(f_time)
                        p.setPen(fg_dim)
                        p.drawText(QRectF(left_pad + 6, by + 3, text_w, 18), Qt.AlignVCenter | Qt.AlignLeft, "reply")
                    by += 22

                sender = self.state.sender_name(msg) or ("You" if is_out else chat.get("title") or "Message")
                if show_av:
                    av_rect = QRectF(14, by + 6, 32, 32)
                    su = self.state.sender_user(msg)
                    av_file = ((su or {}).get("profile_photo") or {}).get("small")
                    av_img = self.state.media.request_file_image(av_file, 64, 64, auto_download=True) if av_file else None
                    if av_img is not None and not av_img.isNull():
                        p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                        p.drawImage(av_rect, av_img)
                    else:
                        p.fillRect(av_rect, accent if is_out else surface)
                        p.setPen(QColor("#ffffff") if is_out else fg)
                        p.setFont(f_meta)
                        p.drawText(av_rect, Qt.AlignCenter, initials(sender))

                p.setFont(f_author)
                p.setPen(accent if is_out else fg)
                name_w = min(float(text_w - 78), QFontMetricsF(f_author).horizontalAdvance(sender) + 4)
                p.drawText(QRectF(left_pad, by + 5, name_w, 20), Qt.AlignVCenter | Qt.AlignLeft, sender)

                ts = format_message_time(int(msg.get("date") or 0))
                if msg.get("edit_date"):
                    ts = f"{ts} (edited)" if ts else "(edited)"
                if is_out:
                    ticks = "✓✓" if (last_read_out > 0 and mid <= last_read_out) else "✓"
                    ts = f"{ts}  {ticks}"
                p.setFont(f_time)
                p.setPen(accent if (is_out and last_read_out > 0 and mid <= last_read_out) else fg_dim)
                p.drawText(QRectF(left_pad + name_w + 6, by + 7, max(20, text_w - name_w - 6), 18), Qt.AlignVCenter | Qt.AlignLeft, ts)
                cy = by + 26

            # Inline media (photo / animation / video / sticker)
            item = extract_media_item(msg)
            if item is not None:
                mw, mh = self._media_box_size(item, text_w)
                mrect = QRectF(left_pad, cy, mw, mh)
                self._media_hits.append((mrect, item, mid))
                self._paint_media_box(p, mrect, item, mid, fg, fg_dim, accent, surface, divider)
                cy += mh + 6

            # Message text / caption
            tobj = message_text_obj(msg)
            if tobj.get("text"):
                vlines, bh = self._get_rich_layout(msg, text_w)
                ly = cy
                for vline in vlines:
                    lh = vline["h"]
                    lx = float(left_pad)
                    if vline["codeblock"]:
                        p.fillRect(QRectF(left_pad, ly, text_w, lh), surface)
                        p.fillRect(QRectF(left_pad, ly, 2, lh), accent)
                        lx += 8.0
                    for tok in vline["tokens"]:
                        tkind = tok[0]
                        if tkind == "text":
                            _, tstr, tw, st = tok
                            f_tok = _styled_font(
                                12.5 if vline["codeblock"] else 14.0,
                                bold=st.get("bold", False),
                                italic=st.get("italic", False),
                                underline=st.get("underline", False),
                                strike=st.get("strike", False),
                                mono=st.get("mono", False),
                            )
                            p.setFont(f_tok)
                            if st.get("url") or st.get("mention"):
                                p.setPen(accent)
                            else:
                                p.setPen(fg)
                            p.drawText(QRectF(lx, ly, tw + 6, lh), Qt.AlignVCenter | Qt.AlignLeft, tstr)
                            lx += tw
                        elif tkind == "code":
                            _, cstr, cw, _st = tok
                            crect = QRectF(lx, ly + 1, cw, lh - 2)
                            p.fillRect(crect, surface)
                            p.setPen(fg)
                            p.setFont(_styled_font(12.5, mono=True))
                            p.drawText(crect, Qt.AlignCenter, cstr)
                            lx += cw + 2.0
                        elif tkind == "spoiler":
                            _, inner, sw, skey, st = tok
                            srect = QRectF(lx, ly + 1, sw, lh - 2)
                            self._spoiler_hits.append((srect, skey))
                            if skey in self._revealed_spoilers:
                                p.fillRect(srect, surface)
                                p.setPen(fg)
                                p.setFont(_styled_font(14.0))
                                p.drawText(srect, Qt.AlignCenter, inner)
                            else:
                                p.fillRect(srect, divider)
                            lx += sw + 2.0
                    ly += lh
                cy += bh + 4
            elif item is None:
                p.setFont(_styled_font(13.0, italic=True))
                p.setPen(fg_dim)
                p.drawText(QRectF(left_pad, cy, text_w, 20), Qt.AlignVCenter | Qt.AlignLeft, message_preview_text(msg))

            if not next_grouped:
                p.setPen(QPen(divider, 1))
                p.drawLine(QPointF(left_pad, y0 + h - 1), QPointF(w - 12, y0 + h - 1))

        p.end()

    def _paint_media_box(
        self,
        p: QPainter,
        mrect: QRectF,
        item: MediaItem,
        msg_id: int,
        fg: QColor,
        fg_dim: QColor,
        accent: QColor,
        surface: QColor,
        divider: QColor,
    ):
        if item.kind == "sticker":
            # Borderless inline sticker
            img = self.state.media.get_image_sync(item.demo_image_key) if item.demo_image_key else None
            if img is None:
                target_file = item.thumb_file_obj if item.is_animated_sticker else (item.file_obj or item.thumb_file_obj)
                if target_file:
                    img = self.state.media.request_file_image(target_file, int(mrect.width() * 2), int(mrect.height() * 2), auto_download=True)
            if img is not None and not img.isNull():
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(mrect, img)
            else:
                p.setPen(fg)
                p.setFont(ztos._font(ztos.FONT_REGULAR, 48))
                p.drawText(mrect, Qt.AlignCenter, item.sticker_emoji or "◈")
            if item.is_animated_sticker:
                tag = QRectF(mrect.right() - 40, mrect.bottom() - 18, 38, 16)
                p.fillRect(tag, QColor(0, 0, 0, 175))
                p.setPen(QColor("#ffffff"))
                p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 9))
                p.drawText(tag, Qt.AlignCenter, "ANIM")
            return

        if item.kind == "photo":
            img = self.state.media.get_image_sync(item.demo_image_key) if item.demo_image_key else None
            allow = self.state.auto_download_photos or (msg_id in self._manual_loaded)
            if img is None and item.file_obj:
                img = self.state.media.request_file_image(item.file_obj, int(mrect.width() * 2), int(mrect.height() * 2), auto_download=allow)
            if img is None and item.thumb_file_obj:
                img = self.state.media.request_file_image(item.thumb_file_obj, int(mrect.width() * 2), int(mrect.height() * 2), auto_download=allow)
            if img is None and item.minithumb_b64:
                img = self.state.media.decode_minithumbnail(f"msg:{msg_id}", item.minithumb_b64)

            if img is not None and not img.isNull():
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(mrect, img)
                p.setPen(QPen(divider, 1))
                p.drawRect(mrect)
            else:
                p.fillRect(mrect, surface)
                p.setPen(QPen(divider, 1))
                p.drawRect(mrect)
                p.setPen(fg_dim)
                p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
                lbl = "loading photo..." if allow else f"tap to download photo ({format_bytes(item.size_bytes)})"
                p.drawText(mrect, Qt.AlignCenter, lbl)
            return

        if item.kind == "animation":
            # InlineAnimationController draws over mrect when auto_play_gifs is on; draw static frame/badge underneath
            p.fillRect(mrect, surface)
            p.setPen(QPen(divider, 1))
            p.drawRect(mrect)
            img = self.state.media.request_file_image(item.thumb_file_obj, int(mrect.width() * 2), int(mrect.height() * 2), auto_download=True) if item.thumb_file_obj else None
            if img is None and item.minithumb_b64:
                img = self.state.media.decode_minithumbnail(f"anim:{msg_id}", item.minithumb_b64)
            if img is not None and not img.isNull():
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(mrect, img)
            badge = QRectF(mrect.x() + 6, mrect.y() + 6, 36, 18)
            p.fillRect(badge, QColor(0, 0, 0, 185))
            p.setPen(accent)
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 10))
            p.drawText(badge, Qt.AlignCenter, "GIF")
            return

        if item.kind == "video":
            p.fillRect(mrect, surface)
            if item.file_obj and self.state.auto_download_videos:
                self.state.media.request_file_download(item.file_obj, priority=10)
            thumb_img = self.state.media.request_file_image(item.thumb_file_obj, int(mrect.width() * 2), int(mrect.height() * 2), auto_download=True) if item.thumb_file_obj else None
            if thumb_img is None and item.minithumb_b64:
                thumb_img = self.state.media.decode_minithumbnail(f"vid:{msg_id}", item.minithumb_b64)
            if thumb_img is not None and not thumb_img.isNull():
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(mrect, thumb_img)

            p.fillRect(mrect, QColor(0, 0, 0, 95))
            p.setPen(QPen(divider, 1))
            p.drawRect(mrect)

            # Sharp 0px Metro play button
            play_box = QRectF(mrect.center().x() - 22, mrect.center().y() - 22, 44, 44)
            p.fillRect(play_box, accent)
            cx, cy = play_box.center().x(), play_box.center().y()
            tri = QPolygonF([QPointF(cx - 6, cy - 10), QPointF(cx - 6, cy + 10), QPointF(cx + 10, cy)])
            p.setBrush(QColor("#ffffff"))
            p.setPen(Qt.NoPen)
            p.drawPolygon(tri)
            p.setBrush(Qt.NoBrush)

            # Duration + file size overlay
            dur = format_duration(item.duration_s)
            sz = format_bytes(item.size_bytes)
            meta = " · ".join(x for x in (dur, sz) if x) or "video"
            tag = QRectF(mrect.x() + 6, mrect.bottom() - 24, min(mrect.width() - 12, 160), 18)
            p.fillRect(tag, QColor(0, 0, 0, 190))
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 10))
            p.drawText(tag.adjusted(6, 0, -6, 0), Qt.AlignVCenter | Qt.AlignLeft, meta)

    # ---- Touch & Hold Handling ----

    def event(self, ev):
        if ev.type() == QEvent.UngrabMouse:
            self.cancel_press()
        return super().event(ev)

    def leaveEvent(self, ev):
        self.cancel_press()
        super().leaveEvent(ev)

    def hideEvent(self, ev):
        self.cancel_press()
        super().hideEvent(ev)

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
                self._press_pos = None
        super().mouseMoveEvent(ev)

    def _on_hold(self):
        if self._press_pos is None:
            return
        for rect, msg in self._msg_hits:
            if rect.contains(self._press_pos):
                self._held_fired = True
                ztos.haptic("heavy")
                self.message_held.emit(msg, self._press_global or QPoint())
                return

    def mouseReleaseEvent(self, ev):
        self._hold_timer.stop()
        if self._held_fired:
            self._held_fired = False
            self._press_pos = None
            return
        if ev.button() == Qt.LeftButton and self._press_pos is not None:
            d = ev.position() - self._press_pos
            self._press_pos = None
            if abs(d.x()) <= ztos.SLOP and abs(d.y()) <= ztos.SLOP:
                pt = ev.position()
                for rect, skey in self._spoiler_hits:
                    if rect.contains(pt):
                        if skey in self._revealed_spoilers:
                            self._revealed_spoilers.remove(skey)
                        else:
                            self._revealed_spoilers.add(skey)
                        self.update()
                        return
                for rect, item, mid in self._media_hits:
                    if rect.contains(pt):
                        if item.kind == "photo" and not self.state.auto_download_photos and mid not in self._manual_loaded:
                            self._manual_loaded.add(mid)
                            self.update()
                            return
                        ztos.haptic("tap")
                        self.media_tapped.emit(item)
                        return
        super().mouseReleaseEvent(ev)


class ForwardPickerPage(ztos.Page):
    """Metro picker to forward a message to any Telegram chat."""

    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager, from_chat_id: int, message_id: int):
        super().__init__("forward to")
        self.app_ref = app
        self.state = state
        self.theme = theme
        self.from_chat_id = from_chat_id
        self.message_id = message_id

        chats = self.state.sorted_chats("all")
        if not chats:
            self.text("No chats available.", size=14)
            return
        for chat in chats[:50]:
            cid = int(chat.get("id") or 0)
            title = str(chat.get("title") or "Chat")
            sub = "saved messages" if self.state.is_saved_messages(chat) else chat_kind(chat)
            self.entry(title, sub, on_tap=lambda c=cid: self._pick(c))

    def _pick(self, to_chat_id: int):
        ztos.haptic("click")
        self.state.forward_messages(self.from_chat_id, to_chat_id, [self.message_id])
        ztos.notify("Telegram", "Message forwarded")
        self.app_ref.pop()


class ChatPage(ztos.Page):
    """Virtualized Telegram Chat View integrated natively with ztos.Page."""

    def __init__(
        self,
        app: ztos.App,
        state: TelegramState,
        theme: ThemeManager,
        chat_id: int,
        title: str,
        subtitle: str = "",
    ):
        super().__init__(title, scroll=False, header=False)
        self.app_ref = app
        self.state = state
        self.theme = theme
        self.chat_id = chat_id
        self._reply_to: Optional[dict] = None
        self._editing_msg: Optional[dict] = None
        self._last_typing_sent: float = 0.0

        self._v_vel = 0.0
        self._v_last = 0.0
        self._v_ticker = ztos._Ticker(self, self._v_fling_step)

        root_layout = self.layout()
        self.viewport.hide()

        # Compact flat Metro header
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
        root_layout.addWidget(self._hdr)

        self._div_top = QWidget()
        self._div_top.setFixedHeight(1)
        root_layout.addWidget(self._div_top)

        self.msg_list = VirtualMessageList(state, theme, chat_id, parent=self)
        self.msg_list.media_tapped.connect(self._open_media)
        self.msg_list.message_held.connect(self._on_message_held)
        self.msg_list.load_older_requested.connect(self._load_older)
        root_layout.addWidget(self.msg_list, 1)

        self._typing_lbl = QLabel("")
        self._typing_lbl.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        self._typing_lbl.setContentsMargins(16, 2, 16, 2)
        self._typing_lbl.hide()
        root_layout.addWidget(self._typing_lbl)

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

        self._composer = QWidget()
        comp_l = QHBoxLayout(self._composer)
        comp_l.setContentsMargins(10, 8, 10, 10)
        comp_l.setSpacing(8)
        self._input = ztos._Field()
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

        self.state.messages_updated.connect(self._on_messages_updated)
        self.state.typing_updated.connect(self._on_typing_updated)
        self.state.chats_updated.connect(self._refresh_header)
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

    def _refresh_header(self):
        chat = self.state.chats.get(self.chat_id)
        if chat:
            self._title_lbl.setText(str(chat.get("title") or self._title_lbl.text()))
            sub = self.state.chat_subtitle(self.chat_id)
            if sub:
                self._caps_lbl.setText(sub.upper())

    def shown(self):
        self.state.open_chat(self.chat_id)
        self.msg_list.set_messages(self.state.messages.get(self.chat_id, []))

    def back(self) -> bool:
        self._stop()
        self.msg_list.cleanup()
        self.state.close_chat(self.chat_id)
        ztos.osk(False)
        try:
            self.state.messages_updated.disconnect(self._on_messages_updated)
            self.state.typing_updated.disconnect(self._on_typing_updated)
            self.state.chats_updated.disconnect(self._refresh_header)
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

    # ---- Message & Media Actions ----

    def _on_messages_updated(self, cid: int):
        if cid == self.chat_id:
            self.msg_list.set_messages(self.state.messages.get(cid, []))

    def _on_typing_updated(self, cid: int):
        if cid != self.chat_id:
            return
        txt = self.state.typing_text(cid)
        if txt:
            self._typing_lbl.setText(txt)
            self._typing_lbl.show()
        else:
            self._typing_lbl.hide()

    def _load_older(self):
        msgs = self.state.messages.get(self.chat_id, [])
        if not msgs:
            self.msg_list.set_loading_older_done()
            return
        oldest_id = int(msgs[0].get("id") or 0)
        self.busy(True)

        def done(_added: int):
            self.busy(False)
            self.msg_list.set_messages(self.state.messages.get(self.chat_id, []), preserve_scroll=True)
            self.msg_list.set_loading_older_done()

        self.state.fetch_messages(self.chat_id, from_message_id=oldest_id, limit=40, on_complete=done)

    def _on_typing(self, text: str):
        now = time.monotonic()
        if text.strip() and now - self._last_typing_sent > 5.0:
            self._last_typing_sent = now
            self.state.send_typing_action(self.chat_id)

    def _send(self):
        text = self._input.text().strip()
        if not text:
            return
        ztos.haptic("tick")
        if self._editing_msg is not None:
            self.state.edit_message(self.chat_id, int(self._editing_msg.get("id") or 0), text)
        else:
            reply_id = int(self._reply_to.get("id") or 0) if self._reply_to else None
            self.state.send_text_message(self.chat_id, text, reply_to_id=reply_id)
        self._input.clear()
        self._clear_context()

    def _clear_context(self):
        self._reply_to = None
        self._editing_msg = None
        self._ctx_bar.hide()

    def _on_message_held(self, msg: dict, _pos: QPoint):
        mid = int(msg.get("id") or 0)
        is_out = bool(msg.get("is_outgoing"))
        txt = str(message_text_obj(msg).get("text") or "")

        def do_reply():
            self._editing_msg = None
            self._reply_to = msg
            who = self.state.sender_name(msg) or "message"
            self._ctx_lbl.setText(f"replying to {who}")
            self._ctx_bar.show()
            self._input.setFocus()

        def do_forward():
            self.msg_list.pause_all_animations()
            self.app_ref.push(ForwardPickerPage(self.app_ref, self.state, self.theme, self.chat_id, mid))

        def do_copy():
            cb = QGuiApplication.clipboard()
            if cb is not None:
                cb.setText(txt or message_preview_text(msg))

        items = [("reply", do_reply), ("forward", do_forward), ("copy text", do_copy)]
        if is_out and (msg.get("content") or {}).get("@type") == "messageText":
            def do_edit():
                self._reply_to = None
                self._editing_msg = msg
                self._ctx_lbl.setText("editing message")
                self._ctx_bar.show()
                self._input.setText(txt)
                self._input.setFocus()

            items.append(("edit", do_edit))

        if is_out or msg.get("can_be_deleted_for_all_users") or msg.get("can_be_deleted_only_for_self"):
            def do_delete():
                ztos.message(
                    "Delete message?",
                    "This message will be removed from the chat.",
                    ["delete", "cancel"],
                    lambda idx: self.state.delete_messages(self.chat_id, [mid], revoke=True) if idx == 0 else None,
                )

            items.append(("delete", do_delete))

        ztos.menu(self._hdr, items)

    def _open_media(self, item: MediaItem):
        self.msg_list.pause_all_animations()
        if item.kind in ("video", "animation"):
            page = VideoPlayerPage(
                item,
                self.state.media,
                self.theme,
                loop=(item.kind == "animation"),
                on_close=self.app_ref.pop,
            )
            self.app_ref.push(page)
        else:
            page = LightboxPage(item, self.state.media, self.theme, on_close=self.app_ref.pop)
            self.app_ref.push(page)
