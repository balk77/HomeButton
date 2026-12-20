import React, { useState } from "react";
import { uploadIconSvg } from "../api/client";
import { MDI_ICONS, buildMdiSvg, type MdiIconDef } from "../data/mdiIcons";

interface MdiIconPickerProps {
  value?: string;
  color?: string;
  targetSize?: number;
  onSelect: (assetId: string) => void;
}

export const MdiIconPicker: React.FC<MdiIconPickerProps> = ({
  value,
  color = "#38BDF8",
  targetSize,
  onSelect
}) => {
  const [query, setQuery] = useState("");
  const [status, setStatus] = useState<string | null>(null);

  const filtered = MDI_ICONS.filter(
    (icon) =>
      icon.id.toLowerCase().includes(query.toLowerCase()) ||
      icon.label.toLowerCase().includes(query.toLowerCase())
  );

  const handlePick = async (icon: MdiIconDef) => {
    const sz = targetSize ?? icon.size;
    const stem = icon.id.replace(/_\d+$/, "");
    const assetId = targetSize ? `${stem}_${sz}` : icon.id;
    onSelect(assetId);
    setStatus(`Rasterizing ${assetId}...`);
    try {
      const svg = buildMdiSvg({ ...icon, size: sz }, "#FFFFFF");
      const res = await uploadIconSvg(assetId, svg, sz, sz, "A8");
      setStatus(`Cached ${res.asset_id} (${res.bytes}B OBIC)`);
    } catch {
      // Backend might be offline during static preview; local selection still succeeds.
      setStatus(`Selected ${assetId}`);
    }
  };

  return (
    <div className="flex flex-col gap-2 rounded-lg border border-slate-800 bg-slate-950/70 p-2.5">
      <div className="flex items-center justify-between">
        <span className="text-[11px] font-medium text-slate-300">MDI Icon Picker</span>
        {status && <span className="font-mono text-[10px] text-sky-400">{status}</span>}
      </div>
      <input
        type="text"
        value={query}
        onChange={(e) => setQuery(e.target.value)}
        placeholder="Search icons (solar, battery, light...)"
        className="rounded border border-slate-700 bg-slate-900 px-2 py-1 text-xs text-slate-100 placeholder-slate-500"
      />
      <div className="grid max-h-36 grid-cols-4 gap-1.5 overflow-y-auto pr-1">
        {filtered.map((icon) => {
          const active =
            value === icon.id ||
            (value !== undefined && value.replace(/_\d+$/, "") === icon.id.replace(/_\d+$/, ""));
          return (
            <button
              key={icon.id}
              type="button"
              onClick={() => void handlePick(icon)}
              title={`${icon.label} (${icon.id})`}
              className={`flex flex-col items-center gap-1 rounded border p-1.5 text-center transition ${
                active
                  ? "border-sky-400 bg-sky-500/20 text-sky-200"
                  : "border-slate-800 bg-slate-900/70 text-slate-300 hover:border-slate-600"
              }`}
            >
              <svg viewBox="0 0 24 24" className="h-5 w-5" style={{ color }}>
                <path fill="currentColor" d={icon.path} />
              </svg>
              <span className="w-full truncate text-[9px]">{icon.label}</span>
            </button>
          );
        })}
      </div>
    </div>
  );
};
