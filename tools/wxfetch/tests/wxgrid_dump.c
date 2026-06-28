/*
 * wxgrid_dump.c - test helper: load a .wxgrid via the real reader (src/wxgrid.c)
 * and print every value as text so the Python round-trip test can compare.
 *
 * Build (see test_writer_roundtrip.py):
 *   cc -I../../../src wxgrid_dump.c ../../../src/wxgrid.c -lm -o wxgrid_dump
 */
#include <stdio.h>
#include "wxgrid.h"

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: wxgrid_dump <file>\n"); return 2; }

    wx_grid_t g;
    int rc = wxgrid_load(argv[1], &g);
    if (rc != WXGRID_OK) {
        fprintf(stderr, "load error: %s\n", wxgrid_strerror(rc));
        return 1;
    }

    printf("HEADER %d %d %.9g %.9g %.9g %.9g\n",
           g.grid_w, g.grid_h, g.lat0, g.lon0, g.dlat, g.dlon);

    for (int i = 0; i < g.n_points; ++i) {
        const wx_point_t *p = &g.points[i];
        printf("%.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g",
               p->lat, p->lon, p->ground_alt_m, p->pressure_sl_pa,
               p->temp2m_c, p->dewp2m_c, p->precip_rate, p->visibility_m,
               p->wave_height_m, p->wave_dir_deg, p->wave_length_m);
        for (int l = 0; l < WX_NUM_LEVELS; ++l) {
            const wx_level_t *v = &p->levels[l];
            printf(" %.9g %.9g %.9g %.9g %.9g %.9g",
                   v->alt_m, v->temp_c, v->dewp_c, v->wind_spd_ms,
                   v->wind_dir_deg, v->turb);
        }
        for (int k = 0; k < WX_NUM_CLOUDS; ++k) {
            const wx_cloud_t *c = &p->clouds[k];
            printf(" %.9g %.9g %.9g %.9g",
                   c->cloud_type, c->coverage, c->alt_base_m, c->alt_top_m);
        }
        printf("\n");
    }

    wxgrid_free(&g);
    return 0;
}
