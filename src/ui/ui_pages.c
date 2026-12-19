/* Page content: sidebar, Library (hero + grid), Displays, Customise, Store, Settings.
 * Immediate-mode: layout is recomputed on every paint (paints only happen on change). */
#include "ui_internal.h"
#include "../common/util.h"
#include "../common/log.h"
#include "../common/paths.h"
#include "../common/json.h"
#include "../common/scrnsave.h"
#include "../app/file_format.h"
#ifdef _WIN32
#include "../renderer/renderer.h"
#include "../desktop/desktop_host.h"
#include <shellapi.h>
#include <shobjidl.h>
#endif
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#ifdef _WIN32
#include <windowsx.h>
#include <commdlg.h>
#include <colordlg.h>
#else
int sp_pick_colour(uint32_t *rgb);
#endif

/* The window's language (i18n.c): ui_text translates what it draws; formats, menus and message boxes go through
 * these, since what they produce no longer matches an English key. */
static void ui_trprintf(wchar_t *dst, size_t cap, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(dst, cap, _TRUNCATE, tr(fmt), ap);
    va_end(ap);
}
#define str_printf(dst, cap, ...) ui_trprintf(dst, cap, __VA_ARGS__)
#define AppendMenuW(m, f, id, s)  AppendMenuW(m, f, id, tr(s))
#define MessageBoxW(h, t, c, f)   MessageBoxW(h, tr(t), c, f)

#define SIDEBAR_W 232.0f
#define PAD       32.0f

static const wchar_t *k_filters[] = { L"All", L"Images", L"Videos", L"HTML", L"Recent" };
#define FILTER_CHIPS ((int)SP_COUNTOF(k_filters) + 2)   /* then Favourites (filter 5) and Games (the collection Games) */

static const wchar_t *filter_label(int i)
{
    return i < (int)SP_COUNTOF(k_filters) ? k_filters[i] : i == (int)SP_COUNTOF(k_filters) ? L"Favourites" : L"Games";
}

static int filter_on(const Ui *u, int i)
{
    if (i == FILTER_CHIPS - 1) return u->filter == 6 && str_ieq(u->coll, GAMES_COLLECTION);
    return u->filter == i;
}

/* ================================================================ helpers */

static const wchar_t *target_id(void)
{
    Ui *u = g_ui;
    if (g_app.cfg.s.displayMode != DM_INDEPENDENT) return NULL;   /* duplicate/span: one wallpaper for all */
    return (u->target >= 0 && u->target < g_app.monCount) ? g_app.mons[u->target].id : NULL;
}

static void fmt_bytes(wchar_t *buf, size_t cap, size_t b)
{
    if (b >= (size_t)1 << 30) str_printf(buf, cap, L"%.2f GB", (double)b / (1 << 30));
    else str_printf(buf, cap, L"%.0f MB", (double)b / (1 << 20));
}

static void text_right(const wchar_t *s, IDWriteTextFormat *f, float right, float y, float h, D2D1_COLOR_F c)
{
    float w = ui_text_width(s, f);
    ui_text(s, f, rectf(right - w - 1.0f, y, w + 2.0f, h), c);
}

static const wchar_t *state_label(const IpcMonitorStatus *ms, D2D1_COLOR_F *c)
{
    Theme *t = &g_ui->t;
    *c = t->text2;
    if (!ms) return L"Waiting";
    if (!ms->wallpaperId[0]) return L"No wallpaper";
    if (ms->failed) { *c = t->danger; return L"Error"; }
    switch (ms->state) {
    case RS_ACTIVE:     *c = t->success; return L"Active";
    case RS_OCCLUDED:   return L"Covered";
    case RS_SUSPENDED:  *c = t->warning; return L"Paused";
    case RS_RECOVERING: *c = t->warning; return L"Recovering";
    default:            return L"Stopped";
    }
}

static int cmp_recent(const void *a, const void *b)
{
    const WallpaperEntry *x = &g_app.cfg.items[*(const int *)a], *y = &g_app.cfg.items[*(const int *)b];
    return x->lastUsed > y->lastUsed ? -1 : x->lastUsed < y->lastUsed ? 1 : 0;
}

/* Library order other than custom (LIBSORT_*): sizes are read once per rebuild, only for the Size order. */
static int64_t *g_sizes;

static int64_t entry_size(const WallpaperEntry *e)
{
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (wallpaper_is_url(e->path) || !GetFileAttributesExW(e->path, GetFileExInfoStandard, &fa)) return -1;
    return (int64_t)fa.nFileSizeHigh << 32 | fa.nFileSizeLow;
}

static int cmp_sort(const void *a, const void *b)
{
    int ia = *(const int *)a, ib = *(const int *)b, r = 0;
    const WallpaperEntry *x = &g_app.cfg.items[ia], *y = &g_app.cfg.items[ib];
    switch (g_app.cfg.s.librarySort) {
    case LIBSORT_NAME:  r = _wcsicmp(x->name, y->name); break;
    case LIBSORT_ADDED: r = x->added > y->added ? -1 : x->added < y->added ? 1 : 0; break;   /* newest first */
    case LIBSORT_TYPE:  r = (int)x->type - (int)y->type; if (!r) r = _wcsicmp(x->name, y->name); break;
    case LIBSORT_SIZE:  if (g_sizes) r = g_sizes[ia] > g_sizes[ib] ? -1 : g_sizes[ia] < g_sizes[ib] ? 1 : 0; break;
    default: break;
    }
    return r ? r : ia - ib;
}

static int selected_count(void)
{
    int n = 0;
    for (int i = 0; i < g_app.cfg.count; i++) n += (g_app.cfg.items[i].uiMark & 1) != 0;
    return n;
}

static void select_clear(void)
{
    for (int i = 0; i < g_app.cfg.count; i++) g_app.cfg.items[i].uiMark &= ~1;
}

void pages_rebuild_view(void)
{
    Ui *u = g_ui;
    if (!u) return;
    if (u->motion == 0 && u->page == PAGE_LIBRARY && u->flowDrawnCount) {
        u->flowOldCount = u->flowDrawnCount;
        memcpy(u->flowOld, u->flowDrawn, sizeof(u->flowOld[0]) * (size_t)u->flowOldCount);
        u->flowT0 = time_ms();
        u->hoverBlockUntil = u->flowT0 + 380.0;
        ui_animate();
    }
    if (u->viewCap < g_app.cfg.count) {
        int *p = (int *)realloc(u->view, sizeof(int) * (size_t)SP_MAX(g_app.cfg.count, 16));
        if (!p) return;
        u->view = p;
        u->viewCap = SP_MAX(g_app.cfg.count, 16);
    }
    u->viewCount = 0;
    for (int i = 0; i < g_app.cfg.count; i++) {
        const WallpaperEntry *e = &g_app.cfg.items[i];
        if (u->filter == 1 && e->type != WP_IMAGE) continue;
        if (u->filter == 2 && e->type != WP_VIDEO) continue;
        if (u->filter == 3 && e->type != WP_HTML) continue;
        if (u->filter == 4 && !e->lastUsed) continue;
        if (u->filter == 5 && !(e->flags & WPFLAG_FAV)) continue;
        if (u->filter == 6 && !config_tag_has(e, u->coll)) continue;
        if (u->search[0] && !str_icontains(e->name, u->search) && !str_icontains(path_filename(e->path), u->search)) continue;
        u->view[u->viewCount++] = i;
    }
    if (u->filter == 4) qsort(u->view, (size_t)u->viewCount, sizeof(int), cmp_recent);
    else if (g_app.cfg.s.librarySort != LIBSORT_CUSTOM && u->viewCount > 1) {
        free(g_sizes);
        g_sizes = NULL;
        if (g_app.cfg.s.librarySort == LIBSORT_SIZE && (g_sizes = (int64_t *)calloc((size_t)g_app.cfg.count, sizeof(int64_t))))
            for (int i = 0; i < u->viewCount; i++) g_sizes[u->view[i]] = entry_size(&g_app.cfg.items[u->view[i]]);
        qsort(u->view, (size_t)u->viewCount, sizeof(int), cmp_sort);
    }
    if (u->target >= g_app.monCount) u->target = -1;
    for (int i = 0; i < u->viewCount; i++) g_app.cfg.items[u->view[i]].uiMark |= 16;   /* a filter or search hid them: */
    for (int i = 0; i < g_app.cfg.count; i++) {                                          /* no longer selected */
        WallpaperEntry *e = &g_app.cfg.items[i];
        if (!(e->uiMark & 16)) e->uiMark &= ~1;
        e->uiMark &= ~16;
    }
}

/* ================================================================ sidebar */

/* The Screen+ mark (an accent tile with a monitor) at any size: s = 1 is the sidebar's 30 DIPs. */
/* The logo: branding/icon.svg (the app icon) at `size` px, the same in every window. */
static void draw_mark(Ui *u, float x, float y, float size)
{
    D2D1_COLOR_F blue = u->t.accent, white = col(0xFFFFFF, 1.0f);   /* the icon's blue, or the accent chosen */
    blue.a = 1.0f;
    float k = size / 472.0f;                                    /* the icon's square is 472 units */
    static const float parts[][5] = {                           /* x y w h radius */
        { 0, 0, 472, 472, 118 }, { 76, 94, 320, 242, 58 }, { 112, 130, 248, 170, 34 },
        { 220, 141, 32, 148, 16 }, { 162, 199, 148, 32, 16 },  /* the plus */
        { 198, 317, 38, 75, 19 }, { 139, 360, 194, 38, 19 },   /* the stand */
    };
    for (int i = 0; i < (int)SP_COUNTOF(parts); i++)
        ui_rrect(rectf(x + parts[i][0] * k, y + parts[i][1] * k, parts[i][2] * k, parts[i][3] * k), parts[i][4] * k,
                 i == 0 || i == 2 ? blue : white);
}

static void draw_sidebar(Ui *u)
{
    Theme *t = &u->t;
    ui_fill(rectf(0, 0, SIDEBAR_W, u->h), t->sidebar);
    ui_line(SIDEBAR_W - 0.5f, 0, SIDEBAR_W - 0.5f, u->h, 1.0f, t->separator);

    /* brand */
    draw_mark(u, 24, 22, 30);
    ui_text(L"Screen+", u->fBrand, rectf(64, 22, 150, 30), t->text);

    static const wchar_t *labels[] = { L"Library", L"Displays", L"Customise", L"Store", L"Settings" };
    static const wchar_t icons[] = { GL_LIBRARY, GL_DISPLAY, GL_COLOR, GL_STORE, GL_SETTINGS };
    float navTarget = 84.0f + u->page * 44.0f;
    if (u->motion == 0 && u->navT0 > 0) {
        float p = (float)((time_ms() - u->navT0) / 220.0);
        u->navY = u->navFrom + (navTarget - u->navFrom) * ui_motion_curve(p, 1);
        if (p < 1.0f) ui_animate();
        else u->navT0 = 0;
    } else u->navY = navTarget;
    ui_rrect(rectf(12, u->navY, SIDEBAR_W - 24, 40), 10, t->navActive);
    float y = 84;
    for (int i = 0; i < PAGE_COUNT; i++) {
        int id = HIT_ID(HK_NAV, i);
        D2D1_RECT_F r = rectf(12, y, SIDEBAR_W - 24, 40);
        int sel = u->page == i, hot = ui_is_hot(id);
        if (!sel && hot) ui_rrect(r, 10, col_a(t->navActive, t->navActive.a * 0.55f));
        ui_icon(icons[i], u->fIcon, rectf(r.left + 10, y, 24, 40), sel ? t->accent : t->text2);
        ui_text(labels[i], sel ? u->fBodyB : u->fBody, rectf(r.left + 44, y, 150, 40), sel ? t->text : t->text2);
        ui_hit(id, r, 1, 1);
        ui_focus_ring(r, 10, id);
        y += 44;
    }

    /* engine status card */
    int sev = 0;
    const wchar_t *state = app_engine_state_text(&sev);
    if (wcscmp(u->statusText, state) != 0) {
        str_copy(u->statusText, SP_COUNTOF(u->statusText), state);
        u->statusAt = time_ms();
    }
    D2D1_COLOR_F dot = sev == 0 ? t->success : sev == 1 ? t->warning : sev == 2 ? t->warning : t->danger;
    if (u->motion == 0 && (sev != 0 || !g_app.haveStatus) && time_ms() - u->statusAt < 8000.0) {
        float phase = (float)fmod((time_ms() - u->statusAt) / 1600.0, 1.0);
        dot.a *= 0.45f + 0.55f * (1.0f - fabsf(2.0f * phase - 1.0f));
        ui_animate();
    }
    float ch = 70, cy = u->h - ch - 16;
    D2D1_RECT_F card = rectf(12, cy, SIDEBAR_W - 24, ch);
    ui_glass(card, 14, 0, 0);
    ui_circle(30, cy + 24, 4.5f, dot);
    ui_text(state, u->fSmallB, rectf(42, cy + 13, SIDEBAR_W - 70, 22), t->text);
    wchar_t line[128], mem[32];
    fmt_bytes(mem, SP_COUNTOF(mem), g_app.shellMem + g_app.engineMem);
    str_printf(line, SP_COUNTOF(line), L"CPU %.1f%% · RAM %ls", g_app.shellCpu + g_app.engineCpu, mem);
    ui_text(line, u->fSmall, rectf(24, cy + 38, SIDEBAR_W - 48, 18), t->text2);
}

/* ================================================================ shared page chrome */

static void draw_title(Ui *u, float x, const wchar_t *title, const wchar_t *subtitle)
{
    ui_text(title, u->fTitle, rectf(x, 16, 420, 42), u->t.text);
    if (subtitle) ui_text(subtitle, u->fSmall, rectf(x + 1, 56, 420, 18), u->t.text2);
}

static float draw_notice(Ui *u, float x, float y, float w)
{
    float target = g_app.notice[0] ? 44.0f : 0.0f;
    if (target != u->noticeTo) {
        u->noticeFrom = u->noticeH;
        u->noticeTo = target;
        u->noticeT0 = time_ms();
        if (target) {
            str_copy(u->noticeText, SP_COUNTOF(u->noticeText), g_app.notice);
            u->noticeKind = g_app.noticeKind;
        }
    }
    if (target && wcscmp(u->noticeText, g_app.notice) != 0) {
        str_copy(u->noticeText, SP_COUNTOF(u->noticeText), g_app.notice);
        u->noticeKind = g_app.noticeKind;
    }
    if (u->motion != 0) { u->noticeH = target; u->noticeT0 = 0; }
    else if (u->noticeT0 > 0) {
        float dur = target > u->noticeFrom ? 220.0f : 140.0f;
        float p = (float)((time_ms() - u->noticeT0) / dur);
        u->noticeH = u->noticeFrom + (target - u->noticeFrom) * ui_motion_curve(p, target ? 0 : 2);
        if (p < 1.0f) ui_animate();
        else u->noticeT0 = 0;
    }
    if (u->noticeH <= 0.01f) return 0.0f;
    Theme *t = &u->t;
    D2D1_COLOR_F c = u->noticeKind == NOTICE_ERROR ? t->danger : u->noticeKind == NOTICE_WARN ? t->warning : t->accent;
    wchar_t g = u->noticeKind == NOTICE_ERROR ? GL_ERROR : u->noticeKind == NOTICE_WARN ? GL_WARNING : GL_INFO;
    D2D1_RECT_F r = rectf(x, y, w, 44);
    int hot = u->tracking && in_rect(r, u->mx, u->my);
    app_notice_hover(hot);
    ui_push_clip(rectf(x, y, w, u->noticeH));
    ui_rrect(r, 12, col_a(c, t->dark ? 0.14f : 0.10f));
    ui_rrect_stroke(r, 12, 1, col_a(c, 0.35f));
    ui_icon(g, u->fIcon, rectf(x + 10, y, 28, 44), c);
    ui_text(u->noticeText, u->fBody, rectf(x + 44, y, w - 96, 44), t->text);
    if (u->noticeKind == NOTICE_INFO && g_app.noticeKind == NOTICE_INFO) {
        double left = g_app.noticeRemaining - (g_app.noticeHover ? 0.0 : time_ms() - g_app.noticeAt);
        float frac = (float)SP_CLAMP(left / 10000.0, 0.0, 1.0);
        ui_rrect(rectf(x, y + 42, w * frac, 2), 1, c);
        if (!g_app.noticeHover && frac > 0.0f && u->motion != 2) ui_animate();
    }
    if (u->noticeKind == NOTICE_ERROR && (g_app.engineGaveUp || g_app.engineError[0])) {
        float bw = ui_button_width(L"Restart renderer", 0);
        ui_button(HIT_ID(HK_RESTART_ENGINE, 1), rectf(x + w - 48 - bw, y + 6, bw, 32), L"Restart renderer", 0, BTN_SECONDARY);
    }
    ui_button(HIT_ID(HK_NOTICE_CLOSE, 0), rectf(x + w - 40, y + 6, 32, 32), NULL, GL_CLOSE, BTN_GHOST);
    ui_pop_clip();
    return u->noticeH + 12.0f * (u->noticeH / 44.0f);
}

/* The scrollbar: a thumb to drag, or a click on the track to jump there (HK_SCROLLBAR, data: the page;
 * pages_drag). Registered last, so it wins over the page under it. */
static float g_sbGrab = -1.0f;      /* where in the thumb it was taken, while dragging */

static void draw_scrollbar(Ui *u, D2D1_RECT_F view, int page)
{
    float vh = view.bottom - view.top, ch = u->contentH[page];
    if (ch <= vh + 1.0f) return;
    float th = SP_MAX(36.0f, vh * vh / ch), range = vh - th;
    float pos = range * SP_CLAMP(u->scroll[page] / (ch - vh), 0.0f, 1.0f);
    int id = HIT_ID(HK_SCROLLBAR, page), on = ui_is_hot(id) || u->pressed == id;
    float hp = ui_motion_hover(id, on);
    float bw = 4.0f + 4.0f * hp;
    ui_rrect(rectf(view.right - 6 - bw, view.top + pos + 2, bw, th - 4), bw * 0.5f,
             ui_motion_color(u->t.text3, u->t.text2, hp));
    ui_hit(id, rectf(view.right - 16, view.top, 16, vh), 0, 0);
}

static void scrollbar_drag(Ui *u, int page, float y, int start)
{
    float vh = u->viewH, ch = u->contentH[page];
    if (ch <= vh + 1.0f) return;
    float th = SP_MAX(36.0f, vh * vh / ch), range = SP_MAX(vh - th, 1.0f), maxScroll = ch - vh;
    float pos = range * SP_CLAMP(u->scroll[page] / maxScroll, 0.0f, 1.0f), top = u->viewTop + pos;
    if (start) g_sbGrab = y >= top && y <= top + th ? y - top : th * 0.5f;   /* on the track: centre the thumb there */
    float s = SP_CLAMP((y - u->viewTop - g_sbGrab) / range, 0.0f, 1.0f) * maxScroll;
    u->scroll[page] = u->scrollTarget[page] = s;
    ui_invalidate();
}

static void finish_scroll(Ui *u, int page, float contentBottom, float top)
{
    u->contentH[page] = contentBottom + u->scroll[page] - top;
    float maxScroll = SP_MAX(0.0f, u->contentH[page] - u->viewH);
    if (u->scrollTarget[page] > maxScroll) {
        u->scrollTarget[page] = maxScroll;
        ui_animate();
    }
}

/* ================================================================ library */

/* Import from a web link: the link button opens this panel above the library (url_import.c does the work). */
static struct {
    int     open;
    int     mode;               /* URLMODE_* */
    int     seen;               /* UrlImportState.finished already handled */
    wchar_t url[SP_MAX_PATH];
} urlp;

static float draw_url_panel(Ui *u, float x, float y, float w);

/* A search box (the Library's, the Store's): text holds what was typed; the engine draws it while editing. */
static void draw_search(Ui *u, D2D1_RECT_F r, int id, int clearId, const wchar_t *text, const wchar_t *hint)
{
    Theme *t = &u->t;
    int editing = u->textFocus == id;
    float focus = ui_motion_hover(id, editing);
    float bh = r.bottom - r.top;
    ui_rrect(r, 9, t->field);
    if (focus > 0.01f && u->motion == 0) {
        D2D1_RECT_F glow = { r.left - 2.0f, r.top - 2.0f, r.right + 2.0f, r.bottom + 2.0f };
        ui_rrect_stroke(glow, 11, 2.0f, col_a(t->accent, 0.18f * focus));
    }
    ui_rrect_stroke(r, 9, 1.0f + 0.5f * focus, ui_motion_color(t->border, t->accent, focus));
    ui_icon(GL_SEARCH, u->fIconS, rectf(r.left + 8, r.top, 22, bh), t->text3);
    float tx = r.left + 34, tw = r.right - r.left - 34 - (text[0] ? 32 : 10);
    if (!text[0] && !editing) ui_text(hint, u->fBody, rectf(tx, r.top, tw, bh), t->text3);
    else if (editing) {
        D2D1_RECT_F tr = rectf(tx, r.top + (bh - 20) * 0.5f, tw, 20);
        te_set_layout(u->fBody, tr);
        te_draw(tr, t->text, col_a(t->accent, 0.35f), t->accent, u->caretOn && GetForegroundWindow() == u->hwnd);
    } else {
        ui_text(text, u->fBody, rectf(tx, r.top, tw, bh), t->text);
    }
    ui_hit(id, r, 1, 2);
    if (text[0]) ui_button(clearId, rectf(r.right - 30, r.top + 4, 26, bh - 8), NULL, GL_CLOSE, BTN_GHOST);
}

static float draw_hero(Ui *u, float x, float y, float w)
{
    Theme *t = &u->t;
    float h = 236;
    D2D1_RECT_F card = rectf(x, y, w, h);
    ui_glass(card, 18, 0, 1);
    const wchar_t *mid = target_id();
    WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(mid));

    float ph = h - 32, pw = ph * 16.0f / 9.0f;
    if (pw > w * 0.46f) { pw = w * 0.46f; ph = pw * 9.0f / 16.0f; }
    D2D1_RECT_F prev = rectf(x + 16, y + (h - ph) * 0.5f, pw, ph);
    u->heroRect = prev;
    if (e) {
        float savedAlpha = u->alpha;
        if (u->ghost.active && wcscmp(u->ghost.id, e->id) == 0) {
            float p = (float)((time_ms() - u->ghost.t0 - 120.0) / 200.0);
            u->alpha *= ui_motion_curve(p, 0);
        } else if (u->heroFadeAt > 0 && u->motion != 2) {
            float p = (float)((time_ms() - u->heroFadeAt) / (u->motion == 1 ? 140.0 : 180.0));
            u->alpha *= ui_motion_curve(p, 0);
            if (p < 1.0f) ui_animate();
            else u->heroFadeAt = 0;
        }
        ui_draw_thumb(e, prev, 12, 1);
        u->alpha = savedAlpha;
    }
    else {
        ui_rrect(prev, 12, t->chip);
        ui_icon(GL_DISPLAY, u->fIconL, rectf(prev.left, prev.top, pw, ph - 18), t->text3);
        ui_text(L"No wallpaper", u->fCenter, rectf(prev.left, prev.top + ph * 0.5f + 14, pw, 20), t->text3);
    }
    ui_rrect_stroke(prev, 12, 1, t->border);

    float rx = prev.right + 26, rw = card.right - 22 - rx, ry = y + 22;
    wchar_t cap[96];
    int isSlide = g_app.cfg.s.slideshow && !g_app.cfg.s.schedule;
    if (mid) str_printf(cap, SP_COUNTOF(cap), L"NOW SHOWING%ls  ·  DISPLAY %d", isSlide ? L" (SLIDESHOW)" : L"", g_app.mons[u->target].index);
    else if (g_app.monCount > 1 && g_app.cfg.s.displayMode == DM_SPAN)
        str_printf(cap, SP_COUNTOF(cap), L"NOW SHOWING%ls  ·  SPANNED ACROSS %d DISPLAYS", isSlide ? L" (SLIDESHOW)" : L"", g_app.monCount);
    else str_printf(cap, SP_COUNTOF(cap), L"NOW SHOWING%ls  ·  %ls", isSlide ? L" (SLIDESHOW)" : L"", g_app.monCount > 1 ? L"ALL DISPLAYS" : L"DESKTOP");
    ui_text(cap, u->fCaption, rectf(rx, ry, rw, 16), t->text3);
    ry += 20;
    ui_text(e ? e->name : L"Choose a wallpaper from your library", u->fHeading, rectf(rx, ry, rw, 30), t->text);
    ry += 36;

    /* type badge + renderer detail from the engine */
    const IpcMonitorStatus *ms = NULL;
    for (int i = 0; e && i < (g_app.haveStatus ? g_app.status.monitorCount : 0); i++) {
        const IpcMonitorStatus *m = &g_app.status.monitors[i];
        if (wcscmp(m->wallpaperId, e->id) == 0 && (!mid || str_ieq(m->monitorId, mid) || wcscmp(m->monitorId, SP_SPAN_ID) == 0)) {
            ms = m;
            break;
        }
    }
    float bx = rx;
    if (e) {
        const wchar_t *tn = e->type == WP_VIDEO ? L"VIDEO" : e->type == WP_HTML ? L"HTML" : e->type == WP_APP ? L"APP" : L"IMAGE";
        float bw = ui_text_width(tn, u->fCenterS) + 18;
        ui_pill(rectf(bx, ry, bw, 22), tn, col_a(t->accent, 0.16f), t->accent);
        bx += bw + 10;
        D2D1_COLOR_F sc;
        const wchar_t *sl = state_label(ms, &sc);
        float sw = ui_text_width(sl, u->fCenterS) + 26;
        ui_pill(rectf(bx, ry, sw, 22), L"", col_a(sc, 0.14f), sc);
        ui_circle(bx + 11, ry + 11, 3.5f, sc);
        ui_text(sl, u->fCenterS, rectf(bx + 14, ry, sw - 16, 22), sc);
        bx += sw + 10;
    }
    if (ms && ms->error[0])
        ui_text(ms->error, u->fSmall, rectf(bx, ry, rx + rw - bx, 22), ms->failed ? t->danger : t->text2);
    else if (e)
        ui_text(e->path, u->fSmall, rectf(bx, ry, rx + rw - bx, 22), t->text3);
    ry += 38;

    /* target selector */
    float cx = rx;
    {
        float cw = ui_text_width(L"All displays", u->fCenter) + 28;
        ui_chip(HIT_ID(HK_TARGET, -1), rectf(cx, ry, cw, 30), L"All displays", u->target < 0);
        cx += cw + 8;
    }
    for (int i = 0; i < g_app.monCount && g_app.cfg.s.displayMode == DM_INDEPENDENT; i++) {
        wchar_t lbl[64];
        str_printf(lbl, SP_COUNTOF(lbl), L"%d  %.16ls", g_app.mons[i].index, g_app.mons[i].name);
        float cw = ui_text_width(lbl, u->fCenter) + 28;
        if (cx + cw > rx + rw) {
            str_printf(lbl, SP_COUNTOF(lbl), L"%d", g_app.mons[i].index);
            cw = 40;
        }
        ui_chip(HIT_ID(HK_TARGET, i), rectf(cx, ry, cw, 30), lbl, u->target == i);
        cx += cw + 8;
    }
    ry += 46;

    /* playback controls */
    int paused = g_app.cfg.s.paused;
    const wchar_t *pl = paused ? L"Resume" : L"Pause";
    float b1 = ui_button_width(pl, GL_PLAY);
    ui_button(HIT_ID(HK_PLAYPAUSE, 0), rectf(rx, ry, b1, 34), pl, paused ? GL_PLAY : GL_PAUSE, paused ? BTN_PRIMARY : BTN_SECONDARY);
    float ax = rx + b1 + 8;
    const wchar_t *al = g_app.cfg.s.audio ? L"Sound on" : L"Muted";
    float b2 = ui_button_width(al, GL_VOLUME);
    ui_button(HIT_ID(HK_AUDIO, 0), rectf(ax, ry, b2, 34), al, g_app.cfg.s.audio ? GL_VOLUME : GL_MUTE, BTN_SECONDARY);
    ax += b2 + 8;
    float b3 = ui_button_width(L"Restart", GL_REFRESH);
    ui_button(HIT_ID(HK_RESTART_CURRENT, 0), rectf(ax, ry, b3, 34), L"Restart", GL_REFRESH, BTN_SECONDARY);
    ax += b3 + 8;
    if (e && ax + 36 <= rx + rw) ui_button(HIT_ID(HK_REVEAL, 0), rectf(ax, ry, 36, 34), NULL, GL_OPEN, BTN_SECONDARY);
    return y + h;
}

static const wchar_t *const k_sortNames[LIBSORT_COUNT] = { L"Custom order", L"Name", L"Date added", L"Type", L"Size" };
static void draw_choice(Ui *u, int id, D2D1_RECT_F r, const wchar_t *text);

/* A new collection's name field (HK_COLL_TEXT, its own buffer): drawn while it is being typed into. */
static wchar_t g_collName[64];
static void draw_coll_field(Ui *u, D2D1_RECT_F r)
{
    Theme *t = &u->t;
    float bh = r.bottom - r.top;
    ui_rrect(r, 15, t->field);
    ui_rrect_stroke(r, 15, 1.5f, t->accent);
    D2D1_RECT_F tr = rectf(r.left + 14, r.top + (bh - 20) * 0.5f, r.right - r.left - 28, 20);
    if (!g_collName[0]) ui_text(L"Collection name", u->fBody, tr, t->text3);
    te_set_layout(u->fBody, tr);
    te_draw(tr, t->text, col_a(t->accent, 0.35f), t->accent, u->caretOn && GetForegroundWindow() == u->hwnd);
    ui_hit(HIT_ID(HK_COLL_TEXT, 0), r, 1, 2);
}

static void draw_filter_chip(Ui *u, int id, D2D1_RECT_F r, const wchar_t *label, int active, int pass)
{
    float hp = ui_motion_hover(id, ui_is_hot(id));
    float radius = (r.bottom - r.top) * 0.5f;
    if (!active && pass == 0) {
        ui_rrect(r, radius, ui_motion_color(u->t.chip, u->t.panelHover, hp));
        ui_rrect_stroke(r, radius, 1.0f, col_a(u->t.border, u->t.border.a * 0.8f));
    }
    if (pass == 0) return;
    ui_text(label, u->fCenter, r, active ? u->t.onAccent : ui_motion_color(u->t.text2, u->t.text, hp));
    ui_hit(id, r, 1, 1);
    ui_focus_ring(r, radius, id);
}

/* Filter chips (types, Recent, Favourites, then each collection), the sort menu and the count; while cards are
 * selected, the selection bar instead. */
static float draw_filters(Ui *u, float x, float y, float w)
{
    int nsel = selected_count();
    if (nsel) {
        wchar_t n[48];
        str_printf(n, SP_COUNTOF(n), L"%d selected", nsel);
        ui_text(n, u->fBodyB, rectf(x + 4, y, 140, 30), u->t.text);
        static const wchar_t *const labels[] = { L"Favourite", L"Collections", L"Remove", L"Select all" };
        static const int kinds[] = { SEL_FAV, SEL_COLL, SEL_REMOVE, SEL_ALL };
        static const wchar_t icons[] = { GL_STAR, GL_LIBRARY, GL_CLOSE, GL_CHECK };
        float bx = x + 140;
        for (int i = 0; i < 4; i++) {
            float bw = ui_button_width(labels[i], icons[i]);
            ui_button(HIT_ID(HK_SEL, kinds[i]), rectf(bx, y - 2, bw, 34), labels[i], icons[i], BTN_SECONDARY);
            bx += bw + 8;
        }
        float cw = ui_button_width(L"Done", 0);
        ui_button(HIT_ID(HK_SEL, SEL_CLEAR), rectf(x + w - cw, y - 2, cw, 34), L"Done", 0, BTN_PRIMARY);
        return y + 30;
    }
    float sw = ui_button_width(k_sortNames[g_app.cfg.s.librarySort], GL_SORT), right = x + w - sw - 80;
    wchar_t names[64][64];
    int nc = config_collections(&g_app.cfg, names, 64);
    float cx = x, rowY = y;
    D2D1_RECT_F selected = { 0 };
    int selectedId = 0;
    for (int i = 0; i < FILTER_CHIPS; i++) {
        const wchar_t *label = filter_label(i);
        float chipW = ui_text_width(label, u->fCenter) + 30;
        if (cx + chipW > right && cx > x) { cx = x; y += 38; }
        if (filter_on(u, i)) { selected = rectf(cx, y, chipW, 30); selectedId = HIT_ID(HK_FILTER, i); }
        cx += chipW + 8;
    }
    for (int k = 0; k < nc; k++) {
        if (str_ieq(names[k], GAMES_COLLECTION)) continue;   /* its own chip */
        float chipW = SP_MIN(ui_text_width(names[k], u->fCenter) + 30, 220.0f);
        if (cx + chipW > right && cx > x) { cx = x; y += 38; }
        if (u->filter == 6 && str_ieq(u->coll, names[k])) {
            selected = rectf(cx, y, chipW, 30); selectedId = HIT_ID(HK_COLL, k);
        }
        cx += chipW + 8;
    }
    if (selectedId) {
        if (!u->filterPillReady || u->motion != 0) {
            u->filterPill = selected;
            u->filterPillReady = 1;
            u->filterScrollLag = 0.0f;
        } else if (selectedId != u->filterPillId) {
            u->filterFrom = u->filterPill;
            u->filterPillAt = time_ms();
            u->filterScrollLag = 0.0f;
            ui_animate();
        } else {
            /* Keep the pill attached to the row, with at most 3 DIP of scroll follow-through. */
            float dx = selected.left - u->filterTo.left, dy = selected.top - u->filterTo.top;
            if (u->motion == 0 && fabsf(dy) > 0.1f) {
                u->filterScrollLag = SP_CLAMP(u->filterScrollLag - dy * 0.06f, -3.0f, 3.0f);
                ui_animate();
            }
            u->filterFrom.left += dx; u->filterFrom.right += dx;
            u->filterFrom.top += dy; u->filterFrom.bottom += dy;
            u->filterPill.left += dx; u->filterPill.right += dx;
            u->filterPill.top += dy; u->filterPill.bottom += dy;
            if (fabsf(selected.right - u->filterTo.right) > 0.5f ||
                fabsf(selected.bottom - u->filterTo.bottom) > 0.5f) {
                u->filterPill = selected;
                u->filterFrom = selected;
                u->filterPillAt = 0;
            }
        }
        u->filterPillId = selectedId;
        u->filterTo = selected;
        if (u->motion == 0 && u->filterPillAt > 0) {
            float p = ui_motion_curve((float)((time_ms() - u->filterPillAt) / 200.0), 1);
            u->filterPill.left = u->filterFrom.left + (selected.left - u->filterFrom.left) * p;
            u->filterPill.top = u->filterFrom.top + (selected.top - u->filterFrom.top) * p;
            u->filterPill.right = u->filterFrom.right + (selected.right - u->filterFrom.right) * p;
            u->filterPill.bottom = u->filterFrom.bottom + (selected.bottom - u->filterFrom.bottom) * p;
            if (p < 1.0f) ui_animate();
            else u->filterPillAt = 0;
        } else u->filterPill = selected;
    }
    for (int pass = 0; pass < 2; pass++) {
        cx = x;
        y = rowY;
        for (int i = 0; i < FILTER_CHIPS; i++) {
            const wchar_t *label = filter_label(i);
            float chipW = ui_text_width(label, u->fCenter) + 30;
            if (cx + chipW > right && cx > x) { cx = x; y += 38; }
            draw_filter_chip(u, HIT_ID(HK_FILTER, i), rectf(cx, y, chipW, 30), label, filter_on(u, i), pass);
            cx += chipW + 8;
        }
        for (int k = 0; k < nc; k++) {
            if (str_ieq(names[k], GAMES_COLLECTION)) continue;
            float chipW = SP_MIN(ui_text_width(names[k], u->fCenter) + 30, 220.0f);
            if (cx + chipW > right && cx > x) { cx = x; y += 38; }
            draw_filter_chip(u, HIT_ID(HK_COLL, k), rectf(cx, y, chipW, 30), names[k],
                             u->filter == 6 && str_ieq(u->coll, names[k]), pass);
            cx += chipW + 8;
        }
        if (pass == 0 && selectedId) {
            D2D1_RECT_F pill = u->filterPill;
            pill.top += u->filterScrollLag;
            pill.bottom += u->filterScrollLag;
            ui_rrect(pill, 15, u->t.accent);
        }
    }
    ui_button(HIT_ID(HK_SORT, 0), rectf(x + w - sw - 72, rowY - 2, sw, 34), k_sortNames[g_app.cfg.s.librarySort], GL_SORT,
              BTN_GHOST);
    if ((u->filter == 5 || u->filter == 6) && u->viewCount) {   /* a collection or the favourites: play them */
        const wchar_t *src = u->filter == 5 ? L"*" : u->coll;
        int playing = g_app.cfg.s.slideshow && !g_app.cfg.s.schedule && str_ieq(g_app.cfg.s.slideshowFrom, src);
        wchar_t every[24];
        str_printf(every, SP_COUNTOF(every), L"Every %d min", g_app.cfg.s.slideshowMin);
        float pw = ui_button_width(playing ? L"Stop" : L"Play", playing ? GL_PAUSE : GL_PLAY);
        float ew = ui_text_width(every, u->fBody) + 52;
        y += 42;
        ui_button(HIT_ID(HK_PLAY_SET, playing), rectf(x, y - 2, pw, 34), playing ? L"Stop" : L"Play",
                  playing ? GL_PAUSE : GL_PLAY, playing ? BTN_SECONDARY : BTN_PRIMARY);
        draw_choice(u, HIT_ID(HK_PLAY_EVERY, 0), rectf(x + pw + 8, y - 2, ew, 34), every);
        if (playing) ui_text(L"Playing as a slideshow", u->fSmall, rectf(x + pw + ew + 22, y - 2, 260, 34), u->t.text2);
    }
    wchar_t n[48];
    str_printf(n, SP_COUNTOF(n), L"%d of %d", u->viewCount, g_app.cfg.count);
    text_right(n, u->fSmall, x + w, rowY, 30, u->t.text3);
    return y + 30;
}

static void draw_card_name(Ui *u, int vi, const WallpaperEntry *e, D2D1_RECT_F nr);

static float card_selection(Ui *u, const WallpaperEntry *e, int current, double *currentAt)
{
    int selected = (e->uiMark & 1) != 0, slot = -1, oldest = 0;
    for (int i = 0; i < (int)SP_COUNTOF(u->cardMotion); i++) {
        if (u->cardMotion[i].id[0] && wcscmp(u->cardMotion[i].id, e->id) == 0) { slot = i; break; }
        if (!u->cardMotion[i].id[0]) oldest = i;
        else if (u->cardMotion[i].used < u->cardMotion[oldest].used) oldest = i;
    }
    if (slot < 0) {
        slot = oldest;
        str_copy(u->cardMotion[slot].id, SP_ID_LEN, e->id);
        u->cardMotion[slot].selection = (float)selected;
        u->cardMotion[slot].selected = selected;
        u->cardMotion[slot].current = current;
        u->cardMotion[slot].currentAt = 0;
    }
    u->cardMotion[slot].used = u->frame;
    if (u->cardMotion[slot].selected != selected) {
        u->cardMotion[slot].selected = selected;
        ui_animate();
    }
    if (u->cardMotion[slot].current != current) {
        u->cardMotion[slot].current = current;
        if (current) u->cardMotion[slot].currentAt = time_ms();
        ui_animate();
    }
    *currentAt = u->cardMotion[slot].currentAt;
    return u->motion == 0 ? u->cardMotion[slot].selection : (float)selected;
}

static void draw_card(Ui *u, int vi, const WallpaperEntry *e, D2D1_RECT_F r, float thumbH, int current)
{
    Theme *t = &u->t;
    int id = HIT_ID(HK_CARD, vi), hot = ui_is_hot(id);
    double currentAt = 0;
    float selection = card_selection(u, e, current, &currentAt);
    float hp = ui_motion_hover(id, hot || ui_is_hot(HIT_ID(HK_FAV, vi)) || ui_is_hot(HIT_ID(HK_NAME, vi)));
    /* hover lifts the card towards the pointer, a press sinks it, a drag picks it up */
    float scale = u->motion == 0 && u->cardDrag && u->pressed == id ? 1.05f :
                  u->motion == 0 ? 1.0f + hp * 0.025f - (u->pressId == id ? u->pressAmt * 0.04f : 0.0f) : 1.0f;
    float lift = u->motion == 0 && !(u->cardDrag && u->pressed == id) ? -hp * 4.0f : 0.0f;
    if (scale != 1.0f || lift != 0.0f) {
        float cx = (r.left + r.right) * 0.5f, cy = (r.top + r.bottom) * 0.5f;
        D2D1_MATRIX_3X2_F m = { scale, 0, 0, scale, cx * (1.0f - scale), cy * (1.0f - scale) + lift };
        ID2D1RenderTarget_SetTransform((ID2D1RenderTarget *)u->rt, &m);
        if (scale == 1.0f) scale = 1.0001f;   /* the transform is reset below */
    }
    ui_glass_amount(r, 14, hp, u->cardDrag && u->pressed == id ? 1.0f : hp);
    D2D1_RECT_F th = { r.left + 6, r.top + 6, r.right - 6, r.top + 6 + thumbH };
    ui_draw_thumb(e, th, 10, 0);
    if (u->ghost.active && wcscmp(u->ghost.id, e->id) == 0) {
        float p = (float)((time_ms() - u->ghost.t0) / 140.0);
        if (p < 1.0f) ui_rrect(th, 10, col(0x000000, 0.08f * (1.0f - p)));
    }
    if (e->missing) {
        ui_rrect(th, 10, t->scrim);
        ui_icon(GL_WARNING, u->fIcon, rectf(th.left, th.top, th.right - th.left, (th.bottom - th.top) - 14), col(0xFFFFFF, 1));
        ui_text(L"File not found", u->fCenter, rectf(th.left, (th.top + th.bottom) * 0.5f + 4, th.right - th.left, 20), col(0xFFFFFF, 0.9f));
    }
    int slides = (e->flags & WPFLAG_PPTX) != 0;
    const wchar_t *tn = slides ? L"SLIDES" : e->type == WP_VIDEO ? L"VIDEO" : e->type == WP_HTML ? L"HTML" : e->type == WP_APP ? L"APP" : L"IMAGE";
    float bw = ui_text_width(tn, u->fCenterS) + 34;
    D2D1_RECT_F b = { th.left + 8, th.bottom - 30, th.left + 8 + bw, th.bottom - 8 };
    ui_rrect(b, 11, col(0x000000, 0.48f));
    ui_icon(ui_type_icon(e->type)[0], u->fIconS, rectf(b.left + 6, b.top, 16, 22), col(0xFFFFFF, 0.95f));
    ui_text(tn, u->fCenterS, rectf(b.left + 20, b.top, bw - 24, 22), col(0xFFFFFF, 0.95f));
    if (current) {
        float cp = currentAt > 0 && u->motion == 0 ?
            ui_motion_curve((float)((time_ms() - currentAt) / 300.0), 0) : 1.0f;
        float size = 12.0f * (currentAt > 0 && cp < 1.0f ? 0.9f + 0.1f * cp + 0.04f * sinf(cp * 3.1415926f) : 1.0f);
        ui_circle(th.right - 18, th.top + 18, size, t->accent);
        ui_icon(GL_CHECK, u->fIconS, rectf(th.right - 30, th.top + 6, 24, 24), t->onAccent);
        ui_rrect_stroke(r, 14, 2, t->accent);
        if (cp < 1.0f) ui_animate();
    }
    if (selection > 0.01f) {                        /* selected: tinted, ringed, a tick top-left */
        ui_rrect(th, 10, col_a(t->accent, 0.28f * selection));
        ui_rrect_stroke(r, 14, 3, col_a(t->accent, selection));
        float tick = 12.0f * (0.8f + 0.2f * selection);
        ui_circle(th.left + 18, th.top + 18, tick, col_a(t->accent, selection));
        ui_icon(GL_CHECK, u->fIconS, rectf(th.left + 6, th.top + 6, 24, 24), col_a(t->onAccent, selection));
    } else if (selected_count()) {
        ui_circle(th.left + 18, th.top + 18, 11, col(0x000000, 0.22f));    /* an empty tick ring */
        ui_rrect_stroke(rectf(th.left + 7, th.top + 7, 22, 22), 11, 1.5f, col(0xFFFFFF, 0.92f));
    }
    int fav = (e->flags & WPFLAG_FAV) != 0, starId = HIT_ID(HK_FAV, vi), starHot = ui_is_hot(starId);
    D2D1_RECT_F sr = { th.right - 36, th.bottom - 34, th.right - 8, th.bottom - 6 };
    if (fav || hot || starHot || ui_is_hot(HIT_ID(HK_NAME, vi))) {   /* the star: always when a favourite, else on hover */
        float starScale = 1.0f;
        if (u->motion == 0 && u->starAt > 0 && wcscmp(u->starId, e->id) == 0) {
            float p = (float)((time_ms() - u->starAt) / (u->starOn ? 180.0 : 120.0));
            if (p < 1.0f) {
                starScale = u->starOn ? (p < 0.35f ? 1.0f - 0.14f * (p / 0.35f) :
                            0.86f + 0.18f * ui_motion_curve((p - 0.35f) / 0.65f, 0)) :
                            1.0f - 0.12f * (1.0f - p);
                ui_animate();
            }
            if (p < 1.33f && u->starOn) {
                float ring = SP_CLAMP(p / 1.33f, 0.0f, 1.0f);
                ui_circle((sr.left + sr.right) * 0.5f, (sr.top + sr.bottom) * 0.5f, 15.0f + 3.0f * ring,
                          col_a(t->accent, 0.12f * (1.0f - ring)));
            }
        }
        float scx = (sr.left + sr.right) * 0.5f, scy = (sr.top + sr.bottom) * 0.5f;
        ui_circle(scx, scy, 14, col(0x000000, starHot ? 0.62f : 0.48f));
        D2D1_RECT_F starRect = rectf(scx - 14.0f * starScale, scy - 14.0f * starScale,
                                    28.0f * starScale, 28.0f * starScale);
        ui_icon(fav ? GL_STAR_ON : GL_STAR, u->fIconS, starRect, fav ? col(0xFFC83D, 1.0f) : col(0xFFFFFF, starHot ? 1.0f : 0.85f));
    }
    wchar_t meta[96], ext[16];
    str_copy(ext, SP_COUNTOF(ext), path_ext(e->path)[0] ? path_ext(e->path) + 1 : L"file");
    CharUpperW(ext);
    if (str_istarts(e->path, L"magnet:")) {
        str_printf(meta, SP_COUNTOF(meta), L"%ls · %.*ls", L"Stream", 7, L"Torrent");     /* no host to show */
    } else if (wallpaper_is_url(e->path)) {        /* a live page or a stream: where it comes from */
        const wchar_t *host = wcsstr(e->path, L"://") + 3;
        if (str_istarts(host, L"www.")) host += 4;
        str_printf(meta, SP_COUNTOF(meta), L"%ls · %.*ls", e->type == WP_VIDEO ? L"Stream" : L"HTML",
                   (int)SP_MIN(wcscspn(host, L"/?#:"), 60), host);
    } else if (slides) str_printf(meta, SP_COUNTOF(meta), L"PowerPoint · %d s a slide", entry_slide_sec(e));
    else if (e->type == WP_HTML) str_printf(meta, SP_COUNTOF(meta), L"HTML · %ls", path_filename(e->path));
    else str_printf(meta, SP_COUNTOF(meta), L"%ls · %ls", wallpaper_type_name(e->type), ext);
    ui_text(meta, u->fSmall, rectf(r.left + 12, th.bottom + 28, r.right - r.left - 24, 16), t->text3);
    ui_hit(id, r, 1, 1);
    ui_focus_ring(r, 14, id);

    /* the name is its own hit, registered after the card's so it wins: double-click renames */
    draw_card_name(u, vi, e, rectf(r.left + 12, th.bottom + 8, r.right - r.left - 24, 20));
    ui_hit(HIT_ID(HK_NAME, vi), rectf(r.left + 10, th.bottom + 6, r.right - r.left - 20, 24), 0, 2);
    ui_hit(starId, sr, 0, 1);                      /* after the card's, so a click on it stars instead of applying */
    if (scale != 1.0f) {
        D2D1_MATRIX_3X2_F identity = { 1, 0, 0, 1, 0, 0 };
        ID2D1RenderTarget_SetTransform((ID2D1RenderTarget *)u->rt, &identity);
    }
}

/* ---- drag to select: from empty space in the Library, a rectangle selects the cards it touches (Ctrl or Shift
 * keeps the selection there was); a click on empty space without dragging clears the selection.
 * Content coordinates (scroll added), so it holds while the page scrolls. */
static struct { int on, moved; float x0, y0, x1, y1; } mq;

static void draw_marquee(Ui *u)
{
    if (!mq.on || !mq.moved) return;
    float s = u->scroll[PAGE_LIBRARY];
    D2D1_RECT_F r = { SP_MIN(mq.x0, mq.x1), SP_MIN(mq.y0, mq.y1) - s, SP_MAX(mq.x0, mq.x1), SP_MAX(mq.y0, mq.y1) - s };
    ui_rrect(r, 4, col_a(u->t.accent, 0.16f));
    ui_rrect_stroke(r, 4, 1, col_a(u->t.accent, 0.8f));
}

static void marquee_apply(Ui *u)
{
    float l = SP_MIN(mq.x0, mq.x1), rr = SP_MAX(mq.x0, mq.x1), t = SP_MIN(mq.y0, mq.y1), b = SP_MAX(mq.y0, mq.y1);
    for (int i = 0; i < u->viewCount; i++) {
        WallpaperEntry *e = &g_app.cfg.items[u->view[i]];
        int c = i % SP_MAX(u->cols, 1), row = i / SP_MAX(u->cols, 1);
        float cl = u->gridX + c * u->colW, ct = u->gridY + row * u->rowH;
        float cr = cl + u->colW - 18.0f, cb = ct + u->rowH - 18.0f;   /* the cards, not the gaps between them */
        int in = cl < rr && cr > l && ct < b && cb > t;
        e->uiMark = (e->uiMark & ~1) | (((e->uiMark & 4) || in) ? 1 : 0);
    }
}

int pages_marquee_begin(float x, float y)
{
    Ui *u = g_ui;
    if (u->page != PAGE_LIBRARY || x <= SIDEBAR_W) return 0;
    int keep = GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_SHIFT) < 0;
    for (int i = 0; i < g_app.cfg.count; i++) {
        WallpaperEntry *e = &g_app.cfg.items[i];
        e->uiMark = (e->uiMark & ~4) | (keep && (e->uiMark & 1) ? 4 : 0);
    }
    mq.on = 1;
    mq.moved = 0;
    mq.x0 = mq.x1 = x;
    mq.y0 = mq.y1 = y + u->scroll[PAGE_LIBRARY];
    return 1;
}

void pages_marquee_move(float x, float y)
{
    Ui *u = g_ui;
    if (!mq.on) return;
    mq.x1 = x;
    mq.y1 = y + u->scroll[PAGE_LIBRARY];
    if (!mq.moved && fabsf(mq.x1 - mq.x0) + fabsf(mq.y1 - mq.y0) < 6.0f) return;
    mq.moved = 1;
    if (u->viewCount && u->cols > 0) marquee_apply(u);
    float maxScroll = SP_MAX(0.0f, u->contentH[PAGE_LIBRARY] - u->viewH);   /* past the edge: scroll along */
    if (y > u->h - 24 || y < u->viewTop + 24) {
        float d = y > u->h - 24 ? 24.0f : -24.0f;
        u->scrollTarget[PAGE_LIBRARY] = SP_CLAMP(u->scrollTarget[PAGE_LIBRARY] + d, 0.0f, maxScroll);
        ui_animate();
    }
    ui_invalidate();
}

int pages_marquee_active(void) { return mq.on; }

void pages_marquee_end(void)
{
    if (!mq.on) return;
    if (!mq.moved) select_clear();                 /* a click on empty space */
    for (int i = 0; i < g_app.cfg.count; i++) g_app.cfg.items[i].uiMark &= ~4;
    mq.on = 0;
    ui_invalidate();
}

static float draw_grid(Ui *u, float x, float y, float w)
{
    float gap = 18, minW = 210;
    int cols = SP_MAX(1, (int)((w + gap) / (minW + gap)));
    u->cols = cols;
    float cw = (w - gap * (cols - 1)) / cols, thumbH = (cw - 12) * 9.0f / 16.0f, ch = thumbH + 12 + 48;
    u->gridY = y + u->scroll[PAGE_LIBRARY];
    u->rowH = ch + gap;
    u->gridX = x;
    u->colW = cw + gap;
    const wchar_t *cur = app_wallpaper_for(target_id());
    u->flowDrawnCount = 0;
    float flowP = u->flowT0 > 0 ? (float)((time_ms() - u->flowT0) / 340.0) : 1.0f;
    int flowing = u->motion == 0 && flowP < 1.0f;
    if (flowing) ui_animate();
    else u->flowT0 = 0;
    int dragged = u->cardDrag ? HIT_DATA(u->pressed) : -1;
    D2D1_RECT_F dragRect = { 0 };
    const WallpaperEntry *dragEntry = NULL;
    for (int i = 0; i < u->viewCount; i++) {
        int c = i % cols, row = i / cols;
        D2D1_RECT_F r = rectf(x + c * (cw + gap), y + row * (ch + gap), cw, ch);
        const WallpaperEntry *e = &g_app.cfg.items[u->view[i]];
        float cardAlpha = 1.0f;
        if (flowing) {
            int old = -1;
            for (int j = 0; j < u->flowOldCount; j++)
                if (wcscmp(u->flowOld[j].id, e->id) == 0) { old = j; break; }
            if (old >= 0) {
                float p = ui_motion_curve(flowP, 1);
                D2D1_RECT_F from = u->flowOld[old].r;
                r.left = from.left + (r.left - from.left) * p;
                r.top = from.top + (r.top - from.top) * p;
                r.right = r.left + cw;
                r.bottom = r.top + ch;
            } else {
                /* new cards rise in one after another, row by row */
                float p = ui_motion_curve((flowP * 340.0f - SP_MIN(i, 12) * 26.0f) / 340.0f, 0);
                r.top += (1.0f - p) * 22.0f;
                r.bottom += (1.0f - p) * 22.0f;
                cardAlpha = p;
            }
        }
        if (r.bottom < u->viewTop - 8 || r.top > u->h + 8) continue;     /* culled */
        if (u->flowDrawnCount < UI_MAX_HITS) {
            str_copy(u->flowDrawn[u->flowDrawnCount].id, SP_ID_LEN, e->id);
            u->flowDrawn[u->flowDrawnCount++].r = r;
        }
        if (i == dragged) {
            ui_rrect(r, 14, col_a(u->t.accent, 0.10f));
            ui_rrect_stroke(r, 14, 1.0f, col_a(u->t.accent, 0.35f));
            dragRect = u->pressedRect;
            dragEntry = e;
            continue;
        }
        float savedAlpha = u->alpha;
        u->alpha *= cardAlpha;
        draw_card(u, i, e, r, thumbH, wcscmp(e->id, cur) == 0);
        u->alpha = savedAlpha;
    }
    if (dragEntry && !u->cardAway) {
        float dx = u->mx - u->pressX, dy = u->my - u->pressY;
        dragRect.left += dx; dragRect.right += dx;
        dragRect.top += dy; dragRect.bottom += dy;
        draw_card(u, dragged, dragEntry, dragRect, thumbH, wcscmp(dragEntry->id, cur) == 0);
        float gx = (dragRect.right - dragRect.left) * 0.025f, gy = (dragRect.bottom - dragRect.top) * 0.025f;  /* 1.05 lift */
        u->dragDrawn = (D2D1_RECT_F){ dragRect.left - gx, dragRect.top - gy, dragRect.right + gx, dragRect.bottom + gy };
    }
    int rows = (u->viewCount + cols - 1) / cols;
    return y + rows * (ch + gap) - gap;
}

static float draw_empty(Ui *u, float x, float y, float w, int noResults)
{
    Theme *t = &u->t;
    float h = 170.0f;
    D2D1_RECT_F r = rectf(x, y, w, h);
    ui_glass(r, 18, 0, 0);
    ui_icon(noResults ? GL_SEARCH : GL_LIBRARY, u->fIconL, rectf(x, y + 22, w, 50), noResults ? t->text3 : t->accent);
    const wchar_t *title = noResults ? L"No matching wallpapers" : L"Your library is empty";
    float tw = ui_text_width(title, u->fHeading);
    ui_text(title, u->fHeading, rectf(x + (w - tw) * 0.5f, y + 76, tw + 4, 30), t->text);
    if (noResults) {
        float bw = ui_button_width(L"Clear search", 0);
        ui_button(HIT_ID(HK_SEARCH_CLEAR, 1), rectf(x + (w - bw) * 0.5f, y + 118, bw, 34), L"Clear search", 0, BTN_SECONDARY);
        return y + h;
    }
    float b1 = ui_button_width(L"Import files", GL_ADD), b2 = ui_button_width(L"Wallpaper folder", GL_FOLDER);
    float bx = x + (w - b1 - b2 - 10) * 0.5f;
    if (!u->emptyPulseAt && !g_app.uiReadyMs && u->motion == 0) u->emptyPulseAt = time_ms();
    if (u->emptyPulseAt > 0 && u->motion == 0) {
        double elapsed = time_ms() - u->emptyPulseAt;
        if (elapsed < 2400.0) {
            float phase = (float)fmod(elapsed / 1200.0, 1.0);
            float grow = 6.0f * phase;
            D2D1_RECT_F halo = rectf(bx - grow, y + 116 - grow, b1 + grow * 2, 36 + grow * 2);
            ui_rrect_stroke(halo, 9 + grow, 2, col_a(t->accent, 0.25f * (1.0f - phase)));
            ui_animate();
        }
    }
    ui_button(HIT_ID(HK_IMPORT, 1), rectf(bx, y + 116, b1, 36), L"Import files", GL_ADD, BTN_PRIMARY);
    ui_button(HIT_ID(HK_IMPORT_FOLDER, 1), rectf(bx + b1 + 10, y + 116, b2, 36), L"Wallpaper folder", GL_FOLDER, BTN_SECONDARY);
    return y + h;
}

static int games_busy(void)
{
    GamesState st;
    games_get(&st);
    return st.busy;
}

/* The Games chip with no games yet (or while they download): one button in the middle that fetches them. */
static float draw_games(Ui *u, float x, float y, float w)
{
    Theme *t = &u->t;
    GamesState st;
    games_get(&st);
    float h = 190.0f;
    D2D1_RECT_F r = rectf(x, y, w, h);
    ui_glass(r, 18, 0, 0);
    ui_icon(GL_PLAY, u->fIconL, rectf(x, y + 22, w, 50), t->accent);
    const wchar_t *title = st.busy ? L"Getting your games" : L"Games you play on the desktop";
    float tw = ui_text_width(title, u->fHeading);
    ui_text(title, u->fHeading, rectf(x + (w - tw) * 0.5f, y + 76, tw + 4, 30), t->text);
    const wchar_t *line = st.busy ? st.text : st.text[0] ? st.text : L"Mouse, Space, Enter and the arrow keys, while the desktop is focused";
    float lw = SP_MIN(ui_text_width(line, u->fSmall) + 4, w - 32);
    ui_text(line, u->fSmall, rectf(x + (w - lw) * 0.5f, y + 106, lw, 22), t->text2);
    if (st.busy) {
        float bw = SP_MIN(320.0f, w - 64), bx = x + (w - bw) * 0.5f, by = y + 146;
        ui_rrect(rectf(bx, by, bw, 6), 3, col_a(t->text, 0.12f));
        if (st.percent >= 0) ui_rrect(rectf(bx, by, bw * st.percent / 100.0f, 6), 3, t->accent);
        else {
            float p = (float)fmod(time_ms() / 1400.0, 1.0);
            ui_rrect(rectf(bx + (bw - bw * 0.3f) * p, by, bw * 0.3f, 6), 3, t->accent);
            ui_animate();
        }
        return y + h;
    }
    float bw = ui_button_width(L"Download games", GL_DOWNLOAD);
    ui_button(HIT_ID(HK_GAMES, 0), rectf(x + (w - bw) * 0.5f, y + 138, bw, 36), L"Download games", GL_DOWNLOAD, BTN_PRIMARY);
    return y + h;
}

static void draw_library(Ui *u, float cx, float cw)
{
    float x = cx + PAD, w = cw - PAD * 2;
    wchar_t sub[64];
    str_printf(sub, SP_COUNTOF(sub), L"%d wallpaper%ls", g_app.cfg.count, g_app.cfg.count == 1 ? L"" : L"s");
    draw_title(u, x, L"Library", sub);
    float by = 24, bh = 34, bx = x + w;
    float iw = ui_button_width(L"Import", GL_ADD);
    bx -= iw;
    ui_button(HIT_ID(HK_IMPORT, 0), rectf(bx, by, iw, bh), L"Import", GL_ADD, BTN_PRIMARY);
    bx -= 8 + 36;
    ui_button(HIT_ID(HK_IMPORT_FOLDER, 0), rectf(bx, by, 36, bh), NULL, GL_FOLDER, BTN_SECONDARY);
    if (g_app.cfg.s.urlImport) {
        bx -= 8 + 36;
        ui_button(HIT_ID(HK_URL, 0), rectf(bx, by, 36, bh), NULL, GL_LINK, urlp.open ? BTN_PRIMARY : BTN_SECONDARY);
    }
    float sw = SP_MIN(260.0f, w * 0.34f);
    bx -= 12 + sw;
    draw_search(u, rectf(bx, by, sw, bh), HIT_ID(HK_SEARCH, 0), HIT_ID(HK_SEARCH_CLEAR, 0), u->search, L"Search wallpapers");

    float top = 88;
    top += draw_url_panel(u, x, top, w);
    top += draw_notice(u, x, top, w);
    D2D1_RECT_F view = { cx, top, cx + cw, u->h };
    u->viewTop = top;
    u->viewH = u->h - top;
    ui_push_clip(view);
    float y = top + 6 - u->scroll[PAGE_LIBRARY];
    y = draw_hero(u, x, y, w);
    y += 24;
    y = draw_filters(u, x, y, w);
    y += 16;
    if (filter_on(u, FILTER_CHIPS - 1) && (!u->viewCount || games_busy())) y = draw_games(u, x, y, w);
    else if (!g_app.cfg.count) y = draw_empty(u, x, y, w, 0);
    else if (!u->viewCount) y = draw_empty(u, x, y, w, 1);
    else y = draw_grid(u, x, y, w);
    y += 28;
    draw_marquee(u);
    ui_pop_clip();
    finish_scroll(u, PAGE_LIBRARY, y, top);
    draw_scrollbar(u, view, PAGE_LIBRARY);
}

static void draw_collection_dialog(Ui *u)
{
    if (u->page != PAGE_LIBRARY || u->textFocus != HIT_ID(HK_COLL_TEXT, 0)) return;
    u->hitCount = 0; /* the dialog owns input while it is open */
    ui_fill(rectf(0, 0, u->w, u->h), col(0x000000, 0.52f));
    ui_hit(HIT_ID(HK_COLL_CANCEL, 0), rectf(0, 0, u->w, u->h), 0, 0);
    float w = 440.0f, h = 222.0f;
    float x = SIDEBAR_W + (u->w - SIDEBAR_W - w) * 0.5f;
    float y = (u->h - h) * 0.5f;
    D2D1_RECT_F panel = rectf(x, y, w, h);
    ui_rrect(rectf(x, y + 8, w, h), 18, col(0x000000, u->t.dark ? 0.34f : 0.18f));
    ui_rrect(panel, 18, col(u->t.dark ? 0x29292D : 0xFFFFFF, 1.0f));
    ui_rrect_stroke(panel, 18, 1, u->t.dark ? col(0xFFFFFF, 0.16f) : col(0x000000, 0.08f));
    ui_hit(HIT_ID(HK_COLL_PANEL, 0), panel, 0, 0);
    ui_text(L"New collection", u->fTitle, rectf(x + 24, y + 18, w - 48, 32), u->t.text);
    wchar_t sub[80];
    int n = 0;
    for (int i = 0; i < g_app.cfg.count; i++) n += (g_app.cfg.items[i].uiMark & 2) != 0;
    str_printf(sub, SP_COUNTOF(sub), L"Add %d selected wallpaper%ls", n, n == 1 ? L"" : L"s");
    ui_text(sub, u->fSmall, rectf(x + 24, y + 53, w - 48, 22), u->t.text2);
    draw_coll_field(u, rectf(x + 24, y + 86, w - 48, 40));
    float cancelW = ui_button_width(L"Cancel", 0), createW = ui_button_width(L"Create", GL_ADD);
    float right = x + w - 24;
    ui_button(HIT_ID(HK_COLL_CANCEL, 1), rectf(right - createW - 10 - cancelW, y + 155, cancelW, 36),
              L"Cancel", 0, BTN_SECONDARY);
    ui_button(HIT_ID(HK_COLL_SAVE, 0), rectf(right - createW, y + 155, createW, 36),
              L"Create", GL_ADD, BTN_PRIMARY);
}

/* ================================================================ archive preview
 * A dropped or opened .spf/.spp shows what it holds (type, size, link, depth model, Customise settings and
 * recordings) before anything reaches the library. The archive is read on a worker (file_format.c). */

static FormatPreviewJob *g_preview;
static float g_previewScroll, g_previewMax;

void pages_preview_open(const wchar_t *file)
{
    if (g_preview) sp_preview_close(g_preview, FALSE);
    g_preview = sp_preview_start(file);
    g_previewScroll = g_previewMax = 0;
    if (!g_preview) app_notice(NOTICE_WARN, L"Could not open '%ls'.", path_filename(file));
    if (g_ui && HIT_KIND(g_ui->textFocus) == HK_COLL_TEXT) pages_text_end(0);
    ui_invalidate();
}

static void preview_close(BOOL import)
{
    FormatPreviewJob *j = g_preview;
    g_preview = NULL;
    sp_preview_close(j, import);
    ui_invalidate();
}

static const FormatPreview *preview_ready(void)
{
    return g_preview && InterlockedCompareExchange(&g_preview->ready, 0, 0) ? g_preview->preview : NULL;
}

int pages_preview_key(UINT vk)
{
    if (!g_preview) return 0;
    const FormatPreview *p = preview_ready();
    if (vk == VK_ESCAPE) preview_close(FALSE);
    else if (vk == VK_RETURN && p && p->ok) preview_close(TRUE);
    return 1;                                     /* the dialog owns the keyboard while it is open */
}

int pages_preview_wheel(int delta)
{
    if (!g_preview) return 0;
    g_previewScroll = SP_CLAMP(g_previewScroll - delta / 120.0f * 56.0f, 0.0f, g_previewMax);
    ui_invalidate();
    return 1;
}

/* one wallpaper: its picture, then label/value rows; returns the height it takes */
static float preview_item(Ui *u, const FormatItem *it, float x, float y, float w, int large, float clipTop, float clipBottom)
{
    Theme *t = &u->t;
    float tw = large ? SP_MIN(300.0f, w * 0.42f) : 136.0f, th = tw * 9.0f / 16.0f;
    float rx = x + tw + 20, rw = w - tw - 20, ry = y, lw = large ? 150.0f : 136.0f;
    int visible = y + 600 > clipTop && y < clipBottom;
    if (visible) {
        if (it->ok) ui_draw_thumb(&it->e, rectf(x, y, tw, th), 10, large);
        else {
            ui_rrect(rectf(x, y, tw, th), 10, t->chip);
            ui_icon(GL_WARNING, u->fIcon, rectf(x, y, tw, th), t->text3);
        }
    }
    if (!large) {
        if (visible) ui_text(it->ok ? it->e.name : L"Damaged item", u->fBodyB, rectf(rx, ry, rw, 24), t->text);
        ry += 28;
    }
    if (!it->ok) {
        if (visible) ui_text(L"This wallpaper can't be read and will be skipped.", u->fSmall, rectf(rx, ry, rw, 20), t->text2);
        return SP_MAX(th, ry + 20 - y);
    }
    wchar_t rows[16][2][200];
    int n = sp_preview_rows(it, rows, 16);
    for (int i = 0; i < n; i++) {
        float h = SP_MAX(20.0f, ui_text_height(rows[i][1], u->fSmall, rw - lw));
        if (ry + h > clipTop && ry < clipBottom) {
            ui_text(rows[i][0], u->fSmall, rectf(rx, ry, lw, 20), t->text3);
            ui_text(rows[i][1], u->fSmall, rectf(rx + lw, ry, rw - lw, h), t->text);
        }
        ry += h + 7;
    }
    return SP_MAX(th, ry - y);
}

static void draw_preview(Ui *u)
{
    if (!g_preview) return;
    Theme *t = &u->t;
    u->hitCount = 0;                              /* the dialog owns input while it is open */
    ui_fill(rectf(0, 0, u->w, u->h), col(0x000000, 0.52f));
    ui_hit(HIT_ID(HK_PREVIEW_CANCEL, 0), rectf(0, 0, u->w, u->h), 0, 0);
    float w = SP_MIN(780.0f, u->w - 48.0f), h = SP_MIN(620.0f, u->h - 48.0f);
    float x = SP_MAX(24.0f, SIDEBAR_W + (u->w - SIDEBAR_W - w) * 0.5f);
    if (x + w > u->w - 24.0f) x = (u->w - w) * 0.5f;
    float y = (u->h - h) * 0.5f;
    D2D1_RECT_F panel = rectf(x, y, w, h);
    ui_rrect(rectf(x, y + 8, w, h), 18, col(0x000000, t->dark ? 0.34f : 0.18f));
    ui_rrect(panel, 18, col(t->dark ? 0x29292D : 0xFFFFFF, 1.0f));
    ui_rrect_stroke(panel, 18, 1, t->dark ? col(0xFFFFFF, 0.16f) : col(0x000000, 0.08f));
    ui_hit(HIT_ID(HK_PREVIEW_PANEL, 0), panel, 0, 0);

    const FormatPreview *p = preview_ready();
    int playlist = str_ieq(path_ext(g_preview->file), L".spp");
    wchar_t size[32], sub[SP_MAX_PATH + 96];
    if (g_preview->bytes >= 1024LL * 1024 * 1024) str_printf(size, SP_COUNTOF(size), L"%.1f GB", g_preview->bytes / 1073741824.0);
    else if (g_preview->bytes >= 1024 * 1024) str_printf(size, SP_COUNTOF(size), L"%.1f MB", g_preview->bytes / 1048576.0);
    else str_printf(size, SP_COUNTOF(size), L"%d KB", (int)SP_MAX(1, (g_preview->bytes + 1023) / 1024));
    str_printf(sub, SP_COUNTOF(sub), L"%ls · %ls", path_filename(g_preview->file), size);
    if (p && playlist && p->count) {
        wchar_t more[96];
        if (p->minutes > 0) str_printf(more, SP_COUNTOF(more), L" · %d wallpaper%ls · slideshow every %d min", p->count,
                                       p->count == 1 ? L"" : L"s", p->minutes);
        else str_printf(more, SP_COUNTOF(more), L" · %d wallpaper%ls", p->count, p->count == 1 ? L"" : L"s");
        str_cat(sub, SP_COUNTOF(sub), more);
    }
    float px = x + 28, pw = w - 56;
    ui_text(playlist ? L"SCREEN+ COLLECTION" : L"SCREEN+ WALLPAPER", u->fCaption, rectf(px, y + 22, pw, 18), t->text3);
    ui_text(p && p->name[0] ? p->name : path_filename(g_preview->file), u->fTitle, rectf(px, y + 42, pw, 34), t->text);
    ui_text(sub, u->fSmall, rectf(px, y + 78, pw, 20), t->text2);

    float top = y + 114, bottom = y + h - 76;
    ui_fill(rectf(px, top - 8, pw, 1), t->separator);
    ui_push_clip(rectf(x + 1, top, w - 2, bottom - top));
    float cy = top + 10 - g_previewScroll;
    if (!p) {
        ui_text(L"Reading…", u->fBody, rectf(px, top + 24, pw, 24), t->text2);
    } else if (!p->ok) {
        ui_icon(GL_WARNING, u->fIcon, rectf(px, top + 20, 28, 28), t->warning);
        ui_text(L"This file can't be opened. It may be damaged, or made by a newer Screen+.", u->fBody,
                rectf(px + 38, top + 22, pw - 38, 48), t->text);
        cy += 60;
    } else if (!playlist) {
        cy += preview_item(u, &p->items[0], px, cy, pw, 1, top, bottom);
    } else {
        for (int i = 0; i < p->count; i++) {
            if (i) { if (cy > top && cy < bottom) ui_fill(rectf(px, cy - 9, pw, 1), t->separator); }
            cy += preview_item(u, &p->items[i], px, cy, pw, 0, top, bottom) + 18;
        }
    }
    ui_pop_clip();
    float contentH = cy + g_previewScroll - top;
    g_previewMax = SP_MAX(0.0f, contentH - (bottom - top));
    if (g_previewScroll > g_previewMax) g_previewScroll = g_previewMax;
    if (g_previewMax > 0) {                       /* a thin bar: there is more below */
        float track = bottom - top - 8, bar = SP_MAX(28.0f, track * (bottom - top) / contentH);
        float by = top + 4 + (track - bar) * (g_previewScroll / g_previewMax);
        ui_rrect(rectf(x + w - 10, by, 4, bar), 2, col_a(t->text, 0.25f));
    }
    ui_fill(rectf(px, bottom + 8, pw, 1), t->separator);

    wchar_t add[48];
    if (p && playlist && p->ok > 1) str_printf(add, SP_COUNTOF(add), L"Add %d to library", p->ok);
    else str_copy(add, SP_COUNTOF(add), L"Add to library");
    float cancelW = ui_button_width(L"Cancel", 0), addW = ui_button_width(add, GL_ADD), right = x + w - 28;
    float by = y + h - 56;
    ui_button(HIT_ID(HK_PREVIEW_CANCEL, 1), rectf(right - addW - 10 - cancelW, by, cancelW, 36), L"Cancel", 0, BTN_SECONDARY);
    ui_button(HIT_ID(HK_PREVIEW_ADD, 0), rectf(right - addW, by, addW, 36), add, GL_ADD,
              p && p->ok ? BTN_PRIMARY : BTN_SECONDARY);
    if (p && p->ok && playlist && p->ok < p->count)
        ui_text(L"Damaged items will be skipped.", u->fSmall, rectf(px, by + 8, pw - addW - cancelW - 30, 20), t->text3);
}

/* ================================================================ store */

/* MotionBGS wallpapers (store.c reads the site). The search box has its own buffer and searches as you type,
 * once typing pauses (TM_STORE); Enter searches at once. */
static struct {
    wchar_t text[96];
} storep;

static D2D1_RECT_F hit_rect(int id);
static void draw_choice(Ui *u, int id, D2D1_RECT_F r, const wchar_t *text);

static void store_query_changed(void)
{
    if (g_ui) SetTimer(g_ui->hwnd, TM_STORE, 250, NULL);
}

void pages_store_timer(void)
{
    Ui *u = g_ui;
    if (u) KillTimer(u->hwnd, TM_STORE);
    if (store_search(storep.text) && u) u->scrollTarget[PAGE_STORE] = u->scroll[PAGE_STORE] = 0.0f;
    ui_invalidate();
}

void pages_store_search_open(void)
{
    Ui *u = g_ui;
    int id = HIT_ID(HK_STORE_TEXT, 0);
    if (u->textFocus != id) {
        if (u->textFocus) pages_text_end(1);
        u->textFocus = u->focus = id;
        u->searchFocus = 0;
        te_open(storep.text, SP_COUNTOF(storep.text), (int)wcslen(storep.text), 0, NULL, store_query_changed);
    }
    u->caretOn = 1;                      /* clicked again while typing: the caret keeps blinking */
    SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL);
    ui_invalidate();
}

typedef struct StoreGrid {
    int   cols;
    float gap, cw, thumbH, ch;
} StoreGrid;

static StoreGrid store_grid(float w)
{
    StoreGrid g;
    g.gap = 18;
    g.cols = SP_MAX(1, (int)((w + g.gap) / (210 + g.gap)));
    g.cw = (w - g.gap * (g.cols - 1)) / g.cols;
    g.thumbH = (g.cw - 12) * 9.0f / 16.0f;
    g.ch = g.thumbH + 100;               /* name, resolution, Download, and the button's 10 px inset below it */
    return g;
}

static D2D1_RECT_F store_cell(const StoreGrid *g, float x, float y, int i)
{
    return rectf(x + (i % g->cols) * (g->cw + g->gap), y + (i / g->cols) * (g->ch + g->gap), g->cw, g->ch);
}

static void draw_store_card(Ui *u, const StoreItem *it, int i, D2D1_RECT_F r, float thumbH)
{
    Theme *t = &u->t;
    int id = HIT_ID(HK_STORE_CARD, i), hot = ui_is_hot(id);
    float hp = ui_motion_hover(id, hot);
    ui_glass_amount(r, 14, hp, hp);
    D2D1_RECT_F th = { r.left + 6, r.top + 6, r.right - 6, r.top + 6 + thumbH };
    WallpaperEntry e;
    if (store_preview_entry(i, &e)) ui_draw_thumb(&e, th, 10, 0);
    else {
        ui_rrect(th, 10, t->chip);
        if (it->preview == STORE_FAILED) ui_icon(GL_PHOTO, u->fIcon, th, t->text3);
    }
    {   /* a live wallpaper or a still picture, and its quality */
        const wchar_t *label = it->badge[0] ? it->badge : it->kind == SKIND_LIVE ? L"LIVE" : L"PHOTO";
        float bw = ui_text_width(label, u->fCenterS) + 34;
        D2D1_RECT_F b = { th.left + 8, th.bottom - 30, th.left + 8 + bw, th.bottom - 8 };
        ui_rrect(b, 11, col(0x000000, 0.48f));
        ui_icon(it->kind == SKIND_LIVE ? GL_VIDEO : GL_PHOTO, u->fIconS, rectf(b.left + 6, b.top, 16, 22), col(0xFFFFFF, 0.95f));
        ui_text(label, u->fCenterS, rectf(b.left + 20, b.top, bw - 24, 22), col(0xFFFFFF, 0.95f));
    }
    if (hot) {                           /* the preview opens the wallpaper's page */
        ui_circle(th.right - 20, th.top + 20, 14, col(0x000000, 0.48f));
        ui_icon(GL_OPEN, u->fIconS, rectf(th.right - 34, th.top + 6, 28, 28), col(0xFFFFFF, 0.95f));
    }
    ui_hit(id, th, 1, 1);
    ui_focus_ring(th, 10, id);
    ui_text(it->title, u->fBodyB, rectf(r.left + 12, th.bottom + 8, r.right - r.left - 24, 20), t->text);

    wchar_t meta[128], res[48] = L"";            /* where it is from, and what is known of its file */
    const StoreVariant *v = store_best(it);
    int rw = it->w, rh = it->h;
    float mb = v && v->mb > 0 ? v->mb : it->mb;
    if (v && (int64_t)v->w * v->h > (int64_t)rw * rh) {
        rw = v->w;
        rh = v->h;
    }
    if (rw > 0 && mb > 0) str_printf(res, SP_COUNTOF(res), L" · %d × %d · %.1f MB", rw, rh, mb);
    else if (rw > 0) str_printf(res, SP_COUNTOF(res), L" · %d × %d", rw, rh);
    str_printf(meta, SP_COUNTOF(meta), L"%ls%ls", store_source_name(it->source), res);
    ui_text(meta, u->fSmall, rectf(r.left + 12, th.bottom + 28, r.right - r.left - 24, 16), t->text3);

    int pct, style = BTN_SECONDARY;
    int dlState = store_dl_state(i, &pct);
    wchar_t label[40], icon = 0;
    switch (dlState) {
    case STOREDL_WAIT:
        str_copy(label, SP_COUNTOF(label), it->detail == STORE_READY ? L"Queued" : L"Preparing…");
        break;
    case STOREDL_RUNNING:
        if (pct >= 0) str_printf(label, SP_COUNTOF(label), L"Downloading %d%%", pct);
        else str_copy(label, SP_COUNTOF(label), L"Downloading…");
        break;
    case STOREDL_DONE:
        str_copy(label, SP_COUNTOF(label), L"In library");
        icon = GL_CHECK;
        style = BTN_GHOST;
        break;
    case STOREDL_FAILED:
        str_copy(label, SP_COUNTOF(label), L"Try again");
        icon = GL_REFRESH;
        break;
    case STOREDL_SITE:                   /* the site hands its files out only on its own page */
        str_printf(label, SP_COUNTOF(label), L"Open on %ls", store_source_name(it->source));
        icon = GL_OPEN;
        break;
    default:
        str_copy(label, SP_COUNTOF(label), L"Download");
        icon = GL_DOWNLOAD;
        style = BTN_PRIMARY;
        break;
    }
    if (dlState == STOREDL_RUNNING && pct >= 0) {
        int slot = -1, oldest = 0;
        for (int j = 0; j < (int)SP_COUNTOF(u->storeFill); j++) {
            if (u->storeFill[j].id == i + 1) { slot = j; break; }
            if (!u->storeFill[j].id) oldest = j;
            else if (u->storeFill[j].used < u->storeFill[oldest].used) oldest = j;
        }
        if (slot < 0) { slot = oldest; u->storeFill[slot].id = i + 1; u->storeFill[slot].value = 0.0f; }
        float target = SP_CLAMP(pct / 100.0f, 0.0f, 1.0f);
        u->storeFill[slot].target = target;
        double now = time_ms();
        float dt = (float)SP_CLAMP(now - u->storeFill[slot].lastAt, 0.0, 50.0) / 1000.0f;
        if (u->motion == 2) u->storeFill[slot].value = target;
        else u->storeFill[slot].value += (target - u->storeFill[slot].value) * SP_MIN(1.0f, dt / 0.20f);
        u->storeFill[slot].lastAt = now;
        u->storeFill[slot].used = u->frame;
        u->progressId = HIT_ID(HK_STORE_DL, i);
        u->progressFill = u->storeFill[slot].value;
        if (fabsf(target - u->progressFill) > 0.002f) ui_animate();
    }
    ui_button(HIT_ID(HK_STORE_DL, i), rectf(r.left + 10, th.bottom + 52, r.right - r.left - 20, 32), label, icon, style);
    u->progressId = 0;
}

static float draw_store_grid(Ui *u, const StoreState *s, float x, float y, float w)
{
    StoreGrid g = store_grid(w);
    float ahead = u->viewH;              /* previews load a screen before their cards scroll in */
    int pw = (int)((g.cw - 12) * u->scale);
    /* the newest request is served first: the cards near the screen go in, then those on it, top left last */
    for (int pass = 0; pass < 2; pass++) {
        for (int k = s->viewCount - 1; k >= 0; k--) {
            D2D1_RECT_F r = store_cell(&g, x, y, k);
            int seen = r.bottom >= u->viewTop - 8 && r.top <= u->h + 8, i = s->view[k];
            if (seen != pass || r.bottom < u->viewTop - ahead || r.top > u->h + ahead) continue;
            store_want(i, pw, seen);
            if (seen) draw_store_card(u, &s->items[i], i, r, g.thumbH);
        }
    }
    int rows = (s->viewCount + g.cols - 1) / g.cols;
    return y + rows * (g.ch + g.gap) - g.gap;
}

static float draw_store_skeleton(Ui *u, float x, float y, float w)
{
    if (!u->storeSkeletonAt) u->storeSkeletonAt = time_ms();
    Theme *t = &u->t;
    StoreGrid g = store_grid(w);
    double elapsed = time_ms() - u->storeSkeletonAt;
    for (int i = 0; i < g.cols * 2; i++) {
        D2D1_RECT_F r = store_cell(&g, x, y, i);
        ui_glass(r, 14, 0, 0);
        D2D1_RECT_F block = rectf(r.left + 6, r.top + 6, g.cw - 12, g.thumbH);
        ui_rrect(block, 10, t->chip);
        if (u->motion == 0 && elapsed < 8000.0) {
            float phase = fmodf((float)elapsed / 1200.0f, 1.0f);
            float sx = block.left - 120.0f + phase * (g.cw + 120.0f);
            ui_push_clip(block);
            ui_fill(rectf(sx, block.top, 40, g.thumbH), col(0xFFFFFF, 0.025f));
            ui_fill(rectf(sx + 40, block.top, 40, g.thumbH), col(0xFFFFFF, 0.08f));
            ui_fill(rectf(sx + 80, block.top, 40, g.thumbH), col(0xFFFFFF, 0.025f));
            ui_pop_clip();
            ui_animate();
        }
        ui_rrect(rectf(r.left + 12, r.top + g.thumbH + 18, g.cw * 0.55f, 10), 5, t->chip);
        ui_rrect(rectf(r.left + 12, r.top + g.thumbH + 38, g.cw * 0.35f, 8), 4, t->chip);
        ui_rrect(rectf(r.left + 10, r.top + g.thumbH + 58, g.cw - 20, 32), 8, t->chip);
    }
    return y + 2 * (g.ch + g.gap) - g.gap;
}

static float draw_store_panel(Ui *u, float x, float y, float w, wchar_t glyph, D2D1_COLOR_F gc, const wchar_t *title,
                              const wchar_t *text, int buttonId, const wchar_t *button)
{
    Theme *t = &u->t;
    /* grows with the message, if there is one */
    float textH = text ? ui_text_height(text, u->fWrapC, w * 0.7f) + 14.0f : 0.0f, h = 170.0f + textH;
    ui_glass(rectf(x, y, w, h), 18, 0, 0);
    ui_icon(glyph, u->fIconL, rectf(x, y + 22, w, 50), gc);
    float tw = SP_MIN(ui_text_width(title, u->fHeading), w - 24);
    ui_text(title, u->fHeading, rectf(x + (w - tw) * 0.5f, y + 76, tw + 4, 30), t->text);
    if (text) ui_text(text, u->fWrapC, rectf(x + w * 0.15f, y + 110, w * 0.7f, textH), t->text2);
    float bw = ui_button_width(button, 0);
    ui_button(buttonId, rectf(x + (w - bw) * 0.5f, y + 118 + textH, bw, 34), button, 0, BTN_SECONDARY);
    return y + h;
}

static void draw_store(Ui *u, float cx, float cw)
{
    Theme *t = &u->t;
    float x = cx + PAD, w = cw - PAD * 2;
    store_open();
    const StoreState *s = store_get();
    if (s->viewCount || (!s->loading && !s->more)) u->storeSkeletonAt = 0;
    static const wchar_t *const captions[SF_COUNT] = { L"Category", L"Resolution", L"Sort by", L"Type", L"Site" };
    const wchar_t *names[32];
    int sites = store_filter_names(SF_SOURCE, names, SP_COUNTOF(names)) - 1;
    wchar_t sub[200];
    if (s->loading && !s->viewCount) str_copy(sub, SP_COUNTOF(sub), L"Loading…");
    else if (!s->query[0]) str_printf(sub, SP_COUNTOF(sub), L"Wallpapers from %d sites", sites);
    else str_printf(sub, SP_COUNTOF(sub), L"%d%ls result%ls for '%.60ls'", s->viewCount, s->more ? L"+" : L"",
                    s->viewCount == 1 && !s->more ? L"" : L"s", s->query);
    draw_title(u, x, L"Store", sub);
    draw_search(u, rectf(x, 86, w, 38), HIT_ID(HK_STORE_TEXT, 0), HIT_ID(HK_STORE_CLEAR, 0), storep.text,
                L"Search wallpapers");
    float fw = (w - 12.0f * (SF_COUNT - 1)) / SF_COUNT;
    for (int f = 0; f < SF_COUNT; f++) {
        int n = store_filter_names(f, names, SP_COUNTOF(names)), v = s->filter[f];
        float fx = x + f * (fw + 12.0f);
        ui_text(captions[f], u->fSmall, rectf(fx + 2, 134, fw - 4, 18), t->text2);
        draw_choice(u, HIT_ID(HK_STORE_FILTER, f), rectf(fx, 154, fw, 36), v >= 0 && v < n ? names[v] : L"");
    }

    float top = 204;
    top += draw_notice(u, x, top, w);
    if (s->notice[0]) {                        /* the adult filter isn't ready yet: previews wait */
        ui_text(s->notice, u->fSmall, rectf(x + 2, top, w - 4, 20), t->text2);
        top += 26;
    }
    D2D1_RECT_F view = { cx, top, cx + cw, u->h };
    u->viewTop = top;
    u->viewH = u->h - top;
    ui_push_clip(view);
    float y = top + 6 - u->scroll[PAGE_STORE], end = y;
    int filtered = s->filter[SF_CATEGORY] || s->filter[SF_RES] || s->filter[SF_KIND] || s->filter[SF_SOURCE];
    if (s->viewCount) {
        y = end = draw_store_grid(u, s, x, y, w);
        if (s->loading) {
            ui_text(L"Loading…", u->fCenter, rectf(x, y + 16, w, 24), t->text3);
            y += 44;
        }
    } else if (s->loading || s->more) {
        y = draw_store_skeleton(u, x, y, w);
    } else if (s->failed) {
        y = draw_store_panel(u, x, y, w, GL_ERROR, t->danger, L"Couldn't reach the wallpaper sites", s->error,
                             HIT_ID(HK_STORE_RETRY, 0), L"Try again");
    } else if (s->query[0]) {
        wchar_t title[160];
        str_printf(title, SP_COUNTOF(title), L"No results for '%.50ls'", s->query);
        y = draw_store_panel(u, x, y, w, GL_SEARCH, t->text3, title, NULL, HIT_ID(HK_STORE_CLEAR, 1), L"Clear search");
    } else if (filtered) {
        y = draw_store_panel(u, x, y, w, GL_SEARCH, t->text3, L"Nothing matches these filters", NULL,
                             HIT_ID(HK_STORE_CLEAR, 2), L"Reset filters");
    } else {
        y = draw_store_panel(u, x, y, w, GL_STORE, t->text3, L"No wallpapers found", NULL, HIT_ID(HK_STORE_RETRY, 0), L"Try again");
    }
    y += 28;
    ui_pop_clip();
    finish_scroll(u, PAGE_STORE, y, top);
    draw_scrollbar(u, view, PAGE_STORE);
    if (end < u->h + u->viewH * 1.5f) store_more();   /* the next pages are in before the end is reached */
}

/* a filter's choices in a menu under its field (Customise's choice fields do the same) */
static void store_filter_menu(int which)
{
    Ui *u = g_ui;
    const wchar_t *names[32];
    int n = store_filter_names(which, names, SP_COUNTOF(names)), cur = store_get()->filter[which];
    HMENU m = n > 0 ? CreatePopupMenu() : NULL;
    if (!m) return;
    for (int i = 0; i < n; i++) AppendMenuW(m, MF_STRING | (i == cur ? MF_CHECKED : 0), (UINT_PTR)i + 1, names[i]);
    D2D1_RECT_F r = hit_rect(HIT_ID(HK_STORE_FILTER, which));
    POINT p = { (LONG)(r.left * u->scale), (LONG)((r.bottom + 4.0f) * u->scale) };
    ClientToScreen(u->hwnd, &p);
    UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, u->hwnd, NULL);
    DestroyMenu(m);
    if (cmd && (int)cmd - 1 != cur) {
        store_set_filter(which, (int)cmd - 1);
        u->scrollTarget[PAGE_STORE] = u->scroll[PAGE_STORE] = 0.0f;
    }
}

/* the Download button's tooltip: what the page offers, or how to stop it */
static const wchar_t *store_dl_tip(int i)
{
    static wchar_t tip[200];
    const StoreState *s = store_get();
    if (i < 0 || i >= s->count) return NULL;
    int st = store_dl_state(i, NULL);
    if (st == STOREDL_RUNNING || st == STOREDL_WAIT) return L"Cancel";
    const StoreItem *it = &s->items[i];
    if (st == STOREDL_SITE) return L"Opens in your browser";
    if (!it->varCount) return NULL;
    str_copy(tip, SP_COUNTOF(tip), L"Available:");
    for (int k = 0; k < it->varCount; k++) {
        wchar_t one[48];
        str_printf(one, SP_COUNTOF(one), L"%ls %d × %d%ls", k ? L"," : L"", it->var[k].w, it->var[k].h,
                   strcmp(it->var[k].key, "gif") == 0 ? L" GIF" : L"");
        str_cat(tip, SP_COUNTOF(tip), one);
    }
    return tip;
}

/* ================================================================ displays */

static void row_label(Ui *u, float x, float y, float w, const wchar_t *label, const wchar_t *desc);

/* Segmented control (Appearance style). data: hit data per option (NULL: its index). */
static void segmented(Ui *u, float x, float y, int kind, const wchar_t *const *opts, int n, int sel, float segW,
                      const int *data)
{
    Theme *t = &u->t;
    int slot = -1;
    for (int i = 0; i < (int)SP_COUNTOF(u->segment); i++) {
        if (u->segment[i].kind == kind) { slot = i; break; }
        if (slot < 0 && !u->segment[i].kind) slot = i;
    }
    if (slot < 0) slot = 0;
    if (!u->segment[slot].kind) {
        u->segment[slot].kind = kind;
        u->segment[slot].pos = (float)sel;
        u->segment[slot].to = sel;
    }
    int none = sel < 0;                         /* nothing chosen: no pill, and the last one is kept to slide from */
    if (none) sel = u->segment[slot].to;
    if (u->segment[slot].to != sel) {
        u->segment[slot].from = u->segment[slot].pos;
        u->segment[slot].to = sel;
        u->segment[slot].t0 = time_ms();
    }
    if (u->motion == 0 && u->segment[slot].t0 > 0) {
        float p = (float)((time_ms() - u->segment[slot].t0) / 200.0);
        u->segment[slot].pos = u->segment[slot].from + (sel - u->segment[slot].from) * ui_motion_curve(p, 1);
        if (p < 1.0f) ui_animate();
        else u->segment[slot].t0 = 0;
    } else u->segment[slot].pos = (float)sel;
    ui_rrect(rectf(x - 3, y - 3, segW * n + 6, 38), 10, t->chip);
    D2D1_RECT_F pill = rectf(x + u->segment[slot].pos * segW, y, segW, 32);
    if (!none) {
        ui_rrect(pill, 8, t->dark ? col(0xFFFFFF, 0.14f) : col(0xFFFFFF, 1.0f));
        ui_rrect_stroke(pill, 8, 1, t->border);
    }
    for (int i = 0; i < n; i++) {
        int id = HIT_ID(kind, data ? data[i] : i), on = !none && i == sel;
        D2D1_RECT_F r = rectf(x + i * segW, y, segW, 32);
        if (!on && ui_is_hot(id)) {
            ui_rrect(r, 8, col_a(t->chip, t->chip.a * 1.5f));
        }
        ui_text(opts[i], u->fCenter, r, on ? t->text : t->text2);
        ui_hit(id, r, 1, 1);
        ui_focus_ring(r, 8, id);
    }
}

static void draw_layout(Ui *u, float x, float y, float w, float h)
{
    Theme *t = &u->t;
    ui_glass(rectf(x, y, w, h), 18, 0, 0);
    if (!g_app.monCount) return;
    int span = g_app.cfg.s.displayMode == DM_SPAN && g_app.monCount > 1;
    WallpaperEntry *spanE = span ? config_find(&g_app.cfg, app_wallpaper_for(NULL)) : NULL;
    RECT b = g_app.mons[0].rect;
    for (int i = 1; i < g_app.monCount; i++) UnionRect(&b, &b, &g_app.mons[i].rect);
    float bw = (float)(b.right - b.left), bh = (float)(b.bottom - b.top);
    float s = SP_MIN((w - 64) / bw, (h - 56) / bh);
    float ox = x + (w - bw * s) * 0.5f, oy = y + (h - bh * s) * 0.5f;
    for (int i = 0; i < g_app.monCount; i++) {
        const MonitorInfo *m = &g_app.mons[i];
        D2D1_RECT_F r = { ox + (m->rect.left - b.left) * s + 3, oy + (m->rect.top - b.top) * s + 3,
                          ox + (m->rect.right - b.left) * s - 3, oy + (m->rect.bottom - b.top) * s - 3 };
        int id = HIT_ID(HK_MONITOR, i), sel = u->target == i, hot = ui_is_hot(id);
        WallpaperEntry *e = config_find(&g_app.cfg, config_assignment(&g_app.cfg, m->id));
        if (spanE) {                     /* each display shows its own part of the one picture */
            ui_push_clip(r);
            ui_draw_thumb(spanE, rectf(ox, oy, bw * s, bh * s), 0, 1);
            ui_pop_clip();
        } else if (e) ui_draw_thumb(e, r, 8, 0);
        else ui_rrect(r, 8, t->chip);
        ui_rrect_stroke(r, 8, sel ? 2.5f : 1.0f, sel ? t->accent : (hot ? t->text3 : t->border));
        wchar_t num[8];
        str_printf(num, SP_COUNTOF(num), L"%d", m->index);
        ui_circle(r.left + 20, r.bottom - 20, 12, sel ? t->accent : col(0x000000, 0.55f));
        ui_text(num, u->fCenterS, rectf(r.left + 8, r.bottom - 32, 24, 24), col(0xFFFFFF, 1));
        ui_hit(id, r, 1, 1);
        ui_focus_ring(r, 8, id);
    }
}

static void draw_displays(Ui *u, float cx, float cw)
{
    Theme *t = &u->t;
    float x = cx + PAD, w = cw - PAD * 2;
    wchar_t sub[32];
    str_printf(sub, SP_COUNTOF(sub), L"%d display%ls", g_app.monCount, g_app.monCount == 1 ? L"" : L"s");
    draw_title(u, x, L"Displays", sub);
    float top = 88;
    top += draw_notice(u, x, top, w);
    D2D1_RECT_F view = { cx, top, cx + cw, u->h };
    u->viewTop = top;
    u->viewH = u->h - top;
    ui_push_clip(view);
    float y = top + 6 - u->scroll[PAGE_DISPLAYS];
    DisplayMode dm = g_app.cfg.s.displayMode;
    draw_layout(u, x, y, w, 230);
    if (g_app.monCount) {
        float bw = ui_button_width(L"Identify", 0);
        ui_button(HIT_ID(HK_IDENTIFY, 0), rectf(x + w - 14 - bw, y + 12, bw, 32), L"Identify", 0, BTN_SECONDARY);
    }
    y += 230 + 14;
    {
        static const wchar_t *modes[] = { L"Independent", L"Duplicate", L"Span" };
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 3 * 112 - 40, L"Arrangement", NULL);
        segmented(u, x + w - 18 - 3 * 112, y + 15, HK_DISPMODE, modes, 3, (int)dm, 112, NULL);
        y += 62 + 22;
    }
    for (int i = 0; i < g_app.monCount; i++) {
        const MonitorInfo *m = &g_app.mons[i];
        const IpcMonitorStatus *ms = app_monitor_status(m->id);
        int override = config_has_override(&g_app.cfg, m->id);
        WallpaperEntry *e = config_find(&g_app.cfg, config_assignment(&g_app.cfg, m->id));
        int hasErr = ms && ms->failed && ms->error[0];
        float rh = hasErr ? 104.0f : 84.0f;
        D2D1_RECT_F r = rectf(x, y, w, rh);
        ui_glass(r, 16, u->target == i, 0);
        if (u->target == i) ui_rrect_stroke(r, 16, 1.5f, col_a(t->accent, 0.8f));
        wchar_t num[8];
        str_printf(num, SP_COUNTOF(num), L"%d", m->index);
        ui_circle(x + 34, y + 42, 17, u->target == i ? t->accent : t->chip);
        ui_text(num, u->fCenter, rectf(x + 17, y + 25, 34, 34), u->target == i ? t->onAccent : t->text);
        ui_text(m->name, u->fBodyB, rectf(x + 66, y + 18, 260, 22), t->text);
        wchar_t det[128];
        long mw = m->rect.right - m->rect.left, mh = m->rect.bottom - m->rect.top;
        str_printf(det, SP_COUNTOF(det), L"%ld × %ld · %u Hz · %u%%%ls", mw, mh, m->refreshHz, m->dpi * 100 / 96,
                   m->primary ? L" · Primary" : L"");
        ui_text(det, u->fSmall, rectf(x + 66, y + 42, SP_MAX(260.0f, w * 0.38f - 70), 20), t->text2);

        float mx = x + SP_MAX(330.0f, w * 0.38f);
        D2D1_RECT_F th = rectf(mx, y + 18, 85, 48);
        if (e) ui_draw_thumb(e, th, 8, 0);
        else ui_rrect(th, 8, t->chip);
        ui_text(e ? e->name : L"No wallpaper", u->fBody, rectf(mx + 98, y + 18, w * 0.24f, 22), t->text);
        D2D1_COLOR_F sc;
        const wchar_t *sl = state_label(ms, &sc);
        wchar_t st[64];
        str_printf(st, SP_COUNTOF(st), L"%ls · %ls", sl, override ? L"custom" : dm == DM_SPAN && g_app.monCount > 1 ? L"part of the span"
                                                           : dm == DM_DUPLICATE ? L"duplicated" : L"uses default");
        ui_circle(mx + 103, y + 52, 3.5f, sc);
        ui_text(st, u->fSmall, rectf(mx + 112, y + 42, w * 0.24f, 20), t->text2);

        float bx = x + w - 16;
        float b1 = ui_button_width(L"Choose…", 0);
        bx -= b1;
        if (dm == DM_INDEPENDENT) ui_button(HIT_ID(HK_CHANGE, i), rectf(bx, y + 25, b1, 34), L"Choose…", 0, BTN_SECONDARY);
        if (override) {
            float b2 = ui_button_width(L"Use default", 0);
            bx -= b2 + 8;
            ui_button(HIT_ID(HK_USE_DEFAULT, i), rectf(bx, y + 25, b2, 34), L"Use default", 0, BTN_GHOST);
        }
        if (hasErr) ui_text(ms->error, u->fSmall, rectf(x + 66, y + 74, w - 90, 20), t->danger);
        ui_hit(HIT_ID(HK_MONITOR, i), r, 0, 0);
        y += rh + 12;
    }
    y += 16;
    ui_pop_clip();
    finish_scroll(u, PAGE_DISPLAYS, y, top);
    draw_scrollbar(u, view, PAGE_DISPLAYS);
}

/* ================================================================ settings */

static void draw_choice(Ui *u, int id, D2D1_RECT_F r, const wchar_t *text);

static float section(Ui *u, float x, float y, const wchar_t *title)
{
    ui_text(title, u->fCaption, rectf(x + 4, y, 300, 18), u->t.text3);
    return y + 24;
}

static void row_label(Ui *u, float x, float y, float w, const wchar_t *label, const wchar_t *desc)
{
    /* a label alone sits in the middle of its 62 DIP row */
    ui_text(label, u->fBody, rectf(x + 18, y + (desc ? 11 : 21), w, 20), u->t.text);
    if (desc) ui_text(desc, u->fSmall, rectf(x + 18, y + 32, w, 18), u->t.text2);
}

/* Settings search (u->setSearch): a row shows when the query is in its label or keywords, or in its section's
   title; a section's title is drawn before its first shown row. */
static struct { const wchar_t *title; int titleHit, drawn, any; } sf;

static int sf_has(Ui *u, const wchar_t *text)
{
    return text && str_icontains(text, u->setSearch);
}

static void sf_section(Ui *u, const wchar_t *title, const wchar_t *keys)
{
    sf.title = title;
    sf.drawn = 0;
    sf.titleHit = u->setSearch[0] && (sf_has(u, title) || sf_has(u, keys));
}

static int sf_want(Ui *u, const wchar_t *label, const wchar_t *keys)
{
    return !u->setSearch[0] || sf.titleHit || sf_has(u, tr(label)) || sf_has(u, label) || sf_has(u, keys);
}

/* before a shown row: its section's title, with the gap after an earlier section */
static float sf_place(Ui *u, float x, float y)
{
    if (!sf.drawn) {
        if (sf.any) y += 16;
        y = section(u, x, y, sf.title);
        sf.drawn = sf.any = 1;
    }
    return y;
}

/* descs (or any one of them) may be NULL; only the rows the search wants, then the 10 DIP gap */
static float toggle_group(Ui *u, float x, float y, float w, const int *idx, const wchar_t *const *labels,
                          const wchar_t *const *descs, const int *values, int n)
{
    int k[8], m = 0;
    for (int i = 0; i < n && m < 8; i++)
        if (sf_want(u, labels[i], NULL) || (descs && descs[i] && (sf_has(u, descs[i]) || sf_has(u, tr(descs[i])))))
            k[m++] = i;                                /* a row's description finds it too */
    if (!m) return y;
    y = sf_place(u, x, y);
    ui_glass(rectf(x, y, w, 62.0f * m), 14, 0, 0);
    for (int j = 0; j < m; j++) {
        int i = k[j];
        float ry = y + j * 62.0f;
        if (j) ui_line(x + 16, ry, x + w - 16, ry, 1, u->t.separator);
        row_label(u, x, ry, w - 120, labels[i], descs ? descs[i] : NULL);
        ui_toggle(HIT_ID(HK_TOGGLE, idx[i]), x + w - 62, ry + 19, idx[i], values[i]);
    }
    return y + 62.0f * m + 10;
}

/* An app rule list: label and Add app, then its apps as chips that remove themselves on click. */
static float rule_row(Ui *u, float x, float y, float w, int which, const wchar_t *label, const wchar_t *list)
{
    wchar_t it[MAX_PATH], chip[MAX_PATH + 4];
    float bw = ui_button_width(L"Add app", GL_ADD), pad = 18, rows = 0;
    for (int pass = 0; pass < 2; pass++) {             /* measure, then draw inside the card */
        float rx = x + pad, ry = y + 58;
        if (pass) {
            ui_glass(rectf(x, y, w, 62 + rows * 38), 14, 0, 0);
            row_label(u, x, y, w - bw - 60, label, NULL);
            ui_button(HIT_ID(HK_RULE_ADD, which), rectf(x + w - pad - bw, y + 14, bw, 34), L"Add app", GL_ADD, BTN_SECONDARY);
        }
        for (int i = 0; config_rule_at(list, i, it, SP_COUNTOF(it)); i++) {
            str_printf(chip, SP_COUNTOF(chip), L"%ls  \x2715", wcscmp(it, L"*") ? it : L"Any app");
            float c = ui_text_width(chip, u->fCenter) + 28;
            if (rx + c > x + w - pad && rx > x + pad) { rx = x + pad; ry += 38; }
            if (pass) ui_chip(HIT_ID(HK_RULE_DEL, which | (i << 8)), rectf(rx, ry - 4, c, 30), chip, 0);
            else rows = (ry - (y + 58)) / 38 + 1;
            rx += c + 8;
        }
    }
    return y + 62 + rows * 38;
}

#ifndef _WIN32
/* Any program file: its name is what /proc/<pid>/exe ends in (Hyprland) or the app's id (Plasma). */
static void pick_rule_app(int which)
{
    wchar_t **paths = NULL;
    Settings *s = &g_app.cfg.s;
    int n = sp_pick_paths(0, &paths);
    if (n && config_rule_add(which ? s->muteApps : s->pauseApps, SP_RULES_LEN, paths[0])) app_save_config();
    for (int i = 0; i < n; i++) free(paths[i]);
    free(paths);
}
#else
static void pick_rule_app(int which)
{
    IFileOpenDialog *dlg = NULL;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dlg))) return;
    static const COMDLG_FILTERSPEC filters[] = { { L"Apps", L"*.exe" } };
    FILEOPENDIALOGOPTIONS opts = 0;
    IFileOpenDialog_GetOptions(dlg, &opts);
    IFileOpenDialog_SetOptions(dlg, opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NODEREFERENCELINKS);
    IFileOpenDialog_SetFileTypes(dlg, (UINT)SP_COUNTOF(filters), filters);
    IFileOpenDialog_SetTitle(dlg, which ? L"Mute while this app uses the microphone" : L"Pause while this app is in front");
    IShellItem *it = NULL;
    PWSTR path = NULL;
    if (SUCCEEDED(IFileOpenDialog_Show(dlg, g_ui->hwnd)) && SUCCEEDED(IFileOpenDialog_GetResult(dlg, &it)) &&
        SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &path)) && path) {
        Settings *s = &g_app.cfg.s;
        if (!str_ieq(path_ext(path), L".exe"))
            app_notice(NOTICE_INFO, L"Choose the app's .exe file.");
        else if (config_rule_add(which ? s->muteApps : s->pauseApps, SP_RULES_LEN, path))
            app_save_config();
        CoTaskMemFree(path);
    }
    SP_RELEASE(it);
    IFileOpenDialog_Release(dlg);
}
#endif

static void draw_settings(Ui *u, float cx, float cw)
{
    Settings *s = &g_app.cfg.s;
    Theme *t = &u->t;
    float x = cx + PAD, w = SP_MIN(cw - PAD * 2, 860.0f);
    draw_title(u, x, L"Settings", NULL);
    {
        float sw = SP_MIN(260.0f, w * 0.4f);
        draw_search(u, rectf(x + w - sw, 24, sw, 34), HIT_ID(HK_SEARCH, 1), HIT_ID(HK_SEARCH_CLEAR, 2), u->setSearch,
                    L"Search settings");
    }
    float top = 88;
    top += draw_notice(u, x, top, cw - PAD * 2);
    D2D1_RECT_F view = { cx, top, cx + cw, u->h };
    u->viewTop = top;
    u->viewH = u->h - top;
    ui_push_clip(view);
    float y = top + 6 - u->scroll[PAGE_SETTINGS];

    sf.any = 0;
    sf_section(u, L"GENERAL", NULL);
    {
#ifndef _WIN32
        int idxL[] = { TOG_STARTUP, TOG_TRAY };
        const wchar_t *lL[] = { L"Start with Linux", L"Keep the window closed at sign-in" };
        int vL[] = { s->startWithWindows, s->launchToTray };
        y = toggle_group(u, x, y, w, idxL, lL, NULL, vL, 2);
#else
        int idx[] = { TOG_STARTUP, TOG_TRAY, TOG_STILL };
        const wchar_t *l[] = { L"Start with Windows", L"Start minimised to the tray", L"Show a still while Screen+ starts" };
        int v[] = { s->startWithWindows, s->launchToTray, s->stillWallpaper };
        y = toggle_group(u, x, y, w, idx, l, NULL, v, 3);
#endif
    }
    if (app_has_bare_ui()) {
        int idx[] = { TOG_BARE_UI };
        const wchar_t *l[] = { L"Bare window (beta)" };
        int v[] = { s->bareUi };
        y = toggle_group(u, x, y, w, idx, l, NULL, v, 1);
    }
    /* A Store copy: the Store updates it and its samples, and it has no screensaver (paths_packaged). */
    if (!paths_packaged() && sf_want(u, L"Auto update", L"version")) {
        y = sf_place(u, x, y);
        UpdateState us;
        update_get(&us);
        float bw = ui_button_width(L"Check now", GL_REFRESH);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - bw - 120, L"Auto update", us.text);
        ui_button(HIT_ID(HK_UPDATE_CHECK, 0), rectf(x + w - 82 - bw, y + 14, bw, 34), L"Check now", GL_REFRESH, BTN_SECONDARY);
        ui_toggle(HIT_ID(HK_TOGGLE, TOG_AUTO_UPDATE), x + w - 62, y + 19, TOG_AUTO_UPDATE, s->autoUpdate);
        y += 62 + 10;
    }
    if (!paths_packaged() && sf_want(u, L"Sample wallpaper updates", NULL)) {
        y = sf_place(u, x, y);
        SamplesState ss;                 /* Update once a check found changes; with the toggle on they update by themselves */
        samples_get(&ss);
        const wchar_t *label = ss.pending ? L"Update" : L"Check now";
        float bw = ui_button_width(label, GL_REFRESH);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - bw - 120, L"Sample wallpaper updates", ss.text);
        ui_button(HIT_ID(HK_SAMPLES_CHECK, ss.pending), rectf(x + w - 82 - bw, y + 14, bw, 34), label, GL_REFRESH,
                  ss.pending ? BTN_PRIMARY : BTN_SECONDARY);
        ui_toggle(HIT_ID(HK_TOGGLE, TOG_AUTO_SAMPLES), x + w - 62, y + 19, TOG_AUTO_SAMPLES, s->autoUpdateSamples);
        y += 62 + 10;
    }
    if (sf_want(u, L"Appearance", L"theme light dark system")) {
        y = sf_place(u, x, y);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 300, L"Appearance", NULL);
        static const wchar_t *opts[] = { L"System", L"Light", L"Dark" };
        segmented(u, x + w - 18 - 78 * 3, y + 15, HK_THEME, opts, 3, (int)s->theme, 78, NULL);
        y += 62 + 10;
    }
    if (sf_want(u, L"Language", L"language translation")) {
        y = sf_place(u, x, y);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 300, L"Language", NULL);
        const wchar_t *now = !s->language[0] ? tr(L"System") : str_ieq(s->language, L"en") ? L"English"
                                                                : i18n_name(i18n_current());
        float bw = ui_button_width(now, 0);
        ui_button(HIT_ID(HK_LANGUAGE, 0), rectf(x + w - 18 - bw, y + 14, bw, 34), now, 0, BTN_SECONDARY);
        y += 62 + 10;
    }
    if (sf_want(u, L"Animations", L"motion reduce accessibility")) {
        y = sf_place(u, x, y);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 300, L"Animations", NULL);
        static const wchar_t *opts[] = { L"Full", L"Reduced", L"Off" };
        segmented(u, x + w - 18 - 78 * 3, y + 15, HK_MOTION, opts, 3, s->uiMotion, 78, NULL);
        y += 62 + 10;
    }
    if (sf_want(u, L"Accent colour", L"accent color blue green custom hex")) {
        y = sf_place(u, x, y);
        wchar_t hex[16];
        str_printf(hex, SP_COUNTOF(hex), L"#%06X", s->accentColor & 0xFFFFFF);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 150, L"Accent colour", NULL);
        D2D1_RECT_F swatch = rectf(x + w - 132, y + 14, 114, 34);
        ui_rrect(swatch, 8, t->field);
        ui_rrect(rectf(swatch.left + 7, swatch.top + 6, 22, 22), 6, col(s->accentColor, 1));
        ui_text(hex, u->fBodyB, rectf(swatch.left + 34, swatch.top + 7, 72, 20), t->text);
        ui_hit(HIT_ID(HK_ACCENT_COLOR, 0), swatch, 1, 1);
        ui_focus_ring(swatch, 8, HIT_ID(HK_ACCENT_COLOR, 0));
        y += 62 + 10;
    }

    sf_section(u, L"SLIDESHOW", L"rotate change automatically");
    {
        int idx[] = { TOG_SLIDESHOW, TOG_SHUFFLE };
        const wchar_t *l[] = { L"Change wallpaper automatically", L"Shuffle" };
        int v[] = { s->slideshow, s->shuffle };
        y = toggle_group(u, x, y, w, idx, l, NULL, v, 2);
    }
    if (sf_want(u, L"Change every (minutes)", L"interval")) {
        y = sf_place(u, x, y);
        static const wchar_t *mins[] = { L"5", L"15", L"30", L"60", L"180" };
        static const int minv[] = { 5, 15, 30, 60, 180 };
        int cur = -1;
        for (int i = 0; i < 5; i++) if (s->slideshowMin == minv[i]) cur = i;
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 5 * 52 - 40, L"Change every (minutes)", NULL);
        segmented(u, x + w - 18 - 5 * 52, y + 15, HK_SLIDE_MIN, mins, 5, cur, 52, minv);
        y += 62 + 10;
    }
    if (sf_want(u, L"Wallpapers", L"favourites collection")) {
        y = sf_place(u, x, y);
        wchar_t from[80];
        if (!s->slideshowFrom[0]) str_copy(from, SP_COUNTOF(from), L"All wallpapers");
        else if (wcscmp(s->slideshowFrom, L"*") == 0) str_copy(from, SP_COUNTOF(from), L"Favourites");
        else str_copy(from, SP_COUNTOF(from), s->slideshowFrom);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 280, L"Wallpapers", NULL);
        draw_choice(u, HIT_ID(HK_SLIDE_FROM, 0), rectf(x + w - 18 - 230, y + 13, 230, 36), from);
        y += 62 + 10;
    }

    sf_section(u, L"DAY AND NIGHT", L"schedule time");
    {
        int idx[] = { TOG_SCHEDULE };
        const wchar_t *l[] = { L"Day and night wallpapers" };
        int v[] = { s->schedule };
        y = toggle_group(u, x, y, w, idx, l, NULL, v, 1);
    }
    for (int k = 0; k < 2; k++) {
        const wchar_t *label = k ? L"Night wallpaper" : L"Day wallpaper";
        if (!sf_want(u, label, L"schedule")) continue;
        y = sf_place(u, x, y);
        WallpaperEntry *we = config_find(&g_app.cfg, k ? s->nightWallpaper : s->dayWallpaper);
        wchar_t from[24];
        str_printf(from, SP_COUNTOF(from), L"From %02d:00", k ? s->nightStart : s->dayStart);
        float bc = ui_button_width(L"Choose…", 0);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - bc - 210, label, we ? we->name : L"None");
        draw_choice(u, HIT_ID(HK_SCHED_HOUR, k), rectf(x + w - 26 - bc - 150, y + 13, 150, 36), from);
        ui_button(HIT_ID(HK_SCHED_PICK, k), rectf(x + w - 18 - bc, y + 14, bc, 34), L"Choose…", 0, BTN_SECONDARY);
        y += 62 + 10;
    }

#ifdef _WIN32
    if (!paths_packaged()) {
        sf_section(u, L"SCREENSAVER", NULL);
        ScrState st;
        scr_query(&st);
        {
            int on = st.ours && st.active;
            int idx[] = { TOG_SCR_ENABLE };
            const wchar_t *l[] = { L"Use Screen+ as the screensaver" };
            const wchar_t *d[] = { st.policy ? L"Managed by your organisation" : !on && st.active ? L"Another screensaver is in use" : NULL };
            int v[] = { on };
            y = toggle_group(u, x, y, w, idx, l, d, v, 1);
        }
        if (sf_want(u, L"Wallpaper", NULL)) {
            y = sf_place(u, x, y);
            ui_glass(rectf(x, y, w, 62), 14, 0, 0);
            WallpaperEntry *se = config_find(&g_app.cfg, config_screensaver(&g_app.cfg));
            const wchar_t *d1 = !se ? L"None" : g_app.cfg.screensaver[0] ? se->name : L"Same as the desktop";
            float bp = ui_button_width(L"Preview", GL_PLAY), bc = ui_button_width(L"Choose…", 0);
            row_label(u, x, y, w - bp - bc - 60, L"Wallpaper", d1);
            ui_button(HIT_ID(HK_SCR_PREVIEW, 0), rectf(x + w - 18 - bp, y + 14, bp, 34), L"Preview", GL_PLAY, BTN_SECONDARY);
            ui_button(HIT_ID(HK_SCR_CHOOSE, 0), rectf(x + w - 26 - bp - bc, y + 14, bc, 34), L"Choose…", 0, BTN_SECONDARY);
            y += 62 + 10;
        }
        if (sf_want(u, L"Start after (minutes)", L"timeout")) {
            y = sf_place(u, x, y);
            static const wchar_t *mins[] = { L"1", L"3", L"5", L"10", L"15", L"30" };
            static const int minv[] = { 1, 3, 5, 10, 15, 30 };
            int cur = -1;
            for (int i = 0; i < 6; i++) if (st.timeoutSec == minv[i] * 60) cur = i;
            ui_glass(rectf(x, y, w, 62), 14, 0, 0);
            row_label(u, x, y, w - 6 * 46 - 40, L"Start after (minutes)", NULL);
            segmented(u, x + w - 18 - 6 * 46, y + 15, HK_SCR_TIMEOUT, mins, 6, cur, 46, minv);
            y += 62 + 10;
        }
        if (sf_want(u, L"Displays", L"span primary monitor")) {
            y = sf_place(u, x, y);
            static const wchar_t *dopts[] = { L"All", L"Span", L"Primary" };
            ui_glass(rectf(x, y, w, 62), 14, 0, 0);
            row_label(u, x, y, w - 3 * 84 - 40, L"Displays", NULL);
            segmented(u, x + w - 18 - 3 * 84, y + 15, HK_SCR_DISPLAYS, dopts, 3, (int)s->scrDisplays, 84, NULL);
            y += 62 + 10;
        }
        {
            int idx2[] = { TOG_SCR_AUDIO, TOG_SCR_MOUSE, TOG_SCR_LOCK };
            const wchar_t *l2[] = { L"Play sound", L"End on mouse movement", L"Show the sign-in screen on resume" };
            int v2[] = { s->scrAudio, s->scrExitOnMouse, st.secure };
            y = toggle_group(u, x, y, w, idx2, l2, NULL, v2, 3);
        }
        if (sf_want(u, L"Windows screensaver settings", NULL)) {
            y = sf_place(u, x, y);
            ui_glass(rectf(x, y, w, 62), 14, 0, 0);
            float bw = ui_button_width(L"Open", GL_OPEN);
            row_label(u, x, y, w - bw - 60, L"Windows screensaver settings", NULL);
            ui_button(HIT_ID(HK_SCR_WINDOWS, 0), rectf(x + w - 18 - bw, y + 14, bw, 34), L"Open", GL_OPEN, BTN_SECONDARY);
            y += 62 + 10;
        }
    }
#endif
    sf_section(u, L"PERFORMANCE", NULL);
    {
        int idx[] = { TOG_FULLSCREEN, TOG_COVERED, TOG_LOCK, TOG_BATTERY };
        const wchar_t *l[] = { L"Pause during fullscreen apps", L"Pause when covered by windows", L"Pause while locked",
                               L"Pause on battery power" };
        int v[] = { s->pauseOnFullscreen, s->pauseWhenCovered, s->suspendOnLock, s->pauseOnBattery };
        y = toggle_group(u, x, y, w, idx, l, NULL, v, 4);
    }

    sf_section(u, L"APP RULES", NULL);
    if (sf_want(u, L"Pause while these apps are in front", s->pauseApps)) {
        y = sf_place(u, x, y);
        y = rule_row(u, x, y, w, 0, L"Pause while these apps are in front", s->pauseApps) + 10;
    }
    if (sf_want(u, L"Mute while these apps use the microphone", s->muteApps)) {
        y = sf_place(u, x, y);
        y = rule_row(u, x, y, w, 1, L"Mute while these apps use the microphone", s->muteApps) + 10;
    }

    sf_section(u, L"AUDIO & RECOVERY", NULL);
    {
        int idx[] = { TOG_AUDIO, TOG_RECOVER };
        const wchar_t *l[] = { L"Play wallpaper audio", L"Restart failed renderers automatically" };
        int v[] = { s->audio, s->autoRecover };
        y = toggle_group(u, x, y, w, idx, l, NULL, v, 2);
    }
    if (sf_want(u, L"Volume", L"sound loud")) {
        y = sf_place(u, x, y);
        wchar_t pct[8];
        str_printf(pct, SP_COUNTOF(pct), L"%d%%", s->volume);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 340, L"Volume", NULL);
        ui_slider(HIT_ID(HK_VOLUME, 0), rectf(x + w - 18 - 56 - 240, y + 19, 240, 24), s->volume / 100.0f);
        text_right(pct, u->fBody, x + w - 18, y, 62, u->t.text2);
        y += 62 + 10;
    }
    sf_section(u, L"HTML WALLPAPERS", L"web");
    {
        DepthState ds;
        depth_get(&ds);
        int dl = model_mgr_downloading_index();
        if (dl >= 6) ds.busy = 0;              /* a filter/upscale/motion model download isn't this switch's job */
#ifndef _WIN32                          /* Lively is Windows-only */
        int idx[] = { TOG_HTML_MOUSE, TOG_HTML_SPECTRUM, TOG_URL, TOG_DEPTH_ALL, TOG_ADULT };
        const wchar_t *l[] = { L"Allow desktop mouse interaction", L"Enable audio-reactive spectrum",
                               L"Import wallpapers from web links", L"Make image wallpapers interactive",
                               L"Hide adult wallpapers in the Store" };
        const wchar_t *d[] = { NULL, NULL, NULL, ds.busy && !ds.id[0] ? ds.text : NULL, L"No filter is 100% perfect" };
        int v[] = { s->htmlMouse, s->htmlAudio, s->urlImport, s->depthAll, s->adultFilter };
        y = toggle_group(u, x, y, w, idx, l, d, v, 5);
#else
        int idx[] = { TOG_HTML_MOUSE, TOG_HTML_SPECTRUM, TOG_LIVELY, TOG_URL, TOG_DEPTH_ALL, TOG_ADULT };
        const wchar_t *l[] = { L"Allow desktop mouse interaction", L"Enable audio-reactive spectrum",
                               L"Import Lively wallpapers automatically", L"Import wallpapers from web links",
                               L"Make image wallpapers interactive", L"Hide adult wallpapers in the Store" };
        const wchar_t *d[] = { NULL, NULL, NULL, NULL, ds.busy && !ds.id[0] ? ds.text : NULL, L"No filter is 100% perfect" };
        int v[] = { s->htmlMouse, s->htmlAudio, s->livelyImport, s->urlImport, s->depthAll, s->adultFilter };
        y = toggle_group(u, x, y, w, idx, l, d, v, 6);
#endif
    }
    if (sf_want(u, L"Frame-rate limit", L"fps")) {
        y = sf_place(u, x, y);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 300, L"Frame-rate limit", NULL);
        static const wchar_t *opts[] = { L"30", L"60", L"Off" };
        int sel = s->webFps == 30 ? 0 : s->webFps == 60 ? 1 : 2;
        segmented(u, x + w - 18 - 78 * 3, y + 15, HK_WEB_FPS, opts, 3, sel, 78, NULL);
        y += 62 + 10;
    }
    sf_section(u, L"MODEL MANAGER", L"depth upscaling ai models download delete");
    DepthState modelJob;
    depth_get(&modelJob);
    int modelFetch = model_mgr_downloading_index() >= 0;   /* the running job is a model download, not a depth job */
    for (int i = 0; i < model_mgr_count(); i++) {
        AppModelInfo mi;
        if (!model_mgr_get(i, &mi)) continue;
        int inUse = model_mgr_in_use(i);
        int busyOther = modelJob.busy && !mi.downloading && !inUse;
        int filter = model_mgr_adult(i) >= 0, chosen = filter && adult_model_at(model_mgr_adult(i)) == adult_model();
        if (!sf_want(u, mi.name, filter ? L"adult filter nsfw store" : mi.desc)) continue;
        y = sf_place(u, x, y);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        wchar_t sub[128];
        double mb = mi.size / (1024.0 * 1024.0);
        if (mi.downloading) {
            DepthState ds;
            depth_get(&ds);
            if (ds.percent >= 0) str_printf(sub, SP_COUNTOF(sub), L"Downloading (%d%%) · %.1f MB", ds.percent, mb);
            else str_printf(sub, SP_COUNTOF(sub), L"Downloading… · %.1f MB", mb);
            ui_animate();
        } else if (inUse) {
            str_printf(sub, SP_COUNTOF(sub), L"In use by a depth job · %.1f MB", mb);
        } else if (busyOther) {
            str_printf(sub, SP_COUNTOF(sub), modelFetch ? L"Another download is running · %.1f MB"
                                                        : L"Another depth job is running · %.1f MB", mb);
        } else if (chosen) {
            str_printf(sub, SP_COUNTOF(sub), mi.ready ? L"Adult filter · Downloaded · %.1f MB · %ls" : L"Adult filter · Not downloaded · %.1f MB · %ls", mb, mi.desc);
        } else if (mi.ready) {
            str_printf(sub, SP_COUNTOF(sub), L"Downloaded · %.1f MB · %ls", mb, mi.desc);
        } else {
            str_printf(sub, SP_COUNTOF(sub), L"Not downloaded · %.1f MB · %ls", mb, mi.desc);
        }
        if (mi.downloading) {
            float bw = ui_button_width(L"Cancel", GL_CLOSE);
            row_label(u, x, y, w - bw - 60, mi.name, sub);
            ui_button(HIT_ID(HK_MODEL_CANCEL, i), rectf(x + w - 18 - bw, y + 14, bw, 34), L"Cancel", GL_CLOSE, BTN_SECONDARY);
        } else if (inUse) {
            row_label(u, x, y, w - 60, mi.name, sub);
        } else if (busyOther) {
            row_label(u, x, y, w - 60, mi.name, sub);
        } else if (mi.ready) {
            float bw = ui_button_width(L"Delete", GL_DELETE), ub = filter && !chosen ? ui_button_width(L"Use", 0) : 0;
            row_label(u, x, y, w - bw - ub - 60, mi.name, sub);
            ui_button(HIT_ID(HK_MODEL_DEL, i), rectf(x + w - 18 - bw, y + 14, bw, 34), L"Delete", GL_DELETE, BTN_SECONDARY);
            if (ub > 0) ui_button(HIT_ID(HK_MODEL_USE, i), rectf(x + w - 26 - bw - ub, y + 14, ub, 34), L"Use", 0, BTN_PRIMARY);
        } else {
            float bw = ui_button_width(L"Download", GL_DOWNLOAD);
            row_label(u, x, y, w - bw - 60, mi.name, sub);
            ui_button(HIT_ID(HK_MODEL_DL, i), rectf(x + w - 18 - bw, y + 14, bw, 34), L"Download", GL_DOWNLOAD, BTN_PRIMARY);
        }
        y += 72;
    }
    sf_section(u, L"TROUBLESHOOTING", NULL);
    if (sf_want(u, L"Renderer", L"restart engine")) {
        y = sf_place(u, x, y);
        const wchar_t *state = g_app.engineGaveUp ? L"Stopped after repeated failures"
                             : !g_app.engineProcess ? L"Starting"
                             : g_app.safeMode ? L"Running in safe mode" : L"Running";
        float bw = ui_button_width(L"Restart renderer", GL_REFRESH);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - bw - 60, L"Renderer", state);
        ui_button(HIT_ID(HK_RESTART_ENGINE, 0), rectf(x + w - 18 - bw, y + 14, bw, 34), L"Restart renderer", GL_REFRESH, BTN_SECONDARY);
        y += 62 + 10;
    }
    if (g_app.haveStatus && !g_app.status.webviewVersion[0] && sf_want(u, L"WebView2 Runtime", NULL)) {
        y = sf_place(u, x, y);                                     /* web wallpapers can't run without it */
        float bw = ui_button_width(L"Get WebView2", 0);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - bw - 60, L"WebView2 Runtime", L"Not installed. Web wallpapers need it.");
        ui_button(HIT_ID(HK_GET_WEBVIEW, 0), rectf(x + w - 18 - bw, y + 14, bw, 34), L"Get WebView2", 0, BTN_SECONDARY);
        y += 62 + 10;
    }
    if (sf_want(u, L"Logs and data", L"folder")) {
        y = sf_place(u, x, y);
        float b1 = ui_button_width(L"Open logs", GL_DOC), b2 = ui_button_width(L"Open data folder", GL_FOLDER);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - b1 - b2 - 60, L"Logs and data", NULL);
        ui_button(HIT_ID(HK_OPEN_DATA, 0), rectf(x + w - 18 - b2, y + 14, b2, 34), L"Open data folder", GL_FOLDER, BTN_SECONDARY);
        ui_button(HIT_ID(HK_OPEN_LOGS, 0), rectf(x + w - 26 - b2 - b1, y + 14, b1, 34), L"Open logs", GL_DOC, BTN_SECONDARY);
        y += 62 + 10;
    }
    if (sf_want(u, L"Reset settings", NULL)) {
        y = sf_place(u, x, y);
        float bw = ui_button_width(L"Reset settings", GL_REFRESH);
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - bw - 60, L"Reset settings", NULL);
        ui_button(HIT_ID(HK_RESET_SETTINGS, 0), rectf(x + w - 18 - bw, y + 14, bw, 34), L"Reset settings", GL_REFRESH, BTN_SECONDARY);
        y += 62 + 10;
    }

    sf_section(u, L"ABOUT", NULL);
    if (sf_want(u, L"Screen+ " SP_VERSION_W, L"version third-party notices licenses")) {
        y = sf_place(u, x, y);
        ui_glass(rectf(x, y, w, 132), 14, 0, 0);
        draw_mark(u, x + 20, y + 20, 48);
        ui_text(L"Screen+", u->fHeading, rectf(x + 82, y + 18, w - 100, 26), t->text);
        wchar_t ver[64];
#ifdef _WIN32
        str_printf(ver, SP_COUNTOF(ver), L"Version %ls · Windows", SP_VERSION_W);
#else
        str_printf(ver, SP_COUNTOF(ver), L"Version %ls · Linux", SP_VERSION_W);
#endif
        ui_text(ver, u->fSmall, rectf(x + 82, y + 46, w - 100, 18), t->text3);
        ui_text(L"Live wallpapers behind your desktop icons.", u->fSmall, rectf(x + 82, y + 64, w - 100, 18), t->text2);
        /* links: the project (GitLab, GitHub), its issues, the notices of what it ships */
        static const wchar_t *links[] = { L"Website", L"GitHub", L"Report a problem", L"Third-party notices" };
        float bx = x + 82;
        for (int i = 0; i < 4; i++) {
            float bw = ui_button_width(links[i], 0);
            ui_button(i < 3 ? HIT_ID(HK_ABOUT_LINK, i) : HIT_ID(HK_LICENSES, 0), rectf(bx, y + 88, bw, 30), links[i], 0,
                      BTN_GHOST);
            bx += bw + 6;
        }
        const wchar_t *mit = L"Free and open source (MIT)";
        float mw = ui_text_width(mit, u->fCaption);
        if (bx + mw + 18 < x + w) ui_text(mit, u->fCaption, rectf(x + w - 18 - mw, y + 96, mw + 2, 16), t->text3);
        y += 132 + 10;
    }
    if (!sf.any) {
        float tw = ui_text_width(L"No matching settings", u->fHeading);
        ui_text(L"No matching settings", u->fHeading, rectf(x + (w - tw) * 0.5f, y + 40, tw + 4, 30), u->t.text3);
        y += 100;
    }
    y += 22;
    ui_pop_clip();
    finish_scroll(u, PAGE_SETTINGS, y, top);
    draw_scrollbar(u, view, PAGE_SETTINGS);
}

/* ================================================================ customise */

/* Look controls: order matches the WallpaperAdjust fields the renderers consume. */
enum { SL_BRIGHT = 0, SL_CONTRAST, SL_SAT, SL_HUE, SL_GAMMA, SL_TINTLIFT, SL_TINTV, SL_COUNT };
static const struct { const wchar_t *label; int min, max; } k_look[SL_COUNT] = {
    { L"Brightness", -100, 100 },
    { L"Contrast",   -100, 100 },
    { L"Saturation", -100, 100 },
    { L"Hue shift",  -180, 180 },
    { L"Gamma",      -100, 100 },
    { L"Strength",      0, 100 },   /* tint: how far the blacks are lifted towards the colour */
    { L"Brightness",    0, 100 },   /* tint: brightness of the colour */
};

#define LOOK_ROW  50.0f
#define PROP_ROW  56.0f
#define LABEL_W   150.0f
#define DISC_R    68.0f
#define LIVE_MS   40.0     /* live preview while dragging: at most one engine round trip per 40 ms */

static struct {
    wchar_t         wpId[SP_ID_LEN];
    WallpaperAdjust adj;               /* working copy: edits land here and are saved on commit */
    int             upscale;           /* UPSCALE_* */
    WallpaperLayout layout;            /* working copy of the layout */
    int             srcW, srcH;        /* the picture's shape (0: a page or unknown: the display's) */
    CustomProp     *props;
    int             propCount;
    wchar_t         edit[SP_MAX_PATH]; /* text of the field being typed into (u->textFocus) */
    int             forceReload;       /* re-resolve property values (after a reset) */
    double          lastSend;          /* time_ms of the last commit */
    Rec             rec[REC_SECTIONS]; /* the wallpaper's recordings (buttons, graphs) */
    int             graphs[REC_SECTIONS];   /* a section shows its recording's graphs instead of its controls */
    RecTake        *take;              /* recording now */
    int             takeSec;
    wchar_t         takeId[SP_ID_LEN];
    WallpaperAdjust takeAdj, takeLast; /* the look when recording began; as last noted */
    int             takeVolumeLast;
    JVal          **takeProps;         /* the property values when recording began */
    int             takePropCount;
    int             presetOpen;        /* the graph presets are showing (right-click a graph) */
    int             presetFor;         /* for that graph: section in low 2 bits, track above */
    float           presetX, presetY, presetScroll;   /* where it was opened; scrolling closes it */
    int             presetEdit;        /* 1 + the preset whose repeat count is showing (right-click it); 0: none */
} cus;

/* The card's name line: plain text, or the rename editor while typing (double-click starts one). */
static void draw_card_name(Ui *u, int vi, const WallpaperEntry *e, D2D1_RECT_F nr)
{
    if (u->textFocus == HIT_ID(HK_NAME, vi)) {
        te_set_layout(u->fBodyB, nr);
        te_draw(nr, u->t.text, col_a(u->t.accent, 0.35f), u->t.accent, u->caretOn);
    } else {
        ui_text(e->name, u->fBodyB, nr, u->t.text);
    }
}

/* Look or properties changed outside the page (CLI): re-read them on the next paint. */
void pages_customise_reload(void)
{
    cus.forceReload = 1;
}

static WallpaperEntry *customise_entry(void)
{
    return config_find(&g_app.cfg, app_wallpaper_for(target_id()));
}

/* The graph presets and their maths live in wallpaper_api.c (wprec_preset_*), shared with the CLI. */
#define k_presetNames   k_recPresetNames
#define preset_reps     wprec_preset_reps
#define preset_reps_set wprec_preset_reps_set
#define preset_at       wprec_preset_at
static void rec_stop(void);
static void rec_drop_take(void);
static void rec_reload(void);

static void customise_refresh(void)
{
    Ui *u = g_ui;
    WallpaperEntry *e = customise_entry();
    if (!e || !e->id[0]) {
        wpapi_props_free(cus.props, cus.propCount);
        cus.props = NULL;
        cus.propCount = 0;
        cus.wpId[0] = 0;
        u->textFocus = 0;
        te_close();
        return;
    }
    if (str_ieq(cus.wpId, e->id) && !cus.forceReload) return;
    if (!str_ieq(cus.wpId, e->id)) {
        if (cus.take) rec_stop();                    /* the take belongs to the wallpaper being left */
        cus.graphs[REC_LOOK] = cus.graphs[REC_PROPS] = cus.graphs[REC_VOLUME] = 0;
    }
    str_copy(cus.wpId, SP_COUNTOF(cus.wpId), e->id);
    if (u->textFocus) pages_text_end(0);   /* the edited field belonged to the previous wallpaper */
    u->textFocus = 0;
    cus.forceReload = 0;
    wpapi_load_adjust(e->id, &cus.adj);
    cus.upscale = wpapi_load_upscale(e->id);
    wpapi_load_layout(e->id, &cus.layout);
    if (!thumbs_media_size(e, &cus.srcW, &cus.srcH) && e->type == WP_VIDEO) {
        cus.srcW = 16;                                 /* a stream: most are 16:9 */
        cus.srcH = 9;
    }
    wpapi_props_free(cus.props, cus.propCount);
    cus.props = wpapi_props_list(e, &cus.propCount);
    if (cus.take && cus.takePropCount != cus.propCount) rec_drop_take();   /* the list changed under the take */
    rec_reload();
}

static int *adj_field(WallpaperAdjust *a, int def)
{
    switch (def) {
    case SL_BRIGHT:   return &a->brightness;
    case SL_CONTRAST: return &a->contrast;
    case SL_SAT:      return &a->saturation;
    case SL_HUE:      return &a->hue;
    case SL_GAMMA:    return &a->gamma;
    case SL_TINTLIFT: return &a->tintLift;
    case SL_TINTV:    return &a->tintBrightness;
    default:          return NULL;
    }
}

static int *look_field(int def) { return adj_field(&cus.adj, def); }

/* Slider geometry shared with ui_slider (track inset 11 on both sides). */
static float slider_norm_from_x(D2D1_RECT_F r, float x)
{
    float inset = 11.0f, span = SP_MAX((r.right - r.left) - inset * 2.0f, 1.0f);
    return SP_CLAMP((x - (r.left + inset)) / span, 0.0f, 1.0f);
}

static uint32_t rgb_of(D2D1_COLOR_F c)
{
    return ((uint32_t)lroundf(SP_CLAMP(c.r, 0.0f, 1.0f) * 255.0f) << 16) |
           ((uint32_t)lroundf(SP_CLAMP(c.g, 0.0f, 1.0f) * 255.0f) << 8) |
           (uint32_t)lroundf(SP_CLAMP(c.b, 0.0f, 1.0f) * 255.0f);
}

/* The tint as the renderers apply it: colour scaled by the tint brightness. */
static uint32_t tint_effective(void)
{
    D2D1_COLOR_F c = col(cus.adj.tint, 1.0f);
    float v = cus.adj.tintBrightness / 100.0f;
    return rgb_of((D2D1_COLOR_F){ c.r * v, c.g * v, c.b * v, 1.0f });
}

/* ---- recordings: the record button notes every change the user makes to a section (at full drag rate,
 * before the live throttle), stop turns them into a loop the engine plays (wallpaper_api.c's wprec_*). */

static const struct { const char *key; int def; } k_lookKeys[] = {
    { "brightness", SL_BRIGHT }, { "contrast", SL_CONTRAST }, { "saturation", SL_SAT }, { "hue", SL_HUE },
    { "gamma", SL_GAMMA }, { "tintLift", SL_TINTLIFT }, { "tintBrightness", SL_TINTV },
};

static void rec_reload(void)
{
    for (int s = 0; s < REC_SECTIONS; s++) {
        wprec_free(&cus.rec[s]);
        if (cus.wpId[0]) wprec_load(cus.wpId, s, &cus.rec[s]);
        if (!cus.rec[s].n) cus.graphs[s] = 0;
    }
}

static void rec_note_look(void)
{
    if (!cus.take || cus.takeSec != REC_LOOK) return;
    for (int i = 0; i < (int)SP_COUNTOF(k_lookKeys); i++) {
        int def = k_lookKeys[i].def, *now = adj_field(&cus.adj, def), *last = adj_field(&cus.takeLast, def);
        if (*now == *last) continue;
        JVal *b = wpapi_num_value(*adj_field(&cus.takeAdj, def), 1), *v = wpapi_num_value(*now, 1);
        wprec_take_note(cus.take, k_lookKeys[i].key, RT_NUM, 0, 1, k_look[def].min, k_look[def].max, b, v);
        json_free(b);
        json_free(v);
        *last = *now;
    }
    if (cus.adj.tint != cus.takeLast.tint) {
        JVal *b = wpapi_num_value(cus.takeAdj.tint, 1), *v = wpapi_num_value(cus.adj.tint, 1);
        wprec_take_note(cus.take, "tint", RT_COLOR, 0, 1, 0, 0, b, v);
        json_free(b);
        json_free(v);
        cus.takeLast.tint = cus.adj.tint;
    }
}

static void rec_note_volume(int value)
{
    if (!cus.take || cus.takeSec != REC_VOLUME || value == cus.takeVolumeLast) return;
    JVal *b = wpapi_num_value(cus.takeVolumeLast, 1), *v = wpapi_num_value(value, 1);
    wprec_take_note(cus.take, "volume", RT_NUM, 0, 1, 0, 100, b, v);
    json_free(b);
    json_free(v);
    cus.takeVolumeLast = value;
}

static void rec_note_prop(CustomProp *cp)
{
    int idx = (int)(cp - cus.props), kind, style = 0;
    if (!cus.take || cus.takeSec != REC_PROPS || idx < 0 || idx >= cus.takePropCount) return;
    switch (cp->type) {
    case CP_SLIDER:   kind = RT_NUM; break;
    case CP_CHECKBOX: kind = RT_BOOL; break;
    case CP_COLOR:    kind = RT_COLOR; wpapi_color_get(cp, &style); break;
    default:          kind = RT_CHOICE; break;      /* dropdowns, combos, files, text */
    }
    wprec_take_note(cus.take, cp->name, kind, style, cp->step, cp->min, cp->max, cus.takeProps[idx], cp->value);
}

static void rec_drop_take(void)
{
    for (int i = 0; i < cus.takePropCount; i++) json_free(cus.takeProps[i]);
    free(cus.takeProps);
    cus.takeProps = NULL;
    cus.takePropCount = 0;
}

static void rec_stop(void)
{
    if (!cus.take) return;
    Rec r;
    BOOL ok = wprec_take_finish(cus.take, &r);
    cus.take = NULL;
    rec_drop_take();
    if (ok) wprec_save(cus.takeId, cus.takeSec, &r);
    wprec_free(&r);
    rec_reload();
    app_apply_customise();
    if (!ok) app_notice(NOTICE_INFO, L"Nothing changed while recording, so there is nothing to play.");
    ui_invalidate();
}

static void rec_start(int sec)
{
    WallpaperEntry *e = customise_entry();
    if (!e) return;
    rec_stop();
    wprec_save(e->id, sec, NULL);                    /* a new take replaces the old one, which stops playing */
    cus.graphs[sec] = 0;
    cus.takeSec = sec;
    str_copy(cus.takeId, SP_COUNTOF(cus.takeId), e->id);
    cus.takeAdj = cus.takeLast = cus.adj;
    cus.takeVolumeLast = entry_volume(e);
    cus.takeProps = cus.propCount ? (JVal **)calloc((size_t)cus.propCount, sizeof *cus.takeProps) : NULL;
    cus.takePropCount = cus.takeProps ? cus.propCount : 0;
    for (int i = 0; i < cus.takePropCount; i++) wpapi_jval_copy(&cus.takeProps[i], cus.props[i].value);
    cus.take = wprec_take_start();
    rec_reload();
    app_apply_customise();
    ui_invalidate();
}

static void rec_delete(int sec)
{
    if (!cus.wpId[0]) return;
    wprec_save(cus.wpId, sec, NULL);
    rec_reload();
    app_apply_customise();
    ui_invalidate();
}

static void rec_save_edit(int sec)
{
    if (cus.wpId[0] && cus.rec[sec].n) wprec_save(cus.wpId, sec, &cus.rec[sec]);
    app_apply_customise();
}

/* Pause holds the playhead where it is; play carries on from there (the epoch moves by the time it was held).
 * A paused recording drives nothing: the frame it stopped on becomes the section's settings, which can then be
 * changed, and play hands the section back to the recording. */
static void rec_pause(int sec)
{
    Rec *r = &cus.rec[sec];
    WallpaperEntry *e = customise_entry();
    if (!r->n) return;
    double now = wprec_now();
    if (r->paused > 0) {
        r->epoch += now - r->paused;
        r->paused = 0;
    } else {
        double pos = wprec_pos(r, now);
        r->paused = now;
        if (e && sec == REC_LOOK) {
            wprec_look(r, pos, &cus.adj);
            wpapi_save_adjust(e->id, &cus.adj);
        }
        if (e && sec == REC_VOLUME && r->count) {
            int value = SP_CLAMP((int)lround(wprec_num(&r->t[0], r->n, pos)), 0, 100);
            e->volCut = 100 - value;
            app_save_config();
        }
        for (int k = 0; e && sec == REC_PROPS && k < r->count; k++)
            for (int i = 0; i < cus.propCount; i++) {
                CustomProp *cp = &cus.props[i];
                JVal *v = strcmp(r->t[k].key, cp->name) ? NULL : wprec_value(&r->t[k], r->n, pos);
                if (!v) continue;
                json_free(cp->value);
                cp->value = v;
                cp->overridden = 1;
                wpapi_save_override(e, cp->name, cp->value);
            }
    }
    rec_save_edit(sec);
    ui_invalidate();
}

/* While a section's recording plays, its controls show the played values (not while recording a new take or
 * while it is paused: then the section's own settings hold). */
static int rec_shown(int sec) { return cus.rec[sec].n && cus.rec[sec].paused <= 0 && !(cus.take && cus.takeSec == sec); }

/* A section whose recording plays takes no edits: the recording would overwrite them. Pause it to edit. */
static int rec_locked(int id)
{
    switch (HIT_KIND(id)) {
    case HK_SLIDER: case HK_DISC: case HK_LOOKVAL: case HK_RESET_LOOK:
        return rec_shown(REC_LOOK);
    case HK_PSLIDER: case HK_PCHECK: case HK_PDOWN: case HK_PCOLOR: case HK_PTEXT: case HK_PVAL: case HK_RESET_PROPS:
        return rec_shown(REC_PROPS);
    case HK_VOLUME:
        return HIT_DATA(id) == 1 && rec_shown(REC_VOLUME);
    default:
        return 0;
    }
}

/* Saves and pushes the look; `live` commits (mid-drag) are throttled, the release always sends. */
static void look_commit(int live)
{
    rec_note_look();
    ui_invalidate();
    WallpaperEntry *e = customise_entry();
    double now = time_ms();
    if (!e || (live && now - cus.lastSend < LIVE_MS)) return;
    cus.lastSend = now;
    wpapi_save_adjust(e->id, &cus.adj);
    app_apply_customise();
}

/* Replaces the value (nv == NULL keeps it), saves the override and pushes it to the wallpaper. */
static void prop_commit(CustomProp *cp, JVal *nv, int live)
{
    if (nv) {
        json_free(cp->value);
        cp->value = nv;
        cp->overridden = 1;
        rec_note_prop(cp);
    }
    ui_invalidate();
    WallpaperEntry *e = customise_entry();
    double now = time_ms();
    if (!e || (live && now - cus.lastSend < LIVE_MS)) return;
    cus.lastSend = now;
    if (wpapi_save_override(e, cp->name, cp->value)) app_apply_customise();
}

/* ---- choice properties: Lively dropdown (index), WE combo (option value), Lively folderDropdown (file) */

static void prop_choice_text(const CustomProp *cp, wchar_t *out, size_t cap)
{
    int i = wpapi_choice_current(cp);
    if (i >= 0) wpapi_choice_label(cp, i, out, cap);
    else if (cp->value && cp->value->t == J_STR) json_str_w(cp->value, out, cap);
    else str_printf(out, cap, L"%.6g", json_num(cp->value, 0.0));
    if (!out[0]) str_copy(out, cap, L"(none)");
}

static D2D1_RECT_F hit_rect(int id)
{
    Ui *u = g_ui;
    for (int i = 0; i < u->hitCount; i++)
        if (u->hits[i].id == id) return u->hits[i].r;
    return u->pressedRect;
}

/* folderDropdown "Choose a file…": any picture (or the wallpaper's own types), copied into its folder. */
#define CHOOSE_FILE_CMD 5000

/* only pictures get a depth map: not videos, nor a sound picked for the same wallpaper */
static BOOL is_picture_ext(const wchar_t *ext)
{
    static const wchar_t *k[] = { L".jpg", L".jpeg", L".jfif", L".png", L".webp", L".bmp", L".gif", L".avif" };
    for (size_t i = 0; i < SP_COUNTOF(k); i++)
        if (str_ieq(ext, k[i])) return TRUE;
    return FALSE;
}

#ifndef _WIN32
static void prop_choose_file(CustomProp *cp)
{
    WallpaperEntry *e = customise_entry();
    wchar_t **paths = NULL, added[SP_MAX_PATH], err[200];
    if (!e) return;
    int n = sp_pick_paths(0, &paths);
    if (n && wpapi_add_folder_file(e, cp->name, paths[0], added, SP_COUNTOF(added), err, SP_COUNTOF(err))) {
        JVal *v = wpapi_str_value(path_filename(added));
        prop_commit(cp, v, 0);
    }
    for (int i = 0; i < n; i++) free(paths[i]);
    free(paths);
}
#else
static void prop_choose_file(CustomProp *cp)
{
    IFileOpenDialog *dlg = NULL;
    WallpaperEntry *e = customise_entry();
    if (!e || FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dlg))) return;
    static const COMDLG_FILTERSPEC filters[] = {
        { L"Pictures and videos", L"*.jpg;*.jpeg;*.jfif;*.png;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.heic;*.heif;*.avif;*.jxr;*.ico;"
                                  L"*.webm;*.mp4" },
        { L"Pictures", L"*.jpg;*.jpeg;*.jfif;*.png;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.heic;*.heif;*.avif;*.jxr;*.ico" },
        { L"All files", L"*.*" },
    };
    FILEOPENDIALOGOPTIONS opts = 0;
    IFileOpenDialog_GetOptions(dlg, &opts);
    IFileOpenDialog_SetOptions(dlg, opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST);
    IFileOpenDialog_SetFileTypes(dlg, (UINT)SP_COUNTOF(filters), filters);
    IFileOpenDialog_SetTitle(dlg, L"Choose a background");
    IShellItem *it = NULL;
    PWSTR path = NULL;
    if (SUCCEEDED(IFileOpenDialog_Show(dlg, g_ui->hwnd)) && SUCCEEDED(IFileOpenDialog_GetResult(dlg, &it)) &&
        SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &path)) && path) {
        wchar_t added[SP_MAX_PATH], err[200], dir[SP_MAX_PATH], out[SP_MAX_PATH], base[SP_MAX_PATH];
        if (wpapi_add_folder_file(e, cp->name, path, added, SP_COUNTOF(added), err, SP_COUNTOF(err))) {
            /* a wallpaper that reads depth\<picture>.png (Screen+'s Rainy Window) gets this picture's depth map */
            path_dirname(dir, SP_COUNTOF(dir), e->path);
            path_join(dir, SP_COUNTOF(dir), dir, L"depth");
            const wchar_t *ext = path_ext(added);
            if (dir_exists(dir) && is_picture_ext(ext)) {
                str_copy(base, SP_COUNTOF(base), path_filename(added));
                wchar_t *dot = wcsrchr(base, L'.');
                if (dot) *dot = 0;
                str_cat(base, SP_COUNTOF(base), L".png");
                path_join(out, SP_COUNTOF(out), dir, base);
                if (!depth_make_file(added, out))
                    app_notice(NOTICE_INFO, L"Screen+ is busy with another depth job, so this background stays flat for now.");
            }
            prop_commit(cp, wpapi_str_value(path_filename(added)), 0);
            cus.forceReload = 1;                 /* the list now has the new file */
            customise_refresh();
        } else {
            app_notice(NOTICE_ERROR, L"%ls", err);
        }
        CoTaskMemFree(path);
    }
    SP_RELEASE(it);
    IFileOpenDialog_Release(dlg);
}
#endif

static void prop_menu(int idx, int id)
{
    Ui *u = g_ui;
    CustomProp *cp = &cus.props[idx];
    int n = wpapi_choice_count(cp);
    if (n <= 0 && cp->type != CP_FILE) return;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    int cur = wpapi_choice_current(cp);
    for (int i = 0; i < n && i < 1000; i++) {
        wchar_t l[160];
        wpapi_choice_label(cp, i, l, SP_COUNTOF(l));
        AppendMenuW(m, MF_STRING | (i == cur ? MF_CHECKED : 0), (UINT_PTR)i + 1, l[0] ? l : L"(unnamed)");
    }
    if (cp->type == CP_FILE) {
        if (n > 0) AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        AppendMenuW(m, MF_STRING, CHOOSE_FILE_CMD, L"Choose a file…");
    }
    D2D1_RECT_F r = hit_rect(id);
    POINT p = { (LONG)(r.left * u->scale), (LONG)((r.bottom + 4.0f) * u->scale) };
    ClientToScreen(u->hwnd, &p);
    UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, u->hwnd, NULL);
    DestroyMenu(m);
    if (cmd == CHOOSE_FILE_CMD) prop_choose_file(cp);
    else if (cmd && (int)cmd - 1 != cur) prop_commit(cp, wpapi_choice_value(cp, (int)cmd - 1), 0);
}

/* ---- colour properties: "#RRGGBB" / "0xRRGGBB" (Lively) or "r g b" floats 0..1 (Wallpaper Engine) */

/* The system dialog keeps the luminance when a colour is picked from its spectrum, so from black (or
 * white) every pick stays black: lift it to the middle just before such a click lands. */
#ifdef _WIN32
static UINT_PTR CALLBACK colour_dialog_hook(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)wp;
    if (msg == WM_INITDIALOG) return TRUE;   /* default focus */
    if (msg == WM_LBUTTONDOWN) {
        HWND spectrum = GetDlgItem(dlg, COLOR_RAINBOW);
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        RECT r;
        BOOL ok = FALSE;
        UINT lum = GetDlgItemInt(dlg, COLOR_LUM, &ok, FALSE);
        ClientToScreen(dlg, &p);
        if (spectrum && GetWindowRect(spectrum, &r) && PtInRect(&r, p) && ok && (lum == 0 || lum >= 240))
            SetDlgItemInt(dlg, COLOR_LUM, 120, FALSE);
    }
    return 0;
}

#endif

static void prop_pick_colour(int idx)
{
#ifndef _WIN32
    CustomProp *cp = &cus.props[idx];
    int style;
    uint32_t rgb = wpapi_color_get(cp, &style);
    if (sp_pick_colour(&rgb)) prop_commit(cp, wpapi_color_value(rgb, style), 0);
#else
    CustomProp *cp = &cus.props[idx];
    int style;
    uint32_t rgb = wpapi_color_get(cp, &style);
    static COLORREF custom[16];
    CHOOSECOLORW cc = { sizeof cc };
    cc.hwndOwner = g_ui->hwnd;
    cc.lpCustColors = custom;
    cc.rgbResult = RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
    cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ENABLEHOOK;
    cc.lpfnHook = colour_dialog_hook;
    if (!ChooseColorW(&cc)) return;
    COLORREF r = cc.rgbResult;
    prop_commit(cp, wpapi_color_value(((uint32_t)GetRValue(r) << 16) | ((uint32_t)GetGValue(r) << 8) | GetBValue(r), style), 0);
#endif
}

/* A slider property's value clamped to its range and snapped to its step. */
static double prop_snap(const CustomProp *cp, double v)
{
    double step = cp->step > 0 ? cp->step : 1.0;
    return SP_CLAMP(cp->min + floor((v - cp->min) / step + 0.5) * step, cp->min, cp->max);
}

/* ---- dragging (sliders, colour wheel): called on press, move and release */

int pages_is_drag(int kind)
{
    return kind == HK_SLIDER || kind == HK_DISC || kind == HK_PSLIDER || kind == HK_REC_SPEED || kind == HK_REC_SMOOTH || kind == HK_VOLUME ||
           kind == HK_SCROLLBAR ||
           kind == HK_REC_GRAPH || kind == HK_LAYOUT_PIC;
}

/* A drawn or preset sample: v is 0..1 up the graph, stored as the track's value (rounded to its step or choice). */
#define rec_set wprec_set

/* The graph view: speed and smoothing, and drawing over a track (the stroke sets every sample it passes). */
static void rec_drag(int kind, int data, D2D1_RECT_F r, float x, float y, int commit)
{
    static int stroke;
    static float lastX, lastY;
    int sec = data & 3;
    Rec *rec = &cus.rec[sec];
    if (!rec->n) return;
    if (kind == HK_REC_SPEED || kind == HK_REC_SMOOTH) {
        float nrm = slider_norm_from_x(r, x);
        if (kind == HK_REC_SPEED) {                  /* 0.25x..4x on a log scale; the playhead stays where it is */
            double now = wprec_now(), pos = wprec_pos(rec, now);
            rec->speed = SP_CLAMP(round(0.25 * pow(16.0, nrm) * 20.0) / 20.0, 0.25, 4.0);
            rec->epoch = now - pos / (rec->speed * REC_RATE) * 1000.0;
        } else {
            rec->smooth = (int)lroundf(nrm * 100.0f);
            wprec_prepare(rec);
        }
    } else {
        int ti = data >> 2;
        if (ti < 0 || ti >= rec->count || rec->t[ti].kind == RT_COLOR) return;   /* colours are recorded, not drawn */
        RecTrack *t = &rec->t[ti];
        float w = SP_MAX(r.right - r.left, 1.0f), h = SP_MAX(r.bottom - r.top, 1.0f);
        float fx = SP_CLAMP((x - r.left) / w, 0.0f, 1.0f), fy = SP_CLAMP(1.0f - (y - r.top) / h, 0.0f, 1.0f);
        if (stroke != HIT_ID(kind, data)) {
            stroke = HIT_ID(kind, data);
            lastX = fx;
            lastY = fy;
        }
        int a = SP_CLAMP((int)(lastX * rec->n), 0, rec->n - 1), b = SP_CLAMP((int)(fx * rec->n), 0, rec->n - 1);
        int lo = SP_MIN(a, b), hi = SP_MAX(a, b);
        for (int k = lo; k <= hi; k++) {
            float f = hi > lo ? (float)(k - a) / (float)(b - a) : 1.0f;
            rec_set(t, k, lastY + (fy - lastY) * f);
        }
        lastX = fx;
        lastY = fy;
        wprec_prepare(rec);
        if (commit) stroke = 0;
    }
    if (commit) rec_save_edit(sec);
    ui_invalidate();
}

/* Drag a library card to a new place: the entry moves live as the pointer crosses other cards (not in the
 * Recent filter, which has its own order), and the order is saved on release. */
int pages_card_drag(float x, float y)
{
    Ui *u = g_ui;
    int from = HIT_DATA(u->pressed);
    if (u->page != PAGE_LIBRARY || u->filter == 4 || g_app.cfg.s.librarySort != LIBSORT_CUSTOM || selected_count() ||
        from < 0 || from >= u->viewCount || u->cols < 1 ||
        u->rowH <= 0 || u->colW <= 0)
        return 0;
    if (y < u->viewTop) y = u->viewTop;
    int col = SP_CLAMP((int)((x - u->gridX) / u->colW), 0, u->cols - 1);
    int row = SP_MAX(0, (int)floorf((y + u->scroll[PAGE_LIBRARY] - u->gridY) / u->rowH));
    int to = SP_MIN(row * u->cols + col, u->viewCount - 1);
    if (to != from && config_move(&g_app.cfg, u->view[from], u->view[to])) {
        pages_rebuild_view();
        u->pressed = u->hot = u->focus = HIT_ID(HK_CARD, to);
        ui_invalidate();
    }
    return 1;
}

void pages_card_drop(void)
{
    app_save_config();
    ui_on_config_changed();
}

static void layout_drag(int op, float x, float y, int commit);

void pages_drag(int id, float x, float y, int commit)
{
    int kind = HIT_KIND(id), data = HIT_DATA(id);
    D2D1_RECT_F r = g_ui->pressedRect;
    if (rec_locked(id)) return;
    if (kind == HK_REC_SPEED || kind == HK_REC_SMOOTH || kind == HK_REC_GRAPH) {
        rec_drag(kind, data, r, x, y, commit);
        return;
    }
    if (kind == HK_SCROLLBAR) {
        scrollbar_drag(g_ui, data, y, x == g_ui->pressX && y == g_ui->pressY && !commit);
        return;
    }
    if (kind == HK_LAYOUT_PIC) {
        layout_drag(data, x, y, commit);
        return;
    }
    if (kind == HK_VOLUME) {                             /* heard while dragging (saved at most every 120 ms) */
        static double lastSave;
        WallpaperEntry *e = data ? customise_entry() : NULL;
        if (data && !e) return;
        int v = (int)lroundf(100.0f * slider_norm_from_x(r, x));
        int cur = e ? entry_volume(e) : g_app.cfg.s.volume;
        if (v == cur && !commit) return;
        if (e) e->volCut = 100 - v;
        else g_app.cfg.s.volume = v;
        if (e) rec_note_volume(v);
        if (commit || time_ms() - lastSave > 120.0) {
            app_save_config();
            lastSave = time_ms();
        }
        ui_invalidate();
        return;
    }
    if (kind == HK_SLIDER) {
        int *f = look_field(data);
        if (!f) return;
        int v = k_look[data].min + (int)lroundf((k_look[data].max - k_look[data].min) * slider_norm_from_x(r, x));
        if (v == *f && !commit) return;
        *f = v;
        look_commit(!commit);
        return;
    }
    if (kind == HK_DISC) {
        float cx = (r.left + r.right) * 0.5f, cy = (r.top + r.bottom) * 0.5f;
        float radius = SP_MAX((r.right - r.left) * 0.5f, 1.0f), dx = x - cx, dy = y - cy;
        float sat = SP_MIN(sqrtf(dx * dx + dy * dy) / radius, 1.0f);
        uint32_t tint = rgb_of(ui_hsv(atan2f(dy, dx) * 180.0f / 3.14159265f, sat, 1.0f, 1.0f));
        if (tint == cus.adj.tint && !commit) return;
        cus.adj.tint = tint;
        if (!cus.adj.tintLift) cus.adj.tintLift = 30;   /* picking a colour turns the tint on */
        look_commit(!commit);
        return;
    }
    if (kind == HK_PSLIDER && data >= 0 && data < cus.propCount) {
        CustomProp *cp = &cus.props[data];
        double step = cp->step > 0 ? cp->step : 1.0;
        double v = prop_snap(cp, cp->min + (cp->max - cp->min) * slider_norm_from_x(r, x));
        if (fabs(v - json_num(cp->value, cp->min)) < step * 1e-3 && !commit) return;
        prop_commit(cp, wpapi_num_value(v, step), !commit);
    }
}

/* Arrow keys on a focused slider: one step (Shift: ten). */
static int customise_key(UINT vk, int shift)
{
    Ui *u = g_ui;
    int kind = HIT_KIND(u->focus), data = HIT_DATA(u->focus);
    if ((kind != HK_SLIDER && kind != HK_PSLIDER) || (vk != VK_LEFT && vk != VK_RIGHT)) return 0;
    if (rec_locked(u->focus)) return 1;
    int dir = vk == VK_RIGHT ? 1 : -1;
    if (kind == HK_SLIDER) {
        int *f = look_field(data);
        if (!f) return 1;
        *f = SP_CLAMP(*f + dir * (shift ? 10 : 1), k_look[data].min, k_look[data].max);
        look_commit(0);
    } else if (data >= 0 && data < cus.propCount) {
        CustomProp *cp = &cus.props[data];
        double step = cp->step > 0 ? cp->step : 1.0;
        double v = SP_CLAMP(json_num(cp->value, cp->min) + dir * step * (shift ? 10 : 1), cp->min, cp->max);
        prop_commit(cp, wpapi_num_value(v, step), 0);
    }
    u->focusVisible = 1;
    return 1;
}

/* ---- typing: text properties, and a precise number for a slider or colour (click its value) */

static int edit_is_hex(int id)
{
    int kind = HIT_KIND(id), data = HIT_DATA(id);
    return (kind == HK_LOOKVAL && data == SL_COUNT) ||
           (kind == HK_PVAL && data >= 0 && data < cus.propCount && cus.props[data].type == CP_COLOR);
}

/* The engine's filter; it may also rewrite the character (decimal comma becomes a dot). */
static int te_field_accepts(wchar_t *ch)
{
    int id = g_ui->textFocus;
    if (HIT_KIND(id) == HK_PTEXT || HIT_KIND(id) == HK_URL_TEXT || HIT_KIND(id) == HK_NAME) return *ch >= 32;
    if (*ch == L',' && !edit_is_hex(id)) *ch = L'.';
    return *ch && wcschr(edit_is_hex(id) ? L"0123456789abcdefABCDEF#" : L"0123456789+-.", *ch);
}

/* What a value field holds when typing starts: the bare number, or the colour as #RRGGBB. */
static int value_edit_text(int id, wchar_t *out, size_t cap)
{
    int kind = HIT_KIND(id), data = HIT_DATA(id), style;
    if (kind == HK_LOOKVAL) {
        int *f = look_field(data);
        if (data == SL_COUNT) str_printf(out, cap, L"#%06X", tint_effective());
        else if (f) str_printf(out, cap, L"%d", *f);
        return data == SL_COUNT || f;
    }
    if (kind != HK_PVAL || data < 0 || data >= cus.propCount) return 0;
    CustomProp *cp = &cus.props[data];
    if (cp->type == CP_COLOR) str_printf(out, cap, L"#%06X", wpapi_color_get(cp, &style));
    else str_printf(out, cap, L"%.6g", json_num(cp->value, cp->min));
    return cp->type == CP_COLOR || cp->type == CP_SLIDER;
}

static void edit_begin(int id, int selectAll)
{
    Ui *u = g_ui;
    if (u->textFocus == id) {           /* clicked again while typing: keep the caret blinking */
        u->caretOn = 1;
        SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL);
        return;
    }
    if (u->textFocus) pages_text_end(1);
    u->textFocus = id;
    u->searchFocus = 0;
    u->caretOn = 1;
    SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL);
    te_open(cus.edit, SP_COUNTOF(cus.edit), (int)wcslen(cus.edit), selectAll, te_field_accepts, NULL);
}

static int parse_number(const wchar_t *s, double *v)
{
    wchar_t *end = NULL;
    *v = wcstod(s, &end);
    return end && end != s && !*end;
}


/* Applies what was typed; anything that isn't a number (or colour) leaves the value as it was. */
static void edit_commit(int id)
{
    int kind = HIT_KIND(id), data = HIT_DATA(id), style;
    uint32_t rgb;
    double v;
    if (kind == HK_URL_TEXT) {
        str_copy(urlp.url, SP_COUNTOF(urlp.url), cus.edit);
        str_trim(urlp.url);
    } else if (kind == HK_NAME) {                        /* the typed text becomes the card's name */
        WallpaperEntry *e = data >= 0 && data < g_ui->viewCount ? &g_app.cfg.items[g_ui->view[data]] : NULL;
        if (e) {
            wchar_t nm[SP_NAME_LEN];
            str_copy(nm, SP_COUNTOF(nm), cus.edit);
            str_trim(nm);
            str_sanitize_line(nm);
            if (nm[0] && !str_ieq(nm, e->name)) {
                str_copy(e->name, SP_COUNTOF(e->name), nm);
                app_save_config();
            }
        }
    } else if (kind == HK_COLL_TEXT) {                   /* the marked wallpapers go into the new collection */
        int n = 0;
        str_trim(g_collName);
        for (int i = 0; i < g_app.cfg.count; i++) {
            WallpaperEntry *e = &g_app.cfg.items[i];
            if ((e->uiMark & 2) && g_collName[0]) n += config_tag_set(e, g_collName, TRUE);
            e->uiMark &= ~2;
        }
        if (n) {
            app_save_config();
            ui_on_config_changed();
        }
    } else if (kind == HK_REC_REPS) {
        if (parse_number(cus.edit, &v)) preset_reps_set(data, (int)lround(SP_CLAMP(v, 1.0, 1000.0)));   /* capped at RP_MAX_REPS there */
    } else if (kind == HK_LOOKVAL && data == SL_COUNT) {   /* tint: the colour's hue/saturation + its brightness */
        if (!wpapi_parse_rgb(cus.edit, &rgb)) return;
        float h, s, val;
        ui_rgb_hsv(col(rgb, 1.0f), &h, &s, &val);
        cus.adj.tint = rgb_of(ui_hsv(h, s, 1.0f, 1.0f));
        cus.adj.tintBrightness = (int)lroundf(val * 100.0f);
        if (!cus.adj.tintLift) cus.adj.tintLift = 30;
        look_commit(0);
    } else if (kind == HK_LOOKVAL) {
        int *f = look_field(data);
        if (!f || !parse_number(cus.edit, &v)) return;
        *f = (int)lround(SP_CLAMP(v, (double)k_look[data].min, (double)k_look[data].max));
        look_commit(0);
    } else if (data >= 0 && data < cus.propCount) {
        CustomProp *cp = &cus.props[data];
        if (kind == HK_PTEXT)
            prop_commit(cp, wpapi_str_value(cus.edit), 0);
        else if (kind == HK_PVAL && cp->type == CP_COLOR && wpapi_parse_rgb(cus.edit, &rgb)) {
            wpapi_color_get(cp, &style);
            prop_commit(cp, wpapi_color_value(rgb, style), 0);
        } else if (kind == HK_PVAL && cp->type == CP_SLIDER && parse_number(cus.edit, &v))
            prop_commit(cp, wpapi_num_value(prop_snap(cp, v), cp->step > 0 ? cp->step : 1.0), 0);
    }
}

int pages_text_char(wchar_t ch)
{
    Ui *u = g_ui;
    if (!u->textFocus) return 0;
    if (te_char(ch)) {
        u->caretOn = 1;                 /* typing shows a solid caret until the blink timer flips it */
        return 1;
    }
    return 0;
}

static void url_go(void);

static void search_notify(void);
static void settings_search_notify(void);

int pages_text_key(UINT vk, int ctrl, int shift)
{
    Ui *u = g_ui;
    if (!u->textFocus) return 0;
    int kind = HIT_KIND(u->textFocus);
    int url = kind == HK_URL_TEXT, search = kind == HK_SEARCH, store = kind == HK_STORE_TEXT;
    if (te_key(vk, ctrl, shift)) return 1;
    if (vk == VK_ESCAPE) {
        if (kind == HK_COLL_TEXT) { pages_text_end(0); return 1; }
        if (te_has_sel()) {              /* the first Escape just drops the selection */
            te_clear_sel();
            return 1;
        }
        if (search) {
            wchar_t *buf = HIT_DATA(u->textFocus) ? u->setSearch : u->search;
            if (buf[0]) {
                buf[0] = 0;
                if (HIT_DATA(u->textFocus)) settings_search_notify();
                else search_notify();     /* empty it but keep the focus */
                return 1;
            }
            return 0;                    /* nothing to clear: the shell closes the search */
        }
        if (store && storep.text[0]) {   /* empty it, keep the focus, and list the latest again */
            te_close();
            storep.text[0] = 0;
            te_open(storep.text, SP_COUNTOF(storep.text), 0, 0, NULL, store_query_changed);
            pages_store_timer();
            return 1;
        }
        pages_text_end(url || store);    /* the link field keeps what was typed and closes; the rename cancels */
        if (url) urlp.open = 0;
    } else if (vk == VK_RETURN) {
        if (kind == HK_COLL_TEXT) {
            wchar_t name[SP_COUNTOF(g_collName)];
            str_copy(name, SP_COUNTOF(name), g_collName);
            str_trim(name);
            if (!name[0]) return 1;
        }
        if (search) return 1;
        if (store) {                     /* without waiting for the pause */
            pages_store_timer();
            return 1;
        }
        pages_text_end(1);
        if (url) url_go();
    } else if (vk == VK_TAB) {
        if (kind == HK_COLL_TEXT) {
            wchar_t name[SP_COUNTOF(g_collName)];
            str_copy(name, SP_COUNTOF(name), g_collName);
            str_trim(name);
            if (!name[0]) return 1;
        }
        pages_text_end(1);               /* commit, then the shell moves focus */
        return kind == HK_COLL_TEXT;
    }
    return 1;                            /* characters arrive via WM_CHAR; consume the rest */
}

void pages_text_end(int commit)
{
    Ui *u = g_ui;
    int id = u->textFocus;
    int search = id && (HIT_KIND(id) == HK_SEARCH || HIT_KIND(id) == HK_STORE_TEXT);   /* live buffers */
    u->textFocus = 0;
    te_close();
    if (HIT_KIND(id) == HK_COLL_TEXT) {
        u->focus = 0;
        if (!commit) for (int i = 0; i < g_app.cfg.count; i++) g_app.cfg.items[i].uiMark &= ~2;
    }
    if (search) {
        u->searchFocus = 0;
        KillTimer(u->hwnd, TM_CARET);
    }
    if (commit && id && !search) edit_commit(id);
    ui_invalidate();
}

/* The search box shares the engine: its buffer is u->search, its change triggers a library rebuild. */
static void search_notify(void)
{
    Ui *u = g_ui;
    u->scrollTarget[PAGE_LIBRARY] = u->scroll[PAGE_LIBRARY] = 0.0f;
    pages_rebuild_view();
}

/* The Settings page's box (HK_SEARCH data 1) filters its rows as you type. */
static void settings_search_notify(void)
{
    Ui *u = g_ui;
    u->scrollTarget[PAGE_SETTINGS] = u->scroll[PAGE_SETTINGS] = 0.0f;
    ui_invalidate();
}

void pages_search_open(void)
{
    Ui *u = g_ui;
    int set = u->page == PAGE_SETTINGS;
    int id = HIT_ID(HK_SEARCH, set);
    if (u->textFocus != id) {
        if (u->textFocus) pages_text_end(1);
        u->searchFocus = 1;
        u->textFocus = id;
        u->caretOn = 1;
        SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL);
        if (set) te_open(u->setSearch, SP_COUNTOF(u->setSearch), (int)wcslen(u->setSearch), 0, NULL, settings_search_notify);
        else te_open(u->search, SP_COUNTOF(u->search), (int)wcslen(u->search), 0, NULL, search_notify);
    }
    ui_invalidate();
}

/* ---- import from a web link */

static void url_focus(void)
{
    Ui *u = g_ui;
    int id = HIT_ID(HK_URL_TEXT, 0);
#ifndef _WIN32
    if (!urlp.url[0]) {
        wchar_t *p = sp_clipboard_get();
        if (p) {
            wchar_t clip[SP_MAX_PATH];
            str_copy(clip, SP_COUNTOF(clip), p);
            str_trim(clip);
            if (wcslen(p) < SP_COUNTOF(clip) && wallpaper_is_url(clip) && !wcspbrk(clip, L" \t\r\n"))
                str_copy(urlp.url, SP_COUNTOF(urlp.url), clip);
            free(p);
        }
    }
#else
    if (!urlp.url[0] && OpenClipboard(u->hwnd)) {   /* a link on the clipboard is offered right away */
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        const wchar_t *p = h ? (const wchar_t *)GlobalLock(h) : NULL;
        if (p) {
            wchar_t clip[SP_MAX_PATH];
            str_copy(clip, SP_COUNTOF(clip), p);
            str_trim(clip);
            if (wcslen(p) < SP_COUNTOF(clip) && wallpaper_is_url(clip) && !wcspbrk(clip, L" \t\r\n"))
                str_copy(urlp.url, SP_COUNTOF(urlp.url), clip);
            GlobalUnlock(h);
        }
        CloseClipboard();
    }
#endif
    str_copy(cus.edit, SP_COUNTOF(cus.edit), urlp.url);
    u->focus = id;
    edit_begin(id, urlp.url[0] != 0);
    ui_invalidate();
}

static void url_go(void)
{
    UrlImportState st;
    url_import_get(&st);
    if (st.busy) {
        url_import_cancel();
        return;
    }
    if (HIT_KIND(g_ui->textFocus) == HK_URL_TEXT) pages_text_end(1);
    url_import_start(urlp.url, urlp.mode);
}

static float draw_url_panel(Ui *u, float x, float y, float w)
{
    Theme *t = &u->t;
    UrlImportState st;
    url_import_get(&st);
    if (st.finished != urlp.seen) {                 /* an import ended: a success closes the panel */
        urlp.seen = st.finished;
        if (st.lastOk) {
            urlp.open = 0;
            urlp.url[0] = 0;
            if (HIT_KIND(u->textFocus) == HK_URL_TEXT) u->textFocus = 0;
        }
    }
    float target = st.busy || (urlp.open && g_app.cfg.s.urlImport) ? 128.0f : 0.0f;
    if (u->urlTo != target) {
        u->urlFrom = u->urlH;
        u->urlTo = target;
        u->urlT0 = time_ms();
    }
    if (u->motion != 0) { u->urlH = target; u->urlT0 = 0; }
    else if (u->urlT0 > 0) {
        float dur = target > u->urlFrom ? 220.0f : 140.0f;
        float p = (float)((time_ms() - u->urlT0) / dur);
        u->urlH = u->urlFrom + (target - u->urlFrom) * ui_motion_curve(p, target ? 0 : 2);
        if (p < 1.0f) ui_animate();
        else u->urlT0 = 0;
    }
    if (u->urlH <= 0.01f) return 0.0f;
    const float h = 128.0f;
    ui_push_clip(rectf(x, y, w, u->urlH));
    ui_glass(rectf(x, y, w, h), 14, 0, 0);
    ui_icon(GL_LINK, u->fIconS, rectf(x + 14, y + 10, 24, 28), t->accent);
    ui_text(L"Import from a link", u->fBodyB, rectf(x + 44, y + 10, w - 100, 28), t->text);
    if (!st.busy) ui_button(HIT_ID(HK_URL_CLOSE, 0), rectf(x + w - 42, y + 8, 32, 32), NULL, GL_CLOSE, BTN_GHOST);

    const wchar_t *go = st.busy ? L"Cancel" : L"Import";
    float gw = ui_button_width(go, 0), fy = y + 46;
    D2D1_RECT_F f = rectf(x + 16, fy, w - 42 - gw, 36);
    int id = HIT_ID(HK_URL_TEXT, 0), editing = u->textFocus == id;
    ui_rrect(f, 9, t->field);
    ui_rrect_stroke(f, 9, editing ? 1.5f : 1.0f, editing ? t->accent : t->border);
    const wchar_t *s = editing ? cus.edit : urlp.url;
    float tx = f.left + 12, avail = f.right - f.left - 24;
    if (!s[0] && !editing) {
        ui_text(L"Paste a link", u->fBody, rectf(tx, f.top, avail, 36), t->text3);
    } else if (editing) {
        D2D1_RECT_F tr = rectf(tx, f.top + 7, avail, 36 - 14);
        te_set_layout(u->fBody, tr);
        te_draw(tr, st.busy ? t->text2 : t->text, col_a(t->accent, 0.35f), t->accent, u->caretOn);
    } else {
        ui_text(s, u->fBody, rectf(tx, f.top, avail, 36), t->text);
    }
    if (!st.busy) {
        ui_hit(id, f, 1, 2);
        ui_focus_ring(f, 9, id);
    }
    ui_button(HIT_ID(HK_URL_GO, 0), rectf(f.right + 10, fy + 1, gw, 34), go, 0, st.busy ? BTN_SECONDARY : BTN_PRIMARY);

    float ry = y + 92;
    if (st.busy) {
        D2D1_RECT_F bar = rectf(x + 16, ry + 22, w - 32, 4);
        ui_text(st.text, u->fSmall, rectf(x + 16, ry, w - 32, 18), t->text2);
        ui_rrect(bar, 2, t->track);
        if (st.percent > 0) ui_rrect(rectf(bar.left, bar.top, (bar.right - bar.left) * st.percent / 100.0f, 4), 2, t->accent);
        ui_pop_clip();
        return u->urlH + 12.0f * (u->urlH / h);
    }
    static const wchar_t *modes[] = { L"Automatic", L"Download", L"Web page" };
    float cx = x + 16;
    for (int i = 0; i < (int)SP_COUNTOF(modes); i++) {
        float cw = ui_text_width(modes[i], u->fCenter) + 30;
        ui_chip(HIT_ID(HK_URL_MODE, i), rectf(cx, ry, cw, 28), modes[i], urlp.mode == i);
        cx += cw + 8;
    }
    static const wchar_t *hints[] = { L"Plays at once in high quality, streamed into RAM. Nothing is saved.",
                                      L"Saves the best quality up to your screen's size.", L"Shows the page itself, live." };
    if (st.failed && st.text[0]) ui_text(st.text, u->fSmall, rectf(cx + 6, ry, x + w - 22 - cx, 28), t->danger);
    else ui_text(hints[SP_CLAMP(urlp.mode, 0, 2)], u->fSmall, rectf(cx + 6, ry, x + w - 22 - cx, 28), t->text3);
    ui_pop_clip();
    return u->urlH + 12.0f * (u->urlH / h);
}

/* ---- drawing */

static void look_value_text(int def, int val, wchar_t *out, size_t cap)
{
    if (def == SL_HUE) str_printf(out, cap, L"%+d°", val);
    else if (def == SL_TINTLIFT || def == SL_TINTV) str_printf(out, cap, L"%d%%", val);
    else str_printf(out, cap, L"%+d", val);
}

static void row_separator(Ui *u, float x, float y, float w)
{
    ui_line(x + 18, y, x + w - 18, y, 1.0f, u->t.separator);
}

/* A value beside its control (slider number, hex colour); click it to type a precise one.
 * Anchored at x: its right edge, or its left edge when `left`; centred in [y, y + h]. */
static void value_field(Ui *u, int id, const wchar_t *text, float x, int left, float y, float h, D2D1_COLOR_F c)
{
    Theme *t = &u->t;
    int editing = u->textFocus == id;
    float tw = ui_text_width(editing ? cus.edit : text, u->fBody), w = SP_MAX(tw, ui_text_width(text, u->fBody));
    D2D1_RECT_F f = rectf((left ? x : x - w) - 6.0f, y + h * 0.5f - 14.0f, w + 12.0f, 28.0f);
    if (editing) {
        ui_rrect(f, 6, t->field);
        ui_rrect_stroke(f, 6, 1.5f, t->accent);
        D2D1_RECT_F tr = rectf(f.left + 7.0f, f.top + 5.0f, f.right - f.left - 14.0f, f.bottom - f.top - 10.0f);
        te_set_layout(u->fBody, tr);
        te_draw(tr, t->text, col_a(t->accent, 0.35f), t->accent, u->caretOn);
    } else {
        if (ui_is_hot(id)) ui_rrect(f, 6, t->panelHover);
        ui_text(text, u->fBody, rectf((left ? x : x - tw) - 1.0f, y, tw + 2.0f, h), c);
    }
    ui_hit(id, f, 0, 2);
}

/* label | slider | value, vertically centred in one row */
static void look_slider(Ui *u, float x, float y, float w, float labelW, int def, int enabled)
{
    Theme *t = &u->t;
    int *f = look_field(def);
    int val = f ? *f : 0;
    ui_text(k_look[def].label, u->fBody, rectf(x, y, labelW, LOOK_ROW), enabled ? t->text : t->text3);
    D2D1_RECT_F sr = rectf(x + labelW, y + (LOOK_ROW - 24.0f) * 0.5f, w - labelW - 56.0f, 24.0f);
    if (enabled) {
        ui_slider(HIT_ID(HK_SLIDER, def), sr, (float)(val - k_look[def].min) / (float)(k_look[def].max - k_look[def].min));
        wchar_t v[32];
        look_value_text(def, val, v, SP_COUNTOF(v));
        value_field(u, HIT_ID(HK_LOOKVAL, def), v, x + w, 0, y, LOOK_ROW, t->text2);
    } else {
        float cy = (sr.top + sr.bottom) * 0.5f;
        ui_rrect(rectf(sr.left + 11.0f, cy - 2.0f, (sr.right - sr.left) - 22.0f, 4.0f), 2.0f, col_a(t->track, 0.5f));
        text_right(L"n/a", u->fBody, x + w, y, LOOK_ROW, t->text3);
    }
}

/* ---- recordings: the buttons on a section's title row, and its graph view */

#define GL_TRASH 0xE74D

static void icon_button(Ui *u, int id, D2D1_RECT_F r, wchar_t glyph, D2D1_COLOR_F c)
{
    if (ui_is_hot(id)) ui_rrect(r, 8, u->t.panelHover);
    if (glyph) ui_icon(glyph, u->fIconS, r, c);
    ui_hit(id, r, 1, 1);
    ui_focus_ring(r, 8, id);
}

/* Right end of the title row at y: record (or stop while recording), then edit and delete once there is one. */
static void rec_header(Ui *u, float x, float y, float w, int sec)
{
    Theme *t = &u->t;
    float s = 30.0f, bx = x + w - s, by = y - 8.0f;
    if (cus.take && cus.takeSec == sec) {
        int id = HIT_ID(HK_REC, sec);
        D2D1_RECT_F r = rectf(bx, by, s, s);
        icon_button(u, id, r, 0, t->danger);
        float breathe = 1.0f;
        if (u->motion == 0) {
            float phase = (float)fmod(time_ms() / 1200.0, 1.0);
            breathe = 0.82f + 0.18f * (1.0f - fabsf(phase * 2.0f - 1.0f));
            ui_rrect_stroke(rectf(bx + 3, by + 3, s - 6, s - 6), 12, 2, col_a(t->danger, 0.35f * breathe));
        }
        float dot = 12.0f * breathe;
        ui_rrect(rectf(bx + (s - dot) * 0.5f, by + (s - dot) * 0.5f, dot, dot), 2.5f, t->danger); /* stop */
        wchar_t tm[48];
        int secs = (int)wprec_take_seconds(cus.take);
        str_printf(tm, SP_COUNTOF(tm), L"Recording  %d:%02d", secs / 60, secs % 60);
        text_right(tm, u->fSmall, bx - 8, by, s, t->danger);
        ui_animate();                                /* the clock */
        return;
    }
    if (cus.rec[sec].n) {
        icon_button(u, HIT_ID(HK_REC_DEL, sec), rectf(bx, by, s, s), GL_TRASH, t->text2);
        bx -= s + 2;
        icon_button(u, HIT_ID(HK_REC_EDIT, sec), rectf(bx, by, s, s), GL_SETTINGS, cus.graphs[sec] ? t->accent : t->text2);
        bx -= s + 2;
        int paused = cus.rec[sec].paused > 0;
        icon_button(u, HIT_ID(HK_REC_PAUSE, sec), rectf(bx, by, s, s), paused ? GL_PLAY : GL_PAUSE, paused ? t->accent : t->text2);
        bx -= s + 2;
        if (!paused) ui_animate();                   /* the controls follow the playback */
    }
    int id = HIT_ID(HK_REC, sec);
    icon_button(u, id, rectf(bx, by, s, s), 0, t->danger);
    ui_circle(bx + s * 0.5f, by + s * 0.5f, 6.0f, t->danger);                         /* record */
}

static void rec_track_label(const RecTrack *tk, int sec, wchar_t *out, size_t cap)
{
    if (sec == REC_VOLUME && !strcmp(tk->key, "volume")) { str_copy(out, cap, L"Volume"); return; }
    if (sec == REC_LOOK) {
        if (!strcmp(tk->key, "tint")) { str_copy(out, cap, L"Tint colour"); return; }
        for (int i = 0; i < (int)SP_COUNTOF(k_lookKeys); i++) {
            if (strcmp(tk->key, k_lookKeys[i].key)) continue;
            int def = k_lookKeys[i].def;
            str_printf(out, cap, def == SL_TINTLIFT ? L"Tint strength" : def == SL_TINTV ? L"Tint brightness" : L"%ls", k_look[def].label);
            return;
        }
    }
    for (int i = 0; i < cus.propCount; i++)
        if (!strcmp(cus.props[i].name, tk->key)) { str_copy(out, cap, cus.props[i].label); return; }
    wchar_t *w = wide_from_utf8(tk->key, -1);
    str_copy(out, cap, w ? w : L"?");
    free(w);
}

/* A track's value at the playhead, as text. */
static void rec_value_text(const RecTrack *tk, int n, double pos, wchar_t *out, size_t cap)
{
    double v = wprec_num(tk, n, pos);
    if (tk->kind == RT_COLOR) str_printf(out, cap, L"#%06X", (unsigned)v & 0xFFFFFF);
    else if (tk->kind == RT_BOOL) str_copy(out, cap, v >= 0.5 ? L"On" : L"Off");
    else if (tk->kind == RT_NUM) str_printf(out, cap, L"%.4g", v);
    else {
        JVal *j = wprec_value(tk, n, pos);
        if (j && j->t == J_STR) json_str_w(j, out, cap);
        else str_printf(out, cap, L"%.4g", json_num(j, 0));
        json_free(j);
    }
}

#define rec_norm wprec_norm

static float draw_rec_graphs(Ui *u, float x, float y, float w, int sec)
{
    Theme *t = &u->t;
    Rec *r = &cus.rec[sec];
    const float top = 62.0f, rowH = 66.0f, labelW = 170.0f;
    float card = top + r->count * rowH + 10.0f;
    ui_glass(rectf(x, y, w, card), 14, 0, 0);

    /* speed, smoothing, length, done */
    wchar_t v[48];
    float cx = x + 18, sw = SP_MIN(170.0f, (w - 420.0f) / 2.0f);
    ui_text(L"Speed", u->fBody, rectf(cx, y, 60, 56), t->text);
    ui_slider(HIT_ID(HK_REC_SPEED, sec), rectf(cx + 56, y + 16, sw, 24), (float)(log(r->speed / 0.25) / log(16.0)));
    str_printf(v, SP_COUNTOF(v), L"%.2f×", r->speed);
    ui_text(v, u->fBody, rectf(cx + 62 + sw, y, 60, 56), t->text2);
    cx += 62 + sw + 66;
    ui_text(L"Smooth", u->fBody, rectf(cx, y, 70, 56), t->text);
    ui_slider(HIT_ID(HK_REC_SMOOTH, sec), rectf(cx + 66, y + 16, sw, 24), r->smooth / 100.0f);
    str_printf(v, SP_COUNTOF(v), L"%d%%", r->smooth);
    ui_text(v, u->fBody, rectf(cx + 72 + sw, y, 50, 56), t->text2);
    float bw = ui_button_width(L"Done", GL_CHECK);
    ui_button(HIT_ID(HK_REC_EDIT, sec), rectf(x + w - 14 - bw, y + 12, bw, 32), L"Done", GL_CHECK, BTN_SECONDARY);
    str_printf(v, SP_COUNTOF(v), L"%.1f s loop", r->n / (double)REC_RATE / r->speed);
    text_right(v, u->fSmall, x + w - 26 - bw, y, 56, t->text3);

    double pos = wprec_pos(r, wprec_now());
    for (int i = 0; i < r->count; i++) {
        RecTrack *tk = &r->t[i];
        float ry = y + top + i * rowH;
        row_separator(u, x, ry - 4, w);
        wchar_t label[80], val[64];
        rec_track_label(tk, sec, label, SP_COUNTOF(label));
        rec_value_text(tk, r->n, pos, val, SP_COUNTOF(val));
        ui_text(label, u->fBody, rectf(x + 18, ry + 8, labelW - 24, 20), t->text);
        float tx = x + 18;
        if (tk->kind == RT_COLOR) {                  /* the colour now, as a swatch beside its changing #RRGGBB */
            ui_rrect(rectf(tx, ry + 33, 16, 16), 4, col((uint32_t)wprec_num(tk, r->n, pos), 1.0f));
            tx += 22;
        }
        ui_text(val, u->fSmall, rectf(tx, ry + 31, labelW - 24, 20), t->text2);

        D2D1_RECT_F g = rectf(x + labelW, ry + 4, w - labelW - 18, rowH - 14);
        int id = HIT_ID(HK_REC_GRAPH, sec | (i << 2));
        ui_rrect(g, 8, t->field);
        if (tk->kind != RT_COLOR && ui_is_hot(id)) ui_rrect_stroke(g, 8, 1, t->accent);
        float gx = g.left + 6, gw = (g.right - g.left) - 12, gy = g.top + 6, gh = (g.bottom - g.top) - 12;
        const float *s = tk->play ? tk->play : tk->v;
        static const uint32_t chCol[3] = { 0x4A8CFF, 0x3DDC84, 0xFF5A5A };         /* blue, green, red */
        int lines = tk->kind == RT_COLOR ? 3 : 1;
        for (int ch = 0; ch < lines; ch++) {
            D2D1_COLOR_F lc = tk->kind == RT_COLOR ? col(chCol[ch], 0.95f) : t->accent;
            float px = gx, py = 0;
            for (float dx = 0; dx <= gw; dx += 2.0f) {
                int k = SP_CLAMP((int)(dx / gw * r->n), 0, r->n - 1);
                float ny = gy + gh - SP_CLAMP(rec_norm(tk, s[k], ch), 0.0f, 1.0f) * gh;
                if (dx > 0) ui_line(px, py, gx + dx, ny, 1.6f, lc);
                px = gx + dx;
                py = ny;
            }
        }
        float hx = gx + (float)(pos / r->n) * gw;                                      /* playhead */
        if (u->motion == 0 && r->paused <= 0) {
            float trail = SP_MIN(16.0f, (float)(0.06 * REC_RATE * r->speed / r->n) * gw);
            for (int k = 1; k <= 3; k++)
                ui_line(hx - trail * k / 3.0f, g.top + 2, hx - trail * k / 3.0f, g.bottom - 2,
                        1.5f, col_a(t->accent, 0.12f * (4 - k) / 3.0f));
        }
        ui_line(hx, g.top + 2, hx, g.bottom - 2, 1.5f, col_a(t->text, 0.7f));
        ui_circle(hx, g.top + 4, 2.5f, t->accent);
        if (tk->kind != RT_COLOR) ui_hit(id, g, 0, 3);
    }
    ui_animate();                                    /* the playhead and the values move */
    return y + card + 26.0f;
}

/* ---- graph presets: right-click a track's graph for a shape that fills its loop (LFO shapes and easing curves).
 * They become the recording's samples, so Speed and Smooth work on them as on anything recorded. */

/* Fill the whole loop of a track with preset p (wprec_apply_preset) and save it. */
static void rec_apply_preset(int sec, int ti, int p)
{
    if (wprec_apply_preset(&cus.rec[sec], ti, p, (unsigned)time_ms() | 1u)) rec_save_edit(sec);
}

static void rec_presets_open(int data)
{
    Ui *u = g_ui;
    int sec = data & 3, ti = data >> 2;
    if (!cus.rec[sec].n || ti < 0 || ti >= cus.rec[sec].count || cus.rec[sec].t[ti].kind == RT_COLOR) return;
    cus.presetOpen = 1;
    cus.presetEdit = 0;
    cus.presetFor = data;
    cus.presetX = u->mx;
    cus.presetY = u->my;
    cus.presetScroll = u->scroll[PAGE_CUSTOMIZE];
    u->presetAt = time_ms();
    ui_animate();
    ui_invalidate();
}

int pages_escape(void)
{
    if (g_ui->page == PAGE_LIBRARY && selected_count()) {
        select_clear();
        ui_invalidate();
        return 1;
    }
    if (!cus.presetOpen) return 0;
    cus.presetOpen = 0;
    ui_invalidate();
    return 1;
}

/* The presets over everything: a picture of each shape; a click outside closes it. Right-click one for its repeat
 * count: - and + at its foot (hits data RP_COUNT + i and 2 * RP_COUNT + i). */
static void draw_rec_presets(Ui *u)
{
    if (!cus.presetOpen) return;
    int sec = cus.presetFor & 3, ti = cus.presetFor >> 2;
    Rec *rec = &cus.rec[sec];
    if (u->page != PAGE_CUSTOMIZE || !cus.graphs[sec] || !rec->n || ti >= rec->count ||
        fabsf(u->scroll[PAGE_CUSTOMIZE] - cus.presetScroll) > 0.5f) {
        cus.presetOpen = 0;
        return;
    }
    Theme *t = &u->t;
    const int cols = 4, rows = (RP_COUNT + cols - 1) / cols;
    const float tw = 112.0f, th = 84.0f, gap = 8.0f, pad = 14.0f, head = 46.0f;
    float pw = pad * 2 + cols * tw + (cols - 1) * gap, ph = head + rows * th + (rows - 1) * gap + pad;
    float px = SP_MAX(SP_MIN(cus.presetX, u->w - pw - 8.0f), SIDEBAR_W + 8.0f);
    float py = SP_MAX(SP_MIN(cus.presetY, u->h - ph - 8.0f), 8.0f);
    float elapsed = (float)(time_ms() - u->presetAt);
    float enter = u->motion == 2 ? 1.0f : ui_motion_curve(elapsed / (u->motion == 1 ? 120.0f : 200.0f), 0);
    if (u->motion == 0 && elapsed < 640.0f) ui_animate();

    ui_fill(rectf(0, 0, u->w, u->h), col_a(t->scrim, t->scrim.a * 0.5f * enter));
    ui_hit(HIT_ID(HK_REC_PRESET, -1), rectf(0, 0, u->w, u->h), 0, 0);
    if (u->motion == 0 && enter < 1.0f) {
        float scale = 0.97f + 0.03f * enter;
        float cx = px + pw * 0.5f, cy = py + ph * 0.5f;
        D2D1_MATRIX_3X2_F m = { scale, 0, 0, scale, cx * (1.0f - scale), cy * (1.0f - scale) + 6.0f * (1.0f - enter) };
        ID2D1RenderTarget_SetTransform((ID2D1RenderTarget *)u->rt, &m);
    }
    float savedAlpha = u->alpha;
    u->alpha *= enter;
    D2D1_RECT_F pr = rectf(px, py, pw, ph);
    ui_rrect(pr, 14, t->bg);
    ui_glass(pr, 14, 0, 1);
    ui_hit(HIT_ID(HK_REC_PRESET, -2), pr, 0, 0);
    wchar_t label[80], title[120];
    rec_track_label(&rec->t[ti], sec, label, SP_COUNTOF(label));
    str_printf(title, SP_COUNTOF(title), L"Presets \u00b7 %ls", label);
    ui_text(title, u->fBodyB, rectf(px + pad + 2, py + 6, pw - pad * 2, head - 8), t->text);

    for (int i = 0; i < RP_COUNT; i++) {
        float tx = px + pad + (i % cols) * (tw + gap), ty = py + head + (i / cols) * (th + gap);
        int id = HIT_ID(HK_REC_PRESET, i), hot = ui_is_hot(id);
        D2D1_RECT_F tr = rectf(tx, ty, tw, th);
        ui_rrect(tr, 10, hot ? t->panelHover : t->field);
        if (hot) ui_rrect_stroke(tr, 10, 1, t->accent);
        float gx = tx + 12, gw = tw - 24, gy = ty + 12, gh = th - 40;
        ui_line(gx, gy + gh, gx + gw, gy + gh, 1.0f, col_a(t->text3, 0.35f));   /* baseline */
        float lx = gx, ly = 0;
        float graphP = u->motion == 0 ? ui_motion_curve((elapsed - i * 20.0f) / 180.0f, 0) : 1.0f;
        for (float dx = 0; dx <= gw * graphP + 0.01f; dx += 1.5f) {
            float ny = gy + gh - preset_at(i, dx / gw, 7u) * gh;
            if (dx > 0) ui_line(lx, ly, gx + dx, ny, 1.8f, hot ? t->accent : col_a(t->accent, 0.85f));
            lx = gx + dx;
            ly = ny;
        }
        ui_hit(id, tr, 1, 1);
        ui_focus_ring(tr, 10, id);
        wchar_t name[48];
        int reps = preset_reps(i);
        if (cus.presetEdit == i + 1) {                 /* - ×n + */
            float by = ty + th - 28, bs = 24;
            int idm = HIT_ID(HK_REC_PRESET, RP_COUNT + i), idp = HIT_ID(HK_REC_PRESET, 2 * RP_COUNT + i);
            D2D1_RECT_F rm = rectf(tx + 6, by, bs, bs), rp = rectf(tx + tw - 6 - bs, by, bs, bs);
            ui_rrect(rm, 6, ui_is_hot(idm) ? t->accent : t->chip);
            ui_rrect(rp, 6, ui_is_hot(idp) ? t->accent : t->chip);
            ui_text(L"\u2212", u->fCenterS, rm, reps > 1 ? (ui_is_hot(idm) ? t->onAccent : t->text) : t->text3);
            ui_text(L"+", u->fCenterS, rp, reps < RP_MAX_REPS ? (ui_is_hot(idp) ? t->onAccent : t->text) : t->text3);
            ui_hit(idm, rm, 0, 1);
            ui_hit(idp, rp, 0, 1);
            int idv = HIT_ID(HK_REC_REPS, i);          /* the number: click to type one */
            str_printf(name, SP_COUNTOF(name), L"%d", reps);
            /* "×" and the number centred together between - and + */
            float nw = SP_MAX(ui_text_width(u->textFocus == idv ? cus.edit : name, u->fBody), ui_text_width(name, u->fBody));
            float xw = ui_text_width(L"\u00d7", u->fBody), gx0 = tx + (tw - (xw + 3.0f + nw)) * 0.5f;
            ui_text(L"\u00d7", u->fBody, rectf(gx0, ty + th - 30, xw + 1.0f, 28), t->text2);
            value_field(u, idv, name, gx0 + xw + 3.0f, 1, ty + th - 30, 28, t->text);
        } else {
            if (reps > 1) str_printf(name, SP_COUNTOF(name), L"%ls \u00d7%d", k_presetNames[i], reps);
            else str_copy(name, SP_COUNTOF(name), k_presetNames[i]);
            ui_text(name, u->fCenterS, rectf(tx, ty + th - 26, tw, 20), hot ? t->text : t->text2);
        }
    }
    u->alpha = savedAlpha;
    if (u->motion == 0 && enter < 1.0f) {
        D2D1_MATRIX_3X2_F identity = { 1, 0, 0, 1, 0, 0 };
        ID2D1RenderTarget_SetTransform((ID2D1RenderTarget *)u->rt, &identity);
    }
}

static float draw_look_section(Ui *u, float x, float y, float w, const WallpaperEntry *e)
{
    Theme *t = &u->t;
    int web = e->type == WP_HTML;
    y = section(u, x, y, L"LOOK & COLOUR");
    rec_header(u, x, y - 24, w, REC_LOOK);
    if (cus.graphs[REC_LOOK] && cus.rec[REC_LOOK].n) return draw_rec_graphs(u, x, y, w, REC_LOOK);
    const int rows[] = { SL_BRIGHT, SL_CONTRAST, SL_SAT, SL_HUE, SL_GAMMA };
    /* the tint band fits the wheel and the column beside it: title, two sliders, the swatch row */
    int resettable = adjust_active(&cus.adj) || cus.adj.tint != adjust_defaults().tint || cus.adj.tintBrightness != 100;
    float tintH = SP_MAX(DISC_R * 2.0f + 40.0f, 22.0f + 28.0f + LOOK_ROW * 2.0f + 22.0f + 18.0f), footH = resettable ? 52.0f : 0.0f;
    float card = (float)SP_COUNTOF(rows) * LOOK_ROW + 8.0f + tintH + footH;
    ui_glass(rectf(x, y, w, card), 14, 0, 0);

    float ry = y + 4.0f;
    for (int i = 0; i < (int)SP_COUNTOF(rows); i++) {
        if (i) row_separator(u, x, ry, w);
        look_slider(u, x + 18, ry, w - 36, LABEL_W, rows[i], !(web && rows[i] == SL_GAMMA));
        ry += LOOK_ROW;
    }
    ry += 4.0f;
    row_separator(u, x, ry, w);

    /* tint: hue/saturation wheel + strength and brightness of the colour */
    float discCx = x + 18 + DISC_R + 6.0f, discCy = ry + tintH * 0.5f;
    float hue, sat, val;
    ui_rgb_hsv(col(cus.adj.tint, 1.0f), &hue, &sat, &val);
    ui_disc(HIT_ID(HK_DISC, 0), discCx, discCy, DISC_R, hue, sat);
    float colX = discCx + DISC_R + 30.0f, colW = x + w - 18 - colX;
    float cy = ry + 22.0f;
    ui_text(L"Tint", u->fBodyB, rectf(colX, cy, colW, 20), t->text);
    look_slider(u, colX, cy + 28, colW, 96.0f, SL_TINTLIFT, 1);
    look_slider(u, colX, cy + 28 + LOOK_ROW - 6.0f, colW, 96.0f, SL_TINTV, 1);
    uint32_t eff = tint_effective();
    D2D1_RECT_F sw = rectf(colX, cy + 28 + LOOK_ROW * 2.0f - 4.0f, 26, 26);
    ui_rrect(sw, 7, col(eff, 1.0f));
    ui_rrect_stroke(sw, 7, 1, t->border);
    wchar_t hex[16];
    str_printf(hex, SP_COUNTOF(hex), L"#%06X", eff);
    value_field(u, HIT_ID(HK_LOOKVAL, SL_COUNT), hex, colX + 40, 1, sw.top, 26, t->text2);
    ry += tintH;

    /* footer, once something differs from the defaults: reset */
    if (resettable) {
        row_separator(u, x, ry, w);
        float bw = ui_button_width(L"Reset look", GL_REFRESH);
        ui_button(HIT_ID(HK_RESET_LOOK, 0), rectf(x + w - 14 - bw, ry + 10, bw, 32), L"Reset look", GL_REFRESH, BTN_GHOST);
    }
    if (rec_shown(REC_LOOK)) ui_rrect(rectf(x, y, w, card), 14, col_a(t->bg, 0.4f));      /* the recording sets these */
    return y + card + 26.0f;
}

/* ---- layout: where the picture sits on the display and what fills the rest. The editor is the display in
 * small: drag the picture to move it, an edge or corner to size it (Shift keeps its shape; edges snap to the
 * display's edges and centre). Presets compute the rect; a drag makes it Custom. */

static struct {
    D2D1_RECT_F canvas;                /* the display, as last drawn */
    float       start[4];              /* the rect when the drag began */
    float       box[4];                /* the editor's view (display fractions: x0 y0 x1 y1): the display and the picture */
    int         frozen;                /* a drag holds the view still */
} g_lay;

/* Undo / redo for the layout: every settled change (not each step of a drag), per wallpaper */
#define LAY_HIST 40
static struct {
    wchar_t         id[SP_COUNTOF(((WallpaperEntry *)0)->id)];
    WallpaperLayout s[LAY_HIST];
    int             n, at;
} g_hist;

static void hist_sync(const WallpaperEntry *e)       /* a new wallpaper (or none yet): its history starts here */
{
    if (e && !str_ieq(g_hist.id, e->id)) {
        str_copy(g_hist.id, SP_COUNTOF(g_hist.id), e->id);
        g_hist.s[0] = cus.layout;
        g_hist.n = 1;
        g_hist.at = 0;
    }
}

static void hist_push(void)
{
    if (g_hist.n && !memcmp(&g_hist.s[g_hist.at], &cus.layout, sizeof cus.layout)) return;
    g_hist.n = g_hist.at + 1;
    if (g_hist.n == LAY_HIST) {
        memmove(g_hist.s, g_hist.s + 1, sizeof g_hist.s[0] * (LAY_HIST - 1));
        g_hist.n--;
    }
    g_hist.s[g_hist.n++] = cus.layout;
    g_hist.at = g_hist.n - 1;
}

static void layout_display(int *dw, int *dh)
{
    Ui *u = g_ui;
    RECT b = { 0, 0, 1920, 1080 };
    if (g_app.monCount && g_app.cfg.s.displayMode == DM_SPAN) {
        b = g_app.mons[0].rect;
        for (int i = 1; i < g_app.monCount; i++) UnionRect(&b, &b, &g_app.mons[i].rect);
    } else if (g_app.monCount) {
        b = g_app.mons[target_id() && u->target >= 0 && u->target < g_app.monCount ? u->target : 0].rect;
    }
    *dw = SP_MAX((int)(b.right - b.left), 1);
    *dh = SP_MAX((int)(b.bottom - b.top), 1);
}

static void layout_now(float r[4])
{
    int dw, dh;
    layout_display(&dw, &dh);
    layout_rect(&cus.layout, cus.srcW, cus.srcH, dw, dh, r);
}

static void layout_commit(int live)
{
    ui_invalidate();
    WallpaperEntry *e = customise_entry();
    double now = time_ms();
    if (!e) return;
    if (!live) {
        hist_sync(e);
        hist_push();
    }
    if (live && now - cus.lastSend < LIVE_MS) return;
    cus.lastSend = now;
    wpapi_save_layout(e->id, &cus.layout);
    app_apply_customise();
}

static int layout_history(int step)
{
    WallpaperEntry *e = customise_entry();
    if (!e) return 0;
    hist_sync(e);
    int at = g_hist.at + step;
    if (at < 0 || at >= g_hist.n) return 0;
    g_hist.at = at;
    cus.layout = g_hist.s[at];
    ui_invalidate();
    cus.lastSend = time_ms();
    wpapi_save_layout(e->id, &cus.layout);
    app_apply_customise();
    return 1;
}

static float snap(float v, float d)
{
    static const float k[] = { 0.0f, 0.5f, 1.0f };
    for (int i = 0; i < 3; i++)
        if (fabsf(v - k[i]) < d) return k[i];
    return v;
}

static void layout_drag(int op, float x, float y, int commit)
{
    Ui *u = g_ui;
    float cw = SP_MAX(g_lay.canvas.right - g_lay.canvas.left, 1.0f), ch = SP_MAX(g_lay.canvas.bottom - g_lay.canvas.top, 1.0f);
    if (x == u->pressX && y == u->pressY && !commit) {
        layout_now(g_lay.start);
        g_lay.frozen = 1;
        return;
    }
    if (commit) g_lay.frozen = 0;
    const float *s = g_lay.start;
    float dx = (x - u->pressX) / cw, dy = (y - u->pressY) / ch, sx = 8.0f / cw, sy = 8.0f / ch;
    int shift = GetKeyState(VK_SHIFT) < 0;
    float L = s[0], T = s[1], R = s[0] + s[2], B = s[1] + s[3];
    if (!op) {                                         /* move: the edges or the centre snap */
        float w = s[2], h = s[3];
        L = s[0] + dx;
        T = s[1] + dy;
        if (!shift) {
            float a = snap(L, sx), b = snap(L + w, sx) - w, c = snap(L + w * 0.5f, sx) - w * 0.5f;
            L = a != L ? a : b != L ? b : c;
            a = snap(T, sy), b = snap(T + h, sy) - h, c = snap(T + h * 0.5f, sy) - h * 0.5f;
            T = a != T ? a : b != T ? b : c;
        }
        R = L + w;
        B = T + h;
    } else {
        if (op & 1) L = shift ? L + dx : snap(L + dx, sx);
        if (op & 2) R = shift ? R + dx : snap(R + dx, sx);
        if (op & 4) T = shift ? T + dy : snap(T + dy, sy);
        if (op & 8) B = shift ? B + dy : snap(B + dy, sy);
        const float m = 0.02f;
        if (R - L < m) { if (op & 1) L = R - m; else R = L + m; }
        if (B - T < m) { if (op & 4) T = B - m; else B = T + m; }
        if (shift && s[2] > 0 && s[3] > 0) {           /* keep the shape */
            float a = s[3] / s[2], w = R - L, h = B - T;
            if ((op & 3) && (op & 12)) {
                float k = SP_MAX(w / s[2], h / s[3]);
                w = s[2] * k;
                h = s[3] * k;
                if (op & 1) L = R - w; else R = L + w;
                if (op & 4) T = B - h; else B = T + h;
            } else if (op & 3) {
                float cy = s[1] + s[3] * 0.5f;
                h = w * a;
                T = cy - h * 0.5f;
                B = T + h;
            } else {
                float cx = s[0] + s[2] * 0.5f;
                w = h / a;
                L = cx - w * 0.5f;
                R = L + w;
            }
        }
    }
    float n[4] = { L, T, R - L, B - T };
    if (cus.layout.mode == LAYOUT_CUSTOM && !memcmp(n, cus.layout.rect, sizeof n) && !commit) return;
    cus.layout.mode = LAYOUT_CUSTOM;
    memcpy(cus.layout.rect, n, sizeof n);
    layout_commit(!commit);
}

/* A depth page is its picture: it takes every preset and border like an image does. */
static int layout_is_page(const WallpaperEntry *e)
{
    return e->type == WP_HTML && !(e->flags & WPFLAG_DEPTH);
}

static float draw_wp_layout_section(Ui *u, float x, float y, float w, const WallpaperEntry *e)
{
    static const wchar_t *modes[] = { L"Fill", L"Fit", L"Width", L"Height", L"Stretch", L"Original" };
    static const wchar_t *fills[] = { L"Black", L"Blur", L"Mirror", L"Edges", L"Colour" };
    static const wchar_t *pageFills[] = { L"Black", L"Colour" };
    static const int pageFillData[] = { LFILL_BLACK, LFILL_COLOR };
    Theme *t = &u->t;
    int page = layout_is_page(e), dw, dh;
    hist_sync(e);
    layout_display(&dw, &dh);
    float r[4];
    layout_rect(&cus.layout, cus.srcW, cus.srcH, dw, dh, r);
    float segW = SP_CLAMP((w - 36.0f - 130.0f) / 6.0f, 52.0f, 80.0f);
    float aw = w - 36.0f, ah = SP_MIN(300.0f, aw * dh / dw);          /* the editor's area */
    float card = 62.0f + ah + 44.0f + 62.0f;
    y = section(u, x, y, L"LAYOUT");
    ui_glass(rectf(x, y, w, card), 14, 0, 0);

    row_label(u, x, y, w - 6 * segW - 52, L"Size", cus.layout.mode == LAYOUT_CUSTOM ? L"Custom" : NULL);
    static const wchar_t *pageModes[] = { L"Full" };
    segmented(u, x + w - 18 - 6 * segW, y + 15, HK_LAYOUT_MODE, page ? pageModes : modes, page ? 1 : 6,
              cus.layout.mode == LAYOUT_CUSTOM ? -1 : cus.layout.mode, segW, NULL);

    /* the view: the display and the whole picture (zoomed out when the picture runs past the display), held still
     * while a drag lasts so the picture follows the pointer */
    if (!(g_lay.frozen && HIT_KIND(u->pressed) == HK_LAYOUT_PIC)) {
        g_lay.frozen = 0;
        g_lay.box[0] = SP_MAX(SP_MIN(0.0f, r[0]), -3.0f);
        g_lay.box[1] = SP_MAX(SP_MIN(0.0f, r[1]), -3.0f);
        g_lay.box[2] = SP_MIN(SP_MAX(1.0f, r[0] + r[2]), 4.0f);
        g_lay.box[3] = SP_MIN(SP_MAX(1.0f, r[1] + r[3]), 4.0f);
    }
    const float *bx = g_lay.box;
    float pad = 10.0f;                                               /* room for the handles */
    float k = SP_MIN((aw - 2 * pad) / ((bx[2] - bx[0]) * dw), (ah - 2 * pad) / ((bx[3] - bx[1]) * dh));
    float cw = dw * k, ch = dh * k;
    D2D1_RECT_F area = rectf(x + 18.0f, y + 62.0f, aw, ah);
    float ox = area.left + (aw - (bx[2] - bx[0]) * cw) * 0.5f - bx[0] * cw;
    float oy = area.top + (ah - (bx[3] - bx[1]) * ch) * 0.5f - bx[1] * ch;
    D2D1_RECT_F cv = rectf(ox, oy, cw, ch);
    g_lay.canvas = cv;
    int fill = page && cus.layout.fill != LFILL_COLOR ? LFILL_BLACK : cus.layout.fill;
    uint32_t c = cus.layout.color;
    float aspect = cus.srcW > 0 && cus.srcH > 0 ? (float)cus.srcW / cus.srcH : (float)dw / dh;
    if (page) aspect = (float)dw / dh;
    D2D1_RECT_F pic = rectf(cv.left + r[0] * cw, cv.top + r[1] * ch, r[2] * cw, r[3] * ch);

    ui_push_clip(area);
    ui_draw_thumb_stretch(e, pic, aspect, 0.28f);                    /* what falls off the display, faint */
    ui_pop_clip();
    ui_push_clip(cv);
    ui_rrect(cv, 0, fill == LFILL_COLOR ? col(c, 1.0f) : col(0x000000, 1.0f));
    if (fill == LFILL_BLUR || fill == LFILL_MIRROR || fill == LFILL_EDGES) {   /* the border as the wallpaper draws it */
        float cover[4];
        layout_rect(NULL, cus.srcW, cus.srcH, dw, dh, cover);
        ui_draw_thumb_border(e, pic, cv, rectf(cv.left + cover[0] * cw, cv.top + cover[1] * ch, cover[2] * cw, cover[3] * ch),
                             aspect, fill);
    }
    if (!ui_draw_thumb_stretch(e, pic, aspect, 1.0f)) ui_rrect(pic, 0, t->chip);
    ui_pop_clip();
    ui_rrect_stroke(cv, 0, 1, col(0xFFFFFF, 0.55f));               /* the display's edge */

    int pressedPic = HIT_KIND(u->pressed) == HK_LAYOUT_PIC;
    ui_rrect_stroke(pic, 0, 1.5f, col_a(t->accent, pressedPic || ui_is_hot(HIT_ID(HK_LAYOUT_PIC, 0)) ? 1.0f : 0.75f));
    D2D1_RECT_F grab = { SP_MAX(pic.left, area.left), SP_MAX(pic.top, area.top), SP_MIN(pic.right, area.right),
                         SP_MIN(pic.bottom, area.bottom) };
    if (grab.right > grab.left + 2 && grab.bottom > grab.top + 2) ui_hit(HIT_ID(HK_LAYOUT_PIC, 0), grab, 0, 4);
    /* the handles, on the picture's own edges; corners last so they win */
    float hx[3] = { pic.left, (pic.left + pic.right) * 0.5f, pic.right }, hy[3] = { pic.top, (pic.top + pic.bottom) * 0.5f, pic.bottom };
    static const int ops[3][3] = { { 5, 4, 6 }, { 1, 0, 2 }, { 9, 8, 10 } };
    static const int curs[3][3] = { { 5, 8, 6 }, { 7, 0, 7 }, { 6, 8, 5 } };
    for (int pass = 0; pass < 2; pass++)
        for (int j = 0; j < 3; j++)
            for (int i = 0; i < 3; i++) {
                int op = ops[j][i], corner = (op & 3) && (op & 12);
                if (!op || corner != pass) continue;
                D2D1_RECT_F hr = rectf(hx[i] - 7, hy[j] - 7, 14, 14);
                if (!corner) {                     /* an edge: the whole side, minus the corners */
                    if (op & 3) hr = (D2D1_RECT_F){ hx[i] - 5, pic.top + 8, hx[i] + 5, pic.bottom - 8 };
                    else hr = (D2D1_RECT_F){ pic.left + 8, hy[j] - 5, pic.right - 8, hy[j] + 5 };
                }
                ui_hit(HIT_ID(HK_LAYOUT_PIC, op), hr, 0, curs[j][i]);
                if (corner || (op & 3 ? pic.bottom - pic.top : pic.right - pic.left) > 40) {
                    D2D1_RECT_F dot = rectf(hx[i] - 4, hy[j] - 4, 8, 8);
                    ui_rrect(dot, 2, col(0xFFFFFF, 1.0f));
                    ui_rrect_stroke(dot, 2, 1, t->accent);
                }
            }

    float by = area.bottom + 6.0f;
    wchar_t cap[120];
    str_printf(cap, SP_COUNTOF(cap), L"%d × %d on a %d × %d display",
               (int)lroundf(r[2] * dw), (int)lroundf(r[3] * dh), dw, dh);
    float rw = ui_button_width(L"Reset", GL_REFRESH);     /* undo and redo: Ctrl+Z, Ctrl+Y */
    ui_text(cap, u->fBody, rectf(x + 18, by + 4, w - 36 - rw - 16, 24), t->text2);
    ui_button(HIT_ID(HK_LAYOUT_RESET, 0), rectf(x + w - 18 - rw, by, rw, 32), L"Reset", GL_REFRESH, BTN_GHOST);

    float ry = area.bottom + 44.0f;
    row_separator(u, x, ry, w);
    int nf = page ? 2 : 5, sel = page ? (fill == LFILL_COLOR) : fill;
    float sw = 34.0f, fw = SP_CLAMP((w - 36.0f - 130.0f - sw - 10.0f) / nf, 52.0f, 80.0f);
    row_label(u, x, ry, w - nf * fw - sw - 62, L"Border", NULL);
    segmented(u, x + w - 18 - nf * fw - sw - 10, ry + 15, HK_LAYOUT_FILL, page ? pageFills : fills, nf, sel, fw,
              page ? pageFillData : NULL);
    D2D1_RECT_F sr = rectf(x + w - 18 - sw, ry + 14, sw, 34);
    int hot = ui_is_hot(HIT_ID(HK_LAYOUT_COLOR, 0));
    ui_rrect(sr, 8, col(c, 1.0f));
    ui_rrect_stroke(sr, 8, hot ? 2.0f : 1.0f, hot ? t->accent : t->border);
    ui_hit(HIT_ID(HK_LAYOUT_COLOR, 0), sr, 1, 1);
    ui_focus_ring(sr, 8, HIT_ID(HK_LAYOUT_COLOR, 0));
    return y + card + 26.0f;
}

/* Which wallpapers the Upscaling card is for: videos, images and depth pages (not SHARP's 3D splats). */
static int upscale_applies(const WallpaperEntry *e)
{
    if (e->flags & WPFLAG_DEPTH) {
        int m = depth_entry_model(e);
        return m < 0 || !depth_model(m)->splat;
    }
    return e->type == WP_VIDEO || e->type == WP_IMAGE;
}

/* GPU filtering is always available; Real-ESRGAN is a separate model-backed mode. */
static float draw_upscale_section(Ui *u, float x, float y, float w, const WallpaperEntry *e)
{
    static const wchar_t *vopts[] = { L"Off", L"Smooth", L"Sharp", L"Real-ESRGAN" }, *iopts[] = { L"Off", L"Sharp", L"Real-ESRGAN" };
    static const wchar_t *vBasic[] = { L"Off", L"Smooth", L"Sharp" }, *iBasic[] = { L"Off", L"Sharp" };
    static const int vdata[] = { UPSCALE_OFF, UPSCALE_SMOOTH, UPSCALE_SHARP, UPSCALE_REALESRGAN };
    static const int idata[] = { UPSCALE_OFF, UPSCALE_SHARP, UPSCALE_REALESRGAN };
    int depthPage = (e->flags & WPFLAG_DEPTH) != 0;
    int image = e->type == WP_IMAGE;
    int canAI = !depthPage && (image || (e->type == WP_VIDEO && !(e->flags & WPFLAG_YTDLP)));
    int haveModel = canAI && upscale_model_ready();
    int downloading = model_mgr_downloading_index() == 7;
    int n = depthPage || !canAI ? 3 : image ? (haveModel ? 3 : 2) : (haveModel ? 4 : 3);
    int sel = image ? (cus.upscale == UPSCALE_REALESRGAN ? 2 : cus.upscale == UPSCALE_SHARP ? 1 : 0) : cus.upscale;
    if ((depthPage || !canAI) && sel > UPSCALE_SHARP) sel = UPSCALE_OFF;
    if (image && cus.upscale == UPSCALE_SMOOTH) sel = 0;
    if (!haveModel && sel == UPSCALE_REALESRGAN) sel = UPSCALE_OFF;
    float segWidth = haveModel ? 112.0f : 84.0f;
    float bw = haveModel || !canAI ? 0 : ui_button_width(downloading ? L"Cancel" : L"Download model", downloading ? GL_CLOSE : GL_DOWNLOAD);
    y = section(u, x, y, L"UPSCALING");
    ui_glass(rectf(x, y, w, 62), 14, 0, 0);
    row_label(u, x, y, w - n * segWidth - bw - 52, L"Upscaling", haveModel || !canAI ? NULL : L"Real-ESRGAN needs its model");
    segmented(u, x + w - 18 - n * segWidth, y + 15, HK_UPSCALE,
              depthPage || !canAI ? vBasic : haveModel ? (image ? iopts : vopts) : (image ? iBasic : vBasic), n, sel, segWidth,
              depthPage || !canAI ? vdata : image ? idata : vdata);
    if (!haveModel && canAI) {
        const wchar_t *label = downloading ? L"Cancel" : L"Download model";
        wchar_t icon = downloading ? GL_CLOSE : GL_DOWNLOAD;
        ui_button(HIT_ID(downloading ? HK_MODEL_CANCEL : HK_DOWNLOAD_UPSCALE, 7),
                  rectf(x + w - 18 - n * segWidth - bw - 8, y + 14, bw, 34), label, icon,
                  downloading ? BTN_SECONDARY : BTN_PRIMARY);
    }
    return y + 62 + 26.0f;
}

static void draw_choice(Ui *u, int id, D2D1_RECT_F r, const wchar_t *text)
{
    Theme *t = &u->t;
    int hot = ui_is_hot(id);
    ui_rrect(r, 8, hot ? t->panelHover : t->field);
    ui_rrect_stroke(r, 8, 1, t->border);
    ui_text(text, u->fBody, rectf(r.left + 12, r.top, r.right - r.left - 44, r.bottom - r.top), t->text);
    ui_icon(0xE70D, u->fIconS, rectf(r.right - 34, r.top, 26, r.bottom - r.top), t->text2);   /* chevron down */
    ui_hit(id, r, 1, 1);
    ui_focus_ring(r, 8, id);
}

static void draw_prop_row(Ui *u, float x, float y, float w, CustomProp *cp, int idx)
{
    Theme *t = &u->t;
    float ctrlW = SP_MIN(300.0f, w * 0.48f), right = x + w - 18;
    float cy = y + PROP_ROW * 0.5f;
    if (cp->type == CP_LABEL) {
        ui_text(cp->label, u->fSmall, rectf(x + 18, y, w - 36, PROP_ROW), t->text2);
        return;
    }
    ui_text(cp->label, u->fBody, rectf(x + 18, y, w - ctrlW - 60, PROP_ROW), t->text);
    switch (cp->type) {
    case CP_CHECKBOX:
        ui_toggle(HIT_ID(HK_PCHECK, idx), right - 42, cy - 12, -1, json_bool(cp->value, 0));
        break;
    case CP_SLIDER: {
        float norm = (float)((json_num(cp->value, cp->min) - cp->min) / SP_MAX(cp->max - cp->min, 1e-9));
        ui_slider(HIT_ID(HK_PSLIDER, idx), rectf(right - ctrlW - 52, cy - 12, ctrlW, 24), SP_CLAMP(norm, 0.0f, 1.0f));
        wchar_t v[40];
        str_printf(v, SP_COUNTOF(v), L"%.6g", json_num(cp->value, cp->min));
        value_field(u, HIT_ID(HK_PVAL, idx), v, right, 0, y, PROP_ROW, t->text2);
        break;
    }
    case CP_DROPDOWN:
    case CP_COMBO:
    case CP_FILE: {
        wchar_t text[160];
        prop_choice_text(cp, text, SP_COUNTOF(text));
        draw_choice(u, HIT_ID(HK_PDOWN, idx), rectf(right - ctrlW, cy - 17, ctrlW, 34), text);
        break;
    }
    case CP_COLOR: {
        int id = HIT_ID(HK_PCOLOR, idx), style;
        uint32_t rgb = wpapi_color_get(cp, &style);
        D2D1_RECT_F sw = rectf(right - 64, cy - 15, 64, 30);
        ui_rrect(sw, 8, col(rgb, 1));
        ui_rrect_stroke(sw, 8, ui_is_hot(id) ? 2.0f : 1.0f, ui_is_hot(id) ? t->accent : t->border);
        wchar_t hex[16];
        str_printf(hex, SP_COUNTOF(hex), L"#%06X", rgb);
        value_field(u, HIT_ID(HK_PVAL, idx), hex, sw.left - 12, 0, y, PROP_ROW, t->text2);
        ui_hit(id, sw, 1, 1);
        ui_focus_ring(sw, 8, id);
        break;
    }
    case CP_TEXT: {
        int id = HIT_ID(HK_PTEXT, idx), focused = u->textFocus == id;
        D2D1_RECT_F f = rectf(right - ctrlW, cy - 17, ctrlW, 34);
        ui_rrect(f, 8, t->field);
        ui_rrect_stroke(f, 8, focused ? 1.5f : 1.0f, focused ? t->accent : t->border);
        D2D1_RECT_F tr = rectf(f.left + 10, f.top, f.right - f.left - 20, f.bottom - f.top);
        if (focused) {
            te_set_layout(u->fBody, tr);
            te_draw(tr, t->text, col_a(t->accent, 0.35f), t->accent, u->caretOn);
        } else {
            wchar_t val[256];
            json_str_w(cp->value, val, SP_COUNTOF(val));
            ui_text(val[0] ? val : L"(empty)", u->fBody, tr, val[0] ? t->text : t->text3);
        }
        ui_hit(id, f, 1, 2);
        ui_focus_ring(f, 8, id);
        break;
    }
    default:
        break;
    }
}

static float draw_props_section(Ui *u, float x, float y, float w)
{
    Theme *t = &u->t;
    y = section(u, x, y, L"WALLPAPER PROPERTIES");
    if (!cus.props || !cus.propCount) {
        ui_glass(rectf(x, y, w, 56), 14, 0, 0);
        ui_text(L"This wallpaper has no properties.", u->fSmall, rectf(x + 18, y, w - 36, 56), t->text2);
        return y + 56 + 26;
    }
    rec_header(u, x, y - 24, w, REC_PROPS);
    if (cus.graphs[REC_PROPS] && cus.rec[REC_PROPS].n) return draw_rec_graphs(u, x, y, w, REC_PROPS);
    int anyOverride = 0;
    for (int i = 0; i < cus.propCount; i++) anyOverride |= cus.props[i].overridden;
    float footH = anyOverride ? 52.0f : 0.0f;
    float card = cus.propCount * PROP_ROW + footH;
    ui_glass(rectf(x, y, w, card), 14, 0, 0);
    float ry = y;
    for (int i = 0; i < cus.propCount; i++) {
        if (i) row_separator(u, x, ry, w);
        CustomProp *cp = &cus.props[i];
        JVal *own = cp->value, *played = NULL;
        if (rec_shown(REC_PROPS)) {
            const Rec *r = &cus.rec[REC_PROPS];
            for (int k = 0; k < r->count && !played; k++)
                if (!strcmp(r->t[k].key, cp->name)) played = wprec_value(&r->t[k], r->n, wprec_pos(r, wprec_now()));
        }
        if (played) cp->value = played;
        draw_prop_row(u, x, ry, w, cp, i);
        cp->value = own;
        json_free(played);
        ry += PROP_ROW;
    }
    if (anyOverride) {
        row_separator(u, x, ry, w);
        float bw = ui_button_width(L"Restore defaults", GL_REFRESH);
        ui_button(HIT_ID(HK_RESET_PROPS, 0), rectf(x + w - 14 - bw, ry + 10, bw, 32), L"Restore defaults", GL_REFRESH, BTN_GHOST);
    }
    if (rec_shown(REC_PROPS)) ui_rrect(rectf(x, y, w, card), 14, col_a(t->bg, 0.4f));   /* the recording sets these */
    return y + card + 26.0f;
}

/* Image and video wallpapers, and the interactive pages made from them (depth.c): the button, and the model list
 * that opens under the chosen model, each model rated for this PC. */
static int g_depthList;                 /* the model list is open */
static int g_sharpHelp;                 /* model index + 1: a licensed model with no file yet, its licence shows */

static const wchar_t *const k_levelNames[] = { L"Can't run", L"Very hard", L"Slow", L"OK", L"Good", L"Very good" };
static const uint32_t k_levelColours[] = { 0x7A0E12, 0xA4161A, 0xE8833A, 0xD4A72C, 0x8BC34A, 0x3FB950 };

static void depth_time_text(double secs, wchar_t *out, size_t cap)
{
    if (secs < 1.5) str_copy(out, cap, L"~1 s");
    else if (secs < 90) str_printf(out, cap, L"~%d s", (int)(secs + 0.5));
    else if (secs < 5400) str_printf(out, cap, L"~%d min", (int)(secs / 60 + 0.5));
    else str_printf(out, cap, L"~%.1f h", secs / 3600);
}

static void depth_size_text(int64_t bytes, wchar_t *out, size_t cap)
{
    if (bytes >= 1000000000) str_printf(out, cap, L"%.1f GB", bytes / 1e9);
    else str_printf(out, cap, L"%d MB", (int)(bytes / 1000000));
}

/* The source the depth is made from, and its length when it is a video (0: a picture). */
static double depth_entry_seconds(const WallpaperEntry *e)
{
    int cool = (e->flags & WPFLAG_DEPTH) != 0;
    if (cool ? !(e->flags & WPFLAG_DEPTHVIDEO) : e->type != WP_VIDEO) return 0.0;
    double s = depth_video_seconds(cool ? e->thumb : e->path);
    return s > 0 ? s : 30.0;                   /* length unknown: rate it as a typical loop */
}

/* Five blocks, as many lit as the level, in the level's colour. */
static void depth_meter(Ui *u, float x, float cy, int level)
{
    D2D1_COLOR_F on = col(k_levelColours[SP_CLAMP(level, 0, 5)], 1.0f);
    for (int i = 0; i < 5; i++)
        ui_rrect(rectf(x + i * 9.0f, cy - 7, 6, 14), 1.5f, i < SP_MAX(level, 1) ? on : u->t.track);
}

static float draw_cooler_section(Ui *u, float x, float y, float w, const WallpaperEntry *e)
{
    Theme *t = &u->t;
    DepthState st;
    depth_get(&st);
    int other = st.busy && !st.id[0] && model_mgr_downloading_index() >= 6;   /* a filter/upscale/motion model download */
    int cool = (e->flags & WPFLAG_DEPTH) != 0, mine = !other && (!st.id[0] || str_ieq(st.id, e->id));
    int busy = st.busy && mine, failed = !st.busy && st.failed && st.text[0] && mine;
    int n = depth_model_count(), chosen = SP_MAX(0, depth_model_find(g_app.cfg.s.depthModel)), used = depth_entry_model(e);
    double secs = depth_entry_seconds(e);
    wchar_t noteBuf[200], size[24], line[200];
    if (secs > 0 && depth_model(chosen)->splat) chosen = 0;   /* what a video really gets (depth.c's start) */
    const wchar_t *note = NULL;
    if (failed) note = st.text;
    else if (other) note = L"Another download is running.";
    else if (st.busy && !mine) note = L"Busy with another wallpaper.";
    else if (cool && !g_app.cfg.s.htmlMouse) note = L"Mouse interaction is off in Settings.";
    else if (!cool && !busy && !depth_ready()) {
        depth_size_text(depth_model(chosen)->size + depth_model(chosen)->dataSize, size, SP_COUNTOF(size));
        if (depth_model(chosen)->user && !depth_model_accepted(chosen))
            str_printf(noteBuf, SP_COUNTOF(noteBuf), L"%ls downloads %ls once you accept its licence.", depth_model(chosen)->name, size);
        else str_printf(noteBuf, SP_COUNTOF(noteBuf), L"%ls downloads %ls the first time.", depth_model(chosen)->name, size);
        note = noteBuf;
    }
    /* a licensed model picked with no file yet: its licence, in place of the note */
    int help = g_sharpHelp && !busy && !depth_model_ready(g_sharpHelp - 1);
    if (!help) g_sharpHelp = 0;
    float helpTextW = w - 36 - 36, how = 0.0f, helpH = 0.0f;
    if (help) {
        note = NULL;
        how = ui_text_height(SHARP_TERMS, u->fWrap, helpTextW);
        helpH = 18 + 22 + 8 + how + 16 + 36 + 18;
    }
    const float rowH = 58.0f;
    float noteH = busy || !note ? 0.0f : ui_text_height(note, u->fWrap, w - 36);
    float listTarget = g_depthList ? n * rowH + 8.0f : 0.0f;
    if (u->depthListTo != listTarget) {
        u->depthListFrom = u->depthListH;
        u->depthListTo = listTarget;
        u->depthListT0 = time_ms();
    }
    if (u->motion != 0) { u->depthListH = listTarget; u->depthListT0 = 0; }
    else if (u->depthListT0 > 0) {
        float p = (float)((time_ms() - u->depthListT0) / (listTarget ? 220.0 : 140.0));
        u->depthListH = u->depthListFrom + (listTarget - u->depthListFrom) * ui_motion_curve(p, listTarget ? 0 : 2);
        if (p < 1.0f) ui_animate();
        else u->depthListT0 = 0;
    }
    float listH = u->depthListH;
    float h = 112.0f + listH + (busy ? 46.0f : help ? helpH + 18.0f : note ? noteH + 16.0f : 0.0f);
    y = section(u, x, y, L"MAKE WALLPAPER COOLER");
    ui_glass(rectf(x, y, w, h), 14, 0, 0);
    const wchar_t *label = busy ? L"Cancel" : cool ? (secs > 0 ? L"Use plain video" : L"Use plain image") : L"Make wallpaper cooler";
    wchar_t icon = busy ? GL_CLOSE : cool ? (secs > 0 ? GL_VIDEO : GL_PHOTO) : GL_SPEED;
    float bw = ui_button_width(label, icon);
    ui_button(HIT_ID(HK_COOL, busy ? 2 : cool ? 1 : 0), rectf(x + w - 18 - bw, y + 14, bw, 36), label, icon,
              busy ? BTN_SECONDARY : cool ? BTN_GHOST : BTN_PRIMARY);
    ui_text(cool ? L"Interactive depth is on" : L"Interactive depth", u->fBodyB, rectf(x + 18, y + 21, w - 54 - bw, 22), t->text);

    /* the chosen model, which opens the list */
    DepthEstimate est;
    depth_estimate(chosen, secs, &est);
    str_printf(line, SP_COUNTOF(line), L"%ls  ·  %ls", depth_model(chosen)->name, k_levelNames[SP_CLAMP(est.level, 0, 5)]);
    float cy = y + 62;
    draw_choice(u, HIT_ID(HK_DEPTH_PICK, 0), rectf(x + 18, cy, w - 36, 36), line);
    cy += 44;
    if (listH > 0.01f) {
        float listY = cy;
        ui_push_clip(rectf(x + 18, cy, w - 36, listH));
        float right = x + w - 18, colW = SP_MIN(230.0f, w * 0.42f);
        for (int i = 0; i < n; i++) {
            const DepthModel *m = depth_model(i);
            D2D1_RECT_F r = rectf(x + 18, cy, w - 36, rowH - 4);
            int id = HIT_ID(HK_DEPTH_MODEL, i), ready = depth_model_ready(i), off = m->splat && secs > 0;   /* no use for a video */
            depth_estimate(i, secs, &est);
            if (i == chosen) ui_rrect(r, 8, t->highlight);
            else if (!off && ui_is_hot(id)) ui_rrect(r, 8, t->panelHover);
            if (i == chosen) ui_icon(GL_CHECK, u->fIconS, rectf(r.left + 6, r.top, 22, rowH - 4), t->accent);
            str_copy(line, SP_COUNTOF(line), m->name);
            if (i == used) str_cat(line, SP_COUNTOF(line), L"  (in use)");
            ui_text(line, u->fBodyB, rectf(r.left + 32, r.top + 7, r.right - r.left - colW - 44, 20), off ? t->text3 : t->text);
            ui_text(m->desc, u->fSmall, rectf(r.left + 32, r.top + 29, r.right - r.left - colW - 44, 18), off ? t->text3 : t->text2);
            /* right column: meter and verdict, then the time and the download */
            float cx = right - colW;
            if (!off) depth_meter(u, cx, r.top + 17, est.level);
            if (off) {
                str_copy(line, SP_COUNTOF(line), L"Pictures only");
            } else if (est.level > 0) {
                wchar_t tm[32];
                depth_time_text(est.seconds, tm, SP_COUNTOF(tm));
                str_printf(line, SP_COUNTOF(line), L"%ls  ·  %ls%ls", k_levelNames[est.level], tm, secs > 0 ? L" for this video" : L"");
            } else {
                str_copy(line, SP_COUNTOF(line), L"Can't run: not enough memory");
            }
            ui_text(line, u->fSmall, rectf(cx + 52, r.top + 8, colW - 52, 18), off ? t->text3 : est.level > 1 ? t->text : col(k_levelColours[est.level], 1.0f));
            if (m->user) {
                str_copy(line, SP_COUNTOF(line), ready ? L"Your file" : L"Choose your .onnx");
            } else if (ready) {
                str_copy(line, SP_COUNTOF(line), L"Downloaded");
            } else {
                depth_size_text(m->size + m->dataSize, size, SP_COUNTOF(size));
                str_printf(line, SP_COUNTOF(line), L"Download %ls", size);
            }
            ui_text(line, u->fSmall, rectf(cx + 52, r.top + 29, colW - 52, 18), t->text3);
            if (!off) {
                ui_hit(id, r, 1, 1);
                ui_focus_ring(r, 8, id);
            }
            cy += rowH;
        }
        ui_pop_clip();
        cy = listY + listH;
    }
    if (busy) {
        D2D1_RECT_F bar = rectf(x + 18, cy + 26, w - 36, 4);
        ui_text(st.text, u->fSmall, rectf(x + 18, cy + 2, w - 36, 18), t->text2);
        ui_rrect(bar, 2, t->track);
        if (st.percent > 0) {
            float target = SP_CLAMP(st.percent / 100.0f, 0.0f, 1.0f);
            u->depthTarget = target;
            double now = time_ms();
            float dt = (float)SP_CLAMP(now - u->depthFillAt, 0.0, 50.0) / 1000.0f;
            if (u->motion == 2) u->depthFill = target;
            else u->depthFill += (target - u->depthFill) * SP_MIN(1.0f, dt / 0.14f);
            u->depthFillAt = now;
            ui_rrect(rectf(bar.left, bar.top, (bar.right - bar.left) * u->depthFill, 4), 2, t->accent);
            if (fabsf(target - u->depthFill) > 0.002f) ui_animate();
        } else if (u->motion == 0) {
            float phase = fmodf((float)time_ms() / 1400.0f, 1.0f);
            float blockW = (bar.right - bar.left) * 0.30f;
            float bx = bar.left - blockW + phase * ((bar.right - bar.left) + blockW);
            ui_push_clip(bar);
            ui_rrect(rectf(bx, bar.top, blockW, 4), 2, t->accent);
            ui_pop_clip();
            ui_animate();
        }
    } else if (help) {
        D2D1_RECT_F p = rectf(x + 18, cy, w - 36, helpH);
        float px = p.left + 18, py = p.top + 18;
        ui_rrect(p, 10, t->panelHover);
        ui_rrect_stroke(p, 10, 1.0f, t->border);
        ui_icon(GL_DOWNLOAD, u->fIconS, rectf(px, py, 20, 22), t->accent);
        ui_text(L"SHARP licence", u->fBodyB, rectf(px + 28, py, helpTextW - 28, 22), t->text);
        py += 30;
        ui_text(SHARP_TERMS, u->fWrap, rectf(px, py, helpTextW, how + 4), t->text2);
        py += how + 16;
        const wchar_t *agree = L"Accept and download", *read = L"Read licence", *pick = L"Use my own .onnx…", *later = L"Cancel";
        float b0 = ui_button_width(agree, GL_DOWNLOAD), b1 = ui_button_width(read, GL_LINK), b2 = ui_button_width(pick, GL_FOLDER);
        float b3 = ui_button_width(later, 0);
        ui_button(HIT_ID(HK_SHARP_HELP, 3), rectf(px, py, b0, 36), agree, GL_DOWNLOAD, BTN_PRIMARY);
        ui_button(HIT_ID(HK_SHARP_HELP, 0), rectf(px + b0 + 10, py, b1, 36), read, GL_LINK, BTN_SECONDARY);
        ui_button(HIT_ID(HK_SHARP_HELP, 1), rectf(px + b0 + b1 + 20, py, b2, 36), pick, GL_FOLDER, BTN_SECONDARY);
        ui_button(HIT_ID(HK_SHARP_HELP, 2), rectf(p.right - 18 - b3, py, b3, 36), later, 0, BTN_GHOST);
    } else if (note) {
        u->depthFill = u->depthTarget = 0.0f;
        ui_text(note, u->fWrap, rectf(x + 18, cy + 2, w - 36, noteH + 4.0f), failed ? t->danger : t->text2);
    }
    return y + h + 26.0f;
}

/* A presentation's seconds per slide (PowerPoint renders it again), and the wallpaper's own volume. */
static float draw_sound_section(Ui *u, float x, float y, float w, const WallpaperEntry *e)
{
    int pptx = (e->flags & WPFLAG_PPTX) != 0;
    y = section(u, x, y, pptx ? L"SLIDES" : L"SOUND");
    if (pptx) {
        static const wchar_t *opts[] = { L"3", L"5", L"10", L"15", L"30", L"60" };
        static const int vals[] = { 3, 5, 10, 15, 30, 60 };
        int sec = entry_slide_sec(e), cur = -1;
        for (int i = 0; i < 6; i++) if (vals[i] == sec) cur = i;
        ui_glass(rectf(x, y, w, 62), 14, 0, 0);
        row_label(u, x, y, w - 6 * 46 - 40, L"Seconds per slide", pptx_busy(e->id) ? L"PowerPoint is making the video" : NULL);
        segmented(u, x + w - 18 - 6 * 46, y + 15, HK_SLIDE_SEC, opts, 6, cur, 46, vals);
        y += 62 + 10;
    }
    wchar_t pct[8];
    rec_header(u, x, y - 24, w, REC_VOLUME);
    int shownVolume = entry_volume(e);
    if (rec_shown(REC_VOLUME) && cus.rec[REC_VOLUME].count)
        shownVolume = SP_CLAMP((int)lround(wprec_num(&cus.rec[REC_VOLUME].t[0], cus.rec[REC_VOLUME].n,
                                                     wprec_pos(&cus.rec[REC_VOLUME], wprec_now()))), 0, 100);
    if (cus.graphs[REC_VOLUME] && cus.rec[REC_VOLUME].n) return draw_rec_graphs(u, x, y, w, REC_VOLUME);
    str_printf(pct, SP_COUNTOF(pct), L"%d%%", shownVolume);
    ui_glass(rectf(x, y, w, 62), 14, 0, 0);
    row_label(u, x, y, w - 340, L"Volume", g_app.cfg.s.audio ? NULL : L"Sound is off");
    ui_slider(HIT_ID(HK_VOLUME, 1), rectf(x + w - 18 - 56 - 240, y + 19, 240, 24), shownVolume / 100.0f);
    text_right(pct, u->fBody, x + w - 18, y, 62, u->t.text2);
    if (rec_shown(REC_VOLUME)) ui_rrect(rectf(x, y, w, 62), 14, col_a(u->t.bg, 0.4f));
    return y + 62 + 26.0f;
}

static void draw_customise(Ui *u, float cx, float cw)
{
    Theme *t = &u->t;
    float x = cx + PAD, w = SP_MIN(cw - PAD * 2, 860.0f);
    WallpaperEntry *e = customise_entry();
    wchar_t sub[160];
    if (e && e->id[0]) {
        const wchar_t *mid = target_id();
        str_printf(sub, SP_COUNTOF(sub), L"%.80ls · %ls", e->name[0] ? e->name : L"Wallpaper",
                   mid ? L"selected display" : L"all displays");
    } else {
        str_copy(sub, SP_COUNTOF(sub), L"No wallpaper applied");
    }
    draw_title(u, x, L"Customise", sub);
    customise_refresh();
    float top = 88;
    top += draw_notice(u, x, top, w);
    D2D1_RECT_F view = { cx, top, cx + cw, u->h };
    u->viewTop = top;
    u->viewH = u->h - top;
    ui_push_clip(view);
    float y = top + 6 - u->scroll[PAGE_CUSTOMIZE];
    if (!e || !e->id[0]) {
        D2D1_RECT_F card = rectf(x, y + 20, w, 150);
        ui_glass(card, 16, 0, 0);
        ui_icon(GL_COLOR, u->fIconL, rectf(x, y + 44, w, 48), t->text3);
        ui_text(L"Apply a wallpaper to customise it.", u->fCenter, rectf(x + 20, y + 100, w - 40, 22), t->text2);
        y += 190;
    } else {
        if (depth_can_cool(e) || (e->flags & WPFLAG_DEPTH)) y = draw_cooler_section(u, x, y, w, e);
        WallpaperAdjust own = cus.adj;
        if (rec_shown(REC_LOOK)) wprec_look(&cus.rec[REC_LOOK], wprec_pos(&cus.rec[REC_LOOK], wprec_now()), &cus.adj);
        if (e->type != WP_APP) {   /* a program draws its own picture: no grading or layout */
            y = draw_look_section(u, x, y, w, e);
            y = draw_wp_layout_section(u, x, y, w, e);
        }
        cus.adj = own;
        if (upscale_applies(e)) y = draw_upscale_section(u, x, y, w, e);
        if (e->type != WP_IMAGE) y = draw_sound_section(u, x, y, w, e);
        y = draw_props_section(u, x, y, w);
    }
    ui_pop_clip();
    finish_scroll(u, PAGE_CUSTOMIZE, y + 8, top);
    draw_scrollbar(u, view, PAGE_CUSTOMIZE);
}

/* ================================================================ dispatch */

void pages_draw(void)
{
    Ui *u = g_ui;
    draw_sidebar(u);
    float cx = SIDEBAR_W, cw = u->w - SIDEBAR_W;
    float p = u->pageAnim;
    u->alpha = ui_motion_curve(p, 0);
    if (u->motion == 0) cx += u->pageDx * (1.0f - u->alpha);
    ui_push_clip(rectf(SIDEBAR_W, 0, cw, u->h));
    switch (u->page) {
    case PAGE_DISPLAYS:  draw_displays(u, cx, cw); break;
    case PAGE_CUSTOMIZE: draw_customise(u, cx, cw); break;
    case PAGE_STORE:     draw_store(u, cx, cw); break;
    case PAGE_SETTINGS:  draw_settings(u, cx, cw); break;
    default:             draw_library(u, cx, cw); break;
    }
    if (u->ghost.active && u->motion == 0 && u->page == PAGE_LIBRARY) {
        float ghostP = (float)((time_ms() - u->ghost.t0) / 320.0);
        if (ghostP < 1.0f) {
            float q = ui_motion_curve(ghostP, 0);
            D2D1_RECT_F r = {
                u->ghost.from.left + (u->ghost.to.left - u->ghost.from.left) * q,
                u->ghost.from.top + (u->ghost.to.top - u->ghost.from.top) * q,
                u->ghost.from.right + (u->ghost.to.right - u->ghost.from.right) * q,
                u->ghost.from.bottom + (u->ghost.to.bottom - u->ghost.from.bottom) * q
            };
            WallpaperEntry *e = config_find(&g_app.cfg, u->ghost.id);
            if (e) ui_draw_thumb(e, r, 10.0f + 2.0f * q, 0);
            ui_animate();
        } else u->ghost.active = 0;
    }
    ui_pop_clip();
    if (u->resetSweepAt > 0 && u->motion == 0) {
        float q = (float)((time_ms() - u->resetSweepAt) / 420.0);
        if (q < 1.0f) {
            ui_rrect(rectf(SIDEBAR_W, 0, cw * ui_motion_curve(q, 0), 2.0f), 0,
                     col_a(u->t.accent, 1.0f - q));
            ui_animate();
        } else u->resetSweepAt = 0;
    }
    u->alpha = 1.0f;
    if (u->page == PAGE_CUSTOMIZE) draw_rec_presets(u);
    draw_collection_dialog(u);
    draw_preview(u);
}

/* Every setting back to config_defaults; the library, assignments and Windows' screensaver settings stay. */
static void reset_settings(void)
{
    Ui *u = g_ui;
    if (MessageBoxW(u->hwnd, L"Reset every setting to its factory value and unblock all Store wallpapers?\n\n"
                             L"Your library is kept.", L"Screen+", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
        return;
    Config d;
    ZeroMemory(&d, sizeof d);
    config_defaults(&d);
    Settings *s = &g_app.cfg.s;
    if (s->startWithWindows != d.s.startWithWindows && !startup_set_enabled(d.s.startWithWindows))
        d.s.startWithWindows = s->startWithWindows;
    if (s->paused != d.s.paused) app_set_paused(d.s.paused);
    if (s->audio != d.s.audio) app_set_audio(d.s.audio);
    *s = d.s;
    i18n_set(s->language);
    app_save_config();
    store_unblock_all();
    ui_refresh_motion();
    ui_refresh_theme();
    update_schedule(FALSE);
    LOGI(L"settings reset to factory values");
    if (u->motion == 0) u->resetSweepAt = time_ms();
    app_notice(NOTICE_INFO, L"Settings reset.");
    ui_animate();
}

static void toggle_setting(int idx)
{
    Settings *s = &g_app.cfg.s;
    switch (idx) {
    case TOG_STARTUP:
        if (startup_set_enabled(!s->startWithWindows)) s->startWithWindows = !s->startWithWindows;
        else app_notice(NOTICE_ERROR, L"Could not update the startup entry.");
        break;
    case TOG_TRAY:       s->launchToTray = !s->launchToTray; break;
    case TOG_STILL:      s->stillWallpaper = !s->stillWallpaper; break;
    case TOG_FULLSCREEN: s->pauseOnFullscreen = !s->pauseOnFullscreen; break;
    case TOG_COVERED:    s->pauseWhenCovered = !s->pauseWhenCovered; break;
    case TOG_LOCK:       s->suspendOnLock = !s->suspendOnLock; break;
    case TOG_BATTERY:    s->pauseOnBattery = !s->pauseOnBattery; break;
    case TOG_RECOVER:    s->autoRecover = !s->autoRecover; break;
    case TOG_HTML_MOUSE: s->htmlMouse = !s->htmlMouse; break;
    case TOG_HTML_SPECTRUM: s->htmlAudio = !s->htmlAudio; break;
    case TOG_LIVELY:     s->livelyImport = !s->livelyImport; break;
    case TOG_URL:        s->urlImport = !s->urlImport; break;
    case TOG_DEPTH_ALL:  s->depthAll = !s->depthAll; break;
    case TOG_ADULT:      s->adultFilter = !s->adultFilter; break;
    case TOG_AUDIO:      app_set_audio(!s->audio); ui_animate(); return;
    case TOG_SCR_AUDIO:  s->scrAudio = !s->scrAudio; break;
    case TOG_SCR_MOUSE:  s->scrExitOnMouse = !s->scrExitOnMouse; break;
    case TOG_AUTO_UPDATE: s->autoUpdate = !s->autoUpdate; break;
    case TOG_AUTO_SAMPLES: s->autoUpdateSamples = !s->autoUpdateSamples; break;
    case TOG_SLIDESHOW:  s->slideshow = !s->slideshow; rotate_changed(); break;
    case TOG_SHUFFLE:    s->shuffle = !s->shuffle; break;
    case TOG_SCHEDULE:   s->schedule = !s->schedule; rotate_changed(); break;
    case TOG_BARE_UI:                    /* on: the Bare window takes over from this one */
        s->bareUi = !s->bareUi;
        app_save_config();
        if (s->bareUi && app_open_bare_ui()) PostMessageW(g_ui->hwnd, WM_CLOSE, 0, 0);
        ui_animate();
        return;
    case TOG_SCR_ENABLE:
    case TOG_SCR_LOCK: {                 /* Windows settings: not in config.ini */
        ScrState st;
        scr_query(&st);
        wchar_t err[200] = L"";
        if (idx == TOG_SCR_LOCK) scr_set_secure(!st.secure);
        else if (!scr_enable(!(st.ours && st.active), err, SP_COUNTOF(err))) app_notice(NOTICE_ERROR, L"%ls", err);
        else if (err[0]) app_notice(NOTICE_WARN, L"%ls", err);
        ui_animate();
        return;
    }
    default: return;
    }
    app_save_config();
    if (idx == TOG_DEPTH_ALL) depth_auto_all(TRUE);     /* switching it on is the go-ahead to download and to start on the current image */
    if (idx == TOG_AUTO_UPDATE) update_schedule(TRUE);  /* on: check in a moment; off: no more checks */
    if (idx == TOG_AUTO_SAMPLES) samples_schedule(TRUE);
    ui_animate();
}

/* Screensaver wallpaper: the desktop's, or any wallpaper in the library. */
static void screensaver_menu(int id)
{
    Ui *u = g_ui;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING | (!g_app.cfg.screensaver[0] ? MF_CHECKED : 0), 1, L"Same as the desktop");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    for (int i = 0; i < g_app.cfg.count && i < 2000; i++) {
        const WallpaperEntry *e = &g_app.cfg.items[i];
        AppendMenuW(m, MF_STRING | (e->missing ? MF_GRAYED : 0) | (wcscmp(e->id, g_app.cfg.screensaver) == 0 ? MF_CHECKED : 0),
                    (UINT_PTR)i + 2, e->name[0] ? e->name : L"(unnamed)");
    }
    D2D1_RECT_F r = hit_rect(id);
    POINT p = { (LONG)(r.left * u->scale), (LONG)((r.bottom + 4.0f) * u->scale) };
    ClientToScreen(u->hwnd, &p);
    UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, u->hwnd, NULL);
    DestroyMenu(m);
    if (cmd == 1) app_set_screensaver(L"");
    else if (cmd >= 2 && (int)cmd - 2 < g_app.cfg.count) app_set_screensaver(g_app.cfg.items[cmd - 2].id);
    ui_invalidate();
}

/* ---- library selection, favourites, collections, sort; slideshow and schedule menus */

static UINT menu_below(HMENU m, int id)
{
    Ui *u = g_ui;
    D2D1_RECT_F r = hit_rect(id);
    POINT p = { (LONG)(r.left * u->scale), (LONG)((r.bottom + 4.0f) * u->scale) };
    ClientToScreen(u->hwnd, &p);
    UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, u->hwnd, NULL);
    DestroyMenu(m);
    return cmd;
}

/* the wallpapers an action is for: the selected ones when `card` is one of them (or -1), else that card */
static int is_target(const WallpaperEntry *e, int vi)
{
    Ui *u = g_ui;
    int onSel = vi < 0 || (vi < u->viewCount && (g_app.cfg.items[u->view[vi]].uiMark & 1));
    return onSel ? (e->uiMark & 1) != 0 : e == &g_app.cfg.items[u->view[vi]];
}

static void favourite_targets(int vi)
{
    int all = 1, any = 0;
    for (int i = 0; i < g_app.cfg.count; i++)
        if (is_target(&g_app.cfg.items[i], vi)) { any = 1; all &= (g_app.cfg.items[i].flags & WPFLAG_FAV) != 0; }
    if (!any) return;
    for (int i = 0; i < g_app.cfg.count; i++) {
        WallpaperEntry *e = &g_app.cfg.items[i];
        if (is_target(e, vi)) e->flags = all ? e->flags & ~WPFLAG_FAV : e->flags | WPFLAG_FAV;
    }
    app_save_config();
    pages_rebuild_view();
}

static void coll_new_begin(void)
{
    Ui *u = g_ui;
    int id = HIT_ID(HK_COLL_TEXT, 0);
    if (u->textFocus) pages_text_end(1);
    g_collName[0] = 0;
    u->page = PAGE_LIBRARY;
    u->textFocus = u->focus = id;
    u->searchFocus = 0;
    u->caretOn = 1;
    SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL);
    te_open(g_collName, SP_COUNTOF(g_collName), 0, 0, NULL, NULL);
}

/* Collections for the targets: a tick where all of them are in it; picking one puts them all in or takes them
 * all out; New collection names one (HK_COLL_TEXT). sx, sy: screen point, or menu under hit id when sx < 0. */
static void collections_menu(int vi, int id, int sx, int sy)
{
    Ui *u = g_ui;
    wchar_t names[64][64];
    int n = config_collections(&g_app.cfg, names, 64);
    HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int k = 0; k < n; k++) {
        int all = 1, any = 0;
        for (int i = 0; i < g_app.cfg.count; i++)
            if (is_target(&g_app.cfg.items[i], vi)) { any = 1; all &= config_tag_has(&g_app.cfg.items[i], names[k]); }
        AppendMenuW(m, MF_STRING | (any && all ? MF_CHECKED : 0), 10 + (UINT)k, names[k]);
    }
    if (n) AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 1, L"New collection…");
    UINT cmd;
    if (sx < 0) cmd = menu_below(m, id);
    else {
        cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sx, sy, u->hwnd, NULL);
        DestroyMenu(m);
    }
    if (cmd == 1) {
        for (int i = 0; i < g_app.cfg.count; i++) {
            WallpaperEntry *e = &g_app.cfg.items[i];
            e->uiMark = (e->uiMark & ~2) | (is_target(e, vi) ? 2 : 0);
        }
        coll_new_begin();
    } else if (cmd >= 10 && (int)cmd - 10 < n) {
        const wchar_t *nm = names[cmd - 10];
        int all = 1;
        for (int i = 0; i < g_app.cfg.count; i++)
            if (is_target(&g_app.cfg.items[i], vi)) all &= config_tag_has(&g_app.cfg.items[i], nm);
        for (int i = 0; i < g_app.cfg.count; i++)
            if (is_target(&g_app.cfg.items[i], vi)) config_tag_set(&g_app.cfg.items[i], nm, !all);
        app_save_config();
        pages_rebuild_view();
    }
    ui_invalidate();
}

static void selection_action(int id, int what)
{
    Ui *u = g_ui;
    switch (what) {
    case SEL_FAV:  favourite_targets(-1); break;
    case SEL_COLL: collections_menu(-1, id, -1, -1); break;
    case SEL_CLEAR: select_clear(); break;
    case SEL_ALL:
        for (int i = 0; i < u->viewCount; i++) g_app.cfg.items[u->view[i]].uiMark |= 1;
        break;
    case SEL_REMOVE: {
        int n = selected_count(), k = 0, files = 0;
        for (int i = 0; i < g_app.cfg.count; i++) {
            const WallpaperEntry *e = &g_app.cfg.items[i];
            if ((e->uiMark & 1) && (url_import_is_download(e->path) || (e->flags & WPFLAG_PPTX))) files++;
        }
        if (n > 1 || files) {                    /* several at once, or files that go with them: ask */
            wchar_t q[200];
            if (files) str_printf(q, SP_COUNTOF(q), L"Remove %d wallpaper%ls from the library?\n\n%d downloaded or generated file%ls will be deleted.",
                                  n, n == 1 ? L"" : L"s", files, files == 1 ? L"" : L"s");
            else str_printf(q, SP_COUNTOF(q), L"Remove %d wallpapers from the library?\n\nThe files stay where they are.", n);
            if (MessageBoxW(u->hwnd, q, L"Screen+", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) break;
        }
        wchar_t (*ids)[SP_ID_LEN] = n ? (wchar_t (*)[SP_ID_LEN])malloc(sizeof *ids * (size_t)n) : NULL;
        for (int i = 0; ids && i < g_app.cfg.count; i++)
            if (g_app.cfg.items[i].uiMark & 1) str_copy(ids[k++], SP_ID_LEN, g_app.cfg.items[i].id);
        select_clear();
        for (int i = 0; i < k; i++) library_remove(ids[i]);
        free(ids);
        pages_rebuild_view();
        break;
    }
    default: break;
    }
    ui_invalidate();
}

static void play_every_menu(int id)
{
    static const int mins[] = { 1, 5, 15, 30, 60, 180 };
    HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int i = 0; i < (int)SP_COUNTOF(mins); i++) {
        wchar_t l[24];
        str_printf(l, SP_COUNTOF(l), L"Every %d min", mins[i]);
        AppendMenuW(m, MF_STRING | (g_app.cfg.s.slideshowMin == mins[i] ? MF_CHECKED : 0), 1 + (UINT)i, l);
    }
    UINT cmd = menu_below(m, id);
    if (cmd < 1 || cmd > SP_COUNTOF(mins)) return;
    g_app.cfg.s.slideshowMin = mins[cmd - 1];
    app_save_config();
    rotate_changed();
}

/* Language: the system's, English, or one of resources/lang. */
static void language_menu(int id)
{
    Settings *s = &g_app.cfg.s;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING | (!s->language[0] ? MF_CHECKED : 0), 1, L"System");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (str_ieq(s->language, L"en") ? MF_CHECKED : 0), 2, L"English");
    for (int i = 0; i < i18n_count(); i++)
        AppendMenuW(m, MF_STRING | (str_ieq(s->language, i18n_code(i)) ? MF_CHECKED : 0), 10 + (UINT)i, i18n_name(i));
    UINT cmd = menu_below(m, id);
    if (!cmd) return;
    str_copy(s->language, SP_COUNTOF(s->language), cmd == 1 ? L"" : cmd == 2 ? L"en" : i18n_code((int)cmd - 10));
    i18n_set(s->language);
    app_save_config();
    ui_on_config_changed();
}

static void sort_menu(int id)
{
    HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int i = 0; i < LIBSORT_COUNT; i++)
        AppendMenuW(m, MF_STRING | (g_app.cfg.s.librarySort == i ? MF_CHECKED : 0), 1 + (UINT)i, k_sortNames[i]);
    UINT cmd = menu_below(m, id);
    if (cmd >= 1 && cmd <= LIBSORT_COUNT) {
        g_app.cfg.s.librarySort = (int)cmd - 1;
        app_save_config();
        pages_rebuild_view();
    }
}

static void slide_from_menu(int id)
{
    Settings *s = &g_app.cfg.s;
    wchar_t names[64][64];
    int n = config_collections(&g_app.cfg, names, 64);
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING | (!s->slideshowFrom[0] ? MF_CHECKED : 0), 1, L"All wallpapers");
    AppendMenuW(m, MF_STRING | (wcscmp(s->slideshowFrom, L"*") == 0 ? MF_CHECKED : 0), 2, L"Favourites");
    if (n) AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    for (int k = 0; k < n; k++)
        AppendMenuW(m, MF_STRING | (str_ieq(s->slideshowFrom, names[k]) ? MF_CHECKED : 0), 10 + (UINT)k, names[k]);
    UINT cmd = menu_below(m, id);
    if (!cmd) return;
    if (cmd == 1) s->slideshowFrom[0] = 0;
    else if (cmd == 2) str_copy(s->slideshowFrom, SP_COUNTOF(s->slideshowFrom), L"*");
    else if ((int)cmd - 10 < n) str_copy(s->slideshowFrom, SP_COUNTOF(s->slideshowFrom), names[cmd - 10]);
    app_save_config();
    rotate_changed();
}

static void sched_pick_menu(int id, int night)
{
    Settings *s = &g_app.cfg.s;
    wchar_t *slot = night ? s->nightWallpaper : s->dayWallpaper;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING | (!slot[0] ? MF_CHECKED : 0), 1, L"None");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    for (int i = 0; i < g_app.cfg.count && i < 2000; i++) {
        const WallpaperEntry *e = &g_app.cfg.items[i];
        AppendMenuW(m, MF_STRING | (e->missing ? MF_GRAYED : 0) | (wcscmp(e->id, slot) == 0 ? MF_CHECKED : 0),
                    (UINT_PTR)i + 2, e->name[0] ? e->name : L"(unnamed)");
    }
    UINT cmd = menu_below(m, id);
    if (!cmd) return;
    if (cmd == 1) slot[0] = 0;
    else if ((int)cmd - 2 < g_app.cfg.count) str_copy(slot, SP_ID_LEN, g_app.cfg.items[cmd - 2].id);
    app_save_config();
    rotate_changed();
}

static void sched_hour_menu(int id, int night)
{
    Settings *s = &g_app.cfg.s;
    int *h = night ? &s->nightStart : &s->dayStart;
    HMENU m = CreatePopupMenu();
    if (!m) return;
    for (int i = 0; i < 24; i++) {
        wchar_t l[16];
        str_printf(l, SP_COUNTOF(l), L"%02d:00", i);
        AppendMenuW(m, MF_STRING | (*h == i ? MF_CHECKED : 0), 1 + (UINT)i, l);
    }
    UINT cmd = menu_below(m, id);
    if (cmd < 1 || cmd > 24) return;
    *h = (int)cmd - 1;
    app_save_config();
    rotate_changed();
}

void pages_activate(int id, int dbl)
{
    Ui *u = g_ui;
    int kind = HIT_KIND(id), data = HIT_DATA(id);
    (void)dbl;                           /* double clicks are handled through the text engine */
    if (rec_locked(id)) return;
    switch (kind) {
    case HK_NAV:
        if (u->page != data) {
            u->navFrom = u->navY;
            u->navT0 = time_ms();
            u->pageDx = data > u->page ? 28.0f : -28.0f;
            u->pageFrom = u->page;
            u->page = data;
            u->pageAnim = 0.0f;
            if (data == PAGE_LIBRARY && u->motion == 0) {   /* the grid deals itself in */
                u->flowOldCount = 0;
                u->flowT0 = time_ms();
            }
            ui_animate();
        }
        u->searchFocus = 0;
        break;
    case HK_IMPORT:        library_import_dialog(u->hwnd, FALSE); break;
    case HK_IMPORT_FOLDER: library_import_dialog(u->hwnd, TRUE); break;
    case HK_URL:
        urlp.open = !urlp.open;
        if (urlp.open) url_focus();
        else if (HIT_KIND(u->textFocus) == HK_URL_TEXT) pages_text_end(1);
        break;
    case HK_URL_TEXT:
        if (u->textFocus != id) {
            url_focus();
        } else {                         /* clicked again while typing: keep the caret blinking */
            u->caretOn = 1;
            SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL);
        }
        break;
    case HK_URL_MODE:      urlp.mode = SP_CLAMP(data, URLMODE_AUTO, URLMODE_PAGE); break;   /* chip order = URLMODE_* */
    case HK_URL_GO:        url_go(); break;
    case HK_URL_CLOSE:     urlp.open = 0; break;
    case HK_COLL_SAVE:
        if (HIT_KIND(u->textFocus) == HK_COLL_TEXT) {
            wchar_t name[SP_COUNTOF(g_collName)];
            str_copy(name, SP_COUNTOF(name), g_collName);
            str_trim(name);
            if (name[0]) pages_text_end(1);
        }
        break;
    case HK_COLL_CANCEL:  if (HIT_KIND(u->textFocus) == HK_COLL_TEXT) pages_text_end(0); break;
    case HK_COLL_PANEL:   break;
    case HK_PREVIEW_ADD:
        if (preview_ready() && preview_ready()->ok) preview_close(TRUE);
        break;
    case HK_PREVIEW_CANCEL: preview_close(FALSE); break;
    case HK_PREVIEW_PANEL:  break;
    case HK_SEARCH_CLEAR:
        if (data == 2) {                 /* the Settings page's */
            if (HIT_KIND(u->textFocus) == HK_SEARCH) pages_text_end(0);
            u->setSearch[0] = 0;
            settings_search_notify();
            break;
        }
        u->search[0] = 0;
        pages_rebuild_view();
        break;
    case HK_FILTER:
        if (data == FILTER_CHIPS - 1) {                    /* Games: the collection, shown even before it exists */
            u->filter = 6;
            str_copy(u->coll, SP_COUNTOF(u->coll), GAMES_COLLECTION);
        } else {
            u->filter = data;
            u->coll[0] = 0;
        }
        pages_rebuild_view();
        break;
    case HK_COLL: {
        wchar_t names[64][64];
        int n = config_collections(&g_app.cfg, names, 64);
        if (data < 0 || data >= n) break;
        if (u->filter == 6 && str_ieq(u->coll, names[data])) {
            u->filter = 0;
            u->coll[0] = 0;
        } else {
            u->filter = 6;
            str_copy(u->coll, SP_COUNTOF(u->coll), names[data]);
        }
        pages_rebuild_view();
        break;
    }
    case HK_FAV:
        if (data >= 0 && data < u->viewCount) {
            WallpaperEntry *e = &g_app.cfg.items[u->view[data]];
            e->flags ^= WPFLAG_FAV;
            str_copy(u->starId, SP_COUNTOF(u->starId), e->id);
            u->starOn = (e->flags & WPFLAG_FAV) != 0;
            u->starAt = time_ms();
            ui_animate();
            app_save_config();
            if (u->filter == 5) pages_rebuild_view();
        }
        break;
    case HK_SORT:          sort_menu(id); break;
    case HK_GAMES:         games_download(NULL, TRUE); break;
    case HK_LANGUAGE:      language_menu(id); break;
    case HK_PLAY_EVERY:    play_every_menu(id); break;
    case HK_PLAY_SET:
        if (data) {
            g_app.cfg.s.slideshow = 0;
            app_save_config();
            rotate_changed();
        } else {
            rotate_play(u->filter == 5 ? L"*" : u->coll, 0);
            app_notice(NOTICE_INFO, L"Playing %ls, a new wallpaper every %d min.", u->filter == 5 ? L"your favourites" : u->coll,
                       g_app.cfg.s.slideshowMin);
        }
        break;
    case HK_SEL:           selection_action(id, data); break;
    case HK_COLL_TEXT:     u->caretOn = 1; SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL); break;
    case HK_SLIDE_SEC: {
        WallpaperEntry *e = customise_entry();
        if (!e || data == entry_slide_sec(e)) break;
        if (pptx_busy(e->id)) app_notice(NOTICE_INFO, L"PowerPoint is still working on '%ls'.", e->name);
        else pptx_set_seconds(e->id, data);
        break;
    }
    case HK_SLIDE_MIN:
        g_app.cfg.s.slideshowMin = SP_CLAMP(data, 1, 1440);
        app_save_config();
        rotate_changed();
        break;
    case HK_SLIDE_FROM:    slide_from_menu(id); break;
    case HK_SCHED_PICK:    sched_pick_menu(id, data); break;
    case HK_SCHED_HOUR:    sched_hour_menu(id, data); break;
    case HK_CARD:
        if (data >= 0 && data < u->viewCount) {
            WallpaperEntry *e = &g_app.cfg.items[u->view[data]];
            int ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
            if (ctrl || shift || selected_count()) {     /* selecting: Ctrl toggles, Shift adds a range */
                if (shift && u->selAnchor >= 0 && u->selAnchor < u->viewCount) {
                    if (!ctrl) select_clear();
                    int a = SP_MIN(u->selAnchor, data), b = SP_MAX(u->selAnchor, data);
                    for (int i = a; i <= b; i++) g_app.cfg.items[u->view[i]].uiMark |= 1;
                } else {
                    e->uiMark ^= 1;
                    u->selAnchor = data;
                }
                break;
            }
            u->selAnchor = data;
            if (e->missing) app_notice(NOTICE_WARN, L"'%ls' can't be shown because the file is missing.", e->name);
            else {
                const wchar_t *current = app_wallpaper_for(target_id());
                if (u->motion != 2 && (!current || wcscmp(current, e->id) != 0)) {
                    u->heroFadeAt = time_ms();
                    if (u->motion == 0 && u->heroRect.right > u->heroRect.left) {
                        for (int j = 0; j < u->flowDrawnCount; j++) {
                            if (wcscmp(u->flowDrawn[j].id, e->id) != 0) continue;
                            D2D1_RECT_F src = u->flowDrawn[j].r;
                            if (src.top < u->viewTop || src.bottom > u->h) break;
                            float thumbH = (src.right - src.left - 12.0f) * 9.0f / 16.0f;
                            u->ghost.from = rectf(src.left + 6, src.top + 6, src.right - src.left - 12, thumbH);
                            u->ghost.to = u->heroRect;
                            str_copy(u->ghost.id, SP_ID_LEN, e->id);
                            u->ghost.t0 = time_ms();
                            u->ghost.active = 1;
                            u->heroFadeAt = 0;
                            break;
                        }
                    }
                    ui_animate();
                }
                app_apply_wallpaper(e->id, target_id());
            }
        }
        break;
    case HK_NAME:
        if (u->textFocus == id) {          /* clicked again while typing: keep the caret blinking */
            u->caretOn = 1;
            SetTimer(u->hwnd, TM_CARET, GetCaretBlinkTime(), NULL);
        } else if (data >= 0 && data < u->viewCount) {
            str_copy(cus.edit, SP_COUNTOF(cus.edit), g_app.cfg.items[u->view[data]].name);
            edit_begin(id, 0);          /* a double click selects the word through the engine */
        }
        break;
    case HK_TARGET:
    case HK_MONITOR:
        u->target = g_app.cfg.s.displayMode == DM_INDEPENDENT ? data : -1;
        break;
    case HK_DISPMODE:
        app_set_display_mode(data);
        u->target = -1;
        break;
    case HK_IDENTIFY:      identify_displays(g_app.mons, g_app.monCount); break;
    case HK_SCR_CHOOSE:    screensaver_menu(id); break;
    case HK_SCR_PREVIEW:
        app_save_config();
        if (!scr_launch(L"/s")) app_notice(NOTICE_ERROR, L"Could not start the screensaver preview.");
        break;
    case HK_SCR_TIMEOUT:   scr_set_timeout(data * 60); break;
    case HK_SCR_DISPLAYS:
        g_app.cfg.s.scrDisplays = (ScrDisplays)SP_CLAMP(data, SCRD_ALL, SCRD_PRIMARY);
        app_save_config();
        break;
    case HK_REC:           if (cus.take && cus.takeSec == data) rec_stop(); else rec_start(data); break;
    case HK_REC_EDIT:      cus.graphs[data] = !cus.graphs[data]; cus.presetOpen = 0; ui_invalidate(); break;
    case HK_REC_REPS:
        if (u->textFocus != id && data >= 0 && data < RP_COUNT) {
            str_printf(cus.edit, SP_COUNTOF(cus.edit), L"%d", preset_reps(data));
            edit_begin(id, 1);
        }
        break;
    case HK_REC_PRESET:
        if (!cus.presetOpen) break;
        if (data >= RP_COUNT && data < 3 * RP_COUNT) {   /* the repeat count's - or + */
            int pi = data % RP_COUNT;
            preset_reps_set(pi, preset_reps(pi) + (data < 2 * RP_COUNT ? -1 : 1));
        } else if (data >= 0) {
            rec_apply_preset(cus.presetFor & 3, cus.presetFor >> 2, data);
            cus.presetOpen = 0;
        } else if (data == -1) {
            cus.presetOpen = 0;
        } else {
            cus.presetEdit = 0;
        }
        ui_invalidate();
        break;
    case HK_REC_DEL:       rec_delete(data); break;
    case HK_REC_PAUSE:     rec_pause(data); break;
    case HK_RULE_ADD:      pick_rule_app(data & 1); break;
    case HK_RULE_DEL: {
        wchar_t *list = (data & 1) ? g_app.cfg.s.muteApps : g_app.cfg.s.pauseApps, app[MAX_PATH];
        if (config_rule_at(list, (data >> 8) & 0x7f, app, SP_COUNTOF(app)) && config_rule_remove(list, app)) app_save_config();
        break;
    }
#ifdef _WIN32
    case HK_SCR_WINDOWS:   ShellExecuteW(NULL, NULL, L"control.exe", L"desk.cpl,,@screensaver", NULL, SW_SHOWNORMAL); break;
#endif
    case HK_UPDATE_CHECK:  update_check(TRUE); ui_invalidate(); break;
    case HK_SAMPLES_CHECK: samples_check(data != 0); ui_invalidate(); break;   /* data: it says Update */
    case HK_PLAYPAUSE:     app_set_paused(!g_app.cfg.s.paused); break;
    case HK_AUDIO:         app_set_audio(!g_app.cfg.s.audio); break;
    case HK_RESTART_CURRENT:
    case HK_RESTART_ENGINE: app_restart_renderer(); break;
    case HK_RESET_SETTINGS: reset_settings(); break;
    case HK_REVEAL: {
        WallpaperEntry *e = config_find(&g_app.cfg, app_wallpaper_for(target_id()));
        if (e && wallpaper_is_url(e->path)) shell_open(e->path);   /* a web page or stream: its link */
        else if (e) shell_reveal(e->path);
        break;
    }
    case HK_TOGGLE:        toggle_setting(data); break;
    case HK_PCHECK:
        if (data >= 0 && data < cus.propCount && cus.props[data].type == CP_CHECKBOX)
            prop_commit(&cus.props[data], wpapi_bool_value(!json_bool(cus.props[data].value, 0)), 0);
        break;
    case HK_PDOWN:
        if (data >= 0 && data < cus.propCount) prop_menu(data, id);
        break;
    case HK_PCOLOR:
        if (data >= 0 && data < cus.propCount && cus.props[data].type == CP_COLOR) prop_pick_colour(data);
        break;
    case HK_PTEXT:
        if (data >= 0 && data < cus.propCount && cus.props[data].type == CP_TEXT && u->textFocus != id) {
            json_str_w(cus.props[data].value, cus.edit, SP_COUNTOF(cus.edit));
            edit_begin(id, 0);
        }
        break;
    case HK_LOOKVAL:
    case HK_PVAL:
        if (u->textFocus != id && value_edit_text(id, cus.edit, SP_COUNTOF(cus.edit))) edit_begin(id, 1);
        break;
    case HK_RESET_LOOK:
        cus.adj = adjust_defaults();
        look_commit(0);
        break;
    case HK_LAYOUT_MODE:
        cus.layout.mode = SP_CLAMP(data, 0, LAYOUT_COUNT - 1);
        layout_commit(0);
        break;
    case HK_LAYOUT_FILL:
        if (data == LFILL_COLOR && cus.layout.fill != LFILL_COLOR) goto pick_colour;   /* Colour: pick one right away */
        cus.layout.fill = SP_CLAMP(data, 0, LFILL_COUNT - 1);
        layout_commit(0);
        break;
    case HK_LAYOUT_RESET: {
        if (data) {                            /* 1 undo, 2 redo */
            layout_history(data == 1 ? -1 : 1);
            break;
        }
        uint32_t keep = cus.layout.color;
        ZeroMemory(&cus.layout, sizeof cus.layout);
        cus.layout.rect[2] = cus.layout.rect[3] = 1.0f;
        cus.layout.color = keep;               /* the colour stays picked; Black shows */
        layout_commit(0);
        break;
    }
    case HK_LAYOUT_COLOR:
    pick_colour: {
        uint32_t rgb = cus.layout.color;
#ifdef _WIN32
        static COLORREF custom[16];
        CHOOSECOLORW cc = { sizeof cc };
        cc.hwndOwner = u->hwnd;
        cc.lpCustColors = custom;
        cc.rgbResult = RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
        cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ENABLEHOOK;
        cc.lpfnHook = colour_dialog_hook;      /* from black, a spectrum pick would keep it black */
        if (!ChooseColorW(&cc)) break;
        rgb = ((uint32_t)GetRValue(cc.rgbResult) << 16) | ((uint32_t)GetGValue(cc.rgbResult) << 8) | GetBValue(cc.rgbResult);
#else
        if (!sp_pick_colour(&rgb)) break;
#endif
        cus.layout.color = rgb & 0xFFFFFF;
        cus.layout.fill = LFILL_COLOR;
        layout_commit(0);
        break;
    }
    case HK_UPSCALE: {
        WallpaperEntry *e = customise_entry();
        int previous = cus.upscale;
        if (data == UPSCALE_REALESRGAN && !upscale_model_ready()) {
            if (model_mgr_download(7)) {
                cus.upscale = data;
                if (e) wpapi_save_upscale(e->id, data);
            } else app_notice(NOTICE_WARN, L"The upscaling model download could not start. Another depth job may be running.");
            ui_invalidate();
            break;
        }
        cus.upscale = data;
        if (e) {
            wpapi_save_upscale(e->id, data);
            if (e->type == WP_VIDEO && (previous == UPSCALE_REALESRGAN || data == UPSCALE_REALESRGAN)) {
                if (data == UPSCALE_REALESRGAN && !depth_upscale_video_ready(e)) depth_upscale_video_start(e);
                if (depth_upscale_video_ready(e) || previous == UPSCALE_REALESRGAN) app_restart_renderer();
                else app_apply_customise();
            } else app_apply_customise();
        }
        ui_invalidate();
        break;
    }
    case HK_DOWNLOAD_UPSCALE:
        if (!model_mgr_download(7)) app_notice(NOTICE_WARN, L"The upscaling model download could not start. Another depth job may be running.");
        ui_invalidate();
        break;
    case HK_MODEL_USE:                         /* an adult filter model: the Store judges again with it */
        if (model_mgr_adult(data) >= 0) adult_model_choose(adult_model_at(model_mgr_adult(data))->key);
        ui_invalidate();
        break;
    case HK_MODEL_DL:
        if (model_mgr_adult(data) >= 0) adult_model_choose(adult_model_at(model_mgr_adult(data))->key);   /* downloading one picks it */
        if (!model_mgr_download(data)) app_notice(NOTICE_WARN, L"The download could not start. Another depth job may be running.");
        ui_invalidate();
        break;
    case HK_MODEL_DEL:
        if (!model_mgr_delete(data)) app_notice(NOTICE_ERROR, L"Could not delete this model. Check that its files are writable and not in use.");
        ui_invalidate();
        break;
    case HK_MODEL_CANCEL:
        depth_cancel();
        ui_invalidate();
        break;
    case HK_DEPTH_PICK:
        g_depthList = !g_depthList;
        ui_invalidate();
        break;
    case HK_SHARP_HELP: {
        int m = g_sharpHelp - 1;
        if (data == 0) {
            shell_open(SHARP_LICENCE_URL);
        } else if (data == 3) {
            if (m >= 0) {
                depth_model_accept(m);
                g_sharpHelp = 0;
                pages_activate(HIT_ID(HK_DEPTH_MODEL, m), 0);   /* accepted: go on as a pick of it, which downloads */
            }
        } else if (data == 1) {
            if (m >= 0 && depth_choose_model(m, u->hwnd)) {
                g_sharpHelp = 0;
                pages_activate(HIT_ID(HK_DEPTH_MODEL, m), 0);   /* chosen: go on as a pick of it */
            }
        } else {
            g_sharpHelp = 0;
        }
        ui_invalidate();
        break;
    }
    case HK_DEPTH_MODEL: {
        /* picking a model is the go-ahead: it downloads if need be and makes this wallpaper cooler with it */
        WallpaperEntry *e = customise_entry();
        DepthState st;
        DepthEstimate est;
        g_depthList = 0;
        depth_get(&st);
        depth_estimate(data, e ? depth_entry_seconds(e) : 0.0, &est);
        if (est.level == 0) {
            app_notice(NOTICE_ERROR, L"%ls needs more memory than this PC has.", depth_model(data)->name);
            ui_invalidate();
            break;
        }
        if (depth_model(data)->user && !depth_model_ready(data) && !depth_model_accepted(data)) {   /* its licence first */
            g_sharpHelp = data + 1;
            ui_invalidate();
            break;
        }
        str_copy(g_app.cfg.s.depthModel, SP_COUNTOF(g_app.cfg.s.depthModel), depth_model(data)->key);
        app_save_config();
        if (e && !st.busy && (depth_can_cool(e) || (e->flags & WPFLAG_DEPTH)) && depth_entry_model(e) != data) {
            e->flags &= ~WPFLAG_NOCOOL;
            depth_start(e->id);
        }
        ui_invalidate();
        break;
    }
    case HK_COOL: {
        WallpaperEntry *e = customise_entry();
        if (!e) break;
        if (data == 2) depth_cancel();
        else if (data == 1) depth_revert(e->id);
        else {
            e->flags &= ~WPFLAG_NOCOOL;      /* asked for by hand: the "interactive images" setting may keep it cool too */
            if (!depth_start(e->id) && model_mgr_downloading_index() >= 6)
                app_notice(NOTICE_WARN, L"Another download is running.");
        }
        ui_invalidate();
        break;
    }
    case HK_RESET_PROPS: {
        WallpaperEntry *e = customise_entry();
        if (e) {
            wpapi_clear_properties(e->id);   /* the look stays; the page gets its default values back */
            cus.forceReload = 1;
            customise_refresh();
            app_apply_customise();
        }
        break;
    }
    case HK_WEB_FPS:
        g_app.cfg.s.webFps = data == 0 ? 30 : data == 1 ? 60 : 0;
        app_save_config();
        ui_invalidate();
        break;
    case HK_THEME:
        g_app.cfg.s.theme = (ThemeMode)data;
        app_save_config();
        ui_refresh_theme();
        break;
    case HK_MOTION:
        g_app.cfg.s.uiMotion = data;
        app_save_config();
        ui_refresh_motion();
        ui_invalidate();
        break;
    case HK_ACCENT_COLOR: {
        uint32_t rgb = g_app.cfg.s.accentColor;
#ifdef _WIN32
        static COLORREF custom[16];
        CHOOSECOLORW cc = { sizeof cc };
        cc.hwndOwner = u->hwnd;
        cc.lpCustColors = custom;
        cc.rgbResult = RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
        cc.Flags = CC_FULLOPEN | CC_RGBINIT;
        if (ChooseColorW(&cc)) rgb = ((uint32_t)GetRValue(cc.rgbResult) << 16) |
                                     ((uint32_t)GetGValue(cc.rgbResult) << 8) | GetBValue(cc.rgbResult);
        else break;
#else
        if (!sp_pick_colour(&rgb)) break;
#endif
        g_app.cfg.s.accentColor = rgb & 0xFFFFFF;
        app_save_config();
        ui_refresh_theme();
        break;
    }
    case HK_OPEN_LOGS:     shell_open(paths_logs()); break;
    case HK_OPEN_DATA:     shell_open(paths_root()); break;
    case HK_NOTICE_CLOSE:  app_notice(NOTICE_NONE, NULL); break;
    case HK_CHANGE:
        u->target = data;
        u->page = PAGE_LIBRARY;
        u->pageAnim = 0.0f;
        ui_animate();
        break;
    case HK_USE_DEFAULT:
        if (data >= 0 && data < g_app.monCount) {
            config_clear_override(&g_app.cfg, g_app.mons[data].id);
            app_save_config();
        }
        break;
    case HK_STORE_TEXT:    pages_store_search_open(); break;
    case HK_STORE_CLEAR:
        if (data == 2) {                 /* the empty page's Reset filters */
            store_set_filter(-1, 0);
            break;
        }
        storep.text[0] = 0;
        pages_store_timer();
        break;
    case HK_STORE_FILTER:  store_filter_menu(data); break;
    case HK_STORE_CARD: {
        wchar_t url[160];
        store_page_url(data, url, SP_COUNTOF(url));
        if (url[0]) shell_open(url);
        break;
    }
    case HK_STORE_DL:      store_download(data); break;
    case HK_STORE_RETRY:   store_retry(); break;
    case HK_GET_WEBVIEW:   shell_open(L"https://go.microsoft.com/fwlink/p/?LinkId=2124703"); break;
    case HK_ABOUT_LINK:
        shell_open(data == 0 ? L"https://gitlab.com/screenplus-group/screenplus"
                   : data == 1 ? L"https://github.com/CoolNinja2009/ScreenPlus"
                               : L"https://gitlab.com/screenplus-group/screenplus/-/issues");
        break;
    case HK_LICENSES: {
        wchar_t p[SP_MAX_PATH];
        path_join(p, SP_COUNTOF(p), paths_exe_dir(), L"licenses");
        shell_open(p);
        break;
    }
    default: break;
    }
    ui_invalidate();
}

void pages_context(int id, int sx, int sy)
{
    Ui *u = g_ui;
    if (HIT_KIND(id) == HK_REC_GRAPH) {
        rec_presets_open(HIT_DATA(id));
        return;
    }
    if (HIT_KIND(id) == HK_REC_PRESET) {             /* a preset: show (or hide) its repeat count */
        int d = HIT_DATA(id);
        if (d >= 0 && d < 3 * RP_COUNT) cus.presetEdit = cus.presetEdit == d % RP_COUNT + 1 ? 0 : d % RP_COUNT + 1;
        ui_invalidate();
        return;
    }
    if (HIT_KIND(id) == HK_STORE_CARD || HIT_KIND(id) == HK_STORE_DL) {
        HMENU m = CreatePopupMenu();
        if (!m) return;
        AppendMenuW(m, MF_STRING, 1, L"Open its page");
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        AppendMenuW(m, MF_STRING, 2, L"Block this wallpaper");
        UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sx, sy, u->hwnd, NULL);
        DestroyMenu(m);
        if (cmd == 1) pages_activate(HIT_ID(HK_STORE_CARD, HIT_DATA(id)), 0);
        else if (cmd == 2) store_block(HIT_DATA(id));
        ui_invalidate();
        return;
    }
    if (HIT_KIND(id) == HK_COLL) {
        wchar_t names[64][64];
        int n = config_collections(&g_app.cfg, names, 64), k = HIT_DATA(id);
        if (k < 0 || k >= n) return;
        HMENU m = CreatePopupMenu();
        if (!m) return;
        AppendMenuW(m, MF_STRING, 2, L"Export collection (.spp)…");
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
        AppendMenuW(m, MF_STRING, 1, L"Delete collection (keeps the wallpapers)");
        UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sx, sy, u->hwnd, NULL);
        DestroyMenu(m);
        if (cmd == 2) {
            wchar_t suggested[SP_MAX_PATH], output[SP_MAX_PATH];
            sp_format_file_name(names[k], L"spp", suggested, SP_COUNTOF(suggested));
            if (sp_format_save_dialog(u->hwnd, suggested, L"spp", output, SP_COUNTOF(output))) {
                if (spp_export_start(names[k], output)) app_notice(NOTICE_INFO, L"Exporting collection '%ls'…", names[k]);
                else app_notice(NOTICE_WARN, L"Could not start the export.");
            }
        } else if (cmd == 1) {
            for (int i = 0; i < g_app.cfg.count; i++) config_tag_set(&g_app.cfg.items[i], names[k], FALSE);
            if (wcscmp(g_app.cfg.s.slideshowFrom, names[k]) == 0) g_app.cfg.s.slideshowFrom[0] = 0;
            if (u->filter == 6 && str_ieq(u->coll, names[k])) { u->filter = 0; u->coll[0] = 0; }
            app_save_config();
            pages_rebuild_view();
        }
        ui_invalidate();
        return;
    }
    if (HIT_KIND(id) != HK_CARD && HIT_KIND(id) != HK_NAME && HIT_KIND(id) != HK_FAV) return;
    int vi = HIT_DATA(id);
    if (vi < 0 || vi >= u->viewCount) return;
    WallpaperEntry e = g_app.cfg.items[u->view[vi]];   /* copy: the library may change */
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING | (e.missing ? MF_GRAYED : 0), 1, L"Apply to all displays");
    for (int i = 0; i < g_app.monCount && i < 16 && g_app.cfg.s.displayMode == DM_INDEPENDENT; i++) {
        wchar_t l[96];
        str_printf(l, SP_COUNTOF(l), L"Apply to display %d (%.40ls)", g_app.mons[i].index, g_app.mons[i].name);
        AppendMenuW(m, MF_STRING | (e.missing ? MF_GRAYED : 0), 100 + (UINT)i, l);
    }
    /* what removing does: a link has no file, a download goes with its entry, anything else stays */
    int link = wallpaper_is_url(e.path), download = url_import_is_download(e.path);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    if (!paths_packaged())
        AppendMenuW(m, MF_STRING | (e.missing ? MF_GRAYED : 0) | (wcscmp(g_app.cfg.screensaver, e.id) == 0 ? MF_CHECKED : 0), 4,
                    L"Use as screensaver");
#ifdef _WIN32
    AppendMenuW(m, MF_STRING | (e.missing ? MF_GRAYED : 0), 2, link ? L"Open link in browser" : L"Show in File Explorer");
#else
    AppendMenuW(m, MF_STRING | (e.missing ? MF_GRAYED : 0), 2, link ? L"Open link in browser" : L"Show in File Manager");
#endif
    AppendMenuW(m, MF_STRING | (e.missing && !link ? MF_GRAYED : 0), 8, L"Export (.spf)…");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | ((e.flags & WPFLAG_FAV) ? MF_CHECKED : 0), 5, L"Favourite");
    AppendMenuW(m, MF_STRING, 6, L"Collections…");
    AppendMenuW(m, MF_STRING | ((e.uiMark & 1) ? MF_CHECKED : 0), 7, L"Select");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 3, link ? L"Remove from library" : download ? L"Remove from library and delete the download"
                                                                          : L"Remove from library (keeps the file)");
    UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sx, sy, u->hwnd, NULL);
    DestroyMenu(m);
    if (cmd == 1) app_apply_wallpaper(e.id, NULL);
    else if (cmd >= 100 && cmd < 116) app_apply_wallpaper(e.id, g_app.mons[cmd - 100].id);
    else if (cmd == 2 && link) shell_open(e.path);
    else if (cmd == 2) shell_reveal(e.path);
    else if (cmd == 3) library_remove(e.id);
    else if (cmd == 4) app_set_screensaver(wcscmp(g_app.cfg.screensaver, e.id) == 0 ? L"" : e.id);
    else if (cmd == 5) favourite_targets(vi);
    else if (cmd == 6) collections_menu(vi, id, sx, sy);
    else if (cmd == 7 && vi < u->viewCount) {
        g_app.cfg.items[u->view[vi]].uiMark ^= 1;
        u->selAnchor = vi;
    }
    else if (cmd == 8) {
        wchar_t suggested[SP_MAX_PATH], output[SP_MAX_PATH];
        sp_format_file_name(e.name, L"spf", suggested, SP_COUNTOF(suggested));
        if (sp_format_save_dialog(u->hwnd, suggested, L"spf", output, SP_COUNTOF(output))) {
            const wchar_t *paths[1] = { output };   /* packs on a worker: a big video doesn't freeze the window */
            if (spf_export_start(&e, 1, paths, NULL)) app_notice(NOTICE_INFO, L"Exporting '%ls'…", e.name);
            else app_notice(NOTICE_WARN, L"Could not start the export.");
        }
    }
    ui_invalidate();
}

void pages_scroll_into_view(int id)
{
    Ui *u = g_ui;
    int page = u->page;
    float top = 0, bottom = 0;
    if (HIT_KIND(id) == HK_CARD && page == PAGE_LIBRARY && u->cols > 0 && u->rowH > 0) {
        int row = HIT_DATA(id) / u->cols;
        float ct = u->gridY + row * u->rowH;      /* content coordinates */
        top = ct - u->scroll[page];
        bottom = top + u->rowH;
    } else {
        int found = 0;
        for (int i = 0; i < u->hitCount; i++)
            if (u->hits[i].id == id) { top = u->hits[i].r.top; bottom = u->hits[i].r.bottom; found = 1; break; }
        if (!found) return;
    }
    float maxScroll = SP_MAX(0.0f, u->contentH[page] - u->viewH);
    if (top < u->viewTop + 8) u->scrollTarget[page] = SP_CLAMP(u->scroll[page] - (u->viewTop + 8 - top), 0.0f, maxScroll);
    else if (bottom > u->h - 8) u->scrollTarget[page] = SP_CLAMP(u->scroll[page] + (bottom - (u->h - 8)), 0.0f, maxScroll);
    ui_animate();
}

int pages_key(UINT vk, int ctrl, int shift)
{
    Ui *u = g_ui;
    if (u->page == PAGE_CUSTOMIZE && ctrl && !u->textFocus && (vk == 'Z' || vk == 'Y') && customise_entry())
        return layout_history(vk == 'Z' && !shift ? -1 : 1), 1;
    if (u->page == PAGE_CUSTOMIZE && customise_key(vk, shift)) return 1;
    if (HIT_KIND(u->focus) == HK_VOLUME && (vk == VK_LEFT || vk == VK_RIGHT)) {   /* a focused volume slider */
        WallpaperEntry *e = HIT_DATA(u->focus) ? customise_entry() : NULL;
        if (HIT_DATA(u->focus) && !e) return 1;
        int v = SP_CLAMP((e ? entry_volume(e) : g_app.cfg.s.volume) + (vk == VK_RIGHT ? 1 : -1) * (shift ? 10 : 1), 0, 100);
        if (e) e->volCut = 100 - v;
        else g_app.cfg.s.volume = v;
        if (e) rec_note_volume(v);
        app_save_config();
        u->focusVisible = 1;
        ui_invalidate();
        return 1;
    }
    if (u->page == PAGE_LIBRARY && ctrl && vk == 'A') {
        selection_action(0, SEL_ALL);
        return 1;
    }
    if (u->page == PAGE_LIBRARY && vk == VK_DELETE && selected_count()) {
        selection_action(0, SEL_REMOVE);
        return 1;
    }
    if (HIT_KIND(u->focus) != HK_CARD || u->page != PAGE_LIBRARY) {
        if (vk == VK_DOWN || vk == VK_UP || vk == VK_NEXT || vk == VK_PRIOR) {
            float d = vk == VK_DOWN ? 60.0f : vk == VK_UP ? -60.0f : vk == VK_NEXT ? u->viewH * 0.9f : -u->viewH * 0.9f;
            float maxScroll = SP_MAX(0.0f, u->contentH[u->page] - u->viewH);
            u->scrollTarget[u->page] = SP_CLAMP(u->scrollTarget[u->page] + d, 0.0f, maxScroll);
            ui_animate();
            return 1;
        }
        return 0;
    }
    int i = HIT_DATA(u->focus), n = u->viewCount, c = SP_MAX(u->cols, 1);
    switch (vk) {
    case VK_LEFT:  i--; break;
    case VK_RIGHT: i++; break;
    case VK_UP:    i -= c; break;
    case VK_DOWN:  i += c; break;
    case VK_HOME:  i = 0; break;
    case VK_END:   i = n - 1; break;
    case VK_DELETE:
        if (i >= 0 && i < n) library_remove(g_app.cfg.items[u->view[i]].id);
        return 1;
    default: return 0;
    }
    i = SP_CLAMP(i, 0, n - 1);
    u->focus = HIT_ID(HK_CARD, i);
    u->focusVisible = 1;
    pages_scroll_into_view(u->focus);
    ui_invalidate();
    return 1;
}

const wchar_t *pages_tooltip(int id)
{
    if (rec_locked(id)) return L"Pause the recording to change this";
    switch (HIT_KIND(id)) {
    case HK_URL:           return L"Import from a link";
    case HK_FAV:           return L"Favourite";
    case HK_IMPORT_FOLDER: return HIT_DATA(id) == 0 ? L"Import a wallpaper folder" : NULL;
    case HK_STORE_CARD: {
        static wchar_t tip[80];
        const StoreState *s = store_get();
        if (HIT_DATA(id) < 0 || HIT_DATA(id) >= s->count) return NULL;
        str_printf(tip, SP_COUNTOF(tip), L"Open on %ls", store_source_name(s->items[HIT_DATA(id)].source));
        return tip;
    }
    case HK_STORE_DL:      return store_dl_tip(HIT_DATA(id));
    case HK_REC:           return cus.take && cus.takeSec == HIT_DATA(id) ? L"Stop recording"
                                : L"Record your changes; they play on a loop";
    case HK_REC_EDIT:      return L"Edit the recording";
    case HK_REC_PAUSE:     return cus.rec[HIT_DATA(id)].paused > 0 ? L"Play the recording" : L"Pause the recording";
    case HK_REC_DEL:       return L"Delete the recording";
    case HK_REC_GRAPH:     return L"Draw over the line to change it; right-click for presets";
    case HK_REC_REPS:      return L"Type how many times it repeats";
    case HK_REC_PRESET:    return HIT_DATA(id) >= 0 && HIT_DATA(id) < RP_COUNT ? L"Right-click to change how many times it repeats" : NULL;
    default:               return NULL;
    }
}
