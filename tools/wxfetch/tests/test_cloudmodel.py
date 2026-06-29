"""Unit tests for the cloud-model core (profile -> decks -> 3 layers + storms)."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))

from wxfetch.cloudmodel import (CT_CIRRUS, CT_CUMULUS, CT_STRATUS, CT_CB,
                                assemble_clouds, classify_cloud_type,
                                cloud_type_for, profile_to_decks, storm_layer)
from wxfetch.writer import WX_UNDEF


def test_profile_single_deck():
    h = np.array([300, 800, 1300, 1800, 2300, 5000])
    c = np.array([0.0, 0.9, 0.8, 0.7, 0.0, 0.0])
    decks = profile_to_decks(h, c, thresh=0.1)
    assert len(decks) == 1
    base, top, cover = decks[0]
    assert abs(base - 800) < 1e-6 and abs(top - 1800) < 1e-6
    assert abs(cover - 0.9) < 1e-6


def test_profile_two_decks_separated():
    h = np.array([500, 1000, 1500, 4000, 5000, 6000])
    c = np.array([0.6, 0.6, 0.0, 0.0, 0.5, 0.5])
    decks = profile_to_decks(h, c, thresh=0.1)
    assert len(decks) == 2
    assert decks[0][0] == 500 and decks[1][1] == 6000


def test_profile_unsorted_input():
    h = np.array([6000, 1000, 500, 5000, 1500, 4000])
    c = np.array([0.5, 0.6, 0.6, 0.5, 0.0, 0.0])
    decks = profile_to_decks(h, c, thresh=0.1)
    # equivalent to the sorted two-deck case
    assert len(decks) == 2


def test_storm_layer_requires_depth():
    assert storm_layer(WX_UNDEF, WX_UNDEF) is None
    assert storm_layer(800, 2000) is None          # only 1200 m deep
    s = storm_layer(800, 11000)
    assert s is not None and s.cloud_type == CT_CB
    assert s.alt_base_m == 800 and s.alt_top_m == 11000


def test_assemble_caps_at_three_and_keeps_storm():
    decks = [(300, 800, 0.9), (1000, 2000, 0.8), (3000, 5000, 0.7), (7000, 9000, 0.6)]
    storm = storm_layer(600, 12000)
    out = assemble_clouds(decks, storm)
    assert len(out) == 3
    assert out[0].cloud_type == CT_CB              # storm kept, first
    # remaining two are the strongest decks by cover*thickness
    assert all(c.coverage > 0 for c in out)


def test_assemble_clear_when_empty():
    out = assemble_clouds([], None)
    assert len(out) == 3 and all(c.coverage == 0.0 for c in out)


def test_ctype_by_altitude():
    # low+broken -> Cumulus(2), mid -> Stratus(1), high -> Cirrus(0)
    out = assemble_clouds([(300, 800, 0.5), (3000, 5000, 0.5), (8000, 10000, 0.5)])
    types = sorted(c.cloud_type for c in out)
    assert types == [CT_CIRRUS, CT_STRATUS, CT_CUMULUS]


def test_low_overcast_is_stratus():
    out = assemble_clouds([(400, 900, 0.95)])
    assert out[0].cloud_type == CT_STRATUS


def test_classify_ice_is_cirrus():
    t = classify_cloud_type(9000, 0.5, liquid=0.0, ice=1e-4, cape=0.0)
    assert t < 0.3                      # near Cirrus


def test_classify_liquid_stable_is_stratus():
    t = classify_cloud_type(1000, 0.95, liquid=1e-4, ice=0.0, cape=0.0)
    assert abs(t - CT_STRATUS) < 0.2


def test_classify_liquid_convective_is_cumulus():
    t = classify_cloud_type(1000, 0.4, liquid=1e-4, ice=0.0, cape=2500.0)
    assert t > 1.5                      # toward Cumulus


def test_classify_no_condensate_falls_back():
    t = classify_cloud_type(8000, 0.5, liquid=0.0, ice=0.0, cape=0.0)
    assert t == cloud_type_for(8000, 0.5)   # falls back to altitude heuristic


def test_assemble_type_fn_used():
    out = assemble_clouds([(400, 900, 0.5)], type_fn=lambda b, t, c: 2.0)
    assert out[0].cloud_type == 2.0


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
