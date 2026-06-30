"""Render-maps smoke test (matplotlib Agg, synthetic fields, no network)."""
import os
import sys
import tempfile

import numpy as np

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))

from wxfetch.grid import Fields


def test_render_maps_writes_pngs():
    try:
        import matplotlib  # noqa: F401
    except Exception:  # noqa: BLE001
        print("SKIP: matplotlib not installed")
        return
    from wxfetch.maps import render_maps

    lats = np.linspace(40.0, 50.0, 21)
    lons = np.linspace(-130.0, -120.0, 21)
    f = Fields(lats, lons)
    yy, xx = np.meshgrid(np.linspace(0, 100, 21), np.linspace(0, 100, 21), indexing="ij")
    f.add_surface("lcdc", yy)                 # gradient cloud cover
    f.add_surface("2t", 273.15 + xx / 5.0)    # gradient temp (K)
    f.add_surface("msl", 101325.0 + xx * 2)   # pressure
    for lev in (500,):
        f.add_level("u", lev, np.full((21, 21), 20.0))
        f.add_level("v", lev, np.full((21, 21), 10.0))
        f.add_level("t", lev, np.full((21, 21), 250.0))

    with tempfile.TemporaryDirectory() as d:
        out = render_maps(f, 40.0, -130.0, 50.0, -120.0, 45.0, -125.0, d, res=30)
        assert len(out) >= 4                  # cloud, temp, mslp, wind@500, temp@500
        for p in out:
            assert os.path.exists(p) and os.path.getsize(p) > 1000  # non-empty PNG
    print(f"PASS test_render_maps_writes_pngs ({len(out)} maps)")


if __name__ == "__main__":
    test_render_maps_writes_pngs()
