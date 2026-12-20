"""Home Assistant MQTT Discovery publisher and command/button listener."""

from __future__ import annotations

import asyncio
import json
import logging
from typing import Any, Awaitable, Callable

import aiomqtt

from .schema import MEDIA_ACTION_SERVICE_MAP
from .storage import (
    DeviceStore,
    find_page_media_entity,
    normalize_mac,
    resolve_button_action,
)
from .supervisor import MqttCredentials, SupervisorClient, resolve_mqtt_credentials_from_env

logger = logging.getLogger(__name__)

DeviceDispatchCallback = Callable[[str, dict[str, Any]], Awaitable[None]]
PageChangeCallback = Callable[[str, str], Awaitable[None]]
ButtonEventCallback = Callable[..., Awaitable[bool]]


async def execute_button_action(
    store: DeviceStore,
    supervisor: SupervisorClient,
    mac: str,
    slot: str,
    event_type: str,
    page_id: str | None,
) -> bool:
    """Resolve and execute a media_action or generic ha_action for a button press."""
    device = store.get_device(mac)
    if device is None or not event_type:
        return False
    action = resolve_button_action(device, page_id, slot, event_type)
    if not isinstance(action, dict):
        return False

    # 1. Explicit media playback bar action (whitepaper v1.2)
    media_act = action.get("media_action") or action.get("action") or action.get("type")
    if isinstance(media_act, str) and media_act in MEDIA_ACTION_SERVICE_MAP:
        service = MEDIA_ACTION_SERVICE_MAP[media_act]
        entity_id = (
            action.get("media_entity_id")
            or action.get("entity_id")
            or find_page_media_entity(device, page_id)
        )
        target = {"entity_id": str(entity_id)} if entity_id else None
        try:
            await supervisor.call_service(
                service_name=service,
                target=target,
                data=None,
            )
            return True
        except Exception:
            logger.exception("Failed executing media_action %s for %s/%s", media_act, mac, slot)
            return False

    # 2. Generic Home Assistant service call (ha_action)
    ha_action = action.get("ha_action")
    if not isinstance(ha_action, dict):
        return False
    service = ha_action.get("service")
    if not service:
        return False
    try:
        await supervisor.call_service(
            service_name=str(service),
            target=ha_action.get("target"),
            data=ha_action.get("data"),
        )
        return True
    except Exception:
        logger.exception("Failed executing ha_action %s for %s/%s", service, mac, slot)
        return False


def _slot_names_for_device(device: dict[str, Any]) -> list[str]:
    bar_count = max(1, int(device.get("bar_count", 2)))
    slots: list[str] = ["main_l", "main_r"]
    for idx in range(1, bar_count + 1):
        slots.append(f"bar{idx}_l")
        slots.append(f"bar{idx}_r")
    # Include any extra configured button slots outside standard barN_l/r naming.
    layers = [device.get("global") or {}] + list(device.get("pages") or [])
    for layer in layers:
        if isinstance(layer, dict):
            for slot in (layer.get("buttons") or {}).keys():
                if slot not in slots:
                    slots.append(slot)
    return slots


def _page_option_to_id_map(device: dict[str, Any]) -> list[tuple[str, str]]:
    """Return ordered (display_option, page_id) pairs for device pages."""
    pages = [p for p in (device.get("pages") or []) if isinstance(p, dict) and p.get("id")]
    raw_names = [str(p.get("name") or "").strip() or str(p["id"]) for p in pages]
    counts: dict[str, int] = {}
    for nm in raw_names:
        counts[nm] = counts.get(nm, 0) + 1

    pairs: list[tuple[str, str]] = []
    seen_opts: set[str] = set()
    for p, nm in zip(pages, raw_names):
        pid = str(p["id"])
        opt = nm if counts[nm] == 1 and nm not in seen_opts else f"{nm} ({pid})"
        seen_opts.add(opt)
        pairs.append((opt, pid))
    return pairs


def build_discovery_topic(mac: str) -> str:
    norm = normalize_mac(mac)
    return f"homeassistant/device/openbutton_{norm}/config"


def build_discovery_payload(device: dict[str, Any]) -> dict[str, Any]:
    """Build a retained Home Assistant MQTT Device Discovery payload."""
    norm = normalize_mac(device["mac"])
    name = device.get("name") or f"OpenButton {norm[-4:].upper()}"
    board = str(device.get("board") or "v2").upper()
    fw_version = str(device.get("firmware_version") or "1.0.0")
    base_topic = f"openbutton/{norm}"

    cmps: dict[str, dict[str, Any]] = {}

    for slot in _slot_names_for_device(device):
        cmps[f"btn_{slot}"] = {
            "platform": "event",
            "name": f"{slot} Button",
            "unique_id": f"openbutton_{norm}_{slot}",
            "state_topic": f"{base_topic}/btn/{slot}/event",
            "event_types": ["short", "long", "double"],
        }

    cmps["temp_c"] = {
        "platform": "sensor",
        "name": "Temperature",
        "unique_id": f"openbutton_{norm}_temp_c",
        "device_class": "temperature",
        "unit_of_measurement": "°C",
        "state_class": "measurement",
        "state_topic": f"{base_topic}/telemetry",
        "value_template": "{{ value_json.temp_c }}",
    }
    cmps["rssi"] = {
        "platform": "sensor",
        "name": "Wi-Fi RSSI",
        "unique_id": f"openbutton_{norm}_rssi",
        "device_class": "signal_strength",
        "unit_of_measurement": "dBm",
        "entity_category": "diagnostic",
        "state_topic": f"{base_topic}/telemetry",
        "value_template": "{{ value_json.rssi }}",
    }
    cmps["uptime_s"] = {
        "platform": "sensor",
        "name": "Uptime",
        "unique_id": f"openbutton_{norm}_uptime_s",
        "device_class": "duration",
        "unit_of_measurement": "s",
        "entity_category": "diagnostic",
        "state_topic": f"{base_topic}/telemetry",
        "value_template": "{{ value_json.uptime_s }}",
    }
    cmps["page"] = {
        "platform": "sensor",
        "name": "Active Page",
        "unique_id": f"openbutton_{norm}_page",
        "entity_category": "diagnostic",
        "state_topic": f"{base_topic}/telemetry",
        "value_template": "{{ value_json.page }}",
    }
    cmps["page_name"] = {
        "platform": "sensor",
        "name": "Active Page Name",
        "unique_id": f"openbutton_{norm}_page_name",
        "entity_category": "diagnostic",
        "state_topic": f"{base_topic}/telemetry",
        "value_template": "{{ value_json.page_name | default(value_json.page) }}",
    }

    cmps["main_backlight"] = {
        "platform": "light",
        "name": "Main Backlight",
        "unique_id": f"openbutton_{norm}_main_backlight",
        "schema": "json",
        "brightness": True,
        "brightness_scale": 100,
        "state_topic": f"{base_topic}/light/main/state",
        "command_topic": f"{base_topic}/light/main/set",
    }
    cmps["bars_backlight"] = {
        "platform": "light",
        "name": "Mini Displays Backlight",
        "unique_id": f"openbutton_{norm}_bars_backlight",
        "schema": "json",
        "brightness": True,
        "brightness_scale": 100,
        "state_topic": f"{base_topic}/light/bars/state",
        "command_topic": f"{base_topic}/light/bars/set",
    }

    bar_count = max(1, min(3, int(device.get("bar_count", 2))))
    for led_idx in range(bar_count * 4):
        bar_num = (led_idx // 4) + 1
        side_label = "Left" if (led_idx % 4) < 2 else "Right"
        pos_label = "Front" if (led_idx % 2) == 0 else "Back"
        cmps[f"led_{led_idx}"] = {
            "platform": "light",
            "name": f"BAR {bar_num} {side_label} RGB {pos_label}",
            "unique_id": f"openbutton_{norm}_led_{led_idx}",
            "schema": "json",
            "supported_color_modes": ["rgb"],
            "brightness": True,
            "brightness_scale": 255,
            "state_topic": f"{base_topic}/led/{led_idx}/state",
            "command_topic": f"{base_topic}/led/{led_idx}/set",
        }

    page_pairs = _page_option_to_id_map(device)
    if page_pairs:
        cmps["page_select"] = {
            "platform": "select",
            "name": "Page",
            "unique_id": f"openbutton_{norm}_page_select",
            "options": [opt for opt, _pid in page_pairs],
            "state_topic": f"{base_topic}/telemetry",
            "value_template": "{{ value_json.page_name | default(value_json.page) }}",
            "command_topic": f"{base_topic}/cmd",
            "command_template": '{"page": {{ value | to_json }}, "wake": true}',
        }

    return {
        "dev": {
            "ids": [f"openbutton_{norm}"],
            "name": name,
            "mf": "OpenButton",
            "mdl": f"OpenButton {board}",
            "sw": fw_version,
        },
        "o": {
            "name": "OpenButton Studio",
            "sw": "0.1.0",
        },
        "avty": [
            {
                "t": f"{base_topic}/status",
                "pl_avail": "online",
                "pl_not_avail": "offline",
            }
        ],
        "cmps": cmps,
    }


def parse_cmd_to_ws_messages(payload: dict[str, Any]) -> list[dict[str, Any]]:
    """Translate an imperative MQTT openbutton/{mac}/cmd JSON into WS message(s)."""
    messages: list[dict[str, Any]] = []
    if not isinstance(payload, dict):
        return messages

    # Page switch command: {"page": "cameras", "wake": true}
    if "page" in payload and not any(k in payload for k in ("widgets", "bars", "leds")):
        messages.append(
            {
                "v": 1,
                "type": "ui.page",
                "payload": {
                    "page": str(payload["page"]),
                    "wake": bool(payload.get("wake", True)),
                },
            }
        )
        return messages

    # UI patch override: {"page": "energy", "widgets": {...}, "bars": {...}, "leds": {...}}
    patch_payload: dict[str, Any] = {}
    if "page" in payload:
        patch_payload["page"] = str(payload["page"])
    for section in ("widgets", "bars", "leds"):
        if section in payload and isinstance(payload[section], dict):
            patch_payload[section] = payload[section]

    if patch_payload and any(k in patch_payload for k in ("widgets", "bars", "leds")):
        messages.append(
            {
                "v": 1,
                "type": "ui.patch",
                "payload": patch_payload,
            }
        )
    return messages


class MqttDiscoveryBridge:
    """Publishes HA MQTT Discovery configs and handles button/cmd MQTT topics."""

    def __init__(
        self,
        store: DeviceStore,
        supervisor: SupervisorClient,
        dispatch_ws: DeviceDispatchCallback,
        on_page_change: PageChangeCallback | None = None,
        on_button_event: ButtonEventCallback | None = None,
    ) -> None:
        self.store = store
        self.supervisor = supervisor
        self.dispatch_ws = dispatch_ws
        self.on_page_change = on_page_change
        self.on_button_event = on_button_event
        self.telemetry: dict[str, dict[str, Any]] = {}
        self.availability: dict[str, str] = {}
        self._client: aiomqtt.Client | None = None
        self._running = False
        self._task: asyncio.Task[None] | None = None
        self._creds: MqttCredentials | None = None
        self._ui_settings: dict[str, Any] = {}

    @property
    def is_connected(self) -> bool:
        return self._client is not None

    @property
    def credentials(self) -> MqttCredentials | None:
        return self._creds

    async def publish_device_discovery(self, device: dict[str, Any]) -> bool:
        """Publish retained MQTT Discovery payload for a single device."""
        if self._client is None:
            return False
        topic = build_discovery_topic(device["mac"])
        payload = json.dumps(build_discovery_payload(device))
        await self._client.publish(topic, payload=payload, qos=1, retain=True)
        return True

    async def clear_device_discovery(self, mac: str) -> bool:
        """Clear retained MQTT Discovery payload so Home Assistant removes the device."""
        norm = normalize_mac(mac)
        self.telemetry.pop(norm, None)
        self.availability.pop(norm, None)
        if self._client is None:
            return False
        topic = build_discovery_topic(norm)
        await self._client.publish(topic, payload="", qos=1, retain=True)
        return True

    async def publish_all_discoveries(self) -> None:
        for device in self.store.list_devices():
            await self.publish_device_discovery(device)

    async def handle_mqtt_message(self, topic: str, raw_payload: bytes | str) -> None:
        """Process an incoming MQTT message from Mosquitto."""
        text = raw_payload.decode("utf-8", errors="replace") if isinstance(raw_payload, bytes) else str(raw_payload)
        parts = topic.split("/")
        if len(parts) < 3 or parts[0] != "openbutton":
            return

        try:
            mac = normalize_mac(parts[1])
        except ValueError:
            return

        kind = parts[2]
        if kind == "status":
            self.availability[mac] = text.strip()
            return

        try:
            data = json.loads(text)
        except json.JSONDecodeError:
            logger.warning("Ignoring non-JSON MQTT payload on %s: %r", topic, text)
            return

        if kind == "telemetry" and isinstance(data, dict):
            prev_page = (self.telemetry.get(mac) or {}).get("page")
            self.telemetry[mac] = data
            new_page = data.get("page")
            if (
                isinstance(new_page, str)
                and new_page
                and new_page != prev_page
                and self.on_page_change is not None
            ):
                await self.on_page_change(mac, new_page)
            return

        if kind == "cmd" and isinstance(data, dict):
            if "page" in data and isinstance(data["page"], str):
                device = self.store.get_device_readonly(mac)
                if device is not None:
                    req_page = data["page"].strip()
                    opt_map = dict(_page_option_to_id_map(device))
                    page_ids = {pid for _opt, pid in _page_option_to_id_map(device)}
                    if req_page not in page_ids and req_page in opt_map:
                        data = {**data, "page": opt_map[req_page]}
            for ws_msg in parse_cmd_to_ws_messages(data):
                await self.dispatch_ws(mac, ws_msg)
            return

        if kind == "btn" and len(parts) >= 5 and parts[4] == "event" and isinstance(data, dict):
            slot = parts[3]
            event_type = str(data.get("event_type", "")).strip()
            page_id = data.get("page")
            raw_seq = data.get("seq")
            seq = int(raw_seq) if isinstance(raw_seq, int) and not isinstance(raw_seq, bool) else None
            await self._handle_button_event(mac, slot, event_type, page_id, seq=seq)

    async def _handle_button_event(
        self,
        mac: str,
        slot: str,
        event_type: str,
        page_id: str | None,
        *,
        seq: int | None = None,
    ) -> None:
        if self.on_button_event is not None:
            await self.on_button_event(mac, slot, event_type, page_id, seq=seq, source="mqtt")
            return
        await execute_button_action(self.store, self.supervisor, mac, slot, event_type, page_id)

    async def _run_loop(self) -> None:
        backoff = 1.0
        while self._running:
            try:
                if self._creds is None:
                    self._creds = resolve_mqtt_credentials_from_env(self._ui_settings)
                if self._creds is None:
                    self._creds = await self.supervisor.fetch_mqtt_credentials()

                async with aiomqtt.Client(
                    hostname=self._creds.host,
                    port=self._creds.port,
                    username=self._creds.username or None,
                    password=self._creds.password or None,
                ) as client:
                    self._client = client
                    backoff = 1.0
                    await client.subscribe("openbutton/+/cmd", qos=1)
                    await client.subscribe("openbutton/+/btn/+/event", qos=1)
                    await client.subscribe("openbutton/+/telemetry", qos=0)
                    await client.subscribe("openbutton/+/status", qos=1)
                    await self.publish_all_discoveries()

                    async for message in client.messages:
                        await self.handle_mqtt_message(str(message.topic), message.payload)
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                self._client = None
                logger.warning("MQTT bridge connection error: %s", exc)
                await asyncio.sleep(backoff)
                backoff = min(backoff * 2.0, 30.0)
            finally:
                self._client = None

    def start(self) -> None:
        if self._running:
            return
        self._running = True
        self._task = asyncio.create_task(self._run_loop(), name="mqtt-bridge")

    async def stop(self) -> None:
        self._running = False
        if self._task is not None:
            self._task.cancel()
            await asyncio.gather(self._task, return_exceptions=True)
            self._task = None

    async def reconfigure(self, ui_settings: dict[str, Any] | None = None) -> None:
        """Apply updated UI MQTT overrides and restart the MQTT bridge if running."""
        was_running = self._running
        if was_running:
            await self.stop()
        self._ui_settings = dict(ui_settings) if ui_settings else {}
        self._creds = None
        if was_running:
            self.start()
