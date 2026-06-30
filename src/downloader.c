/*
 * downloader.c - Background-thread launcher for the wxfetch sidecar.
 *
 * POSIX (macOS/Linux): pthread worker + posix_spawn + waitpid.
 * Windows: a worker thread (_beginthreadex) + CreateProcess + WaitForSingleObject.
 *
 * The worker builds the argument list, runs the sidecar to completion, and
 * records success/failure. The main thread only ever calls wx_dl_request /
 * wx_dl_poll / wx_dl_shutdown, all guarded by a mutex.
 */
#include "downloader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if IBM
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#if APL
#include <crt_externs.h>
#define WX_ENVIRON (*_NSGetEnviron())
#else
extern char **environ;
#define WX_ENVIRON environ
#endif
#endif

/* ---- shared state -------------------------------------------------------- */

static wx_dl_config_t g_cfg;
static volatile wx_dl_status_t g_status = WX_DL_IDLE;
static char  g_msg[256];
static double g_req_lat, g_req_lon;

#if IBM
static CRITICAL_SECTION g_lock;
static HANDLE           g_thread = NULL;
static int              g_lock_init = 0;
#define LOCK()   EnterCriticalSection(&g_lock)
#define UNLOCK() LeaveCriticalSection(&g_lock)
#else
static pthread_mutex_t  g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t        g_thread;
static int              g_thread_active = 0;
#define LOCK()   pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
#endif

static void set_done(wx_dl_status_t st, const char *msg)
{
    LOCK();
    g_status = st;
    if (msg) { strncpy(g_msg, msg, sizeof(g_msg) - 1); g_msg[sizeof(g_msg) - 1] = 0; }
    UNLOCK();
}

/* Format the grid argument "WxH" and the numeric args into argv strings. */
static void format_args(double lat, double lon,
                        char *s_lat, char *s_lon, char *s_rad, char *s_grid,
                        char *s_res, char *s_jit, char *s_ovs, char *s_sm, size_t n)
{
    snprintf(s_lat,  n, "%.5f", lat);
    snprintf(s_lon,  n, "%.5f", lon);
    snprintf(s_rad,  n, "%.1f", g_cfg.radius_nm);
    snprintf(s_grid, n, "%dx%d", g_cfg.grid_w, g_cfg.grid_h);
    snprintf(s_res,  n, "%.4f", g_cfg.res_deg);
    snprintf(s_jit,  n, "%.3f", g_cfg.jitter);
    snprintf(s_ovs,  n, "%d", g_cfg.oversample > 0 ? g_cfg.oversample : 1);
    snprintf(s_sm,   n, "%d", g_cfg.cloud_smooth >= 0 ? g_cfg.cloud_smooth : 1);
}

/* ---- platform process launch (runs ON the worker thread) ----------------- */

#if IBM

/* Quote an argument for a Windows command line (handles spaces and quotes). */
static void win_append_quoted(char *dst, size_t cap, const char *arg)
{
    size_t len = strlen(dst);
    if (len && len < cap - 1) dst[len++] = ' ';
    if (len < cap - 1) dst[len++] = '"';
    for (const char *p = arg; *p && len < cap - 2; ++p) {
        if (*p == '"' && len < cap - 3) dst[len++] = '\\';
        dst[len++] = *p;
    }
    if (len < cap - 1) dst[len++] = '"';
    dst[len] = 0;
}

static int run_sidecar(double lat, double lon, char *err, size_t errlen)
{
    char s_lat[32], s_lon[32], s_rad[32], s_grid[32], s_res[32], s_jit[32], s_ovs[32], s_sm[32];
    format_args(lat, lon, s_lat, s_lon, s_rad, s_grid, s_res, s_jit, s_ovs, s_sm, sizeof(s_lat));

    char cmd[4096]; cmd[0] = 0;
    win_append_quoted(cmd, sizeof(cmd), g_cfg.python);
    if (g_cfg.use_module) { win_append_quoted(cmd, sizeof(cmd), "-m");
                            win_append_quoted(cmd, sizeof(cmd), "wxfetch"); }
    win_append_quoted(cmd, sizeof(cmd), "--lat");       win_append_quoted(cmd, sizeof(cmd), s_lat);
    win_append_quoted(cmd, sizeof(cmd), "--lon");       win_append_quoted(cmd, sizeof(cmd), s_lon);
    win_append_quoted(cmd, sizeof(cmd), "--radius-nm"); win_append_quoted(cmd, sizeof(cmd), s_rad);
    win_append_quoted(cmd, sizeof(cmd), "--grid");      win_append_quoted(cmd, sizeof(cmd), s_grid);
    win_append_quoted(cmd, sizeof(cmd), "--out");       win_append_quoted(cmd, sizeof(cmd), g_cfg.out_path);
    if (g_cfg.maps_dir[0]) {
        win_append_quoted(cmd, sizeof(cmd), "--maps");
        win_append_quoted(cmd, sizeof(cmd), g_cfg.maps_dir);
    }
    if (g_cfg.model[0]) {
        win_append_quoted(cmd, sizeof(cmd), "--model");
        win_append_quoted(cmd, sizeof(cmd), g_cfg.model);
    }
    if (g_cfg.res_deg > 0.0f) {
        win_append_quoted(cmd, sizeof(cmd), "--res-deg");
        win_append_quoted(cmd, sizeof(cmd), s_res);
        win_append_quoted(cmd, sizeof(cmd), "--jitter");
        win_append_quoted(cmd, sizeof(cmd), s_jit);
        win_append_quoted(cmd, sizeof(cmd), "--oversample");
        win_append_quoted(cmd, sizeof(cmd), s_ovs);
        win_append_quoted(cmd, sizeof(cmd), "--cloud-smooth");
        win_append_quoted(cmd, sizeof(cmd), s_sm);
    }
    if (g_cfg.cloud_source[0]) {
        win_append_quoted(cmd, sizeof(cmd), "--cloud-source");
        win_append_quoted(cmd, sizeof(cmd), g_cfg.cloud_source);
    }

    if (g_cfg.use_module && g_cfg.pkg_parent[0])
        SetEnvironmentVariableA("PYTHONPATH", g_cfg.pkg_parent);

    STARTUPINFOA si; ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof(pi));

    /* redirect child stdout+stderr to the log file so failures are visible */
    HANDLE hlog = INVALID_HANDLE_VALUE;
    BOOL inherit = FALSE;
    if (g_cfg.log_path[0]) {
        SECURITY_ATTRIBUTES sa; ZeroMemory(&sa, sizeof(sa));
        sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
        hlog = CreateFileA(g_cfg.log_path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hlog != INVALID_HANDLE_VALUE) {
            si.dwFlags |= STARTF_USESTDHANDLES;
            si.hStdOutput = hlog; si.hStdError = hlog;
            inherit = TRUE;
        }
    }

    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, inherit,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (hlog != INVALID_HANDLE_VALUE) CloseHandle(hlog);
    if (!ok) {
        snprintf(err, errlen, "CreateProcess failed (%lu)", (unsigned long)GetLastError());
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (code != 0) { snprintf(err, errlen, "sidecar exit code %lu", (unsigned long)code); return -1; }
    return 0;
}

static unsigned __stdcall worker_main(void *arg)
{
    (void)arg;
    char err[256] = "ok";
    int rc = run_sidecar(g_req_lat, g_req_lon, err, sizeof(err));
    set_done(rc == 0 ? WX_DL_DONE_OK : WX_DL_DONE_ERR, rc == 0 ? "ok" : err);
    return 0;
}

#else /* POSIX */

static char **build_child_env(void)
{
    if (!(g_cfg.use_module && g_cfg.pkg_parent[0])) return WX_ENVIRON;

    char **src = WX_ENVIRON;
    int n = 0; while (src && src[n]) ++n;
    char **env = (char **)calloc((size_t)n + 2, sizeof(char *));
    if (!env) return WX_ENVIRON;

    static char pythonpath[1100];
    snprintf(pythonpath, sizeof(pythonpath), "PYTHONPATH=%s", g_cfg.pkg_parent);

    int j = 0, replaced = 0;
    for (int i = 0; i < n; ++i) {
        if (strncmp(src[i], "PYTHONPATH=", 11) == 0) { env[j++] = pythonpath; replaced = 1; }
        else env[j++] = src[i];
    }
    if (!replaced) env[j++] = pythonpath;
    env[j] = NULL;
    return env;
}

static int run_sidecar(double lat, double lon, char *err, size_t errlen)
{
    char s_lat[32], s_lon[32], s_rad[32], s_grid[32], s_res[32], s_jit[32], s_ovs[32], s_sm[32];
    format_args(lat, lon, s_lat, s_lon, s_rad, s_grid, s_res, s_jit, s_ovs, s_sm, sizeof(s_lat));

    char *argv[36]; int a = 0;
    argv[a++] = g_cfg.python;
    if (g_cfg.use_module) { argv[a++] = (char *)"-m"; argv[a++] = (char *)"wxfetch"; }
    argv[a++] = (char *)"--lat";       argv[a++] = s_lat;
    argv[a++] = (char *)"--lon";       argv[a++] = s_lon;
    argv[a++] = (char *)"--radius-nm"; argv[a++] = s_rad;
    argv[a++] = (char *)"--grid";      argv[a++] = s_grid;
    argv[a++] = (char *)"--out";       argv[a++] = g_cfg.out_path;
    if (g_cfg.maps_dir[0]) {
        argv[a++] = (char *)"--maps"; argv[a++] = g_cfg.maps_dir;
    }
    if (g_cfg.model[0]) {
        argv[a++] = (char *)"--model"; argv[a++] = g_cfg.model;
    }
    if (g_cfg.res_deg > 0.0f) {
        argv[a++] = (char *)"--res-deg";    argv[a++] = s_res;
        argv[a++] = (char *)"--jitter";     argv[a++] = s_jit;
        argv[a++] = (char *)"--oversample";   argv[a++] = s_ovs;
        argv[a++] = (char *)"--cloud-smooth"; argv[a++] = s_sm;
    }
    if (g_cfg.cloud_source[0]) {
        argv[a++] = (char *)"--cloud-source";
        argv[a++] = g_cfg.cloud_source;
    }
    argv[a]   = NULL;

    char **env = build_child_env();

    /* redirect child stdout+stderr to the log file so failures are visible */
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (g_cfg.log_path[0]) {
        posix_spawn_file_actions_addopen(&fa, 1, g_cfg.log_path,
                                         O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&fa, 1, 2);
    }

    pid_t pid;
    int rc = posix_spawnp(&pid, g_cfg.python, &fa, NULL, argv, env);
    posix_spawn_file_actions_destroy(&fa);
    if (env != WX_ENVIRON) free(env);
    if (rc != 0) { snprintf(err, errlen, "spawn failed: %s", strerror(rc)); return -1; }

    int status = 0;
    if (waitpid(pid, &status, 0) < 0) { snprintf(err, errlen, "waitpid failed"); return -1; }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        snprintf(err, errlen, "sidecar exit %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

static void *worker_main(void *arg)
{
    (void)arg;
    char err[256] = "ok";
    int rc = run_sidecar(g_req_lat, g_req_lon, err, sizeof(err));
    set_done(rc == 0 ? WX_DL_DONE_OK : WX_DL_DONE_ERR, rc == 0 ? "ok" : err);
    return NULL;
}

#endif

/* ---- public API ---------------------------------------------------------- */

void wx_dl_init(const wx_dl_config_t *cfg)
{
#if IBM
    if (!g_lock_init) { InitializeCriticalSection(&g_lock); g_lock_init = 1; }
#endif
    LOCK();
    if (cfg) g_cfg = *cfg;
    g_status = WX_DL_IDLE;
    g_msg[0] = 0;
    UNLOCK();
}

int wx_dl_busy(void)
{
    LOCK();
    int busy = (g_status == WX_DL_RUNNING);
    UNLOCK();
    return busy;
}

int wx_dl_request(double lat, double lon)
{
    LOCK();
    if (g_status == WX_DL_RUNNING) { UNLOCK(); return -1; }
    g_req_lat = lat; g_req_lon = lon;
    g_status  = WX_DL_RUNNING;
    g_msg[0]  = 0;
    UNLOCK();

#if IBM
    if (g_thread) { CloseHandle(g_thread); g_thread = NULL; }
    g_thread = (HANDLE)_beginthreadex(NULL, 0, worker_main, NULL, 0, NULL);
    if (!g_thread) { set_done(WX_DL_DONE_ERR, "thread create failed"); return -1; }
#else
    if (g_thread_active) { pthread_join(g_thread, NULL); g_thread_active = 0; }
    if (pthread_create(&g_thread, NULL, worker_main, NULL) != 0) {
        set_done(WX_DL_DONE_ERR, "thread create failed");
        return -1;
    }
    g_thread_active = 1;
#endif
    return 0;
}

wx_dl_status_t wx_dl_poll(char *msg, int msglen)
{
    LOCK();
    wx_dl_status_t st = g_status;
    if ((st == WX_DL_DONE_OK || st == WX_DL_DONE_ERR)) {
        if (msg && msglen > 0) { strncpy(msg, g_msg, (size_t)msglen - 1); msg[msglen - 1] = 0; }
        g_status = WX_DL_IDLE;   /* consume the result */
    }
    UNLOCK();

    if (st == WX_DL_DONE_OK || st == WX_DL_DONE_ERR) {
#if IBM
        if (g_thread) { WaitForSingleObject(g_thread, INFINITE); CloseHandle(g_thread); g_thread = NULL; }
#else
        if (g_thread_active) { pthread_join(g_thread, NULL); g_thread_active = 0; }
#endif
    }
    return st;
}

void wx_open_path(const char *path)
{
    if (!path || !path[0]) return;
#if IBM
    char cmd[1200];
    snprintf(cmd, sizeof(cmd), "explorer \"%s\"", path);
    STARTUPINFOA si; ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof(pi));
    if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    }
#else
#if APL
    const char *prog = "open";
#else
    const char *prog = "xdg-open";
#endif
    char *argv[] = { (char *)prog, (char *)path, NULL };
    pid_t pid;
    if (posix_spawnp(&pid, prog, NULL, NULL, argv, WX_ENVIRON) == 0)
        waitpid(pid, NULL, 0);   /* the launcher returns immediately */
#endif
}

void wx_dl_shutdown(void)
{
#if IBM
    if (g_thread) { WaitForSingleObject(g_thread, INFINITE); CloseHandle(g_thread); g_thread = NULL; }
#else
    if (g_thread_active) { pthread_join(g_thread, NULL); g_thread_active = 0; }
#endif
}
