"""DWD ICON global as a higher-quality cloud source.

ICON global (~13 km) is published by DWD as free CC-BY GRIB2 on
https://opendata.dwd.de/weather/nwp/icon/grib/. Two wrinkles versus ECMWF:

  1. The data lives on an ICOSAHEDRAL (unstructured) grid, so a GRIB message is
     a 1-D array of ~2.95M values with NO lat/lon inside it. DWD publishes the
     per-cell coordinates separately as the time-invariant CLAT/CLON fields,
     which we download once and use for nearest-neighbour sampling.
  2. Every variable/step is its own bz2-compressed file.

We use the single-level cloud fields (CLCL/CLCM/CLCH cover, plus CEILING for a
real low-cloud base) - one file each - which is practical to fetch per refresh.
Full 3-D model-level cloud (CLC + HHL heights) is intentionally out of scope: it
is ~90 levels of 2.95M points per refresh, impractical for a moving aircraft.

The sampling + cloud-mapping logic (IconClouds / apply_icon_clouds) is pure
numpy and unit-tested; the network/GRIB parts are isolated and run only on the
sim machine.
"""
from __future__ import annotations

import bz2
import math
import os
import urllib.request
from datetime import datetime, timedelta, timezone
from typing import Dict, List, Optional

import numpy as np

from .writer import Cloud, Grid, WX_UNDEF
from .cloudmodel import storm_layer, cloud_type_for

ICON_BASE = "https://opendata.dwd.de/weather/nwp/icon/grib"

# single-level cloud variables we use (upper-case = filename token / dir is lower).
# CLCL/CLCM/CLCH are required; CEILING + convective base/top are optional.
CLOUD_VARS = ["CLCL", "CLCM", "CLCH", "CEILING", "HBAS_CON", "HTOP_CON"]
REQUIRED_VARS = ("CLCL", "CLCM", "CLCH")
COORD_VARS = ["CLAT", "CLON"]

# conventional band tops (m MSL) used when a field gives only cover, not geometry
_BAND = {
    "CLCL": (1, 600.0, 2000.0),     # (cloud_type, base, top)
    "CLCM": (2, 2000.0, 6000.0),
    "CLCH": (3, 6000.0, 11000.0),
}


# --------------------------------------------------------------------------- #
# Run selection + URLs
# --------------------------------------------------------------------------- #
def latest_run(now: Optional[datetime] = None, lag_hours: int = 5):
    """Pick the most recent ICON run (00/06/12/18 UTC) likely to be published.
    DWD global runs lag a few hours; default 5 h is safe."""
    now = now or datetime.now(timezone.utc)
    t = now - timedelta(hours=lag_hours)
    run_hh = (t.hour // 6) * 6
    base = t.replace(hour=run_hh, minute=0, second=0, microsecond=0)
    return base


def _url(run: datetime, var_upper: str, step: int, time_invariant: bool) -> str:
    rr = "%02d" % run.hour
    stamp = run.strftime("%Y%m%d") + rr
    var_dir = var_upper.lower()
    if time_invariant:
        fname = f"icon_global_icosahedral_time-invariant_{stamp}_{var_upper}.grib2.bz2"
    else:
        fname = f"icon_global_icosahedral_single-level_{stamp}_{step:03d}_{var_upper}.grib2.bz2"
    return f"{ICON_BASE}/{rr}/{var_dir}/{fname}"


# --------------------------------------------------------------------------- #
# Download + decode
# --------------------------------------------------------------------------- #
def _download_bz2(url: str, dest_grib: str, timeout: int = 60) -> str:
    with urllib.request.urlopen(url, timeout=timeout) as resp:
        raw = resp.read()
    with open(dest_grib, "wb") as fh:
        fh.write(bz2.decompress(raw))
    return dest_grib


def download_icon_clouds(out_dir: str, step: int = 0, log=print) -> Dict[str, str]:
    """Download CLAT/CLON + cloud single-level fields. Returns {name: grib path}.
    Tries the latest run, then the previous one if a file 404s."""
    os.makedirs(out_dir, exist_ok=True)
    for attempt in range(2):
        run = latest_run() - timedelta(hours=6 * attempt)
        paths: Dict[str, str] = {}
        ok = True
        for var in COORD_VARS + CLOUD_VARS:
            ti = var in COORD_VARS
            url = _url(run, var, step, ti)
            dest = os.path.join(out_dir, f"icon_{var}.grib2")
            try:
                _download_bz2(url, dest)
                paths[var] = dest
            except Exception as exc:  # noqa: BLE001
                if var in COORD_VARS or var in REQUIRED_VARS:
                    log(f"wxfetch: ICON run {run:%Y%m%d%H} missing {var}: {exc}")
                    ok = False
                    break
                else:  # CEILING / convective fields are optional
                    log(f"wxfetch: ICON {var} unavailable (optional): {exc}")
        if ok:
            log(f"wxfetch: ICON clouds from run {run:%Y%m%d%H} step {step}")
            return paths
    raise RuntimeError("could not download ICON cloud fields")


def _read_values(path: str) -> np.ndarray:
    import cfgrib  # lazy
    ds = cfgrib.open_dataset(path)
    var = list(ds.data_vars)[0]
    return np.asarray(ds[var].values, dtype=float).ravel()


def to_deg(arr: np.ndarray, is_lon: bool) -> np.ndarray:
    """ICON CLAT/CLON come in radians or degrees depending on the field; detect
    and normalise to degrees."""
    lim = 6.5 if is_lon else 3.2  # radians stay under these; degrees exceed
    return arr if np.nanmax(np.abs(arr)) > lim else np.degrees(arr)


class IcosGrid:
    """Nearest-neighbour locator over the ICON icosahedral cell coordinates.
    Shared by the 2-D (icon) and 3-D (icon3d) cloud paths."""

    def __init__(self, clat_deg: np.ndarray, clon_deg: np.ndarray):
        self.clat = np.asarray(clat_deg, dtype=float)
        self.clon = ((np.asarray(clon_deg, dtype=float) + 180.0) % 360.0) - 180.0

    @classmethod
    def from_paths(cls, clat_path: str, clon_path: str) -> "IcosGrid":
        return cls(to_deg(_read_values(clat_path), is_lon=False),
                   to_deg(_read_values(clon_path), is_lon=True))

    def nearest_index(self, lat: float, lon: float) -> int:
        lon = ((lon + 180.0) % 360.0) - 180.0
        coslat = max(0.2, math.cos(math.radians(lat)))
        for d in (2.0, 5.0, 12.0, 30.0):       # widen until a cell is found
            m = (np.abs(self.clat - lat) < d) & (np.abs(self.clon - lon) < d / coslat)
            idx = np.nonzero(m)[0]
            if idx.size:
                dlat = self.clat[idx] - lat
                dlon = (self.clon[idx] - lon) * coslat
                return int(idx[int(np.argmin(dlat * dlat + dlon * dlon))])
        dlat = self.clat - lat
        dlon = (self.clon - lon) * coslat
        return int(np.argmin(dlat * dlat + dlon * dlon))


class IconClouds:
    """Nearest-neighbour sampler over the icosahedral single-level cloud fields."""

    def __init__(self, clat_deg: np.ndarray, clon_deg: np.ndarray,
                 fields: Dict[str, np.ndarray]):
        self.grid = IcosGrid(clat_deg, clon_deg)
        self.fields = fields

    # kept for backward compatibility with existing tests
    _to_deg = staticmethod(to_deg)

    @property
    def clat(self):
        return self.grid.clat

    @property
    def clon(self):
        return self.grid.clon

    @classmethod
    def from_paths(cls, paths: Dict[str, str], log=print) -> "IconClouds":
        clat = to_deg(_read_values(paths["CLAT"]), is_lon=False)
        clon = to_deg(_read_values(paths["CLON"]), is_lon=True)
        fields: Dict[str, np.ndarray] = {}
        for var in CLOUD_VARS:
            if var in paths:
                vals = _read_values(paths[var])
                if vals.shape == clat.shape:
                    fields[var] = vals
                else:
                    log(f"wxfetch: ICON {var} shape {vals.shape} != grid {clat.shape}, skipped")
        return cls(clat, clon, fields)

    def sample(self, lat: float, lon: float) -> Dict[str, float]:
        i = self.grid.nearest_index(lat, lon)
        return {var: float(arr[i]) for var, arr in self.fields.items()}


# --------------------------------------------------------------------------- #
# Apply ICON clouds onto an existing grid (built from ECMWF for profile/surface)
# --------------------------------------------------------------------------- #
def _cover_fraction(v: float) -> float:
    if v is None or v != v or v == WX_UNDEF:
        return WX_UNDEF
    # ICON cloud cover is in percent
    return max(0.0, min(1.0, v / 100.0))


def apply_icon_clouds(grid: Grid, icon: IconClouds, log=print) -> int:
    """Replace each point's 3 cloud layers with ICON-derived layers. Uses
    CLCL/CLCM/CLCH for coverage and CEILING (m) for the low-cloud base when
    present. Returns the number of points updated."""
    n = 0
    for pt in grid.points:
        s = icon.sample(pt.lat, pt.lon)
        ceiling = s.get("CEILING", WX_UNDEF)
        layers = []
        for var in ("CLCL", "CLCM", "CLCH"):
            _, base, top = _BAND[var]
            cover = _cover_fraction(s.get(var, WX_UNDEF))
            if cover == WX_UNDEF:
                cover = 0.0
            # use a real ceiling for the low deck when it's plausible
            if var == "CLCL" and ceiling not in (WX_UNDEF, None) \
                    and ceiling == ceiling and 0.0 < ceiling < top:
                base = float(ceiling)
            layers.append(Cloud(cloud_type=cloud_type_for(base, cover) if cover > 0.01 else 0.0,
                                coverage=cover, alt_base_m=base, alt_top_m=top))

        # convective storm: if ICON reports a deep convective cloud here, give it
        # a dedicated layer (replaces the weakest band layer).
        storm = storm_layer(s.get("HBAS_CON", WX_UNDEF), s.get("HTOP_CON", WX_UNDEF))
        if storm is not None:
            layers.sort(key=lambda c: c.coverage * max(100.0, c.alt_top_m - c.alt_base_m))
            layers = [storm] + layers[1:]

        pt.clouds = layers
        n += 1
    log(f"wxfetch: applied ICON clouds to {n} points")
    return n
