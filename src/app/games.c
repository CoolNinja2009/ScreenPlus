/* The Library's Games playlist. Download games (the Games chip's empty state; CLI `games download [zip]`) fetches the
 * latest release's ScreenPlus-<version>-games.zip (size and SHA-256 as GitHub lists them; `games/` in the repo, packed
 * by CMakeLists.txt), unpacks it into <data>\games and imports every game folder (a LivelyInfo.json page) into the
 * collection "Games" with WPFLAG_GAME, which lets the engine pass Space, Enter and the arrow keys to it while the
 * desktop has the keyboard. Downloading again updates the games in place; the library entries stay. The work runs on
 * a worker thread that reports via WM_SP_GAMES; the import runs on the shell thread. */
#include "app.h"
#include "../ui/ui.h"
#include "../common/util.h"
#include "../common/log.h"
#include "../common/paths.h"
#include "../common/webfetch.h"
#include "../common/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZIP_MAX ((int64_t)256 << 20)

typedef struct GamesJob {
    HANDLE  cancel;                             /* manual-reset event */
    double  lastPost;
    int     ok;
    int     user;                               /* the window asked (a notice reports the result) */
    wchar_t local[SP_MAX_PATH];                 /* a zip on disk instead of the release's */
    wchar_t version[32];
    wchar_t error[SP_ERR_LEN];
} GamesJob;

static SRWLOCK    g_lock = SRWLOCK_INIT;
static GamesState g_state = { 0, -1 };
static GamesJob  *g_job;
static HANDLE     g_thread;

static void set_status(int busy, int percent, const wchar_t *text)
{
    AcquireSRWLockExclusive(&g_lock);
    g_state.busy = busy;
    g_state.percent = percent;
    str_copy(g_state.text, SP_COUNTOF(g_state.text), text);
    ReleaseSRWLockExclusive(&g_lock);
}

void games_dir(wchar_t *out, size_t cap) { path_join(out, cap, paths_root(), L"games"); }

/* ---------------------------------------------------------------- worker thread */

static int dl_progress(void *ctx, int64_t done, int64_t total)
{
    GamesJob *j = (GamesJob *)ctx;
    if (WaitForSingleObject(j->cancel, 0) == WAIT_OBJECT_0) return 0;
    double now = time_ms();
    if (now - j->lastPost < 250) return 1;
    j->lastPost = now;
    int pct = total > 0 ? (int)SP_MIN(100, done * 100 / total) : -1;
    wchar_t text[SP_COUNTOF(g_state.text)];
    str_printf(text, SP_COUNTOF(text), L"Downloading games… %d%%", SP_MAX(pct, 0));
    set_status(1, pct, text);
    PostMessageW(g_app.shellWnd, WM_SP_GAMES, 0, 0);
    return 1;
}

static BOOL fetch(GamesJob *j, wchar_t *dest, size_t cap)
{
    int v[3];
    JVal *root = release_latest(j->version, SP_COUNTOF(j->version), v, j->error, SP_COUNTOF(j->error));
    if (!root) return FALSE;
    wchar_t name[96], url[SP_MAX_PATH], dir[SP_MAX_PATH], why[SP_ERR_LEN] = L"";
    char sha[65], hex[65] = "";
    int64_t size;
    str_printf(name, SP_COUNTOF(name), L"ScreenPlus-%ls-games.zip", j->version);
    BOOL ok = release_asset(root, j->version, name, ZIP_MAX, url, SP_COUNTOF(url), &size, sha);
    json_free(root);
    if (!ok) {
        str_printf(j->error, SP_COUNTOF(j->error), L"Screen+ %ls has no games to download yet", j->version);
        return FALSE;
    }
    path_join(dir, SP_COUNTOF(dir), paths_root(), L"updates");
    dir_create_recursive(dir);
    path_join(dest, cap, dir, name);
    HttpGet *g = http_open(url, 0, why, SP_COUNTOF(why));
    ok = g && http_status(g) == 200;
    if (g && !ok) str_printf(why, SP_COUNTOF(why), L"the server answered HTTP %d", http_status(g));
    if (ok) ok = http_save(g, dest, size, dl_progress, j, hex, why, SP_COUNTOF(why));
    http_close(g);
    if (ok && strcmp(hex, sha) != 0) {
        str_copy(why, SP_COUNTOF(why), L"the file did not match the SHA-256 checksum the release lists for it");
        ok = FALSE;
    }
    if (!ok) {
        DeleteFileW(dest);
        str_printf(j->error, SP_COUNTOF(j->error), L"Could not download the games: %ls", why);
    }
    return ok;
}

static BOOL unpack(GamesJob *j, const wchar_t *zip)
{
    wchar_t dir[SP_MAX_PATH], tar[SP_MAX_PATH];
    games_dir(dir, SP_COUNTOF(dir));
    dir_create_recursive(dir);
    GetSystemDirectoryW(tar, SP_COUNTOF(tar));
    path_join(tar, SP_COUNTOF(tar), tar, L"tar.exe");
    wchar_t cmd[SP_MAX_PATH * 3 + 32];
    str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\" -xf \"%ls\" -C \"%ls\"", tar, zip, dir);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    if (CreateProcessW(tar, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, dir, &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 300000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (code != 0) str_copy(j->error, SP_COUNTOF(j->error), L"The games could not be unpacked (a file may be in use; try again)");
    return code == 0;
}

static DWORD WINAPI worker(LPVOID p)
{
    GamesJob *j = (GamesJob *)p;
    wchar_t zip[SP_MAX_PATH];
    if (j->local[0]) {
        j->ok = file_exists(j->local) ? unpack(j, j->local) : 0;
        if (!j->ok && !j->error[0]) str_printf(j->error, SP_COUNTOF(j->error), L"%ls does not exist", j->local);
    } else {
        j->ok = fetch(j, zip, SP_COUNTOF(zip)) && unpack(j, zip);
        DeleteFileW(zip);
    }
    PostMessageW(g_app.shellWnd, WM_SP_GAMES, 1, (LPARAM)j);
    return 0;
}

/* ---------------------------------------------------------------- shell thread */

BOOL games_download(const wchar_t *zip, BOOL user)
{
    if (g_job) return FALSE;
    GamesJob *j = (GamesJob *)calloc(1, sizeof *j);
    if (!j) return FALSE;
    j->user = user;
    if (zip && zip[0]) str_copy(j->local, SP_COUNTOF(j->local), zip);
    j->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    set_status(1, -1, L"Downloading games…");
    g_job = j;
    g_thread = j->cancel ? CreateThread(NULL, 0, worker, j, 0, NULL) : NULL;
    if (!g_thread) {
        g_job = NULL;
        if (j->cancel) CloseHandle(j->cancel);
        free(j);
        set_status(0, -1, L"");
        return FALSE;
    }
    ui_on_status();
    return TRUE;
}

void games_get(GamesState *out)
{
    AcquireSRWLockShared(&g_lock);
    *out = g_state;
    ReleaseSRWLockShared(&g_lock);
}

int games_count(void)
{
    int n = 0;
    for (int i = 0; i < g_app.cfg.count; i++)
        if (g_app.cfg.items[i].flags & WPFLAG_GAME) n++;
    return n;
}

/* Every game folder in <data>\games into the library (already there: skipped), then every entry under it marked. */
static int import_games(void)
{
    wchar_t dir[SP_MAX_PATH], prefix[SP_MAX_PATH];
    games_dir(dir, SP_COUNTOF(dir));
    const wchar_t *paths[1] = { dir };
    int before = games_count();
    library_import(paths, 1, FALSE);
    str_printf(prefix, SP_COUNTOF(prefix), L"%ls" SP_SEP_W, dir);
    BOOL changed = FALSE;
    for (int i = 0; i < g_app.cfg.count; i++) {
        WallpaperEntry *e = &g_app.cfg.items[i];
        if (!str_istarts(e->path, prefix)) continue;
        if (!(e->flags & WPFLAG_GAME)) { e->flags |= WPFLAG_GAME; changed = TRUE; }
        if (config_tag_set(e, GAMES_COLLECTION, TRUE)) changed = TRUE;
    }
    if (changed) {
        app_save_config();
        ui_on_config_changed();
    }
    return games_count() - before;
}

void games_on_event(WPARAM wp, LPARAM lp)
{
    GamesJob *j = (GamesJob *)lp;
    if (!wp || !j || j != g_job) {
        ui_on_status();
        return;
    }
    WaitForSingleObject(g_thread, INFINITE);
    CloseHandle(g_thread);
    g_thread = NULL;
    g_job = NULL;
    if (!j->ok) {
        LOGW(L"games: %ls", j->error);
        set_status(0, -1, j->error);
        if (j->user) app_notice(NOTICE_ERROR, L"%ls", j->error);
    } else {
        int added = import_games();
        LOGI(L"games: unpacked%ls%ls, %d new", j->version[0] ? L" from Screen+ " : L"", j->version, added);
        set_status(0, -1, L"");
        if (j->user) app_notice(NOTICE_INFO, added ? L"Added %d games." : L"Your games are up to date.", added);
    }
    CloseHandle(j->cancel);
    free(j);
    ui_on_status();
}

void games_shutdown(void)
{
    if (!g_job) return;
    SetEvent(g_job->cancel);
    if (g_thread && WaitForSingleObject(g_thread, 5000) == WAIT_OBJECT_0) {
        CloseHandle(g_thread);
        CloseHandle(g_job->cancel);
        free(g_job);
    }
    g_thread = NULL;
    g_job = NULL;
}
