import React, { useState } from "react";
import { findMdiIcon } from "../data/mdiIcons";
import {
  cssFontFamily,
  normalizeFontFamily,
  normalizeFontSize,
  WIDGET_TYPE_LABELS,
  type ButtonGesture,
  type DeviceRecord,
  type FontFamily,
  type HAEntity,
  type PageConfig,
  type SelectionTarget,
  type WidgetConfig
} from "../types/openbutton";
import {
  resolveBarSlot,
  resolveBindingPreview,
  resolveButtonAction
} from "../utils/layerResolution";

interface HardwareCanvasProps {
  device: DeviceRecord;
  activeLayer: "global" | string;
  activePage: PageConfig | null;
  entities: HAEntity[];
  templateResults?: Record<string, string>;
  selection: SelectionTarget;
  onSelect: (target: SelectionTarget) => void;
}

function getAlignStyle(widget: WidgetConfig): React.CSSProperties {
  const x = widget.x ?? 0;
  const y = widget.y ?? 0;
  const align = widget.align ?? "top_left";
  if (align === "top_mid") {
    return {
      width: "max-content",
      left: `${160 + x}px`,
      top: `${y}px`,
      transform: "translateX(-50%)"
    };
  }
  if (align === "top_right") {
    return {
      right: `${x}px`,
      top: `${y}px`,
      textAlign: "right"
    };
  }
  if (align === "center") {
    return {
      width: "max-content",
      left: `${160 + x}px`,
      top: `${120 + y}px`,
      transform: "translate(-50%, -50%)"
    };
  }
  if (align === "bottom_left") {
    return {
      left: `${x}px`,
      bottom: `${y}px`,
      textAlign: "left"
    };
  }
  if (align === "bottom_mid") {
    return {
      width: "max-content",
      left: `${160 + x}px`,
      bottom: `${y}px`,
      transform: "translateX(-50%)"
    };
  }
  if (align === "bottom_right") {
    return {
      right: `${x}px`,
      bottom: `${y}px`,
      textAlign: "right"
    };
  }
  return {
    left: `${x}px`,
    top: `${y}px`,
    textAlign: "left"
  };
}

const LVGL_LINE_HEIGHTS: Record<string, Record<number, number>> = {
  montserrat: { 14: 15, 16: 18, 18: 20, 24: 26, 28: 30 },
  "7segment": { 24: 24, 64: 64 }
};

const LVGL_BASE_LINES: Record<string, Record<number, number>> = {
  montserrat: { 14: 3, 16: 4, 18: 4, 24: 5, 28: 6 },
  "7segment": { 24: 2, 64: 3 }
};

function lvglLineHeight(family: FontFamily, size: number): number {
  return LVGL_LINE_HEIGHTS[family]?.[size] ?? size;
}

function lvglBaseLine(family: FontFamily, size: number): number {
  return LVGL_BASE_LINES[family]?.[size] ?? Math.max(2, Math.round(size * 0.22));
}

function textStyle(
  font?: FontFamily | number,
  size?: number,
  color?: string,
  defaultFamily: FontFamily = "montserrat",
  defaultSize = 16,
  defaultColor = "#FFFFFF",
  scale = 1
): React.CSSProperties {
  const family = typeof font === "string" ? normalizeFontFamily(font) : defaultFamily;
  const rawSize = size ?? (typeof font === "number" ? font : defaultSize);
  const normSize = normalizeFontSize(family, rawSize);
  const px = Math.max(9, Math.round(normSize * scale));
  const lh = Math.max(px, Math.round(lvglLineHeight(family, normSize) * scale));
  return {
    fontFamily: cssFontFamily(family),
    fontSize: `${px}px`,
    lineHeight: `${lh}px`,
    color: color ?? defaultColor,
    letterSpacing: family === "7segment" ? "0.06em" : undefined
  };
}

const MEDIA_STATE_ICON_MAP: Record<string, string> = {
  playing: "mdi_play_24",
  paused: "mdi_pause_24",
  idle: "mdi_stop_24",
  off: "mdi_power_24",
  standby: "mdi_power_24",
  buffering: "mdi_loading_24"
};

const WidgetRenderer: React.FC<{
  widget: WidgetConfig;
  layerId: "global" | string;
  isTopLayer: boolean;
  pageCount: number;
  activePageIdx: number;
  activePageName: string;
  entities: HAEntity[];
  templateResults?: Record<string, string>;
  selected: boolean;
  onSelect: () => void;
}> = ({
  widget,
  isTopLayer,
  pageCount,
  activePageIdx,
  activePageName,
  entities,
  templateResults,
  selected,
  onSelect
}) => {
  const [failedCoverSrc, setFailedCoverSrc] = useState<string | null>(null);
  const style = getAlignStyle(widget);
  const ringClass = selected
    ? "ring-2 ring-sky-400 bg-sky-500/10"
    : "hover:ring-1 hover:ring-slate-400/50";

  const renderBody = () => {
    if (widget.type === "clock") {
      return (
        <span
          className="font-medium whitespace-nowrap"
          style={textStyle(widget.font, widget.size, widget.color, "montserrat", 18, "#FFFFFF")}
        >
          14:28
        </span>
      );
    }

    if (widget.type === "page_name") {
      return (
        <span
          className="font-medium whitespace-nowrap"
          style={textStyle(widget.font, widget.size, widget.color, "montserrat", 16, "#FFFFFF")}
        >
          {activePageName || "Global"}
        </span>
      );
    }

    if (widget.type === "icon") {
      const ic = findMdiIcon(widget.icon) ?? findMdiIcon("mdi_chevron_left_30");
      const px = ic ? Math.max(12, Math.min(80, ic.size)) : 24;
      return ic ? (
        <svg
          viewBox="0 0 24 24"
          style={{ width: `${px}px`, height: `${px}px`, color: widget.icon_color ?? "#FFFFFF" }}
        >
          <path fill="currentColor" d={ic.path} />
        </svg>
      ) : null;
    }

    if (widget.type === "page_dots") {
      const count = Math.max(1, pageCount);
      return (
        <div className="flex items-center gap-[5px]">
          {Array.from({ length: count }).map((_, idx) => (
            <span
              key={idx}
              className="inline-block h-[6px] w-[6px] rounded-full"
              style={{
                backgroundColor:
                  idx === activePageIdx ? (widget.active_color ?? "#38BDF8") : "#475569"
              }}
            />
          ))}
        </div>
      );
    }

    if (widget.type === "status_dot") {
      return <span className="inline-block h-2 w-2 rounded-full bg-emerald-400 shadow" />;
    }

    if (widget.type === "divider") {
      return (
        <div
          style={{
            width: `${widget.w ?? 296}px`,
            height: "1px",
            backgroundColor: widget.color ?? "#334155"
          }}
        />
      );
    }

    if (widget.type === "label") {
      const text = widget.binding
        ? resolveBindingPreview(
            widget.binding,
            entities,
            widget.text ?? "Label",
            templateResults
          )
        : (widget.text ?? "Label");
      return (
        <span
          className="font-medium whitespace-nowrap"
          style={textStyle(
            widget.font ?? widget.binding?.font,
            widget.size ?? widget.binding?.size,
            widget.color ?? widget.binding?.color,
            "montserrat",
            16,
            "#FFC800"
          )}
        >
          {text}
        </span>
      );
    }

    if (widget.type === "stat_block" || widget.type === "icon_stat") {
      const labelObj = typeof widget.label === "object" ? widget.label : undefined;
      const valueObj = typeof widget.value === "object" ? widget.value : undefined;
      const unitObj = typeof widget.unit === "object" ? widget.unit : undefined;
      const labelText = resolveBindingPreview(widget.label, entities, "Label", templateResults);
      const valueText = resolveBindingPreview(widget.value, entities, "0.0", templateResults);
      const unitText =
        widget.unit !== undefined
          ? resolveBindingPreview(widget.unit, entities, "", templateResults)
          : "";
      const iconDef = widget.type === "icon_stat" ? findMdiIcon(widget.icon) : undefined;
      const iconPx = iconDef ? Math.max(12, Math.min(80, iconDef.size)) : 24;
      const isRight = widget.align === "top_right" || widget.align === "bottom_right";
      const labelFamily =
        typeof labelObj?.font === "string" ? normalizeFontFamily(labelObj.font) : "montserrat";
      const labelPx = normalizeFontSize(labelFamily, labelObj?.size ?? 16);
      const valMarginTop = (widget.gap ?? 0) - lvglBaseLine(labelFamily, labelPx);

      return (
        <div className="flex items-center gap-[6px]">
          {iconDef && (
            <svg
              viewBox="0 0 24 24"
              className="shrink-0"
              style={{
                width: `${iconPx}px`,
                height: `${iconPx}px`,
                color: widget.icon_color ?? "#38BDF8"
              }}
            >
              <path fill="currentColor" d={iconDef.path} />
            </svg>
          )}
          <div
            className={`flex flex-col ${isRight ? "items-end text-right" : "items-start text-left"}`}
          >
            <span
              className="font-medium whitespace-nowrap"
              style={textStyle(
                labelObj?.font,
                labelObj?.size,
                labelObj?.color,
                "montserrat",
                16,
                "#FFC800"
              )}
            >
              {labelText}
            </span>
            <div className="flex items-baseline gap-[3px]" style={{ marginTop: `${valMarginTop}px` }}>
              <span
                className="font-medium whitespace-nowrap"
                style={textStyle(
                  valueObj?.font,
                  valueObj?.size,
                  valueObj?.color,
                  "montserrat",
                  28,
                  "#FFFFFF"
                )}
              >
                {valueText}
              </span>
              {unitText && (
                <span
                  className="font-medium whitespace-nowrap"
                  style={textStyle(
                    unitObj?.font,
                    unitObj?.size,
                    unitObj?.color,
                    "montserrat",
                    16,
                    "#A6A6A6"
                  )}
                >
                  {unitText}
                </span>
              )}
            </div>
          </div>
        </div>
      );
    }

    if (widget.type === "media_player") {
      const ent = widget.entity_id
        ? entities.find((e) => e.entity_id === widget.entity_id)
        : undefined;
      const attrs = (ent?.attributes ?? {}) as Record<string, unknown>;
      const mpState = (ent?.state ?? widget.state ?? "playing").toLowerCase();
      const title =
        String(attrs.media_title ?? widget.media_title ?? "Track Title") || "No Track";
      const artist = String(attrs.media_artist ?? widget.media_artist ?? "Artist Name");
      const album = String(attrs.media_album_name ?? widget.media_album_name ?? "Album");
      const pictureUrl =
        typeof attrs.entity_picture === "string" ? attrs.entity_picture : undefined;
      const coverSrc =
        pictureUrl && pictureUrl.trim()
          ? widget.entity_id
            ? `./api/media_cover/${encodeURIComponent(widget.entity_id)}?pic=${encodeURIComponent(pictureUrl)}&track=${encodeURIComponent(`${title}|${album}`)}`
            : pictureUrl.startsWith("http")
              ? pictureUrl
              : null
          : null;
      const showCover = widget.show_cover !== false;
      const coverSize = Math.max(16, Math.min(120, widget.cover_size ?? 120));
      const stateIconId = MEDIA_STATE_ICON_MAP[mpState] ?? "mdi_stop_24";
      const stateIcon = findMdiIcon(stateIconId) ?? findMdiIcon("mdi_play_24");
      const lineStyle = textStyle(
        widget.text_font,
        widget.text_size,
        widget.text_color,
        "montserrat",
        14,
        "#FFFFFF"
      );

      const mpWidth = widget.w ?? Math.max(160, 320 - (widget.x ?? 0) - 8);
      return (
        <div className="flex items-center gap-[10px] text-left" style={{ width: `${mpWidth}px` }}>
          {showCover && (
            <div
              className="relative flex shrink-0 items-center justify-center overflow-hidden rounded-[6px] bg-slate-800"
              style={{ width: `${coverSize}px`, height: `${coverSize}px` }}
            >
              {coverSrc && failedCoverSrc !== coverSrc ? (
                <img
                  src={coverSrc}
                  alt={album || title}
                  className="h-full w-full object-cover"
                  onError={() => setFailedCoverSrc(coverSrc)}
                />
              ) : (
                <div className="flex flex-col items-center gap-1 text-center text-[9px] text-slate-500">
                  {stateIcon && (
                    <svg
                      viewBox="0 0 24 24"
                      className="h-7 w-7"
                      style={{ color: widget.icon_color ?? "#FFC800" }}
                    >
                      <path fill="currentColor" d={stateIcon.path} />
                    </svg>
                  )}
                  <span className="font-mono">{coverSize}×{coverSize}</span>
                </div>
              )}
            </div>
          )}
          <div className="flex min-w-0 flex-1 flex-col gap-1">
            {widget.show_state !== false && (
              <div className="flex items-center gap-1.5">
                {stateIcon && (
                  <svg
                    viewBox="0 0 24 24"
                    className="h-5 w-5 shrink-0"
                    style={{ color: widget.icon_color ?? "#FFC800" }}
                  >
                    <path fill="currentColor" d={stateIcon.path} />
                  </svg>
                )}
                <span
                  className="truncate uppercase tracking-wide"
                  style={textStyle("montserrat", 14, widget.icon_color ?? "#FFC800")}
                >
                  {mpState}
                </span>
              </div>
            )}
            <div className="flex items-center gap-[5px] min-w-0">
              {(() => {
                const ic = findMdiIcon("mdi_music_note_20");
                return ic ? (
                  <svg viewBox="0 0 24 24" className="h-5 w-5 shrink-0" style={{ color: widget.icon_color ?? "#FFC800" }}>
                    <path fill="currentColor" d={ic.path} />
                  </svg>
                ) : null;
              })()}
              <span className="truncate font-medium" style={lineStyle}>
                {title}
              </span>
            </div>
            {artist && (
              <div className="flex items-center gap-[5px] min-w-0">
                {(() => {
                  const ic = findMdiIcon("mdi_account_music_20");
                  return ic ? (
                    <svg viewBox="0 0 24 24" className="h-5 w-5 shrink-0" style={{ color: widget.icon_color ?? "#FFC800" }}>
                      <path fill="currentColor" d={ic.path} />
                    </svg>
                  ) : null;
                })()}
                <span className="truncate font-medium opacity-90" style={lineStyle}>
                  {artist}
                </span>
              </div>
            )}
            {album && (
              <div className="flex items-center gap-[5px] min-w-0">
                {(() => {
                  const ic = findMdiIcon("mdi_music_box_20");
                  return ic ? (
                    <svg viewBox="0 0 24 24" className="h-5 w-5 shrink-0" style={{ color: widget.icon_color ?? "#FFC800" }}>
                      <path fill="currentColor" d={ic.path} />
                    </svg>
                  ) : null;
                })()}
                <span className="truncate font-medium opacity-80" style={lineStyle}>
                  {album}
                </span>
              </div>
            )}
          </div>
        </div>
      );
    }

    if (widget.type === "bar_graph") {
      const h = widget.h ?? 60;
      const barW = widget.bar_w ?? 4;
      const gap = widget.gap ?? 2;
      const minVal = widget.min ?? 0;
      const maxVal = widget.max ?? 1;
      const span = Math.max(0.0001, maxVal - minVal);
      const bars =
        widget.bars && widget.bars.length > 0
          ? widget.bars
          : [
              { v: minVal + span * 0.35, c: "#22C55E" },
              { v: minVal + span * 0.15, c: "#4ADE80" },
              { v: minVal + span * 0.72, c: "#F59E0B" },
              { v: minVal + span * 0.9, c: "#EF4444" },
              { v: minVal + span * 0.5, c: "#22C55E" }
            ];
      const showTicks = widget.show_ticks !== false;
      const chartW = Math.max(80, bars.length * (barW + gap));
      const axisFont = widget.font ?? "montserrat";
      const axisSize = widget.size ?? 14;
      const axisColor = widget.color ?? "#94A3B8";
      const axisTextStyle = textStyle(axisFont, axisSize, axisColor);
      const hasY = Boolean(widget.y_labels);
      return (
        <div
          className={
            hasY
              ? "inline-grid grid-cols-[auto_auto] gap-x-0.5 gap-y-0.5"
              : "inline-grid grid-cols-[auto] gap-y-0.5"
          }
        >
          {hasY && (
            <div
              className="flex flex-col items-end justify-between"
              style={{
                height: `${h}px`,
                ...axisTextStyle
              }}
            >
              <div className="flex items-center justify-end gap-0.5">
                <span>{widget.y_labels?.[1] ?? String(maxVal)}</span>
                {showTicks && <span className="inline-block h-px w-1 bg-white" />}
              </div>
              <div className="flex items-center justify-end gap-0.5">
                <span>{widget.y_labels?.[0] ?? String(minVal)}</span>
                {showTicks && <span className="inline-block h-px w-1 bg-white" />}
              </div>
            </div>
          )}
          <div
            className="flex items-end border-b border-l border-slate-600 pl-[2px] pb-[1px]"
            style={{ height: `${h}px`, minWidth: `${chartW}px`, gap: `${gap}px` }}
          >
            {bars.map((b, idx) => {
              const norm = Math.max(0, Math.min(1, (b.v - minVal) / span));
              const barH = Math.max(widget.min_bar_h ?? 2, Math.round(norm * (h - 6)));
              return (
                <div
                  key={idx}
                  style={{
                    width: `${barW}px`,
                    height: `${barH}px`,
                    backgroundColor: b.c
                  }}
                />
              );
            })}
          </div>
          {(widget.x_labels || showTicks) && (
            <>
              {hasY && <div />}
              <div className="flex flex-col">
                {showTicks && (
                  <div className="flex justify-between">
                    <span className="inline-block h-1 w-px bg-white" />
                    <span className="inline-block h-1 w-px bg-white" />
                  </div>
                )}
                {widget.x_labels && (
                  <div
                    className="mt-px flex justify-between"
                    style={axisTextStyle}
                  >
                    <span>{widget.x_labels[0]}</span>
                    <span>{widget.x_labels[1]}</span>
                  </div>
                )}
              </div>
            </>
          )}
        </div>
      );
    }

    if (widget.type === "arc_gauge") {
      const minV = widget.min ?? 0;
      const maxV = widget.max ?? 100;
      const previewStr = resolveBindingPreview(
        widget.binding ?? widget.value,
        entities,
        "68",
        templateResults
      );
      const numVal = Number.parseFloat(previewStr) || 68;
      const pct = Math.max(0, Math.min(1, (numVal - minV) / Math.max(1, maxV - minV)));
      const r = 28;
      const circ = 2 * Math.PI * r;
      const arcSpan = circ * 0.75; // 270 deg LVGL arc
      const dash = arcSpan * pct;
      const labelTxt = resolveBindingPreview(widget.label, entities, "", templateResults);
      return (
        <div className="relative flex h-[72px] w-[72px] items-center justify-center">
          <svg viewBox="0 0 72 72" className="h-[72px] w-[72px] rotate-[135deg]">
            <circle
              cx="36"
              cy="36"
              r={r}
              fill="none"
              stroke="#1E293B"
              strokeWidth="6"
              strokeDasharray={`${arcSpan} ${circ}`}
              strokeLinecap="round"
            />
            <circle
              cx="36"
              cy="36"
              r={r}
              fill="none"
              stroke={widget.color ?? "#38BDF8"}
              strokeWidth="6"
              strokeDasharray={`${dash} ${circ}`}
              strokeLinecap="round"
            />
          </svg>
          <div className="absolute flex flex-col items-center">
            <span
              className="font-medium"
              style={textStyle(widget.font, widget.size, widget.color, "montserrat", 14, "#FFFFFF")}
            >
              {previewStr}
            </span>
            {labelTxt && <span className="text-[10px] leading-none text-slate-400">{labelTxt}</span>}
          </div>
        </div>
      );
    }

    if (widget.type === "canvas") {
      const cw = widget.w ?? 64;
      const ch = widget.h ?? 16;
      const ops = widget.draw ?? [];
      return (
        <svg width={cw} height={ch} viewBox={`0 0 ${cw} ${ch}`} className="overflow-visible">
          {ops.map((op, idx) => {
            if (op.op === "rect") {
              return (
                <rect
                  key={idx}
                  x={op.x}
                  y={op.y}
                  width={op.w ?? 10}
                  height={op.h ?? 10}
                  fill="none"
                  stroke={op.c ?? "#FFFFFF"}
                  strokeWidth={1}
                />
              );
            }
            if (op.op === "fill_rect") {
              return (
                <rect
                  key={idx}
                  x={op.x}
                  y={op.y}
                  width={op.w ?? 10}
                  height={op.h ?? 10}
                  fill={op.c ?? "#22C55E"}
                />
              );
            }
            if (op.op === "line") {
              return (
                <line
                  key={idx}
                  x1={op.x}
                  y1={op.y}
                  x2={op.x2 ?? op.x + 10}
                  y2={op.y2 ?? op.y}
                  stroke={op.c ?? "#FFFFFF"}
                  strokeWidth={op.w ?? 1}
                />
              );
            }
            return (
              <text
                key={idx}
                x={op.x}
                y={op.y + (op.size ?? 14) - 2}
                fill={op.c ?? "#FFFFFF"}
                fontSize={op.size ?? 14}
                fontFamily={cssFontFamily(op.font)}
              >
                {op.text ?? ""}
              </text>
            );
          })}
        </svg>
      );
    }

    return null;
  };

  const isInactive = widget.active === false;

  return (
    <button
      type="button"
      onClick={(e) => {
        e.stopPropagation();
        onSelect();
      }}
      title={`${WIDGET_TYPE_LABELS[widget.type] ?? widget.type} · ${widget.id} (${isTopLayer ? "lv_layer_top" : "page"})${isInactive ? " · Inactive" : ""}`}
      className={`absolute flex w-max items-start rounded-sm p-0 border-0 leading-none transition ${ringClass} ${isTopLayer ? "z-20" : "z-10"} ${isInactive ? "opacity-35 outline outline-1 outline-dashed outline-amber-400/70" : ""}`}
      style={style}
    >
      {renderBody()}
    </button>
  );
};

export const HardwareCanvas: React.FC<HardwareCanvasProps> = ({
  device,
  activeLayer,
  activePage,
  entities,
  templateResults,
  selection,
  onSelect
}) => {
  const mainBg = "#000000";
  const pageWidgets = activePage?.main?.widgets ?? [];
  const globalWidgets = device.global.main?.widgets ?? [];
  const activePageIdx = activePage
    ? device.pages.findIndex((p) => p.id === activePage.id)
    : -1;

  const barIndices = Array.from(
    { length: Math.max(1, Math.min(3, device.bar_count)) },
    (_, i) => i + 1
  );

  const renderBarSlot = (slot: string) => {
    const resolved = resolveBarSlot(device, activeLayer === "global" ? null : activePage, slot);
    const isSelected = selection?.kind === "bar" && selection.slot === slot;
    const cfg = resolved.config;
    const iconBinding = cfg?.bindings?.icon;
    let effectiveIconId = cfg?.icon;
    if (iconBinding?.mode === "media_transport") {
      const targetEnt = iconBinding.entity_id
        ? entities.find((e) => e.entity_id === iconBinding.entity_id)
        : undefined;
      const isPlaying = targetEnt?.state?.toLowerCase() === "playing";
      effectiveIconId = isPlaying
        ? (iconBinding.playing_icon ?? "mdi_pause_48")
        : (iconBinding.paused_icon ?? "mdi_play_48");
    }
    const iconDef = findMdiIcon(effectiveIconId);
    const labelObj = typeof cfg?.label === "object" && cfg.label !== null ? cfg.label : undefined;
    const subObj = typeof cfg?.sub === "object" && cfg.sub !== null ? cfg.sub : undefined;
    const labelText = resolveBindingPreview(
      cfg?.bindings?.label ?? cfg?.label,
      entities,
      typeof cfg?.label === "string" ? cfg.label : (labelObj?.text ?? ""),
      templateResults
    );
    const subText = resolveBindingPreview(
      cfg?.bindings?.sub ?? cfg?.sub,
      entities,
      typeof cfg?.sub === "string" ? cfg.sub : (subObj?.text ?? ""),
      templateResults
    );
    const barLabelStyle = textStyle(
      labelObj?.font ?? cfg?.label_font ?? cfg?.bindings?.label?.font,
      labelObj?.size ?? cfg?.label_size ?? cfg?.bindings?.label?.size,
      labelObj?.color ?? cfg?.label_color ?? cfg?.bindings?.label?.color,
      "montserrat",
      24,
      "#FFFFFF",
      0.75
    );
    const barSubStyle = textStyle(
      subObj?.font ?? cfg?.sub_font ?? cfg?.bindings?.sub?.font,
      subObj?.size ?? cfg?.sub_size ?? cfg?.bindings?.sub?.size,
      subObj?.color ?? cfg?.sub_color ?? cfg?.bindings?.sub?.color,
      "montserrat",
      18,
      "#FFC800",
      0.75
    );

    const isBarInactive = cfg?.active === false;
    const badgeLabel = isBarInactive ? "inactive" : resolved.source;
    const badgeColor = isBarInactive
      ? "bg-amber-500/20 text-amber-300 border-amber-500/40"
      : resolved.source === "override"
        ? "bg-sky-500/20 text-sky-300 border-sky-500/40"
        : resolved.source === "global"
          ? "bg-slate-700/60 text-slate-300 border-slate-600"
          : resolved.source === "blanked"
            ? "bg-amber-500/20 text-amber-300 border-amber-500/40"
            : "bg-slate-800/60 text-slate-500 border-slate-700";

    return (
      <div key={slot} className="flex flex-col items-center gap-1.5">
        <div className="flex w-[160px] items-center justify-between px-0.5">
          <span className="font-mono text-[9px] text-slate-500">{slot}</span>
          <span
            className={`rounded border px-1 py-0.2 text-[8px] font-medium uppercase ${badgeColor}`}
          >
            {badgeLabel}
          </span>
        </div>
        <button
          type="button"
          onClick={() => onSelect({ kind: "bar", slot })}
          className={`relative flex h-[80px] w-[160px] items-center rounded-md border bg-black text-left transition ${
            iconDef && !labelText && !subText ? "justify-center px-0" : "gap-2 px-2"
          } ${
            isSelected
              ? `border-sky-400 ring-2 ring-sky-400/50 ${isBarInactive ? "opacity-60 border-dashed" : ""}`
              : isBarInactive
                ? "border-dashed border-amber-500/50 opacity-45 hover:border-amber-400"
                : "border-slate-700 hover:border-slate-500"
          }`}
        >
          {resolved.source === "blanked" ? (
            <span className="w-full text-center font-mono text-[10px] text-amber-400/80">
              NULL (Blanked)
            </span>
          ) : cfg ? (
            iconDef ? (
              !labelText && !subText ? (
                <div className="flex h-full w-full items-center justify-center">
                  <svg
                    viewBox="0 0 24 24"
                    style={{
                      width: `${Math.min(76, Math.max(16, iconDef.size))}px`,
                      height: `${Math.min(76, Math.max(16, iconDef.size))}px`,
                      color: cfg.icon_color ?? "#FFFFFF"
                    }}
                  >
                    <path fill="currentColor" d={iconDef.path} />
                  </svg>
                </div>
              ) : (
                <>
                  <svg
                    viewBox="0 0 24 24"
                    className="shrink-0"
                    style={{
                      width: `${Math.min(56, Math.max(16, iconDef.size))}px`,
                      height: `${Math.min(56, Math.max(16, iconDef.size))}px`,
                      color: cfg.icon_color ?? "#FFC800"
                    }}
                  >
                    <path fill="currentColor" d={iconDef.path} />
                  </svg>
                  <div className="min-w-0 flex-1">
                    {subText && (
                      <div className="truncate leading-tight" style={barSubStyle}>
                        {subText}
                      </div>
                    )}
                    {labelText && (
                      <div className="truncate font-semibold leading-tight" style={barLabelStyle}>
                        {labelText}
                      </div>
                    )}
                  </div>
                </>
              )
            ) : (
              <div className="flex h-full w-full flex-col items-center justify-between pt-0 pb-[10px] text-center">
                <div className="w-full truncate leading-none" style={barSubStyle}>
                  {subText}
                </div>
                <div className="w-full truncate font-semibold leading-none" style={barLabelStyle}>
                  {labelText}
                </div>
              </div>
            )
          ) : (
            <span className="w-full text-center text-[11px] text-slate-500">{slot}</span>
          )}
        </button>

        {/* Physical button gestures below each 160x80 bar display */}
        <div className="flex items-center gap-1">
          {(["short", "long", "double"] as ButtonGesture[]).map((gesture) => {
            const btnRes = resolveButtonAction(
              device,
              activeLayer === "global" ? null : activePage,
              slot,
              gesture
            );
            const btnSel =
              selection?.kind === "button" &&
              selection.slot === slot &&
              selection.gesture === gesture;
            const hasBinding = btnRes.source !== "unset";
            const isBtnInactive = btnRes.config?.active === false;
            return (
              <button
                key={gesture}
                type="button"
                onClick={() => onSelect({ kind: "button", slot, gesture })}
                title={isBtnInactive ? `${slot} (${gesture}) · Inactive` : undefined}
                className={`rounded border px-2 py-0.5 text-[10px] font-medium capitalize transition ${
                  btnSel
                    ? `border-sky-400 bg-sky-500/20 text-sky-200 ${isBtnInactive ? "line-through opacity-75" : ""}`
                    : isBtnInactive
                      ? "border-dashed border-amber-500/50 bg-slate-900/80 text-amber-300/70 line-through"
                      : hasBinding
                        ? btnRes.source === "override"
                          ? "border-sky-600/60 bg-slate-800 text-sky-300"
                          : "border-slate-700 bg-slate-800/80 text-slate-200"
                        : "border-slate-800 bg-slate-900 text-slate-500 hover:border-slate-700"
                }`}
              >
                {gesture}
              </button>
            );
          })}
        </div>
      </div>
    );
  };

  return (
    <div className="flex flex-col items-center gap-4 rounded-xl border border-slate-800 bg-slate-900/70 p-5 shadow-xl">
      {/* Main 320x240 Enclosure */}
      <div className="flex flex-col items-center gap-2 rounded-2xl border border-slate-700/80 bg-slate-950/90 p-4 shadow-inner">
        <div className="overflow-hidden rounded-lg border-2 border-slate-700 shadow-lg">
          <div
            className="relative"
            style={{ width: "320px", height: "240px", backgroundColor: mainBg }}
            onClick={() => onSelect(null)}
          >
            {/* Active Page Widgets */}
            {activeLayer !== "global" &&
              pageWidgets.map((widget) => (
                <WidgetRenderer
                  key={`page-${widget.id}`}
                  widget={widget}
                  layerId={activeLayer}
                  isTopLayer={false}
                  pageCount={device.pages.length}
                  activePageIdx={activePageIdx}
                  activePageName={activePage?.name ?? ""}
                  entities={entities}
                  templateResults={templateResults}
                  selected={
                    selection?.kind === "widget" &&
                    selection.layerId === activeLayer &&
                    selection.widgetId === widget.id
                  }
                  onSelect={() =>
                    onSelect({ kind: "widget", layerId: activeLayer, widgetId: widget.id })
                  }
                />
              ))}

            {/* Global lv_layer_top() Additive Overlay */}
            {globalWidgets.map((widget) => (
              <WidgetRenderer
                key={`global-${widget.id}`}
                widget={widget}
                layerId="global"
                isTopLayer={true}
                pageCount={device.pages.length}
                activePageIdx={activePageIdx}
                activePageName={activePage?.name ?? ""}
                entities={entities}
                templateResults={templateResults}
                selected={
                  selection?.kind === "widget" &&
                  selection.layerId === "global" &&
                  selection.widgetId === widget.id
                }
                onSelect={() =>
                  onSelect({ kind: "widget", layerId: "global", widgetId: widget.id })
                }
              />
            ))}
          </div>
        </div>

        {/* Main Display Hardware Buttons (main_l and main_r at bottom-left & bottom-right bezel) */}
        <div className="flex w-full items-center justify-between gap-2 pt-1">
          {(["main_l", "main_r"] as const).map((mainSlot) => {
            const isRight = mainSlot === "main_r";
            const shortRes = resolveButtonAction(
              device,
              activeLayer === "global" ? null : activePage,
              mainSlot,
              "short"
            );
            const anyBound = (["short", "long", "double"] as ButtonGesture[]).some((g) => {
              const res = resolveButtonAction(
                device,
                activeLayer === "global" ? null : activePage,
                mainSlot,
                g
              );
              return res.source !== "unset" && res.config?.active !== false;
            });
            const btnCapSelected =
              selection?.kind === "button" && selection.slot === mainSlot;

            return (
              <div
                key={mainSlot}
                className={`flex items-center gap-2 ${isRight ? "flex-row-reverse" : "flex-row"}`}
              >
                <button
                  type="button"
                  onClick={() => onSelect({ kind: "button", slot: mainSlot, gesture: "short" })}
                  title={`${mainSlot} physical button`}
                  className={`flex h-6 w-6 items-center justify-center rounded border transition ${
                    btnCapSelected
                      ? "border-sky-400 bg-sky-500/20 ring-2 ring-sky-400/50"
                      : anyBound || (shortRes.source !== "unset" && shortRes.config?.active !== false)
                        ? "border-slate-500 bg-slate-800 hover:border-sky-400"
                        : "border-slate-700 bg-slate-900 hover:border-slate-500"
                  }`}
                >
                  <span className="h-3 w-3 rounded-[2px] border border-slate-500/80 bg-slate-700/80" />
                </button>
                <div className="flex items-center gap-1">
                  {(["short", "long", "double"] as ButtonGesture[]).map((gesture) => {
                    const btnRes = resolveButtonAction(
                      device,
                      activeLayer === "global" ? null : activePage,
                      mainSlot,
                      gesture
                    );
                    const btnSel =
                      selection?.kind === "button" &&
                      selection.slot === mainSlot &&
                      selection.gesture === gesture;
                    const hasBinding = btnRes.source !== "unset";
                    const isBtnInactive = btnRes.config?.active === false;
                    return (
                      <button
                        key={gesture}
                        type="button"
                        onClick={() => onSelect({ kind: "button", slot: mainSlot, gesture })}
                        title={isBtnInactive ? `${mainSlot} (${gesture}) · Inactive` : undefined}
                        className={`rounded border px-1.5 py-0.5 text-[10px] font-medium capitalize transition ${
                          btnSel
                            ? `border-sky-400 bg-sky-500/20 text-sky-200 ${isBtnInactive ? "line-through opacity-75" : ""}`
                            : isBtnInactive
                              ? "border-dashed border-amber-500/50 bg-slate-900/80 text-amber-300/70 line-through"
                              : hasBinding
                                ? btnRes.source === "override"
                                  ? "border-sky-600/60 bg-slate-800 text-sky-300"
                                  : "border-slate-700 bg-slate-800/80 text-slate-200"
                                : "border-slate-800 bg-slate-900 text-slate-500 hover:border-slate-700"
                        }`}
                      >
                        {gesture}
                      </button>
                    );
                  })}
                </div>
              </div>
            );
          })}
        </div>
      </div>

      {/* Modular Expansion Bars (1-3 bars, each with 2x 160x80 ST7735S) */}
      <div className="flex flex-col gap-3">
        {barIndices.map((barIdx) => {
          const leftSlot = `bar${barIdx}_l`;
          const rightSlot = `bar${barIdx}_r`;
          return (
            <div
              key={barIdx}
              className="flex items-center gap-3 rounded-xl border border-slate-800 bg-slate-950/80 px-3 py-2.5"
            >
              {renderBarSlot(leftSlot)}
              <div className="h-16 w-px bg-slate-800" />
              {renderBarSlot(rightSlot)}
            </div>
          );
        })}
      </div>
    </div>
  );
};
