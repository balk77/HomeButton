"""Tests for stat_block binding evaluation, elecgraph/battery scripts, timeout, and ui.patch diffing."""

from __future__ import annotations

import time

import pytest

from app.runner import (
    ScriptContext,
    ScriptExecutionError,
    ScriptTimeoutError,
    UIRunner,
    run_restricted_script,
)
from app.supervisor import SupervisorClient

ELECGRAPH_SCRIPT = """
def render(ctx):
    history = ctx.history("sensor.nordpool_kwh", hours=6)
    stops = [(0.0, "#00FF00"), (0.12, "#008000"), (0.22, "#FF8C00"), (0.30, "#EF4444")]
    prices = [float(p["state"]) for p in history]
    bars = []
    for price in prices:
        bars.append({"v": round(price, 3), "c": ctx.threshold_color(price, stops)})
    low = min(prices) if prices else 0.0
    high = max(prices) if prices else 0.0
    start_t = history[0]["time"] if history else "00:00"
    end_t = history[-1]["time"] if history else "00:00"
    return {
        "bars": bars,
        "min": round(low, 2),
        "max": round(high, 2),
        "y_labels": [f"{low:.2f}", f"{high:.2f}"],
        "x_labels": [start_t, end_t],
    }
"""

BATTERY_SCRIPT = """
def render(ctx):
    soc = int(round(ctx.num("sensor.home_battery_soc", 0.0)))
    power = ctx.num("sensor.home_battery_power", 0.0)
    mode_attr = ctx.attr("sensor.home_battery_mode", "label", "NoM")
    fill_w = max(0, min(20, int(round(20 * (soc / 100.0)))))
    if power > 50:
        bar_color = "#22C55E"
    elif power < -50:
        bar_color = "#F59E0B"
    else:
        bar_color = "#38BDF8"
    return {
        "draw": [
            {"op": "rect", "x": 0, "y": 0, "w": 24, "h": 12, "c": "#FFFFFF"},
            {"op": "fill_rect", "x": 24, "y": 3, "w": 2, "h": 6, "c": "#FFFFFF"},
            {"op": "fill_rect", "x": 2, "y": 2, "w": fill_w, "h": 8, "c": bar_color},
            {"op": "text", "x": 28, "y": 0, "font": 12, "c": "#FFFFFF", "text": str(mode_attr)},
        ]
    }
"""


def _make_supervisor() -> SupervisorClient:
    sup = SupervisorClient(token="test-token")
    sup.set_states_bulk(
        [
            {
                "entity_id": "sensor.living_room_temperature",
                "state": "21.64",
                "attributes": {"unit_of_measurement": "°C", "friendly_name": "Inside"},
            },
            {
                "entity_id": "sensor.solar_power",
                "state": "4620",
                "attributes": {"unit_of_measurement": "W"},
            },
            {
                "entity_id": "sensor.home_battery_soc",
                "state": "75",
                "attributes": {},
            },
            {
                "entity_id": "sensor.home_battery_power",
                "state": "1200",
                "attributes": {},
            },
            {
                "entity_id": "sensor.home_battery_mode",
                "state": "active",
                "attributes": {"label": "NoM"},
            },
        ]
    )
    sup.set_history_cache(
        "sensor.nordpool_kwh",
        [
            {"time": "14:00", "state": "0.14"},
            {"time": "16:00", "state": "0.08"},
            {"time": "18:00", "state": "0.27"},
            {"time": "20:00", "state": "0.32"},
        ],
    )
    return sup


def test_stat_block_bindings_and_diff_patch() -> None:
    sup = _make_supervisor()
    runner = UIRunner(sup)

    device = {
        "mac": "aabbccddeeff",
        "global": {"main": {"widgets": []}, "bars": {}},
        "pages": [
            {
                "id": "energy",
                "main": {
                    "widgets": [
                        {
                            "id": "w_indoor_temp",
                            "type": "stat_block",
                            "label": {"mode": "static", "text": "Inside"},
                            "value": {
                                "mode": "entity",
                                "entity_id": "sensor.living_room_temperature",
                                "decimals": 1,
                                "prefix": "",
                                "suffix": " °C",
                            },
                        },
                        {
                            "id": "w_solar_tpl",
                            "type": "stat_block",
                            "label": {
                                "mode": "template",
                                "template": "{{ state_attr('sensor.living_room_temperature', 'friendly_name') }} Solar",
                            },
                            "value": {
                                "mode": "template",
                                "template": "{{ (states('sensor.solar_power') | float / 1000) | round(1) }} kW",
                            },
                        },
                    ]
                },
                "bars": {
                    "bar1_l": {
                        "icon": "mdi_solar_power_48",
                        "bindings": {
                            "label": {
                                "mode": "template",
                                "template": "{{ (states('sensor.solar_power') | float / 1000) | round(1) }} kW",
                            }
                        },
                    }
                },
            }
        ],
    }

    patches = runner.evaluate_device(device)
    assert len(patches) == 1
    patch = patches[0]
    assert patch["type"] == "ui.patch"
    assert patch["payload"]["page"] == "energy"
    assert patch["payload"]["widgets"]["w_indoor_temp"] == {"value": "21.6 °C"}
    assert patch["payload"]["widgets"]["w_solar_tpl"] == {
        "label": "Inside Solar",
        "value": "4.6 kW",
    }
    assert patch["payload"]["bars"]["bar1_l"] == {"label": "4.6 kW"}

    # Second run without state change must emit no diffs.
    assert runner.evaluate_device(device) == []

    # Mutate only indoor temperature -> only w_indoor_temp should appear in ui.patch.
    sup.apply_state_changed(
        "sensor.living_room_temperature",
        {
            "entity_id": "sensor.living_room_temperature",
            "state": "21.82",
            "attributes": {"friendly_name": "Inside"},
        },
    )
    patches2 = runner.evaluate_device(device)
    assert len(patches2) == 1
    assert patches2[0]["payload"] == {
        "page": "energy",
        "widgets": {"w_indoor_temp": {"value": "21.8 °C"}},
    }


def test_elecgraph_python_script() -> None:
    sup = _make_supervisor()
    runner = UIRunner(sup)
    device = {
        "mac": "aabbccddeeff",
        "global": {"main": {"widgets": []}, "bars": {}},
        "pages": [
            {
                "id": "energy",
                "main": {
                    "widgets": [
                        {
                            "id": "elecgraph",
                            "type": "bar_graph",
                            "script": ELECGRAPH_SCRIPT,
                        }
                    ]
                },
            }
        ],
    }

    patches = runner.evaluate_device(device)
    assert len(patches) == 1
    elec = patches[0]["payload"]["widgets"]["elecgraph"]
    assert elec["min"] == 0.08
    assert elec["max"] == 0.32
    assert elec["y_labels"] == ["0.08", "0.32"]
    assert elec["x_labels"] == ["14:00", "20:00"]
    assert elec["bars"] == [
        {"v": 0.14, "c": "#008000"},
        {"v": 0.08, "c": "#00FF00"},
        {"v": 0.27, "c": "#FF8C00"},
        {"v": 0.32, "c": "#EF4444"},
    ]


def test_battery_python_script() -> None:
    sup = _make_supervisor()
    runner = UIRunner(sup)
    device = {
        "mac": "aabbccddeeff",
        "global": {"main": {"widgets": []}, "bars": {}},
        "pages": [
            {
                "id": "energy",
                "main": {
                    "widgets": [
                        {
                            "id": "battery",
                            "type": "canvas",
                            "script": BATTERY_SCRIPT,
                        }
                    ]
                },
            }
        ],
    }

    patches = runner.evaluate_device(device)
    assert len(patches) == 1
    draw_ops = patches[0]["payload"]["widgets"]["battery"]["draw"]
    assert draw_ops == [
        {"op": "rect", "x": 0, "y": 0, "w": 24, "h": 12, "c": "#FFFFFF"},
        {"op": "fill_rect", "x": 24, "y": 3, "w": 2, "h": 6, "c": "#FFFFFF"},
        {"op": "fill_rect", "x": 2, "y": 2, "w": 15, "h": 8, "c": "#22C55E"},
        {"op": "text", "x": 28, "y": 0, "font": 12, "c": "#FFFFFF", "text": "NoM"},
    ]

    # Switching to discharging updates fill width and color in next ui.patch.
    sup.apply_state_changed("sensor.home_battery_soc", {"entity_id": "sensor.home_battery_soc", "state": "50"})
    sup.apply_state_changed("sensor.home_battery_power", {"entity_id": "sensor.home_battery_power", "state": "-400"})
    patches2 = runner.evaluate_device(device)
    assert patches2[0]["payload"]["widgets"]["battery"]["draw"][2] == {
        "op": "fill_rect",
        "x": 2,
        "y": 2,
        "w": 10,
        "h": 8,
        "c": "#F59E0B",
    }


def test_restricted_python_sandbox_and_timeout() -> None:
    sup = _make_supervisor()
    ctx = ScriptContext(sup)

    with pytest.raises(ScriptExecutionError):
        run_restricted_script("import os\nresult = {'x': 1}", ctx)

    with pytest.raises(ScriptExecutionError):
        run_restricted_script("f = open('/etc/passwd')\nresult = {'x': 1}", ctx)

    t0 = time.monotonic()
    with pytest.raises(ScriptTimeoutError):
        run_restricted_script("while True:\n    pass\nresult = {'x': 1}", ctx, timeout_ms=150)
    elapsed_ms = (time.monotonic() - t0) * 1000
    assert elapsed_ms < 1000


def test_media_player_widget_evaluation_and_stat_block_unit_typography() -> None:
    sup = _make_supervisor()
    sup.apply_state_changed(
        "media_player.living_room_speaker",
        {
            "entity_id": "media_player.living_room_speaker",
            "state": "playing",
            "attributes": {
                "media_album_name": "Discovery",
                "media_artist": "Daft Punk",
                "media_title": "Aerodynamic",
                "entity_picture": "https://i.scdn.co/image/cover1",
            },
        },
    )
    runner = UIRunner(sup)
    device = {
        "mac": "aabbccddeeff",
        "global": {"main": {"widgets": []}, "bars": {}},
        "pages": [
            {
                "id": "media",
                "main": {
                    "widgets": [
                        {
                            "id": "w_temp",
                            "type": "stat_block",
                            "label": {"mode": "static", "text": "Outside", "font": "montserrat", "size": 16, "color": "#FF7F00"},
                            "value": {"mode": "entity", "entity_id": "sensor.living_room_temperature", "decimals": 1, "font": "montserrat", "size": 28, "color": "#FFFFFF"},
                            "unit": {"mode": "static", "text": "°C", "font": "montserrat", "size": 16, "color": "#A6A6A6"},
                        },
                        {
                            "id": "media_livingroom",
                            "type": "media_player",
                            "entity_id": "media_player.living_room_speaker",
                            "show_cover": True,
                            "cover_size": 120,
                            "icon_color": "#FF7F00",
                            "text_font": "montserrat",
                            "text_size": 18,
                            "text_color": "#FFFFFF",
                        },
                    ]
                },
            }
        ],
    }

    resolved = runner.evaluate_device_initial(device)
    w_temp = resolved["pages"][0]["main"]["widgets"][0]
    assert w_temp["value"] == {"font": "montserrat", "size": 28, "color": "#FFFFFF", "text": "21.6"}
    assert w_temp["unit"]["text"] == "°C"

    patches = runner.evaluate_device(device)
    assert len(patches) == 1
    mp_patch = patches[0]["payload"]["widgets"]["media_livingroom"]
    assert mp_patch == {
        "state": "playing",
        "state_icon": "mdi_play_24",
        "media_album_name": "Discovery",
        "media_artist": "Daft Punk",
        "media_title": "Aerodynamic",
        "has_cover": True,
        "cover_asset": "media_cover_active",
    }

    # Pausing emits minimal diff with updated state and pause icon.
    sup.apply_state_changed(
        "media_player.living_room_speaker",
        {
            "entity_id": "media_player.living_room_speaker",
            "state": "paused",
            "attributes": {
                "media_album_name": "Discovery",
                "media_artist": "Daft Punk",
                "media_title": "Aerodynamic",
                "entity_picture": "https://i.scdn.co/image/cover1",
            },
        },
    )
    patches2 = runner.evaluate_device(device)
    assert patches2[0]["payload"]["widgets"]["media_livingroom"]["state"] == "paused"
    assert patches2[0]["payload"]["widgets"]["media_livingroom"]["state_icon"] == "mdi_pause_24"


def test_jinja_round_zero_and_negative_precision_omits_dot_zero() -> None:
    sup = _make_supervisor()
    sup.apply_state_changed(
        "sensor.sdm630_sdm230m_total_power",
        {"entity_id": "sensor.sdm630_sdm230m_total_power", "state": "1126.0", "attributes": {}},
    )
    runner = UIRunner(sup)
    assert (
        runner.evaluator.evaluate_field(
            {
                "mode": "template",
                "template": '{{ states("sensor.sdm630_sdm230m_total_power")|float(0)| round(-2)}}',
            }
        )
        == "1100"
    )
    assert (
        runner.evaluator.evaluate_field(
            {
                "mode": "template",
                "template": '{{ states("sensor.sdm630_sdm230m_total_power") | float(0) | round(0) }}',
            }
        )
        == "1126"
    )
    assert (
        runner.evaluator.evaluate_field(
            {
                "mode": "template",
                "template": '{{ states("sensor.sdm630_sdm230m_total_power") | float(0) | round(1) }}',
            }
        )
        == "1126.0"
    )


def test_bar_media_transport_icon_switches_pause_on_playing_and_play_on_paused() -> None:
    from app.storage import collect_icon_ids, compile_ui_config

    sup = _make_supervisor()
    sup.apply_state_changed(
        "media_player.living_room_speaker",
        {"entity_id": "media_player.living_room_speaker", "state": "playing", "attributes": {}},
    )
    runner = UIRunner(sup)
    device = {
        "mac": "aabbccddeeff",
        "config_rev": 1,
        "global": {"main": {"widgets": []}, "bars": {}, "buttons": {}, "leds": {}},
        "pages": [
            {
                "id": "page_4",
                "name": "Music",
                "main": {"widgets": []},
                "bars": {
                    "bar1_r": {
                        "icon": "mdi_play_pause_48",
                        "bindings": {
                            "icon": {
                                "mode": "media_transport",
                                "entity_id": "media_player.living_room_speaker",
                                "playing_icon": "mdi_pause_48",
                                "paused_icon": "mdi_play_48",
                            }
                        },
                    }
                },
                "buttons": {},
                "leds": {},
            }
        ],
    }

    icons = collect_icon_ids(device)
    assert "mdi_pause_48" in icons
    assert "mdi_play_48" in icons

    resolved = runner.evaluate_device_initial(device)
    compiled = compile_ui_config(resolved)
    bar_compiled = compiled["payload"]["pages"][0]["bars"]["bar1_r"]
    assert bar_compiled["icon"] == "mdi_pause_48"
    assert bar_compiled["alt_icons"] == ["mdi_pause_48", "mdi_play_48"]

    # First diff seeds hash as playing -> mdi_pause_48
    patches_init = runner.evaluate_device(device)
    assert patches_init[0]["payload"]["bars"]["bar1_r"] == {"icon": "mdi_pause_48"}

    # Transition to paused emits mdi_play_48
    sup.apply_state_changed(
        "media_player.living_room_speaker",
        {"entity_id": "media_player.living_room_speaker", "state": "paused", "attributes": {}},
    )
    patches_paused = runner.evaluate_device(device)
    assert patches_paused[0]["payload"]["bars"]["bar1_r"] == {"icon": "mdi_play_48"}


def test_inactive_elements_omitted_from_config_patches_and_actions() -> None:
    from app.storage import (
        collect_icon_ids,
        collect_referenced_entity_ids,
        compile_ui_config,
        resolve_button_action,
    )

    sup = _make_supervisor()
    runner = UIRunner(sup)
    device = {
        "mac": "aabbccddeeff",
        "config_rev": 1,
        "global": {
            "main": {
                "widgets": [
                    {
                        "id": "g_disabled",
                        "type": "icon",
                        "icon": "mdi_pine_tree_48",
                        "active": False,
                    }
                ]
            },
            "bars": {
                "bar2_l": {
                    "icon": "mdi_arrow_left_24",
                    "label": "Prev",
                    "active": False,
                },
                "bar2_r": {
                    "icon": "mdi_arrow_right_24",
                    "label": "Next",
                },
            },
            "buttons": {
                "bar1_l": {
                    "short": {
                        "ha_action": {"service": "light.toggle", "target": {"entity_id": "light.fallback"}},
                    }
                },
                "bar2_r": {
                    "short": {"local": "page_next"},
                },
            },
            "leds": {},
        },
        "pages": [
            {
                "id": "home",
                "name": "Home",
                "main": {
                    "widgets": [
                        {
                            "id": "w_active",
                            "type": "stat_block",
                            "label": {"mode": "static", "text": "Inside"},
                            "value": {"mode": "entity", "entity_id": "sensor.living_room_temperature", "decimals": 1},
                        },
                        {
                            "id": "w_xmas",
                            "type": "stat_block",
                            "active": False,
                            "label": {"mode": "static", "text": "Xmas"},
                            "value": {"mode": "entity", "entity_id": "sensor.solar_power"},
                        },
                    ]
                },
                "bars": {
                    "bar1_l": {
                        "active": False,
                        "icon": "mdi_lightbulb_48",
                        "label": {"mode": "entity", "entity_id": "sensor.home_battery_soc"},
                    },
                },
                "buttons": {
                    "bar1_l": {
                        "short": {
                            "active": False,
                            "ha_action": {"service": "light.toggle", "target": {"entity_id": "light.christmas"}},
                        }
                    },
                    "bar2_r": {
                        "short": {
                            "active": False,
                            "local": "page_prev",
                        }
                    },
                },
                "leds": {},
            }
        ],
    }

    # Icons & watched entities skip inactive widgets and inactive bars.
    assert collect_icon_ids(device) == ["mdi_arrow_right_24"]
    assert collect_referenced_entity_ids(device) == {"sensor.living_room_temperature"}

    # Compiled ui.config omits inactive widgets/global bars, blanks inactive page bars, and strips active flag.
    resolved = runner.evaluate_device_initial(device)
    compiled = compile_ui_config(resolved)["payload"]
    assert compiled["global"]["main"]["widgets"] == []
    assert "bar2_l" not in compiled["global"]["bars"]
    assert "bar2_r" in compiled["global"]["bars"]
    assert "active" not in compiled["global"]["bars"]["bar2_r"]

    page_compiled = compiled["pages"][0]
    assert [w["id"] for w in page_compiled["main"]["widgets"]] == ["w_active"]
    assert "active" not in page_compiled["main"]["widgets"][0]
    assert page_compiled["bars"]["bar1_l"] is None
    assert "bar1_l" not in page_compiled["buttons"]
    # Page disabling a gesture that global binds to a local action suppresses fallback with {}.
    assert page_compiled["buttons"]["bar2_r"]["short"] == {}

    # Runner only emits patches for active widgets/bars.
    patches = runner.evaluate_device(device)
    assert len(patches) == 1
    assert patches[0]["payload"] == {
        "page": "home",
        "widgets": {"w_active": {"value": "21.6"}},
    }

    # Server-side button resolution returns None for inactive page override (does not fall through to global).
    assert resolve_button_action(device, "home", "bar1_l", "short") is None
    assert resolve_button_action(device, "home", "bar2_r", "short") is None
