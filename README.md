# Live Weather for X-Plane 12 (NOAA GFS)

Inject real forecast weather into X-Plane 12's weather engine at the full
resolution the SDK exposes — vertical profiles of wind, temperature and
dewpoint, cloud layers with **real base/top**, surface pressure, visibility and
precip — across a grid of sample points and airports around the aircraft.

The default source is **NOAA GFS** (global, 0.25°, public domain), pulled
through the **NOMADS grib_filter** which subsets by variable *and* lat/lon box
server-side, so each refresh is one small download at native resolution. GFS is
chosen as a single, uniform source because its GRIB carries real cloud geometry
(low/mid/high cover **and** each band's cloud base/top pressure), convective
cloud top, visibility, precip rate and CAPE. ECMWF Open Data remains available
as an alternate via `--model ecmwf`.

> Requires **X-Plane 12.1.0+**. The weather-set API (`XPLMSetWeatherAtLocation`/
> `…AtAirport`) lives at the SDK's `XPLM420` feature level and is documented by
> Laminar as *experimental*; this plugin uses it as intended (main thread,
> pre-flight loop). Needs outbound access to `nomads.ncep.noaa.gov` (GFS).

## How it works

```
NOAA GFS via NOMADS grib_filter (GRIB2, subset by box)   [or ECMWF open data]
        │  download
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

### Data mapping — GFS → `XPLMWeatherInfo_t` (default)

| X-Plane field                     | GFS source                                          |
|-----------------------------------|-----------------------------------------------------|
| 13 `wind_layers`                  | `UGRD`/`VGRD` at the 13 pressure levels; `alt` from `HGT` |
| 13 `temp_layers` / `dewp_layers`  | `TMP` + `RH` (Magnus dewpoint), **interpolated** onto `sim/weather/region/atmosphere_alt_levels_m` |
| `pressure_sl`, 2 m temp/dewpoint  | `PRMSL`, `TMP`/`DPT` @ 2 m                           |
| `visibility`                      | `VIS` @ surface — **real**, not defaulted            |
| `precip_rate`                     | `PRATE` @ surface                                    |
| 3 `cloud_layers`                  | `LCDC`/`MCDC`/`HCDC` cover **+ real base/top** from `PRES` at each band's cloud bottom/top |
| storm layer                       | `PRES` at convective cloud bottom/top → Cb           |

Pressure levels are `[1000, 925, 850, 700, 600, 500, 400, 300, 250, 200, 150,
100, 50]` hPa — exactly the 13 the SDK provides. Cloud base/top come from GFS's
cloud-surface pressures converted to altitude (standard atmosphere). Waves are
not in GFS-atmos, so sea state is left unset under the GFS source.

**3-layer selection (X-Plane allows only 3 cloud layers):** the low/mid/high
decks are first **merged** where they overlap or nearly touch — a deep deck
reported across adjacent bands becomes one continuous layer (strongest coverage
wins) instead of two stacked ones. A convective storm takes a guaranteed slot
and swallows any deck wholly inside its column; the remaining slots go to the
decks with the greatest coverage × thickness, ordered bottom-to-top.

**Organic edges & no altitude "steps":** injecting on a regular lat/lon lattice
makes X-Plane render hard per-cell boundaries and slab-like decks that step in
altitude. The levers:
- `radius_factor` (1.4): report radius > spacing so neighbours **overlap and
  blend** into smooth gradients.
- `jitter` (0.4): nudge points off the lattice so edges follow **irregular
  lines**, not N–S/E–W squares (deterministic, so no shimmer).
- `cloud_smooth` (1): spatially smooth cloud cover **and base/top** so the deck
  altitude varies gradually instead of stepping between cells.
- `oversample` (1): add intermediate points for finer gradients (more reports).

**Rounded vs flat tops:** X-Plane renders **Stratus as flat** sheets and
**Cumulus/Cb with rounded, billowing tops**. The GFS classifier leans toward
Cumulus for deep/unstable/broken liquid cloud, and cumuliform layers are given a
minimum vertical thickness so they develop rounded tops. Genuinely stratiform
overcast is flat by nature — that's correct, not an artifact.

### Alternate source: ECMWF (+ optional ICON clouds)

`--model ecmwf` switches to ECMWF Open Data (CC-BY-4.0). Under that model clouds
default to ECMWF `lcc/mcc/hcc` (fixed bands), and you can optionally take clouds
from **DWD ICON** instead via `--cloud-source icon` / `icon3d` (icosahedral grid,
needs `opendata.dwd.de`; `icon3d` reads the full model-level `CLC` profile and is
bandwidth-heavy). These are secondary to the default GFS path.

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
   model=gfs              # gfs (default, single source) or ecmwf
   grid_res_deg=0.25      # native resolution; 0 = legacy fixed grid
   area_radius_nm=150     # half-width of the covered box around the aircraft
   radius_factor=1.4      # per-report radius / spacing; >1 overlaps for organic edges
   jitter=0.4             # offset points off the lattice (fraction of a cell)
   oversample=2           # points per data cell per axis (2 = recommended; ~2400 pts)
   cloud_smooth=1         # smoothing passes for cloud cover + base/top (fewer steps)
   # cloud_source=icon    # only used when model=ecmwf
   ```

   A ready-to-edit [`wxweather.ini.sample`](wxweather.ini.sample) with the
   recommended defaults ships in the repo; the installer writes one for you.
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

### In-sim weather map (real-time, Vulkan/Metal safe)

**Plugins → ECMWF Weather → Weather map (in-sim)** opens a floating window that
draws a **live colour-coded heatmap** of the applied grid, updated every frame.
Click the field selector to switch overlay — cloud cover, cloud base/top, 2 m
temperature/dewpoint, MSLP, precip, visibility, and wind/temperature at a chosen
pressure level (`[-]`/`[+]`) — with the aircraft marked and a colour legend.

It draws using only `XPLMDrawString` + `XPLMDrawTranslucentDarkBox`, the only
primitives that work across **OpenGL, Vulkan and Metal**, so it renders on every
XP12 backend (no OpenGL required). The look is a coloured-cell grid (text
primitives), not a smooth raster — for publication-quality images use the PNG
overlays below.

### Weather overlay maps (high-quality PNG)

**Plugins → ECMWF Weather → Render weather maps** makes the sidecar additionally
render **color-coded overlay images** of every field in the covered area — low/
mid/high cloud cover, cloud base/top, 2 m temperature & dewpoint, MSLP,
visibility, precip rate, CAPE, and wind speed / temperature at several pressure
levels — each as its own PNG with a color scale, lat/lon axes and the aircraft
marker. **Open maps folder** opens them in your OS image viewer (second monitor
friendly), and you pick whichever overlay you want.

This runs out-of-process (matplotlib) rather than drawing inside the 3-D
cockpit, because X-Plane 12's Vulkan/Metal renderer doesn't allow plugins to
draw OpenGL heatmaps reliably in-sim. Needs `matplotlib` (`pip install
matplotlib`); enable with `maps=1` in `wxweather.ini` or the menu toggle.

All activity is logged to `Log.txt` with the `ECMWFWx:` prefix.

### Sidecar by hand / offline test

```sh
# real data (GFS, native 0.25 deg):
python -m wxfetch --lat 47.5 --lon -122.3 --radius-nm 150 --res-deg 0.25 \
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
- **`cloud_type`** uses X-Plane's enum (`0 Cirrus / 1 Stratus / 2 Cumulus /
  3 Cumulonimbus`, blendable floats). Under GFS it is classified from **cloud
  condensate phase** (`CLWMR` liquid vs `ICMR` ice) and **CAPE**: ice-dominated →
  Cirrus, liquid + unstable/broken → Cumulus, liquid + stable/overcast →
  Stratus, deep convection → Cb. ECMWF/ICON fall back to an altitude/coverage
  heuristic.
- The SDK headers/libraries and generated `*.wxgrid` files are gitignored.
