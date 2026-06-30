"""Render color-coded overlay maps of the GRIB fields to PNG images.

X-Plane 12 runs Vulkan/Metal for most users, where plugins can't draw smooth
OpenGL heatmaps in-sim. So the high-quality, backend-independent way to "see the
data on a map" is to render proper images here (matplotlib) - one per field, with
a color scale, lat/lon axes and the aircraft marker - which the plugin can open.

This module is optional: it's only imported when --maps is requested, and the
caller treats an ImportError (no matplotlib) as a soft warning.
"""
from __future__ import annotations

import os
from typing import Callable, List, NamedTuple

import numpy as np

from .grid import Fields
from .writer import WX_UNDEF


class Overlay(NamedTuple):
    key: str
    title: str
    units: str
    cmap: str
    value: Callable[[float, float], float]


def _kt(ms):
    return ms * 1.943844 if ms != WX_UNDEF else WX_UNDEF


def _overlays(fields: Fields) -> List[Overlay]:
    from .gfs import pres_to_alt_m  # local import (only used if cloud-pres present)
    S = fields.surface
    L = fields.levels
    ov: List[Overlay] = []

    def s(name):
        return lambda la, lo: fields.sample_surface(name, la, lo)

    def k2c(name):
        return lambda la, lo: (lambda v: v - 273.15 if v != WX_UNDEF else WX_UNDEF)(
            fields.sample_surface(name, la, lo))

    if "lcdc" in S:
        ov.append(Overlay("cloud_low", "Low cloud cover", "%", "Blues", s("lcdc")))
    if "mcdc" in S:
        ov.append(Overlay("cloud_mid", "Mid cloud cover", "%", "Blues", s("mcdc")))
    if "hcdc" in S:
        ov.append(Overlay("cloud_high", "High cloud cover", "%", "Blues", s("hcdc")))
    if "lcc" in S:
        ov.append(Overlay("cloud_low", "Low cloud cover", "0-1", "Blues", s("lcc")))
    if "mcc" in S:
        ov.append(Overlay("cloud_mid", "Mid cloud cover", "0-1", "Blues", s("mcc")))
    if "hcc" in S:
        ov.append(Overlay("cloud_high", "High cloud cover", "0-1", "Blues", s("hcc")))

    if "p_lcb" in S:
        ov.append(Overlay("cloud_base_low", "Low cloud base", "m MSL", "viridis",
                          lambda la, lo: pres_to_alt_m(fields.sample_surface("p_lcb", la, lo))))
    if "p_lct" in S:
        ov.append(Overlay("cloud_top_low", "Low cloud top", "m MSL", "viridis",
                          lambda la, lo: pres_to_alt_m(fields.sample_surface("p_lct", la, lo))))

    if "msl" in S:
        ov.append(Overlay("mslp", "Mean sea-level pressure", "hPa", "viridis",
                          lambda la, lo: (lambda v: v / 100.0 if v != WX_UNDEF else WX_UNDEF)(
                              fields.sample_surface("msl", la, lo))))
    if "2t" in S:
        ov.append(Overlay("temp2m", "2 m temperature", "C", "coolwarm", k2c("2t")))
    if "2d" in S:
        ov.append(Overlay("dewp2m", "2 m dewpoint", "C", "coolwarm", k2c("2d")))
    if "vis" in S:
        ov.append(Overlay("visibility", "Visibility", "km", "cividis",
                          lambda la, lo: (lambda v: v / 1000.0 if v != WX_UNDEF else WX_UNDEF)(
                              fields.sample_surface("vis", la, lo))))
    if "prate" in S:
        ov.append(Overlay("precip", "Precip rate", "mm/hr", "GnBu",
                          lambda la, lo: (lambda v: v * 3600.0 if v != WX_UNDEF else WX_UNDEF)(
                              fields.sample_surface("prate", la, lo))))
    if "cape" in S:
        ov.append(Overlay("cape", "CAPE", "J/kg", "hot_r", s("cape")))

    for lev in (925, 700, 500, 250):
        if "u" in L and lev in L["u"] and "v" in L and lev in L["v"]:
            ov.append(Overlay(f"wind_{lev}", f"Wind speed {lev} hPa", "kt", "plasma",
                              (lambda lv: lambda la, lo: _kt(
                                  np.hypot(fields.sample_level("u", lv, la, lo),
                                           fields.sample_level("v", lv, la, lo))))(lev)))
        if "t" in L and lev in L["t"]:
            ov.append(Overlay(f"temp_{lev}", f"Temperature {lev} hPa", "C", "coolwarm",
                              (lambda lv: lambda la, lo: (lambda v: v - 273.15 if v != WX_UNDEF else WX_UNDEF)(
                                  fields.sample_level("t", lv, la, lo)))(lev)))
    return ov


def render_maps(fields: Fields, lat0: float, lon0: float, lat1: float, lon1: float,
                ac_lat: float, ac_lon: float, out_dir: str,
                res: int = 140, log=print) -> List[str]:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    os.makedirs(out_dir, exist_ok=True)
    lo_a, hi_a = sorted((lat0, lat1))
    lo_o, hi_o = sorted((lon0, lon1))
    lats = np.linspace(lo_a, hi_a, res)
    lons = np.linspace(lo_o, hi_o, res)

    written: List[str] = []
    for ov in _overlays(fields):
        Z = np.empty((res, res))
        for j, la in enumerate(lats):
            for i, lo in enumerate(lons):
                Z[j, i] = ov.value(la, lo)
        Z = np.where((Z == WX_UNDEF) | ~np.isfinite(Z), np.nan, Z)
        if np.all(np.isnan(Z)):
            continue

        fig, ax = plt.subplots(figsize=(6.2, 5.0), dpi=110)
        im = ax.imshow(Z, origin="lower", extent=[lo_o, hi_o, lo_a, hi_a],
                       aspect="auto", cmap=ov.cmap, interpolation="bilinear")
        ax.plot(ac_lon, ac_lat, marker="^", color="red", ms=11,
                markeredgecolor="black", label="aircraft")
        ax.set_title(f"{ov.title}  [{ov.units}]")
        ax.set_xlabel("longitude"); ax.set_ylabel("latitude")
        ax.grid(alpha=0.25)
        fig.colorbar(im, ax=ax, shrink=0.85)
        path = os.path.join(out_dir, ov.key + ".png")
        fig.savefig(path, bbox_inches="tight")
        plt.close(fig)
        written.append(path)

    log(f"wxfetch: wrote {len(written)} overlay map(s) to {out_dir}")
    return written
