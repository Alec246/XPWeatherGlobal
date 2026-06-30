/*
 * mapwin.c - In-sim real-time weather map (Vulkan/Metal safe).
 *
 * Renders a colour-coded heatmap of the live wx_grid_t using only
 * XPLMDrawString (coloured text) + XPLMDrawTranslucentDarkBox, the only drawing
 * primitives that work across the OpenGL/Vulkan/Metal backends. Each frame it:
 *   - computes the selected field's value at every grid point,
 *   - scales it to a blue->red colour ramp,
 *   - draws a grid of coloured glyph cells (geographic: north up, east right),
 *   - overlays the aircraft position, a field/level selector and a legend.
 * Clicks on the selector switch field or vertical level.
 */
#include "mapwin.h"
#include "app.h"

#include <math.h>
#include <string.h>
#include <stdio.h>

#include "XPLMDisplay.h"
#include "XPLMGraphics.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- field model --------------------------------------------------------- */
enum { MF_CLOUD, MF_CBASE, MF_CTOP, MF_T2M, MF_D2M, MF_MSLP,
       MF_PRECIP, MF_VIS, MF_WIND, MF_TLVL, MF_N };

static const char *FNAME[MF_N] = {
    "Cloud", "Base", "Top", "T2m", "Td", "MSLP", "Precip", "Vis", "Wind", "T@lvl" };
static const char *FUNIT[MF_N] = {
    "frac", "m", "m", "C", "C", "hPa", "0-1", "km", "kt", "C" };

static XPLMWindowID g_win = NULL;
static int g_field = MF_CLOUD;
static int g_lvl   = 6;          /* index into the 13 profile levels */

/* clickable hot-rects rebuilt each draw */
typedef struct { int x0, y0, x1, y1, action; } hot_t; /* action: 0..MF_N-1 field, -1 lvl-, -2 lvl+ */
static hot_t g_hot[40];
static int   g_nhot;
static int   g_curx = -1, g_cury = -1;   /* last cursor pos over the window */

/* ---- helpers ------------------------------------------------------------- */
static void ramp(float t, float rgb[3])
{
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    if (t < 0.25f)      { float u = t / 0.25f;          rgb[0] = 0;     rgb[1] = u;     rgb[2] = 1; }
    else if (t < 0.5f)  { float u = (t - 0.25f) / 0.25f; rgb[0] = 0;     rgb[1] = 1;     rgb[2] = 1 - u; }
    else if (t < 0.75f) { float u = (t - 0.5f) / 0.25f;  rgb[0] = u;     rgb[1] = 1;     rgb[2] = 0; }
    else                { float u = (t - 0.75f) / 0.25f; rgb[0] = 1;     rgb[1] = 1 - u; rgb[2] = 0; }
}

/* Selected field's display value at a point, or WX_UNDEF if not available. */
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
        float b = 1e9f; int any = 0;
        for (int k = 0; k < WX_NUM_CLOUDS; ++k)
            if (p->clouds[k].coverage > 0.05f && !wx_is_undef(p->clouds[k].alt_base_m)) {
                b = fminf(b, p->clouds[k].alt_base_m); any = 1;
            }
        return any ? b : WX_UNDEF;
    }
    case MF_CTOP: {
        float t = -1e9f; int any = 0;
        for (int k = 0; k < WX_NUM_CLOUDS; ++k)
            if (p->clouds[k].coverage > 0.05f && !wx_is_undef(p->clouds[k].alt_top_m)) {
                t = fmaxf(t, p->clouds[k].alt_top_m); any = 1;
            }
        return any ? t : WX_UNDEF;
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

static void text(float r, float g, float b, int x, int y, const char *s)
{
    float c[3] = { r, g, b };
    XPLMDrawString(c, x, y, (char *)s, NULL, xplmFont_Basic);
}

/* ---- callbacks ----------------------------------------------------------- */
static void draw_cb(XPLMWindowID win, void *refcon)
{
    (void)refcon;
    int l, t, r, b;
    XPLMGetWindowGeometry(win, &l, &t, &r, &b);
    XPLMDrawTranslucentDarkBox(l, t, r, b);

    int cw = 7, ch = 10;
    XPLMGetFontDimensions(xplmFont_Basic, &cw, &ch, NULL);
    if (cw <= 0) cw = 7;
    if (ch <= 0) ch = 10;

    g_nhot = 0;
    const wx_grid_t *grid = app_grid();
    int y = t - 6 - ch;

    /* title */
    char hdr[128];
    snprintf(hdr, sizeof(hdr), "ECMWF Weather Map - %s [%s]", FNAME[g_field], FUNIT[g_field]);
    text(1, 1, 1, l + 8, y, hdr);
    y -= ch + 4;

    /* control row: Inject / Auto / Refresh (this window is the whole UI) */
    {
        int cx = l + 8;
        char btn[32];
        snprintf(btn, sizeof(btn), "[Inject:%s]", app_enabled() ? "ON" : "OFF");
        text(app_enabled() ? 0.4f : 1.0f, app_enabled() ? 1.0f : 0.5f, 0.4f, cx, y, btn);
        if (g_nhot < 40) g_hot[g_nhot++] = (hot_t){ cx, y - 2, cx + (int)strlen(btn) * cw, y + ch, -10 };
        cx += (int)strlen(btn) * cw + cw;
        snprintf(btn, sizeof(btn), "[Auto:%s]", app_auto() ? "ON" : "OFF");
        text(0.8f, 0.8f, 1.0f, cx, y, btn);
        if (g_nhot < 40) g_hot[g_nhot++] = (hot_t){ cx, y - 2, cx + (int)strlen(btn) * cw, y + ch, -11 };
        cx += (int)strlen(btn) * cw + cw;
        const char *rb = "[Refresh]";
        text(1.0f, 0.9f, 0.5f, cx, y, rb);
        if (g_nhot < 40) g_hot[g_nhot++] = (hot_t){ cx, y - 2, cx + (int)strlen(rb) * cw, y + ch, -12 };
    }
    y -= ch + 4;

    /* field selector row */
    int x = l + 8;
    for (int f = 0; f < MF_N; ++f) {
        int wlab = (int)strlen(FNAME[f]) * cw;
        int sel = (f == g_field);
        text(sel ? 1.0f : 0.6f, sel ? 1.0f : 0.6f, sel ? 0.3f : 0.6f, x, y, FNAME[f]);
        if (g_nhot < 40) { g_hot[g_nhot++] = (hot_t){ x, y - 2, x + wlab, y + ch, f }; }
        x += wlab + cw;                       /* one space between */
        if (x > r - 60) { x = l + 8; y -= ch + 2; }
    }
    y -= ch + 4;

    /* level selector (only meaningful for level fields) */
    if (g_field == MF_WIND || g_field == MF_TLVL) {
        float alt = (grid && grid->n_points > 0) ? grid->points[0].levels[g_lvl].alt_m : 0.0f;
        char lab[64];
        snprintf(lab, sizeof(lab), "Level %d  ~%.0f m", g_lvl, alt);
        text(0.9f, 0.9f, 0.2f, l + 8, y, "[-]");
        g_hot[g_nhot++] = (hot_t){ l + 8, y - 2, l + 8 + 3 * cw, y + ch, -1 };
        text(1, 1, 1, l + 8 + 4 * cw, y, lab);
        int px = l + 8 + 4 * cw + (int)strlen(lab) * cw + cw;
        text(0.9f, 0.9f, 0.2f, px, y, "[+]");
        g_hot[g_nhot++] = (hot_t){ px, y - 2, px + 3 * cw, y + ch, -2 };
        y -= ch + 4;
    }

    int legend_h = ch + 6;
    int lonlab_h = ch + 2;            /* row of longitude labels under the map */
    int gutter   = 6 * cw;            /* left margin for latitude labels        */
    int map_t = y;
    int map_b = b + 8 + legend_h + lonlab_h;
    int map_l = l + 8 + gutter;
    int map_r = r - 8;

    if (!grid || grid->n_points <= 0) {
        text(1, 0.7f, 0.7f, map_l, map_t - ch,
             "No weather grid yet - enable injection and Refresh.");
        return;
    }

    float spanlat = grid->dlat * (grid->grid_h - 1);
    float spanlon = grid->dlon * (grid->grid_w - 1);

    /* value-under-cursor readout (second header line) */
    if (g_curx >= map_l && g_curx <= map_r && g_cury >= map_b && g_cury <= map_t
        && fabsf(spanlat) > 1e-6f && fabsf(spanlon) > 1e-6f) {
        float fx = (float)(g_curx - map_l) / (float)(map_r - map_l);
        float fy = (float)(g_cury - map_b) / (float)(map_t - map_b);
        int gx = (int)lroundf(fx * (grid->grid_w - 1));
        int gy = (int)lroundf(fy * (grid->grid_h - 1));
        if (gx < 0) gx = 0;
        if (gx >= grid->grid_w) gx = grid->grid_w - 1;
        if (gy < 0) gy = 0;
        if (gy >= grid->grid_h) gy = grid->grid_h - 1;
        float v = field_value(&grid->points[gy * grid->grid_w + gx], g_field, g_lvl);
        char rd[96];
        if (wx_is_undef(v))
            snprintf(rd, sizeof(rd), "Cursor %.2f,%.2f  %s: --",
                     grid->lat0 + fy * spanlat, grid->lon0 + fx * spanlon, FNAME[g_field]);
        else
            snprintf(rd, sizeof(rd), "Cursor %.2f,%.2f  %s: %.1f %s",
                     grid->lat0 + fy * spanlat, grid->lon0 + fx * spanlon,
                     FNAME[g_field], v, FUNIT[g_field]);
        text(0.7f, 1.0f, 1.0f, map_l, map_t - 2, rd);
    }
    map_t -= ch + 2;                  /* leave room for the readout line */

    /* min/max for the colour scale */
    float vmin = 1e30f, vmax = -1e30f;
    for (int i = 0; i < grid->n_points; ++i) {
        float v = field_value(&grid->points[i], g_field, g_lvl);
        if (wx_is_undef(v)) continue;
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
    }
    if (vmax <= vmin) vmax = vmin + 1.0f;

    /* latitude labels (left gutter) + longitude labels (row below the map) */
    for (int i = 0; i <= 4; ++i) {
        float fy = i / 4.0f;
        int ly = map_b + (int)(fy * (map_t - map_b));
        char s[16]; snprintf(s, sizeof(s), "%5.1f", grid->lat0 + fy * spanlat);
        text(0.7f, 0.7f, 0.7f, l + 6, ly - ch / 2, s);
        float fx = i / 4.0f;
        int lxp = map_l + (int)(fx * (map_r - map_l));
        char s2[16]; snprintf(s2, sizeof(s2), "%.1f", grid->lon0 + fx * spanlon);
        text(0.7f, 0.7f, 0.7f, lxp - 2 * cw, map_b - ch, s2);
    }

    /* draw the heatmap cells (north up, east right) */
    int cols = (map_r - map_l) / cw;
    int rows = (map_t - map_b) / ch;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    for (int dr = 0; dr < rows; ++dr) {
        int gy = (rows > 1) ? dr * (grid->grid_h - 1) / (rows - 1) : 0;
        for (int dc = 0; dc < cols; ++dc) {
            int gx = (cols > 1) ? dc * (grid->grid_w - 1) / (cols - 1) : 0;
            const wx_point_t *p = &grid->points[gy * grid->grid_w + gx];
            float v = field_value(p, g_field, g_lvl);
            if (wx_is_undef(v)) continue;
            float rgb[3];
            ramp((v - vmin) / (vmax - vmin), rgb);
            text(rgb[0], rgb[1], rgb[2], map_l + dc * cw, map_b + dr * ch, "#");
        }
    }

    /* aircraft marker */
    double aclat, aclon;
    app_aircraft(&aclat, &aclon);
    if (fabsf(spanlat) > 1e-6f && fabsf(spanlon) > 1e-6f) {
        float fy = (float)((aclat - grid->lat0) / spanlat);
        float fx = (float)((aclon - grid->lon0) / spanlon);
        if (fx >= 0 && fx <= 1 && fy >= 0 && fy <= 1) {
            int ax = map_l + (int)(fx * (map_r - map_l));
            int ay = map_b + (int)(fy * (map_t - map_b));
            text(1, 1, 1, ax - cw, ay, "A");
        }
    }

    /* legend */
    int lx = map_l;
    int ly = b + 4;
    char lo[24], hi[24];
    snprintf(lo, sizeof(lo), "%.1f", vmin);
    snprintf(hi, sizeof(hi), "%.1f", vmax);
    text(0.8f, 0.8f, 0.8f, lx, ly, lo);
    int bar_l = lx + (int)strlen(lo) * cw + cw;
    int ncolor = 24;
    for (int i = 0; i < ncolor; ++i) {
        float rgb[3];
        ramp(i / (float)(ncolor - 1), rgb);
        text(rgb[0], rgb[1], rgb[2], bar_l + i * cw, ly, "#");
    }
    text(0.8f, 0.8f, 0.8f, bar_l + ncolor * cw + cw, ly, hi);
}

static int click_cb(XPLMWindowID win, int x, int y, XPLMMouseStatus s, void *ref)
{
    (void)win; (void)ref;
    if (s != xplm_MouseDown) return 1;
    for (int i = 0; i < g_nhot; ++i) {
        const hot_t *h = &g_hot[i];
        if (x >= h->x0 && x <= h->x1 && y >= h->y0 && y <= h->y1) {
            if (h->action >= 0) g_field = h->action;
            else if (h->action == -1 && g_lvl > 0) g_lvl--;
            else if (h->action == -2 && g_lvl < WX_NUM_LEVELS - 1) g_lvl++;
            else if (h->action == -10) app_set_enabled(!app_enabled());
            else if (h->action == -11) app_set_auto(!app_auto());
            else if (h->action == -12) app_refresh_now();
            break;
        }
    }
    return 1;
}

static void key_cb(XPLMWindowID w, char k, XPLMKeyFlags f, char vk, void *r, int lose)
{ (void)w; (void)k; (void)f; (void)vk; (void)r; (void)lose; }

static XPLMCursorStatus cursor_cb(XPLMWindowID w, int x, int y, void *r)
{ (void)w; (void)r; g_curx = x; g_cury = y; return xplm_CursorDefault; }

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
    p.left   = 120;
    p.right  = 120 + 600;
    p.top    = sh - 80;
    p.bottom = sh - 80 - 440;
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
        XPLMSetWindowTitle(g_win, "ECMWF Weather Map");
        XPLMSetWindowResizingLimits(g_win, 360, 240, 1400, 1000);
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
