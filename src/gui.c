/*
 * gui.c - XPWidgets control panel.
 *
 * Layout (top-down): three checkboxes, a Refresh button, then a few caption
 * lines showing live status. Widget events are translated into app_* calls;
 * gui_tick() pushes current state back into the widgets so the panel stays in
 * sync when the menu (or auto-refresh) changes something.
 */
#include "gui.h"
#include "app.h"

#include <string.h>
#include <stdio.h>

#include "XPLMDisplay.h"
#include "XPWidgets.h"
#include "XPStandardWidgets.h"

#define N_STATUS_LINES 6

static XPWidgetID g_win = NULL;
static XPWidgetID g_cb_enable = NULL, g_cb_auto = NULL, g_cb_icon = NULL;
static XPWidgetID g_btn_refresh = NULL;
static XPWidgetID g_status[N_STATUS_LINES];

static void set_check(XPWidgetID cb, int on)
{
    if (cb) XPSetWidgetProperty(cb, xpProperty_ButtonState, on ? 1 : 0);
}

static int widget_cb(XPWidgetMessage msg, XPWidgetID w,
                     intptr_t p1, intptr_t p2)
{
    (void)w;
    if (msg == xpMessage_CloseButtonPushed) {
        gui_show(0);
        return 1;
    }
    if (msg == xpMsg_PushButtonPressed) {
        if ((XPWidgetID)p1 == g_btn_refresh) { app_refresh_now(); return 1; }
    }
    if (msg == xpMsg_ButtonStateChanged) {
        XPWidgetID cb = (XPWidgetID)p1;
        int state = (int)p2;
        if (cb == g_cb_enable)      { app_set_enabled(state);   return 1; }
        if (cb == g_cb_auto)        { app_set_auto(state);      return 1; }
        if (cb == g_cb_icon)        { app_set_cloud_icon(state); return 1; }
    }
    return 0;
}

static XPWidgetID make_checkbox(int l, int t, int r, int b,
                                const char *label, XPWidgetID parent)
{
    XPWidgetID cb = XPCreateWidget(l, t, r, b, 1, label, 0, parent,
                                   xpWidgetClass_Button);
    XPSetWidgetProperty(cb, xpProperty_ButtonType, xpRadioButton);
    XPSetWidgetProperty(cb, xpProperty_ButtonBehavior, xpButtonBehaviorCheckBox);
    return cb;
}

void gui_create(void)
{
    if (g_win) return;

    int sw = 0, sh = 0;
    XPLMGetScreenSize(&sw, &sh);

    const int W = 320, H = 240;
    int l = 80, t = sh - 120;
    int r = l + W, b = t - H;

    g_win = XPCreateWidget(l, t, r, b, 0 /* hidden */, "ECMWF Live Weather",
                           1 /* root */, NULL, xpWidgetClass_MainWindow);
    XPSetWidgetProperty(g_win, xpProperty_MainWindowType, xpMainWindowStyle_MainWindow);
    XPSetWidgetProperty(g_win, xpProperty_MainWindowHasCloseBoxes, 1);
    XPAddWidgetCallback(g_win, widget_cb);

    int x = l + 16;
    int y = t - 30;
    const int row = 24;

    g_cb_enable = make_checkbox(x, y, r - 16, y - 20, "Enable injection", g_win);
    y -= row;
    g_cb_auto   = make_checkbox(x, y, r - 16, y - 20, "Auto-refresh (follow aircraft)", g_win);
    y -= row;
    g_cb_icon   = make_checkbox(x, y, r - 16, y - 20, "Clouds from ICON (DWD)", g_win);
    y -= row + 6;

    g_btn_refresh = XPCreateWidget(x, y, x + 120, y - 22, 1, "Refresh now",
                                   0, g_win, xpWidgetClass_Button);
    XPSetWidgetProperty(g_btn_refresh, xpProperty_ButtonType, xpPushButton);
    y -= row + 10;

    for (int i = 0; i < N_STATUS_LINES; ++i) {
        g_status[i] = XPCreateWidget(x, y, r - 16, y - 18, 1, "",
                                     0, g_win, xpWidgetClass_Caption);
        y -= 20;
    }
}

void gui_destroy(void)
{
    if (g_win) { XPDestroyWidget(g_win, 1 /* destroy children */); g_win = NULL; }
}

int gui_visible(void)
{
    return g_win && XPIsWidgetVisible(g_win);
}

void gui_show(int show)
{
    if (!g_win) return;
    if (show) { XPShowWidget(g_win); gui_tick(); }
    else XPHideWidget(g_win);
}

void gui_toggle(void)
{
    gui_show(!gui_visible());
}

void gui_tick(void)
{
    if (!gui_visible()) return;

    set_check(g_cb_enable, app_enabled());
    set_check(g_cb_auto,   app_auto());
    set_check(g_cb_icon,   app_cloud_icon());

    char buf[512];
    app_status_text(buf, sizeof(buf));

    /* split into lines and push into the caption widgets */
    int line = 0;
    char *s = buf;
    while (line < N_STATUS_LINES) {
        char *nl = strchr(s, '\n');
        if (nl) *nl = 0;
        XPSetWidgetDescriptor(g_status[line], s);
        ++line;
        if (!nl) break;
        s = nl + 1;
    }
    for (; line < N_STATUS_LINES; ++line)
        XPSetWidgetDescriptor(g_status[line], "");
}
