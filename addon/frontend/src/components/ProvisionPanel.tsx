import React, { useEffect, useState } from "react";
import { AlertCircle, CheckCircle2, RefreshCw, Send, Usb, Wifi } from "lucide-react";
import { ESPLoader, Transport } from "esptool-js";
import type { Manifest } from "esp-web-tools/dist/const";
import { createDevice, getSettings, triggerBundledOta } from "../api/client";
import type { BoardVariant, DeviceRecord } from "../types/openbutton";

interface ProvisionPanelProps {
  device: DeviceRecord | null;
  isOnline?: boolean;
  onProvisioned?: (device: DeviceRecord) => void;
}

function randomToken32(): string {
  const bytes = new Uint8Array(16);
  crypto.getRandomValues(bytes);
  return Array.from(bytes, (b) => b.toString(16).padStart(2, "0")).join("");
}

interface SerialPortLike {
  open(options: { baudRate: number; bufferSize?: number }): Promise<void>;
  close(): Promise<void>;
  writable: WritableStream<Uint8Array> | null;
  readable: ReadableStream<Uint8Array> | null;
}

interface NavigatorWithSerial extends Navigator {
  serial?: {
    requestPort(): Promise<SerialPortLike>;
  };
}

export const ProvisionPanel: React.FC<ProvisionPanelProps> = ({
  device,
  isOnline = false,
  onProvisioned
}) => {
  const [board, setBoard] = useState<BoardVariant>(device?.board ?? "v2");
  const [ssid, setSsid] = useState("");
  const [pass, setPass] = useState("");
  const [name, setName] = useState(device?.name ?? "Living Room");
  const [wsUrl, setWsUrl] = useState(
    () => `ws://${window.location.hostname || "homeassistant.local"}:28098/ws`
  );
  const [wsUrlTouched, setWsUrlTouched] = useState(false);
  const [detectedLanIp, setDetectedLanIp] = useState<string>("");
  const [wsToken, setWsToken] = useState(() => device?.ws_token || randomToken32());
  const [logs, setLogs] = useState<string[]>([
    "Ready. Flash firmware via USB (preserves NVS), or send 115200 baud JSON provision."
  ]);
  const [busy, setBusy] = useState(false);
  const [eraseNvs, setEraseNvs] = useState(false);
  const [flashing, setFlashing] = useState(false);
  const [flashProgress, setFlashProgress] = useState<number | null>(null);
  const [flashStatus, setFlashStatus] = useState<string | null>(null);
  const [flashError, setFlashError] = useState<string | null>(null);
  const [otaBusy, setOtaBusy] = useState(false);
  const [otaStatus, setOtaStatus] = useState<string | null>(null);
  const [otaError, setOtaError] = useState<string | null>(null);

  const webSerialSupported =
    typeof navigator !== "undefined" &&
    Boolean((navigator as NavigatorWithSerial).serial) &&
    typeof window !== "undefined" &&
    window.isSecureContext;

  useEffect(() => {
    if (device) {
      setBoard(device.board);
      setName(device.name);
      if (device.ws_token) setWsToken(device.ws_token);
    }
  }, [device]);

  useEffect(() => {
    let cancelled = false;
    void getSettings()
      .then((settings) => {
        if (cancelled) return;
        const lanIp = (settings.host_lan_ip ?? "").trim();
        if (lanIp) {
          setDetectedLanIp(lanIp);
          if (!wsUrlTouched) {
            setWsUrl(`ws://${lanIp}:28098/ws`);
          }
        }
      })
      .catch(() => {
        // Fallback to window.location.hostname
      });
    return () => {
      cancelled = true;
    };
  }, [wsUrlTouched]);

  const manifestUrl =
    board === "v1" ? "./firmware/manifest-v1.json" : "./firmware/manifest-v2.json";

  const provisionPayload = {
    cmd: "provision",
    ssid,
    pass,
    name,
    ws_url: wsUrl,
    ws_token: wsToken
  };

  const appendLog = (line: string) => {
    setLogs((prev) => [...prev.slice(-30), line]);
  };

  const handleOtaPush = async () => {
    if (!device) return;
    setOtaBusy(true);
    setOtaError(null);
    setOtaStatus(`Dispatching ${device.board.toUpperCase()} OTA update to ${device.name}...`);
    try {
      const res = await triggerBundledOta(device.mac);
      setOtaStatus(
        `OTA started (${res.filename}, SHA-256 ${res.sha256.slice(0, 12)}...). Device will download and reboot in ~15–30 s.`
      );
      appendLog(`OTA -> ${res.url} (sha256=${res.sha256.slice(0, 12)}...)`);
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      setOtaError(msg);
      setOtaStatus(null);
      appendLog(`OTA error: ${msg}`);
    } finally {
      setOtaBusy(false);
    }
  };

  const handleUsbFlash = async () => {
    const nav = navigator as NavigatorWithSerial;
    if (!nav.serial || !window.isSecureContext) {
      setFlashError("Web Serial requires Chrome or Edge over HTTPS or localhost.");
      return;
    }

    setFlashError(null);
    setFlashStatus("Select USB serial port...");
    setFlashProgress(null);

    let port: SerialPortLike | null = null;
    try {
      port = await nav.serial.requestPort();
    } catch (err) {
      if (err instanceof Error && err.name === "NotFoundError") {
        setFlashStatus(null);
        return;
      }
      setFlashError(err instanceof Error ? err.message : "Failed selecting serial port");
      setFlashStatus(null);
      return;
    }

    setFlashing(true);
    type EsptoolPort = ConstructorParameters<typeof Transport>[0];
    let transport: Transport | null = null;
    try {
      setFlashStatus("Downloading firmware manifest and binaries...");
      const manifestAbsUrl = new URL(manifestUrl, window.location.href).toString();
      const manifestResp = await fetch(manifestAbsUrl, { cache: "no-store" });
      if (!manifestResp.ok) {
        throw new Error(`Failed loading ${manifestUrl}: HTTP ${manifestResp.status}`);
      }
      const manifest = (await manifestResp.json()) as Manifest;
      const build =
        manifest.builds.find((b) => b.chipFamily === "ESP32-S3") ?? manifest.builds[0];
      if (!build || !build.parts?.length) {
        throw new Error("Firmware manifest has no valid build parts.");
      }

      const fileArray: Array<{ data: Uint8Array; address: number }> = [];
      let totalBytes = 0;
      for (const part of build.parts) {
        const partUrl = new URL(part.path, manifestAbsUrl).toString();
        const partResp = await fetch(partUrl, { cache: "no-store" });
        if (!partResp.ok) {
          throw new Error(`Downloading ${part.path} failed: HTTP ${partResp.status}`);
        }
        const bytes = new Uint8Array(await partResp.arrayBuffer());
        fileArray.push({ data: bytes, address: part.offset });
        totalBytes += bytes.length;
      }

      // If a previous failed run left streams open on this SerialPort handle, close before reconnecting.
      if (port.readable || port.writable) {
        try {
          await port.close();
        } catch {
          // ignore close error on partially open port
        }
      }

      setFlashStatus("Connecting to ESP32-S3 bootloader...");
      appendLog(
        `Flashing ${board.toUpperCase()} (${fileArray.length} parts, ${
          eraseNvs ? "full erase" : "preserving NVS"
        })...`
      );

      transport = new Transport(port as unknown as EsptoolPort, false);
      const esploader = new ESPLoader({
        transport,
        baudrate: 115200,
        romBaudrate: 115200,
        terminal: {
          clean: () => {},
          writeLine: (line: string) => {
            const clean = line.trim();
            if (clean) appendLog(clean);
          },
          write: () => {}
        }
      });

      await esploader.main("default_reset");
      if (!esploader.chip) {
        throw new Error(
          "Could not detect ESP32-S3. Hold the BOOT button, tap RESET (or replug USB), and try again."
        );
      }

      if (eraseNvs) {
        setFlashStatus("Erasing full flash (including NVS)...");
        await esploader.eraseFlash();
      }

      setFlashStatus("Writing firmware: 0%");
      setFlashProgress(0);
      let writtenBeforePart = 0;
      await esploader.writeFlash({
        fileArray,
        flashMode: "keep",
        flashFreq: "keep",
        flashSize: "keep",
        eraseAll: false,
        compress: true,
        reportProgress: (fileIndex: number, written: number, total: number) => {
          const partLen = fileArray[fileIndex]?.data.length ?? 0;
          const partWritten = total > 0 ? (written / total) * partLen : 0;
          if (written === total) {
            writtenBeforePart += partLen;
          }
          const pct = Math.min(
            100,
            Math.floor(((written === total ? writtenBeforePart : writtenBeforePart + partWritten) / Math.max(1, totalBytes)) * 100)
          );
          setFlashProgress(pct);
          setFlashStatus(`Writing firmware: ${pct}%`);
        }
      });

      setFlashStatus("Resetting device...");
      await transport.setRTS(true);
      await new Promise((resolve) => setTimeout(resolve, 100));
      await esploader.after("hard_reset");

      setFlashProgress(100);
      setFlashStatus(
        eraseNvs
          ? "Flash complete (full erase)! Device rebooted — provision Wi-Fi & Studio token in Step 2."
          : "Flash complete! Existing Wi-Fi & NVS provisioning preserved; device rebooted."
      );
      appendLog("Flash complete. Serial port released.");
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      setFlashError(msg);
      setFlashStatus(null);
      setFlashProgress(null);
      appendLog(`Flash error: ${msg}`);
    } finally {
      if (transport) {
        try {
          await transport.disconnect();
        } catch {
          // ignore disconnect errors if port never opened
        }
      }
      if (port.readable || port.writable) {
        try {
          await port.close();
        } catch {
          // ignore if already closed
        }
      }
      setFlashing(false);
    }
  };

  const handleSerialProvision = async () => {
    const nav = navigator as NavigatorWithSerial;
    if (!nav.serial) {
      appendLog("Web Serial API unavailable (requires Chrome/Edge over HTTPS or localhost).");
      return;
    }
    if (!ssid.trim()) {
      appendLog("Error: Wi-Fi SSID is required.");
      return;
    }

    setBusy(true);
    let port: SerialPortLike | null = null;
    try {
      port = await nav.serial.requestPort();
      await port.open({ baudRate: 115200 });
      appendLog("Opened USB serial port at 115200 baud.");

      if (port.writable) {
        const writer = port.writable.getWriter();
        const encoded = new TextEncoder().encode(`${JSON.stringify(provisionPayload)}\n`);
        await writer.write(encoded);
        writer.releaseLock();
        appendLog(`TX -> ${JSON.stringify({ ...provisionPayload, pass: "***" })}`);
      }

      let provisionedMac: string | null = null;
      let replyOk = false;

      if (port.readable) {
        const reader = port.readable.getReader();
        const decoder = new TextDecoder();
        let rxBuffer = "";
        const timeout = setTimeout(() => {
          void reader.cancel();
        }, 2500);
        try {
          while (true) {
            const { value, done } = await reader.read();
            if (done || !value) break;
            rxBuffer += decoder.decode(value, { stream: true });
            const lines = rxBuffer.split(/\r?\n/);
            rxBuffer = lines.pop() ?? "";
            let foundTerminalReply = false;
            for (const rawLine of lines) {
              const trimmed = rawLine.trim();
              if (!trimmed) continue;
              appendLog(`RX <- ${trimmed}`);
              if (trimmed.startsWith("{")) {
                try {
                  const parsed = JSON.parse(trimmed) as {
                    status?: string;
                    saved?: boolean;
                    mac?: string;
                  };
                  if (parsed.status === "ok" && parsed.saved) {
                    replyOk = true;
                    if (typeof parsed.mac === "string" && parsed.mac.trim()) {
                      provisionedMac = parsed.mac.trim();
                    }
                    foundTerminalReply = true;
                  } else if (parsed.status === "error") {
                    foundTerminalReply = true;
                  }
                } catch {
                  // ignore non-JSON log line
                }
              }
            }
            if (foundTerminalReply) {
              void reader.cancel();
              break;
            }
          }
        } finally {
          clearTimeout(timeout);
          reader.releaseLock();
        }
      }

      if (replyOk && provisionedMac) {
        try {
          const registered = await createDevice({
            mac: provisionedMac,
            name: name.trim() || undefined,
            board,
            ws_token: wsToken
          });
          appendLog(
            `Auto-registered ${registered.name} (${registered.mac}) in OpenButton Studio.`
          );
          onProvisioned?.(registered);
        } catch (regErr) {
          appendLog(
            `Saved on device (${provisionedMac}), but auto-registration failed: ${
              regErr instanceof Error ? regErr.message : String(regErr)
            }`
          );
        }
      } else if (replyOk) {
        appendLog(
          "Saved on device. Wait for it to connect on Wi-Fi, then click Adopt in Studio."
        );
      }
    } catch (err) {
      appendLog(`Serial error: ${err instanceof Error ? err.message : String(err)}`);
    } finally {
      if (port) {
        try {
          await port.close();
        } catch {
          // ignore close error
        }
      }
      setBusy(false);
    }
  };

  return (
    <div className="grid gap-6 lg:grid-cols-2">
      {/* Step 1: ESP Web Tools Flasher */}
      <div className="flex flex-col gap-4 rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <div className="flex items-center gap-2">
          <Usb className="h-5 w-5 text-sky-400" />
          <div>
            <h2 className="text-sm font-semibold text-white">
              1. USB Firmware Flasher (ESP Web Tools)
            </h2>
            <p className="text-xs text-slate-400">
              Select the exact hardware revision. Updates flash bootloader, partition table, and app
              without erasing NVS.
            </p>
          </div>
        </div>

        <div className="flex flex-col gap-2">
          <label className="text-xs font-medium text-slate-300">Hardware Revision</label>
          <div className="grid grid-cols-2 gap-2">
            <button
              type="button"
              disabled={flashing}
              onClick={() => setBoard("v2")}
              className={`rounded-lg border p-3 text-left transition ${
                board === "v2"
                  ? "border-sky-400 bg-sky-500/15 text-white"
                  : "border-slate-700 bg-slate-950/70 text-slate-300"
              }`}
            >
              <div className="text-xs font-semibold">OpenButton V2</div>
              <div className="font-mono text-[10px] text-slate-400">
                Octal PSRAM · DC=GPIO7
              </div>
            </button>
            <button
              type="button"
              disabled={flashing}
              onClick={() => setBoard("v1")}
              className={`rounded-lg border p-3 text-left transition ${
                board === "v1"
                  ? "border-sky-400 bg-sky-500/15 text-white"
                  : "border-slate-700 bg-slate-950/70 text-slate-300"
              }`}
            >
              <div className="text-xs font-semibold">OpenButton V1</div>
              <div className="font-mono text-[10px] text-slate-400">
                No PSRAM · DC=GPIO37
              </div>
            </button>
          </div>
        </div>

        <label className="flex cursor-pointer items-center gap-2 rounded-lg border border-slate-800 bg-slate-950/50 px-3 py-2 text-xs text-slate-300">
          <input
            type="checkbox"
            checked={eraseNvs}
            disabled={flashing}
            onChange={(e) => setEraseNvs(e.target.checked)}
            className="h-3.5 w-3.5 accent-rose-500"
          />
          <span>
            Erase NVS &amp; Wi-Fi settings (factory reset — leave unchecked to preserve provisioning)
          </span>
        </label>

        <div className="flex items-center justify-between gap-3 rounded-lg border border-slate-800 bg-slate-950/70 p-3">
          <div className="min-w-0 text-xs">
            <div className="truncate font-mono text-slate-200">{manifestUrl}</div>
            <div className="text-[11px] text-slate-500">
              {eraseNvs
                ? "Full flash erase + bootloader, partition table, ota_0"
                : "Flashes 0x0, 0x8000, 0xf000, 0x20000 (keeps NVS at 0x9000)"}
            </div>
          </div>
          {webSerialSupported ? (
            <button
              type="button"
              disabled={flashing || busy}
              onClick={() => void handleUsbFlash()}
              className="shrink-0 rounded-lg bg-sky-600 px-3.5 py-2 text-xs font-semibold text-white hover:bg-sky-500 disabled:opacity-50"
            >
              {flashing ? "Flashing..." : "Flash via USB"}
            </button>
          ) : (
            <span className="shrink-0 text-xs text-amber-400">
              Use Chrome or Edge over HTTPS / localhost
            </span>
          )}
        </div>

        {(flashStatus || flashError || flashProgress !== null) && (
          <div
            className={`flex flex-col gap-2 rounded-lg border p-3 text-xs ${
              flashError
                ? "border-rose-500/40 bg-rose-500/10 text-rose-200"
                : flashProgress === 100
                  ? "border-emerald-500/40 bg-emerald-500/10 text-emerald-200"
                  : "border-sky-500/40 bg-sky-500/10 text-sky-200"
            }`}
          >
            <div className="flex items-center gap-2 font-medium">
              {flashError ? (
                <AlertCircle className="h-4 w-4 shrink-0 text-rose-400" />
              ) : flashProgress === 100 ? (
                <CheckCircle2 className="h-4 w-4 shrink-0 text-emerald-400" />
              ) : (
                <Usb className="h-4 w-4 shrink-0 text-sky-400" />
              )}
              <span>{flashError ?? flashStatus}</span>
            </div>
            {flashProgress !== null && !flashError && (
              <div className="h-2 w-full overflow-hidden rounded-full bg-slate-900">
                <div
                  className={`h-full transition-all duration-150 ${
                    flashProgress === 100 ? "bg-emerald-500" : "bg-sky-500"
                  }`}
                  style={{ width: `${Math.max(0, Math.min(100, flashProgress))}%` }}
                />
              </div>
            )}
          </div>
        )}

        {/* Wi-Fi OTA Update */}
        {device && (
          <div className="mt-1 flex flex-col gap-2 border-t border-slate-800 pt-4">
            <div className="flex items-center justify-between gap-3">
              <div className="flex items-center gap-2">
                <Wifi className="h-4 w-4 text-emerald-400" />
                <div>
                  <div className="text-xs font-semibold text-white">
                    Wi-Fi OTA Firmware Update
                  </div>
                  <div className="font-mono text-[10px] text-slate-400">
                    {device.name} ({device.board.toUpperCase()}) · {device.board}-openbutton.bin ·{" "}
                    {isOnline ? "Online" : "Offline"}
                  </div>
                </div>
              </div>
              <button
                type="button"
                disabled={!isOnline || otaBusy || flashing}
                onClick={() => void handleOtaPush()}
                className="shrink-0 rounded-lg bg-emerald-600 px-3.5 py-2 text-xs font-semibold text-white hover:bg-emerald-500 disabled:cursor-not-allowed disabled:opacity-50"
              >
                {otaBusy ? "Sending OTA..." : "Push OTA Update"}
              </button>
            </div>
            {(otaStatus || otaError) && (
              <div
                className={`rounded-lg border p-2.5 text-xs ${
                  otaError
                    ? "border-rose-500/40 bg-rose-500/10 text-rose-200"
                    : "border-emerald-500/40 bg-emerald-500/10 text-emerald-200"
                }`}
              >
                {otaError ?? otaStatus}
              </div>
            )}
          </div>
        )}
      </div>

      {/* Step 2: 115200 Baud JSON Provisioner */}
      <div className="flex flex-col gap-3 rounded-xl border border-slate-800 bg-slate-900/70 p-5">
        <div>
          <h2 className="text-sm font-semibold text-white">
            2. Web Serial NVS Provisioning (115200 baud)
          </h2>
          <p className="text-xs text-slate-400">
            Writes Wi-Fi credentials, LAN WebSocket URL, and shared ws_token to NVS flash.
          </p>
        </div>

        <div className="grid grid-cols-2 gap-3">
          <div>
            <label className="block text-[11px] text-slate-400">Wi-Fi SSID</label>
            <input
              type="text"
              value={ssid}
              onChange={(e) => setSsid(e.target.value)}
              placeholder="HomeWiFi"
              className="mt-1 w-full rounded border border-slate-700 bg-slate-950 px-2.5 py-1.5 text-xs text-white"
            />
          </div>
          <div>
            <label className="block text-[11px] text-slate-400">Wi-Fi Password</label>
            <input
              type="password"
              value={pass}
              onChange={(e) => setPass(e.target.value)}
              placeholder="••••••••"
              className="mt-1 w-full rounded border border-slate-700 bg-slate-950 px-2.5 py-1.5 text-xs text-white"
            />
          </div>
          <div>
            <label className="block text-[11px] text-slate-400">Device Name</label>
            <input
              type="text"
              value={name}
              onChange={(e) => setName(e.target.value)}
              placeholder="Living Room"
              className="mt-1 w-full rounded border border-slate-700 bg-slate-950 px-2.5 py-1.5 text-xs text-white"
            />
          </div>
          <div>
            <label className="block text-[11px] text-slate-400">
              WebSocket URL{" "}
              {detectedLanIp ? (
                <span className="text-[10px] text-emerald-400">(auto-detected HA LAN IP)</span>
              ) : null}
            </label>
            <input
              type="text"
              value={wsUrl}
              onChange={(e) => {
                setWsUrlTouched(true);
                setWsUrl(e.target.value);
              }}
              className="mt-1 w-full rounded border border-slate-700 bg-slate-950 px-2.5 py-1.5 font-mono text-xs text-white"
            />
          </div>
        </div>

        <div>
          <div className="flex items-center justify-between">
            <label className="text-[11px] text-slate-400">Shared ws_token (32 chars)</label>
            <button
              type="button"
              onClick={() => setWsToken(randomToken32())}
              className="flex items-center gap-1 text-[10px] text-sky-400 hover:text-sky-300"
            >
              <RefreshCw className="h-3 w-3" />
              Regenerate
            </button>
          </div>
          <input
            type="text"
            value={wsToken}
            onChange={(e) => setWsToken(e.target.value)}
            className="mt-1 w-full rounded border border-slate-700 bg-slate-950 px-2.5 py-1.5 font-mono text-xs text-white"
          />
        </div>

        <pre className="overflow-x-auto rounded-lg border border-slate-800 bg-slate-950 p-2.5 font-mono text-[10px] text-emerald-300">
          {JSON.stringify({ ...provisionPayload, pass: pass ? "***" : "" })}
        </pre>

        <div className="flex items-center justify-between gap-3">
          <button
            type="button"
            disabled={busy}
            onClick={() => void handleSerialProvision()}
            className="flex items-center gap-1.5 rounded-lg bg-emerald-600 px-3.5 py-2 text-xs font-semibold text-white hover:bg-emerald-500 disabled:opacity-50"
          >
            <Send className="h-3.5 w-3.5" />
            Send Provision (115200 baud)
          </button>
        </div>

        <div className="max-h-28 overflow-y-auto rounded-lg border border-slate-800 bg-slate-950 p-2 font-mono text-[10px] text-slate-400">
          {logs.map((line, i) => (
            <div key={i}>{line}</div>
          ))}
        </div>
      </div>
    </div>
  );
};
