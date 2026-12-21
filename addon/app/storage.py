"""Persistent device configuration storage and ESP32 ui.config compiler."""

from __future__ import annotations

import copy
import json
import logging
import os
import re
import secrets
import shutil
from pathlib import Path
from typing import Any

logger = logging.getLogger(__name__)

from .schema import (
    DEFAULT_FONT_FAMILY,
    DEFAULT_FONT_SIZE,
    DEFAULT_MEDIA_COVER_SIZE,
    DEFAULT_TEXT_COLOR,
    FONT_FAMILIES,
    MAX_MEDIA_COVER_SIZE,
    MEDIA_COVER_ASSET_ID,
    MEDIA_STATE_ICONS,
)

_HEX_COLOR_RE = re.compile(r"^#?[0-9A-Fa-f]{6}$")
_ENTITY_LITERAL_RE = re.compile(r"""['"]([a-z][a-z0-9_]*\.[a-z0-9_]+)['"]""")
_STUDIO_BINDING_KEYS = frozenset(
    {"mode", "entity_id", "decimals", "prefix", "suffix", "fallback", "template"}
)
_SERVER_BUTTON_KEYS = frozenset(
    {"active", "ha_action", "media_action", "media_entity_id", "action", "entity_id"}
)


def is_element_active(item: Any) -> bool:
    """Return True unless a widget, bar slot, or button binding explicitly sets active=False."""
    if not isinstance(item, dict):
        return False
    return item.get("active") is not False


def normalize_hex_color(color: Any, default: str = DEFAULT_TEXT_COLOR) -> str:
    """Normalize a hex color string to uppercase #RRGGBB, falling back to default."""
    if isinstance(color, str):
        cleaned = color.strip()
        if _HEX_COLOR_RE.match(cleaned):
            return "#" + cleaned.lstrip("#").upper()
    return default


def normalize_typography(
    font: Any = None,
    size: Any = None,
    color: Any = None,
    *,
    default_font: str = DEFAULT_FONT_FAMILY,
    default_size: int = DEFAULT_FONT_SIZE,
    default_color: str = DEFAULT_TEXT_COLOR,
) -> dict[str, Any]:
    """Normalize per-element (font, size, color) to the v1.2 embedded typography matrix."""
    raw_font = font
    raw_size = size

    # Backward compatibility: v1.1 stored numeric size inside `font` (e.g., `"font": 20`).
    if isinstance(raw_font, int) and not isinstance(raw_font, bool):
        if raw_size is None:
            raw_size = raw_font
        raw_font = default_font

    family = str(raw_font).strip().lower() if isinstance(raw_font, str) and raw_font.strip() else default_font
    if family not in FONT_FAMILIES:
        family = default_font

    valid_sizes = FONT_FAMILIES[family]
    target_size: int | None = None
    if isinstance(raw_size, (int, float)) and not isinstance(raw_size, bool):
        target_size = int(raw_size)
    elif isinstance(raw_size, str) and raw_size.strip().isdigit():
        target_size = int(raw_size.strip())
    if target_size is None:
        target_size = default_size

    chosen_size = min(valid_sizes, key=lambda s: (abs(s - target_size), s))
    return {
        "font": family,
        "size": chosen_size,
        "color": normalize_hex_color(color, default=default_color),
    }


def compile_text_element(
    field: Any,
    *,
    default_font: str = DEFAULT_FONT_FAMILY,
    default_size: int = DEFAULT_FONT_SIZE,
    default_color: str = DEFAULT_TEXT_COLOR,
    fallback_font: Any = None,
    fallback_size: Any = None,
    fallback_color: Any = None,
) -> dict[str, Any]:
    """Compile a string or BindingSpec/text dict into `{text, font, size, color}`."""
    if isinstance(field, dict):
        text = str(field.get("text", ""))
        typo = normalize_typography(
            font=field.get("font") if field.get("font") is not None else fallback_font,
            size=field.get("size") if field.get("size") is not None else fallback_size,
            color=field.get("color") if field.get("color") is not None else fallback_color,
            default_font=default_font,
            default_size=default_size,
            default_color=default_color,
        )
        return {"text": text, **typo}

    text = "" if field is None else str(field)
    typo = normalize_typography(
        font=fallback_font,
        size=fallback_size,
        color=fallback_color,
        default_font=default_font,
        default_size=default_size,
        default_color=default_color,
    )
    return {"text": text, **typo}


def normalize_mac(mac: str) -> str:
    """Normalize a MAC address to 12 lowercase hexadecimal characters."""
    cleaned = mac.strip().lower().replace(":", "").replace("-", "").replace(".", "")
    if len(cleaned) != 12 or any(ch not in "0123456789abcdef" for ch in cleaned):
        raise ValueError(f"Invalid MAC address: {mac!r}")
    return cleaned


def generate_ws_token() -> str:
    """Generate a 32-character URL-safe shared secret for LAN WebSocket auth."""
    return secrets.token_hex(16)


def default_global_config() -> dict[str, Any]:
    """Return a baseline global layer configuration matching the canonical v1.2 schema."""
    return {
        "brightness": {
            "main": 85,
            "bars": 70,
            "idle_timeout_s": 0,
            "main_dim": 15,
            "bars_dim": 10,
            "led_idle_scale": 0.0,
            "wake_consumes_press": False,
        },
        "main": {
            "widgets": [
                {
                    "id": "g_clock",
                    "type": "clock",
                    "align": "top_left",
                    "x": 8,
                    "y": 4,
                    "fmt": "%H:%M",
                    "font": "montserrat",
                    "size": 18,
                    "color": "#FFFFFF",
                },
                {
                    "id": "g_dots",
                    "type": "page_dots",
                    "align": "top_mid",
                    "x": 0,
                    "y": 10,
                    "active_color": "#38BDF8",
                },
                {
                    "id": "g_link",
                    "type": "status_dot",
                    "align": "top_right",
                    "x": 8,
                    "y": 10,
                },
            ]
        },
        "bars": {},
        "buttons": {},
        "leds": {},
    }


def _strip_ha_actions_from_buttons(
    buttons: dict[str, Any],
    *,
    global_buttons: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Return a deep copy of active button bindings with server-only keys removed."""
    cleaned: dict[str, Any] = {}
    for slot, actions in (buttons or {}).items():
        if not isinstance(actions, dict):
            continue
        slot_clean: dict[str, Any] = {}
        global_slot = (global_buttons or {}).get(slot) if isinstance(global_buttons, dict) else None
        for event_type, cfg in actions.items():
            if not isinstance(cfg, dict):
                continue
            if not is_element_active(cfg):
                # If a page disables a non-double gesture that global binds to a local action,
                # emit an empty object so the ESP32 does not fall back to the global local action.
                global_cfg = global_slot.get(event_type) if isinstance(global_slot, dict) else None
                if (
                    event_type != "double"
                    and isinstance(global_cfg, dict)
                    and is_element_active(global_cfg)
                    and global_cfg.get("local")
                ):
                    slot_clean[event_type] = {}
                continue
            entry = {
                k: copy.deepcopy(v)
                for k, v in cfg.items()
                if k not in _SERVER_BUTTON_KEYS
            }
            slot_clean[event_type] = entry
        if slot_clean:
            cleaned[slot] = slot_clean
    return cleaned


def _compile_widget_for_esp32(widget: dict[str, Any]) -> dict[str, Any]:
    """Compile a single main-display widget into canonical v1.2 ESP32 ui.config form."""
    w_type = str(widget.get("type", ""))
    binding = widget.get("binding") if isinstance(widget.get("binding"), dict) else None

    cleaned: dict[str, Any] = {
        k: copy.deepcopy(v)
        for k, v in widget.items()
        if k not in ("active", "script", "script_source", "binding", "bindings", "entity_picture")
    }

    if w_type in ("stat_block", "icon_stat"):
        if "label" in widget:
            cleaned["label"] = compile_text_element(
                widget["label"],
                default_font="montserrat",
                default_size=16,
                default_color="#FFC800",
            )
        if "value" in widget:
            cleaned["value"] = compile_text_element(
                widget["value"],
                default_font="montserrat",
                default_size=28,
                default_color="#FFFFFF",
            )
        if "unit" in widget and widget["unit"] is not None:
            cleaned["unit"] = compile_text_element(
                widget["unit"],
                default_font="montserrat",
                default_size=16,
                default_color="#A6A6A6",
            )
        if "icon_color" in cleaned:
            cleaned["icon_color"] = normalize_hex_color(cleaned["icon_color"], default="#38BDF8")

    elif w_type == "clock":
        typo = normalize_typography(
            font=widget.get("font"),
            size=widget.get("size"),
            color=widget.get("color"),
            default_font="montserrat",
            default_size=18,
            default_color="#FFFFFF",
        )
        cleaned.update(typo)

    elif w_type == "page_name":
        typo = normalize_typography(
            font=widget.get("font"),
            size=widget.get("size"),
            color=widget.get("color"),
            default_font="montserrat",
            default_size=16,
            default_color="#FFFFFF",
        )
        cleaned.update(typo)

    elif w_type == "icon":
        cleaned["icon_color"] = normalize_hex_color(cleaned.get("icon_color"), default="#FFFFFF")

    elif w_type == "label":
        for key in _STUDIO_BINDING_KEYS:
            cleaned.pop(key, None)
        src_font = widget.get("font") if widget.get("font") is not None else (binding.get("font") if binding else None)
        src_size = widget.get("size") if widget.get("size") is not None else (binding.get("size") if binding else None)
        src_color = widget.get("color") if widget.get("color") is not None else (binding.get("color") if binding else None)
        if "text" not in cleaned and binding is not None:
            cleaned["text"] = str(binding.get("text", ""))
        typo = normalize_typography(
            font=src_font,
            size=src_size,
            color=src_color,
            default_font="montserrat",
            default_size=16,
            default_color="#FFC800",
        )
        cleaned.update(typo)

    elif w_type == "arc_gauge":
        if "color" in widget:
            cleaned["color"] = normalize_hex_color(widget.get("color"), default="#38BDF8")
        if "font" in widget or "size" in widget:
            typo = normalize_typography(
                font=widget.get("font"),
                size=widget.get("size"),
                color=widget.get("text_color") or widget.get("color"),
                default_font="montserrat",
                default_size=14,
                default_color="#FFFFFF",
            )
            cleaned["font"] = typo["font"]
            cleaned["size"] = typo["size"]
        if "label" in widget and widget["label"] is not None:
            cleaned["label"] = compile_text_element(
                widget["label"],
                default_font="montserrat",
                default_size=14,
                default_color="#94A3B8",
            )

    elif w_type == "media_player":
        typo = normalize_typography(
            font=widget.get("text_font", widget.get("font")),
            size=widget.get("text_size", widget.get("size")),
            color=widget.get("text_color", widget.get("color")),
            default_font="montserrat",
            default_size=18,
            default_color="#FFFFFF",
        )
        cleaned.pop("font", None)
        cleaned.pop("size", None)
        cleaned.pop("color", None)
        cleaned["show_cover"] = bool(widget.get("show_cover", True))
        cleaned["show_state"] = bool(widget.get("show_state", True))
        raw_cover_size = widget.get("cover_size", DEFAULT_MEDIA_COVER_SIZE)
        try:
            cover_size = int(raw_cover_size)
        except (TypeError, ValueError):
            cover_size = DEFAULT_MEDIA_COVER_SIZE
        cleaned["cover_size"] = max(16, min(MAX_MEDIA_COVER_SIZE, cover_size))
        cleaned["icon_color"] = normalize_hex_color(widget.get("icon_color"), default="#FFC800")
        cleaned["text_font"] = typo["font"]
        cleaned["text_size"] = typo["size"]
        cleaned["text_color"] = typo["color"]
        if cleaned["show_cover"] and not cleaned.get("cover_asset"):
            cleaned["cover_asset"] = MEDIA_COVER_ASSET_ID
        cleaned["title"] = str(widget.get("title") or widget.get("media_title") or "")
        cleaned["artist"] = str(widget.get("artist") or widget.get("media_artist") or "")
        cleaned["album"] = str(widget.get("album") or widget.get("media_album_name") or "")
        if widget.get("icon") or widget.get("state_icon"):
            cleaned["icon"] = str(widget.get("icon") or widget.get("state_icon") or "")
        cleaned["cover_asset_id"] = (
            str(widget.get("cover_asset_id") or cleaned.get("cover_asset") or MEDIA_COVER_ASSET_ID)
            if cleaned["show_cover"]
            else ""
        )

    elif w_type == "canvas" and isinstance(cleaned.get("draw"), list):
        compiled_ops: list[dict[str, Any]] = []
        for op in cleaned["draw"]:
            if not isinstance(op, dict):
                continue
            op_copy = copy.deepcopy(op)
            if op_copy.get("op") == "text":
                typo = normalize_typography(
                    font=op_copy.get("font"),
                    size=op_copy.get("size"),
                    color=op_copy.get("c", op_copy.get("color")),
                    default_font="montserrat",
                    default_size=14,
                    default_color="#FFFFFF",
                )
                op_copy["font"] = typo["font"]
                op_copy["size"] = typo["size"]
                op_copy["c"] = typo["color"]
            compiled_ops.append(op_copy)
        cleaned["draw"] = compiled_ops

    return cleaned


def _compile_bar_slot_for_esp32(bar_cfg: dict[str, Any]) -> dict[str, Any]:
    """Compile a 160x80 mini-display bar slot into canonical v1.2 ESP32 ui.config form."""
    bindings = bar_cfg.get("bindings") if isinstance(bar_cfg.get("bindings"), dict) else {}
    label_binding = bindings.get("label") if isinstance(bindings.get("label"), dict) else {}
    sub_binding = bindings.get("sub") if isinstance(bindings.get("sub"), dict) else {}

    out: dict[str, Any] = {
        k: copy.deepcopy(v)
        for k, v in bar_cfg.items()
        if k
        not in (
            "active",
            "binding",
            "bindings",
            "script",
            "script_source",
            "label_font",
            "label_size",
            "label_color",
            "sub_font",
            "sub_size",
            "sub_color",
        )
    }

    if "icon_color" in out:
        out["icon_color"] = normalize_hex_color(out["icon_color"], default="#FFFFFF")

    icon_binding = bindings.get("icon")
    if isinstance(icon_binding, dict) and icon_binding.get("mode") == "media_transport":
        alt_icons: list[str] = []
        for candidate in (
            icon_binding.get("playing_icon") or "mdi_pause_48",
            icon_binding.get("paused_icon") or "mdi_play_48",
        ):
            cand_s = str(candidate).strip()
            if cand_s and cand_s not in alt_icons:
                alt_icons.append(cand_s)
        if alt_icons:
            out["alt_icons"] = alt_icons

    if "label" in bar_cfg and bar_cfg["label"] is not None:
        out["label"] = compile_text_element(
            bar_cfg["label"],
            default_font="montserrat",
            default_size=24,
            default_color="#FFFFFF",
            fallback_font=bar_cfg.get("label_font", label_binding.get("font")),
            fallback_size=bar_cfg.get("label_size", label_binding.get("size")),
            fallback_color=bar_cfg.get("label_color", label_binding.get("color")),
        )

    if "sub" in bar_cfg and bar_cfg["sub"] is not None:
        out["sub"] = compile_text_element(
            bar_cfg["sub"],
            default_font="montserrat",
            default_size=18,
            default_color="#FFC800",
            fallback_font=bar_cfg.get("sub_font", sub_binding.get("font")),
            fallback_size=bar_cfg.get("sub_size", sub_binding.get("size")),
            fallback_color=bar_cfg.get("sub_color", sub_binding.get("color")),
        )

    return out


def _strip_layer_for_esp32(
    layer: dict[str, Any],
    *,
    is_page: bool = False,
    global_buttons: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Strip server-only metadata, omit inactive elements, and normalize typography."""
    out: dict[str, Any] = {}
    if "id" in layer:
        out["id"] = layer["id"]
    if "name" in layer:
        out["name"] = layer["name"]
    if "brightness" in layer:
        out["brightness"] = copy.deepcopy(layer["brightness"])
    if "main" in layer and isinstance(layer["main"], dict):
        main_copy = copy.deepcopy(layer["main"])
        widgets = []
        for widget in main_copy.get("widgets", []):
            if isinstance(widget, dict) and is_element_active(widget):
                widgets.append(_compile_widget_for_esp32(widget))
        main_copy["widgets"] = widgets
        out["main"] = main_copy
    if "bars" in layer and isinstance(layer["bars"], dict):
        bars_copy: dict[str, Any] = {}
        for slot, bar_cfg in layer["bars"].items():
            if bar_cfg is None:
                bars_copy[slot] = None
            elif isinstance(bar_cfg, dict):
                if not is_element_active(bar_cfg):
                    # On a page, explicit null blanks any inherited global bar; on global, omit it.
                    if is_page:
                        bars_copy[slot] = None
                    continue
                bars_copy[slot] = _compile_bar_slot_for_esp32(bar_cfg)
        out["bars"] = bars_copy
    if "buttons" in layer:
        out["buttons"] = _strip_ha_actions_from_buttons(
            layer.get("buttons") or {},
            global_buttons=global_buttons if is_page else None,
        )
    if "leds" in layer:
        out["leds"] = copy.deepcopy(layer["leds"])
    return out


def compile_ui_patch_for_esp32(message: dict[str, Any]) -> dict[str, Any]:
    """Ensure ui.patch media_player entries carry both canonical and firmware-expected keys."""
    if message.get("type") != "ui.patch":
        return message
    payload = message.get("payload")
    if not isinstance(payload, dict) or not isinstance(payload.get("widgets"), dict):
        return message

    out = copy.deepcopy(message)
    widgets_out = out["payload"]["widgets"]
    for entry in widgets_out.values():
        if not isinstance(entry, dict):
            continue
        if "media_title" in entry and "title" not in entry:
            entry["title"] = entry["media_title"]
        if "media_artist" in entry and "artist" not in entry:
            entry["artist"] = entry["media_artist"]
        if "media_album_name" in entry and "album" not in entry:
            entry["album"] = entry["media_album_name"]
        if "state_icon" in entry and "icon" not in entry:
            entry["icon"] = entry["state_icon"]
        if ("cover_asset" in entry or "has_cover" in entry) and "cover_asset_id" not in entry:
            cov = entry.get("cover_asset") or (
                MEDIA_COVER_ASSET_ID if entry.get("has_cover") else None
            )
            entry["cover_asset_id"] = cov
    return out


def compile_ui_config(device: dict[str, Any]) -> dict[str, Any]:
    """Compile a device document from /data/devices.json into an ESP32 ui.config message."""
    raw_global = device.get("global") or default_global_config()
    global_buttons = raw_global.get("buttons") if isinstance(raw_global, dict) else None
    payload = {
        "config_rev": int(device.get("config_rev", 1)),
        "global": _strip_layer_for_esp32(raw_global, is_page=False),
        "pages": [
            _strip_layer_for_esp32(page, is_page=True, global_buttons=global_buttons)
            for page in (device.get("pages") or [])
            if isinstance(page, dict)
        ],
    }
    return {
        "v": 1,
        "type": "ui.config",
        "payload": payload,
    }


def collect_icon_ids(device: dict[str, Any]) -> list[str]:
    """Collect unique icon asset_ids referenced by active elements across global and page layers."""
    seen: list[str] = []

    def _add(asset_id: Any) -> None:
        if (
            isinstance(asset_id, str)
            and asset_id
            and asset_id != MEDIA_COVER_ASSET_ID
            and asset_id not in seen
        ):
            seen.append(asset_id)

    layers = [device.get("global") or {}] + list(device.get("pages") or [])
    for layer in layers:
        if not isinstance(layer, dict):
            continue
        bars = layer.get("bars") or {}
        if isinstance(bars, dict):
            for slot_cfg in bars.values():
                if isinstance(slot_cfg, dict) and is_element_active(slot_cfg):
                    _add(slot_cfg.get("icon"))
                    bindings = slot_cfg.get("bindings")
                    if isinstance(bindings, dict):
                        icon_binding = bindings.get("icon")
                        if isinstance(icon_binding, dict) and icon_binding.get("mode") == "media_transport":
                            _add(icon_binding.get("playing_icon") or "mdi_pause_48")
                            _add(icon_binding.get("paused_icon") or "mdi_play_48")
        main = layer.get("main") or {}
        if isinstance(main, dict):
            for widget in main.get("widgets") or []:
                if isinstance(widget, dict) and is_element_active(widget):
                    _add(widget.get("icon"))
                    if widget.get("type") == "media_player":
                        if widget.get("show_state", True):
                            for state_icon in MEDIA_STATE_ICONS.values():
                                _add(state_icon)
                            custom_states = widget.get("state_icons")
                            if isinstance(custom_states, dict):
                                for state_icon in custom_states.values():
                                    _add(state_icon)
                        for line_icon in (
                            "mdi_music_box_20",
                            "mdi_account_music_20",
                            "mdi_music_note_20",
                        ):
                            _add(line_icon)
    return seen


def collect_referenced_entity_ids(device: dict[str, Any]) -> set[str]:
    """Extract all HA entity_ids referenced by active bindings, templates, scripts, and media widgets."""
    found: set[str] = set()

    def _add_entity(val: Any) -> None:
        if isinstance(val, str):
            cleaned = val.strip()
            if "." in cleaned and cleaned[0].isalpha():
                found.add(cleaned)

    def _scan_text(text: Any) -> None:
        if isinstance(text, str) and "." in text:
            for match in _ENTITY_LITERAL_RE.findall(text):
                found.add(match)

    def _scan_binding(spec: Any) -> None:
        if not isinstance(spec, dict):
            return
        _add_entity(spec.get("entity_id"))
        _scan_text(spec.get("template"))

    layers = [device.get("global") or {}] + list(device.get("pages") or [])
    for layer in layers:
        if not isinstance(layer, dict):
            continue
        main = layer.get("main") or {}
        if isinstance(main, dict):
            for widget in main.get("widgets") or []:
                if not isinstance(widget, dict) or not is_element_active(widget):
                    continue
                _add_entity(widget.get("entity_id"))
                _scan_text(widget.get("template"))
                _scan_text(widget.get("script"))
                for key in ("binding", "label", "value", "unit", "icon", "icon_color"):
                    _scan_binding(widget.get(key))
        bars = layer.get("bars") or {}
        if isinstance(bars, dict):
            for slot_cfg in bars.values():
                if not isinstance(slot_cfg, dict) or not is_element_active(slot_cfg):
                    continue
                _scan_text(slot_cfg.get("script"))
                for key in ("label", "sub"):
                    _scan_binding(slot_cfg.get(key))
                bindings = slot_cfg.get("bindings")
                if isinstance(bindings, dict):
                    for key in ("label", "sub", "icon", "icon_color"):
                        _scan_binding(bindings.get(key))
    return found


def collect_media_player_widgets(
    device: dict[str, Any],
    page_id: str | None = None,
) -> list[tuple[str, dict[str, Any]]]:
    """Return `(layer_id, widget)` pairs for active media_player widgets in global and matching pages."""
    found: list[tuple[str, dict[str, Any]]] = []

    global_layer = device.get("global") or {}
    if isinstance(global_layer, dict):
        for w in (global_layer.get("main") or {}).get("widgets") or []:
            if isinstance(w, dict) and is_element_active(w) and w.get("type") == "media_player":
                found.append(("global", w))

    for page in device.get("pages") or []:
        if not isinstance(page, dict):
            continue
        pid = str(page.get("id", ""))
        if page_id is not None and pid != page_id:
            continue
        for w in (page.get("main") or {}).get("widgets") or []:
            if isinstance(w, dict) and is_element_active(w) and w.get("type") == "media_player":
                found.append((pid, w))

    return found


def find_page_media_entity(device: dict[str, Any], page_id: str | None) -> str | None:
    """Resolve the active media_player entity_id on the active page (falling back to global)."""
    if page_id:
        for page in device.get("pages") or []:
            if isinstance(page, dict) and page.get("id") == page_id:
                for w in (page.get("main") or {}).get("widgets") or []:
                    if (
                        isinstance(w, dict)
                        and is_element_active(w)
                        and w.get("type") == "media_player"
                        and w.get("entity_id")
                    ):
                        return str(w["entity_id"])
                break
    for w in ((device.get("global") or {}).get("main") or {}).get("widgets") or []:
        if (
            isinstance(w, dict)
            and is_element_active(w)
            and w.get("type") == "media_player"
            and w.get("entity_id")
        ):
            return str(w["entity_id"])
    return None


def resolve_button_action(
    device: dict[str, Any],
    page_id: str | None,
    slot: str,
    event_type: str,
) -> dict[str, Any] | None:
    """Resolve active page.buttons[slot][event_type] ?? global.buttons[slot][event_type]."""
    if page_id:
        for page in device.get("pages") or []:
            if isinstance(page, dict) and page.get("id") == page_id:
                page_btn = ((page.get("buttons") or {}).get(slot) or {}).get(event_type)
                if isinstance(page_btn, dict):
                    return page_btn if is_element_active(page_btn) else None
                break
    global_btn = (((device.get("global") or {}).get("buttons") or {}).get(slot) or {}).get(event_type)
    if isinstance(global_btn, dict):
        return global_btn if is_element_active(global_btn) else None
    return None


class DeviceStore:
    """Thread-safe JSON file persistence for OpenButton devices."""

    def __init__(self, data_dir: str | Path | None = None) -> None:
        explicit_dir = data_dir or os.environ.get("OPENBUTTON_DATA_DIR")
        if explicit_dir:
            base = Path(explicit_dir)
            self.data_dir = base
            self.icon_cache_dir = base / "icon_cache"
        else:
            ha_config_dir = Path("/config")
            ha_data_dir = Path("/data")
            if ha_config_dir.is_dir() and os.access(ha_config_dir, os.W_OK):
                self.data_dir = ha_config_dir
                self.icon_cache_dir = (
                    ha_data_dir / "icon_cache"
                    if ha_data_dir.is_dir() and os.access(ha_data_dir, os.W_OK)
                    else ha_config_dir / "icon_cache"
                )
                self._migrate_legacy_data_files(ha_data_dir, ha_config_dir)
            else:
                self.data_dir = ha_data_dir
                self.icon_cache_dir = ha_data_dir / "icon_cache"

        self.devices_path = self.data_dir / "devices.json"
        self.settings_path = self.data_dir / "settings.json"
        self._devices: dict[str, dict[str, Any]] = {}
        self._settings: dict[str, Any] = self._default_settings()
        self._load()

    @staticmethod
    def _migrate_legacy_data_files(legacy_dir: Path, target_dir: Path) -> None:
        """One-time copy of devices.json / settings.json from /data to /config (/addon_configs)."""
        for filename in ("devices.json", "settings.json"):
            src = legacy_dir / filename
            dst = target_dir / filename
            if src.is_file() and not dst.exists():
                try:
                    target_dir.mkdir(parents=True, exist_ok=True)
                    tmp = dst.with_suffix(".json.tmp")
                    shutil.copy2(src, tmp)
                    tmp.replace(dst)
                    logger.info("Migrated %s -> %s", src, dst)
                except OSError as exc:
                    logger.warning("Failed migrating %s -> %s: %s", src, dst, exc)

    @staticmethod
    def _default_settings() -> dict[str, Any]:
        return {
            "ha_base_url": "",
            "ha_ws_url": "",
            "ha_token": "",
            "mqtt_host": "",
            "mqtt_port": 1883,
            "mqtt_user": "",
            "mqtt_pass": "",
        }

    def _load(self) -> None:
        if self.devices_path.exists():
            raw = json.loads(self.devices_path.read_text(encoding="utf-8"))
            if isinstance(raw, dict):
                self._devices = raw.get("devices", raw) if "devices" in raw and isinstance(raw["devices"], dict) else raw
        if self.settings_path.exists():
            raw_s = json.loads(self.settings_path.read_text(encoding="utf-8"))
            if isinstance(raw_s, dict):
                merged = self._default_settings()
                for k in merged:
                    if k in raw_s and raw_s[k] is not None:
                        merged[k] = raw_s[k]
                try:
                    merged["mqtt_port"] = int(merged.get("mqtt_port") or 1883)
                except (TypeError, ValueError):
                    merged["mqtt_port"] = 1883
                self._settings = merged

    @staticmethod
    def _mask_secret(secret: str) -> str:
        if not secret:
            return ""
        if len(secret) <= 4:
            return "••••"
        return f"••••{secret[-4:]}"

    def get_settings(self) -> dict[str, Any]:
        return copy.deepcopy(self._settings)

    def get_public_settings(self) -> dict[str, Any]:
        s = self._settings
        ha_tok = str(s.get("ha_token") or "")
        mqtt_pw = str(s.get("mqtt_pass") or "")
        return {
            "ha_base_url": str(s.get("ha_base_url") or ""),
            "ha_ws_url": str(s.get("ha_ws_url") or ""),
            "ha_token_set": bool(ha_tok),
            "ha_token_masked": self._mask_secret(ha_tok),
            "mqtt_host": str(s.get("mqtt_host") or ""),
            "mqtt_port": int(s.get("mqtt_port") or 1883),
            "mqtt_user": str(s.get("mqtt_user") or ""),
            "mqtt_pass_set": bool(mqtt_pw),
            "mqtt_pass_masked": self._mask_secret(mqtt_pw),
        }

    def update_settings(
        self,
        *,
        ha_base_url: str | None = None,
        ha_ws_url: str | None = None,
        ha_token: str | None = None,
        clear_ha_token: bool = False,
        mqtt_host: str | None = None,
        mqtt_port: int | None = None,
        mqtt_user: str | None = None,
        mqtt_pass: str | None = None,
        clear_mqtt_pass: bool = False,
    ) -> dict[str, Any]:
        next_s = copy.deepcopy(self._settings)
        if ha_base_url is not None:
            next_s["ha_base_url"] = ha_base_url.strip().rstrip("/")
        if ha_ws_url is not None:
            next_s["ha_ws_url"] = ha_ws_url.strip().rstrip("/")
        if clear_ha_token:
            next_s["ha_token"] = ""
        elif ha_token is not None and ha_token.strip():
            next_s["ha_token"] = ha_token.strip()

        if mqtt_host is not None:
            next_s["mqtt_host"] = mqtt_host.strip()
        if mqtt_port is not None:
            if mqtt_port < 1 or mqtt_port > 65535:
                raise ValueError(f"Invalid mqtt_port: {mqtt_port}")
            next_s["mqtt_port"] = int(mqtt_port)
        if mqtt_user is not None:
            next_s["mqtt_user"] = mqtt_user.strip()
        if clear_mqtt_pass:
            next_s["mqtt_pass"] = ""
        elif mqtt_pass is not None and mqtt_pass != "":
            next_s["mqtt_pass"] = mqtt_pass

        self.data_dir.mkdir(parents=True, exist_ok=True)
        tmp_path = self.settings_path.with_suffix(".json.tmp")
        tmp_path.write_text(json.dumps(next_s, indent=2), encoding="utf-8")
        tmp_path.replace(self.settings_path)
        self._settings = next_s
        return copy.deepcopy(next_s)

    def save(self) -> None:
        """Persist current devices dictionary atomically."""
        self.data_dir.mkdir(parents=True, exist_ok=True)
        tmp_path = self.devices_path.with_suffix(".json.tmp")
        tmp_path.write_text(
            json.dumps({"devices": self._devices}, indent=2, sort_keys=False),
            encoding="utf-8",
        )
        tmp_path.replace(self.devices_path)

    def list_devices(self) -> list[dict[str, Any]]:
        return [copy.deepcopy(d) for d in self._devices.values()]

    def get_device(self, mac: str) -> dict[str, Any] | None:
        norm = normalize_mac(mac)
        dev = self._devices.get(norm)
        return copy.deepcopy(dev) if dev is not None else None

    def get_device_readonly(self, mac: str) -> dict[str, Any] | None:
        """Return the internal device dict without deepcopy for read-only hot paths."""
        norm = normalize_mac(mac)
        return self._devices.get(norm)

    def upsert_device(
        self,
        mac: str,
        name: str | None = None,
        ws_token: str | None = None,
        board: str | None = None,
        bar_count: int | None = None,
        global_cfg: dict[str, Any] | None = None,
        pages: list[dict[str, Any]] | None = None,
        bump_rev: bool = True,
    ) -> dict[str, Any]:
        """Create or update a device record and persist to disk."""
        norm = normalize_mac(mac)
        existing = self._devices.get(norm)
        if existing is None:
            record: dict[str, Any] = {
                "mac": norm,
                "name": name or f"OpenButton {norm[-4:].upper()}",
                "ws_token": ws_token or generate_ws_token(),
                "board": board or "v2",
                "firmware_version": "0.0.0",
                "bar_count": bar_count if bar_count is not None else 2,
                "mcp_addrs": [],
                "config_rev": 1,
                "global": copy.deepcopy(global_cfg) if global_cfg is not None else default_global_config(),
                "pages": copy.deepcopy(pages) if pages is not None else [],
            }
            self._devices[norm] = record
        else:
            record = copy.deepcopy(existing)
            if name is not None:
                record["name"] = name
            if ws_token is not None:
                record["ws_token"] = ws_token
            if board is not None:
                record["board"] = board
            if bar_count is not None:
                record["bar_count"] = bar_count
            if global_cfg is not None:
                record["global"] = copy.deepcopy(global_cfg)
            if pages is not None:
                record["pages"] = copy.deepcopy(pages)
            if bump_rev and (global_cfg is not None or pages is not None):
                record["config_rev"] = int(record.get("config_rev", 1)) + 1
            self._devices[norm] = record

        self.save()
        return copy.deepcopy(self._devices[norm])

    def update_hello_metadata(
        self,
        mac: str,
        board: str | None = None,
        firmware_version: str | None = None,
        bar_count: int | None = None,
        mcp_addrs: list[int] | None = None,
    ) -> dict[str, Any] | None:
        norm = normalize_mac(mac)
        dev = self._devices.get(norm)
        if dev is None:
            return None
        if board is not None:
            dev["board"] = board
        if firmware_version is not None:
            dev["firmware_version"] = firmware_version
        if bar_count is not None:
            dev["bar_count"] = bar_count
        if mcp_addrs is not None:
            dev["mcp_addrs"] = list(mcp_addrs)
        self.save()
        return copy.deepcopy(dev)

    def delete_device(self, mac: str) -> bool:
        norm = normalize_mac(mac)
        if norm in self._devices:
            del self._devices[norm]
            self.save()
            return True
        return False

    def verify_ws_token(self, mac: str, token: str | None) -> bool:
        if not token:
            return False
        try:
            norm = normalize_mac(mac)
        except ValueError:
            return False
        dev = self._devices.get(norm)
        if dev is None:
            return False
        expected = dev.get("ws_token", "")
        return bool(expected) and secrets.compare_digest(str(expected), str(token))
