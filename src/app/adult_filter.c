/* Store adult filter (setting adult_filter, on by default). Every Store preview is judged on this PC before its card shows
 * it, by the model the user chose (setting adult_model, the model manager; depth.c's k_adultModels, screenplusfilter by
 * default). The chosen model downloads by itself the first time the Store needs it; until it is there, cards wait, and
 * when it can't be had they stay hidden (ADULT_UNLISTED): it fails closed. Titles that say it hide a card as well
 * (adult_title). Until 2.9.x a GitHub workflow judged the Store centrally (adult.bin); that list is gone.
 *   - One child at a time (depth_infer.c's adult_infer_main, `--adult-filter <px> <clip> <classes> --model <onnx>`),
 *     started when a preview needs judging and ended ADULT_IDLE_MS after the last one (stdin is closed: the child exits
 *     and its memory goes back), so nothing runs while the Store isn't in use. A model change ends it (A.gen).
 *   - Verdicts are kept per model and preview file in <cache>\store\adult-<model>.txt ("<fnv32 of the path> <verdict>");
 *     previews are named after their address, so a revisit is instant. The file is dropped past ADULT_KEEP lines.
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
static const uint64_t k_oldModels[] = {   /* earlier models that sat in depth\models\adult, where screenplusfilter is now */
    88500985,                              /* the ViT that downloaded by itself until 2.9.1 (now in its own folder) */
    358176008,                             /* EVA-02 (now in its own folder) */
};

typedef struct Req { uint32_t key, file; wchar_t path[SP_MAX_PATH]; } Req;
typedef struct Known { uint32_t file; int verdict; } Known;

static struct {
    SRWLOCK            lock;
    CONDITION_VARIABLE wake;
    Req                q[ADULT_QUEUE];
    int                qHead, qCount;
    HANDLE             thread;
    int                running, quit, broken, gen;   /* gen: the model changed, the child starts again */
    wchar_t            status[300];
    Known             *known;
    int                knownCount, knownCap, loaded;
    int                fetching;            /* UI thread: the chosen model is downloading for the Store */
    uint64_t           fetchFailed;         /* filetime of the last failed download: tried again after 10 minutes */
    Req               *wait;                /* cards asked about while the model downloads */
    int                waitCount;
} A = { SRWLOCK_INIT, CONDITION_VARIABLE_INIT };

static void verdicts_path(wchar_t *out, size_t cap)
{
    wchar_t dir[SP_MAX_PATH];
    path_join(dir, SP_COUNTOF(dir), paths_cache(), L"store");
    dir_create_recursive(dir);
    wchar_t name[64];
    str_printf(name, SP_COUNTOF(name), L"adult-%ls.txt", adult_model()->key);
    path_join(out, cap, dir, name);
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
    const AdultModel *m = adult_model();
    wchar_t file[SP_MAX_PATH];
    adult_model_file_for(m, file, SP_COUNTOF(file));
    memset(c, 0, sizeof *c);
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE inR = NULL, outW = NULL;
    wchar_t cmd[2 * SP_MAX_PATH + 80];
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
    str_printf(cmd, SP_COUNTOF(cmd), L"\"%ls\" --adult-filter %d %d %d --model \"%ls\"", paths_exe(), m->px, m->clipNorm, m->classes, file);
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
    char *exe = sp_path_utf8(paths_exe()), *model = sp_path_utf8(file), px[16], clip[8], classes[8];
    snprintf(px, sizeof px, "%d", m->px);
    snprintf(clip, sizeof clip, "%d", m->clipNorm);
    snprintf(classes, sizeof classes, "%d", m->classes);
    if (!exe || !model || pipe(in) || pipe(out)) { free(exe); free(model); return FALSE; }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[0]); close(in[1]); close(out[0]); close(out[1]);
        if (nice(5) == -1) { /* priority is a courtesy */ }
        execl(exe, exe, "--adult-filter", px, clip, classes, "--model", model, (char *)NULL);
        _exit(127);
    }
    free(exe);
    free(model);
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
    AcquireSRWLockExclusive(&A.lock);
    int gen = A.gen;
    ReleaseSRWLockExclusive(&A.lock);
    float threshold = adult_model()->threshold;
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
        while (!A.quit && !A.qCount && A.gen == gen)
            if (!SleepConditionVariableSRW(&A.wake, &A.lock, ADULT_IDLE_MS, 0)) break;   /* idle: let it go */
        int have = !A.quit && A.qCount && A.gen == gen;
        if (have) {
            r = A.q[A.qHead];
            A.qHead = (A.qHead + 1) % ADULT_QUEUE;
            A.qCount--;
        } else {
            A.running = 0;                          /* the next adult_check starts another */
        }
        int restart = !have && !A.quit && A.gen != gen && A.qCount;
        ReleaseSRWLockExclusive(&A.lock);
        if (restart) PostMessageW(g_app.shellWnd, WM_SP_STORE, 2, 0);   /* the queue goes on with the new model */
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
        int v = s >= 0.0f && s < threshold ? ADULT_CLEAN : ADULT_FLAGGED;    /* unreadable: hidden */
        AcquireSRWLockExclusive(&A.lock);
        int stale = A.gen != gen;
        ReleaseSRWLockExclusive(&A.lock);
        if (s >= 0.0f && !stale) {
            AcquireSRWLockExclusive(&A.lock);
            known_add_locked(r.file, v);
            ReleaseSRWLockExclusive(&A.lock);
            FILE *f = _wfopen(vp, L"a");
            if (f) {
                fprintf(f, "%08x %d\n", r.file, v);
                fclose(f);
            }
        }
        if (v == ADULT_FLAGGED && !stale) LOGD(L"adult: hid a Store card (%.2f)", s);
        post(r.key, stale ? ADULT_UNKNOWN : v);     /* stale: the old model's, asked again near the screen */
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

/* The chosen model isn't here: download it (unless it just failed) and hold the card until it ends. */
static void wait_for_model(uint32_t key, uint32_t file, const wchar_t *picture)
{
    uint64_t now = filetime_now();
    if (!A.fetching && (!A.fetchFailed || now - A.fetchFailed > 6000000000ull)) {
        A.fetching = adult_model_fetch();
        if (A.fetching) set_status(L"Getting the adult filter ready…");
        else if (!depth_busy_any()) {
            A.fetchFailed = now;
            set_status(L"The adult filter couldn't download, so previews stay hidden.");
        }
    }
    if (A.fetching || depth_busy_any()) {              /* this or another model job: the card waits for it */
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

void adult_check(uint32_t key, const wchar_t *picture)
{
    known_load();
    uint32_t file = hash_fnv1a_w(picture);
    AcquireSRWLockExclusive(&A.lock);
    int v = known_find_locked(file);                /* judged on this PC before */
    ReleaseSRWLockExclusive(&A.lock);
    if (v != ADULT_UNKNOWN) post(key, v);
    else if (adult_model_ready()) judge_here(key, file, picture);
    else wait_for_model(key, file, picture);
}

/* Cards held while the model downloaded (or another model job ran) are asked again. */
static void release_waiting(void)
{
    Req *w = A.wait;
    int n = A.waitCount;
    A.wait = NULL;
    A.waitCount = 0;
    for (int i = 0; i < n; i++) adult_check(w[i].key, w[i].path);
    free(w);
}

void adult_on_fetched(int ok, const wchar_t *error)
{
    A.fetching = 0;
    if (ok) {
        LOGI(L"adult: model ready");
        A.fetchFailed = 0;
        set_status(L"");
    } else {
        A.fetchFailed = filetime_now();
        set_status(L"The adult filter couldn't download, so previews stay hidden.");
        if (error && error[0]) app_notice(NOTICE_ERROR, L"%ls", error);
    }
    PostMessageW(g_app.shellWnd, WM_SP_STORE, 2, 0);
}

void adult_resume(void)
{
    if (A.waitCount && !A.fetching && !depth_busy_any()) release_waiting();
    if (adult_model_ready()) kick();
}

void adult_model_changed(void)
{
    AcquireSRWLockExclusive(&A.lock);
    A.gen++;
    A.knownCount = 0;
    A.loaded = 0;                                   /* the new model's verdicts load at the next check */
    ReleaseSRWLockExclusive(&A.lock);
    WakeAllConditionVariable(&A.wake);
    A.fetchFailed = 0;
    set_status(L"");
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

/* At start: earlier models go (the current one is the user's to fetch), with their verdicts. */
void adult_cleanup(void)
{
    wchar_t file[SP_MAX_PATH], dir[SP_MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    adult_model_file_for(adult_model_at(0), file, SP_COUNTOF(file));
    if (GetFileAttributesExW(file, GetFileExInfoStandard, &fa)) {
        uint64_t size = ((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        for (size_t i = 0; i < SP_COUNTOF(k_oldModels); i++)
            if (size == k_oldModels[i] && DeleteFileW(file)) {
                path_dirname(dir, SP_COUNTOF(dir), file);
                RemoveDirectoryW(dir);
                LOGI(L"adult: removed an earlier model (%llu bytes)", (unsigned long long)size);
            }
    }
    static const wchar_t *const gone[] = { L"adult.txt", L"adult-eva.txt", L"adult-b2.txt", L"adult.bin", L"adult.bin.part" };
    path_join(dir, SP_COUNTOF(dir), paths_cache(), L"store");
    for (size_t i = 0; i < SP_COUNTOF(gone); i++) {   /* earlier verdicts and the central list */
        path_join(file, SP_COUNTOF(file), dir, gone[i]);
        DeleteFileW(file);
    }
}

void adult_retry(void)
{
    AcquireSRWLockExclusive(&A.lock);
    A.broken = 0;
    ReleaseSRWLockExclusive(&A.lock);
    A.fetchFailed = 0;
    set_status(L"");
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
    free(A.known);
    A.known = NULL;
    A.knownCount = A.knownCap = 0;
    free(A.wait);
    A.wait = NULL;
    A.waitCount = 0;
}
