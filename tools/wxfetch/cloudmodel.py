"""Cloud-model helpers shared by the ICON cloud paths.

Pure functions (numpy only) so they can be unit-tested without network/GRIB:
  - profile_to_decks: turn a vertical cloud-cover profile into discrete decks
  - storm_layer:      build a convective (Cb) layer from convective base/top
  - assemble_clouds:  reduce decks (+ optional storm) to X-Plane's 3 layers

X-Plane only ever accepts 3 cloud layers, so the job is to pick the 3 most
significant decks with REAL base/top/coverage instead of fixed bands.
"""
from __future__ import annotations

from typing import List, Optional, Tuple

import numpy as np

from .writer import Cloud, WX_UNDEF

# X-Plane cloud_type float enum. NOTE: the SDK documents cloud_type only as a
# "float enum" without values - these are best-effort and should be checked
# against DataRefs.txt and tuned in-sim.
CT_CLEAR = 0.0
CT_LOW   = 1.0   # cumuliform / low
CT_MID   = 2.0   # stratiform / mid
CT_HIGH  = 3.0   # cirriform / high
CT_STORM = 4.0   # cumulonimbus / convective

Deck = Tuple[float, float, float]  # (base_m, top_m, coverage 0..1)


def ctype_for_base(base_m: float) -> float:
    if base_m < 2000.0:
        return CT_LOW
    if base_m < 6000.0:
        return CT_MID
    return CT_HIGH


def profile_to_decks(heights_m, clc_frac, thresh: float = 0.10) -> List[Deck]:
    """Group a vertical cloud-cover profile into contiguous decks.

    heights_m / clc_frac are aligned arrays (any order); clc_frac is a fraction
    0..1. A deck is a run of adjacent levels with cover >= thresh; its coverage
    is the max in the run and its base/top are the run's height bounds.
    """
    h = np.asarray(heights_m, dtype=float)
    c = np.asarray(clc_frac, dtype=float)
    if h.size == 0:
        return []
    order = np.argsort(h)           # ascending altitude
    h = h[order]
    c = c[order]

    decks: List[Deck] = []
    i, n = 0, h.size
    while i < n:
        if c[i] >= thresh and np.isfinite(c[i]):
            j = i
            cover = c[i]
            while j + 1 < n and c[j + 1] >= thresh and np.isfinite(c[j + 1]):
                j += 1
                cover = max(cover, c[j])
            base = float(h[i])
            top = float(h[j])
            if top <= base:
                top = base + 100.0   # single-level deck -> give it a little depth
            decks.append((base, top, float(min(1.0, max(0.0, cover)))))
            i = j + 1
        else:
            i += 1
    return decks


def storm_layer(hbas_con: float, htop_con: float,
                min_depth_m: float = 3000.0, cover: float = 0.95) -> Optional[Cloud]:
    """Build a convective Cb layer from convective base/top heights (m MSL),
    or None if there's no significant convection."""
    for v in (hbas_con, htop_con):
        if v is None or v == WX_UNDEF or v != v:   # None / sentinel / NaN
            return None
    if htop_con - hbas_con < min_depth_m:
        return None
    return Cloud(cloud_type=CT_STORM, coverage=cover,
                 alt_base_m=max(0.0, float(hbas_con)), alt_top_m=float(htop_con))


def _deck_score(c: Cloud) -> float:
    return c.coverage * max(100.0, c.alt_top_m - c.alt_base_m)


def assemble_clouds(decks: List[Deck], storm: Optional[Cloud] = None) -> List[Cloud]:
    """Reduce decks (+ optional storm) to exactly 3 X-Plane cloud layers.

    The storm always keeps a slot; remaining slots go to the decks with the
    greatest coverage x thickness. Empty slots are returned as clear layers.
    """
    clouds = [Cloud(cloud_type=ctype_for_base(b), coverage=cov,
                    alt_base_m=b, alt_top_m=t) for (b, t, cov) in decks]
    clouds.sort(key=_deck_score, reverse=True)

    out: List[Cloud] = []
    if storm is not None:
        out.append(storm)
    for c in clouds:
        if len(out) >= 3:
            break
        out.append(c)
    while len(out) < 3:
        out.append(Cloud())   # clear
    return out[:3]
