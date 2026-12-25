import React, { useEffect, useRef, useState } from "react";
import { Check, Download, Pencil, Plus, Radio, Save, Settings, Sliders, Trash2, Upload, Usb, Wifi, WifiOff, X } from "lucide-react";
import {
  adoptPendingDevice,
  createDevice,
  deleteDevice,
  dismissPendingDevice,
  getHealth,
  listDevices,
  listEntities,
  listPendingDevices,
  previewTemplates,
  renameDevice,
  updateDeviceConfig
} from "./api/client";
import { HardwareCanvas } from "./components/HardwareCanvas";
import { LayerSwitcher } from "./components/LayerSwitcher";
import { PropertyInspector } from "./components/PropertyInspector";
import { ProvisionPanel } from "./components/ProvisionPanel";
import { SettingsPanel } from "./components/SettingsPanel";
import { extractDeviceEntityIds, extractDeviceTemplates } from "./utils/layerResolution";
import type {
  BoardVariant,
  DeviceRecord,
  HAEntity,
  PageConfig,
  PendingDeviceRecord,
  RuntimeSettingsPublic,
  SelectionTarget
} from "./types/homebutton";

function createStarterDevice(): DeviceRecord {
  return {
    mac: "aabbccddeeff",
    name: "Living Room",
    ws_token: "demo_token_32chars_0123456789abcdef",
    board: "v2",
    firmware_version: "0.3.0",
    bar_count: 2,
    config_rev: 1,
    global: {
      main: {
        widgets: [
          {
            id: "g_clock",
            type: "clock",
            align: "top_left",
            x: 8,
            y: 4,
            fmt: "%H:%M",
            font: "montserrat",
            size: 18,
            color: "#FFFFFF"
          },
          {
            id: "g_dots",
            type: "page_dots",
            align: "top_mid",
            x: 0,
            y: 10,
            active_color: "#38BDF8"
          },
          {
            id: "g_temp",
            type: "label",
            align: "top_right",
            x: 24,
            y: 6,
            text: "21.4 °C",
            font: "montserrat",
            size: 14,
            color: "#94A3B8"
          },
          {
            id: "g_link",
            type: "status_dot",
            align: "top_right",
            x: 8,
            y: 10
          }
        ]
      },
      bars: {
        bar2_l: { icon: "mdi_arrow_left_24", icon_color: "#94A3B8", label: "Prev" },
        bar2_r: { icon: "mdi_arrow_right_24", icon_color: "#94A3B8", label: "Next" }
      },
      buttons: {
        bar2_l: {
          short: { local: "page_prev" },
          long: { local: "page_goto", target: "energy" }
        },
        bar2_r: {
          short: { local: "page_next" }
        }
      },
      leds: {}
    },
    pages: [
      {
        id: "energy",
        name: "Energy",
        main: {
          bg: "#0F172A",
          widgets: [
            {
              id: "w_indoor_temp",
              type: "stat_block",
              align: "top_left",
              x: 12,
              y: 34,
              gap: 2,
              label: {
                mode: "static",
                text: "Inside",
                font: "montserrat",
                size: 16,
                color: "#FFC800"
              },
              value: {
                mode: "entity",
                entity_id: "sensor.living_room_temperature",
                decimals: 1,
                font: "montserrat",
                size: 28,
                color: "#FFFFFF"
              },
              unit: {
                mode: "static",
                text: "°C",
                font: "montserrat",
                size: 16,
                color: "#A6A6A6"
              }
            },
            {
              id: "elecgraph",
              type: "bar_graph",
              align: "top_left",
              x: 12,
              y: 95,
              h: 60,
              bar_w: 6,
              gap: 2,
              min_bar_h: 2,
              show_ticks: true,
              min: 0.08,
              max: 0.32,
              y_labels: ["0.08", "0.32"],
              x_labels: ["14:00", "20:00"],
              bars: [
                { v: 0.14, c: "#008000" },
                { v: 0.08, c: "#00FF00" },
                { v: 0.27, c: "#FF8C00" },
                { v: 0.19, c: "#22C55E" },
                { v: 0.31, c: "#EF4444" }
              ]
            },
            {
              id: "battery",
              type: "canvas",
              align: "top_right",
              x: 12,
              y: 38,
              w: 64,
              h: 16,
              draw: [
                { op: "rect", x: 0, y: 0, w: 24, h: 12, c: "#FFFFFF" },
                { op: "fill_rect", x: 24, y: 3, w: 2, h: 6, c: "#FFFFFF" },
                { op: "fill_rect", x: 2, y: 2, w: 15, h: 8, c: "#22C55E" },
                {
                  op: "text",
                  x: 28,
                  y: 0,
                  font: "montserrat",
                  size: 14,
                  c: "#FFFFFF",
                  text: "NoM"
                }
              ]
            }
          ]
        },
        bars: {
          bar1_l: {
            icon: "mdi_solar_power_48",
            icon_color: "#FACC15",
            label: "4.6 kW",
            sub: "Solar"
          },
          bar1_r: {
            icon: "mdi_battery_charging_48",
            icon_color: "#22C55E",
            label: "84%",
            sub: "Home Bat"
          }
        },
        buttons: {
          bar1_l: {
            short: {
              ha_action: {
                service: "light.toggle",
                target: { entity_id: "light.office_desk" }
              }
            }
          }
        },
        leds: {}
      }
    ]
  };
}

function mergeUpdatedEntities(prev: HAEntity[], incoming: HAEntity[]): HAEntity[] {
  if (incoming.length === 0) return prev;
  const prevById = new Map<string, HAEntity>();
  for (const ent of prev) {
    prevById.set(ent.entity_id, ent);
  }
  let changed = false;
  const incomingById = new Map<string, HAEntity>();
  for (const ent of incoming) {
    incomingById.set(ent.entity_id, ent);
    const existing = prevById.get(ent.entity_id);
    if (
      !existing ||
      existing.state !== ent.state ||
      JSON.stringify(existing.attributes ?? {}) !== JSON.stringify(ent.attributes ?? {})
    ) {
      changed = true;
    }
  }
  if (!changed) return prev;
  const next = prev.map((ent) => incomingById.get(ent.entity_id) ?? ent);
  for (const ent of incoming) {
    if (!prevById.has(ent.entity_id)) {
      next.push(ent);
    }
  }
  return next;
}

export const App: React.FC = () => {
  const [devices, setDevices] = useState<DeviceRecord[]>([]);
  const [selectedMac, setSelectedMac] = useState<string>("");
  const [entities, setEntities] = useState<HAEntity[]>([]);
  const [activeLayer, setActiveLayer] = useState<"global" | string>("energy");
  const [selection, setSelection] = useState<SelectionTarget>(null);
  const [viewMode, setViewMode] = useState<"studio" | "provision" | "settings">("studio");
  const [supervisorConnected, setSupervisorConnected] = useState(false);
  const [mqttConnected, setMqttConnected] = useState(false);
  const [connectedMacs, setConnectedMacs] = useState<string[]>([]);
  const [templateResults, setTemplateResults] = useState<Record<string, string>>({});
  const [templateErrors, setTemplateErrors] = useState<Record<string, string>>({});
  const [saveBanner, setSaveBanner] = useState<string | null>(null);
  const [newMac, setNewMac] = useState("");
  const [showNewDevice, setShowNewDevice] = useState(false);
  const [pendingDevices, setPendingDevices] = useState<PendingDeviceRecord[]>([]);
  const [adoptNames, setAdoptNames] = useState<Record<string, string>>({});
  const [adoptingMac, setAdoptingMac] = useState<string | null>(null);
  const [showRenameDevice, setShowRenameDevice] = useState(false);
  const [renameDraft, setRenameDraft] = useState("");
  const [confirmDeleteMac, setConfirmDeleteMac] = useState<string | null>(null);
  const fullCatalogLoadedRef = useRef(false);
  const watchedEntityIdsRef = useRef<string[]>([]);

  useEffect(() => {
    let active = true;
    const loadInitial = async () => {
      try {
        const [healthRes, devsRes, entsRes, pendingRes] = await Promise.all([
          getHealth(),
          listDevices(),
          listEntities(),
          listPendingDevices().catch(() => [] as PendingDeviceRecord[])
        ]);
        if (!active) return;
        setSupervisorConnected(healthRes.supervisor_connected);
        setMqttConnected(Boolean(healthRes.mqtt_connected));
        setConnectedMacs(healthRes.connected_devices);
        setEntities(entsRes);
        fullCatalogLoadedRef.current = healthRes.supervisor_connected && entsRes.length > 0;
        setPendingDevices(pendingRes);
        if (devsRes.length > 0) {
          setDevices(devsRes);
          setSelectedMac(devsRes[0].mac);
          setActiveLayer(devsRes[0].pages[0]?.id ?? "global");
        } else {
          const starter = createStarterDevice();
          setDevices([starter]);
          setSelectedMac(starter.mac);
          setActiveLayer(starter.pages[0].id);
        }
      } catch {
        if (!active) return;
        const starter = createStarterDevice();
        setDevices([starter]);
        setSelectedMac(starter.mac);
        setActiveLayer(starter.pages[0].id);
      }
    };
    void loadInitial();

    const runPoll = () => {
      if (!active || document.hidden) return;
      void Promise.all([
        getHealth(),
        listPendingDevices().catch(() => [] as PendingDeviceRecord[])
      ])
        .then(([healthRes, pendingRes]) => {
          if (!active) return;
          setSupervisorConnected(healthRes.supervisor_connected);
          setMqttConnected(Boolean(healthRes.mqtt_connected));
          setConnectedMacs(healthRes.connected_devices);
          setPendingDevices(pendingRes);
          if (!healthRes.supervisor_connected) {
            fullCatalogLoadedRef.current = false;
            return;
          }
          if (!fullCatalogLoadedRef.current) {
            void listEntities()
              .then((ents) => {
                if (!active) return;
                fullCatalogLoadedRef.current = ents.length > 0;
                setEntities(ents);
              })
              .catch(() => {
                // ignore transient entity refresh errors
              });
            return;
          }
          const watchedIds = watchedEntityIdsRef.current;
          if (watchedIds.length > 0) {
            void listEntities(watchedIds)
              .then((subset) => {
                if (!active) return;
                setEntities((prev) => mergeUpdatedEntities(prev, subset));
              })
              .catch(() => {
                // ignore transient entity refresh errors
              });
          }
        })
        .catch(() => {
          // ignore transient poll failures
        });
    };

    const pollTimer = setInterval(runPoll, 5000);
    const handleVisibility = () => {
      if (!document.hidden) {
        runPoll();
      }
    };
    document.addEventListener("visibilitychange", handleVisibility);

    return () => {
      active = false;
      clearInterval(pollTimer);
      document.removeEventListener("visibilitychange", handleVisibility);
    };
  }, []);

  const currentDevice = devices.find((d) => d.mac === selectedMac) ?? devices[0] ?? null;
  watchedEntityIdsRef.current = extractDeviceEntityIds(currentDevice);

  useEffect(() => {
    const templates = extractDeviceTemplates(currentDevice);
    if (templates.length === 0) {
      setTemplateErrors({});
      return;
    }
    let cancelled = false;
    const timer = setTimeout(() => {
      void previewTemplates(templates)
        .then((res) => {
          if (cancelled) return;
          setTemplateResults((prev) => ({ ...prev, ...res.results }));
          setTemplateErrors(res.errors);
        })
        .catch(() => {
          // ignore transient preview errors when offline
        });
    }, 100);
    return () => {
      cancelled = true;
      clearTimeout(timer);
    };
  }, [currentDevice, entities]);
  const activePage: PageConfig | null =
    currentDevice && activeLayer !== "global"
      ? (currentDevice.pages.find((p) => p.id === activeLayer) ?? currentDevice.pages[0] ?? null)
      : null;

  const updateCurrentDevice = (updater: (prev: DeviceRecord) => DeviceRecord) => {
    if (!currentDevice) return;
    setDevices((prev) => prev.map((d) => (d.mac === currentDevice.mac ? updater(d) : d)));
  };

  const handleSave = async () => {
    if (!currentDevice) return;
    setSaveBanner("Saving...");
    try {
      const updated = await updateDeviceConfig(currentDevice.mac, {
        name: currentDevice.name,
        global: currentDevice.global,
        pages: currentDevice.pages
      });
      setDevices((prev) => prev.map((d) => (d.mac === updated.mac ? updated : d)));
      setSaveBanner(`Saved & pushed rev ${updated.config_rev}`);
    } catch (err) {
      setSaveBanner(err instanceof Error ? err.message : "Save failed");
    }
  };

  const upsertLocalDevice = (device: DeviceRecord) => {
    setDevices((prev) => {
      const exists = prev.some((d) => d.mac === device.mac);
      return exists ? prev.map((d) => (d.mac === device.mac ? device : d)) : [...prev, device];
    });
    setSelectedMac(device.mac);
    setActiveLayer(device.pages[0]?.id ?? "global");
    setSelection(null);
  };

  const handleCreateDevice = async (e: React.FormEvent) => {
    e.preventDefault();
    if (!newMac.trim()) return;
    try {
      const created = await createDevice({ mac: newMac.trim(), bar_count: 2, board: "v2" });
      upsertLocalDevice(created);
      setNewMac("");
      setShowNewDevice(false);
    } catch (err) {
      setSaveBanner(err instanceof Error ? err.message : "Create failed");
    }
  };

  const handleAdoptPending = async (pending: PendingDeviceRecord) => {
    setAdoptingMac(pending.mac);
    try {
      const adopted = await adoptPendingDevice({
        mac: pending.mac,
        name: adoptNames[pending.mac]?.trim() || undefined,
        board: pending.board,
        bar_count: pending.bar_count
      });
      upsertLocalDevice(adopted);
      setPendingDevices((prev) => prev.filter((p) => p.mac !== pending.mac));
      setSaveBanner(`Adopted ${adopted.name} (${adopted.mac}). Device will connect within ~5s.`);
    } catch (err) {
      setSaveBanner(err instanceof Error ? err.message : "Adopt failed");
    } finally {
      setAdoptingMac(null);
    }
  };

  const handleDismissPending = async (mac: string) => {
    try {
      await dismissPendingDevice(mac);
      setPendingDevices((prev) => prev.filter((p) => p.mac !== mac));
    } catch (err) {
      setSaveBanner(err instanceof Error ? err.message : "Dismiss failed");
    }
  };

  const handleRenameDevice = async (e: React.FormEvent) => {
    e.preventDefault();
    if (!currentDevice) return;
    const nextName = renameDraft.trim();
    if (!nextName) return;
    try {
      const updated = await renameDevice(currentDevice.mac, nextName);
      updateCurrentDevice((prev) => ({ ...prev, name: updated.name }));
      setShowRenameDevice(false);
      setSaveBanner(`Renamed device to ${updated.name}`);
    } catch (err) {
      const msg = err instanceof Error ? err.message : "Rename failed";
      if (msg === "Device not found") {
        updateCurrentDevice((prev) => ({ ...prev, name: nextName }));
        setShowRenameDevice(false);
        setSaveBanner(`Renamed local draft device to ${nextName}`);
        return;
      }
      setSaveBanner(msg);
    }
  };

  const handleDeleteDevice = async (mac: string) => {
    try {
      await deleteDevice(mac);
    } catch (err) {
      const msg = err instanceof Error ? err.message : "Remove failed";
      if (msg !== "Device not found") {
        setSaveBanner(msg);
        return;
      }
    }
    const remaining = devices.filter((d) => d.mac !== mac);
    setDevices(remaining);
    setConnectedMacs((prev) => prev.filter((m) => m !== mac));
    setConfirmDeleteMac(null);
    setShowRenameDevice(false);
    setSelection(null);
    if (remaining.length > 0) {
      setSelectedMac(remaining[0].mac);
      setActiveLayer(remaining[0].pages[0]?.id ?? "global");
    } else {
      setSelectedMac("");
      setActiveLayer("global");
    }
    setSaveBanner(`Removed device ${mac}`);
  };

  const handleAddPage = () => {
    if (!currentDevice) return;
    const idx = currentDevice.pages.length + 1;
    const newPage: PageConfig = {
      id: `page_${idx}`,
      name: `Page ${idx}`,
      main: { bg: "#000000", widgets: [] },
      bars: {},
      buttons: {},
      leds: {}
    };
    updateCurrentDevice((prev) => ({
      ...prev,
      pages: [...prev.pages, newPage]
    }));
    setActiveLayer(newPage.id);
    setSelection(null);
  };

  const handleRenamePage = (pageId: string, nextName: string) => {
    const clean = nextName.trim();
    if (!currentDevice || !clean) return;
    updateCurrentDevice((prev) => ({
      ...prev,
      pages: prev.pages.map((p) => (p.id === pageId ? { ...p, name: clean } : p))
    }));
  };

  const handleDeletePage = (pageId: string) => {
    if (!currentDevice || currentDevice.pages.length <= 1) return;
    updateCurrentDevice((prev) => ({
      ...prev,
      pages: prev.pages.filter((p) => p.id !== pageId)
    }));
    if (activeLayer === pageId) {
      const remaining = currentDevice.pages.find((p) => p.id !== pageId);
      setActiveLayer(remaining?.id ?? "global");
    }
    setSelection(null);
  };

  const deviceImportInputRef = useRef<HTMLInputElement | null>(null);

  const handleExportDeviceConfig = () => {
    if (!currentDevice) return;
    const payload = {
      format: "homebutton_device_config",
      schema_version: "1.2",
      exported_at: new Date().toISOString(),
      device: {
        name: currentDevice.name,
        board: currentDevice.board,
        bar_count: currentDevice.bar_count,
        global: currentDevice.global,
        pages: currentDevice.pages
      }
    };
    const slug =
      currentDevice.name
        .toLowerCase()
        .replace(/[^a-z0-9]+/g, "-")
        .replace(/^-|-$/g, "") || currentDevice.mac;
    const blob = new Blob([JSON.stringify(payload, null, 2)], { type: "application/json" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = `homebutton-${slug}.json`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    URL.revokeObjectURL(url);
    setSaveBanner(`Exported ${currentDevice.name} config to homebutton-${slug}.json`);
  };

  const handleImportDeviceConfig = async (event: React.ChangeEvent<HTMLInputElement>) => {
    const file = event.target.files?.[0];
    event.target.value = "";
    if (!file || !currentDevice) return;

    try {
      const text = await file.text();
      const parsed = JSON.parse(text) as Record<string, unknown>;
      let candidate: Record<string, unknown> | null = null;

      if (parsed && typeof parsed === "object") {
        if (parsed.device && typeof parsed.device === "object" && !Array.isArray(parsed.device)) {
          candidate = parsed.device as Record<string, unknown>;
        } else if (parsed.devices && typeof parsed.devices === "object") {
          if (Array.isArray(parsed.devices)) {
            const byMac = parsed.devices.find(
              (d) =>
                d &&
                typeof d === "object" &&
                String((d as Record<string, unknown>).mac ?? "").toLowerCase() === currentDevice.mac
            );
            candidate =
              (byMac as Record<string, unknown> | undefined) ??
              (parsed.devices.length === 1 && parsed.devices[0] && typeof parsed.devices[0] === "object"
                ? (parsed.devices[0] as Record<string, unknown>)
                : null);
          } else {
            const map = parsed.devices as Record<string, unknown>;
            const matched = map[currentDevice.mac];
            const keys = Object.keys(map);
            if (matched && typeof matched === "object") {
              candidate = matched as Record<string, unknown>;
            } else if (keys.length === 1 && map[keys[0]] && typeof map[keys[0]] === "object") {
              candidate = map[keys[0]] as Record<string, unknown>;
            }
          }
        } else if (
          (parsed.global && typeof parsed.global === "object") ||
          Array.isArray(parsed.pages)
        ) {
          candidate = parsed;
        }
      }

      if (
        !candidate ||
        ((!candidate.global || typeof candidate.global !== "object") && !Array.isArray(candidate.pages))
      ) {
        setSaveBanner(
          "Import failed: JSON must contain a device config (global/pages), or use Settings → Restore Backup for multi-device backups."
        );
        return;
      }

      const nextGlobal =
        candidate.global && typeof candidate.global === "object"
          ? (candidate.global as DeviceRecord["global"])
          : currentDevice.global;
      const nextPages = Array.isArray(candidate.pages)
        ? (candidate.pages as PageConfig[])
        : currentDevice.pages;

      updateCurrentDevice((prev) => ({
        ...prev,
        global: nextGlobal,
        pages: nextPages
      }));
      setActiveLayer(nextPages[0]?.id ?? "global");
      setSelection(null);
      setSaveBanner(
        `Imported layout (${nextPages.length} page${nextPages.length === 1 ? "" : "s"}) into ${currentDevice.name} — click Save & Push to apply.`
      );
    } catch (err) {
      setSaveBanner(
        `Import failed: ${err instanceof Error ? err.message : "Invalid JSON file"}`
      );
    }
  };

  const isDeviceOnline = currentDevice ? connectedMacs.includes(currentDevice.mac) : false;

  return (
    <div className="min-h-screen bg-slate-950 text-slate-100">
      {/* Top Studio Bar */}
      <header className="sticky top-0 z-40 border-b border-slate-800 bg-slate-900/95 px-5 py-3 backdrop-blur">
        <div className="mx-auto flex max-w-7xl flex-wrap items-center justify-between gap-3">
          <div className="flex items-center gap-3">
            <div className="flex h-8 w-8 items-center justify-center rounded-lg bg-sky-500/20 font-mono text-sm font-bold text-sky-400">
              OB
            </div>
            <div>
              <h1 className="text-sm font-semibold text-white">HomeButton Studio</h1>
              <div className="flex items-center gap-2 text-[11px] text-slate-400">
                <span className="flex items-center gap-1">
                  {supervisorConnected ? (
                    <Wifi className="h-3 w-3 text-emerald-400" />
                  ) : (
                    <WifiOff className="h-3 w-3 text-slate-500" />
                  )}
                  HA {supervisorConnected ? "Synced" : "Offline/Mock"}
                </span>
                <span>·</span>
                <span className="flex items-center gap-1">
                  <span
                    className={`inline-block h-1.5 w-1.5 rounded-full ${
                      mqttConnected ? "bg-emerald-400" : "bg-slate-500"
                    }`}
                  />
                  MQTT {mqttConnected ? "Connected" : "Offline"}
                </span>
                <span>·</span>
                <span>{entities.length} entities</span>
              </div>
            </div>
          </div>

          {/* Device Selector & Actions */}
          <div className="flex flex-wrap items-center gap-2">
            {currentDevice && (
              <div className="flex items-center gap-1.5">
                <select
                  aria-label="Select Device"
                  value={currentDevice.mac}
                  onChange={(e) => {
                    const nextMac = e.target.value;
                    setSelectedMac(nextMac);
                    const nextDev = devices.find((d) => d.mac === nextMac);
                    setActiveLayer(nextDev?.pages[0]?.id ?? "global");
                    setSelection(null);
                    setShowRenameDevice(false);
                    setConfirmDeleteMac(null);
                  }}
                  className="rounded-lg border border-slate-700 bg-slate-800 px-2.5 py-1.5 text-xs text-white"
                >
                  {devices.map((d) => (
                    <option key={d.mac} value={d.mac}>
                      {d.name} ({d.mac})
                    </option>
                  ))}
                </select>
                <span
                  className={`rounded-full px-2 py-0.5 text-[10px] font-medium ${
                    isDeviceOnline
                      ? "bg-emerald-500/20 text-emerald-300"
                      : "bg-slate-800 text-slate-400"
                  }`}
                >
                  {isDeviceOnline ? "Online" : "Offline"}
                </span>
                <button
                  type="button"
                  title="Rename device"
                  aria-label="Rename device"
                  onClick={() => {
                    setRenameDraft(currentDevice.name);
                    setShowRenameDevice((v) => !v);
                    setConfirmDeleteMac(null);
                    setShowNewDevice(false);
                  }}
                  className="rounded-lg border border-slate-700 bg-slate-800 p-1.5 text-slate-300 hover:border-sky-400 hover:text-white"
                >
                  <Pencil className="h-3.5 w-3.5" />
                </button>
                <button
                  type="button"
                  title="Export device config (JSON)"
                  aria-label="Export device config"
                  onClick={handleExportDeviceConfig}
                  className="rounded-lg border border-slate-700 bg-slate-800 p-1.5 text-slate-300 hover:border-sky-400 hover:text-white"
                >
                  <Download className="h-3.5 w-3.5" />
                </button>
                <button
                  type="button"
                  title="Import device config (JSON)"
                  aria-label="Import device config"
                  onClick={() => deviceImportInputRef.current?.click()}
                  className="rounded-lg border border-slate-700 bg-slate-800 p-1.5 text-slate-300 hover:border-emerald-400 hover:text-white"
                >
                  <Upload className="h-3.5 w-3.5" />
                </button>
                <input
                  ref={deviceImportInputRef}
                  type="file"
                  accept=".json,application/json"
                  className="hidden"
                  onChange={(e) => void handleImportDeviceConfig(e)}
                />
                {confirmDeleteMac === currentDevice.mac ? (
                  <div className="flex items-center gap-1 rounded-lg border border-rose-500/50 bg-rose-950/60 px-1.5 py-1">
                    <button
                      type="button"
                      onClick={() => void handleDeleteDevice(currentDevice.mac)}
                      className="rounded bg-rose-600 px-2 py-0.5 text-[11px] font-semibold text-white hover:bg-rose-500"
                    >
                      Confirm Remove
                    </button>
                    <button
                      type="button"
                      onClick={() => setConfirmDeleteMac(null)}
                      className="rounded px-1.5 py-0.5 text-[11px] text-slate-300 hover:text-white"
                    >
                      Cancel
                    </button>
                  </div>
                ) : (
                  <button
                    type="button"
                    title="Remove device"
                    aria-label="Remove device"
                    onClick={() => {
                      setConfirmDeleteMac(currentDevice.mac);
                      setShowRenameDevice(false);
                      setShowNewDevice(false);
                    }}
                    className="rounded-lg border border-slate-700 bg-slate-800 p-1.5 text-slate-300 hover:border-rose-400 hover:text-rose-300"
                  >
                    <Trash2 className="h-3.5 w-3.5" />
                  </button>
                )}
              </div>
            )}

            <button
              type="button"
              onClick={() => setShowNewDevice((v) => !v)}
              className="flex items-center gap-1 rounded-lg border border-slate-700 bg-slate-800 px-2.5 py-1.5 text-xs text-slate-200 hover:border-sky-400"
            >
              <Plus className="h-3.5 w-3.5" />
              New Device
            </button>

            <div className="flex rounded-lg border border-slate-700 bg-slate-950 p-0.5 text-xs">
              <button
                type="button"
                onClick={() => setViewMode("studio")}
                className={`flex items-center gap-1 rounded-md px-2.5 py-1 transition ${
                  viewMode === "studio" ? "bg-sky-600 text-white" : "text-slate-400"
                }`}
              >
                <Sliders className="h-3.5 w-3.5" />
                Configurator
              </button>
              <button
                type="button"
                onClick={() => setViewMode("provision")}
                className={`flex items-center gap-1 rounded-md px-2.5 py-1 transition ${
                  viewMode === "provision" ? "bg-sky-600 text-white" : "text-slate-400"
                }`}
              >
                <Usb className="h-3.5 w-3.5" />
                USB Flash & Provision
              </button>
              <button
                type="button"
                onClick={() => setViewMode("settings")}
                className={`flex items-center gap-1 rounded-md px-2.5 py-1 transition ${
                  viewMode === "settings" ? "bg-sky-600 text-white" : "text-slate-400"
                }`}
              >
                <Settings className="h-3.5 w-3.5" />
                Settings
              </button>
            </div>

            {viewMode === "studio" && currentDevice && (
              <button
                type="button"
                onClick={() => void handleSave()}
                className="flex items-center gap-1.5 rounded-lg bg-sky-600 px-3 py-1.5 text-xs font-semibold text-white hover:bg-sky-500"
              >
                <Save className="h-3.5 w-3.5" />
                Save & Push
              </button>
            )}
          </div>
        </div>

        {saveBanner && (
          <div className="mx-auto mt-2 max-w-7xl font-mono text-[11px] text-sky-300">
            {saveBanner}
          </div>
        )}

        {pendingDevices.length > 0 && (
          <div className="mx-auto mt-2.5 flex max-w-7xl flex-col gap-2">
            {pendingDevices.map((p) => (
              <div
                key={p.mac}
                className="flex flex-wrap items-center justify-between gap-2 rounded-lg border border-amber-500/40 bg-amber-500/10 px-3 py-2 text-xs"
              >
                <div className="flex flex-wrap items-center gap-2 text-amber-200">
                  <Radio className="h-4 w-4 text-amber-400" />
                  <span className="font-semibold">
                    {p.reason === "token_mismatch"
                      ? "Re-provisioned HomeButton waiting"
                      : "Discovered new HomeButton"}
                  </span>
                  <span className="font-mono text-[11px] text-amber-100">{p.mac}</span>
                  <span className="text-[11px] text-slate-300">
                    {p.board.toUpperCase()} · {p.bar_count} bar{p.bar_count === 1 ? "" : "s"}
                    {p.client_ip ? ` · ${p.client_ip}` : ""}
                  </span>
                </div>
                <div className="flex items-center gap-2">
                  <input
                    type="text"
                    value={adoptNames[p.mac] ?? ""}
                    onChange={(e) =>
                      setAdoptNames((prev) => ({ ...prev, [p.mac]: e.target.value }))
                    }
                    placeholder={`HomeButton ${p.mac.slice(-4).toUpperCase()}`}
                    className="w-40 rounded border border-slate-700 bg-slate-950 px-2 py-1 text-xs text-white"
                  />
                  <button
                    type="button"
                    disabled={adoptingMac === p.mac}
                    onClick={() => void handleAdoptPending(p)}
                    className="flex items-center gap-1 rounded bg-emerald-600 px-2.5 py-1 text-xs font-semibold text-white hover:bg-emerald-500 disabled:opacity-50"
                  >
                    <Check className="h-3.5 w-3.5" />
                    {adoptingMac === p.mac ? "Adopting..." : "Adopt"}
                  </button>
                  <button
                    type="button"
                    aria-label={`Dismiss ${p.mac}`}
                    onClick={() => void handleDismissPending(p.mac)}
                    className="rounded border border-slate-700 bg-slate-900 p-1 text-slate-400 hover:text-white"
                  >
                    <X className="h-3.5 w-3.5" />
                  </button>
                </div>
              </div>
            ))}
          </div>
        )}

        {showRenameDevice && currentDevice && (
          <form
            onSubmit={(e) => void handleRenameDevice(e)}
            className="mx-auto mt-3 flex max-w-7xl items-center gap-2 rounded-lg border border-sky-500/40 bg-slate-950 p-2.5"
          >
            <span className="font-mono text-[11px] text-slate-400">{currentDevice.mac}</span>
            <input
              type="text"
              value={renameDraft}
              onChange={(e) => setRenameDraft(e.target.value)}
              placeholder="Device name"
              className="flex-1 rounded border border-slate-700 bg-slate-900 px-2.5 py-1 text-xs text-white"
            />
            <button
              type="submit"
              className="rounded bg-sky-600 px-3 py-1 text-xs font-semibold text-white hover:bg-sky-500"
            >
              Rename
            </button>
            <button
              type="button"
              onClick={() => setShowRenameDevice(false)}
              className="rounded border border-slate-700 px-2.5 py-1 text-xs text-slate-300 hover:text-white"
            >
              Cancel
            </button>
          </form>
        )}

        {showNewDevice && (
          <form
            onSubmit={(e) => void handleCreateDevice(e)}
            className="mx-auto mt-3 flex max-w-7xl items-center gap-2 rounded-lg border border-slate-700 bg-slate-950 p-2.5"
          >
            <input
              type="text"
              value={newMac}
              onChange={(e) => setNewMac(e.target.value)}
              placeholder="MAC address (e.g. 11:22:33:44:55:66)"
              className="flex-1 rounded border border-slate-700 bg-slate-900 px-2.5 py-1 font-mono text-xs text-white"
            />
            <button
              type="submit"
              className="rounded bg-emerald-600 px-3 py-1 text-xs font-semibold text-white"
            >
              Register
            </button>
          </form>
        )}
      </header>

      {/* Main Content */}
      <main className="mx-auto max-w-7xl p-5">
        {viewMode === "settings" ? (
          <SettingsPanel
            onApplied={(updated: RuntimeSettingsPublic) => {
              setSupervisorConnected(updated.supervisor_connected);
              setMqttConnected(updated.mqtt_connected);
              fullCatalogLoadedRef.current = false;
              void listEntities()
                .then((ents) => {
                  fullCatalogLoadedRef.current = updated.supervisor_connected && ents.length > 0;
                  setEntities(ents);
                })
                .catch(() => {
                  // ignore transient error immediately after reconnect
                });
            }}
            onDevicesRestored={(nextDevices: DeviceRecord[], count: number) => {
              setDevices(nextDevices);
              if (nextDevices.length > 0) {
                const stillSelected = nextDevices.find((d) => d.mac === selectedMac);
                const pick = stillSelected ?? nextDevices[0];
                setSelectedMac(pick.mac);
                setActiveLayer(pick.pages[0]?.id ?? "global");
              }
              setSelection(null);
              setSaveBanner(
                `Restored ${count} device${count === 1 ? "" : "s"} from backup and synced online hardware.`
              );
            }}
          />
        ) : viewMode === "provision" ? (
          <ProvisionPanel
            device={currentDevice}
            isOnline={isDeviceOnline}
            onProvisioned={(dev) => {
              upsertLocalDevice(dev);
              setSaveBanner(`Provisioned & registered ${dev.name} (${dev.mac}).`);
            }}
          />
        ) : !currentDevice ? (
          <div className="mx-auto max-w-xl rounded-xl border border-slate-800 bg-slate-900/70 p-6 text-center">
            <h2 className="text-sm font-semibold text-white">No HomeButton devices registered</h2>
            <p className="mt-1 text-xs text-slate-400">
              Flash and provision a device over USB, wait for an online device to appear for one-click
              Adopt, or register a device manually.
            </p>
            <div className="mt-4 flex flex-wrap justify-center gap-2">
              <button
                type="button"
                onClick={() => setViewMode("provision")}
                className="flex items-center gap-1.5 rounded-lg bg-sky-600 px-3.5 py-2 text-xs font-semibold text-white hover:bg-sky-500"
              >
                <Usb className="h-3.5 w-3.5" />
                USB Flash & Provision
              </button>
              <button
                type="button"
                onClick={() => setShowNewDevice(true)}
                className="flex items-center gap-1.5 rounded-lg border border-slate-700 bg-slate-800 px-3.5 py-2 text-xs font-medium text-slate-200 hover:border-sky-400"
              >
                <Plus className="h-3.5 w-3.5" />
                New Device
              </button>
            </div>
          </div>
        ) : (
          currentDevice && (
            <div className="flex flex-col gap-5">
              <LayerSwitcher
                device={currentDevice}
                activeLayer={activeLayer}
                activePage={activePage}
                onSelectLayer={(layerId) => {
                  setActiveLayer(layerId);
                  setSelection(null);
                }}
                onAddPage={handleAddPage}
                onRenamePage={handleRenamePage}
                onDeletePage={handleDeletePage}
                onChangeBoard={(board: BoardVariant) =>
                  updateCurrentDevice((prev) => ({
                    ...prev,
                    board,
                    psram_free: board === "v1" ? 0 : 8388608
                  }))
                }
                onChangeBarCount={(barCount: number) =>
                  updateCurrentDevice((prev) => ({ ...prev, bar_count: barCount }))
                }
              />

              <div className="grid gap-5 lg:grid-cols-[1fr_380px]">
                <HardwareCanvas
                  device={currentDevice}
                  activeLayer={activeLayer}
                  activePage={activePage}
                  entities={entities}
                  templateResults={templateResults}
                  selection={selection}
                  onSelect={setSelection}
                />

                <PropertyInspector
                  device={currentDevice}
                  activeLayer={activeLayer}
                  activePage={activePage}
                  entities={entities}
                  templateResults={templateResults}
                  templateErrors={templateErrors}
                  selection={selection}
                  onUpdateDevice={updateCurrentDevice}
                  onSelect={setSelection}
                />
              </div>
            </div>
          )
        )}
      </main>
    </div>
  );
};

export default App;
