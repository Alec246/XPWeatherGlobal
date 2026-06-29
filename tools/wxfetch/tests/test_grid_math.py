"""Unit tests for the meteorology + sampling core (no network / no GRIB)."""
import math
import os
import sys

import numpy as np

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))

from wxfetch.grid import (Fields, build_grid, cloud_bands, dewpoint_c,
                          wind_speed_dir)
from wxfetch.writer import WX_UNDEF


def test_dewpoint_saturated_equals_temp():
    # At 100% RH the dewpoint equals the temperature.
    assert abs(dewpoint_c(15.0, 100.0) - 15.0) < 0.05


def test_dewpoint_below_temp():
    d = dewpoint_c(20.0, 50.0)
    assert d < 20.0 and 8.0 < d < 12.0  # ~9.3 C


def test_wind_dir_from_north():
    spd, d = wind_speed_dir(0.0, -10.0)  # blowing toward south => from north
    assert abs(spd - 10.0) < 1e-6
    assert abs((d % 360.0) - 0.0) < 1e-6 or abs(d - 360.0) < 1e-6


def test_wind_dir_from_east():
    spd, d = wind_speed_dir(-10.0, 0.0)  # blowing toward west => from east
    assert abs(spd - 10.0) < 1e-6
    assert abs(d - 90.0) < 1e-6


def test_wind_dir_from_west():
    _, d = wind_speed_dir(10.0, 0.0)     # blowing toward east => from west
    assert abs(d - 270.0) < 1e-6


def test_cloud_bands_clear_vs_covered():
    low, mid, high = cloud_bands(0.0, 0.5, None)
    assert low.coverage == 0.0 and low.cloud_type == 0.0
    assert abs(mid.coverage - 0.5) < 1e-6 and mid.cloud_type == 1.0  # mid -> Stratus
    assert high.coverage == 0.0  # None -> 0


def test_fields_bilinear_center():
    lats = np.array([0.0, 10.0])
    lons = np.array([0.0, 10.0])
    arr = np.array([[0.0, 10.0], [20.0, 30.0]])
    f = Fields(lats, lons)
    f.add_surface("x", arr)
    # centre of the cell -> average of corners
    assert abs(f.sample_surface("x", 5.0, 5.0) - 15.0) < 1e-6
    # exact corner
    assert abs(f.sample_surface("x", 10.0, 10.0) - 30.0) < 1e-6


def test_fields_descending_lat():
    # ECMWF grids are usually north-to-south (descending latitude).
    lats = np.array([10.0, 0.0])
    lons = np.array([0.0, 10.0])
    arr = np.array([[20.0, 30.0],   # row 0 -> lat 10
                    [0.0, 10.0]])   # row 1 -> lat 0
    f = Fields(lats, lons)
    f.add_surface("x", arr)
    assert abs(f.sample_surface("x", 0.0, 0.0) - 0.0) < 1e-6
    assert abs(f.sample_surface("x", 10.0, 10.0) - 30.0) < 1e-6
    assert abs(f.sample_surface("x", 5.0, 5.0) - 15.0) < 1e-6


def test_build_grid_constant_field():
    lats = np.array([60.0, 30.0, 0.0])
    lons = np.array([-10.0, 0.0, 10.0])
    ones = np.ones((3, 3))
    f = Fields(lats, lons)
    for name in ("msl", "2t", "2d", "tp", "lcc", "mcc", "hcc", "swh", "mwd", "mwp"):
        f.add_surface(name, ones * 5.0)
    g = build_grid(f, 30.0, 0.0, 120.0, 5, 5)
    assert g.grid_w == 5 and g.grid_h == 5
    assert len(g.points) == 25
    # geometry sane: centre row/col near requested centre
    centre = g.points[2 * 5 + 2]
    assert abs(centre.lat - 30.0) < 1.0
    assert abs(centre.lon - 0.0) < 1.0
    # temp came from 2t=5K -> -268.15 C (sanity that conversion ran)
    assert centre.temp2m_c != WX_UNDEF


def test_build_grid_res_snaps_to_lattice_and_caps():
    from wxfetch.grid import build_grid_res
    lats = np.linspace(60.0, 30.0, 121)   # 0.25 deg
    lons = np.linspace(-140.0, -100.0, 161)
    f = Fields(lats, lons)
    for name in ("msl", "2t", "2d", "tp", "lcc", "mcc", "hcc", "swh", "mwd", "mwp"):
        f.add_surface(name, np.ones((121, 161)))
    for name in ("t", "u", "v", "gh", "r"):
        for lv in (1000, 925, 850, 700, 600, 500, 400, 300, 250, 200, 150, 100, 50):
            f.add_level(name, lv, np.ones((121, 161)))
    g = build_grid_res(f, 47.5, -122.3, 150.0, 0.25, max_n=64)
    # spacing equals the native resolution
    assert abs(g.dlat - 0.25) < 1e-9 and abs(g.dlon - 0.25) < 1e-9
    # origin snapped to the 0.25 lattice
    assert abs((g.lat0 / 0.25) - round(g.lat0 / 0.25)) < 1e-6
    assert abs((g.lon0 / 0.25) - round(g.lon0 / 0.25)) < 1e-6
    # per-axis cap respected
    assert g.grid_w <= 64 and g.grid_h <= 64
    assert len(g.points) == g.grid_w * g.grid_h


def test_jitter_deterministic_and_bounded():
    from wxfetch.grid import _jitter
    a1 = _jitter(3, 7, 0.4)
    a2 = _jitter(3, 7, 0.4)
    assert a1 == a2                              # deterministic (no shimmer)
    assert _jitter(3, 8, 0.4) != a1             # varies per cell
    for v in a1:
        assert -0.2 <= v <= 0.2                 # within +/- frac/2
    assert _jitter(3, 7, 0.0) == (0.0, 0.0)     # disabled


def test_build_grid_res_jitter_moves_points_off_lattice():
    from wxfetch.grid import build_grid_res
    lats = np.linspace(60.0, 30.0, 121)
    lons = np.linspace(-140.0, -100.0, 161)
    f = Fields(lats, lons)
    for name in ("msl", "2t", "2d", "tp", "lcc", "mcc", "hcc", "swh", "mwd", "mwp"):
        f.add_surface(name, np.ones((121, 161)))
    for name in ("t", "u", "v", "gh", "r"):
        for lv in (1000, 925, 850, 700, 600, 500, 400, 300, 250, 200, 150, 100, 50):
            f.add_level(name, lv, np.ones((121, 161)))
    g0 = build_grid_res(f, 47.5, -122.3, 100.0, 0.25, jitter_frac=0.0)
    gj = build_grid_res(f, 47.5, -122.3, 100.0, 0.25, jitter_frac=0.4)
    assert g0.grid_w == gj.grid_w and g0.grid_h == gj.grid_h
    # at least some points moved off the exact lattice
    moved = sum(1 for a, b in zip(g0.points, gj.points)
                if abs(a.lat - b.lat) > 1e-6 or abs(a.lon - b.lon) > 1e-6)
    assert moved > 0


def test_build_grid_res_cap_clamps_huge_area():
    from wxfetch.grid import build_grid_res
    lats = np.linspace(89.0, -89.0, 100)
    lons = np.linspace(-179.0, 179.0, 100)
    f = Fields(lats, lons)
    g = build_grid_res(f, 0.0, 0.0, 100000.0, 0.25, max_n=48)  # absurd radius
    assert g.grid_w == 48 and g.grid_h == 48


if __name__ == "__main__":
    import traceback
    failures = 0
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            try:
                fn()
                print(f"PASS {name}")
            except Exception:  # noqa: BLE001
                failures += 1
                print(f"FAIL {name}")
                traceback.print_exc()
    sys.exit(1 if failures else 0)
