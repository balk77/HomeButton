export interface MdiIconDef {
  id: string;
  label: string;
  size: number;
  path: string;
}

export const MDI_ICONS: MdiIconDef[] = [
  {
    id: "mdi_solar_power_48",
    label: "Solar Power",
    size: 48,
    path: "M4 17H20V19H4V17M6.34 15L4.93 13.59L6.34 12.17L7.76 13.59L6.34 15M12 7C9.79 7 8 8.79 8 11H16C16 8.79 14.21 7 12 7M12 2L13 5H11L12 2M19.07 13.59L17.66 15L16.24 13.59L17.66 12.17L19.07 13.59M2 20H22V22H2V20Z"
  },
  {
    id: "mdi_battery_charging_48",
    label: "Battery Charging",
    size: 48,
    path: "M16.67 4H15V2H9V4H7.33A1.33 1.33 0 0 0 6 5.33V20.67A1.33 1.33 0 0 0 7.33 22H16.67A1.33 1.33 0 0 0 18 20.67V5.33A1.33 1.33 0 0 0 16.67 4M11 20V14.5H9L13 7V12.5H15L11 20Z"
  },
  {
    id: "mdi_arrow_left_24",
    label: "Arrow Left",
    size: 24,
    path: "M20 11V13H8L13.5 18.5L12.08 19.92L4.16 12L12.08 4.08L13.5 5.5L8 11H20Z"
  },
  {
    id: "mdi_arrow_right_24",
    label: "Arrow Right",
    size: 24,
    path: "M4 11V13H16L10.5 18.5L11.92 19.92L19.84 12L11.92 4.08L10.5 5.5L16 11H4Z"
  },
  {
    id: "mdi_lightbulb_24",
    label: "Lightbulb",
    size: 24,
    path: "M12 2A7 7 0 0 0 5 9C5 11.38 6.19 13.47 8 14.74V17A1 1 0 0 0 9 18H15A1 1 0 0 0 16 17V14.74C17.81 13.47 19 11.38 19 9A7 7 0 0 0 12 2M9 21A1 1 0 0 0 10 22H14A1 1 0 0 0 15 21V20H9V21Z"
  },
  {
    id: "mdi_thermometer_24",
    label: "Thermometer",
    size: 24,
    path: "M15 13V5A3 3 0 0 0 9 5V13A5 5 0 1 0 15 13M12 4A1 1 0 0 1 13 5V8H11V5A1 1 0 0 1 12 4Z"
  },
  {
    id: "mdi_home_24",
    label: "Home",
    size: 24,
    path: "M10 20V14H14V20H19V12H22L12 3L2 12H5V20H10Z"
  },
  {
    id: "mdi_flash_24",
    label: "Lightning / Energy",
    size: 24,
    path: "M7 2V13H10V22L17 10H13L17 2H7Z"
  },
  {
    id: "mdi_power_plug_24",
    label: "Power Plug",
    size: 24,
    path: "M16 7V3H14V7H10V3H8V7C7 7 6 8 6 9V14.5L9.5 18V21H14.5V18L18 14.5V9C18 8 17 7 16 7Z"
  },
  {
    id: "mdi_fan_24",
    label: "Fan / HVAC",
    size: 24,
    path: "M12 11A1 1 0 0 0 11 12A1 1 0 0 0 12 13A1 1 0 0 0 13 12A1 1 0 0 0 12 11M12.5 2C17 2 17.11 5.57 14.75 6.75C13.76 7.24 13.32 8.29 13.13 9.22C13.61 9.42 14.03 9.73 14.35 10.13C18.05 8.13 22 9.41 22 12.5C22 17 18.43 17.11 17.25 14.75C16.76 13.76 15.71 13.32 14.78 13.13C14.58 13.61 14.27 14.03 13.87 14.35C15.87 18.05 14.59 22 11.5 22C7 22 6.89 18.43 9.25 17.25C10.24 16.76 10.68 15.71 10.87 14.78C10.39 14.58 9.97 14.27 9.65 13.87C5.95 15.87 2 14.59 2 11.5C2 7 5.57 6.89 6.75 9.25C7.24 10.24 8.29 10.68 9.22 10.87C9.42 10.39 9.73 9.97 10.13 9.65C8.13 5.95 9.41 2 12.5 2Z"
  },
  {
    id: "mdi_cctv_24",
    label: "Camera / Security",
    size: 24,
    path: "M17 10.5V7A1 1 0 0 0 16 6H4A1 1 0 0 0 3 7V17A1 1 0 0 0 4 18H16A1 1 0 0 0 17 17V13.5L21 17.5V6.5L17 10.5Z"
  },
  {
    id: "mdi_water_24",
    label: "Water / Humidity",
    size: 24,
    path: "M12 20A6 6 0 0 1 6 14C6 10 12 3.25 12 3.25C12 3.25 18 10 18 14A6 6 0 0 1 12 20Z"
  },
  {
    id: "mdi_lock_24",
    label: "Lock",
    size: 24,
    path: "M12 17A2 2 0 0 0 14 15A2 2 0 0 0 12 13A2 2 0 0 0 10 15A2 2 0 0 0 12 17M18 8A2 2 0 0 1 20 10V20A2 2 0 0 1 18 22H6A2 2 0 0 1 4 20V10C4 8.89 4.9 8 6 8H7V6A5 5 0 0 1 12 1A5 5 0 0 1 17 6V8H18M12 3A3 3 0 0 0 9 6V8H15V6A3 3 0 0 0 12 3Z"
  },
  {
    id: "mdi_play_24",
    label: "Play",
    size: 24,
    path: "M8 5.14V19.14L19 12.14L8 5.14Z"
  },
  {
    id: "mdi_pause_24",
    label: "Pause",
    size: 24,
    path: "M14 19H18V5H14M6 19H10V5H6V19Z"
  },
  {
    id: "mdi_stop_24",
    label: "Stop",
    size: 24,
    path: "M18 18H6V6H18V18Z"
  },
  {
    id: "mdi_play_pause_24",
    label: "Play / Pause",
    size: 24,
    path: "M3 5V19L11 12M13 19H16V5H13M18 5V19H21V5"
  },
  {
    id: "mdi_skip_previous_24",
    label: "Previous Track",
    size: 24,
    path: "M6 18V6H8V18H6M9.5 12L18 6V18L9.5 12Z"
  },
  {
    id: "mdi_skip_next_24",
    label: "Next Track",
    size: 24,
    path: "M16 18H18V6H16M6 18L14.5 12L6 6V18Z"
  },
  {
    id: "mdi_volume_minus_24",
    label: "Volume Down",
    size: 24,
    path: "M3 9H7L12 4V20L7 15H3V9M14 11H22V13H14V11Z"
  },
  {
    id: "mdi_volume_plus_24",
    label: "Volume Up",
    size: 24,
    path: "M3 9H7L12 4V20L7 15H3V9M14 11H17V8H19V11H22V13H19V16H17V13H14V11Z"
  },
  {
    id: "mdi_power_24",
    label: "Power",
    size: 24,
    path: "M16.56 5.44L15.11 6.89C16.84 7.94 18 9.83 18 12A6 6 0 0 1 12 18A6 6 0 0 1 6 12C6 9.83 7.16 7.94 8.88 6.88L7.44 5.44C5.36 6.88 4 9.28 4 12A8 8 0 0 0 12 20A8 8 0 0 0 20 12C20 9.28 18.64 6.88 16.56 5.44M13 3H11V13H13V3Z"
  },
  {
    id: "mdi_loading_24",
    label: "Buffering",
    size: 24,
    path: "M12 4V2A10 10 0 0 0 2 12H4A8 8 0 0 1 12 4Z"
  },
  {
    id: "mdi_chevron_left_30",
    label: "Chevron Left",
    size: 30,
    path: "M15.41 16.58L10.83 12L15.41 7.41L14 6L8 12L14 18L15.41 16.58Z"
  },
  {
    id: "mdi_chevron_right_30",
    label: "Chevron Right",
    size: 30,
    path: "M8.59 16.58L13.17 12L8.59 7.41L10 6L16 12L10 18L8.59 16.58Z"
  },
  {
    id: "mdi_music_notes_48",
    label: "Music",
    size: 48,
    path: "M21 3V15.5A3.5 3.5 0 0 1 17.5 19A3.5 3.5 0 0 1 14 15.5A3.5 3.5 0 0 1 17.5 12C18.04 12 18.55 12.12 19 12.34V6.47L9 8.6V17.5A3.5 3.5 0 0 1 5.5 21A3.5 3.5 0 0 1 2 17.5A3.5 3.5 0 0 1 5.5 14C6.04 14 6.55 14.12 7 14.34V6Z"
  },
  {
    id: "mdi_music_60",
    label: "Music (60px)",
    size: 60,
    path: "M12 3V13.55C11.41 13.21 10.73 13 10 13C7.79 13 6 14.79 6 17S7.79 21 10 21 14 19.21 14 17V7H18V3H12Z"
  },
  {
    id: "mdi_music_box_20",
    label: "Album",
    size: 20,
    path: "M16 9H13V14.5A2.5 2.5 0 0 1 10.5 17A2.5 2.5 0 0 1 8 14.5A2.5 2.5 0 0 1 10.5 12C11.07 12 11.58 12.19 12 12.5V7H16V9M19 3A2 2 0 0 1 21 5V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V5A2 2 0 0 1 5 3H19M5 5V19H19V5H5Z"
  },
  {
    id: "mdi_account_music_20",
    label: "Artist",
    size: 20,
    path: "M11 14C6.58 14 3 15.79 3 18V20H12.5A6.5 6.5 0 0 1 12 17.5C12 16.21 12.38 15 13 14.08C12.36 14.03 11.69 14 11 14M11 4A4 4 0 0 0 7 8A4 4 0 0 0 11 12A4 4 0 0 0 15 8A4 4 0 0 0 11 4M22 10H18V15.5A2.5 2.5 0 1 1 16.5 13C17.04 13 17.55 13.17 18 13.45V8H22V10Z"
  },
  {
    id: "mdi_music_note_20",
    label: "Song Title",
    size: 20,
    path: "M12 3V13.55A4 4 0 1 0 14 17V7H18V3H12Z"
  },
  {
    id: "mdi_sun_thermometer_40",
    label: "Outside Temp",
    size: 40,
    path: "M12 12.76V10.5A1.5 1.5 0 0 0 9 10.5V12.76A3 3 0 1 0 12 12.76M10.5 7A3.5 3.5 0 0 1 14 10.5V12A5 5 0 1 1 7 12V10.5A3.5 3.5 0 0 1 10.5 7M16.5 2L17.9 4.5H15.1L16.5 2M21 6.5L18.5 7.9V5.1L21 6.5M21 12.5L18.5 11.1V13.9L21 12.5M12 4.5L9.5 3.1V5.9L12 4.5Z"
  },
  {
    id: "mdi_home_thermometer_40",
    label: "Inside Temp",
    size: 40,
    path: "M19 8L12 3L5 8V20H11V14H13V20H19V8M16 14.5A2.5 2.5 0 1 1 12 16.5A2.5 2.5 0 0 1 13.5 12.22V9A1.5 1.5 0 0 1 16.5 9V12.22A2.5 2.5 0 0 1 16 14.5Z"
  },
  {
    id: "mdi_trash_can_20",
    label: "Trash",
    size: 20,
    path: "M9 3V4H4V6H5V19A2 2 0 0 0 7 21H17A2 2 0 0 0 19 19V6H20V4H15V3H9M9 8H11V17H9V8M13 8H15V17H13V8Z"
  },
  {
    id: "mdi_alert_48",
    label: "Alert",
    size: 48,
    path: "M13 14H11V9H13M13 18H11V16H13M1 21H23L12 2L1 21Z"
  }
];

export function findMdiIcon(id?: string): MdiIconDef | undefined {
  if (!id) return undefined;
  const exact = MDI_ICONS.find((icon) => icon.id === id);
  if (exact) return exact;
  const stem = id.replace(/_\d+$/, "");
  const fallback = MDI_ICONS.find((icon) => icon.id.replace(/_\d+$/, "") === stem);
  if (!fallback) return undefined;
  const m = /_(\d+)$/.exec(id);
  return m ? { ...fallback, id, size: Number(m[1]) } : fallback;
}

export function buildMdiSvg(icon: MdiIconDef, color = "#FFFFFF"): string {
  return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="${icon.size}" height="${icon.size}"><path fill="${color}" d="${icon.path}"/></svg>`;
}
