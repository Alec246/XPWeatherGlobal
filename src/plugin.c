/*
 * HelloXPlane - A minimal X-Plane 12 plugin starter.
 *
 * This file demonstrates the core building blocks of every X-Plane plugin:
 *   1. The five required entry points (XPluginStart/Stop/Enable/Disable/
 *      ReceiveMessage).
 *   2. Reading and writing the simulator's state through datarefs
 *      (XPLMDataAccess).
 *   3. Doing periodic work on the sim's clock with a flight loop
 *      (XPLMProcessing).
 *   4. Adding a menu to X-Plane's plugin menu (XPLMMenus).
 *   5. Writing to X-Plane's Log.txt (XPLMUtilities) for debugging.
 *
 * It is intentionally small and heavily commented so it can be read top to
 * bottom as a learning reference.
 */

#include <string.h>
#include <stdio.h>

#include "XPLMDataAccess.h"
#include "XPLMDisplay.h"
#include "XPLMMenus.h"
#include "XPLMPlugin.h"     /* XPLM_MSG_* inter-plugin/sim message constants */
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

/* ------------------------------------------------------------------------- */
/* Globals                                                                   */
/* ------------------------------------------------------------------------- */

/* Datarefs are looked up once (by string name) and then accessed by the
 * returned opaque handle. Looking them up every frame would be wasteful, so
 * we cache the handles in XPluginEnable. */
static XPLMDataRef g_sim_time_ref   = NULL; /* sim/time/total_running_time_sec (float, read-only) */
static XPLMDataRef g_paused_ref     = NULL; /* sim/time/paused                 (int,   read-only) */

/* Our flight-loop callback identifier (XPLM210+ style). */
static XPLMFlightLoopID g_loop_id   = NULL;

/* Menu plumbing. */
static int          g_menu_container_idx = -1;
static XPLMMenuID   g_menu_id            = NULL;

/* A tiny bit of plugin state toggled from the menu. */
static int          g_logging_enabled    = 0;

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

/* Convenience wrapper around XPLMDebugString that adds our plugin prefix and
 * a newline, the way X-Plane plugins conventionally tag their Log.txt output. */
static void Log(const char *msg)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "HelloXPlane: %s\n", msg);
    XPLMDebugString(buf);
}

/* ------------------------------------------------------------------------- */
/* Flight loop                                                               */
/* ------------------------------------------------------------------------- */

/*
 * Flight-loop callbacks run on X-Plane's main thread, in sync with the sim.
 * The return value controls when we are next called:
 *   > 0  -> call me again in this many seconds
 *   < 0  -> call me again in this many flight loops (frames)
 *   = 0  -> stop calling me
 *
 * Here we ask to be called once per second and, if logging is on, report the
 * current sim time.
 */
static float FlightLoopCallback(float inElapsedSinceLastCall,
                                float inElapsedTimeSinceLastFlightLoop,
                                int   inCounter,
                                void *inRefcon)
{
    (void)inElapsedSinceLastCall;
    (void)inElapsedTimeSinceLastFlightLoop;
    (void)inCounter;
    (void)inRefcon;

    if (g_logging_enabled && g_sim_time_ref != NULL)
    {
        float t      = XPLMGetDataf(g_sim_time_ref);
        int   paused = (g_paused_ref != NULL) ? XPLMGetDatai(g_paused_ref) : 0;

        char buf[128];
        snprintf(buf, sizeof(buf), "t=%.1fs paused=%d", t, paused);
        Log(buf);
    }

    return 1.0f; /* seconds until next call */
}

/* ------------------------------------------------------------------------- */
/* Menu                                                                      */
/* ------------------------------------------------------------------------- */

/* Each menu item carries a void* "refcon" we choose at creation time; the
 * handler switches on it to know which item was picked. */
static void MenuHandler(void *inMenuRef, void *inItemRef)
{
    (void)inMenuRef;

    if (strcmp((const char *)inItemRef, "toggle_logging") == 0)
    {
        g_logging_enabled = !g_logging_enabled;
        Log(g_logging_enabled ? "logging enabled" : "logging disabled");
    }
}

/* ------------------------------------------------------------------------- */
/* Required plugin entry points                                              */
/* ------------------------------------------------------------------------- */

/*
 * XPluginStart is called once when the plugin is loaded. Fill in the name,
 * signature, and description (these show up in the Plugin Admin), and do any
 * one-time setup that does NOT depend on the plugin being enabled.
 *
 * Return 1 on success; return 0 to tell X-Plane to unload the plugin.
 */
PLUGIN_API int XPluginStart(char *outName, char *outSig, char *outDesc)
{
    /* A reverse-DNS-ish signature must be globally unique across all plugins. */
    strcpy(outName, "HelloXPlane");
    strcpy(outSig,  "com.example.helloxplane");
    strcpy(outDesc, "Minimal X-Plane 12 SDK starter: dataref + flight loop + menu.");

    /* Create our submenu hanging off the main Plugins menu. */
    g_menu_container_idx = XPLMAppendMenuItem(
        XPLMFindPluginsMenu(), "HelloXPlane", NULL, 0);

    g_menu_id = XPLMCreateMenu(
        "HelloXPlane", XPLMFindPluginsMenu(), g_menu_container_idx,
        MenuHandler, NULL);

    XPLMAppendMenuItem(g_menu_id, "Toggle logging", (void *)"toggle_logging", 0);

    Log("XPluginStart");
    return 1;
}

/*
 * XPluginStop is called once when the plugin is unloaded. Release everything
 * created in XPluginStart. (Datarefs you only *read* don't need releasing;
 * flight loops, menus, custom datarefs/commands you registered do.)
 */
PLUGIN_API void XPluginStop(void)
{
    if (g_menu_id != NULL)
    {
        XPLMDestroyMenu(g_menu_id);
        g_menu_id = NULL;
    }
    Log("XPluginStop");
}

/*
 * XPluginEnable is called every time the plugin is enabled (at startup, and
 * again if the user toggles it in Plugin Admin). This is the right place to
 * resolve datarefs and start flight loops, since the sim is fully up.
 *
 * Return 1 to accept being enabled; 0 to refuse.
 */
PLUGIN_API int XPluginEnable(void)
{
    g_sim_time_ref = XPLMFindDataRef("sim/time/total_running_time_sec");
    g_paused_ref   = XPLMFindDataRef("sim/time/paused");

    /* Create and start a flight loop (XPLM210+ API). */
    XPLMCreateFlightLoop_t params;
    memset(&params, 0, sizeof(params));
    params.structSize   = sizeof(params);
    params.phase        = xplm_FlightLoop_Phase_AfterFlightModel;
    params.callbackFunc = FlightLoopCallback;
    params.refcon       = NULL;

    g_loop_id = XPLMCreateFlightLoop(&params);
    XPLMScheduleFlightLoop(g_loop_id, 1.0f, 1 /* relative to now */);

    Log("XPluginEnable");
    return 1;
}

/*
 * XPluginDisable is the mirror of XPluginEnable. Stop periodic work here so a
 * disabled plugin is truly idle.
 */
PLUGIN_API void XPluginDisable(void)
{
    if (g_loop_id != NULL)
    {
        XPLMDestroyFlightLoop(g_loop_id);
        g_loop_id = NULL;
    }
    Log("XPluginDisable");
}

/*
 * XPluginReceiveMessage delivers inter-plugin and sim-to-plugin messages
 * (e.g. XPLM_MSG_PLANE_LOADED, XPLM_MSG_AIRPORT_LOADED). We ignore them here
 * but log the aircraft-loaded event as an example.
 */
PLUGIN_API void XPluginReceiveMessage(XPLMPluginID inFrom,
                                      int          inMsg,
                                      void        *inParam)
{
    (void)inFrom;
    (void)inParam;

    if (inMsg == XPLM_MSG_PLANE_LOADED)
        Log("user aircraft loaded");
}
