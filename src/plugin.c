/*
 * X-Plane 12 ECMWF live-weather injector.
 *
 * Pulls ECMWF Open Data forecasts (via the tools/wxfetch Python sidecar) and
 * injects them into X-Plane 12's weather engine at full resolution using the
 * XPLM420 weather-set API.
 *
 * Threading model:
 *   - A background thread (downloader.c) runs the sidecar and parses nothing;
 *     it just produces the weather.wxgrid file.
 *   - This file's flight-loop callback runs on the MAIN thread: it loads the
 *     grid and calls the XPLMSetWeather* API, which is main-thread-only.
 *
 * See README.md for the data pipeline and setup.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "XPLMDataAccess.h"
#include "XPLMMenus.h"
#include "XPLMPlugin.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#include "wxgrid.h"
#include "weather_apply.h"
#include "downloader.h"
#include "app.h"
#include "mapwin.h"

/* ------------------------------------------------------------------------- */
/* Configuration / state                                                     */
/* ------------------------------------------------------------------------- */

#define WX_AREA_RADIUS_NM   250.0f   /* half-extent of the fetched area        */
#define WX_RES_DEG          0.25f    /* native ECMWF open-data resolution      */
#define WX_GRID_N           9        /* fallback fixed grid (if res disabled)  */
#define WX_MAX_N            64       /* cap on points per axis                  */
#define WX_REFRESH_SECS     1800.0f  /* auto-refresh cadence (time fallback)    */
#define WX_LEAD_FRAC        0.35f    /* lead the box this fraction of radius    */
#define WX_LOOP_SECS        5.0f     /* flight-loop tick                       */

static XPLMFlightLoopID g_loop = NULL;
static XPLMMenuID       g_menu = NULL;
static int              g_menu_container = -1;

static XPLMDataRef      g_lat_ref = NULL;
static XPLMDataRef      g_lon_ref = NULL;
static XPLMDataRef      g_gs_ref  = NULL;   /* groundspeed m/s         */
static XPLMDataRef      g_trk_ref = NULL;   /* ground track deg (hpath) */

static int   g_enabled       = 0;   /* injection on?                          */
static int   g_auto          = 1;   /* auto-refresh on?                       */
static int   g_force_refresh = 0;   /* manual "refresh now" pending           */
static int   g_first_apply   = 1;   /* next apply should snap immediately      */

static wx_grid_t        g_grid;         /* last loaded grid (may be empty)    */
static int              g_have_grid = 0;
static wx_apply_config_t g_apply_cfg;

static char  g_out_path[1024];
static char  g_log_path[1024];
static char  g_python[1024];
static char  g_pkg_parent[1024];
static char  g_model[16]        = "gfs";    /* "gfs" or "ecmwf" (single source) */
static char  g_cloud_source[16] = "ecmwf";  /* ECMWF-model clouds: ecmwf/icon/icon3d */
static char  g_icon_mode[16]    = "icon";   /* which ICON mode the toggle uses */
static float g_res_deg      = WX_RES_DEG;
static float g_area_radius  = WX_AREA_RADIUS_NM;
static float g_radius_factor = 1.4f;   /* per-point effect radius / spacing;
                                          >1 overlaps reports so X-Plane blends
                                          them into organic (non-square) edges */
static float g_jitter       = 0.4f;    /* sample-point jitter (fraction of cell)  */
static int   g_oversample   = 1;       /* sample points per data cell per axis     */
static int   g_cloud_smooth = 1;       /* GFS cloud-field smoothing passes         */

static float  g_last_req_time = -1e9f;
static double g_last_ac_lat = 0, g_last_ac_lon = 0;  /* aircraft pos at last fetch */
static int    g_pending_apply = 0;  /* a fresh file is waiting to be applied   */
static char   g_last_status[160] = "idle";  /* last apply/error summary        */

/* Menu item indices for check marks. */
static int g_mi_enable = -1, g_mi_auto = -1, g_mi_icon = -1;

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static void Log(const char *msg)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "ECMWFWx: %s\n", msg);
    XPLMDebugString(buf);
}

/* Rough great-circle distance in NM (equirectangular approximation). */
static double dist_nm(double lat1, double lon1, double lat2, double lon2)
{
    const double R_NM = 3440.065;
    double dlat = (lat2 - lat1) * M_PI / 180.0;
    double mlat = (lat1 + lat2) * 0.5 * M_PI / 180.0;
    double dlon = (lon2 - lon1) * M_PI / 180.0 * cos(mlat);
    double a = dlat * dlat + dlon * dlon;
    return R_NM * sqrt(a);
}

/* Derive the plugin's own directory from its .xpl path (".../Name/64/lin.xpl"
 * -> ".../Name"). Writes into dir (size cap). */
static void plugin_dir(char *dir, size_t cap)
{
    char path[512] = {0};
    XPLMGetPluginInfo(XPLMGetMyID(), NULL, path, NULL, NULL);
    /* strip filename */
    for (int pass = 0; pass < 2; ++pass) {
        char *slash = NULL;
        for (char *p = path; *p; ++p) if (*p == '/' || *p == '\\') slash = p;
        if (slash) *slash = 0;   /* drop last component (file, then "64") */
    }
    strncpy(dir, path, cap - 1);
    dir[cap - 1] = 0;
}

/* Optional override file "<plugin>/wxweather.ini" with lines:
 *   python=/usr/bin/python3
 *   pkg_parent=/path/that/contains/wxfetch
 * Anything unset keeps the computed default. */
static void read_overrides(const char *dir)
{
    char ini[1100];
    snprintf(ini, sizeof(ini), "%s/wxweather.ini", dir);
    FILE *f = fopen(ini, "r");
    if (!f) return;
    char line[1100];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        size_t vl = strlen(val);
        while (vl && (val[vl-1] == '\n' || val[vl-1] == '\r' || val[vl-1] == ' ')) val[--vl] = 0;
        if (strcmp(key, "python") == 0)          { strncpy(g_python, val, sizeof(g_python)-1); }
        else if (strcmp(key, "pkg_parent") == 0) { strncpy(g_pkg_parent, val, sizeof(g_pkg_parent)-1); }
        else if (strcmp(key, "cloud_source") == 0) {
            if (strcmp(val, "icon") == 0 || strcmp(val, "icon3d") == 0) {
                strncpy(g_cloud_source, val, sizeof(g_cloud_source)-1);
                strncpy(g_icon_mode, val, sizeof(g_icon_mode)-1);
            } else if (strcmp(val, "ecmwf") == 0) {
                strncpy(g_cloud_source, val, sizeof(g_cloud_source)-1);
            }
        }
        else if (strcmp(key, "model") == 0) {
            if (strcmp(val, "gfs") == 0 || strcmp(val, "ecmwf") == 0)
                strncpy(g_model, val, sizeof(g_model)-1);
        }
        else if (strcmp(key, "grid_res_deg") == 0)  { g_res_deg = (float)atof(val); }
        else if (strcmp(key, "area_radius_nm") == 0){ g_area_radius = (float)atof(val); }
        else if (strcmp(key, "radius_factor") == 0) { g_radius_factor = (float)atof(val); }
        else if (strcmp(key, "jitter") == 0)        { g_jitter = (float)atof(val); }
        else if (strcmp(key, "oversample") == 0)     { g_oversample = atoi(val); }
        else if (strcmp(key, "cloud_smooth") == 0)   { g_cloud_smooth = atoi(val); }
    }
    fclose(f);
    Log("loaded wxweather.ini overrides");
}

static void push_dl_config(void);

static void configure_paths(void)
{
    char dir[512];
    plugin_dir(dir, sizeof(dir));

    snprintf(g_out_path, sizeof(g_out_path), "%s/weather.wxgrid", dir);
    snprintf(g_log_path, sizeof(g_log_path), "%s/wxfetch.log", dir);
    snprintf(g_pkg_parent, sizeof(g_pkg_parent), "%s/tools", dir);
#if IBM
    strncpy(g_python, "python", sizeof(g_python) - 1);
#else
    strncpy(g_python, "python3", sizeof(g_python) - 1);
#endif
    read_overrides(dir);
    push_dl_config();
}

/* Build the downloader config from the current globals and (re)initialise it.
 * Separate from read_overrides so a menu toggle can change e.g. cloud source
 * without re-reading wxweather.ini. */
static void push_dl_config(void)
{
    wx_dl_config_t dc;
    memset(&dc, 0, sizeof(dc));
    strncpy(dc.python,       g_python,       sizeof(dc.python) - 1);
    strncpy(dc.pkg_parent,   g_pkg_parent,   sizeof(dc.pkg_parent) - 1);
    strncpy(dc.out_path,     g_out_path,     sizeof(dc.out_path) - 1);
    strncpy(dc.log_path,     g_log_path,     sizeof(dc.log_path) - 1);
    strncpy(dc.cloud_source, g_cloud_source, sizeof(dc.cloud_source) - 1);
    strncpy(dc.model,        g_model,        sizeof(dc.model) - 1);
    dc.use_module = 1;
    dc.grid_w = WX_GRID_N;
    dc.grid_h = WX_GRID_N;
    dc.radius_nm = g_area_radius;
    dc.res_deg = g_res_deg;     /* >0 => sidecar samples at native resolution */
    dc.jitter = g_jitter;
    dc.oversample = g_oversample;
    dc.cloud_smooth = g_cloud_smooth;
    wx_dl_init(&dc);
}

/* Load the freshly produced file and push it to the sim. */
static void load_and_apply(void)
{
    wx_grid_t fresh;
    int rc = wxgrid_load(g_out_path, &fresh);
    if (rc != WXGRID_OK) {
        char b[256];
        snprintf(b, sizeof(b), "load failed: %s", wxgrid_strerror(rc));
        Log(b);
        snprintf(g_last_status, sizeof(g_last_status), "load failed: %s",
                 wxgrid_strerror(rc));
        return;
    }

    /* swap in the new grid */
    if (g_have_grid) wxgrid_free(&g_grid);
    g_grid = fresh;
    g_have_grid = 1;

    /* per-point effect radius = radius_factor x spacing. >1 makes neighbouring
     * reports overlap so X-Plane blends them into smooth, organic edges instead
     * of hard per-cell squares. */
    float spacing_nm = fabsf(g_grid.dlat) * 60.0f;
    g_apply_cfg.radius_nm = spacing_nm > 0 ? fmaxf(8.0f, spacing_nm * g_radius_factor)
                                           : 35.0f;

    int calls = weather_apply_grid(&g_grid, &g_apply_cfg, g_first_apply);
    if (calls < 0) {
        Log("XPLMSetWeather* unavailable - build/run needs X-Plane 12.1.0+ (XPLM420)");
        snprintf(g_last_status, sizeof(g_last_status),
                 "ERROR: needs X-Plane 12.1.0+ (XPLM420)");
    } else {
        char b[256];
        snprintf(b, sizeof(b), "applied %d points (%dx%d grid), radius %.0f NM, immediate=%d",
                 calls, g_grid.grid_w, g_grid.grid_h, g_apply_cfg.radius_nm, g_first_apply);
        Log(b);
        snprintf(g_last_status, sizeof(g_last_status),
                 "applied %d pts (%dx%d)", calls, g_grid.grid_w, g_grid.grid_h);
        g_first_apply = 0;
    }
}

/* Echo the last part of the sidecar log into Log.txt so Python errors are
 * visible without leaving the sim. */
static void log_sidecar_tail(void)
{
    FILE *f = fopen(g_log_path, "rb");
    if (!f) { Log("(no wxfetch.log produced)"); return; }
    char buf[1024];
    long start = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long sz = ftell(f);
        if (sz > (long)sizeof(buf) - 1) start = sz - (long)sizeof(buf) + 1;
    }
    fseek(f, start, SEEK_SET);
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    Log("---- wxfetch.log (tail) ----");
    XPLMDebugString(buf);
    if (n && buf[n - 1] != '\n') XPLMDebugString("\n");
    Log("---- end wxfetch.log ----");
}

/* Great-circle destination from (lat,lon) along bearing for dist_nm. */
static void project_ahead(double lat, double lon, double brng_deg, double dist_nm,
                          double *olat, double *olon)
{
    const double R = 3440.065;
    double d = dist_nm / R, br = brng_deg * M_PI / 180.0;
    double la = lat * M_PI / 180.0, lo = lon * M_PI / 180.0;
    double la2 = asin(sin(la) * cos(d) + cos(la) * sin(d) * cos(br));
    double lo2 = lo + atan2(sin(br) * sin(d) * cos(la), cos(d) - sin(la) * sin(la2));
    *olat = la2 * 180.0 / M_PI;
    *olon = fmod(lo2 * 180.0 / M_PI + 540.0, 360.0) - 180.0;  /* normalise */
}

/* Fetch centred ahead of the aircraft along its ground track so most of the
 * coverage is in front of you (less chance of flying off the trailing edge). */
static void kick_download(double aclat, double aclon, const char *why)
{
    double clat = aclat, clon = aclon;
    float gs_ms = g_gs_ref ? XPLMGetDataf(g_gs_ref) : 0.0f;
    if (gs_ms * 1.94384f > 40.0f && g_trk_ref) {      /* moving > 40 kt */
        double trk = XPLMGetDataf(g_trk_ref);
        project_ahead(aclat, aclon, trk, g_area_radius * WX_LEAD_FRAC, &clat, &clon);
    }
    if (wx_dl_request(clat, clon) == 0) {
        g_last_req_time = XPLMGetElapsedTime();
        g_last_ac_lat = aclat; g_last_ac_lon = aclon;
        char b[256];
        snprintf(b, sizeof(b), "fetching for %.3f,%.3f (center %.3f,%.3f, %s)",
                 aclat, aclon, clat, clon, why);
        Log(b);
    }
}

/* ------------------------------------------------------------------------- */
/* Flight loop (main thread)                                                 */
/* ------------------------------------------------------------------------- */

static float loop_cb(float a, float b, int c, void *r)
{
    (void)a; (void)b; (void)c; (void)r;

    if (!g_enabled) return WX_LOOP_SECS;

    /* 1. consume a finished download */
    char msg[256];
    wx_dl_status_t st = wx_dl_poll(msg, sizeof(msg));
    if (st == WX_DL_DONE_OK) {
        Log("download complete");
        g_pending_apply = 1;
    } else if (st == WX_DL_DONE_ERR) {
        char x[300]; snprintf(x, sizeof(x), "download failed: %s", msg); Log(x);
        snprintf(g_last_status, sizeof(g_last_status), "download failed: %.120s", msg);
        log_sidecar_tail();
    }

    /* 2. apply pending data on the main thread */
    if (g_pending_apply) {
        g_pending_apply = 0;
        load_and_apply();
    }

    /* 3. decide whether to fetch */
    if (wx_dl_busy()) return WX_LOOP_SECS;

    double lat = XPLMGetDatad(g_lat_ref);
    double lon = XPLMGetDatad(g_lon_ref);
    float  now = XPLMGetElapsedTime();

    if (g_force_refresh) {
        g_force_refresh = 0;
        g_first_apply = 1;             /* manual refresh snaps immediately */
        kick_download(lat, lon, "manual");
    } else if (g_auto) {
        float move_thresh = fmaxf(60.0f, g_area_radius * 0.4f); /* recenter well before the edge */
        int never = (g_last_req_time < -1e8f);
        int stale = (now - g_last_req_time) > WX_REFRESH_SECS;
        int moved = dist_nm(lat, lon, g_last_ac_lat, g_last_ac_lon) > move_thresh;
        if (never || stale || moved)
            kick_download(lat, lon, never ? "initial" : (moved ? "moved" : "stale"));
    }

    return WX_LOOP_SECS;
}

/* ------------------------------------------------------------------------- */
/* Menu                                                                      */
/* ------------------------------------------------------------------------- */

static void refresh_menu_checks(void)
{
    if (g_mi_enable >= 0)
        XPLMCheckMenuItem(g_menu, g_mi_enable, g_enabled ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    if (g_mi_auto >= 0)
        XPLMCheckMenuItem(g_menu, g_mi_auto, g_auto ? xplm_Menu_Checked : xplm_Menu_Unchecked);
    if (g_mi_icon >= 0)
        XPLMCheckMenuItem(g_menu, g_mi_icon,
                          app_cloud_icon() ? xplm_Menu_Checked : xplm_Menu_Unchecked);
}

/* ------------------------------------------------------------------------- */
/* Controller (app.h) - shared by the menu and the GUI panel                  */
/* ------------------------------------------------------------------------- */

const wx_grid_t *app_grid(void) { return g_have_grid ? &g_grid : NULL; }

void app_aircraft(double *lat, double *lon)
{
    if (lat) *lat = g_lat_ref ? XPLMGetDatad(g_lat_ref) : 0.0;
    if (lon) *lon = g_lon_ref ? XPLMGetDatad(g_lon_ref) : 0.0;
}

int app_enabled(void) { return g_enabled; }
int app_auto(void)    { return g_auto; }
int app_cloud_icon(void) { return strcmp(g_cloud_source, "ecmwf") != 0; }

void app_set_enabled(int on)
{
    on = !!on;
    if (on == g_enabled) return;
    g_enabled = on;
    Log(on ? "injection ENABLED" : "injection DISABLED");
    if (on) g_force_refresh = 1;
    refresh_menu_checks();
}

void app_set_auto(int on)
{
    on = !!on;
    if (on == g_auto) return;
    g_auto = on;
    Log(on ? "auto-refresh ON" : "auto-refresh OFF");
    refresh_menu_checks();
}

void app_set_cloud_icon(int icon)
{
    icon = !!icon;
    if (icon == app_cloud_icon()) return;
    strncpy(g_cloud_source, icon ? g_icon_mode : "ecmwf", sizeof(g_cloud_source) - 1);
    g_cloud_source[sizeof(g_cloud_source) - 1] = 0;
    push_dl_config();
    Log(icon ? "cloud source: ICON (DWD)" : "cloud source: ECMWF");
    if (g_enabled) g_force_refresh = 1;
    refresh_menu_checks();
}

void app_refresh_now(void)
{
    if (!g_enabled) { g_enabled = 1; Log("injection ENABLED (via refresh)"); }
    g_force_refresh = 1;
    Log("manual refresh requested");
    refresh_menu_checks();
}

void app_status_text(char *buf, int len)
{
    snprintf(buf, len,
             "Injection: %s\n"
             "Source: %s\n"
             "Auto-refresh: %s\n"
             "Downloader: %s\n"
             "Grid: %s\n"
             "Last: %.90s",
             g_enabled ? "ON" : "OFF",
             strcmp(g_model, "gfs") == 0 ? "GFS (NOAA)"
                 : (app_cloud_icon() ? "ECMWF + ICON clouds" : "ECMWF"),
             g_auto ? "ON" : "OFF",
             wx_dl_busy() ? "working..." : "idle",
             g_have_grid ? "loaded" : "none",
             g_last_status);
}

static void menu_cb(void *mref, void *iref)
{
    (void)mref;
    const char *id = (const char *)iref;
    if (strcmp(id, "enable") == 0)       app_set_enabled(!app_enabled());
    else if (strcmp(id, "auto") == 0)    app_set_auto(!app_auto());
    else if (strcmp(id, "icon") == 0)    app_set_cloud_icon(!app_cloud_icon());
    else if (strcmp(id, "refresh") == 0) app_refresh_now();
    else if (strcmp(id, "map") == 0)     mapwin_toggle();
    else if (strcmp(id, "status") == 0) {
        char b[256];
        snprintf(b, sizeof(b),
                 "status: enabled=%d auto=%d clouds=%s busy=%d have_grid=%d python=%.130s",
                 g_enabled, g_auto, g_cloud_source, wx_dl_busy(), g_have_grid, g_python);
        Log(b);
    }
    refresh_menu_checks();
}

/* ------------------------------------------------------------------------- */
/* Plugin entry points                                                       */
/* ------------------------------------------------------------------------- */

PLUGIN_API int XPluginStart(char *outName, char *outSig, char *outDesc)
{
    strcpy(outName, "ECMWF Live Weather");
    strcpy(outSig,  "com.example.ecmwfwx");
    strcpy(outDesc, "Injects ECMWF Open Data forecasts into X-Plane 12 weather (XPLM420).");

    memset(&g_grid, 0, sizeof(g_grid));
    wx_apply_default_config(&g_apply_cfg);

    g_menu_container = XPLMAppendMenuItem(XPLMFindPluginsMenu(), "ECMWF Weather", NULL, 0);
    g_menu = XPLMCreateMenu("ECMWF Weather", XPLMFindPluginsMenu(), g_menu_container, menu_cb, NULL);
    g_mi_enable = XPLMAppendMenuItem(g_menu, "Enable injection", (void *)"enable", 0);
    g_mi_auto   = XPLMAppendMenuItem(g_menu, "Auto-refresh",     (void *)"auto",   0);
    g_mi_icon   = XPLMAppendMenuItem(g_menu, "Clouds from ICON (DWD)", (void *)"icon", 0);
    XPLMAppendMenuItem(g_menu, "Refresh now",          (void *)"refresh", 0);
    XPLMAppendMenuItem(g_menu, "Weather map (in-sim)", (void *)"map",     0);
    XPLMAppendMenuItem(g_menu, "Log status",           (void *)"status",  0);

    mapwin_create();

    Log("XPluginStart");
    return 1;
}

PLUGIN_API void XPluginStop(void)
{
    mapwin_destroy();
    if (g_menu) { XPLMDestroyMenu(g_menu); g_menu = NULL; }
    wx_dl_shutdown();
    if (g_have_grid) { wxgrid_free(&g_grid); g_have_grid = 0; }
    Log("XPluginStop");
}

PLUGIN_API int XPluginEnable(void)
{
    g_lat_ref = XPLMFindDataRef("sim/flightmodel/position/latitude");
    g_lon_ref = XPLMFindDataRef("sim/flightmodel/position/longitude");
    g_gs_ref  = XPLMFindDataRef("sim/flightmodel/position/groundspeed");
    g_trk_ref = XPLMFindDataRef("sim/flightmodel/position/hpath");

    configure_paths();
    refresh_menu_checks();

    XPLMCreateFlightLoop_t p;
    memset(&p, 0, sizeof(p));
    p.structSize   = sizeof(p);
    p.phase        = xplm_FlightLoop_Phase_BeforeFlightModel;
    p.callbackFunc = loop_cb;
    g_loop = XPLMCreateFlightLoop(&p);
    XPLMScheduleFlightLoop(g_loop, WX_LOOP_SECS, 1);

    Log("XPluginEnable");
    return 1;
}

PLUGIN_API void XPluginDisable(void)
{
    if (g_loop) { XPLMDestroyFlightLoop(g_loop); g_loop = NULL; }
    wx_dl_shutdown();
    Log("XPluginDisable");
}

PLUGIN_API void XPluginReceiveMessage(XPLMPluginID from, int msg, void *param)
{
    (void)from; (void)param;
    if (msg == XPLM_MSG_PLANE_LOADED && g_enabled)
        g_force_refresh = 1;   /* refresh for the new flight */
}
