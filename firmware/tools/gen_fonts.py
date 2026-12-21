#!/usr/bin/env python3
"""Generate LVGL 9 static C font files from TTF sources using Pillow (FreeType).

Generates the 7 HomeButton Studio v1.2 typography assets into firmware/main/fonts/:
  - montserrat (bpp 8, 0x20-0x7E, 0xB0, 0x20AC): 14, 16, 18, 24, 28
  - 7segment   (bpp 4, available glyphs in 0x20-0x7E, 0xB0, 0x20AC): 24, 64
"""

from __future__ import annotations

import os
import struct
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
FONTS_DIR = ROOT / "main" / "fonts"

TARGET_CODEPOINTS = list(range(0x20, 0x7F)) + [0xB0, 0x20AC]

FONT_SPECS = [
    ("Montserrat-Medium.ttf", "ob_font_montserrat_14", 14, 8, None),
    ("Montserrat-Medium.ttf", "ob_font_montserrat_16", 16, 8, None),
    ("Montserrat-Medium.ttf", "ob_font_montserrat_18", 18, 8, None),
    ("Montserrat-Medium.ttf", "ob_font_montserrat_24", 24, 8, None),
    ("Montserrat-Medium.ttf", "ob_font_montserrat_28", 28, 8, None),
    ("7segment.ttf", "ob_font_7segment_24", 24, 4, "ob_font_montserrat_24"),
    ("7segment.ttf", "ob_font_7segment_64", 64, 4, "ob_font_montserrat_28"),
]


def parse_ttf_cmap(path: Path) -> set[int]:
    """Read supported Unicode codepoints from a TTF cmap table (formats 4 and 12)."""
    data = path.read_bytes()
    num_tables = struct.unpack(">H", data[4:6])[0]
    cmap_off = None
    for i in range(num_tables):
        off = 12 + i * 16
        if data[off : off + 4] == b"cmap":
            cmap_off = struct.unpack(">I", data[off + 8 : off + 12])[0]
            break
    if cmap_off is None:
        return set()

    num_sub = struct.unpack(">H", data[cmap_off + 2 : cmap_off + 4])[0]
    chars: set[int] = set()
    for i in range(num_sub):
        rec = cmap_off + 4 + i * 8
        _, _, sub_off = struct.unpack(">HHI", data[rec : rec + 8])
        abs_off = cmap_off + sub_off
        fmt = struct.unpack(">H", data[abs_off : abs_off + 2])[0]
        if fmt == 4:
            seg_count = struct.unpack(">H", data[abs_off + 6 : abs_off + 8])[0] // 2
            end_codes = struct.unpack(
                f">{seg_count}H", data[abs_off + 14 : abs_off + 14 + 2 * seg_count]
            )
            start_codes = struct.unpack(
                f">{seg_count}H",
                data[abs_off + 16 + 2 * seg_count : abs_off + 16 + 4 * seg_count],
            )
            for s, e in zip(start_codes, end_codes):
                if s != 0xFFFF:
                    chars.update(range(s, e + 1))
        elif fmt == 12:
            num_groups = struct.unpack(">I", data[abs_off + 12 : abs_off + 16])[0]
            for g in range(num_groups):
                goff = abs_off + 16 + g * 12
                s, e, _ = struct.unpack(">III", data[goff : goff + 12])
                if s <= 0xFFFF:
                    chars.update(range(s, min(e, 0xFFFF) + 1))
    return chars


def render_glyph(font: ImageFont.FreeTypeFont, ch: str, bpp: int) -> tuple[bytes, int, int, int, int, int]:
    """Render a single glyph relative to baseline and return (packed_bytes, adv_w_fp4, box_w, box_h, ofs_x, ofs_y)."""
    adv_w = max(1, int(round(font.getlength(ch) * 16.0)))
    if ch == " ":
        return b"", adv_w, 0, 0, 0, 0

    # Render onto a generously padded canvas with baseline anchor ("ls") so coordinates are exact.
    ascent, descent = font.getmetrics()
    pad = max(16, int(font.size))
    cw = max(64, int(font.size * 3) + pad * 2)
    ch_h = max(64, ascent + descent + pad * 2)
    bx = pad
    by = pad + ascent

    img = Image.new("L", (cw, ch_h), 0)
    draw = ImageDraw.Draw(img)
    draw.text((bx, by), ch, fill=255, font=font, anchor="ls")
    bbox = img.getbbox()
    if bbox is None:
        return b"", adv_w, 0, 0, 0, 0

    left, top, right, bottom = bbox
    cropped = img.crop(bbox)
    box_w = right - left
    box_h = bottom - top
    ofs_x = left - bx
    ofs_y = by - bottom  # LVGL: distance from baseline UP to bottom of glyph box

    pixels = list(cropped.get_flattened_data() if hasattr(cropped, "get_flattened_data") else cropped.getdata())
    if bpp == 8:
        packed = bytes(pixels)
    elif bpp == 4:
        out = bytearray()
        n = len(pixels)
        for i in range(0, n, 2):
            hi = (pixels[i] * 15 + 127) // 255
            lo = ((pixels[i + 1] * 15 + 127) // 255) if (i + 1 < n) else 0
            out.append(((hi & 0xF) << 4) | (lo & 0xF))
        packed = bytes(out)
    else:
        raise ValueError(f"Unsupported bpp={bpp}")

    return packed, adv_w, box_w, box_h, ofs_x, ofs_y


def build_cmaps(codepoints: list[int]) -> tuple[list[dict], list[tuple[str, list[int]]]]:
    """Build LVGL cmap descriptors (Format0 Tiny for contiguous ASCII + Sparse Tiny for sparse ranges)."""
    ascii_full = list(range(0x20, 0x7F))
    cmaps = []
    unicode_lists = []
    gid = 1

    if all(cp in codepoints for cp in ascii_full):
        cmaps.append(
            {
                "range_start": 0x20,
                "range_length": 95,
                "glyph_id_start": gid,
                "unicode_list": "NULL",
                "list_length": 0,
                "type": "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY",
            }
        )
        gid += 95
        extra = [cp for cp in codepoints if cp not in ascii_full]
        if extra:
            start = extra[0]
            end = extra[-1]
            rels = [cp - start for cp in extra]
            list_name = "unicode_list_extra"
            unicode_lists.append((list_name, rels))
            cmaps.append(
                {
                    "range_start": start,
                    "range_length": end - start + 1,
                    "glyph_id_start": gid,
                    "unicode_list": list_name,
                    "list_length": len(rels),
                    "type": "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY",
                }
            )
    else:
        start = codepoints[0]
        end = codepoints[-1]
        rels = [cp - start for cp in codepoints]
        list_name = "unicode_list_sparse"
        unicode_lists.append((list_name, rels))
        cmaps.append(
            {
                "range_start": start,
                "range_length": end - start + 1,
                "glyph_id_start": gid,
                "unicode_list": list_name,
                "list_length": len(rels),
                "type": "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY",
            }
        )

    return cmaps, unicode_lists


def generate_font_file(
    ttf_name: str,
    symbol: str,
    size: int,
    bpp: int,
    fallback_symbol: str | None,
) -> tuple[Path, int, int]:
    ttf_path = FONTS_DIR / ttf_name
    if not ttf_path.exists():
        raise FileNotFoundError(f"Missing TTF: {ttf_path}")

    font = ImageFont.truetype(str(ttf_path), size)
    cmap_set = parse_ttf_cmap(ttf_path)

    # Include only codepoints present in the font (always include space U+0020).
    codepoints = sorted(cp for cp in TARGET_CODEPOINTS if cp == 0x20 or cp in cmap_set)

    bitmap_data = bytearray()
    glyph_dscs = []
    max_top = 0
    min_bot = 0

    for cp in codepoints:
        packed, adv_w, box_w, box_h, ofs_x, ofs_y = render_glyph(font, chr(cp), bpp)
        assert adv_w < 4096, f"adv_w overflow ({adv_w}) for {symbol} U+{cp:04X}"
        assert box_w <= 255 and box_h <= 255, f"box overflow ({box_w}x{box_h}) for {symbol}"
        assert -128 <= ofs_x <= 127 and -128 <= ofs_y <= 127, (
            f"ofs overflow ({ofs_x},{ofs_y}) for {symbol} U+{cp:04X}"
        )

        bm_idx = len(bitmap_data)
        bitmap_data.extend(packed)
        glyph_dscs.append((bm_idx, adv_w, box_w, box_h, ofs_x, ofs_y, cp))
        if box_h > 0:
            max_top = max(max_top, ofs_y + box_h)
            min_bot = min(min_bot, ofs_y)

    assert len(bitmap_data) < (1 << 20), f"Bitmap > 1MB for {symbol}"

    base_line = max(0, -min_bot)
    line_height = max(size, max_top + base_line)
    cmaps, unicode_lists = build_cmaps(codepoints)

    out_path = FONTS_DIR / f"{symbol}.c"
    lines: list[str] = []
    lines.append(f"/* Auto-generated LVGL 9 font from {ttf_name} (size={size}, bpp={bpp}, glyphs={len(codepoints)}). */")
    lines.append('#include "lvgl.h"')
    lines.append("#include <stddef.h>")
    lines.append("#include <stdint.h>")
    lines.append("")
    if fallback_symbol:
        lines.append(f"LV_FONT_DECLARE({fallback_symbol});")
        lines.append("")

    # Bitmap array
    lines.append("static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {")
    if not bitmap_data:
        lines.append("    0x00,")
    else:
        for i in range(0, len(bitmap_data), 16):
            chunk = bitmap_data[i : i + 16]
            hex_row = ", ".join(f"0x{b:02x}" for b in chunk)
            lines.append(f"    {hex_row},")
    lines.append("};")
    lines.append("")

    # Glyph descriptors
    lines.append("static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {")
    lines.append("    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0}, /* sentinel */")
    for bm_idx, adv_w, box_w, box_h, ofs_x, ofs_y, cp in glyph_dscs:
        lines.append(
            f"    {{.bitmap_index = {bm_idx}, .adv_w = {adv_w}, .box_w = {box_w}, "
            f".box_h = {box_h}, .ofs_x = {ofs_x}, .ofs_y = {ofs_y}}}, /* U+{cp:04X} */"
        )
    lines.append("};")
    lines.append("")

    # Sparse unicode lists
    for list_name, rels in unicode_lists:
        vals = ", ".join(str(v) for v in rels)
        lines.append(f"static const uint16_t {list_name}[] = {{{vals}}};")
        lines.append("")

    # Cmaps
    lines.append("static const lv_font_fmt_txt_cmap_t cmaps[] = {")
    for cm in cmaps:
        lines.append("    {")
        lines.append(f"        .range_start = {cm['range_start']},")
        lines.append(f"        .range_length = {cm['range_length']},")
        lines.append(f"        .glyph_id_start = {cm['glyph_id_start']},")
        lines.append(f"        .unicode_list = {cm['unicode_list']},")
        lines.append("        .glyph_id_ofs_list = NULL,")
        lines.append(f"        .list_length = {cm['list_length']},")
        lines.append(f"        .type = {cm['type']},")
        lines.append("    },")
    lines.append("};")
    lines.append("")

    # Font fmt txt descriptor
    lines.append("static const lv_font_fmt_txt_dsc_t font_dsc = {")
    lines.append("    .glyph_bitmap = glyph_bitmap,")
    lines.append("    .glyph_dsc = glyph_dsc,")
    lines.append("    .cmaps = cmaps,")
    lines.append("    .kern_dsc = NULL,")
    lines.append("    .kern_scale = 0,")
    lines.append(f"    .cmap_num = {len(cmaps)},")
    lines.append(f"    .bpp = {bpp},")
    lines.append("    .kern_classes = 0,")
    lines.append("    .bitmap_format = 0,")
    lines.append("};")
    lines.append("")

    # Public lv_font_t
    fb_expr = f"&{fallback_symbol}" if fallback_symbol else "NULL"
    lines.append(f"const lv_font_t {symbol} = {{")
    lines.append("    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,")
    lines.append("    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,")
    lines.append("    .release_glyph = NULL,")
    lines.append(f"    .line_height = {line_height},")
    lines.append(f"    .base_line = {base_line},")
    lines.append("    .subpx = LV_FONT_SUBPX_NONE,")
    lines.append("    .underline_position = -2,")
    lines.append("    .underline_thickness = 1,")
    lines.append("#if LV_VERSION_CHECK(9, 3, 0)")
    lines.append("    .static_bitmap = 1,")
    lines.append("#endif")
    lines.append("    .dsc = &font_dsc,")
    lines.append(f"    .fallback = {fb_expr},")
    lines.append("    .user_data = NULL,")
    lines.append("};")
    lines.append("")

    out_path.write_text("\n".join(lines), encoding="utf-8")
    return out_path, len(codepoints), len(bitmap_data)


def main() -> None:
    total_bytes = 0
    for ttf_name, symbol, size, bpp, fallback in FONT_SPECS:
        out_path, nglyphs, bm_bytes = generate_font_file(ttf_name, symbol, size, bpp, fallback)
        total_bytes += bm_bytes
        print(f"Generated {out_path.relative_to(ROOT)}: {nglyphs} glyphs, {bm_bytes:,} B bitmap")
    print(f"Total flash bitmap size across 8 fonts: {total_bytes:,} B ({total_bytes / 1024:.1f} KB)")


if __name__ == "__main__":
    main()
