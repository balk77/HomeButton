"""Tests for OBIC binary icon packing and CairoSVG + Pillow rasterization."""

from __future__ import annotations

import io
import struct
from pathlib import Path

import httpx
import pytest
from PIL import Image

from app.icons import (
    FORMAT_A8,
    FORMAT_RGB565,
    FORMAT_RGB565A8,
    OBIC_HEADER_STRUCT,
    OBIC_MAGIC,
    IconManager,
    fetch_media_cover_obic,
    image_bytes_to_media_cover_obic,
    pack_obic,
    rasterize_svg_to_obic,
    resolve_entity_picture_url,
    unpack_obic,
)

SAMPLE_SVG = (
    '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="24" height="24">'
    '<rect x="2" y="2" width="20" height="20" fill="#FF0000"/>'
    "</svg>"
)


def test_obic_header_layout_and_packing_a8() -> None:
    pixels = bytes([0xFF] * (16 * 16))
    frame = pack_obic("mdi_solar_power_48", 16, 16, FORMAT_A8, pixels)

    assert OBIC_HEADER_STRUCT.size == 41
    assert len(frame) == 41 + 256
    assert frame[:4] == OBIC_MAGIC

    magic, raw_id, w, h, fmt = OBIC_HEADER_STRUCT.unpack_from(frame, 0)
    assert magic == b"OBIC"
    assert len(raw_id) == 32
    assert raw_id.startswith(b"mdi_solar_power_48\x00")
    assert w == 16
    assert h == 16
    assert fmt == FORMAT_A8

    asset_id, uw, uh, ufmt, upixels = unpack_obic(frame)
    assert (asset_id, uw, uh, ufmt) == ("mdi_solar_power_48", 16, 16, FORMAT_A8)
    assert upixels == pixels


def test_obic_packing_rgb565a8_and_validation() -> None:
    # 2x2 solid green (0, 255, 0) -> RGB565 = 0x07E0, alpha = 0x80
    rgb565_plane = struct.pack("<HHHH", 0x07E0, 0x07E0, 0x07E0, 0x07E0)
    alpha_plane = bytes([0x80, 0x80, 0x80, 0x80])
    frame = pack_obic("test_rgb", 2, 2, FORMAT_RGB565A8, rgb565_plane + alpha_plane)

    assert len(frame) == 41 + (2 * 2 * 3)
    asset_id, w, h, fmt, upixels = unpack_obic(frame)
    assert (asset_id, w, h, fmt) == ("test_rgb", 2, 2, FORMAT_RGB565A8)
    assert upixels[:8] == rgb565_plane
    assert upixels[8:] == alpha_plane

    with pytest.raises(ValueError):
        pack_obic("a" * 33, 2, 2, FORMAT_A8, b"\x00" * 4)

    with pytest.raises(ValueError):
        pack_obic("bad_len", 4, 4, FORMAT_A8, b"\x00" * 3)


def test_cairosvg_rasterization_a8_and_rgb565a8() -> None:
    frame_a8 = rasterize_svg_to_obic("rect_a8", SAMPLE_SVG, width=24, height=24, fmt=FORMAT_A8)
    asset_id, w, h, fmt, pixels_a8 = unpack_obic(frame_a8)
    assert (asset_id, w, h, fmt) == ("rect_a8", 24, 24, FORMAT_A8)
    assert len(pixels_a8) == 24 * 24
    # Center pixel inside red square is opaque (255); corner pixel (0, 0) is transparent (0).
    assert pixels_a8[0] == 0
    assert pixels_a8[12 * 24 + 12] == 255

    frame_rgb = rasterize_svg_to_obic(
        "rect_rgb", SAMPLE_SVG, width=24, height=24, fmt=FORMAT_RGB565A8
    )
    asset_id, w, h, fmt, pixels_rgb = unpack_obic(frame_rgb)
    assert (asset_id, w, h, fmt) == ("rect_rgb", 24, 24, FORMAT_RGB565A8)
    assert len(pixels_rgb) == 24 * 24 * 3

    center_idx = 12 * 24 + 12
    rgb565_val = struct.unpack_from("<H", pixels_rgb, center_idx * 2)[0]
    # Pure red #FF0000 in RGB565 is 0xF800
    assert rgb565_val == 0xF800
    alpha_offset = 24 * 24 * 2
    assert pixels_rgb[alpha_offset + center_idx] == 255
    assert pixels_rgb[alpha_offset] == 0


def test_icon_manager_disk_cache(tmp_path: Path) -> None:
    mgr = IconManager(tmp_path / "icon_cache")
    frame = mgr.register_svg("mdi_test_24", SAMPLE_SVG, width=24, height=24, fmt=FORMAT_A8)
    assert mgr.has_icon("mdi_test_24")
    assert mgr.get_obic("mdi_test_24") == frame

    with pytest.raises(ValueError):
        mgr.get_obic("../escape")


def test_media_cover_rgb565_center_crop_and_byte_swap() -> None:
    # Create a 240x160 rectangular pure-red PNG; center-crop + resize should produce 120x120 RGB565.
    img = Image.new("RGB", (240, 160), (255, 0, 0))
    buf = io.BytesIO()
    img.save(buf, format="PNG")

    frame = image_bytes_to_media_cover_obic(buf.getvalue(), cover_size=120)
    asset_id, w, h, fmt, pixels = unpack_obic(frame)

    assert asset_id == "media_cover_active"
    assert (w, h) == (120, 120)
    assert fmt == FORMAT_RGB565 == 0x02
    assert len(frame) == 41 + 120 * 120 * 2
    assert len(pixels) == 120 * 120 * 2
    # Pure red (255,0,0) = 0xF800 -> byte-swapped (big-endian) bytes 0xF8, 0x00.
    assert pixels[:2] == b"\xf8\x00"


@pytest.mark.asyncio
async def test_fetch_media_cover_obic_handles_https_and_ha_paths() -> None:
    assert resolve_entity_picture_url("https://i.scdn.co/image/abc") == (
        "https://i.scdn.co/image/abc",
        False,
    )
    assert resolve_entity_picture_url("/api/media_player_proxy/media_player.spotify?token=1") == (
        "http://supervisor/core/api/media_player_proxy/media_player.spotify?token=1",
        True,
    )

    img = Image.new("RGB", (200, 200), (0, 255, 0))
    buf = io.BytesIO()
    img.save(buf, format="JPEG")
    jpeg_bytes = buf.getvalue()

    captured_headers: dict[str, str] = {}

    def handler(request: httpx.Request) -> httpx.Response:
        captured_headers.update(dict(request.headers))
        return httpx.Response(200, content=jpeg_bytes)

    transport = httpx.MockTransport(handler)
    async with httpx.AsyncClient(transport=transport) as client:
        frame = await fetch_media_cover_obic(
            "/api/media_player_proxy/media_player.spotify?token=xyz",
            cover_size=120,
            supervisor_url="http://supervisor",
            supervisor_token="sup-token",
            client=client,
        )

    assert captured_headers.get("authorization") == "Bearer sup-token"
    asset_id, w, h, fmt, pixels = unpack_obic(frame)
    assert (asset_id, w, h, fmt) == ("media_cover_active", 120, 120, FORMAT_RGB565)
    assert len(pixels) == 120 * 120 * 2


def test_builtin_mdi_icons_rasterize_at_requested_size(tmp_path) -> None:
    from app.icons import IconManager, default_placeholder_svg

    mgr = IconManager(tmp_path / "icons")
    fallback_svg = default_placeholder_svg(48, asset_id="nonexistent_icon_48")
    assert "<circle" in fallback_svg

    for asset_id in (
        "mdi_play_pause_48",
        "mdi_skip_previous_48",
        "mdi_skip_next_48",
        "mdi_volume_minus_48",
        "mdi_volume_plus_48",
        "mdi_lightbulb_48",
    ):
        svg = default_placeholder_svg(48, asset_id=asset_id)
        assert "<path" in svg
        frame = mgr.ensure_icon(asset_id)
        unpacked_id, w, h, fmt, pixels = unpack_obic(frame)
        assert unpacked_id == asset_id
        assert (w, h, fmt) == (48, 48, FORMAT_A8)
        assert len(pixels) == 48 * 48
