/*
 * gui.h - In-sim control panel (XPWidgets) for the ECMWF weather plugin.
 *
 * A small floating window with checkboxes (enable / auto-refresh / ICON clouds),
 * a "Refresh now" button, and a live status readout. It drives the plugin only
 * through the app_* controller interface (app.h).
 */
#ifndef GUI_H
#define GUI_H

#ifdef __cplusplus
extern "C" {
#endif

void gui_create(void);    /* build the (initially hidden) window */
void gui_destroy(void);   /* tear it down (XPluginStop)          */
void gui_toggle(void);    /* show if hidden, hide if shown       */
void gui_show(int show);
int  gui_visible(void);
void gui_tick(void);      /* sync checkbox states + status text; call ~1/sec */

#ifdef __cplusplus
}
#endif

#endif /* GUI_H */
