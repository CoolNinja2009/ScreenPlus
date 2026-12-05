/* Store adult filter (setting adult_filter, on by default). The pictures are judged once, centrally: a scheduled GitHub
 * workflow (.github/workflows/adult-crawl.yml, scripts/adult-crawl.sh) walks the Store with `screenplus --store-crawl`, scores every preview with Freepik's
 * EVA-02 model and publishes the verdicts, keyed by card (store.c's item key), as adult.bin on the adult-list pre-release. The app downloads that list
 * (LIST_URL, again when it is LIST_AGE_MS old and the Store asks) and looks each card up. It fails closed: a card the
 * list doesn't know stays hidden (ADULT_UNLISTED), unless the user downloaded the model (Settings' model manager, CLI
 * `store adult model download`), which then judges it on this PC (depth_infer.c's adult_infer_main, the
 * `--adult-filter` child). Titles that say it hide a card as well (adult_title). Nothing downloads the model by itself.
 *   - List: "SPAL", u32 version 1, u32 count, then count x { u32 key, u8 verdict, u8 score * 255, u16 0 } sorted by
 *     key, little-endian. <cache>\store\adult.bin.
 *   - Local model: one child at a time, started when a preview needs judging and ended ADULT_IDLE_MS after the last one (stdin is
 *     closed: the child exits and its ~700 MB go back), so nothing runs while the Store isn't in use.
 *   - Verdicts are kept per preview file in <cache>\store\adult-eva.txt ("<fnv32 of the path> <verdict>"); previews are
 *     named after their address, so a revisit is instant. The file is dropped when it grows past ADULT_KEEP lines.
 * The UI thread calls adult_check; the worker posts WM_SP_STORE (wParam 1) with an AdultVerdict. */
#include "app.h"
#include "../ui/ui.h"
#include "../common/util.h"
#include "../common/log.h"
#include "../common/paths.h"
#include "../common/webfetch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>
#ifndef _WIN32
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define ADULT_IDLE_MS  60000
#define ADULT_KEEP     20000
#define ADULT_QUEUE    512
#define LIST_URL       L"https://github.com/CoolNinja2009/ScreenPlus/releases/download/adult-list/adult.bin"
#define LIST_AGE_MS    (3ull * 3600 * 1000)
#define LIST_MAX       (64 << 20)
#define OLD_MODEL_SIZE 88500985            /* the ViT that downloaded by itself until 2.9.1: nobody chose it */

typedef struct Req { uint32_t key, file; wchar_t path[SP_MAX_PATH]; } Req;
typedef struct Known { uint32_t file; int verdict; } Known;
typedef struct ListEntry { uint32_t key; uint8_t verdict, score; uint16_t pad; } ListEntry;

static struct {
    SRWLOCK            lock;
    CONDITION_VARIABLE wake;
    Req                q[ADULT_QUEUE];
    int                qHead, qCount;
    HANDLE             thread;
    int                running, quit, broken;
    wchar_t            status[300];
    Known             *known;
    int                knownCount, knownCap, loaded;
    ListEntry         *list;                /* UI thread only */
    int                listCount, listLoaded, listFetching, listFailed;
    uint64_t           listTried;           /* filetime of the last fetch */
    HANDLE             listThread;
    Req               *wait;                /* cards asked about before the first list arrived */
    int                waitCount;
} A = { SRWLOCK_INIT, CONDITION_VARIABLE_INIT };

static void verdicts_path(wchar_t *out, size_t cap)
{
    wchar_t dir[SP_MAX_PATH];
    path_join(dir, SP_COUNTOF(dir), paths_cache(), L"store");
    dir_create_recursive(dir);
    path_join(out, cap, dir, L"adult-eva.txt");          /* adult.txt: the earlier model's verdicts */
}

static int known_find_locked(uint32_t file)
{
    for (int i = A.knownCount - 1; i >= 0; i--)
        if (A.known[i].file == file) return A.known[i].verdict;
    return ADULT_UNKNOWN;
}

static void known_add_locked(uint32_t file, int verdict)
{
    if (A.knownCount == A.knownCap) {
        int nc = A.knownCap ? A.knownCap * 2 : 1024;
        Known *n = (Known *)realloc(A.known, sizeof(Known) * (size_t)nc);
        if (!n) return;
        A.known = n;
        A.knownCap = nc;
    }
    A.known[A.knownCount].file = file;
    A.known[A.knownCount++].verdict = verdict;
}

static void known_load(void)
{
    if (A.loaded) return;
    A.loaded = 1;
    wchar_t p[SP_MAX_PATH];
    verdicts_path(p, SP_COUNTOF(p));
    FILE *f = _wfopen(p, L"r");
    if (!f) return;
    unsigned int file;
    int v, lines = 0;
    AcquireSRWLockExclusive(&A.lock);
    while (fscanf(f, "%x %d", &file, &v) == 2) {
        if (v == ADULT_CLEAN || v == ADULT_FLAGGED) known_add_locked(file, v);
        lines++;
    }
    ReleaseSRWLockExclusive(&A.lock);
    fclose(f);
    if (lines > ADULT_KEEP) {                       /* most of it is for previews long swept from the cache */
        DeleteFileW(p);
        AcquireSRWLockExclusive(&A.lock);
        A.knownCount = 0;
        ReleaseSRWLockExclusive(&A.lock);
    }
}

static void post(uint32_t key, int verdict)
{
    AdultVerdict *v = (AdultVerdict *)malloc(sizeof *v);
    if (!v) return;
    v->key = key;
    v->verdict = verdict;
    if (!PostMessageW(g_app.shellWnd, WM_SP_STORE, 1, (LPARAM)v)) free(v);
}

static void set_status(const wchar_t *text)
{
    AcquireSRWLockExclusive(&A.lock);
    str_copy(A.status, SP_COUNTOF(A.status), text);
    ReleaseSRWLockExclusive(&A.lock);
}

/* ---------------------------------------------------------------- the child */

typedef struct Child {
#ifdef _WIN32
    HANDLE proc, in, out;
#else
    pid_t pid;
    int in, out;
#endif
    char buf[256];
    int  len;
} Child;

static BOOL child_start(Child *c)
{
    memset(c, 0, sizeof *c);
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE inR = NULL, outW = NULL;
    wchar_t cmd[SP_MAX_PATH + 40];
    if (!CreatePipe(&inR, &c->in, &sa, 0) || !CreatePipe(&c->out, &outW, &sa, 0)) goto fail;
    SetHandleInformation(c->in, HANDLE_FLAG_INHERIT, 0);    /* the child gets only its own ends */
    SetHandleInformation(c->out, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inR;
    si.hStdOutput = outW;
    si.hStdError = outW;
    str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\" --adult-filter", paths_exe());
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi)) {
        LOGE(L"adult: could not start the classifier (error %lu)", GetLastError());
        goto fail;
    }
    CloseHandle(pi.hThread);
    CloseHandle(inR);
    CloseHandle(outW);
    c->proc = pi.hProcess;
    return TRUE;
fail:
    if (inR) CloseHandle(inR);
    if (outW) CloseHandle(outW);
    if (c->in) CloseHandle(c->in);
    if (c->out) CloseHandle(c->out);
    memset(c, 0, sizeof *c);
    return FALSE;
#else
    int in[2], out[2];
    char *exe = sp_path_utf8(paths_exe());
    if (!exe || pipe(in) || pipe(out)) { free(exe); return FALSE; }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[0]); close(in[1]); close(out[0]); close(out[1]);
        if (nice(5) == -1) { /* priority is a courtesy */ }
        execl(exe, exe, "--adult-filter", (char *)NULL);
        _exit(127);
    }
    free(exe);
    close(in[0]);
    close(out[1]);
    if (pid < 0) { close(in[1]); close(out[0]); return FALSE; }
    c->pid = pid;
    c->in = in[1];
    c->out = out[0];
    return TRUE;
#endif
}

static BOOL child_write(Child *c, const char *s, int n)
{
#ifdef _WIN32
    DWORD w = 0;
    return WriteFile(c->in, s, (DWORD)n, &w, NULL) && (int)w == n;
#else
    return write(c->in, s, (size_t)n) == n;
#endif
}

/* One line from the child (no line break); FALSE when it ended. */
static BOOL child_line(Child *c, char *out, int cap)
{
    for (;;) {
        char *nl = memchr(c->buf, '\n', (size_t)c->len);
        if (nl) {
            int n = (int)(nl - c->buf);
            int k = SP_MIN(n, cap - 1);
            memcpy(out, c->buf, (size_t)k);
            out[k] = 0;
            if (k && out[k - 1] == '\r') out[k - 1] = 0;
            c->len -= n + 1;
            memmove(c->buf, nl + 1, (size_t)c->len);
            return TRUE;
        }
        if (c->len == (int)sizeof c->buf) c->len = 0;
#ifdef _WIN32
        DWORD got = 0;
        if (!ReadFile(c->out, c->buf + c->len, (DWORD)(sizeof c->buf - c->len), &got, NULL) || !got) return FALSE;
#else
        ssize_t got = read(c->out, c->buf + c->len, sizeof c->buf - (size_t)c->len);
        if (got <= 0) return FALSE;
#endif
        c->len += (int)got;
    }
}

static void child_end(Child *c)
{
#ifdef _WIN32
    if (c->in) CloseHandle(c->in);                  /* EOF: it exits by itself */
    if (c->proc && WaitForSingleObject(c->proc, 5000) != WAIT_OBJECT_0) TerminateProcess(c->proc, 1);
    if (c->out) CloseHandle(c->out);
    if (c->proc) CloseHandle(c->proc);
#else
    if (c->in > 0) close(c->in);
    if (c->pid > 0) {
        int st;
        for (int i = 0; i < 50 && waitpid(c->pid, &st, WNOHANG) == 0; i++) Sleep(100);
        if (waitpid(c->pid, &st, WNOHANG) == 0) { kill(c->pid, SIGKILL); waitpid(c->pid, &st, 0); }
    }
    if (c->out > 0) close(c->out);
#endif
    memset(c, 0, sizeof *c);
}

/* ---------------------------------------------------------------- worker */

static DWORD WINAPI worker(LPVOID arg)
{
    Child c;
    char line[64];
    wchar_t vp[SP_MAX_PATH];
    (void)arg;
    verdicts_path(vp, SP_COUNTOF(vp));
    if (!child_start(&c) || !child_line(&c, line, sizeof line) || strcmp(line, "ready") != 0) {
        child_end(&c);
        AcquireSRWLockExclusive(&A.lock);
        A.broken = 1;
        A.running = 0;
        str_copy(A.status, SP_COUNTOF(A.status), L"The adult filter couldn't start, so previews stay hidden. See adult.log in the logs folder.");
        ReleaseSRWLockExclusive(&A.lock);
        PostMessageW(g_app.shellWnd, WM_SP_STORE, 2, 0);
        return 0;
    }
    LOGI(L"adult: classifier started");
    for (;;) {
        Req r;
        AcquireSRWLockExclusive(&A.lock);
        while (!A.quit && !A.qCount)
            if (!SleepConditionVariableSRW(&A.wake, &A.lock, ADULT_IDLE_MS, 0)) break;   /* idle: let it go */
        int have = !A.quit && A.qCount;
        if (have) {
            r = A.q[A.qHead];
            A.qHead = (A.qHead + 1) % ADULT_QUEUE;
            A.qCount--;
        } else {
            A.running = 0;                          /* the next adult_check starts another */
        }
        ReleaseSRWLockExclusive(&A.lock);
        if (!have) break;
        char *u8 = utf8_from_wide(r.path, NULL), out[64];
        int ok = u8 && child_write(&c, u8, (int)strlen(u8)) && child_write(&c, "\n", 1) && child_line(&c, out, sizeof out);
        free(u8);
        if (!ok) {                                  /* it died: this picture stays hidden, the next one starts it again */
            LOGW(L"adult: the classifier stopped");
            post(r.key, ADULT_FLAGGED);
            AcquireSRWLockExclusive(&A.lock);
            A.running = 0;
            ReleaseSRWLockExclusive(&A.lock);
            PostMessageW(g_app.shellWnd, WM_SP_STORE, 2, 0);   /* the rest: a new child (adult_resume) */
            break;
        }
        float s = (float)atof(out);
        int v = s >= 0.0f && s < ADULT_THRESHOLD ? ADULT_CLEAN : ADULT_FLAGGED;    /* unreadable: hidden */
        if (s >= 0.0f) {
            AcquireSRWLockExclusive(&A.lock);
            known_add_locked(r.file, v);
            ReleaseSRWLockExclusive(&A.lock);
            FILE *f = _wfopen(vp, L"a");
            if (f) {
                fprintf(f, "%08x %d\n", r.file, v);
                fclose(f);
            }
        }
        if (v == ADULT_FLAGGED) LOGD(L"adult: hid a Store card (%.2f)", s);
        post(r.key, v);
    }
    child_end(&c);
    LOGI(L"adult: classifier stopped");
    return 0;
}

/* ---------------------------------------------------------------- UI thread */

static void kick(void)
{
    AcquireSRWLockExclusive(&A.lock);
    int start = A.qCount && !A.running && !A.broken && !A.quit;
    if (start) A.running = 1;
    ReleaseSRWLockExclusive(&A.lock);
    if (!start) return;
    if (A.thread) CloseHandle(A.thread);             /* the last one is on its way out (it cleared running) */
    A.thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!A.thread) {
        AcquireSRWLockExclusive(&A.lock);
        A.running = 0;
        ReleaseSRWLockExclusive(&A.lock);
    }
}

/* ---------------------------------------------------------------- the list */

static void list_path(wchar_t *out, size_t cap, const wchar_t *name)
{
    wchar_t dir[SP_MAX_PATH];
    path_join(dir, SP_COUNTOF(dir), paths_cache(), L"store");
    dir_create_recursive(dir);
    path_join(out, cap, dir, name);
}

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* A list file's entries, or NULL when it isn't one (wrong header, size, or order). */
static ListEntry *list_read(const wchar_t *path, int *count)
{
    *count = 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    uint8_t h[12];
    ListEntry *e = NULL;
    if (fread(h, 1, 12, f) == 12 && !memcmp(h, "SPAL", 4) && le32(h + 4) == 1 && le32(h + 8) <= LIST_MAX / 8) {
        int n = (int)le32(h + 8);
        uint8_t *raw = (uint8_t *)malloc((size_t)n * 8 + 1);
        e = raw ? (ListEntry *)malloc(sizeof(ListEntry) * (size_t)(n ? n : 1)) : NULL;
        int ok = e && fread(raw, 8, (size_t)n, f) == (size_t)n && fgetc(f) == EOF;
        for (int i = 0; ok && i < n; i++) {
            e[i].key = le32(raw + i * 8);
            e[i].verdict = raw[i * 8 + 4];
            e[i].score = raw[i * 8 + 5];
            e[i].pad = 0;
            ok = (e[i].verdict == ADULT_CLEAN || e[i].verdict == ADULT_FLAGGED) && (!i || e[i].key > e[i - 1].key);
        }
        free(raw);
        if (ok) *count = n;
        else { free(e); e = NULL; }
    }
    fclose(f);
    return e;
}

static int list_find(uint32_t key)
{
    int lo = 0, hi = A.listCount - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (A.list[mid].key == key) return A.list[mid].verdict;
        if (A.list[mid].key < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return ADULT_UNKNOWN;
}

static void list_load(void)
{
    if (A.listLoaded) return;
    A.listLoaded = 1;
    wchar_t p[SP_MAX_PATH];
    list_path(p, SP_COUNTOF(p), L"adult.bin");
    int n;
    ListEntry *e = list_read(p, &n);
    if (!e) return;
    free(A.list);
    A.list = e;
    A.listCount = n;
    LOGI(L"adult: list of %d pictures", n);
}

static uint64_t list_age_ms(void)
{
    wchar_t p[SP_MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    list_path(p, SP_COUNTOF(p), L"adult.bin");
    if (!GetFileAttributesExW(p, GetFileExInfoStandard, &fa)) return UINT64_MAX;
    uint64_t t = ((uint64_t)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime, now = filetime_now();
    return now > t ? (now - t) / 10000 : 0;
}

static DWORD WINAPI list_worker(LPVOID arg)
{
    wchar_t tmp[SP_MAX_PATH], dst[SP_MAX_PATH], err[200] = L"";
    (void)arg;
    list_path(tmp, SP_COUNTOF(tmp), L"adult.bin.part");
    list_path(dst, SP_COUNTOF(dst), L"adult.bin");
    HttpGet *g = http_open(LIST_URL, 0, err, SP_COUNTOF(err));
    int ok = 0;
    if (g && http_status(g) == 200) {
        int n;
        ListEntry *e = http_save(g, tmp, LIST_MAX, NULL, NULL, NULL, err, SP_COUNTOF(err)) ? list_read(tmp, &n) : NULL;
        ok = e && MoveFileExW(tmp, dst, MOVEFILE_REPLACE_EXISTING);
        if (e && !ok) str_copy(err, SP_COUNTOF(err), L"could not save it");
        else if (!e && !err[0]) str_copy(err, SP_COUNTOF(err), L"the file is damaged");
        free(e);
        DeleteFileW(tmp);
    } else if (g) {
        str_printf(err, SP_COUNTOF(err), L"HTTP %d", http_status(g));
    }
    if (g) http_close(g);
    if (!ok) LOGW(L"adult: the list didn't download: %ls", err);
    else LOGI(L"adult: list downloaded");
    AdultVerdict *v = (AdultVerdict *)malloc(sizeof *v);     /* key unused: verdict 1 = new list, 0 = failed */
    if (v) {
        v->key = 0;
        v->verdict = ok;
        if (!PostMessageW(g_app.shellWnd, WM_SP_STORE, 3, (LPARAM)v)) free(v);
    }
    if (!ok) {
        AcquireSRWLockExclusive(&A.lock);
        str_printf(A.status, SP_COUNTOF(A.status), L"The adult filter couldn't download, so previews stay hidden: %ls", err[0] ? err : L"no reason given");
        ReleaseSRWLockExclusive(&A.lock);
    }
    return 0;
}

/* The list is missing or LIST_AGE_MS old: fetch it (at most once in 10 minutes). */
static void list_refresh(void)
{
    uint64_t now = filetime_now();
    if (A.listFetching || list_age_ms() < LIST_AGE_MS || (A.listTried && now - A.listTried < 6000000000ull)) return;
    A.listTried = now;
    if (A.listThread) CloseHandle(A.listThread);
    A.listThread = CreateThread(NULL, 0, list_worker, NULL, 0, NULL);
    A.listFetching = A.listThread != NULL;
    if (A.listFetching && !A.listCount) set_status(L"Getting the adult filter ready…");
}

/* ---------------------------------------------------------------- answers */

static void judge_here(uint32_t key, uint32_t file, const wchar_t *picture)
{
    AcquireSRWLockExclusive(&A.lock);
    int dup = 0;
    for (int i = 0; i < A.qCount && !dup; i++) dup = A.q[(A.qHead + i) % ADULT_QUEUE].key == key;
    if (!dup) {
        if (A.qCount == ADULT_QUEUE) {              /* scrolled far past: the oldest request is the least wanted */
            post(A.q[A.qHead].key, ADULT_UNKNOWN);
            A.qHead = (A.qHead + 1) % ADULT_QUEUE;
            A.qCount--;
        }
        Req *r = &A.q[(A.qHead + A.qCount++) % ADULT_QUEUE];
        r->key = key;
        r->file = file;
        str_copy(r->path, SP_COUNTOF(r->path), picture);
    }
    ReleaseSRWLockExclusive(&A.lock);
    WakeConditionVariable(&A.wake);
    kick();
}

void adult_check(uint32_t key, const wchar_t *picture)
{
    known_load();
    list_load();
    list_refresh();
    uint32_t file = hash_fnv1a_w(picture);
    int v = A.listCount ? list_find(key) : ADULT_UNKNOWN;
    if (v == ADULT_UNKNOWN) {
        AcquireSRWLockExclusive(&A.lock);
        v = known_find_locked(file);                /* judged on this PC before */
        ReleaseSRWLockExclusive(&A.lock);
    }
    if (v != ADULT_UNKNOWN) {
        post(key, v);
        return;
    }
    if (adult_model_ready()) {                      /* the user's own model: judged here */
        judge_here(key, file, picture);
        return;
    }
    if (!A.listCount && A.listFetching) {           /* the first list is on its way */
        Req *w = (Req *)realloc(A.wait, sizeof(Req) * (size_t)(A.waitCount + 1));
        if (w) {
            A.wait = w;
            w[A.waitCount].key = key;
            w[A.waitCount].file = file;
            str_copy(w[A.waitCount++].path, SP_COUNTOF(w->path), picture);
            return;
        }
    }
    post(key, ADULT_UNLISTED);                      /* fails closed */
}

/* WM_SP_STORE 3: the list download ended (verdict 1: a new list). Cards held back are answered. */
int adult_on_list(int ok)
{
    A.listFetching = 0;
    if (ok) {
        A.listLoaded = 0;
        list_load();
        set_status(L"");
    }
    Req *w = A.wait;
    int n = A.waitCount;
    A.wait = NULL;
    A.waitCount = 0;
    for (int i = 0; i < n; i++) adult_check(w[i].key, w[i].path);
    free(w);
    return ok;
}

void adult_on_fetched(int ok, const wchar_t *error)
{
    if (ok) {
        LOGI(L"adult: model ready");
        kick();
    } else if (error && error[0]) {
        app_notice(NOTICE_ERROR, L"%ls", error);
    }
    PostMessageW(g_app.shellWnd, WM_SP_STORE, 2, 0);
}

void adult_resume(void)
{
    if (adult_model_ready()) kick();
}

/* Titles that say it: the model is trained on explicit pictures, so suggestive ones (underwear, "hot girl" anime) score
 * low. Whole words only ("bra" is not "zebra"); several words are a phrase. */
static const wchar_t *const k_adultWords[] = {
    L"nsfw", L"nude", L"nudes", L"naked", L"nudity", L"topless", L"sexy", L"sexiest", L"sex", L"erotic", L"sensual",
    L"seductive", L"lewd", L"ecchi", L"hentai", L"oppai", L"boobs", L"boob", L"busty", L"thicc", L"bikini", L"lingerie",
    L"underwear", L"panties", L"panty", L"bra", L"swimsuit", L"stripper", L"onlyfans", L"18+", L"hot girl", L"hot girls",
    L"hot anime", L"hot woman", L"hot women", L"hot babe", L"babe", L"hottie", L"milf",
};

static int word_char(wchar_t c) { return iswalnum(c) || c == L'+'; }

int adult_title(const wchar_t *title)
{
    if (!title) return 0;
    for (size_t w = 0; w < SP_COUNTOF(k_adultWords); w++) {
        const wchar_t *word = k_adultWords[w];
        size_t n = wcslen(word);
        for (const wchar_t *p = title; *p; p++) {
            if (_wcsnicmp(p, word, n) != 0) continue;
            if ((p == title || !word_char(p[-1])) && !word_char(p[n]) && _wcsnicmp(p, L"bikini bottom", 13) != 0) return 1;
        }
    }
    return 0;
}

int adult_list_count(void)
{
    list_load();
    return A.listCount;
}

/* At start: the model that used to download by itself goes (it is the user's to fetch now), with its verdicts. */
void adult_cleanup(void)
{
    wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    adult_model_file(file, SP_COUNTOF(file));
    if (GetFileAttributesExW(file, GetFileExInfoStandard, &fa) &&
        (((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) == OLD_MODEL_SIZE && DeleteFileW(file)) {
        path_dirname(dir, SP_COUNTOF(dir), file);
        RemoveDirectoryW(dir);
        LOGI(L"adult: removed the model that downloaded by itself");
    }
    list_path(file, SP_COUNTOF(file), L"adult.txt");
    DeleteFileW(file);
}

void adult_retry(void)
{
    AcquireSRWLockExclusive(&A.lock);
    A.broken = 0;
    ReleaseSRWLockExclusive(&A.lock);
    A.listTried = 0;
    set_status(L"");
    list_refresh();
    if (adult_model_ready()) kick();
}

const wchar_t *adult_status(void)
{
    static wchar_t copy[SP_COUNTOF(A.status)];
    AcquireSRWLockExclusive(&A.lock);
    str_copy(copy, SP_COUNTOF(copy), A.status);
    ReleaseSRWLockExclusive(&A.lock);
    return copy;
}

/* The filter went off: nothing waiting matters any more. */
void adult_forget(void)
{
    AcquireSRWLockExclusive(&A.lock);
    A.qCount = 0;
    ReleaseSRWLockExclusive(&A.lock);
    A.waitCount = 0;
    set_status(L"");
}

void adult_shutdown(void)
{
    AcquireSRWLockExclusive(&A.lock);
    A.quit = 1;
    ReleaseSRWLockExclusive(&A.lock);
    WakeAllConditionVariable(&A.wake);
    if (A.thread) {
        WaitForSingleObject(A.thread, 6000);
        CloseHandle(A.thread);
        A.thread = NULL;
    }
    if (A.listThread) {
        WaitForSingleObject(A.listThread, 6000);
        CloseHandle(A.listThread);
        A.listThread = NULL;
    }
    free(A.known);
    A.known = NULL;
    A.knownCount = A.knownCap = 0;
    free(A.list);
    A.list = NULL;
    A.listCount = 0;
    free(A.wait);
    A.wait = NULL;
    A.waitCount = 0;
}
