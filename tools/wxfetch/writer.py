"""Binary writer for the .wxgrid format.

This MUST stay byte-compatible with src/wxgrid.h / src/wxgrid.c. The layout is
little-endian IEEE-754 float32 with a small uint16 header. See wxgrid.h for the
authoritative spec; tests/test_writer_roundtrip.py checks the two agree by
compiling and running the C reader.
"""
from __future__ import annotations

import struct
import time
from dataclasses import dataclass, field
from typing import List

# ---- constants mirroring wxgrid.h -----------------------------------------
MAGIC = b"WXGR"
VERSION = 1
WX_NUM_LEVELS = 13
WX_NUM_CLOUDS = 3
WX_UNDEF = -9999.0

# ECMWF IFS open-data pressure levels (hPa), ascending altitude as index grows.
PRESSURE_LEVELS_HPA = [1000, 925, 850, 700, 600, 500, 400, 300, 250, 200, 150, 100, 50]
assert len(PRESSURE_LEVELS_HPA) == WX_NUM_LEVELS


@dataclass
class Level:
    alt_m: float = WX_UNDEF
    temp_c: float = WX_UNDEF
    dewp_c: float = WX_UNDEF
    wind_spd_ms: float = WX_UNDEF
    wind_dir_deg: float = WX_UNDEF
    turb: float = 0.0


@dataclass
class Cloud:
    cloud_type: float = 0.0
    coverage: float = 0.0
    alt_base_m: float = 0.0
    alt_top_m: float = 0.0


@dataclass
class Point:
    lat: float = WX_UNDEF
    lon: float = WX_UNDEF
    ground_alt_m: float = 0.0
    pressure_sl_pa: float = WX_UNDEF
    temp2m_c: float = WX_UNDEF
    dewp2m_c: float = WX_UNDEF
    precip_rate: float = WX_UNDEF
    visibility_m: float = WX_UNDEF
    wave_height_m: float = WX_UNDEF
    wave_dir_deg: float = WX_UNDEF
    wave_length_m: float = WX_UNDEF
    levels: List[Level] = field(default_factory=lambda: [Level() for _ in range(WX_NUM_LEVELS)])
    clouds: List[Cloud] = field(default_factory=lambda: [Cloud() for _ in range(WX_NUM_CLOUDS)])


@dataclass
class Grid:
    grid_w: int
    grid_h: int
    lat0: float
    lon0: float
    dlat: float
    dlon: float
    points: List[Point]  # row-major, len == grid_w * grid_h
    gen_unixtime: float = field(default_factory=lambda: float(time.time()))


def _f(v) -> float:
    """Coerce to a finite float, mapping None/NaN to the undefined sentinel."""
    try:
        x = float(v)
    except (TypeError, ValueError):
        return WX_UNDEF
    if x != x:  # NaN
        return WX_UNDEF
    return x


def write_grid(grid: Grid, path: str) -> None:
    if len(grid.points) != grid.grid_w * grid.grid_h:
        raise ValueError("points length does not match grid_w*grid_h")

    with open(path, "wb") as fh:
        fh.write(MAGIC)
        fh.write(struct.pack("<HHHH", VERSION, WX_NUM_LEVELS, grid.grid_w, grid.grid_h))
        fh.write(struct.pack("<fffff",
                             grid.gen_unixtime, grid.lat0, grid.lon0, grid.dlat, grid.dlon))

        for pt in grid.points:
            vals = [
                pt.lat, pt.lon, pt.ground_alt_m,
                pt.pressure_sl_pa, pt.temp2m_c, pt.dewp2m_c, pt.precip_rate, pt.visibility_m,
                pt.wave_height_m, pt.wave_dir_deg, pt.wave_length_m,
            ]
            for lv in pt.levels:
                vals += [lv.alt_m, lv.temp_c, lv.dewp_c, lv.wind_spd_ms, lv.wind_dir_deg, lv.turb]
            for cl in pt.clouds:
                vals += [cl.cloud_type, cl.coverage, cl.alt_base_m, cl.alt_top_m]
            fh.write(struct.pack("<%df" % len(vals), *[_f(v) for v in vals]))
