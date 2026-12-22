"""Dual-port FastAPI server for HomeButton Studio (:28099 Ingress, :28098 LAN WS/OTA + mDNS)."""

from __future__ import annotations

import asyncio
import hashlib
import json
import logging
import os
import socket
import time
from pathlib import Path
from typing import Any

import httpx
import uvicorn
from fastapi import FastAPI, HTTPException, Request, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, JSONResponse, Response
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field
from starlette.middleware.base import BaseHTTPMiddleware
from zeroconf import ServiceInfo
from zeroconf.asyncio import AsyncZeroconf

from .icons import (
    FORMAT_A8,
    FORMAT_RGB565,
    FORMAT_RGB565A8,
    IconManager,
    MediaCoverPipeline,
    resolve_entity_picture_url,
)
from .mqtt_discovery import MqttDiscoveryBridge, execute_button_action
from .runner import ScriptContext, ScriptExecutionError, UIRunner, run_restricted_script
from .schema import SCHEMA_VERSION, UI_CONFIG_JSON_SCHEMA
from .storage import (
    DeviceStore,
    collect_icon_ids,
    collect_referenced_entity_ids,
    compile_ui_config,
    compile_ui_patch_for_esp32,
    normalize_mac,
)
from .supervisor import SupervisorClient, resolve_mqtt_credentials_from_env

logger = logging.getLogger(__name__)

INGRESS_ALLOWED_IP = "172.30.32.2"
MDNS_SERVICE_TYPE = "_homebutton._tcp.local."


def _mask_token(token: Any) -> str:
    """Mask a ws_token for safe logging without exposing the raw secret."""
    if not isinstance(token, str) or not token:
        return "<empty>"
    if len(token) <= 4:
        return "***"
    return f"{token[:2]}***{token[-2:]} (len={len(token)})"


def _get_local_ip() -> str:
    """Best-effort LAN IP detection for mDNS service advertisement."""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.connect(("10.255.255.255", 1))
            return sock.getsockname()[0]
    except OSError:
        return "127.0.0.1"


def _extract_ws_request_host(websocket: WebSocket | None) -> str:
    """Extract the hostname/IP the device used to reach the :28098 WS server."""
    if websocket is None:
        return ""
    raw_host = (websocket.headers.get("host") or "").strip()
    if not raw_host:
        return ""
    if raw_host.startswith("["):
        end = raw_host.find("]")
        return raw_host[1:end].strip() if end != -1 else raw_host
    return raw_host.split(":", 1)[0].strip()


def _mqtt_welcome_dict_for_device(
    mqtt_creds: Any | None,
    websocket: WebSocket | None = None,
) -> dict[str, Any]:
    """Build server.welcome mqtt payload, rewriting Docker-internal broker hosts for LAN devices."""
    if mqtt_creds is None:
        return {}
    payload = mqtt_creds.to_welcome_dict()
    raw_host = str(payload.get("host") or "").strip()
    host_lower = raw_host.lower()
    is_internal = host_lower in {"core-mosquitto", "localhost", "127.0.0.1", "::1"} or (
        "." not in host_lower and (host_lower.startswith("core-") or host_lower.startswith("addon_"))
    )
    if is_internal:
        ws_host = _extract_ws_request_host(websocket)
        if ws_host and ws_host.lower() not in {"localhost", "127.0.0.1", "::1"}:
            logger.info(
                "Rewriting internal MQTT host %r -> %r for LAN device welcome",
                raw_host,
                ws_host,
            )
            payload["host"] = ws_host
    return payload


class MdnsAdvertiser:
    """Advertises _homebutton._tcp.local. on LAN port 28098."""

    def __init__(self, port: int = 28098) -> None:
        self.port = port
        self._aiozc: AsyncZeroconf | None = None
        self._info: ServiceInfo | None = None

    async def start(self) -> None:
        try:
            ip_str = _get_local_ip()
            hostname = socket.gethostname().split(".")[0] or "homebutton-studio"
            self._info = ServiceInfo(
                type_=MDNS_SERVICE_TYPE,
                name=f"{hostname}.{MDNS_SERVICE_TYPE}",
                addresses=[socket.inet_aton(ip_str)],
                port=self.port,
                properties={
                    b"version": SCHEMA_VERSION.encode("utf-8"),
                    b"ws_path": b"/ws",
                },
                server=f"{hostname}.local.",
            )
            self._aiozc = AsyncZeroconf()
            await self._aiozc.async_register_service(self._info)
            logger.info("mDNS advertised %s at %s:%d", MDNS_SERVICE_TYPE, ip_str, self.port)
        except Exception as exc:
            logger.warning("mDNS advertisement unavailable: %s", exc)
            self._aiozc = None
            self._info = None

    async def stop(self) -> None:
        if self._aiozc is not None and self._info is not None:
            try:
                await self._aiozc.async_unregister_service(self._info)
                await self._aiozc.async_close()
            except Exception as exc:
                logger.debug("Error stopping mDNS advertiser: %s", exc)
        self._aiozc = None
        self._info = None


class HomeButtonRuntime:
    """Shared runtime state across :28099 Ingress and :28098 Device WebSocket servers."""

    def __init__(
        self,
        data_dir: str | Path | None = None,
        supervisor: SupervisorClient | None = None,
        firmware_dir: str | Path | None = None,
        frontend_dist_dir: str | Path | None = None,
    ) -> None:
        self.store = DeviceStore(data_dir=data_dir)
        saved_settings = self.store.get_settings()
        self.supervisor = supervisor or SupervisorClient(ui_settings=saved_settings)
        self.icons = IconManager(self.store.icon_cache_dir)
        self.media_covers = MediaCoverPipeline(self.icons, self.supervisor)
        self.runner = UIRunner(self.supervisor)
        self.connected_devices: dict[str, WebSocket] = {}
        self.device_cached_icons: dict[str, set[str]] = {}
        self.pending_devices: dict[str, dict[str, Any]] = {}
        self._recent_btn_events: dict[tuple[str, int], float] = {}
        raw_debounce = os.environ.get("HOMEBUTTON_PATCH_DEBOUNCE_MS", "200")
        try:
            self.patch_debounce_s = max(0.0, float(raw_debounce) / 1000.0)
        except ValueError:
            self.patch_debounce_s = 0.2
        self._pending_patch_entities: dict[str, set[str]] = {}
        self._pending_patch_tasks: dict[str, asyncio.Task[None]] = {}
        self.mqtt = MqttDiscoveryBridge(
            store=self.store,
            supervisor=self.supervisor,
            dispatch_ws=self.send_to_device,
            on_page_change=self._on_device_page_change,
            on_button_event=self.handle_button_event,
        )
        self.mqtt._ui_settings = saved_settings
        base_dir = Path(__file__).resolve().parent.parent
        self.firmware_dir = Path(firmware_dir or (base_dir / "firmware"))
        self.frontend_dist_dir = Path(frontend_dist_dir or (base_dir / "frontend" / "dist"))
        self._sync_watched_entities_config()
        self.supervisor.add_state_callback(self._on_ha_state_change)
        self.supervisor.add_bulk_sync_callback(self._on_ha_bulk_sync)

    def _collect_all_watched_entities(self) -> set[str]:
        watched: set[str] = set()
        for dev in self.store._devices.values():
            watched.update(collect_referenced_entity_ids(dev))
        for deps in self.runner._device_deps.values():
            watched.update(deps)
        return watched

    def _sync_watched_entities_config(self) -> set[str]:
        watched = self._collect_all_watched_entities()
        self.supervisor.configure_watched_entities(watched)
        return watched

    async def refresh_watched_entities(self) -> set[str]:
        watched = self._collect_all_watched_entities()
        await self.supervisor.set_watched_entities(watched)
        return watched

    def cancel_pending_patches(self, mac: str | None = None) -> None:
        """Cancel queued debounced ui.patch flush task(s) for one device or all devices."""
        targets = [mac] if mac is not None else list(self._pending_patch_tasks.keys())
        for target_mac in targets:
            self._pending_patch_entities.pop(target_mac, None)
            task = self._pending_patch_tasks.pop(target_mac, None)
            if task is not None and not task.done():
                task.cancel()

    def _prune_pending_devices(self, ttl_sec: float = 600.0) -> None:
        cutoff = time.time() - ttl_sec
        stale = [k for k, v in self.pending_devices.items() if float(v.get("last_seen", 0.0)) < cutoff]
        for k in stale:
            del self.pending_devices[k]

    def record_pending_device(
        self,
        mac: str,
        ws_token: str,
        reason: str,
        client_ip: str = "",
        board: str | None = None,
        firmware_version: str | None = None,
        bar_count: int | None = None,
        mcp_addrs: list[int] | None = None,
    ) -> dict[str, Any]:
        norm = normalize_mac(mac)
        self._prune_pending_devices()
        if norm not in self.pending_devices and len(self.pending_devices) >= 20:
            oldest = min(self.pending_devices.items(), key=lambda item: float(item[1].get("last_seen", 0.0)))[0]
            del self.pending_devices[oldest]
        now = time.time()
        entry: dict[str, Any] = {
            "mac": norm,
            "reason": reason,
            "client_ip": client_ip,
            "board": str(board) if board in ("v1", "v2") else "v2",
            "firmware_version": str(firmware_version) if firmware_version else "0.0.0",
            "bar_count": int(bar_count) if isinstance(bar_count, int) and 1 <= bar_count <= 3 else 2,
            "mcp_addrs": list(mcp_addrs) if isinstance(mcp_addrs, list) else [],
            "last_seen": now,
            "_ws_token": ws_token,
        }
        self.pending_devices[norm] = entry
        return self._public_pending_entry(entry)

    @staticmethod
    def _public_pending_entry(entry: dict[str, Any]) -> dict[str, Any]:
        return {k: v for k, v in entry.items() if k != "_ws_token"}

    def list_pending_devices(self) -> list[dict[str, Any]]:
        self._prune_pending_devices()
        items = sorted(self.pending_devices.values(), key=lambda item: float(item.get("last_seen", 0.0)), reverse=True)
        return [self._public_pending_entry(item) for item in items]

    def pop_pending_device(self, mac: str) -> dict[str, Any] | None:
        norm = normalize_mac(mac)
        self._prune_pending_devices()
        return self.pending_devices.pop(norm, None)

    def dismiss_pending_device(self, mac: str) -> bool:
        norm = normalize_mac(mac)
        return self.pending_devices.pop(norm, None) is not None

    async def apply_runtime_settings(self) -> None:
        """Hot-reload HA/MQTT connections from saved settings and update connected devices."""
        settings = self.store.get_settings()
        self._sync_watched_entities_config()
        await self.supervisor.reconfigure(settings)
        await self.mqtt.reconfigure(settings)

        mqtt_creds = resolve_mqtt_credentials_from_env(settings) or self.mqtt.credentials
        if mqtt_creds is not None and self.connected_devices:
            for mac, ws in list(self.connected_devices.items()):
                welcome = {
                    "v": 1,
                    "type": "server.welcome",
                    "payload": {
                        "ts": int(time.time()),
                        "tz": os.environ.get("TZ", "UTC0"),
                        "mqtt": _mqtt_welcome_dict_for_device(mqtt_creds, ws),
                        "sync_required": False,
                        "missing_icons": [],
                    },
                }
                await self.send_to_device(mac, welcome)

    async def send_to_device(self, mac: str, message: dict[str, Any]) -> bool:
        try:
            norm = normalize_mac(mac)
        except ValueError:
            return False
        ws = self.connected_devices.get(norm)
        if ws is None:
            return False
        try:
            outbound = compile_ui_patch_for_esp32(message)
            await ws.send_text(json.dumps(outbound))
            return True
        except Exception:
            logger.warning("Failed sending message to device %s", norm)
            return False

    async def send_bytes_to_device(self, mac: str, data: bytes) -> bool:
        try:
            norm = normalize_mac(mac)
        except ValueError:
            return False
        ws = self.connected_devices.get(norm)
        if ws is None:
            return False
        try:
            await ws.send_bytes(data)
            return True
        except Exception:
            logger.warning("Failed sending binary frame to device %s", norm)
            return False

    async def push_media_covers_for_device(
        self,
        mac: str,
        device: dict[str, Any],
        *,
        entity_id_filter: str | None = None,
        force: bool = False,
    ) -> int:
        """Fetch/resize any active media_player album art and stream OBIC frames over :28098/ws."""
        norm = normalize_mac(mac)
        if norm not in self.connected_devices:
            return 0
        frames = await self.media_covers.collect_covers_for_device(
            norm,
            device,
            active_page_id=None,
            entity_id_filter=entity_id_filter,
            force=force,
        )
        sent = 0
        for frame in frames:
            if await self.send_bytes_to_device(norm, frame):
                sent += 1
        return sent

    async def _on_device_page_change(self, mac: str, page_id: str) -> None:
        device = self.store.get_device(mac)
        if device is None:
            return
        await self.push_media_covers_for_device(mac, device, force=False)

    async def handle_button_event(
        self,
        mac: str,
        slot: str,
        event_type: str,
        page_id: str | None,
        *,
        seq: int | None = None,
        source: str = "ws",
    ) -> bool:
        """Execute a button action once across WS and MQTT using (mac, seq) dedup."""
        try:
            norm = normalize_mac(mac)
        except ValueError:
            return False

        if seq is not None:
            now = time.monotonic()
            cutoff = now - 15.0
            stale = [k for k, ts in self._recent_btn_events.items() if ts < cutoff]
            for k in stale:
                del self._recent_btn_events[k]
            key = (norm, int(seq))
            if key in self._recent_btn_events:
                logger.debug(
                    "Skipping duplicate %s button event mac=%s slot=%s seq=%d",
                    source,
                    norm,
                    slot,
                    seq,
                )
                return False
            if len(self._recent_btn_events) >= 128:
                oldest = min(self._recent_btn_events.items(), key=lambda item: item[1])[0]
                del self._recent_btn_events[oldest]
            self._recent_btn_events[key] = now

        logger.info(
            "Executing button event via %s: mac=%s slot=%s event=%s page=%s",
            source.upper(),
            norm,
            slot,
            event_type,
            page_id or "<none>",
        )
        return await execute_button_action(
            self.store,
            self.supervisor,
            norm,
            slot,
            event_type,
            page_id,
        )

    async def push_full_sync(self, mac: str, device: dict[str, Any]) -> None:
        """Push missing icons, changed media covers, and ui.config to a connected device."""
        norm = normalize_mac(mac)
        self.cancel_pending_patches(norm)
        ws = self.connected_devices.get(norm)
        if ws is None:
            logger.warning(
                "Skipping push_full_sync for %s: device not connected on WS (connected=%s)",
                norm,
                sorted(self.connected_devices.keys()),
            )
            return
        try:
            await ws.send_text(json.dumps({"v": 1, "type": "ui.sync_start"}))
        except Exception:
            logger.warning("Failed sending ui.sync_start to %s", norm)
            return
        cached_icons = self.device_cached_icons.setdefault(norm, set())
        missing_icons = [aid for aid in collect_icon_ids(device) if aid not in cached_icons]
        for asset_id in missing_icons:
            try:
                frame = self.icons.ensure_icon(asset_id)
                await ws.send_bytes(frame)
                cached_icons.add(asset_id)
            except Exception:
                logger.exception("Failed sending icon %s to %s", asset_id, norm)
        await self.push_media_covers_for_device(norm, device, force=False)
        resolved = self.runner.evaluate_device_initial(device)
        ui_cfg = compile_ui_config(resolved)
        self.runner.reset_device(norm)
        ui_cfg_text = json.dumps(ui_cfg)
        ui_cfg_bytes = len(ui_cfg_text.encode("utf-8"))
        await ws.send_text(ui_cfg_text)
        logger.info(
            "push_full_sync sent ui.config to %s (%d bytes, %d missing icon(s))",
            norm,
            ui_cfg_bytes,
            len(missing_icons),
        )

    async def _flush_device_updates(self, mac: str, entity_ids: set[str]) -> None:
        if mac not in self.connected_devices or not entity_ids:
            return
        device = self.store.get_device_readonly(mac)
        if device is None:
            return
        for eid in entity_ids:
            await self.push_media_covers_for_device(mac, device, entity_id_filter=eid)
        patches = self.runner.evaluate_device(device, changed_entity_ids=entity_ids)
        for patch in patches:
            await self.send_to_device(mac, patch)

    async def _debounced_flush(self, mac: str) -> None:
        current_task = asyncio.current_task()
        try:
            await asyncio.sleep(self.patch_debounce_s)
            while True:
                entity_ids = self._pending_patch_entities.pop(mac, None)
                if not entity_ids:
                    break
                await self._flush_device_updates(mac, entity_ids)
                if not self._pending_patch_entities.get(mac):
                    break
                await asyncio.sleep(self.patch_debounce_s)
        except asyncio.CancelledError:
            raise
        except Exception:
            logger.exception("Error flushing debounced ui.patch updates for %s", mac)
        finally:
            if self._pending_patch_tasks.get(mac) is current_task:
                self._pending_patch_tasks.pop(mac, None)

    async def _on_ha_state_change(
        self,
        entity_id: str,
        new_state: dict[str, Any] | None,
    ) -> None:
        for mac in list(self.connected_devices.keys()):
            if not self.runner.tracks_entity(mac, entity_id):
                continue
            if self.patch_debounce_s <= 0:
                await self._flush_device_updates(mac, {entity_id})
                continue
            pending = self._pending_patch_entities.setdefault(mac, set())
            pending.add(entity_id)
            existing_task = self._pending_patch_tasks.get(mac)
            if existing_task is None or existing_task.done():
                self._pending_patch_tasks[mac] = asyncio.create_task(
                    self._debounced_flush(mac),
                    name=f"patch-flush-{mac}",
                )

    async def _on_ha_bulk_sync(self) -> None:
        """Push full current HA state to already-connected devices after get_states completes."""
        for mac in list(self.connected_devices.keys()):
            self.cancel_pending_patches(mac)
            device = self.store.get_device_readonly(mac)
            if device is None:
                continue
            self.runner.reset_device(mac)
            await self.push_media_covers_for_device(mac, device, force=True)
            patches = self.runner.evaluate_device(device)
            for patch in patches:
                await self.send_to_device(mac, patch)
            if patches:
                logger.info(
                    "Sent %d ui.patch update(s) to %s after HA bulk sync",
                    len(patches),
                    mac,
                )


class IngressIPMiddleware(BaseHTTPMiddleware):
    """Restrict port 28099 Ingress traffic exclusively to Supervisor proxy (172.30.32.2)."""

    def __init__(self, app: Any, allowed_ips: set[str] | None = None) -> None:
        super().__init__(app)
        env_ips = os.environ.get("HOMEBUTTON_INGRESS_ALLOWED_IPS")
        if allowed_ips is not None:
            self.allowed_ips = allowed_ips
        elif env_ips:
            self.allowed_ips = {ip.strip() for ip in env_ips.split(",") if ip.strip()}
        else:
            self.allowed_ips = {INGRESS_ALLOWED_IP}

    async def dispatch(self, request: Request, call_next: Any) -> Any:
        if os.environ.get("HOMEBUTTON_INGRESS_ALLOW_ALL") == "1":
            return await call_next(request)
        client_host = request.client.host if request.client else ""
        if client_host not in self.allowed_ips:
            return JSONResponse(
                status_code=403,
                content={
                    "detail": f"Ingress access restricted to Supervisor proxy ({INGRESS_ALLOWED_IP})"
                },
            )
        return await call_next(request)


class DeviceCreateRequest(BaseModel):
    mac: str
    name: str | None = None
    ws_token: str | None = None
    board: str = "v2"
    bar_count: int = Field(default=2, ge=1, le=3)


class DeviceAdoptRequest(BaseModel):
    mac: str
    name: str | None = None
    board: str | None = None
    bar_count: int | None = Field(default=None, ge=1, le=3)


class DeviceRenameRequest(BaseModel):
    name: str = Field(..., min_length=1, max_length=64)


class DeviceConfigUpdateRequest(BaseModel):
    name: str | None = None
    global_cfg: dict[str, Any] | None = Field(default=None, alias="global")
    pages: list[dict[str, Any]] | None = None

    model_config = {"populate_by_name": True}


class IconSvgUploadRequest(BaseModel):
    svg: str
    width: int = Field(default=48, ge=1, le=320)
    height: int = Field(default=48, ge=1, le=240)
    format: str = Field(default="A8")
    tint_color: str | None = None


class ScriptPreviewRequest(BaseModel):
    script: str
    timeout_ms: int = Field(default=500, ge=10, le=2000)


class TemplatePreviewRequest(BaseModel):
    templates: list[str] = Field(default_factory=list, max_length=100)


class OtaTriggerRequest(BaseModel):
    version: str
    url: str
    sha256: str


class SettingsUpdateRequest(BaseModel):
    ha_base_url: str | None = None
    ha_ws_url: str | None = None
    ha_token: str | None = None
    clear_ha_token: bool = False
    mqtt_host: str | None = None
    mqtt_port: int | None = Field(default=None, ge=1, le=65535)
    mqtt_user: str | None = None
    mqtt_pass: str | None = None
    clear_mqtt_pass: bool = False


def _serve_firmware_file(firmware_dir: Path, filename: str) -> FileResponse:
    fw_root = firmware_dir.resolve()
    target = (fw_root / filename).resolve()
    if target.parent != fw_root or not target.is_file():
        raise HTTPException(status_code=404, detail="Firmware file not found")
    media_type = "application/json" if target.suffix == ".json" else "application/octet-stream"
    return FileResponse(path=target, media_type=media_type, filename=target.name)


def create_ingress_app(
    runtime: HomeButtonRuntime,
    allowed_ips: set[str] | None = None,
) -> FastAPI:
    """Create the :28099 Ingress UI & REST API FastAPI application."""
    app = FastAPI(title="HomeButton Studio Ingress", version=SCHEMA_VERSION)
    app.add_middleware(IngressIPMiddleware, allowed_ips=allowed_ips)

    @app.get("/api/schema")
    async def get_schema() -> dict[str, Any]:
        return UI_CONFIG_JSON_SCHEMA

    @app.get("/api/health")
    async def health() -> dict[str, Any]:
        return {
            "status": "ok",
            "service": "HomeButton Studio",
            "supervisor_connected": runtime.supervisor.is_connected,
            "mqtt_connected": runtime.mqtt.is_connected,
            "connected_devices": sorted(runtime.connected_devices.keys()),
            "frontend_built": (runtime.frontend_dist_dir / "index.html").is_file(),
        }

    @app.get("/api/settings")
    async def get_settings() -> dict[str, Any]:
        pub = runtime.store.get_public_settings()
        mqtt_creds = runtime.mqtt.credentials or resolve_mqtt_credentials_from_env(
            runtime.store.get_settings()
        )
        host_lan_ip = ""
        fetch_lan_ip = getattr(runtime.supervisor, "fetch_host_lan_ip", None)
        if callable(fetch_lan_ip):
            host_lan_ip = await fetch_lan_ip()
        if not host_lan_ip:
            local_ip = _get_local_ip()
            if local_ip and not local_ip.startswith(("127.", "172.30.")):
                host_lan_ip = local_ip
        return {
            **pub,
            "host_lan_ip": host_lan_ip,
            "effective_auth_mode": getattr(runtime.supervisor, "auth_mode", "supervisor_tcp"),
            "effective_ha_url": getattr(runtime.supervisor, "ha_base_url", ""),
            "effective_ha_ws_url": getattr(runtime.supervisor, "core_ws_url", ""),
            "effective_mqtt_host": mqtt_creds.host if mqtt_creds else "",
            "effective_mqtt_port": mqtt_creds.port if mqtt_creds else 1883,
            "supervisor_connected": runtime.supervisor.is_connected,
            "mqtt_connected": runtime.mqtt.is_connected,
            "entity_count": runtime.supervisor.entity_count,
        }

    @app.put("/api/settings")
    async def update_settings(body: SettingsUpdateRequest) -> dict[str, Any]:
        try:
            runtime.store.update_settings(
                ha_base_url=body.ha_base_url,
                ha_ws_url=body.ha_ws_url,
                ha_token=body.ha_token,
                clear_ha_token=body.clear_ha_token,
                mqtt_host=body.mqtt_host,
                mqtt_port=body.mqtt_port,
                mqtt_user=body.mqtt_user,
                mqtt_pass=body.mqtt_pass,
                clear_mqtt_pass=body.clear_mqtt_pass,
            )
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        await runtime.apply_runtime_settings()
        return await get_settings()

    @app.get("/api/devices")
    async def list_devices() -> dict[str, Any]:
        return {"devices": runtime.store.list_devices()}

    @app.post("/api/devices", status_code=201)
    async def create_device(body: DeviceCreateRequest) -> dict[str, Any]:
        try:
            device = runtime.store.upsert_device(
                mac=body.mac,
                name=body.name,
                ws_token=body.ws_token,
                board=body.board,
                bar_count=body.bar_count,
                bump_rev=False,
            )
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        await runtime.mqtt.publish_device_discovery(device)
        await runtime.refresh_watched_entities()
        return {"device": device}

    @app.get("/api/devices/pending")
    async def list_pending_devices() -> dict[str, Any]:
        return {"pending": runtime.list_pending_devices()}

    @app.post("/api/devices/adopt")
    async def adopt_pending_device(body: DeviceAdoptRequest) -> dict[str, Any]:
        try:
            pending = runtime.pop_pending_device(body.mac)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        if pending is None:
            raise HTTPException(status_code=404, detail="Pending device not found or expired")
        board = body.board if body.board in ("v1", "v2") else pending.get("board", "v2")
        bar_count = body.bar_count if body.bar_count is not None else int(pending.get("bar_count", 2))
        device = runtime.store.upsert_device(
            mac=pending["mac"],
            name=body.name.strip() if body.name and body.name.strip() else None,
            ws_token=str(pending["_ws_token"]),
            board=board,
            bar_count=bar_count,
            bump_rev=False,
        )
        runtime.store.update_hello_metadata(
            pending["mac"],
            board=board,
            firmware_version=pending.get("firmware_version"),
            bar_count=bar_count,
            mcp_addrs=pending.get("mcp_addrs"),
        )
        device = runtime.store.get_device(pending["mac"]) or device
        await runtime.mqtt.publish_device_discovery(device)
        await runtime.refresh_watched_entities()
        return {"device": device}

    @app.delete("/api/devices/pending/{mac}")
    async def dismiss_pending_device(mac: str) -> dict[str, Any]:
        try:
            removed = runtime.dismiss_pending_device(mac)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        if not removed:
            raise HTTPException(status_code=404, detail="Pending device not found")
        return {"status": "ok", "mac": normalize_mac(mac)}

    @app.get("/api/devices/{mac}")
    async def get_device(mac: str) -> dict[str, Any]:
        try:
            device = runtime.store.get_device(mac)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        if device is None:
            raise HTTPException(status_code=404, detail="Device not found")
        return {"device": device}

    @app.patch("/api/devices/{mac}")
    async def rename_device(mac: str, body: DeviceRenameRequest) -> dict[str, Any]:
        clean_name = body.name.strip()
        if not clean_name:
            raise HTTPException(status_code=400, detail="Device name cannot be empty")
        try:
            existing = runtime.store.get_device(mac)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        if existing is None:
            raise HTTPException(status_code=404, detail="Device not found")
        updated = runtime.store.upsert_device(mac=mac, name=clean_name, bump_rev=False)
        await runtime.mqtt.publish_device_discovery(updated)
        return {"device": updated}

    @app.put("/api/devices/{mac}/config")
    async def update_device_config(mac: str, body: DeviceConfigUpdateRequest) -> dict[str, Any]:
        try:
            existing = runtime.store.get_device(mac)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        if existing is None:
            raise HTTPException(status_code=404, detail="Device not found")

        updated = runtime.store.upsert_device(
            mac=mac,
            name=body.name,
            global_cfg=body.global_cfg,
            pages=body.pages,
            bump_rev=True,
        )
        await runtime.refresh_watched_entities()
        await runtime.push_full_sync(mac, updated)
        await runtime.mqtt.publish_device_discovery(updated)
        return {"device": updated}

    @app.delete("/api/devices/{mac}")
    async def delete_device(mac: str) -> dict[str, Any]:
        try:
            norm = normalize_mac(mac)
            deleted = runtime.store.delete_device(norm)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        if not deleted:
            raise HTTPException(status_code=404, detail="Device not found")
        runtime.cancel_pending_patches(norm)
        runtime.pending_devices.pop(norm, None)
        runtime.runner.reset_device(norm)
        runtime.media_covers.clear_device(norm)
        runtime.device_cached_icons.pop(norm, None)
        await runtime.refresh_watched_entities()
        ws = runtime.connected_devices.pop(norm, None)
        if ws is not None:
            try:
                await ws.close(code=1008)
            except Exception:
                pass
        try:
            await runtime.mqtt.clear_device_discovery(norm)
        except Exception as exc:
            logger.warning("Failed clearing MQTT discovery for %s: %s", norm, exc)
        return {"deleted": True, "mac": norm}

    @app.get("/api/backup/export")
    async def export_backup(include_tokens: bool = True) -> dict[str, Any]:
        devices_map: dict[str, dict[str, Any]] = {}
        for dev in runtime.store.list_devices():
            item = dict(dev)
            if not include_tokens:
                item.pop("ws_token", None)
            devices_map[item["mac"]] = item
        return {
            "format": "homebutton_studio_backup",
            "schema_version": SCHEMA_VERSION,
            "exported_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "includes_tokens": include_tokens,
            "devices": devices_map,
        }

    @app.post("/api/backup/import")
    async def import_backup(payload: dict[str, Any]) -> dict[str, Any]:
        raw_devices = payload.get("devices")
        entries: list[tuple[str, dict[str, Any]]] = []

        if isinstance(raw_devices, dict):
            for key_mac, rec in raw_devices.items():
                if isinstance(rec, dict):
                    mac_val = str(rec.get("mac") or key_mac or "").strip()
                    entries.append((mac_val, rec))
        elif isinstance(raw_devices, list):
            for rec in raw_devices:
                if isinstance(rec, dict):
                    mac_val = str(rec.get("mac") or "").strip()
                    entries.append((mac_val, rec))
        elif isinstance(payload.get("device"), dict):
            rec = payload["device"]
            mac_val = str(rec.get("mac") or "").strip()
            entries.append((mac_val, rec))

        if not entries:
            raise HTTPException(
                status_code=400,
                detail="Backup JSON must contain a 'devices' object/list (or 'device' with 'mac')",
            )

        imported_macs: list[str] = []
        updated_records: list[dict[str, Any]] = []
        for raw_mac, rec in entries:
            try:
                norm_mac = normalize_mac(raw_mac)
            except ValueError as exc:
                raise HTTPException(status_code=400, detail=f"Invalid device MAC {raw_mac!r}: {exc}") from exc

            raw_global = rec.get("global")
            raw_pages = rec.get("pages")
            if raw_global is not None and not isinstance(raw_global, dict):
                raise HTTPException(status_code=400, detail=f"Invalid 'global' object for device {norm_mac}")
            if raw_pages is not None and not isinstance(raw_pages, list):
                raise HTTPException(status_code=400, detail=f"Invalid 'pages' array for device {norm_mac}")

            raw_token = rec.get("ws_token")
            token_val = str(raw_token).strip() if isinstance(raw_token, str) and raw_token.strip() else None
            raw_board = rec.get("board")
            board_val = str(raw_board) if raw_board in ("v1", "v2") else None
            raw_bars = rec.get("bar_count")
            bar_count_val = (
                int(raw_bars)
                if isinstance(raw_bars, int) and not isinstance(raw_bars, bool) and 1 <= raw_bars <= 3
                else None
            )
            raw_name = rec.get("name")
            name_val = str(raw_name).strip() if isinstance(raw_name, str) and raw_name.strip() else None

            updated = runtime.store.upsert_device(
                mac=norm_mac,
                name=name_val,
                ws_token=token_val,
                board=board_val,
                bar_count=bar_count_val,
                global_cfg=raw_global,
                pages=raw_pages,
                bump_rev=True,
            )
            imported_macs.append(norm_mac)
            updated_records.append(updated)

        await runtime.refresh_watched_entities()
        for updated in updated_records:
            await runtime.mqtt.publish_device_discovery(updated)
            await runtime.push_full_sync(updated["mac"], updated)

        return {
            "imported": imported_macs,
            "count": len(imported_macs),
            "devices": runtime.store.list_devices(),
        }

    @app.get("/api/entities")
    async def list_entities(ids: str | None = None) -> Response:
        if ids is not None:
            requested = [item.strip() for item in ids.split(",") if item.strip()]
            return Response(
                content=runtime.supervisor.entities_subset_json_bytes(requested),
                media_type="application/json",
            )
        return Response(
            content=runtime.supervisor.entities_json_bytes(),
            media_type="application/json",
        )

    @app.get("/api/media_cover/{entity_id}")
    async def proxy_media_cover(entity_id: str) -> Response:
        entity_picture = runtime.supervisor.get_attr(entity_id, "entity_picture")
        if not isinstance(entity_picture, str) or not entity_picture.strip():
            raise HTTPException(status_code=404, detail="No entity_picture available")
        url, needs_auth = resolve_entity_picture_url(
            entity_picture,
            supervisor_url=getattr(runtime.supervisor, "supervisor_url", "http://supervisor"),
            core_base_url=getattr(runtime.supervisor, "ha_base_url", None),
        )
        headers: dict[str, str] = {}
        token = getattr(runtime.supervisor, "token", "")
        if needs_auth and token:
            headers["Authorization"] = f"Bearer {token}"
        try:
            if runtime.media_covers.http_client is not None:
                resp = await runtime.media_covers.http_client.get(url, headers=headers)
                resp.raise_for_status()
            else:
                async with httpx.AsyncClient(follow_redirects=True, timeout=10.0) as client:
                    resp = await client.get(url, headers=headers)
                    resp.raise_for_status()
        except Exception as exc:
            raise HTTPException(status_code=502, detail=f"Failed fetching media cover: {exc}") from exc
        media_type = str(resp.headers.get("content-type") or "image/jpeg").split(";")[0].strip()
        return Response(
            content=resp.content,
            media_type=media_type,
            headers={"Cache-Control": "no-store"},
        )

    @app.post("/api/icons/{asset_id}")
    async def upload_icon(asset_id: str, body: IconSvgUploadRequest) -> dict[str, Any]:
        fmt_upper = body.format.upper()
        if fmt_upper == "A8":
            fmt = FORMAT_A8
        elif fmt_upper == "RGB565":
            fmt = FORMAT_RGB565
        elif fmt_upper == "RGB565A8":
            fmt = FORMAT_RGB565A8
        else:
            raise HTTPException(status_code=400, detail=f"Unsupported icon format: {body.format}")
        try:
            frame = runtime.icons.register_svg(
                asset_id=asset_id,
                svg_data=body.svg,
                width=body.width,
                height=body.height,
                fmt=fmt,
                tint_color=body.tint_color,
            )
        except Exception as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        for icon_set in runtime.device_cached_icons.values():
            icon_set.discard(asset_id)
        return {"asset_id": asset_id, "bytes": len(frame), "format": fmt_upper}

    @app.post("/api/scripts/preview")
    async def preview_script(body: ScriptPreviewRequest) -> dict[str, Any]:
        try:
            out = run_restricted_script(
                body.script,
                ScriptContext(runtime.supervisor),
                timeout_ms=body.timeout_ms,
            )
        except ScriptExecutionError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        return {"result": out}

    @app.post("/api/templates/preview")
    async def preview_templates(body: TemplatePreviewRequest) -> dict[str, Any]:
        results: dict[str, str] = {}
        errors: dict[str, str] = {}
        for raw_tpl in body.templates:
            if not isinstance(raw_tpl, str) or raw_tpl in results or raw_tpl in errors:
                continue
            if not raw_tpl.strip():
                results[raw_tpl] = ""
                continue
            try:
                results[raw_tpl] = runtime.runner.evaluator.evaluate_field(
                    {"mode": "template", "template": raw_tpl}
                )
            except Exception as exc:
                errors[raw_tpl] = f"{type(exc).__name__}: {exc}"
        return {"results": results, "errors": errors}

    @app.post("/api/devices/{mac}/ota")
    async def trigger_ota(mac: str, body: OtaTriggerRequest) -> dict[str, Any]:
        sent = await runtime.send_to_device(
            mac,
            {
                "v": 1,
                "type": "device.ota",
                "payload": {
                    "version": body.version,
                    "url": body.url,
                    "sha256": body.sha256,
                },
            },
        )
        if not sent:
            raise HTTPException(status_code=404, detail="Device not connected on LAN WebSocket")
        return {"dispatched": True}

    @app.post("/api/devices/{mac}/ota/bundled")
    async def trigger_bundled_ota(mac: str) -> dict[str, Any]:
        device = runtime.store.get_device(mac)
        if device is None:
            raise HTTPException(status_code=404, detail="Device not found")
        norm = normalize_mac(mac)
        ws = runtime.connected_devices.get(norm)
        if ws is None:
            raise HTTPException(status_code=404, detail="Device not connected on LAN WebSocket")

        board = "v1" if device.get("board") == "v1" else "v2"
        filename = f"{board}-homebutton.bin"
        fw_path = (runtime.firmware_dir / filename).resolve()
        if fw_path.parent != runtime.firmware_dir.resolve() or not fw_path.is_file():
            raise HTTPException(status_code=404, detail=f"Bundled OTA image {filename} not found")

        sha256_hex = hashlib.sha256(fw_path.read_bytes()).hexdigest()
        raw_host = (ws.headers.get("host") or "").strip()
        if raw_host:
            host_part = raw_host if ":" in raw_host else f"{raw_host}:28098"
        else:
            fetch_lan_ip = getattr(runtime.supervisor, "fetch_host_lan_ip", None)
            lan_ip = await fetch_lan_ip() if callable(fetch_lan_ip) else ""
            host_part = f"{lan_ip or _get_local_ip()}:28098"
        ota_url = f"http://{host_part}/firmware/{filename}"

        sent = await runtime.send_to_device(
            norm,
            {
                "v": 1,
                "type": "device.ota",
                "payload": {
                    "version": SCHEMA_VERSION,
                    "url": ota_url,
                    "sha256": sha256_hex,
                },
            },
        )
        if not sent:
            raise HTTPException(status_code=404, detail="Device disconnected before OTA dispatch")
        logger.info("Dispatched bundled OTA to %s (%s): %s sha256=%s", norm, board, ota_url, sha256_hex[:12])
        return {
            "dispatched": True,
            "board": board,
            "filename": filename,
            "url": ota_url,
            "sha256": sha256_hex,
        }

    @app.get("/firmware/{filename}")
    async def ingress_firmware(filename: str) -> FileResponse:
        return _serve_firmware_file(runtime.firmware_dir, filename)

    dist_dir = runtime.frontend_dist_dir
    index_html = dist_dir / "index.html"
    if dist_dir.is_dir() and index_html.is_file():
        app.mount("/", StaticFiles(directory=str(dist_dir), html=True), name="frontend")
    else:

        @app.get("/")
        async def frontend_placeholder() -> dict[str, Any]:
            return {
                "service": "HomeButton Studio",
                "status": "backend_ready",
                "frontend": "not_built",
                "message": "React frontend (frontend/dist) is not present yet.",
            }

    return app


def create_device_app(runtime: HomeButtonRuntime) -> FastAPI:
    """Create the :28098 LAN Device WebSocket and OTA HTTP application."""
    app = FastAPI(title="HomeButton Device Gateway", version=SCHEMA_VERSION)

    @app.websocket("/ws")
    async def device_ws(websocket: WebSocket) -> None:
        await websocket.accept()
        client_str = (
            f"{websocket.client.host}:{websocket.client.port}"
            if websocket.client is not None
            else "unknown"
        )
        logger.info("Accepted device WebSocket connection from %s", client_str)
        norm_mac: str | None = None
        try:
            raw_hello = await asyncio.wait_for(websocket.receive_text(), timeout=10.0)
            hello = json.loads(raw_hello)
            if not isinstance(hello, dict) or hello.get("type") != "device.hello":
                logger.warning(
                    "Rejected device.hello from %s: unexpected frame type=%r",
                    client_str,
                    hello.get("type") if isinstance(hello, dict) else type(hello).__name__,
                )
                await websocket.send_text(
                    json.dumps({"v": 1, "type": "error", "payload": {"code": "expected_device_hello"}})
                )
                await websocket.close(code=1008)
                return

            payload = hello.get("payload") if isinstance(hello.get("payload"), dict) else hello
            raw_mac = str(payload.get("mac", ""))
            token = payload.get("token")

            if not runtime.store.verify_ws_token(raw_mac, token):
                token_len = len(token) if isinstance(token, str) else 0
                try:
                    candidate_mac = normalize_mac(raw_mac)
                except ValueError:
                    logger.warning(
                        "Rejected device.hello from %s: invalid mac=%r (received_token_len=%d)",
                        client_str,
                        raw_mac,
                        token_len,
                    )
                else:
                    stored = runtime.store.get_device(candidate_mac)
                    reason = "unregistered" if stored is None else "token_mismatch"
                    if isinstance(token, str) and token.strip():
                        runtime.record_pending_device(
                            mac=candidate_mac,
                            ws_token=token,
                            reason=reason,
                            client_ip=websocket.client.host if websocket.client else "",
                            board=payload.get("board"),
                            firmware_version=payload.get("firmware_version") or payload.get("fw_version"),
                            bar_count=payload.get("bar_count"),
                            mcp_addrs=payload.get("mcp_addrs"),
                        )
                    if stored is None:
                        logger.warning(
                            "Rejected device.hello from %s: unknown mac=%s (received_token_len=%d, known_macs=%s)",
                            client_str,
                            candidate_mac,
                            token_len,
                            sorted(d["mac"] for d in runtime.store.list_devices()),
                        )
                    else:
                        expected_token = stored.get("ws_token")
                        expected_len = len(expected_token) if isinstance(expected_token, str) else 0
                        logger.warning(
                            "Rejected device.hello from %s: token mismatch for mac=%s (received_token_len=%d, expected_token_len=%d)",
                            client_str,
                            candidate_mac,
                            token_len,
                            expected_len,
                        )
                await websocket.send_text(
                    json.dumps({"v": 1, "type": "error", "payload": {"code": "unauthorized"}})
                )
                await websocket.close(code=1008)
                return

            norm_mac = normalize_mac(raw_mac)
            runtime.dismiss_pending_device(norm_mac)
            device = runtime.store.update_hello_metadata(
                norm_mac,
                board=payload.get("board"),
                firmware_version=payload.get("firmware_version") or payload.get("fw_version"),
                bar_count=payload.get("bar_count"),
                mcp_addrs=payload.get("mcp_addrs"),
            )
            if device is None:
                logger.warning(
                    "Rejected device.hello from %s: device %s not found in store",
                    client_str,
                    norm_mac,
                )
                await websocket.close(code=1008)
                return

            runtime.connected_devices[norm_mac] = websocket
            logger.info(
                "Registered device %s from %s (board=%s, fw=%s, bar_count=%s)",
                norm_mac,
                client_str,
                payload.get("board"),
                payload.get("firmware_version") or payload.get("fw_version"),
                payload.get("bar_count"),
            )

            device_rev = int(payload.get("config_rev", 0))
            target_rev = int(device.get("config_rev", 1))
            sync_required = device_rev != target_rev

            cached_icons = set(payload.get("cached_icons") or [])
            runtime.device_cached_icons[norm_mac] = set(cached_icons)
            needed_icons = collect_icon_ids(device)
            missing_icons = [icon_id for icon_id in needed_icons if icon_id not in cached_icons]
            logger.info(
                "Device %s hello sync: device_rev=%d target_rev=%d sync_required=%s missing_icons=%d (cached=%d needed=%d)",
                norm_mac,
                device_rev,
                target_rev,
                sync_required,
                len(missing_icons),
                len(cached_icons),
                len(needed_icons),
            )

            mqtt_creds = runtime.mqtt.credentials or resolve_mqtt_credentials_from_env(
                runtime.store.get_settings()
            )
            if (
                mqtt_creds is None
                and getattr(runtime.supervisor, "auth_mode", "supervisor_tcp") != "lan_override"
                and runtime.supervisor.token
            ):
                try:
                    mqtt_creds = await runtime.supervisor.fetch_mqtt_credentials()
                except Exception as exc:
                    logger.warning("Could not fetch MQTT creds during welcome: %s", exc)

            welcome = {
                "v": 1,
                "type": "server.welcome",
                "payload": {
                    "ts": int(time.time()),
                    "tz": os.environ.get("TZ", "UTC0"),
                    "mqtt": _mqtt_welcome_dict_for_device(mqtt_creds, websocket),
                    "sync_required": sync_required,
                    "missing_icons": missing_icons,
                },
            }
            await websocket.send_text(json.dumps(welcome))

            for asset_id in missing_icons:
                frame = runtime.icons.ensure_icon(asset_id)
                await websocket.send_bytes(frame)
                runtime.device_cached_icons.setdefault(norm_mac, set()).add(asset_id)

            logger.info("Starting push_media_covers_for_device for %s", norm_mac)
            covers_sent = await runtime.push_media_covers_for_device(norm_mac, device, force=True)
            logger.info("Finished push_media_covers_for_device for %s (sent=%d)", norm_mac, covers_sent)

            if sync_required:
                resolved = runtime.runner.evaluate_device_initial(device)
                ui_cfg = compile_ui_config(resolved)
                runtime.runner.reset_device(norm_mac)
                ui_cfg_text = json.dumps(ui_cfg)
                ui_cfg_bytes = len(ui_cfg_text.encode("utf-8"))
                await websocket.send_text(ui_cfg_text)
                logger.info(
                    "Sent ui.config to %s (rev=%d, %d bytes)",
                    norm_mac,
                    target_rev,
                    ui_cfg_bytes,
                )
            elif runtime.supervisor.is_connected or runtime.supervisor.entity_count:
                runtime.runner.reset_device(norm_mac)
                patches = runtime.runner.evaluate_device(device)
                for patch in patches:
                    await websocket.send_text(json.dumps(compile_ui_patch_for_esp32(patch)))
                if patches:
                    logger.info(
                        "Sent %d initial ui.patch update(s) to reconnected device %s",
                        len(patches),
                        norm_mac,
                    )

            # Handle incoming device messages (e.g. direct WS btn.event) until disconnect.
            while True:
                raw_msg = await websocket.receive_text()
                try:
                    msg = json.loads(raw_msg)
                except json.JSONDecodeError:
                    logger.debug("Ignoring non-JSON WS text frame from %s", norm_mac)
                    continue
                if not isinstance(msg, dict):
                    continue
                if msg.get("type") == "btn.event":
                    ev_payload = msg.get("payload") if isinstance(msg.get("payload"), dict) else msg
                    slot = str(ev_payload.get("slot") or "").strip()
                    event_type = str(ev_payload.get("event_type") or "").strip()
                    page_val = ev_payload.get("page")
                    page_str = str(page_val) if isinstance(page_val, str) and page_val else None
                    raw_seq = ev_payload.get("seq")
                    seq = (
                        int(raw_seq)
                        if isinstance(raw_seq, int) and not isinstance(raw_seq, bool)
                        else None
                    )
                    if slot and event_type:
                        await runtime.handle_button_event(
                            norm_mac,
                            slot,
                            event_type,
                            page_str,
                            seq=seq,
                            source="ws",
                        )
        except WebSocketDisconnect:
            logger.info("Device %s (%s) WebSocket disconnected", norm_mac or "unregistered", client_str)
        except asyncio.TimeoutError:
            logger.warning("Timed out waiting for device.hello from %s", client_str)
            await websocket.close(code=1008)
        except Exception:
            logger.exception(
                "Unhandled error in device WebSocket session for %s (%s)",
                norm_mac or "unregistered",
                client_str,
            )
            try:
                await websocket.close(code=1011)
            except Exception:
                pass
        finally:
            if norm_mac is not None and runtime.connected_devices.get(norm_mac) is websocket:
                runtime.cancel_pending_patches(norm_mac)
                del runtime.connected_devices[norm_mac]
                runtime.device_cached_icons.pop(norm_mac, None)
                runtime.media_covers.clear_device(norm_mac)

    @app.get("/firmware/{filename}")
    async def download_firmware(filename: str) -> FileResponse:
        return _serve_firmware_file(runtime.firmware_dir, filename)

    return app


async def serve_dual_port(
    runtime: HomeButtonRuntime | None = None,
    ingress_port: int = 28099,
    device_port: int = 28098,
) -> None:
    """Start Supervisor/MQTT/mDNS background services and both Uvicorn servers."""
    rt = runtime or HomeButtonRuntime()
    mdns = MdnsAdvertiser(port=device_port)

    ingress_app = create_ingress_app(rt)
    device_app = create_device_app(rt)

    ingress_server = uvicorn.Server(
        uvicorn.Config(ingress_app, host="0.0.0.0", port=ingress_port, log_level="info")
    )
    device_server = uvicorn.Server(
        uvicorn.Config(device_app, host="0.0.0.0", port=device_port, log_level="info")
    )

    rt.supervisor.start()
    rt.mqtt.start()
    await mdns.start()

    mqtt_override = resolve_mqtt_credentials_from_env(rt.store.get_settings())
    ha_mode = getattr(rt.supervisor, "auth_mode", "supervisor_tcp")
    ha_target = getattr(rt.supervisor, "core_ws_url", "") or getattr(rt.supervisor, "ha_base_url", "")
    logger.info(
        "Startup config: config_dir=%s icon_cache=%s ha_target=%s auth_mode=%s token_set=%s mqtt=%s",
        rt.store.data_dir,
        rt.store.icon_cache_dir,
        ha_target or "<unset>",
        ha_mode,
        bool(rt.supervisor.token),
        (
            f"{mqtt_override.host}:{mqtt_override.port} (MQTT_HOST override)"
            if mqtt_override is not None
            else "Supervisor /services/mqtt"
        ),
    )
    if ha_mode == "supervisor_tcp":
        logger.info(
            "Using legacy SUPERVISOR_TOKEN TCP fallback (HTTP=httpx, WS=websockets); set HA_BASE_URL/HA_TOKEN for LAN dev or see TODO for Unix socket migration"
        )
    try:
        await asyncio.gather(
            ingress_server.serve(),
            device_server.serve(),
        )
    finally:
        rt.cancel_pending_patches()
        await mdns.stop()
        await rt.mqtt.stop()
        await rt.supervisor.stop()


def main() -> None:
    logging.basicConfig(
        level=os.environ.get("LOG_LEVEL", "INFO"),
        format="%(asctime)s %(levelname)s [%(name)s] %(message)s",
    )
    asyncio.run(serve_dual_port())


if __name__ == "__main__":
    main()
