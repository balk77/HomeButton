"""Home Assistant Supervisor REST & Core WebSocket state mirror."""

from __future__ import annotations

import asyncio
import copy
import json
import logging
import os
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from typing import Any, Awaitable, Callable, Iterable
from urllib.parse import urlparse, urlunparse

import httpx
import websockets

logger = logging.getLogger(__name__)

StateChangeCallback = Callable[[str, dict[str, Any] | None], Awaitable[None] | None]
BulkSyncCallback = Callable[[], Awaitable[None] | None]


@dataclass(frozen=True)
class MqttCredentials:
    """Mosquitto connection parameters retrieved from Home Assistant Supervisor."""

    host: str
    port: int = 1883
    username: str = ""
    password: str = ""
    ssl: bool = False

    def to_welcome_dict(self) -> dict[str, Any]:
        return {
            "host": self.host,
            "port": self.port,
            "username": self.username,
            "password": self.password,
            "ssl": self.ssl,
        }


@dataclass(frozen=True)
class HAEndpointConfig:
    """Resolved Home Assistant / Supervisor endpoints and auth mode."""

    mode: str  # "lan_override" | "supervisor_tcp" (future: "unix_socket")
    token: str
    supervisor_url: str
    ha_base_url: str
    ha_api_url: str
    core_ws_url: str


def _strip_ha_base_url(raw_url: str) -> str:
    """Normalize HA_BASE_URL by stripping trailing slashes and any trailing '/api'."""
    cleaned = raw_url.strip().rstrip("/")
    if cleaned.lower().endswith("/api"):
        cleaned = cleaned[:-4].rstrip("/")
    return cleaned


def _derive_ws_url_from_http(ha_root_url: str) -> str:
    """Derive ws(s)://<host>/api/websocket from an HTTP(S) HA base URL."""
    parsed = urlparse(ha_root_url)
    ws_scheme = "wss" if parsed.scheme.lower() == "https" else "ws"
    base_path = parsed.path.rstrip("/")
    return urlunparse((ws_scheme, parsed.netloc, f"{base_path}/api/websocket", "", "", ""))


def resolve_ha_endpoint_config(
    token: str | None = None,
    supervisor_url: str | None = None,
    core_ws_url: str | None = None,
    ui_settings: dict[str, Any] | None = None,
) -> HAEndpointConfig:
    """Select Home Assistant endpoints & auth token with explicit mode priority.

    Priority 1: UI Settings (settings.json) or Direct LAN overrides (HA_BASE_URL / HA_WS_URL / HA_TOKEN).
    Priority 2: TODO - Future Home Assistant Unix socket mode using SUPERVISOR_SOCKET
                and HOMEASSISTANT_API_SOCKET once Supervisor deprecates TCP
                SUPERVISOR_TOKEN (httpx AsyncHTTPTransport(uds=...) & websockets
                unix_connect are already available in addon/requirements.txt).
    Priority 3: Existing SUPERVISOR_TOKEN over TCP fallback (unchanged).
    """
    ui_ha_base = str((ui_settings or {}).get("ha_base_url") or "").strip()
    ui_ha_ws = str((ui_settings or {}).get("ha_ws_url") or "").strip()
    ui_ha_token = str((ui_settings or {}).get("ha_token") or "").strip()
    has_ui_ha = bool(ui_ha_base or ui_ha_ws or ui_ha_token)

    env_ha_base = os.environ.get("HA_BASE_URL", "").strip()
    env_ha_ws = os.environ.get("HA_WS_URL", "").strip()
    env_ha_token = os.environ.get("HA_TOKEN", "").strip()
    has_env_ha = bool(env_ha_base or env_ha_ws or env_ha_token)

    if (token is None and supervisor_url is None and core_ws_url is None) and (has_ui_ha or has_env_ha):
        chosen_base = ui_ha_base if has_ui_ha else env_ha_base
        chosen_ws = ui_ha_ws if has_ui_ha else env_ha_ws
        chosen_token = ui_ha_token if has_ui_ha else env_ha_token
        if not chosen_base and not has_ui_ha:
            chosen_base = env_ha_base
        if not chosen_ws and not has_ui_ha:
            chosen_ws = env_ha_ws
        if not chosen_token and has_ui_ha and not ui_ha_base and not ui_ha_ws:
            chosen_token = ui_ha_token

        ha_root = _strip_ha_base_url(chosen_base) if chosen_base else ""
        if chosen_ws:
            ws_url = chosen_ws.strip().rstrip("/")
            if not ha_root:
                parsed_ws = urlparse(ws_url)
                http_scheme = "https" if parsed_ws.scheme.lower() == "wss" else "http"
                ws_path = parsed_ws.path.rstrip("/")
                if ws_path.endswith("/api/websocket"):
                    ws_path = ws_path[: -len("/api/websocket")]
                ha_root = urlunparse((http_scheme, parsed_ws.netloc, ws_path, "", "", "")).rstrip("/")
        elif ha_root:
            ws_url = _derive_ws_url_from_http(ha_root)
        else:
            ws_url = ""

        return HAEndpointConfig(
            mode="lan_override",
            token=chosen_token,
            supervisor_url=ha_root,
            ha_base_url=ha_root,
            ha_api_url=f"{ha_root}/api" if ha_root else "",
            core_ws_url=ws_url,
        )

    # TODO (Priority 2): Add Unix socket mode when SUPERVISOR_SOCKET / HOMEASSISTANT_API_SOCKET
    # are provided by Supervisor; keep Priority 3 TCP fallback below until tested in HA.

    sup_token = token if token is not None else os.environ.get("SUPERVISOR_TOKEN", "")
    sup_url = (supervisor_url or os.environ.get("SUPERVISOR_URL", "http://supervisor")).rstrip("/")
    ws_url = core_ws_url or os.environ.get("SUPERVISOR_CORE_WS_URL", "ws://supervisor/core/websocket")
    ha_root = f"{sup_url}/core"
    return HAEndpointConfig(
        mode="supervisor_tcp",
        token=sup_token,
        supervisor_url=sup_url,
        ha_base_url=ha_root,
        ha_api_url=f"{ha_root}/api",
        core_ws_url=ws_url,
    )


def resolve_mqtt_credentials_from_env(
    ui_settings: dict[str, Any] | None = None,
) -> MqttCredentials | None:
    """Build MqttCredentials from UI settings first, then MQTT_HOST/PORT/USER/PASS env vars."""
    ui_host = str((ui_settings or {}).get("mqtt_host") or "").strip()
    if ui_host:
        raw_ui_port = (ui_settings or {}).get("mqtt_port")
        port = int(raw_ui_port) if raw_ui_port else 1883
        return MqttCredentials(
            host=ui_host,
            port=port,
            username=str((ui_settings or {}).get("mqtt_user") or ""),
            password=str((ui_settings or {}).get("mqtt_pass") or ""),
            ssl=False,
        )

    host = os.environ.get("MQTT_HOST", "").strip()
    if not host:
        return None
    raw_port = os.environ.get("MQTT_PORT", "").strip()
    port = int(raw_port) if raw_port else 1883
    return MqttCredentials(
        host=host,
        port=port,
        username=os.environ.get("MQTT_USER", ""),
        password=os.environ.get("MQTT_PASS", ""),
        ssl=False,
    )


class SupervisorError(RuntimeError):
    """Raised when a Supervisor API or WebSocket request fails."""


class SupervisorClient:
    """Manages HA/Supervisor token auth, /services/mqtt lookup, and Core WS state mirror."""

    def __init__(
        self,
        token: str | None = None,
        supervisor_url: str | None = None,
        core_ws_url: str | None = None,
        ui_settings: dict[str, Any] | None = None,
    ) -> None:
        self._explicit_args = (token, supervisor_url, core_ws_url)
        self._ui_settings: dict[str, Any] = copy.deepcopy(ui_settings) if ui_settings else {}
        self.endpoints = resolve_ha_endpoint_config(
            token=token,
            supervisor_url=supervisor_url,
            core_ws_url=core_ws_url,
            ui_settings=self._ui_settings,
        )
        self.auth_mode = self.endpoints.mode
        self.token = self.endpoints.token
        self.supervisor_url = self.endpoints.supervisor_url
        self.ha_base_url = self.endpoints.ha_base_url
        self.ha_api_url = self.endpoints.ha_api_url
        self.core_ws_url = self.endpoints.core_ws_url
        self._states: dict[str, dict[str, Any]] = {}
        self._states_version: int = 0
        self._entities_json_cache: tuple[int, bytes] | None = None
        self._history_cache: dict[str, list[dict[str, Any]]] = {}
        self._callbacks: list[StateChangeCallback] = []
        self._bulk_callbacks: list[BulkSyncCallback] = []
        self._ws: Any = None
        self._msg_id = 0
        self._pending: dict[int, asyncio.Future[dict[str, Any]]] = {}
        self._watched_entities: frozenset[str] | None = None
        self._active_sub_id: int | None = None
        self._active_sub_entities: frozenset[str] | None = None
        self._running = False
        self._task: asyncio.Task[None] | None = None
        self._connected = asyncio.Event()
        self._cached_host_lan_ip: str = ""

    @property
    def is_connected(self) -> bool:
        return self._connected.is_set()

    def _auth_headers(self) -> dict[str, str]:
        if not self.token:
            token_name = "HA_TOKEN" if self.auth_mode == "lan_override" else "SUPERVISOR_TOKEN"
            raise SupervisorError(f"{token_name} is not configured")
        return {
            "Authorization": f"Bearer {self.token}",
            "Content-Type": "application/json",
        }

    def add_state_callback(self, callback: StateChangeCallback) -> None:
        self._callbacks.append(callback)

    def add_bulk_sync_callback(self, callback: BulkSyncCallback) -> None:
        self._bulk_callbacks.append(callback)

    @property
    def entity_count(self) -> int:
        return len(self._states)

    def set_states_bulk(self, states_list: list[dict[str, Any]]) -> None:
        """Replace in-memory state mirror from a Core get_states payload."""
        new_map: dict[str, dict[str, Any]] = {}
        for item in states_list:
            if isinstance(item, dict) and "entity_id" in item:
                new_map[item["entity_id"]] = item
        self._states = new_map
        self._states_version += 1
        self._entities_json_cache = None

    def apply_state_changed(self, entity_id: str, new_state: dict[str, Any] | None) -> None:
        if new_state is None:
            self._states.pop(entity_id, None)
        else:
            self._states[entity_id] = new_state
        self._states_version += 1
        self._entities_json_cache = None

    def get_entity(self, entity_id: str) -> dict[str, Any] | None:
        item = self._states.get(entity_id)
        return copy.deepcopy(item) if item is not None else None

    def get_state(self, entity_id: str, default: str | None = None) -> str | None:
        item = self._states.get(entity_id)
        if item is None:
            return default
        val = item.get("state")
        return str(val) if val is not None else default

    def get_attr(self, entity_id: str, attr: str, default: Any = None) -> Any:
        item = self._states.get(entity_id)
        if item is None:
            return default
        attrs = item.get("attributes") or {}
        return copy.deepcopy(attrs.get(attr, default))

    def list_entities(self) -> list[dict[str, Any]]:
        return [copy.deepcopy(v) for v in self._states.values()]

    def entities_json_bytes(self) -> bytes:
        """Serialize {"entities": [...]} directly without deepcopy or jsonable_encoder overhead."""
        cached = self._entities_json_cache
        if cached is not None and cached[0] == self._states_version:
            return cached[1]
        payload = json.dumps(
            {"entities": list(self._states.values())},
            separators=(",", ":"),
            default=str,
        ).encode("utf-8")
        self._entities_json_cache = (self._states_version, payload)
        return payload

    def entities_subset_json_bytes(self, entity_ids: Iterable[str]) -> bytes:
        """Serialize only requested entity_ids into {"entities": [...]} without deepcopy."""
        subset: list[dict[str, Any]] = []
        seen: set[str] = set()
        for raw_id in entity_ids:
            eid = str(raw_id).strip()
            if not eid or eid in seen:
                continue
            seen.add(eid)
            item = self._states.get(eid)
            if item is not None:
                subset.append(item)
        return json.dumps(
            {"entities": subset},
            separators=(",", ":"),
            default=str,
        ).encode("utf-8")

    def configure_watched_entities(self, entity_ids: Iterable[str] | None) -> None:
        """Set watched HA entity_ids synchronously (used before WS connects)."""
        if entity_ids is None:
            self._watched_entities = None
        else:
            self._watched_entities = frozenset(
                eid.strip() for eid in entity_ids if isinstance(eid, str) and "." in eid.strip()
            )

    async def set_watched_entities(self, entity_ids: Iterable[str] | None) -> None:
        """Update watched HA entity_ids and refresh live subscribe_entities if connected."""
        self.configure_watched_entities(entity_ids)
        if self._ws is None or not self.is_connected:
            return
        if self._watched_entities == self._active_sub_entities:
            return
        try:
            await self._sync_entity_subscription()
        except Exception as exc:
            logger.warning("Failed updating HA entity subscription: %s", exc)

    def set_history_cache(self, entity_id: str, entries: list[dict[str, Any]]) -> None:
        self._history_cache[entity_id] = copy.deepcopy(entries)

    def get_cached_history(self, entity_id: str) -> list[dict[str, Any]]:
        return copy.deepcopy(self._history_cache.get(entity_id, []))

    async def fetch_mqtt_credentials(self) -> MqttCredentials:
        """Return MQTT credentials from UI/env overrides or Supervisor /services/mqtt."""
        env_creds = resolve_mqtt_credentials_from_env(self._ui_settings)
        if env_creds is not None:
            return env_creds
        if self.auth_mode == "lan_override":
            raise SupervisorError("MQTT_HOST must be set when running in direct LAN HA mode")

        async with httpx.AsyncClient(timeout=10.0) as client:
            resp = await client.get(
                f"{self.supervisor_url}/services/mqtt",
                headers=self._auth_headers(),
            )
            resp.raise_for_status()
            body = resp.json()

        data = body.get("data", body) if isinstance(body, dict) else {}
        if not isinstance(data, dict) or "host" not in data:
            raise SupervisorError(f"Unexpected /services/mqtt payload: {body!r}")

        return MqttCredentials(
            host=str(data["host"]),
            port=int(data.get("port", 1883)),
            username=str(data.get("username") or ""),
            password=str(data.get("password") or ""),
            ssl=bool(data.get("ssl", False)),
        )

    async def fetch_host_lan_ip(self) -> str:
        """Detect the Home Assistant host's primary LAN IPv4 address via Supervisor /network/info."""
        if self._cached_host_lan_ip:
            return self._cached_host_lan_ip

        if self.auth_mode == "lan_override":
            host = (urlparse(self.ha_base_url).hostname or "").strip()
            if host and host not in {"localhost", "127.0.0.1", "::1"}:
                self._cached_host_lan_ip = host
            return self._cached_host_lan_ip

        if not self.token:
            return ""

        try:
            async with httpx.AsyncClient(timeout=5.0) as client:
                resp = await client.get(
                    f"{self.supervisor_url}/network/info",
                    headers=self._auth_headers(),
                )
                resp.raise_for_status()
                body = resp.json()
        except Exception as exc:
            logger.debug("Supervisor /network/info lookup skipped: %s", exc)
            return ""

        data = body.get("data", body) if isinstance(body, dict) else {}
        interfaces = data.get("interfaces", []) if isinstance(data, dict) else []
        if not isinstance(interfaces, list):
            return ""

        def _extract_lan_ipv4(iface: dict[str, Any]) -> str:
            ipv4 = iface.get("ipv4") or {}
            addrs = ipv4.get("address") or []
            if not isinstance(addrs, list):
                return ""
            for raw in addrs:
                ip = str(raw).split("/", 1)[0].strip()
                if not ip or ip.startswith("127.") or ip.startswith("169.254.") or ip.startswith("172.30."):
                    continue
                return ip
            return ""

        # Pass 1: primary + connected interface
        for iface in interfaces:
            if isinstance(iface, dict) and iface.get("primary") and iface.get("connected", True):
                ip = _extract_lan_ipv4(iface)
                if ip:
                    self._cached_host_lan_ip = ip
                    return ip
        # Pass 2: any connected interface
        for iface in interfaces:
            if isinstance(iface, dict) and iface.get("connected", True):
                ip = _extract_lan_ipv4(iface)
                if ip:
                    self._cached_host_lan_ip = ip
                    return ip
        return ""

    async def fetch_history(self, entity_id: str, hours: float = 24.0) -> list[dict[str, Any]]:
        """Fetch entity history from HA Core REST API and update RAM cache."""
        if not self.ha_api_url:
            raise SupervisorError("HA REST API URL is not configured")
        start_dt = datetime.now(timezone.utc) - timedelta(hours=hours)
        start_iso = start_dt.isoformat()
        url = f"{self.ha_api_url}/history/period/{start_iso}"
        async with httpx.AsyncClient(timeout=15.0) as client:
            resp = await client.get(
                url,
                headers=self._auth_headers(),
                params={"filter_entity_id": entity_id, "minimal_response": "1"},
            )
            resp.raise_for_status()
            payload = resp.json()

        records: list[dict[str, Any]] = []
        if isinstance(payload, list) and payload and isinstance(payload[0], list):
            records = payload[0]
        self._history_cache[entity_id] = records
        return copy.deepcopy(records)

    async def call_service(
        self,
        service_name: str,
        target: dict[str, Any] | None = None,
        data: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        """Execute a Home Assistant service call via Core WS (or REST fallback)."""
        if "." not in service_name:
            raise ValueError(f"Invalid Home Assistant service name: {service_name!r}")
        domain, service = service_name.split(".", 1)

        if self._ws is not None and self.is_connected:
            msg: dict[str, Any] = {
                "type": "call_service",
                "domain": domain,
                "service": service,
            }
            if target:
                msg["target"] = target
            if data:
                msg["service_data"] = data
            return await self._send_command(msg)

        payload: dict[str, Any] = dict(data or {})
        if target:
            payload.update(target)
        async with httpx.AsyncClient(timeout=10.0) as client:
            resp = await client.post(
                f"{self.ha_api_url}/services/{domain}/{service}",
                headers=self._auth_headers(),
                json=payload,
            )
            resp.raise_for_status()
            return {"success": True, "result": resp.json()}

    def _next_id(self) -> int:
        self._msg_id += 1
        return self._msg_id

    async def _send_command(self, payload: dict[str, Any], timeout: float = 10.0) -> dict[str, Any]:
        if self._ws is None:
            raise SupervisorError("Supervisor Core WebSocket is not connected")
        msg_id = self._next_id()
        envelope = {"id": msg_id, **payload}
        loop = asyncio.get_running_loop()
        fut: asyncio.Future[dict[str, Any]] = loop.create_future()
        self._pending[msg_id] = fut
        try:
            await self._ws.send(json.dumps(envelope))
            return await asyncio.wait_for(fut, timeout=timeout)
        finally:
            self._pending.pop(msg_id, None)

    async def _unsubscribe_active(self) -> None:
        sub_id = self._active_sub_id
        self._active_sub_id = None
        self._active_sub_entities = None
        if sub_id is not None and self._ws is not None:
            try:
                await self._send_command(
                    {"type": "unsubscribe_events", "subscription": sub_id},
                    timeout=5.0,
                )
            except Exception as exc:
                logger.debug("Ignoring unsubscribe_events error for sub %d: %s", sub_id, exc)

    async def _sync_entity_subscription(self) -> None:
        """Subscribe to only watched entities via HA subscribe_entities (with fallback)."""
        await self._unsubscribe_active()

        # Standalone mode (no watched list configured): preserve legacy subscribe_events behavior.
        if self._watched_entities is None:
            sub_id = self._next_id()
            envelope = {"id": sub_id, "type": "subscribe_events", "event_type": "state_changed"}
            loop = asyncio.get_running_loop()
            fut: asyncio.Future[dict[str, Any]] = loop.create_future()
            self._pending[sub_id] = fut
            try:
                await self._ws.send(json.dumps(envelope))
                sub_res = await asyncio.wait_for(fut, timeout=10.0)
            finally:
                self._pending.pop(sub_id, None)
            if not sub_res.get("success"):
                raise SupervisorError(f"subscribe_events failed: {sub_res!r}")
            self._active_sub_id = sub_id
            self._active_sub_entities = None
            return

        entity_list = sorted(self._watched_entities)
        if not entity_list:
            self._active_sub_entities = frozenset()
            logger.info("No HA entities referenced by devices; skipping live entity subscription")
            return

        sub_id = self._next_id()
        envelope = {"id": sub_id, "type": "subscribe_entities", "entity_ids": entity_list}
        loop = asyncio.get_running_loop()
        fut = loop.create_future()
        self._pending[sub_id] = fut
        try:
            await self._ws.send(json.dumps(envelope))
            sub_res = await asyncio.wait_for(fut, timeout=10.0)
        finally:
            self._pending.pop(sub_id, None)

        if sub_res.get("success"):
            self._active_sub_id = sub_id
            self._active_sub_entities = self._watched_entities
            logger.info(
                "Subscribed to %d watched HA entities via subscribe_entities",
                len(entity_list),
            )
            return

        # Graceful fallback for older HA servers without subscribe_entities.
        logger.warning(
            "HA subscribe_entities unavailable (%r); falling back to subscribe_events",
            sub_res,
        )
        fb_id = self._next_id()
        fb_env = {"id": fb_id, "type": "subscribe_events", "event_type": "state_changed"}
        fut2: asyncio.Future[dict[str, Any]] = loop.create_future()
        self._pending[fb_id] = fut2
        try:
            await self._ws.send(json.dumps(fb_env))
            fb_res = await asyncio.wait_for(fut2, timeout=10.0)
        finally:
            self._pending.pop(fb_id, None)
        if not fb_res.get("success"):
            raise SupervisorError(f"subscribe_events failed: {fb_res!r}")
        self._active_sub_id = fb_id
        self._active_sub_entities = self._watched_entities

    async def _handle_compressed_entities_event(self, event: dict[str, Any]) -> None:
        """Apply HA subscribe_entities compressed state event (a=add, c=change, r=remove)."""
        added = event.get("a")
        if isinstance(added, dict):
            for eid, comp in added.items():
                if not isinstance(comp, dict):
                    continue
                attrs = comp.get("a")
                new_state = {
                    "entity_id": eid,
                    "state": str(comp.get("s", "")),
                    "attributes": dict(attrs) if isinstance(attrs, dict) else {},
                }
                self.apply_state_changed(eid, new_state)
                await self._notify_callbacks(eid, new_state)

        changed = event.get("c")
        if isinstance(changed, dict):
            for eid, diff in changed.items():
                if not isinstance(diff, dict):
                    continue
                existing = self._states.get(eid)
                state_val = str(existing.get("state", "")) if isinstance(existing, dict) else ""
                attrs = (
                    dict(existing.get("attributes") or {})
                    if isinstance(existing, dict) and isinstance(existing.get("attributes"), dict)
                    else {}
                )
                plus = diff.get("+")
                if isinstance(plus, dict):
                    if "s" in plus:
                        state_val = str(plus["s"])
                    plus_attrs = plus.get("a")
                    if isinstance(plus_attrs, dict):
                        attrs.update(plus_attrs)
                minus = diff.get("-")
                if isinstance(minus, dict):
                    minus_attrs = minus.get("a")
                    if isinstance(minus_attrs, list):
                        for attr_key in minus_attrs:
                            attrs.pop(attr_key, None)
                new_state = {
                    "entity_id": eid,
                    "state": state_val,
                    "attributes": attrs,
                }
                self.apply_state_changed(eid, new_state)
                await self._notify_callbacks(eid, new_state)

        removed = event.get("r")
        if isinstance(removed, list):
            for eid in removed:
                if isinstance(eid, str) and eid:
                    self.apply_state_changed(eid, None)
                    await self._notify_callbacks(eid, None)

    async def _notify_callbacks(self, entity_id: str, new_state: dict[str, Any] | None) -> None:
        for cb in list(self._callbacks):
            try:
                res = cb(entity_id, new_state)
                if asyncio.iscoroutine(res):
                    await res
            except Exception:
                logger.exception("Error in Supervisor state callback for %s", entity_id)

    async def _notify_bulk_callbacks(self) -> None:
        for cb in list(self._bulk_callbacks):
            try:
                res = cb()
                if asyncio.iscoroutine(res):
                    await res
            except Exception:
                logger.exception("Error in Supervisor bulk sync callback")

    async def handle_ws_session(self, ws: Any) -> None:
        """Run a single authenticated ws://supervisor/core/websocket session."""
        self._ws = ws
        try:
            raw_hello = await ws.recv()
            hello = json.loads(raw_hello)
            if hello.get("type") != "auth_required":
                raise SupervisorError(f"Expected auth_required, got {hello!r}")

            if not self.token:
                raise SupervisorError("SUPERVISOR_TOKEN is empty")
            await ws.send(json.dumps({"type": "auth", "access_token": self.token}))

            raw_auth_resp = await ws.recv()
            auth_resp = json.loads(raw_auth_resp)
            if auth_resp.get("type") != "auth_ok":
                raise SupervisorError(f"Supervisor Core WS auth failed: {auth_resp!r}")

            # Read loop runs concurrently so _send_command futures resolve cleanly.
            reader_task = asyncio.create_task(self._read_loop(ws))
            try:
                states_res = await self._send_command({"type": "get_states"}, timeout=30.0)
                if states_res.get("success"):
                    self.set_states_bulk(states_res.get("result") or [])

                await self._sync_entity_subscription()

                self._connected.set()
                await self._notify_bulk_callbacks()
                await reader_task
            finally:
                if not reader_task.done():
                    reader_task.cancel()
                await asyncio.gather(reader_task, return_exceptions=True)
        finally:
            self._connected.clear()
            self._ws = None
            self._active_sub_id = None
            self._active_sub_entities = None
            for fut in self._pending.values():
                if not fut.done():
                    fut.set_exception(SupervisorError("Core WebSocket disconnected"))
            self._pending.clear()

    async def _read_loop(self, ws: Any) -> None:
        close_exc: BaseException | None = None
        try:
            async for raw in ws:
                msg = json.loads(raw)
                msg_type = msg.get("type")
                if msg_type == "result":
                    msg_id = msg.get("id")
                    fut = self._pending.get(msg_id)
                    if fut is not None and not fut.done():
                        fut.set_result(msg)
                elif msg_type == "event":
                    event = msg.get("event") or {}
                    if event.get("event_type") == "state_changed":
                        data = event.get("data") or {}
                        entity_id = data.get("entity_id")
                        new_state = data.get("new_state")
                        if entity_id:
                            self.apply_state_changed(entity_id, new_state)
                            await self._notify_callbacks(entity_id, new_state)
                    elif isinstance(event, dict) and ("a" in event or "c" in event or "r" in event):
                        await self._handle_compressed_entities_event(event)
        except Exception as exc:
            close_exc = exc
            raise
        finally:
            err_msg = (
                f"Core WebSocket disconnected ({type(close_exc).__name__}: {close_exc})"
                if close_exc is not None
                else "Core WebSocket disconnected"
            )
            for fut in self._pending.values():
                if not fut.done():
                    fut.set_exception(SupervisorError(err_msg))

    async def _ws_loop(self) -> None:
        backoff = 1.0
        while self._running:
            if not self.token or not self.core_ws_url:
                await asyncio.sleep(5.0)
                continue
            try:
                # HA Core get_states responses regularly exceed websockets' 1 MiB default.
                async with websockets.connect(self.core_ws_url, max_size=None) as ws:
                    backoff = 1.0
                    await self.handle_ws_session(ws)
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                logger.warning(
                    "Supervisor Core WS connection error (%s): %s",
                    type(exc).__name__,
                    exc,
                )
                await asyncio.sleep(backoff)
                backoff = min(backoff * 2.0, 30.0)

    def start(self) -> None:
        if self._running:
            return
        self._running = True
        self._task = asyncio.create_task(self._ws_loop(), name="supervisor-ws")

    async def stop(self) -> None:
        self._running = False
        if self._task is not None:
            self._task.cancel()
            await asyncio.gather(self._task, return_exceptions=True)
            self._task = None

    async def reconfigure(self, ui_settings: dict[str, Any] | None = None) -> None:
        """Apply updated UI HA overrides and restart the WebSocket state mirror if running."""
        was_running = self._running
        if was_running:
            await self.stop()
        self._ui_settings = copy.deepcopy(ui_settings) if ui_settings else {}
        tok, s_url, ws_url = self._explicit_args
        # If UI settings explicitly configure HA LAN mode, clear explicit demo fallback token/urls.
        if (
            self._ui_settings.get("ha_base_url")
            or self._ui_settings.get("ha_ws_url")
            or self._ui_settings.get("ha_token")
        ):
            tok, s_url, ws_url = None, None, None
        self.endpoints = resolve_ha_endpoint_config(
            token=tok,
            supervisor_url=s_url,
            core_ws_url=ws_url,
            ui_settings=self._ui_settings,
        )
        self.auth_mode = self.endpoints.mode
        self.token = self.endpoints.token
        self.supervisor_url = self.endpoints.supervisor_url
        self.ha_base_url = self.endpoints.ha_base_url
        self.ha_api_url = self.endpoints.ha_api_url
        self.core_ws_url = self.endpoints.core_ws_url
        self._states = {}
        self._states_version += 1
        self._entities_json_cache = None
        self._history_cache = {}
        if was_running:
            self.start()
