# ECMWF Live Weather for X-Plane 12

Inject real **ECMWF Open Data** forecasts into X-Plane 12's weather engine at the
full resolution the SDK exposes — vertical profiles of wind, temperature and
dewpoint, cloud layers, surface pressure/precip and sea state — across a grid of
sample points and airports around the aircraft.

ECMWF Open Data is free IFS forecast data (0.25°), licensed **CC-BY-4.0**:
<https://www.ecmwf.int/en/forecasts/datasets/open-data>

> Requires **X-Plane 12.1.0+**. The weather-set API (`XPLMSetWeatherAtLocation`/
> `…AtAirport`) lives at the SDK's `XPLM420` feature level and is documented by
> Laminar as *experimental*; this plugin uses it as intended (main thread,
> pre-flight loop).

## How it works

```
ECMWF Open Data (GRIB2)
        │  ecmwf-opendata download
        ▼
tools/wxfetch  (Python sidecar)
   download → cfgrib decode → sample grid → write weather.wxgrid (binary)
        │
        ▼
ECMWFWeather.xpl  (C plugin)
   background thread: run sidecar, wait              ← slow work off main thread
   main-thread pre-flight loop:                      ← XPLMSetWeather* is main-thread only
       XPLMBeginWeatherUpdate
         XPLMSetWeatherAtLocation × grid points
         XPLMSetWeatherAtAirport × airports in area
       XPLMEndWeatherUpdate
```

The split is deliberate: network + GRIB decoding are slow and run on a worker
thread (`src/downloader.c`); the actual injection runs on X-Plane's main thread
from the flight loop, which the weather API requires.

### Data mapping (ECMWF → `XPLMWeatherInfo_t`)

| X-Plane field                     | Source                                            |
|-----------------------------------|---------------------------------------------------|
| 13 `wind_layers`                  | `u`/`v` at the 13 pressure levels; `alt` from `gh`|
| 13 `temp_layers` / `dewp_layers`  | `t` + `r` (Magnus dewpoint), **interpolated** onto `sim/weather/region/atmosphere_alt_levels_m` |
| `pressure_sl`, 2 m `temperature`/`dewpoint` | `msl`, `2t`, `2d`                       |
| `precip_rate`                     | `tp`                                              |
| 3 `cloud_layers`                  | `lcc`/`mcc`/`hcc` mapped to low/mid/high bands    |
| `wave_height`/`wave_dir`/`wave_length` | `swh`/`mwd`/`mwp` (wave stream)              |

Pressure levels are `[1000, 925, 850, 700, 600, 500, 400, 300, 250, 200, 150,
100, 50]` hPa — exactly the 13 the SDK provides. `visibility` and `cloud_type`
have no direct open-data equivalent and are approximated/defaulted (see *Caveats*).

### Cloud source (ECMWF or ICON)

Clouds are the weakest part of ECMWF Open Data (only low/mid/high cover, no base/
top). You can instead take clouds from **DWD ICON global** (~13 km, CC-BY) while
keeping ECMWF for winds/temps:

| `--cloud-source` | Fields used | Notes |
|------------------|-------------|-------|
| `ecmwf` (default)| `lcc`/`mcc`/`hcc` | conventional altitude bands |
| `icon`           | `CLCL`/`CLCM`/`CLCH` + `CEILING` + `HBAS_CON`/`HTOP_CON` | higher-res cover; real low base from ceiling; **convective storm layer** |
| `icon3d`         | model-level `CLC` profile + `HHL` heights + convective | **real vertical profile**: decks with true base/top, reduced to X-Plane's 3 layers; **storms** |

ICON ships on an **icosahedral** (unstructured) grid, so the sidecar also fetches
DWD's time-invariant `CLAT`/`CLON` coordinate fields and does nearest-neighbour
sampling. Selecting ICON needs outbound access to `opendata.dwd.de` from the sim
machine. Toggle it in the menu (uses whichever ICON mode is configured) or set
`cloud_source=icon` / `cloud_source=icon3d` in `wxweather.ini`.

**Storms:** when ICON reports a deep convective cloud (`HTOP_CON - HBAS_CON`
large), a dedicated cumulonimbus layer is injected from its real base to top.

**`icon3d` is heavy:** model-level `CLC` is one global file *per level*, so each
refresh pulls ~30 global files (bounded by `--max-n`/altitude). The static
heights (`HHL`) and coordinates are cached on disk after the first run. Best for
a fixed area rather than aggressive live-following; `icon` is the lighter
default. The reduction to 3 layers and the `cloud_type` enum are heuristic — see
*Caveats*.

## Coverage & resolution

The plugin fetches a box centred on the aircraft and recenters it as you fly
(every 30 min, or after moving ~120 NM). Defaults (tunable in `wxweather.ini`):

- **Area**: `area_radius_nm=150` → a ~300 × 300 NM box.
- **Horizontal resolution**: `grid_res_deg=0.25` → samples at ECMWF's **native
  0.25° grid**, snapped to the data lattice (one X-Plane report per GRIB cell,
  no interpolation loss). At ~47° N that's roughly a 30 × 21 ≈ **630-point**
  grid; the count scales with area and latitude and is capped at 64 per axis.
  Set `grid_res_deg=0` to fall back to a fixed N×N grid.
- **Vertical**: surface → 70,000 ft, with 13 wind + 13 temperature + 13
  dewpoint layers and 3 cloud layers per point.
- **Airports**: up to 64 inside the box get station weather (QNH).

X-Plane's own limits cap the realised fidelity: weather is **regional** (around
the aircraft, not global), clouds are always **3 layers**, temperatures snap to
the sim's fixed altitude levels, and reports are **blended/aged** — so you won't
read back exactly what you set. Each refresh issues one `XPLMSetWeatherAtLocation`
per grid point in a single pre-flight callback, so a denser grid / larger area
trades a brief refresh-time hitch for more spatial detail.

## Repository layout

```
src/                 C plugin
  plugin.c             entry points, menu, flight loop, orchestration
  wxgrid.{c,h}         .wxgrid binary reader (format spec in the header)
  weather_apply.{c,h}  map a grid -> XPLMWeatherInfo_t and call the SDK
  downloader.{c,h}     cross-platform async spawn of the sidecar
  app.h                controller interface shared by menu + GUI
  gui.{c,h}            in-sim XPWidgets control panel
tools/wxfetch/       Python sidecar (download + decode + write .wxgrid)
  download.py decode.py grid.py writer.py __main__.py
  tests/             grid-math unit tests + C round-trip test
CMakeLists.txt       fat-plugin build (win/mac/lin, XPLM420)
SDK/                 drop the X-Plane SDK here (gitignored; see SDK/README.md)
```

## Build the plugin

Put the X-Plane SDK in `./SDK` (see [`SDK/README.md`](SDK/README.md)), then:

```sh
cmake -B build -S .
cmake --build build
```

Output: `build/ECMWFWeather/64/<platform>.xpl`.

## Install

### Linux Mint / Ubuntu: one-shot script

```sh
./install_linux.sh --sdk-zip ~/Downloads/XPSDK.zip          # auto-detects X-Plane
# or point it explicitly:
./install_linux.sh --xplane "$HOME/X-Plane 12" --sdk-zip ~/Downloads/XPSDK.zip --test
```

It installs apt deps, drops the SDK into `./SDK`, builds, installs the plugin +
`tools/`, creates a Python venv with the sidecar deps, and writes
`wxweather.ini`. Safe to re-run to rebuild/update. `--test` does a live fetch.
Manual steps below if you prefer.

### Manual

1. Copy the built folder to `…/X-Plane 12/Resources/plugins/ECMWFWeather/`
   (so the `.xpl` sits at `ECMWFWeather/64/<platform>.xpl`).
2. Copy the sidecar next to it: `ECMWFWeather/tools/wxfetch/`.
3. On the sim machine, install the Python deps:
   ```sh
   pip install -r tools/wxfetch/requirements.txt
   ```
4. (Optional) create `ECMWFWeather/wxweather.ini` to override defaults:
   ```ini
   python=/usr/bin/python3
   pkg_parent=/full/path/to/ECMWFWeather/tools
   cloud_source=icon
   grid_res_deg=0.25      # native ECMWF resolution; 0 = legacy fixed grid
   area_radius_nm=150     # half-width of the covered box around the aircraft
   ```
   By default the plugin runs `python3` (`python` on Windows) with
   `PYTHONPATH` set to `<plugin>/tools`.

## Use

In X-Plane: **Plugins → ECMWF Weather**
- **Enable injection** — turns the system on and triggers an immediate fetch.
- **Auto-refresh** — re-fetch every 30 min or after the aircraft moves ~120 NM.
- **Clouds from ICON (DWD)** — toggle clouds between ECMWF and DWD ICON.
- **Refresh now** — force a fetch/apply.
- **Control panel** — open the in-sim GUI window (below).
- **Log status** — write current state to `Log.txt`.

### Control panel (GUI)

**Plugins → ECMWF Weather → Control panel** opens a floating window (XPWidgets)
with checkboxes for *Enable injection*, *Auto-refresh* and *Clouds from ICON*, a
*Refresh now* button, and a live status readout (downloader state, grid loaded,
last result). The window and the menu stay in sync — toggling one updates the
other. Close it with its close box; reopen from the menu.

All activity is logged to `Log.txt` with the `ECMWFWx:` prefix.

### Sidecar by hand / offline test

```sh
# real data:
python -m wxfetch --lat 47.5 --lon -122.3 --radius-nm 250 --grid 9x9 \
    --out weather.wxgrid --dump-json weather.json

# clouds from DWD ICON instead of ECMWF:
python -m wxfetch --lat 47.5 --lon -122.3 --cloud-source icon --out weather.wxgrid

# native 0.25 deg sampling (one point per ECMWF cell) over a 150 NM box:
python -m wxfetch --lat 47.5 --lon -122.3 --radius-nm 150 --res-deg 0.25 --out weather.wxgrid

# no network — write a physically-plausible ISA grid to test the inject path:
python -m wxfetch --lat 47.5 --lon -122.3 --synthetic --out weather.wxgrid
```

## Tests / verification

Sandbox-verifiable (no sim, no network):

```sh
cmake --build build                                   # plugin compiles at XPLM420
python tools/wxfetch/tests/test_grid_math.py          # met math + sampling
python tools/wxfetch/tests/test_writer_roundtrip.py   # Python writer <-> C reader
```

In the sim (full path): install as above, enable injection, and confirm winds
aloft / temperatures / clouds change to match a `--dump-json` of the same cycle;
watch `Log.txt` for `applied N points …`.

## Caveats

- **Experimental SDK API.** Laminar may change weather-engine behaviour; values
  you read back will not exactly equal values you set (the engine blends and
  ages reports).
- **Real-weather competition.** `XPLMSetWeatherAtAirport` overrides downloaded
  METARs, but if X-Plane's own real-weather download is on it may still feed
  records. If injected weather looks diluted, set the sim's weather source to
  manual/preset.
- **Approximations.** `visibility` (defaulted to good VMC) and `cloud_type`
  (coarse low/mid/high enum) are not in ECMWF open data. Turbulence/gust are not
  modelled. Wave length is derived from wave period.
- **ICON `icon3d`** reads the real vertical `CLC` profile but X-Plane still caps
  clouds at **3 layers**, so the profile is reduced to the 3 most significant
  decks. It is bandwidth-heavy (one global file per model level per refresh).
- **`cloud_type` is a guess.** The SDK documents it only as a "float enum"
  without values; our low/mid/high/storm = 1/2/3/4 mapping is best-effort. Read
  your `DataRefs.txt` (`sim/weather/.../cloud_type`) and tell me the real values
  to correct it.
- The SDK headers/libraries and generated `*.wxgrid` files are gitignored.
