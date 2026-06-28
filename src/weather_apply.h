/*
 * weather_apply.h - Map a loaded wx_grid_t onto X-Plane 12's weather engine.
 *
 * Everything here calls the XPLM420 weather-set API, which is documented as
 * "main thread, pre-flight loop callback only". Call weather_apply_grid from a
 * flight-loop callback, never from a worker thread.
 */
#ifndef WEATHER_APPLY_H
#define WEATHER_APPLY_H

#include "wxgrid.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float radius_nm;     /* horizontal radius of effect per sample point   */
    float max_alt_ft;    /* vertical limit of effect, feet MSL             */
    int   set_airports;  /* also push XPLMSetWeatherAtAirport for airports  */
    int   max_airports;  /* cap on airports per refresh (cost guard)        */
    float default_vis_m; /* visibility used when the grid has none          */
} wx_apply_config_t;

/* Fill cfg with sensible "maximum fidelity" defaults. */
void wx_apply_default_config(wx_apply_config_t *cfg);

/*
 * Apply the entire grid to the sim. Wraps XPLMBeginWeatherUpdate /
 * XPLMEndWeatherUpdate internally and uses non-incremental mode so each refresh
 * fully replaces this plugin's previous records (no stale points).
 *
 * update_immediately: 1 to snap the weather now (use for the first apply or a
 * manual "refresh now"); 0 to let it blend in at the next recalculation.
 *
 * Returns the number of XPLMSetWeatherAt* calls issued, or -1 if the SDK
 * weather-set API is unavailable (built below XPLM420).
 *
 * MUST run on the main thread inside a flight-loop callback.
 */
int weather_apply_grid(const wx_grid_t *g,
                       const wx_apply_config_t *cfg,
                       int update_immediately);

#ifdef __cplusplus
}
#endif

#endif /* WEATHER_APPLY_H */
