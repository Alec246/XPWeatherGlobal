/*
 * wxgrid.h - In-memory representation and loader for the ".wxgrid" weather
 * grid file produced by the tools/wxfetch Python sidecar.
 *
 * The .wxgrid format is a small, self-describing binary container that carries
 * a regular lat/lon grid of weather sample points, each with a full vertical
 * profile. It deliberately mirrors the resolution of X-Plane's
 * XPLMWeatherInfo_t so weather_apply.c can map it across with minimal logic.
 *
 * Format (version 1, little-endian, IEEE-754 float32):
 *
 *   Header
 *     char   magic[4]      "WXGR"
 *     uint16 version       == WXGRID_VERSION (1)
 *     uint16 n_levels      number of profile levels per point (== WX_NUM_LEVELS)
 *     uint16 grid_w        grid columns (longitude)
 *     uint16 grid_h        grid rows (latitude)
 *     float  gen_unixtime  generation time (UTC seconds since epoch)
 *     float  lat0          latitude of row 0
 *     float  lon0          longitude of column 0
 *     float  dlat          latitude step between rows  (may be negative)
 *     float  dlon          longitude step between columns
 *
 *   Points (row-major, grid_w * grid_h of them), each:
 *     float lat, lon, ground_alt_m
 *     float pressure_sl_pa, temp2m_c, dewp2m_c, precip_rate, visibility_m
 *     float wave_height_m, wave_dir_deg, wave_length_m
 *     n_levels x { float alt_m, temp_c, dewp_c, wind_spd_ms, wind_dir_deg, turb }
 *     3        x { float cloud_type, coverage, alt_base_m, alt_top_m }
 *
 * Any field may be the sentinel WX_UNDEF (-9999.0f) meaning "no data"; the
 * applier translates that into X-Plane's own "undefined" conventions.
 *
 * The Python writer (tools/wxfetch/writer.py) MUST stay in lock-step with this
 * layout; tools/wxfetch/tests exercise a round-trip against this reader.
 */
#ifndef WXGRID_H
#define WXGRID_H

#define WXGRID_MAGIC0  'W'
#define WXGRID_MAGIC1  'X'
#define WXGRID_MAGIC2  'G'
#define WXGRID_MAGIC3  'R'
#define WXGRID_VERSION 1

/* Vertical resolution. Matches XPLM_NUM_WIND_LAYERS / XPLM_NUM_TEMPERATURE_LAYERS
 * (both 13) so a profile maps 1:1 onto the SDK's layer arrays. */
#define WX_NUM_LEVELS  13
#define WX_NUM_CLOUDS  3

/* Sentinel meaning "this value is not provided". */
#define WX_UNDEF       (-9999.0f)

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float alt_m;        /* geometric altitude MSL, meters       */
    float temp_c;       /* temperature, Celsius                 */
    float dewp_c;       /* dewpoint, Celsius                    */
    float wind_spd_ms;  /* wind speed, m/s                      */
    float wind_dir_deg; /* wind direction (FROM), degrees true  */
    float turb;         /* turbulence ratio 0..1 (0 if unknown) */
} wx_level_t;

typedef struct {
    float cloud_type;   /* float enum matching X-Plane cloud_type */
    float coverage;     /* 0..1                                   */
    float alt_base_m;   /* base MSL, meters                       */
    float alt_top_m;    /* top MSL, meters                        */
} wx_cloud_t;

typedef struct {
    float lat, lon;
    float ground_alt_m;     /* station/terrain elevation MSL, meters */
    float pressure_sl_pa;   /* mean sea level pressure, Pa           */
    float temp2m_c;         /* 2 m temperature, Celsius              */
    float dewp2m_c;         /* 2 m dewpoint, Celsius                 */
    float precip_rate;      /* 0..1 surface precip ratio             */
    float visibility_m;     /* surface visibility, meters            */
    float wave_height_m;    /* significant wave height, meters       */
    float wave_dir_deg;     /* wave direction (FROM), degrees        */
    float wave_length_m;    /* wave length, meters                   */
    wx_level_t levels[WX_NUM_LEVELS];
    wx_cloud_t clouds[WX_NUM_CLOUDS];
} wx_point_t;

typedef struct {
    int   version;
    int   n_levels;
    int   grid_w, grid_h;
    int   n_points;         /* grid_w * grid_h */
    float gen_unixtime;
    float lat0, lon0, dlat, dlon;
    wx_point_t *points;     /* heap-allocated, n_points entries */
} wx_grid_t;

/* Return codes for wxgrid_load. */
enum {
    WXGRID_OK            =  0,
    WXGRID_ERR_OPEN      = -1, /* could not open file               */
    WXGRID_ERR_MAGIC     = -2, /* bad magic                         */
    WXGRID_ERR_VERSION   = -3, /* unsupported version               */
    WXGRID_ERR_SHAPE     = -4, /* implausible dimensions/n_levels   */
    WXGRID_ERR_TRUNCATED = -5, /* file shorter than declared        */
    WXGRID_ERR_NOMEM     = -6  /* allocation failed                 */
};

/*
 * Load a .wxgrid file into *out. On WXGRID_OK the caller owns out->points and
 * must release it with wxgrid_free. On any error *out is left zeroed and no
 * memory is leaked.
 */
int  wxgrid_load(const char *path, wx_grid_t *out);

/* Release the heap memory held by a grid and zero the struct. Safe on a
 * zeroed/failed grid. */
void wxgrid_free(wx_grid_t *g);

/* True if v is the undefined sentinel (within a small tolerance). */
int  wx_is_undef(float v);

/* Human-readable message for a WXGRID_ERR_* code. */
const char *wxgrid_strerror(int code);

#ifdef __cplusplus
}
#endif

#endif /* WXGRID_H */
