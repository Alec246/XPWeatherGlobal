"""Unit tests for the GFS cloud/extras builder (no network / no GRIB)."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))

from wxfetch.gfs import apply_gfs_clouds_extras, pres_to_alt_m, latest_cycle
from wxfetch.grid import Fields
from wxfetch.writer import Grid, Point, WX_UNDEF
from wxfetch.cloudmodel import CT_CB
from datetime import datetime, timezone


def test_pres_to_alt_monotonic():
    a0 = pres_to_alt_m(101325.0)
    a5 = pres_to_alt_m(50000.0)
    a2 = pres_to_alt_m(20000.0)
    assert abs(a0) < 50           # sea level ~0 m
    assert a5 > 5000 and a2 > 11000
    assert pres_to_alt_m(WX_UNDEF) == WX_UNDEF
    assert pres_to_alt_m(0) == WX_UNDEF


def test_latest_cycle_buckets():
    c = latest_cycle(datetime(2024, 5, 1, 14, 30, tzinfo=timezone.utc), lag_hours=5)
    assert c.hour == 6  # 14:30-5h=09:30 -> cycle 06


def _grid_1pt(lat=40.0, lon=-100.0):
    return Grid(grid_w=1, grid_h=1, lat0=lat, lon0=lon, dlat=0.0, dlon=0.0,
                points=[Point(lat=lat, lon=lon)])


def _const_fields(lat, lon, **surface):
    lats = np.array([lat + 1, lat, lat - 1])
    lons = np.array([lon - 1, lon, lon + 1])
    f = Fields(lats, lons)
    for k, v in surface.items():
        f.add_surface(k, np.full((3, 3), v))
    return f


def test_gfs_clouds_real_base_top():
    g = _grid_1pt()
    # low deck 80% from 950 hPa (~540 m) to 800 hPa (~1950 m)
    f = _const_fields(40.0, -100.0,
                      lcdc=80.0, p_lcb=95000.0, p_lct=80000.0,
                      mcdc=0.0, hcdc=0.0, vis=12000.0, prate=0.0)
    apply_gfs_clouds_extras(g, f)
    low = max(g.points[0].clouds, key=lambda c: c.coverage)
    assert abs(low.coverage - 0.80) < 1e-6
    assert 300 < low.alt_base_m < 800        # ~540 m from 950 hPa
    assert 1500 < low.alt_top_m < 2300       # ~1950 m from 800 hPa
    assert g.points[0].visibility_m == 12000.0


def test_gfs_storm_from_convective():
    g = _grid_1pt()
    f = _const_fields(40.0, -100.0,
                      lcdc=20.0, p_lcb=95000.0, p_lct=90000.0,
                      mcdc=0.0, hcdc=0.0,
                      p_ccb=95000.0, p_cct=20000.0,   # ~540 m -> ~11800 m: deep
                      vis=8000.0, prate=0.0008)        # ~2.9 mm/hr
    apply_gfs_clouds_extras(g, f)
    types = [c.cloud_type for c in g.points[0].clouds]
    assert CT_CB in types
    assert 0.2 < g.points[0].precip_rate < 0.4   # 2.9 mm/hr /10 ~ 0.29


def test_gfs_ice_band_classified_cirrus():
    g = _grid_1pt()
    # a high deck with ICE condensate -> should classify toward Cirrus (~0)
    f = _const_fields(40.0, -100.0,
                      lcdc=0.0, mcdc=0.0, hcdc=70.0,
                      p_hcb=30000.0, p_hct=20000.0,   # ~9-11 km
                      vis=20000.0, prate=0.0, cape=0.0)
    for lv in (300, 250, 200):
        f.add_level("gh", lv, np.full((3, 3), {300: 9200, 250: 10400, 200: 11800}[lv]))
        f.add_level("clwmr", lv, np.full((3, 3), 0.0))
        f.add_level("icmr", lv, np.full((3, 3), 5e-5))
    apply_gfs_clouds_extras(g, f)
    deck = max(g.points[0].clouds, key=lambda c: c.coverage)
    assert deck.cloud_type < 0.4        # Cirrus-ish from ice phase


if __name__ == "__main__":
    import traceback
    fails = 0
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            try:
                fn(); print(f"PASS {name}")
            except Exception:  # noqa: BLE001
                fails += 1; print(f"FAIL {name}"); traceback.print_exc()
    sys.exit(1 if fails else 0)
