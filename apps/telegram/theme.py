# SPDX-License-Identifier: GPL-2.0-or-later
"""Live ztOS Metro accent color and Dark/Light theme synchronization.

Reads ~/.config/ztmetro/config (written by ztOS Settings and read by
ZrnMetroCore / ztmetro), watches it for live updates, and applies strictly flat
Metro styling (0px border-radius, no shadows, no gradients, 1px dividers).
"""
from __future__ import annotations

import os
from typing import Dict, Optional, Tuple

from PySide6.QtCore import QFileSystemWatcher, QObject, QTimer, Signal
from PySide6.QtGui import QColor
from PySide6.QtWidgets import QApplication

import ztos

CONFIG_DIR = os.path.expanduser("~/.config/ztmetro")
CONFIG_PATH = os.path.join(CONFIG_DIR, "config")

# Canonical Windows Phone / ztMETRO 20-color accent palette (matches zrnmetrocore.c & ztos)
METRO_ACCENTS: Dict[str, int] = {
    "lime": 0xA4C400,
    "green": 0x60A917,
    "emerald": 0x008A00,
    "teal": 0x00ABA9,
    "cyan": 0x1BA1E2,
    "cobalt": 0x0050EF,
    "indigo": 0x6A00FF,
    "violet": 0xAA00FF,
    "pink": 0xF472D0,
    "magenta": 0xD80073,
    "crimson": 0xA20025,
    "red": 0xE51400,
    "orange": 0xFA6800,
    "amber": 0xF0A30A,
    "yellow": 0xE3C800,
    "brown": 0x825A2C,
    "olive": 0x6D8764,
    "steel": 0x647687,
    "mauve": 0x76608A,
    "taupe": 0x87794E,
}


def resolve_accent_color(name: str) -> QColor:
    key = (name or "cobalt").strip().lower()
    if key in METRO_ACCENTS:
        val = METRO_ACCENTS[key]
        return QColor((val >> 16) & 0xFF, (val >> 8) & 0xFF, val & 0xFF)
    if key.startswith("#") and QColor.isValidColorName(key):
        return QColor(key)
    val = METRO_ACCENTS["cobalt"]
    return QColor((val >> 16) & 0xFF, (val >> 8) & 0xFF, val & 0xFF)


def read_system_config(config_path: str = CONFIG_PATH) -> Tuple[str, QColor, str]:
    """Read (accent_name, accent_qcolor, theme_name) from ztOS config & env."""
    accent_name = os.environ.get("ZTOS_ACCENT", "").strip().lower()
    theme_name = os.environ.get("ZTRF_SHELL_THEME", "").strip().lower()

    file_accent = ""
    file_theme = ""
    try:
        with open(config_path, "r", encoding="utf-8") as f:
            for line in f:
                key, sep, value = line.partition("=")
                if not sep:
                    continue
                k = key.strip()
                v = value.strip().lower()
                if k == "accent":
                    file_accent = v
                elif k == "theme":
                    file_theme = v
    except OSError:
        pass

    if not accent_name:
        accent_name = file_accent or "cobalt"
    if not theme_name:
        theme_name = file_theme or "dark"
    if theme_name not in ("dark", "light"):
        theme_name = "dark"

    color = resolve_accent_color(accent_name)
    return accent_name, color, theme_name


class ThemeManager(QObject):
    """Watches ztOS system accent & theme and broadcasts live updates."""

    changed = Signal()

    def __init__(
        self,
        store: ztos.Store,
        config_path: str = CONFIG_PATH,
        parent: Optional[QObject] = None,
    ):
        super().__init__(parent)
        self.store = store
        self._config_path = config_path
        self._config_dir = os.path.dirname(config_path) or CONFIG_DIR
        self.follow_system_accent: bool = bool(store.get("follow_system_accent", True))
        self.manual_accent: str = str(store.get("manual_accent", "cobalt"))
        self.theme_mode: str = str(store.get("theme_mode", "system"))  # system | dark | light
        if self.theme_mode not in ("system", "dark", "light"):
            self.theme_mode = "system"

        self._sys_accent_name, self._sys_accent_color, self._sys_theme = read_system_config(self._config_path)
        self._last_mtime: float = self._config_mtime()

        self._watcher = QFileSystemWatcher(self)
        self._arm_watcher()
        self._watcher.fileChanged.connect(self._on_fs_event)
        self._watcher.directoryChanged.connect(self._on_fs_event)

        # Fallback poller handles atomic config.tmp -> config renames cleanly
        self._poll = QTimer(self)
        self._poll.setInterval(1500)
        self._poll.timeout.connect(self._check_mtime)
        self._poll.start()

    def _config_mtime(self) -> float:
        try:
            return os.path.getmtime(self._config_path)
        except OSError:
            return 0.0

    def _arm_watcher(self):
        if os.path.isdir(self._config_dir) and self._config_dir not in self._watcher.directories():
            self._watcher.addPath(self._config_dir)
        if os.path.isfile(self._config_path) and self._config_path not in self._watcher.files():
            self._watcher.addPath(self._config_path)

    def _on_fs_event(self, _path: str = ""):
        self._arm_watcher()
        self.refresh_from_system()

    def _check_mtime(self):
        self._arm_watcher()
        mt = self._config_mtime()
        if mt != self._last_mtime:
            self._last_mtime = mt
            self.refresh_from_system()

    def refresh_from_system(self):
        name, color, theme = read_system_config(self._config_path)
        if (
            name != self._sys_accent_name
            or color.name() != self._sys_accent_color.name()
            or theme != self._sys_theme
        ):
            self._sys_accent_name = name
            self._sys_accent_color = color
            self._sys_theme = theme
            self.apply()
            self.changed.emit()

    # ---- properties ----

    @property
    def system_accent_name(self) -> str:
        return self._sys_accent_name

    @property
    def accent_name(self) -> str:
        return self._sys_accent_name if self.follow_system_accent else self.manual_accent

    @property
    def accent(self) -> QColor:
        return self._sys_accent_color if self.follow_system_accent else resolve_accent_color(self.manual_accent)

    @property
    def accent_hex(self) -> str:
        return self.accent.name()

    def accent_tint(self, alpha: int = 38) -> QColor:
        c = QColor(self.accent)
        c.setAlpha(max(0, min(255, int(alpha))))
        return c

    @property
    def is_light(self) -> bool:
        if self.theme_mode == "light":
            return True
        if self.theme_mode == "dark":
            return False
        return self._sys_theme == "light"

    @property
    def bg(self) -> str:
        return "#ffffff" if self.is_light else "#000000"

    @property
    def bg_alt(self) -> str:
        return "#f2f2f2" if self.is_light else "#121212"

    @property
    def surface(self) -> str:
        return "#e6e6e6" if self.is_light else "#1b1b1b"

    @property
    def fg(self) -> str:
        return "#000000" if self.is_light else "#ffffff"

    @property
    def fg_dim(self) -> str:
        return "#555555" if self.is_light else "#999999"

    @property
    def fg_muted(self) -> str:
        return "#767676" if self.is_light else "#666666"

    @property
    def divider(self) -> str:
        return "#d8d8d8" if self.is_light else "#262626"

    @property
    def input_bg(self) -> str:
        return "#e5e5e5" if self.is_light else "#1f1f1f"

    @property
    def online_color(self) -> str:
        return self.accent_hex

    @property
    def outgoing_bg(self) -> QColor:
        return self.accent_tint(26 if self.is_light else 32)

    @property
    def mention_bg(self) -> str:
        c = self.accent
        return f"rgba({c.red()}, {c.green()}, {c.blue()}, 42)"

    # ---- mutations ----

    def set_follow_system_accent(self, follow: bool):
        self.follow_system_accent = bool(follow)
        self.store["follow_system_accent"] = self.follow_system_accent
        self.store.save()
        self.apply()
        self.changed.emit()

    def set_manual_accent(self, name: str):
        self.manual_accent = name.strip().lower()
        self.store["manual_accent"] = self.manual_accent
        self.store.save()
        self.apply()
        self.changed.emit()

    def set_theme_mode(self, mode: str):
        if mode not in ("system", "dark", "light"):
            mode = "system"
        self.theme_mode = mode
        self.store["theme_mode"] = self.theme_mode
        self.store.save()
        self.apply()
        self.changed.emit()

    def apply(self):
        """Reapply flat Metro stylesheet to the QApplication."""
        if not self.follow_system_accent:
            os.environ["ZTOS_ACCENT"] = self.manual_accent
        else:
            os.environ.pop("ZTOS_ACCENT", None)

        qt = QApplication.instance()
        if qt is None:
            return
        fonts = ", ".join(f'"{f}"' if " " in f else f for f in ztos.FONT_REGULAR)
        acc = self.accent_hex

        qss = f"""
        QWidget {{
            color: {self.fg};
            font-family: {fonts};
            font-size: 15px;
        }}
        #ztosRoot, #ztosPage, #ztosBody {{
            background: {self.bg};
        }}
        QScrollArea, QScrollArea > QWidget > QWidget {{
            background: {self.bg};
            border: none;
        }}
        QScrollBar {{ width: 0px; height: 0px; }}
        QLabel {{ background: transparent; }}
        QPushButton {{
            background: transparent;
            color: {self.fg};
            border: 2px solid {self.fg};
            border-radius: 0px;
            padding: 6px 14px;
            min-height: 28px;
            font-size: 15px;
        }}
        QPushButton:pressed {{
            background: {acc};
            border-color: {acc};
            color: #ffffff;
        }}
        QPushButton:focus {{ outline: none; }}
        QPushButton:disabled {{ color: {self.fg_muted}; border-color: {self.divider}; }}
        QPushButton[accent="true"] {{
            background: {acc};
            border: 2px solid {acc};
            color: #ffffff;
        }}
        QLineEdit, QPlainTextEdit, QTextEdit {{
            background: {self.input_bg};
            color: {self.fg};
            border: 2px solid {self.divider};
            border-radius: 0px;
            padding: 6px 8px;
            font-size: 15px;
            selection-background-color: {acc};
            selection-color: #ffffff;
        }}
        QLineEdit:focus, QPlainTextEdit:focus, QTextEdit:focus {{
            border-color: {acc};
        }}
        QListView {{
            background: {self.bg};
            border: none;
            outline: none;
        }}
        QProgressBar {{
            background: {self.divider};
            border: none;
            border-radius: 0px;
            max-height: 4px;
            color: transparent;
        }}
        QProgressBar::chunk {{ background: {acc}; }}
        """
        qt.setStyleSheet(qss)
        for w in qt.allWidgets():
            w.update()
