#include "engine.h"
#include "occlusion.h"
#include "audio_visualizer.h"
#include "now_playing.h"
#include "sysinfo.h"
#include "stills.h"
#include "../common/util.h"
#include "../common/log.h"
#include "../common/paths.h"
#include "../common/ipc.h"
#include "../common/json.h"
#include "../settings/config.h"
#include "../monitor/monitor.h"
#include "../desktop/desktop_host.h"
#include "../renderer/renderer.h"
#include "../renderer/html/wallpaper_api.h"
#include "../diagnostics/diag.h"
#include <wtsapi32.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#define WM_SP_HOST_LOST  (WM_APP + 41)
#define WM_SP_SHELL_GONE (WM_APP + 42)
#define WM_SP_MIC        (WM_APP + 43)

enum { T_OCCLUSION = 1, T_SAFETY, T_DISPLAY, T_REHOST, T_RETRY, T_STATUS, T_WALLPAPER_DATA, T_STILLS, T_RESTACK, T_HELLO, T_REC, T_SHELL };
#define REC_TICK_MS 33               /* recordings play at ~30 Hz; properties every third tick (web pages may rebuild) */

#define MAX_RETRIES 3
#define SAFETY_MS   2000
#define SHELL_RESUME_MS 3000

typedef struct Slot {
    int            used;
    MonitorInfo    mon;
    HWND           hwnd;
    int            shown;
    int            destroying;
    WallpaperEntry wp;            /* id[0] == 0: no wallpaper on this monitor */
    Renderer      *r;
    RenderState    state;
    int            keepFrame;
    int            covered;
    int            fullscreen;    /* the foreground app fills this display */
    int            failures;
    int            failed;        /* safe state: system wallpaper visible */
    int            stillCheck;    /* its still may no longer be the Windows wallpaper (stills_tick looks) */
    double         retryAt;
    double         startedAt;
    wchar_t        error[SP_ERR_LEN];
    unsigned       trackSerial;   /* now-playing state last delivered to this renderer (0: none) */
    Rec            rec[REC_SECTIONS];   /* Customise recordings playing on this wallpaper */
    WallpaperAdjust recBase;            /* the stored look the look recording overrides */
    JVal          *recProps;            /* the property values last played */
} Slot;

static struct {
    HINSTANCE     inst;
    HWND          ctl;
    HWND          shell;
    int           connected;      /* the shell answered our hello */
    int           helloTries;
    int           safeMode;
    Config        cfg;
    DesktopHost   host;
    Slot          slots[SP_MAX_MONITORS];
    int           userPaused, locked, displayOff, sleeping, onBattery, energySaver, disconnected;
    int           fullscreen;     /* on any display (status only; pausing is per display) */
    HWINEVENTHOOK hooks[8];
    int           hookCount;
    HWINEVENTHOOK fullHook;       /* the fullscreen app's window moves and resizes (see watch_fullscreen) */
    DWORD         fullThread;
    HPOWERNOTIFY  pn[3];
    UINT          msgTaskbarCreated;
    uint32_t      nextRid;
    uint64_t      processStart, firstFrame;
    double        initMs, startMs;
    int           rehostAttempts;
    int           restackTicks;   /* T_RESTACK checks left after a Windows wallpaper change */
    wchar_t       lastError[SP_ERR_LEN];
    wchar_t       webview[48];
    HANDLE        shellProcess, shellWait;
    Slot          *mouseSlot;
    int            mouseButtons;
    int            keysOn;                  /* the keyboard is registered for raw input (a game is showing) */
    Slot          *keySlot;                 /* the game that last got a click: keys go there */
    Slot          *keyHeldSlot;             /* where the held keys went down */
    unsigned       keysHeld;                /* bit per forwarded key (key_bit) */
    MonitorInfo    mons[SP_MAX_MONITORS];   /* connected displays (a span slot covers them all) */
    int            monCount;
    int            screensaver;             /* ScreenPlus.scr is running: everything is hidden */
    int            shellHung;               /* Explorer stopped answering: wallpapers paused (see check_shell) */
    ULONGLONG      shellBack;               /* when Explorer answered again; resume waits SHELL_RESUME_MS */
    DWORD          scrPid;
    HANDLE         scrProcess, scrWait;
    int            appPaused;               /* app rules: a pause_apps app is in front */
    DWORD          fgPid;                   /* the foreground process last matched against pause_apps */
    int            fgMatch;
    int            micMuted;                /* app rules: a mute_apps app is using the microphone */
    HKEY           micKey;
    HANDLE         micEvent, micWait;
} E;

static void apply_states(void);
static void keys_sync(void);
static void update_occlusion(void);
static void status_dirty(void);
static RenderState desired_state(const Slot *s, int *keepFrame);
static void retry_schedule(void);

/* ================================================================ slots */

static Slot *slot_by_rid(uint32_t rid)
{
    for (int i = 0; i < SP_MAX_MONITORS; i++)
        if (E.slots[i].used && E.slots[i].r && E.slots[i].r->rid == rid) return &E.slots[i];
    return NULL;
}

static Slot *slot_by_monitor(const wchar_t *id)
{
    for (int i = 0; i < SP_MAX_MONITORS; i++)
        if (E.slots[i].used && str_ieq(E.slots[i].mon.id, id)) return &E.slots[i];
    return NULL;
}

static int slot_is_span(const Slot *s) { return wcscmp(s->mon.id, SP_SPAN_ID) == 0; }
static int slot_width(const Slot *s)  { return s->mon.rect.right - s->mon.rect.left; }
static int slot_height(const Slot *s) { return s->mon.rect.bottom - s->mon.rect.top; }

static Slot *audio_slot(void)
{
    Slot *best = NULL;
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used || (s->wp.type != WP_VIDEO && s->wp.type != WP_HTML && s->wp.type != WP_APP)) continue;
        if (!best || (s->mon.primary && !best->mon.primary)) best = s;
    }
    return best;
}

/* The slot's sound volume 0..100 (0: silent): Sound on, the global volume times the wallpaper's own. The
 * renderers' set_audio and RendererCtx.audio take it as their "on" value. */
static BOOL slot_wants_audio(const Slot *s)
{
    if (!E.cfg.s.audio || E.micMuted || audio_slot() != s) return 0;
    const WallpaperEntry *e = config_find(&E.cfg, s->wp.id);
    int own = e ? entry_volume(e) : entry_volume(&s->wp);
    const Rec *vr = &s->rec[REC_VOLUME];
    if (vr->n && vr->count) own = SP_CLAMP((int)lround(wprec_num(&vr->t[0], vr->n, wprec_pos(vr, wprec_now()))), 0, 100);
    int v = SP_CLAMP(E.cfg.s.volume, 0, 100) * own / 100;
    return v;
}

/* ---- recordings: played from memory (wpapi_live_set), so nothing is written while they run */

static void slot_unload_rec(Slot *s)
{
    for (int k = 0; k < REC_SECTIONS; k++) wprec_free(&s->rec[k]);
    json_free(s->recProps);
    s->recProps = NULL;
    if (s->wp.id[0]) wpapi_live_set(s->wp.id, NULL, NULL);
}

static void slot_load_rec(Slot *s)
{
    slot_unload_rec(s);
    if (!s->wp.id[0]) return;
    wpapi_load_adjust(s->wp.id, &s->recBase);
    int any = 0;
    for (int k = 0; k < REC_SECTIONS; k++) {
        if (!wprec_load(s->wp.id, k, &s->rec[k])) continue;
        if (s->rec[k].paused > 0) wprec_free(&s->rec[k]);    /* paused: the section's own settings hold */
        else any = 1;
    }
    if (any) LOGI(L"display %d: playing a Customise recording", s->mon.index);
}

static int slot_playing(const Slot *s) { return s->used && s->r && s->state == RS_ACTIVE && (s->rec[REC_LOOK].n || s->rec[REC_PROPS].n || s->rec[REC_VOLUME].n); }

static void rec_tick(void)
{
    static unsigned ticks;
    double now = wprec_now();
    int any = 0, props = ++ticks % 3 == 0;
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!slot_playing(s)) continue;
        any = 1;
        WallpaperAdjust a = s->recBase;
        Rec *look = &s->rec[REC_LOOK], *pr = &s->rec[REC_PROPS];
        if (s->rec[REC_VOLUME].n) s->r->vt->set_audio(s->r, slot_wants_audio(s));
        if (look->n) wprec_look(look, wprec_pos(look, now), &a);
        if (pr->n && (props || !s->recProps)) {
            StrBuf b = { 0 };
            double pos = wprec_pos(pr, now);
            sb_puts(&b, "{");
            for (int k = 0; k < pr->count; k++) {
                JVal *v = wprec_value(&pr->t[k], pr->n, pos);
                if (!v) continue;
                if (b.len > 1) sb_puts(&b, ",");
                json_write_string(&b, pr->t[k].key);
                sb_puts(&b, ":");
                json_write(&b, v);
                json_free(v);
            }
            sb_puts(&b, "}");
            json_free(s->recProps);
            s->recProps = b.failed ? NULL : json_parse(b.p, b.len);
            sb_free(&b);
        } else if (!look->n) {
            continue;                               /* only properties, and not their tick */
        }
        wpapi_live_set(s->wp.id, look->n ? &a : NULL, s->recProps);
        if (s->r->vt->apply) s->r->vt->apply(s->r);
    }
    if (!any) KillTimer(E.ctl, T_REC);
}

static void slot_stop_renderer(Slot *s)
{
    slot_unload_rec(s);
    if (s->r) {
        s->r->vt->destroy(s->r);
        s->r = NULL;
    }
    s->trackSerial = 0;
    s->state = RS_STOPPED;
    s->retryAt = 0;
}

static void slot_destroy_window(Slot *s)
{
    if (!s->hwnd) return;
    s->destroying = 1;
    if (IsWindow(s->hwnd)) {
        SetWindowLongPtrW(s->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(s->hwnd);
    }
    s->hwnd = NULL;
    s->shown = 0;
    s->destroying = 0;
}

static void slot_hide(Slot *s)
{
    if (s->hwnd && s->shown) ShowWindow(s->hwnd, SW_HIDE);
    s->shown = 0;
}

static BOOL host_layered(void)
{
    /* Progman (24H2+) has no redirection surface; GDI-drawn children need their own (layered). */
    return E.host.mode == HOSTMODE_PROGMAN;
}

static BOOL slot_ensure_window(Slot *s)
{
    if (s->hwnd && IsWindow(s->hwnd)) return TRUE;
    s->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, SP_WALLPAPER_CLASS, L"Screen+ Wallpaper", WS_POPUP,
                              s->mon.rect.left, s->mon.rect.top, slot_width(s), slot_height(s), NULL, NULL, E.inst, s);
    if (!s->hwnd) {
        str_printf(s->error, SP_COUNTOF(s->error), L"Could not create the wallpaper window (err %lu)", GetLastError());
        return FALSE;
    }
    if (!desktop_host_attach(&E.host, s->hwnd, &s->mon.rect, host_layered())) {
        str_copy(s->error, SP_COUNTOF(s->error), L"Could not attach the wallpaper behind the desktop icons");
        slot_destroy_window(s);
        return FALSE;
    }
    return TRUE;
}

static void slot_fail(Slot *s, const wchar_t *reason, BOOL transient)
{
    wchar_t msg[SP_ERR_LEN];
    str_copy(msg, SP_COUNTOF(msg), reason);   /* reason may alias s->error */
    LOGE(L"display %d (%ls): %ls renderer failed: %ls", s->mon.index, s->mon.name, wallpaper_type_name(s->wp.type), msg);
    str_copy(s->error, SP_COUNTOF(s->error), msg);
    str_copy(E.lastError, SP_COUNTOF(E.lastError), msg);
    slot_stop_renderer(s);
    slot_hide(s);   /* safe state: the regular Windows wallpaper shows through */
    if (E.cfg.s.stillWallpaper) stills_show(&s->mon, &s->wp);
    if (s->startedAt > 0 && time_ms() - s->startedAt > 120000.0) s->failures = 0;   /* ran fine for a while */
    s->failures++;
    if (transient && E.cfg.s.autoRecover && s->failures <= MAX_RETRIES) {
        double delay = 2000.0 * (double)(1 << (s->failures - 1));    /* 2 s, 4 s, 8 s */
        if (wcsstr(msg, L"WebView2 browser process exited") && delay < 10000.0)
            delay = 10000.0;   /* let the shared browser and its profile finish shutting down */
        s->retryAt = time_ms() + delay;
        s->state = RS_RECOVERING;
        retry_schedule();
        LOGW(L"display %d: retry %d/%d in %.0f s", s->mon.index, s->failures, MAX_RETRIES, delay / 1000.0);
    } else {
        s->failed = 1;
        s->state = RS_STOPPED;
        LOGW(L"display %d: renderer stopped; showing the system wallpaper (safe state)", s->mon.index);
    }
    status_dirty();
}

static void slot_start_renderer(Slot *s)
{
    if (!s->wp.id[0] || s->failed || s->r) return;
    if (E.safeMode && s->wp.type != WP_IMAGE) {
        s->failed = 1;
        s->state = RS_STOPPED;
        str_copy(s->error, SP_COUNTOF(s->error), L"Paused in safe mode after repeated engine crashes. Use Restart renderer to try again.");
        slot_hide(s);
        status_dirty();
        return;
    }
    int keep = 0;
    RenderState wanted = desired_state(s, &keep);
    if (wanted != RS_ACTIVE) {
        s->state = wanted;   /* slideshow may switch while a game covers the desktop */
        status_dirty();
        return;
    }
    if (!slot_ensure_window(s)) {
        slot_fail(s, s->error, TRUE);
        return;
    }
    RendererContext ctx;
    ZeroMemory(&ctx, sizeof ctx);
    ctx.hwnd = s->hwnd;
    ctx.notify = E.ctl;
    ctx.rid = ++E.nextRid;
    ctx.wp = &s->wp;
    ctx.width = slot_width(s);
    ctx.height = slot_height(s);
    ctx.dpi = s->mon.dpi;
    ctx.refreshHz = s->mon.refreshHz;
    ctx.audio = slot_wants_audio(s);
    ctx.layered = host_layered();
    wchar_t err[SP_ERR_LEN] = L"";
    double t0 = time_ms();
    switch (s->wp.type) {
    case WP_IMAGE: s->r = image_renderer_create(&ctx, err, SP_COUNTOF(err)); break;
    case WP_VIDEO: s->r = video_renderer_create(&ctx, err, SP_COUNTOF(err)); break;
    case WP_HTML:  s->r = html_renderer_create(&ctx, err, SP_COUNTOF(err)); break;
    case WP_APP:   s->r = app_renderer_create(&ctx, err, SP_COUNTOF(err)); break;
    default: str_copy(err, SP_COUNTOF(err), L"Unknown wallpaper type"); break;
    }
    if (!s->r) {
        BOOL permanent = !file_exists(s->wp.path) || (s->wp.type == WP_HTML && !html_runtime_version(NULL, 0)) ||
                         (s->wp.type == WP_VIDEO && !video_ffmpeg_available(NULL, 0)) || s->wp.type == WP_NONE;
        slot_fail(s, err[0] ? err : L"Renderer could not be created", !permanent);
        return;
    }
    slot_load_rec(s);
    s->startedAt = time_ms();
    s->state = RS_RECOVERING;   /* until the first frame is ready */
    s->keepFrame = -1;
    LOGI(L"display %d: %ls renderer created for '%ls' in %.1f ms", s->mon.index, wallpaper_type_name(s->wp.type), s->wp.name,
         time_ms() - t0);
    apply_states();
}

static void slot_release(Slot *s)
{
    slot_stop_renderer(s);
    slot_destroy_window(s);
    ZeroMemory(s, sizeof *s);
}

static void resolve_wallpaper(const wchar_t *monitorId, WallpaperEntry *out)
{
    ZeroMemory(out, sizeof *out);
    WallpaperEntry *e = config_find(&E.cfg, config_assignment(&E.cfg, monitorId));
    if (e) *out = *e;
}

/* Span: one slot over the bounding box of every display (physical pixels, virtual-screen
 * coordinates), so a single renderer keeps the composition across the monitor edges. */
static void span_monitor(MonitorInfo *out)
{
    *out = E.mons[0];                    /* the primary: dpi, hmon */
    out->refreshHz = 0;
    for (int i = 0; i < E.monCount; i++) {
        UnionRect(&out->rect, &out->rect, &E.mons[i].rect);
        UnionRect(&out->work, &out->work, &E.mons[i].work);
        out->refreshHz = SP_MAX(out->refreshHz, E.mons[i].refreshHz);
    }
    str_copy(out->id, SP_COUNTOF(out->id), SP_SPAN_ID);
    str_printf(out->name, SP_COUNTOF(out->name), L"%d displays (span)", E.monCount);
    out->gdiName[0] = 0;
    out->index = 1;
    out->primary = 1;
}

static void reconcile_slots(void)
{
    MonitorInfo mons[SP_MAX_MONITORS];
    E.monCount = monitor_enumerate(E.mons, SP_MAX_MONITORS);
    int n = E.monCount;
    memcpy(mons, E.mons, sizeof(MonitorInfo) * (size_t)n);
    if (E.cfg.s.displayMode == DM_SPAN && n > 1) {
        span_monitor(&mons[0]);
        n = 1;
    }
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (s->used && !monitor_find(mons, n, s->mon.id)) {
            LOGI(L"display removed: %ls", s->mon.name);
            slot_release(s);
        }
    }
    for (int m = 0; m < n; m++) {
        WallpaperEntry wp;
        resolve_wallpaper(mons[m].id, &wp);
        Slot *s = slot_by_monitor(mons[m].id);
        if (!s) {
            for (int i = 0; i < SP_MAX_MONITORS && !s; i++)
                if (!E.slots[i].used) s = &E.slots[i];
            if (!s) break;
            ZeroMemory(s, sizeof *s);
            s->used = 1;
            s->stillCheck = 1;
            s->mon = mons[m];
            s->wp = wp;
            LOGI(L"display %d: %ls %ldx%ld @%u Hz, %u dpi%ls", mons[m].index, mons[m].name,
                 mons[m].rect.right - mons[m].rect.left, mons[m].rect.bottom - mons[m].rect.top, mons[m].refreshHz,
                 mons[m].dpi, mons[m].primary ? L" (primary)" : L"");
            slot_start_renderer(s);
            continue;
        }
        BOOL geom = !EqualRect(&s->mon.rect, &mons[m].rect);
        s->mon = mons[m];
        BOOL changed = wcscmp(s->wp.id, wp.id) != 0 || s->wp.type != wp.type || !str_ieq(s->wp.path, wp.path);
        if (changed) {
            slot_stop_renderer(s);
            slot_hide(s);
            s->wp = wp;
            s->failures = 0;
            s->failed = 0;
            s->error[0] = 0;
            if (!wp.id[0]) slot_destroy_window(s);
            else slot_start_renderer(s);
        } else {
            str_copy(s->wp.name, SP_COUNTOF(s->wp.name), wp.name);
            if (s->hwnd) {
                desktop_host_position(&E.host, s->hwnd, &s->mon.rect);   /* parent origin may have moved */
                if (geom && s->r) s->r->vt->resize(s->r, slot_width(s), slot_height(s));
            }
        }
    }
    apply_states();
    status_dirty();
}

static void teardown_slots(void)
{
    for (int i = 0; i < SP_MAX_MONITORS; i++)
        if (E.slots[i].used) slot_release(&E.slots[i]);
}

/* A display added, removed or moved: Explorer re-lays the desktop out, so a window attached now can end up
 * outside it (only a restart used to bring it back). Attach everything afresh, as at start. */
static BOOL displays_changed(void)
{
    MonitorInfo now[SP_MAX_MONITORS];
    int n = monitor_enumerate(now, SP_MAX_MONITORS);
    if (n != E.monCount) return TRUE;
    for (int i = 0; i < n; i++) {
        const MonitorInfo *was = monitor_find(E.mons, E.monCount, now[i].id);
        if (!was || !EqualRect(&was->rect, &now[i].rect)) return TRUE;
    }
    return FALSE;
}

static void rehost(const wchar_t *why)
{
    LOGW(L"%ls; re-attaching wallpapers", why);
    teardown_slots();
    if (!desktop_host_discover(&E.host) && ++E.rehostAttempts < 8) {
        SetTimer(E.ctl, T_REHOST, 2000, NULL);      /* wait for Explorer to come back */
        status_dirty();
        return;
    }
    E.rehostAttempts = 0;
    reconcile_slots();
}

/* Keeps every wallpaper above the system wallpaper (desktop_host_restack). */
static void restack(void)
{
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used || !s->hwnd) continue;
        if (desktop_host_restack(&E.host, s->hwnd, &s->mon.rect))
            LOGI(L"display %d: the Windows wallpaper covered the wallpaper; moved back on top", i + 1);
        else if (desktop_host_fit(&E.host, s->hwnd, &s->mon.rect))
            LOGI(L"display %d: the desktop moved under the wallpaper; placed it back on its display", i + 1);
    }
}

/* ================================================================ app rules */

/* pause_apps: is the foreground window's process one of them? Asked on every foreground change (the
 * occlusion debounce), so the answer is kept per process. */
static int foreground_matches(void)
{
    if (!E.cfg.s.pauseApps[0]) { E.fgPid = 0; return 0; }
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (pid && pid == E.fgPid) return E.fgMatch;
    E.fgPid = pid;
    E.fgMatch = 0;
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    if (p) {
        wchar_t path[MAX_PATH];
        DWORD n = SP_COUNTOF(path);
        if (QueryFullProcessImageNameW(p, 0, path, &n)) E.fgMatch = config_rule_has(E.cfg.s.pauseApps, path);
        CloseHandle(p);
    }
    return E.fgMatch;
}

/* mute_apps reads Windows' own microphone record (the taskbar's mic indicator): under ConsentStore\microphone
 * each app that used it has LastUsedTimeStart/Stop, and Stop is 0 while it still records. Packaged apps are
 * keys named by package; desktop apps sit under NonPackaged as their path with '#' for '\'. A registry change
 * notification wakes us; nothing is polled. */
static const wchar_t k_micKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\microphone";

static int mic_key_in_use(HKEY parent, const wchar_t *name)
{
    ULONGLONG start = 0, stop = 1;
    DWORD cb = sizeof start;
    if (RegGetValueW(parent, name, L"LastUsedTimeStart", RRF_RT_REG_QWORD, NULL, &start, &cb) != ERROR_SUCCESS) return 0;
    cb = sizeof stop;
    if (RegGetValueW(parent, name, L"LastUsedTimeStop", RRF_RT_REG_QWORD, NULL, &stop, &cb) != ERROR_SUCCESS) return 0;
    return start && !stop;
}

static int mic_rule_matches(const wchar_t *name, int packaged)
{
    const wchar_t *list = E.cfg.s.muteApps;
    if (config_rule_has(list, L"*")) return 1;
    if (!packaged) {
        const wchar_t *f = wcsrchr(name, L'#');
        return config_rule_has(list, f ? f + 1 : name);
    }
    wchar_t low[256], it[MAX_PATH];             /* "teams.exe" matches MSTeams_8wekyb3d8bbwe */
    str_copy(low, SP_COUNTOF(low), name);
    for (wchar_t *c = low; *c; c++) *c = (wchar_t)towlower(*c);
    for (int i = 0; config_rule_at(list, i, it, SP_COUNTOF(it)); i++) {
        wchar_t *dot = wcsrchr(it, L'.');
        if (dot) *dot = 0;
        if (wcslen(it) >= 3 && wcsstr(low, it)) return 1;
    }
    return 0;
}

static int mic_scan(HKEY k, int packaged)
{
    wchar_t name[512];
    for (DWORD i = 0;; i++) {
        DWORD n = SP_COUNTOF(name);
        LONG rc = RegEnumKeyExW(k, i, name, &n, NULL, NULL, NULL, NULL);
        if (rc == ERROR_NO_MORE_ITEMS) return 0;
        if (rc != ERROR_SUCCESS || (packaged && str_ieq(name, L"NonPackaged"))) continue;
        if (mic_key_in_use(k, name) && mic_rule_matches(name, packaged)) return 1;
    }
}

static void mic_check(void)
{
    int on = 0;
    if (E.micKey) {
        HKEY np;
        on = mic_scan(E.micKey, 1);
        if (!on && RegOpenKeyExW(E.micKey, L"NonPackaged", 0, KEY_READ, &np) == ERROR_SUCCESS) {
            on = mic_scan(np, 0);
            RegCloseKey(np);
        }
    }
    if (on == E.micMuted) return;
    E.micMuted = on;
    LOGI(on ? L"app rules: an app is using the microphone; wallpaper sound muted" : L"app rules: microphone free; sound back");
    for (int i = 0; i < SP_MAX_MONITORS; i++)
        if (E.slots[i].used && E.slots[i].r) E.slots[i].r->vt->set_audio(E.slots[i].r, slot_wants_audio(&E.slots[i]));
    status_dirty();
}

static void CALLBACK mic_changed(void *ctx, BOOLEAN timedOut)
{
    (void)ctx; (void)timedOut;
    if (E.ctl) PostMessageW(E.ctl, WM_SP_MIC, 0, 0);
}

/* One-shot: re-armed before every check so no change between the two is missed. */
static void mic_arm(void)
{
    if (E.micKey && RegNotifyChangeKeyValue(E.micKey, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET |
                                            REG_NOTIFY_THREAD_AGNOSTIC, E.micEvent, TRUE) != ERROR_SUCCESS)
        LOGW(L"app rules: microphone change notification failed");
}

static void mic_unwatch(void)
{
    if (E.micWait) UnregisterWaitEx(E.micWait, INVALID_HANDLE_VALUE);
    if (E.micKey) RegCloseKey(E.micKey);
    if (E.micEvent) CloseHandle(E.micEvent);
    E.micWait = E.micEvent = NULL;
    E.micKey = NULL;
}

/* Watches only while mute_apps has an entry. */
static void mic_watch(void)
{
    int want = E.cfg.s.muteApps[0] != 0;
    if (want && !E.micKey) {
        if (RegOpenKeyExW(HKEY_CURRENT_USER, k_micKey, 0, KEY_READ | KEY_NOTIFY, &E.micKey) != ERROR_SUCCESS) E.micKey = NULL;
        E.micEvent = E.micKey ? CreateEventW(NULL, FALSE, FALSE, NULL) : NULL;
        if (!E.micEvent || !RegisterWaitForSingleObject(&E.micWait, E.micEvent, mic_changed, NULL, INFINITE, WT_EXECUTEDEFAULT))
            E.micWait = NULL;
        if (E.micWait) mic_arm();
        else {
            LOGW(L"app rules: can't watch the microphone");
            mic_unwatch();
        }
    } else if (!want && E.micKey) {
        mic_unwatch();
    }
    mic_check();
}

/* ================================================================ adaptive state */

static RenderState desired_state(const Slot *s, int *keepFrame)
{
    *keepFrame = 0;
    if (E.sleeping || E.displayOff || E.disconnected || (E.locked && E.cfg.s.suspendOnLock)) return RS_SUSPENDED;
    if (E.shellHung) return RS_SUSPENDED;
    if (E.screensaver) {                 /* nothing to see; the frame stays for the moment it ends */
        *keepFrame = 1;
        return RS_SUSPENDED;
    }
    if (E.userPaused || E.appPaused || (E.cfg.s.pauseOnBattery && (E.onBattery || E.energySaver))) {
        *keepFrame = 1;
        return RS_SUSPENDED;
    }
    if (E.cfg.s.pauseOnFullscreen && s->fullscreen) {
        *keepFrame = !s->covered;
        return RS_SUSPENDED;
    }
    if (E.cfg.s.pauseWhenCovered && s->covered) return RS_OCCLUDED;
    return RS_ACTIVE;
}

/* A failed renderer has no state transition of its own. Arm its retry only while the
 * display can show it; fullscreen, lock and sleep cannot consume the retry budget. */
static void retry_schedule(void)
{
    double next = 0, now = time_ms();
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        int keep = 0;
        if (!s->used || s->retryAt <= 0 || desired_state(s, &keep) != RS_ACTIVE) continue;
        if (!next || s->retryAt < next) next = s->retryAt;
    }
    if (next) SetTimer(E.ctl, T_RETRY, (UINT)SP_MAX(1.0, next - now), NULL);
    else KillTimer(E.ctl, T_RETRY);
}

static void apply_states(void)
{
    int anyRunning = 0, activated = 0;
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used) continue;
        if (!s->r && !s->failed && !s->retryAt && s->wp.id[0]) {
            int keep = 0;
            if (desired_state(s, &keep) == RS_ACTIVE) slot_start_renderer(s);
        }
        if (!s->r) continue;
        int keep = 0;
        RenderState st = desired_state(s, &keep);
        if (st != s->state || keep != s->keepFrame) {
            if (s->state != RS_RECOVERING || st != s->state)
                LOGD(L"display %d: %ls -> %ls", s->mon.index, render_state_name(s->state), render_state_name(st));
            s->r->vt->set_state(s->r, st, keep);
            activated |= st == RS_ACTIVE && s->state != RS_ACTIVE;
            s->state = st;
            s->keepFrame = keep;
            status_dirty();
        }
        if (st == RS_ACTIVE || st == RS_OCCLUDED) anyRunning = 1;
    }
    int playing = 0;                     /* recordings run only on shown, active displays */
    for (int i = 0; i < SP_MAX_MONITORS; i++) playing |= slot_playing(&E.slots[i]);
    if (playing) SetTimer(E.ctl, T_REC, REC_TICK_MS, NULL);
    else KillTimer(E.ctl, T_REC);
    /* The low-rate safety re-check only runs while something can render. */
    if (anyRunning) SetTimer(E.ctl, T_SAFETY, SAFETY_MS, NULL);
    else KillTimer(E.ctl, T_SAFETY);
    /* The data tick only feeds ACTIVE displays and stops itself when none wants audio, system or
     * track data. A display that just became active (first frame after start, uncovered, resumed)
     * may want it while another display's wallpaper doesn't: look again. */
    if (activated) SetTimer(E.ctl, T_WALLPAPER_DATA, 1, NULL);
    keys_sync();
    if (activated && E.cfg.s.stillWallpaper) SetTimer(E.ctl, T_STILLS, 3000, NULL);   /* a page grabs once it draws */
    retry_schedule();
}

static void CALLBACK win_event(HWINEVENTHOOK hook, DWORD ev, HWND hwnd, LONG idObject, LONG idChild, DWORD tid, DWORD time);

/* Our windows are children of Explorer's desktop window. Leaving a fullscreen app has, now and then, left Explorer
 * (taskbar, Start, Alt-Tab) not responding while a wallpaper played, until the wallpaper paused (lock, sleep) or
 * Windows closed Explorer. So while Explorer doesn't answer (IsHungAppWindow: no messages read for 5 s), every
 * wallpaper pauses; it plays again SHELL_RESUME_MS after Explorer answers. Checked on T_SAFETY, and every second
 * on T_SHELL while paused for it. */
static void check_shell(void)
{
    HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
    int hung = (E.host.progman && IsWindow(E.host.progman) && IsHungAppWindow(E.host.progman)) ||
               (tray && IsHungAppWindow(tray));
    ULONGLONG now = GetTickCount64();
    if (hung) {
        E.shellBack = 0;
        if (!E.shellHung) {
            E.shellHung = 1;
            LOGW(L"Explorer is not responding: wallpapers paused until it answers");
            SetTimer(E.ctl, T_SHELL, 1000, NULL);
            apply_states();
        }
        return;
    }
    if (!E.shellHung) return;
    if (!E.shellBack) { E.shellBack = now; return; }
    if (now - E.shellBack < SHELL_RESUME_MS) return;
    E.shellHung = 0;
    E.shellBack = 0;
    KillTimer(E.ctl, T_SHELL);
    LOGW(L"Explorer is responding again: wallpapers resumed");
    apply_states();
    update_occlusion();
}

/* Leaving fullscreen in place (F11 in a browser or player, a game going windowed) changes no foreground
 * window and shows or hides nothing, so none of the global hooks fire; and with every display paused the
 * safety re-check is off. So while an app is fullscreen, its own thread's window moves and resizes are
 * watched too (scoped to that thread: a global location hook would wake us for every cursor move). */
static void watch_fullscreen(int any)
{
    DWORD pid = 0, tid = 0;
    HWND fg = any ? GetForegroundWindow() : NULL;
    if (fg) tid = GetWindowThreadProcessId(fg, &pid);
    if (tid == E.fullThread && (E.fullHook || !tid)) return;
    if (E.fullHook) UnhookWinEvent(E.fullHook);
    E.fullHook = tid ? SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, NULL, win_event, pid, tid,
                                       WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS)
                     : NULL;
    E.fullThread = E.fullHook ? tid : 0;
}

/* Per display. A span slot is covered only when every display is, and counts a fullscreen app on
 * any of them (it freezes, keeping its frame on the displays that still show it). */
static void update_occlusion(void)
{
    OcclusionResult o;
    occlusion_compute(E.mons, E.monCount, &o);
    int changed = 0, any = 0;
    for (int i = 0; i < E.monCount; i++) any |= o.fullscreen[i];
    for (int k = 0; k < SP_MAX_MONITORS; k++) {
        Slot *s = &E.slots[k];
        if (!s->used) continue;
        int covered = 0, full = 0;
        if (slot_is_span(s)) {
            covered = E.monCount > 0;
            for (int i = 0; i < E.monCount; i++) { covered &= o.covered[i]; full |= o.fullscreen[i]; }
        } else {
            for (int i = 0; i < E.monCount; i++)
                if (str_ieq(E.mons[i].id, s->mon.id)) { covered = o.covered[i]; full = o.fullscreen[i]; break; }
        }
        if (s->fullscreen != full)
            LOGI(L"display %d: fullscreen application %ls", s->mon.index, full ? L"detected" : L"closed");
        if (s->covered != covered || s->fullscreen != full) changed = 1;
        s->covered = covered;
        s->fullscreen = full;
    }
    E.fullscreen = any;
    watch_fullscreen(any);
    int app = foreground_matches();
    if (app != E.appPaused) {
        LOGI(L"app rules: %ls", app ? L"a pause app is in front; pausing" : L"pause app left; resuming");
        E.appPaused = app;
        changed = 1;
        status_dirty();
    }
    if (changed) apply_states();
}

static void CALLBACK screensaver_exited(void *ctx, BOOLEAN timedOut)
{
    (void)timedOut;
    if (E.ctl) PostMessageW(E.ctl, SP_MSG_SCREENSAVER, 0, (LPARAM)(uintptr_t)ctx);
}

static void screensaver_unwatch(void)
{
    if (E.scrWait) UnregisterWaitEx(E.scrWait, NULL);   /* the callback only posts: no need to wait */
    if (E.scrProcess) CloseHandle(E.scrProcess);
    E.scrWait = E.scrProcess = NULL;
}

/* ScreenPlus.scr started or ended. Watching its process covers a crash or a kill. */
static void on_screensaver(int started, DWORD pid)
{
    if (started) {
        screensaver_unwatch();
        E.scrPid = pid;
        E.scrProcess = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!E.scrProcess ||
            !RegisterWaitForSingleObject(&E.scrWait, E.scrProcess, screensaver_exited, (void *)(uintptr_t)pid, INFINITE,
                                         WT_EXECUTEONLYONCE)) {
            screensaver_unwatch();
            return;                         /* already gone */
        }
        E.screensaver = 1;
        LOGI(L"screensaver started (pid %lu): suspending wallpapers", pid);
    } else {
        if (!E.screensaver || pid != E.scrPid) return;
        screensaver_unwatch();
        E.screensaver = 0;
        LOGI(L"screensaver ended: resuming wallpapers");
        SetTimer(E.ctl, T_OCCLUSION, 150, NULL);
    }
    apply_states();
    status_dirty();
}

/* Wallpaper input is intentionally opt-in and restricted to the real desktop
 * surface.  The host windows remain HTTRANSPARENT, so icons and taskbar keep
 * normal behaviour; raw input gives the wallpaper trusted hover/click events
 * only when the pointer is actually over Progman/WorkerW. */
static BOOL cursor_is_desktop(void)
{
    POINT p;
    if (!GetCursorPos(&p)) return FALSE;
    HWND h = WindowFromPoint(p);
    HWND root = h ? GetAncestor(h, GA_ROOT) : NULL;
    wchar_t cls[32] = L"";
    if (root) GetClassNameW(root, cls, SP_COUNTOF(cls));
    return str_ieq(cls, L"Progman") || str_ieq(cls, L"WorkerW");
}

static Slot *slot_at_cursor(void)
{
    POINT p;
    if (!GetCursorPos(&p)) return NULL;
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used || !s->r || s->state != RS_ACTIVE || !PtInRect(&s->mon.rect, p)) continue;
        if (!s->r->vt->wants || !s->r->vt->input || !(s->r->vt->wants(s->r) & RENDER_WANT_INPUT)) continue;
        return s;
    }
    return NULL;
}

static void dispatch_mouse(Slot *s, int kind, int button, int wheel)
{
    if (!s || !s->r || !s->r->vt->input) return;
    POINT p;
    if (!GetCursorPos(&p)) return;
    RendererInput in = { kind, p.x - s->mon.rect.left, p.y - s->mon.rect.top, button, E.mouseButtons, wheel };
    s->r->vt->input(s->r, &in);
}

static void handle_raw_mouse(HRAWINPUT raw)
{
    UINT bytes = 0;
    if (GetRawInputData(raw, RID_INPUT, NULL, &bytes, sizeof(RAWINPUTHEADER)) != 0 || bytes > sizeof(RAWINPUT)) return;
    RAWINPUT ri;
    if (GetRawInputData(raw, RID_INPUT, &ri, &bytes, sizeof(RAWINPUTHEADER)) != bytes || ri.header.dwType != RIM_TYPEMOUSE) return;
    if (!cursor_is_desktop()) {
        if (E.mouseSlot) { dispatch_mouse(E.mouseSlot, RIN_LEAVE, 0, 0); E.mouseSlot = NULL; }
        /* Keep the held buttons true off the desktop too: a release over a window or the taskbar would otherwise leave
         * the button "down" in every later message. */
        USHORT g = ri.data.mouse.usButtonFlags;
        if (g & RI_MOUSE_LEFT_BUTTON_DOWN) E.mouseButtons |= 1;
        if (g & RI_MOUSE_RIGHT_BUTTON_DOWN) E.mouseButtons |= 2;
        if (g & RI_MOUSE_MIDDLE_BUTTON_DOWN) E.mouseButtons |= 4;
        if (g & RI_MOUSE_LEFT_BUTTON_UP) E.mouseButtons &= ~1;
        if (g & RI_MOUSE_RIGHT_BUTTON_UP) E.mouseButtons &= ~2;
        if (g & RI_MOUSE_MIDDLE_BUTTON_UP) E.mouseButtons &= ~4;
        return;
    }
    Slot *s = slot_at_cursor();
    if (s && !E.cfg.s.htmlMouse && !(s->wp.flags & WPFLAG_GAME)) s = NULL;   /* games take the mouse regardless */
    if (s && (s->wp.flags & WPFLAG_GAME) && (ri.data.mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN)) E.keySlot = s;
    if (s != E.mouseSlot) {
        if (E.mouseSlot) dispatch_mouse(E.mouseSlot, RIN_LEAVE, 0, 0);
        E.mouseSlot = s;
    }
    USHORT f = ri.data.mouse.usButtonFlags;
    if (f & RI_MOUSE_LEFT_BUTTON_DOWN) E.mouseButtons |= 1;
    if (f & RI_MOUSE_RIGHT_BUTTON_DOWN) E.mouseButtons |= 2;
    if (f & RI_MOUSE_MIDDLE_BUTTON_DOWN) E.mouseButtons |= 4;
    if (s && (ri.data.mouse.lLastX || ri.data.mouse.lLastY)) dispatch_mouse(s, RIN_MOVE, 0, 0);
    if (s && (f & RI_MOUSE_LEFT_BUTTON_DOWN)) dispatch_mouse(s, RIN_DOWN, 0, 0);
    if (s && (f & RI_MOUSE_RIGHT_BUTTON_DOWN)) dispatch_mouse(s, RIN_DOWN, 1, 0);
    if (s && (f & RI_MOUSE_MIDDLE_BUTTON_DOWN)) dispatch_mouse(s, RIN_DOWN, 2, 0);
    if (s && (f & RI_MOUSE_BUTTON_4_DOWN)) dispatch_mouse(s, RIN_DOWN, 3, 0);
    if (s && (f & RI_MOUSE_WHEEL)) dispatch_mouse(s, RIN_WHEEL, 0, (short)ri.data.mouse.usButtonData);
    if (s && (f & RI_MOUSE_LEFT_BUTTON_UP)) dispatch_mouse(s, RIN_UP, 0, 0);
    if (s && (f & RI_MOUSE_RIGHT_BUTTON_UP)) dispatch_mouse(s, RIN_UP, 1, 0);
    if (s && (f & RI_MOUSE_MIDDLE_BUTTON_UP)) dispatch_mouse(s, RIN_UP, 2, 0);
    if (f & RI_MOUSE_LEFT_BUTTON_UP) E.mouseButtons &= ~1;
    if (f & RI_MOUSE_RIGHT_BUTTON_UP) E.mouseButtons &= ~2;
    if (f & RI_MOUSE_MIDDLE_BUTTON_UP) E.mouseButtons &= ~4;
}

/* Games (WPFLAG_GAME) get Space, Enter and the arrow keys while the desktop itself has the keyboard (the user
 * clicked it): never other keys, never while any other window is in front. The keyboard is registered for raw input
 * only while a game is showing (keys_sync). Keys go to the game under the pointer, else the one last clicked, else
 * the first one showing; held keys are let go when the desktop loses the keyboard. */
static const WORD k_gameKeys[] = { VK_SPACE, VK_RETURN, VK_LEFT, VK_UP, VK_RIGHT, VK_DOWN };

static int key_bit(WORD vk)
{
    for (int i = 0; i < (int)SP_COUNTOF(k_gameKeys); i++)
        if (k_gameKeys[i] == vk) return i;
    return -1;
}

static BOOL slot_is_game(const Slot *s)
{
    return s && s->used && s->r && s->state == RS_ACTIVE && (s->wp.flags & WPFLAG_GAME) && s->r->vt->input;
}

static BOOL desktop_has_keyboard(void)
{
    HWND f = GetForegroundWindow();
    HWND root = f ? GetAncestor(f, GA_ROOT) : NULL;
    wchar_t cls[32] = L"";
    if (root) GetClassNameW(root, cls, SP_COUNTOF(cls));
    return str_ieq(cls, L"Progman") || str_ieq(cls, L"WorkerW");
}

static void send_key(Slot *s, int kind, WORD vk, int repeat)
{
    RendererInput in = { kind, 0, 0, 0, 0, 0, vk, repeat };
    s->r->vt->input(s->r, &in);
}

static void keys_release(void)
{
    if (E.keysHeld && slot_is_game(E.keyHeldSlot))
        for (int i = 0; i < (int)SP_COUNTOF(k_gameKeys); i++)
            if (E.keysHeld & (1u << i)) send_key(E.keyHeldSlot, RIN_KEYUP, k_gameKeys[i], 0);
    E.keysHeld = 0;
    E.keyHeldSlot = NULL;
}

static Slot *key_target(void)
{
    Slot *s = slot_at_cursor();
    if (slot_is_game(s)) return s;
    if (slot_is_game(E.keySlot)) return E.keySlot;
    for (int i = 0; i < SP_MAX_MONITORS; i++)
        if (slot_is_game(&E.slots[i])) return &E.slots[i];
    return NULL;
}

static void handle_raw_key(const RAWKEYBOARD *k)
{
    int bit = key_bit(k->VKey);
    if (bit < 0) return;
    BOOL up = (k->Flags & RI_KEY_BREAK) != 0;
    if (!desktop_has_keyboard()) {
        keys_release();
        return;
    }
    Slot *s = E.keysHeld ? E.keyHeldSlot : key_target();
    if (!slot_is_game(s)) {
        E.keysHeld = 0;
        E.keyHeldSlot = NULL;
        if (up || !(s = key_target())) return;
    }
    unsigned m = 1u << bit;
    if (up) {
        if (!(E.keysHeld & m)) return;
        E.keysHeld &= ~m;
        send_key(s, RIN_KEYUP, k->VKey, 0);
        if (!E.keysHeld) E.keyHeldSlot = NULL;
        return;
    }
    int repeat = (E.keysHeld & m) != 0;
    E.keysHeld |= m;
    E.keyHeldSlot = s;
    send_key(s, RIN_KEYDOWN, k->VKey, repeat);
}

static void handle_raw_input(HRAWINPUT raw)
{
    RAWINPUTHEADER h;
    UINT bytes = sizeof h;
    if (GetRawInputData(raw, RID_HEADER, &h, &bytes, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
    if (h.dwType == RIM_TYPEMOUSE) {
        handle_raw_mouse(raw);
        return;
    }
    if (h.dwType != RIM_TYPEKEYBOARD) return;
    RAWINPUT ri;
    bytes = sizeof ri;
    if (GetRawInputData(raw, RID_INPUT, &ri, &bytes, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
    handle_raw_key(&ri.data.keyboard);
}

/* The keyboard is registered only while a game shows: no other wallpaper ever sees a key. */
static void keys_sync(void)
{
    int want = 0;
    for (int i = 0; i < SP_MAX_MONITORS; i++) want |= slot_is_game(&E.slots[i]);
    if (!want) keys_release();
    if (want == E.keysOn || !E.ctl) return;
    RAWINPUTDEVICE kb = { 0x01, 0x06, want ? RIDEV_INPUTSINK : RIDEV_REMOVE, want ? E.ctl : NULL };
    if (RegisterRawInputDevices(&kb, 1, sizeof kb)) {
        E.keysOn = want;
        LOGI(L"game keys %ls", want ? L"on" : L"off");
    } else LOGW(L"could not %ls the keyboard for games (err %lu)", want ? L"register" : L"release", GetLastError());
    if (!want) E.keySlot = NULL;
}

static void wallpaper_data_tick(void)
{
    int wantSystem = 0, wantAudio = 0, wantTrack = 0;
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used || !s->r || s->state != RS_ACTIVE || !s->r->vt->wants) continue;
        int w = s->r->vt->wants(s->r);
        wantSystem |= (w & RENDER_WANT_SYSINFO) != 0;
        wantAudio |= (w & RENDER_WANT_AUDIO) != 0;
        wantTrack |= (w & RENDER_WANT_TRACK) != 0;
    }
    if (!wantSystem && !wantTrack && !(wantAudio && E.cfg.s.htmlAudio)) {
        KillTimer(E.ctl, T_WALLPAPER_DATA); audio_visualizer_stop(); now_playing_stop(); return;
    }
    /* Started at 1 ms to fire at once; steady rate: the spectrum at 30 Hz (Wallpaper Engine's
     * rate, each feed is a script the page compiles), everything else at 250 ms. */
    BOOL audioOn = wantAudio && E.cfg.s.htmlAudio;
    SetTimer(E.ctl, T_WALLPAPER_DATA, audioOn ? 33 : 250, NULL);
    if (wantTrack) now_playing_start(); else now_playing_stop();
    if (audioOn) audio_visualizer_start(); else audio_visualizer_stop();
    /* Lively system data (cpu/gpu/ram/net) only when a page asks for it; the
     * sampling windows in sysinfo expect a steady ~250 ms tick. */
    static ULONGLONG lastSys;
    ULONGLONG now = GetTickCount64();
    char sys[2048] = "";
    if (wantSystem && now - lastSys >= 240) { lastSys = now; sysinfo_sample(sys, sizeof sys); }
    float bands[64]; BOOL spectrum = audioOn && audio_visualizer_spectrum(bands);
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used || !s->r || s->state != RS_ACTIVE || !s->r->vt->wants || !s->r->vt->feed) continue;
        int w = s->r->vt->wants(s->r);
        if ((w & RENDER_WANT_SYSINFO) && sys[0]) s->r->vt->feed(s->r, RENDER_FEED_SYSINFO, sys);
        char *track = (w & RENDER_WANT_TRACK) ? now_playing_get(&s->trackSerial) : NULL;
        if (track) s->r->vt->feed(s->r, RENDER_FEED_TRACK, track);
        free(track);
        if ((w & RENDER_WANT_AUDIO) && spectrum) {
            StrBuf b = { 0 }; sb_puts(&b, "[");
            for (int x = 0; x < 64; x++) { if (x) sb_puts(&b, ","); sb_printf(&b, "%.5f", bands[x]); }
            sb_puts(&b, "]"); if (!b.failed) s->r->vt->feed(s->r, RENDER_FEED_AUDIO, b.p); sb_free(&b);
        }
    }
}

static void CALLBACK win_event(HWINEVENTHOOK hook, DWORD ev, HWND hwnd, LONG idObject, LONG idChild, DWORD tid, DWORD time)
{
    (void)hook; (void)tid; (void)time;
    if (ev == EVENT_OBJECT_SHOW || ev == EVENT_OBJECT_HIDE || ev == EVENT_OBJECT_CLOAKED || ev == EVENT_OBJECT_UNCLOAKED ||
        ev == EVENT_OBJECT_LOCATIONCHANGE) {
        if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
        if (GetAncestor(hwnd, GA_ROOT) != hwnd) return;
    }
    if (ev == EVENT_SYSTEM_FOREGROUND && E.keysHeld && !desktop_has_keyboard()) keys_release();
    SetTimer(E.ctl, T_OCCLUSION, 150, NULL);   /* re-armed on every event: natural debounce */
}

/* ================================================================ status / IPC */

static void status_dirty(void) { if (E.ctl) SetTimer(E.ctl, T_STATUS, 120, NULL); }

static void status_send(void)
{
    if (!E.shell || !E.connected) return;
    IpcEngineStatus *st = (IpcEngineStatus *)calloc(1, sizeof *st);
    if (!st) return;
    st->version = SP_IPC_VERSION;
    st->hostMode = E.host.mode;
    st->processStart = E.processStart;
    st->firstFrame = E.firstFrame;
    st->initMs = E.initMs;
    st->flags = (E.userPaused ? ENGINE_FLAG_PAUSED : 0) | (E.locked ? ENGINE_FLAG_LOCKED : 0) |
                (E.onBattery ? ENGINE_FLAG_BATTERY : 0) | (E.fullscreen ? ENGINE_FLAG_FULLSCREEN : 0) |
                (E.displayOff ? ENGINE_FLAG_DISPLAY_OFF : 0) | (E.safeMode ? ENGINE_FLAG_SAFE_MODE : 0) |
                (E.webview[0] ? ENGINE_FLAG_WEBVIEW2 : 0) | (E.sleeping ? ENGINE_FLAG_SLEEPING : 0) |
                (E.screensaver ? ENGINE_FLAG_SCREENSAVER : 0) | (E.appPaused ? ENGINE_FLAG_APP_PAUSE : 0) |
                (E.micMuted ? ENGINE_FLAG_APP_MUTE : 0);
    str_copy(st->webviewVersion, SP_COUNTOF(st->webviewVersion), E.webview);
    str_copy(st->lastError, SP_COUNTOF(st->lastError), E.lastError);
    int n = 0, active = 0;
    for (int i = 0; i < SP_MAX_MONITORS && n < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used) continue;
        IpcMonitorStatus *m = &st->monitors[n++];
        str_copy(m->monitorId, SP_COUNTOF(m->monitorId), s->mon.id);
        str_copy(m->wallpaperId, SP_COUNTOF(m->wallpaperId), s->wp.id);
        m->type = s->wp.type;
        m->state = s->r ? s->state : (s->state == RS_RECOVERING ? RS_RECOVERING : RS_STOPPED);
        m->failed = s->failed;
        m->failures = s->failures;
        m->covered = s->covered;
        if (s->r) {
            s->r->vt->describe(s->r, m->error, SP_COUNTOF(m->error));   /* renderer detail when healthy */
            if (s->state == RS_ACTIVE) active++;
        } else {
            str_copy(m->error, SP_COUNTOF(m->error), s->error);
        }
        if (s->failed || (!s->r && s->error[0])) str_copy(m->error, SP_COUNTOF(m->error), s->error);
    }
    st->monitorCount = n;
    st->activeRenderers = active;
    ipc_send(E.ctl, E.shell, IPC_ENGINE_STATUS, st, sizeof *st, 1000);
    free(st);
}

/* The shell can't command us until it hears this, and it may be busy with library upkeep for
 * a long while at sign-in: try until it answers. The short wait keeps this thread free. */
static void send_hello(void)
{
    IpcHello h = { SP_IPC_VERSION, GetCurrentProcessId(), (uint64_t)(uintptr_t)E.ctl, E.processStart };
    if (!E.shell || E.connected) return;
    if (ipc_send(E.ctl, E.shell, IPC_ENGINE_HELLO, &h, sizeof h, 250)) {
        E.connected = 1;
        KillTimer(E.ctl, T_HELLO);
        if (E.helloTries) LOGI(L"shell answered after %d retries", E.helloTries);
        status_send();
        return;
    }
    if (!E.helloTries++) {
        LOGW(L"shell window is busy; retrying");
        SetTimer(E.ctl, T_HELLO, 1000, NULL);
    }
}

static void restart_renderers(int all)
{
    for (int i = 0; i < SP_MAX_MONITORS; i++) {
        Slot *s = &E.slots[i];
        if (!s->used || !s->wp.id[0]) continue;
        if (!all && !s->failed && s->state != RS_RECOVERING) continue;
        slot_stop_renderer(s);
        slot_hide(s);
        s->failed = 0;
        s->failures = 0;
        s->error[0] = 0;
        slot_start_renderer(s);
    }
    E.lastError[0] = 0;
    status_dirty();
}

static void reload_config(void)
{
    Config fresh;
    ZeroMemory(&fresh, sizeof fresh);
    config_load(&fresh, paths_config());
    int oldStill = E.cfg.s.stillWallpaper, oldFps = E.cfg.s.webFps;
    config_free(&E.cfg);
    E.cfg = fresh;
    E.userPaused = E.cfg.s.paused;
    reconcile_slots();
    if (oldFps != E.cfg.s.webFps) {
        html_set_fps_cap(E.cfg.s.webFps);
        for (int i = 0; i < SP_MAX_MONITORS; i++)
            if (E.slots[i].used && E.slots[i].r && E.slots[i].r->vt->apply) E.slots[i].r->vt->apply(E.slots[i].r);
    }
    for (int i = 0; i < SP_MAX_MONITORS; i++)      /* sound, volume or a wallpaper's own volume may have changed */
        if (E.slots[i].used && E.slots[i].r) E.slots[i].r->vt->set_audio(E.slots[i].r, slot_wants_audio(&E.slots[i]));
    E.fgPid = 0;                                   /* the pause list may have changed: ask again */
    mic_watch();
    if (oldStill && !E.cfg.s.stillWallpaper) stills_restore();
    if (E.cfg.s.stillWallpaper) SetTimer(E.ctl, T_STILLS, oldStill ? 3000 : 500, NULL);   /* a new wallpaper or display */
    update_occlusion();
    apply_states();
    /* the spectrum setting may have changed while a page is showing: the data tick looks again
     * (it stops itself when nothing wants data) */
    SetTimer(E.ctl, T_WALLPAPER_DATA, 1, NULL);
}

static void handle_command(const IpcCommand *c)
{
    switch (c->cmd) {
    case CMD_RELOAD_CONFIG:
        LOGI(L"command: reload configuration");
        reload_config();
        break;
    case CMD_SET_PAUSED:
        E.userPaused = c->arg ? 1 : 0;
        E.cfg.s.paused = E.userPaused;
        LOGI(L"command: %ls", E.userPaused ? L"pause" : L"resume");
        apply_states();
        status_dirty();
        break;
    case CMD_SET_AUDIO:
        E.cfg.s.audio = c->arg ? 1 : 0;
        for (int i = 0; i < SP_MAX_MONITORS; i++)
            if (E.slots[i].used && E.slots[i].r) E.slots[i].r->vt->set_audio(E.slots[i].r, slot_wants_audio(&E.slots[i]));
        break;
    case CMD_RESTART_RENDERERS:
        LOGI(L"command: restart %ls renderers", c->arg ? L"all" : L"failed");
        restart_renderers((int)c->arg);
        break;
    case CMD_REQUEST_STATUS:
        status_send();
        break;
    case CMD_APPLY_CUSTOMISE:
        /* every live renderer, paused or covered ones included: a paused wallpaper must not miss
         * the change (video re-presents its frozen frame graded, web pages queue the script) */
        LOGD(L"command: apply customise changes");
        for (int i = 0; i < SP_MAX_MONITORS; i++) {
            Slot *s = &E.slots[i];
            if (s->used && s->r) slot_load_rec(s);       /* a recording made, edited or deleted */
            if (s->used && s->r && s->r->vt && s->r->vt->apply) s->r->vt->apply(s->r);
            if (s->used && E.cfg.s.stillWallpaper) SetTimer(E.ctl, T_STILLS, 4000, NULL);   /* the look changed */
        }
        apply_states();                                  /* starts or stops the recording tick */
        break;
    case CMD_SHUTDOWN:
        LOGI(L"command: shutdown");
        DestroyWindow(E.ctl);
        break;
    default:
        break;
    }
}

/* ================================================================ windows */

static LRESULT CALLBACK wallpaper_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    Slot *s = (Slot *)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE:
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        if (!s || !s->r || !s->r->vt->paint(s->r, dc, &rc)) FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SP_HTML_GRAB: {              /* a page grabbed for its still (stills_tick) */
        IStream *st = (IStream *)lp;
        if (s && st && SUCCEEDED((HRESULT)wp) && E.cfg.s.stillWallpaper) stills_make(&s->mon, &s->wp, st);
        if (st) IStream_Release(st);
        return 0;
    }
    case WM_TIMER:                       /* renderer timers (HTML API probes) */
        if (s && s->r && s->r->vt->on_timer) s->r->vt->on_timer(s->r, wp);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_WINDOWPOSCHANGING:
        if (E.host.mode == HOSTMODE_FALLBACK) ((WINDOWPOS *)lp)->hwndInsertAfter = HWND_BOTTOM;
        break;
    case WM_DESTROY:
        if (s && !s->destroying) {   /* destroyed by the system: the host (Explorer) went away */
            s->hwnd = NULL;
            s->shown = 0;
            PostMessageW(E.ctl, WM_SP_HOST_LOST, 0, 0);
        }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void handle_render_event(RenderEvent *ev)
{
    Slot *s = slot_by_rid(ev->rid);
    if (!s) return;      /* stale event from a destroyed renderer */
    switch (ev->code) {
    case REV_READY:
        if (s->hwnd && !s->shown) {
            ShowWindow(s->hwnd, SW_SHOWNOACTIVATE);
            InvalidateRect(s->hwnd, NULL, FALSE);
            s->shown = 1;
        }
        s->error[0] = 0;
        if (!E.firstFrame) {
            E.firstFrame = filetime_now();
            LOGI(L"first wallpaper visible %.1f ms after engine start", (double)(E.firstFrame - E.processStart) / 10000.0);
        }
        if (E.cfg.s.stillWallpaper) SetTimer(E.ctl, T_STILLS, 3000, NULL);
        /* re-push the current state: video re-presents its frame now that the window is visible */
        if (s->r && s->state != RS_RECOVERING) s->r->vt->set_state(s->r, s->state, s->keepFrame > 0);
        apply_states();
        status_dirty();
        break;
    case REV_FAILED:
        slot_fail(s, ev->msg[0] ? ev->msg : L"Renderer failure", TRUE);
        break;
    case REV_WANTS:
        SetTimer(E.ctl, T_WALLPAPER_DATA, 1, NULL);
        break;
    default:
        LOGI(L"display %d: %ls", s->mon.index, ev->msg);
        break;
    }
}

static void on_power_setting(const POWERBROADCAST_SETTING *ps)
{
    DWORD v = ps->DataLength >= sizeof(DWORD) ? *(const DWORD *)ps->Data : 0;
    if (IsEqualGUID(&ps->PowerSetting, &GUID_ACDC_POWER_SOURCE)) {
        E.onBattery = v != 0;
        LOGI(L"power source: %ls", E.onBattery ? L"battery" : L"AC");
    } else if (IsEqualGUID(&ps->PowerSetting, &GUID_CONSOLE_DISPLAY_STATE)) {
        E.displayOff = v == 0;
        LOGI(L"display %ls", v == 0 ? L"off" : v == 2 ? L"dimmed" : L"on");
    } else if (IsEqualGUID(&ps->PowerSetting, &GUID_POWER_SAVING_STATUS)) {
        E.energySaver = v != 0;
        LOGI(L"battery saver %ls", E.energySaver ? L"on" : L"off");
    }
    apply_states();
    status_dirty();
}

/* "Show a still while Screen+ starts" (stills.c): each display whose still is missing gets one, a page
 * from the live page once it is showing (WM_SP_HTML_GRAB on its window), anything else from its file.
 * A still that exists is already the Windows wallpaper unless another program changed it: that is looked at
 * once per start and after every SPI_SETDESKWALLPAPER. */
static void stills_tick(void)
{
    for (int i = 0; i < SP_MAX_MONITORS && E.cfg.s.stillWallpaper && !E.safeMode; i++) {
        Slot *s = &E.slots[i];
        wchar_t path[SP_MAX_PATH];
        if (!s->used || !s->shown || !s->r || s->failed || !stills_path(&s->mon, &s->wp, path, SP_COUNTOF(path)))
            continue;
        if (file_exists(path)) {
            if (s->stillCheck) stills_check(&s->mon, &s->wp);
            s->stillCheck = 0;
            continue;
        }
        /* PrintWindow on a child program can wait indefinitely for its GPU window. Use the
         * packaged preview for the Windows startup still, made on the background worker. */
        if (s->wp.type != WP_HTML) stills_make(&s->mon, &s->wp, NULL);
        else if (s->state == RS_ACTIVE) html_grab(s->r);     /* paused or covered: when it shows again */
    }
}

static LRESULT CALLBACK control_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == E.msgTaskbarCreated && msg) {
        LOGI(L"TaskbarCreated: Explorer (re)started");
        SetTimer(h, T_REHOST, 1200, NULL);
        return 0;
    }
    switch (msg) {
    case WM_INPUT:
        handle_raw_input((HRAWINPUT)lp);
        return 0;
    case WM_COPYDATA: {
        const COPYDATASTRUCT *cds = (const COPYDATASTRUCT *)lp;
        if (cds->dwData == IPC_ENGINE_CMD && cds->cbData == sizeof(IpcCommand)) {
            IpcCommand c = *(const IpcCommand *)cds->lpData;
            PostMessageW(h, WM_APP + 50, c.cmd, c.arg);   /* never block the sender */
            return TRUE;
        }
        return FALSE;
    }
    case WM_APP + 50: {
        IpcCommand c = { (uint32_t)wp, (uint32_t)lp };
        handle_command(&c);
        return 0;
    }
    case WM_SP_RENDER_EVENT: {
        RenderEvent *ev = (RenderEvent *)lp;
        if (ev) {
            handle_render_event(ev);
            free(ev);
        }
        return 0;
    }
    case WM_SP_HOST_LOST:
        SetTimer(h, T_REHOST, 800, NULL);
        return 0;
    case SP_MSG_SCREENSAVER:
        on_screensaver(wp != 0, (DWORD)lp);
        return 0;
    case WM_SP_MIC:
        mic_arm();
        mic_check();
        return 0;
    case WM_SP_SHELL_GONE:
        LOGW(L"shell process exited; stopping engine");
        DestroyWindow(h);
        return 0;
    case WM_TIMER:
        switch (wp) {
        case T_OCCLUSION:
            KillTimer(h, T_OCCLUSION);
            update_occlusion();
            break;
        case T_SAFETY:
            check_shell();
            update_occlusion();
            if (!desktop_host_valid(&E.host)) SetTimer(h, T_REHOST, 500, NULL);
            else restack();
            break;
        case T_DISPLAY:
            KillTimer(h, T_DISPLAY);
            if (!desktop_host_valid(&E.host)) rehost(L"desktop host changed (Explorer restart or wallpaper reset)");
            else if (displays_changed()) rehost(L"displays changed");
            else reconcile_slots();
            update_occlusion();
            E.restackTicks = 80;                     /* Explorer re-lays the desktop out after us */
            SetTimer(h, T_RESTACK, 100, NULL);
            break;
        case T_RESTACK:
            if (--E.restackTicks <= 0) KillTimer(h, T_RESTACK);
            if (desktop_host_valid(&E.host)) restack();
            break;
        case T_REHOST:
            KillTimer(h, T_REHOST);
            rehost(L"desktop host changed (Explorer restart or wallpaper reset)");
            update_occlusion();
            break;
        case T_RETRY: {
            double now = time_ms();
            for (int i = 0; i < SP_MAX_MONITORS; i++) {
                Slot *s = &E.slots[i];
                if (!s->used || s->retryAt <= 0) continue;
                int keep = 0;
                if (now >= s->retryAt && desired_state(s, &keep) == RS_ACTIVE) {
                    s->retryAt = 0;
                    LOGI(L"display %d: recovering renderer (attempt %d)", s->mon.index, s->failures);
                    slot_start_renderer(s);
                }
            }
            retry_schedule();
            break;
        }
        case T_STATUS:
            KillTimer(h, T_STATUS);
            status_send();
            break;
        case T_HELLO:
            send_hello();
            break;
        case T_SHELL:
            check_shell();
            break;
        case T_REC:
            rec_tick();
            break;
        case T_WALLPAPER_DATA:
            wallpaper_data_tick();
            break;
        case T_STILLS:
            KillTimer(h, T_STILLS);
            stills_tick();
            break;
        }
        return 0;
    case WM_DISPLAYCHANGE:
        SetTimer(h, T_DISPLAY, 600, NULL);
        return 0;
    case WM_SETTINGCHANGE:
        if (wp == SPI_SETWORKAREA || wp == SPI_SETDESKWALLPAPER) SetTimer(h, T_DISPLAY, 600, NULL);
        if (wp == SPI_SETDESKWALLPAPER) {        /* its fade ends, and its WorkerW arrives, seconds later */
            E.restackTicks = 80;
            SetTimer(h, T_RESTACK, 100, NULL);
            for (int i = 0; i < SP_MAX_MONITORS; i++) E.slots[i].stillCheck = 1;
            if (E.cfg.s.stillWallpaper) SetTimer(h, T_STILLS, 3000, NULL);
        }
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND) {
            LOGI(L"system suspending");
            E.sleeping = 1;
            apply_states();
        } else if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
            if (E.sleeping) LOGI(L"system resumed");
            E.sleeping = 0;
            apply_states();
            SetTimer(h, T_DISPLAY, 1500, NULL);   /* displays/devices may have changed */
        } else if (wp == PBT_POWERSETTINGCHANGE && lp) {
            on_power_setting((const POWERBROADCAST_SETTING *)lp);
        }
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        switch (wp) {
        case WTS_SESSION_LOCK:      E.locked = 1; break;
        case WTS_SESSION_UNLOCK:    E.locked = 0; break;
        case WTS_CONSOLE_DISCONNECT:
        case WTS_REMOTE_DISCONNECT: E.disconnected = 1; break;
        case WTS_CONSOLE_CONNECT:
        case WTS_REMOTE_CONNECT:    E.disconnected = 0; break;
        default: return 0;
        }
        LOGI(L"session %ls", E.locked ? L"locked" : L"unlocked");
        apply_states();
        if (!E.locked) SetTimer(h, T_OCCLUSION, 300, NULL);
        status_dirty();
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) {
            LOGI(L"session ending; stopping engine");
            DestroyWindow(h);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void CALLBACK shell_exited(void *ctx, BOOLEAN timedOut)
{
    (void)ctx; (void)timedOut;
    if (E.ctl) PostMessageW(E.ctl, WM_SP_SHELL_GONE, 0, 0);
}

/* ================================================================ entry */

int engine_main(HINSTANCE inst, HWND shell, int safeMode)
{
    E.startMs = time_ms();
    E.inst = inst;
    E.shell = shell;
    E.safeMode = safeMode;
    E.processStart = process_creation_filetime(GetCurrentProcess());
    log_init(L"engine");
    diag_install_crash_handler(L"engine");
    LOGI(L"engine starting (pid %lu%ls, Windows build %lu)", GetCurrentProcessId(), safeMode ? L", SAFE MODE" : L"",
         windows_build_number());

    HRESULT hrCo = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = control_proc;
    wc.hInstance = inst;
    wc.lpszClassName = SP_ENGINE_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = wallpaper_proc;
    wc.lpszClassName = SP_WALLPAPER_CLASS;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassExW(&wc);

    /* Hidden top-level (not message-only) window so broadcasts such as TaskbarCreated arrive. */
    E.ctl = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, SP_ENGINE_CLASS, L"Screen+ Engine", WS_POPUP,
                            0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!E.ctl) {
        LOGE(L"could not create the engine window (err %lu)", GetLastError());
        return 2;
    }
    E.msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    RAWINPUTDEVICE mouse = { 0x01, 0x02, RIDEV_INPUTSINK, E.ctl };
    if (!RegisterRawInputDevices(&mouse, 1, sizeof mouse))
        LOGW(L"could not register desktop mouse input (err %lu)", GetLastError());
    SetTimer(E.ctl, T_WALLPAPER_DATA, 250, NULL); /* self-disables until a page requests data */
    WTSRegisterSessionNotification(E.ctl, NOTIFY_FOR_THIS_SESSION);
    E.pn[0] = RegisterPowerSettingNotification(E.ctl, &GUID_ACDC_POWER_SOURCE, DEVICE_NOTIFY_WINDOW_HANDLE);
    E.pn[1] = RegisterPowerSettingNotification(E.ctl, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
    E.pn[2] = RegisterPowerSettingNotification(E.ctl, &GUID_POWER_SAVING_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);

    static const DWORD ranges[][2] = {
        { EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND },
        { EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND },
        { EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND },
        { EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE },
        { EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED },
    };
    for (size_t i = 0; i < SP_COUNTOF(ranges); i++) {
        HWINEVENTHOOK hk = SetWinEventHook(ranges[i][0], ranges[i][1], NULL, win_event, 0, 0,
                                           WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (hk) E.hooks[E.hookCount++] = hk;
    }

    if (shell) {
        DWORD pid = 0;
        GetWindowThreadProcessId(shell, &pid);
        E.shellProcess = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : NULL;
        if (E.shellProcess)
            RegisterWaitForSingleObject(&E.shellWait, E.shellProcess, shell_exited, NULL, INFINITE, WT_EXECUTEONLYONCE);
    }

    config_load(&E.cfg, paths_config());
    html_set_fps_cap(E.cfg.s.webFps);
    E.userPaused = E.cfg.s.paused;
    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        E.onBattery = sps.ACLineStatus == 0;
        E.energySaver = (sps.SystemStatusFlag & 1) != 0;
    }
    html_runtime_version(E.webview, SP_COUNTOF(E.webview));
    mic_watch();                                   /* before any renderer starts with sound */

    desktop_host_discover(&E.host);
    update_occlusion();
    reconcile_slots();
    update_occlusion();
    E.initMs = time_ms() - E.startMs;
    LOGI(L"engine initialized in %.1f ms (host: %ls, WebView2: %ls)", E.initMs, desktop_host_mode_name(E.host.mode),
         E.webview[0] ? E.webview : L"not installed");
    send_hello();

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    LOGI(L"engine shutting down");
    double t0 = time_ms();
    E.shell = NULL;
    teardown_slots();
    audio_visualizer_stop();
    now_playing_stop();
    video_shutdown();
    html_shutdown();
    for (int i = 0; i < E.hookCount; i++) UnhookWinEvent(E.hooks[i]);
    if (E.fullHook) UnhookWinEvent(E.fullHook);
    mic_unwatch();
    for (int i = 0; i < 3; i++) if (E.pn[i]) UnregisterPowerSettingNotification(E.pn[i]);
    if (E.shellWait) UnregisterWaitEx(E.shellWait, INVALID_HANDLE_VALUE);
    if (E.scrWait) UnregisterWaitEx(E.scrWait, INVALID_HANDLE_VALUE);
    if (E.scrProcess) CloseHandle(E.scrProcess);
    if (E.shellProcess) CloseHandle(E.shellProcess);
    desktop_host_refresh(&E.host);
    config_free(&E.cfg);
    if (SUCCEEDED(hrCo)) CoUninitialize();
    LOGI(L"engine stopped cleanly in %.1f ms", time_ms() - t0);
    log_shutdown();
    return 0;
}
