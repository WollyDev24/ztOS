# SPDX-License-Identifier: GPL-2.0-or-later
"""Discord REST API v10 client with per-route rate limiting and 429 backoff.

All requests execute off the UI thread via ThreadPoolExecutor so the Metro UI
never stalls waiting on network I/O or JSON parsing.
"""
from __future__ import annotations

import json
import ssl
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from typing import Any, Callable, Dict, List, Optional

from PySide6.QtCore import QObject, Signal

API_BASE = "https://discord.com/api/v10"
CDN_BASE = "https://cdn.discordapp.com"
USER_AGENT = "Mozilla/5.0 (Linux; ztOS) AppleWebKit/537.36 (KHTML, like Gecko) ztOS-Discord/1.0"


class DiscordAPIError(Exception):
    def __init__(self, status: int, message: str, code: int = 0):
        super().__init__(f"HTTP {status}: {message}")
        self.status = status
        self.message = message
        self.code = code


class AuthError(DiscordAPIError):
    pass


def avatar_url(user: dict, size: int = 64) -> str:
    uid = user.get("id", "")
    av = user.get("avatar")
    if av and uid:
        ext = "gif" if av.startswith("a_") else "webp"
        return f"{CDN_BASE}/avatars/{uid}/{av}.{ext}?size={size}"
    disc = str(user.get("discriminator") or "0")
    if disc != "0" and disc.isdigit():
        idx = int(disc) % 5
    else:
        try:
            idx = (int(uid) >> 22) % 6
        except (TypeError, ValueError):
            idx = 0
    return f"{CDN_BASE}/embed/avatars/{idx}.png"


def guild_icon_url(guild: dict, size: int = 64) -> str:
    gid = guild.get("id", "")
    icon = guild.get("icon")
    if icon and gid:
        ext = "webp"
        return f"{CDN_BASE}/icons/{gid}/{icon}.{ext}?size={size}"
    return ""


def guild_member_avatar_url(guild_id: str, user_id: str, member_avatar: Optional[str], size: int = 64) -> str:
    if guild_id and user_id and member_avatar:
        ext = "gif" if member_avatar.startswith("a_") else "webp"
        return f"{CDN_BASE}/guilds/{guild_id}/users/{user_id}/avatars/{member_avatar}.{ext}?size={size}"
    return ""


def banner_url(user_id: str, banner_hash: Optional[str], size: int = 480) -> str:
    if user_id and banner_hash:
        return f"{CDN_BASE}/banners/{user_id}/{banner_hash}.webp?size={size}"
    return ""


def guild_member_banner_url(guild_id: str, user_id: str, member_banner: Optional[str], size: int = 480) -> str:
    if guild_id and user_id and member_banner:
        return f"{CDN_BASE}/guilds/{guild_id}/users/{user_id}/banners/{member_banner}.webp?size={size}"
    return ""


def avatar_decoration_url(asset: Optional[str], size: int = 96) -> str:
    if asset:
        return f"{CDN_BASE}/avatar-decoration-presets/{asset}.png?size={size}&passthrough=false"
    return ""


def nameplate_url(asset: Optional[str]) -> str:
    if asset:
        clean = asset if asset.endswith("/") else (asset + "/")
        return f"{CDN_BASE}/assets/collectibles/{clean}static.png"
    return ""


class _RateLimiter:
    """Tracks Discord per-route buckets (X-RateLimit-*) and global 429 backoffs."""

    def __init__(self):
        self._lock = threading.Lock()
        self._route_to_bucket: Dict[str, str] = {}
        self._buckets: Dict[str, tuple[int, float]] = {}  # bucket -> (remaining, reset_monotonic)
        self._global_until: float = 0.0

    def wait_for(self, route: str):
        while True:
            now = time.monotonic()
            delay = 0.0
            with self._lock:
                if self._global_until > now:
                    delay = self._global_until - now
                else:
                    bucket = self._route_to_bucket.get(route)
                    if bucket and bucket in self._buckets:
                        rem, reset_at = self._buckets[bucket]
                        if rem <= 0 and reset_at > now:
                            delay = reset_at - now
            if delay > 0:
                time.sleep(min(delay + 0.05, 30.0))
            else:
                return

    def update(self, route: str, headers: Dict[str, str]):
        low = {k.lower(): v for k, v in headers.items()}
        bucket = low.get("x-ratelimit-bucket")
        rem_s = low.get("x-ratelimit-remaining")
        reset_after_s = low.get("x-ratelimit-reset-after")
        if bucket and rem_s is not None and reset_after_s is not None:
            try:
                rem = int(rem_s)
                reset_at = time.monotonic() + float(reset_after_s)
                with self._lock:
                    self._route_to_bucket[route] = bucket
                    self._buckets[bucket] = (rem, reset_at)
            except ValueError:
                pass

    def note_429(self, route: str, retry_after: float, is_global: bool):
        until = time.monotonic() + max(0.25, float(retry_after))
        with self._lock:
            if is_global:
                self._global_until = max(self._global_until, until)
            else:
                bucket = self._route_to_bucket.get(route, route)
                self._route_to_bucket[route] = bucket
                self._buckets[bucket] = (0, until)


class _CallBridge(QObject):
    """Marshals background REST results safely onto the Qt UI thread."""
    finished = Signal(object, object, object)  # (callback, result, error)

    def __init__(self, parent: Optional[QObject] = None):
        super().__init__(parent)
        self.finished.connect(self._dispatch)

    def _dispatch(self, callback, result, error):
        if callback is not None:
            callback(result, error)


class DiscordREST:
    """Thread-safe Discord REST v10 client."""

    def __init__(self, parent: Optional[QObject] = None):
        self._token: str = ""
        self._limiter = _RateLimiter()
        self._ssl_ctx = ssl.create_default_context()
        self._pool = ThreadPoolExecutor(max_workers=2, thread_name_prefix="discord-rest")
        self._bridge = _CallBridge(parent)

    def set_token(self, token: str):
        self._token = token.strip()

    def _request(self, method: str, path: str, route: str,
                 params: Optional[Dict[str, Any]] = None,
                 payload: Optional[Dict[str, Any]] = None,
                 retries: int = 3) -> Any:
        if not self._token:
            raise AuthError(401, "Not authenticated")
        url = API_BASE + path
        if params:
            q = urllib.parse.urlencode({k: v for k, v in params.items() if v is not None})
            if q:
                url = f"{url}?{q}"

        body = json.dumps(payload).encode("utf-8") if payload is not None else None
        headers = {
            "Authorization": self._token,
            "User-Agent": USER_AGENT,
            "Accept": "application/json",
        }
        if body is not None:
            headers["Content-Type"] = "application/json"

        for attempt in range(retries + 1):
            self._limiter.wait_for(route)
            req = urllib.request.Request(url, data=body, headers=headers, method=method)
            try:
                with urllib.request.urlopen(req, timeout=15.0, context=self._ssl_ctx) as resp:
                    self._limiter.update(route, dict(resp.headers.items()))
                    raw = resp.read()
                    if not raw:
                        return None
                    return json.loads(raw.decode("utf-8"))
            except urllib.error.HTTPError as e:
                raw = b""
                try:
                    raw = e.read()
                except Exception:
                    pass
                err_json = {}
                try:
                    err_json = json.loads(raw.decode("utf-8")) if raw else {}
                except Exception:
                    pass
                self._limiter.update(route, dict(e.headers.items()) if e.headers else {})
                if e.code == 429 and attempt < retries:
                    retry_after = float(err_json.get("retry_after", 1.5))
                    is_global = bool(err_json.get("global", False))
                    self._limiter.note_429(route, retry_after, is_global)
                    time.sleep(min(retry_after + 0.05, 15.0))
                    continue
                msg = err_json.get("message") or e.reason or f"HTTP {e.code}"
                code = int(err_json.get("code", 0) or 0)
                if e.code in (401, 403):
                    raise AuthError(e.code, msg, code)
                raise DiscordAPIError(e.code, msg, code)
            except Exception as e:
                if attempt < retries:
                    time.sleep(0.5 * (attempt + 1))
                    continue
                raise DiscordAPIError(0, str(e))

    def call_async(self, fn: Callable[[], Any],
                   on_done: Optional[Callable[[Any, Optional[Exception]], None]] = None):
        def worker():
            try:
                res = fn()
                self._bridge.finished.emit(on_done, res, None)
            except Exception as exc:
                self._bridge.finished.emit(on_done, None, exc)
        self._pool.submit(worker)

    # ---- Discord v10 endpoints ----

    def get_current_user(self) -> dict:
        return self._request("GET", "/users/@me", "GET /users/@me")

    def get_guilds(self) -> List[dict]:
        return self._request("GET", "/users/@me/guilds", "GET /users/@me/guilds") or []

    def get_guild_channels(self, guild_id: str) -> List[dict]:
        return self._request("GET", f"/guilds/{guild_id}/channels", f"GET /guilds/{guild_id}/channels") or []

    def get_dm_channels(self) -> List[dict]:
        return self._request("GET", "/users/@me/channels", "GET /users/@me/channels") or []

    def get_messages(self, channel_id: str, before: Optional[str] = None,
                     after: Optional[str] = None, limit: int = 50) -> List[dict]:
        params: Dict[str, Any] = {"limit": limit}
        if before:
            params["before"] = before
        if after:
            params["after"] = after
        return self._request("GET", f"/channels/{channel_id}/messages",
                             f"GET /channels/{channel_id}/messages", params=params) or []

    def get_pinned_messages(self, channel_id: str) -> List[dict]:
        return self._request("GET", f"/channels/{channel_id}/pins",
                             f"GET /channels/{channel_id}/pins") or []

    def send_message(self, channel_id: str, content: str,
                     reply_to: Optional[str] = None) -> dict:
        body: Dict[str, Any] = {"content": content}
        if reply_to:
            body["message_reference"] = {"message_id": reply_to}
        return self._request("POST", f"/channels/{channel_id}/messages",
                             f"POST /channels/{channel_id}/messages", payload=body)

    def edit_message(self, channel_id: str, message_id: str, content: str) -> dict:
        return self._request("PATCH", f"/channels/{channel_id}/messages/{message_id}",
                             f"PATCH /channels/{channel_id}/messages", payload={"content": content})

    def delete_message(self, channel_id: str, message_id: str) -> None:
        self._request("DELETE", f"/channels/{channel_id}/messages/{message_id}",
                      f"DELETE /channels/{channel_id}/messages")

    def trigger_typing(self, channel_id: str) -> None:
        self._request("POST", f"/channels/{channel_id}/typing",
                      f"POST /channels/{channel_id}/typing")

    def update_user_settings(self, status: Optional[str] = None,
                             custom_status: Optional[str] = None) -> dict:
        body: Dict[str, Any] = {}
        if status is not None:
            body["status"] = status
        if custom_status is not None:
            body["custom_status"] = {"text": custom_status} if custom_status else None
        return self._request("PATCH", "/users/@me/settings",
                             "PATCH /users/@me/settings", payload=body)

    def update_profile_bio(self, bio: str) -> dict:
        return self._request("PATCH", "/users/@me/profile",
                             "PATCH /users/@me/profile", payload={"bio": bio})

    def get_user_profile(self, user_id: str, guild_id: Optional[str] = None) -> dict:
        params: Dict[str, Any] = {"with_mutual_guilds": "true"}
        if guild_id:
            params["guild_id"] = guild_id
        return self._request("GET", f"/users/{user_id}/profile",
                             "GET /users/profile", params=params) or {}

    def create_dm(self, recipient_id: str) -> dict:
        return self._request("POST", "/users/@me/channels",
                             "POST /users/@me/channels", payload={"recipient_id": recipient_id}) or {}

    def vote_poll(self, channel_id: str, message_id: str, answer_ids: List[int]) -> None:
        self._request("PUT", f"/channels/{channel_id}/polls/{message_id}/answers/@me",
                      f"PUT /channels/{channel_id}/polls/answers",
                      payload={"answer_ids": [int(a) for a in answer_ids]})

    def shutdown(self):
        self._pool.shutdown(wait=False, cancel_futures=True)
