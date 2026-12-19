/* HTML/CSS/JS wallpapers via the WebView2 COM API (C bindings).
 *
 * Isolation: each wallpaper folder is exposed through a virtual host mapping
 * (https://wallpaper.screenplus.example/...) with cross-origin access denied. Dev tools,
 * context menus, host objects, web messaging, script dialogs, popups, permissions and
 * top-level navigation away from the wallpaper are all disabled. Wallpaper scripts are
 * treated as untrusted and have no channel to Screen+.
 *
 * Suspension: OCCLUDED hides the WebView (Chromium stops producing frames and throttles
 * timers); SUSPENDED additionally calls TrySuspend (page frozen: timers, animations and
 * media stop) and lowers the memory target. When the desktop stays visible while suspended,
 * a JPEG snapshot of the page is shown in the host window instead. One environment (browser
 * process) is shared by all HTML wallpapers.
 *
 * Interactivity: desktop mouse input arrives from the engine (raw input, only while the
 * cursor is over the desktop) and is injected with the DevTools protocol
 * (Input.dispatchMouseEvent): trusted events with :hover/isTrusted semantics and no focus
 * changes. Lively / Wallpaper Engine APIs are provided by wallpaper_api.c. Keyboard input reaches only games
 * (WPFLAG_GAME), and only Space, Enter and the arrows while the desktop has the keyboard (engine.c handle_raw_key):
 * Input.dispatchKeyEvent, trusted keydown/keyup on the page. */
#include "../renderer.h"
#include "../../common/util.h"
#include "../../common/log.h"
#include "../../common/paths.h"
#include "../../common/json.h"
#include "wallpaper_api.h"
#include <WebView2.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define WALLPAPER_HOST L"wallpaper.screenplus.example"
#define WALLPAPER_ORIGIN L"https://" WALLPAPER_HOST L"/"

typedef struct HtmlRenderer HtmlRenderer;

static void place_view(HtmlRenderer *r);
static void present_border(HtmlRenderer *r);
static void view_rect(const HtmlRenderer *r, float f[4]);

/* ------------------------------------------------------------ generic COM callback objects */

typedef HRESULT (*CbFn)(HtmlRenderer *r, void *a, void *b);

typedef struct Callback {
    const void   *lpVtbl;
    volatile LONG refs;
    const IID    *iid;
    HtmlRenderer *owner;
    CbFn          fn;
} Callback;

typedef struct VtblHrPtr {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Callback *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(Callback *);
    ULONG   (STDMETHODCALLTYPE *Release)(Callback *);
    HRESULT (STDMETHODCALLTYPE *Invoke)(Callback *, HRESULT, void *);
} VtblHrPtr;

typedef struct VtblPtrPtr {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Callback *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(Callback *);
    ULONG   (STDMETHODCALLTYPE *Release)(Callback *);
    HRESULT (STDMETHODCALLTYPE *Invoke)(Callback *, void *, void *);
} VtblPtrPtr;

typedef struct VtblHrBool {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Callback *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(Callback *);
    ULONG   (STDMETHODCALLTYPE *Release)(Callback *);
    HRESULT (STDMETHODCALLTYPE *Invoke)(Callback *, HRESULT, BOOL);
} VtblHrBool;

typedef struct VtblHr {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(Callback *, REFIID, void **);
    ULONG   (STDMETHODCALLTYPE *AddRef)(Callback *);
    ULONG   (STDMETHODCALLTYPE *Release)(Callback *);
    HRESULT (STDMETHODCALLTYPE *Invoke)(Callback *, HRESULT);
} VtblHr;

static void html_addref(HtmlRenderer *r);
static void html_release(HtmlRenderer *r);

static HRESULT STDMETHODCALLTYPE cb_qi(Callback *This, REFIID riid, void **ppv)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, This->iid)) {
        *ppv = This;
        InterlockedIncrement(&This->refs);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE cb_addref(Callback *This) { return (ULONG)InterlockedIncrement(&This->refs); }

static ULONG STDMETHODCALLTYPE cb_release(Callback *This)
{
    LONG n = InterlockedDecrement(&This->refs);
    if (n == 0) {
        if (This->owner) html_release(This->owner);
        free(This);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE inv_hr_ptr(Callback *This, HRESULT hr, void *p) { return This->fn(This->owner, (void *)(intptr_t)hr, p); }
static HRESULT STDMETHODCALLTYPE inv_ptr_ptr(Callback *This, void *a, void *b) { return This->fn(This->owner, a, b); }
static HRESULT STDMETHODCALLTYPE inv_hr_bool(Callback *This, HRESULT hr, BOOL ok) { return This->fn(This->owner, (void *)(intptr_t)hr, (void *)(intptr_t)ok); }
static HRESULT STDMETHODCALLTYPE inv_hr(Callback *This, HRESULT hr) { return This->fn(This->owner, (void *)(intptr_t)hr, NULL); }

static const VtblHrPtr  k_vtHrPtr  = { cb_qi, cb_addref, cb_release, inv_hr_ptr };
static const VtblPtrPtr k_vtPtrPtr = { cb_qi, cb_addref, cb_release, inv_ptr_ptr };
static const VtblHrBool k_vtHrBool = { cb_qi, cb_addref, cb_release, inv_hr_bool };
static const VtblHr     k_vtHr     = { cb_qi, cb_addref, cb_release, inv_hr };

static HRESULT noop_fn(HtmlRenderer *r, void *a, void *b) { (void)r; (void)a; (void)b; return S_OK; }
/* Shared completion handlers for fire-and-forget calls; their refcount never reaches zero. */
static Callback g_noopScript = { &k_vtHrPtr, 1 << 30, &IID_ICoreWebView2ExecuteScriptCompletedHandler, NULL, noop_fn };
static Callback g_noopCdp = { &k_vtHrPtr, 1 << 30, &IID_ICoreWebView2CallDevToolsProtocolMethodCompletedHandler, NULL, noop_fn };
static Callback g_noopAdd = { &k_vtHrPtr, 1 << 30, &IID_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, NULL, noop_fn };

static Callback *cb_new(const void *vtbl, const IID *iid, HtmlRenderer *owner, CbFn fn)
{
    Callback *c = (Callback *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->lpVtbl = vtbl;
    c->refs = 1;
    c->iid = iid;
    c->owner = owner;
    c->fn = fn;
    if (owner) html_addref(owner);
    return c;
}

/* ------------------------------------------------------------ shared environment */

#define MAX_WAITERS 16

static struct {
    ICoreWebView2Environment *env;
    int                       creating;
    HtmlRenderer             *waiters[MAX_WAITERS];
    int                       waiterCount;
} g_env;

/* ------------------------------------------------------------ renderer */

struct HtmlRenderer {
    Renderer                  base;
    volatile LONG             refs;
    int                       closed;
    HWND                      hwnd;
    HWND                      notify;
    int                       w, h;
    RECT                      view;           /* the page's bounds in the window (Customise layout) */
    WallpaperLayout           layout;
    int                       srcW, srcH;     /* a depth page's picture (0: the page is the display's shape) */
    uint8_t                  *src;            /* that picture, read once for the border (lazy) */
    int                       srcPW, srcPH, srcFailed;
    ID3D11Texture2D          *srcTex;         /* the part of it the page shows (or 1x1 black for other pages) */
    int                       texW, texH;
    wchar_t                   folder[SP_MAX_PATH];
    wchar_t                   url[SP_MAX_PATH + 64];
    ICoreWebView2Controller  *ctl;
    ICoreWebView2            *wv;
    EventRegistrationToken    tNavStart, tNavDone, tFail, tNewWin, tPerm, tDownload;
    int                       hasTokens, hasDownloadToken;
    WallpaperEntry            wp;          /* copy: format, flags, id, path */
    WallpaperAdjust           adj;         /* Customise panel colour grading (reloadable) */
    JVal                     *sent;        /* property values the page has received (NULL: none yet) */
    int                       isUrl;
    double                    scale;       /* physical px per CSS px */
    int                       wantMask;    /* page probe: 1 audio, 2 system info, 4 current track */
    int                       pausedNotified;
    RenderState               state;
    int                       keepFrame;
    int                       audio;
    int                       live;        /* the page is showing (ACTIVE applied) */
    int                       fading;      /* its sound is fading out; TIMER_FADE then applies the state */
    int                       faded;       /* faded out: fade back in when it shows again */
    int                       readyPosted;
    int                       suspendGen;
    HBITMAP                   snapshot;    /* GDI fallback for the pause snapshot */
    IDXGISwapChain1          *snapSwap;    /* pause snapshot presented on the host window */
    IStream                  *capture;
    IStream                  *grab;        /* html_grab in flight */
    double                    raster;      /* fixed rasterization scale (preview capture), 0: monitor */
    ULONGLONG                 moveSent;    /* a mouseMoved in flight since then (0: none) */
    int                       movePending; /* newer position waiting for it: mvX, mvY, mvButtons */
    double                    mvX, mvY;
    int                       mvButtons;
};

static void html_addref(HtmlRenderer *r) { InterlockedIncrement(&r->refs); }

static void html_release(HtmlRenderer *r)
{
    if (InterlockedDecrement(&r->refs) == 0) {
        if (r->snapshot) DeleteObject(r->snapshot);
        SP_RELEASE(r->srcTex);
        free(r->src);
        SP_RELEASE(r->capture);
        SP_RELEASE(r->grab);
        json_free(r->sent);
        free(r);
    }
}

static void fail(HtmlRenderer *r, HRESULT hr, const wchar_t *msg)
{
    if (r->closed) return;
    renderer_post(r->notify, r->base.rid, REV_FAILED, hr, L"%ls", msg);
}

#define TIMER_PROBE_1 0x5101
#define TIMER_PROBE_2 0x5102
#define TIMER_FADE    0x5103
#define FADE_OUT_MS   600

static void run_js(HtmlRenderer *r, const wchar_t *js)
{
    if (r->wv && !r->closed)
        ICoreWebView2_ExecuteScript(r->wv, js, (ICoreWebView2ExecuteScriptCompletedHandler *)&g_noopScript);
}

static void run_js_utf8(HtmlRenderer *r, const char *js)
{
    wchar_t *w = js ? wide_from_utf8(js, -1) : NULL;
    if (w) {
        run_js(r, w);
        free(w);
    }
}

static void notify_playback(HtmlRenderer *r, int paused)
{
    if (!r->readyPosted || r->pausedNotified == paused) return;
    r->pausedNotified = paused;
    run_js(r, paused ? L"window.__sp&&__sp.playback(true)" : L"window.__sp&&__sp.playback(false)");
}

static HRESULT on_probe(HtmlRenderer *r, void *hrv, void *resultv)
{
    if (r->closed || FAILED((HRESULT)(intptr_t)hrv) || !resultv) return S_OK;
    int m = _wtoi((const wchar_t *)resultv) & 7;
    if (m != r->wantMask) {
        r->wantMask = m;
        LOGI(L"html: page APIs: audio=%d systeminfo=%d track=%d", (m & 1) != 0, (m & 2) != 0, (m & 4) != 0);
        renderer_post(r->notify, r->base.rid, REV_WANTS, S_OK, NULL);
    }
    return S_OK;
}

static void probe_apis(HtmlRenderer *r)
{
    if (!r->wv || r->closed) return;
    Callback *cb = cb_new(&k_vtHrPtr, &IID_ICoreWebView2ExecuteScriptCompletedHandler, r, on_probe);
    if (!cb) return;
    ICoreWebView2_ExecuteScript(r->wv, L"(window.__sp?window.__sp.wants():0)", (ICoreWebView2ExecuteScriptCompletedHandler *)cb);
    cb_release(cb);
}

/* Hands the page the property values it does not have yet (all of them after a navigation). */
static void apply_properties(HtmlRenderer *r)
{
    int fresh = !r->sent;
    char *js = wpapi_properties_js(&r->wp, &r->sent);
    if (js) {
        if (fresh) LOGI(L"html: applying %ls properties", r->wp.format == WPF_LIVELY ? L"Lively" : L"Wallpaper Engine");
        run_js_utf8(r, js);
        free(js);
    }
}

/* Customise panel colour grading for web wallpapers, the CSS twin of the native shader and in
 * the same order: a full-viewport layer whose backdrop-filter grades everything under it
 * (brightness, contrast, saturation, hue), then a layer on top that lifts the blacks towards
 * the tint colour (mix-blend-mode: lighten at the tint strength). Both are click-through and
 * appended to the root, so the page layout is untouched. Gamma has no CSS equivalent (the
 * panel says so). Idempotent: neutral values remove the layers. */
static void apply_adjustments(HtmlRenderer *r)
{
    wpapi_load_adjust(r->wp.id, &r->adj);
    const WallpaperAdjust *a = &r->adj;
    char f[200] = "";
    int n = 0;
    if (a->brightness) n += snprintf(f + n, sizeof f - n, "brightness(%.3f) ", 1.0 + a->brightness / 100.0 * 0.6);
    if (a->contrast)   n += snprintf(f + n, sizeof f - n, "contrast(%.3f) ", 1.0 + a->contrast / 100.0);
    if (a->saturation) n += snprintf(f + n, sizeof f - n, "saturate(%.3f) ", 1.0 + a->saturation / 100.0);
    if (a->hue)        n += snprintf(f + n, sizeof f - n, "hue-rotate(%ddeg) ", a->hue);
    StrBuf b = { 0 };
    sb_puts(&b, "(function(){var d=document.documentElement;if(!d)return;"
                "var g=document.getElementById('__sp_grade'),t=document.getElementById('__sp_tint');"
                "function layer(id,z){var e=document.createElement('div');e.id=id;e.style.cssText='position:fixed;"
                "left:0;top:0;width:100vw;height:100vh;margin:0;padding:0;border:0;pointer-events:none;z-index:'+z;"
                "d.appendChild(e);return e;}");
    if (f[0])
        sb_printf(&b, "if(!g)g=layer('__sp_grade',2147483646);g.style.setProperty('backdrop-filter','%s');"
                      "g.style.setProperty('-webkit-backdrop-filter','%s');", f, f);
    else
        sb_puts(&b, "if(g)g.remove();");
    if (a->tintLift > 0) {
        int tr = (int)(((a->tint >> 16) & 255) * a->tintBrightness / 100);
        int tg = (int)(((a->tint >> 8) & 255) * a->tintBrightness / 100);
        int tb = (int)((a->tint & 255) * a->tintBrightness / 100);
        sb_printf(&b, "if(!t){t=layer('__sp_tint',2147483647);t.style.mixBlendMode='lighten';}"
                      "t.style.background='rgb(%d,%d,%d)';t.style.opacity='%.3f';", tr, tg, tb, a->tintLift / 100.0);
    } else {
        sb_puts(&b, "if(t)t.remove();");
    }
    sb_puts(&b, "})();");
    if (!b.failed) run_js_utf8(r, b.p);
    sb_free(&b);
}

/* r->audio is the volume (0 muted); below 100 the page's sound goes through k_fadeJs's __spVol */
static void apply_audio(HtmlRenderer *r)
{
    ICoreWebView2_8 *w8 = NULL;
    if (r->wv && SUCCEEDED(ICoreWebView2_QueryInterface(r->wv, &IID_ICoreWebView2_8, (void **)&w8))) {
        ICoreWebView2_8_put_IsMuted(w8, r->audio ? FALSE : TRUE);
        ICoreWebView2_8_Release(w8);
    }
    if (r->audio) {
        wchar_t js[64];
        double v = r->audio / 100.0;
        str_printf(js, SP_COUNTOF(js), L"window.__spVol&&__spVol(%.4f)", v * v);
        run_js(r, js);
    }
}

static void set_memory_target(HtmlRenderer *r, int low)
{
    ICoreWebView2_19 *w19 = NULL;
    if (r->wv && SUCCEEDED(ICoreWebView2_QueryInterface(r->wv, &IID_ICoreWebView2_19, (void **)&w19))) {
        ICoreWebView2_19_put_MemoryUsageTargetLevel(w19, low ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
                                                             : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
        ICoreWebView2_19_Release(w19);
    }
}

static HRESULT on_suspended(HtmlRenderer *r, void *hrv, void *okv)
{
    (void)hrv;
    if (!r->closed && !(BOOL)(intptr_t)okv) LOGD(L"html: TrySuspend declined");
    return S_OK;
}

static void deep_suspend(HtmlRenderer *r)
{
    ICoreWebView2Controller_put_IsVisible(r->ctl, FALSE);
    ICoreWebView2_3 *w3 = NULL;
    if (SUCCEEDED(ICoreWebView2_QueryInterface(r->wv, &IID_ICoreWebView2_3, (void **)&w3))) {
        Callback *cb = cb_new(&k_vtHrBool, &IID_ICoreWebView2TrySuspendCompletedHandler, r, on_suspended);
        if (cb) {
            ICoreWebView2_3_TrySuspend(w3, (ICoreWebView2TrySuspendCompletedHandler *)cb);
            cb_release(cb);
        }
        ICoreWebView2_3_Release(w3);
    }
    set_memory_target(r, 1);
}

static HRESULT on_captured(HtmlRenderer *r, void *hrv, void *unused)
{
    (void)unused;
    HRESULT hr = (HRESULT)(intptr_t)hrv;
    if (r->closed) return S_OK;
    if (SUCCEEDED(hr) && r->capture && r->state == RS_SUSPENDED) {
        LARGE_INTEGER zero = { 0 };
        IStream_Seek(r->capture, zero, STREAM_SEEK_SET, NULL);
        HRESULT dh = S_OK;
        int vw = SP_MAX(r->view.right - r->view.left, 1), vh = SP_MAX(r->view.bottom - r->view.top, 1);
        float f[4];
        view_rect(r, f);
        HBITMAP bmp = image_decode_cover(NULL, r->capture, vw, vh, &dh);
        if (bmp) {
            /* Present the frozen frame on the host window (flip model, visible on every desktop
             * host); the WebView is hidden afterwards so this frame stays on screen. */
            DIBSECTION ds;
            ID3D11Texture2D *tex = NULL;
            wchar_t err[SP_ERR_LEN];
            if (GetObjectW(bmp, sizeof ds, &ds) == sizeof ds && ds.dsBm.bmBits &&
                gfx_texture_from_bgra(ds.dsBm.bmBits, vw, vh, &tex, err, SP_COUNTOF(err)) &&
                SUCCEEDED(gfx_present(r->hwnd, &r->snapSwap, tex, vw, vh, r->w, r->h, NULL, 0, f, &r->layout))) {
                DeleteObject(bmp);
            } else {
                if (r->snapshot) DeleteObject(r->snapshot);
                r->snapshot = bmp;
                InvalidateRect(r->hwnd, NULL, FALSE);
            }
            SP_RELEASE(tex);
        }
    }
    SP_RELEASE(r->capture);
    if (r->state == RS_SUSPENDED && r->ctl) deep_suspend(r);
    return S_OK;
}

static void apply_state(HtmlRenderer *r)
{
    if (!r->ctl || r->closed) return;
    if (r->state != RS_ACTIVE && r->live) {
        if (r->fading) return;                   /* TIMER_FADE applies the latest state */
        if (r->audio && r->readyPosted && !r->faded) {
            /* audible: fade its sound out (k_fadeJs) before the page stops, not a cut */
            run_js(r, L"window.__spFade&&__spFade(0,600)");             /* FADE_OUT_MS */
            r->fading = r->faded = 1;
            SetTimer(r->hwnd, TIMER_FADE, FADE_OUT_MS + 50, NULL);
            return;
        }
    }
    if (r->fading) {
        KillTimer(r->hwnd, TIMER_FADE);
        r->fading = 0;
    }
    r->live = r->state == RS_ACTIVE;
    switch (r->state) {
    case RS_ACTIVE:
        set_memory_target(r, 0);
        ICoreWebView2Controller_put_IsVisible(r->ctl, TRUE);   /* also resumes a suspended page */
        notify_playback(r, 0);
        if (r->faded) {
            run_js(r, L"window.__spFade&&__spFade(1,400)");
            r->faded = 0;
        }
        if (r->snapshot) {
            DeleteObject(r->snapshot);
            r->snapshot = NULL;
        }
        gfx_release(&r->snapSwap);   /* the live page covers the host window again, */
        present_border(r);           /* and its border the rest */
        break;
    case RS_OCCLUDED:
        notify_playback(r, 1);
        ICoreWebView2Controller_put_IsVisible(r->ctl, FALSE);
        break;
    case RS_SUSPENDED:
        notify_playback(r, 1);
        if (r->keepFrame && r->readyPosted && !r->capture) {
            /* desktop stays visible: freeze on a snapshot of the current page */
            if (SUCCEEDED(CreateStreamOnHGlobal(NULL, TRUE, &r->capture))) {
                Callback *cb = cb_new(&k_vtHr, &IID_ICoreWebView2CapturePreviewCompletedHandler, r, on_captured);
                HRESULT hr = cb ? ICoreWebView2_CapturePreview(r->wv, COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_JPEG,
                                                               r->capture, (ICoreWebView2CapturePreviewCompletedHandler *)cb)
                                : E_OUTOFMEMORY;
                if (cb) cb_release(cb);
                if (SUCCEEDED(hr)) return;
                SP_RELEASE(r->capture);
            }
        }
        if (!r->capture) deep_suspend(r);
        break;
    default:
        ICoreWebView2Controller_put_IsVisible(r->ctl, FALSE);
        break;
    }
}

/* ---- WebView events */

static HRESULT on_nav_starting(HtmlRenderer *r, void *sender, void *argsv)
{
    (void)sender;
    ICoreWebView2NavigationStartingEventArgs *args = (ICoreWebView2NavigationStartingEventArgs *)argsv;
    LPWSTR uri = NULL;
    if (SUCCEEDED(ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &uri)) && uri) {
        int allowed = str_istarts(uri, L"about:blank") ||
                      (r->isUrl ? (str_istarts(uri, L"https://") || str_istarts(uri, L"http://"))
                                : str_istarts(uri, WALLPAPER_ORIGIN));
        if (!allowed) {
            ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
            if (!r->closed) LOGW(L"html: blocked navigation away from the wallpaper (%.120ls)", uri);
        }
        CoTaskMemFree(uri);
    }
    return S_OK;
}

static HRESULT on_nav_completed(HtmlRenderer *r, void *sender, void *argsv)
{
    (void)sender;
    if (r->closed) return S_OK;
    ICoreWebView2NavigationCompletedEventArgs *args = (ICoreWebView2NavigationCompletedEventArgs *)argsv;
    BOOL ok = FALSE;
    ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(args, &ok);
    if (!ok) {
        COREWEBVIEW2_WEB_ERROR_STATUS st = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
        ICoreWebView2NavigationCompletedEventArgs_get_WebErrorStatus(args, &st);
        if (st == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) return S_OK;
        wchar_t msg[128];
        str_printf(msg, SP_COUNTOF(msg), L"The wallpaper page failed to load (WebView2 error %d)", (int)st);
        fail(r, E_FAIL, msg);
        return S_OK;
    }
    if (!r->readyPosted) {
        r->readyPosted = 1;
        LOGI(L"html: page loaded");
        if (r->audio && r->audio < 100) apply_audio(r);     /* the volume, now the page's scripts exist */
        renderer_post(r->notify, r->base.rid, REV_READY, S_OK, NULL);
        apply_state(r);
    }
    /* (Re)applied after every successful navigation, e.g. when the page reloads itself. */
    json_free(r->sent);
    r->sent = NULL;
    apply_properties(r);
    apply_adjustments(r);
    probe_apis(r);
    SetTimer(r->hwnd, TIMER_PROBE_1, 2500, NULL);   /* listeners registered after async init */
    SetTimer(r->hwnd, TIMER_PROBE_2, 8000, NULL);
    return S_OK;
}

static HRESULT on_process_failed(HtmlRenderer *r, void *sender, void *argsv)
{
    (void)sender;
    if (r->closed) return S_OK;
    ICoreWebView2ProcessFailedEventArgs *args = (ICoreWebView2ProcessFailedEventArgs *)argsv;
    COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
    ICoreWebView2ProcessFailedEventArgs_get_ProcessFailedKind(args, &kind);
    switch (kind) {
    case COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED:
        SP_RELEASE(g_env.env);    /* environment is dead: the next renderer creates a new one */
        fail(r, E_FAIL, L"The WebView2 browser process exited");
        break;
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED:
        fail(r, E_FAIL, L"The wallpaper page crashed (renderer process exited)");
        break;
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE:
        fail(r, E_FAIL, L"The wallpaper page stopped responding");
        break;
    default:
        LOGW(L"html: WebView2 helper process failed (kind %d); WebView2 recovers it automatically", (int)kind);
        break;
    }
    return S_OK;
}

static HRESULT on_new_window(HtmlRenderer *r, void *sender, void *argsv)
{
    (void)r; (void)sender;
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled((ICoreWebView2NewWindowRequestedEventArgs *)argsv, TRUE);
    return S_OK;
}

static HRESULT on_permission(HtmlRenderer *r, void *sender, void *argsv)
{
    (void)r; (void)sender;
    ICoreWebView2PermissionRequestedEventArgs_put_State((ICoreWebView2PermissionRequestedEventArgs *)argsv,
                                                        COREWEBVIEW2_PERMISSION_STATE_DENY);
    return S_OK;
}

static HRESULT on_download(HtmlRenderer *r, void *sender, void *argsv)
{
    (void)sender;
    ICoreWebView2DownloadStartingEventArgs_put_Cancel((ICoreWebView2DownloadStartingEventArgs *)argsv, TRUE);
    if (!r->closed) LOGW(L"html: blocked a download started by the wallpaper");
    return S_OK;
}

/* Frame-rate cap: requestAnimationFrame callbacks only run on frames at least 1000/fps ms apart,
 * minus half a vsync so a 200 Hz display settles on every third frame (67 fps), not a 3/4 mix.
 * Skipped callbacks are re-queued, so the page draws nothing and Chromium presents nothing on
 * those frames. All callbacks of one frame share the decision; ids stay cancellable. Pages that
 * time by the clock keep their speed. window.__spFps(n) changes the cap live. */
static int g_fpsCap = 60;

static const wchar_t k_fpsJs[] =
    L"(function(){var w=window,raf=w.requestAnimationFrame,caf=w.cancelAnimationFrame;if(!raf||w.__spFps)return;"
    L"var fps=%d,last=-1e9,dec=-1,ok=true,prev=-1,vs=0,q=new Map(),seq=0;"
    L"function allow(t){if(t===dec)return ok;dec=t;var d=t-prev;prev=t;if(d>0&&d<50)vs=vs?Math.min(d,vs+0.05):d;"
    L"ok=!fps||t-last>=1000/fps-vs/2;if(ok)last=t;return ok;}"
    L"w.requestAnimationFrame=function(cb){var id=++seq;var tick=function(t){if(!q.has(id))return;"
    L"if(!allow(t)){q.set(id,raf.call(w,tick));return;}q.delete(id);cb(t);};q.set(id,raf.call(w,tick));return id;};"
    L"w.cancelAnimationFrame=function(id){var n=q.get(id);if(n!==undefined){caf.call(w,n);q.delete(id);}};"
    L"Object.defineProperty(w,'__spFps',{value:function(n){fps=n|0;}});})();";

/* Pause fade: every AudioContext's output passes through a gain Screen+ owns (connect/disconnect to its destination
 * are redirected; ctx.destination itself is untouched), and media elements are ramped by volume. __spFade(to, ms)
 * ramps both; apply_state fades out before a page stops and back in when it shows again. */
static const wchar_t k_fadeJs[] =
    L"(function(){var w=window;if(w.__spFade)return;var lvl=1,vol=1,gains=[],media=new Set(),timer=0;"
    L"var N=w.AudioNode,D=w.AudioDestinationNode,O=w.OfflineAudioContext;"
    L"if(N&&D&&w.WeakRef){var oc=N.prototype.connect,od=N.prototype.disconnect;"
    L"var tap=function(n){if(!(n instanceof D)||(O&&n.context instanceof O))return n;var c=n.context,g=c.__spG;"
    L"if(!g){g=c.createGain();g.gain.value=lvl*vol;oc.call(g,n);Object.defineProperty(c,'__spG',{value:g});gains.push(new WeakRef(g));}return g;};"
    L"N.prototype.connect=function(n){var a=Array.prototype.slice.call(arguments);a[0]=tap(n);var r=oc.apply(this,a);return n instanceof N?n:r;};"
    L"N.prototype.disconnect=function(n){if(!arguments.length)return od.call(this);var a=Array.prototype.slice.call(arguments);a[0]=tap(n);return od.apply(this,a);};}"
    L"var M=w.HTMLMediaElement;if(M&&w.WeakRef){var op=M.prototype.play;M.prototype.play=function(){media.add(new WeakRef(this));"
    L"if(lvl*vol<1&&this.__spV===undefined){this.__spV=this.volume;this.volume=this.__spV*lvl*vol;}return op.apply(this,arguments);};}"
    L"var els=function(){var s=[];document.querySelectorAll('audio,video').forEach(function(e){s.push(e);});"
    L"media.forEach(function(r){var e=r.deref();if(!e)media.delete(r);else if(s.indexOf(e)<0)s.push(e);});return s;};"
    L"Object.defineProperty(w,'__spFade',{value:function(to,ms){var from=lvl;lvl=to;"
    L"gains=gains.filter(function(r){var g=r.deref();if(!g)return false;var t=g.context.currentTime;"
    L"try{g.gain.cancelScheduledValues(t);g.gain.setValueAtTime(g.gain.value,t);g.gain.linearRampToValueAtTime(to*vol,t+ms/1000);}catch(e){}return true;});"
    L"var list=els();list.forEach(function(e){if(e.__spV===undefined)e.__spV=e.volume;});"
    L"clearInterval(timer);var t0=performance.now();"
    L"timer=setInterval(function(){var k=Math.min(1,(performance.now()-t0)/ms),v=(from+(to-from)*k)*vol;"
    L"list.forEach(function(e){try{e.volume=Math.max(0,Math.min(1,e.__spV*v));}catch(x){}});"
    L"if(k>=1){clearInterval(timer);if(to*vol>=1)list.forEach(function(e){try{e.volume=e.__spV;}catch(x){}delete e.__spV;});}},30);}});"
    L"Object.defineProperty(w,'__spVol',{value:function(v){if(v===vol)return;vol=v;w.__spFade(lvl,1);}});})();";

void html_set_fps_cap(int fps)
{
    g_fpsCap = fps == 30 || fps == 60 ? fps : 0;
}

static void apply_fps(HtmlRenderer *r)
{
    wchar_t js[64];
    str_printf(js, SP_COUNTOF(js), L"window.__spFps&&__spFps(%d)", g_fpsCap);
    ICoreWebView2_ExecuteScript(r->wv, js, (ICoreWebView2ExecuteScriptCompletedHandler *)&g_noopScript);
}

static void configure(HtmlRenderer *r)
{
    ICoreWebView2Settings *st = NULL;
    if (SUCCEEDED(ICoreWebView2_get_Settings(r->wv, &st))) {
        ICoreWebView2Settings_put_AreDevToolsEnabled(st, FALSE);
        ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(st, FALSE);
        ICoreWebView2Settings_put_AreDefaultScriptDialogsEnabled(st, FALSE);
        ICoreWebView2Settings_put_AreHostObjectsAllowed(st, FALSE);
        ICoreWebView2Settings_put_IsWebMessageEnabled(st, FALSE);
        ICoreWebView2Settings_put_IsStatusBarEnabled(st, FALSE);
        ICoreWebView2Settings_put_IsZoomControlEnabled(st, FALSE);
        ICoreWebView2Settings_put_IsBuiltInErrorPageEnabled(st, FALSE);
        ICoreWebView2Settings8 *s8 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(st, &IID_ICoreWebView2Settings8, (void **)&s8))) {
            ICoreWebView2Settings8_put_IsReputationCheckingRequired(s8, FALSE);   /* no SmartScreen calls */
            ICoreWebView2Settings8_Release(s8);
        }
        ICoreWebView2Settings_Release(st);
    }
    ICoreWebView2Controller2 *c2 = NULL;
    if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(r->ctl, &IID_ICoreWebView2Controller2, (void **)&c2))) {
        COREWEBVIEW2_COLOR black = { 255, 0, 0, 0 };
        ICoreWebView2Controller2_put_DefaultBackgroundColor(c2, black);
        ICoreWebView2Controller2_Release(c2);
    }
    struct { CbFn fn; int kind; } evs[] = {
        { on_nav_starting, 0 }, { on_nav_completed, 1 }, { on_process_failed, 2 }, { on_new_window, 3 }, { on_permission, 4 }
    };
    for (size_t i = 0; i < SP_COUNTOF(evs); i++) {
        static const IID *iids[] = { &IID_ICoreWebView2NavigationStartingEventHandler, &IID_ICoreWebView2NavigationCompletedEventHandler,
                                     &IID_ICoreWebView2ProcessFailedEventHandler, &IID_ICoreWebView2NewWindowRequestedEventHandler,
                                     &IID_ICoreWebView2PermissionRequestedEventHandler };
        Callback *cb = cb_new(&k_vtPtrPtr, iids[i], r, evs[i].fn);
        if (!cb) continue;
        switch (evs[i].kind) {
        case 0: ICoreWebView2_add_NavigationStarting(r->wv, (ICoreWebView2NavigationStartingEventHandler *)cb, &r->tNavStart); break;
        case 1: ICoreWebView2_add_NavigationCompleted(r->wv, (ICoreWebView2NavigationCompletedEventHandler *)cb, &r->tNavDone); break;
        case 2: ICoreWebView2_add_ProcessFailed(r->wv, (ICoreWebView2ProcessFailedEventHandler *)cb, &r->tFail); break;
        case 3: ICoreWebView2_add_NewWindowRequested(r->wv, (ICoreWebView2NewWindowRequestedEventHandler *)cb, &r->tNewWin); break;
        case 4: ICoreWebView2_add_PermissionRequested(r->wv, (ICoreWebView2PermissionRequestedEventHandler *)cb, &r->tPerm); break;
        }
        cb_release(cb);
    }
    r->hasTokens = 1;
    ICoreWebView2_4 *w4 = NULL;
    if (SUCCEEDED(ICoreWebView2_QueryInterface(r->wv, &IID_ICoreWebView2_4, (void **)&w4))) {
        Callback *cb = cb_new(&k_vtPtrPtr, &IID_ICoreWebView2DownloadStartingEventHandler, r, on_download);
        if (cb) {
            r->hasDownloadToken = SUCCEEDED(ICoreWebView2_4_add_DownloadStarting(w4, (ICoreWebView2DownloadStartingEventHandler *)cb, &r->tDownload));
            cb_release(cb);
        }
        ICoreWebView2_4_Release(w4);
    }
    /* Lively / Wallpaper Engine API shim, injected before any page script runs. */
    ICoreWebView2_AddScriptToExecuteOnDocumentCreated(r->wv, wpapi_shim_js(),
        (ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler *)&g_noopAdd);
    /* Always installed (cap 0 passes every frame), so the setting can change without a reload. */
    wchar_t fpsJs[SP_COUNTOF(k_fpsJs) + 8];
    str_printf(fpsJs, SP_COUNTOF(fpsJs), k_fpsJs, g_fpsCap);
    ICoreWebView2_AddScriptToExecuteOnDocumentCreated(r->wv, fpsJs,
        (ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler *)&g_noopAdd);
    ICoreWebView2_AddScriptToExecuteOnDocumentCreated(r->wv, k_fadeJs,
        (ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler *)&g_noopAdd);
}

static HRESULT on_controller(HtmlRenderer *r, void *hrv, void *ctlv)
{
    HRESULT hr = (HRESULT)(intptr_t)hrv;
    if (r->closed) return S_OK;
    if (FAILED(hr) || !ctlv) {
        wchar_t msg[96];
        str_printf(msg, SP_COUNTOF(msg), L"Could not create the WebView2 control (0x%08lX)", (unsigned long)hr);
        fail(r, hr, msg);
        return S_OK;
    }
    r->ctl = (ICoreWebView2Controller *)ctlv;
    ICoreWebView2Controller_AddRef(r->ctl);
    if (FAILED(ICoreWebView2Controller_get_CoreWebView2(r->ctl, &r->wv)) || !r->wv) {
        fail(r, E_FAIL, L"WebView2 returned no web view");
        return S_OK;
    }
    configure(r);
    if (r->raster > 0) {   /* preview capture: lay out like a 1080p desktop, render smaller */
        ICoreWebView2Controller3 *c3 = NULL;
        if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(r->ctl, &IID_ICoreWebView2Controller3, (void **)&c3))) {
            ICoreWebView2Controller3_put_ShouldDetectMonitorScaleChanges(c3, FALSE);
            ICoreWebView2Controller3_put_RasterizationScale(c3, r->raster);
            ICoreWebView2Controller3_Release(c3);
        }
    }
    LOGI(L"html: controller ready, navigating to %ls", r->url);
    SetRectEmpty(&r->view);
    place_view(r);
    ICoreWebView2Controller_put_IsVisible(r->ctl, TRUE);
    apply_audio(r);

    ICoreWebView2_3 *w3 = NULL;
    hr = r->isUrl ? S_FALSE : ICoreWebView2_QueryInterface(r->wv, &IID_ICoreWebView2_3, (void **)&w3);
    if (hr == S_OK) {
        hr = ICoreWebView2_3_SetVirtualHostNameToFolderMapping(w3, WALLPAPER_HOST, r->folder,
                                                               COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
        ICoreWebView2_3_Release(w3);
    }
    if (FAILED(hr)) {
        fail(r, hr, L"This WebView2 Runtime is too old (virtual host mapping unsupported). Update the WebView2 Runtime.");
        return S_OK;
    }
    hr = ICoreWebView2_Navigate(r->wv, r->url);
    if (FAILED(hr)) fail(r, hr, L"Could not navigate to the wallpaper page");
    return S_OK;
}

static void create_controller(HtmlRenderer *r)
{
    Callback *cb = cb_new(&k_vtHrPtr, &IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, r, on_controller);
    if (!cb) {
        fail(r, E_OUTOFMEMORY, L"Out of memory");
        return;
    }
    HRESULT hr = ICoreWebView2Environment_CreateCoreWebView2Controller(
        g_env.env, r->hwnd, (ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *)cb);
    cb_release(cb);
    if (FAILED(hr)) fail(r, hr, L"Could not create the WebView2 control");
}

static HRESULT on_environment(HtmlRenderer *unused, void *hrv, void *envv)
{
    (void)unused;
    HRESULT hr = (HRESULT)(intptr_t)hrv;
    g_env.creating = 0;
    if (SUCCEEDED(hr) && envv) {
        g_env.env = (ICoreWebView2Environment *)envv;
        ICoreWebView2Environment_AddRef(g_env.env);
        LOGI(L"html: WebView2 environment ready");
    } else {
        LOGE(L"html: WebView2 environment creation failed 0x%08lX", (unsigned long)hr);
    }
    int n = g_env.waiterCount;
    HtmlRenderer *waiters[MAX_WAITERS];
    memcpy(waiters, g_env.waiters, sizeof(HtmlRenderer *) * (size_t)n);
    g_env.waiterCount = 0;
    for (int i = 0; i < n; i++) {
        HtmlRenderer *r = waiters[i];
        if (!r->closed) {
            if (g_env.env) create_controller(r);
            else fail(r, hr, L"The WebView2 Runtime could not be started");
        }
        html_release(r);
    }
    return S_OK;
}

static wchar_t g_captureUdf[SP_MAX_PATH];   /* preview capture process: its own profile */
static wchar_t g_profileUdf[SP_MAX_PATH];   /* screensaver process: its own profile, normal pacing */

void html_capture_mode(const wchar_t *userDataFolder)
{
    str_copy(g_captureUdf, SP_COUNTOF(g_captureUdf), userDataFolder);
}

void html_set_profile(const wchar_t *userDataFolder)
{
    str_copy(g_profileUdf, SP_COUNTOF(g_profileUdf), userDataFolder);
}

static BOOL request_environment(HtmlRenderer *r)
{
    if (g_env.env) {
        create_controller(r);
        return TRUE;
    }
    if (g_env.waiterCount >= MAX_WAITERS) return FALSE;
    /* Register as a waiter first: the completion handler may run synchronously. */
    html_addref(r);
    g_env.waiters[g_env.waiterCount++] = r;
    if (g_env.creating) return TRUE;
    g_env.creating = 1;
    /* Autoplay for wallpaper media without a user gesture. The capture window is off-screen, so
     * Chromium must not treat it as occluded or background (it would stop animating). */
    SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
                            g_captureUdf[0] ? L"--autoplay-policy=no-user-gesture-required --disable-features=CalculateNativeWinOcclusion "
                                              L"--disable-backgrounding-occluded-windows --disable-renderer-backgrounding "
                                              L"--disable-background-timer-throttling"
                                            : L"--autoplay-policy=no-user-gesture-required");
    Callback *cb = cb_new(&k_vtHrPtr, &IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, NULL, on_environment);
    HRESULT hr = cb ? CreateCoreWebView2EnvironmentWithOptions(NULL, g_captureUdf[0] ? g_captureUdf : g_profileUdf[0] ? g_profileUdf : paths_webview(), NULL,
                                                               (ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *)cb)
                    : E_OUTOFMEMORY;
    if (cb) cb_release(cb);
    if (FAILED(hr)) {
        LOGE(L"html: CreateCoreWebView2EnvironmentWithOptions failed 0x%08lX", (unsigned long)hr);
        g_env.creating = 0;
        for (int i = 0; i < g_env.waiterCount; i++) {
            if (g_env.waiters[i] == r) {                  /* still queued: undo our registration */
                g_env.waiters[i] = g_env.waiters[--g_env.waiterCount];
                html_release(r);
                break;
            }
        }
        return FALSE;
    }
    return TRUE;
}

/* ------------------------------------------------------------ preview capture */

static HRESULT on_grabbed(HtmlRenderer *r, void *hrv, void *unused)
{
    (void)unused;
    HRESULT hr = (HRESULT)(intptr_t)hrv;
    IStream *st = r->grab;
    r->grab = NULL;
    if (!st) return S_OK;
    if (r->closed || FAILED(hr)) SP_RELEASE(st);
    if (!r->closed && !PostMessageW(r->hwnd, WM_SP_HTML_GRAB, (WPARAM)hr, (LPARAM)st) && st) IStream_Release(st);
    return S_OK;
}

BOOL html_grab(Renderer *base)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    if (!r || !r->wv || r->closed || !r->readyPosted || r->grab) return FALSE;
    if (FAILED(CreateStreamOnHGlobal(NULL, TRUE, &r->grab))) return FALSE;
    Callback *cb = cb_new(&k_vtHr, &IID_ICoreWebView2CapturePreviewCompletedHandler, r, on_grabbed);
    HRESULT hr = cb ? ICoreWebView2_CapturePreview(r->wv, COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_JPEG, r->grab,
                                                   (ICoreWebView2CapturePreviewCompletedHandler *)cb)
                    : E_OUTOFMEMORY;
    if (cb) cb_release(cb);
    if (FAILED(hr)) SP_RELEASE(r->grab);
    return SUCCEEDED(hr);
}

/* ------------------------------------------------------------ vtable */

static void hr_set_state(Renderer *base, RenderState st, BOOL keepFrame)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    if (r->state == st && r->keepFrame == (keepFrame ? 1 : 0)) return;
    r->state = st;
    r->keepFrame = keepFrame ? 1 : 0;
    apply_state(r);
}

static void hr_resize(Renderer *base, int w, int h)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    r->w = w;
    r->h = h;
    place_view(r);
}

static void hr_set_audio(Renderer *base, BOOL on)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    r->audio = SP_CLAMP(on, 0, 100);
    apply_audio(r);
}

static BOOL hr_paint(Renderer *base, HDC dc, const RECT *rc)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    if (r->snapSwap) return TRUE;
    if (!r->snapshot) {
        RECT full = { 0, 0, r->w, r->h };
        if (EqualRect(&r->view, &full) || IsRectEmpty(&r->view)) return FALSE;
        uint32_t c = r->layout.fill == LFILL_COLOR ? r->layout.color : 0;
        HBRUSH b = CreateSolidBrush(RGB((c >> 16) & 255, (c >> 8) & 255, c & 255));
        if (b) {
            FillRect(dc, rc, b);           /* the page's own window covers its part */
            DeleteObject(b);
        }
        return TRUE;
    }
    HDC mem = CreateCompatibleDC(dc);
    if (!mem) return FALSE;
    HGDIOBJ old = SelectObject(mem, r->snapshot);
    BitBlt(dc, r->view.left, r->view.top, r->view.right - r->view.left, r->view.bottom - r->view.top, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
    return TRUE;
}

static void hr_describe(Renderer *base, wchar_t *buf, size_t cap)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    UINT32 pid = 0;
    if (r->wv) ICoreWebView2_get_BrowserProcessId(r->wv, &pid);
    str_printf(buf, cap, L"WebView2 \u00B7 %ls%ls%ls \u00B7 browser pid %u \u00B7 %ls",
               r->wp.format == WPF_LIVELY ? L"Lively" : r->wp.format == WPF_WE ? L"Wallpaper Engine" : L"HTML",
               r->wantMask & 1 ? L" \u00B7 audio-reactive" : L"", r->wantMask & 2 ? L" \u00B7 system info" : L"", pid,
               r->state == RS_SUSPENDED ? L"suspended" : r->state == RS_OCCLUDED ? L"hidden" : L"live");
}

static int hr_wants(Renderer *base)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    int m = RENDER_WANT_INPUT;
    if ((r->wantMask & 1) || (r->wp.flags & WPFLAG_AUDIO)) m |= RENDER_WANT_AUDIO;
    if ((r->wantMask & 2) || (r->wp.flags & WPFLAG_SYSINFO)) m |= RENDER_WANT_SYSINFO;
    if (r->wantMask & 4) m |= RENDER_WANT_TRACK;
    return m;
}

/* Customise panel changed: send the changed property values and the grading to the live page.
 * Not limited to the active state: a hidden or suspended page runs the scripts when it resumes. */
static void hr_apply(Renderer *base)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    wpapi_load_layout(r->wp.id, &r->layout);
    if (!r->srcW && r->layout.fill != LFILL_COLOR) r->layout.fill = LFILL_BLACK;
    place_view(r);
    if (!r->wv || r->closed || !r->readyPosted) return;   /* the first navigation applies everything */
    apply_fps(r);
    apply_properties(r);
    apply_adjustments(r);
}

static HRESULT on_moved(HtmlRenderer *r, void *a, void *b);

/* The page's rect as display fractions. */
static void view_rect(const HtmlRenderer *r, float f[4])
{
    float w = (float)SP_MAX(r->w, 1), h = (float)SP_MAX(r->h, 1);
    f[0] = r->view.left / w;
    f[1] = r->view.top / h;
    f[2] = (r->view.right - r->view.left) / w;
    f[3] = (r->view.bottom - r->view.top) / h;
}

/* The border around a page that doesn't cover its display, presented on the host window by the GPU path images
 * use (GDI on a desktop-hosted window never shows): a depth page's picture filled around (black, colour, blur,
 * mirror, edges), other pages' black or colour. The live page's own window covers the rect. */
static void present_border(HtmlRenderer *r)
{
    float f[4];
    view_rect(r, f);
    if (r->state == RS_SUSPENDED) return;                   /* the pause snapshot is on screen */
    if (!layout_uncovered(f) || r->w < 1 || r->h < 1) {
        gfx_release(&r->snapSwap);
        return;
    }
    if (r->srcW && !r->src && !r->srcFailed && !(r->src = wallpaper_source_pixels(&r->wp, r->w, r->h, &r->srcPW, &r->srcPH)))
        r->srcFailed = 1;
    /* a depth page covers its rect (crops to it), so the border is made from the same part of the picture */
    int cw = 1, ch = 1, cx = 0, cy = 0;
    if (r->src) {
        double want = (double)f[2] * r->w / SP_MAX((double)f[3] * r->h, 1.0), have = (double)r->srcPW / r->srcPH;
        cw = r->srcPW;
        ch = r->srcPH;
        if (want > have * 1.005) ch = SP_MAX((int)(cw / want + 0.5), 1);
        else if (want < have / 1.005) cw = SP_MAX((int)(ch * want + 0.5), 1);
        cx = (r->srcPW - cw) / 2;
        cy = (r->srcPH - ch) / 2;
    }
    if (r->srcTex && (r->texW != cw || r->texH != ch)) SP_RELEASE(r->srcTex);
    if (!r->srcTex) {
        wchar_t err[SP_ERR_LEN];
        uint8_t black[4] = { 0, 0, 0, 255 }, *px = black;
        if (r->src && (px = (uint8_t *)malloc((size_t)cw * ch * 4)) != NULL)
            for (int y = 0; y < ch; y++) memcpy(px + (size_t)y * cw * 4, r->src + ((size_t)(cy + y) * r->srcPW + cx) * 4, (size_t)cw * 4);
        if (px && gfx_texture_from_bgra(px, px == black ? 1 : cw, px == black ? 1 : ch, &r->srcTex, err, SP_COUNTOF(err))) {
            r->texW = px == black ? 1 : cw;
            r->texH = px == black ? 1 : ch;
        }
        if (px != black) free(px);
    }
    if (r->srcTex && FAILED(gfx_present(r->hwnd, &r->snapSwap, r->srcTex, r->texW, r->texH, r->w, r->h, NULL, 0, f, &r->layout)))
        gfx_release(&r->snapSwap);
}

/* A page is laid out at the layout's rect: a depth page has its picture's shape, so every preset moves it; other
 * pages are the display's shape, so only Custom does. The window around it shows the border: black or a colour,
 * or for a depth page its picture blurred, mirrored or stretched from the edges. */
static void place_view(HtmlRenderer *r)
{
    float f[4];
    layout_rect(&r->layout, r->srcW, r->srcH, r->w, r->h, f);
    RECT rc = { (LONG)lroundf(f[0] * r->w), (LONG)lroundf(f[1] * r->h), (LONG)lroundf((f[0] + f[2]) * r->w),
                (LONG)lroundf((f[1] + f[3]) * r->h) };
    if (rc.right <= rc.left) rc.right = rc.left + 1;
    if (rc.bottom <= rc.top) rc.bottom = rc.top + 1;
    BOOL moved = !EqualRect(&rc, &r->view);
    r->view = rc;
    if (r->ctl && moved) {
        ICoreWebView2Controller_put_Bounds(r->ctl, rc);
        ICoreWebView2Controller_NotifyParentWindowPositionChanged(r->ctl);
    }
    present_border(r);
    InvalidateRect(r->hwnd, NULL, FALSE);
}

static void send_mouse(HtmlRenderer *r, const char *type, double x, double y, const char *button, int buttons,
                       int clicks, double dy, Callback *done)
{
    wchar_t json[320];
    str_printf(json, SP_COUNTOF(json),
               L"{\"type\":\"%hs\",\"x\":%.2f,\"y\":%.2f,\"button\":\"%hs\",\"buttons\":%d,\"clickCount\":%d,"
               L"\"deltaX\":0,\"deltaY\":%.2f,\"pointerType\":\"mouse\"}",
               type, x, y, button, buttons, clicks, dy);
    ICoreWebView2_CallDevToolsProtocolMethod(r->wv, L"Input.dispatchMouseEvent", json,
        (ICoreWebView2CallDevToolsProtocolMethodCompletedHandler *)(done ? done : &g_noopCdp));
}

/* Moves are coalesced: one in flight at a time, the latest position sent when it completes. Raw
 * input arrives at the mouse's polling rate (up to 1000/s+); queued calls would leave a slow page
 * trailing the cursor. A call that never completes stops gating after 250 ms. */
static void send_move(HtmlRenderer *r, double x, double y, int buttons)
{
    ULONGLONG now = GetTickCount64();
    if (r->moveSent && now - r->moveSent < 250) {
        r->mvX = x; r->mvY = y; r->mvButtons = buttons; r->movePending = 1;
        return;
    }
    r->movePending = 0;
    Callback *cb = cb_new(&k_vtHrPtr, &IID_ICoreWebView2CallDevToolsProtocolMethodCompletedHandler, r, on_moved);
    r->moveSent = cb ? now : 0;
    send_mouse(r, "mouseMoved", x, y, "none", buttons, 0, 0.0, cb);
    if (cb) cb_release(cb);
}

static HRESULT on_moved(HtmlRenderer *r, void *a, void *b)
{
    (void)a; (void)b;
    r->moveSent = 0;
    if (r->movePending && r->wv && !r->closed && r->state == RS_ACTIVE) send_move(r, r->mvX, r->mvY, r->mvButtons);
    return S_OK;
}

static void send_key(HtmlRenderer *r, const RendererInput *in)
{
    const char *key, *code, *text = NULL;
    switch (in->key) {
    case VK_SPACE:  key = " "; code = "Space"; text = " "; break;
    case VK_RETURN: key = "Enter"; code = "Enter"; text = "\\r"; break;
    case VK_LEFT:   key = code = "ArrowLeft"; break;
    case VK_UP:     key = code = "ArrowUp"; break;
    case VK_RIGHT:  key = code = "ArrowRight"; break;
    case VK_DOWN:   key = code = "ArrowDown"; break;
    default: return;
    }
    BOOL down = in->kind == RIN_KEYDOWN;
    wchar_t json[320];
    str_printf(json, SP_COUNTOF(json),
               L"{\"type\":\"%hs\",\"key\":\"%hs\",\"code\":\"%hs\",\"windowsVirtualKeyCode\":%d,\"nativeVirtualKeyCode\":%d,"
               L"\"autoRepeat\":%hs%hs%hs%hs}",
               down ? (text ? "keyDown" : "rawKeyDown") : "keyUp", key, code, in->key, in->key,
               in->repeat ? "true" : "false", down && text ? ",\"text\":\"" : "", down && text ? text : "", down && text ? "\"" : "");
    ICoreWebView2_CallDevToolsProtocolMethod(r->wv, L"Input.dispatchKeyEvent", json,
        (ICoreWebView2CallDevToolsProtocolMethodCompletedHandler *)&g_noopCdp);
}

static void hr_input(Renderer *base, const RendererInput *in)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    if (!r->wv || r->closed || !r->readyPosted || r->state != RS_ACTIVE) return;
    if (in->kind == RIN_KEYDOWN || in->kind == RIN_KEYUP) {
        send_key(r, in);
        return;
    }
    double x = (in->x - r->view.left) / r->scale, y = (in->y - r->view.top) / r->scale, dy = 0.0;
    if (in->kind == RIN_MOVE) {
        send_move(r, x, y, in->buttons);
        return;
    }
    r->movePending = 0;   /* clicks, wheel and leave carry their own position */
    const char *type = "mouseMoved", *button = "none";
    int clicks = 0;
    switch (in->kind) {
    case RIN_DOWN:  type = "mousePressed"; clicks = 1; break;
    case RIN_UP:    type = "mouseReleased"; clicks = 1; break;
    case RIN_WHEEL: type = "mouseWheel"; dy = -in->wheel * 100.0 / WHEEL_DELTA; break;
    case RIN_LEAVE: x = -16.0; y = -16.0; break;   /* outside the viewport: mouseout/mouseleave */
    default: break;
    }
    if (in->kind == RIN_DOWN || in->kind == RIN_UP) button = in->button == 1 ? "right" : in->button == 2 ? "middle" : "left";
    send_mouse(r, type, x, y, button, in->buttons, clicks, dy, NULL);
}

static void hr_feed(Renderer *base, int what, const char *payload)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    if (!r->wv || r->closed || !r->readyPosted || r->state != RS_ACTIVE || !payload) return;
    StrBuf b = { 0 };
    if (what == RENDER_FEED_TRACK) {
        sb_puts(&b, "window.__sp&&__sp.track(");
        json_write_string(&b, payload);           /* livelyCurrentTrack receives the JSON as a string */
    } else {
        sb_puts(&b, what == RENDER_FEED_AUDIO ? "window.__sp&&__sp.audio(" : "window.__sp&&__sp.sysinfo(");
        sb_puts(&b, payload);
    }
    sb_puts(&b, ")");
    if (!b.failed) run_js_utf8(r, b.p);
    sb_free(&b);
}

static void hr_on_timer(Renderer *base, UINT_PTR id)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    if (id == TIMER_FADE) {
        KillTimer(r->hwnd, id);
        r->fading = 0;
        apply_state(r);
        return;
    }
    if (id != TIMER_PROBE_1 && id != TIMER_PROBE_2) return;
    KillTimer(r->hwnd, id);
    probe_apis(r);
}

static void hr_destroy(Renderer *base)
{
    HtmlRenderer *r = (HtmlRenderer *)base;
    r->closed = 1;
    KillTimer(r->hwnd, TIMER_PROBE_1);
    KillTimer(r->hwnd, TIMER_PROBE_2);
    KillTimer(r->hwnd, TIMER_FADE);
    if (r->wv && r->hasDownloadToken) {
        ICoreWebView2_4 *w4 = NULL;
        if (SUCCEEDED(ICoreWebView2_QueryInterface(r->wv, &IID_ICoreWebView2_4, (void **)&w4))) {
            ICoreWebView2_4_remove_DownloadStarting(w4, r->tDownload);
            ICoreWebView2_4_Release(w4);
        }
    }
    if (r->wv && r->hasTokens) {
        ICoreWebView2_remove_NavigationStarting(r->wv, r->tNavStart);
        ICoreWebView2_remove_NavigationCompleted(r->wv, r->tNavDone);
        ICoreWebView2_remove_ProcessFailed(r->wv, r->tFail);
        ICoreWebView2_remove_NewWindowRequested(r->wv, r->tNewWin);
        ICoreWebView2_remove_PermissionRequested(r->wv, r->tPerm);
    }
    if (r->ctl) ICoreWebView2Controller_Close(r->ctl);
    SP_RELEASE(r->wv);
    SP_RELEASE(r->ctl);
    gfx_release(&r->snapSwap);
    html_release(r);
}

static const RendererVtbl k_htmlVtbl = { hr_set_state, hr_resize, hr_set_audio, hr_paint, hr_describe, hr_destroy,
                                         hr_wants, hr_input, hr_feed, hr_on_timer, hr_apply };

BOOL html_runtime_version(wchar_t *buf, size_t cap)
{
    LPWSTR ver = NULL;
    HRESULT hr = GetAvailableCoreWebView2BrowserVersionString(NULL, &ver);
    BOOL ok = SUCCEEDED(hr) && ver && ver[0];
    if (buf) str_copy(buf, cap, ok ? ver : L"");
    CoTaskMemFree(ver);
    return ok;
}

Renderer *html_renderer_create(const RendererContext *ctx, wchar_t *err, size_t errCap)
{
    if (!html_runtime_version(NULL, 0)) {
        str_copy(err, errCap, L"The Microsoft Edge WebView2 Runtime is not installed. Install it from "
                              L"https://go.microsoft.com/fwlink/p/?LinkId=2124703 to use HTML wallpapers.");
        return NULL;
    }
    int isUrl = wallpaper_is_url(ctx->wp->path);
    if (!isUrl && !file_exists(ctx->wp->path)) {
        str_copy(err, errCap, L"The wallpaper's HTML entry file was not found");
        return NULL;
    }
    HtmlRenderer *r = (HtmlRenderer *)calloc(1, sizeof *r);
    if (!r) {
        str_copy(err, errCap, L"Out of memory");
        return NULL;
    }
    r->base.vt = &k_htmlVtbl;
    r->base.rid = ctx->rid;
    r->base.type = WP_HTML;
    r->refs = 1;
    r->hwnd = ctx->hwnd;
    r->notify = ctx->notify;
    r->w = ctx->width;
    r->h = ctx->height;
    r->audio = SP_CLAMP(ctx->audio, 0, 100);
    r->state = RS_ACTIVE;
    r->wp = *ctx->wp;
    if ((r->wp.flags & WPFLAG_DEPTH) && !wallpaper_source_size(&r->wp, &r->srcW, &r->srcH)) r->srcW = r->srcH = 0;
    wpapi_load_layout(r->wp.id, &r->layout);
    if (!r->srcW && r->layout.fill != LFILL_COLOR) r->layout.fill = LFILL_BLACK;
    r->isUrl = isUrl;
    r->scale = ctx->dpi ? ctx->dpi / 96.0 : 1.0;
    r->raster = ctx->rasterScale;
    r->pausedNotified = -1;
    if (isUrl) {
        str_copy(r->url, SP_COUNTOF(r->url), ctx->wp->path);
    } else {
        path_dirname(r->folder, SP_COUNTOF(r->folder), ctx->wp->path);
        char enc[SP_MAX_PATH * 3];
        if (!url_encode_path(enc, sizeof enc, path_filename(ctx->wp->path))) {
            html_release(r);
            str_copy(err, errCap, L"Invalid wallpaper file name");
            return NULL;
        }
        str_printf(r->url, SP_COUNTOF(r->url), L"%ls%hs", WALLPAPER_ORIGIN, enc);
    }
    if (!request_environment(r)) {
        r->closed = 1;
        html_release(r);
        str_copy(err, errCap, L"Could not start the WebView2 Runtime");
        return NULL;
    }
    return &r->base;
}

void html_shutdown(void)
{
    SP_RELEASE(g_env.env);
}
