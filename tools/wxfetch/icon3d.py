"""DWD ICON global 3-D clouds: real vertical profile + convective storms.

EXPERIMENTAL / heavy. This reads ICON model-level cloud cover (CLC) plus the
static half-level heights (HHL) to build a real vertical cloud profile at each
grid point, reduces it to X-Plane's 3 layers (cloudmodel.assemble_clouds), and
injects a convective Cb layer from HBAS_CON/HTOP_CON.

Cost: CLC is one global icosahedral file PER model level, so each refresh pulls
~max_levels global files (default 30). HHL and the cell coordinates are static
and cached on disk (downloaded once). Memory stays small because we only keep
values at the cells nearest our grid, not the global ~2.95M-point arrays.

Because this path cannot be exercised without live DWD data, the file-naming and
level conventions are gathered as constants up top for easy correction, and the
selected levels/heights are logged so a --dump-json run can be validated in-sim.
The pure profile->layers maths lives in cloudmodel.py and is unit-tested.
"""
from __future__ import annotations

import os
from typing import Dict, List, Tuple

import numpy as np

from .writer import Grid
from .cloudmodel import assemble_clouds, profile_to_decks, storm_layer
from .icon import (ICON_BASE, IcosGrid, latest_run, to_deg,
                   _download_bz2, _read_values, _url)

ICON_NLEV = 90                 # ICON global full model levels (HHL has NLEV+1)
DEFAULT_MAX_ALT_M = 14000.0    # ignore cloud levels above this
DEFAULT_MAX_LEVELS = 30        # cap CLC files fetched per refresh
DEFAULT_THRESH = 0.10          # cover fraction that counts as "cloud"
CONV_VARS = ("HBAS_CON", "HTOP_CON")


# --------------------------------------------------------------------------- #
# URL builders for the level-aware files (single-level/coords reuse icon._url)
# --------------------------------------------------------------------------- #
def _clc_url(run, level: int, step: int) -> str:
    rr = "%02d" % run.hour
    stamp = run.strftime("%Y%m%d") + rr
    fn = f"icon_global_icosahedral_model-level_{stamp}_{step:03d}_{level}_CLC.grib2.bz2"
    return f"{ICON_BASE}/{rr}/clc/{fn}"


def _hhl_url(run, level: int) -> str:
    rr = "%02d" % run.hour
    stamp = run.strftime("%Y%m%d") + rr
    fn = f"icon_global_icosahedral_time-invariant_{stamp}_{level}_HHL.grib2.bz2"
    return f"{ICON_BASE}/{rr}/hhl/{fn}"


def _cached(cache_dir: str, name: str, url: str, log) -> str:
    """Download url -> cache_dir/name once; reuse if present."""
    os.makedirs(cache_dir, exist_ok=True)
    dest = os.path.join(cache_dir, name)
    if not os.path.exists(dest):
        _download_bz2(url, dest)
        log(f"wxfetch: cached {name}")
    return dest


# --------------------------------------------------------------------------- #
# Static level heights (mean height per full level), computed once and cached
# --------------------------------------------------------------------------- #
def level_heights(run, cache_dir: str, log) -> np.ndarray:
    """Return an array of mean geometric height (m MSL) for full levels
    1..ICON_NLEV. Cached on disk (HHL is time-invariant)."""
    npz = os.path.join(cache_dir, "icon_level_heights.npy")
    if os.path.exists(npz):
        return np.load(npz)

    half = np.zeros(ICON_NLEV + 2)  # 1-based; half[k] = mean height of half-level k
    for k in range(1, ICON_NLEV + 2):
        path = _cached(cache_dir, f"hhl_{k}.grib2", _hhl_url(run, k), log)
        half[k] = float(np.nanmean(_read_values(path)))
    full = np.zeros(ICON_NLEV + 1)
    for k in range(1, ICON_NLEV + 1):
        full[k] = 0.5 * (half[k] + half[k + 1])
    np.save(npz, full)
    log("wxfetch: computed ICON level heights")
    return full


def select_levels(heights_full: np.ndarray, max_alt_m: float,
                  max_levels: int) -> List[int]:
    """Full levels whose mean height is within [0, max_alt_m], capped/strided
    to at most max_levels."""
    levels = [k for k in range(1, ICON_NLEV + 1)
              if 0.0 <= heights_full[k] <= max_alt_m]
    if len(levels) > max_levels:
        step = len(levels) / float(max_levels)
        levels = [levels[int(i * step)] for i in range(max_levels)]
    return levels


# --------------------------------------------------------------------------- #
# Build + apply
# --------------------------------------------------------------------------- #
def apply_icon3d(grid: Grid, tmp_dir: str, cache_dir: str, step: int = 0,
                 max_alt_m: float = DEFAULT_MAX_ALT_M,
                 max_levels: int = DEFAULT_MAX_LEVELS,
                 thresh: float = DEFAULT_THRESH, log=print) -> int:
    """Replace each grid point's clouds with an ICON 3-D-derived profile."""
    for attempt in range(2):
        try:
            from datetime import timedelta
            run = latest_run() - timedelta(hours=6 * attempt)

            # cell coordinates (static -> cached)
            clat = _cached(cache_dir, "clat.grib2", _url(run, "CLAT", 0, True), log)
            clon = _cached(cache_dir, "clon.grib2", _url(run, "CLON", 0, True), log)
            ig = IcosGrid(to_deg(_read_values(clat), is_lon=False),
                          to_deg(_read_values(clon), is_lon=True))

            heights_full = level_heights(run, cache_dir, log)
            levels = select_levels(heights_full, max_alt_m, max_levels)
            if not levels:
                raise RuntimeError("no ICON levels within max_alt_m")
            log(f"wxfetch: ICON3D run {run:%Y%m%d%H}, {len(levels)} levels "
                f"{heights_full[levels[0]]:.0f}-{heights_full[levels[-1]]:.0f} m")

            # nearest cell per grid point
            idxs = np.array([ig.nearest_index(p.lat, p.lon) for p in grid.points])

            # per-level CLC sampled only at our cells
            heights = np.array([heights_full[l] for l in levels])
            clc_cols = np.zeros((len(levels), len(grid.points)))
            for li, lvl in enumerate(levels):
                path = os.path.join(tmp_dir, f"clc_{lvl}.grib2")
                _download_bz2(_clc_url(run, lvl, step), path)
                clc_cols[li] = _read_values(path)[idxs] / 100.0   # % -> fraction

            # convective base/top (optional)
            conv = {}
            for var in CONV_VARS:
                try:
                    path = os.path.join(tmp_dir, f"{var}.grib2")
                    _download_bz2(_url(run, var, step, False), path)
                    conv[var] = _read_values(path)[idxs]
                except Exception as exc:  # noqa: BLE001
                    log(f"wxfetch: ICON3D {var} unavailable: {exc}")

            hbas = conv.get("HBAS_CON")
            htop = conv.get("HTOP_CON")
            for p_i, pt in enumerate(grid.points):
                decks = profile_to_decks(heights, clc_cols[:, p_i], thresh)
                storm = storm_layer(hbas[p_i] if hbas is not None else None,
                                    htop[p_i] if htop is not None else None)
                pt.clouds = assemble_clouds(decks, storm)
            log(f"wxfetch: applied ICON3D clouds to {len(grid.points)} points")
            return len(grid.points)
        except Exception as exc:  # noqa: BLE001
            log(f"wxfetch: ICON3D attempt {attempt} failed: {exc}")
    raise RuntimeError("ICON3D cloud build failed")
