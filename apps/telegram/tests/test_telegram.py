# SPDX-License-Identifier: GPL-2.0-or-later
"""Automated tests for ztOS Telegram client."""
from __future__ import annotations

import json
import os
import queue
import stat
import sys
import tempfile
import time
import unittest

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from PySide6.QtCore import QCoreApplication
from PySide6.QtGui import QColor, QImage
from PySide6.QtWidgets import QApplication

import ztos
from auth_views import ApiConfigPage, LoginPage, PhoneLoginPage, QrLoginPage, render_qr_image
from cache import LRUMemoryCache, TelegramMediaManager
from chat_view import ChatPage, ForwardPickerPage
from media_views import LightboxPage, MediaItem, VideoPlayerPage, extract_media_item
from state import TelegramState, chat_kind
from tdlib_client import TdlibWorker, load_api_credentials, save_api_credentials
from theme import METRO_ACCENTS, ThemeManager
from views import AccentPickerPage, ActiveSessionsPage, MainPivot


class _FakeTdBinding:
    """In-memory TDLib binding driving the real TdlibWorker background thread."""

    def __init__(self):
        self.sent: list[dict] = []
        self._incoming: queue.Queue = queue.Queue()
        self.destroyed = False

    def push_event(self, ev: dict):
        self._incoming.put(ev)

    def send(self, query: dict):
        self.sent.append(query)
        t = query.get("@type")
        extra = query.get("@extra")
        if t == "getAuthorizationState":
            self.push_event({
                "@type": "updateAuthorizationState",
                "authorization_state": {"@type": "authorizationStateWaitTdlibParameters"},
            })
        elif t == "setTdlibParameters":
            self.push_event({"@type": "ok", "@extra": extra})
            self.push_event({
                "@type": "updateAuthorizationState",
                "authorization_state": {"@type": "authorizationStateWaitPhoneNumber"},
            })
        elif t == "setAuthenticationPhoneNumber":
            self.push_event({"@type": "ok", "@extra": extra})
            self.push_event({
                "@type": "updateAuthorizationState",
                "authorization_state": {"@type": "authorizationStateWaitCode", "code_info": {}},
            })
        elif t == "checkAuthenticationCode":
            self.push_event({"@type": "ok", "@extra": extra})
            self.push_event({
                "@type": "updateAuthorizationState",
                "authorization_state": {"@type": "authorizationStateWaitPassword", "password_hint": "pet"},
            })
        elif t == "checkAuthenticationPassword":
            self.push_event({"@type": "ok", "@extra": extra})
            self.push_event({
                "@type": "updateAuthorizationState",
                "authorization_state": {"@type": "authorizationStateReady"},
            })
        elif t == "requestQrCodeAuthentication":
            self.push_event({"@type": "ok", "@extra": extra})
            self.push_event({
                "@type": "updateAuthorizationState",
                "authorization_state": {
                    "@type": "authorizationStateWaitOtherDeviceConfirmation",
                    "link": "tg://login?token=ztos-test-token",
                },
            })
        elif t == "getMe":
            self.push_event({
                "@type": "user",
                "@extra": extra,
                "id": 777,
                "first_name": "Test",
                "last_name": "User",
                "usernames": {"editable_username": "testuser"},
                "status": {"@type": "userStatusOnline"},
            })
        elif t == "getContacts":
            self.push_event({"@type": "users", "@extra": extra, "user_ids": []})
        elif t == "loadChats":
            self.push_event({"@type": "ok", "@extra": extra})
        elif t == "close":
            self.push_event(None)

    def receive(self, timeout: float = 1.0):
        try:
            return self._incoming.get(timeout=min(0.05, timeout))
        except queue.Empty:
            return None

    def destroy(self):
        self.destroyed = True


class _DummyStore(ztos.Store):
    def __init__(self, initial=None):
        super().__init__("/tmp/ztos-telegram-test-store.json")
        self.clear()
        if initial:
            self.update(initial)

    def save(self):
        pass


def _pump_events(ms: int = 80):
    deadline = time.monotonic() + ms / 1000.0
    while time.monotonic() < deadline:
        QCoreApplication.processEvents()
        time.sleep(0.005)


class TelegramClientTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = ztos.App()

    def test_theme_live_sync_and_override(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = os.path.join(tmp, "config")
            with open(cfg, "w", encoding="utf-8") as f:
                f.write("accent=cobalt\ntheme=dark\n")

            os.environ.pop("ZTOS_ACCENT", None)
            os.environ.pop("ZTRF_SHELL_THEME", None)
            store = _DummyStore()
            tm = ThemeManager(store, config_path=cfg)
            self.assertEqual(tm.accent_name, "cobalt")
            self.assertFalse(tm.is_light)

            changed = []
            tm.changed.connect(lambda: changed.append((tm.accent_name, tm.is_light)))

            # Simulate ztOS Settings atomic rename update
            tmp_cfg = cfg + ".tmp"
            with open(tmp_cfg, "w", encoding="utf-8") as f:
                f.write("accent=emerald\ntheme=light\n")
            os.replace(tmp_cfg, cfg)
            tm.refresh_from_system()

            self.assertEqual(tm.accent_name, "emerald")
            self.assertEqual(tm.accent.rgb(), QColor(METRO_ACCENTS["emerald"] >> 16, (METRO_ACCENTS["emerald"] >> 8) & 0xFF, METRO_ACCENTS["emerald"] & 0xFF).rgb())
            self.assertTrue(tm.is_light)
            self.assertTrue(len(changed) >= 1)

            # Manual override
            tm.set_follow_system_accent(False)
            tm.set_manual_accent("crimson")
            self.assertEqual(tm.accent_name, "crimson")
            tm.set_follow_system_accent(True)
            self.assertEqual(tm.accent_name, "emerald")
            os.environ.pop("ZTOS_ACCENT", None)

    def test_credentials_env_and_file_without_hardcoded_secrets(self):
        store = _DummyStore()
        old_id = os.environ.pop("TELEGRAM_API_ID", None)
        old_hash = os.environ.pop("TELEGRAM_API_HASH", None)
        try:
            os.environ["TELEGRAM_API_ID"] = "987654"
            os.environ["TELEGRAM_API_HASH"] = "abcdef1234567890"
            aid, ahash, _ = load_api_credentials(store)
            self.assertEqual(aid, 987654)
            self.assertEqual(ahash, "abcdef1234567890")
        finally:
            os.environ.pop("TELEGRAM_API_ID", None)
            os.environ.pop("TELEGRAM_API_HASH", None)
            if old_id is not None:
                os.environ["TELEGRAM_API_ID"] = old_id
            if old_hash is not None:
                os.environ["TELEGRAM_API_HASH"] = old_hash

        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, "telegram.json")
            save_api_credentials(424242, "hash_value_123", path=p)
            mode = stat.S_IMODE(os.stat(p).st_mode)
            self.assertEqual(mode, 0o600)
            with open(p, encoding="utf-8") as f:
                data = json.loads(f.read())
            self.assertEqual(data["api_id"], 424242)

        # Bundled credentials.json fallback & env override
        from unittest.mock import patch
        bundled_bytes = json.dumps({"api_id": 112233, "api_hash": "bundledhashvalue0000000000000000"}).encode("utf-8")
        with patch("tdlib_client._read_json_file", return_value={}), \
             patch("ztos.resource", return_value=bundled_bytes):
            with patch.dict(os.environ, {}, clear=False):
                os.environ.pop("TELEGRAM_API_ID", None)
                os.environ.pop("TELEGRAM_API_HASH", None)
                os.environ.pop("ZTOS_TELEGRAM_API_ID", None)
                os.environ.pop("ZTOS_TELEGRAM_API_HASH", None)
                aid, ahash, _ = load_api_credentials(store)
                self.assertEqual(aid, 112233)
                self.assertEqual(ahash, "bundledhashvalue0000000000000000")

                os.environ["TELEGRAM_API_ID"] = "556677"
                os.environ["TELEGRAM_API_HASH"] = "overridehashvalue000000000000000"
                aid, ahash, _ = load_api_credentials(store)
                self.assertEqual(aid, 556677)
                self.assertEqual(ahash, "overridehashvalue000000000000000")

    def test_tdlib_worker_auth_state_machine_phone_and_qr(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake = _FakeTdBinding()
            worker = TdlibWorker(data_root=tmp, binding_factory=lambda: fake)
            store = _DummyStore({"api_id": 12345, "api_hash": "0123456789abcdef"})
            state = TelegramState(store, tdlib=worker)

            states_seen = []
            state.auth_state_changed.connect(lambda s, _p: states_seen.append(s))

            self.assertTrue(state.start_engine())
            _pump_events(120)
            self.assertIn("wait_phone_number", states_seen)

            # QR request
            state.request_qr_login()
            _pump_events(120)
            self.assertEqual(state.auth_state, "wait_qr")
            self.assertEqual(state.auth_payload.get("link"), "tg://login?token=ztos-test-token")

            # Phone -> Code -> 2FA -> Ready
            state.submit_phone_number("+15550001111")
            _pump_events(120)
            self.assertEqual(state.auth_state, "wait_code")

            state.submit_auth_code("54321")
            _pump_events(120)
            self.assertEqual(state.auth_state, "wait_password")
            self.assertEqual(state.auth_payload.get("password_hint"), "pet")

            state.submit_auth_password("secret")
            _pump_events(120)
            self.assertEqual(state.auth_state, "ready")
            self.assertEqual(state.me_id, 777)

            state.shutdown()
            self.assertTrue(fake.destroyed)

    def test_qr_render(self):
        img = render_qr_image("tg://login?token=ztos-qr-test", 224)
        self.assertIsNotNone(img)
        self.assertFalse(img.isNull())
        self.assertGreaterEqual(img.width(), 100)

    def test_lru_cache_and_media_clear(self):
        with tempfile.TemporaryDirectory() as tmp:
            lru = LRUMemoryCache(max_bytes=50_000, max_items=3)
            for i in range(5):
                im = QImage(64, 64, QImage.Format_RGB32)  # ~16 KB each
                lru.put(f"k{i}", im)
            self.assertLessEqual(len(lru), 3)
            self.assertIsNone(lru.get("k0"))
            self.assertIsNotNone(lru.get("k4"))

            mgr = TelegramMediaManager(files_dir=tmp)
            sample = os.path.join(tmp, "sample.png")
            QImage(48, 48, QImage.Format_RGB32).save(sample, "PNG")
            mgr.on_update_file({"id": 55, "local": {"is_downloading_completed": True, "path": sample}})
            self.assertEqual(mgr.local_path_for({"id": 55}), sample)
            self.assertGreater(mgr.cache_size_bytes(), 0)

            freed = mgr.clear_all()
            self.assertGreater(freed, 0)
            self.assertEqual(mgr.cache_size_bytes(), 0)
            mgr.shutdown()

    def test_chats_contacts_messages_and_offscreen_gui(self):
        store = _DummyStore()
        tm = ThemeManager(store)
        state = TelegramState(store)
        state.enter_demo_mode()

        # Sorting & filtering (including custom folders)
        all_chats = state.sorted_chats("all")
        self.assertTrue(len(all_chats) >= 4)
        self.assertTrue(state.is_saved_messages(all_chats[0]))  # pinned first
        self.assertEqual([chat_kind(c) for c in state.sorted_chats("channel")], ["channel"])
        self.assertEqual([chat_kind(c) for c in state.sorted_chats("group")], ["group"])
        self.assertTrue(all(chat_kind(c) == "dm" for c in state.sorted_chats("dm")))
        dev_folder_chats = state.sorted_chats("folder:2")
        self.assertEqual([c["id"] for c in dev_folder_chats], [2002, 2003])

        # Contact search
        self.assertEqual(len(state.sorted_contacts("elena")), 1)
        global_hits = []
        state.global_search_updated.connect(lambda r: global_hits.extend(r))
        state.search_global_contacts("sora")
        self.assertTrue(len(global_hits) >= 1)

        # Send, edit, forward, delete
        state.send_text_message(2001, "Hello Metro!", reply_to_id=101)
        last_msg = state.messages[2001][-1]
        mid = last_msg["id"]
        state.edit_message(2001, mid, "Hello Metro Edited!")
        self.assertEqual(state.messages[2001][-1]["content"]["text"]["text"], "Hello Metro Edited!")
        before_saved = len(state.messages[2004])
        state.forward_messages(2001, 2004, [mid])
        self.assertEqual(len(state.messages[2004]), before_saved + 1)
        state.delete_messages(2001, [mid])
        self.assertFalse(any(m["id"] == mid for m in state.messages[2001]))

        # Profile update
        state.update_profile("Alex", "Z", "alex_z", "Metro bio")
        self.assertEqual(state.my_bio, "Metro bio")

        # Typing action
        state._on_tdlib_update({
            "@type": "updateChatAction",
            "chat_id": 2001,
            "sender_id": {"@type": "messageSenderUser", "user_id": 1002},
            "action": {"@type": "chatActionTyping"},
        })
        self.assertIn("typing", state.typing_text(2001))

        # Offscreen UI render across all screens and 200+ messages
        for i in range(210):
            state.messages[2001].append({
                "id": 5000 + i,
                "chat_id": 2001,
                "is_outgoing": (i % 2 == 0),
                "date": int(time.time()) + i,
                "sender_id": {"@type": "messageSenderUser", "user_id": 1001 if i % 2 == 0 else 1002},
                "content": {"@type": "messageText", "text": {"text": f"Virtualized message #{i}", "entities": []}},
            })

        pivot = MainPivot(self.app, state, tm, on_logout=lambda: None)
        pivot.resize(360, 640)
        pivot.show()
        _pump_events(60)

        # Switch live accent and verify repaint
        tm.set_follow_system_accent(False)
        tm.set_manual_accent("teal")
        _pump_events(40)

        chat_page = ChatPage(self.app, state, tm, 2001, "Elena Vance", "online")
        chat_page.resize(360, 640)
        chat_page.show()
        chat_page.shown()
        _pump_events(60)

        # Regression: scrolling via _drag_to / _fling must cancel pending long-press hold timer
        from PySide6.QtCore import QEvent, QPointF, Qt
        from PySide6.QtGui import QMouseEvent
        held_msgs = []
        chat_page.msg_list.message_held.connect(lambda m, _p: held_msgs.append(m))
        press_ev = QMouseEvent(
            QEvent.MouseButtonPress, QPointF(100, 120), QPointF(100, 120),
            Qt.LeftButton, Qt.LeftButton, Qt.NoModifier,
        )
        chat_page.msg_list.mousePressEvent(press_ev)
        self.assertTrue(chat_page.msg_list._hold_timer.isActive())
        chat_page._drag_to(max(0.0, chat_page._raw_scroll() - 40.0))
        self.assertFalse(chat_page.msg_list._hold_timer.isActive())
        chat_page._fling(0.2)
        self.assertFalse(chat_page.msg_list._hold_timer.isActive())
        _pump_events(60)
        self.assertEqual(held_msgs, [])

        chat_page.back()

        # Auth & auxiliary pages
        for pg in (
            LoginPage(self.app, state, tm),
            PhoneLoginPage(state, tm),
            QrLoginPage(state, tm),
            ApiConfigPage(self.app, state, tm),
            AccentPickerPage(self.app, tm),
            ActiveSessionsPage(state),
            ForwardPickerPage(self.app, state, tm, 2001, 101),
        ):
            pg.resize(360, 640)
            pg.show()
            _pump_events(20)
            pg.hide()

        photo_item = extract_media_item(state.messages[2001][2])
        self.assertIsNotNone(photo_item)
        lb = LightboxPage(photo_item, state.media, tm)
        lb.resize(360, 640)
        lb.show()
        _pump_events(20)
        lb.back()

        vid_item = MediaItem(kind="video", filename="clip.mp4", duration_s=15.0, size_bytes=123456)
        vp = VideoPlayerPage(vid_item, state.media, tm)
        vp.resize(360, 640)
        vp.show()
        _pump_events(20)
        vp.back()

        state.shutdown()

    def test_custom_chat_folders_and_multi_position(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake = _FakeTdBinding()
            worker = TdlibWorker(data_root=tmp, binding_factory=lambda: fake)
            store = _DummyStore({"api_id": 12345, "api_hash": "0123456789abcdef"})
            tm = ThemeManager(store)
            state = TelegramState(store, tdlib=worker)

            self.assertTrue(state.start_engine())
            _pump_events(80)

            # Simulate TDLib updateChatFolders (modern chatFolderName + legacy title)
            fake.push_event({
                "@type": "updateChatFolders",
                "chat_folders": [
                    {
                        "@type": "chatFolderInfo",
                        "id": 10,
                        "name": {"@type": "chatFolderName", "text": {"@type": "formattedText", "text": "Work", "entities": []}},
                        "icon": {"@type": "chatFolderIcon", "name": "Briefcase"},
                        "color_id": 2,
                    },
                    {
                        "@type": "chatFolderInfo",
                        "id": 20,
                        "title": "News",
                    },
                ],
            })
            fake.push_event({
                "@type": "updateNewChat",
                "chat": {
                    "id": 3001,
                    "type": {"@type": "chatTypePrivate", "user_id": 50},
                    "title": "Alice",
                    "positions": [{"list": {"@type": "chatListMain"}, "order": "500", "is_pinned": False}],
                    "unread_count": 1,
                },
            })
            # Add Alice to both folder 10 and folder 20 via separate updateChatPosition events
            fake.push_event({
                "@type": "updateChatPosition",
                "chat_id": 3001,
                "position": {"list": {"@type": "chatListFolder", "chat_folder_id": 10}, "order": "900", "is_pinned": True},
            })
            fake.push_event({
                "@type": "updateChatPosition",
                "chat_id": 3001,
                "position": {"list": {"@type": "chatListFolder", "chat_folder_id": 20}, "order": "800", "is_pinned": False},
            })
            _pump_events(120)

            self.assertEqual([f["title"] for f in state.chat_folders], ["Work", "News"])
            # Multi-folder membership preserved
            self.assertEqual(len(state.sorted_chats("folder:10")), 1)
            self.assertEqual(len(state.sorted_chats("folder:20")), 1)
            self.assertEqual(state.folder_unread_count(10), 1)

            pivot = MainPivot(self.app, state, tm, on_logout=lambda: None)
            self.assertIn("folder:10", pivot.p_chats._filter_btns)
            self.assertIn("folder:20", pivot.p_chats._filter_btns)
            # Folders load lazily on tap (no startup RPC storm)
            pivot.p_chats._set_filter("folder:10")
            self.assertEqual(len(pivot.p_chats._items), 1)
            pivot.p_chats._set_filter("folder:20")
            folder_loads = [
                q["chat_list"]["chat_folder_id"]
                for q in fake.sent
                if q.get("@type") == "loadChats" and (q.get("chat_list") or {}).get("@type") == "chatListFolder"
            ]
            self.assertEqual(sorted(folder_loads), [10, 20])

            state.shutdown()

    def test_muted_and_scope_notifications(self):
        from unittest.mock import patch

        with tempfile.TemporaryDirectory() as tmp:
            fake = _FakeTdBinding()
            worker = TdlibWorker(data_root=tmp, binding_factory=lambda: fake)
            store = _DummyStore({"api_id": 12345, "api_hash": "0123456789abcdef"})
            state = TelegramState(store, tdlib=worker)

            notified = []
            with patch("ztos.notify", side_effect=lambda title, text: notified.append((title, text))):
                self.assertTrue(state.start_engine())
                _pump_events(80)

                now = int(time.time())
                # Ready + scope settings (channels muted by default)
                fake.push_event({
                    "@type": "updateAuthorizationState",
                    "authorization_state": {"@type": "authorizationStateReady"},
                })
                fake.push_event({
                    "@type": "updateScopeNotificationSettings",
                    "scope": {"@type": "notificationSettingsScopeChannelChats"},
                    "notification_settings": {"mute_for": 2147483647, "use_default_mute_for": False},
                })
                fake.push_event({
                    "@type": "updateScopeNotificationSettings",
                    "scope": {"@type": "notificationSettingsScopePrivateChats"},
                    "notification_settings": {"mute_for": 0, "use_default_mute_for": False},
                })
                # Channel using default scope mute (64-bit channel id, mute_for=0, use_default_mute_for=True)
                fake.push_event({
                    "@type": "updateNewChat",
                    "chat": {
                        "id": -1002178065712,
                        "type": {"@type": "chatTypeSupergroup", "supergroup_id": 2178065712, "is_channel": True},
                        "title": "Muted Channel",
                        "positions": [{"list": {"@type": "chatListMain"}, "order": "100", "is_pinned": False}],
                        "notification_settings": {"mute_for": 0, "use_default_mute_for": True},
                    },
                })
                # Archived DM
                fake.push_event({
                    "@type": "updateNewChat",
                    "chat": {
                        "id": 4002,
                        "type": {"@type": "chatTypePrivate", "user_id": 92},
                        "title": "Archived Friend",
                        "positions": [{"list": {"@type": "chatListArchive"}, "order": "100", "is_pinned": False}],
                        "notification_settings": {"mute_for": 0, "use_default_mute_for": True},
                    },
                })
                # Unmuted DM
                fake.push_event({
                    "@type": "updateNewChat",
                    "chat": {
                        "id": 4003,
                        "type": {"@type": "chatTypePrivate", "user_id": 93},
                        "title": "Unmuted Friend",
                        "positions": [{"list": {"@type": "chatListMain"}, "order": "100", "is_pinned": False}],
                        "notification_settings": {"mute_for": 0, "use_default_mute_for": True},
                    },
                })
                _pump_events(120)

                self.assertTrue(state.is_chat_muted(-1002178065712))
                self.assertTrue(state.is_chat_muted(4002))
                self.assertTrue(state.is_chat_muted(999999))  # unknown chat
                self.assertFalse(state.is_chat_muted(4003))

                # Raw updateNewMessage (with 64-bit chat_id) must NOT fire notify or overflow Signal
                fake.push_event({
                    "@type": "updateNewMessage",
                    "message": {
                        "id": 801, "chat_id": -1002178065712, "is_outgoing": False, "date": now,
                        "content": {"@type": "messageText", "text": {"text": "channel post", "entities": []}},
                    },
                })
                # Muted channel notification group -> suppressed
                fake.push_event({
                    "@type": "updateNotificationGroup",
                    "notification_group_id": 1,
                    "chat_id": -1002178065712,
                    "notification_settings_chat_id": -1002178065712,
                    "added_notifications": [{
                        "id": 11, "date": now + 1, "is_silent": False,
                        "type": {
                            "@type": "notificationTypeNewMessage", "show_preview": True,
                            "message": {"id": 801, "chat_id": -1002178065712, "is_outgoing": False, "content": {"@type": "messageText", "text": {"text": "channel post"}}},
                        },
                    }],
                })
                # Silent notification in unmuted chat -> suppressed
                fake.push_event({
                    "@type": "updateNotificationGroup",
                    "notification_group_id": 2,
                    "chat_id": 4003,
                    "notification_settings_chat_id": 4003,
                    "added_notifications": [{
                        "id": 12, "date": now + 1, "is_silent": True,
                        "type": {
                            "@type": "notificationTypeNewMessage", "show_preview": True,
                            "message": {"id": 802, "chat_id": 4003, "is_outgoing": False, "content": {"@type": "messageText", "text": {"text": "silent ping"}}},
                        },
                    }],
                })
                # Old pre-ready catch-up notification -> suppressed
                fake.push_event({
                    "@type": "updateNotificationGroup",
                    "notification_group_id": 3,
                    "chat_id": 4003,
                    "notification_settings_chat_id": 4003,
                    "added_notifications": [{
                        "id": 13, "date": now - 600, "is_silent": False,
                        "type": {
                            "@type": "notificationTypeNewMessage", "show_preview": True,
                            "message": {"id": 803, "chat_id": 4003, "is_outgoing": False, "content": {"@type": "messageText", "text": {"text": "old sync msg"}}},
                        },
                    }],
                })
                # Live non-silent notification in unmuted chat -> delivered once
                fake.push_event({
                    "@type": "updateNotificationGroup",
                    "notification_group_id": 4,
                    "chat_id": 4003,
                    "notification_settings_chat_id": 4003,
                    "added_notifications": [{
                        "id": 14, "date": now + 2, "is_silent": False,
                        "type": {
                            "@type": "notificationTypeNewMessage", "show_preview": True,
                            "message": {"id": 804, "chat_id": 4003, "is_outgoing": False, "content": {"@type": "messageText", "text": {"text": "Hey there!"}}},
                        },
                    }],
                })
                _pump_events(120)

                self.assertEqual(notified, [("Unmuted Friend", "Hey there!")])
            state.shutdown()

    def test_startup_burst_coalescing(self):
        from unittest.mock import patch

        with tempfile.TemporaryDirectory() as tmp:
            fake = _FakeTdBinding()
            worker = TdlibWorker(data_root=tmp, binding_factory=lambda: fake)
            store = _DummyStore({"api_id": 12345, "api_hash": "0123456789abcdef"})
            state = TelegramState(store, tdlib=worker)

            chat_signals = []
            tile_calls = []
            state.chats_updated.connect(lambda: chat_signals.append(1))
            with patch("ztos.tile_update", side_effect=lambda *a, **k: tile_calls.append(1)):
                self.assertTrue(state.start_engine())
                # Push 1,500 rapid startup events (500 users + 500 chats + 500 positions)
                for i in range(500):
                    uid = 10000 + i
                    cid = 20000 + i
                    fake.push_event({
                        "@type": "updateUser",
                        "user": {"id": uid, "first_name": f"User{i}", "status": {"@type": "userStatusRecently"}},
                    })
                    fake.push_event({
                        "@type": "updateNewChat",
                        "chat": {
                            "id": cid,
                            "type": {"@type": "chatTypePrivate", "user_id": uid},
                            "title": f"Chat {i}",
                            "positions": [],
                            "unread_count": i % 3,
                        },
                    })
                    fake.push_event({
                        "@type": "updateChatPosition",
                        "chat_id": cid,
                        "position": {"list": {"@type": "chatListMain"}, "order": str(1000 + i), "is_pinned": False},
                    })

                deadline = time.monotonic() + 4.0
                while time.monotonic() < deadline:
                    QCoreApplication.processEvents()
                    time.sleep(0.005)
                    if len(state.chats) >= 500 and len(state.users) >= 500 and not worker._pending:
                        break
                # Wait for final coalesced UI & tile flushes
                _pump_events(950)

                self.assertEqual(len(state.users), 500)
                self.assertEqual(len(state.chats), 500)
                self.assertLess(len(chat_signals), 50)
                self.assertLessEqual(len(tile_calls), 5)
            state.shutdown()


if __name__ == "__main__":
    unittest.main()
