"""Canonical v1.2 JSON Schema definitions and typography/media constants for OpenButton Studio."""

from __future__ import annotations

from typing import Any

SCHEMA_VERSION = "1.2.0"

# Embedded LVGL 9 typography matrix (whitepaper v1.2)
FONT_FAMILIES: dict[str, tuple[int, ...]] = {
    "montserrat": (14, 16, 18, 24, 28),
    "7segment": (24, 64),
}

DEFAULT_FONT_FAMILY = "montserrat"
DEFAULT_FONT_SIZE = 16
DEFAULT_TEXT_COLOR = "#FFFFFF"

MEDIA_COVER_ASSET_ID = "media_cover_active"
MAX_MEDIA_COVER_SIZE = 120
DEFAULT_MEDIA_COVER_SIZE = 120

MEDIA_STATE_ICONS: dict[str, str] = {
    "playing": "mdi_play_24",
    "paused": "mdi_pause_24",
    "idle": "mdi_stop_24",
    "off": "mdi_power_24",
    "standby": "mdi_power_24",
    "buffering": "mdi_loading_24",
    "unavailable": "mdi_power_24",
    "unknown": "mdi_stop_24",
}

MEDIA_ACTION_SERVICE_MAP: dict[str, str] = {
    "media_play_pause": "media_player.media_play_pause",
    "media_next": "media_player.media_next_track",
    "media_prev": "media_player.media_previous_track",
    "media_vol_up": "media_player.volume_up",
    "media_vol_down": "media_player.volume_down",
    "media_toggle": "media_player.toggle",
}

_HEX_COLOR_PATTERN = "^#[0-9A-Fa-f]{6}$"

_TYPOGRAPHY_FONT_SCHEMA: dict[str, Any] = {
    "type": "string",
    "enum": list(FONT_FAMILIES.keys()),
}

_TYPOGRAPHY_SIZE_SCHEMA: dict[str, Any] = {
    "type": "integer",
    "enum": sorted({sz for sizes in FONT_FAMILIES.values() for sz in sizes}),
}

_TYPOGRAPHY_COLOR_SCHEMA: dict[str, Any] = {
    "type": "string",
    "pattern": _HEX_COLOR_PATTERN,
}

_TEXT_ELEMENT_SCHEMA: dict[str, Any] = {
    "type": "object",
    "properties": {
        "text": {"type": "string"},
        "font": _TYPOGRAPHY_FONT_SCHEMA,
        "size": _TYPOGRAPHY_SIZE_SCHEMA,
        "color": _TYPOGRAPHY_COLOR_SCHEMA,
        "mode": {"type": "string", "enum": ["static", "entity", "template"]},
        "entity_id": {"type": "string"},
        "decimals": {"type": "integer", "minimum": 0, "maximum": 6},
        "prefix": {"type": "string"},
        "suffix": {"type": "string"},
        "fallback": {"type": "string"},
        "template": {"type": "string"},
    },
    "allOf": [
        {
            "if": {"properties": {"font": {"const": "montserrat"}}, "required": ["font"]},
            "then": {"properties": {"size": {"enum": list(FONT_FAMILIES["montserrat"])}}},
        },
        {
            "if": {"properties": {"font": {"const": "7segment"}}, "required": ["font"]},
            "then": {"properties": {"size": {"enum": list(FONT_FAMILIES["7segment"])}}},
        },
    ],
}

_BAR_SLOT_SCHEMA: dict[str, Any] = {
    "type": ["object", "null"],
    "properties": {
        "active": {"type": "boolean"},
        "icon": {"type": "string"},
        "icon_color": _TYPOGRAPHY_COLOR_SCHEMA,
        "label": {"oneOf": [{"type": "string"}, _TEXT_ELEMENT_SCHEMA]},
        "sub": {"oneOf": [{"type": "string"}, _TEXT_ELEMENT_SCHEMA]},
        "label_font": _TYPOGRAPHY_FONT_SCHEMA,
        "label_size": _TYPOGRAPHY_SIZE_SCHEMA,
        "label_color": _TYPOGRAPHY_COLOR_SCHEMA,
        "sub_font": _TYPOGRAPHY_FONT_SCHEMA,
        "sub_size": _TYPOGRAPHY_SIZE_SCHEMA,
        "sub_color": _TYPOGRAPHY_COLOR_SCHEMA,
        "bindings": {
            "type": "object",
            "properties": {
                "label": _TEXT_ELEMENT_SCHEMA,
                "sub": _TEXT_ELEMENT_SCHEMA,
                "icon": _TEXT_ELEMENT_SCHEMA,
                "icon_color": _TEXT_ELEMENT_SCHEMA,
            },
        },
    },
}

_BUTTON_ACTION_SCHEMA: dict[str, Any] = {
    "type": "object",
    "properties": {
        "active": {"type": "boolean"},
        "local": {"type": "string", "enum": ["page_prev", "page_next", "page_goto"]},
        "target": {"type": "string"},
        "feedback_led": {
            "type": "array",
            "items": {"type": "integer", "minimum": 0, "maximum": 12},
        },
        "flash_color": _TYPOGRAPHY_COLOR_SCHEMA,
        "media_action": {"type": "string", "enum": list(MEDIA_ACTION_SERVICE_MAP.keys())},
        "media_entity_id": {"type": "string"},
        "ha_action": {
            "type": "object",
            "properties": {
                "service": {"type": "string"},
                "target": {"type": "object"},
                "data": {"type": "object"},
            },
            "required": ["service"],
        },
    },
}

_WIDGET_BASE_PROPS: dict[str, Any] = {
    "id": {"type": "string", "minLength": 1},
    "active": {"type": "boolean"},
    "type": {
        "type": "string",
        "enum": [
            "stat_block",
            "icon_stat",
            "bar_graph",
            "arc_gauge",
            "clock",
            "label",
            "icon",
            "divider",
            "page_dots",
            "page_name",
            "status_dot",
            "canvas",
            "media_player",
        ],
    },
    "align": {
        "type": "string",
        "enum": [
            "top_left",
            "top_mid",
            "top_right",
            "center",
            "bottom_left",
            "bottom_mid",
            "bottom_right",
        ],
    },
    "x": {"type": "integer"},
    "y": {"type": "integer"},
    "w": {"type": "integer"},
    "h": {"type": "integer"},
    "gap": {"type": "integer"},
    "fmt": {"type": "string"},
    "font": _TYPOGRAPHY_FONT_SCHEMA,
    "size": _TYPOGRAPHY_SIZE_SCHEMA,
    "color": _TYPOGRAPHY_COLOR_SCHEMA,
    "active_color": _TYPOGRAPHY_COLOR_SCHEMA,
    "text": {"type": "string"},
    "icon": {"type": "string"},
    "icon_color": _TYPOGRAPHY_COLOR_SCHEMA,
    "label": {"oneOf": [{"type": "string"}, _TEXT_ELEMENT_SCHEMA]},
    "value": {"oneOf": [{"type": "string"}, {"type": "number"}, _TEXT_ELEMENT_SCHEMA]},
    "unit": {"oneOf": [{"type": "string"}, _TEXT_ELEMENT_SCHEMA]},
    "binding": _TEXT_ELEMENT_SCHEMA,
    # media_player fields
    "entity_id": {"type": "string"},
    "show_cover": {"type": "boolean"},
    "cover_size": {"type": "integer", "minimum": 16, "maximum": MAX_MEDIA_COVER_SIZE},
    "text_font": _TYPOGRAPHY_FONT_SCHEMA,
    "text_size": _TYPOGRAPHY_SIZE_SCHEMA,
    "text_color": _TYPOGRAPHY_COLOR_SCHEMA,
    "state": {"type": "string"},
    "state_icon": {"type": "string"},
    "media_album_name": {"type": "string"},
    "media_artist": {"type": "string"},
    "media_title": {"type": "string"},
    "has_cover": {"type": "boolean"},
    "cover_asset": {"type": "string"},
    # bar_graph & canvas fields
    "bar_w": {"type": "integer"},
    "min_bar_h": {"type": "integer"},
    "show_ticks": {"type": "boolean"},
    "min": {"type": "number"},
    "max": {"type": "number"},
    "y_labels": {"type": "array", "items": {"type": "string"}},
    "x_labels": {"type": "array", "items": {"type": "string"}},
    "bars": {
        "type": "array",
        "items": {
            "type": "object",
            "properties": {
                "v": {"type": "number"},
                "c": _TYPOGRAPHY_COLOR_SCHEMA,
            },
            "required": ["v", "c"],
        },
    },
    "draw": {
        "type": "array",
        "items": {
            "type": "object",
            "properties": {
                "op": {"type": "string", "enum": ["rect", "fill_rect", "line", "text"]},
                "x": {"type": "integer"},
                "y": {"type": "integer"},
                "w": {"type": "integer"},
                "h": {"type": "integer"},
                "x2": {"type": "integer"},
                "y2": {"type": "integer"},
                "c": _TYPOGRAPHY_COLOR_SCHEMA,
                "font": _TYPOGRAPHY_FONT_SCHEMA,
                "size": _TYPOGRAPHY_SIZE_SCHEMA,
                "text": {"type": "string"},
            },
            "required": ["op", "x", "y"],
        },
    },
    "script": {"type": "string"},
}

_LAYER_SCHEMA: dict[str, Any] = {
    "type": "object",
    "properties": {
        "id": {"type": "string"},
        "name": {"type": "string"},
        "brightness": {
            "type": "object",
            "properties": {
                "main": {"type": "integer", "minimum": 0, "maximum": 100},
                "bars": {"type": "integer", "minimum": 0, "maximum": 100},
                "idle_timeout_s": {"type": "integer", "minimum": 0},
                "main_dim": {"type": "integer", "minimum": 0, "maximum": 100},
                "bars_dim": {"type": "integer", "minimum": 0, "maximum": 100},
                "led_idle_scale": {"type": "number", "minimum": 0.0, "maximum": 1.0},
                "wake_consumes_press": {"type": "boolean"},
            },
        },
        "main": {
            "type": "object",
            "properties": {
                "bg": _TYPOGRAPHY_COLOR_SCHEMA,
                "widgets": {
                    "type": "array",
                    "items": {
                        "type": "object",
                        "properties": _WIDGET_BASE_PROPS,
                        "required": ["id", "type"],
                    },
                },
            },
        },
        "bars": {
            "type": "object",
            "additionalProperties": _BAR_SLOT_SCHEMA,
        },
        "buttons": {
            "type": "object",
            "additionalProperties": {
                "type": "object",
                "properties": {
                    "short": _BUTTON_ACTION_SCHEMA,
                    "long": _BUTTON_ACTION_SCHEMA,
                    "double": _BUTTON_ACTION_SCHEMA,
                },
            },
        },
        "leds": {
            "type": "object",
            "additionalProperties": _TYPOGRAPHY_COLOR_SCHEMA,
        },
    },
}

UI_CONFIG_JSON_SCHEMA: dict[str, Any] = {
    "$schema": "https://json-schema.org/draft/2020-12/schema",
    "$id": "https://openbutton.local/schemas/ui-config-v1.2.json",
    "title": "OpenButton ui.config Schema (v1.2)",
    "type": "object",
    "properties": {
        "v": {"type": "integer", "const": 1},
        "type": {"type": "string", "const": "ui.config"},
        "payload": {
            "type": "object",
            "properties": {
                "config_rev": {"type": "integer", "minimum": 1},
                "global": _LAYER_SCHEMA,
                "pages": {
                    "type": "array",
                    "items": _LAYER_SCHEMA,
                },
            },
            "required": ["config_rev", "global", "pages"],
        },
    },
    "required": ["v", "type", "payload"],
    "$defs": {
        "font_families": FONT_FAMILIES,
        "media_actions": list(MEDIA_ACTION_SERVICE_MAP.keys()),
        "text_element": _TEXT_ELEMENT_SCHEMA,
        "bar_slot": _BAR_SLOT_SCHEMA,
        "button_action": _BUTTON_ACTION_SCHEMA,
        "layer": _LAYER_SCHEMA,
    },
}
