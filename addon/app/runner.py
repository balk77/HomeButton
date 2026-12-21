"""Binding evaluator, RestrictedPython script runner, and hash-based ui.patch differ."""

from __future__ import annotations

import copy
import functools
import hashlib
import json
import logging
import math
import operator
import sys
import threading
import time
from typing import Any

from jinja2.filters import do_round
from jinja2.sandbox import SandboxedEnvironment
from RestrictedPython import compile_restricted, safe_builtins
from RestrictedPython.Eval import default_guarded_getiter, default_guarded_getitem
from RestrictedPython.Guards import (
    full_write_guard,
    guarded_iter_unpack_sequence,
    guarded_unpack_sequence,
    safer_getattr,
)

from .schema import MEDIA_COVER_ASSET_ID, MEDIA_STATE_ICONS
from .supervisor import SupervisorClient

logger = logging.getLogger(__name__)

DEFAULT_TIMEOUT_MS = 500


class ScriptExecutionError(RuntimeError):
    """Raised when a sandboxed widget script fails compilation or execution."""


class ScriptTimeoutError(ScriptExecutionError):
    """Raised when a sandboxed widget script exceeds the 500 ms timeout."""


_INPLACE_OPS = {
    "+=": operator.iadd,
    "-=": operator.isub,
    "*=": operator.imul,
    "/=": operator.itruediv,
    "//=": operator.ifloordiv,
    "%=": operator.imod,
}


def _guarded_inplacevar(op: str, x: Any, y: Any) -> Any:
    fn = _INPLACE_OPS.get(op)
    if fn is None:
        raise ScriptExecutionError(f"Unsupported in-place operator: {op}")
    return fn(x, y)


def _safe_script_builtins() -> dict[str, Any]:
    allowed = dict(safe_builtins)
    allowed.update(
        {
            "abs": abs,
            "all": all,
            "any": any,
            "bool": bool,
            "dict": dict,
            "enumerate": enumerate,
            "float": float,
            "int": int,
            "len": len,
            "list": list,
            "max": max,
            "min": min,
            "range": range,
            "round": round,
            "set": set,
            "sorted": sorted,
            "str": str,
            "sum": sum,
            "tuple": tuple,
            "zip": zip,
            "math": math,
        }
    )
    return allowed


class ScriptContext:
    """Read-only Home Assistant context exposed as `ctx` inside widget scripts."""

    def __init__(self, supervisor: SupervisorClient) -> None:
        self._supervisor = supervisor

    def state(self, entity_id: str, default: str | None = None) -> str | None:
        return self._supervisor.get_state(entity_id, default=default)

    def num(self, entity_id: str, default: float = 0.0) -> float:
        raw = self._supervisor.get_state(entity_id)
        if raw in (None, "unknown", "unavailable", ""):
            return default
        try:
            return float(raw)
        except (TypeError, ValueError):
            return default

    def attr(self, entity_id: str, attribute: str, default: Any = None) -> Any:
        return self._supervisor.get_attr(entity_id, attribute, default=default)

    def history(self, entity_id: str, hours: float = 24.0) -> list[dict[str, Any]]:
        # Synchronous RAM cache read for fast, non-blocking execution inside 500ms budget.
        return self._supervisor.get_cached_history(entity_id)

    def threshold_color(
        self,
        value: float,
        stops: list[tuple[float, str]] | list[list[Any]],
        default: str = "#FFFFFF",
    ) -> str:
        """Return color for the highest stop <= value, or first/default stop."""
        chosen = default
        for stop in stops:
            threshold, color = float(stop[0]), str(stop[1])
            if value >= threshold:
                chosen = color
        return chosen


class _TrackingSupervisor:
    """Lightweight read-only proxy that records entity_ids accessed during evaluation."""

    __slots__ = ("_inner", "_touched")

    def __init__(self, inner: SupervisorClient, touched: set[str]) -> None:
        self._inner = inner
        self._touched = touched

    def get_state(self, entity_id: str, default: str | None = None) -> str | None:
        if entity_id:
            self._touched.add(str(entity_id))
        return self._inner.get_state(entity_id, default=default)

    def get_attr(self, entity_id: str, attr: str, default: Any = None) -> Any:
        if entity_id:
            self._touched.add(str(entity_id))
        return self._inner.get_attr(entity_id, attr, default=default)

    def get_cached_history(self, entity_id: str) -> list[dict[str, Any]]:
        if entity_id:
            self._touched.add(str(entity_id))
        return self._inner.get_cached_history(entity_id)

    def get_entity(self, entity_id: str) -> dict[str, Any] | None:
        if entity_id:
            self._touched.add(str(entity_id))
        return self._inner.get_entity(entity_id)

    def __getattr__(self, name: str) -> Any:
        return getattr(self._inner, name)


@functools.lru_cache(maxsize=256)
def _compile_restricted_cached(source: str) -> Any:
    """Compile and cache RestrictedPython bytecode for widget scripts."""
    byte_code = compile_restricted(source, filename="<widget_script>", mode="exec")
    if isinstance(byte_code, tuple):  # pragma: no cover - older RestrictedPython compat
        code_obj, errors = byte_code[0], byte_code[1]
        if errors:
            raise ScriptExecutionError("; ".join(errors))
        return code_obj
    return byte_code


def run_restricted_script(
    source: str,
    ctx: ScriptContext,
    timeout_ms: int = DEFAULT_TIMEOUT_MS,
) -> dict[str, Any]:
    """Compile and execute a Python widget script in RestrictedPython with a strict timeout."""
    code_obj = _compile_restricted_cached(source)

    restricted_globals: dict[str, Any] = {
        "__builtins__": _safe_script_builtins(),
        "_getattr_": safer_getattr,
        "_getitem_": default_guarded_getitem,
        "_getiter_": default_guarded_getiter,
        "_iter_unpack_sequence_": guarded_iter_unpack_sequence,
        "_unpack_sequence_": guarded_unpack_sequence,
        "_write_": full_write_guard,
        "_inplacevar_": _guarded_inplacevar,
        "ctx": ctx,
    }
    local_ns: dict[str, Any] = {}

    deadline = time.monotonic() + (timeout_ms / 1000.0)
    timed_out = False
    trace_ticks = 0

    def _trace(frame: Any, event: str, arg: Any) -> Any:
        nonlocal timed_out, trace_ticks
        trace_ticks += 1
        if (trace_ticks & 63) == 0 and time.monotonic() > deadline:
            timed_out = True
            raise ScriptTimeoutError(f"Widget script exceeded {timeout_ms} ms timeout")
        return _trace

    # Run inside a dedicated thread if called on a thread that shouldn't keep trace state,
    # or directly on current worker thread with strict try/finally restoration.
    outcome: dict[str, Any] = {}
    exc_holder: list[BaseException] = []

    def _target() -> None:
        prev_trace = sys.gettrace()
        sys.settrace(_trace)
        try:
            exec(code_obj, restricted_globals, local_ns)
            render_fn = local_ns.get("render")
            if callable(render_fn):
                res = render_fn(ctx)
            else:
                res = local_ns.get("result")
            if not isinstance(res, dict):
                raise ScriptExecutionError(
                    "Widget script must assign a dict to `result` or return a dict from `render(ctx)`"
                )
            outcome["value"] = res
        except BaseException as exc:
            exc_holder.append(exc)
        finally:
            sys.settrace(prev_trace)

    worker = threading.Thread(target=_target, daemon=True)
    worker.start()
    worker.join(timeout=(timeout_ms / 1000.0) + 0.15)
    if worker.is_alive():
        raise ScriptTimeoutError(f"Widget script exceeded {timeout_ms} ms timeout")
    if exc_holder:
        err = exc_holder[0]
        if isinstance(err, ScriptExecutionError):
            raise err
        raise ScriptExecutionError(str(err)) from err
    if timed_out:
        raise ScriptTimeoutError(f"Widget script exceeded {timeout_ms} ms timeout")
    return outcome["value"]


class BindingEvaluator:
    """Evaluates static, entity, and Jinja2 template display bindings against RAM states."""

    def __init__(self, supervisor: SupervisorClient) -> None:
        self.supervisor = supervisor
        self.jinja = SandboxedEnvironment(autoescape=False)
        self.jinja.filters["round"] = self._jinja_round
        self.jinja.globals.update(
            {
                "states": self._jinja_states,
                "state_attr": self._jinja_state_attr,
                "is_state": self._jinja_is_state,
                "float": self._jinja_float,
                "int": self._jinja_int,
            }
        )
        self._template_cache: dict[str, Any] = {}
        self._active_touched: set[str] | None = None

    def _compile_template(self, tpl_str: str) -> Any:
        tpl = self._template_cache.get(tpl_str)
        if tpl is None:
            if len(self._template_cache) >= 256:
                self._template_cache.clear()
            tpl = self.jinja.from_string(tpl_str)
            self._template_cache[tpl_str] = tpl
        return tpl

    def _record_entity(self, entity_id: str) -> None:
        if self._active_touched is not None and entity_id:
            self._active_touched.add(str(entity_id))

    def _jinja_states(self, entity_id: str) -> str:
        self._record_entity(entity_id)
        val = self.supervisor.get_state(entity_id)
        return val if val is not None else "unknown"

    def _jinja_state_attr(self, entity_id: str, attr: str) -> Any:
        self._record_entity(entity_id)
        return self.supervisor.get_attr(entity_id, attr)

    def _jinja_is_state(self, entity_id: str, target: str) -> bool:
        self._record_entity(entity_id)
        return self.supervisor.get_state(entity_id) == target

    @staticmethod
    def _jinja_float(value: Any, default: float = 0.0) -> float:
        try:
            return float(value)
        except (TypeError, ValueError):
            return default

    @staticmethod
    def _jinja_int(value: Any, default: int = 0) -> int:
        try:
            return int(float(value))
        except (TypeError, ValueError):
            return default

    @staticmethod
    def _jinja_round(value: Any, precision: int = 0, method: str = "common") -> int | float:
        rounded = do_round(value, precision=precision, method=method)
        if precision <= 0 and isinstance(rounded, float) and math.isfinite(rounded):
            return int(rounded)
        return rounded

    def evaluate_field(self, spec: Any, touched: set[str] | None = None) -> str:
        """Evaluate a static, entity, or template binding dict (or plain string) to text."""
        if isinstance(spec, str):
            return spec
        if not isinstance(spec, dict):
            return ""

        prev_touched = self._active_touched
        if touched is not None:
            self._active_touched = touched
        try:
            mode = str(spec.get("mode", "static")).lower()
            if mode == "static":
                return str(spec.get("text", ""))

            if mode == "entity":
                entity_id = str(spec.get("entity_id", ""))
                self._record_entity(entity_id)
                raw = self.supervisor.get_state(entity_id)
                if raw is None or raw in ("unknown", "unavailable"):
                    return str(spec.get("fallback", "--"))
                prefix = str(spec.get("prefix", ""))
                suffix = str(spec.get("suffix", ""))
                decimals = spec.get("decimals")
                if decimals is not None:
                    try:
                        num = float(raw)
                        formatted = f"{num:.{int(decimals)}f}"
                    except (TypeError, ValueError):
                        formatted = str(raw)
                else:
                    formatted = str(raw)
                return f"{prefix}{formatted}{suffix}"

            if mode == "template":
                tpl_str = str(spec.get("template", ""))
                rendered = self._compile_template(tpl_str).render()
                return str(rendered)

            if mode == "media_transport":
                entity_id = str(spec.get("entity_id", "")).strip()
                self._record_entity(entity_id)
                raw_state = (self.supervisor.get_state(entity_id) or "").strip().lower()
                playing_icon = str(spec.get("playing_icon") or "mdi_pause_48")
                paused_icon = str(spec.get("paused_icon") or "mdi_play_48")
                return playing_icon if raw_state == "playing" else paused_icon

            raise ValueError(f"Unsupported binding mode: {mode!r}")
        finally:
            self._active_touched = prev_touched


def _hash_dict(data: dict[str, Any]) -> str:
    canonical = json.dumps(data, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


class UIRunner:
    """Evaluates bindings and Python scripts for devices and emits minimal ui.patch diffs."""

    def __init__(
        self,
        supervisor: SupervisorClient,
        timeout_ms: int = DEFAULT_TIMEOUT_MS,
    ) -> None:
        self.supervisor = supervisor
        self.timeout_ms = timeout_ms
        self.evaluator = BindingEvaluator(supervisor)
        self.ctx = ScriptContext(supervisor)
        self._hashes: dict[tuple[str, str, str], str] = {}
        self._widget_deps: dict[tuple[str, str, str], set[str]] = {}
        self._device_deps: dict[str, set[str]] = {}
        self._device_deps_indexed: set[str] = set()

    def reset_device(self, mac: str) -> None:
        """Clear cached output hashes and entity dependency index for a device."""
        for k in [k for k in self._hashes if k[0] == mac]:
            del self._hashes[k]
        for k in [k for k in self._widget_deps if k[0] == mac]:
            del self._widget_deps[k]
        self._device_deps.pop(mac, None)
        self._device_deps_indexed.discard(mac)

    def tracks_entity(self, mac: str, entity_id: str) -> bool:
        """Return False if mac has been indexed and no widget/bar references entity_id."""
        if mac not in self._device_deps_indexed:
            return True
        return entity_id in self._device_deps.get(mac, ())

    def evaluate_widget(
        self,
        widget: dict[str, Any],
        touched: set[str] | None = None,
    ) -> dict[str, Any] | None:
        """Evaluate a widget's dynamic bindings or Python script into patch fields."""
        script_src = widget.get("script")
        if isinstance(script_src, str) and script_src.strip():
            ctx = (
                ScriptContext(_TrackingSupervisor(self.supervisor, touched))
                if touched is not None
                else self.ctx
            )
            return run_restricted_script(script_src, ctx, timeout_ms=self.timeout_ms)

        patch: dict[str, Any] = {}
        w_type = widget.get("type")

        if w_type == "icon":
            if isinstance(widget.get("icon"), dict):
                patch["icon"] = self.evaluator.evaluate_field(widget["icon"], touched=touched)
            if isinstance(widget.get("icon_color"), dict):
                patch["icon_color"] = self.evaluator.evaluate_field(widget["icon_color"], touched=touched)
            return patch or None

        if w_type in ("stat_block", "icon_stat"):
            for key in ("label", "value", "unit"):
                field = widget.get(key)
                if isinstance(field, dict) and field.get("mode") in ("entity", "template"):
                    patch[key] = self.evaluator.evaluate_field(field, touched=touched)
            if isinstance(widget.get("icon"), dict):
                patch["icon"] = self.evaluator.evaluate_field(widget["icon"], touched=touched)
            return patch or None

        if w_type == "media_player":
            entity_id = str(widget.get("entity_id") or "").strip()
            if not entity_id:
                return None
            if touched is not None:
                touched.add(entity_id)
            raw_state = self.supervisor.get_state(entity_id, default="off") or "off"
            state = raw_state.strip().lower()
            album = self.supervisor.get_attr(entity_id, "media_album_name", "") or ""
            artist = self.supervisor.get_attr(entity_id, "media_artist", "") or ""
            title = self.supervisor.get_attr(entity_id, "media_title", "") or ""
            entity_picture = self.supervisor.get_attr(entity_id, "entity_picture", "") or ""
            show_cover = bool(widget.get("show_cover", True))
            has_cover = bool(show_cover and str(entity_picture).strip())
            return {
                "state": state,
                "state_icon": MEDIA_STATE_ICONS.get(state, "mdi_stop_24"),
                "media_album_name": str(album),
                "media_artist": str(artist),
                "media_title": str(title),
                "has_cover": has_cover,
                "cover_asset": MEDIA_COVER_ASSET_ID if has_cover else "",
            }

        if w_type == "label":
            binding = widget.get("binding")
            if isinstance(binding, dict):
                patch["text"] = self.evaluator.evaluate_field(binding, touched=touched)
                return patch
            if isinstance(widget.get("mode"), str) and widget.get("mode") in ("entity", "template"):
                patch["text"] = self.evaluator.evaluate_field(widget, touched=touched)
                return patch

        if w_type == "arc_gauge":
            binding = widget.get("binding")
            if isinstance(binding, dict):
                raw = self.evaluator.evaluate_field(binding, touched=touched)
                patch["value"] = raw
                return patch

        return None

    def evaluate_bar_slot(
        self,
        slot_cfg: dict[str, Any],
        touched: set[str] | None = None,
    ) -> dict[str, Any] | None:
        """Evaluate dynamic bindings on a 160x80 mini-display slot."""
        patch: dict[str, Any] = {}
        for field_name in ("label", "sub"):
            direct = slot_cfg.get(field_name)
            if isinstance(direct, dict) and direct.get("mode") in ("entity", "template"):
                patch[field_name] = self.evaluator.evaluate_field(direct, touched=touched)

        bindings = slot_cfg.get("bindings")
        if isinstance(bindings, dict):
            for field_name in ("label", "sub", "icon", "icon_color"):
                spec = bindings.get(field_name)
                if spec is not None:
                    patch[field_name] = self.evaluator.evaluate_field(spec, touched=touched)
        return patch or None

    def _diff_layer(
        self,
        mac: str,
        page_id: str,
        layer: dict[str, Any],
        changed_entity_ids: set[str] | None = None,
    ) -> dict[str, Any] | None:
        widget_patches: dict[str, dict[str, Any]] = {}
        bar_patches: dict[str, dict[str, Any]] = {}

        main = layer.get("main") or {}
        for widget in main.get("widgets") or []:
            if not isinstance(widget, dict) or "id" not in widget or widget.get("active") is False:
                continue
            w_id = str(widget["id"])
            key = (mac, page_id, f"widget:{w_id}")
            if (
                changed_entity_ids is not None
                and key in self._widget_deps
                and self._widget_deps[key].isdisjoint(changed_entity_ids)
            ):
                continue
            touched: set[str] = set()
            try:
                evaluated = self.evaluate_widget(widget, touched=touched)
            except Exception:
                logger.exception("Error evaluating widget %s on %s/%s", w_id, mac, page_id)
                self._widget_deps[key] = touched
                continue
            self._widget_deps[key] = touched
            if evaluated is None:
                continue
            digest = _hash_dict(evaluated)
            if self._hashes.get(key) != digest:
                self._hashes[key] = digest
                widget_patches[w_id] = evaluated

        bars = layer.get("bars") or {}
        if isinstance(bars, dict):
            for slot, slot_cfg in bars.items():
                if not isinstance(slot_cfg, dict) or slot_cfg.get("active") is False:
                    continue
                key = (mac, page_id, f"bar:{slot}")
                if (
                    changed_entity_ids is not None
                    and key in self._widget_deps
                    and self._widget_deps[key].isdisjoint(changed_entity_ids)
                ):
                    continue
                touched = set()
                try:
                    evaluated = self.evaluate_bar_slot(slot_cfg, touched=touched)
                except Exception:
                    logger.exception("Error evaluating bar %s on %s/%s", slot, mac, page_id)
                    self._widget_deps[key] = touched
                    continue
                self._widget_deps[key] = touched
                if evaluated is None:
                    continue
                digest = _hash_dict(evaluated)
                if self._hashes.get(key) != digest:
                    self._hashes[key] = digest
                    bar_patches[slot] = evaluated

        if not widget_patches and not bar_patches:
            return None

        payload: dict[str, Any] = {"page": page_id}
        if widget_patches:
            payload["widgets"] = widget_patches
        if bar_patches:
            payload["bars"] = bar_patches
        return {"v": 1, "type": "ui.patch", "payload": payload}

    def _rebuild_device_deps(self, mac: str) -> None:
        deps: set[str] = set()
        for key, item_deps in self._widget_deps.items():
            if key[0] == mac:
                deps.update(item_deps)
        self._device_deps[mac] = deps
        self._device_deps_indexed.add(mac)

    def evaluate_device(
        self,
        device: dict[str, Any],
        changed_entity_id: str | None = None,
        changed_entity_ids: set[str] | None = None,
    ) -> list[dict[str, Any]]:
        """Evaluate global and page layers for a device, returning changed ui.patch messages."""
        mac = str(device["mac"])
        filter_ids: set[str] | None = None
        if changed_entity_ids is not None:
            filter_ids = set(changed_entity_ids)
            if changed_entity_id is not None:
                filter_ids.add(changed_entity_id)
        elif changed_entity_id is not None:
            filter_ids = {changed_entity_id}

        if filter_ids is not None and mac in self._device_deps_indexed:
            if self._device_deps.get(mac, set()).isdisjoint(filter_ids):
                return []

        patches: list[dict[str, Any]] = []

        global_layer = device.get("global")
        if isinstance(global_layer, dict):
            patch = self._diff_layer(mac, "global", global_layer, changed_entity_ids=filter_ids)
            if patch is not None:
                patches.append(patch)

        for page in device.get("pages") or []:
            if not isinstance(page, dict) or "id" not in page:
                continue
            patch = self._diff_layer(mac, str(page["id"]), page, changed_entity_ids=filter_ids)
            if patch is not None:
                patches.append(patch)

        self._rebuild_device_deps(mac)
        return patches

    def evaluate_device_initial(self, device: dict[str, Any]) -> dict[str, Any]:
        """Resolve dynamic bindings into a deep copy of device ready for compile_ui_config."""
        resolved = copy.deepcopy(device)
        layers = [resolved.get("global")] + list(resolved.get("pages") or [])
        for layer in layers:
            if not isinstance(layer, dict):
                continue
            main = layer.get("main") or {}
            for widget in main.get("widgets") or []:
                if not isinstance(widget, dict) or widget.get("active") is False:
                    continue
                try:
                    out = self.evaluate_widget(widget)
                except Exception:
                    out = None
                if isinstance(out, dict):
                    w_type = widget.get("type")
                    if w_type in ("stat_block", "icon_stat"):
                        for field_key in ("label", "value", "unit"):
                            if field_key in out:
                                if isinstance(widget.get(field_key), dict):
                                    widget[field_key] = {
                                        **{
                                            k: v
                                            for k, v in widget[field_key].items()
                                            if k in ("font", "size", "color")
                                        },
                                        "text": out[field_key],
                                    }
                                else:
                                    widget[field_key] = out[field_key]
                    else:
                        widget.update(out)
            bars = layer.get("bars") or {}
            if isinstance(bars, dict):
                for slot_cfg in bars.values():
                    if isinstance(slot_cfg, dict) and slot_cfg.get("active") is not False:
                        try:
                            out = self.evaluate_bar_slot(slot_cfg)
                        except Exception:
                            out = None
                        if isinstance(out, dict):
                            bindings = slot_cfg.get("bindings") if isinstance(slot_cfg.get("bindings"), dict) else {}
                            for k, v in out.items():
                                if k in ("label", "sub") and isinstance(slot_cfg.get(k), dict):
                                    slot_cfg[k] = {
                                        **{
                                            tk: tv
                                            for tk, tv in slot_cfg[k].items()
                                            if tk in ("font", "size", "color")
                                        },
                                        "text": v,
                                    }
                                elif k in ("label", "sub") and isinstance(bindings.get(k), dict):
                                    typo_keep = {
                                        tk: tv
                                        for tk, tv in bindings[k].items()
                                        if tk in ("font", "size", "color")
                                    }
                                    slot_cfg[k] = {**typo_keep, "text": v} if typo_keep else v
                                else:
                                    slot_cfg[k] = v
        return resolved
