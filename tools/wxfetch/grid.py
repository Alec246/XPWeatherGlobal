"""Grid sampling and meteorological conversions.

This module is deliberately independent of GRIB/xarray: it consumes a `Fields`
object (plain numpy arrays + coordinate axes) so the math can be unit-tested
with synthetic data. decode.py builds `Fields` from real ECMWF GRIB; tests build
it by hand.
"""
from __future__ import annotations

import math
from typing import Dict, Optional, Tuple

import numpy as np

from .writer import (Cloud, Grid, Level, Point, PRESSURE_LEVELS_HPA,
                     WX_NUM_LEVELS, WX_UNDEF)

NM_PER_DEG_LAT = 60.0


# --------------------------------------------------------------------------- #
# Meteorology
# --------------------------------------------------------------------------- #
def dewpoint_c(temp_c: float, rh_pct: float) -> float:
    """Magnus-formula dewpoint from temperature (C) and relative humidity (%)."""
    if temp_c is None or rh_pct is None:
        return WX_UNDEF
    rh = max(1e-3, min(100.0, float(rh_pct))) / 100.0
    b, c = 17.625, 243.04
    gamma = math.log(rh) + (b * temp_c) / (c + temp_c)
    return (c * gamma) / (b - gamma)


def wind_speed_dir(u: float, v: float) -> Tuple[float, float]:
    """Return (speed m/s, direction FROM in degrees true) from u/v components."""
    speed = math.hypot(u, v)
    # Meteorological "from" direction.
    direction = (270.0 - math.degrees(math.atan2(v, u))) % 360.0
    return speed, direction


def cloud_bands(lcc: float, mcc: float, hcc: float) -> Tuple[Cloud, Cloud, Cloud]:
    """Map low/medium/high cloud cover fractions to three cloud layers with
    conventional altitude bands. cloud_type follows X-Plane's enum
    (0 Cirrus / 1 Stratus / 2 Cumulus / 3 Cb) via cloudmodel.cloud_type_for."""
    from .cloudmodel import cloud_type_for

    def band(cover, base, top):
        cover = 0.0 if cover is None or cover != cover else max(0.0, min(1.0, float(cover)))
        return Cloud(cloud_type=cloud_type_for(base, cover) if cover > 0.01 else 0.0,
                     coverage=cover, alt_base_m=base, alt_top_m=top)
    low = band(lcc, 600.0, 2000.0)
    mid = band(mcc, 2000.0, 6000.0)
    high = band(hcc, 6000.0, 11000.0)
    return low, mid, high


# --------------------------------------------------------------------------- #
# Field container with bilinear sampling
# --------------------------------------------------------------------------- #
class Fields:
    """Holds 2-D fields on a shared lat/lon grid and bilinearly samples them.

    lats: 1-D array (any monotonic order). lons: 1-D array in [-180,180] or
    [0,360]; sampling normalises the query longitude to match.
    """

    def __init__(self, lats: np.ndarray, lons: np.ndarray):
        self.lats = np.asarray(lats, dtype=float)
        self.lons = np.asarray(lons, dtype=float)
        self._lon_0_360 = bool(self.lons.min() >= 0.0 and self.lons.max() > 180.0)
        # store with ascending axes for searchsorted; remember reversal
        self._lat_inc = self.lats[0] <= self.lats[-1]
        self._lat_axis = self.lats if self._lat_inc else self.lats[::-1]
        self.surface: Dict[str, np.ndarray] = {}
        self.levels: Dict[str, Dict[int, np.ndarray]] = {}

    def add_surface(self, name: str, arr: np.ndarray) -> None:
        self.surface[name] = np.asarray(arr, dtype=float)

    def add_level(self, name: str, level_hpa: int, arr: np.ndarray) -> None:
        self.levels.setdefault(name, {})[int(level_hpa)] = np.asarray(arr, dtype=float)

    # -- internal helpers --
    def _norm_lon(self, lon: float) -> float:
        if self._lon_0_360:
            return lon % 360.0
        return ((lon + 180.0) % 360.0) - 180.0

    def _bilinear(self, arr: np.ndarray, lat: float, lon: float) -> float:
        if arr is None:
            return WX_UNDEF
        a = arr if self._lat_inc else arr[::-1, :]
        lat_axis = self._lat_axis
        lon = self._norm_lon(lon)

        i = np.clip(np.searchsorted(lat_axis, lat) - 1, 0, len(lat_axis) - 2)
        j = np.clip(np.searchsorted(self.lons, lon) - 1, 0, len(self.lons) - 2)
        y0, y1 = lat_axis[i], lat_axis[i + 1]
        x0, x1 = self.lons[j], self.lons[j + 1]
        ty = 0.0 if y1 == y0 else (lat - y0) / (y1 - y0)
        tx = 0.0 if x1 == x0 else (lon - x0) / (x1 - x0)
        ty = min(1.0, max(0.0, ty))
        tx = min(1.0, max(0.0, tx))
        v00, v01 = a[i, j], a[i, j + 1]
        v10, v11 = a[i + 1, j], a[i + 1, j + 1]
        val = (v00 * (1 - tx) * (1 - ty) + v01 * tx * (1 - ty)
               + v10 * (1 - tx) * ty + v11 * tx * ty)
        return float(val)

    def sample_surface(self, name: str, lat: float, lon: float) -> float:
        return self._bilinear(self.surface.get(name), lat, lon)

    def sample_level(self, name: str, level_hpa: int, lat: float, lon: float) -> float:
        d = self.levels.get(name)
        if not d or level_hpa not in d:
            return WX_UNDEF
        return self._bilinear(d[level_hpa], lat, lon)


# --------------------------------------------------------------------------- #
# Build the output grid
# --------------------------------------------------------------------------- #
# Standard-atmosphere geopotential height (m) for each PRESSURE_LEVELS_HPA entry,
# used as a fallback altitude when the geopotential-height field gh is missing so
# wind/temperature layers still apply at roughly the right altitude.
STD_ALT_M = [110, 762, 1457, 3012, 4206, 5574, 7185, 9164,
             10363, 11784, 13608, 16180, 20576]
assert len(STD_ALT_M) == len(PRESSURE_LEVELS_HPA)


def _k_to_c(k: float) -> float:
    return WX_UNDEF if k is None or k != k or k == WX_UNDEF else k - 273.15


def build_point(fields: Fields, lat: float, lon: float) -> Point:
    pt = Point(lat=lat, lon=lon)

    # surface
    pt.pressure_sl_pa = fields.sample_surface("msl", lat, lon)
    pt.temp2m_c = _k_to_c(fields.sample_surface("2t", lat, lon))
    pt.dewp2m_c = _k_to_c(fields.sample_surface("2d", lat, lon))

    tp = fields.sample_surface("tp", lat, lon)  # accumulated precip (m)
    pt.precip_rate = WX_UNDEF if tp == WX_UNDEF else max(0.0, min(1.0, tp * 1000.0))

    pt.wave_height_m = fields.sample_surface("swh", lat, lon)
    pt.wave_dir_deg = fields.sample_surface("mwd", lat, lon)
    mwp = fields.sample_surface("mwp", lat, lon)  # mean wave period (s)
    pt.wave_length_m = WX_UNDEF if mwp == WX_UNDEF else 9.81 * mwp * mwp / (2.0 * math.pi)

    pt.visibility_m = WX_UNDEF  # not in open-data; plugin fills a default

    # profile levels
    for idx, lev in enumerate(PRESSURE_LEVELS_HPA):
        L = pt.levels[idx]
        gh = fields.sample_level("gh", lev, lat, lon)   # geopotential height (m)
        t = fields.sample_level("t", lev, lat, lon)
        r = fields.sample_level("r", lev, lat, lon)
        u = fields.sample_level("u", lev, lat, lon)
        v = fields.sample_level("v", lev, lat, lon)
        # Fall back to a standard-atmosphere altitude if gh is unavailable, so a
        # layer with real winds isn't dropped just because its height is missing.
        L.alt_m = gh if gh != WX_UNDEF else float(STD_ALT_M[idx])
        L.temp_c = _k_to_c(t)
        if t != WX_UNDEF and r != WX_UNDEF:
            L.dewp_c = dewpoint_c(t - 273.15, r)
        if u != WX_UNDEF and v != WX_UNDEF:
            spd, dir_ = wind_speed_dir(u, v)
            L.wind_spd_ms, L.wind_dir_deg = spd, dir_
        L.turb = 0.0

    # clouds
    low, mid, high = cloud_bands(
        fields.sample_surface("lcc", lat, lon),
        fields.sample_surface("mcc", lat, lon),
        fields.sample_surface("hcc", lat, lon),
    )
    pt.clouds = [low, mid, high]
    return pt


def build_grid(fields: Fields, center_lat: float, center_lon: float,
               radius_nm: float, grid_w: int, grid_h: int) -> Grid:
    """Build a regular grid of Points centred on (center_lat, center_lon)
    spanning +/- radius_nm in each direction."""
    half_deg_lat = radius_nm / NM_PER_DEG_LAT
    coslat = max(0.2, math.cos(math.radians(center_lat)))
    half_deg_lon = radius_nm / (NM_PER_DEG_LAT * coslat)

    lat0 = center_lat - half_deg_lat
    lon0 = center_lon - half_deg_lon
    dlat = (2 * half_deg_lat) / (grid_h - 1) if grid_h > 1 else 0.0
    dlon = (2 * half_deg_lon) / (grid_w - 1) if grid_w > 1 else 0.0

    points = []
    for r in range(grid_h):
        for c in range(grid_w):
            lat = lat0 + dlat * r
            lon = lon0 + dlon * c
            points.append(build_point(fields, lat, lon))

    return Grid(grid_w=grid_w, grid_h=grid_h, lat0=lat0, lon0=lon0,
                dlat=dlat, dlon=dlon, points=points)


def _jitter(r: int, c: int, frac: float):
    """Deterministic per-cell offset in [-frac/2, +frac/2] (two independent
    components). Deterministic so the grid is stable between refreshes (no
    shimmering), but breaks the axis-aligned lattice so cloud boundaries look
    organic instead of square."""
    if frac <= 0.0:
        return 0.0, 0.0
    h = ((r * 73856093) ^ (c * 19349663)) & 0xFFFFFFFF
    a = ((h % 1000) / 1000.0) - 0.5
    b = (((h // 1000) % 1000) / 1000.0) - 0.5
    return a * frac, b * frac


def build_grid_res(fields: Fields, center_lat: float, center_lon: float,
                   radius_nm: float, res_deg: float, max_n: int = 64,
                   jitter_frac: float = 0.0, oversample: int = 1) -> Grid:
    """Build a grid near the data's native resolution. spacing = res_deg /
    oversample. Points are optionally jittered off the lattice (jitter_frac of a
    cell) so X-Plane's per-report cells don't form visible squares; bilinear
    sampling between data nodes then yields smooth gradients. Counts per axis are
    capped at max_n. With ECMWF/GFS use res_deg=0.25."""
    eff = res_deg / max(1, int(oversample))
    half_lat = radius_nm / NM_PER_DEG_LAT
    coslat = max(0.2, math.cos(math.radians(center_lat)))
    half_lon = radius_nm / (NM_PER_DEG_LAT * coslat)

    lat0 = math.floor((center_lat - half_lat) / eff) * eff
    lon0 = math.floor((center_lon - half_lon) / eff) * eff

    nlat = int(math.floor((2 * half_lat) / eff)) + 1
    nlon = int(math.floor((2 * half_lon) / eff)) + 1
    nlat = max(1, min(nlat, max_n))
    nlon = max(1, min(nlon, max_n))

    points = []
    for r in range(nlat):
        for c in range(nlon):
            jlat, jlon = _jitter(r, c, jitter_frac)
            points.append(build_point(fields,
                                      lat0 + eff * r + jlat * eff,
                                      lon0 + eff * c + jlon * eff))

    return Grid(grid_w=nlon, grid_h=nlat, lat0=lat0, lon0=lon0,
                dlat=eff, dlon=eff, points=points)


def build_synthetic_grid(center_lat: float, center_lon: float,
                         radius_nm: float, grid_w: int, grid_h: int) -> Grid:
    """Produce a self-consistent ISA-like grid (no network) for offline testing
    of the plugin's injection path: standard temperature lapse, a westerly jet
    that peaks near 250 hPa, and a broken mid-level cloud deck."""
    half_deg_lat = radius_nm / NM_PER_DEG_LAT
    coslat = max(0.2, math.cos(math.radians(center_lat)))
    half_deg_lon = radius_nm / (NM_PER_DEG_LAT * coslat)
    lat0 = center_lat - half_deg_lat
    lon0 = center_lon - half_deg_lon
    dlat = (2 * half_deg_lat) / (grid_h - 1) if grid_h > 1 else 0.0
    dlon = (2 * half_deg_lon) / (grid_w - 1) if grid_w > 1 else 0.0

    points = []
    for r in range(grid_h):
        for c in range(grid_w):
            lat = lat0 + dlat * r
            lon = lon0 + dlon * c
            p = Point(lat=lat, lon=lon, ground_alt_m=0.0)
            p.pressure_sl_pa = 101325.0
            p.temp2m_c = 15.0
            p.dewp2m_c = 9.0
            p.precip_rate = 0.0
            p.visibility_m = WX_UNDEF
            p.wave_height_m = 1.0
            p.wave_dir_deg = 270.0
            p.wave_length_m = 60.0
            for idx, alt in enumerate(STD_ALT_M):
                t = max(-56.5, 15.0 - 6.5 * (alt / 1000.0))
                # westerly jet, strongest near ~10 km
                spd = 10.0 + 60.0 * math.exp(-((alt - 10363.0) / 4000.0) ** 2)
                p.levels[idx] = Level(alt_m=float(alt), temp_c=t, dewp_c=t - 6.0,
                                      wind_spd_ms=spd, wind_dir_deg=270.0, turb=0.0)
            p.clouds = [Cloud(0.0, 0.0, 0.0, 0.0),
                        Cloud(2.0, 0.5, 2000.0, 6000.0),
                        Cloud(0.0, 0.0, 0.0, 0.0)]
            points.append(p)

    return Grid(grid_w=grid_w, grid_h=grid_h, lat0=lat0, lon0=lon0,
                dlat=dlat, dlon=dlon, points=points)
