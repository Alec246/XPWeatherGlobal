"""NOAA GFS as the single weather source (winds/temps/clouds/surface).

Why GFS: a uniform, reliable global 0.25 deg source, and crucially the GRIB
carries REAL cloud geometry - low/mid/high cloud cover *and* the pressure of
each band's cloud base/top - plus convective cloud top, visibility, precip rate
and CAPE. We pull it through the NOMADS grib_filter, which subsets by variable
AND lat/lon box server-side, so one small HTTP request returns the whole area at
native resolution.

Layout:
  - download_gfs(): build the NOMADS URL and fetch one subsetted GRIB2 file.
  - build_gfs_fields(): cfgrib-decode into the shared Fields object using the
    SAME canonical names build_grid()/build_point() already expect (t,u,v,gh,r,
    msl,2t,2d) so the wind/temperature/dewpoint pipeline is reused unchanged,
    plus surface extras (vis, prate) and the cloud cover/base/top fields.
  - apply_gfs_clouds_extras(): overwrite each grid point's clouds with real
    base/top decks (+ convective storm), and fill visibility/precip.

cfgrib field naming for GFS varies; the classifier below uses shortName +
typeOfLevel with alias fallbacks and logs what it decoded so a --dump-json run
can be validated and any name corrected in one place.
"""
from __future__ import annotations

import os
import urllib.parse
import urllib.request
from datetime import datetime, timedelta, timezone
from typing import Dict, List, Optional

import numpy as np

from .grid import Fields
from .writer import Grid, WX_UNDEF
from .cloudmodel import assemble_clouds, storm_layer, classify_cloud_type
from .writer import PRESSURE_LEVELS_HPA

NOMADS = "https://nomads.ncep.noaa.gov/cgi-bin/filter_gfs_0p25.pl"

# isobaric profile variables -> canonical Fields level names.
# CLWMR/ICMR are cloud liquid/ice mixing ratios used to classify cloud type.
PL_VARS = {"TMP": "t", "UGRD": "u", "VGRD": "v", "HGT": "gh", "RH": "r",
           "CLWMR": "clwmr", "ICMR": "icmr"}

# cfgrib pressure-of-cloud-surface typeOfLevel -> our key
CLOUD_PRES_TOL = {
    "lowCloudBottom": "p_lcb", "lowCloudTop": "p_lct",
    "middleCloudBottom": "p_mcb", "middleCloudTop": "p_mct",
    "highCloudBottom": "p_hcb", "highCloudTop": "p_hct",
    "convectiveCloudBottom": "p_ccb", "convectiveCloudTop": "p_cct",
}


# --------------------------------------------------------------------------- #
# Download
# --------------------------------------------------------------------------- #
def latest_cycle(now: Optional[datetime] = None, lag_hours: int = 5):
    now = now or datetime.now(timezone.utc)
    t = now - timedelta(hours=lag_hours)
    cyc = (t.hour // 6) * 6
    return t.replace(hour=cyc, minute=0, second=0, microsecond=0)


def _nomads_url(cycle: datetime, step: int,
                lat: float, lon: float, radius_nm: float) -> str:
    half_lat = radius_nm / 60.0
    coslat = max(0.2, np.cos(np.radians(lat)))
    half_lon = radius_nm / (60.0 * coslat)
    # GFS longitudes are 0..360
    def lon360(x):
        return x % 360.0

    params = [
        ("file", f"gfs.t{cycle:%H}z.pgrb2.0p25.f{step:03d}"),
        ("dir", f"/gfs.{cycle:%Y%m%d}/{cycle:%H}/atmos"),
        ("subregion", ""),
        ("toplat", f"{lat + half_lat:.3f}"),
        ("bottomlat", f"{lat - half_lat:.3f}"),
        ("leftlon", f"{lon360(lon - half_lon):.3f}"),
        ("rightlon", f"{lon360(lon + half_lon):.3f}"),
    ]
    for v in ("TMP", "UGRD", "VGRD", "HGT", "RH", "CLWMR", "ICMR", "PRMSL", "DPT",
              "VIS", "PRATE", "GUST", "CAPE", "LCDC", "MCDC", "HCDC", "PRES"):
        params.append((f"var_{v}", "on"))
    for lv in PRESSURE_LEVELS_HPA:
        params.append((f"lev_{lv}_mb", "on"))
    for lv in ("lev_2_m_above_ground", "lev_10_m_above_ground",
               "lev_mean_sea_level", "lev_surface",
               "lev_low_cloud_layer", "lev_middle_cloud_layer", "lev_high_cloud_layer",
               "lev_low_cloud_bottom_level", "lev_low_cloud_top_level",
               "lev_middle_cloud_bottom_level", "lev_middle_cloud_top_level",
               "lev_high_cloud_bottom_level", "lev_high_cloud_top_level",
               "lev_convective_cloud_bottom_level", "lev_convective_cloud_top_level"):
        params.append((lv, "on"))
    return NOMADS + "?" + urllib.parse.urlencode(params)


def download_gfs(out_path: str, lat: float, lon: float, radius_nm: float,
                 step: int = 0, log=print) -> str:
    for attempt in range(3):
        cycle = latest_cycle() - timedelta(hours=6 * attempt)
        url = _nomads_url(cycle, step, lat, lon, radius_nm)
        try:
            with urllib.request.urlopen(url, timeout=120) as resp:
                data = resp.read()
            if len(data) < 200:                 # filter returns an error page
                raise RuntimeError(f"empty/short response ({len(data)} bytes)")
            with open(out_path, "wb") as fh:
                fh.write(data)
            log(f"wxfetch: GFS cycle {cycle:%Y%m%d%H} f{step:03d} -> {len(data)} bytes")
            return out_path
        except Exception as exc:  # noqa: BLE001
            log(f"wxfetch: GFS cycle {cycle:%Y%m%d%H} failed: {exc}")
    raise RuntimeError("could not download GFS data from NOMADS")


# --------------------------------------------------------------------------- #
# Decode
# --------------------------------------------------------------------------- #
def _as2d(a):
    a = np.squeeze(np.asarray(a, dtype=float))
    return a if a.ndim == 2 else None


def _nan_box_blur(a: np.ndarray) -> np.ndarray:
    """3x3 mean ignoring NaN cells (edge-aware), no warnings."""
    rows, cols = a.shape
    acc = np.zeros((rows, cols))
    cnt = np.zeros((rows, cols))
    for dr in (-1, 0, 1):
        for dc in (-1, 0, 1):
            dst = (slice(max(0, dr), rows + min(0, dr)),
                   slice(max(0, dc), cols + min(0, dc)))
            src = (slice(max(0, -dr), rows + min(0, -dr)),
                   slice(max(0, -dc), cols + min(0, -dc)))
            block = a[src]
            valid = ~np.isnan(block)
            acc[dst] += np.where(valid, block, 0.0)
            cnt[dst] += valid
    return np.where(cnt > 0, acc / np.maximum(cnt, 1.0), np.nan)


def _smooth_surface(fields: Fields, names, passes: int, pressure: bool) -> None:
    """Spatially smooth selected surface fields so cloud cover and cloud
    base/top vary gradually instead of stepping between cells. For pressure
    fields, invalid (no-cloud) cells are masked out and left untouched."""
    if passes <= 0:
        return
    for name in names:
        if name not in fields.surface:
            continue
        a = fields.surface[name].astype(float)
        if pressure:
            a = np.where((a <= 0) | (a > 1.2e5), np.nan, a)
        orig = a.copy()
        for _ in range(passes):
            a = _nan_box_blur(a)
        if pressure:                      # don't create holes at cloud edges
            a = np.where(np.isnan(a), orig, a)
        fields.surface[name] = a


def build_gfs_fields(path: str, log=print, smooth_passes: int = 1) -> Fields:
    import cfgrib  # lazy

    fields: Optional[Fields] = None
    for ds in cfgrib.open_datasets(path):
        if "latitude" not in ds.coords or "longitude" not in ds.coords:
            continue
        if fields is None:
            fields = Fields(ds["latitude"].values, ds["longitude"].values)
        is_pl = "isobaricInhPa" in ds.dims or "isobaricInhPa" in ds.coords
        for var in ds.data_vars:
            da = ds[var]
            short = str(da.attrs.get("GRIB_shortName", var)).upper()
            tol = str(da.attrs.get("GRIB_typeOfLevel", ""))
            if is_pl:
                # short like T/U/V/GH/R or TMP/UGRD...
                key = PL_VARS.get(short) or PL_VARS.get(short[:4]) or \
                    {"T": "t", "U": "u", "V": "v", "GH": "gh", "R": "r"}.get(short)
                if not key:
                    continue
                for lv in np.atleast_1d(ds["isobaricInhPa"].values):
                    sub = _as2d(da.sel(isobaricInhPa=lv).values if da.ndim > 2 else da.values)
                    if sub is not None:
                        fields.add_level(key, int(lv), sub)
                continue
            a = _as2d(da.values)
            if a is None:
                continue
            if tol in CLOUD_PRES_TOL:
                fields.add_surface(CLOUD_PRES_TOL[tol], a)
            elif short in ("LCDC", "LCC"):
                fields.add_surface("lcdc", a)
            elif short in ("MCDC", "MCC"):
                fields.add_surface("mcdc", a)
            elif short in ("HCDC", "HCC"):
                fields.add_surface("hcdc", a)
            elif short in ("PRMSL", "MSL"):
                fields.add_surface("msl", a)
            elif short in ("2T", "T2M") or (short == "TMP" and "2" in tol):
                fields.add_surface("2t", a)
            elif short in ("2D", "D2M", "DPT"):
                fields.add_surface("2d", a)
            elif short == "VIS":
                fields.add_surface("vis", a)
            elif short == "PRATE":
                fields.add_surface("prate", a)
            elif short == "GUST":
                fields.add_surface("gust", a)
            elif short == "CAPE":
                fields.add_surface("cape", a)
    if fields is None:
        raise RuntimeError("no usable GFS messages decoded")

    # smooth cloud cover + cloud base/top so they don't step between cells
    _smooth_surface(fields, ("lcdc", "mcdc", "hcdc"), smooth_passes, pressure=False)
    _smooth_surface(fields, ("p_lcb", "p_lct", "p_mcb", "p_mct",
                             "p_hcb", "p_hct"), smooth_passes, pressure=True)

    log(f"wxfetch: GFS decoded surface={sorted(fields.surface)} "
        f"levels={ {k: len(v) for k, v in fields.levels.items()} }")
    return fields


# --------------------------------------------------------------------------- #
# Clouds with real geometry + surface extras
# --------------------------------------------------------------------------- #
def pres_to_alt_m(pa: float) -> float:
    if pa is None or pa == WX_UNDEF or pa != pa or pa <= 0:
        return WX_UNDEF
    return 44330.0 * (1.0 - (pa / 101325.0) ** 0.1903)


# conventional fallback bands (m) and type, used when GFS base/top is absent
_FALLBACK = {"low": (1, 600.0, 2000.0), "mid": (2, 2000.0, 6000.0),
             "high": (3, 6000.0, 11000.0)}


def _band_deck(cover_pct, p_bot, p_top, which):
    cover = 0.0 if cover_pct in (None, WX_UNDEF) or cover_pct != cover_pct \
        else max(0.0, min(1.0, cover_pct / 100.0))
    if cover <= 0.01:
        return None
    _, fb_base, fb_top = _FALLBACK[which]
    base = pres_to_alt_m(p_bot)
    top = pres_to_alt_m(p_top)
    if base == WX_UNDEF:
        base = fb_base
    if top == WX_UNDEF or top <= base:
        top = max(base + 300.0, fb_top)
    return (base, top, cover)


def apply_gfs_clouds_extras(grid: Grid, fields: Fields, log=print) -> int:
    n = 0
    for pt in grid.points:
        s = lambda name: fields.sample_surface(name, pt.lat, pt.lon)  # noqa: E731
        decks = []
        for which, cc, pb, ptp in (
                ("low", "lcdc", "p_lcb", "p_lct"),
                ("mid", "mcdc", "p_mcb", "p_mct"),
                ("high", "hcdc", "p_hcb", "p_hct")):
            d = _band_deck(s(cc), s(pb), s(ptp), which)
            if d:
                decks.append(d)
        storm = storm_layer(pres_to_alt_m(s("p_ccb")), pres_to_alt_m(s("p_cct")))

        # cloud-type classification from condensate phase + CAPE: build this
        # point's vertical (altitude, liquid, ice) profile once.
        cape = s("cape")
        prof = []
        for lv in PRESSURE_LEVELS_HPA:
            a = fields.sample_level("gh", lv, pt.lat, pt.lon)
            if a == WX_UNDEF:
                continue
            lw = fields.sample_level("clwmr", lv, pt.lat, pt.lon)
            iw = fields.sample_level("icmr", lv, pt.lat, pt.lon)
            prof.append((a, max(0.0, 0.0 if lw == WX_UNDEF else lw),
                         max(0.0, 0.0 if iw == WX_UNDEF else iw)))

        def type_fn(base, top, cover, _prof=prof, _cape=cape):
            liq = ice = 0.0
            for a, lw, iw in _prof:
                if base - 200.0 <= a <= top + 200.0:
                    liq += lw
                    ice += iw
            c = WX_UNDEF if _cape != _cape else _cape
            return classify_cloud_type(base, cover, liq, ice,
                                       0.0 if c == WX_UNDEF else c,
                                       depth_m=top - base)

        pt.clouds = assemble_clouds(decks, storm, type_fn=type_fn)

        # give cumuliform layers real vertical development so X-Plane renders
        # rounded tops rather than thin flat plates
        for cl in pt.clouds:
            if cl.coverage <= 0.0:
                continue
            if cl.cloud_type >= 2.5:                       # Cb
                if cl.alt_top_m - cl.alt_base_m < 4000.0:
                    cl.alt_top_m = cl.alt_base_m + 4000.0
            elif cl.cloud_type >= 1.4:                     # cumuliform
                if cl.alt_top_m - cl.alt_base_m < 1500.0:
                    cl.alt_top_m = cl.alt_base_m + 1500.0

        vis = s("vis")
        pt.visibility_m = vis if vis not in (None, WX_UNDEF) and vis == vis else WX_UNDEF
        prate = s("prate")  # kg m-2 s-1 -> ~mm/hr -> 0..1 ratio (10 mm/hr ~ heavy)
        if prate not in (None, WX_UNDEF) and prate == prate:
            pt.precip_rate = max(0.0, min(1.0, prate * 3600.0 / 10.0))
        n += 1
    log(f"wxfetch: applied GFS clouds+extras to {n} points")
    return n
