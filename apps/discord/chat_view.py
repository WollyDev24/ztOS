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
from theme import PRESENCE_COLORS, ThemeManager

URL_RE = re.compile(r"(https?://[^\s<>]+)")
CUSTOM_EMOJI_RE = re.compile(r"<(a?):([a-zA-Z0-9_~]+):(\d+)>")
USER_MENTION_RE = re.compile(r"<@!?(\d+)>")
ROLE_MENTION_RE = re.compile(r"<@&(\d+)>")
CHANNEL_MENTION_RE = re.compile(r"<#(\d+)>")

# Combined inline token regex for Discord Markdown, mentions, custom emojis & URLs
_INLINE_RE = re.compile(
    r"(?P<emoji><a?:[a-zA-Z0-9_~]+:\d+>)"
    r"|(?P<role><@&\d+>)"
    r"|(?P<user><@!?\d+>)"
    r"|(?P<chan><#\d+>)"
    r"|(?P<everyone>@(?:everyone|here)\b)"
    r"|(?P<url>https?://[^\s<>]+)"
    r"|(?P<spoiler>\|\|[^|\n]+?\|\|)"
    r"|(?P<code>`[^`\n]+`)"
    r"|(?P<bolditalic>\*\*\*[^*\n]+?\*\*\*)"
    r"|(?P<bold>\*\*[^*\n]+?\*\*)"
    r"|(?P<underline>__[^_\n]+?__)"
    r"|(?P<strike>~~[^~\n]+?~~)"
    r"|(?P<italic>\*[^*\s][^*\n]*?\*|_[^_\s][^_\n]*?_)"
)


def _emoji_url(emoji_id: str, size: int = 48) -> str:
    return f"https://cdn.discordapp.com/emojis/{emoji_id}.webp?size={size}"


def _format_mentions(content: str, msg: dict, state: DiscordState, guild_id: Optional[str] = None) -> str:
    """Plain-text mention resolver (used for single-line reply previews)."""
    if "<@" not in content and "<#" not in content:
        return content
    by_id = {str(u.get("id")): u for u in (msg.get("mentions") or []) if isinstance(u, dict)}

    if "<@" in content:
        def repl_user(m):
            uid = m.group(1)
            u = by_id.get(uid) or state.users.get(uid)
            return "@" + (state.display_name_for(u, guild_id) if u else uid)

        content = USER_MENTION_RE.sub(repl_user, content)
        content = ROLE_MENTION_RE.sub(lambda m: "@" + state.role_name(guild_id, m.group(1)), content)

    if "<#" in content:
        content = CHANNEL_MENTION_RE.sub(lambda m: "#" + state.channel_name(guild_id, m.group(1)), content)

    return content


def _is_jumbo_emoji_only(content: str) -> bool:
    """True if message contains only 1-6 custom emojis and whitespace."""
    if not content:
        return False
    matches = list(CUSTOM_EMOJI_RE.finditer(content))
    if not (1 <= len(matches) <= 6):
        return False
    return CUSTOM_EMOJI_RE.sub("", content).strip() == ""


FONT_MONO = ["DejaVu Sans Mono", "Liberation Mono", "monospace"]


def _styled_font(base_size: float, bold: bool = False, italic: bool = False,
                 underline: bool = False, strike: bool = False, mono: bool = False):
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


def _role_color_hex(state: DiscordState, guild_id: Optional[str], role_id: str) -> Optional[int]:
    if guild_id:
        info = state.guild_roles.get(str(guild_id), {}).get(str(role_id))
        if info and info[1] > 0:
            return int(info[1])
    return None


def _layout_rich_message(content: str, msg: dict, state: DiscordState,
                         guild_id: Optional[str], max_w: float) -> Tuple[List[dict], int]:
    """Parse Discord Markdown, mentions (with role colors), custom emojis & code blocks.

    Returns (visual_lines, total_height). Each visual line is a dict:
      {"h": int, "quote": bool, "codeblock": bool, "tokens": [...]}
    where tokens are:
      ("text", str, w, style_dict)
      ("pill", str, w, role_color_int_or_None, is_code)
      ("emoji", name, emoji_id, size)
    """
    if _is_jumbo_emoji_only(content):
        jumbo = 36
        emojis = [("emoji", m.group(2), m.group(3), jumbo) for m in CUSTOM_EMOJI_RE.finditer(content)]
        return [{"h": jumbo + 4, "quote": False, "codeblock": False, "tokens": emojis}], jumbo + 4

    by_id = {str(u.get("id")): u for u in (msg.get("mentions") or []) if isinstance(u, dict)}
    msg_id = str(msg.get("id") or "0")
    spoiler_counter = 0
    visual_lines: List[dict] = []
    total_h = 0
    in_codeblock = False

    for raw_line in content.split("\n"):
        stripped = raw_line.strip()
        if stripped.startswith("```"):
            in_codeblock = not in_codeblock
            continue

        if in_codeblock:
            f_mono = _styled_font(12.5, mono=True)
            fm = QFontMetricsF(f_mono)
            lh = max(18, int(math.ceil(fm.height())) + 2)
            # Wrap long code lines cleanly
            avail = max(40.0, max_w - 16.0)
            chunk = raw_line or " "
            while chunk:
                # Fit characters within avail
                end = len(chunk)
                while end > 1 and fm.horizontalAdvance(chunk[:end]) > avail:
                    end = max(1, end - 4)
                piece = chunk[:end]
                visual_lines.append({
                    "h": lh, "quote": False, "codeblock": True,
                    "tokens": [("text", piece, fm.horizontalAdvance(piece), {"size": 12.5, "mono": True})],
                })
                total_h += lh
                chunk = chunk[end:]
            continue

        quote = False
        base_size = 14.0
        heading_bold = False
        line_text = raw_line
        if line_text.startswith("> "):
            quote = True
            line_text = line_text[2:]
        elif line_text.startswith("### "):
            base_size, heading_bold, line_text = 16.0, True, line_text[4:]
        elif line_text.startswith("## "):
            base_size, heading_bold, line_text = 18.0, True, line_text[3:]
        elif line_text.startswith("# "):
            base_size, heading_bold, line_text = 20.0, True, line_text[2:]

        if not line_text:
            visual_lines.append({"h": 12, "quote": quote, "codeblock": False, "tokens": []})
            total_h += 12
            continue

        avail = max(40.0, max_w - (12.0 if quote else 0.0))
        base_style = {"size": base_size, "bold": heading_bold}
        base_font = _styled_font(base_size, bold=heading_bold)
        base_fm = QFontMetricsF(base_font)
        line_h = max(20, int(math.ceil(base_fm.height())) + 3)

        # Tokenize inline markdown, mentions, emojis, URLs
        raw_tokens: List[tuple] = []

        def emit_plain(seg: str, style: dict):
            f = _styled_font(
                style.get("size", base_size),
                bold=style.get("bold", False),
                italic=style.get("italic", False),
                underline=style.get("underline", False),
                strike=style.get("strike", False),
                mono=style.get("mono", False),
            )
            fm = QFontMetricsF(f)
            for piece in re.findall(r"\S+|\s+", seg):
                raw_tokens.append(("text", piece, fm.horizontalAdvance(piece), style))

        pos = 0
        for m in _INLINE_RE.finditer(line_text):
            if m.start() > pos:
                emit_plain(line_text[pos:m.start()], base_style)
            kind = m.lastgroup
            val = m.group(0)
            if kind == "emoji":
                em = CUSTOM_EMOJI_RE.match(val)
                if em:
                    raw_tokens.append(("emoji", em.group(2), em.group(3), 18))
            elif kind == "role":
                rid = val[3:-1]
                label = "@" + state.role_name(guild_id, rid)
                rcol = _role_color_hex(state, guild_id, rid)
                fm = QFontMetricsF(_styled_font(base_size, bold=True))
                raw_tokens.append(("pill", label, fm.horizontalAdvance(label) + 8.0, rcol, False))
            elif kind == "user":
                uid = USER_MENTION_RE.match(val).group(1)
                u = by_id.get(uid) or state.users.get(uid)
                label = "@" + (state.display_name_for(u, guild_id) if u else uid)
                fm = QFontMetricsF(_styled_font(base_size, bold=True))
                raw_tokens.append(("pill", label, fm.horizontalAdvance(label) + 8.0, None, False))
            elif kind == "chan":
                cid = val[2:-1]
                label = "#" + state.channel_name(guild_id, cid)
                fm = QFontMetricsF(_styled_font(base_size, bold=True))
                raw_tokens.append(("pill", label, fm.horizontalAdvance(label) + 8.0, None, False))
            elif kind == "everyone":
                fm = QFontMetricsF(_styled_font(base_size, bold=True))
                raw_tokens.append(("pill", val, fm.horizontalAdvance(val) + 8.0, None, False))
            elif kind == "url":
                st = dict(base_style, url=True, underline=True)
                emit_plain(val, st)
            elif kind == "spoiler":
                inner = val[2:-2]
                fm = QFontMetricsF(_styled_font(base_size))
                skey = f"{msg_id}:sp:{spoiler_counter}"
                spoiler_counter += 1
                raw_tokens.append(("spoiler", inner, fm.horizontalAdvance(inner) + 8.0, skey))
            elif kind == "code":
                inner = val[1:-1]
                fm = QFontMetricsF(_styled_font(max(12.0, base_size - 1.5), mono=True))
                raw_tokens.append(("pill", inner, fm.horizontalAdvance(inner) + 8.0, None, True))
            elif kind == "bolditalic":
                emit_plain(val[3:-3], dict(base_style, bold=True, italic=True))
            elif kind == "bold":
                emit_plain(val[2:-2], dict(base_style, bold=True))
            elif kind == "underline":
                emit_plain(val[2:-2], dict(base_style, underline=True))
            elif kind == "strike":
                emit_plain(val[2:-2], dict(base_style, strike=True))
            elif kind == "italic":
                emit_plain(val[1:-1], dict(base_style, italic=True))
            pos = m.end()
        if pos < len(line_text):
            emit_plain(line_text[pos:], base_style)

        # Word-wrap tokens into visual lines
        cur: List[tuple] = []
        cur_w = 0.0
        for tok in raw_tokens:
            tw = (tok[3] + 2.0) if tok[0] == "emoji" else (tok[2] + (2.0 if tok[0] in ("pill", "spoiler") else 0.0))
            if cur and cur_w + tw > avail:
                visual_lines.append({"h": line_h, "quote": quote, "codeblock": False, "tokens": cur})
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
            visual_lines.append({"h": line_h, "quote": quote, "codeblock": False, "tokens": cur})
            total_h += line_h

    return visual_lines, max(20, total_h)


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
    user_tapped = Signal(dict, object)       # (author_dict, member_dict_or_None)
    message_held = Signal(dict, QPoint)      # (msg, global_pos)
    load_older_requested = Signal()

    def __init__(self, state: DiscordState, theme: ThemeManager, channel_id: str,
                 guild_id: Optional[str] = None, parent=None):
        super().__init__(parent)
        self.state = state
        self.theme = theme
        self.channel_id = channel_id
        self.guild_id = guild_id

        self._messages: List[dict] = []
        self._heights: Dict[Tuple, int] = {}
        self._rich_cache: Dict[Tuple, Tuple[List[dict], int]] = {}
        self._offsets: List[int] = []        # y-start of each message
        self._total_h: int = 0
        self._scroll: float = 0.0
        self._stick_bottom: bool = True
        self._loading_older: bool = False

        # Hit regions computed for visible items during paintEvent
        self._media_hits: List[Tuple[QRectF, MediaItem, str]] = []  # (rect, item, msg_id)
        self._user_hits: List[Tuple[QRectF, dict, Optional[dict]]] = []
        self._spoiler_hits: List[Tuple[QRectF, str]] = []
        self._poll_hits: List[Tuple[QRectF, str, int]] = []         # (rect, msg_id, answer_id)
        self._msg_hits: List[Tuple[QRectF, dict]] = []
        self._manual_loaded: set[str] = set()  # URLs tapped when auto_load_media is False
        self._revealed_spoilers: set[str] = set()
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
        self._rich_cache.clear()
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

    def _get_rich_layout(self, msg: dict, text_w: int) -> Tuple[List[dict], int]:
        content = msg.get("content") or ""
        if not content:
            return [], 0
        key = (msg.get("id"), text_w, hash(content))
        cached = self._rich_cache.get(key)
        if cached is not None:
            return cached
        res = _layout_rich_message(content, msg, self.state, self.guild_id, float(text_w))
        if len(self._rich_cache) > 200:
            self._rich_cache.clear()
        self._rich_cache[key] = res
        return res

    def _poll_height(self, poll: Optional[dict]) -> int:
        if not isinstance(poll, dict):
            return 0
        answers = poll.get("answers") or []
        return 52 + len(answers) * 38 + 24

    def _measure_message(self, idx: int, width: int) -> int:
        msg = self._messages[idx]
        grouped = self._is_grouped(idx)
        content = msg.get("content") or ""
        media = extract_media_items(msg)
        poll = msg.get("poll")
        has_reply = self._has_reply(msg)
        key = (msg.get("id"), width, hash(content), len(media), bool(msg.get("edited_timestamp")),
               has_reply, grouped, len((poll or {}).get("answers") or []))
        cached = self._heights.get(key)
        if cached is not None:
            return cached

        text_w = max(80, width - 70)
        h = 3 if grouped else (30 + (22 if has_reply else 0))
        if content:
            _, bh = self._get_rich_layout(msg, text_w)
            h += bh + 4
        if isinstance(poll, dict):
            h += self._poll_height(poll) + 8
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
            if msg.get("content"):
                _, bh = self._get_rich_layout(msg, text_w)
                y += bh + 4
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
        self._rich_cache.clear()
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
        self._user_hits.clear()
        self._spoiler_hits.clear()
        self._poll_hits.clear()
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
                        ref_name = self.state.display_name_for(ref_author, self.guild_id)
                        ref_txt = _format_mentions(ref.get("content") or "", ref, self.state, self.guild_id).replace("\n", " ").strip()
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
                member = self.state.get_member(self.guild_id, author.get("id"), msg.get("member"))
                name = self.state.display_name_for(author, self.guild_id, member)

                # Sharp 0px Metro square avatar (32x32) — server-specific avatar + decor if set
                av_rect = QRectF(14, by + 8, 32, 32)
                av_u = self.state.avatar_url_for(author, self.guild_id, member, 64)
                av_img = self.state.media.request_image(av_u, 64, 64) if av_u else None
                if av_img is not None and not av_img.isNull():
                    p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                    p.drawImage(av_rect, av_img)
                else:
                    p.fillRect(av_rect, accent if is_me else surface)
                    p.setPen(QColor("#ffffff") if is_me else fg)
                    p.setFont(f_meta)
                    p.drawText(av_rect, Qt.AlignCenter, _initials(name))

                dec_u = self.state.avatar_decoration_url_for(author, self.guild_id, member, 64)
                if dec_u:
                    dec_img = self.state.media.request_image(dec_u, 80, 80)
                    if dec_img is not None and not dec_img.isNull():
                        pad = 3.2
                        p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                        p.drawImage(av_rect.adjusted(-pad, -pad, pad, pad), dec_img)

                # Author name (server nickname + role color) + timestamp
                role_col = self.state.role_color_for(self.guild_id, member)
                if role_col:
                    name_color = QColor((role_col >> 16) & 0xFF, (role_col >> 8) & 0xFF, role_col & 0xFF)
                else:
                    name_color = accent if is_me else fg
                p.setFont(f_author)
                p.setPen(name_color)
                name_fm = QFontMetricsF(f_author)
                name_w = min(float(text_w - 64), name_fm.horizontalAdvance(name) + 4)
                name_rect = QRectF(56, by + 6, name_w, 20)
                p.drawText(name_rect, Qt.AlignVCenter | Qt.AlignLeft, name)

                self._user_hits.append((av_rect, author, member))
                self._user_hits.append((name_rect, author, member))

                ts = format_message_time(msg.get("timestamp") or "")
                if msg.get("edited_timestamp"):
                    ts = f"{ts} (edited)" if ts else "(edited)"
                p.setFont(f_time)
                p.setPen(fg_dim)
                p.drawText(QRectF(56 + name_w + 6, by + 8, max(20, text_w - name_w - 6), 18),
                           Qt.AlignVCenter | Qt.AlignLeft, ts)

                cy = by + 28
            if msg.get("content"):
                vlines, bh = self._get_rich_layout(msg, text_w)
                ly = cy
                for vline in vlines:
                    lh = vline["h"]
                    lx = 56.0
                    if vline["codeblock"]:
                        p.fillRect(QRectF(56, ly, text_w, lh), surface)
                        p.fillRect(QRectF(56, ly, 2, lh), accent)
                        lx = 64.0
                    elif vline["quote"]:
                        p.fillRect(QRectF(56, ly + 1, 2, lh - 2), fg_dim)
                        lx = 66.0
                    for tok in vline["tokens"]:
                        tkind = tok[0]
                        if tkind == "text":
                            _, tstr, tw, st = tok
                            f_tok = _styled_font(
                                st.get("size", 14.0),
                                bold=st.get("bold", False),
                                italic=st.get("italic", False),
                                underline=st.get("underline", False),
                                strike=st.get("strike", False),
                                mono=st.get("mono", False),
                            )
                            p.setFont(f_tok)
                            p.setPen(accent if st.get("url") else (fg_dim if vline["quote"] else fg))
                            p.drawText(QRectF(lx, ly, tw + 6, lh), Qt.AlignVCenter | Qt.AlignLeft, tstr)
                            lx += tw
                        elif tkind == "pill":
                            _, label, pw, rcol, is_code = tok
                            pill_rect = QRectF(lx, ly + 1, pw, lh - 2)
                            if is_code:
                                p.fillRect(pill_rect, surface)
                                p.setPen(fg)
                                p.setFont(_styled_font(12.5, mono=True))
                            else:
                                c = QColor((rcol >> 16) & 0xFF, (rcol >> 8) & 0xFF, rcol & 0xFF) if rcol else QColor(accent)
                                bg_c = QColor(c)
                                bg_c.setAlpha(48)
                                p.fillRect(pill_rect, bg_c)
                                p.setPen(c)
                                p.setFont(_styled_font(14.0, bold=True))
                            p.drawText(pill_rect, Qt.AlignCenter, label)
                            lx += pw + 2.0
                        elif tkind == "spoiler":
                            _, stext, sw, skey = tok
                            srect = QRectF(lx, ly + 1, sw, lh - 2)
                            if skey in self._revealed_spoilers:
                                p.fillRect(srect, surface)
                                p.setPen(fg)
                                p.setFont(_styled_font(14.0))
                                p.drawText(srect, Qt.AlignCenter, stext)
                            else:
                                block_col = QColor("#c0c0c0") if self.theme.is_light else QColor("#303030")
                                p.fillRect(srect, block_col)
                                self._spoiler_hits.append((srect, skey))
                            lx += sw + 2.0
                        else:
                            _, ename, eid, esz = tok
                            eu = _emoji_url(eid, 64 if esz >= 32 else 48)
                            eimg = self.state.media.request_image(eu, esz * 2, esz * 2)
                            ey = ly + (lh - esz) / 2.0
                            erect = QRectF(lx, ey, esz, esz)
                            if eimg is not None and not eimg.isNull():
                                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                                p.drawImage(erect, eimg)
                            else:
                                p.setPen(fg_dim)
                                p.setFont(f_time)
                                p.drawText(erect, Qt.AlignCenter, f":{ename[:3]}:")
                            lx += esz + 2.0
                    ly += lh
                cy += bh + 4

            # Inline poll card (flat 0px Metro)
            poll = msg.get("poll")
            if isinstance(poll, dict):
                ph = self._poll_height(poll)
                prect = QRectF(56, cy, text_w, ph)
                self._paint_poll_card(p, prect, str(msg.get("id", "")), poll, surface, divider, accent, fg, fg_dim, f_meta)
                cy += ph + 8

            # Inline media (images, GIFs, videos)
            for item in extract_media_items(msg):
                mw, mh = self._media_box_size(item, text_w)
                mrect = QRectF(56, cy, mw, mh)
                is_sp_att = (item.filename or "").upper().startswith("SPOILER_")
                sp_key = f"att:{msg.get('id', '')}:{item.url}"
                if is_sp_att and sp_key not in self._revealed_spoilers:
                    p.fillRect(mrect, surface)
                    p.setPen(QPen(divider, 1))
                    p.setBrush(Qt.NoBrush)
                    p.drawRect(mrect)
                    p.setPen(accent)
                    p.setFont(f_meta)
                    p.drawText(mrect, Qt.AlignCenter, "SPOILER · tap to reveal")
                    self._spoiler_hits.append((mrect, sp_key))
                else:
                    self._media_hits.append((mrect, item, str(msg.get("id", ""))))
                    self._paint_media_card(p, mrect, item, surface, divider, accent, fg, fg_dim, f_meta)
                cy += mh + 8

            # Subtle 1px structural divider only at the end of a message group
            if not next_grouped:
                p.setPen(QPen(divider, 1))
                p.drawLine(QPointF(56, y0 + h - 1), QPointF(w - 14, y0 + h - 1))

        p.end()

    def _paint_poll_card(self, p: QPainter, rect: QRectF, msg_id: str, poll: dict,
                         surface: QColor, divider: QColor, accent: QColor,
                         fg: QColor, fg_dim: QColor, f_meta):
        x, y, w, h = rect.x(), rect.y(), rect.width(), rect.height()
        p.fillRect(rect, surface)
        p.setPen(QPen(divider, 1))
        p.setBrush(Qt.NoBrush)
        p.drawRect(rect)

        # Header
        p.setPen(accent)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 10))
        p.drawText(QRectF(x + 10, y + 6, w - 20, 14), Qt.AlignVCenter | Qt.AlignLeft, "POLL")

        question = (poll.get("question") or {}).get("text") or "Poll"
        p.setPen(fg)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 14))
        q_elided = QFontMetricsF(p.font()).elidedText(question, Qt.ElideRight, w - 20)
        p.drawText(QRectF(x + 10, y + 20, w - 20, 24), Qt.AlignVCenter | Qt.AlignLeft, q_elided)

        results = poll.get("results") or {}
        finalized = bool(results.get("is_finalized", False))
        counts_map = {int(c["id"]): c for c in (results.get("answer_counts") or []) if "id" in c}
        total_votes = sum(int(c.get("count", 0)) for c in counts_map.values())
        any_voted = any(bool(c.get("me_voted")) for c in counts_map.values())
        show_bars = finalized or any_voted

        ay = y + 48
        for ans in poll.get("answers") or []:
            aid = int(ans.get("answer_id", 0))
            media = ans.get("poll_media") or {}
            atext = media.get("text") or f"Option {aid}"
            emoji = media.get("emoji") or {}
            if emoji.get("name") and not emoji.get("id"):
                atext = f"{emoji['name']} {atext}"

            cinfo = counts_map.get(aid, {})
            cnt = int(cinfo.get("count", 0))
            me_voted = bool(cinfo.get("me_voted", False))
            pct = (cnt / float(total_votes)) if total_votes > 0 else 0.0

            opt_rect = QRectF(x + 10, ay, w - 20, 32)
            p.fillRect(opt_rect, QColor(self.theme.bg))
            if show_bars and pct > 0:
                fill_c = QColor(accent)
                fill_c.setAlpha(95 if me_voted else 42)
                p.fillRect(QRectF(opt_rect.x(), opt_rect.y(), opt_rect.width() * pct, opt_rect.height()), fill_c)

            p.setPen(QPen(accent if me_voted else divider, 2 if me_voted else 1))
            p.setBrush(Qt.NoBrush)
            p.drawRect(opt_rect)

            label = (f"✓ {atext}" if me_voted else atext)
            p.setPen(fg)
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD if me_voted else ztos.FONT_REGULAR, 13))
            right_w = 56 if show_bars else 8
            el = QFontMetricsF(p.font()).elidedText(label, Qt.ElideRight, max(20, opt_rect.width() - right_w - 14))
            p.drawText(opt_rect.adjusted(8, 0, -right_w, 0), Qt.AlignVCenter | Qt.AlignLeft, el)

            if show_bars:
                p.setPen(accent if me_voted else fg_dim)
                p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 11))
                p.drawText(opt_rect.adjusted(0, 0, -8, 0), Qt.AlignVCenter | Qt.AlignRight, f"{cnt} ({int(round(pct * 100))}%)")

            if not finalized:
                self._poll_hits.append((opt_rect, msg_id, aid))
            ay += 38

        # Footer
        mode_txt = "finalized" if finalized else ("select multiple" if poll.get("allow_multiselect") else "select one")
        footer = f"{total_votes} vote{'s' if total_votes != 1 else ''} · {mode_txt}"
        p.setPen(fg_dim)
        p.setFont(ztos._font(ztos.FONT_REGULAR, 11))
        p.drawText(QRectF(x + 10, y + h - 22, w - 20, 18), Qt.AlignVCenter | Qt.AlignLeft, footer)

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
                for rect, skey in self._spoiler_hits:
                    if rect.contains(pos):
                        ztos.haptic("tick")
                        self._revealed_spoilers.add(skey)
                        self.update()
                        self._press_pos = None
                        return
                for rect, mid, aid in self._poll_hits:
                    if rect.contains(pos):
                        ztos.haptic("click")
                        self.state.vote_poll(self.channel_id, mid, aid)
                        self._press_pos = None
                        return
                for rect, author, member in self._user_hits:
                    if rect.contains(pos):
                        ztos.haptic("tap")
                        self.user_tapped.emit(author, member)
                        self._press_pos = None
                        return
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


class _UserProfileHeader(QWidget):
    """Flat Metro header card showing banner, server/global avatar + decor, nameplate, nickname & handle."""

    def __init__(self, user: dict, member: Optional[dict], guild_id: Optional[str],
                 state: DiscordState, theme: ThemeManager, parent=None):
        super().__init__(parent)
        self.user = user
        self.member = member
        self.guild_member_profile: dict = {}
        self.guild_id = guild_id
        self.state = state
        self.theme = theme
        self.setFixedHeight(176)
        self.state.media.image_ready.connect(self._on_img)

    def _on_img(self, *_):
        self.update()

    def update_profile(self, user: dict, member: Optional[dict], guild_member_profile: Optional[dict] = None):
        self.user = user
        self.member = member
        if isinstance(guild_member_profile, dict):
            self.guild_member_profile = guild_member_profile
        self.update()

    def cleanup(self):
        try:
            self.state.media.image_ready.disconnect(self._on_img)
        except Exception:
            pass

    def _banner_fallback_color(self) -> QColor:
        bc = self.user.get("banner_color")
        if isinstance(bc, str) and QColor.isValidColorName(bc):
            return QColor(bc)
        ac = self.user.get("accent_color")
        if isinstance(ac, int) and ac > 0:
            return QColor((ac >> 16) & 0xFF, (ac >> 8) & 0xFF, ac & 0xFF)
        return self.theme.accent

    def paintEvent(self, ev):
        p = QPainter(self)
        p.setRenderHint(QPainter.TextAntialiasing, True)
        w, h = float(self.width()), float(self.height())
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        bg = QColor(self.theme.bg)

        uid = str(self.user.get("id") or "")
        display = self.state.display_name_for(self.user, self.guild_id, self.member)
        global_name = self.user.get("global_name") or ""
        username = self.user.get("username") or ""
        presence = self.state.presences.get(uid, "offline")

        # 1. Full-width sharp 0px Metro Banner (84px tall)
        banner_rect = QRectF(0, 0, w, 84)
        b_url = self.state.banner_url_for(self.user, self.guild_id, self.member, self.guild_member_profile, 480)
        b_img = self.state.media.request_image(b_url, int(w * 2), 168) if b_url else None
        if b_img is not None and not b_img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            # Center-crop banner into banner_rect
            iw, ih = float(b_img.width()), float(b_img.height())
            scale = max(banner_rect.width() / max(1.0, iw), banner_rect.height() / max(1.0, ih))
            sw, sh = banner_rect.width() / scale, banner_rect.height() / scale
            sx, sy = (iw - sw) / 2.0, (ih - sh) / 2.0
            p.drawImage(banner_rect, b_img, QRectF(sx, sy, sw, sh))
        else:
            p.fillRect(banner_rect, self._banner_fallback_color())

        # 2. Nameplate background strip behind name/handle row (aspect-fill, right-aligned, no squashing)
        np_rect = QRectF(86, 90, max(40.0, w - 86), 74)
        np_u = self.state.nameplate_url_for(self.user)
        np_img = self.state.media.request_image(np_u, int(w * 2), 148) if np_u else None
        if np_img is not None and not np_img.isNull():
            iw, ih = float(np_img.width()), float(np_img.height())
            scale = max(np_rect.width() / max(1.0, iw), np_rect.height() / max(1.0, ih))
            sw, sh = np_rect.width() / scale, np_rect.height() / scale
            sx, sy = max(0.0, iw - sw), (ih - sh) / 2.0
            p.save()
            p.setOpacity(0.55)
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(np_rect, np_img, QRectF(sx, sy, sw, sh))
            p.restore()

        # 3. Sharp 76x76 Avatar overlapping banner with 3px cutout border + Avatar Decoration
        av = QRectF(4, 46, 76, 76)
        p.fillRect(av.adjusted(-3, -3, 3, 3), bg)
        av_u = self.state.avatar_url_for(self.user, self.guild_id, self.member, 128)
        img = self.state.media.request_image(av_u, 152, 152) if av_u else None
        if img is not None and not img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(av, img)
        else:
            p.fillRect(av, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 26))
            p.drawText(av, Qt.AlignCenter, _initials(display))

        # Presence bar along bottom of avatar
        pcol = QColor(PRESENCE_COLORS.get(presence, PRESENCE_COLORS["offline"]))
        p.fillRect(QRectF(av.x(), av.bottom() - 5, av.width(), 5), pcol)

        # Avatar Decoration (Profile Decor) centered over avatar
        dec_u = self.state.avatar_decoration_url_for(self.user, self.guild_id, self.member, 128)
        if dec_u:
            dec_img = self.state.media.request_image(dec_u, 180, 180)
            if dec_img is not None and not dec_img.isNull():
                pad = 7.5
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(av.adjusted(-pad, -pad, pad, pad), dec_img)

        # 4. Display Name (role color), handle & presence
        role_col = self.state.role_color_for(self.guild_id, self.member)
        name_col = QColor((role_col >> 16) & 0xFF, (role_col >> 8) & 0xFF, role_col & 0xFF) if role_col else fg
        p.setPen(name_col)
        p.setFont(ztos._font(ztos.FONT_SEMILIGHT, 22))
        p.drawText(QRectF(92, 92, w - 96, 30), Qt.AlignVCenter | Qt.AlignLeft, display)

        handle = f"@{username}" if username else ""
        if global_name and global_name != display:
            handle = f"{global_name} · {handle}" if handle else global_name
        p.setPen(accent)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 13))
        p.drawText(QRectF(92, 122, w - 96, 20), Qt.AlignVCenter | Qt.AlignLeft, handle)

        p.setPen(fg_dim)
        p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        p.drawText(QRectF(92, 142, w - 96, 20), Qt.AlignVCenter | Qt.AlignLeft, presence)

        p.setPen(QPen(QColor(self.theme.divider), 1))
        p.drawLine(QPointF(0, h - 1), QPointF(w, h - 1))
        p.end()


class UserProfilePage(ztos.Page):
    """Metro user profile view showing server-specific profile, roles, bio, and Message button."""

    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager,
                 user: dict, guild_id: Optional[str] = None, member: Optional[dict] = None):
        super().__init__("profile")
        self.app_ref = app
        self.state = state
        self.theme = theme
        self.user = dict(user)
        self.guild_id = guild_id
        self.member = state.get_member(guild_id, user.get("id"), member)
        self._loaded = False

        self._header_card = self.add(_UserProfileHeader(self.user, self.member, guild_id, state, theme))
        self.space(10)

        self._action_row = QWidget()
        ar_l = QHBoxLayout(self._action_row)
        ar_l.setContentsMargins(0, 0, 0, 0)
        ar_l.setSpacing(8)
        if str(self.user.get("id") or "") != str(self.state.current_user.get("id") or ""):
            self._btn_msg = QPushButton("message")
            self._btn_msg.setProperty("accent", True)
            self._btn_msg.clicked.connect(self._start_dm)
            ar_l.addWidget(self._btn_msg)
        ar_l.addStretch(1)
        self.add(self._action_row)
        self.space(8)

        self._details = QWidget()
        self._details_l = QVBoxLayout(self._details)
        self._details_l.setContentsMargins(0, 0, 0, 0)
        self._details_l.setSpacing(8)
        self.add(self._details)

        self._render_details({})

    def shown(self):
        if self._loaded:
            return
        self._loaded = True
        uid = str(self.user.get("id") or "")
        if not uid:
            return
        self.busy(True)

        def done(profile, err):
            self.busy(False)
            if err is not None or not isinstance(profile, dict):
                return
            if isinstance(profile.get("user"), dict):
                self.user.update(profile["user"])
            if isinstance(profile.get("guild_member"), dict):
                self.member = profile["guild_member"]
            self._header_card.update_profile(self.user, self.member, profile.get("guild_member_profile"))
            self._render_details(profile)

        self.state.fetch_user_profile(uid, self.guild_id, done)

    def back(self) -> bool:
        self._header_card.cleanup()
        QTimer.singleShot(500, self.deleteLater)
        return False

    def _clear_details(self):
        while self._details_l.count():
            item = self._details_l.takeAt(0)
            if item.widget() is not None:
                item.widget().deleteLater()

    def _add_section(self, title: str):
        lbl = QLabel(title.upper())
        lbl.setFont(ztos._font(ztos.FONT_SEMIBOLD, 12))
        lbl.setStyleSheet(f"color: {self.theme.accent_hex}; padding-top: 6px;")
        self._details_l.addWidget(lbl)

    def _render_details(self, profile: dict):
        self._clear_details()
        # Server-specific bio first, then global bio
        gm_prof = profile.get("guild_member_profile") or {}
        u_prof = profile.get("user_profile") or {}
        server_bio = (gm_prof.get("bio") or "").strip()
        global_bio = (u_prof.get("bio") or self.user.get("bio") or "").strip()

        if server_bio:
            self._add_section("SERVER BIO")
            lbl = QLabel(server_bio)
            lbl.setWordWrap(True)
            lbl.setStyleSheet(f"color: {self.theme.fg};")
            self._details_l.addWidget(lbl)

        if global_bio and global_bio != server_bio:
            self._add_section("ABOUT ME")
            lbl = QLabel(global_bio)
            lbl.setWordWrap(True)
            lbl.setStyleSheet(f"color: {self.theme.fg_dim};")
            self._details_l.addWidget(lbl)

        # Roles in this server
        if self.guild_id and self.member and self.member.get("roles"):
            roles_map = self.state.guild_roles.get(str(self.guild_id), {})
            role_objs = []
            for rid in self.member.get("roles") or []:
                info = roles_map.get(str(rid))
                if info and info[0]:
                    role_objs.append((info[2], info[0], info[1]))
            role_objs.sort(key=lambda x: x[0], reverse=True)
            if role_objs:
                self._add_section(f"ROLES ({len(role_objs)})")
                for _pos, rname, rcol in role_objs[:16]:
                    c_hex = f"#{rcol:06x}" if rcol > 0 else self.theme.divider
                    tag = QLabel(rname)
                    tag.setFont(ztos._font(ztos.FONT_REGULAR, 13))
                    tag.setStyleSheet(
                        f"background: {self.theme.surface}; color: {self.theme.fg}; "
                        f"border-left: 4px solid {c_hex}; padding: 4px 8px;"
                    )
                    self._details_l.addWidget(tag)

        # Mutual servers
        mutual = profile.get("mutual_guilds") or []
        if mutual:
            by_id = {str(g.get("id")): g.get("name", "Server") for g in self.state.guilds}
            names = [by_id[str(m["id"])] for m in mutual if isinstance(m, dict) and str(m.get("id")) in by_id]
            if names:
                self._add_section(f"MUTUAL SERVERS ({len(names)})")
                lbl = QLabel(" · ".join(names[:12]))
                lbl.setWordWrap(True)
                lbl.setStyleSheet(f"color: {self.theme.fg_dim};")
                self._details_l.addWidget(lbl)

    def _start_dm(self):
        uid = str(self.user.get("id") or "")
        if not uid:
            return
        ztos.haptic("tap")
        self.busy(True)

        def done(dm, err):
            self.busy(False)
            if err is not None or not isinstance(dm, dict):
                return
            title = self.user.get("global_name") or self.user.get("username") or "direct message"
            sub = self.state.presences.get(uid, "offline")
            self.app_ref.push(ChatPage(self.app_ref, self.state, self.theme, dm["id"], title, subtitle=sub))

        self.state.open_or_create_dm(uid, done)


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
        self.msg_list = VirtualMessageList(state, theme, channel_id, guild_id=guild_id, parent=self)
        self.msg_list.media_tapped.connect(self._open_media)
        self.msg_list.user_tapped.connect(self._open_user_profile)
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

        # Bottom message composer (sharp 0px Metro; uses ztos._Field for native OSK lift)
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

    def _open_user_profile(self, author: dict, member: Optional[dict]):
        self.msg_list.pause_all_gifs()
        self.app_ref.push(UserProfilePage(self.app_ref, self.state, self.theme, author, guild_id=self.guild_id, member=member))

    def _open_media(self, item: MediaItem):
        self.msg_list.pause_all_gifs()
        if item.kind == "video" or (item.kind == "gif" and item.is_mp4_gif):
            page = VideoPlayerPage(item, self.theme, loop=(item.kind == "gif"), on_close=self.app_ref.pop)
            self.app_ref.push(page)
        else:
            page = LightboxPage(item, self.state.media, self.theme, on_close=self.app_ref.pop)
            self.app_ref.push(page)
