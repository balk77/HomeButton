"""SVG/MDI rasterizer, OBIC binary frame packer, and live Media Player album art pipeline."""

from __future__ import annotations

import io
import logging
import re
import struct
from pathlib import Path
from typing import Any, Tuple

import cairosvg
import httpx
from PIL import Image

from .schema import DEFAULT_MEDIA_COVER_SIZE, MAX_MEDIA_COVER_SIZE, MEDIA_COVER_ASSET_ID
from .storage import collect_media_player_widgets

logger = logging.getLogger(__name__)

OBIC_MAGIC = b"OBIC"
OBIC_HEADER_STRUCT = struct.Struct("<4s32sHHB")  # 4 + 32 + 2 + 2 + 1 = 41 bytes
FORMAT_A8 = 0x01        # LVGL A8 alpha mask (w * h bytes, tintable)
FORMAT_RGB565 = 0x02    # Byte-swapped RGB565 (w * h * 2 bytes, full-color album art)
FORMAT_RGB565A8 = 0x03  # RGB565 + A8 plane (w * h * 3 bytes, multi-color SVG icons)

_SAFE_ID_RE = re.compile(r"^[A-Za-z0-9_.-]{1,32}$")
_SIZE_SUFFIX_RE = re.compile(r"_(\d+)$")

_BUILTIN_MDI_PATHS: dict[str, str] = {
    "mdi_solar_power_48": "M4 17H20V19H4V17M6.34 15L4.93 13.59L6.34 12.17L7.76 13.59L6.34 15M12 7C9.79 7 8 8.79 8 11H16C16 8.79 14.21 7 12 7M12 2L13 5H11L12 2M19.07 13.59L17.66 15L16.24 13.59L17.66 12.17L19.07 13.59M2 20H22V22H2V20Z",
    "mdi_battery_charging_48": "M16.67 4H15V2H9V4H7.33A1.33 1.33 0 0 0 6 5.33V20.67A1.33 1.33 0 0 0 7.33 22H16.67A1.33 1.33 0 0 0 18 20.67V5.33A1.33 1.33 0 0 0 16.67 4M11 20V14.5H9L13 7V12.5H15L11 20Z",
    "mdi_arrow_left_24": "M20 11V13H8L13.5 18.5L12.08 19.92L4.16 12L12.08 4.08L13.5 5.5L8 11H20Z",
    "mdi_arrow_right_24": "M4 11V13H16L10.5 18.5L11.92 19.92L19.84 12L11.92 4.08L10.5 5.5L16 11H4Z",
    "mdi_lightbulb_24": "M12 2A7 7 0 0 0 5 9C5 11.38 6.19 13.47 8 14.74V17A1 1 0 0 0 9 18H15A1 1 0 0 0 16 17V14.74C17.81 13.47 19 11.38 19 9A7 7 0 0 0 12 2M9 21A1 1 0 0 0 10 22H14A1 1 0 0 0 15 21V20H9V21Z",
    "mdi_thermometer_24": "M15 13V5A3 3 0 0 0 9 5V13A5 5 0 1 0 15 13M12 4A1 1 0 0 1 13 5V8H11V5A1 1 0 0 1 12 4Z",
    "mdi_home_24": "M10 20V14H14V20H19V12H22L12 3L2 12H5V20H10Z",
    "mdi_flash_24": "M7 2V13H10V22L17 10H13L17 2H7Z",
    "mdi_power_plug_24": "M16 7V3H14V7H10V3H8V7C7 7 6 8 6 9V14.5L9.5 18V21H14.5V18L18 14.5V9C18 8 17 7 16 7Z",
    "mdi_fan_24": "M12 11A1 1 0 0 0 11 12A1 1 0 0 0 12 13A1 1 0 0 0 13 12A1 1 0 0 0 12 11M12.5 2C17 2 17.11 5.57 14.75 6.75C13.76 7.24 13.32 8.29 13.13 9.22C13.61 9.42 14.03 9.73 14.35 10.13C18.05 8.13 22 9.41 22 12.5C22 17 18.43 17.11 17.25 14.75C16.76 13.76 15.71 13.32 14.78 13.13C14.58 13.61 14.27 14.03 13.87 14.35C15.87 18.05 14.59 22 11.5 22C7 22 6.89 18.43 9.25 17.25C10.24 16.76 10.68 15.71 10.87 14.78C10.39 14.58 9.97 14.27 9.65 13.87C5.95 15.87 2 14.59 2 11.5C2 7 5.57 6.89 6.75 9.25C7.24 10.24 8.29 10.68 9.22 10.87C9.42 10.39 9.73 9.97 10.13 9.65C8.13 5.95 9.41 2 12.5 2Z",
    "mdi_cctv_24": "M17 10.5V7A1 1 0 0 0 16 6H4A1 1 0 0 0 3 7V17A1 1 0 0 0 4 18H16A1 1 0 0 0 17 17V13.5L21 17.5V6.5L17 10.5Z",
    "mdi_water_24": "M12 20A6 6 0 0 1 6 14C6 10 12 3.25 12 3.25C12 3.25 18 10 18 14A6 6 0 0 1 12 20Z",
    "mdi_lock_24": "M12 17A2 2 0 0 0 14 15A2 2 0 0 0 12 13A2 2 0 0 0 10 15A2 2 0 0 0 12 17M18 8A2 2 0 0 1 20 10V20A2 2 0 0 1 18 22H6A2 2 0 0 1 4 20V10C4 8.89 4.9 8 6 8H7V6A5 5 0 0 1 12 1A5 5 0 0 1 17 6V8H18M12 3A3 3 0 0 0 9 6V8H15V6A3 3 0 0 0 12 3Z",
    "mdi_play_24": "M8 5.14V19.14L19 12.14L8 5.14Z",
    "mdi_pause_24": "M14 19H18V5H14M6 19H10V5H6V19Z",
    "mdi_stop_24": "M18 18H6V6H18V18Z",
    "mdi_play_pause_24": "M3 5V19L11 12M13 19H16V5H13M18 5V19H21V5",
    "mdi_skip_previous_24": "M6 18V6H8V18H6M9.5 12L18 6V18L9.5 12Z",
    "mdi_skip_next_24": "M16 18H18V6H16M6 18L14.5 12L6 6V18Z",
    "mdi_volume_minus_24": "M3 9H7L12 4V20L7 15H3V9M14 11H22V13H14V11Z",
    "mdi_volume_plus_24": "M3 9H7L12 4V20L7 15H3V9M14 11H17V8H19V11H22V13H19V16H17V13H14V11Z",
    "mdi_power_24": "M16.56 5.44L15.11 6.89C16.84 7.94 18 9.83 18 12A6 6 0 0 1 12 18A6 6 0 0 1 6 12C6 9.83 7.16 7.94 8.88 6.88L7.44 5.44C5.36 6.88 4 9.28 4 12A8 8 0 0 0 12 20A8 8 0 0 0 20 12C20 9.28 18.64 6.88 16.56 5.44M13 3H11V13H13V3Z",
    "mdi_loading_24": "M12 4V2A10 10 0 0 0 2 12H4A8 8 0 0 1 12 4Z",
    "mdi_chevron_left_30": "M15.41 16.58L10.83 12L15.41 7.41L14 6L8 12L14 18L15.41 16.58Z",
    "mdi_chevron_right_30": "M8.59 16.58L13.17 12L8.59 7.41L10 6L16 12L10 18L8.59 16.58Z",
    "mdi_music_notes_48": "M21 3V15.5A3.5 3.5 0 0 1 17.5 19A3.5 3.5 0 0 1 14 15.5A3.5 3.5 0 0 1 17.5 12C18.04 12 18.55 12.12 19 12.34V6.47L9 8.6V17.5A3.5 3.5 0 0 1 5.5 21A3.5 3.5 0 0 1 2 17.5A3.5 3.5 0 0 1 5.5 14C6.04 14 6.55 14.12 7 14.34V6Z",
    "mdi_music_60": "M12 3V13.55C11.41 13.21 10.73 13 10 13C7.79 13 6 14.79 6 17S7.79 21 10 21 14 19.21 14 17V7H18V3H12Z",
    "mdi_music_box_20": "M16 9H13V14.5A2.5 2.5 0 0 1 10.5 17A2.5 2.5 0 0 1 8 14.5A2.5 2.5 0 0 1 10.5 12C11.07 12 11.58 12.19 12 12.5V7H16V9M19 3A2 2 0 0 1 21 5V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V5A2 2 0 0 1 5 3H19M5 5V19H19V5H5Z",
    "mdi_account_music_20": "M11 14C6.58 14 3 15.79 3 18V20H12.5A6.5 6.5 0 0 1 12 17.5C12 16.21 12.38 15 13 14.08C12.36 14.03 11.69 14 11 14M11 4A4 4 0 0 0 7 8A4 4 0 0 0 11 12A4 4 0 0 0 15 8A4 4 0 0 0 11 4M22 10H18V15.5A2.5 2.5 0 1 1 16.5 13C17.04 13 17.55 13.17 18 13.45V8H22V10Z",
    "mdi_music_note_20": "M12 3V13.55A4 4 0 1 0 14 17V7H18V3H12Z",
    "mdi_sun_thermometer_40": "M12 12.76V10.5A1.5 1.5 0 0 0 9 10.5V12.76A3 3 0 1 0 12 12.76M10.5 7A3.5 3.5 0 0 1 14 10.5V12A5 5 0 1 1 7 12V10.5A3.5 3.5 0 0 1 10.5 7M16.5 2L17.9 4.5H15.1L16.5 2M21 6.5L18.5 7.9V5.1L21 6.5M21 12.5L18.5 11.1V13.9L21 12.5M12 4.5L9.5 3.1V5.9L12 4.5Z",
    "mdi_home_thermometer_40": "M19 8L12 3L5 8V20H11V14H13V20H19V8M16 14.5A2.5 2.5 0 1 1 12 16.5A2.5 2.5 0 0 1 13.5 12.22V9A1.5 1.5 0 0 1 16.5 9V12.22A2.5 2.5 0 0 1 16 14.5Z",
    "mdi_trash_can_20": "M9 3V4H4V6H5V19A2 2 0 0 0 7 21H17A2 2 0 0 0 19 19V6H20V4H15V3H9M9 8H11V17H9V8M13 8H15V17H13V8Z",
    "mdi_alert_48": "M13 14H11V9H13M13 18H11V16H13M1 21H23L12 2L1 21Z",
}


def _parse_hex_color(color: str) -> Tuple[int, int, int]:
    cleaned = color.strip().lstrip("#")
    if len(cleaned) != 6:
        raise ValueError(f"Expected #RRGGBB color, got {color!r}")
    return (
        int(cleaned[0:2], 16),
        int(cleaned[2:4], 16),
        int(cleaned[4:6], 16),
    )


def _expected_pixel_len(width: int, height: int, fmt: int) -> int:
    if fmt == FORMAT_A8:
        return width * height
    if fmt == FORMAT_RGB565:
        return width * height * 2
    if fmt == FORMAT_RGB565A8:
        return width * height * 3
    raise ValueError(f"Unsupported OBIC pixel format: {fmt:#x}")


def pack_obic(
    asset_id: str,
    width: int,
    height: int,
    fmt: int,
    pixel_data: bytes,
) -> bytes:
    """Pack an OBIC binary icon/image frame with the 41-byte header."""
    asset_bytes = asset_id.encode("utf-8")
    if not asset_bytes or len(asset_bytes) > 32:
        raise ValueError(f"asset_id must be 1..32 UTF-8 bytes, got {len(asset_bytes)}")
    if width <= 0 or width > 65535 or height <= 0 or height > 65535:
        raise ValueError(f"Invalid dimensions: {width}x{height}")

    expected_len = _expected_pixel_len(width, height, fmt)
    if len(pixel_data) != expected_len:
        raise ValueError(
            f"Expected {expected_len} pixel bytes for {width}x{height} fmt={fmt:#x}, got {len(pixel_data)}"
        )

    header = OBIC_HEADER_STRUCT.pack(OBIC_MAGIC, asset_bytes, width, height, fmt)
    return header + pixel_data


def unpack_obic(frame: bytes) -> tuple[str, int, int, int, bytes]:
    """Unpack and validate a 41-byte OBIC binary frame."""
    if len(frame) < OBIC_HEADER_STRUCT.size:
        raise ValueError(f"OBIC frame too short: {len(frame)} bytes")
    magic, raw_id, width, height, fmt = OBIC_HEADER_STRUCT.unpack_from(frame, 0)
    if magic != OBIC_MAGIC:
        raise ValueError(f"Invalid OBIC magic: {magic!r}")
    asset_id = raw_id.rstrip(b"\x00").decode("utf-8")
    pixels = frame[OBIC_HEADER_STRUCT.size :]
    try:
        expected_len = _expected_pixel_len(width, height, fmt)
    except ValueError as exc:
        raise ValueError(f"Corrupt OBIC pixel format for {asset_id!r}") from exc
    if len(pixels) != expected_len:
        raise ValueError(f"Corrupt OBIC pixel payload for {asset_id!r}")
    return asset_id, width, height, fmt, pixels


def rgb_image_to_rgb565_swapped(image: Image.Image) -> bytes:
    """Convert an RGB/RGBA Pillow Image into byte-swapped (big-endian) RGB565 pixel bytes."""
    if image.mode in ("RGBA", "LA") or (image.mode == "P" and "transparency" in image.info):
        rgba = image.convert("RGBA")
        bg = Image.new("RGBA", rgba.size, (0, 0, 0, 255))
        rgb = Image.alpha_composite(bg, rgba).convert("RGB")
    else:
        rgb = image.convert("RGB")

    raw_rgb = rgb.tobytes()
    out = bytearray((len(raw_rgb) // 3) * 2)
    out_idx = 0
    for idx in range(0, len(raw_rgb), 3):
        r = raw_rgb[idx]
        g = raw_rgb[idx + 1]
        b = raw_rgb[idx + 2]
        rgb565 = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        # Byte-swapped RGB565 (MSB first, ready for SPI LCD / LVGL RGB565_SWAPPED)
        out[out_idx] = (rgb565 >> 8) & 0xFF
        out[out_idx + 1] = rgb565 & 0xFF
        out_idx += 2
    return bytes(out)


def rgba_image_to_pixels(
    image: Image.Image,
    fmt: int,
    tint_color: str | None = None,
) -> bytes:
    """Convert an RGBA Pillow Image into raw A8, byte-swapped RGB565, or RGB565A8 pixel bytes."""
    if fmt == FORMAT_RGB565:
        return rgb_image_to_rgb565_swapped(image)

    rgba = image.convert("RGBA")
    if fmt == FORMAT_A8:
        return rgba.getchannel("A").tobytes()

    if fmt != FORMAT_RGB565A8:
        raise ValueError(f"Unsupported OBIC pixel format: {fmt:#x}")

    tint_rgb = _parse_hex_color(tint_color) if tint_color else None
    raw_rgba = rgba.tobytes()
    rgb565_buf = bytearray()
    alpha_buf = bytearray()

    for idx in range(0, len(raw_rgba), 4):
        r, g, b, a = raw_rgba[idx], raw_rgba[idx + 1], raw_rgba[idx + 2], raw_rgba[idx + 3]
        if tint_rgb is not None:
            r, g, b = tint_rgb
        rgb565 = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        rgb565_buf.extend(struct.pack("<H", rgb565))
        alpha_buf.append(a)

    return bytes(rgb565_buf) + bytes(alpha_buf)


def center_crop_resize(image: Image.Image, size: int) -> Image.Image:
    """Center-crop an image to a square and resize to `size x size` using LANCZOS."""
    w, h = image.size
    side = min(w, h)
    left = (w - side) // 2
    top = (h - side) // 2
    cropped = image.crop((left, top, left + side, top + side))
    if cropped.size != (size, size):
        cropped = cropped.resize((size, size), Image.Resampling.LANCZOS)
    return cropped


def image_bytes_to_media_cover_obic(
    image_bytes: bytes,
    *,
    cover_size: int = DEFAULT_MEDIA_COVER_SIZE,
    asset_id: str = MEDIA_COVER_ASSET_ID,
) -> bytes:
    """Decode raw JPEG/PNG/WebP bytes, center-crop/resize to cover_size^2 RGB565, pack OBIC."""
    target_size = max(16, min(MAX_MEDIA_COVER_SIZE, int(cover_size)))
    with Image.open(io.BytesIO(image_bytes)) as img:
        square = center_crop_resize(img, target_size)
        pixels = rgb_image_to_rgb565_swapped(square)
    return pack_obic(
        asset_id=asset_id,
        width=target_size,
        height=target_size,
        fmt=FORMAT_RGB565,
        pixel_data=pixels,
    )


def resolve_entity_picture_url(
    entity_picture: str,
    supervisor_url: str = "http://supervisor",
    *,
    core_base_url: str | None = None,
) -> tuple[str, bool]:
    """Resolve an HA `entity_picture` into `(fetch_url, needs_auth)`."""
    cleaned = entity_picture.strip()
    if cleaned.startswith("https://") or cleaned.startswith("http://"):
        return cleaned, False
    if core_base_url:
        base = core_base_url.rstrip("/")
        return (f"{base}{cleaned}" if cleaned.startswith("/") else f"{base}/{cleaned}"), True
    base = supervisor_url.rstrip("/")
    if cleaned.startswith("/"):
        return f"{base}/core{cleaned}", True
    return f"{base}/core/{cleaned}", True


async def fetch_media_cover_obic(
    entity_picture: str,
    *,
    cover_size: int = DEFAULT_MEDIA_COVER_SIZE,
    asset_id: str = MEDIA_COVER_ASSET_ID,
    supervisor_url: str = "http://supervisor",
    core_base_url: str | None = None,
    supervisor_token: str = "",
    client: httpx.AsyncClient | None = None,
    timeout: float = 10.0,
) -> bytes:
    """Download `entity_picture` asynchronously via httpx and pack as a 120x120 max RGB565 OBIC."""
    url, needs_auth = resolve_entity_picture_url(
        entity_picture,
        supervisor_url=supervisor_url,
        core_base_url=core_base_url,
    )
    headers: dict[str, str] = {}
    if needs_auth and supervisor_token:
        headers["Authorization"] = f"Bearer {supervisor_token}"

    if client is not None:
        resp = await client.get(url, headers=headers)
        resp.raise_for_status()
        raw_bytes = resp.content
    else:
        async with httpx.AsyncClient(follow_redirects=True, timeout=timeout) as http_client:
            resp = await http_client.get(url, headers=headers)
            resp.raise_for_status()
            raw_bytes = resp.content

    return image_bytes_to_media_cover_obic(
        raw_bytes,
        cover_size=cover_size,
        asset_id=asset_id,
    )


def rasterize_svg_to_obic(
    asset_id: str,
    svg_data: str | bytes,
    width: int,
    height: int,
    fmt: int = FORMAT_A8,
    tint_color: str | None = None,
) -> bytes:
    """Rasterize an SVG document with CairoSVG + Pillow and pack as an OBIC frame."""
    svg_bytes = svg_data.encode("utf-8") if isinstance(svg_data, str) else svg_data
    png_bytes = cairosvg.svg2png(
        bytestring=svg_bytes,
        output_width=width,
        output_height=height,
    )
    with Image.open(io.BytesIO(png_bytes)) as img:
        if img.size != (width, height):
            img = img.resize((width, height), Image.Resampling.LANCZOS)
        pixels = rgba_image_to_pixels(img, fmt=fmt, tint_color=tint_color)
    return pack_obic(asset_id=asset_id, width=width, height=height, fmt=fmt, pixel_data=pixels)


def default_placeholder_svg(size: int = 24, asset_id: str | None = None) -> str:
    """Return built-in MDI vector SVG for known icons or a clean fallback circle."""
    path_d: str | None = None
    if asset_id:
        path_d = _BUILTIN_MDI_PATHS.get(asset_id)
        if path_d is None:
            stem = _SIZE_SUFFIX_RE.sub("", asset_id)
            for key, cand_path in _BUILTIN_MDI_PATHS.items():
                if _SIZE_SUFFIX_RE.sub("", key) == stem:
                    path_d = cand_path
                    break
    if path_d is not None:
        return (
            f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
            f'width="{size}" height="{size}">'
            f'<path fill="#FFFFFF" d="{path_d}"/>'
            "</svg>"
        )
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" '
        f'width="{size}" height="{size}">'
        '<circle cx="12" cy="12" r="9" fill="#FFFFFF"/>'
        "</svg>"
    )


def _infer_icon_size(asset_id: str, default: int = 48) -> int:
    match = _SIZE_SUFFIX_RE.search(asset_id)
    if match:
        sz = int(match.group(1))
        if 8 <= sz <= 240:
            return sz
    return default


class IconManager:
    """Disk-backed /data/icon_cache manager for OBIC binary icon frames."""

    def __init__(self, cache_dir: str | Path) -> None:
        self.cache_dir = Path(cache_dir)
        self.cache_dir.mkdir(parents=True, exist_ok=True)

    def _path_for(self, asset_id: str) -> Path:
        if not _SAFE_ID_RE.match(asset_id):
            raise ValueError(f"Unsafe or oversized asset_id: {asset_id!r}")
        return self.cache_dir / f"{asset_id}.obic"

    def has_icon(self, asset_id: str) -> bool:
        return self._path_for(asset_id).exists()

    def get_obic(self, asset_id: str) -> bytes | None:
        path = self._path_for(asset_id)
        if not path.exists():
            return None
        return path.read_bytes()

    def save_obic(self, asset_id: str, frame: bytes) -> bytes:
        """Persist a validated OBIC binary frame to disk cache."""
        unpack_obic(frame)
        self._path_for(asset_id).write_bytes(frame)
        return frame

    def register_svg(
        self,
        asset_id: str,
        svg_data: str | bytes,
        width: int = 48,
        height: int = 48,
        fmt: int = FORMAT_A8,
        tint_color: str | None = None,
    ) -> bytes:
        frame = rasterize_svg_to_obic(
            asset_id=asset_id,
            svg_data=svg_data,
            width=width,
            height=height,
            fmt=fmt,
            tint_color=tint_color,
        )
        self._path_for(asset_id).write_bytes(frame)
        return frame

    def ensure_icon(self, asset_id: str, width: int | None = None, height: int | None = None) -> bytes:
        cached = self.get_obic(asset_id)
        if cached is not None:
            return cached
        inferred = _infer_icon_size(asset_id, default=48)
        w = width if width is not None else inferred
        h = height if height is not None else inferred
        return self.register_svg(
            asset_id,
            default_placeholder_svg(w, asset_id=asset_id),
            width=w,
            height=h,
        )


class MediaCoverPipeline:
    """Downloads, resizes (<=120x120 RGB565), caches, and deduplicates media_player cover OBIC frames."""

    def __init__(
        self,
        icon_manager: IconManager,
        supervisor: Any,
        http_client: httpx.AsyncClient | None = None,
    ) -> None:
        self.icon_manager = icon_manager
        self.supervisor = supervisor
        self.http_client = http_client
        # Cache keyed by (entity_picture, cover_size, asset_id) -> OBIC bytes
        self._frame_cache: dict[tuple[str, int, str], bytes] = {}
        # Track last pushed cover per device: (mac, asset_id) -> (entity_picture, cover_size)
        self._device_sent: dict[tuple[str, str], tuple[str, int]] = {}

    def clear_device(self, mac: str) -> None:
        to_delete = [key for key in self._device_sent if key[0] == mac]
        for key in to_delete:
            del self._device_sent[key]

    async def get_or_fetch_cover(
        self,
        entity_picture: str,
        *,
        cover_size: int = DEFAULT_MEDIA_COVER_SIZE,
        asset_id: str = MEDIA_COVER_ASSET_ID,
    ) -> bytes:
        size = max(16, min(MAX_MEDIA_COVER_SIZE, int(cover_size)))
        cache_key = (entity_picture, size, asset_id)
        cached = self._frame_cache.get(cache_key)
        if cached is not None:
            return cached

        frame = await fetch_media_cover_obic(
            entity_picture,
            cover_size=size,
            asset_id=asset_id,
            supervisor_url=getattr(self.supervisor, "supervisor_url", "http://supervisor"),
            core_base_url=getattr(self.supervisor, "ha_base_url", None),
            supervisor_token=getattr(self.supervisor, "token", ""),
            client=self.http_client,
        )
        # Keep cache bounded so long-running sessions never grow unbounded in RAM.
        if len(self._frame_cache) >= 32:
            self._frame_cache.clear()
        self._frame_cache[cache_key] = frame
        self.icon_manager.save_obic(asset_id, frame)
        return frame

    async def collect_covers_for_device(
        self,
        mac: str,
        device: dict[str, Any],
        *,
        active_page_id: str | None = None,
        entity_id_filter: str | None = None,
        force: bool = False,
    ) -> list[bytes]:
        """Fetch OBIC cover frames needed for a device's visible/configured media_player widgets."""
        frames: list[bytes] = []
        widgets = collect_media_player_widgets(device, page_id=active_page_id)
        for _layer_id, widget in widgets:
            if not widget.get("show_cover", True):
                continue
            entity_id = str(widget.get("entity_id") or "").strip()
            if not entity_id:
                continue
            if entity_id_filter is not None and entity_id != entity_id_filter:
                continue

            entity_picture = self.supervisor.get_attr(entity_id, "entity_picture")
            if not isinstance(entity_picture, str) or not entity_picture.strip():
                continue

            raw_size = widget.get("cover_size", DEFAULT_MEDIA_COVER_SIZE)
            try:
                size = max(16, min(MAX_MEDIA_COVER_SIZE, int(raw_size)))
            except (TypeError, ValueError):
                size = DEFAULT_MEDIA_COVER_SIZE

            asset_id = str(widget.get("cover_asset") or MEDIA_COVER_ASSET_ID)
            sent_key = (mac, asset_id)
            if not force and self._device_sent.get(sent_key) == (entity_picture, size):
                continue

            try:
                frame = await self.get_or_fetch_cover(
                    entity_picture,
                    cover_size=size,
                    asset_id=asset_id,
                )
            except Exception:
                logger.warning(
                    "Failed fetching media cover %s for %s (%s)",
                    entity_picture,
                    entity_id,
                    mac,
                    exc_info=True,
                )
                continue

            self._device_sent[sent_key] = (entity_picture, size)
            frames.append(frame)

        return frames
