#include "app.h"
#include "file_format.h"
#include "preview.h"
#include "../ui/ui.h"
#include "../tray/tray.h"
#include "../common/util.h"
#include "../common/log.h"
#include "../common/paths.h"
#include "../common/scrnsave.h"
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

AppState g_app;
static UINT g_msgTaskbarCreated;

enum { T_ENGINE_RESTART = 1 };

void app_notice(int kind, const wchar_t *fmt, ...)
{
    if (g_app.shellWnd) KillTimer(g_app.shellWnd, T_SHELL_NOTICE);
    g_app.noticeHover = 0;
    if (kind == NOTICE_NONE || !fmt) {
        g_app.notice[0] = 0;
        g_app.noticeKind = NOTICE_NONE;
    } else {
        va_list ap;
        va_start(ap, fmt);
        _vsnwprintf_s(g_app.notice, SP_COUNTOF(g_app.notice), _TRUNCATE, tr(fmt), ap);
        va_end(ap);
        g_app.noticeKind = kind;
        if (kind == NOTICE_INFO) {
            g_app.noticeAt = time_ms();
            g_app.noticeRemaining = 10000.0;
            if (g_app.shellWnd) SetTimer(g_app.shellWnd, T_SHELL_NOTICE, 10000, NULL);
        }
    }
    ui_on_status();
}

void app_notice_hover(int hot)
{
    if (g_app.noticeKind != NOTICE_INFO || g_app.noticeHover == hot) return;
    g_app.noticeHover = hot;
    if (hot) {
        g_app.noticeRemaining = SP_MAX(0.0, g_app.noticeRemaining - (time_ms() - g_app.noticeAt));
        if (g_app.shellWnd) KillTimer(g_app.shellWnd, T_SHELL_NOTICE);
    } else {
        g_app.noticeAt = time_ms();
        if (g_app.shellWnd) SetTimer(g_app.shellWnd, T_SHELL_NOTICE, (UINT)SP_MAX(1.0, g_app.noticeRemaining), NULL);
    }
}

void app_refresh_monitors(void)
{
    g_app.monCount = monitor_enumerate(g_app.mons, SP_MAX_MONITORS);
    for (int i = 0; i < g_app.monCount; i++)
        LOGD(L"display %d: %ls (%ls)", g_app.mons[i].index, g_app.mons[i].name, g_app.mons[i].id);
    if (config_adopt_monitors(&g_app.cfg, g_app.mons, g_app.monCount)) {
        LOGI(L"displays: each display's own wallpaper saved");
        if (g_app.shellWnd) app_save_config();          /* the engine reloads */
        else config_save(&g_app.cfg, paths_config());   /* startup: the engine isn't running yet */
    }
}

const IpcMonitorStatus *app_monitor_status(const wchar_t *monitorId)
{
    if (!g_app.haveStatus || !monitorId) return NULL;
    const IpcMonitorStatus *span = NULL;
    for (int i = 0; i < g_app.status.monitorCount && i < SP_MAX_MONITORS; i++) {
        if (str_ieq(g_app.status.monitors[i].monitorId, monitorId)) return &g_app.status.monitors[i];
        if (wcscmp(g_app.status.monitors[i].monitorId, SP_SPAN_ID) == 0) span = &g_app.status.monitors[i];
    }
    return span;                         /* span mode: one renderer for every display */
}

const wchar_t *app_engine_state_text(int *severity)
{
    int sev = 0;
    const wchar_t *t = L"Active";
    const IpcEngineStatus *st = &g_app.status;
    int anyWallpaper = 0, anyFailed = 0, anyRecovering = 0;
    if (g_app.haveStatus) {
        for (int i = 0; i < st->monitorCount; i++) {
            if (st->monitors[i].wallpaperId[0]) anyWallpaper = 1;
            if (st->monitors[i].failed) anyFailed = 1;
            if (st->monitors[i].state == RS_RECOVERING) anyRecovering = 1;
        }
    }
    if (g_app.engineGaveUp) { sev = 3; t = L"Renderer stopped"; }
    else if (g_app.restartPending || !g_app.engineProcess) { sev = 2; t = L"Restarting renderer"; }
    else if (!g_app.haveStatus) { sev = 2; t = L"Starting"; }
    else if (g_app.cfg.s.paused) { sev = 1; t = L"Paused"; }
    else if (anyFailed) { sev = 3; t = L"Renderer error"; }
    else if (anyRecovering) { sev = 2; t = L"Recovering"; }
    else if (!anyWallpaper) { sev = 1; t = L"No wallpaper"; }
    else if (st->flags & (ENGINE_FLAG_LOCKED | ENGINE_FLAG_SLEEPING | ENGINE_FLAG_DISPLAY_OFF)) { sev = 1; t = L"Suspended"; }
    else if (st->flags & ENGINE_FLAG_SCREENSAVER) { sev = 1; t = L"Paused for the screensaver"; }
    else if ((st->flags & ENGINE_FLAG_BATTERY) && g_app.cfg.s.pauseOnBattery) { sev = 1; t = L"Paused on battery"; }
    else if (st->flags & ENGINE_FLAG_APP_PAUSE) { sev = 1; t = L"Paused for an app"; }
    else if ((st->flags & ENGINE_FLAG_FULLSCREEN) && g_app.cfg.s.pauseOnFullscreen && st->activeRenderers == 0) { sev = 1; t = L"Paused for fullscreen app"; }
    else if (st->activeRenderers == 0) { sev = 0; t = L"Idle (desktop covered)"; }
    if (severity) *severity = sev;
    return t;
}

void app_save_config(void)
{
    config_adopt_monitors(&g_app.cfg, g_app.mons, g_app.monCount);   /* a removed wallpaper's displays get their next */
    if (!config_save(&g_app.cfg, paths_config()))
        app_notice(NOTICE_ERROR, L"Settings could not be saved. Check that %ls is writable.", paths_root());
    supervisor_send(CMD_RELOAD_CONFIG, 0);
    tray_update();
    ui_on_status();
}

/* Customise-panel changes live in <data>\props\<id>.json, not in config.ini — pushing
 * them does not reload the config, the renderers simply re-read their files. */
void app_apply_customise(void)
{
    supervisor_send(CMD_APPLY_CUSTOMISE, 0);
    ui_on_status();
}

const wchar_t *app_wallpaper_for(const wchar_t *monitorIdOrNull)
{
    if (monitorIdOrNull) return config_assignment(&g_app.cfg, monitorIdOrNull);
    if (g_app.cfg.defaultWallpaper[0]) return g_app.cfg.defaultWallpaper;
    return g_app.monCount ? config_assignment(&g_app.cfg, g_app.mons[0].id) : L"";
}

void app_apply_wallpaper(const wchar_t *wallpaperId, const wchar_t *monitorIdOrNull)
{
    WallpaperEntry *e = config_find(&g_app.cfg, wallpaperId);
    if (!e) return;
    e->lastUsed = time_unix_now();
    if (monitorIdOrNull && g_app.cfg.s.displayMode != DM_INDEPENDENT) {
        g_app.cfg.s.displayMode = DM_INDEPENDENT;   /* one display on its own: that's independent mode */
        LOGI(L"display mode: independent");
    }
    config_assign(&g_app.cfg, monitorIdOrNull, wallpaperId);
    LOGI(L"apply '%ls' (%ls) to %ls", e->name, wallpaper_type_name(e->type), monitorIdOrNull ? monitorIdOrNull : L"all displays");
    if (e->missing) app_notice(NOTICE_WARN, L"'%ls' could not be found at its original location.", e->name);
    app_save_config();
    depth_auto(wallpaperId);        /* "interactive images" setting: an image is cooled in the background */
}

void app_set_display_mode(int mode)
{
    if (mode < DM_INDEPENDENT || mode > DM_SPAN || (int)g_app.cfg.s.displayMode == mode) return;
    g_app.cfg.s.displayMode = (DisplayMode)mode;
    LOGI(L"display mode: %ls", mode == DM_SPAN ? L"span" : mode == DM_DUPLICATE ? L"duplicate" : L"independent");
    app_save_config();
}

void app_set_screensaver(const wchar_t *wallpaperId)
{
    str_copy(g_app.cfg.screensaver, SP_ID_LEN, wallpaperId && config_find(&g_app.cfg, wallpaperId) ? wallpaperId : L"");
    app_save_config();
    ScrState st;
    scr_query(&st);
    if (!(st.ours && st.active))
        app_notice(NOTICE_INFO, L"Saved. Turn on the screensaver in Settings to use it.");
}

void app_set_paused(BOOL paused)
{
    g_app.cfg.s.paused = paused ? 1 : 0;
    config_save(&g_app.cfg, paths_config());
    supervisor_send(CMD_SET_PAUSED, g_app.cfg.s.paused);
    tray_update();
    ui_on_status();
}

void app_set_audio(BOOL on)
{
    g_app.cfg.s.audio = on ? 1 : 0;
    config_save(&g_app.cfg, paths_config());
    supervisor_send(CMD_SET_AUDIO, g_app.cfg.s.audio);
    tray_update();
    ui_on_status();
}


void app_restart_renderer(void)
{
    app_notice(NOTICE_NONE, NULL);
    supervisor_restart();
}

/* Beta: the Bare window ships beside the app; Settings > Bare window (bare_ui) makes it the window (tray, plain
 * launch, `show`). It's its own single-instance process, so a second start only brings it forward. */
static void bare_ui_path(wchar_t *exe, size_t cap)
{
    path_join(exe, cap, paths_exe_dir(), L"screenplus-bare-ui.exe");
}

int app_has_bare_ui(void)
{
    wchar_t exe[SP_MAX_PATH];
    bare_ui_path(exe, SP_COUNTOF(exe));
    return file_exists(exe);
}

int app_open_bare_ui(void)
{
    wchar_t exe[SP_MAX_PATH], cmd[SP_MAX_PATH + 4];
    bare_ui_path(exe, SP_COUNTOF(exe));
    if (!file_exists(exe)) return 0;
    str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\"", exe);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, paths_exe_dir(), &si, &pi)) {
        LOGW(L"Bare UI didn't start (%lu); opening the classic window", GetLastError());
        return 0;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

void app_show_ui(void)
{
    if (!g_app.cfg.s.bareUi || !app_open_bare_ui()) ui_show();
}

void app_show_classic_ui(void)
{
    ui_show();
}

void app_exit(void)
{
    if (g_app.exiting) return;
    g_app.exiting = 1;
    LOGI(L"exit requested");
    url_import_shutdown();
    depth_shutdown();
    store_shutdown();
    update_shutdown();
    samples_shutdown();
    games_shutdown();
    pptx_shutdown();
    ui_destroy();
    supervisor_stop();
    tray_remove();
    DestroyWindow(g_app.shellWnd);
}

static void handle_shell_command(uint32_t cmd)
{
    switch (cmd) {
    case CMD_SHOW_UI:        app_show_ui(); break;
    case CMD_TOGGLE_PAUSE:   app_set_paused(!g_app.cfg.s.paused); break;
    case CMD_PAUSE:          app_set_paused(TRUE); break;
    case CMD_RESUME:         app_set_paused(FALSE); break;
    case CMD_NEXT_WALLPAPER: app_next_wallpaper(); break;
    case CMD_EXIT:           app_exit(); break;
    case CMD_SHOW_SETTINGS:  ui_show_screensaver(); break;
    default: break;
    }
}

static void shell_upkeep(void)
{
    ULONGLONG t0 = GetTickCount64();
    scr_sync_binary();
    url_import_sweep();               /* half-finished downloads */
    url_import_fetch_thumbs();        /* stream wallpapers without a preview image */
    if (g_app.libraryLoaded) library_purge();   /* removed entries' files that were in use; never against a damaged library */
    if (g_app.cfg.s.livelyImport)
        library_auto_import_lively(); /* non-interactive: finds newly installed Lively packages */
    library_check_missing();
    adult_cleanup();                  /* the adult model that downloaded by itself before 2.9.1 */
    depth_auto_all(FALSE);            /* "interactive images": pictures already on the desktop that aren't yet */
    depth_upscale_video_auto();       /* resume any selected video cache that was interrupted by shutdown */
    LOGI(L"library upkeep took %llu ms", GetTickCount64() - t0);
}

static LRESULT CALLBACK shell_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g_msgTaskbarCreated && msg) {
        tray_on_taskbar_created();
        return 0;
    }
    switch (msg) {
    case WM_COPYDATA: {
        const COPYDATASTRUCT *cds = (const COPYDATASTRUCT *)lp;
        if (cds->dwData == IPC_ENGINE_HELLO && cds->cbData == sizeof(IpcHello)) {
            supervisor_on_hello((const IpcHello *)cds->lpData);
            return TRUE;
        }
        if (cds->dwData == IPC_ENGINE_STATUS && cds->cbData == sizeof(IpcEngineStatus)) {
            memcpy(&g_app.status, cds->lpData, sizeof g_app.status);
            g_app.haveStatus = 1;
            if (!g_app.wallpaperMs && g_app.status.firstFrame && g_app.engineRestarts == 0 &&
                g_app.status.firstFrame > g_app.processStart)
                g_app.wallpaperMs = (double)(g_app.status.firstFrame - g_app.processStart) / 10000.0;
            PostMessageW(h, WM_SP_STATUS, 0, 0);
            return TRUE;
        }
        if (cds->dwData == IPC_CLI_REQUEST && cds->cbData && cds->lpData) {
            cli_server_handle((HWND)wp, cds->lpData, cds->cbData);
            return TRUE;
        }
        if (cds->dwData == IPC_SHELL_IMPORT && cds->cbData >= sizeof(wchar_t) &&
            cds->cbData <= SP_MAX_PATH * sizeof(wchar_t) && cds->lpData) {
            const wchar_t *path = (const wchar_t *)cds->lpData;
            if (path[cds->cbData / sizeof(wchar_t) - 1] == 0 &&
                (str_ieq(path_ext(path), L".spf") || str_ieq(path_ext(path), L".spp"))) {
                ui_preview_file(path);           /* what it holds first; its Add button imports */
                return TRUE;
            }
        }
        if (cds->dwData == IPC_SHELL_CMD && cds->cbData == sizeof(IpcCommand)) {
            PostMessageW(h, WM_SP_SHELLCMD, ((const IpcCommand *)cds->lpData)->cmd, 0);
            return TRUE;
        }
        return FALSE;
    }
    case WM_SP_SHELLCMD:
        handle_shell_command((uint32_t)wp);
        return 0;
    case WM_SP_ENGINE_RESYNC:
        supervisor_resync();
        return 0;
    case WM_SP_STATUS:
        tray_update();
        ui_on_status();
        return 0;
    case WM_SP_ENGINE_EXITED:
        supervisor_on_exit((DWORD)wp, (DWORD)lp);
        return 0;
    case WM_SP_URLIMPORT:
        url_import_on_event(wp, lp);
        store_on_import();       /* a queued Store download may start */
        return 0;
    case WM_SP_STORE:
        store_on_event(wp, lp);
        return 0;
    case WM_SP_DEPTH:
        depth_on_event(wp, lp);
        return 0;
    case WM_SP_UPDATE:
        update_on_event(wp, lp);
        return 0;
    case WM_SP_SAMPLES:
        samples_on_event(wp, lp);
        return 0;
    case WM_SP_GAMES:
        games_on_event(wp, lp);
        return 0;
    case WM_SP_PPTX:
        pptx_on_event(wp, lp);
        return 0;
    case WM_SP_FORMAT:
        sp_export_on_event(wp, lp);
        return 0;
    case WM_SP_TRAY:
        tray_on_message(wp, lp);
        return 0;
    case WM_COMMAND:
        tray_on_command(LOWORD(wp));
        return 0;
    case WM_TIMER:
        if (wp == T_ENGINE_RESTART) {
            KillTimer(h, T_ENGINE_RESTART);
            supervisor_on_timer();
        } else if (wp == T_SHELL_UPDATE) {
            update_on_timer();
        } else if (wp == T_SHELL_SAMPLES) {
            samples_on_timer();
        } else if (wp == T_SHELL_ROTATE) {
            rotate_on_timer();
        } else if (wp == T_SHELL_UPKEEP) {
            KillTimer(h, T_SHELL_UPKEEP);
            shell_upkeep();
        } else if (wp == T_SHELL_STARTUP) {
            KillTimer(h, T_SHELL_STARTUP);
            startup_sync();
            ui_on_status();
        } else if (wp == T_SHELL_NOTICE) {
            KillTimer(h, T_SHELL_NOTICE);
            if (g_app.noticeKind == NOTICE_INFO && !g_app.noticeHover) app_notice(NOTICE_NONE, NULL);
        }
        return 0;
    case WM_DISPLAYCHANGE:
        app_refresh_monitors();
        ui_on_status();
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) {
            LOGI(L"session ending");
            g_app.exiting = 1;
            supervisor_stop();
            tray_remove();
            log_shutdown();
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void first_run(void)
{
    /* Seed the library with the bundled samples so the app is useful immediately. */
    library_add_samples();
    config_save(&g_app.cfg, paths_config());
}

/* Setup records the installation type the user picked ("default" or "clean") in
 * HKCU\Software\ScreenPlus\SetupMode; it is applied once, on the next launch. */
static void apply_setup_choice(void)
{
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ScreenPlus", 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;
    wchar_t mode[16] = L"";
    DWORD type = 0, size = sizeof mode - sizeof mode[0];
    if (RegQueryValueExW(key, L"SetupMode", NULL, &type, (BYTE *)mode, &size) == ERROR_SUCCESS && type == REG_SZ) {
        if (str_ieq(mode, L"clean")) {
            /* Empty library, no automatic Lively import; the previous configuration is kept as a copy. */
            wchar_t copy[SP_MAX_PATH];
            path_dirname(copy, SP_COUNTOF(copy), paths_config());
            path_join(copy, SP_COUNTOF(copy), copy, L"config.before-clean-install.ini");
            if (file_exists(paths_config())) CopyFileW(paths_config(), copy, FALSE);
            g_app.cfg.count = 0;
            g_app.cfg.assignCount = 0;
            g_app.cfg.defaultWallpaper[0] = 0;
            g_app.cfg.s.livelyImport = 0;
        } else {
            library_add_samples();     /* also over an older install: the samples setup just downloaded */
            g_app.cfg.s.livelyImport = 1;
        }
        config_save(&g_app.cfg, paths_config());
        LOGI(L"applied the %ls installation chosen in setup", mode);
    }
    RegDeleteValueW(key, L"SetupMode");
    /* setup's optional "import from web links" component (yt-dlp): shows or hides the link button */
    DWORD on = 0;
    size = sizeof on;
    if (RegQueryValueExW(key, L"UrlImport", NULL, &type, (BYTE *)&on, &size) == ERROR_SUCCESS && type == REG_DWORD) {
        g_app.cfg.s.urlImport = on != 0;
        config_save(&g_app.cfg, paths_config());
        LOGI(L"setup: import from web links %ls", on ? L"on" : L"off");
    }
    RegDeleteValueW(key, L"UrlImport");
    RegCloseKey(key);
}

int app_main(HINSTANCE inst, int argc, wchar_t **argv)
{
    uint32_t forward = CMD_SHOW_UI;
    const wchar_t *importPath = NULL;
    int trayOnly = 0, signIn = 0;   /* --startup: the Run entry; "Start minimised to the tray" decides the window */
    for (int i = 1; i < argc; i++) {
        if (str_ieq(argv[i], L"--tray")) { trayOnly = 1; forward = CMD_NONE; }
        else if (str_ieq(argv[i], L"--startup")) { signIn = 1; forward = CMD_NONE; }
        else if (str_ieq(argv[i], L"--show")) forward = CMD_SHOW_UI;
        else if (str_ieq(argv[i], L"--pause")) forward = CMD_PAUSE;
        else if (str_ieq(argv[i], L"--resume")) forward = CMD_RESUME;
        else if (str_ieq(argv[i], L"--toggle-pause")) forward = CMD_TOGGLE_PAUSE;
        else if (str_ieq(argv[i], L"--next")) forward = CMD_NEXT_WALLPAPER;
        else if (str_ieq(argv[i], L"--exit")) forward = CMD_EXIT;
        else if (str_ieq(argv[i], L"--screensaver-settings")) forward = CMD_SHOW_SETTINGS;
        else if ((str_ieq(argv[i], L"--import") && i + 1 < argc) ||
                 str_ieq(path_ext(argv[i]), L".spf") || str_ieq(path_ext(argv[i]), L".spp")) {
            importPath = str_ieq(argv[i], L"--import") ? argv[++i] : argv[i];
            forward = CMD_SHOW_UI;
        }
    }

    /* Single instance: forward the request to the running shell instead of starting a second engine. */
    HANDLE mutex = CreateMutexW(NULL, TRUE, SP_INSTANCE_MUTEX);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = NULL;
        for (int i = 0; i < 30 && !(other = FindWindowW(SP_SHELL_CLASS, NULL)); i++) Sleep(100);
        if (other && forward != CMD_NONE) {
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            IpcCommand c = { forward, 0 };
            ipc_send(NULL, other, IPC_SHELL_CMD, &c, sizeof c, 3000);
            if (importPath) ipc_send(NULL, other, IPC_SHELL_IMPORT, importPath,
                                     (DWORD)((wcslen(importPath) + 1) * sizeof(wchar_t)), 30000);
        }
        CloseHandle(mutex);
        return 0;
    }
    if (forward == CMD_EXIT) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    g_app.inst = inst;
    g_app.processStart = process_creation_filetime(GetCurrentProcess());
    log_init(L"screenplus");
    diag_install_crash_handler(L"shell");
    LOGI(L"Screen+ %ls starting (pid %lu, Windows build %lu, data %ls)", SP_VERSION_W, GetCurrentProcessId(),
         windows_build_number(), paths_root());
    {   /* at sign-in, software that injects itself into every new process can hold this one back */
        double held = (double)(filetime_now() - g_app.processStart) / 10000.0;
        if (held > 1000.0)
            LOGW(L"startup: held %.0f ms before it ran (%.0f ms before main)%ls", held,
                 (double)(g_mainEntered - g_app.processStart) / 10000.0,
                 GetModuleHandleW(L"windhawk.dll") ? L"; Windhawk mods are loaded in this process" : L"");
    }
    HRESULT hrCo = OleInitialize(NULL);

    int existed = file_exists(paths_config());
    int loaded = config_load(&g_app.cfg, paths_config());
    if (!loaded && !existed) first_run();
    i18n_set(g_app.cfg.s.language);
    if (forward == CMD_PAUSE) g_app.cfg.s.paused = 1;
    if (forward == CMD_RESUME) g_app.cfg.s.paused = 0;
    apply_setup_choice();
    if (library_migrate_samples()) config_save(&g_app.cfg, paths_config());   /* sample pages -> their programs */
    preview_app_upkeep(g_app.cfg.items, g_app.cfg.count);                    /* stale app recordings go */
    app_refresh_monitors();

    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = shell_proc;
    wc.hInstance = inst;
    wc.lpszClassName = SP_SHELL_CLASS;
    RegisterClassExW(&wc);
    g_app.shellWnd = CreateWindowExW(WS_EX_TOOLWINDOW, SP_SHELL_CLASS, L"Screen+", WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!g_app.shellWnd) {
        LOGE(L"could not create the shell window (err %lu)", GetLastError());
        return 1;
    }
    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    ChangeWindowMessageFilterEx(g_app.shellWnd, g_msgTaskbarCreated, MSGFLT_ALLOW, NULL);

    depth_refresh_pages();            /* before the engine loads them: depth pages made by an older build get this build's fixes */
    supervisor_start();
    tray_init(g_app.shellWnd, inst);
    g_app.nativeInitMs = (double)(filetime_now() - g_app.processStart) / 10000.0;
    LOGI(L"native init complete: %.1f ms after process creation", g_app.nativeInitMs);
    g_app.libraryLoaded = loaded;
    /* Library upkeep waits: it touches every file in the library, and at sign-in the disk is busy enough that it
     * held the shell (and the engine's hello) for seconds. Nothing in it changes what the desktop shows first. */
    SetTimer(g_app.shellWnd, T_SHELL_UPKEEP, signIn ? 10000 : 1500, NULL);
    if (importPath) ui_preview_file(importPath);   /* opened from Explorer: show it, add on request */

    update_init();                  /* "Auto update": the first check a few minutes from now */
    samples_init();                 /* "Sample wallpaper updates", when on */
    rotate_init();                  /* slideshow and day/night schedule */
    SetTimer(g_app.shellWnd, T_SHELL_STARTUP, 3000, NULL);   /* "Start with Windows" in step, off the start path */
    if (forward == CMD_SHOW_SETTINGS) ui_show_screensaver();
    else if (!trayOnly && !(signIn && g_app.cfg.s.launchToTray)) app_show_ui();
    else if (forward == CMD_NEXT_WALLPAPER) app_next_wallpaper();

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (!ui_translate(&m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }

    if (!g_app.exiting) {
        g_app.exiting = 1;
        ui_destroy();
        supervisor_stop();
        tray_remove();
    }
    if (g_app.job) CloseHandle(g_app.job);   /* kills any leftover engine/WebView2 processes */
    config_free(&g_app.cfg);
    if (SUCCEEDED(hrCo)) OleUninitialize();
    LOGI(L"Screen+ exited");
    log_shutdown();
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return 0;
}
