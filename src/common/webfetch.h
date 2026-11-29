/* HTTP(S) downloads over WinHTTP, and the optional URL-import tools (yt-dlp + QuickJS-NG).
 * Shared by ScreenPlus.exe and ScreenPlus.com (the installer runs `screenplus tools install`),
 * so nothing here logs: failures come back as text. */
#pragma once
#include "common.h"
#include "util.h"

/* Every pinned download (n = 0 is its own url) has fallbacks: the host's mirror (hf-mirror.com, NuGet's CDN) and
 * our copy in the GitLab package registry (scripts/mirror-deps.sh fills it). Each copy must match the same SHA-256,
 * so a mirror can only be down, never wrong. FALSE: no more. */
#define SP_DEPS_MIRROR L"https://gitlab.com/api/v4/projects/88596566/packages/generic/deps/1/"
static inline BOOL pinned_url(const wchar_t *url, const char *sha, int n, wchar_t *out, size_t cap)
{
    static const wchar_t hf[] = L"https://huggingface.co/", ng[] = L"https://api.nuget.org/v3-flatcontainer/";
    const wchar_t *leaf = wcsrchr(url, L'/');
    int isHf = !wcsncmp(url, hf, SP_COUNTOF(hf) - 1), isNg = !wcsncmp(url, ng, SP_COUNTOF(ng) - 1);
    if (n == 0) { str_copy(out, cap, url); return TRUE; }
    if (n == 1 && isHf) { str_printf(out, cap, L"https://hf-mirror.com/%ls", url + SP_COUNTOF(hf) - 1); return TRUE; }
    if (n == 1 && isNg) { str_printf(out, cap, L"https://globalcdn.nuget.org/packages%ls", leaf); return TRUE; }
    if (n == 1 + (isHf || isNg) && sha && leaf) { str_printf(out, cap, SP_DEPS_MIRROR L"%.16hs-%ls", sha, leaf + 1); return TRUE; }
    return FALSE;
}

typedef struct HttpGet HttpGet;

/* Called while a body downloads; total < 0 when the server didn't say. Return 0 to cancel. */
typedef int (*FetchProgress)(void *ctx, int64_t done, int64_t total);

/* Sends a GET for an http(s) URL (https only unless allowHttp) and reads the response headers.
 * Redirects are followed (never https -> http). NULL on failure, with err set. */
HttpGet       *http_open(const wchar_t *url, int allowHttp, wchar_t *err, size_t errCap);
/* The same (https only) on one process-wide session that keeps connections open between requests, speaks
 * HTTP/2 where the server does and takes compressed responses (http_length is then the compressed size):
 * for many small reads from one site, from any number of threads (the Store). */
HttpGet       *http_open_shared(const wchar_t *url, wchar_t *err, size_t errCap);
int            http_status(const HttpGet *g);
int            http_ranges(const HttpGet *g);           /* the server reads byte ranges (streamable) */
int64_t        http_length(const HttpGet *g);           /* Content-Length, -1 unknown */
const wchar_t *http_content_type(const HttpGet *g);     /* lower case, without parameters ("" none) */
int            http_read(HttpGet *g, char *buf, int cap); /* up to cap bytes of the body; 0 at the end */
/* Streams the body to dest (overwritten). Fails above maxBytes or when cb cancels. sha256Hex
 * (optional, 65 chars) receives the SHA-256 of what was written. Deletes dest on failure. */
BOOL           http_save(HttpGet *g, const wchar_t *dest, int64_t maxBytes, FetchProgress cb, void *ctx,
                         char *sha256Hex, wchar_t *err, size_t errCap);
void           http_close(HttpGet *g);

BOOL file_sha256(const wchar_t *path, char hex[65]);

/* URL-import tools: official release binaries, pinned by version and SHA-256. They are looked up in
 * <exe dir>\tools (portable build) and then <data>\tools (installer / first use). */
typedef struct UrlTool {
    const wchar_t *file;      /* name in the tools folder */
    const wchar_t *name;      /* name + version, for messages */
    const wchar_t *url;
    const char    *sha256;
    int64_t        size;
} UrlTool;

enum { TOOL_YTDLP = 0, TOOL_QJS = 1, TOOL_COUNT = 2 };
extern const UrlTool k_urlTools[TOOL_COUNT];

BOOL urltools_find(int tool, wchar_t *out, size_t cap);   /* verified copy (size + SHA-256) */
BOOL urltools_present(void);                              /* both files exist (cheap, no hashing) */
/* Downloads whatever is missing or doesn't match its pinned hash into <data>\tools. */
BOOL urltools_install(FetchProgress cb, void *ctx, wchar_t *err, size_t errCap);
void urltools_remove(void);                               /* deletes <data>\tools */
/* Downloads t->url into dest (through dest.download); nothing is kept that isn't the pinned file. */
BOOL fetch_pinned(const UrlTool *t, const wchar_t *dest, FetchProgress cb, void *ctx, wchar_t *err, size_t errCap);

/* The Microsoft Visual C++ 2015-2022 Redistributable (x64). ONNX Runtime ("Make wallpaper cooler") is built
 * with the 14.44 toolset and needs a runtime at least that new. Setup offers it when it is missing or older
 * (`screenplus vcredist install` runs these three), and the app names it when the depth model won't start. */
BOOL vcruntime_ok(wchar_t *found, size_t cap);            /* new enough; found: the installed version, "" when none */
BOOL vcruntime_fetch(const wchar_t *dest, FetchProgress cb, void *ctx, wchar_t *err, size_t errCap);   /* pinned download */
BOOL vcruntime_run(const wchar_t *installer, wchar_t *err, size_t errCap);   /* elevated (Windows asks first); waits */
