"""Unit tests for the ICON cloud sampler + mapping (no network / no GRIB)."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))

from wxfetch.icon import IconClouds, apply_icon_clouds, latest_run
from wxfetch.grid import build_synthetic_grid
from wxfetch.writer import WX_UNDEF
from datetime import datetime, timezone


def test_latest_run_buckets_to_6h():
    r = latest_run(datetime(2024, 5, 1, 14, 30, tzinfo=timezone.utc), lag_hours=5)
    # 14:30 - 5h = 09:30 -> run bucket 06
    assert r.hour == 6 and r.day == 1


def test_to_deg_radians_vs_degrees():
    rad = np.array([0.0, 1.0, -1.0])          # radians (small) -> converted
    deg = np.array([0.0, 90.0, -45.0])        # degrees (large) -> unchanged
    assert abs(IconClouds._to_deg(rad, is_lon=False)[1] - np.degrees(1.0)) < 1e-9
    assert abs(IconClouds._to_deg(deg, is_lon=False)[1] - 90.0) < 1e-9


def test_nearest_neighbour_picks_closest_cell():
    # four cells around the globe; query near one of them
    clat = np.array([0.0, 0.0, 45.0, -45.0])
    clon = np.array([0.0, 90.0, 10.0, -170.0])
    fields = {"CLCL": np.array([10.0, 20.0, 80.0, 40.0]),
              "CLCM": np.array([0.0, 0.0, 50.0, 0.0]),
              "CLCH": np.array([0.0, 0.0, 0.0, 0.0])}
    ic = IconClouds(clat, clon, fields)
    s = ic.sample(44.0, 11.0)            # closest to the (45,10) cell
    assert abs(s["CLCL"] - 80.0) < 1e-9
    assert abs(s["CLCM"] - 50.0) < 1e-9


def test_longitude_wrap():
    clat = np.array([0.0, 0.0])
    clon = np.array([179.0, -179.0])     # both near the dateline
    ic = IconClouds(clat, clon, {"CLCL": np.array([11.0, 22.0])})
    # query at 180/-180 boundary should pick the truly nearest, not wrap wrong
    s = ic.sample(0.0, -179.5)
    assert abs(s["CLCL"] - 22.0) < 1e-9


def test_apply_icon_clouds_overwrites_layers():
    g = build_synthetic_grid(47.5, -122.3, 100.0, 3, 3)
    clat = np.array([47.5]); clon = np.array([-122.3])
    fields = {
        "CLCL": np.array([90.0]),   # percent
        "CLCM": np.array([0.0]),
        "CLCH": np.array([25.0]),
        "CEILING": np.array([450.0]),  # m -> low-cloud base
    }
    ic = IconClouds(clat, clon, fields)
    n = apply_icon_clouds(g, ic)
    assert n == len(g.points)
    low, mid, high = g.points[0].clouds
    assert abs(low.coverage - 0.90) < 1e-6
    assert low.cloud_type == 1.0                 # overcast low -> Stratus
    assert abs(low.alt_base_m - 450.0) < 1e-6   # ceiling used as base
    assert mid.coverage == 0.0 and mid.cloud_type == 0.0
    assert abs(high.coverage - 0.25) < 1e-6 and high.cloud_type == 0.0  # high -> Cirrus


if __name__ == "__main__":
    import traceback
    failures = 0
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            try:
                fn(); print(f"PASS {name}")
            except Exception:  # noqa: BLE001
                failures += 1; print(f"FAIL {name}"); traceback.print_exc()
    sys.exit(1 if failures else 0)
