#!/usr/bin/env bash
# One-time setup for the ECMWF/GFS Live Weather plugin.
# Run this from inside the plugin folder after copying it into
#   <X-Plane 12>/Resources/plugins/ECMWFWeather/
set -euo pipefail
DEST="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
echo "Plugin dir: $DEST"

command -v python3 >/dev/null || { echo "ERROR: python3 not found. Install python3 + python3-venv."; exit 1; }

echo "Creating Python venv + installing sidecar deps..."
[ -d "$DEST/venv" ] || python3 -m venv "$DEST/venv"
"$DEST/venv/bin/pip" install --quiet --upgrade pip
"$DEST/venv/bin/pip" install --quiet -r "$DEST/tools/wxfetch/requirements.txt"

if "$DEST/venv/bin/python3" -c "import numpy, cfgrib" 2>/dev/null; then
    echo "deps OK"
else
    echo "WARNING: cfgrib failed to import - install the eccodes system lib:"
    echo "         sudo apt install libeccodes0 libeccodes-tools"
fi

echo "Writing wxweather.ini..."
cat > "$DEST/wxweather.ini" <<EOF
python=$DEST/venv/bin/python3
pkg_parent=$DEST/tools
model=gfs
grid_res_deg=0.25
area_radius_nm=250
radius_factor=1.4
jitter=0.4
oversample=1
cloud_smooth=1
EOF

echo
echo "Done. Launch X-Plane 12.1.0+, then:"
echo "  Plugins -> ECMWF Weather -> Weather map (in-sim) -> click [Inject]"
