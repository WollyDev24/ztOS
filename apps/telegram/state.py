# SPDX-License-Identifier: GPL-2.0-or-later
"""Central reactive Telegram state, TDLib update dispatcher, and offline demo mode."""
from __future__ import annotations

import base64
import ctypes
import gc
import time
from datetime import datetime
from typing import Any, Callable, Dict, List, Optional, Tuple

from PySide6.QtCore import QBuffer, QIODevice, QObject, QTimer, Signal
from PySide6.QtGui import QColor, QImage, QPainter

import ztos
from cache import TelegramMediaManager
from tdlib_client import TdlibWorker, load_api_credentials, save_api_credentials

APP_VERSION = ztos.manifest().get("version", "1.0.0")


def relative_time(unix_ts: int | float) -> str:
    if not unix_ts:
        return ""
    ts = float(unix_ts)
    delta = max(0.0, time.time() - ts)
    if delta < 45:
        return "now"
    if delta < 3600:
        return f"{int(delta // 60)}m"
    if delta < 86400:
        return f"{int(delta // 3600)}h"
    if delta < 86400 * 7:
        return datetime.fromtimestamp(ts).strftime("%a")
    return datetime.fromtimestamp(ts).strftime("%b %d")


def format_message_time(unix_ts: int | float) -> str:
    if not unix_ts:
        return ""
    try:
        dt = datetime.fromtimestamp(float(unix_ts))
        now = datetime.now()
        if dt.date() == now.date():
            return dt.strftime("%H:%M")
        return dt.strftime("%b %d %H:%M")
    except Exception:
        return ""


def user_display_name(user: Optional[dict]) -> str:
    if not isinstance(user, dict):
        return "Unknown"
    first = (user.get("first_name") or "").strip()
    last = (user.get("last_name") or "").strip()
    full = f"{first} {last}".strip()
    if full:
        return full
    uname = user_username(user)
    return f"@{uname}" if uname else f"User {user.get('id', '')}".strip()


def user_username(user: Optional[dict]) -> str:
    if not isinstance(user, dict):
        return ""
    usernames = user.get("usernames")
    if isinstance(usernames, dict):
        ed = (usernames.get("editable_username") or "").strip()
        if ed:
            return ed
        active = usernames.get("active_usernames") or []
        if active:
            return str(active[0]).strip()
    return str(user.get("username") or "").strip()


def format_user_status(user: Optional[dict]) -> str:
    if not isinstance(user, dict):
        return "offline"
    st = user.get("status") or {}
    stype = st.get("@type") or ""
    if stype == "userStatusOnline":
        return "online"
    if stype == "userStatusRecently":
        return "last seen recently"
    if stype == "userStatusLastWeek":
        return "last seen within a week"
    if stype == "userStatusLastMonth":
        return "last seen within a month"
    if stype == "userStatusOffline":
        was = int(st.get("was_online") or 0)
        if was <= 0:
            return "offline"
        delta = max(0, int(time.time()) - was)
        if delta < 60:
            return "last seen just now"
        if delta < 3600:
            return f"last seen {delta // 60}m ago"
        if delta < 86400:
            return f"last seen {delta // 3600}h ago"
        return f"last seen {datetime.fromtimestamp(was).strftime('%b %d')}"
    return "last seen a long time ago"


def is_user_online(user: Optional[dict]) -> bool:
    if not isinstance(user, dict):
        return False
    return (user.get("status") or {}).get("@type") == "userStatusOnline"


def chat_kind(chat: Optional[dict]) -> str:
    """Return 'dm' | 'group' | 'channel' for a TDLib chat dict."""
    if not isinstance(chat, dict):
        return "dm"
    ct = chat.get("type") or {}
    t = ct.get("@type") or ""
    if t in ("chatTypePrivate", "chatTypeSecret"):
        return "dm"
    if t == "chatTypeBasicGroup":
        return "group"
    if t == "chatTypeSupergroup":
        return "channel" if ct.get("is_channel") else "group"
    return "dm"


def chat_list_key(chat_list: Optional[dict]) -> Tuple[str, int]:
    """Identify a TDLib chatList uniquely by (@type, chat_folder_id)."""
    if not isinstance(chat_list, dict):
        return ("", 0)
    return (str(chat_list.get("@type") or ""), int(chat_list.get("chat_folder_id") or 0))


def chat_main_position(chat: dict) -> Tuple[bool, int]:
    """Return (is_pinned, order_int) in the main chat list."""
    for pos in chat.get("positions") or []:
        lst = pos.get("list") or {}
        if lst.get("@type") == "chatListMain":
            try:
                order = int(pos.get("order") or 0)
            except (TypeError, ValueError):
                order = 0
            return bool(pos.get("is_pinned")), order
    # Fallback for chats with legacy top-level order/is_pinned
    try:
        order = int(chat.get("order") or 0)
    except (TypeError, ValueError):
        order = 0
    return bool(chat.get("is_pinned")), order


def chat_folder_position(chat: dict, folder_id: int) -> Tuple[bool, int]:
    """Return (is_pinned, order_int) for a specific TDLib chatListFolder."""
    fid = int(folder_id)
    for pos in chat.get("positions") or []:
        lst = pos.get("list") or {}
        if lst.get("@type") == "chatListFolder" and int(lst.get("chat_folder_id") or 0) == fid:
            try:
                order = int(pos.get("order") or 0)
            except (TypeError, ValueError):
                order = 0
            return bool(pos.get("is_pinned")), order
    return False, 0


def folder_display_title(info: Optional[dict]) -> str:
    """Extract folder title across TDLib 1.8.29+ (chatFolderName) and legacy schemas."""
    if not isinstance(info, dict):
        return ""
    name = info.get("name")
    if isinstance(name, dict):
        txt = ((name.get("text") or {}).get("text") or "").strip()
        if txt:
            return txt
    elif isinstance(name, str) and name.strip():
        return name.strip()
    return str(info.get("title") or "").strip()


def chat_scope_type(chat: Optional[dict]) -> str:
    """Return TDLib notificationSettingsScope* @type for a chat."""
    kind = chat_kind(chat)
    if kind == "channel":
        return "notificationSettingsScopeChannelChats"
    if kind == "group":
        return "notificationSettingsScopeGroupChats"
    return "notificationSettingsScopePrivateChats"


def chat_is_archived(chat: Optional[dict]) -> bool:
    """True when the chat is in chatListArchive and not in chatListMain."""
    if not isinstance(chat, dict):
        return False
    in_main = False
    in_archive = False
    for pos in chat.get("positions") or []:
        lst_type = (pos.get("list") or {}).get("@type") or ""
        try:
            order = int(pos.get("order") or 0)
        except (TypeError, ValueError):
            order = 0
        active = order > 0 or bool(pos.get("is_pinned"))
        if not active:
            continue
        if lst_type == "chatListMain":
            in_main = True
        elif lst_type == "chatListArchive":
            in_archive = True
    return in_archive and not in_main


def chat_is_muted(
    chat: Optional[dict],
    scope_settings: Optional[Dict[str, dict]] = None,
) -> bool:
    """Return True if chat is muted (per-chat, default scope, archived, or unknown)."""
    if not isinstance(chat, dict):
        return True
    if chat_is_archived(chat):
        return True
    ns = chat.get("notification_settings") or {}
    if ns.get("use_default_mute_for"):
        scope = (scope_settings or {}).get(chat_scope_type(chat)) or {}
        return int(scope.get("mute_for") or 0) > 0
    return int(ns.get("mute_for") or 0) > 0


def message_text_obj(msg: Optional[dict]) -> dict:
    if not isinstance(msg, dict):
        return {"text": "", "entities": []}
    content = msg.get("content") or {}
    ctype = content.get("@type") or ""
    if ctype == "messageText":
        return content.get("text") or {"text": "", "entities": []}
    if "caption" in content and isinstance(content["caption"], dict):
        return content["caption"]
    return {"text": "", "entities": []}


def message_preview_text(msg: Optional[dict]) -> str:
    if not isinstance(msg, dict):
        return ""
    content = msg.get("content") or {}
    ctype = content.get("@type") or ""
    if ctype == "messageText":
        return str((content.get("text") or {}).get("text") or "").replace("\n", " ").strip()
    if ctype == "messagePhoto":
        cap = str((content.get("caption") or {}).get("text") or "").replace("\n", " ").strip()
        return f"Photo: {cap}" if cap else "Photo"
    if ctype == "messageAnimation":
        cap = str((content.get("caption") or {}).get("text") or "").replace("\n", " ").strip()
        return f"GIF: {cap}" if cap else "GIF"
    if ctype == "messageVideo":
        cap = str((content.get("caption") or {}).get("text") or "").replace("\n", " ").strip()
        return f"Video: {cap}" if cap else "Video"
    if ctype == "messageSticker":
        emoji = str((content.get("sticker") or {}).get("emoji") or "").strip()
        return f"{emoji} Sticker".strip() if emoji else "Sticker"
    if ctype == "messageDocument":
        doc = content.get("document") or {}
        return f"File: {doc.get('file_name') or 'document'}"
    if ctype == "messageVoiceNote":
        return "Voice message"
    if ctype == "messageAudio":
        return "Audio"
    if ctype == "messageCall":
        return "Call"
    return ctype.replace("message", "") or "Message"


def _make_demo_image_pair(w: int, h: int, bg_hex: str, fg_hex: str, label: str) -> Tuple[QImage, str]:
    """Generate a crisp Metro demo image and a tiny base64 JPEG minithumbnail."""
    img = QImage(w, h, QImage.Format_RGB32)
    img.fill(QColor(bg_hex))
    p = QPainter(img)
    p.fillRect(0, 0, w, 12, QColor(fg_hex))
    p.fillRect(18, 28, w - 36, h - 56, QColor("#111111"))
    p.fillRect(26, 36, 36, 36, QColor(fg_hex))
    p.setPen(QColor("#ffffff"))
    p.setFont(ztos._font(ztos.FONT_SEMILIGHT, 18))
    p.drawText(img.rect().adjusted(24, 0, -24, 0), 0x0084, label)  # AlignCenter
    p.end()

    thumb = img.scaled(40, max(24, int(40 * h / max(1, w))))
    buf = QBuffer()
    buf.open(QIODevice.WriteOnly)
    thumb.save(buf, "JPEG", 55)
    b64 = base64.b64encode(bytes(buf.data())).decode("ascii")
    return img, b64


class TelegramState(QObject):
    """Reactive store for Telegram auth, chats, contacts, messages, and settings."""

    auth_state_changed = Signal(str, dict)      # (state_name, payload)
    connection_changed = Signal(str)            # human-readable connection state
    chats_updated = Signal()
    folders_updated = Signal()
    contacts_updated = Signal()
    global_search_updated = Signal(list)
    messages_updated = Signal(object)           # 64-bit chat_id
    typing_updated = Signal(object)             # 64-bit chat_id
    user_updated = Signal()
    sessions_updated = Signal(list)
    error_occurred = Signal(str)

    def __init__(
        self,
        store: ztos.Store,
        tdlib: Optional[TdlibWorker] = None,
        media: Optional[TelegramMediaManager] = None,
        parent: Optional[QObject] = None,
    ):
        super().__init__(parent)
        self.store = store
        self.tdlib = tdlib or TdlibWorker(parent=self)
        self.media = media or TelegramMediaManager(self.tdlib, parent=self)
        self.media.set_tdlib(self.tdlib)

        # Persistent preferences
        self.auto_play_gifs: bool = bool(store.get("auto_play_gifs", True))
        self.auto_download_photos: bool = bool(store.get("auto_download_photos", True))
        self.auto_download_videos: bool = bool(store.get("auto_download_videos", False))

        # Runtime state
        self.demo_mode: bool = False
        self.auth_state: str = "uninitialized"
        self.auth_payload: dict = {}
        self.connection_state: str = "disconnected"
        self.me_id: int = 0
        self.my_bio: str = ""

        self.users: Dict[int, dict] = {}
        self.user_full_info: Dict[int, dict] = {}
        self.contact_ids: List[int] = []
        self.chats: Dict[int, dict] = {}
        self.chat_folders: List[dict] = []
        self.scope_notification_settings: Dict[str, dict] = {}
        self.messages: Dict[int, List[dict]] = {}
        self.open_chat_ids: set[int] = set()
        self.active_sessions: List[dict] = []
        self._ready_at: float = 0.0
        self._notified_ids: set[Tuple[int, int]] = set()

        # chat_id -> {sender_key: (label, expiry_monotonic)}
        self._typing: Dict[int, Dict[str, Tuple[str, float]]] = {}
        self._typing_timer = QTimer(self)
        self._typing_timer.setInterval(1500)
        self._typing_timer.timeout.connect(self._prune_typing)

        self._tdlib_params_sent = False
        self._contacts_loaded = False
        self._contacts_loading = False
        self._chats_loaded = False
        self._demo_next_msg_id = 10000

        # Coalesced UI & live-tile flush state (prevents startup burst freezes)
        self._dirty_chats = False
        self._dirty_contacts = False
        self._dirty_folders = False
        self._dirty_user = False
        self._dirty_msg_chats: set[int] = set()
        self._last_ui_flush: float = 0.0
        self._ui_flush_timer = QTimer(self)
        self._ui_flush_timer.setSingleShot(True)
        self._ui_flush_timer.setInterval(60)
        self._ui_flush_timer.timeout.connect(self._flush_ui_updates)

        self._tile_timer = QTimer(self)
        self._tile_timer.setSingleShot(True)
        self._tile_timer.setInterval(800)
        self._tile_timer.timeout.connect(self._update_live_tile)

        self.tdlib.events_batch_received.connect(self._on_tdlib_batch)
        self.tdlib.worker_error.connect(self._on_worker_error)

    # ---- Credential & Engine lifecycle ----

    def credentials_ready(self) -> Tuple[int, str, str]:
        return load_api_credentials(self.store)

    def save_credentials(self, api_id: int, api_hash: str) -> None:
        self.store["api_id"] = int(api_id)
        self.store["api_hash"] = str(api_hash).strip()
        self.store.save()
        try:
            save_api_credentials(api_id, api_hash)
        except OSError:
            pass

    def start_engine(self) -> bool:
        """Start TDLib worker if credentials and libtdjson are present."""
        self.demo_mode = False
        self._tdlib_params_sent = False
        api_id, api_hash, hint = self.credentials_ready()
        if api_id <= 0 or not api_hash:
            self.auth_state = "need_api_credentials"
            self.auth_payload = {}
            self.auth_state_changed.emit(self.auth_state, self.auth_payload)
            return False

        if self.tdlib.is_running:
            return True

        ok = self.tdlib.start(tdjson_hint=hint)
        if not ok:
            self.auth_state = "missing_tdjson"
            self.auth_payload = {"hint": hint}
            self.auth_state_changed.emit(self.auth_state, self.auth_payload)
            return False

        self.auth_state = "starting"
        self.connection_state = "connecting"
        self.connection_changed.emit(self.connection_state)
        self.tdlib.send({"@type": "getAuthorizationState"})
        return True

    def shutdown(self) -> None:
        self._typing_timer.stop()
        self._ui_flush_timer.stop()
        self._tile_timer.stop()
        self.tdlib.stop()
        self.media.shutdown()

    def _on_worker_error(self, msg: str) -> None:
        self.error_occurred.emit(msg)

    # ---- Auth actions ----

    def _send_tdlib_parameters(self) -> None:
        if self._tdlib_params_sent:
            return
        api_id, api_hash, _ = self.credentials_ready()
        if api_id <= 0 or not api_hash:
            self.auth_state = "need_api_credentials"
            self.auth_state_changed.emit(self.auth_state, {})
            return
        self._tdlib_params_sent = True
        self.tdlib.send({
            "@type": "setTdlibParameters",
            "use_test_dc": False,
            "database_directory": self.tdlib.db_dir,
            "files_directory": self.tdlib.files_dir,
            "database_encryption_key": self.tdlib.db_encryption_key(),
            "use_file_database": True,
            "use_chat_info_database": True,
            "use_message_database": True,
            "use_secret_chats": False,
            "api_id": int(api_id),
            "api_hash": api_hash,
            "system_language_code": "en",
            "device_model": "ztOS Mobile",
            "system_version": "ztOS",
            "application_version": APP_VERSION,
            "enable_storage_optimizer": True,
        }, callback=self._check_error_cb)

    def submit_phone_number(self, phone: str, on_done: Optional[Callable[[Optional[str]], None]] = None) -> None:
        clean = phone.strip()
        if not clean:
            if on_done:
                on_done("Enter your phone number with country code (e.g. +15551234567).")
            return
        self.tdlib.send({
            "@type": "setAuthenticationPhoneNumber",
            "phone_number": clean,
            "settings": {
                "@type": "phoneNumberAuthenticationSettings",
                "allow_flash_call": False,
                "allow_missed_call": False,
                "is_current_phone_number": False,
                "allow_sms_retriever_api": False,
            },
        }, callback=lambda ev: self._forward_err(ev, on_done))

    def request_qr_login(self, on_done: Optional[Callable[[Optional[str]], None]] = None) -> None:
        self.tdlib.send({
            "@type": "requestQrCodeAuthentication",
            "other_user_ids": [],
        }, callback=lambda ev: self._forward_err(ev, on_done))

    def submit_auth_code(self, code: str, on_done: Optional[Callable[[Optional[str]], None]] = None) -> None:
        clean = code.strip()
        if not clean:
            if on_done:
                on_done("Enter the verification code sent by Telegram.")
            return
        self.tdlib.send({
            "@type": "checkAuthenticationCode",
            "code": clean,
        }, callback=lambda ev: self._forward_err(ev, on_done))

    def submit_auth_password(self, password: str, on_done: Optional[Callable[[Optional[str]], None]] = None) -> None:
        if not password:
            if on_done:
                on_done("Enter your 2FA cloud password.")
            return
        self.tdlib.send({
            "@type": "checkAuthenticationPassword",
            "password": password,
        }, callback=lambda ev: self._forward_err(ev, on_done))

    def log_out(self) -> None:
        if self.demo_mode:
            self.demo_mode = False
            self._reset_session_data()
            self.auth_state = "wait_phone_number"
            self.auth_state_changed.emit(self.auth_state, {})
            return
        if self.tdlib.is_running:
            self.tdlib.send({"@type": "logOut"}, callback=self._check_error_cb)
        else:
            self._reset_session_data()
            self.auth_state = "wait_phone_number"
            self.auth_state_changed.emit(self.auth_state, {})

    def _forward_err(self, ev: dict, cb: Optional[Callable[[Optional[str]], None]]) -> None:
        err = ev.get("message") if ev.get("@type") == "error" else None
        if err:
            self.error_occurred.emit(str(err))
        if cb is not None:
            cb(str(err) if err else None)

    def _check_error_cb(self, ev: dict) -> None:
        if ev.get("@type") == "error":
            self.error_occurred.emit(str(ev.get("message") or "TDLib error"))

    def _reset_session_data(self) -> None:
        self.users.clear()
        self.user_full_info.clear()
        self.contact_ids.clear()
        self.chats.clear()
        self.chat_folders.clear()
        self.scope_notification_settings.clear()
        self.messages.clear()
        self.open_chat_ids.clear()
        self.active_sessions.clear()
        self._ready_at = 0.0
        self._notified_ids.clear()
        self._typing.clear()
        self.me_id = 0
        self.my_bio = ""
        self._chats_loaded = False
        self._contacts_loaded = False
        self._contacts_loading = False
        self._dirty_chats = False
        self._dirty_contacts = False
        self._dirty_folders = False
        self._dirty_user = False
        self._dirty_msg_chats.clear()
        self._ui_flush_timer.stop()
        self._tile_timer.stop()
        ztos.tile_clear()

    # ---- TDLib update handling ----

    def _schedule_ui_flush(self, immediate_if_idle: bool = False) -> None:
        if immediate_if_idle and not self._ui_flush_timer.isActive():
            if (time.monotonic() - self._last_ui_flush) >= 0.06:
                self._flush_ui_updates()
                return
        if not self._ui_flush_timer.isActive():
            self._ui_flush_timer.start()

    def _flush_ui_updates(self) -> None:
        self._last_ui_flush = time.monotonic()
        if self._dirty_user:
            self._dirty_user = False
            self.user_updated.emit()
        if self._dirty_folders:
            self._dirty_folders = False
            self.folders_updated.emit()
        if self._dirty_contacts:
            self._dirty_contacts = False
            self.contacts_updated.emit()
        if self._dirty_chats:
            self._dirty_chats = False
            self.chats_updated.emit()
        if self._dirty_msg_chats:
            cids = list(self._dirty_msg_chats)
            self._dirty_msg_chats.clear()
            for cid in cids:
                self.messages_updated.emit(cid)

    def _schedule_live_tile(self) -> None:
        if not self._tile_timer.isActive():
            self._tile_timer.start()

    def _on_tdlib_batch(self, events: list) -> None:
        for ev in events:
            self._apply_tdlib_update(ev)
        # Flush immediately for small idle updates; coalesce heavy startup bursts
        if self._dirty_chats or self._dirty_contacts or self._dirty_folders or self._dirty_user or self._dirty_msg_chats:
            self._schedule_ui_flush(immediate_if_idle=(len(events) <= 4))

    def _on_tdlib_update(self, ev: dict) -> None:
        self._apply_tdlib_update(ev)
        if self._dirty_chats or self._dirty_contacts or self._dirty_folders or self._dirty_user or self._dirty_msg_chats:
            self._flush_ui_updates()

    def _apply_tdlib_update(self, ev: dict) -> None:
        t = ev.get("@type") or ""
        if t == "updateAuthorizationState":
            self._handle_auth_state(ev.get("authorization_state") or {})
        elif t == "updateConnectionState":
            self._handle_connection_state(ev.get("state") or {})
        elif t == "updateUser":
            u = ev.get("user") or {}
            uid = int(u.get("id") or 0)
            if uid:
                self.users[uid] = u
                if uid == self.me_id:
                    self._dirty_user = True
                self._dirty_contacts = True
                self._dirty_chats = True
        elif t == "updateUserStatus":
            uid = int(ev.get("user_id") or 0)
            if uid in self.users:
                self.users[uid]["status"] = ev.get("status") or {}
                self._dirty_contacts = True
                self._dirty_chats = True
        elif t == "updateUserFullInfo":
            uid = int(ev.get("user_id") or 0)
            info = ev.get("user_full_info") or {}
            if uid:
                self.user_full_info[uid] = info
                if uid == self.me_id:
                    self.my_bio = str((info.get("bio") or {}).get("text") or "")
                    self._dirty_user = True
        elif t == "updateNewChat":
            c = ev.get("chat") or {}
            cid = int(c.get("id") or 0)
            if cid:
                self.chats[cid] = c
                self._dirty_chats = True
                self._schedule_live_tile()
        elif t == "updateChatTitle":
            cid = int(ev.get("chat_id") or 0)
            if cid in self.chats:
                self.chats[cid]["title"] = ev.get("title") or ""
                self._dirty_chats = True
        elif t == "updateChatPhoto":
            cid = int(ev.get("chat_id") or 0)
            if cid in self.chats:
                self.chats[cid]["photo"] = ev.get("photo")
                self._dirty_chats = True
        elif t == "updateChatLastMessage":
            cid = int(ev.get("chat_id") or 0)
            if cid in self.chats:
                self.chats[cid]["last_message"] = ev.get("last_message")
                if "positions" in ev:
                    self.chats[cid]["positions"] = ev.get("positions") or []
                self._dirty_chats = True
                self._schedule_live_tile()
        elif t == "updateChatPosition":
            cid = int(ev.get("chat_id") or 0)
            pos = ev.get("position")
            if cid in self.chats and isinstance(pos, dict):
                key = chat_list_key(pos.get("list"))
                positions = [
                    p for p in (self.chats[cid].get("positions") or [])
                    if chat_list_key(p.get("list")) != key
                ]
                if str(pos.get("order") or "0") != "0":
                    positions.append(pos)
                self.chats[cid]["positions"] = positions
                self._dirty_chats = True
        elif t in ("updateChatFolders", "updateChatFilters"):
            raw_folders = ev.get("chat_folders") or ev.get("chat_filters") or []
            parsed: List[dict] = []
            for info in raw_folders:
                if not isinstance(info, dict):
                    continue
                fid = int(info.get("id") or 0)
                title = folder_display_title(info)
                if fid <= 0 or not title:
                    continue
                icon_obj = info.get("icon") or {}
                parsed.append({
                    "id": fid,
                    "title": title,
                    "icon": str(icon_obj.get("name") or info.get("icon_name") or ""),
                    "color_id": int(info.get("color_id") if info.get("color_id") is not None else -1),
                })
            self.chat_folders = parsed
            self._dirty_folders = True
            self._dirty_chats = True
        elif t == "updateChatReadInbox":
            cid = int(ev.get("chat_id") or 0)
            if cid in self.chats:
                self.chats[cid]["last_read_inbox_message_id"] = int(ev.get("last_read_inbox_message_id") or 0)
                self.chats[cid]["unread_count"] = int(ev.get("unread_count") or 0)
                self._dirty_chats = True
                self._schedule_live_tile()
        elif t == "updateChatReadOutbox":
            cid = int(ev.get("chat_id") or 0)
            if cid in self.chats:
                self.chats[cid]["last_read_outbox_message_id"] = int(ev.get("last_read_outbox_message_id") or 0)
                self._dirty_chats = True
                if cid in self.open_chat_ids:
                    self._dirty_msg_chats.add(cid)
        elif t == "updateChatUnreadMentionCount":
            cid = int(ev.get("chat_id") or 0)
            if cid in self.chats:
                self.chats[cid]["unread_mention_count"] = int(ev.get("unread_mention_count") or 0)
                self._dirty_chats = True
        elif t == "updateChatNotificationSettings":
            cid = int(ev.get("chat_id") or 0)
            if cid in self.chats:
                self.chats[cid]["notification_settings"] = ev.get("notification_settings") or {}
                self._dirty_chats = True
        elif t == "updateScopeNotificationSettings":
            scope = (ev.get("scope") or {}).get("@type") or ""
            if scope:
                self.scope_notification_settings[scope] = ev.get("notification_settings") or {}
                self._dirty_chats = True
        elif t == "updateNotificationGroup":
            self._handle_notification_group(ev)
        elif t == "updateNewMessage":
            msg = ev.get("message") or {}
            self._insert_message(msg, notify_if_unmuted=False, coalesce=True)
        elif t == "updateMessageContent":
            cid = int(ev.get("chat_id") or 0)
            mid = int(ev.get("message_id") or 0)
            for m in self.messages.get(cid, []):
                if int(m.get("id") or 0) == mid:
                    m["content"] = ev.get("new_content") or m.get("content")
                    break
            if cid in self.open_chat_ids:
                self._dirty_msg_chats.add(cid)
        elif t == "updateMessageEdited":
            cid = int(ev.get("chat_id") or 0)
            mid = int(ev.get("message_id") or 0)
            for m in self.messages.get(cid, []):
                if int(m.get("id") or 0) == mid:
                    m["edit_date"] = int(ev.get("edit_date") or time.time())
                    break
            if cid in self.open_chat_ids:
                self._dirty_msg_chats.add(cid)
        elif t == "updateMessageSendSucceeded":
            old_id = int(ev.get("old_message_id") or 0)
            msg = ev.get("message") or {}
            cid = int(msg.get("chat_id") or 0)
            if cid:
                lst = self.messages.get(cid, [])
                replaced = False
                for i, m in enumerate(lst):
                    if int(m.get("id") or 0) == old_id:
                        lst[i] = msg
                        replaced = True
                        break
                if not replaced:
                    self._insert_message(msg, notify_if_unmuted=False, coalesce=True)
                else:
                    lst.sort(key=lambda m: int(m.get("id") or 0))
                    self._dirty_msg_chats.add(cid)
        elif t == "updateDeleteMessages":
            cid = int(ev.get("chat_id") or 0)
            ids = {int(x) for x in (ev.get("message_ids") or [])}
            if cid in self.messages and ids:
                self.messages[cid] = [m for m in self.messages[cid] if int(m.get("id") or 0) not in ids]
                self._dirty_msg_chats.add(cid)
        elif t == "updateChatAction":
            self._handle_chat_action(ev)
        elif t == "updateFile":
            self.media.on_update_file(ev.get("file") or {})

    def _handle_auth_state(self, st: dict) -> None:
        t = st.get("@type") or ""
        if t == "authorizationStateWaitTdlibParameters":
            self.auth_state = "wait_tdlib_parameters"
            self.auth_payload = {}
            self._send_tdlib_parameters()
        elif t == "authorizationStateWaitPhoneNumber":
            self.auth_state = "wait_phone_number"
            self.auth_payload = {}
        elif t == "authorizationStateWaitOtherDeviceConfirmation":
            self.auth_state = "wait_qr"
            self.auth_payload = {"link": st.get("link") or ""}
        elif t == "authorizationStateWaitCode":
            self.auth_state = "wait_code"
            self.auth_payload = {"code_info": st.get("code_info") or {}}
        elif t == "authorizationStateWaitPassword":
            self.auth_state = "wait_password"
            self.auth_payload = {
                "password_hint": st.get("password_hint") or "",
                "has_recovery_email_address": bool(st.get("has_recovery_email_address")),
            }
        elif t == "authorizationStateReady":
            self.auth_state = "ready"
            self.auth_payload = {}
            self._on_ready()
        elif t == "authorizationStateLoggingOut":
            self.auth_state = "logging_out"
            self.auth_payload = {}
        elif t == "authorizationStateClosed":
            self._tdlib_params_sent = False
            self._reset_session_data()
            self.auth_state = "closed"
            self.auth_payload = {}
            # Re-open fresh TDLib session after logout so login screen works immediately
            if not self.demo_mode:
                self.tdlib.stop()
                QTimer.singleShot(150, self.start_engine)
        self.auth_state_changed.emit(self.auth_state, self.auth_payload)

    def _handle_connection_state(self, st: dict) -> None:
        t = st.get("@type") or ""
        mapping = {
            "connectionStateWaitingForNetwork": "waiting for network",
            "connectionStateConnectingToProxy": "connecting to proxy",
            "connectionStateConnecting": "connecting",
            "connectionStateUpdating": "updating",
            "connectionStateReady": "connected",
        }
        self.connection_state = mapping.get(t, "connected")
        self.connection_changed.emit(self.connection_state)

    def _on_ready(self) -> None:
        self._ready_at = time.time()
        self._configure_notifications()
        self.fetch_me()
        self.load_chats(limit=25)
        QTimer.singleShot(450, lambda: self.load_chats(limit=60) if self.auth_state == "ready" else None)

    def _configure_notifications(self) -> None:
        if self.demo_mode or not self.tdlib.is_running:
            return
        for scope in (
            "notificationSettingsScopePrivateChats",
            "notificationSettingsScopeGroupChats",
            "notificationSettingsScopeChannelChats",
        ):
            def on_scope(ev: dict, s: str = scope):
                if ev.get("@type") == "scopeNotificationSettings":
                    self.scope_notification_settings[s] = ev
                    self.chats_updated.emit()

            self.tdlib.send({
                "@type": "getScopeNotificationSettings",
                "scope": {"@type": scope},
            }, callback=on_scope)

        self.tdlib.send({
            "@type": "setOption",
            "name": "notification_group_count_max",
            "value": {"@type": "optionValueInteger", "value": "25"},
        })
        self.tdlib.send({
            "@type": "setOption",
            "name": "notification_group_size_max",
            "value": {"@type": "optionValueInteger", "value": "10"},
        })

    def is_chat_muted(self, chat_or_id) -> bool:
        chat = self.chats.get(int(chat_or_id)) if isinstance(chat_or_id, int) else chat_or_id
        return chat_is_muted(chat, self.scope_notification_settings)

    def _handle_notification_group(self, ev: dict) -> None:
        cid = int(ev.get("chat_id") or 0)
        settings_cid = int(ev.get("notification_settings_chat_id") or cid)
        if not cid or cid in self.open_chat_ids:
            return
        chat = self.chats.get(cid) or self.chats.get(settings_cid)
        if chat is None or self.is_chat_muted(chat):
            return

        chat_title = str(chat.get("title") or "Telegram")
        min_date = int(self._ready_at) - 15 if self._ready_at > 0 else 0
        for notif in ev.get("added_notifications") or []:
            if not isinstance(notif, dict) or notif.get("is_silent"):
                continue
            nid = int(notif.get("id") or 0)
            ndate = int(notif.get("date") or 0)
            if min_date and ndate and ndate < min_date:
                continue
            if nid and (cid, nid) in self._notified_ids:
                continue

            ntype = notif.get("type") or {}
            nt = ntype.get("@type") or ""
            body = ""
            if nt == "notificationTypeNewMessage":
                msg = ntype.get("message") or {}
                if msg.get("is_outgoing"):
                    continue
                if ntype.get("show_preview", True):
                    body = message_preview_text(msg) or "New message"
                else:
                    body = "New message"
            elif nt == "notificationTypeNewPushMessage":
                if ntype.get("is_outgoing"):
                    continue
                sender = str(ntype.get("sender_name") or "").strip()
                body = f"{sender}: New message" if sender else "New message"
            elif nt == "notificationTypeNewCall":
                body = "Incoming call"
            else:
                continue

            if nid:
                self._notified_ids.add((cid, nid))
                if len(self._notified_ids) > 500:
                    self._notified_ids.clear()
            ztos.notify(chat_title, body[:160])

    def fetch_me(self) -> None:
        if self.demo_mode:
            return

        def on_me(ev: dict):
            if ev.get("@type") == "user":
                uid = int(ev.get("id") or 0)
                if uid:
                    self.me_id = uid
                    self.users[uid] = ev
                    self.user_updated.emit()
                    self.tdlib.send({"@type": "getUserFullInfo", "user_id": uid})

        self.tdlib.send({"@type": "getMe"}, callback=on_me)

    def load_chats(self, limit: int = 60) -> None:
        if self.demo_mode:
            return
        self.tdlib.send({
            "@type": "loadChats",
            "chat_list": {"@type": "chatListMain"},
            "limit": int(limit),
        }, callback=lambda _ev: setattr(self, "_chats_loaded", True))

    def load_folder_chats(self, folder_id: int, limit: int = 100) -> None:
        if self.demo_mode or not self.tdlib.is_running:
            return
        self.tdlib.send({
            "@type": "loadChats",
            "chat_list": {"@type": "chatListFolder", "chat_folder_id": int(folder_id)},
            "limit": int(limit),
        })

    def ensure_contacts_loaded(self) -> None:
        if not self._contacts_loaded and not self._contacts_loading and not self.demo_mode:
            self.load_contacts()

    def load_contacts(self) -> None:
        if self.demo_mode or not self.tdlib.is_running:
            return
        self._contacts_loading = True

        def on_contacts(ev: dict):
            self._contacts_loading = False
            if ev.get("@type") == "users":
                self.contact_ids = [int(uid) for uid in (ev.get("user_ids") or [])]
                self._contacts_loaded = True
                missing = [uid for uid in self.contact_ids if uid not in self.users]
                for uid in missing[:40]:
                    self.tdlib.send({"@type": "getUser", "user_id": uid})
                self._dirty_contacts = True
                self._schedule_ui_flush(immediate_if_idle=True)

        self.tdlib.send({"@type": "getContacts"}, callback=on_contacts)

    # ---- Chat & Contact Queries ----

    def current_user(self) -> dict:
        return self.users.get(self.me_id, {})

    def sender_name(self, msg: Optional[dict]) -> str:
        if not isinstance(msg, dict):
            return ""
        sid = msg.get("sender_id") or {}
        st = sid.get("@type") or ""
        if st == "messageSenderUser":
            uid = int(sid.get("user_id") or 0)
            return user_display_name(self.users.get(uid) or {"id": uid})
        if st == "messageSenderChat":
            cid = int(sid.get("chat_id") or 0)
            chat = self.chats.get(cid)
            return str(chat.get("title") or "Channel") if chat else "Channel"
        return ""

    def sender_user(self, msg: Optional[dict]) -> Optional[dict]:
        if not isinstance(msg, dict):
            return None
        sid = msg.get("sender_id") or {}
        if sid.get("@type") == "messageSenderUser":
            return self.users.get(int(sid.get("user_id") or 0))
        return None

    def peer_user_for_chat(self, chat: Optional[dict]) -> Optional[dict]:
        if not isinstance(chat, dict):
            return None
        ct = chat.get("type") or {}
        if ct.get("@type") in ("chatTypePrivate", "chatTypeSecret"):
            return self.users.get(int(ct.get("user_id") or 0))
        return None

    def is_saved_messages(self, chat: Optional[dict]) -> bool:
        if not isinstance(chat, dict) or not self.me_id:
            return False
        ct = chat.get("type") or {}
        return ct.get("@type") == "chatTypePrivate" and int(ct.get("user_id") or 0) == self.me_id

    def chat_subtitle(self, chat_id: int) -> str:
        chat = self.chats.get(chat_id)
        if not chat:
            return ""
        if self.is_saved_messages(chat):
            return "cloud storage"
        peer = self.peer_user_for_chat(chat)
        if peer is not None:
            return format_user_status(peer)
        kind = chat_kind(chat)
        return "channel" if kind == "channel" else "group"

    def sorted_chats(self, filter_kind: str = "all") -> List[dict]:
        items: List[Tuple[bool, int, int, dict]] = []
        is_folder = filter_kind.startswith("folder:")
        folder_id = 0
        if is_folder:
            try:
                folder_id = int(filter_kind.split(":", 1)[1])
            except ValueError:
                is_folder = False

        for chat in self.chats.values():
            if is_folder:
                pinned, order = chat_folder_position(chat, folder_id)
                if order <= 0 and not pinned:
                    continue
            else:
                pinned, order = chat_main_position(chat)
                if order <= 0 and not pinned and not chat.get("last_message"):
                    continue
                kind = chat_kind(chat)
                if filter_kind != "all" and kind != filter_kind:
                    continue
            last_date = int((chat.get("last_message") or {}).get("date") or 0)
            items.append((not pinned, -order, -last_date, chat))
        items.sort(key=lambda x: (x[0], x[1], x[2], int(x[3].get("id") or 0)))
        return [x[3] for x in items]

    def folder_unread_count(self, folder_id: int) -> int:
        cnt = 0
        for chat in self.chats.values():
            pinned, order = chat_folder_position(chat, folder_id)
            if (order > 0 or pinned) and int(chat.get("unread_count") or 0) > 0:
                cnt += 1
        return cnt

    def sorted_contacts(self, query: str = "") -> List[dict]:
        q = query.strip().lower().lstrip("@")
        users = [self.users[uid] for uid in self.contact_ids if uid in self.users and uid != self.me_id]
        if q:
            users = [
                u for u in users
                if q in user_display_name(u).lower() or q in user_username(u).lower() or q in str(u.get("phone_number") or "")
            ]
        users.sort(key=lambda u: (not is_user_online(u), user_display_name(u).lower()))
        return users

    def search_global_contacts(self, query: str) -> None:
        q = query.strip().lstrip("@")
        if len(q) < 2:
            self.global_search_updated.emit([])
            return
        if self.demo_mode:
            results = []
            for u in self.users.values():
                if u.get("id") == self.me_id:
                    continue
                if q.lower() in user_username(u).lower() or q.lower() in user_display_name(u).lower():
                    results.append({"kind": "user", "user": u, "title": user_display_name(u), "username": user_username(u)})
            self.global_search_updated.emit(results)
            return

        def on_res(ev: dict):
            if ev.get("@type") != "chats":
                self.global_search_updated.emit([])
                return
            out: List[dict] = []
            cids = ev.get("chat_ids") or []
            if not cids:
                self.global_search_updated.emit([])
                return
            pending = {"n": len(cids)}

            def on_chat(cev: dict):
                if cev.get("@type") == "chat":
                    peer = self.peer_user_for_chat(cev)
                    uname = user_username(peer) if peer else ""
                    out.append({
                        "kind": "chat",
                        "chat": cev,
                        "user": peer,
                        "title": str(cev.get("title") or user_display_name(peer)),
                        "username": uname,
                    })
                pending["n"] -= 1
                if pending["n"] <= 0:
                    self.global_search_updated.emit(out)

            for cid in cids[:12]:
                if cid in self.chats:
                    on_chat(self.chats[cid])
                else:
                    self.tdlib.send({"@type": "getChat", "chat_id": cid}, callback=on_chat)

        self.tdlib.send({"@type": "searchPublicChats", "query": q}, callback=on_res)

    def open_private_chat(self, user_id: int, on_done: Optional[Callable[[Optional[dict]], None]] = None) -> None:
        uid = int(user_id)
        for chat in self.chats.values():
            ct = chat.get("type") or {}
            if ct.get("@type") == "chatTypePrivate" and int(ct.get("user_id") or 0) == uid:
                if on_done:
                    on_done(chat)
                return

        if self.demo_mode:
            u = self.users.get(uid) or {"id": uid, "first_name": "Contact"}
            cid = 900000 + uid
            chat = {
                "id": cid,
                "type": {"@type": "chatTypePrivate", "user_id": uid},
                "title": user_display_name(u),
                "positions": [{"list": {"@type": "chatListMain"}, "order": str(int(time.time())), "is_pinned": False}],
                "unread_count": 0,
                "unread_mention_count": 0,
                "last_read_inbox_message_id": 0,
                "last_read_outbox_message_id": 0,
                "notification_settings": {"mute_for": 0},
            }
            self.chats[cid] = chat
            self.messages.setdefault(cid, [])
            self.chats_updated.emit()
            if on_done:
                on_done(chat)
            return

        def on_chat(ev: dict):
            if ev.get("@type") == "chat":
                cid = int(ev.get("id") or 0)
                if cid:
                    self.chats[cid] = ev
                    self.chats_updated.emit()
                if on_done:
                    on_done(ev)
            else:
                self._check_error_cb(ev)
                if on_done:
                    on_done(None)

        self.tdlib.send({"@type": "createPrivateChat", "user_id": uid, "force": False}, callback=on_chat)

    def open_saved_messages(self, on_done: Optional[Callable[[Optional[dict]], None]] = None) -> None:
        if self.me_id:
            self.open_private_chat(self.me_id, on_done)
        elif on_done:
            on_done(None)

    # ---- Chat & Message actions ----

    def open_chat(self, chat_id: int) -> None:
        self.open_chat_ids.add(chat_id)
        if self.demo_mode:
            if chat_id in self.chats:
                self.chats[chat_id]["unread_count"] = 0
                self.chats[chat_id]["unread_mention_count"] = 0
                self.chats_updated.emit()
                self._update_live_tile()
            self.messages_updated.emit(chat_id)
            return

        self.tdlib.send({"@type": "openChat", "chat_id": chat_id})
        self.fetch_messages(chat_id, from_message_id=0, limit=40)

    def close_chat(self, chat_id: int) -> None:
        self.open_chat_ids.discard(chat_id)
        if not self.demo_mode and self.tdlib.is_running:
            self.tdlib.send({"@type": "closeChat", "chat_id": chat_id})

    def fetch_messages(
        self,
        chat_id: int,
        from_message_id: int = 0,
        limit: int = 40,
        on_complete: Optional[Callable[[int], None]] = None,
    ) -> None:
        if self.demo_mode:
            if on_complete:
                on_complete(0)
            return

        def on_hist(ev: dict):
            if ev.get("@type") != "messages":
                if on_complete:
                    on_complete(0)
                return
            msgs = ev.get("messages") or []
            existing = {int(m.get("id") or 0): m for m in self.messages.get(chat_id, [])}
            added = 0
            for m in msgs:
                mid = int(m.get("id") or 0)
                if mid and mid not in existing:
                    added += 1
                if mid:
                    existing[mid] = m
            merged = sorted(existing.values(), key=lambda m: int(m.get("id") or 0))
            self.messages[chat_id] = merged
            self.messages_updated.emit(chat_id)
            if msgs:
                self.mark_read(chat_id, [int(m.get("id") or 0) for m in msgs if m.get("id")])
            if on_complete:
                on_complete(added)

        self.tdlib.send({
            "@type": "getChatHistory",
            "chat_id": chat_id,
            "from_message_id": int(from_message_id),
            "offset": 0,
            "limit": int(limit),
            "only_local": False,
        }, callback=on_hist)

    def mark_read(self, chat_id: int, message_ids: List[int]) -> None:
        if not message_ids or self.demo_mode or not self.tdlib.is_running:
            return
        self.tdlib.send({
            "@type": "viewMessages",
            "chat_id": chat_id,
            "message_ids": [int(x) for x in message_ids if x],
            "source": {"@type": "messageSourceChatHistory"},
            "force_read": True,
        })

    def send_text_message(self, chat_id: int, text: str, reply_to_id: Optional[int] = None) -> None:
        clean = text.strip()
        if not clean:
            return
        if self.demo_mode:
            self._demo_next_msg_id += 1
            msg = {
                "@type": "message",
                "id": self._demo_next_msg_id,
                "sender_id": {"@type": "messageSenderUser", "user_id": self.me_id},
                "chat_id": chat_id,
                "is_outgoing": True,
                "can_be_edited": True,
                "can_be_deleted_for_all_users": True,
                "date": int(time.time()),
                "content": {
                    "@type": "messageText",
                    "text": {"@type": "formattedText", "text": clean, "entities": []},
                },
            }
            if reply_to_id:
                msg["reply_to"] = {"@type": "messageReplyToMessage", "chat_id": chat_id, "message_id": int(reply_to_id)}
            self._insert_message(msg, notify_if_unmuted=False)
            return

        req: Dict[str, Any] = {
            "@type": "sendMessage",
            "chat_id": chat_id,
            "input_message_content": {
                "@type": "inputMessageText",
                "text": {"@type": "formattedText", "text": clean, "entities": []},
                "clear_draft": True,
            },
        }
        if reply_to_id:
            req["reply_to"] = {
                "@type": "messageReplyToMessage",
                "chat_id": chat_id,
                "message_id": int(reply_to_id),
            }
        self.tdlib.send(req, callback=self._check_error_cb)

    def edit_message(self, chat_id: int, message_id: int, text: str) -> None:
        clean = text.strip()
        if not clean:
            return
        if self.demo_mode:
            for m in self.messages.get(chat_id, []):
                if int(m.get("id") or 0) == int(message_id):
                    m["content"] = {
                        "@type": "messageText",
                        "text": {"@type": "formattedText", "text": clean, "entities": []},
                    }
                    m["edit_date"] = int(time.time())
                    break
            self.messages_updated.emit(chat_id)
            return

        self.tdlib.send({
            "@type": "editMessageText",
            "chat_id": chat_id,
            "message_id": int(message_id),
            "input_message_content": {
                "@type": "inputMessageText",
                "text": {"@type": "formattedText", "text": clean, "entities": []},
            },
        }, callback=self._check_error_cb)

    def delete_messages(self, chat_id: int, message_ids: List[int], revoke: bool = True) -> None:
        ids = [int(x) for x in message_ids if x]
        if not ids:
            return
        if self.demo_mode:
            id_set = set(ids)
            self.messages[chat_id] = [m for m in self.messages.get(chat_id, []) if int(m.get("id") or 0) not in id_set]
            if chat_id in self.chats:
                lst = self.messages[chat_id]
                self.chats[chat_id]["last_message"] = lst[-1] if lst else None
            self.messages_updated.emit(chat_id)
            self.chats_updated.emit()
            return

        self.tdlib.send({
            "@type": "deleteMessages",
            "chat_id": chat_id,
            "message_ids": ids,
            "revoke": bool(revoke),
        }, callback=self._check_error_cb)

    def forward_messages(self, from_chat_id: int, to_chat_id: int, message_ids: List[int]) -> None:
        ids = [int(x) for x in message_ids if x]
        if not ids:
            return
        if self.demo_mode:
            src_map = {int(m.get("id") or 0): m for m in self.messages.get(from_chat_id, [])}
            for mid in ids:
                orig = src_map.get(mid)
                if not orig:
                    continue
                self._demo_next_msg_id += 1
                fwd = {
                    "@type": "message",
                    "id": self._demo_next_msg_id,
                    "sender_id": {"@type": "messageSenderUser", "user_id": self.me_id},
                    "chat_id": to_chat_id,
                    "is_outgoing": True,
                    "date": int(time.time()),
                    "forward_info": {
                        "@type": "messageForwardInfo",
                        "origin_label": self.sender_name(orig) or "Forwarded",
                    },
                    "content": dict(orig.get("content") or {}),
                }
                if "_demo_image_key" in orig:
                    fwd["_demo_image_key"] = orig["_demo_image_key"]
                self._insert_message(fwd, notify_if_unmuted=False)
            return

        self.tdlib.send({
            "@type": "forwardMessages",
            "chat_id": to_chat_id,
            "from_chat_id": from_chat_id,
            "message_ids": ids,
            "send_copy": False,
            "remove_caption": False,
        }, callback=self._check_error_cb)

    def send_typing_action(self, chat_id: int) -> None:
        if self.demo_mode or not self.tdlib.is_running:
            return
        self.tdlib.send({
            "@type": "sendChatAction",
            "chat_id": chat_id,
            "action": {"@type": "chatActionTyping"},
        })

    def _insert_message(self, msg: dict, notify_if_unmuted: bool = False, coalesce: bool = False) -> None:
        cid = int(msg.get("chat_id") or 0)
        mid = int(msg.get("id") or 0)
        if not cid or not mid:
            return
        lst = self.messages.setdefault(cid, [])
        for i, old in enumerate(lst):
            if int(old.get("id") or 0) == mid:
                lst[i] = msg
                break
        else:
            lst.append(msg)
            lst.sort(key=lambda m: int(m.get("id") or 0))
            if len(lst) > 350 and cid not in self.open_chat_ids:
                del lst[:len(lst) - 200]

        if cid in self.chats:
            prev_last = int((self.chats[cid].get("last_message") or {}).get("id") or 0)
            if mid >= prev_last:
                self.chats[cid]["last_message"] = msg
                if coalesce:
                    self._dirty_chats = True
                else:
                    self.chats_updated.emit()

        if cid in self.open_chat_ids and not msg.get("is_outgoing"):
            self.mark_read(cid, [mid])

        if coalesce:
            if cid in self.open_chat_ids:
                self._dirty_msg_chats.add(cid)
            self._schedule_live_tile()
        else:
            self.messages_updated.emit(cid)
            self._schedule_live_tile()

    # ---- Typing / Recording action indicator ----

    def _handle_chat_action(self, ev: dict) -> None:
        cid = int(ev.get("chat_id") or 0)
        act = ev.get("action") or {}
        atype = act.get("@type") or ""
        sid = ev.get("sender_id") or {}
        uid = int(sid.get("user_id") or 0)
        if uid and uid == self.me_id:
            return
        skey = f"u:{uid}" if uid else f"c:{sid.get('chat_id', 0)}"
        bucket = self._typing.setdefault(cid, {})
        if atype == "chatActionCancel":
            bucket.pop(skey, None)
        else:
            name = user_display_name(self.users.get(uid)) if uid in self.users else "Someone"
            verb_map = {
                "chatActionTyping": "typing",
                "chatActionRecordingVoiceNote": "recording voice",
                "chatActionRecordingVideo": "recording video",
                "chatActionRecordingVideoNote": "recording video note",
                "chatActionUploadingPhoto": "sending photo",
                "chatActionUploadingVideo": "sending video",
                "chatActionUploadingDocument": "sending file",
                "chatActionChoosingSticker": "picking sticker",
            }
            verb = verb_map.get(atype, "typing")
            bucket[skey] = (f"{name} is {verb}...", time.monotonic() + 6.0)
            if not self._typing_timer.isActive():
                self._typing_timer.start()
        self.typing_updated.emit(cid)

    def _prune_typing(self) -> None:
        now = time.monotonic()
        changed: List[int] = []
        for cid in list(self._typing.keys()):
            bucket = self._typing[cid]
            expired = [k for k, (_lbl, exp) in bucket.items() if exp <= now]
            for k in expired:
                bucket.pop(k, None)
                if cid not in changed:
                    changed.append(cid)
            if not bucket:
                self._typing.pop(cid, None)
        if not self._typing:
            self._typing_timer.stop()
        for cid in changed:
            self.typing_updated.emit(cid)

    def typing_text(self, chat_id: int) -> str:
        bucket = self._typing.get(chat_id)
        if not bucket:
            return ""
        now = time.monotonic()
        active = [lbl for (lbl, exp) in bucket.values() if exp > now]
        if not active:
            return ""
        return active[0] if len(active) == 1 else f"{len(active)} people are typing..."

    # ---- Profile & Settings ----

    def update_profile(
        self,
        first_name: str,
        last_name: str,
        username: str,
        bio: str,
        on_done: Optional[Callable[[Optional[str]], None]] = None,
    ) -> None:
        fn = first_name.strip()
        ln = last_name.strip()
        un = username.strip().lstrip("@")
        bio_clean = bio.strip()
        if not fn:
            if on_done:
                on_done("First name cannot be empty.")
            return

        if self.demo_mode:
            me = self.users.get(self.me_id)
            if me is not None:
                me["first_name"] = fn
                me["last_name"] = ln
                me["usernames"] = {"editable_username": un, "active_usernames": [un] if un else []}
                me["username"] = un
            self.my_bio = bio_clean
            self.user_updated.emit()
            if on_done:
                on_done(None)
            return

        errs: List[str] = []
        pending = {"n": 3}

        def step(ev: dict):
            if ev.get("@type") == "error":
                errs.append(str(ev.get("message") or "Update failed"))
            pending["n"] -= 1
            if pending["n"] <= 0:
                self.fetch_me()
                if on_done:
                    on_done(errs[0] if errs else None)

        self.tdlib.send({"@type": "setName", "first_name": fn, "last_name": ln}, callback=step)
        self.tdlib.send({"@type": "setUsername", "username": un}, callback=step)
        self.tdlib.send({"@type": "setBio", "bio": bio_clean}, callback=step)

    def fetch_active_sessions(self) -> None:
        if self.demo_mode:
            self.sessions_updated.emit(self.active_sessions)
            return

        def on_res(ev: dict):
            if ev.get("@type") == "sessions":
                self.active_sessions = list(ev.get("sessions") or [])
                self.sessions_updated.emit(self.active_sessions)

        self.tdlib.send({"@type": "getActiveSessions"}, callback=on_res)

    def set_auto_play_gifs(self, on: bool) -> None:
        self.auto_play_gifs = bool(on)
        self.store["auto_play_gifs"] = self.auto_play_gifs
        self.store.save()

    def set_auto_download_photos(self, on: bool) -> None:
        self.auto_download_photos = bool(on)
        self.store["auto_download_photos"] = self.auto_download_photos
        self.store.save()

    def set_auto_download_videos(self, on: bool) -> None:
        self.auto_download_videos = bool(on)
        self.store["auto_download_videos"] = self.auto_download_videos
        self.store.save()

    # ---- Live Tile & Memory Management ----

    def _update_live_tile(self) -> None:
        total_unread = sum(int(c.get("unread_count") or 0) for c in self.chats.values())
        ordered = self.sorted_chats("all")
        lines: List[str] = []
        for c in ordered[:3]:
            title = str(c.get("title") or "")
            prev = message_preview_text(c.get("last_message"))
            if title and prev:
                lines.append(f"{title}: {prev}"[:56])
        if total_unread > 0 or lines:
            ztos.tile_update("Telegram", lines=lines, count=total_unread)
        else:
            ztos.tile_clear()

    def trim_memory(self, background: bool = False) -> None:
        self.media.trim_memory()
        if background:
            for cid in list(self.messages.keys()):
                if cid not in self.open_chat_ids and len(self.messages[cid]) > 50:
                    self.messages[cid] = self.messages[cid][-50:]
        gc.collect()
        try:
            ctypes.CDLL("libc.so.6").malloc_trim(0)
        except Exception:
            pass

    # ---- Demo Mode ----

    def enter_demo_mode(self) -> None:
        self._reset_session_data()
        self.demo_mode = True
        self.auth_state = "ready"
        self.connection_state = "connected (demo)"
        now = int(time.time())

        self.me_id = 1001
        self.my_bio = "Running native Metro Telegram on ztOS."
        self.users = {
            1001: {
                "id": 1001, "first_name": "Alex", "last_name": "Mercer",
                "usernames": {"editable_username": "alexmercer", "active_usernames": ["alexmercer"]},
                "phone_number": "+1 555 010 1984",
                "status": {"@type": "userStatusOnline"},
            },
            1002: {
                "id": 1002, "first_name": "Elena", "last_name": "Vance",
                "usernames": {"editable_username": "elenavance", "active_usernames": ["elenavance"]},
                "phone_number": "+1 555 014 2210",
                "status": {"@type": "userStatusOnline"},
            },
            1003: {
                "id": 1003, "first_name": "Marcus", "last_name": "Chen",
                "usernames": {"editable_username": "mchen_dev", "active_usernames": ["mchen_dev"]},
                "status": {"@type": "userStatusOffline", "was_online": now - 720},
            },
            1004: {
                "id": 1004, "first_name": "Sora", "last_name": "Takahashi",
                "usernames": {"editable_username": "sora_t", "active_usernames": ["sora_t"]},
                "status": {"@type": "userStatusRecently"},
            },
            1005: {
                "id": 1005, "first_name": "ztOS", "last_name": "Bot",
                "usernames": {"editable_username": "ztos_bot", "active_usernames": ["ztos_bot"]},
                "status": {"@type": "userStatusLastWeek"},
            },
        }
        self.contact_ids = [1002, 1003, 1004, 1005]

        demo_photo, demo_photo_mini = _make_demo_image_pair(480, 300, "#0050ef", "#1ba1e2", "ztOS Metro Build")
        demo_sticker, _ = _make_demo_image_pair(180, 180, "#1b1b1b", "#60a917", "METRO")
        demo_anim_sticker, _ = _make_demo_image_pair(180, 180, "#141414", "#fa6800", "TGS 1st")
        self.media.put_demo_image("demo:photo1", demo_photo)
        self.media.put_demo_image("demo:sticker1", demo_sticker)
        self.media.put_demo_image("demo:sticker2", demo_anim_sticker)

        self.messages = {
            2001: [
                {
                    "id": 101, "chat_id": 2001, "is_outgoing": False, "date": now - 900,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1002},
                    "content": {"@type": "messageText", "text": {
                        "@type": "formattedText",
                        "text": "Hey Alex! Did you test the new Metro accent sync in ztOS Settings?",
                        "entities": [{"offset": 46, "length": 13, "type": {"@type": "textEntityTypeBold"}}],
                    }},
                },
                {
                    "id": 102, "chat_id": 2001, "is_outgoing": True, "date": now - 820,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1001},
                    "reply_to": {"@type": "messageReplyToMessage", "chat_id": 2001, "message_id": 101},
                    "content": {"@type": "messageText", "text": {
                        "@type": "formattedText",
                        "text": "Yes — switching colors in Settings updates the whole UI live at 60fps. See https://ztos.zerone",
                        "entities": [{"offset": 75, "length": 19, "type": {"@type": "textEntityTypeUrl"}}],
                    }},
                },
                {
                    "id": 103, "chat_id": 2001, "is_outgoing": False, "date": now - 540,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1002},
                    "_demo_image_key": "demo:photo1",
                    "content": {
                        "@type": "messagePhoto",
                        "photo": {
                            "minithumbnail": {"data": demo_photo_mini},
                            "sizes": [{"width": 480, "height": 300, "photo": {"id": 9001, "size": 42800}}],
                        },
                        "caption": {"@type": "formattedText", "text": "Clean 0px lightbox preview", "entities": []},
                    },
                },
                {
                    "id": 104, "chat_id": 2001, "is_outgoing": False, "date": now - 420,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1002},
                    "_demo_image_key": "demo:sticker1",
                    "content": {
                        "@type": "messageSticker",
                        "sticker": {"width": 160, "height": 160, "emoji": "⚡", "format": {"@type": "stickerFormatWebp"}},
                    },
                },
                {
                    "id": 105, "chat_id": 2001, "is_outgoing": True, "date": now - 300,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1001},
                    "_demo_image_key": "demo:sticker2",
                    "content": {
                        "@type": "messageSticker",
                        "sticker": {"width": 160, "height": 160, "emoji": "🔥", "is_animated": True, "format": {"@type": "stickerFormatTgs"}},
                    },
                },
                {
                    "id": 106, "chat_id": 2001, "is_outgoing": False, "date": now - 120,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1002},
                    "content": {
                        "@type": "messageVideo",
                        "video": {"width": 640, "height": 360, "duration": 27, "file_name": "arm_60fps_demo.mp4", "video": {"id": 9002, "expected_size": 3_450_000}},
                        "caption": {"@type": "formattedText", "text": "60fps Panfrost scroll capture", "entities": []},
                    },
                },
            ],
            2002: [
                {
                    "id": 201, "chat_id": 2002, "is_outgoing": False, "date": now - 3600,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1003},
                    "content": {"@type": "messageText", "text": {
                        "@type": "formattedText",
                        "text": "@alexmercer TDLib background worker thread keeps scrolling locked at 60fps.",
                        "entities": [{"offset": 0, "length": 11, "type": {"@type": "textEntityTypeMention"}}],
                    }},
                },
            ],
            2003: [
                {
                    "id": 301, "chat_id": 2003, "is_outgoing": False, "date": now - 7200,
                    "sender_id": {"@type": "messageSenderChat", "chat_id": 2003},
                    "content": {"@type": "messageText", "text": {
                        "@type": "formattedText",
                        "text": "ztOS Release Notes: native Metro apps now run on the shared GLES renderer.",
                        "entities": [{"offset": 0, "length": 19, "type": {"@type": "textEntityTypeBold"}}],
                    }},
                },
            ],
            2004: [
                {
                    "id": 401, "chat_id": 2004, "is_outgoing": True, "date": now - 10800,
                    "sender_id": {"@type": "messageSenderUser", "user_id": 1001},
                    "content": {"@type": "messageText", "text": {
                        "@type": "formattedText",
                        "text": "Saved checklist: test phone login, QR login, and accent sync.",
                        "entities": [],
                    }},
                },
            ],
        }

        self.chats = {
            2004: {
                "id": 2004,
                "type": {"@type": "chatTypePrivate", "user_id": 1001},
                "title": "Saved Messages",
                "positions": [{"list": {"@type": "chatListMain"}, "order": str(now + 1000), "is_pinned": True}],
                "unread_count": 0,
                "unread_mention_count": 0,
                "last_read_outbox_message_id": 401,
                "notification_settings": {"mute_for": 0},
                "last_message": self.messages[2004][-1],
            },
            2001: {
                "id": 2001,
                "type": {"@type": "chatTypePrivate", "user_id": 1002},
                "title": "Elena Vance",
                "positions": [{"list": {"@type": "chatListMain"}, "order": str(now - 120), "is_pinned": False}],
                "unread_count": 2,
                "unread_mention_count": 0,
                "last_read_outbox_message_id": 105,
                "notification_settings": {"mute_for": 0},
                "last_message": self.messages[2001][-1],
            },
            2002: {
                "id": 2002,
                "type": {"@type": "chatTypeSupergroup", "supergroup_id": 5002, "is_channel": False},
                "title": "ztOS Kernel & UI",
                "positions": [
                    {"list": {"@type": "chatListMain"}, "order": str(now - 3600), "is_pinned": False},
                    {"list": {"@type": "chatListFolder", "chat_folder_id": 2}, "order": str(now - 3600), "is_pinned": True},
                ],
                "unread_count": 4,
                "unread_mention_count": 1,
                "last_read_outbox_message_id": 0,
                "notification_settings": {"mute_for": 0},
                "last_message": self.messages[2002][-1],
            },
            2003: {
                "id": 2003,
                "type": {"@type": "chatTypeSupergroup", "supergroup_id": 5003, "is_channel": True},
                "title": "ztOS Announcements",
                "positions": [
                    {"list": {"@type": "chatListMain"}, "order": str(now - 7200), "is_pinned": False},
                    {"list": {"@type": "chatListFolder", "chat_folder_id": 2}, "order": str(now - 7200), "is_pinned": False},
                ],
                "unread_count": 1,
                "unread_mention_count": 0,
                "last_read_outbox_message_id": 0,
                "notification_settings": {"mute_for": 3600},
                "last_message": self.messages[2003][-1],
            },
        }
        self.chat_folders = [
            {"id": 2, "title": "ztOS Dev", "icon": "Custom", "color_id": -1},
        ]
        self.active_sessions = [
            {"id": 1, "is_current": True, "device_model": "ztOS Mobile", "platform": "Linux ARM64", "application_name": "ztOS Telegram", "application_version": APP_VERSION, "country": "Local Demo", "last_active_date": now},
            {"id": 2, "is_current": False, "device_model": "Desktop Workstation", "platform": "Arch Linux", "application_name": "Telegram Desktop", "application_version": "5.x", "country": "Home LAN", "last_active_date": now - 5400},
        ]

        self.connection_changed.emit(self.connection_state)
        self.auth_state_changed.emit(self.auth_state, {})
        self.user_updated.emit()
        self.folders_updated.emit()
        self.chats_updated.emit()
        self.contacts_updated.emit()
        self._update_live_tile()
