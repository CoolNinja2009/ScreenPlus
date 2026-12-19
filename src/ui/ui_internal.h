#pragma once
#include "../app/app.h"
#include "ui.h"
#ifndef _WIN32
#include "../linux/d2d_cairo.h"
#endif
#include "textedit.h"
#include "thumbs.h"
#ifdef _WIN32
#include "dwrite_c.h"
#include "d2d_c.h"
#else
#include "../linux/d2d_cairo.h"
#endif
#include "../renderer/html/wallpaper_api.h"

#define UI_MAX_HITS 768

/* identify.c: each display's number in its corner for a moment, like Windows display settings */
void identify_displays(const MonitorInfo *mons, int n);

/* shared WM_TIMER ids between ui_core and the pages */
enum UiTimer { TM_ANIM = 1, TM_CARET = 2, TM_STATS = 3, TM_THUMBS = 4, TM_STORE = 5, TM_EXPORT_DRAG = 6 };

enum { PAGE_LIBRARY = 0, PAGE_DISPLAYS = 1, PAGE_CUSTOMIZE = 2, PAGE_STORE = 3, PAGE_SETTINGS = 4, PAGE_COUNT = 5 };

enum HitKind {
    HK_NONE = 0, HK_NAV, HK_IMPORT, HK_IMPORT_FOLDER, HK_SEARCH, HK_SEARCH_CLEAR, HK_FILTER, HK_CARD, HK_TARGET,
    HK_PLAYPAUSE, HK_AUDIO, HK_RESTART_CURRENT, HK_REVEAL, HK_TOGGLE, HK_THEME, HK_LANGUAGE, HK_MOTION, HK_WEB_FPS, HK_OPEN_LOGS, HK_OPEN_DATA,
    HK_RESTART_ENGINE, HK_NOTICE_CLOSE, HK_MONITOR, HK_USE_DEFAULT, HK_CHANGE, HK_GET_WEBVIEW, HK_LICENSES, HK_ABOUT_LINK,
    HK_SCROLLBAR, HK_SLIDER, HK_DISC, HK_PCHECK, HK_PSLIDER, HK_PDOWN, HK_PCOLOR, HK_PTEXT, HK_RESET_LOOK,
    HK_RESET_PROPS, HK_LOOKVAL, HK_PVAL, HK_URL, HK_URL_TEXT, HK_URL_MODE, HK_URL_GO, HK_URL_CLOSE,
    HK_NAME,    /* library card name; HK_COOL: data 0 make it, 1 back to the plain image, 2 cancel */
    HK_COOL,
    HK_DISPMODE, HK_IDENTIFY, HK_SCR_CHOOSE, HK_SCR_PREVIEW, HK_SCR_TIMEOUT, HK_SCR_DISPLAYS, HK_SCR_WINDOWS,
    HK_STORE_TEXT, HK_STORE_CLEAR, HK_STORE_CARD, HK_STORE_DL, HK_STORE_RETRY,  /* Store; data: the item's index */
    HK_STORE_FILTER,                                                            /* data: SF_* */
    HK_UPDATE_CHECK, HK_SAMPLES_CHECK, HK_RESET_SETTINGS, HK_ACCENT_COLOR,
    HK_UPSCALE,                       /* Customise upscaling; data: UPSCALE_* */
    HK_DEPTH_PICK, HK_DEPTH_MODEL,    /* depth model list: open/close; pick (data: depth_model index) */
    HK_SHARP_HELP,                    /* SHARP's licence: 0 read it, 1 choose own file, 2 close, 3 accept and download */
    HK_RULE_ADD, HK_RULE_DEL,         /* app rules; data: list (0 pause, 1 mute), DEL adds index << 8 */
    HK_REC, HK_REC_EDIT, HK_REC_DEL,  /* Customise recordings; data: section (REC_LOOK, REC_PROPS) */
    HK_REC_PAUSE,                     /* pause / play a recording; data: section */
    HK_REC_SPEED, HK_REC_SMOOTH,      /* the graph view's sliders; data: section */
    HK_REC_GRAPH,                     /* a track's graph (draw over it); data: section | track << 1 */
    HK_REC_PRESET,                    /* the graph presets (right-click a graph); data: preset, -1 closes, -2 the panel */
    HK_REC_REPS,                      /* a preset's repeat count, typed; data: preset */
    HK_FAV,                           /* a card's star; data: view index */
    HK_COLL,                          /* a collection chip; data: its index in the chip row */
    HK_SORT,                          /* the Library's sort menu */
    HK_SEL,                           /* selection bar; data: SEL_* */
    HK_COLL_TEXT, HK_COLL_SAVE, HK_COLL_CANCEL, HK_COLL_PANEL, /* new collection dialog */
    HK_PREVIEW_ADD, HK_PREVIEW_CANCEL, HK_PREVIEW_PANEL,       /* an opened .spf/.spp */
    HK_VOLUME,                        /* volume slider; data 0: Settings (every wallpaper), 1: Customise (this one) */
    HK_SLIDE_SEC,                     /* Customise: a presentation's seconds per slide; data: seconds */
    HK_SLIDE_MIN,                     /* Settings: slideshow minutes; data: minutes */
    HK_SLIDE_FROM,                    /* Settings: which wallpapers the slideshow shows (menu) */
    HK_SCHED_PICK, HK_SCHED_HOUR,     /* Settings: day/night wallpaper and start hour; data 0 day, 1 night */
    HK_PLAY_SET,                      /* Library: play the shown collection or favourites as a slideshow (data 1: stop) */
    HK_PLAY_EVERY,                    /* Library: its minutes menu */
    HK_GAMES,                         /* Library, Games chip: Download games */
    HK_DOWNLOAD_UPSCALE,              /* Customise: download the upscaling model */
    HK_MODEL_DL, HK_MODEL_DEL, HK_MODEL_CANCEL, HK_MODEL_USE, /* Settings: Model Manager (USE: an adult filter model) */
    HK_LAYOUT_MODE,                   /* Customise layout: a preset; data: LAYOUT_* */
    HK_LAYOUT_FILL,                   /* the border fill; data: LFILL_* */
    HK_LAYOUT_PIC,                    /* the editor: drag the picture (data 0) or a handle (left 1, right 2, top 4, bottom 8) */
    HK_LAYOUT_COLOR,                  /* pick the fill colour */
    HK_LAYOUT_RESET
};
enum { SEL_FAV, SEL_COLL, SEL_REMOVE, SEL_CLEAR, SEL_ALL };

#define HIT_ID(kind, data) ((int)(((kind) << 16) | ((unsigned)(data) & 0xffff)))
#define HIT_KIND(id)       ((id) >> 16)
#define HIT_DATA(id)       ((int)(short)((id) & 0xffff))

enum { TOG_STARTUP, TOG_TRAY, TOG_FULLSCREEN, TOG_COVERED, TOG_LOCK, TOG_BATTERY, TOG_AUDIO, TOG_RECOVER,
       TOG_HTML_MOUSE, TOG_HTML_SPECTRUM, TOG_LIVELY, TOG_URL, TOG_DEPTH_ALL,
       TOG_SCR_ENABLE, TOG_SCR_AUDIO, TOG_SCR_MOUSE, TOG_SCR_LOCK, TOG_AUTO_UPDATE, TOG_STILL, TOG_AUTO_SAMPLES,
       TOG_SLIDESHOW, TOG_SHUFFLE, TOG_SCHEDULE, TOG_BARE_UI, TOG_ADULT, TOG_COUNT };

typedef struct Hit {
    int         id;
    D2D1_RECT_F r;
    int         focusable;
    int         cursor;    /* 0 arrow, 1 hand, 2 ibeam, 3 crosshair, 4 move, 5 size NW-SE, 6 NE-SW, 7 W-E, 8 N-S */
} Hit;

typedef struct Theme {
    int          dark;
    D2D1_COLOR_F bg, tint, sidebar, navActive, panel, panelHover, border, highlight, text, text2, text3,
                 accent, onAccent, success, warning, danger, chip, field, separator, scrim, track, shadow;
} Theme;

typedef struct Thumb {
    wchar_t           id[SP_ID_LEN];
    int               large;
    int               state;   /* 0 none, 1 requested, 2 ready, 3 unavailable */
    int               w, h;        /* stored bitmap size */
    int               reqW, reqH;  /* pixel size last requested */
    ID2D1Bitmap      *bmp;     /* still image */
    ID2D1BitmapBrush *brush;
    ID2D1Bitmap     **frames;  /* animation (frameCount > 1): one bitmap per frame, drawn through brush */
    uint16_t         *delays;  /* ms per frame */
    int               frameCount, cur;
    double            nextAt;  /* time_ms when the next frame is due (0: not started) */
    double            readyAt; /* first decoded frame arrival */
    uint32_t          used;    /* frame counter of last use */
} Thumb;

typedef struct Ui {
    HWND                   hwnd;
    ID2D1Factory          *d2d;
    ID2D1HwndRenderTarget *rt;
    ID2D1SolidColorBrush  *brush;
    IDWriteFactory        *dw;
    IDWriteTextFormat     *fTitle, *fHeading, *fBody, *fBodyB, *fSmall, *fSmallB, *fCaption, *fBrand, *fIcon, *fIconL,
                          *fIconS, *fCenter, *fCenterS, *fWrap, *fWrapC;
    float                  scale;          /* DIP -> px */
    float                  w, h;           /* client size in DIPs */
    int                    backdrop;       /* system backdrop material active */
    Theme                  t;
    Theme                  themeFrom, themeTarget;
    double                 themeT0;
    int                    themeReady, themeActive;
    float                  themeDuration;
    float                  alpha;          /* global alpha multiplier (page transitions) */

    int                    page;
    float                  pageAnim;
    int                    motion, motionSystem; /* resolved and OS animation preference */
    struct { int id; float value; int target; uint32_t used; } hover[48];
    struct { int id; float value; int active; uint32_t used; } chipMotion[48];
    struct { wchar_t id[SP_ID_LEN]; float selection; int selected, current; double currentAt; uint32_t used; } cardMotion[48];
    int                    pressId, focusId;
    float                  pressAmt, focusAmt;
    float                  navY, navFrom;
    double                 navT0;
    float                  pageDx;
    int                    pageFrom;
    double                 hoverBlockUntil;
    struct { wchar_t id[SP_ID_LEN]; D2D1_RECT_F r; } flowOld[UI_MAX_HITS], flowDrawn[UI_MAX_HITS];
    int                    flowOldCount, flowDrawnCount;
    double                 flowT0;
    D2D1_RECT_F            heroRect;
    struct { wchar_t id[SP_ID_LEN]; D2D1_RECT_F from, to; double t0; int active; } ghost;
    double                 heroFadeAt;
    wchar_t                noticeText[256];
    int                    noticeKind;
    float                  noticeH, noticeFrom, noticeTo;
    double                 noticeT0;
    double                 brandAt, statusAt;
    double                 emptyPulseAt;
    double                 resetSweepAt, starAt;
    wchar_t                starId[SP_ID_LEN];
    int                    starOn;
    double                 presetAt;
    float                  urlH, urlFrom, urlTo;
    double                 urlT0;
    float                  depthListH, depthListFrom, depthListTo;
    double                 depthListT0;
    double                 storeSkeletonAt;
    wchar_t                statusText[64];
    float                  depthFill, depthTarget;
    double                 depthFillAt;
    struct { int id; float value, target; double lastAt; uint32_t used; } storeFill[48];
    int                    progressId;
    float                  progressFill;
    struct { int kind; float pos, from; int to; double t0; } segment[12];
    D2D1_RECT_F            filterPill, filterFrom, filterTo;
    int                    filterPillId, filterPillReady;
    double                 filterPillAt;
    float                  filterScrollLag;
    float                  scroll[PAGE_COUNT], scrollTarget[PAGE_COUNT], contentH[PAGE_COUNT], viewTop, viewH;

    Hit                    hits[UI_MAX_HITS];
    int                    hitCount;
    D2D1_RECT_F            pressedRect;    /* geometry of the control being dragged */
    int                    hot, pressed, focus, focusVisible, tracking;
    float                  mx, my;

    wchar_t                search[96];
    wchar_t                setSearch[64];
    int                    searchFocus, caretOn;
    int                    filter;         /* 0 all, 1 image, 2 video, 3 html, 4 recent, 5 favourites, 6 collection coll */
    wchar_t                coll[64];
    int                    selAnchor;      /* view index a Shift+click selects from */
    int                    target;         /* -1 all displays, else index into g_app.mons */
    int                    textFocus;      /* hit id of the Customise field being typed into, 0 none */
    int                   *view;
    int                    viewCount, viewCap, cols;
    float                  gridY, rowH;    /* grid origin (content coordinates) and row pitch */
    float                  gridX, colW;    /* grid left edge and column pitch */
    float                  pressX, pressY; /* where the button went down */
    int                    cardDrag;       /* a library card is being dragged to a new place */
    int                    cardAway;       /* ...and has left the grid: the Shell draws it, the grid keeps its gap */
    D2D1_RECT_F            dragDrawn;      /* where the dragged card was last drawn, lift included */
    float                  tog[TOG_COUNT], togTarget[TOG_COUNT], togVelocity[TOG_COUNT];
    double                 showRequestedAt;

    Thumb                 *thumbs;
    int                    thumbCount, thumbCap;
    int                    thumbTimer;     /* animated thumbnails on screen: frame timer running */
    uint32_t               frame;
    int                    animating;
    int                    trace;
    double                 lastTick;
    int                    statsTimer;
    const wchar_t         *iconFont;
    HWND                   tip;            /* tooltip for icon-only buttons (pages_tooltip) */
    int                    tipId;          /* hit id the tooltip currently describes */
} Ui;

extern Ui *g_ui;

/* ui_core.c — drawing primitives (all coordinates in DIPs) */
D2D1_COLOR_F col(uint32_t rgb, float a);
D2D1_COLOR_F col_a(D2D1_COLOR_F c, float a);
D2D1_RECT_F  rectf(float x, float y, float w, float h);
int          in_rect(D2D1_RECT_F r, float x, float y);
void         ui_fill(D2D1_RECT_F r, D2D1_COLOR_F c);
void         ui_rrect(D2D1_RECT_F r, float radius, D2D1_COLOR_F c);
void         ui_rrect_stroke(D2D1_RECT_F r, float radius, float width, D2D1_COLOR_F c);
void         ui_line(float x0, float y0, float x1, float y1, float width, D2D1_COLOR_F c);
void         ui_circle(float cx, float cy, float r, D2D1_COLOR_F c);
void         ui_text(const wchar_t *s, IDWriteTextFormat *f, D2D1_RECT_F r, D2D1_COLOR_F c);
float        ui_text_width(const wchar_t *s, IDWriteTextFormat *f);
float        ui_text_height(const wchar_t *s, IDWriteTextFormat *f, float w);   /* wrapped to w */
void         ui_icon(wchar_t glyph, IDWriteTextFormat *f, D2D1_RECT_F r, D2D1_COLOR_F c);
void         ui_glass(D2D1_RECT_F r, float radius, int hover, int elevated);
void         ui_glass_amount(D2D1_RECT_F r, float radius, float hover, float elevated);
void         ui_hit(int id, D2D1_RECT_F r, int focusable, int cursor);
int          ui_is_hot(int id);
int          ui_is_down(int id);
void         ui_focus_ring(D2D1_RECT_F r, float radius, int id);
void         ui_push_clip(D2D1_RECT_F r);
void         ui_pop_clip(void);
void         ui_invalidate(void);
void         ui_animate(void);
void         ui_refresh_motion(void);
float        ui_motion_hover(int id, int hot);
float        ui_motion_curve(float p, int curve);
D2D1_COLOR_F ui_motion_color(D2D1_COLOR_F a, D2D1_COLOR_F b, float p);
void         ui_refresh_theme(void);
void         ui_draw_thumb(const WallpaperEntry *e, D2D1_RECT_F r, float radius, int large);
/* The whole picture (aspect: its width / height) stretched over r, as a layout shows it; FALSE: not loaded yet. */
BOOL         ui_draw_thumb_stretch(const WallpaperEntry *e, D2D1_RECT_F r, float aspect, float opacity);
BOOL         ui_draw_thumb_border(const WallpaperEntry *e, D2D1_RECT_F pic, D2D1_RECT_F cv, D2D1_RECT_F cover, float aspect,
                                  int fill);
const wchar_t *ui_type_icon(WallpaperType t);

/* widgets */
enum { BTN_SECONDARY = 0, BTN_PRIMARY = 1, BTN_GHOST = 2, BTN_DANGER = 3 };
float        ui_button_width(const wchar_t *label, wchar_t icon);
void         ui_button(int id, D2D1_RECT_F r, const wchar_t *label, wchar_t icon, int style);
void         ui_chip(int id, D2D1_RECT_F r, const wchar_t *label, int active);
void         ui_toggle(int id, float x, float y, int index, int on);        /* index < 0: no animation */
void         ui_pill(D2D1_RECT_F r, const wchar_t *label, D2D1_COLOR_F bg, D2D1_COLOR_F fg);
void         ui_slider(int id, D2D1_RECT_F r, float v);                     /* v 0..1; drag via pages_drag */
void         ui_disc(int id, float cx, float cy, float radius, float hue, float sat);  /* tint colour wheel */
D2D1_COLOR_F ui_hsv(float h, float s, float v, float a);                    /* h in degrees */
void         ui_rgb_hsv(D2D1_COLOR_F c, float *hue, float *s, float *v);

/* ui_pages.c */
void pages_draw(void);
void pages_activate(int id, int dblclick);
void pages_context(int id, int sx, int sy);
int  pages_key(UINT vk, int ctrl, int shift);
void pages_rebuild_view(void);
void pages_scroll_into_view(int id);
void pages_drag(int id, float x, float y, int commit);      /* sliders + colour wheel tracking */
int  pages_is_drag(int kind);                               /* a control pages_drag tracks while pressed */
int  pages_card_drag(float x, float y);                     /* moves the pressed library card under (x, y) */
void pages_card_drop(void);                                 /* saves the order a card drag left */
void pages_preview_open(const wchar_t *file);               /* shows what a .spf/.spp holds, before adding it */
int  pages_preview_key(UINT vk);                            /* 1: the open preview took the key */
int  pages_preview_wheel(int delta);                        /* 1: the open preview scrolled */
int  pages_marquee_begin(float x, float y);                 /* Library: press on empty space (1: started) */
void pages_marquee_move(float x, float y);
void pages_marquee_end(void);                               /* no drag: clears the selection */
int  pages_marquee_active(void);
void pages_customise_reload(void);                         /* Customise values changed elsewhere */
void pages_search_open(void);                              /* focus + caret in the search box */
void pages_store_search_open(void);                        /* the same for the Store's search box */
void pages_store_timer(void);                              /* TM_STORE: typing paused, search the Store */
int  pages_text_char(wchar_t ch);                           /* 1 consumed: the Customise text field */
int  pages_text_key(UINT vk, int ctrl, int shift);
int  pages_escape(void);                   /* closes an open popup; 1 if there was one */
void pages_text_end(int commit);                            /* focus left the field (0: cancel) */
const wchar_t *pages_tooltip(int id);                       /* tooltip text for a hit id, or NULL */

/* glyphs (Segoe Fluent Icons / Segoe MDL2 Assets) */
#define GL_LIBRARY  0xE8F1
#define GL_DISPLAY  0xE7F4
#define GL_SETTINGS 0xE713
#define GL_ADD      0xE710
#define GL_FOLDER   0xE8B7
#define GL_LINK     0xE71B
#define GL_PLAY     0xE768
#define GL_PAUSE    0xE769
#define GL_VOLUME   0xE767
#define GL_MUTE     0xE74F
#define GL_REFRESH  0xE72C
#define GL_SEARCH   0xE721
#define GL_CLOSE    0xE711
#define GL_CHECK    0xE73E
#define GL_PHOTO    0xEB9F
#define GL_VIDEO    0xE714
#define GL_CODE     0xE943
#define GL_WARNING  0xE7BA
#define GL_INFO     0xE946
#define GL_ERROR    0xEA39
#define GL_OPEN     0xE8A7
#define GL_DOC      0xE8A5
#define GL_SPEED    0xEC4A
#define GL_COLOR    0xE2B1     /* palette glyph for the Customise page */
#define GL_STORE    0xE719
#define GL_DOWNLOAD 0xE896
#define GL_STAR     0xE734
#define GL_STAR_ON  0xE735     /* filled (Linux: the same outline, drawn in the accent colour) */
#define GL_SORT     0xE8CB
#define GL_DELETE   0xE74D
