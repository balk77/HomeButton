import React, { useState } from "react";
import { AlertTriangle, Check, Cpu, Layers, Pencil, Plus, Trash2, X } from "lucide-react";
import type { BoardVariant, DeviceRecord, PageConfig } from "../types/homebutton";
import { estimatePageSramUsage } from "../utils/sramBudget";

interface LayerSwitcherProps {
  device: DeviceRecord;
  activeLayer: "global" | string;
  activePage: PageConfig | null;
  onSelectLayer: (layerId: "global" | string) => void;
  onAddPage: () => void;
  onRenamePage: (pageId: string, name: string) => void;
  onDeletePage: (pageId: string) => void;
  onChangeBoard: (board: BoardVariant) => void;
  onChangeBarCount: (barCount: number) => void;
}

export const LayerSwitcher: React.FC<LayerSwitcherProps> = ({
  device,
  activeLayer,
  activePage,
  onSelectLayer,
  onAddPage,
  onRenamePage,
  onDeletePage,
  onChangeBoard,
  onChangeBarCount
}) => {
  const [editingPageId, setEditingPageId] = useState<string | null>(null);
  const [draftName, setDraftName] = useState("");
  const isV1 = device.board === "v1" || device.psram_free === 0;
  const sram = estimatePageSramUsage(device, activePage);

  const barColor =
    sram.level === "danger"
      ? "bg-rose-500"
      : sram.level === "warn"
        ? "bg-amber-400"
        : "bg-emerald-400";

  return (
    <div className="flex flex-col gap-3 rounded-xl border border-slate-800 bg-slate-900/70 p-4">
      <div className="flex flex-wrap items-center justify-between gap-3">
        {/* Global vs Pages Tabs */}
        <div className="flex flex-wrap items-center gap-1.5">
          <span className="mr-1 flex items-center gap-1 text-xs font-medium text-slate-400">
            <Layers className="h-3.5 w-3.5" />
            Layer:
          </span>
          <button
            type="button"
            onClick={() => onSelectLayer("global")}
            className={`rounded-lg border px-3 py-1.5 text-xs font-medium transition ${
              activeLayer === "global"
                ? "border-sky-400 bg-sky-500/20 text-sky-200"
                : "border-slate-700 bg-slate-800/70 text-slate-300 hover:border-slate-600"
            }`}
          >
            Global (lv_layer_top)
          </button>

          {device.pages.map((page) =>
            editingPageId === page.id ? (
              <form
                key={page.id}
                onSubmit={(e) => {
                  e.preventDefault();
                  if (draftName.trim()) {
                    onRenamePage(page.id, draftName);
                  }
                  setEditingPageId(null);
                }}
                className="flex items-center rounded-lg border border-sky-400 bg-slate-950 px-1.5 py-0.5"
              >
                <input
                  type="text"
                  autoFocus
                  value={draftName}
                  onChange={(e) => setDraftName(e.target.value)}
                  aria-label={`Rename ${page.name}`}
                  className="w-24 bg-transparent px-1 py-0.5 text-xs text-white focus:outline-none"
                />
                <button
                  type="submit"
                  title="Save page name"
                  className="p-0.5 text-emerald-400 hover:text-emerald-300"
                >
                  <Check className="h-3.5 w-3.5" />
                </button>
                <button
                  type="button"
                  title="Cancel"
                  onClick={() => setEditingPageId(null)}
                  className="p-0.5 text-slate-400 hover:text-white"
                >
                  <X className="h-3.5 w-3.5" />
                </button>
              </form>
            ) : (
              <div key={page.id} className="flex items-center">
                <button
                  type="button"
                  onClick={() => onSelectLayer(page.id)}
                  className={`rounded-l-lg border px-3 py-1.5 text-xs font-medium transition ${
                    activeLayer === page.id
                      ? "border-sky-400 bg-sky-500/20 text-sky-200"
                      : "border-slate-700 bg-slate-800/70 text-slate-300 hover:border-slate-600"
                  }`}
                >
                  {page.name}
                </button>
                <button
                  type="button"
                  onClick={() => {
                    setEditingPageId(page.id);
                    setDraftName(page.name);
                  }}
                  title={`Rename ${page.name}`}
                  aria-label={`Rename ${page.name}`}
                  className={`border border-l-0 border-slate-700 bg-slate-800/70 px-1.5 py-1.5 text-slate-400 hover:text-sky-300 ${
                    device.pages.length <= 1 ? "rounded-r-lg" : ""
                  }`}
                >
                  <Pencil className="h-3.5 w-3.5" />
                </button>
                {device.pages.length > 1 && (
                  <button
                    type="button"
                    onClick={() => onDeletePage(page.id)}
                    title={`Delete ${page.name}`}
                    className="rounded-r-lg border border-l-0 border-slate-700 bg-slate-800/70 px-1.5 py-1.5 text-slate-400 hover:text-rose-400"
                  >
                    <Trash2 className="h-3.5 w-3.5" />
                  </button>
                )}
              </div>
            )
          )}

          <button
            type="button"
            onClick={onAddPage}
            className="flex items-center gap-1 rounded-lg border border-dashed border-slate-700 px-2.5 py-1.5 text-xs text-slate-300 hover:border-sky-400 hover:text-sky-300"
          >
            <Plus className="h-3.5 w-3.5" />
            Add Page
          </button>
        </div>

        {/* Hardware Variant & Bar Count Controls */}
        <div className="flex items-center gap-3 text-xs">
          <div className="flex items-center gap-1.5">
            <Cpu className="h-3.5 w-3.5 text-slate-400" />
            <span className="text-slate-400">Board:</span>
            <select
              aria-label="Board Revision"
              value={device.board}
              onChange={(e) => onChangeBoard(e.target.value as BoardVariant)}
              className="rounded-md border border-slate-700 bg-slate-800 px-2 py-1 text-slate-200"
            >
              <option value="v2">V2 (8MB PSRAM, GPIO7)</option>
              <option value="v1">V1 (No PSRAM, GPIO37)</option>
            </select>
          </div>

          <div className="flex items-center gap-1.5">
            <span className="text-slate-400">Bars:</span>
            {[1, 2, 3].map((cnt) => (
              <button
                key={cnt}
                type="button"
                onClick={() => onChangeBarCount(cnt)}
                className={`rounded border px-2 py-0.5 font-mono transition ${
                  device.bar_count === cnt
                    ? "border-sky-400 bg-sky-500/20 text-sky-200"
                    : "border-slate-700 bg-slate-800 text-slate-400"
                }`}
              >
                {cnt}
              </button>
            ))}
          </div>
        </div>
      </div>

      {/* Per-Page V1 SRAM Budget Meter (shown when V1 / psram_free === 0) */}
      {isV1 && (
        <div
          data-testid="v1-sram-meter"
          className="flex flex-col gap-1.5 rounded-lg border border-slate-800 bg-slate-950/70 p-3"
        >
          <div className="flex items-center justify-between text-xs">
            <span className="flex items-center gap-1.5 font-medium text-slate-200">
              {sram.level !== "ok" && <AlertTriangle className="h-3.5 w-3.5 text-amber-400" />}
              V1 Per-Page SRAM Budget (No PSRAM)
            </span>
            <span className="font-mono text-slate-300">
              {(sram.totalBytes / 1024).toFixed(1)} KB / 80.0 KB ({sram.percent}%)
            </span>
          </div>
          <div className="h-2 w-full overflow-hidden rounded-full bg-slate-800">
            <div
              className={`h-full transition-all ${barColor}`}
              style={{ width: `${sram.percent}%` }}
            />
          </div>
          <div className="flex flex-wrap gap-4 font-mono text-[10px] text-slate-400">
            <span>Icons ({sram.uniqueIcons.length}): {(sram.iconsBytes / 1024).toFixed(1)} KB</span>
            <span>Canvas Buffers: {(sram.canvasBytes / 1024).toFixed(1)} KB</span>
            <span>LVGL Objects: {(sram.widgetsBytes / 1024).toFixed(1)} KB</span>
          </div>
        </div>
      )}
    </div>
  );
};
