/*
 * app.h - Small controller interface shared by the menu and the GUI panel.
 *
 * Both the Plugins menu (plugin.c) and the widget control panel (gui.c) drive
 * the plugin through these functions so behaviour stays identical regardless of
 * which one the user clicks. Implemented in plugin.c.
 *
 * All functions are main-thread only (called from menu/widget/flight-loop
 * callbacks).
 */
#ifndef APP_H
#define APP_H

#include "wxgrid.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The most recently applied weather grid, or NULL if none is loaded. */
const wx_grid_t *app_grid(void);

/* Current aircraft position (degrees). */
void app_aircraft(double *lat, double *lon);

int  app_enabled(void);
void app_set_enabled(int on);

int  app_auto(void);
void app_set_auto(int on);

int  app_cloud_icon(void);          /* 1 if cloud source is ICON, else 0 */
void app_set_cloud_icon(int icon);

void app_refresh_now(void);         /* force a fetch+apply (enables if needed) */

/* Fill buf with a short multi-line human status (newline-separated). */
void app_status_text(char *buf, int len);

#ifdef __cplusplus
}
#endif

#endif /* APP_H */
