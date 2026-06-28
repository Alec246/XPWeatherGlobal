"""Download ECMWF Open Data GRIB2 files via the ecmwf-opendata client.

ECMWF Open Data is free IFS forecast data (0.25 deg), licensed CC-BY-4.0:
https://www.ecmwf.int/en/forecasts/datasets/open-data

We fetch three groups into a temp directory and return their paths. Any group
that is unavailable for the chosen cycle is skipped (returned as None) and the
pipeline degrades gracefully.
"""
from __future__ import annotations

import os
from typing import Dict, Optional

from .writer import PRESSURE_LEVELS_HPA

# Pressure-level fields needed for the vertical profile.
PL_PARAMS = ["t", "u", "v", "gh", "r"]
# Single-level surface fields.
SFC_PARAMS = ["msl", "2t", "2d", "10u", "10v", "sp", "tp", "tcc", "lcc", "mcc", "hcc"]
# Ocean wave fields (separate stream).
WAVE_PARAMS = ["swh", "mwd", "mwp"]


def _client(source: str = "ecmwf"):
    from ecmwf.opendata import Client  # imported lazily so tests don't need it
    return Client(source=source)


def retrieve_all(out_dir: str, step: int = 0, source: str = "ecmwf",
                 log=print) -> Dict[str, Optional[str]]:
    """Retrieve pressure-level, surface and wave GRIB files. Returns a dict
    with keys 'pl','sfc','wave' mapping to file paths (or None if skipped)."""
    os.makedirs(out_dir, exist_ok=True)
    client = _client(source)
    paths: Dict[str, Optional[str]] = {"pl": None, "sfc": None, "wave": None}

    pl_target = os.path.join(out_dir, "pl.grib2")
    try:
        client.retrieve(type="fc", step=step, levtype="pl",
                        levelist=PRESSURE_LEVELS_HPA, param=PL_PARAMS,
                        target=pl_target)
        paths["pl"] = pl_target
        log(f"wxfetch: downloaded pressure levels -> {pl_target}")
    except Exception as exc:  # noqa: BLE001
        log(f"wxfetch: WARNING pressure-level download failed: {exc}")

    sfc_target = os.path.join(out_dir, "sfc.grib2")
    try:
        client.retrieve(type="fc", step=step, levtype="sfc",
                        param=SFC_PARAMS, target=sfc_target)
        paths["sfc"] = sfc_target
        log(f"wxfetch: downloaded surface -> {sfc_target}")
    except Exception as exc:  # noqa: BLE001
        log(f"wxfetch: WARNING surface download failed: {exc}")

    wave_target = os.path.join(out_dir, "wave.grib2")
    try:
        client.retrieve(type="fc", stream="wave", step=step,
                        param=WAVE_PARAMS, target=wave_target)
        paths["wave"] = wave_target
        log(f"wxfetch: downloaded wave -> {wave_target}")
    except Exception as exc:  # noqa: BLE001
        log(f"wxfetch: WARNING wave download skipped: {exc}")

    if not paths["pl"] and not paths["sfc"]:
        raise RuntimeError("no ECMWF data could be downloaded (pl and sfc both failed)")
    return paths
