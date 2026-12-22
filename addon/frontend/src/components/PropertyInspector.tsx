import React, { useEffect, useLayoutEffect, useRef, useState } from "react";
import { Copy, Play, Plus, RotateCcw, Trash2 } from "lucide-react";
import { previewScript, uploadIconSvg } from "../api/client";
import { buildMdiSvg, findMdiIcon } from "../data/mdiIcons";
import {
  FONT_FAMILIES,
  FONT_FAMILY_SIZES,
  MEDIA_ACTIONS,
  normalizeFontFamily,
  normalizeFontSize,
  WIDGET_TYPE_LABELS,
  type BarSlotConfig,
  type BindingSpec,
  type ButtonActionConfig,
  type ButtonGesture,
  type CanvasDrawOp,
  type DeviceRecord,
  type FontFamily,
  type FontSize,
  type HAEntity,
  type MediaActionType,
  type PageConfig,
  type SelectionTarget,
  type WidgetAlign,
  type WidgetConfig
} from "../types/homebutton";
import {
  resolveBarSlot,
  resolveButtonAction
} from "../utils/layerResolution";
import { EntityCombobox } from "./EntityCombobox";
import { MdiIconPicker } from "./MdiIconPicker";

interface PropertyInspectorProps {
  device: DeviceRecord;
  activeLayer: "global" | string;
  activePage: PageConfig | null;
  entities: HAEntity[];
  templateResults?: Record<string, string>;
  templateErrors?: Record<string, string>;
  selection: SelectionTarget;
  onUpdateDevice: (updater: (prev: DeviceRecord) => DeviceRecord) => void;
  onSelect: (target: SelectionTarget) => void;
}

const AutoGrowTextarea: React.FC<
  React.TextareaHTMLAttributes<HTMLTextAreaElement> & { minHeightPx?: number }
> = ({ value, className = "", minHeightPx = 56, style, ...props }) => {
  const ref = useRef<HTMLTextAreaElement | null>(null);

  useLayoutEffect(() => {
    const el = ref.current;
    if (!el) return;
    el.style.height = "auto";
    el.style.height = `${Math.max(minHeightPx, el.scrollHeight)}px`;
  }, [value, minHeightPx]);

  return (
    <textarea
      ref={ref}
      value={value}
      style={{ ...style, minHeight: `${minHeightPx}px` }}
      className={`w-full overflow-hidden resize-y ${className}`}
      {...props}
    />
  );
};

const PYTHON_SCRIPT_EXAMPLES: Record<
  "bar_graph" | "canvas",
  { returnDesc: string; code: string }
> = {
  bar_graph: {
    returnDesc: "bars ([{v, c}]), min, max, y_labels, x_labels",
    code: [
      "def render(ctx):",
      "    def price_color(p):",
      '        for limit, col in ((0.05, "#98FF98"), (0.10, "#00FF00"), (0.15, "#008000"), (0.20, "#F0E68C"), (0.25, "#FFD700"), (0.30, "#FF8C00"), (0.35, "#FF4500"), (0.40, "#FF0000")):',
      "            if p < limit:",
      "                return col",
      '        return "#800000"',
      '    raw_p = ctx.attr("sensor.next_6h_consumption_price", "prices") or [0.14, 0.08, 0.27, 0.19, 0.31]',
      '    raw_t = ctx.attr("sensor.next_6h_consumption_price", "time") or ["08:00", "14:00"]',
      '    vals = [float(x) for x in (raw_p if isinstance(raw_p, list) else str(raw_p).strip("[]").split(",")) if str(x).strip()]',
      '    times = [str(t).strip().strip("\\"\'") for t in (raw_t if isinstance(raw_t, list) else str(raw_t).strip("[]").split(",")) if str(t).strip()]',
      "    lo, hi = min(vals), max(vals)",
      '    bars = [{"v": v, "c": price_color(v)} for v in vals]',
      '    return {"min": lo, "max": hi, "y_labels": [f"{lo:.2f}", f"{hi:.2f}"], "x_labels": [times[0], times[-1]] if len(times) >= 2 else ["Now", "+6h"], "bars": bars}'
    ].join("\n")
  },
  canvas: {
    returnDesc: "draw (list of rect, fill_rect, line, text ops)",
    code: [
      "def render(ctx):",
      '    soc = ctx.num("sensor.sessy_all_soc", 75.0)',
      "    fill_w = max(0, min(20, int(soc * 20 / 100)))",
      '    col = "#22C55E" if soc >= 50 else "#F59E0B"',
      '    return {"draw": [',
      '        {"op": "rect", "x": 0, "y": 0, "w": 24, "h": 12, "c": "#FFFFFF"},',
      '        {"op": "fill_rect", "x": 24, "y": 3, "w": 2, "h": 6, "c": "#FFFFFF"},',
      '        {"op": "fill_rect", "x": 2, "y": 2, "w": fill_w, "h": 8, "c": col},',
      '        {"op": "text", "x": 28, "y": 0, "font": "montserrat", "size": 14, "c": "#FFFFFF", "text": f"{int(soc)}%"}',
      "    ]}"
    ].join("\n")
  }
};

const PythonScriptSection: React.FC<{
  kind: "bar_graph" | "canvas";
  script?: string;
  status: string | null;
  onChange: (nextScript: string) => void;
  onRunPreview: () => void;
}> = ({ kind, script, status, onChange, onRunPreview }) => {
  const example = PYTHON_SCRIPT_EXAMPLES[kind];
  return (
    <div className="flex flex-col gap-1.5">
      <div className="flex items-center justify-between">
        <label className="text-[11px] font-medium text-slate-300">
          Python Script (RestrictedPython, 500ms)
        </label>
        <button
          type="button"
          onClick={onRunPreview}
          className="flex items-center gap-1 rounded bg-sky-600 px-2 py-0.5 text-[10px] font-medium text-white hover:bg-sky-500"
        >
          <Play className="h-3 w-3" />
          Run Preview
        </button>
      </div>

      <AutoGrowTextarea
        minHeightPx={110}
        value={script ?? ""}
        onChange={(e) => onChange(e.target.value)}
        placeholder={example.code}
        className="rounded border border-slate-700 bg-slate-950 p-2 font-mono text-[11px] leading-relaxed text-slate-100"
      />

      {status && <span className="text-[10px] text-sky-400">{status}</span>}

      <div className="flex flex-col gap-1.5 rounded-lg border border-slate-800 bg-slate-950/70 p-2 text-[10px] leading-relaxed text-slate-400">
        <div>
          <strong className="text-slate-200">How Python scripts work:</strong> Define{" "}
          <code className="text-sky-300">def render(ctx):</code>. HomeButton Studio runs it
          server-side whenever a Home Assistant entity changes and pushes only the diff to your
          device. Leave blank to keep static values/primitives.
        </div>
        <div>
          <strong className="text-slate-200">Read HA data:</strong>{" "}
          <code className="text-slate-300">ctx.state(id)</code>,{" "}
          <code className="text-slate-300">ctx.num(id, 0.0)</code>,{" "}
          <code className="text-slate-300">ctx.attr(id, key)</code>,{" "}
          <code className="text-slate-300">ctx.history(id)</code>,{" "}
          <code className="text-slate-300">ctx.threshold_color(v, stops)</code>
        </div>
        <div>
          <strong className="text-slate-200">Return dict keys:</strong>{" "}
          <code className="text-slate-300">{example.returnDesc}</code>
        </div>
        <div className="flex items-center justify-between pt-0.5">
          <span className="font-semibold text-slate-300">Simple Example</span>
          <button
            type="button"
            onClick={() => onChange(example.code)}
            className="rounded border border-slate-700 bg-slate-900 px-2 py-0.5 text-[10px] text-sky-300 hover:border-sky-400"
          >
            Insert Example
          </button>
        </div>
        <pre className="overflow-x-auto rounded border border-slate-800/80 bg-slate-900/80 p-1.5 font-mono text-[10px] leading-snug text-emerald-300">
          {example.code}
        </pre>
      </div>
    </div>
  );
};

const TypographyControls: React.FC<{
  font?: FontFamily | number;
  size?: FontSize | number;
  color?: string;
  defaultFont?: FontFamily;
  defaultSize?: FontSize;
  defaultColor?: string;
  onChange: (next: { font: FontFamily; size: FontSize; color: string }) => void;
}> = ({
  font,
  size,
  color,
  defaultFont = "montserrat",
  defaultSize = 16,
  defaultColor = "#FFFFFF",
  onChange
}) => {
  const family = font !== undefined ? normalizeFontFamily(font) : defaultFont;
  const rawSize = size ?? (typeof font === "number" ? font : defaultSize);
  const activeSize = normalizeFontSize(family, rawSize);
  const activeColor = color ?? defaultColor;
  const validSizes = FONT_FAMILY_SIZES[family];

  return (
    <div className="grid grid-cols-3 gap-1.5">
      <div>
        <label className="block text-[10px] text-slate-400">Font Family</label>
        <select
          value={family}
          onChange={(e) => {
            const nextFamily = normalizeFontFamily(e.target.value);
            const nextSize = normalizeFontSize(nextFamily, activeSize);
            onChange({ font: nextFamily, size: nextSize, color: activeColor });
          }}
          className="w-full rounded border border-slate-700 bg-slate-900 px-1.5 py-1 text-xs text-white"
        >
          {FONT_FAMILIES.map((fam) => (
            <option key={fam} value={fam}>
              {fam}
            </option>
          ))}
        </select>
      </div>
      <div>
        <label className="block text-[10px] text-slate-400">Size</label>
        <select
          value={activeSize}
          onChange={(e) =>
            onChange({
              font: family,
              size: Number(e.target.value) as FontSize,
              color: activeColor
            })
          }
          className="w-full rounded border border-slate-700 bg-slate-900 px-1.5 py-1 text-xs text-white"
        >
          {validSizes.map((sz) => (
            <option key={sz} value={sz}>
              {sz} px
            </option>
          ))}
        </select>
      </div>
      <div>
        <label className="block text-[10px] text-slate-400">Color</label>
        <div className="flex items-center gap-1">
          <input
            type="color"
            value={activeColor}
            onChange={(e) =>
              onChange({ font: family, size: activeSize, color: e.target.value })
            }
            className="h-7 w-7 shrink-0 cursor-pointer rounded border border-slate-700 bg-slate-900"
          />
          <input
            type="text"
            value={activeColor}
            onChange={(e) =>
              onChange({ font: family, size: activeSize, color: e.target.value })
            }
            className="w-full min-w-0 rounded border border-slate-700 bg-slate-900 px-1 py-1 font-mono text-[10px] text-white"
          />
        </div>
      </div>
    </div>
  );
};

function toBindingSpec(val: string | number | BindingSpec | undefined): BindingSpec {
  if (typeof val === "object" && val !== null) return val;
  return { mode: "static", text: val !== undefined ? String(val) : "" };
}

const BindingEditor: React.FC<{
  title: string;
  spec: BindingSpec;
  entities: HAEntity[];
  templateResults?: Record<string, string>;
  templateErrors?: Record<string, string>;
  onChange: (next: BindingSpec) => void;
}> = ({ title, spec, entities, templateResults, templateErrors, onChange }) => {
  return (
    <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
      <div className="flex items-center justify-between">
        <span className="text-[11px] font-semibold uppercase tracking-wide text-slate-300">
          {title}
        </span>
        <select
          value={spec.mode}
          onChange={(e) =>
            onChange({
              ...spec,
              mode: e.target.value as BindingSpec["mode"]
            })
          }
          className="rounded border border-slate-700 bg-slate-900 px-2 py-0.5 text-[11px] text-slate-200"
        >
          <option value="static">Static</option>
          <option value="entity">Entity</option>
          <option value="template">Jinja2 Template</option>
        </select>
      </div>

      {spec.mode === "static" && (
        <input
          type="text"
          value={spec.text ?? ""}
          onChange={(e) => onChange({ ...spec, text: e.target.value })}
          placeholder="Static text"
          className="rounded border border-slate-700 bg-slate-900 px-2 py-1 text-xs text-white"
        />
      )}

      {spec.mode === "entity" && (
        <div className="flex flex-col gap-2">
          <EntityCombobox
            value={spec.entity_id ?? ""}
            entities={entities}
            onChange={(entity_id) => onChange({ ...spec, entity_id })}
            ariaLabel="HA Entity"
            placeholder="Search or type entity_id (e.g. sensor.temp)"
          />
          <div className="grid grid-cols-3 gap-1.5">
            <div>
              <label className="block text-[10px] text-slate-400">Decimals</label>
              <input
                type="number"
                value={spec.decimals ?? ""}
                onChange={(e) =>
                  onChange({
                    ...spec,
                    decimals: e.target.value === "" ? undefined : Number(e.target.value)
                  })
                }
                className="w-full rounded border border-slate-700 bg-slate-900 px-1.5 py-1 text-xs text-white"
              />
            </div>
            <div>
              <label className="block text-[10px] text-slate-400">Prefix</label>
              <input
                type="text"
                value={spec.prefix ?? ""}
                onChange={(e) => onChange({ ...spec, prefix: e.target.value })}
                className="w-full rounded border border-slate-700 bg-slate-900 px-1.5 py-1 text-xs text-white"
              />
            </div>
            <div>
              <label className="block text-[10px] text-slate-400">Suffix</label>
              <input
                type="text"
                value={spec.suffix ?? ""}
                onChange={(e) => onChange({ ...spec, suffix: e.target.value })}
                className="w-full rounded border border-slate-700 bg-slate-900 px-1.5 py-1 text-xs text-white"
              />
            </div>
          </div>
        </div>
      )}

      {spec.mode === "template" && (
        <div className="flex flex-col gap-1">
          <AutoGrowTextarea
            minHeightPx={56}
            value={spec.template ?? ""}
            onChange={(e) => onChange({ ...spec, template: e.target.value })}
            placeholder="{{ states('sensor.power') | float(0) | round(-2) }}"
            spellCheck={false}
            className="rounded border border-slate-700 bg-slate-900 px-2 py-1.5 font-mono text-[11px] leading-relaxed text-white focus:border-sky-500 focus:outline-none"
          />
          {spec.template && templateErrors && spec.template in templateErrors ? (
            <div className="rounded bg-rose-500/10 px-2 py-1 font-mono text-[10px] text-rose-300">
              {templateErrors[spec.template]}
            </div>
          ) : (
            spec.template &&
            templateResults &&
            spec.template in templateResults && (
              <div className="flex items-center justify-between rounded bg-slate-900/90 px-2 py-1 text-[10px]">
                <span className="text-slate-400">Preview</span>
                <span className="font-mono text-emerald-300">
                  {templateResults[spec.template] === ""
                    ? "(empty)"
                    : templateResults[spec.template]}
                </span>
              </div>
            )
          )}
        </div>
      )}

      <TypographyControls
        font={spec.font}
        size={spec.size}
        color={spec.color}
        onChange={(typo) => onChange({ ...spec, ...typo })}
      />
    </div>
  );
};

export const PropertyInspector: React.FC<PropertyInspectorProps> = ({
  device,
  activeLayer,
  activePage,
  entities,
  templateResults,
  templateErrors,
  selection,
  onUpdateDevice,
  onSelect
}) => {
  const [scriptStatus, setScriptStatus] = useState<string | null>(null);
  const [copyTargetLayer, setCopyTargetLayer] = useState<string>("");
  const [copyStatus, setCopyStatus] = useState<string | null>(null);
  const [batSocEntity, setBatSocEntity] = useState("sensor.sessy_all_soc");
  const [batChgEntity, setBatChgEntity] = useState("sensor.sessy_all_charge_power");
  const [batDisEntity, setBatDisEntity] = useState("sensor.sessy_all_discharge_power");
  const [batNomEntity, setBatNomEntity] = useState("binary_sensor.sessy_nul_op_meter");

  const selectedWidgetKey =
    selection?.kind === "widget" ? `${selection.layerId}:${selection.widgetId}` : "";

  useEffect(() => {
    setCopyTargetLayer("");
    setCopyStatus(null);
  }, [selectedWidgetKey]);

  const addWidgetToActiveLayer = (type: WidgetConfig["type"]) => {
    const id = `w_${type}_${Math.random().toString(36).slice(2, 6)}`;
    const base: WidgetConfig = {
      id,
      type,
      align: "top_left",
      x: 12,
      y: 40
    };
    if (type === "stat_block") {
      base.gap = 3;
      base.label = {
        mode: "static",
        text: "Sensor",
        font: "montserrat",
        size: 16,
        color: "#FFC800"
      };
      base.value = {
        mode: "static",
        text: "21.5",
        font: "montserrat",
        size: 28,
        color: "#FFFFFF"
      };
      base.unit = {
        mode: "static",
        text: "°C",
        font: "montserrat",
        size: 16,
        color: "#A6A6A6"
      };
    } else if (type === "icon_stat") {
      base.gap = 3;
      base.icon = "mdi_thermometer_24";
      base.icon_color = "#FFC800";
      base.label = {
        mode: "static",
        text: "Temp",
        font: "montserrat",
        size: 16,
        color: "#FFC800"
      };
      base.value = {
        mode: "static",
        text: "21.5",
        font: "montserrat",
        size: 24,
        color: "#FFFFFF"
      };
      base.unit = {
        mode: "static",
        text: "°C",
        font: "montserrat",
        size: 16,
        color: "#A6A6A6"
      };
    } else if (type === "media_player") {
      base.x = 20;
      base.y = 125;
      base.entity_id =
        entities.find((e) => e.entity_id.startsWith("media_player."))?.entity_id ??
        "media_player.living_room";
      base.show_cover = true;
      base.cover_size = 120;
      base.icon_color = "#FFC800";
      base.text_font = "montserrat";
      base.text_size = 14;
      base.text_color = "#FFFFFF";
    } else if (type === "bar_graph") {
      base.y = 100;
      base.h = 60;
      base.bar_w = 4;
      base.gap = 2;
      base.min_bar_h = 2;
      base.show_ticks = true;
      base.min = 0.08;
      base.max = 0.32;
      base.y_labels = ["0.08", "0.32"];
      base.x_labels = ["14:00", "20:00"];
      base.font = "montserrat";
      base.size = 14;
      base.color = "#94A3B8";
      base.bars = [
        { v: 0.14, c: "#008000" },
        { v: 0.08, c: "#00FF00" },
        { v: 0.27, c: "#FF8C00" }
      ];
    } else if (type === "arc_gauge") {
      base.min = 0;
      base.max = 100;
      base.color = "#38BDF8";
      base.label = { mode: "static", text: "SoC", font: "montserrat", size: 14, color: "#94A3B8" };
      base.binding = { mode: "static", text: "72" };
    } else if (type === "canvas") {
      base.align = "top_right";
      base.w = 64;
      base.h = 16;
      base.draw = [
        { op: "rect", x: 0, y: 0, w: 24, h: 12, c: "#FFFFFF" },
        { op: "fill_rect", x: 24, y: 3, w: 2, h: 6, c: "#FFFFFF" },
        { op: "fill_rect", x: 2, y: 2, w: 15, h: 8, c: "#22C55E" },
        { op: "text", x: 28, y: 0, font: "montserrat", size: 14, c: "#FFFFFF", text: "NoM" }
      ];
    } else if (type === "label") {
      base.font = "montserrat";
      base.size = 16;
      base.color = "#FFC800";
      base.binding = {
        mode: "static",
        text: "Label",
        font: "montserrat",
        size: 16,
        color: "#FFC800"
      };
    } else if (type === "clock") {
      base.fmt = "%H:%M";
      base.font = "montserrat";
      base.size = 18;
      base.color = "#FFFFFF";
    } else if (type === "divider") {
      base.w = 296;
      base.color = "#334155";
    } else if (type === "page_name") {
      base.align = "bottom_mid";
      base.x = 0;
      base.y = 12;
      base.font = "montserrat";
      base.size = 16;
      base.color = "#FFFFFF";
    } else if (type === "page_dots") {
      base.align = "top_mid";
      base.x = 0;
      base.y = 10;
      base.active_color = "#38BDF8";
    } else if (type === "icon") {
      base.align = "top_left";
      base.x = 12;
      base.y = 40;
      base.icon = "mdi_lightbulb_48";
      base.icon_color = "#FF7F00";
    }

    onUpdateDevice((prev) => {
      if (activeLayer === "global") {
        const widgets = [...(prev.global.main?.widgets ?? []), base];
        return {
          ...prev,
          global: { ...prev.global, main: { ...prev.global.main, widgets } }
        };
      }
      return {
        ...prev,
        pages: prev.pages.map((p) =>
          p.id === activeLayer
            ? {
                ...p,
                main: { ...p.main, widgets: [...(p.main?.widgets ?? []), base] }
              }
            : p
        )
      };
    });
    onSelect({ kind: "widget", layerId: activeLayer, widgetId: base.id });
  };

  if (!selection) {
    return (
      <div className="flex flex-col gap-4 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <div>
          <h2 className="text-sm font-semibold text-white">Property Inspector</h2>
          <p className="mt-1 text-xs text-slate-400">
            Click any widget, 160×80 mini-display, or button gesture on the hardware canvas to
            configure it, or add a widget to the active layer.
          </p>
        </div>

        <div>
          <span className="mb-2 block text-xs font-medium text-slate-300">
            Add Widget to {activeLayer === "global" ? "Global (lv_layer_top)" : activePage?.name}
          </span>
          <div className="grid grid-cols-2 gap-1.5">
            {(
              [
                "stat_block",
                "icon_stat",
                "media_player",
                "bar_graph",
                "arc_gauge",
                "canvas",
                "label",
                "clock",
                "icon",
                "page_name",
                "page_dots",
                "divider"
              ] as WidgetConfig["type"][]
            ).map((wt) => (
              <button
                key={wt}
                type="button"
                onClick={() => addWidgetToActiveLayer(wt)}
                className="flex items-center gap-1.5 rounded-lg border border-slate-700 bg-slate-800/80 px-2.5 py-1.5 text-xs text-slate-200 hover:border-sky-400 hover:text-sky-200"
              >
                <Plus className="h-3.5 w-3.5 text-sky-400" />
                {WIDGET_TYPE_LABELS[wt]}
              </button>
            ))}
          </div>
        </div>
      </div>
    );
  }

  if (selection.kind === "widget") {
    const layer =
      selection.layerId === "global"
        ? device.global
        : device.pages.find((p) => p.id === selection.layerId);
    const widget = layer?.main?.widgets?.find((w) => w.id === selection.widgetId);
    if (!widget) return null;

    const patchWidget = (patch: Partial<WidgetConfig>) => {
      onUpdateDevice((prev) => {
        if (selection.layerId === "global") {
          return {
            ...prev,
            global: {
              ...prev.global,
              main: {
                ...prev.global.main,
                widgets: (prev.global.main?.widgets ?? []).map((w) =>
                  w.id === widget.id ? { ...w, ...patch } : w
                )
              }
            }
          };
        }
        return {
          ...prev,
          pages: prev.pages.map((p) =>
            p.id === selection.layerId
              ? {
                  ...p,
                  main: {
                    ...p.main,
                    widgets: (p.main?.widgets ?? []).map((w) =>
                      w.id === widget.id ? { ...w, ...patch } : w
                    )
                  }
                }
              : p
          )
        };
      });
    };

    const deleteWidget = () => {
      onUpdateDevice((prev) => {
        if (selection.layerId === "global") {
          return {
            ...prev,
            global: {
              ...prev.global,
              main: {
                ...prev.global.main,
                widgets: (prev.global.main?.widgets ?? []).filter((w) => w.id !== widget.id)
              }
            }
          };
        }
        return {
          ...prev,
          pages: prev.pages.map((p) =>
            p.id === selection.layerId
              ? {
                  ...p,
                  main: {
                    ...p.main,
                    widgets: (p.main?.widgets ?? []).filter((w) => w.id !== widget.id)
                  }
                }
              : p
          )
        };
      });
      onSelect(null);
    };

    const copyTargetOptions: Array<{ id: string; label: string }> = [
      ...device.pages.map((p) => ({
        id: p.id,
        label:
          p.id === selection.layerId
            ? `${p.name || p.id} (current)`
            : p.name || p.id
      })),
      {
        id: "global",
        label:
          selection.layerId === "global"
            ? "Global · lv_layer_top (current)"
            : "Global · lv_layer_top"
      }
    ];

    const defaultCopyTarget =
      device.pages.find((p) => p.id !== selection.layerId)?.id ??
      (selection.layerId !== "global" ? "global" : selection.layerId);

    const effectiveCopyTarget =
      copyTargetLayer && copyTargetOptions.some((o) => o.id === copyTargetLayer)
        ? copyTargetLayer
        : defaultCopyTarget;

    const copyWidgetToTarget = () => {
      const targetLayerId = effectiveCopyTarget;
      const existingIds = new Set(
        (targetLayerId === "global"
          ? device.global.main?.widgets ?? []
          : device.pages.find((p) => p.id === targetLayerId)?.main?.widgets ?? []
        ).map((w) => w.id)
      );
      let newId = `w_${widget.type}_${Math.random().toString(36).slice(2, 6)}`;
      while (existingIds.has(newId)) {
        newId = `w_${widget.type}_${Math.random().toString(36).slice(2, 6)}`;
      }

      const cloned: WidgetConfig = {
        ...(JSON.parse(JSON.stringify(widget)) as WidgetConfig),
        id: newId
      };
      if (targetLayerId === selection.layerId) {
        cloned.y = (cloned.y ?? 0) + 12;
      }

      onUpdateDevice((prev) => {
        if (targetLayerId === "global") {
          return {
            ...prev,
            global: {
              ...prev.global,
              main: {
                ...prev.global.main,
                widgets: [...(prev.global.main?.widgets ?? []), cloned]
              }
            }
          };
        }
        return {
          ...prev,
          pages: prev.pages.map((p) =>
            p.id === targetLayerId
              ? {
                  ...p,
                  main: {
                    ...p.main,
                    widgets: [...(p.main?.widgets ?? []), cloned]
                  }
                }
              : p
          )
        };
      });

      const targetName =
        targetLayerId === "global"
          ? "Global"
          : device.pages.find((p) => p.id === targetLayerId)?.name || targetLayerId;
      setCopyStatus(`Copied to ${targetName} (${newId})`);
    };

    const runScriptPreview = async () => {
      if (!widget.script) return;
      setScriptStatus("Running RestrictedPython...");
      try {
        const res = await previewScript(widget.script);
        patchWidget(res as Partial<WidgetConfig>);
        setScriptStatus("Preview updated");
      } catch (err) {
        setScriptStatus(err instanceof Error ? err.message : "Script error");
      }
    };

    return (
      <div className="flex flex-col gap-3 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <div className="flex items-center justify-between border-b border-slate-800 pb-2">
          <div>
            <div className="text-sm font-semibold text-white">{widget.id}</div>
            <div className="font-mono text-[10px] text-sky-400">
              {WIDGET_TYPE_LABELS[widget.type]} ·{" "}
              {selection.layerId === "global" ? "lv_layer_top" : selection.layerId}
            </div>
          </div>
          <button
            type="button"
            onClick={deleteWidget}
            className="rounded border border-slate-700 p-1.5 text-slate-400 hover:border-rose-500 hover:text-rose-400"
            title="Delete widget"
          >
            <Trash2 className="h-3.5 w-3.5" />
          </button>
        </div>

        {/* Active Toggle */}
        <label className="flex items-center justify-between rounded-lg border border-slate-800 bg-slate-950/60 px-2.5 py-1.5 text-xs text-slate-200">
          <span className="flex items-center gap-2 font-medium">
            <input
              type="checkbox"
              checked={widget.active !== false}
              onChange={(e) => patchWidget({ active: e.target.checked })}
              className="rounded border-slate-700 bg-slate-900"
            />
            Active
          </span>
          {widget.active === false && (
            <span className="text-[10px] text-amber-300">Hidden on device</span>
          )}
        </label>

        {/* Copy Widget to Page / Layer */}
        <div className="flex flex-col gap-1">
          <div className="flex items-center gap-1.5">
            <select
              aria-label="Copy widget destination"
              value={effectiveCopyTarget}
              onChange={(e) => {
                setCopyTargetLayer(e.target.value);
                setCopyStatus(null);
              }}
              className="min-w-0 flex-1 rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
            >
              {copyTargetOptions.map((opt) => (
                <option key={opt.id} value={opt.id}>
                  {opt.label}
                </option>
              ))}
            </select>
            <button
              type="button"
              onClick={copyWidgetToTarget}
              className="flex shrink-0 items-center gap-1 rounded border border-slate-700 bg-slate-800/80 px-2.5 py-1 text-xs font-medium text-slate-200 hover:border-sky-500 hover:text-white"
              title="Copy widget to selected page or global layer"
            >
              <Copy className="h-3.5 w-3.5" />
              Copy to Page
            </button>
          </div>
          {copyStatus && <span className="text-[10px] text-emerald-400">{copyStatus}</span>}
        </div>

        {/* Common Alignment & Coordinates */}
        <div className="grid grid-cols-3 gap-2">
          <div>
            <label className="block text-[10px] text-slate-400">Align</label>
            <select
              aria-label="Widget Align"
              value={widget.align ?? "top_left"}
              onChange={(e) => patchWidget({ align: e.target.value as WidgetAlign })}
              className="w-full rounded border border-slate-700 bg-slate-950 px-1.5 py-1 text-xs text-white"
            >
              <option value="top_left">Top Left</option>
              <option value="top_mid">Top Center</option>
              <option value="top_right">Top Right</option>
              <option value="center">Center</option>
              <option value="bottom_left">Bottom Left</option>
              <option value="bottom_mid">Bottom Center</option>
              <option value="bottom_right">Bottom Right</option>
            </select>
          </div>
          <div>
            <label className="block text-[10px] text-slate-400">X</label>
            <input
              type="number"
              value={widget.x ?? 0}
              onChange={(e) => patchWidget({ x: Number(e.target.value) })}
              className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
            />
          </div>
          <div>
            <label className="block text-[10px] text-slate-400">Y</label>
            <input
              type="number"
              value={widget.y ?? 0}
              onChange={(e) => patchWidget({ y: Number(e.target.value) })}
              className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
            />
          </div>
        </div>

        {(widget.type === "stat_block" || widget.type === "icon_stat") && (
          <>
            <div>
              <label className="block text-[10px] text-slate-400">Label–Value Gap (px)</label>
              <input
                type="number"
                min={-4}
                max={24}
                value={widget.gap ?? 0}
                onChange={(e) => patchWidget({ gap: Number(e.target.value) })}
                className="w-24 rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
              />
            </div>
            {widget.type === "icon_stat" && (
              <MdiIconPicker
                value={widget.icon}
                color={widget.icon_color ?? "#38BDF8"}
                onSelect={(assetId) => patchWidget({ icon: assetId })}
              />
            )}
            <BindingEditor
              title="Label Binding"
              spec={toBindingSpec(widget.label)}
              entities={entities}
              templateResults={templateResults}
              templateErrors={templateErrors}
              onChange={(next) => patchWidget({ label: next })}
            />
            <BindingEditor
              title="Value Binding"
              spec={toBindingSpec(widget.value)}
              entities={entities}
              templateResults={templateResults}
              templateErrors={templateErrors}
              onChange={(next) => patchWidget({ value: next })}
            />
            <BindingEditor
              title="Unit Binding (Optional)"
              spec={toBindingSpec(widget.unit)}
              entities={entities}
              templateResults={templateResults}
              templateErrors={templateErrors}
              onChange={(next) => patchWidget({ unit: next })}
            />
          </>
        )}

        {widget.type === "clock" && (
          <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
            <span className="text-[11px] font-semibold uppercase tracking-wide text-slate-300">
              Clock Format & Typography
            </span>
            <div>
              <label className="block text-[10px] text-slate-400">strftime Format</label>
              <input
                type="text"
                value={widget.fmt ?? "%H:%M"}
                onChange={(e) => patchWidget({ fmt: e.target.value })}
                placeholder="%H:%M"
                className="w-full rounded border border-slate-700 bg-slate-900 px-2 py-1 font-mono text-xs text-white"
              />
            </div>
            <TypographyControls
              font={widget.font}
              size={widget.size}
              color={widget.color}
              defaultFont="montserrat"
              defaultSize={18}
              defaultColor="#FFFFFF"
              onChange={(typo) => patchWidget(typo)}
            />
          </div>
        )}

        {widget.type === "page_name" && (
          <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
            <span className="text-[11px] font-semibold uppercase tracking-wide text-slate-300">
              Active Page Name Typography
            </span>
            <TypographyControls
              font={widget.font}
              size={widget.size}
              color={widget.color}
              defaultFont="montserrat"
              defaultSize={16}
              defaultColor="#FFFFFF"
              onChange={(typo) => patchWidget(typo)}
            />
          </div>
        )}

        {widget.type === "page_dots" && (
          <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
            <span className="text-[11px] font-semibold uppercase tracking-wide text-slate-300">
              Page Dots Indicator
            </span>
            <div>
              <label className="block text-[10px] text-slate-400">Active Dot Color</label>
              <div className="flex items-center gap-1.5">
                <input
                  type="color"
                  value={widget.active_color ?? "#38BDF8"}
                  onChange={(e) => patchWidget({ active_color: e.target.value })}
                  className="h-8 w-10 cursor-pointer rounded border border-slate-700 bg-slate-950"
                />
                <input
                  type="text"
                  value={widget.active_color ?? "#38BDF8"}
                  onChange={(e) => patchWidget({ active_color: e.target.value })}
                  className="flex-1 rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs font-mono text-white"
                />
              </div>
            </div>
          </div>
        )}

        {widget.type === "icon" && (() => {
          const sizeMatch = /_(\d+)$/.exec(widget.icon ?? "");
          const curDef = findMdiIcon(widget.icon);
          const curSize = sizeMatch ? Number(sizeMatch[1]) : (curDef?.size ?? 48);
          const updateIconSize = (nextSize: number) => {
            const stem = (widget.icon ?? "mdi_lightbulb_48").replace(/_\d+$/, "");
            const nextId = `${stem}_${nextSize}`;
            patchWidget({ icon: nextId });
            if (curDef) {
              const svg = buildMdiSvg({ ...curDef, size: nextSize }, "#FFFFFF");
              void uploadIconSvg(nextId, svg, nextSize, nextSize, "A8").catch(() => {});
            }
          };
          return (
            <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
              <div>
                <label className="block text-[10px] text-slate-400">Icon Size (px)</label>
                <select
                  aria-label="Icon Size"
                  value={curSize}
                  onChange={(e) => updateIconSize(Number(e.target.value))}
                  className="w-full rounded border border-slate-700 bg-slate-900 px-2 py-1 text-xs text-white"
                >
                  {[20, 24, 30, 40, 48, 60, 80].map((sz) => (
                    <option key={sz} value={sz}>
                      {sz} × {sz} px
                    </option>
                  ))}
                </select>
              </div>
              <MdiIconPicker
                value={widget.icon}
                color={widget.icon_color ?? "#FFFFFF"}
                targetSize={curSize}
                onSelect={(assetId) => patchWidget({ icon: assetId })}
              />
              <div>
                <label className="block text-[10px] text-slate-400">Icon Color</label>
                <div className="flex items-center gap-1.5">
                  <input
                    type="color"
                    value={widget.icon_color ?? "#FFFFFF"}
                    onChange={(e) => patchWidget({ icon_color: e.target.value })}
                    className="h-8 w-10 cursor-pointer rounded border border-slate-700 bg-slate-950"
                  />
                  <input
                    type="text"
                    value={widget.icon_color ?? "#FFFFFF"}
                    onChange={(e) => patchWidget({ icon_color: e.target.value })}
                    className="flex-1 rounded border border-slate-700 bg-slate-950 px-2 py-1 font-mono text-xs text-white"
                  />
                </div>
              </div>
            </div>
          );
        })()}

        {widget.type === "media_player" && (() => {
          const mediaEntities = entities.filter((e) => e.entity_id.startsWith("media_player."));
          const boundEntity = widget.entity_id
            ? entities.find((e) => e.entity_id === widget.entity_id)
            : undefined;
          const attrs = (boundEntity?.attributes ?? {}) as Record<string, unknown>;

          const autoMapMediaBars = () => {
            const targetEntity = widget.entity_id || "";
            const slotOrder: Array<[string, MediaActionType]> =
              device.bar_count >= 3
                ? [
                    ["bar1_r", "media_play_pause"],
                    ["bar2_l", "media_prev"],
                    ["bar2_r", "media_next"],
                    ["bar3_l", "media_vol_down"],
                    ["bar3_r", "media_vol_up"]
                  ]
                : device.bar_count === 2
                  ? [
                      ["bar1_r", "media_play_pause"],
                      ["bar2_l", "media_prev"],
                      ["bar2_r", "media_next"]
                    ]
                  : [["bar1_r", "media_play_pause"]];

            onUpdateDevice((prev) => {
              const applyToLayer = <T extends { bars?: Record<string, BarSlotConfig | null>; buttons?: Record<string, Partial<Record<ButtonGesture, ButtonActionConfig>>> }>(layerObj: T): T => {
                const nextBars = { ...(layerObj.bars ?? {}) };
                const nextButtons = { ...(layerObj.buttons ?? {}) };
                slotOrder.forEach(([slotName, actionId]) => {
                  const act = MEDIA_ACTIONS.find((a) => a.id === actionId);
                  if (!act) return;
                  nextBars[slotName] = {
                    icon: act.icon,
                    icon_color: "#FFFFFF",
                    label: "",
                    ...(actionId === "media_play_pause" && targetEntity
                      ? {
                          bindings: {
                            icon: {
                              mode: "media_transport",
                              entity_id: targetEntity,
                              playing_icon: "mdi_pause_48",
                              paused_icon: "mdi_play_48"
                            }
                          }
                        }
                      : {})
                  };
                  nextButtons[slotName] = {
                    ...(nextButtons[slotName] ?? {}),
                    short: {
                      ...(nextButtons[slotName]?.short ?? {}),
                      media_action: act.id,
                      media_entity_id: targetEntity || undefined,
                      flash_color: widget.icon_color ?? "#FFC800"
                    }
                  };
                });
                return { ...layerObj, bars: nextBars, buttons: nextButtons };
              };

              if (selection.layerId === "global") {
                return { ...prev, global: applyToLayer(prev.global) };
              }
              return {
                ...prev,
                pages: prev.pages.map((p) => (p.id === selection.layerId ? applyToLayer(p) : p))
              };
            });
          };

          return (
            <div className="flex flex-col gap-2.5 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
              <span className="text-[11px] font-semibold uppercase tracking-wide text-slate-300">
                Media Player Entity & Cover Art (OBIC RGB565)
              </span>

              <EntityCombobox
                value={widget.entity_id ?? ""}
                entities={mediaEntities}
                onChange={(entity_id) => patchWidget({ entity_id })}
                ariaLabel="Media Player Entity"
                placeholder="Search media_player entity..."
              />

              {boundEntity && (
                <div className="rounded border border-slate-800 bg-slate-900/70 p-2 font-mono text-[10px] text-slate-300">
                  <div>state: {boundEntity.state}</div>
                  {attrs.media_title ? <div className="truncate">title: {String(attrs.media_title)}</div> : null}
                  {attrs.media_artist ? <div className="truncate">artist: {String(attrs.media_artist)}</div> : null}
                  {attrs.media_album_name ? <div className="truncate">album: {String(attrs.media_album_name)}</div> : null}
                  {attrs.entity_picture ? <div className="truncate text-sky-400">picture: {String(attrs.entity_picture)}</div> : null}
                </div>
              )}

              <div className="grid grid-cols-2 gap-2">
                <label className="flex items-center gap-1.5 text-xs text-slate-200">
                  <input
                    type="checkbox"
                    checked={widget.show_cover !== false}
                    onChange={(e) => patchWidget({ show_cover: e.target.checked })}
                    className="rounded border-slate-700 bg-slate-900"
                  />
                  Show Cover
                </label>
                <label className="flex items-center gap-1.5 text-xs text-slate-200">
                  <input
                    type="checkbox"
                    checked={widget.show_state !== false}
                    onChange={(e) => patchWidget({ show_state: e.target.checked })}
                    className="rounded border-slate-700 bg-slate-900"
                  />
                  Show State
                </label>
                <div>
                  <label className="block text-[10px] text-slate-400">Cover Size (px)</label>
                  <input
                    type="number"
                    min={16}
                    max={120}
                    value={widget.cover_size ?? 120}
                    onChange={(e) =>
                      patchWidget({
                        cover_size: Math.max(16, Math.min(120, Number(e.target.value) || 120))
                      })
                    }
                    className="w-full rounded border border-slate-700 bg-slate-900 px-2 py-1 text-xs text-white"
                  />
                </div>
                <div>
                  <label className="block text-[10px] text-slate-400">Icon Color</label>
                  <input
                    type="color"
                    value={widget.icon_color ?? "#FFC800"}
                    onChange={(e) => patchWidget({ icon_color: e.target.value })}
                    className="h-7 w-full cursor-pointer rounded border border-slate-700 bg-slate-900"
                  />
                </div>
              </div>

              <TypographyControls
                font={widget.text_font}
                size={widget.text_size}
                color={widget.text_color}
                defaultFont="montserrat"
                defaultSize={14}
                defaultColor="#FFFFFF"
                onChange={(typo) =>
                  patchWidget({
                    text_font: typo.font,
                    text_size: typo.size,
                    text_color: typo.color
                  })
                }
              />

              <button
                type="button"
                onClick={autoMapMediaBars}
                className="rounded-lg border border-sky-500/40 bg-sky-500/15 px-2.5 py-1.5 text-xs font-medium text-sky-200 hover:bg-sky-500/25"
              >
                Map Playback Actions to Bars (Play/Pause, Prev, Next, Vol -, Vol +)
              </button>
            </div>
          );
        })()}

        {widget.type === "label" && (
          <BindingEditor
            title="Label Text Binding"
            spec={toBindingSpec(
              widget.binding ?? {
                mode: "static",
                text: widget.text ?? "Label",
                font: widget.font,
                size: widget.size,
                color: widget.color
              }
            )}
            entities={entities}
            templateResults={templateResults}
            templateErrors={templateErrors}
            onChange={(next) =>
              patchWidget({
                binding: next,
                text: next.text,
                font: next.font,
                size: next.size,
                color: next.color
              })
            }
          />
        )}

        {widget.type === "arc_gauge" && (
          <>
            <BindingEditor
              title="Gauge Value Binding"
              spec={toBindingSpec(widget.binding ?? widget.value)}
              entities={entities}
              templateResults={templateResults}
              templateErrors={templateErrors}
              onChange={(next) => patchWidget({ binding: next })}
            />
            <div className="grid grid-cols-3 gap-2">
              <div>
                <label className="block text-[10px] text-slate-400">Min</label>
                <input
                  type="number"
                  value={widget.min ?? 0}
                  onChange={(e) => patchWidget({ min: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
                />
              </div>
              <div>
                <label className="block text-[10px] text-slate-400">Max</label>
                <input
                  type="number"
                  value={widget.max ?? 100}
                  onChange={(e) => patchWidget({ max: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
                />
              </div>
              <div>
                <label className="block text-[10px] text-slate-400">Arc Color</label>
                <input
                  type="color"
                  value={widget.color ?? "#38BDF8"}
                  onChange={(e) => patchWidget({ color: e.target.value })}
                  className="h-7 w-full cursor-pointer rounded border border-slate-700 bg-slate-950"
                />
              </div>
            </div>
          </>
        )}

        {widget.type === "bar_graph" && (
          <div className="flex flex-col gap-2">
            <div className="grid grid-cols-4 gap-1.5">
              <div>
                <label className="block text-[10px] text-slate-400">H</label>
                <input
                  type="number"
                  value={widget.h ?? 60}
                  onChange={(e) => patchWidget({ h: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-1.5 py-1 text-xs text-white"
                />
              </div>
              <div>
                <label className="block text-[10px] text-slate-400">Bar W</label>
                <input
                  type="number"
                  value={widget.bar_w ?? 3}
                  onChange={(e) => patchWidget({ bar_w: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-1.5 py-1 text-xs text-white"
                />
              </div>
              <div>
                <label className="block text-[10px] text-slate-400">Min</label>
                <input
                  type="number"
                  step="0.01"
                  value={widget.min ?? 0}
                  onChange={(e) => patchWidget({ min: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-1.5 py-1 text-xs text-white"
                />
              </div>
              <div>
                <label className="block text-[10px] text-slate-400">Max</label>
                <input
                  type="number"
                  step="0.01"
                  value={widget.max ?? 1}
                  onChange={(e) => patchWidget({ max: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-1.5 py-1 text-xs text-white"
                />
              </div>
            </div>

            <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
              <span className="text-[11px] font-semibold uppercase tracking-wide text-slate-300">
                Axis Labels Typography
              </span>
              <TypographyControls
                font={widget.font}
                size={widget.size}
                color={widget.color}
                defaultFont="montserrat"
                defaultSize={14}
                defaultColor="#94A3B8"
                onChange={(typo) => patchWidget(typo)}
              />
            </div>

            <PythonScriptSection
              kind="bar_graph"
              script={widget.script}
              status={scriptStatus}
              onChange={(nextScript) => patchWidget({ script: nextScript })}
              onRunPreview={() => void runScriptPreview()}
            />
          </div>
        )}

        {widget.type === "canvas" && (
          <div className="flex flex-col gap-2.5">
            <p className="rounded border border-slate-800 bg-slate-950/70 p-2 text-[10px] leading-relaxed text-slate-400">
              <strong className="text-slate-200">How Battery Card works:</strong> Static{" "}
              <span className="font-mono text-slate-300">Draw Primitives</span> define the
              background/shapes. To update live from Home Assistant, attach a{" "}
              <span className="font-mono text-slate-300">Python Script</span> (
              <span className="font-mono text-sky-300">def render(ctx)</span>) below — it
              re-runs whenever linked entities change and pushes fresh draw ops via{" "}
              <span className="font-mono text-slate-300">ui.patch</span>.
            </p>

            <div className="grid grid-cols-2 gap-2">
              <div>
                <label className="block text-[10px] text-slate-400">Width</label>
                <input
                  type="number"
                  value={widget.w ?? 64}
                  onChange={(e) => patchWidget({ w: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
                />
              </div>
              <div>
                <label className="block text-[10px] text-slate-400">Height</label>
                <input
                  type="number"
                  value={widget.h ?? 16}
                  onChange={(e) => patchWidget({ h: Number(e.target.value) })}
                  className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
                />
              </div>
            </div>

            <div className="flex flex-col gap-1.5 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
              <div className="flex items-center justify-between">
                <span className="text-[11px] font-semibold text-slate-200">
                  Home Assistant Battery Binding
                </span>
                <button
                  type="button"
                  onClick={() => {
                    const generated = [
                      "def render(ctx):",
                      `    soc = ctx.num("${batSocEntity}", 0.0)`,
                      `    chg = ctx.num("${batChgEntity}", 0.0)`,
                      `    dis = ctx.num("${batDisEntity}", 0.0)`,
                      `    nom = ctx.state("${batNomEntity}") == "on"`,
                      "    soc = 0.0 if soc < 0 else (100.0 if soc > 89 else soc)",
                      "    fill_w = int((soc * 20.0) / 100.0)",
                      '    fill_c = "#22C55E" if soc >= 50 else ("#F59E0B" if soc >= 20 else "#EF4444")',
                      "    ops = [",
                      '        {"op": "rect", "x": 0, "y": 0, "w": 24, "h": 12, "c": "#FFFFFF"},',
                      '        {"op": "fill_rect", "x": 24, "y": 3, "w": 2, "h": 6, "c": "#FFFFFF"},',
                      "    ]",
                      "    if fill_w > 0:",
                      '        ops.append({"op": "fill_rect", "x": 2, "y": 2, "w": fill_w, "h": 8, "c": fill_c})',
                      "    if dis > 0.01:",
                      '        c = "#EF4444"',
                      "        ops.extend([",
                      '            {"op": "fill_rect", "x": 34, "y": 0, "w": 3, "h": 6, "c": c},',
                      '            {"op": "fill_rect", "x": 30, "y": 6, "w": 11, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 31, "y": 7, "w": 9, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 32, "y": 8, "w": 7, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 33, "y": 9, "w": 5, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 34, "y": 10, "w": 3, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 35, "y": 11, "w": 1, "h": 1, "c": c},',
                      "        ])",
                      "    elif chg > 0.01:",
                      '        c = "#22C55E"',
                      "        ops.extend([",
                      '            {"op": "fill_rect", "x": 35, "y": 0, "w": 1, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 34, "y": 1, "w": 3, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 33, "y": 2, "w": 5, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 32, "y": 3, "w": 7, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 31, "y": 4, "w": 9, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 30, "y": 5, "w": 11, "h": 1, "c": c},',
                      '            {"op": "fill_rect", "x": 34, "y": 6, "w": 3, "h": 6, "c": c},',
                      "        ])",
                      "    elif nom:",
                      '        ops.append({"op": "text", "x": 28, "y": 0, "font": "montserrat", "size": 14, "c": "#FFFFFF", "text": "NoM"})',
                      '    return {"draw": ops}'
                    ].join("\n");
                    patchWidget({ script: generated });
                    setScriptStatus("Generated battery script — click Run Preview or Save & Push.");
                  }}
                  className="rounded bg-emerald-600 px-2 py-0.5 text-[10px] font-semibold text-white hover:bg-emerald-500"
                >
                  Apply to Script
                </button>
              </div>
              <div className="grid grid-cols-2 gap-1.5">
                <div>
                  <label className="mb-0.5 block text-[9px] text-slate-400">SoC (%) Entity</label>
                  <EntityCombobox
                    compact
                    value={batSocEntity}
                    entities={entities}
                    onChange={setBatSocEntity}
                    ariaLabel="SoC Entity"
                    placeholder="sensor.battery_soc"
                  />
                </div>
                <div>
                  <label className="mb-0.5 block text-[9px] text-slate-400">NoM Binary Sensor</label>
                  <EntityCombobox
                    compact
                    value={batNomEntity}
                    entities={entities}
                    onChange={setBatNomEntity}
                    ariaLabel="NoM Binary Sensor"
                    placeholder="binary_sensor..."
                  />
                </div>
                <div>
                  <label className="mb-0.5 block text-[9px] text-slate-400">Charge Power Entity</label>
                  <EntityCombobox
                    compact
                    value={batChgEntity}
                    entities={entities}
                    onChange={setBatChgEntity}
                    ariaLabel="Charge Power Entity"
                    placeholder="sensor.charge_power"
                  />
                </div>
                <div>
                  <label className="mb-0.5 block text-[9px] text-slate-400">Discharge Power Entity</label>
                  <EntityCombobox
                    compact
                    value={batDisEntity}
                    entities={entities}
                    onChange={setBatDisEntity}
                    ariaLabel="Discharge Power Entity"
                    placeholder="sensor.discharge_power"
                  />
                </div>
              </div>
            </div>

            <div className="flex items-center justify-between">
              <span className="text-[11px] font-medium text-slate-300">
                Draw Primitives ({widget.draw?.length ?? 0})
              </span>
              <button
                type="button"
                onClick={() =>
                  patchWidget({
                    draw: [
                      ...(widget.draw ?? []),
                      { op: "fill_rect", x: 0, y: 0, w: 12, h: 8, c: "#22C55E" }
                    ]
                  })
                }
                className="rounded border border-slate-700 px-2 py-0.5 text-[10px] text-slate-200 hover:border-sky-400"
              >
                + Op
              </button>
            </div>
            <div className="flex max-h-48 flex-col gap-1.5 overflow-y-auto">
              {(widget.draw ?? []).map((op: CanvasDrawOp, idx: number) => {
                const updateOp = (patch: Partial<CanvasDrawOp>) =>
                  patchWidget({
                    draw: (widget.draw ?? []).map((cur, i) =>
                      i === idx ? { ...cur, ...patch } : cur
                    )
                  });
                return (
                  <div
                    key={idx}
                    className="flex flex-col gap-1 rounded border border-slate-800 bg-slate-950 p-1.5 font-mono text-[10px]"
                  >
                    <div className="flex items-center gap-1">
                      <select
                        value={op.op}
                        onChange={(e) => updateOp({ op: e.target.value as CanvasDrawOp["op"] })}
                        className="rounded border border-slate-700 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                      >
                        <option value="rect">rect</option>
                        <option value="fill_rect">fill_rect</option>
                        <option value="line">line</option>
                        <option value="text">text</option>
                      </select>
                      <input
                        type="color"
                        value={op.c ?? "#FFFFFF"}
                        onChange={(e) => updateOp({ c: e.target.value })}
                        className="h-5 w-7 cursor-pointer rounded border border-slate-700 bg-slate-900"
                      />
                      <span className="flex-1 truncate text-slate-400">{op.c ?? "#FFFFFF"}</span>
                      <button
                        type="button"
                        onClick={() =>
                          patchWidget({
                            draw: (widget.draw ?? []).filter((_, i) => i !== idx)
                          })
                        }
                        className="px-1 text-slate-500 hover:text-rose-400"
                      >
                        ×
                      </button>
                    </div>
                    <div className="grid grid-cols-4 gap-1">
                      <input
                        type="number"
                        value={op.x}
                        title="x"
                        onChange={(e) => updateOp({ x: Number(e.target.value) })}
                        className="rounded border border-slate-800 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                      />
                      <input
                        type="number"
                        value={op.y}
                        title="y"
                        onChange={(e) => updateOp({ y: Number(e.target.value) })}
                        className="rounded border border-slate-800 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                      />
                      {op.op === "line" ? (
                        <>
                          <input
                            type="number"
                            value={op.x2 ?? op.x + 10}
                            title="x2"
                            onChange={(e) => updateOp({ x2: Number(e.target.value) })}
                            className="rounded border border-slate-800 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                          />
                          <input
                            type="number"
                            value={op.y2 ?? op.y}
                            title="y2"
                            onChange={(e) => updateOp({ y2: Number(e.target.value) })}
                            className="rounded border border-slate-800 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                          />
                        </>
                      ) : op.op === "text" ? (
                        <input
                          type="text"
                          value={op.text ?? ""}
                          title="text"
                          onChange={(e) => updateOp({ text: e.target.value })}
                          className="col-span-2 rounded border border-slate-800 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                        />
                      ) : (
                        <>
                          <input
                            type="number"
                            value={op.w ?? 10}
                            title="w"
                            onChange={(e) => updateOp({ w: Number(e.target.value) })}
                            className="rounded border border-slate-800 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                          />
                          <input
                            type="number"
                            value={op.h ?? 10}
                            title="h"
                            onChange={(e) => updateOp({ h: Number(e.target.value) })}
                            className="rounded border border-slate-800 bg-slate-900 px-1 py-0.5 text-[10px] text-white"
                          />
                        </>
                      )}
                    </div>
                  </div>
                );
              })}
            </div>

            <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
              <span className="text-[11px] font-semibold uppercase tracking-wide text-slate-300">
                Axis Labels Typography
              </span>
              <TypographyControls
                font={widget.font}
                size={widget.size}
                color={widget.color}
                defaultFont="montserrat"
                defaultSize={14}
                defaultColor="#94A3B8"
                onChange={(typo) => patchWidget(typo)}
              />
            </div>

            <PythonScriptSection
              kind="canvas"
              script={widget.script}
              status={scriptStatus}
              onChange={(nextScript) => patchWidget({ script: nextScript })}
              onRunPreview={() => void runScriptPreview()}
            />
          </div>
        )}
      </div>
    );
  }

  if (selection.kind === "bar") {
    const slot = selection.slot;
    const isGlobal = activeLayer === "global" || !activePage;
    const resolved = resolveBarSlot(device, isGlobal ? null : activePage, slot);
    const barCfg: BarSlotConfig = resolved.config ?? {};

    const writeBarSlot = (nextVal: BarSlotConfig | null | undefined) => {
      onUpdateDevice((prev) => {
        if (isGlobal) {
          const bars = { ...(prev.global.bars ?? {}) };
          if (nextVal === undefined) {
            delete bars[slot];
          } else {
            bars[slot] = nextVal;
          }
          return { ...prev, global: { ...prev.global, bars } };
        }
        return {
          ...prev,
          pages: prev.pages.map((p) => {
            if (p.id !== activePage.id) return p;
            const bars = { ...(p.bars ?? {}) };
            if (nextVal === undefined) {
              delete bars[slot];
            } else {
              bars[slot] = nextVal;
            }
            return { ...p, bars };
          })
        };
      });
    };

    return (
      <div className="flex flex-col gap-3 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <div className="flex items-center justify-between border-b border-slate-800 pb-2">
          <div>
            <div className="text-sm font-semibold text-white">Mini-Display {slot}</div>
            <div className="font-mono text-[10px] text-sky-400">
              160×80 ST7735S · Source: {resolved.source}
            </div>
          </div>
          {!isGlobal && (
            <div className="flex items-center gap-1">
              <button
                type="button"
                onClick={() => writeBarSlot(null)}
                className="rounded border border-amber-500/40 bg-amber-500/10 px-2 py-1 text-[10px] text-amber-300"
              >
                Blank (null)
              </button>
              <button
                type="button"
                onClick={() => writeBarSlot(undefined)}
                title="Inherit from Global"
                className="rounded border border-slate-700 p-1 text-slate-300 hover:border-sky-400"
              >
                <RotateCcw className="h-3.5 w-3.5" />
              </button>
            </div>
          )}
        </div>

        {/* Active Toggle */}
        <label className="flex items-center justify-between rounded-lg border border-slate-800 bg-slate-950/60 px-2.5 py-1.5 text-xs text-slate-200">
          <span className="flex items-center gap-2 font-medium">
            <input
              type="checkbox"
              checked={resolved.source !== "blanked" && barCfg.active !== false}
              onChange={(e) => writeBarSlot({ ...barCfg, active: e.target.checked })}
              className="rounded border-slate-700 bg-slate-900"
            />
            Active
          </span>
          {barCfg.active === false && (
            <span className="text-[10px] text-amber-300">Hidden on device</span>
          )}
        </label>

        {(() => {
          const barLabelText =
            typeof barCfg.label === "object" && barCfg.label !== null
              ? (barCfg.label.text ?? "")
              : (barCfg.label ?? "");
          const barSubText =
            typeof barCfg.sub === "object" && barCfg.sub !== null
              ? (barCfg.sub.text ?? "")
              : (barCfg.sub ?? "");
          const hasBarText = Boolean(barLabelText || barSubText);
          const defaultBarIconSize = hasBarText ? 32 : 48;
          const sizeMatch = /_(\d+)$/.exec(barCfg.icon ?? "");
          const curBarDef = findMdiIcon(barCfg.icon);
          const curBarIconSize = sizeMatch
            ? Number(sizeMatch[1])
            : (curBarDef?.size ?? defaultBarIconSize);

          const cacheTransportIcons = (sizePx: number) => {
            for (const iconId of [`mdi_pause_${sizePx}`, `mdi_play_${sizePx}`]) {
              const def = findMdiIcon(iconId);
              if (def) {
                const svg = buildMdiSvg({ ...def, size: sizePx }, "#FFFFFF");
                void uploadIconSvg(iconId, svg, sizePx, sizePx, "A8").catch(() => {});
              }
            }
          };

          const updateBarIconSize = (nextSize: number) => {
            const baseIcon = barCfg.icon || "mdi_lightbulb_48";
            const stem = baseIcon.replace(/_\d+$/, "");
            const nextId = `${stem}_${nextSize}`;
            const curIconBinding = barCfg.bindings?.icon;
            const nextBindings =
              curIconBinding?.mode === "media_transport"
                ? {
                    ...barCfg.bindings,
                    icon: {
                      ...curIconBinding,
                      playing_icon: `mdi_pause_${nextSize}`,
                      paused_icon: `mdi_play_${nextSize}`
                    }
                  }
                : barCfg.bindings;
            writeBarSlot({ ...barCfg, icon: nextId, bindings: nextBindings });
            const iconDef = findMdiIcon(nextId) ?? curBarDef;
            if (iconDef) {
              const svg = buildMdiSvg({ ...iconDef, size: nextSize }, "#FFFFFF");
              void uploadIconSvg(nextId, svg, nextSize, nextSize, "A8").catch(() => {});
            }
            if (curIconBinding?.mode === "media_transport") {
              cacheTransportIcons(nextSize);
            }
          };

          const mediaEntities = entities.filter((e) => e.entity_id.startsWith("media_player."));
          const btnEntityId =
            (isGlobal ? device.global : activePage)?.buttons?.[slot]?.short?.media_entity_id;
          const widgetEntityId = [...(activePage?.main?.widgets ?? []), ...(device.global?.main?.widgets ?? [])]
            .find((w) => w.type === "media_player" && w.entity_id)?.entity_id;
          const fallbackMediaEntity =
            btnEntityId || widgetEntityId || mediaEntities[0]?.entity_id || "";
          const transportBinding =
            barCfg.bindings?.icon?.mode === "media_transport" ? barCfg.bindings.icon : undefined;

          return (
            <>
              <div>
                <label className="block text-[10px] text-slate-400">Icon Size (px)</label>
                <select
                  aria-label="Bar Icon Size"
                  value={curBarIconSize}
                  onChange={(e) => updateBarIconSize(Number(e.target.value))}
                  className="w-full rounded border border-slate-700 bg-slate-900 px-2 py-1 text-xs text-white"
                >
                  {[20, 24, 32, 36, 48, 56, 60, 72].map((sz) => (
                    <option key={sz} value={sz}>
                      {sz} × {sz} px
                    </option>
                  ))}
                </select>
              </div>

              <MdiIconPicker
                value={barCfg.icon}
                color={barCfg.icon_color ?? "#38BDF8"}
                targetSize={curBarIconSize}
                onSelect={(assetId) => writeBarSlot({ ...barCfg, icon: assetId })}
              />

              <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
                <label className="flex items-center gap-2 text-xs font-medium text-slate-200">
                  <input
                    type="checkbox"
                    checked={Boolean(transportBinding)}
                    onChange={(e) => {
                      if (e.target.checked) {
                        const playingIcon = `mdi_pause_${curBarIconSize}`;
                        const pausedIcon = `mdi_play_${curBarIconSize}`;
                        cacheTransportIcons(curBarIconSize);
                        writeBarSlot({
                          ...barCfg,
                          icon: barCfg.icon || `mdi_play_pause_${curBarIconSize}`,
                          bindings: {
                            ...barCfg.bindings,
                            icon: {
                              mode: "media_transport",
                              entity_id: transportBinding?.entity_id ?? fallbackMediaEntity,
                              playing_icon: playingIcon,
                              paused_icon: pausedIcon
                            }
                          }
                        });
                      } else {
                        const nextBindings = { ...(barCfg.bindings ?? {}) };
                        delete nextBindings.icon;
                        writeBarSlot({
                          ...barCfg,
                          bindings: Object.keys(nextBindings).length > 0 ? nextBindings : undefined
                        });
                      }
                    }}
                    className="rounded border-slate-700 bg-slate-900"
                  />
                  Dynamic Play/Pause Icon (Transport Mode)
                </label>
                <p className="text-[10px] leading-relaxed text-slate-400">
                  Shows Pause while playing and Play when paused/idle.
                </p>
                {transportBinding && (
                  <EntityCombobox
                    value={transportBinding.entity_id ?? ""}
                    entities={mediaEntities}
                    onChange={(entity_id) =>
                      writeBarSlot({
                        ...barCfg,
                        bindings: {
                          ...barCfg.bindings,
                          icon: { ...transportBinding, entity_id }
                        }
                      })
                    }
                    ariaLabel="Transport Media Player Entity"
                    placeholder="Select media_player entity..."
                  />
                )}
              </div>
            </>
          );
        })()}

        <div className="flex items-center justify-between">
          <span className="text-[11px] text-slate-400">
            Icon: <span className="font-mono text-slate-200">{barCfg.icon ?? "none"}</span>
          </span>
          {barCfg.icon && (
            <button
              type="button"
              onClick={() => writeBarSlot({ ...barCfg, icon: undefined })}
              className="rounded border border-slate-700 px-2 py-0.5 text-[10px] text-slate-300 hover:border-rose-400 hover:text-rose-300"
            >
              Clear Icon
            </button>
          )}
        </div>

        <div>
          <label className="block text-[10px] text-slate-400">Icon Color</label>
          <div className="flex items-center gap-1.5">
            <input
              type="color"
              value={barCfg.icon_color ?? "#38BDF8"}
              onChange={(e) => writeBarSlot({ ...barCfg, icon_color: e.target.value })}
              className="h-8 w-10 cursor-pointer rounded border border-slate-700 bg-slate-950"
            />
            <input
              type="text"
              value={barCfg.icon_color ?? "#38BDF8"}
              onChange={(e) => writeBarSlot({ ...barCfg, icon_color: e.target.value })}
              className="flex-1 rounded border border-slate-700 bg-slate-950 px-2 py-1.5 font-mono text-xs text-white"
            />
          </div>
        </div>

        <BindingEditor
          title="Top Label"
          spec={toBindingSpec(
            typeof barCfg.sub === "object" && barCfg.sub !== null
              ? barCfg.sub
              : {
                  mode: "static",
                  text: barCfg.sub ?? "",
                  font: barCfg.sub_font ?? "montserrat",
                  size: barCfg.sub_size ?? 18,
                  color: barCfg.sub_color ?? "#FFC800"
                }
          )}
          entities={entities}
          templateResults={templateResults}
          templateErrors={templateErrors}
          onChange={(next) =>
            writeBarSlot({
              ...barCfg,
              sub: next,
              sub_font: next.font,
              sub_size: next.size,
              sub_color: next.color
            })
          }
        />

        <BindingEditor
          title="Label"
          spec={toBindingSpec(
            typeof barCfg.label === "object" && barCfg.label !== null
              ? barCfg.label
              : {
                  mode: "static",
                  text: barCfg.label ?? "",
                  font: barCfg.label_font ?? "montserrat",
                  size: barCfg.label_size ?? 24,
                  color: barCfg.label_color ?? "#FFFFFF"
                }
          )}
          entities={entities}
          templateResults={templateResults}
          templateErrors={templateErrors}
          onChange={(next) =>
            writeBarSlot({
              ...barCfg,
              label: next,
              label_font: next.font,
              label_size: next.size,
              label_color: next.color
            })
          }
        />
      </div>
    );
  }

  if (selection.kind === "button") {
    const { slot, gesture } = selection;
    const isGlobal = activeLayer === "global" || !activePage;
    const resolved = resolveButtonAction(device, isGlobal ? null : activePage, slot, gesture);
    const action: ButtonActionConfig = resolved.config ?? {};

    const writeAction = (nextVal: ButtonActionConfig | undefined) => {
      onUpdateDevice((prev) => {
        if (isGlobal) {
          const buttons = { ...(prev.global.buttons ?? {}) };
          const slotMap = { ...(buttons[slot] ?? {}) };
          if (nextVal === undefined) {
            delete slotMap[gesture];
          } else {
            slotMap[gesture] = nextVal;
          }
          buttons[slot] = slotMap;
          return { ...prev, global: { ...prev.global, buttons } };
        }
        return {
          ...prev,
          pages: prev.pages.map((p) => {
            if (p.id !== activePage.id) return p;
            const buttons = { ...(p.buttons ?? {}) };
            const slotMap = { ...(buttons[slot] ?? {}) };
            if (nextVal === undefined) {
              delete slotMap[gesture];
            } else {
              slotMap[gesture] = nextVal;
            }
            buttons[slot] = slotMap;
            return { ...p, buttons };
          })
        };
      });
    };

    return (
      <div className="flex flex-col gap-3 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <div className="flex items-center justify-between border-b border-slate-800 pb-2">
          <div>
            <div className="text-sm font-semibold text-white">
              Button {slot} ({gesture})
            </div>
            <div className="font-mono text-[10px] text-sky-400">Source: {resolved.source}</div>
          </div>
          {!isGlobal && resolved.source === "override" && (
            <button
              type="button"
              onClick={() => writeAction(undefined)}
              className="flex items-center gap-1 rounded border border-slate-700 px-2 py-1 text-[10px] text-slate-300 hover:border-sky-400"
            >
              <RotateCcw className="h-3 w-3" />
              Revert to Global
            </button>
          )}
        </div>

        <div className="flex gap-1">
          {(["short", "long", "double"] as ButtonGesture[]).map((g) => (
            <button
              key={g}
              type="button"
              onClick={() => onSelect({ kind: "button", slot, gesture: g })}
              className={`flex-1 rounded border py-1 text-xs capitalize ${
                g === gesture
                  ? "border-sky-400 bg-sky-500/20 text-sky-200"
                  : "border-slate-700 bg-slate-950 text-slate-400"
              }`}
            >
              {g}
            </button>
          ))}
        </div>

        {/* Active Toggle */}
        <label className="flex items-center justify-between rounded-lg border border-slate-800 bg-slate-950/60 px-2.5 py-1.5 text-xs text-slate-200">
          <span className="flex items-center gap-2 font-medium">
            <input
              type="checkbox"
              checked={action.active !== false}
              onChange={(e) => writeAction({ ...action, active: e.target.checked })}
              className="rounded border-slate-700 bg-slate-900"
            />
            Active
          </span>
          {action.active === false && (
            <span className="text-[10px] text-amber-300">Disabled on device</span>
          )}
        </label>

        <div className="grid grid-cols-2 gap-2">
          <div>
            <label className="block text-[10px] text-slate-400">Local ESP32 Action</label>
            <select
              value={action.local ?? ""}
              onChange={(e) =>
                writeAction({
                  ...action,
                  local: (e.target.value || undefined) as ButtonActionConfig["local"]
                })
              }
              className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
            >
              <option value="">None (MQTT only)</option>
              <option value="page_prev">page_prev</option>
              <option value="page_next">page_next</option>
              <option value="page_goto">page_goto</option>
            </select>
          </div>
          {action.local === "page_goto" && (
            <div>
              <label className="block text-[10px] text-slate-400">Target Page</label>
              <select
                value={action.target ?? ""}
                onChange={(e) => writeAction({ ...action, target: e.target.value })}
                className="w-full rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
              >
                <option value="">-- Page --</option>
                {device.pages.map((p) => (
                  <option key={p.id} value={p.id}>
                    {p.name || p.id}
                  </option>
                ))}
              </select>
            </div>
          )}
        </div>

        <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
          <span className="text-[11px] font-semibold text-slate-300">
            Media Player Playback Action
          </span>
          <select
            aria-label="Media Playback Action"
            value={action.media_action ?? ""}
            onChange={(e) => {
              const val = (e.target.value || undefined) as MediaActionType | undefined;
              writeAction({
                ...action,
                media_action: val
              });
            }}
            className="rounded border border-slate-700 bg-slate-900 px-2 py-1 text-xs text-white"
          >
            <option value="">-- None --</option>
            {MEDIA_ACTIONS.map((ma) => (
              <option key={ma.id} value={ma.id}>
                {ma.label} ({ma.id})
              </option>
            ))}
          </select>
          {action.media_action && (
            <EntityCombobox
              value={action.media_entity_id ?? ""}
              entities={entities.filter((ent) => ent.entity_id.startsWith("media_player."))}
              onChange={(val) =>
                writeAction({
                  ...action,
                  media_entity_id: val || undefined
                })
              }
              ariaLabel="Media Player Target Entity"
              emptyOptionLabel="Auto (Active Page media_player)"
              placeholder="Optional: search media_player..."
            />
          )}
        </div>

        <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/60 p-2.5">
          <span className="text-[11px] font-semibold text-slate-300">
            Home Assistant Action (ha_action)
          </span>
          <input
            type="text"
            list="homebutton-ha-services"
            value={action.ha_action?.service ?? ""}
            onChange={(e) =>
              writeAction({
                ...action,
                ha_action: {
                  ...action.ha_action,
                  service: e.target.value
                }
              })
            }
            placeholder="Service (e.g. light.toggle, switch.toggle, scene.turn_on)"
            className="rounded border border-slate-700 bg-slate-900 px-2 py-1 font-mono text-xs text-white"
          />
          <datalist id="homebutton-ha-services">
            <option value="light.toggle" />
            <option value="light.turn_on" />
            <option value="light.turn_off" />
            <option value="switch.toggle" />
            <option value="switch.turn_on" />
            <option value="switch.turn_off" />
            <option value="scene.turn_on" />
            <option value="script.turn_on" />
            <option value="automation.trigger" />
            <option value="cover.toggle" />
            <option value="fan.toggle" />
            <option value="homeassistant.toggle" />
          </datalist>
          <EntityCombobox
            value={action.ha_action?.target?.entity_id ?? ""}
            entities={entities}
            onChange={(val) =>
              writeAction({
                ...action,
                ha_action: {
                  service: action.ha_action?.service ?? "homeassistant.toggle",
                  target: { entity_id: val },
                  data: action.ha_action?.data ?? {}
                }
              })
            }
            ariaLabel="Home Assistant Target Entity"
            placeholder="Search target entity (e.g. light.desk)"
          />
          <p className="text-[10px] leading-relaxed text-slate-500">
            Media &amp; HA actions run directly via Studio over WebSocket (MQTT optional).
          </p>
        </div>
      </div>
    );
  }

  return null;
};
