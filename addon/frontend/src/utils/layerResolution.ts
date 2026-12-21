import type {
  BarSlotConfig,
  BindingSpec,
  ButtonActionConfig,
  ButtonGesture,
  DeviceRecord,
  HAEntity,
  LayerConfig,
  PageConfig
} from "../types/homebutton";

export function getSlotsForBarCount(barCount: number): string[] {
  const count = Math.max(1, Math.min(3, barCount));
  const slots: string[] = [];
  for (let i = 1; i <= count; i += 1) {
    slots.push(`bar${i}_l`, `bar${i}_r`);
  }
  return slots;
}

export type LayerSource = "global" | "override" | "blanked" | "unset";

export function resolveBarSlot(
  device: DeviceRecord,
  activePage: PageConfig | null,
  slot: string
): { config: BarSlotConfig | null; source: LayerSource } {
  if (activePage && activePage.bars && slot in activePage.bars) {
    const val = activePage.bars[slot];
    if (val === null) {
      return { config: null, source: "blanked" };
    }
    if (val !== undefined) {
      return { config: val, source: "override" };
    }
  }
  const globalVal = device.global.bars?.[slot];
  if (globalVal) {
    return { config: globalVal, source: "global" };
  }
  return { config: null, source: "unset" };
}

export function resolveButtonAction(
  device: DeviceRecord,
  activePage: PageConfig | null,
  slot: string,
  gesture: ButtonGesture
): { config: ButtonActionConfig | null; source: "global" | "override" | "unset" } {
  const pageAction = activePage?.buttons?.[slot]?.[gesture];
  if (pageAction) {
    return { config: pageAction, source: "override" };
  }
  const globalAction = device.global.buttons?.[slot]?.[gesture];
  if (globalAction) {
    return { config: globalAction, source: "global" };
  }
  return { config: null, source: "unset" };
}

export function resolveLedColor(
  device: DeviceRecord,
  activePage: PageConfig | null,
  index: number
): { color: string | null; source: "global" | "override" | "unset" } {
  const key = String(index);
  const pageColor = activePage?.leds?.[key];
  if (pageColor) {
    return { color: pageColor, source: "override" };
  }
  const globalColor = device.global.leds?.[key];
  if (globalColor) {
    return { color: globalColor, source: "global" };
  }
  return { color: null, source: "unset" };
}

export function extractDeviceTemplates(device: DeviceRecord | null | undefined): string[] {
  if (!device) return [];
  const found = new Set<string>();

  const collectSpec = (val: unknown) => {
    if (
      typeof val === "object" &&
      val !== null &&
      (val as Partial<BindingSpec>).mode === "template"
    ) {
      const tpl = (val as Partial<BindingSpec>).template;
      if (typeof tpl === "string" && tpl.trim().length > 0) {
        found.add(tpl);
      }
    }
  };

  const collectLayer = (layer: LayerConfig | undefined) => {
    if (!layer) return;
    for (const widget of layer.main?.widgets ?? []) {
      collectSpec(widget.binding);
      collectSpec(widget.label);
      collectSpec(widget.value);
      collectSpec(widget.unit);
    }
    for (const bar of Object.values(layer.bars ?? {})) {
      if (!bar) continue;
      collectSpec(bar.label);
      collectSpec(bar.sub);
      collectSpec(bar.bindings?.label);
      collectSpec(bar.bindings?.sub);
    }
  };

  collectLayer(device.global);
  for (const page of device.pages ?? []) {
    collectLayer(page);
  }
  return Array.from(found).sort();
}

const ENTITY_LITERAL_RE = /['"]([a-z][a-z0-9_]*\.[a-z0-9_]+)['"]/g;

export function extractDeviceEntityIds(device: DeviceRecord | null | undefined): string[] {
  if (!device) return [];
  const found = new Set<string>();

  const addId = (val: unknown) => {
    if (typeof val === "string") {
      const cleaned = val.trim();
      if (cleaned.includes(".") && /^[a-z]/.test(cleaned)) {
        found.add(cleaned);
      }
    }
  };

  const scanText = (val: unknown) => {
    if (typeof val !== "string" || !val.includes(".")) return;
    ENTITY_LITERAL_RE.lastIndex = 0;
    let match = ENTITY_LITERAL_RE.exec(val);
    while (match !== null) {
      found.add(match[1]);
      match = ENTITY_LITERAL_RE.exec(val);
    }
  };

  const collectSpec = (val: unknown) => {
    if (typeof val !== "object" || val === null) return;
    const spec = val as Partial<BindingSpec>;
    addId(spec.entity_id);
    scanText(spec.template);
  };

  const collectLayer = (layer: LayerConfig | undefined) => {
    if (!layer) return;
    for (const widget of layer.main?.widgets ?? []) {
      addId((widget as { entity_id?: unknown }).entity_id);
      scanText((widget as { template?: unknown }).template);
      scanText((widget as { script?: unknown }).script);
      collectSpec(widget.binding);
      collectSpec(widget.label);
      collectSpec(widget.value);
      collectSpec(widget.unit);
      collectSpec((widget as { icon?: unknown }).icon);
      collectSpec((widget as { icon_color?: unknown }).icon_color);
    }
    for (const bar of Object.values(layer.bars ?? {})) {
      if (!bar) continue;
      scanText((bar as { script?: unknown }).script);
      collectSpec(bar.label);
      collectSpec(bar.sub);
      collectSpec(bar.bindings?.label);
      collectSpec(bar.bindings?.sub);
      collectSpec(bar.bindings?.icon);
      collectSpec(bar.bindings?.icon_color);
    }
  };

  collectLayer(device.global);
  for (const page of device.pages ?? []) {
    collectLayer(page);
  }
  return Array.from(found).sort();
}

export function resolveBindingPreview(
  field: string | number | BindingSpec | undefined,
  entities: HAEntity[],
  fallback = "",
  templateResults?: Record<string, string>
): string {
  if (field === undefined || field === null) return fallback;
  if (typeof field === "string" || typeof field === "number") return String(field);

  if (field.mode === "static") {
    return field.text ?? fallback;
  }

  if (field.mode === "entity") {
    const match = entities.find((e) => e.entity_id === field.entity_id);
    if (!match || match.state === "unknown" || match.state === "unavailable") {
      return field.fallback ?? "--";
    }
    let valStr = match.state;
    if (field.decimals !== undefined && field.decimals !== null && match.state.trim() !== "") {
      const parsed = Number(match.state);
      if (!Number.isNaN(parsed)) {
        valStr = parsed.toFixed(field.decimals);
      }
    }
    return `${field.prefix ?? ""}${valStr}${field.suffix ?? ""}`;
  }

  if (field.mode === "template") {
    const tpl = field.template ?? "";
    if (templateResults && tpl in templateResults) {
      return templateResults[tpl];
    }
    // Offline fallback for common states('entity_id') [| float(...)] [| round(n)] expressions
    const exprMatch = tpl.match(
      /^\{\{\s*states\(\s*['"]([^'"]+)['"]\s*\)(?:\s*\|\s*float(?:\([^)]*\))?)?(?:\s*\|\s*round\(\s*(-?\d+)\s*\))?\s*\}\}$/
    );
    if (exprMatch) {
      const ent = entities.find((e) => e.entity_id === exprMatch[1]);
      if (ent) {
        const roundArg = exprMatch[2];
        if (roundArg !== undefined) {
          const num = Number(ent.state);
          if (!Number.isNaN(num)) {
            const p = Number.parseInt(roundArg, 10);
            if (p <= 0) {
              const factor = 10 ** Math.abs(p);
              return String(Math.round(num / factor) * factor);
            }
            return num.toFixed(p);
          }
        }
        return ent.state;
      }
    }
    const simpleMatch = tpl.match(/states\(\s*['"]([^'"]+)['"]\s*\)/);
    if (simpleMatch) {
      const ent = entities.find((e) => e.entity_id === simpleMatch[1]);
      if (ent) return ent.state;
    }
    return tpl || "{{ template }}";
  }

  return fallback;
}
