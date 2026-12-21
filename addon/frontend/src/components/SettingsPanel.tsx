import React, { useEffect, useRef, useState } from "react";
import { CheckCircle2, Download, Eye, EyeOff, RefreshCw, RotateCcw, Save, Server, ShieldCheck, Upload, Wifi, WifiOff } from "lucide-react";
import { exportStudioBackup, getSettings, importStudioBackup, updateSettings } from "../api/client";
import type { DeviceRecord, RuntimeSettingsPublic, RuntimeSettingsUpdate } from "../types/homebutton";

interface SettingsPanelProps {
  onApplied?: (settings: RuntimeSettingsPublic) => void;
  onDevicesRestored?: (devices: DeviceRecord[], count: number) => void;
}

export const SettingsPanel: React.FC<SettingsPanelProps> = ({ onApplied, onDevicesRestored }) => {
  const [settings, setSettings] = useState<RuntimeSettingsPublic | null>(null);
  const [haBaseUrl, setHaBaseUrl] = useState("");
  const [haWsUrl, setHaWsUrl] = useState("");
  const [haToken, setHaToken] = useState("");
  const [clearHaToken, setClearHaToken] = useState(false);
  const [showHaToken, setShowHaToken] = useState(false);

  const [mqttHost, setMqttHost] = useState("");
  const [mqttPort, setMqttPort] = useState("1883");
  const [mqttUser, setMqttUser] = useState("");
  const [mqttPass, setMqttPass] = useState("");
  const [clearMqttPass, setClearMqttPass] = useState(false);
  const [showMqttPass, setShowMqttPass] = useState(false);

  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [statusMessage, setStatusMessage] = useState<string | null>(null);
  const [errorMessage, setErrorMessage] = useState<string | null>(null);

  const [includeTokens, setIncludeTokens] = useState(true);
  const [backupBusy, setBackupBusy] = useState(false);
  const [backupStatus, setBackupStatus] = useState<string | null>(null);
  const [backupError, setBackupError] = useState<string | null>(null);
  const backupFileRef = useRef<HTMLInputElement | null>(null);

  const hydrateForm = (data: RuntimeSettingsPublic) => {
    setSettings(data);
    setHaBaseUrl(data.ha_base_url);
    setHaWsUrl(data.ha_ws_url);
    setHaToken("");
    setClearHaToken(false);
    setMqttHost(data.mqtt_host);
    setMqttPort(String(data.mqtt_port || 1883));
    setMqttUser(data.mqtt_user);
    setMqttPass("");
    setClearMqttPass(false);
  };

  const loadCurrent = async (silent = false) => {
    if (!silent) setLoading(true);
    setErrorMessage(null);
    try {
      const data = await getSettings();
      hydrateForm(data);
    } catch (err) {
      setErrorMessage(err instanceof Error ? err.message : "Failed to load settings");
    } finally {
      if (!silent) setLoading(false);
    }
  };

  useEffect(() => {
    void loadCurrent();
  }, []);

  const handleSave = async (event: React.FormEvent) => {
    event.preventDefault();
    setSaving(true);
    setStatusMessage(null);
    setErrorMessage(null);

    const parsedPort = Number.parseInt(mqttPort, 10);
    if (Number.isNaN(parsedPort) || parsedPort < 1 || parsedPort > 65535) {
      setSaving(false);
      setErrorMessage("MQTT Port must be a number between 1 and 65535.");
      return;
    }

    const payload: RuntimeSettingsUpdate = {
      ha_base_url: haBaseUrl.trim(),
      ha_ws_url: haWsUrl.trim(),
      clear_ha_token: clearHaToken,
      mqtt_host: mqttHost.trim(),
      mqtt_port: parsedPort,
      mqtt_user: mqttUser.trim(),
      clear_mqtt_pass: clearMqttPass
    };

    if (haToken.trim()) {
      payload.ha_token = haToken.trim();
      payload.clear_ha_token = false;
    }
    if (mqttPass) {
      payload.mqtt_pass = mqttPass;
      payload.clear_mqtt_pass = false;
    }

    try {
      const updated = await updateSettings(payload);
      hydrateForm(updated);
      setStatusMessage("Saved settings and reconnected Home Assistant / MQTT clients.");
      onApplied?.(updated);
    } catch (err) {
      setErrorMessage(err instanceof Error ? err.message : "Failed to save settings");
    } finally {
      setSaving(false);
    }
  };

  const handleClearOverrides = async () => {
    setSaving(true);
    setStatusMessage(null);
    setErrorMessage(null);
    try {
      const updated = await updateSettings({
        ha_base_url: "",
        ha_ws_url: "",
        clear_ha_token: true,
        mqtt_host: "",
        mqtt_port: 1883,
        mqtt_user: "",
        clear_mqtt_pass: true
      });
      hydrateForm(updated);
      setStatusMessage("Cleared UI overrides; reverted to environment / Supervisor defaults.");
      onApplied?.(updated);
    } catch (err) {
      setErrorMessage(err instanceof Error ? err.message : "Failed to clear overrides");
    } finally {
      setSaving(false);
    }
  };

  const handleExportBackup = async () => {
    setBackupBusy(true);
    setBackupStatus(null);
    setBackupError(null);
    try {
      const data = await exportStudioBackup(includeTokens);
      const stamp = new Date().toISOString().slice(0, 10);
      const filename = `homebutton-studio-backup-${stamp}.json`;
      const blob = new Blob([JSON.stringify(data, null, 2)], { type: "application/json" });
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = filename;
      document.body.appendChild(a);
      a.click();
      a.remove();
      URL.revokeObjectURL(url);
      const count =
        data.devices && typeof data.devices === "object"
          ? Object.keys(data.devices as Record<string, unknown>).length
          : 0;
      setBackupStatus(`Exported ${count} device${count === 1 ? "" : "s"} to ${filename}.`);
    } catch (err) {
      setBackupError(err instanceof Error ? err.message : "Failed to export backup");
    } finally {
      setBackupBusy(false);
    }
  };

  const handleImportBackup = async (event: React.ChangeEvent<HTMLInputElement>) => {
    const file = event.target.files?.[0];
    event.target.value = "";
    if (!file) return;

    setBackupBusy(true);
    setBackupStatus(null);
    setBackupError(null);
    try {
      const text = await file.text();
      const parsed = JSON.parse(text) as unknown;
      const res = await importStudioBackup(parsed);
      setBackupStatus(
        `Imported ${res.count} device${res.count === 1 ? "" : "s"} (${res.imported.join(", ")}) and synced online devices.`
      );
      onDevicesRestored?.(res.devices, res.count);
    } catch (err) {
      setBackupError(err instanceof Error ? err.message : "Failed to import backup JSON");
    } finally {
      setBackupBusy(false);
    }
  };

  if (loading) {
    return (
      <div className="mx-auto max-w-4xl rounded-xl border border-slate-800 bg-slate-900/70 p-6 text-xs text-slate-400">
        Loading Home Assistant and MQTT runtime settings...
      </div>
    );
  }

  return (
    <div className="mx-auto flex max-w-4xl flex-col gap-5">
      {/* Live Connection Status Overview */}
      <section className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <div className="flex flex-wrap items-center justify-between gap-3">
          <div>
            <h2 className="text-sm font-semibold text-white">Remote Home Assistant &amp; MQTT</h2>
            <p className="mt-1 text-xs text-slate-400">
              Configure a remote Home Assistant instance and Mosquitto broker directly from Studio,
              or leave fields blank to use Supervisor add-on auto-discovery or environment variables.
            </p>
          </div>
          <button
            type="button"
            onClick={() => void loadCurrent(true)}
            className="flex items-center gap-1.5 rounded-lg border border-slate-700 bg-slate-800 px-3 py-1.5 text-xs text-slate-200 hover:border-sky-400"
          >
            <RefreshCw className="h-3.5 w-3.5" />
            Refresh Status
          </button>
        </div>

        {settings && (
          <div className="mt-4 grid gap-3 sm:grid-cols-2">
            <div className="rounded-lg border border-slate-800 bg-slate-950/70 p-3 text-xs">
              <div className="flex items-center justify-between gap-2">
                <span className="font-medium text-slate-300">Home Assistant</span>
                <span
                  className={`inline-flex items-center gap-1 rounded-full px-2 py-0.5 text-[11px] font-medium ${
                    settings.supervisor_connected
                      ? "bg-emerald-500/15 text-emerald-300"
                      : "bg-slate-800 text-slate-400"
                  }`}
                >
                  {settings.supervisor_connected ? (
                    <Wifi className="h-3 w-3" />
                  ) : (
                    <WifiOff className="h-3 w-3" />
                  )}
                  {settings.supervisor_connected
                    ? `Connected · ${settings.entity_count} entities`
                    : "Disconnected"}
                </span>
              </div>
              <div className="mt-2 space-y-1 font-mono text-[11px] text-slate-400">
                <div>mode: {settings.effective_auth_mode}</div>
                <div className="truncate" title={settings.effective_ha_url}>
                  http: {settings.effective_ha_url || "(unset)"}
                </div>
                <div className="truncate" title={settings.effective_ha_ws_url}>
                  ws: {settings.effective_ha_ws_url || "(unset)"}
                </div>
              </div>
            </div>

            <div className="rounded-lg border border-slate-800 bg-slate-950/70 p-3 text-xs">
              <div className="flex items-center justify-between gap-2">
                <span className="font-medium text-slate-300">MQTT Broker</span>
                <span
                  className={`inline-flex items-center gap-1 rounded-full px-2 py-0.5 text-[11px] font-medium ${
                    settings.mqtt_connected
                      ? "bg-emerald-500/15 text-emerald-300"
                      : "bg-slate-800 text-slate-400"
                  }`}
                >
                  {settings.mqtt_connected ? (
                    <CheckCircle2 className="h-3 w-3" />
                  ) : (
                    <Server className="h-3 w-3" />
                  )}
                  {settings.mqtt_connected ? "Connected" : "Disconnected"}
                </span>
              </div>
              <div className="mt-2 space-y-1 font-mono text-[11px] text-slate-400">
                <div>
                  broker:{" "}
                  {settings.effective_mqtt_host
                    ? `${settings.effective_mqtt_host}:${settings.effective_mqtt_port}`
                    : "(auto / unset)"}
                </div>
                <div>
                  devices receive this broker automatically on WebSocket connect &amp; save
                </div>
              </div>
            </div>
          </div>
        )}
      </section>

      {/* Configuration Form */}
      <form onSubmit={(e) => void handleSave(e)} className="flex flex-col gap-5">
        <section className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
          <div className="mb-3 flex items-center gap-2">
            <ShieldCheck className="h-4 w-4 text-sky-400" />
            <h3 className="text-xs font-semibold uppercase tracking-wide text-slate-200">
              Home Assistant Connection
            </h3>
          </div>

          <div className="grid gap-4 sm:grid-cols-2">
            <div>
              <label className="block text-[11px] font-medium text-slate-300">
                HA Base URL
              </label>
              <input
                type="text"
                value={haBaseUrl}
                onChange={(e) => setHaBaseUrl(e.target.value)}
                placeholder="http://192.168.1.50:8123"
                className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 font-mono text-xs text-white placeholder-slate-600 focus:border-sky-500 focus:outline-none"
              />
              <p className="mt-1 text-[11px] text-slate-500">
                HTTP(S) URL of Home Assistant. Leave blank to fall back to env or Supervisor.
              </p>
            </div>

            <div>
              <label className="block text-[11px] font-medium text-slate-300">
                HA WebSocket URL (optional)
              </label>
              <input
                type="text"
                value={haWsUrl}
                onChange={(e) => setHaWsUrl(e.target.value)}
                placeholder="Derived automatically from HA Base URL"
                className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 font-mono text-xs text-white placeholder-slate-600 focus:border-sky-500 focus:outline-none"
              />
              <p className="mt-1 text-[11px] text-slate-500">
                Auto-derived as <code className="text-slate-400">ws(s)://host/api/websocket</code>{" "}
                when blank.
              </p>
            </div>
          </div>

          <div className="mt-4">
            <div className="flex items-center justify-between gap-2">
              <label className="block text-[11px] font-medium text-slate-300">
                Long-Lived Access Token
              </label>
              {settings?.ha_token_set && (
                <div className="flex items-center gap-2 text-[11px]">
                  <span className="font-mono text-emerald-400">
                    Stored: {settings.ha_token_masked}
                  </span>
                  <button
                    type="button"
                    onClick={() => setClearHaToken((v) => !v)}
                    className={`rounded px-1.5 py-0.5 text-[10px] font-medium ${
                      clearHaToken
                        ? "bg-rose-500/20 text-rose-300"
                        : "bg-slate-800 text-slate-300 hover:text-rose-300"
                    }`}
                  >
                    {clearHaToken ? "Will clear on save" : "Clear stored token"}
                  </button>
                </div>
              )}
            </div>
            <div className="relative mt-1">
              <input
                type={showHaToken ? "text" : "password"}
                value={haToken}
                onChange={(e) => {
                  setHaToken(e.target.value);
                  if (e.target.value) setClearHaToken(false);
                }}
                placeholder={
                  settings?.ha_token_set
                    ? "Leave blank to keep existing stored token"
                    : "Paste Home Assistant Long-Lived Access Token"
                }
                autoComplete="new-password"
                className="w-full rounded-lg border border-slate-700 bg-slate-950 py-1.5 pl-3 pr-9 font-mono text-xs text-white placeholder-slate-600 focus:border-sky-500 focus:outline-none"
              />
              <button
                type="button"
                aria-label={showHaToken ? "Hide HA token" : "Show HA token"}
                onClick={() => setShowHaToken((v) => !v)}
                className="absolute right-2.5 top-1/2 -translate-y-1/2 text-slate-400 hover:text-slate-200"
              >
                {showHaToken ? <EyeOff className="h-3.5 w-3.5" /> : <Eye className="h-3.5 w-3.5" />}
              </button>
            </div>
          </div>
        </section>

        <section className="rounded-xl border border-slate-800 bg-slate-900/70 p-5">
          <div className="mb-3 flex items-center gap-2">
            <Server className="h-4 w-4 text-sky-400" />
            <h3 className="text-xs font-semibold uppercase tracking-wide text-slate-200">
              MQTT Broker (Studio + Connected HomeButton Devices)
            </h3>
          </div>

          <div className="grid gap-4 sm:grid-cols-3">
            <div className="sm:col-span-2">
              <label className="block text-[11px] font-medium text-slate-300">
                MQTT Host
              </label>
              <input
                type="text"
                value={mqttHost}
                onChange={(e) => setMqttHost(e.target.value)}
                placeholder="192.168.1.50 or core-mosquitto"
                className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 font-mono text-xs text-white placeholder-slate-600 focus:border-sky-500 focus:outline-none"
              />
            </div>

            <div>
              <label className="block text-[11px] font-medium text-slate-300">
                MQTT Port
              </label>
              <input
                type="number"
                min={1}
                max={65535}
                value={mqttPort}
                onChange={(e) => setMqttPort(e.target.value)}
                className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 font-mono text-xs text-white focus:border-sky-500 focus:outline-none"
              />
            </div>

            <div>
              <label className="block text-[11px] font-medium text-slate-300">
                MQTT Username
              </label>
              <input
                type="text"
                value={mqttUser}
                onChange={(e) => setMqttUser(e.target.value)}
                placeholder="mqtt_user"
                className="mt-1 w-full rounded-lg border border-slate-700 bg-slate-950 px-3 py-1.5 font-mono text-xs text-white placeholder-slate-600 focus:border-sky-500 focus:outline-none"
              />
            </div>

            <div className="sm:col-span-2">
              <div className="flex items-center justify-between gap-2">
                <label className="block text-[11px] font-medium text-slate-300">
                  MQTT Password
                </label>
                {settings?.mqtt_pass_set && (
                  <div className="flex items-center gap-2 text-[11px]">
                    <span className="font-mono text-emerald-400">
                      Stored: {settings.mqtt_pass_masked}
                    </span>
                    <button
                      type="button"
                      onClick={() => setClearMqttPass((v) => !v)}
                      className={`rounded px-1.5 py-0.5 text-[10px] font-medium ${
                        clearMqttPass
                          ? "bg-rose-500/20 text-rose-300"
                          : "bg-slate-800 text-slate-300 hover:text-rose-300"
                      }`}
                    >
                      {clearMqttPass ? "Will clear on save" : "Clear stored password"}
                    </button>
                  </div>
                )}
              </div>
              <div className="relative mt-1">
                <input
                  type={showMqttPass ? "text" : "password"}
                  value={mqttPass}
                  onChange={(e) => {
                    setMqttPass(e.target.value);
                    if (e.target.value) setClearMqttPass(false);
                  }}
                  placeholder={
                    settings?.mqtt_pass_set
                      ? "Leave blank to keep existing stored password"
                      : "Optional broker password"
                  }
                  autoComplete="new-password"
                  className="w-full rounded-lg border border-slate-700 bg-slate-950 py-1.5 pl-3 pr-9 font-mono text-xs text-white placeholder-slate-600 focus:border-sky-500 focus:outline-none"
                />
                <button
                  type="button"
                  aria-label={showMqttPass ? "Hide MQTT password" : "Show MQTT password"}
                  onClick={() => setShowMqttPass((v) => !v)}
                  className="absolute right-2.5 top-1/2 -translate-y-1/2 text-slate-400 hover:text-slate-200"
                >
                  {showMqttPass ? <EyeOff className="h-3.5 w-3.5" /> : <Eye className="h-3.5 w-3.5" />}
                </button>
              </div>
            </div>
          </div>
        </section>

        {(statusMessage || errorMessage) && (
          <div
            className={`rounded-lg border px-3 py-2 text-xs ${
              errorMessage
                ? "border-rose-500/40 bg-rose-500/10 text-rose-200"
                : "border-emerald-500/40 bg-emerald-500/10 text-emerald-200"
            }`}
          >
            {errorMessage ?? statusMessage}
          </div>
        )}

        <div className="flex flex-wrap items-center justify-between gap-3">
          <button
            type="button"
            disabled={saving}
            onClick={() => void handleClearOverrides()}
            className="flex items-center gap-1.5 rounded-lg border border-slate-700 bg-slate-800 px-3 py-2 text-xs font-medium text-slate-300 hover:border-rose-400 hover:text-rose-200 disabled:opacity-50"
          >
            <RotateCcw className="h-3.5 w-3.5" />
            Clear Overrides
          </button>

          <button
            type="submit"
            disabled={saving}
            className="flex items-center gap-1.5 rounded-lg bg-sky-600 px-4 py-2 text-xs font-semibold text-white hover:bg-sky-500 disabled:opacity-50"
          >
            <Save className="h-3.5 w-3.5" />
            {saving ? "Saving & Reconnecting..." : "Save & Reconnect"}
          </button>
        </div>
      </form>

      {/* Full Studio Backup & Restore */}
      <section className="rounded-xl border border-slate-800 bg-slate-900/70 p-4">
        <div className="mb-3">
          <h3 className="text-xs font-semibold uppercase tracking-wide text-slate-200">
            Configuration Backup &amp; Restore
          </h3>
          <p className="mt-0.5 text-[11px] text-slate-400">
            Export or restore all HomeButton devices, pages, widgets, bars, and scripts as JSON
            (Home Assistant / MQTT credentials are never exported).
          </p>
        </div>

        <label className="mb-3 flex cursor-pointer items-center gap-2 rounded-lg border border-slate-800 bg-slate-950/50 px-3 py-2 text-xs text-slate-300">
          <input
            type="checkbox"
            checked={includeTokens}
            disabled={backupBusy}
            onChange={(e) => setIncludeTokens(e.target.checked)}
            className="h-3.5 w-3.5 accent-sky-500"
          />
          <span>Include device ws_tokens (keep checked for full server migration/restore)</span>
        </label>

        <div className="flex flex-wrap items-center gap-2.5">
          <button
            type="button"
            disabled={backupBusy}
            onClick={() => void handleExportBackup()}
            className="flex items-center gap-1.5 rounded-lg border border-slate-700 bg-slate-800 px-3.5 py-2 text-xs font-semibold text-slate-100 hover:border-sky-400 hover:text-white disabled:opacity-50"
          >
            <Download className="h-3.5 w-3.5" />
            Export All Devices (.json)
          </button>
          <button
            type="button"
            disabled={backupBusy}
            onClick={() => backupFileRef.current?.click()}
            className="flex items-center gap-1.5 rounded-lg bg-emerald-600 px-3.5 py-2 text-xs font-semibold text-white hover:bg-emerald-500 disabled:opacity-50"
          >
            <Upload className="h-3.5 w-3.5" />
            {backupBusy ? "Working..." : "Import Backup (.json)"}
          </button>
          <input
            ref={backupFileRef}
            type="file"
            accept=".json,application/json"
            className="hidden"
            onChange={(e) => void handleImportBackup(e)}
          />
        </div>

        {(backupStatus || backupError) && (
          <div
            className={`mt-3 rounded-lg border px-3 py-2 text-xs ${
              backupError
                ? "border-rose-500/40 bg-rose-500/10 text-rose-200"
                : "border-emerald-500/40 bg-emerald-500/10 text-emerald-200"
            }`}
          >
            {backupError ?? backupStatus}
          </div>
        )}
      </section>
    </div>
  );
};
