# SPDX-License-Identifier: GPL-2.0-or-later
"""Four-tab Metro UI views for ztOS Telegram: Chats, Contacts, You, Settings.

Uses ztOS's native Page, Pivot, Toggle, TextBox, and turnstile transitions,
with strictly flat 0px geometry and live system accent color binding.
"""
from __future__ import annotations

import math
from typing import Callable, Dict, List, Optional

from PySide6.QtCore import QPoint, QPointF, QRect, QRectF, QSize, Qt, QTimer
from PySide6.QtGui import QColor, QFontMetricsF, QPainter, QPen, QPixmap
from PySide6.QtWidgets import (
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QLayout,
    QPushButton,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

import ztos
from chat_view import ChatPage, initials
from media_views import format_bytes
from state import (
    TelegramState,
    chat_folder_position,
    chat_kind,
    chat_main_position,
    format_user_status,
    is_user_online,
    message_preview_text,
    relative_time,
    user_display_name,
    user_username,
)
from theme import METRO_ACCENTS, ThemeManager


# ---- Virtualized List Page (O(visible) paint, zero widget churn) ------------

class _VirtualListCanvas(QWidget):
    """Paints only visible fixed-height rows; zero child widgets, 60fps scrolling."""

    def __init__(
        self,
        row_h: int,
        theme: ThemeManager,
        paint_row: Callable,
        on_tap: Callable[[int], None],
        empty_text_fn: Callable[[], str],
        parent=None,
    ):
        super().__init__(parent)
        self.row_h = row_h
        self.theme = theme
        self._paint_row = paint_row
        self._on_tap = on_tap
        self._empty_text_fn = empty_text_fn
        self._count = 0
        self._scroll = 0.0
        self._press_pos: Optional[QPointF] = None
        self._press_idx: int = -1
        self.setAttribute(Qt.WA_OpaquePaintEvent, True)

    def set_count(self, n: int):
        self._count = max(0, n)
        self._scroll = min(self._scroll, self.max_scroll())
        self.update()

    def max_scroll(self) -> float:
        return max(0.0, float(self._count * self.row_h + 24 - self.height()))

    def scroll_value(self) -> float:
        return self._scroll

    def set_scroll(self, y: float):
        self._scroll = y
        self.update()

    def paintEvent(self, ev):
        p = QPainter(self)
        p.setRenderHint(QPainter.TextAntialiasing, True)
        p.fillRect(self.rect(), QColor(self.theme.bg))

        w = float(self.width())
        h = float(self.height())
        if self._count == 0:
            p.setPen(QColor(self.theme.fg_dim))
            p.setFont(ztos._font(ztos.FONT_REGULAR, 15))
            p.drawText(QRectF(16, 16, w - 32, 60), Qt.AlignLeft | Qt.AlignTop, self._empty_text_fn())
            p.end()
            return

        first = max(0, int(self._scroll // self.row_h))
        last = min(self._count, int((self._scroll + h) // self.row_h) + 2)
        for idx in range(first, last):
            y = idx * self.row_h - self._scroll
            if idx == self._press_idx:
                p.fillRect(QRectF(0, y, w, self.row_h), self.theme.accent_tint(40))
            self._paint_row(p, idx, QRectF(ztos.MARGIN, y, w - 2 * ztos.MARGIN, self.row_h))
        p.end()

    def cancel_press(self):
        if self._press_idx >= 0 or self._press_pos is not None:
            self._press_idx = -1
            self._press_pos = None
            self.update()

    def mousePressEvent(self, ev):
        if ev.button() == Qt.LeftButton and self._count > 0:
            self._press_pos = ev.position()
            idx = int((ev.position().y() + self._scroll) // self.row_h)
            if 0 <= idx < self._count:
                self._press_idx = idx
                self.update()
        super().mousePressEvent(ev)

    def mouseMoveEvent(self, ev):
        if self._press_pos is not None:
            d = ev.position() - self._press_pos
            if abs(d.x()) > ztos.SLOP or abs(d.y()) > ztos.SLOP:
                self._press_idx = -1
                self._press_pos = None
                self.update()
        super().mouseMoveEvent(ev)

    def mouseReleaseEvent(self, ev):
        if ev.button() == Qt.LeftButton and self._press_idx >= 0 and self._press_pos is not None:
            d = ev.position() - self._press_pos
            idx = self._press_idx
            self._press_idx = -1
            self._press_pos = None
            self.update()
            if abs(d.x()) <= ztos.SLOP and abs(d.y()) <= ztos.SLOP and 0 <= idx < self._count:
                self._on_tap(idx)
                return
        self._press_idx = -1
        self._press_pos = None
        super().mouseReleaseEvent(ev)


class VirtualListPage(ztos.Page):
    """ztos.Page(scroll=False) backed by _VirtualListCanvas + ztos._Finger physics."""

    def __init__(self, title: str, row_h: int, theme: ThemeManager, top_widget: Optional[QWidget] = None):
        super().__init__(title, scroll=False)
        self.theme = theme
        self._v_vel = 0.0
        self._v_last = 0.0
        self._v_ticker = ztos._Ticker(self, self._v_fling_step)

        self._repaint_timer = QTimer(self, singleShot=True, interval=60)
        self._repaint_timer.timeout.connect(self._do_repaint)

        self.viewport.hide()
        root_l = self.layout()
        if top_widget is not None:
            wrap = QWidget()
            wl = QVBoxLayout(wrap)
            wl.setContentsMargins(ztos.MARGIN, 0, ztos.MARGIN, 8)
            wl.setSpacing(0)
            wl.addWidget(top_widget)
            root_l.addWidget(wrap)

        self.canvas = _VirtualListCanvas(
            row_h, theme, self._paint_row, self._on_row_tap, self._empty_text, self
        )
        root_l.addWidget(self.canvas, 1)
        self.theme.changed.connect(self.schedule_repaint)

    def _invalidate_pivot_snap(self):
        self._scroll = self.canvas.scroll_value()
        self._version += 1
        piv = ztos._ancestor(self.parentWidget(), ztos.Pivot)
        if piv is not None:
            piv._forget(self)

    def schedule_repaint(self):
        if not self._repaint_timer.isActive():
            self._repaint_timer.start()

    def _do_repaint(self):
        self.canvas.update()
        if self.isVisible():
            self._invalidate_pivot_snap()

    def _empty_text(self) -> str:
        return ""

    def _paint_row(self, p: QPainter, idx: int, rect: QRectF):
        raise NotImplementedError

    def _on_row_tap(self, idx: int):
        raise NotImplementedError

    def _max(self) -> float:
        return self.canvas.max_scroll()

    def _raw_scroll(self) -> float:
        s, top = self.canvas.scroll_value(), self._max()
        return s / 0.4 if s < 0 else top + (s - top) / 0.4 if s > top else s

    def _drag_to(self, raw: float):
        self.canvas.cancel_press()
        top = self._max()
        s = raw * 0.4 if raw < 0 else top + (raw - top) * 0.4 if raw > top else raw
        self.canvas.set_scroll(s)
        self._scroll = s

    def _fling(self, v: float):
        self.canvas.cancel_press()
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
        s = self.canvas.scroll_value() + self._v_vel * dt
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
        self.canvas.set_scroll(s)
        self._scroll = s
        if not going:
            self._invalidate_pivot_snap()
        return going


# ---- Tab 1: Chats (Unified DMs, Groups, Channels & Custom Folders) ----------

class _FlowLayout(QLayout):
    """Lightweight wrapping flow layout for 0px Metro filter & folder chips."""

    def __init__(self, parent=None, h_spacing: int = 6, v_spacing: int = 6):
        super().__init__(parent)
        self._h_spacing = h_spacing
        self._v_spacing = v_spacing
        self._items: list = []

    def addItem(self, item):
        self._items.append(item)

    def count(self) -> int:
        return len(self._items)

    def itemAt(self, index: int):
        return self._items[index] if 0 <= index < len(self._items) else None

    def takeAt(self, index: int):
        return self._items.pop(index) if 0 <= index < len(self._items) else None

    def expandingDirections(self):
        return Qt.Orientations(Qt.Orientation(0))

    def hasHeightForWidth(self) -> bool:
        return True

    def heightForWidth(self, width: int) -> int:
        return self._do_layout(QRect(0, 0, max(1, width), 0), test_only=True)

    def setGeometry(self, rect: QRect):
        super().setGeometry(rect)
        self._do_layout(rect, test_only=False)

    def sizeHint(self) -> QSize:
        return self.minimumSize()

    def minimumSize(self) -> QSize:
        size = QSize()
        for item in self._items:
            size = size.expandedTo(item.minimumSize())
        return size

    def _do_layout(self, rect: QRect, test_only: bool) -> int:
        x = rect.x()
        y = rect.y()
        line_h = 0
        for item in self._items:
            sz = item.sizeHint()
            next_x = x + sz.width() + self._h_spacing
            if next_x - self._h_spacing > rect.right() and line_h > 0:
                x = rect.x()
                y += line_h + self._v_spacing
                next_x = x + sz.width() + self._h_spacing
                line_h = 0
            if not test_only:
                item.setGeometry(QRect(QPoint(x, y), sz))
            x = next_x
            line_h = max(line_h, sz.height())
        return y + line_h - rect.y()


class ChatsPage(VirtualListPage):
    """Unified chat list sorted by pinned status and latest message timestamp."""

    BUILTIN_FILTERS = (("all", "All"), ("dm", "DMs"), ("group", "Groups"), ("channel", "Channels"))

    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager):
        self._filter_kind = "all"
        self._filter_btns: Dict[str, QPushButton] = {}
        self._filter_spec_key: tuple = ()

        self._strip = QWidget()
        self._strip.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Minimum)
        self._strip_layout = _FlowLayout(self._strip, h_spacing=6, v_spacing=6)
        self._strip_layout.setContentsMargins(0, 0, 0, 0)

        super().__init__("chats", row_h=68, theme=theme, top_widget=self._strip)
        self.app_ref = app
        self.state = state
        self._items: List[dict] = []
        self._dirty = False
        self._last_load_more_count = 0

        self._rebuild_filters()
        self.state.folders_updated.connect(self._on_folders_updated)
        self.state.chats_updated.connect(self._on_chats_updated)
        self.state.connection_changed.connect(lambda _: self.schedule_repaint())
        self.state.media.image_ready.connect(lambda *_: self.schedule_repaint())
        self.theme.changed.connect(self._style_filters)
        self._sync()

    def shown(self):
        self._rebuild_filters()
        if self._dirty or not self._items:
            self._dirty = False
            self._sync()

    def _on_folders_updated(self):
        self._rebuild_filters()
        self._on_chats_updated()

    def _desired_filters(self) -> List[tuple]:
        filters: List[tuple] = [("all", "All")]
        for f in self.state.chat_folders:
            filters.append((f"folder:{f['id']}", f["title"]))
        filters.extend(self.BUILTIN_FILTERS[1:])
        return filters

    def _rebuild_filters(self):
        desired = self._desired_filters()
        valid_keys = {k for k, _ in desired}
        if self._filter_kind not in valid_keys:
            self._filter_kind = "all"

        spec_key = tuple(desired)
        if spec_key != self._filter_spec_key:
            self._filter_spec_key = spec_key
            while self._strip_layout.count():
                item = self._strip_layout.takeAt(0)
                if item and item.widget() is not None:
                    item.widget().deleteLater()
            self._filter_btns.clear()

            for key, label in desired:
                btn = QPushButton(label)
                btn.setFixedHeight(26)
                btn.setSizePolicy(QSizePolicy.Maximum, QSizePolicy.Fixed)
                btn.clicked.connect(lambda _=False, k=key: self._set_filter(k))
                self._strip_layout.addWidget(btn)
                self._filter_btns[key] = btn

            self._strip_layout.invalidate()
            self._strip.updateGeometry()
        self._style_filters()

    def _on_chats_updated(self):
        if not self.isVisible() and self._items:
            self._dirty = True
            return
        self._dirty = False
        self._sync()

    def _maybe_load_more_chats(self):
        if self._filter_kind.startswith("folder:"):
            return
        top = self._max()
        if top > 0 and self.canvas.scroll_value() >= top - 160 and len(self._items) != self._last_load_more_count:
            self._last_load_more_count = len(self._items)
            self.state.load_chats(limit=40)

    def _drag_to(self, raw: float):
        super()._drag_to(raw)
        self._maybe_load_more_chats()

    def _v_fling_step(self, now: float) -> bool:
        going = super()._v_fling_step(now)
        if not going:
            self._maybe_load_more_chats()
        return going

    def _style_filters(self):
        acc = self.theme.accent_hex
        for key, btn in self._filter_btns.items():
            active = (key == self._filter_kind)
            if active:
                btn.setStyleSheet(
                    f"QPushButton {{ background: {acc}; color: #ffffff; border: 1px solid {acc}; "
                    f"border-radius: 0px; padding: 2px 10px; min-height: 22px; font-size: 12px; }}"
                )
            else:
                btn.setStyleSheet(
                    f"QPushButton {{ background: transparent; color: {self.theme.fg_dim}; "
                    f"border: 1px solid {self.theme.divider}; border-radius: 0px; "
                    f"padding: 2px 10px; min-height: 22px; font-size: 12px; }}"
                )

    def _set_filter(self, kind: str):
        ztos.haptic("tick")
        self._filter_kind = kind
        if kind.startswith("folder:"):
            try:
                self.state.load_folder_chats(int(kind.split(":", 1)[1]))
            except ValueError:
                pass
        self._style_filters()
        self._sync()

    def _sync(self):
        self._items = self.state.sorted_chats(self._filter_kind)
        self.canvas.set_count(len(self._items))
        self._invalidate_pivot_snap()

    def _empty_text(self) -> str:
        if self.state.connection_state in ("connecting", "updating"):
            return "Syncing Telegram chats..."
        return "No chats in this folder." if self._filter_kind.startswith("folder:") else "No chats in this filter."

    def _paint_row(self, p: QPainter, idx: int, rect: QRectF):
        chat = self._items[idx]
        x, y, w, h = rect.x(), rect.y(), rect.width(), rect.height()
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        surface = QColor(self.theme.surface)
        divider = QColor(self.theme.divider)

        title = str(chat.get("title") or "Chat")
        if self._filter_kind.startswith("folder:"):
            try:
                pinned, _ = chat_folder_position(chat, int(self._filter_kind.split(":", 1)[1]))
            except ValueError:
                pinned = False
        else:
            pinned, _ = chat_main_position(chat)
        muted = self.state.is_chat_muted(chat)
        unread = int(chat.get("unread_count") or 0)
        mentions = int(chat.get("unread_mention_count") or 0)
        is_saved = self.state.is_saved_messages(chat)
        peer = self.state.peer_user_for_chat(chat)

        # Sharp 0px Metro square avatar
        av = QRectF(x + 2, y + 11, 46, 46)
        if is_saved:
            p.fillRect(av, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 15))
            p.drawText(av, Qt.AlignCenter, "BM")
        else:
            photo_file = (chat.get("photo") or {}).get("small")
            img = self.state.media.request_file_image(photo_file, 92, 92, auto_download=True) if photo_file else None
            if img is not None and not img.isNull():
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(av, img)
            else:
                tinted = self.theme.accent_tint(55) if pinned else surface
                p.fillRect(av, accent if unread > 0 else tinted)
                p.setPen(QColor("#ffffff") if unread > 0 else fg)
                p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 15))
                p.drawText(av, Qt.AlignCenter, initials(title))

        # Online presence dot for 1:1 DMs
        if peer is not None and not is_saved and is_user_online(peer):
            p.fillRect(QRectF(av.right() - 11, av.bottom() - 11, 11, 11), QColor(self.theme.bg))
            p.fillRect(QRectF(av.right() - 9, av.bottom() - 9, 9, 9), QColor("#43b581"))

        last_msg = chat.get("last_message")
        ts_str = relative_time(int((last_msg or {}).get("date") or 0))
        p.setFont(ztos._font(ztos.FONT_REGULAR, 11))
        p.setPen(accent if (unread > 0 and not muted) else fg_dim)
        p.drawText(QRectF(x + w - 58, y + 10, 56, 18), Qt.AlignVCenter | Qt.AlignRight, ts_str)

        # Title + mute/pin markers
        title_str = title
        if pinned:
            title_str = f"▸ {title_str}"
        if muted:
            title_str = f"{title_str} · muted"
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD if unread > 0 else ztos.FONT_REGULAR, 17))
        p.setPen(fg)
        title_elided = QFontMetricsF(p.font()).elidedText(title_str, Qt.ElideRight, max(40.0, w - 120.0))
        p.drawText(QRectF(x + 58, y + 8, max(40, w - 118), 24), Qt.AlignVCenter | Qt.AlignLeft, title_elided)

        preview = message_preview_text(last_msg) or "tap to open chat"
        right_badges_w = 0
        if unread > 0:
            right_badges_w += 34
        if mentions > 0:
            right_badges_w += 26

        p.setFont(ztos._font(ztos.FONT_REGULAR, 13))
        p.setPen(fg_dim)
        prev_w = max(40.0, w - 62.0 - right_badges_w)
        prev_elided = QFontMetricsF(p.font()).elidedText(preview, Qt.ElideRight, prev_w)
        p.drawText(QRectF(x + 58, y + 35, prev_w, 20), Qt.AlignVCenter | Qt.AlignLeft, prev_elided)

        bx = x + w
        if unread > 0:
            bx -= 28
            badge = QRectF(bx, y + 35, 28, 20)
            p.fillRect(badge, QColor(self.theme.fg_muted) if muted else accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 11))
            p.drawText(badge, Qt.AlignCenter, str(min(99, unread)))
        if mentions > 0:
            bx -= 24
            mbadge = QRectF(bx - 2, y + 35, 20, 20)
            p.fillRect(mbadge, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 11))
            p.drawText(mbadge, Qt.AlignCenter, "@")

        p.setPen(QPen(divider, 1))
        p.drawLine(QPointF(x + 58, y + h - 1), QPointF(x + w, y + h - 1))

    def _on_row_tap(self, idx: int):
        ztos.haptic("tap")
        chat = self._items[idx]
        cid = int(chat.get("id") or 0)
        title = str(chat.get("title") or "Chat")
        sub = self.state.chat_subtitle(cid)
        self.app_ref.push(ChatPage(self.app_ref, self.state, self.theme, cid, title, subtitle=sub))


# ---- Tab 2: Contacts (Local + Global @username Lookup) ---------------------

class ContactsPage(VirtualListPage):
    """Alphabetical / online-sorted Telegram contacts + global @username search."""

    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager):
        self._search = ztos._Field()
        self._search.setPlaceholderText("search contacts or @username...")
        self._search.setFixedHeight(36)
        super().__init__("contacts", row_h=62, theme=theme, top_widget=self._search)
        self.app_ref = app
        self.state = state
        self._query = ""
        self._rows: List[tuple] = []  # ("local", user_dict) | ("global", result_dict)
        self._global_results: List[dict] = []
        self._dirty = False

        self._search_timer = QTimer(self, singleShot=True, interval=320)
        self._search_timer.timeout.connect(self._run_global_search)

        self._search.textChanged.connect(self._on_query_changed)
        self.state.contacts_updated.connect(self._on_contacts_updated)
        self.state.global_search_updated.connect(self._on_global_results)
        self.state.media.image_ready.connect(lambda *_: self.schedule_repaint())
        if self.state.demo_mode:
            self._sync()

    def shown(self):
        self.state.ensure_contacts_loaded()
        if self._dirty or not self._rows:
            self._dirty = False
            self._sync()

    def _on_contacts_updated(self):
        if not self.isVisible() and self._rows:
            self._dirty = True
            return
        self._dirty = False
        self._sync()

    def _on_query_changed(self, text: str):
        self._query = text.strip()
        if len(self._query.lstrip("@")) >= 2:
            self._search_timer.start()
        else:
            self._search_timer.stop()
            self._global_results = []
        self._sync()

    def _run_global_search(self):
        self.state.search_global_contacts(self._query)

    def _on_global_results(self, results: list):
        self._global_results = list(results)
        self._sync()

    def _sync(self):
        local = self.state.sorted_contacts(self._query)
        rows: List[tuple] = [("local", u) for u in local]
        seen_uids = {int(u.get("id") or 0) for u in local}
        for res in self._global_results:
            u = res.get("user")
            if u and int(u.get("id") or 0) in seen_uids:
                continue
            rows.append(("global", res))
        self._rows = rows
        self.canvas.set_count(len(rows))
        self._invalidate_pivot_snap()

    def _empty_text(self) -> str:
        return "No matching contacts or @usernames." if self._query else "No contacts synced yet."

    def _paint_row(self, p: QPainter, idx: int, rect: QRectF):
        kind, obj = self._rows[idx]
        x, y, w, h = rect.x(), rect.y(), rect.width(), rect.height()
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        surface = QColor(self.theme.surface)
        divider = QColor(self.theme.divider)

        if kind == "local":
            name = user_display_name(obj)
            uname = user_username(obj)
            status_txt = format_user_status(obj)
            online = is_user_online(obj)
            av_file = (obj.get("profile_photo") or {}).get("small")
        else:
            name = str(obj.get("title") or "Result")
            uname = str(obj.get("username") or "")
            status_txt = "global result"
            u = obj.get("user") or {}
            online = is_user_online(u)
            av_file = (u.get("profile_photo") or {}).get("small") or ((obj.get("chat") or {}).get("photo") or {}).get("small")

        av = QRectF(x + 2, y + 9, 44, 44)
        img = self.state.media.request_file_image(av_file, 88, 88, auto_download=True) if av_file else None
        if img is not None and not img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(av, img)
        else:
            p.fillRect(av, self.theme.accent_tint(60) if online else surface)
            p.setPen(fg)
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 15))
            p.drawText(av, Qt.AlignCenter, initials(name))

        if online:
            p.fillRect(QRectF(av.right() - 11, av.bottom() - 11, 11, 11), QColor(self.theme.bg))
            p.fillRect(QRectF(av.right() - 9, av.bottom() - 9, 9, 9), QColor("#43b581"))

        if uname:
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 12))
            p.setPen(accent)
            p.drawText(QRectF(x + w - 130, y + 10, 128, 20), Qt.AlignVCenter | Qt.AlignRight, f"@{uname}")

        p.setFont(ztos._font(ztos.FONT_REGULAR, 17))
        p.setPen(fg)
        p.drawText(QRectF(x + 56, y + 8, max(40, w - 190), 24), Qt.AlignVCenter | Qt.AlignLeft, name)

        p.setFont(ztos._font(ztos.FONT_REGULAR, 13))
        p.setPen(accent if online else fg_dim)
        p.drawText(QRectF(x + 56, y + 34, max(40, w - 60), 20), Qt.AlignVCenter | Qt.AlignLeft, status_txt)

        p.setPen(QPen(divider, 1))
        p.drawLine(QPointF(x + 56, y + h - 1), QPointF(x + w, y + h - 1))

    def _on_row_tap(self, idx: int):
        ztos.haptic("tap")
        kind, obj = self._rows[idx]
        if kind == "local":
            self._open_user_chat(int(obj.get("id") or 0))
            return
        chat = obj.get("chat")
        if chat:
            cid = int(chat.get("id") or 0)
            self.state.chats[cid] = chat
            self.app_ref.push(ChatPage(self.app_ref, self.state, self.theme, cid, str(chat.get("title") or "Chat")))
        elif obj.get("user"):
            self._open_user_chat(int(obj["user"].get("id") or 0))

    def _open_user_chat(self, user_id: int):
        if user_id <= 0:
            return
        self.busy(True)

        def done(chat: Optional[dict]):
            self.busy(False)
            if not chat:
                return
            cid = int(chat.get("id") or 0)
            title = str(chat.get("title") or "Chat")
            sub = self.state.chat_subtitle(cid)
            self.app_ref.push(ChatPage(self.app_ref, self.state, self.theme, cid, title, subtitle=sub))

        self.state.open_private_chat(user_id, done)


# ---- Tab 3: You (Profile Hub, Saved Messages, Inline Edit) -------------------

class _TelegramProfileCard(QWidget):
    """Flat Metro profile card displaying avatar, display name, @username, phone & bio."""

    def __init__(self, state: TelegramState, theme: ThemeManager, parent=None):
        super().__init__(parent)
        self.state = state
        self.theme = theme
        self.setFixedHeight(104)
        self.state.user_updated.connect(self.update)
        self.state.media.image_ready.connect(lambda *_: self.update())
        self.theme.changed.connect(self.update)

    def paintEvent(self, ev):
        p = QPainter(self)
        p.setRenderHint(QPainter.TextAntialiasing, True)
        w, h = float(self.width()), float(self.height())
        me = self.state.current_user()
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)

        av = QRectF(0, 8, 76, 76)
        av_file = (me.get("profile_photo") or {}).get("small")
        img = self.state.media.request_file_image(av_file, 152, 152, auto_download=True) if av_file else None
        if img is not None and not img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(av, img)
        else:
            p.fillRect(av, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 24))
            p.drawText(av, Qt.AlignCenter, initials(user_display_name(me)))

        name = user_display_name(me)
        uname = user_username(me)
        phone = str(me.get("phone_number") or "").strip()

        p.setPen(fg)
        p.setFont(ztos._font(ztos.FONT_SEMILIGHT, 22))
        p.drawText(QRectF(90, 8, max(40, w - 92), 30), Qt.AlignVCenter | Qt.AlignLeft, name)

        sub_parts = []
        if uname:
            sub_parts.append(f"@{uname}")
        if phone:
            sub_parts.append(phone if phone.startswith("+") else f"+{phone}")
        p.setPen(accent)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 13))
        p.drawText(QRectF(90, 38, max(40, w - 92), 20), Qt.AlignVCenter | Qt.AlignLeft, " · ".join(sub_parts) or "Telegram")

        p.setPen(fg_dim)
        p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        bio = self.state.my_bio or "No bio set."
        elided = QFontMetricsF(p.font()).elidedText(bio.replace("\n", " "), Qt.ElideRight, max(40.0, w - 92))
        p.drawText(QRectF(90, 62, max(40, w - 92), 20), Qt.AlignVCenter | Qt.AlignLeft, elided)

        p.setPen(QPen(QColor(self.theme.divider), 1))
        p.drawLine(QPointF(0, h - 1), QPointF(w, h - 1))
        p.end()


class YouPage(ztos.Page):
    """Profile hub with Saved Messages shortcut and inline TDLib profile editor."""

    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager):
        super().__init__("you")
        self.app_ref = app
        self.state = state
        self.theme = theme

        self.add(_TelegramProfileCard(state, theme))
        self.space(10)

        self._saved_btn = self.button("saved messages", self._open_saved)
        self._saved_btn.setProperty("accent", True)
        self.space(14)

        self.section("EDIT PROFILE")
        self._first_box = self.textbox("First name", placeholder="first name")
        self._last_box = self.textbox("Last name", placeholder="last name")
        self._user_box = self.textbox("Username", placeholder="username")
        self._bio_box = self.textbox("Bio", placeholder="a few words about you", on_submit=lambda _: self._save_profile())

        self._save_btn = self.button("save profile", self._save_profile)
        self._save_btn.setProperty("accent", True)
        self._status_lbl = self.text("", size=13)

        self.state.user_updated.connect(self._sync)
        self.theme.changed.connect(self._sync)
        self._sync()

    def shown(self):
        self._sync()

    def _open_saved(self):
        ztos.haptic("tap")
        self.busy(True)

        def done(chat: Optional[dict]):
            self.busy(False)
            if not chat:
                return
            cid = int(chat.get("id") or 0)
            self.app_ref.push(ChatPage(self.app_ref, self.state, self.theme, cid, "Saved Messages", subtitle="cloud storage"))

        self.state.open_saved_messages(done)

    def _save_profile(self):
        ztos.haptic("click")
        self.busy(True)
        self._status_lbl.setText("Saving...")

        def done(err: Optional[str]):
            self.busy(False)
            if err:
                self._status_lbl.setText(err)
                self._status_lbl.setStyleSheet(f"color: {self.theme.accent_hex};")
            else:
                self._status_lbl.setText("Profile updated.")
                self._status_lbl.setStyleSheet(f"color: {self.theme.fg_dim};")
                ztos.notify("Telegram", "Profile updated")

        self.state.update_profile(
            self._first_box.text(),
            self._last_box.text(),
            self._user_box.text(),
            self._bio_box.text(),
            on_done=done,
        )

    def _sync(self):
        me = self.state.current_user()
        fn = str(me.get("first_name") or "")
        ln = str(me.get("last_name") or "")
        un = user_username(me)
        bio = self.state.my_bio or ""

        if not self._first_box.field.hasFocus() and self._first_box.text() != fn:
            self._first_box.set_text(fn)
        if not self._last_box.field.hasFocus() and self._last_box.text() != ln:
            self._last_box.set_text(ln)
        if not self._user_box.field.hasFocus() and self._user_box.text() != un:
            self._user_box.set_text(un)
        if not self._bio_box.field.hasFocus() and self._bio_box.text() != bio:
            self._bio_box.set_text(bio)


# ---- Tab 4: Settings, Accent Picker & Active Sessions ----------------------

class AccentPickerPage(ztos.Page):
    """Full-screen 20-swatch Windows Phone accent color override picker."""

    def __init__(self, app: ztos.App, theme: ThemeManager):
        super().__init__("accent color")
        self.app_ref = app
        self.theme = theme

        grid_w = QWidget()
        grid = QGridLayout(grid_w)
        grid.setContentsMargins(0, 4, 0, 8)
        grid.setSpacing(8)
        for i, (name, hex_int) in enumerate(METRO_ACCENTS.items()):
            col = f"#{hex_int:06x}"
            btn = QPushButton(name)
            btn.setFixedHeight(46)
            selected = (name == theme.manual_accent)
            border = "3px solid #ffffff" if selected else "none"
            btn.setStyleSheet(
                f"QPushButton {{ background: {col}; color: #ffffff; border: {border}; "
                f"border-radius: 0px; font-size: 13px; text-align: left; padding-left: 8px; }}"
            )
            btn.clicked.connect(lambda _=False, n=name: self._pick(n))
            grid.addWidget(btn, i // 3, i % 3)
        self.add(grid_w)

    def _pick(self, name: str):
        ztos.haptic("click")
        self.theme.set_manual_accent(name)
        self.app_ref.pop()


class ActiveSessionsPage(ztos.Page):
    """Displays active Telegram sessions synced via TDLib getActiveSessions."""

    def __init__(self, state: TelegramState):
        super().__init__("active sessions")
        self.state = state
        self.state.sessions_updated.connect(self._render)
        self._render(self.state.active_sessions)

    def shown(self):
        self.busy(True)
        self.state.fetch_active_sessions()

    def back(self) -> bool:
        try:
            self.state.sessions_updated.disconnect(self._render)
        except Exception:
            pass
        QTimer.singleShot(500, self.deleteLater)
        return False

    def _render(self, sessions: list):
        self.busy(False)
        self.clear()
        if not sessions:
            self.text("Loading active sessions...", size=14)
            return
        for s in sessions:
            model = str(s.get("device_model") or "Device")
            app_name = str(s.get("application_name") or "Telegram")
            plat = str(s.get("platform") or "")
            country = str(s.get("country") or "")
            cur_tag = " (this device)" if s.get("is_current") else ""
            detail = " · ".join(x for x in (app_name, plat, country) if x)
            self.entry(f"{model}{cur_tag}", detail)


class SettingsPage(ztos.Page):
    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager, on_logout: Callable):
        super().__init__("settings")
        self.app_ref = app
        self.state = state
        self.theme = theme
        self.on_logout = on_logout

        self.section("APPEARANCE")
        self._follow_toggle = self.toggle(
            "Follow system accent",
            on=self.theme.follow_system_accent,
            on_change=self._on_follow_accent,
        )
        self._accent_entry = self.entry(
            "accent color",
            self._accent_detail(),
            on_tap=self._pick_accent,
        )
        self._theme_entry = self.entry(
            "theme",
            self.theme.theme_mode,
            on_tap=self._cycle_theme,
        )

        self.section("MEDIA & DATA")
        self.toggle(
            "Auto-play GIFs",
            on=self.state.auto_play_gifs,
            on_change=self.state.set_auto_play_gifs,
        )
        self.toggle(
            "Auto-download photos",
            on=self.state.auto_download_photos,
            on_change=self.state.set_auto_download_photos,
        )
        self.toggle(
            "Auto-download videos",
            on=self.state.auto_download_videos,
            on_change=self.state.set_auto_download_videos,
        )

        self.section("ACCOUNT & STORAGE")
        self._conn_entry = self.entry("connection", self.state.connection_state)
        self.entry(
            "active sessions",
            "view devices signed into your Telegram account",
            on_tap=lambda: self.app_ref.push(ActiveSessionsPage(self.state)),
        )
        self._cache_entry = self.entry("clear media cache", "tap to check or clear", on_tap=self._clear_cache)
        self.entry("log out", "sign out of this Telegram session", on_tap=self._confirm_logout)

        self.theme.changed.connect(self._sync)
        self.state.connection_changed.connect(lambda _: self._sync(refresh_cache=False))

    def shown(self):
        self._sync(refresh_cache=True)

    def _accent_detail(self) -> str:
        if self.theme.follow_system_accent:
            return f"following ztOS Settings ({self.theme.system_accent_name})"
        return f"manual override ({self.theme.manual_accent})"

    def _cache_detail(self) -> str:
        sz = self.state.media.cache_size_bytes()
        return f"{format_bytes(sz) or '0 B'} cached · tap to clear"

    def _on_follow_accent(self, on: bool):
        self.theme.set_follow_system_accent(on)
        self._sync()

    def _pick_accent(self):
        if self.theme.follow_system_accent:
            self.theme.set_follow_system_accent(False)
            self._follow_toggle.set_on(False)
        self.app_ref.push(AccentPickerPage(self.app_ref, self.theme))

    def _cycle_theme(self):
        ztos.haptic("click")
        order = ["system", "dark", "light"]
        nxt = order[(order.index(self.theme.theme_mode) + 1) % len(order)]
        self.theme.set_theme_mode(nxt)
        self._sync()

    def _clear_cache(self):
        ztos.haptic("tap")
        freed = self.state.media.clear_all(self.state.tdlib)
        self._cache_entry.set_detail(f"cleared {format_bytes(freed) or '0 B'}")

    def _confirm_logout(self):
        ztos.message(
            "Log out?",
            "You will be signed out of Telegram on this device.",
            ["log out", "cancel"],
            lambda idx: self.on_logout() if idx == 0 else None,
        )

    def _sync(self, refresh_cache: bool = False):
        self._accent_entry.set_detail(self._accent_detail())
        self._theme_entry.set_detail(
            f"{self.theme.theme_mode} ({'light' if self.theme.is_light else 'dark'})"
        )
        self._conn_entry.set_detail(self.state.connection_state)
        if refresh_cache and self.isVisible():
            self._cache_entry.set_detail(self._cache_detail())


# ---- Four-Tab Root Pivot with Live Theme-Aware Titles ----------------------

class _ThemedPivotTitles(ztos._PivotTitles):
    """Pivot header synced with ThemeManager (accent caps + dark/light bg/fg)."""

    def __init__(self, pivot: ztos.Pivot, theme: ThemeManager):
        super().__init__(pivot)
        self.theme = theme

    def paintEvent(self, event):
        pivot = self.pivot
        key = (
            pivot.index,
            tuple(pg.title for pg in pivot.pages),
            self.width(),
            ztos._caps(),
            self.theme.accent_hex,
            self.theme.is_light,
        )
        if pivot._x == 0:
            if self._cache is None or self._cache_key != key:
                ratio = self.devicePixelRatioF()
                picture = QPixmap(self.size() * ratio)
                picture.setDevicePixelRatio(ratio)
                q = QPainter(picture)
                self._draw(q)
                q.end()
                self._cache, self._cache_key = picture, key
            QPainter(self).drawPixmap(0, 0, self._cache)
            return
        p = QPainter(self)
        self._draw(p)

    def _draw(self, p: QPainter):
        pivot = self.pivot
        p.setRenderHints(QPainter.Antialiasing | QPainter.TextAntialiasing)
        p.fillRect(self.rect(), QColor(self.theme.bg))
        p.setPen(self.theme.accent)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 11.5))
        p.drawText(QPointF(ztos.MARGIN, 14 + QFontMetricsF(p.font()).ascent()), ztos._caps())

        p.setFont(ztos._font(ztos.FONT_SEMILIGHT, 48))
        fm = QFontMetricsF(p.font())
        width = pivot._title_widths(fm)
        w = float(self.width())
        u = -pivot._x / w
        k0 = math.floor(u)
        f = u - k0
        a, b = pivot._title_pos(k0, width), pivot._title_pos(k0 + 1, width)
        strip = a + f * (b - a)
        self._spans = []
        fg = QColor(self.theme.fg)
        for k in range(k0 - 1, k0 + 4):
            at = ztos.MARGIN - 3 + pivot._title_pos(k, width) - strip
            if at > w or at + width(pivot._at(k)) < 0:
                continue
            light = ztos._clamp01((w * 0.5 + 30 - abs(u - k) * w) / 60)
            p.setOpacity(0.38 + 0.62 * light)
            p.setPen(fg)
            p.drawText(QPointF(at, 24 + fm.ascent()), pivot.pages[pivot._at(k)].title)
            self._spans.append((at, at + width(pivot._at(k)) - 16, k))


class MainPivot(ztos.Pivot):
    """Thumb-friendly 4-tab Windows Phone Pivot: chats · contacts · you · settings."""

    def __init__(self, app: ztos.App, state: TelegramState, theme: ThemeManager, on_logout: Callable):
        self.theme = theme
        self.p_chats = ChatsPage(app, state, theme)
        self.p_contacts = ContactsPage(app, state, theme)
        self.p_you = YouPage(app, state, theme)
        self.p_settings = SettingsPage(app, state, theme, on_logout=on_logout)
        super().__init__([self.p_chats, self.p_contacts, self.p_you, self.p_settings])

        # Replace default _PivotTitles with theme-aware header
        old_titles = self._titles
        themed_titles = _ThemedPivotTitles(self, theme)
        self.layout().replaceWidget(old_titles, themed_titles)
        old_titles.hide()
        old_titles.deleteLater()
        self._titles = themed_titles

        self.theme.changed.connect(self._on_theme_changed)

    def _on_theme_changed(self):
        self._titles._cache = None
        self._titles.update()
        self._texts.clear()
        self._snaps.clear()
        self._idle.start()
