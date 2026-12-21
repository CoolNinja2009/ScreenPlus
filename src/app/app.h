/* Shell process: tray, management UI, configuration owner and engine supervisor. */
#pragma once
#include "../common/common.h"
#include "../common/ipc.h"
#include "../common/util.h"
#include "../common/i18n.h"
#include "../settings/config.h"
#include "../monitor/monitor.h"
#include "../diagnostics/diag.h"

#define WM_SP_ENGINE_EXITED (WM_APP + 60)
#define WM_SP_TRAY          (WM_APP + 61)
#define WM_SP_STATUS        (WM_APP + 62)
#define WM_SP_URLIMPORT     (WM_APP + 63)   /* wParam 0: progress, 1: job finished (lParam: the job) */
#define WM_SP_DEPTH         (WM_APP + 64)   /* wParam 0: progress, 1: job finished (lParam: the job), 2: video frames (lParam: done | total << 16; from the child) */
#define WM_SP_STORE         (WM_APP + 65)   /* lParam: a Store worker's result */
#define WM_SP_UPDATE        (WM_APP + 66)   /* wParam 0: progress, 1: check finished (lParam: the job) */
#define T_SHELL_UPDATE      2               /* shell window timer: the next update check (app.c's own start at 1) */
#define T_SHELL_STARTUP     3               /* shell window timer: the Start with Windows check, once after start */
#define WM_SP_SAMPLES       (WM_APP + 67)   /* wParam 0: progress, 1: check finished (lParam: the job) */
#define T_SHELL_SAMPLES     4               /* shell window timer: the next sample wallpaper update check */
#define T_SHELL_ROTATE      5               /* shell window timer: slideshow and schedule check (rotate.c) */
#define T_SHELL_NOTICE      6               /* one-shot info notice dismissal */
#define T_SHELL_UPKEEP      7               /* shell window timer: library upkeep, once, off the start path */
#define WM_SP_SHELLCMD      (WM_APP + 70)   /* wParam: IpcCommandId, run outside the sender's call */
#define WM_SP_PPTX          (WM_APP + 68)   /* wParam 1: a PowerPoint job finished (lParam: the job; pptx.c) */
#define WM_SP_ENGINE_RESYNC (WM_APP + 71)   /* the engine connected after commands went unsent */
#define WM_SP_FORMAT        (WM_APP + 72)   /* playlist export completed (lParam: worker result) */
#define WM_SP_GAMES         (WM_APP + 73)   /* wParam 0: progress, 1: download finished (lParam: the job) */

enum { NOTICE_NONE = 0, NOTICE_INFO, NOTICE_WARN, NOTICE_ERROR };

typedef struct AppState {
    HINSTANCE        inst;
    HWND             shellWnd;
    Config           cfg;
    MonitorInfo      mons[SP_MAX_MONITORS];
    int              monCount;
    IpcEngineStatus  status;
    int              haveStatus;
    uint64_t         processStart;

    /* supervisor */
    HWND             engineWnd;
    int              engineMissed;   /* a command had no engine window to go to */
    DWORD            enginePid;
    HANDLE           engineProcess;
    HANDLE           engineWait;
    HANDLE           job;
    uint64_t         engineSpawnTime;
    int              crashes;            /* within the current window */
    double           firstCrashAt;
    int              safeMode;
    int              engineGaveUp;       /* stopped after repeated crashes */
    int              restartPending;
    int              engineRestarts;
    wchar_t          engineError[SP_ERR_LEN];

    /* diagnostics */
    double           nativeInitMs;       /* process start -> tray + engine launched */
    int              libraryLoaded;      /* config.ini read cleanly: library_purge may run */
    double           uiReadyMs;          /* process start -> first UI frame */
    double           wallpaperMs;        /* process start -> first wallpaper frame */
    CpuSampler       cpuShell, cpuEngine;
    double           shellCpu, engineCpu;
    size_t           shellMem, engineMem;
    int              engineProcs;

    wchar_t          notice[256];
    int              noticeKind;
    double           noticeAt, noticeRemaining;
    int              noticeHover;
    int              exiting;
    int              startHidden;
} AppState;

extern AppState g_app;
extern uint64_t g_mainEntered;   /* main.c */

int  app_main(HINSTANCE inst, int argc, wchar_t **argv);

void app_save_config(void);                                  /* atomic save + engine reload */
void app_apply_customise(void);                              /* Customise panel: renderers re-read properties + grading */
void app_apply_wallpaper(const wchar_t *wallpaperId, const wchar_t *monitorIdOrNull);
const wchar_t *app_wallpaper_for(const wchar_t *monitorIdOrNull);
void app_set_paused(BOOL paused);
void app_set_audio(BOOL on);
void app_set_display_mode(int mode);                 /* DisplayMode */
void app_set_screensaver(const wchar_t *wallpaperId); /* "": the desktop's default */
void app_next_wallpaper(void);
void app_restart_renderer(void);
void app_exit(void);
void app_show_ui(void);              /* the classic window, or the Bare one when that's chosen and ships */
void app_show_classic_ui(void);     /* the built-in window even when the Bare one is chosen */
int  app_has_bare_ui(void);         /* screenplus-bare-ui ships beside the app */
int  app_open_bare_ui(void);        /* opens it (its own process, one window); 0 if it can't */
void app_notice(int kind, const wchar_t *fmt, ...);
void app_notice_hover(int hot);
void app_refresh_monitors(void);
const IpcMonitorStatus *app_monitor_status(const wchar_t *monitorId);
const wchar_t *app_engine_state_text(int *severity);         /* severity: 0 ok, 1 paused, 2 warn, 3 error */

/* supervisor.c */
BOOL supervisor_start(void);
void supervisor_on_hello(const IpcHello *h);
void supervisor_on_exit(DWORD code, DWORD pid);
void supervisor_on_timer(void);
BOOL supervisor_send(uint32_t cmd, uint32_t arg);
void supervisor_resync(void);
void supervisor_stop(void);
void supervisor_restart(void);
void supervisor_sample_stats(void);

/* cli_server.c: one ScreenPlus.com request (IPC_CLI_REQUEST), answered to replyTo */
int  cli_server_run(const void *request, DWORD size, StrBuf *out);   /* the reply JSON; 1: quit afterwards */
void cli_server_handle(HWND replyTo, const void *request, DWORD size);

/* startup.c */
BOOL startup_set_enabled(BOOL on);
void startup_sync(void);                               /* T_SHELL_STARTUP */

/* library.c */
int  library_import(const wchar_t *const *paths, int count, BOOL applyFirst);
void library_import_dialog(HWND owner, BOOL folder);
void library_import_lively(void);
int  library_auto_import_lively(void); /* silent startup discovery; returns newly-added entries */
int  library_add_samples(void);        /* the bundled samples\ wallpapers, silently; returns newly-added entries */
int  library_migrate_samples(void);    /* Windows: library entries of a sample page move to its program; returns how many */
void library_import_wallpaper_engine(void);
void library_remove(const wchar_t *id);
extern int library_slides_started;     /* presentations the last library_import handed to PowerPoint (pptx.c) */
BOOL library_move(const wchar_t *id, int to);   /* to: 0-based place in the library order; saves */
void library_check_missing(void);
void library_discard(const wchar_t *path, BOOL folder);   /* a removed entry's file or folder: now, or at the next start */
void library_purge(void);              /* startup: what library_discard couldn't delete then */
BOOL library_html_entry(const wchar_t *folder, wchar_t *out, size_t cap);

/* url_import.c: import from a web link (the Library's link button), one job at a time */
enum { URLMODE_AUTO = 0, URLMODE_DOWNLOAD = 1, URLMODE_PAGE = 2 };   /* AUTO: long videos stream */
typedef struct UrlImportState {
    int     busy;
    int     percent;        /* -1: unknown */
    int     failed;         /* text says why the last attempt failed */
    int     finished;       /* jobs finished so far */
    int     lastOk;         /* the last job added (or found) its wallpaper */
    wchar_t text[200];      /* busy: what is happening */
} UrlImportState;
BOOL url_import_start(const wchar_t *url, int mode);   /* FALSE: invalid link (state.text says why) or busy */
BOOL url_import_start_titled(const wchar_t *url, int mode, const wchar_t *title);   /* title: the entry's name (NULL: found) */
void html_unescape(wchar_t *s);                        /* the usual named entities and apostrophes, in place */
void url_import_cancel(void);
void url_import_get(UrlImportState *out);
void url_import_on_event(WPARAM wp, LPARAM lp);        /* WM_SP_URLIMPORT */
void url_import_shutdown(void);
void url_import_sweep(void);                           /* startup: delete half-finished downloads */
void url_import_fetch_thumbs(void);                    /* startup: stream wallpapers without a preview image get it */
BOOL remux_join(const wchar_t *video, const wchar_t *audio, const wchar_t *out);   /* remux.c: one .mkv, no re-encoding */
/* An entry was removed: deletes what Screen+ made for it (its download, a stream's cached address and
 * preview). TRUE when a downloaded wallpaper file was deleted. */
BOOL url_import_forget(const wchar_t *path, const wchar_t *thumb);
BOOL url_import_is_download(const wchar_t *path);      /* a file Screen+ downloaded (removed with its entry) */

/* store.c + store_sources.c: the Store page's catalogue, live wallpapers and still pictures from several sites in
 * one feed (docs/store/sources.md). The UI thread owns this state; the page draws the items `view` lists and asks
 * for what is on screen with store_want. */
#define STORE_VARIANTS 6
enum { STORE_NONE = 0, STORE_LOADING, STORE_READY, STORE_FAILED };
enum { STOREDL_IDLE = 0, STOREDL_WAIT, STOREDL_RUNNING, STOREDL_DONE, STOREDL_FAILED, STOREDL_SITE };   /* SITE: on its page */
enum { SKIND_LIVE = 1, SKIND_STILL = 2 };
enum { SF_CATEGORY = 0, SF_RES, SF_SORT, SF_KIND, SF_SOURCE, SF_COUNT };   /* filters; values index store_filter_names */
typedef struct StoreVariant {
    char  key[128];                    /* the site's name for this file: "4k", "3840x2160", "mp4", or a file name */
    int   w, h;
    float mb;                          /* size as the site states it (MiB), 0 unknown */
} StoreVariant;
typedef struct StoreItem {
    int          source, kind;         /* store_source_name(source); SKIND_* */
    uint32_t     key;                  /* the card's identity: its site and ref */
    char         ref[128];             /* the site's key for its page (an ASCII path or id) */
    char         media[192];           /* the site's key for its preview */
    char         extra[32];            /* another key some sites need (MotionBGS's media id, Wallhaven's file type) */
    wchar_t      title[SP_NAME_LEN];
    wchar_t      badge[8];             /* the site's quality label: "4K", "HD" */
    int          w, h;                 /* resolution when known, else 0 */
    float        mb;
    int          preview, detail, dl;  /* STORE_*: preview, page read; STOREDL_IDLE, _WAIT (page first) or _FAILED */
    int          previewBig;           /* the preview is the site's larger crop */
    int          hashed, dupOf;        /* hash: of the preview; dupOf: 1 + index of the better copy it folds into */
    int          adult;                /* ADULT_*: the adult filter's verdict on its preview (adult_filter.c) */
    uint64_t     hash;
    StoreVariant var[STORE_VARIANTS];  /* the files it comes in */
    int          varCount;
} StoreItem;
typedef struct StoreState {
    StoreItem *items;
    int        count;
    int       *view;                   /* indexes of the items shown, in order: copies and filtered ones left out */
    int        viewCount;
    wchar_t    query[96];              /* "" the latest */
    int        filter[SF_COUNT];
    int        loading;                /* pages are being read (viewCount 0: the first ones) */
    int        more;                   /* a site has another page */
    int        failed;                 /* nothing came and every site failed: error says why */
    wchar_t    error[200];
    wchar_t    notice[300];            /* the adult filter isn't ready: why previews wait ("" none) */
} StoreState;
const StoreState *store_get(void);
const wchar_t *store_source_name(int source);
int  store_filter_names(int which, const wchar_t **names, int cap);   /* SF_*: the choices filter[which] indexes */
void store_set_filter(int which, int value);           /* lists again; which < 0: every filter back to its first choice */
void store_open(void);                                 /* the page is shown: the first time, lists the latest */
BOOL store_search(const wchar_t *query);               /* "" the latest; TRUE: a new listing started */
void store_more(void);                                 /* the next pages, unless some are loading or none are left */
void store_retry(void);                                /* after failed page reads */
void store_want(int index, int pixelW, int detail);    /* a card is near the screen: its preview (+ its page) */
BOOL store_preview_entry(int index, WallpaperEntry *e);    /* TRUE: preview cached; e stands in for the thumbnail loader */
const StoreVariant *store_best(const StoreItem *it);   /* the largest file it comes in, NULL before its page is read */
int  store_dl_state(int index, int *percent);          /* STOREDL_*; percent: -1 unknown */
void store_download(int index);                        /* the best file into the library (again: cancel); _SITE: its page */
void store_page_url(int index, wchar_t *out, size_t cap);
void store_block(int index);                           /* hidden from every listing (and its copies) until reset */
void store_unblock_all(void);                          /* Settings' Reset settings */
void store_on_event(WPARAM wp, LPARAM lp);             /* WM_SP_STORE */
void store_on_import(void);                            /* after url_import_on_event: the queued download may start */
void store_shutdown(void);

/* depth.c: "Make wallpaper cooler" turns an image or video wallpaper into an interactive depth web wallpaper
 * (the entry becomes WP_HTML + WPFLAG_DEPTH). One job at a time; the downloads (ONNX Runtime, the model) are
 * only ever started by the user's own action. depth_infer.c is the --depth child process that runs the model. */
typedef struct DepthState {
    int     busy;
    int     percent;        /* -1: unknown */
    int     failed;         /* text says why the last job failed */
    wchar_t id[SP_ID_LEN];  /* wallpaper being converted; empty: only fetching the files */
    wchar_t text[200];
} DepthState;

/* The depth models on offer (open weights, ONNX, all run by the same ONNX Runtime). */
typedef struct DepthModel {
    const wchar_t *key, *name, *desc;
    const wchar_t *url, *dataUrl;  /* the graph, and its external weights (model.onnx_data) or NULL */
    int64_t        size, dataSize;
    const char    *sha, *dataSha;
    int            v3;             /* Depth Anything 3: input [1,N,3,H,W], output metric depth (far = larger) */
    int            shortSide;      /* the model's working resolution: the picture's shorter side */
    float          cost;           /* compute per frame against Depth Anything 2 Small */
    float          gb;             /* memory one run needs */
    int            user;           /* licensed: downloaded only once its licence is accepted, or the user supplies the .onnx */
    int            splat;          /* SHARP: gives 3D Gaussians for splat.html, pictures only */
} DepthModel;
#define DEPTH_VIDEO_FPS    15      /* depth frames per second of video at most */
#define DEPTH_VIDEO_FRAMES 3600    /* ... and per video: longer ones get fewer per second */
int               depth_model_count(void);
const DepthModel *depth_model(int i);                  /* i out of range: the default (Depth Anything 2 Small) */
int               depth_model_find(const wchar_t *key);  /* -1: unknown */
BOOL              depth_model_ready(int i);            /* its files are downloaded */
void              depth_model_file(int i, wchar_t *out, size_t cap);   /* model.onnx */
void              depth_model_dir(int i, wchar_t *out, size_t cap);    /* its folder: backend record, weights */
BOOL              depth_choose_model(int i, HWND owner);               /* a user model: asks for its .onnx; FALSE: cancelled */
/* SHARP ships with nothing: its fp16 export downloads from SHARP_HF once the user accepts Apple's licence (or they pick their own). */
#define SHARP_HF       L"https://huggingface.co/Cool2009/SHARP-onnx/"
#define SHARP_URL      SHARP_HF L"tree/main"
#define SHARP_LICENCE_URL SHARP_HF L"blob/main/LICENSE"
#define SHARP_TERMS    L"SHARP is Apple's research model. Its licence allows non-commercial research use only. Downloading it (1.3 GB) means you accept that licence."
BOOL              depth_model_accepted(int i);         /* a licensed model's licence was accepted */
void              depth_model_accept(int i);
BOOL              depth_set_model_file(int i, const wchar_t *path);    /* a user model: remembers its .onnx */
BOOL              depth_model_has_weights(const wchar_t *onnx);        /* FALSE: a small graph with no weights file beside it */
void              depth_model_delete(int i);
void              depth_motion_model(wchar_t *out, size_t cap);        /* SegFormer (motion regions): its model.onnx */
BOOL              depth_motion_model_ready(void);
void              depth_motion_model_delete(void);
void              depth_upscale_model(wchar_t *out, size_t cap);       /* Real-ESRGAN Compact ONNX model */
BOOL              upscale_model_ready(void);
void              upscale_model_delete(void);
BOOL              depth_runtime_ready(void);
BOOL              depth_upscale_video_path(const WallpaperEntry *entry, wchar_t *out, size_t cap);
BOOL              depth_upscale_video_ready(const WallpaperEntry *entry);
BOOL              depth_upscale_video_start(const WallpaperEntry *entry);
void              depth_upscale_video_auto(void);
BOOL              upscale_choose(WallpaperEntry *entry, int mode);   /* Customise / CLI: saves it, fetches the model, makes the cache */
typedef struct RealEsrganSession RealEsrganSession;
RealEsrganSession *realesrgan_open(int inputWidth, int inputHeight);
BOOL               realesrgan_run(RealEsrganSession *session, const uint8_t *rgb, uint8_t **bgra, int *outputWidth, int *outputHeight);
void               realesrgan_close(RealEsrganSession *session);
int                realesrgan_video_main(const wchar_t *source, const wchar_t *output, HWND notify);
int                realesrgan_image_main(const wchar_t *source, const wchar_t *output, int displayW, int displayH);

typedef struct AppModelInfo {
    int            index;       /* 0..7 */
    const wchar_t *key;         /* "da2-small", "da2-base", etc. */
    const wchar_t *name;        /* display name */
    const wchar_t *desc;        /* description */
    int64_t        size;        /* total download size */
    BOOL           ready;       /* downloaded and ready */
    BOOL           downloading; /* currently downloading */
} AppModelInfo;

int               model_mgr_count(void);
BOOL              model_mgr_get(int index, AppModelInfo *out);
BOOL              model_mgr_ready(int index);
BOOL              model_mgr_in_use(int index);
BOOL              model_mgr_download(int index);
BOOL              model_mgr_delete(int index);
int               model_mgr_downloading_index(void);
int               model_mgr_adult(int index);    /* the adult filter model a row is (adult_model_at), else -1 */
/* How well this PC runs a model: level 5 very good .. 1 very hard, 0 can't run; seconds: the estimated time
 * for one picture, or for `videoSeconds` of video when that is > 0. */
typedef struct DepthEstimate { int level; double seconds; int gpu; } DepthEstimate;
void depth_estimate(int model, double videoSeconds, DepthEstimate *out);
double depth_video_seconds(const wchar_t *path);       /* a video's length (FFmpeg; cached), 0: unknown */
int  depth_entry_model(const WallpaperEntry *e);       /* the model a depth wallpaper was made with, -1: none */

BOOL depth_ready(void);                                /* runtime and the chosen model are downloaded (cheap check) */
BOOL depth_can_cool(const WallpaperEntry *e);          /* a still picture or a local video that exists (not a GIF) */
BOOL depth_make_file(const wchar_t *image, const wchar_t *outPng);   /* a background's depth map (Rain's depth\<name>.png); FALSE: busy */
BOOL depth_start(const wchar_t *wallpaperId);          /* "" fetches the files only; FALSE: busy or not an image */
void depth_cancel(void);
void depth_get(DepthState *out);
BOOL depth_busy_any(void);                             /* any job runs (one at a time) */
void depth_revert(const wchar_t *wallpaperId);         /* back to the plain image or video; the depth data is kept */
void depth_auto(const wchar_t *wallpaperId);           /* "interactive images" setting: cool this wallpaper if it is a new image */
void depth_auto_all(BOOL fetchMissing);                /* the same for every assigned wallpaper; fetchMissing: the user just switched it on */
void depth_refresh_pages(void);                        /* shell start: pages made by an older build get this one's template */
BOOL webvideo_needed(const wchar_t *path);             /* HEVC with no GPU decoder here: the depth page can't play it */
BOOL webvideo_make(const wchar_t *src, const wchar_t *dst, HANDLE cancel, void (*progress)(int percent));  /* H.264 + AAC, at most 1080p */
void depth_forget(const WallpaperEntry *e);            /* the entry was removed: delete its generated page */
void depth_on_event(WPARAM wp, LPARAM lp);             /* WM_SP_DEPTH */
void depth_shutdown(void);

/* update.c: the "Auto update" setting. Checks GitHub's latest release, downloads a newer installer (size and
 * SHA-256 as GitHub lists them) and runs it silently; setup updates in place and starts Screen+ again. */
typedef struct UpdateState {
    int     busy;
    int     percent;            /* download, -1: unknown */
    int     supported;          /* an installed copy (portable and development builds never update) */
    wchar_t text[200];          /* status line for Settings ("" before the first check) */
} UpdateState;
void update_init(void);                                /* shell start: clears old downloads, arms the first check */
void update_schedule(BOOL soon);                       /* the setting changed: re-arm (soon: check in a few seconds) or stop */
BOOL update_check(BOOL install);                       /* now; install: a newer release is downloaded and installed */
void update_get(UpdateState *out);
void update_on_timer(void);                            /* T_SHELL_UPDATE */
void update_on_event(WPARAM wp, LPARAM lp);            /* WM_SP_UPDATE */
void update_on_ui_closed(BOOL bare);                        /* a ready update waits while the window is open */
void update_shutdown(void);
/* The latest release, shared with samples_update.c: its JSON (json_free it) and version, and one of its assets. */
typedef struct JVal JVal;
JVal *release_latest(wchar_t *version, size_t cap, int v[3], wchar_t *err, size_t errCap);
BOOL  release_asset(const JVal *root, const wchar_t *version, const wchar_t *name, int64_t max,
                    wchar_t *url, size_t urlCap, int64_t *size, char sha[65]);

/* samples_update.c: "Sample wallpaper updates". Compares the downloaded samples with the latest release's
 * (ScreenPlus-<version>-samples.json) and replaces the changed files, by Update or with the setting on. */
typedef struct SamplesState {
    int     busy;
    int     percent;            /* download, -1: unknown */
    int     pending;            /* the last check found changed samples, not yet updated */
    wchar_t text[300];          /* status line for Settings ("" before the first check) */
} SamplesState;
void samples_init(void);                               /* shell start: arms the first check when the setting is on */
void samples_schedule(BOOL soon);                      /* the setting changed */
BOOL samples_check(BOOL install);                      /* now; install: the changed samples are updated */
void samples_get(SamplesState *out);
void samples_on_timer(void);                           /* T_SHELL_SAMPLES */

/* rotate.c: slideshow, shuffle, day/night schedule; app_next_wallpaper lives there too */
const wchar_t *rotate_next_id(void);                   /* what Next would apply, NULL: nothing */
void rotate_init(void);
void rotate_on_timer(void);                            /* T_SHELL_ROTATE */
void rotate_changed(void);                             /* a slideshow or schedule setting changed */
void rotate_play(const wchar_t *from, int minutes);    /* slideshow of a collection ("*" favourites); minutes 0: keep */

/* pptx.c: presentations rendered to a video by PowerPoint (Windows) */
BOOL pptx_is_file(const wchar_t *path);
BOOL pptx_import(const wchar_t *path, BOOL apply);     /* starts the job (TRUE); the entry is added when it's done */
BOOL pptx_set_seconds(const wchar_t *id, int sec);     /* seconds per slide: renders again (or reuses a video) */
BOOL pptx_busy(const wchar_t *id);                     /* PowerPoint is working on this entry */
void pptx_on_event(WPARAM wp, LPARAM lp);              /* WM_SP_PPTX */
void pptx_shutdown(void);                              /* quitting: running jobs stop */
void samples_on_event(WPARAM wp, LPARAM lp);           /* WM_SP_SAMPLES */
void samples_shutdown(void);

/* games.c: the Games playlist, downloaded from the latest release into <data>\games (collection GAMES_COLLECTION). */
typedef struct GamesState {
    int     busy;
    int     percent;            /* download, -1: unknown */
    wchar_t text[300];          /* the last error, or the progress */
} GamesState;
BOOL games_download(const wchar_t *zip, BOOL user);   /* zip: a games zip on disk instead of the release's (NULL) */
void games_get(GamesState *out);
int  games_count(void);                                /* library entries marked WPFLAG_GAME */
void games_dir(wchar_t *out, size_t cap);
void games_on_event(WPARAM wp, LPARAM lp);             /* WM_SP_GAMES */
void games_shutdown(void);
enum { DEPTH_AUTO = 0, DEPTH_CPU = 1, DEPTH_BENCH = 2, DEPTH_CRASHED = 3 };   /* which processor: see depth_infer.c */
int  depth_infer_main(const wchar_t *image, const wchar_t *dir, int mode, int wantPng, const wchar_t *model, int video, HWND notify);   /* ScreenPlus.exe --depth */
int  adult_infer_main(const wchar_t *model, int size, int clipNorm, int classes);   /* ScreenPlus.exe --adult-filter: depth_infer.c */

/* Store adult filter (adult_filter.c): every Store preview is classified on this PC before its card shows it; flagged
 * cards are hidden. The model is the user's choice (setting adult_model, depth.c's k_adultModels; screenplusfilter by
 * default), downloaded the first time the Store needs it, or from the model manager. */
typedef struct AdultModel {
    const wchar_t *key, *name, *desc, *dir;   /* dir: under depth\models */
    const wchar_t *url;
    int64_t        size;
    const char    *sha;
    int            px, clipNorm, classes;     /* input side; CLIP mean/std (else 0.5/0.5); logits, class 0 = safe */
    float          threshold;                 /* 1 - P(safe) at or above: hidden (a miss costs more than a hidden card) */
} AdultModel;
enum { ADULT_UNKNOWN = 0, ADULT_CLEAN = 1, ADULT_FLAGGED = 2, ADULT_UNLISTED = 3 };   /* UNLISTED: not judged (no model), hidden */
int  adult_model_count(void);
const AdultModel *adult_model_at(int i);
int  adult_model_find(const wchar_t *key);                /* -1: unknown */
const AdultModel *adult_model(void);                      /* the chosen one (unknown key: the default, index 0) */
void adult_model_file_for(const AdultModel *m, wchar_t *out, size_t cap);
BOOL adult_model_ready_for(const AdultModel *m);          /* model and ONNX Runtime both there */
BOOL adult_model_ready(void);                             /* the chosen one */
BOOL adult_model_fetch(void);                             /* starts the chosen one's download through the model manager */
BOOL adult_model_choose(const wchar_t *key);              /* sets adult_model (saved), the Store judges again */
void adult_check(uint32_t key, const wchar_t *picture);   /* answer: WM_SP_STORE wParam 1, lParam an AdultVerdict */
typedef struct AdultVerdict { uint32_t key; int verdict; } AdultVerdict;   /* ADULT_*; freed by the receiver */
void adult_on_fetched(int ok, const wchar_t *error);      /* depth.c: the model download ended */
const wchar_t *adult_status(void);                        /* "" working, else why the Store waits */
int  adult_title(const wchar_t *title);                    /* the title says it is adult */
void adult_cleanup(void);                                 /* at start: earlier models and the old central list go */
void adult_model_changed(void);                           /* the chosen model changed: new child, new verdicts */
void adult_resume(void);                                  /* WM_SP_STORE wParam 2: the queue goes on */
void adult_retry(void);                                   /* after a failed download or start */
void adult_forget(void);                                  /* the setting went off */
void adult_shutdown(void);
