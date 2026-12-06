#include "config.h"
#include "../common/util.h"
#include "../common/log.h"
#include "../monitor/monitor.h"
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#define CONFIG_MAX_FILE (8 * 1024 * 1024)

static const wchar_t *k_imageExt[] = { L".jpg", L".jpeg", L".jpe", L".jfif", L".png", L".bmp", L".dib", L".gif",
                                       L".tif", L".tiff", L".webp", L".heic", L".heif", L".avif", L".jxr", L".wdp" };
static const wchar_t *k_videoExt[] = { L".mp4", L".m4v", L".mov", L".wmv", L".webm", L".mkv", L".avi", L".mpg",
                                       L".mpeg", L".ts", L".m2ts", L".3gp", L".asf" };
static const wchar_t *k_htmlExt[]  = { L".html", L".htm" };

WallpaperType wallpaper_type_from_path(const wchar_t *path)
{
    const wchar_t *ext = path_ext(path);
    for (size_t i = 0; i < SP_COUNTOF(k_imageExt); i++) if (str_ieq(ext, k_imageExt[i])) return WP_IMAGE;
    for (size_t i = 0; i < SP_COUNTOF(k_videoExt); i++) if (str_ieq(ext, k_videoExt[i])) return WP_VIDEO;
    for (size_t i = 0; i < SP_COUNTOF(k_htmlExt); i++)  if (str_ieq(ext, k_htmlExt[i]))  return WP_HTML;
#ifdef _WIN32
    if (str_ieq(ext, L".exe")) return WP_APP;   /* app wallpapers are Windows only */
#endif
    return WP_NONE;
}

int wallpaper_is_url(const wchar_t *path)
{
    return str_istarts(path, L"https://") || str_istarts(path, L"http://") || str_istarts(path, L"magnet:?");
}

/* ---- app rules: "a.exe;b.exe", kept lowercase so a match is a plain compare */

void config_rule_name(wchar_t *out, size_t cap, const wchar_t *app)
{
    const wchar_t *f = wcspbrk(app, L"\\/") ? path_filename(app) : app;
    size_t n = 0;
    for (; *f && n + 1 < cap; f++)
        if (*f != L';' && *f != L' ' && *f != L'"') out[n++] = (wchar_t)towlower(*f);
    out[n] = 0;
#ifdef _WIN32
    if (n && wcscmp(out, L"*") != 0 && !wcschr(out, L'.')) str_cat(out, cap, L".exe");   /* Linux programs have no extension */
#endif
}

int config_rule_at(const wchar_t *list, int index, wchar_t *out, size_t cap)
{
    const wchar_t *p = list;
    for (int i = 0; *p; i++) {
        const wchar_t *end = wcschr(p, L';');
        size_t len = end ? (size_t)(end - p) : wcslen(p);
        if (len && i == index) {
            size_t n = SP_MIN(len, cap - 1);
            wmemcpy(out, p, n);
            out[n] = 0;
            return 1;
        }
        if (!len) i--;
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

BOOL config_rule_has(const wchar_t *list, const wchar_t *app)
{
    wchar_t want[MAX_PATH], it[MAX_PATH];
    config_rule_name(want, SP_COUNTOF(want), app);
    for (int i = 0; want[0] && config_rule_at(list, i, it, SP_COUNTOF(it)); i++)
        if (wcscmp(it, want) == 0) return TRUE;
    return FALSE;
}

BOOL config_rule_add(wchar_t *list, size_t cap, const wchar_t *app)
{
    wchar_t name[MAX_PATH];
    config_rule_name(name, SP_COUNTOF(name), app);
    if (!name[0] || config_rule_has(list, name) || wcslen(list) + wcslen(name) + 2 > cap) return FALSE;
    if (list[0]) str_cat(list, cap, L";");
    str_cat(list, cap, name);
    return TRUE;
}

BOOL config_rule_remove(wchar_t *list, const wchar_t *app)
{
    wchar_t want[MAX_PATH], it[MAX_PATH], out[SP_RULES_LEN] = L"";
    config_rule_name(want, SP_COUNTOF(want), app);
    BOOL found = FALSE;
    for (int i = 0; config_rule_at(list, i, it, SP_COUNTOF(it)); i++) {
        if (wcscmp(it, want) == 0) { found = TRUE; continue; }
        if (out[0]) str_cat(out, SP_COUNTOF(out), L";");
        str_cat(out, SP_COUNTOF(out), it);
    }
    if (found) str_copy(list, SP_RULES_LEN, out);
    return found;
}

/* ---------------------------------------------------------------- collections */

BOOL config_tag_has(const WallpaperEntry *e, const wchar_t *name)
{
    wchar_t it[64];
    for (int i = 0; name && name[0] && config_rule_at(e->tags, i, it, SP_COUNTOF(it)); i++)
        if (str_ieq(it, name)) return TRUE;
    return FALSE;
}

BOOL config_tag_set(WallpaperEntry *e, const wchar_t *name, BOOL on)
{
    wchar_t nm[64], it[64], out[SP_TAGS_LEN] = L"";
    str_copy(nm, SP_COUNTOF(nm), name ? name : L"");
    for (wchar_t *p = nm; *p; p++) if (*p == L';' || *p < 32) *p = L' ';
    str_trim(nm);
    if (!nm[0] || str_ieq(nm, L"*") || config_tag_has(e, nm) == !!on) return FALSE;
    if (on) {
        if (wcslen(e->tags) + wcslen(nm) + 2 > SP_TAGS_LEN) return FALSE;
        if (e->tags[0]) str_cat(e->tags, SP_TAGS_LEN, L";");
        str_cat(e->tags, SP_TAGS_LEN, nm);
        return TRUE;
    }
    for (int i = 0; config_rule_at(e->tags, i, it, SP_COUNTOF(it)); i++) {
        if (str_ieq(it, nm)) continue;
        if (out[0]) str_cat(out, SP_COUNTOF(out), L";");
        str_cat(out, SP_COUNTOF(out), it);
    }
    str_copy(e->tags, SP_TAGS_LEN, out);
    return TRUE;
}

int config_collections(const Config *c, wchar_t (*out)[64], int max)
{
    int n = 0;
    wchar_t it[64];
    for (int i = 0; i < c->count; i++)
        for (int k = 0; config_rule_at(c->items[i].tags, k, it, SP_COUNTOF(it)); k++) {
            int seen = 0;
            for (int j = 0; j < n && !seen; j++) seen = str_ieq(out[j], it);
            if (!seen && n < max) str_copy(out[n++], 64, it);
        }
    return n;
}

BOOL config_in_source(const WallpaperEntry *e, const wchar_t *from)
{
    if (!from || !from[0]) return TRUE;
    if (wcscmp(from, L"*") == 0) return (e->flags & WPFLAG_FAV) != 0;
    return config_tag_has(e, from);
}

int wallpaper_source_exists(const WallpaperEntry *e)
{
    return wallpaper_is_url(e->path) || file_exists(e->path);
}

void config_defaults(Config *c)
{
    WallpaperEntry *items = c->items;
    int cap = c->cap;
    memset(c, 0, sizeof *c);
    c->items = items;
    c->cap = cap;
    c->schema = CONFIG_SCHEMA;
    c->s.startWithWindows = 0;
    c->s.launchToTray = 0;
    c->s.stillWallpaper = 1;
    c->s.pauseOnFullscreen = 1;
    c->s.pauseWhenCovered = 1;
    c->s.suspendOnLock = 1;
    c->s.pauseOnBattery = 1;
    c->s.audio = 0;
    c->s.autoRecover = 1;
    c->s.paused = 0;
    c->s.bareUi = 0;
    c->s.uiSounds = 1;
    c->s.htmlMouse = 1;
    c->s.htmlAudio = 1;
    c->s.webFps = 60;
    c->s.livelyImport = 1;
    c->s.urlImport = 1;
    c->s.adultFilter = 1;
    c->s.depthAll = 0;
    str_copy(c->s.depthModel, SP_COUNTOF(c->s.depthModel), L"da2-small");
    str_copy(c->s.adultModel, SP_COUNTOF(c->s.adultModel), L"screenplusfilter");
    c->s.theme = THEME_SYSTEM;
    c->s.uiMotion = 0;
    c->s.uiPour = 0;
    c->s.accentColor = 0x0A84FF;
    c->s.displayMode = DM_INDEPENDENT;
    c->s.scrAudio = 0;
    c->s.scrDisplays = SCRD_ALL;
    c->s.scrExitOnMouse = 1;
    c->s.autoUpdate = 1;
    c->s.volume = 100;
    c->s.slideshowMin = 30;
    c->s.dayStart = 7;
    c->s.nightStart = 19;
}

void config_free(Config *c)
{
    free(c->items);
    c->items = NULL;
    c->count = c->cap = 0;
}

BOOL config_copy(Config *dst, const Config *src)
{
    WallpaperEntry *items = NULL;
    if (src->count) {
        items = (WallpaperEntry *)malloc(sizeof(WallpaperEntry) * (size_t)src->count);
        if (!items) return FALSE;
        memcpy(items, src->items, sizeof(WallpaperEntry) * (size_t)src->count);
    }
    free(dst->items);
    *dst = *src;
    dst->items = items;
    dst->cap = src->count;
    return TRUE;
}

static int valid_id(const wchar_t *id)
{
    if (wcslen(id) != 16) return 0;
    for (int i = 0; i < 16; i++)
        if (!iswxdigit(id[i])) return 0;
    return 1;
}

static int ensure_cap(Config *c, int need)
{
    if (need <= c->cap) return 1;
    int nc = c->cap ? c->cap * 2 : 32;
    while (nc < need) nc *= 2;
    WallpaperEntry *p = (WallpaperEntry *)realloc(c->items, sizeof(WallpaperEntry) * (size_t)nc);
    if (!p) return 0;
    c->items = p;
    c->cap = nc;
    return 1;
}

int config_index_of(const Config *c, const wchar_t *id)
{
    if (!id || !id[0]) return -1;
    for (int i = 0; i < c->count; i++)
        if (wcscmp(c->items[i].id, id) == 0) return i;
    return -1;
}

WallpaperEntry *config_find(Config *c, const wchar_t *id)
{
    int i = config_index_of(c, id);
    return i >= 0 ? &c->items[i] : NULL;
}

WallpaperEntry *config_find_path(Config *c, const wchar_t *path)
{
    for (int i = 0; i < c->count; i++)
        if (str_ieq(c->items[i].path, path)) return &c->items[i];
    return NULL;
}

WallpaperEntry *config_add(Config *c, WallpaperType type, const wchar_t *path, const wchar_t *name)
{
    if (!path || !path[0] || type == WP_NONE || c->count >= CONFIG_MAX_ITEMS) return NULL;
    if (!ensure_cap(c, c->count + 1)) return NULL;
    WallpaperEntry *e = &c->items[c->count];
    memset(e, 0, sizeof *e);
    do { random_id(e->id); } while (config_index_of(c, e->id) >= 0);
    e->type = type;
    str_copy(e->path, SP_COUNTOF(e->path), path);
    if (name && name[0]) str_copy(e->name, SP_COUNTOF(e->name), name);
    else path_stem(e->name, SP_COUNTOF(e->name), path);
    str_sanitize_line(e->name);
    e->added = time_unix_now();
    c->count++;
    return e;
}

BOOL config_move(Config *c, int from, int to)
{
    if (from < 0 || from >= c->count || to < 0 || to >= c->count || from == to) return FALSE;
    WallpaperEntry e = c->items[from];
    if (from < to) memmove(&c->items[from], &c->items[from + 1], sizeof e * (size_t)(to - from));
    else memmove(&c->items[to + 1], &c->items[to], sizeof e * (size_t)(from - to));
    c->items[to] = e;
    return TRUE;
}

BOOL config_remove(Config *c, const wchar_t *id)
{
    int i = config_index_of(c, id);
    if (i < 0) return FALSE;
    wchar_t removed[SP_ID_LEN];
    str_copy(removed, SP_ID_LEN, id);
    memmove(&c->items[i], &c->items[i + 1], sizeof(WallpaperEntry) * (size_t)(c->count - i - 1));
    c->count--;
    if (wcscmp(c->defaultWallpaper, removed) == 0) c->defaultWallpaper[0] = 0;
    if (wcscmp(c->screensaver, removed) == 0) c->screensaver[0] = 0;
    for (int a = 0; a < c->assignCount;) {
        if (wcscmp(c->assign[a].wallpaperId, removed) == 0) {
            c->assign[a] = c->assign[--c->assignCount];
        } else a++;
    }
    return TRUE;
}

static int find_assign(const Config *c, const wchar_t *monitorId)
{
    for (int a = 0; a < c->assignCount; a++)
        if (str_ieq(c->assign[a].monitorId, monitorId)) return a;
    return -1;
}

const wchar_t *config_assignment(const Config *c, const wchar_t *monitorId)
{
    int own = monitorId && c->s.displayMode == DM_INDEPENDENT;
    int a = own ? find_assign(c, monitorId) : -1;
    if (a >= 0 && config_index_of(c, c->assign[a].wallpaperId) >= 0) return c->assign[a].wallpaperId;
    /* a display with nothing saved (or whose wallpaper was removed) gets the first by name; before the
     * shell has saved one per display (an update from 2.2), the default it was showing */
    if ((!own || !c->perDisplay) && config_index_of(c, c->defaultWallpaper) >= 0) return c->defaultWallpaper;
    return config_first_by_name(c);
}

static int name_cmp(const wchar_t *x, const wchar_t *y)
{
    for (;; x++, y++) {
        wint_t p = towlower(*x), q = towlower(*y);
        if (p != q || !p) return p < q ? -1 : p > q;
    }
}

const wchar_t *config_first_by_name(const Config *c)
{
    const WallpaperEntry *best = NULL;
    for (int pass = 0; pass < 2 && !best; pass++)          /* a wallpaper whose file is there, if any is */
        for (int i = 0; i < c->count; i++) {
            const WallpaperEntry *e = &c->items[i];
            if ((!pass && e->missing) || !e->id[0]) continue;
            int d = best ? name_cmp(e->name, best->name) : -1;
            if (d < 0 || (d == 0 && wcscmp(e->id, best->id) < 0)) best = e;
        }
    return best ? best->id : L"";
}

BOOL config_saved_for(const Config *c, const wchar_t *monitorId)
{
    return monitorId && find_assign(c, monitorId) >= 0;
}

BOOL config_has_override(const Config *c, const wchar_t *monitorId)
{
    int a = monitorId && c->s.displayMode == DM_INDEPENDENT ? find_assign(c, monitorId) : -1;
    return a >= 0 && !str_ieq(c->assign[a].wallpaperId, c->defaultWallpaper);
}

void config_assign(Config *c, const wchar_t *monitorId, const wchar_t *wallpaperId)
{
    if (!monitorId) {
        str_copy(c->defaultWallpaper, SP_ID_LEN, wallpaperId);
        for (int a = 0; a < c->assignCount && c->s.displayMode == DM_INDEPENDENT; a++)
            str_copy(c->assign[a].wallpaperId, SP_ID_LEN, wallpaperId);   /* every display keeps it as its own */
        return;
    }
    int a = find_assign(c, monitorId);
    if (a < 0) {
        if (c->assignCount >= CONFIG_MAX_ASSIGN) {    /* drop the oldest override */
            memmove(&c->assign[0], &c->assign[1], sizeof(c->assign[0]) * (CONFIG_MAX_ASSIGN - 1));
            c->assignCount--;
        }
        a = c->assignCount++;
        str_copy(c->assign[a].monitorId, SP_MONID_LEN, monitorId);
    }
    str_copy(c->assign[a].wallpaperId, SP_ID_LEN, wallpaperId);
    if (!c->defaultWallpaper[0]) str_copy(c->defaultWallpaper, SP_ID_LEN, wallpaperId);
}

void config_clear_override(Config *c, const wchar_t *monitorId)
{
    int a = find_assign(c, monitorId);
    if (a < 0) return;
    /* back to the all-displays wallpaper, still saved as its own so it stays with the display */
    if (config_index_of(c, c->defaultWallpaper) >= 0) str_copy(c->assign[a].wallpaperId, SP_ID_LEN, c->defaultWallpaper);
    else c->assign[a] = c->assign[--c->assignCount];
}

/* The monitor model: \\?\DISPLAY#DEL40F3#5&2b1c&0&UID4352#{...} or EDID:DEL40F3:serial -> DEL40F3. */
static int monitor_model(const wchar_t *id, wchar_t *out, size_t cap)
{
    const wchar_t *p = NULL, *e = NULL;
    if (id && str_istarts(id, L"EDID:")) p = id + 5, e = wcschr(p, L':');
    else if (id && (p = wcsstr(id, L"DISPLAY#")) != NULL) p += 8, e = wcschr(p, L'#');
    if (!e || e == p || (size_t)(e - p) >= cap) return 0;
    wmemcpy(out, p, (size_t)(e - p));
    out[e - p] = 0;
    return 1;
}

static int connected_id(const MonitorInfo *mons, int n, const wchar_t *id)
{
    for (int k = 0; k < n; k++)
        if (str_ieq(mons[k].id, id)) return 1;
    return 0;
}

int config_adopt_monitors(Config *c, const MonitorInfo *mons, int n)
{
    int changed = 0;
    for (int m = 0; m < n; m++) {
        const MonitorInfo *mon = &mons[m];
        int a = find_assign(c, mon->id);
        if (a < 0 && mon->oldId[0] && !str_ieq(mon->oldId, mon->id) && (a = find_assign(c, mon->oldId)) >= 0) {
            str_copy(c->assign[a].monitorId, SP_MONID_LEN, mon->id);     /* saved by 2.2 under its port */
            changed++;
        }
        wchar_t model[64], other[64];
        if (a < 0 && monitor_model(mon->id, model, SP_COUNTOF(model))) {
            /* the same model on a port now empty: that display moved. Only port ids: a saved serial is
             * another display's, however alike. */
            int found = -1, count = 0;
            for (int k = 0; k < c->assignCount; k++) {
                if (str_istarts(c->assign[k].monitorId, L"EDID:") && str_istarts(mon->id, L"EDID:")) continue;
                if (!monitor_model(c->assign[k].monitorId, other, SP_COUNTOF(other)) || !str_ieq(model, other)) continue;
                if (!connected_id(mons, n, c->assign[k].monitorId)) { found = k; count++; }
            }
            if (count == 1) {
                str_copy(c->assign[found].monitorId, SP_MONID_LEN, mon->id);
                a = found;
                changed++;
            }
        }
        if (a < 0 || config_index_of(c, c->assign[a].wallpaperId) < 0) {
            const wchar_t *wp = !c->perDisplay && config_index_of(c, c->defaultWallpaper) >= 0 ? c->defaultWallpaper
                                                                                               : config_first_by_name(c);
            if (wp[0]) {
                config_assign(c, mon->id, wp);
                a = find_assign(c, mon->id);
                changed++;
            }
        }
        if (a >= 0) {
            wchar_t det[96];
            str_printf(det, SP_COUNTOF(det), L"%ls, %ldx%ld @ %u Hz", mon->name, mon->rect.right - mon->rect.left,
                       mon->rect.bottom - mon->rect.top, mon->refreshHz);
            for (wchar_t *q = det; *q; q++)
                if (*q == L'\r' || *q == L'\n') *q = L' ';
            if (wcscmp(det, c->assign[a].details) != 0) {
                str_copy(c->assign[a].details, SP_COUNTOF(c->assign[a].details), det);
                changed++;
            }
        }
    }
    if (n > 0 && !c->perDisplay) {
        c->perDisplay = 1;
        changed++;
    }
    return changed;
}

const wchar_t *config_screensaver(const Config *c)
{
    if (config_index_of(c, c->screensaver) >= 0) return c->screensaver;
    return config_index_of(c, c->defaultWallpaper) >= 0 ? c->defaultWallpaper : config_first_by_name(c);
}

/* ---------------------------------------------------------------- parsing */

static int parse_bool(const wchar_t *v, int def)
{
    if (str_ieq(v, L"1") || str_ieq(v, L"true") || str_ieq(v, L"yes") || str_ieq(v, L"on")) return 1;
    if (str_ieq(v, L"0") || str_ieq(v, L"false") || str_ieq(v, L"no") || str_ieq(v, L"off")) return 0;
    return def;
}

static int64_t parse_i64(const wchar_t *v)
{
    int64_t n = _wcstoi64(v, NULL, 10);
    return n < 0 ? 0 : n;
}

typedef enum { SEC_NONE, SEC_APP, SEC_SETTINGS, SEC_ASSIGN, SEC_DISPLAYS, SEC_WALLPAPER, SEC_UNKNOWN } Section;

static void finish_entry(Config *c, WallpaperEntry *e, int *open)
{
    if (!*open) return;
    *open = 0;
    if (!e->path[0]) return;
    if (e->type < WP_IMAGE || e->type > WP_APP) e->type = wallpaper_is_url(e->path) ? WP_HTML : wallpaper_type_from_path(e->path);
    if (e->type == WP_NONE) return;
    if (!valid_id(e->id) || config_index_of(c, e->id) >= 0) random_id(e->id);
    if (config_find_path(c, e->path)) return;              /* duplicate path */
    if (!e->name[0]) path_stem(e->name, SP_COUNTOF(e->name), e->path);
    str_sanitize_line(e->name);
    if (c->count >= CONFIG_MAX_ITEMS || !ensure_cap(c, c->count + 1)) return;
    c->items[c->count++] = *e;
}

static int parse_text(Config *c, wchar_t *text)
{
    Section sec = SEC_NONE;
    int sawHeader = 0, open = 0;
    WallpaperEntry cur;
    memset(&cur, 0, sizeof cur);
    wchar_t *ctx = NULL;
    for (wchar_t *line = wcstok_s(text, L"\r\n", &ctx); line; line = wcstok_s(NULL, L"\r\n", &ctx)) {
        str_trim(line);
        if (!line[0] || line[0] == L';' || line[0] == L'#') continue;
        if (line[0] == L'[') {
            wchar_t *end = wcschr(line, L']');
            if (!end) continue;
            *end = 0;
            const wchar_t *name = line + 1;
            if (sec == SEC_WALLPAPER) finish_entry(c, &cur, &open);
            if (str_ieq(name, L"screenplus")) { sec = SEC_APP; sawHeader = 1; }
            else if (str_ieq(name, L"settings")) sec = SEC_SETTINGS;
            else if (str_ieq(name, L"assignments")) sec = SEC_ASSIGN;
            else if (str_ieq(name, L"displays")) sec = SEC_DISPLAYS;
            else if (str_ieq(name, L"wallpaper")) {
                sec = SEC_WALLPAPER;
                memset(&cur, 0, sizeof cur);
                open = 1;
            } else sec = SEC_UNKNOWN;
            continue;
        }
        wchar_t *eq = wcschr(line, L'=');
        if (!eq) continue;
        *eq = 0;
        wchar_t *key = line, *val = eq + 1;
        str_trim(key);
        str_trim(val);
        switch (sec) {
        case SEC_APP:
            if (str_ieq(key, L"schema")) c->schema = (int)parse_i64(val);
            break;
        case SEC_SETTINGS: {
            Settings *s = &c->s;
            if (str_ieq(key, L"start_with_windows")) s->startWithWindows = parse_bool(val, s->startWithWindows);
            else if (str_ieq(key, L"launch_to_tray")) s->launchToTray = parse_bool(val, s->launchToTray);
            else if (str_ieq(key, L"still_wallpaper")) s->stillWallpaper = parse_bool(val, s->stillWallpaper);
            else if (str_ieq(key, L"pause_on_fullscreen")) s->pauseOnFullscreen = parse_bool(val, s->pauseOnFullscreen);
            else if (str_ieq(key, L"pause_when_covered")) s->pauseWhenCovered = parse_bool(val, s->pauseWhenCovered);
            else if (str_ieq(key, L"suspend_on_lock")) s->suspendOnLock = parse_bool(val, s->suspendOnLock);
            else if (str_ieq(key, L"pause_on_battery")) s->pauseOnBattery = parse_bool(val, s->pauseOnBattery);
            else if (str_ieq(key, L"audio")) s->audio = parse_bool(val, s->audio);
            else if (str_ieq(key, L"auto_recover")) s->autoRecover = parse_bool(val, s->autoRecover);
            else if (str_ieq(key, L"bare_ui")) s->bareUi = parse_bool(val, s->bareUi);
            else if (str_ieq(key, L"ui_pour")) s->uiPour = parse_bool(val, s->uiPour);
            else if (str_ieq(key, L"ui_sounds")) s->uiSounds = parse_bool(val, s->uiSounds);
            else if (str_ieq(key, L"paused")) s->paused = parse_bool(val, s->paused);
            else if (str_ieq(key, L"html_mouse")) s->htmlMouse = parse_bool(val, s->htmlMouse);
            else if (str_ieq(key, L"html_audio")) s->htmlAudio = parse_bool(val, s->htmlAudio);
            else if (str_ieq(key, L"web_fps")) { int f = _wtoi(val); s->webFps = f == 30 || f == 60 ? f : 0; }
            else if (str_ieq(key, L"lively_auto_import")) s->livelyImport = parse_bool(val, s->livelyImport);
            else if (str_ieq(key, L"url_import")) s->urlImport = parse_bool(val, s->urlImport);
            else if (str_ieq(key, L"adult_filter")) s->adultFilter = parse_bool(val, s->adultFilter);
            else if (str_ieq(key, L"interactive_images")) s->depthAll = parse_bool(val, s->depthAll);
            else if (str_ieq(key, L"language")) str_copy(s->language, SP_COUNTOF(s->language), val);
            else if (str_ieq(key, L"depth_model")) str_copy(s->depthModel, SP_COUNTOF(s->depthModel), val);
            else if (str_ieq(key, L"adult_model")) str_copy(s->adultModel, SP_COUNTOF(s->adultModel), val);
            else if (str_ieq(key, L"pause_apps")) str_copy(s->pauseApps, SP_COUNTOF(s->pauseApps), val);
            else if (str_ieq(key, L"mute_apps")) str_copy(s->muteApps, SP_COUNTOF(s->muteApps), val);
            else if (str_ieq(key, L"display_mode"))
                s->displayMode = str_ieq(val, L"span") ? DM_SPAN : str_ieq(val, L"duplicate") ? DM_DUPLICATE : DM_INDEPENDENT;
            else if (str_ieq(key, L"screensaver_audio")) s->scrAudio = parse_bool(val, s->scrAudio);
            else if (str_ieq(key, L"screensaver_displays"))
                s->scrDisplays = str_ieq(val, L"span") ? SCRD_SPAN : str_ieq(val, L"primary") ? SCRD_PRIMARY : SCRD_ALL;
            else if (str_ieq(key, L"screensaver_exit_on_mouse")) s->scrExitOnMouse = parse_bool(val, s->scrExitOnMouse);
            else if (str_ieq(key, L"auto_update")) s->autoUpdate = parse_bool(val, s->autoUpdate);
            else if (str_ieq(key, L"auto_update_samples")) s->autoUpdateSamples = parse_bool(val, s->autoUpdateSamples);
            else if (str_ieq(key, L"volume")) s->volume = SP_CLAMP(_wtoi(val), 0, 100);
            else if (str_ieq(key, L"slideshow")) s->slideshow = parse_bool(val, s->slideshow);
            else if (str_ieq(key, L"slideshow_minutes")) s->slideshowMin = SP_CLAMP(_wtoi(val), 1, 1440);
            else if (str_ieq(key, L"shuffle")) s->shuffle = parse_bool(val, s->shuffle);
            else if (str_ieq(key, L"slideshow_from")) str_copy(s->slideshowFrom, SP_COUNTOF(s->slideshowFrom), val);
            else if (str_ieq(key, L"schedule")) s->schedule = parse_bool(val, s->schedule);
            else if (str_ieq(key, L"day_start")) s->dayStart = SP_CLAMP(_wtoi(val), 0, 23);
            else if (str_ieq(key, L"night_start")) s->nightStart = SP_CLAMP(_wtoi(val), 0, 23);
            else if (str_ieq(key, L"day_wallpaper") && valid_id(val)) str_copy(s->dayWallpaper, SP_ID_LEN, val);
            else if (str_ieq(key, L"night_wallpaper") && valid_id(val)) str_copy(s->nightWallpaper, SP_ID_LEN, val);
            else if (str_ieq(key, L"library_sort")) s->librarySort = SP_CLAMP(_wtoi(val), 0, LIBSORT_COUNT - 1);
            else if (str_ieq(key, L"theme"))
                s->theme = str_ieq(val, L"light") ? THEME_LIGHT : str_ieq(val, L"dark") ? THEME_DARK : THEME_SYSTEM;
            else if (str_ieq(key, L"ui_motion")) {
                if (str_ieq(val, L"full")) s->uiMotion = 0;
                else if (str_ieq(val, L"reduced")) s->uiMotion = 1;
                else if (str_ieq(val, L"off")) s->uiMotion = 2;
            }
            else if (str_ieq(key, L"accent_color")) {
                wchar_t *end = NULL;
                unsigned long rgb = wcstoul(val[0] == L'#' ? val + 1 : val, &end, 16);
                if (end && !*end && end != (val[0] == L'#' ? val + 1 : val) && rgb <= 0xFFFFFF) s->accentColor = (uint32_t)rgb;
            }
            break;
        }
        case SEC_DISPLAYS: {
            int a = find_assign(c, key);
            if (a >= 0) str_copy(c->assign[a].details, SP_COUNTOF(c->assign[a].details), val);
            break;
        }
        case SEC_ASSIGN:
            if (str_ieq(key, L"per_display")) { c->perDisplay = _wtoi(val) != 0; break; }
            if (!valid_id(val)) break;
            if (str_ieq(key, L"default")) str_copy(c->defaultWallpaper, SP_ID_LEN, val);
            else if (str_ieq(key, L"screensaver")) str_copy(c->screensaver, SP_ID_LEN, val);
            else if (c->assignCount < CONFIG_MAX_ASSIGN && wcslen(key) < SP_MONID_LEN) {
                str_copy(c->assign[c->assignCount].monitorId, SP_MONID_LEN, key);
                str_copy(c->assign[c->assignCount].wallpaperId, SP_ID_LEN, val);
                c->assignCount++;
            }
            break;
        case SEC_WALLPAPER:
            if (str_ieq(key, L"id")) str_copy(cur.id, SP_ID_LEN, val);
            else if (str_ieq(key, L"type"))
                cur.type = str_ieq(val, L"image") ? WP_IMAGE : str_ieq(val, L"video") ? WP_VIDEO
                         : str_ieq(val, L"html") ? WP_HTML : str_ieq(val, L"app") ? WP_APP : WP_NONE;
            else if (str_ieq(key, L"name")) str_copy(cur.name, SP_COUNTOF(cur.name), val);
            else if (str_ieq(key, L"path")) str_copy(cur.path, SP_COUNTOF(cur.path), val);
            else if (str_ieq(key, L"added")) cur.added = parse_i64(val);
            else if (str_ieq(key, L"last_used")) cur.lastUsed = parse_i64(val);
            else if (str_ieq(key, L"format"))
                cur.format = str_ieq(val, L"lively") ? WPF_LIVELY : str_ieq(val, L"we") ? WPF_WE : WPF_PLAIN;
            else if (str_ieq(key, L"flags")) cur.flags = (int)(parse_i64(val) & 0xffff);
            else if (str_ieq(key, L"thumbnail")) str_copy(cur.thumb, SP_COUNTOF(cur.thumb), val);
            else if (str_ieq(key, L"collections")) str_copy(cur.tags, SP_COUNTOF(cur.tags), val);
            else if (str_ieq(key, L"volume")) cur.volCut = 100 - SP_CLAMP(_wtoi(val), 0, 100);
            else if (str_ieq(key, L"slide_seconds")) cur.slideSec = SP_CLAMP(_wtoi(val), 1, 3600);
            break;
        default:
            break;
        }
    }
    if (sec == SEC_WALLPAPER) finish_entry(c, &cur, &open);

    /* drop dangling references */
    if (config_index_of(c, c->defaultWallpaper) < 0) c->defaultWallpaper[0] = 0;
    if (config_index_of(c, c->screensaver) < 0) c->screensaver[0] = 0;
    if (config_index_of(c, c->s.dayWallpaper) < 0) c->s.dayWallpaper[0] = 0;
    if (config_index_of(c, c->s.nightWallpaper) < 0) c->s.nightWallpaper[0] = 0;
    for (int a = 0; a < c->assignCount;) {
        if (config_index_of(c, c->assign[a].wallpaperId) < 0) c->assign[a] = c->assign[--c->assignCount];
        else a++;
    }
    return sawHeader;
}

static wchar_t *read_text_file(const wchar_t *path)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size;
    wchar_t *text = NULL;
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < CONFIG_MAX_FILE) {
        char *buf = (char *)malloc((size_t)size.QuadPart + 1);
        DWORD rd = 0;
        if (buf && ReadFile(f, buf, (DWORD)size.QuadPart, &rd, NULL)) {
            buf[rd] = 0;
            const char *p = buf;
            if (rd >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
                p += 3;
                rd -= 3;
            }
            text = wide_from_utf8(p, (int)rd);
        }
        free(buf);
    }
    CloseHandle(f);
    return text;
}

static BOOL load_from(Config *c, const wchar_t *path)
{
    wchar_t *text = read_text_file(path);
    if (!text) return FALSE;
    config_defaults(c);
    c->count = 0;
    c->schema = 0;
    int ok = parse_text(c, text);
    free(text);
    if (!ok) return FALSE;
    if (c->schema > CONFIG_SCHEMA) LOGW(L"config schema %d is newer than supported %d; unknown keys ignored", c->schema, CONFIG_SCHEMA);
    c->schema = CONFIG_SCHEMA;
    return TRUE;
}

BOOL config_load(Config *c, const wchar_t *path)
{
    if (load_from(c, path)) return TRUE;
    if (file_exists(path)) LOGW(L"config %ls unreadable or corrupt; trying backup", path);
    wchar_t bak[SP_MAX_PATH];
    path_dirname(bak, SP_COUNTOF(bak), path);
    path_join(bak, SP_COUNTOF(bak), bak, L"config.bak");
    if (load_from(c, bak)) {
        LOGW(L"configuration restored from backup");
        return TRUE;
    }
    config_defaults(c);
    c->count = 0;
    return FALSE;
}

static const char *type_key(WallpaperType t)
{
    return t == WP_IMAGE ? "image" : t == WP_VIDEO ? "video" : t == WP_HTML ? "html" : t == WP_APP ? "app" : "none";
}

BOOL config_save(const Config *c, const wchar_t *path)
{
    StrBuf b = { 0 };
    const Settings *s = &c->s;
    sb_puts(&b, "; Screen+ configuration. Managed by the application; edit while Screen+ is not running.\r\n");
    sb_printf(&b, "[screenplus]\r\nschema=%d\r\n\r\n", CONFIG_SCHEMA);
    sb_printf(&b, "[settings]\r\nstart_with_windows=%d\r\nlaunch_to_tray=%d\r\nstill_wallpaper=%d\r\npause_on_fullscreen=%d\r\n"
                  "pause_when_covered=%d\r\nsuspend_on_lock=%d\r\npause_on_battery=%d\r\naudio=%d\r\n"
                  "auto_recover=%d\r\npaused=%d\r\nhtml_mouse=%d\r\nhtml_audio=%d\r\nweb_fps=%d\r\nlively_auto_import=%d\r\n"
                  "url_import=%d\r\ninteractive_images=%d\r\ndisplay_mode=%s\r\nscreensaver_audio=%d\r\n"
                  "screensaver_displays=%s\r\nscreensaver_exit_on_mouse=%d\r\nauto_update=%d\r\nauto_update_samples=%d\r\ntheme=%s\r\nui_motion=%s\r\naccent_color=#%06X\r\n",
              s->startWithWindows, s->launchToTray, s->stillWallpaper, s->pauseOnFullscreen, s->pauseWhenCovered, s->suspendOnLock,
              s->pauseOnBattery, s->audio, s->autoRecover, s->paused, s->htmlMouse, s->htmlAudio, s->webFps, s->livelyImport,
              s->urlImport, s->depthAll,
              s->displayMode == DM_SPAN ? "span" : s->displayMode == DM_DUPLICATE ? "duplicate" : "independent",
              s->scrAudio, s->scrDisplays == SCRD_SPAN ? "span" : s->scrDisplays == SCRD_PRIMARY ? "primary" : "all",
              s->scrExitOnMouse, s->autoUpdate, s->autoUpdateSamples,
              s->theme == THEME_LIGHT ? "light" : s->theme == THEME_DARK ? "dark" : "system",
              s->uiMotion == 1 ? "reduced" : s->uiMotion == 2 ? "off" : "full", s->accentColor & 0xFFFFFF);
    sb_printf(&b, "bare_ui=%d\r\nadult_filter=%d\r\n", s->bareUi, s->adultFilter);
    sb_printf(&b, "ui_pour=%d\r\n", s->uiPour);
    sb_printf(&b, "ui_sounds=%d\r\n", s->uiSounds);
    sb_puts(&b, "language=");
    sb_put_wide(&b, s->language);
    sb_puts(&b, "\r\ndepth_model=");     /* its own line: sb_printf formats into 512 bytes */
    sb_put_wide(&b, s->depthModel);
    sb_puts(&b, "\r\nadult_model=");
    sb_put_wide(&b, s->adultModel);
    sb_puts(&b, "\r\npause_apps=");
    sb_put_wide(&b, s->pauseApps);
    sb_puts(&b, "\r\nmute_apps=");
    sb_put_wide(&b, s->muteApps);
    sb_printf(&b, "\r\nvolume=%d\r\nslideshow=%d\r\nslideshow_minutes=%d\r\nshuffle=%d\r\nschedule=%d\r\n"
                  "day_start=%d\r\nnight_start=%d\r\nlibrary_sort=%d\r\nslideshow_from=",
              s->volume, s->slideshow, s->slideshowMin, s->shuffle, s->schedule, s->dayStart, s->nightStart, s->librarySort);
    sb_put_wide(&b, s->slideshowFrom);
    sb_puts(&b, "\r\nday_wallpaper=");
    sb_put_wide(&b, s->dayWallpaper);
    sb_puts(&b, "\r\nnight_wallpaper=");
    sb_put_wide(&b, s->nightWallpaper);
    sb_puts(&b, "\r\n\r\n[assignments]\r\n");
    if (c->defaultWallpaper[0]) {
        sb_puts(&b, "default=");
        sb_put_wide(&b, c->defaultWallpaper);
        sb_puts(&b, "\r\n");
    }
    if (c->screensaver[0]) {
        sb_puts(&b, "screensaver=");
        sb_put_wide(&b, c->screensaver);
        sb_puts(&b, "\r\n");
    }
    if (c->perDisplay) sb_puts(&b, "per_display=1\r\n");
    for (int a = 0; a < c->assignCount; a++) {
        sb_put_wide(&b, c->assign[a].monitorId);
        sb_puts(&b, "=");
        sb_put_wide(&b, c->assign[a].wallpaperId);
        sb_puts(&b, "\r\n");
    }
    sb_puts(&b, "\r\n[displays]\r\n");        /* which display each saved id is */
    for (int a = 0; a < c->assignCount; a++) {
        if (!c->assign[a].details[0]) continue;
        sb_put_wide(&b, c->assign[a].monitorId);
        sb_puts(&b, "=");
        sb_put_wide(&b, c->assign[a].details);
        sb_puts(&b, "\r\n");
    }
    for (int i = 0; i < c->count; i++) {
        const WallpaperEntry *e = &c->items[i];
        wchar_t name[SP_NAME_LEN];
        str_copy(name, SP_COUNTOF(name), e->name);
        str_sanitize_line(name);
        sb_puts(&b, "\r\n[wallpaper]\r\nid=");
        sb_put_wide(&b, e->id);
        sb_printf(&b, "\r\ntype=%s\r\nname=", type_key(e->type));
        sb_put_wide(&b, name);
        sb_puts(&b, "\r\npath=");
        sb_put_wide(&b, e->path);
        sb_printf(&b, "\r\nadded=%lld\r\nlast_used=%lld\r\n", (long long)e->added, (long long)e->lastUsed);
        if (e->format) sb_printf(&b, "format=%s\r\n", e->format == WPF_LIVELY ? "lively" : "we");
        if (e->flags) sb_printf(&b, "flags=%d\r\n", e->flags);
        if (e->thumb[0]) {
            sb_puts(&b, "thumbnail=");
            sb_put_wide(&b, e->thumb);
            sb_puts(&b, "\r\n");
        }
        if (e->tags[0]) {
            sb_puts(&b, "collections=");
            sb_put_wide(&b, e->tags);
            sb_puts(&b, "\r\n");
        }
        if (e->volCut) sb_printf(&b, "volume=%d\r\n", entry_volume(e));
        if (e->slideSec) sb_printf(&b, "slide_seconds=%d\r\n", e->slideSec);
    }
    if (b.failed) { sb_free(&b); return FALSE; }

    wchar_t tmp[SP_MAX_PATH], bak[SP_MAX_PATH], dir[SP_MAX_PATH];
    str_printf(tmp, SP_COUNTOF(tmp), L"%ls.tmp", path);
    path_dirname(dir, SP_COUNTOF(dir), path);
    path_join(bak, SP_COUNTOF(bak), dir, L"config.bak");
    dir_create_recursive(dir);

    BOOL ok = FALSE;
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        ok = WriteFile(f, b.p, (DWORD)b.len, &wr, NULL) && wr == b.len && FlushFileBuffers(f);
        CloseHandle(f);
    }
    sb_free(&b);
    if (!ok) {
        LOGE(L"config: failed writing %ls (err %lu)", tmp, GetLastError());
        DeleteFileW(tmp);
        return FALSE;
    }
    if (file_exists(path)) {
        ok = ReplaceFileW(path, tmp, bak, REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, NULL, NULL);
        if (!ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } else {
        ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }
    if (!ok) {
        LOGE(L"config: failed replacing %ls (err %lu)", path, GetLastError());
        DeleteFileW(tmp);
    }
    return ok;
}
