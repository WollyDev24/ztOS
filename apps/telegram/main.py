# SPDX-License-Identifier: GPL-2.0-or-later
"""ztOS Telegram: fast, lightweight, native Metro-themed Telegram client.

Built directly on the ztOS SDK (Python + PySide6 + native GLES renderer) and
TDLib, live-synced to ztOS Settings' Metro accent color and Dark/Light theme.
"""
from __future__ import annotations

import atexit
import os

from PySide6.QtCore import Qt

import ztos
from auth_views import LoginPage
from chat_view import ChatPage
from state import TelegramState
from theme import ThemeManager
from views import MainPivot


def main() -> int:
    app = ztos.App()
    store = ztos.store("settings")

    theme = ThemeManager(store)
    theme.apply()

    state = TelegramState(store)
    atexit.register(state.shutdown)

    def on_app_state(app_state):
        if app_state != Qt.ApplicationActive:
            if isinstance(app.page, ChatPage):
                app.page.msg_list.pause_all_animations()
            state.trim_memory(background=True)

    app.qt.applicationStateChanged.connect(on_app_state)

    def _unwind_to_root():
        while len(app.stack) > 1:
            old = app.stack.pop(0)
            app._layout.removeWidget(old)
            old.hide()

    def do_logout():
        state.log_out()
        _unwind_to_root()
        if not isinstance(app.page, LoginPage):
            app.replace(LoginPage(app, state, theme))

    def on_auth_changed(auth_state: str, _payload: dict):
        if auth_state == "ready":
            if not any(isinstance(p, MainPivot) for p in app.stack):
                _unwind_to_root()
                app.replace(MainPivot(app, state, theme, on_logout=do_logout))
        elif auth_state in ("wait_phone_number", "need_api_credentials", "missing_tdjson"):
            if any(isinstance(p, MainPivot) for p in app.stack):
                _unwind_to_root()
                app.replace(LoginPage(app, state, theme))

    state.auth_state_changed.connect(on_auth_changed)

    if os.environ.get("ZTOS_TELEGRAM_DEMO") == "1":
        state.enter_demo_mode()
        first_page = MainPivot(app, state, theme, on_logout=do_logout)
    else:
        state.start_engine()
        if state.auth_state == "ready":
            first_page = MainPivot(app, state, theme, on_logout=do_logout)
        else:
            first_page = LoginPage(app, state, theme)

    return app.run(first_page)


if __name__ == "__main__":
    raise SystemExit(main())
