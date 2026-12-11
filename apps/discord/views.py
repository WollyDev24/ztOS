# SPDX-License-Identifier: GPL-2.0-or-later
"""Four-tab Metro UI views for ztOS Discord: Servers, Messages, You, Settings.

Uses ztOS's native Page, Pivot, _Pressable (Windows Phone tilt), Toggle,
TextBox, and turnstile page transitions, with strictly flat 0px geometry and
live system accent color binding.
"""
from __future__ import annotations

import math
from typing import Callable, Dict, List, Optional, Set

from PySide6.QtCore import QPointF, QRectF, Qt, QTimer
from PySide6.QtGui import QColor, QGuiApplication, QImage, QPainter, QPen, QPixmap
from PySide6.QtWidgets import (
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

import ztos
from auth_helpers import LocalWebLoginServer, RemoteAuthQR, email_password_login, submit_totp
from chat_view import ChatPage, _initials
from discord_api import avatar_url, guild_icon_url
from media_views import format_bytes
from state import DiscordState, relative_time, snowflake_ts
from theme import METRO_ACCENTS, PRESENCE_COLORS, ThemeManager


# ---- Virtualized List Page (O(visible) paint, zero widget churn, 0MB bloat) --

class _VirtualListCanvas(QWidget):
    """Paints only visible fixed-height rows; zero child widgets, 60fps scrolling."""

    def __init__(self, row_h: int, theme: ThemeManager, paint_row: Callable,
                 on_tap: Callable[[int], None], empty_text_fn: Callable[[], str], parent=None):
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
                c = QColor(self.theme.accent)
                c.setAlpha(40)
                p.fillRect(QRectF(0, y, w, self.row_h), c)
            self._paint_row(p, idx, QRectF(ztos.MARGIN, y, w - 2 * ztos.MARGIN, self.row_h))
        p.end()

    def cancel_press(self):
        """Clear active press highlight when ztos._Finger takes over a scroll drag."""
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

        # Coalescing repaint timer (prevents bursts of Gateway/image events from flooding UI)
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
        """Tell parent Pivot that this tab's contents/scroll changed so swipe snapshots stay fresh."""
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


# ---- Sub-page: Server Channels (Virtualized) ---------------------------------

class GuildChannelsPage(VirtualListPage):
    """Virtualized collapsible category and text-channel list for a Discord guild."""

    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager, guild: dict):
        super().__init__(guild.get("name", "server").lower(), row_h=48, theme=theme)
        self.app_ref = app
        self.state = state
        self.guild = guild
        self.guild_id = guild.get("id", "")
        self._collapsed: Set[str] = set()
        self._items: List[tuple] = []  # ("cat", cat_dict) | ("ch", ch_dict)

        self.state.channels_updated.connect(self._on_channels)
        self.state.guilds_updated.connect(self._rebuild)

    def shown(self):
        if self.guild_id not in self.state.guild_channels:
            self.busy(True)
            self.state.fetch_guild_channels(self.guild_id)
        else:
            self._rebuild()

    def back(self) -> bool:
        self._stop()
        try:
            self.state.channels_updated.disconnect(self._on_channels)
            self.state.guilds_updated.disconnect(self._rebuild)
            self.theme.changed.disconnect(self.schedule_repaint)
        except Exception:
            pass
        self._items.clear()
        QTimer.singleShot(500, self.deleteLater)
        return False

    def _on_channels(self, gid: str):
        if gid == self.guild_id:
            self.busy(False)
            self._rebuild()

    def _empty_text(self) -> str:
        return "Loading channels..."

    def _rebuild(self):
        raw = self.state.guild_channels.get(self.guild_id, [])
        items: List[tuple] = []
        if raw:
            categories = sorted([c for c in raw if c.get("type") == 4], key=lambda c: c.get("position", 0))
            text_chans = [c for c in raw if c.get("type") in (0, 5)]
            ungrouped = sorted([c for c in text_chans if not c.get("parent_id")], key=lambda c: c.get("position", 0))
            for ch in ungrouped:
                items.append(("ch", ch))
            for cat in categories:
                cat_id = cat["id"]
                children = sorted(
                    [c for c in text_chans if c.get("parent_id") == cat_id],
                    key=lambda c: c.get("position", 0),
                )
                if not children:
                    continue
                items.append(("cat", cat))
                if cat_id not in self._collapsed:
                    for ch in children:
                        items.append(("ch", ch))
        self._items = items
        self.canvas.set_count(len(items))

    def _paint_row(self, p: QPainter, idx: int, rect: QRectF):
        kind, obj = self._items[idx]
        x, y, w, h = rect.x(), rect.y(), rect.width(), rect.height()
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        divider = QColor(self.theme.divider)

        if kind == "cat":
            collapsed = obj["id"] in self._collapsed
            arrow = "▸" if collapsed else "▾"
            p.setPen(accent)
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 12))
            p.drawText(QRectF(x, y + 12, w, h - 12), Qt.AlignVCenter | Qt.AlignLeft, f"{arrow}  {obj.get('name', 'CATEGORY').upper()}")
            return

        cid = obj.get("id", "")
        unreads = self.state.unread_counts.get(cid, 0)
        mentions = self.state.mention_counts.get(cid, 0)
        if unreads > 0 or mentions > 0:
            p.fillRect(QRectF(x, y + 8, 3, h - 16), accent)

        prefix = "#" if obj.get("type", 0) in (0, 5) else "·"
        p.setPen(accent if unreads > 0 else fg_dim)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 17))
        p.drawText(QRectF(x + 8, y + 6, 18, 22), Qt.AlignVCenter | Qt.AlignLeft, prefix)

        p.setPen(fg)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD if unreads > 0 else ztos.FONT_REGULAR, 17))
        p.drawText(QRectF(x + 26, y + 5, max(40, w - 66), 24), Qt.AlignVCenter | Qt.AlignLeft, obj.get("name", "channel"))

        topic = (obj.get("topic") or "").strip().replace("\n", " ")
        if topic:
            p.setPen(fg_dim)
            p.setFont(ztos._font(ztos.FONT_REGULAR, 11))
            p.drawText(QRectF(x + 26, y + 28, max(40, w - 66), 16), Qt.AlignVCenter | Qt.AlignLeft, topic)

        if mentions > 0:
            badge = QRectF(x + w - 30, y + 13, 28, 20)
            p.fillRect(badge, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 11))
            p.drawText(badge, Qt.AlignCenter, str(min(99, mentions)))

        p.setPen(QPen(divider, 1))
        p.drawLine(QPointF(x + 26, y + h - 1), QPointF(x + w, y + h - 1))

    def _on_row_tap(self, idx: int):
        kind, obj = self._items[idx]
        if kind == "cat":
            ztos.haptic("tick")
            cid = obj["id"]
            if cid in self._collapsed:
                self._collapsed.remove(cid)
            else:
                self._collapsed.add(cid)
            self._rebuild()
        else:
            ztos.haptic("tap")
            self.app_ref.push(ChatPage(
                self.app_ref, self.state, self.theme,
                channel_id=obj["id"],
                title=f"#{obj.get('name', 'channel')}",
                subtitle=self.guild.get("name", "server"),
                guild_id=self.guild_id,
            ))


# ---- Tab 1: Servers (Virtualized with Collapsible Folders) -------------------

class ServersPage(VirtualListPage):
    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager):
        super().__init__("servers", row_h=58, theme=theme)
        self.app_ref = app
        self.state = state
        self._expanded_folders: Set[str] = set()
        self._entries: List[tuple] = []  # ("folder", fkey, folder_dict, [guilds]) | ("guild", guild_dict, in_folder, folder_color)
        self.state.guilds_updated.connect(self._sync)
        self.state.connection_changed.connect(lambda _: self._sync())
        self.state.media.image_ready.connect(lambda *_: self.schedule_repaint())
        self._sync()

    def shown(self):
        self._sync()

    def _folder_qcolor(self, color_int: Optional[int]) -> QColor:
        if isinstance(color_int, int) and color_int > 0:
            return QColor((color_int >> 16) & 0xFF, (color_int >> 8) & 0xFF, color_int & 0xFF)
        return self.theme.accent

    def _sync(self):
        by_id = {str(g.get("id", "")): g for g in self.state.guilds}
        placed: Set[str] = set()
        rows: List[tuple] = []

        for idx, folder in enumerate(self.state.guild_folders):
            members = [by_id[gid] for gid in folder.get("guild_ids", []) if gid in by_id]
            if not members:
                continue
            for m in members:
                placed.add(str(m.get("id", "")))
            is_real_folder = folder.get("id") is not None or len(members) > 1
            if is_real_folder:
                fkey = str(folder.get("id") or f"f_{idx}")
                rows.append(("folder", fkey, folder, members))
                if fkey in self._expanded_folders:
                    fcol = folder.get("color")
                    for m in members:
                        rows.append(("guild", m, True, fcol))
            else:
                rows.append(("guild", members[0], False, None))

        # Any guilds not mentioned in guild_folders go at the end
        for g in self.state.guilds:
            gid = str(g.get("id", ""))
            if gid not in placed:
                rows.append(("guild", g, False, None))

        self._entries = rows
        self.canvas.set_count(len(rows))
        self._invalidate_pivot_snap()

    def _empty_text(self) -> str:
        return "Connecting to Discord..." if self.state.connection_state == "connecting" else "No servers found."

    def _paint_row(self, p: QPainter, idx: int, rect: QRectF):
        row = self._entries[idx]
        x, y, w, h = rect.x(), rect.y(), rect.width(), rect.height()
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        divider = QColor(self.theme.divider)

        if row[0] == "folder":
            _, fkey, folder, members = row
            expanded = fkey in self._expanded_folders
            fcol = self._folder_qcolor(folder.get("color"))

            unreads = mentions = 0
            for m in members:
                u, mn = self.state.guild_unread_info(m.get("id", ""))
                unreads += u
                mentions += mn

            if unreads > 0 or mentions > 0:
                p.fillRect(QRectF(x, y + 10, 3, h - 20), accent)

            # Sharp 0px 42x42 Metro folder tile with 2x2 mini-grid of member icons
            tile = QRectF(x + 8, y + 8, 42, 42)
            bg_c = QColor(fcol)
            bg_c.setAlpha(60)
            p.fillRect(tile, bg_c)
            p.setPen(QPen(fcol, 1))
            p.setBrush(Qt.NoBrush)
            p.drawRect(tile)

            for mi, m in enumerate(members[:4]):
                mx = tile.x() + 3 + (mi % 2) * 19
                my = tile.y() + 3 + (mi // 2) * 19
                cell = QRectF(mx, my, 17, 17)
                iu = guild_icon_url(m, 32)
                img = self.state.media.request_image(iu, 34, 34) if iu else None
                if img is not None and not img.isNull():
                    p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                    p.drawImage(cell, img)
                else:
                    p.fillRect(cell, fcol)
                    p.setPen(QColor("#ffffff"))
                    p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 8))
                    p.drawText(cell, Qt.AlignCenter, _initials(m.get("name", "?"))[:1])

            arrow = "▾" if expanded else "▸"
            fname = (folder.get("name") or "").strip() or "Folder"
            right_pad = 44 if mentions > 0 else 8
            p.setPen(fg)
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 18))
            p.drawText(QRectF(x + 62, y + 6, max(40, w - 62 - right_pad), 28),
                       Qt.AlignVCenter | Qt.AlignLeft, f"{arrow} {fname}")

            sub = f"{len(members)} servers" + (f" · {unreads} unread" if unreads > 0 else "")
            p.setPen(accent if unreads > 0 else fg_dim)
            p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
            p.drawText(QRectF(x + 62, y + 33, max(40, w - 62 - right_pad), 18), Qt.AlignVCenter | Qt.AlignLeft, sub)

            if mentions > 0:
                badge = QRectF(x + w - 34, y + 17, 30, 22)
                p.fillRect(badge, accent)
                p.setPen(QColor("#ffffff"))
                p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 12))
                p.drawText(badge, Qt.AlignCenter, str(min(99, mentions)))

            p.setPen(QPen(divider, 1))
            p.drawLine(QPointF(x + 62, y + h - 1), QPointF(x + w, y + h - 1))
            return

        # Normal guild row (optionally indented inside an expanded folder)
        _, g, in_folder, folder_color = row
        indent = 16.0 if in_folder else 0.0
        if in_folder:
            p.fillRect(QRectF(x + 12, y, 2, h), self._folder_qcolor(folder_color))

        unreads, mentions = self.state.guild_unread_info(g.get("id", ""))
        if unreads > 0 or mentions > 0:
            p.fillRect(QRectF(x + indent, y + 10, 3, h - 20), accent)

        tile = QRectF(x + indent + 8, y + 8, 42, 42)
        icon_u = guild_icon_url(g, 64)
        img = self.state.media.request_image(icon_u, 84, 84) if icon_u else None
        if img is not None and not img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(tile, img)
        else:
            p.fillRect(tile, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 15))
            p.drawText(tile, Qt.AlignCenter, _initials(g.get("name", "?")))

        tx = x + indent + 62
        right_pad = 44 if mentions > 0 else 8
        p.setPen(fg)
        p.setFont(ztos._font(ztos.FONT_SEMILIGHT if unreads == 0 else ztos.FONT_SEMIBOLD, 19))
        p.drawText(QRectF(tx, y + 6, max(40, w - indent - 62 - right_pad), 28), Qt.AlignVCenter | Qt.AlignLeft, g.get("name", "Server"))

        sub = f"{unreads} unread" if unreads > 0 else "channels"
        p.setPen(accent if unreads > 0 else fg_dim)
        p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        p.drawText(QRectF(tx, y + 33, max(40, w - indent - 62 - right_pad), 18), Qt.AlignVCenter | Qt.AlignLeft, sub)

        if mentions > 0:
            badge = QRectF(x + w - 34, y + 17, 30, 22)
            p.fillRect(badge, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 12))
            p.drawText(badge, Qt.AlignCenter, str(min(99, mentions)))

        p.setPen(QPen(divider, 1))
        p.drawLine(QPointF(tx, y + h - 1), QPointF(x + w, y + h - 1))

    def _on_row_tap(self, idx: int):
        row = self._entries[idx]
        if row[0] == "folder":
            ztos.haptic("tick")
            fkey = row[1]
            if fkey in self._expanded_folders:
                self._expanded_folders.remove(fkey)
            else:
                self._expanded_folders.add(fkey)
            self._sync()
        else:
            ztos.haptic("tap")
            self.app_ref.push(GuildChannelsPage(self.app_ref, self.state, self.theme, row[1]))


# ---- Tab 2: Messages / DMs (Virtualized) -------------------------------------

class MessagesPage(VirtualListPage):
    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager):
        self._filter = ztos._Field()
        self._filter.setPlaceholderText("filter conversations...")
        self._filter.setFixedHeight(36)
        super().__init__("messages", row_h=64, theme=theme, top_widget=self._filter)
        self.app_ref = app
        self.state = state
        self._query = ""
        self._filtered: List[dict] = []

        self._filter.textChanged.connect(self._on_filter)
        self.state.dms_updated.connect(self._sync)
        self.state.presence_updated.connect(lambda *_: self.schedule_repaint())
        self.state.media.image_ready.connect(lambda *_: self.schedule_repaint())
        self._sync()

    def shown(self):
        self._sync()

    def _on_filter(self, text: str):
        self._query = text.strip().lower()
        self._sync()

    def _sync(self):
        dms = self.state.dm_channels
        if self._query:
            q = self._query
            dms = [
                dm for dm in dms
                if q in (
                    f"{dm.get('name', '')} "
                    + " ".join((r.get("global_name") or "") + " " + (r.get("username") or "") for r in (dm.get("recipients") or []))
                    + " " + self.state.last_message_preview.get(dm.get("id", ""), "")
                ).lower()
            ]
        self._filtered = dms
        self.canvas.set_count(len(dms))
        self._invalidate_pivot_snap()

    def _empty_text(self) -> str:
        return "No matching conversations." if self._query else "No direct messages."

    def _paint_row(self, p: QPainter, idx: int, rect: QRectF):
        dm = self._filtered[idx]
        x, y, w, h = rect.x(), rect.y(), rect.width(), rect.height()
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        surface = QColor(self.theme.surface)
        divider = QColor(self.theme.divider)

        recipients = dm.get("recipients") or []
        peer = recipients[0] if recipients else {}
        if dm.get("type") == 3:
            display_name = dm.get("name") or ", ".join(
                r.get("global_name") or r.get("username") or "?" for r in recipients[:3]
            ) or "Group DM"
            av_u = ""
            peer_id = ""
        else:
            display_name = peer.get("global_name") or peer.get("username") or "Direct Message"
            av_u = avatar_url(peer, 64) if peer.get("avatar") else ""
            peer_id = peer.get("id", "")

        cid = dm.get("id", "")
        unreads = self.state.unread_counts.get(cid, 0)
        presence = self.state.presences.get(peer_id, "offline") if peer_id else "online"

        # Subtle Nameplate background strip on 1:1 DM rows (aspect-fill, right-aligned artwork)
        if peer_id:
            np_u = self.state.nameplate_url_for(peer)
            if np_u:
                np_img = self.state.media.request_image(np_u, int(w * 2), int(h * 2))
                if np_img is not None and not np_img.isNull():
                    np_rect = QRectF(x, y + 2, w, h - 4)
                    iw, ih = float(np_img.width()), float(np_img.height())
                    scale = max(np_rect.width() / max(1.0, iw), np_rect.height() / max(1.0, ih))
                    sw, sh = np_rect.width() / scale, np_rect.height() / scale
                    sx, sy = max(0.0, iw - sw), (ih - sh) / 2.0
                    p.save()
                    p.setOpacity(0.42)
                    p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                    p.drawImage(np_rect, np_img, QRectF(sx, sy, sw, sh))
                    p.restore()

        av = QRectF(x + 4, y + 10, 44, 44)
        img = self.state.media.request_image(av_u, 88, 88) if av_u else None
        if img is not None and not img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(av, img)
        else:
            p.fillRect(av, accent if dm.get("type") == 3 else surface)
            p.setPen(QColor("#ffffff") if dm.get("type") == 3 else fg)
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 15))
            p.drawText(av, Qt.AlignCenter, _initials(display_name))

        # Avatar Decoration overlay on DM avatar
        if peer_id:
            dec_u = self.state.avatar_decoration_url_for(peer, size=96)
            if dec_u:
                dec_img = self.state.media.request_image(dec_u, 108, 108)
                if dec_img is not None and not dec_img.isNull():
                    pad = 4.4
                    p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                    p.drawImage(av.adjusted(-pad, -pad, pad, pad), dec_img)

        if peer_id:
            pcol = QColor(PRESENCE_COLORS.get(presence, PRESENCE_COLORS["offline"]))
            p.fillRect(QRectF(av.right() - 11, av.bottom() - 11, 11, 11), QColor(self.theme.bg))
            p.fillRect(QRectF(av.right() - 9, av.bottom() - 9, 9, 9), pcol)

        ts_str = relative_time(snowflake_ts(dm.get("last_message_id") or cid))
        p.setFont(ztos._font(ztos.FONT_REGULAR, 11))
        p.setPen(accent if unreads > 0 else fg_dim)
        p.drawText(QRectF(x + w - 58, y + 10, 56, 18), Qt.AlignVCenter | Qt.AlignRight, ts_str)

        p.setFont(ztos._font(ztos.FONT_SEMIBOLD if unreads > 0 else ztos.FONT_REGULAR, 17))
        p.setPen(fg)
        p.drawText(QRectF(x + 58, y + 8, max(40, w - 118), 24), Qt.AlignVCenter | Qt.AlignLeft, display_name)

        preview = self.state.last_message_preview.get(cid) or "tap to open conversation"
        p.setFont(ztos._font(ztos.FONT_REGULAR, 13))
        p.setPen(fg_dim)
        badge_space = 34 if unreads > 0 else 4
        p.drawText(QRectF(x + 58, y + 33, max(40, w - 62 - badge_space), 20), Qt.AlignVCenter | Qt.AlignLeft, preview)

        if unreads > 0:
            badge = QRectF(x + w - 30, y + 33, 26, 20)
            p.fillRect(badge, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 11))
            p.drawText(badge, Qt.AlignCenter, str(min(99, unreads)))

        p.setPen(QPen(divider, 1))
        p.drawLine(QPointF(x + 58, y + h - 1), QPointF(x + w, y + h - 1))

    def _on_row_tap(self, idx: int):
        ztos.haptic("tap")
        dm = self._filtered[idx]
        recipients = dm.get("recipients") or []
        if dm.get("type") == 3:
            title = dm.get("name") or "group dm"
            sub = f"{len(recipients) + 1} members"
        else:
            peer = recipients[0] if recipients else {}
            title = peer.get("global_name") or peer.get("username") or "direct message"
            sub = self.state.presences.get(peer.get("id", ""), "offline")
        self.app_ref.push(ChatPage(self.app_ref, self.state, self.theme, dm["id"], title, subtitle=sub))


# ---- Tab 3: You (Profile & Presence) -----------------------------------------

class _ProfileCard(QWidget):
    """Flat Metro profile header with banner, square avatar + decor, nameplate, name & handle."""

    def __init__(self, state: DiscordState, theme: ThemeManager, parent=None):
        super().__init__(parent)
        self.state = state
        self.theme = theme
        self.setFixedHeight(176)
        self.state.media.image_ready.connect(lambda *_: self.update())
        self.state.user_updated.connect(self.update)
        self.theme.changed.connect(self.update)

    def paintEvent(self, ev):
        p = QPainter(self)
        p.setRenderHint(QPainter.TextAntialiasing, True)
        w, h = float(self.width()), float(self.height())
        user = self.state.current_user
        accent = self.theme.accent
        fg = QColor(self.theme.fg)
        fg_dim = QColor(self.theme.fg_dim)
        bg = QColor(self.theme.bg)

        # Full-width Metro Banner (84px tall)
        banner_rect = QRectF(0, 0, w, 84)
        b_url = self.state.banner_url_for(user, size=480)
        b_img = self.state.media.request_image(b_url, int(w * 2), 168) if b_url else None
        if b_img is not None and not b_img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            iw, ih = float(b_img.width()), float(b_img.height())
            scale = max(banner_rect.width() / max(1.0, iw), banner_rect.height() / max(1.0, ih))
            sw, sh = banner_rect.width() / scale, banner_rect.height() / scale
            sx, sy = (iw - sw) / 2.0, (ih - sh) / 2.0
            p.drawImage(banner_rect, b_img, QRectF(sx, sy, sw, sh))
        else:
            bc = user.get("banner_color")
            ac = user.get("accent_color")
            if isinstance(bc, str) and QColor.isValidColorName(bc):
                fill_c = QColor(bc)
            elif isinstance(ac, int) and ac > 0:
                fill_c = QColor((ac >> 16) & 0xFF, (ac >> 8) & 0xFF, ac & 0xFF)
            else:
                fill_c = accent
            p.fillRect(banner_rect, fill_c)

        # Nameplate strip behind display name & handle (aspect-fill, right-aligned, no squashing)
        np_rect = QRectF(86, 90, max(40.0, w - 86), 74)
        np_u = self.state.nameplate_url_for(user)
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

        # 76x76 sharp square avatar overlapping banner + decor
        av = QRectF(4, 46, 76, 76)
        p.fillRect(av.adjusted(-3, -3, 3, 3), bg)
        av_u = avatar_url(user, 128) if user.get("avatar") else ""
        img = self.state.media.request_image(av_u, 152, 152) if av_u else None
        if img is not None and not img.isNull():
            p.setRenderHint(QPainter.SmoothPixmapTransform, True)
            p.drawImage(av, img)
        else:
            p.fillRect(av, accent)
            p.setPen(QColor("#ffffff"))
            p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 26))
            name = user.get("global_name") or user.get("username") or "?"
            p.drawText(av, Qt.AlignCenter, _initials(name))

        # Presence strip along bottom of avatar
        pcol = QColor(PRESENCE_COLORS.get(self.state.user_status, PRESENCE_COLORS["online"]))
        p.fillRect(QRectF(av.x(), av.bottom() - 5, av.width(), 5), pcol)

        # Avatar Decoration overlay
        dec_u = self.state.avatar_decoration_url_for(user, size=128)
        if dec_u:
            dec_img = self.state.media.request_image(dec_u, 180, 180)
            if dec_img is not None and not dec_img.isNull():
                pad = 7.5
                p.setRenderHint(QPainter.SmoothPixmapTransform, True)
                p.drawImage(av.adjusted(-pad, -pad, pad, pad), dec_img)

        display = user.get("global_name") or user.get("username") or "Not signed in"
        handle = f"@{user.get('username', '')}" if user.get("username") else ""

        p.setPen(fg)
        p.setFont(ztos._font(ztos.FONT_SEMILIGHT, 22))
        p.drawText(QRectF(92, 92, w - 96, 30), Qt.AlignVCenter | Qt.AlignLeft, display)

        p.setPen(accent)
        p.setFont(ztos._font(ztos.FONT_SEMIBOLD, 13))
        p.drawText(QRectF(92, 122, w - 96, 20), Qt.AlignVCenter | Qt.AlignLeft, handle)

        status_line = self.state.custom_status or self.state.user_status
        p.setPen(fg_dim)
        p.setFont(ztos._font(ztos.FONT_REGULAR, 12))
        p.drawText(QRectF(92, 142, w - 96, 20), Qt.AlignVCenter | Qt.AlignLeft, status_line)

        p.setPen(QPen(QColor(self.theme.divider), 1))
        p.drawLine(QPointF(0, h - 1), QPointF(w, h - 1))
        p.end()


class YouPage(ztos.Page):
    def __init__(self, state: DiscordState, theme: ThemeManager):
        super().__init__("you")
        self.state = state
        self.theme = theme

        self._card = self.add(_ProfileCard(state, theme))
        self.space(10)

        self._bio_lbl = self.text("", size=14)
        self.section("PRESENCE")

        # 2x2 sharp Metro presence buttons
        grid_w = QWidget()
        grid = QGridLayout(grid_w)
        grid.setContentsMargins(0, 0, 0, 0)
        grid.setSpacing(8)
        self._presence_btns: Dict[str, QPushButton] = {}
        statuses = [
            ("online", "Online"),
            ("idle", "Idle"),
            ("dnd", "Do Not Disturb"),
            ("invisible", "Invisible"),
        ]
        for idx, (key, label) in enumerate(statuses):
            btn = QPushButton(label)
            btn.setFixedHeight(38)
            btn.clicked.connect(lambda _=False, k=key: self._set_status(k))
            grid.addWidget(btn, idx // 2, idx % 2)
            self._presence_btns[key] = btn
        self.add(grid_w)
        self.space(16)

        self.section("CUSTOM STATUS")
        self._status_box = self.textbox(
            "", text=self.state.custom_status,
            placeholder="what are you up to?",
            on_submit=self._save_custom_status,
        )
        self._btn_save = self.button("save status", lambda: self._save_custom_status(self._status_box.text()))
        self._btn_save.setProperty("accent", True)

        self.state.user_updated.connect(self._sync)
        self.theme.changed.connect(self._sync)
        self._sync()

    def shown(self):
        self._sync()

    def _set_status(self, status: str):
        ztos.haptic("click")
        self.state.set_presence(status)

    def _save_custom_status(self, text: str):
        ztos.haptic("tap")
        self.state.set_presence(self.state.user_status, text.strip())
        ztos.notify("Discord", "Status updated")

    def _sync(self):
        bio = self.state.user_bio or "No bio set."
        self._bio_lbl.setText(bio)
        self._bio_lbl.setStyleSheet(f"color: {self.theme.fg_dim};")
        if not self._status_box.field.hasFocus() and self._status_box.text() != self.state.custom_status:
            self._status_box.set_text(self.state.custom_status)
        for key, btn in self._presence_btns.items():
            active = (key == self.state.user_status)
            pcol = PRESENCE_COLORS.get(key, self.theme.accent_hex)
            if active:
                btn.setStyleSheet(
                    f"QPushButton {{ background: {self.theme.accent_hex}; color: #ffffff; "
                    f"border: 2px solid {self.theme.accent_hex}; border-radius: 0px; }}"
                )
            else:
                btn.setStyleSheet(
                    f"QPushButton {{ background: transparent; color: {self.theme.fg}; "
                    f"border: 2px solid {self.theme.divider}; border-left: 5px solid {pcol}; border-radius: 0px; }}"
                )


# ---- Tab 4: Settings & Accent Picker -----------------------------------------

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


class SettingsPage(ztos.Page):
    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager, on_logout: Callable):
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
        self._gif_toggle = self.toggle(
            "Auto-play GIFs",
            on=self.state.auto_play_gifs,
            on_change=self.state.set_auto_play_gifs,
        )
        self._media_toggle = self.toggle(
            "Auto-load images & videos",
            on=self.state.auto_load_media,
            on_change=self.state.set_auto_load_media,
        )

        self.section("ACCOUNT & STORAGE")
        self._conn_entry = self.entry("connection", self.state.connection_state)
        self._cache_entry = self.entry("clear media cache", self._cache_detail(), on_tap=self._clear_cache)
        self.entry("sign out", "remove saved token from this device", on_tap=self._confirm_logout)

        self.theme.changed.connect(self._sync)
        self.state.connection_changed.connect(lambda _: self._sync())

    def shown(self):
        self._sync()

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
        freed = self.state.media.clear_all()
        self._cache_entry.set_detail(f"cleared {format_bytes(freed) or '0 B'}")

    def _confirm_logout(self):
        ztos.message(
            "Sign out?",
            "Your local Discord token will be removed from this device.",
            ["sign out", "cancel"],
            lambda idx: self.on_logout() if idx == 0 else None,
        )

    def _sync(self):
        self._accent_entry.set_detail(self._accent_detail())
        self._theme_entry.set_detail(
            f"{self.theme.theme_mode} ({'light' if self.theme.is_light else 'dark'})"
        )
        self._conn_entry.set_detail(self.state.connection_state)
        self._cache_entry.set_detail(self._cache_detail())


# ---- Easy Login Sub-pages (QR, PC Browser, Email+Password) -------------------

class QRLoginPage(ztos.Page):
    """Scan a QR code with the Discord mobile app on another device — zero typing."""

    def __init__(self, state: DiscordState, theme: ThemeManager):
        super().__init__("scan qr code")
        self.state = state
        self.theme = theme
        self._qr = RemoteAuthQR(self)
        self._qr.qr_ready.connect(self._on_qr_ready)
        self._qr.status_changed.connect(self._on_status)
        self._qr.token_received.connect(self._on_token)
        self._qr.failed.connect(self._on_failed)

        self._status = self.text("Connecting to Discord...", size=14)

        self._qr_box = QLabel()
        self._qr_box.setFixedSize(236, 236)
        self._qr_box.setAlignment(Qt.AlignCenter)
        self._qr_box.setStyleSheet("background: #ffffff; border: 6px solid #ffffff;")
        self._qr_box.setText("loading qr...")
        self.add(self._qr_box)
        self.space(14)

        self._btn_refresh = self.button("refresh qr code", self._restart)
        self._btn_refresh.setProperty("accent", True)
        self.text("Open Discord on another phone → You → Settings → Scan QR Code.", size=13)

    def shown(self):
        self._qr.start()

    def back(self) -> bool:
        self._qr.stop()
        return False

    def _restart(self):
        ztos.haptic("tap")
        self._qr_box.clear()
        self._qr_box.setText("loading qr...")
        self._qr.start()

    def _on_status(self, msg: str):
        self._status.setText(msg)
        self._status.setStyleSheet(f"color: {self.theme.fg_dim};")

    def _on_qr_ready(self, _url: str, png_bytes: bytes):
        img = QImage()
        if png_bytes and img.loadFromData(png_bytes):
            pix = QPixmap.fromImage(img).scaled(224, 224, Qt.KeepAspectRatio, Qt.FastTransformation)
            self._qr_box.setPixmap(pix)
        else:
            self._qr_box.setText("qrencode not found")

    def _on_token(self, token: str):
        ztos.haptic("click")
        self._qr.stop()
        self.state.login(token)

    def _on_failed(self, err: str):
        self._status.setText(err)
        self._status.setStyleSheet(f"color: {self.theme.accent_hex};")


class WebLoginPage(ztos.Page):
    """Open a local URL on your computer browser to paste your token in 2 seconds."""

    def __init__(self, state: DiscordState, theme: ThemeManager):
        super().__init__("from computer")
        self.state = state
        self.theme = theme
        self._srv = LocalWebLoginServer(port=8765, parent=self)
        self._srv.token_received.connect(self._on_token)

        self.text("Open one of these addresses in a browser on your computer, enter the PIN, and paste your token:")
        self._urls_lbl = self.text("starting server...", size=16)
        self.section("PAIRING PIN")
        self._pin_lbl = QLabel("----")
        self._pin_lbl.setFont(ztos._font(ztos.FONT_LIGHT, 52))
        self.add(self._pin_lbl)
        self.space(12)
        self._status = self.text("Waiting for your browser...", size=13)

    def shown(self):
        try:
            urls = self._srv.start()
            self._urls_lbl.setText("\n".join(urls))
            self._urls_lbl.setStyleSheet(f"color: {self.theme.accent_hex}; font-weight: bold;")
            self._pin_lbl.setText(self._srv.pin)
            self._pin_lbl.setStyleSheet(f"color: {self.theme.fg};")
        except Exception as e:
            self._status.setText(f"Could not start local server: {e}")

    def back(self) -> bool:
        self._srv.stop()
        return False

    def _on_token(self, token: str):
        ztos.haptic("click")
        self._status.setText("Token received — signing in...")
        self.state.login(token)


class PasswordLoginPage(ztos.Page):
    """Email & password sign in with TOTP 2FA support."""

    def __init__(self, state: DiscordState, theme: ThemeManager):
        super().__init__("email & password")
        self.state = state
        self.theme = theme
        self._mfa_ticket: Optional[str] = None

        self._email = self.textbox("Email or phone", placeholder="you@example.com")
        self._password = self.textbox("Password", password=True, placeholder="password", on_submit=lambda _: self._submit())
        self._totp = self.textbox("2FA code (if enabled)", placeholder="6-digit code", on_submit=lambda _: self._submit_mfa())
        self._totp.hide()

        self._btn = self.button("sign in", self._submit)
        self._btn.setProperty("accent", True)
        self._err = self.text("", size=13)

    def _submit(self):
        if self._mfa_ticket:
            self._submit_mfa()
            return
        email = self._email.text().strip()
        pw = self._password.text()
        if not email or not pw:
            self._set_err("Enter both email and password.")
            return
        ztos.haptic("tap")
        self._set_err("Signing in...")
        self.busy(True)

        def done(res, err):
            self.busy(False)
            if err is not None:
                self._set_err(str(err))
                return
            if res.get("token"):
                self.state.login(res["token"])
            elif res.get("mfa") and res.get("ticket"):
                self._mfa_ticket = res["ticket"]
                self._totp.show()
                self._btn.setText("verify 2fa code")
                self._set_err("Enter your 6-digit authenticator code.")
            else:
                self._set_err(res.get("error") or "Login failed.")

        self.state.rest.call_async(lambda: email_password_login(email, pw), done)

    def _submit_mfa(self):
        code = self._totp.text().strip()
        if not code or not self._mfa_ticket:
            return
        self.busy(True)
        ticket = self._mfa_ticket

        def done(res, err):
            self.busy(False)
            if err is not None:
                self._set_err(str(err))
                return
            if res.get("token"):
                self.state.login(res["token"])
            else:
                self._set_err(res.get("error") or "Invalid 2FA code.")

        self.state.rest.call_async(lambda: submit_totp(ticket, code), done)

    def _set_err(self, msg: str):
        self._err.setText(msg)
        self._err.setStyleSheet(f"color: {self.theme.accent_hex};")


class LoginPage(ztos.Page):
    """Flat Metro sign-in hub: QR scan, PC browser paste, email+password, token, or demo."""

    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager):
        super().__init__("sign in")
        self.app_ref = app
        self.state = state
        self.theme = theme

        self.section("FAST SIGN IN")
        self.entry(
            "scan qr code",
            "instant login using the Discord app on another phone",
            on_tap=lambda: self.app_ref.push(QRLoginPage(self.state, self.theme)),
        )
        self.entry(
            "sign in from computer",
            "open a local link on your PC browser to paste your token",
            on_tap=lambda: self.app_ref.push(WebLoginPage(self.state, self.theme)),
        )
        self.entry(
            "email & password",
            "sign in with your Discord account and 2FA",
            on_tap=lambda: self.app_ref.push(PasswordLoginPage(self.state, self.theme)),
        )

        self.space(10)
        self.section("OR PASTE TOKEN")
        self._token_box = self.textbox(
            "",
            password=True,
            placeholder="paste token here",
            on_submit=self._do_login,
        )
        row = QWidget()
        row_l = QHBoxLayout(row)
        row_l.setContentsMargins(0, 0, 0, 0)
        row_l.setSpacing(8)
        btn_sign_in = QPushButton("sign in")
        btn_sign_in.setProperty("accent", True)
        btn_sign_in.clicked.connect(lambda: self._do_login(self._token_box.text()))
        btn_paste = QPushButton("paste clipboard")
        btn_paste.clicked.connect(self._paste_clipboard)
        row_l.addWidget(btn_sign_in)
        row_l.addWidget(btn_paste)
        row_l.addStretch(1)
        self.add(row)

        self.space(14)
        self.section("EXPLORE OFFLINE")
        self.entry(
            "preview demo mode",
            "try all 4 Metro tabs, live accent sync & chat without signing in",
            on_tap=self._enter_demo,
        )

        self._err_lbl = self.text("", size=13)
        self.state.error_occurred.connect(self._show_error)

    def _paste_clipboard(self):
        ztos.haptic("tick")
        cb = QGuiApplication.clipboard()
        if cb is not None:
            txt = (cb.text() or "").strip()
            if txt:
                self._token_box.set_text(txt)
            else:
                self._show_error("Clipboard is empty.")

    def _do_login(self, token: str):
        ztos.haptic("tap")
        self._err_lbl.setText("")
        self.state.login(token)

    def _enter_demo(self):
        ztos.haptic("tap")
        self.state.enter_demo_mode()

    def _show_error(self, msg: str):
        self._err_lbl.setText(msg)
        self._err_lbl.setStyleSheet(f"color: {self.theme.accent_hex};")


# ---- Four-Tab Root Pivot -----------------------------------------------------

class MainPivot(ztos.Pivot):
    """Thumb-friendly 4-tab Windows Phone Pivot: servers · messages · you · settings."""

    def __init__(self, app: ztos.App, state: DiscordState, theme: ThemeManager, on_logout: Callable):
        self.p_servers = ServersPage(app, state, theme)
        self.p_messages = MessagesPage(app, state, theme)
        self.p_you = YouPage(state, theme)
        self.p_settings = SettingsPage(app, state, theme, on_logout=on_logout)
        super().__init__([self.p_servers, self.p_messages, self.p_you, self.p_settings])
