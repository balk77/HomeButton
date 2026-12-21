import type { DeviceRecord, PageConfig } from "../types/homebutton";
import { getSlotsForBarCount, resolveBarSlot } from "./layerResolution";

export const V1_PAGE_SRAM_LIMIT_BYTES = 80 * 1024; // 80 KB per-page V1 budget

export interface SramEstimate {
  iconsBytes: number;
  canvasBytes: number;
  widgetsBytes: number;
  totalBytes: number;
  limitBytes: number;
  percent: number;
  uniqueIcons: string[];
  level: "ok" | "warn" | "danger";
}

function estimateIconBytes(assetId: string): number {
  const m = /_(\d+)$/.exec(assetId);
  if (m) {
    const sz = Math.max(8, Math.min(240, Number(m[1])));
    return sz * sz + 64;
  }
  return 48 * 48 + 64;
}

export function estimatePageSramUsage(
  device: DeviceRecord,
  activePage: PageConfig | null
): SramEstimate {
  const iconSet = new Set<string>();
  let canvasBytes = 0;
  let widgetsBytes = 0;

  const layers = activePage ? [device.global, activePage] : [device.global];

  for (const layer of layers) {
    const widgets = layer.main?.widgets ?? [];
    for (const w of widgets) {
      if (w.active === false) continue;
      widgetsBytes += 420;
      if (w.icon) iconSet.add(w.icon);
      if (w.type === "bar_graph") {
        widgetsBytes += (w.bars?.length ?? 24) * 36;
      } else if (w.type === "canvas") {
        const cw = w.w ?? 64;
        const ch = w.h ?? 24;
        // LVGL canvas buffer (RGB565 = 2 bytes/px) + draw op array
        canvasBytes += cw * ch * 2 + (w.draw?.length ?? 4) * 48;
      } else if (w.type === "media_player") {
        // State icons + RGB565 cover buffer when enabled
        if (w.show_state !== false) {
          iconSet.add("mdi_play_24");
          iconSet.add("mdi_pause_24");
        }
        if (w.show_cover !== false) {
          const cs = Math.max(16, Math.min(120, w.cover_size ?? 120));
          canvasBytes += cs * cs * 2 + 64;
        }
      }
    }
  }

  for (const slot of getSlotsForBarCount(device.bar_count)) {
    const resolved = resolveBarSlot(device, activePage, slot);
    if (resolved.config && resolved.config.active !== false) {
      widgetsBytes += 320;
      if (resolved.config.icon) {
        iconSet.add(resolved.config.icon);
      }
      const iconBinding = resolved.config.bindings?.icon;
      if (iconBinding?.mode === "media_transport") {
        iconSet.add(iconBinding.playing_icon || "mdi_pause_48");
        iconSet.add(iconBinding.paused_icon || "mdi_play_48");
      }
    }
  }

  const uniqueIcons = Array.from(iconSet);
  const iconsBytes = uniqueIcons.reduce((sum, id) => sum + estimateIconBytes(id), 0);
  const totalBytes = iconsBytes + canvasBytes + widgetsBytes;
  const percent = Math.min(100, Math.round((totalBytes / V1_PAGE_SRAM_LIMIT_BYTES) * 100));

  let level: "ok" | "warn" | "danger" = "ok";
  if (totalBytes > V1_PAGE_SRAM_LIMIT_BYTES) {
    level = "danger";
  } else if (percent >= 75) {
    level = "warn";
  }

  return {
    iconsBytes,
    canvasBytes,
    widgetsBytes,
    totalBytes,
    limitBytes: V1_PAGE_SRAM_LIMIT_BYTES,
    percent,
    uniqueIcons,
    level
  };
}
