"""Round-trip test: Python writer -> C reader (src/wxgrid.c).

Builds the C dumper from the real reader, writes a varied grid from Python,
reads it back through C, and asserts every float matches within float32 noise.
Skips cleanly if no C compiler is available.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..")))

from wxfetch.writer import (Cloud, Grid, Level, Point, WX_NUM_CLOUDS,
                            WX_NUM_LEVELS, write_grid)

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
SRC = os.path.join(REPO, "src")


def _f32(x):
    return struct.unpack("<f", struct.pack("<f", float(x)))[0]


def _make_grid():
    w, h = 3, 2
    pts = []
    for r in range(h):
        for c in range(w):
            i = r * w + c
            p = Point(
                lat=40.0 + r, lon=-100.0 + c, ground_alt_m=10.0 * i,
                pressure_sl_pa=101325.0 - i, temp2m_c=15.0 - i, dewp2m_c=8.0 - i,
                precip_rate=0.01 * i, visibility_m=20000.0 + i,
                wave_height_m=1.5 + i, wave_dir_deg=180.0 + i, wave_length_m=50.0 + i,
            )
            for l in range(WX_NUM_LEVELS):
                p.levels[l] = Level(alt_m=100.0 * l, temp_c=15.0 - l,
                                    dewp_c=5.0 - l, wind_spd_ms=l, wind_dir_deg=10.0 * l,
                                    turb=0.01 * l)
            for k in range(WX_NUM_CLOUDS):
                p.clouds[k] = Cloud(cloud_type=float(k), coverage=0.25 * k,
                                    alt_base_m=500.0 * k, alt_top_m=1000.0 * k + 500.0)
            pts.append(p)
    return Grid(grid_w=w, grid_h=h, lat0=40.0, lon0=-100.0, dlat=1.0, dlon=1.0,
                points=pts, gen_unixtime=1234567890.0)


def _expected_floats(p: Point):
    vals = [p.lat, p.lon, p.ground_alt_m, p.pressure_sl_pa, p.temp2m_c, p.dewp2m_c,
            p.precip_rate, p.visibility_m, p.wave_height_m, p.wave_dir_deg, p.wave_length_m]
    for lv in p.levels:
        vals += [lv.alt_m, lv.temp_c, lv.dewp_c, lv.wind_spd_ms, lv.wind_dir_deg, lv.turb]
    for cl in p.clouds:
        vals += [cl.cloud_type, cl.coverage, cl.alt_base_m, cl.alt_top_m]
    return vals


def test_roundtrip():
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("SKIP: no C compiler")
        return

    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "wxgrid_dump")
        rc = subprocess.run(
            [cc, "-O2", f"-I{SRC}", os.path.join(HERE, "wxgrid_dump.c"),
             os.path.join(SRC, "wxgrid.c"), "-lm", "-o", exe],
            capture_output=True, text=True)
        assert rc.returncode == 0, f"compile failed:\n{rc.stderr}"

        grid = _make_grid()
        wxg = os.path.join(tmp, "weather.wxgrid")
        write_grid(grid, wxg)

        out = subprocess.run([exe, wxg], capture_output=True, text=True)
        assert out.returncode == 0, f"dumper failed:\n{out.stderr}"
        lines = out.stdout.strip().splitlines()

        hdr = lines[0].split()
        assert hdr[0] == "HEADER"
        assert int(hdr[1]) == grid.grid_w and int(hdr[2]) == grid.grid_h
        assert abs(float(hdr[3]) - grid.lat0) < 1e-4
        assert abs(float(hdr[5]) - grid.dlat) < 1e-4

        body = lines[1:]
        assert len(body) == len(grid.points)
        for line, pt in zip(body, grid.points):
            got = [float(x) for x in line.split()]
            exp = [_f32(x) for x in _expected_floats(pt)]
            assert len(got) == len(exp), f"{len(got)} != {len(exp)}"
            for a, b in zip(got, exp):
                assert abs(a - b) <= 1e-3 + 1e-4 * abs(b), f"{a} != {b}"
    print("PASS test_roundtrip")


if __name__ == "__main__":
    test_roundtrip()
