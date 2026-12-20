"""Local dual-port OpenButton Studio runner (:28099 Ingress, :28098 Device WS) with persistent data."""

from __future__ import annotations

import asyncio
import logging
import os
import sys
from pathlib import Path

logging.basicConfig(
    level=os.environ.get("LOG_LEVEL", "INFO"),
    format="%(asctime)s %(levelname)s [%(name)s] %(message)s",
)
logger = logging.getLogger("run_local_server")

os.environ.setdefault("OPENBUTTON_INGRESS_ALLOW_ALL", "1")
repo_addon = Path(__file__).resolve().parent
if str(repo_addon) not in sys.path:
    sys.path.insert(0, str(repo_addon))

from app.main import OpenButtonRuntime, serve_dual_port  # noqa: E402


def build_runtime() -> OpenButtonRuntime:
    data_dir = Path(os.environ.get("OPENBUTTON_DATA_DIR", str(repo_addon / "data")))
    data_dir.mkdir(parents=True, exist_ok=True)
    runtime = OpenButtonRuntime(
        data_dir=data_dir,
        firmware_dir=repo_addon / "firmware",
        frontend_dist_dir=repo_addon / "frontend" / "dist",
    )

    if not runtime.supervisor.token:
        runtime.supervisor.set_states_bulk(
            [
                {
                    "entity_id": "sensor.living_room_temperature",
                    "state": "21.64",
                    "attributes": {"unit_of_measurement": "°C", "friendly_name": "Living Room Temp"},
                },
                {
                    "entity_id": "light.office_desk",
                    "state": "on",
                    "attributes": {"friendly_name": "Office Desk Light"},
                },
                {
                    "entity_id": "sensor.solar_power",
                    "state": "4620",
                    "attributes": {"unit_of_measurement": "W", "friendly_name": "Solar Power"},
                },
            ]
        )

    # Never overwrite existing devices.json records on restart; seed only when empty.
    if not runtime.store.list_devices():
        runtime.store.upsert_device(
            mac="aabbccddeeff",
            name="OpenButton V1",
            board="v1",
            bar_count=3,
            bump_rev=False,
        )

    logger.info(
        "Loaded DeviceStore from %s (devices=%s)",
        runtime.store.devices_path,
        sorted(d["mac"] for d in runtime.store.list_devices()),
    )
    return runtime


async def _serve() -> None:
    runtime = build_runtime()
    await serve_dual_port(runtime=runtime)


if __name__ == "__main__":
    asyncio.run(_serve())
