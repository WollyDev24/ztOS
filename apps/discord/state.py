# SPDX-License-Identifier: GPL-2.0-or-later
"""Central reactive Discord state, secure token storage, and Gateway/REST bridge."""
from __future__ import annotations

import base64
import ctypes
import gc
import json
import os
import stat
import struct
import time
from collections import OrderedDict
from datetime import datetime, timezone
from typing import Dict, List, Optional

from PySide6.QtCore import QObject, QTimer, Signal

import ztos
from cache import MediaCache
from discord_api import (
    DiscordREST,
    avatar_decoration_url,
    avatar_url,
    banner_url,
    guild_member_avatar_url,
    guild_member_banner_url,
    nameplate_url,
)
from gateway import DiscordGateway

DISCORD_EPOCH_MS = 1420070400000


def snowflake_ts(sf: Optional[str]) -> float:
    """Convert a Discord snowflake ID to Unix seconds."""
    if not sf:
        return 0.0
    try:
        return ((int(sf) >> 22) + DISCORD_EPOCH_MS) / 1000.0
    except (TypeError, ValueError):
        return 0.0


def relative_time(iso_or_ts) -> str:
    if not iso_or_ts:
        return ""
    if isinstance(iso_or_ts, (int, float)):
        ts = float(iso_or_ts)
    else:
        try:
            s = str(iso_or_ts).replace("Z", "+00:00")
            ts = datetime.fromisoformat(s).timestamp()
        except Exception:
            return ""
    delta = max(0.0, time.time() - ts)
    if delta < 45:
        return "now"
    if delta < 3600:
        return f"{int(delta // 60)}m"
    if delta < 86400:
        return f"{int(delta // 3600)}h"
    if delta < 86400 * 7:
        return f"{int(delta // 86400)}d"
    return datetime.fromtimestamp(ts).strftime("%b %d")


def format_message_time(iso_str: str) -> str:
    if not iso_str:
        return ""
    try:
        dt = datetime.fromisoformat(iso_str.replace("Z", "+00:00")).astimezone()
        now = datetime.now().astimezone()
        if dt.date() == now.date():
            return dt.strftime("%H:%M")
        return dt.strftime("%b %d %H:%M")
    except Exception:
        return ""


def _read_varint(buf: bytes, pos: int) -> tuple[int, int]:
    res = 0
    shift = 0
    while pos < len(buf):
        b = buf[pos]
        pos += 1
        res |= (b & 0x7F) << shift
        if not (b & 0x80):
            return res, pos
        shift += 7
    return res, pos


def _iter_pb_fields(buf: bytes):
    """Minimal protobuf wire-format iterator yielding (field_num, wire_type, value)."""
    pos = 0
    n = len(buf)
    while pos < n:
        tag, pos = _read_varint(buf, pos)
        field_num = tag >> 3
        wire_type = tag & 0x7
        if wire_type == 0:  # varint
            val, pos = _read_varint(buf, pos)
            yield field_num, wire_type, val
        elif wire_type == 1:  # 64-bit
            if pos + 8 > n:
                break
            val = struct.unpack_from("<Q", buf, pos)[0]
            pos += 8
            yield field_num, wire_type, val
        elif wire_type == 2:  # length-delimited
            length, pos = _read_varint(buf, pos)
            if pos + length > n:
                break
            yield field_num, wire_type, buf[pos:pos + length]
            pos += length
        elif wire_type == 5:  # 32-bit
            if pos + 4 > n:
                break
            pos += 4
        else:
            break


def _unwrap_pb_varint(buf: bytes) -> Optional[int]:
    """Unwrap google.protobuf.{Int64Value,UInt64Value} (inner field 1 varint)."""
    for fnum, wtype, val in _iter_pb_fields(buf):
        if fnum == 1 and wtype == 0:
            return int(val)
    return None


def _unwrap_pb_string(buf: bytes) -> str:
    """Unwrap google.protobuf.StringValue (inner field 1 bytes)."""
    for fnum, wtype, val in _iter_pb_fields(buf):
        if fnum == 1 and wtype == 2:
            return val.decode("utf-8", errors="replace")
    return ""


def parse_guild_folders_from_proto(b64_proto: str) -> List[dict]:
    """Extract custom guild folders & order from Discord PreloadedUserSettings protobuf.

    PreloadedUserSettings.guild_folders = field 14 (message GuildFolders)
    GuildFolders.folders                = field 1  (repeated message GuildFolder)
    GuildFolder.guild_ids               = field 1  (packed/repeated fixed64)
    GuildFolder.id                      = field 2  (Int64Value)
    GuildFolder.name                    = field 3  (StringValue)
    GuildFolder.color                   = field 4  (UInt64Value, 0xRRGGBB)
    """
    if not b64_proto:
        return []
    try:
        raw = base64.b64decode(b64_proto)
    except Exception:
        return []
    folders: List[dict] = []
    try:
        for fnum, wtype, val in _iter_pb_fields(raw):
            if fnum != 14 or wtype != 2:
                continue
            for gf_num, gf_wt, gf_val in _iter_pb_fields(val):
                if gf_num != 1 or gf_wt != 2:
                    continue
                gids: List[str] = []
                fid: Optional[int] = None
                fname: str = ""
                fcolor: Optional[int] = None
                for fn, wt, fv in _iter_pb_fields(gf_val):
                    if fn == 1:
                        if wt == 1:
                            gids.append(str(fv))
                        elif wt == 2 and len(fv) % 8 == 0:
                            for off in range(0, len(fv), 8):
                                gids.append(str(struct.unpack_from("<Q", fv, off)[0]))
                    elif fn == 2 and wt == 2:
                        fid = _unwrap_pb_varint(fv)
                    elif fn == 3 and wt == 2:
                        fname = _unwrap_pb_string(fv)
                    elif fn == 4 and wt == 2:
                        fcolor = _unwrap_pb_varint(fv)
                if gids:
                    folders.append({
                        "id": str(fid) if fid is not None else None,
                        "name": fname,
                        "color": fcolor,
                        "guild_ids": gids,
                    })
    except Exception:
        pass
    return folders


def parse_guild_order_from_proto(b64_proto: str) -> List[str]:
    """Return flattened custom guild ID order from PreloadedUserSettings protobuf."""
    order: List[str] = []
    seen: set[str] = set()
    for folder in parse_guild_folders_from_proto(b64_proto):
        for gid in folder["guild_ids"]:
            if gid not in seen:
                seen.add(gid)
                order.append(gid)
    return order


def _malloc_trim():
    """Ask glibc to return freed anonymous heap arenas back to the OS kernel."""
    gc.collect()
    try:
        ctypes.CDLL("libc.so.6").malloc_trim(0)
    except Exception:
        pass


def _slim_user(u: dict) -> dict:
    if not isinstance(u, dict):
        return {}
    out = {
        "id": u.get("id", ""),
        "username": u.get("username", ""),
        "global_name": u.get("global_name"),
        "avatar": u.get("avatar"),
        "discriminator": u.get("discriminator"),
    }
    if u.get("banner"):
        out["banner"] = u["banner"]
    if u.get("banner_color"):
        out["banner_color"] = u["banner_color"]
    if u.get("accent_color"):
        out["accent_color"] = u["accent_color"]
    dec = u.get("avatar_decoration_data")
    if isinstance(dec, dict) and dec.get("asset"):
        out["avatar_decoration_data"] = {"asset": dec["asset"]}
    col = u.get("collectibles")
    if isinstance(col, dict) and isinstance(col.get("nameplate"), dict) and col["nameplate"].get("asset"):
        np = col["nameplate"]
        out["collectibles"] = {"nameplate": {"asset": np["asset"], "palette": np.get("palette")}}
    return out


def _slim_channel(c: dict) -> dict:
    if not isinstance(c, dict):
        return {}
    return {
        "id": c.get("id", ""),
        "type": c.get("type", 0),
        "name": c.get("name", ""),
        "parent_id": c.get("parent_id"),
        "position": c.get("position", 0),
        "topic": (c.get("topic") or "")[:140],
    }


def _slim_member(mb: Optional[dict]) -> Optional[dict]:
    if not isinstance(mb, dict):
        return None
    out = {}
    if mb.get("nick"):
        out["nick"] = mb["nick"]
    if mb.get("avatar"):
        out["avatar"] = mb["avatar"]
    if mb.get("banner"):
        out["banner"] = mb["banner"]
    dec = mb.get("avatar_decoration_data")
    if isinstance(dec, dict) and dec.get("asset"):
        out["avatar_decoration_data"] = {"asset": dec["asset"]}
    roles = mb.get("roles")
    if isinstance(roles, list) and roles:
        out["roles"] = [str(r) for r in roles]
    if mb.get("joined_at"):
        out["joined_at"] = mb["joined_at"]
    return out or None


def _slim_message(m: dict) -> dict:
    if not isinstance(m, dict):
        return {}
    out = {
        "id": m.get("id", ""),
        "channel_id": m.get("channel_id", ""),
        "type": m.get("type", 0),
        "author": _slim_user(m.get("author") or {}),
        "content": m.get("content") or "",
        "timestamp": m.get("timestamp") or "",
        "edited_timestamp": m.get("edited_timestamp"),
        "pinned": bool(m.get("pinned", False)),
        "mention_everyone": bool(m.get("mention_everyone", False)),
    }
    mb = _slim_member(m.get("member"))
    if mb is not None:
        out["member"] = mb
    mentions = m.get("mentions")
    if mentions:
        out["mentions"] = [_slim_user(u) for u in mentions if isinstance(u, dict)]
    if m.get("message_reference"):
        out["message_reference"] = {"message_id": m["message_reference"].get("message_id")}
    ref = m.get("referenced_message")
    if isinstance(ref, dict):
        out["referenced_message"] = {
            "id": ref.get("id", ""),
            "author": _slim_user(ref.get("author") or {}),
            "content": (ref.get("content") or "")[:200],
            "attachments": bool(ref.get("attachments")),
        }
    atts = m.get("attachments")
    if atts:
        out["attachments"] = [
            {
                "filename": a.get("filename"),
                "content_type": a.get("content_type"),
                "url": a.get("url"),
                "proxy_url": a.get("proxy_url"),
                "width": a.get("width"),
                "height": a.get("height"),
                "size": a.get("size"),
                "duration_secs": a.get("duration_secs"),
            }
            for a in atts if isinstance(a, dict)
        ]
    embs = m.get("embeds")
    if embs:
        out["embeds"] = [
            {
                "type": e.get("type"),
                "title": e.get("title"),
                "url": e.get("url"),
                "video": e.get("video"),
                "image": e.get("image"),
                "thumbnail": e.get("thumbnail"),
            }
            for e in embs if isinstance(e, dict)
            and (e.get("video") or e.get("image") or e.get("thumbnail"))
        ]
    poll = m.get("poll")
    if isinstance(poll, dict):
        out["poll"] = {
            "question": poll.get("question") or {},
            "answers": poll.get("answers") or [],
            "expiry": poll.get("expiry"),
            "allow_multiselect": bool(poll.get("allow_multiselect", False)),
            "results": poll.get("results") or {"is_finalized": False, "answer_counts": []},
        }
    return out


def _auth_path() -> str:
    app_id = ztos.manifest().get("id", "com.zerone.discord")
    folder = os.path.expanduser(f"~/.local/share/ztos/data/{app_id}")
    os.makedirs(folder, exist_ok=True)
    return os.path.join(folder, "auth.json")


def _snapshot_path() -> str:
    app_id = ztos.manifest().get("id", "com.zerone.discord")
    folder = os.path.expanduser(f"~/.local/share/ztos/data/{app_id}")
    os.makedirs(folder, exist_ok=True)
    return os.path.join(folder, "snapshot.json")


def load_saved_token() -> str:
    try:
        with open(_auth_path(), "r", encoding="utf-8") as f:
            return str(json.load(f).get("token", "")).strip()
    except (OSError, ValueError):
        return ""


def save_token(token: str):
    path = _auth_path()
    tmp = path + ".new"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump({"token": token.strip()}, f)
        os.chmod(tmp, stat.S_IRUSR | stat.S_IWUSR)
        os.replace(tmp, path)
    except Exception:
        try:
            os.remove(tmp)
        except OSError:
            pass
        raise


def clear_token():
    try:
        os.remove(_auth_path())
    except FileNotFoundError:
        pass


class DiscordState(QObject):
    """Owns Discord session state, guilds, DMs, messages, presences, and settings."""

    auth_changed = Signal(bool)                # logged_in
    connection_changed = Signal(str)           # disconnected | connecting | connected | resuming | auth_failed | demo
    guilds_updated = Signal()
    channels_updated = Signal(str)             # guild_id
    dms_updated = Signal()
    messages_updated = Signal(str)             # channel_id
    message_appended = Signal(str, dict)       # channel_id, message
    presence_updated = Signal(str, str)        # user_id, status
    typing_updated = Signal(str)               # channel_id
    user_updated = Signal()
    settings_changed = Signal()
    error_occurred = Signal(str)

    def __init__(self, store: ztos.Store, parent: Optional[QObject] = None):
        super().__init__(parent)
        self.store = store
        self.rest = DiscordREST(self)
        self.gateway = DiscordGateway(self)
        self.media = MediaCache(parent=self)

        self.gateway.state_changed.connect(self._on_gw_state)
        self.gateway.event_received.connect(self._on_gw_event)

        # User preferences
        self.auto_play_gifs: bool = bool(store.get("auto_play_gifs", True))
        self.auto_load_media: bool = bool(store.get("auto_load_media", True))

        # Session state
        self.token: str = ""
        self.demo_mode: bool = False
        self.connection_state: str = "disconnected"
        self.current_user: dict = {}
        self.user_status: str = str(store.get("user_status", "online"))
        self.custom_status: str = str(store.get("custom_status", ""))
        self.user_bio: str = ""

        self.users: Dict[str, dict] = {}                   # user_id -> user dict (from READY users)
        self.guild_folders: List[dict] = []                # custom folders from user_settings_proto
        self.guild_order: List[str] = []                   # flattened custom guild ID order
        self.guilds: List[dict] = []
        self.guild_channels: Dict[str, List[dict]] = {}
        self.guild_roles: Dict[str, Dict[str, list]] = {}  # guild_id -> role_id -> [name, color, pos]
        self.guild_members: Dict[str, Dict[str, dict]] = {}  # guild_id -> user_id -> slim member
        self.dm_channels: List[dict] = []
        self._dm_peer_ids: set[str] = set()
        self.messages: OrderedDict[str, List[dict]] = OrderedDict()  # channel_id -> oldest..newest (bounded LRU)
        self.presences: Dict[str, str] = {}                # user_id -> online|idle|dnd|offline
        self.unread_counts: Dict[str, int] = {}            # channel_id -> unread count
        self.mention_counts: Dict[str, int] = {}           # channel_id -> mention count
        self.last_message_preview: Dict[str, str] = {}     # channel_id -> short preview
        self.typing_users: Dict[str, Dict[str, tuple[str, float]]] = {}  # ch_id -> uid -> (name, expiry)
        self.active_channel_id: Optional[str] = None

        self._typing_gc = QTimer(self)
        self._typing_gc.setInterval(2000)
        self._typing_gc.timeout.connect(self._expire_typing)
        self._typing_gc.start()

    @property
    def is_logged_in(self) -> bool:
        return bool(self.token) or self.demo_mode

    # ---- settings ----

    def set_auto_play_gifs(self, on: bool):
        self.auto_play_gifs = bool(on)
        self.store["auto_play_gifs"] = self.auto_play_gifs
        self.store.save()
        self.settings_changed.emit()

    def set_auto_load_media(self, on: bool):
        self.auto_load_media = bool(on)
        self.store["auto_load_media"] = self.auto_load_media
        self.store.save()
        self.settings_changed.emit()

    # ---- auth & session ----

    def load_snapshot(self) -> bool:
        """Load cached servers, folders, channels, and DMs from disk for instant startup."""
        try:
            with open(_snapshot_path(), "r", encoding="utf-8") as f:
                snap = json.load(f)
        except (OSError, ValueError):
            return False
        if not isinstance(snap, dict):
            return False
        if isinstance(snap.get("current_user"), dict):
            self.current_user = snap["current_user"]
        if isinstance(snap.get("user_bio"), str):
            self.user_bio = snap["user_bio"]
        if isinstance(snap.get("guild_folders"), list):
            self.guild_folders = snap["guild_folders"]
        if isinstance(snap.get("guild_order"), list):
            self.guild_order = snap["guild_order"]
        if isinstance(snap.get("guilds"), list):
            self.guilds = snap["guilds"]
        if isinstance(snap.get("guild_channels"), dict):
            self.guild_channels = snap["guild_channels"]
        if isinstance(snap.get("guild_roles"), dict):
            self.guild_roles = snap["guild_roles"]
        if isinstance(snap.get("dm_channels"), list):
            self.dm_channels = snap["dm_channels"]
            self._rebuild_dm_peer_ids()
        if isinstance(snap.get("last_message_preview"), dict):
            self.last_message_preview = snap["last_message_preview"]
        return bool(self.guilds or self.dm_channels)

    def save_snapshot(self):
        """Persist slimmed servers, folders, channels, and DMs to disk."""
        if self.demo_mode or not self.token:
            return
        snap = {
            "current_user": self.current_user,
            "user_bio": self.user_bio,
            "guild_folders": self.guild_folders,
            "guild_order": self.guild_order,
            "guilds": self.guilds,
            "guild_channels": self.guild_channels,
            "guild_roles": self.guild_roles,
            "dm_channels": self.dm_channels,
            "last_message_preview": dict(list(self.last_message_preview.items())[-200:]),
        }
        try:
            path = _snapshot_path()
            tmp = path + ".new"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(snap, f, separators=(",", ":"))
            os.replace(tmp, path)
        except OSError:
            pass

    def try_auto_login(self) -> bool:
        saved = load_saved_token()
        if saved:
            self.load_snapshot()
            self.login(saved, persist=False)
            return True
        return False

    def login(self, token: str, persist: bool = True):
        token = token.strip().strip('"').strip("'")
        if not token:
            self.error_occurred.emit("Please enter a Discord token.")
            return
        self.demo_mode = False
        self.token = token
        if persist:
            save_token(token)
        self.rest.set_token(token)
        self.connection_state = "connecting"
        self.connection_changed.emit("connecting")
        self.auth_changed.emit(True)

        # Fetch @me immediately via REST while Gateway connects
        def on_me(user, err):
            if err is not None:
                self.error_occurred.emit(str(err))
                if getattr(err, "status", 0) == 401:
                    self.logout()
                return
            if isinstance(user, dict):
                self.current_user = user
                self.user_bio = user.get("bio", "") or ""
                self.user_updated.emit()

        self.rest.call_async(self.rest.get_current_user, on_me)
        self.gateway.start(token, self.user_status, self.custom_status)

    def logout(self):
        self.gateway.stop()
        clear_token()
        try:
            os.remove(_snapshot_path())
        except FileNotFoundError:
            pass
        self.token = ""
        self.demo_mode = False
        self.rest.set_token("")
        self.current_user = {}
        self.guilds.clear()
        self.guild_channels.clear()
        self.guild_roles.clear()
        self.guild_members.clear()
        self.dm_channels.clear()
        self._dm_peer_ids.clear()
        self.messages.clear()
        self.presences.clear()
        self.unread_counts.clear()
        self.mention_counts.clear()
        self.last_message_preview.clear()
        self.typing_users.clear()
        self.active_channel_id = None
        self.connection_state = "disconnected"
        self.connection_changed.emit("disconnected")
        self.auth_changed.emit(False)

    # ---- Gateway handlers ----

    def _on_gw_state(self, state: str):
        self.connection_state = state
        self.connection_changed.emit(state)
        if state == "auth_failed":
            self.error_occurred.emit("Discord rejected the token (invalid or expired).")

    def _on_gw_event(self, event: str, data: dict):
        if event == "READY":
            self._handle_ready(data)
        elif event == "READY_SUPPLEMENTAL":
            self._handle_ready_supplemental(data)
        elif event == "MESSAGE_CREATE":
            self._handle_message_create(data)
        elif event == "MESSAGE_UPDATE":
            self._handle_message_update(data)
        elif event == "MESSAGE_DELETE":
            self._handle_message_delete(data)
        elif event in ("MESSAGE_POLL_VOTE_ADD", "MESSAGE_POLL_VOTE_REMOVE"):
            self._handle_poll_vote_event(data, added=(event == "MESSAGE_POLL_VOTE_ADD"))
        elif event == "PRESENCE_UPDATE":
            self._handle_presence_update(data)
        elif event == "TYPING_START":
            self._handle_typing_start(data)
        elif event == "GUILD_CREATE":
            self._handle_guild_create(data)
        elif event == "GUILD_MEMBER_UPDATE":
            self._handle_guild_member_update(data)
        elif event in ("GUILD_ROLE_CREATE", "GUILD_ROLE_UPDATE"):
            self._handle_guild_role_upsert(data)
        elif event == "GUILD_ROLE_DELETE":
            gid = str(data.get("guild_id", ""))
            rid = str(data.get("role_id", ""))
            if gid in self.guild_roles:
                self.guild_roles[gid].pop(rid, None)
        elif event == "CHANNEL_CREATE":
            if data.get("type") in (1, 3):
                self._upsert_dm(data)
                self.dms_updated.emit()

    def _normalize_guild(self, g: dict) -> dict:
        """Hoist Discord v10 READY guild['properties'] and strip heavy unused fields (emojis/roles/stickers)."""
        props = g.get("properties") if isinstance(g.get("properties"), dict) else {}
        return {
            "id": str(g.get("id", "")),
            "name": g.get("name") or props.get("name") or "Server",
            "icon": g.get("icon") if g.get("icon") is not None else props.get("icon"),
            "owner_id": g.get("owner_id") or props.get("owner_id"),
        }

    def _normalize_dm(self, dm: dict) -> dict:
        """Resolve Discord v10 READY private_channels recipient_ids and strip unused fields."""
        recipients = []
        if dm.get("recipients"):
            for r in dm["recipients"]:
                if isinstance(r, dict) and r.get("id"):
                    su = _slim_user(r)
                    self.users[su["id"]] = su
                    recipients.append(su)
        elif isinstance(dm.get("recipient_ids"), list):
            for uid in dm["recipient_ids"]:
                recipients.append(self.users.get(uid) or {"id": uid, "username": f"user-{uid[-4:]}"})
        return {
            "id": str(dm.get("id", "")),
            "type": dm.get("type", 1),
            "name": dm.get("name"),
            "last_message_id": dm.get("last_message_id"),
            "recipients": recipients,
        }

    def _apply_guild_order(self):
        if not self.guild_order or not self.guilds:
            return
        rank = {gid: i for i, gid in enumerate(self.guild_order)}
        fallback = len(rank)
        self.guilds.sort(key=lambda g: rank.get(str(g.get("id", "")), fallback))

    def _ingest_presences(self, items):
        changed = False
        for p in items or []:
            if not isinstance(p, dict):
                continue
            uid = p.get("user_id") or (p.get("user") or {}).get("id")
            status = p.get("status")
            if uid and status and self.presences.get(uid) != status:
                self.presences[uid] = status
                changed = True
        return changed

    def _handle_ready_supplemental(self, data: dict):
        """Discord v10 delivers friend & guild presences in READY_SUPPLEMENTAL."""
        changed = False
        merged_p = data.get("merged_presences")
        if isinstance(merged_p, dict):
            if self._ingest_presences(merged_p.get("friends")):
                changed = True
            for glist in merged_p.get("guilds") or []:
                if isinstance(glist, list) and self._ingest_presences(glist):
                    changed = True
        if self._ingest_presences(data.get("presences")):
            changed = True
        if changed:
            self.presence_updated.emit("*", "sync")
            self.dms_updated.emit()

    def _rebuild_dm_peer_ids(self):
        peers = set()
        for dm in self.dm_channels:
            for r in dm.get("recipients") or []:
                uid = r.get("id")
                if uid:
                    peers.add(str(uid))
        self._dm_peer_ids = peers

    def _ingest_roles(self, guild_id: str, raw_roles):
        if not guild_id or not isinstance(raw_roles, list):
            return
        rmap = self.guild_roles.setdefault(guild_id, {})
        for r in raw_roles:
            if isinstance(r, dict) and r.get("id"):
                rmap[str(r["id"])] = [
                    str(r.get("name") or ""),
                    int(r.get("color") or 0),
                    int(r.get("position") or 0),
                ]

    def _store_member(self, guild_id: str, user_id: str, raw_member: Optional[dict]):
        if not guild_id or not user_id or not isinstance(raw_member, dict):
            return
        sm = _slim_member(raw_member)
        if sm is not None:
            gmap = self.guild_members.setdefault(str(guild_id), {})
            gmap[str(user_id)] = sm
            if len(gmap) > 500:
                # Keep memory bounded per guild
                first_key = next(iter(gmap))
                gmap.pop(first_key, None)

    def _handle_guild_member_update(self, data: dict):
        gid = str(data.get("guild_id", ""))
        u = data.get("user") or {}
        uid = str(u.get("id", ""))
        if gid and uid:
            self._store_member(gid, uid, data)
            if u.get("username"):
                self.users[uid] = _slim_user(u)

    def _handle_guild_role_upsert(self, data: dict):
        gid = str(data.get("guild_id", ""))
        r = data.get("role")
        if gid and isinstance(r, dict) and r.get("id"):
            self._ingest_roles(gid, [r])

    def _handle_ready(self, data: dict):
        # Index deduplicated users array first (slimmed to 5 fields)
        for u in data.get("users") or []:
            if isinstance(u, dict) and u.get("id"):
                su = _slim_user(u)
                self.users[su["id"]] = su

        if isinstance(data.get("user"), dict):
            self.current_user = _slim_user(data["user"])
            if self.current_user.get("id"):
                self.users[self.current_user["id"]] = self.current_user
            self.user_bio = data["user"].get("bio", "") or self.user_bio
            self.user_updated.emit()

        # User settings (status, custom status, and custom guild folders/order)
        folders: List[dict] = []
        if isinstance(data.get("user_settings_proto"), str):
            folders = parse_guild_folders_from_proto(data["user_settings_proto"])
        settings = data.get("user_settings") or {}
        if isinstance(settings, dict):
            if settings.get("status"):
                self.user_status = settings["status"]
            cs = settings.get("custom_status")
            if isinstance(cs, dict) and cs.get("text"):
                self.custom_status = cs["text"]
            if not folders:
                for folder in settings.get("guild_folders") or []:
                    if isinstance(folder, dict) and folder.get("guild_ids"):
                        folders.append({
                            "id": str(folder["id"]) if folder.get("id") is not None else None,
                            "name": folder.get("name") or "",
                            "color": folder.get("color"),
                            "guild_ids": [str(gid) for gid in folder["guild_ids"]],
                        })
            if not folders and settings.get("guild_positions"):
                folders = [{"id": None, "name": "", "color": None, "guild_ids": [str(gid)]}
                           for gid in settings["guild_positions"]]
        if folders:
            self.guild_folders = folders
            self.guild_order = [gid for f in folders for gid in f["guild_ids"]]

        # Presences (supports both legacy presences list and v10 merged_presences)
        self._ingest_presences(data.get("presences"))
        merged_p = data.get("merged_presences")
        if isinstance(merged_p, dict):
            self._ingest_presences(merged_p.get("friends"))

        # Guilds, slim channels, compact roles, and merged_members (own server profiles)
        guilds = data.get("guilds") or []
        merged_members = data.get("merged_members") or []
        if guilds:
            self.guilds = []
            for gi, raw_g in enumerate(guilds):
                if not isinstance(raw_g, dict) or raw_g.get("unavailable"):
                    continue
                g = self._normalize_guild(raw_g)
                gid = g["id"]
                self.guilds.append(g)
                raw_ch = raw_g.get("channels")
                if raw_ch:
                    self.guild_channels[gid] = [
                        _slim_channel(c) for c in raw_ch
                        if isinstance(c, dict) and c.get("type") in (0, 4, 5)
                    ]
                self._ingest_roles(gid, raw_g.get("roles"))
                if gi < len(merged_members) and isinstance(merged_members[gi], list):
                    for mm in merged_members[gi]:
                        if isinstance(mm, dict):
                            uid = str(mm.get("user_id") or (mm.get("user") or {}).get("id") or "")
                            if uid:
                                self._store_member(gid, uid, mm)
            self._apply_guild_order()
            self.guilds_updated.emit()
        else:
            self.fetch_guilds()

        # Private DM channels
        dms = data.get("private_channels") or []
        if dms:
            self.dm_channels = [self._normalize_dm(dm) for dm in dms if isinstance(dm, dict)]
            self._sort_dms()
            self._rebuild_dm_peer_ids()
            self.dms_updated.emit()
        else:
            self.fetch_dms()

        # Unread / mention state (v10 READY sends read_state as {"entries": [...]} or a list)
        raw_rs = data.get("read_state")
        rs_entries = raw_rs.get("entries", []) if isinstance(raw_rs, dict) else (raw_rs if isinstance(raw_rs, list) else [])
        for rs in rs_entries:
            if not isinstance(rs, dict):
                continue
            cid = rs.get("id")
            mc = int(rs.get("mention_count", 0) or 0)
            if cid and mc > 0:
                self.mention_counts[cid] = mc

        self.user_updated.emit()
        self.save_snapshot()
        # Drop the giant READY dict immediately and return freed heap pages to Linux
        data.clear()
        _malloc_trim()

    def _handle_guild_create(self, data: dict):
        raw_ch = data.get("channels")
        raw_roles = data.get("roles")
        g = self._normalize_guild(data)
        gid = g.get("id")
        if not gid:
            return
        replaced = False
        for i, existing in enumerate(self.guilds):
            if existing.get("id") == gid:
                self.guilds[i] = g
                replaced = True
                break
        if not replaced:
            self.guilds.append(g)
        if raw_ch:
            self.guild_channels[gid] = [
                _slim_channel(c) for c in raw_ch
                if isinstance(c, dict) and c.get("type") in (0, 4, 5)
            ]
            self.channels_updated.emit(gid)
        self._ingest_roles(gid, raw_roles)
        self.guilds_updated.emit()

    def _evict_old_channel_messages(self, keep: int = 3):
        while len(self.messages) > keep:
            cid, _ = self.messages.popitem(last=False)
            if cid == self.active_channel_id:
                # Re-insert active channel at end and stop
                self.messages[cid] = []
                break

    def _handle_message_create(self, msg: dict):
        cid = msg.get("channel_id")
        if not cid:
            return
        slim = _slim_message(msg)
        gid = msg.get("guild_id")
        author = slim.get("author") or {}
        if gid and author.get("id") and slim.get("member"):
            self._store_member(str(gid), str(author["id"]), slim["member"])
        # Only retain message history for channels we have already opened/loaded
        if cid in self.messages or cid == self.active_channel_id:
            lst = self.messages.setdefault(cid, [])
            self.messages.move_to_end(cid)
            if not any(m.get("id") == slim.get("id") for m in lst):
                lst.append(slim)
                if len(lst) > 120:
                    del lst[:len(lst) - 120]
            self._evict_old_channel_messages()

        author = slim.get("author") or {}
        preview = (slim.get("content") or "").strip()
        if not preview and slim.get("attachments"):
            preview = f"[{len(slim['attachments'])} attachment]"
        elif not preview and slim.get("embeds"):
            preview = "[embed]"
        self.last_message_preview[cid] = preview[:100]

        # Clear typing for author
        if cid in self.typing_users and author.get("id") in self.typing_users[cid]:
            self.typing_users[cid].pop(author["id"], None)
            self.typing_updated.emit(cid)

        # Update DM recency if this message belongs to a DM
        is_dm = False
        for dm in self.dm_channels:
            if dm.get("id") == cid:
                is_dm = True
                dm["last_message_id"] = slim.get("id")
                self._sort_dms()
                self.dms_updated.emit()
                break

        # Unread / mention tracking + ztOS notification
        me_id = self.current_user.get("id")
        if cid != self.active_channel_id and author.get("id") != me_id:
            self.unread_counts[cid] = self.unread_counts.get(cid, 0) + 1
            mentioned = any(u.get("id") == me_id for u in (slim.get("mentions") or [])) or slim.get("mention_everyone")
            if mentioned or is_dm:
                self.mention_counts[cid] = self.mention_counts.get(cid, 0) + 1
                sender = author.get("global_name") or author.get("username") or "Discord"
                ztos.notify(sender, preview or "New message")
                ztos.haptic("tap")
            if not is_dm:
                self.guilds_updated.emit()

        if cid == self.active_channel_id:
            self.message_appended.emit(cid, slim)
            self.messages_updated.emit(cid)

    def _handle_message_update(self, msg: dict):
        cid = msg.get("channel_id")
        mid = msg.get("id")
        if not cid or not mid or cid not in self.messages:
            return
        for i, existing in enumerate(self.messages[cid]):
            if existing.get("id") == mid:
                merged = dict(existing)
                merged.update(msg)
                self.messages[cid][i] = merged
                self.messages_updated.emit(cid)
                break

    def _handle_message_delete(self, data: dict):
        cid = data.get("channel_id")
        mid = data.get("id")
        if not cid or not mid or cid not in self.messages:
            return
        before = len(self.messages[cid])
        self.messages[cid] = [m for m in self.messages[cid] if m.get("id") != mid]
        if len(self.messages[cid]) != before:
            self.messages_updated.emit(cid)

    def _handle_poll_vote_event(self, data: dict, added: bool):
        cid = str(data.get("channel_id") or "")
        mid = str(data.get("message_id") or "")
        aid = data.get("answer_id")
        uid = str(data.get("user_id") or "")
        if not cid or not mid or aid is None or cid not in self.messages:
            return
        is_me = uid == str(self.current_user.get("id") or "")
        for m in self.messages[cid]:
            if str(m.get("id")) == mid and isinstance(m.get("poll"), dict):
                res = m["poll"].setdefault("results", {"is_finalized": False, "answer_counts": []})
                counts = res.setdefault("answer_counts", [])
                entry = next((c for c in counts if c.get("id") == aid), None)
                if entry is None:
                    entry = {"id": aid, "count": 0, "me_voted": False}
                    counts.append(entry)
                entry["count"] = max(0, int(entry.get("count", 0)) + (1 if added else -1))
                if is_me:
                    entry["me_voted"] = added
                self.messages_updated.emit(cid)
                break

    def vote_poll(self, channel_id: str, message_id: str, answer_id: int):
        """Toggle a vote on a poll answer (supports single-select & multiselect)."""
        target_msg = None
        for m in self.messages.get(channel_id, []):
            if str(m.get("id")) == str(message_id) and isinstance(m.get("poll"), dict):
                target_msg = m
                break
        if target_msg is None:
            return
        poll = target_msg["poll"]
        res = poll.setdefault("results", {"is_finalized": False, "answer_counts": []})
        if res.get("is_finalized"):
            return
        counts = res.setdefault("answer_counts", [])
        allow_multi = bool(poll.get("allow_multiselect", False))

        # Compute new selected answer_ids & optimistic local update
        selected = [int(c["id"]) for c in counts if c.get("me_voted")]
        aid = int(answer_id)
        if aid in selected:
            new_selected = [x for x in selected if x != aid]
        elif allow_multi:
            new_selected = selected + [aid]
        else:
            new_selected = [aid]

        # Apply optimistic counts locally
        old_set, new_set = set(selected), set(new_selected)
        for ch_id in old_set - new_set:
            entry = next((c for c in counts if int(c.get("id", -1)) == ch_id), None)
            if entry:
                entry["count"] = max(0, int(entry.get("count", 0)) - 1)
                entry["me_voted"] = False
        for ch_id in new_set - old_set:
            entry = next((c for c in counts if int(c.get("id", -1)) == ch_id), None)
            if entry is None:
                entry = {"id": ch_id, "count": 0, "me_voted": False}
                counts.append(entry)
            entry["count"] = int(entry.get("count", 0)) + 1
            entry["me_voted"] = True
        self.messages_updated.emit(channel_id)

        if not self.demo_mode and self.token:
            def done(_res, err):
                if err is not None:
                    self.error_occurred.emit(f"Poll vote failed: {err}")
            self.rest.call_async(lambda: self.rest.vote_poll(channel_id, message_id, new_selected), done)

    def _handle_presence_update(self, data: dict):
        user = data.get("user") or {}
        uid = str(user.get("id") or "")
        status = data.get("status")
        if uid and status and self.presences.get(uid) != status:
            self.presences[uid] = status
            if uid in self._dm_peer_ids:
                self.presence_updated.emit(uid, status)

    def _handle_typing_start(self, data: dict):
        cid = data.get("channel_id")
        uid = data.get("user_id")
        if not cid or not uid or uid == self.current_user.get("id"):
            return
        member = data.get("member") or {}
        user = member.get("user") or {}
        name = member.get("nick") or user.get("global_name") or user.get("username") or "Someone"
        self.typing_users.setdefault(cid, {})[uid] = (name, time.monotonic() + 8.0)
        self.typing_updated.emit(cid)

    def _expire_typing(self):
        now = time.monotonic()
        for cid in list(self.typing_users.keys()):
            d = self.typing_users[cid]
            expired = [uid for uid, (_, exp) in d.items() if exp <= now]
            if expired:
                for uid in expired:
                    d.pop(uid, None)
                self.typing_updated.emit(cid)

    def _upsert_dm(self, dm: dict):
        dm = self._normalize_dm(dm)
        self.dm_channels = [c for c in self.dm_channels if c.get("id") != dm.get("id")] + [dm]
        self._sort_dms()
        self._rebuild_dm_peer_ids()

    def _sort_dms(self):
        self.dm_channels.sort(
            key=lambda c: snowflake_ts(c.get("last_message_id") or c.get("id")),
            reverse=True,
        )

    # ---- REST actions ----

    def fetch_guilds(self):
        if self.demo_mode or not self.token:
            return
        def done(res, err):
            if err is None and isinstance(res, list):
                self.guilds = res
                self.guilds_updated.emit()
        self.rest.call_async(self.rest.get_guilds, done)

    def fetch_guild_channels(self, guild_id: str):
        if self.demo_mode or not self.token:
            self.channels_updated.emit(guild_id)
            return
        def done(res, err):
            if err is None and isinstance(res, list):
                self.guild_channels[guild_id] = [
                    _slim_channel(c) for c in res
                    if isinstance(c, dict) and c.get("type") in (0, 4, 5)
                ]
                self.channels_updated.emit(guild_id)
            elif err is not None:
                self.error_occurred.emit(str(err))
        self.rest.call_async(lambda: self.rest.get_guild_channels(guild_id), done)

    def fetch_dms(self):
        if self.demo_mode or not self.token:
            return
        def done(res, err):
            if err is None and isinstance(res, list):
                self.dm_channels = res
                self._sort_dms()
                self.dms_updated.emit()
        self.rest.call_async(self.rest.get_dm_channels, done)

    def open_channel(self, channel_id: str, guild_id: Optional[str] = None):
        self.active_channel_id = channel_id
        self.unread_counts.pop(channel_id, None)
        self.mention_counts.pop(channel_id, None)
        self.guilds_updated.emit()
        self.dms_updated.emit()
        if guild_id and not self.demo_mode:
            self.gateway.subscribe_channel(guild_id, channel_id)
        if channel_id not in self.messages or len(self.messages[channel_id]) < 15:
            self.fetch_messages(channel_id)

    def close_channel(self, channel_id: str):
        if self.active_channel_id == channel_id:
            self.active_channel_id = None

    def fetch_messages(self, channel_id: str, before: Optional[str] = None, on_complete=None):
        if self.demo_mode or not self.token:
            if on_complete:
                on_complete(0)
            return
        def done(res, err):
            if err is not None:
                self.error_occurred.emit(str(err))
                if on_complete:
                    on_complete(0)
                return
            batch = [_slim_message(m) for m in reversed(res or [])]  # oldest-first, slimmed
            existing = self.messages.get(channel_id, [])
            if before:
                known = {m.get("id") for m in existing}
                prepended = [m for m in batch if m.get("id") not in known]
                self.messages[channel_id] = (prepended + existing)[-150:]
                added = len(prepended)
            else:
                self.messages[channel_id] = batch[-120:]
                added = len(batch)
            self.messages.move_to_end(channel_id)
            self._evict_old_channel_messages()
            self.messages_updated.emit(channel_id)
            if on_complete:
                on_complete(added)
        self.rest.call_async(lambda: self.rest.get_messages(channel_id, before=before, limit=40), done)

    def trim_memory(self, background: bool = True):
        """Release transient RAM caches and return freed heap pages to the OS."""
        self.media.mem.clear()
        if background:
            # Keep only the active channel (last 50 messages) while backgrounded
            keep_cid = self.active_channel_id
            for cid in list(self.messages.keys()):
                if cid != keep_cid:
                    self.messages.pop(cid, None)
                else:
                    self.messages[cid] = self.messages[cid][-50:]
        else:
            self._evict_old_channel_messages(keep=2)
        _malloc_trim()

    def fetch_pinned(self, channel_id: str, callback):
        if self.demo_mode:
            pins = [m for m in self.messages.get(channel_id, []) if m.get("pinned")]
            callback(pins, None)
            return
        self.rest.call_async(lambda: self.rest.get_pinned_messages(channel_id), callback)

    def send_message(self, channel_id: str, content: str, reply_to: Optional[str] = None):
        content = content.strip()
        if not content:
            return
        if self.demo_mode:
            msg = {
                "id": str(int(time.time() * 1000) << 22),
                "channel_id": channel_id,
                "author": self.current_user,
                "content": content,
                "timestamp": datetime.now(timezone.utc).isoformat(),
                "attachments": [],
                "embeds": [],
            }
            self._handle_message_create(msg)
            return
        def done(res, err):
            if err is not None:
                self.error_occurred.emit(f"Send failed: {err}")
            elif isinstance(res, dict):
                self._handle_message_create(res)
        self.rest.call_async(lambda: self.rest.send_message(channel_id, content, reply_to=reply_to), done)

    def edit_message(self, channel_id: str, message_id: str, new_content: str):
        if self.demo_mode:
            self._handle_message_update({
                "channel_id": channel_id,
                "id": message_id,
                "content": new_content,
                "edited_timestamp": datetime.now(timezone.utc).isoformat(),
            })
            return
        def done(res, err):
            if err is not None:
                self.error_occurred.emit(f"Edit failed: {err}")
            elif isinstance(res, dict):
                self._handle_message_update(res)
        self.rest.call_async(lambda: self.rest.edit_message(channel_id, message_id, new_content), done)

    def delete_message(self, channel_id: str, message_id: str):
        if self.demo_mode:
            self._handle_message_delete({"channel_id": channel_id, "id": message_id})
            return
        def done(_res, err):
            if err is not None:
                self.error_occurred.emit(f"Delete failed: {err}")
            else:
                self._handle_message_delete({"channel_id": channel_id, "id": message_id})
        self.rest.call_async(lambda: self.rest.delete_message(channel_id, message_id), done)

    def trigger_typing(self, channel_id: str):
        if self.demo_mode or not self.token:
            return
        self.rest.call_async(lambda: self.rest.trigger_typing(channel_id), None)

    def set_presence(self, status: str, custom_status: Optional[str] = None):
        self.user_status = status
        if custom_status is not None:
            self.custom_status = custom_status
        self.store["user_status"] = self.user_status
        self.store["custom_status"] = self.custom_status
        self.store.save()
        if not self.demo_mode and self.token:
            self.gateway.update_presence(self.user_status, self.custom_status)
            self.rest.call_async(
                lambda: self.rest.update_user_settings(status=self.user_status, custom_status=self.custom_status),
                None,
            )
        self.user_updated.emit()

    # ---- Helpers (server profiles, roles, nicknames, user profile fetch) ----

    def get_member(self, guild_id: Optional[str], user_id: Optional[str],
                   inline_member: Optional[dict] = None) -> Optional[dict]:
        cached = self.guild_members.get(str(guild_id), {}).get(str(user_id)) if (guild_id and user_id) else None
        if inline_member and cached:
            merged = dict(cached)
            merged.update(inline_member)
            return merged
        return inline_member or cached

    def display_name_for(self, user: dict, guild_id: Optional[str] = None,
                         member: Optional[dict] = None) -> str:
        uid = str(user.get("id") or "")
        mb = self.get_member(guild_id, uid, member)
        if mb and mb.get("nick"):
            return str(mb["nick"])
        return user.get("global_name") or user.get("username") or "unknown"

    def avatar_url_for(self, user: dict, guild_id: Optional[str] = None,
                       member: Optional[dict] = None, size: int = 64) -> str:
        uid = str(user.get("id") or "")
        mb = self.get_member(guild_id, uid, member)
        if guild_id and mb and mb.get("avatar"):
            return guild_member_avatar_url(str(guild_id), uid, mb["avatar"], size)
        return avatar_url(user, size) if user.get("avatar") else ""

    def avatar_decoration_url_for(self, user: dict, guild_id: Optional[str] = None,
                                  member: Optional[dict] = None, size: int = 96) -> str:
        uid = str(user.get("id") or "")
        mb = self.get_member(guild_id, uid, member)
        dec = (mb or {}).get("avatar_decoration_data") or user.get("avatar_decoration_data")
        if isinstance(dec, dict) and dec.get("asset"):
            return avatar_decoration_url(dec["asset"], size)
        return ""

    def banner_url_for(self, user: dict, guild_id: Optional[str] = None,
                       member: Optional[dict] = None,
                       guild_member_profile: Optional[dict] = None, size: int = 480) -> str:
        uid = str(user.get("id") or "")
        mb = self.get_member(guild_id, uid, member)
        m_banner = (guild_member_profile or {}).get("banner") or (mb or {}).get("banner")
        if guild_id and m_banner:
            return guild_member_banner_url(str(guild_id), uid, m_banner, size)
        if user.get("banner"):
            return banner_url(uid, user["banner"], size)
        return ""

    def nameplate_url_for(self, user: dict) -> str:
        col = user.get("collectibles")
        if isinstance(col, dict):
            np = col.get("nameplate")
            if isinstance(np, dict) and np.get("asset"):
                return nameplate_url(np["asset"])
        return ""

    def role_color_for(self, guild_id: Optional[str], member: Optional[dict]) -> Optional[int]:
        if not guild_id or not member:
            return None
        roles_map = self.guild_roles.get(str(guild_id))
        if not roles_map:
            return None
        best_pos = -1
        best_col = 0
        for rid in member.get("roles") or []:
            info = roles_map.get(str(rid))
            if info and info[1] > 0 and info[2] >= best_pos:
                best_pos = info[2]
                best_col = info[1]
        return best_col if best_col > 0 else None

    def role_name(self, guild_id: Optional[str], role_id: str) -> str:
        if guild_id:
            info = self.guild_roles.get(str(guild_id), {}).get(str(role_id))
            if info and info[0]:
                return info[0]
        return "role"

    def channel_name(self, guild_id: Optional[str], channel_id: str) -> str:
        if guild_id:
            for c in self.guild_channels.get(str(guild_id), []):
                if str(c.get("id")) == str(channel_id) and c.get("name"):
                    return str(c["name"])
        return "channel"

    def fetch_user_profile(self, user_id: str, guild_id: Optional[str], callback):
        if self.demo_mode or not self.token:
            callback({"user": self.users.get(user_id, {"id": user_id})}, None)
            return

        def done(res, err):
            if err is None and isinstance(res, dict):
                gm = res.get("guild_member")
                if guild_id and isinstance(gm, dict):
                    self._store_member(str(guild_id), str(user_id), gm)
            callback(res, err)

        self.rest.call_async(lambda: self.rest.get_user_profile(user_id, guild_id), done)

    def open_or_create_dm(self, recipient_id: str, callback):
        # Check if a 1:1 DM with this user already exists
        for dm in self.dm_channels:
            if dm.get("type") == 1:
                recs = dm.get("recipients") or []
                if len(recs) == 1 and str(recs[0].get("id")) == str(recipient_id):
                    callback(dm, None)
                    return
        if self.demo_mode or not self.token:
            callback(None, RuntimeError("Not connected"))
            return

        def done(res, err):
            if err is None and isinstance(res, dict) and res.get("id"):
                self._upsert_dm(res)
                self.dms_updated.emit()
                callback(self._normalize_dm(res), None)
            else:
                callback(None, err)

        self.rest.call_async(lambda: self.rest.create_dm(recipient_id), done)

    def guild_unread_info(self, guild_id: str) -> tuple[int, int]:
        """Return (unread_total, mention_total) for a guild."""
        unreads = mentions = 0
        for ch in self.guild_channels.get(guild_id, []):
            cid = ch.get("id")
            unreads += self.unread_counts.get(cid, 0)
            mentions += self.mention_counts.get(cid, 0)
        return unreads, mentions

    def typing_text(self, channel_id: str) -> str:
        names = [n for n, _ in self.typing_users.get(channel_id, {}).values()]
        if not names:
            return ""
        if len(names) == 1:
            return f"{names[0]} is typing..."
        if len(names) == 2:
            return f"{names[0]} and {names[1]} are typing..."
        return "Several people are typing..."

    # ---- Demo / Preview mode (for offline testing without a token) ----

    def enter_demo_mode(self):
        self.demo_mode = True
        self.connection_state = "demo"
        self.current_user = {
            "id": "100000000000000001",
            "username": "wolly",
            "global_name": "Wolly",
            "avatar": None,
            "bio": "Building native Metro apps for ztOS on mainline Linux ARM.",
        }
        self.user_bio = self.current_user["bio"]
        self.custom_status = "Running ztMETRO on Galaxy S8"

        self.guilds = [
            {"id": "2001", "name": "ztOS Community", "icon": None},
            {"id": "2002", "name": "Mainline Linux Mobile", "icon": None},
            {"id": "2003", "name": "Windows Phone Metro Design", "icon": None},
        ]
        self.guild_channels = {
            "2001": [
                {"id": "c_cat1", "type": 4, "name": "GENERAL", "position": 0},
                {"id": "c_gen", "type": 0, "name": "general", "parent_id": "c_cat1", "position": 0, "topic": "ztOS discussion & daily builds"},
                {"id": "c_sdk", "type": 0, "name": "sdk-apps", "parent_id": "c_cat1", "position": 1, "topic": "Python + Qt & ZrnMetroCore apps"},
                {"id": "c_cat2", "type": 4, "name": "DEVICES", "position": 1},
                {"id": "c_s8", "type": 0, "name": "galaxy-s8-dreamlte", "parent_id": "c_cat2", "position": 0, "topic": "Exynos 8895 kernel & Panfrost"},
            ],
            "2002": [
                {"id": "c_m1", "type": 4, "name": "KERNEL", "position": 0},
                {"id": "c_m_gen", "type": 0, "name": "bringup", "parent_id": "c_m1", "position": 0},
            ],
            "2003": [
                {"id": "c_w_gen", "type": 0, "name": "typography", "position": 0},
            ],
        }
        now_iso = datetime.now(timezone.utc).isoformat()
        self.dm_channels = [
            {
                "id": "dm_1",
                "type": 1,
                "last_message_id": str(int(time.time() * 1000) << 22),
                "recipients": [{"id": "3001", "username": "zerone", "global_name": "Zerone Labs", "avatar": None}],
            },
            {
                "id": "dm_2",
                "type": 1,
                "last_message_id": str(int((time.time() - 1800) * 1000) << 22),
                "recipients": [{"id": "3002", "username": "lumia", "global_name": "Lumia 930", "avatar": None}],
            },
            {
                "id": "dm_3",
                "type": 3,
                "name": "Exynos 8895 Crew",
                "last_message_id": str(int((time.time() - 7200) * 1000) << 22),
                "recipients": [
                    {"id": "3001", "username": "zerone", "global_name": "Zerone Labs"},
                    {"id": "3003", "username": "panfrost", "global_name": "Panfrost Dev"},
                ],
            },
        ]
        self.presences = {"3001": "online", "3002": "idle", "3003": "dnd"}
        self.unread_counts = {"c_gen": 3, "dm_1": 2}
        self.mention_counts = {"c_gen": 1, "dm_1": 1}
        self.last_message_preview = {
            "dm_1": "Accent color sync from ztOS Settings looks super crisp!",
            "dm_2": "Turnstile transitions running at a locked 60fps.",
            "dm_3": "New Panfrost build is ready for testing.",
        }
        self.messages = {
            "c_gen": [
                {
                    "id": "m1", "channel_id": "c_gen", "pinned": True,
                    "author": {"id": "3001", "username": "zerone", "global_name": "Zerone Labs"},
                    "content": "Welcome to ztOS Discord! Change your accent color in ztOS Settings and watch this client update live.",
                    "timestamp": now_iso, "attachments": [], "embeds": [],
                },
                {
                    "id": "m2", "channel_id": "c_gen",
                    "author": {"id": "3002", "username": "lumia", "global_name": "Lumia 930"},
                    "content": "Zero border radius, pure Metro typography, and virtualized scrolling.",
                    "timestamp": now_iso, "attachments": [], "embeds": [],
                },
                {
                    "id": "m3", "channel_id": "c_gen",
                    "author": self.current_user,
                    "content": "Testing current-user accent highlight and message composer!",
                    "timestamp": now_iso, "attachments": [], "embeds": [],
                },
            ],
            "dm_1": [
                {
                    "id": "dm_m1", "channel_id": "dm_1",
                    "author": {"id": "3001", "username": "zerone", "global_name": "Zerone Labs"},
                    "content": "Accent color sync from ztOS Settings looks super crisp!",
                    "timestamp": now_iso, "attachments": [], "embeds": [],
                },
            ],
        }
        self.auth_changed.emit(True)
        self.connection_changed.emit("demo")
        self.user_updated.emit()
        self.guilds_updated.emit()
        self.dms_updated.emit()

    def shutdown(self):
        self.gateway.stop()
        self.rest.shutdown()
        self.media.shutdown()
