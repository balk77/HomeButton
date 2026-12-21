"""Tests for dual-port FastAPI server, MQTT Discovery, and storage compiler."""

from __future__ import annotations

import io
import json
from pathlib import Path
from unittest.mock import AsyncMock

import httpx
import pytest
from fastapi.testclient import TestClient
from PIL import Image

from app.icons import FORMAT_RGB565, unpack_obic
from app.main import HomeButtonRuntime, create_device_app, create_ingress_app
from app.mqtt_discovery import (
    MqttDiscoveryBridge,
    build_discovery_payload,
    build_discovery_topic,
)
from app.storage import compile_ui_config
from app.supervisor import MqttCredentials, SupervisorClient


def test_ingress_ip_restriction_and_missing_frontend_placeholder(tmp_path: Path) -> None:
    runtime = HomeButtonRuntime(
        data_dir=tmp_path / "data",
        supervisor=SupervisorClient(token="tok"),
        frontend_dist_dir=tmp_path / "missing_dist",
    )
    ingress_app = create_ingress_app(runtime)

    # Non-172.30.32.2 client is blocked with 403.
    blocked_client = TestClient(ingress_app, client=("192.168.1.42", 50000))
    resp_blocked = blocked_client.get("/")
    assert resp_blocked.status_code == 403

    # Supervisor Ingress proxy IP 172.30.32.2 is allowed and gets JSON placeholder.
    allowed_client = TestClient(ingress_app, client=("172.30.32.2", 50000))
    resp_root = allowed_client.get("/")
    assert resp_root.status_code == 200
    body = resp_root.json()
    assert body["service"] == "HomeButton Studio"
    assert body["frontend"] == "not_built"


def test_device_ws_auth_welcome_obic_and_ui_config(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    sup = SupervisorClient(token="tok")
    monkeypatch.setattr(
        sup,
        "fetch_mqtt_credentials",
        AsyncMock(return_value=MqttCredentials("core-mosquitto", 1883, "mqtt_u", "mqtt_p")),
    )
    runtime = HomeButtonRuntime(
        data_dir=tmp_path / "data",
        supervisor=sup,
        frontend_dist_dir=tmp_path / "missing_dist",
    )
    dev = runtime.store.upsert_device(
        mac="AA:BB:CC:DD:EE:FF",
        name="Office",
        ws_token="secret_token_32_chars_1234567890",
        pages=[
            {
                "id": "home",
                "name": "Home",
                "main": {"widgets": []},
                "bars": {"bar1_l": {"icon": "mdi_solar_power_48", "label": "Solar"}},
                "buttons": {
                    "bar1_l": {
                        "short": {
                            "feedback_led": [0, 1],
                            "flash_color": "#FACC15",
                            "ha_action": {"service": "light.toggle", "target": {"entity_id": "light.desk"}},
                        }
                    }
                },
            }
        ],
        bump_rev=False,
    )

    device_app = create_device_app(runtime)
    ws_client = TestClient(device_app)

    # Wrong token is rejected.
    with ws_client.websocket_connect("/ws") as ws:
        ws.send_text(
            json.dumps(
                {
                    "v": 1,
                    "type": "device.hello",
                    "payload": {"mac": "aabbccddeeff", "token": "wrong"},
                }
            )
        )
        err_msg = json.loads(ws.receive_text())
        assert err_msg["type"] == "error"
        assert err_msg["payload"]["code"] == "unauthorized"

    # Valid token receives server.welcome -> OBIC binary frame -> ui.config (with ha_action stripped).
    with ws_client.websocket_connect("/ws") as ws:
        ws.send_text(
            json.dumps(
                {
                    "v": 1,
                    "type": "device.hello",
                    "payload": {
                        "mac": "AA:BB:CC:DD:EE:FF",
                        "token": dev["ws_token"],
                        "board": "v2",
                        "firmware_version": "1.1.0",
                        "bar_count": 2,
                        "config_rev": 0,
                        "cached_icons": [],
                    },
                }
            )
        )
        welcome = json.loads(ws.receive_text())
        assert welcome["type"] == "server.welcome"
        assert welcome["payload"]["sync_required"] is True
        assert welcome["payload"]["missing_icons"] == ["mdi_solar_power_48"]
        assert welcome["payload"]["mqtt"]["host"] == "testserver"

        obic_bytes = ws.receive_bytes()
        asset_id, w, h, fmt, _ = unpack_obic(obic_bytes)
        assert asset_id == "mdi_solar_power_48"
        assert w > 0 and h > 0

        ui_cfg = json.loads(ws.receive_text())
        assert ui_cfg["type"] == "ui.config"
        short_btn = ui_cfg["payload"]["pages"][0]["buttons"]["bar1_l"]["short"]
        assert short_btn["feedback_led"] == [0, 1]
        assert "ha_action" not in short_btn


@pytest.mark.asyncio
async def test_mqtt_discovery_and_cmd_dispatch(tmp_path: Path) -> None:
    sup = SupervisorClient(token="tok")
    sup.call_service = AsyncMock(return_value={"success": True})  # type: ignore[method-assign]

    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=sup)
    dev = runtime.store.upsert_device(
        mac="11:22:33:44:55:66",
        name="Hallway",
        bar_count=2,
        pages=[
            {
                "id": "energy",
                "name": "Energy",
                "buttons": {
                    "bar1_l": {
                        "short": {
                            "ha_action": {
                                "service": "light.toggle",
                                "target": {"entity_id": "light.hallway"},
                            }
                        }
                    }
                },
            }
        ],
        bump_rev=False,
    )

    assert build_discovery_topic(dev["mac"]) == "homeassistant/device/homebutton_112233445566/config"
    disc = build_discovery_payload(dev)
    assert disc["dev"]["mf"] == "HomeButton"
    assert "btn_main_l" in disc["cmps"]
    assert "btn_main_r" in disc["cmps"]
    assert "btn_bar1_l" in disc["cmps"]
    assert "temp_c" in disc["cmps"]
    assert "page_select" in disc["cmps"]
    assert disc["cmps"]["page_select"]["options"] == ["Energy"]
    assert disc["cmps"]["page_select"]["value_template"] == "{{ value_json.page_name | default(value_json.page) }}"
    assert disc["cmps"]["main_backlight"]["platform"] == "light"
    assert disc["cmps"]["main_backlight"]["command_topic"] == "homebutton/112233445566/light/main/set"
    assert disc["cmps"]["bars_backlight"]["platform"] == "light"
    assert disc["cmps"]["bars_backlight"]["command_topic"] == "homebutton/112233445566/light/bars/set"

    dispatched: list[tuple[str, dict]] = []

    async def fake_dispatch(mac: str, msg: dict) -> None:
        dispatched.append((mac, msg))

    bridge = MqttDiscoveryBridge(runtime.store, sup, fake_dispatch)

    await bridge.handle_mqtt_message(
        "homebutton/112233445566/cmd",
        json.dumps({"page": "Energy", "wake": True}),
    )
    assert dispatched == [
        ("112233445566", {"v": 1, "type": "ui.page", "payload": {"page": "energy", "wake": True}})
    ]

    await bridge.handle_mqtt_message(
        "homebutton/112233445566/btn/bar1_l/event",
        json.dumps({"event_type": "short", "page": "energy"}),
    )
    sup.call_service.assert_awaited_once_with(
        service_name="light.toggle",
        target={"entity_id": "light.hallway"},
        data=None,
    )


def test_compile_ui_config_strips_ha_actions(tmp_path: Path) -> None:
    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=SupervisorClient(token="tok"))
    dev = runtime.store.upsert_device(
        mac="aabbccddeeff",
        pages=[
            {
                "id": "p1",
                "buttons": {
                    "bar1_r": {
                        "long": {
                            "local": "page_goto",
                            "target": "home",
                            "ha_action": {"service": "scene.turn_on"},
                        }
                    }
                },
            }
        ],
    )
    compiled = compile_ui_config(dev)
    assert compiled["payload"]["pages"][0]["buttons"]["bar1_r"]["long"] == {
        "local": "page_goto",
        "target": "home",
    }


@pytest.mark.asyncio
async def test_supervisor_ws_state_mirror_and_ota_download(tmp_path: Path) -> None:
    import asyncio

    class FakeSupervisorWS:
        def __init__(self) -> None:
            self.sent: list[dict] = []
            self._incoming: asyncio.Queue[str] = asyncio.Queue()
            self._incoming.put_nowait(json.dumps({"type": "auth_required"}))
            self._step = 0

        async def send(self, text: str) -> None:
            msg = json.loads(text)
            self.sent.append(msg)
            if msg["type"] == "auth":
                await self._incoming.put(json.dumps({"type": "auth_ok"}))
            elif msg["type"] == "get_states":
                await self._incoming.put(
                    json.dumps(
                        {
                            "id": msg["id"],
                            "type": "result",
                            "success": True,
                            "result": [
                                {"entity_id": "sensor.temp", "state": "20.5", "attributes": {}}
                            ],
                        }
                    )
                )
            elif msg["type"] == "subscribe_events":
                await self._incoming.put(
                    json.dumps({"id": msg["id"], "type": "result", "success": True})
                )
                await self._incoming.put(
                    json.dumps(
                        {
                            "type": "event",
                            "event": {
                                "event_type": "state_changed",
                                "data": {
                                    "entity_id": "sensor.temp",
                                    "new_state": {
                                        "entity_id": "sensor.temp",
                                        "state": "22.1",
                                        "attributes": {},
                                    },
                                },
                            },
                        }
                    )
                )

        async def recv(self) -> str:
            return await self._incoming.get()

        def __aiter__(self):
            return self

        async def __anext__(self) -> str:
            try:
                return await asyncio.wait_for(self._incoming.get(), timeout=0.1)
            except asyncio.TimeoutError as exc:
                raise StopAsyncIteration from exc

    sup = SupervisorClient(token="sup-secret")
    changes: list[str] = []
    sup.add_state_callback(lambda eid, _st: changes.append(eid))

    fake_ws = FakeSupervisorWS()
    await sup.handle_ws_session(fake_ws)

    assert sup.get_state("sensor.temp") == "22.1"
    assert changes == ["sensor.temp"]
    assert fake_ws.sent[0] == {"type": "auth", "access_token": "sup-secret"}

    # Verify OTA firmware download & path traversal protection on :28098
    fw_dir = tmp_path / "firmware"
    fw_dir.mkdir()
    (fw_dir / "homebutton-v2.bin").write_bytes(b"\xe9\x00\x01\x02")
    rt = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=sup, firmware_dir=fw_dir)
    client = TestClient(create_device_app(rt))

    ok = client.get("/firmware/homebutton-v2.bin")
    assert ok.status_code == 200
    assert ok.content == b"\xe9\x00\x01\x02"
    assert client.get("/firmware/missing.bin").status_code == 404
    assert client.get("/firmware/../secret").status_code == 404

    # Verify Ingress (:28099) serves firmware manifest.json for ESP Web Tools
    (fw_dir / "manifest.json").write_text(
        json.dumps({"name": "HomeButton", "builds": [{"chipFamily": "ESP32-S3", "parts": [{"path": "homebutton-v2.bin", "offset": 0}]}]}),
        encoding="utf-8",
    )
    ingress_client = TestClient(create_ingress_app(rt), client=("172.30.32.2", 50000))
    manifest_resp = ingress_client.get("/firmware/manifest.json")
    assert manifest_resp.status_code == 200
    assert manifest_resp.json()["builds"][0]["parts"][0]["offset"] == 0

    # Verify /api/schema exposes v1.2 typography & media actions schema
    schema_resp = ingress_client.get("/api/schema")
    assert schema_resp.status_code == 200
    schema_body = schema_resp.json()
    assert schema_body["$defs"]["font_families"]["montserrat"] == [14, 16, 18, 24, 28]
    assert "arial" not in schema_body["$defs"]["font_families"]
    assert schema_body["$defs"]["font_families"]["7segment"] == [24, 64]
    assert "media_play_pause" in schema_body["$defs"]["media_actions"]


def test_compile_ui_config_v12_typography_and_media_player(tmp_path: Path) -> None:
    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=SupervisorClient(token="tok"))
    dev = runtime.store.upsert_device(
        mac="aabbccddeeff",
        pages=[
            {
                "id": "media",
                "name": "Media",
                "main": {
                    "widgets": [
                        {
                            "id": "w_outside_temp",
                            "type": "stat_block",
                            "align": "top_mid",
                            "x": 0,
                            "y": 2,
                            "label": {"mode": "static", "text": "Buiten", "font": "montserrat", "size": 16, "color": "#FF7F00"},
                            "value": {"mode": "static", "text": "12.4", "font": "montserrat", "size": 28, "color": "#FFFFFF"},
                            "unit": {"mode": "static", "text": "°C", "font": "montserrat", "size": 16, "color": "#A6A6A6"},
                        },
                        {
                            "id": "w_big_clock",
                            "type": "clock",
                            "fmt": "%H:%M",
                            "font": "7segment",
                            "size": 64,
                            "color": "#38BDF8",
                        },
                        {
                            "id": "media_livingroom",
                            "type": "media_player",
                            "entity_id": "media_player.living_room_speaker",
                            "align": "top_left",
                            "x": 20,
                            "y": 125,
                            "show_cover": True,
                            "cover_size": 120,
                            "icon_color": "#FF7F00",
                            "text_font": "montserrat",
                            "text_size": 18,
                            "text_color": "#FFFFFF",
                        },
                    ]
                },
                "bars": {
                    "bar1_l": {
                        "icon": "mdi_play_pause_24",
                        "icon_color": "#FF7F00",
                        "label": {"mode": "static", "text": "Play", "font": "montserrat", "size": 16, "color": "#FFFFFF"},
                        "sub": {"mode": "static", "text": "Spotify", "font": "montserrat", "size": 14, "color": "#A6A6A6"},
                    }
                },
                "buttons": {
                    "bar1_l": {
                        "short": {
                            "feedback_led": [0],
                            "media_action": "media_play_pause",
                            "media_entity_id": "media_player.living_room_speaker",
                        }
                    }
                },
            }
        ],
    )
    compiled = compile_ui_config(dev)
    page = compiled["payload"]["pages"][0]

    stat = page["main"]["widgets"][0]
    assert stat["label"] == {"text": "Buiten", "font": "montserrat", "size": 16, "color": "#FF7F00"}
    assert stat["value"] == {"text": "12.4", "font": "montserrat", "size": 28, "color": "#FFFFFF"}
    assert stat["unit"] == {"text": "°C", "font": "montserrat", "size": 16, "color": "#A6A6A6"}

    clk = page["main"]["widgets"][1]
    assert (clk["font"], clk["size"], clk["color"]) == ("7segment", 64, "#38BDF8")

    mp = page["main"]["widgets"][2]
    assert mp["text_font"] == "montserrat"
    assert mp["text_size"] == 18
    assert mp["text_color"] == "#FFFFFF"
    assert mp["cover_size"] == 120

    bar = page["bars"]["bar1_l"]
    assert bar["label"] == {"text": "Play", "font": "montserrat", "size": 16, "color": "#FFFFFF"}
    assert bar["sub"] == {"text": "Spotify", "font": "montserrat", "size": 14, "color": "#A6A6A6"}

    # Server-only media_action / media_entity_id are stripped from ESP32 ui.config
    assert page["buttons"]["bar1_l"]["short"] == {"feedback_led": [0]}


@pytest.mark.asyncio
async def test_media_player_playback_bar_actions_via_mqtt(tmp_path: Path) -> None:
    sup = SupervisorClient(token="tok")
    sup.call_service = AsyncMock(return_value={"success": True})  # type: ignore[method-assign]
    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=sup)
    runtime.store.upsert_device(
        mac="11:22:33:44:55:66",
        bar_count=3,
        pages=[
            {
                "id": "media",
                "name": "Media",
                "main": {
                    "widgets": [
                        {
                            "id": "mp",
                            "type": "media_player",
                            "entity_id": "media_player.living_room_speaker",
                        }
                    ]
                },
                "buttons": {
                    "bar1_l": {"short": {"media_action": "media_play_pause"}},
                    "bar1_r": {"short": {"media_action": "media_next"}},
                    "bar2_l": {"short": {"media_action": "media_prev"}},
                    "bar2_r": {"short": {"media_action": "media_vol_up"}},
                    "bar3_l": {"short": {"media_action": "media_vol_down"}},
                    "bar3_r": {"short": {"media_action": "media_toggle"}},
                },
            }
        ],
        bump_rev=False,
    )

    bridge = MqttDiscoveryBridge(runtime.store, sup, AsyncMock())
    expected = [
        ("bar1_l", "media_player.media_play_pause"),
        ("bar1_r", "media_player.media_next_track"),
        ("bar2_l", "media_player.media_previous_track"),
        ("bar2_r", "media_player.volume_up"),
        ("bar3_l", "media_player.volume_down"),
        ("bar3_r", "media_player.toggle"),
    ]
    for slot, expected_service in expected:
        sup.call_service.reset_mock()
        await bridge.handle_mqtt_message(
            f"homebutton/112233445566/btn/{slot}/event",
            json.dumps({"event_type": "short", "page": "media"}),
        )
        sup.call_service.assert_awaited_once_with(
            service_name=expected_service,
            target={"entity_id": "media_player.living_room_speaker"},
            data=None,
        )


def test_device_ws_streams_media_cover_obic_frame(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    sup = SupervisorClient(token="tok")
    monkeypatch.setattr(
        sup,
        "fetch_mqtt_credentials",
        AsyncMock(return_value=MqttCredentials("core-mosquitto", 1883, "u", "p")),
    )
    sup.set_states_bulk(
        [
            {
                "entity_id": "media_player.living_room_speaker",
                "state": "playing",
                "attributes": {
                    "media_title": "One More Time",
                    "media_artist": "Daft Punk",
                    "media_album_name": "Discovery",
                    "entity_picture": "https://i.scdn.co/image/cover123",
                },
            }
        ]
    )

    img = Image.new("RGB", (300, 300), (0, 0, 255))
    buf = io.BytesIO()
    img.save(buf, format="PNG")
    png_bytes = buf.getvalue()

    transport = httpx.MockTransport(lambda _req: httpx.Response(200, content=png_bytes))
    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=sup)
    runtime.media_covers.http_client = httpx.AsyncClient(transport=transport)

    dev = runtime.store.upsert_device(
        mac="AA:BB:CC:DD:EE:01",
        ws_token="media_secret_token_32_chars_1234",
        pages=[
            {
                "id": "media",
                "name": "Media",
                "main": {
                    "widgets": [
                        {
                            "id": "media_livingroom",
                            "type": "media_player",
                            "entity_id": "media_player.living_room_speaker",
                            "show_cover": True,
                            "cover_size": 120,
                        }
                    ]
                },
            }
        ],
        bump_rev=False,
    )

    device_app = create_device_app(runtime)
    ws_client = TestClient(device_app)

    with ws_client.websocket_connect("/ws") as ws:
        ws.send_text(
            json.dumps(
                {
                    "v": 1,
                    "type": "device.hello",
                    "payload": {
                        "mac": "AA:BB:CC:DD:EE:01",
                        "token": dev["ws_token"],
                        "config_rev": 0,
                        "cached_icons": [
                            "mdi_play_24",
                            "mdi_pause_24",
                            "mdi_stop_24",
                            "mdi_power_24",
                            "mdi_loading_24",
                            "mdi_music_box_20",
                            "mdi_account_music_20",
                            "mdi_music_note_20",
                        ],
                    },
                }
            )
        )
        welcome = json.loads(ws.receive_text())
        assert welcome["type"] == "server.welcome"
        assert welcome["payload"]["missing_icons"] == []

        cover_bytes = ws.receive_bytes()
        asset_id, w, h, fmt, pixels = unpack_obic(cover_bytes)
        assert asset_id == "media_cover_active"
        assert (w, h, fmt) == (120, 120, FORMAT_RGB565)
        # Pure blue (0, 0, 255) = 0x001F -> byte-swapped 0x00, 0x1F
        assert pixels[:2] == b"\x00\x1f"

        ui_cfg = json.loads(ws.receive_text())
        assert ui_cfg["type"] == "ui.config"
        mp = ui_cfg["payload"]["pages"][0]["main"]["widgets"][0]
        assert mp["media_title"] == "One More Time"
        assert mp["cover_asset"] == "media_cover_active"


def test_reconnect_with_matching_rev_and_bulk_sync_push_ui_patch(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    sup = SupervisorClient(token="tok")
    monkeypatch.setattr(
        sup,
        "fetch_mqtt_credentials",
        AsyncMock(return_value=MqttCredentials("core-mosquitto", 1883, "u", "p")),
    )
    sup.set_states_bulk(
        [
            {"entity_id": "sensor.power", "state": "1126", "attributes": {}},
        ]
    )
    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=sup)
    dev = runtime.store.upsert_device(
        mac="AA:BB:CC:DD:EE:02",
        ws_token="sync_secret_token_32_chars_12345",
        pages=[
            {
                "id": "home",
                "name": "Home",
                "main": {
                    "widgets": [
                        {
                            "id": "w_power",
                            "type": "stat_block",
                            "label": {"mode": "static", "text": "Power"},
                            "value": {"mode": "entity", "entity_id": "sensor.power", "decimals": 0},
                        }
                    ]
                },
            }
        ],
        bump_rev=False,
    )

    device_app = create_device_app(runtime)
    ws_client = TestClient(device_app)

    # Matching config_rev simulates Studio restarting while device kept stored config.
    with ws_client.websocket_connect("/ws") as ws:
        ws.send_text(
            json.dumps(
                {
                    "v": 1,
                    "type": "device.hello",
                    "payload": {
                        "mac": "AA:BB:CC:DD:EE:02",
                        "token": dev["ws_token"],
                        "config_rev": dev["config_rev"],
                        "cached_icons": [],
                    },
                }
            )
        )
        welcome = json.loads(ws.receive_text())
        assert welcome["type"] == "server.welcome"
        assert welcome["payload"]["sync_required"] is False

        patch = json.loads(ws.receive_text())
        assert patch["type"] == "ui.patch"
        assert patch["payload"]["page"] == "home"
        assert patch["payload"]["widgets"]["w_power"] == {"value": "1126"}

        # Simulate HA bulk state refresh completing after device already connected.
        sup.set_states_bulk([{"entity_id": "sensor.power", "state": "2400", "attributes": {}}])
        ws.portal.call(sup._notify_bulk_callbacks)
        patch2 = json.loads(ws.receive_text())
        assert patch2["type"] == "ui.patch"
        assert patch2["payload"]["widgets"]["w_power"] == {"value": "2400"}


def test_ws_btn_event_executes_ha_and_media_actions_with_mqtt_dedup(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    sup = SupervisorClient(token="tok")
    monkeypatch.setattr(
        sup,
        "fetch_mqtt_credentials",
        AsyncMock(return_value=MqttCredentials("core-mosquitto", 1883, "u", "p")),
    )
    call_mock = AsyncMock(return_value={"success": True})
    monkeypatch.setattr(sup, "call_service", call_mock)

    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=sup)
    dev = runtime.store.upsert_device(
        mac="AA:BB:CC:DD:EE:03",
        ws_token="btn_secret_token_32_chars_123456",
        global_cfg={
            "buttons": {
                "bar2_l": {"short": {"media_action": "media_vol_down", "media_entity_id": "media_player.living"}},
                "bar2_r": {"short": {"media_action": "media_vol_up", "media_entity_id": "media_player.living"}},
            }
        },
        pages=[
            {
                "id": "home",
                "name": "Home",
                "buttons": {
                    "bar1_l": {
                        "short": {
                            "ha_action": {
                                "service": "light.toggle",
                                "target": {"entity_id": "light.desk"},
                            }
                        }
                    },
                    "bar1_r": {"short": {"media_action": "media_play_pause", "media_entity_id": "media_player.living"}},
                    "bar3_l": {"short": {"media_action": "media_prev", "media_entity_id": "media_player.living"}},
                    "bar3_r": {"short": {"media_action": "media_next", "media_entity_id": "media_player.living"}},
                },
            }
        ],
        bump_rev=False,
    )

    device_app = create_device_app(runtime)
    ws_client = TestClient(device_app)

    with ws_client.websocket_connect("/ws") as ws:
        ws.send_text(
            json.dumps(
                {
                    "v": 1,
                    "type": "device.hello",
                    "payload": {
                        "mac": "AA:BB:CC:DD:EE:03",
                        "token": dev["ws_token"],
                        "config_rev": dev["config_rev"],
                        "cached_icons": [],
                    },
                }
            )
        )
        welcome = json.loads(ws.receive_text())
        assert welcome["type"] == "server.welcome"

        # 1. Generic light.toggle over WS without MQTT
        ws.send_text(
            json.dumps(
                {
                    "v": 1,
                    "type": "btn.event",
                    "payload": {"slot": "bar1_l", "event_type": "short", "page": "home", "seq": 10},
                }
            )
        )
        # 2. Duplicate delivery over MQTT for same seq=10 must be ignored
        ws.portal.call(
            runtime.mqtt.handle_mqtt_message,
            "homebutton/aabbccddee03/btn/bar1_l/event",
            json.dumps({"event_type": "short", "page": "home", "seq": 10, "ws_sent": True}),
        )

        # 3. Media actions over WS (play/pause, prev, next, vol-, vol+)
        for seq_num, slot in ((11, "bar1_r"), (12, "bar3_l"), (13, "bar3_r"), (14, "bar2_l"), (15, "bar2_r")):
            ws.send_text(
                json.dumps(
                    {
                        "v": 1,
                        "type": "btn.event",
                        "payload": {"slot": slot, "event_type": "short", "page": "home", "seq": seq_num},
                    }
                )
            )
        # Wait for all WS messages to finish processing by hitting health via portal / sync
        ws.portal.call(
            runtime.mqtt.handle_mqtt_message,
            "homebutton/aabbccddee03/btn/bar1_l/event",
            json.dumps({"event_type": "short", "page": "home", "seq": 16, "ws_sent": False}),
        )

    assert call_mock.await_count == 7
    services = [c.kwargs["service_name"] for c in call_mock.await_args_list]
    assert services == [
        "light.toggle",
        "media_player.media_play_pause",
        "media_player.media_previous_track",
        "media_player.media_next_track",
        "media_player.volume_down",
        "media_player.volume_up",
        "light.toggle",
    ]


def test_media_player_esp32_key_translation_and_cover_proxy(tmp_path: Path) -> None:
    from app.storage import compile_ui_patch_for_esp32

    sup = SupervisorClient(token="tok-proxy")
    sup.set_states_bulk(
        [
            {
                "entity_id": "media_player.living_room_speaker",
                "state": "paused",
                "attributes": {
                    "media_title": "Graffiti",
                    "media_artist": "Maximo Park",
                    "media_album_name": "A Certain Trigger",
                    "entity_picture": "/api/media_player_proxy/media_player.living_room_speaker?token=abc",
                },
            }
        ]
    )
    captured_auth: list[str] = []

    def handler(req: httpx.Request) -> httpx.Response:
        captured_auth.append(req.headers.get("authorization", ""))
        return httpx.Response(200, content=b"FAKEJPEG", headers={"content-type": "image/jpeg"})

    runtime = HomeButtonRuntime(data_dir=tmp_path / "data", supervisor=sup)
    runtime.media_covers.http_client = httpx.AsyncClient(transport=httpx.MockTransport(handler))

    dev = runtime.store.upsert_device(
        mac="AA:BB:CC:DD:EE:04",
        ws_token="media_cover_proxy_token_1234567890",
        pages=[
            {
                "id": "muziek",
                "name": "Muziek",
                "main": {
                    "widgets": [
                        {
                            "id": "w_mp",
                            "type": "media_player",
                            "entity_id": "media_player.living_room_speaker",
                            "show_cover": True,
                            "cover_size": 120,
                        }
                    ]
                },
            }
        ],
    )
    resolved = runtime.runner.evaluate_device_initial(dev)
    ui_cfg = compile_ui_config(resolved)
    mp = ui_cfg["payload"]["pages"][0]["main"]["widgets"][0]
    assert mp["title"] == "Graffiti"
    assert mp["artist"] == "Maximo Park"
    assert mp["album"] == "A Certain Trigger"
    assert mp["icon"] == "mdi_pause_24"
    assert mp["cover_asset_id"] == "media_cover_active"

    patch_in = {
        "v": 1,
        "type": "ui.patch",
        "payload": {
            "page": "muziek",
            "widgets": {
                "w_mp": {
                    "state": "playing",
                    "state_icon": "mdi_play_24",
                    "media_title": "Track 2",
                    "media_artist": "Artist 2",
                    "media_album_name": "Album 2",
                    "has_cover": True,
                    "cover_asset": "media_cover_active",
                }
            },
        },
    }
    patch_out = compile_ui_patch_for_esp32(patch_in)
    p_mp = patch_out["payload"]["widgets"]["w_mp"]
    assert p_mp["title"] == "Track 2"
    assert p_mp["artist"] == "Artist 2"
    assert p_mp["album"] == "Album 2"
    assert p_mp["icon"] == "mdi_play_24"
    assert p_mp["cover_asset_id"] == "media_cover_active"

    ingress_app = create_ingress_app(runtime)
    client = TestClient(ingress_app, client=("172.30.32.2", 50000))
    resp = client.get("/api/media_cover/media_player.living_room_speaker")
    assert resp.status_code == 200
    assert resp.content == b"FAKEJPEG"
    assert resp.headers["content-type"].startswith("image/jpeg")
    assert captured_auth == ["Bearer tok-proxy"]

