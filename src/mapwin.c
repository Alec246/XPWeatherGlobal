/*
 * mapwin.c - In-sim real-time weather GUI (Vulkan/Metal safe).
 *
 * A polished single-window UI built from the only cross-backend drawing
 * primitives (XPLMDrawString + XPLMDrawTranslucentDarkBox), so it renders
 * identically under OpenGL, Vulkan and Metal. Layout:
 *
 *   +--------------------------------------------------------------+
 *   | header: title              status LED + state + grid info    |
 *   +-----------+--------------------------------------------------+
 *   | CONTROLS  |                                                  |
 *   |  Inject   |   framed map panel: colour heatmap, lat/lon      |
 *   |  Auto     |   graticule, aircraft, cursor crosshair          |
 *   |  Clouds   |                                                  |
 *   |  Refresh  |                                                  |
 *   | OVERLAY   |                                                  |
 *   |  <fields> |   legend:  min [#####gradient#####] max          |
 *   | LEVEL -/+ |                                                  |
 *   +-----------+--------------------------------------------------+
 *   | footer: source - cycle/points - last action      spinner     |
 *   +--------------------------------------------------------------+
 *
 * Everything redraws every frame from the live grid; clicks hit-test the
 * controls/overlay/level/field regions.
 */
#include "mapwin.h"
#include "app.h"
#include "downloader.h"

#include <math.h>
#include <string.h>
#include <stdio.h>

#include "XPLMDisplay.h"
#include "XPLMGraphics.h"

/* ---- field model --------------------------------------------------------- */
enum { MF_CLOUD, MF_CBASE, MF_CTOP, MF_T2M, MF_D2M, MF_MSLP,
       MF_PRECIP, MF_VIS, MF_WIND, MF_TLVL, MF_N };

static const char *FNAME[MF_N] = {
    "Cloud cover", "Cloud base", "Cloud top", "Temp 2m", "Dewpoint",
    "MSL press", "Precip", "Visibility", "Wind", "Temp @lvl" };
static const char *FUNIT[MF_N] = {
    "frac", "m", "m", "C", "C", "hPa", "0-1", "km", "kt", "C" };

/* action codes for hot-rects */
enum { ACT_INJECT = -10, ACT_AUTO = -11, ACT_REFRESH = -12, ACT_ICON = -13,
       ACT_LVL_DN = -1, ACT_LVL_UP = -2 };

static XPLMWindowID g_win = NULL;
static int g_field = MF_CLOUD;
static int g_lvl   = 6;
static int g_curx = -1, g_cury = -1;
static int g_frame = 0;

typedef struct { int x0, y0, x1, y1, action; } hot_t;
static hot_t g_hot[64];
static int   g_nhot;

/* ---- palette ------------------------------------------------------------- */
static const float COL_TITLE[3]  = { 0.30f, 0.85f, 1.00f };  /* cyan accent   */
static const float COL_TEXT[3]   = { 0.86f, 0.88f, 0.92f };
static const float COL_DIM[3]    = { 0.58f, 0.61f, 0.66f };
static const float COL_ON[3]     = { 0.35f, 0.95f, 0.45f };
static const float COL_OFF[3]    = { 0.55f, 0.57f, 0.60f };
static const float COL_WARN[3]   = { 1.00f, 0.80f, 0.25f };

static int cw = 7, ch = 10;

/* ---- helpers ------------------------------------------------------------- */
static void box(int l, int t, int r, int b) { XPLMDrawTranslucentDarkBox(l, t, r, b); }

static void text(const float c[3], int x, int y, const char *s)
{ XPLMDrawString((float *)c, x, y, (char *)s, NULL, xplmFont_Basic); }

static void text3(float r, float g, float b, int x, int y, const char *s)
{ float c[3] = { r, g, b }; text(c, x, y, s); }

static int hover(int x0, int y0, int x1, int y1)
{ return g_curx >= x0 && g_curx <= x1 && g_cury >= y0 && g_cury <= y1; }

static void addhot(int x0, int y0, int x1, int y1, int action)
{ if (g_nhot < 64) g_hot[g_nhot++] = (hot_t){ x0, y0, x1, y1, action }; }

static void ramp(float t, float rgb[3])
{
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    if (t < 0.25f)      { float u = t / 0.25f;           rgb[0] = 0; rgb[1] = u; rgb[2] = 1; }
    else if (t < 0.5f)  { float u = (t - 0.25f) / 0.25f; rgb[0] = 0; rgb[1] = 1; rgb[2] = 1 - u; }
    else if (t < 0.75f) { float u = (t - 0.5f) / 0.25f;  rgb[0] = u; rgb[1] = 1; rgb[2] = 0; }
    else                { float u = (t - 0.75f) / 0.25f; rgb[0] = 1; rgb[1] = 1 - u; rgb[2] = 0; }
}

static float field_value(const wx_point_t *p, int f, int lvl)
{
    switch (f) {
    case MF_CLOUD: {
        float m = 0.0f;
        for (int k = 0; k < WX_NUM_CLOUDS; ++k)
            if (!wx_is_undef(p->clouds[k].coverage)) m = fmaxf(m, p->clouds[k].coverage);
        return m;
    }
    case MF_CBASE: {
        float v = 1e9f; int any = 0;
        for (int k = 0; k < WX_NUM_CLOUDS; ++k)
            if (p->clouds[k].coverage > 0.05f && !wx_is_undef(p->clouds[k].alt_base_m)) {
                v = fminf(v, p->clouds[k].alt_base_m); any = 1; }
        return any ? v : WX_UNDEF;
    }
    case MF_CTOP: {
        float v = -1e9f; int any = 0;
        for (int k = 0; k < WX_NUM_CLOUDS; ++k)
            if (p->clouds[k].coverage > 0.05f && !wx_is_undef(p->clouds[k].alt_top_m)) {
                v = fmaxf(v, p->clouds[k].alt_top_m); any = 1; }
        return any ? v : WX_UNDEF;
    }
    case MF_T2M:    return p->temp2m_c;
    case MF_D2M:    return p->dewp2m_c;
    case MF_MSLP:   return wx_is_undef(p->pressure_sl_pa) ? WX_UNDEF : p->pressure_sl_pa / 100.0f;
    case MF_PRECIP: return p->precip_rate;
    case MF_VIS:    return wx_is_undef(p->visibility_m) ? WX_UNDEF : p->visibility_m / 1000.0f;
    case MF_WIND:   return wx_is_undef(p->levels[lvl].wind_spd_ms) ? WX_UNDEF
                                                                  : p->levels[lvl].wind_spd_ms * 1.943844f;
    case MF_TLVL:   return p->levels[lvl].temp_c;
    }
    return WX_UNDEF;
}

/* a left-aligned button row; returns nothing, registers a hot-rect */
static void row_button(int x, int y, int w, const char *label, int active, int action)
{
    int hov = hover(x, y - 3, x + w, y + ch + 1);
    if (active || hov) box(x - 3, y + ch + 1, x + w + 3, y - 3);
    if (active) text(COL_TITLE, x - 1, y, "\x7c");          /* accent bar '|' */
    text(active ? COL_TITLE : (hov ? COL_TEXT : COL_DIM), x + cw, y, label);
    addhot(x - 3, y - 3, x + w + 3, y + ch + 1, action);
}

/* a "Label .... ON/OFF" toggle row */
static void toggle_row(int x, int y, int w, const char *label, int on, int action)
{
    int hov = hover(x, y - 3, x + w, y + ch + 1);
    if (hov) box(x - 3, y + ch + 1, x + w + 3, y - 3);
    text(hov ? COL_TEXT : COL_DIM, x + cw, y, label);
    const char *st = on ? "ON" : "OFF";
    text(on ? COL_ON : COL_OFF, x + w - (int)strlen(st) * cw, y, st);
    addhot(x - 3, y - 3, x + w + 3, y + ch + 1, action);
}

/* ---- main draw ----------------------------------------------------------- */
static void draw_cb(XPLMWindowID win, void *refcon)
{
    (void)refcon;
    ++g_frame;
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    XPLMGetFontDimensions(xplmFont_Basic, &cw, &ch, NULL);
    if (cw <= 0) cw = 7;
    if (ch <= 0) ch = 10;

    g_nhot = 0;
    const wx_grid_t *grid = app_grid();
    const int pad = 8;

    box(l, t, r, b);                                   /* window backdrop */

    /* ---- header bar ---- */
    int head_h = ch + 12;
    int head_b = t - head_h;
    box(l, t, r, head_b);
    text(COL_TITLE, l + pad, t - ch - 4, "ECMWF / GFS  LIVE WEATHER");

    /* status LED + state on the right */
    int busy = wx_dl_busy();
    const float *led = !app_enabled() ? COL_OFF : (busy ? COL_WARN : COL_ON);
    const char *state = !app_enabled() ? "STANDBY" : (busy ? "FETCHING" : "INJECTING");
    char info[96];
    if (grid && grid->n_points > 0)
        snprintf(info, sizeof(info), "%s   %s   %dx%d / %d pts",
                 state, app_cloud_icon() ? "ICON" : "GFS",
                 grid->grid_w, grid->grid_h, grid->n_points);
    else
        snprintf(info, sizeof(info), "%s   %s   no grid",
                 state, app_cloud_icon() ? "ICON" : "GFS");
    int iw = (int)strlen(info) * cw;
    text(led, r - pad - iw - 2 * cw, t - ch - 4, "\x23");   /* '#' as LED dot */
    text(COL_TEXT, r - pad - iw, t - ch - 4, info);

    /* ---- footer bar ---- */
    int foot_h = ch + 10;
    int foot_t = b + foot_h;
    box(l, foot_t, r, b);

    /* ---- sidebar ---- */
    int side_w = 16 * cw + 2 * pad;
    int side_r = l + side_w;
    int body_t = head_b - 2;
    box(l, body_t, side_r, foot_t);

    int sx = l + pad + 2;
    int sw = side_w - 2 * pad - 4;
    int y = body_t - pad - ch;

    text(COL_DIM, sx, y, "CONTROLS"); y -= ch + 4;
    toggle_row(sx, y, sw, "Inject",  app_enabled(),   ACT_INJECT);  y -= ch + 5;
    toggle_row(sx, y, sw, "Auto",    app_auto(),      ACT_AUTO);    y -= ch + 5;
    toggle_row(sx, y, sw, "ICON cld", app_cloud_icon(), ACT_ICON);  y -= ch + 5;
    row_button(sx, y, sw, "Refresh now", 0, ACT_REFRESH);          y -= ch + 10;

    text(COL_DIM, sx, y, "OVERLAY"); y -= ch + 4;
    for (int f = 0; f < MF_N; ++f) {
        row_button(sx, y, sw, FNAME[f], f == g_field, f);
        y -= ch + 4;
    }

    if (g_field == MF_WIND || g_field == MF_TLVL) {
        y -= 6;
        text(COL_DIM, sx, y, "LEVEL"); y -= ch + 4;
        float alt = (grid && grid->n_points > 0) ? grid->points[0].levels[g_lvl].alt_m : 0.0f;
        char lab[40]; snprintf(lab, sizeof(lab), "L%d ~%.0fm", g_lvl, alt);
        text(COL_WARN, sx, y, "[-]");        addhot(sx - 2, y - 3, sx + 3 * cw, y + ch, ACT_LVL_DN);
        text(COL_TEXT, sx + 4 * cw, y, lab);
        int px = sx + sw - 3 * cw;
        text(COL_WARN, px, y, "[+]");        addhot(px - 2, y - 3, px + 3 * cw, y + ch, ACT_LVL_UP);
    }

    /* ---- map panel ---- */
    int gut = 6 * cw;                              /* lat label gutter         */
    int legend_h = ch + 8;
    int lonlab_h = ch + 2;
    int mp_l = side_r + pad;
    int mp_r = r - pad;
    int mp_t = body_t - pad;
    int mp_b = foot_t + pad;
    box(mp_l, mp_t, mp_r, mp_b);                   /* panel card               */

    /* title strip inside panel */
    char ptitle[80];
    snprintf(ptitle, sizeof(ptitle), "%s  [%s]", FNAME[g_field], FUNIT[g_field]);
    text(COL_TITLE, mp_l + pad, mp_t - ch - 2, ptitle);

    int map_l = mp_l + pad + gut;
    int map_r = mp_r - pad;
    int map_t = mp_t - 2 * ch - 6;
    int map_b = mp_b + pad + legend_h + lonlab_h;

    if (!grid || grid->n_points <= 0) {
        text3(1, 0.7f, 0.7f, map_l, (map_t + map_b) / 2,
              "No data yet - click [Inject] (top-left) then wait for a fetch.");
    } else {
        float spanlat = grid->dlat * (grid->grid_h - 1);
        float spanlon = grid->dlon * (grid->grid_w - 1);

        float vmin = 1e30f, vmax = -1e30f;
        for (int i = 0; i < grid->n_points; ++i) {
            float v = field_value(&grid->points[i], g_field, g_lvl);
            if (wx_is_undef(v)) continue;
            if (v < vmin) vmin = v;
            if (v > vmax) vmax = v;
        }
        if (vmax <= vmin) vmax = vmin + 1.0f;

        /* lat/lon graticule */
        for (int i = 0; i <= 4; ++i) {
            float fy = i / 4.0f;
            int ly = map_b + (int)(fy * (map_t - map_b));
            char s[16]; snprintf(s, sizeof(s), "%5.1f", grid->lat0 + fy * spanlat);
            text(COL_DIM, mp_l + pad, ly - ch / 2, s);
            float fx = i / 4.0f;
            int lx = map_l + (int)(fx * (map_r - map_l));
            char s2[16]; snprintf(s2, sizeof(s2), "%.1f", grid->lon0 + fx * spanlon);
            text(COL_DIM, lx - 2 * cw, map_b - ch, s2);
        }

        /* heatmap */
        int cols = (map_r - map_l) / cw;
        int rows = (map_t - map_b) / ch;
        if (cols < 1) cols = 1;
        if (rows < 1) rows = 1;
        for (int dr = 0; dr < rows; ++dr) {
            int gy = (rows > 1) ? dr * (grid->grid_h - 1) / (rows - 1) : 0;
            for (int dc = 0; dc < cols; ++dc) {
                int gx = (cols > 1) ? dc * (grid->grid_w - 1) / (cols - 1) : 0;
                float v = field_value(&grid->points[gy * grid->grid_w + gx], g_field, g_lvl);
                if (wx_is_undef(v)) continue;
                float rgb[3]; ramp((v - vmin) / (vmax - vmin), rgb);
                text(rgb, map_l + dc * cw, map_b + dr * ch, "\x23");
            }
        }

        /* aircraft marker */
        double aclat, aclon; app_aircraft(&aclat, &aclon);
        if (fabsf(spanlat) > 1e-6f && fabsf(spanlon) > 1e-6f) {
            float fy = (float)((aclat - grid->lat0) / spanlat);
            float fx = (float)((aclon - grid->lon0) / spanlon);
            if (fx >= 0 && fx <= 1 && fy >= 0 && fy <= 1) {
                int ax = map_l + (int)(fx * (map_r - map_l));
                int ay = map_b + (int)(fy * (map_t - map_b));
                text3(1, 1, 1, ax - cw, ay, "[A]");
            }
        }

        /* cursor crosshair + readout in the panel title strip */
        if (hover(map_l, map_b, map_r, map_t)) {
            float fx = (float)(g_curx - map_l) / (float)(map_r - map_l);
            float fy = (float)(g_cury - map_b) / (float)(map_t - map_b);
            int gx = (int)lroundf(fx * (grid->grid_w - 1));
            int gy = (int)lroundf(fy * (grid->grid_h - 1));
            if (gx < 0) gx = 0;
            if (gx >= grid->grid_w) gx = grid->grid_w - 1;
            if (gy < 0) gy = 0;
            if (gy >= grid->grid_h) gy = grid->grid_h - 1;
            float v = field_value(&grid->points[gy * grid->grid_w + gx], g_field, g_lvl);
            text3(0.9f, 0.9f, 0.4f, g_curx, g_cury, "+");
            char rd[80];
            if (wx_is_undef(v)) snprintf(rd, sizeof(rd), "%.2f,%.2f  --",
                                         grid->lat0 + fy * spanlat, grid->lon0 + fx * spanlon);
            else snprintf(rd, sizeof(rd), "%.2f,%.2f  %.1f %s",
                          grid->lat0 + fy * spanlat, grid->lon0 + fx * spanlon, v, FUNIT[g_field]);
            int rw = (int)strlen(rd) * cw;
            text3(0.7f, 1.0f, 1.0f, mp_r - pad - rw, mp_t - ch - 2, rd);
        }

        /* legend with gradient + min/mid/max ticks */
        int ly = mp_b + pad;
        char lo[16], mid[16], hi[16];
        snprintf(lo, sizeof(lo), "%.1f", vmin);
        snprintf(mid, sizeof(mid), "%.1f", (vmin + vmax) * 0.5f);
        snprintf(hi, sizeof(hi), "%.1f", vmax);
        int bar_l = map_l;
        int ncolor = (map_r - map_l) / cw; if (ncolor > 48) ncolor = 48; if (ncolor < 8) ncolor = 8;
        for (int i = 0; i < ncolor; ++i) {
            float rgb[3]; ramp(i / (float)(ncolor - 1), rgb);
            text(rgb, bar_l + i * cw, ly, "\x23");
        }
        text(COL_DIM, bar_l, ly - ch - 2, lo);
        text(COL_DIM, bar_l + ncolor * cw / 2 - cw, ly - ch - 2, mid);
        text(COL_DIM, bar_l + ncolor * cw - 3 * cw, ly - ch - 2, hi);
    }

    /* ---- footer text + spinner ---- */
    char foot[160];
    snprintf(foot, sizeof(foot), "source=%s  res 0.25deg  -  drag/resize  -  hover map for values",
             app_cloud_icon() ? "GFS+ICON" : "GFS");
    text(COL_DIM, l + pad, b + 5, foot);
    if (busy) {
        const char sp[] = "|/-\\";
        char s[2] = { sp[(g_frame / 12) % 4], 0 };
        text(COL_WARN, r - pad - cw, b + 5, s);
    }
}

/* ---- input callbacks ----------------------------------------------------- */
static int click_cb(XPLMWindowID win, int x, int y, XPLMMouseStatus s, void *ref)
{
    (void)win; (void)ref;
    if (s != xplm_MouseDown) return 1;
    for (int i = 0; i < g_nhot; ++i) {
        const hot_t *h = &g_hot[i];
        if (x < h->x0 || x > h->x1 || y < h->y0 || y > h->y1) continue;
        if (h->action >= 0)               g_field = h->action;
        else switch (h->action) {
            case ACT_LVL_DN:  if (g_lvl > 0) g_lvl--; break;
            case ACT_LVL_UP:  if (g_lvl < WX_NUM_LEVELS - 1) g_lvl++; break;
            case ACT_INJECT:  app_set_enabled(!app_enabled()); break;
            case ACT_AUTO:    app_set_auto(!app_auto()); break;
            case ACT_ICON:    app_set_cloud_icon(!app_cloud_icon()); break;
            case ACT_REFRESH: app_refresh_now(); break;
        }
        break;
    }
    return 1;
}

static XPLMCursorStatus cursor_cb(XPLMWindowID w, int x, int y, void *r)
{ (void)w; (void)r; g_curx = x; g_cury = y; return xplm_CursorDefault; }

static void key_cb(XPLMWindowID w, char k, XPLMKeyFlags f, char vk, void *r, int lose)
{ (void)w; (void)k; (void)f; (void)vk; (void)r; (void)lose; }

static int wheel_cb(XPLMWindowID w, int x, int y, int wh, int clicks, void *r)
{ (void)w; (void)x; (void)y; (void)wh; (void)clicks; (void)r; return 1; }

/* ---- public API ---------------------------------------------------------- */
void mapwin_create(void)
{
    if (g_win) return;
    int sw = 0, sh = 0;
    XPLMGetScreenSize(&sw, &sh);

    XPLMCreateWindow_t p;
    memset(&p, 0, sizeof(p));
    p.structSize = sizeof(p);
    p.left   = 100;
    p.right  = 100 + 820;
    p.top    = sh - 80;
    p.bottom = sh - 80 - 540;
    p.visible = 0;
    p.drawWindowFunc       = draw_cb;
    p.handleMouseClickFunc = click_cb;
    p.handleKeyFunc        = key_cb;
    p.handleCursorFunc     = cursor_cb;
    p.handleMouseWheelFunc = wheel_cb;
    p.refcon = NULL;
    p.decorateAsFloatingWindow = xplm_WindowDecorationRoundRectangle;
    p.layer = xplm_WindowLayerFloatingWindows;
    p.handleRightClickFunc = click_cb;

    g_win = XPLMCreateWindowEx(&p);
    if (g_win) {
        XPLMSetWindowTitle(g_win, "ECMWF / GFS Live Weather");
        XPLMSetWindowResizingLimits(g_win, 520, 360, 1600, 1100);
        XPLMSetWindowPositioningMode(g_win, xplm_WindowPositionFree, -1);
    }
}

void mapwin_destroy(void)
{
    if (g_win) { XPLMDestroyWindow(g_win); g_win = NULL; }
}

int mapwin_visible(void)
{
    return g_win && XPLMGetWindowIsVisible(g_win);
}

void mapwin_toggle(void)
{
    if (!g_win) mapwin_create();
    if (g_win) XPLMSetWindowIsVisible(g_win, !XPLMGetWindowIsVisible(g_win));
}
