"""wxfetch CLI: download ECMWF Open Data and write a .wxgrid for the plugin.

    python -m wxfetch --lat 47.5 --lon -122.3 --radius-nm 250 --grid 9x9 \
        --out /path/to/weather.wxgrid [--step 0] [--dump-json out.json]

Exit code 0 on success, non-zero on failure (the plugin's downloader treats a
non-zero exit as "no data this cycle").
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
import warnings
from dataclasses import asdict

# cfgrib/xarray emit noisy Future/UserWarnings when merging multi-type GRIB;
# they're harmless for our use and would otherwise clutter wxfetch.log.
warnings.filterwarnings("ignore", category=FutureWarning)
warnings.filterwarnings("ignore", category=UserWarning, module=r"cfgrib.*")

from . import __version__
from .writer import Grid, write_grid


def _parse_grid(s: str):
    try:
        w, h = s.lower().split("x")
        return int(w), int(h)
    except Exception:
        raise argparse.ArgumentTypeError("grid must look like WxH, e.g. 9x9")


def _maybe_render_maps(args, fields, grid) -> None:
    if not args.maps:
        return
    try:
        from .maps import render_maps
        lat1 = grid.lat0 + grid.dlat * (grid.grid_h - 1)
        lon1 = grid.lon0 + grid.dlon * (grid.grid_w - 1)
        render_maps(fields, grid.lat0, grid.lon0, lat1, lon1,
                    args.lat, args.lon, args.maps)
    except Exception as exc:  # noqa: BLE001  (maps are optional)
        print(f"wxfetch: WARNING maps not rendered: {exc}", file=sys.stderr)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="wxfetch", description=__doc__)
    ap.add_argument("--lat", type=float, required=True)
    ap.add_argument("--lon", type=float, required=True)
    ap.add_argument("--radius-nm", type=float, default=250.0)
    ap.add_argument("--grid", type=_parse_grid, default=(9, 9),
                    help="fixed NxH grid (used only when --res-deg is 0)")
    ap.add_argument("--res-deg", type=float, default=0.0,
                    help="sample at this native resolution in degrees "
                         "(e.g. 0.25 for ECMWF open data); 0 = use --grid")
    ap.add_argument("--max-n", type=int, default=128,
                    help="cap on grid points per axis when --res-deg is set")
    ap.add_argument("--jitter", type=float, default=0.4,
                    help="offset sample points up to this fraction of a cell off "
                         "the lattice for organic (non-square) cloud edges; 0 = off")
    ap.add_argument("--oversample", type=int, default=2,
                    help="sample this many points per data cell per axis "
                         "(finer gradients, more points)")
    ap.add_argument("--cloud-smooth", type=int, default=1,
                    help="spatial smoothing passes for GFS cloud cover + base/top "
                         "(reduces stepping between cells); 0 = off")
    ap.add_argument("--out", required=True, help="output .wxgrid path")
    ap.add_argument("--step", type=int, default=0, help="forecast step (hours)")
    ap.add_argument("--model", choices=["gfs", "ecmwf"], default="gfs",
                    help="weather source: NOAA GFS (single source, real cloud "
                         "geometry; default) or ECMWF open data")
    ap.add_argument("--source", default="ecmwf", help="ecmwf-opendata source")
    ap.add_argument("--cloud-source", choices=["ecmwf", "icon", "icon3d"], default="ecmwf",
                    help="clouds from: ECMWF lcc/mcc/hcc; DWD ICON single-level "
                         "(cover + ceiling + storms); or ICON 3-D full profile "
                         "(model-level CLC + storms, heavy)")
    ap.add_argument("--cache-dir", default=None,
                    help="cache for ICON static files (coords/heights); "
                         "default: <out dir>/icon_cache")
    ap.add_argument("--maps", default=None,
                    help="also render color-coded overlay PNGs of every field to "
                         "this directory (needs matplotlib)")
    ap.add_argument("--synthetic", action="store_true",
                    help="skip download; write an ISA test grid (offline testing)")
    ap.add_argument("--dump-json", default=None, help="also write a JSON debug dump")
    ap.add_argument("--version", action="version", version=f"wxfetch {__version__}")
    args = ap.parse_args(argv)

    gw, gh = args.grid

    try:
        if args.synthetic:
            from .grid import build_synthetic_grid
            grid: Grid = build_synthetic_grid(args.lat, args.lon, args.radius_nm, gw, gh)
            write_grid(grid, args.out)
        elif args.model == "gfs":
            from .gfs import (download_gfs, build_gfs_fields,
                              apply_gfs_clouds_extras)
            from .grid import build_grid, build_grid_res
            with tempfile.TemporaryDirectory(prefix="wxfetch_") as tmp:
                gp = os.path.join(tmp, "gfs.grib2")
                download_gfs(gp, args.lat, args.lon, args.radius_nm, step=args.step)
                fields = build_gfs_fields(gp, smooth_passes=args.cloud_smooth)
                if args.res_deg > 0:
                    grid = build_grid_res(fields, args.lat, args.lon,
                                          args.radius_nm, args.res_deg, args.max_n,
                                          jitter_frac=args.jitter, oversample=args.oversample)
                else:
                    grid = build_grid(fields, args.lat, args.lon, args.radius_nm, gw, gh)
                apply_gfs_clouds_extras(grid, fields)
                _maybe_render_maps(args, fields, grid)
                write_grid(grid, args.out)
        else:
            # Imported here so --help / --synthetic work without GRIB libs installed.
            from .download import retrieve_all
            from .decode import build_fields
            from .grid import build_grid, build_grid_res
            with tempfile.TemporaryDirectory(prefix="wxfetch_") as tmp:
                paths = retrieve_all(tmp, step=args.step, source=args.source)
                fields = build_fields([paths.get("pl"), paths.get("sfc"), paths.get("wave")])
                if args.res_deg > 0:
                    grid = build_grid_res(fields, args.lat, args.lon,
                                          args.radius_nm, args.res_deg, args.max_n,
                                          jitter_frac=args.jitter, oversample=args.oversample)
                else:
                    grid = build_grid(fields, args.lat, args.lon, args.radius_nm, gw, gh)
                if args.cloud_source == "icon":
                    from .icon import download_icon_clouds, IconClouds, apply_icon_clouds
                    icon_paths = download_icon_clouds(tmp, step=args.step)
                    icon = IconClouds.from_paths(icon_paths)
                    apply_icon_clouds(grid, icon)
                elif args.cloud_source == "icon3d":
                    from .icon3d import apply_icon3d
                    cache = args.cache_dir or os.path.join(
                        os.path.dirname(os.path.abspath(args.out)) or ".", "icon_cache")
                    apply_icon3d(grid, tmp, cache, step=args.step)
                _maybe_render_maps(args, fields, grid)
                write_grid(grid, args.out)
    except Exception as exc:  # noqa: BLE001
        print(f"wxfetch: ERROR {exc}", file=sys.stderr)
        return 1

    print(f"wxfetch: wrote {args.out} ({grid.grid_w}x{grid.grid_h} grid, "
          f"{len(grid.points)} points)")
    if args.dump_json:
        with open(args.dump_json, "w") as fh:
            json.dump({"header": {k: getattr(grid, k) for k in
                                  ("grid_w", "grid_h", "lat0", "lon0", "dlat", "dlon",
                                   "gen_unixtime")},
                       "points": [asdict(p) for p in grid.points]}, fh, indent=2)
        print(f"wxfetch: wrote debug dump {args.dump_json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
