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

# X-Plane cloud_type float enum (per sim/weather/aircraft/cloud_type):
#   0 = Cirrus, 1 = Stratus, 2 = Cumulus, 3 = Cumulonimbus. Intermediate
#   (fractional) values blend types.
CT_CIRRUS  = 0.0
CT_STRATUS = 1.0
CT_CUMULUS = 2.0
CT_CB      = 3.0

Deck = Tuple[float, float, float]  # (base_m, top_m, coverage 0..1)


def cloud_type_for(base_m: float, cover: float = 1.0) -> float:
    """Pick a cloud_type from base altitude and coverage:
      - high cloud (>= 6 km)            -> Cirrus
      - mid cloud (2-6 km)              -> Stratus (layered alto deck)
      - low cloud (< 2 km): overcast    -> Stratus, broken/scattered -> Cumulus
    Convective Cb is set separately by storm_layer."""
    if base_m >= 6000.0:
        return CT_CIRRUS
    if base_m >= 2000.0:
        return CT_STRATUS
    return CT_STRATUS if (cover is not None and cover >= 0.85) else CT_CUMULUS


def classify_cloud_type(base_m: float, cover: float,
                        liquid: float, ice: float, cape: float,
                        depth_m: float = 0.0) -> float:
    """Blended cloud_type (0..2) from cloud condensate phase + instability +
    vertical depth.

    - ice-dominated condensate          -> toward Cirrus (0)
    - liquid + unstable (CAPE), deep, or broken -> toward Cumulus (2, rounded)
    - liquid + stable / shallow / overcast      -> Stratus (1, flat)
    Returns a fractional value (the enum is blendable). Convective Cb (3) is set
    separately by storm_layer. Falls back to cloud_type_for when no condensate
    info is available.
    """
    total = (liquid or 0.0) + (ice or 0.0)
    if total < 1e-9:
        return cloud_type_for(base_m, cover)
    ice_frac = (ice or 0.0) / total
    cape_norm = max(0.0, min(1.0, (cape or 0.0) / 1500.0))
    broken = max(0.0, min(1.0, (0.9 - cover) / 0.9)) if base_m < 4000.0 else 0.0
    depth_norm = max(0.0, min(1.0, (depth_m - 500.0) / 2000.0))  # deep -> cumuliform
    cumulus_tend = max(0.0, min(1.0,
                               0.45 * cape_norm + 0.40 * depth_norm + 0.25 * broken))
    rem = 1.0 - ice_frac                      # non-ice share
    stratus_w = rem * (1.0 - cumulus_tend)
    cumulus_w = rem * cumulus_tend
    # weighted average over enum values (Cirrus 0, Stratus 1, Cumulus 2)
    return CT_STRATUS * stratus_w + CT_CUMULUS * cumulus_w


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
    return Cloud(cloud_type=CT_CB, coverage=cover,
                 alt_base_m=max(0.0, float(hbas_con)), alt_top_m=float(htop_con))


def _deck_score(c: Cloud) -> float:
    return c.coverage * max(100.0, c.alt_top_m - c.alt_base_m)


def merge_decks(decks: List[Deck], gap_m: float = 200.0) -> List[Deck]:
    """Merge decks that overlap or are separated by less than gap_m into a single
    continuous deck (base=min, top=max, coverage=max). This collapses a deep
    cloud reported across adjacent bands into one realistic layer and avoids
    stacking overlapping layers (which X-Plane would render twice)."""
    if not decks:
        return []
    ordered = sorted(decks, key=lambda d: d[0])
    merged: List[Deck] = [ordered[0]]
    for b, t, cov in ordered[1:]:
        pb, pt, pc = merged[-1]
        if b <= pt + gap_m:                      # overlaps / abuts the previous
            merged[-1] = (min(pb, b), max(pt, t), max(pc, cov))
        else:
            merged.append((b, t, cov))
    return merged


def assemble_clouds(decks: List[Deck], storm: Optional[Cloud] = None,
                    type_fn=None, gap_m: float = 200.0) -> List[Cloud]:
    """Reduce decks (+ optional storm) to exactly 3 X-Plane cloud layers.

    Selection: merge overlapping/adjacent decks; if a storm is present, drop any
    deck wholly inside its vertical extent (the Cb owns that column) and give the
    storm a guaranteed slot; fill the remaining slots with the decks of greatest
    coverage x thickness; pad with clear layers and order bottom-to-top.

    type_fn(base, top, cover) -> float lets the caller assign cloud_type (e.g.
    from condensate phase); defaults to the altitude/coverage heuristic.
    """
    tf = type_fn or (lambda b, t, cov: cloud_type_for(b, cov))
    decks = merge_decks(decks, gap_m)

    if storm is not None:
        sb, st = storm.alt_base_m, storm.alt_top_m
        decks = [d for d in decks
                 if not (d[0] >= sb - 200.0 and d[1] <= st + 200.0)]

    clouds = [Cloud(cloud_type=tf(b, t, cov), coverage=cov,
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

    # tidy: active layers bottom-to-top, clear layers last
    out.sort(key=lambda c: (c.coverage <= 0.0, c.alt_base_m))
    return out[:3]
