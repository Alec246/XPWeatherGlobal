#!/usr/bin/env bash
#
# install_linux.sh - one-shot installer for the ECMWF Live Weather plugin on
# Linux Mint / Ubuntu. Safe to re-run (idempotent).
#
# It will:
#   1. install system dependencies (apt)        [skip with --no-apt]
#   2. put the X-Plane SDK in ./SDK             [from --sdk-zip if given]
#   3. build the plugin with cmake
#   4. install the .xpl + tools/ into X-Plane
#   5. create a Python venv and install sidecar deps
#   6. write wxweather.ini pointing at that venv
#   7. verify deps import and (optionally) the sidecar runs
#
# Usage:
#   ./install_linux.sh [--xplane "/path/to/X-Plane 12"] [--sdk-zip ~/Downloads/XPSDK.zip]
#                      [--no-apt] [--test]
#
set -euo pipefail

# ---- args ------------------------------------------------------------------
XP=""
SDK_ZIP=""
DO_APT=1
DO_TEST=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --xplane)  XP="$2"; shift 2 ;;
        --sdk-zip) SDK_ZIP="$2"; shift 2 ;;
        --no-apt)  DO_APT=0; shift ;;
        --test)    DO_TEST=1; shift ;;
        -h|--help) awk 'NR==1{next} /^#/{sub(/^# ?/,"");print;next}{exit}' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
done

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
say()  { printf '\033[1;36m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[!]\033[0m %s\n' "$*"; }
die()  { printf '\033[1;31m[x]\033[0m %s\n' "$*" >&2; exit 1; }

# ---- 1. system deps --------------------------------------------------------
if [[ "$DO_APT" -eq 1 ]]; then
    say "Installing system packages (sudo apt)..."
    sudo apt-get update -qq
    sudo apt-get install -y build-essential cmake python3 python3-pip \
                            python3-venv libeccodes0 libeccodes-tools unzip
else
    say "Skipping apt (--no-apt)."
fi

# ---- 2. locate X-Plane -----------------------------------------------------
if [[ -z "$XP" ]]; then
    say "Looking for X-Plane 12..."
    for cand in \
        "$HOME/X-Plane 12" \
        "$HOME/Games/X-Plane 12" \
        "$HOME/.steam/steam/steamapps/common/X-Plane 12" \
        "$HOME/.local/share/Steam/steamapps/common/X-Plane 12"; do
        [[ -d "$cand/Resources/plugins" ]] && { XP="$cand"; break; }
    done
fi
[[ -n "$XP" && -d "$XP/Resources/plugins" ]] \
    || die "X-Plane 12 not found. Pass it explicitly: --xplane \"/path/to/X-Plane 12\""
say "X-Plane: $XP"

# ---- 3. SDK ----------------------------------------------------------------
if [[ ! -e "$REPO/SDK/CHeaders/XPLM/XPLMWeather.h" ]]; then
    if [[ -n "$SDK_ZIP" ]]; then
        say "Extracting SDK from $SDK_ZIP ..."
        tmp="$(mktemp -d)"
        unzip -q "$SDK_ZIP" -d "$tmp"
        # the zip contains a top-level SDK/ folder
        cp -r "$tmp"/SDK/CHeaders "$tmp"/SDK/Libraries "$REPO/SDK/"
        rm -rf "$tmp"
    else
        die "X-Plane SDK not found in ./SDK. Download it from
     https://developer.x-plane.com/sdk/plugin-sdk-downloads/
     and re-run with:  --sdk-zip /path/to/XPSDK.zip"
    fi
fi
say "SDK present."

# ---- 4. build --------------------------------------------------------------
say "Building plugin..."
cmake -B "$REPO/build" -S "$REPO" >/dev/null
cmake --build "$REPO/build" >/dev/null
XPL="$REPO/build/ECMWFWeather/64/lin.xpl"
[[ -f "$XPL" ]] || die "build did not produce $XPL"
say "Built: $XPL"

# ---- 5. install plugin + sidecar ------------------------------------------
DEST="$XP/Resources/plugins/ECMWFWeather"
say "Installing into $DEST ..."
mkdir -p "$DEST/64"
cp "$XPL" "$DEST/64/"
rm -rf "$DEST/tools"
cp -r "$REPO/tools" "$DEST/"

# ---- 6. python venv + deps -------------------------------------------------
say "Setting up Python venv + sidecar deps..."
[[ -d "$DEST/venv" ]] || python3 -m venv "$DEST/venv"
"$DEST/venv/bin/pip" install --quiet --upgrade pip
"$DEST/venv/bin/pip" install --quiet -r "$DEST/tools/wxfetch/requirements.txt"

# ---- 7. config -------------------------------------------------------------
say "Writing wxweather.ini ..."
cat > "$DEST/wxweather.ini" <<EOF
python=$DEST/venv/bin/python3
pkg_parent=$DEST/tools
model=gfs
grid_res_deg=0.25
area_radius_nm=150
radius_factor=1.4
jitter=0.4
oversample=2
cloud_smooth=1
maps=0
EOF

# ---- 8. verify -------------------------------------------------------------
say "Verifying dependencies import..."
if "$DEST/venv/bin/python3" -c "import numpy, ecmwf.opendata, cfgrib" 2>/dev/null; then
    say "deps OK"
else
    warn "dependency import failed - check 'pip install' output above"
fi

if [[ "$DO_TEST" -eq 1 ]]; then
    say "Test fetch (live ECMWF, Seattle)..."
    if PYTHONPATH="$DEST/tools" "$DEST/venv/bin/python3" -m wxfetch \
         --lat 47.5 --lon -122.3 --radius-nm 150 --res-deg 0.25 \
         --out /tmp/wxfetch_test.wxgrid; then
        say "Test fetch wrote /tmp/wxfetch_test.wxgrid"
    else
        warn "test fetch failed (network or data availability) - the plugin will retry in-sim"
    fi
fi

cat <<EOF

$(say "Done.")
Next:
  1. Launch X-Plane 12 (must be 12.1.0+), start a flight.
  2. Plugins -> ECMWF Weather -> Enable injection  (or open Control panel).
  3. Watch:  tail -f "$XP/Log.txt" | grep ECMWFWx

Re-run this script any time to rebuild and reinstall.
EOF
