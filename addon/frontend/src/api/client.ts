import type {
  BoardVariant,
  DeviceRecord,
  HAEntity,
  LayerConfig,
  PageConfig,
  PendingDeviceRecord,
  RuntimeSettingsPublic,
  RuntimeSettingsUpdate
} from "../types/homebutton";

async function requestJson<T>(url: string, init?: RequestInit): Promise<T> {
  const resp = await fetch(url, {
    ...init,
    headers: {
      "Content-Type": "application/json",
      ...(init?.headers ?? {})
    }
  });
  if (!resp.ok) {
    let detail = `${resp.status} ${resp.statusText}`;
    try {
      const body = (await resp.json()) as { detail?: string };
      if (body.detail) detail = body.detail;
    } catch {
      // ignore non-json error body
    }
    throw new Error(detail);
  }
  return (await resp.json()) as T;
}

export async function getHealth(): Promise<{
  status: string;
  supervisor_connected: boolean;
  mqtt_connected?: boolean;
  connected_devices: string[];
}> {
  return requestJson("./api/health");
}

export async function listDevices(): Promise<DeviceRecord[]> {
  const data = await requestJson<{ devices: DeviceRecord[] }>("./api/devices");
  return data.devices;
}

export async function createDevice(payload: {
  mac: string;
  name?: string;
  board?: "v1" | "v2";
  bar_count?: number;
  ws_token?: string;
}): Promise<DeviceRecord> {
  const data = await requestJson<{ device: DeviceRecord }>("./api/devices", {
    method: "POST",
    body: JSON.stringify(payload)
  });
  return data.device;
}

export async function listPendingDevices(): Promise<PendingDeviceRecord[]> {
  const data = await requestJson<{ pending: PendingDeviceRecord[] }>("./api/devices/pending");
  return data.pending;
}

export async function adoptPendingDevice(payload: {
  mac: string;
  name?: string;
  board?: BoardVariant;
  bar_count?: number;
}): Promise<DeviceRecord> {
  const data = await requestJson<{ device: DeviceRecord }>("./api/devices/adopt", {
    method: "POST",
    body: JSON.stringify(payload)
  });
  return data.device;
}

export async function dismissPendingDevice(mac: string): Promise<void> {
  await requestJson<{ status: string }>(`./api/devices/pending/${encodeURIComponent(mac)}`, {
    method: "DELETE"
  });
}

export async function renameDevice(mac: string, name: string): Promise<DeviceRecord> {
  const data = await requestJson<{ device: DeviceRecord }>(
    `./api/devices/${encodeURIComponent(mac)}`,
    {
      method: "PATCH",
      body: JSON.stringify({ name })
    }
  );
  return data.device;
}

export async function deleteDevice(mac: string): Promise<void> {
  await requestJson<{ deleted: boolean }>(`./api/devices/${encodeURIComponent(mac)}`, {
    method: "DELETE"
  });
}

export async function updateDeviceConfig(
  mac: string,
  payload: {
    name?: string;
    global?: LayerConfig;
    pages?: PageConfig[];
  }
): Promise<DeviceRecord> {
  const data = await requestJson<{ device: DeviceRecord }>(
    `./api/devices/${encodeURIComponent(mac)}/config`,
    {
      method: "PUT",
      body: JSON.stringify(payload)
    }
  );
  return data.device;
}

export async function listEntities(entityIds?: string[]): Promise<HAEntity[]> {
  const url =
    entityIds && entityIds.length > 0
      ? `./api/entities?ids=${encodeURIComponent(entityIds.join(","))}`
      : "./api/entities";
  const data = await requestJson<{ entities: HAEntity[] }>(url);
  return data.entities;
}

export async function getSchema(): Promise<Record<string, unknown>> {
  return requestJson("./api/schema");
}

export async function uploadIconSvg(
  assetId: string,
  svg: string,
  width = 48,
  height = 48,
  format: "A8" | "RGB565" | "RGB565A8" = "A8",
  tintColor?: string
): Promise<{ asset_id: string; bytes: number; format: string }> {
  return requestJson(`./api/icons/${encodeURIComponent(assetId)}`, {
    method: "POST",
    body: JSON.stringify({
      svg,
      width,
      height,
      format,
      tint_color: tintColor ?? null
    })
  });
}

export async function previewScript(
  script: string,
  timeoutMs = 500
): Promise<Record<string, unknown>> {
  const data = await requestJson<{ result: Record<string, unknown> }>("./api/scripts/preview", {
    method: "POST",
    body: JSON.stringify({ script, timeout_ms: timeoutMs })
  });
  return data.result;
}

export async function previewTemplates(
  templates: string[]
): Promise<{ results: Record<string, string>; errors: Record<string, string> }> {
  if (templates.length === 0) {
    return { results: {}, errors: {} };
  }
  return requestJson<{ results: Record<string, string>; errors: Record<string, string> }>(
    "./api/templates/preview",
    {
      method: "POST",
      body: JSON.stringify({ templates })
    }
  );
}

export async function getSettings(): Promise<RuntimeSettingsPublic> {
  return requestJson<RuntimeSettingsPublic>("./api/settings");
}

export async function updateSettings(
  payload: RuntimeSettingsUpdate
): Promise<RuntimeSettingsPublic> {
  return requestJson<RuntimeSettingsPublic>("./api/settings", {
    method: "PUT",
    body: JSON.stringify(payload)
  });
}

export async function triggerBundledOta(mac: string): Promise<{
  dispatched: boolean;
  board: string;
  filename: string;
  url: string;
  sha256: string;
}> {
  return requestJson(`./api/devices/${encodeURIComponent(mac)}/ota/bundled`, {
    method: "POST"
  });
}

export async function exportStudioBackup(includeTokens = true): Promise<Record<string, unknown>> {
  const qs = includeTokens ? "true" : "false";
  return requestJson<Record<string, unknown>>(`./api/backup/export?include_tokens=${qs}`);
}

export async function importStudioBackup(payload: unknown): Promise<{
  imported: string[];
  count: number;
  devices: DeviceRecord[];
}> {
  return requestJson(`./api/backup/import`, {
    method: "POST",
    body: JSON.stringify(payload)
  });
}
