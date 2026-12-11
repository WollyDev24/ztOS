# SPDX-License-Identifier: GPL-2.0-or-later
"""ztOS Discord: fast, lightweight, native Metro-themed Discord client.

Built directly on the ztOS SDK (Python + PySide6 + native GLES renderer),
live-synced to ztOS Settings' Metro accent color and Dark/Light theme.
"""
from __future__ import annotations

import atexit

from PySide6.QtCore import Qt

import ztos
from chat_view import ChatPage
from state import DiscordState
from theme import ThemeManager
from views import LoginPage, MainPivot


def main() -> int:
    app = ztos.App()
    store = ztos.store("settings")

    theme = ThemeManager(store)
    theme.apply()

    state = DiscordState(store)
    atexit.register(state.shutdown)

    # Trim transient RAM caches and return freed heap pages to Linux when backgrounded
    def on_app_state(app_state):
        if app_state != Qt.ApplicationActive:
            if isinstance(app.page, ChatPage):
                app.page.msg_list.pause_all_gifs()
            state.trim_memory(background=True)

    app.qt.applicationStateChanged.connect(on_app_state)

    def show_login():
        state.logout()
        while len(app.stack) > 1:
            old = app.stack.pop(0)
            app._layout.removeWidget(old)
            old.hide()
        app.replace(LoginPage(app, state, theme))

    def on_auth_changed(logged_in: bool):
        if logged_in and not isinstance(app.page, MainPivot):
            while len(app.stack) > 1:
                old = app.stack.pop(0)
                app._layout.removeWidget(old)
                old.hide()
            app.replace(MainPivot(app, state, theme, on_logout=show_login))

    state.auth_changed.connect(on_auth_changed)

    if state.try_auto_login():
        first_page = MainPivot(app, state, theme, on_logout=show_login)
    else:
        first_page = LoginPage(app, state, theme)

    return app.run(first_page)


if __name__ == "__main__":
    raise SystemExit(main())
