/*
 * weather_apply.c - Translate a wx_grid_t into X-Plane 12 weather.
 *
 * Mapping summary (ECMWF-sourced grid -> XPLMWeatherInfo_t):
 *   - 13 profile levels -> 13 wind_layers directly (alt/speed/direction).
 *   - temp_layers/dewp_layers are required at the sim's GLOBAL altitude levels
 *     (sim/weather/region/atmosphere_alt_levels_m), so we interpolate each
 *     point's altitude-keyed profile onto those levels at apply time.
 *   - surface fields (MSL pressure, 2 m temp/dewpoint, precip, visibility) and
 *     sea state map straight across.
 *   - 3 cloud bands -> 3 cloud_layers.
 *
 * All XPLM weather calls are gated on XPLM420; below that the file still
 * compiles but weather_apply_grid reports unavailability.
 */
#include "weather_apply.h"

#include <math.h>
#include <string.h>

#include "XPLMDataAccess.h"
#include "XPLMWeather.h"
#include "XPLMNavigation.h"

void wx_apply_default_config(wx_apply_config_t *cfg)
{
    if (!cfg) return;
    cfg->radius_nm     = 35.0f;   /* slightly over the 30 NM default so samples overlap */
    cfg->max_alt_ft    = 60000.0f;/* let winds/temps aloft apply up to ~FL600           */
    cfg->set_airports  = 1;
    cfg->max_airports  = 64;
    cfg->default_vis_m = 40000.0f;/* ~good VMC when the grid carries no visibility       */
}

#if defined(XPLM420)

/* ---- small helpers ------------------------------------------------------- */

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/*
 * Linear-interpolate one profile field (temperature or dewpoint) onto a target
 * altitude. Only defined samples participate; outside the sampled range we
 * clamp to the nearest defined value. Returns WX_UNDEF if nothing is defined
 * (which the SDK treats as "leave this layer alone").
 *
 * want_dewp: 0 -> temp_c, 1 -> dewp_c. Profile is assumed ordered by ascending
 * altitude (ECMWF 1000->50 hPa), which the writer guarantees.
 */
static float interp_field(const wx_point_t *pt, float target_alt, int want_dewp)
{
    float lo_alt = 0, lo_val = WX_UNDEF, hi_alt = 0, hi_val = WX_UNDEF;
    int have_lo = 0, have_hi = 0;

    for (int i = 0; i < WX_NUM_LEVELS; ++i) {
        const wx_level_t *lv = &pt->levels[i];
        float val = want_dewp ? lv->dewp_c : lv->temp_c;
        if (wx_is_undef(lv->alt_m) || wx_is_undef(val))
            continue;
        if (lv->alt_m <= target_alt) {           /* nearest defined at/below */
            lo_alt = lv->alt_m; lo_val = val; have_lo = 1;
        }
        if (lv->alt_m >= target_alt && !have_hi) { /* first defined at/above */
            hi_alt = lv->alt_m; hi_val = val; have_hi = 1;
        }
    }

    if (have_lo && have_hi) {
        if (hi_alt <= lo_alt) return lo_val;       /* same level */
        float t = (target_alt - lo_alt) / (hi_alt - lo_alt);
        return lo_val + t * (hi_val - lo_val);
    }
    if (have_lo) return lo_val;                    /* above top sample */
    if (have_hi) return hi_val;                    /* below bottom sample */
    return WX_UNDEF;
}

/* Read the sim's global temp/dewpoint layer altitudes. Returns the count read
 * (clamped to WX_NUM_LEVELS), or 0 if the dataref is unavailable. */
static int read_sim_alt_levels(float out[WX_NUM_LEVELS])
{
    static XPLMDataRef ref = NULL;
    if (!ref) ref = XPLMFindDataRef("sim/weather/region/atmosphere_alt_levels_m");
    if (!ref) return 0;
    int n = XPLMGetDatavf(ref, out, 0, WX_NUM_LEVELS);
    return n < 0 ? 0 : (n > WX_NUM_LEVELS ? WX_NUM_LEVELS : n);
}

/* Build an XPLMWeatherInfo_t for one grid point. sim_alt[] / n_sim describe the
 * global temp/dewpoint layer altitudes (fallback: use the profile's own
 * altitudes if the dataref was unavailable). */
static void build_info(const wx_point_t *pt,
                       const float *sim_alt, int n_sim,
                       const wx_apply_config_t *cfg,
                       XPLMWeatherInfo_t *info)
{
    memset(info, 0, sizeof(*info));
    info->structSize = sizeof(XPLMWeatherInfo_t);

    /* --- surface --- */
    info->pressure_alt = 0.0f;  /* 0 => use sea-level pressure below as QNH source */
    info->pressure_sl  = wx_is_undef(pt->pressure_sl_pa) ? 0.0f : pt->pressure_sl_pa;
    info->temperature_alt = wx_is_undef(pt->temp2m_c) ? WX_UNDEF : pt->temp2m_c;
    info->dewpoint_alt    = wx_is_undef(pt->dewp2m_c) ? WX_UNDEF : pt->dewp2m_c;
    info->visibility   = wx_is_undef(pt->visibility_m) ? cfg->default_vis_m
                                                       : pt->visibility_m;
    info->precip_rate  = wx_is_undef(pt->precip_rate) ? 0.0f
                                                      : clampf(pt->precip_rate, 0.0f, 1.0f);
    info->thermal_climb = 0.0f;

    /* sea state (wave_length/wave_speed are derived by the sim when setting) */
    info->wave_height = wx_is_undef(pt->wave_height_m) ? 0.0f : pt->wave_height_m;
    info->wave_dir    = wx_is_undef(pt->wave_dir_deg) ? 0 : (int)lroundf(pt->wave_dir_deg);

    /* --- wind layers: profile maps 1:1 --- */
    for (int i = 0; i < WX_NUM_LEVELS; ++i) {
        const wx_level_t *lv = &pt->levels[i];
        XPLMWeatherInfoWinds_t *w = &info->wind_layers[i];
        if (wx_is_undef(lv->alt_m) || wx_is_undef(lv->wind_spd_ms)) {
            w->alt_msl = wx_is_undef(lv->alt_m) ? 0.0f : lv->alt_m;
            w->speed   = -1.0f;  /* negative speed => undefined layer */
            continue;
        }
        w->alt_msl    = lv->alt_m;
        w->speed      = lv->wind_spd_ms;
        w->direction  = wx_is_undef(lv->wind_dir_deg) ? 0.0f : lv->wind_dir_deg;
        w->gust_speed = lv->wind_spd_ms;  /* no separate gust info from ECMWF */
        w->shear      = 0.0f;
        w->turbulence = wx_is_undef(lv->turb) ? 0.0f : clampf(lv->turb, 0.0f, 1.0f);
    }

    /* --- temperature / dewpoint layers at the sim's global altitudes --- */
    int n = (n_sim > 0) ? n_sim : WX_NUM_LEVELS;
    for (int i = 0; i < WX_NUM_LEVELS; ++i) {
        float alt = (n_sim > 0) ? sim_alt[i] : pt->levels[i].alt_m;
        if (i >= n || wx_is_undef(alt)) {
            info->temp_layers[i] = WX_UNDEF;  /* < -273.15 => keep existing */
            info->dewp_layers[i] = WX_UNDEF;
            continue;
        }
        float t = interp_field(pt, alt, 0);
        float d = interp_field(pt, alt, 1);
        info->temp_layers[i] = wx_is_undef(t) ? WX_UNDEF : t;
        info->dewp_layers[i] = wx_is_undef(d) ? WX_UNDEF : d;
    }

    /* troposphere derived by the sim */
    info->troposphere_alt  = 0.0f;
    info->troposphere_temp = 0.0f;

    /* --- cloud layers --- */
    for (int k = 0; k < WX_NUM_CLOUDS; ++k) {
        const wx_cloud_t *c = &pt->clouds[k];
        info->cloud_layers[k].cloud_type = wx_is_undef(c->cloud_type) ? 0.0f : c->cloud_type;
        info->cloud_layers[k].coverage   = wx_is_undef(c->coverage) ? 0.0f
                                                  : clampf(c->coverage, 0.0f, 1.0f);
        info->cloud_layers[k].alt_base   = wx_is_undef(c->alt_base_m) ? 0.0f : c->alt_base_m;
        info->cloud_layers[k].alt_top    = wx_is_undef(c->alt_top_m) ? 0.0f : c->alt_top_m;
    }

    /* --- effect envelope --- */
    info->age                 = 0.0f;
    info->radius_nm           = cfg->radius_nm;
    info->max_altitude_msl_ft = cfg->max_alt_ft;
}

/* Index of the grid point nearest a lat/lon on the regular grid. */
static int nearest_point(const wx_grid_t *g, float lat, float lon)
{
    int col = 0, row = 0;
    if (g->dlon != 0.0f) col = (int)lroundf((lon - g->lon0) / g->dlon);
    if (g->dlat != 0.0f) row = (int)lroundf((lat - g->lat0) / g->dlat);
    if (col < 0) col = 0;
    if (col >= g->grid_w) col = g->grid_w - 1;
    if (row < 0) row = 0;
    if (row >= g->grid_h) row = g->grid_h - 1;
    return row * g->grid_w + col;
}

/* Push per-airport weather for airports inside the grid bbox, capped. */
static int apply_airports(const wx_grid_t *g, const wx_apply_config_t *cfg,
                          const float *sim_alt, int n_sim)
{
    float min_lat = g->lat0, max_lat = g->lat0 + g->dlat * (g->grid_h - 1);
    float min_lon = g->lon0, max_lon = g->lon0 + g->dlon * (g->grid_w - 1);
    if (min_lat > max_lat) { float t = min_lat; min_lat = max_lat; max_lat = t; }
    if (min_lon > max_lon) { float t = min_lon; min_lon = max_lon; max_lon = t; }

    int count = 0;
    XPLMNavRef ref  = XPLMFindFirstNavAidOfType(xplm_Nav_Airport);
    XPLMNavRef last = XPLMFindLastNavAidOfType(xplm_Nav_Airport);
    if (ref == XPLM_NAV_NOT_FOUND) return 0;

    for (; ref != XPLM_NAV_NOT_FOUND && count < cfg->max_airports;
         ref = XPLMGetNextNavAid(ref)) {
        XPLMNavType type = 0;
        float alat = 0, alon = 0;
        char icao[32] = {0};
        XPLMGetNavAidInfo(ref, &type, &alat, &alon, NULL, NULL, NULL, icao, NULL, NULL);
        if (type == xplm_Nav_Airport &&
            alat >= min_lat && alat <= max_lat &&
            alon >= min_lon && alon <= max_lon && icao[0]) {
            int idx = nearest_point(g, alat, alon);
            XPLMWeatherInfo_t info;
            build_info(&g->points[idx], sim_alt, n_sim, cfg, &info);
            XPLMSetWeatherAtAirport(icao, &info);
            ++count;
        }
        if (ref == last) break;  /* airports are a contiguous type range */
    }
    return count;
}

int weather_apply_grid(const wx_grid_t *g,
                       const wx_apply_config_t *cfg,
                       int update_immediately)
{
    if (!g || !g->points || g->n_points <= 0 || !cfg) return 0;

    float sim_alt[WX_NUM_LEVELS];
    int n_sim = read_sim_alt_levels(sim_alt);

    int calls = 0;
    XPLMBeginWeatherUpdate();

    for (int i = 0; i < g->n_points; ++i) {
        const wx_point_t *pt = &g->points[i];
        if (wx_is_undef(pt->lat) || wx_is_undef(pt->lon)) continue;
        XPLMWeatherInfo_t info;
        build_info(pt, sim_alt, n_sim, cfg, &info);
        float ground = wx_is_undef(pt->ground_alt_m) ? 0.0f : pt->ground_alt_m;
        XPLMSetWeatherAtLocation(pt->lat, pt->lon, ground, &info);
        ++calls;
    }

    if (cfg->set_airports)
        calls += apply_airports(g, cfg, sim_alt, n_sim);

    /* Non-incremental: replace this plugin's previous records each refresh. */
    XPLMEndWeatherUpdate(0 /* isIncremental */, update_immediately ? 1 : 0);
    return calls;
}

#else /* !XPLM420 */

int weather_apply_grid(const wx_grid_t *g,
                       const wx_apply_config_t *cfg,
                       int update_immediately)
{
    (void)g; (void)cfg; (void)update_immediately;
    return -1;  /* weather-set API needs XPLM420 (X-Plane 12.1.0+) */
}

#endif /* XPLM420 */
