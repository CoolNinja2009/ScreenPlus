/* Terminal interface, app side. ScreenPlus.com (src/cli/cli_main.c) sends one IPC_CLI_REQUEST
 * per command: UTF-8 JSON {"argv":["apply","Rain","--display","1"]}, with its reply window in
 * wParam. The command runs here, on the shell's UI thread, through the same functions the
 * management window uses, and the answer goes back as IPC_CLI_REPLY before the request's
 * SendMessage returns: {"ok":bool,"text":"<human-readable output>","data":<command JSON>}.
 * Paths in the request are already absolute (the CLI resolves them against its own folder). */
#include "app.h"
#include "file_format.h"
#include "../ui/ui.h"
#ifdef _WIN32
#include "../ui/thumbs.h"
#endif
#include "../common/util.h"
#include "../common/json.h"
#include "../common/log.h"
#include "../common/paths.h"
#ifdef _WIN32
#include "../common/scrnsave.h"
#else
#include "../linux/desktop.h"
#endif
#include "preview.h"
#include "../renderer/html/wallpaper_api.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <ctype.h>
#include <wctype.h>

#define MAX_ARGS 64

typedef struct Req {
    wchar_t *argv[MAX_ARGS];   /* positional arguments, argv[0] = command */
    int      argc;
    wchar_t *flags[16];        /* other --switches, e.g. --apply */
    int      flagCount;
    int      display;          /* --display N (1-based), 0 = not given */
} Req;

typedef struct Reply {
    int    ok;
    int    exitAfter;          /* "stop": quit once the reply is out */
    StrBuf text;               /* human-readable output, UTF-8 */
    StrBuf data;               /* one JSON value, empty = null */
} Reply;

/* ------------------------------------------------------------------ output helpers */

static void say(Reply *r, const wchar_t *fmt, ...)
{
    wchar_t buf[4096];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, SP_COUNTOF(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    sb_put_wide(&r->text, buf);
}

static void fail(Reply *r, const wchar_t *fmt, ...)
{
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, SP_COUNTOF(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    r->ok = 0;
    r->text.len = 0;           /* an error replaces any partial output */
    if (r->text.p) r->text.p[0] = 0;
    sb_put_wide(&r->text, buf);
    sb_puts(&r->text, "\n");
}

static void jstr(StrBuf *b, const wchar_t *w)
{
    char *u = utf8_from_wide(w ? w : L"", NULL);
    json_write_string(b, u ? u : "");
    free(u);
}

static const wchar_t *type_key(WallpaperType t)
{
    return t == WP_IMAGE ? L"image" : t == WP_VIDEO ? L"video" : t == WP_HTML ? L"html" : t == WP_APP ? L"app" : L"none";
}

static const wchar_t *format_key(int f)
{
    return f == WPF_LIVELY ? L"lively" : f == WPF_WE ? L"wallpaper-engine" : L"plain";
}

static void j_wallpaper(StrBuf *b, const WallpaperEntry *e)
{
    if (!e) {
        sb_puts(b, "null");
        return;
    }
    sb_puts(b, "{\"id\":");
    jstr(b, e->id);
    sb_puts(b, ",\"name\":");
    jstr(b, e->name);
    sb_puts(b, ",\"type\":");
    jstr(b, type_key(e->type));
    sb_puts(b, ",\"format\":");
    jstr(b, format_key(e->format));
    sb_puts(b, ",\"path\":");
    jstr(b, e->path);
    sb_puts(b, ",\"thumbnail\":");
    jstr(b, e->thumb);
    sb_printf(b, ",\"missing\":%s,\"favourite\":%s,\"volume\":%d", e->missing ? "true" : "false",
              (e->flags & WPFLAG_FAV) ? "true" : "false", entry_volume(e));
    if (e->flags & WPFLAG_PPTX) sb_printf(b, ",\"slideSeconds\":%d", entry_slide_sec(e));
    sb_puts(b, ",\"collections\":");
    jstr(b, e->tags);
    sb_puts(b, "}");
}

static int has_flag(const Req *q, const wchar_t *flag)
{
    for (int i = 0; i < q->flagCount; i++)
        if (str_ieq(q->flags[i], flag)) return 1;
    return 0;
}

/* argv[from..] joined with spaces: names may be typed without quotes */
static void join_args(const Req *q, int from, wchar_t *out, size_t cap)
{
    out[0] = 0;
    for (int i = from; i < q->argc; i++) {
        if (i > from) str_cat(out, cap, L" ");
        str_cat(out, cap, q->argv[i]);
    }
}

/* ------------------------------------------------------------------ lookups */

static int resolve_display(Reply *r, const Req *q, const MonitorInfo **out)
{
    *out = NULL;
    if (!q->display) return 1;
    for (int i = 0; i < g_app.monCount; i++)
        if (g_app.mons[i].index == q->display) {
            *out = &g_app.mons[i];
            return 1;
        }
    fail(r, L"There is no display %d (this PC has %d). See: screenplus displays", q->display, g_app.monCount);
    return 0;
}

static int wallpaper_on_screen(const wchar_t *id)
{
    for (int i = 0; i < g_app.monCount; i++)
        if (str_ieq(app_wallpaper_for(g_app.mons[i].id), id)) return 1;
    return !g_app.monCount && str_ieq(app_wallpaper_for(NULL), id);
}

/* id, exact name, file path, number from `list`, or a unique part of the name */
static WallpaperEntry *find_wallpaper(Reply *r, const wchar_t *q)
{
    Config *c = &g_app.cfg;
    if (!q || !q[0]) {
        fail(r, L"Name a wallpaper (see: screenplus list).");
        return NULL;
    }
    WallpaperEntry *e = config_find(c, q);
    if (e) return e;
    for (int i = 0; i < c->count; i++)
        if (str_ieq(c->items[i].name, q)) return &c->items[i];
    if ((e = config_find_path(c, q))) return e;
    wchar_t *end = NULL;
    long n = wcstol(q, &end, 10);
    if (end && !*end && n >= 1 && n <= c->count) return &c->items[n - 1];
    int hits = 0;
    WallpaperEntry *hit = NULL;
    for (int i = 0; i < c->count; i++)
        if (str_icontains(c->items[i].name, q)) {
            hits++;
            hit = &c->items[i];
        }
    if (hits == 1) return hit;
    if (!hits) {
        fail(r, L"No wallpaper matches \"%ls\". See: screenplus list", q);
        return NULL;
    }
    fail(r, L"\"%ls\" matches %d wallpapers, be more specific:", q, hits);
    for (int i = 0; i < c->count; i++)
        if (str_icontains(c->items[i].name, q)) say(r, L"  %3d  %ls\n", i + 1, c->items[i].name);
    return NULL;
}

/* the wallpaper a look/props command edits: the one on --display N, else the default */
static WallpaperEntry *target_wallpaper(Reply *r, const Req *q, const MonitorInfo **mon)
{
    if (!resolve_display(r, q, mon)) return NULL;
    WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(*mon ? (*mon)->id : NULL));
    if (!e) fail(r, L"No wallpaper is applied%ls. Apply one first: screenplus apply <wallpaper>",
                 *mon ? L" on that display" : L"");
    return e;
}

static int parse_on_off(const wchar_t *v, int current, int *out)
{
    if (!v) return 0;
    if (str_ieq(v, L"on") || str_ieq(v, L"true") || str_ieq(v, L"1") || str_ieq(v, L"yes")) *out = 1;
    else if (str_ieq(v, L"off") || str_ieq(v, L"false") || str_ieq(v, L"0") || str_ieq(v, L"no")) *out = 0;
    else if (str_ieq(v, L"toggle")) *out = !current;
    else return 0;
    return 1;
}

static void take_note_look(const WallpaperEntry *e, const WallpaperAdjust *now);
static void take_note_volume(const WallpaperEntry *e, int value);
static void take_note_prop(const WallpaperEntry *e, const CustomProp *cp);

static void customise_changed(void)
{
    app_apply_customise();
    ui_on_customise_changed();
}

/* ------------------------------------------------------------------ status, list, displays */

static const wchar_t *host_mode_name(int m)
{
    switch (m) {
    case HOSTMODE_WORKERW:  return L"WorkerW";
    case HOSTMODE_PROGMAN:  return L"Progman (24H2+)";
    case HOSTMODE_FALLBACK: return L"fallback window";
    default:                return L"none";
    }
}

static void cmd_status(Reply *r)
{
    int sev = 0;
    const wchar_t *state = app_engine_state_text(&sev);
    const IpcEngineStatus *st = &g_app.status;
    int have = g_app.haveStatus;
    supervisor_sample_stats();
    say(r, L"Screen+ %ls - %ls\n", SP_VERSION_W, state);
    if (g_app.engineProcess)
        say(r, L"Renderer   pid %lu, %ls host, WebView2 %ls, %d of %d display(s) rendering%ls\n", g_app.enginePid,
            have ? host_mode_name(st->hostMode) : L"(starting)", have && st->webviewVersion[0] ? st->webviewVersion : L"n/a",
            have ? st->activeRenderers : 0, g_app.monCount, g_app.safeMode ? L", SAFE MODE" : L"");
    else if (have && st->hostMode == HOSTMODE_PLASMA)
        say(r, L"Renderer   inside Plasma, %d of %d display(s) rendering\n", st->activeRenderers, g_app.monCount);
    else
        say(r, L"Renderer   not running%ls\n", g_app.engineGaveUp ? L" (gave up after repeated failures: screenplus restart)" : L"");
    wchar_t cond[256] = L"";
    if (g_app.cfg.s.paused) str_cat(cond, SP_COUNTOF(cond), L"paused by you, ");
    if (have && (st->flags & ENGINE_FLAG_FULLSCREEN)) str_cat(cond, SP_COUNTOF(cond), L"fullscreen app, ");
    if (have && (st->flags & ENGINE_FLAG_BATTERY)) str_cat(cond, SP_COUNTOF(cond), L"on battery, ");
    if (have && (st->flags & ENGINE_FLAG_LOCKED)) str_cat(cond, SP_COUNTOF(cond), L"session locked, ");
    if (have && (st->flags & ENGINE_FLAG_DISPLAY_OFF)) str_cat(cond, SP_COUNTOF(cond), L"display off, ");
    if (have && (st->flags & ENGINE_FLAG_SLEEPING)) str_cat(cond, SP_COUNTOF(cond), L"sleeping, ");
    size_t cl = wcslen(cond);
    if (cl > 2) {
        cond[cl - 2] = 0;
        say(r, L"Conditions %ls\n", cond);
    }
    say(r, L"Memory     app %.0f MB, renderer %.0f MB in %d process(es)\n", g_app.shellMem / 1048576.0,
        g_app.engineMem / 1048576.0, g_app.engineProcs);
    if (have && st->lastError[0]) say(r, L"Last error %ls\n", st->lastError);
    if (g_app.notice[0]) say(r, L"Notice     %ls\n", g_app.notice);

    StrBuf *b = &r->data;
    sb_puts(b, "{\"version\":");
    jstr(b, SP_VERSION_W);
    sb_puts(b, ",\"state\":");
    jstr(b, state);
    sb_printf(b, ",\"severity\":%d,\"paused\":%s,\"audio\":%s,\"notice\":", sev, g_app.cfg.s.paused ? "true" : "false",
              g_app.cfg.s.audio ? "true" : "false");
    jstr(b, g_app.notice);
    wchar_t previews[SP_MAX_PATH];   /* recorded page previews, <id>.gif / <id>.jpg (app/preview_capture.c) */
    path_join(previews, SP_COUNTOF(previews), paths_cache(), L"previews");
    sb_puts(b, ",\"previews\":");
    jstr(b, previews);
    sb_printf(b, ",\"renderer\":{\"running\":%s,\"pid\":%lu,\"safeMode\":%s,\"gaveUp\":%s,\"restarts\":%d,\"host\":",
              g_app.engineProcess ? "true" : "false", g_app.enginePid, g_app.safeMode ? "true" : "false",
              g_app.engineGaveUp ? "true" : "false", g_app.engineRestarts);
    jstr(b, have ? host_mode_name(st->hostMode) : L"");
    sb_puts(b, ",\"webview2\":");
    jstr(b, have ? st->webviewVersion : L"");
    sb_printf(b, ",\"rendering\":%d,\"flags\":%u,\"lastError\":", have ? st->activeRenderers : 0, have ? st->flags : 0u);
    jstr(b, have ? st->lastError : L"");
    sb_printf(b, "},\"memoryMB\":{\"app\":%.1f,\"renderer\":%.1f,\"rendererProcesses\":%d},\"displays\":[",
              g_app.shellMem / 1048576.0, g_app.engineMem / 1048576.0, g_app.engineProcs);
    for (int i = 0; i < g_app.monCount; i++) {
        const MonitorInfo *m = &g_app.mons[i];
        const IpcMonitorStatus *ms = app_monitor_status(m->id);
        WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(m->id));
        const wchar_t *rs = ms ? render_state_name((RenderState)ms->state) : L"Unknown";
        say(r, L"Display %d  %ls, %ldx%ld @ %u Hz%ls\n", m->index, m->name, m->rect.right - m->rect.left,
            m->rect.bottom - m->rect.top, m->refreshHz, m->primary ? L", primary" : L"");
        say(r, L"           %ls%ls%ls%ls - %ls%ls%ls\n", e ? e->name : L"(no wallpaper)", e ? L" [" : L"",
            e ? type_key(e->type) : L"", e ? L"]" : L"", rs, ms && ms->covered ? L", covered" : L"",
            ms && ms->failed ? L", FAILED (safe state)" : L"");
        /* the field carries the renderer's description while it runs, the reason when it does not */
        int isErr = ms && ms->error[0] && (ms->failed || ms->state == RS_STOPPED || ms->state == RS_RECOVERING);
        if (ms && ms->error[0]) say(r, isErr ? L"           error: %ls\n" : L"           renderer: %ls\n", ms->error);
        if (i) sb_puts(b, ",");
        sb_printf(b, "{\"index\":%d,\"name\":", m->index);
        jstr(b, m->name);
        sb_puts(b, ",\"id\":");
        jstr(b, m->id);
        sb_printf(b, ",\"width\":%ld,\"height\":%ld,\"hz\":%u,\"primary\":%s,\"own\":%s,\"state\":", m->rect.right - m->rect.left,
                  m->rect.bottom - m->rect.top, m->refreshHz, m->primary ? "true" : "false",
                  config_has_override(&g_app.cfg, m->id) ? "true" : "false");
        jstr(b, rs);
        sb_printf(b, ",\"covered\":%s,\"failed\":%s,\"failures\":%d,\"error\":", ms && ms->covered ? "true" : "false",
                  ms && ms->failed ? "true" : "false", ms ? ms->failures : 0);
        jstr(b, isErr ? ms->error : L"");
        sb_puts(b, ",\"renderer\":");
        jstr(b, ms && !isErr ? ms->error : L"");
        sb_puts(b, ",\"wallpaper\":");
        j_wallpaper(b, e);
        sb_puts(b, "}");
    }
    sb_puts(b, "]}");
}

static int list_match(const WallpaperEntry *e, const wchar_t *f, int onScreen)
{
    if (str_ieq(f, L"image") || str_ieq(f, L"images")) return e->type == WP_IMAGE;
    if (str_ieq(f, L"video") || str_ieq(f, L"videos")) return e->type == WP_VIDEO;
    if (str_ieq(f, L"html") || str_ieq(f, L"web")) return e->type == WP_HTML;
    if (str_ieq(f, L"app") || str_ieq(f, L"apps")) return e->type == WP_APP;
    if (str_ieq(f, L"lively")) return e->format == WPF_LIVELY;
    if (str_ieq(f, L"we")) return e->format == WPF_WE;
    if (str_ieq(f, L"missing")) return e->missing;
    if (str_ieq(f, L"active")) return onScreen;
    if (str_ieq(f, L"favourites") || str_ieq(f, L"favorites") || str_ieq(f, L"fav")) return (e->flags & WPFLAG_FAV) != 0;
    if (str_ieq(f, L"slides") || str_ieq(f, L"pptx")) return (e->flags & WPFLAG_PPTX) != 0;
    return str_icontains(e->name, f) || config_tag_has(e, f);
}

static void cmd_list(Reply *r, const Req *q)
{
    Config *c = &g_app.cfg;
    wchar_t filter[256];
    join_args(q, 1, filter, SP_COUNTOF(filter));
    int shown = 0, anyOn = 0;
    sb_puts(&r->data, "[");
    for (int i = 0; i < c->count; i++) {
        WallpaperEntry *e = &c->items[i];
        int on = wallpaper_on_screen(e->id);
        if (filter[0] && !list_match(e, filter, on)) continue;
        if (!shown) say(r, L"     #  TYPE   NAME                                      ID\n");
        say(r, L"  %lc %3d  %-5ls  %-40.40ls  %ls%ls\n", on ? L'*' : L' ', i + 1, type_key(e->type), e->name, e->id,
            e->missing ? L"  (file missing)" : L"");
        anyOn |= on;
        if (shown) sb_puts(&r->data, ",");
        sb_printf(&r->data, "{\"number\":%d,\"onScreen\":%s,\"wallpaper\":", i + 1, on ? "true" : "false");
        j_wallpaper(&r->data, e);
        sb_puts(&r->data, "}");
        shown++;
    }
    sb_puts(&r->data, "]");
    if (!shown) say(r, c->count ? L"No wallpaper matches \"%ls\".\n" : L"The library is empty. Add files: screenplus import <path>\n", filter);
    else say(r, L"\n%d of %d wallpaper(s)%ls\n", shown, c->count, anyOn ? L"   * = on screen" : L"");
}

/* displays identify: each display's number on it (Windows), or as notifications (Linux, macOS) */
#ifdef _WIN32
void identify_displays(const MonitorInfo *mons, int n);   /* ui/identify.c */
#endif

static void identify_all(void)
{
#ifdef _WIN32
    identify_displays(g_app.mons, g_app.monCount);
#else
    for (int i = 0; i < g_app.monCount; i++) {
        const MonitorInfo *m = &g_app.mons[i];
        char text[200];
        snprintf(text, sizeof text, "Display %d: %ls, %ldx%ld", m->index, m->name, (long)(m->rect.right - m->rect.left),
                 (long)(m->rect.bottom - m->rect.top));
#ifdef __APPLE__
        char script[300];
        snprintf(script, sizeof script, "display notification \"%s\" with title \"Screen+\"", text);
        const char *argv[] = { "osascript", "-e", script, NULL };
#else
        const char *argv[] = { "notify-send", "-a", "Screen+", "-t", "5000", text, NULL };
#endif
        sp_run(argv, NULL, 0);
    }
#endif
}

static void cmd_displays(Reply *r)
{
    sb_puts(&r->data, "[");
    for (int i = 0; i < g_app.monCount; i++) {
        const MonitorInfo *m = &g_app.mons[i];
        int own = config_has_override(&g_app.cfg, m->id);
        WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(m->id));
        say(r, L"Display %d  %ls, %ldx%ld @ %u Hz, %u dpi%ls\n", m->index, m->name, m->rect.right - m->rect.left,
            m->rect.bottom - m->rect.top, m->refreshHz, m->dpi, m->primary ? L", primary" : L"");
        say(r, L"           wallpaper: %ls%ls\n", e ? e->name : L"(none)", own ? L" (own choice)" : L" (all displays)");
        say(r, L"           id: %ls\n", m->id);
        if (i) sb_puts(&r->data, ",");
        sb_printf(&r->data, "{\"index\":%d,\"name\":", m->index);
        jstr(&r->data, m->name);
        sb_puts(&r->data, ",\"id\":");
        jstr(&r->data, m->id);
        sb_printf(&r->data, ",\"width\":%ld,\"height\":%ld,\"hz\":%u,\"dpi\":%u,\"primary\":%s,\"connected\":true,\"ownWallpaper\":%s,\"wallpaper\":",
                  m->rect.right - m->rect.left, m->rect.bottom - m->rect.top, m->refreshHz, m->dpi,
                  m->primary ? "true" : "false", own ? "true" : "false");
        j_wallpaper(&r->data, e);
        sb_puts(&r->data, "}");
    }
    /* displays not connected now keep their wallpaper for when they are */
    int saved = 0;
    for (int a = 0; a < g_app.cfg.assignCount; a++) {
        const MonitorAssignment *s = &g_app.cfg.assign[a];
        if (monitor_find(g_app.mons, g_app.monCount, s->monitorId)) continue;
        WallpaperEntry *e = config_find(&g_app.cfg, s->wallpaperId);
        if (!saved++) say(r, L"Saved for displays not connected now:\n");
        say(r, L"  %ls: %ls\n           id: %ls\n", s->details[0] ? s->details : L"(unknown display)", e ? e->name : L"(none)", s->monitorId);
        if (g_app.monCount || saved > 1) sb_puts(&r->data, ",");
        sb_puts(&r->data, "{\"index\":0,\"name\":");
        jstr(&r->data, s->details);
        sb_puts(&r->data, ",\"id\":");
        jstr(&r->data, s->monitorId);
        sb_puts(&r->data, ",\"connected\":false,\"ownWallpaper\":true,\"wallpaper\":");
        j_wallpaper(&r->data, e);
        sb_puts(&r->data, "}");
    }
    sb_puts(&r->data, "]");
    if (!g_app.monCount) say(r, L"No displays found.\n");
}

/* ------------------------------------------------------------------ library */

static void cmd_apply(Reply *r, const Req *q)
{
    if (q->argc < 2 && !has_flag(q, L"--default")) {
        fail(r, L"Usage: screenplus apply <name | number | id | file> [--display N]");
        return;
    }
    const MonitorInfo *mon;
    if (!resolve_display(r, q, &mon)) return;
    if (has_flag(q, L"--default")) {                     /* apply --default --display N: back to every display's */
        if (!mon) {
            fail(r, L"Usage: screenplus apply --default --display N");
            return;
        }
        config_clear_override(&g_app.cfg, mon->id);
        app_save_config();
        ui_on_config_changed();
        say(r, L"Display %d shows the wallpaper for every display again.\n", mon->index);
        sb_printf(&r->data, "{\"display\":%d,\"default\":true}", mon->index);
        return;
    }
    wchar_t what[SP_MAX_PATH];
    join_args(q, 1, what, SP_COUNTOF(what));
    Config *c = &g_app.cfg;
    WallpaperEntry *e = NULL;
    if (file_exists(what) || dir_exists(what)) {           /* a file or folder: add it first if needed */
        wchar_t entry[SP_MAX_PATH];
        e = config_find_path(c, what);
        if (!e && dir_exists(what) && library_html_entry(what, entry, SP_COUNTOF(entry))) e = config_find_path(c, entry);
        if (!e) {
            int before = c->count;
            const wchar_t *paths[1] = { what };
            library_import(paths, 1, FALSE);
            if (c->count > before) e = &c->items[c->count - 1];
        }
        if (!e) {
            fail(r, L"\"%ls\" is not a supported wallpaper (image, video or web page).", what);
            return;
        }
    } else if (!(e = find_wallpaper(r, what))) {
        return;
    }
    wchar_t id[SP_ID_LEN];
    str_copy(id, SP_COUNTOF(id), e->id);
    app_apply_wallpaper(id, mon ? mon->id : NULL);
    e = config_find(c, id);
    if (mon) say(r, L"Applied \"%ls\" to display %d.\n", e ? e->name : id, mon->index);
    else say(r, L"Applied \"%ls\" to all displays.\n", e ? e->name : id);
    if (e && e->missing) say(r, L"Warning: its file was not found at %ls\n", e->path);
    sb_puts(&r->data, "{\"wallpaper\":");
    j_wallpaper(&r->data, e);
    sb_printf(&r->data, ",\"display\":%d}", mon ? mon->index : 0);
}

static void cmd_inspect(Reply *r, const Req *q)
{
    if (q->argc < 2 || (!str_ieq(path_ext(q->argv[1]), L".spf") && !str_ieq(path_ext(q->argv[1]), L".spp"))) {
        fail(r, L"Usage: screenplus inspect <file.spf|file.spp>");
        return;
    }
    FormatPreview *p = sp_preview_load(q->argv[1]);
    if (!p || !p->ok) {
        fail(r, L"Can't read %ls. It may be damaged, or made by a newer Screen+.", q->argv[1]);
        sp_preview_free(p);
        return;
    }
    if (p->playlist) say(r, L"Collection \"%ls\": %d wallpaper%ls\n", p->name, p->count, p->count == 1 ? L"" : L"s");
    if (p->playlist && p->minutes > 0) say(r, L"  Slideshow every %d min\n", p->minutes);
    static wchar_t rows[16][2][200];
    for (int i = 0; i < p->count; i++) {
        const FormatItem *it = &p->items[i];
        if (!it->ok) { say(r, L"\n%d. (damaged, skipped on import)\n", i + 1); continue; }
        if (p->playlist) say(r, L"\n%d. %ls\n", i + 1, it->e.name);
        else say(r, L"%ls\n", it->e.name);
        int n = sp_preview_rows(it, rows, 16);
        for (int k = 0; k < n; k++) say(r, L"  %-22ls%ls\n", rows[k][0], rows[k][1]);
    }
    say(r, L"\nAdd it: screenplus import \"%ls\"\n", q->argv[1]);
    sp_preview_free(p);
}

static void cmd_import(Reply *r, const Req *q)
{
    if (q->argc < 2) {
        fail(r, L"Usage: screenplus import <file or folder> [...] [--apply]");
        return;
    }
    for (int i = 1; i < q->argc; i++) {          /* a web link: the Library's link-import job */
        if (!wallpaper_is_url(q->argv[i])) continue;
        if (!g_app.cfg.s.urlImport) {
            fail(r, L"Importing from web links is turned off. Turn it on: screenplus settings set url_import on");
            return;
        }
        int mode = has_flag(q, L"--page") ? URLMODE_PAGE
                 : has_flag(q, L"--download") || has_flag(q, L"--media") ? URLMODE_DOWNLOAD : URLMODE_AUTO;
        UrlImportState st;
        if (!url_import_start(q->argv[i], mode)) {
            url_import_get(&st);
            fail(r, L"%ls", st.busy ? L"Another link is still being imported." : st.text);
            return;
        }
        say(r, L"Importing %ls in the background; the Library shows its progress (screenplus logs -f follows it).\n", q->argv[i]);
        sb_puts(&r->data, "{\"started\":true}");
        return;
    }
    Config *c = &g_app.cfg;
    const wchar_t *paths[MAX_ARGS];
    int n = 0;
    for (int i = 1; i < q->argc; i++) {
        if (!file_exists(q->argv[i]) && !dir_exists(q->argv[i])) {
            fail(r, L"Not found: %ls", q->argv[i]);
            return;
        }
        paths[n++] = q->argv[i];
    }
    int before = c->count;
    int added = library_import(paths, n, FALSE);
    if (added && has_flag(q, L"--apply")) app_apply_wallpaper(c->items[before].id, NULL);   /* even over one already showing */
    say(r, L"Added %d wallpaper(s) to the library.\n", added);
    sb_puts(&r->data, "{\"added\":[");
    for (int i = before; i < c->count; i++) {
        say(r, L"  %3d  %ls [%ls]\n", i + 1, c->items[i].name, type_key(c->items[i].type));
        if (i > before) sb_puts(&r->data, ",");
        j_wallpaper(&r->data, &c->items[i]);
    }
    sb_puts(&r->data, "]}");
    if (library_slides_started)
        say(r, L"%d presentation%ls in PowerPoint; added when the video is made (see: screenplus list slides).\n",
            library_slides_started, library_slides_started == 1 ? L" is" : L"s are");
#ifndef _WIN32
    else if (!added && q->argc > 1 && pptx_is_file(q->argv[q->argc - 1]))
        say(r, L"PowerPoint files need Windows with PowerPoint. Export the presentation as a video instead.\n");
#endif
    else if (!added) say(r, L"Nothing new: already in the library, or no supported files found.\n");
}

static void cmd_export(Reply *r, const Req *q)
{
    if (q->argc != 3) {
        fail(r, L"Usage: screenplus export <wallpaper> <output.spf> | export collection:<name> <output.spp>");
        return;
    }
    const wchar_t *target = q->argv[1], *path = q->argv[2];
    BOOL ok = FALSE;
    if (str_istarts(target, L"collection:")) {
        if (!str_ieq(path_ext(path), L".spp")) { fail(r, L"A collection exports as .spp."); return; }
        ok = spp_export(target + 11, path);
    } else {
        WallpaperEntry *e = find_wallpaper(r, target);
        if (!e) return;
        if (!str_ieq(path_ext(path), L".spf")) { fail(r, L"A wallpaper exports as .spf."); return; }
        ok = spf_export(e, path);
    }
    if (!ok) { fail(r, L"Could not export. Check that the wallpaper files exist and the output folder is writable."); return; }
    say(r, L"Exported %ls.\n", path);
}

/* remove --ids <id>...: several at once (the Bare window's selection); ids, so no names to join */
static void remove_ids(Reply *r, const Req *q)
{
    int n = 0;
    for (int i = 1; i < q->argc; i++) {
        WallpaperEntry *e = config_find(&g_app.cfg, q->argv[i]);
        if (!e) continue;
        wchar_t id[SP_ID_LEN];
        str_copy(id, SP_COUNTOF(id), e->id);
        library_remove(id);
        n++;
    }
    say(r, L"Removed %d wallpaper%ls from the library.\n", n, n == 1 ? L"" : L"s");
    sb_printf(&r->data, "{\"removed\":%d}", n);
}

static void cmd_remove(Reply *r, const Req *q)
{
    if (has_flag(q, L"--ids")) {
        remove_ids(r, q);
        return;
    }
    wchar_t what[SP_MAX_PATH];
    join_args(q, 1, what, SP_COUNTOF(what));
    WallpaperEntry *e = find_wallpaper(r, what);
    if (!e) return;
    wchar_t id[SP_ID_LEN], name[SP_NAME_LEN];
    str_copy(id, SP_COUNTOF(id), e->id);
    str_copy(name, SP_COUNTOF(name), e->name);
    int slides = (e->flags & WPFLAG_PPTX) != 0;
    library_remove(id);
    say(r, slides ? L"Removed \"%ls\" and its video (the presentation itself was not touched).\n"
                  : L"Removed \"%ls\" from the library (the file itself was not touched).\n", name);
    sb_puts(&r->data, "{\"removed\":");
    jstr(&r->data, id);
    sb_puts(&r->data, "}");
}

/* move <wallpaper> <place>: its place in the library order (1 = first; first, last). */
static void cmd_move(Reply *r, const Req *q)
{
    const wchar_t *place = q->argc > 2 ? q->argv[q->argc - 1] : L"";
    wchar_t *end = NULL;
    long to = str_ieq(place, L"first") ? 1 : str_ieq(place, L"last") ? g_app.cfg.count : wcstol(place, &end, 10);
    if (end && *end) to = 0;
    if (q->argc < 3 || to < 1) {
        fail(r, L"Usage: screenplus move <wallpaper> <place>   (1 = first; first, last)");
        return;
    }
    Req rest = *q;
    rest.argc--;
    wchar_t what[SP_MAX_PATH];
    join_args(&rest, 1, what, SP_COUNTOF(what));
    WallpaperEntry *e = find_wallpaper(r, what);
    if (!e) return;
    wchar_t id[SP_ID_LEN], name[SP_NAME_LEN];
    str_copy(id, SP_COUNTOF(id), e->id);
    str_copy(name, SP_COUNTOF(name), e->name);
    int at = (int)SP_MIN(to, (long)g_app.cfg.count);
    library_move(id, at - 1);
    say(r, L"\"%ls\" is now number %d of %d in the library.\n", name, at, g_app.cfg.count);
    sb_printf(&r->data, "{\"moved\":");
    jstr(&r->data, id);
    sb_printf(&r->data, ",\"place\":%d}", at);
}

static void cmd_next(Reply *r)
{
    app_next_wallpaper();
    WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(NULL));
    if (e) say(r, L"Now showing \"%ls\".\n", e->name);
    else say(r, L"The library is empty.\n");
    sb_puts(&r->data, "{\"wallpaper\":");
    j_wallpaper(&r->data, e);
    sb_puts(&r->data, "}");
}

/* ------------------------------------------------------------------ favourites, collections, volume, rotation */

static int parse_int(const wchar_t *v, int lo, int hi, int *out);

static void cmd_favourite(Reply *r, const Req *q)
{
    if (has_flag(q, L"--ids") && q->argc > 2) {          /* favourite --ids on|off <id>...: a selection */
        int on = str_ieq(q->argv[1], L"on"), n = 0;
        for (int i = 2; i < q->argc; i++) {
            WallpaperEntry *f = config_find(&g_app.cfg, q->argv[i]);
            if (!f) continue;
            f->flags = on ? f->flags | WPFLAG_FAV : f->flags & ~WPFLAG_FAV;
            n++;
        }
        app_save_config();
        ui_on_config_changed();
        say(r, on ? L"Added %d to Favourites.\n" : L"Took %d out of Favourites.\n", n);
        sb_printf(&r->data, "{\"favourite\":%s,\"count\":%d}", on ? "true" : "false", n);
        return;
    }
    WallpaperEntry *e = q->argc > 1 ? find_wallpaper(r, q->argv[1]) : NULL;
    if (q->argc < 2) {
        fail(r, L"Usage: screenplus favourite <wallpaper> [on | off | toggle]");
        return;
    }
    if (!e) return;
    int on = (e->flags & WPFLAG_FAV) != 0;
    if (!parse_on_off(q->argc > 2 ? q->argv[2] : L"on", on, &on)) {
        fail(r, L"Usage: screenplus favourite <wallpaper> [on | off | toggle]");
        return;
    }
    e->flags = on ? e->flags | WPFLAG_FAV : e->flags & ~WPFLAG_FAV;
    app_save_config();
    ui_on_config_changed();
    say(r, L"\"%ls\" is %ls favourite.\n", e->name, on ? L"a" : L"not a");
    sb_printf(&r->data, "{\"favourite\":%s}", on ? "true" : "false");
}

/* rename <wallpaper> <new name...> */
static void cmd_rename(Reply *r, const Req *q)
{
    if (q->argc < 3) {
        fail(r, L"Usage: screenplus rename <wallpaper> <new name>");
        return;
    }
    WallpaperEntry *e = find_wallpaper(r, q->argv[1]);
    if (!e) return;
    wchar_t name[SP_NAME_LEN] = L"";
    for (int i = 2; i < q->argc; i++) {
        if (i > 2) str_cat(name, SP_COUNTOF(name), L" ");
        str_cat(name, SP_COUNTOF(name), q->argv[i]);
    }
    wchar_t *s = name;
    while (iswspace(*s)) s++;
    size_t n = wcslen(s);
    while (n && iswspace(s[n - 1])) s[--n] = 0;
    if (!n) {
        fail(r, L"A name can't be empty.");
        return;
    }
    wchar_t old[SP_NAME_LEN];
    str_copy(old, SP_COUNTOF(old), e->name);
    str_copy(e->name, SP_COUNTOF(e->name), s);
    app_save_config();
    ui_on_config_changed();
    say(r, L"\"%ls\" is now \"%ls\".\n", old, e->name);
    sb_puts(&r->data, "{\"name\":");
    jstr(&r->data, e->name);
    sb_puts(&r->data, "}");
}

/* preview <wallpaper>: records a page's or program's preview for the library (once a run) if it has none */
static void cmd_preview(Reply *r, const Req *q)
{
    if (q->argc < 2) {
        fail(r, L"Usage: screenplus preview <wallpaper>");
        return;
    }
    WallpaperEntry *e = find_wallpaper(r, q->argv[1]);
    if (!e) return;
#ifdef _WIN32
    int app = e->type == WP_APP;         /* programs: Windows only */
#else
    int app = 0;
#endif
    if (e->type != WP_HTML && !app) {
        fail(r, L"\"%ls\" isn't a page or program: its file is its preview.", e->name);
        return;
    }
    wchar_t jpg[SP_MAX_PATH];
    preview_paths(e->id, NULL, jpg, SP_COUNTOF(jpg));
#ifdef _WIN32
    int has = app ? preview_app_recorded(e->id, e->path) != 0 : file_exists(jpg);
#else
    int has = file_exists(jpg);
#endif
    if (has) {
        say(r, L"\"%ls\" has a preview.\n", e->name);
        return;
    }
    preview_request(e->id, NULL);
    say(r, L"Recording a preview of \"%ls\".\n", e->name);
}

/* collection: list; collection add|remove <name> <wallpaper>... */
static void cmd_collection(Reply *r, const Req *q)
{
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    if (!sub[0] || str_ieq(sub, L"list")) {
        wchar_t names[64][64];
        int n = config_collections(&g_app.cfg, names, 64);
        sb_puts(&r->data, "[");
        for (int k = 0; k < n; k++) {
            int count = 0;
            for (int i = 0; i < g_app.cfg.count; i++) count += config_tag_has(&g_app.cfg.items[i], names[k]);
            say(r, L"  %-30ls %d wallpaper%ls\n", names[k], count, count == 1 ? L"" : L"s");
            if (k) sb_puts(&r->data, ",");
            sb_puts(&r->data, "{\"name\":");
            jstr(&r->data, names[k]);
            sb_printf(&r->data, ",\"count\":%d}", count);
        }
        sb_puts(&r->data, "]");
        if (!n) say(r, L"No collections. Make one: screenplus collection add <name> <wallpaper>\n");
        return;
    }
    if (str_ieq(sub, L"play")) {                         /* collection play <name|favourites> [every <minutes>] */
        int mins = 0;
        if (q->argc < 3 || (q->argc > 3 && (q->argc < 5 || !str_ieq(q->argv[3], L"every") || !parse_int(q->argv[4], 1, 1440, &mins)))) {
            fail(r, L"Usage: screenplus collection play <name | favourites> [every <minutes>]");
            return;
        }
        const wchar_t *nm = q->argv[2];
        int fav = str_ieq(nm, L"favourites") || str_ieq(nm, L"favorites");
        int n = 0;
        for (int i = 0; i < g_app.cfg.count; i++)
            n += fav ? (g_app.cfg.items[i].flags & WPFLAG_FAV) != 0 : config_tag_has(&g_app.cfg.items[i], nm);
        if (!n) {
            fail(r, L"\"%ls\" has no wallpapers. See: screenplus collection", nm);
            return;
        }
        rotate_play(fav ? L"*" : nm, mins);
        ui_on_config_changed();
        say(r, L"Playing \"%ls\" (%d wallpaper%ls), a new one every %d minute%ls.\n", nm, n, n == 1 ? L"" : L"s",
            g_app.cfg.s.slideshowMin, g_app.cfg.s.slideshowMin == 1 ? L"" : L"s");
        sb_printf(&r->data, "{\"playing\":true,\"count\":%d,\"minutes\":%d}", n, g_app.cfg.s.slideshowMin);
        return;
    }
    int add = str_ieq(sub, L"add");
    if ((!add && !str_ieq(sub, L"remove")) || q->argc < 4) {
        fail(r, L"Usage: screenplus collection [list | add <name> <wallpaper>... | remove <name> <wallpaper>... | play <name>]");
        return;
    }
    int changed = 0;
    for (int i = 3; i < q->argc; i++) {
        WallpaperEntry *e = find_wallpaper(r, q->argv[i]);
        if (!e) return;
        changed += config_tag_set(e, q->argv[2], add);
    }
    if (changed) {
        app_save_config();
        ui_on_config_changed();
    }
    say(r, L"%d wallpaper%ls %ls \"%ls\".\n", changed, changed == 1 ? L"" : L"s", add ? L"added to" : L"taken out of", q->argv[2]);
    sb_printf(&r->data, "{\"changed\":%d}", changed);
}

static int parse_int(const wchar_t *v, int lo, int hi, int *out)
{
    wchar_t *end = NULL;
    long n = v ? wcstol(v, &end, 10) : 0;
    if (!v || !v[0] || (end && *end && *end != L'%') || n < lo || n > hi) return 0;
    *out = (int)n;
    return 1;
}

/* volume [0-100]: every wallpaper; volume <wallpaper> <0-100>: that wallpaper's own */
static void cmd_volume(Reply *r, const Req *q)
{
    int v = 0;
    if (q->argc == 2 && !parse_int(q->argv[1], 0, 100, &v)) {
        fail(r, L"Usage: screenplus volume [0-100] | volume <wallpaper> <0-100>");
        return;
    }
    if (q->argc > 2) {
        WallpaperEntry *e = find_wallpaper(r, q->argv[1]);
        if (!e) return;
        if (!parse_int(q->argv[2], 0, 100, &v)) {
            fail(r, L"The volume is 0 to 100.");
            return;
        }
        e->volCut = 100 - v;
        app_save_config();
        ui_on_config_changed();
        take_note_volume(e, v);
        say(r, L"\"%ls\" plays at %d%%.\n", e->name, v);
        sb_printf(&r->data, "{\"volume\":%d}", v);
        return;
    }
    if (q->argc == 2) {
        g_app.cfg.s.volume = v;
        app_save_config();
        ui_on_config_changed();
    }
    say(r, L"Volume %d%%, sound %ls.\n", g_app.cfg.s.volume, g_app.cfg.s.audio ? L"on" : L"off");
    sb_printf(&r->data, "{\"volume\":%d,\"audio\":%s}", g_app.cfg.s.volume, g_app.cfg.s.audio ? "true" : "false");
}

static void from_text(const wchar_t *from, wchar_t *out, size_t cap)
{
    if (!from[0]) str_copy(out, cap, L"every wallpaper");
    else if (wcscmp(from, L"*") == 0) str_copy(out, cap, L"favourites");
    else str_printf(out, cap, L"collection \"%ls\"", from);
}

/* slideshow [on|off] [every <minutes>] [shuffle on|off] [from all|favourites|<collection>] */
static void cmd_slideshow(Reply *r, const Req *q)
{
    Settings *s = &g_app.cfg.s;
    static const wchar_t usage[] =
        L"Usage: screenplus slideshow [on | off] [every <minutes>] [shuffle on|off] [from all | favourites | <collection>]";
    int changed = 0;
    for (int i = 1; i < q->argc; i++) {
        const wchar_t *a = q->argv[i];
        int v;
        if (parse_on_off(a, s->slideshow, &v)) { s->slideshow = v; changed = 1; }
        else if ((str_ieq(a, L"every") || str_ieq(a, L"minutes")) && i + 1 < q->argc && parse_int(q->argv[i + 1], 1, 1440, &v)) {
            s->slideshowMin = v;
            changed = 1;
            i++;
        } else if (str_ieq(a, L"shuffle") && i + 1 < q->argc && parse_on_off(q->argv[i + 1], s->shuffle, &v)) {
            s->shuffle = v;
            changed = 1;
            i++;
        } else if (str_ieq(a, L"from") && i + 1 < q->argc) {
            const wchar_t *f = q->argv[++i];
            if (str_ieq(f, L"all") || str_ieq(f, L"everything")) s->slideshowFrom[0] = 0;
            else if (str_ieq(f, L"favourites") || str_ieq(f, L"favorites") || str_ieq(f, L"fav")) str_copy(s->slideshowFrom, 64, L"*");
            else str_copy(s->slideshowFrom, SP_COUNTOF(s->slideshowFrom), f);
            changed = 1;
        } else {
            fail(r, L"%ls", usage);
            return;
        }
    }
    if (changed) {
        app_save_config();
        rotate_changed();
        ui_on_config_changed();
    }
    wchar_t from[96];
    from_text(s->slideshowFrom, from, SP_COUNTOF(from));
    say(r, L"Slideshow %ls: every %d minute%ls, %ls, from %ls.\n", s->slideshow ? L"on" : L"off", s->slideshowMin,
        s->slideshowMin == 1 ? L"" : L"s", s->shuffle ? L"shuffled" : L"in library order", from);
    sb_printf(&r->data, "{\"slideshow\":%s,\"minutes\":%d,\"shuffle\":%s,\"from\":", s->slideshow ? "true" : "false",
              s->slideshowMin, s->shuffle ? "true" : "false");
    jstr(&r->data, s->slideshowFrom);
    sb_puts(&r->data, "}");
}

/* schedule [on|off] | day <wallpaper> | night <wallpaper> | times <day hour> <night hour> */
static void cmd_schedule(Reply *r, const Req *q)
{
    Settings *s = &g_app.cfg.s;
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    int v, changed = 1;
    if (!sub[0]) changed = 0;
    else if (parse_on_off(sub, s->schedule, &v)) s->schedule = v;
    else if ((str_ieq(sub, L"day") || str_ieq(sub, L"night")) && q->argc > 2) {
        WallpaperEntry *e = find_wallpaper(r, q->argv[2]);
        if (!e) return;
        str_copy(str_ieq(sub, L"day") ? s->dayWallpaper : s->nightWallpaper, SP_ID_LEN, e->id);
    } else if (str_ieq(sub, L"times") && q->argc > 3 && parse_int(q->argv[2], 0, 23, &v)) {
        int n;
        if (!parse_int(q->argv[3], 0, 23, &n)) {
            fail(r, L"Hours are 0 to 23.");
            return;
        }
        s->dayStart = v;
        s->nightStart = n;
    } else {
        fail(r, L"Usage: screenplus schedule [on | off | day <wallpaper> | night <wallpaper> | times <day hour> <night hour>]");
        return;
    }
    if (changed) {
        app_save_config();
        rotate_changed();
        ui_on_config_changed();
    }
    WallpaperEntry *d = config_find(&g_app.cfg, s->dayWallpaper), *n = config_find(&g_app.cfg, s->nightWallpaper);
    say(r, L"Schedule %ls.\n  day   from %02d:00  %ls\n  night from %02d:00  %ls\n", s->schedule ? L"on" : L"off",
        s->dayStart, d ? d->name : L"(none)", s->nightStart, n ? n->name : L"(none)");
    sb_printf(&r->data, "{\"schedule\":%s,\"dayStart\":%d,\"nightStart\":%d,\"day\":", s->schedule ? "true" : "false",
              s->dayStart, s->nightStart);
    j_wallpaper(&r->data, d);
    sb_puts(&r->data, ",\"night\":");
    j_wallpaper(&r->data, n);
    sb_puts(&r->data, "}");
}

/* slides <wallpaper> [seconds]: a presentation's time per slide (PowerPoint renders it again) */
static void cmd_slides(Reply *r, const Req *q)
{
    WallpaperEntry *e = q->argc > 1 ? find_wallpaper(r, q->argv[1]) : NULL;
    if (q->argc < 2) {
        fail(r, L"Usage: screenplus slides <wallpaper> [seconds]");
        return;
    }
    if (!e) return;
    if (!(e->flags & WPFLAG_PPTX)) {
        fail(r, L"\"%ls\" isn't a presentation.", e->name);
        return;
    }
    int v;
    if (q->argc > 2) {
        if (!parse_int(q->argv[2], 1, 3600, &v)) {
            fail(r, L"Seconds are 1 to 3600.");
            return;
        }
        if (pptx_busy(e->id)) {
            fail(r, L"PowerPoint is still working on \"%ls\".", e->name);
            return;
        }
        if (v != entry_slide_sec(e) && !pptx_set_seconds(e->id, v)) {
            fail(r, L"Could not time the slides again (see: screenplus logs).");
            return;
        }
        ui_on_config_changed();
    }
    say(r, L"\"%ls\": %d s a slide%ls.\n", e->name, entry_slide_sec(e), pptx_busy(e->id) ? L" (PowerPoint is working on it)" : L"");
    sb_printf(&r->data, "{\"seconds\":%d,\"busy\":%s}", entry_slide_sec(e), pptx_busy(e->id) ? "true" : "false");
}

/* ------------------------------------------------------------------ look (colour grading) */

enum { LK_BRIGHT, LK_CONTRAST, LK_SAT, LK_HUE, LK_GAMMA, LK_TINT, LK_LIFT, LK_TINTV, LK_COUNT };
static const struct { const wchar_t *key, *alias; int min, max; } k_look[LK_COUNT] = {
    { L"brightness",      L"bright",   -100, 100 },
    { L"contrast",        NULL,        -100, 100 },
    { L"saturation",      L"sat",      -100, 100 },
    { L"hue",             L"hue-shift", -180, 180 },
    { L"gamma",           NULL,        -100, 100 },
    { L"tint",            L"color",       0, 0 },
    { L"tint-strength",   L"strength",    0, 100 },
    { L"tint-brightness", NULL,           0, 100 },
};

static int *look_field(WallpaperAdjust *a, int k)
{
    switch (k) {
    case LK_BRIGHT:   return &a->brightness;
    case LK_CONTRAST: return &a->contrast;
    case LK_SAT:      return &a->saturation;
    case LK_HUE:      return &a->hue;
    case LK_GAMMA:    return &a->gamma;
    case LK_LIFT:     return &a->tintLift;
    case LK_TINTV:    return &a->tintBrightness;
    default:          return NULL;
    }
}

static int look_key(const wchar_t *k)
{
    wchar_t norm[48];
    str_copy(norm, SP_COUNTOF(norm), k);
    for (wchar_t *c = norm; *c; c++) if (*c == L'_') *c = L'-';
    for (int i = 0; i < LK_COUNT; i++)
        if (str_ieq(norm, k_look[i].key) || (k_look[i].alias && str_ieq(norm, k_look[i].alias))) return i;
    if (str_ieq(norm, L"colour") || str_ieq(norm, L"tint-color") || str_ieq(norm, L"tint-colour")) return LK_TINT;
    if (str_ieq(norm, L"lift")) return LK_LIFT;
    return -1;
}

static void look_print(Reply *r, const WallpaperEntry *e, const WallpaperAdjust *a)
{
    say(r, L"Look of \"%ls\"%ls\n", e->name, e->type == WP_HTML ? L" (web wallpaper: CSS, gamma not available)"
                                                    : e->type == WP_APP ? L" (program: not available)" : L"");
    for (int k = 0; k < LK_COUNT; k++) {
        if (k == LK_TINT) {
            say(r, L"  %-16ls #%06X\n", k_look[k].key, a->tint & 0xFFFFFF);
            continue;
        }
        int v = *look_field((WallpaperAdjust *)a, k);
        if (k == LK_LIFT || k == LK_TINTV) say(r, L"  %-16ls %d%%\n", k_look[k].key, v);
        else say(r, L"  %-16ls %+d%ls\n", k_look[k].key, v, k == LK_HUE ? L" deg" : L"");
    }
    say(r, L"%ls\n", adjust_active(a) ? L"Grading is on." : L"Neutral: no grading applied.");
    sb_printf(&r->data, "{\"wallpaper\":");
    j_wallpaper(&r->data, e);
    sb_printf(&r->data, ",\"active\":%s,\"brightness\":%d,\"contrast\":%d,\"saturation\":%d,\"hue\":%d,\"gamma\":%d,"
                        "\"tint\":\"#%06X\",\"tintStrength\":%d,\"tintBrightness\":%d}",
              adjust_active(a) ? "true" : "false", a->brightness, a->contrast, a->saturation, a->hue, a->gamma,
              a->tint & 0xFFFFFF, a->tintLift, a->tintBrightness);
}

/* The Store from the terminal: it reads in the background, so listing again shows what has come in. */
static void cmd_store(Reply *r, const Req *q)
{
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    if (str_ieq(sub, L"adult")) {               /* the adult filter and its models, judged on this PC */
        const wchar_t *act = q->argc > 3 && str_ieq(q->argv[2], L"model") ? q->argv[3] : L"";
        const AdultModel *m = adult_model();
        if (str_ieq(act, L"use")) {
            if (q->argc < 5 || !adult_model_choose(q->argv[4])) { fail(r, L"Unknown model. See: screenplus store adult"); return; }
            m = adult_model();
            say(r, L"The adult filter now uses %ls.%ls\n", m->name, adult_model_ready() ? L"" : L" It downloads when the Store needs it.");
            return;
        }
        if (str_ieq(act, L"download")) {
            if (adult_model_ready()) say(r, L"%ls is already downloaded.\n", m->name);
            else if (adult_model_at(model_mgr_adult(model_mgr_downloading_index())) == m) say(r, L"%ls is downloading. See: screenplus store adult\n", m->name);
            else if (adult_model_fetch()) say(r, L"Downloading %ls (%.0f MB). See: screenplus store adult\n", m->name, m->size / 1048576.0);
            else fail(r, L"The download could not start. Another model job may be running.");
            return;
        }
        if (str_ieq(act, L"delete")) {
            int row = -1;
            for (int i = 0; i < model_mgr_count(); i++)
                if (adult_model_at(model_mgr_adult(i)) == m) row = i;
            if (row >= 0 && model_mgr_delete(row)) say(r, L"%ls is deleted. The filter now uses %ls.\n", m->name, adult_model()->name);
            else fail(r, L"Could not delete the model (it isn't downloaded, or it is in use).");
            return;
        }
        if (q->argc > 2) {
            fail(r, L"Usage: screenplus store adult [model use <key> | model download | model delete]");
            return;
        }
        say(r, L"Adult filter: %ls\nModels (use one with: screenplus store adult model use <key>):\n", g_app.cfg.s.adultFilter ? L"on" : L"off");
        for (int i = 0; i < adult_model_count(); i++) {
            const AdultModel *a = adult_model_at(i);
            say(r, L"  %ls %-16ls %-24ls %4.0f MB  %ls\n", a == m ? L"*" : L" ", a->key, a->name, a->size / 1048576.0,
                adult_model_ready_for(a) ? L"downloaded" : L"not downloaded");
        }
        const wchar_t *st = adult_status();
        if (st[0]) say(r, L"%ls\n", st);
        return;
    }
    store_open();
    if (str_ieq(sub, L"search")) {
        store_search(q->argc > 2 ? q->argv[2] : L"");
        say(r, L"Searching. See: screenplus store\n");
        return;
    }
    if (str_ieq(sub, L"more")) {
        store_more();
        say(r, L"Reading the next pages. See: screenplus store\n");
        return;
    }
    const StoreState *s = store_get();
    if (str_ieq(sub, L"get")) {
        int n = q->argc > 2 ? _wtoi(q->argv[2]) : 0;
        if (n < 1 || n > s->viewCount) {
            fail(r, L"Usage: screenplus store get <number from the list>");
            return;
        }
        store_download(s->view[n - 1]);
        say(r, L"\"%ls\": downloading into the library, or opening its page if the site has no direct file.\n", s->items[s->view[n - 1]].title);
        return;
    }
    int previews = has_flag(q, L"--previews");
    if (s->failed) say(r, L"The Store could not be read: %ls\n", s->error);
    if (s->notice[0]) say(r, L"%ls\n", s->notice);
    for (int i = 0; i < s->viewCount && i < 60; i++) {
        const StoreItem *it = &s->items[s->view[i]];
        say(r, L"%4d  %-13ls %-5ls %ls\n", i + 1, store_source_name(it->source), it->kind == SKIND_LIVE ? L"live" : L"still", it->title);
    }
    say(r, L"%d shown%ls\n", s->viewCount, s->loading ? L", still loading" : L"");
    sb_printf(&r->data, "{\"loading\":%s,\"failed\":%s,\"error\":", s->loading ? "true" : "false", s->failed ? "true" : "false");
    jstr(&r->data, s->error);
    sb_puts(&r->data, ",\"notice\":");
    jstr(&r->data, s->notice);
    sb_puts(&r->data, ",\"items\":[");
    for (int i = 0; i < s->viewCount && i < 60; i++) {
        const StoreItem *it = &s->items[s->view[i]];
        if (i) sb_puts(&r->data, ",");
        sb_printf(&r->data, "{\"number\":%d,\"title\":", i + 1);
        jstr(&r->data, it->title);
        sb_puts(&r->data, ",\"source\":");
        jstr(&r->data, store_source_name(it->source));
        sb_puts(&r->data, ",\"kind\":");
        sb_puts(&r->data, it->kind == SKIND_LIVE ? "\"live\"" : "\"still\"");
        /* --previews (the Bare window): fetch each card's preview and name its cached file */
        if (previews) store_want(s->view[i], 480, 0);
        WallpaperEntry pe;
        sb_puts(&r->data, ",\"preview\":");
        jstr(&r->data, store_preview_entry(s->view[i], &pe) ? pe.path : L"");
        sb_puts(&r->data, ",\"badge\":");
        jstr(&r->data, it->badge);
        int pct = -1, dl = store_dl_state(s->view[i], &pct);
        sb_printf(&r->data, ",\"width\":%d,\"height\":%d,\"download\":%d,\"percent\":%d}", it->w, it->h, dl, pct);
    }
    sb_puts(&r->data, "]}");
}

/* SHARP: `licence` opens Apple's licence, `agree` accepts it (the next cool with SHARP downloads it), a path names the
 * user's own .onnx and makes it the chosen model. */
static void cmd_sharp(Reply *r, const Req *q)
{
    int i = depth_model_find(L"sharp");
    wchar_t f[SP_MAX_PATH];
    if (q->argc > 1 && (str_ieq(q->argv[1], L"licence") || str_ieq(q->argv[1], L"license") || str_ieq(q->argv[1], L"page"))) {
        shell_open(SHARP_LICENCE_URL);
        say(r, L"Opened %ls\n", SHARP_LICENCE_URL);
        return;
    }
    if (q->argc > 1 && str_ieq(q->argv[1], L"agree")) {
        depth_model_accept(i);
        say(r, L"Licence accepted. SHARP downloads the next time a picture is made cooler with it.\n");
        return;
    }
    if (q->argc > 1) {
        if (!file_exists(q->argv[1]) || !str_ieq(path_ext(q->argv[1]), L".onnx")) {
            say(r, L"No .onnx file there. Give its full path.\n");
            return;
        }
        if (!depth_model_has_weights(q->argv[1])) {
            say(r, L"Its weights are missing. Keep the .onnx.data file beside the .onnx.\n");
            return;
        }
        if (!depth_set_model_file(i, q->argv[1])) {
            say(r, L"The path could not be saved.\n");
            return;
        }
        str_copy(g_app.cfg.s.depthModel, SP_COUNTOF(g_app.cfg.s.depthModel), L"sharp");
        app_save_config();
    }
    depth_model_file(i, f, SP_COUNTOF(f));
    if (depth_model_ready(i)) say(r, L"SHARP model: %ls\n", f);
    else say(r, L"No SHARP model yet. " SHARP_TERMS L"\nLicence: " SHARP_LICENCE_URL L"\nAccept: screenplus sharp agree\nOr your own: screenplus sharp <model.onnx>\n");
}

/* ------------------------------------------------------------------ recordings and Make wallpaper cooler
 * The record button of a Customise section, for windows that drive Screen+ through commands (the Bare window):
 * `record <section> start` begins a take, the look / volume / props commands that follow note their changes into
 * it, `stop` saves the loop the engine plays. Same storage and maths as the classic window (wprec_* in
 * wallpaper_api.c). */

static const char *const k_recSections[REC_SECTIONS] = { "look", "props", "volume" };
static const char *const k_recLookKeys[LK_COUNT] = { "brightness", "contrast", "saturation", "hue", "gamma", "tint",
                                                     "tintLift", "tintBrightness" };

static struct {
    RecTake        *k;
    int             sec;
    wchar_t         id[SP_ID_LEN];
    WallpaperAdjust start, last;
    int             volumeLast;
    int             count;
    char          **names;          /* props: each property's name and value when the take began */
    JVal          **values;
} g_take;

static void take_drop(void)
{
    for (int i = 0; i < g_take.count; i++) {
        free(g_take.names[i]);
        json_free(g_take.values[i]);
    }
    free(g_take.names);
    free(g_take.values);
    g_take.names = NULL;
    g_take.values = NULL;
    g_take.count = 0;
}

static int take_for(const WallpaperEntry *e, int sec) { return g_take.k && g_take.sec == sec && str_ieq(g_take.id, e->id); }

static void take_note_look(const WallpaperEntry *e, const WallpaperAdjust *now)
{
    if (!take_for(e, REC_LOOK)) return;
    for (int k = 0; k < LK_COUNT; k++) {
        if (k == LK_TINT) {
            if (now->tint == g_take.last.tint) continue;
            JVal *b = wpapi_num_value(g_take.start.tint, 1), *v = wpapi_num_value(now->tint, 1);
            wprec_take_note(g_take.k, "tint", RT_COLOR, 0, 1, 0, 0, b, v);
            json_free(b);
            json_free(v);
            continue;
        }
        int *was = look_field(&g_take.last, k), value = *look_field((WallpaperAdjust *)now, k);
        if (value == *was) continue;
        JVal *b = wpapi_num_value(*look_field(&g_take.start, k), 1), *v = wpapi_num_value(value, 1);
        wprec_take_note(g_take.k, k_recLookKeys[k], RT_NUM, 0, 1, k_look[k].min, k_look[k].max, b, v);
        json_free(b);
        json_free(v);
    }
    g_take.last = *now;
}

static void take_note_volume(const WallpaperEntry *e, int value)
{
    if (!take_for(e, REC_VOLUME) || value == g_take.volumeLast) return;
    JVal *b = wpapi_num_value(g_take.volumeLast, 1), *v = wpapi_num_value(value, 1);
    wprec_take_note(g_take.k, "volume", RT_NUM, 0, 1, 0, 100, b, v);
    json_free(b);
    json_free(v);
    g_take.volumeLast = value;
}

static void take_note_prop(const WallpaperEntry *e, const CustomProp *cp)
{
    if (!take_for(e, REC_PROPS)) return;
    for (int i = 0; i < g_take.count; i++) {
        if (strcmp(g_take.names[i], cp->name)) continue;
        int kind, style = 0;
        switch (cp->type) {
        case CP_SLIDER:   kind = RT_NUM; break;
        case CP_CHECKBOX: kind = RT_BOOL; break;
        case CP_COLOR:    kind = RT_COLOR; wpapi_color_get(cp, &style); break;
        default:          kind = RT_CHOICE; break;     /* dropdowns, combos, files, text */
        }
        wprec_take_note(g_take.k, cp->name, kind, style, cp->step, cp->min, cp->max, g_take.values[i], cp->value);
        return;
    }
}

/* Ends the take: TRUE when it saved a recording. */
static BOOL take_stop(void)
{
    if (!g_take.k) return FALSE;
    Rec rec;
    BOOL ok = wprec_take_finish(g_take.k, &rec);
    g_take.k = NULL;
    take_drop();
    if (ok) wprec_save(g_take.id, g_take.sec, &rec);
    wprec_free(&rec);
    customise_changed();
    return ok;
}

static void take_start(WallpaperEntry *e, int sec)
{
    take_stop();
    wprec_save(e->id, sec, NULL);                    /* a new take replaces the old one, which stops playing */
    g_take.sec = sec;
    str_copy(g_take.id, SP_COUNTOF(g_take.id), e->id);
    wpapi_load_adjust(e->id, &g_take.start);
    g_take.last = g_take.start;
    g_take.volumeLast = entry_volume(e);
    if (sec == REC_PROPS && e->format) {
        int n = 0;
        CustomProp *list = wpapi_props_list(e, &n);
        g_take.names = n ? (char **)calloc((size_t)n, sizeof *g_take.names) : NULL;
        g_take.values = n ? (JVal **)calloc((size_t)n, sizeof *g_take.values) : NULL;
        if (g_take.names && g_take.values) {
            g_take.count = n;
            for (int i = 0; i < n; i++) {
                size_t len = strlen(list[i].name) + 1;
                g_take.names[i] = (char *)malloc(len);
                if (g_take.names[i]) memcpy(g_take.names[i], list[i].name, len);
                else g_take.names[i] = (char *)calloc(1, 1);
                wpapi_jval_copy(&g_take.values[i], list[i].value);
            }
        }
        wpapi_props_free(list, n);
    }
    g_take.k = wprec_take_start();
    customise_changed();
}

/* Pause holds the playhead and makes the frame it stopped on the section's own settings; play carries on. */
static void rec_toggle_pause(WallpaperEntry *e, int sec, Rec *r, int pause)
{
    double now = wprec_now();
    if (!pause && r->paused > 0) {
        r->epoch += now - r->paused;
        r->paused = 0;
    } else if (pause && r->paused <= 0) {
        double pos = wprec_pos(r, now);
        r->paused = now;
        if (sec == REC_LOOK) {
            WallpaperAdjust a;
            wpapi_load_adjust(e->id, &a);
            wprec_look(r, pos, &a);
            wpapi_save_adjust(e->id, &a);
        } else if (sec == REC_VOLUME && r->count) {
            e->volCut = 100 - SP_CLAMP((int)lround(wprec_num(&r->t[0], r->n, pos)), 0, 100);
            app_save_config();
        } else if (sec == REC_PROPS) {
            for (int k = 0; k < r->count; k++) {
                JVal *v = wprec_value(&r->t[k], r->n, pos);
                if (v) wpapi_save_override(e, r->t[k].key, v);
                json_free(v);
            }
        }
    }
}

static const char *rec_kind_name(int kind)
{
    return kind == RT_BOOL ? "bool" : kind == RT_CHOICE ? "choice" : kind == RT_COLOR ? "colour" : "number";
}

/* One section's recording as JSON: the played samples (at most 240, heights 0..1; colours as #RRGGBB). */
static void rec_json(StrBuf *b, const WallpaperEntry *e, int sec, const Rec *r)
{
    if (!r->n) {
        sb_puts(b, "null");
        return;
    }
    double now = wprec_now();
    sb_printf(b, "{\"samples\":%d,\"seconds\":%.3f,\"speed\":%.4g,\"smooth\":%d,\"paused\":%s,\"position\":%.4f,"
                 "\"rate\":%d,\"tracks\":[",
              r->n, (double)r->n / REC_RATE, r->speed, r->smooth, r->paused > 0 ? "true" : "false",
              wprec_pos(r, now) / (double)r->n, REC_RATE);
    int props = 0;
    CustomProp *list = sec == REC_PROPS && e->format ? wpapi_props_list(e, &props) : NULL;
    for (int k = 0; k < r->count; k++) {
        const RecTrack *t = &r->t[k];
        const wchar_t *label = NULL;
        wchar_t wkey[96];
        if (k) sb_puts(b, ",");
        sb_puts(b, "{\"key\":");
        json_write_string(b, t->key);
        for (int i = 0; i < props && !label; i++) if (!strcmp(list[i].name, t->key)) label = list[i].label;
        for (int i = 0; sec == REC_LOOK && !label && i < LK_COUNT; i++) if (!strcmp(k_recLookKeys[i], t->key)) label = k_look[i].key;
        if (sec == REC_VOLUME) label = L"volume";
        if (!label) {
            MultiByteToWideChar(CP_UTF8, 0, t->key, -1, wkey, SP_COUNTOF(wkey));
            label = wkey;
        }
        sb_puts(b, ",\"label\":");
        jstr(b, label);
        sb_printf(b, ",\"kind\":\"%s\",\"lo\":%.10g,\"hi\":%.10g", rec_kind_name(t->kind), t->lo, t->hi);
        if (t->opts) {
            sb_puts(b, ",\"options\":");
            json_write(b, t->opts);
        }
        sb_puts(b, ",\"values\":[");
        int count = SP_MIN(r->n, 240);
        for (int i = 0; i < count; i++) {
            float v = t->play ? t->play[(int)((double)i * r->n / count)] : t->v[(int)((double)i * r->n / count)];
            if (i) sb_puts(b, ",");
            if (t->kind == RT_COLOR) sb_printf(b, "\"#%06X\"", (unsigned)v & 0xFFFFFF);
            else sb_printf(b, "%.3f", SP_CLAMP(wprec_norm(t, v, 0), 0.0f, 1.0f));
        }
        sb_puts(b, "]}");
    }
    wpapi_props_free(list, props);
    sb_puts(b, "]}");
}

static int rec_section(const wchar_t *w)
{
    for (int s = 0; s < REC_SECTIONS; s++) {
        wchar_t name[16];
        MultiByteToWideChar(CP_UTF8, 0, k_recSections[s], -1, name, SP_COUNTOF(name));
        if (str_ieq(w, name)) return s;
    }
    if (str_ieq(w, L"properties") || str_ieq(w, L"settings")) return REC_PROPS;
    if (str_ieq(w, L"sound")) return REC_VOLUME;
    return -1;
}

static int rec_track(const Rec *r, const wchar_t *w)
{
    int n = 0;
    if (parse_int(w, 1, r->count, &n)) return n - 1;
    for (int k = 0; k < r->count; k++) {
        wchar_t key[96];
        MultiByteToWideChar(CP_UTF8, 0, r->t[k].key, -1, key, SP_COUNTOF(key));
        if (str_ieq(w, key)) return k;
    }
    return -1;
}

static int rec_preset(const wchar_t *w)
{
    for (int p = 0; p < RP_COUNT; p++)
        if (str_ieq(w, k_recPresetNames[p])) return p;
    for (int p = 0; p < RP_COUNT; p++)
        if (str_icontains(k_recPresetNames[p], w)) return p;
    return -1;
}

#define REC_USAGE L"Usage: screenplus record [<look|props|volume> start | stop | delete | pause | play |\n" \
                  L"                                   speed <0.25-4> | smooth <0-100> | preset <track> <preset> [times] |\n" \
                  L"                                   draw <track> <x0> <y0> <x1> <y1>] [--display N]"

/* record: the take and each section's recording, plus the presets (shapes drawn at 48 points). */
static void cmd_record(Reply *r, const Req *q)
{
    const MonitorInfo *mon;
    WallpaperEntry *e = target_wallpaper(r, q, &mon);
    if (!e) return;
    if (q->argc > 1) {
        int sec = rec_section(q->argv[1]);
        const wchar_t *op = q->argc > 2 ? q->argv[2] : L"";
        if (sec < 0 || !op[0]) { fail(r, REC_USAGE); return; }
        if (str_ieq(op, L"start")) {
            take_start(e, sec);
            say(r, L"Recording %hs: change it, then: screenplus record %hs stop\n", k_recSections[sec], k_recSections[sec]);
            return;
        }
        if (str_ieq(op, L"stop")) {
            if (!take_for(e, sec)) { fail(r, L"Not recording %hs.", k_recSections[sec]); return; }
            if (take_stop()) say(r, L"Saved: the %hs recording plays on a loop.\n", k_recSections[sec]);
            else say(r, L"Nothing changed while recording, so there is nothing to play.\n");
            return;
        }
        if (str_ieq(op, L"delete")) {
            if (take_for(e, sec)) take_stop();
            wprec_save(e->id, sec, NULL);
            customise_changed();
            say(r, L"The %hs recording is deleted.\n", k_recSections[sec]);
            return;
        }
        Rec rec;
        if (!wprec_load(e->id, sec, &rec) || !rec.n) {
            wprec_free(&rec);
            fail(r, L"\"%ls\" has no %hs recording.", e->name, k_recSections[sec]);
            return;
        }
        BOOL ok = TRUE;
        if (str_ieq(op, L"pause") || str_ieq(op, L"play")) {
            rec_toggle_pause(e, sec, &rec, str_ieq(op, L"pause"));
        } else if (str_ieq(op, L"speed") && q->argc > 3) {
            double now = wprec_now(), pos = wprec_pos(&rec, now);
            rec.speed = SP_CLAMP(_wtof(q->argv[3]), 0.25, 4.0);
            rec.epoch = now - pos / (rec.speed * REC_RATE) * 1000.0;   /* the playhead stays where it is */
        } else if (str_ieq(op, L"smooth") && q->argc > 3) {
            rec.smooth = SP_CLAMP(_wtoi(q->argv[3]), 0, 100);
            wprec_prepare(&rec);
        } else if (str_ieq(op, L"preset") && q->argc > 4) {
            int t = rec_track(&rec, q->argv[3]), p = rec_preset(q->argv[4]);
            if (q->argc > 5 && p >= 0) wprec_preset_reps_set(p, _wtoi(q->argv[5]));
            ok = t >= 0 && p >= 0 && wprec_apply_preset(&rec, t, p, (unsigned)wprec_now() | 1u);
        } else if (str_ieq(op, L"draw") && q->argc > 7) {
            int t = rec_track(&rec, q->argv[3]);
            ok = t >= 0 && wprec_draw(&rec, t, (float)_wtof(q->argv[4]), (float)_wtof(q->argv[5]),
                                      (float)_wtof(q->argv[6]), (float)_wtof(q->argv[7]));
        } else {
            ok = FALSE;
        }
        if (ok) {
            wprec_save(e->id, sec, &rec);
            customise_changed();
        }
        wprec_free(&rec);
        if (!ok) { fail(r, REC_USAGE); return; }
    }
    /* show */
    sb_puts(&r->data, "{\"recording\":");
    if (g_take.k && str_ieq(g_take.id, e->id)) {
        sb_printf(&r->data, "{\"section\":\"%s\",\"seconds\":%.1f}", k_recSections[g_take.sec], wprec_take_seconds(g_take.k));
        say(r, L"Recording %hs: %.0f s\n", k_recSections[g_take.sec], wprec_take_seconds(g_take.k));
    } else {
        sb_puts(&r->data, "null");
    }
    for (int s = 0; s < REC_SECTIONS; s++) {
        Rec rec;
        wprec_load(e->id, s, &rec);
        sb_printf(&r->data, ",\"%s\":", k_recSections[s]);
        rec_json(&r->data, e, s, &rec);
        if (rec.n)
            say(r, L"%-7hs %.1f s, %d track%ls, speed %.2gx, smoothing %d%%%ls\n", k_recSections[s], (double)rec.n / REC_RATE,
                rec.count, rec.count == 1 ? L"" : L"s", rec.speed, rec.smooth, rec.paused > 0 ? L", paused" : L"");
        else
            say(r, L"%-7hs no recording\n", k_recSections[s]);
        wprec_free(&rec);
    }
    sb_puts(&r->data, ",\"presets\":[");
    for (int p = 0; p < RP_COUNT; p++) {
        sb_puts(&r->data, p ? ",{\"name\":" : "{\"name\":");
        jstr(&r->data, k_recPresetNames[p]);
        sb_printf(&r->data, ",\"times\":%d,\"shape\":[", wprec_preset_reps(p));
        for (int i = 0; i < 48; i++) sb_printf(&r->data, i ? ",%.3f" : "%.3f", wprec_preset_at(p, i / 47.0f, 7u));
        sb_puts(&r->data, "]}");
    }
    sb_puts(&r->data, "]}");
}

static const wchar_t *const k_coolLevels[] = { L"Can't run", L"Very hard", L"Slow", L"OK", L"Good", L"Very good" };

static double cool_seconds(const WallpaperEntry *e)
{
    int cool = (e->flags & WPFLAG_DEPTH) != 0;
    if (cool ? !(e->flags & WPFLAG_DEPTHVIDEO) : e->type != WP_VIDEO) return 0.0;
    double s = depth_video_seconds(cool ? e->thumb : e->path);
    return s > 0 ? s : 30.0;                         /* length unknown: rate it as a typical loop */
}

/* cool [on [model] | off | cancel]: Make wallpaper cooler (interactive depth) for the wallpaper on screen. */
static void cmd_cool(Reply *r, const Req *q)
{
    const MonitorInfo *mon;
    WallpaperEntry *e = target_wallpaper(r, q, &mon);
    if (!e) return;
    const wchar_t *op = q->argc > 1 ? q->argv[1] : L"";
    int can = depth_can_cool(e) || (e->flags & WPFLAG_DEPTH);
    if (str_ieq(op, L"cancel")) {
        depth_cancel();
    } else if (str_ieq(op, L"off")) {
        depth_revert(e->id);
    } else if (str_ieq(op, L"on")) {
        if (!can) { fail(r, L"Make wallpaper cooler works on pictures and local videos."); return; }
        if (q->argc > 2) {
            int m = depth_model_find(q->argv[2]);
            DepthEstimate est;
            if (m < 0) { fail(r, L"Unknown model \"%ls\".", q->argv[2]); return; }
            depth_estimate(m, cool_seconds(e), &est);
            if (est.level == 0) { fail(r, L"%ls needs more memory than this PC has.", depth_model(m)->name); return; }
            if (depth_model(m)->user && !depth_model_ready(m) && !depth_model_accepted(m)) {
                fail(r, L"%ls needs its licence accepted first: " SHARP_LICENCE_URL L", then: screenplus sharp agree", depth_model(m)->name);
                return;
            }
            str_copy(g_app.cfg.s.depthModel, SP_COUNTOF(g_app.cfg.s.depthModel), depth_model(m)->key);
            app_save_config();
        }
        e->flags &= ~WPFLAG_NOCOOL;
        if (!depth_start(e->id)) { fail(r, L"Busy with another wallpaper."); return; }
    } else if (op[0] && !str_ieq(op, L"show")) {
        fail(r, L"Usage: screenplus cool [on [model] | off | cancel] [--display N]");
        return;
    }
    DepthState st;
    depth_get(&st);
    int cool = (e->flags & WPFLAG_DEPTH) != 0, mine = !st.id[0] || str_ieq(st.id, e->id);
    int busy = st.busy && mine, failed = !st.busy && st.failed && st.text[0] && mine;
    int n = depth_model_count(), chosen = SP_MAX(0, depth_model_find(g_app.cfg.s.depthModel)), used = depth_entry_model(e);
    double secs = cool_seconds(e);
    if (secs > 0 && depth_model(chosen)->splat) chosen = 0;   /* what a video really gets */
    say(r, L"%ls: %ls%ls\n", e->name, !can ? L"can't be made cooler" : cool ? L"interactive depth is on" : L"plain",
        busy ? L" (working)" : L"");
    if (st.text[0] && mine) say(r, L"%ls\n", st.text);
    sb_printf(&r->data, "{\"can\":%s,\"cool\":%s,\"busy\":%s,\"otherBusy\":%s,\"failed\":%s,\"percent\":%d,\"mouse\":%s,"
                        "\"ready\":%s,\"video\":%s,\"text\":",
              can ? "true" : "false", cool ? "true" : "false", busy ? "true" : "false", st.busy && !mine ? "true" : "false",
              failed ? "true" : "false", busy ? st.percent : -1, g_app.cfg.s.htmlMouse ? "true" : "false",
              depth_ready() ? "true" : "false", secs > 0 ? "true" : "false");
    jstr(&r->data, mine ? st.text : L"");
    sb_puts(&r->data, ",\"model\":");
    jstr(&r->data, depth_model(chosen)->key);
    sb_puts(&r->data, ",\"models\":[");
    for (int i = 0; i < n; i++) {
        const DepthModel *m = depth_model(i);
        DepthEstimate est;
        depth_estimate(i, secs, &est);
        if (i) sb_puts(&r->data, ",");
        sb_puts(&r->data, "{\"key\":");
        jstr(&r->data, m->key);
        sb_puts(&r->data, ",\"name\":");
        jstr(&r->data, m->name);
        sb_puts(&r->data, ",\"desc\":");
        jstr(&r->data, m->desc);
        sb_printf(&r->data, ",\"ready\":%s,\"used\":%s,\"user\":%s,\"accepted\":%s,\"off\":%s,\"level\":%d,\"seconds\":%.1f,\"size\":%lld,\"rating\":",
                  depth_model_ready(i) ? "true" : "false", i == used ? "true" : "false", m->user ? "true" : "false",
                  depth_model_accepted(i) ? "true" : "false",
                  m->splat && secs > 0 ? "true" : "false", est.level, est.seconds, (long long)(m->size + m->dataSize));
        jstr(&r->data, k_coolLevels[SP_CLAMP(est.level, 0, 5)]);
        sb_puts(&r->data, "}");
    }
    sb_puts(&r->data, "]}");
}

static void cmd_look(Reply *r, const Req *q)
{
    const MonitorInfo *mon;
    WallpaperEntry *e = target_wallpaper(r, q, &mon);
    if (!e) return;
    WallpaperAdjust a;
    wpapi_load_adjust(e->id, &a);
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    if (!sub[0] || str_ieq(sub, L"show") || str_ieq(sub, L"get")) {
        look_print(r, e, &a);
        return;
    }
    if (str_ieq(sub, L"reset")) {
        a = adjust_defaults();
        wpapi_save_adjust(e->id, &a);
        customise_changed();
        take_note_look(e, &a);
        say(r, L"Look reset to neutral.\n\n");
        look_print(r, e, &a);
        return;
    }
    if (!str_ieq(sub, L"set")) {
        fail(r, L"Usage: screenplus look [set <key> <value> ... | reset] [--display N]");
        return;
    }
    if (q->argc < 3) {
        fail(r, L"Usage: screenplus look set <key> <value> [<key> <value> ...]   (or key=value)\n"
                L"Keys: brightness contrast saturation gamma (-100..100), hue (-180..180),\n"
                L"      tint (#RRGGBB), tint-strength tint-brightness (0..100)");
        return;
    }
    int gammaOnWeb = 0;
    for (int i = 2; i < q->argc; i++) {
        wchar_t key[48], val[48];
        const wchar_t *eq = wcschr(q->argv[i], L'=');
        if (eq) {
            str_copyn(key, SP_COUNTOF(key), q->argv[i], (size_t)(eq - q->argv[i]));
            str_copy(val, SP_COUNTOF(val), eq + 1);
        } else {
            if (i + 1 >= q->argc) {
                fail(r, L"Missing value for \"%ls\".", q->argv[i]);
                return;
            }
            str_copy(key, SP_COUNTOF(key), q->argv[i]);
            str_copy(val, SP_COUNTOF(val), q->argv[++i]);
        }
        int k = look_key(key);
        if (k < 0) {
            fail(r, L"Unknown look key \"%ls\". Keys: brightness contrast saturation hue gamma tint tint-strength tint-brightness", key);
            return;
        }
        if (k == LK_TINT) {
            uint32_t rgb;
            if (!wpapi_parse_rgb(val, &rgb)) {
                fail(r, L"tint wants a colour like #3366FF, not \"%ls\".", val);
                return;
            }
            a.tint = rgb;
            continue;
        }
        wchar_t *end = NULL;
        long v = wcstol(val, &end, 10);
        if (!end || end == val || *end) {
            fail(r, L"%ls wants a whole number, not \"%ls\".", k_look[k].key, val);
            return;
        }
        *look_field(&a, k) = SP_CLAMP((int)v, k_look[k].min, k_look[k].max);
        if (k == LK_GAMMA && v && e->type == WP_HTML) gammaOnWeb = 1;
    }
    wpapi_save_adjust(e->id, &a);
    customise_changed();
    wpapi_load_adjust(e->id, &a);
    take_note_look(e, &a);
    look_print(r, e, &a);
    if (gammaOnWeb) say(r, L"Note: gamma has no effect on web wallpapers.\n");
}

/* upscale [off|smooth|sharp|realesrgan]: Real-ESRGAN fetches its model first when it has to (as the window does) */
static void cmd_upscale(Reply *r, const Req *q)
{
    static const wchar_t *names[] = { L"off", L"smooth", L"sharp", L"realesrgan" };
    const MonitorInfo *mon;
    WallpaperEntry *e = target_wallpaper(r, q, &mon);
    if (!e) return;
    if (e->type != WP_VIDEO && e->type != WP_IMAGE && !(e->flags & WPFLAG_DEPTH)) {
        fail(r, L"Upscaling is for videos, images and Make wallpaper cooler pictures.");
        return;
    }
    int ai = !(e->flags & WPFLAG_DEPTH) && (e->type == WP_IMAGE || !(e->flags & WPFLAG_YTDLP));   /* the window's rule */
    if (q->argc > 1) {
        int m = -1;
        for (int i = 0; i < 4; i++) if (str_ieq(q->argv[1], names[i])) m = i;
        if (str_ieq(q->argv[1], L"real-esrgan") || str_ieq(q->argv[1], L"esrgan") || str_ieq(q->argv[1], L"ai")) m = UPSCALE_REALESRGAN;
        if (m < 0 || (m == UPSCALE_SMOOTH && e->type == WP_IMAGE) || (m == UPSCALE_REALESRGAN && !ai)) {
            fail(r, m == UPSCALE_REALESRGAN ? L"Real-ESRGAN is for local videos and pictures."
                  : e->type == WP_IMAGE ? L"Usage: screenplus upscale [off|sharp|realesrgan]   (images are already scaled smoothly)"
                                        : L"Usage: screenplus upscale [off|smooth|sharp|realesrgan]");
            return;
        }
        if (!upscale_choose(e, m)) {
            fail(r, L"The upscaling model download could not start. Another depth job may be running.");
            return;
        }
        ui_on_customise_changed();                        /* upscale_choose applied it */
    }
    int up = SP_CLAMP(wpapi_load_upscale(e->id), UPSCALE_OFF, UPSCALE_REALESRGAN);
    wchar_t cache[SP_MAX_PATH];
    int model = upscale_model_ready(), cachedKind = depth_upscale_video_path(e, cache, SP_COUNTOF(cache));
    int ready = up == UPSCALE_REALESRGAN && model && (!cachedKind || file_exists(cache));
    say(r, L"Upscaling: %ls\n", names[up]);
    if (up == UPSCALE_REALESRGAN && !model)
        say(r, model_mgr_downloading_index() == 7 ? L"The Real-ESRGAN model is downloading; it applies when it is there.\n"
                                                  : L"The Real-ESRGAN model isn't downloaded.\n");
    else if (up == UPSCALE_REALESRGAN && !ready) say(r, L"Real-ESRGAN is still working on it (see: screenplus status).\n");
    sb_printf(&r->data, "{\"upscale\":\"%s\",\"smooth\":%s,\"realesrgan\":%s,\"model\":%s,\"ready\":%s}",
              (const char *[]){ "off", "smooth", "sharp", "realesrgan" }[up], e->type == WP_IMAGE ? "false" : "true",
              ai ? "true" : "false", model ? "true" : "false", ready ? "true" : "false");
}

/* layout [<preset> | custom x y w h] [border <fill> [#RRGGBB]] | reset: where the picture sits and what fills the rest */
static int named(const wchar_t *w, const char *a)             /* ASCII names, any case */
{
    while (*w && *a && towlower(*w) == (wint_t)tolower((unsigned char)*a)) { w++; a++; }
    return !*w && !*a;
}

/* The display's and the picture's width / height, for drawing the layout (a stream: 16:9). */
/* The display (span: every display) and the picture, in pixels, for the layout's rect. */
static void layout_sizes(const WallpaperEntry *e, const MonitorInfo *mon, int out[4])
{
    RECT b = mon ? mon->rect : g_app.monCount ? g_app.mons[0].rect : (RECT){ 0, 0, 1920, 1080 };
    if (!mon && g_app.monCount && g_app.cfg.s.displayMode == DM_SPAN)
        for (int i = 1; i < g_app.monCount; i++) {
            const RECT *m = &g_app.mons[i].rect;
            b.left = SP_MIN(b.left, m->left);
            b.top = SP_MIN(b.top, m->top);
            b.right = SP_MAX(b.right, m->right);
            b.bottom = SP_MAX(b.bottom, m->bottom);
        }
    int sw = 0, sh = 0;
    out[0] = SP_MAX((int)(b.right - b.left), 1);
    out[1] = SP_MAX((int)(b.bottom - b.top), 1);
#ifdef _WIN32
    if (!thumbs_media_size(e, &sw, &sh)) sw = sh = 0;
#else
    (void)e;                                         /* the Linux service has no thumbnailer: 16:9 */
#endif
    out[2] = sw > 0 && sh > 0 ? sw : 1920;
    out[3] = sw > 0 && sh > 0 ? sh : 1080;
}

static void cmd_layout(Reply *r, const Req *q)
{
    const MonitorInfo *mon;
    WallpaperEntry *e = target_wallpaper(r, q, &mon);
    if (!e) return;
    WallpaperLayout l;
    wpapi_load_layout(e->id, &l);
    if (e->type == WP_APP) {
        fail(r, L"\"%ls\" is a program: it lays out its own picture.", e->name);
        return;
    }
    int page = e->type == WP_HTML && !(e->flags & WPFLAG_DEPTH), changed = 0;   /* a depth page is its picture */
    for (int i = 1; i < q->argc; i++) {
        const wchar_t *a = q->argv[i];
        int m = -1, f = -1;
        for (int k = 0; k < LAYOUT_COUNT; k++) if (named(a, k_layoutNames[k])) m = k;
        if (named(a, "reset")) {
            ZeroMemory(&l, sizeof l);
            l.rect[2] = l.rect[3] = 1.0f;
            changed = 1;
        } else if (m == LAYOUT_CUSTOM) {
            if (i + 4 >= q->argc) { fail(r, L"Usage: screenplus layout [fill|fit|fit-width|fit-height|stretch|original | custom <x> <y> <w> <h>]\n                         [border black|blur|mirror|edges|color [#RRGGBB]] | layout reset   (x y w h: % of the display)"); return; }
            for (int k = 0; k < 4; k++) l.rect[k] = (float)(_wtof(q->argv[++i]) / 100.0);
            if (l.rect[2] < 0.01f || l.rect[3] < 0.01f) { fail(r, L"The width and height must be at least 1%."); return; }
            l.mode = LAYOUT_CUSTOM;
            changed = 1;
        } else if (m >= 0) {
            l.mode = page ? LAYOUT_FILL : m;
            changed = 1;
        } else if (named(a, "border") && i + 1 < q->argc) {
            a = q->argv[++i];
            for (int k = 0; k < LFILL_COUNT; k++) if (named(a, k_lfillNames[k]) || (k == LFILL_COLOR && named(a, "colour"))) f = k;
            if (f < 0 || (page && f != LFILL_BLACK && f != LFILL_COLOR)) {
                fail(r, page ? L"Web wallpapers take border black or color." : L"Usage: screenplus layout [fill|fit|fit-width|fit-height|stretch|original | custom <x> <y> <w> <h>]\n                         [border black|blur|mirror|edges|color [#RRGGBB]] | layout reset   (x y w h: % of the display)");
                return;
            }
            l.fill = f;
            if (f == LFILL_COLOR && i + 1 < q->argc && q->argv[i + 1][0] == L'#') l.color = (uint32_t)wcstoul(q->argv[++i] + 1, NULL, 16) & 0xFFFFFF;
            changed = 1;
        } else {
            fail(r, L"Usage: screenplus layout [fill|fit|fit-width|fit-height|stretch|original | custom <x> <y> <w> <h>]\n                         [border black|blur|mirror|edges|color [#RRGGBB]] | layout reset   (x y w h: % of the display)");
            return;
        }
    }
    if (changed) {
        wpapi_save_layout(e->id, &l);
        customise_changed();
    }
    int px[4];
    float rc[4];
    layout_sizes(e, mon, px);
    layout_rect(&l, px[2], px[3], px[0], px[1], rc);
    say(r, L"Layout: %hs", k_layoutNames[l.mode]);
    if (l.mode == LAYOUT_CUSTOM)
        say(r, L" %.1f %.1f %.1f %.1f", l.rect[0] * 100.0, l.rect[1] * 100.0, l.rect[2] * 100.0, l.rect[3] * 100.0);
    say(r, L"\nBorder: %hs", k_lfillNames[l.fill]);
    if (l.fill == LFILL_COLOR) say(r, L" #%06X", (unsigned)l.color);
    say(r, L"\n");
    sb_printf(&r->data, "{\"layout\":\"%s\",\"border\":\"%s\",\"color\":\"#%06X\",\"page\":%s,"
                        "\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f,\"display\":%.4f,\"picture\":%.4f,"
                        "\"rect\":[%.5f,%.5f,%.5f,%.5f],\"displayW\":%d,\"displayH\":%d,\"pictureW\":%d,\"pictureH\":%d}",
              k_layoutNames[l.mode], k_lfillNames[l.fill], (unsigned)l.color & 0xFFFFFF, page ? "true" : "false",
              l.rect[0] * 100.0, l.rect[1] * 100.0, l.rect[2] * 100.0, l.rect[3] * 100.0, (double)px[0] / px[1],
              page ? (double)px[0] / px[1] : (double)px[2] / px[3], rc[0], rc[1], rc[2], rc[3], px[0], px[1], px[2], px[3]);
}

/* ------------------------------------------------------------------ wallpaper properties */

static const wchar_t *prop_type_name(CustomType t)
{
    switch (t) {
    case CP_CHECKBOX: return L"toggle";
    case CP_SLIDER:   return L"slider";
    case CP_DROPDOWN: return L"choice";
    case CP_COMBO:    return L"choice";
    case CP_FILE:     return L"file";
    case CP_COLOR:    return L"colour";
    case CP_TEXT:     return L"text";
    default:          return L"label";
    }
}

static void prop_value_text(const CustomProp *cp, wchar_t *out, size_t cap)
{
    int style;
    switch (cp->type) {
    case CP_CHECKBOX: str_copy(out, cap, json_bool(cp->value, 0) ? L"on" : L"off"); break;
    case CP_SLIDER:   str_printf(out, cap, L"%.6g", json_num(cp->value, cp->min)); break;
    case CP_DROPDOWN:
    case CP_COMBO:
    case CP_FILE: {
        int i = wpapi_choice_current(cp);
        if (i >= 0) wpapi_choice_label(cp, i, out, cap);
        else if (cp->value && cp->value->t == J_STR) json_str_w(cp->value, out, cap);
        else str_printf(out, cap, L"%.6g", json_num(cp->value, 0.0));
        break;
    }
    case CP_COLOR:    str_printf(out, cap, L"#%06X", wpapi_color_get(cp, &style)); break;
    case CP_TEXT:     json_str_w(cp->value, out, cap); break;
    default:          out[0] = 0; break;
    }
}

static void prop_range_text(const CustomProp *cp, wchar_t *out, size_t cap)
{
    out[0] = 0;
    if (cp->type == CP_SLIDER) {
        str_printf(out, cap, L"%.6g..%.6g", cp->min, cp->max);
        if (cp->step != 1.0) {
            wchar_t s[32];
            str_printf(s, SP_COUNTOF(s), L" step %.6g", cp->step);
            str_cat(out, cap, s);
        }
    } else if (cp->type == CP_FILE) {
        str_printf(out, cap, L"%d file(s) to choose from", wpapi_choice_count(cp));
    } else if (cp->type == CP_DROPDOWN || cp->type == CP_COMBO) {
        int n = wpapi_choice_count(cp);
        for (int i = 0; i < n; i++) {
            wchar_t l[96];
            wpapi_choice_label(cp, i, l, SP_COUNTOF(l));
            if (i) str_cat(out, cap, L" | ");
            str_cat(out, cap, l);
            if (wcslen(out) > 70) {
                str_printf(out + 67, cap - 67, L"... (%d choices)", n);
                break;
            }
        }
    } else if (cp->type == CP_CHECKBOX) {
        str_copy(out, cap, L"on | off");
    }
}

static CustomProp *find_prop(Reply *r, CustomProp *list, int n, const wchar_t *name)
{
    char key[96];
    WideCharToMultiByte(CP_UTF8, 0, name, -1, key, sizeof key, NULL, NULL);
    for (int i = 0; i < n; i++)
        if (!_stricmp(list[i].name, key)) return &list[i];
    int same = 0;                                       /* labels can repeat ("Scaling" twice in Rain) */
    CustomProp *byLabel = NULL;
    for (int i = 0; i < n; i++)
        if (str_ieq(list[i].label, name)) {
            same++;
            byLabel = &list[i];
        }
    if (same == 1) return byLabel;
    if (same > 1) {
        fail(r, L"%d properties are labelled \"%ls\"; use the name instead:", same, name);
        for (int i = 0; i < n; i++)
            if (str_ieq(list[i].label, name)) {
                wchar_t wkey[96];
                MultiByteToWideChar(CP_UTF8, 0, list[i].name, -1, wkey, SP_COUNTOF(wkey));
                say(r, L"  %-22ls %ls\n", wkey, prop_type_name(list[i].type));
            }
        return NULL;
    }
    int hits = 0;
    CustomProp *hit = NULL;
    for (int i = 0; i < n; i++) {
        wchar_t wkey[96];
        MultiByteToWideChar(CP_UTF8, 0, list[i].name, -1, wkey, SP_COUNTOF(wkey));
        if (list[i].type != CP_LABEL && (str_icontains(wkey, name) || str_icontains(list[i].label, name))) {
            hits++;
            hit = &list[i];
        }
    }
    if (hits == 1) return hit;
    fail(r, hits ? L"\"%ls\" matches several properties, use the exact name (screenplus props)."
                 : L"No property \"%ls\". See: screenplus props", name);
    return NULL;
}

static JVal *parse_prop_value(Reply *r, const CustomProp *cp, const wchar_t *v)
{
    switch (cp->type) {
    case CP_CHECKBOX: {
        int on;
        if (!parse_on_off(v, json_bool(cp->value, 0), &on)) {
            fail(r, L"%ls is a toggle: use on, off or toggle.", cp->label);
            return NULL;
        }
        return wpapi_bool_value(on);
    }
    case CP_SLIDER: {
        wchar_t *end = NULL;
        double d = wcstod(v, &end);
        if (!end || end == v || *end) {
            fail(r, L"%ls wants a number between %.6g and %.6g.", cp->label, cp->min, cp->max);
            return NULL;
        }
        double step = cp->step > 0 ? cp->step : 1.0;
        d = SP_CLAMP(cp->min + floor((d - cp->min) / step + 0.5) * step, cp->min, cp->max);
        return wpapi_num_value(d, step);
    }
    case CP_DROPDOWN:
    case CP_COMBO:
    case CP_FILE: {
        int n = wpapi_choice_count(cp), hits = 0, pick = -1;
        wchar_t l[160];
        for (int i = 0; i < n && pick < 0; i++) {
            wpapi_choice_label(cp, i, l, SP_COUNTOF(l));
            if (str_ieq(l, v)) pick = i;
        }
        if (pick < 0 && cp->type == CP_DROPDOWN) {      /* Lively dropdowns also take the item number */
            wchar_t *end = NULL;
            long i = wcstol(v, &end, 10);
            if (end && end != v && !*end && i >= 0 && i < n) pick = (int)i;
        }
        for (int i = 0; i < n && pick < 0; i++) {
            wpapi_choice_label(cp, i, l, SP_COUNTOF(l));
            if (str_icontains(l, v)) {
                hits++;
                if (hits == 1) pick = i;
            }
        }
        if (pick < 0 || hits > 1) {
            wchar_t all[512];
            prop_range_text(cp, all, SP_COUNTOF(all));
            if (hits > 1) fail(r, L"\"%ls\" matches several choices of %ls. Choices: %ls", v, cp->label, all);
            else fail(r, L"%ls has no choice \"%ls\". Choices: %ls", cp->label, v, all);
            return NULL;
        }
        return wpapi_choice_value(cp, pick);
    }
    case CP_COLOR: {
        uint32_t rgb;
        int style;
        if (!wpapi_parse_rgb(v, &rgb)) {
            fail(r, L"%ls wants a colour like #3366FF.", cp->label);
            return NULL;
        }
        wpapi_color_get(cp, &style);
        return wpapi_color_value(rgb, style);
    }
    case CP_TEXT:
        return wpapi_str_value(v);
    default:
        fail(r, L"%ls is a label, not a setting.", cp->label);
        return NULL;
    }
}

static void props_print(Reply *r, const WallpaperEntry *e, CustomProp *list, int n)
{
    if (!n) say(r, L"\"%ls\" has no settings of its own.\n", e->name);
    else say(r, L"Properties of \"%ls\" (%ls)\n", e->name, format_key(e->format));
    sb_puts(&r->data, "{\"wallpaper\":");
    j_wallpaper(&r->data, e);
    sb_puts(&r->data, ",\"properties\":[");
    int out = 0;
    for (int i = 0; i < n; i++) {
        CustomProp *cp = &list[i];
        wchar_t key[96], val[256], range[512];
        MultiByteToWideChar(CP_UTF8, 0, cp->name, -1, key, SP_COUNTOF(key));
        if (cp->type == CP_LABEL) {
            say(r, L"  -- %ls\n", cp->label);
            continue;
        }
        prop_value_text(cp, val, SP_COUNTOF(val));
        prop_range_text(cp, range, SP_COUNTOF(range));
        wchar_t shown[32];                              /* long file names: keep the table aligned */
        str_copy(shown, SP_COUNTOF(shown), val);
        if (wcslen(val) > 24) str_copy(shown + 21, SP_COUNTOF(shown) - 21, L"...");
        say(r, L"  %-22ls %-20.20ls %-7ls %-24ls %ls%ls\n", key, cp->label, prop_type_name(cp->type), shown, range,
            cp->overridden ? L"  (changed)" : L"");
        if (out++) sb_puts(&r->data, ",");
        sb_puts(&r->data, "{\"name\":");
        json_write_string(&r->data, cp->name);
        sb_puts(&r->data, ",\"label\":");
        jstr(&r->data, cp->label);
        sb_puts(&r->data, ",\"type\":");
        jstr(&r->data, prop_type_name(cp->type));
        sb_puts(&r->data, ",\"value\":");
        json_write(&r->data, cp->value);
        sb_puts(&r->data, ",\"display\":");
        jstr(&r->data, val);
        if (cp->type == CP_SLIDER) sb_printf(&r->data, ",\"min\":%.10g,\"max\":%.10g,\"step\":%.10g", cp->min, cp->max, cp->step);
        if (wpapi_choice_count(cp)) {
            sb_puts(&r->data, ",\"choices\":[");
            for (int c = 0; c < wpapi_choice_count(cp); c++) {
                wchar_t l[160];
                wpapi_choice_label(cp, c, l, SP_COUNTOF(l));
                if (c) sb_puts(&r->data, ",");
                jstr(&r->data, l);
            }
            sb_puts(&r->data, "]");
        }
        sb_printf(&r->data, ",\"changed\":%s}", cp->overridden ? "true" : "false");
    }
    sb_puts(&r->data, "]}");
}

static void cmd_props(Reply *r, const Req *q)
{
    const MonitorInfo *mon;
    WallpaperEntry *e = target_wallpaper(r, q, &mon);
    if (!e) return;
    if (!e->format) {
        fail(r, L"\"%ls\" is a plain %ls file: it has no settings of its own. Its look can still be changed:"
                L" screenplus look", e->name, type_key(e->type));
        return;
    }
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    if (str_ieq(sub, L"reset")) {
        wpapi_clear_properties(e->id);
        customise_changed();
        say(r, L"Properties restored to the wallpaper's defaults.\n\n");
    } else if (str_ieq(sub, L"set")) {
        if (q->argc < 4) {
            fail(r, L"Usage: screenplus props set <name> <value>   (see: screenplus props)");
            return;
        }
        int n = 0;
        CustomProp *list = wpapi_props_list(e, &n);
        CustomProp *cp = find_prop(r, list, n, q->argv[2]);
        wchar_t value[SP_MAX_PATH];
        join_args(q, 3, value, SP_COUNTOF(value));
        JVal *v = cp ? parse_prop_value(r, cp, value) : NULL;
        if (v) {
            if (wpapi_save_override(e, cp->name, v)) {
                customise_changed();
                json_free(cp->value);
                cp->value = v;
                v = NULL;
                take_note_prop(e, cp);
                wchar_t key[96], shown[256];
                MultiByteToWideChar(CP_UTF8, 0, cp->name, -1, key, SP_COUNTOF(key));
                prop_value_text(cp, shown, SP_COUNTOF(shown));
                say(r, L"%ls (%ls) = %ls\n", key, cp->label, shown);
                sb_puts(&r->data, "{\"name\":");
                json_write_string(&r->data, cp->name);
                sb_puts(&r->data, ",\"value\":");
                json_write(&r->data, cp->value);
                sb_puts(&r->data, "}");
            } else {
                fail(r, L"Could not save the value (is %%LOCALAPPDATA%%\\ScreenPlus writable?).");
            }
            json_free(v);
        }
        wpapi_props_free(list, n);
        return;
    } else if (sub[0] && !str_ieq(sub, L"show") && !str_ieq(sub, L"get")) {
        fail(r, L"Usage: screenplus props [set <name> <value> | reset] [--display N]");
        return;
    }
    int n = 0;
    CustomProp *list = wpapi_props_list(e, &n);
    props_print(r, e, list, n);
    wpapi_props_free(list, n);
}

/* ------------------------------------------------------------------ settings */

/* Enumerations: the value is the index of its name. */
static const wchar_t *const k_themeNames[] = { L"system", L"light", L"dark", NULL };
static const wchar_t *const k_motionNames[] = { L"full", L"reduced", L"off", NULL };
static const wchar_t *const k_modeNames[] = { L"independent", L"duplicate", L"span", NULL };
static const wchar_t *const k_scrDisplayNames[] = { L"all", L"span", L"primary", NULL };
static const wchar_t *const k_fpsNames[] = { L"off", L"30", L"60", NULL };   /* stored as 0, 30, 60 */
static const wchar_t *const k_sortKeyNames[] = { L"custom", L"name", L"added", L"type", L"size", NULL };   /* LIBSORT_* */
enum { SK_BOOL, SK_THEME, SK_MODE, SK_SCRDISP, SK_FPS, SK_NUM, SK_SORT, SK_HEX, SK_MOTION, SK_LANG };
static const wchar_t *const *const k_enumNames[] = { NULL, k_themeNames, k_modeNames, k_scrDisplayNames, k_fpsNames, NULL,
                                                     k_sortKeyNames, NULL, k_motionNames, NULL };
#ifdef _WIN32
#define SP_LAUNCH_DESC L"Keep the window closed when it starts with Windows"
#else
#define SP_LAUNCH_DESC L"Keep the window closed when it starts at sign-in"
#endif
static const struct { const wchar_t *key; size_t off; int kind; const wchar_t *desc; } k_settings[] = {
#ifdef _WIN32
    { L"start_with_windows",  offsetof(Settings, startWithWindows),  SK_BOOL,  L"Start Screen+ when you sign in" },
#else
    { L"start_with_linux",    offsetof(Settings, startWithWindows),  SK_BOOL,  L"Start Screen+ when you sign in" },
#endif
    { L"launch_to_tray",      offsetof(Settings, launchToTray),      SK_BOOL,  SP_LAUNCH_DESC },
    { L"still_wallpaper",     offsetof(Settings, stillWallpaper),    SK_BOOL,  L"Show a still of the wallpaper while Screen+ starts" },
    { L"pause_on_fullscreen", offsetof(Settings, pauseOnFullscreen), SK_BOOL,  L"Pause the display a fullscreen app or game is on" },
    { L"pause_when_covered",  offsetof(Settings, pauseWhenCovered),  SK_BOOL,  L"Stop rendering while windows cover the desktop" },
    { L"suspend_on_lock",     offsetof(Settings, suspendOnLock),     SK_BOOL,  L"Suspend while the PC is locked" },
    { L"pause_on_battery",    offsetof(Settings, pauseOnBattery),    SK_BOOL,  L"Pause on battery or energy saver" },
    { L"audio",               offsetof(Settings, audio),             SK_BOOL,  L"Play wallpaper sound" },
    { L"volume",              offsetof(Settings, volume),            SK_NUM,   L"Wallpaper sound volume, 0-100" },
    { L"slideshow",           offsetof(Settings, slideshow),         SK_BOOL,  L"Change the wallpaper by itself (screenplus slideshow)" },
    { L"slideshow_minutes",   offsetof(Settings, slideshowMin),      SK_NUM,   L"Minutes between slideshow changes, 1-1440" },
    { L"shuffle",             offsetof(Settings, shuffle),           SK_BOOL,  L"Slideshow and next pick at random" },
    { L"schedule",            offsetof(Settings, schedule),          SK_BOOL,  L"Day and night wallpapers (screenplus schedule)" },
    { L"day_start",           offsetof(Settings, dayStart),          SK_NUM,   L"Hour the day wallpaper starts, 0-23" },
    { L"night_start",         offsetof(Settings, nightStart),        SK_NUM,   L"Hour the night wallpaper starts, 0-23" },
    { L"auto_recover",        offsetof(Settings, autoRecover),       SK_BOOL,  L"Restart failed renderers automatically" },
    { L"paused",              offsetof(Settings, paused),            SK_BOOL,  L"Wallpapers paused" },
    { L"bare_ui",             offsetof(Settings, bareUi),            SK_BOOL,  L"Open the Bare window (beta) instead of the classic one" },
    { L"ui_sounds",           offsetof(Settings, uiSounds),          SK_BOOL,  L"Sounds for presses in the Bare window" },
    { L"html_mouse",          offsetof(Settings, htmlMouse),         SK_BOOL,  L"Mouse input for web wallpapers" },
    { L"html_audio",          offsetof(Settings, htmlAudio),         SK_BOOL,  L"System audio spectrum for web wallpapers" },
    { L"web_fps",             offsetof(Settings, webFps),            SK_FPS,   L"Frame-rate limit for web wallpapers: 30, 60 or off" },
    { L"lively_auto_import",  offsetof(Settings, livelyImport),      SK_BOOL,  L"Add new Lively Wallpaper packages at launch" },
    { L"url_import",          offsetof(Settings, urlImport),         SK_BOOL,  L"Import wallpapers from web links (link button)" },
    { L"adult_filter",        offsetof(Settings, adultFilter),       SK_BOOL,  L"Hide adult wallpapers in the Store (judged from their pictures)" },
    { L"interactive_images",  offsetof(Settings, depthAll),          SK_BOOL,  L"Make image wallpapers follow the mouse (depth)" },
    { L"language",            offsetof(Settings, language),          SK_LANG,  L"Window language: system, en or a code from the list in Settings" },
    { L"theme",               offsetof(Settings, theme),             SK_THEME, L"Window theme: system, light or dark" },
    { L"ui_motion",           offsetof(Settings, uiMotion),          SK_MOTION, L"Window animations: full, reduced or off" },
    { L"ui_pour",             offsetof(Settings, uiPour),            SK_BOOL,  L"Bare window: the selection pours through a pipe instead of gliding" },
    { L"accent_color",        offsetof(Settings, accentColor),       SK_HEX,   L"UI accent colour as #RRGGBB" },
    { L"library_sort",        offsetof(Settings, librarySort),       SK_SORT,  L"Library order: custom, name, added, type or size" },
    { L"display_mode",        offsetof(Settings, displayMode),       SK_MODE,  L"Displays: independent, duplicate or span" },
    { L"screensaver_audio",   offsetof(Settings, scrAudio),          SK_BOOL,  L"Screensaver sound" },
    { L"screensaver_displays", offsetof(Settings, scrDisplays),      SK_SCRDISP, L"Screensaver on all displays, span or primary" },
    { L"screensaver_exit_on_mouse", offsetof(Settings, scrExitOnMouse), SK_BOOL, L"A mouse move ends the screensaver" },
    { L"auto_update",         offsetof(Settings, autoUpdate),        SK_BOOL,  L"Install new Screen+ releases automatically (GitHub, else GitLab)" },
    { L"auto_update_samples", offsetof(Settings, autoUpdateSamples), SK_BOOL,  L"Update the downloaded sample wallpapers when they change" },
};

static const wchar_t *setting_text(int kind, int v)
{
    if (kind == SK_LANG) return g_app.cfg.s.language[0] ? g_app.cfg.s.language : L"system";
    if (kind == SK_HEX) {
        static wchar_t hex[16];
        str_printf(hex, SP_COUNTOF(hex), L"#%06X", (unsigned)v & 0xFFFFFF);
        return hex;
    }
    const wchar_t *const *names = k_enumNames[kind];
    if (kind == SK_NUM) {
        static wchar_t num[4][16];                       /* a few in flight in one reply */
        static int slot;
        wchar_t *b = num[slot++ & 3];
        str_printf(b, 16, L"%d", v);
        return b;
    }
    if (!names) return v ? L"on" : L"off";
    if (kind == SK_FPS) v = v == 30 ? 1 : v == 60 ? 2 : 0;
    for (int i = 0; names[i]; i++) if (i == v) return names[i];
    return names[0];
}

#ifdef _WIN32
/* A Store copy has no self-update, sample downloads or screensaver: the Store updates it and its samples, and its
 * package can't register a screensaver. */
static int setting_listed(const wchar_t *key)
{
    static const wchar_t *const store[] = {
        L"auto_update", L"auto_update_samples", L"screensaver_audio", L"screensaver_displays", L"screensaver_exit_on_mouse",
    };
    if (!paths_packaged()) return 1;
    for (size_t i = 0; i < SP_COUNTOF(store); i++) if (str_ieq(key, store[i])) return 0;
    return 1;
}
#else
/* These mean nothing on Linux: Plasma starts the wallpaper by itself, Lively is Windows-only, there's no screensaver. */
static int setting_listed(const wchar_t *key)
{
    static const wchar_t *const hidden[] = {
        L"still_wallpaper", L"lively_auto_import", L"screensaver_audio", L"screensaver_displays", L"screensaver_exit_on_mouse",
    };
    for (size_t i = 0; i < SP_COUNTOF(hidden); i++) if (str_ieq(key, hidden[i])) return 0;
    return 1;
}
#endif

static void settings_print(Reply *r)
{
    Settings *s = &g_app.cfg.s;
    int first = 1;
    sb_puts(&r->data, "{");
    for (size_t i = 0; i < SP_COUNTOF(k_settings); i++) {
        if (!setting_listed(k_settings[i].key)) continue;
        int v = *(int *)((char *)s + k_settings[i].off);
        const wchar_t *shown = setting_text(k_settings[i].kind, v);
        say(r, L"  %-26ls %-11ls %ls\n", k_settings[i].key, shown, k_settings[i].desc);
        if (!first) sb_puts(&r->data, ",");
        first = 0;
        jstr(&r->data, k_settings[i].key);
        sb_puts(&r->data, ":");
        if (k_settings[i].kind == SK_NUM) sb_printf(&r->data, "%d", v);
        else if (k_settings[i].kind != SK_BOOL) jstr(&r->data, shown);
        else sb_puts(&r->data, v ? "true" : "false");
    }
    /* for the Bare window's Slideshow card: the source ("" all, "*" favourites, else a collection) and the day and
     * night picks (ids); set through `slideshow from` and `schedule day|night` */
    sb_puts(&r->data, ",\"slideshow_from\":");
    jstr(&r->data, s->slideshowFrom);
    sb_puts(&r->data, ",\"day_wallpaper\":");
    jstr(&r->data, s->dayWallpaper);
    sb_puts(&r->data, ",\"night_wallpaper\":");
    jstr(&r->data, s->nightWallpaper);
    sb_puts(&r->data, "}");
}

/* update: check now and install a newer release; update check: only report it; update status.
 * update closed: the Bare window says it is closing (not in the help: a downloaded update was waiting for it). */
static void cmd_update(Reply *r, const Req *q)
{
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    if (!sub[0] || str_ieq(sub, L"check")) update_check(!sub[0]);
    else if (str_ieq(sub, L"closed")) update_on_ui_closed(TRUE);
    else if (!str_ieq(sub, L"status")) {
        fail(r, L"Usage: screenplus update [check | status]");
        return;
    }
    UpdateState st;
    update_get(&st);
    if (str_istarts(st.text, L"Screen+ ")) say(r, L"%ls\n", st.text);
    else say(r, L"Screen+ %ls: %ls\n", SP_VERSION_W, st.text);
    sb_printf(&r->data, "{\"version\":");
    jstr(&r->data, SP_VERSION_W);
    sb_printf(&r->data, ",\"busy\":%s,\"autoUpdate\":%s,\"installed\":%s,\"text\":", st.busy ? "true" : "false",
              g_app.cfg.s.autoUpdate ? "true" : "false", st.supported ? "true" : "false");
    jstr(&r->data, st.text);
    sb_puts(&r->data, "}");
}

/* samples check: which downloaded samples changed; samples update: update them; samples status (samples_update.c).
 * `samples install` runs in ScreenPlus.com itself. */
static void cmd_samples(Reply *r, const Req *q)
{
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    if (str_ieq(sub, L"check") || str_ieq(sub, L"update")) samples_check(str_ieq(sub, L"update"));
    else if (!str_ieq(sub, L"status")) {
        fail(r, L"Usage: screenplus samples [check | update | status | install]");
        return;
    }
    SamplesState st;
    samples_get(&st);
    say(r, L"Sample wallpapers: %ls\n", st.text);
    sb_printf(&r->data, "{\"busy\":%s,\"pending\":%s,\"autoUpdate\":%s,\"text\":", st.busy ? "true" : "false",
              st.pending ? "true" : "false", g_app.cfg.s.autoUpdateSamples ? "true" : "false");
    jstr(&r->data, st.text);
    sb_puts(&r->data, "}");
}

/* games download [zip]: the Games playlist from the latest release (or a games zip on disk); games status (games.c). */
static void cmd_games(Reply *r, const Req *q)
{
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"status";
    if (str_ieq(sub, L"download") || str_ieq(sub, L"update")) {
        wchar_t zip[SP_MAX_PATH] = L"";
        if (q->argc > 2) str_copy(zip, SP_COUNTOF(zip), q->argv[2]);   /* a full path: the app has its own folder */
        if (!games_download(zip, FALSE)) {
            fail(r, L"The games are already downloading.");
            return;
        }
    } else if (!str_ieq(sub, L"status")) {
        fail(r, L"Usage: screenplus games [download [games.zip] | status]");
        return;
    }
    GamesState st;
    games_get(&st);
    int n = games_count();
    if (st.busy) say(r, L"Games: %ls\n", st.text);
    else say(r, L"Games: %d in the library%ls%ls\n", n, st.text[0] ? L" · " : L"", st.text);
    sb_printf(&r->data, "{\"busy\":%s,\"count\":%d,\"text\":", st.busy ? "true" : "false", n);
    jstr(&r->data, st.text);
    sb_puts(&r->data, "}");
}

static void setting_reply(Reply *r, size_t i, int v)
{
    say(r, L"%ls = %ls\n", k_settings[i].key, setting_text(k_settings[i].kind, v));
    sb_puts(&r->data, "{");
    jstr(&r->data, k_settings[i].key);
    sb_puts(&r->data, ":");
    if (k_settings[i].kind == SK_NUM) sb_printf(&r->data, "%d", v);
    else if (k_settings[i].kind != SK_BOOL) jstr(&r->data, setting_text(k_settings[i].kind, v));
    else sb_puts(&r->data, v ? "true" : "false");
    sb_puts(&r->data, "}");
}

static void cmd_mode(Reply *r, const Req *q)
{
    if (q->argc > 1) {
        int mode = -1;
        for (int i = 0; k_modeNames[i]; i++) if (str_ieq(q->argv[1], k_modeNames[i])) mode = i;
        if (mode < 0) {
            fail(r, L"Usage: screenplus mode [independent|duplicate|span]");
            return;
        }
        app_set_display_mode(mode);
        ui_on_config_changed();
    }
    const wchar_t *now = setting_text(SK_MODE, g_app.cfg.s.displayMode);
    say(r, L"Displays: %ls\n", now);
    sb_puts(&r->data, "{\"mode\":");
    jstr(&r->data, now);
    sb_puts(&r->data, "}");
}

static void cmd_settings(Reply *r, const Req *q)
{
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    if (!sub[0] || str_ieq(sub, L"show") || (str_ieq(sub, L"get") && q->argc < 3)) {
        settings_print(r);
        return;
    }
    int get = str_ieq(sub, L"get");
    if (!get && (!str_ieq(sub, L"set") || q->argc < 4)) {
        fail(r, L"Usage: screenplus settings [get <key> | set <key> <value>]   (see: screenplus settings)");
        return;
    }
    wchar_t key[48];
    str_copy(key, SP_COUNTOF(key), q->argv[2]);
    for (wchar_t *c = key; *c; c++) if (*c == L'-') *c = L'_';
    Settings *s = &g_app.cfg.s;
    if (get) {
        for (size_t i = 0; i < SP_COUNTOF(k_settings); i++) {
            if (!str_ieq(key, k_settings[i].key)) continue;
            setting_reply(r, i, *(int *)((char *)s + k_settings[i].off));
            return;
        }
        fail(r, L"Unknown setting \"%ls\". See: screenplus settings", q->argv[2]);
        return;
    }
    for (size_t i = 0; i < SP_COUNTOF(k_settings); i++) {
        if (!str_ieq(key, k_settings[i].key)) continue;
        int *field = (int *)((char *)s + k_settings[i].off);
        const wchar_t *v = q->argv[3];
        const wchar_t *const *names = k_enumNames[k_settings[i].kind];
        if (k_settings[i].kind == SK_HEX) {
            const wchar_t *p = v[0] == L'#' ? v + 1 : v;
            if (wcslen(p) != 6) { fail(r, L"%ls must be #RRGGBB.", k_settings[i].key); return; }
            unsigned long rgb = 0;
            for (int k = 0; k < 6; k++) {
                wchar_t c = p[k];
                unsigned digit = c >= L'0' && c <= L'9' ? (unsigned)(c - L'0')
                                  : c >= L'a' && c <= L'f' ? (unsigned)(c - L'a' + 10)
                                  : c >= L'A' && c <= L'F' ? (unsigned)(c - L'A' + 10) : 16;
                if (digit > 15) { fail(r, L"%ls must be #RRGGBB.", k_settings[i].key); return; }
                rgb = (rgb << 4) | digit;
            }
            *field = (int)rgb;
            app_save_config();
            ui_on_config_changed();
            setting_reply(r, i, *field);
            return;
        }
        if (k_settings[i].kind == SK_LANG) {
            int ok = str_ieq(v, L"system") || str_ieq(v, L"en");
            for (int k = 0; !ok && k < i18n_count(); k++) ok = str_ieq(v, i18n_code(k));
            if (!ok) {
                wchar_t all[200] = L"system, en";
                for (int k = 0; k < i18n_count(); k++) { str_cat(all, SP_COUNTOF(all), L", "); str_cat(all, SP_COUNTOF(all), i18n_code(k)); }
                fail(r, L"%ls is one of: %ls.", k_settings[i].key, all);
                return;
            }
            str_copy(s->language, SP_COUNTOF(s->language), str_ieq(v, L"system") ? L"" : v);
            i18n_set(s->language);
            app_save_config();
            ui_on_config_changed();
            setting_reply(r, i, 0);
            return;
        }
        if (k_settings[i].kind == SK_NUM) {
            int lo = 0, hi = 100, n;
            if (field == &s->slideshowMin) { lo = 1; hi = 1440; }
            else if (field == &s->dayStart || field == &s->nightStart) hi = 23;
            if (!parse_int(v, lo, hi, &n)) {
                fail(r, L"%ls is %d to %d.", k_settings[i].key, lo, hi);
                return;
            }
            *field = n;
            app_save_config();
            if (field != &s->volume) rotate_changed();
        } else if (names) {
            int idx = -1;
            for (int k = 0; names[k]; k++) if (str_ieq(v, names[k])) idx = k;
            if (idx < 0) {
                wchar_t all[120] = L"";
                for (int k = 0; names[k]; k++) {
                    if (k) str_cat(all, SP_COUNTOF(all), names[k + 1] ? L", " : L" or ");
                    str_cat(all, SP_COUNTOF(all), names[k]);
                }
                fail(r, L"%ls is %ls.", k_settings[i].key, all);
                return;
            }
            if (field == (int *)&s->displayMode) app_set_display_mode(idx);
            else {
                *field = k_settings[i].kind == SK_FPS ? (idx == 1 ? 30 : idx == 2 ? 60 : 0) : idx;
                app_save_config();
            }
        } else {
            int on;
            if (!parse_on_off(v, *field, &on)) {
                fail(r, L"%ls is on or off (or toggle).", k_settings[i].key);
                return;
            }
            if (field == &s->startWithWindows) {
                if (!startup_set_enabled(on)) {
                    fail(r, L"Could not update the Windows startup entry.");
                    return;
                }
                *field = on;
                app_save_config();
            } else if (field == &s->audio) {
                app_set_audio(on);
            } else if (field == &s->paused) {
                app_set_paused(on);
            } else {
                int was = *field;
                *field = on;
                app_save_config();
                if (field == &s->bareUi && on != was) {   /* switched: open that window (the other closes itself) */
                    if (on) app_open_bare_ui();
                    else app_show_classic_ui();
                }
                if (field == &s->depthAll) depth_auto_all(TRUE);     /* switching it on is the go-ahead to download */
                if (field == &s->autoUpdate) update_schedule(TRUE);
                if (field == &s->autoUpdateSamples) samples_schedule(TRUE);
                if (field == &s->slideshow || field == &s->schedule) rotate_changed();
            }
        }
        ui_on_config_changed();
        setting_reply(r, i, *field);
        return;
    }
    fail(r, L"Unknown setting \"%ls\". See: screenplus settings", q->argv[2]);
}

#ifdef _WIN32
/* screensaver [status | on | off | preview | timeout <minutes> | lock on|off]: the Bare window's Screensaver card.
 * ScreenPlus.com does these itself (they work without the app); the window has only this socket. */
static void cmd_screensaver(Reply *r, const Req *q)
{
    const wchar_t *sub = q->argc > 1 ? q->argv[1] : L"";
    wchar_t e[256] = L"";
    int v;
    if (str_ieq(sub, L"on") || str_ieq(sub, L"off")) {
        if (paths_packaged()) {
            fail(r, L"The Store copy can't be the Windows screensaver.");
            return;
        }
        if (!scr_enable(str_ieq(sub, L"on"), e, SP_COUNTOF(e))) {
            fail(r, L"%ls", e);
            return;
        }
    } else if (str_ieq(sub, L"timeout") && q->argc > 2 && parse_int(q->argv[2], 1, 1440, &v)) {
        if (!scr_set_timeout(v * 60)) {
            fail(r, L"Could not change the screensaver timeout.");
            return;
        }
    } else if (str_ieq(sub, L"lock") && q->argc > 2 && (str_ieq(q->argv[2], L"on") || str_ieq(q->argv[2], L"off"))) {
        scr_set_secure(str_ieq(q->argv[2], L"on"));
    } else if (str_ieq(sub, L"preview")) {
        if (!scr_launch(L"/s")) {
            fail(r, L"Could not start the screensaver.");
            return;
        }
    } else if (sub[0] && !str_ieq(sub, L"status")) {
        fail(r, L"Usage: screenplus screensaver [status | on | off | preview | timeout <minutes> | lock on|off | use <wallpaper>]");
        return;
    }
    ScrState st;
    scr_query(&st);
    int on = st.ours && st.active;
    const WallpaperEntry *w = g_app.cfg.screensaver[0] ? config_find(&g_app.cfg, g_app.cfg.screensaver) : NULL;
    say(r, L"Screen+ screensaver: %ls, after %d min.\n", on ? L"on" : L"off", st.timeoutSec / 60);
    sb_printf(&r->data, "{\"on\":%s,\"other\":%s,\"minutes\":%d,\"lock\":%s,\"policy\":%s,\"store\":%s,\"use\":",
              on ? "true" : "false", st.active && !st.ours ? "true" : "false", st.timeoutSec / 60,
              st.secure ? "true" : "false", st.policy ? "true" : "false", paths_packaged() ? "true" : "false");
    jstr(&r->data, w ? w->id : L"");
    sb_puts(&r->data, "}");
}
#endif

static void rules_json(StrBuf *b, const wchar_t *list)
{
    wchar_t it[MAX_PATH];
    sb_puts(b, "[");
    for (int i = 0; config_rule_at(list, i, it, SP_COUNTOF(it)); i++) {
        if (i) sb_puts(b, ",");
        jstr(b, it);
    }
    sb_puts(b, "]");
}

/* rules: list; rules pause|mute add|remove <app.exe> (mute also takes "*": any app). */
static void cmd_rules(Reply *r, const Req *q)
{
    Settings *s = &g_app.cfg.s;
    if (q->argc >= 4) {
        const wchar_t *which = q->argv[1], *op = q->argv[2], *app = q->argv[3];
        int pause = str_ieq(which, L"pause"), mute = str_ieq(which, L"mute");
        int add = str_ieq(op, L"add"), del = str_ieq(op, L"remove") || str_ieq(op, L"rm");
        if ((pause || mute) && (add || del) && !(pause && wcscmp(app, L"*") == 0)) {
            wchar_t *list = pause ? s->pauseApps : s->muteApps;
            BOOL ok = add ? config_rule_add(list, SP_RULES_LEN, app) : config_rule_remove(list, app);
            if (!ok) {
                fail(r, add ? L"%ls is already there, or the list is full." : L"%ls isn't in the list.", app);
                return;
            }
            app_save_config();
            ui_on_config_changed();
        } else {
            fail(r, L"Usage: screenplus rules [pause|mute add|remove <app.exe>]   (mute also takes *: any app)");
            return;
        }
    } else if (q->argc > 1) {
        fail(r, L"Usage: screenplus rules [pause|mute add|remove <app.exe>]   (mute also takes *: any app)");
        return;
    }
    say(r, L"Pause while in front:       %ls\n", s->pauseApps[0] ? s->pauseApps : L"(none)");
    say(r, L"Mute while using the mic:   %ls\n", s->muteApps[0] ? s->muteApps : L"(none)");
    sb_puts(&r->data, "{\"pause\":");
    rules_json(&r->data, s->pauseApps);
    sb_puts(&r->data, ",\"mute\":");
    rules_json(&r->data, s->muteApps);
    sb_puts(&r->data, "}");
}

/* ------------------------------------------------------------------ dispatch */

static void run(Reply *r, const Req *q)
{
    const wchar_t *c = q->argc ? q->argv[0] : L"";
    if (str_ieq(c, L"ping")) {
        say(r, L"Screen+ %ls is running (pid %lu).\n", SP_VERSION_W, GetCurrentProcessId());
        sb_printf(&r->data, "{\"pid\":%lu}", GetCurrentProcessId());
    } else if (str_ieq(c, L"status")) {
        cmd_status(r);
    } else if (str_ieq(c, L"rules")) {
        cmd_rules(r, q);
    } else if (str_ieq(c, L"list") || str_ieq(c, L"ls")) {
        cmd_list(r, q);
    } else if ((str_ieq(c, L"displays") || str_ieq(c, L"monitors")) && q->argc > 1 && str_ieq(q->argv[1], L"identify")) {
        identify_all();
        say(r, L"Showing each display's number.\n");
    } else if (str_ieq(c, L"displays") || str_ieq(c, L"monitors")) {
        cmd_displays(r);
    } else if (str_ieq(c, L"apply") || str_ieq(c, L"set")) {
        cmd_apply(r, q);
    } else if (str_ieq(c, L"import") || str_ieq(c, L"add")) {
        cmd_import(r, q);
    } else if (str_ieq(c, L"inspect")) {
        cmd_inspect(r, q);
    } else if (str_ieq(c, L"export")) {
        cmd_export(r, q);
    } else if (str_ieq(c, L"remove") || str_ieq(c, L"rm")) {
        cmd_remove(r, q);
    } else if (str_ieq(c, L"move")) {
        cmd_move(r, q);
    } else if (str_ieq(c, L"next")) {
        cmd_next(r);
    } else if (str_ieq(c, L"favourite") || str_ieq(c, L"favorite") || str_ieq(c, L"fav")) {
        cmd_favourite(r, q);
    } else if (str_ieq(c, L"rename")) {
        cmd_rename(r, q);
    } else if (str_ieq(c, L"preview")) {
        cmd_preview(r, q);
    } else if (str_ieq(c, L"collection") || str_ieq(c, L"collections")) {
        cmd_collection(r, q);
    } else if (str_ieq(c, L"volume") || str_ieq(c, L"vol")) {
        cmd_volume(r, q);
    } else if (str_ieq(c, L"slideshow")) {
        cmd_slideshow(r, q);
    } else if (str_ieq(c, L"schedule")) {
        cmd_schedule(r, q);
    } else if (str_ieq(c, L"slides")) {
        cmd_slides(r, q);
    } else if (str_ieq(c, L"pause") || str_ieq(c, L"resume") || str_ieq(c, L"toggle")) {
        int on = str_ieq(c, L"pause") ? 1 : str_ieq(c, L"resume") ? 0 : !g_app.cfg.s.paused;
        app_set_paused(on);
        say(r, on ? L"Wallpapers paused.\n" : L"Wallpapers playing.\n");
        sb_printf(&r->data, "{\"paused\":%s}", on ? "true" : "false");
    } else if (str_ieq(c, L"audio") || str_ieq(c, L"sound")) {
        int on = g_app.cfg.s.audio;
        if (q->argc > 1 && !parse_on_off(q->argv[1], on, &on)) {
            fail(r, L"Usage: screenplus audio [on | off | toggle]");
            return;
        }
        if (q->argc > 1) app_set_audio(on);
        say(r, L"Wallpaper sound is %ls.\n", on ? L"on" : L"off");
        sb_printf(&r->data, "{\"audio\":%s}", on ? "true" : "false");
    } else if (str_ieq(c, L"restart")) {
        app_restart_renderer();
        say(r, L"Renderer restarted.\n");
    } else if (str_ieq(c, L"show")) {
        app_show_ui();
        say(r, L"Window opened.\n");
    } else if (str_ieq(c, L"ui") && q->argc == 2 && str_ieq(q->argv[1], L"classic")) {
        app_show_classic_ui();
        say(r, L"Classic window opened.\n");
#ifdef _WIN32
    } else if (str_ieq(c, L"screensaver") && !(q->argc > 2 && str_ieq(q->argv[1], L"use"))) {
        cmd_screensaver(r, q);
#endif
    } else if (str_ieq(c, L"screensaver") && q->argc > 2 && str_ieq(q->argv[1], L"use")) {
        WallpaperEntry *e = NULL;
        if (!str_ieq(q->argv[2], L"desktop") && !(e = find_wallpaper(r, q->argv[2]))) return;
        app_set_screensaver(e ? e->id : L"");
        say(r, L"Screensaver wallpaper: %ls\n", e ? e->name : L"the desktop's");
    } else if (str_ieq(c, L"hide")) {
        ui_destroy();
        update_on_ui_closed(FALSE);     /* as the window's close: a downloaded update was waiting for it */
#ifdef _WIN32
        say(r, L"Window closed (Screen+ keeps running in the notification area).\n");
#else
        say(r, L"Window closed (Screen+ keeps running in the background).\n");
#endif
    } else if (str_ieq(c, L"stop") || str_ieq(c, L"quit-app")) {
        say(r, L"Screen+ is closing.\n");
        r->exitAfter = 1;
    } else if (str_ieq(c, L"mode")) {
        cmd_mode(r, q);
    } else if (str_ieq(c, L"sharp")) {
        cmd_sharp(r, q);
    } else if (str_ieq(c, L"store")) {
        cmd_store(r, q);
    } else if (str_ieq(c, L"look") || str_ieq(c, L"grade")) {
        cmd_look(r, q);
    } else if (str_ieq(c, L"record") || str_ieq(c, L"rec")) {
        cmd_record(r, q);
    } else if (str_ieq(c, L"cool") || str_ieq(c, L"cooler")) {
        cmd_cool(r, q);
    } else if (str_ieq(c, L"upscale")) {
        cmd_upscale(r, q);
    } else if (str_ieq(c, L"layout")) {
        cmd_layout(r, q);
    } else if (str_ieq(c, L"props") || str_ieq(c, L"prop") || str_ieq(c, L"properties")) {
        cmd_props(r, q);
    } else if (str_ieq(c, L"settings") || str_ieq(c, L"setting") || str_ieq(c, L"config")) {
        cmd_settings(r, q);
    } else if (str_ieq(c, L"update")) {
        cmd_update(r, q);
    } else if (str_ieq(c, L"samples")) {
        cmd_samples(r, q);
    } else if (str_ieq(c, L"games")) {
        cmd_games(r, q);
    } else {
        fail(r, L"Unknown command \"%ls\". See: screenplus help", c);
    }
}

/* One request in, its reply JSON in *out (sb_free it). Returns 1 when the app should quit afterwards. */
int cli_server_run(const void *request, DWORD size, StrBuf *out)
{
    Req q;
    ZeroMemory(&q, sizeof q);
    Reply r = { 1 };
    JVal *j = json_parse((const char *)request, size);
    const JVal *argv = json_get(j, "argv");
    for (int i = 0; argv && argv->t == J_ARR && i < argv->n; i++) {
        const char *a = json_str(&argv->kids[i], NULL);
        wchar_t *w = a ? wide_from_utf8(a, -1) : NULL;
        if (!w) continue;
        int isDisplay = str_ieq(w, L"--display") || str_ieq(w, L"-d");
        if (isDisplay && i + 1 < argv->n) {
            const char *n = json_str(&argv->kids[++i], "0");
            q.display = atoi(n);
            free(w);
        } else if (str_istarts(w, L"--display=")) {
            q.display = _wtoi(w + 10);
            free(w);
        } else if (w[0] == L'-' && w[1] == L'-' && q.flagCount < (int)SP_COUNTOF(q.flags)) {
            q.flags[q.flagCount++] = w;
        } else if (q.argc < MAX_ARGS) {
            q.argv[q.argc++] = w;
        } else {
            free(w);
        }
    }
    json_free(j);

    wchar_t line[512];
    line[0] = 0;
    for (int i = 0; i < q.argc; i++) {
        if (i) str_cat(line, SP_COUNTOF(line), L" ");
        str_cat(line, SP_COUNTOF(line), q.argv[i]);
    }
    int quiet = q.argc && (str_ieq(q.argv[0], L"status") || str_ieq(q.argv[0], L"ping"));   /* `status --watch` polls */
    if (quiet) LOGD(L"cli: %ls", line);
    else LOGI(L"cli: %ls", line);

    run(&r, &q);

    sb_printf(out, "{\"ok\":%s,\"text\":", r.ok ? "true" : "false");
    json_write_string(out, r.text.p ? r.text.p : "");
    sb_puts(out, ",\"data\":");
    sb_puts(out, r.ok && r.data.len && !r.data.failed ? r.data.p : "null");
    sb_puts(out, "}");
    sb_free(&r.text);
    sb_free(&r.data);
    for (int i = 0; i < q.argc; i++) free(q.argv[i]);
    for (int i = 0; i < q.flagCount; i++) free(q.flags[i]);
    return r.exitAfter;
}

#ifdef _WIN32
void cli_server_handle(HWND replyTo, const void *request, DWORD size)
{
    wchar_t cls[32] = L"";
    if (!replyTo || !GetClassNameW(replyTo, cls, SP_COUNTOF(cls)) || !str_ieq(cls, SP_CLI_CLASS)) return;
    StrBuf out = { 0 };
    int exitAfter = cli_server_run(request, size, &out);
    if (!out.failed) ipc_send(g_app.shellWnd, replyTo, IPC_CLI_REPLY, out.p, (DWORD)out.len, 5000);
    sb_free(&out);
    if (exitAfter) PostMessageW(g_app.shellWnd, WM_SP_SHELLCMD, CMD_EXIT, 0);
}
#endif
