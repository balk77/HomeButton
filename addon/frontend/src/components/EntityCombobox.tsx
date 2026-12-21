import React, { useEffect, useMemo, useRef, useState } from "react";
import { ChevronDown, Search, X } from "lucide-react";
import type { HAEntity } from "../types/homebutton";

interface EntityComboboxProps {
  value: string;
  entities: HAEntity[];
  onChange: (nextEntityId: string) => void;
  placeholder?: string;
  ariaLabel?: string;
  emptyOptionLabel?: string;
  compact?: boolean;
}

const MAX_VISIBLE_OPTIONS = 80;

export const EntityCombobox: React.FC<EntityComboboxProps> = ({
  value,
  entities,
  onChange,
  placeholder = "Search or type entity_id...",
  ariaLabel = "Select HA Entity",
  emptyOptionLabel,
  compact = false
}) => {
  const containerRef = useRef<HTMLDivElement | null>(null);
  const inputRef = useRef<HTMLInputElement | null>(null);
  const selectOnMouseUpRef = useRef(false);
  const [open, setOpen] = useState(false);
  const [query, setQuery] = useState(value);
  const [activeIndex, setActiveIndex] = useState(0);

  useEffect(() => {
    if (!open) {
      setQuery(value);
    }
  }, [value, open]);

  useEffect(() => {
    if (!open) return;
    const handleOutside = (ev: MouseEvent) => {
      if (containerRef.current && !containerRef.current.contains(ev.target as Node)) {
        setOpen(false);
        const trimmed = query.trim();
        if (trimmed !== value) {
          onChange(trimmed);
        }
      }
    };
    document.addEventListener("mousedown", handleOutside);
    return () => document.removeEventListener("mousedown", handleOutside);
  }, [open, query, value, onChange]);

  const sortedEntities = useMemo(
    () =>
      [...entities].sort((a, b) => a.entity_id.localeCompare(b.entity_id)),
    [entities]
  );

  // If the input still matches the currently selected entity_id on initial focus,
  // show the full browsable list until the user types a filter query.
  const isUneditedSelection =
    open && query === value && value !== "" && sortedEntities.some((e) => e.entity_id === value);

  const filtered = useMemo(() => {
    const clean = isUneditedSelection ? "" : query.trim().toLowerCase();
    if (!clean) {
      return sortedEntities;
    }
    const tokens = clean.split(/\s+/).filter(Boolean);
    const matches: Array<{ entity: HAEntity; rank: number }> = [];
    for (const ent of sortedEntities) {
      const eid = ent.entity_id.toLowerCase();
      const friendly =
        typeof ent.attributes?.friendly_name === "string"
          ? ent.attributes.friendly_name.toLowerCase()
          : "";
      const haystack = `${eid} ${friendly}`;
      if (tokens.every((tok) => haystack.includes(tok))) {
        let rank = 2;
        if (eid.startsWith(clean)) rank = 0;
        else if (eid.includes(clean)) rank = 1;
        matches.push({ entity: ent, rank });
      }
    }
    matches.sort((a, b) => a.rank - b.rank || a.entity.entity_id.localeCompare(b.entity.entity_id));
    return matches.map((m) => m.entity);
  }, [isUneditedSelection, query, sortedEntities]);

  const visible = filtered.slice(0, MAX_VISIBLE_OPTIONS);
  const overflowCount = Math.max(0, filtered.length - visible.length);

  useEffect(() => {
    if (!open) return;
    if (isUneditedSelection) {
      const idx = visible.findIndex((e) => e.entity_id === value);
      setActiveIndex(idx >= 0 ? idx : 0);
    } else {
      setActiveIndex(0);
    }
  }, [open, query, isUneditedSelection, value, visible.length]);

  const selectEntity = (entityId: string) => {
    setQuery(entityId);
    onChange(entityId);
    setOpen(false);
  };

  const handleKeyDown = (e: React.KeyboardEvent<HTMLInputElement>) => {
    if (!open && (e.key === "ArrowDown" || e.key === "ArrowUp")) {
      setOpen(true);
      return;
    }
    if (e.key === "ArrowDown") {
      e.preventDefault();
      if (visible.length > 0) {
        setActiveIndex((prev) => Math.min(visible.length - 1, prev + 1));
      }
    } else if (e.key === "ArrowUp") {
      e.preventDefault();
      if (visible.length > 0) {
        setActiveIndex((prev) => Math.max(0, prev - 1));
      }
    } else if (e.key === "Enter") {
      if (open && visible[activeIndex]) {
        e.preventDefault();
        selectEntity(visible[activeIndex].entity_id);
      } else {
        setOpen(false);
        onChange(query.trim());
      }
    } else if (e.key === "Escape") {
      setOpen(false);
      setQuery(value);
      inputRef.current?.blur();
    }
  };

  return (
    <div ref={containerRef} className="relative w-full">
      <div className="relative flex items-center">
        <Search className="pointer-events-none absolute left-2 h-3 w-3 text-slate-500" />
        <input
          ref={inputRef}
          type="text"
          role="combobox"
          aria-expanded={open}
          aria-autocomplete="list"
          aria-label={ariaLabel}
          value={open ? query : value}
          onFocus={(e) => {
            setQuery(value);
            setOpen(true);
            if (value) {
              selectOnMouseUpRef.current = true;
              e.currentTarget.select();
            }
          }}
          onMouseUp={(e) => {
            if (selectOnMouseUpRef.current) {
              selectOnMouseUpRef.current = false;
              e.preventDefault();
            }
          }}
          onChange={(e) => {
            selectOnMouseUpRef.current = false;
            const next = e.target.value;
            setQuery(next);
            setOpen(true);
            onChange(next);
          }}
          onKeyDown={handleKeyDown}
          placeholder={placeholder}
          spellCheck={false}
          className={`w-full rounded border border-slate-700 bg-slate-900 font-mono text-white placeholder-slate-500 focus:border-sky-500 focus:outline-none ${
            compact ? "py-1 pl-6 pr-11 text-[10px]" : "py-1.5 pl-6 pr-12 text-[11px]"
          }`}
        />
        <div className="absolute right-1.5 flex items-center gap-0.5">
          {(open ? query : value) && (
            <button
              type="button"
              aria-label="Clear entity"
              onMouseDown={(e) => {
                e.preventDefault();
                setQuery("");
                onChange("");
                setOpen(true);
                inputRef.current?.focus();
              }}
              className="rounded p-0.5 text-slate-400 hover:text-white"
            >
              <X className="h-3 w-3" />
            </button>
          )}
          <button
            type="button"
            aria-label="Toggle entity list"
            onMouseDown={(e) => {
              e.preventDefault();
              if (open) {
                setOpen(false);
              } else {
                setQuery(value);
                setOpen(true);
                inputRef.current?.focus();
              }
            }}
            className="rounded p-0.5 text-slate-400 hover:text-white"
          >
            <ChevronDown className={`h-3.5 w-3.5 transition ${open ? "rotate-180" : ""}`} />
          </button>
        </div>
      </div>

      {open && (
        <div className="absolute left-0 right-0 z-50 mt-1 max-h-60 overflow-y-auto rounded-lg border border-slate-700 bg-slate-900 py-1 shadow-xl">
          {emptyOptionLabel && (
            <button
              type="button"
              onMouseDown={(e) => {
                e.preventDefault();
                selectEntity("");
              }}
              className={`flex w-full items-center justify-between px-2.5 py-1.5 text-left text-[11px] hover:bg-slate-800 ${
                value === "" ? "bg-sky-500/15 text-sky-300" : "text-slate-400"
              }`}
            >
              <span>{emptyOptionLabel}</span>
            </button>
          )}

          {visible.length === 0 ? (
            <div className="px-2.5 py-2 text-[11px] text-slate-400">
              No matching entities{query.trim() ? ` for "${query.trim()}"` : ""}.
            </div>
          ) : (
            visible.map((ent, idx) => {
              const friendly =
                typeof ent.attributes?.friendly_name === "string"
                  ? ent.attributes.friendly_name
                  : "";
              const isSelected = ent.entity_id === value;
              const isActive = idx === activeIndex;
              return (
                <button
                  key={ent.entity_id}
                  type="button"
                  onMouseDown={(e) => {
                    e.preventDefault();
                    selectEntity(ent.entity_id);
                  }}
                  onMouseEnter={() => setActiveIndex(idx)}
                  className={`flex w-full items-center justify-between gap-2 px-2.5 py-1.5 text-left transition ${
                    isActive
                      ? "bg-sky-600/25 text-white"
                      : isSelected
                        ? "bg-slate-800/80 text-sky-300"
                        : "text-slate-200 hover:bg-slate-800/70"
                  }`}
                >
                  <div className="min-w-0 flex-1">
                    <div className="truncate font-mono text-[11px]">{ent.entity_id}</div>
                    {friendly && friendly !== ent.entity_id && (
                      <div className="truncate text-[10px] text-slate-400">{friendly}</div>
                    )}
                  </div>
                  <span className="shrink-0 font-mono text-[10px] text-sky-300">
                    {ent.state}
                  </span>
                </button>
              );
            })
          )}

          {overflowCount > 0 && (
            <div className="border-t border-slate-800 px-2.5 py-1 text-[10px] text-slate-400">
              +{overflowCount} more — keep typing to filter
            </div>
          )}
        </div>
      )}
    </div>
  );
};
