export type BoardVariant = "v1" | "v2";
export type WidgetAlign =
  | "top_left"
  | "top_mid"
  | "top_right"
  | "center"
  | "bottom_left"
  | "bottom_mid"
  | "bottom_right";
export type FontFamily = "montserrat" | "7segment";
export type FontSize = 14 | 16 | 18 | 24 | 28 | 64;
export type ButtonGesture = "short" | "long" | "double";
export type MediaActionType =
  | "media_play_pause"
  | "media_next"
  | "media_prev"
  | "media_vol_up"
  | "media_vol_down"
  | "media_toggle";

export const FONT_FAMILY_SIZES: Record<FontFamily, FontSize[]> = {
  montserrat: [14, 16, 18, 24, 28],
  "7segment": [24, 64]
};

export const FONT_FAMILIES: FontFamily[] = ["montserrat", "7segment"];

export const MEDIA_ACTIONS: {
  id: MediaActionType;
  label: string;
  service: string;
  barLabel: string;
  icon: string;
}[] = [
  {
    id: "media_play_pause",
    label: "Play / Pause",
    service: "media_player.media_play_pause",
    barLabel: "Play/Pause",
    icon: "mdi_play_pause_48"
  },
  {
    id: "media_prev",
    label: "Previous Track",
    service: "media_player.media_previous_track",
    barLabel: "Prev",
    icon: "mdi_skip_previous_48"
  },
  {
    id: "media_next",
    label: "Next Track",
    service: "media_player.media_next_track",
    barLabel: "Next",
    icon: "mdi_skip_next_48"
  },
  {
    id: "media_vol_down",
    label: "Volume Down",
    service: "media_player.volume_down",
    barLabel: "Vol -",
    icon: "mdi_volume_minus_48"
  },
  {
    id: "media_vol_up",
    label: "Volume Up",
    service: "media_player.volume_up",
    barLabel: "Vol +",
    icon: "mdi_volume_plus_48"
  },
  {
    id: "media_toggle",
    label: "Power Toggle",
    service: "media_player.toggle",
    barLabel: "Power",
    icon: "mdi_power_48"
  }
];

export function normalizeFontFamily(font?: FontFamily | number | string): FontFamily {
  if (font === "montserrat" || font === "7segment") {
    return font;
  }
  return "montserrat";
}

export function normalizeFontSize(family: FontFamily, size?: number): FontSize {
  const valid = FONT_FAMILY_SIZES[family];
  if (size === undefined || Number.isNaN(size)) {
    return valid[0];
  }
  return valid.reduce((best, cand) =>
    Math.abs(cand - size) < Math.abs(best - size) ? cand : best
  );
}

export function cssFontFamily(family?: FontFamily): string {
  switch (family) {
    case "7segment":
      return "ui-monospace, 'Courier New', monospace";
    case "montserrat":
    default:
      return "'Montserrat', ui-sans-serif, system-ui, sans-serif";
  }
}

export interface BrightnessConfig {
  main: number;
  bars: number;
  idle_timeout_s: number;
  main_dim: number;
  bars_dim: number;
  led_idle_scale: number;
  wake_consumes_press: boolean;
}

export interface BindingSpec {
  mode: "static" | "entity" | "template" | "media_transport";
  text?: string;
  entity_id?: string;
  playing_icon?: string;
  paused_icon?: string;
  decimals?: number;
  prefix?: string;
  suffix?: string;
  fallback?: string;
  template?: string;
  font?: FontFamily;
  size?: FontSize;
  color?: string;
}

export interface CanvasDrawOp {
  op: "rect" | "fill_rect" | "line" | "text";
  x: number;
  y: number;
  w?: number;
  h?: number;
  x2?: number;
  y2?: number;
  c?: string;
  font?: FontFamily;
  size?: FontSize;
  text?: string;
}

export interface BarGraphBar {
  v: number;
  c: string;
}

export const WIDGET_TYPE_LABELS: Record<WidgetConfig["type"], string> = {
  stat_block: "Label / Value",
  media_player: "Media Player",
  arc_gauge: "Gauge",
  label: "Label",
  divider: "Divider",
  icon_stat: "Icon Card",
  bar_graph: "Bar Graph",
  canvas: "Battery Card",
  clock: "Clock",
  icon: "Icon",
  page_name: "Page Name",
  page_dots: "Page Dots",
  status_dot: "Status Dot"
};

export interface WidgetConfig {
  id: string;
  active?: boolean;
  type:
    | "stat_block"
    | "icon_stat"
    | "bar_graph"
    | "arc_gauge"
    | "clock"
    | "label"
    | "icon"
    | "divider"
    | "page_dots"
    | "page_name"
    | "status_dot"
    | "canvas"
    | "media_player";
  align?: WidgetAlign;
  x?: number;
  y?: number;
  w?: number;
  h?: number;
  gap?: number;
  fmt?: string;
  font?: FontFamily;
  size?: FontSize;
  color?: string;
  active_color?: string;
  text?: string;
  icon?: string;
  icon_color?: string;
  label?: string | BindingSpec;
  value?: string | number | BindingSpec;
  unit?: string | BindingSpec;
  binding?: BindingSpec;
  // media_player fields
  entity_id?: string;
  show_cover?: boolean;
  show_state?: boolean;
  cover_size?: number;
  text_font?: FontFamily;
  text_size?: FontSize;
  text_color?: string;
  state?: string;
  state_icon?: string;
  media_album_name?: string;
  media_artist?: string;
  media_title?: string;
  has_cover?: boolean;
  cover_asset?: string;
  // bar_graph fields
  bar_w?: number;
  min_bar_h?: number;
  show_ticks?: boolean;
  min?: number;
  max?: number;
  y_labels?: string[];
  x_labels?: string[];
  bars?: BarGraphBar[];
  // canvas fields
  draw?: CanvasDrawOp[];
  // optional server-side RestrictedPython script
  script?: string;
}

export interface BarSlotConfig {
  active?: boolean;
  icon?: string;
  icon_color?: string;
  label?: string | BindingSpec;
  sub?: string | BindingSpec;
  label_font?: FontFamily;
  label_size?: FontSize;
  label_color?: string;
  sub_font?: FontFamily;
  sub_size?: FontSize;
  sub_color?: string;
  bindings?: {
    label?: BindingSpec;
    sub?: BindingSpec;
    icon?: BindingSpec;
    icon_color?: BindingSpec;
  };
}

export interface HaActionConfig {
  service: string;
  target?: {
    entity_id?: string;
  };
  data?: Record<string, unknown>;
}

export interface ButtonActionConfig {
  active?: boolean;
  local?: "page_prev" | "page_next" | "page_goto";
  target?: string;
  feedback_led?: number[];
  flash_color?: string;
  media_action?: MediaActionType;
  media_entity_id?: string;
  ha_action?: HaActionConfig;
}

export type ButtonSlotBindings = Partial<Record<ButtonGesture, ButtonActionConfig>>;

export interface LayerConfig {
  brightness?: BrightnessConfig;
  main?: {
    bg?: string;
    widgets: WidgetConfig[];
  };
  bars?: Record<string, BarSlotConfig | null>;
  buttons?: Record<string, ButtonSlotBindings>;
  leds?: Record<string, string>;
}

export interface PageConfig extends LayerConfig {
  id: string;
  name: string;
}

export interface DeviceRecord {
  mac: string;
  name: string;
  ws_token: string;
  board: BoardVariant;
  psram_free?: number;
  firmware_version: string;
  bar_count: number;
  mcp_addrs?: number[];
  config_rev: number;
  global: LayerConfig;
  pages: PageConfig[];
}

export interface PendingDeviceRecord {
  mac: string;
  reason: "unregistered" | "token_mismatch" | string;
  client_ip: string;
  board: BoardVariant;
  firmware_version: string;
  bar_count: number;
  mcp_addrs: number[];
  last_seen: number;
}

export interface HAEntity {
  entity_id: string;
  state: string;
  attributes: Record<string, unknown>;
}

export type SelectionTarget =
  | { kind: "widget"; layerId: "global" | string; widgetId: string }
  | { kind: "bar"; slot: string }
  | { kind: "button"; slot: string; gesture: ButtonGesture }
  | { kind: "led"; index: number }
  | null;

export interface RuntimeSettingsPublic {
  ha_base_url: string;
  ha_ws_url: string;
  ha_token_set: boolean;
  ha_token_masked: string;
  mqtt_host: string;
  mqtt_port: number;
  mqtt_user: string;
  mqtt_pass_set: boolean;
  mqtt_pass_masked: string;
  host_lan_ip?: string;
  effective_auth_mode: string;
  effective_ha_url: string;
  effective_ha_ws_url: string;
  effective_mqtt_host: string;
  effective_mqtt_port: number;
  supervisor_connected: boolean;
  mqtt_connected: boolean;
  entity_count: number;
}

export interface RuntimeSettingsUpdate {
  ha_base_url?: string;
  ha_ws_url?: string;
  ha_token?: string;
  clear_ha_token?: boolean;
  mqtt_host?: string;
  mqtt_port?: number;
  mqtt_user?: string;
  mqtt_pass?: string;
  clear_mqtt_pass?: boolean;
}
