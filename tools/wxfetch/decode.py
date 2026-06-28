"""Decode ECMWF GRIB2 files into a Fields object using cfgrib.

cfgrib (which wraps ECMWF eccodes) is imported lazily so the unit-tested core
(grid.py / writer.py) has no hard GRIB dependency. We accept several name
spellings because cfgrib exposes either CF-style names (t2m, u10, ...) or GRIB
shortNames (2t, 10u, ...) depending on the field.
"""
from __future__ import annotations

from typing import Dict, List, Optional

import numpy as np

from .grid import Fields

# cf/grib name -> our canonical surface name
SURFACE_ALIASES: Dict[str, str] = {
    "t2m": "2t", "2t": "2t",
    "d2m": "2d", "2d": "2d",
    "u10": "10u", "10u": "10u",
    "v10": "10v", "10v": "10v",
    "msl": "msl", "sp": "sp", "tp": "tp",
    "tcc": "tcc", "lcc": "lcc", "mcc": "mcc", "hcc": "hcc",
    "swh": "swh", "mwd": "mwd", "mwp": "mwp",
}
# pressure-level names we keep
LEVEL_NAMES = {"t", "u", "v", "gh", "r"}


def _as_2d(arr: np.ndarray) -> Optional[np.ndarray]:
    a = np.squeeze(np.asarray(arr, dtype=float))
    return a if a.ndim == 2 else None


def build_fields(paths: List[str], log=print) -> Fields:
    import cfgrib  # lazy

    fields: Optional[Fields] = None
    for path in paths:
        if not path:
            continue
        try:
            datasets = cfgrib.open_datasets(path)
        except Exception as exc:  # noqa: BLE001
            log(f"wxfetch: WARNING could not open {path}: {exc}")
            continue

        for ds in datasets:
            if "latitude" not in ds.coords or "longitude" not in ds.coords:
                continue
            lats = ds["latitude"].values
            lons = ds["longitude"].values
            if fields is None:
                fields = Fields(lats, lons)

            is_level = "isobaricInhPa" in ds.dims or "isobaricInhPa" in ds.coords
            for var in ds.data_vars:
                da = ds[var]
                short = str(da.attrs.get("GRIB_shortName", var))
                if is_level and var in LEVEL_NAMES or short in LEVEL_NAMES:
                    name = var if var in LEVEL_NAMES else short
                    levels = np.atleast_1d(ds["isobaricInhPa"].values)
                    for lv in levels:
                        try:
                            sub = da.sel(isobaricInhPa=lv).values
                        except Exception:  # noqa: BLE001
                            sub = da.values
                        a = _as_2d(sub)
                        if a is not None:
                            fields.add_level(name, int(lv), a)
                else:
                    canon = SURFACE_ALIASES.get(var) or SURFACE_ALIASES.get(short)
                    if not canon:
                        continue
                    a = _as_2d(da.values)
                    if a is not None:
                        fields.add_surface(canon, a)

    if fields is None:
        raise RuntimeError("no usable GRIB messages decoded")
    log(f"wxfetch: decoded surface={sorted(fields.surface)} "
        f"levels={ {k: sorted(v) for k, v in fields.levels.items()} }")
    return fields
