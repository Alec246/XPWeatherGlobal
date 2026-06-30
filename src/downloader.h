/*
 * downloader.h - Run the wxfetch sidecar asynchronously.
 *
 * A download (network + GRIB decode) takes many seconds, so it must never run
 * on X-Plane's main thread. This module launches the sidecar process on a
 * background thread and exposes a poll() the main-thread flight loop checks
 * each cycle. Exactly one download runs at a time.
 */
#ifndef DOWNLOADER_H
#define DOWNLOADER_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WX_DL_IDLE = 0,
    WX_DL_RUNNING,
    WX_DL_DONE_OK,
    WX_DL_DONE_ERR
} wx_dl_status_t;

typedef struct {
    /* Path to the python interpreter, OR to a frozen wxfetch executable. */
    char  python[1024];
    /* Directory that CONTAINS the "wxfetch" package (set as PYTHONPATH).
     * Ignored when use_module == 0. */
    char  pkg_parent[1024];
    /* Where the sidecar writes weather.wxgrid (also read back by the plugin). */
    char  out_path[1024];
    /* The sidecar's stdout+stderr are redirected here (truncated each run) so
     * failures are visible. Empty string disables the redirect. */
    char  log_path[1024];
    /* 1: invoke `python -m wxfetch ...`; 0: invoke `python` as a frozen exe. */
    int   use_module;
    int   grid_w, grid_h;   /* fallback fixed grid (used when res_deg <= 0)     */
    float radius_nm;
    float res_deg;          /* native-resolution spacing; >0 passes --res-deg   */
    float jitter;           /* sample-point jitter (fraction of a cell)          */
    int   oversample;       /* points per data cell per axis (>=1)               */
    int   cloud_smooth;     /* GFS cloud-field smoothing passes (0 = off)         */
    char  maps_dir[1024];   /* if non-empty, sidecar renders overlay PNGs here    */
    char  model[16];        /* "gfs" or "ecmwf"; passed as --model. Empty = omit */
    /* "ecmwf" or "icon"; passed to the sidecar as --cloud-source. Empty = omit. */
    char  cloud_source[16];
} wx_dl_config_t;

/* Store configuration (copied). Call once before requests. */
void wx_dl_init(const wx_dl_config_t *cfg);

/* True while a download thread is in flight. */
int  wx_dl_busy(void);

/*
 * Kick off a download for the given position. Returns 0 if started, -1 if a
 * download is already running (caller should try again later).
 */
int  wx_dl_request(double lat, double lon);

/*
 * Poll the worker. If a download just finished, returns WX_DL_DONE_OK or
 * WX_DL_DONE_ERR (copying a short message into msg) and resets internal state
 * to IDLE so the next request can start. Otherwise returns WX_DL_IDLE or
 * WX_DL_RUNNING. msg may be NULL.
 */
wx_dl_status_t wx_dl_poll(char *msg, int msglen);

/* Join any running worker and release resources. Call from XPluginStop. */
void wx_dl_shutdown(void);

/* Open a file/folder in the OS default handler (xdg-open / open / explorer). */
void wx_open_path(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* DOWNLOADER_H */
