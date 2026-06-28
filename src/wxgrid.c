/*
 * wxgrid.c - Loader for the .wxgrid binary weather grid (see wxgrid.h).
 *
 * The whole file is read into memory and parsed with a bounds-checked cursor.
 * Multi-byte values are little-endian on disk and are assembled byte-by-byte so
 * the reader behaves identically regardless of host byte order (X-Plane targets
 * are little-endian, but this keeps the parser honest and self-contained).
 */
#include "wxgrid.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* A simple cursor over an in-memory buffer with a remaining-bytes guard. */
typedef struct {
    const unsigned char *p;
    size_t               remaining;
    int                  ok;
} cursor_t;

static unsigned read_u16(cursor_t *c)
{
    if (!c->ok || c->remaining < 2) { c->ok = 0; return 0; }
    unsigned v = (unsigned)c->p[0] | ((unsigned)c->p[1] << 8);
    c->p += 2; c->remaining -= 2;
    return v;
}

static float read_f32(cursor_t *c)
{
    if (!c->ok || c->remaining < 4) { c->ok = 0; return 0.0f; }
    unsigned u = (unsigned)c->p[0]        | ((unsigned)c->p[1] << 8)
               | ((unsigned)c->p[2] << 16) | ((unsigned)c->p[3] << 24);
    c->p += 4; c->remaining -= 4;
    float f;
    memcpy(&f, &u, sizeof(f));   /* reinterpret the 32 bits as IEEE-754 */
    return f;
}

int wx_is_undef(float v)
{
    return fabsf(v - WX_UNDEF) < 1.0f; /* sentinel is -9999; tolerate fuzz */
}

const char *wxgrid_strerror(int code)
{
    switch (code) {
        case WXGRID_OK:            return "ok";
        case WXGRID_ERR_OPEN:      return "cannot open file";
        case WXGRID_ERR_MAGIC:     return "bad magic (not a .wxgrid)";
        case WXGRID_ERR_VERSION:   return "unsupported version";
        case WXGRID_ERR_SHAPE:     return "implausible dimensions";
        case WXGRID_ERR_TRUNCATED: return "file truncated";
        case WXGRID_ERR_NOMEM:     return "out of memory";
        default:                   return "unknown error";
    }
}

void wxgrid_free(wx_grid_t *g)
{
    if (!g) return;
    free(g->points);
    memset(g, 0, sizeof(*g));
}

static int read_into_buffer(const char *path, unsigned char **out_buf, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return WXGRID_ERR_OPEN;

    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return WXGRID_ERR_OPEN; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return WXGRID_ERR_OPEN; }
    rewind(f);

    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return WXGRID_ERR_NOMEM; }

    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return WXGRID_ERR_TRUNCATED; }

    *out_buf = buf;
    *out_len = (size_t)sz;
    return WXGRID_OK;
}

int wxgrid_load(const char *path, wx_grid_t *out)
{
    if (!out) return WXGRID_ERR_OPEN;
    memset(out, 0, sizeof(*out));

    unsigned char *buf = NULL;
    size_t len = 0;
    int rc = read_into_buffer(path, &buf, &len);
    if (rc != WXGRID_OK) return rc;

    cursor_t c = { buf, len, 1 };

    /* Header */
    if (c.remaining < 4 ||
        c.p[0] != WXGRID_MAGIC0 || c.p[1] != WXGRID_MAGIC1 ||
        c.p[2] != WXGRID_MAGIC2 || c.p[3] != WXGRID_MAGIC3) {
        free(buf); return WXGRID_ERR_MAGIC;
    }
    c.p += 4; c.remaining -= 4;

    int version  = (int)read_u16(&c);
    int n_levels = (int)read_u16(&c);
    int grid_w   = (int)read_u16(&c);
    int grid_h   = (int)read_u16(&c);
    float gen_t  = read_f32(&c);
    float lat0   = read_f32(&c);
    float lon0   = read_f32(&c);
    float dlat   = read_f32(&c);
    float dlon   = read_f32(&c);

    if (!c.ok)               { free(buf); return WXGRID_ERR_TRUNCATED; }
    if (version != WXGRID_VERSION) { free(buf); return WXGRID_ERR_VERSION; }
    if (n_levels != WX_NUM_LEVELS) { free(buf); return WXGRID_ERR_SHAPE; }
    if (grid_w <= 0 || grid_h <= 0 || grid_w > 4096 || grid_h > 4096) {
        free(buf); return WXGRID_ERR_SHAPE;
    }

    long n_points = (long)grid_w * (long)grid_h;
    wx_point_t *pts = (wx_point_t *)calloc((size_t)n_points, sizeof(wx_point_t));
    if (!pts) { free(buf); return WXGRID_ERR_NOMEM; }

    for (long i = 0; i < n_points; ++i) {
        wx_point_t *pt = &pts[i];
        pt->lat            = read_f32(&c);
        pt->lon            = read_f32(&c);
        pt->ground_alt_m   = read_f32(&c);
        pt->pressure_sl_pa = read_f32(&c);
        pt->temp2m_c       = read_f32(&c);
        pt->dewp2m_c       = read_f32(&c);
        pt->precip_rate    = read_f32(&c);
        pt->visibility_m   = read_f32(&c);
        pt->wave_height_m  = read_f32(&c);
        pt->wave_dir_deg   = read_f32(&c);
        pt->wave_length_m  = read_f32(&c);

        for (int l = 0; l < WX_NUM_LEVELS; ++l) {
            wx_level_t *lv = &pt->levels[l];
            lv->alt_m        = read_f32(&c);
            lv->temp_c       = read_f32(&c);
            lv->dewp_c       = read_f32(&c);
            lv->wind_spd_ms  = read_f32(&c);
            lv->wind_dir_deg = read_f32(&c);
            lv->turb         = read_f32(&c);
        }
        for (int k = 0; k < WX_NUM_CLOUDS; ++k) {
            wx_cloud_t *cl = &pt->clouds[k];
            cl->cloud_type = read_f32(&c);
            cl->coverage   = read_f32(&c);
            cl->alt_base_m = read_f32(&c);
            cl->alt_top_m  = read_f32(&c);
        }
        if (!c.ok) { free(pts); free(buf); return WXGRID_ERR_TRUNCATED; }
    }

    free(buf);

    out->version      = version;
    out->n_levels     = n_levels;
    out->grid_w       = grid_w;
    out->grid_h       = grid_h;
    out->n_points     = (int)n_points;
    out->gen_unixtime = gen_t;
    out->lat0 = lat0; out->lon0 = lon0; out->dlat = dlat; out->dlon = dlon;
    out->points = pts;
    return WXGRID_OK;
}
