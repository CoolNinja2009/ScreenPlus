/* Magnet links (the link button): torrents through rqbit (Apache-2.0), a pinned one-file BitTorrent client with an
 * HTTP API. A process that needs one (the engine to play, the shell to import) starts `rqbit server` on a free
 * loopback port and adds the magnet with only its largest video file wanted; the file is then read like any web
 * video, in byte ranges from http://127.0.0.1:<port>/torrents/<hash>/stream/<file> (rqbit fetches the pieces a range
 * needs first). BitTorrent can only hand out pieces it has stored, so they sit in <cache>\torrents\<role> while the
 * wallpaper plays, and go when it stops (torrent_close), when the process exits (job object), or at the next start.
 * Nothing is announced beyond what the client needs: no UPnP, no persistence, DHT state kept in memory.
 * Shared by the shell and the engine (no logging here: the CLI links webfetch.c too, and errors come back as text). */
#include "torrent.h"
#include "paths.h"
#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winhttp.h>
#else
#include "../linux/desktop.h"
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifdef _WIN32
const UrlTool k_rqbit = { L"rqbit.exe", L"rqbit 9.1.0", L"https://github.com/ikatson/rqbit/releases/download/v9.1.0/rqbit.exe",
                          "9fb0c0dbe63ea7ca04611039e0244e570d115e79d3a0d4ac2bba22b9d80f3cbc", 12760064 };
#elif defined(__APPLE__)
const UrlTool k_rqbit = { L"rqbit", L"rqbit 9.1.0", L"https://github.com/ikatson/rqbit/releases/download/v9.1.0/rqbit-osx-universal",
                          "de978a3ddd9732181745a76d054faccd4df3e3caaae98e487292fea6637f1f73", 36351632 };
#else
const UrlTool k_rqbit = { L"rqbit", L"rqbit 9.1.0", L"https://github.com/ikatson/rqbit/releases/download/v9.1.0/rqbit-linux-amd64",
                          "921061a82ee6a6b26754c6367886b5b6b4ce5916d3edd5db79c6cd5f2c23499f", 28630928 };
#endif

#define TR_MAX 8                    /* torrents one process plays at once (one per display at most) */

static struct {
    SRWLOCK lock;
    int     port;                   /* 0: no server */
#ifdef _WIN32
    HANDLE  proc, job;
#else
    pid_t   pid;
#endif
    wchar_t role[16];
    struct { wchar_t magnet[SP_MAX_PATH]; char hash[41]; int refs; } t[TR_MAX];
} T = { SRWLOCK_INIT };

BOOL torrent_is_magnet(const wchar_t *link) { return link && str_istarts(link, L"magnet:?"); }

static void tools_file(wchar_t *out, size_t cap)
{
    wchar_t dir[SP_MAX_PATH];
    path_join(dir, SP_COUNTOF(dir), paths_root(), L"tools");
    path_join(out, cap, dir, k_rqbit.file);
}

BOOL torrent_tool(wchar_t *out, size_t cap)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    char hex[65];
    tools_file(out, cap);
    return GetFileAttributesExW(out, GetFileExInfoStandard, &a) &&
           (int64_t)(((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow) == k_rqbit.size &&
           file_sha256(out, hex) && strcmp(hex, k_rqbit.sha256) == 0;
}

/* The pieces folder and all in it. */
static void delete_tree(const wchar_t *dir)
{
    wchar_t pat[SP_MAX_PATH], p[SP_MAX_PATH];
    WIN32_FIND_DATAW fd;
    path_join(pat, SP_COUNTOF(pat), dir, L"*");
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            path_join(p, SP_COUNTOF(p), dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) delete_tree(p);
            else DeleteFileW(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

BOOL torrent_tool_install(FetchProgress cb, void *ctx, wchar_t *err, size_t errCap)
{
    wchar_t exe[SP_MAX_PATH], dir[SP_MAX_PATH];
    if (torrent_tool(exe, SP_COUNTOF(exe))) return TRUE;
    path_dirname(dir, SP_COUNTOF(dir), exe);
    if (!dir_create_recursive(dir)) {
        str_copy(err, errCap, L"Could not create the tools folder.");
        return FALSE;
    }
#ifdef _WIN32
    if (!fetch_pinned(&k_rqbit, exe, cb, ctx, err, errCap)) return FALSE;
#else
    wchar_t part[SP_MAX_PATH], url[SP_MAX_PATH];
    char hex[65] = "";
    BOOL ok = FALSE;
    str_printf(part, SP_COUNTOF(part), L"%ls.download", exe);
    for (int n = 0; !ok && pinned_url(k_rqbit.url, k_rqbit.sha256, n, url, SP_COUNTOF(url)); n++) {
        HttpGet *g = http_open(url, 0, err, errCap);
        ok = g && http_status(g) == 200 && http_save(g, part, k_rqbit.size, cb, ctx, hex, err, errCap) && !strcmp(hex, k_rqbit.sha256);
        http_close(g);
    }
    if (!ok || !MoveFileExW(part, exe, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(part);
        if (ok || !err[0]) str_copy(err, errCap, L"rqbit could not be downloaded.");
        return FALSE;
    }
    char *p = sp_path_utf8(exe);
    if (p) chmod(p, 0755);
    free(p);
#endif
    return TRUE;
}

/* ---------------------------------------------------------------- the local API */

/* method path [body]: the reply body (malloc'd, NUL-terminated) and *status; NULL when the server can't be reached. */
static char *api(const char *method, const char *path, const char *body, int *status, DWORD timeoutMs)
{
    *status = 0;
#ifdef _WIN32
    wchar_t wpath[1200];
    str_printf(wpath, SP_COUNTOF(wpath), L"%hs", path);
    char *out = NULL;
    HINTERNET s = WinHttpOpen(L"ScreenPlus", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, L"127.0.0.1", (INTERNET_PORT)T.port, 0) : NULL;
    wchar_t wm[8];
    str_printf(wm, SP_COUNTOF(wm), L"%hs", method);
    HINTERNET r = c ? WinHttpOpenRequest(c, wm, wpath, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0) : NULL;
    if (r) WinHttpSetTimeouts(r, 2000, 2000, 10000, (int)timeoutMs);
    DWORD n = body ? (DWORD)strlen(body) : 0;
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, (LPVOID)body, n, n, 0) && WinHttpReceiveResponse(r, NULL)) {
        DWORD st = 0, sz = sizeof st;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &sz,
                            WINHTTP_NO_HEADER_INDEX);
        *status = (int)st;
        size_t len = 0, cap = 64 << 10;
        out = (char *)malloc(cap + 1);
        DWORD got = 0;
        while (out && WinHttpReadData(r, out + len, (DWORD)(cap - len), &got) && got) {
            len += got;
            if (len == cap) {
                char *more = cap < (8u << 20) ? (char *)realloc(out, cap * 2 + 1) : NULL;
                if (!more) break;
                out = more;
                cap *= 2;
            }
        }
        if (out) out[len] = 0;
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return out;
#else
    char url[1300], tmo[16], code[] = "\n%{http_code}";
    snprintf(url, sizeof url, "http://127.0.0.1:%d%s", T.port, path);
    snprintf(tmo, sizeof tmo, "%u", (unsigned)(timeoutMs / 1000 + 1));
    const char *argv[] = { "curl", "-s", "-m", tmo, "-X", method, "-w", code, "--data-binary", body ? body : "", url, NULL };
    if (!body) argv[8] = NULL;
    size_t cap = 4 << 20, got = 0;
    char *out = (char *)malloc(cap);
    if (!out || sp_run_read(argv, out, cap - 1, &got) || !got) { free(out); return NULL; }
    out[got] = 0;
    char *nl = strrchr(out, '\n');
    if (nl) { *status = atoi(nl + 1); *nl = 0; }
    return out;
#endif
}

/* A port in the dynamic range nothing registered uses; a taken one makes rqbit exit and the next is tried. */
static int pick_port(void)
{
    static uint32_t x;
    if (!x) x = (uint32_t)time_ms() * 2654435761u ^ (uint32_t)(uintptr_t)&x;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return 49200 + (int)(x % 15000);
}

static void store_dir(wchar_t *out, size_t cap)
{
    wchar_t dir[SP_MAX_PATH];
    path_join(dir, SP_COUNTOF(dir), paths_cache(), L"torrents");
    path_join(out, cap, dir, T.role[0] ? T.role : L"app");
}

static void stop_and_clean_locked(void);

static void server_stop_locked(void)
{
#ifdef _WIN32
    if (T.job) CloseHandle(T.job);                 /* KILL_ON_JOB_CLOSE ends rqbit */
    if (T.proc) {
        WaitForSingleObject(T.proc, 3000);
        CloseHandle(T.proc);
    }
    T.job = T.proc = NULL;
#else
    if (T.pid > 0) {
        int st;
        kill(T.pid, SIGTERM);
        for (int i = 0; i < 30 && waitpid(T.pid, &st, WNOHANG) == 0; i++) Sleep(100);
        if (waitpid(T.pid, &st, WNOHANG) == 0) { kill(T.pid, SIGKILL); waitpid(T.pid, &st, 0); }
    }
    T.pid = 0;
#endif
    T.port = 0;
}

static BOOL server_alive_locked(void)
{
#ifdef _WIN32
    return T.port && T.proc && WaitForSingleObject(T.proc, 0) == WAIT_TIMEOUT;
#else
    int st;
    return T.port && T.pid > 0 && waitpid(T.pid, &st, WNOHANG) == 0;
#endif
}

static BOOL server_start_locked(wchar_t *err, size_t errCap)
{
    wchar_t exe[SP_MAX_PATH], dir[SP_MAX_PATH];
    if (server_alive_locked()) return TRUE;
    if (T.port) server_stop_locked();
    if (!torrent_tool(exe, SP_COUNTOF(exe)) && !torrent_tool_install(NULL, NULL, err, errCap)) return FALSE;   /* fetched once */
    store_dir(dir, SP_COUNTOF(dir));
    delete_tree(dir);                              /* left by a crash */
    dir_create_recursive(dir);
    for (int attempt = 0; attempt < 4; attempt++) {
    int port = pick_port();
#ifdef _WIN32
    wchar_t cmd[3 * SP_MAX_PATH];
    str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\" --http-api-listen-addr 127.0.0.1:%d --disable-upnp-port-forward --disable-dht-persistence "
               L"--disable-lsd --listen-port 0 server start --disable-persistence \"%ls\"", exe, port, dir);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    ZeroMemory(&li, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS, NULL, dir, &si, &pi)) {
        str_printf(err, errCap, L"The torrent client could not start (error %lu).", GetLastError());
        if (job) CloseHandle(job);
        return FALSE;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    T.proc = pi.hProcess;
    T.job = job;
#else
    char *e = sp_path_utf8(exe), *d = sp_path_utf8(dir), listen[32];
    snprintf(listen, sizeof listen, "127.0.0.1:%d", port);
    pid_t pid = e && d ? fork() : -1;
    if (pid == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        execl(e, e, "--http-api-listen-addr", listen, "--disable-upnp-port-forward", "--disable-dht-persistence", "--disable-lsd",
              "--listen-port", "0", "server", "start", "--disable-persistence", d, (char *)NULL);
        _exit(127);
    }
    free(e);
    free(d);
    if (pid < 0) {
        str_copy(err, errCap, L"The torrent client could not start.");
        return FALSE;
    }
    T.pid = pid;
#endif
    T.port = port;
    for (int i = 0; i < 100; i++) {                /* up within a second or two */
        int st = 0;
        char *r = api("GET", "/", NULL, &st, 1000);
        free(r);
        if (st == 200) return TRUE;
        if (!server_alive_locked()) break;         /* the port was taken: another one */
        Sleep(100);
    }
    server_stop_locked();
    }
    str_copy(err, errCap, L"The torrent client didn't answer.");
    return FALSE;
}

/* ---------------------------------------------------------------- torrents */

static BOOL is_video_name(const char *name)
{
    static const char *const ext[] = { ".mp4", ".mkv", ".webm", ".mov", ".m4v", ".avi", ".wmv", ".ts", ".m2ts", ".flv", ".mpg", ".mpeg" };
    const char *dot = strrchr(name, '.');
    for (size_t i = 0; dot && i < SP_COUNTOF(ext); i++)
        if (!_stricmp(dot, ext[i])) return TRUE;
    return FALSE;
}

/* The torrent's details (list_only): name, hash and its largest video file. */
static BOOL inspect_locked(const char *magnet, TorrentInfo *out, wchar_t *err, size_t errCap)
{
    int st = 0;
    char *r = api("POST", "/torrents?list_only=true", magnet, &st, 120000);
    JVal *v = r && st == 200 ? json_parse(r, strlen(r)) : NULL;
    const JVal *d = json_get(v, "details"), *files = json_get(d, "files");
    BOOL ok = FALSE;
    memset(out, 0, sizeof *out);
    out->file = -1;
    if (!v) {
        if (!r) str_copy(err, errCap, L"The torrent client stopped.");
        else if (st) str_printf(err, errCap, L"No peers sent the torrent's details in time (%hs).", st == 200 ? "unreadable" : r[0] ? r : "no reason");
        goto done;
    }
    str_copy(out->hash, SP_COUNTOF(out->hash), L"");
    json_str_w(json_get(d, "info_hash"), out->hash, SP_COUNTOF(out->hash));
    json_str_w(json_get(d, "name"), out->name, SP_COUNTOF(out->name));
    for (int i = 0; files && files->t == J_ARR && i < files->n; i++) {
        const JVal *f = &files->kids[i];
        const char *name = json_str(json_get(f, "name"), "");
        double len = json_num(json_get(f, "length"), 0);
        if (is_video_name(name) && len > (double)out->size) {
            out->file = i;
            out->size = (int64_t)len;
            json_str_w(json_get(f, "name"), out->fileName, SP_COUNTOF(out->fileName));
        }
    }
    ok = out->hash[0] && out->file >= 0;
    if (out->hash[0] && out->file < 0) str_copy(err, errCap, L"This torrent has no video file.");
done:
    json_free(v);
    free(r);
    return ok;
}

static char *magnet_utf8(const wchar_t *magnet)
{
    return torrent_is_magnet(magnet) ? utf8_from_wide(magnet, NULL) : NULL;
}

void torrent_set_role(const wchar_t *role) { str_copy(T.role, SP_COUNTOF(T.role), role); }

BOOL torrent_inspect(const wchar_t *magnet, TorrentInfo *out, wchar_t *err, size_t errCap)
{
    char *m = magnet_utf8(magnet);
    if (!m) {
        str_copy(err, errCap, L"That isn't a magnet link.");
        return FALSE;
    }
    AcquireSRWLockExclusive(&T.lock);
    BOOL ok = server_start_locked(err, errCap) && inspect_locked(m, out, err, errCap);
    ReleaseSRWLockExclusive(&T.lock);
    free(m);
    return ok;
}

BOOL torrent_open(const wchar_t *magnet, wchar_t *url, size_t cap, TorrentInfo *info, wchar_t *err, size_t errCap)
{
    TorrentInfo ti;
    char *m = magnet_utf8(magnet), path[96], hash[41];
    BOOL ok = FALSE;
    if (!m) {
        str_copy(err, errCap, L"That isn't a magnet link.");
        return FALSE;
    }
    AcquireSRWLockExclusive(&T.lock);
    if (!server_start_locked(err, errCap) || !inspect_locked(m, &ti, err, errCap)) goto done;
    for (int i = 0; i < 41; i++) hash[i] = (char)ti.hash[i];     /* hex: ASCII */
    hash[40] = 0;
    int slot = -1;
    for (int i = 0; i < TR_MAX; i++)
        if (T.t[i].refs && !strcmp(T.t[i].hash, hash)) slot = i;
    if (slot < 0) {
        int st = 0;
        snprintf(path, sizeof path, "/torrents?overwrite=true&only_files=%d", ti.file);
        char *r = api("POST", path, m, &st, 120000);
        free(r);
        if (st != 200) {
            str_printf(err, errCap, L"The torrent client refused the torrent (HTTP %d).", st);
            goto done;
        }
        for (int i = 0; i < TR_MAX && slot < 0; i++)
            if (!T.t[i].refs) slot = i;
        if (slot < 0) {
            str_copy(err, errCap, L"Too many torrents are playing.");
            goto done;
        }
        str_copy(T.t[slot].magnet, SP_COUNTOF(T.t[slot].magnet), magnet);
        strcpy_s(T.t[slot].hash, sizeof T.t[slot].hash, hash);
    }
    T.t[slot].refs++;
    str_printf(url, cap, L"http://127.0.0.1:%d/torrents/%hs/stream/%d", T.port, hash, ti.file);
    if (info) *info = ti;
    ok = TRUE;
done:
    ReleaseSRWLockExclusive(&T.lock);
    free(m);
    return ok;
}

void torrent_close(const wchar_t *magnet)
{
    char path[96];
    int busy = 0;
    AcquireSRWLockExclusive(&T.lock);
    for (int i = 0; i < TR_MAX; i++) {
        if (T.t[i].refs && str_ieq(T.t[i].magnet, magnet) && --T.t[i].refs == 0 && server_alive_locked()) {
            int st = 0;
            snprintf(path, sizeof path, "/torrents/%s/delete", T.t[i].hash);     /* forgets it and deletes its pieces */
            free(api("POST", path, NULL, &st, 10000));
        }
        busy |= T.t[i].refs > 0;
    }
    if (!busy && T.port) stop_and_clean_locked();
    ReleaseSRWLockExclusive(&T.lock);
}

static void stop_and_clean_locked(void)
{
    wchar_t dir[SP_MAX_PATH];
    if (T.port) server_stop_locked();
    store_dir(dir, SP_COUNTOF(dir));
    delete_tree(dir);                              /* what the pieces filled */
}

void torrent_shutdown(void)
{
    AcquireSRWLockExclusive(&T.lock);
    memset(T.t, 0, sizeof T.t);
    stop_and_clean_locked();
    ReleaseSRWLockExclusive(&T.lock);
}
